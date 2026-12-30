#pragma once

#include "schgen/route_board.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace schgen::route {

namespace constants {
inline constexpr NamedConstant global_tracks{"global_tracks", 6, "tracks", "policy",
    "tracks of the default class, each with its clearance, that fit across one side of a cell of the global plan: about 2 mm at 0.2 mm track and 0.15 mm clearance, five pins of a 0.4 mm connector row to a cell, so the plan sees which rows of pins crowd which cells while a cell side still carries several tracks. A side carries one track for each of its lanes that runs clear from the middle of one cell to the middle of the next, so a row of pads inside a cell closes the lanes it stands in"};
inline constexpr NamedConstant global_rounds{"global_rounds", 50, "rounds", "source",
    "most rounds of the negotiation before the plan is reported with what is still overused; the default of VPR's PathFinder router, --max_router_iterations 50 (docs.verilogtorouting.org/en/latest/vpr/command_line_usage, read 2026-12-02)"};
inline constexpr NamedConstant global_pressure{"global_pressure", 0.5, "ratio", "source",
    "cost added per unit of overuse a path would cause, in the second round; the first round plans every net alone. VPR --initial_pres_fac 0.5 and --first_iter_pres_fac 0.0 (same page, read 2026-12-02)"};
inline constexpr NamedConstant global_growth{"global_growth", 1.3, "ratio", "source",
    "factor on that cost after every round, so that sharing grows dearer until no net shares; VPR --pres_fac_mult 1.3 (same page, read 2026-12-02)"};
inline constexpr NamedConstant global_memory{"global_memory", 1, "ratio", "source",
    "cost a cell side or via site keeps for every unit it was overused by in a past round, so nets that can go elsewhere learn to; VPR --acc_fac 1 (same page, read 2026-12-02)"};
inline constexpr NamedConstant global_via_ratio{"global_via_ratio", 4, "ratio", "measured",
    "factor on the detailed search's via length when the global plan prices a layer change: a via stands on every layer and shuts the pins beside it in, which a cell's count of via sites does not show. Measured on the carrier 2026-12-02 (layout seed 1 of run c2, budgets scaled by span): the first pass joined 1440 of 1526 connections with the plan at this factor, 1433 with no plan; at factor 1 the plan sent whole buses to inner layers through vias beside their connector and joined fewer than no plan"};
inline constexpr NamedConstant global_patience{"global_patience", 8, "rounds", "policy",
    "rounds the negotiation goes on without a round better than the best so far before it stops and keeps that best round; the cost of sharing grows by 1.3 a round, so after eight more rounds it is eight times dearer and a plan that has not improved by then is being driven into longer detours, not better ones"};
inline constexpr NamedConstant stray_ratio{"stray_ratio", 3, "ratio", "policy",
    "times its length a step of the detailed search costs outside the cells its net was planned through: a track leaves its planned way only when staying costs it three times the detour, so the room the plan kept for other nets' pins is not taken by the first net laid"};
inline constexpr NamedConstant crowded_listed{"crowded_listed", 12, "cells", "policy",
    "overused cells the global report names, the worst first; enough to show where a board is crowded without listing every cell"};
inline constexpr NamedConstant global_split_probes{"global_split_probes", 4, "points", "policy",
    "sample points checked along each global grid edge for reference-plane continuity on impedance-controlled bound nets"};
inline constexpr NamedConstant global_split_penalty{"global_split_penalty", 50, "cells", "policy",
    "cost added when a bound net crosses a reference-plane split or unowned void in the global plan, steering high-speed signals onto continuous-plane layers"};
inline constexpr NamedConstant global_soft_split_penalty{"global_soft_split_penalty", 15, "cells", "policy",
    "global routing congestion penalty for a non-bound signal crossing a split in its nearest reference plane"};
inline constexpr NamedConstant guide_heap_arity{"guide_heap_arity", 4, "branches", "policy",
    "branching factor of the flat d-ary min-heap used in GlobalGuide::to_go"};
inline constexpr std::array route_global_registry{global_tracks, global_rounds, global_pressure, global_growth, global_memory, global_via_ratio, global_patience, stray_ratio, crowded_listed, global_split_probes, global_split_penalty, global_soft_split_penalty, guide_heap_arity};
}

struct GlobalPin {
    Point at;
    std::size_t first = 0, last = 0;
    std::size_t via_count = 1;
};

struct GlobalNet {
    int net = no_net;
    bool plane = false;
    std::vector<GlobalPin> pins;
    Nm width = 0, clearance = 0;
    std::size_t via_count = 1;
    bool bound = false;
};

class GlobalGuide {
public:
    bool planned(int net) const { return nodes.count(net) != 0; }
    bool holds(int net, Point at, std::size_t layer) const;
    const std::vector<std::uint32_t>* way_of(int net) const;
    bool on(const std::vector<std::uint32_t>& way, Point at, std::size_t layer) const;

    Box box{};
    Nm cell = 0;
    std::size_t columns = 0, rows = 0;
    std::vector<std::int32_t> slot_of;
    std::unordered_map<int, std::vector<std::uint32_t>> nodes;
    std::optional<Box> extent_of(int net) const;
    std::optional<std::uint32_t> node_of(Point at, std::size_t layer) const;
    std::vector<double> to_go(const std::vector<std::uint32_t>& way, const std::vector<std::uint32_t>& goals, const std::vector<char>& usable, double via_cells) const;
};

struct GlobalReport {
    std::size_t rounds = 0, kept = 0, nets = 0, links = 0, vias = 0;
    std::vector<double> overuse;
    std::vector<std::string> crowded;
    std::string text;
};

struct GlobalPlan {
    GlobalGuide guide;
    GlobalReport report;
};

GlobalPlan plan_global(const World& world, const std::vector<GlobalNet>& nets, Nm via_length);

}
