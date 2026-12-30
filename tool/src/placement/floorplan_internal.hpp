#pragma once

#include "schgen/floorplan.hpp"
#include "schgen/experiment_observers.hpp"
#include "schgen/legalize.hpp"
#include "schgen/pack.hpp"
#include "schgen/pack_anchor.hpp"
#include "schgen/pack_edges.hpp"
#include "schgen/pack_refine.hpp"
#include "schgen/quantize.hpp"
#include "schgen/turn.hpp"

#include <array>
#include <algorithm>
#include <atomic>
#include <memory>
#include <tuple>

namespace schgen::floorplan_detail {

// Ranking consumes validated metrics; aggregate wire reference is not a gate.
using OutlineCandidate=std::tuple<double,double,double,double,double>; // area,w,h,estimate,reference
inline bool prefer_outline(const OutlineCandidate& a,const OutlineCandidate& b) {
    return std::tie(std::get<0>(a),std::get<3>(a),std::get<1>(a),std::get<2>(a))<
           std::tie(std::get<0>(b),std::get<3>(b),std::get<1>(b),std::get<2>(b));
}

inline std::vector<std::size_t> shape_area_trial_order(const std::vector<double>& areas) {
    std::vector<std::size_t> order;
    for(std::size_t i=0;i<areas.size();++i)order.push_back(i);
    std::stable_sort(order.begin(),order.end(),[&](auto a,auto b){return areas[a]<areas[b];});
    return order;
}

// Scarcity is the number of permitted choices, not the registry size. A
// selected shape does not retain flexibility from its disallowed alternatives.
template<class Eligible>
inline std::size_t permitted_shape_count(std::size_t registered,std::optional<int> selected,
                                        Eligible eligible) {
    if(selected)return *selected>=0&&static_cast<std::size_t>(*selected)<registered&&
        eligible(static_cast<std::size_t>(*selected))?1:0;
    std::size_t count=0;
    for(std::size_t index=0;index<registered;++index)if(eligible(index))++count;
    return count;
}
inline std::size_t permitted_shape_count(std::size_t registered,std::optional<int> selected) {
    if(!selected)return registered;
    return *selected>=0&&static_cast<std::size_t>(*selected)<registered?1:0;
}

using board_decision_policy::floorplan::clear;
inline constexpr double edge_margin = 10, mh_corner = 10;
inline constexpr double edge_depth_cap = 15, edge_band_relief = 4;
inline constexpr double overmold_plug_width = 22, overmold_copper_half_width = 8;
inline constexpr double edge_inset = 1.5, cable_gap = 20;
inline constexpr double overmold_gap = overmold_plug_width / 2 - overmold_copper_half_width;
inline constexpr double som_halo = 7, edge_band = edge_depth_cap - edge_band_relief, perimeter = 3, fill = .60;
inline constexpr double som_pad = 1.5, som_seat_band = 6, dec_inset = 6;
inline constexpr double mh_inset = 5, edge_pad_clear = .4;
inline constexpr int occ_top = 1, occ_bottom = 2, occ_punch = 3;
inline constexpr int min_subject_pins = 3;
inline constexpr double edge_seat_pull_weight = 60;
inline constexpr double occ_step = 1.0, frontier_half = .05 + 1e-9;
inline constexpr double anchor_zone_weight = .25, anchor_som_weight = 7, anchor_affinity_power = 1.6;
inline constexpr double affinity_floor = .05;
inline constexpr int reseat_evict_budget = 3, refine_span = 40;

bool starts(const std::string& value, const std::string& prefix);
std::set<std::string> deferred_connector_names(const std::string& expectation,const std::set<std::string>& reserving);
std::string number(double value, int precision = -1);
std::string repr(const std::string& value);
JsonNode jvalue(const std::string& value);
JsonNode jvalue(const char* value);
JsonNode jvalue(double value);
JsonNode jvalue(int value);
JsonNode jvalue(bool value);
JsonNode jobject(std::vector<std::pair<std::string, JsonNode>> fields);
JsonNode jarray(std::vector<JsonNode> values);
JsonNode point_json(FloorplanPoint point);
JsonNode halo_json(Halo halo);
int side_mask(const std::string& side);
bool overmold(const ConnectorFacts& facts, const FloorplanBlock& block);

struct CachedFootprint {
    Box4 bbox;
    std::optional<Box4> body;
    int pins = 0;
    bool has_thru = false;
    bool is_bga = false;
    // name,type,x,y,angle,width,height, as returned by scan_mod_pads.
    std::vector<std::tuple<std::string, std::string, double, double, double,
                           double, double>> pads;
};
struct Shape {
    double w = 0, h = 0;
    Halo reach, inset;
    std::string side = "top";
    std::vector<Comp> comps;
    std::vector<Box4> emi_top, emi_bot, ic_top, ic_bot, ep_top, ep_bot, sens_top, sens_bot, pour_top, pour_bot;
    std::vector<Box4> xtal_top, xtal_bot;
    std::vector<Box4> bga_shadow_top, bga_shadow_bot, multipin_top, multipin_bot;
    std::vector<Box4> mp_court_top, mp_court_bot;
    std::vector<std::pair<Box4, std::size_t>> diff_jack_top;
};
struct SideOffer {
    std::string offered, chosen;
    int shape = 0;
    std::optional<double> incumbent, challenger;
};
struct CrossPart {
    enum class Owner { Zone, SomJack, Decoupling, MountingHole } owner;
    std::string ref, sheet, key, footprint, base_side;
    int owner_index = 0;
    FloorplanPoint offset{};
    std::map<int, FloorplanPoint> shape_offsets;
    std::map<int, std::map<std::string, std::vector<FloorplanPoint>>> pad_positions;
    std::size_t key_sheet_id = 0;
    std::size_t sheet_id = 0;
    int conn_edge_dir = 0;
    Box4 conn_pad_box{};
    std::vector<std::optional<FloorplanPoint>> shape_offsets_vec;
    std::vector<std::uint8_t> shape_side_vec;
    std::vector<std::vector<FloorplanPoint>> pad_table;
};
struct CrossNetPin {
    std::size_t part;
    std::string pin;
    std::vector<int> pad_slot_by_shape{};
};
struct CrossNet {
    std::string name;
    std::vector<CrossNetPin> pins;
    double via_cost = 0;
};

class Engine {
public:
    explicit Engine(const FloorplanInput& input);
    FloorplanPlan run();
    const FloorplanInput& in;
    FloorplanPlan plan;
    // Search history must survive restoration of a candidate layout.
    std::set<std::string> rejected_subjects;
    std::map<std::string,std::size_t> rejection_reasons;
    std::string rejection_text() const;
    std::map<std::string, const CircuitSheetIr*> sheets;
    std::map<std::string, std::string> module_sheet_of;
    const std::string& module_sheet(const std::string& connector) const {
        const auto found = module_sheet_of.find(connector);
        if (found == module_sheet_of.end()) throw FloorplanError("floorplan: no sheet carries module connector " + connector);
        return found->second;
    }
    std::map<std::string, CachedFootprint> footprint_cache;
    std::map<std::string, FloorplanPoint> zbox;
    std::map<std::string, std::string> edge_of;
    std::map<std::string, std::vector<std::pair<std::string, double>>> affinity;
    std::map<std::string, double> som_pull;
    std::map<std::pair<std::string, std::string>, int> channel_demand;
    std::array<std::map<FloorplanShapeKey, std::vector<Comp>>, 2> components;
    std::array<std::map<std::string, std::vector<Shape>>, 2> shape_sets;
    std::map<std::string, SideOffer> side_offers;
    std::map<std::string,int> owned_shape_choices;
    using ShapeChoiceTrace=std::vector<std::pair<std::string,std::vector<int>>>;
    ShapeChoiceTrace* shape_replay_trace=nullptr;
    bool shape_replay_trace_started=false;
    std::map<std::string,int> shape_replay_choices;
    std::vector<CrossPart> cross_parts;
    struct EscapeRow {
        std::string name;
        FloorplanPoint offset;
        double rotation=0,lo=0,hi=0;
        int row=0;
        ContactGeom contacts;
    };
    std::vector<EscapeRow> escape_rows;
    std::vector<CrossNet> cross_nets;
    std::vector<Box4> daughter_stitch_windows;
    std::vector<Box4> daughter_escape_corridors;
    std::map<std::string, std::map<std::string, std::string>> ref_pad_nets;
    std::map<std::string, int> ref_escape_nets;
    std::map<std::string, std::set<std::size_t>> ref_diff_jacks;
    struct CrossCostMemo {
        std::vector<std::tuple<double,double,int,int>> points;
        std::vector<std::uint8_t> flags;
        double via_cost=0,value=0;
        bool valid=false;
    };
    // One exact last-input entry per net, scoped to this Engine/solve. Never
    // reuse by shape index or bounding box: actual pin poses and faces matter.
    std::vector<CrossCostMemo> cross_cost_memo;
    std::map<std::string, std::vector<std::size_t>> nets_by_sheet;
    std::map<std::string, Box4> connector_pad_boxes;
    std::map<std::string, std::size_t> sheet_to_id;
    std::vector<std::uint8_t> sheet_has_shapes;
    std::vector<std::size_t> sheet_shape_count;
    std::size_t cross_sheet_count = 0;
    std::size_t prepared_parts_size = 0;
    std::size_t prepared_nets_size = 0;
    std::size_t prepared_pins_total = 0;
    std::size_t prepared_shape_offsets_total = 0;
    std::size_t prepared_pad_entries_total = 0;
    bool cross_index_ready = false;
    std::vector<const FloorplanBlock*> est_block_by_sheet;
    std::vector<int> est_sel_by_sheet;
    std::vector<std::optional<FloorplanPoint>> est_positions;
    std::vector<int> est_net_sheet_local;
    std::vector<std::size_t> est_touched_sheets;
    std::vector<std::uint8_t> est_flags;
    std::vector<std::tuple<double, double, int, int>> est_points;
    double far_ceil = 0, max_reach = 0, raw_area = 0;
    int n_sub = 0, n_impedance = 0;
    std::string impedance_classes;
    FloorplanPoint offset{};
    // Per-attempt search state, never persisted into project policy.
    int compact_order = 0;
    // Single invocation-owned search-order hint, never cached geometry or
    // acceptance evidence. Changed geometry is always checked afresh.
    using ContinuationKey=std::tuple<double,double,bool,bool,int>;
    std::optional<std::pair<ContinuationKey,std::size_t>> continuation_hint;
    // An ordering hint only. Replayed choices are reseated and checked afresh.
    std::optional<std::pair<ContinuationKey,std::map<std::string,int>>> shape_replay_hint;

