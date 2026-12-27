#include "route_board_internal.hpp"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace schgen::route {
namespace {

std::atomic<std::uint64_t> next_world_uid_{0};

void build_plane_cell_void_bits(const Board& board, const std::vector<PlaneGrid>& planes,
                                std::vector<std::vector<std::uint64_t>>& out) {
    constexpr std::size_t word_bits = std::numeric_limits<std::uint64_t>::digits;
    const Nm step = static_cast<Nm>(constants::plane_cell.value);
    const auto fdiv = [](Nm value, Nm den) { return value >= 0 ? value / den : -((-value + den - 1) / den); };
    out.assign(board.rules.layers.size(), {});
    for (std::size_t layer = 0; layer < board.rules.layers.size(); ++layer) {
        const Layer& on = board.rules.layers[layer];
        const Nm cols = planes[layer].columns();
        const Nm rows = planes[layer].rows();
        if (on.voids.empty() || cols <= 0 || rows <= 0) continue;
        const std::size_t total = static_cast<std::size_t>(cols * rows);
        std::vector<std::uint64_t>& bits = out[layer];
        bits.assign((total + word_bits - 1) / word_bits, 0);
        for (const Box& v : on.voids) {
            if (v.x0 > v.x1 || v.y0 > v.y1) continue;
            const Nm c0 = std::max<Nm>(0, fdiv(v.x0 - board.outline.x0, step));
            const Nm c1 = std::min<Nm>(cols - 1, fdiv(v.x1 - board.outline.x0, step));
            const Nm r0 = std::max<Nm>(0, fdiv(v.y0 - board.outline.y0, step));
            const Nm r1 = std::min<Nm>(rows - 1, fdiv(v.y1 - board.outline.y0, step));
            for (Nm r = r0; r <= r1; ++r) {
                const std::size_t row_base = static_cast<std::size_t>(r * cols);
                for (Nm c = c0; c <= c1; ++c) {
                    const std::size_t idx = row_base + static_cast<std::size_t>(c);
                    bits[idx / word_bits] |= (std::uint64_t{1} << (idx % word_bits));
                }
            }
        }
    }
}

void compute_world_reaches(const Board& board, Nm& reach, Nm& base_reach) {
    for (const NetClass& entry : board.rules.classes) reach = std::max(reach, entry.clearance);
    for (const Item& item : board.fixed) reach = std::max({reach, item.clearance, item.guard});
    const Nm foreign_dam = static_cast<Nm>(constants::power_via_foreign_pad_dam.value);
    reach = std::max({reach, board.rules.hole_clearance, board.rules.hole_spacing, foreign_dam});
    base_reach = std::max({board.rules.hole_clearance, board.rules.hole_spacing,
                           board.rules.classes.empty() ? Nm{0} : board.rules.classes.front().clearance, foreign_dam});
}

void init_world_xtalk(const Board& board, std::vector<std::uint8_t>& xtalk_flags,
                      std::vector<std::vector<std::size_t>>& adj_signal) {
    xtalk_flags.assign(board.nets.size(), 0);
    std::vector<char> is_plane(board.nets.size(), 0);
    for (const Layer& layer : board.rules.layers)
        if (layer.kind == LayerKind::plane)
            for (std::size_t net = 0; net < board.nets.size(); ++net)
                if (layer.carries(static_cast<int>(net))) is_plane[net] = 1;
    for (std::size_t net = 0; net < board.nets.size(); ++net)
        if (board.nets[net].bound) xtalk_flags[net] = static_cast<std::uint8_t>(1 | 2);
    for (const auto& [first, second] : board.pairs) {
        if (first >= 0 && static_cast<std::size_t>(first) < xtalk_flags.size())
            xtalk_flags[static_cast<std::size_t>(first)] = static_cast<std::uint8_t>(1 | 2);
        if (second >= 0 && static_cast<std::size_t>(second) < xtalk_flags.size())
            xtalk_flags[static_cast<std::size_t>(second)] = static_cast<std::uint8_t>(1 | 2);
    }
    for (const Item& item : board.fixed) {
        if (item.kind != ItemKind::pad || item.net < 0 || static_cast<std::size_t>(item.net) >= xtalk_flags.size()) continue;
        if (is_plane[static_cast<std::size_t>(item.net)]) continue;
        const auto current = board.pin_current.find(item.owner);
        if (current != board.pin_current.end() && std::abs(current->second) >= constants::xtalk_aggressor_amps.value)
            xtalk_flags[static_cast<std::size_t>(item.net)] =
                static_cast<std::uint8_t>(xtalk_flags[static_cast<std::size_t>(item.net)] | 2);
    }
    adj_signal.assign(board.rules.layers.size(), {});
    for (std::size_t layer = 0; layer < board.rules.layers.size(); ++layer) {
        if (board.rules.layers[layer].kind != LayerKind::signal) continue;
        if (layer > 0 && board.rules.layers[layer - 1].kind == LayerKind::signal) adj_signal[layer].push_back(layer - 1);
        if (layer + 1 < board.rules.layers.size() && board.rules.layers[layer + 1].kind == LayerKind::signal)
            adj_signal[layer].push_back(layer + 1);
    }
}

std::map<std::size_t, std::string> resolve_sensing_owners(const Board& board) {
    std::vector<std::size_t> sensing;
    for (std::size_t id = 0; id < board.fixed.size(); ++id) {
        const Item& item = board.fixed[id];
        if (item.owner == planned_sense || (item.kind == ItemKind::pad && board.taps.count(item.owner) != 0))
            sensing.push_back(id);
    }
    std::vector<std::size_t> group(sensing.size());
    std::iota(group.begin(), group.end(), std::size_t{0});
    const auto root = [&](std::size_t node) {
        while (group[node] != node) node = group[node] = group[group[node]];
        return node;
    };
    for (std::size_t a = 0; a < sensing.size(); ++a)
        for (std::size_t b = a + 1; b < sensing.size(); ++b) {
            const Item& one = board.fixed[sensing[a]];
            const Item& other = board.fixed[sensing[b]];
            if (one.net == other.net && one.first <= other.last && other.first <= one.last && touching(one.shape, other.shape))
                group[root(a)] = root(b);
        }
    std::map<std::size_t, std::string> pin_of;
    for (std::size_t index = 0; index < sensing.size(); ++index)
        if (board.fixed[sensing[index]].kind == ItemKind::pad) pin_of[root(index)] = board.fixed[sensing[index]].owner;
    std::map<std::size_t, std::string> sensed_by;
    for (std::size_t index = 0; index < sensing.size(); ++index) {
        if (board.fixed[sensing[index]].owner != planned_sense) continue;
        const auto pin = pin_of.find(root(index));
        if (pin == pin_of.end())
            throw RouteError("route: planned sense copper of " +
                             board.nets[static_cast<std::size_t>(board.fixed[sensing[index]].net)].name + " touches no sense pin");
        sensed_by[sensing[index]] = pin->second;
    }
    return sensed_by;
}

std::unordered_map<std::string, std::vector<std::size_t>> build_tap_pads(const Board& board, const std::vector<Item>& items,
                                                                         std::size_t fixed_count) {
    std::unordered_map<std::string, std::vector<std::size_t>> out;
    if (board.taps.empty()) return out;
    std::unordered_map<std::string, std::vector<std::size_t>> tap_targets;
    for (const auto& [sense_owner, tap_owner] : board.taps) tap_targets[tap_owner];
    for (std::size_t id = 0; id < fixed_count; ++id) {
        const Item& item = items[id];
        if (item.kind != ItemKind::pad) continue;
        const auto found = tap_targets.find(item.owner);
        if (found != tap_targets.end()) found->second.push_back(id);
    }
    for (const auto& [sense_owner, tap_owner] : board.taps) {
        const auto found = tap_targets.find(tap_owner);
        if (found != tap_targets.end() && !found->second.empty()) out[sense_owner] = found->second;
    }
    return out;
}

void insert_smd_box(std::vector<std::vector<std::size_t>>& grid, std::size_t base, Box bound, std::size_t value,
                    Nm grid_column, Nm grid_row, Nm grid_columns, Nm grid_rows) {
    const Nm low_col = std::clamp<Nm>(board_detail::floor_cell(bound.x0) - grid_column, 0, grid_columns - 1);
    const Nm high_col = std::clamp<Nm>(board_detail::floor_cell(bound.x1) - grid_column, 0, grid_columns - 1);
    const Nm low_row = std::clamp<Nm>(board_detail::floor_cell(bound.y0) - grid_row, 0, grid_rows - 1);
    const Nm high_row = std::clamp<Nm>(board_detail::floor_cell(bound.y1) - grid_row, 0, grid_rows - 1);
    for (Nm col = low_col; col <= high_col; ++col)
        for (Nm row = low_row; row <= high_row; ++row)
            grid[base + static_cast<std::size_t>(col * grid_rows + row)].push_back(value);
}

Shape mask_dam_shape(const Shape& shape) {
    if (shape.count != core_limit || shape.radius <= 0) return shape;
    const Point c0 = shape.core[0], c1 = shape.core[1], c2 = shape.core[2], c3 = shape.core[core_limit - 1];
    const double ux = static_cast<double>(c1.x - c0.x), uy = static_cast<double>(c1.y - c0.y);
    const double vx = static_cast<double>(c3.x - c0.x), vy = static_cast<double>(c3.y - c0.y);
    const double lu = std::hypot(ux, uy), lv = std::hypot(vx, vy);
    if (lu <= 0.0 || lv <= 0.0) return shape;
    const double rad = static_cast<double>(shape.radius);
    const double dux = ux / lu * rad, duy = uy / lu * rad;
    const double dvx = vx / lv * rad, dvy = vy / lv * rad;
    Shape sharp;
    sharp.core[0] = {c0.x + static_cast<Nm>(std::llround(-dux - dvx)), c0.y + static_cast<Nm>(std::llround(-duy - dvy))};
    sharp.core[1] = {c1.x + static_cast<Nm>(std::llround(dux - dvx)), c1.y + static_cast<Nm>(std::llround(duy - dvy))};
    sharp.core[2] = {c2.x + static_cast<Nm>(std::llround(dux + dvx)), c2.y + static_cast<Nm>(std::llround(duy + dvy))};
    sharp.core[core_limit - 1] = {c3.x + static_cast<Nm>(std::llround(-dux + dvx)), c3.y + static_cast<Nm>(std::llround(-duy + dvy))};
    sharp.count = core_limit;
    sharp.radius = 0;
    return sharp;
}

template <typename SmdEntry>
void build_smd_grids(const Board& board, const std::vector<Item>& items, const std::vector<Box>& bounds, std::size_t fixed_count,
                     Nm grid_column, Nm grid_row, Nm grid_columns, Nm grid_rows, std::vector<std::size_t>& smd_layers,
                     std::vector<SmdEntry>& smd_pads, std::vector<std::vector<std::size_t>>& smd_pad_grid,
                     std::vector<std::vector<std::size_t>>& custom_pad_part_grid) {
    std::vector<char> has_smd(board.rules.layers.size(), 0);
    for (std::size_t id = 0; id < fixed_count; ++id) {
        const Item& item = items[id];
        if (item.kind == ItemKind::pad && item.first == item.last) has_smd[item.first] = 1;
    }
    std::vector<std::int32_t> smd_slot(board.rules.layers.size(), -1);
    for (std::size_t layer = 0; layer < board.rules.layers.size(); ++layer) {
        if (!has_smd[layer]) continue;
        smd_slot[layer] = static_cast<std::int32_t>(smd_layers.size());
        smd_layers.push_back(layer);
    }
    if (smd_layers.empty()) return;
    const std::size_t stride = static_cast<std::size_t>(grid_columns * grid_rows);
    smd_pad_grid.assign(smd_layers.size() * stride, {});
    custom_pad_part_grid.assign(smd_layers.size() * stride, {});
    for (std::size_t id = 0; id < fixed_count; ++id) {
        const Item& item = items[id];
        if (item.kind != ItemKind::pad || item.first != item.last) continue;
        const Shape dam_shape = mask_dam_shape(item.shape);
        const Box pad_box = item.shape.count == core_limit && item.shape.radius > 0
                                ? layout::grown(bounds[id], item.shape.radius + 1)
                                : bounds[id];
        const std::size_t entry_idx = smd_pads.size();
        smd_pads.push_back({id, dam_shape, pad_box, dam_shape.bound(), board_detail::wide_power_item(board.rules, board.nets, item)});
        insert_smd_box(smd_pad_grid, static_cast<std::size_t>(smd_slot[item.first]) * stride, bounds[id], entry_idx,
                       grid_column, grid_row, grid_columns, grid_rows);
    }
    for (std::size_t p_idx = 0; p_idx < board.custom_pad_parts.size(); ++p_idx) {
        const CustomPadPart& part = board.custom_pad_parts[p_idx];
        if (part.layer >= smd_slot.size() || smd_slot[part.layer] < 0) continue;
        insert_smd_box(custom_pad_part_grid, static_cast<std::size_t>(smd_slot[part.layer]) * stride, part.shape.bound(), p_idx,
                       grid_column, grid_row, grid_columns, grid_rows);
    }
}

void toggle_bucket(std::vector<std::vector<std::size_t>>& grid, std::size_t slot, std::size_t id, bool insert) {
    std::vector<std::size_t>& bucket = grid[slot];
    if (insert) {
        bucket.push_back(id);
        return;
    }
    if (!bucket.empty() && bucket.back() == id) {
        bucket.pop_back();
        return;
    }
    bucket.erase(std::remove(bucket.begin(), bucket.end(), id), bucket.end());
}

}

