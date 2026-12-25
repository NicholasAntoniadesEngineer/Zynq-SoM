#include "layout_sink_internal.hpp"

namespace schgen::layout {
namespace {

bool rule_is_met(const Kernel& kernel, const PadGap& rule) {
    const Problem& problem = kernel.problem();
    if (kernel.parked(rule.anchor) || kernel.parked(rule.member)) return false;
    const Pose& anchor = kernel.placement()[rule.anchor];
    const Pose& member = kernel.placement()[rule.member];
    if (rule.same_face && !pair_faced_under(problem, kernel.board(), rule.anchor, anchor, rule.member, member, rule.or_under))
        return false;
    return squared_pad_gap(problem, rule, anchor, member) <= squared(rule.limit);
}

std::vector<std::size_t> ordered_soft_gap_indices(const Problem& problem) {
    const auto& rules = problem.constraints.soft_gaps;
    std::vector<std::size_t> order;
    for (std::size_t index = 0; index < rules.size(); ++index)
        if (rules[index].sense == Sense::at_most && !rules[index].path) order.push_back(index);
    const auto effective_tier = [&](const PadGap& rule) {
        return rule.hot_tier != LoopTier::standard
                   ? rule.hot_tier
                   : (problem.parts[rule.member].field_source ? LoopTier::sw_inductor : LoopTier::standard);
    };
    const auto is_secondary = [&](const PadGap& r) {
        return r.member < problem.ownership.size() && problem.ownership[r.member].owner.has_value() &&
               r.anchor != *problem.ownership[r.member].owner;
    };
    std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        if (rules[a].first != rules[b].first) return rules[a].first;
        const LoopTier ta = effective_tier(rules[a]), tb = effective_tier(rules[b]);
        if (ta != tb) return ta > tb;
        if (rules[a].same_face != rules[b].same_face) return rules[a].same_face;
        const bool sa = is_secondary(rules[a]), sb = is_secondary(rules[b]);
        if (sa != sb) return !sa;
        return rules[a].limit < rules[b].limit;
    });
    return order;
}

std::vector<const PadGap*> part_siblings_of(const Problem& problem, const PadGap& rule) {
    std::vector<const PadGap*> sibs;
    for (const PadGap& other : problem.constraints.soft_gaps)
        if (other.sense == Sense::at_most && !other.path && other.member == rule.member && &other != &rule)
            sibs.push_back(&other);
    return sibs;
}

bool sib_anchor_is_met(const Kernel& kernel, std::size_t sib_anchor, std::size_t primary_anchor) {
    const Problem& problem = kernel.problem();
    for (const PadGap& r : problem.constraints.soft_gaps) {
        if (r.sense != Sense::at_most || r.path || r.member != sib_anchor) continue;
        const bool is_owner =
            r.anchor == primary_anchor ||
            (sib_anchor < problem.ownership.size() && problem.ownership[sib_anchor].owner == r.anchor);
        if (is_owner && !rule_is_met(kernel, r)) return false;
    }
    return true;
}

std::vector<Move> build_carry_train(const Kernel& kernel, const std::vector<std::vector<std::size_t>>& served,
                                    std::size_t head, const Pose& pose) {
    const Point from = kernel.placement()[head].at;
    const Point by{pose.at.x - from.x, pose.at.y - from.y};
    std::vector<Move> moves{{head, pose}};
    for (std::size_t next = 0; next < moves.size(); ++next)
        for (const std::size_t follower : served[moves[next].part]) {
            if (std::any_of(moves.begin(), moves.end(), [&](const Move& move) { return move.part == follower; }))
                continue;
            Pose carried = kernel.placement()[follower];
            carried.at = shifted(carried.at, by);
            moves.push_back({follower, carried});
        }
    return moves;
}

