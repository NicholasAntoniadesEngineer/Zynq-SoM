#pragma once

#include "schgen/layout_stage.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <deque>
#include <functional>
#include <iomanip>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <tuple>
#include <vector>

namespace schgen::layout::path_unit_detail {

inline constexpr NamedConstant unit_search_breadth{"unit_search_breadth", 24, "seats", "policy",
    "most legal seats tried per non-lead part in the sensing-cluster exact search once a feasible solution is known"};
inline constexpr NamedConstant unit_search_initial_breadth{"unit_search_initial_breadth", 48, "seats", "policy",
    "most legal seats tried per non-lead part in the sensing-cluster exact search before the first feasible solution is found"};
inline constexpr NamedConstant unit_search_nodes{"unit_search_nodes", 200000, "seats", "policy",
    "most candidate seats tested in the sensing-cluster exact search once a feasible solution is known"};
inline constexpr NamedConstant unit_search_max_nodes{"unit_search_max_nodes", 500000, "seats", "policy",
    "maximum candidate seats tested in the sensing-cluster exact search before declaring no feasible arrangement"};
inline constexpr NamedConstant heavy_path_track_min{"heavy_path_track_min", 2.0e6, "nm", "policy",
    "minimum outer-layer track width corresponding to 4.0 A on 1 oz copper for protecting heavy-current connector-to-fuse and connector-to-shunt path links"};
[[maybe_unused]] inline constexpr std::array path_unit_local_registry{
    unit_search_breadth, unit_search_initial_breadth, unit_search_nodes, unit_search_max_nodes, heavy_path_track_min};

struct Score {
    double sensed = 0, excess = 0, total = 0, orient = 0, orient_body = 0, spread = 0;
    bool operator<(const Score& other) const {
        return std::tie(sensed, excess, total, orient, orient_body, spread) <
               std::tie(other.sensed, other.excess, other.total, other.orient, other.orient_body, other.spread);
    }
};

struct Choice {
    Score score;
    Pose pose;
};

struct PathWork {
    std::vector<std::size_t> group;
    std::vector<const PadGap*> rules;
    bool allow_exile = true;
    bool allow_fallback = true;
};

struct LevelRule {
    const PadGap* rule = nullptr;
    std::size_t peer = 0;
    bool static_peer = false;
    bool heavy = false;
    bool sense = false;
    double rule_weight = 0.0;
    Nm reach_sq = 0;
    std::array<Point, turn_count> local_mid{};
    std::array<std::vector<Box>, turn_count> local_boxes;
    std::vector<Box> static_peer_boxes;
    Point static_peer_centre{};
};

struct LevelPrep {
    std::size_t part = 0;
    bool is_lead = false;
    bool is_sensor = false;
    bool is_edge = false;
    bool has_pads = false;
    bool all_peers_static = true;
    std::optional<PadGap> lead_pin;
    std::array<Box, turn_count> local_gate{};
    std::array<Box, turn_count> local_pad_hull{};
    std::vector<LevelRule> rules;
    std::vector<Pose> static_grid;
    std::vector<std::pair<double, Pose>> static_ranked;
};

struct UnitShared {
    const Problem& problem;
    const SqueezeOptions& settings;
    std::size_t count = 0;
    const Bundles& clusters;
    const std::vector<NetOrder>& orders;
    const std::vector<char>& member;
    const std::vector<char>& protecting;
    Nm pitch = 0;
    Nm farthest = 0;
    int slides = 0;
    Nm slide_pitch = 0;
    std::vector<Point> aside;
    std::vector<Point> wide;
    std::vector<Point> centre_ring;
    Kernel& kernel;
    Kernel& trial_kernel;
};

struct UnitState {
    UnitState(const UnitShared& s, const PathWork& i) : shared(s), item(i) {}
    const UnitShared& shared;
    const PathWork& item;
    Face face = Face::top;
    std::vector<char> in_group;
    std::vector<char> own;
    std::vector<std::size_t> holder;
    Nm floor = 1;
    std::vector<char> cut_rule;
    std::string cuts;
    std::map<std::string, std::size_t> share;
    std::set<std::string> exiled;
    Snapshot before;
    Kernel* cursor = nullptr;
    std::vector<char> seated;
    std::vector<char> unit;
    std::vector<char> kept_own;
    std::map<std::string, std::size_t> refusals;
    std::string failed;
    std::string order_text;
    std::map<std::size_t, std::string> refused_at;
    std::map<std::size_t, std::size_t> sensed_with;
    std::set<std::string> dispersed;
    std::vector<std::size_t> group_relaxed_parts;
};

using ViolationKey = std::tuple<int, std::size_t, std::size_t>;

Box pads_at(const Problem& problem, std::size_t part, const Pose& pose, const std::vector<std::size_t>& names);
Point middle(const Box& box);
double apart(Point first, Point second);
Nm on_grid(Nm value, Nm pitch);
const std::vector<std::size_t>& names_of(const PadGap& rule, std::size_t part);
std::size_t other_end(const PadGap& rule, std::size_t part);
std::string millimetres(Nm value);
bool stays(const Part& item);
Side nearest_side(const Board& board, const Box& box);
std::optional<std::size_t> inductor_sw_slot(const Problem& problem, const PadGap& rule, std::size_t inductor,
                                            std::size_t ic, Face face);
std::vector<PathWork> components_of_rules(std::size_t count, const std::vector<const PadGap*>& selected,
                                          bool allow_exile, bool allow_fallback);
std::vector<Box> placed_name_boxes(const Problem& problem, std::size_t part, const Pose& pose,
                                   const std::vector<std::size_t>& names);
std::vector<Box> turned_name_boxes(const Variant& var, Turn turn, const std::vector<std::size_t>& names);
Nm fast_squared_gap(const std::vector<Box>& first_boxes, const std::vector<Box>& local_boxes, Point at);
bool pose_less(const Pose& a, const Pose& b);

double rule_weight(const UnitState& state, const PadGap* rule);
bool rule_senses(const UnitState& state, const PadGap* rule);
bool rule_active(const UnitState& state, std::size_t index);
std::string lead_group_of(const UnitState& state);
std::string ranked_refusals(const UnitState& state);
bool subsystem_has_exilable(const UnitState& state, const std::string& subsystem);
PadGap make_lead_pin_rule(const Problem& problem, const NetOrder& rule);

Score score_unit_pose(const UnitState& state, std::size_t part, const Pose& pose);
bool seat_refused(UnitState& state, std::size_t part, const Pose& pose);
void collect_beside(UnitState& state, std::size_t part, const PadGap& rule, std::vector<Choice>& found);
std::vector<Choice> collect_seats(UnitState& state, std::size_t part);
std::optional<Choice> choose_unit_seat(UnitState& state, std::size_t part);
std::optional<Choice> first_seat_for_unit(UnitState& state, std::size_t part);

bool try_seat_sensor_cluster(UnitState& state, std::size_t due);

bool lift_unit_parts_and_taps(UnitState& state);
bool seat_protection_leads(UnitState& state);
bool compose_unit_order(UnitState& state, const std::string& lead);
void refine_unit_rounds(UnitState& state);
bool apply_unit_to_kernel(UnitState& state);

void reseat_pileup(const UnitState& state, const std::vector<std::size_t>& pileup, const std::vector<char>& in_pileup,
                   const Placement& saved_poses, bool minimize_anchor_gap);

ViolationKey violation_key(const Violation& violation);
std::vector<Violation> unit_breaches(const UnitState& state);
void resolve_unit_breaches(UnitState& state);

}
