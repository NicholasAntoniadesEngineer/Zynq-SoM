#include "pcb_checks_dfm_internal.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <limits>

namespace schgen::pcb_dfm_detail {

using namespace pcb_checks;

namespace {

double rect_sdf(double lx, double ly, double hw, double hh) {
    const double ox = std::fabs(lx) - hw;
    const double oy = std::fabs(ly) - hh;
    if (ox > 0.0 || oy > 0.0) return std::hypot(std::max(ox, 0.0), std::max(oy, 0.0));
    return std::max(ox, oy);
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

std::string net_base_upper(const std::string& name) {
    const std::size_t slash = name.rfind('/');
    std::string out = slash == std::string::npos ? name : name.substr(slash + 1);
    for (char& ch : out) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    return out;
}

}

void DfmSpatialGrid::init() {
    cell_nm = layout::nearest_nm(dfm_cell_mm.value);
    if (cell_nm <= 0) cell_nm = 1;
}

layout::Nm DfmSpatialGrid::cell_of(double v) const {
    const layout::Nm nm = layout::nearest_nm(v);
    return nm >= 0 ? nm / cell_nm : -((-nm + cell_nm - 1) / cell_nm);
}

void DfmSpatialGrid::insert(std::size_t idx, const Box4& b) {
    const layout::Nm gx0 = cell_of(b.x0);
    const layout::Nm gx1 = cell_of(b.x1);
    const layout::Nm gy0 = cell_of(b.y0);
    const layout::Nm gy1 = cell_of(b.y1);
    for (layout::Nm gx = gx0; gx <= gx1; ++gx)
        for (layout::Nm gy = gy0; gy <= gy1; ++gy)
            buckets[{gx, gy}].push_back(idx);
    if (stamp.size() <= idx) stamp.resize(idx + 1, 0);
}

void DfmSpatialGrid::query(const Box4& b, std::vector<std::size_t>& out) {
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

std::string footprint_ref(const SexprList& fl) {
    for (const Sexpr& sub : fl) {
        const SexprList* sl = list(sub);
        if (!sl || sl->size() <= 2) continue;
        if ((tag(sub, "property") && try_str((*sl)[1]) == "Reference") ||
            (tag(sub, "fp_text") && try_str((*sl)[1]) == "reference")) {
            return try_str((*sl)[2]);
        }
    }
    return "?";
}

bool is_ground_net(const std::string& name) {
    if (name.empty()) return false;
    const std::string up = net_base_upper(name);
    return up == pcb_ground_plane_net || up == "AGND" || up == "DGND" ||
           up == "PGND" || up == "CHASSIS_GND" || starts(up, "GND_") || ends(up, "_GND");
}

bool is_power_net(const std::string& name) {
    if (name.empty() || is_ground_net(name)) return false;
    const std::string up = net_base_upper(name);
    if (up.empty()) return false;
    if (up.front() == '+') return true;
    return up == "VBUS" || ends(up, "_VBUS") || up == "VBAT" || up == "VIN" ||
           starts(up, "VCC") || starts(up, "VDD") || starts(up, "PWR");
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

bool is_copper_layer_name(const std::string& name) {
    return name == "F.Cu" || name == "B.Cu" || (starts(name, "In") && ends(name, ".Cu"));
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

double point_segment_dist(double px, double py, double ax, double ay, double bx, double by, double eps) {
    const double dx = bx - ax;
    const double dy = by - ay;
    const double len2 = dx * dx + dy * dy;
    if (len2 <= eps * eps) return std::hypot(px - ax, py - ay);
    const double t = std::clamp(((px - ax) * dx + (py - ay) * dy) / len2, 0.0, 1.0);
    return std::hypot(px - (ax + t * dx), py - (ay + t * dy));
}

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

}
