#pragma once

#include "schgen/route_board.hpp"
#include "schgen/route_guard.hpp"
#include "schgen/route_islands.hpp"
#include "schgen/route_power.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace schgen::route::board_detail {

inline constexpr Nm cell = static_cast<Nm>(constants::index_cell.value);

inline Nm floor_cell(Nm value) {
    return value >= 0 ? value / cell : -((-value + cell - 1) / cell);
}

inline bool point_in_box(Point at, const Box& box) {
    return at.x >= box.x0 && at.x <= box.x1 && at.y >= box.y0 && at.y <= box.y1;
}

inline bool point_in_voids(Point at, const std::vector<Box>& voids) {
    for (const Box& box : voids)
        if (point_in_box(at, box)) return true;
    return false;
}

inline Box core_box_of(const Item& item, const Box& bound) {
    if (item.drill <= 0) return bound;
    const Point centre = item.shape.count == 1 ? item.shape.core[0]
                                               : Point{(bound.x0 + bound.x1) / 2, (bound.y0 + bound.y1) / 2};
    const Nm half = item.drill / 2;
    return layout::united(bound, Box{centre.x - half, centre.y - half, centre.x + half, centre.y + half});
}

inline Box reach_box(const Item& item, Nm margin) {
    return layout::grown(core_box_of(item, item.shape.bound()), margin);
}

inline bool within_reach(const Box& first, const Box& second) {
    return first.x0 <= second.x1 && second.x0 <= first.x1 && first.y0 <= second.y1 && second.y0 <= first.y1;
}

inline bool wide_power_item(const Rules& rules, const std::vector<Net>& nets, const Item& item) {
    if (item.net == no_net || rules.classes.empty() || static_cast<std::size_t>(item.net) >= nets.size()) return false;
    const Net& n = nets[static_cast<std::size_t>(item.net)];
    if (n.net_class >= rules.classes.size()) return false;
    const NetClass& c = rules.classes[n.net_class];
    return c.pair_width == 0 && (c.track > rules.classes.front().track || n.bulk);
}

inline bool item_affects_holes(const Item& item) {
    return item.kind != ItemKind::track || item.drill > 0 || item.first != item.last;
}

inline int ground_region_under(const Layer& under, Point at, const PlaneGrid* grid) {
    if (under.regions.empty()) return 0;
    if (point_in_voids(at, under.voids)) return 0;
    const std::optional<std::size_t> region = grid ? under.pour_at(at, grid) : under.region_at(at);
    return region ? static_cast<int>(*region) + 1 : -1;
}

inline bool void_net_allowed(const std::vector<Box>& voids, const std::vector<std::vector<int>>& allowed, Point at, int net) {
    for (std::size_t v = 0; v < voids.size(); ++v) {
        if (!point_in_box(at, voids[v])) continue;
        const std::vector<int>& vn = allowed[v];
        if (std::binary_search(vn.begin(), vn.end(), net)) return true;
    }
    return false;
}

inline void propagate_iso_bridge_void_nets(const Board& board, std::vector<std::vector<std::vector<int>>>& out) {
    if (board.iso_allowed.empty()) return;
    const std::string bridge_prefix = "ethernet_isolation_bridge_";
    for (const Item& item : board.fixed) {
        if (item.kind != ItemKind::keepout || item.owner.rfind(bridge_prefix, 0) != 0) continue;
        const auto allowed_it = board.iso_allowed.find(item.owner);
        if (allowed_it == board.iso_allowed.end() || allowed_it->second.empty()) continue;
        const Box bridge_box = item.shape.bound();
        for (std::size_t layer = 0; layer < board.rules.layers.size(); ++layer) {
            const Layer& plane = board.rules.layers[layer];
            const std::vector<Box>& voids = plane.voids;
            if (voids.empty()) continue;
            std::vector<char> visited(voids.size(), 0);
            std::vector<std::size_t> queue;
            for (std::size_t v = 0; v < voids.size(); ++v) {
                if (within_reach(voids[v], bridge_box)) {
                    visited[v] = 1;
                    queue.push_back(v);
                }
            }
            for (std::size_t head = 0; head < queue.size(); ++head) {
                const Box& cur = voids[queue[head]];
                for (std::size_t v = 0; v < voids.size(); ++v) {
                    if (!visited[v] && within_reach(cur, voids[v])) {
                        visited[v] = 1;
                        queue.push_back(v);
                    }
                }
            }
            for (const std::size_t v : queue) {
                for (const int net : allowed_it->second) {
                    if (net != no_net && !plane.carries(net) && board.references.count(net) == 0)
                        out[layer][v].push_back(net);
                }
            }
        }
    }
}

