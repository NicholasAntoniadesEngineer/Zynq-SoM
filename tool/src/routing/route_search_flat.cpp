#include "route_search_internal.hpp"

namespace schgen::route::search_detail {

inline constexpr std::uint8_t val_open_known = static_cast<std::uint8_t>(std::uint8_t{1} << 2);
inline constexpr std::uint8_t val_barred_known = static_cast<std::uint8_t>(std::uint8_t{1} << (2 + 1));
inline constexpr std::uint8_t val_barred = static_cast<std::uint8_t>(std::uint8_t{1} << (2 + 2));
inline constexpr std::size_t bit_word_bits = std::numeric_limits<std::uint64_t>::digits;
inline constexpr std::int32_t under_uniform_bit = std::int32_t{1} << (std::numeric_limits<std::int32_t>::digits - 1);
static_assert(under_uniform_bit > 0);

inline constexpr std::array<std::array<std::uint8_t, 5>, directions> valid_headings{{
    {0, 1, 2, 6, 7},
    {0, 1, 2, 3, 7},
    {0, 1, 2, 3, 4},
    {1, 2, 3, 4, 5},
    {2, 3, 4, 5, 6},
    {3, 4, 5, 6, 7},
    {0, 4, 5, 6, 7},
    {0, 1, 5, 6, 7},
}};

inline constexpr std::array<std::array<std::uint8_t, 5>, directions> valid_bends{{
    {0, 1, 2, 2, 1},
    {1, 0, 1, 2, 2},
    {2, 1, 0, 1, 2},
    {2, 1, 0, 1, 2},
    {2, 1, 0, 1, 2},
    {2, 1, 0, 1, 2},
    {2, 2, 1, 0, 1},
    {1, 2, 2, 1, 0},
}};

struct NeighborCtx {
    std::uint32_t slot = 0;
    std::size_t layer_slot = 0;
    Cell here_cell{};
    std::int64_t here_cost = 0;
    std::uint32_t layer_base = 0;
    std::uint32_t here_xy = 0;
    bool check_split = false;
    bool check_lanes = false;
    bool from_is_soft = false;
    SoftSpan from_span{};
    const float* hist_plane = nullptr;
    const std::int64_t* dir_costs = nullptr;
    bool have_under = false;
    std::int32_t here_under_raw = 0;
};

struct FlatState {
    Search& engine;
    FlatArena& arena;
    FlatGrid grid;
    const std::vector<Box>& targets;
    const std::vector<double>& field;
    bool strict_corridor = false;
    std::size_t budget_limit = 0;
    std::uint32_t visit_s = 0, legal_s = 0, drill_s = 0, goal_s = 0, est_s = 0, under_s = 0, xtalk_s = 0;
    bool has_way = false, has_lanes = false, has_soft = false, can_via = false;
    bool has_guide_lut = false, has_hist = false, has_plane_fast = false, has_fixed_grid = false, has_exempt = false, record_blockers = false;
    std::int64_t eff_min_col = 0, eff_max_col = -1, eff_min_row = 0, eff_max_row = -1;
    std::size_t fixed_cols = 0;
    const std::uint64_t* fixed_bits = nullptr;
    const std::uint64_t* exempt_bits = nullptr;
    double guide_cell_d = 0.0, pitch_d = 1.0;
    std::size_t guide_cells = 0, low = 0, high = 0;
    std::uint32_t serial = 0;
    std::array<std::int64_t, directions> step_xy{};
    std::array<std::size_t, static_cast<std::size_t>(FlatOpen::max_order) + 1> fixed_layer_base{};
    std::array<std::int64_t, static_cast<std::size_t>(FlatOpen::max_order) + 1> guide_layer_off{};

    FlatState(Search& eng, FlatArena& ar, FlatGrid g, const std::vector<Box>& t, const std::vector<double>& f,
              bool strict, std::size_t budget, std::size_t lo, std::size_t hi)
        : engine(eng), arena(ar), grid(std::move(g)), targets(t), field(f), strict_corridor(strict),
          budget_limit(budget), has_lanes(!eng.lanes_.empty()), has_soft(eng.setup_.soft_from != 0),
          can_via(!eng.flat_ && !eng.setup_.surface), record_blockers(!strict && eng.setup_.need_blockers),
          low(lo), high(hi) {}

