#include "pack_split_internal.hpp"

namespace schgen {
namespace {

int pos_mod(int value, int modulus) {
    int rem = value % modulus;
    if (rem < 0) {
        rem += modulus;
    }
    return rem;
}

std::string markup_visible(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '~' && i + 1 < text.size() && text[i + 1] == '{') {
            const std::size_t end = text.find('}', i + 2);
            if (end != std::string::npos) {
                out.append(text, i + 2, end - (i + 2));
                i = end;
                continue;
            }
        }
        out.push_back(text[i]);
    }
    return out;
}

}

double overlap_area(const Box4& a, const Box4& b) {
    const double dx = std::min(a.x1, b.x1) - std::max(a.x0, b.x0);
    const double dy = std::min(a.y1, b.y1) - std::max(a.y0, b.y0);
    if (dx > 0.0 && dy > 0.0) {
        return dx * dy;
    }
    return 0.0;
}

double point_box_dist(double x, double y, const Box4& box) {
    const double dx = std::max(std::max(box.x0 - x, x - box.x1), 0.0);
    const double dy = std::max(std::max(box.y0 - y, y - box.y1), 0.0);
    return std::hypot(dx, dy);
}

double seg_box_dist(double x1, double y1, double x2, double y2,
                    const Box4& box) {
    const double lo_x = std::min(x1, x2);
    const double hi_x = std::max(x1, x2);
    const double lo_y = std::min(y1, y2);
    const double hi_y = std::max(y1, y2);
    const double dx = std::max(std::max(box.x0 - hi_x, lo_x - box.x1), 0.0);
    const double dy = std::max(std::max(box.y0 - hi_y, lo_y - box.y1), 0.0);
    return std::hypot(dx, dy);
}

bool point_on_seg(double px, double py, double x0, double y0, double x1,
                  double y1, bool interior_only) {
    const double tol = board_decision_policy::pack::point_segment_tolerance_mm;
    const bool horizontal = std::fabs(y0 - y1) < tol;
    const bool vertical = std::fabs(x0 - x1) < tol;
    double lo = 0.0;
    double hi = 0.0;
    double coord = 0.0;
    if (horizontal) {
        if (std::fabs(py - y0) > tol) {
            return false;
        }
        lo = std::min(x0, x1);
        hi = std::max(x0, x1);
        coord = px;
    } else if (vertical) {
        if (std::fabs(px - x0) > tol) {
            return false;
        }
        lo = std::min(y0, y1);
        hi = std::max(y0, y1);
        coord = py;
    } else {
        return false;
    }
    if (interior_only) {
        return lo + tol < coord && coord < hi - tol;
    }
    return lo - tol <= coord && coord <= hi + tol;
}

bool segments_cross(double ax0, double ay0, double ax1, double ay1,
                    double bx0, double by0, double bx1, double by1) {
    if ((ax0 == bx0 && ay0 == by0) || (ax0 == bx1 && ay0 == by1)
        || (ax1 == bx0 && ay1 == by0) || (ax1 == bx1 && ay1 == by1)) {
        return false;
    }
    const auto cross = [](double ox, double oy, double ax, double ay,
                          double bx, double by) {
        return (ax - ox) * (by - oy) - (ay - oy) * (bx - ox);
    };
    const double d1 = cross(bx0, by0, bx1, by1, ax0, ay0);
    const double d2 = cross(bx0, by0, bx1, by1, ax1, ay1);
    const double d3 = cross(ax0, ay0, ax1, ay1, bx0, by0);
    const double d4 = cross(ax0, ay0, ax1, ay1, bx1, by1);
    const double tol = board_decision_policy::pack::segment_cross_tolerance_mm2;
    return (((d1 > tol && d2 < -tol) || (d1 < -tol && d2 > tol))
            && ((d3 > tol && d4 < -tol) || (d3 < -tol && d4 > tol)));
}

bool visual_hv_cross(double ax0, double ay0, double ax1, double ay1,
                     double bx0, double by0, double bx1, double by1) {
    const double tol = board_decision_policy::pack::visual_axis_tolerance_mm;
    const bool a_h = std::fabs(ay0 - ay1) < tol;
    const bool a_v = std::fabs(ax0 - ax1) < tol;
    const bool b_h = std::fabs(by0 - by1) < tol;
    const bool b_v = std::fabs(bx0 - bx1) < tol;
    double hx0 = 0.0;
    double hx1 = 0.0;
    double hy = 0.0;
    double vx = 0.0;
    double vy0 = 0.0;
    double vy1 = 0.0;
    if (a_h && b_v) {
        hx0 = ax0;
        hx1 = ax1;
        hy = ay0;
        vx = bx0;
        vy0 = by0;
        vy1 = by1;
    } else if (a_v && b_h) {
        hx0 = bx0;
        hx1 = bx1;
        hy = by0;
        vx = ax0;
        vy0 = ay0;
        vy1 = ay1;
    } else {
        return false;
    }
    if (hx0 > hx1) {
        std::swap(hx0, hx1);
    }
    if (vy0 > vy1) {
        std::swap(vy0, vy1);
    }
    return (hx0 + tol < vx && vx < hx1 - tol)
        && (vy0 + tol < hy && hy < vy1 - tol);
}

