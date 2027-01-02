#include "route_run_driver_internal.hpp"
#include "schgen/perf_config.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <iomanip>
#include <limits>
#include <set>
#include <sstream>
#include <thread>
#include <unordered_set>
#include <vector>

namespace schgen::route::run_detail {
namespace {

constexpr NamedConstant overlap_pf_min_open_nets{"overlap_pf_min_open_nets", 60, "nets", "policy",
    "minimum open movable signal nets required to invoke clean-slate full-board negotiated-congestion PathFinder"};
constexpr NamedConstant overlap_pf_max_iters{"overlap_pf_max_iters", 45, "rounds", "policy",
    "maximum negotiated-congestion iterations during clean-slate full-board PathFinder before vertex-cover legalization"};
constexpr NamedConstant overlap_pf_polish_iters{"overlap_pf_polish_iters", 3, "rounds", "policy",
    "trailing iterations of clean-slate PathFinder that enforce non-increasing per-net conflicts while earlier iterations freely minimize Lagrangian congestion cost"};
constexpr NamedConstant overlap_pf_budget{"overlap_pf_budget", 96000, "points", "policy",
    "upper per-connection lattice point budget during clean-slate PathFinder soft iterations"};
constexpr NamedConstant overlap_pf_long_span{"overlap_pf_long_span", 18000000, "nm", "policy",
    "minimum Manhattan span above which a movable signal net receives expanded clean-slate PathFinder search budgets"};
constexpr NamedConstant overlap_pf_long_budget{"overlap_pf_long_budget", 260000, "points", "policy",
    "upper per-connection lattice point budget for long-span nets during clean-slate PathFinder soft iterations"};
constexpr NamedConstant overlap_pf_clean_budget{"overlap_pf_clean_budget", 48000, "points", "policy",
    "upper per-connection lattice point budget for the clean zero-overlap try-first probe on each conflicting net"};
constexpr NamedConstant overlap_pf_clean_long_budget{"overlap_pf_clean_long_budget", 140000, "points", "policy",
    "upper per-connection lattice point budget for the clean zero-overlap try-first probe on long-span nets during clean-slate PathFinder"};
constexpr NamedConstant overlap_pf_clean_max_deg{"overlap_pf_clean_max_deg", 4, "nets", "policy",
    "maximum conflicting neighbor net degree eligible for the clean zero-overlap try-first probe prior to polish iterations during clean-slate PathFinder"};
constexpr NamedConstant overlap_pf_plateau_min_iter{"overlap_pf_plateau_min_iter", 18, "rounds", "policy",
    "earliest clean-slate PathFinder iteration at which conflict-edge plateau early stopping may accumulate stall rounds"};
constexpr NamedConstant overlap_pf_plateau_iters{"overlap_pf_plateau_iters", 4, "rounds", "policy",
    "consecutive non-improving clean-slate PathFinder iterations required to stop early and enter legalization"};
constexpr NamedConstant overlap_pf_harvest_budget{"overlap_pf_harvest_budget", 160000, "points", "policy",
    "upper per-connection lattice point budget during post-legalization clean zero-overlap harvest"};
constexpr NamedConstant overlap_pf_present_start{"overlap_pf_present_start", 0.35, "ratio", "policy",
    "initial soft crossing toll multiplier on iteration zero of clean-slate full-board PathFinder"};
constexpr NamedConstant overlap_pf_present_growth{"overlap_pf_present_growth", 1.30, "ratio", "policy",
    "geometric per-iteration escalation factor applied to soft crossing tolls during clean-slate PathFinder"};
constexpr NamedConstant overlap_pf_present_cap{"overlap_pf_present_cap", 10.0, "ratio", "policy",
    "upper cap on per-net soft crossing toll multiplier so A* detours stay within board scale instead of exhausting budget"};
constexpr NamedConstant overlap_pf_ref_toll_mult{"overlap_pf_ref_toll_mult", 4.5, "ratio", "policy",
    "soft crossing toll multiplier applied to reference-plane items during clean-slate PathFinder"};
constexpr NamedConstant overlap_pf_deg_weight{"overlap_pf_deg_weight", 0.15, "ratio", "policy",
    "extra crossing toll multiplier added per distinct conflicting neighbor net during clean-slate PathFinder"};
constexpr NamedConstant overlap_pf_hist_bump{"overlap_pf_hist_bump", 2.0, "weight", "policy",
    "congestion history increment added to track layers of every conflicting intersection halo at the end of each clean-slate PathFinder iteration"};
constexpr NamedConstant overlap_pf_via_hist_bump{"overlap_pf_via_hist_bump", 1.0, "weight", "policy",
    "congestion history increment added to via cells of every conflicting intersection halo involving a via at the end of each clean-slate PathFinder iteration"};
constexpr NamedConstant overlap_pf_hist_cap{"overlap_pf_hist_cap", 400.0, "weight", "policy",
    "upper bound on per-cell clean-slate PathFinder history congestion weight"};
constexpr NamedConstant overlap_pf_max_waves{"overlap_pf_max_waves", 4, "waves", "policy",
    "maximum overlap PathFinder waves including the initial clean-slate wave and incremental residual waves"};
constexpr NamedConstant overlap_pf_residual_iters{"overlap_pf_residual_iters", 36, "rounds", "policy",
    "maximum negotiated-congestion iterations per incremental residual overlap PathFinder wave"};
constexpr NamedConstant overlap_pf_residual_min_open{"overlap_pf_residual_min_open", 15, "nets", "policy",
    "minimum remaining open movable signal nets required to launch an incremental residual overlap PathFinder wave"};
constexpr NamedConstant overlap_pf_residual_min_gain{"overlap_pf_residual_min_gain", 6, "links", "policy",
    "minimum net joined link gain required for an incremental residual overlap PathFinder wave to continue to another wave"};
constexpr NamedConstant overlap_pf_step_toll_ratio{"overlap_pf_step_toll_ratio", 0.035, "ratio", "policy",
    "fraction of active foreign crossing toll charged per straight lattice step inside an overlapped net halo during clean-slate PathFinder"};
constexpr NamedConstant overlap_pf_hist_present_mult{"overlap_pf_hist_present_mult", 0.04, "ratio", "policy",
    "multiplicative history amplification per unit of active overlap toll factor on currently contested soft cells during clean-slate PathFinder"};
constexpr NamedConstant overlap_pf_anchor_toll_mult{"overlap_pf_anchor_toll_mult", 4.0, "ratio", "policy",
    "crossing toll multiplier applied to already-legal nets during incremental residual overlap PathFinder waves"};
constexpr NamedConstant overlap_pf_prelegal_max_deg{"overlap_pf_prelegal_max_deg", 6, "nets", "policy",
    "maximum conflict degree eligible for single-net zero-overlap clean escape prior to vertex-cover eviction"};
constexpr NamedConstant overlap_pf_parallel_wave{"overlap_pf_parallel_wave", 8, "nets", "policy",
    "maximum two-terminal movable signal nets solved concurrently across worker threads in one read-only PathFinder micro-wave"};
constexpr NamedConstant overlap_pf_parallel_batch_max{"overlap_pf_parallel_batch_max", 24, "nets", "policy",
    "maximum spatially disjoint two-terminal signal nets queued into one dynamic multi-threaded PathFinder wave"};
constexpr NamedConstant overlap_pf_wave_hist_decay{"overlap_pf_wave_hist_decay", 0.25, "ratio", "policy",
    "multiplicative decay factor applied to accumulated track and via congestion history when starting an incremental residual overlap PathFinder wave"};
constexpr NamedConstant overlap_pf_ref_fail_firm{"overlap_pf_ref_fail_firm", 2, "attempts", "policy",
    "failed relocation attempts after which an immovable off-pad reference plane drop is promoted to firm for the remainder of the PathFinder wave"};
[[maybe_unused]] constexpr std::array route_run_driver_overlap_pf_local_registry{
    overlap_pf_min_open_nets, overlap_pf_max_iters, overlap_pf_polish_iters,
    overlap_pf_budget, overlap_pf_long_span, overlap_pf_long_budget,
    overlap_pf_clean_budget, overlap_pf_clean_long_budget, overlap_pf_clean_max_deg,
    overlap_pf_plateau_min_iter, overlap_pf_plateau_iters, overlap_pf_harvest_budget,
    overlap_pf_present_start, overlap_pf_present_growth, overlap_pf_present_cap,
    overlap_pf_ref_toll_mult, overlap_pf_deg_weight, overlap_pf_hist_bump, overlap_pf_via_hist_bump,
    overlap_pf_hist_cap, overlap_pf_max_waves, overlap_pf_residual_iters,
    overlap_pf_residual_min_open, overlap_pf_residual_min_gain,
    overlap_pf_step_toll_ratio, overlap_pf_hist_present_mult,
    overlap_pf_anchor_toll_mult, overlap_pf_prelegal_max_deg, overlap_pf_parallel_wave,
    overlap_pf_parallel_batch_max, overlap_pf_wave_hist_decay, overlap_pf_ref_fail_firm};

struct MovableRefDrops {
    std::vector<std::pair<std::size_t, std::size_t>> terms;
    std::unordered_set<std::size_t> items;
    std::unordered_map<std::size_t, std::size_t> ref_fail_counts;
    std::unordered_set<std::size_t> firmed_items;
    std::vector<std::size_t> newly_firmed;
    std::size_t attempted = 0;
    std::size_t kept = 0;
};

struct OverlapSetups {
    RunSetup ov;
    RunSetup ov_long;
    RunSetup ov_full;
    RunSetup clean;
    RunSetup clean_long;
};

bool drop_has_off_pad_copper(const DriverContext& ctx, const State& st, std::size_t t) {
    const std::vector<std::size_t>& drops = st.drops[t];
    if (drops.size() >= 2) return true;
    const auto& pads = st.job.terminals[t].items;
    for (const std::size_t id : drops) {
        const Item& itm = ctx.world.item(id);
        if (itm.kind != ItemKind::via) return true;
        const Point p = itm.shape.core[0];
        const bool inside_any = std::any_of(pads.begin(), pads.end(), [&](std::size_t pid) {
            if (!ctx.world.present(pid)) return false;
            const Box b = ctx.world.item(pid).shape.bound();
            return p.x >= b.x0 && p.x <= b.x1 && p.y >= b.y0 && p.y <= b.y1;
        });
        if (!inside_any) return true;
    }
    return false;
}

bool is_movable_ref_term(const DriverContext& ctx, const State& st, std::size_t t, Nm drill,
                         const std::unordered_map<std::size_t, std::size_t>& owner_count) {
    if (t >= st.done.size() || st.done[t] == 0) return false;
    if (t < st.held.size() && st.held[t] != 0) return false;
    if (t < st.taps.size() && !st.taps[t].empty()) return false;
    const double amps = t < st.amps.size() ? st.amps[t] : 0.0;
    if (amps > 0.0 && vias_for(amps, drill) > 1) return false;
    if (t >= st.drops.size() || st.drops[t].empty()) return false;
    for (const std::size_t id : st.drops[t]) {
        if (id < ctx.fixed || !ctx.world.present(id)) return false;
        const auto it = owner_count.find(id);
        if (it == owner_count.end() || it->second != 1) return false;
    }
    return drop_has_off_pad_copper(ctx, st, t);
}

MovableRefDrops collect_movable_ref_drops(const DriverContext& ctx) {
    std::unordered_map<std::size_t, std::size_t> owner_count;
    for (const State& st : ctx.states) {
        for (const std::vector<std::size_t>& stub_ids : st.stubs)
            for (const std::size_t id : stub_ids) ++owner_count[id];
        for (std::size_t t = 0; t < st.drops.size(); ++t) {
            if (t >= st.done.size() || st.done[t] == 0) continue;
            for (const std::size_t id : st.drops[t]) ++owner_count[id];
        }
    }
    MovableRefDrops out;
    for (std::size_t si = 0; si < ctx.states.size(); ++si) {
        const State& st = ctx.states[si];
        if (!st.job.plane || st.coupled || st.resumed || st.planned_rail ||
            ctx.board.references.count(st.job.net) == 0) continue;
        const NetClass& entry = ctx.board.rules.classes[ctx.board.nets[static_cast<std::size_t>(st.job.net)].net_class];
        const Nm drill = ctx.board.rules.vias[entry.via].drill;
        for (std::size_t t = 0; t < st.done.size(); ++t) {
            if (!is_movable_ref_term(ctx, st, t, drill, owner_count)) continue;
            out.terms.emplace_back(si, t);
            out.items.insert(st.drops[t].begin(), st.drops[t].end());
        }
    }
    return out;
}

bool is_movable_signal(const State& st) {
    if (st.job.plane || st.coupled || st.kelvin_coupled || st.resumed || st.planned_rail) return false;
    if (std::any_of(st.paths.begin(), st.paths.end(), [](const State::Laid& l) { return l.coupled; })) return false;
    if (std::any_of(st.taps.begin(), st.taps.end(), [](const std::vector<std::size_t>& t) { return !t.empty(); })) return false;
    if (std::any_of(st.held.begin(), st.held.end(), [](char h) { return h != 0; })) return false;
    return true;
}

void build_movable_and_firm(const DriverContext& ctx, std::vector<char>& movable,
                            const MovableRefDrops& ref_drops, std::vector<std::size_t>& base_firm) {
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
            if (ctx.world.present(id) && ref_drops.items.count(id) == 0) base_firm.push_back(id);
    }
    sort_unique_ids(base_firm);
}

bool ref_drop_conflicts_with_movable(const DriverContext& ctx, const std::vector<char>& movable,
                                     const std::vector<std::size_t>& drop_ids,
                                     std::vector<std::size_t>& scratch) {
    for (const std::size_t id : drop_ids) {
        if (id < ctx.fixed || !ctx.world.present(id)) continue;
        ctx.world.conflicts_into(ctx.world.item(id), scratch);
        for (const std::size_t cid : scratch) {
            if (cid < ctx.fixed || !ctx.world.present(cid)) continue;
            const int other_net = ctx.world.item(cid).net;
            if (other_net == no_net) continue;
            const auto it = ctx.index_of.find(other_net);
            if (it != ctx.index_of.end() && movable[it->second]) return true;
        }
    }
    return false;
}

bool drop_has_any_conflict(const DriverContext& ctx, const std::vector<std::size_t>& drop_ids,
                           int self_net, std::vector<std::size_t>& scratch) {
    for (const std::size_t id : drop_ids) {
        if (!ctx.world.present(id)) return true;
        ctx.world.conflicts_into(ctx.world.item(id), scratch);
        for (const std::size_t cid : scratch) {
            if (cid == id || !ctx.world.present(cid)) continue;
            if (ctx.world.item(cid).net != self_net) return true;
        }
    }
    return false;
}

std::optional<Path> try_find_ref_reloc_way(DriverContext& ctx, RunSetup& reloc, State& ref_st,
                                           std::size_t ref_si, std::size_t k, bool& leaning) {
    leaning = false;
    if (ctx.lanes_dirty) rebuild_active_lanes(ctx);
    else refresh_lanes_for(ctx, ref_si);
    reloc.search.lanes = vippo_guard_lanes_only(ctx.board, ctx.active_lanes);
    reloc.search.narrowest = false;
    reloc.search.amps = 0.0;
    reloc.search.surface = false;
    apply_pin_amps(ctx, ref_st, reloc.search, k);
    const std::vector<std::size_t> pin_from = with_stubs(ref_st, k);
    SearchResult drop = find_plane_drop(ctx.world, reloc.search, ref_st.job.net, pin_from);
    ctx.report.opened += drop.opened;
    if (!drop.path) {
        reloc.search.narrowest = true;
        drop = find_plane_drop(ctx.world, reloc.search, ref_st.job.net, pin_from);
        ctx.report.opened += drop.opened;
    }
    if (drop.path) return drop.path;
    if (k < ref_st.amps.size() && ref_st.amps[k] > 0.0) return std::nullopt;
    const std::vector<std::size_t> tree = build_plane_lean_tree(ctx.world, ref_st, k);
    if (tree.empty()) return std::nullopt;
    reloc.search.narrowest = false;
    SearchResult lean = find_path(ctx.world, reloc.search, ref_st.job.net, pin_from, tree);
    ctx.report.opened += lean.opened;
    if (!lean.path) {
        reloc.search.narrowest = true;
        lean = find_path(ctx.world, reloc.search, ref_st.job.net, pin_from, tree);
        ctx.report.opened += lean.opened;
    }
    if (!lean.path) return std::nullopt;
    leaning = true;
    return lean.path;
}

bool relocate_lifted_ref_terms(DriverContext& ctx, RunSetup& reloc, State& ref_st, std::size_t ref_si,
                               const std::vector<std::size_t>& lifted_terms, std::vector<std::size_t>& scratch) {
    for (const std::size_t k : lifted_terms) {
        if (check_stopped(ctx)) return false;
        bool leaning = false;
        const std::optional<Path> way = try_find_ref_reloc_way(ctx, reloc, ref_st, ref_si, k, leaning);
        if (!way) return false;
        commit_negotiation_way(ctx, reloc, ref_st, *way, k, leaning);
        const bool valid_ids = k < ref_st.drops.size() && !ref_st.drops[k].empty() &&
                               std::all_of(ref_st.drops[k].begin(), ref_st.drops[k].end(), [&](std::size_t nid) {
                                   return nid >= ctx.fixed && ctx.world.present(nid);
                               });
        if (ref_st.done[k] == 0 || !valid_ids ||
            drop_has_any_conflict(ctx, ref_st.drops[k], ref_st.job.net, scratch))
            return false;
    }
    return true;
}

void relocate_single_ref_drop(DriverContext& ctx, const RunSetup& talks, const std::vector<char>& movable,
                              MovableRefDrops& ref_drops, std::size_t ref_si, std::size_t t,
                              std::vector<std::size_t>& scratch) {
    State& ref_st = ctx.states[ref_si];
    if (t >= ref_st.done.size() || ref_st.done[t] == 0 || t >= ref_st.drops.size() || ref_st.drops[t].empty()) return;
    if (std::any_of(ref_st.drops[t].begin(), ref_st.drops[t].end(),
                    [&](std::size_t id) { return ref_drops.firmed_items.count(id) != 0; }))
        return;
    if (!ref_drop_conflicts_with_movable(ctx, movable, ref_st.drops[t], scratch)) return;
    ++ref_drops.attempted;
    const std::vector<std::size_t> old_ids = ref_st.drops[t];
    const std::size_t mark = ctx.world.mark();
    const State before_state = ref_st;
    lift_drops(ctx.world, ref_st, old_ids);
    std::vector<std::size_t> lifted_terms{t};
    for (std::size_t k = 0; k < before_state.done.size() && k < ref_st.done.size(); ++k)
        if (k != t && before_state.done[k] != 0 && ref_st.done[k] == 0) lifted_terms.push_back(k);
    RunSetup reloc = talks;
    reloc.negotiate = false;
    reloc.allow_overlap = false;
    reloc.search.soft_from = 0;
    reloc.search.firm.clear();
    reloc.search.need_blockers = false;
    reloc.search.history = nullptr;
    reloc.search.budget = std::min(talks.search.budget, static_cast<std::size_t>(overlap_pf_clean_budget.value));
    const bool ok = relocate_lifted_ref_terms(ctx, reloc, ref_st, ref_si, lifted_terms, scratch);
    if (!ok || ref_st.outcome.joined < before_state.outcome.joined) {
        ctx.world.rollback(mark);
        ref_st = before_state;
        ctx.lanes_dirty = true;
        const std::size_t limit = static_cast<std::size_t>(overlap_pf_ref_fail_firm.value);
        bool promote = false;
        for (const std::size_t oid : old_ids)
            if (++ref_drops.ref_fail_counts[oid] >= limit) promote = true;
        if (promote) {
            for (const std::size_t oid : old_ids) {
                if (ref_drops.firmed_items.insert(oid).second) ref_drops.newly_firmed.push_back(oid);
            }
        }
        return;
    }
    for (const std::size_t k : lifted_terms)
        if (k < before_state.drops.size())
            for (const std::size_t oid : before_state.drops[k]) {
                ref_drops.items.erase(oid);
                ref_drops.ref_fail_counts.erase(oid);
            }
    for (const std::size_t k : lifted_terms)
        if (k < ref_st.drops.size())
            ref_drops.items.insert(ref_st.drops[k].begin(), ref_st.drops[k].end());
    refresh_lanes_for(ctx, ref_si);
    ++ref_drops.kept;
}

void relocate_conflicting_ref_drops(DriverContext& ctx, const RunSetup& talks, const std::vector<char>& movable,
                                    MovableRefDrops& ref_drops) {
    if (ref_drops.terms.empty()) return;
    std::vector<std::size_t> scratch;
    for (const auto& [ref_si, t] : ref_drops.terms) {
        if (check_stopped(ctx)) break;
        relocate_single_ref_drop(ctx, talks, movable, ref_drops, ref_si, t, scratch);
    }
}

bool signal_conflicts_with_ref_items(const DriverContext& ctx, const State& st,
                                     const std::unordered_set<std::size_t>& ref_items,
                                     std::vector<std::size_t>& scratch) {
    for (const std::size_t id : st.items) {
        if (id < ctx.fixed || !ctx.world.present(id)) continue;
        ctx.world.conflicts_into(ctx.world.item(id), scratch);
        for (const std::size_t cid : scratch) {
            if (cid < ctx.fixed || !ctx.world.present(cid)) continue;
            if (ref_items.count(cid) != 0) return true;
        }
    }
    return false;
}

struct ConflictGraph {
    std::vector<std::unordered_set<std::size_t>> adj;
    std::vector<std::size_t> ref_deg;
    std::vector<std::pair<std::size_t, std::size_t>> conflict_pairs;
    std::size_t edge_count = 0;
    std::size_t via_edges = 0;
    std::size_t ref_edges = 0;
    std::size_t net_count = 0;

