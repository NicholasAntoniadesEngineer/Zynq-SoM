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

}
