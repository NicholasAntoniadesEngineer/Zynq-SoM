#pragma once

#include "schgen/route_board.hpp"
#include "schgen/route_check.hpp"
#include "schgen/route_islands.hpp"
#include "schgen/seed_draw.hpp"

#include <array>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace schgen::route {

namespace constants {
inline constexpr NamedConstant reroute_reach{"reroute_reach", 2, "holes", "policy",
    "how far around a new hole, in widths of that hole, the guard looks for copper to take the current paths the hole would cut; a way round that runs farther off is not sought and the via is refused, which can only keep more copper than the route check needs"};
inline constexpr NamedConstant reroute_far{"reroute_far", 4, "holes", "policy",
    "how far around a new hole, in widths of that hole, the guard looks once more for copper to take the current paths the hole would cut when the nearer windows find none. A pin that has landed its vias is measured from them, and its current gathers into fewer cells than the room round its pad, so the way round runs wider; twice the nearer reach is the narrowest window with which the devkit routes as fully as it did when pins were measured from their pads"};
inline constexpr NamedConstant diagonal_share{"diagonal_share", 0.70710678118654752, "ratio", "geometry",
    "sine of 45 degrees: paths of single cells that step diagonally lie this far apart across their run, so a hole of a given width can cut one over this many more of them than of paths that run straight; the spare paths kept beside a pour's width cover that many, and one partly cut cell at each side"};
inline constexpr NamedConstant verdict_tile{"verdict_tile", 32, "cells", "policy",
    "side, in cells of a pour's current picture, of the squares the guard files its answers about via sites in; when the pour's current paths move, only the squares within a reroute window of the move are looked through. About the reach of the widest window a via hole is rerouted in, so a move reaches few squares"};
inline constexpr NamedConstant verdict_block{"verdict_block", 2, "cells", "policy",
    "side, in cells of a pour's current picture, of the square of via sites the guard first answers for together: it judges one hole at the square's middle, wider by the square's half diagonal, which holds every hole of that size centred in the square. If the pour keeps its current with that hole it keeps it with each smaller one inside, so the sites share the answer; if not, each site is judged alone. Two cells is four steps of the search lattice, so sixteen sites share one answer where the copper has room"};
inline constexpr NamedConstant parallel_ratio_eps{"parallel_ratio_eps", 1e-9, "ratio", "policy",
    "floating-point tolerance when PourGuard checks combined parallel power-plane capacity sum_L (flow_L * step / full_need_L) >= 1.0"};
inline constexpr NamedConstant tile_digest_cuts_cap{"tile_digest_cuts_cap", 8192, "entries", "policy",
    "maximum compact 128-bit cut-digest verdicts cached per pour guard tile"};
inline constexpr NamedConstant parallel_digest_cuts_cap{"parallel_digest_cuts_cap", 32768, "entries", "policy",
    "maximum combined cut-digest verdicts cached across parallel power pours"};
inline constexpr NamedConstant pour_pierce_blocker_cap{"pour_pierce_blocker_cap", 8, "vias", "policy",
    "maximum nearest movable foreign piercing vias returned by PourGuard::piercing_blockers for a rejected via site"};
inline constexpr NamedConstant pour_pierce_same_cap{"pour_pierce_same_cap", 8, "vias", "policy",
    "maximum same-net piercing via blockers appended after foreign piercing blockers"};
inline constexpr NamedConstant gang_subset_min{"gang_subset_min", 6, "holes", "policy",
    "Minimum gang size to run monotonicity subset pre-filter"};
inline constexpr NamedConstant gang_subset_target{"gang_subset_target", 5, "holes", "policy",
    "Maximum holes in monotonicity subset pre-filter"};
inline constexpr NamedConstant gang_reject_cache_cap{"gang_reject_cache_cap", 64, "entries", "policy",
    "Maximum failed pierced-cell core entries cached per parallel pour guard"};
inline constexpr NamedConstant gang_reject_erode_pad{"gang_reject_erode_pad", 2, "cells", "policy",
    "Grid-cell window padding when testing an eroded negative core for shifted-gang monotonicity"};
inline constexpr std::array route_guard_registry{reroute_reach, reroute_far, diagonal_share, verdict_tile, verdict_block, parallel_ratio_eps, tile_digest_cuts_cap, parallel_digest_cuts_cap, pour_pierce_blocker_cap, pour_pierce_same_cap, gang_subset_min, gang_subset_target, gang_reject_cache_cap, gang_reject_erode_pad};
}