void World::clear_soa_lane(BucketChunk& chunk, std::size_t lane) {
    chunk.x0[lane] = std::numeric_limits<Nm>::max();
    chunk.y0[lane] = std::numeric_limits<Nm>::max();
    chunk.x1[lane] = std::numeric_limits<Nm>::min();
    chunk.y1[lane] = std::numeric_limits<Nm>::min();
    chunk.id[lane] = 0;
    chunk.net[lane] = no_net;
    chunk.col[lane] = 0;
    chunk.row[lane] = 0;
    chunk.layer[lane] = 0;
    chunk.kind[lane] = 0;
    chunk.flags[lane] = 0;
}

void World::copy_soa_lane(BucketChunk& dst, std::size_t dl, const BucketChunk& src, std::size_t sl) {
    dst.x0[dl] = src.x0[sl];
    dst.y0[dl] = src.y0[sl];
    dst.x1[dl] = src.x1[sl];
    dst.y1[dl] = src.y1[sl];
    dst.id[dl] = src.id[sl];
    dst.net[dl] = src.net[sl];
    dst.col[dl] = src.col[sl];
    dst.row[dl] = src.row[sl];
    dst.layer[dl] = src.layer[sl];
    dst.kind[dl] = src.kind[sl];
    dst.flags[dl] = src.flags[sl];
}

