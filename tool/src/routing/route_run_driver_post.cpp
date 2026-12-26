#include "route_run_driver_internal.hpp"

#include <algorithm>
#include <iomanip>
#include <set>
#include <sstream>

namespace schgen::route::run_detail {

std::size_t stitch_decap_gnd_returns(World& world, const std::vector<State>& states);

using CleanupPassFn = std::size_t (*)(World&, std::vector<State>&, const std::vector<char>*, std::vector<char>*);

struct CleanupTotals {
    std::size_t snapped = 0, pruned = 0, butt = 0, split = 0, healed = 0;
};

static std::size_t bisect_guarded_pass(DriverContext& ctx, CleanupPassFn pass_fn, const std::vector<std::size_t>& indices,
                                       std::pair<std::size_t, std::size_t>& guarded_faults, std::vector<char>* out_changed) {
    if (indices.empty()) return 0;
    const std::size_t mark = ctx.world.mark();
    std::vector<State> saved_subset;
    saved_subset.reserve(indices.size());
    std::vector<char> mask(ctx.states.size(), 0);
    for (const std::size_t idx : indices) {
        saved_subset.push_back(ctx.states[idx]);
        mask[idx] = 1;
    }
    std::vector<char> local_changed(ctx.states.size(), 0);
    const std::size_t count = pass_fn(ctx.world, ctx.states, &mask, &local_changed);
    std::vector<std::size_t> dirty_indices;
    for (const std::size_t idx : indices)
        if (local_changed[idx]) dirty_indices.push_back(idx);
    if (count == 0 && dirty_indices.empty()) return 0;
    const std::pair<std::size_t, std::size_t> after = faults_now(ctx);
    if (after.first <= guarded_faults.first && after.second <= guarded_faults.second) {
        guarded_faults = after;
        if (out_changed)
            for (const std::size_t idx : dirty_indices) (*out_changed)[idx] = 1;
        return count;
    }
    ctx.world.rollback(mark);
    for (std::size_t pos = 0; pos < indices.size(); ++pos) ctx.states[indices[pos]] = saved_subset[pos];
    const std::vector<std::size_t>& split_src = !dirty_indices.empty() ? dirty_indices : indices;
    if (split_src.size() <= 1) return 0;
    const std::size_t mid = split_src.size() / 2;
    const std::vector<std::size_t> left(split_src.begin(), split_src.begin() + static_cast<std::ptrdiff_t>(mid));
    const std::vector<std::size_t> right(split_src.begin() + static_cast<std::ptrdiff_t>(mid), split_src.end());
    return bisect_guarded_pass(ctx, pass_fn, left, guarded_faults, out_changed) +
           bisect_guarded_pass(ctx, pass_fn, right, guarded_faults, out_changed);
}

static std::size_t run_guarded_pass(DriverContext& ctx, CleanupPassFn pass_fn, const std::vector<char>* in_filter,
                                    std::vector<char>* out_changed, std::pair<std::size_t, std::size_t>* guarded_faults) {
    if (!guarded_faults) return pass_fn(ctx.world, ctx.states, in_filter, out_changed);
    std::vector<std::size_t> initial_indices;
    initial_indices.reserve(ctx.states.size());
    for (std::size_t i = 0; i < ctx.states.size(); ++i)
        if (!in_filter || (*in_filter)[i]) initial_indices.push_back(i);
    if (initial_indices.empty()) return 0;
    return bisect_guarded_pass(ctx, pass_fn, initial_indices, *guarded_faults, out_changed);
}

static void merge_dirty_masks(const std::vector<char>& a, const std::vector<char>& b, std::vector<char>& out) {
    for (std::size_t i = 0; i < out.size(); ++i) out[i] = (a[i] || b[i]) ? 1 : 0;
}

static void run_cleanup_post_passes(DriverContext& ctx, CleanupTotals& totals, std::pair<std::size_t, std::size_t>* guarded_faults) {
    const std::size_t n = ctx.states.size();
    std::vector<char> dedup_dirty(n, 0);
    totals.healed += run_guarded_pass(ctx, final_dedup_and_merge, nullptr, &dedup_dirty, guarded_faults);
    if (std::any_of(dedup_dirty.begin(), dedup_dirty.end(), [](char c) { return c != 0; }))
        totals.pruned += run_guarded_pass(ctx, prune_dangling, &dedup_dirty, nullptr, guarded_faults);
    std::vector<char> micron_dirty(n, 0);
    const std::size_t contracted = run_guarded_pass(ctx, contract_sub_micron, nullptr, &micron_dirty, guarded_faults);
    if (contracted > 0) {
        totals.healed += contracted;
        totals.healed += run_guarded_pass(ctx, final_dedup_and_merge, &micron_dirty, &micron_dirty, guarded_faults);
        totals.pruned += run_guarded_pass(ctx, prune_dangling, &micron_dirty, &micron_dirty, guarded_faults);
    }
    std::vector<char> post_dirty(n, 0);
    merge_dirty_masks(dedup_dirty, micron_dirty, post_dirty);
    if (std::any_of(post_dirty.begin(), post_dirty.end(), [](char c) { return c != 0; })) {
        std::vector<char> post_heal_dirty(n, 0);
        const std::size_t post_h = run_guarded_pass(ctx, heal_acute_bends, &post_dirty, &post_heal_dirty, guarded_faults);
        if (post_h > 0) {
            totals.healed += post_h;
            totals.pruned += run_guarded_pass(ctx, prune_dangling, &post_heal_dirty, &post_heal_dirty, guarded_faults);
            totals.healed += run_guarded_pass(ctx, final_dedup_and_merge, &post_heal_dirty, nullptr, guarded_faults);
        }
    }
    std::vector<char> weld_dirty(n, 0);
    std::size_t w_post = run_guarded_pass(ctx, weld_micro_stubs_and_pad_grazes, nullptr, &weld_dirty, guarded_faults);
    if (ctx.stated.only.empty()) {
        std::vector<char> tip_dirty(n, 0);
        const std::size_t tip_closed = run_guarded_pass(ctx, snap_open_tip_butt_joints, nullptr, &tip_dirty, guarded_faults);
        if (tip_closed > 0) {
            totals.butt += tip_closed;
            w_post += tip_closed;
            merge_dirty_masks(weld_dirty, tip_dirty, weld_dirty);
        }
    }
    if (w_post > 0) {
        totals.snapped += w_post;
        totals.split += run_guarded_pass(ctx, split_t_junctions, &weld_dirty, &weld_dirty, guarded_faults);
        totals.healed += run_guarded_pass(ctx, heal_acute_bends, &weld_dirty, &weld_dirty, guarded_faults);
        totals.healed += run_guarded_pass(ctx, final_dedup_and_merge, &weld_dirty, &weld_dirty, guarded_faults);
        totals.pruned += run_guarded_pass(ctx, prune_dangling, &weld_dirty, nullptr, guarded_faults);
    }
    std::vector<char> end_dirty(n, 0);
    const std::size_t end_c = run_guarded_pass(ctx, contract_sub_micron, nullptr, &end_dirty, guarded_faults);
    totals.healed += end_c;
    totals.healed += run_guarded_pass(ctx, final_dedup_and_merge, end_c > 0 ? &end_dirty : nullptr, &end_dirty, guarded_faults);
    if (std::any_of(end_dirty.begin(), end_dirty.end(), [](char c) { return c != 0; })) {
        std::vector<char> end_heal_dirty(n, 0);
        const std::size_t end_h = run_guarded_pass(ctx, heal_acute_bends, &end_dirty, &end_heal_dirty, guarded_faults);
        if (end_h > 0) {
            totals.healed += end_h;
            merge_dirty_masks(end_dirty, end_heal_dirty, end_dirty);
            totals.healed += run_guarded_pass(ctx, final_dedup_and_merge, &end_heal_dirty, &end_dirty, guarded_faults);
        }
        totals.pruned += run_guarded_pass(ctx, prune_dangling, &end_dirty, nullptr, guarded_faults);
    }
}

void run_cleanup_passes(DriverContext& ctx, bool verbose, std::pair<std::size_t, std::size_t>* guarded_faults) {
    CleanupTotals totals;
    const std::size_t max_cleanup = static_cast<std::size_t>(constants::cleanup_passes.value);
    std::vector<char> dirty(ctx.states.size(), 1);
    for (std::size_t pass = 0; pass < max_cleanup; ++pass) {
        std::vector<char> next_dirty(ctx.states.size(), 0);
        std::vector<char> active_dirty(ctx.states.size(), 0);
        const std::size_t s = run_guarded_pass(ctx, snap_via_centers, &dirty, &next_dirty, guarded_faults);
        merge_dirty_masks(dirty, next_dirty, active_dirty);
        const std::size_t p = run_guarded_pass(ctx, prune_dangling, &active_dirty, &next_dirty, guarded_faults);
        merge_dirty_masks(dirty, next_dirty, active_dirty);
        const std::size_t b = run_guarded_pass(ctx, snap_butt_joints, &active_dirty, &next_dirty, guarded_faults);
        merge_dirty_masks(dirty, next_dirty, active_dirty);
        const std::size_t w_in = run_guarded_pass(ctx, weld_micro_stubs_and_pad_grazes, &active_dirty, &next_dirty, guarded_faults);
        merge_dirty_masks(dirty, next_dirty, active_dirty);
        const std::size_t t = run_guarded_pass(ctx, split_t_junctions, &active_dirty, &next_dirty, guarded_faults);
        merge_dirty_masks(dirty, next_dirty, active_dirty);
        const std::size_t h = run_guarded_pass(ctx, heal_acute_bends, &active_dirty, &next_dirty, guarded_faults);
        const std::size_t p2 = h > 0 ? run_guarded_pass(ctx, prune_dangling, &next_dirty, &next_dirty, guarded_faults) : 0;
        totals.snapped += s + w_in;
        totals.pruned += p + p2;
        totals.butt += b;
        totals.split += t;
        totals.healed += h;
        if (s + w_in + p + b + t + h + p2 == 0) break;
        dirty = std::move(next_dirty);
    }
    run_cleanup_post_passes(ctx, totals, guarded_faults);
    if (verbose) {
        if (totals.snapped > 0) tell(ctx, "snapped " + std::to_string(totals.snapped) + " track endpoints to via centers");
        if (totals.pruned > 0) tell(ctx, "pruned " + std::to_string(totals.pruned) + " dangling stubs and vias");
        if (totals.butt > 0) tell(ctx, "closed " + std::to_string(totals.butt) + " off-grid butt joints");
        if (totals.split > 0) tell(ctx, "split " + std::to_string(totals.split) + " T-junctions and crossings");
        if (totals.healed > 0) tell(ctx, "healed " + std::to_string(totals.healed) + " acute bends and collinear segments");
    }
}

static void run_tidy_stage(DriverContext& ctx) {
    RunSetup exact = ctx.setup;
    exact.search.greed = constants::tidy_greed.value;
    auto weight = [&](const NetOutcome& outcome) {
        return outcome.length + static_cast<double>(outcome.vias) * static_cast<double>(ctx.setup.search.via);
    };
    const bool tidying = ctx.setup.tidy && joined_now(ctx) == links_now(ctx);
    for (std::size_t round = 0; tidying && round < static_cast<std::size_t>(constants::tidy_rounds.value); ++round) {
        const std::size_t tidy_mark = ctx.world.mark();
        const std::vector<State> tidy_states = ctx.states;
        const std::pair<std::size_t, std::size_t> tidy_faults = faults_at_start(ctx);
        const double saved_before = ctx.report.tidy_saved;
        std::size_t better = 0;
        for (State& state : ctx.states) {
            const bool has_coupled = std::any_of(state.paths.begin(), state.paths.end(), [](const State::Laid& laid) { return laid.coupled; });
            if (state.job.plane || state.coupled || state.kelvin_coupled || has_coupled ||
                (state.resumed && !ctx.setup.tidy_resumed) || state.outcome.joined != state.outcome.links || state.items.empty())
                continue;
            const std::size_t mark = ctx.world.mark();
            const State before = state;
            lift(ctx.world, state);
            ctx.lanes_dirty = true;
            route_with_lanes(ctx, exact, state, false);
            if (state.outcome.joined == before.outcome.joined && weight(state.outcome) < weight(before.outcome)) {
                ctx.report.tidy_saved += weight(before.outcome) - weight(state.outcome);
                ++better;
                continue;
            }
            ctx.world.rollback(mark);
            state = before;
            ctx.lanes_dirty = true;
        }
        if (better > 0) {
            const std::pair<std::size_t, std::size_t> after_faults = faults_now(ctx);
            if (after_faults.first > tidy_faults.first || after_faults.second > tidy_faults.second) {
                ctx.world.rollback(tidy_mark);
                ctx.states = tidy_states;
                ctx.lanes_dirty = true;
                ctx.report.tidy_saved = saved_before;
                ctx.known_faults = tidy_faults;
                tell(ctx, "tidy round " + std::to_string(round + 1) + " rolled back: faults " +
                          std::to_string(after_faults.second) + " against " + std::to_string(tidy_faults.second));
                break;
            }
            ctx.known_faults = after_faults;
        }
        ctx.report.tidied += better;
        tell(ctx, "tidy round " + std::to_string(round + 1) + ": " + std::to_string(better) +
                  " nets made shorter, lattice points " + std::to_string(ctx.report.opened));
        if (better == 0) break;
    }
    record_stage(ctx, "tidy", joined_now(ctx));
}

static void run_bus_match_stage(DriverContext& ctx) {
    if (ctx.board.bus_matches.empty() || joined_now(ctx) != links_now(ctx)) return;
    const std::size_t bus_mark = ctx.world.mark();
    const std::vector<State> bus_states = ctx.states;
    const std::pair<std::size_t, std::size_t> bus_faults = faults_at_start(ctx);
    const std::size_t before_world_size = ctx.world.size();
    const MeanderReport matched = match_buses(ctx.world);
    bool rolled_back = false;
    if (matched.waves > 0) {
        const std::pair<std::size_t, std::size_t> after_faults = faults_now(ctx);
        if (after_faults.first > bus_faults.first || after_faults.second > bus_faults.second) {
            ctx.world.rollback(bus_mark);
            ctx.states = bus_states;
            ctx.known_faults = bus_faults;
            rolled_back = true;
            tell(ctx, "bus length matching rolled back: faults " + std::to_string(after_faults.second) +
                      " against " + std::to_string(bus_faults.second));
        } else {
            ctx.known_faults = after_faults;
            std::map<int, std::vector<std::size_t>> added_by_net;
            for (std::size_t id = before_world_size; id < ctx.world.size(); ++id)
                if (ctx.world.present(id) && ctx.world.item(id).net != no_net) added_by_net[ctx.world.item(id).net].push_back(id);
            for (State& state : ctx.states) {
                const auto added_it = added_by_net.find(state.job.net);
                const bool touched = added_it != added_by_net.end() ||
                                     std::any_of(state.items.begin(), state.items.end(), [&](std::size_t id) {
                                         return matched.replaced.count(id) != 0 || !ctx.world.present(id);
                                     });
                if (!touched) continue;
                NetAudit audit(ctx.world, state);
                std::set<std::size_t> gone;
                for (const std::size_t id : state.items)
                    if (!ctx.world.present(id) && matched.replaced.count(id) == 0) gone.insert(id);
                const std::vector<std::size_t> extra = added_it != added_by_net.end() ? added_it->second : std::vector<std::size_t>{};
                audit.finish(matched.replaced, gone, extra);
            }
        }
    }
    ctx.report.bus_groups = matched.groups;
    ctx.report.meander_waves = rolled_back ? 0 : matched.waves;
    ctx.report.meander_length = rolled_back ? 0 : matched.added_length;
    ctx.report.matched_bus_groups = 0;
    for (const BusGroupSkew& group : matched.group_skews) {
        const double skew_now = rolled_back ? group.skew_before : group.skew_after;
        const std::size_t waves_now = rolled_back ? 0 : group.waves;
        const bool ok_now = skew_now <= static_cast<double>(group.tolerance);
        if (ok_now) ++ctx.report.matched_bus_groups;
        std::ostringstream row;
        row << std::fixed << std::setprecision(2) << group.name << " (" << group.members.size() << " members): skew "
            << skew_now / layout::constants::nano_scale.value << " mm (limit " << layout::to_mm(group.tolerance) << " mm)";
        if (waves_now > 0)
            row << " after " << waves_now << " meander waves (was " << group.skew_before / layout::constants::nano_scale.value << " mm)";
        if (!ok_now) row << "; OVER tolerance";
        ctx.report.bus_skews.emplace_back(skew_now, row.str());
    }
    tell(ctx, "bus match: " + std::to_string(ctx.report.matched_bus_groups) + " of " + std::to_string(ctx.report.bus_groups) +
              " groups matched, " + std::to_string(ctx.report.meander_waves) + " meander waves");
    record_stage(ctx, "bus match", joined_now(ctx));
}

static std::vector<std::size_t> gather_plane_cluster_seeds(const World& world, const State& state) {
    std::vector<std::size_t> all_ids;
    auto push_live = [&](const std::vector<std::size_t>& ids) {
        for (const std::size_t id : ids)
            if (world.present(id) && !world.item(id).sense) all_ids.push_back(id);
    };
    for (std::size_t t = 0; t < state.job.terminals.size(); ++t) {
        if (!state.taps.empty() && !state.taps[t].empty()) continue;
        push_live(state.job.terminals[t].items);
        if (t < state.stubs.size()) push_live(state.stubs[t]);
        if (t < state.drops.size()) push_live(state.drops[t]);
    }
    push_live(state.job.planted);
    push_live(state.items);
    sort_unique_ids(all_ids);
    return all_ids;
}

static void grow_plane_cluster_vias(DriverContext& ctx, const RunSetup& talks, int net, const PlaneClusterStatus& st,
                                    const std::vector<std::size_t>& comp, std::size_t max_adds,
                                    std::vector<std::size_t>& added_ids, double& added_len, std::size_t& added_vias) {
    SearchSetup drop_s = talks.search;
    drop_s.lanes = ctx.active_lanes;
    drop_s.amps = std::max(drop_s.amps, st.carried());
    drop_s.firm.clear();
    for (const std::size_t cid : comp)
        if (ctx.world.present(cid) && ctx.world.item(cid).kind == ItemKind::via) drop_s.spurned.push_back(ctx.world.item(cid).shape.core[0]);
    std::size_t pref_layer = 0;
    Point focus_pt = centre_of(ctx.world.item(comp.front()));
    for (const std::size_t cid : comp) {
        const Item& it = ctx.world.item(cid);
        if (it.kind == ItemKind::pad) {
            pref_layer = it.first;
            focus_pt = centre_of(it);
            break;
        }
    }
    const std::size_t total_stated = total_stated_pads_on_net(ctx.board, net);
    for (std::size_t step_i = 0; step_i < max_adds; ++step_i) {
        const std::vector<std::size_t> cur_comp = copper_from(ctx.world, net, comp);
        if (plane_cluster_sound(ctx.world, net, cur_comp, total_stated) && ctx.world.pour_holds(net)) break;
        double bus_len = 0.0;
        std::vector<std::size_t> bus_added;
        if (try_compact_busbar_around(ctx.world, net, drop_s, st.carried(), focus_pt, cur_comp, pref_layer, Nm{2}, bus_added, bus_len, drop_s.spurned)) {
            added_ids.insert(added_ids.end(), bus_added.begin(), bus_added.end());
            added_len += bus_len;
            ++added_vias;
            continue;
        }
        if (!try_lay_loaded_with_narrowest(ctx.world, drop_s, net, cur_comp, added_ids, added_len, added_vias, ctx.report.opened)) break;
    }
}

static void reinforce_single_plane_cluster(DriverContext& ctx, const RunSetup& talks, State& state,
                                           const std::vector<std::size_t>& comp, std::size_t total_stated,
                                           std::optional<std::pair<std::size_t, std::size_t>>& cur_faults) {
    const int net = state.job.net;
    const PlaneClusterStatus st = plane_cluster_status(ctx.world, net, comp);
    if (st.stated_count == 0 || st.planted || st.stated_count == total_stated || st.plane_vias == 0) return;
    const bool cluster_ok = plane_cluster_sound(ctx.world, net, comp, total_stated);
    const bool pour_ok = ctx.world.pour_holds(net);
    if (cluster_ok && pour_ok) return;
    if (!cur_faults) cur_faults = faults_at_start(ctx);
    const std::size_t before_shortfall = st.needed() > st.plane_vias ? st.needed() - st.plane_vias : std::size_t{0};
    const std::size_t comp_mark = ctx.world.mark();
    const std::size_t max_adds = std::max(before_shortfall, std::size_t{2});
    std::vector<std::size_t> added_ids;
    double added_len = 0.0;
    std::size_t added_vias = 0;
    grow_plane_cluster_vias(ctx, talks, net, st, comp, max_adds, added_ids, added_len, added_vias);
    if (added_ids.empty()) {
        ctx.world.rollback(comp_mark);
        return;
    }
    const PlaneClusterStatus after_st = plane_cluster_status(ctx.world, net, copper_from(ctx.world, net, comp));
    const std::size_t after_shortfall = after_st.needed() > after_st.plane_vias ? after_st.needed() - after_st.plane_vias : std::size_t{0};
    if (!(after_shortfall < before_shortfall || (!pour_ok && ctx.world.pour_holds(net)))) {
        ctx.world.rollback(comp_mark);
        return;
    }
    const std::pair<std::size_t, std::size_t> after_faults = faults_now(ctx);
    if (after_faults.first > cur_faults->first || after_faults.second > cur_faults->second) {
        ctx.world.rollback(comp_mark);
        return;
    }
    *cur_faults = after_faults;
    ctx.known_faults = after_faults;
    state.items.insert(state.items.end(), added_ids.begin(), added_ids.end());
    state.outcome.length += added_len;
    state.outcome.vias += added_vias;
    for (std::size_t t = 0; t < state.job.terminals.size(); ++t) {
        if (t < state.done.size() && state.done[t] && !state.job.terminals[t].items.empty() &&
            std::binary_search(comp.begin(), comp.end(), state.job.terminals[t].items.front())) {
            state.drops[t].insert(state.drops[t].end(), added_ids.begin(), added_ids.end());
            break;
        }
    }
}

void run_pre_cleanup_stage(DriverContext& ctx, const RunSetup& talks) {
    run_tidy_stage(ctx);
    run_bus_match_stage(ctx);
    std::optional<std::pair<std::size_t, std::size_t>> cur_faults;
    for (State& state : ctx.states) {
        if (!state.job.plane || state.coupled || ctx.board.references.count(state.job.net) != 0) continue;
        const std::size_t total_stated = total_stated_pads_on_net(ctx.board, state.job.net);
        std::set<std::size_t> seen_comp;
        for (const std::size_t seed : gather_plane_cluster_seeds(ctx.world, state)) {
            if (seen_comp.count(seed) != 0) continue;
            const std::vector<std::size_t> comp = copper_from(ctx.world, state.job.net, {seed});
            seen_comp.insert(comp.begin(), comp.end());
            reinforce_single_plane_cluster(ctx, talks, state, comp, total_stated, cur_faults);
        }
    }
}

static std::vector<std::vector<Item>> group_added_stitch_units(const World& world, std::size_t from_id) {
    std::vector<Item> added;
    for (std::size_t id = from_id; id < world.size(); ++id) {
        if (world.present(id)) added.push_back(world.item(id));
    }
    std::vector<char> seen(added.size(), 0);
    std::vector<std::vector<Item>> units;
    for (std::size_t i = 0; i < added.size(); ++i) {
        if (seen[i]) continue;
        std::vector<std::size_t> queue{i};
        seen[i] = 1;
        std::vector<Item> unit;
        for (std::size_t head = 0; head < queue.size(); ++head) {
            const Item& cur = added[queue[head]];
            unit.push_back(cur);
            for (std::size_t j = 0; j < added.size(); ++j) {
                if (seen[j] || added[j].net != cur.net) continue;
                if (added[j].first > cur.last || cur.first > added[j].last) continue;
                if (touching(cur.shape, added[j].shape)) {
                    seen[j] = 1;
                    queue.push_back(j);
                }
            }
        }
        units.push_back(std::move(unit));
    }
    return units;
}

static void bisect_stitch_units(DriverContext& ctx, bool complete_now,
                                const std::vector<std::vector<Item>>& units,
                                std::size_t lo, std::size_t hi,
                                std::pair<std::size_t, std::size_t>& cur_faults,
                                std::size_t& kept_units) {
    if (lo >= hi) return;
    const std::size_t sub_mark = ctx.world.mark();
    bool ok = true;
    for (std::size_t u = lo; u < hi && ok; ++u) {
        for (const Item& item : units[u]) {
            if (ctx.world.conflict(item) ||
                (item.kind == ItemKind::via && (!ctx.world.pierces_safely(item) || !ctx.world.pours_admit(item)))) {
                ok = false;
                break;
            }
            ctx.world.add(item);
        }
    }
    if (ok) {
        const std::pair<std::size_t, std::size_t> after = faults_now(ctx);
        if (after.first <= cur_faults.first && (!complete_now || after.second <= cur_faults.second)) {
            cur_faults = after;
            kept_units += hi - lo;
            return;
        }
    }
    ctx.world.rollback(sub_mark);
    if (hi - lo <= 1) return;
    const std::size_t mid = lo + (hi - lo) / 2;
    bisect_stitch_units(ctx, complete_now, units, lo, mid, cur_faults, kept_units);
    bisect_stitch_units(ctx, complete_now, units, mid, hi, cur_faults, kept_units);
}

static void run_guarded_stitch(DriverContext& ctx, bool complete_now, const char* label,
                               std::size_t& counter, const std::function<void()>& fn) {
    const std::size_t mark = ctx.world.mark();
    const std::size_t before_world = ctx.world.size();
    const std::size_t saved_count = counter;
    const std::size_t saved_bare = ctx.report.bare_changes.size();
    const std::pair<std::size_t, std::size_t> pre_faults = faults_at_start(ctx);
    fn();
    if (ctx.world.size() > before_world || counter > saved_count) {
        const std::pair<std::size_t, std::size_t> after = faults_now(ctx);
        if (after.first > pre_faults.first || (complete_now && after.second > pre_faults.second)) {
            const std::size_t orig_delta = counter - saved_count;
            const std::vector<std::vector<Item>> units = group_added_stitch_units(ctx.world, before_world);
            ctx.world.rollback(mark);
            counter = saved_count;
            ctx.report.bare_changes.resize(saved_bare);
            std::pair<std::size_t, std::size_t> cur_faults = pre_faults;
            std::size_t kept_units = 0;
            if (units.size() > 1) {
                bisect_stitch_units(ctx, complete_now, units, 0, units.size(), cur_faults, kept_units);
            }
            ctx.known_faults = cur_faults;
            if (kept_units > 0) {
                counter = saved_count + std::min(orig_delta > 0 ? orig_delta : kept_units, kept_units);
                tell(ctx, std::string(label) + " bisected: kept " + std::to_string(kept_units) +
                          " of " + std::to_string(units.size()) + " stitch units");
            } else {
                tell(ctx, std::string(label) + " rolled back: faults " + std::to_string(after.second) +
                          " against " + std::to_string(pre_faults.second));
            }
        } else {
            ctx.known_faults = after;
        }
    } else if (!ctx.known_faults) {
        ctx.known_faults = pre_faults;
    }
}

void run_complete_stage(DriverContext& ctx) {
    const bool complete_now = joined_now(ctx) == links_now(ctx);
    if (complete_now) {
        const std::size_t clean_mark = ctx.world.mark();
        const std::vector<State> clean_states = ctx.states;
        std::pair<std::size_t, std::size_t> cleanup_faults = faults_at_start(ctx);
        run_cleanup_passes(ctx, true);
        const std::pair<std::size_t, std::size_t> after_clean = faults_now(ctx);
        if (after_clean.first > cleanup_faults.first || after_clean.second > cleanup_faults.second) {
            ctx.world.rollback(clean_mark);
            ctx.states = clean_states;
            run_cleanup_passes(ctx, true, &cleanup_faults);
            ctx.known_faults = cleanup_faults;
        } else {
            ctx.known_faults = after_clean;
        }
    } else {
        run_cleanup_passes(ctx, true);
        ctx.known_faults.reset();
    }
    run_guarded_stitch(ctx, complete_now, "pair return stitching", ctx.report.returns, [&] {
        for (const auto& [one_idx, two_idx] : ctx.couples) {
            if (!ctx.states[one_idx].coupled || !ctx.states[two_idx].coupled) continue;
            auto gather_ids = [&](const State& st) {
                std::vector<std::size_t> all = st.items;
                for (const std::vector<std::size_t>& stub : st.stubs) all.insert(all.end(), stub.begin(), stub.end());
                return all;
            };
            stitch_pair_returns(ctx.world, gather_ids(ctx.states[one_idx]), gather_ids(ctx.states[two_idx]),
                                net_name(ctx, one_idx), ctx.report, nullptr, true);
        }
    });
    if (ctx.stated.only.empty()) {
        run_guarded_stitch(ctx, complete_now, "bound return stitching", ctx.report.bound_returns, [&] {
            stitch_bound_returns(ctx.world, ctx.states, ctx.report);
        });
        if (ctx.report.bound_returns > 0)
            tell(ctx, "stitched " + std::to_string(ctx.report.bound_returns) + " return vias for single-ended bound signal transitions");
        run_guarded_stitch(ctx, complete_now, "signal return stitching", ctx.report.signal_returns, [&] {
            stitch_signal_returns(ctx.world, ctx.states, ctx.report);
        });
        if (ctx.report.signal_returns > 0)
            tell(ctx, "stitched " + std::to_string(ctx.report.signal_returns) + " return vias for general signal transitions");
        std::size_t decap_returns = 0;
        run_guarded_stitch(ctx, complete_now, "decap GND return stitching", decap_returns, [&] {
            decap_returns += stitch_decap_gnd_returns(ctx.world, ctx.states);
        });
        if (decap_returns > 0)
            tell(ctx, "stitched " + std::to_string(decap_returns) + " local GND return vias for decoupling capacitors");
    }
}

}