    std::size_t total_deg(std::size_t u) const { return adj[u].size() + ref_deg[u]; }
};

void bump_conflict_pair(CongestionMap& hist, const Board& board, const Item& a, const Item& b,
                        float track_delta, float via_delta, float cap) {
    if (hist.columns == 0 || hist.rows == 0 || hist.layers == 0 || (track_delta <= 0 && via_delta <= 0)) return;
    const auto net_clr = [&](int net) -> Nm {
        if (net < 0 || static_cast<std::size_t>(net) >= board.nets.size())
            return board.rules.classes.empty() ? Nm{0} : board.rules.classes.front().clearance;
        return board.rules.classes[board.nets[static_cast<std::size_t>(net)].net_class].clearance;
    };
    Nm clr = std::max(net_clr(a.net), net_clr(b.net));
    if (a.drill > 0 && b.drill > 0) clr += board.rules.hole_clearance;
    const Nm margin = clr + hist.cell;
    const Box ba = layout::grown(a.shape.bound(), margin);
    const Box bb = layout::grown(b.shape.bound(), margin);
    const Nm x0 = std::max(ba.x0, bb.x0), x1 = std::min(ba.x1, bb.x1);
    const Nm y0 = std::max(ba.y0, bb.y0), y1 = std::min(ba.y1, bb.y1);
    if (x0 > x1 || y0 > y1) return;
    const auto to_cell = [](Nm v, Nm origin, Nm cell, std::size_t limit) -> std::size_t {
        if (v <= origin) return 0;
        const std::size_t idx = static_cast<std::size_t>((v - origin) / cell);
        return std::min(idx, limit - 1);
    };
    const std::size_t gx0 = to_cell(x0, hist.box.x0, hist.cell, hist.columns);
    const std::size_t gx1 = to_cell(x1, hist.box.x0, hist.cell, hist.columns);
    const std::size_t gy0 = to_cell(y0, hist.box.y0, hist.cell, hist.rows);
    const std::size_t gy1 = to_cell(y1, hist.box.y0, hist.cell, hist.rows);
    const std::size_t l0 = std::max(a.first, b.first);
    const std::size_t l1 = std::min({a.last, b.last, hist.layers - 1});
    if (l0 > l1) return;
    const bool hit_via = via_delta > 0 && (a.kind == ItemKind::via || b.kind == ItemKind::via);
    for (std::size_t gy = gy0; gy <= gy1; ++gy) {
        for (std::size_t gx = gx0; gx <= gx1; ++gx) {
            if (track_delta > 0) {
                for (std::size_t layer = l0; layer <= l1; ++layer) {
                    float& t = hist.track[(layer * hist.rows + gy) * hist.columns + gx];
                    t = std::min(cap, t + track_delta);
                }
            }
            if (hit_via) {
                float& v = hist.via[gy * hist.columns + gx];
                v = std::min(cap, v + via_delta);
            }
        }
    }
}

std::size_t count_net_movable_conflicts(const DriverContext& ctx, const std::vector<char>& movable,
                                        const std::unordered_set<std::size_t>& ref_items, std::size_t u) {
    const State& st = ctx.states[u];
    std::vector<std::size_t> scratch;
    std::unordered_set<std::size_t> neighbors;
    std::unordered_set<std::size_t> ref_hits;
    for (const std::size_t id : st.items) {
        if (id < ctx.fixed || !ctx.world.present(id)) continue;
        ctx.world.conflicts_into(ctx.world.item(id), scratch);
        for (const std::size_t cid : scratch) {
            if (cid < ctx.fixed || !ctx.world.present(cid)) continue;
            const int other_net = ctx.world.item(cid).net;
            if (other_net == st.job.net || other_net == no_net) continue;
            if (ref_items.count(cid) != 0) {
                ref_hits.insert(cid);
                continue;
            }
            const auto it = ctx.index_of.find(other_net);
            if (it != ctx.index_of.end() && it->second != u && movable[it->second]) neighbors.insert(it->second);
        }
    }
    return neighbors.size() + ref_hits.size();
}

ConflictGraph collect_movable_conflicts(const DriverContext& ctx, const std::vector<char>& movable,
                                        const std::unordered_set<std::size_t>& ref_items) {
    ConflictGraph g;
    g.adj.resize(ctx.states.size());
    g.ref_deg.assign(ctx.states.size(), 0);
    std::vector<std::size_t> scratch;
    std::set<std::pair<std::size_t, std::size_t>> pair_seen;
    std::set<std::pair<std::size_t, std::size_t>> via_pair_seen;
    for (std::size_t u = 0; u < ctx.states.size(); ++u) {
        if (!movable[u]) continue;
        const State& st = ctx.states[u];
        std::unordered_set<std::size_t> ref_hits_u;
        for (const std::size_t id : st.items) {
            if (id < ctx.fixed || !ctx.world.present(id)) continue;
            const Item& itm = ctx.world.item(id);
            ctx.world.conflicts_into(itm, scratch);
            for (const std::size_t cid : scratch) {
                if (cid < ctx.fixed || !ctx.world.present(cid)) continue;
                const Item& oth = ctx.world.item(cid);
                if (oth.net == st.job.net || oth.net == no_net) continue;
                if (ref_items.count(cid) != 0) {
                    if (ref_hits_u.insert(cid).second) {
                        ++g.ref_deg[u];
                        ++g.ref_edges;
                        ++g.edge_count;
                    }
                    const auto pkey = std::make_pair(std::min(id, cid), std::max(id, cid));
                    if (pair_seen.insert(pkey).second) g.conflict_pairs.push_back(pkey);
                    continue;
                }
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
                const auto pkey = std::make_pair(std::min(id, cid), std::max(id, cid));
                if (pair_seen.insert(pkey).second) g.conflict_pairs.push_back(pkey);
            }
        }
    }
    for (std::size_t u = 0; u < g.adj.size(); ++u)
        if (g.total_deg(u) > 0) ++g.net_count;
    return g;
}

void try_prelegal_clean_escape(DriverContext& ctx, const RunSetup& talks,
                               const std::vector<char>& movable, const CongestionMap* hist) {
    const ConflictGraph g = collect_movable_conflicts(ctx, movable, {});
    const std::size_t max_deg = static_cast<std::size_t>(overlap_pf_prelegal_max_deg.value);
    std::vector<std::size_t> cands;
    for (std::size_t u = 0; u < ctx.states.size(); ++u)
        if (movable[u] && g.adj[u].size() > 0 && g.adj[u].size() <= max_deg) cands.push_back(u);
    std::stable_sort(cands.begin(), cands.end(), [&](std::size_t a, std::size_t b) {
        if (g.adj[a].size() != g.adj[b].size()) return g.adj[a].size() < g.adj[b].size();
        return ctx.states[a].job.span < ctx.states[b].job.span;
    });
    RunSetup esc_short = talks;
    esc_short.negotiate = false;
    esc_short.allow_overlap = false;
    esc_short.search.soft_from = 0;
    esc_short.search.firm.clear();
    esc_short.search.need_blockers = false;
    esc_short.search.history = hist;
    esc_short.search.lattice_only = false;
    RunSetup esc_long = esc_short;
    esc_short.search.budget = std::min(talks.search.budget, static_cast<std::size_t>(overlap_pf_clean_budget.value));
    esc_long.search.budget = std::min(talks.search.budget, static_cast<std::size_t>(overlap_pf_clean_long_budget.value));
    for (const std::size_t u : cands) {
        if (check_stopped(ctx)) break;
        if (count_net_movable_conflicts(ctx, movable, {}, u) == 0) continue;
        const std::size_t mark = ctx.world.mark();
        const State before = ctx.states[u];
        lift(ctx.world, ctx.states[u]);
        ctx.lanes_dirty = true;
        const bool is_long = ctx.states[u].job.span > overlap_pf_long_span.value;
        route_with_lanes(ctx, is_long ? esc_long : esc_short, ctx.states[u], false);
        if (ctx.states[u].outcome.joined == ctx.states[u].outcome.links &&
            count_net_movable_conflicts(ctx, movable, {}, u) == 0)
            continue;
        ctx.world.rollback(mark);
        ctx.states[u] = before;
        ctx.lanes_dirty = true;
    }
}

std::vector<std::size_t> legalize_by_vertex_cover(DriverContext& ctx, const RunSetup& talks,
                                                  const std::vector<char>& movable, MovableRefDrops& ref_drops,
                                                  const CongestionMap* hist) {
    relocate_conflicting_ref_drops(ctx, talks, movable, ref_drops);
    std::vector<std::size_t> lifted;
    if (!ref_drops.items.empty()) {
        std::vector<std::size_t> scratch;
        for (std::size_t u = 0; u < ctx.states.size(); ++u) {
            if (!movable[u]) continue;
            if (!signal_conflicts_with_ref_items(ctx, ctx.states[u], ref_drops.items, scratch)) continue;
            lift(ctx.world, ctx.states[u]);
            ctx.lanes_dirty = true;
            lifted.push_back(u);
        }
    }
    try_prelegal_clean_escape(ctx, talks, movable, hist);
    ConflictGraph g = collect_movable_conflicts(ctx, movable, {});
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
            if (ctx.states[u].job.span < ctx.states[best].job.span) best = u;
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

std::size_t overlap_worker_count(const DriverContext&) {
    const std::size_t cap = std::min<std::size_t>(std::size_t{8}, static_cast<std::size_t>(overlap_pf_parallel_wave.value));
    const std::size_t allowed = active_perf_config().clamp_threads(cap);
    const std::size_t budget = active_thread_budget();
    const std::size_t effective = budget > 0 ? std::min(allowed, budget) : allowed;
    return std::clamp<std::size_t>(effective, std::size_t{1}, std::max<std::size_t>(std::size_t{1}, cap));
}

bool is_parallel_2pin_candidate(const DriverContext& ctx, const State& st) {
    if (st.job.terminals.size() != 2 || st.outcome.links != 1) return false;
    if (st.job.plane || st.coupled || st.kelvin_coupled || st.planned_rail || st.resumed) return false;
    if (std::any_of(st.amps.begin(), st.amps.end(), [](double a) { return a != 0.0; })) return false;
    if (std::any_of(st.taps.begin(), st.taps.end(), [](const std::vector<std::size_t>& t) { return !t.empty(); })) return false;
    if (std::any_of(st.held.begin(), st.held.end(), [](char h) { return h != 0; })) return false;
    if (std::any_of(st.paths.begin(), st.paths.end(), [](const State::Laid& l) { return l.coupled; })) return false;
    const std::vector<std::size_t> t0 = terminal_with_stubs(st, 0);
    const std::vector<std::size_t> t1 = terminal_with_stubs(st, 1);
    if (t0.empty() || t1.empty()) return false;
    auto all_live = [&](const std::vector<std::size_t>& ids) {
        return std::all_of(ids.begin(), ids.end(), [&](std::size_t id) { return ctx.world.present(id); });
    };
    return all_live(t0) && all_live(t1);
}

struct ParallelNetResult {
    SearchResult found;
    std::size_t opened = 0;
    bool used_clean = false;
};

struct SavedNet {
    std::size_t si = 0;
    State before;
    State lifted;
    std::map<std::size_t, Item> old_items;
    std::size_t old_conf = 0;
    std::size_t deg = 0;
    bool try_clean = false;
    bool is_long = false;
};

SavedNet snapshot_saved_net(const DriverContext& ctx, std::size_t si, std::size_t old_conf,
                            std::size_t deg, bool try_clean, bool is_long) {
    SavedNet s;
    s.si = si;
    s.before = ctx.states[si];
    s.old_conf = old_conf;
    s.deg = deg;
    s.try_clean = try_clean;
    s.is_long = is_long;
    auto keep_id = [&](std::size_t id) {
        if (id >= ctx.fixed && ctx.world.present(id)) s.old_items.emplace(id, ctx.world.item(id));
    };
    for (const std::size_t id : s.before.items) keep_id(id);
    for (const State::Laid& laid : s.before.paths) {
        for (const std::size_t id : laid.items) keep_id(id);
        for (const std::size_t id : laid.trunk_items) keep_id(id);
    }
    return s;
}

void restore_saved_net(DriverContext& ctx, const SavedNet& saved) {
    State& st = ctx.states[saved.si];
    if (!st.items.empty()) lift(ctx.world, st);
    st = saved.before;
    std::map<std::size_t, std::size_t> remap;
    for (const auto& [old_id, item] : saved.old_items) remap[old_id] = ctx.world.add(item);
    auto swap_ids = [&](std::vector<std::size_t>& ids) {
        for (std::size_t& id : ids) {
            const auto it = remap.find(id);
            if (it != remap.end()) id = it->second;
        }
    };
    swap_ids(st.items);
    for (State::Laid& laid : st.paths) {
        swap_ids(laid.items);
        swap_ids(laid.trunk_items);
    }
    ctx.lanes_dirty = true;
}

SearchResult seek_parallel_2pin(const World& world, SearchSetup wanted, int net,
                                const std::vector<std::size_t>& ends,
                                const std::vector<std::size_t>& goals, std::size_t& opened_out) {
    const std::size_t most = wanted.budget;
    bool back = true;
    for (std::size_t budget = static_cast<std::size_t>(constants::probe_budget.value);;
         budget *= static_cast<std::size_t>(constants::probe_growth.value), back = !back) {
        wanted.budget = std::min(budget, most);
        SearchResult res = back ? find_path(world, wanted, net, ends, goals)
                                : find_path(world, wanted, net, goals, ends);
        opened_out += res.opened;
        if (res.path || !res.exhausted || wanted.budget >= most) return res;
    }
}

bool commit_parallel_2pin(DriverContext& ctx, State& st, const Path& path,
                          const SearchSetup* overlap_guard) {
    const std::size_t add_mark = ctx.world.mark();
    std::vector<std::size_t> added;
    Refusal refusal;
    if (!commit(ctx.world, path, added, refusal, overlap_guard)) return false;
    if ((path.vias > 0 && !ctx.world.pour_holds(st.job.net)) ||
        !load_of(ctx.world, added, BranchCluster::growing, 0.0).sound) {
        ctx.world.rollback(add_mark);
        return false;
    }
    st.items = added;
    st.paths = {{added, path.length, path.vias}};
    st.outcome.joined = 1;
    st.outcome.length = path.length;
    st.outcome.vias = path.vias;
    return true;
}

Box expanded_2pin_box(const DriverContext& ctx, const State& st, Nm pad) {
    std::optional<Box> box;
    bound_items(ctx.world, terminal_with_stubs(st, 0), box);
    bound_items(ctx.world, terminal_with_stubs(st, 1), box);
    return box ? layout::grown(*box, pad) : Box{};
}

Box net_conflict_free_box(const DriverContext& ctx, const State& st, Nm pad) {
    Box out = expanded_2pin_box(ctx, st, pad);
    const Nm item_pad{1000000};
    for (const std::size_t id : st.items) {
        if (id < ctx.fixed || !ctx.world.present(id)) continue;
        const Box b = layout::grown(ctx.world.item(id).shape.bound(), item_pad);
        out.x0 = std::min(out.x0, b.x0);
        out.y0 = std::min(out.y0, b.y0);
        out.x1 = std::max(out.x1, b.x1);
        out.y1 = std::max(out.y1, b.y1);
    }
    return out;
}

void run_harvest_wave_parallel(DriverContext& ctx, const RunSetup& harvest,
                               const std::vector<std::size_t>& wave, std::size_t workers) {
    if (ctx.lanes_dirty) rebuild_active_lanes(ctx);
    struct HarvestJob {
        std::size_t si = 0;
        int net = no_net;
        std::vector<std::size_t> ends;
        std::vector<std::size_t> goals;
        SearchSetup search;
    };
    std::vector<HarvestJob> jobs;
    jobs.reserve(wave.size());
    for (const std::size_t si : wave) {
        const State& st = ctx.states[si];
        SearchSetup s = harvest.search;
        s.lanes = ctx.active_lanes;
        s.ignore_fixed_blockers = true;
        s.need_blockers = false;
        jobs.push_back({si, st.job.net, terminal_with_stubs(st, 0), terminal_with_stubs(st, 1), std::move(s)});
    }
    std::vector<ParallelNetResult> results(jobs.size());
    ctx.world.prepare_readonly();
    std::atomic<std::size_t> next_job{0};
    const std::size_t nthreads = std::min(workers, jobs.size());
    std::vector<std::thread> threads;
    threads.reserve(nthreads);
    for (std::size_t t = 0; t < nthreads; ++t) {
        threads.emplace_back([&] {
            for (;;) {
                const std::size_t j = next_job.fetch_add(1, std::memory_order_relaxed);
                if (j >= jobs.size()) break;
                results[j].found = seek_parallel_2pin(ctx.world, jobs[j].search, jobs[j].net,
                                                      jobs[j].ends, jobs[j].goals, results[j].opened);
            }
        });
    }
    for (std::thread& th : threads) th.join();
    for (std::size_t j = 0; j < jobs.size(); ++j) {
        ctx.report.opened += results[j].opened;
        State& st = ctx.states[jobs[j].si];
        const std::size_t mark = ctx.world.mark();
        const State before = st;
        const bool ok = results[j].found.path && commit_parallel_2pin(ctx, st, *results[j].found.path, nullptr);
        if (ok) {
            refresh_lanes_for(ctx, jobs[j].si);
            continue;
        }
        ctx.world.rollback(mark);
        st = before;
        route_with_lanes(ctx, harvest, st, false);
        if (st.outcome.joined < before.outcome.joined) {
            ctx.world.rollback(mark);
            st = before;
            ctx.lanes_dirty = true;
        }
    }
}

void run_harvest_serial_one(DriverContext& ctx, const RunSetup& harvest, std::size_t si) {
    const std::size_t mark = ctx.world.mark();
    const State before = ctx.states[si];
    route_with_lanes(ctx, harvest, ctx.states[si], false);
    if (ctx.states[si].outcome.joined < before.outcome.joined) {
        ctx.world.rollback(mark);
        ctx.states[si] = before;
        ctx.lanes_dirty = true;
    }
}

void run_harvest_pass(DriverContext& ctx, const RunSetup& harvest, std::vector<std::size_t>& opens,
                      std::size_t workers) {
    if (workers <= 1) {
        for (const std::size_t si : opens) {
            if (check_stopped(ctx)) break;
            run_harvest_serial_one(ctx, harvest, si);
        }
        return;
    }
    const Nm pad = harvest.search.margin * Nm{3};
    const std::size_t max_batch = std::max<std::size_t>(1, static_cast<std::size_t>(overlap_pf_parallel_batch_max.value));
    std::vector<char> used(opens.size(), 0);
    for (std::size_t i = 0; i < opens.size() && !check_stopped(ctx); ++i) {
        if (used[i]) continue;
        used[i] = 1;
        const std::size_t si = opens[i];
        if (!is_parallel_2pin_candidate(ctx, ctx.states[si])) {
            run_harvest_serial_one(ctx, harvest, si);
            continue;
        }
        std::vector<std::size_t> wave{si};
        std::vector<Box> wave_boxes{expanded_2pin_box(ctx, ctx.states[si], pad)};
        for (std::size_t k = i + 1; k < opens.size() && wave.size() < max_batch; ++k) {
            if (used[k] || !is_parallel_2pin_candidate(ctx, ctx.states[opens[k]])) continue;
            const Box bk = expanded_2pin_box(ctx, ctx.states[opens[k]], pad);
            if (std::any_of(wave_boxes.begin(), wave_boxes.end(), [&](const Box& wb) { return layout::overlaps(wb, bk); }))
                continue;
            used[k] = 1;
            wave.push_back(opens[k]);
            wave_boxes.push_back(bk);
        }
        if (wave.size() == 1) run_harvest_serial_one(ctx, harvest, si);
        else run_harvest_wave_parallel(ctx, harvest, wave, workers);
    }
}

void run_clean_harvest(DriverContext& ctx, const RunSetup& talks, const std::vector<char>& movable,
                       const CongestionMap* hist) {
    RunSetup harvest = talks;
    harvest.negotiate = false;
    harvest.allow_overlap = false;
    harvest.search.soft_from = 0;
    harvest.search.firm.clear();
    harvest.search.need_blockers = false;
    harvest.search.lattice_only = false;
    harvest.search.budget = std::min(harvest.search.budget, static_cast<std::size_t>(overlap_pf_harvest_budget.value));
    const std::size_t workers = overlap_worker_count(ctx);
    auto collect_opens = [&](bool desc_span) {
        std::vector<std::size_t> opens;
        for (std::size_t si = 0; si < ctx.states.size(); ++si)
            if (movable[si] && open_state(ctx.states[si])) opens.push_back(si);
        std::stable_sort(opens.begin(), opens.end(), [&](std::size_t a, std::size_t b) {
            const std::size_t la = ctx.states[a].outcome.links - ctx.states[a].outcome.joined;
            const std::size_t lb = ctx.states[b].outcome.links - ctx.states[b].outcome.joined;
            if (la != lb) return la < lb;
            return desc_span ? (ctx.states[a].job.span > ctx.states[b].job.span)
                             : (ctx.states[a].job.span < ctx.states[b].job.span);
        });
        return opens;
    };
    harvest.search.history = hist;
    std::vector<std::size_t> pass1 = collect_opens(true);
    run_harvest_pass(ctx, harvest, pass1, workers);
    harvest.search.history = nullptr;
    std::vector<std::size_t> pass2 = collect_opens(false);
    run_harvest_pass(ctx, harvest, pass2, workers);
}

void route_overlap_state(DriverContext& ctx, const RunSetup& setup, std::size_t state_idx) {
    if (ctx.lanes_dirty) rebuild_active_lanes(ctx);
    RunSetup direct = setup;
    direct.search.lanes = vippo_guard_lanes_only(ctx.board, ctx.active_lanes);
    route_state(ctx.world, direct, ctx.states[state_idx], ctx.fixed, ctx.report.opened, false, false, &ctx.clear_dead, ctx.lanes_epoch);
    refresh_lanes_for(ctx, state_idx);
}

void route_overlap_serial_one(DriverContext& ctx, const OverlapSetups& setups,
                              const std::vector<char>& movable,
                              const std::unordered_set<std::size_t>& ref_items,
                              std::size_t si, std::size_t deg, bool lift_existing,
                              bool try_clean_first, bool cap_conflicts,
                              std::size_t& rerouted, std::size_t& wl_rollbacks) {
    const std::size_t clean_max_deg = static_cast<std::size_t>(overlap_pf_clean_max_deg.value);
    State& st = ctx.states[si];
    const bool is_long = st.job.span > overlap_pf_long_span.value;
    const RunSetup& ov_setup = is_long ? setups.ov_long : setups.ov;
    const RunSetup& clean_setup = is_long ? setups.clean_long : setups.clean;
    const std::size_t old_conf = (lift_existing && cap_conflicts) ? count_net_movable_conflicts(ctx, movable, ref_items, si) : 0;
    const std::size_t mark = ctx.world.mark();
    const State before = st;
    if (lift_existing && !st.items.empty()) {
        lift(ctx.world, st);
        ctx.lanes_dirty = true;
    }
    const std::size_t lift_mark = ctx.world.mark();
    const State lifted_st = st;
    bool kept_clean = false;
    if (try_clean_first && (cap_conflicts || deg <= clean_max_deg)) {
        route_overlap_state(ctx, clean_setup, si);
        if (st.outcome.joined >= before.outcome.joined && st.outcome.joined == st.outcome.links) {
            kept_clean = true;
            ++rerouted;
        } else {
            ctx.world.rollback(lift_mark);
            st = lifted_st;
            ctx.lanes_dirty = true;
        }
    }
    if (kept_clean) return;
    route_overlap_state(ctx, ov_setup, si);
    if (st.outcome.joined < before.outcome.joined && ov_setup.search.budget < setups.ov_full.search.budget) {
        ctx.world.rollback(lift_mark);
        st = lifted_st;
        ctx.lanes_dirty = true;
        route_overlap_state(ctx, setups.ov_full, si);
    }
    const std::size_t new_conf = (lift_existing && cap_conflicts) ? count_net_movable_conflicts(ctx, movable, ref_items, si) : 0;
    const bool worse_links = st.outcome.joined < before.outcome.joined;
    const bool worse_conf = lift_existing && cap_conflicts && st.outcome.joined == before.outcome.joined && new_conf > old_conf;
    if (worse_links || worse_conf) {
        ++wl_rollbacks;
        ctx.world.rollback(mark);
        st = before;
        ctx.lanes_dirty = true;
    } else {
        ++rerouted;
    }
}

struct OverlapJobItem {
    std::vector<std::size_t> ends, goals;
    int net = no_net;
    SearchSetup clean_s, ov_s, full_s;
};

std::vector<OverlapJobItem> prepare_parallel_overlap_jobs(
    DriverContext& ctx, const OverlapSetups& setups,
    const std::vector<char>& movable,
    const std::unordered_set<std::size_t>& ref_items,
    const std::vector<std::size_t>& chunk, const ConflictGraph* graph,
    bool lift_existing, bool try_clean_first, bool cap_conflicts,
    std::vector<SavedNet>& saved) {
    const std::size_t clean_max_deg = static_cast<std::size_t>(overlap_pf_clean_max_deg.value);
    saved.clear();
    saved.reserve(chunk.size());
    for (const std::size_t si : chunk) {
        const State& st = ctx.states[si];
        const std::size_t old_conf = (lift_existing && cap_conflicts) ? count_net_movable_conflicts(ctx, movable, ref_items, si) : 0;
        const std::size_t deg = graph ? graph->total_deg(si) : 0;
        saved.push_back(snapshot_saved_net(ctx, si, old_conf, deg, try_clean_first && (cap_conflicts || deg <= clean_max_deg),
                                           st.job.span > overlap_pf_long_span.value));
        if (lift_existing && !ctx.states[si].items.empty()) {
            lift(ctx.world, ctx.states[si]);
            ctx.lanes_dirty = true;
        }
        saved.back().lifted = ctx.states[si];
    }
    if (ctx.lanes_dirty) rebuild_active_lanes(ctx);
    const std::vector<Lane> vippo_lanes = vippo_guard_lanes_only(ctx.board, ctx.active_lanes);
    std::vector<OverlapJobItem> jobs(saved.size());
    for (std::size_t j = 0; j < saved.size(); ++j) {
        const State& st = ctx.states[saved[j].si];
        jobs[j].ends = terminal_with_stubs(st, 0);
        jobs[j].goals = terminal_with_stubs(st, 1);
        jobs[j].net = st.job.net;
        jobs[j].clean_s = (saved[j].is_long ? setups.clean_long : setups.clean).search;
        jobs[j].ov_s = (saved[j].is_long ? setups.ov_long : setups.ov).search;
        jobs[j].full_s = setups.ov_full.search;
        for (SearchSetup* s : {&jobs[j].clean_s, &jobs[j].ov_s, &jobs[j].full_s}) {
            s->lanes = vippo_lanes;
            s->ignore_fixed_blockers = true;
            s->need_blockers = false;
        }
    }
    return jobs;
}

std::vector<ParallelNetResult> solve_parallel_overlap_jobs(
    const DriverContext& ctx, const std::vector<SavedNet>& saved,
    const std::vector<OverlapJobItem>& jobs, std::size_t workers) {
    std::vector<ParallelNetResult> results(saved.size());
    ctx.world.prepare_readonly();
    std::atomic<std::size_t> next_job{0};
    const std::size_t nthreads = std::min(workers, saved.size());
    std::vector<std::thread> threads;
    threads.reserve(nthreads);
    for (std::size_t t = 0; t < nthreads; ++t) {
        threads.emplace_back([&] {
            for (;;) {
                const std::size_t j = next_job.fetch_add(1, std::memory_order_relaxed);
                if (j >= saved.size()) break;
                if (saved[j].try_clean) {
                    SearchResult clean_r = seek_parallel_2pin(ctx.world, jobs[j].clean_s, jobs[j].net, jobs[j].ends, jobs[j].goals, results[j].opened);
                    if (clean_r.path) {
                        results[j].found = std::move(clean_r);
                        results[j].used_clean = true;
                        continue;
                    }
                }
                SearchResult ov_r = seek_parallel_2pin(ctx.world, jobs[j].ov_s, jobs[j].net, jobs[j].ends, jobs[j].goals, results[j].opened);
                if (!ov_r.path && saved[j].before.outcome.joined > 0 && jobs[j].ov_s.budget < jobs[j].full_s.budget)
                    ov_r = seek_parallel_2pin(ctx.world, jobs[j].full_s, jobs[j].net, jobs[j].ends, jobs[j].goals, results[j].opened);
                results[j].found = std::move(ov_r);
            }
        });
    }
    for (std::thread& th : threads) th.join();
    return results;
}

void fallback_parallel_overlap_one(DriverContext& ctx, const OverlapSetups& setups,
                                   const SavedNet& entry, State& st) {
    st = entry.lifted;
    ctx.lanes_dirty = true;
    const RunSetup& ov_s = entry.is_long ? setups.ov_long : setups.ov;
    const RunSetup& clean_s = entry.is_long ? setups.clean_long : setups.clean;
    const std::size_t fmark = ctx.world.mark();
    const std::size_t si = entry.si;
    if (entry.try_clean) {
        route_overlap_state(ctx, clean_s, si);
        if (st.outcome.joined >= entry.before.outcome.joined && st.outcome.joined == st.outcome.links)
            return;
        ctx.world.rollback(fmark);
        st = entry.lifted;
        ctx.lanes_dirty = true;
    }
    route_overlap_state(ctx, ov_s, si);
    if (st.outcome.joined < entry.before.outcome.joined && ov_s.search.budget < setups.ov_full.search.budget) {
        ctx.world.rollback(fmark);
        st = entry.lifted;
        ctx.lanes_dirty = true;
        route_overlap_state(ctx, setups.ov_full, si);
    }
}

void commit_parallel_overlap_results(DriverContext& ctx, const OverlapSetups& setups,
                                     const std::vector<char>& movable,
                                     const std::unordered_set<std::size_t>& ref_items,
                                     const std::vector<SavedNet>& saved,
                                     const std::vector<OverlapJobItem>& jobs,
                                     const std::vector<ParallelNetResult>& results,
                                     bool lift_existing, bool cap_conflicts,
                                     std::size_t& rerouted, std::size_t& wl_rollbacks) {
    for (std::size_t j = 0; j < saved.size(); ++j) {
        ctx.report.opened += results[j].opened;
        const std::size_t si = saved[j].si;
        State& st = ctx.states[si];
        const SearchSetup* guard = results[j].used_clean ? nullptr : &jobs[j].ov_s;
        if (results[j].found.path && commit_parallel_2pin(ctx, st, *results[j].found.path, guard))
            refresh_lanes_for(ctx, si);
        else
            fallback_parallel_overlap_one(ctx, setups, saved[j], st);
        const std::size_t new_conf = (lift_existing && cap_conflicts) ? count_net_movable_conflicts(ctx, movable, ref_items, si) : 0;
        const bool worse_links = st.outcome.joined < saved[j].before.outcome.joined;
        const bool worse_conf = lift_existing && cap_conflicts && st.outcome.joined == saved[j].before.outcome.joined && new_conf > saved[j].old_conf;
        if (worse_links || worse_conf) {
            ++wl_rollbacks;
            restore_saved_net(ctx, saved[j]);
        } else {
            ++rerouted;
        }
    }
}

void run_parallel_overlap_chunk(DriverContext& ctx, const OverlapSetups& setups,
                                const std::vector<char>& movable,
                                const std::unordered_set<std::size_t>& ref_items,
                                const std::vector<std::size_t>& chunk,
                                const ConflictGraph* graph, bool lift_existing,
                                bool try_clean_first, bool cap_conflicts,
                                std::size_t workers,
                                std::size_t& rerouted, std::size_t& wl_rollbacks) {
    std::vector<SavedNet> saved;
    const std::vector<OverlapJobItem> jobs = prepare_parallel_overlap_jobs(
        ctx, setups, movable, ref_items, chunk, graph, lift_existing, try_clean_first, cap_conflicts, saved);
    const std::vector<ParallelNetResult> results = solve_parallel_overlap_jobs(ctx, saved, jobs, workers);
    commit_parallel_overlap_results(ctx, setups, movable, ref_items, saved, jobs, results,
                                    lift_existing, cap_conflicts, rerouted, wl_rollbacks);
}

void reroute_overlap_batch(DriverContext& ctx, const OverlapSetups& setups,
                           const std::vector<char>& movable,
                           const std::unordered_set<std::size_t>& ref_items,
                           const std::vector<std::size_t>& batch,
                           const ConflictGraph* graph, bool lift_existing, bool try_clean_first, bool cap_conflicts,
                           std::size_t& rerouted, std::size_t& wl_rollbacks) {
    const std::size_t workers = overlap_worker_count(ctx);
    const std::size_t max_batch = std::max<std::size_t>(1, static_cast<std::size_t>(overlap_pf_parallel_batch_max.value));
    const Nm pad = setups.ov.search.margin + Nm{1500000};
    std::vector<char> used(batch.size(), 0);
    std::vector<Box> boxes(batch.size());
    if (workers > 1) {
        for (std::size_t idx = 0; idx < batch.size(); ++idx)
            if (is_parallel_2pin_candidate(ctx, ctx.states[batch[idx]]))
                boxes[idx] = net_conflict_free_box(ctx, ctx.states[batch[idx]], pad);
    }
    for (std::size_t i = 0; i < batch.size() && !check_stopped(ctx); ++i) {
        if (used[i]) continue;
        used[i] = 1;
        const std::size_t si = batch[i];
        if (workers <= 1 || !is_parallel_2pin_candidate(ctx, ctx.states[si])) {
            route_overlap_serial_one(ctx, setups, movable, ref_items, si, graph ? graph->total_deg(si) : 0,
                                     lift_existing, try_clean_first, cap_conflicts, rerouted, wl_rollbacks);
            continue;
        }
        std::vector<std::size_t> wave{si};
        std::vector<Box> wave_boxes{boxes[i]};
        for (std::size_t k = i + 1; k < batch.size() && wave.size() < max_batch; ++k) {
            if (used[k] || !is_parallel_2pin_candidate(ctx, ctx.states[batch[k]])) continue;
            if (graph != nullptr && std::any_of(wave.begin(), wave.end(), [&](std::size_t prev) {
                    return graph->adj[prev].count(batch[k]) != 0;
                }))
                continue;
            if (std::any_of(wave_boxes.begin(), wave_boxes.end(), [&](const Box& wb) {
                    return layout::overlaps(wb, boxes[k]);
                }))
                continue;
            used[k] = 1;
            wave.push_back(batch[k]);
            wave_boxes.push_back(boxes[k]);
        }
        if (wave.size() == 1)
            route_overlap_serial_one(ctx, setups, movable, ref_items, si, graph ? graph->total_deg(si) : 0,
                                     lift_existing, try_clean_first, cap_conflicts, rerouted, wl_rollbacks);
        else
            run_parallel_overlap_chunk(ctx, setups, movable, ref_items, wave, graph,
                                       lift_existing, try_clean_first, cap_conflicts, workers, rerouted, wl_rollbacks);
    }
}

std::vector<std::size_t> update_overlap_tolls_and_batch(const DriverContext& ctx, const std::vector<char>& movable,
                                                      const ConflictGraph& g, CongestionMap& ov_hist,
                                                      std::vector<double>& ov_tolls, std::size_t iter,
                                                      const std::vector<char>* clean_anchor) {
    const float hist_bump = static_cast<float>(overlap_pf_hist_bump.value);
    const float via_hist_bump = static_cast<float>(overlap_pf_via_hist_bump.value);
    const float hist_cap = static_cast<float>(overlap_pf_hist_cap.value);
    for (const auto& [ida, idb] : g.conflict_pairs)
        if (ctx.world.present(ida) && ctx.world.present(idb))
            bump_conflict_pair(ov_hist, ctx.board, ctx.world.item(ida), ctx.world.item(idb), hist_bump, via_hist_bump, hist_cap);
    const double raw_pfac = overlap_pf_present_start.value * std::pow(overlap_pf_present_growth.value, static_cast<double>(iter));
    const double pfac = std::min(raw_pfac, overlap_pf_present_cap.value);
    for (std::size_t si = 0; si < ctx.states.size(); ++si) {
        const std::size_t n = static_cast<std::size_t>(ctx.states[si].job.net);
        if (n >= ov_tolls.size()) continue;
        if (ctx.board.references.count(ctx.states[si].job.net) != 0) {
            ov_tolls[n] = std::min(overlap_pf_present_cap.value * 2.5, pfac * overlap_pf_ref_toll_mult.value);
        } else {
            const double mult = pfac * (1.0 + overlap_pf_deg_weight.value * static_cast<double>(g.total_deg(si)));
            if (clean_anchor && si < clean_anchor->size() && (*clean_anchor)[si])
                ov_tolls[n] = std::min(overlap_pf_present_cap.value * 2.0, mult * overlap_pf_anchor_toll_mult.value);
            else
                ov_tolls[n] = std::min(overlap_pf_present_cap.value, mult);
        }
    }
    std::vector<std::size_t> batch;
    for (std::size_t si = 0; si < ctx.states.size(); ++si)
        if (movable[si] && (open_state(ctx.states[si]) || g.total_deg(si) > 0)) batch.push_back(si);
    std::stable_sort(batch.begin(), batch.end(), [&](std::size_t a, std::size_t b) {
        const bool oa = open_state(ctx.states[a]), ob = open_state(ctx.states[b]);
        if (oa != ob) return oa;
        if (g.total_deg(a) != g.total_deg(b)) return g.total_deg(a) > g.total_deg(b);
        return ctx.states[a].job.span < ctx.states[b].job.span;
    });
    return batch;
}

bool point_near_net_pad(const DriverContext& ctx, int net, Nm mx, Nm my, Nm radius) {
    const auto it = ctx.index_of.find(net);
    if (it == ctx.index_of.end()) return false;
    for (const auto& term : ctx.states[it->second].job.terminals) {
        for (const std::size_t pid : term.items) {
            if (!ctx.world.present(pid)) continue;
            const Box b = layout::grown(ctx.world.item(pid).shape.bound(), radius);
            if (mx >= b.x0 && mx <= b.x1 && my >= b.y0 && my <= b.y1) return true;
        }
    }
    return false;
}

std::string format_diag_layers(const DriverContext& ctx, const std::vector<std::size_t>& layer_cnt,
                               std::size_t via_via_cnt) {
    std::ostringstream oss;
    oss << "layer_rule=track_layer_or_via";
    for (std::size_t l = 0; l < ctx.board.rules.layers.size(); ++l) {
        const std::string& nm = ctx.board.rules.layers[l].name;
        if (l < layer_cnt.size() && layer_cnt[l] > 0) oss << " " << nm << "=" << layer_cnt[l];
    }
    oss << " via_via=" << via_via_cnt;
    return oss.str();
}

std::string format_diag_hotspots(const Box& outline, const std::array<std::size_t, 80>& bins) {
    std::vector<std::pair<std::size_t, std::size_t>> ranked;
    for (std::size_t i = 0; i < bins.size(); ++i)
        if (bins[i] > 0) ranked.emplace_back(bins[i], i);
    std::sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) {
        return a.first != b.first ? a.first > b.first : a.second < b.second;
    });
    const double w = static_cast<double>(std::max<Nm>(1, outline.x1 - outline.x0)) / 10.0;
    const double h = static_cast<double>(std::max<Nm>(1, outline.y1 - outline.y0)) / 8.0;
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(1);
    const std::size_t top = std::min<std::size_t>(8, ranked.size());
    for (std::size_t k = 0; k < top; ++k) {
        const std::size_t gx = ranked[k].second % 10;
        const std::size_t gy = ranked[k].second / 10;
        const double x0 = (static_cast<double>(outline.x0) + static_cast<double>(gx) * w) / 1e6;
        const double x1 = (static_cast<double>(outline.x0) + static_cast<double>(gx + 1) * w) / 1e6;
        const double y0 = (static_cast<double>(outline.y0) + static_cast<double>(gy) * h) / 1e6;
        const double y1 = (static_cast<double>(outline.y0) + static_cast<double>(gy + 1) * h) / 1e6;
        if (k > 0) oss << " ";
        oss << "[(" << x0 << ".." << x1 << "," << y0 << ".." << y1 << "):" << ranked[k].first << "]";
    }
    return oss.str();
}

