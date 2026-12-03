#include "schgen/route_islands.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <limits>
#include <string>
#include <cmath>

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

std::size_t node_of(std::size_t at, bool leaving) { return 2 * at + (leaving ? 1 : 0); }

struct FlowState {
    std::vector<std::size_t> feeder;
    std::vector<char> used;
    explicit FlowState(std::size_t padded) : feeder(padded, padded), used(padded, 0) {}
    void carry(const CutGrid& grid, const std::vector<std::size_t>& path) {
        for (std::size_t index = path.size() - 1; index > 0; --index) {
            const std::size_t step = path[index], before = path[index - 1], at = step / 2, behind = before / 2;
            if (step % 2 == 0 && before % 2 == 1 && at != behind) {
                if (!grid.ends[at]) feeder[at] = behind;
            } else if (step % 2 == 1 && before % 2 == 0 && at == behind) {
                used[at] = 1;
            } else if (step % 2 == 0 && before % 2 == 1 && at == behind) {
                used[at] = 0;
            } else if (step % 2 == 1 && before % 2 == 0 && at != behind) {
                if (feeder[behind] == at) feeder[behind] = grid.padded;
            }
        }
    }
    template <typename Visit> void each_step(const CutGrid& grid, std::size_t here, const Visit& visit) const {
        const std::size_t at = here / 2;
        if (here % 2 == 1) {
            const std::array<std::ptrdiff_t, 4> offsets{1, static_cast<std::ptrdiff_t>(grid.span), -1, -static_cast<std::ptrdiff_t>(grid.span)};
            for (const std::ptrdiff_t offset : offsets) {
                const std::size_t next = static_cast<std::size_t>(static_cast<std::ptrdiff_t>(at) + offset);
                if (!grid.lit[next] || grid.starts[next] || feeder[next] == at) continue;
                if (visit(node_of(next, false))) return;
            }
            if (used[at] && !grid.starts[at]) visit(node_of(at, false));
        } else {
            if (!used[at] && visit(node_of(at, true))) return;
            if (feeder[at] != grid.padded) visit(node_of(feeder[at], true));
        }
    }
    void neck_of(const CutGrid& grid, std::size_t cells, const std::vector<char>& reached, std::vector<std::size_t>* neck) const {
        if (!neck) return;
        for (std::size_t at = 0; at < cells; ++at) {
            const std::size_t spot = grid.inner(at);
            if (used[spot] && reached[node_of(spot, false)] && !reached[node_of(spot, true)]) neck->push_back(at);
        }
    }
};

bool sink_node(const CutGrid& grid, std::size_t here) { return here % 2 == 0 && grid.ends[here / 2]; }

std::size_t flow_by_paths(const CutGrid& grid, std::size_t cells, std::size_t wanted, std::vector<std::size_t>* neck) {
    FlowState state(grid.padded);
    std::vector<std::size_t> came(2 * grid.padded, 0), line(2 * grid.padded, 0);
    for (std::size_t flow = 0;; ++flow) {
        if (flow >= wanted) return flow;
        std::vector<char> seen(2 * grid.padded, 0);
        std::size_t head = 0, tail = 0, reached = 2 * grid.padded;
        for (std::size_t at = 0; at < grid.padded; ++at)
            if (grid.starts[at]) {
                seen[node_of(at, true)] = 1;
                came[node_of(at, true)] = node_of(at, true);
                line[tail++] = node_of(at, true);
            }
        while (head < tail && reached == 2 * grid.padded) {
            const std::size_t here = line[head++];
            state.each_step(grid, here, [&](std::size_t next) {
                if (seen[next]) return false;
                seen[next] = 1;
                came[next] = here;
                line[tail++] = next;
                if (!sink_node(grid, next)) return false;
                reached = next;
                return true;
            });
        }
        if (reached == 2 * grid.padded) {
            state.neck_of(grid, cells, seen, neck);
            return flow;
        }
        std::vector<std::size_t> path;
        for (std::size_t step = reached;; step = came[step]) {
            path.push_back(step);
            if (came[step] == step) break;
        }
        std::reverse(path.begin(), path.end());
        state.carry(grid, path);
    }
}

