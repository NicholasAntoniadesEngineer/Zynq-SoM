#pragma once

#include "schgen/route_guard.hpp"

#include "schgen/route_ampacity.hpp"
#include "schgen/route_check.hpp"
#include "schgen/route_pair.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

namespace schgen::route {

namespace guard_detail {

inline constexpr std::int32_t none = -1;
inline constexpr std::array<Nm, 4> step_x{1, 0, -1, 0}, step_y{0, 1, 0, -1};
inline constexpr std::uint8_t dir_none = 2u + 2u;
inline constexpr std::uint8_t dir_n = 2u + 1u;
inline constexpr std::uint8_t dir_mask = static_cast<std::uint8_t>((std::uint8_t{1} << (2u + 1u)) - 1u);
inline constexpr std::uint8_t cell_open = static_cast<std::uint8_t>(std::uint8_t{1} << (2u + 1u));
inline constexpr std::uint8_t cell_used = static_cast<std::uint8_t>(cell_open << 1u);
inline constexpr std::uint8_t cell_lim_start = static_cast<std::uint8_t>(cell_used << 1u);
inline constexpr std::uint8_t cell_lim_end = static_cast<std::uint8_t>(cell_lim_start << 1u);
inline constexpr std::uint8_t cell_sink = static_cast<std::uint8_t>(cell_lim_end << 1u);
inline constexpr std::uint8_t role_feed = 1u;
inline constexpr std::uint8_t role_draw = 2u;
inline constexpr std::uint8_t role_anchor = static_cast<std::uint8_t>(std::uint8_t{1} << 2u);
inline constexpr std::size_t touch_mask_overflow = static_cast<std::size_t>(std::numeric_limits<std::uint64_t>::digits - 1);
inline constexpr std::uint64_t touch_overflow_bit = std::uint64_t{1} << touch_mask_overflow;

inline constexpr std::uint64_t touch_bit(std::size_t index) {
    return std::uint64_t{1} << (index < touch_mask_overflow ? index : touch_mask_overflow);
}

inline std::uint8_t dir_from_delta(std::ptrdiff_t delta, std::ptrdiff_t span) {
    if (delta == 1) return 0u;
    if (delta == span) return 1u;
    if (delta == -1) return 2u;
    return dir_n;
}

inline bool drilled_item(const Item& item) {
    return item.kind != ItemKind::keepout && (item.drill > 0 || item.first != item.last);
}

inline double drill_amps(const Item& item, Nm fallback_drill) {
    const Nm drill = item.drill > 0 ? item.drill : fallback_drill;
    return drill > 0 ? via_amps(drill) : 0.0;
}

inline std::size_t cells_for(Nm width, Nm step) {
    return static_cast<std::size_t>((width + step - 1) / step);
}

inline Nm floor_of(Nm value, Nm by) {
    return value >= 0 ? value / by : -((-value + by - 1) / by);
}

inline std::array<std::ptrdiff_t, 4> grid_offsets(Nm columns) {
    const std::ptrdiff_t cols = static_cast<std::ptrdiff_t>(columns);
    return {1, cols, -1, -cols};
}

inline std::uint32_t next_epoch(std::vector<std::uint32_t>& stamps, std::uint32_t& epoch, std::size_t needed) {
    if (stamps.size() < needed) {
        stamps.assign(needed, 0);
        epoch = 0;
    }
    if (++epoch == 0) {
        std::fill(stamps.begin(), stamps.end(), 0);
        epoch = 1;
    }
    return epoch;
}

inline bool window_covers(const Box& outer, const Box& inner) {
    return outer.x0 <= inner.x0 && outer.y0 <= inner.y0 && outer.x1 >= inner.x1 && outer.y1 >= inner.y1;
}

struct LocalGridBox {
    Nm lc = 0;
    Nm lr = 0;
    Nm hc = -1;
    Nm hr = -1;
    std::size_t wide = 0;
    std::size_t tall = 0;
    std::size_t span = 0;
};

}

struct GuardDetail {
    using CutKind = PourGuard::CutKind;
    using ParallelLeg = PourGuard::ParallelLeg;
    using ParallelGroup = PourGuard::ParallelGroup;
    using Judge = PourGuard::Judge;
    using Pin = PourGuard::Pin;
    using Join = PourGuard::Join;
    using Flow = PourGuard::Flow;
    using Hole = PourGuard::Hole;
    using ParallelSiteKey = PourGuard::ParallelSiteKey;
    using ParallelHoleKey = PourGuard::ParallelHoleKey;
    using ParallelGroupKey = PourGuard::ParallelGroupKey;
    using Site = PourGuard::Site;
    using CutDigest = PourGuard::CutDigest;
    using DigestCut = PourGuard::DigestCut;
    using ParallelRejectCore = PourGuard::ParallelRejectCore;
    using BlockVerdict = PourGuard::BlockVerdict;
    using Tile = PourGuard::Tile;
    using Pour = PourGuard::Pour;
    using Overlay = PourGuard::Overlay;
    using Mark = PourGuard::Mark;
    using Scratch = PourGuard::Scratch;
    using GroupKey = std::tuple<int, CutKind, std::size_t>;
    using GroupMemberMap = std::map<GroupKey, std::vector<std::pair<std::size_t, std::size_t>>>;

