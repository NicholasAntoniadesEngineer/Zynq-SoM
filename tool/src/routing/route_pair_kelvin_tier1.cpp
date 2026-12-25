#include "route_pair_internal.hpp"

namespace schgen::route::pair_detail {
namespace {

bool can_lay_sense_item(const World& world, const SearchSetup& spine_setup, Item& item,
                        const std::string& owner, bool check_pour, std::string& blocked) {
    const Board& board = world.board();
    item.sense = true;
    item.owner = owner;
    if (!within(item.shape, board.outline, board.rules.edge_clearance)) {
        blocked = " (outside board edge clearance)";
        return false;
    }
    if (item.kind == ItemKind::track && crosses_split(board, item)) {
        blocked = " (track crosses a split in its reference plane)";
        return false;
    }
    if (item.kind == ItemKind::via) {
        const Nm vip_inset = spine_setup.strict_dam ? static_cast<Nm>(constants::vip_edge_inset.value) : Nm{0};
        if (!world.has_pad_mask_dam(item, static_cast<Nm>(constants::pad_mask_dam.value), vip_inset)) {
            blocked = " (via leaves insufficient solder mask dam to an SMD pad)";
            return false;
        }
        if (check_pour && !world.pours_admit(item)) {
            blocked = " (via narrows a power pour below its current requirement)";
            return false;
        }
        if (off_plane_blocked(world, item)) {
            blocked = " (via would short into its rail plane)";
            return false;
        }
    }
    if (world.conflict(item)) {
        blocked = " (clearance or keepout conflict)";
        return false;
    }
    return true;
}

bool lay_sense_item(World& world, const SearchSetup& spine_setup, Item item, const std::string& owner,
                    std::vector<std::size_t>& items, std::string& blocked) {
    if (!can_lay_sense_item(world, spine_setup, item, owner, true, blocked)) return false;
    items.push_back(world.add(item));
    return true;
}

bool lay_sense_via_pair(World& world, const SearchSetup& spine_setup, Item first_v, const std::string& first_owner,
                        std::vector<std::size_t>& first_items, Item second_v, const std::string& second_owner,
                        std::vector<std::size_t>& second_items, std::string& blocked) {
    if (!can_lay_sense_item(world, spine_setup, first_v, first_owner, false, blocked) ||
        !can_lay_sense_item(world, spine_setup, second_v, second_owner, false, blocked))
        return false;
    if (!world.via_connects_plane(first_v) || !world.via_connects_plane(second_v) ||
        !world.pours_admit_group({first_v, second_v})) {
        blocked = " (via narrows a power pour below its current requirement)";
        return false;
    }
    first_items.push_back(world.add(first_v));
    if (world.conflict(second_v)) {
        blocked = " (clearance or keepout conflict)";
        return false;
    }
    second_items.push_back(world.add(second_v));
    return true;
}

void fan_sense_lines(const PairLeg& leg, bool has_landing, bool has_next, double fan,
                     std::vector<Point>& first_line, std::vector<Point>& second_line) {
    if (has_landing && fan > 0.0 && first_line.size() >= 2 &&
        length_of(first_line[0], first_line[1]) > 2.0 * fan && length_of(second_line[0], second_line[1]) > 2.0 * fan) {
        const Spot fwd = unit(leg.points[0], leg.points[1]);
        const Point shift{static_cast<Nm>(std::llround(fwd.x * fan)), static_cast<Nm>(std::llround(fwd.y * fan))};
        first_line[0] = {first_line[0].x + shift.x, first_line[0].y + shift.y};
        second_line[0] = {second_line[0].x + shift.x, second_line[0].y + shift.y};
    }
    if (has_next && fan > 0.0 && first_line.size() >= 2 &&
        length_of(first_line[first_line.size() - 2], first_line.back()) > 2.0 * fan &&
        length_of(second_line[second_line.size() - 2], second_line.back()) > 2.0 * fan) {
        const Spot back_dir = unit(leg.points[leg.points.size() - 2], leg.points.back());
        const Point shift{static_cast<Nm>(std::llround(back_dir.x * fan)), static_cast<Nm>(std::llround(back_dir.y * fan))};
        first_line.back() = {first_line.back().x - shift.x, first_line.back().y - shift.y};
        second_line.back() = {second_line.back().x - shift.x, second_line.back().y - shift.y};
    }
}

bool lay_sense_via_transition(World& world, const SearchSetup& spine_setup, int first, int second,
                              const KelvinEnds& ends, const PairLeg& leg, const PairLeg& next_leg,
                              double sign, Nm apart_by, Nm track_r, const std::vector<Point>& first_line,
                              const std::vector<Point>& second_line, PairResult& result,
                              std::pair<Point, Point>& out_landing, std::optional<Point>& failed_hub,
                              std::string& spine_why, std::string& blocked) {
    const Spot heading = unit(leg.points[leg.points.size() - 2], leg.points.back());
    const Spot next_heading = unit(next_leg.points[0], next_leg.points[1]);
    double nx = -heading.y, ny = heading.x;
    if (std::abs(heading.x * next_heading.x + heading.y * next_heading.y) < 1.0 / 2.0 / 2.0) {
        const double bx = -heading.y - next_heading.y, by = heading.x + next_heading.x;
        const double blen = std::hypot(bx, by);
        if (blen > 0.0) {
            nx = bx / blen;
            ny = by / blen;
        }
    }
    const double half = sign * static_cast<double>(apart_by) / 2.0;
    const Point hub = leg.points.back();
    const Point first_via{hub.x + static_cast<Nm>(std::llround(nx * half)), hub.y + static_cast<Nm>(std::llround(ny * half))};
    const Point second_via{hub.x - static_cast<Nm>(std::llround(nx * half)), hub.y - static_cast<Nm>(std::llround(ny * half))};
    if (dot128(first_line.back(), first_via, first_line[first_line.size() - 2]) > 0 ||
        dot128(second_line.back(), second_via, second_line[second_line.size() - 2]) > 0) {
        failed_hub = hub;
        spine_why = "Kelvin sense pair turns acutely entering its vias";
        return false;
    }
    const auto track = [&](int net, Point a, Point b) {
        return Item{ItemKind::track, net, leg.layer, leg.layer, capsule(a, b, track_r), 0, {}, 0};
    };
    const Board& board = world.board();
    if (!lay_sense_item(world, spine_setup, track(first, first_line.back(), first_via), ends.first_owner, result.first_items, blocked) ||
        !lay_sense_item(world, spine_setup, track(second, second_line.back(), second_via), ends.second_owner, result.second_items, blocked) ||
        !lay_sense_via_pair(world, spine_setup, via(board, first, first_via), ends.first_owner, result.first_items,
                            via(board, second, second_via), ends.second_owner, result.second_items, blocked)) {
        failed_hub = hub;
        spine_why = "no room for Kelvin sense paired vias" + blocked;
        return false;
    }
    out_landing = std::make_pair(first_via, second_via);
    ++result.vias;
    return true;
}

bool lay_sense_spine(World& world, const SearchSetup& spine_setup, int first, int second, const KelvinEnds& ends,
                     const std::vector<PairLeg>& legs, const std::vector<double>& signs, Nm track_w, Nm track_r,
                     Nm gap, Nm apart_by, PairResult& result, SpineEnds& out_ends,
                     std::optional<Point>& failed_hub, std::string& spine_why) {
    const double away = static_cast<double>(track_w + gap) / 2.0;
    const double fan = std::max(0.0, static_cast<double>(apart_by) / 2.0 - away);
    std::optional<std::pair<Point, Point>> landing;
    std::string blocked;
    for (std::size_t index = 0; index < legs.size(); ++index) {
        const PairLeg& leg = legs[index];
        const double sign = signs[index];
        std::vector<Point> first_line = offset(leg.points, sign * away);
        std::vector<Point> second_line = offset(leg.points, -sign * away);
        fan_sense_lines(leg, landing.has_value(), index + 1 < legs.size(), fan, first_line, second_line);
        const auto track = [&](int net, Point a, Point b) {
            return Item{ItemKind::track, net, leg.layer, leg.layer, capsule(a, b, track_r), 0, {}, 0};
        };
        if (index == 0) {
            out_ends.first_start = first_line.front();
            out_ends.second_start = second_line.front();
            out_ends.first_start_next = first_line[1];
            out_ends.second_start_next = second_line[1];
        }
        if (landing) {
            if (dot128(first_line.front(), landing->first, first_line[1]) > 0 ||
                dot128(second_line.front(), landing->second, second_line[1]) > 0) {
                failed_hub = leg.points.front();
                spine_why = "Kelvin sense pair turns acutely leaving its vias";
                return false;
            }
            if (!lay_sense_item(world, spine_setup, track(first, landing->first, first_line.front()), ends.first_owner, result.first_items, blocked) ||
                !lay_sense_item(world, spine_setup, track(second, landing->second, second_line.front()), ends.second_owner, result.second_items, blocked)) {
                failed_hub = leg.points.front();
                spine_why = "Kelvin sense pair blocked leaving its vias" + blocked;
                return false;
            }
        }
        for (std::size_t point = 0; point + 1 < first_line.size(); ++point) {
            if (!lay_sense_item(world, spine_setup, track(first, first_line[point], first_line[point + 1]), ends.first_owner, result.first_items, blocked) ||
                !lay_sense_item(world, spine_setup, track(second, second_line[point], second_line[point + 1]), ends.second_owner, result.second_items, blocked)) {
                spine_why = "Kelvin sense coupled tracks blocked" + blocked;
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
        if (!lay_sense_via_transition(world, spine_setup, first, second, ends, leg, legs[index + 1], sign, apart_by,
                                      track_r, first_line, second_line, result, next_landing, failed_hub, spine_why, blocked))
            return false;
        landing = next_landing;
    }
    return true;
}

bool join_sense_single(World& world, const SearchSetup& own_base, int net, const std::string& owner,
                       const std::vector<std::size_t>& pads, Point anchor, Point trunk_next, std::size_t on,
                       std::vector<std::size_t>& items, double& out_len, std::size_t& total_opened,
                       PairResult& result, std::string& stuck) {
    const Board& board = world.board();
    SearchSetup own = own_base;
    own.sense = owner;
    const SearchResult found = find_path_to(world, own, net, pads, anchor, on);
    total_opened += found.opened;
    result.opened = total_opened;
    if (!found.path) {
        stuck = owner + (found.exhausted ? " (search budget spent)" : " (walled in)");
        return false;
    }
    if (found.path->length > 2.0 * constants::breakout_reach.value) {
        stuck = owner + " (Kelvin breakout exceeds reach limit)";
        return false;
    }
    for (auto it = found.path->items.rbegin(); it != found.path->items.rend(); ++it) {
        if (it->kind != ItemKind::track || it->shape.count < 2 || it->shape.core[0] == it->shape.core[1]) continue;
        const Point prev = it->shape.core[0], tip_pt = it->shape.core[1];
        const double tx = static_cast<double>(trunk_next.x - anchor.x), ty = static_cast<double>(trunk_next.y - anchor.y);
        const double bx = static_cast<double>(prev.x - tip_pt.x), by = static_cast<double>(prev.y - tip_pt.y);
        if (bx * tx + by * ty > 0.0) {
            stuck = owner + " (Kelvin breakout folds back acutely onto coupled trunk)";
            return false;
        }
        break;
    }
    for (Item item : found.path->items) {
        item.sense = true;
        item.owner = owner;
        if (!within(item.shape, board.outline, board.rules.edge_clearance)) {
            stuck = owner + " (breakout outside board edge clearance)";
            return false;
        }
        if (item.kind == ItemKind::track && crosses_split(board, item)) {
            stuck = owner + " (breakout crosses reference plane split)";
            return false;
        }
        if (item.kind == ItemKind::via && (!world.pours_admit(item) || off_plane_blocked(world, item))) {
            stuck = owner + " (breakout via blocked by power plane)";
            return false;
        }
        if (world.conflict(item)) {
            stuck = owner + " (breakout conflict)";
            return false;
        }
        items.push_back(world.add(item));
    }
    out_len = found.path->length;
    return true;
}

bool join_sense_end(World& world, const SearchSetup& own_base, int first, int second, const KelvinEnds& ends,
                    const std::vector<std::size_t>& first_pads, Point first_anchor, Point first_trunk_next,
                    const std::vector<std::size_t>& second_pads, Point second_anchor, Point second_trunk_next,
                    std::size_t on, PairResult& result, std::size_t& total_opened, std::string& stuck) {
    struct Trial {
        bool ok = false;
        double first_len = 0.0, second_len = 0.0;
        std::vector<Item> first_copper, second_copper;
        std::string why;
    };
    const auto run_order = [&](bool swap) {
        Trial trial;
        const std::size_t end_mark = world.mark();
        const std::size_t prev_first = result.first_items.size(), prev_second = result.second_items.size();
        stuck.clear();
        bool ok = false;
        if (!swap) {
            ok = join_sense_single(world, own_base, first, ends.first_owner, first_pads, first_anchor, first_trunk_next, on, result.first_items, trial.first_len, total_opened, result, stuck) &&
                 join_sense_single(world, own_base, second, ends.second_owner, second_pads, second_anchor, second_trunk_next, on, result.second_items, trial.second_len, total_opened, result, stuck);
        } else {
            ok = join_sense_single(world, own_base, second, ends.second_owner, second_pads, second_anchor, second_trunk_next, on, result.second_items, trial.second_len, total_opened, result, stuck) &&
                 join_sense_single(world, own_base, first, ends.first_owner, first_pads, first_anchor, first_trunk_next, on, result.first_items, trial.first_len, total_opened, result, stuck);
        }
        trial.ok = ok;
        trial.why = stuck;
        if (ok) {
            for (std::size_t i = prev_first; i < result.first_items.size(); ++i) trial.first_copper.push_back(world.item(result.first_items[i]));
            for (std::size_t i = prev_second; i < result.second_items.size(); ++i) trial.second_copper.push_back(world.item(result.second_items[i]));
        }
        world.rollback(end_mark);
        result.first_items.resize(prev_first);
        result.second_items.resize(prev_second);
        return trial;
    };
    const Trial direct = run_order(false);
    const Trial swapped = run_order(true);
    const Trial* pick = nullptr;
    if (direct.ok && swapped.ok)
        pick = std::abs(swapped.first_len - swapped.second_len) < std::abs(direct.first_len - direct.second_len) ? &swapped : &direct;
    else if (direct.ok) pick = &direct;
    else if (swapped.ok) pick = &swapped;
    if (!pick) {
        stuck = direct.why;
        return false;
    }
    for (const Item& item : pick->first_copper) result.first_items.push_back(world.add(item));
    for (const Item& item : pick->second_copper) result.second_items.push_back(world.add(item));
    result.loose_length += pick->first_len + pick->second_len;
    return true;
}

bool join_kelvin_tier1_ends(World& world, SearchSetup& spine_setup, const SearchSetup& own_base, int first, int second,
                            const KelvinEnds& ends, const std::vector<PairLeg>& legs, const SpineEnds& se,
                            double spine_length, std::size_t mark, PairResult& result,
                            std::size_t& total_opened, std::string& last_why, bool& should_continue) {
    result.first_trunk = result.first_items;
    result.second_trunk = result.second_items;
    std::string stuck;
    if (!join_sense_end(world, own_base, first, second, ends, ends.near_first, se.first_start, se.first_start_next,
                        ends.near_second, se.second_start, se.second_start_next, legs.front().layer, result, total_opened, stuck)) {
        world.rollback(mark);
        last_why = "no Kelvin breakout from " + stuck;
        spine_setup.spurned.push_back(legs.front().points.front());
        should_continue = true;
        return false;
    }
    if (!join_sense_end(world, own_base, first, second, ends, ends.far_first, se.first_end, se.first_end_prev,
                        ends.far_second, se.second_end, se.second_end_prev, legs.back().layer, result, total_opened, stuck)) {
        world.rollback(mark);
        last_why = "no Kelvin breakout from " + stuck;
        spine_setup.spurned.push_back(legs.back().points.back());
        should_continue = true;
        return false;
    }
    result.first_length = group_copper_length(world, result.first_items);
    result.second_length = group_copper_length(world, result.second_items);
    result.coupled = true;
    result.coupled_length = spine_length;
    result.skew_before = std::abs(result.first_length - result.second_length);
    return true;
}

bool try_kelvin_tier1_attempt(World& world, SearchSetup& spine_setup, const SearchSetup& own_base, int first, int second,
                              const KelvinEnds& ends, const PairShape& use_shape, const PairTips& tips, Nm track_w,
                              Nm track_r, Nm gap, Nm apart_by, Nm reach, const std::vector<std::size_t>& use_near,
                              const std::vector<std::size_t>& use_far, bool can_retry, PairResult& result,
                              std::size_t& total_opened, std::string& last_why, bool& should_continue) {
    should_continue = false;
    result = {};
    const PairGate empty_gate{};
    const SearchResult spine = find_spine(world, spine_setup, first, use_shape, use_near, use_far, tips, empty_gate, empty_gate, reach);
    total_opened += spine.opened;
    result.opened = total_opened;
    if (!spine.path || spine.path->items.empty()) {
        last_why = spine.exhausted ? "search budget spent on Kelvin sense spine" : "no room for Kelvin sense spine";
        return false;
    }
    std::vector<PairLeg> legs;
    if (!extract_pair_legs(*spine.path, false, legs)) {
        last_why = "Kelvin sense spine leg is too short to lay";
        return false;
    }
    const std::vector<double> signs = compute_pair_leg_signs(legs, tips, false);
    const std::vector<Point>& opening = legs.front().points;
    const std::vector<Point>& closing = legs.back().points;
    const double start_side = side_of(unit(opening[0], opening[1]), tips.near_first, tips.near_second);
    const double end_side = side_of(unit(closing[closing.size() - 2], closing.back()), tips.far_first, tips.far_second);
    if (start_side == 0.0 || end_side == 0.0 || (signs.back() > 0.0) != (end_side > 0.0)) {
        last_why = "Kelvin sense pair would cross itself at its far pads";
        spine_setup.spurned.push_back(closing.back());
        should_continue = true;
        return false;
    }
    const std::size_t mark = world.mark();
    SpineEnds se;
    std::optional<Point> failed_hub;
    std::string spine_why;
    if (!lay_sense_spine(world, spine_setup, first, second, ends, legs, signs, track_w, track_r, gap, apart_by, result, se, failed_hub, spine_why)) {
        world.rollback(mark);
        last_why = spine_why;
        if (can_retry) {
            spine_setup.spurned.push_back(failed_hub ? *failed_hub : (legs.size() > 1 ? legs.front().points.back() : opening.front()));
            should_continue = true;
        }
        return false;
    }
    return join_kelvin_tier1_ends(world, spine_setup, own_base, first, second, ends, legs, se, spine.path->length, mark,
                                  result, total_opened, last_why, should_continue);
}

}

bool off_plane_blocked(const World& world, const Item& item) {
    if (item.kind != ItemKind::via) return false;
    const Board& board = world.board();
    const Nm via_clear = board.rules.classes[board.nets[static_cast<std::size_t>(item.net)].net_class].clearance;
    for (std::size_t on = item.first; on <= item.last; ++on)
        if (board.rules.layers[on].meets(item.net, item.shape.core[0], item.shape.radius + via_clear, world.plane(on))) return true;
    return false;
}

bool run_kelvin_tier1(World& world, const SearchSetup& setup, int first, int second, const KelvinEnds& ends,
                      const PairShape& shape, const PairTips& tips, Nm track_w, Nm track_r, Nm gap, Nm apart_by,
                      Nm reach, bool surface_only, const std::vector<std::size_t>& use_near,
                      const std::vector<std::size_t>& use_far, PairResult& result,
                      std::size_t& total_opened, std::string& last_why) {
    if (use_near.empty() || use_far.empty()) return false;
    PairShape use_shape = shape;
    if (surface_only) use_shape.via_half = 0;
    SearchSetup spine_setup = setup;
    spine_setup.guide = nullptr;
    spine_setup.off_plane = true;
    spine_setup.surface = surface_only;
    spine_setup.sense = ends.first_owner;
    spine_setup.strict_dam = true;
    spine_setup.lanes.erase(std::remove_if(spine_setup.lanes.begin(), spine_setup.lanes.end(),
                                           [&](const Lane& lane) { return lane.net == first || lane.net == second; }),
                            spine_setup.lanes.end());
    SearchSetup own_base = setup;
    own_base.guide = nullptr;
    own_base.off_plane = true;
    own_base.strict_dam = true;
    own_base.surface = surface_only;
    own_base.lanes.erase(std::remove_if(own_base.lanes.begin(), own_base.lanes.end(),
                                        [&](const Lane& lane) { return lane.net == first || lane.net == second; }),
                         own_base.lanes.end());
    const std::size_t max_tries = static_cast<std::size_t>(constants::spine_retries.value);
    for (std::size_t attempt = 0; attempt < max_tries; ++attempt) {
        bool should_continue = false;
        if (try_kelvin_tier1_attempt(world, spine_setup, own_base, first, second, ends, use_shape, tips, track_w, track_r,
                                     gap, apart_by, reach, use_near, use_far, attempt + 1 < max_tries, result,
                                     total_opened, last_why, should_continue))
            return true;
        if (!should_continue) return false;
    }
    return false;
}

}
