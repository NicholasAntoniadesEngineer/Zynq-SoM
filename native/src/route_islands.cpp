#include "schgen/route_islands.hpp"

#include <algorithm>

namespace schgen::route {
namespace {

const Nm cell = static_cast<Nm>(constants::island_cell.value);
constexpr std::int32_t bare = -1, fresh = -2;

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
        label_[start] = island;
        open.assign(1, start);
        while (!open.empty()) {
            const std::size_t at = open.back();
            open.pop_back();
            ++sizes_.back();
            const Nm column = static_cast<Nm>(at) % columns_, row = static_cast<Nm>(at) / columns_;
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

}
