#include "route_pair_internal.hpp"

namespace schgen::route::pair_detail {
namespace {

bool extract_leg1_polyline(const Path& path, Nm track_r, std::size_t& leg1_layer, Nm& max_r1, std::vector<Point>& poly) {
    bool single_layer = true;
    bool have_layer = false;
    max_r1 = track_r;
    poly.clear();
    for (const Item& item : path.items) {
        if (item.kind != ItemKind::track || item.first != item.last || item.shape.count < 2) {
            single_layer = false;
            break;
        }
        if (!have_layer) {
            leg1_layer = item.first;
            have_layer = true;
        } else if (item.first != leg1_layer) {
            single_layer = false;
            break;
        }
        max_r1 = std::max(max_r1, item.shape.radius);
        const Point p0 = item.shape.core[0], p1 = item.shape.core[1];
        if (p0 == p1) continue;
        if (poly.empty()) {
            poly.push_back(p0);
            poly.push_back(p1);
            continue;
        }
        Point next = p1;
        if (p0 != poly.back()) {
            if (p1 == poly.back()) next = p0;
            else {
                single_layer = false;
                break;
            }
        }
        if (next == poly.back()) continue;
        if (poly.size() > 1) {
            const Point before = poly[poly.size() - 2], last = poly.back();
            const Nm turn = (last.x - before.x) * (next.y - last.y) - (last.y - before.y) * (next.x - last.x);
            const Nm ahead = (last.x - before.x) * (next.x - last.x) + (last.y - before.y) * (next.y - last.y);
            if (turn == 0 && ahead > 0) {
                poly.back() = next;
                continue;
            }
        }
        poly.push_back(next);
    }
    return single_layer && have_layer && poly.size() >= 2;
}

bool touches_kelvin_pads(const World& world, Point pt, std::size_t on, Nm track_r, const std::vector<std::size_t>& pads) {
    const Shape probe = disc(pt, track_r);
    return std::any_of(pads.begin(), pads.end(), [&](std::size_t id) {
        const Item& pad = world.item(id);
        return pad.first <= on && on <= pad.last && touching(probe, pad.shape);
    });
}

bool join_kelvin_leg2(World& world, const SearchSetup& own2, int second, std::size_t leg1_layer, Nm track_r,
                      const std::string& second_owner, const std::vector<std::size_t>& pads, Point anchor,
                      std::vector<std::size_t>& items, double& out_len, std::size_t& out_vias, std::size_t& total_opened) {
    const Board& board = world.board();
    out_len = 0.0;
    out_vias = 0;
    if (touches_kelvin_pads(world, anchor, leg1_layer, track_r, pads)) return true;
    SearchSetup try_own = own2;
    try_own.surface = true;
    SearchResult found = find_path_to(world, try_own, second, pads, anchor, leg1_layer);
    total_opened += found.opened;
    if (!found.path) {
        try_own.surface = false;
        found = find_path_to(world, try_own, second, pads, anchor, leg1_layer);
        total_opened += found.opened;
    }
    if (!found.path || found.path->length > 2.0 * constants::breakout_reach.value) return false;
    for (Item item : found.path->items) {
        item.sense = true;
        item.owner = second_owner;
        if (!within(item.shape, board.outline, board.rules.edge_clearance)) return false;
        if (item.kind == ItemKind::track && crosses_split(board, item)) return false;
        if (item.kind == ItemKind::via && (!world.pours_admit(item) || off_plane_blocked(world, item))) return false;
        if (world.conflict(item)) return false;
        if (item.kind == ItemKind::via) ++out_vias;
        items.push_back(world.add(item));
    }
    out_len = found.path->length;
    return true;
}

bool try_offset_trim_side(World& world, const SearchSetup& setup, const SearchSetup& own2, int second,
                          const KelvinEnds& ends, std::size_t leg1_layer, Nm track_r, const std::vector<std::size_t>& leg1_items,
                          const std::vector<Point>& full_off, PairResult& result, std::size_t& total_opened) {
    const Board& board = world.board();
    const std::size_t max_trims = static_cast<std::size_t>(constants::kelvin_offset_trim_steps.value);
    for (std::size_t total_trim = 0; total_trim <= 2 * max_trims; ++total_trim) {
        const std::size_t s_limit = std::min(total_trim, max_trims);
        for (std::size_t s_trim = 0; s_trim <= s_limit; ++s_trim) {
            const std::size_t e_trim = total_trim - s_trim;
            if (e_trim > max_trims) continue;
            const std::vector<Point> trimmed = trim_polyline(full_off, static_cast<double>(s_trim * static_cast<std::size_t>(setup.pitch)),
                                                             static_cast<double>(e_trim * static_cast<std::size_t>(setup.pitch)));
            if (trimmed.size() < 2) continue;
            const std::size_t off_mark = world.mark();
            std::vector<std::size_t> leg2_items;
            double off_len = 0.0;
            bool ok = true;
            for (std::size_t i = 0; i + 1 < trimmed.size(); ++i) {
                if (trimmed[i] == trimmed[i + 1]) continue;
                Item seg{ItemKind::track, second, leg1_layer, leg1_layer, capsule(trimmed[i], trimmed[i + 1], track_r), 0, ends.second_owner, 0, true};
                if (!within(seg.shape, board.outline, board.rules.edge_clearance) || crosses_split(board, seg) || world.conflict(seg)) {
                    ok = false;
                    break;
                }
                leg2_items.push_back(world.add(seg));
                off_len += length_of(trimmed[i], trimmed[i + 1]);
            }
            if (!ok || leg2_items.empty()) {
                world.rollback(off_mark);
                continue;
            }
            const std::vector<std::size_t> leg2_trunk = leg2_items;
            double near_len = 0.0, far_len = 0.0;
            std::size_t near_vias = 0, far_vias = 0;
            if (join_kelvin_leg2(world, own2, second, leg1_layer, track_r, ends.second_owner, ends.near_second, trimmed.front(), leg2_items, near_len, near_vias, total_opened) &&
                join_kelvin_leg2(world, own2, second, leg1_layer, track_r, ends.second_owner, ends.far_second, trimmed.back(), leg2_items, far_len, far_vias, total_opened)) {
                result.coupled = true;
                result.first_trunk = leg1_items;
                result.second_trunk = leg2_trunk;
                result.first_items = leg1_items;
                result.second_items = std::move(leg2_items);
                result.first_length = group_copper_length(world, result.first_items);
                result.second_length = group_copper_length(world, result.second_items);
                result.coupled_length = off_len;
                result.loose_length = near_len + far_len;
                result.vias = near_vias + far_vias;
                result.opened = total_opened;
                result.skew_before = std::abs(result.first_length - result.second_length);
                return true;
            }
            world.rollback(off_mark);
        }
    }
    return false;
}

bool find_and_lay_leg1(World& world, const SearchSetup& setup, int first, int second, const KelvinEnds& ends,
                       const PairTips& tips, Nm track_r, const std::vector<std::size_t>& shared_outer,
                       std::size_t tier2_mark, std::size_t& leg1_layer, Nm& max_r1, std::vector<Point>& poly,
                       std::vector<std::size_t>& leg1_items, PairResult& result, std::size_t& total_opened,
                       const std::string& last_why) {
    const Board& board = world.board();
    SearchSetup leg1_setup = setup;
    leg1_setup.guide = nullptr;
    leg1_setup.off_plane = true;
    leg1_setup.sense = ends.first_owner;
    leg1_setup.strict_dam = true;
    leg1_setup.lanes.erase(std::remove_if(leg1_setup.lanes.begin(), leg1_setup.lanes.end(),
                                          [&](const Lane& lane) { return lane.net == first || lane.net == second; }),
                           leg1_setup.lanes.end());
    SearchResult leg1_found;
    if (!shared_outer.empty()) {
        leg1_setup.surface = true;
        leg1_found = find_path(world, leg1_setup, first, ends.near_first, ends.far_first);
        total_opened += leg1_found.opened;
    }
    if (!leg1_found.path) {
        leg1_setup.surface = false;
        leg1_found = find_path(world, leg1_setup, first, ends.near_first, ends.far_first);
        total_opened += leg1_found.opened;
    }
    if (!leg1_found.path || leg1_found.path->items.empty()) {
        world.rollback(tier2_mark);
        result.opened = total_opened;
        result.why = last_why.empty() ? "Kelvin Tier 2 Leg 1 path not found" : last_why;
        return false;
    }
    if (!extract_leg1_polyline(*leg1_found.path, track_r, leg1_layer, max_r1, poly) || !board.routable(second, leg1_layer)) {
        world.rollback(tier2_mark);
        result.opened = total_opened;
        result.why = last_why.empty() ? "Kelvin Tier 2 Leg 1 is not a single-layer polyline" : last_why;
        return false;
    }
    if (length_of(poly.front(), tips.near_first) > length_of(poly.back(), tips.near_first)) std::reverse(poly.begin(), poly.end());
    for (Item item : leg1_found.path->items) {
        item.sense = true;
        item.owner = ends.first_owner;
        if (!within(item.shape, board.outline, board.rules.edge_clearance) || (item.kind == ItemKind::track && crosses_split(board, item)) || world.conflict(item)) {
            world.rollback(tier2_mark);
            result.opened = total_opened;
            result.why = "Kelvin Tier 2 Leg 1 copper conflicted";
            return false;
        }
        leg1_items.push_back(world.add(item));
    }
    return true;
}

}

bool run_kelvin_tier2(World& world, const SearchSetup& setup, int first, int second, const KelvinEnds& ends,
                      const PairTips& tips, Nm track_w, Nm track_r, Nm gap,
                      const std::vector<std::size_t>& shared_outer, PairResult& result,
                      std::size_t& total_opened, std::string& last_why) {
    result = {};
    const std::size_t tier2_mark = world.mark();
    std::size_t leg1_layer = 0;
    Nm max_r1 = track_r;
    std::vector<Point> poly;
    std::vector<std::size_t> leg1_items;
    if (!find_and_lay_leg1(world, setup, first, second, ends, tips, track_r, shared_outer, tier2_mark, leg1_layer, max_r1, poly, leg1_items, result, total_opened, last_why))
        return false;
    const double sep = static_cast<double>(std::max<Nm>(track_w + gap, max_r1 + track_r + gap));
    const double near_s = side_of(unit(poly[0], poly[1]), tips.near_second, poly[0]);
    const double far_s = side_of(unit(poly[poly.size() - 2], poly.back()), tips.far_second, poly.back());
    const double pref_sign = (near_s != 0.0 ? near_s : (far_s != 0.0 ? far_s : 1.0)) >= 0.0 ? 1.0 : -1.0;
    SearchSetup own2 = setup;
    own2.guide = nullptr;
    own2.off_plane = true;
    own2.sense = ends.second_owner;
    own2.strict_dam = true;
    own2.lanes.erase(std::remove_if(own2.lanes.begin(), own2.lanes.end(),
                                    [&](const Lane& lane) { return lane.net == first || lane.net == second; }),
                     own2.lanes.end());
    for (const double side : {pref_sign, -pref_sign}) {
        const std::vector<Point> full_off = safe_offset(poly, side * sep);
        if (full_off.size() < 2) continue;
        if (try_offset_trim_side(world, setup, own2, second, ends, leg1_layer, track_r, leg1_items, full_off, result, total_opened))
            return true;
    }
    world.rollback(tier2_mark);
    result = {};
    result.opened = total_opened;
    result.why = last_why.empty() ? "Kelvin Tier 2 parallel companion offset failed" : last_why;
    return false;
}

}