std::string format_diag_nets(const DriverContext& ctx, const ConflictGraph& g) {
    std::size_t d1 = 0, d2 = 0, d3 = 0, d4 = 0;
    std::vector<std::size_t> active;
    for (std::size_t u = 0; u < ctx.states.size(); ++u) {
        const std::size_t d = g.total_deg(u);
        if (d == 0) continue;
        active.push_back(u);
        if (d == 1) ++d1;
        else if (d == 2) ++d2;
        else if (d == 3) ++d3;
        else ++d4;
    }
    std::sort(active.begin(), active.end(), [&](std::size_t a, std::size_t b) {
        const std::size_t da = g.total_deg(a), db = g.total_deg(b);
        return da != db ? da > db : ctx.states[a].job.span > ctx.states[b].job.span;
    });
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(1);
    oss << "hist d1=" << d1 << " d2=" << d2 << " d3=" << d3 << " d4+=" << d4 << " top:";
    const std::size_t top = std::min<std::size_t>(12, active.size());
    for (std::size_t k = 0; k < top; ++k) {
        const std::size_t u = active[k];
        const State& st = ctx.states[u];
        const std::string& nm = ctx.board.nets[static_cast<std::size_t>(st.job.net)].name;
        oss << " " << nm << "(" << g.total_deg(u) << "," << (static_cast<double>(st.job.span) / 1e6) << "mm,"
            << st.outcome.vias << "v)";
    }
    return oss.str();
}