inline void populate_void_nets(const Board& board, std::vector<std::vector<std::vector<int>>>& out) {
    out.assign(board.rules.layers.size(), {});
    bool any_voids = false;
    for (std::size_t layer = 0; layer < board.rules.layers.size(); ++layer) {
        const std::vector<Box>& voids = board.rules.layers[layer].voids;
        if (voids.empty()) continue;
        out[layer].resize(voids.size());
        any_voids = true;
    }
    if (!any_voids) return;
    for (const Item& item : board.fixed) {
        if (item.kind != ItemKind::pad) continue;
        const Box bound = item.shape.bound();
        const Point centre{(bound.x0 + bound.x1) / 2, (bound.y0 + bound.y1) / 2};
        for (std::size_t layer = 0; layer < board.rules.layers.size(); ++layer) {
            const std::vector<Box>& voids = board.rules.layers[layer].voids;
            for (std::size_t v = 0; v < voids.size(); ++v) {
                if (point_in_box(centre, voids[v])) out[layer][v].push_back(item.net);
            }
        }
    }
    propagate_iso_bridge_void_nets(board, out);
    for (std::size_t layer = 0; layer < board.rules.layers.size(); ++layer) {
        for (std::vector<int>& vn : out[layer]) {
            std::sort(vn.begin(), vn.end());
            vn.erase(std::unique(vn.begin(), vn.end()), vn.end());
        }
    }
}

}

