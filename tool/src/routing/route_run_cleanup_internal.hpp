#pragma once

#include "route_run_internal.hpp"

#include "schgen/route_ampacity.hpp"
#include "schgen/route_branch.hpp"
#include "schgen/route_check.hpp"
#include "schgen/route_checkpoint.hpp"
#include "schgen/route_global.hpp"
#include "schgen/route_meander.hpp"
#include "schgen/route_pair.hpp"
#include "schgen/route_power.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <numeric>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace schgen::route::run_detail {

inline constexpr NamedConstant near_parallel_cos{"near_parallel_cos", 0.985, "ratio", "policy",
    "minimum absolute unit-vector dot product identifying a short near-parallel redundant overlapping track"};
inline constexpr NamedConstant near_acute_cos_min{"near_acute_cos_min", 0.020, "ratio", "policy",
    "minimum outgoing unit-vector dot product identifying an exposed near-vertex acute copper notch, stricter than the eighty-eight point five degree DFM threshold"};
inline constexpr NamedConstant near_acute_cos_max{"near_acute_cos_max", 0.995, "ratio", "policy",
    "maximum outgoing unit-vector dot product for near-vertex acute micro-loop edge pruning"};
inline constexpr NamedConstant near_notch_cos_max{"near_notch_cos_max", 0.985, "ratio", "policy",
    "maximum outgoing unit-vector dot product distinguishing a near-vertex acute V-notch from a collinear continuation"};
inline constexpr NamedConstant orthogonal_exit_max_cos{"orthogonal_exit_max_cos", 0.020, "ratio", "policy",
    "maximum outgoing unit-vector dot product allowed between a reshaped orthogonal exit leg and the kept near-vertex neighbor"};
inline constexpr NamedConstant elbow_chamfer_div{"elbow_chamfer_div", 2, "ratio", "policy",
    "divisor applied to the shorter L-elbow leg when sizing a forty-five-degree chamfered orthogonal-exit elbow"};
[[maybe_unused]] inline constexpr std::array route_run_cleanup_geom_local_registry{
    near_parallel_cos, near_acute_cos_min, near_acute_cos_max,
    near_notch_cos_max, orthogonal_exit_max_cos, elbow_chamfer_div};

inline constexpr NamedConstant micro_weld_tol{"micro_weld_tol", 25000, "nm", "policy",
    "maximum endpoint-to-vertex or endpoint-to-segment-interior offset welded directly to eliminate sub-25-um dangling micro-stubs"};
inline constexpr NamedConstant pad_graze_snap_tol{"pad_graze_snap_tol", 85000, "nm", "policy",
    "maximum distance outside a same-net pad edge within which an unanchored degree-1 track endpoint is snapped into the pad interior"};
inline constexpr NamedConstant pad_interior_inset{"pad_interior_inset", 50000, "nm", "policy",
    "target inward copper anchoring margin inside a pad boundary when a pad-grazing track endpoint cannot snap directly to pad center"};
inline constexpr NamedConstant t_junction_max_cos{"t_junction_max_cos", 0.020, "ratio", "policy",
    "maximum cosine magnitude allowed at a track T-junction or endpoint kiss weld, accepting angles down to eighty-eight point eight five degrees while preventing acute acid-trap corners"};
inline constexpr NamedConstant acute_hairpin_min_cos{"acute_hairpin_min_cos", 0.020, "ratio", "policy",
    "cosine of eighty-eight point eight five degrees for acute copper hairpin straightening, stricter than the eighty-eight point five degree DFM threshold"};
inline constexpr NamedConstant hairpin_vertex_tol{"hairpin_vertex_tol", 10, "nm", "policy",
    "endpoint snapping tolerance for detecting near-coincident degree-2 acute copper hairpin vertices"};
inline constexpr NamedConstant kiss_pullback_steps{"kiss_pullback_steps", 6, "steps", "policy",
    "number of discrete pullback distances tried when welding a kissing degree-1 stub with a two-segment knee"};