void classify_diag_pair(const DriverContext& ctx, const Item& a, const Item& b,
                        std::size_t& tt, std::size_t& tv, std::size_t& vv,
                        std::size_t& collin, std::size_t& cross, std::size_t& near_pad,
                        std::vector<std::size_t>& layer_cnt, std::array<std::size_t, 80>& bins) {
    const bool av = a.kind == ItemKind::via, bv = b.kind == ItemKind::via;
    if (av && bv) ++vv;
    else if (av || bv) ++tv;
    else ++tt;
    if (!av && !bv && a.shape.core.size() >= 2 && b.shape.core.size() >= 2) {
        const double dx1 = static_cast<double>(a.shape.core.back().x - a.shape.core.front().x);
        const double dy1 = static_cast<double>(a.shape.core.back().y - a.shape.core.front().y);
        const double dx2 = static_cast<double>(b.shape.core.back().x - b.shape.core.front().x);
        const double dy2 = static_cast<double>(b.shape.core.back().y - b.shape.core.front().y);
        const double prod = std::hypot(dx1, dy1) * std::hypot(dx2, dy2);
        if (std::abs(dx1 * dy2 - dy1 * dx2) <= 0.1 * prod) ++collin;
        else ++cross;
    }
    if (!av && a.first < layer_cnt.size()) ++layer_cnt[a.first];
    else if (!bv && b.first < layer_cnt.size()) ++layer_cnt[b.first];
    const Box ba = a.shape.bound(), bb = b.shape.bound();
    const Nm mx = static_cast<Nm>((static_cast<double>(ba.x0 + ba.x1) + static_cast<double>(bb.x0 + bb.x1)) * 0.25);
    const Nm my = static_cast<Nm>((static_cast<double>(ba.y0 + ba.y1) + static_cast<double>(bb.y0 + bb.y1)) * 0.25);
    if (point_near_net_pad(ctx, a.net, mx, my, Nm{1000000}) ||
        point_near_net_pad(ctx, b.net, mx, my, Nm{1000000}))
        ++near_pad;
    const Box& out = ctx.board.outline;
    const double dw = static_cast<double>(std::max<Nm>(1, out.x1 - out.x0));
    const double dh = static_cast<double>(std::max<Nm>(1, out.y1 - out.y0));
    const std::size_t gx = static_cast<std::size_t>(std::clamp(static_cast<int>((static_cast<double>(mx - out.x0) * 10.0) / dw), 0, 9));
    const std::size_t gy = static_cast<std::size_t>(std::clamp(static_cast<int>((static_cast<double>(my - out.y0) * 8.0) / dh), 0, 7));
    ++bins[gy * 10 + gx];
}

