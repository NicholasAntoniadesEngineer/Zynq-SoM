#include "route_search_internal.hpp"

namespace schgen::route::search_detail {

std::uint32_t bump_buckets(std::uint32_t& stamp, std::vector<SpineBucket>& buckets, std::size_t needed) {
    if (buckets.size() < needed) buckets.resize(needed);
    if (++stamp == 0) {
        for (SpineBucket& entry : buckets) entry.stamp = 0;
        stamp = 1;
    }
    return stamp;
}

std::uint32_t bump_gen(std::uint32_t& stamp, std::vector<std::uint32_t>& gen, std::size_t needed) {
    if (gen.size() < needed) gen.resize(needed, 0);
    if (++stamp == 0) {
        std::fill(gen.begin(), gen.end(), 0);
        stamp = 1;
    }
    return stamp;
}

std::uint32_t bump_visits(std::uint32_t& stamp, std::vector<FlatVisit>& visits, std::size_t needed) {
    if (visits.size() < needed) visits.resize(needed);
    if (++stamp == 0) {
        for (FlatVisit& entry : visits) entry.stamp = 0;
        stamp = 1;
    }
    return stamp;
}

std::int64_t floor_div(Nm num, Nm den) {
    return num >= 0 ? num / den : (num - den + 1) / den;
}

const std::vector<std::pair<Nm, Nm>>& ring_offsets(Nm ring) {
    thread_local std::vector<std::vector<std::pair<Nm, Nm>>> cache;
    const std::size_t idx = static_cast<std::size_t>(ring);
    if (idx >= cache.size()) cache.resize(idx + 1);
    std::vector<std::pair<Nm, Nm>>& offsets = cache[idx];
    if (!offsets.empty()) return offsets;
    if (ring == 0) {
        offsets.emplace_back(0, 0);
        return offsets;
    }
    for (Nm across = -ring; across <= ring; ++across) {
        offsets.emplace_back(across, -ring);
        offsets.emplace_back(across, ring);
    }
    for (Nm down = -ring + 1; down <= ring - 1; ++down) {
        offsets.emplace_back(-ring, down);
        offsets.emplace_back(ring, down);
    }
    std::sort(offsets.begin(), offsets.end(), [](const std::pair<Nm, Nm>& a, const std::pair<Nm, Nm>& b) {
        const Nm da = a.first * a.first + a.second * a.second, db = b.first * b.first + b.second * b.second;
        return da != db ? da < db : a < b;
    });
    return offsets;
}

Key cell_key(const Cell& cell) {
    const std::uint64_t bits = 26, mask = (std::uint64_t{1} << bits) - 1;
    return (static_cast<std::uint64_t>(cell.layer) << (bits + bits)) |
           ((static_cast<std::uint64_t>(cell.column) & mask) << bits) |
           (static_cast<std::uint64_t>(cell.row) & mask);
}

Key posed_key(const Cell& cell, int heading, int side) {
    return (cell_key(cell) * static_cast<std::uint64_t>(directions) + static_cast<std::uint64_t>(heading)) * 2 +
           static_cast<std::uint64_t>(side > 0 ? 1 : 0);
}

Point beside(Point at, int heading, double by) {
    const double scale = heading % 2 == 0 ? 1.0 : 1.0 / std::sqrt(2.0);
    const std::size_t way = static_cast<std::size_t>(heading);
    return {
        at.x + static_cast<Nm>(std::llround(-static_cast<double>(step_y[way]) * scale * by)),
        at.y + static_cast<Nm>(std::llround(static_cast<double>(step_x[way]) * scale * by))
    };
}

Key state_key(const Cell& cell, int side, int turned) {
    const std::uint64_t sided = (cell_key(cell) << 2) | static_cast<std::uint64_t>(side == 0 ? 0 : side > 0 ? 1 : 2);
    return sided * static_cast<std::uint64_t>(2 * directions) + static_cast<std::uint64_t>(turned);
}

int heading_of(Point from, Point to) {
    const auto sign = [](Nm value) { return value > 0 ? 1 : value < 0 ? -1 : 0; };
    for (int heading = 0; heading < directions; ++heading)
        if (step_x[static_cast<std::size_t>(heading)] == sign(to.x - from.x) &&
            step_y[static_cast<std::size_t>(heading)] == sign(to.y - from.y))
            return heading;
    return undirected;
}

Box grown_within(Box box, Nm by, const Box& limit) {
    return {std::max(limit.x0, box.x0 - by), std::max(limit.y0, box.y0 - by),
            std::min(limit.x1, box.x1 + by), std::min(limit.y1, box.y1 + by)};
}

bool covers(const Box& a, const Box& b) {
    return a.x0 <= b.x0 && a.y0 <= b.y0 && a.x1 >= b.x1 && a.y1 >= b.y1;
}

bool large_pad_vip_clear(const World& world, const Item& drilled) {
    if (drilled.kind != ItemKind::via || drilled.net == no_net || !world.board().rules.pad_vias) return true;
    const Nm min_span = static_cast<Nm>(constants::large_pad_vip_span.value);
    const Nm min_inset = static_cast<Nm>(constants::large_pad_vip_inset.value);
    bool ok = true;
    world.each_meeting(drilled, [&](std::size_t id) {
        const Item& other = world.item(id);
        if (other.kind != ItemKind::pad || other.net != drilled.net || other.first != other.last) return true;
        if (other.first < drilled.first || other.first > drilled.last) return true;
        const Box b = other.shape.bound();
        if (b.x1 - b.x0 < min_span || b.y1 - b.y0 < min_span) return true;
        if (!touching(drilled.shape, other.shape)) return true;
        if (!contains_disc(other.shape, drilled.shape.core[0], drilled.shape.radius + min_inset)) {
            ok = false;
            return false;
        }
        return true;
    });
    return ok;
}

Nm fab_track_floor(const Board& board, const NetClass& entry) {
    return std::max(board.rules.least_track, std::min(entry.track, static_cast<Nm>(constants::min_track_floor.value)));
}

bool is_wide_power_net(const Board& board, const SearchSetup& setup, int net) {
    if (!setup.sense.empty() || net == no_net || board.rules.classes.empty() ||
        static_cast<std::size_t>(net) >= board.nets.size())
        return false;
    const Net& net_entry = board.nets[static_cast<std::size_t>(net)];
    const NetClass& entry = board.rules.classes[net_entry.net_class];
    const Nm signal_track = board.rules.classes.front().track;
    return entry.pair_width == 0 && (entry.track > signal_track || net_entry.bulk || setup.min_track > signal_track);
}

Nm neck_floor_for(const Board& board, const SearchSetup& setup, int net, Nm pad_least) {
    const NetClass& entry = board.rules.classes[board.nets[static_cast<std::size_t>(net)].net_class];
    const Nm fab = fab_track_floor(board, entry);
    if (!is_wide_power_net(board, setup, net)) return fab;
    const Nm power = std::min({static_cast<Nm>(constants::min_power_neck.value), entry.track, pad_least});
    return std::max(fab, power);
}

bool net_carries_plane(const Board& board, int net) {
    return net != no_net && std::any_of(board.rules.layers.begin(), board.rules.layers.end(),
                                        [&](const Layer& layer) { return layer.kind == LayerKind::plane && layer.carries(net); });
}

std::unordered_map<PierceKey, bool, PierceHash>& ensure_flat_pierce_cache(const World& world, int effective_net) {
    FlatArena& arena = flat_arena;
    const Board& board = world.board();
    const PlaneGrid* plane0 = board.rules.layers.empty() ? nullptr : world.plane(0);
    if (arena.pierce_world != &world || arena.pierce_board != &board || arena.pierce_plane != plane0 ||
        arena.pierce_hole_changes != world.hole_changes() || arena.pierce_net != effective_net) {
        arena.pierce_cache.clear();
        arena.pierce_world = &world;
        arena.pierce_board = &board;
        arena.pierce_plane = plane0;
        arena.pierce_hole_changes = world.hole_changes();
        arena.pierce_net = effective_net;
    }
    return arena.pierce_cache;
}

bool world_pierces_safely_cached(const World& world, const Item& probe, int effective_net, int probe_plane_net) {
    auto& cache = ensure_flat_pierce_cache(world, effective_net);
    const PierceKey key{probe.first, probe.last, 1, probe.shape.radius, probe.drill,
                        probe.shape.core[0].x, probe.shape.core[0].y, probe_plane_net, 0};
    const auto found = cache.find(key);
    if (found != cache.end()) return found->second;
    const bool ok = world.pierces_safely(probe);
    if (cache.size() < static_cast<std::size_t>(pierce_cache_cap.value)) cache.emplace(key, ok);
    return ok;
}

namespace {

inline constexpr std::size_t bit_word_bits = std::numeric_limits<std::uint64_t>::digits;

std::int64_t ceil_div(Nm num, Nm den) {
    return -floor_div(-num, den);
}

void mix_u64(std::uint64_t& h, std::uint64_t v, std::uint64_t mix, unsigned shift) {
    h ^= v * mix;
    h ^= h >> shift;
}

void hash_fixed_item(std::uint64_t& h, const Item& item, std::uint64_t mix, unsigned shift) {
    mix_u64(h, static_cast<std::uint64_t>(item.kind), mix, shift);
    mix_u64(h, static_cast<std::uint64_t>(item.net), mix + 1u, shift);
    mix_u64(h, static_cast<std::uint64_t>(item.first), mix + 2u, shift);
    mix_u64(h, static_cast<std::uint64_t>(item.last), mix, shift);
    mix_u64(h, static_cast<std::uint64_t>(item.drill), mix + 1u, shift);
    mix_u64(h, static_cast<std::uint64_t>(item.clearance), mix + 2u, shift);
    mix_u64(h, static_cast<std::uint64_t>(item.shape.count), mix, shift);
    mix_u64(h, static_cast<std::uint64_t>(item.shape.radius), mix + 1u, shift);
    for (std::size_t i = 0; i < item.shape.count; ++i) {
        mix_u64(h, static_cast<std::uint64_t>(item.shape.core[i].x), mix, shift);
        mix_u64(h, static_cast<std::uint64_t>(item.shape.core[i].y), mix + 2u, shift);
    }
}

std::uint64_t hash_fixed_items(const Board& board) {
    const std::uint64_t mix = static_cast<std::uint64_t>(constants::spine_hash_mix.value);
    const unsigned shift = static_cast<unsigned>(constants::spine_hash_shift.value);
    const std::size_t n = board.fixed.size();
    const std::size_t cap = static_cast<std::size_t>(fixed_hash_sample_cap.value);
    std::uint64_t h = static_cast<std::uint64_t>(n) * mix;
    if (n <= cap) {
        for (const Item& item : board.fixed) hash_fixed_item(h, item, mix, shift);
        return h;
    }
    const std::size_t stride = n / cap;
    for (std::size_t i = 0; i < n; i += stride) hash_fixed_item(h, board.fixed[i], mix, shift);
    hash_fixed_item(h, board.fixed.back(), mix, shift);
    return h;
}

void set_bit_span(std::vector<std::uint64_t>& bits, std::size_t base, std::size_t c_lo, std::size_t c_hi) {
    const std::size_t b0 = base + c_lo;
    const std::size_t b1 = base + c_hi;
    const std::size_t w0 = b0 / bit_word_bits;
    const std::size_t w1 = b1 / bit_word_bits;
    const unsigned o0 = static_cast<unsigned>(b0 % bit_word_bits);
    const unsigned o1 = static_cast<unsigned>(b1 % bit_word_bits);
    const std::uint64_t first_mask = ~std::uint64_t{0} << o0;
    const std::uint64_t last_mask = o1 + 1u == bit_word_bits ? ~std::uint64_t{0} : ((std::uint64_t{1} << (o1 + 1u)) - 1u);
    if (w0 == w1) {
        bits[w0] |= (first_mask & last_mask);
        return;
    }
    bits[w0] |= first_mask;
    for (std::size_t w = w0 + 1; w < w1; ++w) bits[w] = ~std::uint64_t{0};
    bits[w1] |= last_mask;
}

Nm strict_dx_max(Nm reach, Nm dy) {
    const __int128 r2 = static_cast<__int128>(reach) * static_cast<__int128>(reach);
    const __int128 d2 = static_cast<__int128>(dy) * static_cast<__int128>(dy);
    if (d2 >= r2) return -1;
    const __int128 rem = r2 - d2;
    Nm dx = static_cast<Nm>(std::sqrt(static_cast<double>(rem)));
    while (dx > 0 && static_cast<__int128>(dx) * static_cast<__int128>(dx) >= rem) --dx;
    while (static_cast<__int128>(dx + 1) * static_cast<__int128>(dx + 1) < rem) ++dx;
    return dx;
}

bool axis_aligned_core_box(const Shape& shape, Box& out) {
    if (shape.count == 1) {
        out = {shape.core[0].x, shape.core[0].y, shape.core[0].x, shape.core[0].y};
        return true;
    }
    if (shape.count == 2) {
        if (shape.core[0].x != shape.core[1].x && shape.core[0].y != shape.core[1].y) return false;
        out = {std::min(shape.core[0].x, shape.core[1].x), std::min(shape.core[0].y, shape.core[1].y),
               std::max(shape.core[0].x, shape.core[1].x), std::max(shape.core[0].y, shape.core[1].y)};
        return true;
    }
    if (shape.count != core_limit) return false;
    Nm x0 = shape.core[0].x, x1 = x0, y0 = shape.core[0].y, y1 = y0;
    for (std::size_t i = 1; i < core_limit; ++i) {
        x0 = std::min(x0, shape.core[i].x);
        x1 = std::max(x1, shape.core[i].x);
        y0 = std::min(y0, shape.core[i].y);
        y1 = std::max(y1, shape.core[i].y);
    }
    if (x0 == x1 || y0 == y1) return false;
    std::uint8_t seen = 0;
    for (std::size_t i = 0; i < core_limit; ++i) {
        const Point p = shape.core[i];
        const bool lx = p.x == x0, hx = p.x == x1;
        const bool ly = p.y == y0, hy = p.y == y1;
        if ((!lx && !hx) || (!ly && !hy)) return false;
        const unsigned corner = (hx ? 1u : 0u) | (hy ? 2u : 0u);
        seen = static_cast<std::uint8_t>(seen | (std::uint8_t{1} << corner));
    }
    if (seen != static_cast<std::uint8_t>((std::uint8_t{1} << core_limit) - 1u)) return false;
    out = {x0, y0, x1, y1};
    return true;
}

void update_rect_bounds(FixedNetRect& rect_out, bool& any_set, std::int64_t c_lo, std::int64_t c_hi, std::int64_t r) {
    if (!any_set) {
        rect_out.c0 = c_lo;
        rect_out.c1 = c_hi;
        rect_out.r0 = r;
        rect_out.r1 = r;
        any_set = true;
    } else {
        rect_out.c0 = std::min(rect_out.c0, c_lo);
        rect_out.c1 = std::max(rect_out.c1, c_hi);
        rect_out.r0 = std::min(rect_out.r0, r);
        rect_out.r1 = std::max(rect_out.r1, r);
    }
}

void rasterize_rect_core(FixedBitgrid& fg, std::size_t first, std::size_t last, const Box& core, Nm reach,
                         FixedNetRect& rect_out, bool& any_set) {
    if (reach <= 0) return;
    const Nm ox = fg.outline.x0, oy = fg.outline.y0, pitch = fg.pitch;
    const std::int64_t cols_i = static_cast<std::int64_t>(fg.cols);
    const std::int64_t rows_i = static_cast<std::int64_t>(fg.rows);
    const std::int64_t r_min = std::max<std::int64_t>(0, ceil_div(core.y0 - (reach - 1) - oy, pitch));
    const std::int64_t r_max = std::min<std::int64_t>(rows_i - 1, floor_div(core.y1 + (reach - 1) - oy, pitch));
    for (std::int64_t r = r_min; r <= r_max; ++r) {
        const Nm at_y = oy + r * pitch;
        const Nm dy = at_y < core.y0 ? core.y0 - at_y : (at_y > core.y1 ? at_y - core.y1 : Nm{0});
        const Nm dx_max = dy == 0 ? (reach - 1) : strict_dx_max(reach, dy);
        if (dx_max < 0) continue;
        const std::int64_t c_lo = std::max<std::int64_t>(0, ceil_div(core.x0 - dx_max - ox, pitch));
        const std::int64_t c_hi = std::min<std::int64_t>(cols_i - 1, floor_div(core.x1 + dx_max - ox, pitch));
        if (c_lo > c_hi) continue;
        update_rect_bounds(rect_out, any_set, c_lo, c_hi, r);
        const std::size_t row_off = static_cast<std::size_t>(r) * fg.cols;
        for (std::size_t layer = first; layer <= last; ++layer) {
            const std::int32_t plane = fg.layer_to_plane[layer];
            if (plane < 0) continue;
            set_bit_span(fg.bits, static_cast<std::size_t>(plane) * fg.xy_size + row_off,
                         static_cast<std::size_t>(c_lo), static_cast<std::size_t>(c_hi));
        }
    }
}

void rasterize_general_shape(FixedBitgrid& fg, std::size_t first, std::size_t last, const Shape& shape, Nm reach,
                             FixedNetRect& rect_out, bool& any_set) {
    if (reach <= 0) return;
    const Nm ox = fg.outline.x0, oy = fg.outline.y0, pitch = fg.pitch;
    const Box grown = layout::grown(shape.bound(), std::max<Nm>(0, reach - shape.radius));
    const std::int64_t cols_i = static_cast<std::int64_t>(fg.cols);
    const std::int64_t rows_i = static_cast<std::int64_t>(fg.rows);
    const std::int64_t c_min = std::max<std::int64_t>(0, floor_div(grown.x0 - ox, pitch));
    const std::int64_t c_max = std::min<std::int64_t>(cols_i - 1, ceil_div(grown.x1 - ox, pitch));
    const std::int64_t r_min = std::max<std::int64_t>(0, floor_div(grown.y0 - oy, pitch));
    const std::int64_t r_max = std::min<std::int64_t>(rows_i - 1, ceil_div(grown.y1 - oy, pitch));
    for (std::int64_t r = r_min; r <= r_max; ++r) {
        const Nm at_y = oy + r * pitch;
        const std::size_t row_off = static_cast<std::size_t>(r) * fg.cols;
        for (std::int64_t c = c_min; c <= c_max; ++c) {
            if (!closer(disc({ox + c * pitch, at_y}, 0), shape, reach)) continue;
            update_rect_bounds(rect_out, any_set, c, c, r);
            for (std::size_t layer = first; layer <= last; ++layer) {
                const std::int32_t plane = fg.layer_to_plane[layer];
                if (plane < 0) continue;
                const std::size_t bit_idx = static_cast<std::size_t>(plane) * fg.xy_size + row_off + static_cast<std::size_t>(c);
                fg.bits[bit_idx / bit_word_bits] |= (std::uint64_t{1} << (bit_idx % bit_word_bits));
            }
        }
    }
}

void rasterize_fixed_item(FixedBitgrid& fg, const Board& board, const Item& item) {
    if (item.shape.count == 0 || item.first >= board.rules.layers.size()) return;
    const std::size_t last = std::min(item.last, board.rules.layers.size() - 1);
    bool touches_signal = false;
    for (std::size_t layer = item.first; layer <= last; ++layer) {
        if (fg.layer_to_plane[layer] >= 0) {
            touches_signal = true;
            break;
        }
    }
    if (!touches_signal) return;
    if (item.kind == ItemKind::keepout && board.iso_allowed.find(item.owner) != board.iso_allowed.end()) return;
    Nm reach = 0;
    if (item.kind == ItemKind::keepout) {
        reach = fg.min_half + item.shape.radius + 1;
    } else {
        const std::size_t cls = (item.net != no_net && static_cast<std::size_t>(item.net) < board.nets.size())
                                    ? board.nets[static_cast<std::size_t>(item.net)].net_class
                                    : std::size_t{0};
        const Nm min_gap = std::max({fg.min_clearance, board.rules.classes[cls].clearance, item.clearance});
        reach = fg.min_half + item.shape.radius + min_gap;
        if (item.shape.count == 1 && item.drill > 0)
            reach = std::max(reach, fg.min_half + item.drill / 2 + board.rules.hole_clearance);
    }
    FixedNetRect rect_out{item.first, last, 0, -1, 0, -1};
    bool any_set = false;
    Box core{};
    if (axis_aligned_core_box(item.shape, core)) {
        rasterize_rect_core(fg, item.first, last, core, reach, rect_out, any_set);
    } else {
        rasterize_general_shape(fg, item.first, last, item.shape, reach, rect_out, any_set);
    }
    if (item.kind != ItemKind::keepout && item.shape.count != 1 && item.drill > 0) {
        const Point dc = drill_center(item);
        const Nm drill_reach = fg.min_half + item.drill / 2 + board.rules.hole_clearance;
        rasterize_rect_core(fg, item.first, last, {dc.x, dc.y, dc.x, dc.y}, drill_reach, rect_out, any_set);
    }
    if (any_set && item.kind != ItemKind::keepout && item.net >= 0 &&
        static_cast<std::size_t>(item.net) < fg.net_rects.size()) {
        fg.net_rects[static_cast<std::size_t>(item.net)].push_back(rect_out);
    }
}

bool fixed_bitgrid_matches(const FixedBitgrid& fg, const World& world, const Board& board, const PlaneGrid* plane0,
                           Nm pitch, Nm min_half, Nm min_clearance, std::uint64_t content_hash) {
    return fg.world == &world && fg.board == &board && fg.plane0 == plane0 &&
           fg.fixed_data == board.fixed.data() && fg.nets_data == board.nets.data() &&
           fg.layers_data == board.rules.layers.data() && fg.fixed_count == board.fixed.size() &&
           fg.net_count == board.nets.size() && fg.layer_count == board.rules.layers.size() &&
           fg.iso_count == board.iso_allowed.size() && fg.outline == board.outline &&
           fg.pitch == pitch && fg.edge_clearance == board.rules.edge_clearance &&
           fg.hole_clearance == board.rules.hole_clearance && fg.min_half == min_half &&
           fg.min_clearance == min_clearance && fg.content_hash == content_hash;
}

}

const FixedBitgrid& ensure_fixed_bitgrid(const World& world, Nm pitch) {
    FixedBitgrid& fg = flat_arena.fixed_grid;
    const Board& board = world.board();
    const PlaneGrid* plane0 = board.rules.layers.empty() ? nullptr : world.plane(0);
    if (pitch <= 0 || board.rules.layers.empty() || board.rules.classes.empty() ||
        board.outline.x1 < board.outline.x0 || board.outline.y1 < board.outline.y0) {
        fg.valid = false;
        return fg;
    }
    Nm min_half = (fab_track_floor(board, board.rules.classes.front()) + 1) / 2;
    Nm min_clearance = board.rules.classes.front().clearance;
    for (const NetClass& entry : board.rules.classes) {
        min_half = std::min(min_half, (fab_track_floor(board, entry) + 1) / 2);
        min_clearance = std::min(min_clearance, entry.clearance);
    }
    const std::uint64_t content_hash = hash_fixed_items(board);
    if (fixed_bitgrid_matches(fg, world, board, plane0, pitch, min_half, min_clearance, content_hash)) return fg;
    fg.world = &world;
    fg.board = &board;
    fg.plane0 = plane0;
    fg.fixed_data = board.fixed.data();
    fg.nets_data = board.nets.data();
    fg.layers_data = board.rules.layers.data();
    fg.fixed_count = board.fixed.size();
    fg.net_count = board.nets.size();
    fg.layer_count = board.rules.layers.size();
    fg.iso_count = board.iso_allowed.size();
    fg.outline = board.outline;
    fg.pitch = pitch;
    fg.edge_clearance = board.rules.edge_clearance;
    fg.hole_clearance = board.rules.hole_clearance;
    fg.min_half = min_half;
    fg.min_clearance = min_clearance;
    fg.content_hash = content_hash;
    fg.valid = false;
    fg.layer_to_plane.assign(board.rules.layers.size(), -1);
    std::size_t planes = 0;
    for (std::size_t layer = 0; layer < board.rules.layers.size(); ++layer) {
        if (board.rules.layers[layer].kind == LayerKind::signal)
            fg.layer_to_plane[layer] = static_cast<std::int32_t>(planes++);
    }
    const std::uint64_t cols_u = static_cast<std::uint64_t>(floor_div(board.outline.x1 - board.outline.x0, pitch)) + 1;
    const std::uint64_t rows_u = static_cast<std::uint64_t>(floor_div(board.outline.y1 - board.outline.y0, pitch)) + 1;
    if (planes == 0 || cols_u * rows_u * planes > static_cast<std::uint64_t>(constants::flat_limit.value)) return fg;
    fg.cols = static_cast<std::size_t>(cols_u);
    fg.rows = static_cast<std::size_t>(rows_u);
    fg.xy_size = fg.cols * fg.rows;
    fg.bits.assign((planes * fg.xy_size + bit_word_bits - 1) / bit_word_bits, 0);
    fg.net_rects.assign(board.nets.size(), {});
    for (const Item& item : board.fixed) rasterize_fixed_item(fg, board, item);
    fg.valid = true;
    return fg;
}

void append_unique_id(std::vector<std::size_t>& dst, std::size_t id) {
    if (std::find(dst.begin(), dst.end(), id) == dst.end()) dst.push_back(id);
}

void append_unique_probe(std::vector<Item>& dst, const Item& probe, std::size_t cap) {
    if (dst.size() >= cap) return;
    const bool dup = std::any_of(dst.begin(), dst.end(), [&](const Item& prev) {
        return prev.shape.core[0] == probe.shape.core[0] && prev.first == probe.first && prev.last == probe.last;
    });
    if (!dup) dst.push_back(probe);
}

void carry_pour_blockers(const SearchSetup& setup, const SearchResult& from, SearchResult& to) {
    if (to.path && (setup.soft_from == 0 || to.crossed.empty())) return;
    for (const std::size_t id : from.pour_blockers) append_unique_id(to.pour_blockers, id);
    for (const Item& probe : from.pour_probes) append_unique_probe(to.pour_probes, probe);
}

bool FlatGrid::finalize_bounds(const Board& board, const Box& window, Nm pitch,
                             const std::vector<Cell>& a, const std::vector<Cell>& b, std::uint64_t limit) {
    if (slot_to_layer.empty()) return false;
    min_col = floor_div(window.x0 - board.outline.x0, pitch) - 1;
    max_col = floor_div(window.x1 - board.outline.x0, pitch) + 1;
    min_row = floor_div(window.y0 - board.outline.y0, pitch) - 1;
    max_row = floor_div(window.y1 - board.outline.y0, pitch) + 1;
    const auto expand = [&](const std::vector<Cell>& cells) {
        for (const Cell& cell : cells) {
            min_col = std::min(min_col, cell.column);
            max_col = std::max(max_col, cell.column);
            min_row = std::min(min_row, cell.row);
            max_row = std::max(max_row, cell.row);
        }
    };
    expand(a);
    expand(b);
    if (max_col < min_col || max_row < min_row) return false;
    const std::uint64_t c = static_cast<std::uint64_t>(max_col - min_col + 1);
    const std::uint64_t r = static_cast<std::uint64_t>(max_row - min_row + 1);
    const std::uint64_t slots = c * r * static_cast<std::uint64_t>(slot_to_layer.size());
    if (slots > limit) return false;
    cols = static_cast<std::size_t>(c);
    rows = static_cast<std::size_t>(r);
    xy_size = cols * rows;
    total_slots = static_cast<std::size_t>(slots);
    return true;
}

}
