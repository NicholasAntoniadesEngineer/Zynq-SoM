#include "route_search_internal.hpp"

namespace schgen::route::search_detail {

namespace {

__int128 cross_vec(Nm ax, Nm ay, Nm bx, Nm by) {
    return static_cast<__int128>(ax) * static_cast<__int128>(by) - static_cast<__int128>(ay) * static_cast<__int128>(bx);
}

__int128 dot_vec(Nm ax, Nm ay, Nm bx, Nm by) {
    return static_cast<__int128>(ax) * static_cast<__int128>(bx) + static_cast<__int128>(ay) * static_cast<__int128>(by);
}

struct SnapContext {
    const World& world;
    const SearchSetup& setup;
    Path& path;
    bool at_start;
    Item proto;
    Point end_pt;
    Point other_pt;
    Nm vx, vy;

    Item make_seg(Point a, Point b) const {
        Item item = proto;
        item.shape = capsule(a, b, proto.shape.radius);
        return item;
    }

    bool commit_one(Point anchor, Point next) const {
        const Item replaced = at_start ? make_seg(anchor, other_pt) : make_seg(other_pt, anchor);
        const Item leg = at_start ? make_seg(next, anchor) : make_seg(anchor, next);
        if (anchor != end_pt && !snap_allowed(world, setup, replaced)) return false;
        if (!snap_allowed(world, setup, leg)) return false;
        if (anchor != end_pt) {
            (at_start ? path.items.front() : path.items.back()) = replaced;
            path.length += length_of(other_pt, anchor) - length_of(other_pt, end_pt);
        }
        if (at_start) path.items.insert(path.items.begin(), leg);
        else path.items.push_back(leg);
        path.length += length_of(anchor, next);
        return true;
    }

    bool commit_two(Point anchor, Point mid, Point next) const {
        const Item replaced = at_start ? make_seg(anchor, other_pt) : make_seg(other_pt, anchor);
        const Item leg1 = at_start ? make_seg(mid, anchor) : make_seg(anchor, mid);
        const Item leg2 = at_start ? make_seg(next, mid) : make_seg(mid, next);
        if (anchor != end_pt && !snap_allowed(world, setup, replaced)) return false;
        if (!snap_allowed(world, setup, leg1) || !snap_allowed(world, setup, leg2)) return false;
        if (anchor != end_pt) {
            (at_start ? path.items.front() : path.items.back()) = replaced;
            path.length += length_of(other_pt, anchor) - length_of(other_pt, end_pt);
        }
        if (at_start) {
            const std::array<Item, 2> added{leg2, leg1};
            path.items.insert(path.items.begin(), added.begin(), added.end());
        } else {
            path.items.push_back(leg1);
            path.items.push_back(leg2);
        }
        path.length += length_of(anchor, mid) + length_of(mid, next);
        return true;
    }

    bool angle_ok(Point next_pt) const {
        const Nm wx = next_pt.x - other_pt.x, wy = next_pt.y - other_pt.y;
        if (dot_vec(vx, vy, wx, wy) < 0) return false;
        if (path.items.size() >= 2) {
            const Item& adj = at_start ? path.items[1] : path.items[path.items.size() - 2];
            if (adj.kind == ItemKind::track && adj.first == proto.first && adj.shape.count >= 2) {
                const Point adj_near = at_start ? adj.shape.core[0] : adj.shape.core[1];
                const Point adj_far = at_start ? adj.shape.core[1] : adj.shape.core[0];
                if (adj_near == other_pt && dot_vec(other_pt.x - adj_far.x, other_pt.y - adj_far.y, wx, wy) < 0) return false;
            }
        }
        return true;
    }