void tell_conflict_summary(const DriverContext& ctx, const ConflictGraph& g,
                           std::size_t wave, const std::string& label) {
    std::size_t tt = 0, tv = 0, vv = 0, collin = 0, cross = 0, near_pad = 0;
    std::vector<std::size_t> layer_cnt(ctx.board.rules.layers.size(), 0);
    std::array<std::size_t, 80> bins{};
    for (const auto& [ida, idb] : g.conflict_pairs) {
        if (!ctx.world.present(ida) || !ctx.world.present(idb)) continue;
        classify_diag_pair(ctx, ctx.world.item(ida), ctx.world.item(idb),
                           tt, tv, vv, collin, cross, near_pad, layer_cnt, bins);
    }
    const std::string pfx = "cleanslate-PF diag w" + std::to_string(wave) + " " + label + " ";
    tell(ctx, pfx + "kinds: pairs " + std::to_string(g.conflict_pairs.size()) +
              " track-track " + std::to_string(tt) + " track-via " + std::to_string(tv) +
              " via-via " + std::to_string(vv) + " collinear_tracks " + std::to_string(collin) +
              " crossing_tracks " + std::to_string(cross) + " near_pad_1mm " + std::to_string(near_pad));
    tell(ctx, pfx + "layers: " + format_diag_layers(ctx, layer_cnt, vv));
    tell(ctx, pfx + "hotspots: " + format_diag_hotspots(ctx.board.outline, bins));
    tell(ctx, pfx + "nets: " + format_diag_nets(ctx, g));
}

