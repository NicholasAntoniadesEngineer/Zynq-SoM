#pragma once

#include "schgen/route_pair.hpp"
#include "schgen/route_check.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace schgen::route::pair_detail {

inline constexpr NamedConstant pair_breakout_hairpin_cos{"pair_breakout_hairpin_cos", 0.8660254037844386, "ratio", "policy",
    "cosine threshold for 30 degree cross-layer via foldback rejection inside uncoupled pair breakouts"};
inline constexpr NamedConstant pair_breakout_detour_headroom{"pair_breakout_detour_headroom", 1.5, "ratio", "policy",
    "breakout detour multiplier applied on one extra retry when standard uncoupled breakout detour caps reject a dense differential-pair span before single-ended fallback"};
inline constexpr NamedConstant pair_breakout_budget_floor{"pair_breakout_budget_floor", 50000, "points", "policy",
    "minimum lattice point budget for short uncoupled differential-pair breakouts before linear scaling with breakout distance"};
inline constexpr NamedConstant pair_breakout_budget_span{"pair_breakout_budget_span", 10000000, "nm", "policy",
    "reference breakout span length at which uncoupled differential-pair breakout search budget reaches full setup budget"};
inline constexpr NamedConstant guided_spine_budget_cap{"guided_spine_budget_cap", 350000, "points", "policy",
    "maximum posed-state lattice budget spent on a globally guided coupled spine search so blocked guide corridors fail fast before unguided high-greed recovery"};
inline constexpr NamedConstant unguided_spine_greed{"unguided_spine_greed", 2.0, "ratio", "policy",
    "minimum A-star greed ratio applied when retrying a coupled spine search without a global guide or after low-greed budget exhaustion"};
inline constexpr NamedConstant unguided_spine_budget_cap{"unguided_spine_budget_cap", 600000, "points", "policy",
    "maximum posed-state lattice budget for unguided high-greed coupled spine fallback searches across long board spans"};
inline constexpr NamedConstant pair_breakout_lead_step{"pair_breakout_lead_step", 2, "pitches", "policy",
    "base lattice pitch step for short obtuse lead-in and lead-out segments when recovering an uncoupled differential-pair breakout from acute stub or trunk foldback"};
inline constexpr NamedConstant pair_breakout_lead_attempts{"pair_breakout_lead_attempts", 2, "attempts", "policy",
    "number of discrete lead segment step multiples tried per obtuse or forward compass heading during uncoupled differential-pair breakout foldback recovery"};
inline constexpr NamedConstant pair_breakout_retry_budget{"pair_breakout_retry_budget", 12000, "points", "policy",
    "maximum lattice point budget spent on each obtuse lead-in or lead-out foldback recovery retry"};
inline constexpr NamedConstant pair_breakout_same_layer_via_mult{"pair_breakout_same_layer_via_mult", 4.0, "ratio", "policy",
    "via cost multiplier during uncoupled diff-pair breakout when pad and coupled spine tip already share the same copper layer to avoid asymmetric 0-vs-2 via hops"};
[[maybe_unused]] inline constexpr std::array route_pair_local_registry{
    pair_breakout_hairpin_cos, pair_breakout_detour_headroom, pair_breakout_budget_floor,
    pair_breakout_budget_span, guided_spine_budget_cap, unguided_spine_greed,
    unguided_spine_budget_cap, pair_breakout_lead_step, pair_breakout_lead_attempts,
    pair_breakout_retry_budget, pair_breakout_same_layer_via_mult};

struct Spot {
    double x = 0, y = 0;
};

struct PairLeg {
    std::size_t layer = 0;
    bool flipped = false;
    std::vector<Point> points;
};

struct SpineEnds {
    Point first_start{};
    Point second_start{};
    Point first_end{};
    Point second_end{};
    Point first_start_next{};
    Point second_start_next{};
    Point first_end_prev{};
    Point second_end_prev{};
};

struct BreakoutState {
    std::string stuck;
    bool tight_exceeded = false;
    bool headroom_exceeded = false;
    std::vector<double> joined;
    std::size_t total_opened = 0;
};

