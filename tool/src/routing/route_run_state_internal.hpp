#pragma once

#include "route_run_internal.hpp"

#include "schgen/route_checkpoint.hpp"
#include "schgen/route_global.hpp"

#include "schgen/route_ampacity.hpp"
#include "schgen/route_branch.hpp"
#include "schgen/route_check.hpp"

#include "schgen/route_pair.hpp"
#include "schgen/route_meander.hpp"
#include "schgen/route_power.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace schgen::route::run_detail {

inline constexpr NamedConstant small_pad_gang_span{"small_pad_gang_span", 1400000, "nm", "policy",
    "pad span threshold below which a multi-via high-current terminal may escape along outer copper to open board space before transitioning layers with a multi-via bundle"};
inline constexpr NamedConstant small_pad_escape_reach{"small_pad_escape_reach", 6000000, "nm", "policy",
    "maximum outer-copper escape radius scanned around a small high-current pad to place an open-space multi-via layer-transition bundle"};
inline constexpr NamedConstant small_pad_escape_sites{"small_pad_escape_sites", 6, "sites", "policy",
    "most spaced open-space multi-via bundle sites tried around a small high-current pad when direct multi-via search is blocked"};
inline constexpr NamedConstant low_current_tap_amps{"low_current_tap_amps", 0.05, "A", "policy",
    "current threshold below which a single-pin bulk-rail tap may omit bulk trunk width and neck down to power neck floor across narrow pad gaps"};
inline constexpr NamedConstant hot_loop_bridge_min_track{"hot_loop_bridge_min_track", 250000, "nm", "policy",
    "minimum track width floor for outer-layer hot-loop decoupling capacitor bridges"};
inline constexpr NamedConstant surface_bridge_max_len{"surface_bridge_max_len", 12000000, "nm", "policy",
    "maximum routed copper length allowed for an outer-layer surface power cluster or hot-loop bridge"};
inline constexpr NamedConstant surface_bridge_detour_ratio{"surface_bridge_detour_ratio", 2.5, "ratio", "policy",
    "maximum routed-to-Euclidean detour multiplier allowed for an outer-layer surface power bridge"};
inline constexpr NamedConstant surface_bridge_detour_slack{"surface_bridge_detour_slack", 3000000, "nm", "policy",
    "additive length slack allowed on short outer-layer surface power bridges before rejecting detours"};
inline constexpr NamedConstant outer_surface_probe_budget{"outer_surface_probe_budget", 25000, "points", "policy",
    "bounded lattice probe budget for preferring outer copper on track-routed bulk rails before falling back to multi-layer routing"};
inline constexpr NamedConstant small_pad_linear_gang_max{"small_pad_linear_gang_max", 4, "vias", "policy",
    "maximum gang via count for which small-pad escape also tries linear 1xN and Nx1 via-bundle shapes alongside compact grid shapes"};
inline constexpr NamedConstant gang_anchor_tol{"gang_anchor_tol", 1000, "nm", "geometry",
    "distance tolerance within which minimum-distance non-zero gang offsets are treated as tied when selecting a single anchor spoke"};
[[maybe_unused]] inline constexpr std::array route_run_state_local_registry{small_pad_gang_span, small_pad_escape_reach, small_pad_escape_sites, low_current_tap_amps, hot_loop_bridge_min_track, surface_bridge_max_len, surface_bridge_detour_ratio, surface_bridge_detour_slack, outer_surface_probe_budget, small_pad_linear_gang_max, gang_anchor_tol};

struct DropAttempt {
    bool ok = false;
    std::size_t drilled = 0;
    double length = 0.0;
    std::vector<std::size_t> laid;
};

struct StubAxisInfo {
    bool valid = false;
    bool horiz = false;
    bool vert = false;
    bool positive = false;
    std::size_t layer = 0;
    Point tip{};
    Point base{};
    Nm tip_axis_coord = 0;
    Nm row_coord = 0;
    Nm radius = 0;
};

struct PlaneCtx {
    World& world;
    const RunSetup& setup;
    State& state;
    const Job& job;
    std::size_t fixed = 0;
    std::size_t& opened;
    std::map<int, double>& tally;
    const Board& board;
    const Net& net_entry;
    const NetClass& entry;
    bool is_bulk = false;
    Nm bulk_min_w = 0;
    std::size_t bulk_min_v = 0;
    std::size_t total_stated = 0;
    bool senses_only = false;
    bool multi_via_only = false;
    std::map<std::string, double> part_total_amps;
    std::vector<char> over_plane;
    std::vector<std::size_t> drop_order;
};

