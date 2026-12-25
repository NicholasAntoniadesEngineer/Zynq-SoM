#include "layout_problem_internal.hpp"

#include <algorithm>
#include <array>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace schgen::layout::problem_detail {
namespace {

bool is_multi_pin_anchor(const Problem& problem, std::size_t candidate) {
    const Part& item = problem.parts[candidate];
    return item.fanout_pins > 2 || item.part_class == PartClass::integrated_circuit ||
           item.part_class == PartClass::transistor || item.part_class == PartClass::inductor;
}

std::optional<std::size_t> field_source_on(const Problem& problem, int net, std::size_t part) {
    if (net == no_net || problem.parts[part].part_class != PartClass::capacitor) return std::nullopt;
    std::optional<std::size_t> found;
    const std::string& group = problem.parts[part].group;
    for (const Pin& pin : problem.nets[static_cast<std::size_t>(net)].pins) {
        if (pin.part == part) continue;
        const Part& candidate = problem.parts[pin.part];
        if (!candidate.field_source || candidate.group != group) continue;
        if (!found) found = pin.part;
        else if (*found != pin.part) return std::nullopt;
    }
    return found;
}

}

bool is_small_part(const Problem& problem, std::size_t part) {
    return problem.parts[part].fanout_pins <= 2;
}

std::vector<std::size_t> unique_non_tp_parts(const Problem& problem, std::size_t net) {
    std::vector<std::size_t> unique;
    for (const Pin& pin : problem.nets[net].pins) {
        if (problem.parts[pin.part].part_class == PartClass::test_point) continue;
        if (std::find(unique.begin(), unique.end(), pin.part) == unique.end()) unique.push_back(pin.part);
    }
    return unique;
}

bool gate_disqualifies(const Part& item) {
    return item.connector || item.module || item.part_class == PartClass::connector ||
           item.part_class == PartClass::header || item.part_class == PartClass::module_connector ||
           item.part_class == PartClass::control_switch || item.part_class == PartClass::crystal ||
           item.part_class == PartClass::led;
}

std::optional<std::size_t> pad_name_slot(const Problem& problem, std::size_t part, std::size_t pad) {
    const Variant& var = problem.footprints[problem.parts[part].footprint].top;
    if (pad >= var.pads.size()) return std::nullopt;
    const auto name = std::find(var.names.begin(), var.names.end(), var.pads[pad].name);
    if (name == var.names.end()) return std::nullopt;
    return static_cast<std::size_t>(name - var.names.begin());
}

std::vector<std::size_t> shared_names(const Problem& problem, std::size_t owner, int net) {
    const Footprint& footprint = problem.footprints[problem.parts[owner].footprint];
    std::vector<std::size_t> names;
    for (std::size_t pad = 0; pad < footprint.top.pads.size(); ++pad) {
        if (problem.parts[owner].pad_nets[pad] != net) continue;
        if (const auto slot = pad_name_slot(problem, owner, pad)) {
            if (std::find(names.begin(), names.end(), *slot) == names.end()) names.push_back(*slot);
        }
    }
    return names;
}

std::vector<std::size_t> member_slots_for(const Problem& problem, std::size_t member, std::size_t owner,
                                          const std::vector<std::size_t>& anchor_names) {
    const Variant& owner_var = problem.footprints[problem.parts[owner].footprint].top;
    const Variant& member_var = problem.footprints[problem.parts[member].footprint].top;
    std::vector<int> anchor_nets;
    for (std::size_t pad = 0; pad < owner_var.pads.size(); ++pad) {
        const int net = problem.parts[owner].pad_nets[pad];
        if (net == no_net) continue;
        if (!anchor_names.empty()) {
            const auto slot = pad_name_slot(problem, owner, pad);
            if (!slot || std::find(anchor_names.begin(), anchor_names.end(), *slot) == anchor_names.end()) continue;
        }
        if (std::find(anchor_nets.begin(), anchor_nets.end(), net) == anchor_nets.end()) anchor_nets.push_back(net);
    }
    std::vector<std::size_t> slots;
    for (std::size_t pad = 0; pad < member_var.pads.size(); ++pad) {
        const int net = problem.parts[member].pad_nets[pad];
        if (net == no_net || std::find(anchor_nets.begin(), anchor_nets.end(), net) == anchor_nets.end()) continue;
        if (const auto slot = pad_name_slot(problem, member, pad)) {
            if (std::find(slots.begin(), slots.end(), *slot) == slots.end()) slots.push_back(*slot);
        }
    }
    return slots;
}

