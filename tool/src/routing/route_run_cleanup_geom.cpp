#include "route_run_cleanup_internal.hpp"

namespace schgen::route::run_detail {

namespace {

struct OverlapPair {
    std::size_t i = 0;
    std::size_t j = 0;
    double min_dist = 0.0;
};

struct ButtCand {
    std::size_t g_slot = 0;
    std::size_t h_slot = 0;
    Point ep{};
    Point other_pt{};
    Point raw_target{};
    Point target{};
    double dist = 0.0;
    bool guest_mutable = false;
    bool ep_deg1 = false;
};

struct LayerUnion {
    std::size_t layer = 0;
    std::vector<std::size_t> tracks;
    std::map<std::size_t, std::size_t> slot_of;
    std::vector<std::size_t> parent;

    std::size_t find_root(std::size_t x) {
        while (parent[x] != x) x = parent[x] = parent[parent[x]];
        return x;
    }

    void unite(std::size_t a, std::size_t b) {
        const std::size_t ra = find_root(a), rb = find_root(b);
        if (ra != rb) parent[ra] = rb;
    }
};

}

static std::vector<OverlapPair> gather_layer_overlaps(const World& world, LayerUnion& lu) {
    for (std::size_t i = 0; i < lu.tracks.size(); ++i) lu.slot_of[lu.tracks[i]] = i;
    lu.parent.resize(lu.tracks.size());
    std::iota(lu.parent.begin(), lu.parent.end(), std::size_t{0});
    std::vector<OverlapPair> overlaps;
    for (std::size_t i = 0; i < lu.tracks.size(); ++i) {
        const Item& ti = world.item(lu.tracks[i]);
        for (const std::size_t oid : world.meeting(ti)) {
            const auto found = lu.slot_of.find(oid);
            if (found == lu.slot_of.end() || found->second <= i) continue;
            const std::size_t j = found->second;
            const Item& tj = world.item(lu.tracks[j]);
            if (!NetAudit::compatible(ti, tj) || !touching(ti.shape, tj.shape)) continue;
            const double min_d = std::min({
                segment_distance(ti.shape.core[0], tj.shape.core[0], tj.shape.core[1]),
                segment_distance(ti.shape.core[1], tj.shape.core[0], tj.shape.core[1]),
                segment_distance(tj.shape.core[0], ti.shape.core[0], ti.shape.core[1]),
                segment_distance(tj.shape.core[1], ti.shape.core[0], ti.shape.core[1])
            });
            overlaps.push_back({i, j, min_d});
            if (centerline_contact(ti.shape.core[0], ti.shape.core[1], tj.shape.core[0], tj.shape.core[1]))
                lu.unite(i, j);
        }
    }
    if (overlaps.empty()) return overlaps;
    std::stable_sort(overlaps.begin(), overlaps.end(), [](const OverlapPair& a, const OverlapPair& b) {
        return a.min_dist < b.min_dist;
    });
    std::map<std::tuple<std::size_t, bool, std::string>, std::vector<std::size_t>> anchor_groups;
    for (std::size_t i = 0; i < lu.tracks.size(); ++i) {
        const Item& ti = world.item(lu.tracks[i]);
        const std::string skey = ti.sense ? ti.owner : std::string{};
        for (const Point ep : {ti.shape.core[0], ti.shape.core[1]}) {
            const Item probe{ItemKind::track, ti.net, lu.layer, lu.layer, disc(ep, 0), 0, ti.owner, 0, ti.sense, 0};
            for (const std::size_t oid : world.meeting(probe)) {
                const Item& o = world.item(oid);
                if (o.net != ti.net || o.first > lu.layer || lu.layer > o.last || !NetAudit::compatible(ti, o))
                    continue;
                if ((o.kind == ItemKind::pad && touching(disc(ep, 0), o.shape)) ||
                    (o.kind == ItemKind::via && ep == o.shape.core[0]))
                    anchor_groups[{oid, ti.sense, skey}].push_back(i);
            }
        }
    }
    for (const auto& [akey, group] : anchor_groups) {
        (void)akey;
        for (std::size_t k = 1; k < group.size(); ++k) lu.unite(group[0], group[k]);
    }
    return overlaps;
}

static std::vector<ButtCand> build_butt_cands(const CleanupSession& session, const LayerUnion& lu,
                                              std::size_t i, std::size_t j) {
    const World& world = session.world;
    const double split_gap = constants::min_split_gap.value;
    std::vector<ButtCand> cands;
    for (const auto [g_slot, h_slot] : {std::make_pair(i, j), std::make_pair(j, i)}) {
        const std::size_t g_id = lu.tracks[g_slot], h_id = lu.tracks[h_slot];
        const Item& g_it = world.item(g_id);
        const Item& h_it = world.item(h_id);
        const bool g_mut = session.owned_slot.count(g_id) != 0 && session.audit.coupled_ids.count(g_id) == 0;
        const Point h0 = h_it.shape.core[0], h1 = h_it.shape.core[1];
        for (std::size_t end_idx = 0; end_idx < 2; ++end_idx) {
            const Point ep = g_it.shape.core[end_idx];
            const Point other_pt = g_it.shape.core[1 - end_idx];
            const Point raw_target = project_along_leg(h0, h1, ep, false);
            const Point target = snap_point_to_ends(raw_target, h0, h1, split_gap);
            const bool deg1 = is_endpoint_deg1_simple(world, session.net, ep, g_id, lu.layer, g_it, false);
            cands.push_back({g_slot, h_slot, ep, other_pt, raw_target, target,
                             segment_distance(ep, h0, h1), g_mut, deg1});
        }
    }
    std::sort(cands.begin(), cands.end(), [](const ButtCand& a, const ButtCand& b) {
        if (std::abs(a.dist - b.dist) > 1.0) return a.dist < b.dist;
        if (a.guest_mutable != b.guest_mutable) return a.guest_mutable;
        if (a.ep_deg1 != b.ep_deg1) return a.ep_deg1;
        return length_of(a.ep, a.target) < length_of(b.ep, b.target);
    });
    return cands;
}

static bool bridge_segs_clear(const World& world, int net, std::size_t layer, const Item& guest,
                              const std::vector<std::tuple<Point, Point, Nm>>& segs) {
    for (std::size_t si = 0; si < segs.size(); ++si) {
        const Point sa = std::get<0>(segs[si]), sb = std::get<1>(segs[si]);
        if (sa == sb) continue;
        if (exact_seg_exists(world, net, sa, sb, layer, guest) ||
            strictly_crosses_same_net(world, net, sa, sb, layer, guest) ||
            !no_acute_at(world, net, sa, sb, layer, guest, invalid_cleanup_id, invalid_cleanup_id, false) ||
            !no_acute_at(world, net, sb, sa, layer, guest, invalid_cleanup_id, invalid_cleanup_id, false))
            return false;
        for (std::size_t sj = si + 1; sj < segs.size(); ++sj) {
            const Point qa = std::get<0>(segs[sj]), qb = std::get<1>(segs[sj]);
            if ((sa == qa && sb == qb) || (sa == qb && sb == qa)) return false;
        }
    }
    return true;
}

static bool try_commit_butt_segs(CleanupSession& session, LayerUnion& lu, const ButtCand& c,
                                 std::size_t i, std::size_t j, const Item& guest, bool replace_guest,
                                 const std::vector<std::tuple<Point, Point, Nm>>& segs) {
    if (!replace_guest && !bridge_segs_clear(session.world, session.net, lu.layer, guest, segs)) return false;
    std::vector<Item> pieces;
    pieces.reserve(segs.size());
    for (const auto& [sa, sb, rad] : segs) {
        if (sa == sb) continue;
        pieces.push_back(make_track_seg(guest, sa, sb, rad));
    }
    if (pieces.empty()) return false;
    const std::size_t old_id = lu.tracks[c.g_slot];
    CommitTrackOpts opts;
    opts.replace_self = replace_guest;
    opts.check_net_sound = replace_guest;
    opts.clear_non_sense_owner = true;
    opts.track_slot = true;
    std::vector<std::size_t> laid;
    if (!commit_track_items(session, {old_id}, pieces, opts, &laid)) return false;
    if (replace_guest) {
        lu.slot_of.erase(old_id);
        lu.tracks[c.g_slot] = laid.front();
        lu.slot_of[laid.front()] = c.g_slot;
        for (std::size_t k = 1; k < laid.size(); ++k) {
            const std::size_t new_slot = lu.tracks.size();
            lu.tracks.push_back(laid[k]);
            lu.parent.push_back(new_slot);
            lu.slot_of[laid[k]] = new_slot;
            lu.unite(c.g_slot, new_slot);
        }
    } else {
        for (const std::size_t nid : laid) {
            const std::size_t new_slot = lu.tracks.size();
            lu.tracks.push_back(nid);
            lu.parent.push_back(new_slot);
            lu.slot_of[nid] = new_slot;
            lu.unite(c.g_slot, new_slot);
        }
    }
    lu.unite(i, j);
    return true;
}

static bool host_end_acute_check(Point tgt, Point h0, Point h1, Point pen) {
    if (tgt != h0 && tgt != h1) return true;
    const Point h_other = tgt == h0 ? h1 : h0;
    return dot128(tgt, h_other, tgt, pen) <= 0;
}

static bool try_close_butt_with_target(CleanupSession& session, LayerUnion& lu, const ButtCand& c,
                                       std::size_t i, std::size_t j, const Item& guest,
                                       Point h0, Point h1, Nm bridge_rad, Point tgt) {
    const World& world = session.world;
    const double split_gap = constants::min_split_gap.value;
    if (c.ep == tgt) {
        lu.unite(i, j);
        return true;
    }
    if (c.guest_mutable && c.other_pt != tgt && cross128(c.other_pt, c.ep, tgt) == 0 &&
        dot128(c.other_pt, c.ep, c.ep, tgt) > 0 &&
        try_commit_butt_segs(session, lu, c, i, j, guest, true, {{c.other_pt, tgt, guest.shape.radius}}))
        return true;
    if (c.guest_mutable && c.ep_deg1 && c.other_pt != tgt) {
        for (const std::vector<Point>& pts : octilinear_paths(c.other_pt, tgt)) {
            if (pts.size() < 2 || has_micro_leg(pts, split_gap)) continue;
            if (!no_acute_at(world, session.net, c.other_pt, pts[1], lu.layer, guest, lu.tracks[c.g_slot], invalid_cleanup_id, false))
                continue;
            if (!host_end_acute_check(tgt, h0, h1, pts[pts.size() - 2])) continue;
            std::vector<std::tuple<Point, Point, Nm>> segs;
            for (std::size_t k = 0; k + 1 < pts.size(); ++k) segs.emplace_back(pts[k], pts[k + 1], guest.shape.radius);
            if (try_commit_butt_segs(session, lu, c, i, j, guest, true, segs)) return true;
        }
    }
    if (c.guest_mutable && c.ep_deg1 && dot128(c.other_pt, c.ep, c.ep, tgt) < 0) {
        if (const std::optional<Point> proj = project_strict_inside(c.other_pt, c.ep, tgt)) {
            for (const std::vector<Point>& pts : octilinear_paths(*proj, tgt)) {
                if (pts.size() < 2 || dot128(c.other_pt, *proj, *proj, pts[1]) < 0 || has_micro_leg(pts, split_gap))
                    continue;
                if (!host_end_acute_check(tgt, h0, h1, pts[pts.size() - 2])) continue;
                std::vector<std::tuple<Point, Point, Nm>> segs{{c.other_pt, *proj, guest.shape.radius}};
                for (std::size_t k = 0; k + 1 < pts.size(); ++k) segs.emplace_back(pts[k], pts[k + 1], bridge_rad);
                if (try_commit_butt_segs(session, lu, c, i, j, guest, true, segs)) return true;
            }
            if (dot128(c.other_pt, *proj, *proj, tgt) >= 0 &&
                try_commit_butt_segs(session, lu, c, i, j, guest, true,
                                     {{c.other_pt, *proj, guest.shape.radius}, {*proj, tgt, bridge_rad}}))
                return true;
        }
    }
    if (c.ep != tgt) {
        for (const std::vector<Point>& pts : octilinear_paths(c.ep, tgt)) {
            if (pts.size() < 2 || has_micro_leg(pts, split_gap)) continue;
            if (dot128(c.other_pt, c.ep, c.ep, pts[1]) < 0) continue;
            if (!host_end_acute_check(tgt, h0, h1, pts[pts.size() - 2])) continue;
            std::vector<std::tuple<Point, Point, Nm>> segs;
            for (std::size_t k = 0; k + 1 < pts.size(); ++k) segs.emplace_back(pts[k], pts[k + 1], bridge_rad);
            if (try_commit_butt_segs(session, lu, c, i, j, guest, false, segs)) return true;
        }
        if (try_commit_butt_segs(session, lu, c, i, j, guest, false, {{c.ep, tgt, bridge_rad}})) return true;
    }
    if (tgt == c.target && c.raw_target != c.target && c.ep != c.raw_target &&
        try_commit_butt_segs(session, lu, c, i, j, guest, false, {{c.ep, c.raw_target, bridge_rad}}))
        return true;
    return false;
}

static void process_layer_butt_joints(CleanupSession& session, LayerUnion& lu, bool close_same_comp) {
    const World& world = session.world;
    if (lu.tracks.size() < 2) return;
    const std::vector<OverlapPair> overlaps = gather_layer_overlaps(world, lu);
    if (overlaps.empty()) return;
    for (const OverlapPair& ov : overlaps) {
        const std::size_t i = ov.i, j = ov.j;
        if (!close_same_comp && lu.find_root(i) == lu.find_root(j)) continue;
        if (!world.present(lu.tracks[i]) || !world.present(lu.tracks[j])) continue;
        const Item ta = world.item(lu.tracks[i]), tb = world.item(lu.tracks[j]);
        if (!NetAudit::compatible(ta, tb) || !touching(ta.shape, tb.shape)) continue;
        if (centerline_contact(ta.shape.core[0], ta.shape.core[1], tb.shape.core[0], tb.shape.core[1])) {
            lu.unite(i, j);
            continue;
        }
        if (close_same_comp) {
            const auto touches_pad = [&](const Item& tr, Point pt) {
                const Item probe{ItemKind::track, session.net, lu.layer, lu.layer, disc(pt, tr.shape.radius), 0, tr.owner, 0, tr.sense, 0};
                bool hit = false;
                world.each_meeting(probe, [&](std::size_t oid) -> bool {
                    const Item& o = world.item(oid);
                    if (o.kind == ItemKind::pad && o.net == session.net && o.first <= lu.layer && lu.layer <= o.last &&
                        NetAudit::compatible(tr, o)) {
                        hit = true;
                        return false;
                    }
                    return true;
                }, session.net);
                return hit;
            };
            const auto is_floating_tip = [&](std::size_t id, const Item& tr, Point pt) {
                return track_degree_at(world, session.net, pt, lu.layer, tr, id) == 0 &&
                       !is_anchored_vertex_at(world, session.net, pt, lu.layer, tr) &&
                       !touches_pad(tr, pt);
            };
            const auto has_open_tip = [&](std::size_t id, const Item& tr) {
                return is_floating_tip(id, tr, tr.shape.core[0]) || is_floating_tip(id, tr, tr.shape.core[1]);
            };
            if (lu.find_root(i) == lu.find_root(j) &&
                !has_open_tip(lu.tracks[i], ta) && !has_open_tip(lu.tracks[j], tb))
                continue;
        }
        for (const ButtCand& c : build_butt_cands(session, lu, i, j)) {
            if (c.ep == c.target) {
                lu.unite(i, j);
                break;
            }
            const Item guest = world.item(lu.tracks[c.g_slot]);
            const Item host = world.item(lu.tracks[c.h_slot]);
            const Nm bridge_rad = std::min(guest.shape.radius, host.shape.radius);
            const Nm class_min_rad =
                std::max(session.board.rules.least_track,
                         session.board.nets[static_cast<std::size_t>(session.net)].min_track) / 2;
            const Point h0 = host.shape.core[0], h1 = host.shape.core[1];
            std::vector<Point> targets{c.target};
            const std::array<Point, 2> host_ends =
                length_of(c.ep, h0) <= length_of(c.ep, h1) ? std::array<Point, 2>{h0, h1} : std::array<Point, 2>{h1, h0};
            for (const Point& he : host_ends) {
                if (std::find(targets.begin(), targets.end(), he) == targets.end()) targets.push_back(he);
            }
            bool closed = false;
            for (const Point& tgt : targets) {
                if (try_close_butt_with_target(session, lu, c, i, j, guest, h0, h1, bridge_rad, tgt) ||
                    (close_same_comp && class_min_rad > 0 && class_min_rad < bridge_rad &&
                     try_close_butt_with_target(session, lu, c, i, j, guest, h0, h1, class_min_rad, tgt))) {
                    closed = true;
                    break;
                }
            }
            if (closed) break;
        }
    }
}

static void run_snap_butt_joints_mode(CleanupSession& session, bool close_same_comp) {
    const World& world = session.world;
    session.init_owned_slot();
    std::map<std::size_t, std::vector<std::size_t>> layer_tracks;
    std::set<std::size_t> seen_tracks;
    const auto add_track = [&](std::size_t id) {
        if (id == invalid_cleanup_id || !world.present(id) || !seen_tracks.insert(id).second) return;
        const Item& item = world.item(id);
        if (item.kind != ItemKind::track || item.net != session.net ||
            item.shape.count < 2 || item.shape.core[0] == item.shape.core[1])
            return;
        layer_tracks[item.first].push_back(id);
    };
    for (std::size_t id = 0; id < session.audit.fixed_count; ++id) add_track(id);
    for (const std::size_t id : session.audit.owned) add_track(id);
    for (auto& [layer, tracks] : layer_tracks) {
        LayerUnion lu;
        lu.layer = layer;
        lu.tracks = std::move(tracks);
        process_layer_butt_joints(session, lu, close_same_comp);
    }
}

static void run_snap_butt_joints_for_net(CleanupSession& session) {
    run_snap_butt_joints_mode(session, false);
}

static void run_snap_open_tip_butt_joints_for_net(CleanupSession& session) {
    run_snap_butt_joints_mode(session, true);
}

std::size_t snap_butt_joints(World& world, std::vector<State>& states,
                             const std::vector<char>* filter, std::vector<char>* changed) {
    return run_cleanup_states(world, states, filter, changed, run_snap_butt_joints_for_net);
}

std::size_t snap_open_tip_butt_joints(World& world, std::vector<State>& states,
                                      const std::vector<char>* filter, std::vector<char>* changed) {
    return run_cleanup_states(world, states, filter, changed, run_snap_open_tip_butt_joints_for_net);
}

}