struct ClearDeadKey {
    int net = no_net;
    std::size_t pick = 0;
    std::vector<std::size_t> ends;
    std::vector<std::size_t> goals_now;
    std::int64_t amps_key = 0;
    Nm min_track = 0;
    Nm pitch = 0;
    Nm margin = 0;
    std::size_t margin_rounds = 0;
    bool surface = false;
    bool narrowest = false;
    bool strict_dam = true;
    bool allow_single_bulk_via = false;

    bool operator==(const ClearDeadKey& other) const {
        return net == other.net && pick == other.pick && amps_key == other.amps_key &&
               min_track == other.min_track && pitch == other.pitch && margin == other.margin &&
               margin_rounds == other.margin_rounds && surface == other.surface &&
               narrowest == other.narrowest && strict_dam == other.strict_dam &&
               allow_single_bulk_via == other.allow_single_bulk_via &&
               ends == other.ends && goals_now == other.goals_now;
    }
};

struct ClearDeadEntry {
    bool walled = false;
    bool fenced = false;
};

struct ClearDeadCache {
    std::size_t world_epoch = 0;
    std::size_t lanes_epoch = 0;
    std::vector<std::pair<ClearDeadKey, ClearDeadEntry>> entries;
};

struct SignalCtx {
    World& world;
    const RunSetup& setup;
    State& state;
    const Job& job;
    std::size_t fixed = 0;
    std::size_t& opened;
    std::map<int, double>& tally;
    std::vector<int>& crossers;
    const Net& net_entry;
    double fed = 0.0;
    double drawn = 0.0;
    double whole = 0.0;
    bool balanced = true;
    double load_floor = 0.0;
    std::vector<double> fed_of;
    std::vector<double> drawn_of;
    std::vector<double> carried;
    std::vector<char> joined;
    std::vector<char> connected;
    std::size_t root = 0;
    std::vector<std::size_t> tree;
    std::vector<Point> reached;
    bool rejoining = false;
    bool expand_group = false;
    bool senses_only = false;
    ClearDeadCache* clear_dead = nullptr;
    std::size_t lanes_epoch = 0;
};

struct SignalGoalsCache {
    const SignalCtx& ctx;
    bool pick_needs_feed = false;
    bool pick_needs_draw = false;
    std::map<std::tuple<std::size_t, std::size_t, std::int64_t>, std::vector<std::size_t>> cache;

    std::vector<std::size_t> goals_for(double req_amps);
};

struct PickAttemptState {
    SearchResult found;
    SearchResult slim;
    bool walled = false;
    bool fenced = false;
    bool primary_walled = false;
    bool primary_fenced = false;
    bool shut = false;
    std::vector<std::size_t> wall;
    bool laid = false;
    std::vector<std::size_t> added;
};

struct DeferredPick {
    std::size_t pick = 0;
    std::vector<std::size_t> pick_members;
    std::vector<std::size_t> group;
    std::vector<std::size_t> ends;
    SearchSetup loaded;
    double pick_carried = 0.0;
    bool small_single_tap = false;
    std::string part;
};

std::string part_prefix(const std::string& owner);
std::string terminal_part(const World& world, const Job& job, std::size_t terminal);
const std::string& terminal_owner(const World& world, const Job& job, std::size_t terminal);
std::vector<std::size_t> terminal_with_stubs(const State& state, std::size_t terminal);
double box_area(const Box& b);
double box_gap(const Box& a, const Box& b);
StubAxisInfo analyze_straight_stub(const World& world, const Job& job, const State& state, std::size_t terminal);
void record_plane_terminal_done(State& state, std::size_t index, const std::vector<std::size_t>& added,
                                double length, std::size_t vias, bool is_lean);
std::size_t run_sense_taps_with_retry(World& world, const RunSetup& setup, State& state, std::size_t fixed,
                                      std::size_t& opened, std::map<int, double>& tally,
                                      const std::vector<std::size_t>& order, bool as_plane_drop);
void rank_walls(const std::map<int, double>& tally, const std::vector<int>& crossers, State& state);

double plane_part_amps(const PlaneCtx& ctx, std::size_t terminal);
bool plane_bulk_needs_heavy(const PlaneCtx& ctx, std::size_t terminal);
SearchSetup sized_plane_drop(const PlaneCtx& ctx, std::size_t terminal);
double plane_terminal_signed_amps(const PlaneCtx& ctx, std::size_t terminal);
std::size_t plane_cluster_vias(const PlaneCtx& ctx, const std::vector<std::size_t>& seeds);
DropAttempt run_plane_drops_from(PlaneCtx& ctx, const std::vector<std::size_t>& base_sources, Point focus_pt,
                                 std::size_t pad_layer, double amps, std::size_t required, std::size_t desired,
                                 const SearchSetup& base_drop, bool use_narrowest, bool record_failure);
