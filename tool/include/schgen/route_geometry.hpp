#pragma once

#include "schgen/layout_geometry.hpp"

#include <algorithm>
#include <array>
#include <cstdint>

namespace schgen::route {

using layout::Box;
using layout::Nm;
using layout::Point;

inline constexpr std::size_t core_limit = 4;

struct Shape {
    std::array<Point, core_limit> core{};
    std::uint8_t count = 0;
    Nm radius = 0;
    Box bound() const {
        if (count == 1) return {core[0].x - radius, core[0].y - radius, core[0].x + radius, core[0].y + radius};
        if (count == 2) {
            return {std::min(core[0].x, core[1].x) - radius, std::min(core[0].y, core[1].y) - radius,
                    std::max(core[0].x, core[1].x) + radius, std::max(core[0].y, core[1].y) + radius};
        }
        Box box{core[0].x, core[0].y, core[0].x, core[0].y};
        for (std::size_t index = 1; index < count; ++index) {
            box.x0 = std::min(box.x0, core[index].x);
            box.y0 = std::min(box.y0, core[index].y);
            box.x1 = std::max(box.x1, core[index].x);
            box.y1 = std::max(box.y1, core[index].y);
        }
        return {box.x0 - radius, box.y0 - radius, box.x1 + radius, box.y1 + radius};
    }
};

Shape disc(Point centre, Nm radius);
Shape capsule(Point from, Point to, Nm half_width);
Shape rectangle(Box box);

bool closer(const Shape& first, const Shape& second, Nm reach);
bool apart(const Shape& first, const Shape& second, Nm need);
bool touching(const Shape& first, const Shape& second);
bool contains_disc(const Shape& outer, Point centre, Nm radius);
bool within(const Shape& shape, Box box, Nm margin);
double length_of(Point from, Point to);

}
