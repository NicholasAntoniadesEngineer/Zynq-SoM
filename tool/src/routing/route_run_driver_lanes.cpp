#include "route_run_driver_internal.hpp"

#include <algorithm>
#include <iomanip>
#include <sstream>
#include <unordered_set>

namespace schgen::route::run_detail {

DriverSnapshot DriverSnapshot::capture(DriverContext& ctx, bool include_lanes) {
    DriverSnapshot snap{ctx.world.mark(), joined_now(ctx), faults_at_start(ctx), ctx.states,
                        include_lanes ? ctx.all_lanes : std::vector<Lane>{}, ctx.tolls, ctx.congestion};
    return snap;
}

void DriverSnapshot::restore(DriverContext& ctx, bool restore_lanes) const {
    ctx.world.rollback(mark);
    ctx.states = states;
    if (restore_lanes) init_active_lanes(ctx, all_lanes);
    else ctx.lanes_dirty = true;
    ctx.tolls = tolls;
    ctx.congestion = congestion;
    ctx.known_faults = faults;
}

void tell(const DriverContext& ctx, const std::string& line) {
    if (ctx.stated.progress) ctx.stated.progress(line);
}

void record_part(DriverContext& ctx, const std::string& name) {
    const auto now = std::chrono::steady_clock::now();
    ctx.report.parts.push_back({name, std::chrono::duration<double>(now - ctx.part_start).count(), ctx.report.opened - ctx.part_opened});
    ctx.part_start = now;
    ctx.part_opened = ctx.report.opened;
}

void record_stage(DriverContext& ctx, const std::string& name, std::size_t joined) {
    const auto now = std::chrono::steady_clock::now();
    ctx.report.stages.push_back({name, std::chrono::duration<double>(now - ctx.stage_start).count(), joined, joined - std::min(joined, ctx.stage_joined)});
    tell(ctx, "stage " + name + " done in " + std::to_string(ctx.report.stages.back().seconds) + " s, joined " + std::to_string(joined));
    ctx.stage_start = now;
    ctx.stage_joined = joined;
}

bool whole_state(const World& world, const State& state) {
    if (state.job.plane) return std::all_of(state.done.begin(), state.done.end(), [](char done) { return done != 0; });
    if (state.paths.empty()) return false;
    const std::vector<std::size_t> reach = copper_from(world, state.job.net, state.job.terminals.front().items);
    return std::all_of(state.job.terminals.begin(), state.job.terminals.end(), [&](const Terminal& terminal) {
        return std::binary_search(reach.begin(), reach.end(), terminal.items.front());
    });
}

std::vector<std::size_t> with_stubs(const State& state, std::size_t terminal) {
    std::vector<std::size_t> items = state.job.terminals[terminal].items;
    items.insert(items.end(), state.stubs[terminal].begin(), state.stubs[terminal].end());
    return items;
}

std::size_t joined_now(const DriverContext& ctx) {
    std::size_t total = 0;
    for (const State& state : ctx.states) total += state.outcome.joined;
    return total;
}

std::size_t links_now(const DriverContext& ctx) {
    std::size_t total = 0;
    for (const State& state : ctx.states) total += state.outcome.links;
    return total;
}

bool check_stopped(DriverContext& ctx) {
    if (!ctx.stated.lowest_clean || ctx.stated.lowest_clean->load() >= ctx.stated.order) return false;
    ctx.report.stopped = true;
    return true;
}

bool open_state(const State& state) {
    return !state.coupled && state.outcome.joined < state.outcome.links;
}

const std::string& net_name(const DriverContext& ctx, std::size_t index) {
    return ctx.board.nets[static_cast<std::size_t>(ctx.states[index].job.net)].name;
}

static bool lane_should_be_active(const DriverContext& ctx, std::size_t lane_idx) {
    if (!ctx.lane_owners[lane_idx]) return true;
    const auto [s_idx, term_idx] = *ctx.lane_owners[lane_idx];
    const State& held = ctx.states[s_idx];
    if (held.coupled) return false;
    if (held.job.plane) return !(term_idx < held.done.size() && held.done[term_idx] != 0);
    return !(held.outcome.links > 0 && held.outcome.joined == held.outcome.links);
}

void rebuild_active_lanes(DriverContext& ctx) {
    bool changed = ctx.lane_active.size() != ctx.all_lanes.size();
    if (changed) ctx.lane_active.assign(ctx.all_lanes.size(), 0);
    ctx.active_lanes.clear();
    for (std::size_t i = 0; i < ctx.all_lanes.size(); ++i) {
        const char act = lane_should_be_active(ctx, i) ? 1 : 0;
        if (act != ctx.lane_active[i]) {
            ctx.lane_active[i] = act;
            changed = true;
        }
        if (act) ctx.active_lanes.push_back(ctx.all_lanes[i]);
    }
    if (changed) ++ctx.lanes_epoch;
    ctx.lanes_dirty = false;
}

void refresh_lanes_for(DriverContext& ctx, std::size_t s_idx) {
    if (ctx.lanes_dirty || s_idx >= ctx.state_lane_indices.size()) return;
    bool flipped = false;
    for (const std::size_t lane_idx : ctx.state_lane_indices[s_idx]) {
        const char act = lane_should_be_active(ctx, lane_idx) ? 1 : 0;
        if (act != ctx.lane_active[lane_idx]) {
            ctx.lane_active[lane_idx] = act;
            flipped = true;
        }
    }
    if (flipped) {
        ctx.active_lanes.clear();
        for (std::size_t i = 0; i < ctx.all_lanes.size(); ++i)
            if (ctx.lane_active[i]) ctx.active_lanes.push_back(ctx.all_lanes[i]);
        ++ctx.lanes_epoch;
    }
}

void init_active_lanes(DriverContext& ctx, const std::vector<Lane>& source_lanes) {
    ctx.all_lanes = source_lanes;
    std::unordered_map<std::size_t, std::pair<std::size_t, std::size_t>> stub_owner;
    for (std::size_t index = 0; index < ctx.states.size(); ++index) {
        ctx.state_lane_indices[index].clear();
        for (std::size_t terminal = 0; terminal < ctx.states[index].stubs.size(); ++terminal)
            for (const std::size_t id : ctx.states[index].stubs[terminal]) stub_owner[id] = {index, terminal};
        for (std::size_t terminal = 0; terminal < ctx.states[index].job.terminals.size(); ++terminal)
            for (const std::size_t id : ctx.states[index].job.terminals[terminal].items)
                stub_owner.try_emplace(id, index, terminal);
    }
    ctx.lane_owners.assign(ctx.all_lanes.size(), std::nullopt);
    for (std::size_t i = 0; i < ctx.all_lanes.size(); ++i) {
        const auto it = stub_owner.find(ctx.all_lanes[i].stub);
        if (it != stub_owner.end()) {
            ctx.lane_owners[i] = it->second;
            ctx.state_lane_indices[it->second.first].push_back(i);
        }
    }
    ctx.lane_active.assign(ctx.all_lanes.size(), 0);
    ++ctx.lanes_epoch;
    rebuild_active_lanes(ctx);
}

void route_with_lanes(DriverContext& ctx, const RunSetup& base, State& state, bool senses_only,
                      bool multi_via_only, ClearDeadCache* clear_dead) {
    if (ctx.lanes_dirty) rebuild_active_lanes(ctx);
    RunSetup live = base;
    live.search.lanes = ctx.active_lanes;
    route_state(ctx.world, live, state, ctx.fixed, ctx.report.opened, senses_only, multi_via_only,
                clear_dead, ctx.lanes_epoch);
    if (!ctx.states.empty() && &state >= ctx.states.data() && &state < ctx.states.data() + ctx.states.size())
        refresh_lanes_for(ctx, static_cast<std::size_t>(&state - ctx.states.data()));
    else
        ctx.lanes_dirty = true;
}

std::string first_hard_fault(const CheckReport& judged) {
    if (!judged.shorts.empty()) return "short: " + judged.shorts.front();
    if (!judged.clearances.empty()) return "clearance: " + judged.clearances.front();
    if (!judged.holes.empty()) return "hole: " + judged.holes.front();
    if (!judged.edges.empty()) return "edge: " + judged.edges.front();
    if (!judged.keepouts.empty()) return "keepout: " + judged.keepouts.front();
    if (!judged.strays.empty()) return "stray: " + judged.strays.front();
    if (!judged.splits.empty()) return "split: " + judged.splits.front();
    if (!judged.taps.empty()) return "tap: " + judged.taps.front();
    if (!judged.pours.empty()) return "pour: " + judged.pours.front();
    if (!judged.capped && !judged.padded.empty()) return "padded: " + judged.padded.front();
    return {};
}

std::pair<std::size_t, std::size_t> faults_now(DriverContext& ctx) {
    const auto started = std::chrono::steady_clock::now();
    const std::size_t opened = ctx.report.opened;
    ctx.last_judged = verify(ctx.board, ctx.world.routed());
    ctx.spent["checking faults"].seconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    ctx.spent["checking faults"].opened += ctx.report.opened - opened;
    const CheckReport& j = ctx.last_judged;
    const std::size_t hard = j.shorts.size() + j.clearances.size() + j.holes.size() + j.edges.size() + j.keepouts.size() +
                             j.strays.size() + j.splits.size() + j.taps.size() + j.pours.size() + (j.capped ? 0 : j.padded.size());
    return {hard, hard + j.starved.size()};
}

std::pair<std::size_t, std::size_t> faults_at_start(DriverContext& ctx) {
    if (!ctx.known_faults) return faults_now(ctx);
    if (verifying_faults()) {
        const std::pair<std::size_t, std::size_t> counted = faults_now(ctx);
        if (counted != *ctx.known_faults)
            throw RouteError("route: the check finds " + std::to_string(counted.second) + " faults on a board whose copper is the one it found " + std::to_string(ctx.known_faults->second) + " on");
    }
    return *ctx.known_faults;
}

std::string spent_text(DriverContext& ctx, const std::string& net) {
    std::ostringstream text;
    text << std::fixed << std::setprecision(1) << "  steps for " << net << ":";
    for (const auto& [step, used] : ctx.spent)
        text << " " << step << " " << used.seconds << " s, " << static_cast<double>(used.opened) / constants::points_per_million.value << " M points;";
    for (const auto& [kind, count] : ctx.lifts) text << " " << kind << " " << count << ";";
    ctx.spent.clear();
    ctx.lifts.clear();
    return text.str();
}

static void scan_least_width(const World& world, const std::vector<std::size_t>& ids, Nm& least) {
    for (const std::size_t id : ids) {
        if (!world.present(id)) continue;
        const Item& item = world.item(id);
        if (item.kind != ItemKind::track || item.sense) continue;
        const Nm w = 2 * item.shape.radius;
        if (w > 0 && (least == 0 || w < least)) least = w;
    }
}

RunReport finish_report(DriverContext& ctx, bool mutate_states) {
    RunReport out = mutate_states ? RunReport{} : ctx.report;
    RunReport& dst = mutate_states ? ctx.report : out;
    for (State& state : ctx.states) {
        Nm least = 0;
        scan_least_width(ctx.world, state.items, least);
        for (const std::vector<std::size_t>& stub : state.stubs) scan_least_width(ctx.world, stub, least);
        for (const std::vector<std::size_t>& drop : state.drops) scan_least_width(ctx.world, drop, least);
        for (const State::Laid& laid : state.paths) scan_least_width(ctx.world, laid.items, least);
        NetOutcome outcome = state.outcome;
        if (outcome.net == no_net) {
            outcome.net = state.job.net;
            outcome.links = state.job.plane ? state.job.terminals.size()
                                            : (state.job.terminals.empty() ? 0 : state.job.terminals.size() - 1);
        }
        outcome.least_width = least;
        if (mutate_states) state.outcome.least_width = least;
        dst.links += outcome.links;
        dst.joined += outcome.joined;
        dst.vias += outcome.vias;
        dst.length += outcome.length;
        dst.nets.push_back(outcome);
        if (outcome.joined < outcome.links) dst.nets.back().failure += state.tried;
    }
    return dst;
}

std::optional<RunReport> maybe_stop_after(DriverContext& ctx, RouteStage stage_id) {
    if (ctx.stated.stop_after != stage_id) return std::nullopt;
    if (!ctx.stated.checkpoint_out.empty()) save_stage_checkpoint(ctx, stage_id);
    return finish_report(ctx, false);
}

bool pin_requires_surface_layer(const Board& board, int net, std::size_t pad_layer, double amps) {
    if (amps <= 0.0) return false;
    const NetClass& nc = board.rules.classes[board.nets[static_cast<std::size_t>(net)].net_class];
    const Nm here = width_for(amps, board.rules.layers[pad_layer].copper, pad_layer > 0 && pad_layer + 1 < board.rules.layers.size());
    for (std::size_t other = 0; other < board.rules.layers.size(); ++other) {
        if (other != pad_layer && board.routable(net, other) &&
            width_for(amps, board.rules.layers[other].copper, other > 0 && other + 1 < board.rules.layers.size()) > std::max(here, nc.track))
            return true;
    }
    return false;
}

void sort_unique_ids(std::vector<std::size_t>& ids) {
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
}

void bound_items(const World& world, const std::vector<std::size_t>& ids, std::optional<Box>& box) {
    for (const std::size_t id : ids) {
        const Box one = world.item(id).shape.bound();
        box = box ? layout::united(*box, one) : one;
    }
}

std::vector<std::size_t> build_plane_lean_tree(const World& world, const State& open, std::size_t pin) {
    const Board& board = world.board();
    std::vector<std::size_t> tree;
    const NetClass& entry = board.rules.classes[board.nets[static_cast<std::size_t>(open.job.net)].net_class];
    const Nm outer_skin = board.rules.layers.front().copper;
    const auto heavy_drop = [&](double amps) {
        return amps > 0 && (vias_for(amps, board.rules.vias[entry.via].drill) > 1 || (outer_skin > 0 && width_for(amps, outer_skin, false) > entry.track));
    };
    const bool light_pin = pin >= open.amps.size() || !heavy_drop(open.amps[pin]);
    for (std::size_t other = 0; other < open.done.size(); ++other) {
        if (other != pin && open.done[other] && (open.taps.empty() || open.taps[other].empty())) {
            if (light_pin && other < open.amps.size() && heavy_drop(open.amps[other])) continue;
            const std::vector<std::size_t> reached = with_stubs(open, other);
            tree.insert(tree.end(), reached.begin(), reached.end());
            tree.insert(tree.end(), open.drops[other].begin(), open.drops[other].end());
        }
    }
    if (!light_pin || tree.empty()) tree.insert(tree.end(), open.job.planted.begin(), open.job.planted.end());
    std::unordered_set<std::size_t> existing(tree.begin(), tree.end());
    if (!tree.empty()) {
        for (const std::size_t cid : copper_from(world, open.job.net, tree)) existing.insert(cid);
    }
    for (const std::size_t vid : standalone_plane_vias(world, open.job.net, existing)) {
        tree.push_back(vid);
        existing.insert(vid);
    }
    trim_local_lean_tree(world, open.job.terminals[pin].centre, tree);
    return tree;
}

void collect_non_plane_probe_targets(const World& world, const State& open_st, std::vector<std::size_t>& joined_tree, std::vector<std::size_t>& unjoined_terms) {
    const std::vector<std::size_t> root_reach = copper_from(world, open_st.job.net, with_stubs(open_st, 0));
    for (std::size_t t_i = 0; t_i < open_st.job.terminals.size(); ++t_i) {
        if (!open_st.taps.empty() && !open_st.taps[t_i].empty()) continue;
        if (std::binary_search(root_reach.begin(), root_reach.end(), open_st.job.terminals[t_i].items.front())) {
            const std::vector<std::size_t> ws = with_stubs(open_st, t_i);
            joined_tree.insert(joined_tree.end(), ws.begin(), ws.end());
        } else {
            unjoined_terms.push_back(t_i);
        }
    }
    joined_tree.insert(joined_tree.end(), open_st.items.begin(), open_st.items.end());
}

bool try_lay_loaded_with_narrowest(World& world, SearchSetup& setup, int net, const std::vector<std::size_t>& comp,
                                    std::vector<std::size_t>& out_added, double& out_len, std::size_t& out_vias, std::size_t& opened) {
    SearchResult extra_found;
    std::vector<std::size_t> extra_added;
    if (!lay_loaded(world, setup, net, comp, {}, true, false, extra_added, extra_found, opened)) {
        if (setup.narrowest) return false;
        setup.narrowest = true;
        if (!lay_loaded(world, setup, net, comp, {}, true, false, extra_added, extra_found, opened)) return false;
    }
    for (const std::size_t id : extra_added) {
        if (world.item(id).kind == ItemKind::via) {
            setup.spurned.push_back(world.item(id).shape.core[0]);
            ++out_vias;
        }
    }
    out_added.insert(out_added.end(), extra_added.begin(), extra_added.end());
    out_len += extra_found.path->length;
    return true;
}

bool is_movable_own_drop_via(const State& open, std::size_t exclude_pin, Nm open_drill, std::size_t via_id, std::vector<std::size_t>* owners) {
    bool has_movable_owner = false;
    for (std::size_t other_term = 0; other_term < open.drops.size(); ++other_term) {
        if (other_term >= open.done.size() || !open.done[other_term]) continue;
        if (std::find(open.drops[other_term].begin(), open.drops[other_term].end(), via_id) == open.drops[other_term].end()) continue;
        const bool term_protected = other_term == exclude_pin ||
                                    (other_term < open.held.size() && open.held[other_term]) ||
                                    (other_term < open.taps.size() && !open.taps[other_term].empty()) ||
                                    (other_term < open.amps.size() && vias_for(open.amps[other_term], open_drill) > 1);
        if (term_protected) return false;
        has_movable_owner = true;
        if (owners) owners->push_back(other_term);
    }
    return has_movable_owner;
}

}
