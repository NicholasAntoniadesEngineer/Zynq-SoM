#include "route_run_state_internal.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>

namespace schgen::route::run_detail {

namespace {

struct BundleCand {
    double score = 0.0;
    Point hub{};
};

struct EscapeLayerSpec {
    const Board& board;
    int net = no_net;
    std::size_t pad_face = 0;
    std::size_t dst_layer = 0;
    Nm w_pad = 0;
    Nm w_dst = 0;
    Nm r_dst = 0;
    Nm vr = 0;
    const ViaKind& vk;
    Nm dam = 0;
    Nm vip_in = 0;
    Nm scan_step = 0;
    Nm max_esc = 0;
    const SearchSetup& esc_loaded;

    Nm sp1_radius(Point hub, Point vp) const {
        const Nm carry_w = carry_width(board, Item{ItemKind::track, net, pad_face, pad_face,
                                                   capsule(hub, vp, (w_pad + 1) / 2), 0, {}, 0},
                                       esc_loaded.amps);
        const Nm spoke_w = carry_w > 0 ? std::min(w_pad, carry_w) : w_pad;
        return std::max((spoke_w + 1) / 2, vk.pad / 2);
    }

    bool spoke_clear(const World& world, std::size_t layer, Point hub, Point vp, Nm rad) const {
        const Item sp{ItemKind::track, net, layer, layer, capsule(hub, vp, rad), 0, {}, 0};
        return within(sp.shape, board.outline, board.rules.edge_clearance) &&
               !world.conflict(sp) && !track_crosses_split(board, sp);
    }

