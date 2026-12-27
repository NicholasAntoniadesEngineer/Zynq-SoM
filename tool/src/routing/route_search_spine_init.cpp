#include "route_search_internal.hpp"

namespace schgen::route::search_detail {

bool spine_swing_owns(int side, std::uint64_t key);

namespace {

inline constexpr std::size_t spine_bit_word_bits = std::numeric_limits<std::uint64_t>::digits;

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

struct SpineSinglePlaneRef {
    bool valid = false;
    bool has_voids = false;
    Box rect{};
    Box voids_union{};
    std::vector<Box> voids;
};

struct SpineInitAux {
    std::uint32_t vp_stamp = 0;
    std::size_t vp_cap = 0;
    std::size_t vp_count = 0;
    std::size_t bucket_count = 0;
    std::uint64_t vp_world_uid = 0;
    std::size_t vp_state_epoch = 0;
    int vp_net = no_net;
    int vp_partner = no_net;
    std::uint64_t vp_lanes_sig = 0;
    std::vector<ViaPointBucket> vp_buckets;
    std::vector<ViaPointBucket> vp_rehash;
    bool has_live_grid = false;
    bool has_fixed_exempt = false;
    std::size_t live_cols = 0;
    std::size_t live_rows = 0;
    std::vector<std::size_t> live_layer_base;
    FixedBitgrid live_pair_grid;
    std::uint64_t live_uid = 0;
    std::size_t live_epoch = 0;
    Nm live_pitch = 0, live_spine_r = 0, live_pair_cl = 0;
    int live_net = no_net, live_partner = no_net;
    std::uint64_t live_fg_hash = 0;
    std::vector<std::uint64_t> fixed_exempt_bits;
    std::vector<std::size_t> fixed_exempt_dirty;
    bool has_live_env = false;
    std::size_t env_cols = 0;
    std::size_t env_rows = 0;
    std::vector<std::size_t> env_layer_base;
    FixedBitgrid live_env_grid;
    std::uint64_t env_uid = 0;
    std::size_t env_epoch = 0;
    Nm env_pitch = 0, env_r = 0, env_cl = 0;
    std::uint64_t env_fg_hash = 0;
    bool has_live_via = false;
    bool has_via_exempt = false;
    std::size_t via_cols = 0;
    std::size_t via_rows = 0;
    FixedBitgrid live_via_grid;
    std::uint64_t via_uid = 0;
    std::size_t via_epoch = 0;
    Nm via_pitch = 0, via_r = 0, via_drill = 0, via_cl = 0;
    std::size_t via_low = 0, via_high = 0;
    int via_net = no_net, via_partner = no_net;
    std::uint64_t via_fg_hash = 0;
    std::vector<std::uint64_t> via_exempt_bits;
    std::vector<std::size_t> via_exempt_dirty;
    std::vector<std::size_t> found_scratch;
    std::vector<std::size_t> lane_id_scratch;
    std::vector<std::uint8_t> lane_mask;
    std::vector<std::uint8_t> layer_has_split_ref;
    std::vector<SpineSinglePlaneRef> single_plane_ref;
    bool has_xtalk_coarse = false;
    std::uint64_t xtalk_fixed_uid = 0;
    std::size_t xtalk_fixed_count = 0;
    std::vector<std::size_t> xtalk_fixed_ids;
    std::uint64_t xtalk_uid = 0;
    std::size_t xtalk_epoch = 0;
    int xtalk_net = no_net;
    int xtalk_partner = no_net;
    Nm xtalk_coplanar = 0;
    Nm xtalk_broadside = 0;
    Box xtalk_outline{};
    std::size_t xtalk_layers = 0;
    std::size_t xtalk_cols = 0;
    std::size_t xtalk_rows = 0;
    std::size_t xtalk_xy = 0;
    std::vector<std::int32_t> xtalk_layer_to_plane;
    std::vector<std::uint64_t> xtalk_bits;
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
    bool has_guide_lut = false;
    bool has_guide_field = false;
    bool gf_valid = false;
    std::uint64_t gf_world_uid = 0;
    Box gf_outline{};
    Box gf_box{};
    Nm gf_cell = 0;
    std::size_t gf_cols = 0, gf_rows = 0, gf_way_size = 0;
    std::uint64_t gf_way_hash = 0;
    Nm gf_pitch = 0;
    std::uint64_t gf_ends_hash = 0;
    std::size_t guide_cols = 0;
    std::vector<std::int32_t> guide_col;
    std::vector<std::int32_t> guide_row;
    std::vector<std::int64_t> guide_layer_off;
    std::vector<std::int64_t> guide_field;
    std::vector<double> guide_weight_scratch;
    std::vector<double> guide_dist_scratch;
    std::int64_t stray_straight = 0;
    std::int64_t stray_diagonal = 0;
};

thread_local SpineInitAux spine_init_aux;

inline constexpr std::array<int, 4> corner_diffs{1, 2, directions - 1, directions - 2};
constexpr NamedConstant spine_stray_penalty{"spine_stray_penalty", 0.35, "ratio", "policy",
    "soft fractional step-length penalty for coupled differential-pair spine steps outside the coarse global guide corridor, kept below search_greed so blocked corridors detour without flood-fill budget burnout"};
constexpr NamedConstant spine_xtalk_coarse_cell{"spine_xtalk_coarse_cell", 1000000, "nm", "policy",
    "coarse occupancy grid cell size for the epoch-cached per-layer crosstalk bitset that skips World::xtalk_axes queries in empty space"};
[[maybe_unused]] constexpr std::array route_search_spine_init_local_registry{
    spine_stray_penalty, spine_xtalk_coarse_cell};

bool axis_aligned_rect_outline(const std::vector<Point>& outline, Box& out) {
    std::size_t n = outline.size();
    if (n == core_limit + 1 && outline.front() == outline.back()) --n;
    if (n != core_limit) return false;
    Nm x0 = outline[0].x, x1 = x0, y0 = outline[0].y, y1 = y0;
    for (std::size_t i = 1; i < core_limit; ++i) {
        x0 = std::min(x0, outline[i].x);
        x1 = std::max(x1, outline[i].x);
        y0 = std::min(y0, outline[i].y);
        y1 = std::max(y1, outline[i].y);
    }
    if (x0 >= x1 || y0 >= y1) return false;
    std::uint8_t seen = 0;
    for (std::size_t i = 0; i < core_limit; ++i) {
        const Point p = outline[i];
        const Point nxt = outline[(i + 1) % core_limit];
        const bool lx = p.x == x0, hx = p.x == x1;
        const bool ly = p.y == y0, hy = p.y == y1;
        if ((!lx && !hx) || (!ly && !hy)) return false;
        if (p.x != nxt.x && p.y != nxt.y) return false;
        const unsigned corner = (hx ? 1u : 0u) | (hy ? 2u : 0u);
        seen = static_cast<std::uint8_t>(seen | (std::uint8_t{1} << corner));
    }
    if (seen != static_cast<std::uint8_t>((std::uint8_t{1} << core_limit) - 1u)) return false;
    out = {x0, y0, x1, y1};
    return true;
}

void init_single_plane_refs(const World& world, const Board& board, bool bound, SpineInitAux& aux) {
    const std::size_t layer_count = board.rules.layers.size();
    aux.layer_has_split_ref.assign(layer_count, 0);
    aux.single_plane_ref.assign(layer_count, {});
    if (!bound) return;
    for (std::size_t l = 0; l < layer_count; ++l) {
        const std::optional<std::size_t> ref = world.ref_layer(l);
        if (!ref) continue;
        const Layer& plane = board.rules.layers[*ref];
        if (plane.regions.empty()) continue;
        aux.layer_has_split_ref[l] = 1;
        if (plane.regions.size() != 1) continue;
        SpineSinglePlaneRef& sp = aux.single_plane_ref[l];
        if (!axis_aligned_rect_outline(plane.regions.front().outline, sp.rect)) continue;
        sp.valid = true;
        for (const Box& v : plane.voids) {
            if (v.x0 > v.x1 || v.y0 > v.y1) continue;
            sp.voids.push_back(v);
            sp.voids_union = sp.has_voids ? layout::united(sp.voids_union, v) : v;
            sp.has_voids = true;
        }
    }
}

void set_xtalk_bit_span(std::vector<std::uint64_t>& bits, std::size_t base, std::size_t c_lo, std::size_t c_hi) {
    const std::size_t b0 = base + c_lo;
    const std::size_t b1 = base + c_hi;
    const std::size_t w0 = b0 / spine_bit_word_bits;
    const std::size_t w1 = b1 / spine_bit_word_bits;
    const unsigned o0 = static_cast<unsigned>(b0 % spine_bit_word_bits);
    const unsigned o1 = static_cast<unsigned>(b1 % spine_bit_word_bits);
    const std::uint64_t first_mask = ~std::uint64_t{0} << o0;
    const std::uint64_t last_mask = o1 + 1u == spine_bit_word_bits ? ~std::uint64_t{0} : ((std::uint64_t{1} << (o1 + 1u)) - 1u);
    if (w0 == w1) {
        bits[w0] |= (first_mask & last_mask);
        return;
    }
    bits[w0] |= first_mask;
    for (std::size_t w = w0 + 1; w < w1; ++w) bits[w] = ~std::uint64_t{0};
    bits[w1] |= last_mask;
}

void ensure_fixed_xtalk_ids(const World& world, SpineInitAux& aux) {
    const std::uint64_t uid = world.uid();
    const std::size_t fixed_n = world.fixed_count();
    if (aux.xtalk_fixed_uid == uid && aux.xtalk_fixed_count == fixed_n) return;
    aux.xtalk_fixed_uid = uid;
    aux.xtalk_fixed_count = fixed_n;
    aux.xtalk_fixed_ids.clear();
    for (std::size_t id = 0; id < fixed_n; ++id) {
        const Item& item = world.item(id);
        if (item.kind != ItemKind::track || item.shape.count < 2 || item.net < 0) continue;
        if (world.xtalk_flags(item.net) != 0 || item.sense) aux.xtalk_fixed_ids.push_back(id);
    }
}

void stamp_xtalk_coarse_box(SpineInitAux& aux, std::size_t layer, const Box& b, Nm reach) {
    if (reach <= 0 || layer >= aux.xtalk_layer_to_plane.size() || aux.xtalk_layer_to_plane[layer] < 0) return;
    const Nm cell = static_cast<Nm>(spine_xtalk_coarse_cell.value);
    const std::int64_t cols_i = static_cast<std::int64_t>(aux.xtalk_cols);
    const std::int64_t rows_i = static_cast<std::int64_t>(aux.xtalk_rows);
    const std::int64_t c0 = std::max<std::int64_t>(0, floor_div(b.x0 - reach - aux.xtalk_outline.x0, cell));
    const std::int64_t c1 = std::min<std::int64_t>(cols_i - 1, floor_div(b.x1 + reach - aux.xtalk_outline.x0, cell));
    const std::int64_t r0 = std::max<std::int64_t>(0, floor_div(b.y0 - reach - aux.xtalk_outline.y0, cell));
    const std::int64_t r1 = std::min<std::int64_t>(rows_i - 1, floor_div(b.y1 + reach - aux.xtalk_outline.y0, cell));
    if (c0 > c1 || r0 > r1) return;
    const std::size_t lbase = static_cast<std::size_t>(aux.xtalk_layer_to_plane[layer]) * aux.xtalk_xy;
    for (std::int64_t r = r0; r <= r1; ++r)
        set_xtalk_bit_span(aux.xtalk_bits, lbase + static_cast<std::size_t>(r) * aux.xtalk_cols,
                           static_cast<std::size_t>(c0), static_cast<std::size_t>(c1));
}

void stamp_xtalk_coarse_item(const World& world, const Board& board, const Item& item, std::uint8_t self_flags,
                             int net, int partner, Nm coplanar_reach, Nm broadside_reach, SpineInitAux& aux) {
    if (item.kind != ItemKind::track || item.shape.count < 2 || item.net < 0 ||
        item.net == net || item.net == partner)
        return;
    const std::uint8_t other = world.xtalk_flags(item.net);
    const bool victim_vs_aggressor =
        ((self_flags & 1u) != 0 && (other & 2u) != 0) ||
        ((self_flags & 2u) != 0 && ((other & 1u) != 0 || item.sense));
    if (!victim_vs_aggressor) return;
    const Box b = item.shape.bound();
    const std::size_t layer_count = board.rules.layers.size();
    const std::size_t last = std::min(item.last, layer_count - 1);
    for (std::size_t tl = item.first; tl <= last; ++tl) {
        if (coplanar_reach > 0) stamp_xtalk_coarse_box(aux, tl, b, coplanar_reach);
        if (broadside_reach > 0) {
            if (tl > 0 && board.rules.layers[tl - 1].kind == LayerKind::signal)
                stamp_xtalk_coarse_box(aux, tl - 1, b, broadside_reach);
            if (tl + 1 < layer_count && board.rules.layers[tl + 1].kind == LayerKind::signal)
                stamp_xtalk_coarse_box(aux, tl + 1, b, broadside_reach);
        }
    }
}

void init_spine_xtalk_coarse(const World& world, const Board& board, bool xtalk_active, int net, int partner,
                             Nm coplanar_reach, Nm broadside_reach, SpineInitAux& aux) {
    aux.has_xtalk_coarse = false;
    const std::size_t layer_count = board.rules.layers.size();
    if (!xtalk_active || layer_count == 0 || board.outline.x1 < board.outline.x0 || board.outline.y1 < board.outline.y0)
        return;
    const std::uint64_t uid = world.uid();
    const std::size_t epoch = world.state_epoch();
    if (aux.xtalk_uid == uid && aux.xtalk_epoch == epoch && aux.xtalk_net == net && aux.xtalk_partner == partner &&
        aux.xtalk_coplanar == coplanar_reach && aux.xtalk_broadside == broadside_reach &&
        aux.xtalk_outline == board.outline && aux.xtalk_layers == layer_count && !aux.xtalk_bits.empty()) {
        aux.has_xtalk_coarse = true;
        return;
    }
    aux.xtalk_layer_to_plane.assign(layer_count, -1);
    std::size_t planes = 0;
    for (std::size_t l = 0; l < layer_count; ++l)
        if (board.rules.layers[l].kind == LayerKind::signal) aux.xtalk_layer_to_plane[l] = static_cast<std::int32_t>(planes++);
    const Nm cell = static_cast<Nm>(spine_xtalk_coarse_cell.value);
    const std::uint64_t cols_u = static_cast<std::uint64_t>(floor_div(board.outline.x1 - board.outline.x0, cell)) + 1;
    const std::uint64_t rows_u = static_cast<std::uint64_t>(floor_div(board.outline.y1 - board.outline.y0, cell)) + 1;
    const std::uint64_t limit = static_cast<std::uint64_t>(constants::flat_limit.value);
    if (planes == 0 || cols_u > limit || rows_u > limit || cols_u * rows_u > limit / planes) return;
    aux.xtalk_cols = static_cast<std::size_t>(cols_u);
    aux.xtalk_rows = static_cast<std::size_t>(rows_u);
    aux.xtalk_xy = aux.xtalk_cols * aux.xtalk_rows;
    aux.xtalk_outline = board.outline;
    aux.xtalk_bits.assign((planes * aux.xtalk_xy + spine_bit_word_bits - 1) / spine_bit_word_bits, 0);
    const std::uint8_t raw_self = world.xtalk_flags(net);
    const std::uint8_t self_flags = raw_self != 0 ? raw_self : std::uint8_t{1};
    ensure_fixed_xtalk_ids(world, aux);
    for (const std::size_t id : aux.xtalk_fixed_ids)
        stamp_xtalk_coarse_item(world, board, world.item(id), self_flags, net, partner, coplanar_reach, broadside_reach, aux);
    for (std::size_t id = world.fixed_count(); id < world.size(); ++id) {
        if (!world.present(id)) continue;
        stamp_xtalk_coarse_item(world, board, world.item(id), self_flags, net, partner, coplanar_reach, broadside_reach, aux);
    }
    aux.xtalk_uid = uid;
    aux.xtalk_epoch = epoch;
    aux.xtalk_net = net;
    aux.xtalk_partner = partner;
    aux.xtalk_coplanar = coplanar_reach;
    aux.xtalk_broadside = broadside_reach;
    aux.xtalk_layers = layer_count;
    aux.has_xtalk_coarse = true;
}

bool spine_xtalk_maybe_near(std::size_t layer, Point at) {
    const SpineInitAux& aux = spine_init_aux;
    if (!aux.has_xtalk_coarse) return true;
    if (layer >= aux.xtalk_layer_to_plane.size() || aux.xtalk_layer_to_plane[layer] < 0) return false;
    const Nm cell = static_cast<Nm>(spine_xtalk_coarse_cell.value);
    const std::int64_t c = floor_div(at.x - aux.xtalk_outline.x0, cell);
    const std::int64_t r = floor_div(at.y - aux.xtalk_outline.y0, cell);
    if (c < 0 || r < 0 || static_cast<std::size_t>(c) >= aux.xtalk_cols || static_cast<std::size_t>(r) >= aux.xtalk_rows)
        return true;
    const std::size_t bit_idx = static_cast<std::size_t>(aux.xtalk_layer_to_plane[layer]) * aux.xtalk_xy +
                                static_cast<std::size_t>(r) * aux.xtalk_cols + static_cast<std::size_t>(c);
    return ((aux.xtalk_bits[bit_idx / spine_bit_word_bits] >> (bit_idx % spine_bit_word_bits)) & 1u) != 0;
}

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

std::uint64_t hash_spine_lanes(const std::vector<Lane>& lanes) {
    const std::uint64_t mix = static_cast<std::uint64_t>(constants::spine_hash_mix.value);
    std::uint64_t h = static_cast<std::uint64_t>(lanes.size()) * mix;
    for (const Lane& lane : lanes) {
        h ^= static_cast<std::uint64_t>(lane.layer) * mix;
        h ^= static_cast<std::uint64_t>(lane.box.x0) * (mix + 1u);
        h ^= static_cast<std::uint64_t>(lane.box.y0) * (mix + 2u);
        h ^= static_cast<std::uint64_t>(lane.box.x1) * mix;
        h ^= static_cast<std::uint64_t>(lane.box.y1) * (mix + 1u);
        h ^= static_cast<std::uint64_t>(lane.net) * (mix + 2u);
        h *= mix;
    }
    return h;
}

void clear_dirty_bits(std::vector<std::uint64_t>& bits, std::vector<std::size_t>& dirty) {
    for (const std::size_t w : dirty) bits[w] = 0;
    dirty.clear();
}

void stamp_dirty_bit_span(std::vector<std::uint64_t>& bits, std::vector<std::size_t>& dirty,
                          std::size_t row_off, std::size_t c_lo, std::size_t c_hi) {
    const std::size_t b0 = row_off + c_lo;
    const std::size_t b1 = row_off + c_hi;
    const std::size_t w0 = b0 / spine_bit_word_bits;
    const std::size_t w1 = b1 / spine_bit_word_bits;
    const unsigned o0 = static_cast<unsigned>(b0 % spine_bit_word_bits);
    const unsigned o1 = static_cast<unsigned>(b1 % spine_bit_word_bits);
    const std::uint64_t first_mask = ~std::uint64_t{0} << o0;
    const std::uint64_t last_mask = o1 + 1u == spine_bit_word_bits ? ~std::uint64_t{0} : ((std::uint64_t{1} << (o1 + 1u)) - 1u);
    const auto mark = [&](std::size_t w, std::uint64_t mask) {
        if (bits[w] == 0) dirty.push_back(w);
        bits[w] |= mask;
    };
    if (w0 == w1) {
        mark(w0, first_mask & last_mask);
        return;
    }
    mark(w0, first_mask);
    for (std::size_t w = w0 + 1; w < w1; ++w) mark(w, ~std::uint64_t{0});
    mark(w1, last_mask);
}

void stamp_fg_exempt_net(const FixedBitgrid& fg, std::vector<std::uint64_t>& bits,
                         std::vector<std::size_t>& dirty, int net) {
    if (net < 0 || static_cast<std::size_t>(net) >= fg.net_rects.size()) return;
    for (const FixedNetRect& rect : fg.net_rects[static_cast<std::size_t>(net)]) {
        if (rect.c0 > rect.c1 || rect.r0 > rect.r1) continue;
        const std::size_t c_lo = static_cast<std::size_t>(rect.c0);
        const std::size_t c_hi = static_cast<std::size_t>(rect.c1);
        if (fg.is_via) {
            for (std::int64_t r = rect.r0; r <= rect.r1; ++r)
                stamp_dirty_bit_span(bits, dirty, static_cast<std::size_t>(r) * fg.cols, c_lo, c_hi);
            continue;
        }
        for (std::size_t layer = rect.first; layer <= rect.last && layer < fg.layer_to_plane.size(); ++layer) {
            const std::int32_t plane = fg.layer_to_plane[layer];
            if (plane < 0) continue;
            const std::size_t lbase = static_cast<std::size_t>(plane) * fg.xy_size;
            for (std::int64_t r = rect.r0; r <= rect.r1; ++r)
                stamp_dirty_bit_span(bits, dirty, lbase + static_cast<std::size_t>(r) * fg.cols, c_lo, c_hi);
        }
    }
}

void copy_fg_overlay_base(FixedBitgrid& dst, const FixedBitgrid& src) {
    dst.outline = src.outline;
    dst.pitch = src.pitch;
    dst.edge_clearance = src.edge_clearance;
    dst.hole_clearance = src.hole_clearance;
    dst.hole_spacing = src.hole_spacing;
    dst.min_half = src.min_half;
    dst.min_clearance = src.min_clearance;
    dst.probe_drill = src.probe_drill;
    dst.via_low = src.via_low;
    dst.via_high = src.via_high;
    dst.is_via = src.is_via;
    dst.include_all_keepouts = src.include_all_keepouts;
    dst.cols = src.cols;
    dst.rows = src.rows;
    dst.xy_size = src.xy_size;
    dst.layer_to_plane = src.layer_to_plane;
    dst.bits = src.bits;
    dst.valid = true;
}

bool fill_grid_layer_bases(const FixedBitgrid& fg, const FlatGrid& grid, std::vector<std::size_t>& bases) {
    bases.resize(grid.slot_to_layer.size());
    for (std::size_t ls = 0; ls < grid.slot_to_layer.size(); ++ls) {
        const std::size_t layer = grid.slot_to_layer[ls];
        if (layer >= fg.layer_to_plane.size() || fg.layer_to_plane[layer] < 0) return false;
        bases[ls] = static_cast<std::size_t>(fg.layer_to_plane[layer]) * fg.xy_size;
    }
    return true;
}

void init_spine_live_pair_overlay(const World& world, const Board& board, const SearchSetup& setup, Nm spine_r,
                                  Nm pair_cl, int net, int partner, const FlatGrid& grid, SpineInitAux& aux) {
    aux.has_live_grid = false;
    if (setup.need_blockers || setup.soft_from != 0) return;
    const FixedBitgrid& fg = ensure_pair_fixed_bitgrid(world, setup.pitch, spine_r, pair_cl);
    if (!fg.valid || !fill_grid_layer_bases(fg, grid, aux.live_layer_base)) return;
    const std::uint64_t uid = world.uid();
    const std::size_t epoch = world.state_epoch();
    const bool hit = aux.live_pair_grid.valid && aux.live_uid == uid && aux.live_epoch == epoch &&
                     aux.live_pitch == setup.pitch && aux.live_spine_r == spine_r && aux.live_pair_cl == pair_cl &&
                     aux.live_net == net && aux.live_partner == partner && aux.live_fg_hash == fg.content_hash &&
                     aux.live_pair_grid.cols == fg.cols && aux.live_pair_grid.rows == fg.rows &&
                     aux.live_pair_grid.outline == fg.outline && aux.live_pair_grid.hole_clearance == fg.hole_clearance &&
                     aux.live_pair_grid.hole_spacing == fg.hole_spacing;
    if (!hit) {
        copy_fg_overlay_base(aux.live_pair_grid, fg);
        for (std::size_t id = world.fixed_count(); id < world.size(); ++id) {
            if (!world.present(id)) continue;
            const Item& item = world.item(id);
            if (item.net == net || (partner != no_net && item.net == partner)) continue;
            if (item.kind == ItemKind::keepout && board.iso_allows(item.owner, net)) continue;
            rasterize_item_into_bitgrid(aux.live_pair_grid, board, item, false);
        }
        clear_dirty_bits(aux.fixed_exempt_bits, aux.fixed_exempt_dirty);
        if (aux.fixed_exempt_bits.size() < fg.bits.size()) aux.fixed_exempt_bits.resize(fg.bits.size(), 0);
        stamp_fg_exempt_net(fg, aux.fixed_exempt_bits, aux.fixed_exempt_dirty, net);
        if (partner != no_net) stamp_fg_exempt_net(fg, aux.fixed_exempt_bits, aux.fixed_exempt_dirty, partner);
        aux.has_fixed_exempt = !aux.fixed_exempt_dirty.empty();
        aux.live_uid = uid;
        aux.live_epoch = epoch;
        aux.live_pitch = setup.pitch;
        aux.live_spine_r = spine_r;
        aux.live_pair_cl = pair_cl;
        aux.live_net = net;
        aux.live_partner = partner;
        aux.live_fg_hash = fg.content_hash;
    }
    aux.has_live_grid = true;
    aux.live_cols = fg.cols;
    aux.live_rows = fg.rows;
}

void init_spine_live_env_overlay(const World& world, const Board& board, const SearchSetup& setup,
                                 const FlatGrid& grid, SpineInitAux& aux) {
    aux.has_live_env = false;
    if (!aux.can_env_fast || board.rules.classes.empty()) return;
    const Nm eff_env_cl = std::max(board.rules.classes.front().clearance, aux.pair_env_cl);
    const FixedBitgrid& fg = ensure_env_fixed_bitgrid(world, setup.pitch, aux.env_radius, eff_env_cl);
    if (!fg.valid || !fill_grid_layer_bases(fg, grid, aux.env_layer_base)) return;
    const std::uint64_t uid = world.uid();
    const std::size_t epoch = world.state_epoch();
    const bool hit = aux.live_env_grid.valid && aux.env_uid == uid && aux.env_epoch == epoch &&
                     aux.env_pitch == setup.pitch && aux.env_r == aux.env_radius && aux.env_cl == eff_env_cl &&
                     aux.env_fg_hash == fg.content_hash && aux.live_env_grid.cols == fg.cols &&
                     aux.live_env_grid.rows == fg.rows && aux.live_env_grid.outline == fg.outline &&
                     aux.live_env_grid.hole_clearance == fg.hole_clearance &&
                     aux.live_env_grid.hole_spacing == fg.hole_spacing;
    if (!hit) {
        copy_fg_overlay_base(aux.live_env_grid, fg);
        for (std::size_t id = world.fixed_count(); id < world.size(); ++id) {
            if (!world.present(id)) continue;
            rasterize_item_into_bitgrid(aux.live_env_grid, board, world.item(id), false);
        }
        aux.env_uid = uid;
        aux.env_epoch = epoch;
        aux.env_pitch = setup.pitch;
        aux.env_r = aux.env_radius;
        aux.env_cl = eff_env_cl;
        aux.env_fg_hash = fg.content_hash;
    }
    aux.has_live_env = true;
    aux.env_cols = fg.cols;
    aux.env_rows = fg.rows;
}

void init_spine_live_via_overlay(const World& world, const Board& board, const SearchSetup& setup, Nm via_r,
                                 Nm via_drill, Nm pair_cl, std::size_t low, std::size_t high, int net, int partner,
                                 bool exact_gang, SpineInitAux& aux) {
    aux.has_live_via = false;
    if (via_r <= 0 || setup.soft_from != 0 || setup.need_blockers || exact_gang) return;
    const FixedBitgrid& fg = ensure_via_fixed_bitgrid(world, setup.pitch, via_r, via_drill, pair_cl, low, high);
    if (!fg.valid) return;
    const std::uint64_t uid = world.uid();
    const std::size_t epoch = world.state_epoch();
    const bool hit = aux.live_via_grid.valid && aux.via_uid == uid && aux.via_epoch == epoch &&
                     aux.via_pitch == setup.pitch && aux.via_r == via_r && aux.via_drill == via_drill &&
                     aux.via_cl == pair_cl && aux.via_low == low && aux.via_high == high &&
                     aux.via_net == net && aux.via_partner == partner && aux.via_fg_hash == fg.content_hash &&
                     aux.live_via_grid.cols == fg.cols && aux.live_via_grid.rows == fg.rows &&
                     aux.live_via_grid.outline == fg.outline && aux.live_via_grid.hole_clearance == fg.hole_clearance &&
                     aux.live_via_grid.hole_spacing == fg.hole_spacing;
    if (!hit) {
        copy_fg_overlay_base(aux.live_via_grid, fg);
        const bool is_ref = board.references.count(net) != 0;
        for (std::size_t id = world.fixed_count(); id < world.size(); ++id) {
            if (!world.present(id)) continue;
            const Item& item = world.item(id);
            if (item.first > high || item.last < low) continue;
            if (item.net == net || (partner != no_net && item.net == partner)) continue;
            if (item.kind == ItemKind::keepout) {
                if (board.iso_allows(item.owner, net)) continue;
                if (is_ref && item.owner.rfind("inductor_opp_keepout_", 0) == 0) continue;
            }
            rasterize_item_into_bitgrid(aux.live_via_grid, board, item, false);
        }
        clear_dirty_bits(aux.via_exempt_bits, aux.via_exempt_dirty);
        if (aux.via_exempt_bits.size() < fg.bits.size()) aux.via_exempt_bits.resize(fg.bits.size(), 0);
        stamp_fg_exempt_net(fg, aux.via_exempt_bits, aux.via_exempt_dirty, net);
        if (partner != no_net) stamp_fg_exempt_net(fg, aux.via_exempt_bits, aux.via_exempt_dirty, partner);
        aux.has_via_exempt = !aux.via_exempt_dirty.empty();
        aux.via_uid = uid;
        aux.via_epoch = epoch;
        aux.via_pitch = setup.pitch;
        aux.via_r = via_r;
        aux.via_drill = via_drill;
        aux.via_cl = pair_cl;
        aux.via_low = low;
        aux.via_high = high;
        aux.via_net = net;
        aux.via_partner = partner;
        aux.via_fg_hash = fg.content_hash;
    }
    aux.has_live_via = true;
    aux.via_cols = fg.cols;
    aux.via_rows = fg.rows;
}

void init_spine_live_overlays(const World& world, const Board& board, const SearchSetup& setup, Nm spine_r,
                              Nm spine_via, Nm spine_drill, Nm net_cl, std::size_t low, std::size_t high,
                              int net, int partner, bool exact_gang, const FlatGrid& grid, SpineInitAux& aux) {
    init_spine_live_pair_overlay(world, board, setup, spine_r, net_cl, net, partner, grid, aux);
    init_spine_live_env_overlay(world, board, setup, grid, aux);
    init_spine_live_via_overlay(world, board, setup, spine_via, spine_drill, net_cl, low, high, net, partner, exact_gang, aux);
}

void ensure_via_point_table(const World& world, const SearchSetup& setup, int net, int partner, SpineInitAux& aux) {
    const std::uint64_t uid = world.uid();
    const std::size_t epoch = world.state_epoch();
    const std::uint64_t l_sig = hash_spine_lanes(setup.lanes);
    if (aux.vp_cap > 0 && aux.vp_world_uid == uid && aux.vp_state_epoch == epoch &&
        aux.vp_net == net && aux.vp_partner == partner && aux.vp_lanes_sig == l_sig)
        return;
    reset_via_point_table(aux);
    aux.vp_world_uid = uid;
    aux.vp_state_epoch = epoch;
    aux.vp_net = net;
    aux.vp_partner = partner;
    aux.vp_lanes_sig = l_sig;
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

void mark_spine_env_clear(SpineState& state, std::uint32_t slot, std::size_t layer, Point at) {
    state.arena.legal_gen[slot] = state.legal_s;
    state.arena.legal_val[slot] = val_free;
    if (!state.has_lanes || (lane_mask_at(state.grid, layer, at) & 2u) == 0) {
        state.arena.paired_gen[slot] = state.paired_s;
        state.arena.paired_known[slot] = ~std::uint16_t{0};
        state.arena.paired_ok[slot] = ~std::uint16_t{0};
        state.arena.corner_gen[slot] = state.corner_s;
        state.arena.corner_known[slot] = ~std::uint64_t{0};
        state.arena.corner_ok[slot] = ~std::uint64_t{0};
    }
}

void init_spine_guide_lut(const GlobalGuide& g, const FlatGrid& grid, const Board& board, Nm pitch, SpineInitAux& aux) {
    if (g.columns == 0 || g.rows == 0 || g.cell <= 0) return;
    aux.has_guide_lut = true;
    aux.guide_cols = g.columns;
    const Nm ox = board.outline.x0;
    const Nm oy = board.outline.y0;
    aux.guide_col.resize(grid.cols);
    aux.guide_row.resize(grid.rows);
    for (std::size_t c = 0; c < grid.cols; ++c) {
        const Nm x = ox + (grid.min_col + static_cast<std::int64_t>(c)) * pitch;
        aux.guide_col[c] = x < g.box.x0 ? -1 : static_cast<std::int32_t>(std::min(g.columns - 1, static_cast<std::size_t>((x - g.box.x0) / g.cell)));
    }
    for (std::size_t r = 0; r < grid.rows; ++r) {
        const Nm y = oy + (grid.min_row + static_cast<std::int64_t>(r)) * pitch;
        aux.guide_row[r] = y < g.box.y0 ? -1 : static_cast<std::int32_t>(std::min(g.rows - 1, static_cast<std::size_t>((y - g.box.y0) / g.cell)));
    }
    const std::size_t plane_sz = g.rows * g.columns;
    const std::size_t layer_count = board.rules.layers.size();
    aux.guide_layer_off.assign(layer_count, -1);
    for (std::size_t l = 0; l < layer_count; ++l) {
        if (l < g.slot_of.size() && g.slot_of[l] >= 0)
            aux.guide_layer_off[l] = static_cast<std::int64_t>(static_cast<std::size_t>(g.slot_of[l]) * plane_sz);
    }
}

std::uint64_t hash_guide_way(const std::vector<std::uint32_t>& way, std::size_t cells) {
    const std::uint64_t mix = static_cast<std::uint64_t>(constants::spine_hash_mix.value);
    const unsigned shift = static_cast<unsigned>(constants::spine_hash_shift.value);
    std::uint64_t h = static_cast<std::uint64_t>(way.size()) * mix;
    for (const std::uint32_t node : way) {
        h ^= static_cast<std::uint64_t>(node % cells) * (mix + 1u);
        h ^= h >> shift;
    }
    return h;
}

std::uint64_t hash_guide_ends(const std::vector<Cell>& ends) {
    const std::uint64_t mix = static_cast<std::uint64_t>(constants::spine_hash_mix.value);
    const unsigned shift = static_cast<unsigned>(constants::spine_hash_shift.value);
    std::uint64_t h = static_cast<std::uint64_t>(ends.size()) * mix;
    for (const Cell& cell : ends) {
        h ^= (static_cast<std::uint64_t>(cell.column) * mix) ^ (static_cast<std::uint64_t>(cell.row) * (mix + 2u));
        h ^= h >> shift;
    }
    return h;
}

bool run_spine_guide_dijkstra(const GlobalGuide& g, const std::vector<std::uint32_t>& way, const FlatGrid& grid,
                              const std::vector<Cell>& ends, Nm pitch, SpineInitAux& aux) {
    const std::size_t cells = g.columns * g.rows;
    struct GuideHeapItem {
        double cost = 0.0;
        std::uint32_t xy = 0;
        bool operator>(const GuideHeapItem& other) const { return cost > other.cost; }
    };
    aux.guide_weight_scratch.assign(cells, 1.0 + spine_stray_penalty.value);
    for (const std::uint32_t node : way) aux.guide_weight_scratch[node % cells] = 1.0;
    aux.guide_dist_scratch.assign(cells, std::numeric_limits<double>::infinity());
    std::vector<GuideHeapItem> heap;
    for (const Cell& cell : ends) {
        if (!grid.in_bounds(cell.column, cell.row)) continue;
        const std::int32_t gc = aux.guide_col[static_cast<std::size_t>(cell.column - grid.min_col)];
        const std::int32_t gr = aux.guide_row[static_cast<std::size_t>(cell.row - grid.min_row)];
        if (gc < 0 || gr < 0) continue;
        const std::uint32_t xy = static_cast<std::uint32_t>(static_cast<std::size_t>(gr) * g.columns + static_cast<std::size_t>(gc));
        if (aux.guide_dist_scratch[xy] > 0.0) {
            aux.guide_dist_scratch[xy] = 0.0;
            heap4_push(heap, {0.0, xy});
        }
    }
    if (heap.empty()) return false;
    const double slant = std::sqrt(2.0);
    double* const dist = aux.guide_dist_scratch.data();
    const double* const weight = aux.guide_weight_scratch.data();
    while (!heap.empty()) {
        const GuideHeapItem cur = heap4_pop(heap);
        if (cur.cost > dist[cur.xy]) continue;
        const std::size_t r = cur.xy / g.columns;
        const std::size_t c = cur.xy - r * g.columns;
        const double w0 = weight[cur.xy];
        for (int d = 0; d < directions; ++d) {
            const std::int64_t nr = static_cast<std::int64_t>(r) + step_y[static_cast<std::size_t>(d)];
            const std::int64_t nc = static_cast<std::int64_t>(c) + step_x[static_cast<std::size_t>(d)];
            if (nr < 0 || nr >= static_cast<std::int64_t>(g.rows) || nc < 0 || nc >= static_cast<std::int64_t>(g.columns)) continue;
            const std::uint32_t nxt = static_cast<std::uint32_t>(static_cast<std::size_t>(nr) * g.columns + static_cast<std::size_t>(nc));
            const double step = cur.cost + ((d & 1) == 0 ? 1.0 : slant) * (w0 + weight[nxt]) / 2.0;
            if (step < dist[nxt]) {
                dist[nxt] = step;
                heap4_push(heap, {step, nxt});
            }
        }
    }
    const double scale = static_cast<double>(g.cell) / static_cast<double>(pitch);
    aux.guide_field.resize(cells);
    for (std::size_t i = 0; i < cells; ++i) {
        const double coarse = dist[i] - 2.0;
        aux.guide_field[i] = (coarse > 0.0 && std::isfinite(coarse)) ? static_cast<std::int64_t>(coarse * scale) * straight : std::int64_t{0};
    }
    return true;
}

void init_spine_guide_field(const GlobalGuide& g, const std::vector<std::uint32_t>& way, const FlatGrid& grid,
                            const std::vector<Cell>& ends, const Board& board, std::uint64_t world_uid,
                            Nm pitch, SpineInitAux& aux) {
    const std::size_t cells = g.columns * g.rows;
    if (!aux.has_guide_lut || cells == 0) return;
    const std::uint64_t way_hash = hash_guide_way(way, cells);
    const std::uint64_t ends_hash = hash_guide_ends(ends);
    if (aux.gf_valid && aux.gf_world_uid == world_uid && aux.gf_outline == board.outline &&
        aux.gf_box == g.box && aux.gf_cell == g.cell && aux.gf_cols == g.columns && aux.gf_rows == g.rows &&
        aux.gf_way_size == way.size() && aux.gf_way_hash == way_hash && aux.gf_pitch == pitch &&
        aux.gf_ends_hash == ends_hash) {
        aux.has_guide_field = true;
        return;
    }
    if (!run_spine_guide_dijkstra(g, way, grid, ends, pitch, aux)) {
        aux.gf_valid = false;
        return;
    }
    aux.gf_world_uid = world_uid;
    aux.gf_outline = board.outline;
    aux.gf_box = g.box;
    aux.gf_cell = g.cell;
    aux.gf_cols = g.columns;
    aux.gf_rows = g.rows;
    aux.gf_way_size = way.size();
    aux.gf_way_hash = way_hash;
    aux.gf_pitch = pitch;
    aux.gf_ends_hash = ends_hash;
    aux.gf_valid = true;
    aux.has_guide_field = true;
}

void init_spine_way_and_guide(
    SpineState& state, const GlobalGuide* guide, const std::vector<std::uint32_t>* way,
    const Board& board, std::uint64_t world_uid, Nm pitch, const std::vector<Cell>& ends, SpineInitAux& aux) {
    aux.has_guide_lut = false;
    aux.has_guide_field = false;
    aux.stray_straight = static_cast<std::int64_t>(std::llround(static_cast<double>(straight) * spine_stray_penalty.value));
    aux.stray_diagonal = static_cast<std::int64_t>(std::llround(static_cast<double>(diagonal) * spine_stray_penalty.value));
    if (!state.has_way || !guide || !way) return;
    const GlobalGuide& g = *guide;
    std::size_t g_slots = 0;
    for (const std::int32_t s : g.slot_of)
        if (s >= 0) g_slots = std::max(g_slots, static_cast<std::size_t>(s) + 1);
    state.guide_cells = g_slots * g.rows * g.columns;
    state.arena.way_mask.assign(state.guide_cells, 0);
    for (const std::uint32_t node : *way)
        if (node < state.guide_cells) state.arena.way_mask[node] = 1;
    init_spine_guide_lut(g, state.grid, board, pitch, aux);
    init_spine_guide_field(g, *way, state.grid, ends, board, world_uid, pitch, aux);
}

}

bool spine_has_live_grid() { return spine_init_aux.has_live_grid; }

bool spine_has_live_via() { return spine_init_aux.has_live_via; }

bool spine_live_bit_blocked(const FlatGrid& grid, std::size_t layer, std::int64_t col, std::int64_t row) {
    const SpineInitAux& aux = spine_init_aux;
    if (!aux.has_live_grid || col < 0 || row < 0 ||
        static_cast<std::size_t>(col) >= aux.live_cols || static_cast<std::size_t>(row) >= aux.live_rows)
        return false;
    const std::int32_t ls = grid.layer_to_slot[layer];
    if (ls < 0) return false;
    const std::size_t bit_idx = aux.live_layer_base[static_cast<std::size_t>(ls)] +
                                static_cast<std::size_t>(row) * aux.live_cols + static_cast<std::size_t>(col);
    if (((aux.live_pair_grid.bits[bit_idx / spine_bit_word_bits] >> (bit_idx % spine_bit_word_bits)) & 1u) == 0)
        return false;
    return !aux.has_fixed_exempt ||
           ((aux.fixed_exempt_bits[bit_idx / spine_bit_word_bits] >> (bit_idx % spine_bit_word_bits)) & 1u) == 0;
}

bool spine_via_bit_blocked(std::int64_t col, std::int64_t row) {
    const SpineInitAux& aux = spine_init_aux;
    if (!aux.has_live_via || col < 0 || row < 0 ||
        static_cast<std::size_t>(col) >= aux.via_cols || static_cast<std::size_t>(row) >= aux.via_rows)
        return false;
    const std::size_t gxy = static_cast<std::size_t>(row) * aux.via_cols + static_cast<std::size_t>(col);
    if (((aux.live_via_grid.bits[gxy / spine_bit_word_bits] >> (gxy % spine_bit_word_bits)) & 1u) == 0)
        return false;
    return !aux.has_via_exempt ||
           ((aux.via_exempt_bits[gxy / spine_bit_word_bits] >> (gxy % spine_bit_word_bits)) & 1u) == 0;
}

bool spine_cell_maybe_barred(const FlatGrid& grid, std::size_t layer, Point at) {
    return (lane_mask_at(grid, layer, at) & 1u) != 0;
}

bool spine_layer_has_split_ref(std::size_t layer) {
    const SpineInitAux& aux = spine_init_aux;
    return layer < aux.layer_has_split_ref.size() && aux.layer_has_split_ref[layer] != 0;
}

bool spine_plane_box_single_region(std::size_t layer, const Box& box) {
    const SpineInitAux& aux = spine_init_aux;
    if (layer >= aux.single_plane_ref.size() || box.x0 > box.x1 || box.y0 > box.y1) return false;
    const SpineSinglePlaneRef& sp = aux.single_plane_ref[layer];
    if (!sp.valid) return false;
    if (box.x0 <= sp.rect.x0 || box.x1 >= sp.rect.x1 || box.y0 <= sp.rect.y0 || box.y1 >= sp.rect.y1) return false;
    if (!sp.has_voids) return true;
    if (box.x1 < sp.voids_union.x0 || box.x0 > sp.voids_union.x1 ||
        box.y1 < sp.voids_union.y0 || box.y0 > sp.voids_union.y1)
        return true;
    for (const Box& v : sp.voids)
        if (!(box.x1 < v.x0 || box.x0 > v.x1 || box.y1 < v.y0 || box.y0 > v.y1)) return false;
    return true;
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
            if (spine_swing_owns(existing.side, existing.key)) continue;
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
    ensure_via_point_table(engine.world_, engine.setup_, engine.net_, engine.partner_, spine_init_aux);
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
    init_spine_way_and_guide(*this, engine.setup_.guide, engine.way_, engine.board_, engine.world_.uid(), engine.setup_.pitch, ends, spine_init_aux);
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
    init_single_plane_refs(engine.world_, engine.board_, engine.bound_, aux);
    init_spine_xtalk_coarse(engine.world_, engine.board_, engine.xtalk_active_, engine.net_, engine.partner_,
                            engine.xtalk_coplanar_, engine.xtalk_broadside_, aux);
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
    init_spine_live_overlays(engine.world_, engine.board_, engine.setup_, engine.spine_half_ + engine.sag_,
                             engine.spine_via_, engine.spine_drill_, net_cl, low, high, engine.net_, engine.partner_,
                             engine.exact_gang(), grid, aux);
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
    const SpineInitAux& aux = spine_init_aux;
    if (aux.has_guide_lut) {
        const std::int64_t base = cell.layer < aux.guide_layer_off.size() ? aux.guide_layer_off[cell.layer] : std::int64_t{-1};
        if (base < 0) return 0;
        const std::int32_t gc = aux.guide_col[static_cast<std::size_t>(cell.column - grid.min_col)];
        const std::int32_t gr = aux.guide_row[static_cast<std::size_t>(cell.row - grid.min_row)];
        if (gc < 0 || gr < 0) return 0;
        const std::size_t gnode = static_cast<std::size_t>(base + static_cast<std::int64_t>(gr) * static_cast<std::int64_t>(aux.guide_cols) + static_cast<std::int64_t>(gc));
        if (gnode < guide_cells && arena.way_mask[gnode] != 0) return 0;
        return length == straight ? aux.stray_straight : aux.stray_diagonal;
    }
    const auto node = engine.setup_.guide->node_of(engine.point(cell), cell.layer);
    if (!node || (*node < guide_cells && arena.way_mask[*node] != 0)) return 0;
    return length == straight ? aux.stray_straight : aux.stray_diagonal;
}

std::int64_t SpineState::xtalk_spine(std::uint32_t slot, const Cell& cell, int heading, std::int64_t length) const {
    if (!engine.xtalk_active_) return 0;
    if (arena.xtalk_gen[slot] != xtalk_s) {
        arena.xtalk_gen[slot] = xtalk_s;
        const Point at = engine.point(cell);
        arena.xtalk_val[slot] = spine_xtalk_maybe_near(cell.layer, at)
                                    ? engine.world_.xtalk_axes(cell.layer, at, engine.net_, engine.partner_,
                                                               engine.xtalk_coplanar_, engine.xtalk_broadside_)
                                    : XtalkMask{};
    }
    return Search::xtalk_cost(arena.xtalk_val[slot], heading, length);
}

int SpineState::under_spine(std::uint32_t slot, const Cell& cell) const {
    if (arena.under_gen[slot] == under_s) return arena.under_val[slot];
    const Point pt = engine.point(cell);
    const int ground = spine_plane_box_single_region(cell.layer, Box{pt.x, pt.y, pt.x, pt.y})
                           ? 1
                           : engine.world_.ground_under(cell.layer, pt);
    arena.under_gen[slot] = under_s;
    arena.under_val[slot] = ground;
    return ground;
}

bool SpineState::parts_spine(std::uint32_t from_slot, const Cell& from, std::uint32_t to_slot, const Cell& to) const {
    if (!spine_layer_has_split_ref(to.layer)) return false;
    const Point p0 = engine.point(from);
    const Point p1 = engine.point(to);
    const Nm pad = (engine.spine_half_ > 0 && engine.pair_offset_ > 0) ? (engine.pair_offset_ + 1) : Nm{0};
    const Box seg_box{std::min(p0.x, p1.x) - pad, std::min(p0.y, p1.y) - pad,
                      std::max(p0.x, p1.x) + pad, std::max(p0.y, p1.y) + pad};
    if (spine_plane_box_single_region(to.layer, seg_box)) return false;
    return engine.parts_core(from, to, under_spine(from_slot, from), under_spine(to_slot, to), true);
}

bool SpineState::open_spine(std::uint32_t slot, const Cell& cell) {
    if (arena.legal_gen[slot] == legal_s) return (arena.legal_val[slot] & val_free) != 0;
    const SpineInitAux& aux = spine_init_aux;
    const Point at = engine.point(cell);
    if (at.x < engine.window_.x0 || at.x > engine.window_.x1 || at.y < engine.window_.y0 || at.y > engine.window_.y1) {
        arena.legal_gen[slot] = legal_s;
        arena.legal_val[slot] = 0;
        return false;
    }
    const Nm spine_r = engine.spine_half_ + engine.sag_;
    const Box& outline = engine.board_.outline;
    const Nm edge_cl = engine.board_.rules.edge_clearance;
    const bool in_env_bounds = aux.has_live_env && cell.column >= 0 && cell.row >= 0 &&
                               static_cast<std::size_t>(cell.column) < aux.env_cols &&
                               static_cast<std::size_t>(cell.row) < aux.env_rows;
    if (in_env_bounds && within(disc(at, aux.env_radius), outline, edge_cl)) {
        const std::size_t ls = static_cast<std::size_t>(grid.layer_to_slot[cell.layer]);
        const std::size_t bit_idx = aux.env_layer_base[ls] + static_cast<std::size_t>(cell.row) * aux.env_cols +
                                    static_cast<std::size_t>(cell.column);
        if (((aux.live_env_grid.bits[bit_idx / spine_bit_word_bits] >> (bit_idx % spine_bit_word_bits)) & 1u) == 0) {
            mark_spine_env_clear(*this, slot, cell.layer, at);
            return true;
        }
    }
    if (aux.has_live_grid && spine_live_bit_blocked(grid, cell.layer, cell.column, cell.row)) {
        arena.legal_gen[slot] = legal_s;
        arena.legal_val[slot] = 0;
        return false;
    }
    if (aux.can_env_fast) {
        if (!within(disc(at, spine_r), outline, edge_cl)) {
            arena.legal_gen[slot] = legal_s;
            arena.legal_val[slot] = 0;
            return false;
        }
        if (!in_env_bounds) {
            const Item env{ItemKind::track, no_net, cell.layer, cell.layer, disc(at, aux.env_radius), 0, {}, aux.pair_env_cl};
            if (engine.world_.clear_of(env)) {
                mark_spine_env_clear(*this, slot, cell.layer, at);
                return true;
            }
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
    if (spine_via_bit_blocked(cell.column, cell.row)) {
        arena.drill_gen[xy] = drill_s;
        arena.drill_val[xy] = 0;
        return false;
    }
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
    std::int64_t best = straight * std::max(dx, dy) + (diagonal - straight) * std::min(dx, dy);
    if (aux.has_guide_field) {
        const std::int32_t gc = aux.guide_col[static_cast<std::size_t>(col - grid.min_col)];
        const std::int32_t gr = aux.guide_row[static_cast<std::size_t>(row - grid.min_row)];
        if (gc >= 0 && gr >= 0) {
            const std::int64_t g_est = aux.guide_field[static_cast<std::size_t>(gr) * aux.guide_cols + static_cast<std::size_t>(gc)];
            if (g_est > best) best = g_est;
        }
    }
    return best;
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
    const bool off_goal = goal_has_layer[layer] == 0;
    const std::int64_t via_lb = off_goal ? engine.via_ : std::int64_t{0};
    if (!wrong_polarity(gp, side)) return via_lb;
    if (off_goal) return via_lb + flip_turn_cost;
    const SpineInitAux& aux = spine_init_aux;
    const Nm dx = std::abs(gp.x - engine.end_to_.x);
    const Nm dy = std::abs(gp.y - engine.end_to_.y);
    if (dx > aux.extra_lb_thresh || dy > aux.extra_lb_thresh ||
        static_cast<__int128>(dx) * dx + static_cast<__int128>(dy) * dy >
            static_cast<__int128>(aux.extra_lb_thresh) * aux.extra_lb_thresh)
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