namespace schgen::route {

template <typename Visit> inline void World::each_bucket(std::size_t first, std::size_t last, Box box, const Visit& visit) const {
    const Nm low_column = std::clamp<Nm>(board_detail::floor_cell(box.x0) - grid_column_, 0, grid_columns_ - 1);
    const Nm high_column = std::clamp<Nm>(board_detail::floor_cell(box.x1) - grid_column_, 0, grid_columns_ - 1);
    const Nm low_row = std::clamp<Nm>(board_detail::floor_cell(box.y0) - grid_row_, 0, grid_rows_ - 1);
    const Nm high_row = std::clamp<Nm>(board_detail::floor_cell(box.y1) - grid_row_, 0, grid_rows_ - 1);
    for (std::size_t layer = first; layer <= last; ++layer)
        for (Nm column = low_column; column <= high_column; ++column)
            for (Nm row = low_row; row <= high_row; ++row)
                visit(static_cast<std::size_t>((static_cast<Nm>(layer) * grid_columns_ + column) * grid_rows_ + row));
}

template <typename Visit> inline void World::each_wide_bucket(std::size_t first, std::size_t last, Box box, const Visit& visit) const {
    const Nm low_column = std::clamp<Nm>(floor_step(box.x0, wide_cell_) - wide_column_, 0, wide_columns_ - 1);
    const Nm high_column = std::clamp<Nm>(floor_step(box.x1, wide_cell_) - wide_column_, 0, wide_columns_ - 1);
    const Nm low_row = std::clamp<Nm>(floor_step(box.y0, wide_cell_) - wide_row_, 0, wide_rows_ - 1);
    const Nm high_row = std::clamp<Nm>(floor_step(box.y1, wide_cell_) - wide_row_, 0, wide_rows_ - 1);
    for (std::size_t layer = first; layer <= last; ++layer)
        for (Nm column = low_column; column <= high_column; ++column)
            for (Nm row = low_row; row <= high_row; ++row)
                visit(static_cast<std::size_t>((static_cast<Nm>(layer) * wide_columns_ + column) * wide_rows_ + row));
}

template <typename Visit>
inline bool World::each_near_in(const std::vector<std::vector<BucketChunk>>& soa, Nm low_col, Nm high_col, Nm low_row,
                                Nm high_row, Nm cols, Nm rows, const Item& candidate, const Box& near, int ignore_net,
                                bool skip_own_non_via, bool skip_own_via_track, const Visit& visit) const {
    for (std::size_t layer = candidate.first; layer <= candidate.last; ++layer) {
        const Nm layer_base = static_cast<Nm>(layer) * cols;
        for (Nm col = low_col; col <= high_col; ++col) {
            const Nm col_base = (layer_base + col) * rows;
            for (Nm row = low_row; row <= high_row; ++row) {
                for (const BucketChunk& chunk : soa[static_cast<std::size_t>(col_base + row)]) {
                    const std::uint32_t mask = chunk_overlap_mask(chunk, near);
                    if (mask == 0) continue;
                    for (std::uint32_t i = 0; i < chunk.count; ++i) {
                        if ((mask & (std::uint32_t{1} << i)) == 0) continue;
                        if (std::max(candidate.first, static_cast<std::size_t>(chunk.layer[i])) != layer ||
                            std::max(low_col, static_cast<Nm>(chunk.col[i])) != col ||
                            std::max(low_row, static_cast<Nm>(chunk.row[i])) != row)
                            continue;
                        const int other_net = chunk.net[i];
                        if (ignore_net != no_net && other_net == ignore_net) continue;
                        if (other_net == candidate.net && (chunk.flags[i] & std::uint8_t{1}) == 0) {
                            const std::uint8_t k = chunk.kind[i];
                            if (skip_own_non_via && k != static_cast<std::uint8_t>(ItemKind::keepout) &&
                                k != static_cast<std::uint8_t>(ItemKind::via))
                                continue;
                            if (skip_own_via_track && k == static_cast<std::uint8_t>(ItemKind::track) &&
                                (chunk.flags[i] & std::uint8_t{2}) == 0)
                                continue;
                        }
                        if (!visit(static_cast<std::size_t>(chunk.id[i]))) return false;
                    }
                }
            }
        }
    }
    return true;
}

template <typename Visit>
inline void World::each_near_filtered(const Item& candidate, int ignore_net, const Visit& visit) const {
    const Box bound = candidate.shape.bound();
    const Nm span = std::max(base_reach_, own_reach(candidate));
    const Box near = layout::grown(board_detail::core_box_of(candidate, bound), span + 1);
    const bool skip_own_non_via = candidate.net != no_net && !candidate.sense && candidate.drill == 0 &&
                                  candidate.kind != ItemKind::keepout && candidate.kind != ItemKind::via;
    const bool skip_own_via_track = candidate.net != no_net && !candidate.sense && candidate.kind == ItemKind::via;
    const Nm low_column = std::clamp<Nm>(board_detail::floor_cell(bound.x0 - span) - grid_column_, 0, grid_columns_ - 1);
    const Nm high_column = std::clamp<Nm>(board_detail::floor_cell(bound.x1 + span) - grid_column_, 0, grid_columns_ - 1);
    const Nm low_row = std::clamp<Nm>(board_detail::floor_cell(bound.y0 - span) - grid_row_, 0, grid_rows_ - 1);
    const Nm high_row = std::clamp<Nm>(board_detail::floor_cell(bound.y1 + span) - grid_row_, 0, grid_rows_ - 1);
    if (!each_near_in(grid_soa_, low_column, high_column, low_row, high_row, grid_columns_, grid_rows_, candidate, near,
                      ignore_net, skip_own_non_via, skip_own_via_track, visit))
        return;
    if (wide_count_ > 0) {
        const Nm w_low_col = std::clamp<Nm>(floor_step(near.x0, wide_cell_) - wide_column_, 0, wide_columns_ - 1);
        const Nm w_high_col = std::clamp<Nm>(floor_step(near.x1, wide_cell_) - wide_column_, 0, wide_columns_ - 1);
        const Nm w_low_row = std::clamp<Nm>(floor_step(near.y0, wide_cell_) - wide_row_, 0, wide_rows_ - 1);
        const Nm w_high_row = std::clamp<Nm>(floor_step(near.y1, wide_cell_) - wide_row_, 0, wide_rows_ - 1);
        each_near_in(wide_grid_soa_, w_low_col, w_high_col, w_low_row, w_high_row, wide_columns_, wide_rows_, candidate, near,
                     ignore_net, skip_own_non_via, skip_own_via_track, visit);
    }
}

template <typename Visit> inline void World::each_near(const Item& candidate, const Visit& visit) const {
    each_near_filtered(candidate, no_net, visit);
}

}
