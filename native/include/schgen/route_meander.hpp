#pragma once

#include "schgen/route_board.hpp"

#include <array>
#include <cstddef>
#include <map>
#include <string>
#include <vector>

namespace schgen::route {

namespace constants {
inline constexpr NamedConstant meander_gap_w{"meander_gap_w", 3.0, "track widths", "source",
    "minimum edge-to-edge gap between adjacent parallel legs of a single-ended trombone meander in track widths to suppress self-crosstalk (3W rule, TI SNLA426 section 17)"};
inline constexpr NamedConstant meander_chamfer_w{"meander_chamfer_w", 1.5, "track widths", "source",
    "45-degree chamfer leg projection in track widths so every trombone meander corner is an exact 135-degree bend without acute or 90-degree stubs"};
inline constexpr NamedConstant meander_max_amp_w{"meander_max_amp_w", 12.0, "track widths", "policy",
    "maximum lateral excursion amplitude of a trombone meander wave in track widths"};
inline constexpr NamedConstant meander_end_margin_w{"meander_end_margin_w", 3.0, "track widths", "policy",
    "straight entry and exit margin preserved at each end of a meandered segment so adjacent bends, pads, and vias remain undisturbed"};
inline constexpr NamedConstant meander_max_rounds{"meander_max_rounds", 3, "rounds", "policy",
    "maximum length-matching rounds over the short members of a bus match group"};
inline constexpr NamedConstant meander_pair_gap_mult{"meander_pair_gap_mult", 3.0, "pair gaps", "source",
    "minimum outer-edge spacing between adjacent legs of a coupled differential-pair trombone meander in multiples of pair gap"};
inline constexpr NamedConstant meander_amp_shrink_steps{"meander_amp_shrink_steps", 6, "steps", "policy",
    "number of discrete amplitude backoff steps tried from target height down to minimum height when nearby obstacles restrict lateral excursion"};
inline constexpr NamedConstant meander_collinear_cos{"meander_collinear_cos", 0.999, "ratio", "policy",
    "minimum absolute direction cosine between two paired tracks treated as a coupled straight run eligible for inter-pair trombone meandering"};
inline constexpr std::array route_meander_registry{meander_gap_w, meander_chamfer_w, meander_max_amp_w, meander_end_margin_w, meander_max_rounds, meander_pair_gap_mult, meander_amp_shrink_steps, meander_collinear_cos};
}

struct BusMemberSkew {
    std::vector<int> nets;
    double length_before = 0;
    double length_after = 0;
    std::size_t waves = 0;
};

struct BusGroupSkew {
    std::string name;
    Nm tolerance = 0;
    double skew_before = 0;
    double skew_after = 0;
    bool matched = false;
    std::size_t waves = 0;
    double added_length = 0;
    std::vector<BusMemberSkew> members;
};

struct MeanderReport {
    std::size_t groups = 0;
    std::size_t matched_groups = 0;
    std::size_t waves = 0;
    double added_length = 0;
    std::vector<BusGroupSkew> group_skews;
    std::map<std::size_t, std::vector<std::size_t>> replaced;
};

double net_copper_length(const World& world, int net);
MeanderReport match_buses(World& world);

}
