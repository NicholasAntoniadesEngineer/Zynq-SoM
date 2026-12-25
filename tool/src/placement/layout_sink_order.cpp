#include "layout_sink_internal.hpp"

namespace schgen::layout {
namespace {

std::vector<sink_detail::Seat> ranked_connector_seats(const Kernel& kernel, const NetOrder& rule, const Pose& anchor,
                                                      Point target, const std::vector<Point>& ring, Face face,
                                                      std::optional<Nm> bound, std::optional<Nm> now) {
    const Problem& problem = kernel.problem();
    const ConnectorShieldRef shield_ref = connector_shield_ref(problem, rule.anchor, anchor, rule.lead);
    std::vector<sink_detail::Seat> seats;
    for (const Point by : ring)
        for (int turn = 0; turn < turn_count; ++turn) {
            const Pose pose{shifted(target, by), static_cast<Turn>(turn), face};
            const Nm gap = squared_net_gap(problem, rule.anchor, anchor, rule.anchor_names, rule.lead, pose, rule.net);
            if (bound && now && !(gap <= *bound || gap < *now)) continue;
            sink_detail::Seat seat{pose, gap};
            seat.blocked_shield = connector_shield_hits(problem, shield_ref, rule.lead, pose);
            seats.push_back(seat);
        }
    std::stable_sort(seats.begin(), seats.end(), [](const sink_detail::Seat& a, const sink_detail::Seat& b) {
        if (a.blocked_shield != b.blocked_shield) return a.blocked_shield < b.blocked_shield;
        return a.gap < b.gap;
    });
    return seats;
}

bool try_carry_rival_back(Kernel& kernel, const NetOrder& rule, const Pose& anchor, std::size_t rival,
                          const Pose& from, Nm beyond, const std::vector<Point>& ring,
                          const std::vector<Point>& far_ring) {
    const Problem& problem = kernel.problem();
    const std::vector<std::size_t> set = sink_detail::collect_pad_tie_set(problem, rival, rule.lead, rule.anchor);
    if (set.size() == 1) return false;
    for (const std::vector<Point>* offsets : {&ring, &far_ring})
        for (const Point by : *offsets) {
            Pose pose = from;
            pose.at = shifted(from.at, by);
            if (squared_net_gap(problem, rule.anchor, anchor, rule.anchor_names, rival, pose, rule.net) <= beyond ||
                kernel.crowds_escape(rival, pose))
                continue;
            std::vector<Move> moves{{rival, pose}};
            for (std::size_t index = 1; index < set.size(); ++index) {
                Pose with = kernel.placement()[set[index]];
                with.at = shifted(with.at, by);
                moves.push_back({set[index], with});
            }
            const Snapshot held = kernel.snapshot();
            if (kernel.force(moves) &&
                std::none_of(set.begin(), set.end(),
                             [&](std::size_t member) { return kernel.breach(member).has_value(); }))
                return true;
            kernel.restore(held);
        }
    return false;
}

bool try_move_rival_back(Kernel& kernel, const NetOrder& rule, const Pose& anchor, std::size_t rival, Nm lead_gap,
                         const std::vector<Point>& ring, const std::vector<Point>& far_ring) {
    const Problem& problem = kernel.problem();
    const Pose from = kernel.placement()[rival];
    const bool flips = may_sink(problem, kernel.placement(), rival) || from.face == Face::bottom;
    const Face other = from.face == Face::top ? Face::bottom : Face::top;
    for (const std::vector<Point>* offsets : {&ring, &far_ring}) {
        for (const Point by : *offsets) {
            for (const Face face : {from.face, other}) {
                if (face != from.face && !flips) continue;
                for (int turn = 0; turn < turn_count; ++turn) {
                    const Pose pose{shifted(from.at, by), static_cast<Turn>(turn), face};
                    if (squared_net_gap(problem, rule.anchor, anchor, rule.anchor_names, rival, pose, rule.net) <=
                            lead_gap ||
                        kernel.crowds_escape(rival, pose))
                        continue;
                    if (kernel.move(rival, pose)) return true;
                }
            }
        }
    }
    return try_carry_rival_back(kernel, rule, anchor, rival, from, lead_gap, ring, far_ring);
}

bool try_settle_order_seat(Kernel& kernel, const NetOrder& rule, const Pose& anchor, const sink_detail::Seat& seat,
                          Nm pitch, const std::vector<Point>& ring, const std::vector<Point>& far_ring,
                          bool clearing) {
    const Problem& problem = kernel.problem();
    const Snapshot before = kernel.snapshot();
    std::size_t stepped = 0;
    if (clearing ? !sink_detail::evicts(kernel, rule.lead, seat.pose, std::vector<char>(problem.parts.size(), 0),
                                        seat_ring(pitch, static_cast<Nm>(constants::aside_reach.value), {0, 0}),
                                        stepped)
                 : !kernel.force({{rule.lead, seat.pose}}))
        return false;
    bool sound = true;
    for (const std::size_t rival : rule.rivals) {
        const Pose from = kernel.placement()[rival];
        if (squared_net_gap(problem, rule.anchor, anchor, rule.anchor_names, rival, from, rule.net) > seat.gap)
            continue;
        if (problem.parts[rival].fixed || !try_move_rival_back(kernel, rule, anchor, rival, seat.gap, ring, far_ring)) {
            sound = false;
            break;
        }
    }
    if (sound && !kernel.breach(rule.lead) && net_order_met(problem, rule, kernel.placement(), rule.lead, nullptr))
        return true;
    kernel.restore(before);
    return false;
}

std::string reserve_holder_name(const Kernel& kernel, std::size_t part, const Pose& pose, std::string fallback) {
    const Problem& problem = kernel.problem();
    const Variant& part_var = problem.footprints[problem.parts[part].footprint].on(pose.face);
    const bool has_holes =
        std::any_of(part_var.pads.begin(), part_var.pads.end(), [](const PadShape& pad) { return pad.through; });
    Box swept = placed(part_var.gate_box, pose.at, pose.turn);
    if (part_var.pad_hull) swept = united(swept, placed(*part_var.pad_hull, pose.at, pose.turn));
    for (std::size_t reserve = 0; reserve < kernel.reserves().size(); ++reserve) {
        const Reserve& field = problem.reserves[reserve];
        const bool faced = pose.face == Face::top ? field.top : field.bottom;
        const bool owned_or_freed = std::find(field.members.begin(), field.members.end(), part) != field.members.end();
        bool guest = std::find(field.guests.begin(), field.guests.end(), part) != field.guests.end();
        if (!guest)
            for (const Tap& tap : problem.constraints.taps) {
                if (tap.part != part) continue;
                for (const Pin& net_pin : problem.nets[static_cast<std::size_t>(tap.net)].pins)
                    if (!problem.parts[net_pin.part].module &&
                        std::find(field.members.begin(), field.members.end(), net_pin.part) != field.members.end()) {
                        guest = true;
                        break;
                    }
                if (guest) break;
            }
        if ((!faced && !has_holes) || owned_or_freed || (guest && !has_holes)) continue;
        if (overlaps(swept, kernel.reserves()[reserve])) return field.source;
    }
    return fallback;
}

}

bool seat_first(Kernel& kernel, const NetOrder& rule, Nm pitch) {
    const Problem& problem = kernel.problem();
    const Pose anchor = kernel.placement()[rule.anchor];
    const auto target =
        sink_detail::pin_target_centre(sink_detail::named_boxes(problem, rule.anchor, anchor, rule.anchor_names));
    if (!target) return false;
    const std::vector<Point> ring = seat_ring(pitch, static_cast<Nm>(constants::ring_limit.value), {0, 0});
    const std::vector<Point> far_ring =
        seat_ring(static_cast<Nm>(constants::far_pitch.value), static_cast<Nm>(constants::wide_reach.value), {0, 0});
    const Pose lead_from = kernel.placement()[rule.lead];
    const std::vector<sink_detail::Seat> seats =
        ranked_connector_seats(kernel, rule, anchor, *target, ring, lead_from.face, std::nullopt, std::nullopt);
    const auto only_rivals = [&](const Probe& probe) {
        return std::all_of(probe.blockers.begin(), probe.blockers.end(), [&](std::size_t blocker) {
            return std::find(rule.rivals.begin(), rule.rivals.end(), blocker) != rule.rivals.end();
        });
    };
    std::size_t tries = 0;
    for (const sink_detail::Seat& seat : seats) {
        if (tries >= static_cast<std::size_t>(constants::order_tries.value)) break;
        if (kernel.crowds_escape(rule.lead, seat.pose)) continue;
        const Probe probe = kernel.probe({{rule.lead, seat.pose}});
        if (!probe.placeable || !only_rivals(probe)) continue;
        ++tries;
        if (try_settle_order_seat(kernel, rule, anchor, seat, pitch, ring, far_ring, false)) return true;
    }
    const Nm lead_gap = squared_net_gap(problem, rule.anchor, anchor, rule.anchor_names, rule.lead, lead_from, rule.net);
    if (try_settle_order_seat(kernel, rule, anchor, {lead_from, lead_gap}, pitch, ring, far_ring, false)) return true;
    std::size_t cleared = 0;
    for (const sink_detail::Seat& seat : seats) {
        if (cleared >= static_cast<std::size_t>(constants::evict_tries.value)) break;
        if (kernel.crowds_escape(rule.lead, seat.pose)) continue;
        const Probe probe = kernel.probe({{rule.lead, seat.pose}});
        if (!probe.placeable || only_rivals(probe)) continue;
        ++cleared;
        if (try_settle_order_seat(kernel, rule, anchor, seat, pitch, ring, far_ring, true)) return true;
    }
    return false;
}

bool clear_first(Kernel& kernel, const NetOrder& rule, Nm pitch) {
    const Problem& problem = kernel.problem();
    const Pose anchor = kernel.placement()[rule.anchor];
    const std::vector<Box> pins = sink_detail::named_boxes(problem, rule.anchor, anchor, rule.anchor_names);
    if (pins.empty()) return false;
    Box pin = pins.front();
    for (const auto& box : pins) pin = united(pin, box);
    const Nm near = static_cast<Nm>(constants::ring_limit.value);
    const std::vector<Point> ring = seat_ring(static_cast<Nm>(constants::far_pitch.value), near, {0, 0});
    struct Crowd {
        int priority = 0;
        Nm apart = 0;
        std::size_t part = 0;
    };
    std::vector<Crowd> crowd;
    for (std::size_t part = 0; part < problem.parts.size(); ++part) {
        const Part& item = problem.parts[part];
        if (part == rule.anchor || part == rule.lead || kernel.parked(part) || item.fixed || item.edge || item.corner ||
            item.connector ||
            (part < problem.ownership.size() && problem.ownership[part].owner &&
             *problem.ownership[part].owner == rule.anchor))
            continue;
        const Nm apart = squared_gap(pin, gate_at(problem, part, kernel.placement()[part]));
        if (apart <= squared(near)) crowd.push_back({item.fanout_subject ? 0 : 1, apart, part});
    }
    std::sort(crowd.begin(), crowd.end(), [](const Crowd& a, const Crowd& b) {
        return std::tie(a.priority, a.apart, a.part) < std::tie(b.priority, b.apart, b.part);
    });
    const std::size_t cap = static_cast<std::size_t>(constants::clear_crowd_cap.value);
    if (crowd.size() > cap) crowd.resize(cap);
    for (const auto& entry : crowd) {
        const std::vector<std::size_t> set =
            sink_detail::collect_pad_tie_set(problem, entry.part, rule.lead, rule.anchor);
        std::size_t tries = 0;
        for (const Point by : ring) {
            if (tries >= static_cast<std::size_t>(constants::order_tries.value)) break;
            Pose moved = kernel.placement()[entry.part];
            moved.at = shifted(moved.at, by);
            if (squared_gap(pin, gate_at(problem, entry.part, moved)) <= entry.apart) continue;
            std::vector<Move> moves;
            for (const std::size_t member : set) {
                Pose pose = kernel.placement()[member];
                pose.at = shifted(pose.at, by);
                moves.push_back({member, pose});
            }
            const Snapshot before = kernel.snapshot();
            if (!kernel.force(moves) ||
                std::any_of(set.begin(), set.end(),
                            [&](std::size_t member) { return kernel.breach(member).has_value(); })) {
                kernel.restore(before);
                continue;
            }
            ++tries;
            if (seat_first(kernel, rule, pitch)) return true;
            kernel.restore(before);
        }
    }
    return false;
}

std::string seat_obstacles(const Kernel& placed_kernel, const PadGap& rule, Nm pitch) {
    const std::size_t part = rule.member;
    Kernel kernel = placed_kernel;
    if (!kernel.release(part)) return "it owns a copper pour and cannot leave it";
    const Problem& problem = kernel.problem();
    const Pose from = kernel.placement()[part];
    const Pose& anchor = kernel.placement()[rule.anchor];
    const auto target =
        sink_detail::pin_target_centre(sink_detail::named_boxes(problem, rule.anchor, anchor, rule.anchor_names));
    if (!target) return "the served pin has no pad";
    const bool flips = may_sink(problem, kernel.placement(), part) || from.face == Face::bottom;
    std::map<std::string, std::size_t> tally;
    std::size_t seats = 0;
    const Nm apart = pad_gap_length(problem, rule, kernel.placement());
    const Nm coarse = static_cast<Nm>(constants::far_pitch.value);
    const bool far = apart > 2 * static_cast<Nm>(constants::ring_limit.value);
    const Nm bound = far ? apart : rule.reach;
    for (const Point by : seat_ring(far ? coarse : pitch, bound + pitch, {0, 0}))
        for (const Face face : {Face::bottom, Face::top})
            for (int turn = 0; turn < turn_count; ++turn) {
                const Pose pose{shifted(*target, by), static_cast<Turn>(turn), face};
                if (squared_pad_gap(problem, rule, anchor, pose) > squared(bound)) continue;
                if (!pair_faced_under(problem, kernel.board(), rule.anchor, anchor, part, pose, rule.or_under)) continue;
                ++seats;
                if (face != from.face && !flips) {
                    ++tally[face == Face::bottom ? "rear face not permitted" : "top face not permitted"];
                } else if (kernel.crowds_escape(part, pose)) {
                    ++tally["crowds an escape on the other face"];
                } else if (const auto found = kernel.rejection(part, pose)) {
                    const std::size_t other = found->part == part ? found->other : found->part;
                    std::string holder =
                        other < problem.parts.size() && other != part ? problem.parts[other].reference : "board";
                    if (found->kind == Breach::reserved) holder = reserve_holder_name(kernel, part, pose, holder);
                    ++tally[std::string(breach_name(found->kind)) + " " + holder];
                } else {
                    ++tally["open seat"];
                }
            }
    const auto where = [&](std::size_t index) {
        const Pose& pose = kernel.placement()[index];
        std::ostringstream out;
        out << problem.parts[index].reference << " at " << to_mm(pose.at.x) << "," << to_mm(pose.at.y)
            << (pose.face == Face::top ? " top" : " rear");
        return out.str();
    };
    return where(part) + ", " + where(rule.anchor) + "; " + std::to_string(seats) +
           (far ? " seats nearer than it is now" : " seats within reach") + sink_detail::format_obstacle_tally(tally);
}

std::string order_obstacles(const Kernel& kernel, const NetOrder& rule, Nm pitch) {
    const Problem& problem = kernel.problem();
    const Pose anchor = kernel.placement()[rule.anchor];
    const Pose from = kernel.placement()[rule.lead];
    const auto target =
        sink_detail::pin_target_centre(sink_detail::named_boxes(problem, rule.anchor, anchor, rule.anchor_names));
    if (!target) return "the served pin has no pad";
    const Nm bound = rival_bound(problem, rule, kernel.placement());
    std::map<std::string, std::size_t> tally;
    std::size_t seats = 0;
    for (const Point by : seat_ring(pitch, static_cast<Nm>(constants::ring_limit.value), {0, 0}))
        for (int turn = 0; turn < turn_count; ++turn) {
            const Pose pose{shifted(*target, by), static_cast<Turn>(turn), from.face};
            if (squared_net_gap(problem, rule.anchor, anchor, rule.anchor_names, rule.lead, pose, rule.net) > bound)
                continue;
            ++seats;
            if (kernel.crowds_escape(rule.lead, pose)) {
                ++tally["crowds an escape on the other face"];
            } else if (const auto found = kernel.rejection(rule.lead, pose)) {
                const std::size_t other = found->part == rule.lead ? found->other : found->part;
                ++tally[std::string(breach_name(found->kind)) +
                        (other < problem.parts.size() && other != rule.lead ? " against " + problem.parts[other].reference
                                                                           : std::string())];
            } else {
                ++tally["open seat"];
            }
        }
    return std::to_string(seats) + " seats nearer the pin than every other part on the net" +
           sink_detail::format_obstacle_tally(tally);
}

OrderReport lead_first(Kernel& kernel, Nm pitch) {
    const Problem& problem = kernel.problem();
    OrderReport report;
    const std::vector<Point> ring = seat_ring(pitch, static_cast<Nm>(constants::ring_limit.value), {0, 0});
    for (const NetOrder& rule : net_orders_of(problem)) {
        ++report.wanted;
        const auto met = [&] { return net_order_met(problem, rule, kernel.placement(), rule.lead, nullptr); };
        if (met()) {
            ++report.met_before;
            ++report.met_after;
            continue;
        }
        const Pose anchor = kernel.placement()[rule.anchor];
        const Nm bound = rival_bound(problem, rule, kernel.placement());
        const Nm now = squared_net_gap(problem, rule.anchor, anchor, rule.anchor_names, rule.lead,
                                       kernel.placement()[rule.lead], rule.net);
        const auto target =
            sink_detail::pin_target_centre(sink_detail::named_boxes(problem, rule.anchor, anchor, rule.anchor_names));
        if (!target) continue;
        for (const sink_detail::Seat& seat :
             ranked_connector_seats(kernel, rule, anchor, *target, ring, anchor.face, bound, now)) {
            if (!kernel.crowds_escape(rule.lead, seat.pose) && kernel.move(rule.lead, seat.pose)) break;
        }
        const bool nearer = met();
        const Nm lead = squared_net_gap(problem, rule.anchor, anchor, rule.anchor_names, rule.lead,
                                        kernel.placement()[rule.lead], rule.net);
        for (const std::size_t rival : rule.rivals) {
            const Pose from = kernel.placement()[rival];
            const auto gap = [&](const Pose& pose) {
                return squared_net_gap(problem, rule.anchor, anchor, rule.anchor_names, rival, pose, rule.net);
            };
            if (nearer || problem.parts[rival].fixed || gap(from) >= lead) continue;
            for (const Point by : ring) {
                const Pose pose{shifted(from.at, by), from.turn, from.face};
                if (gap(pose) >= lead && !kernel.crowds_escape(rival, pose) && kernel.move(rival, pose)) {
                    ++report.moved_back;
                    break;
                }
            }
        }
        if (!met()) continue;
        if (nearer) ++report.reseated;
        ++report.met_after;
    }
    return report;
}

}
