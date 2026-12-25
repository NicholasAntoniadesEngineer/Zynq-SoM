#include "route_run_cleanup_internal.hpp"

namespace schgen::route::run_detail {

namespace {

struct TipCand {
    std::size_t oid = 0;
    Point tip{};
    Point other{};
    Nm rad = 0;
    double dist = 0.0;
    bool o_mutable = false;
    bool o_stub = false;
};

}

static bool commit_tip_segs(CleanupSession& session, std::size_t id, const Item& item,
                            std::set<std::size_t>& stub_ids, bool self_stub, bool replace_self,
                            const std::vector<std::pair<Point, Point>>& segs, Nm use_r) {
    CommitTrackOpts opts;
    opts.replace_self = replace_self;
    opts.track_slot = true;
    std::vector<std::size_t> laid;
    if (!commit_track_segs(session, id, item, segs, use_r, opts, &laid)) return false;
    if (replace_self && self_stub) {
        stub_ids.erase(id);
        stub_ids.insert(laid.begin(), laid.end());
    }
    return true;
}

static bool try_corner_meet_tip(CleanupSession& session, std::size_t id, const Item& item,
                                Point end_pt, Point other_pt, const TipCand& tc,
                                Nm stub_snap_lim, std::set<std::size_t>& stub_ids, bool self_stub) {
    World& world = session.world;
    const __int128 ax = static_cast<__int128>(end_pt.x) - other_pt.x;
    const __int128 ay = static_cast<__int128>(end_pt.y) - other_pt.y;
    const __int128 bx = static_cast<__int128>(tc.tip.x) - tc.other.x;
    const __int128 by = static_cast<__int128>(tc.tip.y) - tc.other.y;
    const __int128 denom = ax * by - ay * bx;
    if (denom == 0) return false;
    const __int128 dx = static_cast<__int128>(tc.other.x) - other_pt.x;
    const __int128 dy = static_cast<__int128>(tc.other.y) - other_pt.y;
    const double t = static_cast<double>(dx * by - dy * bx) / static_cast<double>(denom);
    const Point corner{other_pt.x + static_cast<Nm>(std::llround(t * static_cast<double>(end_pt.x - other_pt.x))),
                       other_pt.y + static_cast<Nm>(std::llround(t * static_cast<double>(end_pt.y - other_pt.y)))};
    if (corner == other_pt || corner == tc.other) return false;
    if (length_of(corner, end_pt) > static_cast<double>(stub_snap_lim) ||
        length_of(corner, tc.tip) > static_cast<double>(stub_snap_lim))
        return false;
    if (dot128(corner, other_pt, corner, tc.other) > 0) return false;
    const Item o_item = world.item(tc.oid);
    if (!no_acute_at(world, session.net, other_pt, corner, item.first, item, id, tc.oid, true) ||
        !no_acute_at(world, session.net, tc.other, corner, item.first, o_item, id, tc.oid, true))
        return false;
    const std::size_t mark = world.mark();
    world.remove(id);
    world.remove(tc.oid);
    const Item s1 = make_track_seg(item, other_pt, corner, item.shape.radius);
    const Item s2 = make_track_seg(o_item, tc.other, corner, tc.rad);
    if (item_placeable(world, s1)) {
        const std::size_t nid1 = world.add(s1);
        if (item_placeable(world, s2)) {
            const std::size_t nid2 = world.add(s2);
            if (session.audit.net_sound_for({id, tc.oid, nid1, nid2})) {
                session.record_replaced(id, {nid1}, false, true, false);
                session.record_replaced(tc.oid, {nid2}, false, true, false);
                if (self_stub) {
                    stub_ids.erase(id);
                    stub_ids.insert(nid1);
                }
                if (stub_ids.erase(tc.oid) > 0) stub_ids.insert(nid2);
                ++session.changes;
                session.state_changed = true;
                return true;
            }
        }
    }
    world.rollback(mark);
    return false;
}

static std::vector<TipCand> gather_tip_cands(CleanupSession& session, std::size_t id, const Item& item,
                                             Point end_pt, Nm stub_snap_lim,
                                             const std::set<std::size_t>& stub_ids) {
    World& world = session.world;
    const Item tip_probe{ItemKind::track, session.net, item.first, item.first,
                         disc(end_pt, stub_snap_lim), 0, item.owner, 0, item.sense, 0};
    std::vector<TipCand> tip_cands;
    for (const std::size_t oid : world.meeting(tip_probe)) {
        if (oid == id || !world.present(oid)) continue;
        const Item& o = world.item(oid);
        if (!is_compat_track(o, session.net, item.first, item)) continue;
        const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
        const bool o_mut = oid >= session.audit.fixed_count &&
                           session.owned_slot.count(oid) != 0 &&
                           session.audit.coupled_ids.count(oid) == 0;
        const bool o_st = stub_ids.count(oid) != 0 || oid < session.audit.fixed_count;
        for (std::size_t qe = 0; qe < 2; ++qe) {
            const Point qt = qe == 0 ? q0 : q1;
            const Point qo = qe == 0 ? q1 : q0;
            const double d = length_of(end_pt, qt);
            if (d <= 0.0 || d > static_cast<double>(stub_snap_lim)) continue;
            if (!is_endpoint_deg1_simple(world, session.net, qt, oid, item.first, o, false)) continue;
            tip_cands.push_back({oid, qt, qo, o.shape.radius, d, o_mut, o_st});
        }
    }
    std::sort(tip_cands.begin(), tip_cands.end(), [](const TipCand& a, const TipCand& b) {
        if (a.o_stub != b.o_stub) return a.o_stub;
        return a.dist < b.dist;
    });
    return tip_cands;
}

static bool try_snap_to_tip_cand(CleanupSession& session, std::size_t id, const Item& item,
                                 Point end_pt, Point other_pt, const TipCand& tc,
                                 Nm stub_snap_lim, std::set<std::size_t>& stub_ids, bool self_stub) {
    World& world = session.world;
    const Nm r = item.shape.radius;
    const double sub_micron_lim = constants::sub_micron_seg_limit.value;
    const double sub_micron_cos = constants::sub_micron_acute_cos.value;
    if (other_pt != tc.tip && dot128(tc.tip, other_pt, tc.tip, tc.other) <= 0 &&
        no_acute_at(world, session.net, other_pt, tc.tip, item.first, item, id, invalid_cleanup_id, true) &&
        commit_tip_segs(session, id, item, stub_ids, self_stub, true, {{other_pt, tc.tip}}, r))
        return true;
    if (tc.o_mutable && try_corner_meet_tip(session, id, item, end_pt, other_pt, tc, stub_snap_lim, stub_ids, self_stub))
        return true;
    if (tc.dist >= sub_micron_lim &&
        dot128(end_pt, other_pt, end_pt, tc.tip) <= 0 &&
        dot128(tc.tip, end_pt, tc.tip, tc.other) <= 0 &&
        commit_tip_segs(session, id, item, stub_ids, self_stub, false, {{end_pt, tc.tip}}, std::min(r, tc.rad)))
        return true;
    if (other_pt == tc.tip) return false;
    if (tc.dist <= sub_micron_lim &&
        commit_tip_segs(session, id, item, stub_ids, self_stub, true, {{other_pt, tc.tip}}, r))
        return true;
    const double l1 = length_of(tc.tip, other_pt), l2 = length_of(tc.tip, tc.other);
    if (l1 > 0.0 && l2 > 0.0) {
        const double cos_ang = (static_cast<double>(other_pt.x - tc.tip.x) * static_cast<double>(tc.other.x - tc.tip.x) +
                                static_cast<double>(other_pt.y - tc.tip.y) * static_cast<double>(tc.other.y - tc.tip.y)) /
                               (l1 * l2);
        if (cos_ang <= sub_micron_cos &&
            no_acute_at(world, session.net, other_pt, tc.tip, item.first, item, id, invalid_cleanup_id, true) &&
            commit_tip_segs(session, id, item, stub_ids, self_stub, true, {{other_pt, tc.tip}}, r))
            return true;
    }
    return false;
}

static bool try_pad_edge_snap(CleanupSession& session, std::size_t id, const Item& item,
                              Point end_pt, Point other_pt, Point pc) {
    if (pc == other_pt || pc == end_pt) return false;
    CommitTrackOpts replace_opts;
    replace_opts.replace_self = true;
    if (cross128(other_pt, end_pt, pc) == 0 && dot128(other_pt, end_pt, other_pt, pc) > 0) {
        if (commit_track_segs(session, id, item, {{other_pt, pc}}, item.shape.radius, replace_opts)) return true;
    }
    CommitTrackOpts bridge_opts;
    bridge_opts.replace_self = false;
    for (const std::vector<Point>& pts : octilinear_paths(end_pt, pc)) {
        if (pts.size() < 2 || dot128(other_pt, end_pt, end_pt, pts[1]) < 0) continue;
        std::vector<std::pair<Point, Point>> segs;
        for (std::size_t k = 0; k + 1 < pts.size(); ++k) segs.emplace_back(pts[k], pts[k + 1]);
        if (commit_track_segs(session, id, item, segs, item.shape.radius, bridge_opts)) return false;
    }
    if (dot128(other_pt, end_pt, end_pt, pc) >= 0) {
        commit_track_segs(session, id, item, {{end_pt, pc}}, item.shape.radius, bridge_opts);
    }
    return false;
}

bool try_snap_deg1_tip_or_pad(CleanupSession& session, std::size_t id, std::size_t, const Item& item,
                              std::size_t end_idx, const std::vector<std::size_t>& near_ids,
                              std::set<std::size_t>& stub_ids) {
    const World& world = session.world;
    const Point end_pt = item.shape.core[end_idx];
    const Point other_pt = item.shape.core[1 - end_idx];
    const Nm r = item.shape.radius;
    bool anchored_or_connected = false;
    bool has_pad_edge = false;
    Point pc{};
    double pad_dist = 0.0;
    for (const std::size_t oid : near_ids) {
        if (oid == id) continue;
        const Item& o = world.item(oid);
        if (o.net != session.net || o.kind == ItemKind::keepout || !NetAudit::compatible(item, o) ||
            o.first > item.first || item.first > o.last)
            continue;
        if (o.kind == ItemKind::via && o.shape.core[0] == end_pt) {
            anchored_or_connected = true;
            break;
        }
        if (o.kind == ItemKind::track && o.shape.count >= 2 &&
            (o.shape.core[0] == end_pt || o.shape.core[1] == end_pt)) {
            anchored_or_connected = true;
            break;
        }
        if (o.kind == ItemKind::pad) {
            if (touching(disc(end_pt, 0), o.shape)) {
                anchored_or_connected = true;
                break;
            }
            if (touching(disc(end_pt, r), o.shape)) {
                const Point c = centre_of(o);
                const double d = length_of(end_pt, c);
                if (!has_pad_edge || d < pad_dist) {
                    has_pad_edge = true;
                    pad_dist = d;
                    pc = c;
                }
            }
        }
    }
    if (anchored_or_connected) return false;
    const Nm stub_snap_lim = static_cast<Nm>(constants::deg1_stub_snap_limit.value);
    const std::vector<TipCand> tip_cands = gather_tip_cands(session, id, item, end_pt, stub_snap_lim, stub_ids);
    const bool self_stub = stub_ids.count(id) != 0;
    for (const TipCand& tc : tip_cands) {
        if (self_stub && tc.o_mutable && !tc.o_stub) continue;
        if (try_snap_to_tip_cand(session, id, item, end_pt, other_pt, tc, stub_snap_lim, stub_ids, self_stub))
            return true;
    }
    if (has_pad_edge && try_pad_edge_snap(session, id, item, end_pt, other_pt, pc)) return true;
    return false;
}

}