struct PourShortfall {
    int net = no_net;
    std::size_t layer = 0;
    Nm needs = 0, has = 0;
    std::vector<Point> neck;
};

struct SaturatedPourPin {
    int net = no_net;
    std::size_t layer = 0;
    double amps = 0.0;
    std::vector<std::size_t> pads;
};

class PourGuard {
public:
    PourGuard(const World& world, const std::vector<std::size_t>& layers, bool spare = true, const std::map<std::size_t, const Islands*>& prebuilt = {}, const std::map<int, double>& shares = {});
    bool admits(const Item& drilled);
    bool admits_group(const std::vector<Item>& holes) const;
    bool quiet(const Item& drilled);
    bool holds(int net);
    bool holds_added(const std::vector<Item>& added_vias);
    void refresh_all();
    bool guards(std::size_t layer, int net) const {
        for (const Pour& pour : pours_)
            if (pour.layer == layer && pour.net == net) return true;
        return false;
    }
    void verify_caches(bool verify) {
        std::lock_guard<std::mutex> lock(query_mu_);
        verify_ = verify;
    }
    std::size_t pours() const { return pours_.size(); }
    const std::vector<std::string>& lonely() const { return lonely_; }
    std::vector<PourShortfall> shortfalls(Nm spare) const;
    std::vector<std::size_t> piercing_blockers(const Item& drilled, std::size_t soft_from, const std::vector<std::size_t>& firm) const;
    std::vector<SaturatedPourPin> saturated_pins(const Item& drilled) const;

private:
    friend struct GuardDetail;
    enum class CutKind : std::uint8_t { total, feed, draw, part_feed, part_draw };
    struct ParallelLeg {
        std::size_t pour = 0, judge = 0;
        Nm full_need = 0;
        double via_cap = 0;
        bool merged = false;
    };
    struct ParallelGroup {
        int net = no_net;
        CutKind kind = CutKind::total;
        std::size_t pin_pad = 0;
        double amps = 0;
        std::vector<ParallelLeg> legs;
    };
    struct Judge {
        std::size_t need = 0, cap = 0, flow = 0;
        Nm full_need = 0;
        double amps = 0;
        CutKind kind = CutKind::total;
        std::size_t pin_pad = 0;
        std::optional<std::size_t> group = std::nullopt;
        bool twin = false, maxed = false;
        std::vector<std::int32_t> source_of, sink_of;
        std::vector<std::size_t> source_room, sink_room, emitted, absorbed;
        std::vector<char> used;
        std::vector<std::int32_t> feeder, path, after, outlet;
        std::vector<std::pair<std::size_t, std::size_t>> direct;
        std::vector<std::size_t> neck;
        std::vector<std::size_t> wrote;
        std::vector<std::size_t> from, to;
        std::vector<std::size_t> merged_cells;
        std::vector<std::uint8_t> s_reachable;
    };
    struct Pin {
        double amps = 0;
        std::vector<std::size_t> pads;
        bool settled = false, landed = false, has_direct = false;
        std::vector<std::size_t> band, cells;
    };
    struct Join {
        std::size_t id = 0;
        bool applied = false;
    };
    struct Flow {
        std::size_t index = 0, flow = 0;
        std::vector<std::int32_t> path;
        bool merged = false;
    };
    struct Hole {
        std::size_t id = 0;
        std::vector<std::size_t> cells;
        bool applied = false;
    };
    struct ParallelSiteKey {
        Nm x = 0, y = 0, radius = 0;
        std::int64_t first = 0, last = 0, net = 0;
        bool operator==(const ParallelSiteKey& other) const {
            return x == other.x && y == other.y && radius == other.radius && first == other.first && last == other.last && net == other.net;
        }
    };
    struct ParallelSiteHash {
        std::size_t operator()(const ParallelSiteKey& key) const {
            return std::hash<std::string_view>{}(std::string_view(reinterpret_cast<const char*>(&key), sizeof(key)));
        }
    };
    struct ParallelHoleKey {
        std::array<Point, core_limit> core{};
        Nm radius = 0;
        std::int64_t count = 0, first = 0, last = 0, net = no_net;
        bool operator==(const ParallelHoleKey& other) const {
            return count == other.count && radius == other.radius && first == other.first && last == other.last && net == other.net && core == other.core;
        }
        bool operator<(const ParallelHoleKey& other) const {
            if (net != other.net) return net < other.net;
            if (first != other.first) return first < other.first;
            if (last != other.last) return last < other.last;
            if (radius != other.radius) return radius < other.radius;
            if (count != other.count) return count < other.count;
            for (std::size_t i = 0; i < core_limit; ++i) {
                if (core[i].x != other.core[i].x) return core[i].x < other.core[i].x;
                if (core[i].y != other.core[i].y) return core[i].y < other.core[i].y;
            }
            return false;
        }
    };
    struct ParallelGroupKey {
        std::vector<ParallelHoleKey> holes;
        std::size_t hash = 0;
        bool operator==(const ParallelGroupKey& other) const { return hash == other.hash && holes == other.holes; }
    };
    struct ParallelGroupHash {
        std::size_t operator()(const ParallelGroupKey& key) const { return key.hash; }
    };
    struct Site {
        Nm x = 0, y = 0, radius = 0;
        bool operator==(const Site& other) const { return x == other.x && y == other.y && radius == other.radius; }
    };
    struct SiteHash {
        std::size_t operator()(const Site& key) const { return std::hash<std::string_view>{}(std::string_view(reinterpret_cast<const char*>(&key), sizeof(key))); }
    };
    struct CutDigest {
        std::uint64_t h1 = 0, h2 = 0;
        std::uint32_t count = 0;
        bool operator==(const CutDigest& other) const { return h1 == other.h1 && h2 == other.h2 && count == other.count; }
    };
    struct CutDigestHash {
        std::size_t operator()(const CutDigest& key) const {
            return static_cast<std::size_t>(key.h1 ^ (key.h2 * splitmix_first.value) ^ static_cast<std::uint64_t>(key.count));
        }
    };
    struct DigestCut {
        Box centres{};
        bool kept = false;
    };
    struct ParallelRejectCore {
        std::vector<std::size_t> pours;
        std::vector<std::vector<std::size_t>> cells;
        std::vector<Box> windows;
    };
    struct BlockVerdict {
        bool safe = false;
        bool local_only = false;
    };
    struct Tile {
        std::unordered_map<Site, bool, SiteHash> verdicts;
        std::unordered_map<Site, BlockVerdict, SiteHash> block_safe;
        std::unordered_map<CutDigest, DigestCut, CutDigestHash> digest_cuts;
        Box centres{};
        Nm radius = 0;
    };
    struct Pour {
        std::size_t layer = 0, island = 0;
        int net = no_net;
        Nm reach = 0, copper = 0, least = 0;
        std::size_t slack = 0;
        double share_ratio = 1.0;
        bool inner = false;
        Box bound{};
        IslandPicture picture;
        std::vector<std::uint16_t> blocked;
        std::vector<std::uint8_t> sides;
        std::vector<std::uint8_t> pin_role;
        std::vector<std::uint64_t> judge_touch_mask;
        std::vector<std::size_t> feed_pins, draw_pins;
        std::vector<Judge> judges, merged_judges;
        std::vector<Hole> holes;
        std::vector<Pin> pins;
        std::vector<std::vector<std::size_t>> anchors;
        std::vector<Join> joins;
        std::vector<Tile> tiles;
        Nm tile_columns = 0, tile_rows = 0;
        std::optional<std::size_t> settled;
        bool parallel = false;
    };

