#pragma once

#include "schgen/named_constant.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace schgen {

namespace route_grid_constants {
inline constexpr NamedConstant schematic_join_margin{
    "schematic_join_margin", 12, "cells", "policy",
    "grid cell margin expanded around occupied cells when bounding schematic wire join searches"};
inline constexpr NamedConstant schematic_bend_penalty{
    "schematic_bend_penalty", 8, "cells", "policy",
    "extra path cost charged per 90-degree turn during schematic wire routing to prefer straight runs"};
inline constexpr NamedConstant schematic_proximity_penalty{
    "schematic_proximity_penalty", 2, "cells", "policy",
    "extra path cost charged per cell adjacent to a foreign net or blocked box to keep wires spaced"};
inline constexpr NamedConstant schematic_wire_clearance{
    "schematic_wire_clearance", 0.127, "mm", "definition",
    "schematic wire half-width clearance against text boxes and foreign rail bodies matching visual validation"};
inline constexpr NamedConstant schematic_snap_tol{
    "schematic_snap_tol", 1e-3, "grid", "policy",
    "fractional grid tolerance accepted when snapping floating coordinates onto the schematic routing grid"};
inline constexpr NamedConstant schematic_block_eps{
    "schematic_block_eps", 1e-6, "mm", "policy",
    "interior epsilon used when testing whether a grid cell or segment crosses inside a blocking box"};
inline constexpr std::array route_registry{
    schematic_join_margin,
    schematic_bend_penalty,
    schematic_proximity_penalty,
    schematic_wire_clearance,
    schematic_snap_tol,
    schematic_block_eps};
}

using RouteCell = std::pair<int, int>;
using RoutePoint = std::pair<double, double>;

struct ClearWall {
    double x0 = 0.0;
    double y0 = 0.0;
    double x1 = 0.0;
    double y1 = 0.0;
    double pad = 0.0;
    std::string exempt_net;
};

struct RouteJoinOptions {
    int bend_penalty = static_cast<int>(route_grid_constants::schematic_bend_penalty.value);
    int proximity_penalty = static_cast<int>(route_grid_constants::schematic_proximity_penalty.value);
    bool clearance_aware = true;
};

bool route_snap_ok(double value, double grid);
RouteCell route_cell_of(double x, double y, double grid);
RoutePoint route_point_of(int i, int j, double grid);
std::vector<RouteCell> route_cells_between(RoutePoint a, RoutePoint b,
                                           double grid);

class RouteGrid {
public:
    struct Bounds {
        int min_i = 0;
        int max_i = 0;
        int min_j = 0;
        int max_j = 0;
    };

    void claim(const std::string& owner, const std::vector<RouteCell>& cells,
               const std::string& what);
    void block_box(double x0, double y0, double x1, double y1, double grid);
    void block_box_clear(double x0, double y0, double x1, double y1,
                         double grid, double clearance,
                         const std::string& exempt_net = "");
    bool free_or(const std::string& net, RouteCell cell) const;
    bool crosses_box(RouteCell from, RouteCell to, double grid) const;
    bool crosses_box_clear(RouteCell from, RouteCell to, double grid,
                           const std::string& net) const;
    bool has_foreign_neighbor(const std::string& net, RouteCell cell) const;
    std::optional<Bounds> bounds() const;
    std::vector<RouteCell> occupied() const;
    std::vector<std::tuple<int, int, std::string>> owners() const;

private:
    struct Wall {
        double x0 = 0.0;
        double y0 = 0.0;
        double x1 = 0.0;
        double y1 = 0.0;
    };
    static std::uint64_t pack(int i, int j);
    void note_cell(int i, int j);
    std::unordered_map<std::uint64_t, std::string> owner_;
    std::vector<Wall> walls_;
    std::vector<ClearWall> clear_walls_;
    int min_i_ = 0;
    int max_i_ = 0;
    int min_j_ = 0;
    int max_j_ = 0;
    bool has_bounds_ = false;
};

std::vector<RoutePoint> route_bfs_join(
    const RouteGrid& grid, const std::string& net,
    const std::vector<RoutePoint>& comp_a,
    const std::vector<RoutePoint>& comp_b, double grid_mm);

std::vector<RoutePoint> route_dijkstra_join(
    const RouteGrid& grid, const std::string& net,
    const std::vector<RoutePoint>& comp_a,
    const std::vector<RoutePoint>& comp_b, double grid_mm,
    const RouteJoinOptions& options = {});

}
