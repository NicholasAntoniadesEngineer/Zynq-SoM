#include "route_run_driver_internal.hpp"

#include <algorithm>
#include <set>

namespace schgen::route::run_detail {

static std::vector<std::pair<double, std::size_t>> collect_sorted_sensing(const DriverContext& ctx) {
    std::vector<std::pair<double, std::size_t>> sensing;
    for (std::size_t index = 0; index < ctx.states.size(); ++index) {
        double nearest = -1;
        for (std::size_t terminal = 0; terminal < ctx.states[index].taps.size(); ++terminal)
            for (const std::size_t tap : ctx.states[index].taps[terminal]) {
                const double away = length_of(ctx.states[index].job.terminals[terminal].centre, centre_of(ctx.world.item(tap)));
                if (nearest < 0 || away < nearest) nearest = away;
            }
        if (nearest >= 0) sensing.emplace_back(nearest, index);
    }
    std::stable_sort(sensing.begin(), sensing.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    return sensing;
}

static RunReport run_drops_alone(DriverContext& ctx) {
    for (State& state : ctx.states) {
        if (!state.job.plane) continue;
        const std::size_t count = state.job.terminals.size();
        if (state.done.empty()) {
            state.done.assign(count, 0);
            state.drops.assign(count, {});
            state.leans.assign(count, 0);
        }
        for (std::size_t terminal = 0; terminal < count; ++terminal) {
            TerminalState known{state.job.net, state.job.terminals[terminal].items.front(), state.done[terminal] != 0};
            if (!known.done) {
                const std::size_t mark = ctx.world.mark();
                const State before = state;
                for (std::size_t other = 0; other < count; ++other) state.done[other] = other == terminal ? 0 : 1;
                ctx.lanes_dirty = true;
                route_with_lanes(ctx, ctx.setup, state, false);
                known.done = state.done[terminal] != 0;
                if (terminal < state.stubs.size())
                    for (const std::size_t id : state.stubs[terminal]) known.copper.push_back(ctx.world.item(id));
                for (const std::size_t id : state.drops[terminal]) known.copper.push_back(ctx.world.item(id));
                ctx.world.rollback(mark);
                state = before;
                ctx.lanes_dirty = true;
            } else {
                if (terminal < state.stubs.size())
                    for (const std::size_t id : state.stubs[terminal]) known.copper.push_back(ctx.world.item(id));
                for (const std::size_t id : state.drops[terminal]) known.copper.push_back(ctx.world.item(id));
            }
            ctx.report.terminals.push_back(std::move(known));
        }
    }
    return ctx.report;
}

static RunReport collect_senses_alone_report(DriverContext& ctx, const std::vector<std::pair<double, std::size_t>>& sensing) {
    run_cleanup_passes(ctx, false);
    std::set<std::size_t> emitted;
    for (const auto& entry : sensing) {
        const State& state = ctx.states[entry.second];
        ctx.report.nets.push_back(state.outcome);
        ctx.report.links += state.outcome.links;
        ctx.report.joined += state.outcome.joined;
        for (std::size_t terminal = 0; terminal < state.taps.size(); ++terminal) {
            if (state.taps[terminal].empty() || terminal >= (state.job.plane ? state.drops.size() : state.sensed.size())) continue;
            const std::vector<std::size_t>& laid = state.job.plane ? state.drops[terminal] : state.sensed[terminal];
            if (laid.empty()) continue;
            for (const std::size_t id : laid)
                if (ctx.world.present(id) && emitted.insert(id).second) ctx.report.sensed.push_back(id);
            if (terminal < state.stubs.size())
                for (const std::size_t id : state.stubs[terminal])
                    if (ctx.world.present(id) && emitted.insert(id).second) ctx.report.sensed.push_back(id);
        }
    }
    return ctx.report;
}

static RunReport run_senses_alone_mode(DriverContext& ctx, std::vector<std::pair<double, std::size_t>>& sensing,
                                       std::size_t before_stubs, const std::vector<State>& states_before_stubs,
                                       std::size_t before_senses, const std::vector<State>& saved_sense_states,
                                       const std::vector<Lane>& base_lanes, std::size_t base_kelvin_pairs, std::size_t base_kelvin_coupled) {
    for (const auto& entry : sensing) route_with_lanes(ctx, ctx.setup, ctx.states[entry.second], true);
    const std::size_t max_retries = static_cast<std::size_t>(senses_alone_retries.value);
    for (std::size_t attempt = 0; attempt < max_retries; ++attempt) {
        std::vector<std::pair<double, std::size_t>> failed_sensing, ok_sensing;
        for (const auto& entry : sensing) {
            if (!ctx.states[entry.second].outcome.failure.empty()) failed_sensing.push_back(entry);
            else ok_sensing.push_back(entry);
        }
        if (failed_sensing.empty()) break;
        sensing = std::move(failed_sensing);
        sensing.insert(sensing.end(), ok_sensing.begin(), ok_sensing.end());
        ctx.report.kelvin_pairs = base_kelvin_pairs;
        ctx.report.kelvin_coupled = base_kelvin_coupled;
        if (attempt == 0) {
            ctx.world.rollback(before_senses);
            ctx.states = saved_sense_states;
            ctx.setup.search.lanes = base_lanes;
            if (attempt + 1 < max_retries) route_kelvin_sense_pairs(ctx.world, ctx.setup, ctx.states, ctx.report);
            init_active_lanes(ctx, ctx.setup.search.lanes);
        } else {
            ctx.world.rollback(before_stubs);
            ctx.states = states_before_stubs;
            ctx.report.stubs = 0;
            ctx.report.inward = 0;
            ctx.report.drilled_stubs = 0;
            ctx.report.guarded = 0;
            std::vector<Lane> unowned_lanes;
            if (attempt + 1 < max_retries) {
                for (const Lane& lane : base_lanes)
                    if (lane.stub < ctx.board.fixed.size()) unowned_lanes.push_back(lane);
            }
            init_active_lanes(ctx, unowned_lanes);
        }
        ctx.setup.search.lanes.clear();
        for (const auto& entry : sensing) route_with_lanes(ctx, ctx.setup, ctx.states[entry.second], true);
    }
    return collect_senses_alone_report(ctx, sensing);
}

std::optional<RunReport> run_senses_stage(DriverContext& ctx, std::size_t before_stubs, const std::vector<State>& states_before_stubs) {
    std::vector<std::pair<double, std::size_t>> sensing = collect_sorted_sensing(ctx);
    if (ctx.setup.drops_alone) return run_drops_alone(ctx);
    const std::size_t before_senses = ctx.setup.senses_alone ? ctx.world.mark() : 0;
    const std::vector<State> saved_sense_states = ctx.setup.senses_alone ? ctx.states : std::vector<State>{};
    const std::vector<Lane> base_lanes = ctx.setup.senses_alone ? ctx.setup.search.lanes : std::vector<Lane>{};
    const std::size_t base_kelvin_pairs = ctx.report.kelvin_pairs;
    const std::size_t base_kelvin_coupled = ctx.report.kelvin_coupled;
    if (!ctx.setup.defer_senses || ctx.setup.senses_alone) {
        route_kelvin_sense_pairs(ctx.world, ctx.setup, ctx.states, ctx.report);
        if (ctx.report.kelvin_coupled > 0) init_active_lanes(ctx, ctx.setup.search.lanes);
        if (ctx.report.kelvin_pairs > 0)
            tell(ctx, "Kelvin sense pairs coupled " + std::to_string(ctx.report.kelvin_coupled) + " of " + std::to_string(ctx.report.kelvin_pairs));
    }
    ctx.setup.search.lanes.clear();
    if (ctx.setup.senses_alone)
        return run_senses_alone_mode(ctx, sensing, before_stubs, states_before_stubs, before_senses, saved_sense_states,
                                     base_lanes, base_kelvin_pairs, base_kelvin_coupled);
    if (!ctx.setup.defer_senses)
        for (const auto& [away, index] : sensing) route_with_lanes(ctx, ctx.setup, ctx.states[index], true);
    record_part(ctx, "sense tracks");
    record_stage(ctx, "setup, stubs, pairs, global plan and sense tracks", joined_now(ctx));
    return std::nullopt;
}

static bool is_locked_power_net(const Board& board, const State& st) {
    if (st.coupled || st.job.plane || board.references.count(st.job.net) != 0) return false;
    if (board.nets[static_cast<std::size_t>(st.job.net)].layers.empty()) return false;
    std::size_t sig_layers = 0;
    for (std::size_t l = 0; l < board.rules.layers.size(); ++l)
        if (board.rules.layers[l].kind == LayerKind::signal && board.routable(st.job.net, l)) ++sig_layers;
    return sig_layers == 1 || std::any_of(st.amps.begin(), st.amps.end(), [](double a) { return a > 0.0; });
}

static void run_first_pass_net(DriverContext& ctx, std::size_t index, std::size_t& first_done) {
    route_with_lanes(ctx, ctx.setup, ctx.states[index], false);
    ++first_done;
    const State& st = ctx.states[index];
    if (st.outcome.joined < st.outcome.links)
        tell(ctx, "first pass open " + net_name(ctx, index) + ": " + std::to_string(st.outcome.joined) + " of " +
                  std::to_string(st.outcome.links) + " (" + st.outcome.failure + ")");
    if (first_done % static_cast<std::size_t>(constants::progress_stride.value) == 0 || first_done == ctx.states.size())
        tell(ctx, "first pass " + std::to_string(first_done) + " of " + std::to_string(ctx.states.size()) +
                  " nets, joined " + std::to_string(joined_now(ctx)) + " of " + std::to_string(links_now(ctx)) +
                  ", lattice points " + std::to_string(ctx.report.opened));
}

static std::vector<Point> gather_ref_drop_points(const World& world, const State& st, std::size_t t, Nm large_span, bool& large_pad) {
    std::vector<Point> cand_pts;
    if (world.board().rules.pad_vias) {
        for (const std::size_t pid : st.job.terminals[t].items) {
            const Item& pad = world.item(pid);
            if (pad.kind == ItemKind::pad && pad.first == pad.last) {
                const Box pb = pad.shape.bound();
                if (pb.x1 - pb.x0 >= large_span && pb.y1 - pb.y0 >= large_span) large_pad = true;
            }
            const Point c = centre_of(pad);
            if (std::find(cand_pts.begin(), cand_pts.end(), c) == cand_pts.end()) cand_pts.push_back(c);
        }
    }
    if (t < st.stubs.size()) {
        for (const std::size_t sid : st.stubs[t]) {
            const Item& s = world.item(sid);
            if (s.kind != ItemKind::track || s.shape.count < 2) continue;
            for (const Point pt : {s.shape.core[1], s.shape.core[0]})
                if (std::find(cand_pts.begin(), cand_pts.end(), pt) == cand_pts.end()) cand_pts.push_back(pt);
        }
    }
    return cand_pts;
}

static bool ref_via_lands_on_plane(const World& world, const Board& board, const NetClass& entry, int net, Point spot, const Item& cand) {
    bool lands = false;
    for (std::size_t layer = cand.first; layer <= cand.last; ++layer) {
        const Layer& on = board.rules.layers[layer];
        if (on.kind != LayerKind::plane) continue;
        const int pnet = on.net_at(spot, world.plane(layer));
        if (pnet != no_net && pnet != net && board.references.count(pnet) == 0) return false;
        if (!lands && on.carries(net) &&
            on.holds(net, spot, cand.shape.radius + entry.clearance, world.plane(layer)) &&
            world.lands_on_main_plane(layer, cand))
            lands = true;
    }
    return lands;
}

static bool try_commit_ref_via(DriverContext& ctx, std::size_t index, State& st, std::size_t t,
                               const NetClass& entry, const std::vector<std::size_t>& sources,
                               Point spot, Nm dam, Nm vip_inset, double amps, std::size_t total_stated) {
    const Item cand = via(ctx.board, st.job.net, spot);
    if (!within(cand.shape, ctx.board.outline, ctx.board.rules.edge_clearance)) return false;
    if (!std::any_of(sources.begin(), sources.end(), [&](std::size_t sid) {
            const Item& src = ctx.world.item(sid);
            return src.first <= cand.last && cand.first <= src.last && touching(cand.shape, src.shape);
        }))
        return false;
    if (!ref_via_lands_on_plane(ctx.world, ctx.board, entry, st.job.net, spot, cand) || has_same_via(ctx.world, cand)) return false;
    bool same_drill = false;
    ctx.world.each_meeting(cand, [&](std::size_t mid) {
        if (ctx.world.item(mid).drill > 0 && ctx.world.item(mid).shape.core[0] == spot) {
            same_drill = true;
            return false;
        }
        return true;
    });
    if (same_drill || ctx.world.conflict(cand) || !ctx.world.pierces_safely(cand) || !ctx.world.pours_admit(cand) ||
        !ctx.world.has_pad_mask_dam(cand, dam, vip_inset) || !via_vip_inset_ok(ctx.world, cand))
        return false;
    if (ctx.lanes_dirty) rebuild_active_lanes(ctx);
    const Nm keep = std::max(cand.shape.radius, cand.drill > 0 ? cand.drill / 2 + ctx.board.rules.hole_clearance : Nm{0});
    const Shape guard = disc(spot, keep);
    for (const Lane& lane : ctx.active_lanes) {
        if (lane.net == st.job.net || lane.layer == 0 || lane.layer + 1 >= ctx.board.rules.layers.size()) continue;
        if (lane.layer < cand.first || lane.layer > cand.last) continue;
        if (touching(guard, rectangle(lane.box))) return false;
    }
    const std::size_t mark = ctx.world.mark();
    std::vector<std::size_t> added;
    Refusal refusal;
    if (!commit(ctx.world, Path{{cand}, 0.0, 1, 0}, added, refusal) || added.empty()) {
        ctx.world.rollback(mark);
        return false;
    }
    std::vector<std::size_t> check_seeds = sources;
    check_seeds.insert(check_seeds.end(), added.begin(), added.end());
    if (!load_of(ctx.world, added, BranchCluster::growing, amps).sound ||
        !ctx.world.pour_holds(st.job.net) ||
        !plane_cluster_sound(ctx.world, st.job.net, check_seeds, total_stated)) {
        ctx.world.rollback(mark);
        return false;
    }
    st.done[t] = 1;
    ++st.outcome.joined;
    ++st.outcome.vias;
    st.items.insert(st.items.end(), added.begin(), added.end());
    st.drops[t] = added;
    refresh_lanes_for(ctx, index);
    return true;
}

static bool try_drop_single_ref_plane_via(DriverContext& ctx, std::size_t index, State& st, std::size_t t,
                                          const NetClass& entry, std::size_t total_stated) {
    const Nm dam = static_cast<Nm>(constants::mask_dam_gap.value);
    const Nm vip_std = static_cast<Nm>(constants::vip_edge_inset.value);
    const Nm large_span = static_cast<Nm>(constants::large_pad_vip_span.value);
    const Nm large_inset = static_cast<Nm>(constants::large_pad_vip_inset.value);
    const double amps = t < st.amps.size() ? st.amps[t] : 0.0;
    std::vector<std::size_t> sources = st.job.terminals[t].items;
    if (t < st.stubs.size()) sources.insert(sources.end(), st.stubs[t].begin(), st.stubs[t].end());
    bool large_pad = false;
    const std::vector<Point> cand_pts = gather_ref_drop_points(ctx.world, st, t, large_span, large_pad);
    if (cand_pts.empty()) return false;
    std::vector<Nm> vip_tiers;
    if (large_pad && large_inset > vip_std) vip_tiers.push_back(large_inset);
    vip_tiers.push_back(vip_std);
    vip_tiers.push_back(Nm{0});
    for (const Nm vip_inset : vip_tiers)
        for (const Point spot : cand_pts)
            if (try_commit_ref_via(ctx, index, st, t, entry, sources, spot, dam, vip_inset, amps, total_stated))
                return true;
    return false;
}

static void drop_single_ref_plane_vias_for_net(DriverContext& ctx, std::size_t index, State& st) {
    st.outcome.links = st.job.terminals.size();
    if (st.done.empty()) {
        st.done.assign(st.job.terminals.size(), 0);
        st.drops.assign(st.job.terminals.size(), {});
        st.leans.assign(st.job.terminals.size(), 0);
    }
    const Net& net_entry = ctx.board.nets[static_cast<std::size_t>(st.job.net)];
    const NetClass& entry = ctx.board.rules.classes[net_entry.net_class];
    const Nm drill = ctx.board.rules.vias[entry.via].drill;
    const std::size_t total_stated = total_stated_pads_on_net(ctx.board, st.job.net);
    for (std::size_t t = 0; t < st.job.terminals.size(); ++t) {
        if (st.done[t] || (!st.taps.empty() && !st.taps[t].empty())) continue;
        const double amps = t < st.amps.size() ? st.amps[t] : 0.0;
        if (vias_for(amps, drill) > 1) continue;
        if (net_entry.bulk && amps >= constants::power_redundant_via_amps.value) continue;
        try_drop_single_ref_plane_via(ctx, index, st, t, entry, total_stated);
    }
}

constexpr NamedConstant pre_lock_multi_via_min{"pre_lock_multi_via_min", 4, "vias", "policy",
    "minimum per-terminal plane via count that pre-drops before locked switch-node power nets so heavy multi-via thermal pads are not lassoed on outer layers"};
[[maybe_unused]] constexpr std::array route_run_driver_senses_local_registry{pre_lock_multi_via_min};

static bool run_multi_via_pre_pass(DriverContext& ctx, std::size_t min_vias) {
    for (std::size_t index = 0; index < ctx.states.size(); ++index) {
        if (check_stopped(ctx)) return false;
        State& st = ctx.states[index];
        if (!st.job.plane || st.coupled) continue;
        const NetClass& entry = ctx.board.rules.classes[ctx.board.nets[static_cast<std::size_t>(st.job.net)].net_class];
        const Nm drill = ctx.board.rules.vias[entry.via].drill;
        if (!std::any_of(st.amps.begin(), st.amps.end(), [&](double a) { return vias_for(a, drill) >= min_vias; })) continue;
        route_with_lanes(ctx, ctx.setup, st, false, true);
        st.outcome.failure.clear();
        st.outcome.spent = false;
        st.wall_items.clear();
    }
    return true;
}

bool run_first_pass_stage(DriverContext& ctx) {
    std::vector<std::size_t> locked_power_order, rest_order;
    for (std::size_t index = 0; index < ctx.states.size(); ++index) {
        if (is_locked_power_net(ctx.board, ctx.states[index])) locked_power_order.push_back(index);
        else rest_order.push_back(index);
    }
    std::size_t first_done = 0;
    if (!run_multi_via_pre_pass(ctx, static_cast<std::size_t>(pre_lock_multi_via_min.value))) return false;
    for (const std::size_t index : locked_power_order) {
        if (check_stopped(ctx)) return false;
        run_first_pass_net(ctx, index, first_done);
    }
    if (!run_multi_via_pre_pass(ctx, 2)) return false;
    for (std::size_t index = 0; index < ctx.states.size(); ++index) {
        if (check_stopped(ctx)) return false;
        State& st = ctx.states[index];
        if (!st.job.plane || st.coupled || ctx.board.references.count(st.job.net) == 0) continue;
        drop_single_ref_plane_vias_for_net(ctx, index, st);
    }
    for (const std::size_t index : rest_order) {
        if (check_stopped(ctx)) return false;
        run_first_pass_net(ctx, index, first_done);
    }
    ctx.report.first_joined = joined_now(ctx);
    record_stage(ctx, "first pass", joined_now(ctx));
    return true;
}

}
