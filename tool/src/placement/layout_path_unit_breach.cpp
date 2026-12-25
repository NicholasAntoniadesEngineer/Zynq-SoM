#include "layout_path_unit_internal.hpp"

namespace schgen::layout::path_unit_detail {

namespace {

double part_area(const Problem& problem, std::size_t part, const Placement& place) {
    return area_mm2(gate_at(problem, part, place[part]));
}

void sort_by_area_fanout(const Problem& problem, const Placement& place, std::vector<std::size_t>& movers) {
    std::sort(movers.begin(), movers.end(), [&](std::size_t a, std::size_t b) {
        const double area_a = part_area(problem, a, place);
        const double area_b = part_area(problem, b, place);
        if (area_a != area_b) return area_a < area_b;
        if (problem.parts[a].fanout_pins != problem.parts[b].fanout_pins)
            return problem.parts[a].fanout_pins < problem.parts[b].fanout_pins;
        return a < b;
    });
}

bool try_rehome_mover(UnitState& state, std::size_t mover) {
    const Problem& problem = state.shared.problem;
    Kernel& kernel = state.shared.kernel;
    if (stays(problem.parts[mover])) return false;
    const auto& cluster = state.shared.clusters.units[state.shared.clusters.unit_of[mover]];
    const bool use_cluster = std::none_of(cluster.begin(), cluster.end(), [&](std::size_t p) {
        return state.unit[p] || stays(problem.parts[p]);
    });
    const std::vector<std::size_t> target = use_cluster ? cluster : std::vector<std::size_t>{mover};
    const Snapshot snap = kernel.snapshot();
    bool free = true;
    for (const std::size_t p : target)
        if (!kernel.parked(p) && !kernel.movable_alone(p) && !kernel.release(p)) {
            free = false;
            break;
        }
    if (free && rehome(kernel, target)) return true;
    kernel.restore(snap);
    if (use_cluster && target.size() > 1) {
        const Snapshot single_snap = kernel.snapshot();
        if ((kernel.movable_alone(mover) || kernel.release(mover)) && rehome(kernel, {mover})) return true;
        kernel.restore(single_snap);
    }
    return false;
}

void step_aside_breaches(UnitState& state) {
    const Problem& problem = state.shared.problem;
    Kernel& kernel = state.shared.kernel;
    for (bool stepped_any = true; stepped_any;) {
        stepped_any = false;
        std::vector<std::size_t> movers;
        for (const Violation& violation : unit_breaches(state)) {
            if (violation.kind == Breach::dispersion) {
                state.dispersed.insert(problem.parts[violation.part].group);
                continue;
            }
            const std::size_t mover = state.unit[violation.part] ? violation.other : violation.part;
            if (mover >= state.shared.count || state.unit[mover]) continue;
            if (problem.parts[mover].part_class == PartClass::test_point && !kernel.parked(mover) &&
                (kernel.movable_alone(mover) || kernel.release(mover))) {
                kernel.park(mover);
                stepped_any = true;
                continue;
            }
            if (std::find(movers.begin(), movers.end(), mover) == movers.end()) movers.push_back(mover);
        }
        sort_by_area_fanout(problem, kernel.placement(), movers);
        for (const std::size_t mover : movers) {
            const Part& item = problem.parts[mover];
            if (stays(item) || kernel.parked(mover)) continue;
            if (!(kernel.movable_alone(mover) || kernel.release(mover))) continue;
            if (steps_aside(kernel, mover, state.shared.aside) || steps_aside(kernel, mover, state.shared.wide))
                stepped_any = true;
        }
    }
}

bool rehome_breaches(UnitState& state) {
    const Problem& problem = state.shared.problem;
    Kernel& kernel = state.shared.kernel;
    std::vector<std::size_t> rehome_movers;
    for (const Violation& violation : unit_breaches(state)) {
        if (violation.kind == Breach::dispersion) continue;
        const std::size_t mover = state.unit[violation.part] ? violation.other : violation.part;
        if (mover >= state.shared.count || state.unit[mover] || stays(problem.parts[mover]) || kernel.parked(mover))
            continue;
        if (std::find(rehome_movers.begin(), rehome_movers.end(), mover) == rehome_movers.end())
            rehome_movers.push_back(mover);
    }
    sort_by_area_fanout(problem, kernel.placement(), rehome_movers);
    bool rehomed_any = false;
    for (const std::size_t mover : rehome_movers)
        if (try_rehome_mover(state, mover)) rehomed_any = true;
    return rehomed_any;
}

Nm current_board_span(const Kernel& kernel) {
    const Board& b = kernel.board();
    return std::min(
        static_cast<Nm>(std::ceil(std::hypot(static_cast<double>(b.width), static_cast<double>(b.height)))),
        static_cast<Nm>(constants::span_limit.value));
}

void relax_and_widen_pileup(UnitState& state, const std::vector<std::size_t>& pileup, const std::vector<char>& in_pileup,
                            const Placement& saved_poses, const Snapshot& parked_snap,
                            std::vector<std::size_t>& relaxed_rules, std::vector<char>& stuck_parts) {
    const Problem& problem = state.shared.problem;
    Kernel& kernel = state.shared.kernel;
    const auto any_parked = [&] {
        return std::any_of(pileup.begin(), pileup.end(), [&](std::size_t p) { return kernel.parked(p); });
    };
    bool used_relax = false;
    if (any_parked()) {
        for (const std::size_t p : pileup)
            if (kernel.parked(p)) stuck_parts[p] = 1;
        std::vector<std::size_t> to_relax;
        for (std::size_t ri = 0; ri < problem.constraints.pad_gaps.size(); ++ri) {
            const PadGap& rule = problem.constraints.pad_gaps[ri];
            if (!rule.derived || !rule.rigid || rule.path || rule.sense != Sense::at_most) continue;
            if (stuck_parts[rule.member] || stuck_parts[rule.anchor]) to_relax.push_back(ri);
        }
        if (!to_relax.empty()) {
            kernel.restore(parked_snap);
            const Nm board_span = current_board_span(kernel);
            for (const std::size_t ri : to_relax) {
                const PadGap& rule = problem.constraints.pad_gaps[ri];
                if (kernel.set_derived_hold(ri, std::max(rule.limit, board_span))) relaxed_rules.push_back(ri);
            }
            used_relax = !relaxed_rules.empty();
            reseat_pileup(state, pileup, in_pileup, saved_poses, used_relax);
        }
    }
    for (std::size_t step = 0; step < static_cast<std::size_t>(constants::widen_steps.value) && any_parked(); ++step) {
        for (const Side side : {Side::east, Side::south, Side::west, Side::north})
            if (!widen(kernel, state.shared.settings, side, state.shared.settings.first_step))
                open_side(kernel, state.shared.settings, side, state.shared.settings.first_step);
        if (!relaxed_rules.empty()) {
            const Nm board_span = current_board_span(kernel);
            for (const std::size_t ri : relaxed_rules) {
                const PadGap& rule = problem.constraints.pad_gaps[ri];
                kernel.set_derived_hold(ri, std::max(rule.limit, board_span));
            }
        }
        reseat_pileup(state, pileup, in_pileup, saved_poses, used_relax);
    }
}

std::vector<std::size_t> collect_pileup_movers(const UnitState& state, const std::vector<Violation>& remaining) {
    const Problem& problem = state.shared.problem;
    const Kernel& kernel = state.shared.kernel;
    std::vector<std::size_t> pileup;
    for (const Violation& violation : remaining) {
        if (violation.kind == Breach::dispersion) return {};
        const std::size_t mover = state.unit[violation.part] ? violation.other : violation.part;
        if (mover >= state.shared.count || state.unit[mover] || stays(problem.parts[mover])) return {};
        if (std::find(pileup.begin(), pileup.end(), mover) == pileup.end()) pileup.push_back(mover);
    }
    if (pileup.empty()) return {};
    const std::size_t base_count = pileup.size();
    for (std::size_t idx = 0; idx < base_count; ++idx) {
        const std::vector<char> under = owned_under(problem, pileup[idx]);
        for (std::size_t other = 0; other < state.shared.count; ++other)
            if (under[other] && !state.unit[other] && !stays(problem.parts[other]) && !kernel.parked(other) &&
                std::find(pileup.begin(), pileup.end(), other) == pileup.end())
                pileup.push_back(other);
    }
    return pileup;
}

void finalize_pileup_resolution(UnitState& state, const std::vector<std::size_t>& pileup,
                                const std::set<ViolationKey>& pre_other_breaches, const Snapshot& pre_pileup,
                                const std::vector<std::size_t>& relaxed_rules, const std::vector<char>& stuck_parts) {
    const Problem& problem = state.shared.problem;
    Kernel& kernel = state.shared.kernel;
    bool side_effect = false;
    for (const Violation& violation : kernel.violations()) {
        if (violation.kind == Breach::stub) continue;
        if (!pre_other_breaches.count(violation_key(violation))) {
            side_effect = true;
            break;
        }
    }
    const bool any_parked =
        std::any_of(pileup.begin(), pileup.end(), [&](std::size_t p) { return kernel.parked(p); });
    const bool pile_clean = !any_parked && unit_breaches(state).empty() && !side_effect &&
                            std::none_of(pileup.begin(), pileup.end(),
                                         [&](std::size_t p) { return kernel.breach(p).has_value(); });
    if (!pile_clean) {
        kernel.restore(pre_pileup);
        return;
    }
    if (!relaxed_rules.empty()) {
        const Nm slack = hold_policy().hold_slack;
        for (const std::size_t ri : relaxed_rules) {
            const PadGap& rule = problem.constraints.pad_gaps[ri];
            const Nm tightened = std::max(
                rule.limit, std::max(rule.reach, pad_gap_length(problem, rule, kernel.placement())) + slack);
            kernel.set_derived_hold(ri, tightened);
            if (tightened > rule.limit)
                for (const std::size_t endpoint : {rule.member, rule.anchor})
                    if (stuck_parts[endpoint] &&
                        std::find(state.group_relaxed_parts.begin(), state.group_relaxed_parts.end(), endpoint) ==
                            state.group_relaxed_parts.end())
                        state.group_relaxed_parts.push_back(endpoint);
        }
    }
}

void resolve_pileup_breaches(UnitState& state, const std::vector<Violation>& remaining) {
    const Problem& problem = state.shared.problem;
    Kernel& kernel = state.shared.kernel;
    std::vector<std::size_t> pileup = collect_pileup_movers(state, remaining);
    if (pileup.empty()) return;
    std::vector<char> in_pileup(state.shared.count, 0);
    for (const std::size_t p : pileup) in_pileup[p] = 1;
    std::set<ViolationKey> pre_other_breaches;
    for (const Violation& violation : kernel.violations()) {
        if (violation.kind == Breach::stub) continue;
        const bool touches_unit =
            state.unit[violation.part] || (violation.other < state.shared.count && state.unit[violation.other]);
        const bool touches_pile =
            in_pileup[violation.part] || (violation.other < state.shared.count && in_pileup[violation.other]);
        if (!touches_unit && !touches_pile) pre_other_breaches.insert(violation_key(violation));
    }
    const Snapshot pre_pileup = kernel.snapshot();
    const Placement saved_poses = kernel.placement();
    for (const std::size_t p : pileup)
        if (!kernel.parked(p) && !kernel.movable_alone(p) && !kernel.release(p)) {
            kernel.restore(pre_pileup);
            return;
        }
    for (const std::size_t p : pileup)
        if (!kernel.parked(p)) kernel.park(p);
    if (!unit_breaches(state).empty()) {
        kernel.restore(pre_pileup);
        return;
    }
    const auto owner_in_pileup = [&](std::size_t p) {
        return p < problem.ownership.size() && problem.ownership[p].owner && in_pileup[*problem.ownership[p].owner];
    };
    std::sort(pileup.begin(), pileup.end(), [&](std::size_t a, std::size_t b) {
        const int tier_a = owner_in_pileup(a) ? 1 : 0;
        const int tier_b = owner_in_pileup(b) ? 1 : 0;
        if (tier_a != tier_b) return tier_a < tier_b;
        const double area_a = part_area(problem, a, saved_poses);
        const double area_b = part_area(problem, b, saved_poses);
        if (area_a != area_b) return area_a > area_b;
        return a < b;
    });
    const Snapshot parked_snap = kernel.snapshot();
    reseat_pileup(state, pileup, in_pileup, saved_poses, false);
    std::vector<std::size_t> relaxed_rules;
    std::vector<char> stuck_parts(state.shared.count, 0);
    relax_and_widen_pileup(state, pileup, in_pileup, saved_poses, parked_snap, relaxed_rules, stuck_parts);
    finalize_pileup_resolution(state, pileup, pre_other_breaches, pre_pileup, relaxed_rules, stuck_parts);
}

}

ViolationKey violation_key(const Violation& violation) {
    return std::make_tuple(static_cast<int>(violation.kind), std::min(violation.part, violation.other),
                           std::max(violation.part, violation.other));
}

std::vector<Violation> unit_breaches(const UnitState& state) {
    std::vector<Violation> found;
    for (const Violation& violation : state.shared.kernel.violations()) {
        const bool touches =
            state.unit[violation.part] || (violation.other < state.shared.count && state.unit[violation.other]);
        if (touches && violation.kind != Breach::stub) found.push_back(violation);
    }
    return found;
}

void resolve_unit_breaches(UnitState& state) {
    for (;;) {
        step_aside_breaches(state);
        if (!rehome_breaches(state)) break;
    }
    const std::vector<Violation> remaining = unit_breaches(state);
    if (!remaining.empty()) resolve_pileup_breaches(state, remaining);
}

}
