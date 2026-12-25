#include "route_run_state_internal.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <deque>
#include <limits>
#include <unordered_set>

namespace schgen::route::run_detail {

namespace {

inline constexpr NamedConstant decap_gnd_lean_reach{"decap_gnd_lean_reach", 2000000, "nm", "policy",
    "maximum radius from a decoupling capacitor ground pad to target ground copper during the strict local lean pass before falling back to relaxed board-wide leaning"};
[[maybe_unused]] inline constexpr std::array route_run_plane_lean_local_registry{decap_gnd_lean_reach};

bool is_decap_gnd_terminal(const PlaneCtx& ctx, std::size_t index) {
    if (ctx.board.references.count(ctx.job.net) == 0 || ctx.job.terminals[index].items.empty()) return false;
    const Item& pad = ctx.world.item(ctx.job.terminals[index].items.front());
    if (pad.kind != ItemKind::pad || pad.first != pad.last) return false;
    const std::string ref = part_prefix(pad.owner);
    return ref.size() >= 2 && ref[0] == 'C' && std::isdigit(static_cast<unsigned char>(ref[1])) != 0;
}

struct BridgeTier {
    bool narrow = false;
    bool surface = false;
    Nm min_track = 0;
};

bool cluster_allows_merge(const PlaneCtx& ctx, const PlaneClusterStatus& comp, double my_signed, bool enforce_bulk_vias) {
    if (comp.planted) return true;
    const Nm drill = comp.min_drill > 0 ? comp.min_drill : ctx.board.rules.vias[ctx.entry.via].drill;
    const double merged_carried = std::abs(my_signed + comp.signed_amps);
    const std::size_t need_vias = std::max(merged_carried > 0.0 ? vias_for(merged_carried, drill) : std::size_t{0},
                                           enforce_bulk_vias ? ctx.bulk_min_v : std::size_t{0});
    return need_vias <= comp.plane_vias;
}

bool plane_needs_more_vias(const PlaneCtx& ctx, std::size_t index, double my_amps,
                           bool pour_held_before, bool enforce_bulk_vias) {
    const std::vector<std::size_t> seeds = terminal_with_stubs(ctx.state, index);
    return !plane_cluster_sound(ctx.world, ctx.job.net, seeds, ctx.total_stated) ||
           (my_amps > 0.0 && pour_held_before && !ctx.world.pour_holds(ctx.job.net)) ||
           (enforce_bulk_vias && plane_cluster_vias(ctx, seeds) < ctx.bulk_min_v);
}

std::unordered_set<std::size_t> collect_protected_ids(const PlaneCtx& ctx) {
    std::unordered_set<std::size_t> protected_ids(ctx.job.planted.begin(), ctx.job.planted.end());
    for (const std::vector<std::size_t>& st : ctx.state.stubs) protected_ids.insert(st.begin(), st.end());
    for (const std::vector<std::size_t>& sn : ctx.state.sensed) protected_ids.insert(sn.begin(), sn.end());
    return protected_ids;
}

bool valid_lift_items(const PlaneCtx& ctx, const std::vector<std::size_t>& items,
                      const std::unordered_set<std::size_t>& protected_ids) {
    for (const std::size_t id : items) {
        if (id < ctx.fixed || !ctx.world.present(id) || protected_ids.count(id) != 0) return false;
        const Item& it = ctx.world.item(id);
        if (it.net != ctx.job.net || it.sense) return false;
    }
    return true;
}

bool is_dangling_plane_track(const PlaneCtx& ctx, std::size_t cid) {
    const Item& it = ctx.world.item(cid);
    if (it.kind != ItemKind::track || it.shape.count < 2 || stands_in_own_plane(ctx.board, it)) return false;
    const Shape end0 = disc(it.shape.core[0], it.shape.radius);
    const Shape end1 = disc(it.shape.core[1], it.shape.radius);
    bool hit0 = false;
    bool hit1 = false;
    ctx.world.each_meeting(it, [&](std::size_t oid) {
        if (oid == cid || !ctx.world.present(oid)) return true;
        const Item& other = ctx.world.item(oid);
        if (other.net != ctx.job.net || other.sense || other.first > it.last || it.first > other.last) return true;
        if (!hit0 && touching(end0, other.shape)) hit0 = true;
        if (!hit1 && touching(end1, other.shape)) hit1 = true;
        return !(hit0 && hit1);
    });
    return !hit0 || !hit1;
}

std::size_t via_active_layers(const PlaneCtx& ctx, std::size_t cid) {
    const Item& it = ctx.world.item(cid);
    std::vector<char> hit(ctx.board.rules.layers.size(), 0);
    for (std::size_t layer = it.first; layer <= it.last; ++layer) {
        if (ctx.board.rules.layers[layer].kind == LayerKind::plane &&
            ctx.board.rules.layers[layer].carries(ctx.job.net) &&
            ctx.board.rules.layers[layer].holds(ctx.job.net, it.shape.core[0], it.shape.radius, ctx.world.plane(layer))) {
            hit[layer] = 1;
        }
    }
    ctx.world.each_meeting(it, [&](std::size_t oid) {
        if (oid == cid || !ctx.world.present(oid)) return;
        const Item& other = ctx.world.item(oid);
        if (other.net != ctx.job.net || other.sense) return;
        for (std::size_t layer = std::max(it.first, other.first); layer <= std::min(it.last, other.last); ++layer) {
            hit[layer] = 1;
        }
    });
    std::size_t count = 0;
    for (const char h : hit) count += h ? std::size_t{1} : std::size_t{0};
    return count;
}

void prune_rebridge_dangling(PlaneCtx& ctx, const std::unordered_set<std::size_t>& protected_ids,
                             const std::unordered_set<std::size_t>& orig_cluster_set,
                             const std::unordered_set<std::size_t>& lean_added_set,
                             std::vector<std::size_t>& boundary_candidates,
                             std::unordered_set<std::size_t>& boundary_seen,
                             std::vector<std::size_t>& removed_ids) {
    std::deque<std::size_t> prune_q(boundary_candidates.begin(), boundary_candidates.end());
    std::unordered_set<std::size_t> in_prune_q(boundary_candidates.begin(), boundary_candidates.end());
    while (!prune_q.empty()) {
        const std::size_t cid = prune_q.front();
        prune_q.pop_front();
        in_prune_q.erase(cid);
        if (cid < ctx.fixed || !ctx.world.present(cid) || protected_ids.count(cid) != 0 || lean_added_set.count(cid) != 0) continue;
        const Item it = ctx.world.item(cid);
        if (it.net != ctx.job.net || it.sense) continue;
        bool prune = false;
        if (it.kind == ItemKind::track) prune = is_dangling_plane_track(ctx, cid);
        else if (it.kind == ItemKind::via) prune = via_active_layers(ctx, cid) == 0;
        if (!prune) continue;
        ctx.world.each_meeting(it, [&](std::size_t nb) {
            if (nb == cid || !ctx.world.present(nb) || orig_cluster_set.count(nb) == 0) return;
            if (boundary_seen.insert(nb).second) boundary_candidates.push_back(nb);
            if (in_prune_q.insert(nb).second) prune_q.push_back(nb);
        });
        ctx.world.remove(cid);
        removed_ids.push_back(cid);
    }
}

struct RebridgeCtx {
    PlaneCtx& ctx;
    std::size_t index = 0;
    double my_amps = 0.0;
    bool pour_held_before = true;
    bool enforce_bulk_vias = false;
    const std::unordered_set<std::size_t>& protected_ids;
    std::vector<std::size_t>& lean_added;
    SearchResult& lean_res;
    std::unordered_set<std::size_t> lean_added_set;
    std::vector<std::size_t> orig_done_terms;
    std::vector<std::size_t> boundary_candidates;
    std::vector<std::size_t> removed_ids;