void World::erase_soa_entry(std::vector<BucketChunk>& chunks, std::uint32_t target_id) {
    if (chunks.empty()) return;
    BucketChunk& tail = chunks.back();
    if (tail.count > 0 && tail.id[tail.count - 1] == target_id) {
        --tail.count;
        clear_soa_lane(tail, tail.count);
        if (tail.count == 0) chunks.pop_back();
        return;
    }
    bool found = false;
    std::size_t wc = 0, wl = 0;
    for (std::size_t rc = 0; rc < chunks.size(); ++rc) {
        const std::size_t n = chunks[rc].count;
        for (std::size_t rl = 0; rl < n; ++rl) {
            if (chunks[rc].id[rl] == target_id) {
                if (!found) {
                    found = true;
                    wc = rc;
                    wl = rl;
                }
                continue;
            }
            if (found) {
                copy_soa_lane(chunks[wc], wl, chunks[rc], rl);
                if (++wl == chunk_width) {
                    chunks[wc].count = static_cast<std::uint8_t>(chunk_width);
                    ++wc;
                    wl = 0;
                }
            }
        }
    }
    if (!found) return;
    if (wl == 0) {
        chunks.resize(wc);
    } else {
        chunks[wc].count = static_cast<std::uint8_t>(wl);
        for (std::size_t lane = wl; lane < chunk_width; ++lane) clear_soa_lane(chunks[wc], lane);
        chunks.resize(wc + 1);
    }
}