bool try_seat_on_near_ring(Kernel& kernel, const sink_detail::RuleSeatContext& ctx,
                             const std::vector<std::vector<std::size_t>>& served, const std::vector<Point>& near_ring,
                             const std::vector<Point>& aside, std::vector<char>& settled, Nm pitch, Nm radius,
                             AttractReport& report) {
    const std::size_t part = ctx.part;
    std::size_t tries = 0, probe_scans = 0;
    const std::size_t probe_cap = static_cast<std::size_t>(constants::evict_probe_scans.value);
    const bool may_evict = !ctx.all_met_start || ctx.start_soft_hits > 0 || ctx.center_diff;
    const bool is_boot_loop = ctx.rule.hot_tier == LoopTier::boot_cap && !ctx.sibs.empty();
    for (const sink_detail::Seat& seat : sink_detail::build_rule_seats(ctx, near_ring, true, false, true)) {
        if (kernel.crowds_escape(part, seat.pose)) continue;
        const bool evict_seat =
            seat.within ||
            ((is_boot_loop || (ctx.diff_cross_ref.active() && !ctx.sibs.empty())) &&
             seat.sum_euclid + ctx.diff_eps < ctx.start.sum_euclid) ||
            (ctx.start_blocked_shield > 0 && seat.blocked_shield < ctx.start_blocked_shield);
        bool seated = false;
        if (!served[part].empty()) {
            seated = kernel.move_many(build_carry_train(kernel, served, part, seat.pose)) || kernel.move(part, seat.pose);
        } else if (kernel.move(part, seat.pose)) {
            seated = true;
        } else if (may_evict && evict_seat && tries < static_cast<std::size_t>(constants::evict_tries.value) &&
                   probe_scans < probe_cap) {
            ++probe_scans;
            const auto probe = sink_detail::evictable_probe(kernel, part, seat.pose, settled, true, &ctx.rule);
            if (!probe) continue;
            ++tries;
            seated = sink_detail::apply_evict(kernel, part, seat.pose, *probe, settled, aside, report.moved_aside, pitch,
                                              radius, &ctx.rule);
        }
        if (seated) return true;
    }
    return false;
}

bool try_seat_on_wide_rings(Kernel& kernel, const sink_detail::RuleSeatContext& ctx,
                              const std::vector<std::vector<std::size_t>>& served, Nm radius) {
    const Problem& problem = kernel.problem();
    Nm apart = pad_gap_length(problem, ctx.rule, kernel.placement());
    for (const PadGap* sib : ctx.sibs) apart = std::max(apart, pad_gap_length(problem, *sib, kernel.placement()));
    const Nm coarse = static_cast<Nm>(constants::far_pitch.value);
    for (Nm wide = radius * 2; wide / 2 < apart; wide *= 2)
        for (const sink_detail::Seat& seat :
             sink_detail::build_rule_seats(ctx, seat_ring(coarse, wide, {0, 0}), false, false, true)) {
            if (kernel.crowds_escape(ctx.part, seat.pose)) continue;
            const bool seated =
                served[ctx.part].empty()
                    ? kernel.move(ctx.part, seat.pose)
                    : (kernel.move_many(build_carry_train(kernel, served, ctx.part, seat.pose)) ||
                       kernel.move(ctx.part, seat.pose));
            if (seated) return true;
        }
    return false;
}

void process_single_attract_rule(Kernel& kernel, const PadGap& rule, Nm pitch, Nm reach,
                                 const std::vector<std::vector<std::size_t>>& served,
                                 const std::vector<Point>& aside, std::map<Nm, std::vector<Point>>& rings,
                                 const std::vector<std::pair<std::size_t, std::size_t>>& all_diff_pairs,
                                 const std::vector<DiffPassiveCouple>& diff_couples,
                                 const std::vector<std::size_t>& field_source_parts, std::vector<char>& settled,
                                 AttractReport& report) {
    const Problem& problem = kernel.problem();
    const std::size_t part = rule.member;
    const Pose from = kernel.placement()[part];
    const std::vector<const PadGap*> sibs = part_siblings_of(problem, rule);
    const bool all_met_start =
        rule_is_met(kernel, rule) && std::all_of(sibs.begin(), sibs.end(), [&](const PadGap* sib) {
            return rule_is_met(kernel, *sib);
        });
    const bool flips = may_sink(problem, kernel.placement(), part) || from.face == Face::bottom;
    const auto sib_fn = [&](std::size_t sa, std::size_t pa) { return sib_anchor_is_met(kernel, sa, pa); };
    const sink_detail::RuleSeatContext ctx = sink_detail::make_rule_seat_context(
        kernel, rule, rule.anchor, from, sibs, settled, sib_fn, all_diff_pairs, diff_couples, field_source_parts,
        true, true, all_met_start, flips);
    if (sibs.empty()) {
        if (rule_is_met(kernel, rule) && ctx.start_soft_hits == 0 && !ctx.center_diff) {
            settled[part] = 1;
            return;
        }
    } else if (settled[part] && all_met_start && ctx.same_face_start && ctx.start_soft_hits == 0 && !ctx.center_diff) {
        return;
    }
    ++report.wanted;
    if (!ctx.valid) return;
    const Nm radius = std::max(reach, static_cast<Nm>(constants::ring_limit.value));
    auto ring = rings.find(radius);
    if (ring == rings.end()) ring = rings.emplace(radius, seat_ring(pitch, radius, {0, 0})).first;
    bool seated = try_seat_on_near_ring(kernel, ctx, served, ring->second, aside, settled, pitch, radius, report);
    if (!seated && !all_met_start && try_seat_on_wide_rings(kernel, ctx, served, radius)) {
        seated = true;
        ++report.far_seated;
    }
    settled[part] = 1;
    if (!seated) return;
    ++report.seated;
    if (from.face == Face::top && kernel.placement()[part].face == Face::bottom) ++report.to_rear;
}

