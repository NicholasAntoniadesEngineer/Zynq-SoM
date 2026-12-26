#include "route_search_internal.hpp"

namespace schgen::route::search_detail {

bool spine_cell_maybe_barred(const FlatGrid& grid, std::size_t layer, Point at);
bool spine_layer_has_split_ref(std::size_t layer);
void spine_via_offsets(int heading, int side, Point& first_off, Point& second_off);
void spine_pair_offsets(int heading, int side, Point& first_off, Point& second_off);

namespace {

inline constexpr std::array<std::array<std::uint8_t, 5>, directions> spine_valid_headings{{
    {0, 1, 2, 6, 7},
    {0, 1, 2, 3, 7},
    {0, 1, 2, 3, 4},
    {1, 2, 3, 4, 5},
    {2, 3, 4, 5, 6},
    {3, 4, 5, 6, 7},
    {0, 4, 5, 6, 7},
    {0, 1, 5, 6, 7},
}};

inline constexpr std::array<std::array<std::uint8_t, 5>, directions> spine_valid_bends{{
    {0, 1, 2, 2, 1},
    {1, 0, 1, 2, 2},
    {2, 1, 0, 1, 2},
    {2, 1, 0, 1, 2},
    {2, 1, 0, 1, 2},
    {2, 1, 0, 1, 2},
    {2, 2, 1, 0, 1},
    {1, 2, 2, 1, 0},
}};

struct CompactSpineOpen {
    static constexpr unsigned id_bits = 25;
    static constexpr std::uint32_t max_id = (std::uint32_t{1} << id_bits) - 1;
    static constexpr std::uint64_t event_bit = std::uint64_t{1} << id_bits;
    static constexpr unsigned order_shift = id_bits + 1;
    static constexpr unsigned order_bits = 7;
    static constexpr unsigned serial_shift = order_shift + order_bits;

    std::int64_t estimate = 0;
    std::uint64_t meta = 0;

