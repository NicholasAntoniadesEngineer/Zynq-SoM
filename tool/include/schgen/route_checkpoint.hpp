#pragma once

#include "schgen/route_board.hpp"
#include "schgen/route_global.hpp"
#include "schgen/route_run.hpp"
#include "schgen/route_search.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace schgen::route {

namespace constants {
inline constexpr NamedConstant checkpoint_format_version{"checkpoint_format_version", 1, "version", "definition",
    "binary format version of SGRC lossless routing checkpoints"};
inline constexpr std::array route_checkpoint_registry{checkpoint_format_version};
}

inline constexpr std::string_view checkpoint_magic{"SGRC"};
inline constexpr std::string_view memory_checkpoint_prefix{"memory:"};

struct CheckpointKeep {
    std::size_t state_idx = 0;
    std::size_t terminal_idx = 0;
    bool probed = false;
    std::vector<Item> witness = {};
    Box reach = {};
    std::size_t exhausted_probes = 0;
};

struct CheckpointLaid {
    std::vector<std::size_t> items = {};
    double length = 0;
    std::size_t vias = 0;
    bool coupled = false;
    std::vector<std::size_t> trunk_items = {};
};

struct CheckpointState {
    int net = no_net;
    std::string net_name = {};
    std::size_t term_count = 0;
    std::vector<std::size_t> items = {};
    std::vector<char> done = {};
    NetOutcome outcome = {};
    std::vector<int> walls = {};
    std::size_t crossing = 0;
    std::optional<Path> through = {};
    std::size_t through_terminal = 0;
    std::vector<std::vector<std::size_t>> stubs = {};
    bool coupled = false;
    std::string tried = {};
    std::vector<std::vector<std::size_t>> drops = {};
    std::vector<char> leans = {};
    std::vector<std::size_t> wall_items = {};
    std::vector<CheckpointLaid> paths = {};
    std::vector<std::vector<std::size_t>> sensed = {};
    std::vector<char> held = {};
    bool resumed = false;
    bool planned_rail = false;
    bool kelvin_coupled = false;
    double sensed_length = 0;
    std::size_t sensed_vias = 0;
};

struct RouteCheckpoint {
    RouteStage stage = RouteStage::start;
    std::uint64_t order = 0;
    std::size_t board_fixed_count = 0;
    std::size_t board_nets_count = 0;
    std::size_t board_layers_count = 0;
    std::size_t fixed_watermark = 0;
    std::vector<Item> items = {};
    std::vector<CheckpointState> states = {};
    std::vector<Lane> lanes = {};
    bool has_keeper = false;
    std::vector<CheckpointKeep> keeper_keeps = {};
    std::size_t keeper_held = 0;
    std::size_t keeper_opened = 0;
    std::vector<std::string> keeper_notes = {};
    std::vector<char> settled = {};
    bool has_global = false;
    GlobalGuide global_guide = {};
    GlobalReport global_report = {};
    bool has_congestion = false;
    std::vector<double> tolls = {};
    CongestionMap congestion = {};
    RunReport report = {};
};

void save_route_checkpoint(const std::string& path, const RouteCheckpoint& ckpt);
RouteCheckpoint load_route_checkpoint(const std::string& path);
std::pair<RouteStage, std::uint64_t> peek_route_checkpoint_header(const std::string& path);
bool is_memory_route_checkpoint(const std::string& path);
std::string allocate_memory_route_checkpoint_key();
void release_memory_route_checkpoint(const std::string& key);
void tag_memory_route_checkpoint_board(const std::string& key, std::size_t board_size, std::size_t board_hash);
bool memory_route_checkpoint_matches_board(const std::string& key, std::size_t board_size, std::size_t board_hash);

}
