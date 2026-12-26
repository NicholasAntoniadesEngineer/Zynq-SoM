#include "route_run_cleanup_internal.hpp"

namespace schgen::route::run_detail {

std::size_t track_degree_at(const World& world, int net, Point v, std::size_t layer,
                            const Item& ref_item, std::size_t ignore_id) {
    std::size_t deg = 0;
    const Item probe{ItemKind::track, net, layer, layer, disc(v, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
    for (const std::size_t oid : world.meeting(probe)) {
        if (oid == ignore_id) continue;
        const Item& o = world.item(oid);
        if (!is_compat_track(o, net, layer, ref_item, false)) continue;
        if (o.shape.core[0] == v || o.shape.core[1] == v) ++deg;
    }
    return deg;
}

bool has_obtuse_bridge(const World& world, int net, Point vA, Point farA, Point vB, Point farB,
                       std::size_t layer, const Item& ref_item, std::size_t ig1, std::size_t ig2) {
    const Item probe{ItemKind::track, net, layer, layer, disc(vA, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
    for (const std::size_t oid : world.meeting(probe)) {
        if (oid == ig1 || oid == ig2 || !world.present(oid)) continue;
        const Item& o = world.item(oid);
        if (!is_compat_track(o, net, layer, ref_item, false)) continue;
        const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
        if ((q0 == vA && q1 == vB) || (q1 == vA && q0 == vB)) {
            if (dot128(vA, vB, vA, farA) <= 0 && dot128(vB, vA, vB, farB) <= 0) return true;
        }
    }
    return false;
}

bool no_near_acute_at(const World& world, int net, Point v, Point next_pt, std::size_t layer,
                      const Item& ref_item, std::size_t ig1, std::size_t ig2) {
    if (v == next_pt) return true;
    const Item probe{ItemKind::track, net, layer, layer, disc(v, ref_item.shape.radius), 0,
                     ref_item.owner, 0, ref_item.sense, 0};
    for (const std::size_t oid : world.meeting(probe)) {
        if (oid == ig1 || oid == ig2 || !world.present(oid)) continue;
        const Item& o = world.item(oid);
        if (!is_compat_track(o, net, layer, ref_item)) continue;
        const double r_sum = static_cast<double>(ref_item.shape.radius + o.shape.radius);
        for (std::size_t end_i = 0; end_i < 2; ++end_i) {
            const Point qv = o.shape.core[end_i], qfar = o.shape.core[1 - end_i];
            if (qv == v || qfar == v || next_pt == qv) continue;
            const double gap = length_of(v, qv);
            if (gap <= 0.0 || gap > r_sum) continue;
            const double c = dir_cos(v, next_pt, qv, qfar);
            if (c > near_acute_cos_min.value && c < near_notch_cos_max.value &&
                !has_obtuse_bridge(world, net, v, next_pt, qv, qfar, layer, ref_item, ig1, ig2))
                return false;
        }
    }
    return true;
}

bool pieces_valid_acute(const World& world, int net, const std::vector<Item>& pieces,
                        std::size_t layer, const Item& ref_item, std::size_t ig1, std::size_t ig2) {
    const double micro_lim = constants::micro_seg_collapse.value;
    if (pieces.empty()) return false;
    for (std::size_t pi = 0; pi < pieces.size(); ++pi) {
        const Point pa = pieces[pi].shape.core[0], pb = pieces[pi].shape.core[1];
        if (pa == pb || length_of(pa, pb) < micro_lim) return false;
        if (exact_seg_exists(world, net, pa, pb, layer, ref_item, ig1, ig2)) return false;
        if (strictly_crosses_same_net(world, net, pa, pb, layer, ref_item, ig1, ig2)) return false;
        for (std::size_t pj = pi + 1; pj < pieces.size(); ++pj) {
            const Point qa = pieces[pj].shape.core[0], qb = pieces[pj].shape.core[1];
            if ((pa == qa && pb == qb) || (pa == qb && pb == qa)) return false;
        }
    }
    return true;
}

bool commit_replace_acute(CleanupSession& session, const std::vector<std::size_t>& remove_ids,
                          const std::vector<Item>& pieces, bool strict_acute) {
    World& world = session.world;
    const Item ref1 = world.item(remove_ids.front());
    const std::size_t layer = ref1.first;
    std::set<std::pair<Nm, Nm>> local_verts;
    std::size_t acute_before = 0;
    if (strict_acute) {
        const std::size_t ig1 = remove_ids[0];
        const std::size_t ig2 = remove_ids.size() > 1 ? remove_ids[1] : invalid_cleanup_id;
        if (!pieces_valid_acute(world, session.net, pieces, layer, ref1, ig1, ig2)) return false;
        for (const std::size_t rid : remove_ids) {
            const Item& r = world.item(rid);
            local_verts.insert({r.shape.core[0].x, r.shape.core[0].y});
            local_verts.insert({r.shape.core[1].x, r.shape.core[1].y});
        }
        for (const Item& piece : pieces) {
            local_verts.insert({piece.shape.core[0].x, piece.shape.core[0].y});
            local_verts.insert({piece.shape.core[1].x, piece.shape.core[1].y});
        }
        for (const auto& [vx, vy] : local_verts)
            acute_before += count_acute_at(world, session.net, {vx, vy}, layer, ref1);
    }
    const std::size_t mark = world.mark();
    for (const std::size_t rid : remove_ids) world.remove(rid);
    std::vector<std::size_t> laid;
    bool ok = true;
    for (const Item& piece : pieces) {
        if (piece.shape.core[0] == piece.shape.core[1]) continue;
        if (!item_placeable(world, piece)) {
            ok = false;
            break;
        }
        laid.push_back(world.add(piece));
    }
    if (ok && !laid.empty()) {
        if (strict_acute) {
            std::size_t acute_after = 0;
            for (const auto& [vx, vy] : local_verts)
                acute_after += count_acute_at(world, session.net, {vx, vy}, layer, ref1);
            if (!(acute_after < acute_before)) {
                world.rollback(mark);
                return false;
            }
        }
        std::vector<std::size_t> affected = remove_ids;
        affected.insert(affected.end(), laid.begin(), laid.end());
        if (session.pour_ok_for_layer(layer) && session.audit.net_sound_for(affected)) {
            bool any_coupled = false;
            for (const std::size_t rid : remove_ids) {
                session.audit.inherit_terms(rid, laid);
                if (session.audit.coupled_ids.erase(rid) != 0) any_coupled = true;
                session.replaced[rid] = laid;
                session.mark_dead(rid, false);
            }
            for (const std::size_t nid : laid) {
                session.audit.owned.push_back(nid);
                session.owned_set.insert(nid);
                if (any_coupled) session.audit.coupled_ids.insert(nid);
            }
            session.state_changed = true;
            ++session.changes;
            return true;
        }
    }
    world.rollback(mark);
    return false;
}

static bool endpoints_locally_connected(const World& world, int net, Point p0, Point p1,
                                        std::size_t layer, const Item& ref_item, double walk_lim) {
    if (p0 == p1) return true;
    std::map<std::pair<Nm, Nm>, double> dist;
    std::set<std::pair<double, std::pair<Nm, Nm>>> open;
    const std::pair<Nm, Nm> start{p0.x, p0.y}, goal{p1.x, p1.y};
    dist[start] = 0.0;
    open.insert({0.0, start});
    while (!open.empty()) {
        const auto [d, uk] = *open.begin();
        open.erase(open.begin());
        if (uk == goal) return true;
        if (d > walk_lim) break;
        const auto dit = dist.find(uk);
        if (dit != dist.end() && d > dit->second) continue;
        const Point u{uk.first, uk.second};
        const Item probe{ItemKind::track, net, layer, layer, disc(u, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
        for (const std::size_t oid : world.meeting(probe)) {
            const Item& o = world.item(oid);
            if (o.net != net || o.first > layer || layer > o.last || !NetAudit::compatible(ref_item, o)) continue;
            if (o.kind == ItemKind::pad && touching(disc(u, 0), o.shape) && touching(disc(p1, 0), o.shape))
                return true;
            if (o.kind == ItemKind::via && u == o.shape.core[0] && p1 == o.shape.core[0]) return true;
            if (o.kind != ItemKind::track || o.first != layer || o.shape.count < 2) continue;
            const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
            if (q0 == q1 || (q0 != u && q1 != u)) continue;
            const Point nxt = q0 == u ? q1 : q0;
            const double nd = d + length_of(u, nxt);
            if (nd > walk_lim) continue;
            const std::pair<Nm, Nm> nk{nxt.x, nxt.y};
            const auto nit = dist.find(nk);
            if (nit == dist.end() || nd < nit->second) {
                dist[nk] = nd;
                open.insert({nd, nk});
            }
        }
    }
    return false;
}

static void scan_near_parallel_or_acute(const CleanupSession& session, std::size_t id, const Item& item,
                                        double seg_len, bool& has_near_parallel_wider,
                                        bool& has_near_parallel_narrower, bool& has_near_acute) {
    const World& world = session.world;
    const double cycle_lim = constants::cycle_prune_limit.value;
    const Point p0 = item.shape.core[0], p1 = item.shape.core[1];
    if (p0 == p1) return;
    for (const std::size_t oid : world.meeting(item)) {
        if (oid == id || !world.present(oid)) continue;
        const Item& o = world.item(oid);
        if (!is_compat_track(o, session.net, item.first, item)) continue;
        const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
        const double r_sum = static_cast<double>(item.shape.radius + o.shape.radius);
        const double o_len = length_of(q0, q1);
        if (std::abs(dir_cos(p0, p1, q0, q1)) >= near_parallel_cos.value &&
            segment_distance(p0, q0, q1) <= r_sum && segment_distance(p1, q0, q1) <= r_sum) {
            const bool o_imm = oid < session.audit.fixed_count || session.owned_set.count(oid) == 0 ||
                               session.audit.coupled_ids.count(oid) != 0;
            const bool o_pref = o.shape.radius > item.shape.radius ||
                                (o.shape.radius == item.shape.radius &&
                                 (o_imm || o_len > seg_len || (o_len == seg_len && oid < id)));
            if (o_pref) has_near_parallel_wider = true;
            else if (o_imm || o_len > cycle_lim) has_near_parallel_narrower = true;
        }
        for (std::size_t e_self = 0; e_self < 2 && !has_near_acute; ++e_self) {
            const Point v_self = item.shape.core[e_self], far_self = item.shape.core[1 - e_self];
            for (std::size_t e_other = 0; e_other < 2; ++e_other) {
                const Point v_other = o.shape.core[e_other], far_other = o.shape.core[1 - e_other];
                if (length_of(v_self, v_other) > r_sum) continue;
                const double c = dir_cos(v_self, far_self, v_other, far_other);
                if (c > near_acute_cos_min.value && c < near_acute_cos_max.value) {
                    has_near_acute = true;
                    break;
                }
            }
        }
    }
}

static bool try_prune_single_acute_edge(CleanupSession& session, std::size_t id) {
    World& world = session.world;
    const double micro_lim = constants::micro_seg_collapse.value;
    const double cycle_lim = constants::cycle_prune_limit.value;
    const Item item = world.item(id);
    if (item.kind != ItemKind::track || item.shape.count < 2) return false;
    const Point p0 = item.shape.core[0], p1 = item.shape.core[1];
    const double seg_len = p0 == p1 ? 0.0 : length_of(p0, p1);
    if (p0 != p1 && seg_len > cycle_lim) return false;
    const std::size_t acute_before = count_acute_at(world, session.net, p0, item.first, item) +
                                     (p0 == p1 ? std::size_t{0} : count_acute_at(world, session.net, p1, item.first, item));
    const bool touches_acute = acute_before > 0;
    const bool in_basic_lim = p0 == p1 || seg_len <= (touches_acute ? cycle_lim : micro_lim);
    bool has_near_parallel_wider = false, has_near_parallel_narrower = false, has_near_acute = false;
    scan_near_parallel_or_acute(session, id, item, seg_len,
                                has_near_parallel_wider, has_near_parallel_narrower, has_near_acute);
    if (!in_basic_lim && !has_near_parallel_wider && !has_near_parallel_narrower && !has_near_acute) return false;
    const bool p0_via = is_via_center_at(world, session.net, p0, item.first, item);
    const bool p1_via = is_via_center_at(world, session.net, p1, item.first, item);
    const bool via_deg_one = (p1_via && !p0_via && track_degree_at(world, session.net, p0, item.first, item, id) == 1) ||
                             (p0_via && !p1_via && track_degree_at(world, session.net, p1, item.first, item, id) == 1);
    const bool via_center_protected = (p0_via && track_degree_at(world, session.net, p0, item.first, item, id) == 0) ||
                                      (p1_via && track_degree_at(world, session.net, p1, item.first, item, id) == 0);
    const std::size_t mark = world.mark();
    world.remove(id);
    const std::size_t acute_after = count_acute_at(world, session.net, p0, item.first, item) +
                                    (p0 == p1 ? std::size_t{0} : count_acute_at(world, session.net, p1, item.first, item));
    const bool heals_acute = in_basic_lim && touches_acute && acute_after < acute_before;
    const bool closes_loop = seg_len <= micro_lim && acute_after <= acute_before &&
                             endpoints_locally_connected(world, session.net, p0, p1, item.first, item, cycle_lim);
    bool redundant_overlap = false, near_acute_loop = false;
    if (!via_center_protected && acute_after <= acute_before &&
        (has_near_parallel_wider || has_near_parallel_narrower || has_near_acute)) {
        const bool local_conn = endpoints_locally_connected(world, session.net, p0, p1, item.first, item, cycle_lim);
        if ((has_near_parallel_wider || has_near_parallel_narrower) && local_conn) redundant_overlap = true;
        if (has_near_acute && local_conn) near_acute_loop = true;
    }
    const bool basic_ok = !via_center_protected && (!via_deg_one || heals_acute || closes_loop) && (heals_acute || closes_loop);
    if ((basic_ok || redundant_overlap || near_acute_loop) &&
        session.pour_ok_for_layer(item.first) && session.audit.net_sound_for({id})) {
        session.record_gone(id);
        session.state_changed = true;
        ++session.changes;
        return true;
    }
    world.rollback(mark);
    return false;
}

bool heal_acute_prune_pass(CleanupSession& session) {
    bool pass_changed = false;
    const std::size_t snap_count = session.audit.owned.size();
    for (std::size_t idx = 0; idx < snap_count; ++idx) {
        const std::size_t id = session.audit.owned[idx];
        if (id == invalid_cleanup_id || !session.world.present(id) || session.audit.coupled_ids.count(id) != 0)
            continue;
        if (try_prune_single_acute_edge(session, id)) pass_changed = true;
    }
    CollapseOpts opts;
    opts.max_len = constants::micro_seg_collapse.value;
    opts.inclusive_len = true;
    opts.skip_coupled = true;
    opts.anchor_pads_and_vias = true;
    opts.include_keep_neighbors = true;
    opts.check_long_oct_break = true;
    opts.strict_dot_acute = true;
    opts.repeat_until_fixed = false;
    if (run_short_seg_collapse(session, opts) > 0) pass_changed = true;
    if (run_collinear_merge_pass(session, false, false, true)) pass_changed = true;
    return pass_changed;
}

}