inline constexpr std::array<int, 8> compass_x{1, 1, 0, -1, -1, -1, 0, 1};
inline constexpr std::array<int, 8> compass_y{0, 1, 1, 1, 0, -1, -1, -1};

bool crosses_split(const Board& board, const Item& item);
bool crosses_split(const World& world, const Item& item);
Point centre_of(const Item& item);
Spot unit(Point from, Point to);
double side_of(Spot heading, Point first, Point second);
std::vector<Point> offset(const std::vector<Point>& spine, double by);
std::vector<Point> safe_offset(const std::vector<Point>& spine, double by);
bool folds_back_on(const World& world, Point from, Point to, std::size_t layer, const std::vector<std::size_t>& existing);
__int128 dot128(Point v, Point a, Point b);
bool segment_folds_on_stubs(const World& world, Point a, Point b, std::size_t layer,
                            const std::vector<std::size_t>& near_stubs, const std::vector<std::size_t>& far_stubs);
std::vector<Point> trim_front(const std::vector<Point>& pts, double amount);
std::vector<Point> trim_polyline(const std::vector<Point>& pts, double trim_start, double trim_end);
std::vector<Point> clean_pair_polyline(const std::vector<Point>& pts);
double point_to_seg_dist(Point pt, Point a, Point b);
std::vector<Point> via_lead_points(Point tip, Point prev, Point via_pt, Point other_via, double need_clear);
std::size_t snap_compass(double dx, double dy);
std::vector<std::size_t> reached_layers(const Board& board, int first, int second, bool check_both,
                                        const Item& one, const Item& two);
Point tip_of(const World& world, const std::vector<std::size_t>& items);
double group_copper_length(const World& world, const std::vector<std::size_t>& group);

PairGate compute_pair_gate(const World& world, const SearchSetup& setup, int first, int second,
                           const std::vector<std::size_t>& first_items, const std::vector<std::size_t>& second_items,
                           Point opposite_mid);
PairShape build_pair_shape(const Board& board, int second, const NetClass& entry);
bool extract_pair_legs(const Path& path, bool track_flip, std::vector<PairLeg>& legs);
std::vector<double> compute_pair_leg_signs(const std::vector<PairLeg>& legs, const PairTips& tips, bool apply_flip);

bool lay_pair_spine(World& world, const SearchSetup& spine_setup, int first, int second, const NetClass& entry,
                    const PairShape& shape, const PairEnds& ends, const std::vector<PairLeg>& legs,
                    const std::vector<double>& signs, PairResult& result, SpineEnds& out_ends,
                    std::optional<Point>& failed_hub, std::string& spine_why);

bool join_pair_end(World& world, const SearchSetup& own, int first, int second,
                   const std::vector<std::size_t>& first_pads, Point first_anchor, Point first_trunk_next,
                   const std::vector<std::size_t>& second_pads, Point second_anchor, Point second_trunk_next,
                   std::size_t on, bool is_near, Nm skew_most, double prior_skew, double near_stub_diff,
                   double end_skew_tol, double breakout_cap, double max_detour_cap, bool allow_asym_vias,
                   PairResult& result, BreakoutState& state, bool& out_tight, bool& out_headroom);

bool off_plane_blocked(const World& world, const Item& item);
bool run_kelvin_tier1(World& world, const SearchSetup& setup, int first, int second, const KelvinEnds& ends,
                      const PairShape& shape, const PairTips& tips, Nm track_w, Nm track_r, Nm gap, Nm apart_by,
                      Nm reach, bool surface_only, const std::vector<std::size_t>& use_near,
                      const std::vector<std::size_t>& use_far, PairResult& result,
                      std::size_t& total_opened, std::string& last_why);
bool run_kelvin_tier2(World& world, const SearchSetup& setup, int first, int second, const KelvinEnds& ends,
                      const PairTips& tips, Nm track_w, Nm track_r, Nm gap,
                      const std::vector<std::size_t>& shared_outer, PairResult& result,
                      std::size_t& total_opened, std::string& last_why);

}