    bool try_short_gap(Point target, double min_gap) const {
        const Nm dx = target.x - other_pt.x, dy = target.y - other_pt.y;
        const Nm adx = std::abs(dx), ady = std::abs(dy);
        if (dx != 0 && dy != 0 && adx != ady) {
            const Nm diag = std::min(adx, ady);
            const Nm sx = dx > 0 ? 1 : -1, sy = dy > 0 ? 1 : -1;
            const Point mid_diag{other_pt.x + sx * diag, other_pt.y + sy * diag};
            const Point mid_str = adx > ady ? Point{other_pt.x + sx * (adx - ady), other_pt.y} : Point{other_pt.x, other_pt.y + sy * (ady - adx)};
            for (const Point mid : {mid_diag, mid_str}) {
                if (length_of(other_pt, mid) < min_gap || length_of(mid, target) < min_gap || !angle_ok(mid)) continue;
                const Item seg1 = at_start ? make_seg(mid, other_pt) : make_seg(other_pt, mid);
                const Item seg2 = at_start ? make_seg(target, mid) : make_seg(mid, target);
                if (!snap_allowed(world, setup, seg1) || !snap_allowed(world, setup, seg2)) continue;
                path.length += length_of(other_pt, mid) + length_of(mid, target) - length_of(other_pt, end_pt);
                if (at_start) {
                    path.items.front() = seg1;
                    path.items.insert(path.items.begin(), seg2);
                } else {
                    path.items.back() = seg1;
                    path.items.push_back(seg2);
                }
                return true;
            }
        }
        if (angle_ok(target)) {
            const Item direct = at_start ? make_seg(target, other_pt) : make_seg(other_pt, target);
            if (snap_allowed(world, setup, direct)) {
                path.length += length_of(other_pt, target) - length_of(other_pt, end_pt);
                (at_start ? path.items.front() : path.items.back()) = direct;
                return true;
            }
        }
        return false;
    }

    bool try_octilinear(Point anchor, Point target, bool allow_merge) const {
        const Nm dx = target.x - anchor.x, dy = target.y - anchor.y;
        const Nm adx = std::abs(dx), ady = std::abs(dy);
        if (dx == 0 && dy == 0) return false;
        if (dx == 0 || dy == 0 || adx == ady) {
            if (dot_vec(vx, vy, dx, dy) < 0) return false;
            return commit_one(anchor, target);
        }
        const Nm diag = std::min(adx, ady);
        const Nm sx = dx > 0 ? 1 : -1, sy = dy > 0 ? 1 : -1;
        const Point mid_diag{anchor.x + sx * diag, anchor.y + sy * diag};
        const Point mid_str = adx > ady ? Point{anchor.x + sx * (adx - ady), anchor.y} : Point{anchor.x, anchor.y + sy * (ady - adx)};
        if (allow_merge) {
            for (const Point mid : {mid_diag, mid_str}) {
                const Nm lx = mid.x - anchor.x, ly = mid.y - anchor.y;
                if (cross_vec(vx, vy, lx, ly) == 0 && dot_vec(vx, vy, lx, ly) > 0 && commit_one(mid, target)) return true;
            }
        }
        for (const Point mid : {mid_diag, mid_str}) {
            const Nm lx = mid.x - anchor.x, ly = mid.y - anchor.y;
            if (dot_vec(vx, vy, lx, ly) >= 0 && commit_two(anchor, mid, target)) return true;
        }
        return false;
    }

