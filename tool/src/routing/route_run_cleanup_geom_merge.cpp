#include "route_run_cleanup_internal.hpp"

namespace schgen::route::run_detail {

using SegKey = std::tuple<std::size_t, Nm, Nm, Nm, Nm, bool, std::string>;

static bool has_immutable_inc(const CleanupSession& session, const std::vector<std::size_t>& inc, bool skip_coupled) {
    return std::any_of(inc.begin(), inc.end(), [&](std::size_t oid) {
        return oid < session.audit.fixed_count || session.owned_set.count(oid) == 0 ||
               (skip_coupled && session.audit.coupled_ids.count(oid) != 0);
    });
}

static std::vector<std::pair<Point, Point>> build_collapse_orderings(
    const CleanupSession& session, const Item& item, Point p0, Point p1,
    const std::vector<std::size_t>& inc0, const std::vector<std::size_t>& inc1,
    const CollapseOpts& opts) {
    const World& world = session.world;
    const std::size_t layer = item.first;
    std::vector<std::pair<Point, Point>> orderings;
    if (opts.anchor_pads_and_vias) {
        const bool imm0 = has_immutable_inc(session, inc0, opts.skip_coupled);
        const bool imm1 = has_immutable_inc(session, inc1, opts.skip_coupled);
        if (imm0 && imm1) return orderings;
        const bool anch0 = is_anchored_vertex_at(world, session.net, p0, layer, item);
        const bool anch1 = is_anchored_vertex_at(world, session.net, p1, layer, item);
        if (imm0) orderings.emplace_back(p0, p1);
        else if (imm1) orderings.emplace_back(p1, p0);
        else if (anch0 && !anch1) orderings.emplace_back(p0, p1);
        else if (anch1 && !anch0) orderings.emplace_back(p1, p0);
        else if (inc0.size() >= inc1.size()) {
            orderings.emplace_back(p0, p1);
            orderings.emplace_back(p1, p0);
        } else {
            orderings.emplace_back(p1, p0);
            orderings.emplace_back(p0, p1);
        }
        return orderings;
    }
    const bool fix0 = has_immutable_inc(session, inc0, false) || is_via_center_at(world, session.net, p0, layer, item);
    const bool fix1 = has_immutable_inc(session, inc1, false) || is_via_center_at(world, session.net, p1, layer, item);
    if (!fix1) orderings.emplace_back(p0, p1);
    if (!fix0) orderings.emplace_back(p1, p0);
    if (!fix0 && !fix1 && inc1.size() > inc0.size()) std::swap(orderings.front(), orderings.back());
    return orderings;
}

static bool rewire_collapse_neighbors(CleanupSession& session, std::size_t id, std::size_t layer,
                                      Point keep, Point drop, const std::vector<std::size_t>& drop_inc,
                                      bool is_sub_micro, const CollapseOpts& opts,
                                      std::vector<std::pair<std::size_t, std::optional<std::size_t>>>& rewired,
                                      bool& breaks_long_oct) {
    World& world = session.world;
    for (const std::size_t oid : drop_inc) {
        if (!world.present(oid)) continue;
        const Item inc = world.item(oid);
        const Point far = inc.shape.core[0] == drop ? inc.shape.core[1] : inc.shape.core[0];
        world.remove(oid);
        if (far == keep || exact_seg_exists(world, session.net, far, keep, layer, inc, id, oid)) {
            rewired.emplace_back(oid, std::nullopt);
            continue;
        }
        if (opts.check_long_oct_break && !is_sub_micro && is_octilinear(far, drop) &&
            !is_octilinear(far, keep) && length_of(far, keep) > constants::direct_snap_limit.value) {
            breaks_long_oct = true;
        }
        const Item moved = make_track_seg(inc, far, keep, inc.shape.radius);
        if (!item_placeable(world, moved)) return false;
        rewired.emplace_back(oid, world.add(moved));
    }
    return true;
}

static bool try_collapse_ordering(CleanupSession& session, std::size_t id, const Item& item,
                                  Point keep, Point drop, const std::vector<std::size_t>& drop_inc,
                                  bool is_sub_micro, const CollapseOpts& opts) {
    World& world = session.world;
    const std::size_t layer = item.first;
    if (opts.anchor_pads_and_vias) {
        if (is_via_center_at(world, session.net, drop, layer, item)) return false;
        if (has_immutable_inc(session, drop_inc, opts.skip_coupled)) return false;
    }
    std::set<std::pair<Nm, Nm>> local_verts{{keep.x, keep.y}, {drop.x, drop.y}};
    for (const std::size_t oid : drop_inc) {
        const Item& o = world.item(oid);
        local_verts.insert({(o.shape.core[0] == drop ? o.shape.core[1] : o.shape.core[0]).x,
                            (o.shape.core[0] == drop ? o.shape.core[1] : o.shape.core[0]).y});
    }
    if (opts.include_keep_neighbors) {
        for (const std::size_t oid : incident_tracks_at(world, session.net, keep, layer, item, id)) {
            const Item& o = world.item(oid);
            const Point far = o.shape.core[0] == keep ? o.shape.core[1] : o.shape.core[0];
            local_verts.insert({far.x, far.y});
        }
    }
    std::size_t acute_before = 0;
    for (const auto& [vx, vy] : local_verts)
        acute_before += count_acute_at(world, session.net, {vx, vy}, layer, item, opts.acute_cos, opts.strict_dot_acute);
    const std::size_t mark = world.mark();
    world.remove(id);
    std::vector<std::pair<std::size_t, std::optional<std::size_t>>> rewired;
    bool breaks_long_oct = false;
    const bool ok = rewire_collapse_neighbors(session, id, layer, keep, drop, drop_inc, is_sub_micro,
                                              opts, rewired, breaks_long_oct);
    std::vector<std::size_t> affected{id};
    for (const auto& [oid, maybe_new] : rewired) {
        affected.push_back(oid);
        if (maybe_new) affected.push_back(*maybe_new);
    }
    if (ok && session.audit.net_sound_for(affected)) {
        std::size_t acute_after = 0;
        for (const auto& [vx, vy] : local_verts)
            acute_after += count_acute_at(world, session.net, {vx, vy}, layer, item, opts.acute_cos, opts.strict_dot_acute);
        const bool acute_ok = acute_after <= acute_before &&
                              (!opts.check_long_oct_break || is_sub_micro || !breaks_long_oct || acute_after < acute_before);
        if (acute_ok) {
            session.record_gone(id, invalid_cleanup_id, !opts.skip_coupled);
            for (const auto& [oid, maybe_new] : rewired) {
                if (maybe_new) session.record_replaced(oid, {*maybe_new}, !opts.skip_coupled, false, true);
                else session.record_gone(oid, invalid_cleanup_id, !opts.skip_coupled);
            }
            session.state_changed = true;
            ++session.changes;
            return true;
        }
    }
    world.rollback(mark);
    return false;
}

std::size_t run_short_seg_collapse(CleanupSession& session, const CollapseOpts& opts) {
    World& world = session.world;
    if (session.owned_set.empty()) session.init_owned_set();
    std::size_t total_collapsed = 0;
    for (bool again = true; again;) {
        again = false;
        const std::size_t snap_count = session.audit.owned.size();
        for (std::size_t idx = 0; idx < snap_count; ++idx) {
            const std::size_t id = session.audit.owned[idx];
            if (id == invalid_cleanup_id || !world.present(id)) continue;
            if (opts.skip_coupled && session.audit.coupled_ids.count(id) != 0) continue;
            const Item item = world.item(id);
            if (item.kind != ItemKind::track || item.net != session.net || item.shape.count < 2) continue;
            const Point p0 = item.shape.core[0], p1 = item.shape.core[1];
            if (p0 == p1) continue;
            const double seg_len = length_of(p0, p1);
            if (opts.inclusive_len ? (seg_len > opts.max_len) : (seg_len >= opts.max_len)) continue;
            const bool is_sub_micro = seg_len < opts.max_len;
            const std::vector<std::size_t> inc0 = incident_tracks_at(world, session.net, p0, item.first, item, id);
            const std::vector<std::size_t> inc1 = incident_tracks_at(world, session.net, p1, item.first, item, id);
            for (const auto& [keep, drop] : build_collapse_orderings(session, item, p0, p1, inc0, inc1, opts)) {
                const std::vector<std::size_t>& drop_inc =
                    opts.anchor_pads_and_vias ? incident_tracks_at(world, session.net, drop, item.first, item, id)
                                              : (drop == p1 ? inc1 : inc0);
                if (try_collapse_ordering(session, id, item, keep, drop, drop_inc, is_sub_micro, opts)) {
                    ++total_collapsed;
                    if (opts.repeat_until_fixed) again = true;
                    break;
                }
            }
        }
        if (!opts.repeat_until_fixed) break;
    }
    return total_collapsed;
}

static bool merge_collinear_vertex(CleanupSession& session, std::size_t layer, Point v,
                                   const std::vector<std::size_t>& inc,
                                   const std::set<std::size_t>& mutable_ids,
                                   bool check_net_sound) {
    World& world = session.world;
    if (inc.size() != 2) return false;
    const std::size_t e1 = inc[0], e2 = inc[1];
    if (e1 == e2 || !world.present(e1) || !world.present(e2)) return false;
    if (mutable_ids.count(e1) == 0 || mutable_ids.count(e2) == 0) return false;
    const Item it1 = world.item(e1), it2 = world.item(e2);
    if (it1.net != it2.net || it1.first != it2.first || it1.shape.radius != it2.shape.radius ||
        it1.sense != it2.sense || it1.owner != it2.owner)
        return false;
    if (is_via_center_at(world, session.net, v, layer, it1)) return false;
    const Point a = it1.shape.core[0] == v ? it1.shape.core[1] : it1.shape.core[0];
    const Point b = it2.shape.core[0] == v ? it2.shape.core[1] : it2.shape.core[0];
    if (a == b || cross128(a, v, b) != 0 || dot128(a, v, v, b) <= 0) return false;
    const Item merged = make_track_seg(it1, a, b, it1.shape.radius);
    if (check_net_sound) {
        CommitTrackOpts opts;
        opts.check_layer_pour = true;
        opts.track_set = true;
        return commit_track_items(session, {e1, e2}, {merged}, opts);
    }
    if (!within(merged.shape, session.board.outline, session.board.rules.edge_clearance) ||
        track_crosses_split(session.board, merged))
        return false;
    const std::size_t step_mark = world.mark();
    world.remove(e1);
    world.remove(e2);
    if (world.conflict(merged)) {
        world.rollback(step_mark);
        return false;
    }
    const std::size_t nid = world.add(merged);
    session.audit.inherit_terms(e1, {nid});
    session.audit.inherit_terms(e2, {nid});
    session.replaced[e1] = {nid};
    session.replaced[e2] = {nid};
    session.mark_dead(e1);
    session.mark_dead(e2);
    session.audit.owned.push_back(nid);
    if (!session.owned_set.empty()) session.owned_set.insert(nid);
    session.state_changed = true;
    ++session.changes;
    return true;
}

bool run_collinear_merge_pass(CleanupSession& session, bool include_fixed_adj, bool repeat, bool check_net_sound) {
    World& world = session.world;
    bool any_total = false;
    for (bool merged_any = true; merged_any;) {
        merged_any = false;
        std::map<std::tuple<std::size_t, Nm, Nm>, std::vector<std::size_t>> adj;
        std::set<std::size_t> mutable_ids;
        const auto add_to_adj = [&](std::size_t id, bool check_mut) {
            if (id == invalid_cleanup_id || !world.present(id)) return;
            const Item& item = world.item(id);
            if (item.kind != ItemKind::track || item.net != session.net ||
                item.shape.count < 2 || item.shape.core[0] == item.shape.core[1])
                return;
            if (!include_fixed_adj && session.audit.coupled_ids.count(id) != 0) return;
            adj[{item.first, item.shape.core[0].x, item.shape.core[0].y}].push_back(id);
            adj[{item.first, item.shape.core[1].x, item.shape.core[1].y}].push_back(id);
            if (check_mut && session.audit.coupled_ids.count(id) == 0) mutable_ids.insert(id);
        };
        for (const std::size_t id : session.audit.owned) add_to_adj(id, true);
        if (include_fixed_adj) {
            for (std::size_t id = 0; id < session.audit.fixed_count; ++id) add_to_adj(id, false);
        }
        for (const auto& [key, inc] : adj) {
            const Point v{std::get<1>(key), std::get<2>(key)};
            if (merge_collinear_vertex(session, std::get<0>(key), v, inc, mutable_ids, check_net_sound)) {
                merged_any = true;
                any_total = true;
            }
        }
        if (!repeat) break;
    }
    return any_total;
}

static SegKey make_seg_key(const Item& item) {
    const Point p0 = item.shape.core[0], p1 = item.shape.core[1];
    const bool swap = p1.x < p0.x || (p1.x == p0.x && p1.y < p0.y);
    const Point lo = swap ? p1 : p0, hi = swap ? p0 : p1;
    return {item.first, lo.x, lo.y, hi.x, hi.y, item.sense, item.sense ? item.owner : std::string{}};
}

static std::map<SegKey, Nm> collect_fixed_seg_radii(const World& world, const NetAudit& audit) {
    std::map<SegKey, Nm> fixed_segs;
    for (std::size_t id = 0; id < audit.fixed_count; ++id) {
        if (!world.present(id)) continue;
        const Item& item = world.item(id);
        if (item.kind != ItemKind::track || item.net != audit.net ||
            item.shape.count < 2 || item.shape.core[0] == item.shape.core[1])
            continue;
        const SegKey key = make_seg_key(item);
        const auto found = fixed_segs.find(key);
        if (found == fixed_segs.end() || item.shape.radius > found->second) fixed_segs[key] = item.shape.radius;
    }
    return fixed_segs;
}

static std::size_t select_kept_duplicate(const World& world, const NetAudit& audit,
                                         const std::vector<std::size_t>& group, Nm fixed_r) {
    std::size_t keep = invalid_cleanup_id;
    if (fixed_r >= 0) {
        for (const std::size_t id : group) {
            if (audit.coupled_ids.count(id) != 0 || world.item(id).shape.radius > fixed_r) {
                if (keep == invalid_cleanup_id || world.item(id).shape.radius > world.item(keep).shape.radius)
                    keep = id;
            }
        }
        return keep;
    }
    if (group.size() <= 1) return keep;
    keep = group.front();
    for (std::size_t k = 1; k < group.size(); ++k) {
        const std::size_t cand = group[k];
        const bool keep_c = audit.coupled_ids.count(keep) != 0;
        const bool cand_c = audit.coupled_ids.count(cand) != 0;
        if ((cand_c && !keep_c) ||
            (cand_c == keep_c && world.item(cand).shape.radius > world.item(keep).shape.radius))
            keep = cand;
    }
    return keep;
}

static void dedup_owned_segments(CleanupSession& session) {
    World& world = session.world;
    const std::map<SegKey, Nm> fixed_segs = collect_fixed_seg_radii(world, session.audit);
    std::map<SegKey, std::vector<std::size_t>> owned_groups;
    std::map<std::size_t, std::size_t> owned_slot;
    const std::size_t owned_limit = session.audit.owned.size();
    for (std::size_t idx = 0; idx < owned_limit; ++idx) {
        const std::size_t id = session.audit.owned[idx];
        if (id == invalid_cleanup_id || !world.present(id)) continue;
        owned_slot[id] = idx;
        const Item& item = world.item(id);
        if (item.kind != ItemKind::track || item.net != session.net) continue;
        if (item.shape.count < 2 || item.shape.core[0] == item.shape.core[1]) {
            if (session.audit.coupled_ids.count(id) == 0) {
                const std::size_t z_mark = world.mark();
                world.remove(id);
                if (session.audit.net_sound_for({id})) {
                    session.record_gone(id, idx);
                    session.state_changed = true;
                    ++session.changes;
                } else {
                    world.rollback(z_mark);
                }
            }
            continue;
        }
        owned_groups[make_seg_key(item)].push_back(id);
    }
    for (const auto& [key, group] : owned_groups) {
        const auto fixed_it = fixed_segs.find(key);
        const Nm fixed_r = fixed_it != fixed_segs.end() ? fixed_it->second : Nm{-1};
        if (fixed_r < 0 && group.size() <= 1) continue;
        const std::size_t keep = select_kept_duplicate(world, session.audit, group, fixed_r);
        for (const std::size_t id : group) {
            if (id == keep || session.audit.coupled_ids.count(id) != 0 || !world.present(id)) continue;
            world.remove(id);
            const auto sit = owned_slot.find(id);
            session.record_gone(id, sit != owned_slot.end() ? sit->second : invalid_cleanup_id);
            session.state_changed = true;
            ++session.changes;
        }
    }
}

static bool has_short_owned_track(const World& world, const NetAudit& audit, double max_len, bool skip_coupled) {
    for (const std::size_t id : audit.owned) {
        if (id == invalid_cleanup_id || !world.present(id)) continue;
        if (skip_coupled && audit.coupled_ids.count(id) != 0) continue;
        const Item& item = world.item(id);
        if (item.kind == ItemKind::track && item.net == audit.net && item.shape.count >= 2 &&
            item.shape.core[0] != item.shape.core[1] &&
            length_of(item.shape.core[0], item.shape.core[1]) < max_len)
            return true;
    }
    return false;
}

static void run_final_dedup_and_merge_for_net(CleanupSession& session) {
    dedup_owned_segments(session);
    run_collinear_merge_pass(session, true, true, false);
    const double micro_lim = constants::micro_seg_collapse.value;
    if (!has_short_owned_track(session.world, session.audit, micro_lim, true)) return;
    CollapseOpts opts;
    opts.max_len = micro_lim;
    opts.inclusive_len = false;
    opts.skip_coupled = true;
    opts.anchor_pads_and_vias = true;
    opts.include_keep_neighbors = true;
    opts.check_long_oct_break = false;
    opts.strict_dot_acute = true;
    opts.repeat_until_fixed = false;
    if (run_short_seg_collapse(session, opts) > 0) {
        run_collinear_merge_pass(session, true, true, false);
    }
}

static void run_contract_sub_micron_for_net(CleanupSession& session) {
    const double seg_lim = constants::sub_micron_seg_limit.value;
    if (!has_short_owned_track(session.world, session.audit, seg_lim, false)) return;
    CollapseOpts opts;
    opts.max_len = seg_lim;
    opts.inclusive_len = false;
    opts.skip_coupled = false;
    opts.anchor_pads_and_vias = false;
    opts.include_keep_neighbors = false;
    opts.check_long_oct_break = false;
    opts.acute_cos = constants::sub_micron_acute_cos.value;
    opts.strict_dot_acute = false;
    opts.repeat_until_fixed = true;
    run_short_seg_collapse(session, opts);
}

std::size_t final_dedup_and_merge(World& world, std::vector<State>& states,
                                  const std::vector<char>* filter, std::vector<char>* changed) {
    return run_cleanup_states(world, states, filter, changed, run_final_dedup_and_merge_for_net);
}

std::size_t contract_sub_micron(World& world, std::vector<State>& states,
                                const std::vector<char>* filter, std::vector<char>* changed) {
    return run_cleanup_states(world, states, filter, changed, run_contract_sub_micron_for_net);
}

}
