#pragma once

#include "schgen/schematic_place.hpp"
#include "schgen/named_constant.hpp"
#include "schgen/quantize.hpp"
#include "schgen/schematic_grid.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string_view>
#include <tuple>
#include <unordered_map>

namespace schgen::schematic_place {

inline constexpr double U = symbol_grid;
inline constexpr NamedConstant spatial_cell_mm{
    "spatial_cell_mm", 20.32, "mm", "policy",
    "grid bucket size for the schematic placement spatial box index equal to eight 2.54 mm pin pitches"};
inline constexpr NamedConstant spatial_key_shift{
    "spatial_key_shift", 32, "bits", "definition",
    "bit shift packing two 32-bit spatial bucket coordinates into a 64-bit hash key"};
inline constexpr std::array schematic_place_registry{spatial_cell_mm, spatial_key_shift};
inline constexpr double NC_MARKER = 1.27;
inline constexpr RoutePoint A4_CENTER{148.59, 100.33}, A3_CENTER{210.82, 148.59};
inline constexpr double A3_TITLEBLOCK_LEFT = 300.0, A3_TITLEBLOCK_TOP = 252.9;
inline constexpr double TITLEBLOCK_MARGIN = 4.0, PAPER_H_BUDGET = 240.0, PAPER_W_BUDGET = 330.0;
inline constexpr double CHAR_W = 0.95, TEXT_SIZE = 1.27, LINE_H = 1.6;
inline constexpr double GLABEL_PAD_LEN = 2.0, GLABEL_H = 2.2, GLABEL_INSET = 0.254;
inline constexpr double PASSIVE_SPAN = 6 * U, RAIL_SYMBOL_SPAN = 4 * U, LADDER_JOG_PITCH = 2 * U;
inline constexpr double TEXT_GAP = 0.42, PIN_CLEAR = 0.01;
inline constexpr int SEAT_SEARCH_STEPS = 60;
inline constexpr double ESCAPE_TEXT_CLEAR = U;
inline constexpr long TRUNK_ENCLOSED_LIMIT = 2;
inline constexpr int TAP_STUB_STEPS = 12;
inline constexpr double TAP_STUB_MARGIN = 0.25;
inline constexpr double PATH_TAG_RISE = 4 * U;
inline constexpr double PACK_WIDTH_BUDGET = 380.0, PACK_GAP = 2 * U, PACK_STEP = 2 * U;
struct Tuned { double value; const char* basis; };
inline constexpr Tuned COORDINATE_DECIMALS{3, "decimal places every planned coordinate is rounded to, the precision SchematicPlacement::plan keeps"};
inline constexpr Tuned STEM_ROUNDING{1e-6, "tolerance the router adds before it counts the grid steps of a pin stem"};
inline constexpr Tuned PIN_ESCAPE{2, "grid steps kept free in front of every pin of a multi-pin part while a part is seated beside a net: one 2.54 mm pin pitch, the shortest wire a pin leaves on"};
inline constexpr Tuned GRAFT_REACH{24, "rings of one pin pitch searched around each drawn point of a net: 61 mm, a quarter of the A4 drawing width"};
inline constexpr Tuned GRAFT_NEAR{4, "rings within which every part hanging from a seated part's far pin must seat too, or the seat is refused: one port run, the stand-off the pin fan-out gives a hung part"};
inline constexpr Tuned GRAFT_APART{8, "grid units between the drawing and a part seated with no drawn net to hang from, the gap the passive columns below the sheet use"};
inline constexpr Tuned LABEL_BELOW{270, "rotation in degrees of a port label closing a wire that runs down, as the series port columns draw it"};
inline constexpr Tuned LABEL_ABOVE{90, "rotation in degrees of a port label closing a wire that runs up, as the port strap columns draw it"};
inline constexpr Tuned LABEL_LEFT{180, "rotation in degrees of a label closing a wire that runs left, as the pin fan-out draws it"};
inline constexpr Tuned QUARTER_TURN{90, "degrees between the orientations a schematic symbol can be drawn in"};
inline constexpr Tuned FULL_TURN{360, "degrees in one turn, the end of the orientations tried for a seated part"};
inline constexpr double GRAFT_STEP = 2 * U;
inline constexpr std::string_view LABEL_STYLE = "label";
inline constexpr std::string_view PIN_NET_MARK = "~";
inline constexpr Tuned LABEL_ROUNDS{4, "signal nets the label fallback may draw by labels on one page, one per round: the feedback loop of a cross-coupled transistor pair runs through at most four nets, the input and the output net of each transistor, so four rounds can cut every net of such a loop (the motor carrier's battery cut-off latch needed two); each round costs one more full placement of the page"};
inline constexpr Tuned HALF_TURN{180, "degrees between a rail symbol drawn upright, ground body below its pin and supply body above, and the same symbol drawn upside down"};
inline constexpr Tuned HOOK_RISE{4, "grid steps a rail stub may run on along its own way before it turns to seat its symbol upright: 10.16 mm, room for a ground symbol body and its value text (about 5 mm) twice over beside the stub it leaves"};
inline constexpr Tuned HOOK_REACH{10, "pin pitches a rail stub may turn aside to seat its symbol upright: 25.4 mm, the farthest the rail stub spot search turns aside from its pin"};
inline constexpr Tuned HOOK_PROBE{0.2, "mm a probe of a planned wire keeps short of its own ends, so the wire it continues does not count against it, as the rail stub search probes its stubs"};
// Count attempted scalar entry, including a throwing quantizer; no arithmetic replay.
inline double gsnap(double v, QuantizationCounts* counts) {
    return schematic_grid::gsnap(v, U, counts);
}
// Count attempted scalar entry, including a throwing quantizer; no arithmetic replay.
inline double gfloor(double v, QuantizationCounts* counts) {
    return schematic_grid::gfloor(v, U, counts);
}
// Count attempted scalar entry, including a throwing quantizer; no arithmetic replay.
inline double gceil(double v, QuantizationCounts* counts) {
    return schematic_grid::gceil(v, U, counts);
}

// Python dictionaries iterate in insertion order, including after erasing and
// reinserting a key. References/iterators invalidate on insertion or erasure;
// shared Trunk/FloatChain payloads preserve the shallow aliases Python uses.
template <typename T> class OrderedMap {
public:
    using Entries = std::vector<std::pair<std::string, T>>;
    auto begin() { return entries_.begin(); }
    auto end() { return entries_.end(); }
    auto begin() const { return entries_.begin(); }
    auto end() const { return entries_.end(); }
    auto find(const std::string& key) {
        return std::find_if(begin(), end(), [&](const auto& item) { return item.first == key; });
    }
    auto find(const std::string& key) const {
        return std::find_if(begin(), end(), [&](const auto& item) { return item.first == key; });
    }
    bool contains(const std::string& key) const { return find(key) != end(); }
    T& operator[](const std::string& key) {
        const auto it = find(key);
        if (it != end()) return it->second;
        entries_.emplace_back(key, T{});
        return entries_.back().second;
    }
    T& at(const std::string& key) {
        const auto it = find(key);
        if (it == end()) throw SchematicPlaceError("missing placement key: " + key);
        return it->second;
    }
    const T& at(const std::string& key) const {
        const auto it = find(key);
        if (it == end()) throw SchematicPlaceError("missing placement key: " + key);
        return it->second;
    }
    bool erase(const std::string& key) {
        const auto it = find(key);
        if (it == end()) return false;
        entries_.erase(it);
        return true;
    }
    bool empty() const { return entries_.empty(); }
    std::size_t size() const { return entries_.size(); }
    void clear() { entries_.clear(); }
    const Entries& entries() const { return entries_; }
private:
    Entries entries_;
};

using Point = RoutePoint;
using Refs = std::vector<std::string>;
using RefMap = OrderedMap<Refs>;
using PinKey = std::pair<std::string, std::string>;
using Handled = std::set<std::tuple<std::string, std::string, std::string>>;
struct Leg { std::string ref, a, b; };
struct FloatLeg { std::string ref, far, kind; };
using FloatLegs = OrderedMap<std::vector<FloatLeg>>;
struct ChainEnd { std::string ref, net, far, kind; };
struct FloatChain {
    std::string kind, root;
    std::vector<Leg> legs;
    RefMap hangs;
};
using ChainPtr = std::shared_ptr<FloatChain>;
struct Line {
    std::string net;
    Point pin_pt;
    std::optional<std::string> attach;
    std::optional<std::pair<std::string, std::string>> attach_div;
    std::string net_class = "port", pin_etype;
    bool force_label = false;
    std::string attach_kind;
    ChainPtr chain;
};
struct TrunkDirect { Point pin_pt; std::string side; };
struct TrunkRung {
    std::string net;
    Point pin_pt;
    std::string kind;
    Refs legs;
    double row = 0.0;
};
struct Trunk {
    std::string net, zone = "below";
    std::vector<TrunkDirect> direct;
    std::vector<TrunkRung> rungs;
    Refs terms;
    std::vector<ChainPtr> chains;
    std::vector<double> nodes;
    double y = 0.0;
};
using TrunkMap = OrderedMap<std::shared_ptr<Trunk>>;
struct Stage { std::string kind, out, sw, inductor; };
using StageMap = OrderedMap<Stage>;
struct PinAt { const SymbolPin* pin; Point point; };
struct RailPin { const SymbolPin* pin; Point point; const CircuitNetIr* net; };
using PinPositions = OrderedMap<Point>;
struct PlacedBody {
    std::size_t part_index;  // Stable across vector reallocations, unlike a reference.
    const SymbolDef* symbol;
    VisualBox body;
    OrderedMap<std::vector<PinAt>> sides;
};
struct SideTip { std::string ref, number, side; Point point; };
struct TipGroup { Point first; std::vector<Point> rest; };
struct FacingPair { std::string net; Point a, b; std::vector<Point> a_extra, b_extra; };
struct ChainScore { std::array<int, 3> score; OrderedMap<int> orient; };
struct RungIslet { std::string trunk_net, far_net, ref; };
struct OpenStub { std::string net; Point at; int rotation; };
struct TrunkTap { std::size_t path = 0; double node = 0.0; Point pin; std::string side; };
struct PathLink { std::string ref, a, b; bool multi = false; };
struct PowerPath { Refs nets; std::vector<PathLink> links; std::optional<std::string> source, sink; };
struct PlacementMark {
    std::size_t parts = 0, powers = 0, hlabels = 0, llabels = 0, no_connects = 0, boxes = 0, stubs = 0;
    OrderedMap<std::size_t> plans;
};

class UnmatchedTopology : public SchematicPlaceError {
public:
    using SchematicPlaceError::SchematicPlaceError;
};
struct ReservedWire { std::string net; Point a, b; };
struct Checkpoint {
    PlacementMark mark;
    std::size_t powers = 0, flags = 0;
    std::set<std::string> done, bridged;
};
struct Occupancy {
    std::unordered_map<std::uint64_t, std::string> fixed, wired, guard;
    bool strict = false;
    RouteGrid walls;
    std::vector<VisualSegment> wires;
    std::unordered_map<std::uint64_t, std::vector<std::size_t>> box_buckets;
    std::size_t box_count = 0;
};

class SpatialBoxIndex {
public:
    void invalidate();
    void rollback(const SchematicPlacement& pl);
    void rollback_trusted(const SchematicPlacement& pl);
    bool spot_free(const SchematicPlacement& pl, const Box4& b, double pad);

private:
    struct PlanMark {
        std::string net;
        std::vector<std::size_t> path_segs;
        std::vector<std::optional<Point>> path_last;
    };
    struct SegOwner {
        std::size_t plan_idx = 0;
        std::size_t path_idx = 0;
    };