void merge_newly_firmed_ref_items(OverlapSetups& setups, MovableRefDrops& ref_drops) {
    if (ref_drops.newly_firmed.empty()) return;
    for (RunSetup* s : {&setups.ov, &setups.ov_long, &setups.ov_full}) {
        s->search.firm.insert(s->search.firm.end(), ref_drops.newly_firmed.begin(), ref_drops.newly_firmed.end());
        sort_unique_ids(s->search.firm);
    }
    ref_drops.newly_firmed.clear();
}

bool run_cleanslate_iteration(DriverContext& ctx, const RunSetup& talks, OverlapSetups& setups,
                              const std::vector<char>& movable, MovableRefDrops& ref_drops,
                              CongestionMap& ov_hist, std::vector<double>& ov_tolls,
                              std::size_t wave, std::size_t iter, std::size_t max_iters,
                              std::size_t& best_edges, std::size_t& stall_iters,
                              std::size_t& total_rerouted, std::size_t& prev_wl_rb,
                              const std::vector<char>* clean_anchor) {
    relocate_conflicting_ref_drops(ctx, talks, movable, ref_drops);
    merge_newly_firmed_ref_items(setups, ref_drops);
    const ConflictGraph g = collect_movable_conflicts(ctx, movable, ref_drops.items);
    std::size_t open_mov = 0;
    for (std::size_t si = 0; si < ctx.states.size(); ++si)
        if (movable[si] && open_state(ctx.states[si])) ++open_mov;
    tell(ctx, "cleanslate-PF w" + std::to_string(wave) + " iter " + std::to_string(iter - 1) +
              ": joined " + std::to_string(joined_now(ctx)) +
              ", open " + std::to_string(open_mov) + ", conf_nets " + std::to_string(g.net_count) +
              ", edges " + std::to_string(g.edge_count) + " (via " + std::to_string(g.via_edges) +
              ", ref " + std::to_string(g.ref_edges) + ", firmed " + std::to_string(ref_drops.firmed_items.size()) +
              ", wl_rb " + std::to_string(prev_wl_rb) + ")");
    if (iter - 1 == 12) tell_conflict_summary(ctx, g, wave, "iter12");
    if (g.edge_count < best_edges) {
        best_edges = g.edge_count;
        stall_iters = 0;
    } else if (iter >= static_cast<std::size_t>(overlap_pf_plateau_min_iter.value)) {
        ++stall_iters;
    }
    if ((g.edge_count == 0 && open_mov == 0) || iter == max_iters ||
        stall_iters >= static_cast<std::size_t>(overlap_pf_plateau_iters.value))
        return false;
    const std::vector<std::size_t> batch = update_overlap_tolls_and_batch(ctx, movable, g, ov_hist, ov_tolls, iter, clean_anchor);
    const std::size_t polish = static_cast<std::size_t>(overlap_pf_polish_iters.value);
    const bool cap_conf = iter + polish >= max_iters;
    prev_wl_rb = 0;
    reroute_overlap_batch(ctx, setups, movable, ref_drops.items, batch, &g, true, true, cap_conf, total_rerouted, prev_wl_rb);
    return true;
}

