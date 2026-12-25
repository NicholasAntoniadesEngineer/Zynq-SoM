#include "layout_sink_internal.hpp"

namespace schgen::layout {
namespace {

std::tuple<int, int, int> part_priority_rank(const Problem& problem, std::size_t part, const PadGap* rule) {
    const int first = rule && rule->first ? 1 : 0;
    const int source = problem.parts[part].field_source ? 1 : 0;
    const int tier = rule ? static_cast<int>(rule->hot_tier) : 0;
    return {first, source, tier};
}

bool can_evict_settled(const Problem& problem, std::size_t guest, const PadGap* guest_rule, std::size_t blocker) {
    if (blocker == guest) return false;
    const Part& item = problem.parts[blocker];
    if (item.fixed || item.connector || item.field_source || item.fanout_pins > static_cast<int>(constants::small_pins.value))
        return false;
    if (sink_detail::is_path_part(problem, blocker)) return false;
    if (guest_rule && blocker == guest_rule->anchor) return false;
    const PadGap* blocker_rule = sink_detail::primary_soft_rule(problem, blocker);
    if (!blocker_rule) return guest_rule != nullptr;
    if (blocker_rule->first || item.field_source) return false;
    const auto g_rank = part_priority_rank(problem, guest, guest_rule);
    const auto b_rank = part_priority_rank(problem, blocker, blocker_rule);
    if (g_rank > b_rank) return !guest_rule || guest_rule->limit <= blocker_rule->limit;
    if (g_rank == b_rank && guest_rule && guest_rule->limit < blocker_rule->limit) return true;
    return false;
}

bool repack_under_owner(Kernel& kernel, std::size_t blocker, const PadGap& blocker_rule, Nm pitch) {
    const Problem& problem = kernel.problem();
    const Pose& anchor = kernel.placement()[blocker_rule.anchor];
    const auto target = sink_detail::pin_target_centre(
        sink_detail::named_boxes(problem, blocker_rule.anchor, anchor, blocker_rule.anchor_names));
    if (!target) return false;
    const Pose from = kernel.placement()[blocker];
    const bool flips = may_sink(problem, kernel.placement(), blocker) || from.face == Face::bottom;
    const Nm repack_reach = std::max(blocker_rule.limit, static_cast<Nm>(constants::aside_reach.value));
    const Nm margin = sink_detail::under_face_margin(problem);
    const Box region = sink_detail::under_region_box(problem, kernel.board(), blocker_rule.anchor, anchor);
    const Face under_face = opposite(anchor.face);
    for (const Point by : seat_ring(pitch, repack_reach, {0, 0})) {
        for (const Face face : {under_face, anchor.face}) {
            if (face != from.face && !flips) continue;
            for (int turn = 0; turn < turn_count; ++turn) {
                const Pose pose{shifted(*target, by), static_cast<Turn>(turn), face};
                if (face != anchor.face &&
                    !sink_detail::box_in_under_region(gate_at(problem, blocker, pose), region, margin))
                    continue;
                if (!kernel.crowds_escape(blocker, pose) && kernel.move(blocker, pose)) return true;
            }
        }
    }
    return false;
}

std::vector<sink_detail::Seat> collect_faced_seats(const Kernel& kernel, const PadGap& rule, Nm pitch, Nm radius,
                                                   const std::vector<Box>& pins, Point target) {
    const Problem& problem = kernel.problem();
    const std::size_t part = rule.member;
    const Pose& anchor = kernel.placement()[rule.anchor];
    const Pose from = kernel.placement()[part];
    const bool flips = may_sink(problem, kernel.placement(), part) || from.face == Face::bottom;
    const Box outline = kernel.board().outline();
    const Box pad_limit = grown(outline, -problem.rules.edge_clearance);
    const Box gate_limit = grown(outline, -problem.rules.edge_setback);
    const Part& part_item = problem.parts[part];
    const Box owner_region = sink_detail::under_region_box(problem, kernel.board(), rule.anchor, anchor);
    const std::vector<Box> anchor_courts =
        rule.anchor != part && !kernel.parked(rule.anchor)
            ? sink_detail::placed_court_boxes(problem, rule.anchor, anchor)
            : std::vector<Box>{};
    const Nm under_margin = sink_detail::under_face_margin(problem);
    const auto locals = sink_detail::build_part_locals(problem, part_item, rule, {}, std::nullopt, true);
    std::vector<sink_detail::Seat> seats;
    for (const Point by : seat_ring(pitch, radius, {0, 0})) {
        const Point at = shifted(target, by);
        for (const Face face : {Face::top, Face::bottom}) {
            if (face != from.face && !flips) continue;
            if (rule.same_face && !rule.or_under && face != anchor.face) continue;
            const std::size_t fi = face == Face::top ? 0 : 1;
            for (int turn = 0; turn < turn_count; ++turn) {
                const sink_detail::PartLocal& loc = locals[fi][static_cast<std::size_t>(turn)];
                const Box gate = shifted(loc.gate, at);
                if (!sink_detail::seat_inside_board_limits(problem, part_item, loc, at, outline, pad_limit, gate_limit))
                    continue;
                if (face == anchor.face && sink_detail::overlaps_court_boxes(anchor_courts, loc.court_boxes, at))
                    continue;
                if (rule.same_face && face != anchor.face &&
                    !sink_detail::box_in_under_region(gate, owner_region, under_margin))
                    continue;
                const Pose pose{at, static_cast<Turn>(turn), face};
                seats.push_back({pose, sink_detail::fast_squared_gap(pins, loc.rule_boxes, at)});
            }
        }
    }
    std::stable_sort(seats.begin(), seats.end(),
                     [](const sink_detail::Seat& a, const sink_detail::Seat& b) { return a.gap < b.gap; });
    return seats;
}

std::vector<sink_detail::Seat> collect_anchor_face_seats(const Kernel& kernel, const PadGap& rule, Nm pitch, Nm radius,
                                                         Point target) {
    const Problem& problem = kernel.problem();
    const Pose& anchor = kernel.placement()[rule.anchor];
    std::vector<sink_detail::Seat> seats;
    for (const Point by : seat_ring(pitch, radius, {0, 0}))
        for (int turn = 0; turn < turn_count; ++turn) {
            const Pose pose{shifted(target, by), static_cast<Turn>(turn), anchor.face};
            if (!pair_faced_under(problem, kernel.board(), rule.anchor, anchor, rule.member, pose, rule.or_under))
                continue;
            seats.push_back({pose, squared_pad_gap(problem, rule, anchor, pose)});
        }
    std::stable_sort(seats.begin(), seats.end(),
                     [](const sink_detail::Seat& a, const sink_detail::Seat& b) { return a.gap < b.gap; });
    return seats;
}

}

namespace sink_detail {

const PadGap* primary_soft_rule(const Problem& problem, std::size_t part) {
    const std::optional<std::size_t> owned =
        part < problem.ownership.size() ? problem.ownership[part].owner : std::nullopt;
    const PadGap* best = nullptr;
    for (const PadGap& rule : problem.constraints.soft_gaps) {
        if (rule.sense != Sense::at_most || rule.path || rule.member != part) continue;
        if (owned && rule.anchor == *owned && (!best || rule.limit < best->limit)) best = &rule;
    }
    if (best) return best;
    for (const PadGap& rule : problem.constraints.soft_gaps) {
        if (rule.sense != Sense::at_most || rule.path || rule.member != part) continue;
        if (!best || rule.limit < best->limit) best = &rule;
    }
    return best;
}

std::optional<Probe> evictable_probe(Kernel& kernel, std::size_t guest, const Pose& seat,
                                     const std::vector<char>& settled, bool allow_swap_lower_priority,
                                     const PadGap* guest_rule) {
    const Problem& problem = kernel.problem();
    Probe probe = kernel.probe({{guest, seat}});
    if (!probe.placeable || probe.blockers.empty()) return std::nullopt;
    const int small_limit = static_cast<int>(constants::small_pins.value);
    for (const std::size_t blocker : probe.blockers) {
        const Part& item = problem.parts[blocker];
        if (item.fixed || item.connector || item.field_source || item.fanout_pins > small_limit ||
            !kernel.movable_alone(blocker))
            return std::nullopt;
        if (is_path_part(problem, blocker)) return std::nullopt;
        if (guest_rule && blocker == guest_rule->anchor) return std::nullopt;
        if (settled[blocker] && (!allow_swap_lower_priority || !can_evict_settled(problem, guest, guest_rule, blocker)))
            return std::nullopt;
    }
    return probe;
}

bool apply_evict(Kernel& kernel, std::size_t guest, const Pose& seat, const Probe& probe,
                 const std::vector<char>& settled, const std::vector<Point>& aside, std::size_t& moved_aside,
                 Nm pitch, Nm radius, const PadGap* guest_rule) {
    const Problem& problem = kernel.problem();
    const Box guest_box = gate_at(problem, guest, seat);
    const bool large_guest =
        std::max(guest_box.width(), guest_box.height()) / 2 > static_cast<Nm>(constants::aside_reach.value);
    std::vector<Point> wide_aside;
    const Snapshot before = kernel.snapshot();
    bool sound = kernel.force({{guest, seat}});
    for (std::size_t index = 0; sound && index < probe.blockers.size(); ++index) {
        const std::size_t blocker = probe.blockers[index];
        sound = kernel.movable_alone(blocker) || kernel.release(blocker);
        if (!sound) break;
        const PadGap* blocker_rule = primary_soft_rule(problem, blocker);
        if (settled[blocker] && blocker_rule) {
            std::size_t sub_moved = 0;
            const Nm reseat_radius = std::max(blocker_rule->limit, radius);
            sound = seat_faced(kernel, *blocker_rule, pitch, reseat_radius, false, sub_moved) &&
                    squared_pad_gap(problem, *blocker_rule, kernel.placement()[blocker_rule->anchor],
                                    kernel.placement()[blocker]) <= squared(blocker_rule->limit);
        } else {
            sound = steps_aside(kernel, blocker, aside);
            if (!sound && guest_rule && guest_rule->or_under && blocker_rule &&
                blocker_rule->anchor == guest_rule->anchor && blocker_rule->or_under && pitch > 0)
                sound = repack_under_owner(kernel, blocker, *blocker_rule, pitch);
            if (!sound && large_guest) {
                if (wide_aside.empty())
                    wide_aside = seat_ring(static_cast<Nm>(constants::far_pitch.value),
                                           static_cast<Nm>(constants::wide_reach.value), {0, 0});
                sound = steps_aside(kernel, blocker, wide_aside);
            }
        }
    }
    sound = sound && !kernel.breach(guest);
    for (std::size_t index = 0; sound && index < probe.blockers.size(); ++index)
        sound = !kernel.breach(probe.blockers[index]);
    if (!sound) {
        kernel.restore(before);
        return false;
    }
    moved_aside += probe.blockers.size();
    return true;
}

bool evicts(Kernel& kernel, std::size_t guest, const Pose& seat, const std::vector<char>& settled,
            const std::vector<Point>& aside, std::size_t& moved_aside) {
    const auto probe = evictable_probe(kernel, guest, seat, settled, false, nullptr);
    if (!probe) return false;
    return apply_evict(kernel, guest, seat, *probe, settled, aside, moved_aside,
                       static_cast<Nm>(constants::search_pitch.value),
                       static_cast<Nm>(constants::ring_limit.value), nullptr);
}

}

bool seat_faced(Kernel& kernel, const PadGap& rule, Nm pitch, Nm radius, bool evict, std::size_t& moved_aside) {
    const Problem& problem = kernel.problem();
    const std::size_t part = rule.member;
    if (!kernel.release(part)) return false;
    const Pose& anchor = kernel.placement()[rule.anchor];
    const std::vector<Box> pins = sink_detail::named_boxes(problem, rule.anchor, anchor, rule.anchor_names);
    const auto target = sink_detail::pin_target_centre(pins);
    if (!target) return false;
    const std::vector<sink_detail::Seat> seats = collect_faced_seats(kernel, rule, pitch, radius, pins, *target);
    const std::vector<char> settled(problem.parts.size(), 0);
    const std::vector<Point> aside = seat_ring(pitch, static_cast<Nm>(constants::aside_reach.value), {0, 0});
    std::size_t tries = 0;
    std::size_t probe_scans = 0;
    const std::size_t probe_cap = static_cast<std::size_t>(constants::evict_probe_scans.value);
    for (const sink_detail::Seat& seat : seats) {
        if (kernel.crowds_escape(part, seat.pose)) continue;
        if (kernel.move(part, seat.pose)) return true;
        if (evict && tries < static_cast<std::size_t>(constants::evict_tries.value) && probe_scans < probe_cap) {
            ++probe_scans;
            const auto probe = sink_detail::evictable_probe(kernel, part, seat.pose, settled, false, &rule);
            if (!probe) continue;
            ++tries;
            if (sink_detail::apply_evict(kernel, part, seat.pose, *probe, settled, aside, moved_aside, pitch, radius,
                                         &rule))
                return true;
        }
    }
    return false;
}

bool seat_faced_chain(Kernel& kernel, const PadGap& rule, Nm pitch, Nm radius, std::size_t& moved_aside) {
    const Problem& problem = kernel.problem();
    const std::size_t part = rule.member;
    if (!kernel.release(part)) return false;
    const Pose anchor = kernel.placement()[rule.anchor];
    const auto target = sink_detail::pin_target_centre(
        sink_detail::named_boxes(problem, rule.anchor, anchor, rule.anchor_names));
    if (!target) return false;
    const std::vector<sink_detail::Seat> seats = collect_anchor_face_seats(kernel, rule, pitch, radius, *target);
    const std::vector<Point> aside = seat_ring(pitch, static_cast<Nm>(constants::aside_reach.value), {0, 0});
    std::size_t tries = 0;
    for (const sink_detail::Seat& seat : seats) {
        if (kernel.crowds_escape(part, seat.pose)) continue;
        const Probe probe = kernel.probe({{part, seat.pose}});
        if (!probe.placeable || probe.blockers.empty()) continue;
        if (std::any_of(probe.blockers.begin(), probe.blockers.end(), [&](std::size_t blocker) {
                return blocker == rule.anchor || problem.parts[blocker].fixed || problem.parts[blocker].connector;
            }))
            continue;
        if (tries++ >= static_cast<std::size_t>(constants::evict_tries.value)) break;
        const Snapshot before = kernel.snapshot();
        std::size_t stepped = 0;
        bool sound = kernel.force({{part, seat.pose}});
        for (std::size_t index = 0; sound && index < probe.blockers.size(); ++index) {
            const std::size_t blocker = probe.blockers[index];
            const auto own = std::find_if(problem.constraints.soft_gaps.begin(), problem.constraints.soft_gaps.end(),
                                          [&](const PadGap& tie) { return tie.member == blocker && tie.same_face; });
            sound = own != problem.constraints.soft_gaps.end() ? seat_faced(kernel, *own, pitch, radius, true, stepped)
                                                               : steps_aside(kernel, blocker, aside);
            sound = sound && !kernel.breach(blocker);
        }
        if (sound && !kernel.breach(part)) {
            moved_aside += probe.blockers.size() + stepped;
            return true;
        }
        kernel.restore(before);
    }
    return false;
}

bool seat_faced_together(Kernel& kernel, const PadGap& rule, Nm pitch, Nm radius) {
    const Problem& problem = kernel.problem();
    const std::size_t part = rule.member;
    const std::vector<std::size_t> set = sink_detail::collect_pad_tie_set(problem, part, std::nullopt, std::nullopt);
    if (set.size() == 1) return false;
    const Pose& anchor = kernel.placement()[rule.anchor];
    const auto target = sink_detail::pin_target_centre(
        sink_detail::named_boxes(problem, rule.anchor, anchor, rule.anchor_names));
    if (!target) return false;
    const Pose from = kernel.placement()[part];
    const std::vector<sink_detail::Seat> seats = collect_anchor_face_seats(kernel, rule, pitch, radius, *target);
    for (const sink_detail::Seat& seat : seats) {
        const Point by{seat.pose.at.x - from.at.x, seat.pose.at.y - from.at.y};
        std::vector<Move> moves{{part, seat.pose}};
        bool possible = true;
        for (std::size_t index = 1; index < set.size(); ++index) {
            const Part& item = problem.parts[set[index]];
            Pose pose = kernel.placement()[set[index]];
            pose.at = shifted(pose.at, by);
            if (pose.face != seat.pose.face) {
                if (!problem.footprints[item.footprint].flippable || (item.top_only && seat.pose.face == Face::bottom)) {
                    possible = false;
                    break;
                }
                pose.face = seat.pose.face;
            }
            moves.push_back({set[index], pose});
        }
        if (!possible) continue;
        const Snapshot before = kernel.snapshot();
        if (kernel.force(moves) &&
            std::none_of(set.begin(), set.end(), [&](std::size_t member) { return kernel.breach(member).has_value(); }))
            return true;
        kernel.restore(before);
    }
    return false;
}

bool takes_seat(Kernel& kernel, std::size_t guest, const Pose& seat, const std::vector<Point>& aside) {
    std::size_t moved = 0;
    return sink_detail::evicts(kernel, guest, seat, std::vector<char>(kernel.problem().parts.size(), 0), aside, moved);
}

}
