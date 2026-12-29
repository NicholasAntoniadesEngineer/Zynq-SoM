#include "layout_squeeze_internal.hpp"
#include "schgen/layout_adapter.hpp"
#include "schgen/layout_construct.hpp"

namespace schgen::layout::squeeze_detail {

std::vector<std::size_t> Squeezer::park_free_taps() {
    std::vector<std::size_t> parked_taps;
    for (std::size_t part = 0; part < problem_.parts.size(); ++part) {
        if (!free_tap_[part] || kernel_.parked(part) || !kernel_.movable_alone(part)) continue;
        kernel_.park(part);
        parked_taps.push_back(part);
    }
    return parked_taps;
}

std::vector<Faller> Squeezer::collect_fallers(bool along_x, Nm pivot, Nm edge_margin) const {
    const Box outline = kernel_.board().outline();
    const Side low_side = along_x ? Side::west : Side::north;
    const Side high_side = along_x ? Side::east : Side::south;
    std::vector<Faller> fallers;
    for (std::size_t unit = 0; unit < bundles_.units.size(); ++unit) {
        const auto& members = bundles_.units[unit];
        if (problem_.parts[members.front()].fixed || waiting(unit)) continue;
        bool held = false;
        Box hull = gate_at(problem_, members.front(), kernel_.placement()[members.front()]);
        for (const std::size_t member : members) {
            if (kernel_.parked(member)) continue;
            const Part& item = problem_.parts[member];
            const Pose& pose = kernel_.placement()[member];
            hull = united(hull, gate_at(problem_, member, pose));
            held = held || (item.edge && (facing(item, pose) == low_side || facing(item, pose) == high_side));
        }
        const bool near_edge =
            along_x ? (hull.x0 - outline.x0 <= edge_margin || outline.x1 - hull.x1 <= edge_margin)
                    : (hull.y0 - outline.y0 <= edge_margin || outline.y1 - hull.y1 <= edge_margin);
        if (!held)
            fallers.push_back({unit, along_x ? (hull.x0 + hull.x1) / 2 : (hull.y0 + hull.y1) / 2, near_edge});
    }
    std::stable_sort(fallers.begin(), fallers.end(), [&](const Faller& a, const Faller& b) {
        const Nm far_a = a.centre < pivot ? pivot - a.centre : a.centre - pivot;
        const Nm far_b = b.centre < pivot ? pivot - b.centre : b.centre - pivot;
        return far_a < far_b;
    });
    return fallers;
}

std::size_t Squeezer::fall_unit(const Faller& faller, bool along_x, Nm pivot, Nm wire_slack) {
    const Nm reach = faller.centre < pivot ? pivot - faller.centre : faller.centre - pivot;
    const Nm step = faller.centre < pivot ? options_.pitch : -options_.pitch;
    Nm left = reach / options_.pitch, stride = 1;
    while (stride * 2 <= left) stride *= 2;
    const Nm start_pulled = kernel_.pulled_length();
    const bool fast = unit_reserve_free(faller.unit);
    MoveCheckpoint guard(kernel_, fast ? unit_poses(faller.unit) : std::vector<Move>{}, fast);
    std::size_t moved = 0;
    std::vector<Move> moves_buf;
    while (stride > 0 && left > 0) {
        if (stride > left) {
            stride /= 2;
            continue;
        }
        const Nm by = step * stride;
        carried_into(faller.unit, along_x ? Point{by, 0} : Point{0, by}, moves_buf);
        if (kernel_.move_many(moves_buf)) {
            if (kernel_.pulled_length() <= start_pulled + wire_slack) {
                moved += static_cast<std::size_t>(stride);
                left -= stride;
                guard.refresh(fast ? unit_poses(faller.unit) : std::vector<Move>{});
                continue;
            }
            guard.revert();
        }
        stride /= 2;
    }
    return moved;
}

bool Squeezer::reseat_parked_taps(const std::vector<std::size_t>& parked_taps, const Snapshot& pre_fall) {
    for (const std::size_t tp : parked_taps) {
        if (kernel_.seat(tp, pre_fall.placement[tp])) continue;
        if (reseat_tap(tp)) continue;
        kernel_.restore(pre_fall);
        return false;
    }
    return true;
}

std::size_t Squeezer::fall(bool along_x) {
    const Snapshot pre_fall = kernel_.snapshot();
    const std::vector<std::size_t> parked_taps = park_free_taps();
    const Nm pivot = pivot_of(along_x);
    const Nm edge_margin = static_cast<Nm>(constants::fall_edge_margin.value);
    const Nm base_slack = static_cast<Nm>(constants::fall_wire_slack.value);
    const Nm edge_slack = static_cast<Nm>(constants::fall_edge_slack.value);
    const std::vector<Faller> fallers = collect_fallers(along_x, pivot, edge_margin);
    std::size_t moved = 0;
    for (const auto& faller : fallers)
        moved += fall_unit(faller, along_x, pivot, faller.near_edge ? edge_slack : base_slack);
    if (!parked_taps.empty() && !reseat_parked_taps(parked_taps, pre_fall)) return 0;
    return moved;
}

bool Squeezer::carry_edge(Attempt& attempt) {
    if (!kernel_.outline_holds()) {
        attempt.blocker = "fixed copper or the module";
        return false;
    }
    settled_.assign(bundles_.units.size(), 0);
    const Point in = inward(attempt.side);
    const Point by{in.x * attempt.step, in.y * attempt.step};
    std::vector<Move> moves;
    for (std::size_t part = 0; part < problem_.parts.size(); ++part) {
        const Part& item = problem_.parts[part];
        const std::size_t unit = bundles_.unit_of[part];
        if (item.corner || !item.edge || facing(item, kernel_.placement()[part]) != attempt.side || settled_[unit])
            continue;
        settled_[unit] = 1;
        const std::vector<Move> unit_moves = carried(unit, by);
        moves.insert(moves.end(), unit_moves.begin(), unit_moves.end());
    }
    append_corner_moves(moves);
    if (!kernel_.force(moves)) {
        attempt.blocker = "a reserved field cannot follow its edge";
        return false;
    }
    return true;
}

std::vector<Move> Squeezer::scale_unit_moves(bool along_x, Nm pivot, Nm span, Nm step, Nm low_shift, Nm high_shift) {
    const Side low_side = along_x ? Side::west : Side::north;
    const Side high_side = along_x ? Side::east : Side::south;
    const auto shift_of = [&](Nm coordinate) {
        const Nm distance = coordinate - pivot;
        const Nm reach = distance < 0 ? -distance : distance;
        const Nm moved = reach * step / span / options_.pitch * options_.pitch;
        return distance < 0 ? moved : -moved;
    };
    std::vector<Move> moves;
    for (std::size_t unit = 0; unit < bundles_.units.size(); ++unit) {
        const auto& members = bundles_.units[unit];
        if (problem_.parts[members.front()].fixed) continue;
        bool at_low = false, at_high = false;
        Box hull = gate_at(problem_, members.front(), kernel_.placement()[members.front()]);
        for (const std::size_t member : members) {
            const Part& item = problem_.parts[member];
            const Pose& pose = kernel_.placement()[member];
            hull = united(hull, gate_at(problem_, member, pose));
            if (!item.edge) continue;
            at_low = at_low || facing(item, pose) == low_side;
            at_high = at_high || facing(item, pose) == high_side;
        }
        if (at_low && at_high) continue;
        if (at_low || at_high) settled_[unit] = 1;
        const Nm centre = along_x ? (hull.x0 + hull.x1) / 2 : (hull.y0 + hull.y1) / 2;
        const Nm shift = at_low ? low_shift : at_high ? high_shift : shift_of(centre);
        if (shift == 0) continue;
        const std::vector<Move> unit_moves = carried(unit, along_x ? Point{shift, 0} : Point{0, shift});
        moves.insert(moves.end(), unit_moves.begin(), unit_moves.end());
    }
    append_corner_moves(moves);
    return moves;
}

bool Squeezer::take_scale(Attempt& attempt) {
    const Board old = kernel_.board();
    const Box outline = old.outline();
    const bool along_x = attempt.along_x;
    const Nm low = along_x ? outline.x0 : outline.y0;
    const Nm high = along_x ? outline.x1 : outline.y1;
    const Nm pivot = pivot_of(along_x);
    const Nm span = std::max(pivot - low, high - pivot);
    if (pivot <= low || pivot >= high) {
        attempt.blocker = "the outline no longer surrounds its centre";
        return false;
    }
    const auto shift_of = [&](Nm coordinate) {
        const Nm distance = coordinate - pivot;
        const Nm reach = distance < 0 ? -distance : distance;
        const Nm moved = reach * attempt.step / span / options_.pitch * options_.pitch;
        return distance < 0 ? moved : -moved;
    };
    const Nm low_shift = shift_of(low), high_shift = shift_of(high);
    if (low_shift == 0 && high_shift == 0) {
        attempt.blocker = "the step is below the search pitch";
        return false;
    }
    Board board = old;
    (along_x ? board.origin.x : board.origin.y) += low_shift;
    (along_x ? board.width : board.height) += high_shift - low_shift;
    const Snapshot before = kernel_.snapshot();
    kernel_.set_board(board);
    bool kept = kernel_.outline_holds();
    if (!kept) attempt.blocker = "fixed copper or the module";
    if (kept) {
        settled_.assign(bundles_.units.size(), 0);
        const std::vector<Move> moves = scale_unit_moves(along_x, pivot, span, attempt.step, low_shift, high_shift);
        kept = kernel_.force(moves);
        if (!kept) attempt.blocker = "a reserved field cannot follow its parts";
        kept = kept && settle(attempt);
    }
    if (!kept) kernel_.restore(before);
    return kept;
}

bool Squeezer::take_step(Attempt& attempt) {
    if (problem_.board.fixed_outline) {
        attempt.blocker = "outline is fixed";
        return false;
    }
    const Board board = shrunk(kernel_.board(), attempt.side, attempt.step);
    if (board.width <= 0 || board.height <= 0) {
        attempt.blocker = "the outline has no area left";
        return false;
    }
    const Snapshot before = kernel_.snapshot();
    kernel_.set_board(board);
    const bool kept = carry_edge(attempt) && settle(attempt);
    if (!kept) kernel_.restore(before);
    return kept;
}

namespace {

bool rehome_flipped(Kernel& kernel, const std::vector<std::size_t>& members, Nm pitch) {
    const Problem& problem = kernel.problem();
    std::vector<std::size_t> active;
    for (const std::size_t part : members) {
        if (kernel.parked(part)) continue;
        const Part& item = problem.parts[part];
        if (item.fixed || item.edge || item.corner) return false;
        const Face target = opposite(kernel.placement()[part].face);
        if (!problem.footprints[item.footprint].flippable || (target == Face::bottom && item.top_only))
            return false;
        active.push_back(part);
    }
    if (active.empty()) return false;
    const Snapshot saved = kernel.snapshot();
    for (const std::size_t part : active) kernel.free_field(part);
    const Box hull = hull_at(problem, kernel.placement(), active);
    const Nm pivot = hull.x0 + hull.x1;
    std::vector<Move> flipped;
    flipped.reserve(active.size());
    for (const std::size_t part : active) {
        const Pose& from = kernel.placement()[part];
        const auto across = mirrors_across_x(problem.footprints[problem.parts[part].footprint]);
        if (active.size() > 1 && !across) return false;
        const int back =
            across ? (turn_count - static_cast<int>(from.turn) + (*across ? 0 : 2)) % turn_count
                   : static_cast<int>(from.turn);
        const Point at = active.size() > 1 ? Point{pivot - from.at.x, from.at.y} : from.at;
        flipped.push_back({part, {at, static_cast<Turn>(back), opposite(from.face)}});
    }
    if (!kernel.force(flipped)) {
        kernel.restore(saved);
        return false;
    }
    if (rehome(kernel, active, pitch)) return true;
    kernel.restore(saved);
    return false;
}

std::vector<std::size_t> breach_movers(const Kernel& kernel, std::size_t part, const Violation& breach) {
    const Problem& problem = kernel.problem();
    std::vector<std::size_t> movers{part};
    const std::size_t partner = breach.part == part ? breach.other : breach.part;
    if (partner != part && partner < problem.parts.size()) movers.push_back(partner);
    if (breach.kind == Breach::reserved && !kernel.parked(part)) {
        const Box pbox = gate_at(problem, part, kernel.placement()[part]);
        for (const Reserve& reserve : problem.reserves) {
            if (!reserve.pour) continue;
            const std::size_t owner = reserve.pour->owner;
            if (owner == part || owner >= problem.parts.size() || kernel.parked(owner)) continue;
            if (overlaps(pbox, pour_box(*reserve.pour, kernel.placement()[owner], kernel.board())) &&
                std::find(movers.begin(), movers.end(), owner) == movers.end())
                movers.push_back(owner);
        }
    }
    return movers;
}

bool has_owned_pour(const Problem& problem, const std::vector<std::size_t>& members) {
    for (const Reserve& reserve : problem.reserves)
        if (reserve.pour && std::find(members.begin(), members.end(), reserve.pour->owner) != members.end())
            return true;
    return false;
}

std::vector<std::size_t> relax_scope_derived_holds(Kernel& kernel, const std::vector<char>& scope) {
    const Problem& problem = kernel.problem();
    std::vector<std::size_t> relaxed;
    const Nm span = kernel.board().width + kernel.board().height;
    for (std::size_t ri = 0; ri < problem.constraints.pad_gaps.size(); ++ri) {
        const PadGap& hold = problem.constraints.pad_gaps[ri];
        if (!hold.derived || !hold.rigid || hold.path || hold.sense != Sense::at_most) continue;
        if ((hold.member < scope.size() && scope[hold.member]) ||
            (hold.anchor < scope.size() && scope[hold.anchor])) {
            relaxed.push_back(ri);
            kernel.set_derived_hold(ri, std::max(kernel.pad_gap_limit(ri), span));
        }
    }
    return relaxed;
}

void retighten_derived_holds(Kernel& kernel, const std::vector<std::size_t>& relaxed) {
    const Problem& problem = kernel.problem();
    const Nm slack = hold_policy().hold_slack;
    for (const std::size_t ri : relaxed) {
        const PadGap& hold = problem.constraints.pad_gaps[ri];
        const Nm tightened =
            std::max(hold.limit, std::max(hold.reach, pad_gap_length(problem, hold, kernel.placement())) + slack);
        kernel.set_derived_hold(ri, tightened);
    }
}

bool small_movable_blockers(const Problem& problem, const std::vector<std::size_t>& blockers, std::size_t max_count) {
    if (blockers.size() > max_count) return false;
    const int max_pins = static_cast<int>(problem.rules.exit_pins);
    return std::all_of(blockers.begin(), blockers.end(), [&](std::size_t b) {
        const Part& item = problem.parts[b];
        return !item.fixed && !item.edge && !item.corner && !item.connector && !item.field_source &&
               !item.thermal_hot && item.fanout_pins <= max_pins;
    });
}

std::vector<Point> eviction_candidate_points(const Board& board, Point from, const std::vector<Point>& near) {
    const Box outline = board.outline();
    const Nm step = static_cast<Nm>(constants::construct_sweep.value);
    std::vector<Point> points;
    for (const Point by : near) {
        const Point p = shifted(from, by);
        if (p.x > outline.x0 && p.x < outline.x1 && p.y > outline.y0 && p.y < outline.y1) points.push_back(p);
    }
    std::vector<Point> grid;
    for (Nm x = outline.x0 + step; x < outline.x1; x += step)
        for (Nm y = outline.y0 + step; y < outline.y1; y += step) grid.push_back({x, y});
    std::sort(grid.begin(), grid.end(), [&](Point a, Point b) {
        const Nm da = squared(a.x - from.x) + squared(a.y - from.y);
        const Nm db = squared(b.x - from.x) + squared(b.y - from.y);
        return da < db;
    });
    points.insert(points.end(), grid.begin(), grid.end());
    return points;
}

bool try_rehome_with_relaxed_holds(Kernel& kernel, std::size_t mover, const std::vector<std::size_t>& u, Nm pitch);

bool evict_blockers_and_seat(Kernel& kernel, std::size_t root, const Pose& pose,
                             const std::vector<std::size_t>& blockers, const RingSet& ring_set, Nm pitch) {
    if (blockers.empty()) return kernel.move(root, pose);
    const Snapshot before = kernel.snapshot();
    if (!kernel.force({{root, pose}})) return false;
    for (const std::size_t b : blockers) {
        const bool free = kernel.movable_alone(b) || kernel.release(b);
        const bool moved = free && (steps_aside(kernel, b, ring_set.far) || steps_aside(kernel, b, ring_set.wide) ||
                                    rehome(kernel, {b}, pitch) || rehome_flipped(kernel, {b}, pitch) ||
                                    try_rehome_with_relaxed_holds(kernel, b, {b}, pitch));
        if (!moved || kernel.breach(b)) {
            kernel.restore(before);
            return false;
        }
    }
    if (kernel.breach(root)) {
        kernel.restore(before);
        return false;
    }
    return true;
}

struct EvictCandidate {
    Pose pose;
    std::vector<std::size_t> blockers;
    Nm dist2 = 0;
};

std::vector<EvictCandidate> collect_evict_candidates(Kernel& kernel, std::size_t root, const Pose& from,
                                                     const std::vector<Face>& faces, const std::vector<Point>& points,
                                                     std::size_t max_blockers) {
    const Problem& problem = kernel.problem();
    std::vector<EvictCandidate> cands;
    for (const Face face : faces) {
        for (const Point at : points) {
            const Nm dist2 = squared(at.x - from.at.x) + squared(at.y - from.at.y);
            for (int q = 0; q < turn_count; ++q) {
                const Pose pose{at, static_cast<Turn>(q), face};
                const Probe probe = kernel.probe({{root, pose}});
                if (!probe.placeable || !small_movable_blockers(problem, probe.blockers, max_blockers)) continue;
                cands.push_back({pose, probe.blockers, dist2});
                if (probe.blockers.empty()) break;
            }
        }
    }
    std::sort(cands.begin(), cands.end(), [](const EvictCandidate& a, const EvictCandidate& b) {
        return std::make_tuple(a.blockers.size(), a.dist2) < std::make_tuple(b.blockers.size(), b.dist2);
    });
    return cands;
}

bool seat_parked_part(Kernel& kernel, std::size_t p, Point anchor, const std::vector<Point>& ring) {
    const Problem& problem = kernel.problem();
    const Part& item = problem.parts[p];
    const Pose from = kernel.placement()[p];
    if (kernel.seat(p, from)) return true;
    std::vector<Face> faces{from.face};
    const Face opp = opposite(from.face);
    if (problem.footprints[item.footprint].flippable && (opp == Face::top || !item.top_only)) faces.push_back(opp);
    for (const Face face : faces)
        for (const Point by : ring)
            for (int q = 0; q < turn_count; ++q)
                if (kernel.seat(p, {shifted(anchor, by), static_cast<Turn>(q), face})) return true;
    return false;
}

bool seat_remaining_owned(Kernel& kernel, std::size_t root, const std::vector<char>& owned,
                          Nm pitch, Nm reach, const RingSet& ring_set) {
    const ConstructReport rep = construct_owned(kernel, pitch, reach, false, &owned);
    if (rep.unseated.empty()) return true;
    const Problem& problem = kernel.problem();
    const Point root_at = kernel.placement()[root].at;
    const Point anchor{root_at.x - root_at.x % pitch, root_at.y - root_at.y % pitch};
    for (std::size_t p = 0; p < owned.size(); ++p) {
        if (!owned[p] || !kernel.parked(p)) continue;
        const Part& item = problem.parts[p];
        const bool local_only =
            item.part_class == PartClass::crystal || item.part_class == PartClass::inductor || item.field_source;
        if (!(seat_parked_part(kernel, p, anchor, ring_set.far) ||
              (!local_only && seat_parked_part(kernel, p, anchor, ring_set.wide))))
            return false;
    }
    return true;
}

bool try_evict_reconstruct_root(Kernel& kernel, std::size_t mover, std::size_t root,
                                const std::vector<char>& owned, const std::vector<char>& scope,
                                Nm pitch, const RingSet& ring_set) {
    const Problem& problem = kernel.problem();
    if (problem.parts[root].fixed || problem.parts[root].edge || problem.parts[root].corner) return false;
    const Pose from = kernel.placement()[root];
    const Nm reach = static_cast<Nm>(constants::construct_reach.value);
    const std::size_t max_tries = static_cast<std::size_t>(constants::construct_trials.value);
    const std::size_t ev = static_cast<std::size_t>(constants::construct_evictions.value);
    const std::size_t max_blockers = ev + ev + ev;
    const std::size_t before = kernel.violations().size();
    const bool any_owned = std::any_of(owned.begin(), owned.end(), [](char f) { return f != 0; });
    std::vector<Face> faces;
    const Face opp = opposite(from.face);
    if (problem.footprints[problem.parts[root].footprint].flippable &&
        (opp == Face::top || !problem.parts[root].top_only))
        faces.push_back(opp);
    faces.push_back(from.face);
    const std::vector<Point> points = eviction_candidate_points(kernel.board(), from.at, ring_set.near);
    const Snapshot saved = kernel.snapshot();
    const auto relaxed = relax_scope_derived_holds(kernel, scope);
    kernel.free_field(root);
    if (any_owned) park_owned(kernel, owned);
    const Snapshot parked_state = kernel.snapshot();
    const auto cands = collect_evict_candidates(kernel, root, from, faces, points, max_blockers);
    const std::size_t limit = std::min(cands.size(), max_tries);
    for (std::size_t idx = 0; idx < limit; ++idx) {
        if (!evict_blockers_and_seat(kernel, root, cands[idx].pose, cands[idx].blockers, ring_set, pitch)) {
            kernel.restore(parked_state);
            continue;
        }
        const bool kids_ok = !any_owned || seat_remaining_owned(kernel, root, owned, pitch, reach, ring_set);
        if (kids_ok && !kernel.breach(mover) && kernel.violations().size() < before) {
            retighten_derived_holds(kernel, relaxed);
            return true;
        }
        kernel.restore(parked_state);
    }
    kernel.restore(saved);
    return false;
}

bool try_reconstruct_breach(Kernel& kernel, std::size_t mover, Nm pitch, const RingSet& ring_set) {
    const Problem& problem = kernel.problem();
    const std::size_t root = owner_root(problem, mover);
    if (mover != root) {
        std::vector<char> empty(problem.parts.size(), 0);
        std::vector<char> self_scope(problem.parts.size(), 0);
        self_scope[mover] = 1;
        if (try_evict_reconstruct_root(kernel, mover, mover, empty, self_scope, pitch, ring_set)) return true;
    }
    if (problem.parts[root].fixed || problem.parts[root].edge || problem.parts[root].corner) return false;
    std::vector<char> owned = owned_under(problem, root);
    std::vector<char> scope = owned;
    scope[root] = 1;
    const std::size_t before = kernel.violations().size();
    const Nm reach = static_cast<Nm>(constants::construct_reach.value);
    const Snapshot saved = kernel.snapshot();
    {
        const auto relaxed = relax_scope_derived_holds(kernel, scope);
        const ConstructReport rebuilt = construct_afresh(kernel, pitch, reach, root);
        if (rebuilt.unseated.empty() && !kernel.breach(mover) && kernel.violations().size() < before) {
            retighten_derived_holds(kernel, relaxed);
            return true;
        }
        kernel.restore(saved);
    }
    const auto relaxed = relax_scope_derived_holds(kernel, scope);
    kernel.free_field(root);
    park_owned(kernel, owned);
    const bool moved = rehome_flipped(kernel, {root}, pitch) || rehome(kernel, {root}, pitch);
    if (moved) {
        const ConstructReport rebuilt = construct_owned(kernel, pitch, reach, false, &owned);
        if (rebuilt.unseated.empty() && !kernel.breach(mover) && kernel.violations().size() < before) {
            retighten_derived_holds(kernel, relaxed);
            return true;
        }
    }
    kernel.restore(saved);
    return try_evict_reconstruct_root(kernel, mover, root, owned, scope, pitch, ring_set);
}

bool try_rehome_with_relaxed_holds(Kernel& kernel, std::size_t mover, const std::vector<std::size_t>& u, Nm pitch) {
    const Problem& problem = kernel.problem();
    std::vector<char> scope(problem.parts.size(), 0);
    scope[mover] = 1;
    const Snapshot saved = kernel.snapshot();
    const auto relaxed = relax_scope_derived_holds(kernel, scope);
    if (relaxed.empty()) return false;
    const bool ok = (u.size() > 1 && rehome(kernel, {mover}, pitch)) || rehome(kernel, u, pitch) ||
                    (u.size() > 1 && rehome_flipped(kernel, {mover}, pitch)) || rehome_flipped(kernel, u, pitch);
    if (!ok) {
        kernel.restore(saved);
        return false;
    }
    retighten_derived_holds(kernel, relaxed);
    return true;
}

}

bool Squeezer::try_rehome_breach(std::size_t mover, Nm step, const RingSet& ring_set) {
    const auto& u = bundles_.units[bundles_.unit_of[mover]];
    const auto attempt_all = [&]() {
        if (rehome(kernel_, u) || (u.size() > 1 && rehome(kernel_, {mover}))) return true;
        if (step != 0) return false;
        if (rehome(kernel_, u, options_.pitch) || (u.size() > 1 && rehome(kernel_, {mover}, options_.pitch)))
            return true;
        return rehome_flipped(kernel_, u, 0) || (u.size() > 1 && rehome_flipped(kernel_, {mover}, 0)) ||
               rehome_flipped(kernel_, u, options_.pitch) ||
               (u.size() > 1 && rehome_flipped(kernel_, {mover}, options_.pitch));
    };
    if (attempt_all()) return true;
    if (has_owned_pour(problem_, u)) {
        const Snapshot saved = kernel_.snapshot();
        for (const std::size_t part : u) kernel_.free_field(part);
        if (attempt_all()) return true;
        kernel_.restore(saved);
    }
    if (step == 0 && (try_rehome_with_relaxed_holds(kernel_, mover, u, options_.pitch) ||
                      try_reconstruct_breach(kernel_, mover, options_.pitch, ring_set)))
        return true;
    return false;
}

bool Squeezer::try_free_breach(std::size_t part, const Violation& breach, const RingSet& ring_set, Attempt& attempt) {
    const std::vector<std::size_t> movers = breach_movers(kernel_, part, breach);
    for (const std::size_t mover : movers) {
        if (mover >= problem_.parts.size() || problem_.parts[mover].fixed) continue;
        const std::size_t mover_unit = bundles_.unit_of[mover];
        const bool allow_turn = attempt.step == 0 || problem_.parts[mover].part_class != PartClass::inductor;
        if (move_unit(mover_unit, ring_set.wide) || slide_edge_unit(mover_unit) ||
            move_part(mover, ring_set.far, allow_turn) || move_part(mover, ring_set.wide, allow_turn) ||
            (attempt.step == 0 && move_part_near_owner(mover, ring_set.far)) ||
            sink_part(kernel_, mover, ring_set.wide))
            return true;
    }
    for (const std::size_t mover : movers) {
        if (mover >= problem_.parts.size() || problem_.parts[mover].fixed) continue;
        std::vector<char> busy(bundles_.units.size(), 0);
        std::size_t budget = static_cast<std::size_t>(constants::eject_budget.value);
        if (attempt.step == 0 &&
            eject(bundles_.unit_of[mover], static_cast<std::size_t>(constants::eject_depth.value), busy,
                  ring_set.far, budget)) {
            ++attempt.ejected;
            return true;
        }
        std::fill(busy.begin(), busy.end(), 0);
        budget = static_cast<std::size_t>(constants::eject_budget.value);
        if (eject(bundles_.unit_of[mover], static_cast<std::size_t>(constants::eject_depth.value), busy,
                  ring_set.wide, budget)) {
            ++attempt.ejected;
            return true;
        }
        std::vector<char> busy_parts(problem_.parts.size(), 0);
        budget = static_cast<std::size_t>(constants::eject_budget.value);
        if (attempt.step == 0 &&
            eject_part(mover, static_cast<std::size_t>(constants::eject_depth.value), busy_parts, ring_set.far,
                       budget, breach.kind == Breach::exit)) {
            ++attempt.ejected;
            return true;
        }
        std::fill(busy_parts.begin(), busy_parts.end(), 0);
        budget = static_cast<std::size_t>(constants::eject_budget.value);
        if (eject_part(mover, static_cast<std::size_t>(constants::eject_depth.value), busy_parts, ring_set.wide,
                       budget, breach.kind == Breach::exit) ||
            (attempt.step == 0 && eject_part_near_owner(mover, ring_set.far))) {
            ++attempt.ejected;
            return true;
        }
    }
    if (attempt.step != 0 && attempt.step > options_.first_step / 2) return false;
    for (const std::size_t mover : movers) {
        if (mover >= problem_.parts.size() || problem_.parts[mover].fixed) continue;
        if (try_rehome_breach(mover, attempt.step, ring_set)) {
            ++attempt.rehomed;
            return true;
        }
    }
    return false;
}

bool Squeezer::try_reseat_stub_breach(std::size_t part, const Violation& breach, Attempt& attempt) {
    if (tap_of_[part] && reseat_tap(part)) {
        ++attempt.relocated;
        return true;
    }
    if (breach.other < problem_.parts.size() && tap_of_[breach.other] && reseat_tap(breach.other)) {
        ++attempt.relocated;
        return true;
    }
    return false;
}

bool Squeezer::enqueue_part(std::size_t part, SettleQueue& queue) const {
    if (queue.queued[part] || queue.stuck[part] || problem_.parts[part].fixed) return false;
    queue.queued[part] = 1;
    (settled_[bundles_.unit_of[part]] ? queue.held : queue.fresh).push_back(part);
    return true;
}

void Squeezer::settle_part(std::size_t part, const RingSet& ring_set, SettleQueue& queue, Attempt& attempt) {
    const auto breach = kernel_.breach(part);
    if (!breach) return;
    if (breach->kind == Breach::stub && try_reseat_stub_breach(part, *breach, attempt)) return;
    const std::size_t unit = bundles_.unit_of[part];
    const bool alone = bundles_.units[unit].size() == 1;
    if (move_part(part, alone ? ring_set.far : ring_set.near, alone || breach->kind == Breach::exit)) {
        ++attempt.relocated;
        return;
    }
    if (sink_part(kernel_, part, ring_set.far)) {
        ++attempt.sunk;
        return;
    }
    if ((!alone || unit_edge_side(unit)) && move_unit(unit, ring_set.far)) {
        ++attempt.relocated;
        return;
    }
    if (attempt.step == 0 && try_free_breach(part, *breach, ring_set, attempt)) {
        ++attempt.freed;
        return;
    }
    auto blockers = (settled_[unit] && !unit_edge_side(unit)) ? std::nullopt : push_unit(unit, ring_set.far);
    if (!blockers && !settled_parts_[part])
        blockers = push_part(part, ring_set.far, breach->kind == Breach::exit);
    if (!blockers && attempt.step != 0 && try_free_breach(part, *breach, ring_set, attempt)) {
        ++attempt.freed;
        return;
    }
    if (!blockers) {
        queue.stuck[part] = 1;
        if (attempt.blocker.empty())
            attempt.blocker = named(*breach) +
                (options_.diagnose_blockers && attempt.step == options_.last_step
                     ? pinned(part, ring_set.wide)
                     : std::string());
        return;
    }
    ++attempt.pushed;
    for (const std::size_t blocker : *blockers) enqueue_part(blocker, queue);
}

bool Squeezer::settle(Attempt& attempt) {
    const std::size_t slot = attempt.scaled ? std::size_t{0} : static_cast<std::size_t>(attempt.side) + 1;
    const RingSet& ring_set = rings_[slot];
    settled_parts_.assign(problem_.parts.size(), 0);
    SettleQueue queue{{}, {}, std::vector<char>(problem_.parts.size(), 0), std::vector<char>(problem_.parts.size(), 0)};
    const std::size_t round_limit = attempt.step == 0 ? options_.rounds * options_.rounds : options_.rounds;
    for (std::size_t round = 0; round < round_limit; ++round) {
        const auto found = kernel_.violations();
        if (found.empty()) return true;
        bool any = false;
        for (const auto& violation : found) {
            any = enqueue_part(violation.part, queue) || any;
            any = enqueue_part(violation.other, queue) || any;
        }
        if (!any) {
            if (attempt.blocker.empty()) attempt.blocker = named(found.front());
            return false;
        }
        const std::size_t viol_before = found.size();
        const std::size_t moves_before = attempt.relocated + attempt.sunk + attempt.pushed + attempt.freed;
        while (!queue.fresh.empty() || !queue.held.empty()) {
            auto& source = queue.fresh.empty() ? queue.held : queue.fresh;
            const std::size_t part = source.front();
            source.pop_front();
            queue.queued[part] = 0;
            settle_part(part, ring_set, queue, attempt);
        }
        const std::size_t moves_after = attempt.relocated + attempt.sunk + attempt.pushed + attempt.freed;
        if (moves_after > moves_before) {
            std::fill(queue.stuck.begin(), queue.stuck.end(), 0);
            if (kernel_.violations().size() < viol_before) attempt.blocker.clear();
        } else {
            break;
        }
    }
    const auto left = kernel_.violations();
    if (!left.empty() && attempt.blocker.empty()) attempt.blocker = named(left.front());
    return left.empty();
}

}
