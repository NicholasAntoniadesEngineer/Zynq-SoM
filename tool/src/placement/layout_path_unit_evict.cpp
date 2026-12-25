#include "layout_path_unit_internal.hpp"

namespace schgen::layout::path_unit_detail {

namespace {

const PadGap* primary_hold(const UnitState& state, std::size_t p) {
    const Problem& problem = state.shared.problem;
    const Kernel& kernel = state.shared.kernel;
    const PadGap* best = nullptr;
    for (const PadGap& rule : problem.constraints.pad_gaps) {
        if (!rule.derived || !rule.rigid || rule.path || rule.sense != Sense::at_most) continue;
        if (rule.member != p || kernel.parked(rule.anchor)) continue;
        if (!best || rule.limit < best->limit) best = &rule;
    }
    if (best) return best;
    for (const PadGap& rule : problem.constraints.pad_gaps) {
        if (!rule.derived || !rule.rigid || rule.path || rule.sense != Sense::at_most) continue;
        if (rule.anchor != p || kernel.parked(rule.member)) continue;
        if (!best || rule.limit < best->limit) best = &rule;
    }
    return best;
}

Point anchor_target(const UnitState& state, std::size_t p, const Pose& orig) {
    const Problem& problem = state.shared.problem;
    const Kernel& kernel = state.shared.kernel;
    const PadGap* hold = primary_hold(state, p);
    if (!hold) return orig.at;
    const std::size_t peer = other_end(*hold, p);
    const Pose& peer_pose = kernel.placement()[peer];
    const Variant& variant = problem.footprints[problem.parts[peer].footprint].on(peer_pose.face);
    if (variant.name_boxes.empty()) return orig.at;
    return middle(pads_at(problem, peer, peer_pose, names_of(*hold, peer)));
}

Nm hold_gap(const UnitState& state, std::size_t p, const PadGap* hold, const Pose& pose) {
    if (!hold) return 0;
    const Kernel& kernel = state.shared.kernel;
    const Pose& anchor_pose = hold->anchor == p ? pose : kernel.placement()[hold->anchor];
    const Pose& member_pose = hold->member == p ? pose : kernel.placement()[hold->member];
    return squared_pad_gap(state.shared.problem, *hold, anchor_pose, member_pose);
}

bool active_pad_gaps_ok(const UnitState& state, std::size_t p, const Pose& pose) {
    const Problem& problem = state.shared.problem;
    const Kernel& kernel = state.shared.kernel;
    for (std::size_t ri = 0; ri < problem.constraints.pad_gaps.size(); ++ri) {
        const PadGap& rule = problem.constraints.pad_gaps[ri];
        if (rule.anchor != p && rule.member != p) continue;
        const std::size_t peer = other_end(rule, p);
        if (peer != p && kernel.parked(peer)) continue;
        const Pose& anchor_pose = rule.anchor == p ? pose : kernel.placement()[rule.anchor];
        const Pose& member_pose = rule.member == p ? pose : kernel.placement()[rule.member];
        const Nm sq = squared_pad_gap(problem, rule, anchor_pose, member_pose);
        const Nm lim = kernel.pad_gap_limit(ri);
        if (rule.sense == Sense::at_least) {
            if (sq < squared(lim)) return false;
        } else {
            if (sq > squared(lim)) return false;
        }
    }
    return true;
}

bool is_evictable_bystander(const UnitState& state, std::size_t p, const std::vector<char>& in_pileup,
                            const Violation& rej) {
    if (rej.kind == Breach::contract || rej.kind == Breach::group_bound || rej.kind == Breach::dispersion) return false;
    const std::size_t b = rej.part == p ? rej.other : rej.part;
    const Kernel& kernel = state.shared.kernel;
    const Problem& problem = state.shared.problem;
    if (b >= state.shared.count || b == p || state.unit[b] || in_pileup[b] || kernel.parked(b)) return false;
    const Part& bp = problem.parts[b];
    return !stays(bp) && bp.fanout_pins <= static_cast<int>(constants::small_pins.value) &&
           (kernel.movable_alone(b) || kernel.releasable(b));
}

bool reseat_bystander(const UnitState& state, std::size_t b, const Pose& orig_b) {
    const Problem& problem = state.shared.problem;
    Kernel& kernel = state.shared.kernel;
    const Part& bp = problem.parts[b];
    const Footprint& bfp = problem.footprints[bp.footprint];
    const Face alt = opposite(orig_b.face);
    const bool can_alt = !bp.fixed && bfp.flippable && (alt == Face::top || !bp.top_only);
    for (const std::vector<Point>* ring : {&state.shared.aside, &state.shared.wide})
        for (const Point by : *ring)
            for (const Face f : {orig_b.face, alt}) {
                if (f != orig_b.face && !can_alt) continue;
                for (int q = 0; q < turn_count; ++q) {
                    const Pose pose{shifted(orig_b.at, by), combined(orig_b.turn, static_cast<Turn>(q)), f};
                    if (kernel.crowds_escape(b, pose)) continue;
                    if (kernel.seat(b, pose)) return true;
                }
            }
    return false;
}

bool try_evict_pose(const UnitState& state, const std::vector<char>& in_pileup, std::size_t p, const Pose& pose,
                    std::size_t& tries) {
    Kernel& kernel = state.shared.kernel;
    const std::size_t max_tries = static_cast<std::size_t>(constants::evict_tries.value);
    const std::size_t max_blockers = static_cast<std::size_t>(constants::clear_crowd_cap.value);
    if (tries >= max_tries) return false;
    if (kernel.crowds_escape(p, pose) || !active_pad_gaps_ok(state, p, pose)) return false;
    const auto initial = kernel.seat_rejection(p, pose);
    if (!initial) return kernel.seat(p, pose);
    if (!is_evictable_bystander(state, p, in_pileup, *initial)) return false;
    ++tries;
    const Snapshot snap = kernel.snapshot();
    std::vector<std::pair<std::size_t, Pose>> evicted;
    bool cleared = false;
    for (std::size_t step = 0; step < max_blockers; ++step) {
        const auto rej = kernel.seat_rejection(p, pose);
        if (!rej) {
            cleared = true;
            break;
        }
        if (!is_evictable_bystander(state, p, in_pileup, *rej)) break;
        const std::size_t b = rej->part == p ? rej->other : rej->part;
        if (!kernel.movable_alone(b) && !kernel.release(b)) break;
        evicted.emplace_back(b, kernel.placement()[b]);
        kernel.park(b);
    }
    if (!cleared && !kernel.seat_rejection(p, pose)) cleared = true;
    bool ok = cleared && kernel.seat(p, pose);
    for (std::size_t idx = 0; ok && idx < evicted.size(); ++idx)
        ok = reseat_bystander(state, evicted[idx].first, evicted[idx].second) &&
             !kernel.breach(evicted[idx].first).has_value();
    if (ok && !kernel.breach(p).has_value()) return true;
    kernel.restore(snap);
    return false;
}

bool evict_and_seat_parked(const UnitState& state, const std::vector<char>& in_pileup, std::size_t p, const Pose& orig,
                           bool minimize_anchor_gap) {
    const Problem& problem = state.shared.problem;
    const Part& item = problem.parts[p];
    const Footprint& fp = problem.footprints[item.footprint];
    const Face other = opposite(orig.face);
    const bool can_other = !item.fixed && fp.flippable && (other == Face::top || !item.top_only);
    const Point target = minimize_anchor_gap ? anchor_target(state, p, orig) : orig.at;
    const PadGap* hold = minimize_anchor_gap ? primary_hold(state, p) : nullptr;
    const std::size_t max_tries = static_cast<std::size_t>(constants::evict_tries.value);
    std::size_t tries = 0;
    if (!minimize_anchor_gap && try_evict_pose(state, in_pileup, p, orig, tries)) return true;
    for (const std::vector<Point>* ring : {&state.shared.aside, &state.shared.wide}) {
        if (tries >= max_tries) break;
        for (const Point by : *ring) {
            if (tries >= max_tries) break;
            const Point at = minimize_anchor_gap
                                 ? Point{on_grid(target.x + by.x, state.shared.pitch),
                                         on_grid(target.y + by.y, state.shared.pitch)}
                                 : shifted(orig.at, by);
            for (const Face face : {orig.face, other}) {
                if (face != orig.face && !can_other) continue;
                if (minimize_anchor_gap && hold) {
                    std::array<std::pair<Nm, Pose>, turn_count> turns;
                    for (int q = 0; q < turn_count; ++q) {
                        const Pose pose{at, combined(orig.turn, static_cast<Turn>(q)), face};
                        turns[static_cast<std::size_t>(q)] = {hold_gap(state, p, hold, pose), pose};
                    }
                    std::stable_sort(turns.begin(), turns.end(),
                                     [](const auto& a, const auto& b) { return a.first < b.first; });
                    for (const auto& [g, pose] : turns) {
                        (void)g;
                        if (try_evict_pose(state, in_pileup, p, pose, tries)) return true;
                        if (tries >= max_tries) break;
                    }
                } else {
                    for (int q = 0; q < turn_count; ++q) {
                        const Pose pose{at, combined(orig.turn, static_cast<Turn>(q)), face};
                        if (try_evict_pose(state, in_pileup, p, pose, tries)) return true;
                        if (tries >= max_tries) break;
                    }
                }
            }
        }
    }
    return false;
}

bool seat_best_turn(const UnitState& state, std::size_t p, const Pose& orig, bool minimize_anchor_gap,
                    const PadGap* hold, Point at, Face face, const Box* check_outline) {
    const Problem& problem = state.shared.problem;
    Kernel& kernel = state.shared.kernel;
    if (!minimize_anchor_gap || !hold) {
        for (int quarter = 0; quarter < turn_count; ++quarter) {
            const Pose pose{at, combined(orig.turn, static_cast<Turn>(quarter)), face};
            if (check_outline && !inside(gate_at(problem, p, pose), *check_outline)) continue;
            if (!kernel.crowds_escape(p, pose) && kernel.seat(p, pose)) return true;
        }
        return false;
    }
    std::optional<Pose> best_pose;
    Nm best_gap = std::numeric_limits<Nm>::max();
    for (int quarter = 0; quarter < turn_count; ++quarter) {
        const Pose pose{at, combined(orig.turn, static_cast<Turn>(quarter)), face};
        if (check_outline && !inside(gate_at(problem, p, pose), *check_outline)) continue;
        if (kernel.crowds_escape(p, pose) || kernel.seat_rejection(p, pose).has_value()) continue;
        const Nm gap = hold_gap(state, p, hold, pose);
        if (!best_pose || gap < best_gap) {
            best_gap = gap;
            best_pose = pose;
        }
    }
    return best_pose && kernel.seat(p, *best_pose);
}

bool seat_parked(const UnitState& state, const std::vector<char>& in_pileup, std::size_t p, const Pose& orig,
                 bool minimize_anchor_gap) {
    const Problem& problem = state.shared.problem;
    Kernel& kernel = state.shared.kernel;
    const Part& item = problem.parts[p];
    const Footprint& fp = problem.footprints[item.footprint];
    const Face other = opposite(orig.face);
    const bool can_other = !item.fixed && fp.flippable && (other == Face::top || !item.top_only);
    const PadGap* hold = minimize_anchor_gap ? primary_hold(state, p) : nullptr;
    const Point target = minimize_anchor_gap ? anchor_target(state, p, orig) : orig.at;
    if (!minimize_anchor_gap) {
        if (!kernel.crowds_escape(p, orig) && kernel.seat(p, orig)) return true;
    } else if (seat_best_turn(state, p, orig, minimize_anchor_gap, hold, orig.at, orig.face, nullptr)) {
        return true;
    }
    for (const std::vector<Point>* ring : {&state.shared.aside, &state.shared.wide})
        for (const Point by : *ring) {
            const Point at = minimize_anchor_gap
                                 ? Point{on_grid(target.x + by.x, state.shared.pitch),
                                         on_grid(target.y + by.y, state.shared.pitch)}
                                 : shifted(orig.at, by);
            for (const Face face : {orig.face, other}) {
                if (face != orig.face && !can_other) continue;
                if (seat_best_turn(state, p, orig, minimize_anchor_gap, hold, at, face, nullptr)) return true;
            }
        }
    const Box outline = kernel.board().outline();
    const Nm step = static_cast<Nm>(constants::rehome_pitch.value);
    std::vector<std::pair<double, Point>> sites;
    for (Nm x = on_grid(outline.x0, step); x <= outline.x1; x += step)
        for (Nm y = on_grid(outline.y0, step); y <= outline.y1; y += step) {
            const Point at{x, y};
            sites.emplace_back(apart(at, target), at);
        }
    std::sort(sites.begin(), sites.end(), [](const auto& a, const auto& b) {
        if (a.first != b.first) return a.first < b.first;
        return a.second.x != b.second.x ? a.second.x < b.second.x : a.second.y < b.second.y;
    });
    for (const auto& [dist, at] : sites) {
        (void)dist;
        for (const Face face : {orig.face, other}) {
            if (face != orig.face && !can_other) continue;
            if (seat_best_turn(state, p, orig, minimize_anchor_gap, hold, at, face, &outline)) return true;
        }
    }
    return evict_and_seat_parked(state, in_pileup, p, orig, minimize_anchor_gap);
}

}

void reseat_pileup(const UnitState& state, const std::vector<std::size_t>& pileup, const std::vector<char>& in_pileup,
                   const Placement& saved_poses, bool minimize_anchor_gap) {
    const Problem& problem = state.shared.problem;
    const Kernel& kernel = state.shared.kernel;
    for (const std::size_t p : pileup) {
        if (!kernel.parked(p)) continue;
        Pose orig = saved_poses[p];
        bool shifted_orig = false;
        if (p < problem.ownership.size() && problem.ownership[p].owner) {
            const std::size_t owner = *problem.ownership[p].owner;
            if (!kernel.parked(owner) && kernel.placement()[owner].at != saved_poses[owner].at) {
                orig.at = shifted(orig.at, {kernel.placement()[owner].at.x - saved_poses[owner].at.x,
                                            kernel.placement()[owner].at.y - saved_poses[owner].at.y});
                shifted_orig = true;
            }
        }
        if (seat_parked(state, in_pileup, p, orig, minimize_anchor_gap)) continue;
        if (shifted_orig) seat_parked(state, in_pileup, p, saved_poses[p], minimize_anchor_gap);
    }
}

}