RunSetup make_overlap_setup(const RunSetup& talks, std::size_t soft_from, std::vector<std::size_t> firm,
                            std::vector<double>* tolls, CongestionMap* hist, std::size_t budget_cap) {
    RunSetup setup = talks;
    setup.negotiate = true;
    setup.allow_overlap = true;
    setup.search.soft_from = soft_from;
    setup.search.firm = std::move(firm);
    setup.search.need_blockers = false;
    setup.search.lattice_only = true;
    setup.search.overlap_step_ratio = overlap_pf_step_toll_ratio.value;
    setup.search.overlap_hist_mult = overlap_pf_hist_present_mult.value;
    setup.search.budget = std::min(setup.search.budget, budget_cap);
    setup.search.tolls = tolls;
    setup.search.history = hist;
    return setup;
}

RunSetup make_clean_setup(const RunSetup& talks, CongestionMap* hist, std::size_t budget_cap) {
    RunSetup setup = talks;
    setup.negotiate = false;
    setup.allow_overlap = false;
    setup.search.soft_from = 0;
    setup.search.firm.clear();
    setup.search.need_blockers = false;
    setup.search.lattice_only = true;
    setup.search.history = hist;
    setup.search.budget = std::min(setup.search.budget, budget_cap);
    return setup;
}

void init_ov_tolls(const DriverContext& ctx, std::vector<double>& ov_tolls,
                   const std::vector<char>* clean_anchor = nullptr) {
    ov_tolls.assign(ctx.board.nets.size(), overlap_pf_present_start.value);
    for (std::size_t si = 0; si < ctx.states.size(); ++si) {
        const State& st = ctx.states[si];
        const std::size_t n = static_cast<std::size_t>(st.job.net);
        if (n >= ov_tolls.size()) continue;
        if (ctx.board.references.count(st.job.net) != 0)
            ov_tolls[n] = std::min(overlap_pf_present_cap.value * 2.5, overlap_pf_present_start.value * overlap_pf_ref_toll_mult.value);
        else if (clean_anchor && si < clean_anchor->size() && (*clean_anchor)[si])
            ov_tolls[n] = std::min(overlap_pf_present_cap.value * 2.0,
                                   overlap_pf_present_start.value * overlap_pf_anchor_toll_mult.value);
    }
}

