#include "route_run_prep_internal.hpp"

namespace schgen::route::run_detail {
namespace {

using RowKey = std::tuple<std::string, bool, Nm, Nm>;
using PairPadPos = std::tuple<std::size_t, std::size_t, Point>;

constexpr NamedConstant pair_neighbor_rank_span{"pair_neighbor_rank_span", 2, "pins", "policy",
    "same-row pin rank radius around a differential-pair pad where neighboring stub escape vias are suppressed so diff-pair launch corridors remain clear"};
constexpr NamedConstant pair_neighbor_proximity{"pair_neighbor_proximity", 1200000, "nm", "policy",
    "planar distance from any same-layer differential-pair pad within which neighboring stub escape vias are suppressed, covering facing rows and QFN corners"};
[[maybe_unused]] constexpr std::array route_run_prep_stubs_local_registry{
    pair_neighbor_rank_span, pair_neighbor_proximity};

std::map<int, double> collect_unbalanced_whole(const Board& board) {
    std::map<std::string, std::size_t> fixed_pads_named;
    for (const Item& item : board.fixed)
        if (item.kind == ItemKind::pad) ++fixed_pads_named[item.owner];
    struct NetFlow {
        double fed = 0.0, drawn = 0.0, max_feed = 0.0;
        bool boundless = false;
    };
    std::map<int, NetFlow> net_flows;
    for (const Item& item : board.fixed) {
        if (item.net == no_net || item.kind != ItemKind::pad) continue;
        const auto count_it = fixed_pads_named.find(item.owner);
        const BranchNode node = branch_node(board, item, count_it != fixed_pads_named.end() ? count_it->second : 0);
        NetFlow& flow = net_flows[item.net];
        flow.fed += node.fed;
        flow.drawn += node.drawn;
        flow.max_feed = std::max(flow.max_feed, node.fed);
        flow.boundless = flow.boundless || node.boundless;
    }
    std::map<int, double> unbalanced_whole;
    for (const auto& kv : net_flows) {
        const int net_id = kv.first;
        const NetFlow& flow = kv.second;
        if (flow.boundless) continue;
        const bool is_plane = std::any_of(board.rules.layers.begin(), board.rules.layers.end(), [&](const Layer& layer) {
            return layer.kind == LayerKind::plane && layer.carries(net_id);
        });
        if (is_plane) continue;
        const double ratio = flow.drawn > 0.0 ? flow.fed / flow.drawn : 0.0;
        const double copies = std::round(ratio);
        const bool ored = flow.drawn > 0.0 && copies >= constants::ored_sources_min.value &&
                          std::abs(ratio - copies) <= constants::balance_slack.value * copies &&
                          flow.max_feed <= flow.drawn * (1.0 + constants::balance_slack.value);
        const double whole = ored ? flow.drawn : std::max(flow.fed, flow.drawn);
        if (whole <= 0.0) continue;
        const bool balanced = ored || std::abs(flow.fed - flow.drawn) <= constants::balance_slack.value * whole;
        if (!balanced) unbalanced_whole[net_id] = whole;
    }
    return unbalanced_whole;
}

void build_exit_stubs_and_lanes(const World& world, const std::map<int, double>& unbalanced_whole,
                                std::map<std::size_t, Item>& stub_of, std::map<std::size_t, Lane>& lane_of,
                                std::map<std::size_t, Exit>& exit_of) {
    const Board& board = world.board();
    for (const Exit& exit : crowded_exits(world, true)) {
        exit_of.emplace(exit.pad, exit);
        const Item& pad = board.fixed[exit.pad];
        const Net& net_entry = board.nets[static_cast<std::size_t>(pad.net)];
        const NetClass& entry = board.rules.classes[net_entry.net_class];
        const Nm floor = stub_floor_width(board, entry);
        const bool is_sense = world.item(exit.pad).sense || board.taps.count(pad.owner) != 0;
        double pad_amps = 0.0;
        if (!is_sense) {
            if (const auto st_it = board.pin_current.find(pad.owner); st_it != board.pin_current.end()) {
                const std::size_t n_pads = std::max<std::size_t>(1, pads_named(board, pad));
                pad_amps = std::abs(st_it->second) / static_cast<double>(n_pads);
            }
            if (const auto ub_it = unbalanced_whole.find(pad.net); ub_it != unbalanced_whole.end()) {
                pad_amps = std::max(pad_amps, ub_it->second);
            }
        }
        const Nm carry_w = pad_amps > 0.0 && board.rules.layers[pad.first].copper > 0
                               ? width_for(pad_amps, board.rules.layers[pad.first].copper, pad.first > 0 && pad.first + 1 < board.rules.layers.size())
                               : Nm{0};
        const Nm step_floor = (!is_sense && unbalanced_whole.count(pad.net) != 0 && carry_w > 0)
                                  ? std::max(floor, std::min(carry_w, exit.narrow))
                                  : floor;
        const Nm track_pref = is_sense && !board.rules.classes.empty()
                                  ? std::min(entry.track, board.rules.classes.front().track)
                                  : std::max(entry.track, carry_w);
        const Nm wanted = is_sense
                              ? std::max(floor, std::min(track_pref, exit.narrow))
                              : std::max({step_floor, std::min(track_pref, exit.narrow), net_entry.min_track});
        for (Nm width = wanted; width >= step_floor; width -= static_cast<Nm>(constants::stub_step.value)) {
            Item stub{ItemKind::track, pad.net, pad.first, pad.first, capsule(exit.centre, exit.end, (std::max(width, step_floor) + 1) / 2), 0, {}, 0};
            if (is_sense) {
                stub.sense = true;
                stub.owner = pad.owner;
            }
            if (world.conflict(stub)) continue;
            stub_of.emplace(exit.pad, stub);
            Nm far = static_cast<Nm>(constants::lane_length.value);
            const Nm side = exit.narrow / 2 + entry.clearance;
            const Point end = exit.end;
            if (board.rules.layers.size() > 1 && (pad.first == 0 || pad.first + 1 == board.rules.layers.size())) {
                const std::size_t opp_layer = pad.first == 0 ? board.rules.layers.size() - 1 : std::size_t{0};
                const Point full_beyond = exit.along_x ? Point{end.x + exit.sign * far, end.y} : Point{end.x, end.y + exit.sign * far};
                const Item opp_probe{ItemKind::track, no_net, opp_layer, opp_layer, capsule(end, full_beyond, side), 0, {}, 0};
                const Nm via_pad_clear = board.rules.vias[entry.via].pad / 2 + entry.clearance;
                for (const std::size_t other : world.conflicts(opp_probe)) {
                    if (other >= board.fixed.size() || board.fixed[other].kind != ItemKind::pad) continue;
                    const Box ob = board.fixed[other].shape.bound();
                    const Nm edge = exit.along_x ? (exit.sign > 0 ? ob.x0 - end.x : end.x - ob.x1)
                                                 : (exit.sign > 0 ? ob.y0 - end.y : end.y - ob.y1);
                    far = std::min(far, std::max<Nm>(exit.narrow, edge - via_pad_clear));
                }
            }
            const Point beyond = exit.along_x ? Point{end.x + exit.sign * far, end.y} : Point{end.x, end.y + exit.sign * far};
            lane_of.emplace(exit.pad, Lane{Box{std::min(end.x, beyond.x) - (exit.along_x ? 0 : side), std::min(end.y, beyond.y) - (exit.along_x ? side : 0),
                                               std::max(end.x, beyond.x) + (exit.along_x ? 0 : side), std::max(end.y, beyond.y) + (exit.along_x ? side : 0)},
                                           pad.first, pad.net, 0, end});
            break;
        }
    }
}

RowKey row_key_of(const Board& board, const Exit& exit) {
    const Nm row_step = static_cast<Nm>(constants::stub_step.value);
    const std::string& owner = board.fixed[exit.pad].owner;
    const Nm raw_line = exit.along_x ? exit.centre.x : exit.centre.y;
    const Nm bucket_line = raw_line >= 0 ? (raw_line + row_step / 2) / row_step : (raw_line - row_step / 2) / row_step;
    return {owner.substr(0, owner.find('.')), exit.along_x, exit.sign, bucket_line};
}

bool adjacent_to_pair(const Board& board, const std::map<RowKey, std::set<std::size_t>>& pair_row_ranks,
                      const std::vector<PairPadPos>& pair_pads, const Exit& exit) {
    const std::size_t span = static_cast<std::size_t>(pair_neighbor_rank_span.value);
    if (const auto found = pair_row_ranks.find(row_key_of(board, exit)); found != pair_row_ranks.end()) {
        for (const std::size_t pr : found->second) {
            const std::size_t diff = exit.rank > pr ? exit.rank - pr : pr - exit.rank;
            if (diff > 0 && diff <= span) return true;
        }
    }
    const Item& pad = board.fixed[exit.pad];
    for (const auto& [lo, hi, pt] : pair_pads)
        if (lo <= pad.first && pad.first <= hi && length_of(exit.centre, pt) <= pair_neighbor_proximity.value)
            return true;
    return false;
}

bool open_ahead_of_parts(const World& world, const Exit& way, const Lane& lane, int net) {
    const Board& board = world.board();
    const Nm far = way.along_x ? lane.box.x1 - lane.box.x0 : lane.box.y1 - lane.box.y0;
    const Point beyond = way.along_x ? Point{way.end.x + way.sign * far, way.end.y} : Point{way.end.x, way.end.y + way.sign * far};
    const Item ahead{ItemKind::track, net, lane.layer, lane.layer, capsule(way.end, beyond, (stub_floor_of(board, net) + 1) / 2), 0, {}, 0};
    const std::vector<std::size_t> met = world.conflicts(ahead);
    return std::none_of(met.begin(), met.end(), [&](std::size_t other) { return other < board.fixed.size(); });
}

bool open_ahead(const World& world, const Exit& way, const Lane& lane, int net) {
    const Board& board = world.board();
    const Nm far = way.along_x ? lane.box.x1 - lane.box.x0 : lane.box.y1 - lane.box.y0;
    const Point beyond = way.along_x ? Point{way.end.x + way.sign * far, way.end.y} : Point{way.end.x, way.end.y + way.sign * far};
    const Item ahead{ItemKind::track, net, lane.layer, lane.layer, capsule(way.end, beyond, (stub_floor_of(board, net) + 1) / 2), 0, {}, 0};
    return within(ahead.shape, board.outline, board.rules.edge_clearance) && open_ahead_of_parts(world, way, lane, net);
}

bool single_layer_locked_net(const Board& board, int net) {
    const auto& nl = board.nets[static_cast<std::size_t>(net)].layers;
    if (nl.empty()) return false;
    std::size_t sig_layers = 0;
    for (std::size_t l = 0; l < board.rules.layers.size(); ++l)
        if (board.rules.layers[l].kind == LayerKind::signal && board.routable(net, l)) ++sig_layers;
    return sig_layers == 1;
}

std::vector<std::size_t> build_placed_stub(World& world, const State& state, std::size_t id, const Exit& exit,
                                           const SearchSetup& setup, const NetClass& entry, bool tapped, bool single,
                                           bool allow_escape, bool prefer_outer, const std::map<std::size_t, Item>& stub_of,
                                           PlacedStub& placed) {
    const Board& board = world.board();
    placed = {};
    if (state.job.plane && single && board.rules.pad_vias && try_vip_plane_stub(world, setup, entry, id, exit, placed))
        return placed.items;
    const auto try_inward = [&]() -> bool {
        const std::vector<std::size_t> escape = turned_in_escape(world, setup, exit, state.job.plane, state.job.planted);
        if (!escape.empty()) {
            placed = {escape, true, false, state.job.plane};
            return true;
        }
        if (state.job.plane) {
            const std::vector<std::size_t> out_escape = turned_out_plane_escape(world, setup, exit);
            if (!out_escape.empty()) {
                placed = {out_escape, false, true, true};
                return true;
            }
        }
        return false;
    };
    const auto found = stub_of.find(id);
    if (allow_escape && !prefer_outer && try_inward()) return placed.items;
    if (found != stub_of.end()) {
        Item laid = found->second;
        if (tapped) {
            laid.sense = true;
            laid.owner = board.fixed[id].owner;
        }
        if (allow_escape && try_outer_stub_via(world, setup, state, entry, exit, laid, stub_of, placed))
            return placed.items;
        if (allow_escape && prefer_outer && try_inward()) return placed.items;
        if (world.conflict(laid)) return {};
        const std::size_t before = world.mark();
        const std::size_t stub = world.add(laid);
        if (!laid_sound(world, before, {stub})) return {};
        placed.items = {stub};
        return placed.items;
    }
    if (allow_escape && prefer_outer && try_inward()) return placed.items;
    return {};
}

void place_terminal_stub(World& world, State& state, std::size_t index, std::size_t id, const Exit& exit,
                        const std::optional<Lane>& planned, const SearchSetup& setup, const std::set<int>& paired,
                        const std::map<std::size_t, Item>& stub_of,
                        const std::map<RowKey, std::set<std::size_t>>& pair_row_ranks,
                        const std::vector<PairPadPos>& pair_pads,
                        Keeper& keeper, std::vector<Lane>& lanes, Stubs& made) {
    const Board& board = world.board();
    const NetClass& entry = board.rules.classes[board.nets[static_cast<std::size_t>(state.job.net)].net_class];
    const bool tapped = !state.taps.empty() && !state.taps[index].empty();
    const bool bulk_multi = state.job.plane && board.nets[static_cast<std::size_t>(state.job.net)].bulk && !state.amps.empty() &&
                            state.amps[index] >= constants::power_redundant_via_amps.value;
    const bool single = !tapped && !bulk_multi && (state.amps.empty() || vias_for(state.amps[index], board.rules.vias[entry.via].drill) <= 1);
    const bool cut_by_part = planned.has_value() && !open_ahead_of_parts(world, exit, *planned, state.job.net);
    const bool cut = planned.has_value() && !open_ahead(world, exit, *planned, state.job.net);
    const bool near_pair_row = adjacent_to_pair(board, pair_row_ranks, pair_pads, exit);
    const bool hold_same_net_run = !state.job.plane && exit.same_net_run && !tapped && paired.count(state.job.net) == 0;
    const bool escape_base = !single_layer_locked_net(board, state.job.net) && !hold_same_net_run &&
                             !near_pair_row && paired.count(state.job.net) == 0 && single;
    const bool allow_escape = escape_base && (state.job.plane || exit.rank % 2 == 1 || cut_by_part);
    const bool prefer_outer = !state.job.plane && exit.rank % 2 == 0;
    PlacedStub placed;
    const auto place = [&]() -> std::vector<std::size_t> {
        return build_placed_stub(world, state, id, exit, setup, entry, tapped, single, allow_escape, prefer_outer, stub_of, placed);
    };
    if (keeper.lay(world, place).empty()) return;
    ++made.laid;
    if (placed.inward) ++made.inward;
    if (placed.drilled) ++made.drilled;
    if ((placed.inward || placed.drilled) && state.job.plane && placed.lands) {
        state.done[index] = 1;
        state.drops[index] = placed.items;
        state.items.insert(state.items.end(), placed.items.begin(), placed.items.end());
        ++state.outcome.joined;
        state.outcome.vias += static_cast<std::size_t>(std::count_if(placed.items.begin(), placed.items.end(), [&](std::size_t item) {
            return world.item(item).kind == ItemKind::via;
        }));
        return;
    }
    state.stubs[index] = placed.items;
    if (placed.inward || placed.drilled || cut || !planned.has_value()) return;
    Lane lane = *planned;
    lane.stub = placed.items.front();
    lanes.push_back(lane);
}

void add_partial_guard_lanes(const World& world, const std::vector<State>& states, const std::map<std::size_t, Lane>& lane_of,
                             const std::map<std::size_t, Exit>& exit_of, std::vector<Lane>& lanes) {
    const Board& board = world.board();
    std::set<int> routing_nets;
    for (const State& state : states) routing_nets.insert(state.job.net);
    for (const auto& [pad_id, lane] : lane_of) {
        const int net = board.fixed[pad_id].net;
        if (routing_nets.count(net) != 0) continue;
        const auto exit = exit_of.find(pad_id);
        if (exit == exit_of.end()) continue;
        Lane guard = lane;
        guard.stub = pad_id;
        if (!open_ahead(world, exit->second, lane, net)) {
            const Exit& way = exit->second;
            const NetClass& entry = board.rules.classes[board.nets[static_cast<std::size_t>(net)].net_class];
            const Nm side = way.narrow / 2 + entry.clearance;
            guard.box = Box{std::min(way.centre.x, way.end.x) - (way.along_x ? 0 : side), std::min(way.centre.y, way.end.y) - (way.along_x ? side : 0),
                            std::max(way.centre.x, way.end.x) + (way.along_x ? 0 : side), std::max(way.centre.y, way.end.y) + (way.along_x ? side : 0)};
        }
        lanes.push_back(guard);
    }
}

}

Stubs lay_stubs(World& world, std::vector<State>& states, std::vector<Lane>& lanes, const SearchSetup& setup,
                const std::set<int>& paired, Keeper& keeper, bool partial) {
    const Board& board = world.board();
    const std::map<int, double> unbalanced_whole = collect_unbalanced_whole(board);
    std::map<std::size_t, Item> stub_of;
    std::map<std::size_t, Lane> lane_of;
    std::map<std::size_t, Exit> exit_of;
    build_exit_stubs_and_lanes(world, unbalanced_whole, stub_of, lane_of, exit_of);
    std::map<RowKey, std::set<std::size_t>> pair_row_ranks;
    for (const auto& [pad_id, exit] : exit_of)
        if (paired.count(board.fixed[pad_id].net) != 0) pair_row_ranks[row_key_of(board, exit)].insert(exit.rank);
    std::vector<PairPadPos> pair_pads;
    for (const Item& item : board.fixed)
        if (item.kind == ItemKind::pad && paired.count(item.net) != 0)
            pair_pads.emplace_back(item.first, item.last, centre_of(item));
    Stubs made;
    for (State& state : states) {
        state.stubs.assign(state.job.terminals.size(), {});
        if (state.job.plane && state.done.empty()) {
            state.done.assign(state.job.terminals.size(), 0);
            state.drops.assign(state.job.terminals.size(), {});
            state.leans.assign(state.job.terminals.size(), 0);
        }
        for (std::size_t index = 0; index < state.job.terminals.size(); ++index)
            for (const std::size_t id : state.job.terminals[index].items) {
                const auto exit = exit_of.find(id);
                if (exit == exit_of.end() || !state.stubs[index].empty() || (state.job.plane && state.done[index]) ||
                    (!state.held.empty() && state.held[index]))
                    continue;
                const auto planned_it = lane_of.find(id);
                const std::optional<Lane> planned = planned_it != lane_of.end() ? std::optional<Lane>{planned_it->second} : std::nullopt;
                place_terminal_stub(world, state, index, id, exit->second, planned, setup, paired, stub_of, pair_row_ranks, pair_pads, keeper, lanes, made);
            }
    }
    lay_bga_fanout(world, setup, states, paired, keeper, lanes, made);
    if (partial) add_partial_guard_lanes(world, states, lane_of, exit_of, lanes);
    return made;
}

}
