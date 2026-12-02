#pragma once

#include "schgen/route_search.hpp"

#include <array>
#include <optional>
#include <string>
#include <vector>

namespace schgen::route {


namespace constants {
inline constexpr NamedConstant pair_reach{"pair_reach", 2500000, "nm", "policy",
    "distance from the middle of a pair's two pads within which the coupled run may begin and end; the two short tracks from the pads to it are the uncoupled breakout, well inside the 0.25 inch TI allows (SPRAAR7J, read 2026-11-27). At two side by side pins of a crowded row that hold exit lanes the run begins instead on the middle line of the two lanes, heading straight out along them, from the stub ends to one lattice step past the lanes' mouth; only a pair that has no room there, being too wide or hemmed in, may begin past the mouth, within this distance of it and as far as breakout_reach allows"};
inline constexpr NamedConstant breakout_reach{"breakout_reach", 6350000, "nm", "source",
    "farthest the coupled run of a pair may begin from the middle of its two pads: the uncoupled breakout is kept under 0.25 inch (TI SPRAAR7J, read 2026-11-27). It bounds the start of a pair too wide to run coupled in front of a crowded row, which leaves as two tracks in its own lanes and couples past their mouth"};
inline constexpr NamedConstant pair_via_margin{"pair_via_margin", 2000, "nm", "policy",
    "distance added to the least spacing of a pair's two vias, so that rounding their places on a diagonal run to the nanometre cannot bring them inside the rule"};
inline constexpr NamedConstant pair_flat{"pair_flat", 3, "track widths", "source",
    "length of the straight parts of a length-matching bump and between two bumps: 'the length of serpentine must be at least 3xW or 3xRPH, whichever is larger' (TI SNLA426 section 17, read 2026-11-28); on the stack-ups in use the track is wider than its height over the plane. The bump stands out by one pair gap, the smallest step that the text of neither TI note sizes"};
inline constexpr std::array route_pair_registry{pair_reach, breakout_reach, pair_via_margin, pair_flat};
}

struct PairEnds {
    std::vector<std::size_t> near_first, near_second, far_first, far_second;
};

struct PairResult {
    bool coupled = false;
    std::vector<std::size_t> first_items, second_items;
    double coupled_length = 0, loose_length = 0, first_length = 0, second_length = 0;
    std::size_t opened = 0, vias = 0, bumps = 0;
    double skew_before = 0;
    std::vector<std::array<std::size_t, 2>> runs;
    std::string why;
};

std::optional<std::string> pair_partner(const std::string& name);
bool pair_names(const std::string& first, const std::string& second);
PairResult route_pair(World& world, const SearchSetup& setup, int first, int second, const PairEnds& ends);

}
