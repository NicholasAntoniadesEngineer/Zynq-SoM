#include "route_run_cleanup_internal.hpp"

namespace schgen::route::run_detail {

namespace {

struct KissCand {
    Point target{};
    double dist = 0.0;
    bool is_vertex = false;
    Point q0{};
    Point q1{};
    Nm other_r = 0;
};

struct HairpinVertex {
    Point pt{};
    std::vector<std::tuple<std::size_t, std::size_t, Point>> legs;
};

}

static bool kiss_angle_ok(Point vertex, Point a, Point b) {
    if (vertex == a || vertex == b) return true;
    const __int128 d128 = dot128(vertex, a, vertex, b);
    if (d128 <= 0) return true;
    return static_cast<double>(d128) <= t_junction_max_cos.value * length_of(vertex, a) * length_of(vertex, b);
}

static bool no_acute_kiss_vertex(const World& world, int net, Point vertex, Point next_pt,
                                 std::size_t layer, const Item& ref_item, std::size_t ignore_id) {
    if (vertex == next_pt) return true;
    const Item probe{ItemKind::track, net, layer, layer, disc(vertex, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
    for (const std::size_t oid : world.meeting(probe)) {
        if (oid == ignore_id || !world.present(oid)) continue;
        const Item& o = world.item(oid);
        if (!is_compat_track(o, net, layer, ref_item)) continue;
        const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
        if (q0 == vertex || q1 == vertex) {
            const Point q_other = q0 == vertex ? q1 : q0;
            if (!kiss_angle_ok(vertex, next_pt, q_other)) return false;
        }
    }
    return true;
}

static bool kiss_target_angles_ok(const World& world, int net, std::size_t id, const Item& item,
                                  const KissCand& kc, Point from_pt) {
    if (!no_acute_kiss_vertex(world, net, kc.target, from_pt, item.first, item, id)) return false;
    return kc.is_vertex || (kiss_angle_ok(kc.target, from_pt, kc.q0) && kiss_angle_ok(kc.target, from_pt, kc.q1));
}

static bool commit_kiss_segs(CleanupSession& session, std::size_t id, const Item& item,
                             bool replace_self, const std::vector<std::pair<Point, Point>>& segs) {
    CommitTrackOpts opts;
    opts.replace_self = replace_self;
    opts.check_pour = true;
    opts.inherit_coupled = true;
    return commit_track_segs(session, id, item, segs, item.shape.radius, opts);
}

static bool try_kiss_pullback_knees(CleanupSession& session, std::size_t id, const Item& item,
                                    Point end_pt, Point other_pt, const KissCand& kc) {
    const World& world = session.world;
    const Nm r = item.shape.radius;
    if (dot128(other_pt, end_pt, end_pt, kc.target) < 0) {
        if (const std::optional<Point> proj_seg = project_strict_inside(other_pt, end_pt, kc.target)) {
            if (dot128(other_pt, *proj_seg, *proj_seg, kc.target) >= 0 &&
                no_acute_kiss_vertex(world, session.net, other_pt, *proj_seg, item.first, item, id) &&
                kiss_target_angles_ok(world, session.net, id, item, kc, *proj_seg) &&
                commit_kiss_segs(session, id, item, true, {{other_pt, *proj_seg}, {*proj_seg, kc.target}}))
                return true;
        }
    }
    const double dx_u = static_cast<double>(other_pt.x - end_pt.x);
    const double dy_u = static_cast<double>(other_pt.y - end_pt.y);
    const double seg_len = std::hypot(dx_u, dy_u);
    const double dp = std::hypot(static_cast<double>(kc.target.x - end_pt.x),
                                 static_cast<double>(kc.target.y - end_pt.y));
    const double min_d = std::max(static_cast<double>(r), dp);
    const double max_d = std::min(seg_len - static_cast<double>(r), min_d * kiss_pullback_max_mult.value);
    if (seg_len <= 2.0 * static_cast<double>(r) || max_d < min_d) return false;
    const double ux = dx_u / seg_len;
    const double uy = dy_u / seg_len;
    const std::size_t n_steps = static_cast<std::size_t>(kiss_pullback_steps.value);
    for (std::size_t step = 0; step < n_steps; ++step) {
        const double d = n_steps <= 1
                             ? min_d
                             : min_d + (max_d - min_d) * static_cast<double>(step) / static_cast<double>(n_steps - 1);
        if (d >= seg_len - static_cast<double>(r)) break;
        const Point mid{end_pt.x + static_cast<Nm>(std::llround(d * ux)),
                        end_pt.y + static_cast<Nm>(std::llround(d * uy))};
        if (mid == other_pt || mid == end_pt || mid == kc.target) continue;
        if (dot128(end_pt, mid, mid, other_pt) <= 0) continue;
        if (dot128(other_pt, mid, mid, kc.target) >= 0 &&
            no_acute_kiss_vertex(world, session.net, other_pt, mid, item.first, item, id) &&
            kiss_target_angles_ok(world, session.net, id, item, kc, mid) &&
            commit_kiss_segs(session, id, item, true, {{other_pt, mid}, {mid, kc.target}}))
            return true;
    }
    return false;
}

static bool try_kiss_to_endpoint(CleanupSession& session, std::size_t id, const Item& item,
                                 Point end_pt, Point other_pt, const KissCand& kc) {
    const World& world = session.world;
    const double ep_reach = 2.0 * static_cast<double>(item.shape.radius + kc.other_r);
    const auto try_ep_segs = [&](const std::vector<std::pair<Point, Point>>& segs) {
        if (segs.empty()) return false;
        if (dot128(other_pt, end_pt, end_pt, segs.front().second) < 0) return false;
        if (!no_acute_kiss_vertex(world, session.net, segs.back().second, segs.back().first, item.first, item, id))
            return false;
        return commit_kiss_segs(session, id, item, false, segs);
    };
    for (const Point ep : {kc.q0, kc.q1}) {
        if (ep == end_pt || ep == kc.target || length_of(end_pt, ep) > ep_reach) continue;
        for (const std::vector<Point>& pts : octilinear_paths(end_pt, ep)) {
            if (pts.size() < 2) continue;
            std::vector<std::pair<Point, Point>> segs;
            for (std::size_t k = 0; k + 1 < pts.size(); ++k) segs.emplace_back(pts[k], pts[k + 1]);
            if (try_ep_segs(segs)) return true;
        }
        if (!is_octilinear(end_pt, ep) && try_ep_segs({{end_pt, ep}})) return true;
    }
    return false;
}

bool try_kiss_weld_end(CleanupSession& session, std::size_t id, std::size_t, const Item& item,
                       Point end_pt, Point other_pt, bool is_coupled) {
    if (item.sense) return false;
    const World& world = session.world;
    const Nm weld_tol = static_cast<Nm>(micro_weld_tol.value);
    const Nm r = item.shape.radius;
    std::vector<KissCand> kiss_cands;
    const Item kiss_probe{ItemKind::track, session.net, item.first, item.first,
                          disc(end_pt, r + weld_tol), 0, item.owner, 0, item.sense, 0};
    for (const std::size_t oid : world.meeting(kiss_probe)) {
        if (oid == id || !world.present(oid)) continue;
        const Item& o = world.item(oid);
        if (o.kind != ItemKind::track || o.net != session.net || o.first != item.first ||
            o.sense || o.shape.count < 2)
            continue;
        const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
        if (q0 == q1) continue;
        const Point proj = project_along_leg(q0, q1, end_pt, false);
        const double dp = length_of(end_pt, proj);
        const double max_d = static_cast<double>(r + o.shape.radius) + static_cast<double>(weld_tol);
        if (dp <= 0.0 || dp > max_d) continue;
        const double d0 = length_of(proj, q0), d1 = length_of(proj, q1);
        if (d0 <= static_cast<double>(weld_tol)) kiss_cands.push_back({q0, length_of(end_pt, q0), true, q0, q1, o.shape.radius});
        else if (d1 <= static_cast<double>(weld_tol)) kiss_cands.push_back({q1, length_of(end_pt, q1), true, q0, q1, o.shape.radius});
        else kiss_cands.push_back({proj, dp, false, q0, q1, o.shape.radius});
    }
    std::sort(kiss_cands.begin(), kiss_cands.end(), [](const KissCand& a, const KissCand& b) {
        if (a.is_vertex != b.is_vertex) return a.is_vertex;
        return a.dist < b.dist;
    });
    for (const KissCand& kc : kiss_cands) {
        if (kc.target != end_pt) {
            if (dot128(other_pt, end_pt, end_pt, kc.target) >= 0 &&
                kiss_target_angles_ok(world, session.net, id, item, kc, end_pt) &&
                commit_kiss_segs(session, id, item, false, {{end_pt, kc.target}}))
                return true;
            if (other_pt != kc.target && (!is_coupled || cross128(other_pt, end_pt, kc.target) == 0) &&
                no_acute_kiss_vertex(world, session.net, other_pt, kc.target, item.first, item, id) &&
                kiss_target_angles_ok(world, session.net, id, item, kc, other_pt) &&
                commit_kiss_segs(session, id, item, true, {{other_pt, kc.target}}))
                return true;
            if (!is_coupled && try_kiss_pullback_knees(session, id, item, end_pt, other_pt, kc)) return true;
        }
        if (try_kiss_to_endpoint(session, id, item, end_pt, other_pt, kc)) return true;
    }
    return false;
}

static bool is_clean_hairpin_vertex(const World& world, int net, std::size_t layer, Point v, Nm v_tol,
                                    std::size_t id1, std::size_t id2) {
    const Item v_probe{ItemKind::track, net, layer, layer, disc(v, v_tol), 0, {}, 0, false, 0};
    for (const std::size_t qid : world.meeting(v_probe)) {
        if (qid == id1 || qid == id2 || !world.present(qid)) continue;
        const Item& q = world.item(qid);
        if (q.net != net || q.kind == ItemKind::keepout || q.first > layer || layer > q.last) continue;
        if ((q.kind == ItemKind::pad || q.kind == ItemKind::via || q.kind == ItemKind::track) &&
            touching(disc(v, v_tol), q.shape))
            return false;
    }
    return true;
}

static bool try_straighten_hairpin(CleanupSession& session, std::size_t layer, const HairpinVertex& hv, Nm v_tol) {
    World& world = session.world;
    if (hv.legs.size() != 2) return false;
    const Point v = hv.pt;
    const auto [id1, slot1, a] = hv.legs[0];
    const auto [id2, slot2, b] = hv.legs[1];
    if (id1 == id2 || !world.present(id1) || !world.present(id2)) return false;
    if (!is_clean_hairpin_vertex(world, session.net, layer, v, v_tol, id1, id2)) return false;
    const Item seg1 = world.item(id1);
    const Item seg2 = world.item(id2);
    if (!NetAudit::compatible(seg1, seg2) || a == v || b == v || a == b) return false;
    const __int128 d128 = dot128(v, a, v, b);
    if (d128 <= 0) return false;
    const double len_a = length_of(v, a), len_b = length_of(v, b);
    if (len_a <= 0.0 || len_b <= 0.0) return false;
    if (static_cast<double>(d128) <= acute_hairpin_min_cos.value * len_a * len_b) return false;
    const std::size_t mark = world.mark();
    const Item seg_ab = make_track_seg(seg1, a, b, std::min(seg1.shape.radius, seg2.shape.radius));
    world.remove(id1);
    world.remove(id2);
    if (item_placeable(world, seg_ab) &&
        no_acute_at(world, session.net, a, b, layer, seg_ab, invalid_cleanup_id, invalid_cleanup_id, true) &&
        no_acute_at(world, session.net, b, a, layer, seg_ab, invalid_cleanup_id, invalid_cleanup_id, true)) {
        const std::size_t nid = world.add(seg_ab);
        if (world.pour_holds(session.net) && session.audit.net_sound_for({id1, id2, nid})) {
            session.audit.inherit_terms(id1, {nid});
            session.audit.inherit_terms(id2, {nid});
            session.replaced[id1] = {nid};
            session.replaced[id2] = {nid};
            session.audit.owned[slot1] = invalid_cleanup_id;
            session.audit.owned[slot2] = invalid_cleanup_id;
            session.audit.owned.push_back(nid);
            ++session.changes;
            session.state_changed = true;
            return true;
        }
    }
    world.rollback(mark);
    return false;
}

void straighten_hairpin_vertices(CleanupSession& session) {
    const World& world = session.world;
    const Nm v_tol = static_cast<Nm>(hairpin_vertex_tol.value);
    for (bool again = true; again;) {
        again = false;
        std::map<std::size_t, std::vector<HairpinVertex>> layer_vertices;
        const auto add_leg = [&](std::size_t layer, Point endpoint, Point other, std::size_t id, std::size_t slot) {
            std::vector<HairpinVertex>& verts = layer_vertices[layer];
            for (HairpinVertex& hv : verts) {
                if (std::abs(hv.pt.x - endpoint.x) <= v_tol && std::abs(hv.pt.y - endpoint.y) <= v_tol) {
                    hv.legs.emplace_back(id, slot, other);
                    return;
                }
            }
            verts.push_back({endpoint, {{id, slot, other}}});
        };
        for (std::size_t slot = 0; slot < session.audit.owned.size(); ++slot) {
            const std::size_t id = session.audit.owned[slot];
            if (id == invalid_cleanup_id || !world.present(id) || session.audit.coupled_ids.count(id) != 0) continue;
            const Item& it = world.item(id);
            if (it.kind != ItemKind::track || it.shape.count < 2) continue;
            const Point p0 = it.shape.core[0], p1 = it.shape.core[1];
            if (p0 == p1) continue;
            add_leg(it.first, p0, p1, id, slot);
            add_leg(it.first, p1, p0, id, slot);
        }
        for (const auto& [layer, verts] : layer_vertices) {
            for (const HairpinVertex& hv : verts) {
                if (try_straighten_hairpin(session, layer, hv, v_tol)) again = true;
            }
        }
    }
}

}
