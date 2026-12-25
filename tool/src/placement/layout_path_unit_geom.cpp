#include "layout_path_unit_internal.hpp"

namespace schgen::layout {

bool protected_heavy_link(const Problem& problem, const PadGap& rule) {
    if (!rule.path) return false;
    const Part& first = problem.parts[rule.anchor];
    const Part& second = problem.parts[rule.member];
    const auto is_connector = [](const Part& part) {
        return part.connector || part.part_class == PartClass::connector || part.part_class == PartClass::header;
    };
    const auto is_fuse_or_shunt = [](const Part& part) {
        return part.part_class == PartClass::fuse || part.part_class == PartClass::resistor;
    };
    const auto is_ic = [](const Part& part) { return part.part_class == PartClass::integrated_circuit; };
    const auto is_inductor = [](const Part& part) {
        return part.part_class == PartClass::inductor || part.field_source;
    };
    if (rule.track >= static_cast<Nm>(path_unit_detail::heavy_path_track_min.value) &&
        ((is_connector(first) && is_fuse_or_shunt(second)) || (is_connector(second) && is_fuse_or_shunt(first))))
        return true;
    return (is_ic(first) && is_inductor(second)) || (is_ic(second) && is_inductor(first));
}

namespace path_unit_detail {

Box pads_at(const Problem& problem, std::size_t part, const Pose& pose, const std::vector<std::size_t>& names) {
    const Variant& variant = problem.footprints[problem.parts[part].footprint].on(pose.face);
    std::optional<Box> box;
    const auto add = [&](const Box& local) {
        const Box at = placed(local, pose.at, pose.turn);
        box = box ? united(*box, at) : at;
    };
    if (names.empty())
        for (const Box& local : variant.name_boxes) add(local);
    else
        for (const std::size_t name : names) add(variant.name_boxes[name]);
    if (!box) throw LayoutError("layout: " + problem.parts[part].reference + " has no pad to measure a heavy-current link from");
    return *box;
}

Point middle(const Box& box) { return {(box.x0 + box.x1) / 2, (box.y0 + box.y1) / 2}; }

double apart(Point first, Point second) {
    return std::hypot(static_cast<double>(first.x - second.x), static_cast<double>(first.y - second.y));
}

Nm on_grid(Nm value, Nm pitch) { return value - ((value % pitch) + pitch) % pitch; }

const std::vector<std::size_t>& names_of(const PadGap& rule, std::size_t part) {
    return part == rule.member ? rule.member_names : rule.anchor_names;
}

std::size_t other_end(const PadGap& rule, std::size_t part) { return part == rule.member ? rule.anchor : rule.member; }

std::string millimetres(Nm value) {
    std::ostringstream out;
    out << std::fixed << std::setprecision(2) << to_mm(value) << " mm";
    return out.str();
}

bool stays(const Part& item) { return item.fixed || item.connector || item.edge || item.module || item.corner; }

Side nearest_side(const Board& board, const Box& box) {
    const Point at = middle(box);
    const Box outline = board.outline();
    const std::array<std::pair<Nm, Side>, 4> reach{
        std::pair<Nm, Side>{at.y - outline.y0, Side::north}, {outline.y1 - at.y, Side::south},
        {at.x - outline.x0, Side::west}, {outline.x1 - at.x, Side::east}};
    return std::min_element(reach.begin(), reach.end())->second;
}

std::optional<std::size_t> inductor_sw_slot(const Problem& problem, const PadGap& rule, std::size_t inductor,
                                            std::size_t ic, Face face) {
    const Part& ind_part = problem.parts[inductor];
    const Part& ic_part = problem.parts[ic];
    if (ind_part.part_class != PartClass::inductor || ic_part.part_class != PartClass::integrated_circuit ||
        face_neutral(problem, inductor))
        return std::nullopt;
    const Variant& ind_var = problem.footprints[ind_part.footprint].on(face);
    if (ind_var.name_boxes.size() != 2) return std::nullopt;
    const std::vector<std::size_t>& ind_names = names_of(rule, inductor);
    if (ind_names.size() == 1) return ind_names.front();
    std::array<bool, 2> shares{};
    for (std::size_t pad = 0; pad < ind_var.pads.size(); ++pad) {
        const int net = ind_part.pad_nets[pad];
        if (net == no_net || problem.nets[static_cast<std::size_t>(net)].category == Category::plane) continue;
        if (std::find(ic_part.pad_nets.begin(), ic_part.pad_nets.end(), net) == ic_part.pad_nets.end()) continue;
        const auto found = std::find(ind_var.names.begin(), ind_var.names.end(), ind_var.pads[pad].name);
        if (found != ind_var.names.end()) {
            const auto slot = static_cast<std::size_t>(found - ind_var.names.begin());
            if (slot < 2) shares[slot] = true;
        }
    }
    if (shares[0] != shares[1]) return shares[0] ? std::size_t{0} : std::size_t{1};
    return std::nullopt;
}

std::vector<PathWork> components_of_rules(std::size_t count, const std::vector<const PadGap*>& selected,
                                          bool allow_exile, bool allow_fallback) {
    std::vector<std::size_t> parent(count);
    for (std::size_t i = 0; i < count; ++i) parent[i] = i;
    const auto find = [&](std::size_t p) {
        while (parent[p] != p) p = parent[p] = parent[parent[p]];
        return p;
    };
    std::vector<char> used(count, 0);
    for (const PadGap* rule : selected) {
        used[rule->anchor] = used[rule->member] = 1;
        const std::size_t a = find(rule->anchor), b = find(rule->member);
        parent[std::max(a, b)] = std::min(a, b);
    }
    std::map<std::size_t, PathWork> by_root;
    for (std::size_t p = 0; p < count; ++p)
        if (used[p]) {
            PathWork& entry = by_root[find(p)];
            entry.group.push_back(p);
            entry.allow_exile = allow_exile;
            entry.allow_fallback = allow_fallback;
        }
    for (const PadGap* rule : selected) by_root[find(rule->anchor)].rules.push_back(rule);
    std::vector<PathWork> out;
    for (auto& [root, item] : by_root) out.push_back(std::move(item));
    return out;
}

std::vector<Box> placed_name_boxes(const Problem& problem, std::size_t part, const Pose& pose,
                                   const std::vector<std::size_t>& names) {
    const Variant& var = problem.footprints[problem.parts[part].footprint].on(pose.face);
    std::vector<Box> boxes;
    if (names.empty()) {
        boxes.reserve(var.name_boxes.size());
        for (const Box& box : var.name_boxes) boxes.push_back(placed(box, pose.at, pose.turn));
    } else {
        boxes.reserve(names.size());
        for (const std::size_t name : names) boxes.push_back(placed(var.name_boxes[name], pose.at, pose.turn));
    }
    return boxes;
}

std::vector<Box> turned_name_boxes(const Variant& var, Turn turn, const std::vector<std::size_t>& names) {
    std::vector<Box> boxes;
    if (names.empty()) {
        boxes.reserve(var.name_boxes.size());
        for (const Box& box : var.name_boxes) boxes.push_back(turned(box, turn));
    } else {
        boxes.reserve(names.size());
        for (const std::size_t name : names) boxes.push_back(turned(var.name_boxes[name], turn));
    }
    return boxes;
}

Nm fast_squared_gap(const std::vector<Box>& first_boxes, const std::vector<Box>& local_boxes, Point at) {
    Nm best = std::numeric_limits<Nm>::max();
    for (const Box& first : first_boxes)
        for (const Box& local : local_boxes)
            best = std::min(best, squared_gap(first, shifted(local, at)));
    return best;
}

bool pose_less(const Pose& a, const Pose& b) {
    return std::tie(a.at.x, a.at.y, a.turn, a.face) < std::tie(b.at.x, b.at.y, b.turn, b.face);
}

double rule_weight(const UnitState& state, const PadGap* rule) {
    return static_cast<double>(std::max(rule->track, state.floor));
}

bool rule_senses(const UnitState& state, const PadGap* rule) {
    const auto& own_rules = state.item.rules;
    return rule->track == 0 && state.shared.member[rule->member] &&
           std::none_of(own_rules.begin(), own_rules.end(), [&](const PadGap* other) {
               return other->track > 0 && (other->anchor == rule->member || other->member == rule->member);
           });
}

bool rule_active(const UnitState& state, std::size_t index) {
    const PadGap& rule = *state.item.rules[index];
    const Problem& problem = state.shared.problem;
    const auto& member = state.shared.member;
    return !state.cut_rule[index] && !(member[rule.member] && state.exiled.count(problem.parts[rule.member].group)) &&
           !(member[rule.anchor] && state.exiled.count(problem.parts[rule.anchor].group));
}

std::string lead_group_of(const UnitState& state) {
    std::string lead;
    const PadGap* heaviest = nullptr;
    const auto& own_rules = state.item.rules;
    for (std::size_t index = 0; index < own_rules.size(); ++index) {
        const PadGap* rule = own_rules[index];
        if (!rule_active(state, index) || state.shared.member[rule->anchor]) continue;
        if (!heaviest || rule_weight(state, rule) > rule_weight(state, heaviest)) heaviest = rule;
    }
    if (heaviest) return state.shared.problem.parts[heaviest->member].group;
    std::size_t most = 0;
    for (const auto& [subsystem, parts] : state.share)
        if (!state.exiled.count(subsystem) && parts > most) {
            most = parts;
            lead = subsystem;
        }
    return lead;
}

std::string ranked_refusals(const UnitState& state) {
    std::vector<std::pair<std::size_t, std::string>> order;
    for (const auto& [cause, times] : state.refusals) order.emplace_back(times, cause);
    std::sort(order.rbegin(), order.rend());
    std::string named;
    for (std::size_t index = 0; index < order.size() && index < static_cast<std::size_t>(constants::refusals_named.value);
         ++index)
        named += (index == 0 ? " " : ", ") + order[index].second + " (" + std::to_string(order[index].first) + ")";
    return named;
}

bool subsystem_has_exilable(const UnitState& state, const std::string& subsystem) {
    const Problem& problem = state.shared.problem;
    const auto& member = state.shared.member;
    return std::any_of(state.item.rules.begin(), state.item.rules.end(), [&](const PadGap* rule) {
        const bool touches = (member[rule->anchor] && problem.parts[rule->anchor].group == subsystem) ||
                             (member[rule->member] && problem.parts[rule->member].group == subsystem);
        return touches && !protected_heavy_link(problem, *rule);
    });
}

PadGap make_lead_pin_rule(const Problem& problem, const NetOrder& rule) {
    PadGap pin{rule.anchor, rule.lead, rule.anchor_names, 0, Sense::at_most, rule.source, true, false, 0};
    const Variant& variant = problem.footprints[problem.parts[rule.lead].footprint].top;
    for (std::size_t pad = 0; pad < variant.pads.size(); ++pad)
        if (problem.parts[rule.lead].pad_nets[pad] == rule.net) {
            const auto name = static_cast<std::size_t>(
                std::find(variant.names.begin(), variant.names.end(), variant.pads[pad].name) - variant.names.begin());
            if (std::find(pin.member_names.begin(), pin.member_names.end(), name) == pin.member_names.end())
                pin.member_names.push_back(name);
        }
    return pin;
}

}
}
