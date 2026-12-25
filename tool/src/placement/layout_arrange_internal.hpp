#pragma once

#include "schgen/layout_arrange.hpp"

#include "schgen/layout_construct.hpp"
#include "schgen/layout_sink.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <functional>
#include <future>
#include <limits>
#include <map>
#include <numeric>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace schgen::layout::arrange_detail {

inline constexpr std::array<Side, edge_count> sides{Side::north, Side::south, Side::west, Side::east};
inline constexpr std::array<double, 3> block_shapes{0.7, 1.0, 1.5};
inline constexpr NamedConstant sheet_anchor_pull{
    "sheet_anchor_pull", 0.5, "ratio", "policy",
    "gentle pull weight anchoring an interior cluster toward edge-mounted connectors of its own sheet"};
[[maybe_unused]] inline constexpr std::array layout_arrange_local_registry{sheet_anchor_pull};

struct Cluster {
    std::string sheet;
    std::string name;
    std::vector<std::size_t> members;
    double area = 0;
};

struct Block {
    std::vector<std::size_t> members;
    std::vector<Pose> base;
};

struct Option {
    std::vector<Pose> poses;
    std::vector<Box> top_boxes;
    Box swept;
};

struct Seat {
    double rank = 0;
    Nm travel = 0;
    std::size_t option = 0;
    Point by;
};

struct Want {
    double x = 0;
    double y = 0;
    double pull = 0;
};

bool rides_the_outline(const Part& part);
bool pulls_net(const Problem& problem, std::size_t net_idx);
Nm magnitude(Nm value);
Box hull_of(const Kernel& kernel, const std::vector<std::size_t>& members);
std::map<std::string, std::vector<std::size_t>> sheet_anchors_of(const Kernel& kernel);
std::vector<Cluster> clusters_of(const Kernel& kernel, bool on_board);
Block as_placed(const Kernel& kernel, const std::vector<std::size_t>& members);
std::vector<Block> repacked(const Kernel& kernel, const std::vector<const Cluster*>& clusters);
std::vector<Option> options_of(const Kernel& kernel, const Block& block, Nm pitch);
std::vector<Move> moves_of(const Block& block, const Option& option, Point by);
std::string refusal(Kernel& kernel, const std::vector<Move>& moves);
Box beyond(const Box& outline, const Box& body, Side side);
Box strip_beside(const Box& outline, const Box& body, Side side);
std::vector<Box> repulsion_rivals(const Kernel& kernel, const std::vector<std::size_t>& members,
                                  const std::string& sheet);
double repulsion_cost(const Box& swept, const std::vector<Box>& rivals);
std::size_t ratsnest_crossings(const Kernel& kernel);
std::vector<std::vector<std::size_t>> build_cluster_nets(const Problem& problem, const std::vector<int>& cluster_of,
                                                         std::size_t cluster_count);
Want cluster_want(const Kernel& kernel, const std::vector<Cluster>& clusters, const std::vector<int>& cluster_of,
                  const std::vector<std::vector<std::size_t>>& cluster_nets,
                  const std::map<std::string, std::vector<std::size_t>>& sheet_anchors, std::size_t index);

bool seat_less(const Seat& a, const Seat& b);
bool try_seat_direct(Kernel& kernel, const std::vector<Block>& blocks,
                     const std::vector<std::pair<std::size_t, Option>>& options, std::vector<Seat> seats,
                     std::size_t tries, std::string* why);
bool try_seat_by_turn(Kernel& kernel, const std::vector<Block>& blocks,
                      const std::vector<std::pair<std::size_t, Option>>& options, std::vector<Seat> seats,
                      std::size_t tries, std::string* why);

