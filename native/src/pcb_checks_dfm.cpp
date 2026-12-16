#include "pcb_checks_internal.hpp"
#include "schgen/layout_geometry.hpp"
#include "schgen/named_constant.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace schgen {
namespace {
using namespace pcb_checks;

constexpr NamedConstant dfm_cell_mm{"dfm_cell_mm", 4.0, "mm", "policy",
    "spatial hash cell pitch used for microscopic DFM proximity queries"};
constexpr NamedConstant dfm_geom_eps_mm{"dfm_geom_eps_mm", 1e-6, "mm", "policy",
    "geometric epsilon used for floating-point boundary comparisons in DFM audits"};
constexpr NamedConstant dfm_anchor_tol_mm{"dfm_anchor_tol_mm", 0.02, "mm", "policy",
    "endpoint containment tolerance matching a trace end to a same-net pad or via"};
constexpr NamedConstant dfm_rad_to_deg{"dfm_rad_to_deg", 57.29577951308232, "deg/rad", "standard",
    "conversion factor from radians to degrees"};
constexpr NamedConstant dfm_deg_to_rad{"dfm_deg_to_rad", 0.017453292519943295, "rad/deg", "standard",
    "conversion factor from degrees to radians"};
constexpr NamedConstant dfm_default_text_size_mm{"dfm_default_text_size_mm", 1.0, "mm", "policy",
    "fallback silkscreen font height when a text primitive omits font size"};
constexpr NamedConstant dfm_default_stroke_mm{"dfm_default_stroke_mm", 0.15, "mm", "policy",
    "fallback silkscreen stroke width when a primitive omits explicit stroke"};
constexpr NamedConstant dfm_text_stroke_ratio{"dfm_text_stroke_ratio", 0.15, "ratio", "policy",
    "default silkscreen text stroke thickness relative to font height"};
constexpr NamedConstant dfm_multiline_pitch{"dfm_multiline_pitch", 1.35, "ratio", "policy",
    "baseline-to-baseline pitch multiplier for multiline silkscreen text bounding boxes"};
constexpr NamedConstant dfm_utf8_cont_mask{"dfm_utf8_cont_mask", 192, "mask", "standard",
    "UTF-8 top two bits mask identifying continuation bytes"};
constexpr NamedConstant dfm_utf8_cont_value{"dfm_utf8_cont_value", 128, "value", "standard",
    "UTF-8 continuation byte prefix value after masking top two bits"};
constexpr NamedConstant dfm_report_decimals{"dfm_report_decimals", 3, "digits", "definition",
    "decimal digits formatted for millimetre measurements in DFM audit findings"};
constexpr NamedConstant dfm_angle_decimals{"dfm_angle_decimals", 1, "digits", "definition",
    "decimal digits formatted for interior bend angles in DFM audit findings"};
constexpr NamedConstant dfm_min_ring_search{"dfm_min_ring_search", 8, "cells", "policy",
    "maximum expanding spatial ring radius before falling back to full scan for nearest ground return"};
constexpr NamedConstant dfm_default_roundrect_ratio{"dfm_default_roundrect_ratio", 0.25, "ratio", "standard",
    "default KiCad corner radius ratio of a roundrect pad when roundrect_rratio is omitted"};
constexpr NamedConstant dfm_tjunc_tol_mm{"dfm_tjunc_tol_mm", 0.005, "mm", "policy",
    "maximum centerline-to-segment distance for a valid mid-segment copper T-junction"};
[[maybe_unused]] constexpr std::array pcb_dfm_internal_registry{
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

    void init() {
        cell_nm = layout::nearest_nm(dfm_cell_mm.value);
        if (cell_nm <= 0) cell_nm = 1;
    }

    layout::Nm cell_of(double v) const {
        const layout::Nm nm = layout::nearest_nm(v);
        return nm >= 0 ? nm / cell_nm : -((-nm + cell_nm - 1) / cell_nm);
    }

    void insert(std::size_t idx, const Box4& b) {
        const layout::Nm gx0 = cell_of(b.x0);
        const layout::Nm gx1 = cell_of(b.x1);
        const layout::Nm gy0 = cell_of(b.y0);
        const layout::Nm gy1 = cell_of(b.y1);
        for (layout::Nm gx = gx0; gx <= gx1; ++gx)
            for (layout::Nm gy = gy0; gy <= gy1; ++gy)
                buckets[{gx, gy}].push_back(idx);
        if (stamp.size() <= idx) stamp.resize(idx + 1, 0);
    }

    void query(const Box4& b, std::vector<std::size_t>& out) {
        out.clear();
        ++gen;
        if (gen == 0) {
            std::fill(stamp.begin(), stamp.end(), 0);
            gen = 1;
        }
        const layout::Nm gx0 = cell_of(b.x0);
        const layout::Nm gx1 = cell_of(b.x1);
        const layout::Nm gy0 = cell_of(b.y0);
        const layout::Nm gy1 = cell_of(b.y1);
        for (layout::Nm gx = gx0; gx <= gx1; ++gx) {
            for (layout::Nm gy = gy0; gy <= gy1; ++gy) {
                const auto it = buckets.find({gx, gy});
                if (it == buckets.end()) continue;
                for (const std::size_t idx : it->second) {
                    if (stamp[idx] != gen) {
                        stamp[idx] = gen;
                        out.push_back(idx);
                    }
                }
            }
        }
    }
};

struct PointLess {
    bool operator()(layout::Point a, layout::Point b) const noexcept {
        return a.x != b.x ? a.x < b.x : a.y < b.y;
    }
};

bool try_num(const Sexpr& n, double& out) {
    if (const auto* d = std::get_if<double>(&n.v)) {
        out = *d;
        return std::isfinite(out);
    }
    return false;
}

std::string try_str(const Sexpr& n) {
    if (const auto* s = std::get_if<std::string>(&n.v)) return *s;
    if (const auto* s = std::get_if<Sexpr::Sym>(&n.v)) return s->name;
    return {};
}

bool read_at(const Sexpr& node, double& x, double& y, double& rot) {
    const SexprList* a = child(node, "at");
    if (!a || a->size() <= 2) return false;
    if (!try_num((*a)[1], x) || !try_num((*a)[2], y)) return false;
    rot = 0.0;
    if (a->size() > 2 + 1) try_num((*a)[2 + 1], rot);
    return true;
}

bool read_xy(const Sexpr& node, const char* key, double& x, double& y) {
    const SexprList* a = child(node, key);
    if (!a || a->size() <= 2) return false;
    return try_num((*a)[1], x) && try_num((*a)[2], y);
}

bool is_hidden(const Sexpr& node) {
    const SexprList* l = list(node);
    if (!l) return false;
    for (const Sexpr& item : *l) {
        if (const auto* sym = std::get_if<Sexpr::Sym>(&item.v); sym && sym->name == "hide") return true;
        if (tag(item, "hide")) {
            const SexprList* h = list(item);
            if (!h || h->size() < 2 || try_str((*h)[1]) != "no") return true;
        }
    }
    const SexprList* effects = child(node, "effects");
    if (effects) {
        for (const Sexpr& item : *effects) {
            if (const auto* sym = std::get_if<Sexpr::Sym>(&item.v); sym && sym->name == "hide") return true;
            if (tag(item, "hide")) {
                const SexprList* h = list(item);
                if (!h || h->size() < 2 || try_str((*h)[1]) != "no") return true;
            }
        }
    }
    return false;
}

bool is_ground_net(const std::string& name) {
    if (name.empty()) return false;
    return name == pcb_ground_plane_net || name == "AGND" || name == "DGND" ||
           name == "PGND" || name == "CHASSIS_GND" || ends(name, "_GND");
}

bool is_power_net(const std::string& name) {
    if (name.empty() || is_ground_net(name)) return false;
    if (name.front() == '+') return true;
    return name == "VBUS" || name == "VBAT" || name == "VIN" ||
           starts(name, "VCC") || starts(name, "VDD") || starts(name, "PWR");
}

bool is_power_class(const std::string& name) {
    return is_power_net(name) || pcb_classify_net(name) == "POWER";
}

bool is_cap_footprint(const std::string& ref, const std::string& fp_name) {
    if (ref.size() >= 2 && ref[0] == 'C' && std::isdigit(static_cast<unsigned char>(ref[1])) != 0)
        return true;
    return fp_name.find("Capacitor") != std::string::npos ||
           fp_name.find(":C_") != std::string::npos ||
           fp_name.find(":CP_") != std::string::npos;
}

Box4 grow_box(const Box4& b, double margin) {
    return {b.x0 - margin, b.y0 - margin, b.x1 + margin, b.y1 + margin};
}

bool rects_open_overlap(const Box4& a, const Box4& b) {
    return a.x0 < b.x1 && a.x1 > b.x0 && a.y0 < b.y1 && a.y1 > b.y0;
}

bool box_covers(const Box4& outer, const Box4& inner) {
    return inner.x0 >= outer.x0 && inner.y0 >= outer.y0 &&
           inner.x1 <= outer.x1 && inner.y1 <= outer.y1;
}

bool segment_hits_box(double ax, double ay, double bx, double by, const Box4& box, double eps) {
    const double dx = bx - ax;
    const double dy = by - ay;
    double t0 = 0.0;
    double t1 = 1.0;
    const std::array<std::pair<double, double>, layout::edge_count> planes{{
        {-dx, ax - box.x0},
        {dx, box.x1 - ax},
        {-dy, ay - box.y0},
        {dy, box.y1 - ay}}};
    for (const auto& [p_val, q_val] : planes) {
        if (std::fabs(p_val) <= eps) {
            if (q_val < 0.0) return false;
            continue;
        }
        const double r = q_val / p_val;
        if (p_val < 0.0) {
            if (r > t1) return false;
            if (r > t0) t0 = r;
        } else {
            if (r < t0) return false;
            if (r < t1) t1 = r;
        }
    }
    return t0 <= t1;
}

std::pair<double, double> rotated_half_extent(double sw, double sh, double deg) {
    const double rad = deg * dfm_deg_to_rad.value;
    const double c = std::fabs(std::cos(rad));
    const double s = std::fabs(std::sin(rad));
    return {(c * sw + s * sh) / 2.0, (s * sw + c * sh) / 2.0};
}

Box4 turn_local_box(const Box4& local, double deg) {
    const std::array<std::pair<double, double>, layout::edge_count> corners{{
        {local.x0, local.y0}, {local.x1, local.y0},
        {local.x1, local.y1}, {local.x0, local.y1}}};
    bool have = false;
    Box4 out{};
    for (const auto& [cx, cy] : corners) {
        const auto [rx, ry] = turn_point(cx, cy, deg);
        if (!have) {
            out = {rx, ry, rx, ry};
            have = true;
        } else {
            out.x0 = std::min(out.x0, rx);
            out.y0 = std::min(out.y0, ry);
            out.x1 = std::max(out.x1, rx);
            out.y1 = std::max(out.y1, ry);
        }
    }
    return out;
}

double stroke_of(const Sexpr& node) {
    if (const SexprList* st = child(node, "stroke")) {
        for (const Sexpr& item : *st) {
            if (tag(item, "width")) {
                const SexprList* w = list(item);
                double val = 0.0;
                if (w && w->size() > 1 && try_num((*w)[1], val) && val > 0.0) return val;
            }
        }
    }
    if (const SexprList* w = child(node, "width")) {
        double val = 0.0;
        if (w->size() > 1 && try_num((*w)[1], val) && val > 0.0) return val;
    }
    return dfm_default_stroke_mm.value;
}

void font_dims(const Sexpr& node, double& sz, double& th) {
    sz = dfm_default_text_size_mm.value;
    th = dfm_default_stroke_mm.value;
    const SexprList* effects = child(node, "effects");
    if (!effects) return;
    for (const Sexpr& item : *effects) {
        if (!tag(item, "font")) continue;
        const SexprList* font = list(item);
        if (!font) continue;
        for (const Sexpr& sub : *font) {
            if (tag(sub, "size")) {
                const SexprList* sa = list(sub);
                double w = 0.0, h = 0.0;
                if (sa && sa->size() > 2 && try_num((*sa)[1], w) && try_num((*sa)[2], h)) {
                    sz = std::max(w, h);
                } else if (sa && sa->size() > 1 && try_num((*sa)[1], w)) {
                    sz = w;
                }
            } else if (tag(sub, "thickness")) {
                const SexprList* ta = list(sub);
                double v = 0.0;
                if (ta && ta->size() > 1 && try_num((*ta)[1], v) && v > 0.0) th = v;
            }
        }
    }
    th = std::max(th, sz * dfm_text_stroke_ratio.value);
}

Box4 silk_text_box(const Sexpr& node, const std::string& text, double wx, double wy, double rot, double sz, double th) {
    std::size_t lines = 1;
    std::size_t cur = 0;
    std::size_t max_chars = 0;
    const auto cont_mask = static_cast<unsigned char>(layout::nearest_nm(dfm_utf8_cont_mask.value) / layout::nearest_nm(1.0));
    const auto cont_val = static_cast<unsigned char>(layout::nearest_nm(dfm_utf8_cont_value.value) / layout::nearest_nm(1.0));
    for (std::size_t i = 0; i < text.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        if (c == '\n') {
            max_chars = std::max(max_chars, cur);
            cur = 0;
            ++lines;
        } else if ((c & cont_mask) != cont_val) {
            ++cur;
        }
    }
    max_chars = std::max(max_chars, cur);
    if (max_chars == 0) max_chars = 1;
    const double pitch = dfm_multiline_pitch.value;
    const double w = static_cast<double>(max_chars) * sz + th;
    const double h = (static_cast<double>(lines) * pitch - (pitch - 1.0)) * sz + th;
    const double hw = w / 2.0;
    const double hh = h / 2.0;
    double ox = 0.0;
    double oy = 0.0;
    if (const SexprList* effects = child(node, "effects")) {
        for (const Sexpr& item : *effects) {
            if (!tag(item, "justify")) continue;
            const SexprList* ja = list(item);
            if (!ja) continue;
            for (std::size_t k = 1; k < ja->size(); ++k) {
                const std::string tok = try_str((*ja)[k]);
                if (tok == "left") ox = hw;
                else if (tok == "right") ox = -hw;
                else if (tok == "top") oy = hh;
                else if (tok == "bottom") oy = -hh;
            }
        }
    }
    const Box4 turned = turn_local_box({ox - hw, oy - hh, ox + hw, oy + hh}, rot);
    return {wx + turned.x0, wy + turned.y0, wx + turned.x1, wy + turned.y1};
}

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

bool is_copper_layer_name(const std::string& name) {
    return name == "F.Cu" || name == "B.Cu" || (starts(name, "In") && ends(name, ".Cu"));
}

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

double nearest_return_dist(double x, double y, const std::vector<ReturnPoint>& pts, DfmSpatialGrid& grid) {
    if (pts.empty()) return std::numeric_limits<double>::infinity();
    std::vector<std::size_t> cand;
    double best = std::numeric_limits<double>::infinity();
    const layout::Nm max_rings = layout::nearest_nm(dfm_min_ring_search.value) / layout::nearest_nm(1.0);
    for (layout::Nm ring = 1; ring <= max_rings; ++ring) {
        const double reach = static_cast<double>(ring) * dfm_cell_mm.value;
        grid.query({x - reach, y - reach, x + reach, y + reach}, cand);
        for (const std::size_t idx : cand) {
            const double d = std::hypot(pts[idx].x - x, pts[idx].y - y);
            if (d < best) best = d;
        }
        if (best <= reach) return best;
    }
    for (const ReturnPoint& pt : pts) {
        const double d = std::hypot(pt.x - x, pt.y - y);
        if (d < best) best = d;
    }
    return best;
}

void absorb_box(std::optional<Box4>& dst, double x, double y) {
    if (!dst) {
        dst = Box4{x, y, x, y};
    } else {
        dst->x0 = std::min(dst->x0, x);
        dst->y0 = std::min(dst->y0, y);
        dst->x1 = std::max(dst->x1, x);
        dst->y1 = std::max(dst->y1, y);
    }
}

std::optional<Box4> zone_poly_bbox(const Sexpr& zone_node) {
    std::optional<Box4> bbox;
    const SexprList* zl = list(zone_node);
    if (!zl) return bbox;
    for (const Sexpr& sub : *zl) {
        if (!tag(sub, "polygon") && !tag(sub, "filled_polygon")) continue;
        const SexprList* pts = child(sub, "pts");
        if (!pts) continue;
        for (const Sexpr& pt : *pts) {
            if (!tag(pt, "xy")) continue;
            const SexprList* xy_list = list(pt);
            double x = 0.0, y = 0.0;
            if (xy_list && xy_list->size() > 2 && try_num((*xy_list)[1], x) && try_num((*xy_list)[2], y))
                absorb_box(bbox, x, y);
        }
    }
    return bbox;
}

PadShape parse_pad_shape(const std::string& s) {
    if (s == "rect") return PadShape::rect;
    if (s == "circle") return PadShape::circle;
    if (s == "oval") return PadShape::oval;
    if (s == "roundrect") return PadShape::roundrect;
    if (s == "custom") return PadShape::custom;
    return PadShape::other;
}

double explicit_width(const Sexpr& node) {
    if (const SexprList* st = child(node, "stroke")) {
        for (const Sexpr& item : *st) {
            if (!tag(item, "width")) continue;
            const SexprList* w = list(item);
            double val = 0.0;
            if (w && w->size() > 1 && try_num((*w)[1], val) && val > 0.0) return val;
        }
    }
    if (const SexprList* w = child(node, "width")) {
        double val = 0.0;
        if (w->size() > 1 && try_num((*w)[1], val) && val > 0.0) return val;
    }
    return 0.0;
}

void parse_pad_primitives(const Sexpr& pad_node, std::vector<PadPoly>& out) {
    const SexprList* prims = child(pad_node, "primitives");
    if (!prims) return;
    for (const Sexpr& item : *prims) {
        PadPoly poly;
        poly.half_width = explicit_width(item) / 2.0;
        if (tag(item, "gr_poly")) {
            const SexprList* pts = child(item, "pts");
            if (!pts) continue;
            for (const Sexpr& pt : *pts) {
                if (!tag(pt, "xy")) continue;
                const SexprList* xy_l = list(pt);
                double x = 0.0, y = 0.0;
                if (xy_l && xy_l->size() > 2 && try_num((*xy_l)[1], x) && try_num((*xy_l)[2], y))
                    poly.pts.emplace_back(x, y);
            }
        } else if (tag(item, "gr_rect")) {
            double ax = 0.0, ay = 0.0, bx = 0.0, by = 0.0;
            if (!read_xy(item, "start", ax, ay) || !read_xy(item, "end", bx, by)) continue;
            poly.pts = {{ax, ay}, {bx, ay}, {bx, by}, {ax, by}};
        } else if (tag(item, "gr_line")) {
            double ax = 0.0, ay = 0.0, bx = 0.0, by = 0.0;
            if (!read_xy(item, "start", ax, ay) || !read_xy(item, "end", bx, by)) continue;
            poly.pts = {{ax, ay}, {bx, by}};
        } else if (tag(item, "gr_circle")) {
            double cx = 0.0, cy = 0.0, ex = 0.0, ey = 0.0;
            if (!read_xy(item, "center", cx, cy) || !read_xy(item, "end", ex, ey)) continue;
            poly.pts = {{cx, cy}};
            poly.half_width += std::hypot(ex - cx, ey - cy);
        } else {
            continue;
        }
        if (!poly.pts.empty()) out.push_back(std::move(poly));
    }
}

double rect_sdf(double lx, double ly, double hw, double hh) {
    const double ox = std::fabs(lx) - hw;
    const double oy = std::fabs(ly) - hh;
    if (ox > 0.0 || oy > 0.0) return std::hypot(std::max(ox, 0.0), std::max(oy, 0.0));
    return std::max(ox, oy);
}

double point_segment_dist(double px, double py, double ax, double ay, double bx, double by, double eps) {
    const double dx = bx - ax;
    const double dy = by - ay;
    const double len2 = dx * dx + dy * dy;
    if (len2 <= eps * eps) return std::hypot(px - ax, py - ay);
    const double t = std::clamp(((px - ax) * dx + (py - ay) * dy) / len2, 0.0, 1.0);
    return std::hypot(px - (ax + t * dx), py - (ay + t * dy));
}

bool point_in_poly(const std::vector<std::pair<double, double>>& pts, double x, double y) {
    bool inside = false;
    const std::size_t n = pts.size();
    for (std::size_t i = 0, j = n - 1; i < n; j = i++) {
        const double xi = pts[i].first;
        const double yi = pts[i].second;
        const double xj = pts[j].first;
        const double yj = pts[j].second;
        if ((yi > y) != (yj > y)) {
            const double cross_x = xi + (y - yi) * (xj - xi) / (yj - yi);
            if (x < cross_x) inside = !inside;
        }
    }
    return inside;
}

double poly_sdf(const PadPoly& poly, double x, double y, double eps) {
    const std::size_t n = poly.pts.size();
    if (n == 0) return std::numeric_limits<double>::infinity();
    double best = std::numeric_limits<double>::infinity();
    if (n == 1) {
        best = std::hypot(x - poly.pts[0].first, y - poly.pts[0].second);
    } else {
        for (std::size_t i = 0; i < n; ++i) {
            const auto& a = poly.pts[i];
            const auto& b = poly.pts[(i + 1) % n];
            best = std::min(best, point_segment_dist(x, y, a.first, a.second, b.first, b.second, eps));
        }
    }
    const bool inside = n > 2 && point_in_poly(poly.pts, x, y);
    return (inside ? -best : best) - poly.half_width;
}

double roundrect_sdf(double lx, double ly, double hw, double hh, double cr) {
    const double r = std::clamp(cr, 0.0, std::min(hw, hh));
    return rect_sdf(lx, ly, hw - r, hh - r) - r;
}

double pad_sdf(const PadRec& p, double wx, double wy, double eps) {
    const auto [lx, ly] = turn_point(wx - p.x, wy - p.y, -p.rot);
    const double hw = p.sw / 2.0;
    const double hh = p.sh / 2.0;
    if (p.shape == PadShape::circle) return std::hypot(lx, ly) - hw;
    if (p.shape == PadShape::oval) return roundrect_sdf(lx, ly, hw, hh, std::min(hw, hh));
    if (p.shape == PadShape::roundrect) return roundrect_sdf(lx, ly, hw, hh, std::min(p.sw, p.sh) * p.rratio);
    double s = (p.shape == PadShape::custom && p.anchor_circle)
        ? std::hypot(lx, ly) - std::min(hw, hh)
        : rect_sdf(lx, ly, hw, hh);
    if (p.shape == PadShape::custom) {
        for (const PadPoly& poly : p.polys) s = std::min(s, poly_sdf(poly, lx, ly, eps));
    }
    return s;
}

bool pad_anchors_point(const PadRec& p, double wx, double wy, double tol, double eps) {
    return pad_sdf(p, wx, wy, eps) <= tol;
}

double segment_to_aabb_dist(double ax, double ay, double bx, double by, double hw, double hh, double eps) {
    if (hw <= 0.0 && hh <= 0.0) return point_segment_dist(0.0, 0.0, ax, ay, bx, by, eps);
    if (segment_hits_box(ax, ay, bx, by, {-hw, -hh, hw, hh}, eps)) return 0.0;
    double best = std::min(rect_sdf(ax, ay, hw, hh), rect_sdf(bx, by, hw, hh));
    const std::array<std::pair<double, double>, layout::edge_count> corners{{
        {-hw, -hh}, {hw, -hh}, {hw, hh}, {-hw, hh}}};
    for (const auto& [cx, cy] : corners) {
        best = std::min(best, point_segment_dist(cx, cy, ax, ay, bx, by, eps));
    }
    return best;
}

bool segment_hits_rect_local(double ax, double ay, double bx, double by, double hw, double hh, double r, double eps) {
    if (r <= eps) return false;
    return segment_to_aabb_dist(ax, ay, bx, by, std::max(0.0, hw), std::max(0.0, hh), eps) < r - eps;
}

double segment_to_segment_dist(double ax, double ay, double bx, double by,
                               double cx, double cy, double dx, double dy, double eps) {
    const auto cross = [](double px, double py, double qx, double qy, double rx, double ry) {
        return (qx - px) * (ry - py) - (qy - py) * (rx - px);
    };
    const double o1 = cross(ax, ay, bx, by, cx, cy);
    const double o2 = cross(ax, ay, bx, by, dx, dy);
    const double o3 = cross(cx, cy, dx, dy, ax, ay);
    const double o4 = cross(cx, cy, dx, dy, bx, by);
    if (o1 * o2 < 0.0 && o3 * o4 < 0.0) return 0.0;
    return std::min({point_segment_dist(ax, ay, cx, cy, dx, dy, eps),
                     point_segment_dist(bx, by, cx, cy, dx, dy, eps),
                     point_segment_dist(cx, cy, ax, ay, bx, by, eps),
                     point_segment_dist(dx, dy, ax, ay, bx, by, eps)});
}

bool segment_hits_poly_local(const PadPoly& poly, double ax, double ay, double bx, double by, double expand, double eps) {
    const std::size_t n = poly.pts.size();
    if (n == 0) return false;
    const double reach = poly.half_width + expand;
    if (reach <= eps) return false;
    if (n == 1) {
        return point_segment_dist(poly.pts[0].first, poly.pts[0].second, ax, ay, bx, by, eps) < reach - eps;
    }
    if (n > 2 && (point_in_poly(poly.pts, ax, ay) || point_in_poly(poly.pts, bx, by))) {
        return true;
    }
    double best = std::numeric_limits<double>::infinity();
    const std::size_t edges = n == 2 ? 1 : n;
    for (std::size_t i = 0; i < edges; ++i) {
        const auto& u = poly.pts[i];
        const auto& v = poly.pts[(i + 1) % n];
        best = std::min(best, segment_to_segment_dist(ax, ay, bx, by, u.first, u.second, v.first, v.second, eps));
    }
    return best < reach - eps;
}

bool segment_hits_pad_exact(const PadRec& p, double ax, double ay, double bx, double by, double expand, double eps) {
    const auto [lax, lay] = turn_point(ax - p.x, ay - p.y, -p.rot);
    const auto [lbx, lby] = turn_point(bx - p.x, by - p.y, -p.rot);
    const double hw = p.sw / 2.0;
    const double hh = p.sh / 2.0;
    if (p.shape == PadShape::circle) {
        return segment_hits_rect_local(lax, lay, lbx, lby, 0.0, 0.0, hw + expand, eps);
    }
    if (p.shape == PadShape::oval) {
        const double cr = std::min(hw, hh);
        return segment_hits_rect_local(lax, lay, lbx, lby, hw - cr, hh - cr, cr + expand, eps);
    }
    if (p.shape == PadShape::roundrect) {
        const double cr = std::clamp(std::min(p.sw, p.sh) * p.rratio, 0.0, std::min(hw, hh));
        return segment_hits_rect_local(lax, lay, lbx, lby, hw - cr, hh - cr, cr + expand, eps);
    }
    if (p.shape == PadShape::custom) {
        const bool anchor_hit = p.anchor_circle
            ? segment_hits_rect_local(lax, lay, lbx, lby, 0.0, 0.0, std::min(hw, hh) + expand, eps)
            : segment_hits_rect_local(lax, lay, lbx, lby, hw, hh, expand, eps);
        if (anchor_hit) return true;
        for (const PadPoly& poly : p.polys) {
            if (segment_hits_poly_local(poly, lax, lay, lbx, lby, expand, eps)) return true;
        }
        return false;
    }
    return segment_hits_rect_local(lax, lay, lbx, lby, hw, hh, expand, eps);
}

bool box_hits_pad_exact(const PadRec& p, const Box4& box, double expand, double eps) {
    if (box.x0 < p.x && p.x < box.x1 && box.y0 < p.y && p.y < box.y1 && pad_sdf(p, p.x, p.y, eps) < expand - eps) {
        return true;
    }
    const std::array<std::pair<double, double>, layout::edge_count> corners{{
        {box.x0, box.y0}, {box.x1, box.y0}, {box.x1, box.y1}, {box.x0, box.y1}}};
    for (const auto& [cx, cy] : corners) {
        if (pad_sdf(p, cx, cy, eps) < expand - eps) return true;
    }
    for (std::size_t e = 0; e < corners.size(); ++e) {
        const auto& a = corners[e];
        const auto& b = corners[(e + 1) % corners.size()];
        if (segment_hits_pad_exact(p, a.first, a.second, b.first, b.second, expand, eps)) return true;
    }
    if (p.shape == PadShape::custom) {
        for (const PadPoly& poly : p.polys) {
            for (const auto& [qx, qy] : poly.pts) {
                const auto [wx, wy] = turn_point(qx, qy, p.rot);
                if (box.x0 < p.x + wx && p.x + wx < box.x1 && box.y0 < p.y + wy && p.y + wy < box.y1) {
                    return true;
                }
            }
        }
    }
    return false;
}

bool via_touches_layer(const ViaRec& v, const std::string& layer) {
    if (v.spans_multiple) return true;
    return v.layers.count(layer) != 0;
}

bool pad_touches_layer(const PadRec& p, const std::string& layer) {
    if (p.is_tht) return true;
    if (layer == "F.Cu") return p.on_front;
    if (layer == "B.Cu") return p.on_back;
    return false;
}

int silk_side_index(const Sexpr& node) {
    const SexprList* lay = child(node, "layer");
    if (!lay || lay->size() < 2) return -1;
    const std::string name = try_str((*lay)[1]);
    if (name == "F.SilkS") return 0;
    if (name == "B.SilkS") return 1;
    return -1;
}

void collect_silk_prims(const SexprList& root, std::vector<SilkPrim>& out) {
    auto emit_rect_edges = [&](const std::string& label, int side, double half_w,
                               const std::array<std::pair<double, double>, layout::edge_count>& wc) {
        for (std::size_t e = 0; e < wc.size(); ++e) {
            const auto& a = wc[e];
            const auto& b = wc[(e + 1) % wc.size()];
            Box4 bx{std::min(a.first, b.first), std::min(a.second, b.second),
                    std::max(a.first, b.first), std::max(a.second, b.second)};
            out.push_back({label, side, true, a.first, a.second, b.first, b.second, bx, half_w});
        }
    };
    auto is_filled = [](const Sexpr& item) {
        const SexprList* f = child(item, "fill");
        if (!f || f->size() < 2) return false;
        const std::string val = try_str((*f)[1]);
        return val == "solid" || val == "yes";
    };
    for (const Sexpr& node : root) {
        if (tag(node, "gr_text") && !is_hidden(node)) {
            const int side = silk_side_index(node);
            const SexprList* gl = list(node);
            double tx = 0.0, ty = 0.0, trot = 0.0;
            if (side < 0 || !gl || gl->size() < 2 || !read_at(node, tx, ty, trot)) continue;
            double sz = 0.0, th = 0.0;
            font_dims(node, sz, th);
            const std::string txt = try_str((*gl)[1]);
            const Box4 bx = silk_text_box(node, txt, tx, ty, trot, sz, th);
            out.push_back({"gr_text(" + txt + ")", side, false, 0.0, 0.0, 0.0, 0.0, bx, th / 2.0});
            continue;
        }
        if (tag(node, "gr_line")) {
            const int side = silk_side_index(node);
            double ax = 0.0, ay = 0.0, bx = 0.0, by = 0.0;
            if (side < 0 || !read_xy(node, "start", ax, ay) || !read_xy(node, "end", bx, by)) continue;
            const double hw = stroke_of(node) / 2.0;
            out.push_back({"gr_line", side, true, ax, ay, bx, by,
                           {std::min(ax, bx), std::min(ay, by), std::max(ax, bx), std::max(ay, by)}, hw});
            continue;
        }
        if (tag(node, "gr_rect")) {
            const int side = silk_side_index(node);
            double ax = 0.0, ay = 0.0, bx = 0.0, by = 0.0;
            if (side < 0 || !read_xy(node, "start", ax, ay) || !read_xy(node, "end", bx, by)) continue;
            const double hw = stroke_of(node) / 2.0;
            if (is_filled(node)) {
                out.push_back({"gr_rect", side, false, 0.0, 0.0, 0.0, 0.0,
                               {std::min(ax, bx), std::min(ay, by), std::max(ax, bx), std::max(ay, by)}, hw});
            } else {
                emit_rect_edges("gr_rect", side, hw, {{{ax, ay}, {bx, ay}, {bx, by}, {ax, by}}});
            }
            continue;
        }
        if (tag(node, "gr_circle")) {
            const int side = silk_side_index(node);
            double cx = 0.0, cy = 0.0, ex = 0.0, ey = 0.0;
            if (side < 0 || !read_xy(node, "center", cx, cy) || !read_xy(node, "end", ex, ey)) continue;
            const double r = std::hypot(ex - cx, ey - cy);
            const double hw = stroke_of(node) / 2.0;
            out.push_back({"gr_circle", side, false, 0.0, 0.0, 0.0, 0.0,
                           {cx - r, cy - r, cx + r, cy + r}, hw});
            continue;
        }
        if (!tag(node, "footprint") && !tag(node, "module")) continue;
        double fx = 0.0, fy = 0.0, frot = 0.0;
        const SexprList* fl = list(node);
        if (!fl || !read_at(node, fx, fy, frot)) continue;
        std::string ref = "?";
        for (const Sexpr& sub : *fl) {
            const SexprList* sl = list(sub);
            if (!sl || sl->size() <= 2) continue;
            if ((tag(sub, "property") && try_str((*sl)[1]) == "Reference") ||
                (tag(sub, "fp_text") && try_str((*sl)[1]) == "reference")) {
                ref = try_str((*sl)[2]);
                break;
            }
        }
        auto to_w = [&](double lx, double ly) -> std::pair<double, double> {
            const auto [dx, dy] = turn_point(lx, ly, frot);
            return {fx + dx, fy + dy};
        };
        for (const Sexpr& item : *fl) {
            const int side = silk_side_index(item);
            if (side < 0) continue;
            if ((tag(item, "property") || tag(item, "fp_text")) && !is_hidden(item)) {
                const SexprList* tl = list(item);
                double lx = 0.0, ly = 0.0, lrot = 0.0;
                if (!tl || tl->size() <= 2 || !read_at(item, lx, ly, lrot)) continue;
                double sz = 0.0, th = 0.0;
                font_dims(item, sz, th);
                const auto [wx, wy] = to_w(lx, ly);
                const std::string txt = try_str((*tl)[2]);
                const Box4 bx = silk_text_box(item, txt, wx, wy, lrot, sz, th);
                out.push_back({ref + ":" + txt, side, false, 0.0, 0.0, 0.0, 0.0, bx, th / 2.0});
            } else if (tag(item, "fp_line")) {
                double sx = 0.0, sy = 0.0, ex = 0.0, ey = 0.0;
                if (!read_xy(item, "start", sx, sy) || !read_xy(item, "end", ex, ey)) continue;
                const auto [ax, ay] = to_w(sx, sy);
                const auto [bx, by] = to_w(ex, ey);
                const double hw = stroke_of(item) / 2.0;
                out.push_back({ref + ":fp_line", side, true, ax, ay, bx, by,
                               {std::min(ax, bx), std::min(ay, by), std::max(ax, bx), std::max(ay, by)}, hw});
            } else if (tag(item, "fp_rect")) {
                double sx = 0.0, sy = 0.0, ex = 0.0, ey = 0.0;
                if (!read_xy(item, "start", sx, sy) || !read_xy(item, "end", ex, ey)) continue;
                const double hw = stroke_of(item) / 2.0;
                const std::array<std::pair<double, double>, layout::edge_count> wc{{
                    to_w(sx, sy), to_w(ex, sy), to_w(ex, ey), to_w(sx, ey)}};
                if (is_filled(item)) {
                    std::optional<Box4> bb;
                    for (const auto& pt : wc) absorb_box(bb, pt.first, pt.second);
                    if (bb) out.push_back({ref + ":fp_rect", side, false, 0.0, 0.0, 0.0, 0.0, *bb, hw});
                } else {
                    emit_rect_edges(ref + ":fp_rect", side, hw, wc);
                }
            } else if (tag(item, "fp_circle")) {
                double cx = 0.0, cy = 0.0, ex = 0.0, ey = 0.0;
                if (!read_xy(item, "center", cx, cy) || !read_xy(item, "end", ex, ey)) continue;
                const auto [wcx, wcy] = to_w(cx, cy);
                const double r = std::hypot(ex - cx, ey - cy);
                const double hw = stroke_of(item) / 2.0;
                out.push_back({ref + ":fp_circle", side, false, 0.0, 0.0, 0.0, 0.0,
                               {wcx - r, wcy - r, wcx + r, wcy + r}, hw});
            } else if (tag(item, "fp_arc") || tag(item, "fp_poly")) {
                std::optional<Box4> bb;
                double sx = 0.0, sy = 0.0, mx = 0.0, my = 0.0, ex = 0.0, ey = 0.0;
                if (read_xy(item, "start", sx, sy)) {
                    const auto [wx, wy] = to_w(sx, sy);
                    absorb_box(bb, wx, wy);
                }
                if (read_xy(item, "mid", mx, my)) {
                    const auto [wx, wy] = to_w(mx, my);
                    absorb_box(bb, wx, wy);
                }
                if (read_xy(item, "end", ex, ey)) {
                    const auto [wx, wy] = to_w(ex, ey);
                    absorb_box(bb, wx, wy);
                }
                if (const SexprList* pts = child(item, "pts")) {
                    for (const Sexpr& pt : *pts) {
                        if (!tag(pt, "xy")) continue;
                        const SexprList* xy_l = list(pt);
                        double x = 0.0, y = 0.0;
                        if (xy_l && xy_l->size() > 2 && try_num((*xy_l)[1], x) && try_num((*xy_l)[2], y)) {
                            const auto [wx, wy] = to_w(x, y);
                            absorb_box(bb, wx, wy);
                        }
                    }
                }
                if (bb) {
                    const double hw = stroke_of(item) / 2.0;
                    out.push_back({ref + ":fp_gfx", side, false, 0.0, 0.0, 0.0, 0.0, *bb, hw});
                }
            }
        }
    }
}

}

