#include "layout_kernel_internal.hpp"

namespace schgen::layout {
namespace {

inline Nm manhattan(Point a, Point b) {
    const Nm dx = a.x - b.x, dy = a.y - b.y;
    return (dx < 0 ? -dx : dx) + (dy < 0 ? -dy : dy);
}

Nm mst_wirelength(std::vector<Point>& points, std::vector<Nm>& best) {
    const std::size_t present = points.size();
    if (present == 3) {
        const Nm d01 = manhattan(points[0], points[1]);
        const Nm d02 = manhattan(points[0], points[2]);
        const Nm d12 = manhattan(points[1], points[2]);
        return d01 + d02 + d12 - std::max({d01, d02, d12});
    }
    std::size_t rem = present - 1;
    best.resize(rem);
    Point* __restrict pts = points.data();
    Nm* __restrict dist = best.data();
    Point cur = pts[rem];
    std::size_t pick = 0;
    Nm pick_val = std::numeric_limits<Nm>::max();
    for (std::size_t i = 0; i < rem; ++i) {
        const Nm d = manhattan(cur, pts[i]);
        dist[i] = d;
        if (d < pick_val) {
            pick_val = d;
            pick = i;
        }
    }
    Nm total = 0;
    while (rem > 0) {
        total += pick_val;
        cur = pts[pick];
        --rem;
        if (rem == 0) break;
        pts[pick] = pts[rem];
        dist[pick] = dist[rem];
        pick = 0;
        pick_val = std::numeric_limits<Nm>::max();
        for (std::size_t i = 0; i < rem; ++i) {
            const Nm d = manhattan(cur, pts[i]);
            if (d < dist[i]) dist[i] = d;
            if (dist[i] < pick_val) {
                pick_val = dist[i];
                pick = i;
            }
        }
    }
    return total;
}

}

std::vector<std::size_t>* KernelDetail::flat_or_map_bucket(
    std::vector<std::vector<std::size_t>>& flat, std::unordered_map<Key, std::vector<std::size_t>>& map,
    Nm col, Nm row, Nm col0, Nm row0, Nm cols, Nm rows) {
    if (col >= col0 && col < col0 + cols && row >= row0 && row < row0 + rows)
        return &flat[static_cast<std::size_t>((col - col0) * rows + (row - row0))];
    return &map[detail::key_of(col, row)];
}

const std::vector<std::size_t>* KernelDetail::find_flat_or_map_bucket(
    const std::vector<std::vector<std::size_t>>& flat, const std::unordered_map<Key, std::vector<std::size_t>>& map,
    Nm col, Nm row, Nm col0, Nm row0, Nm cols, Nm rows) {
    if (col >= col0 && col < col0 + cols && row >= row0 && row < row0 + rows)
        return &flat[static_cast<std::size_t>((col - col0) * rows + (row - row0))];
    const auto cell = map.find(detail::key_of(col, row));
    return cell == map.end() ? nullptr : &cell->second;
}

void KernelDetail::build_obstacle_grid(const Problem& problem, StaticIndex& table) {
    table.has_obstacles = !problem.obstacles.empty();
    table.obstacle_csr_ready = false;
    if (!table.has_obstacles) return;
    table.obstacles_bound = problem.obstacles.front().box;
    for (std::size_t index = 1; index < problem.obstacles.size(); ++index)
        table.obstacles_bound = united(table.obstacles_bound, problem.obstacles[index].box);
    const Nm c0 = detail::cell_of(table.obstacles_bound.x0);
    const Nm c1 = detail::cell_of(table.obstacles_bound.x1);
    const Nm r0 = detail::cell_of(table.obstacles_bound.y0);
    const Nm r1 = detail::cell_of(table.obstacles_bound.y1);
    const Nm cols = std::max<Nm>(1, c1 - c0 + 1);
    const Nm rows = std::max<Nm>(1, r1 - r0 + 1);
    if (problem.obstacles.size() > std::numeric_limits<std::uint32_t>::max() ||
        cols > 262144 || rows > 262144 || cols > 262144 / rows)
        return;
    table.obstacle_col0 = c0;
    table.obstacle_row0 = r0;
    table.obstacle_cols = cols;
    table.obstacle_rows = rows;
    const std::size_t cell_count = static_cast<std::size_t>(cols * rows);
    table.obstacle_offsets.assign(cell_count + 1, 0);
    for (const Obstacle& obstacle : problem.obstacles) {
        const Nm bx0 = detail::cell_of(obstacle.box.x0), bx1 = detail::cell_of(obstacle.box.x1);
        const Nm by0 = detail::cell_of(obstacle.box.y0), by1 = detail::cell_of(obstacle.box.y1);
        for (Nm col = bx0; col <= bx1; ++col) {
            const std::size_t col_base = static_cast<std::size_t>((col - c0) * rows);
            for (Nm row = by0; row <= by1; ++row)
                ++table.obstacle_offsets[col_base + static_cast<std::size_t>(row - r0) + 1];
        }
    }
    for (std::size_t cell = 0; cell < cell_count; ++cell)
        table.obstacle_offsets[cell + 1] += table.obstacle_offsets[cell];
    table.obstacle_indices.resize(table.obstacle_offsets.back());
    std::vector<std::uint32_t> write_pos = table.obstacle_offsets;
    for (std::size_t index = 0; index < problem.obstacles.size(); ++index) {
        const Box& box = problem.obstacles[index].box;
        const Nm bx0 = detail::cell_of(box.x0), bx1 = detail::cell_of(box.x1);
        const Nm by0 = detail::cell_of(box.y0), by1 = detail::cell_of(box.y1);
        for (Nm col = bx0; col <= bx1; ++col) {
            const std::size_t col_base = static_cast<std::size_t>((col - c0) * rows);
            for (Nm row = by0; row <= by1; ++row) {
                const std::size_t cell = col_base + static_cast<std::size_t>(row - r0);
                table.obstacle_indices[write_pos[cell]++] = static_cast<std::uint32_t>(index);
            }
        }
    }
    table.obstacle_csr_ready = true;
}

void Kernel::rebind_where() {
    for (std::size_t part = 0; part < placement_.size(); ++part) {
        where_[part].clear();
        if (absent_[part]) continue;
        const auto& range = where_range_[part];
        for (Nm column = range[0]; column <= range[1]; ++column)
            for (Nm row = range[2]; row <= range.back(); ++row) where_[part].push_back(cell_bucket(column, row));
    }
}

void Kernel::rebuild() {
    ++epoch_;
    cells_.clear();
    const Box outline = board_.outline();
    const Nm pad_x = std::max(board_.width, reach_), pad_y = std::max(board_.height, reach_);
    flat_col0_ = detail::cell_of(outline.x0 - pad_x);
    flat_row0_ = detail::cell_of(outline.y0 - pad_y);
    flat_cols_ = std::max<Nm>(1, detail::cell_of(outline.x1 + pad_x) - flat_col0_ + 1);
    flat_rows_ = std::max<Nm>(1, detail::cell_of(outline.y1 + pad_y) - flat_row0_ + 1);
    const auto cell_count = static_cast<std::size_t>(flat_cols_ * flat_rows_);
    if (flat_cells_.size() == cell_count) {
        for (auto& bucket : flat_cells_) bucket.clear();
    } else {
        flat_cells_.assign(cell_count, {});
    }
    where_.resize(placement_.size());
    for (auto& list : where_) list.clear();
    spares_.resize(placement_.size());
    where_range_.assign(placement_.size(), {});
    shapes_.resize(placement_.size());
    for (std::size_t part = 0; part < placement_.size(); ++part) {
        fill_shape(part, placement_[part], shapes_[part]);
        if (!absent_[part]) insert(part);
    }
    routed_ = 0;
    pulled_ = 0;
    net_lengths_.assign(problem_.nets.size(), 0);
    net_dirty_.assign(problem_.nets.size(), 0);
    dirty_net_list_.clear();
    for (std::size_t net = 0; net < problem_.nets.size(); ++net) {
        if (problem_.nets[net].category == Category::plane) continue;
        net_lengths_[net] = net_length(net, placement_.size(), nullptr);
        routed_ += net_lengths_[net];
        pulled_ += net_lengths_[net] * problem_.nets[net].pull;
    }
}

std::vector<std::size_t>* Kernel::cell_bucket(Nm column, Nm row) {
    return KernelDetail::flat_or_map_bucket(flat_cells_, cells_, column, row,
                                             flat_col0_, flat_row0_, flat_cols_, flat_rows_);
}

const std::vector<std::size_t>* Kernel::find_bucket(Nm column, Nm row) const {
    return KernelDetail::find_flat_or_map_bucket(flat_cells_, cells_, column, row,
                                                  flat_col0_, flat_row0_, flat_cols_, flat_rows_);
}

std::vector<Kernel::Key> Kernel::keys_of(Box box) const {
    const Nm c0 = detail::cell_of(box.x0), c1 = detail::cell_of(box.x1);
    const Nm r0 = detail::cell_of(box.y0), r1 = detail::cell_of(box.y1);
    std::vector<Key> keys;
    keys.reserve(static_cast<std::size_t>((c1 - c0 + 1) * (r1 - r0 + 1)));
    for (Nm column = c0; column <= c1; ++column)
        for (Nm row = r0; row <= r1; ++row)
            keys.push_back(detail::key_of(column, row));
    return keys;
}

void Kernel::insert(std::size_t part) {
    const Box box = shapes_[part].bound;
    const std::array<Nm, 4> range{detail::cell_of(box.x0), detail::cell_of(box.x1),
                                  detail::cell_of(box.y0), detail::cell_of(box.y1)};
    std::vector<std::vector<std::size_t>*>& cells = where_[part];
    if (where_range_[part] != range || cells.empty()) {
        cells.clear();
        const Nm row_span = range[3] - range[2] + 1;
        cells.reserve(static_cast<std::size_t>((range[1] - range[0] + 1) * row_span));
        if (range[0] >= flat_col0_ && range[1] < flat_col0_ + flat_cols_ &&
            range[2] >= flat_row0_ && range[3] < flat_row0_ + flat_rows_) {
            auto* flat = flat_cells_.data();
            for (Nm column = range[0]; column <= range[1]; ++column) {
                auto* col_cells = flat + static_cast<std::size_t>((column - flat_col0_) * flat_rows_ + (range[2] - flat_row0_));
                for (Nm offset = 0; offset < row_span; ++offset) cells.push_back(col_cells + offset);
            }
        } else {
            for (Nm column = range[0]; column <= range[1]; ++column)
                for (Nm row = range[2]; row <= range[3]; ++row) cells.push_back(cell_bucket(column, row));
        }
        where_range_[part] = range;
    }
    for (std::vector<std::size_t>* members : cells) members->push_back(part);
}

void Kernel::remove(std::size_t part) {
    const Box box = shapes_[part].bound;
    const std::array<Nm, 4> range{detail::cell_of(box.x0), detail::cell_of(box.x1),
                                  detail::cell_of(box.y0), detail::cell_of(box.y1)};
    if (where_range_[part] != range || where_[part].empty())
        throw LayoutError("layout: " + problem_.parts[part].reference + " is taken out of cells it was not put in");
    for (std::vector<std::size_t>* members : where_[part]) {
        std::size_t* data = members->data();
        for (std::size_t index = members->size(); index > 0; --index) {
            if (data[index - 1] != part) continue;
            data[index - 1] = members->back();
            members->pop_back();
            break;
        }
    }
}

void Kernel::neighbours_into(Box box, std::size_t self, std::vector<std::size_t>& found, Nm margin, bool sorted) const {
    found.clear();
    if (++neighbour_epoch_ == 0) {
        std::fill(seen_neighbour_.begin(), seen_neighbour_.end(), 0);
        neighbour_epoch_ = 1;
    }
    const std::uint32_t mark = neighbour_epoch_;
    std::uint32_t* seen = seen_neighbour_.data();
    if (self < seen_neighbour_.size()) seen[self] = mark;
    const Box reach = grown(box, margin);
    const Nm c0 = detail::cell_of(reach.x0), c1 = detail::cell_of(reach.x1);
    const Nm r0 = detail::cell_of(reach.y0), r1 = detail::cell_of(reach.y1);
    if (c0 >= flat_col0_ && c1 < flat_col0_ + flat_cols_ && r0 >= flat_row0_ && r1 < flat_row0_ + flat_rows_) {
        const auto* flat = flat_cells_.data();
        const Nm row_span = r1 - r0 + 1;
        for (Nm column = c0; column <= c1; ++column) {
            const auto* col_cells = flat + static_cast<std::size_t>((column - flat_col0_) * flat_rows_ + (r0 - flat_row0_));
            for (Nm offset = 0; offset < row_span; ++offset)
                for (const std::size_t part : col_cells[offset])
                    if (seen[part] != mark) {
                        seen[part] = mark;
                        found.push_back(part);
                    }
        }
    } else {
        for (Nm column = c0; column <= c1; ++column)
            for (Nm row = r0; row <= r1; ++row) {
                const std::vector<std::size_t>* bucket = find_bucket(column, row);
                if (!bucket) continue;
                for (const std::size_t part : *bucket)
                    if (seen[part] != mark) {
                        seen[part] = mark;
                        found.push_back(part);
                    }
            }
    }
    if (sorted) std::sort(found.begin(), found.end());
}

std::vector<std::size_t> Kernel::neighbours(Box box, std::size_t self, Nm extra) const {
    std::vector<std::size_t> found;
    neighbours_into(box, self, found, reach_ + extra);
    return found;
}

Nm Kernel::net_length(std::size_t net, std::size_t moved, const Pose* pose) const {
    const auto& pins = problem_.nets[net].pins;
    const std::size_t pin_count = pins.size();
    if (pin_count < 2) return 0;
    if (pin_count == 2) {
        const Pin& a = pins[0];
        const Pin& b = pins[1];
        const bool a_moved = pose && a.part == moved;
        const bool b_moved = pose && b.part == moved;
        if ((absent_[a.part] && !a_moved) || (absent_[b.part] && !b_moved)) return 0;
        const Point pa = a_moved ? placed(problem_.footprints[problem_.parts[a.part].footprint].on(pose->face).pads[a.pad].centre,
                                          pose->at, pose->turn)
                                 : shapes_[a.part].lands[a.pad].disc.centre;
        const Point pb = b_moved ? placed(problem_.footprints[problem_.parts[b.part].footprint].on(pose->face).pads[b.pad].centre,
                                          pose->at, pose->turn)
                                 : shapes_[b.part].lands[b.pad].disc.centre;
        return manhattan(pa, pb);
    }
    std::vector<Point>& points = scratch_points_;
    points.clear();
    if (!pose) {
        for (const auto& pin : pins) {
            if (!absent_[pin.part]) points.push_back(shapes_[pin.part].lands[pin.pad].disc.centre);
        }
    } else {
        for (const auto& pin : pins) {
            if (pin.part == moved) {
                const Variant& variant = problem_.footprints[problem_.parts[pin.part].footprint].on(pose->face);
                points.push_back(placed(variant.pads[pin.pad].centre, pose->at, pose->turn));
            } else if (!absent_[pin.part]) {
                points.push_back(shapes_[pin.part].lands[pin.pad].disc.centre);
            }
        }
    }
    const std::size_t present = points.size();
    if (present < 2) return 0;
    if (present == 2) return manhattan(points[0], points[1]);
    return mst_wirelength(points, scratch_best_);
}

const std::vector<std::size_t>& Kernel::routed_nets(std::size_t part) const {
    return index_->part_routed_nets[part];
}

void Kernel::mark_nets_dirty(const std::vector<Move>& moves) {
    for (const auto& move : moves) mark_nets_dirty_part(move.part);
}

void Kernel::mark_nets_dirty_part(std::size_t part) {
    for (const std::size_t net : routed_nets(part)) {
        if (!net_dirty_[net]) {
            net_dirty_[net] = 1;
            dirty_net_list_.push_back(net);
        }
    }
}

void Kernel::flush_nets() const {
    if (dirty_net_list_.empty()) return;
    for (const std::size_t net : dirty_net_list_) {
        routed_ -= net_lengths_[net];
        pulled_ -= net_lengths_[net] * problem_.nets[net].pull;
        net_lengths_[net] = net_length(net, placement_.size(), nullptr);
        routed_ += net_lengths_[net];
        pulled_ += net_lengths_[net] * problem_.nets[net].pull;
        net_dirty_[net] = 0;
    }
    dirty_net_list_.clear();
}

Wirelength Kernel::measured_wirelength() const {
    Wirelength total;
    for (std::size_t net = 0; net < problem_.nets.size(); ++net) {
        const Nm length = net_length(net, placement_.size(), nullptr);
        switch (problem_.nets[net].category) {
        case Category::plane: total.plane += length; break;
        case Category::power: total.power += length; break;
        case Category::signal: total.signal += length; break;
        }
    }
    return total;
}

void Kernel::verify() const {
    flush_nets();
    const Wirelength measured = measured_wirelength();
    if (measured.power + measured.signal != routed_)
        throw LayoutError("layout: incremental airwire differs from a full recompute");
    std::unordered_map<Key, std::vector<std::size_t>> cells;
    std::unordered_map<Key, std::pair<Nm, Nm>> coords;
    for (std::size_t part = 0; part < placement_.size(); ++part) {
        Shape shape;
        fill_shape_exact(part, placement_[part], shape);
        if (!same_shape(shape, shapes_[part]))
            throw LayoutError("layout: stored shape of " + problem_.parts[part].reference +
                              " differs from a full recompute");
        if (!absent_[part])
            for (Nm column = detail::cell_of(shape.bound.x0); column <= detail::cell_of(shape.bound.x1); ++column)
                for (Nm row = detail::cell_of(shape.bound.y0); row <= detail::cell_of(shape.bound.y1); ++row) {
                    const Key key = detail::key_of(column, row);
                    cells[key].push_back(part);
                    coords[key] = {column, row};
                }
    }
    const auto occupied = static_cast<std::size_t>(std::count_if(cells_.begin(), cells_.end(), [](const auto& cell) {
        return !cell.second.empty();
    })) + static_cast<std::size_t>(std::count_if(flat_cells_.begin(), flat_cells_.end(), [](const auto& cell) {
        return !cell.empty();
    }));
    if (cells.size() != occupied) throw LayoutError("layout: spatial hash differs from a full recompute");
    for (std::size_t index = 0; index < tap_epochs_.size(); ++index)
        if (tap_epochs_[index] == epoch_ &&
            taps_met_before_[index] !=
                static_cast<char>(tap_met(problem_.constraints.taps[index], placement_.size(), nullptr, nullptr)))
            throw LayoutError("layout: a remembered test point stub differs from a full recompute");
    for (auto& [key, members] : cells) {
        const auto [column, row] = coords.at(key);
        const std::vector<std::size_t>* bucket = find_bucket(column, row);
        if (!bucket) throw LayoutError("layout: spatial hash cell differs from a full recompute");
        auto stored = *bucket;
        std::sort(stored.begin(), stored.end());
        std::sort(members.begin(), members.end());
        if (stored != members) throw LayoutError("layout: spatial hash cell differs from a full recompute");
    }
}

}
