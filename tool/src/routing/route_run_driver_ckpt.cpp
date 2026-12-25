#include "route_run_driver_internal.hpp"

#include <algorithm>
#include <limits>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace schgen::route::run_detail {

static void mark_whole_resumed_couples(DriverContext& ctx) {
    for (std::size_t couple = 0; couple < ctx.couples.size(); ++couple) {
        State& one = ctx.states[ctx.couples[couple].first];
        State& two = ctx.states[ctx.couples[couple].second];
        if (whole_state(ctx.world, one) && whole_state(ctx.world, two)) {
            ctx.settled[couple] = 1;
            ++ctx.report.kept_pairs;
            for (State* state : {&one, &two}) {
                state->coupled = true;
                state->outcome.net = state->job.net;
                state->outcome.links = state->job.terminals.size() - 1;
                state->outcome.joined = state->outcome.links;
                state->outcome.length = 0;
                state->outcome.vias = 0;
                for (State::Laid& laid : state->paths) {
                    laid.coupled = true;
                    state->outcome.length += laid.length;
                    state->outcome.vias += laid.vias;
                }
                ctx.report.coupled_nets.push_back(state->job.net);
            }
            continue;
        }
        for (State* state : {&one, &two}) {
            if (state->items.empty()) continue;
            ctx.resumed.lifted.push_back(ctx.board.nets[static_cast<std::size_t>(state->job.net)].name +
                                         ": its pair is not joined whole, so both are laid again as a coupled pair");
            lift(ctx.world, *state);
            state->held.assign(state->job.terminals.size(), 0);
        }
    }
}

static void validate_checkpoint(const DriverContext& ctx, const RouteCheckpoint& ckpt) {
    const Board& board = ctx.board;
    if (ckpt.board_fixed_count != board.fixed.size())
        throw RouteError("route checkpoint: board fixed item count mismatch (" + std::to_string(ckpt.board_fixed_count) + " vs " + std::to_string(board.fixed.size()) + ")");
    if (ckpt.board_nets_count != board.nets.size())
        throw RouteError("route checkpoint: board net count mismatch (" + std::to_string(ckpt.board_nets_count) + " vs " + std::to_string(board.nets.size()) + ")");
    if (ckpt.board_layers_count != board.rules.layers.size())
        throw RouteError("route checkpoint: board layer count mismatch (" + std::to_string(ckpt.board_layers_count) + " vs " + std::to_string(board.rules.layers.size()) + ")");
    if (ckpt.states.size() != ctx.states.size())
        throw RouteError("route checkpoint: state count mismatch (" + std::to_string(ckpt.states.size()) + " vs " + std::to_string(ctx.states.size()) + ")");
    for (std::size_t i = 0; i < ctx.states.size(); ++i) {
        const State& st = ctx.states[i];
        const CheckpointState& cs = ckpt.states[i];
        const std::string& net_name_str = board.nets[static_cast<std::size_t>(st.job.net)].name;
        if (cs.net != st.job.net || cs.net_name != net_name_str || cs.term_count != st.job.terminals.size())
            throw RouteError("route checkpoint: state mismatch at index " + std::to_string(i) + " (" + cs.net_name + " vs " + net_name_str + ")");
    }
    if (ctx.world.size() != board.fixed.size())
        throw RouteError("route checkpoint: world must contain only fixed items before restore");
}

static void apply_checkpoint_state(State& st, const CheckpointState& cs) {
    st.items = cs.items;
    st.done = cs.done;
    st.outcome = cs.outcome;
    st.walls = cs.walls;
    st.crossing = cs.crossing;
    st.through = cs.through;
    st.through_terminal = cs.through_terminal;
    st.stubs = cs.stubs;
    st.coupled = cs.coupled;
    st.tried = cs.tried;
    st.drops = cs.drops;
    st.leans = cs.leans;
    st.wall_items = cs.wall_items;
    st.paths.clear();
    st.paths.reserve(cs.paths.size());
    for (const CheckpointLaid& cl : cs.paths) st.paths.push_back({cl.items, cl.length, cl.vias, cl.coupled, cl.trunk_items});
    st.sensed = cs.sensed;
    st.held = cs.held;
    st.resumed = cs.resumed;
    st.planned_rail = cs.planned_rail;
    st.kelvin_coupled = cs.kelvin_coupled;
    st.sensed_length = cs.sensed_length;
    st.sensed_vias = cs.sensed_vias;
}

