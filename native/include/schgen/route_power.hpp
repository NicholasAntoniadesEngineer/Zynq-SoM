#pragma once

#include "schgen/route_board.hpp"

#include <string>
#include <vector>

namespace schgen::route {

namespace constants {
inline constexpr NamedConstant power_cell{"power_cell", 500000, "nm", "policy",
    "side of one cell of the power layer plan; a rail's region is built from these cells, so its edge is known to half a millimetre while the regions are many millimetres wide"};
inline constexpr NamedConstant power_seek{"power_seek", 3, "cells", "policy",
    "cells around a pin searched for one the rail may own when the cell under the pin is taken by other copper"};
inline constexpr std::array route_power_registry{power_cell, power_seek};
}

struct RailReport {
    int net = no_net;
    std::size_t pins = 0, joined = 0, regions = 0;
    double area = 0;
    std::vector<std::string> stranded;
};

struct PowerPlan {
    std::size_t layer = 0;
    std::vector<Region> regions;
    std::vector<RailReport> rails;
    std::string summary(const Board& board) const;
};

PowerPlan plan_power(const World& world, std::size_t layer, const std::vector<int>& rails, Nm cell);

}
