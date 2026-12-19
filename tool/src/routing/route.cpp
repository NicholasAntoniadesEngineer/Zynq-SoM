#include "schgen/occupancy.hpp"
#include "schgen/route.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <queue>
#include <stdexcept>

namespace schgen {
namespace {

constexpr NamedConstant route_key_shift{
    "route_key_shift", 32, "bits", "definition",
    "bit shift packing two 32-bit cell coordinates into a 64-bit hash key"};
constexpr NamedConstant route_round_digits{
    "route_round_digits", 3, "digits", "definition",
    "decimal places used when converting integer grid cells to millimetre coordinates"};
constexpr NamedConstant route_cardinal_dirs{
    "route_cardinal_dirs", 4, "directions", "definition",
    "four orthogonal cardinal steps on the schematic routing grid"};
constexpr NamedConstant text_clearance_penalty{
    "text_clearance_penalty", 50, "cells", "policy",
    "extra path cost charged per grid edge entering a text or rail clearance halo in the soft-clearance fallback tier"};
[[maybe_unused]] constexpr std::array route_internal_registry{
    route_key_shift,
    route_round_digits,
    route_cardinal_dirs,
    text_clearance_penalty};

constexpr std::size_t kCardinalDirs =
    static_cast<std::size_t>(route_cardinal_dirs.value);

std::vector<RoutePoint> compress_chain(const std::vector<RouteCell>& chain,
                                       double grid_mm) {
    std::vector<RoutePoint> pts;
    pts.reserve(chain.size());
    for (const RouteCell& c : chain) {
        pts.push_back(route_point_of(c.first, c.second, grid_mm));
    }
    std::vector<RoutePoint> way{pts.front()};
    for (std::size_t i = 1; i + 1 < pts.size(); ++i) {
        const auto [x0, y0] = pts[i - 1];
        const auto [x1, y1] = pts[i];
        const auto [x2, y2] = pts[i + 1];
        if (!((x0 == x1 && x1 == x2) || (y0 == y1 && y1 == y2))) {
            way.push_back(pts[i]);
        }
    }
    way.push_back(pts.back());
    return way;
}

struct SearchWindow {
    int i0 = 0;
    int i1 = 0;
    int j0 = 0;
    int j1 = 0;
    int w = 0;
    int h = 0;
    std::vector<RouteCell> starts;
    std::vector<RouteCell> goals;
};

SearchWindow build_search_window(const RouteGrid& grid,
                                 const std::vector<RoutePoint>& comp_a,
                                 const std::vector<RoutePoint>& comp_b,
                                 double grid_mm) {
    SearchWindow win;
    win.starts.reserve(comp_a.size());
    win.goals.reserve(comp_b.size());
    bool any = false;
    auto absorb = [&](int i, int j) {
        if (!any) {
            win.i0 = win.i1 = i;
            win.j0 = win.j1 = j;
            any = true;
            return;
        }
        win.i0 = std::min(win.i0, i);
        win.i1 = std::max(win.i1, i);
        win.j0 = std::min(win.j0, j);
        win.j1 = std::max(win.j1, j);
    };
    if (const auto b = grid.bounds()) {
        absorb(b->min_i, b->min_j);
        absorb(b->max_i, b->max_j);
    }
    for (const RoutePoint& p : comp_a) {
        const RouteCell c = route_cell_of(p.first, p.second, grid_mm);
        win.starts.push_back(c);
        absorb(c.first, c.second);
    }
    for (const RoutePoint& p : comp_b) {
        const RouteCell c = route_cell_of(p.first, p.second, grid_mm);
        win.goals.push_back(c);
        absorb(c.first, c.second);
    }
    if (!any) {
        throw std::runtime_error("route: bfs join has no occupied cells");
    }
    const int margin = static_cast<int>(route_grid_constants::schematic_join_margin.value);
    win.i0 -= margin;
    win.i1 += margin;
    win.j0 -= margin;
    win.j1 += margin;
    const std::int64_t w64 = static_cast<std::int64_t>(win.i1) - win.i0 + 1;
    const std::int64_t h64 = static_cast<std::int64_t>(win.j1) - win.j0 + 1;
    const std::int64_t max_states =
        static_cast<std::int64_t>(std::numeric_limits<std::int32_t>::max())
        / static_cast<std::int64_t>(kCardinalDirs);
    if (w64 <= 0 || h64 <= 0 || w64 > max_states / h64) {
        throw std::runtime_error("route: join window exceeds native grid range");
    }
    win.w = static_cast<int>(w64);
    win.h = static_cast<int>(h64);
    return win;
}

struct DijkstraNode {
    int f = 0;
    int g = 0;
    std::int32_t state = 0;
    bool operator>(const DijkstraNode& o) const {
        if (f != o.f) return f > o.f;
        if (g != o.g) return g < o.g;
        return state > o.state;
    }
};

enum class ClearMode : std::uint8_t { strict, soft, hard_only };

enum class EdgeState : std::uint8_t { unknown, open, clear_or_hard, soft_clear, hard };

struct WindowCache {
    std::vector<std::int8_t> free_cache;
    std::vector<std::int8_t> foreign_cache;
    std::vector<EdgeState> edge_blocked;
};

int query_edge_cost(const RouteGrid& grid, const std::string& net, double grid_mm,
                    ClearMode mode, int soft_penalty, WindowCache& cache,
                    std::int32_t cidx, std::int32_t nidx, std::size_t di,
                    RouteCell c, RouteCell n) {
    std::size_t slot = 0;
    if (di == 0) {
        slot = static_cast<std::size_t>(cidx) * 2;
    } else if (di == 1) {
        slot = static_cast<std::size_t>(nidx) * 2;
    } else if (di == 2) {
        slot = static_cast<std::size_t>(cidx) * 2 + 1;
    } else {
        slot = static_cast<std::size_t>(nidx) * 2 + 1;
    }
    EdgeState& st = cache.edge_blocked[slot];
    if (mode == ClearMode::strict) {
        if (st == EdgeState::unknown) {
            st = grid.crosses_box_clear(c, n, grid_mm, net)
                ? EdgeState::clear_or_hard
                : EdgeState::open;
        }
        return st == EdgeState::open ? 0 : -1;
    }
    if (mode == ClearMode::soft) {
        if (st == EdgeState::unknown) {
            st = grid.crosses_box_clear(c, n, grid_mm, net)
                ? EdgeState::clear_or_hard
                : EdgeState::open;
        }
        if (st == EdgeState::clear_or_hard) {
            st = grid.crosses_box(c, n, grid_mm)
                ? EdgeState::hard
                : EdgeState::soft_clear;
        }
        if (st == EdgeState::hard) {
            return -1;
        }
        return st == EdgeState::soft_clear ? soft_penalty : 0;
    }
    if (st == EdgeState::unknown || st == EdgeState::clear_or_hard) {
        st = grid.crosses_box(c, n, grid_mm)
            ? EdgeState::hard
            : EdgeState::soft_clear;
    }
    return st == EdgeState::hard ? -1 : 0;
}

std::optional<std::vector<RoutePoint>> run_dijkstra(
    const RouteGrid& grid, const std::string& net, const SearchWindow& win,
    double grid_mm, int bend_penalty, int proximity_penalty,
    ClearMode mode, int soft_penalty, WindowCache& cache) {
    if (win.starts.empty() || win.goals.empty()) {
        return std::nullopt;
    }
    const std::size_t cells =
        static_cast<std::size_t>(win.w) * static_cast<std::size_t>(win.h);
    const std::size_t states = cells * kCardinalDirs;
    const int inf = std::numeric_limits<int>::max();
    const std::int32_t start_sentinel = std::numeric_limits<std::int32_t>::min();

    if (cache.free_cache.empty()) {
        cache.free_cache.assign(cells, -1);
    }
    if (cache.edge_blocked.empty()) {
        cache.edge_blocked.assign(cells * 2, EdgeState::unknown);
    }
    if (proximity_penalty > 0 && cache.foreign_cache.empty()) {
        cache.foreign_cache.assign(cells, -1);
    }

    std::vector<std::uint8_t> is_goal(cells, 0);
    int g_min_i = win.goals.front().first;
    int g_max_i = win.goals.front().first;
    int g_min_j = win.goals.front().second;
    int g_max_j = win.goals.front().second;
    auto cell_index = [&](int i, int j) -> std::int32_t {
        return (i - win.i0) * win.h + (j - win.j0);
    };
    for (const RouteCell& c : win.goals) {
        is_goal[static_cast<std::size_t>(cell_index(c.first, c.second))] = 1;
        g_min_i = std::min(g_min_i, c.first);
        g_max_i = std::max(g_max_i, c.first);
        g_min_j = std::min(g_min_j, c.second);
        g_max_j = std::max(g_max_j, c.second);
    }
    auto heuristic = [&](int i, int j) -> int {
        const int dx = i < g_min_i ? (g_min_i - i) : (i > g_max_i ? (i - g_max_i) : 0);
        const int dy = j < g_min_j ? (g_min_j - j) : (j > g_max_j ? (j - g_max_j) : 0);
        return dx + dy;
    };

    const RouteCell dirs[kCardinalDirs] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
    const std::int32_t cell_step[kCardinalDirs] = {win.h, -win.h, 1, -1};

    std::vector<int> dist(states, inf);
    std::vector<std::int32_t> parent(states, -1);
    std::vector<std::uint8_t> start_seeded(cells, 0);
    std::vector<std::uint8_t> start_biased(cells, 0);
    std::priority_queue<DijkstraNode, std::vector<DijkstraNode>,
                        std::greater<DijkstraNode>>
        pq;
    const std::int32_t dirs_i32 = static_cast<std::int32_t>(kCardinalDirs);
    const std::string empty_net;
    for (const RouteCell& c : win.starts) {
        const std::int32_t ci = cell_index(c.first, c.second);
        if (start_seeded[static_cast<std::size_t>(ci)] != 0) {
            continue;
        }
        start_seeded[static_cast<std::size_t>(ci)] = 1;
        const std::int32_t base = ci * dirs_i32;
        for (std::size_t d = 0; d < kCardinalDirs; ++d) {
            dist[static_cast<std::size_t>(base + static_cast<std::int32_t>(d))] = 0;
        }
        std::size_t owned_count = 0;
        std::size_t owned_dir = 0;
        if (!net.empty()) {
            for (std::size_t d = 0; d < kCardinalDirs; ++d) {
                const RouteCell nb{c.first + dirs[d].first, c.second + dirs[d].second};
                if (grid.free_or(net, nb) && !grid.free_or(empty_net, nb)) {
                    ++owned_count;
                    owned_dir = d;
                }
            }
        }
        if (owned_count == 1) {
            const std::size_t out_dir = owned_dir ^ static_cast<std::size_t>(1);
            const std::int32_t seed_state = base + static_cast<std::int32_t>(out_dir);
            start_biased[static_cast<std::size_t>(ci)] = 1;
            parent[static_cast<std::size_t>(seed_state)] = start_sentinel;
            pq.push({heuristic(c.first, c.second), 0, seed_state});
        } else {
            parent[static_cast<std::size_t>(base)] = start_sentinel;
            pq.push({heuristic(c.first, c.second), 0, base});
        }
    }

    std::int32_t hit = -1;
    while (!pq.empty()) {
        const DijkstraNode cur = pq.top();
        pq.pop();
        if (cur.g > dist[static_cast<std::size_t>(cur.state)]) {
            continue;
        }
        const std::int32_t cidx = cur.state / dirs_i32;
        const std::size_t cdir = static_cast<std::size_t>(cur.state % dirs_i32);
        if (is_goal[static_cast<std::size_t>(cidx)] != 0) {
            hit = cur.state;
            break;
        }
        const int ci = win.i0 + cidx / win.h;
        const int cj = win.j0 + cidx % win.h;
        const RouteCell c{ci, cj};
        const bool at_start =
            parent[static_cast<std::size_t>(cur.state)] == start_sentinel;
        const bool free_turn =
            at_start && start_biased[static_cast<std::size_t>(cidx)] == 0;
        for (std::size_t di = 0; di < kCardinalDirs; ++di) {
            const int ni = ci + dirs[di].first;
            const int nj = cj + dirs[di].second;
            if (ni < win.i0 || ni > win.i1 || nj < win.j0 || nj > win.j1) {
                continue;
            }
            const std::int32_t nidx = cidx + cell_step[di];
            const RouteCell n{ni, nj};
            std::int8_t& free_entry = cache.free_cache[static_cast<std::size_t>(nidx)];
            if (free_entry == -1) {
                free_entry = grid.free_or(net, n) ? 1 : 0;
            }
            if (free_entry == 0) {
                continue;
            }
            const int edge_cost = query_edge_cost(
                grid, net, grid_mm, mode, soft_penalty, cache, cidx, nidx, di, c, n);
            if (edge_cost < 0) {
                continue;
            }
            int step_cost = 1 + edge_cost;
            if (!free_turn && di != cdir) {
                step_cost += bend_penalty;
            }
            if (proximity_penalty > 0
                && is_goal[static_cast<std::size_t>(nidx)] == 0) {
                std::int8_t& cached = cache.foreign_cache[static_cast<std::size_t>(nidx)];
                if (cached == -1) {
                    cached = grid.has_foreign_neighbor(net, n) ? 1 : 0;
                }
                if (cached != 0) {
                    step_cost += proximity_penalty;
                }
            }
            if (cur.g > inf - step_cost) {
                continue;
            }
            const int ng = cur.g + step_cost;
            const std::int32_t nst =
                nidx * dirs_i32 + static_cast<std::int32_t>(di);
            if (ng < dist[static_cast<std::size_t>(nst)]) {
                dist[static_cast<std::size_t>(nst)] = ng;
                parent[static_cast<std::size_t>(nst)] = cur.state;
                pq.push({ng + heuristic(ni, nj), ng, nst});
            }
        }
    }
    if (hit == -1) {
        return std::nullopt;
    }
    std::vector<RouteCell> chain;
    std::int32_t st = hit;
    while (true) {
        const std::int32_t cidx = st / dirs_i32;
        chain.emplace_back(win.i0 + cidx / win.h, win.j0 + cidx % win.h);
        const std::int32_t p = parent[static_cast<std::size_t>(st)];
        if (p == start_sentinel) {
            break;
        }
        st = p;
    }
    std::reverse(chain.begin(), chain.end());
    return compress_chain(chain, grid_mm);
}

}

bool route_snap_ok(double value, double grid) {
    return std::abs(value / grid - std::round(value / grid))
        < route_grid_constants::schematic_snap_tol.value;
}

RouteCell route_cell_of(double x, double y, double grid) {
    if (!(route_snap_ok(x, grid) && route_snap_ok(y, grid))) {
        throw std::runtime_error("route: point is off the schematic grid");
    }
    return {static_cast<int>(std::lround(x / grid)),
            static_cast<int>(std::lround(y / grid))};
}

RoutePoint route_point_of(int i, int j, double grid) {
    const int digits = static_cast<int>(route_round_digits.value);
    return {py_round(static_cast<double>(i) * grid, digits),
            py_round(static_cast<double>(j) * grid, digits)};
}

std::vector<RouteCell> route_cells_between(RoutePoint a, RoutePoint b,
                                           double grid) {
    const RouteCell ca = route_cell_of(a.first, a.second, grid);
    const RouteCell cb = route_cell_of(b.first, b.second, grid);
    if (ca.first != cb.first && ca.second != cb.second) {
        throw std::runtime_error("route: segment is not orthogonal");
    }
    std::vector<RouteCell> out;
    if (ca.first == cb.first) {
        const int lo = std::min(ca.second, cb.second);
        const int hi = std::max(ca.second, cb.second);
        out.reserve(static_cast<std::size_t>(hi - lo + 1));
        for (int j = lo; j <= hi; ++j) {
            out.emplace_back(ca.first, j);
        }
        return out;
    }
    const int lo = std::min(ca.first, cb.first);
    const int hi = std::max(ca.first, cb.first);
    out.reserve(static_cast<std::size_t>(hi - lo + 1));
    for (int i = lo; i <= hi; ++i) {
        out.emplace_back(i, ca.second);
    }
    return out;
}

std::uint64_t RouteGrid::pack(int i, int j) {
    const auto shift = static_cast<unsigned>(route_key_shift.value);
    return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(i)) << shift)
        ^ static_cast<std::uint32_t>(j);
}