std::size_t flow_by_levels(const CutGrid& grid, std::size_t cells, std::size_t wanted, std::vector<std::size_t>* neck) {
    FlowState state(grid.padded);
    const std::size_t nodes = 2 * grid.padded, unreached = std::numeric_limits<std::size_t>::max();
    std::vector<std::size_t> level(nodes), line(nodes), arc(nodes), path;
    std::size_t flow = 0;
    for (;;) {
        if (flow >= wanted) return flow;
        std::fill(level.begin(), level.end(), unreached);
        std::size_t head = 0, tail = 0, deepest = unreached;
        for (std::size_t at = 0; at < grid.padded; ++at)
            if (grid.starts[at]) {
                level[node_of(at, true)] = 0;
                line[tail++] = node_of(at, true);
            }
        while (head < tail) {
            const std::size_t here = line[head++];
            if (level[here] >= deepest) break;
            state.each_step(grid, here, [&](std::size_t next) {
                if (level[next] != unreached) return false;
                level[next] = level[here] + 1;
                line[tail++] = next;
                if (sink_node(grid, next)) deepest = std::min(deepest, level[next]);
                return false;
            });
        }
        if (deepest == unreached) {
            std::vector<char> reached(nodes, 0);
            for (std::size_t index = 0; index < nodes; ++index) reached[index] = level[index] != unreached ? 1 : 0;
            state.neck_of(grid, cells, reached, neck);
            return flow;
        }
        std::fill(arc.begin(), arc.end(), 0);
        for (std::size_t at = 0; at < grid.padded && flow < wanted; ++at) {
            if (!grid.starts[at]) continue;
            for (;;) {
                path.assign(1, node_of(at, true));
                while (!path.empty() && !sink_node(grid, path.back())) {
                    const std::size_t here = path.back();
                    std::size_t taken = unreached, index = 0;
                    state.each_step(grid, here, [&](std::size_t next) {
                        if (index++ < arc[here]) return false;
                        if (level[next] != level[here] + 1 || level[next] > deepest || (level[next] == deepest && !sink_node(grid, next))) {
                            ++arc[here];
                            return false;
                        }
                        taken = next;
                        return true;
                    });
                    if (taken == unreached) {
                        level[here] = unreached;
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
    for (Nm row = 0; row < rows_; ++row)
        for (Nm column = 0; column < columns_; ++column) net[slot(column, row)] = on.net_at(centre(column, row), &grid);
    label_.assign(net.size(), bare);
    const Nm shrink = least / 2 / cell;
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

IslandPicture Islands::picture(std::size_t island) const {
    const Nm coarse = static_cast<Nm>(constants::current_cell.value), ratio = std::max<Nm>(1, coarse / cell);
    const Box& extent = extents_.at(island);
    IslandPicture out;
    out.origin = {box_.x0 + extent.x0 * cell, box_.y0 + extent.y0 * cell};
    out.step = ratio * cell;
    out.columns = (extent.x1 - extent.x0 + ratio) / ratio;
    out.rows = (extent.y1 - extent.y0 + ratio) / ratio;
    out.copper.assign(static_cast<std::size_t>(out.columns * out.rows), 0);
    for (Nm row = 0; row < out.rows; ++row)
        for (Nm column = 0; column < out.columns; ++column) {
            bool whole = true;
            for (Nm down = 0; down < ratio && whole; ++down)
                for (Nm across = 0; across < ratio && whole; ++across) {
                    const Nm fine_column = extent.x0 + column * ratio + across, fine_row = extent.y0 + row * ratio + down;
                    whole = fine_column < columns_ && fine_row < rows_ && label_[static_cast<std::size_t>(fine_row * columns_ + fine_column)] == static_cast<std::int32_t>(island);
                }
            out.copper[static_cast<std::size_t>(row * out.columns + column)] = whole ? 1 : 0;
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
    Box extent = extents_.at(island);
    if (window) {
        const Nm first_column = (window->x0 - box_.x0) / cell, first_row = (window->y0 - box_.y0) / cell;
        if (first_column > extent.x0) extent.x0 += (first_column - extent.x0) / ratio * ratio;
        if (first_row > extent.y0) extent.y0 += (first_row - extent.y0) / ratio * ratio;
        extent.x1 = std::min(extent.x1, (window->x1 - box_.x0) / cell);
        extent.y1 = std::min(extent.y1, (window->y1 - box_.y0) / cell);
        if (extent.x1 < extent.x0 || extent.y1 < extent.y0) return 0;
    }
    const Nm columns = (extent.x1 - extent.x0 + ratio) / ratio, rows = (extent.y1 - extent.y0 + ratio) / ratio;
    const std::size_t cells = static_cast<std::size_t>(columns * rows);
    std::vector<char> copper(cells, 0), sources(cells, 0), sinks(cells, 0);
    const auto centre = [&](Nm column, Nm row) {
        return Point{box_.x0 + (extent.x0 + column * ratio) * cell + ratio * cell / 2, box_.y0 + (extent.y0 + row * ratio) * cell + ratio * cell / 2};
    };
    for (Nm row = 0; row < rows; ++row)
        for (Nm column = 0; column < columns; ++column) {
            bool whole = true;
            for (Nm down = 0; down < ratio && whole; ++down)
                for (Nm across = 0; across < ratio && whole; ++across) {
                    const Nm fine_column = extent.x0 + column * ratio + across, fine_row = extent.y0 + row * ratio + down;
                    whole = fine_column < columns_ && fine_row < rows_ && label_[static_cast<std::size_t>(fine_row * columns_ + fine_column)] == static_cast<std::int32_t>(island);
                }
            copper[static_cast<std::size_t>(row * columns + column)] = whole ? 1 : 0;
        }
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
                    if (!copper[at] || apart(disc(centre(column, row), 0), item->shape, ratio * cell)) continue;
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
    for (std::size_t at = 0; at < cells; ++at) {
        const std::size_t spot = grid.inner(at);
        grid.lit[spot] = copper[at];
        grid.starts[spot] = sources[at];
        grid.ends[spot] = sinks[at];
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
