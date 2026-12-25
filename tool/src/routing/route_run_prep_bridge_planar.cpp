#include "route_run_prep_internal.hpp"

namespace schgen::route::run_detail {
namespace {

bool commit_poly(World& world, const Board& board, int net, std::size_t layer, const std::vector<Point>& pts,
                 Nm rad, std::vector<std::size_t>& added, double& len) {
    const std::size_t seg_mark = world.mark();
    std::vector<std::size_t> local;
    double local_len = 0.0;
    for (std::size_t k = 0; k + 1 < pts.size(); ++k) {
        if (pts[k] == pts[k + 1]) continue;
        const Item seg{ItemKind::track, net, layer, layer, capsule(pts[k], pts[k + 1], rad), 0, {}, 0};
        if (!within(seg.shape, board.outline, board.rules.edge_clearance) || track_crosses_split(board, seg) || world.conflict(seg)) {
            world.rollback(seg_mark);
            return false;
        }
        local.push_back(world.add(seg));
        local_len += length_of(pts[k], pts[k + 1]);
    }
    if (local.empty()) return false;
    added.insert(added.end(), local.begin(), local.end());
    len += local_len;
    return true;
}

NetBridge try_direct_planar(World& world, const BridgePlanContext& ctx, const State& st,
                            const std::vector<std::size_t>& group, std::size_t layer, Nm rad) {
    NetBridge nb;
    if (group.size() < 2) return nb;
    std::vector<std::size_t> sorted = group;
    std::sort(sorted.begin(), sorted.end(), [&](std::size_t a, std::size_t b) {
        const Point ca = st.job.terminals[a].centre, cb = st.job.terminals[b].centre;
        const Nm ua = ctx.proj_trans(ca), ub = ctx.proj_trans(cb);
        return ua != ub ? ua < ub : ctx.proj_back(ca) < ctx.proj_back(cb);
    });
    const std::size_t net_mark = world.mark();
    std::vector<std::size_t> laid_ids;
    double total_len = 0.0;
    for (std::size_t k = 0; k + 1 < sorted.size(); ++k) {
        const Point a = st.job.terminals[sorted[k]].centre;
        const Point b = st.job.terminals[sorted[k + 1]].centre;
        const std::vector<std::vector<Point>> paths = octilinear_paths(a, b);
        bool step_ok = false;
        for (const std::vector<Point>& pts : paths) {
            if (commit_poly(world, ctx.board, st.job.net, layer, pts, rad, laid_ids, total_len)) {
                step_ok = true;
                break;
            }
        }
        if (!step_ok) {
            nb.ok = false;
            break;
        }
    }
    if (nb.ok && !laid_ids.empty() && !load_of(world, laid_ids).sound) nb.ok = false;
    if (nb.ok) {
        nb.length = total_len;
        for (const std::size_t id : laid_ids) nb.copper.push_back(world.item(id));
    } else {
        world.rollback(net_mark);
        nb.copper.clear();
    }
    return nb;
}

bool try_arch_chamfer_row(World& world, const BridgePlanContext& ctx, const State& st,
                          const std::vector<std::size_t>& sorted, std::size_t layer, Nm rad, Nm dir_sign,
                          Nm arch_b, Nm ha, Nm hb, Nm ua, Nm ub, NetBridge& nb) {
    const Nm du = ub - ua;
    if (du <= 0) return false;
    const Point pa = st.job.terminals[sorted.front()].centre;
    const Point pb = st.job.terminals[sorted.back()].centre;
    const Nm c_full = std::min({ha, hb, du / 2});
    const Nm c_half = std::min({ha / 2, hb / 2, du / 2});
    const std::array chamfers{c_full, c_half, Nm{0}};
    for (const Nm ch : chamfers) {
        const std::size_t try_mark = world.mark();
        std::vector<std::size_t> laid_ids;
        double total_len = 0.0;
        std::vector<Point> pts{pa};
        if (ch > 0) {
            pts.push_back(ctx.make_pt(dir_sign * (arch_b - ch), ua));
            pts.push_back(ctx.make_pt(dir_sign * arch_b, ua + ch));
            pts.push_back(ctx.make_pt(dir_sign * arch_b, ub - ch));
            pts.push_back(ctx.make_pt(dir_sign * (arch_b - ch), ub));
        } else {
            pts.push_back(ctx.make_pt(dir_sign * arch_b, ua));
            pts.push_back(ctx.make_pt(dir_sign * arch_b, ub));
        }
        pts.push_back(pb);
        bool ok = commit_poly(world, ctx.board, st.job.net, layer, pts, rad, laid_ids, total_len);
        for (std::size_t m = 1; ok && m + 1 < sorted.size(); ++m) {
            const Point pm_c = st.job.terminals[sorted[m]].centre;
            const Point rail_pt = ctx.make_pt(dir_sign * arch_b, ctx.proj_trans(pm_c));
            ok = commit_poly(world, ctx.board, st.job.net, layer, {pm_c, rail_pt}, rad, laid_ids, total_len);
        }
        if (ok && !laid_ids.empty() && load_of(world, laid_ids).sound) {
            nb.ok = true;
            nb.length = total_len;
            for (const std::size_t id : laid_ids) nb.copper.push_back(world.item(id));
            return true;
        }
        world.rollback(try_mark);
    }
    return false;
}

bool try_arch_sidestep_row(World& world, const BridgePlanContext& ctx, const State& st,
                           const std::vector<std::size_t>& sorted, std::size_t layer, Nm rad, Nm dir_sign,
                           Nm arch_b, Nm step_h, NetBridge& nb) {
    if (sorted.size() != 2) return false;
    const Point pa = st.job.terminals[sorted.front()].centre;
    const Point pb = st.job.terminals[sorted.back()].centre;
    const Nm sx_start = ctx.clear_base + rad + static_cast<Nm>(constants::stub_step.value);
    for (const Nm side_sign : {Nm{1}, Nm{-1}}) {
        for (Nm sx = sx_start; sx <= ctx.arch_max; sx += step_h) {
            const Nm side_u = side_sign > 0 ? ctx.u_edge_hi + sx : ctx.u_edge_lo - sx;
            for (const bool step_first : {true, false}) {
                const Point p_step = step_first ? pa : pb;
                const Point p_back = step_first ? pb : pa;
                const Nm b_step = ctx.proj_back(p_step), u_back = ctx.proj_trans(p_back);
                const std::size_t try_mark = world.mark();
                std::vector<std::size_t> laid_ids;
                double total_len = 0.0;
                const std::vector<Point> pts{
                    p_step, ctx.make_pt(b_step, side_u), ctx.make_pt(dir_sign * arch_b, side_u),
                    ctx.make_pt(dir_sign * arch_b, u_back), p_back};
                if (commit_poly(world, ctx.board, st.job.net, layer, pts, rad, laid_ids, total_len) &&
                    !laid_ids.empty() && load_of(world, laid_ids).sound) {
                    nb.ok = true;
                    nb.length = total_len;
                    for (const std::size_t id : laid_ids) nb.copper.push_back(world.item(id));
                    return true;
                }
                world.rollback(try_mark);
            }
        }
    }
    return false;
}

NetBridge try_arch_planar(World& world, const BridgePlanContext& ctx, const SearchSetup& search, const State& st,
                          const std::vector<std::size_t>& group, std::size_t layer, Nm rad, bool allow_sidestep,
                          Nm dir_sign) {
    NetBridge nb;
    if (group.size() < 2) return nb;
    std::vector<std::size_t> sorted = group;
    std::sort(sorted.begin(), sorted.end(), [&](std::size_t a, std::size_t b) {
        const Point ca = st.job.terminals[a].centre, cb = st.job.terminals[b].centre;
        const Nm ua = ctx.proj_trans(ca), ub = ctx.proj_trans(cb);
        return ua != ub ? ua < ub : dir_sign * ctx.proj_back(ca) < dir_sign * ctx.proj_back(cb);
    });
    const Nm step_h = std::max(search.pitch, 2 * rad + ctx.clear_base);
    const Nm edge_ref = dir_sign >= 0 ? ctx.back_edge : ctx.front_edge;
    const Nm base_ref = dir_sign >= 0 ? ctx.back_base : ctx.front_base;
    const Nm start_b = edge_ref + ctx.clear_base + rad + static_cast<Nm>(constants::stub_step.value);
    const Nm max_b = base_ref + ctx.arch_max;
    const Point pa = st.job.terminals[sorted.front()].centre;
    const Point pb = st.job.terminals[sorted.back()].centre;
    const Nm ba = dir_sign * ctx.proj_back(pa), ua = ctx.proj_trans(pa);
    const Nm bb = dir_sign * ctx.proj_back(pb), ub = ctx.proj_trans(pb);
    for (Nm arch_b = start_b; arch_b <= max_b; arch_b += step_h) {
        const Nm ha = arch_b - ba, hb = arch_b - bb;
        if (ha <= 0 || hb <= 0) continue;
        if (try_arch_chamfer_row(world, ctx, st, sorted, layer, rad, dir_sign, arch_b, ha, hb, ua, ub, nb)) return nb;
        if (allow_sidestep && try_arch_sidestep_row(world, ctx, st, sorted, layer, rad, dir_sign, arch_b, step_h, nb))
            return nb;
    }
    nb.ok = false;
    return nb;
}

NetBridge try_back_arch_planar(World& world, const BridgePlanContext& ctx, const SearchSetup& search, const State& st,
                               const std::vector<std::size_t>& group, std::size_t layer, Nm rad, bool allow_sidestep) {
    return try_arch_planar(world, ctx, search, st, group, layer, rad, allow_sidestep, Nm{1});
}

std::pair<Nm, Nm> u_span_of(const BridgePlanContext& ctx, const State& st, const std::vector<std::size_t>& group) {
    Nm lo = std::numeric_limits<Nm>::max(), hi = std::numeric_limits<Nm>::min();
    for (const std::size_t t : group) {
        const Nm u = ctx.proj_trans(st.job.terminals[t].centre);
        lo = std::min(lo, u);
        hi = std::max(hi, u);
    }
    return {lo, hi};
}

void record_analytic(const BridgePlanContext& ctx, bool used_yield, const NetBridge& f, const NetBridge& s,
                     std::vector<BridgeCandidate>& candidates) {
    if (!f.ok || !s.ok) return;
    candidates.push_back({f, s, ctx.chosen_exit.rep1, ctx.chosen_exit.rep2, ctx.chosen_exit.tip1, ctx.chosen_exit.tip2,
                          bridge_corridor_clear(ctx, f, s), ctx.chosen_exit.chi_match, used_yield});
}

void run_overlapping_planar(World& world, const SearchSetup& search, const BridgePlanContext& ctx, bool used_yield,
                            std::size_t layer, Nm r1, Nm r2, Nm u1_lo, Nm u1_hi, Nm u2_lo, Nm u2_hi,
                            std::vector<BridgeCandidate>& candidates) {
    bool got_back_planar = false;
    {
        const std::size_t m = world.mark();
        NetBridge f = try_direct_planar(world, ctx, ctx.one, ctx.g1, layer, r1);
        NetBridge s;
        if (f.ok) s = try_back_arch_planar(world, ctx, search, ctx.two, ctx.g2, layer, r2, true);
        world.rollback(m);
        if (f.ok && s.ok) {
            record_analytic(ctx, used_yield, f, s, candidates);
            got_back_planar = true;
        }
    }
    {
        const std::size_t m = world.mark();
        NetBridge s = try_direct_planar(world, ctx, ctx.two, ctx.g2, layer, r2);
        NetBridge f;
        if (s.ok) f = try_back_arch_planar(world, ctx, search, ctx.one, ctx.g1, layer, r1, true);
        world.rollback(m);
        if (f.ok && s.ok) {
            record_analytic(ctx, used_yield, f, s, candidates);
            got_back_planar = true;
        }
    }
    if (!got_back_planar && !ctx.g1_all.empty() && !ctx.g2_all.empty()) {
        const Nm u_exit1 = ctx.proj_trans(ctx.one.job.terminals[ctx.chosen_exit.rep1].centre);
        const Nm u_exit2 = ctx.proj_trans(ctx.two.job.terminals[ctx.chosen_exit.rep2].centre);
        if (u_exit1 < u2_lo - ctx.clear_base || u_exit1 > u2_hi + ctx.clear_base) {
            const std::size_t m = world.mark();
            NetBridge f = try_arch_planar(world, ctx, search, ctx.one, ctx.g1, layer, r1, false, Nm{1});
            NetBridge s;
            if (f.ok) s = try_arch_planar(world, ctx, search, ctx.two, ctx.g2, layer, r2, false, Nm{-1});
            world.rollback(m);
            if (f.ok && s.ok) record_analytic(ctx, used_yield, f, s, candidates);
        }
        if (u_exit2 < u1_lo - ctx.clear_base || u_exit2 > u1_hi + ctx.clear_base) {
            const std::size_t m = world.mark();
            NetBridge s = try_arch_planar(world, ctx, search, ctx.two, ctx.g2, layer, r2, false, Nm{1});
            NetBridge f;
            if (s.ok) f = try_arch_planar(world, ctx, search, ctx.one, ctx.g1, layer, r1, false, Nm{-1});
            world.rollback(m);
            if (f.ok && s.ok) record_analytic(ctx, used_yield, f, s, candidates);
        }
    }
}

void run_layer_pair_planar(World& world, const SearchSetup& search, const BridgePlanContext& ctx, bool used_yield,
                           std::size_t layer, Nm r1, Nm r2, std::vector<BridgeCandidate>& candidates) {
    if (ctx.g1.size() >= 2 && ctx.g2.size() < 2) {
        const std::size_t m = world.mark();
        NetBridge f = try_direct_planar(world, ctx, ctx.one, ctx.g1, layer, r1);
        if (!f.ok) f = try_back_arch_planar(world, ctx, search, ctx.one, ctx.g1, layer, r1, true);
        world.rollback(m);
        if (f.ok) record_analytic(ctx, used_yield, f, NetBridge{}, candidates);
        return;
    }
    if (ctx.g2.size() >= 2 && ctx.g1.size() < 2) {
        const std::size_t m = world.mark();
        NetBridge s = try_direct_planar(world, ctx, ctx.two, ctx.g2, layer, r2);
        if (!s.ok) s = try_back_arch_planar(world, ctx, search, ctx.two, ctx.g2, layer, r2, true);
        world.rollback(m);
        if (s.ok) record_analytic(ctx, used_yield, NetBridge{}, s, candidates);
        return;
    }
    const auto [u1_lo, u1_hi] = u_span_of(ctx, ctx.one, ctx.g1);
    const auto [u2_lo, u2_hi] = u_span_of(ctx, ctx.two, ctx.g2);
    const bool g1_in_g2 = u2_lo <= u1_lo && u1_hi <= u2_hi && (u2_lo < u1_lo || u1_hi < u2_hi);
    const bool g2_in_g1 = u1_lo <= u2_lo && u2_hi <= u1_hi && (u1_lo < u2_lo || u2_hi < u1_hi);
    const bool separated = u1_hi < u2_lo || u2_hi < u1_lo;
    if (separated) {
        const std::size_t m = world.mark();
        NetBridge f = try_direct_planar(world, ctx, ctx.one, ctx.g1, layer, r1);
        if (!f.ok) f = try_back_arch_planar(world, ctx, search, ctx.one, ctx.g1, layer, r1, false);
        NetBridge s;
        if (f.ok) {
            s = try_direct_planar(world, ctx, ctx.two, ctx.g2, layer, r2);
            if (!s.ok) s = try_back_arch_planar(world, ctx, search, ctx.two, ctx.g2, layer, r2, false);
        }
        world.rollback(m);
        if (f.ok && s.ok) record_analytic(ctx, used_yield, f, s, candidates);
    } else if (g1_in_g2) {
        const std::size_t m = world.mark();
        NetBridge f = try_direct_planar(world, ctx, ctx.one, ctx.g1, layer, r1);
        if (!f.ok) f = try_back_arch_planar(world, ctx, search, ctx.one, ctx.g1, layer, r1, false);
        NetBridge s;
        if (f.ok) s = try_back_arch_planar(world, ctx, search, ctx.two, ctx.g2, layer, r2, true);
        world.rollback(m);
        if (f.ok && s.ok) record_analytic(ctx, used_yield, f, s, candidates);
    } else if (g2_in_g1) {
        const std::size_t m = world.mark();
        NetBridge s = try_direct_planar(world, ctx, ctx.two, ctx.g2, layer, r2);
        if (!s.ok) s = try_back_arch_planar(world, ctx, search, ctx.two, ctx.g2, layer, r2, false);
        NetBridge f;
        if (s.ok) f = try_back_arch_planar(world, ctx, search, ctx.one, ctx.g1, layer, r1, true);
        world.rollback(m);
        if (f.ok && s.ok) record_analytic(ctx, used_yield, f, s, candidates);
    } else {
        run_overlapping_planar(world, search, ctx, used_yield, layer, r1, r2, u1_lo, u1_hi, u2_lo, u2_hi, candidates);
    }
}

}

bool bridge_corridor_clear(const BridgePlanContext& ctx, const NetBridge& a, const NetBridge& b) {
    if (!ctx.has_corridor) return true;
    for (const Item& it : a.copper)
        if (touching(it.shape, ctx.corridor_shape)) return false;
    for (const Item& it : b.copper)
        if (touching(it.shape, ctx.corridor_shape)) return false;
    return true;
}

void run_analytic_planar_bridges(World& world, const SearchSetup& search, const BridgePlanContext& ctx,
                                 bool used_yield, std::vector<BridgeCandidate>& candidates) {
    for (const std::size_t layer : ctx.shared_layers)
        for (const auto& [r1, r2] : ctx.rad_tries)
            run_layer_pair_planar(world, search, ctx, used_yield, layer, r1, r2, candidates);
}

}
