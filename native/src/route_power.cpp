#include "schgen/route_power.hpp"

#include "schgen/layout_geometry.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <deque>
#include <iomanip>
#include <map>
#include <sstream>

namespace schgen::route {
namespace {

constexpr int unowned = -1;
constexpr std::array<std::int64_t, 4> side_x{1, 0, -1, 0}, side_y{0, 1, 0, -1};

struct Grid {
    Point origin;
    Nm cell = 0;
    std::int64_t columns = 0, rows = 0;
    bool inside(std::int64_t column, std::int64_t row) const { return column >= 0 && row >= 0 && column < columns && row < rows; }
    std::size_t index(std::int64_t column, std::int64_t row) const { return static_cast<std::size_t>(row * columns + column); }
    std::int64_t column_of(std::size_t index) const { return static_cast<std::int64_t>(index) % columns; }
    std::int64_t row_of(std::size_t index) const { return static_cast<std::int64_t>(index) / columns; }
    Point centre(std::int64_t column, std::int64_t row) const { return {origin.x + column * cell + cell / 2, origin.y + row * cell + cell / 2}; }
    Point corner(std::int64_t column, std::int64_t row) const { return {origin.x + column * cell, origin.y + row * cell}; }
};

struct Pin {
    std::size_t cell = 0;
    std::string owner;
    bool seated = false;
};

Box plan_limit(const Board& board) {
    std::optional<Box> widest;
    for (const Layer& layer : board.rules.layers)
        for (const Region& region : layer.regions) {
            if (region.outline.empty()) continue;
            Box hull{region.outline.front().x, region.outline.front().y, region.outline.front().x, region.outline.front().y};
            for (const Point& corner : region.outline) hull = layout::united(hull, Box{corner.x, corner.y, corner.x, corner.y});
            if (!widest || (hull.x1 - hull.x0) * (hull.y1 - hull.y0) > (widest->x1 - widest->x0) * (widest->y1 - widest->y0)) widest = hull;
        }
    if (widest) return *widest;
    const Nm edge = board.rules.edge_clearance;
    return {board.outline.x0 + edge, board.outline.y0 + edge, board.outline.x1 - edge, board.outline.y1 - edge};
}

std::vector<Point> outline_of(const Grid& grid, const std::vector<int>& part, int wanted) {
    using Vertex = std::pair<std::int64_t, std::int64_t>;
    std::multimap<Vertex, Vertex> edges;
    const auto same = [&](std::int64_t column, std::int64_t row) { return grid.inside(column, row) && part[grid.index(column, row)] == wanted; };
    for (std::int64_t row = 0; row < grid.rows; ++row)
        for (std::int64_t column = 0; column < grid.columns; ++column) {
            if (!same(column, row)) continue;
            if (!same(column, row - 1)) edges.emplace(Vertex{column, row}, Vertex{column + 1, row});
            if (!same(column + 1, row)) edges.emplace(Vertex{column + 1, row}, Vertex{column + 1, row + 1});
            if (!same(column, row + 1)) edges.emplace(Vertex{column + 1, row + 1}, Vertex{column, row + 1});
            if (!same(column - 1, row)) edges.emplace(Vertex{column, row + 1}, Vertex{column, row});
        }
    std::vector<Vertex> best;
    __int128 best_area = 0;
    while (!edges.empty()) {
        std::vector<Vertex> loop;
        Vertex from = edges.begin()->first, to = edges.begin()->second;
        const Vertex start = from;
        edges.erase(edges.begin());
        loop.push_back(from);
        while (to != start) {
            loop.push_back(to);
            const auto range = edges.equal_range(to);
            auto pick = range.first;
            std::int64_t pick_turn = 0;
            bool found = false;
            for (auto candidate = range.first; candidate != range.second; ++candidate) {
                const std::int64_t turn = (to.first - from.first) * (candidate->second.second - to.second) - (to.second - from.second) * (candidate->second.first - to.first);
                if (!found || turn > pick_turn) {
                    pick = candidate;
                    pick_turn = turn;
                    found = true;
                }
            }
            if (!found) break;
            from = to;
            to = pick->second;
            edges.erase(pick);
        }
        __int128 area = 0;
        for (std::size_t index = 0, last = loop.size() - 1; index < loop.size(); last = index++)
            area += static_cast<__int128>(loop[last].first) * loop[index].second - static_cast<__int128>(loop[index].first) * loop[last].second;
        if (area < 0) area = -area;
        if (area > best_area) {
            best_area = area;
            best = loop;
        }
    }
    std::vector<Point> outline;
    for (std::size_t index = 0; index < best.size(); ++index) {
        const Vertex& before = best[(index + best.size() - 1) % best.size()];
        const Vertex& here = best[index];
        const Vertex& after = best[(index + 1) % best.size()];
        if ((here.first - before.first) * (after.second - here.second) == (here.second - before.second) * (after.first - here.first)) continue;
        outline.push_back(grid.corner(here.first, here.second));
    }
    return outline;
}

}

PowerPlan plan_power(const World& world, std::size_t layer, const std::vector<int>& rails, Nm cell) {
    const Board& board = world.board();
    if (layer >= board.rules.layers.size() || cell <= 0) throw RouteError("route: a power plan needs a stated layer and a positive cell size");
    const Box limit = plan_limit(board);
    Grid grid{{limit.x0, limit.y0}, cell, (limit.x1 - limit.x0) / cell, (limit.y1 - limit.y0) / cell};
    if (grid.columns <= 0 || grid.rows <= 0) throw RouteError("route: the board is smaller than one cell of the power plan");
    const std::size_t cells = static_cast<std::size_t>(grid.columns * grid.rows);
    std::vector<char> shut(cells, 0);
    std::vector<std::vector<int>> foreign(cells);
    for (std::int64_t row = 0; row < grid.rows; ++row)
        for (std::int64_t column = 0; column < grid.columns; ++column) {
            const std::size_t at = grid.index(column, row);
            const Point centre = grid.centre(column, row);
            for (const Box& box : board.rules.layers[layer].voids)
                if (centre.x >= box.x0 - cell && centre.x <= box.x1 + cell && centre.y >= box.y0 - cell && centre.y <= box.y1 + cell) shut[at] = 1;
            for (const std::size_t id : world.conflicts(Item{ItemKind::track, no_net, layer, layer, disc(centre, cell / 2), 0, {}, 0})) {
                const int net = world.item(id).net;
                if (net == no_net) shut[at] = 1;
                else if (std::find(foreign[at].begin(), foreign[at].end(), net) == foreign[at].end()) foreign[at].push_back(net);
            }
        }
    std::vector<int> owner(cells, unowned);
    const auto usable = [&](int rail, int net, std::int64_t column, std::int64_t row) {
        if (!grid.inside(column, row)) return false;
        const std::size_t at = grid.index(column, row);
        if (shut[at] || (owner[at] != unowned && owner[at] != rail)) return false;
        if (std::any_of(foreign[at].begin(), foreign[at].end(), [&](int other) { return other != net; })) return false;
        for (std::int64_t down = -1; down <= 1; ++down)
            for (std::int64_t across = -1; across <= 1; ++across) {
                if (!grid.inside(column + across, row + down)) continue;
                const int beside = owner[grid.index(column + across, row + down)];
                if (beside != unowned && beside != rail) return false;
            }
        return true;
    };
    PowerPlan plan;
    plan.layer = layer;
    std::vector<int> wanted(cells, unowned), seen(cells, 0);
    std::vector<std::size_t> came(cells, 0);
    int stamp = 0;
    for (std::size_t slot = 0; slot < rails.size(); ++slot) {
        const int rail = static_cast<int>(slot), net = rails[slot];
        RailReport report;
        report.net = net;
        std::vector<Pin> pins;
        for (const Item& item : board.fixed) {
            if (item.kind != ItemKind::pad || item.net != net) continue;
            ++report.pins;
            const Box bound = item.shape.bound();
            const std::int64_t column = ((bound.x0 + bound.x1) / 2 - grid.origin.x) / cell, row = ((bound.y0 + bound.y1) / 2 - grid.origin.y) / cell;
            Pin pin{0, item.owner, false};
            for (std::int64_t ring = 0; ring <= static_cast<std::int64_t>(constants::power_seek.value) && !pin.seated; ++ring)
                for (std::int64_t down = -ring; down <= ring && !pin.seated; ++down)
                    for (std::int64_t across = -ring; across <= ring && !pin.seated; ++across) {
                        if (std::max(std::abs(down), std::abs(across)) != ring || !usable(rail, net, column + across, row + down)) continue;
                        pin.cell = grid.index(column + across, row + down);
                        pin.seated = true;
                    }
            if (pin.seated) wanted[pin.cell] = rail;
            pins.push_back(std::move(pin));
        }
        const auto first = std::find_if(pins.begin(), pins.end(), [](const Pin& pin) { return pin.seated; });
        if (first != pins.end()) owner[first->cell] = rail;
        const auto roomy = [&](std::int64_t column, std::int64_t row) {
            for (std::int64_t down = -1; down <= 1; ++down)
                for (std::int64_t across = -1; across <= 1; ++across)
                    if (!usable(rail, net, column + across, row + down)) return false;
            return true;
        };
        for (bool grew = first != pins.end(); grew;) {
            grew = false;
            ++stamp;
            std::deque<std::size_t> open;
            for (std::size_t at = 0; at < cells; ++at)
                if (owner[at] == rail) {
                    seen[at] = stamp;
                    open.push_back(at);
                }
            while (!open.empty() && !grew) {
                const std::size_t at = open.front();
                open.pop_front();
                for (std::size_t side = 0; side < side_x.size() && !grew; ++side) {
                    const std::int64_t column = grid.column_of(at) + side_x[side], row = grid.row_of(at) + side_y[side];
                    if (!usable(rail, net, column, row)) continue;
                    const std::size_t next = grid.index(column, row);
                    const bool arrives = wanted[next] == rail && owner[next] != rail;
                    if (seen[next] == stamp || (!arrives && !roomy(column, row))) continue;
                    seen[next] = stamp;
                    came[next] = at;
                    if (arrives) {
                        std::vector<std::size_t> path;
                        for (std::size_t step = next; owner[step] != rail; step = came[step]) path.push_back(step);
                        for (const std::size_t step : path) owner[step] = rail;
                        for (const std::size_t step : path)
                            for (std::int64_t down = -1; down <= 1; ++down)
                                for (std::int64_t across = -1; across <= 1; ++across)
                                    if (usable(rail, net, grid.column_of(step) + across, grid.row_of(step) + down))
                                        owner[grid.index(grid.column_of(step) + across, grid.row_of(step) + down)] = rail;
                        grew = true;
                    } else {
                        open.push_back(next);
                    }
                }
            }
        }
        for (const Pin& pin : pins) {
            if (pin.seated && owner[pin.cell] == rail) ++report.joined;
            else report.stranded.push_back(pin.owner);
        }
        for (const Pin& pin : pins)
            if (pin.seated && owner[pin.cell] != rail) wanted[pin.cell] = unowned;
        plan.rails.push_back(std::move(report));
    }
    std::deque<std::size_t> open;
    for (std::size_t slot = 0; slot < rails.size(); ++slot)
        for (std::size_t at = 0; at < cells; ++at)
            if (owner[at] == static_cast<int>(slot)) open.push_back(at);
    while (!open.empty()) {
        const std::size_t at = open.front();
        open.pop_front();
        const int rail = owner[at];
        for (std::size_t side = 0; side < side_x.size(); ++side) {
            const std::int64_t column = grid.column_of(at) + side_x[side], row = grid.row_of(at) + side_y[side];
            if (!grid.inside(column, row) || owner[grid.index(column, row)] != unowned || !usable(rail, rails[static_cast<std::size_t>(rail)], column, row)) continue;
            owner[grid.index(column, row)] = rail;
            open.push_back(grid.index(column, row));
        }
    }
    std::vector<int> part(cells, unowned);
    struct Piece {
        int rail = 0;
        std::size_t count = 0;
    };
    std::vector<Piece> pieces;
    for (std::size_t seed = 0; seed < cells; ++seed) {
        if (owner[seed] == unowned || part[seed] != unowned) continue;
        const int id = static_cast<int>(pieces.size());
        pieces.push_back({owner[seed], 0});
        std::deque<std::size_t> flood{seed};
        part[seed] = id;
        while (!flood.empty()) {
            const std::size_t at = flood.front();
            flood.pop_front();
            ++pieces.back().count;
            for (std::size_t side = 0; side < side_x.size(); ++side) {
                const std::int64_t column = grid.column_of(at) + side_x[side], row = grid.row_of(at) + side_y[side];
                if (!grid.inside(column, row)) continue;
                const std::size_t next = grid.index(column, row);
                if (owner[next] != owner[seed] || part[next] != unowned) continue;
                part[next] = id;
                flood.push_back(next);
            }
        }
    }
    std::vector<std::size_t> order(pieces.size());
    for (std::size_t index = 0; index < order.size(); ++index) order[index] = index;
    std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return pieces[a].count > pieces[b].count; });
    for (std::size_t rank = 0; rank < order.size(); ++rank) {
        const Piece& piece = pieces[order[rank]];
        Region region{rails[static_cast<std::size_t>(piece.rail)], outline_of(grid, part, static_cast<int>(order[rank])), static_cast<int>(rank) + 1};
        if (region.outline.empty()) continue;
        RailReport& report = plan.rails[static_cast<std::size_t>(piece.rail)];
        ++report.regions;
        report.area += static_cast<double>(piece.count) * static_cast<double>(cell) * static_cast<double>(cell);
        plan.regions.push_back(std::move(region));
    }
    return plan;
}

std::string PowerPlan::summary(const Board& board) const {
    std::ostringstream out;
    out << std::fixed << std::setprecision(1);
    const double square = layout::constants::nano_scale.value * layout::constants::nano_scale.value;
    double covered = 0;
    for (const RailReport& rail : rails) covered += rail.area;
    const double whole = static_cast<double>(board.outline.x1 - board.outline.x0) * static_cast<double>(board.outline.y1 - board.outline.y0);
    out << "POWER LAYER " << board.rules.layers[layer].name << ": " << rails.size() << " rails in " << regions.size() << " regions over " << covered / square << " mm2 ("
        << (whole > 0 ? covered / whole * 100 : 0) << "% of the board)\n";
    for (const RailReport& rail : rails) {
        out << "  " << board.nets[static_cast<std::size_t>(rail.net)].name << ": " << rail.area / square << " mm2 in " << rail.regions << " regions, " << rail.joined << " of " << rail.pins
            << " pins over its copper";
        if (!rail.stranded.empty()) {
            out << "; left for tracks:";
            for (const std::string& name : rail.stranded) out << " " << name;
        }
        out << "\n";
    }
    return out.str();
}

}
