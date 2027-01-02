#pragma once

#include "schgen/route_board.hpp"
#include "schgen/route_global.hpp"

#include <string>
#include <optional>
#include <vector>

namespace schgen::route {

namespace constants {
inline constexpr NamedConstant lattice_pitch{"lattice_pitch", 100000, "nm", "policy",
    "spacing of the points a track may turn at; 0.10 mm is an exact divisor of the 0.40 mm DF40 pitch and matches JLCPCB standard 0.10 mm track and clearance rules with four times fewer nodes than 0.05 mm"};
inline constexpr NamedConstant turn_length{"turn_length", 200000, "nm", "policy",
    "track length a path will add to save one 45 degree turn"};
inline constexpr NamedConstant via_length{"via_length", 2500000, "nm", "policy",
    "track length a path will add to save one via; a via costs a drilled hole on every layer and breaks the return path"};
inline constexpr NamedConstant search_margin{"search_margin", 3000000, "nm", "policy",
    "distance beyond the two ends within which the first search for a connection looks"};
inline constexpr NamedConstant search_growth{"search_growth", 3, "ratio", "policy",
    "factor by which the search area grows after a search that found no path inside it"};
inline constexpr NamedConstant search_budget{"search_budget", 400000, "points", "policy",
    "lattice points one search may open before it reports no path; a count, so results never depend on the clock"};
inline constexpr NamedConstant search_greed{"search_greed", 1.5, "ratio", "policy",
    "weight of the remaining-distance estimate against the cost so far; above one the search heads for the goal and opens far fewer points, at the price of a path up to that factor longer than the best"};
inline constexpr NamedConstant neck_reach{"neck_reach", 2500000, "nm", "policy",
    "distance from a pad within which a track may be as narrow as the pad instead of its class width; the figure KiCadRoutingTools documents for power nets (docs/power-nets.md, read 2026-11-27)"};
inline constexpr NamedConstant lane_length{"lane_length", 3000000, "nm", "policy",
    "length of the lane kept in front of a crowded pin's exit stub, which no other net may enter or drill until the pin's own track has left the stub; long enough for that track to leave the row and reach a via site. A pin whose straight way out meets copper that was on the board before routing within this length gets no lane: it has to leave sideways, across its neighbours, and a closed lane there would only shut them in"};
inline constexpr NamedConstant cross_length{"cross_length", 5000000, "nm", "policy",
    "track length a search through routed copper adds to go round a net rather than cross it, charged once for each net whose copper or clearance the way enters, whatever the width of the track being laid; a way that would go round by more than this crosses, and the net crossed is pulled out and laid again. The search opens every point it can reach for less than a crossing costs before it crosses, so its work grows with the square of this length: at 25 mm one blocked search on the carrier opened millions of points"};
inline constexpr NamedConstant ride_length{"ride_length", 250000, "nm", "policy",
    "track length each lattice step inside another net's copper costs beyond its own, so a way goes straight across a net and not along inside it; crossing a 0.2 mm track and its clearance takes about ten steps, half the charge for entering it"};
inline constexpr NamedConstant pair_turn{"pair_turn", 8, "ratio", "policy",
    "factor on the cost of a turn when the path is a pair's coupled run; two turns close together cannot be drawn as two parallel tracks, so a pair takes few and well separated turns"};
inline constexpr NamedConstant pair_budget{"pair_budget", 600000, "points", "policy",
    "lattice points one search for a pair's coupled run may open; 600k posed states spans long 10-layer carrier runs without stalling on blocked pairs"};
inline constexpr NamedConstant pair_budget_floor{"pair_budget_floor", 120000, "points", "policy",
    "minimum posed-state lattice budget for short coupled differential-pair spans before linear scaling with span length up to pair_budget"};
inline constexpr NamedConstant corridor_share{"corridor_share", 4, "ratio", "policy",
    "divisor on search budget for the initial strict global-corridor search pass before falling back to full-window search"};
inline constexpr NamedConstant flat_limit{"flat_limit", 24000000, "slots", "policy",
    "maximum window slots in the stamp-indexed flat A* arena before falling back to sparse hash storage"};
inline constexpr NamedConstant wide_pitch_floor{"wide_pitch_floor", 400000, "nm", "policy",
    "minimum track width at which single-ended A* scales its lattice pitch up to half the track width (capped by wide_pitch_cap) so wide power rails search far fewer nodes without affecting fine signal tracks"};
inline constexpr NamedConstant wide_pitch_cap{"wide_pitch_cap", 250000, "nm", "policy",
    "maximum adaptive lattice pitch used for wide power rails, keeping quarter-millimetre placement accuracy while reducing A* search area by up to 6.25x relative to 0.10 mm"};
inline constexpr NamedConstant spot_pitch{"spot_pitch", 50000, "nm", "policy",
    "fine fallback lattice pitch used by find_path_to when landing a short breakout or plane-drop stub onto an off-grid point whose clearance envelope is narrower than a coarse lattice step"};
inline constexpr NamedConstant gang_stub{"gang_stub", 1000, "nm", "policy",
    "half-length of a gang-via bridge segment so emitted KiCad segments are never degenerate zero-length segments"};
inline constexpr NamedConstant pair_spurn_radius{"pair_spurn_radius", 600000, "nm", "policy",
    "radius around a failed coupled differential-pair spine endpoint excluded on retry so retries step to an adjacent clear exit rather than wiping out the whole pad reach"};
inline constexpr NamedConstant congestion_cell{"congestion_cell", 1000000, "nm", "policy",
    "grid cell size of the 3D spatial PathFinder congestion history map"};
inline constexpr NamedConstant congestion_weight{"congestion_weight", 0.5, "ratio", "policy",
    "multiplier on accumulated track-cell congestion history added to lattice step cost so rerouted tracks detour around contested bottlenecks"};
inline constexpr NamedConstant congestion_via_weight{"congestion_via_weight", 0.35, "ratio", "policy",
    "multiplier on accumulated via-cell congestion history added to layer-change cost"};
inline constexpr NamedConstant xtalk_coplanar_ratio{"xtalk_coplanar_ratio", 3.0, "widths", "source",
    "edge-to-edge 3W coplanar crosstalk guard multiple for parallel high-speed, sensitive, and high-current tracks"};
inline constexpr NamedConstant xtalk_broadside_ratio{"xtalk_broadside_ratio", 2.0, "widths", "policy",
    "lateral overlap fringe multiple for parallel broadside coupling on unshielded adjacent signal layers"};
inline constexpr NamedConstant xtalk_max_reach{"xtalk_max_reach", 1000000, "nm", "policy",
    "cap on crosstalk spatial query radius so wide power rails do not bloat per-step neighbour scans"};
inline constexpr NamedConstant xtalk_coplanar_weight{"xtalk_coplanar_weight", 0.25, "ratio", "policy",
    "fractional step-length cost penalty added when running parallel within 3W of a coplanar aggressor or victim track"};
inline constexpr NamedConstant xtalk_broadside_weight{"xtalk_broadside_weight", 0.40, "ratio", "policy",
    "fractional step-length cost penalty added when running parallel directly over an unshielded adjacent signal layer aggressor or victim track; zero for orthogonal crossings"};
inline constexpr NamedConstant pad_mask_dam{"pad_mask_dam", 120000, "nm", "policy",
    "minimum edge-to-edge solder-mask dam preferred between a non-contained via pad and an adjacent same-net SMD pad"};
inline constexpr NamedConstant pad_dam_toll{"pad_dam_toll", 10000000, "nm", "policy",
    "equivalent track-length cost penalty added to a via whose pad lies closer than pad_mask_dam to a same-net SMD pad without being fully contained inside it"};
inline constexpr NamedConstant direct_snap_limit{"direct_snap_limit", 150000, "nm", "policy",
    "maximum distance at which snap_end_to_point may fall back to a short direct forward chord when no octilinear dogleg is clear"};
inline constexpr NamedConstant pair_via_ratio{"pair_via_ratio", 2.5, "ratio", "policy",
    "multiplier on via cost during coupled differential-pair spine search to discourage unnecessary layer hops"};
inline constexpr NamedConstant pair_min_hop{"pair_min_hop", 5000000, "nm", "policy",
    "minimum coupled differential-pair trace run between consecutive via pairs before an additional short-hop via penalty is waived"};
inline constexpr NamedConstant spine_flat_limit{"spine_flat_limit", 24000000, "slots", "policy",
    "maximum cell slots in the stamp-indexed flat differential-pair spine arena before falling back to sparse hash storage"};
inline constexpr NamedConstant spine_table_min{"spine_table_min", 4096, "buckets", "policy",
    "minimum power-of-two bucket count for the open-addressed state table in the flat differential-pair spine arena"};
inline constexpr NamedConstant spine_table_scale{"spine_table_scale", 4, "ratio", "policy",
    "initial state-table sizing multiplier applied to start-state count before rounding up to a power of two"};
inline constexpr NamedConstant spine_load_percent{"spine_load_percent", 65, "percent", "policy",
    "maximum load-factor percentage before the open-addressed differential-pair spine state table doubles in capacity"};
inline constexpr NamedConstant spine_percent_base{"spine_percent_base", 100, "percent", "policy",
    "percentage denominator used to evaluate open-addressed state-table load thresholds"};
inline constexpr NamedConstant spine_hash_mix{"spine_hash_mix", 2654435761.0, "factor", "policy",
    "odd multiplicative hash constant used to mix packed differential-pair spine state keys"};
inline constexpr NamedConstant spine_hash_shift{"spine_hash_shift", 32, "bits", "policy",
    "high-to-low bit fold shift applied when hashing packed differential-pair spine state keys"};
inline constexpr NamedConstant drop_sites_max{"drop_sites_max", 12, "sites", "policy",
    "maximum candidate plane-drop via sites tried across cardinal quadrants before falling back"};
inline constexpr NamedConstant drop_quadrant_cap{"drop_quadrant_cap", 2, "sites", "policy",
    "failed plane-drop attempts in one cardinal quadrant before deprioritizing that quadrant in favor of untested directions"};
inline constexpr NamedConstant drop_quadrants{"drop_quadrants", 4, "quadrants", "geometry",
    "cardinal quadrants tracked around a pad during plane-drop via search"};
inline constexpr NamedConstant vip_edge_inset{"vip_edge_inset", 50000, "nm", "policy",
    "preferred minimum copper inset from an SMD pad boundary when seating a filled-and-capped via inside the pad, falling back to 0 on tight pads"};
inline constexpr NamedConstant track_snap_gap{"track_snap_gap", 50000, "nm", "policy",
    "maximum distance from an existing track endpoint within which pick_snap_center snaps directly to that endpoint"};
inline constexpr NamedConstant ref_plane_mismatch_toll{"ref_plane_mismatch_toll", 2.0, "ratio", "policy",
    "multiplier on via cost added when a high-speed or differential-pair layer transition changes reference plane to a different or absent reference net"};
inline constexpr NamedConstant heap_arity{"heap_arity", 4, "children", "policy",
    "branching factor of the d-ary min-heap used by flat A* search arenas to reduce sift depth and improve cache locality"};
inline constexpr NamedConstant min_track_floor{"min_track_floor", 100000, "nm", "policy",
    "narrowest copper a pad neck or squeezed track may shrink to whenever its class is at least this wide; keeps necks above the etch tolerance of a standard fab instead of the bare least-track rule"};
inline constexpr NamedConstant min_power_neck{"min_power_neck", 150000, "nm", "policy",
    "narrowest neck a wide single-ended power net may take into a pad, capped by its own class track and the pad's smaller side, so a rail never pinches to signal width at a crowded pin"};
inline constexpr NamedConstant pair_hairpin_turns{"pair_hairpin_turns", 6, "steps", "policy",
    "turn steps charged when a pair leaves a via hub heading back the way it came; a 180 degree hairpin costs more than any single bend so the search prefers to carry on through"};
inline constexpr NamedConstant soft_split_toll{"soft_split_toll", 12000000, "nm", "policy",
    "equivalent length toll for a non-bound signal crossing a split in its nearest reference plane"};
inline constexpr NamedConstant pending_settle_cap{"pending_settle_cap", 4096, "count", "policy",
    "maximum deferred via entries settled for blocker diagnostics on a failed flat search"};
inline constexpr std::array route_search_registry{lattice_pitch, turn_length, via_length, search_margin, search_growth, search_budget, search_greed, neck_reach, lane_length, cross_length, ride_length, pair_turn, pair_budget, pair_budget_floor, corridor_share, flat_limit, wide_pitch_floor, wide_pitch_cap, spot_pitch, gang_stub, pair_spurn_radius, congestion_cell, congestion_weight, congestion_via_weight, xtalk_coplanar_ratio, xtalk_broadside_ratio, xtalk_max_reach, xtalk_coplanar_weight, xtalk_broadside_weight, pad_mask_dam, pad_dam_toll, direct_snap_limit, pair_via_ratio, pair_min_hop, spine_flat_limit, spine_table_min, spine_table_scale, spine_load_percent, spine_percent_base, spine_hash_mix, spine_hash_shift, drop_sites_max, drop_quadrant_cap, drop_quadrants, vip_edge_inset, track_snap_gap, ref_plane_mismatch_toll, heap_arity, min_track_floor, min_power_neck, pair_hairpin_turns, soft_split_toll, pending_settle_cap};
}

struct Lane {
    Box box;
    std::size_t layer = 0;
    int net = no_net;
    std::size_t stub = 0;
    Point mouth;
};

struct CongestionMap {
    Box box{};
    Nm cell = 0;
    std::size_t columns = 0, rows = 0, layers = 0;
    std::vector<float> track, via;
    CongestionMap() = default;
    CongestionMap(const Board& board, Nm pitch);
    float track_at(std::size_t layer, Point at) const;
    float via_at(Point at) const;
    void bump_item(const Item& item, float delta, float cap);
};

struct SearchSetup {
    Nm pitch = static_cast<Nm>(constants::lattice_pitch.value);
    Nm turn = static_cast<Nm>(constants::turn_length.value);
    Nm via = static_cast<Nm>(constants::via_length.value);
    Nm margin = static_cast<Nm>(constants::search_margin.value);
    std::size_t budget = static_cast<std::size_t>(constants::search_budget.value);
    Nm neck = static_cast<Nm>(constants::neck_reach.value);
    bool narrowest = false;
    double amps = 0;
    bool off_plane = false, surface = false, crosstalk = true;
    std::vector<std::size_t> shun = {};
    std::vector<Point> spurned = {};
    std::vector<std::size_t> firm = {};
    std::string sense;
    std::vector<Lane> lanes;
    std::size_t soft_from = 0;
    const std::vector<double>* tolls = nullptr;
    const CongestionMap* history = nullptr;
    double greed = constants::search_greed.value;
    const GlobalGuide* guide = nullptr;
    bool strict_dam = true;
    Nm min_track = 0;
    bool allow_single_bulk_via = false;
    bool need_blockers = true;
    bool ignore_fixed_blockers = false;
    bool collect_pour_blockers_on_soft = false;
    std::size_t margin_rounds = 0;
    bool lattice_only = false;
    double overlap_step_ratio = 0.0;
    double overlap_hist_mult = 0.0;
};

struct Path {
    std::vector<Item> items;
    double length = 0;
    std::size_t vias = 0;
    Nm least_width = 0;
};

struct SearchResult {
    std::optional<Path> path;
    std::vector<std::size_t> blockers, crossed, pour_blockers;
    std::vector<Item> pour_probes;
    std::size_t opened = 0;
    bool exhausted = false;
    bool spot_capped_exhausted = false;
    bool spurned = false;
    std::string note;
};

SearchResult find_path(const World& world, const SearchSetup& setup, int net, const std::vector<std::size_t>& sources, const std::vector<std::size_t>& goals);
SearchResult find_path_to(const World& world, const SearchSetup& setup, int net, const std::vector<std::size_t>& sources, Point goal, std::size_t layer);
struct PairShape {
    int partner = no_net;
    Nm half = 0, track_half = 0, offset = 0;
    Nm via_half = 0, via_drill = 0, via_apart = 0, via_run = 0;
};

struct PairTips {
    Point near_first, near_second, far_first, far_second;
};

struct PairGate {
    bool held = false;
    Point inner, outer;
    Box first_lane, second_lane;
};

SearchResult find_spine(const World& world, const SearchSetup& setup, int net, const PairShape& shape, const std::vector<std::size_t>& layers,
                        const std::vector<std::size_t>& far_layers, const PairTips& tips, const PairGate& near_gate, const PairGate& far_gate, Nm reach);
SearchResult find_plane_drop(const World& world, const SearchSetup& setup, int net, const std::vector<std::size_t>& sources);

}
