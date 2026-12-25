#include "legalize_split_internal.hpp"

namespace schgen {

PairAxis pair_axis(const Box4& a, const Box4& b) {
    const double gx = std::max(b.x0 - a.x1, a.x0 - b.x1);
    const double gy = std::max(b.y0 - a.y1, a.y0 - b.y1);
    const double nx = gx / std::max(1.0, ((a.x1 - a.x0) + (b.x1 - b.x0)) / 2.0);
    const double ny = gy / std::max(1.0, ((a.y1 - a.y0) + (b.y1 - b.y0)) / 2.0);
    if (nx >= ny) {
        return PairAxis{true, a.x0 <= b.x0};
    }
    return PairAxis{false, a.y0 <= b.y0};
}

double flow_budget(double board_w, double board_h,
                   const std::optional<Box4>& som_core) {
    const double area = std::max(board_w * board_h, 1.0);
    double som_diag = 0.0;
    if (som_core.has_value()) {
        const Box4& s = *som_core;
        som_diag = std::hypot(s.x1 - s.x0, s.y1 - s.y0);
    }
    return 0.35 * std::sqrt(area) + 1.0 * som_diag;
}

double bbox_gap(const Box4& a, const Box4& b) {
    const double dx = std::max(std::max(a.x0 - b.x1, b.x0 - a.x1), 0.0);
    const double dy = std::max(std::max(a.y0 - b.y1, b.y0 - a.y1), 0.0);
    return accurate_hypot2(dx, dy);
}

double rect_gap(const Box4& a, const Box4& b) {
    const double dx = std::max(std::max(b.x0 - a.x1, a.x0 - b.x1), 0.0);
    const double dy = std::max(std::max(b.y0 - a.y1, a.y0 - b.y1), 0.0);
    if (dx == 0.0 && dy == 0.0) {
        return 0.0;
    }
    if (dx == 0.0) {
        return dy;
    }
    if (dy == 0.0) {
        return dx;
    }
    return std::sqrt(dx * dx + dy * dy);
}

std::pair<double, double> facing_dot(double zone_x, double zone_y,
                                     double out_x, double out_y,
                                     double down_x, double down_y) {
    const double ox = out_x - zone_x;
    const double oy = out_y - zone_y;
    const double dx = down_x - zone_x;
    const double dy = down_y - zone_y;
    const double dot = ox * dx + oy * dy;
    const double mo = std::hypot(ox, oy);
    const double md = std::hypot(dx, dy);
    double angle = 180.0;
    if (mo > 1e-9 && md > 1e-9) {
        const double c = std::max(-1.0, std::min(1.0, dot / (mo * md)));
        angle = std::acos(c) * (180.0 / 3.141592653589793);
    }
    return {dot, angle};
}

std::optional<std::pair<double, double>> predicted_centroid(
    double pose_x, double pose_y, double origin_x, double origin_y,
    const std::vector<std::tuple<std::string, double, double>>& offsets,
    const std::vector<std::string>* refs, QuantizationCounts* counts) {
    std::unordered_set<std::string> allow;
    if (refs != nullptr) {
        allow.insert(refs->begin(), refs->end());
    }
    double xs = 0.0;
    double ys = 0.0;
    int n = 0;
    for (const auto& off : offsets) {
        const std::string& ref = std::get<0>(off);
        if (refs != nullptr && allow.find(ref) == allow.end()) {
            continue;
        }
        xs += legalize_position_precision4dp(origin_x + pose_x + std::get<1>(off), counts);
        ys += legalize_position_precision4dp(origin_y + pose_y + std::get<2>(off), counts);
        ++n;
    }
    if (n == 0) {
        return std::nullopt;
    }
    return std::make_pair(legalize_centroid_precision4dp(xs / static_cast<double>(n), counts),
                          legalize_centroid_precision4dp(ys / static_cast<double>(n), counts));
}

std::optional<Box4> predicted_bbox(
    double pose_x, double pose_y, double origin_x, double origin_y,
    const std::vector<std::tuple<std::string, double, double>>& offsets,
    const std::vector<std::tuple<std::string, double, double, double, double>>&
        pad_union, QuantizationCounts* counts) {
    std::unordered_map<std::string, std::pair<double, double>> off;
    off.reserve(offsets.size());
    for (const auto& row : offsets) {
        off[std::get<0>(row)] = {std::get<1>(row), std::get<2>(row)};
    }
    bool any = false;
    Box4 acc;
    for (const auto& pad : pad_union) {
        const auto it = off.find(std::get<0>(pad));
        if (it == off.end()) {
            throw std::runtime_error("predicted_bbox: pad ref missing offset");
        }
        const double dx = it->second.first;
        const double dy = it->second.second;
        const double px = legalize_position_precision4dp(origin_x + pose_x + dx, counts);
        const double py = legalize_position_precision4dp(origin_y + pose_y + dy, counts);
        const double x0 = px + (std::get<1>(pad) - dx);
        const double y0 = py + (std::get<2>(pad) - dy);
        const double x1 = px + (std::get<3>(pad) - dx);
        const double y1 = py + (std::get<4>(pad) - dy);
        if (!any) {
            acc = Box4{x0, y0, x1, y1};
            any = true;
        } else {
            acc.x0 = std::min(acc.x0, x0);
            acc.y0 = std::min(acc.y0, y0);
            acc.x1 = std::max(acc.x1, x1);
            acc.y1 = std::max(acc.y1, y1);
        }
    }
    if (!any) {
        return std::nullopt;
    }
    return Box4{legalize_bbox_precision4dp(acc.x0, counts), legalize_bbox_precision4dp(acc.y0, counts),
                legalize_bbox_precision4dp(acc.x1, counts), legalize_bbox_precision4dp(acc.y1, counts)};
}

std::optional<Box4> pad_union_hull(
    const std::vector<std::tuple<std::string, double, double, double, double>>&
        pad_union) {
    if (pad_union.empty()) {
        return std::nullopt;
    }
    double x0 = std::get<1>(pad_union[0]);
    double y0 = std::get<2>(pad_union[0]);
    double x1 = std::get<3>(pad_union[0]);
    double y1 = std::get<4>(pad_union[0]);
    for (std::size_t i = 1; i < pad_union.size(); ++i) {
        x0 = std::min(x0, std::get<1>(pad_union[i]));
        y0 = std::min(y0, std::get<2>(pad_union[i]));
        x1 = std::max(x1, std::get<3>(pad_union[i]));
        y1 = std::max(y1, std::get<4>(pad_union[i]));
    }
    return Box4{x0, y0, x1, y1};
}

std::pair<double, double> centroid_offset(
    const std::vector<std::tuple<std::string, double, double>>& offsets,
    double half_w, double half_h) {
    if (offsets.empty()) {
        return {half_w, half_h};
    }
    double xs = 0.0;
    double ys = 0.0;
    for (const auto& off : offsets) {
        xs += std::get<1>(off);
        ys += std::get<2>(off);
    }
    const double n = static_cast<double>(offsets.size());
    return {xs / n, ys / n};
}

bool rects_overlap_any(const std::vector<Box4>& probes,
                       const std::vector<Box4>& obstacles, double eps) {
    for (const Box4& probe : probes) {
        for (const Box4& obstacle : obstacles) {
            if (std::min(probe.x1, obstacle.x1) - std::max(probe.x0, obstacle.x0)
                    > eps
                && std::min(probe.y1, obstacle.y1)
                           - std::max(probe.y0, obstacle.y0)
                       > eps) {
                return true;
            }
        }
    }
    return false;
}

std::vector<std::pair<int, int>> mst_manhattan(
    const std::vector<std::pair<double, double>>& pts) {
    const int n = static_cast<int>(pts.size());
    if (n < 2) {
        return {};
    }
    std::vector<char> in_tree(static_cast<std::size_t>(n), 0);
    in_tree[0] = 1;
    std::vector<double> best_d(static_cast<std::size_t>(n));
    std::vector<int> best_u(static_cast<std::size_t>(n), 0);
    for (int i = 0; i < n; ++i) {
        best_d[static_cast<std::size_t>(i)] =
            std::fabs(pts[static_cast<std::size_t>(i)].first - pts[0].first)
            + std::fabs(pts[static_cast<std::size_t>(i)].second - pts[0].second);
    }
    std::vector<std::pair<int, int>> edges;
    edges.reserve(static_cast<std::size_t>(n - 1));
    for (int step = 0; step < n - 1; ++step) {
        int u = -1;
        double ud = 0.0;
        bool have = false;
        for (int i = 0; i < n; ++i) {
            if (in_tree[static_cast<std::size_t>(i)]) {
                continue;
            }
            if (!have || best_d[static_cast<std::size_t>(i)] < ud) {
                ud = best_d[static_cast<std::size_t>(i)];
                u = i;
                have = true;
            }
        }
        if (u < 0) {
            break;
        }
        in_tree[static_cast<std::size_t>(u)] = 1;
        edges.emplace_back(best_u[static_cast<std::size_t>(u)], u);
        for (int i = 0; i < n; ++i) {
            if (in_tree[static_cast<std::size_t>(i)]) {
                continue;
            }
            const double d =
                std::fabs(pts[static_cast<std::size_t>(i)].first
                          - pts[static_cast<std::size_t>(u)].first)
                + std::fabs(pts[static_cast<std::size_t>(i)].second
                            - pts[static_cast<std::size_t>(u)].second);
            if (d < best_d[static_cast<std::size_t>(i)]) {
                best_d[static_cast<std::size_t>(i)] = d;
                best_u[static_cast<std::size_t>(i)] = u;
            }
        }
    }
    return edges;
}

double cross_net_cost(
    const std::vector<std::tuple<double, double, int, int>>& pts,
    double via_mm, const std::vector<std::uint8_t>& sheet_is_bot) {
    std::vector<std::pair<double, double>> xy;
    xy.reserve(pts.size());
    for (const auto& p : pts) {
        xy.emplace_back(std::get<0>(p), std::get<1>(p));
    }
    const auto edges = mst_manhattan(xy);
    bool have_bot = false;
    for (std::uint8_t flag : sheet_is_bot) {
        if (flag != 0) {
            have_bot = true;
            break;
        }
    }
    double cross = 0.0;
    for (const auto& e : edges) {
        const auto& a = pts[static_cast<std::size_t>(e.first)];
        const auto& b = pts[static_cast<std::size_t>(e.second)];
        if (std::get<2>(a) == std::get<2>(b)) {
            continue;
        }
        const double dx = std::get<0>(a) - std::get<0>(b);
        const double dy = std::get<1>(a) - std::get<1>(b);
        cross += std::sqrt(dx * dx + dy * dy);
        const int sa = std::get<2>(a);
        const int sb = std::get<2>(b);
        const bool a_bot =
            sa >= 0 && sa < static_cast<int>(sheet_is_bot.size())
            && sheet_is_bot[static_cast<std::size_t>(sa)] != 0;
        const bool b_bot =
            sb >= 0 && sb < static_cast<int>(sheet_is_bot.size())
            && sheet_is_bot[static_cast<std::size_t>(sb)] != 0;
        if (via_mm != 0.0 && have_bot && (a_bot || b_bot)
            && std::get<3>(a) != std::get<3>(b)) {
            cross += via_mm;
        }
    }
    return cross;
}

std::optional<double> min_box_gap(const std::vector<Box4>& a,
                                  const std::vector<Box4>& b) {
    if (a.empty() || b.empty()) {
        return std::nullopt;
    }
    double best = bbox_gap(a[0], b[0]);
    for (const Box4& aa : a) {
        for (const Box4& bb : b) {
            best = std::min(best, bbox_gap(aa, bb));
        }
    }
    return best;
}

bool gap_over_limit(std::optional<double> dist, double lim) {
    return !dist.has_value() || *dist > lim;
}

bool gap_under_limit(std::optional<double> dist, double lim) {
    return dist.has_value() && *dist < lim;
}

std::optional<double> min_present(std::optional<double> a,
                                  std::optional<double> b) {
    if (!a.has_value()) {
        return b;
    }
    if (!b.has_value()) {
        return a;
    }
    return std::min(*a, *b);
}

std::optional<std::pair<std::string, double>> nearest_named(
    const std::vector<std::pair<std::string, double>>& rows) {
    if (rows.empty()) {
        return std::nullopt;
    }
    auto best = rows[0];
    for (const auto& row : rows) {
        if (row.second < best.second) {
            best = row;
        }
    }
    return best;
}

std::pair<double, double> interior_dims(double area, double aspect,
                                        double min_mm, double max_mm) {
    if (aspect <= 0.0) {
        throw std::runtime_error("interior_dims: aspect required");
    }
    if (min_mm <= 0.0 || max_mm <= 0.0) {
        throw std::runtime_error("interior_dims: min_mm and max_mm required");
    }
    const double raw = std::sqrt(area / aspect);
    const double h = placeholder_zone_half_mm(
        std::min(max_mm, std::max(min_mm, raw)));
    const double w = placeholder_zone_half_mm(std::max(min_mm, area / h));
    return {w, h};
}

std::tuple<double, double, double, double, double, double> derive_outline_wh(
    double som_w, double som_h, double halo, double edge_band, double perim,
    double pack_eff, double comp_area) {
    if (pack_eff <= 0.0) {
        throw std::runtime_error("derive_outline_wh: pack_eff required");
    }
    const double core_w = som_w + 2.0 * halo;
    const double core_h = som_h + 2.0 * halo;
    const double banded_w = core_w + 2.0 * edge_band;
    const double banded_h = core_h + 2.0 * edge_band;
    const double som_keepout = core_w * core_h;
    const double need_area = comp_area / pack_eff + som_keepout;
    const double aspect = banded_w / banded_h;
    const double area_w = std::sqrt(need_area * aspect);
    const double area_h = std::sqrt(need_area / aspect);
    const double w = outline_snap_up(std::max(banded_w, area_w) + 2.0 * perim);
    const double h = outline_snap_up(std::max(banded_h, area_h) + 2.0 * perim);
    return {w, h, banded_w, banded_h, area_w, area_h};
}

}
