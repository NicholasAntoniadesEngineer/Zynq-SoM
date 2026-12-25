#include "layout_problem_internal.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <tuple>
#include <utility>
#include <vector>

namespace schgen::layout::problem_detail {
namespace {

bool has_soft_tie(const Problem& problem, std::size_t member, std::size_t anchor) {
    return std::any_of(problem.constraints.soft_gaps.begin(), problem.constraints.soft_gaps.end(),
                       [&](const PadGap& r) { return r.member == member && r.anchor == anchor && !r.path; });
}

Nm reach_of_member(const OwnershipContext& ctx, std::size_t member) {
    if (ctx.claimed[member])
        return ctx.default_loop_reach > 0 ? std::min(ctx.claimed[member]->reach, ctx.default_loop_reach)
                                          : ctx.claimed[member]->reach;
    return ctx.default_loop_reach;
}

bool try_assign_claimed_topology(OwnershipContext& ctx, std::size_t part, const Claim& claim) {
    if (const auto loop = local_ic_loop(ctx, part); loop && std::get<0>(*loop) == claim.owner) {
        const auto [ic, net_a, net_b] = *loop;
        const Nm loop_reach = ctx.policy.local_loop_reach > 0
                                  ? std::min(claim.reach, ctx.policy.local_loop_reach)
                                  : claim.reach;
        const bool match_face = claim.same_face || can_match_face(ctx, part, ic);
        emit_local_ic_loop(ctx, part, ic, net_a, net_b, loop_reach, match_face, claim.first, claim.hot_tier);
        return true;
    }
    if (const auto load = crystal_load_cap(ctx, part)) {
        const auto [y, ic, xtal_net] = *load;
        add_own(ctx, part, claim.owner, claim.names, claim.reach, claim.same_face,
                claim.or_under, claim.first, claim.hot_tier);
        if (claim.owner == ic || claim.owner == y) {
            const std::size_t other = claim.owner == ic ? y : ic;
            const Nm loop_reach = ctx.policy.local_loop_reach > 0
                                      ? std::min(claim.reach, ctx.policy.local_loop_reach)
                                      : claim.reach;
            add_soft_tie(ctx, part, other, shared_names(ctx.problem, other, xtal_net),
                         loop_reach, can_match_face(ctx, part, other));
        }
        return true;
    }
    if (ctx.divider_of[part] && ctx.divider_nodes[*ctx.divider_of[part]].ic == claim.owner) {
        const DividerNode& div = ctx.divider_nodes[*ctx.divider_of[part]];
        const Nm div_reach = ctx.default_loop_reach > 0
                                 ? std::min(claim.reach, ctx.default_loop_reach)
                                 : claim.reach;
        const bool match_face = claim.same_face || can_match_face(ctx, part, div.ic);
        add_own(ctx, part, div.ic, shared_names(ctx.problem, div.ic, div.net),
                div_reach, match_face, false, claim.first, claim.hot_tier);
        return true;
    }
    if (ctx.gate_drive_of[part]) {
        const GateDriveNode& gate = ctx.gate_drive_nodes[*ctx.gate_drive_of[part]];
        if (claim.owner == gate.ic || claim.owner == gate.fet) {
            const Nm gate_reach = ctx.default_loop_reach > 0
                                      ? std::min(claim.reach, ctx.default_loop_reach)
                                      : claim.reach;
            const int owner_net = claim.owner == gate.ic ? gate.ic_net : gate.fet_net;
            const bool match_face = claim.same_face || can_match_face(ctx, part, claim.owner);
            add_own(ctx, part, claim.owner, shared_names(ctx.problem, claim.owner, owner_net),
                    gate_reach, match_face, false, claim.first, claim.hot_tier);
            return true;
        }
    }
    return false;
}

void assign_claimed_ownership(OwnershipContext& ctx, std::size_t part) {
    const Claim& claim = *ctx.claimed[part];
    ctx.problem.ownership[part] = {Tie::authored, claim.owner};
    if (try_assign_claimed_topology(ctx, part, claim)) return;
    if (const auto rc = series_rc_partner(ctx, part)) {
        const auto [partner, mid_net, other_cat, a_other_cat] = *rc;
        if (claim.owner == partner) {
            const Nm rc_reach = ctx.policy.local_loop_reach > 0
                                    ? std::min(claim.reach, ctx.policy.local_loop_reach)
                                    : claim.reach;
            add_own(ctx, part, claim.owner, claim.names, rc_reach,
                    claim.same_face || can_match_face(ctx, part, partner),
                    claim.or_under, claim.first, claim.hot_tier);
            return;
        }
        add_own(ctx, part, claim.owner, claim.names, claim.reach, claim.same_face,
                claim.or_under, claim.first, claim.hot_tier);
        if (ctx.claimed[partner] && ctx.claimed[partner]->owner == claim.owner) {
            const bool directed = (other_cat == Category::plane && a_other_cat != Category::plane) ||
                                  (other_cat == Category::power && a_other_cat == Category::signal) ||
                                  (other_cat == a_other_cat &&
                                   ctx.problem.parts[part].part_class == PartClass::capacitor);
            if (directed)
                add_soft_tie(ctx, part, partner, shared_names(ctx.problem, partner, mid_net),
                             ctx.default_loop_reach, can_match_face(ctx, part, partner));
        }
        return;
    }
    add_own(ctx, part, claim.owner, claim.names, claim.reach, claim.same_face,
            claim.or_under, claim.first, claim.hot_tier);
}

void assign_unclaimed_rail_peer(OwnershipContext& ctx, std::size_t part) {
    Ownership& entry = ctx.problem.ownership[part];
    const auto rail = find_peers(ctx.problem, part, Category::power, true);
    if (rail.empty()) {
        entry.tie = Tie::unattached;
        return;
    }
    std::size_t nearest = 0;
    Nm best = std::numeric_limits<Nm>::max();
    for (std::size_t index = 0; index < rail.size(); ++index) {
        PadGap probe{rail[index].first, part,
                     shared_names(ctx.problem, rail[index].first, rail[index].second),
                     ctx.policy.owner_reach, Sense::at_most, {}, true, true, ctx.policy.owner_reach};
        probe.member_names = shared_names(ctx.problem, part, rail[index].second);
        const Nm gap = pad_gap_length(ctx.problem, probe, ctx.placement);
        if (gap < best) {
            best = gap;
            nearest = index;
        }
    }
    entry = {rail.size() == 1 ? Tie::rail : Tie::shared, rail[nearest].first};
    add_own(ctx, part, rail[nearest].first,
            shared_names(ctx.problem, rail[nearest].first, rail[nearest].second),
            ctx.policy.owner_reach);
}

bool try_assign_unclaimed_topology(OwnershipContext& ctx, std::size_t part) {
    Ownership& entry = ctx.problem.ownership[part];
    if (const auto loop = local_ic_loop(ctx, part)) {
        const auto [ic, net_a, net_b] = *loop;
        entry = {Tie::signal, ic};
        emit_local_ic_loop(ctx, part, ic, net_a, net_b, ctx.default_loop_reach,
                           can_match_face(ctx, part, ic), false, LoopTier::standard);
        return true;
    }
    if (const auto load = crystal_load_cap(ctx, part)) {
        const auto [y, ic, xtal_net] = *load;
        entry = {Tie::signal, y};
        add_own(ctx, part, y, shared_names(ctx.problem, y, xtal_net),
                ctx.default_loop_reach, can_match_face(ctx, part, y));
        add_soft_tie(ctx, part, ic, shared_names(ctx.problem, ic, xtal_net),
                     ctx.default_loop_reach, can_match_face(ctx, part, ic));
        return true;
    }
    if (ctx.divider_of[part]) {
        const DividerNode& div = ctx.divider_nodes[*ctx.divider_of[part]];
        entry = {Tie::signal, div.ic};
        add_own(ctx, part, div.ic, shared_names(ctx.problem, div.ic, div.net),
                ctx.default_loop_reach, can_match_face(ctx, part, div.ic), false, false);
        return true;
    }
    if (ctx.gate_drive_of[part]) {
        const GateDriveNode& gate = ctx.gate_drive_nodes[*ctx.gate_drive_of[part]];
        entry = {Tie::signal, gate.ic};
        add_own(ctx, part, gate.ic, shared_names(ctx.problem, gate.ic, gate.ic_net),
                ctx.default_loop_reach, can_match_face(ctx, part, gate.ic), false, false);
        return true;
    }
    return false;
}

void assign_unclaimed_ownership(OwnershipContext& ctx, std::size_t part) {
    const auto crystal_loop = ctx.problem.parts[part].part_class == PartClass::crystal
                                  ? local_ic_loop(ctx, part)
                                  : std::nullopt;
    if (!is_small_part(ctx.problem, part) && !crystal_loop) return;
    Ownership& entry = ctx.problem.ownership[part];
    if (ctx.contracted[part]) {
        entry = {Tie::contract, ctx.contracted[part]};
        if (const auto loop = local_ic_loop(ctx, part); loop && std::get<0>(*loop) == *ctx.contracted[part]) {
            const auto [ic, net_a, net_b] = *loop;
            emit_local_ic_loop(ctx, part, ic, net_a, net_b, ctx.default_loop_reach,
                               can_match_face(ctx, part, ic), false, LoopTier::standard);
        } else if (ctx.divider_of[part] && ctx.divider_nodes[*ctx.divider_of[part]].ic == *ctx.contracted[part]) {
            const DividerNode& div = ctx.divider_nodes[*ctx.divider_of[part]];
            add_own(ctx, part, div.ic, shared_names(ctx.problem, div.ic, div.net), ctx.default_loop_reach,
                    can_match_face(ctx, part, div.ic), false, false);
        }
        return;
    }
    if (ctx.released[part]) { entry.tie = Tie::released; return; }
    if (try_assign_unclaimed_topology(ctx, part)) return;
    const auto signal = find_peers(ctx.problem, part, Category::signal, false);
    if (signal.size() == 1) {
        entry = {Tie::signal, signal.front().first};
        add_own(ctx, part, signal.front().first,
                shared_names(ctx.problem, signal.front().first, signal.front().second),
                ctx.policy.owner_reach);
        return;
    }
    if (signal.size() > 1) {
        entry.tie = Tie::bridge;
        for (const auto& [peer, net] : signal) {
            PadGap rule{peer, part, shared_names(ctx.problem, peer, net), ctx.policy.owner_reach,
                        Sense::at_most, "tether of " + ctx.problem.parts[part].reference,
                        false, true, ctx.policy.owner_reach};
            rule.member_names = shared_names(ctx.problem, part, net);
            rule.limit = std::max(ctx.policy.owner_reach,
                                  pad_gap_length(ctx.problem, rule, ctx.placement)) + ctx.policy.tether_slack;
            ctx.holds.push_back(std::move(rule));
        }
        return;
    }
    if (const auto rc = series_rc_partner(ctx, part)) {
        const auto [partner, mid_net, other_cat, a_other_cat] = *rc;
        if (other_cat == Category::plane || (other_cat == Category::power && a_other_cat == Category::signal)) {
            entry = {Tie::signal, partner};
            add_own(ctx, part, partner, shared_names(ctx.problem, partner, mid_net),
                    ctx.default_loop_reach, can_match_face(ctx, part, partner));
            return;
        }
    }
    assign_unclaimed_rail_peer(ctx, part);
}

}

void init_ownership_context(OwnershipContext& ctx) {
    ctx.count = ctx.problem.parts.size();
    ctx.problem.ownership.assign(ctx.count, {});
    ctx.problem.constraints.soft_gaps.clear();
    auto& gaps = ctx.problem.constraints.pad_gaps;
    gaps.erase(std::remove_if(gaps.begin(), gaps.end(), [](const PadGap& rule) { return rule.derived; }),
               gaps.end());
    ctx.contracted.assign(ctx.count, std::nullopt);
    for (const auto& rule : gaps)
        if (rule.sense == Sense::at_most && !ctx.contracted[rule.member]) ctx.contracted[rule.member] = rule.anchor;
    for (const auto& rule : ctx.problem.constraints.nearest_gaps)
        for (const std::size_t member : rule.members)
            if (!ctx.contracted[member]) ctx.contracted[member] = rule.anchor;
    ctx.claimed.assign(ctx.count, nullptr);
    for (const auto& claim : ctx.intent.claims) {
        if (claim.part >= ctx.count || claim.owner >= ctx.count)
            throw LayoutError("layout: an ownership claim names a part outside the problem");
        if (ctx.claimed[claim.part])
            throw LayoutError("layout: " + ctx.problem.parts[claim.part].reference + " is claimed twice");
        ctx.claimed[claim.part] = &claim;
    }
    ctx.released.assign(ctx.count, false);
    for (const std::size_t part : ctx.intent.released) {
        if (part >= ctx.count) throw LayoutError("layout: a released part lies outside the problem");
        ctx.released[part] = true;
    }
    ctx.on_path.assign(ctx.count, 0);
    ctx.default_loop_reach = ctx.policy.local_loop_reach > 0
                                 ? (ctx.policy.owner_reach > 0
                                        ? std::min(ctx.policy.owner_reach, ctx.policy.local_loop_reach)
                                        : ctx.policy.local_loop_reach)
                                 : ctx.policy.owner_reach;
}

void apply_path_links(OwnershipContext& ctx) {
    const Nm span = static_cast<Nm>(std::hypot(static_cast<double>(ctx.problem.board.width),
                                               static_cast<double>(ctx.problem.board.height)));
    for (const Claim& link : ctx.intent.paths) {
        if (link.part >= ctx.count || link.owner >= ctx.count || link.part == link.owner)
            throw LayoutError("layout: a heavy-current path link names a part outside the problem or ties a part to itself");
        const Part& member = ctx.problem.parts[link.part];
        if (member.fixed || member.connector || member.module)
            throw LayoutError("layout: the heavy-current path would move " + member.reference +
                              ", which is fixed, a connector or the module");
        if (!ctx.on_path[link.part]) ctx.problem.ownership[link.part] = {Tie::path, link.owner};
        ctx.on_path[link.part] = 1;
        PadGap rule{link.owner, link.part, link.names, link.reach, Sense::at_most,
                    link.role + " from " + ctx.problem.parts[link.owner].reference + " to " + member.reference,
                    true, false, link.reach, link.same_face};
        rule.path = true;
        rule.member_names = link.part_names;
        rule.track = link.track;
        rule.hot_tier = link.hot_tier;
        ctx.problem.constraints.soft_gaps.push_back(rule);
        rule.source = "hold of " + rule.source;
        rule.derived = true;
        rule.limit = span;
        ctx.holds.push_back(std::move(rule));
    }
}

void assign_all_parts_ownership(OwnershipContext& ctx) {
    for (std::size_t part = 0; part < ctx.count; ++part) {
        if (ctx.problem.parts[part].fixed || ctx.problem.parts[part].connector) continue;
        if (ctx.on_path[part]) continue;
        if (ctx.claimed[part]) assign_claimed_ownership(ctx, part);
        else assign_unclaimed_ownership(ctx, part);
    }
}

void emit_divider_couplings(OwnershipContext& ctx) {
    for (const DividerNode& div : ctx.divider_nodes) {
        if (div.members.size() < 2) continue;
        const std::size_t lead = div.members.front();
        if (ctx.problem.ownership[lead].owner != div.ic) continue;
        const std::vector<std::size_t> lead_names = shared_names(ctx.problem, lead, div.net);
        for (std::size_t index = 1; index < div.members.size(); ++index) {
            const std::size_t follower = div.members[index];
            if (ctx.problem.ownership[follower].owner != div.ic) continue;
            const Nm div_reach = std::min(reach_of_member(ctx, follower), reach_of_member(ctx, lead));
            add_soft_tie(ctx, follower, lead, lead_names, div_reach, can_match_face(ctx, follower, lead));
        }
    }
}

void emit_gate_drive_couplings(OwnershipContext& ctx) {
    for (const GateDriveNode& gate : ctx.gate_drive_nodes) {
        for (const std::size_t member : gate.members) {
            const Nm gate_reach = reach_of_member(ctx, member);
            if (!has_soft_tie(ctx.problem, member, gate.ic))
                add_soft_tie(ctx, member, gate.ic, shared_names(ctx.problem, gate.ic, gate.ic_net),
                             gate_reach, can_match_face(ctx, member, gate.ic));
            if (!has_soft_tie(ctx.problem, member, gate.fet))
                add_soft_tie(ctx, member, gate.fet, shared_names(ctx.problem, gate.fet, gate.fet_net),
                             gate_reach, can_match_face(ctx, member, gate.fet));
        }
    }
}

void emit_diff_pair_couplings(OwnershipContext& ctx) {
    for (const DiffPassiveCouple& couple : diff_pair_passive_couples(ctx.problem)) {
        if (ctx.on_path[couple.first] || ctx.on_path[couple.second] ||
            ctx.released[couple.first] || ctx.released[couple.second] ||
            ctx.divider_of[couple.first] || ctx.divider_of[couple.second] ||
            ctx.gate_drive_of[couple.first] || ctx.gate_drive_of[couple.second])
            continue;
        const Ownership& own_first = ctx.problem.ownership[couple.first];
        const Ownership& own_second = ctx.problem.ownership[couple.second];
        const bool same_owner = own_first.owner.has_value() && own_first.owner == own_second.owner;
        const bool both_bridge = own_first.tie == Tie::bridge && own_second.tie == Tie::bridge;
        if (!same_owner && !both_bridge) continue;
        if (has_soft_tie(ctx.problem, couple.second, couple.first) ||
            has_soft_tie(ctx.problem, couple.first, couple.second))
            continue;
        const auto lead_slot = pad_name_slot(ctx.problem, couple.first, couple.first_pad);
        const auto foll_slot = pad_name_slot(ctx.problem, couple.second, couple.second_pad);
        if (!lead_slot || !foll_slot) continue;
        Nm pair_reach = static_cast<Nm>(constants::diff_pair_passive_reach.value);
        if (ctx.claimed[couple.first] && ctx.claimed[couple.first]->reach > 0)
            pair_reach = std::min(pair_reach, ctx.claimed[couple.first]->reach);
        if (ctx.claimed[couple.second] && ctx.claimed[couple.second]->reach > 0)
            pair_reach = std::min(pair_reach, ctx.claimed[couple.second]->reach);
        const bool match_face = own_first.owner.has_value()
                                    ? can_match_face(ctx, couple.second, couple.first)
                                    : (ctx.placement[couple.first].face == ctx.placement[couple.second].face &&
                                       can_match_face(ctx, couple.second, couple.first));
        PadGap rule{couple.first, couple.second, {*lead_slot}, pair_reach, Sense::at_most,
                    "diff pair of " + ctx.problem.parts[couple.second].reference,
                    true, false, pair_reach, match_face, false, false};
        rule.member_names = {*foll_slot};
        ctx.problem.constraints.soft_gaps.push_back(std::move(rule));
    }
}

}
