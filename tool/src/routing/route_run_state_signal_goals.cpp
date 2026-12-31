#include "route_run_state_internal.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <unordered_map>
#include <unordered_set>

namespace schgen::route::run_detail {

namespace {

struct ViaInfo {
    std::size_t id = 0;
    std::vector<std::size_t> capable_pieces;
    std::vector<std::size_t> all_pieces;
};

struct NonViaPieces {
    std::vector<std::size_t> ids;
    std::unordered_map<std::size_t, std::size_t> idx;
    std::vector<std::size_t> piece;
};

void solve_subcomponent_amps(const SignalCtx& ctx, const Board& gb, const std::vector<std::size_t>& comp_ids,
                             const std::vector<std::vector<std::size_t>>& touching_tree,
                             const std::vector<BranchNode>& tree_nodes, const std::vector<std::size_t>& comp,
                             std::unordered_map<std::size_t, double>& existing_amps) {
    std::vector<BranchNode> sub_nodes;
    sub_nodes.reserve(comp.size());
    bool has_current = false;
    for (const std::size_t idx : comp) {
        sub_nodes.push_back(tree_nodes[idx]);
        if (tree_nodes[idx].fed > 0.0 || tree_nodes[idx].drawn > 0.0) has_current = true;
    }
    if (!has_current) return;
    std::vector<std::size_t> local_of(comp_ids.size(), comp.size());
    for (std::size_t i = 0; i < comp.size(); ++i) local_of[comp[i]] = i;
    std::vector<std::vector<std::size_t>> sub_touching(comp.size());
    for (std::size_t i = 0; i < comp.size(); ++i) {
        for (const std::size_t nb : touching_tree[comp[i]]) {
            if (local_of[nb] < comp.size()) sub_touching[i].push_back(local_of[nb]);
        }
    }
    std::vector<const Item*> sub_items;
    sub_items.reserve(comp.size());
    for (const std::size_t idx : comp) sub_items.push_back(&ctx.world.item(comp_ids[idx]));
    assign_via_gangs(gb, sub_items, sub_touching, sub_nodes);
    const std::vector<double> amps = branch_amps(sub_nodes, sub_touching, BranchCluster::growing);
    for (std::size_t i = 0; i < comp.size(); ++i) existing_amps[comp_ids[comp[i]]] = amps[i];
}

std::unordered_map<std::size_t, double> compute_existing_branch_amps(
    const SignalCtx& ctx, const std::unordered_set<std::size_t>& tree_set) {
    std::unordered_map<std::size_t, double> existing_amps;
    const Board& gb = ctx.world.board();
    std::vector<std::size_t> comp_ids(tree_set.begin(), tree_set.end());
    std::sort(comp_ids.begin(), comp_ids.end());
    std::unordered_map<std::size_t, std::size_t> comp_slot;
    comp_slot.reserve(comp_ids.size());
    for (std::size_t i = 0; i < comp_ids.size(); ++i) comp_slot.emplace(comp_ids[i], i);
    std::vector<std::vector<std::size_t>> touching_tree(comp_ids.size());
    std::vector<BranchNode> tree_nodes;
    tree_nodes.reserve(comp_ids.size());
    for (std::size_t i = 0; i < comp_ids.size(); ++i) {
        const Item& item = ctx.world.item(comp_ids[i]);
        tree_nodes.push_back(branch_node(gb, item, pads_named(gb, item)));
        ctx.world.each_meeting(item, [&](std::size_t nb) {
            if (nb == comp_ids[i]) return;
            const auto sit = comp_slot.find(nb);
            if (sit != comp_slot.end()) touching_tree[i].push_back(sit->second);
        });
    }
    std::vector<char> seen_comp(comp_ids.size(), 0);
    for (std::size_t seed = 0; seed < comp_ids.size(); ++seed) {
        if (seen_comp[seed]) continue;
        std::vector<std::size_t> comp{seed};
        seen_comp[seed] = 1;
        for (std::size_t head = 0; head < comp.size(); ++head) {
            for (const std::size_t nb : touching_tree[comp[head]]) {
                if (!seen_comp[nb]) {
                    seen_comp[nb] = 1;
                    comp.push_back(nb);
                }
            }
        }
        solve_subcomponent_amps(ctx, gb, comp_ids, touching_tree, tree_nodes, comp, existing_amps);
    }
    return existing_amps;
}

double wire_req_for_item(const SignalCtx& ctx, bool use_existing,
                         const std::unordered_map<std::size_t, double>& existing_amps,
                         double req_amps, std::size_t id) {
    if (!use_existing) return req_amps;
    const auto it = existing_amps.find(id);
    const double cur_a = it != existing_amps.end() ? it->second : 0.0;
    return std::min(ctx.whole, req_amps + cur_a);
}

bool is_capable_nonvia_item(const SignalCtx& ctx, bool use_existing,
                            const std::unordered_map<std::size_t, double>& existing_amps,
                            double req_amps, std::size_t id, const Item& it) {
    if (it.kind == ItemKind::pad) return true;
    if (it.kind == ItemKind::track) {
        return 2 * it.shape.radius >=
               carry_width(ctx.world.board(), it, wire_req_for_item(ctx, use_existing, existing_amps, req_amps, id));
    }
    return false;
}

NonViaPieces build_nonvia_pieces(const SignalCtx& ctx, const std::unordered_set<std::size_t>& tree_set,
                                 bool use_existing, const std::unordered_map<std::size_t, double>& existing_amps,
                                 double req_amps) {
    NonViaPieces nvp;
    for (const std::size_t id : tree_set) {
        const Item& it = ctx.world.item(id);
        if (is_capable_nonvia_item(ctx, use_existing, existing_amps, req_amps, id, it)) {
            nvp.idx[id] = nvp.ids.size();
            nvp.ids.push_back(id);
        }
    }
    nvp.piece.resize(nvp.ids.size());
    std::iota(nvp.piece.begin(), nvp.piece.end(), std::size_t{0});
    const auto find_piece = [&](std::size_t x) {
        while (nvp.piece[x] != x) {
            nvp.piece[x] = nvp.piece[nvp.piece[x]];
            x = nvp.piece[x];
        }
        return x;
    };
    for (std::size_t i = 0; i < nvp.ids.size(); ++i) {
        ctx.world.each_meeting(ctx.world.item(nvp.ids[i]), [&](std::size_t nb) {
            const auto it = nvp.idx.find(nb);
            if (it != nvp.idx.end() && it->second > i) {
                nvp.piece[find_piece(i)] = find_piece(it->second);
            }
        });
    }
    for (std::size_t i = 0; i < nvp.ids.size(); ++i) nvp.piece[i] = find_piece(i);
    return nvp;
}

void admit_capable_via_gangs(const SignalCtx& ctx, const NonViaPieces& nvp,
                             const std::vector<std::size_t>& cand_vias, Nm default_drill,
                             bool use_existing, const std::unordered_map<std::size_t, double>& existing_amps,
                             double req_amps, const std::unordered_set<std::size_t>& seen,
                             const std::function<void(std::size_t)>& admit) {
    std::vector<ViaInfo> infos;
    infos.reserve(cand_vias.size());
    for (const std::size_t vid : cand_vias) {
        ViaInfo info{vid, {}, {}};
        ctx.world.each_meeting(ctx.world.item(vid), [&](std::size_t nb) {
            const auto pit = nvp.idx.find(nb);
            if (pit == nvp.idx.end()) return;
            const std::size_t p = nvp.piece[pit->second];
            info.all_pieces.push_back(p);
            if (seen.count(nb) != 0) info.capable_pieces.push_back(p);
        });
        std::sort(info.all_pieces.begin(), info.all_pieces.end());
        info.all_pieces.erase(std::unique(info.all_pieces.begin(), info.all_pieces.end()), info.all_pieces.end());
        std::sort(info.capable_pieces.begin(), info.capable_pieces.end());
        info.capable_pieces.erase(std::unique(info.capable_pieces.begin(), info.capable_pieces.end()), info.capable_pieces.end());
        infos.push_back(std::move(info));
    }
    std::map<std::pair<std::size_t, std::size_t>, std::vector<std::size_t>> pair_groups;
    std::map<std::size_t, std::vector<std::size_t>> single_groups;
    for (std::size_t idx = 0; idx < infos.size(); ++idx) {
        const ViaInfo& info = infos[idx];
        if (info.capable_pieces.empty()) continue;
        if (info.all_pieces.size() >= 2) {
            for (const std::size_t cp : info.capable_pieces) {
                for (const std::size_t ap : info.all_pieces) {
                    if (ap != cp) pair_groups[{std::min(cp, ap), std::max(cp, ap)}].push_back(idx);
                }
            }
        } else {
            for (const std::size_t cp : info.capable_pieces) single_groups[cp].push_back(idx);
        }
    }
    const auto admit_group = [&](const std::vector<std::size_t>& idxs) {
        if (idxs.empty()) return;
        std::vector<std::size_t> uniq = idxs;
        std::sort(uniq.begin(), uniq.end());
        uniq.erase(std::unique(uniq.begin(), uniq.end()), uniq.end());
        Nm min_drill = std::numeric_limits<Nm>::max();
        double group_req = req_amps;
        for (const std::size_t idx : uniq) {
            const Item& vit = ctx.world.item(infos[idx].id);
            const Nm d = vit.drill > 0 ? vit.drill : default_drill;
            min_drill = std::min(min_drill, d);
            group_req = std::max(group_req, wire_req_for_item(ctx, use_existing, existing_amps, req_amps, infos[idx].id));
        }
        if (uniq.size() >= vias_for(group_req, min_drill)) {
            for (const std::size_t idx : uniq) admit(infos[idx].id);
        }
    };
    for (const auto& [key, idxs] : pair_groups) admit_group(idxs);
    for (const auto& [key, idxs] : single_groups) admit_group(idxs);
}

std::vector<std::size_t> compute_signal_goals(const SignalCtx& ctx, bool pick_needs_feed,
                                              bool pick_needs_draw, double req_amps) {
    std::unordered_set<std::size_t> tree_set;
    tree_set.reserve(ctx.tree.size());
    for (const std::size_t id : ctx.tree) {
        if (!ctx.world.present(id)) continue;
        const Item& it = ctx.world.item(id);
        if (it.net == ctx.job.net && it.kind != ItemKind::keepout && !it.sense) tree_set.insert(id);
    }
    if (tree_set.empty()) return ctx.tree;
    const Board& gb = ctx.world.board();
    const Nm default_drill = gb.rules.vias[gb.rules.classes[ctx.net_entry.net_class].via].drill;
    std::size_t anchor_terms = 0;
    const std::vector<std::size_t> anchors = collect_signal_anchors(ctx, tree_set, pick_needs_feed, pick_needs_draw, &anchor_terms);
    if (anchors.empty()) return ctx.tree;
    const bool use_existing = (pick_needs_feed || pick_needs_draw) && anchor_terms == 1 && req_amps > 0.0;
    const std::unordered_map<std::size_t, double> existing_amps =
        use_existing ? compute_existing_branch_amps(ctx, tree_set) : std::unordered_map<std::size_t, double>{};
    const NonViaPieces nvp = build_nonvia_pieces(ctx, tree_set, use_existing, existing_amps, req_amps);
    std::vector<std::size_t> capable;
    std::vector<std::size_t> queue;
    std::unordered_set<std::size_t> seen;
    const auto admit = [&](std::size_t id) {
        if (seen.insert(id).second) {
            capable.push_back(id);
            queue.push_back(id);
        }
    };
    for (const std::size_t id : anchors) admit(id);
    std::unordered_set<std::size_t> pending_vias;
    while (!queue.empty()) {
        for (std::size_t qhead = 0; qhead < queue.size(); ++qhead) {
            const std::size_t u = queue[qhead];
            ctx.world.each_meeting(ctx.world.item(u), [&](std::size_t v) {
                if (v == u || tree_set.count(v) == 0 || seen.count(v) != 0) return;
                const Item& v_it = ctx.world.item(v);
                if (v_it.kind == ItemKind::via) pending_vias.insert(v);
                else if (is_capable_nonvia_item(ctx, use_existing, existing_amps, req_amps, v, v_it)) admit(v);
            });
        }
        queue.clear();
        if (pending_vias.empty()) break;
        std::vector<std::size_t> cand_vias;
        for (const std::size_t vid : pending_vias) {
            if (seen.count(vid) == 0) cand_vias.push_back(vid);
        }
        pending_vias.clear();
        if (cand_vias.empty()) break;
        admit_capable_via_gangs(ctx, nvp, cand_vias, default_drill, use_existing, existing_amps, req_amps, seen, admit);
    }
    return capable.empty() ? ctx.tree : capable;
}

void bfs_filter_connected_goals(const SignalCtx& ctx, const SignalGoalsCache& cache,
                                std::vector<std::size_t>& goals_now) {
    if (goals_now.empty()) return;
    const std::unordered_set<std::size_t> rem(goals_now.begin(), goals_now.end());
    std::vector<std::size_t> bfs_q = collect_signal_anchors(ctx, rem, cache.pick_needs_feed, cache.pick_needs_draw);
    std::unordered_set<std::size_t> kept(bfs_q.begin(), bfs_q.end());
    for (std::size_t head = 0; head < bfs_q.size(); ++head) {
        const std::size_t cur = bfs_q[head];
        if (!ctx.world.present(cur)) continue;
        ctx.world.each_meeting(ctx.world.item(cur), [&](std::size_t nb) {
            if (nb == cur || rem.count(nb) == 0 || kept.count(nb) != 0) return;
            const Item& nb_it = ctx.world.item(nb);
            if (nb_it.net != ctx.job.net || nb_it.sense) return;
            if (kept.insert(nb).second) bfs_q.push_back(nb);
        });
    }
    if (!kept.empty()) {
        goals_now.erase(std::remove_if(goals_now.begin(), goals_now.end(),
                                       [&](std::size_t id) { return kept.count(id) == 0; }),
                        goals_now.end());
    }
}

bool prune_narrow_old_goals(const SignalCtx& ctx, const SignalGoalsCache& cache, const std::vector<std::size_t>& ends,
                            const Load& load, std::vector<std::size_t>& goals_now, SearchSetup& trying) {
    const std::size_t before_goals = goals_now.size();
    const std::size_t before_shun = trying.shun.size();
    bool erased_non_pad = false;
    const auto erase_goal_item = [&](std::size_t id) {
        if (std::find(ends.begin(), ends.end(), id) != ends.end()) return;
        if (ctx.world.item(id).kind != ItemKind::pad) {
            const std::size_t n_before = goals_now.size();
            goals_now.erase(std::remove(goals_now.begin(), goals_now.end(), id), goals_now.end());
            if (goals_now.size() < n_before) erased_non_pad = true;
        }
    };
    for (const std::size_t id : load.narrow_old_items) erase_goal_item(id);
    for (const std::size_t id : load.touched) erase_goal_item(id);
    if (!erased_non_pad) {
        for (const std::size_t id : load.touched) {
            if (std::find(ends.begin(), ends.end(), id) != ends.end()) continue;
            if (goals_now.size() <= 1) break;
            const Item& ti = ctx.world.item(id);
            if (ti.kind == ItemKind::pad && ctx.root < ctx.job.terminals.size() &&
                std::find(ctx.job.terminals[ctx.root].items.begin(), ctx.job.terminals[ctx.root].items.end(), id) !=
                    ctx.job.terminals[ctx.root].items.end()) {
                continue;
            }
            goals_now.erase(std::remove(goals_now.begin(), goals_now.end(), id), goals_now.end());
        }
    }
    bfs_filter_connected_goals(ctx, cache, goals_now);
    const auto shun_item = [&](std::size_t id) {
        if (std::find(ends.begin(), ends.end(), id) != ends.end()) return;
        const Item& touched_item = ctx.world.item(id);
        if (touched_item.kind == ItemKind::pad) return;
        const bool hugs_goal_pad = std::any_of(goals_now.begin(), goals_now.end(), [&](std::size_t gid) {
            const Item& g = ctx.world.item(gid);
            return g.kind == ItemKind::pad && g.first <= touched_item.last && touched_item.first <= g.last &&
                   touching(g.shape, touched_item.shape);
        });
        if (!hugs_goal_pad) trying.shun.push_back(id);
    };
    for (const std::size_t id : load.narrow_old_items) shun_item(id);
    for (const std::size_t id : load.touched) shun_item(id);
    std::sort(trying.shun.begin(), trying.shun.end());
    trying.shun.erase(std::unique(trying.shun.begin(), trying.shun.end()), trying.shun.end());
    return !goals_now.empty() && (load.narrow_new || goals_now.size() != before_goals || trying.shun.size() != before_shun);
}

}

std::vector<std::size_t> collect_signal_anchors(const SignalCtx& ctx, const std::unordered_set<std::size_t>& pool,
                                                bool pick_needs_feed, bool pick_needs_draw,
                                                std::size_t* term_count) {
    std::vector<std::size_t> anchors;
    if (term_count) *term_count = 0;
    for (std::size_t t = 0; t < ctx.job.terminals.size(); ++t) {
        if (!ctx.connected[t]) continue;
        const bool ok_term = pick_needs_feed ? (ctx.fed_of[t] > 0.0)
                           : pick_needs_draw ? (ctx.drawn_of[t] > 0.0)
                                             : (ctx.carried[t] > 0.0);
        if (!ok_term) continue;
        bool any_present = false;
        for (const std::size_t id : ctx.job.terminals[t].items) {
            if (pool.count(id) != 0) {
                anchors.push_back(id);
                any_present = true;
            }
        }
        if (any_present && term_count) ++(*term_count);
    }
    if (anchors.empty() && ctx.root < ctx.job.terminals.size()) {
        for (const std::size_t id : ctx.job.terminals[ctx.root].items) {
            if (pool.count(id) != 0) anchors.push_back(id);
        }
    }
    return anchors;
}

std::vector<std::size_t> SignalGoalsCache::goals_for(double req_amps) {
    if (req_amps <= 0.0) return ctx.tree;
    const auto cache_key = std::make_tuple(
        ctx.world.state_epoch(), ctx.tree.size(),
        static_cast<std::int64_t>(std::llround(req_amps * constants::amps_cache_scale.value)));
    const auto cache_it = cache.find(cache_key);
    if (cache_it != cache.end()) return cache_it->second;
    return cache.emplace(cache_key, compute_signal_goals(ctx, pick_needs_feed, pick_needs_draw, req_amps)).first->second;
}

bool settle_signal_path(SignalCtx& ctx, SignalGoalsCache& goals_cache, const std::vector<std::size_t>& ends,
                        std::vector<std::size_t>& goals_now, SearchSetup& wanted, SearchResult& result,
                        std::vector<std::size_t>& added, bool& walled, bool& fenced) {
    goals_now = goals_cache.goals_for(wanted.amps);
    SearchSetup trying = wanted;
    const auto seek = [&](SearchSetup s) {
        return seek_signal_path(ctx, std::move(s), ends, goals_now, walled, fenced);
    };
    const bool allow_ov = ctx.setup.allow_overlap && wanted.soft_from != 0;
    const auto no_foreign = [&](const SearchResult& laid) {
        return allow_ov || foreign_nets(ctx.world, ctx.job.net, laid).empty();
    };
    for (std::size_t attempt = 0; attempt < static_cast<std::size_t>(constants::merge_tries.value); ++attempt) {
        Load load;
        if (lay_jointly(ctx.world, trying, seek, result, attempt == 0, added, no_foreign, true, &load, ctx.load_floor,
                        0, allow_ov ? &trying : nullptr)) {
            return true;
        }
        if (load.sound || !result.path || !no_foreign(result)) return false;
        if (load.narrow_new) {
            trying.amps = std::max(trying.amps, load.amps);
            std::vector<std::size_t> capable_goals = goals_cache.goals_for(trying.amps);
            const std::unordered_set<std::size_t> keep(goals_now.begin(), goals_now.end());
            capable_goals.erase(std::remove_if(capable_goals.begin(), capable_goals.end(),
                                               [&](std::size_t id) { return keep.count(id) == 0; }),
                                capable_goals.end());
            if (!capable_goals.empty()) goals_now = std::move(capable_goals);
        }
        if (load.narrow_old && !prune_narrow_old_goals(ctx, goals_cache, ends, load, goals_now, trying)) return false;
        if (!load.narrow_new && !load.narrow_old) return false;
    }
    return false;
}

}
