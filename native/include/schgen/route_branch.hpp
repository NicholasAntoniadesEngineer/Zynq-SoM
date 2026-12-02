#pragma once

#include "schgen/named_constant.hpp"
#include "schgen/route_board.hpp"

#include <array>
#include <cstddef>
#include <vector>

namespace schgen::route {

namespace constants {
inline constexpr NamedConstant balance_slack{"balance_slack", 1e-9, "ratio", "physical",
    "share of the larger of the fed and drawn currents of a cluster by which the two may differ and still count as balanced. Dividing a pin's current among its pads and summing in double precision leaves a difference near 1e-16 of the total per term; stated currents are given in milliamperes or coarser on rails of at most tens of amperes, so a pin left unstated opens a gap of at least about 1e-5 of the total. A gap above this share means the stated currents are incomplete, and every track of the cluster is then asked for the whole current"};
inline constexpr NamedConstant ring_items{"ring_items", 3, "items", "definition",
    "fewest items that can close a ring of copper; a block of the contact graph with fewer is one contact between two items, which no current can go round. Every track of a larger block whose own neighbours in it do not all touch one another lies on a second way between them, and is asked for all the current that enters the block, since how the current divides between the ways is not known from contacts alone"};
inline constexpr std::array route_branch_registry{balance_slack, ring_items};
}

struct BranchNode {
    double fed = 0, drawn = 0;
    bool boundless = false;
    bool wire = false;
};

enum class BranchCluster { finished, growing };

std::vector<double> branch_amps(const std::vector<BranchNode>& nodes, const std::vector<std::vector<std::size_t>>& touching, BranchCluster state);

bool stands_in_own_plane(const Board& board, const Item& item);

BranchNode branch_node(const Board& board, const Item& item, std::size_t pads_named);

}