std::vector<std::size_t> collect_to_park_group(Kernel& kernel, const std::vector<std::size_t>& wanting,
                                               const std::vector<std::vector<std::size_t>>& served) {
    const Problem& problem = kernel.problem();
    const auto& rules = problem.constraints.soft_gaps;
    std::vector<std::size_t> to_park;
    for (const std::size_t index : wanting) {
        const std::size_t part = rules[index].member;
        const bool all_followers_wanting = std::all_of(served[part].begin(), served[part].end(), [&](std::size_t follower) {
            return std::any_of(wanting.begin(), wanting.end(), [&](std::size_t w) { return rules[w].member == follower; });
        });
        if (problem.parts[part].fixed || !all_followers_wanting) continue;
        if (!kernel.movable_alone(part) && !kernel.release(part)) continue;
        to_park.push_back(index);
    }
    if (to_park.size() < 2) return to_park;
    std::vector<char> in_park(problem.parts.size(), 0), is_sib_anchor(problem.parts.size(), 0);
    for (const std::size_t index : to_park) in_park[rules[index].member] = 1;
    for (const std::size_t index : to_park)
        for (const PadGap* sib : part_siblings_of(problem, rules[index]))
            if (in_park[sib->anchor]) is_sib_anchor[sib->anchor] = 1;
    const auto part_area = [&](std::size_t part) {
        const Box gate = problem.footprints[problem.parts[part].footprint].top.gate_box;
        return static_cast<double>(gate.width()) * static_cast<double>(gate.height());
    };
    std::stable_sort(to_park.begin(), to_park.end(), [&](std::size_t a, std::size_t b) {
        if (rules[a].limit != rules[b].limit) return rules[a].limit < rules[b].limit;
        if (is_sib_anchor[rules[a].member] != is_sib_anchor[rules[b].member])
            return is_sib_anchor[rules[a].member] > is_sib_anchor[rules[b].member];
        const double area_a = part_area(rules[a].member), area_b = part_area(rules[b].member);
        if (area_a != area_b) return area_a > area_b;
        return a < b;
    });
    return to_park;
}