inline constexpr NamedConstant kiss_pullback_max_mult{"kiss_pullback_max_mult", 4.0, "ratio", "policy",
    "maximum pullback distance multiplier relative to the larger of track radius and kiss gap for a two-segment kiss weld"};
[[maybe_unused]] inline constexpr std::array route_run_cleanup_snap_local_registry{
    micro_weld_tol, pad_graze_snap_tol, pad_interior_inset, t_junction_max_cos,
    acute_hairpin_min_cos, hairpin_vertex_tol, kiss_pullback_steps, kiss_pullback_max_mult};

inline constexpr std::size_t invalid_cleanup_id = std::numeric_limits<std::size_t>::max();

struct CleanupSession {
    World& world;
    const Board& board;
    State& state;
    NetAudit audit;
    int net = no_net;
    std::size_t net_mark = 0;
    std::size_t changes = 0;
    bool state_changed = false;
    std::map<std::size_t, std::vector<std::size_t>> replaced;
    std::set<std::size_t> gone;
    std::vector<std::size_t> extra_items;
    std::set<std::size_t> owned_set;
    std::map<std::size_t, std::size_t> owned_slot;

    CleanupSession(World& w, State& s);
    void init_owned_set();
    void init_owned_slot();
    void mark_dead(std::size_t id, bool erase_slot = false);
    void record_replaced(std::size_t old_id, const std::vector<std::size_t>& new_ids,
                         bool inherit_coupled = false, bool track_slot = false, bool track_set = false);
    void record_extra(const std::vector<std::size_t>& new_ids, bool track_slot = false, bool track_set = false);
    void record_gone(std::size_t id, std::size_t slot_hint = invalid_cleanup_id, bool erase_coupled = false);
    bool pour_ok_for_layer(std::size_t layer) const;
    bool finalize(std::size_t& total_out, std::size_t s_idx, std::vector<char>* changed);
};

template <typename Fn>
std::size_t run_cleanup_states(World& world, std::vector<State>& states,
                               const std::vector<char>* filter, std::vector<char>* changed, Fn&& fn) {
    std::size_t total = 0;
    for (std::size_t s_idx = 0; s_idx < states.size(); ++s_idx) {
        if (filter && !(*filter)[s_idx]) continue;
        if (states[s_idx].job.terminals.empty()) continue;
        CleanupSession session(world, states[s_idx]);
        if (session.audit.owned.empty()) continue;
        fn(session);
        session.finalize(total, s_idx, changed);
    }
    return total;
}

struct CommitTrackOpts {
    bool replace_self = true;
    bool check_net_sound = true;
    bool check_pour = false;
    bool check_layer_pour = false;
    bool inherit_coupled = false;
    bool clear_non_sense_owner = false;
    bool track_slot = false;
    bool track_set = false;
};

struct CollapseOpts {
    double max_len = 0.0;
    bool inclusive_len = false;
    bool skip_coupled = true;
    bool anchor_pads_and_vias = true;
    bool include_keep_neighbors = true;
    bool check_long_oct_break = false;
    double acute_cos = 0.0;
    bool strict_dot_acute = true;
    bool repeat_until_fixed = false;
};

double dir_cos(Point a0, Point a1, Point b0, Point b1);
bool centerline_contact(Point a0, Point a1, Point b0, Point b1);
bool segments_strictly_cross(Point a, Point b, Point q0, Point q1);
bool item_placeable(const World& world, const Item& item);
Item make_track_seg(const Item& base, Point p_from, Point p_to, Nm rad);
bool is_compat_track(const Item& o, int net, std::size_t layer, const Item& ref_item, bool non_degenerate = true);
bool is_via_center_at(const World& world, int net, Point v, std::size_t layer, const Item& ref_item);
bool is_anchored_vertex_at(const World& world, int net, Point v, std::size_t layer, const Item& ref_item);
bool is_endpoint_deg1_simple(const World& world, int net, Point ep, std::size_t self_id, std::size_t layer,
                             const Item& ref_item, bool via_touch_any);