    static void note_tile_extent(Tile& tile, const Box& box, Nm radius) {
        const bool was_empty = tile.verdicts.empty() && tile.block_safe.empty() && tile.digest_cuts.empty();
        tile.centres = was_empty ? box : layout::united(tile.centres, box);
        tile.radius = was_empty ? radius : std::max(tile.radius, radius);
    }

    static double leg_cu_ratio(const Pour& pour, const Judge& judge, const ParallelLeg& leg) {
        return leg.full_need > 0 ? static_cast<double>(judge.flow) * static_cast<double>(pour.picture.step) / static_cast<double>(leg.full_need) : 0.0;
    }

    template <typename Fn>
    static bool for_each_touched_judge(const Pour& pour, std::uint64_t touched, Fn&& fn) {
        std::uint64_t low = touched & ~guard_detail::touch_overflow_bit;
        while (low != 0) {
            const std::size_t ji = static_cast<std::size_t>(__builtin_ctzll(low));
            low &= low - 1;
            if (!fn(pour.judges[ji])) return false;
        }
        if ((touched & guard_detail::touch_overflow_bit) != 0) {
            for (std::size_t ji = guard_detail::touch_mask_overflow; ji < pour.judges.size(); ++ji)
                if (!fn(pour.judges[ji])) return false;
        }
        for (const Judge& mj : pour.merged_judges)
            if (!fn(mj)) return false;
        return true;
    }

    static std::vector<std::size_t> marked(const IslandPicture& picture, const Shape& shape, Nm within);
    static double distance_to(Point at, const Box& box);
    static double min_distance_to_boxes(Point at, const std::vector<Box>& boxes);

    static const World& world(const PourGuard& guard) { return guard.world_; }
    static bool verify(const PourGuard& guard) { return guard.verify_; }
    static std::vector<Pour>& pours(const PourGuard& guard) { return guard.pours_; }
    static std::vector<ParallelGroup>& groups(const PourGuard& guard) { return guard.groups_; }
    static std::vector<ParallelGroup>& merged_groups(const PourGuard& guard) { return guard.merged_groups_; }
    static Scratch& scratch(const PourGuard& guard) { return guard.scratch_; }
    static const std::unordered_set<int>& parallel_nets(const PourGuard& guard) { return guard.parallel_nets_; }
    static std::unordered_map<ParallelGroupKey, bool, PourGuard::ParallelGroupHash>& parallel_group_verdicts(const PourGuard& guard) { return guard.parallel_group_verdicts_; }
    static std::unordered_map<CutDigest, bool, PourGuard::CutDigestHash>& parallel_digest_cuts(const PourGuard& guard) { return guard.parallel_digest_cuts_; }
    static std::vector<ParallelRejectCore>& parallel_reject_cores(const PourGuard& guard) { return guard.parallel_reject_cores_; }
    static std::vector<std::size_t>& group_cells_scratch(const PourGuard& guard) { return guard.group_cells_scratch_; }
    static ParallelGroupKey& parallel_group_key_scratch(const PourGuard& guard) { return guard.parallel_group_key_scratch_; }

