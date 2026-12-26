#pragma once

#include "schgen/json.hpp"
#include "schgen/route_ready.hpp"
#include "schgen/route_run.hpp"
#include "schgen/sexpr.hpp"

#include <map>
#include <optional>
#include <string>
#include <vector>

namespace schgen::route {

struct ReadNotes {
    std::size_t footprints = 0, pads = 0, tracks = 0, vias = 0, planes = 0, keepouts = 0;
    std::vector<std::string> approximated;
};

Board board_from_pcb(const Sexpr& pcb, const JsonNode& project, ReadNotes* notes = nullptr);
RunSetup read_setup(const JsonNode& root);
std::string setup_text(const RunSetup& setup);
void keep_to_layers(Board& board, const RunSetup& setup);
void state_currents(Board& board, const std::map<std::string, double>& amps);
void state_references(Board& board, const std::vector<std::string>& names);
void state_taps(Board& board, const std::map<std::string, std::string>& taps);
std::string with_copper(const std::string& board_text, const Board& board, const std::vector<Item>& copper);
struct PourOptions {
    std::optional<std::uint64_t> single_seed = std::nullopt;
    bool bare_check_only = false;
    bool stop_after_pour = false;
    bool skip_route_ready = false;
    std::vector<std::string> force_moved = {};
    std::vector<std::string> force_poured = {};
};

struct RailPours {
    std::string board_text, report;
    bool ample = true;
    std::uint64_t power_seed = 0;
    std::size_t tried = 0, asked = 0;
    Nm missing = 0;
    std::string outcome;
    std::optional<Readiness> ready = {};
    std::string timing = {};
    std::vector<std::string> tracked_rails = {}, moved_rails = {}, poured_rails = {}, off_rails = {};
    const std::string& pairs_checkpoint_path() const {
        static const std::string empty;
        return ready ? ready->pairs_checkpoint_path : empty;
    }
};

RailPours pour_rails(const std::string& board_text, const JsonNode& project, const std::vector<std::string>& layer_names, const std::string& rail_class, const RunSetup& setup, std::size_t power_seeds, std::size_t threads);
RailPours pour_rails(const std::string& board_text, const JsonNode& project, const std::vector<std::string>& layer_names, const std::string& rail_class, const RunSetup& setup, std::size_t power_seeds, std::size_t threads, const PourOptions& options);
struct RoutedBoard {
    std::string board_text, report, left;
    bool complete = false, stopped = false;
    std::size_t open = 0, faults = 0, order = 0;
    double length = 0;
    std::string scorecard = {};
};

RoutedBoard route_board(const std::string& board_text, const JsonNode& project, const RunSetup& setup);
bool routed_better(const RoutedBoard& one, const RoutedBoard& two);
std::size_t kept_route(const std::vector<RoutedBoard>& routed, std::size_t orders);
RoutedBoard check_board(const std::string& board_text, const JsonNode& project, const RunSetup& setup);
std::optional<int> run_route_command(int argc, char** argv);

}
