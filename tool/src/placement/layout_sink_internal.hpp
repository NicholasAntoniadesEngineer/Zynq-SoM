#pragma once

#include "schgen/layout_sink.hpp"
#include "schgen/layout_arrange.hpp"
#include "schgen/layout_squeeze.hpp"

#include "schgen/roles.hpp"
#include "schgen/rules.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <sstream>
#include <tuple>
#include <vector>

namespace schgen::layout::sink_detail {

inline constexpr NamedConstant inline_orient_max_pads{
    "inline_orient_max_pads", 8, "pads", "policy",
    "maximum pad count for in-place flow-through and bypass orientation refinement"};
inline constexpr NamedConstant under_module_pull_reach{
    "under_module_pull_reach", 25.0e6, "nm", "policy",
    "maximum distance outside the module body for a cluster net-pull centroid to be seeded under the module on the rear face"};
[[maybe_unused]] inline constexpr std::array layout_sink_local_registry{
    inline_orient_max_pads, under_module_pull_reach};

struct FaceTie {
    std::size_t first = 0;
    std::size_t second = 0;
    std::string source;
};

struct Seat {
    Pose pose;
    Nm gap = 0;
    Nm return_gap = 0;
    std::size_t blocked_lanes = 0;
    std::size_t blocked_diff = 0;
    std::size_t blocked_sw = 0;
    Nm sum_gap = 0;
    double sum_euclid = 0.0;
    bool within = false;
    std::size_t under_field = 0;
    double diff_span = 0.0;
    std::size_t same_face_emi = 0;
    std::size_t loop_cross = 0;
    Nm tier = 0;
    std::size_t opposite_active = 0;
    std::size_t blocked_shield = 0;
};

struct PartLocal {
    Box gate{};
    bool has_pads = false;
    Box pad_hull{};
    std::vector<Box> court_boxes;
    std::vector<Box> rule_boxes;
    std::vector<std::vector<Box>> sib_boxes;
    Box ret_box{};
};

struct GapScore {
    Nm worst = 0;
    Nm total = 0;
    double sum_euclid = 0.0;
    bool ok = false;
};

struct LocalLoopRef {
    bool active = false;
    std::vector<std::size_t> pads0;
    std::vector<std::size_t> pads1;
    std::vector<Point> ic0;
    std::vector<Point> ic1;
};

struct RuleSeatContext {
    RuleSeatContext(const Kernel& k, const Problem& p, const PadGap& r)
        : kernel(k), problem(p), rule(r) {}
    const Kernel& kernel;
    const Problem& problem;
    const PadGap& rule;
    bool valid = false;
    bool with_courts = true;
    bool flips = false;
    std::size_t part = 0;
    std::size_t owner = 0;
    Pose anchor{};
    Pose from{};
    std::vector<const PadGap*> sibs;
    std::vector<Box> anchor_boxes;
    std::vector<std::vector<Box>> sib_anchor_boxes;
    std::vector<Box> sib_regions;
    std::vector<Face> sib_faces;
    std::vector<Nm> sib_limit_sq;
    Nm rule_limit_sq = 0;
    Point target{};
    Box owner_region{};
    std::vector<Box> anchor_courts;
    std::optional<std::pair<std::size_t, int>> ret_pad;
    std::vector<Box> ret_targets;
    std::vector<Box> sig_lanes;
    std::vector<SwCorridor> diff_corridors;
    std::vector<SwCorridor> sw_corridors;
    std::array<std::vector<Box>, 2> source_boxes;
    bool check_under = false;
    bool check_emi = false;
    bool check_loop_cross = false;
    LocalLoopRef loop_ref;
    DiffPassiveCrossRef diff_cross_ref;
    ConnectorShieldRef shield_ref;
    std::array<std::vector<Box>, 2> active_boxes;
    std::array<std::array<PartLocal, turn_count>, 2> locals;
    std::vector<std::pair<std::pair<std::size_t, std::size_t>, std::vector<Point>>> diff_targets;
    bool center_diff = false;
    double start_diff_span = 0.0;
    double diff_eps = 0.0;
    Box outline{};
    Box pad_limit{};
    Box gate_limit{};
    Nm under_margin = 0;
    Nm emi_reach = 0;
    GapScore start{};
    std::size_t start_blocked_diff = 0;
    std::size_t start_blocked_sw = 0;
    std::size_t start_under_field = 0;
    std::size_t start_same_face_emi = 0;
    std::size_t start_loop_cross = 0;
    std::size_t start_opposite_active = 0;
    std::size_t start_blocked_shield = 0;
    std::size_t start_soft_hits = 0;
    bool all_met_start = false;
    bool same_face_start = false;
    bool from_faced = false;
    std::tuple<int, int, std::size_t, std::size_t, std::size_t, std::size_t, std::size_t, std::size_t, std::size_t,
               double, double, Nm>
        start_loop_key{};
};

struct BalanceFrame {
    bool about_x = true;
    Turn turn = Turn::none;
};

struct BalanceCandidate {
    std::size_t lead = 0;
    double area = 0;
    double score = 0;
};

struct GridCandidate {
    double dist = 0;
    std::size_t frame = 0;
    Point by{};
};

struct BalanceGraph {
    std::vector<char> leaves;
    std::vector<FaceTie> ties;
    std::vector<std::size_t> parent;
    std::vector<std::vector<std::size_t>> sets;
    std::vector<std::size_t> field_sources;
    std::vector<std::size_t> active_guests;
    std::vector<std::size_t> active_hosts;
};

std::vector<Box> named_boxes(const Problem& problem, std::size_t part, const Pose& pose,
                             const std::vector<std::size_t>& names);
std::optional<Point> pin_target_centre(const std::vector<Box>& pins);
Nm under_face_margin(const Problem& problem);
Box under_region_box(const Problem& problem, const Board& board, std::size_t owner, const Pose& owner_pose);
bool box_in_under_region(const Box& cap, const Box& region, Nm margin);
std::vector<Box> placed_court_boxes(const Problem& problem, std::size_t part, const Pose& pose);
bool overlaps_court_boxes(const std::vector<Box>& fixed_boxes, const std::vector<Box>& local_boxes, Point at);
Nm fast_squared_gap(const std::vector<Box>& anchor_boxes, const std::vector<Box>& local_member_boxes, Point at);
bool is_path_part(const Problem& problem, std::size_t part);
bool has_strict_face_tie(const Problem& problem, std::size_t part);
std::string format_obstacle_tally(const std::map<std::string, std::size_t>& tally);
std::vector<std::size_t> collect_pad_tie_set(const Problem& problem, std::size_t seed,
                                             std::optional<std::size_t> skip_first,
                                             std::optional<std::size_t> skip_second);
bool seat_inside_board_limits(const Problem& problem, const Part& item, const PartLocal& loc, Point at,
                              const Box& outline, const Box& pad_limit, const Box& gate_limit);
std::array<std::array<PartLocal, turn_count>, 2> build_part_locals(
    const Problem& problem, const Part& part_item, const PadGap& rule, const std::vector<const PadGap*>& sibs,
    const std::optional<std::pair<std::size_t, int>>& ret_pad, bool with_courts);

const PadGap* primary_soft_rule(const Problem& problem, std::size_t part);
std::optional<Probe> evictable_probe(Kernel& kernel, std::size_t guest, const Pose& seat,
                                     const std::vector<char>& settled, bool allow_swap_lower_priority,
                                     const PadGap* guest_rule);
bool apply_evict(Kernel& kernel, std::size_t guest, const Pose& seat, const Probe& probe,
                 const std::vector<char>& settled, const std::vector<Point>& aside, std::size_t& moved_aside,
                 Nm pitch, Nm radius, const PadGap* guest_rule);
bool evicts(Kernel& kernel, std::size_t guest, const Pose& seat, const std::vector<char>& settled,
            const std::vector<Point>& aside, std::size_t& moved_aside);

bool segments_hit_pts(Point a, Point b, Point c, Point d);
bool segment_hits_box(Point a, Point b, const Box& box);
std::optional<Point> nearest_point(const std::vector<Point>& sites, Point from_pt);
std::optional<Point> pad_centroid(const Variant& var, const Pose& pose, const std::vector<std::size_t>& pads);
bool is_connector_peer(const Part& owner);
std::optional<Box> net_pair_copper_span(const Problem& problem, std::size_t part, const Pose& pose,
                                        std::size_t net_p, std::size_t net_n);

bool is_local_ic_loop_part(const Problem& problem, std::size_t part);
LocalLoopRef local_loop_ref(const Kernel& kernel, std::size_t part);
std::size_t local_loop_crosses_at(const Problem& problem, const LocalLoopRef& ref, std::size_t part, const Pose& pose);
std::optional<std::pair<std::size_t, int>> plane_return_pad(const Problem& problem, std::size_t part);
std::vector<Box> owner_signal_lanes(const Problem& problem, std::size_t owner, const Pose& anchor, std::size_t part);
std::vector<Box> return_targets_for(const Kernel& kernel, std::size_t owner, const Pose& anchor, int plane_net);

void orient_inline_and_bypass_parts(const Problem& problem, Kernel& kernel);

RuleSeatContext make_rule_seat_context(
    const Kernel& kernel, const PadGap& rule, std::size_t owner, const Pose& from,
    const std::vector<const PadGap*>& sibs, const std::vector<char>& settled,
    const std::function<bool(std::size_t, std::size_t)>& sib_anchor_met,
    const std::vector<std::pair<std::size_t, std::size_t>>& all_diff_pairs,
    const std::vector<DiffPassiveCouple>& diff_couples, const std::vector<std::size_t>& field_source_parts,
    bool with_courts, bool with_diff_targets, bool all_met_start, bool flips);
std::vector<Seat> build_rule_seats(const RuleSeatContext& ctx, const std::vector<Point>& offsets,
                                   bool include_in_place, bool sibs_only_within, bool use_profile_face_tiebreak);

const char* pinned_as(const Problem& problem, std::size_t part);
std::size_t balance_root(std::vector<std::size_t>& parent, std::size_t part);
BalanceGraph build_balance_graph(const Kernel& kernel, bool wide);
std::string held_by(const Problem& problem, const Placement& placement, const std::vector<std::size_t>& members,
                    const std::vector<FaceTie>& ties);
std::size_t release_leavers(Kernel& kernel, const BalanceGraph& graph, const std::vector<std::size_t>& members);
bool free_set(const Problem& problem, const std::vector<std::size_t>& members);
double gain_of(const Kernel& kernel, const std::vector<std::size_t>& members);
std::vector<BalanceFrame> cluster_frames(const Kernel& kernel, const std::vector<std::size_t>& members);
std::vector<Move> swapped_cluster_moves(const Kernel& kernel, const std::vector<std::size_t>& members,
                                        const BalanceFrame& frame);
bool cluster_crowds_escape(const Kernel& kernel, const std::vector<Move>& moves);
bool cluster_shadowed(const Kernel& kernel, const BalanceGraph& graph, const std::vector<Move>& moves);
bool has_external_path_or_top_led(const Problem& problem, const std::vector<std::size_t>& members);
bool try_sorted_grid_candidates(Kernel& kernel, const BalanceGraph& graph,
                                const std::vector<std::vector<Move>>& frame_mirrors,
                                std::vector<GridCandidate>& cands, bool single_shadow_pass, bool avoid_shadow,
                                bool& skipped_shadow);

}