    static int cell_of(double value);
    static std::uint64_t pack_key(int gx, int gy);
    static void insert_box(std::unordered_map<std::uint64_t, std::vector<std::size_t>>& buckets,
                           std::vector<Box4>& storage, const Box4& box);
    static void pop_box(std::unordered_map<std::uint64_t, std::vector<std::size_t>>& buckets,
                        std::vector<Box4>& storage);
    static bool query_buckets(const std::unordered_map<std::uint64_t, std::vector<std::size_t>>& buckets,
                              const std::vector<Box4>& storage, const Box4& bx, double pad);
    bool rollback_boxes_and_ncs(const SchematicPlacement& pl);
    bool rollback_plans(const SchematicPlacement& pl);
    void sync(const SchematicPlacement& pl);

    std::vector<Box4> box_boxes_;
    std::vector<Box4> nc_boxes_;
    std::vector<Box4> seg_boxes_;
    std::vector<SegOwner> seg_owners_;
    std::unordered_map<std::uint64_t, std::vector<std::size_t>> box_buckets_;
    std::unordered_map<std::uint64_t, std::vector<std::size_t>> nc_buckets_;
    std::unordered_map<std::uint64_t, std::vector<std::size_t>> seg_buckets_;
    std::vector<Point> nc_pts_;
    std::vector<PlanMark> plan_marks_;
};

VisualBox body_box_page(const SymbolDef&, double ax, double ay, int rotation,
                        const std::string& kind, const std::string& owner, int unit = 1);
Point value_anchor(const SymbolDef&, double ax, double ay, int rotation);
std::vector<VisualBox> pin_text_boxes(const SymbolDef&, const SchematicPlacedPart&);
const SymbolPin& pin(const SymbolDef&, const std::string& number, int unit = 1);
std::set<std::string> unit_pin_numbers(const SymbolDef&, int unit);
std::string side_of_rotation(int rotation);
std::pair<double, double> text_wh(const std::string& text);
Box4 centered_box(const std::string& text, double x, double y, bool vertical = false);
Box4 glabel_box(const std::string& text, double x, double y, int rotation);
Box4 llabel_box(const std::string& text, double x, double y, int rotation = 0);

class Engine {
public:
    // Own an immutable circuit snapshot; SymbolLibrary must outlive this Engine
    // and must not be cleared while future template methods retain symbol pins.
    // Input is the core circuit AFTER probes/mounting holes have been split.
    Engine(const CircuitSheetIr&, SymbolLibrary&, const SchematicSpacing& = {},
           QuantizationCounts* counts = nullptr);
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;
    QuantizationCounts owned_counts;
    QuantizationCounts* const counts;
    double gsnap(double v) const { return schematic_place::gsnap(v, counts); }
    double gfloor(double v) const { return schematic_place::gfloor(v, counts); }
    double gceil(double v) const { return schematic_place::gceil(v, counts); }
    const CircuitSheetIr c;
    const std::map<std::string, std::string> label_of;
    SymbolLibrary& lib;
    SchematicSpacing sp;
    SchematicPlacement pl;
    std::size_t _pwr = 0, _flg = 0, _n_box_bucks = 0;
    std::set<std::string> _done, _pin_islets, _comp_starts;
    std::vector<RungIslet> _rung_islets;
    std::vector<OpenStub> _open_stubs;
    PowerPath _path;
    std::set<std::string> _path_refs;
    std::vector<double> _sig_rows;
    std::map<double, std::string> _rail_row_net;
    std::vector<std::pair<std::size_t, VisualBox>> _deferred_texts;
    std::vector<ReservedWire> _reserved;
    Refs _grafts;
    OrderedMap<int> orient;
    Refs multi, shunts;
    std::set<std::string> multi_nets;
    RefMap cluster, hang;
    OrderedMap<std::vector<std::pair<std::string, std::string>>> pull;
    std::vector<Leg> series;
    TrunkMap trunks;
    std::vector<ChainPtr> float_chains;