bool collinear_overlap(double ax0, double ay0, double ax1, double ay1,
                       double bx0, double by0, double bx1, double by1) {
    const double tol = board_decision_policy::pack::collinear_overlap_tolerance_mm;
    const bool a_h = std::fabs(ay0 - ay1) < tol;
    const bool b_h = std::fabs(by0 - by1) < tol;
    const bool a_v = std::fabs(ax0 - ax1) < tol;
    const bool b_v = std::fabs(bx0 - bx1) < tol;
    if (a_h && b_h && std::fabs(ay0 - by0) < tol) {
        return pack_split_detail::intervals_overlap_gt(ax0, ax1, bx0, bx1, tol);
    }
    if (a_v && b_v && std::fabs(ax0 - bx0) < tol) {
        return pack_split_detail::intervals_overlap_gt(ay0, ay1, by0, by1, tol);
    }
    return false;
}

std::optional<std::pair<double, double>> foreign_t_touch(
    double ax0, double ay0, double ax1, double ay1, double bx0, double by0,
    double bx1, double by1, bool same_net) {
    if (same_net) {
        return std::nullopt;
    }
    const double ends[4][2] = {{ax0, ay0}, {ax1, ay1}, {bx0, by0}, {bx1, by1}};
    const bool other_is_b[4] = {true, true, false, false};
    for (int i = 0; i < 4; ++i) {
        const double ox0 = other_is_b[i] ? bx0 : ax0;
        const double oy0 = other_is_b[i] ? by0 : ay0;
        const double ox1 = other_is_b[i] ? bx1 : ax1;
        const double oy1 = other_is_b[i] ? by1 : ay1;
        if (point_on_seg(ends[i][0], ends[i][1], ox0, oy0, ox1, oy1, false)) {
            return std::make_pair(ends[i][0], ends[i][1]);
        }
    }
    return std::nullopt;
}

std::optional<Box4> boxes_union(const std::vector<Box4>& boxes) {
    if (boxes.empty()) {
        return std::nullopt;
    }
    Box4 acc = boxes[0];
    for (std::size_t i = 1; i < boxes.size(); ++i) {
        acc.x0 = std::min(acc.x0, boxes[i].x0);
        acc.y0 = std::min(acc.y0, boxes[i].y0);
        acc.x1 = std::max(acc.x1, boxes[i].x1);
        acc.y1 = std::max(acc.y1, boxes[i].y1);
    }
    return acc;
}

bool any_boxes_overlap(const std::vector<Box4>& boxes, double halo) {
    for (std::size_t i = 0; i < boxes.size(); ++i) {
        for (std::size_t j = i + 1; j < boxes.size(); ++j) {
            if (boxes_overlap(boxes[i], boxes[j], halo)) {
                return true;
            }
        }
    }
    return false;
}

double overlap_1d(double a0, double a1, double b0, double b1) {
    return std::max(0.0, std::min(a1, b1) - std::max(a0, b0));
}

std::optional<std::pair<std::string, double>> same_edge_gap(
    const Box4& a, const Box4& b, double band_frac) {
    const double ox = overlap_1d(a.x0, a.x1, b.x0, b.x1);
    const double oy = overlap_1d(a.y0, a.y1, b.y0, b.y1);
    const double wx = std::min(a.x1 - a.x0, b.x1 - b.x0);
    const double hy = std::min(a.y1 - a.y0, b.y1 - b.y0);
    const bool same_x = wx > 0.0 && ox >= band_frac * wx;
    const bool same_y = hy > 0.0 && oy >= band_frac * hy;
    if (same_y && !same_x) {
        return std::make_pair(
            std::string{"x"},
            std::max(a.x0, b.x0) - std::min(a.x1, b.x1));
    }
    if (same_x && !same_y) {
        return std::make_pair(
            std::string{"y"},
            std::max(a.y0, b.y0) - std::min(a.y1, b.y1));
    }
    return std::nullopt;
}

Box4 grow_rect(const Box4& box, double margin) {
    return {box.x0 - margin, box.y0 - margin, box.x1 + margin,
            box.y1 + margin};
}

Box4 offset_rect(const Box4& box, double dx, double dy) {
    return {box.x0 + dx, box.y0 + dy, box.x1 + dx, box.y1 + dy};
}

bool rect_covers(const Box4& outer, const Box4& inner) {
    return outer.x0 <= inner.x0 && outer.y0 <= inner.y0
        && outer.x1 >= inner.x1 && outer.y1 >= inner.y1;
}

bool rects_intersect_open(const Box4& a, const Box4& b) {
    return a.x0 < b.x1 && a.x1 > b.x0 && a.y0 < b.y1 && a.y1 > b.y0;
}

bool point_in_rect(double x, double y, const Box4& box) {
    return box.x0 <= x && x <= box.x1 && box.y0 <= y && y <= box.y1;
}

std::pair<double, double> rect_center(const Box4& box) {
    return {(box.x0 + box.x1) / 2.0, (box.y0 + box.y1) / 2.0};
}

