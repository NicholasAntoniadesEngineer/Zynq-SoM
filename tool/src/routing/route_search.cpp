#include "route_search_internal.hpp"

namespace schgen::route {

namespace search_detail {
thread_local FlatArena flat_arena;
thread_local FlatSpineArena spine_arena;

namespace {

std::pair<std::size_t, std::size_t> congestion_cell_xy(const Box& box, Nm cell, std::size_t columns, std::size_t rows, Point at) {
    return {
        static_cast<std::size_t>(std::clamp<Nm>((at.x - box.x0) / cell, 0, static_cast<Nm>(columns) - 1)),
        static_cast<std::size_t>(std::clamp<Nm>((at.y - box.y0) / cell, 0, static_cast<Nm>(rows) - 1))
    };
}

bool via_hits_goal_set(const World& world, const Item& item, const std::vector<std::size_t>& set) {
    if (item.kind != ItemKind::via) return false;
    const Shape center = disc(item.shape.core[0], 0);
    return std::any_of(set.begin(), set.end(), [&](std::size_t id) {
        const Item& other = world.item(id);
        return other.first <= item.last && item.first <= other.last && touching(center, other.shape);
    });
}

void trim_path_at_goal_via(const World& world, const SearchSetup& setup, int net, Path& path, const std::vector<std::size_t>& goals) {
    if (path.items.size() <= 1 || !setup.sense.empty()) return;
    const Board& board = world.board();
    const Net& net_entry = board.nets[static_cast<std::size_t>(net)];
    const NetClass& entry = board.rules.classes[net_entry.net_class];
    const bool bulk_gang = !setup.allow_single_bulk_via && net_entry.bulk &&
                           (setup.amps >= constants::power_redundant_via_amps.value || setup.min_track >= static_cast<Nm>(constants::bulk_rail_min_track.value));
    if (bulk_gang || (setup.amps > 0 && vias_for(setup.amps, board.rules.vias[entry.via].drill) > 1)) return;
    std::vector<Item>& items = path.items;
    std::size_t first_goal = items.size();
    for (std::size_t i = 0; i + 1 < items.size(); ++i) {
        if (via_hits_goal_set(world, items[i], goals)) {
            first_goal = i;
            break;
        }
    }
    if (first_goal + 1 >= items.size()) return;
    items.resize(first_goal + 1);
    path.length = 0;
    path.vias = 0;
    path.least_width = 0;
    for (const Item& item : items) {
        if (item.kind == ItemKind::via) {
            ++path.vias;
        } else if (item.kind == ItemKind::track) {
            path.length += length_of(item.shape.core[0], item.shape.core[1]);
            path.least_width = path.least_width == 0 ? 2 * item.shape.radius : std::min(path.least_width, 2 * item.shape.radius);
        }
    }
}

void finish_spot_path(const World& world, const SearchSetup& active, int net, Path& path,
                      const std::vector<std::size_t>& sources, Point goal) {
    snap_path_end(world, active, net, path, true, sources);
    snap_end_to_point(world, active, path, false, goal);
    widen_necked_path(world, active, net, path);
}

}

}

CongestionMap::CongestionMap(const Board& board, Nm pitch)
    : box(board.outline), cell(std::max<Nm>(1, pitch)), layers(board.rules.layers.size()) {
    columns = std::max<std::size_t>(1, static_cast<std::size_t>((box.x1 - box.x0 + cell - 1) / cell));
    rows = std::max<std::size_t>(1, static_cast<std::size_t>((box.y1 - box.y0 + cell - 1) / cell));
    track.assign(layers * rows * columns, 0);
    via.assign(rows * columns, 0);
}

float CongestionMap::track_at(std::size_t layer, Point at) const {
    if (columns == 0 || rows == 0 || layer >= layers) return 0;
    const auto [gx, gy] = search_detail::congestion_cell_xy(box, cell, columns, rows, at);
    return track[(layer * rows + gy) * columns + gx];
}

float CongestionMap::via_at(Point at) const {
    if (columns == 0 || rows == 0) return 0;
    const auto [gx, gy] = search_detail::congestion_cell_xy(box, cell, columns, rows, at);
    return via[gy * columns + gx];
}

void CongestionMap::bump_item(const Item& item, float delta, float cap) {
    if (columns == 0 || rows == 0 || delta <= 0) return;
    if (item.kind == ItemKind::via) {
        const auto [gx, gy] = search_detail::congestion_cell_xy(box, cell, columns, rows, item.shape.core[0]);
        float& v = via[gy * columns + gx];
        v = std::min(cap, v + delta);
        for (std::size_t layer = item.first; layer <= item.last && layer < layers; ++layer) {
            float& t = track[(layer * rows + gy) * columns + gx];
            t = std::min(cap, t + delta);
        }
        return;
    }
    if (item.kind != ItemKind::track || item.first >= layers || item.shape.count == 0) return;
    const Point a = item.shape.core[0], b = item.shape.count > 1 ? item.shape.core[1] : a;
    const std::int64_t steps = std::max<std::int64_t>(1, static_cast<std::int64_t>(length_of(a, b) / static_cast<double>(std::max<Nm>(1, cell / 2))) + 1);
    std::size_t prev_gx = columns, prev_gy = rows;
    for (std::int64_t step = 0; step <= steps; ++step) {
        const Point at{a.x + (b.x - a.x) * step / steps, a.y + (b.y - a.y) * step / steps};
        const auto [gx, gy] = search_detail::congestion_cell_xy(box, cell, columns, rows, at);
        if (gx == prev_gx && gy == prev_gy) continue;
        prev_gx = gx;
        prev_gy = gy;
        float& t = track[(item.first * rows + gy) * columns + gx];
        t = std::min(cap, t + delta);
    }
}

SearchResult find_path_to(const World& world, const SearchSetup& setup, int net, const std::vector<std::size_t>& sources, Point goal, std::size_t layer) {
    if (sources.empty()) throw RouteError("route: a path needs a source");
    const std::pair<Point, std::size_t> spot{goal, layer};
    SearchSetup active = setup;
    SearchResult exact = search_detail::search_path(world, active, net, sources, {}, false, &spot);
    const Nm fine = static_cast<Nm>(constants::spot_pitch.value);
    const auto try_fine_spot = [&](Nm pitch) {
        if (exact.path || exact.exhausted || active.pitch <= pitch || pitch <= 0) return;
        SearchSetup fine_setup = active;
        fine_setup.pitch = pitch;
        fine_setup.margin = std::min(fine_setup.margin, static_cast<Nm>(constants::search_margin.value));
        fine_setup.budget = std::min(fine_setup.budget, static_cast<std::size_t>(constants::probe_budget.value));
        fine_setup.margin_rounds = 1;
        SearchResult retry = search_detail::search_path(world, fine_setup, net, sources, {}, false, &spot);
        retry.opened += exact.opened;
        search_detail::carry_pour_blockers(setup, exact, retry);
        exact = std::move(retry);
        if (exact.path) active = fine_setup;
    };
    try_fine_spot(fine);
    try_fine_spot(fine >> 1);
    if (!exact.path) return exact;
    if (search_detail::sound_path(world, active, *exact.path)) {
        search_detail::finish_spot_path(world, active, net, *exact.path, sources, goal);
        return exact;
    }
    SearchResult guarded = search_detail::search_path(world, active, net, sources, {}, true, &spot);
    guarded.opened += exact.opened;
    if (guarded.path) search_detail::finish_spot_path(world, active, net, *guarded.path, sources, goal);
    return guarded;
}

SearchResult find_path(const World& world, const SearchSetup& setup, int net, const std::vector<std::size_t>& sources, const std::vector<std::size_t>& goals) {
    if (sources.empty() || goals.empty()) throw RouteError("route: a path needs a source and a goal");
    SearchResult found = search_detail::checked_search(world, setup, net, sources, goals);
    if (!found.path) return found;
    search_detail::trim_path_at_goal_via(world, setup, net, *found.path, goals);
    const SearchSetup snap_setup = search_detail::pitched_setup(world, setup, net);
    search_detail::snap_path_end(world, snap_setup, net, *found.path, true, sources);
    search_detail::snap_path_end(world, snap_setup, net, *found.path, false, goals);
    if (setup.soft_from == 0 || found.crossed.empty()) search_detail::widen_necked_path(world, snap_setup, net, *found.path);
    return found;
}

}
