#pragma once

#include "schgen/route_board.hpp"

#include <string>
#include <vector>

namespace schgen::route {

namespace constants {
inline constexpr NamedConstant split_probe{"split_probe", 100000, "nm", "policy",
    "spacing of the points along a track at which the check asks which pour of the reference plane lies under it; a fifth of the narrowest gap the power plan leaves between two pours, so no crossing is stepped over"};
inline constexpr std::array route_check_registry{split_probe};
}

struct CheckReport {
    std::vector<std::string> shorts, clearances, holes, edges, keepouts, opens, strays, splits, starved, taps, pours, padded;
    std::size_t items = 0, nets = 0, joined = 0;
    bool capped = false;
    bool ok() const {
        return shorts.empty() && clearances.empty() && holes.empty() && edges.empty() && keepouts.empty() && opens.empty() && strays.empty() && splits.empty() && starved.empty() &&
               taps.empty() && pours.empty() && (capped || padded.empty());
    }
    std::string summary() const;
};

CheckReport verify(const Board& board, const std::vector<Item>& copper);
Nm carry_width(const Board& board, const Item& track, double amps);

}