static void load_driver_checkpoint(DriverContext& ctx) {
    RouteCheckpoint ckpt = load_route_checkpoint(ctx.stated.checkpoint_in);
    validate_checkpoint(ctx, ckpt);
    for (const Item& item : ckpt.items) ctx.world.add(item);
    if (ckpt.fixed_watermark < ctx.board.fixed.size() || ckpt.fixed_watermark > ctx.world.size())
        throw RouteError("route checkpoint: invalid fixed watermark");
    ctx.fixed = ckpt.fixed_watermark;
    for (std::size_t i = 0; i < ctx.states.size(); ++i) apply_checkpoint_state(ctx.states[i], ckpt.states[i]);
    ctx.report = ckpt.report;
    ctx.part_opened = ctx.report.opened;
    ctx.stage_joined = joined_now(ctx);
    if (ckpt.has_global) {
        ctx.global_holder.emplace(GlobalPlan{ckpt.global_guide, ckpt.global_report});
        ctx.setup.search.guide = &ctx.global_holder->guide;
    }
    if (ckpt.has_congestion) {
        if (ckpt.tolls.size() != ctx.board.nets.size()) throw RouteError("route checkpoint: tolls count mismatch");
        ctx.tolls = ckpt.tolls;
        ctx.congestion = ckpt.congestion;
    }
    if (ckpt.has_keeper && ckpt.settled.size() == ctx.settled.size()) ctx.settled = ckpt.settled;
    if (ckpt.stage == RouteStage::stubs) {
        ctx.setup.search.lanes = ckpt.lanes;
    } else if (ckpt.stage >= RouteStage::pairs) {
        if (ckpt.stage == RouteStage::pairs) ctx.setup.search.lanes = ckpt.lanes;
        else ctx.setup.search.lanes.clear();
        init_active_lanes(ctx, ckpt.lanes);
    }
    ctx.start_stage = ckpt.stage;
    if (ctx.stated.reopen_negotiate && ctx.start_stage >= RouteStage::negotiate && ctx.start_stage < RouteStage::complete) {
        ctx.start_stage = RouteStage::first_pass;
        for (State& st : ctx.states) st.through.reset();
    }
    ctx.loaded_ckpt = std::move(ckpt);
}

static void init_cleanup_only_state(const DriverContext& ctx, State& state) {
    state.resumed = !state.items.empty();
    state.outcome.net = state.job.net;
    if (state.job.plane) {
        state.outcome.links = state.job.terminals.size();
        state.outcome.joined = 0;
        for (std::size_t t = 0; t < state.job.terminals.size(); ++t) {
            bool ok = false;
            if (t < state.job.planted.size() && state.job.planted[t]) {
                ok = true;
            } else if (!state.job.terminals[t].items.empty()) {
                for (const std::size_t rid : copper_from(ctx.world, state.job.net, state.job.terminals[t].items)) {
                    if (ctx.world.present(rid) && stands_in_own_plane(ctx.board, ctx.world.item(rid))) {
                        ok = true;
                        break;
                    }
                }
            }
            if (t < state.done.size()) state.done[t] = ok ? 1 : 0;
            if (ok) ++state.outcome.joined;
        }
    } else {
        state.outcome.links = state.job.terminals.empty() ? 0 : state.job.terminals.size() - 1;
        std::size_t components = 0;
        std::vector<char> seen_term(state.job.terminals.size(), 0);
        for (std::size_t t = 0; t < state.job.terminals.size(); ++t) {
            if (seen_term[t]) continue;
            ++components;
            std::vector<std::size_t> queue = state.job.terminals[t].items;
            std::unordered_set<std::size_t> seen_ids(queue.begin(), queue.end());
            for (std::size_t q = 0; q < queue.size(); ++q) {
                ctx.world.each_meeting(ctx.world.item(queue[q]), [&](std::size_t id) {
                    if (ctx.world.item(id).net != state.job.net || !seen_ids.insert(id).second) return;
                    queue.push_back(id);
                });
            }
            for (std::size_t u = t; u < state.job.terminals.size(); ++u) {
                if (!seen_term[u] && !state.job.terminals[u].items.empty() &&
                    seen_ids.count(state.job.terminals[u].items.front()) != 0)
                    seen_term[u] = 1;
            }
        }
        state.outcome.joined = state.job.terminals.size() > components
                                   ? std::min(state.outcome.links, state.job.terminals.size() - components)
                                   : 0;
    }
    state.outcome.vias = 0;
    state.outcome.length = 0;
    for (const std::size_t id : state.items) {
        if (!ctx.world.present(id)) continue;
        const Item& item = ctx.world.item(id);
        if (item.kind == ItemKind::via) ++state.outcome.vias;
        else if (item.kind == ItemKind::track && item.shape.count >= 2)
            state.outcome.length += length_of(item.shape.core[0], item.shape.core[1]);
    }
}

