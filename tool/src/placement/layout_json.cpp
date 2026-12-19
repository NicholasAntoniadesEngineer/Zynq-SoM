#include "schgen/layout_json.hpp"

#include "schgen/json_text.hpp"

#include <cmath>
#include <optional>

namespace schgen::layout {
namespace {

using json_text::array;
using json_text::boolean;
using json_text::integer;
using json_text::object;
using json_text::text_value;

inline constexpr std::size_t reserve_corners = 4;
const char* const schema_name = "schgen.layout-problem/15";
inline constexpr std::size_t point_fields = 2, disc_fields = 3, box_fields = 4;

std::string point_json(Point point) { return array({integer(point.x), integer(point.y)}); }

std::string points_json(const std::vector<Point>& points) {
    std::vector<std::string> out;
    for (const Point& point : points) out.push_back(point_json(point));
    return array(out);
}

std::string box_json(Box box) {
    return array({integer(box.x0), integer(box.y0), integer(box.x1), integer(box.y1)});
}

std::string disc_json(Disc disc) {
    return array({integer(disc.centre.x), integer(disc.centre.y), integer(disc.radius)});
}

std::string length_json(const std::optional<Nm>& length) { return length ? integer(*length) : std::string("null"); }

const char* category_name(Category category) {
    switch (category) {
    case Category::plane: return "plane";
    case Category::power: return "power";
    case Category::signal: break;
    }
    return "signal";
}

std::string variant_json(const Variant& variant) {
    std::vector<std::string> boxes, discs, pads;
    for (const auto& box : variant.court_boxes) boxes.push_back(box_json(box));
    for (const auto& disc : variant.court_discs) discs.push_back(disc_json(disc));
    for (const auto& pad : variant.pads) {
        std::vector<json_text::Field> fields{{"name", text_value(pad.name)},
                                                                {"centre", point_json(pad.centre)},
                                                                {"box", box_json(pad.box)},
                                                                {"through", boolean(pad.through)},
                                                                {"radius", integer(pad.radius)},
                                                                {"drill", integer(pad.drill)}};
        if (pad.land) fields.emplace_back("land", box_json(*pad.land));
        pads.push_back(object(fields));
    }
    return object({{"gate_box", box_json(variant.gate_box)},
                   {"body_box", box_json(variant.body_box)},
                   {"court_boxes", array(boxes)},
                   {"court_discs", array(discs)},
                   {"pads", array(pads)}});
}

const JsonNode& field(const JsonNode& node, const std::string& key, JsonKind kind) {
    const JsonNode* value = object_field(node, key);
    if (!value || value->kind != kind) throw LayoutError("layout: field " + key + " is missing or has the wrong type");
    return *value;
}

Nm whole(const JsonNode& node) {
    if (node.kind != JsonKind::Number || node.number_value != std::round(node.number_value) ||
        std::fabs(node.number_value) > constants::span_limit.value * constants::span_limit.value)
        throw LayoutError("layout: whole number required");
    return static_cast<Nm>(node.number_value);
}

const std::vector<JsonNode>& row(const JsonNode& node, std::size_t size) {
    if (node.kind != JsonKind::Array || node.array_value.size() != size)
        throw LayoutError("layout: array of " + std::to_string(size) + " numbers required");
    return node.array_value;
}

Point point_of(const JsonNode& node) {
    const auto& values = row(node, point_fields);
    return {whole(values.front()), whole(values.back())};
}

Box box_of(const JsonNode& node) {
    const auto& values = row(node, box_fields);
    return {whole(values[0]), whole(values[1]), whole(values[2]), whole(values.back())};
}

Disc disc_of(const JsonNode& node) {
    const auto& values = row(node, disc_fields);
    return {{whole(values[0]), whole(values[1])}, whole(values.back())};
}

bool flag(const JsonNode& node, const std::string& key) { return field(node, key, JsonKind::Bool).bool_value; }

std::optional<Nm> length_of(const JsonNode& node, const std::string& key) {
    const JsonNode* value = object_field(node, key);
    if (!value) throw LayoutError("layout: field " + key + " is missing");
    if (value->kind == JsonKind::Null) return std::nullopt;
    return whole(field(node, key, JsonKind::Number));
}

std::string text(const JsonNode& node, const std::string& key) {
    return field(node, key, JsonKind::String).string_value;
}

Variant variant_of(const JsonNode& node) {
    reject_unknown_keys(node, {"gate_box", "body_box", "court_boxes", "court_discs", "pads"}, "layout variant");
    Variant variant;
    variant.gate_box = box_of(field(node, "gate_box", JsonKind::Array));
    variant.body_box = box_of(field(node, "body_box", JsonKind::Array));
    for (const auto& entry : field(node, "court_boxes", JsonKind::Array).array_value)
        variant.court_boxes.push_back(box_of(entry));
    for (const auto& entry : field(node, "court_discs", JsonKind::Array).array_value)
        variant.court_discs.push_back(disc_of(entry));
    for (const auto& entry : field(node, "pads", JsonKind::Array).array_value) {
        reject_unknown_keys(entry, {"name", "centre", "box", "through", "radius", "drill", "land"}, "layout pad");
        PadShape pad{text(entry, "name"), point_of(field(entry, "centre", JsonKind::Array)),
                     box_of(field(entry, "box", JsonKind::Array)), flag(entry, "through"),
                     whole(field(entry, "radius", JsonKind::Number))};
        if (object_field(entry, "drill")) pad.drill = whole(field(entry, "drill", JsonKind::Number));
        if (object_field(entry, "land")) pad.land = box_of(field(entry, "land", JsonKind::Array));
        variant.pad_hull = variant.pad_hull ? united(*variant.pad_hull, pad.copper()) : pad.copper();
        variant.pads.push_back(std::move(pad));
    }
    index_names(variant);
    return variant;
}

Category category_of(const std::string& name) {
    if (name == "plane") return Category::plane;
    if (name == "power") return Category::power;
    if (name == "signal") return Category::signal;
    throw LayoutError("layout: unknown net category " + name);
}

Face face_of(const std::string& name) {
    if (name == "top") return Face::top;
    if (name == "bottom") return Face::bottom;
    throw LayoutError("layout: unknown face " + name);
}

std::string flags_json(const std::array<bool, edge_count>& flags) {
    std::vector<std::string> items;
    for (const bool flag : flags) items.push_back(boolean(flag));
    return array(items);
}

std::array<bool, edge_count> flags_of(const JsonNode& node) {
    if (node.array_value.size() != edge_count) throw LayoutError("layout: escape flags need one entry per side");
    std::array<bool, edge_count> flags{};
    for (std::size_t side = 0; side < edge_count; ++side) {
        if (node.array_value[side].kind != JsonKind::Bool) throw LayoutError("layout: escape flag is not a boolean");
        flags[side] = node.array_value[side].bool_value;
    }
    return flags;
}

std::string indices_json(const std::vector<std::size_t>& values) {
    std::vector<std::string> rows;
    for (const std::size_t value : values) rows.push_back(integer(static_cast<long long>(value)));
    return array(rows);
}

std::vector<std::size_t> indices_of(const JsonNode& node) {
    if (node.kind != JsonKind::Array) throw LayoutError("layout: index list required");
    std::vector<std::size_t> out;
    for (const auto& entry : node.array_value) {
        const Nm value = whole(entry);
        if (value < 0) throw LayoutError("layout: negative index");
        out.push_back(static_cast<std::size_t>(value));
    }
    return out;
}

std::size_t index_of(const JsonNode& node, const std::string& key) {
    const Nm value = whole(field(node, key, JsonKind::Number));
    if (value < 0) throw LayoutError("layout: negative index in " + key);
    return static_cast<std::size_t>(value);
}

const char* sense_name(Sense sense) { return sense == Sense::at_most ? "at_most" : "at_least"; }

Sense sense_of(const std::string& name) {
    if (name == "at_most") return Sense::at_most;
    if (name == "at_least") return Sense::at_least;
    throw LayoutError("layout: unknown bound sense " + name);
}

std::string constraints_json(const Constraints& rules) {
    std::vector<std::string> pad_gaps, soft_gaps, nearest_gaps, face_pairs, net_orders, group_gaps, spacing_limits;
    for (const auto& limit : rules.spacing_limits)
        spacing_limits.push_back(object({{"first", integer(static_cast<long long>(limit.first))},
                                         {"second", integer(static_cast<long long>(limit.second))},
                                         {"limit", integer(limit.limit)},
                                         {"source", text_value(limit.source)}}));
    const auto gap_json = [](const PadGap& rule) {
        return object({{"anchor", integer(static_cast<long long>(rule.anchor))},
                       {"member", integer(static_cast<long long>(rule.member))},
                       {"anchor_names", indices_json(rule.anchor_names)},
                       {"limit", integer(rule.limit)},
                       {"sense", text_value(sense_name(rule.sense))},
                       {"source", text_value(rule.source)},
                       {"rigid", boolean(rule.rigid)},
                       {"derived", boolean(rule.derived)},
                       {"reach", integer(rule.reach)},
                       {"same_face", boolean(rule.same_face)},
                       {"or_under", boolean(rule.or_under)},
                       {"first", boolean(rule.first)},
                       {"path", boolean(rule.path)},
                       {"member_names", indices_json(rule.member_names)},
                       {"track", integer(rule.track)}});
    };
    for (const auto& rule : rules.pad_gaps) pad_gaps.push_back(gap_json(rule));
    for (const auto& rule : rules.soft_gaps) soft_gaps.push_back(gap_json(rule));
    for (const auto& rule : rules.nearest_gaps)
        nearest_gaps.push_back(object({{"anchor", integer(static_cast<long long>(rule.anchor))},
                                       {"anchor_names", indices_json(rule.anchor_names)},
                                       {"members", indices_json(rule.members)},
                                       {"limit", integer(rule.limit)},
                                       {"same_face", boolean(rule.same_face)},
                                       {"source", text_value(rule.source)}}));
    for (const auto& rule : rules.face_pairs)
        face_pairs.push_back(object({{"first", integer(static_cast<long long>(rule.first))},
                                     {"second", integer(static_cast<long long>(rule.second))},
                                     {"source", text_value(rule.source)},
                                     {"or_under", boolean(rule.or_under)}}));
    for (const auto& rule : rules.net_orders)
        net_orders.push_back(object({{"anchor", integer(static_cast<long long>(rule.anchor))},
                                     {"lead", integer(static_cast<long long>(rule.lead))},
                                     {"anchor_names", indices_json(rule.anchor_names)},
                                     {"net", integer(rule.net)},
                                     {"rivals", indices_json(rule.rivals)},
                                     {"source", text_value(rule.source)}}));
    for (const auto& rule : rules.group_gaps)
        group_gaps.push_back(object({{"first", text_value(rule.first)},
                                     {"second", text_value(rule.second)},
                                     {"second_is_core", boolean(rule.second_is_core)},
                                     {"measure", text_value(rule.measure == GroupMeasure::hull_gap ? "hull_gap" : "centre_distance")},
                                     {"limit", integer(rule.limit)},
                                     {"sense", text_value(sense_name(rule.sense))},
                                     {"source", text_value(rule.source)}}));
    std::vector<std::string> taps;
    for (const auto& rule : rules.taps)
        taps.push_back(object({{"part", integer(static_cast<long long>(rule.part))},
                               {"pad", integer(static_cast<long long>(rule.pad))},
                               {"net", integer(rule.net)},
                               {"limit", integer(rule.limit)},
                               {"source", text_value(rule.source)}}));
    return object({{"taps", array(taps)},
                   {"pad_gaps", array(pad_gaps)},
                   {"soft_gaps", array(soft_gaps)},
                   {"nearest_gaps", array(nearest_gaps)},
                   {"face_pairs", array(face_pairs)},
                   {"net_orders", array(net_orders)},
                   {"group_gaps", array(group_gaps)},
                   {"spacing_limits", array(spacing_limits)},
                   {"connectors", object({{"overlap_slack", integer(rules.connectors.overlap_slack)},
                                          {"overmold_gap", integer(rules.connectors.overmold_gap)},
                                          {"boot_gap", integer(rules.connectors.boot_gap)},
                                          {"band_share", json_text::number(rules.connectors.band_share)}})}});
}

Constraints constraints_of(const JsonNode& node) {
    reject_unknown_keys(node, {"taps", "pad_gaps", "soft_gaps", "nearest_gaps", "face_pairs", "net_orders", "group_gaps", "spacing_limits", "connectors"},
                        "layout constraints");
    Constraints rules;
    const auto gap_of = [](const JsonNode& entry) {
        reject_unknown_keys(entry, {"anchor", "member", "anchor_names", "limit", "sense", "source", "rigid", "derived", "reach", "same_face", "or_under", "first", "path", "member_names", "track"},
                            "layout pad gap");
        return PadGap{index_of(entry, "anchor"), index_of(entry, "member"),
                      indices_of(field(entry, "anchor_names", JsonKind::Array)),
                      whole(field(entry, "limit", JsonKind::Number)), sense_of(text(entry, "sense")),
                      text(entry, "source"), flag(entry, "rigid"), flag(entry, "derived"),
                      whole(field(entry, "reach", JsonKind::Number)), flag(entry, "same_face"),
                      flag(entry, "or_under"), flag(entry, "first"), flag(entry, "path"),
                      indices_of(field(entry, "member_names", JsonKind::Array)), whole(field(entry, "track", JsonKind::Number))};
    };
    for (const auto& entry : field(node, "pad_gaps", JsonKind::Array).array_value) rules.pad_gaps.push_back(gap_of(entry));
    for (const auto& entry : field(node, "soft_gaps", JsonKind::Array).array_value) rules.soft_gaps.push_back(gap_of(entry));
    for (const auto& entry : field(node, "taps", JsonKind::Array).array_value) {
        reject_unknown_keys(entry, {"part", "pad", "net", "limit", "source"}, "layout test point rule");
        rules.taps.push_back({index_of(entry, "part"), index_of(entry, "pad"), static_cast<int>(whole(field(entry, "net", JsonKind::Number))),
                              whole(field(entry, "limit", JsonKind::Number)), text(entry, "source")});
    }
    for (const auto& entry : field(node, "nearest_gaps", JsonKind::Array).array_value) {
        reject_unknown_keys(entry, {"anchor", "anchor_names", "members", "limit", "same_face", "source"},
                            "layout nearest gap");
        rules.nearest_gaps.push_back({index_of(entry, "anchor"),
                                      indices_of(field(entry, "anchor_names", JsonKind::Array)),
                                      indices_of(field(entry, "members", JsonKind::Array)),
                                      whole(field(entry, "limit", JsonKind::Number)), flag(entry, "same_face"),
                                      text(entry, "source")});
    }
    for (const auto& entry : field(node, "face_pairs", JsonKind::Array).array_value) {
        reject_unknown_keys(entry, {"first", "second", "source", "or_under"}, "layout face pair");
        rules.face_pairs.push_back({index_of(entry, "first"), index_of(entry, "second"), text(entry, "source"),
                                    flag(entry, "or_under")});
    }
    for (const auto& entry : field(node, "net_orders", JsonKind::Array).array_value) {
        reject_unknown_keys(entry, {"anchor", "lead", "anchor_names", "net", "rivals", "source"}, "layout net order");
        rules.net_orders.push_back({index_of(entry, "anchor"), index_of(entry, "lead"),
                                    indices_of(field(entry, "anchor_names", JsonKind::Array)),
                                    static_cast<int>(whole(field(entry, "net", JsonKind::Number))),
                                    indices_of(field(entry, "rivals", JsonKind::Array)), text(entry, "source")});
    }
    for (const auto& entry : field(node, "group_gaps", JsonKind::Array).array_value) {
        reject_unknown_keys(entry, {"first", "second", "second_is_core", "measure", "limit", "sense", "source"},
                            "layout group gap");
        const std::string measure = text(entry, "measure");
        if (measure != "hull_gap" && measure != "centre_distance") throw LayoutError("layout: unknown group measure " + measure);
        rules.group_gaps.push_back({text(entry, "first"), text(entry, "second"), flag(entry, "second_is_core"),
                                    measure == "hull_gap" ? GroupMeasure::hull_gap : GroupMeasure::centre_distance,
                                    whole(field(entry, "limit", JsonKind::Number)), sense_of(text(entry, "sense")),
                                    text(entry, "source")});
    }
    for (const auto& entry : field(node, "spacing_limits", JsonKind::Array).array_value) {
        reject_unknown_keys(entry, {"first", "second", "limit", "source"}, "layout spacing limit");
        rules.spacing_limits.push_back({index_of(entry, "first"), index_of(entry, "second"),
                                        whole(field(entry, "limit", JsonKind::Number)), text(entry, "source")});
    }
    const JsonNode& connectors = field(node, "connectors", JsonKind::Object);
    reject_unknown_keys(connectors, {"overlap_slack", "overmold_gap", "boot_gap", "band_share"}, "layout connector rules");
    rules.connectors.overlap_slack = whole(field(connectors, "overlap_slack", JsonKind::Number));
    rules.connectors.overmold_gap = whole(field(connectors, "overmold_gap", JsonKind::Number));
    rules.connectors.boot_gap = whole(field(connectors, "boot_gap", JsonKind::Number));
    rules.connectors.band_share = field(connectors, "band_share", JsonKind::Number).number_value;
    return rules;
}

}

std::string document_json(const Problem& problem, const Placement& placement) {
    validate(problem, placement);
    std::vector<std::string> nets, footprints, parts, poses;
    for (const auto& net : problem.nets)
        nets.push_back(object({{"name", text_value(net.name)},
                               {"category", text_value(category_name(net.category))},
                               {"clearance", integer(net.clearance)},
                               {"pull", integer(net.pull)}}));
    for (const auto& footprint : problem.footprints)
        footprints.push_back(object({{"key", text_value(footprint.key)},
                                     {"flippable", boolean(footprint.flippable)},
                                     {"top", variant_json(footprint.top)},
                                     {"bottom", variant_json(footprint.bottom)}}));
    for (const auto& part : problem.parts) {
        std::vector<std::string> pad_nets;
        for (const int net : part.pad_nets) pad_nets.push_back(integer(net));
        parts.push_back(object({{"reference", text_value(part.reference)},
                                {"group", text_value(part.group)},
                                {"value", text_value(part.value)},
                                {"footprint_name", text_value(part.footprint_name)},
                                {"part_class", part.part_class ? text_value(std::string(part_class_name(*part.part_class)))
                                                               : "null"},
                                {"height", part.height ? integer(*part.height) : "null"},
                                {"footprint", integer(static_cast<long long>(part.footprint))},
                                {"pad_nets", array(pad_nets)},
                                {"fanout_pins", integer(part.fanout_pins)},
                                {"fanout_need", integer(part.fanout_need)},
                                {"spacing", integer(part.spacing)},
                                {"fanout_subject", boolean(part.fanout_subject)},
                                {"escape_top", flags_json(part.escape_top)},
                                {"escape_bottom", flags_json(part.escape_bottom)},
                                {"never_crowds", boolean(part.never_crowds)},
                                {"cluster_passive", boolean(part.cluster_passive)},
                                {"fixed", boolean(part.fixed)},
                                {"top_only", boolean(part.top_only)},
                                {"core_exempt", boolean(part.core_exempt)},
                                {"cohesion_member", boolean(part.cohesion_member)},
                                {"module", boolean(part.module)},
                                {"field_source", boolean(part.field_source)},
                                {"field_sensitive", boolean(part.field_sensitive)},
                                {"isolated", boolean(part.isolated)},
                                {"thermal_hot", boolean(part.thermal_hot)},
                                {"tie", text_value(tie_name(problem.ownership.empty() ? Tie::none : problem.ownership[parts.size()].tie))},
                                {"owner", integer(problem.ownership.empty() || !problem.ownership[parts.size()].owner
                                                      ? -1 : static_cast<long long>(*problem.ownership[parts.size()].owner))},
                                {"via_sites", points_json(part.via_sites)},
                                {"via_face", text_value(part.via_face == Face::top ? "top" : "bottom")},
                                {"connector", boolean(part.connector)},
                                {"overmold", boolean(part.overmold)},
                                {"access", length_json(part.access)},
                                {"access_front", length_json(part.access_front)},
                                {"plug_width", length_json(part.plug_width)},
                                {"mouth", part.mouth ? point_json(*part.mouth) : "null"},
                                {"plug", part.plug ? object({{"mouth", point_json(part.plug->mouth)},
                                                             {"rear_mouth", point_json(part.plug->rear_mouth)},
                                                             {"depth", integer(part.plug->depth)},
                                                             {"width", integer(part.plug->width)},
                                                             {"clear_height", integer(part.plug->clear_height)}})
                                                   : "null"},
                                {"edge", part.edge ? object({{"mouth", point_json(part.edge->mouth)},
                                                             {"rear_mouth", point_json(part.edge->rear_mouth)},
                                                             {"reach", integer(part.edge->reach)},
                                                             {"seat", integer(part.edge->seat)}})
                                                   : "null"},
                                {"corner", part.corner ? object({{"east", boolean(part.corner->east)},
                                                                 {"south", boolean(part.corner->south)},
                                                                 {"inset", point_json(part.corner->inset)},
                                                                 {"grid", integer(part.corner->grid)}})
                                                       : "null"}}));
    }
    for (const auto& pose : placement)
        poses.push_back(object({{"at", point_json(pose.at)},
                                {"turn", integer(static_cast<int>(pose.turn))},
                                {"face", text_value(pose.face == Face::top ? "top" : "bottom")}}));
    std::vector<std::string> obstacles;
    for (const auto& obstacle : problem.obstacles)
        obstacles.push_back(object({{"box", box_json(obstacle.box)},
                                    {"disc", obstacle.disc ? disc_json(*obstacle.disc) : "null"},
                                    {"top", boolean(obstacle.top)},
                                    {"bottom", boolean(obstacle.bottom)},
                                    {"net", integer(obstacle.net)}}));
    std::vector<std::string> reserves;
    for (const auto& reserve : problem.reserves)
        reserves.push_back(object({{"box", box_json(reserve.box)},
                                   {"members", indices_json(reserve.members)},
                                   {"source", text_value(reserve.source)},
                                   {"top", boolean(reserve.top)},
                                   {"bottom", boolean(reserve.bottom)},
                                   {"guests", indices_json(reserve.guests)},
                                   {"pour", reserve.pour
                                                ? object({{"owner", integer(static_cast<Nm>(reserve.pour->owner))},
                                                          {"local", array({json_text::number(reserve.pour->local[0]),
                                                                           json_text::number(reserve.pour->local[1]),
                                                                           json_text::number(reserve.pour->local[2]),
                                                                           json_text::number(reserve.pour->local[3])})},
                                                          {"edge_back", json_text::number(reserve.pour->edge_back)},
                                                          {"mirror", boolean(reserve.pour->mirror)}})
                                                : std::string("null")}}));
    const Board& board = problem.board;
    std::vector<std::pair<std::string, std::string>> board_fields{
        {"origin", point_json(board.origin)},
        {"width", integer(board.width)},
        {"height", integer(board.height)},
        {"module_core", board.module_core ? box_json(*board.module_core) : "null"},
        {"module_body", board.module_body ? box_json(*board.module_body) : "null"}};
    if (board.fixed_outline) board_fields.emplace_back("fixed_outline", "true");
    return json_text::pretty(object({
        {"schema", text_value(schema_name)},
        {"unit", text_value("nm")},
        {"board", object(std::move(board_fields))},
        {"rules", object({{"compare_guard", integer(problem.rules.compare_guard)},
                          {"group_guard", integer(problem.rules.group_guard)},
                          {"module_clearance", integer(problem.rules.module_clearance)},
                          {"module_stack_height", integer(problem.rules.module_stack_height)},
                          {"tall_module_clearance", integer(problem.rules.tall_module_clearance)},
                          {"copper_clearance", integer(problem.rules.copper_clearance)},
                          {"edge_clearance", integer(problem.rules.edge_clearance)},
                          {"edge_setback", integer(problem.rules.edge_setback)},
                          {"plane_margin", integer(problem.rules.plane_margin)},
                          {"via_pad", integer(problem.rules.via_pad)},
                          {"via_ground", integer(problem.rules.via_ground)},
                          {"via_hole", integer(problem.rules.via_hole)},
                          {"via_edge", integer(problem.rules.via_edge)},
                          {"via_net", integer(problem.rules.via_net)},
                          {"exit_width", integer(problem.rules.exit_width)},
                          {"exit_reach", integer(problem.rules.exit_reach)},
                          {"exit_crowd", integer(problem.rules.exit_crowd)},
                          {"exit_via", integer(problem.rules.exit_via)},
                          {"exit_drill", integer(problem.rules.exit_drill)},
                          {"exit_pins", integer(static_cast<long long>(problem.rules.exit_pins))},
                          {"dispersion_limit", json_text::number(problem.rules.dispersion_limit)},
                          {"dispersion_floor", integer(static_cast<long long>(problem.rules.dispersion_floor))}})},
        {"nets", array(nets)},
        {"footprints", array(footprints)},
        {"parts", array(parts)},
        {"obstacles", array(obstacles)},
        {"reserves", array(reserves)},
        {"constraints", constraints_json(problem.constraints)},
        {"placement", array(poses)}}));
}

Document read_document(const JsonNode& root) {
    reject_unknown_keys(root, {"schema", "unit", "board", "rules", "nets", "footprints", "parts", "obstacles",
                               "reserves", "constraints", "placement"},
                        "layout document");
    if (text(root, "schema") != schema_name || text(root, "unit") != "nm")
        throw LayoutError("layout: unsupported document schema or unit");
    Document document;
    Problem& problem = document.problem;
    const JsonNode& board = field(root, "board", JsonKind::Object);
    reject_unknown_keys(board, {"origin", "width", "height", "module_core", "module_body", "fixed_outline"}, "layout board");
    problem.board.origin = point_of(field(board, "origin", JsonKind::Array));
    problem.board.width = whole(field(board, "width", JsonKind::Number));
    problem.board.height = whole(field(board, "height", JsonKind::Number));
    if (const JsonNode* fixed = object_field(board, "fixed_outline")) {
        if (fixed->kind != JsonKind::Bool) throw LayoutError("layout: field fixed_outline must be boolean");
        problem.board.fixed_outline = fixed->bool_value;
    }
    const JsonNode* core = object_field(board, "module_core");
    if (!core) throw LayoutError("layout: field module_core is missing");
    if (core->kind != JsonKind::Null) problem.board.module_core = box_of(*core);
    const JsonNode* body = object_field(board, "module_body");
    if (!body) throw LayoutError("layout: field module_body is missing");
    if (body->kind != JsonKind::Null) problem.board.module_body = box_of(*body);
    const JsonNode& rules = field(root, "rules", JsonKind::Object);
    reject_unknown_keys(rules, {"compare_guard", "group_guard", "module_clearance", "module_stack_height",
                                "tall_module_clearance", "copper_clearance",
                                "edge_clearance", "edge_setback", "plane_margin", "dispersion_limit",
                                "via_pad", "via_ground", "via_hole", "via_edge", "via_net",
                                "exit_width", "exit_reach", "exit_crowd", "exit_via", "exit_drill", "exit_pins",
                                "dispersion_floor"},
                        "layout rules");
    problem.rules.compare_guard = whole(field(rules, "compare_guard", JsonKind::Number));
    problem.rules.group_guard = whole(field(rules, "group_guard", JsonKind::Number));
    problem.rules.copper_clearance = whole(field(rules, "copper_clearance", JsonKind::Number));
    problem.rules.edge_clearance = whole(field(rules, "edge_clearance", JsonKind::Number));
    problem.rules.edge_setback = whole(field(rules, "edge_setback", JsonKind::Number));
    problem.rules.plane_margin = whole(field(rules, "plane_margin", JsonKind::Number));
    if (object_field(rules, "via_pad")) {
        problem.rules.via_pad = whole(field(rules, "via_pad", JsonKind::Number));
        problem.rules.via_ground = whole(field(rules, "via_ground", JsonKind::Number));
        problem.rules.via_hole = whole(field(rules, "via_hole", JsonKind::Number));
        problem.rules.via_edge = whole(field(rules, "via_edge", JsonKind::Number));
        problem.rules.via_net = static_cast<int>(whole(field(rules, "via_net", JsonKind::Number)));
    }
    if (object_field(rules, "exit_reach")) {
        problem.rules.exit_width = whole(field(rules, "exit_width", JsonKind::Number));
        problem.rules.exit_reach = whole(field(rules, "exit_reach", JsonKind::Number));
        problem.rules.exit_crowd = whole(field(rules, "exit_crowd", JsonKind::Number));
        problem.rules.exit_via = whole(field(rules, "exit_via", JsonKind::Number));
        problem.rules.exit_drill = whole(field(rules, "exit_drill", JsonKind::Number));
        problem.rules.exit_pins = static_cast<std::size_t>(whole(field(rules, "exit_pins", JsonKind::Number)));
    }
    problem.rules.module_clearance = whole(field(rules, "module_clearance", JsonKind::Number));
    problem.rules.module_stack_height = whole(field(rules, "module_stack_height", JsonKind::Number));
    problem.rules.tall_module_clearance = whole(field(rules, "tall_module_clearance", JsonKind::Number));
    problem.rules.dispersion_limit = field(rules, "dispersion_limit", JsonKind::Number).number_value;
    problem.rules.dispersion_floor = static_cast<std::size_t>(whole(field(rules, "dispersion_floor", JsonKind::Number)));
    for (const auto& entry : field(root, "nets", JsonKind::Array).array_value) {
        reject_unknown_keys(entry, {"name", "category", "clearance", "pull"}, "layout net");
        problem.nets.push_back({text(entry, "name"), category_of(text(entry, "category")),
                                whole(field(entry, "clearance", JsonKind::Number)), {},
                                static_cast<int>(whole(field(entry, "pull", JsonKind::Number)))});
    }
    for (const auto& entry : field(root, "footprints", JsonKind::Array).array_value) {
        reject_unknown_keys(entry, {"key", "flippable", "top", "bottom"}, "layout footprint");
        problem.footprints.push_back({text(entry, "key"), flag(entry, "flippable"),
                                      variant_of(field(entry, "top", JsonKind::Object)),
                                      variant_of(field(entry, "bottom", JsonKind::Object))});
    }
    for (const auto& entry : field(root, "parts", JsonKind::Array).array_value) {
        reject_unknown_keys(entry, {"reference", "group", "value", "footprint_name", "part_class", "height", "footprint", "pad_nets",
                                    "fanout_pins", "fanout_need", "spacing", "fanout_subject", "escape_top",
                                    "escape_bottom", "never_crowds",
                                    "cluster_passive", "fixed", "top_only", "core_exempt", "cohesion_member", "module",
                                    "field_source", "field_sensitive", "isolated", "thermal_hot", "connector", "overmold", "access", "access_front", "plug_width", "mouth", "plug",
                                    "edge", "corner", "tie", "owner", "via_sites", "via_face"},
                            "layout part");
        Part part;
        part.reference = text(entry, "reference");
        part.group = text(entry, "group");
        part.value = text(entry, "value");
        part.footprint_name = text(entry, "footprint_name");
        const JsonNode* part_class = object_field(entry, "part_class");
        if (!part_class) throw LayoutError("layout: field part_class is missing");
        if (part_class->kind != JsonKind::Null) part.part_class = part_class_named(text(entry, "part_class"));
        const JsonNode* height = object_field(entry, "height");
        if (!height) throw LayoutError("layout: field height is missing");
        if (height->kind != JsonKind::Null) part.height = whole(field(entry, "height", JsonKind::Number));
        part.footprint = static_cast<std::size_t>(whole(field(entry, "footprint", JsonKind::Number)));
        part.fanout_pins = static_cast<int>(whole(field(entry, "fanout_pins", JsonKind::Number)));
        part.fanout_need = whole(field(entry, "fanout_need", JsonKind::Number));
        part.spacing = whole(field(entry, "spacing", JsonKind::Number));
        part.fanout_subject = flag(entry, "fanout_subject");
        part.escape_top = flags_of(field(entry, "escape_top", JsonKind::Array));
        part.escape_bottom = flags_of(field(entry, "escape_bottom", JsonKind::Array));
        part.never_crowds = flag(entry, "never_crowds");
        part.cluster_passive = flag(entry, "cluster_passive");
        part.fixed = flag(entry, "fixed");
        part.top_only = flag(entry, "top_only");
        part.core_exempt = flag(entry, "core_exempt");
        part.cohesion_member = flag(entry, "cohesion_member");
        part.module = flag(entry, "module");
        part.field_source = flag(entry, "field_source");
        part.field_sensitive = flag(entry, "field_sensitive");
        if (object_field(entry, "isolated")) part.isolated = flag(entry, "isolated");
        if (object_field(entry, "thermal_hot")) part.thermal_hot = flag(entry, "thermal_hot");
        Ownership ownership;
        const std::string tie = text(entry, "tie");
        for (const Tie candidate : {Tie::none, Tie::contract, Tie::authored, Tie::released, Tie::signal, Tie::rail, Tie::shared, Tie::bridge, Tie::path,
                                    Tie::unattached})
            if (tie == tie_name(candidate)) ownership.tie = candidate;
        if (tie != tie_name(ownership.tie)) throw LayoutError("layout: unknown ownership tie " + tie);
        const Nm owner = whole(field(entry, "owner", JsonKind::Number));
        if (owner >= 0) ownership.owner = static_cast<std::size_t>(owner);
        problem.ownership.push_back(ownership);
        if (object_field(entry, "via_sites")) {
            for (const auto& site : field(entry, "via_sites", JsonKind::Array).array_value) part.via_sites.push_back(point_of(site));
            part.via_face = text(entry, "via_face") == "top" ? Face::top : Face::bottom;
        }
        part.connector = flag(entry, "connector");
        part.overmold = flag(entry, "overmold");
        part.access = length_of(entry, "access");
        part.access_front = length_of(entry, "access_front");
        part.plug_width = length_of(entry, "plug_width");
        const JsonNode* mouth = object_field(entry, "mouth");
        if (!mouth) throw LayoutError("layout: field mouth is missing");
        if (mouth->kind != JsonKind::Null) part.mouth = point_of(*mouth);
        const JsonNode* plug = object_field(entry, "plug");
        if (!plug) throw LayoutError("layout: field plug is missing");
        if (plug->kind != JsonKind::Null) {
            reject_unknown_keys(*plug, {"mouth", "rear_mouth", "depth", "width", "clear_height"}, "layout plug rule");
            part.plug = PlugRule{point_of(field(*plug, "mouth", JsonKind::Array)), point_of(field(*plug, "rear_mouth", JsonKind::Array)),
                                 whole(field(*plug, "depth", JsonKind::Number)), whole(field(*plug, "width", JsonKind::Number)),
                                 whole(field(*plug, "clear_height", JsonKind::Number))};
        }
        const JsonNode* edge = object_field(entry, "edge");
        if (!edge) throw LayoutError("layout: field edge is missing");
        if (edge->kind != JsonKind::Null) {
            reject_unknown_keys(*edge, {"mouth", "rear_mouth", "reach", "seat"}, "layout edge rule");
            part.edge = EdgeRule{point_of(field(*edge, "mouth", JsonKind::Array)),
                                 point_of(field(*edge, "rear_mouth", JsonKind::Array)),
                                 whole(field(*edge, "reach", JsonKind::Number)),
                                 whole(field(*edge, "seat", JsonKind::Number))};
        }
        const JsonNode* corner = object_field(entry, "corner");
        if (!corner) throw LayoutError("layout: field corner is missing");
        if (corner->kind != JsonKind::Null) {
            reject_unknown_keys(*corner, {"east", "south", "inset", "grid"}, "layout corner rule");
            part.corner = CornerRule{flag(*corner, "east"), flag(*corner, "south"),
                                     point_of(field(*corner, "inset", JsonKind::Array)),
                                     whole(field(*corner, "grid", JsonKind::Number))};
        }
        const std::size_t index = problem.parts.size();
        for (const auto& net : field(entry, "pad_nets", JsonKind::Array).array_value) {
            const Nm value = whole(net);
            if (value != no_net && (value < 0 || static_cast<std::size_t>(value) >= problem.nets.size()))
                throw LayoutError("layout: part " + part.reference + " names no net");
            if (value != no_net)
                problem.nets[static_cast<std::size_t>(value)].pins.push_back({index, part.pad_nets.size()});
            part.pad_nets.push_back(static_cast<int>(value));
        }
        problem.parts.push_back(std::move(part));
    }
    for (const auto& entry : field(root, "obstacles", JsonKind::Array).array_value) {
        reject_unknown_keys(entry, {"box", "disc", "top", "bottom", "net"}, "layout obstacle");
        Obstacle obstacle;
        obstacle.box = box_of(field(entry, "box", JsonKind::Array));
        const JsonNode* disc = object_field(entry, "disc");
        if (!disc) throw LayoutError("layout: field disc is missing");
        if (disc->kind != JsonKind::Null) obstacle.disc = disc_of(*disc);
        obstacle.top = flag(entry, "top");
        obstacle.bottom = flag(entry, "bottom");
        const Nm net = whole(field(entry, "net", JsonKind::Number));
        if (net != no_net && (net < 0 || static_cast<std::size_t>(net) >= problem.nets.size()))
            throw LayoutError("layout: obstacle names no net");
        obstacle.net = static_cast<int>(net);
        problem.obstacles.push_back(obstacle);
    }
    for (const auto& entry : field(root, "reserves", JsonKind::Array).array_value) {
        reject_unknown_keys(entry, {"box", "members", "source", "top", "bottom", "guests", "pour"}, "layout reserve");
        Reserve reserve{box_of(field(entry, "box", JsonKind::Array)),
                        indices_of(field(entry, "members", JsonKind::Array)), text(entry, "source"),
                        flag(entry, "top"), flag(entry, "bottom")};
        reserve.guests = indices_of(field(entry, "guests", JsonKind::Array));
        const JsonNode* pour = object_field(entry, "pour");
        if (!pour) throw LayoutError("layout: field pour is missing");
        if (pour->kind != JsonKind::Null) {
            reject_unknown_keys(*pour, {"owner", "local", "edge_back", "mirror"}, "layout pour");
            const auto& local = field(*pour, "local", JsonKind::Array).array_value;
            if (local.size() != reserve_corners) throw LayoutError("layout: a pour needs four local bounds");
            PourRule rule;
            rule.owner = static_cast<std::size_t>(whole(field(*pour, "owner", JsonKind::Number)));
            for (std::size_t index = 0; index < reserve_corners; ++index) rule.local[index] = local[index].number_value;
            rule.edge_back = field(*pour, "edge_back", JsonKind::Number).number_value;
            rule.mirror = flag(*pour, "mirror");
            reserve.pour = rule;
        }
        problem.reserves.push_back(std::move(reserve));
    }
    problem.constraints = constraints_of(field(root, "constraints", JsonKind::Object));
    for (const auto& entry : field(root, "placement", JsonKind::Array).array_value) {
        reject_unknown_keys(entry, {"at", "turn", "face"}, "layout pose");
        const Nm turn = whole(field(entry, "turn", JsonKind::Number));
        if (turn < 0 || turn >= turn_count) throw LayoutError("layout: turn out of range");
        document.placement.push_back({point_of(field(entry, "at", JsonKind::Array)), static_cast<Turn>(turn),
                                      face_of(text(entry, "face"))});
    }
    validate(problem, document.placement);
    return document;
}

}