void RouteGrid::note_cell(int i, int j) {
    if (!has_bounds_) {
        min_i_ = max_i_ = i;
        min_j_ = max_j_ = j;
        has_bounds_ = true;
        return;
    }
    min_i_ = std::min(min_i_, i);
    max_i_ = std::max(max_i_, i);
    min_j_ = std::min(min_j_, j);
    max_j_ = std::max(max_j_, j);
}

void RouteGrid::claim(const std::string& owner,
                      const std::vector<RouteCell>& cells,
                      const std::string& what) {
    for (const RouteCell& c : cells) {
        const auto it = owner_.find(pack(c.first, c.second));
        if (it != owner_.end() && it->second != owner) {
            throw std::runtime_error(
                "route: cell contested: " + it->second + " vs " + owner
                + " (" + what + ")");
        }
    }
    for (const RouteCell& c : cells) {
        owner_[pack(c.first, c.second)] = owner;
        note_cell(c.first, c.second);
    }
}

void RouteGrid::block_box(double x0, double y0, double x1, double y1,
                          double grid) {
    walls_.push_back({x0, y0, x1, y1});
    const double eps = route_grid_constants::schematic_block_eps.value;
    const int i0 = static_cast<int>(x0 / grid) - 1;
    const int i1 = static_cast<int>(x1 / grid) + 2;
    const int j0 = static_cast<int>(y0 / grid) - 1;
    const int j1 = static_cast<int>(y1 / grid) + 2;
    for (int i = i0; i < i1; ++i) {
        for (int j = j0; j < j1; ++j) {
            const double x = static_cast<double>(i) * grid;
            const double y = static_cast<double>(j) * grid;
            if (x0 + eps < x && x < x1 - eps
                && y0 + eps < y && y < y1 - eps) {
                owner_.emplace(pack(i, j), "#blocked");
                note_cell(i, j);
            }
        }
    }
}

