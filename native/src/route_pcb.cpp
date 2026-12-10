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
[[maybe_unused]] constexpr std::array route_pcb_registry{inductor_keepout_min_span, inductor_keepout_min_gap, diode_ko_min_span, diode_ko_min_gap, fiducial_min_margin};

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
    struct PendingBodyKo {
        std::string ref;
        std::size_t face = 0;
        Box body{};
        int net1 = no_net;
        int net2 = no_net;
        bool is_diode = false;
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
        bool any_drilled = false;
        const auto record_smd = [&](const std::string& pad_name, const Item& added) {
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
                bool only_rectilinear_polys = true;
                std::vector<std::vector<Point>> polys;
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
                            if (ring.size() < core_limit) {
                                only_rectilinear_polys = false;
                            } else {
                                for (std::size_t idx = 0; idx < ring.size(); ++idx) {
                                    const Point a = ring[idx], b = ring[(idx + 1) % ring.size()];
                                    if (a.x != b.x && a.y != b.y) only_rectilinear_polys = false;
                                }
                                polys.push_back(std::move(ring));
                            }
                        } else {
                            only_rectilinear_polys = false;
                            if (const Sexpr* points = child(primitive, "pts"))
                                for (const Sexpr* at : children(*points, "xy")) take(need(*at, 1, "pad outline"), need(*at, 2, "pad outline"));
                            for (const char* point : {"start", "end", "center", "mid"})
                                if (const Sexpr* at = child(primitive, point)) take(need(*at, 1, "pad outline"), need(*at, 2, "pad outline"));
                        }
                    }
                } else {
                    only_rectilinear_polys = false;
                }
                const Frame home{layout::to_mm(centre.x), layout::to_mm(centre.y), 0};
                if (only_rectilinear_polys && !polys.empty()) {
                    std::size_t pieces = 0;
                    for (const std::vector<Point>& ring : polys) {
                        std::vector<Nm> ys;
                        ys.reserve(ring.size());
                        for (const Point p : ring) ys.push_back(p.y);
                        std::sort(ys.begin(), ys.end());
                        ys.erase(std::unique(ys.begin(), ys.end()), ys.end());
                        for (std::size_t yi = 0; yi + 1 < ys.size(); ++yi) {
                            const Nm ry0 = ys[yi], ry1 = ys[yi + 1];
                            std::vector<Nm> xs;
                            for (std::size_t idx = 0; idx < ring.size(); ++idx) {
                                const Point a = ring[idx], b = ring[(idx + 1) % ring.size()];
                                if (a.x == b.x && std::min(a.y, b.y) <= ry0 && std::max(a.y, b.y) >= ry1) xs.push_back(a.x);
                            }
                            std::sort(xs.begin(), xs.end());
                            for (std::size_t xi = 0; xi + 1 < xs.size(); xi += 2) {
                                if (xs[xi + 1] <= xs[xi]) continue;
                                Item piece = item;
                                piece.shape.core = {turned(layout::to_mm(xs[xi]), layout::to_mm(ry0), angle, home),
                                                    turned(layout::to_mm(xs[xi + 1]), layout::to_mm(ry0), angle, home),
                                                    turned(layout::to_mm(xs[xi + 1]), layout::to_mm(ry1), angle, home),
                                                    turned(layout::to_mm(xs[xi]), layout::to_mm(ry1), angle, home)};
                                piece.shape.count = core_limit;
                                record_smd(name, piece);
                                board.fixed.push_back(std::move(piece));
                                ++pieces;
                            }
                        }
                    }
                    if (pieces > 0) continue;
                }
                item.shape.core = {turned(x0, y0, angle, home), turned(x1, y0, angle, home), turned(x1, y1, angle, home), turned(x0, y1, angle, home)};
                item.shape.count = core_limit;
                read.approximated.push_back(item.owner + " (custom pad taken as the rectangle around its " + std::to_string(corners) + " outline points)");
            } else {
                if (form != "rect") read.approximated.push_back(item.owner + " (" + form + " pad taken as its size rectangle)");
                item.shape = oriented(centre, wide / 2, tall / 2, angle, 0);
            }
            record_smd(name, item);
            board.fixed.push_back(std::move(item));
        }
        if ((inductor_ref || diode_ref) && !any_drilled && smd_pads.size() == 2) {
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
                    std::optional<Box> fab_bound;
                    const auto widen_fab_box = [&](Box box) {
                        fab_bound = fab_bound ? layout::united(*fab_bound, box) : box;
                    };
                    const auto widen_fab = [&](double lx, double ly) {
                        const Point pt = turned(lx, ly, frame.turn, frame);
                        widen_fab_box(Box{pt.x, pt.y, pt.x, pt.y});
                    };
                    for (const char* kind : {"fp_line", "fp_rect", "fp_poly", "fp_circle", "fp_arc"})
                        for (const Sexpr* graphic : children(*footprint, kind)) {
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
                    const Box raw_body = fab_bound ? layout::united(*fab_bound, *core) : total;
                    const Box body{std::max(raw_body.x0, board.outline.x0), std::max(raw_body.y0, board.outline.y0),
                                   std::min(raw_body.x1, board.outline.x1), std::min(raw_body.y1, board.outline.y1)};
                    if (body.x0 < body.x1 && body.y0 < body.y1)
                        pending_body_kos.push_back({reference, first_pad.face, body, first_pad.net, second_pad.net, diode_ref});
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
                    if (zname.rfind(iso_void_prefix, 0) == 0) {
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
                if (ko.net1 != no_net) allowed.push_back(ko.net1);
                if (ko.net2 != no_net) allowed.push_back(ko.net2);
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
        if (ko.is_diode) {
            add_ko(ko.face, "diode_body_keepout_" + ko.ref, TouchMode::none, true);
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
    std::map<std::string, Box> iso_boxes;
    for (const Item& item : board.fixed) {
        if (item.kind != ItemKind::keepout || item.owner.rfind(iso_prefix, 0) != 0) continue;
        const std::size_t tail = item.owner.rfind('_');
        if (tail == std::string::npos || tail <= iso_prefix.size()) continue;
        iso_boxes.emplace(item.owner.substr(iso_prefix.size(), tail - iso_prefix.size()), item.shape.bound());
    }
    for (const auto& [ref, hull] : iso_void_boxes) iso_boxes.emplace(ref, hull);
    const std::vector<std::size_t> outer_sides = rear > 0 ? std::vector<std::size_t>{0, rear} : std::vector<std::size_t>{0};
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
    for (Item& item : board.fixed) {
        if (item.kind != ItemKind::pad || item.drill <= 0 || item.net == no_net) continue;
        const Box bound = item.shape.bound();
        const Point centre{(bound.x0 + bound.x1) / 2, (bound.y0 + bound.y1) / 2};
        for (std::size_t layer = item.first; layer <= item.last; ++layer) {
            const Layer& plane = board.rules.layers[layer];
            if (plane.kind != LayerKind::plane) continue;
            const std::optional<std::size_t> home = plane.region_at(centre);
            if (home && plane.regions[*home].net == item.net && plane.regions[*home].relief > 0)
                item.guard = std::max(item.guard, plane.regions[*home].relief + plane.regions[*home].clearance);
        }
    }
    board.validate();
    return board;
}

}
