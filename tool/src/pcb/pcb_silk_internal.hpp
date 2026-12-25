#pragma once
#include "pcb_emit_internal.hpp"
#include "schgen/label_seats.hpp"
#include "schgen/named_constant.hpp"
#include "schgen/output_precision.hpp"
#include "schgen/schematic.hpp"
#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace schgen::pcb_emission {

inline constexpr NamedConstant multiline_line_pitch{"multiline_line_pitch", 1.35, "ratio", "policy",
    "baseline-to-baseline line pitch multiplier for wrapped multi-line silkscreen text"};
inline constexpr NamedConstant text_box_stroke_ratio{"text_box_stroke_ratio", 0.15, "ratio", "policy",
    "default stroke-thickness-to-height ratio matching single-line text_box geometry"};
inline constexpr NamedConstant via_dedup_tol_mm{"via_dedup_tol_mm", 0.001, "mm", "policy",
    "coordinate tolerance for deduplicating routed vias against base-model vias during silkscreen refresh"};
inline constexpr NamedConstant title_nudge_step_mm{"title_nudge_step_mm", 0.25, "mm", "policy",
    "grid step when nudging board title silkscreen clear of routed vias"};
inline constexpr NamedConstant title_nudge_reach_mm{"title_nudge_reach_mm", 6.0, "mm", "policy",
    "maximum axis offset when nudging board title silkscreen clear of routed vias"};
inline constexpr NamedConstant silk_sanitize_cell_mm{"silk_sanitize_cell_mm", 4.0, "mm", "policy",
    "spatial hash cell size indexing pad obstacles and committed silkscreen primitives during sanitization"};
inline constexpr NamedConstant gr_text_wide_step_mm{"gr_text_wide_step_mm", 0.5, "mm", "policy",
    "grid step when scanning the full allowed region to seat a gr_text silkscreen label clear of obstacles"};
inline constexpr NamedConstant gr_text_coarse_step_mm{"gr_text_coarse_step_mm", 1.0, "mm", "policy",
    "coarse grid step for large regions when scanning for gr_text silkscreen clearance"};
inline constexpr NamedConstant gr_text_wide_scan_span_mm{"gr_text_wide_scan_span_mm", 80.0, "mm", "policy",
    "region span above which full-region gr_text scan switches from wide step to coarse step"};
[[maybe_unused]] inline constexpr std::array pcb_silk_local_registry{
    multiline_line_pitch, text_box_stroke_ratio, via_dedup_tol_mm,
    title_nudge_step_mm, title_nudge_reach_mm, silk_sanitize_cell_mm,
    gr_text_wide_step_mm, gr_text_coarse_step_mm, gr_text_wide_scan_span_mm};

namespace silk_detail {

enum class SilkSide { front, back };

struct Point2 {
    double x = 0;
    double y = 0;
};

struct Interval {
    double t0 = 0;
    double t1 = 0;
};

struct CommittedSeg {
    double ax = 0;
    double ay = 0;
    double bx = 0;
    double by = 0;
    double half_w = 0;
    std::size_t owner = 0;
};

struct CommittedBox {
    Box4 box;
    double half_w = 0;
    std::size_t owner = 0;
    bool is_text = false;
};

struct PadObstacle {
    Box4 box;
    bool is_npth = false;
    bool is_via = false;
};

struct ParsedVia {
    double x = 0.0;
    double y = 0.0;
    double size = 0.0;
    double drill = 0.0;
};

struct PartBody {
    std::string ref;
    Box4 box;
    bool major = false;
};

struct DescriptorOccupancy {
    Box4 raw_bounds;
    Box4 bounds;
    double min_text_height = 0.0;
    double min_text_stroke = 0.0;
    SilkBoxIndex occupied{8};
    SilkBoxIndex compact_occupied{8};
    std::vector<PartBody> part_bodies;
};

struct SanitizeClearance {
    Box4 board;
    double silk_pad_gap = 0.0;
    double silk_edge_gap = 0.0;
    double silk_line_gap = 0.0;
    double guard = 0.0;
    double min_seg_len = 0.0;
    double eps = 0.0;
};

struct SanitizeCellHash {
    std::size_t operator()(const std::pair<layout::Nm, layout::Nm> &k) const noexcept {
        const std::size_t h1 = std::hash<layout::Nm>{}(k.first);
        const std::size_t h2 = std::hash<layout::Nm>{}(k.second);
        return h1 ^ (h2 + (h1 << 1) + (h1 >> 2));
    }
};

struct SanitizeGrid {
    layout::Nm cell_nm = 0;
    std::unordered_map<std::pair<layout::Nm, layout::Nm>, std::vector<std::size_t>, SanitizeCellHash> buckets;
    std::vector<std::uint32_t> stamp;
    std::uint32_t gen = 0;

