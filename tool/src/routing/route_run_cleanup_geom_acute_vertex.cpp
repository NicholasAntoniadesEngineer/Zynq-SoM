#include "route_run_cleanup_internal.hpp"

namespace schgen::route::run_detail {

static bool try_delete_acute_edge(CleanupSession& session, std::size_t edge_id,
                                  std::set<std::size_t>& touched, bool& healed_v, bool& pass_changed) {
    World& world = session.world;
    const double cycle_lim = constants::cycle_prune_limit.value;
    if (edge_id < session.audit.fixed_count || !world.present(edge_id) ||
        session.owned_set.count(edge_id) == 0 || session.audit.coupled_ids.count(edge_id) != 0)
        return false;
    const Item edge_it = world.item(edge_id);
    if (edge_it.kind != ItemKind::track || edge_it.shape.count < 2) return false;
    const Point q0 = edge_it.shape.core[0], q1 = edge_it.shape.core[1];
    if (q0 != q1 && length_of(q0, q1) > cycle_lim) return false;
    const std::size_t acute_before =
        count_acute_at(world, session.net, q0, edge_it.first, edge_it) +
        (q0 == q1 ? std::size_t{0} : count_acute_at(world, session.net, q1, edge_it.first, edge_it));
    if (acute_before == 0) return false;
    const std::size_t mark = world.mark();
    world.remove(edge_id);
    const std::size_t acute_after =
        count_acute_at(world, session.net, q0, edge_it.first, edge_it) +
        (q0 == q1 ? std::size_t{0} : count_acute_at(world, session.net, q1, edge_it.first, edge_it));
    if (acute_after < acute_before && session.audit.net_sound_for({edge_id})) {
        session.record_gone(edge_id);
        touched.insert(edge_id);
        session.state_changed = true;
        ++session.changes;
        healed_v = true;
        pass_changed = true;
        return true;
    }
    world.rollback(mark);
    return false;
}

static bool try_unanchored_two_leg_cutback(CleanupSession& session, std::size_t layer, Point v,
                                           std::size_t e1, std::size_t e2,
                                           const Item& it1, const Item& it2, Point a, Point b,
                                           std::set<std::size_t>& touched) {
    const World& world = session.world;
    const std::size_t cut_steps = static_cast<std::size_t>(constants::acute_cutback_steps.value);
    for (std::size_t k = cut_steps; k >= 1; --k) {
        const double frac = static_cast<double>(k) / static_cast<double>(cut_steps);
        for (std::size_t swap = 0; swap < 2; ++swap) {
            const std::size_t eA = swap == 0 ? e1 : e2, eB = swap == 0 ? e2 : e1;
            const Item& itA = swap == 0 ? it1 : it2;
            const Item& itB = swap == 0 ? it2 : it1;
            const Point ptA = swap == 0 ? a : b, ptB = swap == 0 ? b : a;
            const double lA = length_of(v, ptA), lB = length_of(v, ptB);
            const double d2 = frac * std::min(lA, lB);
            const Point p2 = (k == cut_steps && lB <= lA)
                                 ? ptB
                                 : Point{v.x + static_cast<Nm>(std::llround(static_cast<double>(ptB.x - v.x) * d2 / lB)),
                                         v.y + static_cast<Nm>(std::llround(static_cast<double>(ptB.y - v.y) * d2 / lB))};
            const Point p1 = project_along_leg(v, ptA, p2, true);
            if (p1 == v || p2 == v) continue;
            if (ptA != p1 && p1 != p2 && dot128(p1, ptA, p1, p2) > 0) continue;
            if (p1 != p2 && p2 != ptB && dot128(p2, p1, p2, ptB) > 0) continue;
            const Point first_after_a = ptA != p1 ? p1 : (p1 != p2 ? p2 : ptB);
            const Point last_before_b = ptB != p2 ? p2 : (p1 != p2 ? p1 : ptA);
            if (first_after_a != ptA &&
                !no_acute_at(world, session.net, ptA, first_after_a, layer, itA, eA, eB, false))
                continue;
            if (last_before_b != ptB &&
                !no_acute_at(world, session.net, ptB, last_before_b, layer, itB, eA, eB, false))
                continue;
            std::vector<Item> pieces;
            if (ptA != p1) pieces.push_back(make_track_seg(itA, ptA, p1, itA.shape.radius));
            if (p1 != p2) pieces.push_back(make_track_seg(itA, p1, p2, std::max(itA.shape.radius, itB.shape.radius)));
            if (p2 != ptB) pieces.push_back(make_track_seg(itB, p2, ptB, itB.shape.radius));
            if (commit_replace_acute(session, {eA, eB}, pieces, true)) {
                touched.insert(eA);
                touched.insert(eB);
                return true;
            }
        }
    }
    return false;
}

static bool try_cutback_step_with_oct(CleanupSession& session, std::size_t layer, Point v,
                                      std::size_t e_long, std::size_t e_short,
                                      const Item& it_long, const Item& it_short,
                                      Point pt_long, Point pt_short, Point p1, Point p2,
                                      bool replace_long, std::set<std::size_t>& touched) {
    const World& world = session.world;
    if (p1 == v || p2 == v) return false;
    if (!replace_long && p1 != pt_long && session.audit.coupled_ids.count(e_long) != 0) return false;
    if (p1 != p2 && dot128(p1, v, p1, p2) > 0) return false;
    if (pt_long != p1 && p1 != p2 && dot128(p1, pt_long, p1, p2) > 0) return false;
    if (p1 != p2 && p2 != pt_short && dot128(p2, p1, p2, pt_short) > 0) return false;
    const Point short_next = pt_short != p2 ? p2 : p1;
    if (short_next != pt_short &&
        !no_acute_at(world, session.net, pt_short, short_next, layer, it_short, e_long, e_short, false))
        return false;
    if (p1 == pt_long && p1 != p2 &&
        !no_acute_at(world, session.net, pt_long, p2, layer, it_long, e_long, e_short, false))
        return false;
    if (p1 != p2 && !no_acute_at(world, session.net, p1, p2, layer, it_short, e_long, e_short, false))
        return false;
    std::vector<std::size_t> remove_ids = replace_long ? std::vector<std::size_t>{e_long, e_short}
                                                       : std::vector<std::size_t>{e_short};
    std::vector<Item> pieces;
    if (replace_long) {
        if (pt_long != p1) pieces.push_back(make_track_seg(it_long, pt_long, p1, it_long.shape.radius));
        if (p1 != v) pieces.push_back(make_track_seg(it_long, p1, v, std::max(it_long.shape.radius, it_short.shape.radius)));
    }
    if (pt_short != p2) pieces.push_back(make_track_seg(it_short, pt_short, p2, it_short.shape.radius));
    if (p2 != p1) pieces.push_back(make_track_seg(it_short, p2, p1, it_short.shape.radius));
    if (commit_replace_acute(session, remove_ids, pieces, true)) {
        if (replace_long) touched.insert(e_long);
        touched.insert(e_short);
        return true;
    }
    if (p2 == p1) return false;
    for (const std::vector<Point>& pts : octilinear_paths(p2, p1)) {
        if (pts.size() <= 2) continue;
        const Point first_knee = pts[1], last_knee = pts[pts.size() - 2];
        if (pt_short != p2 && dot128(p2, pt_short, p2, first_knee) > 0) continue;
        if (pt_short == p2 &&
            !no_acute_at(world, session.net, pt_short, first_knee, layer, it_short, e_long, e_short, false))
            continue;
        if (dot128(p1, v, p1, last_knee) > 0) continue;
        if (pt_long != p1 && dot128(p1, pt_long, p1, last_knee) > 0) continue;
        if (p1 == pt_long &&
            !no_acute_at(world, session.net, pt_long, last_knee, layer, it_long, e_long, e_short, false))
            continue;
        std::vector<Item> oct_pieces;
        if (replace_long) {
            if (pt_long != p1) oct_pieces.push_back(make_track_seg(it_long, pt_long, p1, it_long.shape.radius));
            if (p1 != v)
                oct_pieces.push_back(make_track_seg(it_long, p1, v, std::max(it_long.shape.radius, it_short.shape.radius)));
        }
        if (pt_short != p2) oct_pieces.push_back(make_track_seg(it_short, pt_short, p2, it_short.shape.radius));
        for (std::size_t m = 0; m + 1 < pts.size(); ++m) {
            if (pts[m] != pts[m + 1])
                oct_pieces.push_back(make_track_seg(it_short, pts[m], pts[m + 1], it_short.shape.radius));
        }
        if (no_acute_at(world, session.net, p1, last_knee, layer, it_short, e_long, e_short, false) &&
            commit_replace_acute(session, remove_ids, oct_pieces, true)) {
            if (replace_long) touched.insert(e_long);
            touched.insert(e_short);
            return true;
        }
    }
    return false;
}

static bool try_clamped_micro_bevel(CleanupSession& session, std::size_t layer, Point v,
                                    std::size_t e_long, std::size_t e_short,
                                    const Item& it_long, const Item& it_short,
                                    Point pt_long, Point pt_short, Point p2,
                                    std::set<std::size_t>& touched) {
    const World& world = session.world;
    const double micro_lim = constants::micro_seg_collapse.value;
    const double l_long = length_of(v, pt_long);
    if (l_long < micro_lim || p2 == v) return false;
    const double ux = static_cast<double>(pt_long.x - v.x) / l_long;
    const double uy = static_cast<double>(pt_long.y - v.y) / l_long;
    const double d_clamp = micro_lim + constants::sub_micron_seg_limit.value;
    const Point p1c = l_long <= 2.0 * micro_lim
                          ? pt_long
                          : Point{v.x + static_cast<Nm>(std::llround(ux * d_clamp)),
                                  v.y + static_cast<Nm>(std::llround(uy * d_clamp))};
    if (p1c == pt_long && try_cutback_step_with_oct(session, layer, v, e_long, e_short, it_long, it_short,
                                                    pt_long, pt_short, p1c, p2, true, touched))
        return true;
    const double wx = static_cast<double>(p2.x - v.x), wy = static_cast<double>(p2.y - v.y);
    const double proj = wx * ux + wy * uy;
    const double px = wx - proj * ux, py = wy - proj * uy;
    const double h = std::hypot(px, py);
    if (h < 2.0 * micro_lim) return false;
    const double nx = px / h, ny = py / h;
    const Point mid{p1c.x + static_cast<Nm>(std::llround(nx * h * 0.5)),
                    p1c.y + static_cast<Nm>(std::llround(ny * h * 0.5))};
    std::vector<Point> p1_cands{p1c};
    if (p1c != pt_long) {
        const double nudge = constants::sub_micron_seg_limit.value;
        p1_cands.push_back({p1c.x - static_cast<Nm>(std::llround(nx * nudge)),
                            p1c.y - static_cast<Nm>(std::llround(ny * nudge))});
    }
    for (const Point& p1_try : p1_cands) {
        if (p1_try == v || mid == p1_try || mid == p2) continue;
        if (dot128(p1_try, v, p1_try, mid) > 0) continue;
        if (p1_try != pt_long && dot128(p1_try, pt_long, p1_try, mid) > 0) continue;
        if (dot128(mid, p1_try, mid, p2) > 0) continue;
        if (p2 != pt_short && dot128(p2, mid, p2, pt_short) > 0) continue;
        if (p2 == pt_short && !no_acute_at(world, session.net, pt_short, mid, layer, it_short, e_long, e_short, false))
            continue;
        if (p1_try == pt_long && !no_acute_at(world, session.net, pt_long, mid, layer, it_long, e_long, e_short, false))
            continue;
        if (!no_acute_at(world, session.net, p1_try, mid, layer, it_short, e_long, e_short, false)) continue;
        std::vector<Item> pieces;
        if (pt_long != p1_try) pieces.push_back(make_track_seg(it_long, pt_long, p1_try, it_long.shape.radius));
        pieces.push_back(make_track_seg(it_long, p1_try, v, std::max(it_long.shape.radius, it_short.shape.radius)));
        pieces.push_back(make_track_seg(it_short, p1_try, mid, it_short.shape.radius));
        pieces.push_back(make_track_seg(it_short, mid, p2, it_short.shape.radius));
        if (p2 != pt_short) pieces.push_back(make_track_seg(it_short, p2, pt_short, it_short.shape.radius));
        if (commit_replace_acute(session, {e_long, e_short}, pieces, true)) {
            touched.insert(e_long);
            touched.insert(e_short);
            return true;
        }
    }
    return false;
}

static bool try_diag_to_axis_perp_heal(CleanupSession& session, std::size_t layer, Point v,
                                       std::size_t e_diag, const Item& it_diag,
                                       Point pt_diag, Point pt_axis, std::set<std::size_t>& touched) {
    if (pt_diag.x == v.x || pt_diag.y == v.y) return false;
    const bool horiz = pt_axis.y == v.y && pt_axis.x != v.x;
    const bool vert = pt_axis.x == v.x && pt_axis.y != v.y;
    if (!horiz && !vert) return false;
    const World& world = session.world;
    const std::size_t cut_steps = static_cast<std::size_t>(constants::acute_cutback_steps.value);
    for (std::size_t k = cut_steps; k >= 1; --k) {
        const double frac = static_cast<double>(k) / static_cast<double>(cut_steps);
        const Point q = k == cut_steps
                            ? pt_diag
                            : Point{v.x + static_cast<Nm>(std::llround(static_cast<double>(pt_diag.x - v.x) * frac)),
                                    v.y + static_cast<Nm>(std::llround(static_cast<double>(pt_diag.y - v.y) * frac))};
        if (q == v) continue;
        const Point knee = horiz ? Point{v.x, q.y} : Point{q.x, v.y};
        if (knee == v || knee == q) continue;
        if (!no_acute_at(world, session.net, v, knee, layer, it_diag, e_diag, invalid_cleanup_id, false)) continue;
        if (q == pt_diag &&
            !no_acute_at(world, session.net, pt_diag, knee, layer, it_diag, e_diag, invalid_cleanup_id, false))
            continue;
        std::vector<Item> pieces;
        if (q != pt_diag) pieces.push_back(make_track_seg(it_diag, pt_diag, q, it_diag.shape.radius));
        pieces.push_back(make_track_seg(it_diag, q, knee, it_diag.shape.radius));
        pieces.push_back(make_track_seg(it_diag, knee, v, it_diag.shape.radius));
        if (commit_replace_acute(session, {e_diag}, pieces, true)) {
            touched.insert(e_diag);
            return true;
        }
    }
    return false;
}

static bool try_anchored_pair_heal(CleanupSession& session, std::size_t layer, Point v,
                                   std::size_t e1, std::size_t e2, const Item& it1, const Item& it2,
                                   Point a, Point b, std::set<std::size_t>& touched) {
    const World& world = session.world;
    const std::size_t cut_steps = static_cast<std::size_t>(constants::acute_cutback_steps.value);
    const double micro_lim = constants::micro_seg_collapse.value;
    const double short_bypass_lim = 2.0 * constants::lattice_pitch.value;
    const bool first_shorter = length_of(v, a) <= length_of(v, b);
    for (std::size_t swap = 0; swap < 2; ++swap) {
        const bool use_first = swap == 0 ? first_shorter : !first_shorter;
        const std::size_t e_short = use_first ? e1 : e2, e_long = use_first ? e2 : e1;
        const Item& it_short = use_first ? it1 : it2;
        const Item& it_long = use_first ? it2 : it1;
        const Point pt_short = use_first ? a : b, pt_long = use_first ? b : a;
        for (std::size_t k = cut_steps; k >= 1; --k) {
            const double frac = static_cast<double>(k) / static_cast<double>(cut_steps);
            const Point p2 = k == cut_steps
                                 ? pt_short
                                 : Point{v.x + static_cast<Nm>(std::llround(static_cast<double>(pt_short.x - v.x) * frac)),
                                         v.y + static_cast<Nm>(std::llround(static_cast<double>(pt_short.y - v.y) * frac))};
            const Point p1 = project_along_leg(v, pt_long, p2, false);
            if (try_cutback_step_with_oct(session, layer, v, e_long, e_short, it_long, it_short,
                                          pt_long, pt_short, p1, p2, true, touched))
                return true;
            if ((p1 == v || length_of(v, p1) < micro_lim) &&
                try_clamped_micro_bevel(session, layer, v, e_long, e_short, it_long, it_short,
                                        pt_long, pt_short, p2, touched))
                return true;
        }
        if (dir_cos(v, pt_short, v, pt_long) >= near_parallel_cos.value && pt_short != pt_long &&
            dot128(pt_short, v, pt_short, pt_long) <= 0 &&
            no_acute_at(world, session.net, pt_short, pt_long, layer, it_long, e_long, invalid_cleanup_id, false) &&
            no_acute_at(world, session.net, pt_long, pt_short, layer, it_long, e_long, invalid_cleanup_id, false) &&
            commit_replace_acute(session, {e_long}, {make_track_seg(it_long, pt_long, pt_short, it_long.shape.radius)}, true)) {
            touched.insert(e_long);
            return true;
        }
        if (length_of(v, pt_short) <= short_bypass_lim && pt_short != pt_long &&
            no_acute_at(world, session.net, pt_short, pt_long, layer, it_short, e_long, e_short, false) &&
            no_acute_at(world, session.net, pt_long, pt_short, layer, it_long, e_long, e_short, false)) {
            const Nm bypass_rad = std::max(it_long.shape.radius, it_short.shape.radius);
            if (commit_replace_acute(session, {e_long, e_short}, {make_track_seg(it_short, pt_short, pt_long, bypass_rad)}, true) ||
                (dot128(pt_long, v, pt_long, pt_short) <= 0 &&
                 commit_replace_acute(session, {e_long, e_short},
                                      {make_track_seg(it_long, v, pt_long, it_long.shape.radius),
                                       make_track_seg(it_short, pt_short, pt_long, it_short.shape.radius)}, true))) {
                touched.insert(e_long);
                touched.insert(e_short);
                return true;
            }
        }
    }
    return false;
}

static bool try_fixed_prev_rewire(CleanupSession& session, std::size_t layer, Point v,
                                  std::size_t e_short, const Item& it_short,
                                  Point pt_short, Point pt_long, std::set<std::size_t>& touched) {
    const World& world = session.world;
    const Board& board = session.board;
    if (is_anchored_vertex_at(world, session.net, pt_short, layer, it_short)) return false;
    if (board.rules.layers[layer].kind == LayerKind::plane && board.rules.layers[layer].carries(session.net) &&
        board.rules.layers[layer].holds(session.net, pt_short, it_short.shape.radius, world.plane(layer)))
        return false;
    const std::vector<std::size_t> pt_short_inc = incident_tracks_at(world, session.net, pt_short, layer, it_short, e_short);
    std::vector<std::size_t> non_deg;
    for (const std::size_t oid : pt_short_inc) {
        const Item& o = world.item(oid);
        if (o.shape.core[0] != o.shape.core[1]) non_deg.push_back(oid);
    }
    if (non_deg.size() != 1) return false;
    const std::size_t e_prev = non_deg.front();
    if (e_prev == e_short || touched.count(e_prev) != 0 || e_prev < session.audit.fixed_count ||
        session.audit.coupled_ids.count(e_prev) != 0 || session.owned_set.count(e_prev) == 0)
        return false;
    const Item it_prev = world.item(e_prev);
    if (it_prev.net != it_short.net || it_prev.first != it_short.first ||
        it_prev.shape.radius != it_short.shape.radius)
        return false;
    const Point p_far = it_prev.shape.core[0] == pt_short ? it_prev.shape.core[1] : it_prev.shape.core[0];
    if (p_far == pt_short || p_far == v) return false;
    for (const std::vector<Point>& pts : octilinear_paths(p_far, v)) {
        if (pts.size() < 2) continue;
        const Point pen = pts[pts.size() - 2];
        if (dot128(v, pen, v, pt_long) > 0) continue;
        if (!no_acute_at(world, session.net, p_far, pts[1], layer, it_prev, e_prev, e_short, false) ||
            !no_acute_at(world, session.net, v, pen, layer, it_short, e_prev, e_short, false))
            continue;
        bool knee_ok = true;
        for (std::size_t m = 1; m + 1 < pts.size() && knee_ok; ++m) {
            if (dot128(pts[m], pts[m - 1], pts[m], pts[m + 1]) > 0 ||
                !no_acute_at(world, session.net, pts[m], pts[m - 1], layer, it_short, e_prev, e_short, false) ||
                !no_acute_at(world, session.net, pts[m], pts[m + 1], layer, it_short, e_prev, e_short, false))
                knee_ok = false;
        }
        if (!knee_ok) continue;
        std::vector<Item> pieces;
        for (std::size_t m = 0; m + 1 < pts.size(); ++m) {
            if (pts[m] != pts[m + 1]) pieces.push_back(make_track_seg(it_short, pts[m], pts[m + 1], it_short.shape.radius));
        }
        if (commit_replace_acute(session, {e_prev, e_short}, pieces, true)) {
            touched.insert(e_prev);
            touched.insert(e_short);
            return true;
        }
    }
    if (dot128(v, p_far, v, pt_long) <= 0 &&
        no_acute_at(world, session.net, p_far, v, layer, it_prev, e_prev, e_short, false) &&
        no_acute_at(world, session.net, v, p_far, layer, it_short, e_prev, e_short, false) &&
        commit_replace_acute(session, {e_prev, e_short}, {make_track_seg(it_short, p_far, v, it_short.shape.radius)}, true)) {
        touched.insert(e_prev);
        touched.insert(e_short);
        return true;
    }
    return false;
}

static bool try_heal_against_fixed_inc(CleanupSession& session, std::size_t layer, Point v,
                                       std::size_t e_short, const Item& it_short, Point pt_short,
                                       const std::vector<std::size_t>& fixed_inc,
                                       std::set<std::size_t>& touched, bool& healed_v, bool& pass_changed) {
    const World& world = session.world;
    const std::size_t cut_steps = static_cast<std::size_t>(constants::acute_cutback_steps.value);
    const double short_bypass_lim = 2.0 * constants::lattice_pitch.value;
    for (const std::size_t e_long : fixed_inc) {
        if (healed_v || !world.present(e_long)) continue;
        const Item it_long = world.item(e_long);
        if (!NetAudit::compatible(it_short, it_long)) continue;
        const Point pt_long = it_long.shape.core[0] == v ? it_long.shape.core[1] : it_long.shape.core[0];
        if (pt_long == v || dot128(v, pt_short, v, pt_long) <= 0) continue;
        if (try_delete_acute_edge(session, e_short, touched, healed_v, pass_changed)) continue;
        if (try_diag_to_axis_perp_heal(session, layer, v, e_short, it_short, pt_short, pt_long, touched)) {
            healed_v = true;
            pass_changed = true;
            return true;
        }
        if (try_fixed_prev_rewire(session, layer, v, e_short, it_short, pt_short, pt_long, touched)) {
            healed_v = true;
            pass_changed = true;
            return true;
        }
        for (std::size_t k = cut_steps; k >= 1 && !healed_v; --k) {
            const double frac = static_cast<double>(k) / static_cast<double>(cut_steps);
            const Point p2 = k == cut_steps
                                 ? pt_short
                                 : Point{v.x + static_cast<Nm>(std::llround(static_cast<double>(pt_short.x - v.x) * frac)),
                                         v.y + static_cast<Nm>(std::llround(static_cast<double>(pt_short.y - v.y) * frac))};
            const Point p1 = project_along_leg(v, pt_long, p2, false);
            if (try_cutback_step_with_oct(session, layer, v, e_long, e_short, it_long, it_short,
                                          pt_long, pt_short, p1, p2, false, touched)) {
                healed_v = true;
                pass_changed = true;
                return true;
            }
        }
        if (!healed_v && length_of(v, pt_short) <= short_bypass_lim && pt_short != pt_long &&
            dot128(pt_long, v, pt_long, pt_short) <= 0 &&
            no_acute_at(world, session.net, pt_short, pt_long, layer, it_short, e_long, e_short, false) &&
            no_acute_at(world, session.net, pt_long, pt_short, layer, it_long, e_long, e_short, false) &&
            commit_replace_acute(session, {e_short}, {make_track_seg(it_short, pt_short, pt_long, it_short.shape.radius)}, true)) {
            touched.insert(e_short);
            healed_v = true;
            pass_changed = true;
            return true;
        }
    }
    return false;
}

static std::vector<Point> gather_vertex_snap_cands(Point v, const std::vector<Point>& nbrs) {
    const Nm pitch = static_cast<Nm>(constants::lattice_pitch.value);
    const double max_shift = 2.0 * constants::lattice_pitch.value;
    std::set<std::pair<Nm, Nm>> seen;
    std::vector<Point> out;
    const auto push = [&](Point pt) {
        if (pt == v || length_of(v, pt) > max_shift) return;
        if (seen.insert({pt.x, pt.y}).second) out.push_back(pt);
    };
    for (const Nm step : {pitch, pitch / 2}) {
        if (step <= 0) continue;
        const Nm fx = v.x >= 0 ? (v.x / step) * step : -((-v.x + step - 1) / step) * step;
        const Nm fy = v.y >= 0 ? (v.y / step) * step : -((-v.y + step - 1) / step) * step;
        for (const Nm gx : {fx, fx + step})
            for (const Nm gy : {fy, fy + step}) push({gx, gy});
    }
    for (std::size_t i = 0; i < nbrs.size(); ++i) {
        push({nbrs[i].x, v.y});
        push({v.x, nbrs[i].y});
        for (std::size_t j = i + 1; j < nbrs.size(); ++j) {
            push({nbrs[i].x, nbrs[j].y});
            push({nbrs[j].x, nbrs[i].y});
        }
    }
    std::sort(out.begin(), out.end(), [&](Point a, Point b) { return length_of(v, a) < length_of(v, b); });
    return out;
}

static bool try_commit_vertex_snap_cand(CleanupSession& session, std::size_t layer, Point v, Point cand,
                                        const std::vector<std::size_t>& inc, const std::vector<Item>& items,
                                        const std::vector<Point>& nbrs, std::set<std::size_t>& touched) {
    World& world = session.world;
    const Item& ref1 = items.front();
    const double micro_lim = constants::micro_seg_collapse.value;
    for (std::size_t i = 0; i < nbrs.size(); ++i) {
        if (cand == nbrs[i] || length_of(cand, nbrs[i]) < micro_lim) return false;
        for (std::size_t j = i + 1; j < nbrs.size(); ++j) {
            if (dot128(cand, nbrs[i], cand, nbrs[j]) > 0) return false;
        }
    }
    std::set<std::pair<Nm, Nm>> verts{{v.x, v.y}, {cand.x, cand.y}};
    for (const Point& nb : nbrs) verts.insert({nb.x, nb.y});
    std::size_t acute_before = 0;
    for (const auto& [vx, vy] : verts) acute_before += count_acute_at(world, session.net, {vx, vy}, layer, ref1);
    const std::size_t mark = world.mark();
    for (const std::size_t eid : inc) world.remove(eid);
    std::vector<std::size_t> laid;
    bool ok = true;
    for (std::size_t i = 0; i < items.size(); ++i) {
        const Item seg = make_track_seg(items[i], cand, nbrs[i], items[i].shape.radius);
        if (!item_placeable(world, seg) ||
            exact_seg_exists(world, session.net, cand, nbrs[i], layer, ref1) ||
            strictly_crosses_same_net(world, session.net, cand, nbrs[i], layer, ref1)) {
            ok = false;
            break;
        }
        laid.push_back(world.add(seg));
    }
    std::size_t acute_after = 0;
    if (ok) {
        for (const auto& [vx, vy] : verts) acute_after += count_acute_at(world, session.net, {vx, vy}, layer, ref1);
    }
    std::vector<std::size_t> affected = inc;
    affected.insert(affected.end(), laid.begin(), laid.end());
    if (ok && acute_after < acute_before &&
        count_acute_at(world, session.net, cand, layer, ref1, near_acute_cos_min.value, false) == 0 &&
        session.pour_ok_for_layer(layer) && session.audit.net_sound_for(affected)) {
        for (const std::size_t rid : inc) {
            session.audit.inherit_terms(rid, laid);
            session.replaced[rid] = laid;
            session.mark_dead(rid, false);
            touched.insert(rid);
        }
        for (const std::size_t nid : laid) {
            session.audit.owned.push_back(nid);
            session.owned_set.insert(nid);
        }
        session.state_changed = true;
        ++session.changes;
        return true;
    }
    world.rollback(mark);
    return false;
}

static bool try_unanchored_vertex_grid_snap(CleanupSession& session, std::size_t layer, Point v,
                                            const std::vector<std::size_t>& inc, std::set<std::size_t>& touched) {
    const World& world = session.world;
    if (inc.size() < 2) return false;
    std::vector<Item> items;
    std::vector<Point> nbrs;
    items.reserve(inc.size());
    nbrs.reserve(inc.size());
    for (const std::size_t eid : inc) {
        if (touched.count(eid) != 0 || eid < session.audit.fixed_count || !world.present(eid) ||
            session.owned_set.count(eid) == 0 || session.audit.coupled_ids.count(eid) != 0)
            return false;
        const Item it = world.item(eid);
        if (!items.empty() && (it.sense != items.front().sense || (it.sense && it.owner != items.front().owner)))
            return false;
        const Point other = it.shape.core[0] == v ? it.shape.core[1] : it.shape.core[0];
        if (other == v) return false;
        items.push_back(it);
        nbrs.push_back(other);
    }
    if (count_acute_at(world, session.net, v, layer, items.front()) == 0) return false;
    for (const Point cand : gather_vertex_snap_cands(v, nbrs)) {
        if (try_commit_vertex_snap_cand(session, layer, v, cand, inc, items, nbrs, touched)) return true;
    }
    return false;
}

static bool try_heal_acute_pair(CleanupSession& session, std::size_t layer, Point v,
                                std::size_t e1, std::size_t e2, bool anchored,
                                std::size_t inc_count, bool no_fixed_inc,
                                std::set<std::size_t>& touched, bool& healed_v, bool& pass_changed) {
    const World& world = session.world;
    if (e1 == e2 || touched.count(e1) != 0 || touched.count(e2) != 0 ||
        !world.present(e1) || !world.present(e2) ||
        session.audit.coupled_ids.count(e1) != 0 || session.audit.coupled_ids.count(e2) != 0)
        return false;
    const Item it1 = world.item(e1), it2 = world.item(e2);
    if (it1.sense != it2.sense || (it1.sense && it1.owner != it2.owner)) return false;
    const Point a = it1.shape.core[0] == v ? it1.shape.core[1] : it1.shape.core[0];
    const Point b = it2.shape.core[0] == v ? it2.shape.core[1] : it2.shape.core[0];
    if (a == v || b == v || dot128(v, a, v, b) <= 0) return false;
    const std::size_t first_del = length_of(v, a) <= length_of(v, b) ? e1 : e2;
    const std::size_t second_del = first_del == e1 ? e2 : e1;
    if (try_delete_acute_edge(session, first_del, touched, healed_v, pass_changed) ||
        try_delete_acute_edge(session, second_del, touched, healed_v, pass_changed))
        return true;
    const bool cutback_ok = (!anchored && inc_count == 2 && no_fixed_inc)
                                ? try_unanchored_two_leg_cutback(session, layer, v, e1, e2, it1, it2, a, b, touched)
                                : try_anchored_pair_heal(session, layer, v, e1, e2, it1, it2, a, b, touched);
    if (cutback_ok ||
        try_diag_to_axis_perp_heal(session, layer, v, e1, it1, a, b, touched) ||
        try_diag_to_axis_perp_heal(session, layer, v, e2, it2, b, a, touched)) {
        healed_v = true;
        pass_changed = true;
        return true;
    }
    return false;
}

static bool heal_single_vertex(CleanupSession& session, std::size_t layer, Point v,
                               const std::vector<std::size_t>& inc, std::set<std::size_t>& touched) {
    const World& world = session.world;
    bool anchored = false;
    std::vector<std::size_t> fixed_inc;
    const Item v_probe{ItemKind::track, session.net, layer, layer, disc(v, 0), 0, {}, 0};
    for (const std::size_t oid : world.meeting(v_probe)) {
        const Item& o = world.item(oid);
        if (o.net != session.net || o.first > layer || layer > o.last) continue;
        if ((o.kind == ItemKind::pad && touching(disc(v, 0), o.shape)) ||
            (o.kind == ItemKind::via && v == o.shape.core[0])) {
            anchored = true;
        } else if ((oid < session.audit.fixed_count || session.audit.coupled_ids.count(oid) != 0) &&
                   o.kind == ItemKind::track && o.first == layer && o.shape.count >= 2 &&
                   o.shape.core[0] != o.shape.core[1] && (o.shape.core[0] == v || o.shape.core[1] == v)) {
            if (std::find(fixed_inc.begin(), fixed_inc.end(), oid) == fixed_inc.end()) fixed_inc.push_back(oid);
        }
    }
    if (inc.size() + fixed_inc.size() < 2) return false;
    bool healed_v = false, pass_changed = false;
    for (std::size_t i = 0; i < inc.size() && !healed_v; ++i) {
        for (std::size_t j = i + 1; j < inc.size() && !healed_v; ++j) {
            try_heal_acute_pair(session, layer, v, inc[i], inc[j], anchored, inc.size(), fixed_inc.empty(),
                                touched, healed_v, pass_changed);
        }
    }
    if (!healed_v && !anchored && fixed_inc.empty() && inc.size() >= 2 &&
        try_unanchored_vertex_grid_snap(session, layer, v, inc, touched)) {
        healed_v = true;
        pass_changed = true;
    }
    for (std::size_t i = 0; i < inc.size() && !healed_v; ++i) {
        const std::size_t e_short = inc[i];
        if (touched.count(e_short) != 0 || !world.present(e_short) ||
            session.audit.coupled_ids.count(e_short) != 0)
            continue;
        const Item it_short = world.item(e_short);
        const Point pt_short = it_short.shape.core[0] == v ? it_short.shape.core[1] : it_short.shape.core[0];
        if (pt_short == v) continue;
        try_heal_against_fixed_inc(session, layer, v, e_short, it_short, pt_short, fixed_inc,
                                   touched, healed_v, pass_changed);
    }
    return pass_changed;
}

bool heal_acute_vertex_pass(CleanupSession& session) {
    const World& world = session.world;
    std::map<std::tuple<std::size_t, Nm, Nm>, std::vector<std::size_t>> adj;
    for (const std::size_t id : session.audit.owned) {
        if (id == invalid_cleanup_id || !world.present(id) || session.audit.coupled_ids.count(id) != 0) continue;
        const Item& item = world.item(id);
        if (item.kind != ItemKind::track || item.shape.count < 2 || item.shape.core[0] == item.shape.core[1]) continue;
        adj[{item.first, item.shape.core[0].x, item.shape.core[0].y}].push_back(id);
        adj[{item.first, item.shape.core[1].x, item.shape.core[1].y}].push_back(id);
    }
    std::set<std::size_t> touched;
    bool pass_changed = false;
    for (const auto& [key, inc] : adj) {
        const Point v{std::get<1>(key), std::get<2>(key)};
        if (heal_single_vertex(session, std::get<0>(key), v, inc, touched)) pass_changed = true;
    }
    return pass_changed;
}

}
