#include "layout_squeeze_internal.hpp"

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
    while (stride > 0 && left > 0) {
        if (stride > left) {
            stride /= 2;
            continue;
        }
        const Nm by = step * stride;
        if (kernel_.move_many(carried(faller.unit, along_x ? Point{by, 0} : Point{0, by}))) {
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

bool Squeezer::try_rehome_breach(std::size_t mover, Nm step) {
    const auto& u = bundles_.units[bundles_.unit_of[mover]];
    if (rehome(kernel_, u) || (u.size() > 1 && rehome(kernel_, {mover}))) return true;
    return step == 0 && (rehome(kernel_, u, options_.pitch) || (u.size() > 1 && rehome(kernel_, {mover}, options_.pitch)));
}

bool Squeezer::try_free_breach(std::size_t part, const Violation& breach, const RingSet& ring_set, Attempt& attempt) {
    const std::size_t partner = breach.part == part ? breach.other : breach.part;
    for (const std::size_t mover : {part, partner}) {
        if (mover >= problem_.parts.size() || problem_.parts[mover].fixed) continue;
        const std::size_t mover_unit = bundles_.unit_of[mover];
        if (move_unit(mover_unit, ring_set.wide) || slide_edge_unit(mover_unit) ||
            move_part(mover, ring_set.far, true) || move_part(mover, ring_set.wide, true) ||
            sink_part(kernel_, mover, ring_set.wide))
            return true;
    }
    for (const std::size_t mover : {part, partner}) {
        if (mover >= problem_.parts.size() || problem_.parts[mover].fixed) continue;
        std::vector<char> busy(bundles_.units.size(), 0);
        std::size_t budget = static_cast<std::size_t>(constants::eject_budget.value);
        if (eject(bundles_.unit_of[mover], static_cast<std::size_t>(constants::eject_depth.value), busy,
                  ring_set.wide, budget)) {
            ++attempt.ejected;
            return true;
        }
        std::vector<char> busy_parts(problem_.parts.size(), 0);
        budget = static_cast<std::size_t>(constants::eject_budget.value);
        if (eject_part(mover, static_cast<std::size_t>(constants::eject_depth.value), busy_parts, ring_set.wide,
                       budget, breach.kind == Breach::exit)) {
            ++attempt.ejected;
            return true;
        }
    }
    if (attempt.step != 0 && attempt.step > options_.first_step / 2) return false;
    for (const std::size_t mover : {part, partner}) {
        if (mover >= problem_.parts.size() || problem_.parts[mover].fixed) continue;
        if (try_rehome_breach(mover, attempt.step)) {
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
    auto blockers = (settled_[unit] && !unit_edge_side(unit)) ? std::nullopt : push_unit(unit, ring_set.far);
    if (!blockers && !settled_parts_[part])
        blockers = push_part(part, ring_set.far, breach->kind == Breach::exit);
    if (!blockers && try_free_breach(part, *breach, ring_set, attempt)) {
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
    for (std::size_t round = 0; round < options_.rounds; ++round) {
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
        const std::size_t moves_before = attempt.relocated + attempt.sunk + attempt.pushed + attempt.freed;
        while (!queue.fresh.empty() || !queue.held.empty()) {
            auto& source = queue.fresh.empty() ? queue.held : queue.fresh;
            const std::size_t part = source.front();
            source.pop_front();
            queue.queued[part] = 0;
            settle_part(part, ring_set, queue, attempt);
        }
        if (attempt.relocated + attempt.sunk + attempt.pushed + attempt.freed > moves_before)
            std::fill(queue.stuck.begin(), queue.stuck.end(), 0);
    }
    const auto left = kernel_.violations();
    if (!left.empty() && attempt.blocker.empty()) attempt.blocker = named(left.front());
    return left.empty();
}

}