bool no_acute_at(const World& world, int net, Point vertex, Point next_pt, std::size_t layer,
                 const Item& ref_item, std::size_t ig1, std::size_t ig2, bool allow_collinear);
bool exact_seg_exists(const World& world, int net, Point a, Point b, std::size_t layer,
                      const Item& ref_item, std::size_t ig1 = invalid_cleanup_id, std::size_t ig2 = invalid_cleanup_id);
bool strictly_crosses_same_net(const World& world, int net, Point a, Point b, std::size_t layer,
                               const Item& ref_item, std::size_t ig1 = invalid_cleanup_id, std::size_t ig2 = invalid_cleanup_id);
bool segs_non_acute_and_clear(const World& world, int net, const std::vector<std::pair<Point, Point>>& segs,
                              std::size_t layer, const Item& ref_item, std::size_t ignore_id, bool check_self_pairs);
bool has_micro_leg(const std::vector<Point>& pts, double min_len);
Point snap_point_to_ends(Point pt, Point q0, Point q1, double tol);
std::vector<std::size_t> incident_tracks_at(const World& world, int net, Point v, std::size_t layer,
                                            const Item& ref_item, std::size_t ignore_id);
std::size_t count_acute_at(const World& world, int net, Point v, std::size_t layer,
                           const Item& ref_item, double min_cos = 0.0, bool strict_dot = true);
bool commit_track_items(CleanupSession& session, const std::vector<std::size_t>& remove_ids,
                        const std::vector<Item>& pieces, const CommitTrackOpts& opts,
                        std::vector<std::size_t>* out_laid = nullptr);
bool commit_track_segs(CleanupSession& session, std::size_t old_id, const Item& base_item,
                       const std::vector<std::pair<Point, Point>>& segs, Nm rad,
                       const CommitTrackOpts& opts, std::vector<std::size_t>* out_laid = nullptr);
std::size_t run_short_seg_collapse(CleanupSession& session, const CollapseOpts& opts);
bool run_collinear_merge_pass(CleanupSession& session, bool include_fixed_adj, bool repeat, bool check_net_sound);

bool try_snap_deg1_tip_or_pad(CleanupSession& session, std::size_t id, std::size_t idx, const Item& item,
                              std::size_t end_idx, const std::vector<std::size_t>& near_ids,
                              std::set<std::size_t>& stub_ids);

bool try_kiss_weld_end(CleanupSession& session, std::size_t id, std::size_t idx, const Item& item,
                       Point end_pt, Point other_pt, bool is_coupled);
void straighten_hairpin_vertices(CleanupSession& session);

bool heal_acute_prune_pass(CleanupSession& session);
bool heal_acute_vertex_pass(CleanupSession& session);
bool heal_acute_notch_pass(CleanupSession& session);

std::size_t track_degree_at(const World& world, int net, Point v, std::size_t layer,
                            const Item& ref_item, std::size_t ignore_id);
bool has_obtuse_bridge(const World& world, int net, Point vA, Point farA, Point vB, Point farB,
                       std::size_t layer, const Item& ref_item, std::size_t ig1, std::size_t ig2);
bool no_near_acute_at(const World& world, int net, Point v, Point next_pt, std::size_t layer,
                      const Item& ref_item, std::size_t ig1, std::size_t ig2);
bool pieces_valid_acute(const World& world, int net, const std::vector<Item>& pieces,
                        std::size_t layer, const Item& ref_item, std::size_t ig1, std::size_t ig2);
bool commit_replace_acute(CleanupSession& session, const std::vector<std::size_t>& remove_ids,
                          const std::vector<Item>& pieces, bool strict_acute = false);

std::size_t run_final_dedup_and_merge(CleanupSession& session);
std::size_t run_contract_sub_micron(CleanupSession& session);

}
