#include "route_pair_internal.hpp"

namespace schgen::route::pair_detail {

bool crosses_split(const Board& board, const Item& item) {
    if (item.kind != ItemKind::track || item.shape.count < 2 || item.net == no_net || !board.nets[static_cast<std::size_t>(item.net)].bound)
        return false;
    const Point from = item.shape.core[0], to = item.shape.core[1];
    const std::int64_t steps = std::max<std::int64_t>(1, static_cast<std::int64_t>(length_of(from, to) / constants::split_probe.value) + 1);
    int before = board.ground_under(item.first, from);
    for (std::int64_t step = 1; step <= steps; ++step) {
        const Point at{from.x + (to.x - from.x) * step / steps, from.y + (to.y - from.y) * step / steps};
        const int here = board.ground_under(item.first, at);
        if (before > 0 && here == 0 ? !board.gap_holds(item.first, at, item.net) : before > 0 ? here != before : before < 0 && here < 0)
            return true;
        before = here;
    }
    return false;
}

bool crosses_split(const World& world, const Item& item) {
    const Board& board = world.board();
    if (item.kind != ItemKind::track || item.shape.count < 2 || item.net == no_net || !board.nets[static_cast<std::size_t>(item.net)].bound)
        return false;
    const Point from = item.shape.core[0], to = item.shape.core[1];
    int before = world.ground_under(item.first, from);
    const Box seg_box{std::min(from.x, to.x), std::min(from.y, to.y), std::max(from.x, to.x), std::max(from.y, to.y)};
    if (before >= 0 && world.plane_box_uniform(item.first, seg_box, before)) return false;
    const std::int64_t steps = std::max<std::int64_t>(1, static_cast<std::int64_t>(length_of(from, to) / constants::split_probe.value) + 1);
    for (std::int64_t step = 1; step <= steps; ++step) {
        const Point at{from.x + (to.x - from.x) * step / steps, from.y + (to.y - from.y) * step / steps};
        const int here = world.ground_under(item.first, at);
        if (before > 0 && here == 0 ? !world.gap_holds(item.first, at, item.net) : before > 0 ? here != before : before < 0 && here < 0)
            return true;
        before = here;
    }
    return false;
}

Point centre_of(const Item& item) {
    const Box bound = item.shape.bound();
    return {(bound.x0 + bound.x1) / 2, (bound.y0 + bound.y1) / 2};
}

Spot unit(Point from, Point to) {
    const double length = length_of(from, to);
    return {static_cast<double>(to.x - from.x) / length, static_cast<double>(to.y - from.y) / length};
}

double side_of(Spot heading, Point first, Point second) {
    return heading.x * static_cast<double>(first.y - second.y) - heading.y * static_cast<double>(first.x - second.x);
}

std::vector<Point> offset(const std::vector<Point>& spine, double by) {
    std::vector<Point> out;
    for (std::size_t index = 0; index < spine.size(); ++index) {
        const Spot before = index == 0 ? unit(spine[0], spine[1]) : unit(spine[index - 1], spine[index]);
        const Spot after = index + 1 == spine.size() ? before : unit(spine[index], spine[index + 1]);
        const Spot first{-before.y, before.x}, second{-after.y, after.x};
        const double scale = by / (1 + first.x * second.x + first.y * second.y);
        out.push_back({spine[index].x + static_cast<Nm>(std::llround((first.x + second.x) * scale)),
                       spine[index].y + static_cast<Nm>(std::llround((first.y + second.y) * scale))});
    }
    return out;
}

std::vector<Point> safe_offset(const std::vector<Point>& spine, double by) {
    if (spine.size() < 2) return {};
    for (std::size_t i = 0; i + 1 < spine.size(); ++i)
        if (spine[i] == spine[i + 1]) return {};
    std::vector<Point> out;
    out.reserve(spine.size());
    for (std::size_t index = 0; index < spine.size(); ++index) {
        const Spot before = index == 0 ? unit(spine[0], spine[1]) : unit(spine[index - 1], spine[index]);
        const Spot after = index + 1 == spine.size() ? before : unit(spine[index], spine[index + 1]);
        const Spot first{-before.y, before.x}, second{-after.y, after.x};
        const double denom = 1.0 + first.x * second.x + first.y * second.y;
        if (denom <= std::numeric_limits<double>::epsilon()) return {};
        const double scale = by / denom;
        out.push_back({spine[index].x + static_cast<Nm>(std::llround((first.x + second.x) * scale)),
                       spine[index].y + static_cast<Nm>(std::llround((first.y + second.y) * scale))});
    }
    for (std::size_t i = 0; i + 1 < spine.size(); ++i) {
        const double in_x = static_cast<double>(spine[i + 1].x - spine[i].x);
        const double in_y = static_cast<double>(spine[i + 1].y - spine[i].y);
        const double out_x = static_cast<double>(out[i + 1].x - out[i].x);
        const double out_y = static_cast<double>(out[i + 1].y - out[i].y);
        if (in_x * out_x + in_y * out_y <= 0.0) return {};
    }
    return out;
}

bool folds_back_on(const World& world, Point from, Point to, std::size_t layer, const std::vector<std::size_t>& existing) {
    if (from == to) return false;
    const __int128 seg_dx = static_cast<__int128>(to.x) - from.x;
    const __int128 seg_dy = static_cast<__int128>(to.y) - from.y;
    for (const std::size_t pid : existing) {
        const Item& stub = world.item(pid);
        if (stub.kind != ItemKind::track || stub.first != layer || stub.shape.count < 2) continue;
        const Point s0 = stub.shape.core[0], s1 = stub.shape.core[1];
        if (s0 == s1) continue;
        if (from == s0 || from == s1) {
            const Point other = from == s0 ? s1 : s0;
            const __int128 stub_dx = static_cast<__int128>(from.x) - other.x;
            const __int128 stub_dy = static_cast<__int128>(from.y) - other.y;
            if (seg_dx * stub_dx + seg_dy * stub_dy < 0) return true;
        }
    }
    return false;
}

__int128 dot128(Point v, Point a, Point b) {
    return (static_cast<__int128>(a.x) - v.x) * (static_cast<__int128>(b.x) - v.x) +
           (static_cast<__int128>(a.y) - v.y) * (static_cast<__int128>(b.y) - v.y);
}

bool segment_folds_on_stubs(const World& world, Point a, Point b, std::size_t layer,
                            const std::vector<std::size_t>& near_stubs, const std::vector<std::size_t>& far_stubs) {
    return folds_back_on(world, a, b, layer, near_stubs) || folds_back_on(world, b, a, layer, near_stubs) ||
           folds_back_on(world, a, b, layer, far_stubs) || folds_back_on(world, b, a, layer, far_stubs);
}

std::vector<Point> trim_front(const std::vector<Point>& pts, double amount) {
    if (pts.size() < 2 || amount <= 0.0) return pts;
    double left = amount;
    for (std::size_t i = 0; i + 1 < pts.size(); ++i) {
        const double seg = length_of(pts[i], pts[i + 1]);
        if (seg <= 0.0) continue;
        if (left >= seg) {
            left -= seg;
            continue;
        }
        const double frac = left / seg;
        const Point start{pts[i].x + static_cast<Nm>(std::llround(static_cast<double>(pts[i + 1].x - pts[i].x) * frac)),
                          pts[i].y + static_cast<Nm>(std::llround(static_cast<double>(pts[i + 1].y - pts[i].y) * frac))};
        std::vector<Point> out;
        if (start != pts[i + 1]) out.push_back(start);
        for (std::size_t j = i + 1; j < pts.size(); ++j)
            if (out.empty() || pts[j] != out.back()) out.push_back(pts[j]);
        return out;
    }
    return {};
}

std::vector<Point> trim_polyline(const std::vector<Point>& pts, double trim_start, double trim_end) {
    if (pts.size() < 2) return {};
    double total = 0.0;
    for (std::size_t i = 0; i + 1 < pts.size(); ++i) total += length_of(pts[i], pts[i + 1]);
    if (total <= trim_start + trim_end + std::numeric_limits<double>::epsilon()) return {};
    std::vector<Point> trimmed = trim_front(pts, trim_start);
    if (trimmed.size() < 2) return {};
    std::reverse(trimmed.begin(), trimmed.end());
    trimmed = trim_front(trimmed, trim_end);
    if (trimmed.size() < 2) return {};
    std::reverse(trimmed.begin(), trimmed.end());
    return trimmed;
}

std::vector<Point> clean_pair_polyline(const std::vector<Point>& pts) {
    if (pts.size() <= 2) return pts;
    const double min_seg = constants::min_pair_segment.value;
    std::vector<Point> out;
    out.reserve(pts.size());
    out.push_back(pts.front());
    for (std::size_t i = 1; i + 1 < pts.size(); ++i) {
        if (length_of(out.back(), pts[i]) < min_seg) continue;
        if (length_of(pts[i], pts.back()) < min_seg) continue;
        out.push_back(pts[i]);
    }
    if (pts.back() != out.back()) out.push_back(pts.back());
    std::vector<Point> merged;
    merged.reserve(out.size());
    for (const Point& p : out) {
        while (merged.size() >= 2) {
            const Point a = merged[merged.size() - 2];
            const Point b = merged.back();
            const __int128 ax = static_cast<__int128>(b.x) - a.x;
            const __int128 ay = static_cast<__int128>(b.y) - a.y;
            const __int128 bx = static_cast<__int128>(p.x) - b.x;
            const __int128 by = static_cast<__int128>(p.y) - b.y;
            if (ax * by - ay * bx == 0 && ax * bx + ay * by >= 0) {
                merged.pop_back();
                continue;
            }
            break;
        }
        merged.push_back(p);
    }
    return merged;
}

double point_to_seg_dist(Point pt, Point a, Point b) {
    const double dx = static_cast<double>(b.x - a.x), dy = static_cast<double>(b.y - a.y);
    const double len2 = dx * dx + dy * dy;
    if (len2 <= 0.0) return length_of(pt, a);
    const double t = std::clamp((static_cast<double>(pt.x - a.x) * dx + static_cast<double>(pt.y - a.y) * dy) / len2, 0.0, 1.0);
    const double px = static_cast<double>(a.x) + t * dx, py = static_cast<double>(a.y) + t * dy;
    return std::hypot(static_cast<double>(pt.x) - px, static_cast<double>(pt.y) - py);
}

std::vector<Point> via_lead_points(Point tip, Point prev, Point via_pt, Point other_via, double need_clear) {
    if (point_to_seg_dist(other_via, tip, via_pt) >= need_clear) return {tip, via_pt};
    const Spot u = unit(prev, tip);
    double nx = -u.y, ny = u.x;
    if (nx * static_cast<double>(tip.x - other_via.x) + ny * static_cast<double>(tip.y - other_via.y) < 0.0) {
        nx = -nx;
        ny = -ny;
    }
    const double deficit = std::max(constants::min_pair_segment.value, need_clear - point_to_seg_dist(other_via, tip, via_pt));
    const std::size_t steps = static_cast<std::size_t>(constants::pair_via_elbow_steps.value);
    for (std::size_t k = 1; k <= steps; ++k) {
        const double push = static_cast<double>(k) * deficit;
        const Point elbow{tip.x + static_cast<Nm>(std::llround((u.x + nx) * push)),
                          tip.y + static_cast<Nm>(std::llround((u.y + ny) * push))};
        if (elbow == tip || elbow == via_pt) continue;
        const __int128 d_tip = static_cast<__int128>(prev.x - tip.x) * (elbow.x - tip.x) + static_cast<__int128>(prev.y - tip.y) * (elbow.y - tip.y);
        const __int128 d_elb = static_cast<__int128>(tip.x - elbow.x) * (via_pt.x - elbow.x) + static_cast<__int128>(tip.y - elbow.y) * (via_pt.y - elbow.y);
        if (d_tip > 0 || d_elb > 0) continue;
        if (point_to_seg_dist(other_via, tip, elbow) >= std::min(need_clear, length_of(other_via, tip)) &&
            point_to_seg_dist(other_via, elbow, via_pt) >= need_clear)
            return {tip, elbow, via_pt};
    }
    return {tip, via_pt};
}

std::size_t snap_compass(double dx, double dy) {
    std::size_t best = 0;
    double best_proj = -std::numeric_limits<double>::infinity();
    for (std::size_t h = 0; h < compass_x.size(); ++h) {
        const double len = std::hypot(static_cast<double>(compass_x[h]), static_cast<double>(compass_y[h]));
        const double proj = (dx * static_cast<double>(compass_x[h]) + dy * static_cast<double>(compass_y[h])) / len;
        if (proj > best_proj) {
            best_proj = proj;
            best = h;
        }
    }
    return best;
}

std::vector<std::size_t> reached_layers(const Board& board, int first, int second, bool check_both,
                                        const Item& one, const Item& two) {
    std::vector<std::size_t> layers;
    for (std::size_t on = std::max(one.first, two.first); on <= std::min(one.last, two.last); ++on)
        if (board.routable(first, on) && (!check_both || board.routable(second, on))) layers.push_back(on);
    return layers;
}

Point tip_of(const World& world, const std::vector<std::size_t>& items) {
    const Point pad = centre_of(world.item(items.front()));
    Point best = pad;
    for (const std::size_t id : items) {
        const Item& item = world.item(id);
        if (item.kind != ItemKind::track) continue;
        for (std::size_t corner = 0; corner < item.shape.count; ++corner)
            if (length_of(pad, item.shape.core[corner]) > length_of(pad, best)) best = item.shape.core[corner];
    }
    return best;
}

double group_copper_length(const World& world, const std::vector<std::size_t>& group) {
    double total = 0.0;
    for (const std::size_t id : group) {
        const Item& item = world.item(id);
        if (item.kind == ItemKind::track && item.shape.count > 1) total += length_of(item.shape.core[0], item.shape.core[1]);
    }
    return total;
}

}
