#pragma once

#include "schgen/route_board.hpp"
#include "schgen/route_check.hpp"
#include "schgen/seed_draw.hpp"

#include <functional>
#include <map>
#include <memory>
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
inline constexpr NamedConstant press_spread{"press_spread", 1.5, "ratio", "policy",
    "a power seed above 0 draws the growth of the sharing charge between the reference growth divided and multiplied by this, evenly on a logarithmic scale, so that the reference stays the centre: from four thirds to three, every draw still growing the charge each round"};
inline constexpr NamedConstant pinch_spread{"pinch_spread", 4, "ratio", "policy",
    "a power seed above 0 draws how much dearer a tight cell is between the reference ratio divided and multiplied by this, evenly on a logarithmic scale, so that the reference stays the centre: from two, where a rail squeezes through a tight place unless the wide way is under twice as long, to thirty-two, where it goes round almost any tight place"};
inline constexpr NamedConstant plane_min_amps{"plane_min_amps", 0.5, "A", "policy",
    "minimum total rail current for a power rail to claim an inner power plane region on a multi-rail board; below this, a rail with few pads routes cleanly as standard outer power tracks without fragmenting the power planes"};
inline constexpr NamedConstant plane_min_pins{"plane_min_pins", 16, "pads", "policy",
    "minimum pad count for a low-current distribution rail to claim an inner power plane region on a multi-rail board instead of routing as tracks"};
inline constexpr NamedConstant plane_rail_cap{"plane_rail_cap", 4, "rails", "policy",
    "candidate rail count above which local low-current rails stay off the inner power planes so only bulk distribution rails divide the plane copper"};
inline constexpr NamedConstant drop_trials{"drop_trials", 16, "sites", "policy",
    "most spaced legal candidate via-line sites evaluated with max-flow around one heavy pin in drop_for, nearest first, preventing quadratic blow-up on 5 A+ rails"};
inline constexpr NamedConstant drop_stride{"drop_stride", 2, "cells", "policy",
    "grid-cell stride for scanning distant drop_for candidates beyond the immediate pad ring, sampling every 0.5 mm instead of every 0.25 mm"};
inline constexpr NamedConstant judge_starts{"judge_starts", 8, "sites", "policy",
    "most spaced landing sites around one heavy pad checked with local max-flow in Planner::judge; PourGuard and judge_pours still run exact full-pour checks"};
inline constexpr NamedConstant drop_hold_rounds{"drop_hold_rounds", 4, "rounds", "policy",
    "most cumulative retry rounds in lay_tracks holding displaced plane-pin drop vias while rerouting off-plane power rails and sense tracks"};
inline constexpr NamedConstant rail_lay_passes{"rail_lay_passes", 3, "passes", "policy",
    "maximum negotiation passes used when laying off-plane power rails and Kelvin sense tracks inside route-power"};
inline constexpr NamedConstant split_min_width{"split_min_width", 10000000, "nm", "policy",
    "minimum single-layer required pour width above which a high-current rail still short after single-layer moves may split across parallel power layers"};
inline constexpr NamedConstant split_min_share{"split_min_share", 0.2, "ratio", "policy",
    "minimum target width fraction assigned to any layer of a parallel-split rail during adaptive share rebalance"};
inline constexpr NamedConstant split_rounds{"split_rounds", 2, "rounds", "policy",
    "maximum adaptive share-rebalance rounds after splitting a high-current rail across parallel power layers"};
inline constexpr NamedConstant stitch_margin{"stitch_margin", 1.15, "ratio", "policy",
    "ampacity safety multiplier on auxiliary split current when sizing plane-to-plane stitching via arrays"};
inline constexpr NamedConstant stitch_pitch{"stitch_pitch", 1000000, "nm", "policy",
    "preferred centre-to-centre spacing between parallel-plane stitching vias"};
inline constexpr NamedConstant stitch_corridor_step{"stitch_corridor_step", 10000000, "nm", "policy",
    "minimum shared overlap corridor span before placing mid-corridor equalizing stitching vias"};
inline constexpr NamedConstant stitch_corridor_cap{"stitch_corridor_cap", 4, "vias", "policy",
    "maximum mid-corridor equalizing stitching vias per parallel-split rail beyond source and sink clusters"};
