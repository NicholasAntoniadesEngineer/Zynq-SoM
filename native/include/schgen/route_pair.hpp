#pragma once

#include "schgen/route_search.hpp"

#include <array>
#include <optional>
#include <string>
#include <vector>

namespace schgen::route {


namespace constants {
inline constexpr NamedConstant pair_reach{"pair_reach", 2500000, "nm", "policy",
    "distance from the middle of a pair's two pads within which the coupled run may begin and end; the two short tracks from the pads to it are the uncoupled breakout, well inside the 0.25 inch TI allows (SPRAAR7J, read 2026-11-27). At two side by side pins of a crowded row that hold exit lanes the run begins instead with both its tracks inside the pins' own two lanes, heading straight out along them, anywhere from the stub ends to past the lanes' mouth by this distance or as far as breakout_reach allows, so the breakout is two straight tracks in their own lanes and a pair too wide to run coupled in front of its pins couples beyond them"};
inline constexpr NamedConstant breakout_reach{"breakout_reach", 6350000, "nm", "source",
    "farthest the coupled run of a pair may begin from the middle of its two pads: the uncoupled breakout is kept under 0.25 inch (TI SPRAAR7J, read 2026-11-27). It bounds how far past its lanes' mouth a pair leaving a crowded row may begin"};
inline constexpr NamedConstant pair_via_margin{"pair_via_margin", 2000, "nm", "policy",
    "distance added to the least spacing of a pair's two vias, so that rounding their places on a diagonal run to the nanometre cannot bring them inside the rule"};
inline constexpr NamedConstant pair_flat{"pair_flat", 3, "track widths", "source",
    "length of the straight parts of a length-matching bump and between two bumps: 'the length of serpentine must be at least 3xW or 3xRPH, whichever is larger' (TI SNLA426 section 17, read 2026-11-28); on the stack-ups in use the track is wider than its height over the plane. The bump stands out by one pair gap, the smallest step that the text of neither TI note sizes"};
inline constexpr NamedConstant spine_retries{"spine_retries", 3, "tries", "policy",
    "times route_pair may search for an alternate coupled spine endpoint when the breakout from the pads to the chosen spine end fails or exceeds the uncoupled detour limit, spurning each failed spine endpoint within pair_spurn_radius so the next attempt picks the open side of the pads"};
inline constexpr NamedConstant pair_tap_span{"pair_tap_span", 2500000, "nm", "policy",
    "maximum span length for a secondary termination or ESD tap in a multi-terminal differential pair to drop directly onto the already-laid coupled trunk as a short matched breakout when no separate coupled spine fits"};
inline constexpr NamedConstant pair_bump_cap{"pair_bump_cap", 2, "pair gaps", "policy",
    "initial cap on differential-pair length-matching meander height in multiples of pair gap so clean low-profile meanders are tried before wider excursions up to pair_flat"};
inline constexpr NamedConstant kelvin_min_reach{"kelvin_min_reach", 1500000, "nm", "policy",
    "minimum breakout reach passed to find_spine for short Kelvin current-sense shunt differential pairs"};
inline constexpr NamedConstant kelvin_offset_trim_steps{"kelvin_offset_trim_steps", 4, "steps", "policy",
    "maximum endpoint trim steps tried on parallel companion-offset fallback polylines for Kelvin sense pairs"};
inline constexpr NamedConstant pair_target_skew{"pair_target_skew", 500000, "nm", "policy",
    "target intra-pair length skew that even_out actively meanders toward whenever the net-class skew limit is wider, keeping high-speed differential pairs well inside margin"};
inline constexpr NamedConstant min_bump_amplitude{"min_bump_amplitude", 50000, "nm", "policy",
    "minimum perpendicular amplitude of a differential-pair trapezoid length-matching bump below which bump emission is skipped to prevent degenerate sub-micron risers and micro-stubs"};
inline constexpr NamedConstant min_pair_segment{"min_pair_segment", 1000, "nm", "policy",
    "minimum segment length preserved when coalescing differential-pair tracks so zero-length and sub-micron collinear stubs are pruned"};
inline constexpr NamedConstant pair_via_elbow_steps{"pair_via_elbow_steps", 4, "steps", "policy",
    "discrete 45-degree outward elbow expansion steps tried when fanning a differential-pair via lead clear of its partner via at a 45 or 90 degree layer transition"};
inline constexpr std::array route_pair_registry{pair_reach, breakout_reach, pair_via_margin, pair_flat, spine_retries, pair_tap_span, pair_bump_cap, kelvin_min_reach, kelvin_offset_trim_steps, pair_target_skew, min_bump_amplitude, min_pair_segment, pair_via_elbow_steps};
}

struct PairEnds {
    std::vector<std::size_t> near_first, near_second, far_first, far_second;
    std::optional<Point> near_first_tip = std::nullopt;
    std::optional<Point> near_second_tip = std::nullopt;
    std::optional<Point> far_first_tip = std::nullopt;
    std::optional<Point> far_second_tip = std::nullopt;
    double prior_skew = 0.0;
    std::optional<Nm> skew_limit = std::nullopt;
    bool count_near_copper = true;
};

struct KelvinEnds {
    std::vector<std::size_t> near_first, near_second, far_first, far_second;
    std::string first_owner, second_owner;
};

struct PairResult {
    bool coupled = false;
    std::vector<std::size_t> first_items, second_items;
    std::vector<std::size_t> first_trunk, second_trunk;
    double coupled_length = 0, loose_length = 0, first_length = 0, second_length = 0;
    double min_hop_length = 0;
    std::size_t opened = 0, vias = 0, bumps = 0;
    double skew_before = 0;
    std::vector<std::array<std::size_t, 2>> runs;
    std::string why;
};

void even_out(World& world, const NetClass& entry, Nm most, PairResult& result, bool first_short_at_near,
              double prior_skew = 0.0, std::optional<double> near_skew = std::nullopt);
PairResult route_pair(World& world, const SearchSetup& setup, int first, int second, const PairEnds& ends);
PairResult route_sense_pair(World& world, const SearchSetup& setup, int first, int second, const KelvinEnds& ends);

}