void RouteGrid::block_box_clear(double x0, double y0, double x1, double y1,
                                double grid, double clearance,
                                const std::string& exempt_net) {
    clear_walls_.push_back({x0, y0, x1, y1, clearance, exempt_net});
    const int i0 = static_cast<int>(std::floor((x0 - clearance) / grid));
    const int i1 = static_cast<int>(std::ceil((x1 + clearance) / grid));
    const int j0 = static_cast<int>(std::floor((y0 - clearance) / grid));
    const int j1 = static_cast<int>(std::ceil((y1 + clearance) / grid));
    note_cell(i0, j0);
    note_cell(i1, j1);
}

bool RouteGrid::crosses_box(RouteCell from, RouteCell to, double grid) const {
    const double eps = route_grid_constants::schematic_block_eps.value;
    const double xa = static_cast<double>(from.first) * grid;
    const double ya = static_cast<double>(from.second) * grid;
    const double xb = static_cast<double>(to.first) * grid;
    const double yb = static_cast<double>(to.second) * grid;
    const double lo_x = std::min(xa, xb);
    const double hi_x = std::max(xa, xb);
    const double lo_y = std::min(ya, yb);
    const double hi_y = std::max(ya, yb);
    for (const Wall& wall : walls_) {
        const double x0 = wall.x0 + eps;
        const double y0 = wall.y0 + eps;
        const double x1 = wall.x1 - eps;
        const double y1 = wall.y1 - eps;
        if (x0 >= x1 || y0 >= y1) continue;
        if (from.first == to.first) {
            if (x0 < xa && xa < x1 && lo_y < y1 && y0 < hi_y) return true;
        } else if (y0 < ya && ya < y1 && lo_x < x1 && x0 < hi_x) {
            return true;
        }
    }
    return false;
}