void World::index_soa_entry(std::vector<std::vector<BucketChunk>>& soa, std::size_t slot, std::size_t id,
                            const Box& box, bool insert) {
    std::vector<BucketChunk>& chunks = soa[slot];
    const std::uint32_t target_id = static_cast<std::uint32_t>(id);
    if (!insert) {
        erase_soa_entry(chunks, target_id);
        return;
    }
    if (chunks.empty() || chunks.back().count == chunk_width) {
        chunks.emplace_back();
        for (std::size_t lane = 0; lane < chunk_width; ++lane) clear_soa_lane(chunks.back(), lane);
    }
    BucketChunk& chunk = chunks.back();
    const std::size_t lane = chunk.count++;
    const Item& item = items_[id];
    const Reach& seat = reaches_[id];
    chunk.x0[lane] = box.x0;
    chunk.y0[lane] = box.y0;
    chunk.x1[lane] = box.x1;
    chunk.y1[lane] = box.y1;
    chunk.id[lane] = target_id;
    chunk.net[lane] = static_cast<std::int32_t>(item.net);
    chunk.col[lane] = static_cast<std::uint16_t>(seat.column);
    chunk.row[lane] = static_cast<std::uint16_t>(seat.row);
    chunk.layer[lane] = static_cast<std::uint8_t>(seat.layer);
    chunk.kind[lane] = static_cast<std::uint8_t>(item.kind);
    chunk.flags[lane] = static_cast<std::uint8_t>((item.sense ? 1u : 0u) | (item.drill > 0 ? 2u : 0u));
}