    // Implemented by schematic_place_core.cpp (place.py through line 779).
    const CircuitPartIr& part(const std::string& ref) const;
    const CircuitNetIr& net(const std::string& name) const;
    const CircuitNetIr* net_of(const std::string& ref, const std::string& number) const;
    std::string other_pin(const std::string& ref, const std::string& number);
    std::string _pin_of_net(const std::string& ref, const std::string& net);
    std::string _power_lib(const std::string& net) const;
    // Return stable indices rather than references invalidated by later appends.
    std::size_t power(const std::string& net, double x, double y, int rotation = 0,
                       bool show_value = true);
    std::size_t flag(const std::string& net, double x, double y, int rotation);
    void passive(const std::string& ref, double x, double y, int rotation,
                 const std::string& text_side = "right");
    void label(const std::string& net, double x, double y, int rotation,
               const std::string& shape = "bidirectional");
    void llabel(const std::string& net, double x, double y, int rotation = 0);
    Point _dodge_value_off_nc(const std::string& text, Point value, double ax, double ay) const;
    std::vector<Box4> _plan_seg_boxes() const;
    std::vector<Box4> _nc_boxes() const;
    std::vector<Box4> _boxes() const;
    bool _spot_free(const Box4&, double pad = 0.25) const;
    Box4 _extent() const;
    double _band_edge(double y0, double y1, int side, double default_edge) const;
    void _classify();
    void _extract_float_chains();
    ChainPtr _linearise(const std::set<std::string>& component, const FloatLegs& legs);
    ChainPtr _linearise_port_strap(const std::set<std::string>& component,
                                  const FloatLegs& legs, const std::vector<ChainEnd>& ends);

