#pragma once

#include "schgen/route_board.hpp"

#include <string>
#include <vector>

namespace schgen::route {

namespace constants {
inline constexpr NamedConstant power_cell{"power_cell", 250000, "nm", "policy",
    "side of one cell of the power layer plan; a rail's region is built from these cells. A quarter of a millimetre, so that a corridor of three cells passes between the pads of two other rails that stand three millimetres apart, as the two pads of a shunt do; at half a millimetre those pads stayed off their rail's copper"};
inline constexpr NamedConstant power_seek{"power_seek", 6, "cells", "policy",
    "cells around a pin searched for one the rail may own when the cell under the pin is taken by other copper; a millimetre and a half at the stated cell"};
inline constexpr NamedConstant power_reach{"power_reach", 1, "cells", "policy",
    "cells a corridor of a rail's region owns to each side of its centre line when the rail's current asks for less: three cells across"};
inline constexpr NamedConstant power_rounds{"power_rounds", 24, "rounds", "policy",
    "rounds in which every rail lays its tree again while the charge for sharing cells with another rail rises (negotiated congestion, McMurchie and Ebeling 1995); what is still shared after them is settled in favour of the rail with more pins"};
inline constexpr NamedConstant power_press{"power_press", 2, "ratio", "policy", "growth of the charge for sharing a cell with another rail from one round to the next"};
inline constexpr NamedConstant power_pinch{"power_pinch", 8, "ratio", "policy",
    "times dearer a cell is to a rail when the room around it is too tight for the rail's whole current: the rail goes round a tight place when the wider way is less than this many times as long, and squeezes through, reported as too narrow, when it is not"};
inline constexpr NamedConstant power_memory{"power_memory", 1, "cost", "policy",
    "charge a cell keeps for every round in which two rails wanted it, so that rails learn to go round places that were fought over"};
inline constexpr NamedConstant share_rounds{"share_rounds", 4, "rounds", "policy",
    "times the rail whose pour is narrowest for its current, or a rail whose pins lie over the same ground, is tried on another power layer; each round plans two layers again for every rail tried, and a round that finds no move leaving less copper missing ends the search"};
inline constexpr NamedConstant power_relief{"power_relief", 4, "rounds", "policy",
    "times a rail too narrow for its current takes one cell along its whole boundary with one neighbour; a round is kept only when less copper is missing over all rails and no pin loses its copper, so a neighbour gives only width it can spare: up to one millimetre at the stated cell"};
inline constexpr std::array route_power_registry{power_cell, power_seek, power_reach, power_rounds, power_press, power_pinch, power_memory, share_rounds, power_relief};
}

struct RailReport {
    int net = no_net;
    std::size_t pins = 0, joined = 0, regions = 0;
    double area = 0, current = 0;
    Nm needed = 0, corridor = 0;
    Point weakest;
    std::vector<std::string> stranded, sensing;
    std::vector<std::string> unmeasured = {};
    bool unmeasured_path = false;
    Nm searched = 0;
};

struct PowerPlan {
    std::size_t layer = 0;
    std::vector<Region> regions;
    std::vector<RailReport> rails;
    std::vector<std::size_t> disputed;
    std::vector<std::pair<int, int>> pushes = {};
    std::string summary(const Board& board) const;
    bool ample() const;
};

PowerPlan plan_power(const World& world, std::size_t layer, const std::vector<int>& rails, Nm cell);

}