bool allows_face(const OwnershipContext& ctx, std::size_t part, Face face) {
    const Part& item = ctx.problem.parts[part];
    if (ctx.placement[part].face == face) return true;
    if (item.fixed || !ctx.problem.footprints[item.footprint].flippable) return false;
    if (face == Face::bottom && item.top_only) return false;
    return true;
}

bool can_match_face(const OwnershipContext& ctx, std::size_t first, std::size_t second) {
    return (allows_face(ctx, first, Face::top) && allows_face(ctx, second, Face::top)) ||
           (allows_face(ctx, first, Face::bottom) && allows_face(ctx, second, Face::bottom));
}

void add_own(OwnershipContext& ctx, std::size_t part, std::size_t owner, std::vector<std::size_t> names,
             Nm reach, bool same_face, bool or_under, bool first, LoopTier hot_tier) {
    PadGap rule{owner, part, std::move(names), reach, Sense::at_most,
                "owner of " + ctx.problem.parts[part].reference,
                true, false, reach, same_face, or_under, first};
    rule.member_names = member_slots_for(ctx.problem, part, owner, rule.anchor_names);
    rule.hot_tier = hot_tier;
    ctx.problem.constraints.soft_gaps.push_back(rule);
    rule.source = "hold of " + ctx.problem.parts[part].reference;
    rule.derived = true;
    rule.limit = std::max(reach, pad_gap_length(ctx.problem, rule, ctx.placement)) + ctx.policy.hold_slack;
    ctx.holds.push_back(std::move(rule));
}

void add_soft_tie(OwnershipContext& ctx, std::size_t part, std::size_t anchor,
                  std::vector<std::size_t> names, Nm reach, bool same_face) {
    if (names.empty()) return;
    PadGap rule{anchor, part, std::move(names), reach, Sense::at_most,
                "loop of " + ctx.problem.parts[part].reference,
                true, false, reach, same_face, false, false};
    rule.member_names = member_slots_for(ctx.problem, part, anchor, rule.anchor_names);
    ctx.problem.constraints.soft_gaps.push_back(std::move(rule));
}

std::vector<std::pair<std::size_t, int>> find_peers(const Problem& problem, std::size_t part,
                                                    Category category, bool same_group) {
    std::vector<std::pair<std::size_t, int>> found;
    for (const int net : problem.parts[part].pad_nets) {
        if (net == no_net || problem.nets[static_cast<std::size_t>(net)].category != category) continue;
        for (const auto& pin : problem.nets[static_cast<std::size_t>(net)].pins) {
            if (pin.part == part || is_small_part(problem, pin.part)) continue;
            if (same_group && problem.parts[pin.part].group != problem.parts[part].group) continue;
            if (std::none_of(found.begin(), found.end(), [&](const auto& item) { return item.first == pin.part; }))
                found.emplace_back(pin.part, net);
        }
    }
    return found;
}

