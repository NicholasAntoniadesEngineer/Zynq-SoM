#include "schgen/route_islands.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <limits>
#include <map>
#include <string>

namespace schgen::route {
namespace {

const Nm cell = static_cast<Nm>(constants::island_cell.value);
constexpr std::int32_t bare = -1, fresh = -2;

Nm floor_div(Nm value, Nm by) { return value >= 0 ? value / by : -((-value + by - 1) / by); }

Nm ceil_div(Nm value, Nm by) { return -floor_div(-value, by); }

std::atomic<bool> verify_widths_{false};

struct CutGrid {
    Nm columns = 0, span = 0;
    std::size_t padded = 0;
    std::vector<char> lit, starts, ends;
    std::size_t inner(std::size_t at) const { return static_cast<std::size_t>((static_cast<Nm>(at) / columns + 1) * span + static_cast<Nm>(at) % columns + 1); }
};

std::uint32_t node_of(std::uint32_t at, bool leaving) { return 2 * at + (leaving ? std::uint32_t{1} : std::uint32_t{0}); }

struct FlowState {
    std::vector<std::uint32_t> feeder;
    std::vector<char> used;
    explicit FlowState(std::size_t padded) : feeder(padded, static_cast<std::uint32_t>(padded)), used(padded, 0) {}
    void carry(const CutGrid& grid, const std::vector<std::uint32_t>& path) {
        const std::uint32_t sentinel = static_cast<std::uint32_t>(grid.padded);
        for (std::size_t index = path.size() - 1; index > 0; --index) {
            const std::uint32_t step = path[index], before = path[index - 1], at = step / 2, behind = before / 2;
            if (step % 2 == 0 && before % 2 == 1 && at != behind) {
                if (!grid.ends[at]) feeder[at] = behind;
            } else if (step % 2 == 1 && before % 2 == 0 && at == behind) {
                used[at] = 1;
            } else if (step % 2 == 0 && before % 2 == 1 && at == behind) {
                used[at] = 0;
            } else if (step % 2 == 1 && before % 2 == 0 && at != behind) {
                if (feeder[behind] == at) feeder[behind] = sentinel;
            }
        }
    }
    template <typename Visit> void each_step(const CutGrid& grid, std::uint32_t here, const Visit& visit) const {
        const std::uint32_t at = here / 2;
        const std::uint32_t sentinel = static_cast<std::uint32_t>(grid.padded);
        if (here % 2 == 1) {
            const std::array offsets{std::int32_t{1}, static_cast<std::int32_t>(grid.span), -std::int32_t{1}, -static_cast<std::int32_t>(grid.span)};
            for (const std::int32_t offset : offsets) {
                const std::uint32_t next = static_cast<std::uint32_t>(static_cast<std::int32_t>(at) + offset);
                if (!grid.lit[next] || grid.starts[next] || feeder[next] == at) continue;
                if (visit(node_of(next, false))) return;
            }
            if (used[at] && !grid.starts[at]) visit(node_of(at, false));
        } else {
            if (!used[at] && visit(node_of(at, true))) return;
            if (feeder[at] != sentinel) visit(node_of(feeder[at], true));
        }
    }
    void neck_of(const CutGrid& grid, std::size_t cells, const std::vector<char>& reached, std::vector<std::size_t>* neck) const {
        if (!neck) return;
        for (std::size_t at = 0; at < cells; ++at) {
            const std::uint32_t spot = static_cast<std::uint32_t>(grid.inner(at));
            if (used[spot] && reached[node_of(spot, false)] && !reached[node_of(spot, true)]) neck->push_back(at);
        }
    }
};

bool sink_node(const CutGrid& grid, std::uint32_t here) { return here % 2 == 0 && grid.ends[here / 2]; }

std::size_t flow_by_paths(const CutGrid& grid, std::size_t cells, std::size_t wanted, std::vector<std::size_t>* neck) {
    FlowState state(grid.padded);
    const std::uint32_t nodes = static_cast<std::uint32_t>(2 * grid.padded);
    std::vector<std::uint32_t> came(nodes, 0), line(nodes, 0);
    for (std::size_t flow = 0;; ++flow) {
        if (flow >= wanted) return flow;
        std::vector<char> seen(nodes, 0);
        std::uint32_t head = 0, tail = 0, reached = nodes;
        for (std::uint32_t at = 0; at < static_cast<std::uint32_t>(grid.padded); ++at)
            if (grid.starts[at]) {
                const std::uint32_t root = node_of(at, true);
                seen[root] = 1;
                came[root] = root;
                line[tail++] = root;
            }
        while (head < tail && reached == nodes) {
            const std::uint32_t here = line[head++];
            state.each_step(grid, here, [&](std::uint32_t next) {
                if (seen[next]) return false;
                seen[next] = 1;
                came[next] = here;
                line[tail++] = next;
                if (!sink_node(grid, next)) return false;
                reached = next;
                return true;
            });
        }
        if (reached == nodes) {
            state.neck_of(grid, cells, seen, neck);
            return flow;
        }
        std::vector<std::uint32_t> path;
        for (std::uint32_t step = reached;; step = came[step]) {
            path.push_back(step);
            if (came[step] == step) break;
        }
        std::reverse(path.begin(), path.end());
        state.carry(grid, path);
    }
}

std::size_t flow_by_levels(const CutGrid& grid, std::size_t cells, std::size_t wanted, std::vector<std::size_t>* neck) {
    FlowState state(grid.padded);
    const std::uint32_t nodes = static_cast<std::uint32_t>(2 * grid.padded), unreached = std::numeric_limits<std::uint32_t>::max();
    std::vector<std::uint32_t> level(nodes, 0), level_stamp(nodes, 0), line(nodes, 0), arc(nodes, 0), path, start_spots;
    for (std::uint32_t at = 0; at < static_cast<std::uint32_t>(grid.padded); ++at)
        if (grid.starts[at]) start_spots.push_back(at);
    std::uint32_t epoch = 0;
    std::size_t flow = 0;
    for (;;) {
        if (flow >= wanted) return flow;
        if (++epoch == 0) {
            std::fill(level_stamp.begin(), level_stamp.end(), 0);
            epoch = 1;
        }
        std::uint32_t head = 0, tail = 0, deepest = unreached;
        for (const std::uint32_t at : start_spots) {
            const std::uint32_t root = node_of(at, true);
            level_stamp[root] = epoch;
            level[root] = 0;
            arc[root] = 0;
            line[tail++] = root;
        }
        while (head < tail) {
            const std::uint32_t here = line[head++];
            if (level[here] >= deepest) break;
            state.each_step(grid, here, [&](std::uint32_t next) {
                if (level_stamp[next] == epoch) return false;
                level_stamp[next] = epoch;
                level[next] = level[here] + 1;
                arc[next] = 0;
                line[tail++] = next;
                if (sink_node(grid, next)) deepest = std::min(deepest, level[next]);
                return false;
            });
        }
        if (deepest == unreached) {
            if (neck) {
                std::vector<char> reached(nodes, 0);
                for (std::uint32_t index = 0; index < nodes; ++index) reached[index] = level_stamp[index] == epoch ? 1 : 0;
                state.neck_of(grid, cells, reached, neck);
            }
            return flow;
        }
        for (const std::uint32_t at : start_spots) {
            if (flow >= wanted) break;
            const std::uint32_t root = node_of(at, true);
            for (;;) {
                if (level_stamp[root] != epoch) break;
                path.assign(1, root);
                while (!path.empty() && !sink_node(grid, path.back())) {
                    const std::uint32_t here = path.back();
                    std::uint32_t taken = unreached, index = 0;
                    state.each_step(grid, here, [&](std::uint32_t next) {
                        if (index++ < arc[here]) return false;
                        if (level_stamp[next] != epoch || level[next] != level[here] + 1 || level[next] > deepest || (level[next] == deepest && !sink_node(grid, next))) {
                            ++arc[here];
                            return false;
                        }
                        taken = next;
                        return true;
                    });
                    if (taken == unreached) {
                        level_stamp[here] = 0;
                        path.pop_back();
                        if (!path.empty()) ++arc[path.back()];
                        continue;
                    }
                    path.push_back(taken);
                }
                if (path.empty()) break;
                state.carry(grid, path);
                ++flow;
                if (flow >= wanted) break;
            }
        }
    }
}

}

void verify_widths(bool verify) { verify_widths_.store(verify); }

namespace {
}

Islands::Islands(const Board& board, std::size_t layer, const std::vector<const Item*>& drilled) : box_(board.outline) {
    const Layer& on = board.rules.layers.at(layer);
    if (on.kind != LayerKind::plane || box_.x1 <= box_.x0 || box_.y1 <= box_.y0) return;
    columns_ = (box_.x1 - box_.x0 + cell - 1) / cell;
    rows_ = (box_.y1 - box_.y0 + cell - 1) / cell;
    Nm gap = 0, least = 0;
    if (on.regions.empty()) {
        least = board.rules.least_track;
        for (const NetClass& entry : board.rules.classes) gap = std::max(gap, entry.clearance);
    }
    for (const Region& region : on.regions) {
        gap = std::max(gap, region.clearance);
        least = std::max(least, region.least);
    }
    least_ = least;
    const PlaneGrid grid(on, box_);
    const auto centre = [&](Nm column, Nm row) { return Point{box_.x0 + column * cell + cell / 2, box_.y0 + row * cell + cell / 2}; };
    const auto slot = [&](Nm column, Nm row) { return static_cast<std::size_t>(row * columns_ + column); };
    std::vector<std::int32_t> net(static_cast<std::size_t>(columns_ * rows_), no_net);
    const Nm tile = static_cast<Nm>(constants::plane_cell.value);
    const Nm tile_ratio = tile / cell;
    const bool tiled = tile > 0 && tile % cell == 0 && tile_ratio > 0;
    const Nm tile_columns = tiled ? (columns_ + tile_ratio - 1) / tile_ratio : 0;
    const Nm tile_rows = tiled ? (rows_ + tile_ratio - 1) / tile_ratio : 0;
    constexpr std::int32_t mixed = fresh;
    std::vector<std::int32_t> tile_net;
    if (tiled) {
        tile_net.assign(static_cast<std::size_t>(tile_columns * tile_rows), mixed);
        for (Nm tr = 0; tr < tile_rows; ++tr) {
            const Nm fr0 = tr * tile_ratio, fr1 = std::min(rows_, fr0 + tile_ratio);
            const Nm ty0 = box_.y0 + tr * tile, ty1 = ty0 + tile;
            for (Nm tc = 0; tc < tile_columns; ++tc) {
                const Nm fc0 = tc * tile_ratio, fc1 = std::min(columns_, fc0 + tile_ratio);
                const Nm tx0 = box_.x0 + tc * tile, tx1 = tx0 + tile;
                const bool void_hit = !on.voids.empty() && std::any_of(on.voids.begin(), on.voids.end(), [&](const Box& v) {
                    return v.x0 <= tx1 && tx0 <= v.x1 && v.y0 <= ty1 && ty0 <= v.y1;
                });
                bool uniform_tile = false;
                std::int32_t fill_net = no_net;
                if (!void_hit) {
                    if (on.regions.empty()) {
                        uniform_tile = true;
                        fill_net = on.plane_net;
                    } else {
                        std::int32_t region_out = bare;
                        if (grid.cell_uniform(on, tc, tr, region_out)) {
                            uniform_tile = true;
                            fill_net = region_out >= 0 ? on.regions[static_cast<std::size_t>(region_out)].net : no_net;
                        }
                    }
                }
                if (uniform_tile) {
                    tile_net[static_cast<std::size_t>(tr * tile_columns + tc)] = fill_net;
                    if (fill_net != no_net) {
                        for (Nm row = fr0; row < fr1; ++row)
                            std::fill_n(net.begin() + static_cast<std::ptrdiff_t>(slot(fc0, row)), fc1 - fc0, fill_net);
                    }
                } else {
                    for (Nm row = fr0; row < fr1; ++row)
                        for (Nm column = fc0; column < fc1; ++column) net[slot(column, row)] = on.net_at(centre(column, row), &grid);
                }
            }
        }
    } else {
        for (Nm row = 0; row < rows_; ++row)
            for (Nm column = 0; column < columns_; ++column) net[slot(column, row)] = on.net_at(centre(column, row), &grid);
    }
    label_.assign(net.size(), bare);
    const Nm shrink = least / 2 / cell;
    if (tiled) {
        const Nm tile_reach = (shrink + tile_ratio - 1) / tile_ratio;
        for (Nm tr = 0; tr < tile_rows; ++tr) {
            const Nm fr0 = tr * tile_ratio, fr1 = std::min(rows_, fr0 + tile_ratio);
            const bool row_inside = fr0 >= shrink && fr1 - 1 + shrink < rows_;
            for (Nm tc = 0; tc < tile_columns; ++tc) {
                const std::int32_t tile_here = tile_net[static_cast<std::size_t>(tr * tile_columns + tc)];
                if (tile_here == no_net) continue;
                const Nm fc0 = tc * tile_ratio, fc1 = std::min(columns_, fc0 + tile_ratio);
                bool fast = tile_here != mixed && row_inside && fc0 >= shrink && fc1 - 1 + shrink < columns_;
                if (fast) {
                    const Nm nr0 = tr - tile_reach, nr1 = tr + tile_reach;
                    const Nm nc0 = tc - tile_reach, nc1 = tc + tile_reach;
                    if (nr0 < 0 || nc0 < 0 || nr1 >= tile_rows || nc1 >= tile_columns) {
                        fast = false;
                    } else {
                        for (Nm nr = nr0; nr <= nr1 && fast; ++nr)
                            for (Nm nc = nc0; nc <= nc1 && fast; ++nc)
                                fast = tile_net[static_cast<std::size_t>(nr * tile_columns + nc)] == tile_here;
                    }
                }
                if (fast) {
                    for (Nm row = fr0; row < fr1; ++row)
                        std::fill_n(label_.begin() + static_cast<std::ptrdiff_t>(slot(fc0, row)), fc1 - fc0, fresh);
                } else {
                    for (Nm row = fr0; row < fr1; ++row)
                        for (Nm column = fc0; column < fc1; ++column) {
                            const std::int32_t here = net[slot(column, row)];
                            if (here == no_net) continue;
                            bool whole = true;
                            for (Nm by_row = -1; by_row <= 1 && whole; ++by_row)
                                for (Nm by_column = -1; by_column <= 1 && whole; ++by_column) {
                                    const Nm other_column = column + by_column * shrink, other_row = row + by_row * shrink;
                                    whole = other_column >= 0 && other_row >= 0 && other_column < columns_ && other_row < rows_ && net[slot(other_column, other_row)] == here;
                                }
                            if (whole) label_[slot(column, row)] = fresh;
                        }
                }
            }
        }
    } else {
        for (Nm row = 0; row < rows_; ++row)
            for (Nm column = 0; column < columns_; ++column) {
                const std::int32_t here = net[slot(column, row)];
                if (here == no_net) continue;
                bool whole = true;
                for (Nm by_row = -1; by_row <= 1 && whole; ++by_row)
                    for (Nm by_column = -1; by_column <= 1 && whole; ++by_column) {
                        const Nm other_column = column + by_column * shrink, other_row = row + by_row * shrink;
                        whole = other_column >= 0 && other_row >= 0 && other_column < columns_ && other_row < rows_ && net[slot(other_column, other_row)] == here;
                    }
                if (whole) label_[slot(column, row)] = fresh;
            }
    }
    const auto each_cell = [&](const Item& item, Nm reach, const auto& visit) {
        const Box bound = item.shape.bound();
        const Nm first_column = std::max<Nm>(0, (bound.x0 - reach - box_.x0) / cell - 1), last_column = std::min(columns_ - 1, (bound.x1 + reach - box_.x0) / cell + 1);
        const Nm first_row = std::max<Nm>(0, (bound.y0 - reach - box_.y0) / cell - 1), last_row = std::min(rows_ - 1, (bound.y1 + reach - box_.y0) / cell + 1);
        for (Nm row = first_row; row <= last_row; ++row)
            for (Nm column = first_column; column <= last_column; ++column) visit(column, row);
    };
    const Nm reach = gap + least / 2;
    reach_ = reach;
    for (const Item* item : drilled) {
        if (item->first > layer || item->last < layer) continue;
        each_cell(*item, reach, [&](Nm column, Nm row) {
            const std::size_t at = slot(column, row);
            if (net[at] != no_net && net[at] != item->net && !apart(disc(centre(column, row), 0), item->shape, reach)) label_[at] = bare;
        });
    }
    for (const Item* item : drilled) {
        if (item->first > layer || item->last < layer || item->net == no_net) continue;
        each_cell(*item, 0, [&](Nm column, Nm row) {
            const std::size_t at = slot(column, row);
            if (net[at] == item->net && touching(disc(centre(column, row), 0), item->shape)) label_[at] = fresh;
        });
    }
    std::vector<std::size_t> open;
    for (std::size_t start = 0; start < label_.size(); ++start) {
        if (label_[start] != fresh) continue;
        const std::int32_t island = static_cast<std::int32_t>(nets_.size());
        nets_.push_back(net[start]);
        sizes_.push_back(0);
        extents_.push_back(Box{columns_, rows_, -1, -1});
        label_[start] = island;
        open.assign(1, start);
        while (!open.empty()) {
            const std::size_t at = open.back();
            open.pop_back();
            ++sizes_.back();
            const Nm column = static_cast<Nm>(at) % columns_, row = static_cast<Nm>(at) / columns_;
            Box& extent = extents_.back();
            extent = Box{std::min(extent.x0, column), std::min(extent.y0, row), std::max(extent.x1, column), std::max(extent.y1, row)};
            for (Nm by_row = -1; by_row <= 1; ++by_row)
                for (Nm by_column = -1; by_column <= 1; ++by_column) {
                    const Nm other_column = column + by_column, other_row = row + by_row;
                    if (other_column < 0 || other_row < 0 || other_column >= columns_ || other_row >= rows_) continue;
                    const std::size_t next = slot(other_column, other_row);
                    if (label_[next] != fresh || net[next] != net[start]) continue;
                    label_[next] = island;
                    open.push_back(next);
                }
        }
    }
    pictures_.resize(nets_.size());
}

std::vector<std::size_t> Islands::under(const Item& item) const {
    std::vector<std::size_t> found;
    if (item.net == no_net || columns_ == 0) return found;
    const Box bound = item.shape.bound();
    const Nm first_column = std::max<Nm>(0, (bound.x0 - box_.x0) / cell - 1), last_column = std::min(columns_ - 1, (bound.x1 - box_.x0) / cell + 1);
    const Nm first_row = std::max<Nm>(0, (bound.y0 - box_.y0) / cell - 1), last_row = std::min(rows_ - 1, (bound.y1 - box_.y0) / cell + 1);
    for (Nm row = first_row; row <= last_row; ++row)
        for (Nm column = first_column; column <= last_column; ++column) {
            const std::int32_t island = label_[static_cast<std::size_t>(row * columns_ + column)];
            if (island < 0 || nets_[static_cast<std::size_t>(island)] != item.net) continue;
            if (touching(disc(Point{box_.x0 + column * cell + cell / 2, box_.y0 + row * cell + cell / 2}, 0), item.shape)) found.push_back(static_cast<std::size_t>(island));
        }
    std::sort(found.begin(), found.end());
    found.erase(std::unique(found.begin(), found.end()), found.end());
    return found;
}

const IslandPicture& Islands::picture(std::size_t island) const {
    if (pictures_.size() != nets_.size()) pictures_.resize(nets_.size());
    std::optional<IslandPicture>& cached = pictures_.at(island);
    if (cached) return *cached;
    const Nm coarse = static_cast<Nm>(constants::current_cell.value), ratio = std::max<Nm>(1, coarse / cell);
    const Box& extent = extents_.at(island);
    IslandPicture out;
    out.origin = {box_.x0 + extent.x0 * cell, box_.y0 + extent.y0 * cell};
    out.step = ratio * cell;
    out.columns = (extent.x1 - extent.x0 + ratio) / ratio;
    out.rows = (extent.y1 - extent.y0 + ratio) / ratio;
    out.copper.assign(static_cast<std::size_t>(out.columns * out.rows), 0);
    const std::int32_t target = static_cast<std::int32_t>(island);
    for (Nm row = 0; row < out.rows; ++row)
        for (Nm column = 0; column < out.columns; ++column) {
            bool whole = true;
            for (Nm down = 0; down < ratio && whole; ++down)
                for (Nm across = 0; across < ratio && whole; ++across) {
                    const Nm fine_column = extent.x0 + column * ratio + across, fine_row = extent.y0 + row * ratio + down;
                    whole = fine_column < columns_ && fine_row < rows_ && label_[static_cast<std::size_t>(fine_row * columns_ + fine_column)] == target;
                }
            out.copper[static_cast<std::size_t>(row * out.columns + column)] = whole ? 1 : 0;
        }
    cached = std::move(out);
    return *cached;
}

void Islands::populate_pictures() const {
    for (std::size_t island = 0; island < nets_.size(); ++island) (void)picture(island);
}

std::optional<Islands> Islands::carved_with(const Board& board, std::size_t layer, const std::vector<const Item*>& extra_drilled) const {
    if (columns_ == 0 || extra_drilled.empty()) return std::nullopt;
    const Layer& on = board.rules.layers.at(layer);
    const auto centre = [&](Nm column, Nm row) { return Point{box_.x0 + column * cell + cell / 2, box_.y0 + row * cell + cell / 2}; };
    const auto slot = [&](Nm column, Nm row) { return static_cast<std::size_t>(row * columns_ + column); };
    const auto each_cell = [&](const Item& item, Nm span, const auto& visit) {
        const Box bound = item.shape.bound();
        const Nm first_column = std::max<Nm>(0, (bound.x0 - span - box_.x0) / cell - 1), last_column = std::min(columns_ - 1, (bound.x1 + span - box_.x0) / cell + 1);
        const Nm first_row = std::max<Nm>(0, (bound.y0 - span - box_.y0) / cell - 1), last_row = std::min(rows_ - 1, (bound.y1 + span - box_.y0) / cell + 1);
        for (Nm row = first_row; row <= last_row; ++row)
            for (Nm column = first_column; column <= last_column; ++column) visit(column, row);
    };
    std::vector<std::size_t> carved_cells;
    std::vector<std::pair<std::size_t, int>> restored_cells;
    for (const Item* item : extra_drilled) {
        if (item->first > layer || item->last < layer) continue;
        each_cell(*item, reach_, [&](Nm column, Nm row) {
            const std::size_t at = slot(column, row);
            const std::int32_t owner = label_[at];
            if (owner >= 0 && nets_[static_cast<std::size_t>(owner)] != item->net && !apart(disc(centre(column, row), 0), item->shape, reach_)) carved_cells.push_back(at);
        });
    }
    if (!carved_cells.empty()) {
        std::sort(carved_cells.begin(), carved_cells.end());
        carved_cells.erase(std::unique(carved_cells.begin(), carved_cells.end()), carved_cells.end());
        Box carved_box{box_.x1, box_.y1, box_.x0, box_.y0};
        for (const std::size_t at : carved_cells) {
            const Point pt = centre(static_cast<Nm>(at) % columns_, static_cast<Nm>(at) / columns_);
            carved_box = layout::united(carved_box, Box{pt.x, pt.y, pt.x, pt.y});
        }
        std::vector<const Item*> protectors;
        for (const Item& item : board.fixed) {
            if (item.kind == ItemKind::keepout || item.net == no_net || (item.drill == 0 && item.first == item.last) || item.first > layer || item.last < layer) continue;
            if (layout::overlaps(item.shape.bound(), carved_box)) protectors.push_back(&item);
        }
        for (const Item* item : extra_drilled) {
            if (item->kind == ItemKind::keepout || item->net == no_net || item->first > layer || item->last < layer) continue;
            if (layout::overlaps(item->shape.bound(), carved_box)) protectors.push_back(item);
        }
        if (!protectors.empty()) {
            carved_cells.erase(std::remove_if(carved_cells.begin(), carved_cells.end(), [&](std::size_t at) {
                const int cell_net = nets_[static_cast<std::size_t>(label_[at])];
                const Shape pt = disc(centre(static_cast<Nm>(at) % columns_, static_cast<Nm>(at) / columns_), 0);
                return std::any_of(protectors.begin(), protectors.end(), [&](const Item* item) { return item->net == cell_net && touching(pt, item->shape); });
            }), carved_cells.end());
        }
    }
    for (const Item* item : extra_drilled) {
        if (item->first > layer || item->last < layer || item->net == no_net) continue;
        each_cell(*item, 0, [&](Nm column, Nm row) {
            const std::size_t at = slot(column, row);
            if (label_[at] == bare && touching(disc(centre(column, row), 0), item->shape) && on.net_at(centre(column, row)) == item->net)
                restored_cells.emplace_back(at, item->net);
        });
    }
    if (carved_cells.empty() && restored_cells.empty()) return std::nullopt;
    std::vector<char> affected(nets_.size(), 0);
    for (const std::size_t at : carved_cells) affected[static_cast<std::size_t>(label_[at])] = 1;
    for (const auto& [at, rnet] : restored_cells) {
        const Nm column = static_cast<Nm>(at) % columns_, row = static_cast<Nm>(at) / columns_;
        for (Nm by_row = -1; by_row <= 1; ++by_row)
            for (Nm by_column = -1; by_column <= 1; ++by_column) {
                const Nm oc = column + by_column, orow = row + by_row;
                if (oc < 0 || orow < 0 || oc >= columns_ || orow >= rows_) continue;
                const std::int32_t owner = label_[slot(oc, orow)];
                if (owner >= 0 && nets_[static_cast<std::size_t>(owner)] == rnet) affected[static_cast<std::size_t>(owner)] = 1;
            }
    }
    Islands out;
    out.box_ = box_;
    out.columns_ = columns_;
    out.rows_ = rows_;
    out.least_ = least_;
    out.reach_ = reach_;
    out.label_ = label_;
    std::map<int, std::vector<std::size_t>> affected_by_net;
    for (std::size_t id = 0; id < nets_.size(); ++id) {
        if (!affected[id]) continue;
        const Box& ext = extents_[id];
        const std::int32_t target = static_cast<std::int32_t>(id);
        std::vector<std::size_t>& bucket = affected_by_net[nets_[id]];
        for (Nm row = ext.y0; row <= ext.y1; ++row)
            for (Nm column = ext.x0; column <= ext.x1; ++column) {
                const std::size_t at = slot(column, row);
                if (out.label_[at] == target) {
                    out.label_[at] = bare;
                    bucket.push_back(at);
                }
            }
    }
    for (const auto& [at, rnet] : restored_cells) affected_by_net[rnet].push_back(at);
    for (std::size_t old_id = 0; old_id < nets_.size(); ++old_id) {
        if (affected[old_id]) continue;
        const std::int32_t new_id = static_cast<std::int32_t>(out.nets_.size());
        out.nets_.push_back(nets_[old_id]);
        out.sizes_.push_back(sizes_[old_id]);
        out.extents_.push_back(extents_[old_id]);
        out.pictures_.push_back(old_id < pictures_.size() ? pictures_[old_id] : std::nullopt);
        if (new_id != static_cast<std::int32_t>(old_id)) {
            const Box& ext = extents_[old_id];
            const std::int32_t target = static_cast<std::int32_t>(old_id);
            for (Nm row = ext.y0; row <= ext.y1; ++row)
                for (Nm column = ext.x0; column <= ext.x1; ++column) {
                    const std::size_t at = slot(column, row);
                    if (out.label_[at] == target) out.label_[at] = new_id;
                }
        }
    }
    std::vector<std::size_t> open;
    for (auto& [target_net, seeds] : affected_by_net) {
        for (const std::size_t at : seeds)
            if (!std::binary_search(carved_cells.begin(), carved_cells.end(), at)) out.label_[at] = fresh;
        for (const auto& [at, rnet] : restored_cells)
            if (rnet == target_net) out.label_[at] = fresh;
        for (const std::size_t start : seeds) {
            if (out.label_[start] != fresh) continue;
            const std::int32_t island = static_cast<std::int32_t>(out.nets_.size());
            out.nets_.push_back(target_net);
            out.sizes_.push_back(0);
            out.extents_.push_back(Box{columns_, rows_, -1, -1});
            out.pictures_.emplace_back();
            out.label_[start] = island;
            open.assign(1, start);
            while (!open.empty()) {
                const std::size_t at = open.back();
                open.pop_back();
                ++out.sizes_.back();
                const Nm column = static_cast<Nm>(at) % columns_, row = static_cast<Nm>(at) / columns_;
                Box& extent = out.extents_.back();
                extent = Box{std::min(extent.x0, column), std::min(extent.y0, row), std::max(extent.x1, column), std::max(extent.y1, row)};
                for (Nm by_row = -1; by_row <= 1; ++by_row)
                    for (Nm by_column = -1; by_column <= 1; ++by_column) {
                        const Nm other_column = column + by_column, other_row = row + by_row;
                        if (other_column < 0 || other_row < 0 || other_column >= columns_ || other_row >= rows_) continue;
                        const std::size_t next = slot(other_column, other_row);
                        if (out.label_[next] != fresh) continue;
                        out.label_[next] = island;
                        open.push_back(next);
                    }
            }
        }
    }
    return out;
}

std::vector<std::size_t> pierced(const IslandPicture& picture, const Item& hole, Nm reach) {
    std::vector<std::size_t> found;
    if (picture.columns == 0) return found;
    const Nm ratio = picture.step / cell;
    if (hole.shape.count == 1) {
        const Point centre = hole.shape.core[0];
        const Nm range = reach + hole.shape.radius, half = cell / 2;
        if (range <= 0) return found;
        const __int128 limit = static_cast<__int128>(range) * range;
        const Nm fine_columns = picture.columns * ratio, fine_rows = picture.rows * ratio;
        const Nm first_row = std::max<Nm>(0, floor_div(centre.y - range - picture.origin.y - half, cell)), last_row = std::min(fine_rows - 1, floor_div(centre.y + range - picture.origin.y - half, cell) + 1);
        for (Nm coarse_row = first_row / ratio; coarse_row <= last_row / ratio; ++coarse_row) {
            Nm low = fine_columns, high = -1;
            for (Nm row = std::max(first_row, coarse_row * ratio); row <= std::min(last_row, coarse_row * ratio + ratio - 1); ++row) {
                const Nm down = picture.origin.y + row * cell + half - centre.y;
                const __int128 room = limit - static_cast<__int128>(down) * down;
                if (room <= 0) continue;
                Nm across = static_cast<Nm>(std::sqrt(static_cast<double>(room)));
                while (across > 0 && static_cast<__int128>(across) * across >= room) --across;
                while (static_cast<__int128>(across + 1) * (across + 1) < room) ++across;
                low = std::min(low, std::max<Nm>(0, ceil_div(centre.x - across - picture.origin.x - half, cell)));
                high = std::max(high, std::min(fine_columns - 1, floor_div(centre.x + across - picture.origin.x - half, cell)));
            }
            if (low > high) continue;
            const std::size_t line = static_cast<std::size_t>(coarse_row * picture.columns);
            for (Nm column = low / ratio; column <= high / ratio; ++column)
                if (picture.copper[line + static_cast<std::size_t>(column)]) found.push_back(line + static_cast<std::size_t>(column));
        }
        return found;
    }
    const Box bound = hole.shape.bound();
    const Nm first_column = std::max<Nm>(0, (bound.x0 - reach - picture.origin.x) / picture.step - 1), last_column = std::min(picture.columns - 1, (bound.x1 + reach - picture.origin.x) / picture.step + 1);
    const Nm first_row = std::max<Nm>(0, (bound.y0 - reach - picture.origin.y) / picture.step - 1), last_row = std::min(picture.rows - 1, (bound.y1 + reach - picture.origin.y) / picture.step + 1);
    for (Nm row = first_row; row <= last_row; ++row)
        for (Nm column = first_column; column <= last_column; ++column) {
            const std::size_t at = static_cast<std::size_t>(row * picture.columns + column);
            if (!picture.copper[at]) continue;
            bool cut = false;
            for (Nm down = 0; down < ratio && !cut; ++down)
                for (Nm across = 0; across < ratio && !cut; ++across) {
                    const Point fine{picture.origin.x + (column * ratio + across) * cell + cell / 2, picture.origin.y + (row * ratio + down) * cell + cell / 2};
                    cut = !apart(disc(fine, 0), hole.shape, reach);
                }
            if (cut) found.push_back(at);
        }
    return found;
}

Nm Islands::width_between(std::size_t island, const std::vector<const Item*>& from, const std::vector<const Item*>& to, Nm enough, std::vector<Point>* neck, const Box* window) const {
    const Nm coarse = static_cast<Nm>(constants::current_cell.value), ratio = std::max<Nm>(1, coarse / cell);
    const Box& base_extent = extents_.at(island);
    Box extent = base_extent;
    if (window) {
        const Nm first_column = (window->x0 - box_.x0) / cell, first_row = (window->y0 - box_.y0) / cell;
        if (first_column > extent.x0) extent.x0 += (first_column - extent.x0) / ratio * ratio;
        if (first_row > extent.y0) extent.y0 += (first_row - extent.y0) / ratio * ratio;
        extent.x1 = std::min(extent.x1, (window->x1 - box_.x0) / cell);
        extent.y1 = std::min(extent.y1, (window->y1 - box_.y0) / cell);
        if (extent.x1 < extent.x0 || extent.y1 < extent.y0) return 0;
    }
    const IslandPicture& pic = picture(island);
    const Nm col_offset = (extent.x0 - base_extent.x0) / ratio, row_offset = (extent.y0 - base_extent.y0) / ratio;
    const Nm columns = (extent.x1 - extent.x0 + ratio) / ratio, rows = (extent.y1 - extent.y0 + ratio) / ratio;
    const std::size_t cells = static_cast<std::size_t>(columns * rows);
    std::vector<char> sources(cells, 0), sinks(cells, 0);
    const auto centre = [&](Nm column, Nm row) {
        return Point{box_.x0 + (extent.x0 + column * ratio) * cell + ratio * cell / 2, box_.y0 + (extent.y0 + row * ratio) * cell + ratio * cell / 2};
    };
    const auto is_copper = [&](Nm column, Nm row) {
        return pic.copper[static_cast<std::size_t>((row_offset + row) * pic.columns + (col_offset + column))];
    };
    const auto mark = [&](const std::vector<const Item*>& items, std::vector<char>& marked) {
        bool any = false;
        for (const Item* item : items) {
            const Box bound = item->shape.bound();
            const Nm reach = item->shape.radius + ratio * cell;
            const Nm first_column = std::max<Nm>(0, (bound.x0 - reach - box_.x0) / cell - extent.x0) / ratio, last_column = std::min(columns - 1, ((bound.x1 + reach - box_.x0) / cell - extent.x0) / ratio);
            const Nm first_row = std::max<Nm>(0, (bound.y0 - reach - box_.y0) / cell - extent.y0) / ratio, last_row = std::min(rows - 1, ((bound.y1 + reach - box_.y0) / cell - extent.y0) / ratio);
            for (Nm row = first_row; row <= last_row; ++row)
                for (Nm column = first_column; column <= last_column; ++column) {
                    const std::size_t at = static_cast<std::size_t>(row * columns + column);
                    if (!is_copper(column, row) || apart(disc(centre(column, row), 0), item->shape, ratio * cell)) continue;
                    marked[at] = 1;
                    any = true;
                }
        }
        return any;
    };
    if (!mark(from, sources) || !mark(to, sinks)) return 0;
    for (std::size_t at = 0; at < cells; ++at)
        if (sources[at] && sinks[at]) return enough;
    const std::size_t wanted = static_cast<std::size_t>((enough + coarse - 1) / coarse);
    CutGrid grid;
    grid.columns = columns;
    grid.span = columns + 2;
    grid.padded = static_cast<std::size_t>(grid.span * (rows + 2));
    grid.lit.assign(grid.padded, 0);
    grid.starts.assign(grid.padded, 0);
    grid.ends.assign(grid.padded, 0);
    for (Nm row = 0; row < rows; ++row) {
        const std::size_t src_row = static_cast<std::size_t>((row_offset + row) * pic.columns + col_offset);
        const std::size_t dst_row = static_cast<std::size_t>((row + 1) * grid.span + 1);
        const std::size_t cell_row = static_cast<std::size_t>(row * columns);
        for (Nm column = 0; column < columns; ++column) {
            const std::size_t col = static_cast<std::size_t>(column);
            grid.lit[dst_row + col] = pic.copper[src_row + col];
            grid.starts[dst_row + col] = sources[cell_row + col];
            grid.ends[dst_row + col] = sinks[cell_row + col];
        }
    }
    std::vector<std::size_t> cut;
    const std::size_t flow = flow_by_levels(grid, cells, wanted, neck ? &cut : nullptr);
    if (verify_widths_.load()) {
        std::vector<std::size_t> again;
        const std::size_t checked = flow_by_paths(grid, cells, wanted, neck ? &again : nullptr);
        if (checked != flow || again != cut)
            throw RouteError("route: the pour width found by levelled flow, " + std::to_string(flow) + " cells with a neck of " + std::to_string(cut.size()) + ", differs from the one found path by path, " +
                             std::to_string(checked) + " cells with a neck of " + std::to_string(again.size()));
    }
    if (neck)
        for (const std::size_t at : cut) neck->push_back(centre(static_cast<Nm>(at) % columns, static_cast<Nm>(at) / columns));
    return static_cast<Nm>(std::min(flow, wanted)) * coarse;
}

}