    bool process_layer_spokes(World& world, std::size_t layer, bool is_pad_face, Point hub,
                              const std::vector<Point>& offsets, bool emit, Point pref_dir,
                              std::vector<std::size_t>* bundle_ids, double* bundle_len,
                              Nm* bundle_least) const {
        const Nm r_hub = is_pad_face ? sp1_radius(hub, hub) : r_dst;
        if (!emit) {
            const Item hub_disc{ItemKind::track, net, layer, layer, disc(hub, r_hub), 0, {}, 0};
            if (!within(hub_disc.shape, board.outline, board.rules.edge_clearance) || world.conflict(hub_disc)) {
                return false;
            }
        }
        std::size_t uncovered = 0;
        double min_nz_dist = std::numeric_limits<double>::infinity();
        for (const Point& off : offsets) {
            if (off.x == 0 && off.y == 0) continue;
            const Point vp{hub.x + off.x, hub.y + off.y};
            const Nm r_spoke = is_pad_face ? sp1_radius(hub, vp) : r_dst;
            const Nm r_cov = std::min(r_hub, r_spoke);
            const double dist = length_of({0, 0}, off);
            if (dist < min_nz_dist) min_nz_dist = dist;
            if (dist + static_cast<double>(vr) > static_cast<double>(r_cov)) {
                ++uncovered;
                if (!spoke_clear(world, layer, hub, vp, r_spoke)) return false;
                if (emit) {
                    const Item sp{ItemKind::track, net, layer, layer, capsule(hub, vp, r_spoke), 0, {}, 0};
                    bundle_ids->push_back(world.add(sp));
                    *bundle_len += length_of(hub, vp);
                    const Nm lw = 2 * r_spoke;
                    *bundle_least = *bundle_least == 0 ? lw : std::min(*bundle_least, lw);
                }
            }
        }
        if (uncovered == 0 && std::isfinite(min_nz_dist)) {
            if (!emit) {
                for (const Point& off : offsets) {
                    if (off.x == 0 && off.y == 0) continue;
                    const double dist = length_of({0, 0}, off);
                    if (dist > min_nz_dist + gang_anchor_tol.value) continue;
                    const Point vp{hub.x + off.x, hub.y + off.y};
                    const Nm r_spoke = is_pad_face ? sp1_radius(hub, vp) : r_dst;
                    if (spoke_clear(world, layer, hub, vp, r_spoke)) return true;
                }
                return false;
            }
            std::optional<Point> best_vp;
            Nm best_r = 0;
            double best_score = -std::numeric_limits<double>::infinity();
            for (const Point& off : offsets) {
                if (off.x == 0 && off.y == 0) continue;
                const double dist = length_of({0, 0}, off);
                if (dist > min_nz_dist + gang_anchor_tol.value) continue;
                const Point vp{hub.x + off.x, hub.y + off.y};
                const Nm r_spoke = is_pad_face ? sp1_radius(hub, vp) : r_dst;
                if (!spoke_clear(world, layer, hub, vp, r_spoke)) continue;
                const double score = (static_cast<double>(off.x) * static_cast<double>(pref_dir.x) +
                                      static_cast<double>(off.y) * static_cast<double>(pref_dir.y)) / dist;
                if (!best_vp || score > best_score) {
                    best_vp = vp;
                    best_r = r_spoke;
                    best_score = score;
                }
            }
            if (!best_vp) return false;
            const Item sp{ItemKind::track, net, layer, layer, capsule(hub, *best_vp, best_r), 0, {}, 0};
            bundle_ids->push_back(world.add(sp));
            *bundle_len += length_of(hub, *best_vp);
            const Nm lw = 2 * best_r;
            *bundle_least = *bundle_least == 0 ? lw : std::min(*bundle_least, lw);
        }
        return true;
    }
};

bool find_outer_pad(const World& world, const std::vector<std::size_t>& group_ids,
                    bool require_small, Nm small_lim, std::size_t& out_face, Point& out_pt) {
    const Board& b = world.board();
    for (const std::size_t gid : group_ids) {
        if (!world.present(gid)) continue;
        const Item& it = world.item(gid);
        if (it.kind != ItemKind::pad || it.first != it.last) continue;
        if (it.first != 0 && it.first + 1 != b.rules.layers.size()) continue;
        const Box pb = it.shape.bound();
        if (!require_small || std::min(pb.x1 - pb.x0, pb.y1 - pb.y0) < small_lim) {
            out_face = it.first;
            out_pt = centre_of(it);
            return true;
        }
    }
    return false;
}

std::vector<char> layer_signal_mask(const World& world, int net, const std::vector<std::size_t>& ids) {
    const Board& b = world.board();
    std::vector<char> has(b.rules.layers.size(), 0);
    for (const std::size_t id : ids) {
        if (!world.present(id)) continue;
        const Item& it = world.item(id);
        if (it.kind == ItemKind::keepout || it.sense) continue;
        for (std::size_t l = it.first; l <= it.last && l < has.size(); ++l) {
            if (b.rules.layers[l].kind == LayerKind::signal && b.routable(net, l)) has[l] = 1;
        }
    }
    return has;
}

std::vector<std::pair<std::size_t, std::size_t>> build_gang_shapes(std::size_t gang_need) {
    const std::size_t cols = static_cast<std::size_t>(std::ceil(std::sqrt(static_cast<double>(gang_need))));
    const std::size_t rows = (gang_need + cols - 1) / cols;
    std::vector<std::pair<std::size_t, std::size_t>> shapes;
    const auto add_shape = [&](std::size_t c, std::size_t r) {
        for (const auto& s : shapes) {
            if (s.first == c && s.second == r) return;
        }
        shapes.emplace_back(c, r);
    };
    if (gang_need < static_cast<std::size_t>(small_pad_linear_gang_max.value)) {
        add_shape(gang_need, 1);
        add_shape(1, gang_need);
        add_shape(cols, rows);
    } else {
        add_shape(cols, rows);
        add_shape(rows, cols);
        if (gang_need <= static_cast<std::size_t>(small_pad_linear_gang_max.value)) {
            add_shape(gang_need, 1);
            add_shape(1, gang_need);
        }
    }
    return shapes;
}

std::vector<BundleCand> scan_ring_candidates(World& world, const EscapeLayerSpec& spec, Point pad_pt, Point far_pt,
                                           Nm min_r, Nm max_r, Nm step_nm, bool exclusive_min,
                                           const std::vector<Point>& offsets) {
    std::vector<BundleCand> cands;
    const std::int64_t span_n = max_r / std::max<Nm>(1, step_nm);
    for (std::int64_t gy = -span_n; gy <= span_n; ++gy) {
        for (std::int64_t gx = -span_n; gx <= span_n; ++gx) {
            if (!spec.board.rules.pad_vias && gx == 0 && gy == 0) continue;
            const Point hub{pad_pt.x + static_cast<Nm>(gx) * step_nm, pad_pt.y + static_cast<Nm>(gy) * step_nm};
            const double d_pad = length_of(pad_pt, hub);
            if ((exclusive_min ? d_pad <= static_cast<double>(min_r) : d_pad < static_cast<double>(min_r)) ||
                d_pad > static_cast<double>(max_r)) {
                continue;
            }
            bool ok = true;
            for (const Point& off : offsets) {
                const Point vp{hub.x + off.x, hub.y + off.y};
                const Item v_it = via(spec.board, spec.net, vp);
                if (!within(v_it.shape, spec.board.outline, spec.board.rules.edge_clearance) ||
                    world.conflict(v_it) || !world.has_pad_mask_dam(v_it, spec.dam, spec.vip_in) ||
                    !via_vip_inset_ok(world, v_it)) {
                    ok = false;
                    break;
                }
            }
            if (ok && (!spec.process_layer_spokes(world, spec.pad_face, true, hub, offsets, false, {}, nullptr, nullptr, nullptr) ||
                       !spec.process_layer_spokes(world, spec.dst_layer, false, hub, offsets, false, {}, nullptr, nullptr, nullptr))) {
                ok = false;
            }
            if (ok) cands.push_back({d_pad + length_of(hub, far_pt) / 2.0, hub});
        }
    }
    std::sort(cands.begin(), cands.end(), [](const BundleCand& a, const BundleCand& b_c) { return a.score < b_c.score; });
    return cands;
}

std::vector<Point> collect_ring_hubs(World& world, const EscapeLayerSpec& spec, Point pad_pt, Point far_pt,
                                     Nm min_r, Nm max_r, Nm step_nm, bool exclusive_min,
                                     std::size_t site_cap, const std::vector<Point>& offsets) {
    const std::vector<BundleCand> cands = scan_ring_candidates(world, spec, pad_pt, far_pt, min_r, max_r, step_nm, exclusive_min, offsets);
    std::vector<Point> picked_hubs;
    std::vector<Point> rejected_hubs;
    std::size_t pour_rejects = 0;
    const std::size_t max_pour_probes = static_cast<std::size_t>(constants::escape_max_pour_probes.value);
    for (const BundleCand& bc : cands) {
        if (picked_hubs.size() >= site_cap) break;
        if (std::any_of(picked_hubs.begin(), picked_hubs.end(), [&](Point h) {
                return length_of(h, bc.hub) < 2.0 * static_cast<double>(spec.vk.pad);
            })) {
            continue;
        }
        if (std::any_of(rejected_hubs.begin(), rejected_hubs.end(), [&](Point h) {
                return length_of(h, bc.hub) <= static_cast<double>(spec.vk.pad);
            })) {
            continue;
        }
        std::vector<Item> gang_vias;
        gang_vias.reserve(offsets.size());
        for (const Point& off : offsets) gang_vias.push_back(via(spec.board, spec.net, {bc.hub.x + off.x, bc.hub.y + off.y}));
        if (!world.pours_admit_group(gang_vias)) {
            rejected_hubs.push_back(bc.hub);
            if (++pour_rejects >= max_pour_probes) break;
            continue;
        }
        picked_hubs.push_back(bc.hub);
    }
    return picked_hubs;
}

bool route_escape_leg2(SignalCtx& ctx, const EscapeLayerSpec& spec, const std::vector<std::size_t>& bundle_ids,
                       const std::vector<std::size_t>& far_side, SearchResult& leg2,
                       std::vector<std::size_t>& leg2_ids) {
    const auto run_leg2 = [&](bool force_surface) {
        SearchSetup far_s = spec.esc_loaded;
        if (force_surface) far_s.surface = true;
        far_s.narrowest = true;
        far_s.need_blockers = false;
        far_s.budget = std::min(far_s.budget, static_cast<std::size_t>(constants::escape_leg_budget.value));
        return lay_jointly(ctx.world, far_s, [&](const SearchSetup& wanted) {
            SearchResult r = find_path(ctx.world, wanted, ctx.job.net, bundle_ids, far_side);
            ctx.opened += r.opened;
            return r;
        }, leg2, false, leg2_ids, [&](const SearchResult& laid_res) {
            return foreign_nets(ctx.world, ctx.job.net, laid_res).empty();
        }, false, nullptr, ctx.load_floor, std::size_t{2});
    };
    bool ok = run_leg2(true);
    if (!ok && !leg2.spurned && (!leg2.path || !foreign_nets(ctx.world, ctx.job.net, leg2).empty())) {
        leg2_ids.clear();
        ok = run_leg2(false);
    }
    return ok && leg2.path && foreign_nets(ctx.world, ctx.job.net, leg2).empty();
}

bool place_hub_bundle(SignalCtx& ctx, const EscapeLayerSpec& spec, Point pad_pt, Point far_pt, Point hub,
                      const std::vector<Point>& offsets, std::vector<std::size_t>& bundle_ids,
                      double& bundle_len, Nm& bundle_least) {
    const Point pad_pref{hub.x - pad_pt.x, hub.y - pad_pt.y};
    const Point far_pref{far_pt.x - hub.x, far_pt.y - hub.y};
    if (!spec.process_layer_spokes(ctx.world, spec.pad_face, true, hub, offsets, true, pad_pref,
                                   &bundle_ids, &bundle_len, &bundle_least) ||
        !spec.process_layer_spokes(ctx.world, spec.dst_layer, false, hub, offsets, true, far_pref,
                                   &bundle_ids, &bundle_len, &bundle_least)) {
        return false;
    }
    std::vector<Item> bundle_vias;
    bundle_vias.reserve(offsets.size());
    for (const Point& off : offsets) {
        const Item v_it = via(spec.board, ctx.job.net, {hub.x + off.x, hub.y + off.y});
        if (ctx.world.conflict(v_it) || !ctx.world.via_connects_plane(v_it)) return false;
        bundle_vias.push_back(v_it);
    }
    if (!ctx.world.pours_admit_group(bundle_vias)) return false;
    for (const Item& v_it : bundle_vias) {
        if (ctx.world.conflict(v_it)) return false;
        bundle_ids.push_back(ctx.world.add(v_it));
    }
    return true;
}

bool route_escape_leg1(SignalCtx& ctx, const EscapeLayerSpec& spec, const std::vector<std::size_t>& small_side,
                       const std::vector<std::size_t>& bundle_ids, SearchResult& leg1,
                       std::vector<std::size_t>& leg1_ids) {
    for (const std::size_t sid : small_side) {
        if (!ctx.world.present(sid)) continue;
        const Item& si = ctx.world.item(sid);
        for (const std::size_t bid : bundle_ids) {
            if (!ctx.world.present(bid)) continue;
            const Item& bi = ctx.world.item(bid);
            if (bi.first <= spec.pad_face && bi.last >= spec.pad_face &&
                si.first <= spec.pad_face && si.last >= spec.pad_face && touching(si.shape, bi.shape)) {
                return true;
            }
        }
    }
    SearchSetup esc_s = spec.esc_loaded;
    esc_s.surface = true;
    esc_s.narrowest = true;
    esc_s.need_blockers = false;
    esc_s.budget = std::min(esc_s.budget, static_cast<std::size_t>(constants::probe_budget.value));
    esc_s.margin = std::min(esc_s.margin, 2 * spec.max_esc);
    leg1 = find_path(ctx.world, esc_s, ctx.job.net, small_side, bundle_ids);
    ctx.opened += leg1.opened;
    Refusal ref1;
    return leg1.path && foreign_nets(ctx.world, ctx.job.net, leg1).empty() &&
           commit(ctx.world, *leg1.path, leg1_ids, ref1);
}

bool try_escape_hub_bundle(SignalCtx& ctx, const EscapeLayerSpec& spec, Point pad_pt, Point far_pt, Point hub,
                           const std::vector<Point>& offsets, std::size_t gang_need,
                           const std::vector<std::size_t>& small_side, const std::vector<std::size_t>& far_side,
                           PickAttemptState& attempt, bool& leg2_exhausted) {
    leg2_exhausted = false;
    const std::size_t esc_mark = ctx.world.mark();
    std::vector<std::size_t> bundle_ids, leg1_ids, leg2_ids;
    double bundle_len = 0.0;
    Nm bundle_least = 0;
    if (!place_hub_bundle(ctx, spec, pad_pt, far_pt, hub, offsets, bundle_ids, bundle_len, bundle_least)) {
        ctx.world.rollback(esc_mark);
        return false;
    }
    SearchResult leg1, leg2;
    if (!route_escape_leg1(ctx, spec, small_side, bundle_ids, leg1, leg1_ids)) {
        ctx.world.rollback(esc_mark);
        return false;
    }
    if (!route_escape_leg2(ctx, spec, bundle_ids, far_side, leg2, leg2_ids)) {
        leg2_exhausted = leg2.exhausted;
        ctx.world.rollback(esc_mark);
        return false;
    }
    std::vector<std::size_t> all_esc = bundle_ids;
    all_esc.insert(all_esc.end(), leg1_ids.begin(), leg1_ids.end());
    all_esc.insert(all_esc.end(), leg2_ids.begin(), leg2_ids.end());
    if (!load_of(ctx.world, all_esc, BranchCluster::growing, ctx.load_floor).sound) {
        ctx.world.rollback(esc_mark);
        return false;
    }
    Path merged_path;
    merged_path.length = bundle_len + (leg1.path ? leg1.path->length : 0.0) + leg2.path->length;
    merged_path.vias = gang_need + (leg1.path ? leg1.path->vias : std::size_t{0}) + leg2.path->vias;
    Nm lw = bundle_least;
    for (const Nm cand_w : {leg1.path ? leg1.path->least_width : Nm{0}, leg2.path->least_width}) {
        if (cand_w > 0) lw = lw == 0 ? cand_w : std::min(lw, cand_w);
    }
    merged_path.least_width = lw;
    for (const std::size_t eid : all_esc) merged_path.items.push_back(ctx.world.item(eid));
    attempt.found.path = std::move(merged_path);
    attempt.added = std::move(all_esc);
    attempt.laid = true;
    return true;
}

void try_escape_target_layer(SignalCtx& ctx, const EscapeLayerSpec& spec, Point pad_pt, Point far_pt,
                             std::size_t gang_need, const std::vector<std::pair<std::size_t, std::size_t>>& shapes,
                             const std::vector<std::size_t>& small_side, const std::vector<std::size_t>& far_side,
                             std::size_t max_total_hubs, std::size_t& total_hubs_tried, PickAttemptState& attempt) {
    const double v_pitch = static_cast<double>(spec.vk.drill + spec.board.rules.hole_spacing);
    const std::size_t max_sites = static_cast<std::size_t>(small_pad_escape_sites.value);
    std::size_t exhausted_hubs_on_layer = 0;
    for (const bool outer_ring : {false, true}) {
        if (attempt.laid || total_hubs_tried >= max_total_hubs || exhausted_hubs_on_layer >= 2) break;
        const Nm ring_min = outer_ring ? spec.max_esc : (spec.board.rules.pad_vias ? Nm{0} : spec.vk.pad);
        const Nm ring_max = outer_ring ? 2 * spec.max_esc : spec.max_esc;
        const Nm ring_step = outer_ring ? 2 * spec.scan_step : spec.scan_step;
        const std::size_t ring_cap = outer_ring ? std::max<std::size_t>(1, max_sites / 2) : max_sites;
        for (const auto& [scols, srows] : shapes) {
            if (attempt.laid || total_hubs_tried >= max_total_hubs || exhausted_hubs_on_layer >= 2) break;
            std::vector<Point> offsets;
            for (std::size_t vi = 0; vi < gang_need; ++vi) {
                const double ax = (static_cast<double>(vi % scols) - static_cast<double>(scols - 1) / 2.0) * v_pitch;
                const double ay = (static_cast<double>(vi / scols) - static_cast<double>(srows - 1) / 2.0) * v_pitch;
                offsets.push_back({static_cast<Nm>(std::llround(ax)), static_cast<Nm>(std::llround(ay))});
            }
            const std::vector<Point> picked_hubs = collect_ring_hubs(
                ctx.world, spec, pad_pt, far_pt, ring_min, ring_max, ring_step, outer_ring, ring_cap, offsets);
            for (const Point hub : picked_hubs) {
                if (total_hubs_tried >= max_total_hubs || exhausted_hubs_on_layer >= 2) break;
                ++total_hubs_tried;
                bool leg2_exhausted = false;
                if (try_escape_hub_bundle(ctx, spec, pad_pt, far_pt, hub, offsets, gang_need,
                                          small_side, far_side, attempt, leg2_exhausted)) {
                    return;
                }
                if (leg2_exhausted) ++exhausted_hubs_on_layer;
            }
        }
    }
}

void escape_side_to_targets(SignalCtx& ctx, std::size_t pick, const SearchSetup& esc_loaded,
                           std::size_t gang_need, const std::vector<std::pair<std::size_t, std::size_t>>& shapes,
                           std::size_t pad_face, Point pad_pt, const std::vector<std::size_t>& small_side,
                           const std::vector<std::size_t>& far_side, std::size_t max_total_hubs,
                           std::size_t& total_hubs_tried, PickAttemptState& attempt) {
    const Board& b = ctx.world.board();
    const NetClass& nc = b.rules.classes[ctx.net_entry.net_class];
    const ViaKind& vk = b.rules.vias[nc.via];
    Point far_pt = ctx.job.terminals[pick].centre;
    for (const std::size_t fid : far_side) {
        if (ctx.world.present(fid)) {
            far_pt = centre_of(ctx.world.item(fid));
            break;
        }
    }
    std::vector<std::size_t> target_layers;
    const std::size_t opp_outer = pad_face == 0 ? b.rules.layers.size() - 1 : std::size_t{0};
    if (opp_outer != pad_face && b.routable(ctx.job.net, opp_outer)) target_layers.push_back(opp_outer);
    for (std::size_t l = 0; l < b.rules.layers.size(); ++l) {
        if (l != pad_face && l != opp_outer && b.rules.layers[l].kind == LayerKind::signal && b.routable(ctx.job.net, l)) {
            target_layers.push_back(l);
        }
    }
    for (const std::size_t dst_layer : target_layers) {
        if (attempt.laid || total_hubs_tried >= max_total_hubs) break;
        const Nm w_pad = std::max({nc.track, ctx.net_entry.min_track, esc_loaded.min_track,
                                   b.rules.layers[pad_face].copper > 0 ? width_for(esc_loaded.amps, b.rules.layers[pad_face].copper, false) : Nm{0}});
        const Nm w_dst = std::max({nc.track, ctx.net_entry.min_track, esc_loaded.min_track,
                                   b.rules.layers[dst_layer].copper > 0
                                       ? width_for(esc_loaded.amps, b.rules.layers[dst_layer].copper, dst_layer > 0 && dst_layer + 1 < b.rules.layers.size())
                                       : Nm{0}});
        const EscapeLayerSpec spec{
            b, ctx.job.net, pad_face, dst_layer, w_pad, w_dst,
            std::max((w_dst + 1) / 2, vk.pad / 2), vk.pad / 2, vk,
            static_cast<Nm>(constants::pad_mask_dam.value),
            esc_loaded.strict_dam ? static_cast<Nm>(constants::vip_edge_inset.value) : Nm{0},
            std::max(ctx.setup.search.pitch * 2, vk.pad),
            static_cast<Nm>(small_pad_escape_reach.value),
            esc_loaded
        };
        try_escape_target_layer(ctx, spec, pad_pt, far_pt, gang_need, shapes, small_side, far_side,
                                max_total_hubs, total_hubs_tried, attempt);
    }
}

}

std::size_t signal_gang_need(const Board& board, const Net& net_entry, const SearchSetup& s) {
    const NetClass& nc = board.rules.classes[net_entry.net_class];
    const ViaKind& vk = board.rules.vias[nc.via];
    const bool s_bulk_gang = !s.allow_single_bulk_via && net_entry.bulk && s.sense.empty() &&
                             (s.amps >= constants::power_redundant_via_amps.value ||
                              s.min_track >= static_cast<Nm>(constants::bulk_rail_min_track.value));
    return std::max(s.amps > 0.0 ? vias_for(s.amps, vk.drill) : std::size_t{1},
                    s_bulk_gang ? static_cast<std::size_t>(constants::bulk_rail_min_vias.value) : std::size_t{1});
}

void try_small_pad_escape(SignalCtx& ctx, SignalGoalsCache& goals_cache, std::size_t pick,
                          const std::vector<std::size_t>& ends, const SearchSetup& esc_loaded_in,
                          PickAttemptState& attempt) {
    const std::size_t gang_need = signal_gang_need(ctx.world.board(), ctx.net_entry, esc_loaded_in);
    if (gang_need < 2) return;
    SearchSetup esc_loaded = esc_loaded_in;
    esc_loaded.min_track = std::min(esc_loaded.min_track, ctx.setup.search.min_track);
    const Board& b = ctx.world.board();
    const Nm small_lim = static_cast<Nm>(small_pad_gang_span.value);
    const std::vector<std::size_t> capable_tree = goals_cache.goals_for(esc_loaded.amps);
    std::size_t ends_face = 0, tree_face = 0;
    Point ends_pt{}, tree_pt{};
    const bool small_ends = find_outer_pad(ctx.world, ends, true, small_lim, ends_face, ends_pt);
    const bool small_tree = find_outer_pad(ctx.world, capable_tree, true, small_lim, tree_face, tree_pt);
    const std::vector<char> ends_layers = layer_signal_mask(ctx.world, ctx.job.net, ends);
    const std::vector<char> tree_layers = layer_signal_mask(ctx.world, ctx.job.net, capable_tree);
    bool shares_copper_layer = false;
    for (std::size_t l = 0; l < b.rules.layers.size(); ++l) {
        if (ends_layers[l] && tree_layers[l]) {
            shares_copper_layer = true;
            break;
        }
    }
    if (small_ends || small_tree) {
        const bool prev_walled = attempt.walled;
        const bool prev_fenced = attempt.fenced;
        SearchSetup planar = esc_loaded;
        planar.surface = true;
        planar.narrowest = true;
        std::vector<std::size_t> goals_now = capable_tree;
        SearchResult p_res = seek_signal_path(ctx, planar, ends, goals_now, attempt.walled, attempt.fenced);
        if (settle_signal_path(ctx, goals_cache, ends, goals_now, planar, p_res,
                               attempt.added, attempt.walled, attempt.fenced)) {
            attempt.found = std::move(p_res);
            attempt.laid = true;
            return;
        }
        attempt.walled = prev_walled;
        attempt.fenced = prev_fenced;
    }
    const bool cross_layer_gang = !shares_copper_layer;
    const bool outer_ends = small_ends || (cross_layer_gang && find_outer_pad(ctx.world, ends, false, small_lim, ends_face, ends_pt));
    const bool outer_tree = small_tree || (cross_layer_gang && find_outer_pad(ctx.world, capable_tree, false, small_lim, tree_face, tree_pt));
    if ((!outer_ends && !outer_tree) || b.rules.layers.size() < 2) return;
    std::vector<bool> sides = (outer_ends && outer_tree) ? std::vector<bool>{true, false} : std::vector<bool>{outer_ends};
    std::size_t total_hubs_tried = 0;
    const std::size_t max_total_hubs = static_cast<std::size_t>(constants::escape_max_total_hubs.value);
    const std::vector<std::pair<std::size_t, std::size_t>> shapes = build_gang_shapes(gang_need);
    for (const bool escape_ends : sides) {
        if (attempt.laid || total_hubs_tried >= max_total_hubs) break;
        escape_side_to_targets(ctx, pick, esc_loaded, gang_need, shapes,
                               escape_ends ? ends_face : tree_face, escape_ends ? ends_pt : tree_pt,
                               escape_ends ? ends : capable_tree, escape_ends ? capable_tree : ends,
                               max_total_hubs, total_hubs_tried, attempt);
    }
}

}
