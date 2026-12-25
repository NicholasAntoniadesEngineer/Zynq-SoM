#include "layout_stage_internal.hpp"

namespace schgen::layout {
namespace {

std::vector<std::size_t> ordered_tap_indices(const Problem& problem) {
    std::vector<std::size_t> tap_order(problem.constraints.taps.size());
    for (std::size_t i = 0; i < tap_order.size(); ++i) tap_order[i] = i;
    std::stable_sort(tap_order.begin(), tap_order.end(), [&](std::size_t a, std::size_t b) {
        const Tap& ta = problem.constraints.taps[a];
        const Tap& tb = problem.constraints.taps[b];
        const std::size_t pa = problem.nets[static_cast<std::size_t>(ta.net)].pins.size();
        const std::size_t pb = problem.nets[static_cast<std::size_t>(tb.net)].pins.size();
        return std::tie(ta.limit, pa, a) < std::tie(tb.limit, pb, b);
    });
    return tap_order;
}

void append_tap_ring_seats(const Point& origin, const Point& from_at, const std::vector<Point>& ring,
                           const std::vector<Face>& faces, std::vector<std::pair<double, Pose>>& seats) {
    for (const Point by : ring) {
        const Point at = shifted(origin, by);
        const double away = std::hypot(static_cast<double>(at.x - from_at.x), static_cast<double>(at.y - from_at.y));
        for (const Face face : faces)
            for (int turn = 0; turn < turn_count; ++turn)
                seats.push_back({away, Pose{at, static_cast<Turn>(turn), face}});
    }
}

std::vector<std::pair<double, Pose>> collect_tap_seats(const Kernel& kernel, const SqueezeOptions& settings,
                                                       const Tap& rule, const Pose& from, Nm reach) {
    const Problem& problem = kernel.problem();
    std::vector<Point> centres;
    for (const Pin& pin : problem.nets[static_cast<std::size_t>(rule.net)].pins) {
        if (pin.part == rule.part || kernel.parked(pin.part) ||
            problem.parts[pin.part].part_class == PartClass::test_point)
            continue;
        const Pose mate = kernel.placement()[pin.part];
        const Box land = placed(problem.footprints[problem.parts[pin.part].footprint].on(mate.face).pads[pin.pad].copper(),
                                mate.at, mate.turn);
        centres.push_back(Point{(land.x0 + land.x1) / 2 - (land.x0 + land.x1) / 2 % settings.pitch,
                                (land.y0 + land.y1) / 2 - (land.y0 + land.y1) / 2 % settings.pitch});
    }
    std::vector<Face> faces{from.face};
    if (stage_detail::can_flip_to_face(problem, problem.parts[rule.part], opposite(from.face)))
        faces.push_back(opposite(from.face));
    std::vector<std::pair<double, Pose>> seats;
    const std::vector<Point> ring = seat_ring(settings.pitch, reach, {0, 0});
    for (const Point centre : centres) append_tap_ring_seats(centre, from.at, ring, faces, seats);
    const Nm coarse = static_cast<Nm>(constants::far_pitch.value);
    const std::vector<Point> beside = seat_ring(coarse, rule.limit, {0, 0});
    for (std::size_t first = 0; first < centres.size(); ++first) {
        std::optional<std::size_t> nearest;
        double best = 0;
        for (std::size_t second = 0; second < centres.size(); ++second) {
            const double apart = std::hypot(static_cast<double>(centres[first].x - centres[second].x),
                                            static_cast<double>(centres[first].y - centres[second].y));
            if (second != first && apart > 0 && (!nearest || apart < best)) {
                nearest = second;
                best = apart;
            }
        }
        if (!nearest) continue;
        const auto steps = static_cast<std::size_t>(best / static_cast<double>(coarse));
        for (std::size_t step = 1; step < steps; ++step) {
            const double share = static_cast<double>(step) / static_cast<double>(steps);
            const Point on{centres[first].x + static_cast<Nm>(share * static_cast<double>(centres[*nearest].x - centres[first].x)),
                           centres[first].y + static_cast<Nm>(share * static_cast<double>(centres[*nearest].y - centres[first].y))};
            const Point snapped{on.x - on.x % settings.pitch, on.y - on.y % settings.pitch};
            append_tap_ring_seats(snapped, from.at, beside, faces, seats);
        }
    }
    std::stable_sort(seats.begin(), seats.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    seats.erase(std::remove_if(seats.begin(), seats.end(), [&](const auto& seat) {
        return seat.second.face == Face::bottom && kernel.crowds_escape(rule.part, seat.second);
    }), seats.end());
    return seats;
}

bool take_tap_seat(Kernel& kernel, const Tap& rule, std::size_t staged, const Pose& pose) {
    const Snapshot held = kernel.snapshot();
    if (!(kernel.parked(rule.part) ? kernel.seat(rule.part, pose) : kernel.move(rule.part, pose))) return false;
    if (stage_detail::unmet_count(kernel) <= staged) return true;
    kernel.restore(held);
    return false;
}

bool push_tap_blocker_clear(Kernel& kernel, std::size_t blocker, const Box& keep_clear,
                            const std::vector<Point>& offsets) {
    const Problem& problem = kernel.problem();
    const Pose from_b = kernel.placement()[blocker];
    for (const Point by : offsets) {
        if (by.x == 0 && by.y == 0) continue;
        for (int quarter = 0; quarter < turn_count; ++quarter) {
            const Pose cand{shifted(from_b.at, by), combined(from_b.turn, static_cast<Turn>(quarter)), from_b.face};
            if (overlaps(gate_at(problem, blocker, cand), keep_clear)) continue;
            if (kernel.crowds_escape(blocker, cand)) continue;
            if (kernel.move(blocker, cand)) return true;
        }
    }
    return false;
}

bool try_evict_waiting_tap_seat(Kernel& kernel, const Tap& rule, std::size_t staged,
                                const std::vector<std::pair<double, Pose>>& seats,
                                const std::vector<Point>& near, const std::vector<Point>& wide,
                                std::vector<std::size_t>& blocker_owners) {
    const Problem& problem = kernel.problem();
    const int small_limit = static_cast<int>(constants::small_pins.value);
    std::map<std::size_t, int> blocker_fails;
    for (std::size_t index = 0, tried = 0;
         index < seats.size() && tried < static_cast<std::size_t>(constants::tap_evictions.value); ++index) {
        auto refused = kernel.seat_rejection(rule.part, seats[index].second);
        if (!refused || refused->kind != Breach::overlap || refused->other >= problem.parts.size()) continue;
        const std::size_t first_id = refused->other;
        const Part& first_blocker = problem.parts[first_id];
        if (first_id == rule.part || first_blocker.fixed || first_blocker.connector ||
            first_blocker.field_source || first_blocker.fanout_pins > small_limit)
            continue;
        if (blocker_fails[first_id] >= 4) continue;
        ++tried;
        const Snapshot held = kernel.snapshot();
        const Box keep_clear = grown(gate_at(problem, rule.part, seats[index].second), problem.rules.copper_clearance);
        bool cleared = false;
        std::size_t failed_at = first_id;
        std::string why_fail;
        for (int step = 0; step < 6; ++step) {
            const std::size_t blocker = refused->other;
            failed_at = blocker;
            const Part& bpart = problem.parts[blocker];
            if (blocker == rule.part || bpart.fixed || bpart.connector || bpart.field_source ||
                bpart.fanout_pins > small_limit) {
                why_fail = "immov:" + bpart.reference;
                break;
            }
            if (blocker < problem.ownership.size() && problem.ownership[blocker].owner) {
                const std::size_t ow = *problem.ownership[blocker].owner;
                if (std::find(blocker_owners.begin(), blocker_owners.end(), ow) == blocker_owners.end())
                    blocker_owners.push_back(ow);
            }
            if (!kernel.movable_alone(blocker) && !kernel.release(blocker)) {
                why_fail = "rel:" + bpart.reference;
                break;
            }
            if (!push_tap_blocker_clear(kernel, blocker, keep_clear, near) &&
                !push_tap_blocker_clear(kernel, blocker, keep_clear, wide)) {
                why_fail = "push:" + bpart.reference;
                break;
            }
            refused = kernel.seat_rejection(rule.part, seats[index].second);
            if (!refused) {
                cleared = true;
                break;
            }
            if (refused->kind != Breach::overlap || refused->other >= problem.parts.size()) {
                why_fail = "other";
                break;
            }
        }
        if (cleared && take_tap_seat(kernel, rule, staged, seats[index].second)) return true;
        ++blocker_fails[first_id];
        if (failed_at != first_id && why_fail.rfind("immov:", 0) == 0) ++blocker_fails[failed_at];
        kernel.restore(held);
    }
    return false;
}

bool try_reseat_tap_mates(Kernel& kernel, const SqueezeOptions& settings, const Tap& rule, std::size_t staged,
                          const std::vector<std::pair<double, Pose>>& seats,
                          const std::vector<std::size_t>& blocker_owners, const Snapshot& snap,
                          bool waiting, RepairRow& row) {
    const Problem& problem = kernel.problem();
    const std::size_t illegal = kernel.violations().size();
    std::vector<std::size_t> mates;
    for (const Pin& pin : problem.nets[static_cast<std::size_t>(rule.net)].pins)
        if (pin.part != rule.part && !kernel.parked(pin.part) &&
            std::find(mates.begin(), mates.end(), pin.part) == mates.end())
            mates.push_back(pin.part);
    for (const std::size_t ow : blocker_owners)
        if (!kernel.parked(ow) && std::find(mates.begin(), mates.end(), ow) == mates.end())
            mates.push_back(ow);
    for (const std::size_t mate : mates) {
        const std::vector<char> under = owned_under(problem, mate);
        if (park_owned(kernel, under) == 0) {
            kernel.restore(snap);
            continue;
        }
        bool seated = false;
        for (std::size_t index = 0; !seated && index < seats.size(); ++index)
            seated = take_tap_seat(kernel, rule, staged, seats[index].second);
        const bool ok = seated &&
                        construct_owned(kernel, settings.pitch, static_cast<Nm>(constants::construct_reach.value),
                                        false, &under)
                            .unseated.empty() &&
                        (waiting ? kernel.violations().size() <= illegal : kernel.violations().size() < illegal);
        if (ok) {
            row.action += "; the parts owned by " + problem.parts[mate].reference + " were seated again around it";
            return true;
        }
        kernel.restore(snap);
    }
    return false;
}

void append_tap_failure_reasons(const Kernel& kernel, const Tap& rule,
                                const std::vector<std::pair<double, Pose>>& seats, bool waiting, RepairRow& row) {
    const Problem& problem = kernel.problem();
    std::map<std::string, std::size_t> tally;
    for (const auto& seat : seats)
        if (const auto refused = waiting ? kernel.seat_rejection(rule.part, seat.second)
                                         : kernel.rejection(rule.part, seat.second))
            ++tally[std::string(breach_name(refused->kind)) + " " +
                    (refused->other < problem.parts.size() && refused->other != rule.part
                         ? problem.parts[refused->other].reference
                         : std::string("board"))];
    std::vector<std::pair<std::size_t, std::string>> ranked;
    for (const auto& [name, hits] : tally) ranked.push_back({hits, name});
    std::sort(ranked.rbegin(), ranked.rend());
    row.action += "; " + std::to_string(seats.size()) + " seats tried:";
    for (std::size_t index = 0; index < ranked.size() && index < stage_detail::straggler_rows; ++index)
        row.action += " " + std::to_string(ranked[index].first) + " " + ranked[index].second + ";";
}

void seat_single_tap(Kernel& kernel, const SqueezeOptions& settings, const Tap& rule, std::vector<RepairRow>& rows) {
    const Problem& problem = kernel.problem();
    const bool waiting = kernel.parked(rule.part);
    const auto broken = [&] {
        const auto found = kernel.violations();
        return std::any_of(found.begin(), found.end(), [&](const Violation& violation) {
            return violation.kind == Breach::stub && violation.part == rule.part;
        });
    };
    if (!waiting && !broken()) return;
    const std::size_t staged = stage_detail::unmet_count(kernel);
    const Pose from = kernel.placement()[rule.part];
    const Variant& variant = problem.footprints[problem.parts[rule.part].footprint].on(from.face);
    const Box pad = variant.pads[rule.pad].copper();
    const Nm reach = rule.limit + kernel.tap_room(rule) + std::max(pad.width(), pad.height());
    if (!waiting && !kernel.movable_alone(rule.part) && !kernel.release(rule.part)) return;
    const std::vector<std::pair<double, Pose>> seats = collect_tap_seats(kernel, settings, rule, from, reach);
    RepairRow row{"2", rule.source, problem.parts[rule.part].reference,
                  "move the test point to a pad of its net or onto the path between two"};
    row.before = stage_detail::breach_count(kernel, Breach::stub);
    const Snapshot snap = kernel.snapshot();
    bool done = false;
    for (std::size_t index = 0; !done && index < seats.size(); ++index)
        done = take_tap_seat(kernel, rule, staged, seats[index].second);
    const std::vector<Point> near = seat_ring(settings.pitch, static_cast<Nm>(constants::aside_reach.value), {0, 0});
    for (std::size_t index = 0, tried = 0;
         !waiting && !done && index < seats.size() && tried < static_cast<std::size_t>(constants::tap_evictions.value);
         ++index) {
        const Probe probe = kernel.probe({{rule.part, seats[index].second}});
        if (!probe.placeable || probe.blockers.empty()) continue;
        ++tried;
        done = takes_seat(kernel, rule.part, seats[index].second, near);
    }
    const std::vector<Point> wide = seat_ring(static_cast<Nm>(constants::far_pitch.value),
                                              static_cast<Nm>(constants::wide_reach.value), {0, 0});
    std::vector<std::size_t> blocker_owners;
    if (waiting && !done)
        done = try_evict_waiting_tap_seat(kernel, rule, staged, seats, near, wide, blocker_owners);
    if (!done)
        done = try_reseat_tap_mates(kernel, settings, rule, staged, seats, blocker_owners, snap, waiting, row);
    row.after = stage_detail::breach_count(kernel, Breach::stub);
    row.kept = done && (waiting || row.after < row.before);
    if (!row.kept) {
        kernel.restore(snap);
        row.after = row.before;
        append_tap_failure_reasons(kernel, rule, seats, waiting, row);
    }
    rows.push_back(std::move(row));
}

}

std::vector<RepairRow> seat_taps(Kernel& kernel, const SqueezeOptions& settings) {
    const Problem& problem = kernel.problem();
    std::vector<RepairRow> rows;
    for (const std::size_t tap_idx : ordered_tap_indices(problem))
        seat_single_tap(kernel, settings, problem.constraints.taps[tap_idx], rows);
    return rows;
}

}