inline constexpr NamedConstant plane_dist_amps{"plane_dist_amps", 0.25, "A", "policy",
    "minimum current for a multi-load distribution rail to claim an inner power plane region"};
inline constexpr NamedConstant plane_dist_pins{"plane_dist_pins", 10, "pads", "policy",
    "minimum pad count for a medium-current multi-load distribution rail to claim an inner power plane region"};
inline constexpr NamedConstant plane_dist_sinks{"plane_dist_sinks", 2, "pads", "policy",
    "minimum drawing-pad count distinguishing a multi-load distribution rail from a point-to-point single-sink segment"};
inline constexpr NamedConstant feed_anchor_amps{"feed_anchor_amps", 0.1, "A", "policy",
    "minimum pin current for a rail feed or draw pin to receive priority seating and anchor protection against being orphaned from its power pour"};
inline constexpr NamedConstant feed_drop_reach{"feed_drop_reach", 10000000, "nm", "policy",
    "maximum outer-copper reach for a planned drop or track handoff connecting a stranded single-via feed or sole-draw pin to its power pour before flagging the rail unmeasured"};
inline constexpr NamedConstant relief_probe_cells{"relief_probe_cells", 6, "cells", "policy",
    "grid-cell radius around a pour pinch neck scanned to discover adjacent donor rails and bound local pinch-relief borrowing"};
inline constexpr NamedConstant relief_local_depth{"relief_local_depth", 2, "cells", "policy",
    "maximum iterative local cell-borrowing depth tried along a pinch neighborhood when a single-cell boundary shift does not yet open the bottleneck"};
inline constexpr NamedConstant relief_drop_budget{"relief_drop_budget", 48, "trials", "policy",
    "most heavy-pin drop searches one pinch-relief round may run afresh across its trial plans; a drop whose every input is replayed unchanged from an earlier judged plan is reused and not counted, and once a round has spent this many its remaining trials are skipped and the best one found so far is kept"};
inline constexpr NamedConstant drop_memo_depth{"drop_memo_depth", 4, "entries", "policy",
    "earlier drop searches kept per pour load; each is reused only when every plane, ownership, island and neighbouring-drop query it made answers exactly as before"};
inline constexpr NamedConstant witness_exit_reach{"witness_exit_reach", 1250000, "nm", "policy",
    "maximum exit-prefix reach from a locally pinched pad when trimming non-apart corridor witnesses"};
inline constexpr NamedConstant witness_exit_via_reach{"witness_exit_via_reach", 1500000, "nm", "policy",
    "maximum distance from a locally pinched pad to include its first escape via in an exit-prefix witness"};
inline constexpr NamedConstant witness_exit_tight_reach{"witness_exit_tight_reach", 1000000, "nm", "policy",
    "tighter exit-prefix reach used during regression fallback in route-ready witness retries"};
inline constexpr std::array route_power_registry{power_cell, power_seek, power_reach, power_rounds, power_press, power_pinch, power_memory, share_rounds, power_relief, press_spread, pinch_spread, plane_min_amps, plane_min_pins, plane_rail_cap, drop_trials, drop_stride, judge_starts, drop_hold_rounds, rail_lay_passes, split_min_width, split_min_share, split_rounds, stitch_margin, stitch_pitch, stitch_corridor_step, stitch_corridor_cap, plane_dist_amps, plane_dist_pins, plane_dist_sinks, feed_anchor_amps, feed_drop_reach, relief_probe_cells, relief_local_depth, relief_drop_budget, drop_memo_depth, witness_exit_reach, witness_exit_via_reach, witness_exit_tight_reach};
inline constexpr SearchConstant axis_lay{"axis_lay", 9, "search axis A9, the order a power seed lays the rails of one power layer in every round and settles them in, rails that need more than the least width first"};
inline constexpr SearchConstant axis_offer{"axis_offer", 10, "search axis A10, the order a power seed gives the rails a power layer in and offers them another"};
inline constexpr SearchConstant axis_press{"axis_press", 11, "search axis A11, the growth of the sharing charge a power seed draws"};
inline constexpr SearchConstant axis_pinch{"axis_pinch", 12, "search axis A12, how much dearer a tight cell is under a power seed"};
inline constexpr std::array power_seed_registry{axis_lay, axis_offer, axis_press, axis_pinch};
}