std::tuple<double, double, double, double> padded_xywh(
    double x, double y, double w, double h, double pad) {
    return {x - pad, y - pad, w + 2.0 * pad, h + 2.0 * pad};
}

std::tuple<double, double, double, double> box_to_xywh(const Box4& box) {
    return {box.x0, box.y0, box.x1 - box.x0, box.y1 - box.y0};
}

std::vector<std::pair<double, double>> rect_corners_ccw(const Box4& box) {
    return {{box.x0, box.y0}, {box.x1, box.y0}, {box.x1, box.y1},
            {box.x0, box.y1}};
}

double min_hypot_to_points(
    double u, double v,
    const std::vector<std::pair<double, double>>& pts) {
    if (pts.empty()) {
        throw std::runtime_error("min_hypot_to_points: pts required");
    }
    double best = std::hypot(pts.front().first - u, pts.front().second - v);
    for (const auto& pt : pts) {
        best = std::min(best, std::hypot(pt.first - u, pt.second - v));
    }
    return best;
}

bool within_reach(double ax, double ay, double bx, double by, double reach) {
    return std::hypot(ax - bx, ay - by) <= reach;
}

int count_within_reach(
    double cx, double cy,
    const std::vector<std::pair<double, double>>& pts, double radius) {
    int n = 0;
    for (const auto& pt : pts) {
        if (std::hypot(pt.first - cx, pt.second - cy) <= radius) {
            ++n;
        }
    }
    return n;
}

std::pair<double, double> nearest_manhattan(
    double px, double py, const std::vector<std::pair<double, double>>& pts) {
    if (pts.empty()) {
        throw std::runtime_error("nearest_manhattan: pts required");
    }
    std::size_t best = 0;
    double best_d = std::fabs(pts[0].first - px) + std::fabs(pts[0].second - py);
    for (std::size_t i = 1; i < pts.size(); ++i) {
        const double d =
            std::fabs(pts[i].first - px) + std::fabs(pts[i].second - py);
        if (d < best_d
            || (d == best_d
                && (pts[i].first < pts[best].first
                    || (pts[i].first == pts[best].first
                        && pts[i].second < pts[best].second)))) {
            best = i;
            best_d = d;
        }
    }
    return pts[best];
}

double hypot_xy(double ax, double ay, double bx, double by) {
    return std::hypot(ax - bx, ay - by);
}

std::pair<double, double> text_wh(const std::string& text, double size,
                                  double char_w, double line_h) {
    const std::string visible = markup_visible(text);
    const double n = static_cast<double>(std::max<std::size_t>(visible.size(), 1));
    return {n * char_w * size, line_h * size};
}

Box4 centered_box(const std::string& text, double cx, double cy, double size,
                  double char_w, double line_h, bool vertical) {
    auto wh = text_wh(text, size, char_w, line_h);
    double w = wh.first;
    double h = wh.second;
    if (vertical) {
        std::swap(w, h);
    }
    return Box4{cx - w / 2.0, cy - h / 2.0, cx + w / 2.0, cy + h / 2.0};
}

Box4 llabel_box(const std::string& text, double x, double y, int rotation,
                double size, double char_w, double line_h, double width_pad,
                double gap) {
    const auto wh = text_wh(text, size, char_w, line_h);
    const double w = wh.first + width_pad;
    const double h = wh.second;
    const int r = pos_mod(rotation, 360);
    if (r == 0) {
        return Box4{x, y - gap - h, x + w, y - gap};
    }
    if (r == 180) {
        return Box4{x - w, y - gap - h, x, y - gap};
    }
    throw std::runtime_error("llabel_box: unsupported local-label rotation");
}

Box4 glabel_box(const std::string& text, double x, double y, int rotation,
                double size, double char_w, double line_h, double pad_len,
                double glabel_h, double inset) {
    const auto wh = text_wh(text, size, char_w, line_h);
    const double length = wh.first + pad_len * size;
    const double half_h = glabel_h * size / 2.0;
    const int r = pos_mod(rotation, 360);
    if (r == 0) {
        return Box4{x + inset, y - half_h, x + length, y + half_h};
    }
    if (r == 180) {
        return Box4{x - length, y - half_h, x - inset, y + half_h};
    }
    if (r == 90) {
        return Box4{x - half_h, y - length, x + half_h, y - inset};
    }
    if (r == 270) {
        return Box4{x - half_h, y + inset, x + half_h, y + length};
    }
    throw std::runtime_error("glabel_box: unsupported label rotation");
}

std::optional<Box4> silk_gfx_extent(
    const std::vector<std::pair<double, double>>& pts, double fx, double fy,
    double ca, double sa, double hw) {
    if (pts.empty()) {
        return std::nullopt;
    }
    pack_split_detail::Bounds2D bounds;
    for (const auto& p : pts) {
        const auto pt = pack_split_detail::turn_point_cs(fx, fy, p.first, p.second, ca, sa);
        bounds.include(pt.first, pt.second);
    }
    return Box4{bounds.min_x - hw, bounds.min_y - hw, bounds.max_x + hw, bounds.max_y + hw};
}

}
