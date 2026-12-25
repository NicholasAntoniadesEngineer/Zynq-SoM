#include "route_power_plan_internal.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <optional>
#include <utility>
#include <vector>

namespace schgen::route::power_detail {
namespace {

using GridVertex = std::pair<std::int64_t, std::int64_t>;

std::multimap<GridVertex, GridVertex> collect_boundary_edges(const Grid& grid, const std::vector<int>& part, int wanted,
                                                             std::int64_t r0, std::int64_t r1, std::int64_t c0, std::int64_t c1) {
    std::multimap<GridVertex, GridVertex> edges;
    const auto same = [&](std::int64_t column, std::int64_t row) { return grid.inside(column, row) && part[grid.index(column, row)] == wanted; };
    const std::int64_t row_start = std::max<std::int64_t>(0, r0);
    const std::int64_t row_end = r1 < 0 ? grid.rows - 1 : std::min(grid.rows - 1, r1);
    const std::int64_t col_start = std::max<std::int64_t>(0, c0);
    const std::int64_t col_end = c1 < 0 ? grid.columns - 1 : std::min(grid.columns - 1, c1);
    for (std::int64_t row = row_start; row <= row_end; ++row)
        for (std::int64_t column = col_start; column <= col_end; ++column) {
            if (!same(column, row)) continue;
            if (!same(column, row - 1)) edges.emplace(GridVertex{column, row}, GridVertex{column + 1, row});
            if (!same(column + 1, row)) edges.emplace(GridVertex{column + 1, row}, GridVertex{column + 1, row + 1});
            if (!same(column, row + 1)) edges.emplace(GridVertex{column + 1, row + 1}, GridVertex{column, row + 1});
            if (!same(column - 1, row)) edges.emplace(GridVertex{column, row + 1}, GridVertex{column, row});
        }
    return edges;
}

std::vector<GridVertex> trace_largest_loop(std::multimap<GridVertex, GridVertex>& edges) {
    std::vector<GridVertex> best;
    __int128 best_area = 0;
    while (!edges.empty()) {
        std::vector<GridVertex> loop;
        GridVertex from = edges.begin()->first, to = edges.begin()->second;
        const GridVertex start = from;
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
    return best;
}

std::vector<Point> simplify_grid_outline(const Grid& grid, const std::vector<GridVertex>& loop) {
    std::vector<Point> outline;
    for (std::size_t index = 0; index < loop.size(); ++index) {
        const GridVertex& before = loop[(index + loop.size() - 1) % loop.size()];
        const GridVertex& here = loop[index];
        const GridVertex& after = loop[(index + 1) % loop.size()];
        if ((here.first - before.first) * (after.second - here.second) == (here.second - before.second) * (after.first - here.first)) continue;
        outline.push_back(grid.corner(here.first, here.second));
    }
    return outline;
}

}

Point centre_of(const Item& item) {
    const Box bound = item.shape.bound();
    return {(bound.x0 + bound.x1) / 2, (bound.y0 + bound.y1) / 2};
}

Nm apart_from(Point at, const Box& box) {
    const double across = static_cast<double>(std::max<Nm>({0, box.x0 - at.x, at.x - box.x1})), down = static_cast<double>(std::max<Nm>({0, box.y0 - at.y, at.y - box.y1}));
    return static_cast<Nm>(std::llround(std::sqrt(across * across + down * down)));
}

Nm spacing(Point one, Point two) {
    const double across = static_cast<double>(one.x - two.x), down = static_cast<double>(one.y - two.y);
    return static_cast<Nm>(std::llround(std::sqrt(across * across + down * down)));
}

bool inside_outline(const std::vector<Point>& outline, Point at) {
    bool inside = false;
    for (std::size_t index = 0, last = outline.size() - 1; index < outline.size(); last = index++) {
        const Point a = outline[index], b = outline[last];
        if ((a.y > at.y) == (b.y > at.y)) continue;
        const __int128 cross = static_cast<__int128>(b.x - a.x) * (at.y - a.y) - static_cast<__int128>(at.x - a.x) * (b.y - a.y);
        if ((b.y > a.y) == (cross > 0)) inside = !inside;
    }
    return inside;
}

std::vector<Point> simplify_path(const std::vector<Point>& raw) {
    std::vector<Point> pts;
    for (const Point p : raw)
        if (pts.empty() || pts.back() != p) pts.push_back(p);
    std::vector<Point> out;
    for (const Point p : pts) {
        while (out.size() >= 2) {
            const Point a = out[out.size() - 2], b = out.back();
            const __int128 ax = b.x - a.x, ay = b.y - a.y, bx = p.x - b.x, by = p.y - b.y;
            if (ax * by == ay * bx && ax * bx + ay * by >= 0) out.pop_back();
            else break;
        }
        out.push_back(p);
    }
    if (out.size() == 1) out.push_back(out.front());
    return out;
}

bool within_neck_box(const Box& box, Point at) {
    const Nm reach = static_cast<Nm>(constants::neck_reach.value);
    const Nm across = std::max<Nm>({0, box.x0 - at.x, at.x - box.x1});
    const Nm down = std::max<Nm>({0, box.y0 - at.y, at.y - box.y1});
    return static_cast<double>(across) * static_cast<double>(across) + static_cast<double>(down) * static_cast<double>(down) <=
           static_cast<double>(reach) * static_cast<double>(reach);
}

std::pair<Nm, Nm> octilinear_step(int ux, int uy, Nm pitch) {
    if (ux == 0 || uy == 0) return {static_cast<Nm>(ux) * pitch, static_cast<Nm>(uy) * pitch};
    Nm diag = static_cast<Nm>(std::llround(static_cast<double>(pitch) * constants::diagonal_share.value));
    while (2 * static_cast<__int128>(diag) * diag < static_cast<__int128>(pitch) * pitch) ++diag;
    return {static_cast<Nm>(ux) * diag, static_cast<Nm>(uy) * diag};
}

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

std::vector<Point> outline_of(const Grid& grid, const std::vector<int>& part, int wanted, std::int64_t r0, std::int64_t r1, std::int64_t c0, std::int64_t c1) {
    std::multimap<GridVertex, GridVertex> edges = collect_boundary_edges(grid, part, wanted, r0, r1, c0, c1);
    const std::vector<GridVertex> best = trace_largest_loop(edges);
    return simplify_grid_outline(grid, best);
}

bool lands(const World& world, const std::map<int, std::vector<Box>>& surface_pads, const PlanRules& rules, int net, Point at, bool require_dam, Nm vip_inset) {
    const auto own = surface_pads.find(net);
    if (!rules.pad_vias && own != surface_pads.end())
        for (const Box& box : own->second)
            if (at.x >= box.x0 && at.x <= box.x1 && at.y >= box.y0 && at.y <= box.y1) return false;
    const Item probe = via(world.board(), net, at);
    return within(probe.shape, world.board().outline, world.board().rules.edge_clearance) && world.conflicts(probe).empty() &&
           (!require_dam || world.has_pad_mask_dam(probe, static_cast<Nm>(constants::pad_mask_dam.value), vip_inset));
}

LayerSurvey build_layer_survey(const World& world, std::size_t layer, Nm cell, Nm clearance) {
    const Board& board = world.board();
    const Box limit = plan_limit(board);
    const Grid grid{{limit.x0, limit.y0}, cell, (limit.x1 - limit.x0) / cell, (limit.y1 - limit.y0) / cell};
    LayerSurvey out;
    out.origin = grid.origin;
    out.cell = grid.cell;
    out.columns = grid.columns;
    out.rows = grid.rows;
    out.clearance = clearance;
    if (grid.columns <= 0 || grid.rows <= 0) return out;
    const std::size_t cells = static_cast<std::size_t>(grid.columns * grid.rows);
    out.shut.assign(cells, 0);
    out.foreign.assign(cells, {});
    std::vector<std::size_t> scratch;
    for (std::int64_t row = 0; row < grid.rows; ++row)
        for (std::int64_t column = 0; column < grid.columns; ++column) {
            const std::size_t at = grid.index(column, row);
            const Point centre = grid.centre(column, row);
            for (const Box& box : board.rules.layers[layer].voids)
                if (centre.x >= box.x0 - cell && centre.x <= box.x1 + cell && centre.y >= box.y0 - cell && centre.y <= box.y1 + cell) out.shut[at] = 1;
            world.conflicts_into(Item{ItemKind::track, no_net, layer, layer, disc(centre, cell / 2), 0, {}, clearance}, scratch);
            for (const std::size_t id : scratch) {
                const int net = world.item(id).net;
                if (net == no_net) out.shut[at] = 1;
                else if (std::find(out.foreign[at].begin(), out.foreign[at].end(), net) == out.foreign[at].end()) out.foreign[at].push_back(net);
            }
        }
    return out;
}

Nm coarse_floor(Nm value, Nm origin, Nm step) {
    const Nm offset = value - origin;
    return offset >= 0 ? offset / step : -((-offset + step - 1) / step);
}

bool same_drop(const PinDrop& one, const PinDrop& two) {
    return one.net == two.net && one.pin == two.pin && one.face == two.face && one.from == two.from && one.width == two.width && one.vias == two.vias && one.path == two.path &&
           one.widths == two.widths && one.pad_face == two.pad_face && one.pad_stubs == two.pad_stubs && one.pad_stub_width == two.pad_stub_width;
}

}