PcbDfmAuditResult check_pcb_dfm(const Sexpr& routed_pcb, const PcbDfmPolicy& policy) {
    if (!tag(routed_pcb, "kicad_pcb")) {
        throw std::runtime_error("check_pcb_dfm: kicad_pcb root required");
    }
    const SexprList& root = *list(routed_pcb);
    const double eps = dfm_geom_eps_mm.value;
    const int d_mm = static_cast<int>(layout::nearest_nm(dfm_report_decimals.value) / layout::nearest_nm(1.0));
    const int d_ang = static_cast<int>(layout::nearest_nm(dfm_angle_decimals.value) / layout::nearest_nm(1.0));

    PcbDfmAuditResult res;
    std::map<layout::Nm, std::string> net_names;
    std::optional<Box4> board_box;
    std::vector<ViaRec> vias;
    std::vector<PadRec> pads;
    std::vector<ZoneRec> zones;
    std::vector<SegRec> segs;
    std::vector<std::pair<layout::Nm, std::string>> cu_entries;
    std::vector<HoleRec> holes;
    std::vector<CapRec> decaps;

    for (const Sexpr& node : root) {
        if (tag(node, "layers")) {
            const SexprList* ll = list(node);
            if (ll) {
                for (std::size_t k = 1; k < ll->size(); ++k) {
                    const SexprList* entry = list((*ll)[k]);
                    double lid = 0.0;
                    if (!entry || entry->size() < 2 || !try_num((*entry)[0], lid)) continue;
                    const std::string lname = try_str((*entry)[1]);
                    if (is_copper_layer_name(lname)) cu_entries.emplace_back(layout::nearest_nm(lid), lname);
                }
            }
            continue;
        }
        if (tag(node, "net")) {
            const SexprList* nl = list(node);
            double nval = 0.0;
            if (nl && nl->size() > 2 && try_num((*nl)[1], nval)) {
                net_names[layout::nearest_nm(nval)] = try_str((*nl)[2]);
            }
            continue;
        }
        if (tag(node, "gr_line") || tag(node, "gr_rect")) {
            const SexprList* lay = child(node, "layer");
            if (lay && lay->size() > 1 && try_str((*lay)[1]) == "Edge.Cuts") {
                double ax = 0.0, ay = 0.0, bx = 0.0, by = 0.0;
                if (read_xy(node, "start", ax, ay) && read_xy(node, "end", bx, by)) {
                    absorb_box(board_box, ax, ay);
                    absorb_box(board_box, bx, by);
                }
            }
            continue;
        }
        if (tag(node, "zone")) {
            const SexprList* nl = child(node, "net");
            double nval = 0.0;
            if (!nl || nl->size() < 2 || !try_num((*nl)[1], nval)) continue;
            const layout::Nm nk = layout::nearest_nm(nval);
            const auto bb = zone_poly_bbox(node);
            if (!bb) continue;
            if (const SexprList* lay = child(node, "layer"); lay && lay->size() > 1) {
                zones.push_back({nk, try_str((*lay)[1]), *bb});
            }
            if (const SexprList* lays = child(node, "layers")) {
                for (std::size_t k = 1; k < lays->size(); ++k) {
                    zones.push_back({nk, try_str((*lays)[k]), *bb});
                }
            }
            continue;
        }
        if (tag(node, "via")) {
            ViaRec v;
            double vrot = 0.0;
            if (!read_at(node, v.x, v.y, vrot)) continue;
            if (const SexprList* sz = child(node, "size"); sz && sz->size() > 1) try_num((*sz)[1], v.size);
            if (const SexprList* dr = child(node, "drill"); dr && dr->size() > 1) try_num((*dr)[1], v.drill);
            if (const SexprList* nt = child(node, "net"); nt && nt->size() > 1) {
                double nv = 0.0;
                if (try_num((*nt)[1], nv)) v.net_key = layout::nearest_nm(nv);
            }
            if (const SexprList* lays = child(node, "layers")) {
                v.on_front = false;
                v.on_back = false;
                for (std::size_t k = 1; k < lays->size(); ++k) {
                    const std::string l = try_str((*lays)[k]);
                    v.layers.insert(l);
                    if (l == "F.Cu" || l == "*.Cu") v.on_front = true;
                    if (l == "B.Cu" || l == "*.Cu") v.on_back = true;
                }
                v.spans_multiple = v.layers.size() >= 2 || v.layers.count("*.Cu") != 0;
            }
            vias.push_back(std::move(v));
            continue;
        }
        if (tag(node, "footprint") || tag(node, "module")) {
            const SexprList* fl = list(node);
            double fx = 0.0, fy = 0.0, frot = 0.0;
            if (!fl || !read_at(node, fx, fy, frot)) continue;
            const std::string fp_name = fl->size() > 1 ? try_str((*fl)[1]) : std::string{};
            std::string ref = "?";
            for (const Sexpr& sub : *fl) {
                const SexprList* sl = list(sub);
                if (!sl || sl->size() <= 2) continue;
                if ((tag(sub, "property") && try_str((*sl)[1]) == "Reference") ||
                    (tag(sub, "fp_text") && try_str((*sl)[1]) == "reference")) {
                    ref = try_str((*sl)[2]);
                    break;
                }
            }
            std::vector<std::size_t> fp_elec_pads;
            for (const Sexpr& sub : *fl) {
                if (!tag(sub, "pad")) continue;
                const SexprList* pl = list(sub);
                if (!pl || pl->size() <= 2) continue;
                PadRec p;
                p.ref = ref;
                p.pad_num = try_str((*pl)[1]);
                p.pad_type = try_str((*pl)[2]);
                if (pl->size() > 2 + 1) p.shape = parse_pad_shape(try_str((*pl)[2 + 1]));
                if (const SexprList* rr = child(sub, "roundrect_rratio"); rr && rr->size() > 1) {
                    double rv = 0.0;
                    if (try_num((*rr)[1], rv)) p.rratio = std::clamp(rv, 0.0, 1.0 / 2.0);
                }
                if (p.shape == PadShape::custom) {
                    parse_pad_primitives(sub, p.polys);
                    if (const SexprList* opts = child(sub, "options")) {
                        for (const Sexpr& opt : *opts) {
                            if (!tag(opt, "anchor")) continue;
                            const SexprList* al = list(opt);
                            if (al && al->size() > 1 && try_str((*al)[1]) == "circle") p.anchor_circle = true;
                        }
                    }
                }
                double px = 0.0, py = 0.0, prot = 0.0;
                if (!read_at(sub, px, py, prot) || !read_xy(sub, "size", p.sw, p.sh)) continue;
                const auto [dx, dy] = turn_point(px, py, frot);
                p.x = fx + dx;
                p.y = fy + dy;
                p.rot = prot;
                p.is_smd = p.pad_type == "smd";
                p.is_tht = p.pad_type == "thru_hole";
                if (const SexprList* dr = child(sub, "drill")) {
                    for (std::size_t k = 1; k < dr->size(); ++k) {
                        double dv = 0.0;
                        if (try_num((*dr)[k], dv) && dv > p.drill) p.drill = dv;
                    }
                }
                if (const SexprList* sm = child(sub, "solder_mask_margin"); sm && sm->size() > 1) {
                    double mv = 0.0;
                    if (try_num((*sm)[1], mv) && mv > 0.0) p.mask_margin = mv;
                }
                if (const SexprList* nt = child(sub, "net"); nt && nt->size() > 1) {
                    double nv = 0.0;
                    if (try_num((*nt)[1], nv)) p.net_key = layout::nearest_nm(nv);
                    if (nt->size() > 2) p.net_name = try_str((*nt)[2]);
                }
                p.on_front = p.is_tht || p.pad_type == "np_thru_hole";
                p.on_back = p.on_front;
                if (const SexprList* lays = child(sub, "layers")) {
                    for (std::size_t k = 1; k < lays->size(); ++k) {
                        const std::string l = try_str((*lays)[k]);
                        if (l == "F.Cu" || l == "F.Mask" || l == "*.Cu" || l == "*.Mask") p.on_front = true;
                        if (l == "B.Cu" || l == "B.Mask" || l == "*.Cu" || l == "*.Mask") p.on_back = true;
                    }
                }
                const auto [hx, hy] = rotated_half_extent(std::max(p.sw, p.drill), std::max(p.sh, p.drill), p.rot);
                p.aabb = {p.x - hx, p.y - hy, p.x + hx, p.y + hy};
                for (const PadPoly& poly : p.polys) {
                    for (const auto& [qx, qy] : poly.pts) {
                        const auto [wx, wy] = turn_point(qx, qy, p.rot);
                        p.aabb.x0 = std::min(p.aabb.x0, p.x + wx - poly.half_width);
                        p.aabb.y0 = std::min(p.aabb.y0, p.y + wy - poly.half_width);
                        p.aabb.x1 = std::max(p.aabb.x1, p.x + wx + poly.half_width);
                        p.aabb.y1 = std::max(p.aabb.y1, p.y + wy + poly.half_width);
                    }
                }
                p.mask_aabb = grow_box(p.aabb, p.mask_margin);
                const std::size_t pidx = pads.size();
                pads.push_back(std::move(p));
                if (pads[pidx].pad_type != "np_thru_hole") fp_elec_pads.push_back(pidx);
            }
            if (fp_elec_pads.size() == 2 && is_cap_footprint(ref, fp_name)) {
                const PadRec& p0 = pads[fp_elec_pads[0]];
                const PadRec& p1 = pads[fp_elec_pads[1]];
                const std::string n0 = p0.net_name.empty() && net_names.count(p0.net_key) ? net_names.at(p0.net_key) : p0.net_name;
                const std::string n1 = p1.net_name.empty() && net_names.count(p1.net_key) ? net_names.at(p1.net_key) : p1.net_name;
                if (is_ground_net(n0) && is_power_net(n1)) {
                    decaps.push_back({ref, p0.x, p0.y, n1});
                } else if (is_ground_net(n1) && is_power_net(n0)) {
                    decaps.push_back({ref, p1.x, p1.y, n0});
                }
            }
        }
    }

    for (ViaRec& v : vias) {
        if (v.net_name.empty() && net_names.count(v.net_key)) v.net_name = net_names.at(v.net_key);
    }
    for (PadRec& p : pads) {
        if (p.net_name.empty() && net_names.count(p.net_key)) p.net_name = net_names.at(p.net_key);
    }

    res.vias_checked = static_cast<int>(vias.size());
    res.pads_checked = static_cast<int>(pads.size());

    DfmSpatialGrid via_grid;
    via_grid.init();
    std::array<DfmSpatialGrid, 2> pad_side_grid;
    pad_side_grid[0].init();
    pad_side_grid[1].init();

    for (std::size_t i = 0; i < pads.size(); ++i) {
        const PadRec& p = pads[i];
        if (p.on_front) pad_side_grid[0].insert(i, p.mask_aabb);
        if (p.on_back) pad_side_grid[1].insert(i, p.mask_aabb);
        if (p.drill > 0.0) holes.push_back({p.ref + "." + p.pad_num, p.x, p.y, p.drill});
    }
    for (std::size_t i = 0; i < vias.size(); ++i) {
        const ViaRec& v = vias[i];
        const double r = std::max(v.size, v.drill) / 2.0;
        via_grid.insert(i, {v.x - r, v.y - r, v.x + r, v.y + r});
        if (v.drill > 0.0) holes.push_back({"via(" + v.net_name + ")", v.x, v.y, v.drill});
    }

    std::vector<std::size_t> cand;
    std::vector<std::size_t> side_cand;
    std::vector<std::uint32_t> pad_seen(pads.size(), 0);
    std::uint32_t via_gen = 0;
    const double max_dam = std::max({policy.mask_dam_mm, policy.foreign_mask_dam_mm, policy.power_foreign_mask_dam_mm});
    for (const ViaRec& v : vias) {
        if (v.net_key == 0 || v.size <= 0.0) continue;
        const double vr = v.size / 2.0;
        const double reach = vr + max_dam + eps;
        const Box4 query_b{v.x - reach, v.y - reach, v.x + reach, v.y + reach};
        cand.clear();
        ++via_gen;
        if (via_gen == 0) {
            std::fill(pad_seen.begin(), pad_seen.end(), 0);
            via_gen = 1;
        }
        auto gather_side = [&](std::size_t side) {
            pad_side_grid[side].query(query_b, side_cand);
            for (const std::size_t pi : side_cand) {
                if (pad_seen[pi] != via_gen) {
                    pad_seen[pi] = via_gen;
                    cand.push_back(pi);
                }
            }
        };
        if (v.on_front) gather_side(0);
        if (v.on_back) gather_side(1);
        const bool via_power = is_power_class(v.net_name);
        for (const std::size_t pi : cand) {
            const PadRec& p = pads[pi];
            if (!((v.on_front && p.on_front) || (v.on_back && p.on_back))) continue;
            if (p.net_key != v.net_key) {
                if (p.net_key == 0) continue;
                const double s = pad_sdf(p, v.x, v.y, eps);
                const double foreign_gap = s - vr;
                const double req_dam = (via_power || is_power_class(p.net_name))
                    ? policy.power_foreign_mask_dam_mm
                    : policy.foreign_mask_dam_mm;
                if (foreign_gap < req_dam - eps) {
                    ++res.mask_dam_sliver_count;
                    res.errors.push_back("foreign mask dam sliver: via(" + v.net_name + ") @" + f(v.x, d_mm) + "," +
                                         f(v.y, d_mm) + " gap=" + f(foreign_gap, d_mm) + "mm < " +
                                         f(req_dam, d_mm) + "mm to " + p.ref + "." + p.pad_num +
                                         "(" + p.net_name + ")");
                }
                continue;
            }
            if (!p.is_smd) continue;
            const double s = pad_sdf(p, v.x, v.y, eps);
            if (s > 0.0) {
                const double rim_gap = s - vr;
                if (rim_gap > eps && rim_gap < policy.mask_dam_mm - eps) {
                    ++res.mask_dam_sliver_count;
                    res.errors.push_back("mask dam sliver: via(" + v.net_name + ") @" + f(v.x, d_mm) + "," + f(v.y, d_mm) +
                                         " gap=" + f(rim_gap, d_mm) + "mm < " + f(policy.mask_dam_mm, d_mm) + "mm to " +
                                         p.ref + "." + p.pad_num);
                } else if (rim_gap <= eps) {
                    ++res.pad_straddle_count;
                    res.errors.push_back("VIP pad-straddle: via(" + v.net_name + ") @" + f(v.x, d_mm) + "," + f(v.y, d_mm) +
                                         " straddles " + p.ref + "." + p.pad_num);
                }
            } else {
                const double rim_inset = -s - vr;
                if (rim_inset >= policy.vip_edge_inset_mm - eps) {
                    ++res.clean_vip_count;
                } else if (rim_inset >= -eps) {
                    ++res.shallow_vip_count;
                    res.warnings.push_back("shallow VIP: via(" + v.net_name + ") @" + f(v.x, d_mm) + "," + f(v.y, d_mm) +
                                           " inset=" + f(rim_inset, d_mm) + "mm < " + f(policy.vip_edge_inset_mm, d_mm) +
                                           "mm inside " + p.ref + "." + p.pad_num);
                } else {
                    ++res.pad_straddle_count;
                    res.errors.push_back("VIP pad-straddle: via(" + v.net_name + ") @" + f(v.x, d_mm) + "," + f(v.y, d_mm) +
                                         " overhang=" + f(-rim_inset, d_mm) + "mm beyond " + p.ref + "." + p.pad_num);
                }
            }
        }
    }

    using LayerNetKey = std::pair<std::string, layout::Nm>;
    std::map<LayerNetKey, std::map<layout::Point, std::vector<layout::Point>, PointLess>> adj;
    for (const Sexpr& node : root) {
        if (!tag(node, "segment")) continue;
        double x0 = 0.0, y0 = 0.0, x1 = 0.0, y1 = 0.0;
        if (!read_xy(node, "start", x0, y0) || !read_xy(node, "end", x1, y1)) continue;
        const SexprList* lay = child(node, "layer");
        const SexprList* nt = child(node, "net");
        if (!lay || lay->size() < 2) continue;
        const std::string layer = try_str((*lay)[1]);
        layout::Nm nk = 0;
        if (nt && nt->size() > 1) {
            double nv = 0.0;
            if (try_num((*nt)[1], nv)) nk = layout::nearest_nm(nv);
        }
        ++res.segments_checked;
        const layout::Point p0{layout::nearest_nm(x0), layout::nearest_nm(y0)};
        const layout::Point p1{layout::nearest_nm(x1), layout::nearest_nm(y1)};
        if (p0 == p1 || std::hypot(x1 - x0, y1 - y0) <= eps) {
            ++res.zero_length_segment_count;
            res.errors.push_back("zero-length segment on " + layer + " @" + f(x0, d_mm) + "," + f(y0, d_mm));
            continue;
        }
        auto& g = adj[{layer, nk}];
        g[p0].push_back(p1);
        g[p1].push_back(p0);
        segs.push_back({x0, y0, x1, y1, nk, layer});
    }

    DfmSpatialGrid seg_grid;
    seg_grid.init();
    for (std::size_t i = 0; i < segs.size(); ++i) {
        const SegRec& s = segs[i];
        seg_grid.insert(i, {std::min(s.x0, s.x1), std::min(s.y0, s.y1), std::max(s.x0, s.x1), std::max(s.y0, s.y1)});
    }

    const double anchor_tol = dfm_anchor_tol_mm.value;
    const double tjunc_tol = dfm_tjunc_tol_mm.value;
    const double acute_limit = policy.acute_angle_deg - policy.acute_angle_eps_deg;
    for (const auto& [ln, graph] : adj) {
        const std::string& layer = ln.first;
        const layout::Nm nk = ln.second;
        const std::string nname = net_names.count(nk) ? net_names.at(nk) : std::string{};
        for (const auto& [pt, raw_nbrs] : graph) {
            std::vector<layout::Point> nbrs = raw_nbrs;
            std::sort(nbrs.begin(), nbrs.end(), PointLess{});
            nbrs.erase(std::unique(nbrs.begin(), nbrs.end()), nbrs.end());
            const double px = layout::to_mm(pt.x);
            const double py = layout::to_mm(pt.y);
            if (nbrs.size() >= 2) {
                for (std::size_t i = 0; i < nbrs.size(); ++i) {
                    const double ux = layout::to_mm(nbrs[i].x - pt.x);
                    const double uy = layout::to_mm(nbrs[i].y - pt.y);
                    const double lu = std::hypot(ux, uy);
                    if (lu <= eps) continue;
                    for (std::size_t j = i + 1; j < nbrs.size(); ++j) {
                        const double vx = layout::to_mm(nbrs[j].x - pt.x);
                        const double vy = layout::to_mm(nbrs[j].y - pt.y);
                        const double lv = std::hypot(vx, vy);
                        if (lv <= eps) continue;
                        const double cos_t = std::clamp((ux * vx + uy * vy) / (lu * lv), -1.0, 1.0);
                        const double deg = std::acos(cos_t) * dfm_rad_to_deg.value;
                        if (deg < acute_limit) {
                            ++res.acute_angle_count;
                            res.errors.push_back("acute copper angle (" + f(deg, d_ang) + " deg) on " + layer +
                                                 " net=" + nname + " @" + f(px, d_mm) + "," + f(py, d_mm));
                        }
                    }
                }
            }
            if (nbrs.size() == 1) {
                bool anchored = false;
                via_grid.query({px - anchor_tol, py - anchor_tol, px + anchor_tol, py + anchor_tol}, cand);
                for (const std::size_t vi : cand) {
                    const ViaRec& v = vias[vi];
                    if (v.net_key != nk || !via_touches_layer(v, layer)) continue;
                    if (std::hypot(v.x - px, v.y - py) <= v.size / 2.0 + anchor_tol) {
                        anchored = true;
                        break;
                    }
                }
                if (!anchored) {
                    const int side_hint = layer == "F.Cu" ? 0 : (layer == "B.Cu" ? 1 : -1);
                    if (side_hint >= 0) {
                        pad_side_grid[static_cast<std::size_t>(side_hint)].query(
                            {px - anchor_tol, py - anchor_tol, px + anchor_tol, py + anchor_tol}, cand);
                        for (const std::size_t pi : cand) {
                            const PadRec& p = pads[pi];
                            if (p.net_key != nk || !pad_touches_layer(p, layer)) continue;
                            if (pad_anchors_point(p, px, py, anchor_tol, eps)) {
                                anchored = true;
                                break;
                            }
                        }
                    } else {
                        for (const PadRec& p : pads) {
                            if (!p.is_tht || p.net_key != nk) continue;
                            if (pad_anchors_point(p, px, py, anchor_tol, eps)) {
                                anchored = true;
                                break;
                            }
                        }
                    }
                }
                if (!anchored) {
                    for (const ZoneRec& z : zones) {
                        if (z.net_key == nk && z.layer == layer && contains(grow_box(z.bbox, anchor_tol), px, py)) {
                            anchored = true;
                            break;
                        }
                    }
                }
                if (!anchored) {
                    seg_grid.query({px - tjunc_tol, py - tjunc_tol, px + tjunc_tol, py + tjunc_tol}, cand);
                    for (const std::size_t si : cand) {
                        const SegRec& s = segs[si];
                        if (s.net_key != nk || s.layer != layer) continue;
                        const layout::Point sp0{layout::nearest_nm(s.x0), layout::nearest_nm(s.y0)};
                        const layout::Point sp1{layout::nearest_nm(s.x1), layout::nearest_nm(s.y1)};
                        if (sp0 == pt || sp1 == pt) continue;
                        const double dx = s.x1 - s.x0;
                        const double dy = s.y1 - s.y0;
                        const double len = std::hypot(dx, dy);
                        if (len <= 2.0 * tjunc_tol + eps) continue;
                        const double t = ((px - s.x0) * dx + (py - s.y0) * dy) / (len * len);
                        const double t_margin = tjunc_tol / len;
                        if (t <= t_margin || t >= 1.0 - t_margin) continue;
                        const double dist = std::hypot(px - (s.x0 + t * dx), py - (s.y0 + t * dy));
                        if (dist <= tjunc_tol + eps) {
                            anchored = true;
                            break;
                        }
                    }
                }
                if (!anchored) {
                    ++res.micro_stub_count;
                    res.errors.push_back("dangling micro-stub on " + layer + " net=" + nname +
                                         " @" + f(px, d_mm) + "," + f(py, d_mm));
                }
            }
        }
    }

    const RefdesOverlapResult refdes = check_refdes_overlap(routed_pcb, true);
    res.refdes_overlap_count = static_cast<int>(refdes.top_pairs.size()) + refdes.bottom_pairs;
    for (const auto& [r1, r2] : refdes.top_pairs) {
        res.errors.push_back("refdes overlap (F.SilkS): " + r1 + " vs " + r2);
    }
    if (refdes.bottom_pairs > 0) {
        res.errors.push_back("refdes overlap (B.SilkS): " + std::to_string(refdes.bottom_pairs) + " pair(s)");
    }

    std::vector<SilkPrim> silks;
    collect_silk_prims(root, silks);
    for (const SilkPrim& sp : silks) {
        const double margin = policy.silk_clearance_mm + sp.half_stroke;
        const Box4 query_b = grow_box(sp.box, margin);
        via_grid.query(query_b, cand);
        for (const std::size_t vi : cand) {
            const ViaRec& v = vias[vi];
            const double vr = std::max(v.size, v.drill) / 2.0;
            const Box4 vbox{v.x - vr - margin, v.y - vr - margin, v.x + vr + margin, v.y + vr + margin};
            const bool hit = sp.is_seg
                ? segment_hits_box(sp.ax, sp.ay, sp.bx, sp.by, vbox, eps)
                : rects_open_overlap(sp.box, vbox);
            if (hit) {
                ++res.silk_over_via_count;
                res.errors.push_back("silk over via: " + sp.label + " hits via(" + v.net_name + ") @" +
                                     f(v.x, d_mm) + "," + f(v.y, d_mm));
                break;
            }
        }
        pad_side_grid[static_cast<std::size_t>(sp.side)].query(query_b, cand);
        for (const std::size_t pi : cand) {
            const PadRec& p = pads[pi];
            const Box4 pbox = grow_box(p.mask_aabb, margin);
            const bool broad_hit = sp.is_seg
                ? segment_hits_box(sp.ax, sp.ay, sp.bx, sp.by, pbox, eps)
                : rects_open_overlap(sp.box, pbox);
            if (!broad_hit) continue;
            const double expand = margin + p.mask_margin;
            const bool hit = sp.is_seg
                ? segment_hits_pad_exact(p, sp.ax, sp.ay, sp.bx, sp.by, expand, eps)
                : box_hits_pad_exact(p, sp.box, expand, eps);
            if (hit) {
                ++res.silk_over_pad_count;
                res.errors.push_back("silk over pad: " + sp.label + " hits " + p.ref + "." + p.pad_num);
                break;
            }
        }
        if (board_box) {
            const Box4 inset{board_box->x0 + margin, board_box->y0 + margin,
                             board_box->x1 - margin, board_box->y1 - margin};
            if (inset.x0 >= inset.x1 || inset.y0 >= inset.y1 || !box_covers(inset, sp.box)) {
                ++res.silk_over_edge_count;
                res.errors.push_back("silk over board edge: " + sp.label);
            }
        }
    }

    std::vector<ReturnPoint> gnd_returns;
    DfmSpatialGrid gnd_grid;
    gnd_grid.init();
    for (const ViaRec& v : vias) {
        if (is_ground_net(v.net_name)) {
            const std::size_t gi = gnd_returns.size();
            gnd_returns.push_back({v.x, v.y});
            gnd_grid.insert(gi, {v.x, v.y, v.x, v.y});
        }
    }
    for (const PadRec& p : pads) {
        if (p.is_tht && is_ground_net(p.net_name)) {
            const std::size_t gi = gnd_returns.size();
            gnd_returns.push_back({p.x, p.y});
            gnd_grid.insert(gi, {p.x, p.y, p.x, p.y});
        }
    }

    std::sort(cu_entries.begin(), cu_entries.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    std::vector<std::string> cu_layers;
    std::map<std::string, std::size_t> cu_index;
    for (const auto& entry : cu_entries) {
        if (cu_index.count(entry.second) != 0) continue;
        cu_index.emplace(entry.second, cu_layers.size());
        cu_layers.push_back(entry.second);
    }
    std::vector<bool> inner_gnd_plane(cu_layers.size(), false);
    std::vector<std::vector<Box4>> gnd_plane_boxes(cu_layers.size());
    if (cu_layers.size() > 2) {
        std::vector<bool> has_gnd(cu_layers.size(), false);
        std::vector<bool> has_non_gnd(cu_layers.size(), false);
        for (const ZoneRec& z : zones) {
            const auto it = cu_index.find(z.layer);
            if (it == cu_index.end()) continue;
            const std::size_t idx = it->second;
            if (idx == 0 || idx + 1 >= cu_layers.size()) continue;
            const std::string zname = net_names.count(z.net_key) ? net_names.at(z.net_key) : std::string{};
            if (is_ground_net(zname)) {
                has_gnd[idx] = true;
                gnd_plane_boxes[idx].push_back(z.bbox);
            } else {
                has_non_gnd[idx] = true;
            }
        }
        for (std::size_t idx = 1; idx + 1 < cu_layers.size(); ++idx) {
            inner_gnd_plane[idx] = has_gnd[idx] && !has_non_gnd[idx];
        }
    }
    const auto shares_reference_plane = [&](const ViaRec& v) {
        if (cu_layers.size() <= 2) return false;
        const double reach = v.size / 2.0 + anchor_tol;
        const Box4 qb{v.x - reach, v.y - reach, v.x + reach, v.y + reach};
        std::set<std::size_t> active_indices;
        seg_grid.query(qb, cand);
        for (const std::size_t si : cand) {
            const SegRec& s = segs[si];
            if (s.net_key != v.net_key) continue;
            if (point_segment_dist(v.x, v.y, s.x0, s.y0, s.x1, s.y1, eps) > reach) continue;
            const auto it = cu_index.find(s.layer);
            if (it == cu_index.end()) return false;
            active_indices.insert(it->second);
        }
        auto gather_pad_layers = [&](std::size_t side, const std::string& lname) {
            const auto it = cu_index.find(lname);
            if (it == cu_index.end()) return;
            pad_side_grid[side].query(qb, cand);
            for (const std::size_t pi : cand) {
                const PadRec& p = pads[pi];
                if (!p.is_smd || p.net_key != v.net_key) continue;
                if (pad_anchors_point(p, v.x, v.y, reach, eps)) {
                    active_indices.insert(it->second);
                    break;
                }
            }
        };
        if (v.on_front) gather_pad_layers(0, "F.Cu");
        if (v.on_back) gather_pad_layers(1, "B.Cu");
        if (active_indices.size() < 2) return false;
        for (std::size_t p = 1; p + 1 < cu_layers.size(); ++p) {
            if (!inner_gnd_plane[p]) continue;
            bool covered = false;
            for (const Box4& zb : gnd_plane_boxes[p]) {
                if (contains(zb, v.x, v.y)) {
                    covered = true;
                    break;
                }
            }
            if (!covered) continue;
            bool all_adjacent = true;
            for (const std::size_t lay_idx : active_indices) {
                if (lay_idx + 1 != p && lay_idx != p + 1) {
                    all_adjacent = false;
                    break;
                }
            }
            if (all_adjacent) return true;
        }
        return false;
    };

    for (const ViaRec& v : vias) {
        if (v.net_key == 0 || !v.spans_multiple || is_ground_net(v.net_name) || is_power_net(v.net_name)) continue;
        if (shares_reference_plane(v)) continue;
        const double dist = nearest_return_dist(v.x, v.y, gnd_returns, gnd_grid);
        if (dist > policy.hs_return_via_max_mm + eps) {
            ++res.hs_return_via_far_count;
            res.warnings.push_back("signal layer-transition via(" + v.net_name + ") @" + f(v.x, d_mm) + "," +
                                   f(v.y, d_mm) + " nearest GND return=" +
                                   (std::isfinite(dist) ? f(dist, d_mm) + "mm" : std::string("none")) +
                                   " > " + f(policy.hs_return_via_max_mm, d_mm) + "mm");
        }
    }
    for (const CapRec& cap : decaps) {
        const double dist = nearest_return_dist(cap.gnd_x, cap.gnd_y, gnd_returns, gnd_grid);
        if (dist > policy.cap_gnd_via_max_mm + eps) {
            ++res.cap_gnd_via_far_count;
            res.warnings.push_back("decoupling cap " + cap.ref + " (" + cap.power_net + ") GND pad nearest GND return=" +
                                   (std::isfinite(dist) ? f(dist, d_mm) + "mm" : std::string("none")) +
                                   " > " + f(policy.cap_gnd_via_max_mm, d_mm) + "mm");
        }
    }

    for (const ViaRec& v : vias) {
        const double annular = (v.size - v.drill) / 2.0;
        if (v.drill <= 0.0 || annular < policy.min_annular_ring_mm - eps) {
            ++res.annular_ring_fail_count;
            res.errors.push_back("annular ring fail: via(" + v.net_name + ") @" + f(v.x, d_mm) + "," + f(v.y, d_mm) +
                                 " ring=" + f(annular, d_mm) + "mm < " + f(policy.min_annular_ring_mm, d_mm) + "mm");
        }
    }

    DfmSpatialGrid hole_grid;
    hole_grid.init();
    double max_hole_r = 0.0;
    for (std::size_t i = 0; i < holes.size(); ++i) {
        const double r = holes[i].drill / 2.0;
        if (r > max_hole_r) max_hole_r = r;
        hole_grid.insert(i, {holes[i].x - r, holes[i].y - r, holes[i].x + r, holes[i].y + r});
    }
    for (std::size_t i = 0; i < holes.size(); ++i) {
        const HoleRec& a = holes[i];
        const double reach = a.drill / 2.0 + max_hole_r + policy.hole_to_hole_mm + eps;
        hole_grid.query({a.x - reach, a.y - reach, a.x + reach, a.y + reach}, cand);
        for (const std::size_t j : cand) {
            if (j <= i) continue;
            const HoleRec& b = holes[j];
            const double gap = std::hypot(a.x - b.x, a.y - b.y) - (a.drill / 2.0 + b.drill / 2.0);
            if (gap < policy.hole_to_hole_mm - eps) {
                ++res.hole_to_hole_fail_count;
                res.errors.push_back("hole-to-hole fail: " + a.label + " vs " + b.label +
                                     " gap=" + f(gap, d_mm) + "mm < " + f(policy.hole_to_hole_mm, d_mm) + "mm");
            }
        }
    }

    res.ok = res.errors.empty();
    return res;
}

std::string format_pcb_dfm_report(const PcbDfmAuditResult& r) {
    std::ostringstream out;
    out << "MICROSCOPIC DFM AUDIT: " << (r.ok ? "PASS" : "FAIL") << "\n"
        << "  inspected: vias=" << r.vias_checked
        << " pads=" << r.pads_checked
        << " segments=" << r.segments_checked << "\n"
        << "  mask_dam_slivers=" << r.mask_dam_sliver_count
        << " clean_vip=" << r.clean_vip_count
        << " shallow_vip=" << r.shallow_vip_count
        << " pad_straddles=" << r.pad_straddle_count << "\n"
        << "  acute_angles=" << r.acute_angle_count
        << " zero_len_segments=" << r.zero_length_segment_count
        << " micro_stubs=" << r.micro_stub_count << "\n"
        << "  silk_over_via=" << r.silk_over_via_count
        << " silk_over_pad=" << r.silk_over_pad_count
        << " silk_over_edge=" << r.silk_over_edge_count
        << " refdes_overlaps=" << r.refdes_overlap_count << "\n"
        << "  hs_return_via_far=" << r.hs_return_via_far_count
        << " cap_gnd_via_far=" << r.cap_gnd_via_far_count << "\n"
        << "  annular_ring_fails=" << r.annular_ring_fail_count
        << " hole_to_hole_fails=" << r.hole_to_hole_fail_count << "\n";
    if (!r.errors.empty()) {
        out << "  ERRORS (" << r.errors.size() << "):\n";
        for (const std::string& e : r.errors) out << "    ERROR: " << e << "\n";
    }
    if (!r.warnings.empty()) {
        out << "  WARNINGS (" << r.warnings.size() << "):\n";
        for (const std::string& w : r.warnings) out << "    WARN: " << w << "\n";
    }
    return out.str();
}

}
