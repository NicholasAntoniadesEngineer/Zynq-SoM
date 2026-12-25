#include "route_run_cleanup_internal.hpp"

namespace schgen::route::run_detail {

namespace {

struct ViaSnapTarget {
    bool already_centered = false;
    bool has_via = false;
    Point vc{};
    double best_dist = 0.0;
    Nm best_via_r = 0;
};

}

static bool covered_by_existing_track(const World& world, int net, Point sa, Point sb, Nm need_r,
                                      std::size_t layer, const Item& ref_item, std::size_t ignore_id) {
    const Item c_probe{ItemKind::track, net, layer, layer, capsule(sa, sb, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
    for (const std::size_t oid : world.meeting(c_probe)) {
        if (oid == ignore_id) continue;
        const Item& o = world.item(oid);
        if (!is_compat_track(o, net, layer, ref_item) || o.shape.radius < need_r) continue;
        const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
        if (cross128(q0, q1, sa) != 0 || cross128(q0, q1, sb) != 0) continue;
        if (dot128(q0, q1, q0, sa) >= 0 && dot128(q1, q0, q1, sa) >= 0 &&
            dot128(q0, q1, q0, sb) >= 0 && dot128(q1, q0, q1, sb) >= 0)
            return true;
    }
    return false;
}

static bool try_via_candidate(CleanupSession& session, std::size_t id, const Item& item,
                              bool replace_self, const std::vector<std::pair<Point, Point>>& raw_segs,
                              Nm use_r = -1) {
    const World& world = session.world;
    const Nm seg_r = use_r >= 0 ? use_r : item.shape.radius;
    const std::size_t ignore_id = replace_self ? id : invalid_cleanup_id;
    std::vector<std::pair<Point, Point>> segs;
    for (const auto& [sa, sb] : raw_segs) {
        if (sa == sb) continue;
        if (covered_by_existing_track(world, session.net, sa, sb, seg_r, item.first, item, ignore_id)) continue;
        segs.emplace_back(sa, sb);
    }
    if (segs.empty()) return false;
    if (!segs_non_acute_and_clear(world, session.net, segs, item.first, item, ignore_id, true)) return false;
    CommitTrackOpts opts;
    opts.replace_self = replace_self;
    opts.track_slot = true;
    return commit_track_segs(session, id, item, segs, seg_r, opts);
}

static ViaSnapTarget find_nearest_via_target(const World& world, int net, const Item& item,
                                           Point end_pt, const std::vector<std::size_t>& near_ids) {
    ViaSnapTarget res;
    const Nm r = item.shape.radius;
    for (const std::size_t vid : near_ids) {
        const Item& v = world.item(vid);
        if (v.kind != ItemKind::via || v.net != net || !NetAudit::compatible(item, v) ||
            v.first > item.first || item.first > v.last)
            continue;
        const Point c = v.shape.core[0];
        if (c == end_pt) {
            res.already_centered = true;
            return res;
        }
        const double d = length_of(end_pt, c);
        if (d > 0.0 && d <= static_cast<double>(v.shape.radius + r) && (!res.has_via || d < res.best_dist)) {
            res.has_via = true;
            res.best_dist = d;
            res.vc = c;
            res.best_via_r = v.shape.radius;
        }
    }
    return res;
}

static bool end_already_linked_to_via(const World& world, int net, std::size_t id, const Item& item,
                                      Point end_pt, Point vc, const std::vector<std::size_t>& near_ids) {
    std::vector<Point> end_neighbors;
    for (const std::size_t tid : near_ids) {
        if (tid == id) continue;
        const Item& t = world.item(tid);
        if (!is_compat_track(t, net, item.first, item, false)) continue;
        const Point t0 = t.shape.core[0], t1 = t.shape.core[1];
        if ((t0 == end_pt && t1 == vc) || (t1 == end_pt && t0 == vc)) return true;
        if (t0 == end_pt) end_neighbors.push_back(t1);
        else if (t1 == end_pt) end_neighbors.push_back(t0);
    }
    if (end_neighbors.empty()) return false;
    const Item vc_probe{ItemKind::track, net, item.first, item.first, disc(vc, 0), 0, item.owner, 0, item.sense, 0};
    for (const std::size_t tid : world.meeting(vc_probe)) {
        if (tid == id) continue;
        const Item& t = world.item(tid);
        if (!is_compat_track(t, net, item.first, item, false)) continue;
        const Point t0 = t.shape.core[0], t1 = t.shape.core[1];
        if (t0 != vc && t1 != vc) continue;
        const Point other_v = t0 == vc ? t1 : t0;
        if (std::find(end_neighbors.begin(), end_neighbors.end(), other_v) != end_neighbors.end()) return true;
    }
    return false;
}

static bool is_end_deg1_at_via(const World& world, int net, std::size_t id, const Item& item,
                               Point end_pt, const std::vector<std::size_t>& near_ids) {
    for (const std::size_t oid : near_ids) {
        if (oid == id) continue;
        const Item& o = world.item(oid);
        if (o.net != net || !NetAudit::compatible(item, o) || o.first > item.first || item.first > o.last) continue;
        if (o.kind == ItemKind::pad && touching(disc(end_pt, 0), o.shape)) return false;
        if (o.kind == ItemKind::track && o.shape.count >= 2 &&
            (o.shape.core[0] == end_pt || o.shape.core[1] == end_pt))
            return false;
    }
    return true;
}

static bool try_via_intercept(CleanupSession& session, std::size_t id, const Item& item,
                              Point other_pt, Point end_pt, Point vc) {
    const __int128 ux = static_cast<__int128>(end_pt.x) - other_pt.x;
    const __int128 uy = static_cast<__int128>(end_pt.y) - other_pt.y;
    const __int128 vx = static_cast<__int128>(vc.x) - other_pt.x;
    const __int128 vy = static_cast<__int128>(vc.y) - other_pt.y;
    const bool seg_oct = is_octilinear(other_pt, end_pt);
    const std::array rays{Point{1, 0}, Point{0, 1}, Point{1, 1}, Point{1, -1}};
    std::vector<std::pair<double, Point>> intercepts;
    for (const Point& dir : rays) {
        const __int128 det = ux * dir.y - uy * dir.x;
        if (det == 0) continue;
        const __int128 num = vx * dir.y - vy * dir.x;
        const bool inside = det > 0 ? (num > 0 && num < det) : (num < 0 && num > det);
        if (!inside) continue;
        const double frac = static_cast<double>(num) / static_cast<double>(det);
        const Point q{other_pt.x + static_cast<Nm>(std::llround(frac * static_cast<double>(end_pt.x - other_pt.x))),
                      other_pt.y + static_cast<Nm>(std::llround(frac * static_cast<double>(end_pt.y - other_pt.y)))};
        if (q == other_pt || q == end_pt || q == vc) continue;
        if (dot128(other_pt, end_pt, other_pt, q) <= 0 || dot128(other_pt, end_pt, q, end_pt) <= 0) continue;
        if (dot128(other_pt, q, q, vc) < 0) continue;
        if (!is_octilinear(q, vc) || (seg_oct && !is_octilinear(other_pt, q))) continue;
        intercepts.emplace_back(length_of(q, vc), q);
    }
    std::sort(intercepts.begin(), intercepts.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    for (const auto& [dist_q, q] : intercepts) {
        if (try_via_candidate(session, id, item, true, {{other_pt, q}, {q, vc}})) return true;
    }
    return false;
}

static bool try_via_pullback_or_merge(CleanupSession& session, std::size_t id, const Item& item,
                                      Point other_pt, Point end_pt, Point vc,
                                      const std::vector<std::vector<Point>>& paths) {
    if (cross128(other_pt, end_pt, vc) == 0 && dot128(other_pt, end_pt, other_pt, vc) > 0) {
        if (try_via_candidate(session, id, item, true, {{other_pt, vc}})) return true;
    }
    if (dot128(other_pt, end_pt, end_pt, vc) < 0) {
        if (const std::optional<Point> proj = project_strict_inside(other_pt, end_pt, vc)) {
            for (const std::vector<Point>& pts : octilinear_paths(*proj, vc)) {
                if (pts.size() < 2 || dot128(other_pt, *proj, *proj, pts[1]) < 0) continue;
                std::vector<std::pair<Point, Point>> segs{{other_pt, *proj}};
                for (std::size_t k = 0; k + 1 < pts.size(); ++k) segs.emplace_back(pts[k], pts[k + 1]);
                if (try_via_candidate(session, id, item, true, segs)) return true;
            }
            if (length_of(*proj, vc) <= constants::via_direct_snap_limit.value &&
                dot128(other_pt, *proj, *proj, vc) >= 0) {
                if (try_via_candidate(session, id, item, true, {{other_pt, *proj}, {*proj, vc}})) return true;
            }
        }
    }
    for (const std::vector<Point>& pts : paths) {
        if (pts.size() < 2 || cross128(other_pt, end_pt, pts[1]) != 0 ||
            dot128(other_pt, end_pt, end_pt, pts[1]) <= 0)
            continue;
        std::vector<std::pair<Point, Point>> segs{{other_pt, pts[1]}};
        for (std::size_t k = 1; k + 1 < pts.size(); ++k) segs.emplace_back(pts[k], pts[k + 1]);
        if (try_via_candidate(session, id, item, true, segs)) return true;
    }
    return false;
}

static bool try_via_deg1_ortho_or_repath(CleanupSession& session, std::size_t id, const Item& item,
                                         Point other_pt, Point end_pt, Point vc) {
    if (end_pt.x != vc.x && end_pt.y != vc.y) {
        for (const Point elbow : {Point{end_pt.x, vc.y}, Point{vc.x, end_pt.y}}) {
            if (elbow == end_pt || elbow == vc || elbow == other_pt) continue;
            if (cross128(other_pt, end_pt, elbow) == 0 && dot128(other_pt, end_pt, end_pt, elbow) > 0) {
                if (try_via_candidate(session, id, item, true, {{other_pt, elbow}, {elbow, vc}})) return true;
            } else if (dot128(other_pt, end_pt, end_pt, elbow) >= 0) {
                if (try_via_candidate(session, id, item, false, {{end_pt, elbow}, {elbow, vc}})) return true;
            }
        }
    }
    for (const std::vector<Point>& pts : octilinear_paths(other_pt, vc)) {
        if (pts.size() < 2) continue;
        std::vector<std::pair<Point, Point>> segs;
        for (std::size_t k = 0; k + 1 < pts.size(); ++k) segs.emplace_back(pts[k], pts[k + 1]);
        if (try_via_candidate(session, id, item, true, segs)) return true;
    }
    if (other_pt.x != vc.x && other_pt.y != vc.y) {
        for (const Point elbow : {Point{other_pt.x, vc.y}, Point{vc.x, other_pt.y}}) {
            if (elbow == other_pt || elbow == vc) continue;
            if (try_via_candidate(session, id, item, true, {{other_pt, elbow}, {elbow, vc}})) return true;
        }
    }
    return other_pt != vc && dot128(other_pt, end_pt, other_pt, vc) > 0 &&
           try_via_candidate(session, id, item, true, {{other_pt, vc}});
}

static bool try_via_neckdown(CleanupSession& session, std::size_t id, const Item& item,
                             Point other_pt, Point end_pt, const ViaSnapTarget& target) {
    const Nm r = item.shape.radius;
    const Nm neck_r = std::max(target.best_via_r, (session.board.rules.least_track + 1) / 2);
    if (neck_r >= r) return false;
    for (const std::vector<Point>& pts : octilinear_paths(end_pt, target.vc)) {
        if (pts.size() < 2 || dot128(other_pt, end_pt, end_pt, pts[1]) < 0) continue;
        std::vector<std::pair<Point, Point>> segs;
        for (std::size_t k = 0; k + 1 < pts.size(); ++k) segs.emplace_back(pts[k], pts[k + 1]);
        if (try_via_candidate(session, id, item, false, segs, neck_r)) return true;
    }
    if (dot128(other_pt, end_pt, end_pt, target.vc) >= 0) {
        return try_via_candidate(session, id, item, false, {{end_pt, target.vc}}, neck_r);
    }
    return false;
}

static bool snap_track_end_to_via(CleanupSession& session, std::size_t id, std::size_t idx, const Item& item,
                                  std::size_t end_idx, std::set<std::size_t>& stub_ids) {
    const World& world = session.world;
    const Point end_pt = item.shape.core[end_idx];
    const Point other_pt = item.shape.core[1 - end_idx];
    const Item probe{ItemKind::track, session.net, item.first, item.first,
                     disc(end_pt, item.shape.radius), 0, item.owner, 0, item.sense, 0};
    const std::vector<std::size_t> near_ids = world.meeting(probe);
    const ViaSnapTarget target = find_nearest_via_target(world, session.net, item, end_pt, near_ids);
    if (target.already_centered || !target.has_via || other_pt == target.vc) {
        if (!target.already_centered && !target.has_via) {
            return try_snap_deg1_tip_or_pad(session, id, idx, item, end_idx, near_ids, stub_ids);
        }
        return false;
    }
    if (end_already_linked_to_via(world, session.net, id, item, end_pt, target.vc, near_ids)) return false;
    const std::vector<std::vector<Point>> paths = octilinear_paths(end_pt, target.vc);
    if (try_via_pullback_or_merge(session, id, item, other_pt, end_pt, target.vc, paths)) return true;
    const bool end_deg1 = is_end_deg1_at_via(world, session.net, id, item, end_pt, near_ids);
    if (end_deg1 && try_via_intercept(session, id, item, other_pt, end_pt, target.vc)) return true;
    for (const std::vector<Point>& pts : paths) {
        if (pts.size() < 2 || dot128(other_pt, end_pt, end_pt, pts[1]) < 0) continue;
        std::vector<std::pair<Point, Point>> segs;
        for (std::size_t k = 0; k + 1 < pts.size(); ++k) segs.emplace_back(pts[k], pts[k + 1]);
        if (try_via_candidate(session, id, item, false, segs)) return false;
    }
    if (end_deg1 && try_via_deg1_ortho_or_repath(session, id, item, other_pt, end_pt, target.vc)) return true;
    if (!end_deg1 && try_via_intercept(session, id, item, other_pt, end_pt, target.vc)) return true;
    bool snapped_end = false;
    if ((end_deg1 || target.best_dist <= constants::via_direct_snap_limit.value) &&
        dot128(other_pt, end_pt, end_pt, target.vc) >= 0) {
        snapped_end = try_via_candidate(session, id, item, false, {{end_pt, target.vc}});
    }
    if (!snapped_end && end_deg1 && item.shape.radius > target.best_via_r) {
        try_via_neckdown(session, id, item, other_pt, end_pt, target);
    }
    return false;
}

static void run_snap_via_centers_for_net(CleanupSession& session) {
    const World& world = session.world;
    std::set<std::size_t> stub_ids;
    for (const std::vector<std::size_t>& stub : session.state.stubs) stub_ids.insert(stub.begin(), stub.end());
    session.init_owned_slot();
    const std::size_t owned_limit = session.audit.owned.size();
    for (std::size_t idx = 0; idx < owned_limit; ++idx) {
        const std::size_t id = session.audit.owned[idx];
        if (id == invalid_cleanup_id || !world.present(id) || session.audit.coupled_ids.count(id) != 0) continue;
        const Item item = world.item(id);
        if (item.kind != ItemKind::track || item.shape.count < 2) continue;
        if (item.shape.core[0] == item.shape.core[1]) continue;
        for (std::size_t end_idx = 0; end_idx < 2; ++end_idx) {
            if (!world.present(id)) break;
            if (snap_track_end_to_via(session, id, idx, item, end_idx, stub_ids)) break;
        }
    }
}

std::size_t snap_via_centers(World& world, std::vector<State>& states,
                             const std::vector<char>* filter, std::vector<char>* changed) {
    return run_cleanup_states(world, states, filter, changed, run_snap_via_centers_for_net);
}

}