    static bool touches_pour(const PourGuard& guard, const Pour& pour, const Item& drilled) { return guard.touches(pour, drilled); }
    static void refresh_pour(const PourGuard& guard, Pour& pour) { guard.refresh(pour); }
    static Tile& tile_of_pour(const PourGuard& guard, Pour& pour, const Site& key) { return guard.tile_of(pour, key); }
    static bool keeps_pour(const PourGuard& guard, const Pour& pour, const std::vector<std::size_t>& cells) { return guard.keeps(pour, cells); }
    static bool keeps_zero_reroute_pour(const PourGuard& guard, const Pour& pour, const std::vector<std::size_t>& cells, bool* local_only = nullptr) {
        return guard.keeps_zero_reroute(pour, cells, local_only);
    }
    static bool admits_pour(const PourGuard& guard, Pour& pour, const Item& drilled) { return guard.admits_pour_single(pour, drilled); }
    static bool admits_one(const PourGuard& guard, const Item& drilled) { return guard.admits_single(drilled); }
    static std::size_t count_crossing_pour(const PourGuard& guard, const Pour& pour, const Judge& judge, const std::vector<std::size_t>& cells) {
        return guard.count_crossing(pour, judge, cells);
    }
    static std::size_t reroute_prog(const PourGuard& guard, const Pour& pour, const Judge& judge, const std::vector<std::size_t>& cells,
                                    std::size_t max_wanted, const Box* min_window = nullptr, Box* actual_window = nullptr,
                                    std::vector<std::size_t>* post_cut_cells = nullptr) {
        return guard.reroute_progressive(pour, judge, cells, max_wanted, min_window, actual_window, post_cut_cells);
    }
    static bool group_keeps(const PourGuard& guard, const ParallelGroup& group, std::uint32_t cell_epoch) {
        return guard.group_keeps_parallel(group, cell_epoch);
    }
    template <typename CellsFn>
    static bool parallel_zero_reroute_fn(const PourGuard& guard, const std::vector<std::size_t>& touched_pours,
                                         const std::vector<std::size_t>& touched_groups, CellsFn&& cells_for_pour) {
        return guard.parallel_zero_reroute_with(touched_pours, touched_groups, std::forward<CellsFn>(cells_for_pour));
    }
    template <typename CellsFn>
    static bool keeps_parallel_fn(const PourGuard& guard, const std::vector<std::size_t>& touched_pours,
                                  const std::vector<std::size_t>& touched_groups, CellsFn&& cells_for_pour,
                                  std::vector<std::size_t>* failed_pours = nullptr, const std::vector<Box>* min_windows = nullptr,
                                  std::vector<Box>* used_windows = nullptr) {
        return guard.keeps_parallel_with(touched_pours, touched_groups, std::forward<CellsFn>(cells_for_pour),
                                           failed_pours, min_windows, used_windows);
    }
    static std::vector<std::size_t> pierced_unblocked_one(const PourGuard& guard, const Pour& pour, const Item& hole) {
        return guard.pierced_unblocked(pour, hole);
    }
    static void fill_pierced_unblocked(const PourGuard& guard, const Pour& pour, const std::vector<Item>& holes, std::vector<std::size_t>& cells) {
        guard.fill_pierced_unblocked_group(pour, holes, cells);
    }
    static std::vector<std::size_t> pierced_unblocked_grp(const PourGuard& guard, const Pour& pour, const std::vector<Item>& holes) {
        return guard.pierced_unblocked_group(pour, holes);
    }
    static void cache_digest(const PourGuard& guard, Tile& tile, const Pour& pour, const CutDigest& digest, const std::vector<std::size_t>& cells, Point origin, Nm radius, bool kept) {
        guard.cache_digest_cut(tile, pour, digest, cells, origin, radius, kept);
    }
    static CutDigest digest(const std::vector<std::size_t>& cells) { return PourGuard::digest_of(cells); }
    static Box far_window(const Pour& pour, const std::vector<std::size_t>& cells, Nm pad = 0) { return PourGuard::far_window_of(pour, cells, pad); }
    static std::vector<std::size_t> erode_8(const PourGuard& guard, const Pour& pour, const std::vector<std::size_t>& cells) {
        return guard.erode_cells_8(pour, cells);
    }
    static void record_reject_core(const PourGuard& guard, std::vector<std::size_t> pours, std::vector<std::vector<std::size_t>> cells, std::vector<Box> windows) {
        guard.record_parallel_reject_core(std::move(pours), std::move(cells), std::move(windows));
    }

    static void update_pin_roles(Pour& pour);
    static void share_judge(const PourGuard& guard, const Pour& pour, Judge& judge) { guard.share(pour, judge); }
    static void place_judge(const PourGuard& guard, const Pour& pour, Judge& judge) { guard.place(pour, judge); }
    static void cut_judge(const PourGuard& guard, const Pour& pour, Judge& judge) { guard.cut(pour, judge); }
    static void augment_judge(const PourGuard& guard, const Pour& pour, Judge& judge, std::size_t goal) { guard.augment(pour, judge, goal); }
    static void label_judge(const PourGuard& guard, Judge& judge) { guard.label(judge); }
    static void compute_via_caps_for(const PourGuard& guard, ParallelGroup& group, bool routed) { guard.compute_via_caps(group, routed); }
    static void rebuild_merged(const PourGuard& guard) { guard.rebuild_merged_groups(); }