    Point project_anchor(Point target, __int128 dot_from_other) const {
        Point proj = other_pt;
        if (vy == 0) {
            const Nm lo = std::min(other_pt.x, end_pt.x) + 1;
            const Nm hi = std::max(other_pt.x, end_pt.x) - 1;
            if (lo <= hi) proj = {std::clamp(target.x, lo, hi), other_pt.y};
        } else if (vx == 0) {
            const Nm lo = std::min(other_pt.y, end_pt.y) + 1;
            const Nm hi = std::max(other_pt.y, end_pt.y) - 1;
            if (lo <= hi) proj = {other_pt.x, std::clamp(target.y, lo, hi)};
        } else if (std::abs(vx) == std::abs(vy)) {
            const Nm sx = vx > 0 ? 1 : -1;
            const Nm sy = vy > 0 ? 1 : -1;
            const Nm span = std::abs(vx);
            if (span > 1) {
                const Nm along = (sx * (target.x - other_pt.x) + sy * (target.y - other_pt.y)) / 2;
                const Nm clamped = std::clamp<Nm>(along, 1, span - 1);
                proj = {other_pt.x + sx * clamped, other_pt.y + sy * clamped};
            }
        } else {
            const __int128 len2 = dot_vec(vx, vy, vx, vy);
            if (dot_from_other > 0 && dot_from_other < len2) {
                proj = {other_pt.x + static_cast<Nm>(std::llround(static_cast<double>(vx) * static_cast<double>(dot_from_other) / static_cast<double>(len2))),
                        other_pt.y + static_cast<Nm>(std::llround(static_cast<double>(vy) * static_cast<double>(dot_from_other) / static_cast<double>(len2)))};
            }
        }
        return proj;
    }
};

std::optional<Point> pick_via_or_pad_snap(const World& world, const SearchSetup& setup, int net, const Item& seg,
                                           Point end_pt, const std::vector<std::size_t>& set) {
    const std::size_t layer = seg.first;
    const Board& board = world.board();
    const Nm via_rad = board.rules.vias[board.rules.classes[board.nets[static_cast<std::size_t>(net)].net_class].via].pad / 2;
    const Shape tip = disc(end_pt, seg.shape.radius);
    for (const ItemKind wanted : {ItemKind::via, ItemKind::pad}) {
        std::optional<Point> best;
        double best_dist = 0;
        for (const std::size_t id : set) {
            const Item& other = world.item(id);
            if (other.kind != wanted || other.first > layer || layer > other.last || !touching(tip, other.shape)) continue;
            const Box bound = other.shape.bound();
            const Point c{(bound.x0 + bound.x1) / 2, (bound.y0 + bound.y1) / 2};
            const double dist = length_of(end_pt, c);
            const double pad_half = std::hypot(static_cast<double>(bound.x1 - bound.x0) / 2.0, static_cast<double>(bound.y1 - bound.y0) / 2.0);
            const double limit = wanted == ItemKind::via
                                     ? static_cast<double>(other.shape.radius + setup.pitch)
                                     : std::max(static_cast<double>(via_rad), pad_half) + static_cast<double>(seg.shape.radius + setup.pitch);
            if (dist > limit) continue;
            if (!best || dist < best_dist) {
                best = c;
                best_dist = dist;
            }
        }
        if (best) return best;
    }
    return std::nullopt;
}

std::optional<Point> pick_track_snap(const World& world, const Item& seg, Point end_pt, const std::vector<std::size_t>& set) {
    const std::size_t layer = seg.first;
    const Shape tip = disc(end_pt, seg.shape.radius);
    const double endpoint_snap = constants::track_snap_gap.value;
    std::optional<Point> best_track;
    double best_track_dist = 0;
    for (const std::size_t id : set) {
        if (!world.present(id)) continue;
        const Item& other = world.item(id);
        if (other.kind != ItemKind::track || other.first > layer || layer > other.last || other.shape.count == 0) continue;
        if (other.sense != seg.sense || (seg.sense && other.owner != seg.owner)) continue;
        if (!touching(tip, other.shape)) continue;
        const Point c0 = other.shape.core[0];
        const Point c1 = other.shape.count > 1 ? other.shape.core[1] : c0;
        if (touching(disc(end_pt, 1), capsule(c0, c1, 0))) return std::nullopt;
        const double max_reach = static_cast<double>(other.shape.radius + seg.shape.radius);
        const double d0 = length_of(end_pt, c0), d1 = length_of(end_pt, c1);
        Point cand = c0;
        double dist = d0;
        if (d0 <= max_reach || d1 <= max_reach) {
            if (d1 < d0) {
                cand = c1;
                dist = d1;
            }
        } else {
            const Nm vx = c1.x - c0.x, vy = c1.y - c0.y;
            const __int128 len2 = static_cast<__int128>(vx) * vx + static_cast<__int128>(vy) * vy;
            if (len2 == 0) continue;
            const __int128 along = static_cast<__int128>(end_pt.x - c0.x) * vx + static_cast<__int128>(end_pt.y - c0.y) * vy;
            if (along <= 0 || along >= len2) continue;
            const Point foot{c0.x + static_cast<Nm>(std::llround(static_cast<double>(vx) * static_cast<double>(along) / static_cast<double>(len2))),
                             c0.y + static_cast<Nm>(std::llround(static_cast<double>(vy) * static_cast<double>(along) / static_cast<double>(len2)))};
            const double df = length_of(end_pt, foot);
            if (df > max_reach) continue;
            const double f0 = length_of(foot, c0), f1 = length_of(foot, c1);
            if (f0 <= endpoint_snap && f0 <= f1) {
                cand = c0;
                dist = d0;
            } else if (f1 <= endpoint_snap) {
                cand = c1;
                dist = d1;
            } else {
                cand = foot;
                dist = df;
            }
        }
        if (!best_track || dist < best_track_dist) {
            best_track = cand;
            best_track_dist = dist;
        }
    }
    return best_track;
}

struct TapTarget {
    Shape shape;
    std::size_t first = 0, last = 0;
    Nm cap_half = 0;
};

std::vector<TapTarget> collect_tap_targets(const Board& board, const NetClass& entry, int net) {
    std::vector<TapTarget> tap_targets;
    if (board.taps.empty()) return tap_targets;
    std::unordered_set<std::string> targets;
    for (const auto& pair : board.taps) targets.insert(pair.second);
    const Nm floor_track = fab_track_floor(board, entry);
    for (const Item& fixed_item : board.fixed) {
        if (fixed_item.kind != ItemKind::pad || fixed_item.net != net || fixed_item.owner.empty()) continue;
        if (targets.count(fixed_item.owner) == 0) continue;
        const Box tb = fixed_item.shape.bound();
        const Nm least = std::min(tb.x1 - tb.x0, tb.y1 - tb.y0);
        tap_targets.push_back({fixed_item.shape, fixed_item.first, fixed_item.last, (std::max(least, floor_track) + 1) / 2});
    }
    return tap_targets;
}

Nm capped_neck_half(const std::vector<TapTarget>& tap_targets, std::size_t layer, Point p0, Point p1, Nm orig_half, Nm candidate_half) {
    Nm use_half = candidate_half;
    const Shape wide_probe = capsule(p0, p1, candidate_half);
    const Shape orig_probe = capsule(p0, p1, orig_half);
    for (const TapTarget& target : tap_targets) {
        if (target.first > layer || layer > target.last || target.cap_half >= use_half) continue;
        if (touching(wide_probe, target.shape) || touching(orig_probe, target.shape))
            use_half = std::max(orig_half, std::min(use_half, target.cap_half));
    }
    return use_half;
}

void widen_track_segment(const World& world, const SearchSetup& setup, const std::vector<TapTarget>& tap_targets,
                         const Item& item, Nm full_half, Nm min_half, Nm step_pitch, std::vector<Item>& out) {
    const Nm cur_rad = item.shape.radius;
    const Point a = item.shape.core[0], b = item.shape.core[1];
    if ((cur_rad >= full_half && cur_rad >= min_half) || a == b) {
        out.push_back(item);
        return;
    }
    if (capped_neck_half(tap_targets, item.first, a, b, cur_rad, full_half) == full_half) {
        Item full_seg = item;
        full_seg.shape = capsule(a, b, full_half);
        if (snap_allowed(world, setup, full_seg)) {
            out.push_back(std::move(full_seg));
            return;
        }
    }
    const std::int64_t steps = std::max<std::int64_t>(1, static_cast<std::int64_t>(std::ceil(length_of(a, b) / static_cast<double>(step_pitch))));
    std::vector<Point> pts;
    pts.reserve(static_cast<std::size_t>(steps) + 1);
    for (std::int64_t i = 0; i <= steps; ++i)
        pts.push_back({a.x + static_cast<Nm>(static_cast<__int128>(b.x - a.x) * i / steps),
                       a.y + static_cast<Nm>(static_cast<__int128>(b.y - a.y) * i / steps)});
    const auto step_ok = [&](Point p0, Point p1, Nm rad) {
        Item probe = item;
        probe.shape = capsule(p0, p1, rad);
        return snap_allowed(world, setup, probe);
    };
    std::vector<Nm> radii(static_cast<std::size_t>(steps), cur_rad);
    bool widened_any = false;
    for (std::size_t s = 0; s < static_cast<std::size_t>(steps); ++s) {
        const Nm step_cap = capped_neck_half(tap_targets, item.first, pts[s], pts[s + 1], cur_rad, full_half);
        if (step_cap <= cur_rad) continue;
        if (step_ok(pts[s], pts[s + 1], step_cap)) {
            radii[s] = step_cap;
            widened_any = true;
            continue;
        }
        if (!step_ok(pts[s], pts[s + 1], cur_rad)) continue;
        Nm lo = cur_rad, hi = step_cap;
        if (cur_rad < min_half && min_half < step_cap && step_ok(pts[s], pts[s + 1], min_half)) lo = min_half;
        while (hi - lo > neck_step) {
            const Nm mid = lo + (hi - lo) / 2;
            if (step_ok(pts[s], pts[s + 1], mid)) lo = mid;
            else hi = mid;
        }
        if (lo > cur_rad) {
            radii[s] = lo;
            widened_any = true;
        }
    }
    if (!widened_any) {
        out.push_back(item);
        return;
    }
    std::vector<Item> pieces;
    for (std::size_t s = 0; s < radii.size();) {
        std::size_t end = s + 1;
        while (end < radii.size() && radii[end] == radii[s]) ++end;
        Item piece = item;
        piece.shape = capsule(pts[s], pts[end], radii[s]);
        if (!snap_allowed(world, setup, piece)) {
            out.push_back(item);
            return;
        }
        pieces.push_back(std::move(piece));
        s = end;
    }
    if (pieces.empty()) {
        out.push_back(item);
        return;
    }
    for (Item& piece : pieces) out.push_back(std::move(piece));
}

}

bool track_crosses_split(const World& world, const Item& item) {
    const Board& board = world.board();
    if (item.kind != ItemKind::track || item.shape.count < 2 || item.net == no_net || !board.nets[static_cast<std::size_t>(item.net)].bound) return false;
    const Point from = item.shape.core[0], to = item.shape.core[1];
    const std::int64_t steps = std::max<std::int64_t>(1, static_cast<std::int64_t>(length_of(from, to) / constants::split_probe.value) + 1);
    int before = world.ground_under(item.first, from);
    for (std::int64_t step = 1; step <= steps; ++step) {
        const Point at{from.x + (to.x - from.x) * step / steps, from.y + (to.y - from.y) * step / steps};
        const int here = world.ground_under(item.first, at);
        if (before > 0 && here == 0 ? !world.gap_holds(item.first, at, item.net) : before > 0 ? here != before : before < 0 && here < 0) return true;
        before = here;
    }
    return false;
}

bool snap_allowed(const World& world, const SearchSetup& setup, const Item& item) {
    if (!within(item.shape, world.board().outline, world.board().rules.edge_clearance)) return false;
    if (world.conflict(item) || track_crosses_split(world, item)) return false;
    for (const std::size_t id : setup.shun) {
        if (!world.present(id)) continue;
        const Item& other = world.item(id);
        if (other.first <= item.last && item.first <= other.last && touching(item.shape, other.shape)) return false;
    }
    return true;
}

void snap_end_to_point(const World& world, const SearchSetup& setup, Path& path, bool at_start, Point target) {
    if (path.items.empty()) return;
    const Item proto = at_start ? path.items.front() : path.items.back();
    if (proto.kind != ItemKind::track || proto.shape.count < 2) return;
    const Point end_pt = at_start ? proto.shape.core[0] : proto.shape.core[1];
    const Point other_pt = at_start ? proto.shape.core[1] : proto.shape.core[0];
    if (end_pt == target || other_pt == target) return;
    const Nm vx = end_pt.x - other_pt.x, vy = end_pt.y - other_pt.y;
    const SnapContext ctx{world, setup, path, at_start, proto, end_pt, other_pt, vx, vy};
    const __int128 cross = cross_vec(vx, vy, target.x - end_pt.x, target.y - end_pt.y);
    const __int128 dot_from_other = dot_vec(vx, vy, target.x - other_pt.x, target.y - other_pt.y);
    const __int128 dot_from_end = dot_vec(vx, vy, target.x - end_pt.x, target.y - end_pt.y);
    if (cross == 0 && dot_from_other > 0) {
        const Item extended = at_start ? ctx.make_seg(target, other_pt) : ctx.make_seg(other_pt, target);
        if (snap_allowed(world, setup, extended)) {
            path.length += length_of(other_pt, target) - length_of(other_pt, end_pt);
            (at_start ? path.items.front() : path.items.back()) = extended;
            return;
        }
    }
    const double min_gap = constants::min_split_gap.value;
    if (length_of(end_pt, target) < min_gap && ctx.try_short_gap(target, min_gap)) return;
    if (cross != 0 && dot_from_end < 0) {
        const Point proj = ctx.project_anchor(target, dot_from_other);
        if (proj != other_pt && proj != end_pt) {
            if (ctx.try_octilinear(proj, target, false)) return;
            if (length_of(proj, target) <= constants::direct_snap_limit.value && ctx.commit_one(proj, target)) return;
        }
    }
    if (ctx.try_octilinear(end_pt, target, true)) return;
    if (length_of(end_pt, target) <= constants::direct_snap_limit.value && dot_from_end >= 0) ctx.commit_one(end_pt, target);
}

std::optional<Point> pick_snap_center(const World& world, const SearchSetup& setup, int net, const Item& seg, bool at_start,
                                      const std::vector<std::size_t>& set) {
    if (seg.kind != ItemKind::track || seg.shape.count < 2) return std::nullopt;
    const Point end_pt = at_start ? seg.shape.core[0] : seg.shape.core[1];
    if (const std::optional<Point> hit = pick_via_or_pad_snap(world, setup, net, seg, end_pt, set)) return hit;
    return pick_track_snap(world, seg, end_pt, set);
}

void snap_path_end(const World& world, const SearchSetup& setup, int net, Path& path, bool at_start, const std::vector<std::size_t>& set) {
    if (path.items.empty() || set.empty()) return;
    const Item& seg = at_start ? path.items.front() : path.items.back();
    if (const std::optional<Point> target = pick_snap_center(world, setup, net, seg, at_start, set))
        snap_end_to_point(world, setup, path, at_start, *target);
}

void widen_necked_path(const World& world, const SearchSetup& setup, int net, Path& path) {
    if (!setup.sense.empty() || path.items.empty()) return;
    const Board& board = world.board();
    const Net& net_entry = board.nets[static_cast<std::size_t>(net)];
    const NetClass& entry = board.rules.classes[net_entry.net_class];
    const Nm full_base = std::max({entry.track, net_entry.min_track, setup.min_track, fab_track_floor(board, entry)});
    const Nm narrow_base = std::max({neck_floor_for(board, setup, net, std::numeric_limits<Nm>::max()), net_entry.min_track, setup.min_track});
    const Nm base_track = (setup.narrowest && is_wide_power_net(board, setup, net))
                              ? std::min(full_base, narrow_base)
                              : full_base;
    const Nm min_half = (neck_floor_for(board, setup, net, std::numeric_limits<Nm>::max()) + 1) / 2;
    const auto full_half_on = [&](std::size_t layer) -> Nm {
        Nm needs_layer = 0;
        if (setup.amps > 0 && layer < board.rules.layers.size() && board.routable(net, layer))
            needs_layer = width_for(setup.amps, board.rules.layers[layer].copper, layer > 0 && layer + 1 < board.rules.layers.size());
        return (std::max(base_track, needs_layer) + 1) / 2;
    };
    const bool has_necked = std::any_of(path.items.begin(), path.items.end(), [&](const Item& item) {
        return item.kind == ItemKind::track && item.shape.count >= 2 && (item.shape.radius < full_half_on(item.first) || item.shape.radius < min_half);
    });
    if (!has_necked) return;
    const std::vector<TapTarget> tap_targets = collect_tap_targets(board, entry, net);
    const Nm step_pitch = std::max<Nm>(1, setup.pitch);
    std::vector<Item> out;
    out.reserve(path.items.size());
    for (const Item& item : path.items) {
        if (item.kind != ItemKind::track || item.shape.count < 2) {
            out.push_back(item);
            continue;
        }
        widen_track_segment(world, setup, tap_targets, item, std::max(full_half_on(item.first), min_half), min_half, step_pitch, out);
    }
    Nm least = 0;
    for (const Item& piece : out)
        if (piece.kind == ItemKind::track)
            least = least == 0 ? 2 * piece.shape.radius : std::min(least, 2 * piece.shape.radius);
    path.items = std::move(out);
    path.least_width = least;
}

}
