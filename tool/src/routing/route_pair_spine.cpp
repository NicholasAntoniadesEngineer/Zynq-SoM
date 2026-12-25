#include "route_pair_internal.hpp"

namespace schgen::route::pair_detail {
namespace {

bool can_lay_pair_item(const World& world, const SearchSetup& spine_setup, const Item& item,
                       bool check_pour, std::string& blocked) {
    const Board& board = world.board();
    if (item.kind == ItemKind::track && crosses_split(board, item)) {
        blocked = " (track crosses a split in its reference plane)";
        return false;
    }
    const Nm vip_inset = spine_setup.strict_dam ? static_cast<Nm>(constants::vip_edge_inset.value) : Nm{0};
    if (item.kind == ItemKind::via && !world.has_pad_mask_dam(item, static_cast<Nm>(constants::pad_mask_dam.value), vip_inset)) {
        blocked = " (via at " + std::to_string(layout::to_mm(item.shape.core[0].x)) + "," +
                  std::to_string(layout::to_mm(item.shape.core[0].y)) + " leaves insufficient solder mask dam to an SMD pad)";
        return false;
    }
    if (check_pour && item.kind == ItemKind::via && !world.pours_admit(item)) {
        blocked = " (via at " + std::to_string(layout::to_mm(item.shape.core[0].x)) + "," +
                  std::to_string(layout::to_mm(item.shape.core[0].y)) + " would leave a pour narrower than its current needs)";
        return false;
    }
    if (const auto hit = world.conflict(item)) {
        const Box at = item.shape.bound();
        blocked = std::string(" (") + kind_name(item.kind) + " at " + std::to_string(layout::to_mm((at.x0 + at.x1) / 2)) + "," +
                  std::to_string(layout::to_mm((at.y0 + at.y1) / 2)) + " on " + board.rules.layers[item.first].name + " against " +
                  (hit->edge ? std::string("the board edge")
                             : std::string(kind_name(world.item(hit->item).kind)) + " " + world.item(hit->item).owner + " of " +
                                   (world.item(hit->item).net == no_net ? std::string("no net") : board.nets[static_cast<std::size_t>(world.item(hit->item).net)].name) +
                                   " at " + std::to_string(layout::to_mm(centre_of(world.item(hit->item)).x)) + "," +
                                   std::to_string(layout::to_mm(centre_of(world.item(hit->item)).y))) +
                  ")";
        return false;
    }
    return true;
}

bool lay_pair_item(World& world, const SearchSetup& spine_setup, const Item& item,
                   std::vector<std::size_t>& items, std::string& blocked) {
    if (!can_lay_pair_item(world, spine_setup, item, true, blocked)) return false;
    items.push_back(world.add(item));
    return true;
}

bool lay_pair_via_pair(World& world, const SearchSetup& spine_setup, const Item& first_v,
                       std::vector<std::size_t>& first_items, const Item& second_v,
                       std::vector<std::size_t>& second_items, std::string& blocked) {
    if (!can_lay_pair_item(world, spine_setup, first_v, false, blocked) ||
        !can_lay_pair_item(world, spine_setup, second_v, false, blocked))
        return false;
    if (!world.via_connects_plane(first_v) || !world.via_connects_plane(second_v) ||
        !world.pours_admit_group({first_v, second_v})) {
        blocked = " (via at " + std::to_string(layout::to_mm(first_v.shape.core[0].x)) + "," +
                  std::to_string(layout::to_mm(first_v.shape.core[0].y)) + " would leave a pour narrower than its current needs)";
        return false;
    }
    first_items.push_back(world.add(first_v));
    if (!can_lay_pair_item(world, spine_setup, second_v, false, blocked)) return false;
    second_items.push_back(world.add(second_v));
    return true;
}

void apply_leg_fan_out(const PairLeg& leg, const std::pair<Point, Point>& landing, double away,
                       double fan, double need_via_clear, std::vector<Point>& first_line,
                       std::vector<Point>& second_line) {
    if (first_line.size() < 2) return;
    const Spot fwd = unit(leg.points[0], leg.points[1]);
    const Point hub_in = leg.points.front();
    const double p1 = fwd.x * static_cast<double>(landing.first.x - hub_in.x) + fwd.y * static_cast<double>(landing.first.y - hub_in.y);
    const double p2 = fwd.x * static_cast<double>(landing.second.x - hub_in.x) + fwd.y * static_cast<double>(landing.second.y - hub_in.y);
    const double l1 = std::abs(-fwd.y * static_cast<double>(landing.first.x - hub_in.x) + fwd.x * static_cast<double>(landing.first.y - hub_in.y));
    const double l2 = std::abs(-fwd.y * static_cast<double>(landing.second.x - hub_in.x) + fwd.x * static_cast<double>(landing.second.y - hub_in.y));
    const double fwd_proj = std::max(0.0, std::max(p1, p2));
    const double lat_out = std::max(0.0, std::max(l1, l2) - away);
    const double cross_perp_out = std::min(l1, l2) + away;
    const double clear_out = cross_perp_out < need_via_clear
                                 ? std::sqrt(need_via_clear * need_via_clear - cross_perp_out * cross_perp_out) + constants::pair_via_margin.value
                                 : 0.0;
    const double fan_out = std::max({fan, fwd_proj + lat_out, fwd_proj + clear_out});
    if (fan_out > 0 && length_of(first_line[0], first_line[1]) > fan_out + constants::min_pair_segment.value &&
        length_of(second_line[0], second_line[1]) > fan_out + constants::min_pair_segment.value) {
        const Point shift{static_cast<Nm>(std::llround(fwd.x * fan_out)), static_cast<Nm>(std::llround(fwd.y * fan_out))};
        first_line[0] = {first_line[0].x + shift.x, first_line[0].y + shift.y};
        second_line[0] = {second_line[0].x + shift.x, second_line[0].y + shift.y};
    }
}

void apply_leg_fan_in(const PairLeg& leg, const PairLeg& next_leg, double sign, double next_sign,
                      Nm apart_by, double away, double fan, double need_via_clear,
                      std::vector<Point>& first_line, std::vector<Point>& second_line) {
    if (first_line.size() < 2) return;
    const Spot back_dir = unit(leg.points[leg.points.size() - 2], leg.points.back());
    const Spot next_dir = unit(next_leg.points[0], next_leg.points[1]);
    double nx = -back_dir.y, ny = back_dir.x;
    if (std::abs(back_dir.x * next_dir.x + back_dir.y * next_dir.y) < 1.0 / 2 / 2) {
        const double flip_sign = next_sign != sign ? 1.0 : -1.0;
        const double bx = -back_dir.y + flip_sign * next_dir.y, by = back_dir.x - flip_sign * next_dir.x;
        const double blen = std::hypot(bx, by);
        if (blen > 0) {
            nx = bx / blen;
            ny = by / blen;
        }
    }
    const double half_apart = static_cast<double>(apart_by) / 2.0;
    const double back_proj = std::abs(nx * back_dir.x + ny * back_dir.y) * half_apart;
    const double perp_via = std::abs(-back_dir.y * nx + back_dir.x * ny) * half_apart;
    const double lat_in = std::max(0.0, perp_via - away);
    const double cross_perp_in = perp_via + away;
    const double clear_in = cross_perp_in < need_via_clear
                                ? std::sqrt(need_via_clear * need_via_clear - cross_perp_in * cross_perp_in) + constants::pair_via_margin.value
                                : 0.0;
    const double fan_in = std::max({fan, back_proj + lat_in, back_proj + clear_in});
    if (fan_in > 0 && length_of(first_line[first_line.size() - 2], first_line.back()) > fan_in + constants::min_pair_segment.value &&
        length_of(second_line[second_line.size() - 2], second_line.back()) > fan_in + constants::min_pair_segment.value) {
        const Point shift{static_cast<Nm>(std::llround(back_dir.x * fan_in)), static_cast<Nm>(std::llround(back_dir.y * fan_in))};
        first_line.back() = {first_line.back().x - shift.x, first_line.back().y - shift.y};
        second_line.back() = {second_line.back().x - shift.x, second_line.back().y - shift.y};
    }
}

bool lay_via_exit_leads(World& world, const SearchSetup& spine_setup, int first, int second, const PairLeg& leg,
                        Nm pair_half, double need_via_clear, const PairEnds& ends,
                        const std::pair<Point, Point>& landing, const std::vector<Point>& first_line,
                        const std::vector<Point>& second_line, PairResult& result,
                        std::optional<Point>& failed_hub, std::string& spine_why, std::string& blocked) {
    std::vector<Point> out_first = via_lead_points(first_line.front(), first_line[1], landing.first, landing.second, need_via_clear);
    std::vector<Point> out_second = via_lead_points(second_line.front(), second_line[1], landing.second, landing.first, need_via_clear);
    std::reverse(out_first.begin(), out_first.end());
    std::reverse(out_second.begin(), out_second.end());
    bool out_fold = false;
    for (std::size_t k = 0; k + 1 < out_first.size(); ++k)
        if (segment_folds_on_stubs(world, out_first[k], out_first[k + 1], leg.layer, ends.near_first, ends.far_first)) out_fold = true;
    for (std::size_t k = 0; k + 1 < out_second.size(); ++k)
        if (segment_folds_on_stubs(world, out_second[k], out_second[k + 1], leg.layer, ends.near_second, ends.far_second)) out_fold = true;
    if (out_fold) {
        failed_hub = leg.points.front();
        spine_why = "the pair folds back acutely onto an existing stub where it leaves its vias";
        return false;
    }
    if (dot128(first_line.front(), out_first[out_first.size() - 2], first_line[1]) > 0 ||
        dot128(second_line.front(), out_second[out_second.size() - 2], second_line[1]) > 0) {
        failed_hub = leg.points.front();
        spine_why = "the pair turns acutely where it leaves its vias";
        return false;
    }
    const auto track = [&](int net, Point a, Point b) {
        return Item{ItemKind::track, net, leg.layer, leg.layer, capsule(a, b, pair_half), 0, {}, 0};
    };
    for (std::size_t k = 0; k + 1 < out_first.size(); ++k)
        if (!lay_pair_item(world, spine_setup, track(first, out_first[k], out_first[k + 1]), result.first_items, blocked)) {
            failed_hub = leg.points.front();
            spine_why = "the pair does not clear its neighbours where it leaves its vias" + blocked;
            return false;
        }
    for (std::size_t k = 0; k + 1 < out_second.size(); ++k)
        if (!lay_pair_item(world, spine_setup, track(second, out_second[k], out_second[k + 1]), result.second_items, blocked)) {
            failed_hub = leg.points.front();
            spine_why = "the pair does not clear its neighbours where it leaves its vias" + blocked;
            return false;
        }
    return true;
}

bool lay_via_entry_and_vias(World& world, const SearchSetup& spine_setup, int first, int second, const PairLeg& leg,
                            const PairLeg& next_leg, double sign, double next_sign, Nm apart_by, Nm pair_half,
                            double need_via_clear, const PairEnds& ends, const std::vector<Point>& first_line,
                            const std::vector<Point>& second_line, PairResult& result,
                            std::pair<Point, Point>& out_landing, std::optional<Point>& failed_hub,
                            std::string& spine_why, std::string& blocked) {
    const Spot heading = unit(leg.points[leg.points.size() - 2], leg.points.back());
    const Spot next_heading = unit(next_leg.points[0], next_leg.points[1]);
    double nx = -heading.y, ny = heading.x;
    if (std::abs(heading.x * next_heading.x + heading.y * next_heading.y) < 1.0 / 2 / 2) {
        const double flip_sign = next_sign != sign ? 1.0 : -1.0;
        const double bx = -heading.y + flip_sign * next_heading.y, by = heading.x - flip_sign * next_heading.x;
        const double blen = std::hypot(bx, by);
        if (blen > 0) {
            nx = bx / blen;
            ny = by / blen;
        }
    }
    const double half = sign * static_cast<double>(apart_by) / 2;
    const Point hub = leg.points.back();
    const Point first_via{hub.x + static_cast<Nm>(std::llround(nx * half)), hub.y + static_cast<Nm>(std::llround(ny * half))};
    const Point second_via{hub.x - static_cast<Nm>(std::llround(nx * half)), hub.y - static_cast<Nm>(std::llround(ny * half))};
    const std::vector<Point> in_first = via_lead_points(first_line.back(), first_line[first_line.size() - 2], first_via, second_via, need_via_clear);
    const std::vector<Point> in_second = via_lead_points(second_line.back(), second_line[second_line.size() - 2], second_via, first_via, need_via_clear);
    bool in_fold = false;
    for (std::size_t k = 0; k + 1 < in_first.size(); ++k)
        if (segment_folds_on_stubs(world, in_first[k], in_first[k + 1], leg.layer, ends.near_first, ends.far_first)) in_fold = true;
    for (std::size_t k = 0; k + 1 < in_second.size(); ++k)
        if (segment_folds_on_stubs(world, in_second[k], in_second[k + 1], leg.layer, ends.near_second, ends.far_second)) in_fold = true;
    if (in_fold) {
        failed_hub = hub;
        spine_why = "the pair folds back acutely onto an existing stub where it enters its vias";
        return false;
    }
    if (dot128(first_line.back(), in_first[1], first_line[first_line.size() - 2]) > 0 ||
        dot128(second_line.back(), in_second[1], second_line[second_line.size() - 2]) > 0) {
        failed_hub = hub;
        spine_why = "the pair turns acutely where it enters its vias";
        return false;
    }
    const auto track = [&](int net, Point a, Point b) {
        return Item{ItemKind::track, net, leg.layer, leg.layer, capsule(a, b, pair_half), 0, {}, 0};
    };
    bool in_laid = true;
    for (std::size_t k = 0; in_laid && k + 1 < in_first.size(); ++k)
        if (!lay_pair_item(world, spine_setup, track(first, in_first[k], in_first[k + 1]), result.first_items, blocked)) in_laid = false;
    for (std::size_t k = 0; in_laid && k + 1 < in_second.size(); ++k)
        if (!lay_pair_item(world, spine_setup, track(second, in_second[k], in_second[k + 1]), result.second_items, blocked)) in_laid = false;
    const Board& board = world.board();
    if (!in_laid || !lay_pair_via_pair(world, spine_setup, via(board, first, first_via), result.first_items,
                                       via(board, second, second_via), result.second_items, blocked)) {
        failed_hub = hub;
        spine_why = "no room for the pair's two vias side by side" + blocked;
        return false;
    }
    out_landing = std::make_pair(first_via, second_via);
    ++result.vias;
    return true;
}

}

PairGate compute_pair_gate(const World& world, const SearchSetup& setup, int first, int second,
                           const std::vector<std::size_t>& first_items, const std::vector<std::size_t>& second_items,
                           Point opposite_mid) {
    const Board& board = world.board();
    PairGate gate;
    const auto lane_of = [&](int net, const std::vector<std::size_t>& items) -> const Lane* {
        for (const Lane& lane : setup.lanes)
            if (lane.net == net && std::find(items.begin(), items.end(), lane.stub) != items.end()) return &lane;
        return nullptr;
    };
    const Lane* one = lane_of(first, first_items);
    const Lane* two = lane_of(second, second_items);
    if (one == nullptr || two == nullptr || one->layer != two->layer) return gate;
    const auto outer_of = [](const Lane& lane) {
        return Point{lane.mouth.x == lane.box.x0 ? lane.box.x1 : lane.mouth.x == lane.box.x1 ? lane.box.x0 : lane.mouth.x,
                     lane.mouth.y == lane.box.y0 ? lane.box.y1 : lane.mouth.y == lane.box.y1 ? lane.box.y0 : lane.mouth.y};
    };
    const auto sign = [](Nm value) { return value > 0 ? Nm{1} : value < 0 ? Nm{-1} : Nm{0}; };
    const Point one_out = outer_of(*one), two_out = outer_of(*two);
    const Point way{sign(one_out.x - one->mouth.x), sign(one_out.y - one->mouth.y)};
    if (way.x != sign(two_out.x - two->mouth.x) || way.y != sign(two_out.y - two->mouth.y) || (way.x != 0) == (way.y != 0)) return gate;
    const Point first_pad = centre_of(world.item(first_items.front())), second_pad = centre_of(world.item(second_items.front()));
    const Point near_mid{(first_pad.x + second_pad.x) / 2, (first_pad.y + second_pad.y) / 2};
    const Point mouth{(one_out.x + two_out.x) / 2 + way.x * setup.pitch, (one_out.y + two_out.y) / 2 + way.y * setup.pitch};
    const double spent = length_of(near_mid, mouth);
    const Nm past = static_cast<Nm>(std::llround(std::clamp(constants::breakout_reach.value - spent, 0.0, constants::pair_reach.value)));
    gate.inner = {(one->mouth.x + two->mouth.x) / 2, (one->mouth.y + two->mouth.y) / 2};
    gate.outer = {mouth.x + way.x * past, mouth.y + way.y * past};
    const __int128 toward = static_cast<__int128>(way.x) * (opposite_mid.x - near_mid.x) + static_cast<__int128>(way.y) * (opposite_mid.y - near_mid.y);
    if (toward < 0) return gate;
    const Shape between = capsule(first_pad, second_pad, 0);
    bool pad_between = false;
    const Item probe{ItemKind::track, no_net, one->layer, one->layer, between, 0, {}, 0};
    world.each_meeting(probe, [&](std::size_t id) {
        if (id >= board.fixed.size()) return true;
        const Item& item = world.item(id);
        if (item.kind == ItemKind::pad && item.net != first && item.net != second) {
            pad_between = true;
            return false;
        }
        return true;
    });
    if (pad_between) return gate;
    gate.held = true;
    const auto stretched = [&](Box box) {
        if (way.x != 0) {
            box.x0 = std::min(box.x0, gate.outer.x);
            box.x1 = std::max(box.x1, gate.outer.x);
        } else {
            box.y0 = std::min(box.y0, gate.outer.y);
            box.y1 = std::max(box.y1, gate.outer.y);
        }
        return box;
    };
    gate.first_lane = stretched(one->box);
    gate.second_lane = stretched(two->box);
    return gate;
}

PairShape build_pair_shape(const Board& board, int second, const NetClass& entry) {
    const ViaKind& drilled = board.rules.vias[entry.via];
    const Nm apart_by = std::max({drilled.pad + entry.clearance, drilled.drill + board.rules.hole_spacing,
                                  (drilled.drill + drilled.pad) / 2 + board.rules.hole_clearance}) +
                        static_cast<Nm>(constants::pair_via_margin.value);
    PairShape shape;
    shape.partner = second;
    shape.half = entry.pair_width + entry.pair_gap / 2;
    shape.track_half = entry.pair_width / 2;
    shape.offset = (entry.pair_width + entry.pair_gap) / 2;
    shape.via_half = (apart_by + drilled.pad) / 2;
    shape.via_drill = drilled.drill + apart_by;
    shape.via_apart = apart_by;
    shape.via_run = drilled.pad + entry.clearance;
    return shape;
}

bool extract_pair_legs(const Path& path, bool track_flip, std::vector<PairLeg>& legs) {
    legs.clear();
    for (const Item& item : path.items) {
        if (item.kind == ItemKind::via) {
            legs.push_back({0, track_flip && item.guard != 0, {}});
            continue;
        }
        if (legs.empty() || legs.back().points.empty()) {
            if (legs.empty()) legs.push_back({});
            legs.back().layer = item.first;
            legs.back().points.push_back(item.shape.core[0]);
        }
        const Point next = item.shape.core[item.shape.count > 1 ? 1 : 0];
        std::vector<Point>& points = legs.back().points;
        if (next == points.back()) continue;
        if (points.size() > 1) {
            const Point before = points[points.size() - 2], last = points.back();
            const Nm turn = (last.x - before.x) * (next.y - last.y) - (last.y - before.y) * (next.x - last.x);
            const Nm ahead = (last.x - before.x) * (next.x - last.x) + (last.y - before.y) * (next.y - last.y);
            if (turn == 0 && ahead > 0) {
                points.back() = next;
                continue;
            }
        }
        points.push_back(next);
    }
    if (!track_flip && legs.empty()) return false;
    for (const PairLeg& leg : legs)
        if (leg.points.size() < 2) return false;
    return true;
}

std::vector<double> compute_pair_leg_signs(const std::vector<PairLeg>& legs, const PairTips& tips, bool apply_flip) {
    const std::vector<Point>& opening = legs.front().points;
    std::vector<double> signs(legs.size(), 0.0);
    signs[0] = side_of(unit(opening[0], opening[1]), tips.near_first, tips.near_second) > 0.0 ? 1.0 : -1.0;
    for (std::size_t index = 1; index < legs.size(); ++index) {
        signs[index] = (apply_flip && legs[index].flipped) ? -signs[index - 1] : signs[index - 1];
        if (!apply_flip || !legs[index].flipped) {
            const std::vector<Point>& before = legs[index - 1].points;
            const Spot in = unit(before[before.size() - 2], before.back()), out = unit(legs[index].points[0], legs[index].points[1]);
            if (in.x * out.x + in.y * out.y < -1.0 / 2.0) signs[index] = -signs[index];
        }
    }
    return signs;
}

bool lay_pair_spine(World& world, const SearchSetup& spine_setup, int first, int second, const NetClass& entry,
                    const PairShape& shape, const PairEnds& ends, const std::vector<PairLeg>& legs,
                    const std::vector<double>& signs, PairResult& result, SpineEnds& out_ends,
                    std::optional<Point>& failed_hub, std::string& spine_why) {
    const Board& board = world.board();
    const double away = static_cast<double>(entry.pair_width + entry.pair_gap) / 2;
    const ViaKind& drilled = board.rules.vias[entry.via];
    const Nm pair_half = (std::max(entry.pair_width, board.rules.least_track) + 1) / 2;
    const double fan = std::max(0.0, static_cast<double>(shape.via_apart) / 2 - away);
    const double need_via_clear = static_cast<double>(std::max(drilled.pad / 2 + entry.clearance, drilled.drill / 2 + board.rules.hole_clearance) +
                                                      pair_half + static_cast<Nm>(constants::pair_via_margin.value));
    std::optional<std::pair<Point, Point>> landing;
    std::string blocked;
    for (std::size_t index = 0; index < legs.size(); ++index) {
        const PairLeg& leg = legs[index];
        const double sign = signs[index];
        std::vector<Point> first_line = offset(leg.points, sign * away), second_line = offset(leg.points, -sign * away);
        if (landing) apply_leg_fan_out(leg, *landing, away, fan, need_via_clear, first_line, second_line);
        if (index + 1 < legs.size())
            apply_leg_fan_in(leg, legs[index + 1], sign, signs[index + 1], shape.via_apart, away, fan, need_via_clear, first_line, second_line);
        if (index == 0) {
            out_ends.first_start = first_line.front();
            out_ends.second_start = second_line.front();
            out_ends.first_start_next = first_line[1];
            out_ends.second_start_next = second_line[1];
        }
        if (landing && !lay_via_exit_leads(world, spine_setup, first, second, leg, pair_half, need_via_clear, ends,
                                            *landing, first_line, second_line, result, failed_hub, spine_why, blocked))
            return false;
        const auto track = [&](int net, Point a, Point b) {
            return Item{ItemKind::track, net, leg.layer, leg.layer, capsule(a, b, pair_half), 0, {}, 0};
        };
        for (std::size_t point = 0; point + 1 < first_line.size(); ++point) {
            if (!lay_pair_item(world, spine_setup, track(first, first_line[point], first_line[point + 1]), result.first_items, blocked) ||
                !lay_pair_item(world, spine_setup, track(second, second_line[point], second_line[point + 1]), result.second_items, blocked)) {
                spine_why = "the two coupled tracks do not clear their neighbours" + blocked;
                return false;
            }
            result.runs.push_back({result.first_items.back(), result.second_items.back()});
        }
        out_ends.first_end = first_line.back();
        out_ends.second_end = second_line.back();
        out_ends.first_end_prev = first_line[first_line.size() - 2];
        out_ends.second_end_prev = second_line[second_line.size() - 2];
        if (index + 1 == legs.size()) break;
        std::pair<Point, Point> next_landing;
        if (!lay_via_entry_and_vias(world, spine_setup, first, second, leg, legs[index + 1], sign, signs[index + 1],
                                    shape.via_apart, pair_half, need_via_clear, ends, first_line, second_line,
                                    result, next_landing, failed_hub, spine_why, blocked))
            return false;
        landing = next_landing;
    }
    return true;
}

}
