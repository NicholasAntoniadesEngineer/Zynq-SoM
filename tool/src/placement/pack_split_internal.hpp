#pragma once

#include "schgen/pack_plain_precision.hpp"
#include "schgen/pack_geometry_precision.hpp"
#include "schgen/pack.hpp"
#include "schgen/pack_search_precision.hpp"
#include "schgen/pack_precision.hpp"
#include "schgen/pack_grid_precision.hpp"
#include "schgen/board_decision_policy.hpp"
#include "schgen/named_constant.hpp"
#include "schgen/quantize.hpp"
#include "schgen/turn.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <map>
#include <numeric>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

namespace schgen::pack_split_detail {

using CuBox = std::tuple<double, double, double, double, double, std::string>;
using Hole = std::tuple<double, double, double, std::string>;

struct Bounds2D {
    bool any = false;
    double min_x = 0.0;
    double min_y = 0.0;
    double max_x = 0.0;
    double max_y = 0.0;

    void include(double x, double y) {
        if (!any) {
            min_x = max_x = x;
            min_y = max_y = y;
            any = true;
            return;
        }
        min_x = std::min(min_x, x);
        min_y = std::min(min_y, y);
        max_x = std::max(max_x, x);
        max_y = std::max(max_y, y);
    }

    void include_box(const Box4& box) {
        include(box.x0, box.y0);
        include(box.x1, box.y1);
    }

    Box4 to_box() const {
        return Box4{min_x, min_y, max_x, max_y};
    }

    std::pair<double, double> center() const {
        return {(min_x + max_x) / 2.0, (min_y + max_y) / 2.0};
    }
};

template <typename Fn>
Box4 transform_box_bounds(const Box4& box, Fn&& fn) {
    Bounds2D bounds;
    const double xs[2] = {box.x0, box.x1};
    const double ys[2] = {box.y0, box.y1};
    for (double x : xs) {
        for (double y : ys) {
            const auto pt = fn(x, y);
            bounds.include(pt.first, pt.second);
        }
    }
    return bounds.to_box();
}

inline double deg_to_rad(double deg) {
    return deg * (M_PI / 180.0);
}

inline std::pair<double, double> turn_point_cs(double ox, double oy, double dx, double dy,
                                               double cs, double sn) {
    return {ox + dx * cs + dy * sn, oy - dx * sn + dy * cs};
}

inline bool intervals_overlap_gt(double a0, double a1, double b0, double b1, double tol) {
    if (a0 > a1) {
        std::swap(a0, a1);
    }
    if (b0 > b1) {
        std::swap(b0, b1);
    }
    return std::min(a1, b1) - std::max(a0, b0) > tol;
}

template <typename Row>
const Row* find_pin_tier(int pins, const std::vector<Row>& tiers) {
    for (const auto& row : tiers) {
        if (pins <= std::get<0>(row)) {
            return &row;
        }
    }
    return nullptr;
}

inline std::string fmt4(double value) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.4f", value);
    return buf;
}

}
