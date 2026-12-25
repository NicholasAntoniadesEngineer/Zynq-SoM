#include "pack_split_internal.hpp"

namespace schgen {

std::pair<double, double> uv_to_board(double cx, double cy, double u, double v,
                                      double rot) {
    const double turn = pack_split_detail::deg_to_rad(rot);
    return pack_split_detail::turn_point_cs(cx, cy, u, v, std::cos(turn), std::sin(turn));
}

std::pair<double, double> board_to_uv(double cx, double cy, double bx,
                                      double by, double rot) {
    const double turn = pack_split_detail::deg_to_rad(rot);
    const double cs = std::cos(turn);
    const double sn = std::sin(turn);
    const double qx = bx - cx;
    const double qy = by - cy;
    return {qx * cs - qy * sn, qx * sn + qy * cs};
}

Box4 corridor_local_from_uv(
    const std::vector<std::pair<double, double>>& pads, double r_construct,
    double v_margin) {
    if (pads.empty()) {
        throw std::runtime_error("corridor_local_from_uv: pads required");
    }
    pack_split_detail::Bounds2D bounds;
    for (const auto& p : pads) {
        bounds.include(p.first, p.second);
    }
    const double u_half = std::max(std::fabs(bounds.min_x), std::fabs(bounds.max_x)) + r_construct;
    const double v_half = std::max(std::fabs(bounds.min_y), std::fabs(bounds.max_y)) + v_margin;
    return Box4{-u_half, -v_half, u_half, v_half};
}

Box4 corridor_board_rect(const Box4& local, double cx, double cy, double rot,
                         QuantizationCounts* counts) {
    const Box4 b = pack_split_detail::transform_box_bounds(
        local, [cx, cy, rot](double u, double v) { return uv_to_board(cx, cy, u, v, rot); });
    return Box4{pack_corridor_bound_precision4dp(b.x0, counts),
                pack_corridor_bound_precision4dp(b.y0, counts),
                pack_corridor_bound_precision4dp(b.x1, counts),
                pack_corridor_bound_precision4dp(b.y1, counts)};
}

Box4 board_box_to_uv(double cx, double cy, double rot, const Box4& box) {
    return pack_split_detail::transform_box_bounds(
        box, [cx, cy, rot](double x, double y) { return board_to_uv(cx, cy, x, y, rot); });
}

std::pair<double, double> mirror_offset_x(double ox, double oy, const Box4& cb,
                                          double zone_w, QuantizationCounts* counts) {
    return {pack_mirror_offset_precision4dp(zone_w - ox - cb.x0 - cb.x1, counts), oy};
}

Box4 offset_turned_box(const Box4& bbox, double rot, double ox, double oy) {
    const Box4 turned = turn_box(bbox, rot);
    return Box4{ox + turned.x0, oy + turned.y0, ox + turned.x1,
                oy + turned.y1};
}

std::vector<Box4> offset_boxes(const std::vector<Box4>& boxes, double ox,
                               double oy) {
    std::vector<Box4> out;
    out.reserve(boxes.size());
    for (const auto& box : boxes) {
        out.push_back(offset_rect(box, ox, oy));
    }
    return out;
}

std::vector<std::tuple<std::string, double, double, double, double>>
offset_named_boxes(
    const std::vector<std::tuple<std::string, double, double, double, double>>&
        boxes,
    double dx, double dy) {
    std::vector<std::tuple<std::string, double, double, double, double>> out;
    out.reserve(boxes.size());
    for (const auto& row : boxes) {
        const auto b = offset_rect(
            {std::get<1>(row), std::get<2>(row), std::get<3>(row),
             std::get<4>(row)},
            dx, dy);
        out.emplace_back(std::get<0>(row), b.x0, b.y0, b.x1, b.y1);
    }
    return out;
}

std::vector<std::tuple<std::string, double, double>> rotate_offsets_90(
    const std::vector<std::tuple<std::string, double, double>>& offs,
    double zone_w, QuantizationCounts* counts) {
    std::vector<std::tuple<std::string, double, double>> out;
    out.reserve(offs.size());
    for (const auto& row : offs) {
        out.emplace_back(std::get<0>(row),
                         pack_rotated_offset_precision4dp(std::get<2>(row), counts),
                         pack_rotated_offset_precision4dp(zone_w - std::get<1>(row), counts));
    }
    return out;
}

std::pair<double, double> turn_origin_180(double ecx, double ecy, double ocx,
                                          double ocy, double nhx, double nhy,
                                          int digits, QuantizationCounts* counts) {
    return {pack_halfturn_origin_precision(2.0 * ecx - ocx - nhx, digits, counts),
            pack_halfturn_origin_precision(2.0 * ecy - ocy - nhy, digits, counts)};
}

std::pair<double, double> rotate_origin(double ecx, double ecy, double ocx,
                                        double ocy, double nhx, double nhy,
                                        double deg, int digits, QuantizationCounts* counts) {
    const double rad = pack_split_detail::deg_to_rad(deg);
    const double cs = std::cos(rad);
    const double sn = std::sin(rad);
    const double rx = ocx - ecx;
    const double ry = ocy - ecy;
    const double ncx = ecx + (rx * cs + ry * sn);
    const double ncy = ecy + (-rx * sn + ry * cs);
    return {pack_rotated_origin_precision(ncx - nhx, digits, counts),
            pack_rotated_origin_precision(ncy - nhy, digits, counts)};
}

std::pair<double, double> page_mid_local(const Box4& page, double origin_x,
                                         double origin_y) {
    const auto c = rect_center(page);
    return {c.first - origin_x, c.second - origin_y};
}

Box4 aabb_from_corners(double x0, double y0, double x1, double y1, int digits,
                       QuantizationCounts* counts) {
    return {pack_aabb_coordinate_precision(std::min(x0, x1), digits, counts),
            pack_aabb_coordinate_precision(std::min(y0, y1), digits, counts),
            pack_aabb_coordinate_precision(std::max(x0, x1), digits, counts),
            pack_aabb_coordinate_precision(std::max(y0, y1), digits, counts)};
}

std::pair<double, double> round_xy(double x, double y, int digits,
                                   QuantizationCounts* counts) {
    return {pack_xy_coordinate_precision(x, digits, counts),
            pack_xy_coordinate_precision(y, digits, counts)};
}

Box4 round_box(const Box4& box, int digits, QuantizationCounts* counts) {
    return {pack_box_coordinate_precision(box.x0, digits, counts),
            pack_box_coordinate_precision(box.y0, digits, counts),
            pack_box_coordinate_precision(box.x1, digits, counts),
            pack_box_coordinate_precision(box.y1, digits, counts)};
}

double svg_map(double value, double origin, double scale,
               QuantizationCounts* counts) {
    return pack_svg_map_precision1dp(origin + value * scale, counts);
}

std::vector<double> rounded_unique_sorted(const std::vector<double>& vs,
                                          int digits, QuantizationCounts* counts) {
    std::set<double> uniq;
    for (double v : vs) {
        uniq.insert(pack_unique_coordinate_precision(v, digits, counts));
    }
    return {uniq.begin(), uniq.end()};
}

std::vector<std::pair<double, double>> closed_rect_pts(const Box4& box,
                                                       int digits, QuantizationCounts* counts) {
    const auto corners = rect_corners_ccw(round_box(box, digits, counts));
    std::vector<std::pair<double, double>> out = corners;
    if (!out.empty()) {
        out.push_back(out.front());
    }
    return out;
}

std::pair<double, double> points_centroid(
    const std::vector<std::pair<double, double>>& pts) {
    if (pts.empty()) {
        throw std::runtime_error("points_centroid: pts required");
    }
    double sum_x = 0.0;
    double sum_y = 0.0;
    for (const auto& pt : pts) {
        sum_x += pt.first;
        sum_y += pt.second;
    }
    const double count = static_cast<double>(pts.size());
    return {sum_x / count, sum_y / count};
}

std::pair<double, double> rounded_centroid(
    const std::vector<std::pair<double, double>>& pts, int digits,
    QuantizationCounts* counts) {
    const auto center = points_centroid(pts);
    return {pack_centroid_coordinate_precision(center.first, digits, counts),
            pack_centroid_coordinate_precision(center.second, digits, counts)};
}

std::pair<double, double> boxes_center(const std::vector<Box4>& boxes) {
    if (boxes.empty()) {
        throw std::runtime_error("boxes_center: boxes required");
    }
    pack_split_detail::Bounds2D bounds;
    for (const auto& box : boxes) {
        bounds.include_box(box);
    }
    return bounds.center();
}

std::pair<double, double> aabb_center(
    const std::vector<std::pair<double, double>>& pts) {
    if (pts.empty()) {
        throw std::runtime_error("aabb_center: pts required");
    }
    pack_split_detail::Bounds2D bounds;
    for (const auto& pt : pts) {
        bounds.include(pt.first, pt.second);
    }
    return bounds.center();
}

std::pair<double, double> boxes_span_center(const std::vector<Box4>& boxes) {
    if (boxes.empty()) {
        throw std::runtime_error("boxes_span_center: boxes required");
    }
    double min_x0 = boxes[0].x0;
    double max_x1 = boxes[0].x1;
    double min_y0 = boxes[0].y0;
    double max_y1 = boxes[0].y1;
    for (const auto& box : boxes) {
        min_x0 = std::min(min_x0, box.x0);
        max_x1 = std::max(max_x1, box.x1);
        min_y0 = std::min(min_y0, box.y0);
        max_y1 = std::max(max_y1, box.y1);
    }
    return {(min_x0 + max_x1) / 2.0, (min_y0 + max_y1) / 2.0};
}

std::vector<std::pair<std::string, double>> long_axis_coords(
    const std::vector<std::tuple<std::string, double, double>>& centers) {
    if (centers.empty()) {
        throw std::runtime_error("long_axis_coords: centers required");
    }
    pack_split_detail::Bounds2D bounds;
    for (const auto& row : centers) {
        bounds.include(std::get<1>(row), std::get<2>(row));
    }
    const bool use_x = (bounds.max_x - bounds.min_x) >= (bounds.max_y - bounds.min_y);
    std::vector<std::pair<std::string, double>> out;
    out.reserve(centers.size());
    for (const auto& row : centers) {
        out.emplace_back(std::get<0>(row),
                         use_x ? std::get<1>(row) : std::get<2>(row));
    }
    return out;
}

bool pad_set_180_symmetric(const std::vector<std::pair<double, double>>& pts,
                           double tol) {
    if (pts.empty()) {
        return false;
    }
    const auto center = aabb_center(pts);
    std::vector<std::pair<double, double>> rest = pts;
    std::sort(rest.begin(), rest.end());
    for (const auto& pt : pts) {
        const double tx = 2.0 * center.first - pt.first;
        const double ty = 2.0 * center.second - pt.second;
        auto it = std::find_if(rest.begin(), rest.end(),
                               [&](const std::pair<double, double>& q) {
                                   return std::fabs(q.first - tx) <= tol
                                       && std::fabs(q.second - ty) <= tol;
                               });
        if (it == rest.end()) {
            return false;
        }
        rest.erase(it);
    }
    return true;
}

double facing_align_dot(double zone_x, double zone_y, double out_x,
                        double out_y, double face_x, double face_y) {
    return (out_x - zone_x) * face_x + (out_y - zone_y) * face_y;
}

std::vector<std::tuple<double, double, std::string>> named_box_center_sigs(
    const std::vector<std::tuple<std::string, double, double, double, double>>&
        boxes,
    int digits, QuantizationCounts* counts) {
    std::vector<std::tuple<double, double, std::string>> out;
    out.reserve(boxes.size());
    for (const auto& row : boxes) {
        out.emplace_back(
            pack_named_center_precision((std::get<1>(row) + std::get<3>(row)) / 2.0, digits, counts),
            pack_named_center_precision((std::get<2>(row) + std::get<4>(row)) / 2.0, digits, counts),
            std::get<0>(row));
    }
    std::sort(out.begin(), out.end());
    return out;
}

}
