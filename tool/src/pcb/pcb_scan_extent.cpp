#include "pcb_scan_internal.hpp"

namespace schgen::pcb_scan_detail {

void append_fp_silk_gfx_boxes(const SexprList& fp, const FootprintPose& pose,
                              std::vector<Box4>& top, std::vector<Box4>* bot) {
    for (const Sexpr& child : fp) {
        if (!std::holds_alternative<SexprList>(child.v)) {
            continue;
        }
        const SexprList& lst = std::get<SexprList>(child.v);
        if (lst.empty()) {
            continue;
        }
        try {
            if (!is_gfx_geom(lst[0])) {
                continue;
            }
        } catch (const std::runtime_error&) {
            continue;
        }
        const std::string layer = child_layer_name(lst);
        const bool is_top = layer == "F.SilkS";
        const bool is_bot = bot != nullptr && layer == "B.SilkS";
        if (!is_top && !is_bot) {
            continue;
        }
        const auto pts_hw = silk_gfx_pts(child);
        const auto hit = silk_gfx_extent(pts_hw.first, pose.x, pose.y,
                                         pose.cos_a, pose.sin_a, pts_hw.second);
        if (!hit.has_value()) {
            continue;
        }
        (is_top ? top : *bot).push_back(*hit);
    }
}

}