World::World(const Board& board)
    : board_(board), uid_(next_world_uid_.fetch_add(1, std::memory_order_relaxed) + 1) {
    board.validate();
    compute_world_reaches(board, reach_, base_reach_);
    grid_column_ = board_detail::floor_cell(board.outline.x0 - reach_);
    grid_row_ = board_detail::floor_cell(board.outline.y0 - reach_);
    grid_columns_ = board_detail::floor_cell(board.outline.x1 + reach_) - grid_column_ + 1;
    grid_rows_ = board_detail::floor_cell(board.outline.y1 + reach_) - grid_row_ + 1;
    wide_cell_ = std::max(board_detail::cell, reach_);
    wide_column_ = floor_step(board.outline.x0 - reach_, wide_cell_);
    wide_row_ = floor_step(board.outline.y0 - reach_, wide_cell_);
    wide_columns_ = floor_step(board.outline.x1 + reach_, wide_cell_) - wide_column_ + 1;
    wide_rows_ = floor_step(board.outline.y1 + reach_, wide_cell_) - wide_row_ + 1;
    constexpr Nm max_u16 = static_cast<Nm>(std::numeric_limits<std::uint16_t>::max());
    if (grid_columns_ > max_u16 || grid_rows_ > max_u16 || wide_columns_ > max_u16 || wide_rows_ > max_u16)
        throw RouteError("route: board spatial index exceeds bucket coordinate range");
    grid_.assign(board.rules.layers.size() * static_cast<std::size_t>(grid_columns_ * grid_rows_), {});
    grid_soa_.assign(grid_.size(), {});
    wide_grid_.assign(board.rules.layers.size() * static_cast<std::size_t>(wide_columns_ * wide_rows_), {});
    wide_grid_soa_.assign(wide_grid_.size(), {});
    xtalk_grid_.assign(grid_.size(), {});
    init_world_xtalk(board, xtalk_flags_, adj_signal_);
    const std::map<std::size_t, std::string> sensed_by = resolve_sensing_owners(board);
    for (std::size_t id = 0; id < board.fixed.size(); ++id) {
        Item item = board.fixed[id];
        item.sense = item.sense || (item.kind == ItemKind::pad && board.taps.count(item.owner) != 0);
        const auto pin = sensed_by.find(id);
        if (pin != sensed_by.end()) {
            item.sense = true;
            item.owner = pin->second;
        }
        add(item);
    }
    fixed_ = items_.size();
    journal_.clear();
    journal_epoch_.clear();
    journal_hole_epoch_.clear();
    state_epoch_ = 0;
    next_state_epoch_ = 1;
    hole_changes_ = 0;
    next_hole_epoch_ = 1;
    tap_pads_ = build_tap_pads(board, items_, fixed_);
    build_smd_grids(board, items_, bounds_, fixed_, grid_column_, grid_row_, grid_columns_, grid_rows_, smd_layers_, smd_pads_,
                    smd_pad_grid_, custom_pad_part_grid_);
    for (const Layer& layer : board.rules.layers) planes_.emplace_back(layer, board.outline);
    build_plane_cell_void_bits(board_, planes_, plane_cell_void_bits_);
    ref_layer_.resize(board.rules.layers.size());
    for (std::size_t layer = 0; layer < board.rules.layers.size(); ++layer) ref_layer_[layer] = board.reference_of(layer);
    board_detail::populate_void_nets(board_, void_allows_net_);
}

