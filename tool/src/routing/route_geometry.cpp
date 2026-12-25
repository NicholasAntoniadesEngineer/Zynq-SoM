#include "schgen/route_geometry.hpp"

#include <algorithm>
#include <cmath>

namespace schgen::route {
namespace {

using Wide = __int128;

constexpr std::uint64_t fast_coord_bias = std::uint64_t{1} << 30;
constexpr std::uint64_t fast_coord_mask = ~((std::uint64_t{1} << 31) - 1);
constexpr double filter_rel_margin = 1e-11;

std::uint64_t biased_coord(Nm value) { return static_cast<std::uint64_t>(value) + fast_coord_bias; }

bool coords_fit(Point a, Point b, Point c) {
    return ((biased_coord(a.x) | biased_coord(a.y) | biased_coord(b.x) | biased_coord(b.y) | biased_coord(c.x) |
             biased_coord(c.y)) &
            fast_coord_mask) == 0;
}

bool coords_fit(Point a, Point b, Point c, Nm reach) {
    return ((biased_coord(a.x) | biased_coord(a.y) | biased_coord(b.x) | biased_coord(b.y) | biased_coord(c.x) |
             biased_coord(c.y) | static_cast<std::uint64_t>(reach)) &
            fast_coord_mask) == 0;
}

Wide cross_wide(Point origin, Point a, Point b) {
    return (static_cast<Wide>(a.x) - static_cast<Wide>(origin.x)) *
               (static_cast<Wide>(b.y) - static_cast<Wide>(origin.y)) -
           (static_cast<Wide>(a.y) - static_cast<Wide>(origin.y)) *
               (static_cast<Wide>(b.x) - static_cast<Wide>(origin.x));
}

Wide dot_wide(Point origin, Point a, Point b) {
    return (static_cast<Wide>(a.x) - static_cast<Wide>(origin.x)) *
               (static_cast<Wide>(b.x) - static_cast<Wide>(origin.x)) +
           (static_cast<Wide>(a.y) - static_cast<Wide>(origin.y)) *
               (static_cast<Wide>(b.y) - static_cast<Wide>(origin.y));
}

int cross_sign(Point origin, Point a, Point b) {
    if (coords_fit(origin, a, b)) {
        const Nm v = (a.x - origin.x) * (b.y - origin.y) - (a.y - origin.y) * (b.x - origin.x);
        return v > 0 ? 1 : v < 0 ? -1 : 0;
    }
    const Wide v = cross_wide(origin, a, b);
    return v > 0 ? 1 : v < 0 ? -1 : 0;
}

bool sq_less(Nm off, Nm limit, Nm span) {
    const double doff = static_cast<double>(off);
    const double lhs = doff * doff;
    const double rhs = static_cast<double>(limit) * static_cast<double>(span);
    const double err = filter_rel_margin * (lhs + rhs) + 1.0;
    if (lhs + err < rhs) return true;
    if (lhs > rhs + err) return false;
    return static_cast<Wide>(off) * static_cast<Wide>(off) < static_cast<Wide>(limit) * static_cast<Wide>(span);
}

bool sq_leq(Nm off, Nm limit, Nm span) {
    const double doff = static_cast<double>(off);
    const double lhs = doff * doff;
    const double rhs = static_cast<double>(limit) * static_cast<double>(span);
    const double err = filter_rel_margin * (lhs + rhs) + 1.0;
    if (lhs + err < rhs) return true;
    if (lhs > rhs + err) return false;
    return static_cast<Wide>(off) * static_cast<Wide>(off) <= static_cast<Wide>(limit) * static_cast<Wide>(span);
}

bool between(Point a, Point b, Point p) {
    return std::min(a.x, b.x) <= p.x && p.x <= std::max(a.x, b.x) && std::min(a.y, b.y) <= p.y &&
           p.y <= std::max(a.y, b.y);
}

bool crossing(Point a, Point b, Point c, Point d) {
    if (std::max(a.x, b.x) < std::min(c.x, d.x) || std::max(c.x, d.x) < std::min(a.x, b.x) ||
        std::max(a.y, b.y) < std::min(c.y, d.y) || std::max(c.y, d.y) < std::min(a.y, b.y))
        return false;
    const int first = cross_sign(a, b, c), second = cross_sign(a, b, d);
    if (first == second && first != 0) return false;
    const int third = cross_sign(c, d, a), fourth = cross_sign(c, d, b);
    if (third == fourth && third != 0) return false;
    if (first != second && third != fourth) return true;
    if (first == 0 && between(a, b, c)) return true;
    if (second == 0 && between(a, b, d)) return true;
    if (third == 0 && between(c, d, a)) return true;
    return fourth == 0 && between(c, d, b);
}

bool point_closer_exact(Point p, Point a, Point b, Nm reach) {
    const Wide limit = static_cast<Wide>(reach) * static_cast<Wide>(reach);
    const Wide along = dot_wide(a, p, b), span = dot_wide(a, b, b);
    if (span == 0 || along <= 0) return dot_wide(p, a, a) < limit;
    if (along >= span) return dot_wide(p, b, b) < limit;
    const Wide off = cross_wide(a, b, p);
    return off * off < limit * span;
}

bool point_within_exact(Point p, Point a, Point b, Nm reach) {
    const Wide limit = static_cast<Wide>(reach) * static_cast<Wide>(reach);
    const Wide along = dot_wide(a, p, b), span = dot_wide(a, b, b);
    if (span == 0 || along <= 0) return dot_wide(p, a, a) <= limit;
    if (along >= span) return dot_wide(p, b, b) <= limit;
    const Wide off = cross_wide(a, b, p);
    return off * off <= limit * span;
}

bool point_closer(Point p, Point a, Point b, Nm reach) {
    if (!coords_fit(p, a, b, reach)) return point_closer_exact(p, a, b, reach);
    if (a.y == b.y) {
        const Nm lo = std::min(a.x, b.x), hi = std::max(a.x, b.x);
        const Nm dy = p.y - a.y;
        if (p.x >= lo && p.x <= hi) return (dy < 0 ? -dy : dy) < reach;
        const Nm dx = p.x < lo ? lo - p.x : p.x - hi;
        return dx * dx + dy * dy < reach * reach;
    }
    if (a.x == b.x) {
        const Nm lo = std::min(a.y, b.y), hi = std::max(a.y, b.y);
        const Nm dx = p.x - a.x;
        if (p.y >= lo && p.y <= hi) return (dx < 0 ? -dx : dx) < reach;
        const Nm dy = p.y < lo ? lo - p.y : p.y - hi;
        return dx * dx + dy * dy < reach * reach;
    }
    const Nm bx = b.x - a.x, by = b.y - a.y;
    const Nm px = p.x - a.x, py = p.y - a.y;
    const Nm limit = reach * reach;
    const Nm along = px * bx + py * by;
    if (along <= 0) return px * px + py * py < limit;
    const Nm span = bx * bx + by * by;
    if (along >= span) {
        const Nm qx = p.x - b.x, qy = p.y - b.y;
        return qx * qx + qy * qy < limit;
    }
    const Nm off = bx * py - by * px;
    return sq_less(off, limit, span);
}

bool point_within(Point p, Point a, Point b, Nm reach) {
    if (reach < 0) return false;
    if (!coords_fit(p, a, b, reach)) return point_within_exact(p, a, b, reach);
    if (a.y == b.y) {
        const Nm lo = std::min(a.x, b.x), hi = std::max(a.x, b.x);
        const Nm dy = p.y - a.y;
        if (p.x >= lo && p.x <= hi) return (dy < 0 ? -dy : dy) <= reach;
        const Nm dx = p.x < lo ? lo - p.x : p.x - hi;
        return dx * dx + dy * dy <= reach * reach;
    }
    if (a.x == b.x) {
        const Nm lo = std::min(a.y, b.y), hi = std::max(a.y, b.y);
        const Nm dx = p.x - a.x;
        if (p.y >= lo && p.y <= hi) return (dx < 0 ? -dx : dx) <= reach;
        const Nm dy = p.y < lo ? lo - p.y : p.y - hi;
        return dx * dx + dy * dy <= reach * reach;
    }
    const Nm bx = b.x - a.x, by = b.y - a.y;
    const Nm px = p.x - a.x, py = p.y - a.y;
    const Nm limit = reach * reach;
    const Nm along = px * bx + py * by;
    if (along <= 0) return px * px + py * py <= limit;
    const Nm span = bx * bx + by * by;
    if (along >= span) {
        const Nm qx = p.x - b.x, qy = p.y - b.y;
        return qx * qx + qy * qy <= limit;
    }
    const Nm off = bx * py - by * px;
    return sq_leq(off, limit, span);
}

bool point_edge_near(Point p, Point a, Point b, Nm reach) {
    return std::min(a.x, b.x) - p.x < reach && p.x - std::max(a.x, b.x) < reach &&
           std::min(a.y, b.y) - p.y < reach && p.y - std::max(a.y, b.y) < reach;
}

bool inside(const Shape& shape, Point p) {
    if (shape.count < 3) return false;
    int turn = 0;
    for (std::size_t index = 0; index < shape.count; ++index) {
        const int side = cross_sign(shape.core[index], shape.core[(index + 1) % shape.count], p);
        if (side == 0) continue;
        if (turn != 0 && side != turn) return false;
        turn = side;
    }
    return true;
}

std::size_t edges(const Shape& shape) { return shape.count <= 2 ? 1 : shape.count; }

std::pair<Point, Point> edge(const Shape& shape, std::size_t index) {
    if (shape.count == 1) return {shape.core[0], shape.core[0]};
    return {shape.core[index], shape.core[(index + 1) % shape.count]};
}

bool closer_capsules(Point p, Point q, Point r, Point s, Nm reach) {
    const Nm low_x = std::min(p.x, q.x), high_x = std::max(p.x, q.x);
    const Nm low_y = std::min(p.y, q.y), high_y = std::max(p.y, q.y);
    const Nm left = std::min(r.x, s.x), right = std::max(r.x, s.x);
    const Nm top = std::min(r.y, s.y), bottom = std::max(r.y, s.y);
    if (left - high_x >= reach || low_x - right >= reach || top - high_y >= reach || low_y - bottom >= reach)
        return false;
    if (left <= high_x && low_x <= right && top <= high_y && low_y <= bottom && crossing(p, q, r, s)) return true;
    if (left - p.x < reach && p.x - right < reach && top - p.y < reach && p.y - bottom < reach &&
        point_closer(p, r, s, reach))
        return true;
    if (left - q.x < reach && q.x - right < reach && top - q.y < reach && q.y - bottom < reach &&
        point_closer(q, r, s, reach))
        return true;
    if (low_x - r.x < reach && r.x - high_x < reach && low_y - r.y < reach && r.y - high_y < reach &&
        point_closer(r, p, q, reach))
        return true;
    return low_x - s.x < reach && s.x - high_x < reach && low_y - s.y < reach && s.y - high_y < reach &&
           point_closer(s, p, q, reach);
}

bool closer_polygons(const Shape& first, const Shape& second, Nm reach) {
    Nm low_x = first.core[0].x, high_x = low_x, low_y = first.core[0].y, high_y = low_y;
    for (std::size_t point = 1; point < first.count; ++point) {
        low_x = std::min(low_x, first.core[point].x);
        high_x = std::max(high_x, first.core[point].x);
        low_y = std::min(low_y, first.core[point].y);
        high_y = std::max(high_y, first.core[point].y);
    }
    Nm left = second.core[0].x, right = left, top = second.core[0].y, bottom = top;
    for (std::size_t point = 1; point < second.count; ++point) {
        left = std::min(left, second.core[point].x);
        right = std::max(right, second.core[point].x);
        top = std::min(top, second.core[point].y);
        bottom = std::max(bottom, second.core[point].y);
    }
    if (left - high_x >= reach || low_x - right >= reach || top - high_y >= reach || low_y - bottom >= reach)
        return false;
    if (left <= high_x && low_x <= right && top <= high_y && low_y <= bottom) {
        for (std::size_t a = 0; a < edges(first); ++a)
            for (std::size_t b = 0; b < edges(second); ++b) {
                const auto [p, q] = edge(first, a);
                const auto [r, s] = edge(second, b);
                if (crossing(p, q, r, s)) return true;
            }
        if (inside(first, second.core[0]) || inside(second, first.core[0])) return true;
    }
    for (std::size_t point = 0; point < first.count; ++point) {
        const Point pt = first.core[point];
        if (left - pt.x >= reach || pt.x - right >= reach || top - pt.y >= reach || pt.y - bottom >= reach) continue;
        for (std::size_t b = 0; b < edges(second); ++b) {
            const auto [r, s] = edge(second, b);
            if (point_edge_near(pt, r, s, reach) && point_closer(pt, r, s, reach)) return true;
        }
    }
    for (std::size_t point = 0; point < second.count; ++point) {
        const Point pt = second.core[point];
        if (low_x - pt.x >= reach || pt.x - high_x >= reach || low_y - pt.y >= reach || pt.y - high_y >= reach)
            continue;
        for (std::size_t a = 0; a < edges(first); ++a) {
            const auto [p, q] = edge(first, a);
            if (point_edge_near(pt, p, q, reach) && point_closer(pt, p, q, reach)) return true;
        }
    }
    return false;
}

bool contains_disc_polygon(const Shape& outer, Point centre, Nm radius) {
    if (radius <= outer.radius) {
        if (inside(outer, centre)) return true;
        const Nm rem = outer.radius - radius;
        for (std::size_t index = 0; index < outer.count; ++index) {
            const auto [a, b] = edge(outer, index);
            if (point_within(centre, a, b, rem)) return true;
        }
        return false;
    }
    if (!inside(outer, centre)) return false;
    const Nm inset = radius - outer.radius;
    const Wide winset = static_cast<Wide>(inset);
    const Wide inset_sq_wide = winset * winset;
    for (std::size_t index = 0; index < outer.count; ++index) {
        const auto [a, b] = edge(outer, index);
        if (coords_fit(centre, a, b, inset)) {
            const Nm bx = b.x - a.x, by = b.y - a.y;
            const Nm span = bx * bx + by * by;
            const Nm inset_sq = inset * inset;
            if (span == 0) {
                const Nm dx = a.x - centre.x, dy = a.y - centre.y;
                if (dx * dx + dy * dy < inset_sq) return false;
            } else {
                const Nm off = bx * (centre.y - a.y) - by * (centre.x - a.x);
                if (sq_less(off, inset_sq, span)) return false;
            }
        } else {
            const Wide span = dot_wide(a, b, b);
            if (span == 0) {
                if (dot_wide(centre, a, a) < inset_sq_wide) return false;
            } else {
                const Wide off = cross_wide(a, b, centre);
                if (off * off < inset_sq_wide * span) return false;
            }
        }
    }
    return true;
}

}

Shape disc(Point centre, Nm radius) {
    Shape shape;
    shape.core[0] = centre;
    shape.count = 1;
    shape.radius = radius;
    return shape;
}

Shape capsule(Point from, Point to, Nm half_width) {
    if (from == to) return disc(from, half_width);
    Shape shape;
    shape.core[0] = from;
    shape.core[1] = to;
    shape.count = 2;
    shape.radius = half_width;
    return shape;
}

Shape rectangle(Box box) {
    Shape shape;
    shape.core = {Point{box.x0, box.y0}, Point{box.x1, box.y0}, Point{box.x1, box.y1}, Point{box.x0, box.y1}};
    shape.count = core_limit;
    return shape;
}

bool closer(const Shape& first, const Shape& second, Nm reach) {
    if (reach <= 0) return false;
    if (first.count == 1 && second.count == 1) {
        const Point p = first.core[0], q = second.core[0];
        if (q.x - p.x >= reach || p.x - q.x >= reach || q.y - p.y >= reach || p.y - q.y >= reach) return false;
        if ((static_cast<std::uint64_t>(reach) & (~((std::uint64_t{1} << 30) - 1))) == 0) {
            const Nm dx = q.x - p.x, dy = q.y - p.y;
            return dx * dx + dy * dy < reach * reach;
        }
        const Wide dx = static_cast<Wide>(q.x) - static_cast<Wide>(p.x);
        const Wide dy = static_cast<Wide>(q.y) - static_cast<Wide>(p.y);
        const Wide lim = static_cast<Wide>(reach);
        return dx * dx + dy * dy < lim * lim;
    }
    if (first.count == 1 && second.count == 2) {
        const Point p = first.core[0], a = second.core[0], b = second.core[1];
        if (!point_edge_near(p, a, b, reach)) return false;
        return point_closer(p, a, b, reach);
    }
    if (first.count == 2 && second.count == 1) {
        const Point p = second.core[0], a = first.core[0], b = first.core[1];
        if (!point_edge_near(p, a, b, reach)) return false;
        return point_closer(p, a, b, reach);
    }
    if (first.count == 2 && second.count == 2)
        return closer_capsules(first.core[0], first.core[1], second.core[0], second.core[1], reach);
    return closer_polygons(first, second, reach);
}

bool apart(const Shape& first, const Shape& second, Nm need) {
    return !closer(first, second, need + first.radius + second.radius);
}

bool touching(const Shape& first, const Shape& second) {
    return closer(first, second, first.radius + second.radius + 1);
}

bool contains_disc(const Shape& outer, Point centre, Nm radius) {
    if (outer.count == 0 || radius < 0) return false;
    if (outer.count == 1) {
        if (radius > outer.radius) return false;
        const Nm rem = outer.radius - radius;
        const Point c = outer.core[0];
        if (c.x - centre.x > rem || centre.x - c.x > rem || c.y - centre.y > rem || centre.y - c.y > rem) return false;
        if ((static_cast<std::uint64_t>(rem) & (~((std::uint64_t{1} << 30) - 1))) == 0) {
            const Nm dx = c.x - centre.x, dy = c.y - centre.y;
            return dx * dx + dy * dy <= rem * rem;
        }
        const Wide wrem = static_cast<Wide>(rem);
        return dot_wide(centre, c, c) <= wrem * wrem;
    }
    if (outer.count == 2) {
        if (radius > outer.radius) return false;
        const Nm rem = outer.radius - radius;
        const Point a = outer.core[0], b = outer.core[1];
        if (std::min(a.x, b.x) - centre.x > rem || centre.x - std::max(a.x, b.x) > rem ||
            std::min(a.y, b.y) - centre.y > rem || centre.y - std::max(a.y, b.y) > rem)
            return false;
        return point_within(centre, a, b, rem);
    }
    return contains_disc_polygon(outer, centre, radius);
}

bool within(const Shape& shape, Box box, Nm margin) {
    const Box bound = shape.bound();
    return bound.x0 >= box.x0 + margin && bound.y0 >= box.y0 + margin && bound.x1 <= box.x1 - margin &&
           bound.y1 <= box.y1 - margin;
}

double length_of(Point from, Point to) {
    return std::hypot(static_cast<double>(to.x - from.x), static_cast<double>(to.y - from.y));
}

}
