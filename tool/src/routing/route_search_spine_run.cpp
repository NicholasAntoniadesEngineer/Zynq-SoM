#include "route_search_internal.hpp"

namespace schgen::route::search_detail {

bool spine_cell_maybe_barred(const FlatGrid& grid, std::size_t layer, Point at);
bool spine_layer_has_split_ref(std::size_t layer);
bool spine_plane_box_single_region(std::size_t layer, const Box& box);
void spine_via_offsets(int heading, int side, Point& first_off, Point& second_off);
void spine_pair_offsets(int heading, int side, Point& first_off, Point& second_off);
bool spine_has_live_grid();
bool spine_has_live_via();
bool spine_live_bit_blocked(const FlatGrid& grid, std::size_t layer, std::int64_t col, std::int64_t row);
bool spine_via_bit_blocked(std::int64_t col, std::int64_t row);

namespace {

constexpr NamedConstant spine_bfs_precheck_pop_cap{"spine_bfs_precheck_pop_cap", 4096, "pops", "policy",
    "per-side node expansion cap for the phase-1 pre-search unposed 3D bidirectional spine reachability check"};
[[maybe_unused]] constexpr std::array route_search_spine_run_local_registry{
    spine_bfs_precheck_pop_cap};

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

struct SwingCellSlot {
    std::uint32_t stamp = 0;
    std::array<std::uint32_t, 2 * directions> node{};
};

static_assert(sizeof(CompactSpineOpen) == 16);

struct SpineRunAux {
    std::vector<CompactSpineOpen> heap;
    std::uint32_t direct_stamp = 0;
    std::vector<DirectPairSlot> direct;
    std::uint32_t swing_stamp = 0;
    std::vector<SwingCellSlot> swing_grid;
    std::int64_t swing_c0 = 0, swing_c1 = -1, swing_r0 = 0, swing_r1 = -1;
    std::size_t swing_cols = 0, swing_xy = 0;
    bool swing_ready = false;
    std::array<std::int64_t, directions> step_xy{};
    std::array<std::int64_t, directions> leg_run_cost{};
    std::vector<std::uint8_t> layer_other_goal;
    std::vector<std::uint8_t> layer_other_nongoal;
    std::int64_t run_steps = 0;
    std::int64_t min_via_flip = 0;
    Nm swing = 0;
    __int128 swing_sq = 0;
    Point end_to{};
    Nm drill_box = 0;
    Nm extra_lb_thresh = 0;
    Nm pair_split_pad = 0;
    Nm nbhd_pad = 0;
    bool has_soft = false;
    bool has_hist = false;
    std::uint32_t current_xy = 0;
    std::size_t first_open_layer = 0;
    Box window{};
    Box outline{};
    Nm edge_cl = 0;
    Nm spine_r = 0;
    Nm spine_via = 0;
    bool oriented = false;
    std::vector<std::uint16_t> bfs_vis;
    std::uint16_t bfs_epoch = 0;
    std::vector<std::uint32_t> bfs_q_fwd;
    std::vector<std::uint32_t> bfs_q_bwd;
};

thread_local SpineRunAux spine_run_aux;

void init_swing_grid(const SpineState& state, SpineRunAux& aux, Nm ox, Nm oy, Nm pitch) {
    aux.swing_ready = false;
    if (aux.swing <= 0 || pitch <= 0) return;
    aux.swing_c0 = std::max(state.grid.min_col, floor_div(aux.end_to.x - aux.swing - ox, pitch) - 1);
    aux.swing_c1 = std::min(state.grid.max_col, floor_div(aux.end_to.x + aux.swing - ox, pitch) + 1);
    aux.swing_r0 = std::max(state.grid.min_row, floor_div(aux.end_to.y - aux.swing - oy, pitch) - 1);
    aux.swing_r1 = std::min(state.grid.max_row, floor_div(aux.end_to.y + aux.swing - oy, pitch) + 1);
    if (aux.swing_c0 > aux.swing_c1 || aux.swing_r0 > aux.swing_r1) return;
    const std::uint64_t sc = static_cast<std::uint64_t>(aux.swing_c1 - aux.swing_c0 + 1);
    const std::uint64_t sr = static_cast<std::uint64_t>(aux.swing_r1 - aux.swing_r0 + 1);
    const std::uint64_t total = sc * sr * static_cast<std::uint64_t>(state.grid.slot_to_layer.size());
    if (total > static_cast<std::uint64_t>(constants::flat_limit.value) / static_cast<std::uint64_t>(2 * directions)) return;
    aux.swing_cols = static_cast<std::size_t>(sc);
    aux.swing_xy = static_cast<std::size_t>(sc * sr);
    if (aux.swing_grid.size() < static_cast<std::size_t>(total)) aux.swing_grid.resize(static_cast<std::size_t>(total));
    if (++aux.swing_stamp == 0) {
        for (SwingCellSlot& cs : aux.swing_grid) cs.stamp = 0;
        aux.swing_stamp = 1;
    }
    aux.swing_ready = true;
}

bool swing_cell_index(const SpineRunAux& aux, const FlatGrid& grid, const Cell& cell, std::size_t& out) {
    if (!aux.swing_ready || cell.column < aux.swing_c0 || cell.column > aux.swing_c1 ||
        cell.row < aux.swing_r0 || cell.row > aux.swing_r1)
        return false;
    const std::int32_t ls = grid.layer_to_slot[cell.layer];
    if (ls < 0) return false;
    out = static_cast<std::size_t>(ls) * aux.swing_xy +
          static_cast<std::size_t>(cell.row - aux.swing_r0) * aux.swing_cols +
          static_cast<std::size_t>(cell.column - aux.swing_c0);
    return true;
}

std::size_t swing_lane(int side, int turned) {
    return static_cast<std::size_t>(turned - 1) * 2u + (side > 0 ? 1u : 0u);
}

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

int turned_fast(const SpineRunAux& aux, Point at, int heading) {
    if (aux.swing <= 0) return 0;
    const Nm dx = at.x - aux.end_to.x;
    const Nm dy = at.y - aux.end_to.y;
    if (std::abs(dx) > aux.swing || std::abs(dy) > aux.swing) return 0;
    return static_cast<__int128>(dx) * static_cast<__int128>(dx) +
               static_cast<__int128>(dy) * static_cast<__int128>(dy) <=
           aux.swing_sq
               ? heading + 1
               : 0;
}

std::uint32_t lookup_state(const SpineState& state, const SpineRunAux& aux, const Cell& cell, std::uint32_t slot,
                           int side, int turned, std::uint64_t& skey_out, bool& is_closed_out) {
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
    std::size_t sidx = 0;
    if (side != 0 && turned >= 1 && turned <= directions && swing_cell_index(aux, state.grid, cell, sidx)) {
        const SwingCellSlot& cs = aux.swing_grid[sidx];
        if (cs.stamp != aux.swing_stamp) {
            is_closed_out = false;
            return SpineState::none_node;
        }
        const std::uint32_t val = cs.node[swing_lane(side, turned)];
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

std::uint32_t insert_state(SpineState& state, SpineRunAux& aux, const Cell& cell, std::uint32_t slot, int side,
                           int turned, std::uint64_t skey, const SpineNode& fresh) {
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
    std::size_t sidx = 0;
    if (side != 0 && turned >= 1 && turned <= directions && swing_cell_index(aux, state.grid, cell, sidx)) {
        const std::uint32_t id = static_cast<std::uint32_t>(state.arena.nodes.size());
        state.arena.nodes.push_back(fresh);
        SwingCellSlot& cs = aux.swing_grid[sidx];
        if (cs.stamp != aux.swing_stamp) {
            cs.stamp = aux.swing_stamp;
            cs.node.fill(DirectPairSlot::absent_id);
        }
        cs.node[swing_lane(side, turned)] = id;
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
    const __int128 apart_sq = static_cast<__int128>(apart) * static_cast<__int128>(apart);
    const auto close = [&](Point a, Point b) {
        const Nm dx = a.x - b.x;
        const Nm dy = a.y - b.y;
        return std::abs(dx) < apart && std::abs(dy) < apart &&
               static_cast<__int128>(dx) * static_cast<__int128>(dx) +
                   static_cast<__int128>(dy) * static_cast<__int128>(dy) <
                   apart_sq;
    };
    return close(v1, d1) || close(v1, d2) || close(v2, d1) || close(v2, d2);
}

bool cell_barred_fast(const SpineState& state, const Cell& cell, Point at) {
    return state.has_lanes && spine_cell_maybe_barred(state.grid, cell.layer, at) && state.engine.barred(cell);
}

void push_or_relax_spine_node(SpineState& state, SpineRunAux& aux, const Cell& cell, std::uint32_t existing, std::uint32_t slot,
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
    if (side != 0 && (turned == 0 || (aux.swing_ready && turned >= 1 && turned <= directions)))
        skey = SpineState::pack_key(slot, side, turned);
    SpineNode fresh{skey, cost, straight_steps, since_via, written, parent, slot, hub_slot,
                    first_drill, second_drill, static_cast<std::int8_t>(side), static_cast<std::uint8_t>(heading), flags};
    const std::uint32_t id = insert_state(state, aux, cell, slot, side, turned, skey, fresh);
    heap4_push(aux.heap, CompactSpineOpen::make_node(f, heap_serial, id, order));
}

std::int64_t pending_via_extra_lb(const SpineState& state, const SpineRunAux& aux, std::int64_t via_cost, Point land_pt, int out_side, bool other_has_goal) {
    const std::int64_t via_lb = other_has_goal ? std::int64_t{0} : via_cost;
    if (!state.wrong_polarity(land_pt, out_side)) return via_lb;
    if (!other_has_goal) return via_lb + state.flip_turn_cost;
    const Nm dx = std::abs(land_pt.x - aux.end_to.x);
    const Nm dy = std::abs(land_pt.y - aux.end_to.y);
    return (dx > aux.extra_lb_thresh || dy > aux.extra_lb_thresh ||
            static_cast<__int128>(dx) * dx + static_cast<__int128>(dy) * dy >
                static_cast<__int128>(aux.extra_lb_thresh) * aux.extra_lb_thresh)
               ? aux.min_via_flip
               : std::int64_t{0};
}

bool preprune_pending_via_hub(const SpineState& state, const SpineRunAux& aux, const Cell& here_cell,
                              std::int64_t hc, std::int64_t hr, std::size_t way) {
    const Point hub_pt = state.engine.point({hc, hr, here_cell.layer});
    if (!within(disc(hub_pt, aux.spine_via), aux.outline, aux.edge_cl) ||
        state.engine.spurned_hub(hub_pt, aux.spine_via))
        return false;
    if (spine_has_live_via() && spine_via_bit_blocked(hc, hr)) return false;
    if (!spine_has_live_grid()) return true;
    const Box& win = aux.window;
    for (std::int64_t step = 1; step <= aux.run_steps; ++step) {
        const std::int64_t sc = here_cell.column + step * step_x[way];
        const std::int64_t sr = here_cell.row + step * step_y[way];
        const Point sat = state.engine.point({sc, sr, here_cell.layer});
        if (sat.x < win.x0 || sat.x > win.x1 || sat.y < win.y0 || sat.y > win.y1) return false;
        if (spine_live_bit_blocked(state.grid, here_cell.layer, sc, sr)) return false;
    }
    for (std::size_t layer = state.low; layer <= state.high; ++layer) {
        if (layer == here_cell.layer || state.grid.layer_to_slot[layer] < 0) continue;
        if (!spine_live_bit_blocked(state.grid, layer, hc, hr)) return true;
    }
    return false;
}

bool expand_unposed_node(const SpineState& state, SpineRunAux& aux, std::uint32_t u,
                         std::uint16_t my_mark, std::uint16_t other_mark, std::vector<std::uint32_t>& q) {
    const FlatGrid& grid = state.grid;
    const Box& win = aux.window;
    std::uint32_t xy = 0;
    const Cell uc = grid.decode_with_xy(u, xy);
    const auto try_slot = [&](std::uint32_t v, const Cell& vc, Point pt) -> bool {
        if (aux.bfs_vis[v] == other_mark) return true;
        if (aux.bfs_vis[v] == my_mark) return false;
        if (pt.x < win.x0 || pt.x > win.x1 || pt.y < win.y0 || pt.y > win.y1) return false;
        const bool is_goal = state.arena.gate_gen[v] == state.gate_s && (state.arena.gate_val[v] & gate_goal) != 0;
        if ((aux.oriented || !is_goal) && cell_barred_fast(state, vc, pt)) return false;
        if (!is_goal && (!within(disc(pt, aux.spine_r), aux.outline, aux.edge_cl) ||
                         spine_live_bit_blocked(grid, vc.layer, vc.column, vc.row)))
            return false;
        aux.bfs_vis[v] = my_mark;
        q.push_back(v);
        return false;
    };
    for (int d = 0; d < directions; ++d) {
        const std::int64_t nc = uc.column + step_x[static_cast<std::size_t>(d)];
        const std::int64_t nr = uc.row + step_y[static_cast<std::size_t>(d)];
        if (!grid.in_bounds(nc, nr)) continue;
        const std::uint32_t v = static_cast<std::uint32_t>(static_cast<std::int64_t>(u) + aux.step_xy[static_cast<std::size_t>(d)]);
        const Cell vc{nc, nr, uc.layer};
        if (try_slot(v, vc, state.engine.point(vc))) return true;
    }
    if (aux.spine_via > 0 && uc.layer >= state.low && uc.layer <= state.high) {
        const Point pt_u = state.engine.point(uc);
        if (within(disc(pt_u, aux.spine_via), aux.outline, aux.edge_cl) && !state.engine.spurned_hub(pt_u, aux.spine_via) &&
            (!spine_has_live_via() || !spine_via_bit_blocked(uc.column, uc.row))) {
            for (std::size_t ol = state.low; ol <= state.high; ++ol) {
                if (ol == uc.layer || grid.layer_to_slot[ol] < 0) continue;
                const Cell vc{uc.column, uc.row, ol};
                if (try_slot(grid.slot_of(ol, xy), vc, pt_u)) return true;
            }
        }
    }
    return false;
}

bool spine_unposed_bfs_reachable(const SpineState& state, SpineRunAux& aux, const std::vector<std::uint32_t>& start_slots,
                                 const std::vector<Cell>& ends, std::size_t pop_limit) {
    const std::size_t total = state.grid.total_slots;
    if (aux.bfs_vis.size() < total) aux.bfs_vis.resize(total, 0);
    if (aux.bfs_epoch >= std::numeric_limits<std::uint16_t>::max() - 2u) {
        std::fill(aux.bfs_vis.begin(), aux.bfs_vis.end(), std::uint16_t{0});
        aux.bfs_epoch = 1;
    } else {
        aux.bfs_epoch = static_cast<std::uint16_t>(aux.bfs_epoch + 2u);
    }
    const std::uint16_t fwd_mark = aux.bfs_epoch;
    const std::uint16_t bwd_mark = static_cast<std::uint16_t>(aux.bfs_epoch + 1u);
    aux.bfs_q_fwd.clear();
    aux.bfs_q_bwd.clear();
    for (const std::uint32_t s : start_slots) {
        if (aux.bfs_vis[s] != fwd_mark) {
            aux.bfs_vis[s] = fwd_mark;
            aux.bfs_q_fwd.push_back(s);
        }
    }
    for (const Cell& cell : ends) {
        if (cell.layer >= state.grid.layer_to_slot.size() || state.grid.layer_to_slot[cell.layer] < 0 ||
            !state.grid.in_bounds(cell.column, cell.row))
            continue;
        if (aux.oriented && cell_barred_fast(state, cell, state.engine.point(cell))) continue;
        const std::uint32_t s = state.grid.slot_of(cell.layer, state.grid.xy_of(cell.column, cell.row));
        if (aux.bfs_vis[s] == fwd_mark) return true;
        if (aux.bfs_vis[s] != bwd_mark) {
            aux.bfs_vis[s] = bwd_mark;
            aux.bfs_q_bwd.push_back(s);
        }
    }
    std::size_t fwd_head = 0, bwd_head = 0, fwd_pops = 0, bwd_pops = 0;
    while (fwd_head < aux.bfs_q_fwd.size() && bwd_head < aux.bfs_q_bwd.size()) {
        if (pop_limit > 0 && (fwd_pops >= pop_limit || bwd_pops >= pop_limit)) return true;
        const bool do_fwd = (aux.bfs_q_fwd.size() - fwd_head) <= (aux.bfs_q_bwd.size() - bwd_head);
        if (do_fwd) {
            ++fwd_pops;
            if (expand_unposed_node(state, aux, aux.bfs_q_fwd[fwd_head++], fwd_mark, bwd_mark, aux.bfs_q_fwd)) return true;
        } else {
            ++bwd_pops;
            if (expand_unposed_node(state, aux, aux.bfs_q_bwd[bwd_head++], bwd_mark, fwd_mark, aux.bfs_q_bwd)) return true;
        }
    }
    return false;
}

struct SpineRunInit {
    Nm spine_run = 0, pitch = 0, swing = 0, pair_keep = 0, pair_offset = 0, spine_half = 0, sag = 0, spine_via = 0, edge_cl = 0;
    std::int64_t via_cost = 0;
    Point end_to{};
    Box window{};
    Box outline{};
    std::size_t layer_count = 0;
    bool has_soft = false, has_hist = false, oriented = false;
};

bool collect_spine_start_slots(const SpineState& state, std::vector<std::uint32_t>& start_slots) {
    start_slots.reserve(state.arena.nodes.size());
    for (const SpineNode& node : state.arena.nodes) start_slots.push_back(node.slot);
    return !start_slots.empty();
}

bool mark_spine_node_closed(SpineState& state, SpineRunAux& aux, std::uint32_t node_id, SpineNode& here, Cell& here_cell) {
    SpineNode& visit = state.arena.nodes[node_id];
    if ((visit.flags & flag_closed) != 0) return false;
    visit.flags = static_cast<std::uint8_t>(visit.flags | flag_closed);
    const int visit_turned = static_cast<int>(visit.key & static_cast<std::uint64_t>(2 * directions - 1));
    if (visit.side != 0 && visit_turned == 0)
        aux.direct[visit.slot].node[visit.side > 0 ? 1u : 0u] |= DirectPairSlot::closed_bit;
    here = visit;
    here_cell = state.grid.decode_with_xy(here.slot, aux.current_xy);
    if (here.side != 0 && visit_turned >= 1 && visit_turned <= directions) {
        std::size_t sidx = 0;
        if (swing_cell_index(aux, state.grid, here_cell, sidx))
            aux.swing_grid[sidx].node[swing_lane(here.side, visit_turned)] |= DirectPairSlot::closed_bit;
    }
    return true;
}

void init_spine_run_aux(SpineState& state, SpineRunAux& aux, const SpineRunInit& in) {
    aux.run_steps = (in.spine_run + in.pitch - 1) / in.pitch;
    aux.min_via_flip = std::min(in.via_cost, state.flip_turn_cost);
    aux.swing = in.swing;
    aux.swing_sq = static_cast<__int128>(in.swing) * static_cast<__int128>(in.swing);
    aux.end_to = in.end_to;
    aux.drill_box = in.pair_keep + in.pair_offset + 2;
    aux.extra_lb_thresh = in.spine_run + in.pitch * 2;
    aux.pair_split_pad = (in.spine_half > 0 && in.pair_offset > 0) ? (in.pair_offset + 1) : Nm{0};
    aux.nbhd_pad = in.pitch + aux.pair_split_pad;
    aux.has_soft = in.has_soft;
    aux.has_hist = in.has_hist;
    aux.window = in.window;
    aux.outline = in.outline;
    aux.edge_cl = in.edge_cl;
    aux.spine_r = in.spine_half + in.sag;
    aux.spine_via = in.spine_via;
    aux.oriented = in.oriented;
    init_run_aux_tables(state, aux, in.layer_count);
    init_swing_grid(state, aux, in.outline.x0, in.outline.y0, in.pitch);
}

bool via_turn_exit_split_ok(const Search& engine, const SpineRunAux& aux, std::size_t layer, Point hub_pt,
                            Point land_pt, Point first_via, Point second_via, int out, int side, bool& check_split) {
    if (!check_split) return true;
    Point p1_off{}, p2_off{};
    spine_pair_offsets(out, side, p1_off, p2_off);
    const Point s1{hub_pt.x + p1_off.x, hub_pt.y + p1_off.y};
    const Point s2{hub_pt.x + p2_off.x, hub_pt.y + p2_off.y};
    const Box all_box{
        std::min({first_via.x, second_via.x, s1.x, s2.x, hub_pt.x - aux.pair_split_pad, land_pt.x - aux.pair_split_pad}),
        std::min({first_via.y, second_via.y, s1.y, s2.y, hub_pt.y - aux.pair_split_pad, land_pt.y - aux.pair_split_pad}),
        std::max({first_via.x, second_via.x, s1.x, s2.x, hub_pt.x + aux.pair_split_pad, land_pt.x + aux.pair_split_pad}),
        std::max({first_via.y, second_via.y, s1.y, s2.y, hub_pt.y + aux.pair_split_pad, land_pt.y + aux.pair_split_pad})};
    if (spine_plane_box_single_region(layer, all_box)) {
        check_split = false;
        return true;
    }
    return engine.bound_segment_clear(first_via, s1, layer) && engine.bound_segment_clear(second_via, s2, layer);
}

struct NeighborStepCtx {
    std::uint32_t node_id = 0;
    std::uint32_t here_xy = 0;
    std::uint32_t layer_base = 0;
    int here_under = 0;
    std::int64_t turn = 0;
    std::int64_t greed = 0;
    Point near_axis{};
    bool check_split = false;
    bool here_uniform = false;
    bool oriented = false;
    bool has_sense = false;
    bool xtalk_active = false;
};

void try_spine_neighbor_step(SpineState& state, SpineRunAux& aux, const NeighborStepCtx& ctx, const SpineNode& here,
                             const Cell& here_cell, std::uint8_t here_gate, int heading, int bend) {
    const bool here_start = (here.flags & flag_start) != 0;
    if (here_start && !state.engine.start_heading_allowed(here_cell, heading, (here_gate & gate_start) != 0)) return;
    const std::size_t h = static_cast<std::size_t>(heading);
    const std::int64_t nc = here_cell.column + step_x[h];
    const std::int64_t nr = here_cell.row + step_y[h];
    if (!state.grid.in_bounds(nc, nr)) return;
    int side = static_cast<int>(here.side);
    if (ctx.oriented) {
        if (side == 0) side = Search::facing(heading, ctx.near_axis);
        if (side == 0) return;
    }
    const std::uint32_t ns = ctx.layer_base + static_cast<std::uint32_t>(static_cast<std::int64_t>(ctx.here_xy) + aux.step_xy[h]);
    const Cell cell{nc, nr, here_cell.layer};
    const Point at = state.engine.point(cell);
    const int turned = turned_fast(aux, at, heading);
    std::uint64_t skey = 0;
    bool is_closed = false;
    const std::uint32_t existing = lookup_state(state, aux, cell, ns, side, turned, skey, is_closed);
    if (is_closed) return;
    const std::int64_t step_len = (heading & 1) == 0 ? straight : diagonal;
    const std::int64_t base_cost = here.cost + step_len + bend * ctx.turn;
    if (existing != SpineState::none_node && !aux.has_soft && state.arena.nodes[existing].cost <= base_cost) return;
    const bool is_goal = state.arena.gate_gen[ns] == state.gate_s && (state.arena.gate_val[ns] & gate_goal) != 0;
    if ((ctx.oriented || !is_goal) && cell_barred_fast(state, cell, at)) return;
    if ((!is_goal || ctx.has_sense) && !state.open_spine(ns, cell)) return;
    if (ctx.check_split && !ctx.here_uniform &&
        state.engine.parts_core(here_cell, cell, ctx.here_under, state.under_spine(ns, cell), true))
        return;
    const int here_heading = static_cast<int>(here.heading);
    const bool here_drilled = (here.flags & flag_drilled) != 0;
    if (ctx.oriented) {
        if (!state.pair_clear_spine(ns, cell, heading, side)) return;
        if (here_drilled && !clear_of_drills_fast(state.engine, aux, cell, at, heading, side, here.first_drill, here.second_drill)) return;
        if (here_heading == undirected && !state.pair_clear_spine(here.slot, here_cell, heading, side)) return;
        if (bend > 0 && !state.corner_clear_spine(here.slot, here_cell, here_heading, heading, side)) return;
    }
    const std::int64_t cost = base_cost +
                              (aux.has_soft ? state.crossing_spine(here.slot, ns) : std::int64_t{0}) +
                              (state.has_way ? state.stray_spine(cell, step_len) : std::int64_t{0}) +
                              (aux.has_hist ? state.engine.hist_step(cell, step_len) : std::int64_t{0}) +
                              (ctx.xtalk_active ? state.xtalk_spine(ns, cell, heading, step_len) : std::int64_t{0});
    if (existing != SpineState::none_node && state.arena.nodes[existing].cost <= cost) return;
    const std::int64_t straight_steps = heading == here_heading ? here.straight_steps + 1 : 1;
    const std::int64_t since_via = here_drilled ? here.since_via + step_len : 0;
    const std::uint8_t flags = static_cast<std::uint8_t>(
        (here_drilled ? flag_drilled : 0) | ((bend > 0 || (here.flags & flag_bent) != 0) ? flag_bent : 0));
    const std::int64_t tie_bias = state.goal_has_layer[cell.layer] != 0 ? 0 : state.off_layer_rank[cell.layer];
    const std::int64_t f = cost + ctx.greed * state.estimate_planar(nc, nr) / greed_base +
                           state.spine_extra_lb(cell.layer, at, side) + tie_bias;
    const std::uint64_t cur_serial = state.serial++;
    push_or_relax_spine_node(state, aux, cell, existing, ns, side, turned, skey, cost, straight_steps, since_via,
                             cur_serial, ctx.node_id, 0, here.first_drill, here.second_drill, heading, flags,
                             f, cur_serial, 0);
}

}

bool spine_swing_owns(int side, std::uint64_t key) {
    if (!spine_run_aux.swing_ready || side == 0) return false;
    const int turned = static_cast<int>(key & static_cast<std::uint64_t>(2 * directions - 1));
    return turned >= 1 && turned <= directions;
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
    const Cell landing{lc, lr, layer};
    const Point land_pt = engine.point(landing);
    const std::int64_t tie_bias = goal_has_layer[layer] != 0 ? 0 : off_layer_rank[layer];
    const std::int64_t layer_f = layer_cost + engine.greed_ * planar_est / greed_base + spine_extra_lb(layer, land_pt, side) + tie_bias;
    if (best && layer_f >= best_cost) return;
    const std::uint32_t land_slot = grid.slot_of(layer, land_xy);
    const int turned = turned_fast(aux, land_pt, out);
    std::uint64_t skey = 0;
    bool is_closed = false;
    const std::uint32_t existing = lookup_state(*this, aux, landing, land_slot, side, turned, skey, is_closed);
    if (is_closed) return;
    if (existing != none_node) {
        const SpineNode& dst = arena.nodes[existing];
        if (dst.cost < layer_cost || (dst.cost == layer_cost && dst.written <= pvia.serial)) return;
    }
    if (!open_spine(land_slot, landing)) return;
    const Point hub_pt = engine.point(hub);
    bool check_split = engine.bound_ && spine_layer_has_split_ref(layer);
    if (!via_turn_exit_split_ok(engine, aux, layer, hub_pt, land_pt, first_via, second_via, out, side, check_split))
        return;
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
    const std::uint8_t jump_flags = static_cast<std::uint8_t>(flag_jumped | flag_drilled | (flip ? flag_flipped : 0));
    const std::int64_t straight_steps = delta == 0 ? here.straight_steps + 2 * run_steps : run_steps;
    push_or_relax_spine_node(*this, aux, landing, existing, land_slot, side, turned, skey, layer_cost, straight_steps, leg_out,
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
    const std::int64_t min_via_lb = spine_run_aux.layer_other_goal[hub.layer] != 0 ? std::int64_t{0} : engine.via_;
    if (best && cost + engine.greed_ * planar_est / greed_base + min_via_lb >= best_cost) return true;
    std::int8_t& pd = pdrill_local[static_cast<std::size_t>(via_h)];
    if (pd < 0) pd = pair_drills_spine(pvia.hub_xy, hub, via_h, here_side) ? 1 : 0;
    if (pd == 0) return true;
    if (engine.bound_ && spine_layer_has_split_ref(hub.layer)) {
        Point p1_off{}, p2_off{};
        spine_pair_offsets(here_heading, here_side, p1_off, p2_off);
        const Point s1{hub_pt.x + p1_off.x, hub_pt.y + p1_off.y};
        const Point s2{hub_pt.x + p2_off.x, hub_pt.y + p2_off.y};
        const Box segs_box{std::min({s1.x, first_via.x, s2.x, second_via.x}),
                           std::min({s1.y, first_via.y, s2.y, second_via.y}),
                           std::max({s1.x, first_via.x, s2.x, second_via.x}),
                           std::max({s1.y, first_via.y, s2.y, second_via.y})};
        if (!spine_plane_box_single_region(hub.layer, segs_box) &&
            (!engine.bound_segment_clear(s1, first_via, hub.layer) ||
             !engine.bound_segment_clear(s2, second_via, hub.layer))) {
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
    bool check_split = engine.bound_ && spine_layer_has_split_ref(here_cell.layer);
    if (check_split) {
        const Point p_here = engine.point(here_cell);
        const Point p_hub = engine.point(hub);
        const Box approach_box{
            std::min(p_here.x, p_hub.x) - aux.pair_split_pad, std::min(p_here.y, p_hub.y) - aux.pair_split_pad,
            std::max(p_here.x, p_hub.x) + aux.pair_split_pad, std::max(p_here.y, p_hub.y) + aux.pair_split_pad};
        if (spine_plane_box_single_region(here_cell.layer, approach_box)) check_split = false;
    }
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
    const bool check_split = engine.bound_ && spine_layer_has_split_ref(here_cell.layer);
    int here_under = 0;
    bool here_uniform = false;
    if (check_split) {
        const Point p0 = engine.point(here_cell);
        const Box nbhd{p0.x - aux.nbhd_pad, p0.y - aux.nbhd_pad, p0.x + aux.nbhd_pad, p0.y + aux.nbhd_pad};
        if (spine_plane_box_single_region(here_cell.layer, nbhd)) {
            here_under = 1;
            here_uniform = true;
        } else {
            here_under = under_spine(here.slot, here_cell);
            if (here_under > 0) here_uniform = engine.world_.plane_box_uniform(here_cell.layer, nbhd, here_under);
        }
    }
    const NeighborStepCtx ctx{
        node_id, here_xy, here.slot - here_xy, here_under, engine.turn_, engine.greed_, engine.near_axis_,
        check_split, here_uniform, engine.oriented_, !engine.setup_.sense.empty(), engine.xtalk_active_};
    const int here_heading = static_cast<int>(here.heading);
    if (here_heading != undirected) {
        if (here.straight_steps < engine.least_run_) {
            try_spine_neighbor_step(*this, aux, ctx, here, here_cell, here_gate, here_heading, 0);
            return;
        }
        const auto& hs = spine_valid_headings[static_cast<std::size_t>(here_heading)];
        const auto& bs = spine_valid_bends[static_cast<std::size_t>(here_heading)];
        for (std::size_t k = 0; k < hs.size(); ++k)
            try_spine_neighbor_step(*this, aux, ctx, here, here_cell, here_gate, hs[k], bs[k]);
        return;
    }
    for (int heading = 0; heading < directions; ++heading)
        try_spine_neighbor_step(*this, aux, ctx, here, here_cell, here_gate, heading, 0);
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
    if (!preprune_pending_via_hub(*this, aux, here_cell, hc, hr, way)) return;
    const bool here_drilled = (here.flags & flag_drilled) != 0;
    const std::int64_t hop_penalty = (here_drilled && here.since_via < engine.min_hop_cost_) ? engine.via_ : 0;
    const std::int64_t base_via_cost = here.cost + engine.via_ + hop_penalty + aux.leg_run_cost[way];
    bool any_delta = false;
    std::int64_t min_f = 0;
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
        const std::int64_t min_extra = pending_via_extra_lb(*this, aux, engine.via_, land_pt, out_side, other_has_goal);
        const std::int64_t f_lb = base_via_cost + aux.leg_run_cost[leave] + turn_steps * engine.turn_ +
                                  engine.greed_ * estimate_planar(lc, lr) / greed_base + min_extra;
        if (!any_delta || f_lb < min_f) min_f = f_lb;
        any_delta = true;
    }
    if (!any_delta || (best && min_f >= best_cost)) return;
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
    init_spine_run_aux(state, aux, {spine_run_, setup_.pitch, swing_, pair_keep_, pair_offset_, spine_half_, sag_,
                                    spine_via_, board_.rules.edge_clearance, via_, end_to_, window_, board_.outline,
                                    board_.rules.layers.size(), setup_.soft_from != 0, setup_.history != nullptr, oriented_});
    const bool can_unposed_bfs = !setup_.need_blockers && setup_.sense.empty() && setup_.soft_from == 0 && spine_has_live_grid();
    if (can_unposed_bfs) {
        std::vector<std::uint32_t> start_slots;
        collect_spine_start_slots(state, start_slots);
        if (!spine_unposed_bfs_reachable(
                state, aux, start_slots, ends, static_cast<std::size_t>(spine_bfs_precheck_pop_cap.value))) {
            exhausted_ = false;
            return std::nullopt;
        }
    }
    while (!aux.heap.empty()) {
        if (state.best && aux.heap.front().estimate >= state.best_cost) return state.best;
        const CompactSpineOpen next = heap4_pop(aux.heap);
        if (next.is_event()) {
            if (!state.expand_pending_via(state.arena.pending[next.event() - 1])) {
                exhausted_ = !state.best;
                return state.best;
            }
            continue;
        }
        const std::uint32_t node_id = next.node();
        SpineNode here{};
        Cell here_cell{};
        if (!mark_spine_node_closed(state, aux, node_id, here, here_cell)) continue;
        if (++opened_ > setup_.budget) {
            exhausted_ = !state.best;
            return state.best;
        }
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