    struct Overlay {
        std::int32_t feeder = 0;
        std::uint8_t used = 0, limited_start = 0, limited_end = 0;
    };
    struct Mark {
        std::uint32_t stamp = 0, came = 0;
    };
    struct Scratch {
        std::vector<Overlay> ov;
        std::vector<std::uint32_t> ov_stamp;
        std::uint32_t ov_epoch = 0;
        std::vector<Mark> marks;
        std::vector<std::uint32_t> queue, starts;
        std::vector<std::uint32_t> holed;
        std::vector<std::uint32_t> comp_head, comp_parent, comp_queues_alive;
        std::vector<std::vector<std::uint32_t>> comp_queues;
        std::vector<std::uint8_t> comp_role, comp_exhausted;
        std::uint32_t hole_stamp = 0;
        std::uint32_t stamp = 0;
        std::vector<std::size_t> free_source, free_sink, chain, chain_back, cut_cells, lim_starts, lim_ends;
        std::vector<std::pair<std::int32_t, std::size_t>> crossing;
        std::vector<std::size_t> touched_pours, touched_groups, block_pours, block_groups, group_touched_pours, group_touched_groups;
        std::vector<std::vector<std::size_t>> pour_cells, group_pour_cells;
        std::vector<std::uint64_t> pour_touch_mask;
        std::vector<std::uint32_t> pour_cell_stamp;
        std::uint32_t pour_cell_epoch = 0;
        std::vector<std::pair<std::size_t, const Judge*>> mending;
        std::vector<std::size_t> group_crossing, group_candidates;
        std::vector<std::uint32_t> path_seen;
        std::uint32_t path_seen_epoch = 0;
        std::vector<std::uint8_t> loc_state, loc_state_tmp;
        std::vector<std::int32_t> loc_sink_slot, loc_sink_slot_tmp;
        std::vector<std::pair<std::uint32_t, std::int32_t>> loc_starts;
        std::vector<std::uint32_t> loc_level, loc_level_stamp, loc_queue, loc_dfs_path;
        std::vector<std::uint8_t> loc_arc;
        std::uint32_t loc_epoch = 0;
    };