Nm World::own_reach(const Item& item) const {
    const Nm class_gap =
        item.net == no_net ? Nm{0} : board_.rules.classes[board_.nets[static_cast<std::size_t>(item.net)].net_class].clearance;
    return std::max({item.clearance, item.guard, class_gap});
}

void World::index(std::size_t id, bool insert) {
    const Item& item = items_[id];
    const Box& bound = bounds_[id];
    if (item.kind == ItemKind::track && item.net >= 0 && static_cast<std::size_t>(item.net) < xtalk_flags_.size() &&
        (xtalk_flags_[static_cast<std::size_t>(item.net)] != 0 || item.sense)) {
        each_bucket(item.first, item.last, bound, [&](std::size_t slot) {
            toggle_bucket(xtalk_grid_, slot, id, insert);
        });
    }
    if (is_wide_[id] != 0) {
        if (insert) ++wide_count_;
        else --wide_count_;
        const Box& rbox = reaches_[id].box;
        each_wide_bucket(item.first, item.last, rbox, [&](std::size_t slot) {
            toggle_bucket(wide_grid_, slot, id, insert);
            index_soa_entry(wide_grid_soa_, slot, id, rbox, insert);
        });
        return;
    }
    const Box core_box = board_detail::core_box_of(item, bound);
    each_bucket(item.first, item.last, bound, [&](std::size_t slot) {
        toggle_bucket(grid_, slot, id, insert);
        index_soa_entry(grid_soa_, slot, id, core_box, insert);
    });
}

std::size_t World::add(const Item& item) {
    const std::size_t id = items_.size();
    items_.push_back(item);
    live_.push_back(1);
    const Box bound = item.shape.bound();
    bounds_.push_back(bound);
    const Nm own = own_reach(item);
    const Box rbox = layout::grown(board_detail::core_box_of(item, bound), own);
    const bool is_wide = own > base_reach_;
    is_wide_.push_back(static_cast<std::uint8_t>(is_wide ? 1 : 0));
    const Nm col = is_wide ? std::clamp<Nm>(floor_step(rbox.x0, wide_cell_) - wide_column_, 0, wide_columns_ - 1)
                           : std::clamp<Nm>(board_detail::floor_cell(bound.x0) - grid_column_, 0, grid_columns_ - 1);
    const Nm row = is_wide ? std::clamp<Nm>(floor_step(rbox.y0, wide_cell_) - wide_row_, 0, wide_rows_ - 1)
                           : std::clamp<Nm>(board_detail::floor_cell(bound.y0) - grid_row_, 0, grid_rows_ - 1);
    reaches_.push_back({rbox, col, row, item.first});
    index(id, true);
    journal_.emplace_back(id, true);
    journal_epoch_.push_back(state_epoch_);
    journal_hole_epoch_.push_back(hole_changes_);
    state_epoch_ = next_state_epoch_++;
    ++changes_;
    if (board_detail::item_affects_holes(item)) hole_changes_ = next_hole_epoch_++;
    return id;
}

void World::remove(std::size_t id) {
    if (id < fixed_) throw RouteError("route: fixed copper cannot be removed");
    if (!live_.at(id)) return;
    index(id, false);
    live_[id] = 0;
    journal_.emplace_back(id, false);
    journal_epoch_.push_back(state_epoch_);
    journal_hole_epoch_.push_back(hole_changes_);
    state_epoch_ = next_state_epoch_++;
    ++changes_;
    if (board_detail::item_affects_holes(items_[id])) hole_changes_ = next_hole_epoch_++;
}

void World::rollback(std::size_t mark) {
    while (journal_.size() > mark) {
        const auto [id, added] = journal_.back();
        journal_.pop_back();
        state_epoch_ = journal_epoch_.back();
        journal_epoch_.pop_back();
        hole_changes_ = journal_hole_epoch_.back();
        journal_hole_epoch_.pop_back();
        ++changes_;
        if (added) {
            index(id, false);
            live_[id] = 0;
        } else {
            index(id, true);
            live_[id] = 1;
        }
    }
}

std::vector<Item> World::routed() const {
    std::vector<Item> out;
    for (std::size_t id = fixed_; id < items_.size(); ++id)
        if (live_[id]) out.push_back(items_[id]);
    return out;
}

}
