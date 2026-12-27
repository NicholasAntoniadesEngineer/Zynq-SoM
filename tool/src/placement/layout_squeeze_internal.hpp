#pragma once

#include "schgen/layout_squeeze.hpp"

#include "schgen/layout_arrange.hpp"
#include "schgen/layout_sink.hpp"
#include "schgen/perf_config.hpp"

#include <algorithm>
#include <array>
#include <deque>
#include <future>
#include <map>
#include <numeric>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace schgen::layout::squeeze_detail {

struct RingSet {
    std::vector<Point> near;
    std::vector<Point> far;
    std::vector<Point> wide;
};

struct Faller {
    std::size_t unit = 0;
    Nm centre = 0;
    bool near_edge = false;
};

struct SettleQueue {
    std::deque<std::size_t> fresh;
    std::deque<std::size_t> held;
    std::vector<char> queued;
    std::vector<char> stuck;
};

Point inward(Side side);
Board shrunk(Board board, Side side, Nm step);
std::vector<Point> ring(Nm pitch, Nm reach, Point in);

class MoveCheckpoint {
public:
    MoveCheckpoint(Kernel& kernel, std::vector<Move> orig, bool fast);
    void revert();
    void refresh(std::vector<Move> orig);

private:
    Kernel& kernel_;
    bool fast_ = false;
    std::vector<Move> orig_;
    std::optional<Snapshot> before_;
};

class Squeezer {
public:
    Squeezer(Kernel& kernel, const SqueezeOptions& options);

    SqueezeReport run();
    bool widen(Side side, Nm by);
    std::size_t separate(Breach kind);
    bool legalise(std::string& blocker);
    bool open(Side side, Nm by);

private:
    void init_rings();
    void init_taps();

    bool take_step(Attempt& attempt);
    bool take_scale(Attempt& attempt);
    std::vector<Move> scale_unit_moves(bool along_x, Nm pivot, Nm span, Nm step, Nm low_shift, Nm high_shift);
    bool carry_edge(Attempt& attempt);
    void append_corner_moves(std::vector<Move>& moves) const;

    Nm pivot_of(bool along_x) const;
    std::optional<Side> unit_edge_side(std::size_t unit) const;
    const std::vector<Point>& effective_offsets(std::size_t unit, const std::vector<Point>& offsets) const;
    bool waiting(std::size_t unit) const;
    bool unit_reserve_free(std::size_t unit) const;
    std::vector<Move> unit_poses(std::size_t unit) const;
    std::vector<Move> carried(std::size_t unit, Point by) const;
    void carried_into(std::size_t unit, Point by, std::vector<Move>& out) const;

    bool reseat_tap(std::size_t part);
    std::vector<std::size_t> park_free_taps();
    std::vector<Faller> collect_fallers(bool along_x, Nm pivot, Nm edge_margin) const;
    std::size_t fall_unit(const Faller& faller, bool along_x, Nm pivot, Nm wire_slack);
    bool reseat_parked_taps(const std::vector<std::size_t>& parked_taps, const Snapshot& pre_fall);
    std::size_t fall(bool along_x);

    bool move_part_from(std::size_t part, Point anchor, const std::vector<Point>& offsets, bool try_turns = false);
    bool move_part_near_owner(std::size_t part, const std::vector<Point>& offsets);
    bool move_part(std::size_t part, const std::vector<Point>& offsets, bool try_turns = false);
    bool move_unit_translate(std::size_t unit, const std::vector<Point>& offsets);
    bool move_unit_rotate(std::size_t unit, const std::vector<Point>& offsets);
    bool slide_edge_unit(std::size_t unit);
    bool move_unit(std::size_t unit, const std::vector<Point>& raw_offsets);
    std::optional<std::vector<std::size_t>> push_unit(std::size_t unit, const std::vector<Point>& raw_offsets);
    std::optional<std::vector<std::size_t>> push_part(std::size_t part, const std::vector<Point>& offsets,
                                                      bool try_turns = false);
    bool eject(std::size_t unit, std::size_t depth, std::vector<char>& busy, const std::vector<Point>& raw_offsets,
               std::size_t& budget);
    bool eject_part_from(std::size_t part, Point anchor, std::size_t depth, std::vector<char>& busy,
                         const std::vector<Point>& offsets, std::size_t& budget, bool try_turns = false);
    bool eject_part_near_owner(std::size_t part, const std::vector<Point>& offsets);
    bool eject_part(std::size_t part, std::size_t depth, std::vector<char>& busy, const std::vector<Point>& offsets,
                    std::size_t& budget, bool try_turns = false);

    std::string pinned(std::size_t part, const std::vector<Point>& offsets);
    std::string named(const Violation& violation) const;
    bool try_free_breach(std::size_t part, const Violation& breach, const RingSet& ring_set, Attempt& attempt);
    bool try_rehome_breach(std::size_t mover, Nm step, const RingSet& ring_set);
    bool try_reseat_stub_breach(std::size_t part, const Violation& breach, Attempt& attempt);
    bool enqueue_part(std::size_t part, SettleQueue& queue) const;
    void settle_part(std::size_t part, const RingSet& ring_set, SettleQueue& queue, Attempt& attempt);
    bool settle(Attempt& attempt);

    Kernel& kernel_;
    const Problem& problem_;
    SqueezeOptions options_;
    Bundles bundles_;
    std::array<RingSet, edge_count + 1> rings_;
    std::vector<Point> tangent_x_;
    std::vector<Point> tangent_y_;
    std::vector<std::optional<std::size_t>> tap_of_;
    std::vector<char> free_tap_;
    std::vector<char> settled_;
    std::vector<char> settled_parts_;
};

}