bool RouteGrid::crosses_box_clear(RouteCell from, RouteCell to, double grid,
                                  const std::string& net) const {
    if (crosses_box(from, to, grid)) {
        return true;
    }
    const double eps = route_grid_constants::schematic_block_eps.value;
    const double xa = static_cast<double>(from.first) * grid;
    const double ya = static_cast<double>(from.second) * grid;
    const double xb = static_cast<double>(to.first) * grid;
    const double yb = static_cast<double>(to.second) * grid;
    const double lo_x = std::min(xa, xb);
    const double hi_x = std::max(xa, xb);
    const double lo_y = std::min(ya, yb);
    const double hi_y = std::max(ya, yb);
    for (const ClearWall& wall : clear_walls_) {
        if (!wall.exempt_net.empty() && wall.exempt_net == net) {
            continue;
        }
        const double pad = wall.pad + eps;
        if (lo_x - pad < wall.x1 && hi_x + pad > wall.x0
            && lo_y - pad < wall.y1 && hi_y + pad > wall.y0) {
            return true;
        }
    }
    return false;
}

bool RouteGrid::free_or(const std::string& net, RouteCell cell) const {
    const auto it = owner_.find(pack(cell.first, cell.second));
    return it == owner_.end() || it->second == net;
}

bool RouteGrid::has_foreign_neighbor(const std::string& net,
                                     RouteCell cell) const {
    const RouteCell dirs[kCardinalDirs] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
    for (const RouteCell& d : dirs) {
        const auto it = owner_.find(pack(cell.first + d.first, cell.second + d.second));
        if (it != owner_.end() && it->second != net) {
            return true;
        }
    }
    return false;
}