    bool verify(const std::vector<std::size_t>& bridge_added) const {
        if (!load_of(ctx.world, lean_added).sound) return false;
        if (!bridge_added.empty() && !load_of(ctx.world, bridge_added).sound) return false;
        if (plane_needs_more_vias(ctx, index, my_amps, pour_held_before, enforce_bulk_vias)) return false;
        for (const std::size_t t : orig_done_terms) {
            const std::vector<std::size_t> tf = terminal_with_stubs(ctx.state, t);
            if (!reaches_own_plane(ctx.world, ctx.job.net, tf) ||
                !plane_cluster_sound(ctx.world, ctx.job.net, tf, ctx.total_stated)) {
                return false;
            }
        }
        return true;
    }

    bool commit(std::vector<std::size_t>& bridge_added, const SearchResult& bridge_res,
                std::vector<std::size_t>& added, SearchResult& found) {
        for (const std::size_t cid : boundary_candidates) {
            if (cid < ctx.fixed || !ctx.world.present(cid) || protected_ids.count(cid) != 0 || lean_added_set.count(cid) != 0) continue;
            if (ctx.world.item(cid).kind != ItemKind::via || via_active_layers(ctx, cid) > 1) continue;
            const std::size_t via_mark = ctx.world.mark();
            ctx.world.remove(cid);
            if (verify(bridge_added)) removed_ids.push_back(cid);
            else ctx.world.rollback(via_mark);
        }
        const std::unordered_set<std::size_t> removed_set(removed_ids.begin(), removed_ids.end());
        const auto prune_vec = [&](std::vector<std::size_t>& vec) {
            vec.erase(std::remove_if(vec.begin(), vec.end(), [&](std::size_t id) { return removed_set.count(id) != 0; }), vec.end());
        };
        prune_vec(ctx.state.items);
        for (std::vector<std::size_t>& dvec : ctx.state.drops) prune_vec(dvec);
        added = std::move(lean_added);
        added.insert(added.end(), bridge_added.begin(), bridge_added.end());
        found = std::move(lean_res);
        if (bridge_res.path) {
            found.path->length += bridge_res.path->length;
            found.path->vias += bridge_res.path->vias;
        }
        return true;
    }
};

std::vector<BridgeTier> build_rebridge_tiers(const SearchSetup& lean_setup, const Net& net_entry) {
    std::vector<BridgeTier> tiers;
    const auto push_tier = [&](bool narrow, bool surface, Nm min_track) {
        for (const BridgeTier& prev : tiers) {
            if (prev.narrow == narrow && prev.surface == surface && prev.min_track == min_track) return;
        }
        tiers.push_back({narrow, surface, min_track});
    };
    push_tier(lean_setup.narrowest, lean_setup.surface, lean_setup.min_track);
    push_tier(true, lean_setup.surface, lean_setup.min_track);
    push_tier(true, false, lean_setup.min_track);
    if (lean_setup.min_track > net_entry.min_track) {
        push_tier(true, lean_setup.surface, net_entry.min_track);
        push_tier(true, false, net_entry.min_track);
    }
    return tiers;
}

bool try_rebridge_tiers(RebridgeCtx& rctx, const SearchSetup& lean_setup, double bridge_amps,
                        const std::vector<std::size_t>& east_comp, const std::vector<std::size_t>& east_anchors,
                        const std::vector<std::size_t>& west_targets, std::vector<std::size_t>& added,
                        SearchResult& found) {
    PlaneCtx& ctx = rctx.ctx;
    for (const BridgeTier& tier : build_rebridge_tiers(lean_setup, ctx.net_entry)) {
        SearchSetup bs = lean_setup;
        bs.amps = bridge_amps;
        bs.narrowest = tier.narrow;
        bs.surface = tier.surface;
        bs.min_track = tier.min_track;
        bs.shun.clear();
        const std::vector<std::size_t> drop_anchors = !east_anchors.empty() ? east_anchors : terminal_with_stubs(ctx.state, rctx.index);
        for (const std::size_t anchor : drop_anchors) {
            const std::size_t tier_mark = ctx.world.mark();
            std::vector<std::size_t> bridge_added;
            SearchResult bridge_res;
            if (lay_admitted(ctx.world, bs, [&](const SearchSetup& wanted) {
                    SearchResult result = find_plane_drop(ctx.world, wanted, ctx.job.net, {anchor});
                    ctx.opened += result.opened;
                    return result;
                }, bridge_res, bridge_added) && rctx.verify(bridge_added)) {
                return rctx.commit(bridge_added, bridge_res, added, found);
            }
            ctx.world.rollback(tier_mark);
        }
        if (!west_targets.empty()) {
            const std::size_t tier_mark = ctx.world.mark();
            std::vector<std::size_t> bridge_added;
            SearchResult bridge_res;
            if (lay_admitted(ctx.world, bs, [&](const SearchSetup& wanted) {
                    SearchResult result = find_path(ctx.world, wanted, ctx.job.net, east_comp, west_targets);
                    ctx.opened += result.opened;
                    return result;
                }, bridge_res, bridge_added) && rctx.verify(bridge_added)) {
                return rctx.commit(bridge_added, bridge_res, added, found);
            }
            ctx.world.rollback(tier_mark);
        }
    }
    return false;
}

void collect_rebridge_boundary_and_prune(PlaneCtx& ctx, const std::unordered_set<std::size_t>& protected_ids,
                                         const std::unordered_set<std::size_t>& orig_cluster_set,
                                         const std::unordered_set<std::size_t>& lean_added_set,
                                         const std::unordered_set<std::size_t>& lift_set,
                                         std::vector<std::size_t>& boundary_candidates,
                                         std::vector<std::size_t>& removed_ids) {
    std::unordered_set<std::size_t> boundary_seen;
    for (const std::size_t lid : lift_set) {
        ctx.world.each_meeting(ctx.world.item(lid), [&](std::size_t nb) {
            if (lift_set.count(nb) == 0 && orig_cluster_set.count(nb) != 0 && boundary_seen.insert(nb).second) {
                boundary_candidates.push_back(nb);
            }
        });
    }
    removed_ids.assign(lift_set.begin(), lift_set.end());
    for (const std::size_t lid : lift_set) ctx.world.remove(lid);
    prune_rebridge_dangling(ctx, protected_ids, orig_cluster_set, lean_added_set,
                            boundary_candidates, boundary_seen, removed_ids);
}

void build_rebridge_anchors_and_targets(const PlaneCtx& ctx, std::size_t index,
                                        const std::vector<std::size_t>& tree,
                                        const std::vector<std::size_t>& boundary_candidates,
                                        std::vector<std::size_t>& east_comp,
                                        std::vector<std::size_t>& east_anchors,
                                        std::vector<std::size_t>& west_targets) {
    east_comp = copper_from(ctx.world, ctx.job.net, terminal_with_stubs(ctx.state, index));
    const std::unordered_set<std::size_t> east_set(east_comp.begin(), east_comp.end());
    std::unordered_set<std::size_t> west_seen;
    for (const std::size_t tid : tree) {
        if (ctx.world.present(tid) && east_set.count(tid) == 0 && west_seen.insert(tid).second) west_targets.push_back(tid);
    }
    for (const std::size_t cid : boundary_candidates) {
        if (!ctx.world.present(cid)) continue;
        if (east_set.count(cid) != 0) east_anchors.push_back(cid);
        else if (west_seen.insert(cid).second && reaches_own_plane(ctx.world, ctx.job.net, {cid})) west_targets.push_back(cid);
    }
}

bool try_rebridge_narrow_old(PlaneCtx& ctx, std::size_t index, const std::vector<std::size_t>& tree,
                             const SearchSetup& lean_setup, double my_amps, bool pour_held_before,
                             bool enforce_bulk_vias, const Load& failed_load,
                             std::vector<std::size_t>& added, SearchResult& found) {
    if (!failed_load.narrow_old || failed_load.narrow_old_items.empty()) return false;
    const std::unordered_set<std::size_t> protected_ids = collect_protected_ids(ctx);
    if (!valid_lift_items(ctx, failed_load.narrow_old_items, protected_ids)) return false;
    const std::size_t rebridge_mark = ctx.world.mark();
    SearchSetup lean_only = lean_setup;
    lean_only.amps = std::max(lean_only.amps, failed_load.amps);
    std::vector<std::size_t> lean_added;
    SearchResult lean_res;
    if (!lay_admitted(ctx.world, lean_only, [&](const SearchSetup& wanted) {
            SearchResult result = find_path(ctx.world, wanted, ctx.job.net, terminal_with_stubs(ctx.state, index), tree);
            ctx.opened += result.opened;
            return result;
        }, lean_res, lean_added) || lean_added.empty()) {
        ctx.world.rollback(rebridge_mark);
        return false;
    }
    const Load after_lean = load_of(ctx.world, lean_added);
    if (after_lean.sound) {
        added = std::move(lean_added);
        found = std::move(lean_res);
        if (!plane_needs_more_vias(ctx, index, my_amps, pour_held_before, enforce_bulk_vias)) return true;
        ctx.world.rollback(rebridge_mark);
        return false;
    }
    if (after_lean.narrow_new || !after_lean.narrow_old || after_lean.narrow_old_items.empty() ||
        !valid_lift_items(ctx, after_lean.narrow_old_items, protected_ids)) {
        ctx.world.rollback(rebridge_mark);
        return false;
    }
    const std::unordered_set<std::size_t> lift_set(after_lean.narrow_old_items.begin(), after_lean.narrow_old_items.end());
    const std::vector<std::size_t> orig_cluster = copper_from(ctx.world, ctx.job.net, terminal_with_stubs(ctx.state, index));
    const std::unordered_set<std::size_t> orig_cluster_set(orig_cluster.begin(), orig_cluster.end());
    const std::unordered_set<std::size_t> lean_added_set(lean_added.begin(), lean_added.end());
    std::vector<std::size_t> orig_done_terms, boundary_candidates, removed_ids;
    for (std::size_t t = 0; t < ctx.job.terminals.size(); ++t) {
        if (t != index && ctx.state.done[t] && (ctx.state.taps.empty() || ctx.state.taps[t].empty()) &&
            !ctx.job.terminals[t].items.empty() && orig_cluster_set.count(ctx.job.terminals[t].items.front()) != 0) {
            orig_done_terms.push_back(t);
        }
    }
    collect_rebridge_boundary_and_prune(ctx, protected_ids, orig_cluster_set, lean_added_set,
                                        lift_set, boundary_candidates, removed_ids);
    std::vector<std::size_t> east_comp, east_anchors, west_targets;
    build_rebridge_anchors_and_targets(ctx, index, tree, boundary_candidates, east_comp, east_anchors, west_targets);
    RebridgeCtx rctx{ctx, index, my_amps, pour_held_before, enforce_bulk_vias, protected_ids,
                     lean_added, lean_res, lean_added_set, std::move(orig_done_terms),
                     std::move(boundary_candidates), std::move(removed_ids)};
    if (reaches_own_plane(ctx.world, ctx.job.net, terminal_with_stubs(ctx.state, index))) {
        std::vector<std::size_t> no_bridge;
        if (rctx.verify(no_bridge)) return rctx.commit(no_bridge, SearchResult{}, added, found);
    }
    if (try_rebridge_tiers(rctx, lean_setup, std::max(my_amps, after_lean.amps),
                           east_comp, east_anchors, west_targets, added, found)) return true;
    ctx.world.rollback(rebridge_mark);
    return false;
}

void add_extra_lean_vias(PlaneCtx& ctx, std::size_t index, const SearchSetup& lean_setup, double my_amps,
                         bool pour_held_before, bool enforce_bulk_vias, std::vector<std::size_t>& added,
                         SearchResult& found) {
    const PlaneClusterStatus st = plane_cluster_status(ctx.world, ctx.job.net, terminal_with_stubs(ctx.state, index));
    const std::size_t needed = st.needed();
    const std::size_t holes = st.plane_vias;
    const std::size_t tries = std::max({needed > holes ? needed - holes : std::size_t{0},
                                        enforce_bulk_vias ? ctx.bulk_min_v : std::size_t{0},
                                        std::size_t{2}});
    SearchSetup extra_drop = lean_setup;
    extra_drop.amps = std::max(extra_drop.amps, st.carried());
    const std::size_t pad_layer = ctx.world.item(ctx.job.terminals[index].items.front()).first;
    for (std::size_t t = 0; t < tries && plane_needs_more_vias(ctx, index, my_amps, pour_held_before, enforce_bulk_vias); ++t) {
        std::vector<std::size_t> seeds = terminal_with_stubs(ctx.state, index);
        seeds.insert(seeds.end(), added.begin(), added.end());
        const std::vector<std::size_t> from = copper_from(ctx.world, ctx.job.net, seeds);
        double bus_len = 0.0;
        if (try_compact_busbar_around(ctx.world, ctx.job.net, extra_drop, std::max(my_amps, st.carried()),
                                      ctx.job.terminals[index].centre, from, pad_layer, Nm{1}, added, bus_len, extra_drop.spurned)) {
            found.path->length += bus_len;
            ++found.path->vias;
            continue;
        }
        SearchResult extra_found;
        std::vector<std::size_t> extra_added;
        if (!lay_loaded(ctx.world, extra_drop, ctx.job.net, from, {}, true, false, extra_added, extra_found, ctx.opened)) break;
        for (const std::size_t id : extra_added) {
            if (ctx.world.item(id).kind == ItemKind::via) extra_drop.spurned.push_back(ctx.world.item(id).shape.core[0]);
        }
        added.insert(added.end(), extra_added.begin(), extra_added.end());
        found.path->length += extra_found.path->length;
        found.path->vias += extra_found.path->vias;
    }
}

bool try_plane_lean_pass(PlaneCtx& ctx, std::size_t index, const std::vector<std::size_t>& tree,
                         const SearchSetup& base_lean, double nearest_d, double my_amps, bool enforce_bulk_vias,
                         bool relax_bulk_vias, bool use_narrowest, bool relax_min_track,
                         std::vector<std::size_t>& added, SearchResult& found) {
    SearchSetup lean_setup = base_lean;
    if (use_narrowest) lean_setup.narrowest = true;
    if (relax_bulk_vias) lean_setup.allow_single_bulk_via = true;
    if (relax_min_track) lean_setup.min_track = std::min(lean_setup.min_track, ctx.net_entry.min_track);
    if (nearest_d < std::numeric_limits<double>::max()) {
        const std::size_t scaled = std::max(static_cast<std::size_t>(constants::budget_floor.value),
                                            static_cast<std::size_t>(static_cast<double>(lean_setup.budget) * nearest_d / constants::budget_span.value));
        lean_setup.budget = std::max(lean_setup.budget, scaled);
    }
    const bool pour_held_before = my_amps > 0.0 ? ctx.world.pour_holds(ctx.job.net) : true;
    const std::size_t lean_mark = ctx.world.mark();
    added.clear();
    Load lean_load;
    if (!lay_loaded(ctx.world, lean_setup, ctx.job.net, terminal_with_stubs(ctx.state, index), tree,
                    false, true, added, found, ctx.opened, &lean_load)) {
        return try_rebridge_narrow_old(ctx, index, tree, lean_setup, my_amps, pour_held_before,
                                       enforce_bulk_vias, lean_load, added, found);
    }
    if (plane_needs_more_vias(ctx, index, my_amps, pour_held_before, enforce_bulk_vias)) {
        add_extra_lean_vias(ctx, index, lean_setup, my_amps, pour_held_before, enforce_bulk_vias, added, found);
    }
    if (plane_needs_more_vias(ctx, index, my_amps, pour_held_before, enforce_bulk_vias)) {
        ctx.world.rollback(lean_mark);
        added.clear();
        return try_rebridge_narrow_old(ctx, index, tree, lean_setup, my_amps, pour_held_before,
                                       enforce_bulk_vias, lean_load, added, found);
    }
    return true;
}

}

std::vector<std::size_t> build_plane_lean_tree(const PlaneCtx& ctx, std::size_t index, bool* has_spare_cluster,
                                               bool relax_bulk_vias, bool allow_under_via) {
    const double my_signed = plane_terminal_signed_amps(ctx, index);
    const bool enforce_bulk_vias = plane_bulk_needs_heavy(ctx, index) && !relax_bulk_vias;
    std::vector<std::size_t> tree = ctx.job.planted;
    bool spare = !ctx.job.planted.empty();
    std::map<std::size_t, PlaneClusterStatus> comp_cache;
    for (std::size_t other = 0; other < ctx.job.terminals.size(); ++other) {
        if (other == index || !ctx.state.done[other] || (!ctx.state.taps.empty() && !ctx.state.taps[other].empty())) continue;
        const std::vector<std::size_t> reached = terminal_with_stubs(ctx.state, other);
        if (!allow_under_via && (my_signed != 0.0 || enforce_bulk_vias)) {
            const std::vector<std::size_t> comp_ids = copper_from(ctx.world, ctx.job.net, reached);
            const std::size_t comp_key = comp_ids.empty() ? std::numeric_limits<std::size_t>::max() : comp_ids.front();
            auto cit = comp_cache.find(comp_key);
            if (cit == comp_cache.end()) cit = comp_cache.emplace(comp_key, plane_cluster_status(ctx.world, ctx.job.net, reached)).first;
            if (!cluster_allows_merge(ctx, cit->second, my_signed, enforce_bulk_vias)) continue;
        }
        spare = true;
        tree.insert(tree.end(), reached.begin(), reached.end());
        tree.insert(tree.end(), ctx.state.drops[other].begin(), ctx.state.drops[other].end());
    }
    std::unordered_set<std::size_t> skip(tree.begin(), tree.end());
    if (!tree.empty()) {
        for (const std::size_t cid : copper_from(ctx.world, ctx.job.net, tree)) skip.insert(cid);
    }
    for (const std::size_t vid : standalone_plane_vias(ctx.world, ctx.job.net, skip)) {
        if (!allow_under_via && (my_signed != 0.0 || enforce_bulk_vias)) {
            if (!cluster_allows_merge(ctx, plane_cluster_status(ctx.world, ctx.job.net, {vid}), my_signed, enforce_bulk_vias)) continue;
        }
        spare = true;
        tree.push_back(vid);
        skip.insert(vid);
    }
    if (!relax_bulk_vias && is_decap_gnd_terminal(ctx, index)) {
        const Point c = ctx.job.terminals[index].centre;
        const double cap_reach = decap_gnd_lean_reach.value;
        tree.erase(std::remove_if(tree.begin(), tree.end(), [&](std::size_t id) {
            return !ctx.world.present(id) || length_of(c, centre_of(ctx.world.item(id))) > cap_reach;
        }), tree.end());
    }
    trim_local_lean_tree(ctx.world, ctx.job.terminals[index].centre, tree);
    if (has_spare_cluster) *has_spare_cluster = spare;
    return tree;
}

bool run_plane_lean(PlaneCtx& ctx, std::size_t index, const std::vector<std::size_t>& tree,
                    const SearchSetup& base_lean, std::vector<std::size_t>& added,
                    SearchResult& found, bool relax_bulk_vias) {
    const double my_amps = ctx.state.amps.empty() ? 0.0 : ctx.state.amps[index];
    const bool enforce_bulk_vias = plane_bulk_needs_heavy(ctx, index) && !relax_bulk_vias;
    double nearest_d = std::numeric_limits<double>::max();
    for (const std::size_t tid : tree) {
        if (ctx.world.present(tid)) {
            nearest_d = std::min(nearest_d, length_of(ctx.job.terminals[index].centre, centre_of(ctx.world.item(tid))));
        }
    }
    bool leaned = try_plane_lean_pass(ctx, index, tree, base_lean, nearest_d, my_amps, enforce_bulk_vias,
                                      relax_bulk_vias, false, false, added, found);
    if (!leaned && !base_lean.narrowest) {
        leaned = try_plane_lean_pass(ctx, index, tree, base_lean, nearest_d, my_amps, enforce_bulk_vias,
                                     relax_bulk_vias, true, false, added, found);
    }
    if (!leaned && base_lean.min_track > ctx.net_entry.min_track) {
        leaned = try_plane_lean_pass(ctx, index, tree, base_lean, nearest_d, my_amps, enforce_bulk_vias,
                                     relax_bulk_vias, true, true, added, found);
    }
    return leaned;
}

}
