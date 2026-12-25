#include "route_power_internal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <deque>
#include <limits>
#include <map>
#include <queue>
#include <set>
#include <vector>

namespace schgen::route {
namespace {

constexpr NamedConstant vip_inset_max_bloat{"vip_inset_max_bloat", 1.0e6, "nm", "policy",
    "maximum extra via-line span allowed when enforcing vip_edge_inset on a heavy-pin power drop before falling back to zero-inset placement"};
constexpr NamedConstant feed_routed_drop_trials{"feed_routed_drop_trials", 4, "sites", "policy",
    "most spaced legal multi-via pour landing lines probed with a routed outer-copper feeder search when straight and single-elbow prefixes are blocked for a heavy feed or draw pin"};
constexpr NamedConstant feed_routed_drop_budget{"feed_routed_drop_budget", 4000, "nodes", "policy",
    "per-target lattice search budget used when routing an outer-copper feeder track from a blocked heavy pin to an open multi-via pour landing line"};
constexpr NamedConstant max_drop_reach{"max_drop_reach", 15000000, "nm", "policy",
    "maximum outer-copper search reach around one heavy pin in drop_for so extreme-width rails do not blow up local drop search windows"};
constexpr NamedConstant drop_probe_mult{"drop_probe_mult", 4, "ratio", "policy",
    "multiplier on drop_trials capping total probed start sites per drop search phase even when no legal drop is found"};
constexpr NamedConstant drop_stride_ring{"drop_stride_ring", 4, "cells", "policy",
    "inner ring radius in power cells around a heavy pin scanned at full stride before applying drop_stride"};
[[maybe_unused]] constexpr std::array route_power_drops_local_registry{
    vip_inset_max_bloat, feed_routed_drop_trials, feed_routed_drop_budget, max_drop_reach, drop_probe_mult, drop_stride_ring};

}

namespace power_detail {

std::optional<PinDrop> find_opposite_face_drop(const OppFaceHandoffInput& in) {
    const std::size_t layer_count = in.board.rules.layers.size();
    if (layer_count < 2 || in.pad.first != in.pad.last) return std::nullopt;
    const std::size_t face = in.pad.first;
    if (face != 0 && face + 1 != layer_count) return std::nullopt;
    const std::size_t opp_face = face == 0 ? layer_count - 1 : 0;
    const Layer& skin = in.board.rules.layers[face];
    const Layer& opp_skin = in.board.rules.layers[opp_face];
    if (skin.copper <= 0 || opp_skin.copper <= 0 || !in.board.routable(in.net, opp_face)) return std::nullopt;
    const NetClass& entry = in.board.rules.classes[in.board.nets[static_cast<std::size_t>(in.net)].net_class];
    const ViaKind& kind = in.board.rules.vias[entry.via];
    const std::size_t needed_vias = vias_for(in.amps, kind.drill);
    if (needed_vias <= 1) return std::nullopt;
    const Nm closest = kind.drill + in.board.rules.hole_spacing;
    const Nm same_face_width = std::max(width_for(in.amps, skin.copper, false), entry.track);
    const Nm opp_width = std::max(width_for(in.amps, opp_skin.copper, false), entry.track);
    const Box box = in.pad.shape.bound();
    const Point from = centre_of(in.pad);
    const Nm pad_w = box.x1 - box.x0, pad_h = box.y1 - box.y0;
    const Nm half_w = pad_w / 2, half_h = pad_h / 2;
    const Nm pad_stub_w = std::min(same_face_width, std::max(entry.track, std::min(pad_w, pad_h)));
    const Nm sense_gap = entry.clearance + (in.board.rules.least_track + 1) / 2;
    const Nm mask_dam = static_cast<Nm>(constants::pad_mask_dam.value);
    const Nm neck_reach_nm = static_cast<Nm>(constants::neck_reach.value);
    const std::size_t trial_limit = static_cast<std::size_t>(constants::drop_trials.value);
    const auto clear_local = [&](const Item& item) {
        if (in.note_probe) in.note_probe(item.shape.bound());
        if (!schgen::route::within(item.shape, in.board.outline, in.board.rules.edge_clearance)) return false;
        if (!in.world.conflicts(item).empty()) return false;
        for (const Item& other : in.near) {
            if (other.last < item.first || item.last < other.first) continue;
            if (other.net != item.net && !apart(item.shape, other.shape, in.board.rules.between(item, other, in.board.nets))) return false;
            if (item.drill > 0 && other.drill > 0 &&
                !apart(disc(drill_center(item), item.drill / 2), disc(drill_center(other), other.drill / 2), in.board.rules.hole_spacing))
                return false;
        }
        return true;
    };
    const std::size_t sq_cols = static_cast<std::size_t>(std::ceil(std::sqrt(static_cast<double>(needed_vias))));
    const std::size_t sq_rows = (needed_vias + sq_cols - 1) / sq_cols;
    std::vector<std::pair<std::size_t, std::size_t>> shapes{{sq_cols, sq_rows}};
    if (sq_rows != sq_cols) shapes.emplace_back(sq_rows, sq_cols);
    if (static_cast<Nm>(needed_vias - 1) * closest <= 2 * neck_reach_nm) {
        const std::pair<std::size_t, std::size_t> horiz{needed_vias, 1}, vert{1, needed_vias};
        if (std::find(shapes.begin(), shapes.end(), horiz) == shapes.end()) shapes.push_back(horiz);
        if (std::find(shapes.begin(), shapes.end(), vert) == shapes.end()) shapes.push_back(vert);
    }
    struct GangCandidate {
        Nm away = 0;
        Point gang_hub{};
        std::vector<Point> gang_vias;
        std::vector<std::pair<Point, Point>> pad_stubs;
        std::vector<Point> opp_spokes;
    };
    std::vector<GangCandidate> gangs;
    const Nm fine_step = std::max<Nm>(1, std::min(in.step_cell, static_cast<Nm>(constants::current_cell.value)));
    const Nm out_off = kind.pad / 2 + mask_dam;
    const Nm opp_rad = opp_width / 2;
    const std::array pad_corners{Point{box.x0, box.y0}, Point{box.x1, box.y0}, Point{box.x1, box.y1}, Point{box.x0, box.y1}};
    for (const auto& [cols, rows] : shapes) {
        const Nm gw = static_cast<Nm>(cols - 1) * closest;
        const Nm gh = static_cast<Nm>(rows - 1) * closest;
        std::vector<std::pair<Nm, Point>> centers;
        const std::array priority_centers{
            from,
            Point{box.x1 + out_off + gw / 2, from.y},
            Point{box.x0 - out_off - gw / 2, from.y},
            Point{from.x, box.y1 + out_off + gh / 2},
            Point{from.x, box.y0 - out_off - gh / 2},
        };
        for (const Point gc : priority_centers) {
            const Nm d = apart_from(gc, box);
            if (d <= neck_reach_nm) centers.emplace_back(d, gc);
        }
        for (Nm dy = -half_h - neck_reach_nm; dy <= half_h + neck_reach_nm; dy += in.step_cell > 0 ? in.step_cell : fine_step) {
            for (Nm dx = -half_w - neck_reach_nm; dx <= half_w + neck_reach_nm; dx += in.step_cell > 0 ? in.step_cell : fine_step) {
                const Point gc{from.x + dx, from.y + dy};
                const Nm d = apart_from(gc, box);
                if (d <= neck_reach_nm) centers.emplace_back(d, gc);
            }
        }
        std::stable_sort(centers.begin(), centers.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        std::vector<Point> tried_centers;
        for (const auto& center_entry : centers) {
            const Point gc = center_entry.second;
            if (tried_centers.size() >= trial_limit) break;
            if (std::any_of(tried_centers.begin(), tried_centers.end(), [&](Point done) { return spacing(done, gc) < fine_step; })) continue;
            const Nm x0 = gc.x - gw / 2, y0 = gc.y - gh / 2;
            std::vector<Point> gang_vias;
            gang_vias.reserve(needed_vias);
            bool vias_ok = true;
            __int128 sum_x = 0, sum_y = 0;
            for (std::size_t r = 0; r < rows && gang_vias.size() < needed_vias && vias_ok; ++r) {
                for (std::size_t c = 0; c < cols && gang_vias.size() < needed_vias; ++c) {
                    const Point pt{x0 + static_cast<Nm>(c) * closest, y0 + static_cast<Nm>(r) * closest};
                    if (!within_neck_box(box, pt) || !in.spot_ok(pt, in.vip_inset) || !in.gang_pour_ok(pt) ||
                        std::any_of(in.used_drills.begin(), in.used_drills.end(), [&](Point prev) { return spacing(pt, prev) < closest; })) {
                        vias_ok = false;
                        break;
                    }
                    gang_vias.push_back(pt);
                    sum_x += pt.x;
                    sum_y += pt.y;
                }
            }
            if (!vias_ok || gang_vias.size() != needed_vias) continue;
            const Point gang_hub{static_cast<Nm>(sum_x / static_cast<__int128>(needed_vias)), static_cast<Nm>(sum_y / static_cast<__int128>(needed_vias))};
            Point pad_anchor = from;
            if (in.tapped) {
                const Nm dx = gang_hub.x - from.x, dy = gang_hub.y - from.y;
                if (std::abs(dx) > std::abs(dy)) pad_anchor = {dx > 0 ? box.x1 : box.x0, from.y};
                else if (std::abs(dy) > std::abs(dx)) pad_anchor = {from.x, dy > 0 ? box.y1 : box.y0};
                else {
                    const Nm shift = std::min(half_w, half_h);
                    pad_anchor = {from.x + (dx >= 0 ? shift : -shift), from.y + (dy >= 0 ? shift : -shift)};
                }
            }
            std::vector<std::pair<Point, Point>> pad_stubs;
            std::vector<Item> stub_items;
            bool stubs_ok = true;
            for (const Point vp : gang_vias) {
                if (vp == pad_anchor || contains_disc(in.pad.shape, vp, kind.drill / 2)) continue;
                Item stub{ItemKind::track, in.net, face, face, capsule(pad_anchor, vp, (pad_stub_w + 1) / 2), 0, planned_drop, 0};
                if (!clear_local(stub)) {
                    stubs_ok = false;
                    break;
                }
                pad_stubs.emplace_back(pad_anchor, vp);
                stub_items.push_back(std::move(stub));
            }
            if (!stubs_ok) continue;
            if (in.tapped && !stub_items.empty()) {
                const bool sense_open = std::any_of(pad_corners.begin(), pad_corners.end(), [&](Point corner) {
                    return std::all_of(stub_items.begin(), stub_items.end(), [&](const Item& seg) { return apart(seg.shape, disc(corner, 0), sense_gap); });
                });
                if (!sense_open) continue;
            }
            std::vector<Point> opp_spokes;
            bool spokes_ok = true;
            for (const Point vp : gang_vias) {
                const Nm dx = vp.x - gang_hub.x, dy = vp.y - gang_hub.y;
                if (static_cast<__int128>(dx) * dx + static_cast<__int128>(dy) * dy <= static_cast<__int128>(opp_rad) * opp_rad) continue;
                Item spoke{ItemKind::track, in.net, opp_face, opp_face, capsule(gang_hub, vp, (opp_width + 1) / 2), 0, planned_drop, 0};
                if (!clear_local(spoke)) {
                    spokes_ok = false;
                    break;
                }
                opp_spokes.push_back(vp);
            }
            if (!spokes_ok) continue;
            tried_centers.push_back(gc);
            gangs.push_back({apart_from(gang_hub, box), gang_hub, std::move(gang_vias), std::move(pad_stubs), std::move(opp_spokes)});
        }
    }
    if (gangs.empty()) return std::nullopt;
    std::stable_sort(gangs.begin(), gangs.end(), [](const GangCandidate& a, const GangCandidate& b) { return a.away < b.away; });
    const std::array cardinal_dirs{std::pair<int, int>{1, 0}, std::pair<int, int>{-1, 0}, std::pair<int, int>{0, 1}, std::pair<int, int>{0, -1}};
    const std::array diagonal_dirs{std::pair<int, int>{1, 1}, std::pair<int, int>{1, -1}, std::pair<int, int>{-1, 1}, std::pair<int, int>{-1, -1}};
    const Nm step_cell = std::max<Nm>(1, in.step_cell);
    const Nm widest = needed_vias > 1 ? std::max(closest, in.needs / static_cast<Nm>(needed_vias - 1)) : closest;
    const std::size_t steps = widest > closest ? static_cast<std::size_t>((widest - closest) / step_cell) : 0;
    const Nm max_ray = in.reach + std::max(pad_w, pad_h);
    const std::size_t max_gangs = std::min(gangs.size(), trial_limit);
    const std::size_t probe_limit = trial_limit * static_cast<std::size_t>(drop_probe_mult.value);
    std::optional<PinDrop> best;
    std::size_t best_hits = 0;
    Nm best_away = std::numeric_limits<Nm>::max();
    for (std::size_t g_idx = 0; g_idx < max_gangs; ++g_idx) {
        const GangCandidate& cand = gangs[g_idx];
        const auto spread_spot_ok = [&](Point spot) {
            if (!in.spot_ok(spot, in.vip_inset) || !in.spread_pour_ok(spot)) return false;
            if (std::any_of(cand.gang_vias.begin(), cand.gang_vias.end(), [&](Point g) { return spacing(spot, g) < closest; })) return false;
            if (std::any_of(in.used_drills.begin(), in.used_drills.end(), [&](Point prev) { return spacing(spot, prev) < closest; })) return false;
            return true;
        };
        const auto eval_opp = [&](Point start, Nm step_x, Nm step_y, const std::vector<Point>& prefix, std::size_t& out_hits) -> std::optional<PinDrop> {
            std::vector<Point> spread_vias;
            spread_vias.reserve(needed_vias);
            for (std::size_t step = 0; step < needed_vias; ++step) {
                const Point spot{start.x + static_cast<Nm>(step) * step_x, start.y + static_cast<Nm>(step) * step_y};
                if (!spread_spot_ok(spot)) return std::nullopt;
                spread_vias.push_back(spot);
            }
            std::vector<Point> raw = prefix;
            raw.push_back(spread_vias.back());
            const std::vector<Point> simplified = simplify_path(raw);
            if (simplified.size() < 2) return std::nullopt;
            for (std::size_t idx = 0; idx + 1 < simplified.size(); ++idx) {
                Item seg{ItemKind::track, in.net, opp_face, opp_face, capsule(simplified[idx], simplified[idx + 1], (opp_width + 1) / 2), 0, planned_drop, 0};
                if (!clear_local(seg)) return std::nullopt;
            }
            std::vector<Point> all_vias = cand.gang_vias;
            all_vias.insert(all_vias.end(), spread_vias.begin(), spread_vias.end());
            const Nm has = in.measure_vias(all_vias, spread_vias.front());
            if (has < 0) return std::nullopt;
            out_hits = in.overlap_hits ? in.overlap_hits(all_vias) : 0;
            std::vector<Point> full_path;
            std::vector<Nm> full_widths;
            if (!cand.opp_spokes.empty()) {
                full_path.push_back(cand.opp_spokes.front());
                full_path.push_back(cand.gang_hub);
                full_widths.push_back(opp_width);
                for (std::size_t s_idx = 1; s_idx < cand.opp_spokes.size(); ++s_idx) {
                    full_path.push_back(cand.opp_spokes[s_idx]);
                    full_widths.push_back(opp_width);
                    full_path.push_back(cand.gang_hub);
                    full_widths.push_back(opp_width);
                }
                full_path.insert(full_path.end(), simplified.begin() + 1, simplified.end());
            } else {
                full_path = simplified;
            }
            full_widths.insert(full_widths.end(), simplified.size() - 1, opp_width);
            return PinDrop{in.net, in.pad.owner, opp_face, cand.gang_hub, opp_width, in.needs, has, std::move(all_vias), std::move(full_path), std::move(full_widths), face, cand.pad_stubs, pad_stub_w};
        };
        const auto search_opp_spread = [&](const auto& make_at, Nm away, bool& legal_found) {
            for (std::size_t spread = steps + 1; spread-- > 0;) {
                std::size_t hits = 0;
                const std::optional<PinDrop> line = make_at(closest + static_cast<Nm>(spread) * step_cell, hits);
                if (!line) continue;
                legal_found = true;
                if (line->has < in.needs) break;
                std::size_t low = 0, high = spread;
                std::optional<PinDrop> kept = line;
                std::size_t kept_hits = hits;
                while (low < high) {
                    const std::size_t mid = low + (high - low) / 2;
                    std::size_t mid_hits = 0;
                    const std::optional<PinDrop> closer = make_at(closest + static_cast<Nm>(mid) * step_cell, mid_hits);
                    if (closer && closer->has >= in.needs) {
                        kept = closer;
                        kept_hits = mid_hits;
                        high = mid;
                    } else {
                        low = mid + 1;
                    }
                }
                if (!best || kept_hits > best_hits || (kept_hits == best_hits && away < best_away)) {
                    best = std::move(kept);
                    best_hits = kept_hits;
                    best_away = away;
                }
                return true;
            }
            return false;
        };
        for (const bool diagonal : {false, true}) {
            const auto& dirs = diagonal ? diagonal_dirs : cardinal_dirs;
            struct RaySpot {
                Nm away = 0;
                Point start;
                int ux = 0, uy = 0;
            };
            std::vector<RaySpot> ray_spots;
            for (const auto& [ux, uy] : dirs) {
                for (Nm dist = step_cell; dist <= max_ray; dist += step_cell) {
                    const Nm delta = diagonal ? static_cast<Nm>(std::llround(static_cast<double>(dist) * constants::diagonal_share.value)) : dist;
                    const Point start{cand.gang_hub.x + static_cast<Nm>(ux) * delta, cand.gang_hub.y + static_cast<Nm>(uy) * delta};
                    const Nm away = apart_from(start, box);
                    if (away > in.reach) break;
                    if (!in.spread_pour_ok(start)) continue;
                    ray_spots.push_back({away, start, ux, uy});
                }
            }
            std::stable_sort(ray_spots.begin(), ray_spots.end(), [](const RaySpot& a, const RaySpot& b) { return a.away < b.away; });
            std::vector<Point> tried_starts;
            std::size_t probed_starts = 0;
            for (const RaySpot& spot : ray_spots) {
                if (tried_starts.size() >= trial_limit || probed_starts >= probe_limit) break;
                if (std::any_of(tried_starts.begin(), tried_starts.end(), [&](Point done) { return spacing(done, spot.start) < kind.pad; })) continue;
                if (!spread_spot_ok(spot.start)) continue;
                ++probed_starts;
                bool legal_found = false;
                const std::vector<Point> prefix{cand.gang_hub, spot.start};
                const bool found = search_opp_spread(
                    [&](Nm pitch, std::size_t& hits) {
                        const auto [step_x, step_y] = octilinear_step(spot.ux, spot.uy, pitch);
                        return eval_opp(spot.start, step_x, step_y, prefix, hits);
                    },
                    spot.away, legal_found);
                if (found && !in.overlap_hits) return best;
                if (legal_found) tried_starts.push_back(spot.start);
            }
        }
        if (best) return best;
        const std::int64_t stride = static_cast<std::int64_t>(constants::drop_stride.value);
        const Nm stride_ring = static_cast<Nm>(drop_stride_ring.value) * step_cell;
        std::vector<std::pair<Nm, Point>> grid_spots;
        std::int64_t ry = 0;
        for (Nm y = cand.gang_hub.y - max_ray; y <= cand.gang_hub.y + max_ray; y += step_cell, ++ry) {
            std::int64_t rx = 0;
            for (Nm x = cand.gang_hub.x - max_ray; x <= cand.gang_hub.x + max_ray; x += step_cell, ++rx) {
                const Point pt{x, y};
                const Nm away = apart_from(pt, box);
                if (away > in.reach) continue;
                if (away > stride_ring && (ry % stride != 0 || rx % stride != 0)) continue;
                if (!in.spread_pour_ok(pt)) continue;
                grid_spots.emplace_back(away, pt);
            }
        }
        std::stable_sort(grid_spots.begin(), grid_spots.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        std::vector<Point> tried_starts;
        std::size_t probed_starts = 0;
        for (const auto& grid_entry : grid_spots) {
            const Nm away = grid_entry.first;
            const Point start = grid_entry.second;
            if (tried_starts.size() >= trial_limit || probed_starts >= probe_limit) break;
            if (std::any_of(tried_starts.begin(), tried_starts.end(), [&](Point done) { return spacing(done, start) < kind.pad; })) continue;
            if (!spread_spot_ok(start)) continue;
            const Nm ex = start.x - cand.gang_hub.x, ey = start.y - cand.gang_hub.y;
            if (ex == 0 && ey == 0) continue;
            ++probed_starts;
            const Nm ax = std::abs(ex), ay = std::abs(ey);
            std::vector<std::vector<Point>> prefixes;
            if (ax == 0 || ay == 0 || ax == ay) {
                prefixes.push_back({cand.gang_hub, start});
            } else {
                const Nm diag = std::min(ax, ay);
                const Nm sx = ex > 0 ? 1 : -1, sy = ey > 0 ? 1 : -1;
                prefixes.push_back({cand.gang_hub, {cand.gang_hub.x + sx * diag, cand.gang_hub.y + sy * diag}, start});
                const Point card_elbow = ax > ay ? Point{cand.gang_hub.x + sx * (ax - diag), cand.gang_hub.y} : Point{cand.gang_hub.x, cand.gang_hub.y + sy * (ay - diag)};
                prefixes.push_back({cand.gang_hub, card_elbow, start});
            }
            bool legal_found = false;
            for (const bool diagonal : {false, true}) {
                std::vector<std::pair<int, int>> ordered_dirs;
                for (const auto& d : (diagonal ? diagonal_dirs : cardinal_dirs)) ordered_dirs.push_back(d);
                std::stable_sort(ordered_dirs.begin(), ordered_dirs.end(), [&](const auto& a, const auto& b) {
                    return static_cast<__int128>(a.first) * ex + static_cast<__int128>(a.second) * ey >
                           static_cast<__int128>(b.first) * ex + static_cast<__int128>(b.second) * ey;
                });
                for (const auto& dir : ordered_dirs) {
                    for (const std::vector<Point>& prefix : prefixes) {
                        const bool found = search_opp_spread(
                            [&](Nm pitch, std::size_t& hits) {
                                const auto [step_x, step_y] = octilinear_step(dir.first, dir.second, pitch);
                                return eval_opp(start, step_x, step_y, prefix, hits);
                            },
                            away, legal_found);
                        if (found && !in.overlap_hits) return best;
                        if (found) break;
                    }
                }
            }
            if (legal_found) tried_starts.push_back(start);
        }
        if (best) return best;
    }
    return best;
}

bool Planner::clear_of(const Item& item, const std::vector<Item>& near) const {
    for (const Item& other : near) {
        if (other.last < item.first || item.last < other.first) continue;
        if (other.net != item.net && !apart(item.shape, other.shape, board_.rules.between(item, other, board_.nets))) return false;
        if (item.drill > 0 && other.drill > 0 && !apart(disc(drill_center(item), item.drill / 2), disc(drill_center(other), other.drill / 2), board_.rules.hole_spacing)) return false;
    }
    return true;
}

std::vector<char> Planner::self_mask(const std::vector<int>& owner, int self, std::int64_t first_row, std::int64_t last_row, std::int64_t first_column, std::int64_t last_column) const {
    std::vector<char> mask;
    for (std::int64_t row = first_row; row <= last_row; ++row)
        for (std::int64_t column = first_column; column <= last_column; ++column) mask.push_back(owner[grid_.index(column, row)] == self ? char{1} : char{0});
    return mask;
}

std::vector<char> Planner::picture_slice(const IslandPicture& picture, const PictureRecord& record) {
    std::vector<char> slice;
    for (Nm row = record.first_row; row <= record.last_row; ++row)
        for (Nm column = record.first_column; column <= record.last_column; ++column)
            slice.push_back(picture.copper[static_cast<std::size_t>(row * picture.columns + column)]);
    return slice;
}

void Planner::note_measure(DropTrace& trace, const Islands& islands, const std::vector<std::size_t>& under, Point first, const Box& window) {
    MeasureRecord record{first, window, under.empty(), 0};
    if (!under.empty()) {
        const std::size_t island = under.front();
        const IslandPicture& picture = islands.picture(island);
        std::size_t slot = trace.pictures.size();
        for (std::size_t at = 0; at < trace.pictures.size(); ++at)
            if (trace.pictures[at].island == island) slot = at;
        if (slot == trace.pictures.size()) {
            PictureRecord fresh;
            fresh.origin = picture.origin;
            fresh.step = picture.step;
            fresh.columns = picture.columns;
            fresh.rows = picture.rows;
            fresh.island = island;
            trace.pictures.push_back(std::move(fresh));
        }
        PictureRecord& kept = trace.pictures[slot];
        const Nm first_column = std::max<Nm>(0, coarse_floor(window.x0, picture.origin.x, picture.step) - 1);
        const Nm last_column = std::min<Nm>(picture.columns - 1, coarse_floor(window.x1, picture.origin.x, picture.step) + 1);
        const Nm first_row = std::max<Nm>(0, coarse_floor(window.y0, picture.origin.y, picture.step) - 1);
        const Nm last_row = std::min<Nm>(picture.rows - 1, coarse_floor(window.y1, picture.origin.y, picture.step) + 1);
        if (first_column <= last_column && first_row <= last_row) {
            const bool empty = kept.last_column < kept.first_column || kept.last_row < kept.first_row;
            kept.first_column = empty ? first_column : std::min(kept.first_column, first_column);
            kept.last_column = empty ? last_column : std::max(kept.last_column, last_column);
            kept.first_row = empty ? first_row : std::min(kept.first_row, first_row);
            kept.last_row = empty ? last_row : std::max(kept.last_row, last_row);
        }
        record.picture = slot;
    }
    trace.measures.push_back(record);
}

std::vector<PinDrop> Planner::nearby_drops(const std::optional<Box>& probes, const std::vector<PinDrop>& chosen) const {
    std::vector<PinDrop> out;
    if (!probes) return out;
    const Nm grow = gap_bound_ + 1;
    const Box reach{probes->x0 - grow, probes->y0 - grow, probes->x1 + grow, probes->y1 + grow};
    for (const PinDrop& drop : chosen) {
        const std::vector<Item> items = drop_items(board_, {drop});
        if (std::any_of(items.begin(), items.end(), [&](const Item& item) {
                const Box bound = item.shape.bound();
                return bound.x0 <= reach.x1 && reach.x0 <= bound.x1 && bound.y0 <= reach.y1 && reach.y0 <= bound.y1;
            }))
            out.push_back(drop);
    }
    return out;
}

bool Planner::trace_holds(const DropTrace& trace, const PourLoad& load, const std::vector<int>& owner, const Layer& on, const PlaneGrid& grid, const Islands& islands,
                 const std::vector<PinDrop>& chosen) const {
    const int self = static_cast<int>(rail_of_.at(load.net));
    if (self_mask(owner, self, trace.first_row, trace.last_row, trace.first_column, trace.last_column) != trace.mask) return false;
    const Nm margin = landing_margin(load.net);
    for (const auto& [spot, held] : trace.holds)
        if (on.holds(load.net, Point{spot.first, spot.second}, margin, &grid) != (held != 0)) return false;
    const std::vector<PinDrop> nearby = nearby_drops(trace.probes, chosen);
    if (nearby.size() != trace.nearby.size()) return false;
    for (std::size_t at = 0; at < nearby.size(); ++at)
        if (!same_drop(nearby[at], trace.nearby[at])) return false;
    std::vector<std::pair<std::size_t, std::size_t>> checked;
    for (const MeasureRecord& record : trace.measures) {
        const std::vector<std::size_t> under = islands.under(via(board_, load.net, record.first));
        if (under.empty() != record.bare) return false;
        if (under.empty()) continue;
        const PictureRecord& kept = trace.pictures[record.picture];
        const IslandPicture& picture = islands.picture(under.front());
        if (picture.origin != kept.origin || picture.step != kept.step || picture.columns != kept.columns || picture.rows != kept.rows) return false;
        const std::pair<std::size_t, std::size_t> key{record.picture, under.front()};
        if (std::find(checked.begin(), checked.end(), key) != checked.end()) continue;
        if (picture_slice(picture, kept) != kept.copper) return false;
        checked.push_back(key);
    }
    return true;
}

std::optional<PinDrop> Planner::cached_drop_for(std::size_t index, const PourLoad& load, const std::vector<int>& owner, const Layer& on, const PlaneGrid& grid, const Islands& islands,
                                       const std::vector<PinDrop>& chosen, std::deque<Item>& made) const {
    std::vector<DropMemo>& memos = drop_memo_[index];
    for (const DropMemo& memo : memos)
        if (memo.amps == load.amps && trace_holds(memo.trace, load, owner, on, grid, islands, chosen)) return memo.result;
    ++drop_misses_;
    DropMemo memo;
    memo.amps = load.amps;
    memo.result = drop_for(load, owner, on, grid, islands, chosen, made, &memo.trace);
    for (PictureRecord& kept : memo.trace.pictures) kept.copper = picture_slice(islands.picture(kept.island), kept);
    memo.trace.nearby = nearby_drops(memo.trace.probes, chosen);
    const std::optional<PinDrop> result = memo.result;
    memos.insert(memos.begin(), std::move(memo));
    if (memos.size() > static_cast<std::size_t>(constants::drop_memo_depth.value)) memos.pop_back();
    return result;
}

std::optional<PinDrop> Planner::drop_for(const PourLoad& load, const std::vector<int>& owner, const Layer& on, const PlaneGrid& grid, const Islands& islands, const std::vector<PinDrop>& chosen,
                                std::deque<Item>& made, DropTrace* trace) const {
    const double amps = std::abs(load.amps);
    const Nm need_reach = needs_of(load.net, amps);
    if (amps == 0 || need_reach <= rules_.least) return std::nullopt;
    std::size_t positive_feed_load_count = 0;
    for (const PourLoad& other : loads_)
        if (other.net == load.net && other.amps > 0.0) ++positive_feed_load_count;
    const bool primary_feed = amps >= constants::feed_anchor_amps.value || (load.amps > 0.0 && positive_feed_load_count == 1);
    const Nm unclipped_reach = primary_feed
                         ? std::max(need_reach, static_cast<Nm>(constants::feed_drop_reach.value))
                         : need_reach;
    const Nm reach = std::min(unclipped_reach, static_cast<Nm>(max_drop_reach.value));
    const auto pad = std::find_if(load.pads.begin(), load.pads.end(), [&](const Item* item) {
        return item->first == item->last && (item->first == 0 || item->first + 1 == board_.rules.layers.size());
    });
    if (pad == load.pads.end()) return std::nullopt;
    double opposite = 0;
    std::vector<const Item*> far;
    for (const PourLoad& other : loads_) {
        if (other.net != load.net || other.amps == 0 || (other.amps > 0) == (load.amps > 0)) continue;
        opposite += std::abs(other.amps);
        for (const Item* item : other.drills)
            if (item->first <= layer_ && layer_ <= item->last) far.push_back(item);
    }
    if (opposite == 0) return std::nullopt;
    const Nm needs = needs_of(load.net, std::min(amps, opposite));
    const std::size_t face = (*pad)->first;
    const Layer& skin = board_.rules.layers[face];
    if (skin.copper <= 0) throw RouteError("route: rail currents are stated, but not the copper thickness of " + skin.name + ", so the copper that takes a pin's current to its vias cannot be sized");
    const NetClass& entry = board_.rules.classes[board_.nets[static_cast<std::size_t>(load.net)].net_class];
    const Nm width = std::max(width_for(amps, skin.copper, false), entry.track);
    const ViaKind& kind = via_kind(load.net);
    const std::size_t count = vias_for(amps, kind.drill);
    const Nm closest = kind.drill + board_.rules.hole_spacing, depth = (needs + loss_ + 1) / 2, margin = landing_margin(load.net);
    const Nm widest = count > 1 ? std::max(closest, needs / static_cast<Nm>(count - 1)) : closest;
    const Box box = (*pad)->shape.bound();
    const Point from = centre_of(**pad);
    const bool tapped = std::any_of(board_.taps.begin(), board_.taps.end(), [&](const auto& tap) { return tap.second == (*pad)->owner; });
    const Nm sense_gap = entry.clearance + (board_.rules.least_track + 1) / 2;
    const int self = static_cast<int>(rail_of_.at(load.net));
    const std::int64_t first_column = std::max<std::int64_t>(0, (box.x0 - reach - grid_.origin.x) / grid_.cell), last_column = std::min(grid_.columns - 1, (box.x1 + reach - grid_.origin.x) / grid_.cell);
    const std::int64_t first_row = std::max<std::int64_t>(0, (box.y0 - reach - grid_.origin.y) / grid_.cell), last_row = std::min(grid_.rows - 1, (box.y1 + reach - grid_.origin.y) / grid_.cell);
    if (trace != nullptr) {
        trace->first_row = std::max<std::int64_t>(0, first_row - 1);
        trace->last_row = std::min(grid_.rows - 1, last_row + 1);
        trace->first_column = std::max<std::int64_t>(0, first_column - 1);
        trace->last_column = std::min(grid_.columns - 1, last_column + 1);
        trace->mask = self_mask(owner, self, trace->first_row, trace->last_row, trace->first_column, trace->last_column);
    }
    const auto note_probe = [&](const Box& bound) {
        if (trace != nullptr) trace->probes = trace->probes ? layout::united(*trace->probes, bound) : bound;
    };
    std::vector<std::pair<Nm, std::size_t>> cells;
    const std::int64_t stride = static_cast<std::int64_t>(constants::drop_stride.value);
    const Nm stride_ring = static_cast<Nm>(drop_stride_ring.value) * grid_.cell;
    for (std::int64_t row = first_row; row <= last_row; ++row)
        for (std::int64_t column = first_column; column <= last_column; ++column) {
            const std::size_t at = grid_.index(column, row);
            if (owner[at] != self) continue;
            const Nm away = apart_from(grid_.centre(column, row), box);
            if (away > reach) continue;
            if (away > stride_ring && ((row - first_row) % stride != 0 || (column - first_column) % stride != 0)) continue;
            cells.emplace_back(away, at);
        }
    std::stable_sort(cells.begin(), cells.end(), [](const auto& one, const auto& other) { return one.first < other.first; });
    std::vector<Item> near = drop_items(board_, chosen);
    near.insert(near.end(), site_.held.begin(), site_.held.end());
    const std::size_t steps = static_cast<std::size_t>((widest - closest) / grid_.cell);
    const std::array cardinal_dirs{std::pair<int, int>{1, 0}, std::pair<int, int>{-1, 0}, std::pair<int, int>{0, 1}, std::pair<int, int>{0, -1}};
    const std::array diagonal_dirs{std::pair<int, int>{1, 1}, std::pair<int, int>{1, -1}, std::pair<int, int>{-1, 1}, std::pair<int, int>{-1, -1}};
    std::optional<PinDrop> best;
    const std::size_t limit = static_cast<std::size_t>(constants::drop_trials.value);
    const std::size_t probe_limit = limit * static_cast<std::size_t>(drop_probe_mult.value);
    const bool fast_trial = !variant_.relief;
    const Nm half_w = (box.x1 - box.x0) / 2, half_h = (box.y1 - box.y0) / 2;
    const Nm max_ray = reach + std::max(box.x1 - box.x0, box.y1 - box.y0);
    bool inset_differed = false;
    const auto measure_vias_at = [&](Point anchor_via, const std::vector<Point>& vias) -> Nm {
        std::vector<const Item*> sources;
        Box hull{anchor_via.x, anchor_via.y, anchor_via.x, anchor_via.y};
        for (const Point spot : vias) {
            made.push_back(via(board_, load.net, spot));
            sources.push_back(&made.back());
            hull = layout::united(hull, Box{spot.x, spot.y, spot.x, spot.y});
        }
        const std::vector<std::size_t> under = islands.under(via(board_, load.net, anchor_via));
        const Nm out = kind.pad / 2 + depth;
        const Nm edge = static_cast<Nm>(constants::current_cell.value);
        const Box window{hull.x0 - out - edge, hull.y0 - out - edge, hull.x1 + out + edge, hull.y1 + out + edge};
        if (trace != nullptr) note_measure(*trace, islands, under, anchor_via, window);
        if (under.empty()) return -1;
        const Point corners[] = {{hull.x0 - out, hull.y0 - out}, {hull.x1 + out, hull.y0 - out}, {hull.x1 + out, hull.y1 + out}, {hull.x0 - out, hull.y1 + out}};
        std::vector<const Item*> sinks = far;
        for (std::size_t side = 0; side < std::size(corners); ++side) {
            made.push_back(Item{ItemKind::track, load.net, layer_, layer_, capsule(corners[side], corners[(side + 1) % std::size(corners)], 0), 0, {}, 0});
            sinks.push_back(&made.back());
        }
        return islands.width_between(under.front(), sources, sinks, needs, nullptr, &window);
    };
    const auto search_with_inset = [&](Nm vip_inset) -> std::optional<PinDrop> {
        std::map<std::pair<Nm, Nm>, char> spot_cache;
        const auto via_spot_ok = [&](Point spot) {
            const bool holds = on.holds(load.net, spot, margin, &grid);
            if (trace != nullptr) trace->holds.emplace(std::make_pair(spot.x, spot.y), holds ? char{1} : char{0});
            if (!holds) return false;
            const auto [it, fresh] = spot_cache.emplace(std::make_pair(spot.x, spot.y), char{0});
            if (!fresh) return it->second != 0;
            const Item probe = via(board_, load.net, spot);
            note_probe(probe.shape.bound());
            if (!clear_of(probe, near)) return false;
            if (!fits(load.net, spot, vip_inset)) {
                if (vip_inset > 0 && fits(load.net, spot, 0)) inset_differed = true;
                return false;
            }
            it->second = 1;
            return true;
        };
        const auto measure_vias = [&](Point start, const std::vector<Point>& vias) -> Nm {
            return measure_vias_at(vias.empty() ? start : vias.front(), vias);
        };
        const auto build_feeder_ok = [&](const std::vector<Point>& prefix, Point last_via, std::vector<Point>& path, std::vector<Nm>& widths) {
            std::vector<Point> raw = prefix;
            raw.push_back(last_via);
            const std::vector<Point> simplified = simplify_path(raw);
            std::vector<Item> feeders;
            if (!build_feeder_segments(board_, world_, load.net, face, box, width, entry.track, grid_.cell, simplified, {},
                                       [&](const Item& seg) {
                                           note_probe(seg.shape.bound());
                                           return clear_of(seg, near);
                                       },
                                       path, widths, feeders))
                return false;
            if (tapped) {
                const std::array pad_corners{Point{box.x0, box.y0}, Point{box.x1, box.y0}, Point{box.x1, box.y1}, Point{box.x0, box.y1}};
                const bool sense_open = std::any_of(pad_corners.begin(), pad_corners.end(), [&](Point corner) {
                    return std::all_of(feeders.begin(), feeders.end(), [&](const Item& seg) { return apart(seg.shape, disc(corner, 0), sense_gap); });
                });
                if (!sense_open) return false;
            }
            return true;
        };
        const auto evaluate_drop = [&](Point start, Point anchor, Nm step_x, Nm step_y, const std::vector<Point>& prefix) -> std::optional<PinDrop> {
            std::vector<Point> vias;
            vias.reserve(count);
            for (std::size_t step = 0; step < count; ++step) {
                const Point spot{start.x + static_cast<Nm>(step) * step_x, start.y + static_cast<Nm>(step) * step_y};
                if (!via_spot_ok(spot)) return std::nullopt;
                vias.push_back(spot);
            }
            std::vector<Point> path;
            std::vector<Nm> widths;
            if (!build_feeder_ok(prefix, vias.back(), path, widths)) return std::nullopt;
            const Nm has = measure_vias(start, vias);
            if (has < 0) return std::nullopt;
            return PinDrop{load.net, (*pad)->owner, face, anchor, width, needs, has, std::move(vias), std::move(path), std::move(widths)};
        };
        const auto search_spread = [&](const auto& make_at, bool& legal_found) -> std::optional<PinDrop> {
            for (std::size_t spread = steps + 1; spread-- > 0;) {
                const std::optional<PinDrop> line = make_at(spread, closest + static_cast<Nm>(spread) * grid_.cell);
                if (!line) continue;
                legal_found = true;
                if (!best || line->has > best->has) best = line;
                if (line->has < needs) break;
                std::size_t low = 0, high = spread;
                std::optional<PinDrop> kept = line;
                while (low < high) {
                    const std::size_t mid = low + (high - low) / 2;
                    const std::optional<PinDrop> closer = make_at(mid, closest + static_cast<Nm>(mid) * grid_.cell);
                    if (closer && closer->has >= needs) {
                        kept = closer;
                        high = mid;
                    } else {
                        low = mid + 1;
                    }
                }
                return kept;
            }
            return std::nullopt;
        };
        for (const bool diagonal : {false, true}) {
            const auto& dirs = diagonal ? diagonal_dirs : cardinal_dirs;
            struct RaySpot {
                Nm away = 0;
                Point start;
                Point anchor;
                int ux = 0, uy = 0;
            };
            std::vector<RaySpot> ray_spots;
            for (const auto& [ux, uy] : dirs) {
                Point anchor = from;
                if (tapped) {
                    if (!diagonal) {
                        anchor = {std::clamp(from.x + static_cast<Nm>(ux) * half_w, box.x0, box.x1), std::clamp(from.y + static_cast<Nm>(uy) * half_h, box.y0, box.y1)};
                    } else {
                        const Nm shift = std::min(half_w, half_h);
                        anchor = {from.x + static_cast<Nm>(ux) * shift, from.y + static_cast<Nm>(uy) * shift};
                    }
                }
                for (Nm dist = grid_.cell; dist <= max_ray; dist += grid_.cell) {
                    const Nm delta = diagonal ? static_cast<Nm>(std::llround(static_cast<double>(dist) * constants::diagonal_share.value)) : dist;
                    const Point start{from.x + static_cast<Nm>(ux) * delta, from.y + static_cast<Nm>(uy) * delta};
                    const Nm away = apart_from(start, box);
                    if (away > reach) break;
                    if (static_cast<__int128>(start.x - anchor.x) * ux + static_cast<__int128>(start.y - anchor.y) * uy < 0) continue;
                    if (start.x < grid_.origin.x || start.y < grid_.origin.y) continue;
                    const std::int64_t col = (start.x - grid_.origin.x) / grid_.cell, row = (start.y - grid_.origin.y) / grid_.cell;
                    if (!grid_.inside(col, row) || owner[grid_.index(col, row)] != self) continue;
                    ray_spots.push_back({away, start, anchor, ux, uy});
                }
            }
            std::stable_sort(ray_spots.begin(), ray_spots.end(), [](const RaySpot& one, const RaySpot& other) { return one.away < other.away; });
            std::vector<Point> tried_starts;
            std::size_t probed_starts = 0;
            for (const RaySpot& spot : ray_spots) {
                if (tried_starts.size() >= limit || probed_starts >= probe_limit) break;
                if (std::any_of(tried_starts.begin(), tried_starts.end(), [&](Point done) { return spacing(done, spot.start) < kind.pad; })) continue;
                if (!via_spot_ok(spot.start)) continue;
                ++probed_starts;
                bool legal_found = false;
                const std::vector<Point> prefix{spot.anchor, spot.start};
                if (std::optional<PinDrop> kept = search_spread(
                        [&](std::size_t, Nm pitch) {
                            const auto [step_x, step_y] = octilinear_step(spot.ux, spot.uy, pitch);
                            return evaluate_drop(spot.start, spot.anchor, step_x, step_y, prefix);
                        },
                        legal_found))
                    return kept;
                if (legal_found) tried_starts.push_back(spot.start);
            }
        }
        std::vector<Point> tried_starts;
        std::size_t probed_starts = 0;
        for (const auto& [away, at] : cells) {
            if (tried_starts.size() >= limit || probed_starts >= probe_limit) break;
            const Point start = grid_.centre(grid_.column_of(at), grid_.row_of(at));
            if (std::any_of(tried_starts.begin(), tried_starts.end(), [&](Point done) { return spacing(done, start) < kind.pad; })) continue;
            const Nm dx = start.x - from.x, dy = start.y - from.y;
            if (dx == 0 && dy == 0) continue;
            if (!via_spot_ok(start)) continue;
            ++probed_starts;
            Point anchor = from;
            if (tapped) {
                if (std::abs(dx) > std::abs(dy)) anchor = {dx > 0 ? box.x1 : box.x0, from.y};
                else if (std::abs(dy) > std::abs(dx)) anchor = {from.x, dy > 0 ? box.y1 : box.y0};
                else {
                    const Nm shift = std::min(half_w, half_h);
                    anchor = {from.x + (dx > 0 ? shift : -shift), from.y + (dy > 0 ? shift : -shift)};
                }
            }
            const Nm ex = start.x - anchor.x, ey = start.y - anchor.y;
            const Nm ax = std::abs(ex), ay = std::abs(ey);
            std::vector<std::vector<Point>> prefixes;
            if (ax == 0 || ay == 0 || ax == ay) {
                prefixes.push_back({anchor, start});
            } else {
                const Nm diag = std::min(ax, ay);
                const Nm sx = ex > 0 ? 1 : -1, sy = ey > 0 ? 1 : -1;
                prefixes.push_back({anchor, {anchor.x + sx * diag, anchor.y + sy * diag}, start});
                const Point card_elbow = ax > ay ? Point{anchor.x + sx * (ax - diag), anchor.y} : Point{anchor.x, anchor.y + sy * (ay - diag)};
                prefixes.push_back({anchor, card_elbow, start});
            }
            bool legal_found = false;
            for (const bool diagonal : {false, true}) {
                std::vector<std::pair<int, int>> ordered_dirs;
                for (const auto& dir : (diagonal ? diagonal_dirs : cardinal_dirs)) ordered_dirs.push_back(dir);
                std::stable_sort(ordered_dirs.begin(), ordered_dirs.end(), [&](const auto& a, const auto& b) {
                    return static_cast<__int128>(a.first) * ex + static_cast<__int128>(a.second) * ey > static_cast<__int128>(b.first) * ex + static_cast<__int128>(b.second) * ey;
                });
                for (const auto& dir : ordered_dirs) {
                    std::vector<int> spread_state(steps + 1, -1);
                    std::vector<Nm> spread_has(steps + 1, -1);
                    std::vector<std::vector<Point>> spread_vias(steps + 1);
                    for (const std::vector<Point>& prefix : prefixes) {
                        if (std::optional<PinDrop> kept = search_spread(
                                [&](std::size_t spread_idx, Nm pitch) -> std::optional<PinDrop> {
                                    if (spread_state[spread_idx] == 0) return std::nullopt;
                                    if (spread_state[spread_idx] < 0) {
                                        const auto [step_x, step_y] = octilinear_step(dir.first, dir.second, pitch);
                                        std::vector<Point> vias;
                                        vias.reserve(count);
                                        vias.push_back(start);
                                        bool ok = true;
                                        for (std::size_t step = 1; step < count; ++step) {
                                            const Point spot{start.x + static_cast<Nm>(step) * step_x, start.y + static_cast<Nm>(step) * step_y};
                                            if (!via_spot_ok(spot)) {
                                                ok = false;
                                                break;
                                            }
                                            vias.push_back(spot);
                                        }
                                        if (!ok) {
                                            spread_state[spread_idx] = 0;
                                            return std::nullopt;
                                        }
                                        spread_vias[spread_idx] = std::move(vias);
                                        spread_state[spread_idx] = 1;
                                    }
                                    const std::vector<Point>& vias = spread_vias[spread_idx];
                                    std::vector<Point> path;
                                    std::vector<Nm> widths;
                                    if (!build_feeder_ok(prefix, vias.back(), path, widths)) return std::nullopt;
                                    if (spread_state[spread_idx] < 2) {
                                        spread_has[spread_idx] = measure_vias(start, vias);
                                        spread_state[spread_idx] = 2;
                                    }
                                    const Nm has = spread_has[spread_idx];
                                    if (has < 0) return std::nullopt;
                                    return PinDrop{load.net, (*pad)->owner, face, anchor, width, needs, has, vias, std::move(path), std::move(widths)};
                                },
                                legal_found))
                            return kept;
                    }
                }
            }
            if (legal_found) tried_starts.push_back(start);
        }
        const auto line_at = [&](Point start, double across, double down, double length, Nm pitch) -> std::optional<PinDrop> {
            Nm step_x = static_cast<Nm>(std::llround(static_cast<double>(pitch) * across / length)), step_y = static_cast<Nm>(std::llround(static_cast<double>(pitch) * down / length));
            while (static_cast<__int128>(step_x) * step_x + static_cast<__int128>(step_y) * step_y < static_cast<__int128>(pitch) * pitch) {
                if (std::abs(step_x) >= std::abs(step_y)) step_x += step_x < 0 ? -1 : 1;
                else step_y += step_y < 0 ? -1 : 1;
            }
            Point anchor = from;
            if (tapped) {
                const Nm shift_x = static_cast<Nm>(std::llround(static_cast<double>(half_w) * across / length));
                const Nm shift_y = static_cast<Nm>(std::llround(static_cast<double>(half_h) * down / length));
                anchor = {std::clamp(from.x + shift_x, box.x0, box.x1), std::clamp(from.y + shift_y, box.y0, box.y1)};
            }
            return evaluate_drop(start, anchor, step_x, step_y, {anchor});
        };
        tried_starts.clear();
        probed_starts = 0;
        for (const auto& [away, at] : cells) {
            if (tried_starts.size() >= limit || probed_starts >= probe_limit) break;
            const Point start = grid_.centre(grid_.column_of(at), grid_.row_of(at));
            if (std::any_of(tried_starts.begin(), tried_starts.end(), [&](Point done) { return spacing(done, start) < kind.pad; })) continue;
            const double across = static_cast<double>(start.x - from.x), down = static_cast<double>(start.y - from.y), length = std::hypot(across, down);
            if (length == 0) continue;
            if (!via_spot_ok(start)) continue;
            ++probed_starts;
            bool legal_found = false;
            if (std::optional<PinDrop> kept = search_spread([&](std::size_t, Nm pitch) { return line_at(start, across, down, length, pitch); }, legal_found)) return kept;
            if (legal_found) tried_starts.push_back(start);
        }
        if (!fast_trial && !best && primary_feed && !cells.empty() &&
            *pad >= board_.fixed.data() && *pad < board_.fixed.data() + board_.fixed.size()) {
            const std::size_t pad_id = static_cast<std::size_t>(*pad - board_.fixed.data());
            struct RoutedCand {
                Nm has = -1;
                Nm away = 0;
                std::vector<Point> vias;
            };
            std::vector<RoutedCand> routed_cands;
            tried_starts.clear();
            probed_starts = 0;
            std::size_t sufficient_starts = 0;
            for (const auto& [away, at] : cells) {
                if (sufficient_starts >= limit || tried_starts.size() >= 2 * limit || probed_starts >= probe_limit) break;
                const Point start = grid_.centre(grid_.column_of(at), grid_.row_of(at));
                if (std::any_of(tried_starts.begin(), tried_starts.end(), [&](Point done) { return spacing(done, start) < kind.pad; })) continue;
                if (!via_spot_ok(start)) continue;
                ++probed_starts;
                const Nm ex = start.x - from.x, ey = start.y - from.y;
                std::vector<std::pair<int, int>> all_dirs;
                for (const auto& d : cardinal_dirs) all_dirs.push_back(d);
                for (const auto& d : diagonal_dirs) all_dirs.push_back(d);
                std::stable_sort(all_dirs.begin(), all_dirs.end(), [&](const auto& a, const auto& b) {
                    return static_cast<__int128>(a.first) * ex + static_cast<__int128>(a.second) * ey >
                           static_cast<__int128>(b.first) * ex + static_cast<__int128>(b.second) * ey;
                });
                for (const auto& dir : all_dirs) {
                    const auto [step_x, step_y] = octilinear_step(dir.first, dir.second, closest);
                    std::vector<Point> vias;
                    vias.reserve(count);
                    vias.push_back(start);
                    bool ok = true;
                    for (std::size_t step = 1; step < count; ++step) {
                        const Point spot{start.x + static_cast<Nm>(step) * step_x, start.y + static_cast<Nm>(step) * step_y};
                        if (!via_spot_ok(spot)) {
                            ok = false;
                            break;
                        }
                        vias.push_back(spot);
                    }
                    if (!ok) continue;
                    const Nm has = measure_vias(start, vias);
                    if (has < 0) continue;
                    tried_starts.push_back(start);
                    if (has >= needs) ++sufficient_starts;
                    routed_cands.push_back({has, away, std::move(vias)});
                    break;
                }
            }
            std::stable_sort(routed_cands.begin(), routed_cands.end(), [&](const RoutedCand& a, const RoutedCand& b) {
                const bool a_ok = a.has >= needs, b_ok = b.has >= needs;
                if (a_ok != b_ok) return a_ok;
                if (a_ok && a.away != b.away) return a.away < b.away;
                if (a.has != b.has) return a.has > b.has;
                return a.away < b.away;
            });
            const std::size_t max_routed = std::min(routed_cands.size(), static_cast<std::size_t>(feed_routed_drop_trials.value));
            for (std::size_t r_idx = 0; r_idx < max_routed; ++r_idx) {
                const RoutedCand& rc = routed_cands[r_idx];
                bool placed_rc = false;
                for (const bool narrow_try : {false, true}) {
                    if (placed_rc) break;
                    for (const bool to_front : {true, false}) {
                        if (!to_front && rc.vias.size() <= 1) continue;
                        const Point target_pt = to_front ? rc.vias.front() : rc.vias.back();
                        const Point bus_end = to_front ? rc.vias.back() : rc.vias.front();
                        SearchSetup fsetup;
                        fsetup.surface = true;
                        fsetup.off_plane = true;
                        fsetup.amps = amps;
                        fsetup.narrowest = narrow_try;
                        fsetup.budget = static_cast<std::size_t>(feed_routed_drop_budget.value);
                        const SearchResult routed = find_path_to(world_, fsetup, load.net, {pad_id}, target_pt, face);
                        if (!routed.path || routed.path->vias != 0 || routed.path->items.empty() || routed.path->length > static_cast<double>(reach))
                            continue;
                        std::vector<Point> pts;
                        std::vector<Nm> widths;
                        std::vector<Item> feeders;
                        bool valid = true;
                        for (const Item& raw_seg : routed.path->items) {
                            if (raw_seg.kind != ItemKind::track || raw_seg.first != face || raw_seg.last != face || raw_seg.shape.count < 2) {
                                valid = false;
                                break;
                            }
                            Point a = raw_seg.shape.core[0], b = raw_seg.shape.core[1];
                            if (a == b) continue;
                            if (pts.empty()) {
                                pts.push_back(a);
                                pts.push_back(b);
                            } else if (pts.back() == a) {
                                pts.push_back(b);
                            } else if (pts.back() == b) {
                                std::swap(a, b);
                                pts.push_back(b);
                            } else if (pts.size() == 2 && pts.front() == a) {
                                std::swap(pts[0], pts[1]);
                                pts.push_back(b);
                            } else if (pts.size() == 2 && pts.front() == b) {
                                std::swap(pts[0], pts[1]);
                                pts.push_back(a);
                            } else {
                                valid = false;
                                break;
                            }
                            const Nm seg_w = 2 * raw_seg.shape.radius;
                            Item seg{ItemKind::track, load.net, face, face, capsule(pts[pts.size() - 2], pts.back(), raw_seg.shape.radius), 0, {}, 0};
                            note_probe(seg.shape.bound());
                            if (!schgen::route::within(seg.shape, board_.outline, board_.rules.edge_clearance) || !world_.conflicts(seg).empty() ||
                                !clear_of(seg, near) || seg_w < carry_width(board_, seg, amps)) {
                                valid = false;
                                break;
                            }
                            widths.push_back(seg_w);
                            feeders.push_back(std::move(seg));
                        }
                        if (valid && pts.size() == 2 && pts.front() == target_pt && pts.back() != target_pt)
                            std::swap(pts[0], pts[1]);
                        if (!valid || pts.size() < 2 || pts.back() != target_pt || feeders.empty()) continue;
                        if (rc.vias.size() > 1) {
                            const bool all_vias_touched = std::all_of(rc.vias.begin(), rc.vias.end(), [&](Point vp) {
                                return std::any_of(feeders.begin(), feeders.end(), [&](const Item& seg) { return touching(seg.shape, disc(vp, 0)); });
                            });
                            if (!all_vias_touched) {
                                const Point prev_pt = pts[pts.size() - 2];
                                const __int128 in_x = static_cast<__int128>(target_pt.x) - prev_pt.x;
                                const __int128 in_y = static_cast<__int128>(target_pt.y) - prev_pt.y;
                                const __int128 bx = static_cast<__int128>(bus_end.x) - target_pt.x;
                                const __int128 by = static_cast<__int128>(bus_end.y) - target_pt.y;
                                if (in_x * bx + in_y * by < 0) continue;
                                bool bus_ok = false;
                                const Nm tail_w = 2 * feeders.back().shape.radius;
                                for (const Nm try_w : {width, tail_w}) {
                                    Item bus_seg{ItemKind::track, load.net, face, face, capsule(target_pt, bus_end, (try_w + 1) / 2), 0, {}, 0};
                                    note_probe(bus_seg.shape.bound());
                                    if (schgen::route::within(bus_seg.shape, board_.outline, board_.rules.edge_clearance) &&
                                        world_.conflicts(bus_seg).empty() && clear_of(bus_seg, near) &&
                                        try_w >= carry_width(board_, bus_seg, amps)) {
                                        pts.push_back(bus_end);
                                        widths.push_back(try_w);
                                        feeders.push_back(std::move(bus_seg));
                                        bus_ok = true;
                                        break;
                                    }
                                    if (try_w == tail_w) break;
                                }
                                if (!bus_ok) continue;
                            }
                        }
                        if (tapped) {
                            const std::array pad_corners{Point{box.x0, box.y0}, Point{box.x1, box.y0}, Point{box.x1, box.y1}, Point{box.x0, box.y1}};
                            const bool sense_open = std::any_of(pad_corners.begin(), pad_corners.end(), [&](Point corner) {
                                return std::all_of(feeders.begin(), feeders.end(), [&](const Item& seg) { return apart(seg.shape, disc(corner, 0), sense_gap); });
                            });
                            if (!sense_open) continue;
                        }
                        PinDrop made_drop{load.net, (*pad)->owner, face, pts.front(), width, needs, rc.has, rc.vias, std::move(pts), std::move(widths)};
                        if (rc.has >= needs) return made_drop;
                        if (!best || made_drop.has > best->has) best = std::move(made_drop);
                        placed_rc = true;
                        break;
                    }
                }
            }
        }
        return std::nullopt;
    };
    const Nm vip_inset_nm = static_cast<Nm>(constants::vip_edge_inset.value);
    const Nm max_bloat = static_cast<Nm>(vip_inset_max_bloat.value);
    const auto pick_same_face = [&]() -> std::optional<PinDrop> {
        std::optional<PinDrop> kept_inset = search_with_inset(vip_inset_nm);
        if (kept_inset && (!inset_differed || spacing(from, kept_inset->vias.back()) <= max_bloat)) return kept_inset;
        if (!kept_inset && !inset_differed) return best;
        std::optional<PinDrop> kept_zero = search_with_inset(0);
        if (kept_inset && kept_zero) {
            const Nm span_inset = spacing(from, kept_inset->vias.back());
            const Nm span_zero = spacing(from, kept_zero->vias.back());
            if (span_inset <= span_zero + max_bloat) return kept_inset;
            return kept_zero;
        }
        if (kept_inset) return kept_inset;
        if (kept_zero) return kept_zero;
        return best;
    };
    std::optional<PinDrop> same_face = pick_same_face();
    if (same_face && same_face->has >= needs) return same_face;
    if (!fast_trial && count > 1 && board_.rules.layers.size() >= 2) {
        const auto opp_spot_ok = [&](Point spot, Nm vip_inset) {
            const bool holds = on.holds(load.net, spot, margin, &grid);
            if (trace != nullptr) trace->holds.emplace(std::make_pair(spot.x, spot.y), holds ? char{1} : char{0});
            if (!holds) return false;
            const Item probe = via(board_, load.net, spot);
            note_probe(probe.shape.bound());
            if (!clear_of(probe, near)) return false;
            return fits(load.net, spot, vip_inset);
        };
        const auto opp_pour_ok = [&](Point spot) {
            const bool holds = on.holds(load.net, spot, margin, &grid);
            if (trace != nullptr) trace->holds.emplace(std::make_pair(spot.x, spot.y), holds ? char{1} : char{0});
            return holds;
        };
        const auto opp_measure = [&](const std::vector<Point>& vias, Point anchor_via) -> Nm {
            return measure_vias_at(anchor_via, vias);
        };
        const std::vector<Point> empty_drills;
        for (const Nm vip_inset : {vip_inset_nm, Nm{0}}) {
            const OppFaceHandoffInput opp_in{board_, world_, load.net, **pad, amps, needs, reach, grid_.cell, vip_inset, tapped, near, empty_drills, opp_spot_ok, opp_pour_ok, opp_pour_ok, opp_measure, {}, note_probe};
            if (std::optional<PinDrop> opp = find_opposite_face_drop(opp_in)) {
                if (opp->has >= needs && (!same_face || opp->has > same_face->has)) return opp;
            }
            if (vip_inset == 0) break;
        }
    }
    return same_face;
}

std::vector<Spot> Planner::far_spots(const PourLoad& load, int self, const std::vector<int>& owner, const Layer& on, const PlaneGrid& grid, Nm max_distance) const {
    Box box = load.pads.front()->shape.bound();
    for (const Item* pad : load.pads) box = layout::united(box, pad->shape.bound());
    std::vector<std::pair<Nm, std::size_t>> cells;
    for (std::size_t at = 0; at < cells_; ++at) {
        if (owner[at] != self) continue;
        const Nm away = apart_from(grid_.centre(grid_.column_of(at), grid_.row_of(at)), box);
        if (max_distance > 0 && away > max_distance) continue;
        cells.emplace_back(away, at);
    }
    std::stable_sort(cells.begin(), cells.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    const Nm margin = landing_margin(load.net);
    for (const auto& [distance, at] : cells) {
        const Point first = grid_.centre(grid_.column_of(at), grid_.row_of(at));
        if (!on.holds(load.net, first, margin, &grid) || !fits(load.net, first)) continue;
        const ViaKind& kind = via_kind(load.net);
        const Nm step = static_cast<Nm>(constants::current_cell.value);
        const Nm reach = static_cast<Nm>(vias_for(std::abs(load.amps), kind.drill)) * (kind.drill + board_.rules.hole_spacing);
        std::vector<Spot> spots;
        for (Nm y = first.y - reach; y <= first.y + reach; y += step)
            for (Nm x = first.x - reach; x <= first.x + reach; x += step) {
                const Point at{x, y};
                const Nm away = apart_from(at, box);
                if (spacing(at, first) > reach || away > distance + kind.pad + reach || !on.holds(load.net, at, margin, &grid) || !fits(load.net, at)) continue;
                spots.emplace_back(at, away);
            }
        return spots;
    }
    return {};
}

}

std::vector<Item> drop_items(const Board& board, const std::vector<PinDrop>& drops) {
    std::vector<Item> out;
    for (const PinDrop& drop : drops) {
        if (drop.vias.empty()) throw RouteError("route: a planned drop of " + drop.pin + " has no vias");
        for (const auto& [a, b] : drop.pad_stubs) {
            const Nm stub_w = drop.pad_stub_width > 0 ? drop.pad_stub_width : drop.width;
            out.push_back(Item{ItemKind::track, drop.net, drop.pad_face, drop.pad_face, capsule(a, b, (stub_w + 1) / 2), 0, planned_drop, 0});
        }
        const Nm radius = (drop.width + 1) / 2;
        if (drop.path.size() >= 2) {
            for (std::size_t idx = 0; idx + 1 < drop.path.size(); ++idx) {
                const Nm seg_w = idx < drop.widths.size() && drop.widths[idx] > 0 ? drop.widths[idx] : drop.width;
                out.push_back(Item{ItemKind::track, drop.net, drop.face, drop.face, capsule(drop.path[idx], drop.path[idx + 1], (seg_w + 1) / 2), 0, planned_drop, 0});
            }
        } else {
            out.push_back(Item{ItemKind::track, drop.net, drop.face, drop.face, capsule(drop.from, drop.vias.back(), radius), 0, planned_drop, 0});
        }
        for (const Point at : drop.vias) {
            Item made = via(board, drop.net, at);
            made.owner = planned_drop;
            out.push_back(std::move(made));
        }
    }
    return out;
}

}

