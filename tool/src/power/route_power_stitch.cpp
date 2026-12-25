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

constexpr NamedConstant stitch_sort_batch{"stitch_sort_batch", 64, "sites", "policy",
    "initial partial sort batch size when choosing split-rail stitching via candidates closest to an anchor or corridor target"};
constexpr NamedConstant stitch_load_sort_mult{"stitch_load_sort_mult", 8, "sites", "policy",
    "multiplier on wanted per-load stitch count for the initial partial sort batch size"};
constexpr NamedConstant stitch_max_drop_reach{"stitch_max_drop_reach", 15000000, "nm", "policy",
    "maximum outer-copper search reach around one heavy pin during split-rail drop placement"};
constexpr NamedConstant stitch_stride_ring{"stitch_stride_ring", 4, "cells", "policy",
    "inner ring radius in power cells around a heavy pin scanned at full stride before applying drop_stride in split-rail drop placement"};
constexpr NamedConstant stitch_probe_mult{"stitch_probe_mult", 4, "ratio", "policy",
    "multiplier on drop_trials capping total probed start sites per split-rail drop search loop even when no legal drop is found"};
[[maybe_unused]] constexpr std::array route_power_stitch_local_registry{
    stitch_sort_batch, stitch_load_sort_mult, stitch_max_drop_reach, stitch_stride_ring, stitch_probe_mult};

}

using namespace power_detail;