    // FUTURE implementation seams, declared only. No placeholder bodies. Further
    // private helpers can be added by each slice without changing the public API.
    // schematic_place_fanout.cpp: two-pin seating, body/text, fanout and trunks.
    std::pair<Point, std::string> _vertical_2pin(const std::string&, double x, double y,
        const std::string& attach_net, bool downward, const std::string& text_side = "right");
    void _horizontal_2pin(const std::string&, double x, double y,
        const std::string& left_net, const std::string& text_side = "right");
    PlacedBody _place_body(const std::string&, double ax, double ay);
    void _part_texts(std::size_t placed_part, const VisualBox&);
    void _fan_side(const std::string&, const std::string& side, const std::vector<PinAt>&, Handled&);
    void _fan_rail_run(const std::vector<RailPin>&, int sign, const std::vector<Point>& rows);
    void _fan_rail_comb(const std::string&, const std::vector<Point>&, int sign,
                        std::size_t box_mark, const OrderedMap<std::size_t>& plan_marks);
    bool _foreign_rows_clear(const Box4&, const std::string&, const std::set<double>& own_ys) const;
    std::pair<double, Box4> _series_inline(const Leg&, const std::string&, Point tap, int sign,
                                          std::optional<Box4> avoid = std::nullopt, double clear = 0.0);
    double _attach_halfw(const Line&);
    std::pair<double, double> _attach_band(const Line&);
    double _attach_column(const Line&, Point tap, double rank_y, bool downward);
    double _divider(const Line&, Point tap);
    double _pin_overhang(const std::string& ref, const std::string& attach_net);
    ChainPtr _side_pin_chain(const std::string& net, const std::string& ref) const;
    std::pair<double, double> _chain_band(const FloatChain&, int sign);
    void _attach_chain(const Line&, Point tap, double rank_y, bool downward, int sign);
    void _divider_ladder(const std::vector<Line>& nodes, const Refs& legs, int sign);
    void _cell(const std::string&, double ax, double ay, Handled&, TrunkMap&,
               bool defer_texts = false, int drop_dir = -1);
    std::shared_ptr<Trunk> _rung_of(const std::string&, const TrunkMap&) const;
    void _build_trunk(Trunk&);
    std::vector<double> _trunk_leg_taps(const Trunk&, double node);
    bool _stub_enclosing_taps(const Trunk&, const std::vector<TrunkTap>& taps, std::vector<double>& nodes);
    double _trunk_chain_column(const FloatChain&, const std::vector<double>& nodes, double ty, double outside);
    void _bottom_port_drop(const std::string&, const SymbolPin&, Point, double row, int direction);
    double _rung_bar_y(const Trunk&) const;
    std::vector<double> _ladder_rung(Trunk&, const std::string&, Point, Refs legs, double bar);
    std::vector<double> _side_ladder_rung(Trunk&, const std::string&, Point, int sign, Refs legs, double ty);
    double _free_drop_col(int sign, double start, double attach_y, double ty,
                          const std::string& ref, const std::string& net, const std::string& text_side);
    double _lane_x(int sign, double y0, double y1, double start) const;
    std::vector<std::pair<Point, Point>> _escape_run_legs(const std::string&, double px, double py, double tx);
    std::vector<Seg2> _plan_raw_segs(const std::set<std::string>& skip) const;
    std::vector<Seg2> _stem_segs(const std::set<std::string>& skip);
    bool _corridor_free(double y, double xa, double xb, const std::set<std::string>& skip);
    bool _vband_stem_free(double x, double y0, double y1, const std::set<std::string>& skip);
    std::optional<double> _lane_in_dir(int sign, Point, double ty, const std::string&);
    bool _corridor_clear_vert(double x, double pin_y, double ty, const std::string&) const;
    double _escape_lane(int sign, Point, double ty, const std::string&);
    bool _cell_free(double x, double y, const std::string&);
    std::vector<Point> _escape_path(int sign, Point, double ty, const std::string&);
    std::vector<Point> _bfs_escape(Point, double ty, const std::string&);
    void _collect_trunk_pins(const std::string&, double ax, double ay, TrunkMap&, const Handled&);
    bool _net_shared(const std::string& net, const std::string& ref) const;
    std::optional<Leg> _series_of(const std::string& net) const;
    std::optional<FloatChain> _local_drop_chain(const std::string& net, const std::string& ref);
    void _stack_from_pin(const FloatChain&, Point, const std::string& side,
                          const std::string& text_side = "right");
    void _signal_islet_drop(const std::string&, Point, const std::string& side);
    void _top_port_rise(const std::string&, const SymbolPin&, Point);
    void _chain_mid_features(const FloatChain&, const std::string&, Point);
    void _chain_mid_features_left(const FloatChain&, const std::string&, Point);
    void _bridge(const std::string& net);
    int _power_rot(const std::string&, bool downward) const;
    int _rail_rot(const std::string&, const std::string& side) const;
    void _rail_stub(const std::string&, Point, const std::string& side);
    Point _upright_seat(const std::string&, Point end, bool show_value);
    int _back_side(const std::string&, Point end) const;
    bool _boxes_clear_since(const PlacementMark&) const;
    void _rail_bus(const std::string&, const std::vector<Point>&, const std::string& side);
    double _cell_floor(double x0, double x1) const;

