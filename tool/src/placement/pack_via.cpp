#include "pack_split_internal.hpp"

namespace schgen {
namespace {

std::pair<bool, std::string> via_reject(bool want_audit, std::string msg) {
    if (!want_audit) {
        return {false, {}};
    }
    return {false, std::move(msg)};
}

std::pair<bool, std::string> via_cu_layer_clear(
    double u, double v, double rv, double rh, const char* layer_name,
    const std::vector<pack_split_detail::CuBox>& boxes,
    const ViaClear& clear, bool want_audit) {
    for (const auto& bx : boxes) {
        const Box4 box{std::get<0>(bx), std::get<1>(bx), std::get<2>(bx),
                       std::get<3>(bx)};
        const double d = point_box_dist(u, v, box);
        const double need = rv + std::get<4>(bx) + clear.margin;
        if (d < need) {
            return via_reject(
                want_audit,
                std::string(layer_name) + " " + std::get<5>(bx) + " annulus "
                    + pack_split_detail::fmt4(d) + " < "
                    + pack_split_detail::fmt4(need));
        }
        if (d < rh + clear.hole_foreign) {
            return via_reject(
                want_audit,
                std::string(layer_name) + " " + std::get<5>(bx) + " hole "
                    + pack_split_detail::fmt4(d));
        }
    }
    return {true, {}};
}

std::pair<bool, std::string> via_samenet_and_holes_clear(
    double u, double v, double rh,
    const std::vector<pack_split_detail::CuBox>& samenet,
    const std::vector<pack_split_detail::Hole>& holes,
    const ViaClear& clear, bool want_audit) {
    for (const auto& bx : samenet) {
        const Box4 box{std::get<0>(bx), std::get<1>(bx), std::get<2>(bx),
                       std::get<3>(bx)};
        const double d = point_box_dist(u, v, box);
        if (d < rh + clear.hole_samenet) {
            return via_reject(
                want_audit,
                "same-net " + std::get<5>(bx) + " drill "
                    + pack_split_detail::fmt4(d) + " < "
                    + pack_split_detail::fmt4(rh + clear.hole_samenet)
                    + " (via-in-pad DFM)");
        }
    }
    for (const auto& hole : holes) {
        const double du = u - std::get<0>(hole);
        const double dv = v - std::get<1>(hole);
        const double d = std::hypot(du, dv);
        if (d < std::get<2>(hole) + rh + clear.hole_hole) {
            return via_reject(
                want_audit,
                "hole-hole " + std::get<3>(hole) + " "
                    + pack_split_detail::fmt4(d));
        }
    }
    return {true, {}};
}

}

ViaBlockHit via_site_blocker(
    double vx, double vy, const ViaSiteSpec& spec,
    const std::vector<ViaObstacle>& obstacles,
    const std::vector<std::pair<double, double>>& chosen) {
    if (!(spec.origin_x + spec.edge <= vx
          && vx <= spec.origin_x + spec.board_w - spec.edge
          && spec.origin_y + spec.edge <= vy
          && vy <= spec.origin_y + spec.board_h - spec.edge)) {
        return ViaBlockHit{true, "edge", "", "", 0.0, 0.0};
    }
    const double vr = spec.via_size / 2.0;
    const double hr = spec.via_drill / 2.0;
    for (const ViaObstacle& o : obstacles) {
        const double dx = std::max(0.0, std::fabs(vx - o.cx) - o.hx);
        const double dy = std::max(0.0, std::fabs(vy - o.cy) - o.hy);
        const double gap = std::hypot(dx, dy);
        if (o.nname != "GND" && gap < vr + spec.via_clear) {
            return ViaBlockHit{true, "obs", o.label, o.nname, o.cx, o.cy};
        }
        if (o.nname == "GND" && gap < hr + spec.hole_samenet) {
            return ViaBlockHit{true, "obs", o.label, o.nname, o.cx, o.cy};
        }
        if (o.drill > 0.0
            && std::hypot(vx - o.cx, vy - o.cy)
                < hr + o.drill / 2.0 + spec.via_h2h) {
            return ViaBlockHit{true, "obs", o.label, o.nname, o.cx, o.cy};
        }
    }
    for (const auto& c : chosen) {
        if (std::hypot(vx - c.first, vy - c.second) < spec.via_spacing) {
            return ViaBlockHit{true, "thermal", "", "", c.first, c.second};
        }
    }
    return ViaBlockHit{};
}

std::vector<std::pair<double, double>> via_obstacle_axis_exits(
    double vx, double vy, const ViaSiteSpec& spec, const ViaObstacle& obstacle) {
    if (via_site_blocker(vx, vy, spec, {obstacle}, {}).kind != "obs") {
        return {};
    }
    const double clearance = obstacle.nname == "GND"
        ? spec.via_drill / 2 + spec.hole_samenet
        : spec.via_size / 2 + spec.via_clear;
    const double drill = obstacle.drill > 0
        ? spec.via_drill / 2 + obstacle.drill / 2 + spec.via_h2h
        : 0;
    const auto reach = [](double radius, double orthogonal) {
        return orthogonal >= radius
            ? 0.0
            : std::sqrt(std::max(0.0, (radius - orthogonal) * (radius + orthogonal)));
    };
    std::vector<std::pair<double, double>> result;
    for (bool horizontal : {true, false}) {
        const double along = horizontal ? vx : vy;
        const double across = horizontal ? vy : vx;
        const double centre = horizontal ? obstacle.cy : obstacle.cx;
        const double half_along = horizontal ? obstacle.hx : obstacle.hy;
        const double half_across = horizontal ? obstacle.hy : obstacle.hx;
        const double orthogonal = std::abs(across - centre);
        const double pad_gap = std::max(0.0, orthogonal - half_across);
        const double pad_reach = pad_gap >= clearance
            ? 0.0
            : half_along + reach(clearance, pad_gap);
        const double distance = std::max(pad_reach, reach(drill, orthogonal));
        for (double sign : {-1.0, 1.0}) {
            const double target = std::nextafter(
                along + sign * distance,
                sign * std::numeric_limits<double>::infinity());
            result.emplace_back(horizontal ? target : centre,
                                horizontal ? centre : target);
        }
    }
    return result;
}

ViaSelection select_via_sites(
    double x, double y, double rotation,
    const std::vector<std::pair<double, double>>& preferred, const Box4& pour,
    std::size_t requested, double lattice_pitch, bool allow_lattice,
    const ViaSiteSpec& rule, const std::vector<ViaObstacle>& obstacles,
    const std::vector<std::pair<double, double>>& occupied,
    QuantizationCounts* counts) {
    ViaSelection result;
    auto used = occupied;
    auto examine = [&](const auto& candidates, bool is_preferred) {
        for (const auto& local : candidates) {
            if (result.chosen.size() == requested) {
                break;
            }
            auto point = world_turned_point(x, y, local.first, local.second, rotation, 3);
            if (is_preferred) {
                ++result.preferred_examined;
            } else {
                ++result.lattice_examined;
            }
            auto hit = via_site_blocker(point.first, point.second, rule, obstacles, used);
            if (hit.blocked) {
                result.rejected.push_back({is_preferred, std::move(hit), point});
            } else {
                result.chosen.push_back(point);
                used.push_back(point);
                if (!is_preferred) {
                    ++result.lattice_chosen;
                }
            }
        }
    };
    examine(preferred, true);
    if (allow_lattice && result.chosen.size() < requested) {
        examine(fallback_via_sites(pour.x0, pour.y0, pour.x1, pour.y1,
                                   rule.via_size, lattice_pitch, counts),
                false);
    }
    return result;
}

std::vector<std::pair<double, double>> fallback_via_sites(
    double x0, double y0, double x1, double y1, double via_size,
    double pitch, QuantizationCounts* counts) {
    if (!std::isfinite(pitch) || pitch <= 0.0) {
        throw std::runtime_error("fallback_via_sites: pitch required");
    }
    const double m = via_size / 2.0;
    x0 += m;
    y0 += m;
    x1 -= m;
    y1 -= m;
    const int ni = fallback_axis_count((x1 - x0) / pitch, counts);
    const int nj = fallback_axis_count((y1 - y0) / pitch, counts);
    std::vector<std::tuple<double, double, double>> ranked;
    ranked.reserve(pack_search_detail::checked_product(
        static_cast<std::size_t>(std::max(0, ni)),
        static_cast<std::size_t>(std::max(0, nj)), ranked.max_size()));
    for (int i = 0; i < ni; ++i) {
        for (int j = 0; j < nj; ++j) {
            const double sx = fallback_coordinate_precision3dp(x0 + static_cast<double>(i) * pitch, counts);
            const double sy = fallback_coordinate_precision3dp(y0 + static_cast<double>(j) * pitch, counts);
            ranked.emplace_back(fallback_rank_precision4dp(std::hypot(sx, sy), counts), sy, sx);
        }
    }
    std::stable_sort(ranked.begin(), ranked.end());
    std::vector<std::pair<double, double>> out;
    out.reserve(ranked.size());
    for (const auto& row : ranked) {
        out.emplace_back(std::get<2>(row), std::get<1>(row));
    }
    return out;
}

std::pair<bool, std::string> via_feasible(
    double u, double v, double dia, double drill,
    const std::vector<pack_split_detail::CuBox>& front_cu,
    const std::vector<pack_split_detail::CuBox>& back_cu,
    const std::vector<pack_split_detail::CuBox>& samenet,
    const std::vector<pack_split_detail::Hole>& holes,
    const ViaClear& clear, bool want_audit) {
    const double rv = dia / 2.0;
    const double rh = drill / 2.0;
    const auto fhit = via_cu_layer_clear(u, v, rv, rh, "F.Cu", front_cu, clear, want_audit);
    if (!fhit.first) {
        return fhit;
    }
    const auto bhit = via_cu_layer_clear(u, v, rv, rh, "B.Cu", back_cu, clear, want_audit);
    if (!bhit.first) {
        return bhit;
    }
    return via_samenet_and_holes_clear(u, v, rh, samenet, holes, clear, want_audit);
}

int obstacle_bucket(double region_u0, double region_v0, double region_u1,
                    double region_v1, double box_u0, double box_v0,
                    double box_u1, double box_v1, bool same_ref, bool net_gnd,
                    bool side_top) {
    if (box_u1 < region_u0 || box_u0 > region_u1 || box_v1 < region_v0
        || box_v0 > region_v1) {
        return 0;
    }
    if (same_ref && net_gnd) {
        return 1;
    }
    if (side_top || same_ref) {
        return 2;
    }
    return 3;
}

std::tuple<double, double, double> obstacle_hole(double box_u0, double box_v0,
                                                 double box_u1, double box_v1) {
    return {(box_u0 + box_u1) / 2.0, (box_v0 + box_v1) / 2.0,
            std::max(box_u1 - box_u0, box_v1 - box_v0) / 2.0};
}

double net_clearance_rule(bool power) {
    return power ? 0.2 : 0.15;
}

bool via_in_escape_region(double bx, double by, const Box4& zone,
                          double margin) {
    return zone.x0 + margin <= bx && bx <= zone.x1 - margin
        && zone.y0 + margin <= by && by <= zone.y1 - margin;
}

bool coexistence_box_hit(double inst_x, double inst_y, double rot,
                         const Box4& box, double region_u, double region_v) {
    const Box4 uv = board_box_to_uv(inst_x, inst_y, rot, box);
    return uv.x1 >= -region_u && uv.x0 <= region_u
        && uv.y1 >= -region_v && uv.y0 <= region_v;
}

std::pair<double, double> coexistence_region(double span_u, double row_v,
                                             double half_h, double lane_handle,
                                             double margin) {
    return {span_u + margin, row_v + half_h + lane_handle + margin};
}

double construct_reach(double r_construct, double row_v) {
    return std::sqrt(std::max(r_construct * r_construct - row_v * row_v, 0.0));
}

Box4 obstacle_scan_region(const std::vector<double>& us, double margin) {
    if (us.empty()) {
        throw std::runtime_error("obstacle_scan_region: us required");
    }
    double min_u = us.front();
    double max_u = us.front();
    for (double u : us) {
        min_u = std::min(min_u, u);
        max_u = std::max(max_u, u);
    }
    return {min_u - margin, -margin, max_u + margin, margin};
}

std::pair<double, double> escape_lane_extents(double row_v, double half_h,
                                              double lane_handle) {
    const double pad_outer_tip = row_v + half_h;
    return {pad_outer_tip, pad_outer_tip + lane_handle};
}

}
