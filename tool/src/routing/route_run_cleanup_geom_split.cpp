#include "route_run_cleanup_internal.hpp"

namespace schgen::route::run_detail {

static bool bridge_already_queued(const std::vector<Item>& bridges, Point a, Point b) {
    for (const Item& br : bridges) {
        const Point b0 = br.shape.core[0], b1 = br.shape.core[1];
        if ((b0 == a && b1 == b) || (b1 == a && b0 == b)) return true;
    }
    return false;
}

static bool queue_split_bridge(const World& world, int net, const Item& host,
                               Point from, Point to, Nm rad, const Item& ref_item,
                               bool closing_butt, std::vector<Item>& bridges) {
    const double split_gap = constants::min_split_gap.value;
    if (from == to || exact_seg_exists(world, net, from, to, host.first, ref_item) ||
        bridge_already_queued(bridges, from, to))
        return true;
    const double dist = length_of(from, to);
    if (!closing_butt && dist < split_gap) return false;
    const auto try_direct = [&]() {
        if (exact_seg_exists(world, net, from, to, host.first, ref_item) ||
            bridge_already_queued(bridges, from, to))
            return true;
        const Item seg = make_track_seg(ref_item, from, to, rad);
        if (item_placeable(world, seg)) {
            bridges.push_back(seg);
            return true;
        }
        return false;
    };
    if (dist <= split_gap && closing_butt && try_direct()) return true;
    for (const std::vector<Point>& pts : octilinear_paths(from, to)) {
        if (pts.size() < 2 || has_micro_leg(pts, split_gap)) continue;
        std::vector<Item> cand;
        bool ok = true;
        for (std::size_t k = 0; k + 1 < pts.size(); ++k) {
            if (pts[k] == pts[k + 1]) continue;
            if (!closing_butt && length_of(pts[k], pts[k + 1]) < split_gap) {
                ok = false;
                break;
            }
            if (exact_seg_exists(world, net, pts[k], pts[k + 1], host.first, ref_item) ||
                bridge_already_queued(bridges, pts[k], pts[k + 1]))
                continue;
            const Item seg = make_track_seg(ref_item, pts[k], pts[k + 1], rad);
            if (!item_placeable(world, seg)) {
                ok = false;
                break;
            }
            cand.push_back(seg);
        }
        if (ok) {
            bridges.insert(bridges.end(), cand.begin(), cand.end());
            return true;
        }
    }
    return dist <= constants::via_direct_snap_limit.value && try_direct();
}

static void collect_neighbor_splits(const World& world, int net, std::size_t id, const Item& host,
                                    const Item& other, std::size_t other_id,
                                    std::vector<std::pair<Point, bool>>& splits,
                                    std::vector<Item>& bridges) {
    const double split_gap = constants::min_split_gap.value;
    const Point q0 = host.shape.core[0], q1 = host.shape.core[1];
    const Point p0 = other.shape.core[0], p1 = other.shape.core[1];
    const Nm bridge_rad = std::min(host.shape.radius, other.shape.radius);
    const bool closing_butt = !centerline_contact(q0, q1, p0, p1);
    for (const Point ep : {p0, p1}) {
        if (ep == q0 || ep == q1) continue;
        const double d = segment_distance(ep, q0, q1);
        if (d <= 1.0) {
            if (cross128(q0, q1, ep) == 0 && dot128(q0, q1, q0, ep) > 0 && dot128(q0, q1, ep, q1) > 0) {
                splits.emplace_back(ep, true);
            } else if (const std::optional<Point> proj = project_strict_inside(q0, q1, ep)) {
                const Point target = snap_point_to_ends(*proj, q0, q1, split_gap);
                if (target != q0 && target != q1 &&
                    length_of(target, q0) >= split_gap && length_of(target, q1) >= split_gap)
                    splits.emplace_back(target, false);
            }
        } else if (d <= static_cast<double>(host.shape.radius + other.shape.radius) &&
                   is_endpoint_deg1_simple(world, net, ep, other_id, host.first, other, true)) {
            if (const std::optional<Point> proj = project_strict_inside(q0, q1, ep)) {
                if (length_of(ep, *proj) <= static_cast<double>(host.shape.radius + other.shape.radius)) {
                    const Point target = snap_point_to_ends(*proj, q0, q1, split_gap);
                    if (queue_split_bridge(world, net, host, ep, target, bridge_rad, host, closing_butt, bridges) &&
                        target != q0 && target != q1)
                        splits.emplace_back(target, false);
                }
            }
        }
    }
    const __int128 rx = static_cast<__int128>(q1.x) - q0.x;
    const __int128 ry = static_cast<__int128>(q1.y) - q0.y;
    const __int128 sx = static_cast<__int128>(p1.x) - p0.x;
    const __int128 sy = static_cast<__int128>(p1.y) - p0.y;
    const __int128 denom = rx * sy - ry * sx;
    if (denom == 0) return;
    const __int128 qpx = static_cast<__int128>(p0.x) - q0.x;
    const __int128 qpy = static_cast<__int128>(p0.y) - q0.y;
    const __int128 num_t = qpx * sy - qpy * sx;
    const __int128 num_u = qpx * ry - qpy * rx;
    const bool t_strict = denom > 0 ? (num_t > 0 && num_t < denom) : (num_t < 0 && num_t > denom);
    const bool u_strict = denom > 0 ? (num_u > 0 && num_u < denom) : (num_u < 0 && num_u > denom);
    if (!t_strict || !u_strict) return;
    const double t = static_cast<double>(num_t) / static_cast<double>(denom);
    const Point cross_pt{q0.x + static_cast<Nm>(std::llround(t * static_cast<double>(q1.x - q0.x))),
                         q0.y + static_cast<Nm>(std::llround(t * static_cast<double>(q1.y - q0.y)))};
    const Point snapped = snap_point_to_ends(cross_pt, q0, q1, split_gap);
    if (snapped == q0 || snapped == q1) return;
    if (cross128(q0, q1, snapped) == 0 && dot128(q0, q1, q0, snapped) > 0 && dot128(q0, q1, snapped, q1) > 0) {
        splits.emplace_back(snapped, false);
    } else if (const std::optional<Point> proj = project_strict_inside(q0, q1, snapped)) {
        const Point target = snap_point_to_ends(*proj, q0, q1, split_gap);
        if (target != q0 && target != q1) splits.emplace_back(target, false);
    }
    (void)id;
}

static std::vector<Point> filter_ordered_splits(Point q0, Point q1, std::vector<std::pair<Point, bool>>& splits) {
    const double split_gap = constants::min_split_gap.value;
    const auto dist2 = [&](Point p) -> __int128 {
        const __int128 dx = static_cast<__int128>(p.x) - q0.x;
        const __int128 dy = static_cast<__int128>(p.y) - q0.y;
        return dx * dx + dy * dy;
    };
    std::sort(splits.begin(), splits.end(), [&](const std::pair<Point, bool>& a, const std::pair<Point, bool>& b) {
        const __int128 da = dist2(a.first), db = dist2(b.first);
        if (da != db) return da < db;
        if (a.second != b.second) return a.second;
        return a.first.x != b.first.x ? a.first.x < b.first.x : a.first.y < b.first.y;
    });
    std::vector<Point> kept_splits;
    std::vector<bool> kept_exact;
    for (const auto& [pt, is_exact] : splits) {
        if (pt == q0 || pt == q1) continue;
        if (length_of(pt, q0) < split_gap || length_of(pt, q1) < split_gap) continue;
        if (!kept_splits.empty() && pt == kept_splits.back()) {
            if (is_exact) kept_exact.back() = true;
            continue;
        }
        if (!kept_splits.empty() && length_of(pt, kept_splits.back()) < split_gap) {
            if (is_exact && !kept_exact.back()) {
                kept_splits.back() = pt;
                kept_exact.back() = true;
            }
            continue;
        }
        kept_splits.push_back(pt);
        kept_exact.push_back(is_exact);
    }
    return kept_splits;
}

static void split_single_host_track(CleanupSession& session, std::size_t id, std::size_t idx, const Item& host) {
    World& world = session.world;
    const Point q0 = host.shape.core[0], q1 = host.shape.core[1];
    std::vector<std::pair<Point, bool>> splits;
    std::vector<Item> bridges;
    for (const std::size_t other_id : world.meeting(host)) {
        if (other_id == id || !world.present(other_id)) continue;
        const Item& other = world.item(other_id);
        if (!is_compat_track(other, session.net, host.first, host)) continue;
        collect_neighbor_splits(world, session.net, id, host, other, other_id, splits, bridges);
    }
    if (splits.empty() && bridges.empty()) return;
    const std::vector<Point> kept_splits = filter_ordered_splits(q0, q1, splits);
    if (kept_splits.empty() && bridges.empty()) return;
    const std::size_t mark = world.mark();
    std::vector<std::size_t> sub_ids, bridge_ids;
    bool ok = true;
    if (!kept_splits.empty()) {
        std::vector<Point> chain{q0};
        chain.insert(chain.end(), kept_splits.begin(), kept_splits.end());
        chain.push_back(q1);
        world.remove(id);
        for (std::size_t k = 0; k + 1 < chain.size(); ++k) {
            if (chain[k] == chain[k + 1]) continue;
            const Item seg = make_track_seg(host, chain[k], chain[k + 1], host.shape.radius);
            if (!item_placeable(world, seg)) {
                ok = false;
                break;
            }
            sub_ids.push_back(world.add(seg));
        }
    }
    for (const Item& br : bridges) {
        if (!ok) break;
        if (!item_placeable(world, br)) {
            ok = false;
            break;
        }
        bridge_ids.push_back(world.add(br));
    }
    if (ok && (!sub_ids.empty() || !bridge_ids.empty())) {
        if (!sub_ids.empty()) {
            session.replaced[id] = sub_ids;
            session.audit.owned[idx] = invalid_cleanup_id;
            for (const std::size_t nid : sub_ids) session.audit.owned.push_back(nid);
        }
        session.record_extra(bridge_ids);
        ++session.changes;
        session.state_changed = true;
        return;
    }
    world.rollback(mark);
}

static void run_split_t_junctions_for_net(CleanupSession& session) {
    const World& world = session.world;
    const std::size_t base_count = session.audit.owned.size();
    for (std::size_t idx = 0; idx < base_count; ++idx) {
        const std::size_t id = session.audit.owned[idx];
        if (id == invalid_cleanup_id || !world.present(id) || session.audit.coupled_ids.count(id) != 0) continue;
        const Item host = world.item(id);
        if (host.kind != ItemKind::track || host.shape.count < 2) continue;
        if (host.shape.core[0] == host.shape.core[1]) continue;
        split_single_host_track(session, id, idx, host);
    }
}

std::size_t split_t_junctions(World& world, std::vector<State>& states,
                              const std::vector<char>* filter, std::vector<char>* changed) {
    return run_cleanup_states(world, states, filter, changed, run_split_t_junctions_for_net);
}

}