    void init_arena();
    void init_plane_lut();
    void init_step_lookups();
    void init_fixed_overlay();
    void init_guide_lut();
    void init_corridor(const std::vector<Cell>& starts, const std::vector<Cell>& goal_cells);
    void seed_goals_and_starts(const std::vector<Cell>& starts, const std::vector<Cell>& goal_cells);
    std::int64_t guide_node_of(std::size_t layer_slot, std::int64_t col, std::int64_t row) const;
    bool in_corridor_node(std::int64_t gnode) const;
    std::int64_t stray_node(std::int64_t gnode, std::int64_t length) const;
    std::int64_t xtalk_flat(std::uint32_t slot, const Cell& cell, int heading, std::int64_t length) const;
    std::int32_t under_raw_flat(std::uint32_t slot, const Cell& cell) const;
    bool check_split_step(NeighborCtx& ctx, std::uint32_t ns, const Cell& cell, int heading) const;
    void store_soft_span(SoftSpan& dst, const std::vector<std::size_t>& src);
    std::int64_t toll_span(std::uint32_t off, std::uint32_t len, std::uint32_t held_off, std::uint32_t held_len) const;
    void mark_open_val(std::uint32_t slot, std::uint8_t val);
    bool barred_flat(std::uint32_t slot, const Cell& cell);
    bool open_flat(std::uint32_t slot, std::size_t layer_slot, const Cell& cell);
    std::int64_t crossing_flat(std::uint32_t from_slot, std::uint32_t to_slot) const;
    std::int64_t drilling_flat(std::uint32_t xy, bool alt) const;
    std::int64_t dam_toll_flat(std::uint32_t xy, bool alt) const;
    bool via_fits_flat(std::uint32_t xy, const Cell& cell, bool alt);
    std::int64_t estimate_flat_node(std::uint32_t xy, std::int64_t col, std::int64_t row, std::int64_t gnode) const;
    std::int64_t estimate_flat(std::uint32_t xy, const Cell& cell) const;
    void note_via_flat(std::uint32_t xy, const Cell& cell, std::size_t from_layer);
    void replay_deferred_blockers();
    void replay_caged_winning_blockers();
    void settle_pending_flat();
    void settle_landed_soft(std::uint32_t end_slot);
    void collect_winning_crossed();
    Path trace_flat(std::uint32_t end_slot);
    void expand_via_dests(std::uint32_t from_slot, const Cell& from_cell, std::uint32_t xy, std::int64_t base_cost,
                          std::uint32_t written_serial, bool is_pending);
    void try_neighbor(NeighborCtx& ctx, int heading, int bend, std::int64_t via_rev_cost);
    void expand_neighbors(std::uint32_t slot, std::uint32_t here_xy, const Cell& here_cell, std::int64_t here_cost,
                          int here_heading, bool here_start, int via_in_heading);
};

void stamp_exempt_span(FlatArena& arena, std::size_t base, std::size_t c_lo, std::size_t c_hi) {
    const std::size_t b0 = base + c_lo;
    const std::size_t b1 = base + c_hi;
    const std::size_t w0 = b0 / bit_word_bits;
    const std::size_t w1 = b1 / bit_word_bits;
    const unsigned o0 = static_cast<unsigned>(b0 % bit_word_bits);
    const unsigned o1 = static_cast<unsigned>(b1 % bit_word_bits);
    const std::uint64_t first_mask = ~std::uint64_t{0} << o0;
    const std::uint64_t last_mask = o1 + 1u == bit_word_bits ? ~std::uint64_t{0} : ((std::uint64_t{1} << (o1 + 1u)) - 1u);
    const auto mark = [&](std::size_t w, std::uint64_t mask) {
        if (arena.exempt_bits[w] == 0) arena.exempt_dirty.push_back(w);
        arena.exempt_bits[w] |= mask;
    };
    if (w0 == w1) {
        mark(w0, first_mask & last_mask);
        return;
    }
    mark(w0, first_mask);
    for (std::size_t w = w0 + 1; w < w1; ++w) mark(w, ~std::uint64_t{0});
    mark(w1, last_mask);
}

void FlatState::init_arena() {
    const std::size_t xy_size = grid.xy_size;
    const std::size_t total_slots = grid.total_slots;
    for (const std::size_t w : arena.exempt_dirty) arena.exempt_bits[w] = 0;
    arena.exempt_dirty.clear();
    arena.fixed_hit_slots.clear();
    arena.soft_blocked_slots.clear();
    arena.soft_touched_slots.clear();
    arena.deferred_hard_blockers.clear();
    visit_s = bump_visits(arena.visit_stamp, arena.visits, total_slots);
    if (can_via && arena.visit_written.size() < total_slots) arena.visit_written.resize(total_slots, 0);
    legal_s = bump_gen(arena.legal_stamp, arena.legal_gen, total_slots);
    drill_s = bump_gen(arena.drill_stamp, arena.drill_gen, xy_size);
    goal_s = bump_gen(arena.goal_stamp, arena.goal_gen, total_slots);
    est_s = bump_gen(arena.est_stamp, arena.est_gen, xy_size);
    bool any_split = false;
    if (engine.bound_ || engine.soft_split_active_) {
        for (const std::size_t layer : grid.slot_to_layer) {
            if (layer < engine.layer_has_split_.size() && engine.layer_has_split_[layer] != 0) {
                any_split = true;
                break;
            }
        }
    }
    under_s = any_split ? bump_gen(arena.under_stamp, arena.under_gen, total_slots) : 0;
    xtalk_s = engine.xtalk_active_ ? bump_gen(arena.xtalk_stamp, arena.xtalk_gen, total_slots) : 0;
    if (arena.legal_val.size() < total_slots) arena.legal_val.resize(total_slots, 0);
    if (arena.drill_val.size() < xy_size) arena.drill_val.resize(xy_size, 0);
    if (arena.est_val.size() < xy_size) arena.est_val.resize(xy_size, 0);
    if (any_split && arena.under_val.size() < total_slots) arena.under_val.resize(total_slots, 0);
    if (engine.xtalk_active_ && arena.xtalk_val.size() < total_slots) arena.xtalk_val.resize(total_slots, {});
    if (has_soft) {
        if (arena.soft_slot_span.size() < total_slots) arena.soft_slot_span.resize(total_slots);
        if (arena.soft_drill_span.size() < xy_size) arena.soft_drill_span.resize(xy_size);
        if (arena.soft_drill_alt_span.size() < xy_size) arena.soft_drill_alt_span.resize(xy_size);
        arena.soft_net_pool.clear();
    }
    const std::int64_t row_stride = static_cast<std::int64_t>(grid.cols);
    for (std::size_t h = 0; h < directions; ++h)
        step_xy[h] = static_cast<std::int64_t>(step_y[h]) * row_stride + static_cast<std::int64_t>(step_x[h]);
    init_step_lookups();
    init_fixed_overlay();
    arena.heap.clear();
    arena.pending.clear();
}

void FlatState::init_plane_lut() {
    const Nm ox = engine.board_.outline.x0, oy = engine.board_.outline.y0, pitch = engine.setup_.pitch;
    const Nm plane_step = static_cast<Nm>(constants::plane_cell.value);
    has_plane_fast = under_s != 0 && pitch <= plane_step && engine.board_.outline.x1 > ox && engine.board_.outline.y1 > oy;
    if (!has_plane_fast) return;
    const std::int64_t plane_cols = (engine.board_.outline.x1 - ox) / plane_step + 1;
    const std::int64_t plane_rows = (engine.board_.outline.y1 - oy) / plane_step + 1;
    arena.plane_col.resize(grid.cols);
    arena.plane_row.resize(grid.rows);
    for (std::size_t c = 0; c < grid.cols; ++c) {
        const std::int64_t pc = floor_div((grid.min_col + static_cast<std::int64_t>(c)) * pitch, plane_step);
        arena.plane_col[c] = (pc >= 0 && pc < plane_cols) ? static_cast<std::int32_t>(pc) : -1;
    }
    for (std::size_t r = 0; r < grid.rows; ++r) {
        const std::int64_t pr = floor_div((grid.min_row + static_cast<std::int64_t>(r)) * pitch, plane_step);
        arena.plane_row[r] = (pr >= 0 && pr < plane_rows) ? static_cast<std::int32_t>(pr) : -1;
    }
}

void FlatState::init_step_lookups() {
    const Nm ox = engine.board_.outline.x0, oy = engine.board_.outline.y0, pitch = engine.setup_.pitch;
    pitch_d = static_cast<double>(pitch);
    const Nm edge = engine.board_.rules.edge_clearance + engine.fab_half_;
    const Nm eff_x0 = std::max(engine.window_.x0, ox + edge);
    const Nm eff_x1 = std::min(engine.window_.x1, engine.board_.outline.x1 - edge);
    const Nm eff_y0 = std::max(engine.window_.y0, oy + edge);
    const Nm eff_y1 = std::min(engine.window_.y1, engine.board_.outline.y1 - edge);
    eff_min_col = -floor_div(-(eff_x0 - ox), pitch);
    eff_max_col = floor_div(eff_x1 - ox, pitch);
    eff_min_row = -floor_div(-(eff_y0 - oy), pitch);
    eff_max_row = floor_div(eff_y1 - oy, pitch);
    arena.target_boxes.clear();
    arena.target_boxes.reserve(targets.size());
    for (const Box& target : targets) {
        arena.target_boxes.push_back({floor_div(target.x0 - ox, pitch), -floor_div(-(target.x1 - ox), pitch),
                                      floor_div(target.y0 - oy, pitch), -floor_div(-(target.y1 - oy), pitch)});
    }
    init_plane_lut();
    has_hist = engine.setup_.history != nullptr && engine.setup_.history->columns > 0 && engine.setup_.history->rows > 0;
    if (!has_hist) return;
    const CongestionMap& h = *engine.setup_.history;
    arena.hist_col.resize(grid.cols);
    arena.hist_row.resize(grid.rows);
    for (std::size_t c = 0; c < grid.cols; ++c) {
        const Nm x = ox + (grid.min_col + static_cast<std::int64_t>(c)) * pitch;
        arena.hist_col[c] = static_cast<std::uint32_t>(std::clamp<Nm>((x - h.box.x0) / h.cell, 0, static_cast<Nm>(h.columns) - 1));
    }
    for (std::size_t r = 0; r < grid.rows; ++r) {
        const Nm y = oy + (grid.min_row + static_cast<std::int64_t>(r)) * pitch;
        const std::size_t gy = static_cast<std::size_t>(std::clamp<Nm>((y - h.box.y0) / h.cell, 0, static_cast<Nm>(h.rows) - 1));
        arena.hist_row[r] = static_cast<std::uint32_t>(gy * h.columns);
    }
}

void FlatState::init_fixed_overlay() {
    has_fixed_grid = false;
    has_exempt = false;
    if (engine.partner_ != no_net || (engine.setup_.soft_from != 0 && engine.setup_.soft_from < engine.board_.fixed.size())) return;
    if (engine.setup_.pitch < static_cast<Nm>(constants::lattice_pitch.value) &&
        board_flat_slots(engine.world_, engine.net_, engine.setup_.pitch) > static_cast<std::uint64_t>(fine_flat_limit.value))
        return;
    const FixedBitgrid& fg = ensure_fixed_bitgrid(engine.world_, engine.setup_.pitch);
    if (!fg.valid) return;
    if (eff_min_col <= eff_max_col && eff_min_row <= eff_max_row &&
        (eff_min_col < 0 || eff_min_row < 0 || eff_max_col >= static_cast<std::int64_t>(fg.cols) ||
         eff_max_row >= static_cast<std::int64_t>(fg.rows)))
        return;
    for (std::size_t ls = 0; ls < grid.slot_to_layer.size(); ++ls) {
        const std::size_t layer = grid.slot_to_layer[ls];
        if (layer >= fg.layer_to_plane.size() || fg.layer_to_plane[layer] < 0) return;
        fixed_layer_base[ls] = static_cast<std::size_t>(fg.layer_to_plane[layer]) * fg.xy_size;
    }
    const std::size_t words = (grid.total_slots + bit_word_bits - 1) / bit_word_bits;
    if (arena.exempt_bits.size() < words) arena.exempt_bits.resize(words, 0);
    if (engine.net_ >= 0 && static_cast<std::size_t>(engine.net_) < fg.net_rects.size()) {
        for (const FixedNetRect& rect : fg.net_rects[static_cast<std::size_t>(engine.net_)]) {
            const std::int64_t c0 = std::max(rect.c0, grid.min_col);
            const std::int64_t c1 = std::min(rect.c1, grid.max_col);
            const std::int64_t r0 = std::max(rect.r0, grid.min_row);
            const std::int64_t r1 = std::min(rect.r1, grid.max_row);
            if (c0 > c1 || r0 > r1) continue;
            const std::size_t c_lo = static_cast<std::size_t>(c0 - grid.min_col);
            const std::size_t c_hi = static_cast<std::size_t>(c1 - grid.min_col);
            for (std::size_t layer = rect.first; layer <= rect.last && layer < grid.layer_to_slot.size(); ++layer) {
                const std::int32_t ls = grid.layer_to_slot[layer];
                if (ls < 0) continue;
                const std::size_t lbase = static_cast<std::size_t>(ls) * grid.xy_size;
                for (std::int64_t r = r0; r <= r1; ++r)
                    stamp_exempt_span(arena, lbase + static_cast<std::size_t>(r - grid.min_row) * grid.cols, c_lo, c_hi);
            }
        }
    }
    has_fixed_grid = true;
    has_exempt = !arena.exempt_dirty.empty();
    fixed_cols = fg.cols;
    fixed_bits = fg.bits.data();
    exempt_bits = arena.exempt_bits.data();
}

void FlatState::init_guide_lut() {
    has_guide_lut = false;
    if (engine.setup_.guide == nullptr || (!has_way && field.empty())) return;
    const GlobalGuide& g = *engine.setup_.guide;
    if (g.columns == 0 || g.rows == 0 || g.cell <= 0) return;
    has_guide_lut = true;
    guide_cell_d = static_cast<double>(g.cell);
    const Nm ox = engine.board_.outline.x0, oy = engine.board_.outline.y0, pitch = engine.setup_.pitch;
    arena.guide_col.resize(grid.cols);
    arena.guide_row.resize(grid.rows);
    for (std::size_t c = 0; c < grid.cols; ++c) {
        const Nm x = ox + (grid.min_col + static_cast<std::int64_t>(c)) * pitch;
        arena.guide_col[c] = x < g.box.x0 ? -1 : static_cast<std::int32_t>(std::min(g.columns - 1, static_cast<std::size_t>((x - g.box.x0) / g.cell)));
    }
    for (std::size_t r = 0; r < grid.rows; ++r) {
        const Nm y = oy + (grid.min_row + static_cast<std::int64_t>(r)) * pitch;
        arena.guide_row[r] = y < g.box.y0
                                 ? -1
                                 : static_cast<std::int32_t>(std::min(g.rows - 1, static_cast<std::size_t>((y - g.box.y0) / g.cell)) * g.columns);
    }
    const std::size_t plane_sz = g.rows * g.columns;
    for (std::size_t ls = 0; ls < grid.slot_to_layer.size(); ++ls) {
        const std::size_t layer = grid.slot_to_layer[ls];
        guide_layer_off[ls] = (layer >= g.slot_of.size() || g.slot_of[layer] < 0)
                                  ? std::int64_t{-1}
                                  : static_cast<std::int64_t>(static_cast<std::size_t>(g.slot_of[layer]) * plane_sz);
    }
}

void FlatState::init_corridor(const std::vector<Cell>& starts, const std::vector<Cell>& goal_cells) {
    has_way = engine.setup_.guide != nullptr && engine.way_ != nullptr && !engine.way_->empty();
    init_guide_lut();
    if (!has_way) return;
    const GlobalGuide& g = *engine.setup_.guide;
    std::size_t g_slots = 0;
    for (const std::int32_t s : g.slot_of)
        if (s >= 0) g_slots = std::max(g_slots, static_cast<std::size_t>(s) + 1);
    guide_cells = g_slots * g.rows * g.columns;
    arena.way_mask.assign(guide_cells, 0);
    for (const std::uint32_t node : *engine.way_)
        if (node < guide_cells) arena.way_mask[node] = 1;
    if (!strict_corridor) return;
    arena.corridor_mask.assign(guide_cells, 0);
    const std::size_t plane_sz = g.rows * g.columns;
    const auto dilate = [&](std::uint32_t node) {
        if (node >= guide_cells) return;
        const std::size_t gs = node / plane_sz, rem = node % plane_sz, gr = rem / g.columns, gc = rem % g.columns;
        for (int dr = -1; dr <= 1; ++dr) {
            const std::int64_t nr = static_cast<std::int64_t>(gr) + dr;
            if (nr < 0 || nr >= static_cast<std::int64_t>(g.rows)) continue;
            for (int dc = -1; dc <= 1; ++dc) {
                const std::int64_t nc = static_cast<std::int64_t>(gc) + dc;
                if (nc < 0 || nc >= static_cast<std::int64_t>(g.columns)) continue;
                arena.corridor_mask[(gs * g.rows + static_cast<std::size_t>(nr)) * g.columns + static_cast<std::size_t>(nc)] = 1;
            }
        }
    };
    for (const std::uint32_t node : *engine.way_) dilate(node);
    for (const Cell& cell : starts)
        if (const auto node = g.node_of(engine.point(cell), cell.layer)) dilate(*node);
    for (const Cell& cell : goal_cells)
        if (const auto node = g.node_of(engine.point(cell), cell.layer)) dilate(*node);
}

void FlatState::seed_goals_and_starts(const std::vector<Cell>& starts, const std::vector<Cell>& goal_cells) {
    arena.goal_scratch.clear();
    for (const Cell& cell : goal_cells) {
        if (cell.layer >= grid.layer_to_slot.size() || grid.layer_to_slot[cell.layer] < 0 || !grid.in_bounds(cell.column, cell.row)) continue;
        const std::size_t ls = static_cast<std::size_t>(grid.layer_to_slot[cell.layer]);
        const std::uint32_t s = grid.slot_of(cell.layer, grid.xy_of(cell.column, cell.row));
        if (open_flat(s, ls, cell)) arena.goal_scratch.push_back(cell);
    }
    for (const Cell& cell : (!arena.goal_scratch.empty() || !engine.setup_.sense.empty()) ? arena.goal_scratch : goal_cells) {
        if (cell.layer >= grid.layer_to_slot.size() || grid.layer_to_slot[cell.layer] < 0 || !grid.in_bounds(cell.column, cell.row)) continue;
        arena.goal_gen[grid.slot_of(cell.layer, grid.xy_of(cell.column, cell.row))] = goal_s;
    }
    arena.start_scratch.clear();
    for (const Cell& cell : starts) {
        if (cell.layer >= grid.layer_to_slot.size() || grid.layer_to_slot[cell.layer] < 0 || !grid.in_bounds(cell.column, cell.row)) continue;
        const std::size_t ls = static_cast<std::size_t>(grid.layer_to_slot[cell.layer]);
        const std::uint32_t s = grid.slot_of(cell.layer, grid.xy_of(cell.column, cell.row));
        if (open_flat(s, ls, cell)) arena.start_scratch.push_back(cell);
    }
    for (const Cell& cell : arena.start_scratch.empty() ? starts : arena.start_scratch) {
        if (cell.layer >= grid.layer_to_slot.size() || grid.layer_to_slot[cell.layer] < 0 || !grid.in_bounds(cell.column, cell.row)) continue;
        const std::uint32_t xy = grid.xy_of(cell.column, cell.row);
        const std::uint32_t s = grid.slot_of(cell.layer, xy);
        if (arena.visits[s].stamp == visit_s) continue;
        mark_open_val(s, val_free);
        arena.visits[s] = {0, visit_s, FlatVisit::pack_meta(s, static_cast<std::uint8_t>(undirected), flag_start)};
        if (can_via) arena.visit_written[s] = serial;
        heap4_push(arena.heap, FlatOpen::make_slot(engine.greed_ * estimate_flat(xy, cell) / greed_base, serial++, s));
    }
}

std::int64_t FlatState::guide_node_of(std::size_t layer_slot, std::int64_t col, std::int64_t row) const {
    const std::int64_t base = guide_layer_off[layer_slot];
    if (base < 0) return -1;
    const std::int32_t gc = arena.guide_col[static_cast<std::size_t>(col - grid.min_col)];
    const std::int32_t gr_off = arena.guide_row[static_cast<std::size_t>(row - grid.min_row)];
    if (gc < 0 || gr_off < 0) return -1;
    return base + static_cast<std::int64_t>(gr_off) + static_cast<std::int64_t>(gc);
}

bool FlatState::in_corridor_node(std::int64_t gnode) const {
    if (!strict_corridor || !has_way) return true;
    return gnode < 0 || (static_cast<std::size_t>(gnode) < guide_cells && arena.corridor_mask[static_cast<std::size_t>(gnode)] != 0);
}

std::int64_t FlatState::stray_node(std::int64_t gnode, std::int64_t length) const {
    if (!has_way) return 0;
    if (gnode < 0 || (static_cast<std::size_t>(gnode) < guide_cells && arena.way_mask[static_cast<std::size_t>(gnode)] != 0)) return 0;
    return length * (static_cast<std::int64_t>(constants::stray_ratio.value) - 1);
}

std::int64_t FlatState::xtalk_flat(std::uint32_t slot, const Cell& cell, int heading, std::int64_t length) const {
    if (!engine.xtalk_active_) return 0;
    if (arena.xtalk_gen[slot] != xtalk_s) {
        arena.xtalk_gen[slot] = xtalk_s;
        arena.xtalk_val[slot] = engine.world_.xtalk_axes(cell.layer, engine.point(cell), engine.net_, engine.partner_, engine.xtalk_coplanar_, engine.xtalk_broadside_);
    }
    return Search::xtalk_cost(arena.xtalk_val[slot], heading, length);
}

std::int32_t FlatState::under_raw_flat(std::uint32_t slot, const Cell& cell) const {
    if (arena.under_gen[slot] == under_s) return arena.under_val[slot];
    bool uniform_void_free = false;
    const int ground = engine.world_.ground_under_uniform(cell.layer, engine.point(cell), uniform_void_free);
    const std::int32_t encoded = (ground > 0 && uniform_void_free) ? (static_cast<std::int32_t>(ground) | under_uniform_bit)
                                                                   : static_cast<std::int32_t>(ground);
    arena.under_gen[slot] = under_s;
    arena.under_val[slot] = encoded;
    return encoded;
}

bool FlatState::check_split_step(NeighborCtx& ctx, std::uint32_t ns, const Cell& cell, int heading) const {
    if (!ctx.have_under) {
        ctx.here_under_raw = under_raw_flat(ctx.slot, ctx.here_cell);
        ctx.have_under = true;
    }
    const bool before_u = ctx.here_under_raw > 0 && (ctx.here_under_raw & under_uniform_bit) != 0;
    const int before = before_u ? static_cast<int>(ctx.here_under_raw & ~under_uniform_bit) : static_cast<int>(ctx.here_under_raw);
    const std::int32_t after_raw = under_raw_flat(ns, cell);
    const bool after_u = after_raw > 0 && (after_raw & under_uniform_bit) != 0;
    const int after = after_u ? static_cast<int>(after_raw & ~under_uniform_bit) : static_cast<int>(after_raw);
    if (has_plane_fast && before > 0 && after == before && before_u && after_u) {
        if ((heading & 1) == 0 ||
            arena.plane_col[static_cast<std::size_t>(ctx.here_cell.column - grid.min_col)] ==
                arena.plane_col[static_cast<std::size_t>(cell.column - grid.min_col)] ||
            arena.plane_row[static_cast<std::size_t>(ctx.here_cell.row - grid.min_row)] ==
                arena.plane_row[static_cast<std::size_t>(cell.row - grid.min_row)])
            return false;
    }
    return engine.parts_core(ctx.here_cell, cell, before, after, false);
}

void FlatState::store_soft_span(SoftSpan& dst, const std::vector<std::size_t>& src) {
    const std::uint32_t start = static_cast<std::uint32_t>(arena.soft_net_pool.size());
    for (const std::size_t id : src) {
        const std::int32_t net = static_cast<std::int32_t>(engine.world_.item(id).net);
        bool dup = false;
        for (std::size_t k = start; k < arena.soft_net_pool.size(); ++k) {
            if (arena.soft_net_pool[k].net == net) {
                dup = true;
                break;
            }
        }
        if (dup) continue;
        const double factor = engine.setup_.tolls != nullptr && net >= 0 &&
                                      static_cast<std::size_t>(net) < engine.setup_.tolls->size()
                                  ? (*engine.setup_.tolls)[static_cast<std::size_t>(net)]
                                  : 1.0;
        arena.soft_net_pool.push_back({static_cast<std::int64_t>(static_cast<double>(engine.cross_) * factor), net});
    }
    dst.offset = start;
    dst.length = static_cast<std::uint32_t>(arena.soft_net_pool.size()) - start;
}

std::int64_t FlatState::toll_span(std::uint32_t off, std::uint32_t len, std::uint32_t held_off, std::uint32_t held_len) const {
    const SoftNetEntry* const pool = arena.soft_net_pool.data();
    const SoftNetEntry* const entries = pool + off;
    if (len == 1) {
        if (held_len == 0) return entries[0].toll;
        const SoftNetEntry* const held = pool + held_off;
        if (held_len == 1) return held[0].net == entries[0].net ? 0 : entries[0].toll;
        const std::int32_t net = entries[0].net;
        for (std::uint32_t j = 0; j < held_len; ++j)
            if (held[j].net == net) return 0;
        return entries[0].toll;
    }
    std::int64_t cost = 0;
    const SoftNetEntry* const held = pool + held_off;
    for (std::uint32_t i = 0; i < len; ++i) {
        const std::int32_t net = entries[i].net;
        bool in_held = false;
        for (std::uint32_t j = 0; j < held_len; ++j) {
            if (held[j].net == net) {
                in_held = true;
                break;
            }
        }
        if (!in_held) cost += entries[i].toll;
    }
    return cost;
}

void FlatState::mark_open_val(std::uint32_t slot, std::uint8_t val) {
    if (arena.legal_gen[slot] != legal_s) {
        arena.legal_gen[slot] = legal_s;
        arena.legal_val[slot] = static_cast<std::uint8_t>(val | val_open_known);
    } else {
        arena.legal_val[slot] = static_cast<std::uint8_t>(arena.legal_val[slot] | val | val_open_known);
    }
}

bool FlatState::barred_flat(std::uint32_t slot, const Cell& cell) {
    if (arena.legal_gen[slot] != legal_s) {
        arena.legal_gen[slot] = legal_s;
        arena.legal_val[slot] = 0;
    }
    if ((arena.legal_val[slot] & val_barred_known) == 0) {
        arena.legal_val[slot] = static_cast<std::uint8_t>(arena.legal_val[slot] | val_barred_known | (engine.barred(cell) ? val_barred : 0));
    }
    return (arena.legal_val[slot] & val_barred) != 0;
}

bool FlatState::open_flat(std::uint32_t slot, std::size_t layer_slot, const Cell& cell) {
    if (arena.legal_gen[slot] == legal_s && (arena.legal_val[slot] & val_open_known) != 0)
        return (arena.legal_val[slot] & val_free) != 0;
    if (cell.column < eff_min_col || cell.column > eff_max_col || cell.row < eff_min_row || cell.row > eff_max_row) {
        mark_open_val(slot, 0);
        return false;
    }
    if (has_fixed_grid) {
        const std::size_t bit_idx = fixed_layer_base[layer_slot] + static_cast<std::size_t>(cell.row) * fixed_cols +
                                    static_cast<std::size_t>(cell.column);
        if (((fixed_bits[bit_idx / bit_word_bits] >> (bit_idx % bit_word_bits)) & 1u) != 0 &&
            (!has_exempt || ((exempt_bits[slot / bit_word_bits] >> (slot % bit_word_bits)) & 1u) == 0)) {
            mark_open_val(slot, 0);
            if (record_blockers && !engine.setup_.ignore_fixed_blockers) arena.fixed_hit_slots.push_back(slot);
            return false;
        }
    }
    const Item probe = engine.own({ItemKind::track, engine.net_, cell.layer, cell.layer,
                                   disc(engine.point(cell), engine.half_at(cell) + engine.sag_), 0, {}, 0});
    if (!within(probe.shape, engine.board_.outline, engine.board_.rules.edge_clearance)) {
        mark_open_val(slot, 0);
        return false;
    }
    if (!has_soft) {
        std::size_t blocker = 0;
        if (engine.world_.first_conflict_ignoring(probe, engine.partner_, record_blockers ? &blocker : nullptr)) {
            if (record_blockers && (!engine.setup_.ignore_fixed_blockers || blocker >= engine.world_.fixed_count()))
                arena.deferred_hard_blockers.push_back(blocker);
            mark_open_val(slot, 0);
            return false;
        }
        const std::uint8_t val = engine.shunned(probe) ? std::uint8_t{0} : val_free;
        mark_open_val(slot, val);
        return val != 0;
    }
    const std::size_t soft_cap = static_cast<std::size_t>(soft_blocker_slot_cap.value);
    const bool ok = engine.world_.soft_conflicts_into(
        probe, arena.scratch, engine.partner_, engine.setup_.soft_from,
        [&](std::size_t id) { return engine.is_firm(id); });
    if (!ok) {
        if (record_blockers && arena.soft_blocked_slots.size() < soft_cap) arena.soft_blocked_slots.push_back(slot);
        mark_open_val(slot, 0);
        return false;
    }
    if (arena.scratch.empty()) {
        const std::uint8_t val = engine.shunned(probe) ? std::uint8_t{0} : val_free;
        mark_open_val(slot, val);
        return val != 0;
    }
    if (engine.shunned(probe)) {
        if (record_blockers && arena.soft_blocked_slots.size() < soft_cap) arena.soft_blocked_slots.push_back(slot);
        mark_open_val(slot, 0);
        return false;
    }
    store_soft_span(arena.soft_slot_span[slot], arena.scratch);
    if (record_blockers && arena.soft_touched_slots.size() < soft_cap) arena.soft_touched_slots.push_back(slot);
    mark_open_val(slot, static_cast<std::uint8_t>(val_free | val_soft));
    return true;
}

std::int64_t FlatState::crossing_flat(std::uint32_t from_slot, std::uint32_t to_slot) const {
    if (!has_soft || arena.legal_gen[to_slot] != legal_s || (arena.legal_val[to_slot] & val_soft) == 0) return 0;
    const SoftSpan to_span = arena.soft_slot_span[to_slot];
    const std::int64_t active_toll = toll_span(to_span.offset, to_span.length, 0, 0);
    const std::int64_t entry_toll = (arena.legal_gen[from_slot] != legal_s || (arena.legal_val[from_slot] & val_soft) == 0)
                                        ? active_toll
                                        : toll_span(to_span.offset, to_span.length,
                                                    arena.soft_slot_span[from_slot].offset,
                                                    arena.soft_slot_span[from_slot].length);
    const std::int64_t step_toll = engine.setup_.overlap_step_ratio > 0.0
        ? static_cast<std::int64_t>(std::llround(static_cast<double>(active_toll) * engine.setup_.overlap_step_ratio))
        : std::int64_t{0};
    return engine.ride_ + entry_toll + step_toll;
}

std::int64_t FlatState::drilling_flat(std::uint32_t xy, bool alt) const {
    if (!has_soft || arena.drill_gen[xy] != drill_s) return 0;
    if (!alt) {
        if ((arena.drill_val[xy] & val_soft) == 0) return 0;
        const SoftSpan span = arena.soft_drill_span[xy];
        return toll_span(span.offset, span.length, 0, 0);
    }
    if ((arena.drill_val[xy] & val_alt_soft) == 0) return 0;
    const SoftSpan span = arena.soft_drill_alt_span[xy];
    return toll_span(span.offset, span.length, 0, 0);
}

std::int64_t FlatState::dam_toll_flat(std::uint32_t xy, bool alt) const {
    if (arena.drill_gen[xy] != drill_s) return 0;
    return (arena.drill_val[xy] & (alt ? val_alt_tight_dam : val_tight_dam)) != 0 ? engine.pad_dam_toll_ : 0;
}

bool FlatState::via_fits_flat(std::uint32_t xy, const Cell& cell, bool alt) {
    if (alt && (!engine.exact_gang() || engine.gang_alt_.empty())) return false;
    if (arena.drill_gen[xy] != drill_s) {
        arena.found_scratch.clear();
        const std::uint8_t val = engine.evaluate_via_cell(cell, arena.found_scratch);
        if ((val & val_soft) != 0) store_soft_span(arena.soft_drill_span[xy], arena.found_scratch);
        arena.drill_gen[xy] = drill_s;
        arena.drill_val[xy] = val;
    }
    if (!alt) return (arena.drill_val[xy] & val_free) != 0;
    if ((arena.drill_val[xy] & val_alt_tested) == 0) {
        arena.found_scratch.clear();
        const std::uint8_t alt_val = engine.evaluate_gang_orient(engine.point(cell), true, arena.found_scratch);
        if ((alt_val & val_soft) != 0) store_soft_span(arena.soft_drill_alt_span[xy], arena.found_scratch);
        arena.drill_val[xy] = static_cast<std::uint8_t>(arena.drill_val[xy] | val_alt_tested |
                                                        ((alt_val & val_free) != 0 ? val_alt_free : 0) |
                                                        ((alt_val & val_soft) != 0 ? val_alt_soft : 0) |
                                                        ((alt_val & val_tight_dam) != 0 ? val_alt_tight_dam : 0));
    }
    return (arena.drill_val[xy] & val_alt_free) != 0;
}

std::int64_t FlatState::estimate_flat_node(std::uint32_t xy, std::int64_t col, std::int64_t row, std::int64_t gnode) const {
    if (arena.est_gen[xy] != est_s) {
        std::int64_t best_d = -1;
        for (const TargetCellBox& tb : arena.target_boxes) {
            const std::int64_t dx = std::max<std::int64_t>({tb.c_lo - col, col - tb.c_hi, 0});
            const std::int64_t dy = std::max<std::int64_t>({tb.r_lo - row, row - tb.r_hi, 0});
            const std::int64_t value = straight * std::max(dx, dy) + (diagonal - straight) * std::min(dx, dy);
            if (best_d < 0 || value < best_d) best_d = value;
        }
        arena.est_gen[xy] = est_s;
        arena.est_val[xy] = best_d;
    }
    std::int64_t best = arena.est_val[xy];
    if (!field.empty() && gnode >= 0) {
        const double coarse = field[static_cast<std::size_t>(gnode)] - 2;
        if (coarse > 0 && std::isfinite(coarse))
            best = std::max(best, static_cast<std::int64_t>(coarse * guide_cell_d / pitch_d) * straight);
    }
    return best;
}

std::int64_t FlatState::estimate_flat(std::uint32_t xy, const Cell& cell) const {
    const std::int64_t gnode = (!field.empty() && has_guide_lut)
                                   ? guide_node_of(static_cast<std::size_t>(grid.layer_to_slot[cell.layer]), cell.column, cell.row)
                                   : -1;
    return estimate_flat_node(xy, cell.column, cell.row, gnode);
}

void FlatState::note_via_flat(std::uint32_t xy, const Cell& cell, std::size_t from_layer) {
    const auto open_dests = [&]() {
        for (std::size_t layer = low; layer <= high; ++layer) {
            if (layer == from_layer || grid.layer_to_slot[layer] < 0) continue;
            const std::uint32_t cs = grid.slot_of(layer, xy);
            if (arena.goal_gen[cs] == goal_s) continue;
            if (arena.legal_gen[cs] == legal_s && (arena.legal_val[cs] & val_open_known) != 0) continue;
            const std::uint8_t val = engine.evaluate_open_probe({cell.column, cell.row, layer}, arena.scratch, nullptr);
            mark_open_val(cs, val);
        }
    };
    if (arena.drill_gen[xy] == drill_s) {
        if ((arena.drill_val[xy] & val_free) != 0 || (arena.drill_val[xy] & val_alt_free) != 0) open_dests();
        return;
    }
    arena.found_scratch.clear();
    bool clashes = false;
    const std::vector<Item>* vias = nullptr;
    Item probe;
    bool alt = false;
    if (!engine.note_via_probe(cell, arena.found_scratch, clashes, vias, probe, alt)) return;
    arena.scratch2.assign(arena.found_scratch.begin(), arena.found_scratch.end());
    if (!clashes) {
        for (std::size_t layer = low; layer <= high; ++layer) {
            if (layer == from_layer || grid.layer_to_slot[layer] < 0) continue;
            const std::uint32_t cs = grid.slot_of(layer, xy);
            if (arena.goal_gen[cs] == goal_s || (arena.legal_gen[cs] == legal_s && (arena.legal_val[cs] & val_open_known) != 0)) continue;
            const Cell child{cell.column, cell.row, layer};
            const Point at = engine.point(child);
            if (at.x < engine.window_.x0 || at.x > engine.window_.x1 || at.y < engine.window_.y0 || at.y > engine.window_.y1) continue;
            const Item cprobe = engine.own({ItemKind::track, engine.net_, layer, layer, disc(at, engine.half_at(child) + engine.sag_), 0, {}, 0});
            if (!within(cprobe.shape, engine.board_.outline, engine.board_.rules.edge_clearance)) continue;
            engine.world_.conflicts_into(cprobe, arena.scratch, engine.partner_);
            arena.scratch2.insert(arena.scratch2.end(), arena.scratch.begin(), arena.scratch.end());
        }
    }
    if (std::all_of(arena.scratch2.begin(), arena.scratch2.end(), [&](std::size_t id) { return engine.blockers_.count(id) != 0; })) return;
    if (engine.exact_gang() ? !engine.gang_pierces_safely_cached(engine.point(cell), *vias, alt) : !engine.pierces_safely_cached(probe)) return;
    for (const std::size_t id : arena.found_scratch) engine.blockers_.insert(id);
    if (!clashes) open_dests();
}

void FlatState::replay_deferred_blockers() {
    for (const std::size_t id : arena.deferred_hard_blockers) engine.blockers_.insert(id);
    arena.deferred_hard_blockers.clear();
    for (const std::uint32_t fslot : arena.fixed_hit_slots)
        engine.evaluate_open_probe(grid.decode(fslot), arena.scratch, nullptr);
    arena.fixed_hit_slots.clear();
    for (const std::uint32_t sslot : arena.soft_blocked_slots)
        engine.evaluate_open_probe(grid.decode(sslot), arena.scratch, nullptr);
    arena.soft_blocked_slots.clear();
    for (const std::uint32_t sslot : arena.soft_touched_slots)
        engine.evaluate_open_probe(grid.decode(sslot), arena.scratch, nullptr);
    arena.soft_touched_slots.clear();
}

void FlatState::replay_caged_winning_blockers() {
    if (!record_blockers || !engine.setup_.collect_pour_blockers_on_soft) return;
    if (!has_soft) {
        for (const std::size_t id : arena.deferred_hard_blockers) engine.blockers_.insert(id);
        arena.deferred_hard_blockers.clear();
        return;
    }
    for (const std::uint32_t sslot : arena.soft_blocked_slots)
        engine.evaluate_open_probe(grid.decode(sslot), arena.scratch, nullptr);
    arena.soft_blocked_slots.clear();
    for (const std::uint32_t sslot : arena.soft_touched_slots)
        engine.evaluate_open_probe(grid.decode(sslot), arena.scratch, nullptr);
    arena.soft_touched_slots.clear();
}

void FlatState::settle_pending_flat() {
    if (strict_corridor || !engine.setup_.need_blockers) return;
    replay_deferred_blockers();
    const std::uint32_t settle_s = bump_gen(arena.settle_stamp, arena.settle_gen, grid.xy_size);
    const std::size_t cap = static_cast<std::size_t>(constants::pending_settle_cap.value);
    std::size_t probed = 0;
    for (const FlatPending& pvia : arena.pending) {
        if (pvia.done()) continue;
        const std::uint32_t pslot = pvia.slot();
        std::uint32_t xy = 0;
        const Cell cell = grid.decode_with_xy(pslot, xy);
        if (arena.settle_gen[xy] == settle_s) continue;
        arena.settle_gen[xy] = settle_s;
        note_via_flat(xy, cell, cell.layer);
        if (++probed >= cap) break;
    }
}

void FlatState::settle_landed_soft(std::uint32_t end_slot) {
    if (!has_soft) return;
    const std::uint32_t settle_s = bump_gen(arena.settle_stamp, arena.settle_gen, grid.xy_size);
    for (std::uint32_t s = end_slot;; s = arena.visits[s].parent()) {
        if (arena.visits[s].heading() == static_cast<std::uint8_t>(undirected))
            arena.settle_gen[static_cast<std::size_t>(s) % grid.xy_size] = settle_s;
        if (arena.visits[s].is_start()) break;
    }
    for (const FlatPending& pvia : arena.pending) {
        if (pvia.done()) continue;
        const std::uint32_t pslot = pvia.slot();
        const std::uint32_t xy = static_cast<std::uint32_t>(static_cast<std::size_t>(pslot) % grid.xy_size);
        if (arena.settle_gen[xy] == settle_s) via_fits_flat(xy, grid.decode(pslot), false);
    }
}

void FlatState::collect_winning_crossed() {
    if (!has_soft) return;
    for (const std::uint32_t s : arena.chain_scratch) {
        const Cell cell = grid.decode(s);
        if (arena.legal_gen[s] == legal_s && (arena.legal_val[s] & val_soft) != 0) {
            const Item probe = engine.own({ItemKind::track, engine.net_, cell.layer, cell.layer,
                                           disc(engine.point(cell), engine.half_at(cell) + engine.sag_), 0, {}, 0});
            engine.world_.conflicts_into(probe, arena.scratch, engine.partner_);
            for (const std::size_t id : arena.scratch) append_unique_id(engine.crossed_, id);
        }
        if (!arena.visits[s].is_start() && arena.visits[s].heading() == static_cast<std::uint8_t>(undirected)) {
            const std::uint32_t xy = static_cast<std::uint32_t>(static_cast<std::size_t>(s) % grid.xy_size);
            const bool alt = engine.use_alt_gang(grid.decode(arena.visits[s].parent()), cell);
            if (arena.drill_gen[xy] == drill_s && (arena.drill_val[xy] & (alt ? val_alt_soft : val_soft)) != 0) {
                arena.found_scratch.clear();
                if (engine.exact_gang()) {
                    engine.collect_gang_conflicts(engine.gang_vias_at(engine.point(cell), alt), arena.found_scratch);
                } else {
                    engine.drill_conflicts_into(engine.drill_probe(cell), arena.found_scratch);
                }
                for (const std::size_t id : arena.found_scratch) append_unique_id(engine.crossed_, id);
            }
        }
    }
}

Path FlatState::trace_flat(std::uint32_t end_slot) {
    arena.chain_scratch.clear();
    for (std::uint32_t s = end_slot;; s = arena.visits[s].parent()) {
        arena.chain_scratch.push_back(s);
        if (arena.visits[s].is_start()) break;
    }
    collect_winning_crossed();
    replay_caged_winning_blockers();
    std::reverse(arena.chain_scratch.begin(), arena.chain_scratch.end());
    arena.steps_scratch.clear();
    arena.steps_scratch.reserve(arena.chain_scratch.size());
    for (const std::uint32_t s : arena.chain_scratch)
        arena.steps_scratch.push_back({grid.decode(s), static_cast<int>(arena.visits[s].heading()), false, {}, false});
    for (std::size_t i = 1; i < arena.steps_scratch.size(); ++i) {
        if (arena.steps_scratch[i].cell.layer == arena.steps_scratch[i - 1].cell.layer) continue;
        if (const std::optional<Point> hub = engine.vip_hub_at(arena.steps_scratch[i - 1].cell)) {
            arena.steps_scratch[i].jumped = true;
            arena.steps_scratch[i].hub = *hub;
        }
    }
    return engine.build_path_from_steps(arena.steps_scratch);
}

void FlatState::expand_via_dests(std::uint32_t from_slot, const Cell& from_cell, std::uint32_t xy, std::int64_t base_cost,
                                 std::uint32_t written_serial, bool is_pending) {
    const bool can_alt = engine.exact_gang() && !engine.gang_alt_.empty();
    if (arena.drill_gen[xy] == drill_s && (arena.drill_val[xy] & val_free) == 0 &&
        (!can_alt || ((arena.drill_val[xy] & val_alt_tested) != 0 && (arena.drill_val[xy] & val_alt_free) == 0)))
        return;
    arena.dest_cells.clear();
    const std::size_t span_layers = high - low + 1;
    const std::size_t layer_bias = span_layers > 1 ? static_cast<std::size_t>(engine.net_) % span_layers : 0;
    for (std::size_t off = 0; off < span_layers; ++off) {
        const std::size_t layer = low + ((layer_bias + off) % span_layers);
        if (layer == from_cell.layer || grid.layer_to_slot[layer] < 0) continue;
        const std::size_t ls = static_cast<std::size_t>(grid.layer_to_slot[layer]);
        const Cell child{from_cell.column, from_cell.row, layer};
        const std::uint32_t cs = grid.slot_of(layer, xy);
        const bool is_goal = arena.goal_gen[cs] == goal_s;
        if (!is_goal && ((strict_corridor && has_way && !in_corridor_node(has_guide_lut ? guide_node_of(ls, child.column, child.row) : -1)) ||
                         !open_flat(cs, ls, child)))
            continue;
        arena.dest_cells.emplace_back(child, cs);
    }
    if (arena.dest_cells.empty()) return;
    const bool primary_base = engine.gang_side_clear(from_cell, false) && via_fits_flat(xy, from_cell, false);
    if (!primary_base && (!can_alt || !engine.gang_side_clear(from_cell, true) || !via_fits_flat(xy, from_cell, true))) return;
    std::uint32_t order = 0;
    const Point from_pt = engine.via_hub_for(from_cell);
    const std::int64_t hist_cost = engine.hist_via(from_cell);
    for (const auto& [child, cs] : arena.dest_cells) {
        bool use_alt = false;
        if (!primary_base || !engine.gang_side_clear(child, false)) {
            if (!can_alt || !engine.gang_side_clear(from_cell, true) || !engine.gang_side_clear(child, true) || !via_fits_flat(xy, from_cell, true))
                continue;
            use_alt = true;
        }
        const std::int64_t cost = base_cost + engine.via_cost_between(from_cell.layer, child.layer) +
                                  engine.ref_mismatch_toll(from_cell.layer, child.layer, from_pt) +
                                  crossing_flat(from_slot, cs) + drilling_flat(xy, use_alt) + hist_cost + dam_toll_flat(xy, use_alt);
        FlatVisit& dst = arena.visits[cs];
        if (dst.stamp == visit_s && (dst.is_closed() || dst.cost < cost ||
                                     (dst.cost == cost && (is_pending ? arena.visit_written[cs] < written_serial : true))))
            continue;
        const std::uint32_t used_serial = is_pending ? written_serial : serial++;
        dst = {cost, visit_s, FlatVisit::pack_meta(from_slot, static_cast<std::uint8_t>(undirected), 0)};
        arena.visit_written[cs] = used_serial;
        heap4_push(arena.heap, FlatOpen::make_slot(cost + engine.greed_ * estimate_flat(xy, child) / greed_base,
                                                   used_serial, cs, is_pending ? ++order : 0));
    }
}

void FlatState::try_neighbor(NeighborCtx& ctx, int heading, int bend, std::int64_t via_rev_cost) {
    const std::size_t h = static_cast<std::size_t>(heading);
    const std::int64_t nc = ctx.here_cell.column + step_x[h];
    const std::int64_t nr = ctx.here_cell.row + step_y[h];
    if (!grid.in_bounds(nc, nr)) return;
    const std::uint32_t nxy = static_cast<std::uint32_t>(static_cast<std::int64_t>(ctx.here_xy) + step_xy[h]);
    const std::uint32_t ns = ctx.layer_base + nxy;
    FlatVisit& dst = arena.visits[ns];
    const bool seen = dst.stamp == visit_s;
    if (seen && dst.is_closed()) return;
    const std::int64_t step_len = (heading & 1) == 0 ? straight : diagonal;
    const std::int64_t dir_cost = ctx.dir_costs[h];
    const std::int64_t base_cost = ctx.here_cost + dir_cost + bend * engine.turn_ + via_rev_cost;
    if (seen && dst.cost <= base_cost) return;
    const Cell cell{nc, nr, ctx.here_cell.layer};
    std::int64_t gnode = -1;
    bool have_gnode = false;
    const auto get_gnode = [&]() -> std::int64_t {
        if (!have_gnode) {
            gnode = has_guide_lut ? guide_node_of(ctx.layer_slot, nc, nr) : -1;
            have_gnode = true;
        }
        return gnode;
    };
    const bool is_goal = arena.goal_gen[ns] == goal_s;
    if (!is_goal) {
        if (strict_corridor && has_way && !in_corridor_node(get_gnode())) return;
        if (ctx.check_lanes && barred_flat(ns, cell)) return;
        if (!open_flat(ns, ctx.layer_slot, cell)) return;
    }
    if (engine.guarded_ && engine.spine_half_ == 0 && !engine.guarded_step_clear(ctx.here_cell, cell))
        return;
    bool split_step = false;
    if (ctx.check_split) {
        split_step = check_split_step(ctx, ns, cell, heading);
        if (engine.bound_ && split_step) return;
    }
    std::int64_t cross_cost = 0;
    std::int64_t active_toll = 0;
    if (has_soft && arena.legal_gen[ns] == legal_s && (arena.legal_val[ns] & val_soft) != 0) {
        const SoftSpan to_span = arena.soft_slot_span[ns];
        active_toll = toll_span(to_span.offset, to_span.length, 0, 0);
        const std::int64_t entry_toll = ctx.from_is_soft
            ? toll_span(to_span.offset, to_span.length, ctx.from_span.offset, ctx.from_span.length)
            : active_toll;
        const std::int64_t step_toll = engine.setup_.overlap_step_ratio > 0.0
            ? static_cast<std::int64_t>(std::llround(static_cast<double>(active_toll) * engine.setup_.overlap_step_ratio *
                                                     static_cast<double>(step_len) / static_cast<double>(straight)))
            : std::int64_t{0};
        cross_cost = engine.ride_ + entry_toll + step_toll;
    }
    std::int64_t hist_cost = 0;
    if (ctx.hist_plane != nullptr) {
        const float v = ctx.hist_plane[arena.hist_row[static_cast<std::size_t>(nr - grid.min_row)] +
                                       arena.hist_col[static_cast<std::size_t>(nc - grid.min_col)]];
        if (v > 0) {
            hist_cost = static_cast<std::int64_t>(std::llround(static_cast<double>(step_len) * static_cast<double>(v) *
                                                               constants::congestion_weight.value));
            if (hist_cost > 0 && active_toll > 0 && engine.setup_.overlap_hist_mult > 0.0 && engine.cross_ > 0)
                hist_cost = static_cast<std::int64_t>(std::llround(
                    static_cast<double>(hist_cost) * (1.0 + engine.setup_.overlap_hist_mult *
                                                      (static_cast<double>(active_toll) / static_cast<double>(engine.cross_)))));
        }
    }
    const std::int64_t stray_cost = has_way ? stray_node(get_gnode(), step_len) : 0;
    const std::int64_t cost = base_cost + cross_cost + stray_cost + hist_cost +
                              xtalk_flat(ns, cell, heading, step_len) +
                              (split_step ? engine.soft_split_cost_ : std::int64_t{0});
    if (seen && dst.cost <= cost) return;
    dst = {cost, visit_s, FlatVisit::pack_meta(ctx.slot, static_cast<std::uint8_t>(heading), 0)};
    if (can_via) arena.visit_written[ns] = serial;
    const std::int64_t est = estimate_flat_node(nxy, nc, nr, field.empty() ? -1 : get_gnode());
    heap4_push(arena.heap, FlatOpen::make_slot(cost + engine.greed_ * est / greed_base, serial++, ns));
}

void FlatState::expand_neighbors(std::uint32_t slot, std::uint32_t here_xy, const Cell& here_cell, std::int64_t here_cost,
                                 int here_heading, bool here_start, int via_in_heading) {
    const bool from_is_soft = has_soft && arena.legal_gen[slot] == legal_s && (arena.legal_val[slot] & val_soft) != 0;
    const float* hist_plane = nullptr;
    if (has_hist) {
        const CongestionMap& h = *engine.setup_.history;
        if (here_cell.layer < h.layers) hist_plane = h.track.data() + here_cell.layer * h.rows * h.columns;
    }
    const std::int64_t* dir_costs = (engine.hv_active_ && engine.is_inner_signal(here_cell.layer) &&
                                     engine.in_bga_escape(engine.point(here_cell)))
                                        ? engine.bga_iso_step_cost_.data()
                                        : engine.dir_step_cost_[here_cell.layer].data();
    NeighborCtx ctx{slot,
                    static_cast<std::size_t>(grid.layer_to_slot[here_cell.layer]),
                    here_cell,
                    here_cost,
                    slot - here_xy,
                    here_xy,
                    (engine.bound_ || engine.soft_split_active_) && engine.layer_has_split_[here_cell.layer] != 0,
                    has_lanes && here_cell.layer < engine.lane_has_layer_.size() && engine.lane_has_layer_[here_cell.layer] != 0,
                    from_is_soft,
                    from_is_soft ? arena.soft_slot_span[slot] : SoftSpan{},
                    hist_plane,
                    dir_costs,
                    false,
                    0};
    if (here_heading != undirected) {
        const auto& hs = valid_headings[static_cast<std::size_t>(here_heading)];
        const auto& bs = valid_bends[static_cast<std::size_t>(here_heading)];
        for (std::size_t k = 0; k < hs.size(); ++k) try_neighbor(ctx, hs[k], bs[k], 0);
        return;
    }
    const bool check_stub = here_start && !engine.stub_heading_at_.empty();
    for (int heading = 0; heading < directions; ++heading) {
        int bend = 0;
        std::int64_t via_rev_cost = 0;
        if (via_in_heading != undirected) {
            int via_bend = std::abs(heading - via_in_heading);
            via_bend = std::min(via_bend, directions - via_bend);
            if (via_bend == directions / 2) via_rev_cost = engine.single_via_rev_;
            else if (via_bend > sharpest) bend = via_bend;
        }
        if (check_stub && engine.stub_blocks_heading(here_cell, heading)) continue;
        try_neighbor(ctx, heading, bend, via_rev_cost);
    }
}

bool Search::can_run_flat(const std::vector<Cell>& starts, const std::vector<Cell>& goal_cells, FlatGrid& grid) const {
    if (oriented_ || spine_half_ > 0 || tolled_ends_) return false;
    const std::size_t layer_count = board_.rules.layers.size();
    if (layer_count > static_cast<std::size_t>(FlatOpen::max_order) + 1) return false;
    grid.layer_to_slot.assign(layer_count, -1);
    grid.slot_to_layer.clear();
    if (flat_) {
        flat_arena.layer_scratch.assign(layer_count, 0);
        bool any_shared = false;
        for (const Cell& cell : goal_cells)
            if (cell.layer < layer_count) flat_arena.layer_scratch[cell.layer] = 1;
        for (const Cell& cell : starts) {
            if (cell.layer < layer_count && board_.routable(net_, cell.layer) && flat_arena.layer_scratch[cell.layer] != 0) {
                any_shared = true;
                break;
            }
        }
        for (const Cell& cell : starts) {
            if (cell.layer >= layer_count || !board_.routable(net_, cell.layer)) continue;
            if (any_shared && flat_arena.layer_scratch[cell.layer] == 0) continue;
            if (grid.layer_to_slot[cell.layer] >= 0) continue;
            grid.layer_to_slot[cell.layer] = static_cast<std::int32_t>(grid.slot_to_layer.size());
            grid.slot_to_layer.push_back(cell.layer);
        }
    } else {
        for (std::size_t layer = 0; layer < layer_count; ++layer) {
            if (setup_.surface && layer != 0 && layer + 1 != layer_count) continue;
            if (!board_.routable(net_, layer)) continue;
            grid.layer_to_slot[layer] = static_cast<std::int32_t>(grid.slot_to_layer.size());
            grid.slot_to_layer.push_back(layer);
        }
    }
    std::uint64_t limit = std::min<std::uint64_t>(static_cast<std::uint64_t>(constants::flat_limit.value),
                                                  static_cast<std::uint64_t>(FlatOpen::max_slot) + 1);
    if (setup_.pitch < static_cast<Nm>(constants::lattice_pitch.value))
        limit = std::min<std::uint64_t>(limit, static_cast<std::uint64_t>(fine_flat_limit.value));
    return grid.finalize_bounds(board_, window_, setup_.pitch, starts, goal_cells, limit);
}

std::optional<Path> Search::run_flat_grid(FlatGrid grid, const std::vector<Cell>& starts, const std::vector<Cell>& goal_cells,
                                          const std::vector<Box>& targets, const std::vector<double>& field, bool strict_corridor,
                                          std::size_t budget_limit) {
    const std::pair<std::size_t, std::size_t> layers = *span();
    FlatState state{*this, flat_arena, std::move(grid), targets, field, strict_corridor, budget_limit, layers.first, layers.second};
    state.init_arena();
    state.init_corridor(starts, goal_cells);
    state.seed_goals_and_starts(starts, goal_cells);
    std::size_t local_opened = 0;
    while (!state.arena.heap.empty()) {
        const FlatOpen next = heap4_pop(state.arena.heap);
        if (next.is_event()) {
            FlatPending& pvia = state.arena.pending[next.event() - 1];
            pvia.mark_done();
            const std::uint32_t pslot = pvia.slot();
            std::uint32_t xy = 0;
            const Cell vcell = state.grid.decode_with_xy(pslot, xy);
            state.expand_via_dests(pslot, vcell, xy, pvia.cost, pvia.serial, true);
            continue;
        }
        const std::uint32_t next_slot = next.slot();
        FlatVisit& visit = state.arena.visits[next_slot];
        if (visit.is_closed()) continue;
        visit.mark_closed();
        ++opened_;
        if (++local_opened > budget_limit) {
            if (!strict_corridor) exhausted_ = true;
            state.settle_pending_flat();
            return std::nullopt;
        }
        const std::int64_t here_cost = visit.cost;
        const int here_heading = static_cast<int>(visit.heading());
        const bool here_start = visit.is_start();
        const int via_in_heading = (!here_start && here_heading == undirected) ? static_cast<int>(state.arena.visits[visit.parent()].heading()) : undirected;
        std::uint32_t xy = 0;
        const Cell here_cell = state.grid.decode_with_xy(next_slot, xy);
        if (state.arena.goal_gen[next_slot] == state.goal_s) {
            state.settle_landed_soft(next_slot);
            return state.trace_flat(next_slot);
        }
        state.expand_neighbors(next_slot, xy, here_cell, here_cost, here_heading, here_start, via_in_heading);
        const bool start_vip = here_start && vip_hub_for(here_cell.layer, point(here_cell)).has_value();
        if (!state.can_via || (here_start && !start_vip) || here_cell.layer < state.low || here_cell.layer > state.high) continue;
        if (state.arena.drill_gen[xy] != state.drill_s && state.arena.pending.size() < FlatOpen::max_slot && can_defer_via(here_cell)) {
            state.arena.pending.push_back({here_cost, next_slot, state.serial});
            heap4_push(state.arena.heap, FlatOpen::make_event(here_cost + min_via_cost_from(here_cell.layer) + greed_ * state.estimate_flat(xy, here_cell) / greed_base,
                                                              state.serial++, static_cast<std::uint32_t>(state.arena.pending.size())));
            continue;
        }
        state.expand_via_dests(next_slot, here_cell, xy, here_cost, 0, false);
    }
    state.settle_pending_flat();
    return std::nullopt;
}

std::optional<Path> Search::run_flat(const std::vector<Cell>& starts, const std::vector<Cell>& goal_cells, const std::vector<Box>& targets,
                                     const std::vector<double>& field, bool strict_corridor, std::size_t budget_limit) {
    FlatGrid grid;
    if (!can_run_flat(starts, goal_cells, grid)) return std::nullopt;
    return run_flat_grid(std::move(grid), starts, goal_cells, targets, field, strict_corridor, budget_limit);
}

}