    void init();
    layout::Nm cell_of(double v) const;
    void insert(std::size_t idx, const Box4 &b);
    void query(const Box4 &b, std::vector<std::size_t> &out);
};

struct SanitizeIndex {
    std::array<SanitizeGrid, labels::face_count> obs;
    std::array<SanitizeGrid, labels::face_count> boxes;
    std::array<SanitizeGrid, labels::face_count> segs;
    std::vector<std::size_t> scratch;

    void init(const std::array<std::vector<PadObstacle>, labels::face_count> &obstacles);
    void add_box(std::size_t sidx, std::size_t idx, const CommittedBox &cb);
    void add_seg(std::size_t sidx, std::size_t idx, const CommittedSeg &cs);
};

inline std::size_t side_index(SilkSide side) {
    return side == SilkSide::front ? std::size_t{0} : std::size_t{1};
}

inline Box4 inset_box(const Box4 &b, double margin) {
    return {b.x0 + margin, b.y0 + margin, b.x1 - margin, b.y1 - margin};
}

inline bool aabb_disjoint(const Box4 &a, const Box4 &b) {
    return a.x1 < b.x0 || a.x0 > b.x1 || a.y1 < b.y0 || a.y0 > b.y1;
}

inline SanitizeClearance make_sanitize_clearance(const PcbModel &m, const DrcFloors &floors) {
    const double silk_pad_gap = floors.silk_clearance;
    const double silk_edge_gap =
        std::max(floors.silk_clearance, labels::constant_mm(labels::constants::label_inset));
    return {
        {m.origin_x, m.origin_y, m.origin_x + m.board_w, m.origin_y + m.board_h},
        silk_pad_gap,
        silk_edge_gap,
        silk_pad_gap,
        labels::constant_mm(labels::constants::silk_clip_guard),
        labels::constant_mm(labels::constants::min_silk_segment),
        labels::constants::silk_clip_epsilon.value,
    };
}

double default_text_stroke(double size);
Box4 multiline_text_box(const std::string &text, double size, double thick, double margin);
Sexpr silk_text(const std::string &s, double x, double y, double size, const std::string &id,
                QuantizationCounts *counts, double min_stroke = 0, double rotation = 0);
double label_size(const std::string &s);
std::string trim(std::string s);
std::optional<std::string> wrap_two_lines(const std::string &text);
std::optional<std::string> wrap_three_lines(const std::string &text);

std::string sexpr_text(const Sexpr &n);
bool sexpr_num(const Sexpr &n, double &out);
const Sexpr *child_const(const Sexpr &n, const std::string &s);
bool child_num(const Sexpr &n, const std::string &key, double &out);
std::string uuid_of(const Sexpr &n);
bool is_hidden_node(const Sexpr &n);
bool point_of(const Sexpr &n, const std::string &key, double &x, double &y);
bool at_of(const Sexpr &n, double &x, double &y, double &rot);
std::optional<SilkSide> silk_side_of(const Sexpr &n);
void demote_silk_layer(Sexpr &n, SilkSide side);
double stroke_width_of(const Sexpr &n, double floor_w);
void font_dims_of(const Sexpr &n, double &size, double &thick);
bool is_filled_prim(const Sexpr &n);
double raw_prim_half_width(const Sexpr &n);
Point2 to_world(double lx, double ly, double fx, double fy, double fp_rot);
Point2 to_local(double wx, double wy, double fx, double fy, double fp_rot);
void expand_box(Box4 &box, bool &have, double x, double y);
std::optional<Box4> prim_world_box(const Sexpr &item, double fx, double fy, double fp_rot, double eps);
Box4 world_text_box(const Sexpr &node, const std::string &txt, double wx, double wy, double rot,
                    double size, double thick, bool check_justify);
void set_line_endpoints(Sexpr &line, double ax, double ay, double bx, double by);
Sexpr make_line_from_rect(const std::string &line_tag, const Sexpr &rect, double lax, double lay,
                          double lbx, double lby, const std::string &id);
std::optional<ParsedVia> parse_via_node(const Sexpr &item);
std::array<std::vector<PadObstacle>, labels::face_count> collect_pad_obstacles(const Sexpr &doc);
void collect_fp_property_boxes(
    const SexprList &root,
    std::array<std::vector<CommittedBox>, labels::face_count> &committed_boxes,
    SanitizeIndex &spatial);
void add_dual_occupied(SilkBoxIndex &occupied, SilkBoxIndex &compact_occupied, bool daughter_mode,
                       const Box4 &box, QuantizationCounts *counts);
void init_floor_occupancy(const PcbModel &m, const PcbEmitPolicy &p, const Sexpr &doc,
                          QuantizationCounts *counts, DescriptorOccupancy &occ);
void populate_descriptor_occupancy(const PcbModel &m, const PcbEmitPolicy &p, const Sexpr &doc,
                                   QuantizationCounts *counts, const labels::LabelSeating *seats,
                                   DescriptorOccupancy &occ);

bool clip_against_box(double ax, double ay, double dx, double dy, const Box4 &box, double eps,
                      double &t0, double &t1);
bool box_hits_obstacles(const Box4 &cand, std::size_t sidx, double pad_margin,
                        const std::array<std::vector<PadObstacle>, labels::face_count> &obstacles,
                        SanitizeIndex &spatial, bool skip_vias);
bool box_hits_committed_boxes(const Box4 &cand, std::size_t sidx, double line_base,
                              std::size_t owner, bool ignore_same_owner_non_text,
                              const std::array<std::vector<CommittedBox>, labels::face_count> &committed_boxes,
                              SanitizeIndex &spatial);
std::vector<Interval> clip_world_segment(
    double ax, double ay, double bx, double by, double half_stroke, SilkSide side, std::size_t owner,
    const SanitizeClearance &clr,
    const std::array<std::vector<PadObstacle>, labels::face_count> &obstacles,
    const std::array<std::vector<CommittedBox>, labels::face_count> &committed_boxes,
    const std::array<std::vector<CommittedSeg>, labels::face_count> &committed_segs,
    SanitizeIndex &spatial);
bool non_clippable_violates(
    const Box4 &prim_box, double half_stroke, SilkSide side, std::size_t owner, bool check_committed,
    const SanitizeClearance &clr,
    const std::array<std::vector<PadObstacle>, labels::face_count> &obstacles,
    const std::array<std::vector<CommittedBox>, labels::face_count> &committed_boxes,
    const std::array<std::vector<CommittedSeg>, labels::face_count> &committed_segs,
    SanitizeIndex &spatial, bool ring_circle = false);
bool is_unchanged_intervals(const std::vector<Interval> &ivs, double eps);

void seat_gr_texts_clear_of_obstacles(
    const PcbModel &m, const PcbEmitPolicy &p, Sexpr &doc, const std::string &title_uuid_in,
    const std::array<std::vector<PadObstacle>, labels::face_count> &obstacles,
    std::array<std::vector<CommittedBox>, labels::face_count> &committed_boxes,
    SanitizeIndex &spatial, std::size_t board_owner);

}
}
