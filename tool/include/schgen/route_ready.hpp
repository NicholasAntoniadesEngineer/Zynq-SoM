#pragma once

#include "schgen/json.hpp"
#include "schgen/route_run.hpp"

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

namespace schgen::route {

namespace constants {
inline constexpr NamedConstant heavy_listed{"heavy_listed", 8, "nets", "policy",
    "nets named in the heavy-current figure of the route readiness report, the largest track area first; measured 2026-12-02, the motor carrier has ten nets with stated current off their plane and the carrier four, so the list shows the ones whose track area matters without the trickle nets"};
inline constexpr NamedConstant blockers_listed{"blockers_listed", 6, "items", "policy",
    "items named for each pad the route readiness check finds shut in, those the search from the pad met; enough to see which parts or copper close it without listing every pad of a dense part"};
inline constexpr NamedConstant per_cent{"per_cent", 100, "ratio", "definition", "parts in a hundred, to print a share of the board area as a percentage"};
inline constexpr NamedConstant straddle_most{"straddle_most", 1, "pins", "measured",
    "most pins that may stand between the two pins of a pair in their row before the board fails: the router gives each such pin its via first and lays the pair across it. Measured 2026-12-02 on the carrier (run c2, pairs stage alone): FMC_LA09 on J24001 pins 80 and 84, one pin between, was laid coupled; FMC_LA08 on pins 74 and 92, eight pins between, was not. No pair with two to seven pins between has been seen, so the gate holds at the count shown to work"};
inline constexpr std::array route_ready_registry{heavy_listed, blockers_listed, per_cent, straddle_most};
}

struct SplitPair {
    std::string pair, part, first_pin, second_pin;
    Nm apart = 0;
    bool same_row = false;
    std::size_t between = 0;
    bool hard() const { return !same_row || between > static_cast<std::size_t>(constants::straddle_most.value); }
};

struct ShutPad {
    std::string pin, net;
    bool planned = false, apart = false;
    std::vector<std::string> blockers;
};

struct HeavyNet {
    std::string net;
    double amps = 0;
    Nm width = 0;
    double length = 0, area = 0, share = 0;
    std::size_t pins = 0;
};

struct HeavyCheck {
    std::vector<HeavyNet> nets;
    double area = 0, board_area = 0;
    std::string report;
    double share() const { return board_area > 0 ? area / board_area * constants::per_cent.value : 0; }
};

struct Readiness {
    std::vector<SplitPair> split;
    std::vector<ShutPad> shut, laned;
    std::vector<std::string> unsettled;
    std::size_t searched = 0, pairs = 0, coupled = 0;
    double overuse = 0;
    std::vector<std::string> crowded;
    HeavyCheck heavy;
    double pairs_seconds = 0, ways_seconds = 0;
    std::string report;
    std::string pairs_checkpoint_path = {};
    std::shared_ptr<const void> pairs_checkpoint_lease = {};
    std::size_t findings() const {
        return static_cast<std::size_t>(std::count_if(split.begin(), split.end(), [](const SplitPair& pair) { return pair.hard(); })) + shut.size();
    }
    bool ready() const { return findings() == 0; }
};

std::vector<SplitPair> split_pairs(const World& world);
struct Ways {
    std::vector<ShutPad> shut, laned;
    std::vector<std::string> unsettled;
    std::size_t searched = 0;
};

Ways ways_out(const World& world, const World& planned, const SearchSetup& setup, const std::vector<int>& joined, const std::vector<Lane>& lanes, const std::vector<TerminalState>& reached, std::size_t threads = 1);
std::vector<HeavyNet> heavy_nets(const World& world);
HeavyCheck heavy_check(const World& world);
HeavyCheck heavy_check(const std::string& board_text, const JsonNode& project, const RunSetup& setup);
struct ReadyOptions {
    std::size_t threads = 1;
    bool pairs_only = false;
    bool ways_only = false;
    std::string checkpoint_in = {};
    bool capture_pairs_checkpoint = true;
};

Readiness route_ready(const Board& board, const RunSetup& setup, std::size_t threads = 1);
Readiness route_ready(const std::string& board_text, const JsonNode& project, const RunSetup& setup, std::size_t threads = 1);
Readiness route_ready(const Board& board, const RunSetup& setup, const ReadyOptions& options);
Readiness route_ready(const std::string& board_text, const JsonNode& project, const RunSetup& setup, const ReadyOptions& options);

}
