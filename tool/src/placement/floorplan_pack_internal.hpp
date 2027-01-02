#pragma once

#include "floorplan_internal.hpp"
#include "native_audit_quantize_internal.hpp"
#include "schgen/layout_adapter.hpp"
#include "pack_refine_internal.hpp"
#include "constraint_order_internal.hpp"
#include "edge_translation_internal.hpp"
#include "near_translation_domain_internal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <deque>
#include <limits>
#include <unordered_map>

namespace schgen::floorplan_detail::pack_detail {

template<class Map>
const typename Map::mapped_type& map_get(const Map& map, const typename Map::key_type& key) {
    const auto it = map.find(key);
    static const typename Map::mapped_type empty{};
    return it == map.end() ? empty : it->second;
}

inline char edge_char(const std::string& edge) {
    return edge.empty() ? '\0' : edge.front();
}

inline void apply_pose(FloorplanBlock& b, const Pose& p) {
    b.x = p.x;
    b.y = p.y;
    b.w = p.w;
    b.h = p.h;
}

template<class Map>
auto save_entry(const Map& map, const typename Map::key_type& key) {
    const auto it = map.find(key);
    return it == map.end() ? std::optional<typename Map::mapped_type>{}
                           : std::optional<typename Map::mapped_type>{it->second};
}

template<class Map>
void restore_entry(Map& map, const typename Map::key_type& key,
                   const std::optional<typename Map::mapped_type>& saved) {
    if (saved) map.insert_or_assign(key, *saved);
    else map.erase(key);
}

struct StitchWindowGuard {
    Occupancy& occ;
    const std::vector<Box4>& windows;
    double sx, sy;
    QuantizationCounts* counts;
    bool active;
    StitchWindowGuard(Occupancy& o, const std::vector<Box4>& w, double x, double y,
                      QuantizationCounts* c, bool on)
        : occ(o), windows(w), sx(x), sy(y), counts(c), active(on) {
        if (active)
            for (const auto& sw : windows)
                occ.add(sx + sw.x0, sy + sw.y0, sw.x1 - sw.x0, sw.y1 - sw.y0,
                        {}, {}, occ_top, {}, counts);
    }
    ~StitchWindowGuard() {
        if (active)
            for (const auto& sw : windows)
                occ.remove(sx + sw.x0, sy + sw.y0, sw.x1 - sw.x0, sw.y1 - sw.y0,
                           {}, {}, occ_top, {}, counts);
    }
};

struct FaceBoxGuard {
    Occupancy& occ;
    std::vector<std::tuple<Box4, int>> boxes;
    QuantizationCounts* counts;
    FaceBoxGuard(Occupancy& o, std::vector<std::tuple<Box4, int>> b, QuantizationCounts* c)
        : occ(o), boxes(std::move(b)), counts(c) {
        for (const auto& [r, m] : boxes)
            occ.add(r.x0, r.y0, r.x1 - r.x0, r.y1 - r.y0, {}, {}, m, {}, counts);
    }
    ~FaceBoxGuard() {
        for (const auto& [r, m] : boxes)
            occ.remove(r.x0, r.y0, r.x1 - r.x0, r.y1 - r.y0, {}, {}, m, {}, counts);
    }
};

struct PackContext {
    Engine& engine;
    bool compact;
    std::size_t first_pose_skip;
    bool* selected_pose;
    bool victim_shapes;
    bool incoming_shapes;
    bool daughter_area_first;
    int daughter_edge_align;
    bool daughter_balance_faces;
    QuantizationCounts* counts;
    double bw, bh;
    double daughter_top_load = 0.0;
    double daughter_bot_load = 0.0;
    int policy;
    const std::map<FloorplanShapeKey, std::vector<Comp>>& co;
    const std::map<std::string, std::vector<Shape>>& shapes;
    int som_mask, edge_mask;
    Pose som_occ;
    std::vector<Comp> som_comps;
    std::map<std::string, std::vector<Comp>> edge_comps;
    double lattice_step;
    double pack_clear = clear;
    std::optional<Occupancy> occ;
    std::vector<Box4> corners;
    std::map<std::string, FloorplanPoint> centers;
    std::vector<FloorplanBlock*> order, placed;
    std::map<std::string, std::vector<Comp>> chosen;
    std::map<std::pair<std::string, int>, std::tuple<double, double, double, double>> near_domains;
    bool trace_choices;
    std::set<std::string> traced_choices;
    std::set<std::string> initial_shape_choices;
    int evict_budget = reseat_evict_budget;
    bool first_recovery = true;
    const std::atomic<std::size_t>* cancel_winner = nullptr;
    std::size_t trial_index = 0;
    std::vector<const FloorplanBlock*> live_in_occ{};
    std::vector<std::string> daughter_promote_after_bga{};
    std::optional<FloorplanPoint> fill_anchor{};

    bool is_cancelled() const {
        return cancel_winner != nullptr
            && trial_index > cancel_winner->load(std::memory_order_relaxed);
    }

    void rejected(const std::string& stage, const std::string& subject, bool phase_compact,
                  const std::vector<std::string>& diagnostics = {}) const;
    void occ_put(const FloorplanBlock& b);
    void occ_pull(const FloorplanBlock& b);
    std::optional<Box4> selected_hull(const std::string& name, int shape_index) const;
    void near_domain(const FloorplanBlock& b, int shape_index,
                     std::tuple<double, double, double, double>& window);
    bool has_stitch_monolith(const std::vector<Comp>& comps) const;
    std::optional<Pose> place_near_block(const FloorplanBlock& b, int shape_index, FloorplanPoint a,
                                         double w, double h, Halo reach, Halo inset, int mask,
                                         const std::vector<Comp>& comps,
                                         const FloorplanBlock* evicted);
    bool seat_block(FloorplanBlock& b, FloorplanPoint a, const FloorplanBlock* evicted);
    std::vector<std::size_t> shape_trial_order(const std::vector<Shape>& variants) const;
};

bool pack_edge_blocks(PackContext& ctx, bool* order_independent_failure);
void init_pack_occupancy(PackContext& ctx, const std::string& promote);
bool retry_seat_block(PackContext& ctx, FloorplanBlock& b, FloorplanPoint a);
bool seat_and_refine_interior(
    PackContext& ctx, std::string* failed_subject,
    const std::optional<FloorplanPoint>& first_anchor,
    const std::optional<FloorplanPoint>& second_anchor,
    const std::optional<FloorplanPoint>& third_anchor,
    const std::optional<FloorplanPoint>& fill_anchor = std::nullopt);
bool legalize_and_verify_pack(PackContext& ctx);
double daughter_plan_conflict(const Engine& eng);
struct DaughterArrayJackMetrics {
    std::size_t edges = 0;
    std::size_t crossings = 0;
    std::size_t cross_ew = 0;
    std::size_t cross_ns = 0;
    double wirelength_mm = 0.0;
    double orient_score_mm = 0.0;
};
bool daughter_bay_seed(const Engine& eng);
bool daughter_is_array_block(const PackContext& ctx, const std::string& name);
std::optional<FloorplanPoint> daughter_receptacle_centroid(
    const Engine& eng, const std::string& sheet);
std::optional<FloorplanPoint> daughter_receptacle_bay_center(const Engine& eng);
DaughterArrayJackMetrics daughter_array_jack_metrics(
    const Engine& eng, const std::string& sheet, int shape_idx, double bx, double by);
std::size_t daughter_array_total_crossings(const Engine& eng);
double daughter_array_total_orient_score(const Engine& eng);

}