inline bool option_hits_occupied(const Problem& problem, const Block& block, const Option& option, Point by,
                                 const std::vector<Box>& top_occ, const std::vector<Box>& rear_occ) {
    for (std::size_t idx = 0; idx < block.members.size(); ++idx) {
        const std::size_t part = block.members[idx];
        const Part& item = problem.parts[part];
        if (item.module || item.core_exempt || item.part_class == PartClass::test_point) continue;
        Pose pose = option.poses[idx];
        pose.at = shifted(pose.at, by);
        const Box box = body_at(problem, part, pose);
        const auto& occ = pose.face == Face::top ? top_occ : rear_occ;
        for (const Box& other : occ)
            if (overlaps(box, other)) return true;
    }
    return false;
}

template <typename Rank>
std::vector<Seat> collect_block_seats(const Kernel& kernel, const std::vector<Block>& blocks,
                                      const std::vector<std::pair<std::size_t, Option>>& options, const Box& within,
                                      const Rank& rank, Nm pitch) {
    const Problem& problem = kernel.problem();
    const std::optional<Box> body = kernel.board().module_body;
    std::vector<char> moving(problem.parts.size(), 0);
    for (const Block& block : blocks)
        for (const std::size_t part : block.members) moving[part] = 1;
    std::vector<Box> top_occ, rear_occ;
    for (std::size_t part = 0; part < problem.parts.size(); ++part) {
        if (moving[part] || kernel.parked(part)) continue;
        const Part& item = problem.parts[part];
        if (item.module || item.core_exempt || item.part_class == PartClass::test_point) continue;
        const Pose& pose = kernel.placement()[part];
        (pose.face == Face::top ? top_occ : rear_occ).push_back(body_at(problem, part, pose));
    }
    std::vector<Seat> seats;
    for (std::size_t choice = 0; choice < options.size(); ++choice) {
        const Block& block = blocks[options[choice].first];
        const Option& option = options[choice].second;
        const Nm first_x = (within.x0 - option.swept.x0) / pitch;
        const Nm last_x = (within.x1 - option.swept.x1) / pitch;
        const Nm first_y = (within.y0 - option.swept.y0) / pitch;
        const Nm last_y = (within.y1 - option.swept.y1) / pitch;
        for (Nm column = first_x; column <= last_x; ++column)
            for (Nm row = first_y; row <= last_y; ++row) {
                const Point by{column * pitch, row * pitch};
                const Box swept = shifted(option.swept, by);
                if (!inside(swept, within)) continue;
                const std::optional<double> value = rank(swept);
                if (!value) continue;
                if (body && std::any_of(option.top_boxes.begin(), option.top_boxes.end(),
                                        [&](const Box& box) { return overlaps(shifted(box, by), *body); }))
                    continue;
                if (option_hits_occupied(problem, block, option, by, top_occ, rear_occ)) continue;
                seats.push_back({*value, magnitude(by.x) + magnitude(by.y), choice, by});
            }
    }
    return seats;
}

template <typename Rank>
bool seat_block(Kernel& kernel, const std::vector<Block>& blocks, const Box& within, const Rank& rank,
                bool by_airwire, std::size_t tries, std::string* why,
                Nm pitch = static_cast<Nm>(constants::arrange_pitch.value)) {
    std::vector<std::pair<std::size_t, Option>> options;
    for (std::size_t block = 0; block < blocks.size(); ++block)
        for (Option& option : options_of(kernel, blocks[block], pitch)) options.emplace_back(block, std::move(option));
    std::vector<Seat> seats = collect_block_seats(kernel, blocks, options, within, rank, pitch);
    return by_airwire ? try_seat_by_turn(kernel, blocks, options, std::move(seats), tries, why)
                      : try_seat_direct(kernel, blocks, options, std::move(seats), tries, why);
}

Nm make_room(Kernel& kernel, const SqueezeOptions& options, const std::vector<Cluster>& clusters,
             const std::array<bool, edge_count>& kept);
ArrangePlan evacuate(Kernel& kernel, const std::vector<Cluster>& clusters, const std::array<bool, edge_count>& kept);
std::size_t tighten(Kernel& kernel, const std::vector<Cluster>& clusters);

}