std::optional<std::tuple<std::size_t, int, int>> local_ic_loop(const OwnershipContext& ctx, std::size_t part) {
    const Part& item = ctx.problem.parts[part];
    int net_a = no_net, net_b = no_net;
    if (item.part_class == PartClass::crystal) {
        std::vector<int> sig_nets;
        for (const int net : item.pad_nets) {
            if (net == no_net || ctx.problem.nets[static_cast<std::size_t>(net)].category != Category::signal) continue;
            if (std::find(sig_nets.begin(), sig_nets.end(), net) == sig_nets.end()) sig_nets.push_back(net);
        }
        if (sig_nets.size() != 2) return std::nullopt;
        net_a = sig_nets[0];
        net_b = sig_nets[1];
    } else if (item.part_class == PartClass::capacitor || item.part_class == PartClass::resistor) {
        if (item.pad_nets.size() != 2) return std::nullopt;
        net_a = item.pad_nets[0];
        net_b = item.pad_nets[1];
        if (net_a == no_net || net_b == no_net || net_a == net_b) return std::nullopt;
        if (ctx.problem.nets[static_cast<std::size_t>(net_a)].category != Category::signal ||
            ctx.problem.nets[static_cast<std::size_t>(net_b)].category != Category::signal)
            return std::nullopt;
    } else {
        return std::nullopt;
    }
    const Net& first_net = ctx.problem.nets[static_cast<std::size_t>(net_a)];
    const Net& second_net = ctx.problem.nets[static_cast<std::size_t>(net_b)];
    std::vector<std::size_t> shared_ics;
    for (const Pin& pin_a : first_net.pins) {
        const std::size_t ic = pin_a.part;
        if (ic == part || ctx.problem.parts[ic].part_class != PartClass::integrated_circuit ||
            ctx.problem.parts[ic].fanout_pins <= 2)
            continue;
        if (std::find(shared_ics.begin(), shared_ics.end(), ic) != shared_ics.end()) continue;
        const bool on_b = std::any_of(second_net.pins.begin(), second_net.pins.end(),
                                      [&](const Pin& pin_b) { return pin_b.part == ic; });
        if (on_b) shared_ics.push_back(ic);
    }
    if (ctx.claimed[part] &&
        std::find(shared_ics.begin(), shared_ics.end(), ctx.claimed[part]->owner) != shared_ics.end())
        return std::make_tuple(ctx.claimed[part]->owner, net_a, net_b);
    if (ctx.contracted[part] &&
        std::find(shared_ics.begin(), shared_ics.end(), *ctx.contracted[part]) != shared_ics.end())
        return std::make_tuple(*ctx.contracted[part], net_a, net_b);
    if (shared_ics.size() == 1) return std::make_tuple(shared_ics.front(), net_a, net_b);
    return std::nullopt;
}

std::optional<std::tuple<std::size_t, std::size_t, int>> crystal_load_cap(const OwnershipContext& ctx,
                                                                          std::size_t part) {
    const Part& item = ctx.problem.parts[part];
    if (item.part_class != PartClass::capacitor || item.pad_nets.size() != 2) return std::nullopt;
    const int n0 = item.pad_nets[0], n1 = item.pad_nets[1];
    if (n0 == no_net || n1 == no_net || n0 == n1) return std::nullopt;
    const bool p0 = ctx.problem.nets[static_cast<std::size_t>(n0)].category == Category::plane;
    const bool p1 = ctx.problem.nets[static_cast<std::size_t>(n1)].category == Category::plane;
    if (p0 == p1) return std::nullopt;
    const int sig_net = p0 ? n1 : n0;
    const auto found = ctx.crystal_signal_nets.find(sig_net);
    if (found == ctx.crystal_signal_nets.end()) return std::nullopt;
    return std::make_tuple(found->second.first, found->second.second, sig_net);
}