static void init_cleanup_only_bootstrap(DriverContext& ctx) {
    std::map<int, std::size_t> by_net;
    for (std::size_t idx = 0; idx < ctx.states.size(); ++idx) by_net[ctx.states[idx].job.net] = idx;
    for (std::size_t id = ctx.board.fixed.size(); id < ctx.world.size(); ++id) {
        if (!ctx.world.present(id)) continue;
        const auto found = by_net.find(ctx.world.item(id).net);
        if (found != by_net.end()) ctx.states[found->second].items.push_back(id);
    }
    for (State& state : ctx.states) init_cleanup_only_state(ctx, state);
    for (std::size_t couple = 0; couple < ctx.couples.size(); ++couple) {
        State& one = ctx.states[ctx.couples[couple].first];
        State& two = ctx.states[ctx.couples[couple].second];
        if (one.resumed && two.resumed && one.outcome.joined == one.outcome.links && two.outcome.joined == two.outcome.links) {
            ctx.settled[couple] = 1;
            ++ctx.report.kept_pairs;
            one.coupled = true;
            two.coupled = true;
            ctx.report.coupled_nets.push_back(one.job.net);
            ctx.report.coupled_nets.push_back(two.job.net);
        }
    }
    ctx.report.pairs = ctx.couples.size();
    for (const State& state : ctx.states) {
        ctx.report.resumed += state.items.size();
        ctx.report.resumed_nets += state.items.empty() ? 0 : 1;
    }
    ctx.fixed = ctx.board.fixed.size();
    ctx.start_stage = RouteStage::pre_cleanup;
}

static void init_resumed_bootstrap(DriverContext& ctx) {
    std::set<int> planned_track_nets;
    for (std::size_t id = ctx.board.fixed.size(); id < ctx.world.size(); ++id) {
        if (ctx.world.present(id) && ctx.world.item(id).owner == planned_track)
            planned_track_nets.insert(ctx.world.item(id).net);
    }
    ctx.resumed = resume(ctx.world, ctx.states);
    mark_whole_resumed_couples(ctx);
    for (State& st : ctx.states) {
        if (planned_track_nets.count(st.job.net) != 0 && !st.items.empty()) st.planned_rail = true;
    }
    tell(ctx, "resumed " + std::to_string(ctx.resumed.kept.size()) + " items of copper, lifted " + std::to_string(ctx.resumed.lifted.size()) + " nets");
}

void init_driver_bootstrap(DriverContext& ctx) {
    if (!ctx.stated.checkpoint_in.empty()) load_driver_checkpoint(ctx);
    else if (ctx.stated.cleanup_only) init_cleanup_only_bootstrap(ctx);
    else if (ctx.setup.resume || ctx.setup.negotiable_rails) init_resumed_bootstrap(ctx);
    if (ctx.start_stage < RouteStage::pairs) {
        ctx.keeper_holder.emplace(ctx.world, ctx.states, ctx.setup.search);
        if (ctx.loaded_ckpt && ctx.loaded_ckpt->has_keeper) {
            std::vector<Keep>& dst_keeps = ctx.keeper_holder->mutable_keeps();
            if (dst_keeps.size() != ctx.loaded_ckpt->keeper_keeps.size())
                throw RouteError("route checkpoint: keeper keep count mismatch");
            for (std::size_t i = 0; i < dst_keeps.size(); ++i) {
                const CheckpointKeep& ck = ctx.loaded_ckpt->keeper_keeps[i];
                if (dst_keeps[i].state != ck.state_idx || dst_keeps[i].terminal != ck.terminal_idx)
                    throw RouteError("route checkpoint: keeper keep key mismatch");
                dst_keeps[i].probed = ck.probed;
                dst_keeps[i].witness = ck.witness;
                dst_keeps[i].reach = ck.reach;
                dst_keeps[i].exhausted_probes = ck.exhausted_probes;
            }
            ctx.keeper_holder->held = ctx.loaded_ckpt->keeper_held;
            ctx.keeper_holder->opened = ctx.loaded_ckpt->keeper_opened;
            ctx.keeper_holder->notes = ctx.loaded_ckpt->keeper_notes;
        }
    }
}

static std::vector<std::size_t> remap_ckpt_vec(const Board& board, const std::unordered_map<std::size_t, std::size_t>& id_map,
                                               const std::vector<std::size_t>& src) {
    std::vector<std::size_t> out;
    out.reserve(src.size());
    for (const std::size_t id : src) {
        if (id < board.fixed.size()) out.push_back(id);
        else if (const auto it = id_map.find(id); it != id_map.end()) out.push_back(it->second);
    }
    return out;
}