    // schematic_place_templates.cpp: connector/regulator and decoupling columns.
    static constexpr double CONN_RUN = 10.16, CONN_COL_GAP = 1.27, CONN_MID_GAP = 2.54;
    static constexpr double CONN_STRIP_STUB = 2.54, CONN_STRIP_BAR = 2.54;
    static constexpr double CONN_EXT = 2.54, CONN_ROW = 2.54;
    SchematicPlacement _connector_template(const std::string&);
    StageMap _detect_stages();
    std::optional<Stage> _detect_buck_topology(const std::string&, const SymbolDef&);
    SchematicPlacement _regulator_template(StageMap stages);
    void _stage_row(const std::string&, const Stage&, double ay, RefMap& in_caps, RefMap& out_caps);
    void _buck_box_stage(const std::string&, const Stage&, double ay, RefMap&, RefMap&);
    void _buck_right(const std::string&, const Stage&, double ay, const PinPositions&,
                     const SymbolDef&, RefMap& out_caps);
    void _ldo_right(const std::string&, const Stage&, double ay, const PinPositions&,
                    const SymbolDef&, RefMap& out_caps);
    std::optional<std::string> _stage_in_rail(const std::string&);
    bool _is_fb_pin(const SymbolPin&, const std::string& net, const std::string& out_rail) const;
    std::optional<std::string> _stage_fb_net(const std::string&, const Stage&);
    bool _stage_has_left_input(const std::string&);
    std::string _stage_in_rail_box(const std::string&);
    std::optional<std::string> _stages_out(const std::string&);
    void _box_right_pin_islet(const std::string&, Point);
    void _box_left_pin_islet(const std::string&, Point, const VisualBox&);
    void _fb_left_network(const std::string&, const Stage&, Point,
                          const std::string& fb_net, const std::string& out_rail);
    bool _needs_flag(const std::string&);
    double _farm_row_right_bound(double ex0, double ex1_flow) const;
    void _decoupling_cluster(double ax, double ay, const VisualBox&);
    void _cluster_cap(const std::string&, double x, double cy);
    void _flags_row();
    void _power_at(const std::string&, double x, double y, int rotation, std::optional<Point> value);
    static double _glabel_len(const std::string&);

