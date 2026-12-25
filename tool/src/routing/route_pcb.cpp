#include "route_pcb_internal.hpp"

#include <algorithm>
#include <cmath>

namespace schgen::route {

namespace pcb_detail {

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
    shape.core = {turned(-half_x, -half_y, degrees, at), turned(half_x, -half_y, degrees, at),
                  turned(half_x, half_y, degrees, at), turned(-half_x, half_y, degrees, at)};
    shape.count = core_limit;
    shape.radius = radius;
    return shape;
}

Shape turned_box(const Box& box, double angle, const Frame& home) {
    Shape shape;
    shape.core = {turned(layout::to_mm(box.x0), layout::to_mm(box.y0), angle, home),
                  turned(layout::to_mm(box.x1), layout::to_mm(box.y0), angle, home),
                  turned(layout::to_mm(box.x1), layout::to_mm(box.y1), angle, home),
                  turned(layout::to_mm(box.x0), layout::to_mm(box.y1), angle, home)};
    shape.count = core_limit;
    return shape;
}

int net_index(const Sexpr& node, const std::map<int, int>& net_of) {
    const Sexpr* net = child(node, "net");
    if (!net) return no_net;
    const auto found = net_of.find(static_cast<int>(need(*net, 1, "net reference")));
    return found == net_of.end() ? no_net : found->second;
}

const JsonNode& member(const JsonNode& node, const std::string& key, const std::string& where) {
    const JsonNode* found = object_field(node, key);
    if (!found) throw RouteError("route: the project file has no '" + key + "' in " + where);
    return *found;
}

Nm length(const JsonNode& node, const std::string& key, const std::string& where) {
    const JsonNode& value = member(node, key, where);
    if (value.kind != JsonKind::Number)
        throw RouteError("route: '" + key + "' in " + where + " of the project file is not a number");
    return nm(value.number_value);
}

void widen_box(std::optional<Box>& dst, Box box) {
    dst = dst ? layout::united(*dst, box) : box;
}

void widen_box_point(std::optional<Box>& dst, Point pt) {
    widen_box(dst, Box{pt.x, pt.y, pt.x, pt.y});
}

Box clamp_box(const Box& raw, const Box& bounds) {
    return {std::max(raw.x0, bounds.x0), std::max(raw.y0, bounds.y0),
            std::min(raw.x1, bounds.x1), std::min(raw.y1, bounds.y1)};
}

void sort_unique_ints(std::vector<int>& vec) {
    std::sort(vec.begin(), vec.end());
    vec.erase(std::unique(vec.begin(), vec.end()), vec.end());
}

bool boxes_overlap(const Box& a, const Box& b) {
    return a.x1 > b.x0 && a.x0 < b.x1 && a.y1 > b.y0 && a.y0 < b.y1;
}

bool box_center_inside(const Box& inner, const Box& outer) {
    const Nm cx = (inner.x0 + inner.x1) / 2;
    const Nm cy = (inner.y0 + inner.y1) / 2;
    return cx >= outer.x0 && cx <= outer.x1 && cy >= outer.y0 && cy <= outer.y1;
}

bool pad_center_inside_box(const Item& item, const Box& body) {
    const Box pbox = item.shape.bound();
    const Point pcentre{(pbox.x0 + pbox.x1) / 2, (pbox.y0 + pbox.y1) / 2};
    return pcentre.x > body.x0 && pcentre.x < body.x1 && pcentre.y > body.y0 && pcentre.y < body.y1;
}

bool is_plane_net(const Board& board, int net) {
    if (net == no_net) return false;
    return std::any_of(board.rules.layers.begin(), board.rules.layers.end(),
                       [&](const Layer& layer) { return layer.kind == LayerKind::plane && layer.carries(net); });
}

}

namespace {

using namespace pcb_detail;

void apply_plated_pad_thermal_guards(Board& board) {
    for (Item& item : board.fixed) {
        if (item.kind != ItemKind::pad || item.drill <= 0 || item.net == no_net) continue;
        const Box bound = item.shape.bound();
        const Point centre{(bound.x0 + bound.x1) / 2, (bound.y0 + bound.y1) / 2};
        for (std::size_t layer = item.first; layer <= item.last; ++layer) {
            const Layer& plane = board.rules.layers[layer];
            if (plane.kind != LayerKind::plane) continue;
            const std::optional<std::size_t> home = plane.region_at(centre);
            if (home && plane.regions[*home].net == item.net && plane.regions[*home].relief > 0)
                item.guard = std::max(item.guard, plane.regions[*home].relief + plane.regions[*home].clearance +
                                                      plane.regions[*home].least);
        }
    }
}

}

Board board_from_pcb(const Sexpr& pcb, const JsonNode& project, ReadNotes* notes) {
    ReadNotes local;
    ReadNotes& read = notes ? *notes : local;
    Board board;
    const std::map<std::string, std::size_t> layer_of = parse_layers_and_stackup(pcb, board);
    const std::map<int, int> net_of = parse_nets_and_rules(pcb, project, board);
    const std::size_t rear = board.rules.layers.size() - 1;
    const std::vector<std::size_t> outer_sides = rear > 0 ? std::vector<std::size_t>{0, rear} : std::vector<std::size_t>{0};
    parse_board_outline(pcb, board);
    const std::vector<PendingBodyKo> pending_body_kos = parse_footprints(pcb, net_of, outer_sides, board, read);
    parse_fixed_tracks(pcb, layer_of, net_of, board, read);
    parse_fixed_vias(pcb, layer_of, net_of, board, read);
    const std::map<std::string, Box> iso_void_boxes = parse_zones(pcb, layer_of, net_of, board, read);
    emit_body_keepouts(pending_body_kos, board);
    const std::map<std::string, Box> iso_boxes = collect_and_emit_iso_outer_keepouts(iso_void_boxes, outer_sides, board);
    emit_iso_bridge_keepouts(iso_boxes, board);
    apply_plated_pad_thermal_guards(board);
    board.validate();
    return board;
}

}