    static void append_parallel_groups(const PourGuard& guard, const GroupMemberMap& grouped, bool is_merged, bool routed, std::vector<ParallelGroup>& out);
    static void refresh_touched_pours_and_groups(const PourGuard& guard, const std::vector<std::size_t>& touched_pours, std::vector<std::size_t>& touched_groups);
    static std::vector<std::size_t> collect_touched_merged_groups(const PourGuard& guard, const std::vector<std::size_t>& touched_pours);
    static std::uint32_t prepare_pour_cell_epoch(const PourGuard& guard);
    static bool eval_pour_zero_reroute(const PourGuard& guard, const Pour& pour, std::size_t pour_idx, std::vector<std::size_t> cells, std::uint32_t cell_epoch);
    static bool finish_parallel_zero_reroute(const PourGuard& guard, const std::vector<std::size_t>& touched_pours, const std::vector<std::size_t>& touched_groups, std::uint32_t cell_epoch);
    static void prepare_keeps_parallel(const PourGuard& guard, const std::vector<std::size_t>& touched_pours, const std::vector<std::size_t>& touched_groups, std::vector<Box>* used_windows);
    static bool eval_pour_keeps_parallel(const PourGuard& guard, const Pour& pour, std::size_t pour_idx, std::vector<std::size_t> cells, std::uint32_t cell_epoch, const std::vector<Box>* min_windows, std::vector<Box>* used_windows, std::vector<std::size_t>* failed_pours);
    static bool finish_keeps_parallel(const PourGuard& guard, const std::vector<std::size_t>& touched_pours, const std::vector<std::size_t>& touched_groups, std::uint32_t cell_epoch, std::vector<std::size_t>* failed_pours, const std::vector<Box>* min_windows, std::vector<Box>* used_windows);

    static bool check_single_pour_block_safe(const PourGuard& guard, Pour& pour, const Item& env, Point center);
    static bool check_parallel_block_safe(const PourGuard& guard, const Item& env, Point center, Nm step, std::size_t first, std::size_t last, int cache_net);

    static bool pour_non_group_judges_hold(const Pour& pour);

    static std::size_t run_local_dinic_phase(const Pour& pour, const Judge& judge, const guard_detail::LocalGridBox& box, std::uint32_t hole_tag, std::size_t max_wanted, std::size_t& mended, std::vector<std::size_t>* cut_out, Scratch& work);
};

template <typename CellsFn>
bool PourGuard::parallel_zero_reroute_with(const std::vector<std::size_t>& touched_pours, const std::vector<std::size_t>& touched_groups, CellsFn&& cells_for_pour) const {
    const std::uint32_t cell_epoch = GuardDetail::prepare_pour_cell_epoch(*this);
    bool any_cells = false;
    for (const std::size_t pour_idx : touched_pours) {
        const Pour& pour = pours_[pour_idx];
        std::vector<std::size_t> cells = cells_for_pour(pour);
        if (cells.empty()) continue;
        if (!GuardDetail::eval_pour_zero_reroute(*this, pour, pour_idx, std::move(cells), cell_epoch)) return false;
        any_cells = true;
    }
    if (!any_cells) return true;
    return GuardDetail::finish_parallel_zero_reroute(*this, touched_pours, touched_groups, cell_epoch);
}

template <typename CellsFn>
bool PourGuard::keeps_parallel_with(const std::vector<std::size_t>& touched_pours, const std::vector<std::size_t>& touched_groups, CellsFn&& cells_for_pour, std::vector<std::size_t>* failed_pours, const std::vector<Box>* min_windows, std::vector<Box>* used_windows) const {
    GuardDetail::prepare_keeps_parallel(*this, touched_pours, touched_groups, used_windows);
    const std::uint32_t cell_epoch = GuardDetail::prepare_pour_cell_epoch(*this);
    bool any_cells = false;
    for (const std::size_t pour_idx : touched_pours) {
        const Pour& pour = pours_[pour_idx];
        std::vector<std::size_t> cells = cells_for_pour(pour);
        if (cells.empty()) continue;
        if (!GuardDetail::eval_pour_keeps_parallel(*this, pour, pour_idx, std::move(cells), cell_epoch, min_windows, used_windows, failed_pours)) return false;
        any_cells = true;
    }
    if (!any_cells) return true;
    return GuardDetail::finish_keeps_parallel(*this, touched_pours, touched_groups, cell_epoch, failed_pours, min_windows, used_windows);
}

}
