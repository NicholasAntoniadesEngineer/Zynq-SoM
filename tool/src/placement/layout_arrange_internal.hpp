#pragma once

#include "schgen/layout_arrange.hpp"

#include "schgen/layout_construct.hpp"
#include "schgen/layout_sink.hpp"
#include "schgen/perf_config.hpp"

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
void moves_into(const Block& block, const Option& option, Point by, std::vector<Move>& out);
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

constexpr Nm floor_div(Nm a, Nm b) {
    const Nm q = a / b;
    return (a % b) < 0 ? q - 1 : q;
}

constexpr Nm ceil_div(Nm a, Nm b) {
    const Nm q = a / b;
    return (a % b) > 0 ? q + 1 : q;
}

inline void append_forbidden_spans(Box box, Box other, Nm pitch, Nm col_lo, Nm col_hi, Nm row_lo, Nm row_hi,
                                   std::vector<std::vector<std::pair<Nm, Nm>>>& col_forbid) {
    if (box.x0 >= box.x1 || box.y0 >= box.y1 || other.x0 >= other.x1 || other.y0 >= other.y1) return;
    const Nm c0 = std::max(col_lo, ceil_div(other.x0 - box.x1 + 1, pitch));
    const Nm c1 = std::min(col_hi, floor_div(other.x1 - box.x0 - 1, pitch));
    if (c0 > c1) return;
    const Nm r0 = std::max(row_lo, ceil_div(other.y0 - box.y1 + 1, pitch));
    const Nm r1 = std::min(row_hi, floor_div(other.y1 - box.y0 - 1, pitch));
    if (r0 > r1) return;
    for (Nm col = c0; col <= c1; ++col)
        col_forbid[static_cast<std::size_t>(col - col_lo)].emplace_back(r0, r1);
}

inline void collect_option_bodies(const Problem& problem, const Block& block, const Option& option,
                                  std::vector<Box>& top_bodies, std::vector<Box>& rear_bodies) {
    top_bodies.clear();
    rear_bodies.clear();
    for (std::size_t idx = 0; idx < block.members.size(); ++idx) {
        const std::size_t part = block.members[idx];
        const Part& item = problem.parts[part];
        if (item.module || item.core_exempt || item.part_class == PartClass::test_point) continue;
        const Pose& pose = option.poses[idx];
        (pose.face == Face::top ? top_bodies : rear_bodies).push_back(body_at(problem, part, pose));
    }
}

inline void build_option_forbidden(const Problem& problem, const Block& block, const Option& option,
                                   const std::optional<Box>& body, const std::vector<Box>& top_occ,
                                   const std::vector<Box>& rear_occ, Nm pitch, Nm col_lo, Nm col_hi,
                                   Nm row_lo, Nm row_hi, std::vector<Box>& top_bodies,
                                   std::vector<Box>& rear_bodies,
                                   std::vector<std::vector<std::pair<Nm, Nm>>>& col_forbid) {
    if (body) {
        for (const Box& box : option.top_boxes)
            append_forbidden_spans(box, *body, pitch, col_lo, col_hi, row_lo, row_hi, col_forbid);
    }
    collect_option_bodies(problem, block, option, top_bodies, rear_bodies);
    for (const Box& box : top_bodies)
        for (const Box& other : top_occ)
            append_forbidden_spans(box, other, pitch, col_lo, col_hi, row_lo, row_hi, col_forbid);
    for (const Box& box : rear_bodies)
        for (const Box& other : rear_occ)
            append_forbidden_spans(box, other, pitch, col_lo, col_hi, row_lo, row_hi, col_forbid);
}

template <typename Rank>
void emit_column_seats(std::size_t choice, const Option& option, Nm col, Nm row_lo, Nm row_hi, Nm pitch,
                       std::vector<std::pair<Nm, Nm>>& spans, const Rank& rank, std::vector<Seat>& seats) {
    const auto emit_range = [&](Nm start_row, Nm end_row) {
        for (Nm row = start_row; row <= end_row; ++row) {
            const Point by{col * pitch, row * pitch};
            const Box swept = shifted(option.swept, by);
            const std::optional<double> value = rank(swept);
            if (!value) continue;
            seats.push_back({*value, magnitude(by.x) + magnitude(by.y), choice, by});
        }
    };
    if (spans.empty()) {
        emit_range(row_lo, row_hi);
        return;
    }
    std::sort(spans.begin(), spans.end());
    Nm cursor = row_lo;
    for (const auto& [lo, hi] : spans) {
        if (lo > cursor) emit_range(cursor, std::min(lo - 1, row_hi));
        if (hi >= row_hi) return;
        if (hi + 1 > cursor) cursor = hi + 1;
    }
    if (cursor <= row_hi) emit_range(cursor, row_hi);
}

template <typename Rank>
std::vector<Seat> collect_block_seats(const Kernel& kernel, const std::vector<Block>& blocks,
                                      const std::vector<std::pair<std::size_t, Option>>& options, const Box& within,
                                      const Rank& rank, Nm pitch) {
    std::vector<Seat> seats;
    if (pitch <= 0) return seats;
    const Problem& problem = kernel.problem();
    const std::optional<Box> body = kernel.board().module_body;
    std::vector<char> moving(problem.parts.size(), 0);
    for (const Block& block : blocks)
        for (const std::size_t part : block.members) moving[part] = 1;
    std::vector<Box> top_occ, rear_occ, top_bodies, rear_bodies;
    for (std::size_t part = 0; part < problem.parts.size(); ++part) {
        if (moving[part] || kernel.parked(part)) continue;
        const Part& item = problem.parts[part];
        if (item.module || item.core_exempt || item.part_class == PartClass::test_point) continue;
        const Pose& pose = kernel.placement()[part];
        (pose.face == Face::top ? top_occ : rear_occ).push_back(body_at(problem, part, pose));
    }
    std::vector<std::vector<std::pair<Nm, Nm>>> col_forbid;
    for (std::size_t choice = 0; choice < options.size(); ++choice) {
        const Block& block = blocks[options[choice].first];
        const Option& option = options[choice].second;
        const Nm col_lo = ceil_div(within.x0 - option.swept.x0, pitch);
        const Nm col_hi = floor_div(within.x1 - option.swept.x1, pitch);
        const Nm row_lo = ceil_div(within.y0 - option.swept.y0, pitch);
        const Nm row_hi = floor_div(within.y1 - option.swept.y1, pitch);
        if (col_lo > col_hi || row_lo > row_hi) continue;
        const std::size_t col_count = static_cast<std::size_t>(col_hi - col_lo + 1);
        if (col_forbid.size() < col_count) col_forbid.resize(col_count);
        for (std::size_t c = 0; c < col_count; ++c) col_forbid[c].clear();
        build_option_forbidden(problem, block, option, body, top_occ, rear_occ, pitch, col_lo, col_hi,
                               row_lo, row_hi, top_bodies, rear_bodies, col_forbid);
        for (Nm col = col_lo; col <= col_hi; ++col)
            emit_column_seats(choice, option, col, row_lo, row_hi, pitch,
                              col_forbid[static_cast<std::size_t>(col - col_lo)], rank, seats);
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
