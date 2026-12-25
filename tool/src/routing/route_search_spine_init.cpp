#include "route_search_internal.hpp"

namespace schgen::route::search_detail {

namespace {

struct ViaPointBucket {
    Nm x = 0, y = 0;
    std::uint32_t stamp = 0;
    std::uint8_t which = 0;
    std::uint8_t val = 0;
};

struct PairGeomInputs {
    Nm pair_offset = 0;
    Nm pair_apart = 0;
    Nm spine_half = 0;
    Nm sag = 0;
    Nm pair_half = 0;
    Nm pair_sag = 0;
    Nm pair_env_cl = 0;
    Nm spine_run = 0;
    Nm pitch = 0;
    Point outline_origin{};
    Point end_to{};
    std::int64_t via_cost = 0;
    std::int64_t flip_turn_cost = 0;
    bool can_env_fast = false;
};

struct SpineInitAux {
    std::uint32_t vp_stamp = 0;
    std::size_t vp_cap = 0;
    std::size_t vp_count = 0;
    std::size_t bucket_count = 0;
    std::vector<ViaPointBucket> vp_buckets;
    std::vector<ViaPointBucket> vp_rehash;
    std::vector<std::size_t> found_scratch;
    std::vector<std::size_t> lane_id_scratch;
    std::vector<std::uint8_t> lane_mask;
    std::vector<std::uint8_t> layer_has_split_ref;
    Nm lane_min_c = 0, lane_max_c = 0, lane_min_r = 0, lane_max_r = 0;
    std::size_t lane_cols = 0, lane_rows = 0, lane_xy = 0;
    bool lane_bitmap_ready = false;
    std::array<std::array<std::array<Point, 2>, 2>, directions> pair_off{};
    std::array<std::array<std::array<std::array<Point, 2>, 2>, 4>, directions> corner_off{};
    std::array<std::array<std::array<Point, 2>, 2>, directions> via_off{};
    Nm env_radius = 0;
    Nm lane_reach = 0;
    Nm pair_env_cl = 0;
    Nm extra_lb_thresh = 0;
    bool can_env_fast = false;
    std::int64_t end_col_div = 0, end_row_div = 0;
    std::int64_t end_col_adj = 0, end_row_adj = 0;
    std::int64_t min_via_flip = 0;
};

thread_local SpineInitAux spine_init_aux;

inline constexpr std::array<int, 4> corner_diffs{1, 2, directions - 1, directions - 2};
constexpr NamedConstant spine_stray_penalty{"spine_stray_penalty", 0.35, "ratio", "policy",
    "soft fractional step-length penalty for coupled differential-pair spine steps outside the coarse global guide corridor, kept below search_greed so blocked corridors detour without flood-fill budget burnout"};
[[maybe_unused]] constexpr std::array route_search_spine_init_local_registry{spine_stray_penalty};

std::size_t via_point_hash(Nm x, Nm y, std::uint8_t which) {
    const std::uint64_t mix = static_cast<std::uint64_t>(constants::spine_hash_mix.value);
    const unsigned shift = static_cast<unsigned>(constants::spine_hash_shift.value);
    std::uint64_t h = (static_cast<std::uint64_t>(x) * mix) ^
                      (static_cast<std::uint64_t>(y) * (mix + 2u)) ^
                      (static_cast<std::uint64_t>(which) * (mix + 1u));
    h ^= h >> shift;
    h *= mix;
    h ^= h >> shift;
    return static_cast<std::size_t>(h);
}

void reset_via_point_table(SpineInitAux& aux) {
    aux.vp_cap = static_cast<std::size_t>(constants::spine_table_min.value);
    if (aux.vp_buckets.size() < aux.vp_cap) aux.vp_buckets.resize(aux.vp_cap);
    if (++aux.vp_stamp == 0) {
        for (ViaPointBucket& b : aux.vp_buckets) b.stamp = 0;
        aux.vp_stamp = 1;
    }
    aux.vp_count = 0;
}

void grow_via_point_table(SpineInitAux& aux) {
    const std::size_t old_cap = aux.vp_cap;
    const std::uint32_t old_stamp = aux.vp_stamp;
    aux.vp_rehash.clear();
    aux.vp_rehash.reserve(aux.vp_count);
    for (std::size_t i = 0; i < old_cap; ++i)
        if (aux.vp_buckets[i].stamp == old_stamp) aux.vp_rehash.push_back(aux.vp_buckets[i]);
    aux.vp_cap = old_cap * 2;
    if (aux.vp_buckets.size() < aux.vp_cap) aux.vp_buckets.resize(aux.vp_cap);
    if (++aux.vp_stamp == 0) {
        for (ViaPointBucket& b : aux.vp_buckets) b.stamp = 0;
        aux.vp_stamp = 1;
    }
    const std::size_t mask = aux.vp_cap - 1;
    for (ViaPointBucket entry : aux.vp_rehash) {
        entry.stamp = aux.vp_stamp;
        std::size_t pos = via_point_hash(entry.x, entry.y, entry.which) & mask;
        while (aux.vp_buckets[pos].stamp == aux.vp_stamp) pos = (pos + 1) & mask;
        aux.vp_buckets[pos] = entry;
    }
}

void init_pair_geometry(const PairGeomInputs& in, SpineInitAux& aux) {
    Nm max_off = 0;
    const auto note_off = [&](Point p) {
        const Nm r = static_cast<Nm>(std::ceil(std::hypot(static_cast<double>(p.x), static_cast<double>(p.y))));
        if (r > max_off) max_off = r;
    };
    const double reach = static_cast<double>(in.pair_offset) * static_cast<double>(in.pair_offset);
    for (int h = 0; h < directions; ++h) {
        const std::size_t hi = static_cast<std::size_t>(h);
        for (int s_idx = 0; s_idx < 2; ++s_idx) {
            const int side = s_idx == 1 ? 1 : -1;
            for (int w_idx = 0; w_idx < 2; ++w_idx) {
                const int which = w_idx == 1 ? 1 : -1;
                const Point po = beside({0, 0}, h, static_cast<double>(side * which) * static_cast<double>(in.pair_offset));
                aux.pair_off[hi][static_cast<std::size_t>(s_idx)][static_cast<std::size_t>(w_idx)] = po;
                note_off(po);
                aux.via_off[hi][static_cast<std::size_t>(s_idx)][static_cast<std::size_t>(w_idx)] =
                    beside({0, 0}, h, static_cast<double>(side * which) * static_cast<double>(in.pair_apart) / 2.0);
            }
        }
        const Point before = beside({0, 0}, h, static_cast<double>(in.pair_offset));
        for (std::size_t d_idx = 0; d_idx < corner_diffs.size(); ++d_idx) {
            const int to = (h + corner_diffs[d_idx]) % directions;
            const Point after = beside({0, 0}, to, static_cast<double>(in.pair_offset));
            const double scale = reach / (reach + static_cast<double>(before.x) * static_cast<double>(after.x) +
                                          static_cast<double>(before.y) * static_cast<double>(after.y));
            for (int s_idx = 0; s_idx < 2; ++s_idx) {
                const int side = s_idx == 1 ? 1 : -1;
                for (int w_idx = 0; w_idx < 2; ++w_idx) {
                    const int which = w_idx == 1 ? 1 : -1;
                    const double by = static_cast<double>(side * which) * scale;
                    const Point co{static_cast<Nm>(std::llround(static_cast<double>(before.x + after.x) * by)),
                                   static_cast<Nm>(std::llround(static_cast<double>(before.y + after.y) * by))};
                    aux.corner_off[hi][d_idx][static_cast<std::size_t>(s_idx)][static_cast<std::size_t>(w_idx)] = co;
                    note_off(co);
                }
            }
        }
    }
    aux.env_radius = std::max(in.spine_half + in.sag, max_off + in.pair_half + in.pair_sag + 1);
    aux.lane_reach = max_off + 1;
    aux.pair_env_cl = in.pair_env_cl;
    aux.can_env_fast = in.can_env_fast;
    aux.extra_lb_thresh = in.spine_run + in.pitch * 2;
    aux.min_via_flip = std::min(in.via_cost, in.flip_turn_cost);
    const Nm dx_to = in.end_to.x - in.outline_origin.x;
    const Nm dy_to = in.end_to.y - in.outline_origin.y;
    aux.end_col_div = floor_div(dx_to, in.pitch);
    aux.end_row_div = floor_div(dy_to, in.pitch);
    aux.end_col_adj = (dx_to - aux.end_col_div * in.pitch) > 0 ? 1 : 0;
    aux.end_row_adj = (dy_to - aux.end_row_div * in.pitch) > 0 ? 1 : 0;
}

void init_lane_bitmap(const Box& out, const std::vector<Lane>& setup_lanes,
                      const std::unordered_map<Key, std::vector<std::size_t>>& lanes,
                      const FlatGrid& grid, SpineInitAux& aux) {
    aux.lane_bitmap_ready = false;
    if (lanes.empty()) return;
    aux.lane_min_c = floor_div(out.x0 - aux.lane_reach, lane_cell) - 1;
    aux.lane_max_c = floor_div(out.x1 + aux.lane_reach, lane_cell) + 1;
    aux.lane_min_r = floor_div(out.y0 - aux.lane_reach, lane_cell) - 1;
    aux.lane_max_r = floor_div(out.y1 + aux.lane_reach, lane_cell) + 1;
    if (aux.lane_max_c < aux.lane_min_c || aux.lane_max_r < aux.lane_min_r) return;
    const std::uint64_t lc = static_cast<std::uint64_t>(aux.lane_max_c - aux.lane_min_c + 1);
    const std::uint64_t lr = static_cast<std::uint64_t>(aux.lane_max_r - aux.lane_min_r + 1);
    const std::uint64_t total = lc * lr * static_cast<std::uint64_t>(grid.slot_to_layer.size());
    if (total > static_cast<std::uint64_t>(constants::flat_limit.value)) return;
    aux.lane_cols = static_cast<std::size_t>(lc);
    aux.lane_rows = static_cast<std::size_t>(lr);
    aux.lane_xy = aux.lane_cols * aux.lane_rows;
    aux.lane_mask.assign(static_cast<std::size_t>(total), 0);
    aux.lane_id_scratch.clear();
    for (const auto& [k, ids] : lanes)
        aux.lane_id_scratch.insert(aux.lane_id_scratch.end(), ids.begin(), ids.end());
    std::sort(aux.lane_id_scratch.begin(), aux.lane_id_scratch.end());
    aux.lane_id_scratch.erase(std::unique(aux.lane_id_scratch.begin(), aux.lane_id_scratch.end()), aux.lane_id_scratch.end());
    const auto stamp_box = [&](std::size_t base, const Box& b, std::uint8_t bit) {
        const Nm c0 = std::clamp(floor_div(b.x0, lane_cell), aux.lane_min_c, aux.lane_max_c);
        const Nm c1 = std::clamp(floor_div(b.x1, lane_cell), aux.lane_min_c, aux.lane_max_c);
        const Nm r0 = std::clamp(floor_div(b.y0, lane_cell), aux.lane_min_r, aux.lane_max_r);
        const Nm r1 = std::clamp(floor_div(b.y1, lane_cell), aux.lane_min_r, aux.lane_max_r);
        for (Nm r = r0; r <= r1; ++r) {
            const std::size_t row_off = base + static_cast<std::size_t>(r - aux.lane_min_r) * aux.lane_cols;
            for (Nm c = c0; c <= c1; ++c) {
                const std::size_t idx = row_off + static_cast<std::size_t>(c - aux.lane_min_c);
                aux.lane_mask[idx] = static_cast<std::uint8_t>(aux.lane_mask[idx] | bit);
            }
        }
    };
    for (const std::size_t idx : aux.lane_id_scratch) {
        const Lane& lane = setup_lanes[idx];
        if (lane.layer >= grid.layer_to_slot.size() || grid.layer_to_slot[lane.layer] < 0) continue;
        const std::size_t base = static_cast<std::size_t>(grid.layer_to_slot[lane.layer]) * aux.lane_xy;
        stamp_box(base, lane.box, 1u);
        stamp_box(base, layout::grown(lane.box, aux.lane_reach), 2u);
    }
    aux.lane_bitmap_ready = true;
}

std::uint8_t lane_mask_at(const FlatGrid& grid, std::size_t layer, Point at) {
    const SpineInitAux& aux = spine_init_aux;
    if (!aux.lane_bitmap_ready) return static_cast<std::uint8_t>(1u | 2u);
    if (layer >= grid.layer_to_slot.size() || grid.layer_to_slot[layer] < 0) return 0;
    const Nm c = floor_div(at.x, lane_cell);
    const Nm r = floor_div(at.y, lane_cell);
    if (c < aux.lane_min_c || c > aux.lane_max_c || r < aux.lane_min_r || r > aux.lane_max_r) return 0;
    const std::size_t base = static_cast<std::size_t>(grid.layer_to_slot[layer]) * aux.lane_xy;
    return aux.lane_mask[base + static_cast<std::size_t>(r - aux.lane_min_r) * aux.lane_cols +
                         static_cast<std::size_t>(c - aux.lane_min_c)];
}

}

bool spine_cell_maybe_barred(const FlatGrid& grid, std::size_t layer, Point at) {
    return (lane_mask_at(grid, layer, at) & 1u) != 0;
}

bool spine_layer_has_split_ref(std::size_t layer) {
    const SpineInitAux& aux = spine_init_aux;
    return layer < aux.layer_has_split_ref.size() && aux.layer_has_split_ref[layer] != 0;
}

void spine_via_offsets(int heading, int side, Point& first_off, Point& second_off) {
    const auto& row = spine_init_aux.via_off[static_cast<std::size_t>(heading)][side > 0 ? 1u : 0u];
    first_off = row[1];
    second_off = row[0];
}

void spine_pair_offsets(int heading, int side, Point& first_off, Point& second_off) {
    const auto& row = spine_init_aux.pair_off[static_cast<std::size_t>(heading)][side > 0 ? 1u : 0u];
    first_off = row[1];
    second_off = row[0];
}

bool Search::can_run_spine_flat(const std::vector<Cell>& starts, const std::vector<Cell>& ends, FlatGrid& grid) const {
    if (spine_half_ <= 0) return false;
    const std::size_t layer_count = board_.rules.layers.size();
    grid.layer_to_slot.assign(layer_count, -1);
    grid.slot_to_layer.clear();
    for (std::size_t layer = 0; layer < layer_count; ++layer) {
        if (setup_.surface && layer != 0 && layer + 1 != layer_count) continue;
        if (!board_.routable(net_, layer)) continue;
        grid.layer_to_slot[layer] = static_cast<std::int32_t>(grid.slot_to_layer.size());
        grid.slot_to_layer.push_back(layer);
    }
    return grid.finalize_bounds(board_, window_, setup_.pitch, starts, ends, static_cast<std::uint64_t>(constants::spine_flat_limit.value));
}

std::size_t SpineState::hash_key(std::uint64_t key) {
    const unsigned hash_shift = static_cast<unsigned>(constants::spine_hash_shift.value);
    const std::uint64_t hash_mix = static_cast<std::uint64_t>(constants::spine_hash_mix.value);
    std::uint64_t h = key;
    h ^= h >> hash_shift;
    h *= hash_mix;
    h ^= h >> (hash_shift / 2);
    h *= hash_mix;
    h ^= h >> hash_shift;
    return static_cast<std::size_t>(h);
}

std::uint64_t SpineState::pack_key(std::uint32_t slot, int side, int turned) {
    const std::uint64_t sided = (static_cast<std::uint64_t>(slot) << 2) | static_cast<std::uint64_t>(side == 0 ? 0 : side > 0 ? 1 : 2);
    return sided * static_cast<std::uint64_t>(2 * directions) + static_cast<std::uint64_t>(turned);
}

std::uint16_t SpineState::pending_bit(int heading, int side) {
    return static_cast<std::uint16_t>(std::uint16_t{1} << (static_cast<unsigned>(heading & (directions - 1)) * 2u + (side > 0 ? 1u : 0u)));
}

std::uint32_t SpineState::lookup(std::uint64_t key) const {
    const std::size_t mask = active_cap - 1;
    std::size_t pos = hash_key(key) & mask;
    while (arena.buckets[pos].stamp == table_s) {
        if (arena.buckets[pos].key == key) return arena.buckets[pos].node;
        pos = (pos + 1) & mask;
    }
    return none_node;
}

std::uint32_t SpineState::insert_node(std::uint64_t key, const SpineNode& node) {
    SpineInitAux& aux = spine_init_aux;
    const std::size_t load_pct = static_cast<std::size_t>(constants::spine_load_percent.value);
    const std::size_t pct_base = static_cast<std::size_t>(constants::spine_percent_base.value);
    if (aux.bucket_count * pct_base >= active_cap * load_pct) {
        active_cap *= 2;
        table_s = bump_buckets(arena.table_stamp, arena.buckets, active_cap);
        const std::size_t new_mask = active_cap - 1;
        for (std::uint32_t idx = 0; idx < static_cast<std::uint32_t>(arena.nodes.size()); ++idx) {
            const SpineNode& existing = arena.nodes[idx];
            if (existing.side != 0 && (existing.key & static_cast<std::uint64_t>(2 * directions - 1)) == 0) continue;
            std::size_t p = hash_key(existing.key) & new_mask;
            while (arena.buckets[p].stamp == table_s) p = (p + 1) & new_mask;
            arena.buckets[p] = {existing.key, table_s, idx};
        }
    }
    const std::uint32_t id = static_cast<std::uint32_t>(arena.nodes.size());
    arena.nodes.push_back(node);
    const std::size_t mask = active_cap - 1;
    std::size_t pos = hash_key(key) & mask;
    while (arena.buckets[pos].stamp == table_s) pos = (pos + 1) & mask;
    arena.buckets[pos] = {key, table_s, id};
    ++aux.bucket_count;
    return id;
}

void SpineState::init_arena_buffers(const std::vector<Cell>& starts) {
    const std::size_t xy_size = grid.xy_size;
    const std::size_t cell_slots = grid.total_slots;
    legal_s = bump_gen(arena.legal_stamp, arena.legal_gen, cell_slots);
    paired_s = bump_gen(arena.paired_stamp, arena.paired_gen, cell_slots);
    corner_s = bump_gen(arena.corner_stamp, arena.corner_gen, cell_slots);
    drill_s = bump_gen(arena.drill_stamp, arena.drill_gen, xy_size);
    pdrill_s = bump_gen(arena.pdrill_stamp, arena.pdrill_gen, xy_size);
    pending_s = bump_gen(arena.pending_stamp, arena.pending_gen, cell_slots);
    gate_s = bump_gen(arena.gate_stamp, arena.gate_gen, cell_slots);
    under_s = engine.bound_ ? bump_gen(arena.under_stamp, arena.under_gen, cell_slots) : 0;
    xtalk_s = engine.xtalk_active_ ? bump_gen(arena.xtalk_stamp, arena.xtalk_gen, cell_slots) : 0;
    if (arena.legal_val.size() < cell_slots) arena.legal_val.resize(cell_slots, 0);
    if (arena.paired_known.size() < cell_slots) {
        arena.paired_known.resize(cell_slots, 0);
        arena.paired_ok.resize(cell_slots, 0);
    }
    if (arena.corner_known.size() < cell_slots) {
        arena.corner_known.resize(cell_slots, 0);
        arena.corner_ok.resize(cell_slots, 0);
    }
    if (arena.drill_val.size() < xy_size) arena.drill_val.resize(xy_size, 0);
    if (arena.pdrill_known.size() < xy_size) {
        arena.pdrill_known.resize(xy_size, 0);
        arena.pdrill_ok.resize(xy_size, 0);
    }
    if (arena.pending_mask.size() < cell_slots) arena.pending_mask.resize(cell_slots, 0);
    if (arena.gate_val.size() < cell_slots) arena.gate_val.resize(cell_slots, 0);
    if (engine.bound_ && arena.under_val.size() < cell_slots) arena.under_val.resize(cell_slots, 0);
    if (engine.xtalk_active_ && arena.xtalk_val.size() < cell_slots) arena.xtalk_val.resize(cell_slots, {});
    active_cap = static_cast<std::size_t>(constants::spine_table_min.value);
    const std::size_t init_need = starts.size() * static_cast<std::size_t>(constants::spine_table_scale.value);
    while (active_cap < init_need) active_cap *= 2;
    table_s = bump_buckets(arena.table_stamp, arena.buckets, active_cap);
    arena.nodes.clear();
    arena.heap.clear();
    arena.pending.clear();
    spine_init_aux.bucket_count = 0;
    reset_via_point_table(spine_init_aux);
}

void SpineState::init_arena_and_tables(const std::vector<Cell>& starts, const std::vector<Cell>& ends) {
    init_arena_buffers(starts);
    const auto set_gate = [&](std::uint32_t s, std::uint8_t bit) {
        if (arena.gate_gen[s] != gate_s) {
            arena.gate_gen[s] = gate_s;
            arena.gate_val[s] = bit;
        } else {
            arena.gate_val[s] = static_cast<std::uint8_t>(arena.gate_val[s] | bit);
        }
    };
    if (!engine.gated_starts_.empty()) {
        for (const Cell& cell : starts) {
            if (cell.layer >= grid.layer_to_slot.size() || grid.layer_to_slot[cell.layer] < 0 || !grid.in_bounds(cell.column, cell.row)) continue;
            if (engine.gated_starts_.count(cell_key(cell)) != 0) set_gate(grid.slot_of(cell.layer, grid.xy_of(cell.column, cell.row)), gate_start);
        }
    }
    const std::size_t layer_count = engine.board_.rules.layers.size();
    goal_has_layer.assign(layer_count, 0);
    const bool has_gated_ends = !engine.gated_ends_.empty();
    for (const Cell& cell : ends) {
        if (cell.layer >= grid.layer_to_slot.size() || grid.layer_to_slot[cell.layer] < 0 || !grid.in_bounds(cell.column, cell.row)) continue;
        goal_has_layer[cell.layer] = 1;
        const std::uint32_t s = grid.slot_of(cell.layer, grid.xy_of(cell.column, cell.row));
        set_gate(s, gate_goal);
        if (has_gated_ends && engine.gated_ends_.count(cell_key(cell)) != 0) set_gate(s, gate_end);
    }
    has_way = engine.setup_.guide != nullptr && engine.way_ != nullptr && !engine.way_->empty();
    if (has_way) {
        const GlobalGuide& g = *engine.setup_.guide;
        std::size_t g_slots = 0;
        for (const std::int32_t s : g.slot_of)
            if (s >= 0) g_slots = std::max(g_slots, static_cast<std::size_t>(s) + 1);
        guide_cells = g_slots * g.rows * g.columns;
        arena.way_mask.assign(guide_cells, 0);
        for (const std::uint32_t node : *engine.way_)
            if (node < guide_cells) arena.way_mask[node] = 1;
    }
    off_layer_rank.assign(layer_count, 0);
    std::int64_t next_rank = 1;
    for (std::size_t l = 1; l + 1 < layer_count; ++l)
        if (grid.layer_to_slot[l] >= 0 && goal_has_layer[l] == 0) off_layer_rank[l] = next_rank++;
    if (layer_count > 1 && grid.layer_to_slot[layer_count - 1] >= 0 && goal_has_layer[layer_count - 1] == 0)
        off_layer_rank[layer_count - 1] = next_rank++;
    if (layer_count > 0 && grid.layer_to_slot[0] >= 0 && goal_has_layer[0] == 0)
        off_layer_rank[0] = next_rank++;
    flip_turn_cost = (2 + static_cast<std::int64_t>(pair_via_flip_extra_turns.value)) * engine.turn_;
    SpineInitAux& aux = spine_init_aux;
    aux.layer_has_split_ref.assign(layer_count, 0);
    if (engine.bound_) {
        for (std::size_t l = 0; l < layer_count; ++l) {
            const std::optional<std::size_t> ref = engine.world_.ref_layer(l);
            if (ref && !engine.board_.rules.layers[*ref].regions.empty()) aux.layer_has_split_ref[l] = 1;
        }
    }
    const Nm net_cl = engine.board_.rules.classes[engine.board_.nets[static_cast<std::size_t>(engine.net_)].net_class].clearance;
    const Nm part_cl = engine.partner_ == no_net
                           ? net_cl
                           : engine.board_.rules.classes[engine.board_.nets[static_cast<std::size_t>(engine.partner_)].net_class].clearance;
    const PairGeomInputs geom_in{
        engine.pair_offset_, engine.pair_apart_, engine.spine_half_, engine.sag_, engine.pair_half_, engine.pair_sag_,
        std::max(net_cl, part_cl), engine.spine_run_, engine.setup_.pitch,
        {engine.board_.outline.x0, engine.board_.outline.y0}, engine.end_to_, engine.via_, flip_turn_cost,
        engine.oriented_ && engine.setup_.sense.empty() && engine.shunned_.empty()};
    init_pair_geometry(geom_in, aux);
    init_lane_bitmap(engine.board_.outline, engine.setup_.lanes, engine.lanes_, grid, aux);
}

void SpineState::seed_starts(const std::vector<Cell>& starts) {
    std::vector<Cell> sound;
    sound.reserve(starts.size());
    for (const Cell& cell : starts) {
        if (cell.layer >= grid.layer_to_slot.size() || grid.layer_to_slot[cell.layer] < 0 || !grid.in_bounds(cell.column, cell.row)) continue;
        const std::uint32_t s = grid.slot_of(cell.layer, grid.xy_of(cell.column, cell.row));
        if (open_spine(s, cell)) sound.push_back(cell);
    }
    for (const Cell& cell : sound.empty() ? starts : sound) {
        if (cell.layer >= grid.layer_to_slot.size() || grid.layer_to_slot[cell.layer] < 0 || !grid.in_bounds(cell.column, cell.row)) continue;
        const std::uint32_t s = grid.slot_of(cell.layer, grid.xy_of(cell.column, cell.row));
        const std::uint64_t skey = pack_key(s, 0, engine.turned_at(cell, undirected));
        if (lookup(skey) != none_node) continue;
        if (arena.legal_gen[s] != legal_s) {
            arena.legal_gen[s] = legal_s;
            arena.legal_val[s] = val_free;
        } else {
            arena.legal_val[s] = static_cast<std::uint8_t>(arena.legal_val[s] | val_free);
        }
        const std::int64_t cost = engine.end_toll(cell, engine.end_from_);
        SpineNode first;
        first.key = skey;
        first.cost = cost;
        first.written = serial;
        first.slot = s;
        first.heading = static_cast<std::uint8_t>(undirected);
        first.flags = flag_start;
        const std::uint32_t id = insert_node(skey, first);
        arena.nodes[id].parent = id;
        heap4_push(arena.heap, {spine_f(cost, cell, 0), serial++, id, 0, 0});
    }
}

std::int64_t SpineState::stray_spine(const Cell& cell, std::int64_t length) const {
    if (!has_way) return 0;
    const auto node = engine.setup_.guide->node_of(engine.point(cell), cell.layer);
    if (!node || (*node < guide_cells && arena.way_mask[*node] != 0)) return 0;
    return static_cast<std::int64_t>(std::llround(static_cast<double>(length) * spine_stray_penalty.value));
}

std::int64_t SpineState::xtalk_spine(std::uint32_t slot, const Cell& cell, int heading, std::int64_t length) const {
    if (!engine.xtalk_active_) return 0;
    if (arena.xtalk_gen[slot] != xtalk_s) {
        arena.xtalk_gen[slot] = xtalk_s;
        arena.xtalk_val[slot] = engine.world_.xtalk_axes(cell.layer, engine.point(cell), engine.net_, engine.partner_, engine.xtalk_coplanar_, engine.xtalk_broadside_);
    }
    return Search::xtalk_cost(arena.xtalk_val[slot], heading, length);
}

int SpineState::under_spine(std::uint32_t slot, const Cell& cell) const {
    if (arena.under_gen[slot] == under_s) return arena.under_val[slot];
    const int ground = engine.world_.ground_under(cell.layer, engine.point(cell));
    arena.under_gen[slot] = under_s;
    arena.under_val[slot] = ground;
    return ground;
}

bool SpineState::parts_spine(std::uint32_t from_slot, const Cell& from, std::uint32_t to_slot, const Cell& to) const {
    if (!spine_layer_has_split_ref(to.layer)) return false;
    return engine.parts_core(from, to, under_spine(from_slot, from), under_spine(to_slot, to), true);
}

bool SpineState::open_spine(std::uint32_t slot, const Cell& cell) {
    if (arena.legal_gen[slot] == legal_s) return (arena.legal_val[slot] & val_free) != 0;
    const SpineInitAux& aux = spine_init_aux;
    if (aux.can_env_fast) {
        const Point at = engine.point(cell);
        if (at.x < engine.window_.x0 || at.x > engine.window_.x1 || at.y < engine.window_.y0 || at.y > engine.window_.y1) {
            arena.legal_gen[slot] = legal_s;
            arena.legal_val[slot] = 0;
            return false;
        }
        if (!within(disc(at, engine.spine_half_ + engine.sag_), engine.board_.outline, engine.board_.rules.edge_clearance)) {
            arena.legal_gen[slot] = legal_s;
            arena.legal_val[slot] = 0;
            return false;
        }
        const Item env{ItemKind::track, no_net, cell.layer, cell.layer, disc(at, aux.env_radius), 0, {}, aux.pair_env_cl};
        if (engine.world_.clear_of(env)) {
            arena.legal_gen[slot] = legal_s;
            arena.legal_val[slot] = val_free;
            if (!has_lanes || (lane_mask_at(grid, cell.layer, at) & 2u) == 0) {
                arena.paired_gen[slot] = paired_s;
                arena.paired_known[slot] = ~std::uint16_t{0};
                arena.paired_ok[slot] = ~std::uint16_t{0};
                arena.corner_gen[slot] = corner_s;
                arena.corner_known[slot] = ~std::uint64_t{0};
                arena.corner_ok[slot] = ~std::uint64_t{0};
            }
            return true;
        }
    }
    const std::uint8_t val = engine.evaluate_open_probe(cell, arena.scratch, nullptr);
    if ((val & val_soft) != 0) soft_flat[slot] = arena.scratch;
    arena.legal_gen[slot] = legal_s;
    arena.legal_val[slot] = val;
    return (val & val_free) != 0;
}

std::int64_t SpineState::crossing_spine(std::uint32_t from_slot, std::uint32_t to_slot) const {
    if (engine.setup_.soft_from == 0 || arena.legal_gen[to_slot] != legal_s || (arena.legal_val[to_slot] & val_soft) == 0) return 0;
    const auto found = soft_flat.find(to_slot);
    if (found == soft_flat.end()) return 0;
    if (arena.legal_gen[from_slot] != legal_s || (arena.legal_val[from_slot] & val_soft) == 0) return engine.ride_ + engine.toll(found->second, nullptr);
    const auto before = soft_flat.find(from_slot);
    return engine.ride_ + engine.toll(found->second, before == soft_flat.end() ? nullptr : &before->second);
}

bool SpineState::pair_clear_spine(std::uint32_t slot, const Cell& cell, int heading, int side) const {
    const std::uint16_t bit = static_cast<std::uint16_t>(std::uint16_t{1} << (static_cast<unsigned>(heading) * 2u + (side > 0 ? 1u : 0u)));
    if (arena.paired_gen[slot] != paired_s) {
        arena.paired_gen[slot] = paired_s;
        arena.paired_known[slot] = 0;
        arena.paired_ok[slot] = 0;
    } else if ((arena.paired_known[slot] & bit) != 0) {
        return (arena.paired_ok[slot] & bit) != 0;
    }
    const SpineInitAux& aux = spine_init_aux;
    const Point at = engine.point(cell);
    const bool check_lane = has_lanes && (lane_mask_at(grid, cell.layer, at) & 2u) != 0;
    const auto& offs = aux.pair_off[static_cast<std::size_t>(heading)][side > 0 ? 1u : 0u];
    const Nm radius = engine.pair_half_ + engine.pair_sag_;
    const Point c1{at.x + offs[1].x, at.y + offs[1].y};
    bool clear = (!check_lane || !engine.barred_at(c1, cell.layer)) &&
                 engine.world_.clear_of(Item{ItemKind::track, engine.net_, cell.layer, cell.layer, disc(c1, radius), 0, {}, 0});
    if (clear) {
        const Point c2{at.x + offs[0].x, at.y + offs[0].y};
        clear = (!check_lane || !engine.barred_at(c2, cell.layer)) &&
                engine.world_.clear_of(Item{ItemKind::track, engine.partner_, cell.layer, cell.layer, disc(c2, radius), 0, {}, 0});
    }
    const unsigned opp_h = static_cast<unsigned>((heading + directions / 2) % directions);
    const std::uint16_t opp_bit = static_cast<std::uint16_t>(std::uint16_t{1} << (opp_h * 2u + (side < 0 ? 1u : 0u)));
    const std::uint16_t mask = static_cast<std::uint16_t>(bit | opp_bit);
    arena.paired_known[slot] = static_cast<std::uint16_t>(arena.paired_known[slot] | mask);
    if (clear) arena.paired_ok[slot] = static_cast<std::uint16_t>(arena.paired_ok[slot] | mask);
    return clear;
}

bool SpineState::corner_clear_spine(std::uint32_t slot, const Cell& cell, int from, int to, int side) const {
    const int diff = (to - from + directions) % directions;
    const unsigned d_idx = diff == 1 ? 0u : diff == 2 ? 1u : diff == directions - 1 ? 2u : (2u + 1u);
    const unsigned shift = (static_cast<unsigned>(from) * 2u + (side > 0 ? 1u : 0u)) * (2u + 2u) + d_idx;
    const std::uint64_t bit = std::uint64_t{1} << shift;
    if (arena.corner_gen[slot] != corner_s) {
        arena.corner_gen[slot] = corner_s;
        arena.corner_known[slot] = 0;
        arena.corner_ok[slot] = 0;
    } else if ((arena.corner_known[slot] & bit) != 0) {
        return (arena.corner_ok[slot] & bit) != 0;
    }
    const SpineInitAux& aux = spine_init_aux;
    const Point at = engine.point(cell);
    const bool check_lane = has_lanes && (lane_mask_at(grid, cell.layer, at) & 2u) != 0;
    const auto& offs = aux.corner_off[static_cast<std::size_t>(from)][d_idx][side > 0 ? 1u : 0u];
    const Nm radius = engine.pair_half_ + engine.pair_sag_;
    const Point c1{at.x + offs[1].x, at.y + offs[1].y};
    bool clear = (!check_lane || !engine.barred_at(c1, cell.layer)) &&
                 engine.world_.clear_of(Item{ItemKind::track, engine.net_, cell.layer, cell.layer, disc(c1, radius), 0, {}, 0});
    if (clear) {
        const Point c2{at.x + offs[0].x, at.y + offs[0].y};
        clear = (!check_lane || !engine.barred_at(c2, cell.layer)) &&
                engine.world_.clear_of(Item{ItemKind::track, engine.partner_, cell.layer, cell.layer, disc(c2, radius), 0, {}, 0});
    }
    const unsigned opp_from = static_cast<unsigned>((to + directions / 2) % directions);
    const int opp_diff = directions - diff;
    const unsigned opp_d = opp_diff == 1 ? 0u : opp_diff == 2 ? 1u : opp_diff == directions - 1 ? 2u : (2u + 1u);
    const unsigned opp_shift = (opp_from * 2u + (side < 0 ? 1u : 0u)) * (2u + 2u) + opp_d;
    const std::uint64_t mask = bit | (std::uint64_t{1} << opp_shift);
    arena.corner_known[slot] |= mask;
    if (clear) arena.corner_ok[slot] |= mask;
    return clear;
}

bool SpineState::via_fits_spine(std::uint32_t xy, const Cell& cell) {
    if (arena.drill_gen[xy] == drill_s) return (arena.drill_val[xy] & val_free) != 0;
    SpineInitAux& aux = spine_init_aux;
    aux.found_scratch.clear();
    const std::uint8_t val = engine.evaluate_via_cell(cell, aux.found_scratch);
    if ((val & val_soft) != 0) soft_drill_flat[xy] = aux.found_scratch;
    arena.drill_gen[xy] = drill_s;
    arena.drill_val[xy] = val;
    return (val & val_free) != 0;
}

std::int64_t SpineState::dam_toll_spine(std::uint32_t xy) const {
    return arena.drill_gen[xy] == drill_s && (arena.drill_val[xy] & val_tight_dam) != 0 ? engine.pad_dam_toll_ : 0;
}

bool SpineState::via_point_ok(Point pt, int which) {
    SpineInitAux& aux = spine_init_aux;
    const std::uint8_t w = which > 0 ? 1u : 0u;
    const std::size_t mask = aux.vp_cap - 1;
    std::size_t pos = via_point_hash(pt.x, pt.y, w) & mask;
    while (aux.vp_buckets[pos].stamp == aux.vp_stamp) {
        const ViaPointBucket& b = aux.vp_buckets[pos];
        if (b.x == pt.x && b.y == pt.y && b.which == w) return b.val == 2u;
        pos = (pos + 1) & mask;
    }
    const bool ok = engine.via_point_fits(pt, which);
    const std::size_t load_pct = static_cast<std::size_t>(constants::spine_load_percent.value);
    const std::size_t pct_base = static_cast<std::size_t>(constants::spine_percent_base.value);
    if (aux.vp_count * pct_base >= aux.vp_cap * load_pct) {
        grow_via_point_table(aux);
        const std::size_t new_mask = aux.vp_cap - 1;
        pos = via_point_hash(pt.x, pt.y, w) & new_mask;
        while (aux.vp_buckets[pos].stamp == aux.vp_stamp) pos = (pos + 1) & new_mask;
    }
    aux.vp_buckets[pos] = {pt.x, pt.y, aux.vp_stamp, w, static_cast<std::uint8_t>(ok ? 2u : 1u)};
    ++aux.vp_count;
    return ok;
}

bool SpineState::pair_drills_spine(std::uint32_t xy, const Cell& hub, int heading, int side) {
    const std::uint16_t bit = static_cast<std::uint16_t>(std::uint16_t{1} << (static_cast<unsigned>(heading) * 2u + (side > 0 ? 1u : 0u)));
    if (arena.pdrill_gen[xy] != pdrill_s) {
        arena.pdrill_gen[xy] = pdrill_s;
        arena.pdrill_known[xy] = 0;
        arena.pdrill_ok[xy] = 0;
    } else if ((arena.pdrill_known[xy] & bit) != 0) {
        return (arena.pdrill_ok[xy] & bit) != 0;
    }
    const Point at = engine.point(hub);
    const auto& offs = spine_init_aux.via_off[static_cast<std::size_t>(heading)][side > 0 ? 1u : 0u];
    const Point first_pt{at.x + offs[1].x, at.y + offs[1].y};
    const Point second_pt{at.x + offs[0].x, at.y + offs[0].y};
    const bool points_ok = via_point_ok(first_pt, 1) && via_point_ok(second_pt, -1);
    const bool clear = points_ok && engine.pair_pierces_safely_cached(via(engine.board_, engine.net_, first_pt), via(engine.board_, engine.partner_, second_pt));
    const unsigned opp_h = static_cast<unsigned>((heading + directions / 2) % directions);
    const std::uint16_t opp_bit = static_cast<std::uint16_t>(std::uint16_t{1} << (opp_h * 2u + (side < 0 ? 1u : 0u)));
    const std::uint16_t mask = static_cast<std::uint16_t>(bit | opp_bit);
    arena.pdrill_known[xy] = static_cast<std::uint16_t>(arena.pdrill_known[xy] | mask);
    if (clear) arena.pdrill_ok[xy] = static_cast<std::uint16_t>(arena.pdrill_ok[xy] | mask);
    return clear;
}

std::int64_t SpineState::estimate_planar(std::int64_t col, std::int64_t row) const {
    const SpineInitAux& aux = spine_init_aux;
    const std::int64_t dx = col <= aux.end_col_div ? (aux.end_col_div - col) : (col - aux.end_col_div - aux.end_col_adj);
    const std::int64_t dy = row <= aux.end_row_div ? (aux.end_row_div - row) : (row - aux.end_row_div - aux.end_row_adj);
    return straight * std::max(dx, dy) + (diagonal - straight) * std::min(dx, dy);
}

bool SpineState::wrong_polarity(Point gp, int side) const {
    if (!engine.oriented_ || !engine.tolled_ends_ || side == 0) return false;
    const Nm dx = engine.end_to_.x - gp.x;
    const Nm dy = engine.end_to_.y - gp.y;
    const __int128 cross = static_cast<__int128>(dx) * static_cast<__int128>(engine.far_axis_.y) -
                           static_cast<__int128>(dy) * static_cast<__int128>(engine.far_axis_.x);
    const int approach_sign = cross > 0 ? 1 : cross < 0 ? -1 : 0;
    return approach_sign != 0 && approach_sign != side;
}

std::int64_t SpineState::spine_extra_lb(std::size_t layer, Point gp, int side) const {
    if (!wrong_polarity(gp, side)) return 0;
    if (goal_has_layer[layer] == 0) return flip_turn_cost;
    const SpineInitAux& aux = spine_init_aux;
    const Nm dx = std::abs(gp.x - engine.end_to_.x);
    const Nm dy = std::abs(gp.y - engine.end_to_.y);
    if (dx > aux.extra_lb_thresh || dy > aux.extra_lb_thresh || length_of(gp, engine.end_to_) > static_cast<double>(aux.extra_lb_thresh))
        return aux.min_via_flip;
    return 0;
}

std::int64_t SpineState::spine_f(std::int64_t cost, const Cell& cell, int side) const {
    const std::int64_t tie_bias = goal_has_layer[cell.layer] != 0 ? 0 : off_layer_rank[cell.layer];
    return cost + engine.greed_ * estimate_planar(cell.column, cell.row) / greed_base +
           spine_extra_lb(cell.layer, engine.point(cell), side) + tie_bias;
}

Path SpineState::trace_spine(std::uint32_t end_node) {
    std::vector<std::uint32_t> chain;
    for (std::uint32_t idx = end_node;; idx = arena.nodes[idx].parent) {
        chain.push_back(idx);
        if ((arena.nodes[idx].flags & flag_start) != 0) break;
    }
    for (const std::uint32_t idx : chain) {
        const SpineNode& node = arena.nodes[idx];
        if (arena.legal_gen[node.slot] == legal_s && (arena.legal_val[node.slot] & val_soft) != 0) {
            const auto found = soft_flat.find(node.slot);
            if (found != soft_flat.end())
                for (const std::size_t id : found->second) append_unique_id(engine.crossed_, id);
        }
        if ((node.flags & flag_jumped) != 0) {
            const std::uint32_t hxy = static_cast<std::uint32_t>(static_cast<std::size_t>(node.hub_slot) % grid.xy_size);
            if (arena.drill_gen[hxy] == drill_s && (arena.drill_val[hxy] & val_soft) != 0) {
                const auto found = soft_drill_flat.find(hxy);
                if (found != soft_drill_flat.end())
                    for (const std::size_t id : found->second) append_unique_id(engine.crossed_, id);
            }
        }
    }
    std::reverse(chain.begin(), chain.end());
    std::vector<TraceStep> steps;
    steps.reserve(chain.size());
    for (const std::uint32_t idx : chain) {
        const SpineNode& cur = arena.nodes[idx];
        const bool jumped = (cur.flags & flag_jumped) != 0;
        steps.push_back({grid.decode(cur.slot), static_cast<int>(cur.heading), jumped,
                         jumped ? engine.point(grid.decode(cur.hub_slot)) : Point{}, (cur.flags & flag_flipped) != 0});
    }
    return engine.build_path_from_steps(steps);
}

}
