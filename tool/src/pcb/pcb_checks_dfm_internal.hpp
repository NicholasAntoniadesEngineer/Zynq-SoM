#pragma once

#include "pcb_checks_internal.hpp"
#include "schgen/layout_geometry.hpp"
#include "schgen/named_constant.hpp"

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace schgen::pcb_dfm_detail {

inline constexpr NamedConstant dfm_cell_mm{"dfm_cell_mm", 4.0, "mm", "policy",
    "spatial hash cell pitch used for microscopic DFM proximity queries"};
inline constexpr NamedConstant dfm_geom_eps_mm{"dfm_geom_eps_mm", 1e-6, "mm", "policy",
    "geometric epsilon used for floating-point boundary comparisons in DFM audits"};
inline constexpr NamedConstant dfm_anchor_tol_mm{"dfm_anchor_tol_mm", 0.02, "mm", "policy",
    "endpoint containment tolerance matching a trace end to a same-net pad or via"};
inline constexpr NamedConstant dfm_rad_to_deg{"dfm_rad_to_deg", 57.29577951308232, "deg/rad", "standard",
    "conversion factor from radians to degrees"};
inline constexpr NamedConstant dfm_deg_to_rad{"dfm_deg_to_rad", 0.017453292519943295, "rad/deg", "standard",
    "conversion factor from degrees to radians"};
inline constexpr NamedConstant dfm_default_text_size_mm{"dfm_default_text_size_mm", 1.0, "mm", "policy",
    "fallback silkscreen font height when a text primitive omits font size"};
inline constexpr NamedConstant dfm_default_stroke_mm{"dfm_default_stroke_mm", 0.15, "mm", "policy",
    "fallback silkscreen stroke width when a primitive omits explicit stroke"};
inline constexpr NamedConstant dfm_text_stroke_ratio{"dfm_text_stroke_ratio", 0.15, "ratio", "policy",
    "default silkscreen text stroke thickness relative to font height"};
inline constexpr NamedConstant dfm_multiline_pitch{"dfm_multiline_pitch", 1.35, "ratio", "policy",
    "baseline-to-baseline pitch multiplier for multiline silkscreen text bounding boxes"};
inline constexpr NamedConstant dfm_utf8_cont_mask{"dfm_utf8_cont_mask", 192, "mask", "standard",
    "UTF-8 top two bits mask identifying continuation bytes"};
inline constexpr NamedConstant dfm_utf8_cont_value{"dfm_utf8_cont_value", 128, "value", "standard",
    "UTF-8 continuation byte prefix value after masking top two bits"};
inline constexpr NamedConstant dfm_report_decimals{"dfm_report_decimals", 3, "digits", "definition",
    "decimal digits formatted for millimetre measurements in DFM audit findings"};
inline constexpr NamedConstant dfm_angle_decimals{"dfm_angle_decimals", 1, "digits", "definition",
    "decimal digits formatted for interior bend angles in DFM audit findings"};
inline constexpr NamedConstant dfm_min_ring_search{"dfm_min_ring_search", 8, "cells", "policy",
    "maximum expanding spatial ring radius before falling back to full scan for nearest ground return"};
inline constexpr NamedConstant dfm_default_roundrect_ratio{"dfm_default_roundrect_ratio", 0.25, "ratio", "standard",
    "default KiCad corner radius ratio of a roundrect pad when roundrect_rratio is omitted"};
inline constexpr NamedConstant dfm_tjunc_tol_mm{"dfm_tjunc_tol_mm", 0.005, "mm", "policy",
    "maximum centerline-to-segment distance for a valid mid-segment copper T-junction"};
[[maybe_unused]] inline constexpr std::array pcb_dfm_internal_registry{
    dfm_cell_mm, dfm_geom_eps_mm, dfm_anchor_tol_mm, dfm_rad_to_deg,
    dfm_deg_to_rad, dfm_default_text_size_mm, dfm_default_stroke_mm,
    dfm_text_stroke_ratio, dfm_multiline_pitch, dfm_utf8_cont_mask,
    dfm_utf8_cont_value, dfm_report_decimals, dfm_angle_decimals,
    dfm_min_ring_search, dfm_default_roundrect_ratio, dfm_tjunc_tol_mm};

struct DfmCellHash {
    std::size_t operator()(const std::pair<layout::Nm, layout::Nm>& k) const noexcept {
        const std::size_t h1 = std::hash<layout::Nm>{}(k.first);
        const std::size_t h2 = std::hash<layout::Nm>{}(k.second);
        return h1 ^ (h2 + (h1 << 1) + (h1 >> 2));
    }
};

struct DfmSpatialGrid {
    layout::Nm cell_nm = 0;
    std::unordered_map<std::pair<layout::Nm, layout::Nm>, std::vector<std::size_t>, DfmCellHash> buckets;
    std::vector<std::uint32_t> stamp;
    std::uint32_t gen = 0;

    void init();
    layout::Nm cell_of(double v) const;
    void insert(std::size_t idx, const Box4& b);
    void query(const Box4& b, std::vector<std::size_t>& out);
};

struct PointLess {
    bool operator()(layout::Point a, layout::Point b) const noexcept {
        return a.x != b.x ? a.x < b.x : a.y < b.y;
    }
};

struct ViaRec {
    double x = 0.0;
    double y = 0.0;
    double size = 0.0;
    double drill = 0.0;
    layout::Nm net_key = 0;
    std::string net_name;
    bool on_front = true;
    bool on_back = true;
    bool spans_multiple = true;
    std::set<std::string> layers;
};

enum class PadShape { rect, circle, oval, roundrect, custom, other };

struct PadPoly {
    std::vector<std::pair<double, double>> pts;
    double half_width = 0.0;
};

struct PadRec {
    std::string ref;
    std::string pad_num;
    std::string pad_type;
    PadShape shape = PadShape::rect;
    double rratio = dfm_default_roundrect_ratio.value;
    bool anchor_circle = false;
    std::vector<PadPoly> polys;
    double x = 0.0;
    double y = 0.0;
    double rot = 0.0;
    double sw = 0.0;
    double sh = 0.0;
    double drill = 0.0;
    double mask_margin = 0.0;
    layout::Nm net_key = 0;
    std::string net_name;
    bool is_smd = false;
    bool is_tht = false;
    bool on_front = false;
    bool on_back = false;
    Box4 aabb{};
    Box4 mask_aabb{};
};

struct ZoneRec {
    layout::Nm net_key = 0;
    std::string layer;
    Box4 bbox{};
};

struct SegRec {
    double x0 = 0.0;
    double y0 = 0.0;
    double x1 = 0.0;
    double y1 = 0.0;
    layout::Nm net_key = 0;
    std::string layer;
};

struct HoleRec {
    std::string label;
    double x = 0.0;
    double y = 0.0;
    double drill = 0.0;
};

struct SilkPrim {
    std::string label;
    int side = 0;
    bool is_seg = false;
    double ax = 0.0;
    double ay = 0.0;
    double bx = 0.0;
    double by = 0.0;
    Box4 box{};
    double half_stroke = 0.0;
};

struct CapRec {
    std::string ref;
    double gnd_x = 0.0;
    double gnd_y = 0.0;
    std::string power_net;
};

struct ReturnPoint {
    double x = 0.0;
    double y = 0.0;
};

using LayerNetKey = std::pair<std::string, layout::Nm>;
using SegAdjMap = std::map<LayerNetKey, std::map<layout::Point, std::vector<layout::Point>, PointLess>>;

struct DfmBoardData {
    std::map<layout::Nm, std::string> net_names;
    std::optional<Box4> board_box;
    std::vector<ViaRec> vias;
    std::vector<PadRec> pads;
    std::vector<ZoneRec> zones;
    std::vector<SegRec> segs;
    std::vector<std::pair<layout::Nm, std::string>> cu_entries;
    std::vector<HoleRec> holes;
    std::vector<CapRec> decaps;
    SegAdjMap adj;
    DfmSpatialGrid via_grid;
    std::array<DfmSpatialGrid, 2> pad_side_grid;
    DfmSpatialGrid seg_grid;
};

bool try_num(const Sexpr& n, double& out);
std::string try_str(const Sexpr& n);
bool read_at(const Sexpr& node, double& x, double& y, double& rot);
bool read_xy(const Sexpr& node, const char* key, double& x, double& y);
std::string footprint_ref(const SexprList& fl);

bool is_ground_net(const std::string& name);
bool is_power_net(const std::string& name);
bool is_power_class(const std::string& name);
bool is_cap_footprint(const std::string& ref, const std::string& fp_name);
bool is_copper_layer_name(const std::string& name);

Box4 grow_box(const Box4& b, double margin);
bool rects_open_overlap(const Box4& a, const Box4& b);
bool box_covers(const Box4& outer, const Box4& inner);
void absorb_box(std::optional<Box4>& dst, double x, double y);
bool segment_hits_box(double ax, double ay, double bx, double by, const Box4& box, double eps);
std::pair<double, double> rotated_half_extent(double sw, double sh, double deg);
Box4 turn_local_box(const Box4& local, double deg);

double explicit_width(const Sexpr& node);

double point_segment_dist(double px, double py, double ax, double ay, double bx, double by, double eps);
double nearest_return_dist(double x, double y, const std::vector<ReturnPoint>& pts, DfmSpatialGrid& grid);
double pad_sdf(const PadRec& p, double wx, double wy, double eps);
bool pad_anchors_point(const PadRec& p, double wx, double wy, double tol, double eps);
bool segment_hits_pad_exact(const PadRec& p, double ax, double ay, double bx, double by, double expand, double eps);
bool box_hits_pad_exact(const PadRec& p, const Box4& box, double expand, double eps);
bool via_touches_layer(const ViaRec& v, const std::string& layer);
bool pad_touches_layer(const PadRec& p, const std::string& layer);

void parse_dfm_board_data(const SexprList& root, DfmBoardData& data);
void parse_dfm_segments(const SexprList& root, DfmBoardData& data, PcbDfmAuditResult& res, double eps, int d_mm);
void build_dfm_grids(DfmBoardData& data);

void audit_silk_and_refdes(const Sexpr& routed_pcb, const SexprList& root, DfmBoardData& data,
                           const PcbDfmPolicy& policy, PcbDfmAuditResult& res, double eps, int d_mm);

void audit_via_pad_dams_and_vip(DfmBoardData& data, const PcbDfmPolicy& policy,
                                PcbDfmAuditResult& res, double eps, int d_mm);
void audit_segment_angles_and_stubs(DfmBoardData& data, const PcbDfmPolicy& policy,
                                    PcbDfmAuditResult& res, double eps, int d_mm, int d_ang);
void audit_annular_rings(const DfmBoardData& data, const PcbDfmPolicy& policy,
                         PcbDfmAuditResult& res, double eps, int d_mm);
void audit_hole_to_hole(const DfmBoardData& data, const PcbDfmPolicy& policy,
                        PcbDfmAuditResult& res, double eps, int d_mm);

}