void try_reseat_sibling_group(Kernel& kernel, std::size_t owner, const std::vector<std::size_t>& wanting,
                                const std::vector<std::vector<std::size_t>>& served, const std::vector<Point>& near,
                                const std::vector<char>& settled,
                                const std::vector<std::pair<std::size_t, std::size_t>>& all_diff_pairs,
                                const std::vector<DiffPassiveCouple>& diff_couples,
                                const std::vector<std::size_t>& field_source_parts, AttractReport& report) {
    if (wanting.size() < 2) return;
    const Problem& problem = kernel.problem();
    const auto& rules = problem.constraints.soft_gaps;
    const Snapshot before = kernel.snapshot();
    const std::vector<std::size_t> to_park = collect_to_park_group(kernel, wanting, served);
    if (to_park.size() < 2) {
        kernel.restore(before);
        return;
    }
    for (const std::size_t index : to_park) kernel.park(rules[index].member);
    const auto sib_fn = [&](std::size_t sa, std::size_t pa) { return sib_anchor_is_met(kernel, sa, pa); };
    bool all_reseated = true;
    for (const std::size_t index : to_park) {
        const PadGap& rule = rules[index];
        const std::size_t part = rule.member;
        const Part& part_item = problem.parts[part];
        std::vector<const PadGap*> sibs;
        for (const PadGap* sib : part_siblings_of(problem, rule))
            if (!kernel.parked(sib->anchor)) sibs.push_back(sib);
        const bool flips = !part_item.fixed && !part_item.top_only && problem.footprints[part_item.footprint].flippable;
        const sink_detail::RuleSeatContext ctx = sink_detail::make_rule_seat_context(
            kernel, rule, owner, before.placement[part], sibs, settled, sib_fn, all_diff_pairs, diff_couples,
            field_source_parts, false, false, false, flips);
        if (!ctx.valid) {
            all_reseated = false;
            break;
        }
        bool placed_part = false;
        for (const sink_detail::Seat& seat : sink_detail::build_rule_seats(ctx, near, false, true, false)) {
            if (!kernel.crowds_escape(part, seat.pose) && kernel.seat(part, seat.pose)) {
                placed_part = true;
                break;
            }
        }
        if (!placed_part) {
            all_reseated = false;
            break;
        }
    }
    const bool legal = all_reseated &&
                       std::none_of(to_park.begin(), to_park.end(), [&](std::size_t index) {
                           const std::size_t part = rules[index].member;
                           return kernel.parked(part) || kernel.breach(part).has_value();
                       }) &&
                       std::none_of(wanting.begin(), wanting.end(),
                                    [&](std::size_t index) { return kernel.breach(rules[index].member).has_value(); });
    if (!legal) {
        kernel.restore(before);
        return;
    }
    for (const std::size_t index : wanting)
        if (rule_is_met(kernel, rules[index])) ++report.together;
}

}

AttractReport attract(Kernel& kernel, Nm pitch, Nm reach) {
    const Problem& problem = kernel.problem();
    AttractReport report;
    report.routed_before = kernel.routed_length();
    const auto& rules = problem.constraints.soft_gaps;
    const std::vector<std::size_t> order = ordered_soft_gap_indices(problem);
    const auto all_diff_pairs = diff_pair_nets(problem);
    const auto diff_couples = diff_pair_passive_couples(problem);
    std::vector<std::size_t> field_source_parts;
    for (std::size_t p = 0; p < problem.parts.size(); ++p)
        if (problem.parts[p].field_source) field_source_parts.push_back(p);
    for (const std::size_t index : order)
        if (rule_is_met(kernel, rules[index])) ++report.met_before;
    std::vector<char> settled(problem.parts.size(), 0);
    for (const PadGap& rule : rules)
        if (rule.path) settled[rule.anchor] = settled[rule.member] = 1;
    for (const PadGap& rule : problem.constraints.pad_gaps)
        if (rule.path) settled[rule.anchor] = settled[rule.member] = 1;
    std::vector<std::vector<std::size_t>> served(problem.parts.size());
    for (const std::size_t index : order) served[rules[index].anchor].push_back(rules[index].member);
    std::map<Nm, std::vector<Point>> rings;
    const std::vector<Point> aside = seat_ring(pitch, static_cast<Nm>(constants::aside_reach.value), {0, 0});
    for (const std::size_t index : order)
        process_single_attract_rule(kernel, rules[index], pitch, reach, served, aside, rings, all_diff_pairs,
                                    diff_couples, field_source_parts, settled, report);
    std::map<std::size_t, std::vector<std::size_t>> siblings;
    for (const std::size_t index : order) {
        if (rule_is_met(kernel, rules[index])) continue;
        auto& list = siblings[rules[index].anchor];
        if (std::none_of(list.begin(), list.end(),
                         [&](std::size_t prev) { return rules[prev].member == rules[index].member; }))
            list.push_back(index);
    }
    const std::vector<Point> near =
        seat_ring(pitch, std::max(reach, static_cast<Nm>(constants::ring_limit.value)), {0, 0});
    for (const auto& [owner, wanting] : siblings)
        try_reseat_sibling_group(kernel, owner, wanting, served, near, settled, all_diff_pairs, diff_couples,
                                 field_source_parts, report);
    sink_detail::orient_inline_and_bypass_parts(problem, kernel);
    for (const std::size_t index : order)
        if (rule_is_met(kernel, rules[index])) ++report.met_after;
    report.routed_after = kernel.routed_length();
    return report;
}

}
