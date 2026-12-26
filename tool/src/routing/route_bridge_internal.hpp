#pragma once

#include "schgen/route_bridge.hpp"
#include "schgen/route_check.hpp"
#include "schgen/route_power.hpp"
#include "schgen/route_ready.hpp"

#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace schgen::route::bridge_detail {

struct TrackedRail {
    std::string pin;
    double amps = 0;
    Nm pour = 0, track = 0;
};

struct TrackLaying {
    bool tried = false;
    std::vector<Item> copper;
    std::vector<Item> sense;
    std::vector<Item> held;
    std::vector<NetOutcome> nets;
    std::set<int> sensed;
    std::set<int> leading_used;
    bool deferred_senses = false;
    int refused = no_net;
    std::string why;
    double seconds = 0;
};

struct PreSensed {
    Board board;
    std::set<int> sensing;
    std::vector<NetOutcome> run_nets;
    std::vector<Item> sense_items;
    std::optional<Board> sensed_board;
};

std::string slurp(const std::string& path);
std::string copper_into(const std::string& board_text, const Board& board, const std::vector<Item>& copper, const std::string& family);
PlanRules pour_rules(const std::string& board_text, bool pad_vias);
std::string with_regions(const std::string& board_text, const Board& board, const PowerPlan& plan);
int explain(const World& world, const RunSetup& setup, const std::string& owner);
RoutedBoard route_once(const std::string& board_text, const JsonNode& project, const RunSetup& setup);

Board loaded_board(const std::string& text, const JsonNode& project, const RunSetup& setup);
PreSensed build_pre_sensed(const std::string& planned, const JsonNode& project, const RunSetup& setup);
std::string own_fault(const CheckReport& bare, const std::string& handed, const JsonNode& project, const RunSetup& setup);
std::string with_laid(const std::string& planned, const Board& board, const TrackLaying& laying);
TrackLaying laid_in_order(const std::string& planned, const Board& board, const JsonNode& project, const RunSetup& setup, const std::map<int, TrackedRail>& off, std::set<int>& leading,
                          const PreSensed* pre_sensed = nullptr, const std::vector<Item>& extra_held_senses = {}, bool prefer_defer = false);
TrackLaying lay_tracks_with(const std::string& planned, const Board& board, const JsonNode& project, const RunSetup& setup, const std::map<int, TrackedRail>& off, const std::vector<Item>& extra_held,
                            const std::vector<Item>& extra_held_senses = {}, const std::set<int>& seed_leading = {}, bool seed_defer = false);
TrackLaying lay_tracks(const std::string& planned, const JsonNode& project, const RunSetup& setup, const std::map<int, TrackedRail>& off, const std::vector<Item>& extra_held = {},
                       const std::vector<Item>& extra_held_senses = {}, const std::set<int>& seed_leading = {}, bool seed_defer = false);
std::vector<Item> shut_corridor_witness(const Board& base_board, const World& base_world, const RunSetup& setup, const ShutPad& shut,
                                        const std::vector<Item>* prefer_avoid = nullptr);
bool any_shut_still_blocked(const std::string& board_text, const JsonNode& project, const RunSetup& setup, const std::vector<ShutPad>& shut);

}