std::optional<RouteGrid::Bounds> RouteGrid::bounds() const {
    if (!has_bounds_) {
        return std::nullopt;
    }
    return Bounds{min_i_, max_i_, min_j_, max_j_};
}

std::vector<RouteCell> RouteGrid::occupied() const {
    const auto shift = static_cast<unsigned>(route_key_shift.value);
    std::vector<RouteCell> out;
    out.reserve(owner_.size());
    for (const auto& [k, _n] : owner_) {
        const int i = static_cast<int>(static_cast<std::uint32_t>(k >> shift));
        const int j = static_cast<int>(static_cast<std::uint32_t>(k));
        out.emplace_back(i, j);
    }
    return out;
}

std::vector<std::tuple<int, int, std::string>> RouteGrid::owners() const {
    const auto shift = static_cast<unsigned>(route_key_shift.value);
    std::vector<std::tuple<int, int, std::string>> out;
    out.reserve(owner_.size());
    for (const auto& [key, owner] : owner_) {
        const auto i = static_cast<int>(static_cast<std::uint32_t>(key >> shift));
        const auto j = static_cast<int>(static_cast<std::uint32_t>(key));
        out.emplace_back(i, j, owner);
    }
    std::sort(out.begin(), out.end());
    return out;
}

std::vector<RoutePoint> route_bfs_join(
    const RouteGrid& grid, const std::string& net,
    const std::vector<RoutePoint>& comp_a,
    const std::vector<RoutePoint>& comp_b, double grid_mm) {
    const SearchWindow win = build_search_window(grid, comp_a, comp_b, grid_mm);
    const std::size_t total =
        static_cast<std::size_t>(win.w) * static_cast<std::size_t>(win.h);
    const std::int32_t start_sentinel = std::numeric_limits<std::int32_t>::min();
    auto cell_index = [&](int i, int j) -> std::int32_t {
        return (i - win.i0) * win.h + (j - win.j0);
    };

    std::vector<std::uint8_t> is_goal(total, 0);
    for (const RouteCell& c : win.goals) {
        is_goal[static_cast<std::size_t>(cell_index(c.first, c.second))] = 1;
    }

    std::vector<std::int32_t> parent(total, -1);
    std::vector<std::int32_t> q;
    q.reserve(win.starts.size());
    for (const RouteCell& c : win.starts) {
        const std::int32_t idx = cell_index(c.first, c.second);
        if (parent[static_cast<std::size_t>(idx)] == -1) {
            parent[static_cast<std::size_t>(idx)] = start_sentinel;
            q.push_back(idx);
        }
    }

    std::int32_t hit = -1;
    bool found = false;
    const RouteCell dirs[kCardinalDirs] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
    const std::int32_t step[kCardinalDirs] = {win.h, -win.h, 1, -1};
    std::size_t head = 0;
    while (head < q.size()) {
        const std::int32_t cur = q[head++];
        if (is_goal[static_cast<std::size_t>(cur)] != 0) {
            hit = cur;
            found = true;
            break;
        }
        const int ci = win.i0 + cur / win.h;
        const int cj = win.j0 + cur % win.h;
        const RouteCell c{ci, cj};
        for (std::size_t di = 0; di < kCardinalDirs; ++di) {
            const int ni = ci + dirs[di].first;
            const int nj = cj + dirs[di].second;
            if (ni < win.i0 || ni > win.i1 || nj < win.j0 || nj > win.j1) {
                continue;
            }
            const std::int32_t nidx = cur + step[di];
            if (parent[static_cast<std::size_t>(nidx)] != -1) {
                continue;
            }
            const RouteCell n{ni, nj};
            if (!grid.free_or(net, n) || grid.crosses_box(c, n, grid_mm)) {
                continue;
            }
            parent[static_cast<std::size_t>(nidx)] = cur;
            q.push_back(nidx);
        }
    }
    if (!found) {
        throw std::runtime_error(
            "route: no free corridor joins its parts — placement must expand");
    }
    std::vector<RouteCell> chain;
    std::int32_t cur = hit;
    while (true) {
        chain.emplace_back(win.i0 + cur / win.h, win.j0 + cur % win.h);
        const std::int32_t p = parent[static_cast<std::size_t>(cur)];
        if (p == start_sentinel) {
            break;
        }
        cur = p;
    }
    std::reverse(chain.begin(), chain.end());
    return compress_chain(chain, grid_mm);
}