std::optional<std::tuple<std::size_t, int, Category, Category>> series_rc_partner(const OwnershipContext& ctx,
                                                                                  std::size_t part) {
    const Part& item = ctx.problem.parts[part];
    if ((item.part_class != PartClass::capacitor && item.part_class != PartClass::resistor) ||
        item.pad_nets.size() != 2 || ctx.on_path[part])
        return std::nullopt;
    const int n0 = item.pad_nets[0], n1 = item.pad_nets[1];
    if (n0 == no_net || n1 == no_net || n0 == n1) return std::nullopt;
    const PartClass want_class =
        item.part_class == PartClass::capacitor ? PartClass::resistor : PartClass::capacitor;
    for (const auto& [mid_net, other_net] : std::array<std::pair<int, int>, 2>{{{n0, n1}, {n1, n0}}}) {
        const Net& mid = ctx.problem.nets[static_cast<std::size_t>(mid_net)];
        if (mid.category != Category::signal) continue;
        const auto nodes = unique_non_tp_parts(ctx.problem, static_cast<std::size_t>(mid_net));
        if (nodes.size() != 2) continue;
        const std::size_t partner = nodes[0] == part ? nodes[1] : nodes[0];
        if (partner == part || ctx.on_path[partner]) continue;
        const Part& mate = ctx.problem.parts[partner];
        if (mate.part_class != want_class || mate.pad_nets.size() != 2) continue;
        const int a_other = mate.pad_nets[0] == mid_net ? mate.pad_nets[1] : mate.pad_nets[0];
        if (a_other == no_net || a_other == mid_net) continue;
        const Net& a_net = ctx.problem.nets[static_cast<std::size_t>(a_other)];
        if (a_net.category == Category::plane) continue;
        const bool reaches_anchor = std::any_of(a_net.pins.begin(), a_net.pins.end(), [&](const Pin& pin) {
            return pin.part != partner && pin.part != part && is_multi_pin_anchor(ctx.problem, pin.part);
        });
        if (!reaches_anchor) continue;
        const Net& b_net = ctx.problem.nets[static_cast<std::size_t>(other_net)];
        const Category other_cat = b_net.category;
        bool valid_other = other_cat == Category::plane || other_cat == Category::power;
        if (!valid_other && other_cat == Category::signal) {
            std::optional<std::size_t> a_owner;
            if (ctx.claimed[partner]) a_owner = ctx.claimed[partner]->owner;
            else if (ctx.contracted[partner]) a_owner = *ctx.contracted[partner];
            else {
                std::vector<std::size_t> ics;
                for (const Pin& pin : a_net.pins) {
                    if (pin.part == partner || pin.part == part) continue;
                    if (ctx.problem.parts[pin.part].part_class == PartClass::integrated_circuit &&
                        ctx.problem.parts[pin.part].fanout_pins > 2 &&
                        std::find(ics.begin(), ics.end(), pin.part) == ics.end())
                        ics.push_back(pin.part);
                }
                if (ics.size() == 1) a_owner = ics.front();
            }
            if (a_owner) {
                valid_other = std::any_of(b_net.pins.begin(), b_net.pins.end(),
                                          [&](const Pin& pin) { return pin.part == *a_owner; });
            }
        }
        if (valid_other) return std::make_tuple(partner, mid_net, other_cat, a_net.category);
    }
    return std::nullopt;
}

void emit_local_ic_loop(OwnershipContext& ctx, std::size_t part, std::size_t ic, int net_a, int net_b,
                        Nm loop_reach, bool match_face, bool first, LoopTier hot_tier) {
    const auto src_a = field_source_on(ctx.problem, net_a, part);
    const auto src_b = field_source_on(ctx.problem, net_b, part);
    if (src_a.has_value() != src_b.has_value()) {
        const int boot_net = src_a ? net_b : net_a;
        const int sw_net = src_a ? net_a : net_b;
        const std::size_t ind = src_a ? *src_a : *src_b;
        const Nm sw_reach = ctx.claimed[part] ? std::max(loop_reach, ctx.claimed[part]->reach)
                                              : std::max(loop_reach, ctx.policy.owner_reach);
        add_own(ctx, part, ic, shared_names(ctx.problem, ic, boot_net), loop_reach, match_face, false, first, hot_tier);
        add_own(ctx, part, ic, shared_names(ctx.problem, ic, sw_net), sw_reach, match_face, false, false, hot_tier);
        add_soft_tie(ctx, part, ind, shared_names(ctx.problem, ind, sw_net), sw_reach,
                     can_match_face(ctx, part, ind));
        return;
    }
    add_own(ctx, part, ic, shared_names(ctx.problem, ic, net_a), loop_reach, match_face, false, first, hot_tier);
    add_own(ctx, part, ic, shared_names(ctx.problem, ic, net_b), loop_reach, match_face, false, false, hot_tier);
}

}