namespace schgen {
namespace {

using namespace pcb_scan_detail;

template <typename EmitPt>
void append_circle_bounds(const SexprList& lst, EmitPt&& emit) {
    const SexprList* ctr = find_tagged_child(lst, "center");
    const SexprList* end = find_tagged_child(lst, "end");
    if (ctr == nullptr || end == nullptr || ctr->size() < 3 || end->size() < 3
        || !is_number((*ctr)[1]) || !is_number((*ctr)[2])
        || !is_number((*end)[1]) || !is_number((*end)[2])) {
        return;
    }
    const double cxf = std::get<double>((*ctr)[1].v);
    const double cyf = std::get<double>((*ctr)[2].v);
    const double dx = std::get<double>((*end)[1].v) - cxf;
    const double dy = std::get<double>((*end)[2].v) - cyf;
    const double radius = std::sqrt(dx * dx + dy * dy);
    emit(cxf - radius, cyf - radius);
    emit(cxf + radius, cyf + radius);
}

template <typename EmitPt>
void append_named_and_poly_pts(const SexprList& lst, EmitPt&& emit) {
    for (const char* tag : {"start", "mid", "end", "center"}) {
        const SexprList* p = find_tagged_child(lst, tag);
        if (p != nullptr && p->size() >= 3 && is_number((*p)[1])
            && is_number((*p)[2])) {
            emit(std::get<double>((*p)[1].v), std::get<double>((*p)[2].v));
        }
    }
    const SexprList* ptsn = find_tagged_child(lst, "pts");
    if (ptsn == nullptr) {
        return;
    }
    for (const Sexpr& xy : *ptsn) {
        if (!std::holds_alternative<SexprList>(xy.v)) {
            continue;
        }
        const SexprList& row = std::get<SexprList>(xy.v);
        if (row.size() >= 3 && is_sym(row[0], "xy") && is_number(row[1])
            && is_number(row[2])) {
            emit(std::get<double>(row[1].v), std::get<double>(row[2].v));
        }
    }
}

std::pair<long double, long double> arc_point(const SexprList& arc,
                                            const char* name) {
    const auto* p = find_tagged_child(arc, name);
    if (!p || p->size() < 3 || !is_number((*p)[1]) || !is_number((*p)[2])) {
        throw std::runtime_error("footprint_bbox: malformed three-point arc");
    }
    const double x = std::get<double>((*p)[1].v);
    const double y = std::get<double>((*p)[2].v);
    if (!std::isfinite(x) || !std::isfinite(y)) {
        throw std::runtime_error("footprint_bbox: nonfinite arc");
    }
    return {x, y};
}

void footprint_arc_extrema(const SexprList& arc, std::vector<double>& xs,
                           std::vector<double>& ys) {
    const auto s = arc_point(arc, "start");
    const auto m = arc_point(arc, "mid");
    const auto e = arc_point(arc, "end");
    const auto ux = m.first - s.first;
    const auto uy = m.second - s.second;
    const auto vx = e.first - s.first;
    const auto vy = e.second - s.second;
    const auto scale = std::max({std::abs(ux), std::abs(uy), std::abs(vx), std::abs(vy)});
    if (!std::isfinite(scale) || scale == 0) {
        throw std::runtime_error("footprint_bbox: degenerate arc");
    }
    const auto ax = ux / scale;
    const auto ay = uy / scale;
    const auto bx = vx / scale;
    const auto by = vy / scale;
    const auto cross = ax * by - ay * bx;
    if (cross == 0) {
        throw std::runtime_error("footprint_bbox: collinear arc");
    }
    const auto aa = ax * ax + ay * ay;
    const auto bb = bx * bx + by * by;
    const auto cx = (aa * by - bb * ay) / (2 * cross);
    const auto cy = (ax * bb - bx * aa) / (2 * cross);
    const auto radius = std::hypot(cx, cy);
    const auto tau = 2 * std::acos(-1.L);
    if (!std::isfinite(radius)) {
        throw std::runtime_error("footprint_bbox: unrepresentable arc radius");
    }
    const auto positive = [&](long double a) {
        a = std::fmod(a, tau);
        return a < 0 ? a + tau : a;
    };
    const auto start = std::atan2(-cy, -cx);
    const auto end = std::atan2(by - cy, bx - cx);
    const bool ccw = cross > 0;
    const auto sweep = positive(ccw ? end - start : start - end);
    for (int quadrant = 0; quadrant < 4; ++quadrant) {
        const auto angle = quadrant * tau / 4;
        if (positive(ccw ? angle - start : start - angle) > sweep) {
            continue;
        }
        const auto dx = quadrant == 0 ? radius : quadrant == 2 ? -radius : 0;
        const auto dy = quadrant == 1 ? radius : quadrant == 3 ? -radius : 0;
        const double x = static_cast<double>(s.first + (cx + dx) * scale);
        const double y = static_cast<double>(s.second + (cy + dy) * scale);
        if (!std::isfinite(x) || !std::isfinite(y)) {
            throw std::runtime_error("footprint_bbox: unrepresentable arc extent");
        }
        xs.push_back(x);
        ys.push_back(y);
    }
}

void primitive_points(const SexprList& node,
                      std::vector<std::pair<double, double>>& points) {
    if (node.size() >= 3 && is_sym(node[0], "xy") && is_number(node[1])
        && is_number(node[2])) {
        points.emplace_back(std::get<double>(node[1].v),
                            std::get<double>(node[2].v));
        return;
    }
    for (const Sexpr& child : node) {
        if (std::holds_alternative<SexprList>(child.v)) {
            primitive_points(std::get<SexprList>(child.v), points);
        }
    }
}

void collect_gfx_points(const SexprList& sub, FootprintExtent which,
                        std::vector<double>& xs, std::vector<double>& ys) {
    const std::string layer = child_layer_name(sub);
    if (layer.empty()) {
        return;
    }
    const bool court = layer.find("CrtYd") != std::string::npos;
    const bool fab = layer.find("Fab") != std::string::npos;
    const bool wanted = which == FootprintExtent::fab
        ? fab
        : court && (which == FootprintExtent::outline || which == FootprintExtent::court);
    if (!wanted) {
        return;
    }
    if (is_sym(sub[0], "fp_arc") && find_tagged_child(sub, "mid")) {
        footprint_arc_extrema(sub, xs, ys);
    }
    auto emit = [&](double x, double y) {
        xs.push_back(x);
        ys.push_back(y);
    };
    if (is_sym(sub[0], "fp_circle")) {
        append_circle_bounds(sub, emit);
    }
    append_named_and_poly_pts(sub, emit);
}

void collect_pad_points(const SexprList& sub, std::vector<double>& xs,
                        std::vector<double>& ys) {
    const SexprList* at = find_tagged_child(sub, "at");
    const SexprList* size = find_tagged_child(sub, "size");
    if (at == nullptr || size == nullptr || at->size() < 3
        || size->size() < 3 || !is_number((*at)[1])
        || !is_number((*at)[2]) || !is_number((*size)[1])
        || !is_number((*size)[2])) {
        return;
    }
    const double px = std::get<double>((*at)[1].v);
    const double py = std::get<double>((*at)[2].v);
    double deg = 0.0;
    if (at->size() > 3 && is_number((*at)[3])) {
        deg = std::get<double>((*at)[3].v);
    }
    const auto half = pad_half_extent(std::get<double>((*size)[1].v),
                                      std::get<double>((*size)[2].v), deg);
    xs.push_back(px - half.first);
    ys.push_back(py - half.second);
    xs.push_back(px + half.first);
    ys.push_back(py + half.second);
    const SexprList* primitives = find_tagged_child(sub, "primitives");
    if (primitives == nullptr) {
        return;
    }
    std::vector<std::pair<double, double>> points;
    primitive_points(*primitives, points);
    double reach = 0.0;
    for (const auto& [x, y] : points) {
        if (deg == 0.0) {
            xs.push_back(px + x);
            ys.push_back(py + y);
        }
        reach = std::max(reach, std::hypot(x, y));
    }
    if (deg != 0.0 && reach > 0.0) {
        xs.push_back(px - reach);
        ys.push_back(py - reach);
        xs.push_back(px + reach);
        ys.push_back(py + reach);
    }
}

void footprint_bbox_walk(const SexprList& node, std::vector<double>* xs,
                         std::vector<double>* ys, FootprintExtent which) {
    for (const Sexpr& child : node) {
        if (!std::holds_alternative<SexprList>(child.v)) {
            continue;
        }
        const SexprList& sub = std::get<SexprList>(child.v);
        if (sub.empty()) {
            continue;
        }
        const bool gfx = is_sym(sub[0], "fp_line") || is_sym(sub[0], "fp_rect")
            || is_sym(sub[0], "fp_poly") || is_sym(sub[0], "fp_circle")
            || is_sym(sub[0], "fp_arc");
        if (gfx) {
            collect_gfx_points(sub, which, *xs, *ys);
            continue;
        }
        if (is_sym(sub[0], "pad")) {
            if (which != FootprintExtent::court && which != FootprintExtent::fab) {
                collect_pad_points(sub, *xs, *ys);
            }
            continue;
        }
        footprint_bbox_walk(sub, xs, ys, which);
    }
}

}

std::pair<std::vector<std::pair<double, double>>, double> silk_gfx_pts(
    const Sexpr& node) {
    if (!std::holds_alternative<SexprList>(node.v)) {
        throw std::runtime_error("silk_gfx_pts: list required");
    }
    const SexprList& lst = std::get<SexprList>(node.v);
    if (lst.empty()) {
        throw std::runtime_error("silk_gfx_pts: empty node");
    }
    std::vector<std::pair<double, double>> pts;
    auto emit = [&](double x, double y) { pts.emplace_back(x, y); };
    if (py_str(lst[0]) == "fp_circle") {
        append_circle_bounds(lst, emit);
    } else {
        append_named_and_poly_pts(lst, emit);
    }
    double half_width = 0.06;
    const SexprList* stroke = find_tagged_child(lst, "stroke");
    if (stroke != nullptr) {
        const SexprList* width = find_tagged_child(*stroke, "width");
        if (width != nullptr && width->size() >= 2 && is_number((*width)[1])) {
            half_width = std::get<double>((*width)[1].v) / 2.0;
        }
    }
    return {std::move(pts), half_width};
}

std::pair<std::vector<Box4>, std::vector<Box4>> collect_fp_silk_gfx(
    const Sexpr& footprint) {
    std::vector<Box4> top;
    std::vector<Box4> bot;
    if (!std::holds_alternative<SexprList>(footprint.v)) {
        return {top, bot};
    }
    const SexprList& node = std::get<SexprList>(footprint.v);
    if (node.empty() || py_str(node[0]) != "footprint") {
        return {top, bot};
    }
    FootprintPose pose;
    if (!parse_footprint_pose(node, pose)) {
        return {top, bot};
    }
    append_fp_silk_gfx_boxes(node, pose, top, &bot);
    return {std::move(top), std::move(bot)};
}

std::optional<Box4> footprint_extent(const Sexpr& doc, FootprintExtent which,
                                     int decimals) {
    if (decimals < 0) {
        throw std::runtime_error("footprint_bbox: decimals required");
    }
    if (!std::holds_alternative<SexprList>(doc.v)) {
        throw std::runtime_error("footprint_bbox: list required");
    }
    std::vector<double> xs;
    std::vector<double> ys;
    if (which == FootprintExtent::body) {
        footprint_bbox_walk(std::get<SexprList>(doc.v), &xs, &ys,
                            FootprintExtent::fab);
        footprint_bbox_walk(std::get<SexprList>(doc.v), &xs, &ys,
                            xs.empty() ? FootprintExtent::outline
                                       : FootprintExtent::land);
    } else {
        footprint_bbox_walk(std::get<SexprList>(doc.v), &xs, &ys, which);
    }
    if (xs.empty()) {
        return std::nullopt;
    }
    const auto [xmin, xmax] = std::minmax_element(xs.begin(), xs.end());
    const auto [ymin, ymax] = std::minmax_element(ys.begin(), ys.end());
    return Box4{py_round(*xmin, decimals), py_round(*ymin, decimals),
                py_round(*xmax, decimals), py_round(*ymax, decimals)};
}

Box4 footprint_bbox(const Sexpr& doc, int decimals) {
    const auto box = footprint_extent(doc, FootprintExtent::outline, decimals);
    if (!box) {
        throw std::runtime_error("footprint_bbox: no measurable extent");
    }
    return *box;
}

}
