#pragma once

#include "schematic_place_internal.hpp"

#include "schgen/occupancy.hpp"
#include "schgen/place_search.hpp"
#include "schgen/turn.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace schgen::schematic_place::fanout_detail {

inline bool rail(const CircuitNetIr& n) { return n.net_class == "power" || n.net_class == "ground"; }
inline bool signal(const CircuitNetIr& n) { return n.net_class == "signal" || n.net_class == "port"; }
inline bool has(const Refs& refs, const std::string& ref) {
    return std::find(refs.begin(), refs.end(), ref) != refs.end();
}
inline bool touches(const Leg& leg, const std::string& name) { return leg.a == name || leg.b == name; }

template <typename T>
inline T get(const OrderedMap<T>& map, const std::string& key) {
    const auto it = map.find(key);
    return it == map.end() ? T{} : it->second;
}

template <typename T>
inline T take(OrderedMap<T>& map, const std::string& key) {
    auto result = get(map, key);
    map.erase(key);
    return result;
}

inline void require(bool value, const std::string& message) {
    if (!value) throw SchematicPlaceError(message);
}

inline const CircuitNetIr& required_net(const CircuitNetIr* value, const std::string& ref) {
    if (!value) throw SchematicPlaceError(ref + ": expected a connected pin");
    return *value;
}

inline std::string number_text(double value) {
    char buffer[512];
    const double magnitude = std::fabs(value);
    const auto format = magnitude == 0 || (magnitude >= 1e-4 && magnitude < 1e16)
        ? std::chars_format::fixed : std::chars_format::scientific;
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value, format);
    require(result.ec == std::errc{}, "cannot format placement coordinate");
    std::string out(buffer, result.ptr);
    if (out.find_first_of(".e") == std::string::npos) out += ".0";
    return out;
}

inline std::string point_text(Point p) {
    return "(" + number_text(p.first) + ", " + number_text(p.second) + ")";
}

inline VisualBox visual(const Box4& b, const std::string& kind, const std::string& owner) {
    return {b.x0, b.y0, b.x1, b.y1, kind, owner};
}

inline std::vector<std::string> attachments(const Line& line) {
    if (line.attach) return {*line.attach};
    if (line.attach_div) return {line.attach_div->first, line.attach_div->second};
    return {};
}

inline std::string label_shape(const std::string& etype) {
    if (etype == "input" || etype == "output" || etype == "tri_state") return etype;
    if (etype == "open_collector" || etype == "open_emitter") return "output";
    return "bidirectional";
}

inline bool segment_clear_of_boxes(const Engine& e, const std::string& name, Point a, Point b) {
    const VisualSegment seg{a.first, a.second, b.first, b.second, name};
    const double x0 = std::min(a.first, b.first), x1 = std::max(a.first, b.first);
    const double y0 = std::min(a.second, b.second), y1 = std::max(a.second, b.second);
    for (const auto& box : e.pl.boxes) {
        if (wire_over_text(seg, box)) return false;
        if (box.kind == "body" && !box.rail.empty()
            && x0 <= box.x1 + PIN_CLEAR && x1 >= box.x0 - PIN_CLEAR
            && y0 <= box.y1 + PIN_CLEAR && y1 >= box.y0 - PIN_CLEAR)
            return false;
    }
    return true;
}

inline bool try_stub_same_net_tap(Engine& e, const std::string& name, Point pt, int sgn) {
    for (int kv = 1; kv <= TAP_STUB_STEPS; ++kv) {
        const double mid_y = py_round(pt.second + sgn * U * kv, 3);
        if (!e._cell_free(pt.first, mid_y, name) || !e._corridor_clear_vert(pt.first, pt.second, mid_y, name)
            || !segment_clear_of_boxes(e, name, pt, {pt.first, mid_y}))
            break;
        for (const auto& [planned, paths] : e.pl.plans) {
            if (planned != name) continue;
            for (const auto& path : paths) {
                for (std::size_t i = 1; i < path.size(); ++i) {
                    const auto a = path[i - 1], b = path[i];
                    if (std::fabs(a.first - b.first) >= PIN_CLEAR || std::fabs(a.first - pt.first) <= PIN_CLEAR) continue;
                    const double lo = std::min(a.second, b.second), hi = std::max(a.second, b.second);
                    if (mid_y < lo - PIN_CLEAR || mid_y > hi + PIN_CLEAR) continue;
                    const int hdir = a.first > pt.first ? 1 : -1;
                    if (!e._corridor_free(mid_y, pt.first + hdir * PIN_CLEAR, a.first - hdir * PIN_CLEAR, {name})
                        || !segment_clear_of_boxes(e, name, {pt.first, mid_y}, {a.first, mid_y}))
                        continue;
                    e.pl.plan(name, {pt, {pt.first, mid_y}, {a.first, mid_y}});
                    return true;
                }
            }
        }
    }
    return false;
}

inline bool find_vert_l_stub_label(Engine& e, const std::string& name, Point pt, int sgn, int prefer_dir,
                                   double margin, Point& end, int& rot, std::vector<Point>& path) {
    const std::array<int, 2> dirs = prefer_dir < 0 ? std::array<int, 2>{-1, 1} : std::array<int, 2>{1, -1};
    for (int kv = 1; kv <= TAP_STUB_STEPS; ++kv) {
        const double mid_y = py_round(pt.second + sgn * U * kv, 3);
        if (!e._cell_free(pt.first, mid_y, name) || !e._corridor_clear_vert(pt.first, pt.second, mid_y, name)
            || !segment_clear_of_boxes(e, name, pt, {pt.first, mid_y}))
            break;
        for (int kh = 1; kh <= TAP_STUB_STEPS; ++kh) {
            for (const int hdir : dirs) {
                const double end_x = py_round(pt.first + hdir * GRAFT_STEP * kh, 3);
                const int cand_rot = hdir < 0 ? static_cast<int>(LABEL_LEFT.value) : 0;
                if (!e._cell_free(end_x, mid_y, name)
                    || !e._corridor_free(mid_y, pt.first + hdir * PIN_CLEAR, end_x, {name})
                    || !segment_clear_of_boxes(e, name, {pt.first, mid_y}, {end_x, mid_y})
                    || !e._spot_free(llabel_box(name, end_x, mid_y, cand_rot), margin))
                    continue;
                end = {end_x, mid_y};
                rot = cand_rot;
                path = {pt, {pt.first, mid_y}, end};
                return true;
            }
        }
    }
    return false;
}

}