static CheckpointState pack_checkpoint_state(const DriverContext& ctx, const std::unordered_map<std::size_t, std::size_t>& id_map,
                                             const State& st) {
    CheckpointState cs;
    cs.net = st.job.net;
    cs.net_name = ctx.board.nets[static_cast<std::size_t>(st.job.net)].name;
    cs.term_count = st.job.terminals.size();
    cs.items = remap_ckpt_vec(ctx.board, id_map, st.items);
    cs.done = st.done;
    cs.outcome = st.outcome;
    cs.walls = st.walls;
    cs.crossing = st.crossing;
    cs.through = st.through;
    cs.through_terminal = st.through_terminal;
    for (const std::vector<std::size_t>& s : st.stubs) cs.stubs.push_back(remap_ckpt_vec(ctx.board, id_map, s));
    cs.coupled = st.coupled;
    cs.tried = st.tried;
    for (const std::vector<std::size_t>& d : st.drops) cs.drops.push_back(remap_ckpt_vec(ctx.board, id_map, d));
    cs.leans = st.leans;
    cs.wall_items = remap_ckpt_vec(ctx.board, id_map, st.wall_items);
    for (const State::Laid& lp : st.paths)
        cs.paths.push_back({remap_ckpt_vec(ctx.board, id_map, lp.items), lp.length, lp.vias, lp.coupled,
                            remap_ckpt_vec(ctx.board, id_map, lp.trunk_items)});
    for (const std::vector<std::size_t>& s : st.sensed) cs.sensed.push_back(remap_ckpt_vec(ctx.board, id_map, s));
    cs.held = st.held;
    cs.resumed = st.resumed;
    cs.planned_rail = st.planned_rail;
    cs.kelvin_coupled = st.kelvin_coupled;
    cs.sensed_length = st.sensed_length;
    cs.sensed_vias = st.sensed_vias;
    return cs;
}

void save_stage_checkpoint(const DriverContext& ctx, RouteStage stage_id) {
    RouteCheckpoint ckpt;
    ckpt.stage = stage_id;
    ckpt.order = ctx.stated.order;
    ckpt.board_fixed_count = ctx.board.fixed.size();
    ckpt.board_nets_count = ctx.board.nets.size();
    ckpt.board_layers_count = ctx.board.rules.layers.size();
    std::unordered_map<std::size_t, std::size_t> id_map;
    const std::size_t watermark = (stage_id == RouteStage::stubs) ? ctx.world.size() : std::min(ctx.fixed, ctx.world.size());
    auto emit_range = [&](std::size_t lo, std::size_t hi) {
        for (std::size_t old_id = lo; old_id < hi; ++old_id) {
            if (!ctx.world.present(old_id)) continue;
            id_map[old_id] = ctx.board.fixed.size() + ckpt.items.size();
            ckpt.items.push_back(ctx.world.item(old_id));
        }
    };
    emit_range(ctx.board.fixed.size(), watermark);
    ckpt.fixed_watermark = ctx.board.fixed.size() + ckpt.items.size();
    emit_range(watermark, ctx.world.size());
    auto remap_lane = [&](Lane lane) {
        if (lane.stub >= ctx.board.fixed.size()) {
            const auto it = id_map.find(lane.stub);
            lane.stub = it != id_map.end() ? it->second : std::numeric_limits<std::size_t>::max();
        }
        return lane;
    };
    ckpt.states.reserve(ctx.states.size());
    for (const State& st : ctx.states) ckpt.states.push_back(pack_checkpoint_state(ctx, id_map, st));
    const std::vector<Lane>& src_lanes = (stage_id == RouteStage::stubs) ? ctx.setup.search.lanes : ctx.all_lanes;
    for (const Lane& lane : src_lanes) ckpt.lanes.push_back(remap_lane(lane));
    if (stage_id == RouteStage::stubs && ctx.keeper_holder.has_value()) {
        ckpt.has_keeper = true;
        for (const Keep& k : ctx.keeper_holder->keeps())
            ckpt.keeper_keeps.push_back({k.state, k.terminal, k.probed, k.witness, k.reach, k.exhausted_probes});
        ckpt.keeper_held = ctx.keeper_holder->held;
        ckpt.keeper_opened = ctx.keeper_holder->opened;
        ckpt.keeper_notes = ctx.keeper_holder->notes;
        ckpt.settled = ctx.settled;
    }
    if (stage_id >= RouteStage::pairs && ctx.global_holder.has_value()) {
        ckpt.has_global = true;
        ckpt.global_guide = ctx.global_holder->guide;
        ckpt.global_report = ctx.global_holder->report;
    }
    if (stage_id == RouteStage::negotiate) {
        ckpt.has_congestion = true;
        ckpt.tolls = ctx.tolls;
        ckpt.congestion = ctx.congestion;
    }
    ckpt.report = ctx.report;
    ckpt.report.sensed = remap_ckpt_vec(ctx.board, id_map, ckpt.report.sensed);
    for (TerminalState& ts : ckpt.report.terminals) ts.stub = remap_ckpt_vec(ctx.board, id_map, ts.stub);
    for (Lane& lane : ckpt.report.lanes) lane = remap_lane(lane);
    save_route_checkpoint(ctx.stated.checkpoint_out, ckpt);
}

}