std::vector<RoutePoint> route_dijkstra_join(
    const RouteGrid& grid, const std::string& net,
    const std::vector<RoutePoint>& comp_a,
    const std::vector<RoutePoint>& comp_b, double grid_mm,
    const RouteJoinOptions& options) {
    const SearchWindow win = build_search_window(grid, comp_a, comp_b, grid_mm);
    const int bend = std::max(0, options.bend_penalty);
    const int prox = std::max(0, options.proximity_penalty);
    const int soft_penalty = static_cast<int>(text_clearance_penalty.value);
    WindowCache cache;
    if (options.clearance_aware) {
        if (auto path = run_dijkstra(grid, net, win, grid_mm, bend, prox,
                                     ClearMode::strict, soft_penalty, cache)) {
            return std::move(*path);
        }
        if (auto soft = run_dijkstra(grid, net, win, grid_mm, bend, prox,
                                     ClearMode::soft, soft_penalty, cache)) {
            return std::move(*soft);
        }
        if (auto fallback = run_dijkstra(grid, net, win, grid_mm, bend, prox,
                                         ClearMode::hard_only, soft_penalty, cache)) {
            return std::move(*fallback);
        }
    } else if (auto path = run_dijkstra(grid, net, win, grid_mm, bend, prox,
                                        ClearMode::hard_only, soft_penalty, cache)) {
        return std::move(*path);
    }
    throw std::runtime_error(
        "route: no free corridor joins its parts — placement must expand");
}

}