void route_plane_state(World& world, const RunSetup& setup, State& state, std::size_t fixed,
                       std::size_t& opened, std::map<int, double>& tally, bool senses_only, bool multi_via_only);

std::vector<std::size_t> build_plane_lean_tree(const PlaneCtx& ctx, std::size_t index,
                                               bool* has_spare_cluster = nullptr,
                                               bool relax_bulk_vias = false,
                                               bool allow_under_via = false);
bool run_plane_lean(PlaneCtx& ctx, std::size_t index, const std::vector<std::size_t>& tree,
                    const SearchSetup& base_lean, std::vector<std::size_t>& added,
                    SearchResult& found, bool relax_bulk_vias = false);

using CompPadsMap = std::map<std::string, std::vector<const Item*>>;

CompPadsMap build_comp_pads(const Board& board);
double surface_bridge_cap(Point a, Point b);
bool items_one_component(const World& world, int net, const std::vector<std::size_t>& required_ids);
bool connected_pads_on_layer(const World& world, int net, std::size_t src_id, std::size_t dst_id, std::size_t face);
bool route_surface_link(World& world, int net, std::size_t& opened, const std::vector<std::size_t>& src,
                        const std::vector<std::size_t>& dst, const SearchSetup& base_s,
                        std::vector<std::size_t>& out_ids, double& out_len);
bool try_direct_link_items(World& world, int net, const std::vector<std::size_t>& u_items,
                           const std::vector<std::size_t>& v_items, std::size_t face,
                           const SearchSetup& base_s, std::vector<std::size_t>& out_ids,
                           double& out_len, bool clamp_v = false, Nm min_width_floor = 0);
bool try_bridge_surface_or_direct(World& world, int net, std::size_t& opened,
                                  const std::vector<std::size_t>& u_direct, const std::vector<std::size_t>& v_direct,
                                  const std::vector<std::size_t>& u_surf, const std::vector<std::size_t>& v_surf,
                                  Point u_pt, Point v_pt, std::size_t face, const SearchSetup& link_s,
                                  bool clamp_v, Nm min_width_floor,
                                  std::vector<std::size_t>& out_ids, double& out_len);
void bridge_local_power_clusters(PlaneCtx& ctx);
void bridge_hot_loop_power_caps(PlaneCtx& ctx);

std::vector<std::size_t> collect_signal_anchors(const SignalCtx& ctx, const std::unordered_set<std::size_t>& pool,
                                                bool pick_needs_feed, bool pick_needs_draw,
                                                std::size_t* term_count = nullptr);
bool settle_signal_path(SignalCtx& ctx, SignalGoalsCache& goals_cache, const std::vector<std::size_t>& ends,
                        std::vector<std::size_t>& goals_now, SearchSetup& wanted, SearchResult& result,
                        std::vector<std::size_t>& added, bool& walled, bool& fenced);

std::vector<int> foreign_nets(const World& world, int self_net, const SearchResult& result);
SearchResult seek_signal_path(SignalCtx& ctx, SearchSetup wanted, const std::vector<std::size_t>& ends,
                              const std::vector<std::size_t>& goals_now, bool& walled, bool& fenced);
bool try_connect_signal_pick(SignalCtx& ctx, std::size_t pick, const std::vector<std::size_t>& pick_members,
                             const std::vector<std::size_t>& group, const std::vector<std::size_t>& ends,
                             SearchSetup loaded, double nearest, double pick_carried,
                             bool small_single_tap, bool record_failure);

std::size_t signal_gang_need(const Board& board, const Net& net_entry, const SearchSetup& s);
void try_small_pad_escape(SignalCtx& ctx, SignalGoalsCache& goals_cache, std::size_t pick,
                          const std::vector<std::size_t>& ends, const SearchSetup& esc_loaded,
                          PickAttemptState& attempt);

inline std::vector<Lane> vippo_guard_lanes_only(const Board& board, const std::vector<Lane>& lanes) {
    std::vector<Lane> kept;
    for (const Lane& lane : lanes) {
        if (lane.stub < board.fixed.size() && lane.layer != board.fixed[lane.stub].first)
            kept.push_back(lane);
    }
    return kept;
}

void route_state(World& world, const RunSetup& stated, State& state, std::size_t fixed, std::size_t& opened,
                 bool senses_only, bool multi_via_only, ClearDeadCache* clear_dead, std::size_t lanes_epoch);
void route_signal_state(World& world, const RunSetup& setup, State& state, std::size_t fixed,
                        std::size_t& opened, std::map<int, double>& tally, std::vector<int>& crossers,
                        bool senses_only, ClearDeadCache* clear_dead = nullptr, std::size_t lanes_epoch = 0);

}
