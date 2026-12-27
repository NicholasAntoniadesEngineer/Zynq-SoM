#include "route_run_driver_internal.hpp"

#include <algorithm>
#include <array>
#include <deque>
#include <limits>
#include <map>
#include <set>
#include <tuple>
#include <vector>

namespace schgen::route::run_detail {

constexpr NamedConstant local_nbhd_max_opens{"local_nbhd_max_opens", 8, "links", "policy",
    "maximum remaining open connections eligible for late-round local multi-net neighborhood rip-and-reroute"};
constexpr NamedConstant local_nbhd_rounds{"local_nbhd_rounds", 2, "rounds", "policy",
    "maximum passes of local multi-net neighborhood recovery while remaining open connections strictly decrease"};
constexpr NamedConstant local_nbhd_reach{"local_nbhd_reach", 4000000, "nm", "policy",
    "spatial search radius around unjoined terminals of a stuck open net when gathering local movable blocker nets"};
constexpr NamedConstant local_nbhd_pool_cap{"local_nbhd_pool_cap", 5, "nets", "policy",
    "maximum ranked local movable blocker nets retained per stuck open net for multi-net subset enumeration"};
constexpr NamedConstant local_nbhd_min_k{"local_nbhd_min_k", 2, "nets", "policy",
    "minimum simultaneous local blocker nets lifted together during neighborhood recovery"};
constexpr NamedConstant local_nbhd_max_k{"local_nbhd_max_k", 4, "nets", "policy",
    "maximum simultaneous local blocker nets lifted together during neighborhood recovery"};
constexpr NamedConstant local_nbhd_subset_cap{"local_nbhd_subset_cap", 12, "attempts", "policy",
    "maximum multi-net blocker subsets attempted per stuck open net per neighborhood recovery round"};
[[maybe_unused]] constexpr std::array route_run_driver_neighborhood_local_registry{
    local_nbhd_max_opens, local_nbhd_rounds, local_nbhd_reach, local_nbhd_pool_cap,
    local_nbhd_min_k, local_nbhd_max_k, local_nbhd_subset_cap};

struct NeighborhoodCandidate {
    bool wall_hit = false;
    double min_dist = std::numeric_limits<double>::max();
    std::size_t hit_count = 0;
    std::size_t item_count = 0;
    std::size_t b_idx = 0;
};

static std::vector<std::size_t> build_hard_firm_for_neighborhood(const DriverContext& ctx, std::size_t failed) {
    std::vector<std::size_t> hard_firm;
    for (std::size_t s_i = 0; s_i < ctx.states.size(); ++s_i) {
        if (s_i == failed) continue;
        const State& oth = ctx.states[s_i];
        const bool big_rail = oth.planned_rail && oth.job.terminals.size() > static_cast<std::size_t>(planned_rail_nudge_max_pins.value);
        if (oth.coupled || big_rail) {
            hard_firm.insert(hard_firm.end(), oth.items.begin(), oth.items.end());
            for (const std::vector<std::size_t>& st_ids : oth.stubs) hard_firm.insert(hard_firm.end(), st_ids.begin(), st_ids.end());
            continue;
        }
        const NetClass& onc = ctx.board.rules.classes[ctx.board.nets[static_cast<std::size_t>(oth.job.net)].net_class];
        const Nm o_drill = ctx.board.rules.vias[onc.via].drill;
        if (oth.job.plane) {
            for (std::size_t t_i = 0; t_i < oth.drops.size(); ++t_i) {
                const bool held_t = !oth.held.empty() && oth.held[t_i];
                const bool tapped_t = t_i < oth.taps.size() && !oth.taps[t_i].empty();
                const bool multi_t = t_i < oth.amps.size() && vias_for(oth.amps[t_i], o_drill) > 1;
                if (held_t || tapped_t || multi_t) {
                    hard_firm.insert(hard_firm.end(), oth.drops[t_i].begin(), oth.drops[t_i].end());
                    if (t_i < oth.stubs.size()) hard_firm.insert(hard_firm.end(), oth.stubs[t_i].begin(), oth.stubs[t_i].end());
                }
            }
            continue;
        }
        for (const State::Laid& lp : oth.paths)
            if (lp.coupled) hard_firm.insert(hard_firm.end(), lp.items.begin(), lp.items.end());
        for (std::size_t t_i = 0; t_i < oth.stubs.size(); ++t_i)
            if ((!oth.held.empty() && oth.held[t_i]) || (t_i < oth.taps.size() && !oth.taps[t_i].empty()))
                hard_firm.insert(hard_firm.end(), oth.stubs[t_i].begin(), oth.stubs[t_i].end());
    }
    sort_unique_ids(hard_firm);
    return hard_firm;
}

static std::vector<std::size_t> build_neighborhood_locked_items(const DriverContext& ctx, std::size_t failed) {
    const State& open = ctx.states[failed];
    std::size_t first_open = open.job.terminals.size();
    for (std::size_t t_i = 0; t_i < open.done.size() && first_open == open.job.terminals.size(); ++t_i) {
        if (!open.done[t_i] && (!open.job.plane || open.taps.empty() || open.taps[t_i].empty())) first_open = t_i;
    }
    const Nm cur_width = own_width_of(ctx.board, open, first_open);
    const std::vector<std::size_t> zero_requeues(ctx.states.size(), 0);
    const std::size_t requeue_cap = static_cast<std::size_t>(constants::endgame_requeues.value);
    std::vector<std::size_t> locked = build_hard_firm_for_neighborhood(ctx, failed);
    const std::vector<std::size_t> rule_firm = firm_by_rule(ctx, failed, cur_width, zero_requeues, requeue_cap, true);
    locked.insert(locked.end(), rule_firm.begin(), rule_firm.end());
    sort_unique_ids(locked);
    return locked;
}

static std::vector<Point> collect_stuck_anchors(const DriverContext& ctx, std::size_t failed) {
    const State& open_st = ctx.states[failed];
    std::vector<Point> anchors;
    if (open_st.job.plane) {
        for (std::size_t t_i = 0; t_i < open_st.done.size(); ++t_i) {
            if (!open_st.done[t_i] && (t_i >= open_st.taps.size() || open_st.taps[t_i].empty()))
                anchors.push_back(open_st.job.terminals[t_i].centre);
        }
        return anchors;
    }
    std::vector<std::size_t> joined_tree, unjoined_terms;
    collect_non_plane_probe_targets(ctx.world, open_st, joined_tree, unjoined_terms);
    for (const std::size_t ut : unjoined_terms) anchors.push_back(open_st.job.terminals[ut].centre);
    if (anchors.empty()) {
        for (const Terminal& term : open_st.job.terminals) anchors.push_back(term.centre);
    }
    return anchors;
}

static bool eligible_neighborhood_blocker(const DriverContext& ctx, std::size_t failed, std::size_t id,
                                          const std::vector<std::size_t>& locked_items, std::size_t& b_idx) {
    if (id < ctx.fixed || !ctx.world.present(id)) return false;
    if (std::binary_search(locked_items.begin(), locked_items.end(), id)) return false;
    const int bnet = ctx.world.item(id).net;
    if (bnet == no_net || bnet == ctx.states[failed].job.net || ctx.paired.count(bnet) != 0) return false;
    const auto fit = ctx.index_of.find(bnet);
    if (fit == ctx.index_of.end()) return false;
    b_idx = fit->second;
    const State& bst = ctx.states[b_idx];
    if (b_idx == failed || bst.coupled) return false;
    if (bst.planned_rail && bst.job.terminals.size() > static_cast<std::size_t>(planned_rail_nudge_max_pins.value)) return false;
    if (!bst.job.plane) {
        if (bst.items.empty()) return false;
        if (std::any_of(bst.items.begin(), bst.items.end(), [&](std::size_t item_id) {
                return std::binary_search(locked_items.begin(), locked_items.end(), item_id);
            }))
            return false;
    }
    return true;
}

static std::vector<std::size_t> collect_neighborhood_pool(
    const DriverContext& ctx, std::size_t failed, const std::vector<std::size_t>& locked_items,
    std::map<std::size_t, std::vector<std::size_t>>& hit_items_by_blocker) {
    if (ctx.board.rules.layers.empty()) return {};
    const std::vector<Point> anchors = collect_stuck_anchors(ctx, failed);
    if (anchors.empty()) return {};
    const State& open_st = ctx.states[failed];
    const std::set<int> wall_nets(open_st.walls.begin(), open_st.walls.end());
    const std::set<std::size_t> wall_ids(open_st.wall_items.begin(), open_st.wall_items.end());
    std::map<std::size_t, NeighborhoodCandidate> stats;
    std::map<std::size_t, std::set<std::size_t>> seen_hits;
    const Nm reach = static_cast<Nm>(local_nbhd_reach.value);
    for (const Point& anchor : anchors) {
        Item probe;
        probe.kind = ItemKind::track;
        probe.first = 0;
        probe.last = ctx.board.rules.layers.size() - 1;
        probe.shape = disc(anchor, reach);
        ctx.world.each_meeting(probe, [&](std::size_t id) {
            std::size_t b_idx = 0;
            if (!eligible_neighborhood_blocker(ctx, failed, id, locked_items, b_idx)) return;
            NeighborhoodCandidate& cand = stats[b_idx];
            cand.b_idx = b_idx;
            cand.item_count = ctx.states[b_idx].items.size();
            if (wall_nets.count(ctx.states[b_idx].job.net) != 0 || wall_ids.count(id) != 0) cand.wall_hit = true;
            const double dist = length_of(centre_of(ctx.world.item(id)), anchor);
            if (dist < cand.min_dist) cand.min_dist = dist;
            if (seen_hits[b_idx].insert(id).second) {
                hit_items_by_blocker[b_idx].push_back(id);
                ++cand.hit_count;
            }
        });
    }
    std::vector<NeighborhoodCandidate> ranked;
    ranked.reserve(stats.size());
    for (auto& [b_idx, cand] : stats) {
        if (!cand.wall_hit && std::any_of(ctx.states[b_idx].items.begin(), ctx.states[b_idx].items.end(),
                                          [&](std::size_t iid) { return wall_ids.count(iid) != 0; }))
            cand.wall_hit = true;
        ranked.push_back(cand);
    }
    std::sort(ranked.begin(), ranked.end(), [](const NeighborhoodCandidate& a, const NeighborhoodCandidate& b) {
        if (a.wall_hit != b.wall_hit) return a.wall_hit;
        if (a.min_dist != b.min_dist) return a.min_dist < b.min_dist;
        if (a.hit_count != b.hit_count) return a.hit_count > b.hit_count;
        return std::tie(a.item_count, a.b_idx) < std::tie(b.item_count, b.b_idx);
    });
    const std::size_t cap = static_cast<std::size_t>(local_nbhd_pool_cap.value);
    if (ranked.size() > cap) ranked.resize(cap);
    std::vector<std::size_t> pool;
    pool.reserve(ranked.size());
    for (const NeighborhoodCandidate& cand : ranked) pool.push_back(cand.b_idx);
    return pool;
}

static void append_combinations(const std::vector<std::size_t>& pool, std::size_t start, std::size_t k, std::size_t cap,
                                std::vector<std::size_t>& cur, std::vector<std::vector<std::size_t>>& out) {
    if (out.size() >= cap) return;
    if (cur.size() == k) {
        out.push_back(cur);
        return;
    }
    const std::size_t need = k - cur.size();
    for (std::size_t i = start; i + need <= pool.size() && out.size() < cap; ++i) {
        cur.push_back(pool[i]);
        append_combinations(pool, i + 1, k, cap, cur, out);
        cur.pop_back();
    }
}

static std::vector<std::vector<std::size_t>> build_blocker_subsets(const std::vector<std::size_t>& pool) {
    const std::size_t min_k = static_cast<std::size_t>(local_nbhd_min_k.value);
    const std::size_t max_k = std::min(static_cast<std::size_t>(local_nbhd_max_k.value), pool.size());
    const std::size_t cap = static_cast<std::size_t>(local_nbhd_subset_cap.value);
    std::vector<std::vector<std::size_t>> subsets;
    std::vector<std::size_t> cur;
    for (std::size_t k = min_k; k <= max_k && subsets.size() < cap; ++k) {
        cur.clear();
        append_combinations(pool, 0, k, cap, cur, subsets);
    }
    return subsets;
}

static bool clear_hit_stub(DriverContext& ctx, State& bst, std::size_t t_i, const std::set<std::size_t>& hit_set,
                           bool require_hit, std::set<std::size_t>& lifted_stubs) {
    if (t_i >= bst.stubs.size() || bst.stubs[t_i].empty()) return false;
    if (!require_hit && !std::any_of(bst.stubs[t_i].begin(), bst.stubs[t_i].end(),
                                     [&](std::size_t id) { return hit_set.count(id) != 0; }))
        return false;
    for (const std::size_t sid : bst.stubs[t_i]) {
        lifted_stubs.insert(sid);
        if (ctx.world.present(sid)) ctx.world.remove(sid);
    }
    bst.stubs[t_i].clear();
    return true;
}

static bool lift_neighborhood_subset(DriverContext& ctx, const std::vector<std::size_t>& subset,
                                     const std::map<std::size_t, std::vector<std::size_t>>& hit_items_by_blocker,
                                     std::set<std::size_t>& lifted_stubs, std::set<int>& blocker_net_set) {
    bool lifted_any = false;
    for (const std::size_t b_idx : subset) {
        State& bst = ctx.states[b_idx];
        blocker_net_set.insert(bst.job.net);
        std::set<std::size_t> hit_set;
        const auto hit_it = hit_items_by_blocker.find(b_idx);
        if (hit_it != hit_items_by_blocker.end()) hit_set.insert(hit_it->second.begin(), hit_it->second.end());
        if (bst.job.plane) {
            const NetClass& bnc = ctx.board.rules.classes[ctx.board.nets[static_cast<std::size_t>(bst.job.net)].net_class];
            const Nm b_drill = ctx.board.rules.vias[bnc.via].drill;
            std::vector<std::size_t> plane_hits;
            for (std::size_t t_i = 0; t_i < bst.drops.size(); ++t_i) {
                if (!bst.done[t_i] || (!bst.held.empty() && bst.held[t_i]) || (t_i < bst.taps.size() && !bst.taps[t_i].empty())) continue;
                if (t_i < bst.amps.size() && vias_for(bst.amps[t_i], b_drill) > 1) continue;
                const bool hit_d = std::any_of(bst.drops[t_i].begin(), bst.drops[t_i].end(), [&](std::size_t id) { return hit_set.count(id) != 0; });
                const bool hit_s = t_i < bst.stubs.size() && std::any_of(bst.stubs[t_i].begin(), bst.stubs[t_i].end(), [&](std::size_t id) { return hit_set.count(id) != 0; });
                if (hit_d || hit_s) {
                    plane_hits.insert(plane_hits.end(), bst.drops[t_i].begin(), bst.drops[t_i].end());
                    if (hit_s && clear_hit_stub(ctx, bst, t_i, hit_set, true, lifted_stubs)) lifted_any = true;
                }
            }
            if (!plane_hits.empty()) {
                lift_drops(ctx.world, bst, plane_hits);
                lifted_any = true;
            }
            continue;
        }
        if (!bst.items.empty()) {
            lift(ctx.world, bst);
            lifted_any = true;
        }
        for (std::size_t t_i = 0; t_i < bst.stubs.size(); ++t_i) {
            if ((!bst.held.empty() && bst.held[t_i]) || (t_i < bst.taps.size() && !bst.taps[t_i].empty())) continue;
            if (clear_hit_stub(ctx, bst, t_i, hit_set, false, lifted_stubs)) lifted_any = true;
        }
    }
    return lifted_any;
}

static bool reroute_neighborhood_blockers(DriverContext& ctx, NegotiationState& neg, const RunSetup& talks,
                                          std::size_t nbhd_round, std::size_t failed,
                                          const std::vector<std::size_t>& subset, std::size_t& sub_ripped,
                                          bool& stopped_early) {
    std::vector<std::size_t> ordered = subset;
    std::sort(ordered.begin(), ordered.end(), [&](std::size_t a, std::size_t b) {
        const bool prio_a = ctx.states[a].planned_rail || ctx.states[a].job.plane;
        const bool prio_b = ctx.states[b].planned_rail || ctx.states[b].job.plane;
        if (prio_a != prio_b) return prio_a;
        if (ctx.states[a].job.span != ctx.states[b].job.span) return ctx.states[a].job.span > ctx.states[b].job.span;
        return a < b;
    });
    const std::size_t end_rounds = static_cast<std::size_t>(constants::endgame_passes.value);
    const std::size_t caged_rounds = static_cast<std::size_t>(caged_recovery_rounds.value);
    const std::size_t end_cap = static_cast<std::size_t>(constants::endgame_rip_most.value);
    const std::size_t end_requeue = static_cast<std::size_t>(constants::endgame_requeues.value);
    std::deque<std::size_t> b_queue;
    std::vector<char> b_queued(ctx.states.size(), 0);
    for (const std::size_t b_idx : ordered) {
        if (check_stopped(ctx)) {
            stopped_early = true;
            return false;
        }
        RunSetup clean = talks;
        clean.negotiate = false;
        clean.search.firm = ctx.states[failed].items;
        sort_unique_ids(clean.search.firm);
        route_with_dam_fallback(ctx, clean, ctx.states[b_idx]);
        if (open_state(ctx.states[b_idx])) {
            b_queued[b_idx] = 1;
            b_queue.push_back(b_idx);
        }
    }
    if (!b_queue.empty()) {
        std::vector<std::size_t> b_requeues(ctx.states.size(), 0);
        b_requeues[failed] = end_requeue;
        const std::size_t round_idx = ctx.setup.passes + end_rounds + caged_rounds + nbhd_round;
        if (!run_negotiate_queue(ctx, neg, talks, round_idx, end_cap, end_requeue, false, true, b_queue, b_queued, b_requeues, sub_ripped)) {
            stopped_early = true;
            return false;
        }
    }
    retry_open_nets_non_regressive(ctx, talks);
    return true;
}

static bool neighborhood_rails_and_pours_intact(const DriverContext& ctx, const std::vector<State>& before,
                                                const std::vector<std::size_t>& subset,
                                                const std::vector<char>& pour_before) {
    for (std::size_t slot = 0; slot < subset.size(); ++slot) {
        const std::size_t b_idx = subset[slot];
        const State& ost = ctx.states[b_idx];
        if (before[b_idx].planned_rail) {
            if (ost.outcome.joined < before[b_idx].outcome.joined) return false;
            if (!load_of(ctx.world, ost.items, BranchCluster::finished).sound) return false;
        }
        if (pour_before[slot] != 0 && !ctx.world.pour_holds(ost.job.net)) return false;
    }
    return true;
}

static bool route_stuck_net_with_masked_lanes(DriverContext& ctx, const RunSetup& talks, const DriverSnapshot& snap,
                                              std::size_t failed, const std::set<std::size_t>& lifted_stubs,
                                              const std::set<int>& blocker_net_set) {
    std::vector<Lane> live_lanes, prio_lanes;
    for (const Lane& ln : snap.all_lanes) {
        if (lifted_stubs.count(ln.stub) != 0) continue;
        live_lanes.push_back(ln);
        if (blocker_net_set.count(ln.net) == 0 && ln.net != ctx.states[failed].job.net) prio_lanes.push_back(ln);
    }
    init_active_lanes(ctx, prio_lanes);
    RunSetup prio = talks;
    prio.negotiate = false;
    prio.search.firm.clear();
    route_with_dam_fallback(ctx, prio, ctx.states[failed]);
    init_active_lanes(ctx, live_lanes);
    return ctx.states[failed].outcome.joined > snap.states[failed].outcome.joined;
}

static bool execute_neighborhood_subset(DriverContext& ctx, NegotiationState& neg, const RunSetup& talks,
                                        std::size_t nbhd_round, std::size_t failed,
                                        const std::vector<std::size_t>& subset,
                                        const std::map<std::size_t, std::vector<std::size_t>>& hit_items_by_blocker,
                                        std::size_t& round_recovered, bool& stopped_early) {
    const DriverSnapshot snap = DriverSnapshot::capture(ctx, true);
    std::vector<char> pour_before(subset.size(), 0);
    for (std::size_t slot = 0; slot < subset.size(); ++slot) {
        const State& bst = ctx.states[subset[slot]];
        if (bst.job.plane && ctx.world.pour_holds(bst.job.net)) pour_before[slot] = 1;
    }
    std::set<std::size_t> lifted_stubs;
    std::set<int> blocker_net_set;
    if (!lift_neighborhood_subset(ctx, subset, hit_items_by_blocker, lifted_stubs, blocker_net_set) ||
        !route_stuck_net_with_masked_lanes(ctx, talks, snap, failed, lifted_stubs, blocker_net_set)) {
        snap.restore(ctx, true);
        return false;
    }
    std::size_t sub_ripped = 0;
    if (!reroute_neighborhood_blockers(ctx, neg, talks, nbhd_round, failed, subset, sub_ripped, stopped_early)) {
        snap.restore(ctx, true);
        return false;
    }
    const std::size_t now = joined_now(ctx);
    if (now <= snap.had || !neighborhood_rails_and_pours_intact(ctx, snap.states, subset, pour_before)) {
        snap.restore(ctx, true);
        return false;
    }
    const std::pair<std::size_t, std::size_t> found_faults = faults_now(ctx);
    if (found_faults.first <= snap.faults.first && found_faults.second <= snap.faults.second) {
        ctx.known_faults = found_faults;
        ctx.report.ripped += subset.size() + sub_ripped;
        ++round_recovered;
        tell(ctx, "local neighborhood round " + std::to_string(nbhd_round + 1) + " kept " + net_name(ctx, failed) +
                  " (k=" + std::to_string(subset.size()) + "): joined " + std::to_string(now) + " against " +
                  std::to_string(snap.had) + ", faults " + std::to_string(found_faults.second));
        return true;
    }
    snap.restore(ctx, true);
    return false;
}

static bool try_local_neighborhood_for_net(DriverContext& ctx, NegotiationState& neg, const RunSetup& talks,
                                           std::size_t nbhd_round, std::size_t failed,
                                           std::size_t& round_recovered, bool& stopped_early) {
    const std::vector<std::size_t> locked_items = build_neighborhood_locked_items(ctx, failed);
    std::map<std::size_t, std::vector<std::size_t>> hit_items_by_blocker;
    const std::vector<std::size_t> pool = collect_neighborhood_pool(ctx, failed, locked_items, hit_items_by_blocker);
    if (pool.size() < static_cast<std::size_t>(local_nbhd_min_k.value)) return false;
    const std::vector<std::vector<std::size_t>> subsets = build_blocker_subsets(pool);
    for (const std::vector<std::size_t>& subset : subsets) {
        if (check_stopped(ctx)) {
            stopped_early = true;
            return false;
        }
        if (execute_neighborhood_subset(ctx, neg, talks, nbhd_round, failed, subset, hit_items_by_blocker,
                                        round_recovered, stopped_early))
            return true;
        if (stopped_early) return false;
    }
    return false;
}

bool run_local_neighborhood_stage(DriverContext& ctx, NegotiationState& neg, const RunSetup& talks,
                                  const std::function<bool(const State&)>& doomed_fixed_only) {
    const std::size_t max_opens = static_cast<std::size_t>(local_nbhd_max_opens.value);
    const std::size_t max_rounds = static_cast<std::size_t>(local_nbhd_rounds.value);
    for (std::size_t nbhd_round = 0; ctx.setup.passes > 0 && nbhd_round < max_rounds && joined_now(ctx) < links_now(ctx); ++nbhd_round) {
        const std::size_t rem_opens = links_now(ctx) - joined_now(ctx);
        if (rem_opens == 0 || rem_opens > max_opens) break;
        std::vector<std::size_t> open_now;
        for (std::size_t idx = 0; idx < ctx.states.size(); ++idx) {
            if (open_state(ctx.states[idx]) && !doomed_fixed_only(ctx.states[idx])) open_now.push_back(idx);
        }
        if (open_now.empty()) break;
        std::size_t round_recovered = 0;
        for (const std::size_t failed : open_now) {
            if (check_stopped(ctx)) return false;
            if (!open_state(ctx.states[failed])) continue;
            bool stopped_early = false;
            try_local_neighborhood_for_net(ctx, neg, talks, nbhd_round, failed, round_recovered, stopped_early);
            if (stopped_early) return false;
        }
        if (round_recovered == 0) break;
    }
    return true;
}

}