    // schematic_place_chain.cpp: component ordering, channel layout, leftovers.
    SchematicPlacement _stack_columns_template();
    SchematicPlacement _chain_template();
    Refs _chain_order();
    ChainScore _eval_chain(const Refs&);
    static std::optional<TipGroup> _tip_group(std::vector<Point>);
    std::vector<FacingPair> _facing_pairs(const std::string&, const std::string&);
    std::vector<SideTip> _side_tips(const std::string&);
    bool _on_net(const std::string& ref, const std::string& pin, const std::string& net) const;
    std::string _pin_num_at(const std::string&, Point, const std::string& side);
    double _side_reach(const std::string&, const std::string& side,
                       const TrunkMap* jobs = nullptr, const std::set<std::string>& exclude = {});
    void _rail_decoupling_columns();
    void _leftover_chains_columns();
    void _port_strap_columns();
    void _shunt_cells(Handled&);
    void _pull_rank_columns();
    void _series_port_columns();
    void _trunk_series_columns();
    void _rung_islet_columns();
    void _rung_islet_drop(const std::string&, Point, int sign);
    bool _label_clear(const Box4&, const std::string& name) const;
    bool _label_open_stubs();
    PlacementMark _mark() const;
    void _detect_power_path();
    SideTip _path_tip(const std::string& ref, const std::string& net, const std::string& side);
    void _path_cell(const std::string& ref, double ax, double ay, const std::set<std::string>& rails, Handled&);
    void _power_path_row(Handled&);
    void _pack_since(const PlacementMark&);
    std::optional<Point> _pack_anchor(const PlacementMark&) const;
    double _clear_label_x(const std::string& name, double x, double y, double lo, double hi) const;
    void _pin_divider_columns();