    std::vector<FloorplanBlock*> blocks();
    std::set<FloorplanShapeKey> component_shapes;
    int reservation_mask(const std::string& sheet,int index,const std::string& side) const {
        return component_shapes.count({sheet,index})?0:side_mask(side);
    }
    const CachedFootprint& footprint(const std::string& key) const;
    std::optional<std::string> resolved(const CircuitPartIr& part) const;
    FloorplanPoint part_dims(const std::string& footprint) const;
    double sheet_area(const CircuitSheetIr& sheet, double factor) const;
    std::vector<const CircuitPartIr*> zone_parts(const CircuitSheetIr& sheet) const;
    void initialize();
    void prepare_geometry();
    void prepare_cross();
    void build_cross_index();
    bool cross_index_matches() const;
    void prepare_escape_rows();
    std::vector<std::pair<std::string,Box4>> current_escape_corridors();
    double packing_area_bound(bool free);
    double estimate(const std::vector<const FloorplanBlock*>& blocks,
                    const std::string& only_sheet = {});
    std::optional<double> evaluate_estimate(const std::vector<const FloorplanBlock*>& blocks,
                                           const std::string& only_sheet, bool score);
    std::optional<double> evaluate_estimate_fallback(const std::vector<const FloorplanBlock*>& blocks,
                                                     const std::string& only_sheet, bool score);
    double estimate();
    std::pair<Halo, Halo> fanout(const FloorplanZoneShape& shape);
    std::vector<Comp> zone_components(const FloorplanZoneShape& shape,
                                      bool pad_punch, QuantizationCounts* counts, bool primary_components=false) const;
    std::vector<Box4> pad_boxes(const std::string& key, double rotation,
                                bool thru_only = false) const;
    void board_size(double w, double h);
    bool attempt_pack(bool compact);
    bool attempt_shape_replays(bool compact);
    bool attempt_pack_impl(bool compact,bool* order_independent_failure=nullptr,
                           const std::string& promote={},std::string* failed_subject=nullptr,
                           std::size_t first_pose_skip=0,bool* selected_pose=nullptr,
                           bool victim_shapes=false,bool incoming_shapes=false,
                           std::optional<FloorplanPoint> first_anchor=std::nullopt,
                           std::optional<FloorplanPoint> second_anchor=std::nullopt,
                           std::optional<FloorplanPoint> third_anchor=std::nullopt,
                           bool daughter_area_first=true,
                           int daughter_edge_align=0,
                           const std::atomic<std::size_t>* cancel_winner=nullptr,
                           std::size_t trial_index=0,
                           bool daughter_balance_faces=false,
                           const std::vector<std::string>* promote_after_bga=nullptr,
                           std::optional<FloorplanPoint> fill_anchor=std::nullopt);
    double refine_screened_incumbent(double incumbent_estimate);
    void choose_connector_shapes();
    PackAnchorIn anchor_row(const FloorplanBlock& b,
                            const std::map<std::string, FloorplanPoint>& centers) const;
    std::vector<Box4> som_keepouts() const;
    void ledger_initial(double seed_w, double seed_h);
    void ledger_open();
    void ledger_pass(bool free);
    void ledger_sides();
    void calc(const std::string& name, JsonNode value,
              std::vector<std::pair<std::string, JsonNode>> inputs,
              const std::string& step = "floorplan.sizing");
    void fallback(const std::string& name);
    double quantize(const std::string& name, double value);
};

}  // namespace schgen::floorplan_detail
