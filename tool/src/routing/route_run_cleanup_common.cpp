#include "route_run_cleanup_internal.hpp"

namespace schgen::route::run_detail {

CleanupSession::CleanupSession(World& w, State& s)
    : world(w), board(w.board()), state(s), audit(w, s), net(audit.net) {
    if (!audit.owned.empty()) net_mark = world.mark();
}

void CleanupSession::init_owned_set() {
    owned_set.clear();
    for (const std::size_t id : audit.owned) {
        if (id != invalid_cleanup_id && world.present(id)) owned_set.insert(id);
    }
}

void CleanupSession::init_owned_slot() {
    owned_slot.clear();
    for (std::size_t i = 0; i < audit.owned.size(); ++i) {
        const std::size_t id = audit.owned[i];
        if (id != invalid_cleanup_id && world.present(id)) owned_slot[id] = i;
    }
}

void CleanupSession::mark_dead(std::size_t id, bool erase_slot) {
    owned_set.erase(id);
    if (erase_slot) {
        const auto it = owned_slot.find(id);
        if (it != owned_slot.end()) {
            if (it->second < audit.owned.size()) audit.owned[it->second] = invalid_cleanup_id;
            owned_slot.erase(it);
            return;
        }
    }
    for (std::size_t& slot : audit.owned) {
        if (slot == id) slot = invalid_cleanup_id;
    }
}

void CleanupSession::record_replaced(std::size_t old_id, const std::vector<std::size_t>& new_ids,
                                     bool inherit_coupled, bool track_slot, bool track_set) {
    audit.inherit_terms(old_id, new_ids);
    const bool was_coupled = inherit_coupled && audit.coupled_ids.erase(old_id) != 0;
    replaced[old_id] = new_ids;
    mark_dead(old_id, track_slot);
    for (const std::size_t nid : new_ids) {
        if (track_slot) owned_slot[nid] = audit.owned.size();
        audit.owned.push_back(nid);
        if (track_set) owned_set.insert(nid);
        if (was_coupled) audit.coupled_ids.insert(nid);
    }
}

void CleanupSession::record_extra(const std::vector<std::size_t>& new_ids, bool track_slot, bool track_set) {
    for (const std::size_t nid : new_ids) {
        extra_items.push_back(nid);
        if (track_slot) owned_slot[nid] = audit.owned.size();
        audit.owned.push_back(nid);
        if (track_set) owned_set.insert(nid);
    }
}

void CleanupSession::record_gone(std::size_t id, std::size_t slot_hint, bool erase_coupled) {
    if (erase_coupled) audit.coupled_ids.erase(id);
    gone.insert(id);
    if (slot_hint < audit.owned.size() && audit.owned[slot_hint] == id) {
        audit.owned[slot_hint] = invalid_cleanup_id;
        owned_set.erase(id);
        owned_slot.erase(id);
    } else {
        mark_dead(id, !owned_slot.empty());
    }
}

bool CleanupSession::pour_ok_for_layer(std::size_t layer) const {
    return !state.job.plane || !audit.was_pour_ok ||
           board.rules.layers[layer].kind != LayerKind::plane || world.pour_holds(net);
}

bool CleanupSession::finalize(std::size_t& total_out, std::size_t s_idx, std::vector<char>* changed) {
    if (!state_changed) return false;
    if (audit.net_sound()) {
        audit.finish(replaced, gone, extra_items);
        total_out += changes;
        if (changed) (*changed)[s_idx] = 1;
        return true;
    }
    world.rollback(net_mark);
    return false;
}

double dir_cos(Point a0, Point a1, Point b0, Point b1) {
    const double la = length_of(a0, a1);
    const double lb = length_of(b0, b1);
    if (la <= 0.0 || lb <= 0.0) return 0.0;
    const double ax = static_cast<double>(a1.x - a0.x) / la;
    const double ay = static_cast<double>(a1.y - a0.y) / la;
    const double bx = static_cast<double>(b1.x - b0.x) / lb;
    const double by = static_cast<double>(b1.y - b0.y) / lb;
    return ax * bx + ay * by;
}

bool centerline_contact(Point a0, Point a1, Point b0, Point b1) {
    if (a0 == b0 || a0 == b1 || a1 == b0 || a1 == b1) return true;
    if (segment_distance(a0, b0, b1) <= 1.0 || segment_distance(a1, b0, b1) <= 1.0 ||
        segment_distance(b0, a0, a1) <= 1.0 || segment_distance(b1, a0, a1) <= 1.0)
        return true;
    const __int128 rx = static_cast<__int128>(a1.x) - a0.x;
    const __int128 ry = static_cast<__int128>(a1.y) - a0.y;
    const __int128 sx = static_cast<__int128>(b1.x) - b0.x;
    const __int128 sy = static_cast<__int128>(b1.y) - b0.y;
    const __int128 denom = rx * sy - ry * sx;
    if (denom == 0) return false;
    const __int128 qpx = static_cast<__int128>(b0.x) - a0.x;
    const __int128 qpy = static_cast<__int128>(b0.y) - a0.y;
    const __int128 num_t = qpx * sy - qpy * sx;
    const __int128 num_u = qpx * ry - qpy * rx;
    const bool t_ok = denom > 0 ? (num_t >= 0 && num_t <= denom) : (num_t <= 0 && num_t >= denom);
    const bool u_ok = denom > 0 ? (num_u >= 0 && num_u <= denom) : (num_u <= 0 && num_u >= denom);
    return t_ok && u_ok;
}

bool segments_strictly_cross(Point a, Point b, Point q0, Point q1) {
    const __int128 c1 = cross128(a, b, q0), c2 = cross128(a, b, q1);
    const __int128 c3 = cross128(q0, q1, a), c4 = cross128(q0, q1, b);
    return ((c1 > 0 && c2 < 0) || (c1 < 0 && c2 > 0)) && ((c3 > 0 && c4 < 0) || (c3 < 0 && c4 > 0));
}

static bool track_crosses_split_world(const World& world, const Item& item) {
    const Board& board = world.board();
    if (item.kind != ItemKind::track || item.shape.count < 2 || item.net == no_net ||
        !board.nets[static_cast<std::size_t>(item.net)].bound)
        return false;
    const Point from = item.shape.core[0], to = item.shape.core[1];
    int before = world.ground_under(item.first, from);
    const Box seg_box{std::min(from.x, to.x), std::min(from.y, to.y), std::max(from.x, to.x), std::max(from.y, to.y)};
    if (before >= 0 && world.plane_box_uniform(item.first, seg_box, before)) return false;
    const std::int64_t steps =
        std::max<std::int64_t>(1, static_cast<std::int64_t>(length_of(from, to) / constants::split_probe.value) + 1);
    for (std::int64_t step = 1; step <= steps; ++step) {
        const Point at{from.x + (to.x - from.x) * step / steps, from.y + (to.y - from.y) * step / steps};
        const int here = world.ground_under(item.first, at);
        if (before > 0 && here == 0 ? !world.gap_holds(item.first, at, item.net)
                                    : before > 0 ? here != before : before < 0 && here < 0)
            return true;
        before = here;
    }
    return false;
}

bool item_placeable(const World& world, const Item& item) {
    const Board& board = world.board();
    return within(item.shape, board.outline, board.rules.edge_clearance) &&
           !world.has_conflict(item) && !track_crosses_split_world(world, item);
}

Item make_track_seg(const Item& base, Point p_from, Point p_to, Nm rad) {
    Item seg = base;
    seg.shape = capsule(p_from, p_to, rad);
    return seg;
}

bool is_compat_track(const Item& o, int net, std::size_t layer, const Item& ref_item, bool non_degenerate) {
    if (o.kind != ItemKind::track || o.net != net || o.first != layer ||
        !NetAudit::compatible(ref_item, o) || o.shape.count < 2)
        return false;
    return !non_degenerate || o.shape.core[0] != o.shape.core[1];
}

bool is_via_center_at(const World& world, int net, Point v, std::size_t layer, const Item& ref_item) {
    const Item probe{ItemKind::track, net, layer, layer, disc(v, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
    bool found = false;
    world.each_meeting(probe, [&](std::size_t oid) -> bool {
        const Item& o = world.item(oid);
        if (o.net == net && o.kind == ItemKind::via && o.first <= layer && layer <= o.last &&
            NetAudit::compatible(ref_item, o) && v == o.shape.core[0]) {
            found = true;
            return false;
        }
        return true;
    }, net);
    return found;
}

bool is_anchored_vertex_at(const World& world, int net, Point v, std::size_t layer, const Item& ref_item) {
    const Item probe{ItemKind::track, net, layer, layer, disc(v, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
    bool anchored = false;
    world.each_meeting(probe, [&](std::size_t oid) -> bool {
        const Item& o = world.item(oid);
        if (o.net != net || o.first > layer || layer > o.last || !NetAudit::compatible(ref_item, o)) return true;
        if ((o.kind == ItemKind::pad && touching(disc(v, 0), o.shape)) ||
            (o.kind == ItemKind::via && v == o.shape.core[0])) {
            anchored = true;
            return false;
        }
        return true;
    }, net);
    return anchored;
}

bool is_endpoint_deg1_simple(const World& world, int net, Point ep, std::size_t self_id, std::size_t layer,
                             const Item& ref_item, bool via_touch_any) {
    const Item probe{ItemKind::track, net, layer, layer, disc(ep, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
    bool deg1 = true;
    world.each_meeting(probe, [&](std::size_t oid) -> bool {
        if (oid == self_id) return true;
        const Item& o = world.item(oid);
        if (o.net != net || o.kind == ItemKind::keepout || o.first > layer || layer > o.last ||
            !NetAudit::compatible(ref_item, o))
            return true;
        if ((o.kind == ItemKind::pad && touching(disc(ep, 0), o.shape)) ||
            (o.kind == ItemKind::via && (via_touch_any ? touching(disc(ep, 0), o.shape) : ep == o.shape.core[0])) ||
            (o.kind == ItemKind::track && o.shape.count >= 2 && (o.shape.core[0] == ep || o.shape.core[1] == ep))) {
            deg1 = false;
            return false;
        }
        return true;
    }, net);
    return deg1;
}

bool no_acute_at(const World& world, int net, Point vertex, Point next_pt, std::size_t layer,
                 const Item& ref_item, std::size_t ig1, std::size_t ig2, bool allow_collinear) {
    if (vertex == next_pt) return true;
    const Item probe{ItemKind::track, net, layer, layer, disc(vertex, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
    bool ok = true;
    world.each_meeting(probe, [&](std::size_t oid) -> bool {
        if (oid == ig1 || oid == ig2 || !world.present(oid)) return true;
        const Item& o = world.item(oid);
        if (!is_compat_track(o, net, layer, ref_item)) return true;
        const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
        if (q0 == vertex || q1 == vertex) {
            const Point q_other = q0 == vertex ? q1 : q0;
            if ((!allow_collinear || cross128(vertex, next_pt, q_other) != 0) &&
                dot128(vertex, next_pt, vertex, q_other) > 0) {
                ok = false;
                return false;
            }
        }
        return true;
    }, net);
    return ok;
}

bool exact_seg_exists(const World& world, int net, Point a, Point b, std::size_t layer,
                      const Item& ref_item, std::size_t ig1, std::size_t ig2) {
    const Item probe{ItemKind::track, net, layer, layer, disc(a, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
    bool exists = false;
    world.each_meeting(probe, [&](std::size_t oid) -> bool {
        if (oid == ig1 || oid == ig2) return true;
        const Item& o = world.item(oid);
        if (!is_compat_track(o, net, layer, ref_item, false)) return true;
        const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
        if ((q0 == a && q1 == b) || (q1 == a && q0 == b)) {
            exists = true;
            return false;
        }
        return true;
    }, net);
    return exists;
}

bool strictly_crosses_same_net(const World& world, int net, Point a, Point b, std::size_t layer,
                               const Item& ref_item, std::size_t ig1, std::size_t ig2) {
    const Item probe{ItemKind::track, net, layer, layer, capsule(a, b, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
    bool crosses = false;
    world.each_meeting(probe, [&](std::size_t oid) -> bool {
        if (oid == ig1 || oid == ig2) return true;
        const Item& o = world.item(oid);
        if (!is_compat_track(o, net, layer, ref_item)) return true;
        const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
        if (a == q0 || a == q1 || b == q0 || b == q1) return true;
        if (segments_strictly_cross(a, b, q0, q1)) {
            crosses = true;
            return false;
        }
        return true;
    }, net);
    return crosses;
}

static bool seg_meets_existing_clear(const World& world, int net, Point sa, Point sb, std::size_t layer,
                                     const Item& ref_item, std::size_t ignore_id) {
    const Item seg_probe{ItemKind::track, net, layer, layer, capsule(sa, sb, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
    bool clear = true;
    world.each_meeting(seg_probe, [&](std::size_t oid) -> bool {
        if (oid == ignore_id || !world.present(oid)) return true;
        const Item& o = world.item(oid);
        if (!is_compat_track(o, net, layer, ref_item)) return true;
        const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
        for (const Point q : {q0, q1}) {
            if (q != sa && q != sb && segment_distance(q, sa, sb) == 0.0) {
                if (!no_acute_at(world, net, q, sa, layer, ref_item, ignore_id, invalid_cleanup_id, true) ||
                    !no_acute_at(world, net, q, sb, layer, ref_item, ignore_id, invalid_cleanup_id, true)) {
                    clear = false;
                    return false;
                }
            }
        }
        for (const auto [pt, other] : std::array<std::pair<Point, Point>, 2>{{{sa, sb}, {sb, sa}}}) {
            if (pt != q0 && pt != q1 && segment_distance(pt, q0, q1) == 0.0) {
                if ((cross128(pt, other, q0) != 0 && dot128(pt, other, pt, q0) > 0) ||
                    (cross128(pt, other, q1) != 0 && dot128(pt, other, pt, q1) > 0)) {
                    clear = false;
                    return false;
                }
            }
        }
        if (segments_strictly_cross(sa, sb, q0, q1) && dot128(sa, sb, q0, q1) != 0) {
            clear = false;
            return false;
        }
        return true;
    }, net);
    return clear;
}

bool segs_non_acute_and_clear(const World& world, int net, const std::vector<std::pair<Point, Point>>& segs,
                              std::size_t layer, const Item& ref_item, std::size_t ignore_id, bool check_self_pairs) {
    for (std::size_t si = 0; si < segs.size(); ++si) {
        const auto [sa, sb] = segs[si];
        if (sa == sb) continue;
        if (!no_acute_at(world, net, sa, sb, layer, ref_item, ignore_id, invalid_cleanup_id, true) ||
            !no_acute_at(world, net, sb, sa, layer, ref_item, ignore_id, invalid_cleanup_id, true))
            return false;
        if (!seg_meets_existing_clear(world, net, sa, sb, layer, ref_item, ignore_id)) return false;
        if (!check_self_pairs) continue;
        for (std::size_t sj = si + 1; sj < segs.size(); ++sj) {
            const auto [qa, qb] = segs[sj];
            if ((sa == qa && sb == qb) || (sa == qb && sb == qa)) return false;
            if (sa == qa && cross128(sa, sb, qb) != 0 && dot128(sa, sb, sa, qb) > 0) return false;
            if (sa == qb && cross128(sa, sb, qa) != 0 && dot128(sa, sb, sa, qa) > 0) return false;
            if (sb == qa && cross128(sb, sa, qb) != 0 && dot128(sb, sa, sb, qb) > 0) return false;
            if (sb == qb && cross128(sb, sa, qa) != 0 && dot128(sb, sa, sb, qa) > 0) return false;
        }
    }
    return true;
}

bool has_micro_leg(const std::vector<Point>& pts, double min_len) {
    if (pts.size() <= 2) return false;
    for (std::size_t k = 0; k + 1 < pts.size(); ++k) {
        if (length_of(pts[k], pts[k + 1]) < min_len) return true;
    }
    return false;
}

Point snap_point_to_ends(Point pt, Point q0, Point q1, double tol) {
    const double d0 = length_of(pt, q0), d1 = length_of(pt, q1);
    if (d0 <= tol && d0 <= d1) return q0;
    if (d1 <= tol) return q1;
    return pt;
}

std::vector<std::size_t> incident_tracks_at(const World& world, int net, Point v, std::size_t layer,
                                            const Item& ref_item, std::size_t ignore_id) {
    std::vector<std::size_t> out;
    const Item probe{ItemKind::track, net, layer, layer, disc(v, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
    world.each_meeting(probe, [&](std::size_t oid) {
        if (oid == ignore_id) return;
        const Item& o = world.item(oid);
        if (!is_compat_track(o, net, layer, ref_item, false)) return;
        if (o.shape.core[0] == v || o.shape.core[1] == v) out.push_back(oid);
    }, net);
    if (out.size() > 1) std::sort(out.begin(), out.end());
    return out;
}

std::size_t count_acute_at(const World& world, int net, Point v, std::size_t layer,
                           const Item& ref_item, double min_cos, bool strict_dot) {
    std::vector<Point> dirs;
    const Item probe{ItemKind::track, net, layer, layer, disc(v, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
    world.each_meeting(probe, [&](std::size_t oid) {
        const Item& o = world.item(oid);
        if (!is_compat_track(o, net, layer, ref_item)) return;
        const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
        if (q0 == v) dirs.push_back(q1);
        else if (q1 == v) dirs.push_back(q0);
    }, net);
    std::size_t count = 0;
    for (std::size_t a = 0; a < dirs.size(); ++a) {
        for (std::size_t b = a + 1; b < dirs.size(); ++b) {
            if (strict_dot) {
                if (dot128(v, dirs[a], v, dirs[b]) > 0) ++count;
            } else {
                const double la = length_of(v, dirs[a]), lb = length_of(v, dirs[b]);
                if (la <= 0.0 || lb <= 0.0) continue;
                const double cosine = (static_cast<double>(dirs[a].x - v.x) * static_cast<double>(dirs[b].x - v.x) +
                                       static_cast<double>(dirs[a].y - v.y) * static_cast<double>(dirs[b].y - v.y)) /
                                      (la * lb);
                if (cosine > min_cos) ++count;
            }
        }
    }
    return count;
}

bool commit_track_items(CleanupSession& session, const std::vector<std::size_t>& remove_ids,
                        const std::vector<Item>& pieces, const CommitTrackOpts& opts,
                        std::vector<std::size_t>* out_laid) {
    World& world = session.world;
    const std::size_t mark = world.mark();
    if (opts.replace_self) {
        for (const std::size_t rid : remove_ids) world.remove(rid);
    }
    std::vector<std::size_t> laid;
    bool ok = true;
    std::size_t check_layer = 0;
    for (const Item& piece : pieces) {
        if (piece.shape.count < 2 || piece.shape.core[0] == piece.shape.core[1]) continue;
        check_layer = piece.first;
        Item seg = piece;
        if (opts.clear_non_sense_owner && !seg.sense) seg.owner.clear();
        if (!item_placeable(world, seg)) {
            ok = false;
            break;
        }
        laid.push_back(world.add(seg));
    }
    std::vector<std::size_t> affected = remove_ids;
    affected.insert(affected.end(), laid.begin(), laid.end());
    const bool pour_ok = (!opts.check_pour || world.pour_holds(session.net)) &&
                         (!opts.check_layer_pour || session.pour_ok_for_layer(check_layer));
    if (ok && !laid.empty() && pour_ok &&
        (!opts.check_net_sound || session.audit.net_sound_for(affected))) {
        if (opts.replace_self) {
            bool any_coupled = false;
            for (const std::size_t rid : remove_ids) {
                session.audit.inherit_terms(rid, laid);
                if (opts.inherit_coupled && session.audit.coupled_ids.erase(rid) != 0) any_coupled = true;
                session.replaced[rid] = laid;
                session.mark_dead(rid, opts.track_slot);
            }
            for (const std::size_t nid : laid) {
                if (opts.track_slot) session.owned_slot[nid] = session.audit.owned.size();
                session.audit.owned.push_back(nid);
                if (opts.track_set) session.owned_set.insert(nid);
                if (any_coupled) session.audit.coupled_ids.insert(nid);
            }
        } else {
            for (const std::size_t rid : remove_ids) session.audit.inherit_terms(rid, laid);
            session.record_extra(laid, opts.track_slot, opts.track_set);
        }
        ++session.changes;
        session.state_changed = true;
        if (out_laid) *out_laid = std::move(laid);
        return true;
    }
    world.rollback(mark);
    return false;
}

bool commit_track_segs(CleanupSession& session, std::size_t old_id, const Item& base_item,
                       const std::vector<std::pair<Point, Point>>& segs, Nm rad,
                       const CommitTrackOpts& opts, std::vector<std::size_t>* out_laid) {
    std::vector<Item> pieces;
    pieces.reserve(segs.size());
    for (const auto& [sa, sb] : segs) {
        if (sa == sb) continue;
        pieces.push_back(make_track_seg(base_item, sa, sb, rad));
    }
    if (pieces.empty()) return false;
    return commit_track_items(session, {old_id}, pieces, opts, out_laid);
}

}