OverlapSetups make_overlap_setups(const DriverContext& ctx, const RunSetup& talks,
                                  std::vector<std::size_t> base_firm,
                                  std::vector<double>* ov_tolls, CongestionMap* ov_hist) {
    const std::vector<std::size_t> firm_copy = base_firm;
    return {
        make_overlap_setup(talks, ctx.fixed, std::move(base_firm), ov_tolls, ov_hist, static_cast<std::size_t>(overlap_pf_budget.value)),
        make_overlap_setup(talks, ctx.fixed, firm_copy, ov_tolls, ov_hist, static_cast<std::size_t>(overlap_pf_long_budget.value)),
        make_overlap_setup(talks, ctx.fixed, firm_copy, ov_tolls, ov_hist, talks.search.budget),
        make_clean_setup(talks, ov_hist, static_cast<std::size_t>(overlap_pf_clean_budget.value)),
        make_clean_setup(talks, ov_hist, static_cast<std::size_t>(overlap_pf_clean_long_budget.value))};
}

bool run_residual_overlap_wave(DriverContext& ctx, const RunSetup& talks, const DriverSnapshot& base_snap,
                               std::size_t total_links, std::size_t wave,
                               CongestionMap& ov_hist, std::vector<double>& ov_tolls) {
    MovableRefDrops wave_refs = collect_movable_ref_drops(ctx);
    std::vector<char> wave_movable;
    std::vector<std::size_t> wave_firm;
    build_movable_and_firm(ctx, wave_movable, wave_refs, wave_firm);
    std::vector<char> clean_anchor(ctx.states.size(), 0);
    std::vector<std::size_t> open_only;
    for (std::size_t si = 0; si < ctx.states.size(); ++si) {
        if (!wave_movable[si]) continue;
        if (open_state(ctx.states[si])) open_only.push_back(si);
        else clean_anchor[si] = 1;
    }
    if (open_only.size() < static_cast<std::size_t>(overlap_pf_residual_min_open.value)) return false;
    const float decay = static_cast<float>(overlap_pf_wave_hist_decay.value);
    for (float& v : ov_hist.track) v *= decay;
    for (float& v : ov_hist.via) v *= decay;
    const DriverSnapshot wave_snap = DriverSnapshot::capture(ctx, false);
    init_ov_tolls(ctx, ov_tolls, &clean_anchor);
    OverlapSetups wave_setups = make_overlap_setups(ctx, talks, std::move(wave_firm), &ov_tolls, &ov_hist);
    std::stable_sort(open_only.begin(), open_only.end(), [&](std::size_t a, std::size_t b) {
        return ctx.states[a].job.span < ctx.states[b].job.span;
    });
    std::size_t wave_rerouted = 0;
    std::size_t prev_wl_rb = 0;
    reroute_overlap_batch(ctx, wave_setups, wave_movable, wave_refs.items, open_only, nullptr, false, true, false, wave_rerouted, prev_wl_rb);
    const std::size_t res_iters = static_cast<std::size_t>(overlap_pf_residual_iters.value);
    std::size_t best_edges = std::numeric_limits<std::size_t>::max();
    std::size_t stall_iters = 0;
    for (std::size_t iter = 1; iter <= res_iters && !check_stopped(ctx); ++iter)
        if (!run_cleanslate_iteration(ctx, talks, wave_setups, wave_movable, wave_refs, ov_hist, ov_tolls, wave, iter, res_iters, best_edges, stall_iters, wave_rerouted, prev_wl_rb, &clean_anchor))
            break;
    const ConflictGraph pre_legal_g = collect_movable_conflicts(ctx, wave_movable, wave_refs.items);
    if (!pre_legal_g.conflict_pairs.empty()) tell_conflict_summary(ctx, pre_legal_g, wave, "prelegal");
    const std::vector<std::size_t> lifted = legalize_by_vertex_cover(ctx, talks, wave_movable, wave_refs, &ov_hist);
    const std::size_t after_legal = joined_now(ctx);
    run_clean_harvest(ctx, talks, wave_movable, &ov_hist);
    const std::size_t now_w = joined_now(ctx);
    const std::pair<std::size_t, std::size_t> found_w = now_w > wave_snap.had ? faults_now(ctx) : wave_snap.faults;
    const std::string tag = "cleanslate-PF w" + std::to_string(wave);
    if (now_w > wave_snap.had && found_w.first <= base_snap.faults.first && (now_w < total_links || found_w.second <= base_snap.faults.second)) {
        ctx.known_faults = found_w;
        ctx.report.ripped += wave_rerouted;
        tell(ctx, tag + " KEPT: joined " + std::to_string(now_w) + " against " + std::to_string(wave_snap.had) +
                  " (lifted " + std::to_string(lifted.size()) + ", post-legal " + std::to_string(after_legal) +
                  ", faults " + std::to_string(found_w.second) + ", ref_reloc " +
                  std::to_string(wave_refs.kept) + "/" + std::to_string(wave_refs.attempted) + ")");
        return (now_w - wave_snap.had) >= static_cast<std::size_t>(overlap_pf_residual_min_gain.value);
    }
    tell(ctx, tag + " rolled back: joined " + std::to_string(now_w) + " against " + std::to_string(wave_snap.had) +
              " (lifted " + std::to_string(lifted.size()) + ", post-legal " + std::to_string(after_legal) +
              ", hard " + std::to_string(found_w.first) + ", ref_reloc " +
              std::to_string(wave_refs.kept) + "/" + std::to_string(wave_refs.attempted) + ")");
    wave_snap.restore(ctx, false);
    return false;
}

}

bool run_overlap_pathfinder_wave(DriverContext& ctx, NegotiationState& neg, const RunSetup& talks) {
    const bool residual_only = ctx.loaded_ckpt && ctx.loaded_ckpt->has_congestion && ctx.stated.reopen_negotiate;
    MovableRefDrops ref_drops = collect_movable_ref_drops(ctx);
    std::vector<char> movable;
    std::vector<std::size_t> base_firm;
    build_movable_and_firm(ctx, movable, ref_drops, base_firm);
    std::size_t open_mov_start = 0;
    std::vector<std::size_t> all_movable;
    for (std::size_t si = 0; si < ctx.states.size(); ++si) {
        if (!movable[si]) continue;
        all_movable.push_back(si);
        if (open_state(ctx.states[si])) ++open_mov_start;
    }
    const std::size_t min_open = static_cast<std::size_t>(
        residual_only ? overlap_pf_residual_min_open.value : overlap_pf_min_open_nets.value);
    if (open_mov_start < min_open) return false;
    const DriverSnapshot snap = DriverSnapshot::capture(ctx, false);
    const std::size_t total_links = links_now(ctx);
    CongestionMap ov_hist(ctx.board, ctx.setup.search.pitch);
    std::vector<double> ov_tolls;
    const std::size_t max_waves = static_cast<std::size_t>(overlap_pf_max_waves.value);
    if (residual_only) {
        for (std::size_t wave = 2; wave <= max_waves && !check_stopped(ctx); ++wave)
            if (!run_residual_overlap_wave(ctx, talks, snap, total_links, wave, ov_hist, ov_tolls))
                break;
        if (joined_now(ctx) > snap.had) {
            neg.settled_fail.clear();
            return true;
        }
        return false;
    }
    for (const std::size_t si : all_movable)
        if (!ctx.states[si].items.empty()) lift(ctx.world, ctx.states[si]);
    ctx.lanes_dirty = true;
    init_ov_tolls(ctx, ov_tolls);
    OverlapSetups setups = make_overlap_setups(ctx, talks, std::move(base_firm), &ov_tolls, &ov_hist);
    std::stable_sort(all_movable.begin(), all_movable.end(), [&](std::size_t a, std::size_t b) {
        return ctx.states[a].job.span < ctx.states[b].job.span;
    });
    std::size_t total_rerouted = 0;
    std::size_t prev_wl_rb = 0;
    reroute_overlap_batch(ctx, setups, movable, ref_drops.items, all_movable, nullptr, false, false, false, total_rerouted, prev_wl_rb);
    const std::size_t max_iters = static_cast<std::size_t>(overlap_pf_max_iters.value);
    std::size_t best_edges = std::numeric_limits<std::size_t>::max();
    std::size_t stall_iters = 0;
    for (std::size_t iter = 1; iter <= max_iters && !check_stopped(ctx); ++iter)
        if (!run_cleanslate_iteration(ctx, talks, setups, movable, ref_drops, ov_hist, ov_tolls, 1, iter, max_iters, best_edges, stall_iters, total_rerouted, prev_wl_rb, nullptr))
            break;
    const ConflictGraph pre_legal_g = collect_movable_conflicts(ctx, movable, ref_drops.items);
    if (!pre_legal_g.conflict_pairs.empty()) tell_conflict_summary(ctx, pre_legal_g, 1, "prelegal");
    const std::vector<std::size_t> lifted = legalize_by_vertex_cover(ctx, talks, movable, ref_drops, &ov_hist);
    const std::size_t after_legal = joined_now(ctx);
    run_clean_harvest(ctx, talks, movable, &ov_hist);
    const std::size_t now = joined_now(ctx);
    const std::pair<std::size_t, std::size_t> found = now > snap.had ? faults_now(ctx) : snap.faults;
    if (!(now > snap.had && found.first <= snap.faults.first && (now < total_links || found.second <= snap.faults.second))) {
        tell(ctx, "cleanslate-PF w1 rolled back: joined " + std::to_string(now) + " against " + std::to_string(snap.had) +
                  " (lifted " + std::to_string(lifted.size()) + ", post-legal " + std::to_string(after_legal) +
                  ", hard " + std::to_string(found.first) + ", ref_reloc " +
                  std::to_string(ref_drops.kept) + "/" + std::to_string(ref_drops.attempted) + ")");
        snap.restore(ctx, false);
        return false;
    }
    ctx.known_faults = found;
    ctx.report.ripped += total_rerouted;
    neg.settled_fail.clear();
    tell(ctx, "cleanslate-PF w1 KEPT: joined " + std::to_string(now) + " against " + std::to_string(snap.had) +
              " (lifted " + std::to_string(lifted.size()) + ", post-legal " + std::to_string(after_legal) +
              ", faults " + std::to_string(found.second) + ", ref_reloc " +
              std::to_string(ref_drops.kept) + "/" + std::to_string(ref_drops.attempted) + ")");
    for (std::size_t wave = 2; wave <= max_waves && !check_stopped(ctx); ++wave)
        if (!run_residual_overlap_wave(ctx, talks, snap, total_links, wave, ov_hist, ov_tolls))
            break;
    return true;
}

}
