#include "route_run_driver_internal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <set>
#include <unordered_set>
#include <vector>

namespace schgen::route::run_detail {
namespace {

constexpr NamedConstant overlap_pf_min_open_nets{"overlap_pf_min_open_nets", 60, "nets", "policy",
    "minimum open movable signal nets required to invoke clean-slate full-board negotiated-congestion PathFinder"};
constexpr NamedConstant overlap_pf_max_iters{"overlap_pf_max_iters", 15, "rounds", "policy",
    "maximum negotiated-congestion iterations during clean-slate full-board PathFinder before vertex-cover legalization"};
constexpr NamedConstant overlap_pf_polish_iters{"overlap_pf_polish_iters", 2, "rounds", "policy",
    "trailing iterations of clean-slate PathFinder that enforce non-increasing per-net conflicts while earlier iterations freely minimize Lagrangian congestion cost"};
constexpr NamedConstant overlap_pf_budget{"overlap_pf_budget", 160000, "points", "policy",
    "upper per-connection lattice point budget during clean-slate PathFinder soft iterations"};
constexpr NamedConstant overlap_pf_clean_budget{"overlap_pf_clean_budget", 80000, "points", "policy",
    "upper per-connection lattice point budget for the clean zero-overlap try-first probe on each conflicting net"};
constexpr NamedConstant overlap_pf_harvest_budget{"overlap_pf_harvest_budget", 160000, "points", "policy",
    "upper per-connection lattice point budget during post-legalization clean zero-overlap harvest"};
constexpr NamedConstant overlap_pf_present_start{"overlap_pf_present_start", 0.35, "ratio", "policy",
    "initial soft crossing toll multiplier on iteration zero of clean-slate full-board PathFinder"};
constexpr NamedConstant overlap_pf_present_growth{"overlap_pf_present_growth", 1.30, "ratio", "policy",
    "geometric per-iteration escalation factor applied to soft crossing tolls during clean-slate PathFinder"};
constexpr NamedConstant overlap_pf_present_cap{"overlap_pf_present_cap", 7.0, "ratio", "policy",
    "upper cap on per-net soft crossing toll multiplier so A* detours stay within board scale instead of exhausting budget"};
constexpr NamedConstant overlap_pf_deg_weight{"overlap_pf_deg_weight", 0.15, "ratio", "policy",
    "extra crossing toll multiplier added per distinct conflicting neighbor net during clean-slate PathFinder"};
constexpr NamedConstant overlap_pf_hist_bump{"overlap_pf_hist_bump", 2.0, "weight", "policy",
    "congestion history increment added to every conflicting track and via at the end of each clean-slate PathFinder iteration"};
constexpr NamedConstant overlap_pf_hist_cap{"overlap_pf_hist_cap", 40.0, "weight", "policy",
    "upper bound on per-cell clean-slate PathFinder history congestion weight"};
[[maybe_unused]] constexpr std::array route_run_driver_overlap_pf_local_registry{
    overlap_pf_min_open_nets, overlap_pf_max_iters, overlap_pf_polish_iters,
    overlap_pf_budget, overlap_pf_clean_budget, overlap_pf_harvest_budget,
    overlap_pf_present_start, overlap_pf_present_growth, overlap_pf_present_cap,
    overlap_pf_deg_weight, overlap_pf_hist_bump, overlap_pf_hist_cap};

bool is_movable_signal(const State& st) {
    if (st.job.plane || st.coupled || st.kelvin_coupled || st.resumed || st.planned_rail) return false;
    if (std::any_of(st.paths.begin(), st.paths.end(), [](const State::Laid& l) { return l.coupled; })) return false;
    if (std::any_of(st.taps.begin(), st.taps.end(), [](const std::vector<std::size_t>& t) { return !t.empty(); })) return false;
    if (std::any_of(st.held.begin(), st.held.end(), [](char h) { return h != 0; })) return false;
    return true;
}

void build_movable_and_firm(const DriverContext& ctx, std::vector<char>& movable, std::vector<std::size_t>& base_firm) {
    movable.assign(ctx.states.size(), 0);
    base_firm.clear();
    for (std::size_t si = 0; si < ctx.states.size(); ++si) {
        const State& st = ctx.states[si];
        for (const std::vector<std::size_t>& stub_ids : st.stubs) {
            for (const std::size_t id : stub_ids)
                if (ctx.world.present(id)) base_firm.push_back(id);
        }
        if (is_movable_signal(st)) {
            movable[si] = 1;
            continue;
        }
        for (const std::size_t id : st.items)
            if (ctx.world.present(id)) base_firm.push_back(id);
    }
    sort_unique_ids(base_firm);
}

struct ConflictGraph {
    std::vector<std::unordered_set<std::size_t>> adj;
    std::vector<std::size_t> conflict_items;
    std::size_t edge_count = 0;
    std::size_t via_edges = 0;
    std::size_t net_count = 0;
};

std::size_t count_net_movable_conflicts(const DriverContext& ctx, const std::vector<char>& movable, std::size_t u) {
    const State& st = ctx.states[u];
    std::vector<std::size_t> scratch;
    std::unordered_set<std::size_t> neighbors;
    for (const std::size_t id : st.items) {
        if (id < ctx.fixed || !ctx.world.present(id)) continue;
        ctx.world.conflicts_into(ctx.world.item(id), scratch);
        for (const std::size_t cid : scratch) {
            if (cid < ctx.fixed || !ctx.world.present(cid)) continue;
            const int other_net = ctx.world.item(cid).net;
            if (other_net == st.job.net || other_net == no_net) continue;
            const auto it = ctx.index_of.find(other_net);
            if (it != ctx.index_of.end() && it->second != u && movable[it->second]) neighbors.insert(it->second);
        }
    }
    return neighbors.size();
}

ConflictGraph collect_movable_conflicts(const DriverContext& ctx, const std::vector<char>& movable) {
    ConflictGraph g;
    g.adj.resize(ctx.states.size());
    std::vector<std::size_t> scratch;
    std::unordered_set<std::size_t> item_seen;
    std::set<std::pair<std::size_t, std::size_t>> via_pair_seen;
    for (std::size_t u = 0; u < ctx.states.size(); ++u) {
        if (!movable[u]) continue;
        const State& st = ctx.states[u];
        for (const std::size_t id : st.items) {
            if (id < ctx.fixed || !ctx.world.present(id)) continue;
            const Item& itm = ctx.world.item(id);
            ctx.world.conflicts_into(itm, scratch);
            bool hit_movable = false;
            for (const std::size_t cid : scratch) {
                if (cid < ctx.fixed || !ctx.world.present(cid)) continue;
                const Item& oth = ctx.world.item(cid);
                if (oth.net == st.job.net || oth.net == no_net) continue;
                const auto it = ctx.index_of.find(oth.net);
                if (it == ctx.index_of.end() || it->second == u || !movable[it->second]) continue;
                const std::size_t v = it->second;
                if (g.adj[u].insert(v).second) {
                    g.adj[v].insert(u);
                    ++g.edge_count;
                }
                if (itm.kind == ItemKind::via || oth.kind == ItemKind::via) {
                    const auto key = std::make_pair(std::min(u, v), std::max(u, v));
                    if (via_pair_seen.insert(key).second) ++g.via_edges;
                }
                hit_movable = true;
            }
            if (hit_movable && item_seen.insert(id).second) g.conflict_items.push_back(id);
        }
    }
    for (std::size_t u = 0; u < g.adj.size(); ++u)
        if (!g.adj[u].empty()) ++g.net_count;
    return g;
}

std::vector<std::size_t> legalize_by_vertex_cover(DriverContext& ctx, const std::vector<char>& movable) {
    ConflictGraph g = collect_movable_conflicts(ctx, movable);
    std::vector<std::size_t> lifted;
    while (g.edge_count > 0) {
        std::size_t best = ctx.states.size();
        for (std::size_t u = 0; u < ctx.states.size(); ++u) {
            const std::size_t deg = g.adj[u].size();
            if (deg == 0) continue;
            if (best == ctx.states.size()) {
                best = u;
                continue;
            }
            const std::size_t bdeg = g.adj[best].size();
            if (deg != bdeg) {
                if (deg > bdeg) best = u;
                continue;
            }
            if (ctx.states[u].outcome.joined != ctx.states[best].outcome.joined) {
                if (ctx.states[u].outcome.joined < ctx.states[best].outcome.joined) best = u;
                continue;
            }
            if (ctx.states[u].job.span > ctx.states[best].job.span) best = u;
        }
        if (best == ctx.states.size()) break;
        lift(ctx.world, ctx.states[best]);
        ctx.lanes_dirty = true;
        lifted.push_back(best);
        for (const std::size_t nb : g.adj[best]) {
            g.adj[nb].erase(best);
            if (g.edge_count > 0) --g.edge_count;
        }
        g.adj[best].clear();
    }
    return lifted;
}

void run_clean_harvest(DriverContext& ctx, const RunSetup& talks, const std::vector<char>& movable) {
    RunSetup harvest = talks;
    harvest.negotiate = false;
    harvest.allow_overlap = false;
    harvest.search.soft_from = 0;
    harvest.search.firm.clear();
    harvest.search.need_blockers = false;
    harvest.search.history = nullptr;
    harvest.search.budget = std::min(harvest.search.budget, static_cast<std::size_t>(overlap_pf_harvest_budget.value));
    std::vector<std::size_t> opens;
    for (std::size_t si = 0; si < ctx.states.size(); ++si)
        if (movable[si] && open_state(ctx.states[si])) opens.push_back(si);
    std::stable_sort(opens.begin(), opens.end(), [&](std::size_t a, std::size_t b) {
        const std::size_t la = ctx.states[a].outcome.links - ctx.states[a].outcome.joined;
        const std::size_t lb = ctx.states[b].outcome.links - ctx.states[b].outcome.joined;
        return la != lb ? la < lb : ctx.states[a].job.span < ctx.states[b].job.span;
    });
    for (const std::size_t si : opens) {
        if (check_stopped(ctx)) break;
        const std::size_t mark = ctx.world.mark();
        const State before = ctx.states[si];
        route_with_lanes(ctx, harvest, ctx.states[si], false);
        if (ctx.states[si].outcome.joined < before.outcome.joined) {
            ctx.world.rollback(mark);
            ctx.states[si] = before;
            ctx.lanes_dirty = true;
        }
    }
}

void route_overlap_state(DriverContext& ctx, const RunSetup& setup, State& st) {
    RunSetup direct = setup;
    direct.search.lanes.clear();
    route_state(ctx.world, direct, st, ctx.fixed, ctx.report.opened, false, false, nullptr, 0);
    ctx.lanes_dirty = true;
}

void reroute_overlap_batch(DriverContext& ctx, const RunSetup& ov_setup, const RunSetup& clean_setup,
                           const std::vector<char>& movable, const std::vector<std::size_t>& batch,
                           bool lift_existing, bool try_clean_first, bool cap_conflicts, std::size_t& rerouted) {
    for (const std::size_t si : batch) {
        if (check_stopped(ctx)) break;
        State& st = ctx.states[si];
        const std::size_t old_conf = (lift_existing && cap_conflicts) ? count_net_movable_conflicts(ctx, movable, si) : 0;
        const std::size_t mark = ctx.world.mark();
        const State before = st;
        if (lift_existing && !st.items.empty()) {
            lift(ctx.world, st);
            ctx.lanes_dirty = true;
        }
        bool kept_clean = false;
        if (try_clean_first) {
            const std::size_t clean_mark = ctx.world.mark();
            const State lifted_st = st;
            route_overlap_state(ctx, clean_setup, st);
            if (st.outcome.joined >= before.outcome.joined && st.outcome.joined == st.outcome.links) {
                kept_clean = true;
                ++rerouted;
            } else {
                ctx.world.rollback(clean_mark);
                st = lifted_st;
                ctx.lanes_dirty = true;
            }
        }
        if (kept_clean) continue;
        route_overlap_state(ctx, ov_setup, st);
        const std::size_t new_conf = (lift_existing && cap_conflicts) ? count_net_movable_conflicts(ctx, movable, si) : 0;
        const bool worse_links = st.outcome.joined < before.outcome.joined;
        const bool worse_conf = lift_existing && cap_conflicts && st.outcome.joined == before.outcome.joined && new_conf > old_conf;
        if (worse_links || worse_conf) {
            ctx.world.rollback(mark);
            st = before;
            ctx.lanes_dirty = true;
        } else {
            ++rerouted;
        }
    }
}

bool run_cleanslate_iteration(DriverContext& ctx, const RunSetup& ov_setup, const RunSetup& clean_setup,
                              const std::vector<char>& movable, CongestionMap& ov_hist,
                              std::vector<double>& ov_tolls, std::size_t iter, std::size_t max_iters,
                              std::size_t& total_rerouted) {
    const ConflictGraph g = collect_movable_conflicts(ctx, movable);
    std::size_t open_mov = 0;
    for (std::size_t si = 0; si < ctx.states.size(); ++si)
        if (movable[si] && open_state(ctx.states[si])) ++open_mov;
    tell(ctx, "cleanslate-PF iter " + std::to_string(iter - 1) + ": joined " + std::to_string(joined_now(ctx)) +
              ", open " + std::to_string(open_mov) + ", conf_nets " + std::to_string(g.net_count) +
              ", edges " + std::to_string(g.edge_count) + " (via_edges " + std::to_string(g.via_edges) + ")");
    if ((g.edge_count == 0 && open_mov == 0) || iter == max_iters) return false;
    const float hist_bump = static_cast<float>(overlap_pf_hist_bump.value);
    const float hist_cap = static_cast<float>(overlap_pf_hist_cap.value);
    for (const std::size_t id : g.conflict_items)
        if (ctx.world.present(id)) ov_hist.bump_item(ctx.world.item(id), hist_bump, hist_cap);
    const double raw_pfac = overlap_pf_present_start.value * std::pow(overlap_pf_present_growth.value, static_cast<double>(iter));
    const double pfac = std::min(raw_pfac, overlap_pf_present_cap.value);
    for (std::size_t si = 0; si < ctx.states.size(); ++si) {
        const std::size_t n = static_cast<std::size_t>(ctx.states[si].job.net);
        if (n < ov_tolls.size())
            ov_tolls[n] = std::min(overlap_pf_present_cap.value, pfac * (1.0 + overlap_pf_deg_weight.value * static_cast<double>(g.adj[si].size())));
    }
    std::vector<std::size_t> batch;
    for (std::size_t si = 0; si < ctx.states.size(); ++si)
        if (movable[si] && (open_state(ctx.states[si]) || !g.adj[si].empty())) batch.push_back(si);
    std::stable_sort(batch.begin(), batch.end(), [&](std::size_t a, std::size_t b) {
        const bool oa = open_state(ctx.states[a]), ob = open_state(ctx.states[b]);
        if (oa != ob) return oa;
        if (g.adj[a].size() != g.adj[b].size()) return g.adj[a].size() > g.adj[b].size();
        return ctx.states[a].job.span < ctx.states[b].job.span;
    });
    const std::size_t polish = static_cast<std::size_t>(overlap_pf_polish_iters.value);
    const bool cap_conf = iter + polish >= max_iters;
    reroute_overlap_batch(ctx, ov_setup, clean_setup, movable, batch, true, true, cap_conf, total_rerouted);
    return true;
}

}

bool run_overlap_pathfinder_wave(DriverContext& ctx, NegotiationState& neg, const RunSetup& talks) {
    std::vector<char> movable;
    std::vector<std::size_t> base_firm;
    build_movable_and_firm(ctx, movable, base_firm);
    std::size_t open_mov_start = 0;
    std::vector<std::size_t> all_movable;
    for (std::size_t si = 0; si < ctx.states.size(); ++si) {
        if (!movable[si]) continue;
        all_movable.push_back(si);
        if (open_state(ctx.states[si])) ++open_mov_start;
    }
    if (open_mov_start < static_cast<std::size_t>(overlap_pf_min_open_nets.value)) return false;
    const DriverSnapshot snap = DriverSnapshot::capture(ctx, false);
    const std::size_t total_links = links_now(ctx);
    for (const std::size_t si : all_movable)
        if (!ctx.states[si].items.empty()) lift(ctx.world, ctx.states[si]);
    ctx.lanes_dirty = true;
    CongestionMap ov_hist(ctx.board, ctx.setup.search.pitch);
    std::vector<double> ov_tolls(ctx.board.nets.size(), overlap_pf_present_start.value);
    RunSetup ov_setup = talks;
    ov_setup.negotiate = true;
    ov_setup.allow_overlap = true;
    ov_setup.search.soft_from = ctx.fixed;
    ov_setup.search.firm = std::move(base_firm);
    ov_setup.search.need_blockers = false;
    ov_setup.search.budget = std::min(ov_setup.search.budget, static_cast<std::size_t>(overlap_pf_budget.value));
    ov_setup.search.tolls = &ov_tolls;
    ov_setup.search.history = &ov_hist;
    RunSetup clean_setup = talks;
    clean_setup.negotiate = false;
    clean_setup.allow_overlap = false;
    clean_setup.search.soft_from = 0;
    clean_setup.search.firm.clear();
    clean_setup.search.need_blockers = false;
    clean_setup.search.history = &ov_hist;
    clean_setup.search.budget = std::min(clean_setup.search.budget, static_cast<std::size_t>(overlap_pf_clean_budget.value));
    std::stable_sort(all_movable.begin(), all_movable.end(), [&](std::size_t a, std::size_t b) {
        return ctx.states[a].job.span < ctx.states[b].job.span;
    });
    std::size_t total_rerouted = 0;
    reroute_overlap_batch(ctx, ov_setup, clean_setup, movable, all_movable, false, false, false, total_rerouted);
    const std::size_t max_iters = static_cast<std::size_t>(overlap_pf_max_iters.value);
    for (std::size_t iter = 1; iter <= max_iters && !check_stopped(ctx); ++iter)
        if (!run_cleanslate_iteration(ctx, ov_setup, clean_setup, movable, ov_hist, ov_tolls, iter, max_iters, total_rerouted))
            break;
    const std::vector<std::size_t> lifted = legalize_by_vertex_cover(ctx, movable);
    const std::size_t after_legal = joined_now(ctx);
    run_clean_harvest(ctx, talks, movable);
    const std::size_t now = joined_now(ctx);
    const std::pair<std::size_t, std::size_t> found = now > snap.had ? faults_now(ctx) : snap.faults;
    if (now > snap.had && found.first <= snap.faults.first && (now < total_links || found.second <= snap.faults.second)) {
        ctx.known_faults = found;
        ctx.report.ripped += total_rerouted;
        neg.settled_fail.clear();
        tell(ctx, "cleanslate-PF KEPT: joined " + std::to_string(now) + " against " + std::to_string(snap.had) +
                  " (lifted " + std::to_string(lifted.size()) + ", post-legal " + std::to_string(after_legal) +
                  ", faults " + std::to_string(found.second) + ")");
        return true;
    }
    tell(ctx, "cleanslate-PF rolled back: joined " + std::to_string(now) + " against " + std::to_string(snap.had) +
              " (lifted " + std::to_string(lifted.size()) + ", post-legal " + std::to_string(after_legal) +
              ", hard " + std::to_string(found.first) + ")");
    snap.restore(ctx, false);
    return false;
}

}