    void discover() const;
    std::vector<PourLoad> loads_of(int net, bool routed) const;
    bool reland(Pour& pour, std::vector<char>& moved, std::vector<char>& pin_changed, bool& anchors_changed, bool& merged_changed) const;
    void rebuild_merged_groups() const;
    const Judge& leg_judge(const ParallelLeg& leg) const;
    void place(const Pour& pour, Judge& judge) const;
    void share(const Pour& pour, Judge& judge) const;
    bool touches(const Pour& pour, const Item& drilled) const;
    bool settle(Pour& pour) const;
    Tile& tile_of(Pour& pour, const Site& key) const;
    void refresh(Pour& pour) const;
    void forget(Pour& pour, const std::vector<Flow>& before, std::vector<char>& moved, const std::vector<std::size_t>& changed, bool full_reset) const;
    static CutDigest digest_of(const std::vector<std::size_t>& cells);
    static Box far_window_of(const Pour& pour, const std::vector<std::size_t>& cells, Nm pad = 0);
    std::vector<std::size_t> erode_cells_8(const Pour& pour, const std::vector<std::size_t>& cells) const;
    void record_parallel_reject_core(std::vector<std::size_t> pours, std::vector<std::vector<std::size_t>> cells, std::vector<Box> windows) const;
    void cache_digest_cut(Tile& tile, const Pour& pour, const CutDigest& digest, const std::vector<std::size_t>& cells, Point origin, Nm radius, bool kept) const;
    bool admits_pour_single(Pour& pour, const Item& drilled) const;
    bool admits_single(const Item& drilled) const;
    bool holds_locked(int net);
    std::vector<std::size_t> pierced_unblocked(const Pour& pour, const Item& hole) const;
    void fill_pierced_unblocked_group(const Pour& pour, const std::vector<Item>& holes, std::vector<std::size_t>& cells) const;
    void fill_pierced_group(const Pour& pour, const std::vector<Item>& holes, std::vector<std::size_t>& cells) const;
    std::vector<std::size_t> pierced_unblocked_group(const Pour& pour, const std::vector<Item>& holes) const;
    bool keeps(const Pour& pour, const std::vector<std::size_t>& cells) const;
    bool keeps(const Pour& pour, const Item& drilled) const;
    bool keeps_zero_reroute(const Pour& pour, const std::vector<std::size_t>& cells, bool* local_only = nullptr) const;
    bool keeps_connectivity(const Pour& pour, const std::vector<std::size_t>& cells, bool already_blocked = false, bool* local_only = nullptr) const;
    bool group_holds(const ParallelGroup& group) const;
    bool group_zero_reroute(const ParallelGroup& group, std::uint32_t cell_epoch) const;
    bool group_keeps_parallel(const ParallelGroup& group, std::uint32_t cell_epoch, const std::vector<Box>* min_windows = nullptr, std::vector<Box>* used_windows = nullptr) const;
    template <typename CellsFn>
    bool keeps_parallel_with(const std::vector<std::size_t>& touched_pours, const std::vector<std::size_t>& touched_groups, CellsFn&& cells_for_pour, std::vector<std::size_t>* failed_pours = nullptr, const std::vector<Box>* min_windows = nullptr, std::vector<Box>* used_windows = nullptr) const;
    bool keeps_parallel(const Item& drilled, const std::vector<std::size_t>& touched_pours, const std::vector<std::size_t>& touched_groups) const;
    template <typename CellsFn>
    bool parallel_zero_reroute_with(const std::vector<std::size_t>& touched_pours, const std::vector<std::size_t>& touched_groups, CellsFn&& cells_for_pour) const;
    bool parallel_zero_reroute_safe(const Item& block) const;
    void compute_via_caps(ParallelGroup& group, bool routed) const;
    void cuts(const Pour& pour, const Judge& judge, std::size_t at, std::vector<std::pair<std::int32_t, std::size_t>>& paths) const;
    std::size_t count_crossing(const Pour& pour, const Judge& judge, const std::vector<std::size_t>& cells) const;
    std::size_t reroute_count(const Pour& pour, const Judge& judge, const std::vector<std::size_t>& cells, std::size_t max_wanted, std::size_t widths, bool& whole) const;
    std::size_t reroute_progressive(const Pour& pour, const Judge& judge, const std::vector<std::size_t>& cells, std::size_t max_wanted, const Box* min_window = nullptr, Box* actual_window = nullptr, std::vector<std::size_t>* post_cut_cells = nullptr) const;
    void cut(const Pour& pour, Judge& judge) const;
    void label(Judge& judge) const;
    void augment(const Pour& pour, Judge& judge, std::size_t goal) const;

