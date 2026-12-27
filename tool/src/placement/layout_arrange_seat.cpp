#include "layout_arrange_internal.hpp"

namespace schgen::layout {
namespace arrange_detail {
namespace {

void sort_top_seats(std::vector<Seat>& seats, std::size_t limit) {
    if (limit < seats.size())
        std::partial_sort(seats.begin(), seats.begin() + static_cast<std::ptrdiff_t>(limit), seats.end(), seat_less);
    else
        std::sort(seats.begin(), seats.end(), seat_less);
}

std::size_t slide_displaced_edge_units(Kernel& kernel, const Box& outline, const Box& body,
                                       const std::vector<Box>& closed, const std::array<bool, edge_count>& kept) {
    const auto shut = [&](const Box& box) {
        return std::any_of(closed.begin(), closed.end(), [&](const Box& zone) { return overlaps(box, zone); });
    };
    const Problem& problem = kernel.problem();
    const Nm slide_pitch = static_cast<Nm>(constants::arrange_pitch.value);
    const Bundles bundles = bundle(problem);
    std::size_t moved = 0;
    for (const auto& unit : bundles.units) {
        std::optional<Side> edge_side;
        bool has_fixed = false;
        for (const std::size_t part : unit) {
            if (problem.parts[part].fixed || problem.parts[part].corner) has_fixed = true;
            if (problem.parts[part].edge && !kernel.parked(part))
                edge_side = facing(problem.parts[part], kernel.placement()[part]);
        }
        if (has_fixed || !edge_side) continue;
        std::vector<std::size_t> active;
        for (const std::size_t part : unit)
            if (!kernel.parked(part)) active.push_back(part);
        if (active.empty()) continue;
        const Box uh = hull_of(kernel, active);
        if (!shut(uh)) continue;
        const bool horizontal = *edge_side == Side::north || *edge_side == Side::south;
        const Nm lo = horizontal ? (kept[2] ? outline.x0 : body.x0) : (kept[0] ? outline.y0 : body.y0);
        const Nm hi = horizontal ? (kept[3] ? outline.x1 : body.x1) : (kept[1] ? outline.y1 : body.y1);
        const Nm cur_lo = horizontal ? uh.x0 : uh.y0;
        const Nm cur_hi = horizontal ? uh.x1 : uh.y1;
        const Nm min_delta = ((lo - cur_lo) / slide_pitch - 1) * slide_pitch;
        const Nm max_delta = ((hi - cur_hi) / slide_pitch + 1) * slide_pitch;
        if (min_delta > max_delta) continue;
        std::vector<Nm> deltas;
        for (Nm d = min_delta; d <= max_delta; d += slide_pitch)
            if (d != 0 && cur_lo + d >= lo && cur_hi + d <= hi) deltas.push_back(d);
        std::sort(deltas.begin(), deltas.end(), [](Nm a, Nm b) { return magnitude(a) < magnitude(b); });
        for (const Nm d : deltas) {
            std::vector<Move> moves;
            moves.reserve(active.size());
            const Point by = horizontal ? Point{d, 0} : Point{0, d};
            for (const std::size_t part : active) {
                Pose pose = kernel.placement()[part];
                pose.at = shifted(pose.at, by);
                moves.push_back({part, pose});
            }
            if (kernel.move_many(moves)) {
                ++moved;
                break;
            }
        }
    }
    return moved;
}

std::optional<Point> sheet_anchor_point(const Kernel& kernel,
                                        const std::map<std::string, std::vector<std::size_t>>& sheet_anchors,
                                        const std::string& sheet) {
    const auto found_anchors = sheet_anchors.find(sheet);
    if (found_anchors == sheet_anchors.end() || found_anchors->second.empty()) return std::nullopt;
    const Problem& problem = kernel.problem();
    double ax = 0, ay = 0;
    for (const std::size_t anchor : found_anchors->second) {
        const Box box = gate_at(problem, anchor, kernel.placement()[anchor]);
        ax += static_cast<double>(box.x0 + box.x1) / 2;
        ay += static_cast<double>(box.y0 + box.y1) / 2;
    }
    const double count = static_cast<double>(found_anchors->second.size());
    return Point{static_cast<Nm>(std::llround(ax / count)), static_cast<Nm>(std::llround(ay / count))};
}

void evacuate_sheet(Kernel& kernel, const Box& outline, const Point& centre, const std::vector<Box>& closed,
                    const std::map<std::string, std::vector<std::size_t>>& sheet_anchors,
                    const std::string& sheet, const std::vector<const Cluster*>& members, ArrangePlan& plan) {
    const auto shut = [&](const Box& box) {
        return std::any_of(closed.begin(), closed.end(), [&](const Box& zone) { return overlaps(box, zone); });
    };
    const bool displaced = std::any_of(members.begin(), members.end(),
                                       [&](const Cluster* cluster) { return shut(hull_of(kernel, cluster->members)); });
    if (!displaced) return;
    const std::optional<Point> sheet_anchor = sheet_anchor_point(kernel, sheet_anchors, sheet);
    const auto near_module = [&](const Box& swept) -> std::optional<double> {
        if (shut(swept)) return std::nullopt;
        const Nm sx = (swept.x0 + swept.x1) / 2, sy = (swept.y0 + swept.y1) / 2;
        const Nm dx = magnitude(sx - centre.x), dy = magnitude(sy - centre.y);
        double cost = to_mm(std::max(dx, dy));
        if (sheet_anchor)
            cost += sheet_anchor_pull.value *
                    to_mm(static_cast<Nm>(std::hypot(static_cast<double>(sx - sheet_anchor->x),
                                                     static_cast<double>(sy - sheet_anchor->y))));
        return cost;
    };
    const std::size_t tries = static_cast<std::size_t>(constants::arrange_tries.value);
    std::string why;
    if (seat_block(kernel, repacked(kernel, members), outline, near_module, true, tries, &why)) {
        plan.moved += members.size();
        return;
    }
    bool any_left = false;
    for (const Cluster* cluster : members) {
        if (!shut(hull_of(kernel, cluster->members))) continue;
        if (seat_block(kernel, {as_placed(kernel, cluster->members)}, outline, near_module, true, tries, &why)) {
            ++plan.moved;
            continue;
        }
        if (!any_left) plan.stuck.push_back(cluster->name + " (" + why + ")");
        any_left = true;
    }
}

}

bool seat_less(const Seat& a, const Seat& b) {
    if (a.rank != b.rank) return a.rank < b.rank;
    if (a.travel != b.travel) return a.travel < b.travel;
    if (a.option != b.option) return a.option < b.option;
    return a.by.x != b.by.x ? a.by.x < b.by.x : a.by.y < b.by.y;
}

bool try_seat_direct(Kernel& kernel, const std::vector<Block>& blocks,
                     const std::vector<std::pair<std::size_t, Option>>& options, std::vector<Seat> seats,
                     std::size_t tries, std::string* why) {
    std::vector<Move> moves_buf;
    const auto fill_moves = [&](const Seat& seat) -> const std::vector<Move>& {
        moves_into(blocks[options[seat.option].first], options[seat.option].second, seat.by, moves_buf);
        return moves_buf;
    };
    const std::size_t limit = std::min(seats.size(), tries);
    sort_top_seats(seats, limit);
    for (std::size_t index = 0; index < limit; ++index)
        if (kernel.move_many(fill_moves(seats[index]))) return true;
    if (why) *why = seats.empty() ? "no room" : refusal(kernel, fill_moves(seats.front()));
    return false;
}

bool try_seat_by_turn(Kernel& kernel, const std::vector<Block>& blocks,
                      const std::vector<std::pair<std::size_t, Option>>& options, std::vector<Seat> seats,
                      std::size_t tries, std::string* why) {
    std::vector<Move> moves_buf;
    const auto fill_moves = [&](const Seat& seat) -> const std::vector<Move>& {
        moves_into(blocks[options[seat.option].first], options[seat.option].second, seat.by, moves_buf);
        return moves_buf;
    };
    std::array<std::vector<Seat>, turn_count> by_turn;
    for (const Seat& seat : seats) by_turn[seat.option % static_cast<std::size_t>(turn_count)].push_back(seat);
    for (auto& bucket : by_turn) sort_top_seats(bucket, std::min(bucket.size(), tries));
    const Snapshot before = kernel.snapshot();
    std::optional<Seat> best;
    Nm best_pulled = 0, best_routed = 0;
    std::size_t legal = 0, tried = 0;
    const std::size_t wanted = static_cast<std::size_t>(constants::arrange_choices.value);
    const std::size_t per_turn = std::max<std::size_t>(1, tries / static_cast<std::size_t>(turn_count));
    std::array<std::size_t, turn_count> cursor{};
    const auto evaluate = [&](const Seat& seat) {
        ++tried;
        if (!kernel.move_many(fill_moves(seat))) return false;
        ++legal;
        const Nm pulled = kernel.pulled_length(), routed = kernel.routed_length();
        if (!best || std::tie(pulled, routed) < std::tie(best_pulled, best_routed)) {
            best = seat;
            best_pulled = pulled;
            best_routed = routed;
        }
        kernel.restore(before);
        return true;
    };
    for (std::size_t quarter = 0; quarter < static_cast<std::size_t>(turn_count) && tried < tries; ++quarter) {
        const std::size_t cap = std::min(by_turn[quarter].size(), per_turn);
        while (cursor[quarter] < cap && tried < tries)
            if (evaluate(by_turn[quarter][cursor[quarter]++])) break;
    }
    while (legal < wanted && tried < tries) {
        std::optional<std::size_t> pick;
        for (std::size_t quarter = 0; quarter < static_cast<std::size_t>(turn_count); ++quarter) {
            if (cursor[quarter] >= by_turn[quarter].size()) continue;
            if (!pick || seat_less(by_turn[quarter][cursor[quarter]], by_turn[*pick][cursor[*pick]])) pick = quarter;
        }
        if (!pick) break;
        evaluate(by_turn[*pick][cursor[*pick]++]);
    }
    if (best && kernel.move_many(fill_moves(*best))) return true;
    kernel.restore(before);
    if (why) {
        std::optional<Seat> first_seat;
        for (const auto& bucket : by_turn)
            if (!bucket.empty() && (!first_seat || seat_less(bucket.front(), *first_seat))) first_seat = bucket.front();
        *why = !first_seat ? "no room" : refusal(kernel, fill_moves(*first_seat));
    }
    return false;
}

Nm make_room(Kernel& kernel, const SqueezeOptions& options, const std::vector<Cluster>& clusters,
             const std::array<bool, edge_count>& kept) {
    const Nm pitch = static_cast<Nm>(constants::arrange_pitch.value);
    const Box outline = kernel.board().outline();
    const Box body = *kernel.board().module_body;
    double leaving = 0, frontage = 0;
    for (std::size_t index = 0; index < edge_count; ++index) {
        const bool lateral = sides[index] == Side::north || sides[index] == Side::south;
        if (kept[index]) {
            frontage += to_mm(lateral ? outline.width() : outline.height());
            continue;
        }
        const Box zone = beyond(outline, body, sides[index]);
        for (const Cluster& cluster : clusters)
            if (overlaps(hull_of(kernel, cluster.members), zone)) leaving += area_mm2(hull_of(kernel, cluster.members));
    }
    if (leaving <= 0 || frontage <= 0) return 0;
    const Nm by = (static_cast<Nm>(leaving * constants::room_factor.value / frontage / to_mm(pitch)) + 1) * pitch;
    for (std::size_t index = 0; index < edge_count; ++index)
        if (kept[index] && !widen(kernel, options, sides[index], by)) return 0;
    return by;
}

ArrangePlan evacuate(Kernel& kernel, const std::vector<Cluster>& clusters, const std::array<bool, edge_count>& kept) {
    const Box outline = kernel.board().outline();
    const Box body = *kernel.board().module_body;
    const Point centre{(body.x0 + body.x1) / 2, (body.y0 + body.y1) / 2};
    ArrangePlan plan;
    std::vector<Box> closed;
    for (std::size_t index = 0; index < edge_count; ++index) {
        if (kept[index]) plan.kept_sides += std::string(plan.kept_sides.empty() ? "" : "+") + side_name(sides[index]);
        else closed.push_back(beyond(outline, body, sides[index]));
    }
    plan.moved += slide_displaced_edge_units(kernel, outline, body, closed, kept);
    const auto sheet_anchors = sheet_anchors_of(kernel);
    std::vector<std::string> order;
    std::map<std::string, std::vector<const Cluster*>> sheets;
    for (const Cluster& cluster : clusters) {
        if (!sheets.count(cluster.sheet)) order.push_back(cluster.sheet);
        sheets[cluster.sheet].push_back(&cluster);
    }
    for (const std::string& sheet : order)
        evacuate_sheet(kernel, outline, centre, closed, sheet_anchors, sheet, sheets[sheet], plan);
    return plan;
}

std::size_t tighten(Kernel& kernel, const std::vector<Cluster>& clusters) {
    const Problem& problem = kernel.problem();
    const Box body = *kernel.board().module_body;
    std::size_t moved = 0;
    for (std::size_t round = 0; round < static_cast<std::size_t>(constants::tighten_rounds.value); ++round) {
        bool improved = false;
        Box extent = held_extent(kernel);
        for (const Cluster& cluster : clusters) {
            const Box bound = hull_of(kernel, cluster.members);
            if (bound.x0 > extent.x0 && bound.x1 < extent.x1 && bound.y0 > extent.y0 && bound.y1 < extent.y1) continue;
            std::vector<char> own(problem.parts.size(), 0);
            for (const std::size_t part : cluster.members) own[part] = 1;
            Box rest = body;
            for (std::size_t part = 0; part < problem.parts.size(); ++part)
                if (!own[part] && !kernel.parked(part) && !rides_the_outline(problem.parts[part]))
                    rest = united(rest, gate_at(problem, part, kernel.placement()[part]));
            const double current = area_mm2(extent);
            const auto smaller = [&](const Box& swept) -> std::optional<double> {
                const double area = area_mm2(united(rest, swept));
                return area < current ? std::optional<double>(area) : std::nullopt;
            };
            if (!seat_block(kernel, {as_placed(kernel, cluster.members)}, extent, smaller, false,
                            static_cast<std::size_t>(constants::arrange_tries.value), nullptr))
                continue;
            extent = held_extent(kernel);
            ++moved;
            improved = true;
        }
        if (!improved) break;
    }
    return moved;
}

}

bool rehome(Kernel& kernel, const std::vector<std::size_t>& members, Nm pitch) {
    const Problem& problem = kernel.problem();
    std::vector<std::size_t> active;
    for (const std::size_t part : members)
        if (!kernel.parked(part)) active.push_back(part);
    if (active.empty()) return false;
    const bool held = std::any_of(active.begin(), active.end(), [&](std::size_t part) {
        return problem.parts[part].fixed || arrange_detail::rides_the_outline(problem.parts[part]);
    });
    if (held) return false;
    const auto nearest = [](const Box&) -> std::optional<double> { return 0.0; };
    const Nm step = pitch > 0 ? pitch : static_cast<Nm>(constants::rehome_pitch.value);
    return arrange_detail::seat_block(kernel, {arrange_detail::as_placed(kernel, active)}, kernel.board().outline(),
                                      nearest, true, static_cast<std::size_t>(constants::rehome_tries.value), nullptr,
                                      step);
}

}
