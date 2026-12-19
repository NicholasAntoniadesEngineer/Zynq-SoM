#include "schgen/route_bridge.hpp"
#include "schgen/route_power.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <map>
#include <set>

namespace schgen::route {
namespace {

const char* const copper_suffix = ".Cu";
const char* const default_class = "Default";
constexpr double half_turn = 180.0, nano = 1e6;
constexpr NamedConstant inductor_keepout_min_span{"inductor_keepout_min_span", 3.0e6, "nm", "policy",
    "minimum total pad-to-pad body span of a two-pad SMD power inductor to emit a same-face ferrite-core keepout"};
constexpr NamedConstant inductor_keepout_min_gap{"inductor_keepout_min_gap", 0.5e6, "nm", "policy",
    "minimum inner gap between the two SMD pads of a power inductor to emit a same-face core keepout"};
constexpr NamedConstant diode_ko_min_span{"diode_ko_min_span", 3.0e6, "nm", "policy",
    "minimum total pad-to-pad body span of a two-pad SMD diode to emit a same-face under-body keepout"};
constexpr NamedConstant diode_ko_min_gap{"diode_ko_min_gap", 0.5e6, "nm", "policy",
    "minimum inner gap between the two SMD pads of a diode to emit a same-face under-body keepout"};
constexpr NamedConstant fiducial_min_margin{"fiducial_min_margin", 0.5e6, "nm", "policy",
    "minimum optical vision mask-opening margin enforced around unnetted circular fiducial pads"};
constexpr NamedConstant mounting_hole_min_drill{"mounting_hole_min_drill", 2.5e6, "nm", "policy",
    "minimum drilled hole diameter on a single-pad NPTH or PTH mounting footprint to emit an outer-layer screw-head and washer copper keepout"};
constexpr NamedConstant mounting_washer_margin{"mounting_washer_margin", 2.0e6, "nm", "policy",
    "radial copper keepout margin added outside half the mounting drill diameter for screw-head and washer clearance"};
constexpr NamedConstant custom_pad_sliver_tol{"custom_pad_sliver_tol", 5000, "nm", "policy",
    "minimum residual width or height outside an inscribed custom gr_poly pad rectangle before emitting a foreign-net clearance keepout"};
constexpr NamedConstant iso_bridge_max_span{"iso_bridge_max_span", 15000000, "nm", "policy",
    "maximum facing corridor gap between two isolated components to synthesize an Ethernet isolation bridge keepout moat"};
constexpr NamedConstant iso_bridge_pad_reach{"iso_bridge_pad_reach", 1000000, "nm", "policy",
    "corridor expansion margin when discovering small termination components inside the Ethernet isolation bridge"};
constexpr NamedConstant iso_bridge_face_depth{"iso_bridge_face_depth", 4000000, "nm", "policy",
    "inward depth from the corridor-facing edge of an isolated component body within which attached line-side nets are permitted inside the bridge moat"};
constexpr NamedConstant iso_bridge_non_iso_clear{"iso_bridge_non_iso_clear", 500000, "nm", "policy",
    "minimum clearance margin kept when trimming an isolation bridge corridor box away from nearby non-isolated fixed pads"};
constexpr NamedConstant iso_bridge_small_part_pins{"iso_bridge_small_part_pins", 2, "pins", "policy",
    "maximum pad count of a discrete termination component whose corridor-contained pads propagate allowed nets across the isolation bridge"};
constexpr NamedConstant iso_bridge_passes{"iso_bridge_passes", 2, "passes", "policy",
    "fixed-point propagation passes over small corridor components for isolation bridge net collection"};
constexpr NamedConstant crystal_body_min_pins{"crystal_body_min_pins", 2, "pins", "policy",
    "minimum pad count of an SMD crystal or resonator footprint for synthesizing a quiet-zone body keepout"};
constexpr NamedConstant crystal_body_max_pins{"crystal_body_max_pins", 4, "pins", "policy",
    "maximum pad count of an SMD crystal or resonator footprint for synthesizing a quiet-zone body keepout"};
[[maybe_unused]] constexpr std::array route_pcb_registry{
    inductor_keepout_min_span, inductor_keepout_min_gap, diode_ko_min_span, diode_ko_min_gap,
    fiducial_min_margin, mounting_hole_min_drill, mounting_washer_margin, custom_pad_sliver_tol,
    iso_bridge_max_span, iso_bridge_pad_reach, iso_bridge_face_depth, iso_bridge_non_iso_clear,
    iso_bridge_small_part_pins, iso_bridge_passes, crystal_body_min_pins, crystal_body_max_pins};

struct SlabInterval {
    Nm x0 = 0;
    Nm x1 = 0;
};

struct Slab {
    Nm y0 = 0;
    Nm y1 = 0;
    std::vector<SlabInterval> inner;
};

struct PolyFit {
    std::vector<Slab> slabs;
    std::vector<Box> outer_slabs;
};

PolyFit analyze_gr_poly(const std::vector<Point>& raw_ring) {
    PolyFit out;
    std::vector<Point> ring;
    ring.reserve(raw_ring.size());
    for (const Point pt : raw_ring) {
        if (ring.empty() || !(ring.back() == pt)) ring.push_back(pt);
    }
    if (ring.size() > 1 && ring.back() == ring.front()) ring.pop_back();
    if (ring.size() <= 2) return out;
    std::vector<Nm> ys;
    ys.reserve(ring.size());
    for (const Point pt : ring) ys.push_back(pt.y);
    std::sort(ys.begin(), ys.end());
    ys.erase(std::unique(ys.begin(), ys.end()), ys.end());
    struct Crossing {
        double x_mid = 0.0;
        Nm x_lo = 0;
        Nm x_hi = 0;
    };
    for (std::size_t yi = 0; yi + 1 < ys.size(); ++yi) {
        const Nm ry0 = ys[yi];
        const Nm ry1 = ys[yi + 1];
        if (ry1 <= ry0) continue;
        const double y_mid = (static_cast<double>(ry0) + static_cast<double>(ry1)) / 2.0;
        std::vector<Crossing> crossings;
        for (std::size_t idx = 0; idx < ring.size(); ++idx) {
            const Point a = ring[idx];
            const Point b = ring[(idx + 1) % ring.size()];
            if (std::min(a.y, b.y) > ry0 || std::max(a.y, b.y) < ry1 || a.y == b.y) continue;
            if (a.x == b.x) {
                crossings.push_back({static_cast<double>(a.x), a.x, a.x});
            } else {
                const double dy = static_cast<double>(b.y - a.y);
                const double dx = static_cast<double>(b.x - a.x);
                const double xm = static_cast<double>(a.x) + dx * (y_mid - static_cast<double>(a.y)) / dy;
                const double x0_d = static_cast<double>(a.x) + dx * (static_cast<double>(ry0 - a.y) / dy);
                const double x1_d = static_cast<double>(a.x) + dx * (static_cast<double>(ry1 - a.y) / dy);
                const Nm x_lo = static_cast<Nm>(std::floor(std::min(x0_d, x1_d)));
                const Nm x_hi = static_cast<Nm>(std::ceil(std::max(x0_d, x1_d)));
                crossings.push_back({xm, x_lo, x_hi});
            }
        }
        std::sort(crossings.begin(), crossings.end(),
                  [](const Crossing& first, const Crossing& second) { return first.x_mid < second.x_mid; });
        Slab slab{ry0, ry1, {}};
        for (std::size_t k = 0; k + 1 < crossings.size(); k += 2) {
            const Nm ix0 = crossings[k].x_hi;
            const Nm ix1 = crossings[k + 1].x_lo;
            if (ix0 < ix1) slab.inner.push_back({ix0, ix1});
            const Nm ox0 = crossings[k].x_lo;
            const Nm ox1 = crossings[k + 1].x_hi;
            if (ox0 < ox1) out.outer_slabs.push_back({ox0, ry0, ox1, ry1});
        }
        if (!slab.inner.empty()) out.slabs.push_back(std::move(slab));
    }
    return out;
}

std::optional<Box> max_inscribed_box(const std::vector<Slab>& slabs, Nm vip_need) {
    std::optional<Box> best;
    bool best_fits_vip = false;
    __int128 best_area = 0;
    Nm best_min_dim = 0;
    bool best_has_anchor = false;
    __int128 best_anchor_d2 = 0;
    for (std::size_t start = 0; start < slabs.size(); ++start) {
        std::vector<SlabInterval> active = slabs[start].inner;
        for (std::size_t end = start; end < slabs.size(); ++end) {
            if (end > start) {
                if (slabs[end].y0 != slabs[end - 1].y1) break;
                std::vector<SlabInterval> next;
                for (const SlabInterval& a : active) {
                    for (const SlabInterval& b : slabs[end].inner) {
                        const Nm ix0 = std::max(a.x0, b.x0);
                        const Nm ix1 = std::min(a.x1, b.x1);
                        if (ix0 < ix1) next.push_back({ix0, ix1});
                    }
                }
                active.swap(next);
            }
            if (active.empty()) break;
            const Nm y0 = slabs[start].y0;
            const Nm y1 = slabs[end].y1;
            const Nm h = y1 - y0;
            if (h <= 0) continue;
            for (const SlabInterval& iv : active) {
                const Nm w = iv.x1 - iv.x0;
                if (w <= 0) continue;
                const __int128 area = static_cast<__int128>(w) * static_cast<__int128>(h);
                const Nm min_dim = std::min(w, h);
                const bool fits_vip = min_dim >= vip_need;
                const bool has_anchor = iv.x0 <= 0 && 0 <= iv.x1 && y0 <= 0 && 0 <= y1;
                const Nm dx = 0 < iv.x0 ? iv.x0 : (0 > iv.x1 ? -iv.x1 : 0);
                const Nm dy = 0 < y0 ? y0 : (0 > y1 ? -y1 : 0);
                const __int128 d2 = static_cast<__int128>(dx) * dx + static_cast<__int128>(dy) * dy;
                bool better = !best.has_value();
                if (!better && fits_vip != best_fits_vip) better = fits_vip;
                if (!better && fits_vip == best_fits_vip && area != best_area) better = area > best_area;
                if (!better && fits_vip == best_fits_vip && area == best_area && min_dim != best_min_dim)
                    better = min_dim > best_min_dim;
                if (!better && fits_vip == best_fits_vip && area == best_area && min_dim == best_min_dim &&
                    has_anchor != best_has_anchor)
                    better = has_anchor;
                if (!better && fits_vip == best_fits_vip && area == best_area && min_dim == best_min_dim &&
                    has_anchor == best_has_anchor && d2 < best_anchor_d2)
                    better = true;
                if (better) {
                    best = Box{iv.x0, y0, iv.x1, y1};
                    best_fits_vip = fits_vip;
                    best_area = area;
                    best_min_dim = min_dim;
                    best_has_anchor = has_anchor;
                    best_anchor_d2 = d2;
                }
            }
        }
    }
    return best;
}

void append_box_diff(const Box& outer, const Box& cut, Nm sliver_tol, std::vector<Box>& out) {
    if (outer.x1 <= cut.x0 || outer.x0 >= cut.x1 || outer.y1 <= cut.y0 || outer.y0 >= cut.y1) {
        if (outer.x1 - outer.x0 >= sliver_tol && outer.y1 - outer.y0 >= sliver_tol) out.push_back(outer);
        return;
    }
    const auto push_if = [&](Nm x0, Nm y0, Nm x1, Nm y1) {
        if (x1 - x0 >= sliver_tol && y1 - y0 >= sliver_tol) out.push_back({x0, y0, x1, y1});
    };
    push_if(outer.x0, outer.y0, std::min(outer.x1, cut.x0), outer.y1);
    push_if(std::max(outer.x0, cut.x1), outer.y0, outer.x1, outer.y1);
    const Nm mx0 = std::max(outer.x0, cut.x0);
    const Nm mx1 = std::min(outer.x1, cut.x1);
    if (mx0 < mx1) {
        push_if(mx0, outer.y0, mx1, std::min(outer.y1, cut.y0));
        push_if(mx0, std::max(outer.y0, cut.y1), mx1, outer.y1);
    }
}

Nm nm(double millimetres) { return static_cast<Nm>(std::llround(millimetres * nano)); }

const SexprList* list_of(const Sexpr& node) { return std::get_if<SexprList>(&node.v); }

std::string head(const Sexpr& node) {
    const SexprList* items = list_of(node);
    if (!items || items->empty()) return {};
    const auto* symbol = std::get_if<Sexpr::Sym>(&items->front().v);
    return symbol ? symbol->name : std::string();
}

std::string text_at(const Sexpr& node, std::size_t index) {
    const SexprList* items = list_of(node);
    if (!items || index >= items->size()) return {};
    if (const auto* text = std::get_if<std::string>(&(*items)[index].v)) return *text;
    if (const auto* symbol = std::get_if<Sexpr::Sym>(&(*items)[index].v)) return symbol->name;
    return {};
}

std::optional<double> number_at(const Sexpr& node, std::size_t index) {
    const SexprList* items = list_of(node);
    if (!items || index >= items->size()) return std::nullopt;
    if (const auto* value = std::get_if<double>(&(*items)[index].v)) return *value;
    return std::nullopt;
}

const Sexpr* child(const Sexpr& node, const std::string& name) {
    const SexprList* items = list_of(node);
    if (!items) return nullptr;
    for (const Sexpr& entry : *items)
        if (head(entry) == name) return &entry;
    return nullptr;
}

std::string copper_owner(const Sexpr& entry, const std::string& kind) {
    const Sexpr* uuid = child(entry, "uuid");
    if (!uuid) return kind;
    const std::string text = text_at(*uuid, 1), prefix = copper_identity;
    if (text.rfind(prefix + dropped_family + "-", 0) == 0) return planned_drop;
    if (text.rfind(prefix + planned_family + "-", 0) == 0) return planned_track;
    if (text.rfind(prefix + sensed_family + "-", 0) == 0) return planned_sense;
    if (text.rfind(prefix + stitched_family + "-", 0) == 0) return planned_stitch;
    return kind;
}

std::vector<const Sexpr*> children(const Sexpr& node, const std::string& name) {
    std::vector<const Sexpr*> found;
    if (const SexprList* items = list_of(node))
        for (const Sexpr& entry : *items)
            if (head(entry) == name) found.push_back(&entry);
    return found;
}

double need(const Sexpr& node, std::size_t index, const std::string& what) {
    const auto value = number_at(node, index);
    if (!value) throw RouteError("route: the board file has a " + what + " without a number");
    return *value;
}

struct Frame {
    double x = 0, y = 0, turn = 0;
};

Point turned(double x, double y, double degrees, const Frame& frame) {
    const double angle = degrees * std::acos(-1.0) / half_turn;
    return {nm(frame.x) + static_cast<Nm>(std::llround((x * std::cos(angle) + y * std::sin(angle)) * nano)),
            nm(frame.y) + static_cast<Nm>(std::llround((-x * std::sin(angle) + y * std::cos(angle)) * nano))};
}

Shape oriented(Point centre, double half_x, double half_y, double degrees, Nm radius) {
    const Frame at{layout::to_mm(centre.x), layout::to_mm(centre.y), 0};
    if (half_x <= 0 && half_y <= 0) return disc(centre, radius);
    if (half_y <= 0) return capsule(turned(-half_x, 0, degrees, at), turned(half_x, 0, degrees, at), radius);
    if (half_x <= 0) return capsule(turned(0, -half_y, degrees, at), turned(0, half_y, degrees, at), radius);
    Shape shape;
    shape.core = {turned(-half_x, -half_y, degrees, at), turned(half_x, -half_y, degrees, at), turned(half_x, half_y, degrees, at), turned(-half_x, half_y, degrees, at)};
    shape.count = core_limit;
    shape.radius = radius;
    return shape;
}

const JsonNode& member(const JsonNode& node, const std::string& key, const std::string& where) {
    const JsonNode* found = object_field(node, key);
    if (!found) throw RouteError("route: the project file has no '" + key + "' in " + where);
    return *found;
}

Nm length(const JsonNode& node, const std::string& key, const std::string& where) {
    const JsonNode& value = member(node, key, where);
    if (value.kind != JsonKind::Number) throw RouteError("route: '" + key + "' in " + where + " of the project file is not a number");
    return nm(value.number_value);
}

std::optional<Box> footprint_fab_bound(const Sexpr& footprint, const Frame& frame) {
    std::optional<Box> fab_bound;
    const auto widen_fab_box = [&](Box box) {
        fab_bound = fab_bound ? layout::united(*fab_bound, box) : box;
    };
    const auto widen_fab = [&](double lx, double ly) {
        const Point pt = turned(lx, ly, frame.turn, frame);
        widen_fab_box(Box{pt.x, pt.y, pt.x, pt.y});
    };
    for (const char* kind : {"fp_line", "fp_rect", "fp_poly", "fp_circle", "fp_arc"})
        for (const Sexpr* graphic : children(footprint, kind)) {
            const Sexpr* layer = child(*graphic, "layer");
            const std::string lname = layer ? text_at(*layer, 1) : std::string();
            if (lname != "F.Fab" && lname != "B.Fab") continue;
            const std::string tag = head(*graphic);
            if (tag == "fp_rect") {
                const Sexpr* s = child(*graphic, "start");
                const Sexpr* e = child(*graphic, "end");
                if (!s || !e) continue;
                const double sx = need(*s, 1, "fab rect"), sy = need(*s, 2, "fab rect");
                const double ex = need(*e, 1, "fab rect"), ey = need(*e, 2, "fab rect");
                widen_fab(sx, sy);
                widen_fab(ex, sy);
                widen_fab(ex, ey);
                widen_fab(sx, ey);
            } else if (tag == "fp_circle") {
                const Sexpr* c = child(*graphic, "center");
                const Sexpr* e = child(*graphic, "end");
                if (!c || !e) continue;
                const double cx = need(*c, 1, "fab circle"), cy = need(*c, 2, "fab circle");
                const double ex = need(*e, 1, "fab circle"), ey = need(*e, 2, "fab circle");
                const Point wc = turned(cx, cy, frame.turn, frame);
                const Nm rad = nm(std::hypot(ex - cx, ey - cy));
                widen_fab_box(Box{wc.x - rad, wc.y - rad, wc.x + rad, wc.y + rad});
            } else if (tag == "fp_poly") {
                if (const Sexpr* pts = child(*graphic, "pts"))
                    for (const Sexpr* xy : children(*pts, "xy"))
                        widen_fab(need(*xy, 1, "fab poly"), need(*xy, 2, "fab poly"));
            } else {
                for (const char* pt_key : {"start", "mid", "end"})
                    if (const Sexpr* pt = child(*graphic, pt_key))
                        widen_fab(need(*pt, 1, "fab graphic"), need(*pt, 2, "fab graphic"));
            }
        }
    return fab_bound;
}

bool is_crystal_footprint(const Sexpr& footprint) {
    for (const char* key : {"tags", "descr"}) {
        for (const Sexpr* entry : children(footprint, key)) {
            const SexprList* items = list_of(*entry);
            if (!items) continue;
            for (std::size_t idx = 1; idx < items->size(); ++idx) {
                std::string lower = text_at(*entry, idx);
                for (char& ch : lower) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                if (lower.find("crystal") != std::string::npos || lower.find("resonator") != std::string::npos)
                    return true;
            }
        }
    }
    return false;
}

}

Board board_from_pcb(const Sexpr& pcb, const JsonNode& project, ReadNotes* notes) {
    ReadNotes local;
    ReadNotes& read = notes ? *notes : local;
    Board board;
    std::map<std::string, std::size_t> layer_of;
    const Sexpr* layers = child(pcb, "layers");
    if (!layers) throw RouteError("route: the board file states no layers");
    for (const Sexpr& entry : *list_of(*layers)) {
        const std::string name = text_at(entry, 1);
        if (name.size() <= std::string(copper_suffix).size() || name.compare(name.size() - std::string(copper_suffix).size(), std::string::npos, copper_suffix) != 0) continue;
        layer_of.emplace(name, board.rules.layers.size());
        board.rules.layers.push_back({name, LayerKind::signal, no_net});
    }
    if (const Sexpr* setup = child(pcb, "setup"))
        if (const Sexpr* stack = child(*setup, "stackup"))
            for (const Sexpr* entry : children(*stack, "layer")) {
                const auto found = layer_of.find(text_at(*entry, 1));
                const Sexpr* thick = child(*entry, "thickness");
                if (found != layer_of.end() && thick) board.rules.layers[found->second].copper = nm(need(*thick, 1, "copper thickness"));
            }
    if (const Sexpr* setup = child(pcb, "setup"))
        if (const Sexpr* stack = child(*setup, "stackup")) {
            std::optional<std::size_t> above;
            for (const Sexpr* entry : children(*stack, "layer")) {
                const auto found = layer_of.find(text_at(*entry, 1));
                const Sexpr* thick = child(*entry, "thickness");
                if (found != layer_of.end()) above = found->second;
                else if (above && thick && *above + 1 < board.rules.layers.size()) board.rules.layers[*above].below += nm(need(*thick, 1, "dielectric thickness"));
            }
        }
    std::map<int, int> net_of;
    std::map<std::string, int> named;
    for (const Sexpr* entry : children(pcb, "net")) {
        const int number = static_cast<int>(need(*entry, 1, "net"));
        const std::string name = text_at(*entry, 2);
        if (number == 0 || name.empty()) continue;
        net_of.emplace(number, static_cast<int>(board.nets.size()));
        named.emplace(name, static_cast<int>(board.nets.size()));
        board.nets.push_back({name, 0});
    }
    const JsonNode& settings = member(project, "net_settings", "the file");
    std::map<std::string, std::size_t> class_of;
    const std::vector<JsonNode>& stated = member(settings, "classes", "net_settings").array_value;
    for (const bool wanted_default : {true, false})
        for (const JsonNode& entry : stated) {
            const std::string name = member(entry, "name", "a net class").string_value;
            if ((name == default_class) != wanted_default) continue;
            const ViaKind kind{name, length(entry, "via_diameter", "net class " + name), length(entry, "via_drill", "net class " + name), 0, board.rules.layers.size() - 1};
            std::size_t via_index = 0;
            for (; via_index < board.rules.vias.size(); ++via_index)
                if (board.rules.vias[via_index].pad == kind.pad && board.rules.vias[via_index].drill == kind.drill) break;
            if (via_index == board.rules.vias.size()) board.rules.vias.push_back(kind);
            class_of.emplace(name, board.rules.classes.size());
            board.rules.classes.push_back({name, length(entry, "track_width", "net class " + name), length(entry, "clearance", "net class " + name), via_index, 0, 0});
            if (object_field(entry, "diff_pair_width") && object_field(entry, "diff_pair_gap")) {
                board.rules.classes.back().pair_width = length(entry, "diff_pair_width", "net class " + name);
                board.rules.classes.back().pair_gap = length(entry, "diff_pair_gap", "net class " + name);
            }
        }
    if (!class_of.count(default_class)) throw RouteError("route: the project file has no Default net class");
    if (const JsonNode* patterns = object_field(settings, "netclass_patterns"))
        for (const JsonNode& entry : patterns->array_value) {
            const auto net = named.find(member(entry, "pattern", "a net class pattern").string_value);
            const auto found = class_of.find(member(entry, "netclass", "a net class pattern").string_value);
            if (net != named.end() && found != class_of.end()) board.nets[static_cast<std::size_t>(net->second)].net_class = found->second;
        }
    const JsonNode& rules = member(member(member(project, "board", "the file"), "design_settings", "board"), "rules", "design_settings");
    board.rules.edge_clearance = length(rules, "min_copper_edge_clearance", "rules");
    board.rules.hole_clearance = length(rules, "min_hole_clearance", "rules");
    board.rules.hole_spacing = length(rules, "min_hole_to_hole", "rules");
    board.rules.least_track = length(rules, "min_track_width", "rules");
    const std::size_t rear = board.rules.layers.size() - 1;
    const std::vector<std::size_t> outer_sides = rear > 0 ? std::vector<std::size_t>{0, rear} : std::vector<std::size_t>{0};
    const auto net_index = [&](const Sexpr& node) {
        const Sexpr* net = child(node, "net");
        if (!net) return no_net;
        const auto found = net_of.find(static_cast<int>(need(*net, 1, "net reference")));
        return found == net_of.end() ? no_net : found->second;
    };
    std::optional<Box> outline;
    const auto widen = [&](double x, double y) {
        const Point at{nm(x), nm(y)};
        outline = outline ? layout::united(*outline, Box{at.x, at.y, at.x, at.y}) : Box{at.x, at.y, at.x, at.y};
    };
    for (const char* kind : {"gr_rect", "gr_line", "gr_poly", "gr_arc"})
        for (const Sexpr* entry : children(pcb, kind)) {
            const Sexpr* layer = child(*entry, "layer");
            if (!layer || text_at(*layer, 1) != "Edge.Cuts") continue;
            for (const char* point : {"start", "end", "mid"})
                if (const Sexpr* at = child(*entry, point)) widen(need(*at, 1, "outline point"), need(*at, 2, "outline point"));
            if (const Sexpr* points = child(*entry, "pts"))
                for (const Sexpr* at : children(*points, "xy")) widen(need(*at, 1, "outline point"), need(*at, 2, "outline point"));
        }
    if (!outline) throw RouteError("route: the board file has no outline on Edge.Cuts");
    board.outline = *outline;
    enum class BodyKoKind : std::uint8_t { inductor, diode, crystal };
    struct PendingBodyKo {
        std::string ref;
        std::size_t face = 0;
        Box body{};
        std::vector<int> own_nets;
        BodyKoKind kind = BodyKoKind::inductor;
    };
    std::vector<PendingBodyKo> pending_body_kos;
    for (const Sexpr* footprint : children(pcb, "footprint")) {
        ++read.footprints;
        const Sexpr* at = child(*footprint, "at");
        if (!at) throw RouteError("route: a footprint has no position");
        const Frame frame{need(*at, 1, "footprint position"), need(*at, 2, "footprint position"), number_at(*at, 3).value_or(0)};
        std::string reference;
        for (const Sexpr* property : children(*footprint, "property"))
            if (text_at(*property, 1) == "Reference") reference = text_at(*property, 2);
        const Sexpr* own = child(*footprint, "clearance");
        const Nm part_clearance = own ? nm(need(*own, 1, "footprint clearance")) : 0;
        const bool crystal_meta = is_crystal_footprint(*footprint);
        const bool inductor_ref = reference.size() >= 2 && reference[0] == 'L' && std::isdigit(static_cast<unsigned char>(reference[1])) != 0;
        const bool diode_ref = reference.size() >= 2 && reference[0] == 'D' && std::isdigit(static_cast<unsigned char>(reference[1])) != 0;
        const bool fiducial_ref = reference.rfind("FID", 0) == 0;
        struct PadSpan {
            Box bound;
            int net = no_net;
            std::size_t face = 0;
            bool same_face = true;
        };
        std::map<std::string, PadSpan> smd_pads;
        std::optional<std::size_t> crystal_face;
        bool crystal_single_face = true;
        std::optional<Box> crystal_pad_bound;
        std::vector<int> crystal_own_nets;
        bool any_drilled = false;
        std::size_t pad_count = 0;
        struct PendingMountHole {
            Point centre{};
            Nm pad_r = 0;
            Nm drill = 0;
            int net = no_net;
        };
        std::optional<PendingMountHole> mount_hole;
        const auto record_smd = [&](const std::string& pad_name, const Item& added) {
            if (crystal_meta) {
                if (added.drill > 0 || added.first != added.last) {
                    crystal_single_face = false;
                } else {
                    if (!crystal_face) crystal_face = added.first;
                    else if (*crystal_face != added.first) crystal_single_face = false;
                    const Box box = added.shape.bound();
                    crystal_pad_bound = crystal_pad_bound ? layout::united(*crystal_pad_bound, box) : box;
                    if (added.net != no_net) crystal_own_nets.push_back(added.net);
                }
            }
            if ((!inductor_ref && !diode_ref) || added.first != added.last) return;
            const Box box = added.shape.bound();
            const auto [it, fresh] = smd_pads.emplace(pad_name, PadSpan{box, added.net, added.first, true});
            if (!fresh) {
                it->second.bound = layout::united(it->second.bound, box);
                if (it->second.face != added.first) it->second.same_face = false;
            }
        };
        for (const Sexpr* pad : children(*footprint, "pad")) {
            ++read.pads;
            ++pad_count;
            const std::string name = text_at(*pad, 1), type = text_at(*pad, 2), form = text_at(*pad, 3);
            const Sexpr* where = child(*pad, "at");
            const Sexpr* size = child(*pad, "size");
            if (!where || !size) throw RouteError("route: pad " + reference + "." + name + " has no position or size");
            const Point centre = turned(need(*where, 1, "pad position"), need(*where, 2, "pad position"), frame.turn, frame);
            const double angle = number_at(*where, 3).value_or(0);
            const double wide = need(*size, 1, "pad size"), tall = need(*size, 2, "pad size");
            Item item;
            item.kind = ItemKind::pad;
            item.net = net_index(*pad);
            item.owner = reference + "." + name;
            const Sexpr* local = child(*pad, "clearance");
            item.clearance = local ? nm(need(*local, 1, "pad clearance")) : part_clearance;
            const bool drilled = type == "thru_hole" || type == "np_thru_hole";
            if (drilled) any_drilled = true;
            if (const Sexpr* drill = child(*pad, "drill")) {
                const bool oval = text_at(*drill, 1) == "oval";
                const double first = need(*drill, oval ? 2 : 1, "drill"), second = number_at(*drill, oval ? 3 : 2).value_or(first);
                item.drill = nm(std::max(first, second));
            }
            if (drilled) {
                item.first = 0;
                item.last = rear;
            } else {
                const Sexpr* on = child(*pad, "layers");
                bool front = false, back = false;
                if (on)
                    for (std::size_t index = 1; index < list_of(*on)->size(); ++index) {
                        const std::string layer = text_at(*on, index);
                        front = front || layer == "F.Cu" || layer == "*.Cu";
                        back = back || layer == "B.Cu" || layer == "*.Cu";
                    }
                if (!front && !back) continue;
                item.first = front ? 0 : rear;
                item.last = back ? rear : 0;
            }
            const Sexpr* mask = child(*pad, "solder_mask_margin");
            const Nm mask_margin = mask ? nm(need(*mask, 1, "solder mask margin")) : 0;
            if (item.net == no_net && !drilled && form == "circle" && (fiducial_ref || mask_margin > 0)) {
                const Nm optical_margin = std::max(mask_margin, static_cast<Nm>(fiducial_min_margin.value));
                item.clearance = std::max(item.clearance, board.rules.classes.front().clearance) + optical_margin;
                item.guard = std::max(item.guard, item.clearance);
            }
            std::vector<Shape> custom_part_shapes;
            if (type == "np_thru_hole") {
                item.net = no_net;
                item.shape = disc(centre, std::max(item.drill, nm(std::max(wide, tall))) / 2);
            } else if (form == "circle") {
                item.shape = disc(centre, nm(wide) / 2);
            } else if (form == "oval") {
                const double round = std::min(wide, tall) / 2;
                item.shape = oriented(centre, wide / 2 - round, tall / 2 - round, angle, nm(round));
            } else if (form == "roundrect") {
                const Sexpr* ratio = child(*pad, "roundrect_rratio");
                const double round = (ratio ? need(*ratio, 1, "corner ratio") : 0) * std::min(wide, tall);
                item.shape = oriented(centre, wide / 2 - round, tall / 2 - round, angle, nm(round));
            } else if (form == "custom") {
                double x0 = -wide / 2, y0 = -tall / 2, x1 = wide / 2, y1 = tall / 2;
                std::size_t corners = 0;
                bool has_non_poly = false;
                std::vector<std::vector<Point>> polys;
                std::vector<Box> extra_boxes;
                if (const Sexpr* primitives = child(*pad, "primitives")) {
                    for (const Sexpr& primitive : *list_of(*primitives)) {
                        const std::string tag = head(primitive);
                        if (tag == "primitives") continue;
                        const Sexpr* stroke = child(primitive, "width");
                        const double half = stroke ? need(*stroke, 1, "primitive width") / 2 : 0;
                        const auto take = [&](double x, double y) {
                            x0 = std::min(x0, x - half);
                            y0 = std::min(y0, y - half);
                            x1 = std::max(x1, x + half);
                            y1 = std::max(y1, y + half);
                            ++corners;
                        };
                        if (tag == "gr_poly" && half == 0) {
                            std::vector<Point> ring;
                            if (const Sexpr* points = child(primitive, "pts"))
                                for (const Sexpr* at : children(*points, "xy")) {
                                    const double px = need(*at, 1, "pad outline"), py = need(*at, 2, "pad outline");
                                    take(px, py);
                                    ring.push_back({nm(px), nm(py)});
                                }
                            if (ring.size() <= 2) {
                                has_non_poly = true;
                            } else {
                                polys.push_back(std::move(ring));
                            }
                        } else {
                            has_non_poly = true;
                            double px0 = 0.0, py0 = 0.0, px1 = 0.0, py1 = 0.0;
                            bool have_p = false;
                            const auto take_extra = [&](double x, double y) {
                                take(x, y);
                                if (!have_p) {
                                    px0 = x - half;
                                    py0 = y - half;
                                    px1 = x + half;
                                    py1 = y + half;
                                    have_p = true;
                                } else {
                                    px0 = std::min(px0, x - half);
                                    py0 = std::min(py0, y - half);
                                    px1 = std::max(px1, x + half);
                                    py1 = std::max(py1, y + half);
                                }
                            };
                            if (const Sexpr* points = child(primitive, "pts"))
                                for (const Sexpr* at : children(*points, "xy")) take_extra(need(*at, 1, "pad outline"), need(*at, 2, "pad outline"));
                            for (const char* point : {"start", "end", "center", "mid"})
                                if (const Sexpr* at = child(primitive, point)) take_extra(need(*at, 1, "pad outline"), need(*at, 2, "pad outline"));
                            if (have_p) extra_boxes.push_back({nm(px0), nm(py0), nm(px1), nm(py1)});
                        }
                    }
                } else {
                    has_non_poly = true;
                }
                const Frame home{layout::to_mm(centre.x), layout::to_mm(centre.y), 0};
                std::optional<Box> best_poly_box;
                std::vector<Box> poly_outer_slabs;
                if (!polys.empty()) {
                    const Nm vip_need = board.rules.vias.empty() ? Nm{0} : board.rules.vias.front().pad;
                    for (const std::vector<Point>& ring : polys) {
                        const PolyFit fit = analyze_gr_poly(ring);
                        poly_outer_slabs.insert(poly_outer_slabs.end(), fit.outer_slabs.begin(), fit.outer_slabs.end());
                        const std::optional<Box> cand = max_inscribed_box(fit.slabs, vip_need);
                        if (!cand) continue;
                        if (!best_poly_box) {
                            best_poly_box = cand;
                        } else {
                            const __int128 cur_a = static_cast<__int128>(best_poly_box->x1 - best_poly_box->x0) *
                                                   static_cast<__int128>(best_poly_box->y1 - best_poly_box->y0);
                            const __int128 new_a = static_cast<__int128>(cand->x1 - cand->x0) *
                                                   static_cast<__int128>(cand->y1 - cand->y0);
                            if (new_a > cur_a) best_poly_box = cand;
                        }
                    }
                }
                if (best_poly_box) {
                    item.shape.core = {turned(layout::to_mm(best_poly_box->x0), layout::to_mm(best_poly_box->y0), angle, home),
                                       turned(layout::to_mm(best_poly_box->x1), layout::to_mm(best_poly_box->y0), angle, home),
                                       turned(layout::to_mm(best_poly_box->x1), layout::to_mm(best_poly_box->y1), angle, home),
                                       turned(layout::to_mm(best_poly_box->x0), layout::to_mm(best_poly_box->y1), angle, home)};
                    item.shape.count = core_limit;
                    const Nm sliver_tol = static_cast<Nm>(custom_pad_sliver_tol.value);
                    std::vector<Box> guard_boxes;
                    for (const Box& slab : poly_outer_slabs) append_box_diff(slab, *best_poly_box, sliver_tol, guard_boxes);
                    for (const Box& extra : extra_boxes) append_box_diff(extra, *best_poly_box, sliver_tol, guard_boxes);
                    if (!guard_boxes.empty()) {
                        const Nm pad_class_clear =
                            item.net == no_net ? board.rules.classes.front().clearance
                                               : board.rules.classes[board.nets[static_cast<std::size_t>(item.net)].net_class].clearance;
                        const Nm ko_margin = std::max({item.clearance, pad_class_clear,
                                                       static_cast<Nm>(constants::power_via_foreign_pad_dam.value)});
                        std::size_t guard_seq = 0;
                        for (const Box& gbox : guard_boxes) {
                            Shape part_shape;
                            part_shape.core = {turned(layout::to_mm(gbox.x0), layout::to_mm(gbox.y0), angle, home),
                                               turned(layout::to_mm(gbox.x1), layout::to_mm(gbox.y0), angle, home),
                                               turned(layout::to_mm(gbox.x1), layout::to_mm(gbox.y1), angle, home),
                                               turned(layout::to_mm(gbox.x0), layout::to_mm(gbox.y1), angle, home)};
                            part_shape.count = core_limit;
                            custom_part_shapes.push_back(part_shape);
                            const Box grown = layout::grown(gbox, ko_margin);
                            Shape ko_shape;
                            ko_shape.core = {turned(layout::to_mm(grown.x0), layout::to_mm(grown.y0), angle, home),
                                             turned(layout::to_mm(grown.x1), layout::to_mm(grown.y0), angle, home),
                                             turned(layout::to_mm(grown.x1), layout::to_mm(grown.y1), angle, home),
                                             turned(layout::to_mm(grown.x0), layout::to_mm(grown.y1), angle, home)};
                            ko_shape.count = core_limit;
                            const std::string ko_owner = "custom_pad_guard_" + item.owner + "_" + std::to_string(guard_seq++);
                            if (item.net != no_net) board.iso_allowed[ko_owner] = {item.net};
                            board.fixed.push_back({ItemKind::keepout, no_net, item.first, item.last, ko_shape, 0, ko_owner, 0});
                        }
                    }
                    if (has_non_poly)
                        read.approximated.push_back(item.owner + " (custom pad inscribed rectangle with non-polygon primitives guarded)");
                } else {
                    item.shape.core = {turned(x0, y0, angle, home), turned(x1, y0, angle, home), turned(x1, y1, angle, home), turned(x0, y1, angle, home)};
                    item.shape.count = core_limit;
                    read.approximated.push_back(item.owner + " (custom pad taken as the rectangle around its " + std::to_string(corners) + " outline points)");
                }
            } else {
                if (form != "rect") read.approximated.push_back(item.owner + " (" + form + " pad taken as its size rectangle)");
                item.shape = oriented(centre, wide / 2, tall / 2, angle, 0);
            }
            if (drilled && item.drill >= static_cast<Nm>(mounting_hole_min_drill.value)) {
                const Box pad_box = item.shape.bound();
                const Nm pad_r = std::max((pad_box.x1 - pad_box.x0) / 2, (pad_box.y1 - pad_box.y0) / 2);
                mount_hole = PendingMountHole{centre, pad_r, item.drill, item.net};
            }
            record_smd(name, item);
            const std::size_t pad_id = board.fixed.size();
            board.fixed.push_back(std::move(item));
            const Item& parent = board.fixed[pad_id];
            if (!custom_part_shapes.empty() && parent.net != no_net && parent.first == parent.last) {
                for (const Shape& part_shape : custom_part_shapes)
                    board.custom_pad_parts.push_back({parent.net, parent.first, pad_id, part_shape});
            }
        }
        if (pad_count == 1 && mount_hole) {
            const Nm keepout_r = std::max(mount_hole->pad_r,
                                          mount_hole->drill / 2 + static_cast<Nm>(mounting_washer_margin.value));
            const Shape washer = disc(mount_hole->centre, keepout_r);
            for (const std::size_t side : outer_sides) {
                const std::string owner = "mounting_hole_keepout_" + reference + "_" +
                                          std::to_string(read.footprints) + "_" + board.rules.layers[side].name;
                if (mount_hole->net != no_net) board.iso_allowed[owner] = {mount_hole->net};
                board.fixed.push_back({ItemKind::keepout, no_net, side, side, washer, 0, owner, 0});
            }
        }
        if (crystal_meta && !any_drilled &&
            pad_count >= static_cast<std::size_t>(crystal_body_min_pins.value) &&
            pad_count <= static_cast<std::size_t>(crystal_body_max_pins.value) &&
            crystal_face.has_value() && crystal_single_face && crystal_pad_bound.has_value()) {
            const std::optional<Box> fab_bound = footprint_fab_bound(*footprint, frame);
            const Box raw_body = fab_bound ? layout::united(*fab_bound, *crystal_pad_bound) : *crystal_pad_bound;
            const Box body{std::max(raw_body.x0, board.outline.x0), std::max(raw_body.y0, board.outline.y0),
                           std::min(raw_body.x1, board.outline.x1), std::min(raw_body.y1, board.outline.y1)};
            if (body.x0 < body.x1 && body.y0 < body.y1) {
                std::sort(crystal_own_nets.begin(), crystal_own_nets.end());
                crystal_own_nets.erase(std::unique(crystal_own_nets.begin(), crystal_own_nets.end()), crystal_own_nets.end());
                pending_body_kos.push_back({reference, *crystal_face, body, std::move(crystal_own_nets), BodyKoKind::crystal});
            }
        } else if ((inductor_ref || diode_ref) && !any_drilled && smd_pads.size() == 2) {
            const PadSpan& first_pad = smd_pads.begin()->second;
            const PadSpan& second_pad = std::next(smd_pads.begin())->second;
            if (first_pad.same_face && second_pad.same_face && first_pad.face == second_pad.face) {
                const Box total = layout::united(first_pad.bound, second_pad.bound);
                const Nm span = std::max(total.x1 - total.x0, total.y1 - total.y0);
                const Nm gap_x = std::max(second_pad.bound.x0 - first_pad.bound.x1, first_pad.bound.x0 - second_pad.bound.x1);
                const Nm gap_y = std::max(second_pad.bound.y0 - first_pad.bound.y1, first_pad.bound.y0 - second_pad.bound.y1);
                const Nm inset = board.rules.classes.front().clearance / 2;
                const Nm min_span = static_cast<Nm>(diode_ref ? diode_ko_min_span.value : inductor_keepout_min_span.value);
                const Nm min_gap = static_cast<Nm>(diode_ref ? diode_ko_min_gap.value : inductor_keepout_min_gap.value);
                std::optional<Box> core;
                if (span >= min_span) {
                    if (gap_x >= gap_y && gap_x >= min_gap) {
                        const Nm x0 = std::min(first_pad.bound.x1, second_pad.bound.x1) + inset;
                        const Nm x1 = std::max(first_pad.bound.x0, second_pad.bound.x0) - inset;
                        const Nm y0 = std::min(first_pad.bound.y0, second_pad.bound.y0);
                        const Nm y1 = std::max(first_pad.bound.y1, second_pad.bound.y1);
                        if (x0 < x1 && y0 < y1) core = Box{x0, y0, x1, y1};
                    } else if (gap_y >= min_gap) {
                        const Nm x0 = std::min(first_pad.bound.x0, second_pad.bound.x0);
                        const Nm x1 = std::max(first_pad.bound.x1, second_pad.bound.x1);
                        const Nm y0 = std::min(first_pad.bound.y1, second_pad.bound.y1) + inset;
                        const Nm y1 = std::max(first_pad.bound.y0, second_pad.bound.y0) - inset;
                        if (x0 < x1 && y0 < y1) core = Box{x0, y0, x1, y1};
                    }
                }
                if (core) {
                    const std::optional<Box> fab_bound = footprint_fab_bound(*footprint, frame);
                    const Box raw_body = fab_bound ? layout::united(*fab_bound, *core) : total;
                    const Box body{std::max(raw_body.x0, board.outline.x0), std::max(raw_body.y0, board.outline.y0),
                                   std::min(raw_body.x1, board.outline.x1), std::min(raw_body.y1, board.outline.y1)};
                    if (body.x0 < body.x1 && body.y0 < body.y1) {
                        std::vector<int> own_nets;
                        if (first_pad.net != no_net) own_nets.push_back(first_pad.net);
                        if (second_pad.net != no_net && second_pad.net != first_pad.net) own_nets.push_back(second_pad.net);
                        pending_body_kos.push_back({reference, first_pad.face, body, std::move(own_nets),
                                                    diode_ref ? BodyKoKind::diode : BodyKoKind::inductor});
                    }
                }
            }
        }
    }
    for (const Sexpr* entry : children(pcb, "segment")) {
        const Sexpr* start = child(*entry, "start");
        const Sexpr* end = child(*entry, "end");
        const Sexpr* width = child(*entry, "width");
        const Sexpr* layer = child(*entry, "layer");
        const auto found = layer ? layer_of.find(text_at(*layer, 1)) : layer_of.end();
        if (!start || !end || !width || found == layer_of.end()) throw RouteError("route: a track in the board file is incomplete");
        ++read.tracks;
        board.fixed.push_back({ItemKind::track, net_index(*entry), found->second, found->second,
                               capsule({nm(need(*start, 1, "track")), nm(need(*start, 2, "track"))},
                                       {nm(need(*end, 1, "track")), nm(need(*end, 2, "track"))}, nm(need(*width, 1, "track")) / 2),
                               0, copper_owner(*entry, "track"), 0});
    }
    for (const Sexpr* entry : children(pcb, "via")) {
        const Sexpr* at = child(*entry, "at");
        const Sexpr* size = child(*entry, "size");
        const Sexpr* drill = child(*entry, "drill");
        const Sexpr* span = child(*entry, "layers");
        if (!at || !size || !drill || !span) throw RouteError("route: a via in the board file is incomplete");
        const auto first = layer_of.find(text_at(*span, 1)), last = layer_of.find(text_at(*span, 2));
        if (first == layer_of.end() || last == layer_of.end()) throw RouteError("route: a via names a layer the board does not have");
        ++read.vias;
        Item drilled_item{ItemKind::via, net_index(*entry), std::min(first->second, last->second), std::max(first->second, last->second),
                          disc({nm(need(*at, 1, "via")), nm(need(*at, 2, "via"))}, nm(need(*size, 1, "via")) / 2),
                          nm(need(*drill, 1, "via")), copper_owner(*entry, "via"), 0};
        if (drilled_item.owner == "via") {
            const Sexpr* uuid = child(*entry, "uuid");
            const std::string id = uuid ? text_at(*uuid, 1) : std::string();
            const std::string routed_prefix = std::string(copper_identity) + routed_family + "-";
            if (!id.empty() && id.rfind(routed_prefix, 0) != 0) {
                bool thermal = false;
                if (drilled_item.net != no_net && static_cast<std::size_t>(drilled_item.net) < board.nets.size()) {
                    const NetClass& cls = board.rules.classes[board.nets[static_cast<std::size_t>(drilled_item.net)].net_class];
                    if (drilled_item.shape.radius > board.rules.vias[cls.via].pad / 2) thermal = true;
                }
                if (!thermal)
                    for (const Item& pad : board.fixed)
                        if (pad.kind == ItemKind::pad && in_own_pad(drilled_item, pad)) {
                            thermal = true;
                            break;
                        }
                if (thermal) drilled_item.owner = "thermal_via:" + id;
            }
        }
        board.fixed.push_back(std::move(drilled_item));
    }
    std::set<std::string> layer_prefixes;
    for (const Layer& layer : board.rules.layers) layer_prefixes.insert(layer.name.substr(0, layer.name.find('.')));
    const std::string iso_void_prefix = "ethernet_isolation_void_";
    const std::string iso_void_bridge_prefix = "ethernet_isolation_void_bridge_";
    std::map<std::string, Box> iso_void_boxes;
    for (const Sexpr* zone : children(pcb, "zone")) {
        std::vector<std::size_t> on;
        for (const char* key : {"layer", "layers"})
            if (const Sexpr* listed = child(*zone, key))
                for (std::size_t index = 1; index < list_of(*listed)->size(); ++index) {
                    const auto found = layer_of.find(text_at(*listed, index));
                    if (found != layer_of.end()) on.push_back(found->second);
                }
        const Sexpr* polygon = child(*zone, "polygon");
        const Sexpr* points = polygon ? child(*polygon, "pts") : nullptr;
        std::optional<Box> hull;
        if (points)
            for (const Sexpr* at : children(*points, "xy")) {
                const Point corner{nm(need(*at, 1, "zone corner")), nm(need(*at, 2, "zone corner"))};
                hull = hull ? layout::united(*hull, Box{corner.x, corner.y, corner.x, corner.y}) : Box{corner.x, corner.y, corner.x, corner.y};
            }
        if (!hull) continue;
        if (const Sexpr* keepout = child(*zone, "keepout")) {
            const Sexpr* pour = child(*keepout, "copperpour");
            if (pour && text_at(*pour, 1) == "not_allowed") {
                for (const std::size_t layer : on) board.rules.layers[layer].voids.push_back(*hull);
                if (const Sexpr* name = child(*zone, "name")) {
                    const std::string zname = text_at(*name, 1);
                    if (zname.rfind(iso_void_prefix, 0) == 0 && zname.rfind(iso_void_bridge_prefix, 0) != 0) {
                        std::string ref = zname.substr(iso_void_prefix.size());
                        const std::size_t sep = ref.rfind('_');
                        if (sep != std::string::npos && layer_prefixes.count(ref.substr(sep + 1)) != 0) ref = ref.substr(0, sep);
                        if (!ref.empty()) iso_void_boxes.emplace(ref, *hull);
                    }
                }
            }
            const Sexpr* tracks = child(*keepout, "tracks");
            if (!tracks || text_at(*tracks, 1) != "not_allowed") continue;
            const Sexpr* name = child(*zone, "name");
            for (const std::size_t layer : on) {
                ++read.keepouts;
                board.fixed.push_back({ItemKind::keepout, no_net, layer, layer, rectangle(*hull), 0, name ? text_at(*name, 1) : std::string("rule area"), 0});
            }
            if (points && children(*points, "xy").size() != core_limit) read.approximated.push_back("a rule area with a polygon outline is taken as its bounding rectangle");
            continue;
        }
        const int net = net_index(*zone);
        if (net == no_net) continue;
        const Sexpr* priority = child(*zone, "priority");
        for (const std::size_t layer : on) {
            if (layer == 0 || layer == rear) continue;
            const Sexpr* joins = child(*zone, "connect_pads");
            const Sexpr* spacing = joins ? child(*joins, "clearance") : nullptr;
            const Sexpr* thinnest = child(*zone, "min_thickness");
            Region region{net, {}, priority ? static_cast<int>(need(*priority, 1, "zone priority")) : 0, spacing ? nm(need(*spacing, 1, "zone clearance")) : 0,
                          thinnest ? nm(need(*thinnest, 1, "zone thickness")) : 0, 0};
            bool spoked = true;
            if (const SexprList* stated = joins ? std::get_if<SexprList>(&joins->v) : nullptr; stated && stated->size() > 1) {
                const Sexpr& mode = (*stated)[1];
                if (const auto* word = std::get_if<Sexpr::Sym>(&mode.v)) spoked = word->name == "thru_hole_only";
                else if (!std::holds_alternative<SexprList>(mode.v)) spoked = false;
            }
            if (spoked) {
                const Sexpr* fill = child(*zone, "fill");
                const Sexpr* gap = fill ? child(*fill, "thermal_gap") : nullptr;
                if (!gap) throw RouteError("route: a zone on " + board.rules.layers[layer].name + " joins pads by spokes and states no thermal gap");
                region.relief = nm(need(*gap, 1, "zone thermal gap"));
            }
            for (const Sexpr* at : children(*points, "xy")) region.outline.push_back({nm(need(*at, 1, "zone corner")), nm(need(*at, 2, "zone corner"))});
            Layer& plane = board.rules.layers[layer];
            if (plane.kind != LayerKind::plane) ++read.planes;
            plane.kind = LayerKind::plane;
            if (plane.plane_net == no_net) plane.plane_net = net;
            plane.regions.push_back(std::move(region));
        }
    }
    enum class TouchMode : std::uint8_t { none, thru_hole_only, thru_hole_or_centered };
    for (const PendingBodyKo& ko : pending_body_kos) {
        const Shape rect = rectangle(ko.body);
        const auto add_ko = [&](std::size_t layer, const std::string& owner, TouchMode touch_mode, bool allow_own_nets) {
            std::vector<int>& allowed = board.iso_allowed[owner];
            if (allow_own_nets) {
                for (const int net : ko.own_nets)
                    if (net != no_net) allowed.push_back(net);
            }
            if (touch_mode != TouchMode::none) {
                for (const Item& item : board.fixed) {
                    if (item.kind != ItemKind::pad || item.net == no_net || item.first > layer || layer > item.last || !touching(item.shape, rect)) continue;
                    if (item.drill > 0) {
                        allowed.push_back(item.net);
                    } else if (touch_mode == TouchMode::thru_hole_or_centered) {
                        const Box pbox = item.shape.bound();
                        const Point pcentre{(pbox.x0 + pbox.x1) / 2, (pbox.y0 + pbox.y1) / 2};
                        if (pcentre.x > ko.body.x0 && pcentre.x < ko.body.x1 && pcentre.y > ko.body.y0 && pcentre.y < ko.body.y1)
                            allowed.push_back(item.net);
                    }
                }
            }
            std::sort(allowed.begin(), allowed.end());
            allowed.erase(std::unique(allowed.begin(), allowed.end()), allowed.end());
            board.fixed.push_back({ItemKind::keepout, no_net, layer, layer, rect, 0, owner, 0});
        };
        if (ko.kind == BodyKoKind::diode) {
            add_ko(ko.face, "diode_body_keepout_" + ko.ref, TouchMode::none, true);
            continue;
        }
        if (ko.kind == BodyKoKind::crystal) {
            add_ko(ko.face, "crystal_body_keepout_" + ko.ref, TouchMode::none, true);
            const std::size_t adj = ko.face == 0 ? 1 : (rear > 0 ? rear - 1 : rear);
            if (adj < board.rules.layers.size() && adj != ko.face && board.rules.layers[adj].kind == LayerKind::signal) {
                add_ko(adj, "crystal_body_keepout_" + ko.ref + "_" + board.rules.layers[adj].name,
                       TouchMode::thru_hole_only, true);
            }
            continue;
        }
        add_ko(ko.face, "inductor_core_keepout_" + ko.ref, TouchMode::none, true);
        for (std::size_t layer = 1; layer < rear; ++layer)
            if (board.rules.layers[layer].kind == LayerKind::signal)
                add_ko(layer, "inductor_core_keepout_" + ko.ref + "_" + board.rules.layers[layer].name, TouchMode::thru_hole_only, false);
        if (rear > 0) {
            const std::size_t opp = rear - ko.face;
            if (opp != ko.face && board.rules.layers[opp].kind == LayerKind::signal) {
                bool opp_has_smd = false;
                for (const Item& item : board.fixed) {
                    if (item.kind != ItemKind::pad || item.net == no_net || item.drill > 0 ||
                        item.first > opp || opp > item.last || !touching(item.shape, rect))
                        continue;
                    const Box pbox = item.shape.bound();
                    const Point pcentre{(pbox.x0 + pbox.x1) / 2, (pbox.y0 + pbox.y1) / 2};
                    if (pcentre.x > ko.body.x0 && pcentre.x < ko.body.x1 &&
                        pcentre.y > ko.body.y0 && pcentre.y < ko.body.y1) {
                        opp_has_smd = true;
                        break;
                    }
                }
                if (opp_has_smd) {
                    add_ko(opp, "inductor_core_keepout_" + ko.ref + "_" + board.rules.layers[opp].name, TouchMode::thru_hole_or_centered, false);
                } else {
                    add_ko(opp, "inductor_opp_keepout_" + ko.ref + "_" + board.rules.layers[opp].name, TouchMode::thru_hole_only, false);
                }
            }
        }
    }
    const std::string iso_prefix = "ethernet_isolation_keepout_";
    const std::string iso_ko_bridge_prefix = "ethernet_isolation_keepout_bridge_";
    std::map<std::string, Box> iso_boxes;
    for (const Item& item : board.fixed) {
        if (item.kind != ItemKind::keepout || item.owner.rfind(iso_prefix, 0) != 0 ||
            item.owner.rfind(iso_ko_bridge_prefix, 0) == 0) continue;
        const std::size_t tail = item.owner.rfind('_');
        if (tail == std::string::npos || tail <= iso_prefix.size()) continue;
        iso_boxes.emplace(item.owner.substr(iso_prefix.size(), tail - iso_prefix.size()), item.shape.bound());
    }
    for (const auto& [ref, hull] : iso_void_boxes) iso_boxes.emplace(ref, hull);
    for (const auto& [ref, hull] : iso_boxes) {
        const std::string pad_prefix = ref + ".";
        const Shape rect = rectangle(hull);
        for (const std::size_t side : outer_sides) {
            const std::string owner = "ethernet_isolation_outer_" + ref + "_" + board.rules.layers[side].name;
            std::vector<int>& allowed = board.iso_allowed[owner];
            for (const Item& pad : board.fixed)
                if (pad.kind == ItemKind::pad && pad.net != no_net && pad.first <= side && side <= pad.last &&
                    pad.owner.rfind(pad_prefix, 0) == 0)
                    allowed.push_back(pad.net);
            std::sort(allowed.begin(), allowed.end());
            allowed.erase(std::unique(allowed.begin(), allowed.end()), allowed.end());
            board.fixed.push_back({ItemKind::keepout, no_net, side, side, rect, 0, owner, 0});
        }
    }
    if (iso_boxes.size() >= 2) {
        const auto is_plane_net = [&](int net) {
            if (net == no_net) return false;
            return std::any_of(board.rules.layers.begin(), board.rules.layers.end(),
                               [&](const Layer& layer) { return layer.kind == LayerKind::plane && layer.carries(net); });
        };
        const auto boxes_overlap = [](const Box& a, const Box& b) {
            return a.x1 > b.x0 && a.x0 < b.x1 && a.y1 > b.y0 && a.y0 < b.y1;
        };
        struct IsoBoxInfo {
            std::string ref;
            Box hull{};
            std::set<int> sig_nets;
        };
        std::vector<IsoBoxInfo> iso_list;
        iso_list.reserve(iso_boxes.size());
        for (const auto& [ref, hull] : iso_boxes) {
            const std::string pad_prefix = ref + ".";
            std::set<int> sig_nets;
            for (const Item& pad : board.fixed)
                if (pad.kind == ItemKind::pad && pad.net != no_net && !is_plane_net(pad.net) &&
                    pad.owner.rfind(pad_prefix, 0) == 0)
                    sig_nets.insert(pad.net);
            iso_list.push_back({ref, hull, std::move(sig_nets)});
        }
        std::map<std::string, std::vector<const Item*>> non_iso_comp_pads;
        for (const Item& pad : board.fixed) {
            if (pad.kind != ItemKind::pad) continue;
            const std::size_t dot = pad.owner.find('.');
            if (dot == std::string::npos || dot == 0) continue;
            const std::string comp = pad.owner.substr(0, dot);
            if (iso_boxes.count(comp) == 0) non_iso_comp_pads[comp].push_back(&pad);
        }
        const Nm max_span = static_cast<Nm>(iso_bridge_max_span.value);
        const Nm pad_reach = static_cast<Nm>(iso_bridge_pad_reach.value);
        const Nm face_depth = static_cast<Nm>(iso_bridge_face_depth.value);
        const Nm non_iso_clear = std::max(board.rules.edge_clearance, static_cast<Nm>(iso_bridge_non_iso_clear.value));
        const std::size_t small_pins = static_cast<std::size_t>(iso_bridge_small_part_pins.value);
        const int passes = static_cast<int>(iso_bridge_passes.value);
        std::vector<Item> bridge_keepouts;
        std::set<std::string> barrier_done;
        for (std::size_t ia = 0; ia < iso_list.size(); ++ia) {
            for (std::size_t ib = ia + 1; ib < iso_list.size(); ++ib) {
                const IsoBoxInfo& info_a = iso_list[ia];
                const IsoBoxInfo& info_b = iso_list[ib];
                std::set<int> shared_nets;
                for (const int net : info_a.sig_nets)
                    if (info_b.sig_nets.count(net) != 0) shared_nets.insert(net);
                if (shared_nets.empty()) continue;
                const Box& ha = info_a.hull;
                const Box& hb = info_b.hull;
                const bool horiz_ab = ha.x1 < hb.x0;
                const bool horiz_ba = hb.x1 < ha.x0;
                const Nm overlap_y0 = std::max(ha.y0, hb.y0);
                const Nm overlap_y1 = std::min(ha.y1, hb.y1);
                const bool vert_ab = ha.y1 < hb.y0;
                const bool vert_ba = hb.y1 < ha.y0;
                const Nm overlap_x0 = std::max(ha.x0, hb.x0);
                const Nm overlap_x1 = std::min(ha.x1, hb.x1);
                bool is_horiz = false;
                Box corridor{};
                if ((horiz_ab || horiz_ba) && overlap_y1 > overlap_y0) {
                    const Nm gap_x0 = horiz_ab ? ha.x1 : hb.x1;
                    const Nm gap_x1 = horiz_ab ? hb.x0 : ha.x0;
                    if (gap_x1 - gap_x0 > max_span) continue;
                    is_horiz = true;
                    corridor = Box{gap_x0, std::min(ha.y0, hb.y0), gap_x1, std::max(ha.y1, hb.y1)};
                } else if ((vert_ab || vert_ba) && overlap_x1 > overlap_x0) {
                    const Nm gap_y0 = vert_ab ? ha.y1 : hb.y1;
                    const Nm gap_y1 = vert_ab ? hb.y0 : ha.y0;
                    if (gap_y1 - gap_y0 > max_span) continue;
                    corridor = Box{std::min(ha.x0, hb.x0), gap_y0, std::max(ha.x1, hb.x1), gap_y1};
                } else {
                    continue;
                }
                std::set<int> bridge_nets = shared_nets;
                const std::string prefix_a = info_a.ref + ".";
                const std::string prefix_b = info_b.ref + ".";
                const auto pad_faces_gap = [&](const Box& pb, const std::string& owner) {
                    if (owner.rfind(prefix_a, 0) == 0) {
                        if (is_horiz) return horiz_ab ? (pb.x1 >= ha.x1 - face_depth) : (pb.x0 <= ha.x0 + face_depth);
                        return vert_ab ? (pb.y1 >= ha.y1 - face_depth) : (pb.y0 <= ha.y0 + face_depth);
                    }
                    if (owner.rfind(prefix_b, 0) == 0) {
                        if (is_horiz) return horiz_ab ? (pb.x0 <= hb.x0 + face_depth) : (pb.x1 >= hb.x1 - face_depth);
                        return vert_ab ? (pb.y0 <= hb.y0 + face_depth) : (pb.y1 >= hb.y1 - face_depth);
                    }
                    return false;
                };
                for (const Item& pad : board.fixed) {
                    if (pad.kind != ItemKind::pad || pad.net == no_net || is_plane_net(pad.net)) continue;
                    if (pad_faces_gap(pad.shape.bound(), pad.owner)) bridge_nets.insert(pad.net);
                }
                const auto emit_internal_barrier = [&](const IsoBoxInfo& info) {
                    if (!barrier_done.insert(info.ref).second) return;
                    const std::string pref = info.ref + ".";
                    bool have_sec = false;
                    bool have_pri = false;
                    Nm sec_lo = 0;
                    Nm sec_hi = 0;
                    Nm pri_lo = 0;
                    Nm pri_hi = 0;
                    for (const Item& pad : board.fixed) {
                        if (pad.kind != ItemKind::pad || pad.net == no_net || is_plane_net(pad.net) ||
                            pad.owner.rfind(pref, 0) != 0)
                            continue;
                        const Box pb = pad.shape.bound();
                        const Nm lo = is_horiz ? pb.x0 : pb.y0;
                        const Nm hi = is_horiz ? pb.x1 : pb.y1;
                        if (bridge_nets.count(pad.net) != 0 && pad_faces_gap(pb, pad.owner)) {
                            if (!have_sec) {
                                sec_lo = lo;
                                sec_hi = hi;
                                have_sec = true;
                            } else {
                                sec_lo = std::min(sec_lo, lo);
                                sec_hi = std::max(sec_hi, hi);
                            }
                        } else if (bridge_nets.count(pad.net) == 0 && !pad_faces_gap(pb, pad.owner)) {
                            if (!have_pri) {
                                pri_lo = lo;
                                pri_hi = hi;
                                have_pri = true;
                            } else {
                                pri_lo = std::min(pri_lo, lo);
                                pri_hi = std::max(pri_hi, hi);
                            }
                        }
                    }
                    if (!have_sec || !have_pri) return;
                    Nm gap0 = 0;
                    Nm gap1 = 0;
                    if (pri_hi < sec_lo) {
                        gap0 = pri_hi + non_iso_clear;
                        gap1 = sec_lo - non_iso_clear;
                    } else if (sec_hi < pri_lo) {
                        gap0 = sec_hi + non_iso_clear;
                        gap1 = pri_lo - non_iso_clear;
                    } else {
                        return;
                    }
                    if (gap1 - gap0 < non_iso_clear) return;
                    const Box barrier = is_horiz ? Box{gap0, info.hull.y0, gap1, info.hull.y1}
                                                 : Box{info.hull.x0, gap0, info.hull.x1, gap1};
                    for (std::size_t layer = 0; layer < board.rules.layers.size(); ++layer) {
                        if (board.rules.layers[layer].kind != LayerKind::signal) continue;
                        bool safe = true;
                        for (const Item& pad : board.fixed) {
                            if (pad.kind != ItemKind::pad || pad.first > layer || layer > pad.last) continue;
                            if (boxes_overlap(pad.shape.bound(), barrier)) {
                                safe = false;
                                break;
                            }
                        }
                        if (!safe) continue;
                        const std::string owner = "ethernet_isolation_barrier_" + info.ref + "_" + board.rules.layers[layer].name;
                        bridge_keepouts.push_back({ItemKind::keepout, no_net, layer, layer, rectangle(barrier), 0, owner, 0});
                    }
                };
                emit_internal_barrier(info_a);
                emit_internal_barrier(info_b);
                const Box expanded = layout::grown(corridor, pad_reach);
                const auto inside_expanded = [&](const Box& pb) {
                    const Nm cx = (pb.x0 + pb.x1) / 2;
                    const Nm cy = (pb.y0 + pb.y1) / 2;
                    return cx >= expanded.x0 && cx <= expanded.x1 && cy >= expanded.y0 && cy <= expanded.y1;
                };
                std::set<std::string> bridge_comps;
                std::set<int> bridge_ref_nets;
                const auto is_ref_net = [&](int net) {
                    return net != no_net &&
                           (board.references.count(net) != 0 ||
                            std::any_of(board.rules.layers.begin(), board.rules.layers.end(), [&](const Layer& layer) {
                                return layer.kind == LayerKind::plane && layer.regions.size() == 1 && layer.regions[0].net == net;
                            }));
                };
                for (int pass = 0; pass < passes; ++pass) {
                    bool changed = false;
                    for (const auto& [comp, pads] : non_iso_comp_pads) {
                        if (pads.empty() || pads.size() > small_pins) continue;
                        bool all_in = true;
                        bool has_bridge = false;
                        for (const Item* pad : pads) {
                            if (!inside_expanded(pad->shape.bound())) {
                                all_in = false;
                                break;
                            }
                            if (pad->net != no_net && bridge_nets.count(pad->net) != 0) has_bridge = true;
                        }
                        if (!all_in || !has_bridge) continue;
                        bridge_comps.insert(comp);
                        for (const Item* pad : pads) {
                            if (pad->net == no_net) continue;
                            if (!is_plane_net(pad->net)) {
                                if (bridge_nets.insert(pad->net).second) changed = true;
                            } else if (is_ref_net(pad->net)) {
                                bridge_ref_nets.insert(pad->net);
                            }
                        }
                    }
                    if (!changed) break;
                }
                const auto is_bridge_ref_pad = [&](const Item& pad) {
                    if (bridge_ref_nets.count(pad.net) == 0) return false;
                    const std::size_t dot = pad.owner.find('.');
                    return dot != std::string::npos && bridge_comps.count(pad.owner.substr(0, dot)) != 0;
                };
                const auto allowed_for_layer = [&](std::size_t layer) {
                    std::set<int> allowed_set = bridge_nets;
                    for (const Item& pad : board.fixed) {
                        if (pad.kind == ItemKind::pad && pad.first <= layer && layer <= pad.last && is_bridge_ref_pad(pad))
                            allowed_set.insert(pad.net);
                    }
                    return std::vector<int>(allowed_set.begin(), allowed_set.end());
                };
                const auto is_blocking_pad = [&](const Item& pad, std::size_t layer) {
                    if (pad.kind != ItemKind::pad || pad.net == no_net || pad.first > layer || layer > pad.last) return false;
                    if (bridge_nets.count(pad.net) != 0 || is_bridge_ref_pad(pad)) return false;
                    return pad.owner.rfind(prefix_a, 0) != 0 && pad.owner.rfind(prefix_b, 0) != 0;
                };
                const auto trim_layer_box = [&](Box& layer_box, const Box& pb, const Box& inflated,
                                                bool have_layer_keep, Nm layer_keep_lo, Nm layer_keep_hi) {
                    Nm& t0 = is_horiz ? layer_box.y0 : layer_box.x0;
                    Nm& t1 = is_horiz ? layer_box.y1 : layer_box.x1;
                    Nm& l0 = is_horiz ? layer_box.x0 : layer_box.y0;
                    Nm& l1 = is_horiz ? layer_box.x1 : layer_box.y1;
                    const Nm pt0 = is_horiz ? pb.y0 : pb.x0;
                    const Nm pt1 = is_horiz ? pb.y1 : pb.x1;
                    const Nm pl0 = is_horiz ? pb.x0 : pb.y0;
                    const Nm pl1 = is_horiz ? pb.x1 : pb.y1;
                    const Nm it0 = is_horiz ? inflated.y0 : inflated.x0;
                    const Nm it1 = is_horiz ? inflated.y1 : inflated.x1;
                    const Nm mid_l = is_horiz ? (corridor.x0 + corridor.x1) / 2 : (corridor.y0 + corridor.y1) / 2;
                    const auto trim_long = [&] {
                        if (pl0 > mid_l) l1 = std::min(l1, pl0 - 1);
                        else if (pl1 < mid_l) l0 = std::max(l0, pl1 + 1);
                    };
                    if (have_layer_keep) {
                        if (it1 <= layer_keep_lo) t0 = std::max(t0, it1);
                        else if (it0 >= layer_keep_hi) t1 = std::min(t1, it0);
                        else if (pt1 <= layer_keep_lo) t0 = std::max(t0, pt1 + 1);
                        else if (pt0 >= layer_keep_hi) t1 = std::min(t1, pt0 - 1);
                        else trim_long();
                        return;
                    }
                    const Nm mid_t = is_horiz ? (corridor.y0 + corridor.y1) / 2 : (corridor.x0 + corridor.x1) / 2;
                    const Nm ct = (pt0 + pt1) / 2;
                    if (ct < mid_t) {
                        const Nm cand = std::max(t0, it1 < t1 ? it1 : pt1 + 1);
                        if (cand < t1) t0 = cand;
                        else if (pl0 > mid_l || pl1 < mid_l) trim_long();
                        else t0 = cand;
                    } else {
                        const Nm cand = std::min(t1, it0 > t0 ? it0 : pt0 - 1);
                        if (cand > t0) t1 = cand;
                        else if (pl0 > mid_l || pl1 < mid_l) trim_long();
                        else t1 = cand;
                    }
                };
                const std::string emitted_prefix = iso_ko_bridge_prefix + info_a.ref + "_" + info_b.ref + "_";
                for (const Item& existing : board.fixed) {
                    if (existing.kind == ItemKind::keepout && existing.owner.rfind(emitted_prefix, 0) == 0)
                        board.iso_allowed[existing.owner] = allowed_for_layer(existing.first);
                }
                for (std::size_t layer = 0; layer < board.rules.layers.size(); ++layer) {
                    if (board.rules.layers[layer].kind != LayerKind::signal) continue;
                    bool have_layer_keep = false;
                    Nm layer_keep_lo = 0;
                    Nm layer_keep_hi = 0;
                    const auto widen_layer_keep = [&](const Box& pb) {
                        const Nm lo = is_horiz ? pb.y0 : pb.x0;
                        const Nm hi = is_horiz ? pb.y1 : pb.x1;
                        if (!have_layer_keep) {
                            layer_keep_lo = lo;
                            layer_keep_hi = hi;
                            have_layer_keep = true;
                        } else {
                            layer_keep_lo = std::min(layer_keep_lo, lo);
                            layer_keep_hi = std::max(layer_keep_hi, hi);
                        }
                    };
                    for (const Item& pad : board.fixed) {
                        if (pad.kind != ItemKind::pad || pad.net == no_net || pad.first > layer || layer > pad.last ||
                            bridge_nets.count(pad.net) == 0)
                            continue;
                        const Box pb = pad.shape.bound();
                        if (inside_expanded(pb) || pad_faces_gap(pb, pad.owner)) widen_layer_keep(pb);
                    }
                    if (!have_layer_keep) {
                        for (const Item& pad : board.fixed) {
                            if (pad.kind != ItemKind::pad || pad.net == no_net || pad.first > layer || layer > pad.last ||
                                bridge_nets.count(pad.net) == 0)
                                continue;
                            if (pad.owner.rfind(prefix_a, 0) == 0 || pad.owner.rfind(prefix_b, 0) == 0)
                                widen_layer_keep(pad.shape.bound());
                        }
                    }
                    Box layer_box = corridor;
                    for (const Item& pad : board.fixed) {
                        if (!is_blocking_pad(pad, layer)) continue;
                        const Box pb = pad.shape.bound();
                        const Box inflated = layout::grown(pb, non_iso_clear);
                        if (!boxes_overlap(inflated, layer_box)) continue;
                        trim_layer_box(layer_box, pb, inflated, have_layer_keep, layer_keep_lo, layer_keep_hi);
                    }
                    if (layer_box.x1 <= layer_box.x0 || layer_box.y1 <= layer_box.y0) continue;
                    bool safe = true;
                    for (const Item& pad : board.fixed) {
                        if (!is_blocking_pad(pad, layer)) continue;
                        if (boxes_overlap(pad.shape.bound(), layer_box)) {
                            safe = false;
                            break;
                        }
                    }
                    if (!safe) continue;
                    const std::string owner = "ethernet_isolation_bridge_" + info_a.ref + "_" + info_b.ref + "_" + board.rules.layers[layer].name;
                    board.iso_allowed[owner] = allowed_for_layer(layer);
                    bridge_keepouts.push_back({ItemKind::keepout, no_net, layer, layer, rectangle(layer_box), 0, owner, 0});
                }
            }
        }
        board.fixed.insert(board.fixed.end(), bridge_keepouts.begin(), bridge_keepouts.end());
    }
    for (Item& item : board.fixed) {
        if (item.kind != ItemKind::pad || item.drill <= 0 || item.net == no_net) continue;
        const Box bound = item.shape.bound();
        const Point centre{(bound.x0 + bound.x1) / 2, (bound.y0 + bound.y1) / 2};
        for (std::size_t layer = item.first; layer <= item.last; ++layer) {
            const Layer& plane = board.rules.layers[layer];
            if (plane.kind != LayerKind::plane) continue;
            const std::optional<std::size_t> home = plane.region_at(centre);
            if (home && plane.regions[*home].net == item.net && plane.regions[*home].relief > 0)
                item.guard = std::max(item.guard, plane.regions[*home].relief + plane.regions[*home].clearance + plane.regions[*home].least);
        }
    }
    board.validate();
    return board;
}

}