    const World& world_;
    bool spare_ = false, verify_ = false;
    std::map<std::size_t, Islands> islands_;
    std::map<std::size_t, const Islands*> island_refs_;
    mutable std::vector<Pour> pours_;
    mutable std::vector<ParallelGroup> groups_, merged_groups_;
    std::vector<std::string> lonely_;
    mutable std::size_t seen_ = 0;
    mutable std::vector<std::uint32_t> level_, stamps_, line_, dfs_path_;
    mutable std::vector<std::uint8_t> arc_;
    mutable std::uint32_t stamp_ = 0;
    mutable std::uint64_t parallel_epoch_ = 0;
    std::unordered_set<int> parallel_nets_;
    mutable std::unordered_map<ParallelSiteKey, bool, ParallelSiteHash> parallel_verdicts_, parallel_block_safe_;
    mutable std::unordered_map<ParallelGroupKey, bool, ParallelGroupHash> parallel_group_verdicts_;
    mutable std::unordered_map<CutDigest, bool, CutDigestHash> parallel_digest_cuts_;
    mutable std::vector<ParallelRejectCore> parallel_reject_cores_;
    mutable std::vector<std::size_t> group_cells_scratch_;
    mutable ParallelGroupKey parallel_group_key_scratch_;
    mutable Scratch scratch_;
    mutable std::mutex query_mu_;
};

}