inline constexpr const char* planned_drop = "planned drop";
inline constexpr const char* planned_track = "planned track";
inline constexpr const char* planned_sense = "planned sense track";
inline constexpr const char* planned_stitch = "planned stitch";
inline constexpr const char* copper_identity = "5c68656e-726f-4575-";
inline constexpr const char* routed_family = "8000";
inline constexpr const char* dropped_family = "a000";
inline constexpr const char* planned_family = "b000";
inline constexpr const char* sensed_family = "c000";
inline constexpr const char* stitched_family = "d000";

struct PinDrop {
    int net = no_net;
    std::string pin;
    std::size_t face = 0;
    Point from;
    Nm width = 0, needs = 0, has = 0;
    std::vector<Point> vias;
    std::vector<Point> path = {};
    std::vector<Nm> widths = {};
    std::size_t pad_face = 0;
    std::vector<std::pair<Point, Point>> pad_stubs = {};
    Nm pad_stub_width = 0;
};

struct PowerVariant {
    std::uint64_t seed = 0;
    double press = constants::power_press.value, pinch = constants::power_pinch.value;
    bool settle_laid = false;
    bool relief = true;
};

PowerVariant power_variant(std::uint64_t seed);

struct PowerSeedTrial {
    std::uint64_t seed = 0;
    bool ample = false;
    Nm missing = 0;
    bool held = true;
    bool last = false;
};

struct PowerSeedChoice {
    std::vector<PowerSeedTrial> tried;
    std::size_t kept = 0;
};

PowerSeedChoice choose_power_seed(std::size_t seeds, const std::function<PowerSeedTrial(std::uint64_t)>& plan);

struct PlanRules {
    Nm clearance = 0, least = 0;
    bool pad_vias = false;
};

struct LayerSurvey {
    Point origin{};
    Nm cell = 0;
    std::int64_t columns = 0, rows = 0;
    Nm clearance = 0;
    std::vector<char> shut;
    std::vector<std::vector<int>> foreign;
};

struct PowerSite {
    Nm reach = 0;
    std::vector<const Item*> drilled;
    std::vector<PourLoad> loads;
    std::vector<std::vector<std::pair<Point, Nm>>> landings;
    std::map<int, std::vector<Box>> surface_pads;
    std::vector<Item> held = {};
    std::map<std::string, std::vector<Point>> dropped_pins = {};
    std::map<std::size_t, std::shared_ptr<const LayerSurvey>> surveys = {};
};

PowerSite power_site(const World& world, const std::vector<int>& nets, Nm cell, const PlanRules& rules, const std::vector<std::size_t>& layers = {});

struct RailReport {
    int net = no_net;
    std::size_t pins = 0, joined = 0, regions = 0;
    double area = 0, current = 0, stated = 0;
    Nm needed = 0, corridor = 0;
    Point weakest;
    std::vector<std::string> stranded, sensing;
    std::vector<std::string> findings = {};
};

struct PowerPlan {
    std::size_t layer = 0;
    std::vector<Region> regions;
    std::vector<RailReport> rails;
    std::vector<std::size_t> disputed;
    std::vector<std::pair<int, int>> pushes = {};
    std::vector<PinDrop> drops = {};
    std::vector<Box> voids = {};
    std::string summary(const Board& board) const;
    bool ample() const;
};

PowerPlan plan_power(const World& world, std::size_t layer, const std::vector<int>& rails, Nm cell, const PowerVariant& variant, const PlanRules& rules, const std::map<int, double>& shares = {});
PowerPlan plan_power(const World& world, const PowerSite& site, std::size_t layer, const std::vector<int>& rails, Nm cell, const PowerVariant& variant, const PlanRules& rules, const std::map<int, double>& shares = {});

struct SplitStitch {
    std::vector<Item> stitches = {};
    std::vector<PinDrop> extra_drops = {};
    std::vector<PourFinding> findings = {};
    std::map<std::pair<int, std::size_t>, double> achieved_ratios = {};
};

SplitStitch stitch_split_rails(const Board& board, const std::vector<PowerPlan>& plans, const std::map<int, std::vector<std::size_t>>& split_layers,
                               const std::map<std::pair<int, std::size_t>, double>& rail_shares, const PlanRules& rules);
std::vector<Item> drop_items(const Board& board, const std::vector<PinDrop>& drops);
Nm missing_copper(const PowerPlan& plan);

}