    void _reserve(const std::string& net, Point a, Point b);
    void _release(const std::string& net);
    Checkpoint _checkpoint() const;
    void _rollback(const Checkpoint&);
    Occupancy _occupancy(const PlacementMark& upto, bool guard_pins);
    bool _fault_since(const PlacementMark& since, const Occupancy& base);
    bool _fault_since(const PlacementMark& since);
    std::vector<Point> _net_points(const std::string& net);
    std::string _graft_tag(const std::string& net, const std::string& ref) const;
    void _graft_end(const std::string& net, const std::string& ref, Point at, Point outward);
    bool _graftable(const std::string& ref);
    bool _graft(const std::string& ref, bool plant, int reach);
    bool _graft_with_base(const std::string& ref, bool plant, int reach, const Occupancy* prebuilt);
    bool _graft_settled(const std::string& ref, bool plant, const Occupancy* prebuilt = nullptr);
    void _forget(const std::string& ref);
    void _defer(const Refs& refs);
    void _stack_or_defer(const FloatChain&, Point, const std::string& side);
    void _graft_pending();
    void _graft_unplaced();
    void _restore_label_nets(SchematicPlacement&);
    SchematicPlacement run();

private:
    std::map<std::string, std::size_t> parts_, nets_;
    std::map<PinKey, std::size_t> pin2net_;
    mutable SpatialBoxIndex _spatial_index;
};

// schematic_place_pages.cpp: auxiliary split/add, centering, visual retries and
// partitioning. These future definitions implement the public entry points.
std::pair<CircuitSheetIr, Refs> split_auxiliary(const CircuitSheetIr&);
std::set<std::string> label_drawn_nets(const CircuitSheetIr&);
CircuitSheetIr split_label_nets(const CircuitSheetIr&);
std::map<std::string, std::string> label_pin_nets(const CircuitSheetIr&);
std::vector<std::string> named_signal_nets(const CircuitSheetIr&, const std::string& failure);
void add_probe_row(Engine&, const CircuitSheetIr& original, const Refs&);
void translate(SchematicPlacement&, double dx, double dy);
void center_on_sheet(SchematicPlacement&, QuantizationCounts* counts = nullptr);
std::vector<std::set<std::string>> signal_blobs(const CircuitSheetIr&, SymbolLibrary&);

// Page orchestration dependencies are explicit so retry/pagination policy can
// be tested without substituting a fake Engine::run or changing production
// placement. Public entry points always supply the real native operations.
struct PageOperations {
    std::function<SchematicPlacement(const CircuitSheetIr&, SymbolLibrary&, const SchematicSpacing&)> build;
    std::function<SchematicRoutedSheet(const CircuitSheetIr&, const SchematicPlacement&, SymbolLibrary&)> route;
    std::function<VisualResult(const SheetGeometry&)> check_visual;
};
CircuitSheetIr subset_page(const CircuitSheetIr&, const std::set<std::string>& refs, int page);
bool is_congestion(const std::string& message);
inline constexpr int FIT_ATTEMPTS = 2;
struct PagePlan {
    std::vector<std::set<std::string>> blobs, bins;
    std::vector<std::vector<std::size_t>> members;
};
PagePlan plan_pages_with_fit(const CircuitSheetIr&, SymbolLibrary&,
    const std::function<bool(const CircuitSheetIr&)>& fits);
using PagePlacer = std::function<SchematicPlacedPage(const CircuitSheetIr&, int max_attempts)>;
using PageRescue = std::function<SchematicPlacedPage(const CircuitSheetIr&, const std::string& failure)>;
SchematicPlacedPage rescue_with_labels(const CircuitSheetIr&, const std::string& failure,
    const std::function<SchematicPlacedPage(const CircuitSheetIr&)>& place);
SchematicPages paginate_with(const CircuitSheetIr&, SymbolLibrary&, int max_attempts, const PagePlacer&,
    const PageRescue& rescue = {});
SchematicPlacedPage place_and_route_with(const CircuitSheetIr&, SymbolLibrary&,
    const SchematicSpacing&, int max_attempts, const PageOperations&, QuantizationCounts* counts = nullptr);

}  // namespace schgen::schematic_place
