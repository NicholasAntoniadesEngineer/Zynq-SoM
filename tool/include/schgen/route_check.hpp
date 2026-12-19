#pragma once

#include "schgen/route_board.hpp"
#include "schgen/route_islands.hpp"

#include <array>
#include <map>
#include <string>
#include <vector>

namespace schgen::route {

namespace constants {
inline constexpr NamedConstant split_probe{"split_probe", 100000, "nm", "policy",
    "spacing of the points along a track at which the check asks which pour of the reference plane lies under it; a fifth of the narrowest gap the power plan leaves between two pours, so no crossing is stepped over"};
inline constexpr NamedConstant split_ratio_eps{"split_ratio_eps", 1e-9, "ratio", "policy",
    "floating-point tolerance when verifying combined parallel plane capacity sum_L (w_L / W_req,L) >= 1.0"};
inline constexpr NamedConstant pair_via_symmetry_reach{"pair_via_symmetry_reach", 2500000, "nm", "policy",
    "maximum centre-to-centre spacing between paired P/N layer-change vias before flagging differential-pair transition asymmetry"};
inline constexpr std::array route_check_registry{split_probe, split_ratio_eps, pair_via_symmetry_reach};
}

struct CheckReport {
    std::vector<std::string> shorts, clearances, holes, edges, keepouts, opens, strays, splits, starved, taps, pours, padded, bus_skews, pair_asymmetry;
    std::size_t items = 0, nets = 0, joined = 0;
    bool capped = false;
    bool ok() const {
        return shorts.empty() && clearances.empty() && holes.empty() && edges.empty() && keepouts.empty() && opens.empty() && strays.empty() && splits.empty() && starved.empty() &&
               taps.empty() && pours.empty() && (capped || padded.empty());
    }
    std::size_t faults() const {
        return shorts.size() + clearances.size() + holes.size() + edges.size() + keepouts.size() + opens.size() + strays.size() + splits.size() + starved.size() + taps.size() + pours.size() +
               (capped ? 0 : padded.size());
    }
    std::string summary() const;
};

struct PourLoad {
    int net = no_net;
    double amps = 0;
    std::vector<std::string> pins = {};
    std::vector<const Item*> drills = {};
    std::vector<const Item*> pads = {};
};

struct PourFinding {
    int net = no_net;
    bool measured = true;
    double amps = 0;
    Nm has = 0, needs = 0;
    std::vector<Point> neck = {};
    std::string text;
};

struct ChangeShortfall {
    std::vector<std::size_t> vias = {};
    double amps = 0;
    std::size_t needs = 0;
};

std::vector<ChangeShortfall> short_changes(const Board& board, const std::vector<const Item*>& items, const std::vector<std::vector<std::size_t>>& touching, const std::vector<double>& amps);
std::vector<PourLoad> pour_loads(const Board& board, const std::vector<const Item*>& joined);
std::vector<PourFinding> judge_pours(const Board& board, std::size_t layer, const Islands& islands, const std::vector<PourLoad>& loads);
std::vector<PourFinding> judge_pours(const Board& board, std::size_t layer, const Islands& islands, const std::vector<PourLoad>& loads, const std::map<int, double>& shares);
std::vector<PourFinding> judge_pours_stack(const Board& board, const std::vector<std::size_t>& layers, const std::vector<const Islands*>& islands, const std::vector<PourLoad>& loads, const std::vector<const Item*>& drilled);
CheckReport verify(const Board& board, const std::vector<Item>& copper);
std::string scorecard_json(const CheckReport& report);
Nm carry_width(const Board& board, const Item& track, double amps);

}