SplitStitch stitch_split_rails(const Board& board, const std::vector<PowerPlan>& plans, const std::map<int, std::vector<std::size_t>>& split_layers,
                               const std::map<std::pair<int, std::size_t>, double>& rail_shares, const PlanRules& rules) {
    SplitStitch out;
    if (split_layers.empty()) return out;
    Board probe = board;
    probe.rules.pad_vias = rules.pad_vias;
    std::vector<std::size_t> planned_layers;
    std::set<std::string> dropped_pin_names;
    for (const PowerPlan& plan : plans) {
        if (plan.layer >= probe.rules.layers.size()) continue;
        Layer& on = probe.rules.layers[plan.layer];
        on.kind = LayerKind::plane;
        on.regions = plan.regions;
        on.voids.insert(on.voids.end(), plan.voids.begin(), plan.voids.end());
        on.plane_net = plan.regions.empty() ? no_net : plan.regions.front().net;
        planned_layers.push_back(plan.layer);
        for (const PinDrop& drop : plan.drops) dropped_pin_names.insert(drop.pin);
        for (Item& item : drop_items(board, plan.drops)) probe.fixed.push_back(std::move(item));
    }
    std::sort(planned_layers.begin(), planned_layers.end());
    planned_layers.erase(std::unique(planned_layers.begin(), planned_layers.end()), planned_layers.end());
    if (planned_layers.empty()) return out;
    std::vector<const Item*> base_drilled;
    std::map<int, std::vector<Point>> used_drills;
    for (const Item& item : probe.fixed) {
        if (item.kind == ItemKind::keepout) continue;
        if (item.drill > 0 || item.first != item.last) {
            base_drilled.push_back(&item);
            if (item.net != no_net) used_drills[item.net].push_back(centre_of(item));
        }
    }
    std::map<std::size_t, PlaneGrid> grids;
    std::map<std::size_t, Islands> islands;
    std::map<std::size_t, const Islands*> prebuilt_islands;
    for (const std::size_t layer : planned_layers) {
        grids.emplace(layer, PlaneGrid(probe.rules.layers[layer], probe.outline));
        const auto [it, fresh] = islands.emplace(layer, Islands(probe, layer, base_drilled));
        prebuilt_islands.emplace(layer, &it->second);
    }
    const auto via_kind_of = [&](int net) -> const ViaKind& {
        return probe.rules.vias[probe.rules.classes[probe.nets[static_cast<std::size_t>(net)].net_class].via];
    };
    const auto landing_margin_of = [&](int net) -> Nm {
        return via_kind_of(net).pad / 2 + probe.rules.classes[probe.nets[static_cast<std::size_t>(net)].net_class].clearance;
    };
    const Nm mask_dam = static_cast<Nm>(constants::pad_mask_dam.value);
    const Nm cell = static_cast<Nm>(constants::power_cell.value);
    const Box limit = plan_limit(probe);
    const Grid lattice{{limit.x0, limit.y0}, cell, (limit.x1 - limit.x0) / cell, (limit.y1 - limit.y0) / cell};
    const std::array cardinal_dirs{std::pair<int, int>{1, 0}, std::pair<int, int>{-1, 0}, std::pair<int, int>{0, 1}, std::pair<int, int>{0, -1}};
    const std::array diagonal_dirs{std::pair<int, int>{1, 1}, std::pair<int, int>{1, -1}, std::pair<int, int>{-1, 1}, std::pair<int, int>{-1, -1}};
    {
        World probe_world(probe);
        PourGuard foreign_guard(probe_world, planned_layers, false, prebuilt_islands);
        std::vector<const Item*> base_joined;
        for (const Item& item : probe.fixed)
            if (item.kind != ItemKind::keepout && item.net != no_net && (item.kind == ItemKind::pad || !item.sense)) base_joined.push_back(&item);
        const std::vector<PourLoad> base_loads = pour_loads(probe, base_joined);
        std::map<std::string, std::vector<Point>> added_drop_vias;
        std::set<std::string> tap_targets;
        for (const auto& [sense_owner, target_owner] : board.taps) tap_targets.insert(target_owner);
        std::vector<const Item*> sense_target_pads;
        for (const Item& item : board.fixed)
            if (item.kind == ItemKind::pad && tap_targets.count(item.owner) != 0) sense_target_pads.push_back(&item);
        std::map<std::string, std::vector<std::size_t>> dense_smd_parts, dense_all_parts;
        for (std::size_t id = 0; id < board.fixed.size(); ++id) {
            const Item& item = board.fixed[id];
            if (item.kind != ItemKind::pad) continue;
            const std::string part = item.owner.substr(0, item.owner.find('.'));
            dense_all_parts[part].push_back(id);
            if (item.first == item.last) dense_smd_parts[part].push_back(id);
        }
        std::vector<Box> crowded_guard_boxes;
        for (const auto& [name, ids] : dense_smd_parts) {
            if (ids.size() < static_cast<std::size_t>(constants::dense_pins.value)) continue;
            double middle_x = 0.0, middle_y = 0.0;
            const std::vector<std::size_t>& all = dense_all_parts.at(name);
            for (const std::size_t id : all) {
                middle_x += static_cast<double>(centre_of(board.fixed[id]).x);
                middle_y += static_cast<double>(centre_of(board.fixed[id]).y);
            }
            middle_x /= static_cast<double>(all.size());
            middle_y /= static_cast<double>(all.size());
            for (const std::size_t id : ids) {
                const Item& pad = board.fixed[id];
                if (pad.net == no_net) continue;
                const Box bound = pad.shape.bound();
                const Nm wide = bound.x1 - bound.x0, tall = bound.y1 - bound.y0;
                if (wide == tall) continue;
                const NetClass& pad_class = board.rules.classes[board.nets[static_cast<std::size_t>(pad.net)].net_class];
                bool crowded = false;
                for (const std::size_t other : ids)
                    if (other != id && !apart(pad.shape, board.fixed[other].shape, pad_class.track + 2 * pad_class.clearance)) {
                        crowded = true;
                        break;
                    }
                if (!crowded) continue;
                const Point centre = centre_of(pad);
                const bool long_x = wide > tall;
                const Nm sign = (long_x ? static_cast<double>(centre.x) >= middle_x : static_cast<double>(centre.y) >= middle_y) ? Nm{1} : Nm{-1};
                const Nm length = long_x ? wide : tall;
                const Nm reach = length / 2 + board.rules.vias[pad_class.via].pad + pad_class.clearance;
                const Point exit_end = long_x ? Point{centre.x + sign * reach, centre.y} : Point{centre.x, centre.y + sign * reach};
                const Nm pad_expand = pad_class.track / 2 + pad_class.clearance;
                crowded_guard_boxes.push_back(layout::grown(layout::spanning(centre, exit_end), pad_expand));
            }
        }
        for (const auto& split_entry : split_layers) {
            const int net = split_entry.first;
            const std::vector<std::size_t>& layers_of_net = split_entry.second;
            if (layers_of_net.size() < 2) continue;
            std::size_t primary = layers_of_net.front();
            double primary_share = 0.0;
            bool has_primary = false;
            for (const std::size_t layer : layers_of_net) {
                const auto found = rail_shares.find({net, layer});
                const double share = found != rail_shares.end() ? found->second : 1.0 / static_cast<double>(layers_of_net.size());
                if (!has_primary || share > primary_share) {
                    primary_share = share;
                    primary = layer;
                    has_primary = true;
                }
            }
            if (grids.count(primary) == 0 || islands.count(primary) == 0) continue;
            const ViaKind& kind = via_kind_of(net);
            const Nm closest = kind.drill + probe.rules.hole_spacing;
            const Nm margin = landing_margin_of(net);
            const NetClass& entry = probe.rules.classes[probe.nets[static_cast<std::size_t>(net)].net_class];
            const Nm sense_gap = entry.clearance + (probe.rules.least_track + 1) / 2;
            const bool primary_inner = primary > 0 && primary + 1 < probe.rules.layers.size();
            const Layer& on_primary = probe.rules.layers[primary];
            const PlaneGrid& primary_grid = grids.at(primary);
            const Islands& primary_islands = islands.at(primary);
            std::size_t positive_feed_load_count = 0;
            for (const PourLoad& load : base_loads)
                if (load.net == net && load.amps > 0.0) ++positive_feed_load_count;
            std::vector<const PourLoad*> heavy_smd;
            for (const PourLoad& load : base_loads) {
                if (load.net != net || load.amps == 0 || load.pads.empty()) continue;
                if (vias_for(std::abs(load.amps), kind.drill) <= 1) continue;
                const bool has_tht = std::any_of(load.pads.begin(), load.pads.end(), [](const Item* p) { return p->first != p->last; });
                if (has_tht) continue;
                const bool has_drop = std::any_of(load.pins.begin(), load.pins.end(), [&](const std::string& pin) { return dropped_pin_names.count(pin) != 0; }) ||
                                      std::any_of(load.pads.begin(), load.pads.end(), [&](const Item* p) { return dropped_pin_names.count(p->owner) != 0; });
                if (has_drop || !load.drills.empty()) continue;
                heavy_smd.push_back(&load);
            }
            std::stable_sort(heavy_smd.begin(), heavy_smd.end(), [](const PourLoad* a, const PourLoad* b) { return std::abs(a->amps) > std::abs(b->amps); });
            for (const PourLoad* load : heavy_smd) {
                const auto pad_it = std::find_if(load->pads.begin(), load->pads.end(), [&](const Item* item) {
                    return item->first == item->last && (item->first == 0 || item->first + 1 == probe.rules.layers.size());
                });
                if (pad_it == load->pads.end()) continue;
                const Item& smd_pad = **pad_it;
                const std::size_t face = smd_pad.first;
                const Layer& skin = probe.rules.layers[face];
                if (skin.copper <= 0) continue;
                const double amps = std::abs(load->amps);
                const Nm width = std::max(width_for(amps, skin.copper, false), entry.track);
                const std::size_t count = vias_for(amps, kind.drill);
                const Nm full_needs = on_primary.copper > 0 ? width_for(amps, on_primary.copper, primary_inner) : 0;
                const Nm base_reach = std::max(full_needs, static_cast<Nm>(constants::power_seek.value) * cell);
                const bool primary_feed = amps >= constants::feed_anchor_amps.value || (load->amps > 0.0 && positive_feed_load_count == 1);
                const Nm unclipped_reach = primary_feed
                                               ? std::max(base_reach, static_cast<Nm>(constants::feed_drop_reach.value))
                                               : base_reach;
                const Nm reach = std::min(unclipped_reach, static_cast<Nm>(stitch_max_drop_reach.value));
                const Box box = smd_pad.shape.bound();
                const Point from = centre_of(smd_pad);
                const bool tapped = std::any_of(probe.taps.begin(), probe.taps.end(), [&](const auto& tap) { return tap.second == smd_pad.owner; });
                const Nm half_w = (box.x1 - box.x0) / 2, half_h = (box.y1 - box.y0) / 2;
                const Nm max_ray = reach + std::max(box.x1 - box.x0, box.y1 - box.y0);
                const Nm target_needs = static_cast<Nm>(std::ceil(static_cast<double>(full_needs) * std::max(0.0, primary_share)));
                std::vector<const Item*> far;
                for (const PourLoad& other : base_loads) {
                    if (other.net != net || other.amps == 0 || (other.amps > 0) == (load->amps > 0)) continue;
                    for (const Item* item : other.drills)
                        if (item->first <= primary && primary <= item->last) far.push_back(item);
                }
                const Nm fine_split = static_cast<Nm>(constants::island_cell.value);
                const Nm loss_split = 2 * (rules.least / 2 / fine_split) * fine_split + 2 * static_cast<Nm>(constants::current_cell.value);
                const Nm depth_split = (target_needs + loss_split + 1) / 2;
                std::deque<Item> split_measure_made;
                const auto measure_vias_split = [&](const std::vector<Point>& vias, Point anchor_via) -> Nm {
                    if (target_needs <= 0) return 0;
                    std::vector<const Item*> sources;
                    Box hull{anchor_via.x, anchor_via.y, anchor_via.x, anchor_via.y};
                    for (const Point spot : vias) {
                        split_measure_made.push_back(via(probe, net, spot));
                        sources.push_back(&split_measure_made.back());
                        hull = layout::united(hull, Box{spot.x, spot.y, spot.x, spot.y});
                    }
                    const std::vector<std::size_t> under = primary_islands.under(via(probe, net, anchor_via));
                    if (under.empty()) return -1;
                    const Nm out_pad = kind.pad / 2 + depth_split;
                    const Nm edge = static_cast<Nm>(constants::current_cell.value);
                    const Box window{hull.x0 - out_pad - edge, hull.y0 - out_pad - edge, hull.x1 + out_pad + edge, hull.y1 + out_pad + edge};
                    const Point corners[] = {{hull.x0 - out_pad, hull.y0 - out_pad}, {hull.x1 + out_pad, hull.y0 - out_pad}, {hull.x1 + out_pad, hull.y1 + out_pad}, {hull.x0 - out_pad, hull.y1 + out_pad}};
                    std::vector<const Item*> sinks = far;
                    for (std::size_t side = 0; side < std::size(corners); ++side) {
                        split_measure_made.push_back(Item{ItemKind::track, net, primary, primary, capsule(corners[side], corners[(side + 1) % std::size(corners)], 0), 0, {}, 0});
                        sinks.push_back(&split_measure_made.back());
                    }
                    return primary_islands.width_between(under.front(), sources, sinks, target_needs, nullptr, &window);
                };
                const auto try_drop = [&](Point start, Point anchor, Nm step_x, Nm step_y, const std::vector<Point>& prefix, std::size_t& overlap_hits, Nm vip_inset) -> std::optional<PinDrop> {
                    std::vector<Point> vias;
                    vias.reserve(count);
                    overlap_hits = 0;
                    for (std::size_t step = 0; step < count; ++step) {
                        const Point spot{start.x + static_cast<Nm>(step) * step_x, start.y + static_cast<Nm>(step) * step_y};
                        Item v = via(probe, net, spot);
                        v.owner = planned_drop;
                        if (!within(v.shape, probe.outline, probe.rules.edge_clearance) || !probe_world.clear_of(v) || !probe_world.has_pad_mask_dam(v, mask_dam, vip_inset)) return std::nullopt;
                        if (!on_primary.holds(net, spot, margin, &primary_grid) || primary_islands.under(v).empty() || !foreign_guard.admits(v)) return std::nullopt;
                        const auto& existing = used_drills[net];
                        if (std::any_of(existing.begin(), existing.end(), [&](Point prev) { return spacing(spot, prev) < closest; })) return std::nullopt;
                        for (const std::size_t other_layer : layers_of_net)
                            if (other_layer != primary && grids.count(other_layer) != 0 && islands.count(other_layer) != 0 &&
                                probe.rules.layers[other_layer].holds(net, spot, margin, &grids.at(other_layer)) && !islands.at(other_layer).under(v).empty())
                                ++overlap_hits;
                        vias.push_back(spot);
                    }
                    std::vector<Point> raw = prefix;
                    raw.push_back(vias.back());
                    const std::vector<Point> simplified = simplify_path(raw);
                    std::vector<Point> path;
                    std::vector<Nm> widths;
                    std::vector<Item> feeders;
                    if (!build_feeder_segments(probe, probe_world, net, face, box, width, entry.track, cell, simplified, planned_drop,
                                               [](const Item&) { return true; }, path, widths, feeders))
                        return std::nullopt;
                    if (tapped) {
                        const std::array pad_corners{Point{box.x0, box.y0}, Point{box.x1, box.y0}, Point{box.x1, box.y1}, Point{box.x0, box.y1}};
                        const bool sense_open = std::any_of(pad_corners.begin(), pad_corners.end(), [&](Point corner) {
                            return std::all_of(feeders.begin(), feeders.end(), [&](const Item& seg) { return apart(seg.shape, disc(corner, 0), sense_gap); });
                        });
                        if (!sense_open) return std::nullopt;
                    }
                    const Nm has = measure_vias_split(vias, vias.front());
                    if (has < 0) return std::nullopt;
                    return PinDrop{net, smd_pad.owner, face, anchor, width, target_needs, has, std::move(vias), std::move(path), std::move(widths)};
                };
                const Nm widest_split = count > 1 ? std::max(closest, target_needs / static_cast<Nm>(count - 1)) : closest;
                const std::size_t steps_split = widest_split > closest ? static_cast<std::size_t>((widest_split - closest) / cell) : 0;
                const Nm vip_inset_nm = static_cast<Nm>(constants::vip_edge_inset.value);
                std::optional<PinDrop> best_drop;
                std::optional<PinDrop> partial_same;
                const std::size_t max_hits = count * (layers_of_net.size() - 1);
                const std::size_t trial_limit = static_cast<std::size_t>(constants::drop_trials.value);
                const std::size_t probe_limit = trial_limit * static_cast<std::size_t>(stitch_probe_mult.value);
                const auto start_via_ok = [&](Point spot, Nm vip_inset) -> bool {
                    Item v = via(probe, net, spot);
                    v.owner = planned_drop;
                    if (!within(v.shape, probe.outline, probe.rules.edge_clearance) || !probe_world.clear_of(v) ||
                        !probe_world.has_pad_mask_dam(v, mask_dam, vip_inset))
                        return false;
                    if (!on_primary.holds(net, spot, margin, &primary_grid) || primary_islands.under(v).empty() ||
                        !foreign_guard.admits(v))
                        return false;
                    const auto& existing = used_drills[net];
                    return std::none_of(existing.begin(), existing.end(), [&](Point prev) { return spacing(spot, prev) < closest; });
                };
                const auto record_partial = [&](const std::optional<PinDrop>& cand) {
                    if (cand && (!partial_same || cand->has > partial_same->has)) partial_same = cand;
                };
                const auto try_spread_split = [&](const auto& make_at, std::size_t& out_hits) -> std::optional<PinDrop> {
                    std::size_t h0 = 0;
                    const std::optional<PinDrop> compact = make_at(closest, h0);
                    if (compact) {
                        if (compact->has >= target_needs) {
                            out_hits = h0;
                            return compact;
                        }
                        record_partial(compact);
                    }
                    for (std::size_t spread = steps_split + 1; spread-- > 1;) {
                        std::size_t h = 0;
                        const std::optional<PinDrop> wide = make_at(closest + static_cast<Nm>(spread) * cell, h);
                        if (!wide) continue;
                        record_partial(wide);
                        if (wide->has < target_needs) break;
                        std::size_t low = 1, high = spread;
                        std::optional<PinDrop> kept = wide;
                        std::size_t kept_h = h;
                        while (low < high) {
                            const std::size_t mid = low + (high - low) / 2;
                            std::size_t mh = 0;
                            const std::optional<PinDrop> closer = make_at(closest + static_cast<Nm>(mid) * cell, mh);
                            if (closer && closer->has >= target_needs) {
                                kept = closer;
                                kept_h = mh;
                                high = mid;
                            } else {
                                low = mid + 1;
                            }
                        }
                        out_hits = kept_h;
                        return kept;
                    }
                    return std::nullopt;
                };
                for (const Nm vip_inset : {vip_inset_nm, Nm{0}}) {
                    if (best_drop) break;
                    std::size_t best_hits = 0;
                    Nm best_away = std::numeric_limits<Nm>::max();
                    for (const bool diagonal : {false, true}) {
                        if (best_drop && best_hits >= max_hits) break;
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
                            for (Nm dist = cell; dist <= max_ray; dist += cell) {
                                const Nm delta = diagonal ? static_cast<Nm>(std::llround(static_cast<double>(dist) * constants::diagonal_share.value)) : dist;
                                const Point start{from.x + static_cast<Nm>(ux) * delta, from.y + static_cast<Nm>(uy) * delta};
                                const Nm away = apart_from(start, box);
                                if (away > reach) break;
                                if (static_cast<__int128>(start.x - anchor.x) * ux + static_cast<__int128>(start.y - anchor.y) * uy < 0) continue;
                                if (!on_primary.holds(net, start, margin, &primary_grid)) continue;
                                ray_spots.push_back({away, start, anchor, ux, uy});
                            }
                        }
                        std::stable_sort(ray_spots.begin(), ray_spots.end(), [](const RaySpot& a, const RaySpot& b) { return a.away < b.away; });
                        std::vector<Point> tried_starts;
                        std::size_t probed_starts = 0;
                        for (const RaySpot& spot : ray_spots) {
                            if (tried_starts.size() >= trial_limit || probed_starts >= probe_limit) break;
                            if (std::any_of(tried_starts.begin(), tried_starts.end(), [&](Point done) { return spacing(done, spot.start) < kind.pad; })) continue;
                            if (!start_via_ok(spot.start, vip_inset)) continue;
                            ++probed_starts;
                            std::size_t hits = 0;
                            if (std::optional<PinDrop> candidate = try_spread_split(
                                    [&](Nm pitch, std::size_t& out_h) {
                                        const auto [step_x, step_y] = octilinear_step(spot.ux, spot.uy, pitch);
                                        return try_drop(spot.start, spot.anchor, step_x, step_y, {spot.anchor, spot.start}, out_h, vip_inset);
                                    },
                                    hits)) {
                                tried_starts.push_back(spot.start);
                                if (!best_drop || hits > best_hits || (hits == best_hits && spot.away < best_away)) {
                                    best_drop = std::move(candidate);
                                    best_hits = hits;
                                    best_away = spot.away;
                                    if (best_hits >= max_hits) break;
                                }
                            }
                        }
                    }
                    if (!best_drop && lattice.columns > 0 && lattice.rows > 0) {
                        const std::int64_t c0 = std::max<std::int64_t>(0, (box.x0 - reach - lattice.origin.x) / lattice.cell);
                        const std::int64_t c1 = std::min(lattice.columns - 1, (box.x1 + reach - lattice.origin.x) / lattice.cell);
                        const std::int64_t r0 = std::max<std::int64_t>(0, (box.y0 - reach - lattice.origin.y) / lattice.cell);
                        const std::int64_t r1 = std::min(lattice.rows - 1, (box.y1 + reach - lattice.origin.y) / lattice.cell);
                        const std::int64_t stride = static_cast<std::int64_t>(constants::drop_stride.value);
                        const Nm stride_ring = static_cast<Nm>(stitch_stride_ring.value) * cell;
                        std::vector<std::pair<Nm, Point>> cells;
                        for (std::int64_t r = r0; r <= r1; ++r)
                            for (std::int64_t c = c0; c <= c1; ++c) {
                                const Point pt = lattice.centre(c, r);
                                const Nm away = apart_from(pt, box);
                                if (away > reach) continue;
                                if (away > stride_ring && ((r - r0) % stride != 0 || (c - c0) % stride != 0)) continue;
                                if (!on_primary.holds(net, pt, margin, &primary_grid)) continue;
                                cells.emplace_back(away, pt);
                            }
                        std::stable_sort(cells.begin(), cells.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
                        std::vector<Point> tried_starts;
                        std::size_t probed_starts = 0;
                        for (const auto& cell_entry : cells) {
                            const Nm away = cell_entry.first;
                            const Point start = cell_entry.second;
                            if (tried_starts.size() >= trial_limit || probed_starts >= probe_limit) break;
                            if (std::any_of(tried_starts.begin(), tried_starts.end(), [&](Point done) { return spacing(done, start) < kind.pad; })) continue;
                            const Nm dx = start.x - from.x, dy = start.y - from.y;
                            if (dx == 0 && dy == 0) continue;
                            if (!start_via_ok(start, vip_inset)) continue;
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
                                const Point elbow = ax > ay ? Point{anchor.x + sx * (ax - diag), anchor.y} : Point{anchor.x, anchor.y + sy * (ay - diag)};
                                prefixes.push_back({anchor, elbow, start});
                            }
                            bool found_here = false;
                            for (const bool diagonal : {false, true}) {
                                const auto& dirs = diagonal ? diagonal_dirs : cardinal_dirs;
                                for (const auto& dir : dirs) {
                                    for (const std::vector<Point>& prefix : prefixes) {
                                        std::size_t hits = 0;
                                        if (std::optional<PinDrop> candidate = try_spread_split(
                                                [&](Nm pitch, std::size_t& out_h) {
                                                    const auto [step_x, step_y] = octilinear_step(dir.first, dir.second, pitch);
                                                    return try_drop(start, anchor, step_x, step_y, prefix, out_h, vip_inset);
                                                },
                                                hits)) {
                                            found_here = true;
                                            if (!best_drop || hits > best_hits || (hits == best_hits && away < best_away)) {
                                                best_drop = std::move(candidate);
                                                best_hits = hits;
                                                best_away = away;
                                            }
                                            break;
                                        }
                                    }
                                    if (best_drop && best_hits >= max_hits) break;
                                }
                                if (best_drop && best_hits >= max_hits) break;
                            }
                            if (found_here) tried_starts.push_back(start);
                            if (best_drop && best_hits >= max_hits) break;
                        }
                    }
                }
                if (!best_drop && count > 1 && probe.rules.layers.size() >= 2) {
                    const std::vector<Item> no_near;
                    const auto opp_spot_ok = [&](Point spot, Nm vip_inset) {
                        Item v = via(probe, net, spot);
                        v.owner = planned_drop;
                        if (!within(v.shape, probe.outline, probe.rules.edge_clearance) || !probe_world.clear_of(v) ||
                            !probe_world.has_pad_mask_dam(v, mask_dam, vip_inset) || !foreign_guard.admits(v))
                            return false;
                        const auto& existing = used_drills[net];
                        return std::none_of(existing.begin(), existing.end(), [&](Point prev) { return spacing(spot, prev) < closest; });
                    };
                    const auto opp_gang_pour_ok = [&](Point spot) {
                        Item v = via(probe, net, spot);
                        v.owner = planned_drop;
                        for (const std::size_t layer : layers_of_net)
                            if (grids.count(layer) != 0 && islands.count(layer) != 0 &&
                                probe.rules.layers[layer].holds(net, spot, margin, &grids.at(layer)) && !islands.at(layer).under(v).empty())
                                return true;
                        return false;
                    };
                    const auto opp_spread_pour_ok = [&](Point spot) {
                        Item v = via(probe, net, spot);
                        v.owner = planned_drop;
                        return on_primary.holds(net, spot, margin, &primary_grid) && !primary_islands.under(v).empty();
                    };
                    const auto opp_overlap_hits = [&](const std::vector<Point>& vias) -> std::size_t {
                        std::size_t hits = 0;
                        for (const Point spot : vias) {
                            Item v = via(probe, net, spot);
                            v.owner = planned_drop;
                            for (const std::size_t other_layer : layers_of_net)
                                if (other_layer != primary && grids.count(other_layer) != 0 && islands.count(other_layer) != 0 &&
                                    probe.rules.layers[other_layer].holds(net, spot, margin, &grids.at(other_layer)) && !islands.at(other_layer).under(v).empty())
                                    ++hits;
                        }
                        return hits;
                    };
                    for (const Nm vip_inset : {vip_inset_nm, Nm{0}}) {
                        const OppFaceHandoffInput opp_in{probe, probe_world, net, smd_pad, amps, target_needs, reach, cell, vip_inset, tapped, no_near, used_drills[net], opp_spot_ok, opp_gang_pour_ok, opp_spread_pour_ok, measure_vias_split, opp_overlap_hits, {}};
                        if (std::optional<PinDrop> opp = find_opposite_face_drop(opp_in)) {
                            if (opp->has >= target_needs && (!partial_same || opp->has > partial_same->has)) {
                                best_drop = std::move(opp);
                                break;
                            }
                        }
                    }
                }
                if (!best_drop && partial_same) best_drop = std::move(partial_same);
                if (best_drop) {
                    for (const Item& added : drop_items(probe, {*best_drop})) probe_world.add(added);
                    dropped_pin_names.insert(best_drop->pin);
                    added_drop_vias[best_drop->pin] = best_drop->vias;
                    for (const Point pt : best_drop->vias) used_drills[net].push_back(pt);
                    out.extra_drops.push_back(std::move(*best_drop));
                }
            }
        }
        for (const auto& split_entry : split_layers) {
            const int net = split_entry.first;
            const std::vector<std::size_t>& layers_of_net = split_entry.second;
            if (layers_of_net.size() < 2) continue;
            bool layers_valid = true;
            for (const std::size_t layer : layers_of_net)
                if (grids.count(layer) == 0 || islands.count(layer) == 0) layers_valid = false;
            if (!layers_valid) continue;
            double s_max = 0.0;
            for (const std::size_t layer : layers_of_net) {
                const auto found = rail_shares.find({net, layer});
                const double share = found != rail_shares.end() ? found->second : 1.0 / static_cast<double>(layers_of_net.size());
                s_max = std::max(s_max, share);
            }
            s_max = std::clamp(s_max, 0.0, 1.0);
            const ViaKind& kind = via_kind_of(net);
            const NetClass& entry = probe.rules.classes[probe.nets[static_cast<std::size_t>(net)].net_class];
            const Nm closest = kind.drill + probe.rules.hole_spacing;
            const Nm preferred_pitch = std::max(closest, static_cast<Nm>(constants::stitch_pitch.value));
            const Nm margin = landing_margin_of(net);
            std::vector<const Item*> undropped_heavy_smd_pads;
            for (const PourLoad& load : base_loads) {
                if (load.net != net || load.amps == 0 || load.pads.empty()) continue;
                if (vias_for(std::abs(load.amps), kind.drill) <= 1) continue;
                const bool has_tht = std::any_of(load.pads.begin(), load.pads.end(), [](const Item* p) { return p->first != p->last; });
                if (has_tht) continue;
                const bool has_drop = std::any_of(load.pins.begin(), load.pins.end(), [&](const std::string& pin) { return dropped_pin_names.count(pin) != 0; }) ||
                                      std::any_of(load.pads.begin(), load.pads.end(), [&](const Item* p) { return dropped_pin_names.count(p->owner) != 0; });
                if (has_drop) continue;
                for (const Item* p : load.pads)
                    if (p->first == p->last) undropped_heavy_smd_pads.push_back(p);
            }
            for (const Item* p : sense_target_pads)
                if (std::find(undropped_heavy_smd_pads.begin(), undropped_heavy_smd_pads.end(), p) == undropped_heavy_smd_pads.end())
                    undropped_heavy_smd_pads.push_back(p);
            std::optional<Box> overlap_bound;
            for (const std::size_t layer : layers_of_net) {
                std::optional<Box> layer_bound;
                for (const Region& region : probe.rules.layers[layer].regions) {
                    if (region.net != net || region.outline.empty()) continue;
                    for (const Point corner : region.outline) {
                        const Box pt{corner.x, corner.y, corner.x, corner.y};
                        layer_bound = layer_bound ? layout::united(*layer_bound, pt) : pt;
                    }
                }
                if (!layer_bound) {
                    overlap_bound.reset();
                    break;
                }
                if (!overlap_bound) {
                    overlap_bound = *layer_bound;
                } else {
                    overlap_bound = Box{std::max(overlap_bound->x0, layer_bound->x0), std::max(overlap_bound->y0, layer_bound->y0),
                                        std::min(overlap_bound->x1, layer_bound->x1), std::min(overlap_bound->y1, layer_bound->y1)};
                }
            }
            if (!overlap_bound || overlap_bound->x0 > overlap_bound->x1 || overlap_bound->y0 > overlap_bound->y1 || lattice.columns <= 0 || lattice.rows <= 0) continue;
            const std::int64_t c0 = std::max<std::int64_t>(0, (overlap_bound->x0 - lattice.origin.x) / lattice.cell);
            const std::int64_t c1 = std::min(lattice.columns - 1, (overlap_bound->x1 - lattice.origin.x) / lattice.cell);
            const std::int64_t r0 = std::max<std::int64_t>(0, (overlap_bound->y0 - lattice.origin.y) / lattice.cell);
            const std::int64_t r1 = std::min(lattice.rows - 1, (overlap_bound->y1 - lattice.origin.y) / lattice.cell);
            std::vector<Point> overlap_spots;
            for (std::int64_t r = r0; r <= r1; ++r)
                for (std::int64_t c = c0; c <= c1; ++c) {
                    const Point pt = lattice.centre(c, r);
                    bool holds_all = true;
                    for (const std::size_t layer : layers_of_net)
                        if (!probe.rules.layers[layer].holds(net, pt, margin, &grids.at(layer))) {
                            holds_all = false;
                            break;
                        }
                    if (!holds_all) continue;
                    Item v = via(probe, net, pt);
                    v.owner = planned_stitch;
                    bool hits_undropped_smd = false;
                    for (const Item* smd : undropped_heavy_smd_pads) {
                        if (v.first <= smd->last && smd->first <= v.last &&
                            (apart_from(pt, smd->shape.bound()) < entry.clearance + kind.pad / 2 || !apart(v.shape, smd->shape, entry.clearance))) {
                            hits_undropped_smd = true;
                            break;
                        }
                    }
                    if (hits_undropped_smd) continue;
                    if (!within(v.shape, probe.outline, probe.rules.edge_clearance)) continue;
                    if (!probe_world.clear_of(v)) continue;
                    if (!probe_world.has_pad_mask_dam(v, mask_dam, Nm{0})) continue;
                    bool islands_ok = true;
                    for (const std::size_t layer : layers_of_net)
                        if (islands.at(layer).under(v).empty()) {
                            islands_ok = false;
                            break;
                        }
                    if (islands_ok) overlap_spots.push_back(pt);
                }
            if (overlap_spots.empty()) continue;
            std::vector<Point> preferred_spots, fallback_spots;
            for (const Point pt : overlap_spots) {
                const bool guarded = std::any_of(crowded_guard_boxes.begin(), crowded_guard_boxes.end(), [&](const Box& b) {
                    return pt.x >= b.x0 && pt.x <= b.x1 && pt.y >= b.y0 && pt.y <= b.y1;
                });
                (guarded ? fallback_spots : preferred_spots).push_back(pt);
            }
            const std::vector<Point>& candidate_spots = !preferred_spots.empty() ? preferred_spots : fallback_spots;
            const Nm vip_inset_nm = static_cast<Nm>(constants::vip_edge_inset.value);
            std::vector<Point> placed_stitches;
            const auto try_stitch = [&](Point spot, Nm min_stitch_gap, Nm vip_inset) -> bool {
                const auto& existing = used_drills[net];
                if (std::any_of(existing.begin(), existing.end(), [&](Point prev) { return spacing(spot, prev) < closest; })) return false;
                if (std::any_of(placed_stitches.begin(), placed_stitches.end(), [&](Point prev) { return spacing(spot, prev) < min_stitch_gap; })) return false;
                Item v = via(probe, net, spot);
                v.owner = planned_stitch;
                if (!probe_world.clear_of(v)) return false;
                if (vip_inset > 0 && !probe_world.has_pad_mask_dam(v, mask_dam, vip_inset)) return false;
                if (!foreign_guard.admits(v)) return false;
                probe_world.add(v);
                out.stitches.push_back(std::move(v));
                placed_stitches.push_back(spot);
                used_drills[net].push_back(spot);
                return true;
            };
            const auto stitch_spot_less = [](const std::pair<Nm, Point>& a, const std::pair<Nm, Point>& b) {
                return a.first != b.first ? a.first < b.first : a.second.y != b.second.y ? a.second.y < b.second.y : a.second.x < b.second.x;
            };
            std::vector<const PourLoad*> net_loads;
            for (const PourLoad& load : base_loads)
                if (load.net == net && load.amps != 0) net_loads.push_back(&load);
            std::stable_sort(net_loads.begin(), net_loads.end(), [](const PourLoad* a, const PourLoad* b) { return std::abs(a->amps) > std::abs(b->amps); });
            for (const PourLoad* load : net_loads) {
                const double aux_amps = std::abs(load->amps) * (1.0 - s_max) * constants::stitch_margin.value;
                const std::size_t want = aux_amps > 0.0 ? vias_for(aux_amps, kind.drill) : 0;
                if (want == 0) continue;
                std::optional<Box> anchor_box;
                for (const Item* drill : load->drills)
                    anchor_box = anchor_box ? layout::united(*anchor_box, drill->shape.bound()) : drill->shape.bound();
                for (const Item* pad : load->pads) {
                    const auto added = added_drop_vias.find(pad->owner);
                    if (added != added_drop_vias.end())
                        for (const Point pt : added->second) {
                            const Box b{pt.x, pt.y, pt.x, pt.y};
                            anchor_box = anchor_box ? layout::united(*anchor_box, b) : b;
                        }
                }
                if (!anchor_box)
                    for (const Item* pad : load->pads)
                        anchor_box = anchor_box ? layout::united(*anchor_box, pad->shape.bound()) : pad->shape.bound();
                if (!anchor_box) continue;
                std::vector<std::pair<Nm, Point>> ordered;
                ordered.reserve(candidate_spots.size());
                for (const Point pt : candidate_spots) ordered.emplace_back(apart_from(pt, *anchor_box), pt);
                const std::size_t first_batch = std::min(ordered.size(), std::max(want * static_cast<std::size_t>(stitch_load_sort_mult.value), static_cast<std::size_t>(stitch_sort_batch.value)));
                std::partial_sort(ordered.begin(), ordered.begin() + static_cast<std::ptrdiff_t>(first_batch), ordered.end(), stitch_spot_less);
                std::size_t sorted_count = first_batch;
                std::size_t placed = 0;
                for (const Nm vip_inset : {vip_inset_nm, Nm{0}}) {
                    if (placed >= want) break;
                    for (const Nm min_gap : {preferred_pitch, closest}) {
                        if (placed >= want) break;
                        for (std::size_t idx = 0; idx < ordered.size(); ++idx) {
                            if (placed >= want) break;
                            if (idx == sorted_count) {
                                std::sort(ordered.begin() + static_cast<std::ptrdiff_t>(sorted_count), ordered.end(), stitch_spot_less);
                                sorted_count = ordered.size();
                            }
                            if (try_stitch(ordered[idx].second, min_gap, vip_inset)) ++placed;
                        }
                    }
                }
            }
            Box spot_box{candidate_spots.front().x, candidate_spots.front().y, candidate_spots.front().x, candidate_spots.front().y};
            for (const Point pt : candidate_spots) spot_box = layout::united(spot_box, Box{pt.x, pt.y, pt.x, pt.y});
            const Nm span_x = spot_box.x1 - spot_box.x0, span_y = spot_box.y1 - spot_box.y0;
            const Nm span = std::max(span_x, span_y);
            const Nm corridor_step = static_cast<Nm>(constants::stitch_corridor_step.value);
            if (span > corridor_step) {
                const std::size_t step_count = static_cast<std::size_t>(span / corridor_step);
                const std::size_t target = std::min(step_count, static_cast<std::size_t>(constants::stitch_corridor_cap.value));
                const bool along_x = span_x >= span_y;
                const Nm minor_mid = along_x ? (spot_box.y0 + spot_box.y1) / 2 : (spot_box.x0 + spot_box.x1) / 2;
                for (std::size_t k = 1; k <= target; ++k) {
                    const Nm major_at = along_x ? spot_box.x0 + span_x * static_cast<Nm>(k) / static_cast<Nm>(target + 1)
                                                : spot_box.y0 + span_y * static_cast<Nm>(k) / static_cast<Nm>(target + 1);
                    const Point ideal = along_x ? Point{major_at, minor_mid} : Point{minor_mid, major_at};
                    std::vector<std::pair<Nm, Point>> ordered;
                    ordered.reserve(candidate_spots.size());
                    for (const Point pt : candidate_spots) ordered.emplace_back(spacing(pt, ideal), pt);
                    const std::size_t first_batch = std::min(ordered.size(), static_cast<std::size_t>(stitch_sort_batch.value));
                    std::partial_sort(ordered.begin(), ordered.begin() + static_cast<std::ptrdiff_t>(first_batch), ordered.end(), stitch_spot_less);
                    std::size_t sorted_count = first_batch;
                    bool done = false;
                    for (const Nm vip_inset : {vip_inset_nm, Nm{0}}) {
                        if (done) break;
                        for (const Nm min_gap : {preferred_pitch, closest}) {
                            if (done) break;
                            for (std::size_t idx = 0; idx < ordered.size(); ++idx) {
                                if (idx == sorted_count) {
                                    std::sort(ordered.begin() + static_cast<std::ptrdiff_t>(sorted_count), ordered.end(), stitch_spot_less);
                                    sorted_count = ordered.size();
                                }
                                if (try_stitch(ordered[idx].second, min_gap, vip_inset)) {
                                    done = true;
                                    break;
                                }
                            }
                        }
                    }
                }
            }
        }
    }
    const std::size_t before_added = probe.fixed.size();
    for (Item& item : drop_items(board, out.extra_drops)) probe.fixed.push_back(std::move(item));
    for (const Item& item : out.stitches) probe.fixed.push_back(item);
    std::vector<const Item*> extra_drilled;
    for (std::size_t at = before_added; at < probe.fixed.size(); ++at)
        if (probe.fixed[at].kind == ItemKind::via) extra_drilled.push_back(&probe.fixed[at]);
    std::vector<const Item*> all_drilled;
    for (const Item& item : probe.fixed)
        if (item.kind != ItemKind::keepout && (item.drill > 0 || item.first != item.last)) all_drilled.push_back(&item);
    if (!extra_drilled.empty()) {
        for (const std::size_t layer : planned_layers) {
            std::optional<Islands> carved = islands.at(layer).carved_with(probe, layer, extra_drilled);
            if (carved) islands.at(layer) = std::move(*carved);
            else islands.at(layer) = Islands(probe, layer, all_drilled);
        }
    }
    std::vector<const Item*> final_joined;
    std::map<int, std::vector<Box>> surface_pads;
    for (const Item& item : probe.fixed) {
        if (item.kind == ItemKind::keepout || item.net == no_net) continue;
        if (item.kind == ItemKind::pad && item.first == item.last) surface_pads[item.net].push_back(item.shape.bound());
        if (item.kind == ItemKind::pad || !item.sense) final_joined.push_back(&item);
    }
    const std::vector<PourLoad> all_loads = pour_loads(probe, final_joined);
    std::vector<PourLoad> split_loads;
    for (const PourLoad& load : all_loads)
        if (split_layers.count(load.net) != 0) split_loads.push_back(load);
    const World final_world(probe);
    std::deque<Item> synth_made;
    const Nm seek_reach = static_cast<Nm>(constants::power_seek.value) * cell;
    const Nm step = static_cast<Nm>(constants::current_cell.value);
    const auto snap = [&](Nm value) { return (value >= 0 ? value / step : (value - step + 1) / step) * step; };
    std::vector<char> load_landed(split_loads.size(), 0);
    std::vector<double> load_mag(split_loads.size(), 0);
    for (std::size_t idx = 0; idx < split_loads.size(); ++idx) {
        PourLoad& load = split_loads[idx];
        load_mag[idx] = std::abs(load.amps);
        const std::vector<std::size_t>& layers_of_net = split_layers.at(load.net);
        const ViaKind& kind = via_kind_of(load.net);
        const bool has_tht = std::any_of(load.pads.begin(), load.pads.end(), [](const Item* p) { return p->first != p->last; });
        const bool has_drop = std::any_of(load.pins.begin(), load.pins.end(), [&](const std::string& pin) { return dropped_pin_names.count(pin) != 0; }) ||
                              std::any_of(load.pads.begin(), load.pads.end(), [&](const Item* p) { return dropped_pin_names.count(p->owner) != 0; });
        bool any_on_split = false;
        std::size_t non_stitch_drills = 0;
        for (const Item* drill : load.drills) {
            bool on_split = false;
            for (const std::size_t layer : layers_of_net)
                if (drill->first <= layer && layer <= drill->last && grids.count(layer) != 0 &&
                    probe.rules.layers[layer].net_at(centre_of(*drill), &grids.at(layer)) == load.net) {
                    on_split = true;
                    break;
                }
            if (on_split) {
                any_on_split = true;
                if (drill->owner != planned_stitch) ++non_stitch_drills;
            }
        }
        const std::size_t needed_drills = load.amps != 0 ? vias_for(std::abs(load.amps), kind.drill) : 1;
        const bool planted = (has_tht || has_drop) ? any_on_split : (non_stitch_drills >= needed_drills);
        if (planted) {
            load_landed[idx] = 1;
            continue;
        }
        const Nm margin = landing_margin_of(load.net);
        std::map<std::pair<Nm, Nm>, Nm> nearest_map;
        for (const Item* pad : load.pads) {
            const Box bound = pad->shape.bound();
            for (Nm y = snap(bound.y0 - seek_reach); y <= bound.y1 + seek_reach; y += step)
                for (Nm x = snap(bound.x0 - seek_reach); x <= bound.x1 + seek_reach; x += step) {
                    const Nm distance = apart_from({x, y}, bound);
                    if (distance > seek_reach) continue;
                    const auto placed = nearest_map.emplace(std::make_pair(x, y), distance);
                    if (!placed.second) placed.first->second = std::min(placed.first->second, distance);
                }
        }
        std::vector<Spot> legal;
        for (const auto& [key, distance] : nearest_map) {
            const Point pt{key.first, key.second};
            bool holds_any = false;
            for (const std::size_t layer : layers_of_net)
                if (grids.count(layer) != 0 && probe.rules.layers[layer].holds(load.net, pt, margin, &grids.at(layer))) {
                    holds_any = true;
                    break;
                }
            if (holds_any && lands(final_world, surface_pads, rules, load.net, pt, false)) legal.emplace_back(pt, distance);
        }
        if (!legal.empty()) {
            load_landed[idx] = 1;
            Nm nearest = legal.front().second;
            for (const Spot& spot : legal) nearest = std::min(nearest, spot.second);
            for (const Spot& spot : legal) {
                if (spot.second > nearest + kind.pad) continue;
                synth_made.push_back(via(probe, load.net, spot.first));
                load.drills.push_back(&synth_made.back());
            }
        }
    }
    for (std::size_t idx = 0; idx < split_loads.size(); ++idx) {
        if (load_landed[idx] || split_loads[idx].amps == 0 || split_loads[idx].pads.empty()) continue;
        std::optional<std::size_t> onto;
        Nm best_dist = 0;
        for (std::size_t other = 0; other < split_loads.size(); ++other) {
            if (!load_landed[other] || split_loads[other].net != split_loads[idx].net) continue;
            for (const Item* mine : split_loads[idx].pads)
                for (const Item* theirs : split_loads[other].pads) {
                    const Nm away = apart_from(centre_of(*mine), theirs->shape.bound());
                    if (onto && away >= best_dist) continue;
                    onto = other;
                    best_dist = away;
                }
        }
        if (!onto) continue;
        PourLoad& target = split_loads[*onto];
        target.amps += split_loads[idx].amps;
        load_mag[*onto] += load_mag[idx];
        target.pins.insert(target.pins.end(), split_loads[idx].pins.begin(), split_loads[idx].pins.end());
        if (std::abs(target.amps) <= load_mag[*onto] * static_cast<double>(target.pins.size()) * std::numeric_limits<double>::epsilon()) target.amps = 0;
        split_loads[idx].amps = 0;
    }
    std::vector<const Islands*> island_ptrs;
    island_ptrs.reserve(planned_layers.size());
    for (const std::size_t layer : planned_layers) island_ptrs.push_back(&islands.at(layer));
    out.findings = judge_pours_stack(probe, planned_layers, island_ptrs, split_loads, all_drilled);
    for (const auto& [net, layers_of_net] : split_layers) {
        std::vector<const PourLoad*> feeds, draws;
        double fed = 0.0, drawn = 0.0;
        for (const PourLoad& load : split_loads) {
            if (load.net != net || load.amps == 0) continue;
            if (load.amps > 0) {
                feeds.push_back(&load);
                fed += std::abs(load.amps);
            } else {
                draws.push_back(&load);
                drawn += std::abs(load.amps);
            }
        }
        const double demand = std::min(fed, drawn);
        std::vector<const Item*> net_stitches;
        for (std::size_t at = before_added; at < probe.fixed.size(); ++at)
            if (probe.fixed[at].kind == ItemKind::via && probe.fixed[at].net == net && probe.fixed[at].owner == planned_stitch) net_stitches.push_back(&probe.fixed[at]);
        const auto box_of_side = [](const std::vector<const PourLoad*>& side) {
            std::optional<Box> box;
            for (const PourLoad* load : side) {
                for (const Item* drill : load->drills) box = box ? layout::united(*box, drill->shape.bound()) : drill->shape.bound();
                for (const Item* pad : load->pads) box = box ? layout::united(*box, pad->shape.bound()) : pad->shape.bound();
            }
            return box;
        };
        const std::optional<Box> feed_box = box_of_side(feeds), draw_box = box_of_side(draws);
        for (const std::size_t layer : layers_of_net) {
            if (islands.count(layer) == 0) {
                out.achieved_ratios[{net, layer}] = 0.0;
                continue;
            }
            const bool is_inner = layer > 0 && layer + 1 < probe.rules.layers.size();
            const Nm full_needs = probe.rules.layers[layer].copper > 0 ? width_for(demand, probe.rules.layers[layer].copper, is_inner) : 0;
            if (demand <= 0.0 || full_needs <= 0) {
                out.achieved_ratios[{net, layer}] = 1.0;
                continue;
            }
            const Islands& layer_islands = islands.at(layer);
            std::map<std::size_t, std::vector<const Item*>> from_by_island, to_by_island;
            for (const PourLoad* load : feeds)
                for (const Item* drill : load->drills)
                    if (drill->first <= layer && layer <= drill->last)
                        for (const std::size_t isl : layer_islands.under(*drill)) from_by_island[isl].push_back(drill);
            for (const PourLoad* load : draws)
                for (const Item* drill : load->drills)
                    if (drill->first <= layer && layer <= drill->last)
                        for (const std::size_t isl : layer_islands.under(*drill)) to_by_island[isl].push_back(drill);
            const bool need_from = from_by_island.empty(), need_to = to_by_island.empty();
            if ((need_from || need_to) && feed_box && draw_box) {
                for (const Item* st : net_stitches) {
                    const Point pt = centre_of(*st);
                    const Nm df = apart_from(pt, *feed_box), dd = apart_from(pt, *draw_box);
                    for (const std::size_t isl : layer_islands.under(*st)) {
                        if (need_from && df <= dd) from_by_island[isl].push_back(st);
                        else if (need_to && dd < df) to_by_island[isl].push_back(st);
                    }
                }
            }
            Nm best_has = 0;
            for (const auto& [isl, from_items] : from_by_island) {
                const auto to_it = to_by_island.find(isl);
                if (to_it == to_by_island.end() || from_items.empty() || to_it->second.empty()) continue;
                const Nm has = layer_islands.width_between(isl, from_items, to_it->second, full_needs);
                best_has = std::max(best_has, has);
            }
            out.achieved_ratios[{net, layer}] = std::clamp(static_cast<double>(best_has) / static_cast<double>(full_needs), 0.0, 1.0);
        }
    }
    return out;
}

}