    static CompactSpineOpen make_node(std::int64_t est, std::uint64_t ser, std::uint32_t node, std::uint32_t order = 0) {
        return {est, (ser << serial_shift) | (static_cast<std::uint64_t>(order) << order_shift) | static_cast<std::uint64_t>(node)};
    }
    static CompactSpineOpen make_event(std::int64_t est, std::uint64_t ser, std::uint32_t event) {
        return {est, (ser << serial_shift) | event_bit | static_cast<std::uint64_t>(event)};
    }
    bool is_event() const { return (meta & event_bit) != 0; }
    std::uint32_t node() const { return static_cast<std::uint32_t>(meta & max_id); }
    std::uint32_t event() const { return static_cast<std::uint32_t>(meta & max_id); }
    bool operator>(const CompactSpineOpen& other) const {
        if (estimate != other.estimate) return estimate > other.estimate;
        return (meta >> order_shift) > (other.meta >> order_shift);
    }
};

struct DirectPairSlot {
    static constexpr std::uint32_t closed_bit = std::uint32_t{1} << 31;
    static constexpr std::uint32_t absent_id = ~closed_bit;
    std::uint32_t stamp = 0;
    std::uint32_t node[2] = {absent_id, absent_id};
};

static_assert(sizeof(CompactSpineOpen) == 16);

struct SpineRunAux {
    std::vector<CompactSpineOpen> heap;
    std::uint32_t direct_stamp = 0;
    std::vector<DirectPairSlot> direct;
    std::array<std::int64_t, directions> step_xy{};
    std::array<std::int64_t, directions> leg_run_cost{};
    std::vector<std::uint8_t> layer_other_goal;
    std::vector<std::uint8_t> layer_other_nongoal;
    std::int64_t run_steps = 0;
    std::int64_t min_via_flip = 0;
    Nm swing = 0;
    Point end_to{};
    Nm drill_box = 0;
    Nm extra_lb_thresh = 0;
    Nm nbhd_pad = 0;
    bool has_soft = false;
    bool has_hist = false;
    std::uint32_t current_xy = 0;
    std::size_t first_open_layer = 0;
};

thread_local SpineRunAux spine_run_aux;

void init_run_aux_tables(SpineState& state, SpineRunAux& aux, std::size_t layer_count) {
    const std::int64_t row_stride = static_cast<std::int64_t>(state.grid.cols);
    for (std::size_t h = 0; h < directions; ++h) {
        aux.step_xy[h] = static_cast<std::int64_t>(step_y[h]) * row_stride + static_cast<std::int64_t>(step_x[h]);
        aux.leg_run_cost[h] = aux.run_steps * ((h & 1u) == 0 ? straight : diagonal);
    }
    aux.layer_other_goal.assign(layer_count, 0);
    aux.layer_other_nongoal.assign(layer_count, 0);
    for (std::size_t from = state.low; from <= state.high; ++from) {
        for (std::size_t to = state.low; to <= state.high; ++to) {
            if (to == from || state.grid.layer_to_slot[to] < 0) continue;
            if (state.goal_has_layer[to] != 0) aux.layer_other_goal[from] = 1;
            else aux.layer_other_nongoal[from] = 1;
        }
    }
    if (aux.direct.size() < state.grid.total_slots) aux.direct.resize(state.grid.total_slots);
    if (++aux.direct_stamp == 0) {
        for (DirectPairSlot& ds : aux.direct) ds.stamp = 0;
        aux.direct_stamp = 1;
    }
    aux.heap.clear();
    for (const SpineOpen& item : state.arena.heap)
        heap4_push(aux.heap, CompactSpineOpen::make_node(item.estimate, item.serial, item.node, item.order));
    state.arena.heap.clear();
}

int turned_fast(const Search& engine, const SpineRunAux& aux, const Cell& cell, Point at, int heading) {
    if (aux.swing <= 0) return 0;
    if (std::abs(at.x - aux.end_to.x) > aux.swing || std::abs(at.y - aux.end_to.y) > aux.swing) return 0;
    return engine.turned_at(cell, heading);
}

std::uint32_t lookup_state(const SpineState& state, const SpineRunAux& aux, std::uint32_t slot, int side, int turned,
                           std::uint64_t& skey_out, bool& is_closed_out) {
    if (turned == 0 && side != 0) {
        const DirectPairSlot& ds = aux.direct[slot];
        if (ds.stamp != aux.direct_stamp) {
            is_closed_out = false;
            return SpineState::none_node;
        }
        const std::uint32_t val = ds.node[side > 0 ? 1u : 0u];
        if ((val & DirectPairSlot::closed_bit) != 0) {
            is_closed_out = true;
            return SpineState::none_node;
        }
        is_closed_out = false;
        return val == DirectPairSlot::absent_id ? SpineState::none_node : val;
    }
    skey_out = SpineState::pack_key(slot, side, turned);
    const std::uint32_t id = state.lookup(skey_out);
    if (id != SpineState::none_node && (state.arena.nodes[id].flags & flag_closed) != 0) {
        is_closed_out = true;
        return SpineState::none_node;
    }
    is_closed_out = false;
    return id;
}

std::uint32_t insert_state(SpineState& state, SpineRunAux& aux, std::uint32_t slot, int side, int turned,
                           std::uint64_t skey, const SpineNode& fresh) {
    if (turned == 0 && side != 0) {
        const std::uint32_t id = static_cast<std::uint32_t>(state.arena.nodes.size());
        state.arena.nodes.push_back(fresh);
        DirectPairSlot& ds = aux.direct[slot];
        if (ds.stamp != aux.direct_stamp) {
            ds.stamp = aux.direct_stamp;
            ds.node[0] = DirectPairSlot::absent_id;
            ds.node[1] = DirectPairSlot::absent_id;
        }
        ds.node[side > 0 ? 1u : 0u] = id;
        return id;
    }
    return state.insert_node(skey, fresh);
}

bool clear_of_drills_fast(const Search& engine, const SpineRunAux& aux, const Cell& cell, Point at, int heading, int side,
                          Point first_drill, Point second_drill) {
    const Nm box = aux.drill_box;
    const bool far_second = std::abs(at.x - second_drill.x) > box || std::abs(at.y - second_drill.y) > box;
    const bool far_first = std::abs(at.x - first_drill.x) > box || std::abs(at.y - first_drill.y) > box;
    if (far_second && far_first) return true;
    return engine.clear_of_drills_at(cell, heading, side, first_drill, second_drill);
}

bool via_drills_too_close(Point v1, Point v2, Point d1, Point d2, Nm apart) {
    const auto close = [&](Point a, Point b) {
        return std::abs(a.x - b.x) < apart && std::abs(a.y - b.y) < apart && length_of(a, b) < static_cast<double>(apart);
    };
    return close(v1, d1) || close(v1, d2) || close(v2, d1) || close(v2, d2);
}

bool cell_barred_fast(const SpineState& state, const Cell& cell, Point at) {
    return state.has_lanes && spine_cell_maybe_barred(state.grid, cell.layer, at) && state.engine.barred(cell);
}

void push_or_relax_spine_node(SpineState& state, SpineRunAux& aux, std::uint32_t existing, std::uint32_t slot,
                              int side, int turned, std::uint64_t skey, std::int64_t cost, std::int64_t straight_steps,
                              std::int64_t since_via, std::uint64_t written, std::uint32_t parent, std::uint32_t hub_slot,
                              Point first_drill, Point second_drill, int heading, std::uint8_t flags,
                              std::int64_t f, std::uint64_t heap_serial, std::uint32_t order) {
    if (existing != SpineState::none_node) {
        SpineNode& dst = state.arena.nodes[existing];
        dst.cost = cost;
        dst.written = written;
        dst.parent = parent;
        dst.heading = static_cast<std::uint8_t>(heading);
        dst.side = static_cast<std::int8_t>(side);
        dst.hub_slot = hub_slot;
        dst.straight_steps = straight_steps;
        dst.since_via = since_via;
        dst.first_drill = first_drill;
        dst.second_drill = second_drill;
        dst.flags = flags;
        heap4_push(aux.heap, CompactSpineOpen::make_node(f, heap_serial, existing, order));
        return;
    }
    if (turned == 0 && side != 0) skey = SpineState::pack_key(slot, side, 0);
    SpineNode fresh{skey, cost, straight_steps, since_via, written, parent, slot, hub_slot,
                    first_drill, second_drill, static_cast<std::int8_t>(side), static_cast<std::uint8_t>(heading), flags};
    const std::uint32_t id = insert_state(state, aux, slot, side, turned, skey, fresh);
    heap4_push(aux.heap, CompactSpineOpen::make_node(f, heap_serial, id, order));
}

std::int64_t pending_via_extra_lb(const SpineState& state, const SpineRunAux& aux, Point land_pt, int out_side, bool other_has_goal) {
    if (!state.wrong_polarity(land_pt, out_side)) return 0;
    if (!other_has_goal) return state.flip_turn_cost;
    const Nm dx = std::abs(land_pt.x - aux.end_to.x);
    const Nm dy = std::abs(land_pt.y - aux.end_to.y);
    return (dx > aux.extra_lb_thresh || dy > aux.extra_lb_thresh || length_of(land_pt, aux.end_to) > static_cast<double>(aux.extra_lb_thresh))
               ? aux.min_via_flip
               : std::int64_t{0};
}

}

bool SpineState::goal_reached(const SpineNode& here, const Cell& here_cell, std::uint8_t here_gate) const {
    if ((here_gate & gate_goal) == 0) return false;
    if (!engine.oriented_) return true;
    const int here_heading = static_cast<int>(here.heading);
    const std::int64_t min_run = (here.flags & (flag_bent | flag_drilled)) == 0
                                     ? std::min<std::int64_t>(2, engine.least_run_)
                                     : engine.least_run_;
    return here_heading != undirected && here.side != 0 && here.straight_steps >= min_run &&
           Search::facing(here_heading, engine.far_axis_) == static_cast<int>(here.side) &&
           ((here_gate & gate_end) == 0 ? engine.arriving_ok(here_cell, here_heading, false) : here_heading == engine.end_heading_);
}

void SpineState::try_via_turn_layer(const SpinePending& pvia, const SpineNode& here, const Cell& hub, std::int64_t run_steps,
                                    std::size_t layer, int out, int side, std::int64_t lc, std::int64_t lr, std::uint32_t land_xy,
                                    std::int64_t leg_out, std::int64_t cost, std::int64_t planar_est, Point first_via, Point second_via,
                                    int delta, bool flip, std::uint32_t& order) {
    SpineRunAux& aux = spine_run_aux;
    const std::int64_t layer_cost = cost + arena.dest_ref_toll[layer - low];
    if (best && layer_cost + engine.greed_ * planar_est / greed_base >= best_cost) return;
    const Cell landing{lc, lr, layer};
    const Point land_pt = engine.point(landing);
    const std::uint32_t land_slot = grid.slot_of(layer, land_xy);
    const int turned = turned_fast(engine, aux, landing, land_pt, out);
    std::uint64_t skey = 0;
    bool is_closed = false;
    const std::uint32_t existing = lookup_state(*this, aux, land_slot, side, turned, skey, is_closed);
    if (is_closed) return;
    if (existing != none_node) {
        const SpineNode& dst = arena.nodes[existing];
        if (dst.cost < layer_cost || (dst.cost == layer_cost && dst.written <= pvia.serial)) return;
    }
    if (!open_spine(land_slot, landing)) return;
    const bool check_split = engine.bound_ && spine_layer_has_split_ref(layer);
    if (check_split) {
        const Point hub_pt = engine.point(hub);
        Point p1_off{}, p2_off{};
        spine_pair_offsets(out, side, p1_off, p2_off);
        if (!engine.bound_segment_clear(first_via, {hub_pt.x + p1_off.x, hub_pt.y + p1_off.y}, layer) ||
            !engine.bound_segment_clear(second_via, {hub_pt.x + p2_off.x, hub_pt.y + p2_off.y}, layer))
            return;
    }
    const std::size_t leave = static_cast<std::size_t>(out);
    Cell prev{hub.column, hub.row, layer};
    std::uint32_t prev_slot = grid.slot_of(layer, pvia.hub_xy);
    if (engine.oriented_ && !pair_clear_spine(prev_slot, prev, out, side)) return;
    int prev_under = check_split ? under_spine(prev_slot, prev) : 0;
    for (std::int64_t step = 1; step <= run_steps; ++step) {
        const std::int64_t sc = hub.column + step * step_x[leave];
        const std::int64_t sr = hub.row + step * step_y[leave];
        if (!grid.in_bounds(sc, sr)) return;
        const std::uint32_t sslot = static_cast<std::uint32_t>(static_cast<std::int64_t>(prev_slot) + aux.step_xy[leave]);
        const Cell cell{sc, sr, layer};
        const Point sat = engine.point(cell);
        if (!open_spine(sslot, cell) || cell_barred_fast(*this, cell, sat) ||
            (engine.oriented_ && !pair_clear_spine(sslot, cell, out, side)))
            return;
        if (check_split) {
            const int cur_under = under_spine(sslot, cell);
            if (engine.parts_core(prev, cell, prev_under, cur_under, true)) return;
            prev_under = cur_under;
        }
        prev = cell;
        prev_slot = sslot;
    }
    const std::int64_t tie_bias = goal_has_layer[layer] != 0 ? 0 : off_layer_rank[layer];
    const std::int64_t layer_f = layer_cost + engine.greed_ * planar_est / greed_base +
                                 spine_extra_lb(layer, land_pt, side) + tie_bias;
    const std::uint8_t jump_flags = static_cast<std::uint8_t>(flag_jumped | flag_drilled | (flip ? flag_flipped : 0));
    const std::int64_t straight_steps = delta == 0 ? here.straight_steps + 2 * run_steps : run_steps;
    push_or_relax_spine_node(*this, aux, existing, land_slot, side, turned, skey, layer_cost, straight_steps, leg_out,
                             pvia.serial, pvia.node, pvia.hub_slot, first_via, second_via, out, jump_flags,
                             layer_f, pvia.serial, ++order);
}

bool SpineState::try_via_turn(const SpinePending& pvia, const SpineNode& here, const Cell& hub, std::int64_t run_steps,
                              std::int64_t hop_penalty, std::int64_t leg_in, std::int64_t hub_dam, ViaTurn vt,
                              std::array<std::int8_t, directions>& pdrill_local, std::uint32_t& order, bool& layer_blocked) {
    const int delta = vt.delta;
    if ((delta != 0 || vt.flip) && !engine.oriented_) return true;
    const int here_heading = static_cast<int>(here.heading);
    const int here_side = static_cast<int>(here.side);
    const bool here_drilled = (here.flags & flag_drilled) != 0;
    const int out = (here_heading + delta + directions) % directions;
    const std::size_t leave = static_cast<std::size_t>(out);
    const std::int64_t lc = hub.column + run_steps * step_x[leave];
    const std::int64_t lr = hub.row + run_steps * step_y[leave];
    if (!grid.in_bounds(lc, lr)) return true;
    const int side = vt.flip ? -here_side : here_side;
    const int via_h = (delta == 2 || delta == -2) ? (here_heading + (vt.flip ? -delta : delta) / 2 + directions) % directions : here_heading;
    const Point hub_pt = engine.point(hub);
    Point v1_off{}, v2_off{};
    spine_via_offsets(via_h, here_side, v1_off, v2_off);
    const Point first_via{hub_pt.x + v1_off.x, hub_pt.y + v1_off.y};
    const Point second_via{hub_pt.x + v2_off.x, hub_pt.y + v2_off.y};
    if (here_drilled && via_drills_too_close(first_via, second_via, here.first_drill, here.second_drill, engine.pair_apart_)) {
        layer_blocked = true;
        return true;
    }
    const int turn_steps = std::abs(delta) + (vt.flip ? static_cast<int>(pair_via_flip_extra_turns.value) : 0);
    const std::int64_t leg_out = spine_run_aux.leg_run_cost[leave];
    const std::int64_t cost = here.cost + engine.via_ + hop_penalty + leg_in + leg_out + turn_steps * engine.turn_ + hub_dam;
    const std::int64_t planar_est = estimate_planar(lc, lr);
    if (best && cost + engine.greed_ * planar_est / greed_base >= best_cost) return true;
    std::int8_t& pd = pdrill_local[static_cast<std::size_t>(via_h)];
    if (pd < 0) pd = pair_drills_spine(pvia.hub_xy, hub, via_h, here_side) ? 1 : 0;
    if (pd == 0) return true;
    if (engine.bound_ && spine_layer_has_split_ref(hub.layer)) {
        Point p1_off{}, p2_off{};
        spine_pair_offsets(here_heading, here_side, p1_off, p2_off);
        if (!engine.bound_segment_clear({hub_pt.x + p1_off.x, hub_pt.y + p1_off.y}, first_via, hub.layer) ||
            !engine.bound_segment_clear({hub_pt.x + p2_off.x, hub_pt.y + p2_off.y}, second_via, hub.layer)) {
            layer_blocked = true;
            return true;
        }
    }
    const std::uint32_t land_xy = static_cast<std::uint32_t>(static_cast<std::int64_t>(pvia.hub_xy) + run_steps * spine_run_aux.step_xy[leave]);
    for (std::size_t layer = low; layer <= high; ++layer)
        if (arena.dest_hub_open[layer - low] != 0)
            try_via_turn_layer(pvia, here, hub, run_steps, layer, out, side, lc, lr, land_xy, leg_out, cost, planar_est, first_via, second_via, delta, vt.flip, order);
    return true;
}

bool SpineState::check_hub_dest_open(const Cell& here_cell, const Cell& hub, std::uint32_t hub_xy) {
    const std::size_t layer_span = high - low + 1;
    if (arena.dest_hub_open.size() < layer_span) {
        arena.dest_hub_open.resize(layer_span, 0);
        arena.dest_ref_toll.resize(layer_span, 0);
    }
    const Point hub_pt = engine.point(hub);
    for (std::size_t layer = low; layer <= high; ++layer) {
        const std::size_t li = layer - low;
        if (layer == here_cell.layer || grid.layer_to_slot[layer] < 0) {
            arena.dest_hub_open[li] = 0;
            continue;
        }
        const Cell hub_on{hub.column, hub.row, layer};
        if (open_spine(grid.slot_of(layer, hub_xy), hub_on) && !cell_barred_fast(*this, hub_on, hub_pt)) {
            arena.dest_hub_open[li] = 1;
            spine_run_aux.first_open_layer = layer;
            return true;
        }
        arena.dest_hub_open[li] = 0;
    }
    return false;
}

bool SpineState::check_hub_approach(const SpineNode& here, const Cell& here_cell, const Cell& hub, std::int64_t run_steps) {
    const SpineRunAux& aux = spine_run_aux;
    const int here_heading = static_cast<int>(here.heading);
    const int here_side = static_cast<int>(here.side);
    const std::size_t way = static_cast<std::size_t>(here_heading);
    const bool check_split = engine.bound_ && spine_layer_has_split_ref(here_cell.layer);
    const int here_under = check_split ? under_spine(here.slot, here_cell) : 0;
    std::uint32_t sslot = here.slot;
    for (std::int64_t step = 1; step <= run_steps; ++step) {
        const std::int64_t sc = here_cell.column + step * step_x[way];
        const std::int64_t sr = here_cell.row + step * step_y[way];
        if (!grid.in_bounds(sc, sr)) return false;
        sslot = static_cast<std::uint32_t>(static_cast<std::int64_t>(sslot) + aux.step_xy[way]);
        const Cell scell{sc, sr, here_cell.layer};
        const Point sat = engine.point(scell);
        const bool ok = open_spine(sslot, scell) && !cell_barred_fast(*this, scell, sat) &&
                        (!engine.oriented_ || pair_clear_spine(sslot, scell, here_heading, here_side)) &&
                        !(check_split && engine.parts_core(here_cell, scell, here_under, under_spine(sslot, scell), true));
        if (!ok) return false;
    }
    return check_hub_dest_open(here_cell, hub, grid.xy_of(hub.column, hub.row));
}

bool SpineState::expand_pending_via(const SpinePending& pvia) {
    const SpineRunAux& aux = spine_run_aux;
    const SpineNode here = arena.nodes[pvia.node];
    const Cell here_cell = grid.decode(here.slot);
    const int here_heading = static_cast<int>(here.heading);
    const bool here_drilled = (here.flags & flag_drilled) != 0;
    const std::uint16_t pbit = pending_bit(here_heading, static_cast<int>(here.side));
    if (arena.pending_gen[pvia.hub_slot] == pending_s && (arena.pending_mask[pvia.hub_slot] & pbit) != 0) return true;
    const std::size_t way = static_cast<std::size_t>(here_heading);
    const Cell hub{here_cell.column + aux.run_steps * step_x[way], here_cell.row + aux.run_steps * step_y[way], here_cell.layer};
    if (!check_hub_approach(here, here_cell, hub, aux.run_steps)) return true;
    if (++pending_opened > engine.setup_.budget) return false;
    if (!via_fits_spine(pvia.hub_xy, hub)) return true;
    const std::int64_t hop_penalty = (here_drilled && here.since_via < engine.min_hop_cost_) ? engine.via_ : 0;
    const std::int64_t hub_dam = dam_toll_spine(pvia.hub_xy);
    const std::int64_t leg_in = aux.leg_run_cost[way];
    const Point hub_pt = engine.point(hub);
    const std::size_t first_open = aux.first_open_layer;
    arena.dest_ref_toll[first_open - low] = engine.ref_mismatch_toll(here_cell.layer, first_open, hub_pt);
    for (std::size_t layer = first_open + 1; layer <= high; ++layer) {
        const std::size_t li = layer - low;
        if (layer == here_cell.layer || grid.layer_to_slot[layer] < 0) {
            arena.dest_hub_open[li] = 0;
            continue;
        }
        const Cell hub_on{hub.column, hub.row, layer};
        const bool hub_open = open_spine(grid.slot_of(layer, pvia.hub_xy), hub_on) && !cell_barred_fast(*this, hub_on, hub_pt);
        arena.dest_hub_open[li] = hub_open ? 1 : 0;
        if (hub_open) arena.dest_ref_toll[li] = engine.ref_mismatch_toll(here_cell.layer, layer, hub_pt);
    }
    std::uint32_t order = 0;
    std::array<std::int8_t, directions> pdrill_local;
    pdrill_local.fill(-1);
    bool layer_blocked = false;
    for (const ViaTurn vt : via_turns)
        try_via_turn(pvia, here, hub, aux.run_steps, hop_penalty, leg_in, hub_dam, vt, pdrill_local, order, layer_blocked);
    if (!layer_blocked && hop_penalty == 0) {
        if (arena.pending_gen[pvia.hub_slot] != pending_s) {
            arena.pending_gen[pvia.hub_slot] = pending_s;
            arena.pending_mask[pvia.hub_slot] = 0;
        }
        arena.pending_mask[pvia.hub_slot] = static_cast<std::uint16_t>(arena.pending_mask[pvia.hub_slot] | pbit);
    }
    return true;
}

void SpineState::expand_neighbors(std::uint32_t node_id, const SpineNode& here, const Cell& here_cell, std::uint8_t here_gate) {
    SpineRunAux& aux = spine_run_aux;
    const std::uint32_t here_xy = aux.current_xy;
    const std::uint32_t layer_base = here.slot - here_xy;
    const bool check_split = engine.bound_ && spine_layer_has_split_ref(here_cell.layer);
    int here_under = 0;
    bool here_uniform = false;
    if (check_split) {
        here_under = under_spine(here.slot, here_cell);
        if (here_under > 0) {
            const Point p0 = engine.point(here_cell);
            const Box nbhd{p0.x - aux.nbhd_pad, p0.y - aux.nbhd_pad, p0.x + aux.nbhd_pad, p0.y + aux.nbhd_pad};
            here_uniform = engine.world_.plane_box_uniform(here_cell.layer, nbhd, here_under);
        }
    }
    const int here_heading = static_cast<int>(here.heading);
    const bool here_start = (here.flags & flag_start) != 0;
    const bool here_drilled = (here.flags & flag_drilled) != 0;
    const auto try_step = [&](int heading, int bend) {
        if (here_start && !engine.start_heading_allowed(here_cell, heading, (here_gate & gate_start) != 0)) return;
        const std::size_t h = static_cast<std::size_t>(heading);
        const std::int64_t nc = here_cell.column + step_x[h];
        const std::int64_t nr = here_cell.row + step_y[h];
        if (!grid.in_bounds(nc, nr)) return;
        int side = static_cast<int>(here.side);
        if (engine.oriented_) {
            if (side == 0) side = Search::facing(heading, engine.near_axis_);
            if (side == 0) return;
        }
        const std::uint32_t nxy = static_cast<std::uint32_t>(static_cast<std::int64_t>(here_xy) + aux.step_xy[h]);
        const std::uint32_t ns = layer_base + nxy;
        const Cell cell{nc, nr, here_cell.layer};
        const Point at = engine.point(cell);
        const int turned = turned_fast(engine, aux, cell, at, heading);
        std::uint64_t skey = 0;
        bool is_closed = false;
        const std::uint32_t existing = lookup_state(*this, aux, ns, side, turned, skey, is_closed);
        if (is_closed) return;
        const std::int64_t step_len = (heading & 1) == 0 ? straight : diagonal;
        const std::int64_t base_cost = here.cost + step_len + bend * engine.turn_;
        if (existing != none_node && !aux.has_soft && arena.nodes[existing].cost <= base_cost) return;
        const bool is_goal = arena.gate_gen[ns] == gate_s && (arena.gate_val[ns] & gate_goal) != 0;
        if ((engine.oriented_ || !is_goal) && cell_barred_fast(*this, cell, at)) return;
        if ((!is_goal || !engine.setup_.sense.empty()) && !open_spine(ns, cell)) return;
        if (check_split && !here_uniform && engine.parts_core(here_cell, cell, here_under, under_spine(ns, cell), true)) return;
        if (engine.oriented_) {
            if (!pair_clear_spine(ns, cell, heading, side)) return;
            if (here_drilled && !clear_of_drills_fast(engine, aux, cell, at, heading, side, here.first_drill, here.second_drill)) return;
            if (here_heading == undirected && !pair_clear_spine(here.slot, here_cell, heading, side)) return;
            if (bend > 0 && !corner_clear_spine(here.slot, here_cell, here_heading, heading, side)) return;
        }
        const std::int64_t cost = base_cost +
                                  (aux.has_soft ? crossing_spine(here.slot, ns) : std::int64_t{0}) +
                                  (has_way ? stray_spine(cell, step_len) : std::int64_t{0}) +
                                  (aux.has_hist ? engine.hist_step(cell, step_len) : std::int64_t{0}) +
                                  (engine.xtalk_active_ ? xtalk_spine(ns, cell, heading, step_len) : std::int64_t{0});
        if (existing != none_node && arena.nodes[existing].cost <= cost) return;
        const std::int64_t straight_steps = heading == here_heading ? here.straight_steps + 1 : 1;
        const std::int64_t since_via = here_drilled ? here.since_via + step_len : 0;
        const std::uint8_t flags = static_cast<std::uint8_t>(
            (here_drilled ? flag_drilled : 0) | ((bend > 0 || (here.flags & flag_bent) != 0) ? flag_bent : 0));
        const std::int64_t tie_bias = goal_has_layer[cell.layer] != 0 ? 0 : off_layer_rank[cell.layer];
        const std::int64_t f = cost + engine.greed_ * estimate_planar(nc, nr) / greed_base +
                               spine_extra_lb(cell.layer, at, side) + tie_bias;
        const std::uint64_t cur_serial = serial++;
        push_or_relax_spine_node(*this, aux, existing, ns, side, turned, skey, cost, straight_steps, since_via,
                                 cur_serial, node_id, 0, here.first_drill, here.second_drill, heading, flags,
                                 f, cur_serial, 0);
    };
    if (here_heading != undirected) {
        if (here.straight_steps < engine.least_run_) {
            try_step(here_heading, 0);
            return;
        }
        const auto& hs = spine_valid_headings[static_cast<std::size_t>(here_heading)];
        const auto& bs = spine_valid_bends[static_cast<std::size_t>(here_heading)];
        for (std::size_t k = 0; k < hs.size(); ++k) try_step(hs[k], bs[k]);
        return;
    }
    for (int heading = 0; heading < directions; ++heading) try_step(heading, 0);
}

void SpineState::queue_pending_via(std::uint32_t node_id, const SpineNode& here, const Cell& here_cell) {
    SpineRunAux& aux = spine_run_aux;
    const int here_heading = static_cast<int>(here.heading);
    const bool here_start = (here.flags & flag_start) != 0;
    if (engine.spine_via_ == 0 || here_start || here_heading == undirected || here_cell.layer < low || here_cell.layer > high) return;
    const bool other_has_goal = aux.layer_other_goal[here_cell.layer] != 0;
    const bool other_has_nongoal = aux.layer_other_nongoal[here_cell.layer] != 0;
    if (!other_has_goal && !other_has_nongoal) return;
    const std::size_t way = static_cast<std::size_t>(here_heading);
    const std::int64_t hc = here_cell.column + aux.run_steps * step_x[way];
    const std::int64_t hr = here_cell.row + aux.run_steps * step_y[way];
    if (!grid.in_bounds(hc, hr)) return;
    const std::uint32_t here_xy = aux.current_xy;
    const std::uint32_t layer_base = here.slot - here_xy;
    const std::uint32_t step1_slot = static_cast<std::uint32_t>(static_cast<std::int64_t>(here.slot) + aux.step_xy[way]);
    const std::uint32_t hub_xy = static_cast<std::uint32_t>(static_cast<std::int64_t>(here_xy) + aux.run_steps * aux.step_xy[way]);
    const std::uint32_t hub_slot = layer_base + hub_xy;
    const std::uint16_t pbit = pending_bit(here_heading, here.side);
    if (arena.pending_gen[hub_slot] == pending_s && (arena.pending_mask[hub_slot] & pbit) != 0) return;
    if (arena.drill_gen[hub_xy] == drill_s && (arena.drill_val[hub_xy] & val_free) == 0) return;
    if (arena.legal_gen[step1_slot] == legal_s && (arena.legal_val[step1_slot] & val_free) == 0) return;
    if (arena.legal_gen[hub_slot] == legal_s && (arena.legal_val[hub_slot] & val_free) == 0) return;
    if (engine.oriented_) {
        if (arena.paired_gen[step1_slot] == paired_s && (arena.paired_known[step1_slot] & pbit) != 0 && (arena.paired_ok[step1_slot] & pbit) == 0) return;
        if (arena.paired_gen[hub_slot] == paired_s && (arena.paired_known[hub_slot] & pbit) != 0 && (arena.paired_ok[hub_slot] & pbit) == 0) return;
    }
    const bool here_drilled = (here.flags & flag_drilled) != 0;
    const std::int64_t hop_penalty = (here_drilled && here.since_via < engine.min_hop_cost_) ? engine.via_ : 0;
    const std::int64_t base_via_cost = here.cost + engine.via_ + hop_penalty + aux.leg_run_cost[way];
    bool any_delta = false;
    std::int64_t min_f = 0, min_prune = 0;
    for (const ViaTurn vt : via_turns) {
        if ((vt.delta != 0 || vt.flip) && !engine.oriented_) continue;
        const int out = (here_heading + vt.delta + directions) % directions;
        const std::size_t leave = static_cast<std::size_t>(out);
        const std::int64_t lc = hc + aux.run_steps * step_x[leave];
        const std::int64_t lr = hr + aux.run_steps * step_y[leave];
        if (!grid.in_bounds(lc, lr)) continue;
        const int out_side = vt.flip ? -static_cast<int>(here.side) : static_cast<int>(here.side);
        const int turn_steps = std::abs(vt.delta) + (vt.flip ? static_cast<int>(pair_via_flip_extra_turns.value) : 0);
        const Point land_pt{engine.board_.outline.x0 + lc * engine.setup_.pitch, engine.board_.outline.y0 + lr * engine.setup_.pitch};
        const std::int64_t min_extra = pending_via_extra_lb(*this, aux, land_pt, out_side, other_has_goal);
        const std::int64_t planar_lb = base_via_cost + aux.leg_run_cost[leave] + turn_steps * engine.turn_ +
                                       engine.greed_ * estimate_planar(lc, lr) / greed_base;
        const std::int64_t f_lb = planar_lb + min_extra;
        if (!any_delta || f_lb < min_f) min_f = f_lb;
        if (!any_delta || planar_lb < min_prune) min_prune = planar_lb;
        any_delta = true;
    }
    if (!any_delta || (best && min_prune >= best_cost)) return;
    arena.pending.push_back({node_id, hub_xy, hub_slot, serial});
    heap4_push(aux.heap, CompactSpineOpen::make_event(min_f, serial++, static_cast<std::uint32_t>(arena.pending.size())));
}

std::optional<Path> Search::run_spine_flat(const std::vector<Cell>& starts, const std::vector<Cell>& ends) {
    FlatGrid grid;
    if (!can_run_spine_flat(starts, ends, grid)) return std::nullopt;
    const std::pair<std::size_t, std::size_t> layers = *span();
    SpineState state{*this, spine_arena, std::move(grid), 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                     layers.first, layers.second, 0, false, !lanes_.empty(), 0, {}, {}, {}, {}, 0, std::nullopt, 0};
    state.init_arena_and_tables(starts, ends);
    state.seed_starts(starts);
    SpineRunAux& aux = spine_run_aux;
    aux.run_steps = (spine_run_ + setup_.pitch - 1) / setup_.pitch;
    aux.min_via_flip = std::min(via_, state.flip_turn_cost);
    aux.swing = swing_;
    aux.end_to = end_to_;
    aux.drill_box = pair_keep_ + pair_offset_ + 2;
    aux.extra_lb_thresh = spine_run_ + setup_.pitch * 2;
    aux.nbhd_pad = setup_.pitch + ((spine_half_ > 0 && pair_offset_ > 0) ? (pair_offset_ + 1) : Nm{0});
    aux.has_soft = setup_.soft_from != 0;
    aux.has_hist = setup_.history != nullptr;
    init_run_aux_tables(state, aux, board_.rules.layers.size());
    while (!aux.heap.empty()) {
        const CompactSpineOpen peek = aux.heap.front();
        if (state.best && peek.estimate >= state.best_cost) return state.best;
        const CompactSpineOpen next = heap4_pop(aux.heap);
        if (next.is_event()) {
            if (!state.expand_pending_via(state.arena.pending[next.event() - 1])) {
                exhausted_ = !state.best;
                return state.best;
            }
            continue;
        }
        const std::uint32_t node_id = next.node();
        SpineNode& visit = state.arena.nodes[node_id];
        if ((visit.flags & flag_closed) != 0) continue;
        visit.flags = static_cast<std::uint8_t>(visit.flags | flag_closed);
        if (visit.side != 0 && (visit.key & static_cast<std::uint64_t>(2 * directions - 1)) == 0)
            aux.direct[visit.slot].node[visit.side > 0 ? 1u : 0u] |= DirectPairSlot::closed_bit;
        if (++opened_ > setup_.budget) {
            exhausted_ = !state.best;
            return state.best;
        }
        const SpineNode here = visit;
        const Cell here_cell = state.grid.decode_with_xy(here.slot, aux.current_xy);
        const std::uint8_t here_gate = state.arena.gate_gen[here.slot] == state.gate_s ? state.arena.gate_val[here.slot] : 0;
        if (state.goal_reached(here, here_cell, here_gate)) {
            if (!tolled_ends_) return state.trace_spine(node_id);
            const std::int64_t cost = here.cost + end_toll(here_cell, end_to_);
            if (!state.best || cost < state.best_cost) {
                crossed_.clear();
                state.best = state.trace_spine(node_id);
                state.best_cost = cost;
            }
        }
        state.expand_neighbors(node_id, here, here_cell, here_gate);
        state.queue_pending_via(node_id, here, here_cell);
    }
    return state.best;
}

}
