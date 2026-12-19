#include "schgen/route_pair.hpp"
#include "schgen/route_check.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace schgen::route {
namespace {

constexpr NamedConstant pair_breakout_hairpin_cos{"pair_breakout_hairpin_cos", 0.8660254037844386, "ratio", "policy",
    "cosine threshold for 30 degree cross-layer via foldback rejection inside uncoupled pair breakouts"};
constexpr NamedConstant pair_breakout_detour_headroom{"pair_breakout_detour_headroom", 1.5, "ratio", "policy",
    "breakout detour multiplier applied on one extra retry when standard uncoupled breakout detour caps reject a dense differential-pair span before single-ended fallback"};
constexpr NamedConstant pair_breakout_budget_floor{"pair_breakout_budget_floor", 50000, "points", "policy",
    "minimum lattice point budget for short uncoupled differential-pair breakouts before linear scaling with breakout distance"};
constexpr NamedConstant pair_breakout_budget_span{"pair_breakout_budget_span", 10000000, "nm", "policy",
    "reference breakout span length at which uncoupled differential-pair breakout search budget reaches full setup budget"};
constexpr NamedConstant guided_spine_budget_cap{"guided_spine_budget_cap", 160000, "points", "policy",
    "maximum posed-state lattice budget spent on a globally guided coupled spine search so blocked guide corridors fail fast before unguided high-greed recovery"};
constexpr NamedConstant unguided_spine_greed{"unguided_spine_greed", 2.0, "ratio", "policy",
    "minimum A-star greed ratio applied when retrying a coupled spine search without a global guide or after low-greed budget exhaustion"};
constexpr NamedConstant unguided_spine_budget_cap{"unguided_spine_budget_cap", 240000, "points", "policy",
    "maximum posed-state lattice budget for unguided high-greed coupled spine fallback searches across long board spans"};
constexpr NamedConstant pair_breakout_lead_step{"pair_breakout_lead_step", 2, "pitches", "policy",
    "base lattice pitch step for short obtuse lead-in and lead-out segments when recovering an uncoupled differential-pair breakout from acute stub or trunk foldback"};
constexpr NamedConstant pair_breakout_lead_attempts{"pair_breakout_lead_attempts", 2, "attempts", "policy",
    "number of discrete lead segment step multiples tried per obtuse or forward compass heading during uncoupled differential-pair breakout foldback recovery"};
constexpr NamedConstant pair_breakout_retry_budget{"pair_breakout_retry_budget", 12000, "points", "policy",
    "maximum lattice point budget spent on each obtuse lead-in or lead-out foldback recovery retry"};
constexpr NamedConstant pair_breakout_same_layer_via_mult{"pair_breakout_same_layer_via_mult", 4.0, "ratio", "policy",
    "via cost multiplier during uncoupled diff-pair breakout when pad and coupled spine tip already share the same copper layer to avoid asymmetric 0-vs-2 via hops"};
[[maybe_unused]] constexpr std::array route_pair_local_registry{pair_breakout_hairpin_cos, pair_breakout_detour_headroom, pair_breakout_budget_floor, pair_breakout_budget_span, guided_spine_budget_cap, unguided_spine_greed, unguided_spine_budget_cap, pair_breakout_lead_step, pair_breakout_lead_attempts, pair_breakout_retry_budget, pair_breakout_same_layer_via_mult};

bool crosses_split(const Board& board, const Item& item) {
    if (item.kind != ItemKind::track || item.shape.count < 2 || item.net == no_net || !board.nets[static_cast<std::size_t>(item.net)].bound) return false;
    const Point from = item.shape.core[0], to = item.shape.core[1];
    const std::int64_t steps = std::max<std::int64_t>(1, static_cast<std::int64_t>(length_of(from, to) / constants::split_probe.value) + 1);
    int before = board.ground_under(item.first, from);
    for (std::int64_t step = 1; step <= steps; ++step) {
        const Point at{from.x + (to.x - from.x) * step / steps, from.y + (to.y - from.y) * step / steps};
        const int here = board.ground_under(item.first, at);
        if (before > 0 && here == 0 ? !board.gap_holds(item.first, at, item.net) : before > 0 ? here != before : before < 0 && here < 0) return true;
        before = here;
    }
    return false;
}

struct Spot {
    double x = 0, y = 0;
};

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
        out.push_back({spine[index].x + static_cast<Nm>(std::llround((first.x + second.x) * scale)), spine[index].y + static_cast<Nm>(std::llround((first.y + second.y) * scale))});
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

bool segment_folds_on_stubs(const World& world, Point a, Point b, std::size_t layer, const std::vector<std::size_t>& near_stubs, const std::vector<std::size_t>& far_stubs) {
    return folds_back_on(world, a, b, layer, near_stubs) || folds_back_on(world, b, a, layer, near_stubs) ||
           folds_back_on(world, a, b, layer, far_stubs) || folds_back_on(world, b, a, layer, far_stubs);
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

constexpr std::array<int, 8> compass_x{1, 1, 0, -1, -1, -1, 0, 1};
constexpr std::array<int, 8> compass_y{0, 1, 1, 1, 0, -1, -1, -1};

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

}

void even_out(World& world, const NetClass& entry, Nm most, PairResult& result, bool first_short_at_near,
              double prior_skew, std::optional<double> near_skew) {
    const double limit = static_cast<double>(most);
    const double target = limit > 0.0 ? std::min(limit, constants::pair_target_skew.value) : 0.0;
    const double orig_gap = prior_skew + result.first_length - result.second_length;
    const bool can_local = near_skew && result.runs.size() >= 2 && std::abs(*near_skew) > target / 2.0;
    const bool need_near = can_local && std::abs(*near_skew) > limit;
    if (limit <= 0.0 || (std::abs(orig_gap) <= target && !need_near)) return;
    const double base_height = static_cast<double>(entry.pair_gap), flat = constants::pair_flat.value * static_cast<double>(entry.pair_width);
    const std::size_t max_mult = static_cast<std::size_t>(constants::pair_flat.value);
    const std::size_t soft_cap = std::min(max_mult, static_cast<std::size_t>(constants::pair_bump_cap.value));
    const std::size_t orig_mark = world.mark();
    const std::vector<std::size_t> orig_first_items = result.first_items;
    const std::vector<std::size_t> orig_second_items = result.second_items;
    const std::vector<std::size_t> orig_first_trunk = result.first_trunk;
    const std::vector<std::size_t> orig_second_trunk = result.second_trunk;
    const double orig_first_length = result.first_length;
    const double orig_second_length = result.second_length;
    const std::size_t orig_bumps = result.bumps;
    const auto restore = [&]() {
        world.rollback(orig_mark);
        result.first_items = orig_first_items;
        result.second_items = orig_second_items;
        result.first_trunk = orig_first_trunk;
        result.second_trunk = orig_second_trunk;
        result.first_length = orig_first_length;
        result.second_length = orig_second_length;
        result.bumps = orig_bumps;
    };
    const auto bump_run = [&](std::size_t run_index, bool lengthen_first, bool dir_from_near, std::size_t cap, double owed, double& out_delta) -> bool {
        out_delta = 0.0;
        if (owed <= 0.0) return false;
        const std::size_t slot = lengthen_first ? 0 : 1;
        const std::array<std::size_t, 2>& run = result.runs[run_index];
        const Item straight = world.item(run[slot]);
        const Item& partner = world.item(run[1 - slot]);
        const Point from = straight.shape.core[dir_from_near ? 0 : 1], to = straight.shape.core[dir_from_near ? 1 : 0];
        const double span = length_of(from, to);
        if (span < flat + 2.0 * base_height + 2.0 * flat) return false;
        const double along_x = static_cast<double>(to.x - from.x) / span, along_y = static_cast<double>(to.y - from.y) / span;
        double out_x = -along_y, out_y = along_x;
        const Point beside = partner.shape.core[0];
        if (out_x * static_cast<double>(from.x - beside.x) + out_y * static_cast<double>(from.y - beside.y) < 0.0) {
            out_x = -out_x;
            out_y = -out_y;
        }
        const auto at = [&](double along, double out) {
            return Point{from.x + static_cast<Nm>(std::llround(along_x * along + out_x * out)), from.y + static_cast<Nm>(std::llround(along_y * along + out_y * out))};
        };
        std::vector<std::size_t> mults;
        for (std::size_t mult = 1; mult <= cap; ++mult) {
            const double h = static_cast<double>(mult) * base_height;
            const double g = 2.0 * h * (std::sqrt(2.0) - 1.0), s = 2.0 * h + 2.0 * flat;
            if (span >= flat + s && static_cast<double>(static_cast<std::size_t>((span - flat) / s)) * g >= owed) {
                mults.push_back(mult);
                break;
            }
        }
        for (std::size_t mult = cap; mult >= 1; --mult)
            if (std::find(mults.begin(), mults.end(), mult) == mults.end()) mults.push_back(mult);
        std::vector<std::size_t>& items = lengthen_first ? result.first_items : result.second_items;
        std::vector<std::size_t>& trunk = lengthen_first ? result.first_trunk : result.second_trunk;
        double& length = lengthen_first ? result.first_length : result.second_length;
        for (const std::size_t mult : mults) {
            const double height = static_cast<double>(mult) * base_height;
            const double gain = 2.0 * height * (std::sqrt(2.0) - 1.0), stride = 2.0 * height + 2.0 * flat;
            if (span < flat + stride) continue;
            const std::size_t wanted = static_cast<std::size_t>(std::ceil(owed / gain));
            for (std::size_t count = std::min(wanted, static_cast<std::size_t>((span - flat) / stride)); count > 0; --count) {
                const double rise = std::min(height, owed / (static_cast<double>(count) * 2.0 * (std::sqrt(2.0) - 1.0)));
                if (rise < constants::min_bump_amplitude.value) continue;
                std::vector<Point> line{from};
                for (std::size_t bump = 0; bump < count; ++bump) {
                    const double start = flat + static_cast<double>(bump) * stride;
                    line.push_back(at(start, 0.0));
                    line.push_back(at(start + rise, rise));
                    line.push_back(at(start + rise + flat, rise));
                    line.push_back(at(start + 2.0 * rise + flat, 0.0));
                }
                line.push_back(to);
                line = clean_pair_polyline(line);
                if (line.size() <= 2) continue;
                const std::size_t mark = world.mark();
                world.remove(run[slot]);
                std::vector<std::size_t> laid;
                double total = 0.0;
                bool clear = true;
                for (std::size_t point = 0; clear && point + 1 < line.size(); ++point) {
                    if (length_of(line[point], line[point + 1]) < constants::min_pair_segment.value) continue;
                    const Item piece{ItemKind::track, straight.net, straight.first, straight.last, capsule(line[point], line[point + 1], straight.shape.radius), 0, {}, 0};
                    clear = !world.conflict(piece) && !crosses_split(world.board(), piece);
                    if (!clear) break;
                    laid.push_back(world.add(piece));
                    total += length_of(line[point], line[point + 1]);
                }
                if (!clear || laid.size() <= 1) {
                    world.rollback(mark);
                    continue;
                }
                const auto place = std::find(items.begin(), items.end(), run[slot]);
                if (place != items.end()) {
                    const std::size_t where = static_cast<std::size_t>(place - items.begin());
                    items.erase(place);
                    items.insert(items.begin() + static_cast<std::ptrdiff_t>(where), laid.begin(), laid.end());
                }
                const auto trunk_place = std::find(trunk.begin(), trunk.end(), run[slot]);
                if (trunk_place != trunk.end()) {
                    const std::size_t trunk_where = static_cast<std::size_t>(trunk_place - trunk.begin());
                    trunk.erase(trunk_place);
                    trunk.insert(trunk.begin() + static_cast<std::ptrdiff_t>(trunk_where), laid.begin(), laid.end());
                }
                const double added = total - span;
                length += added;
                result.bumps += count;
                out_delta = added;
                return true;
            }
        }
        return false;
    };
    struct Score {
        double abs_gap = 0.0;
        double peak_phase = 0.0;
    };
    const auto better_score = [&](const Score& a, const Score& b) {
        const bool a_ok = a.abs_gap <= limit;
        const bool b_ok = b.abs_gap <= limit;
        if (a_ok != b_ok) return a_ok;
        if (!a_ok) return a.abs_gap < b.abs_gap;
        const bool a_phase = a.peak_phase <= limit;
        const bool b_phase = b.peak_phase <= limit;
        if (a_phase != b_phase) return a_phase;
        if (std::abs(a.peak_phase - b.peak_phase) > 1.0) return a.peak_phase < b.peak_phase;
        return a.abs_gap < b.abs_gap;
    };
    const auto run_single = [&](std::size_t cap) -> Score {
        restore();
        double gap = orig_gap;
        double near_rem = near_skew ? *near_skew : 0.0;
        if (std::abs(gap) <= target) return {std::abs(gap), near_skew ? std::max(std::abs(near_rem), std::abs(gap)) : std::abs(gap)};
        const bool lengthen_first = gap < 0.0;
        const bool from_near = lengthen_first == first_short_at_near;
        for (std::size_t step = 0; step < result.runs.size() && std::abs(gap) > target / 2.0; ++step) {
            const std::size_t run_index = from_near ? step : result.runs.size() - 1 - step;
            double added = 0.0;
            if (bump_run(run_index, lengthen_first, from_near, cap, std::abs(gap) - target / 2.0, added)) {
                const double signed_added = lengthen_first ? added : -added;
                gap += signed_added;
                if (from_near && step == 0) near_rem += signed_added;
            }
        }
        return {std::abs(gap), near_skew ? std::max(std::abs(near_rem), std::abs(gap)) : std::abs(gap)};
    };
    const auto run_local = [&](std::size_t cap) -> Score {
        restore();
        double gap = orig_gap;
        double near_rem = *near_skew;
        std::vector<char> used(result.runs.size(), 0);
        const std::size_t near_end = result.runs.size() - 1;
        for (std::size_t step = 0; step < near_end && std::abs(near_rem) > target / 2.0; ++step) {
            const bool near_first = near_rem < 0.0;
            double added = 0.0;
            if (bump_run(step, near_first, true, cap, std::abs(near_rem), added)) {
                used[step] = 1;
                const double signed_added = near_first ? added : -added;
                near_rem += signed_added;
                gap += signed_added;
            }
        }
        if (std::abs(gap) > target / 2.0) {
            const bool far_first = gap < 0.0;
            for (std::size_t step = result.runs.size(); step-- > 0 && std::abs(gap) > target / 2.0;) {
                if (used[step]) continue;
                double added = 0.0;
                if (bump_run(step, far_first, false, cap, std::abs(gap) - target / 2.0, added)) {
                    used[step] = 1;
                    gap += far_first ? added : -added;
                }
            }
        }
        return {std::abs(gap), std::max(std::abs(near_rem), std::abs(gap))};
    };
    std::vector<std::size_t> tiers{1};
    if (soft_cap > 1) tiers.push_back(soft_cap);
    if (max_mult > soft_cap) tiers.push_back(max_mult);
    Score best_score{std::abs(orig_gap), near_skew ? std::max(std::abs(*near_skew), std::abs(orig_gap)) : std::abs(orig_gap)};
    std::size_t best_cap = 0;
    bool best_local = false;
    std::size_t last_cap = 0;
    bool last_local = false;
    for (const std::size_t cap : tiers) {
        if (can_local) {
            const Score local_score = run_local(cap);
            last_cap = cap;
            last_local = true;
            if (better_score(local_score, best_score)) {
                best_score = local_score;
                best_cap = cap;
                best_local = true;
            }
            if (best_score.abs_gap <= target && best_score.peak_phase <= limit) return;
        }
        if (std::abs(orig_gap) > target) {
            const Score single_score = run_single(cap);
            last_cap = cap;
            last_local = false;
            if (better_score(single_score, best_score)) {
                best_score = single_score;
                best_cap = cap;
                best_local = false;
            }
            if (best_score.abs_gap <= target && (!can_local || best_score.peak_phase <= limit)) return;
        }
    }
    if (best_cap == 0) {
        restore();
        return;
    }
    if (best_cap != last_cap || best_local != last_local) {
        if (best_local) run_local(best_cap);
        else run_single(best_cap);
    }
}

PairResult route_pair(World& world, const SearchSetup& setup, int first, int second, const PairEnds& ends) {
    PairResult result;
    const Board& board = world.board();
    const NetClass& entry = board.rules.classes[board.nets[static_cast<std::size_t>(first)].net_class];
    if (entry.pair_width <= 0 || entry.pair_gap <= 0) {
        result.why = "its class states no pair width and gap";
        return result;
    }
    const Item& near_one = world.item(ends.near_first.front());
    const Item& near_two = world.item(ends.near_second.front());
    const Item& far_one = world.item(ends.far_first.front());
    const Item& far_two = world.item(ends.far_second.front());
    const auto reached = [&](const Item& one, const Item& two) {
        std::vector<std::size_t> layers;
        for (std::size_t on = std::max(one.first, two.first); on <= std::min(one.last, two.last); ++on)
            if (board.routable(first, on)) layers.push_back(on);
        return layers;
    };
    const std::vector<std::size_t> near_layers = reached(near_one, near_two), far_layers = reached(far_one, far_two);
    if (near_layers.empty() || far_layers.empty()) {
        result.why = "the two pads at one end share no signal layer";
        return result;
    }
    const auto tip = [&](const std::vector<std::size_t>& items) {
        const Point pad = centre_of(world.item(items.front()));
        Point best = pad;
        for (const std::size_t id : items) {
            const Item& item = world.item(id);
            if (item.kind != ItemKind::track) continue;
            for (std::size_t corner = 0; corner < item.shape.count; ++corner)
                if (length_of(pad, item.shape.core[corner]) > length_of(pad, best)) best = item.shape.core[corner];
        }
        return best;
    };
    const PairTips tips{
        ends.near_first_tip ? *ends.near_first_tip : tip(ends.near_first),
        ends.near_second_tip ? *ends.near_second_tip : tip(ends.near_second),
        ends.far_first_tip ? *ends.far_first_tip : tip(ends.far_first),
        ends.far_second_tip ? *ends.far_second_tip : tip(ends.far_second)};
    const auto mid_of = [&](const std::vector<std::size_t>& a, const std::vector<std::size_t>& b) {
        const Point pa = centre_of(world.item(a.front())), pb = centre_of(world.item(b.front()));
        return Point{(pa.x + pb.x) / 2, (pa.y + pb.y) / 2};
    };
    const auto gate_of = [&](const std::vector<std::size_t>& first_items, const std::vector<std::size_t>& second_items, Point opposite_mid) {
        PairGate gate;
        const auto lane_of = [&](int net, const std::vector<std::size_t>& items) -> const Lane* {
            for (const Lane& lane : setup.lanes)
                if (lane.net == net && std::find(items.begin(), items.end(), lane.stub) != items.end()) return &lane;
            return nullptr;
        };
        const Lane* one = lane_of(first, first_items);
        const Lane* two = lane_of(second, second_items);
        if (one == nullptr || two == nullptr || one->layer != two->layer) return gate;
        const auto outer_of = [](const Lane& lane) {
            return Point{lane.mouth.x == lane.box.x0 ? lane.box.x1 : lane.mouth.x == lane.box.x1 ? lane.box.x0 : lane.mouth.x,
                         lane.mouth.y == lane.box.y0 ? lane.box.y1 : lane.mouth.y == lane.box.y1 ? lane.box.y0 : lane.mouth.y};
        };
        const auto sign = [](Nm value) { return value > 0 ? Nm{1} : value < 0 ? Nm{-1} : Nm{0}; };
        const Point one_out = outer_of(*one), two_out = outer_of(*two);
        const Point way{sign(one_out.x - one->mouth.x), sign(one_out.y - one->mouth.y)};
        if (way.x != sign(two_out.x - two->mouth.x) || way.y != sign(two_out.y - two->mouth.y) || (way.x != 0) == (way.y != 0)) return gate;
        const Point first_pad = centre_of(world.item(first_items.front())), second_pad = centre_of(world.item(second_items.front()));
        const Point near_mid{(first_pad.x + second_pad.x) / 2, (first_pad.y + second_pad.y) / 2};
        const Point mouth{(one_out.x + two_out.x) / 2 + way.x * setup.pitch, (one_out.y + two_out.y) / 2 + way.y * setup.pitch};
        const double spent = length_of(near_mid, mouth);
        const Nm past = static_cast<Nm>(std::llround(std::clamp(constants::breakout_reach.value - spent, 0.0, constants::pair_reach.value)));
        gate.inner = {(one->mouth.x + two->mouth.x) / 2, (one->mouth.y + two->mouth.y) / 2};
        gate.outer = {mouth.x + way.x * past, mouth.y + way.y * past};
        const __int128 toward = static_cast<__int128>(way.x) * (opposite_mid.x - near_mid.x) + static_cast<__int128>(way.y) * (opposite_mid.y - near_mid.y);
        if (toward < 0) return gate;
        const Shape between = capsule(first_pad, second_pad, 0);
        for (const Item& item : board.fixed)
            if (item.kind == ItemKind::pad && item.net != first && item.net != second && item.first <= one->layer && one->layer <= item.last && touching(between, item.shape)) return gate;
        gate.held = true;
        const auto stretched = [&](Box box) {
            if (way.x != 0) {
                box.x0 = std::min(box.x0, gate.outer.x);
                box.x1 = std::max(box.x1, gate.outer.x);
            } else {
                box.y0 = std::min(box.y0, gate.outer.y);
                box.y1 = std::max(box.y1, gate.outer.y);
            }
            return box;
        };
        gate.first_lane = stretched(one->box);
        gate.second_lane = stretched(two->box);
        return gate;
    };
    const Point near_mid = mid_of(ends.near_first, ends.near_second), far_mid = mid_of(ends.far_first, ends.far_second);
    PairGate near_gate = gate_of(ends.near_first, ends.near_second, far_mid), far_gate = gate_of(ends.far_first, ends.far_second, near_mid);
    const Nm reach = static_cast<Nm>(constants::pair_reach.value);
    const ViaKind& drilled = board.rules.vias[entry.via];
    const Nm apart_by = std::max({drilled.pad + entry.clearance, drilled.drill + board.rules.hole_spacing, (drilled.drill + drilled.pad) / 2 + board.rules.hole_clearance}) +
                        static_cast<Nm>(constants::pair_via_margin.value);
    PairShape shape;
    shape.partner = second;
    shape.half = entry.pair_width + entry.pair_gap / 2;
    shape.track_half = entry.pair_width / 2;
    shape.offset = (entry.pair_width + entry.pair_gap) / 2;
    shape.via_half = (apart_by + drilled.pad) / 2;
    shape.via_drill = drilled.drill + apart_by;
    shape.via_apart = apart_by;
    shape.via_run = drilled.pad + entry.clearance;
    SearchSetup spine_setup = setup;
    std::vector<Point> hard_spurned = setup.spurned;
    std::vector<Point> soft_spurned;
    std::vector<Point> detour_spurned;
    bool saw_detour_exceeded = false;
    bool unguided_after_exhaust = false;
    bool high_greed_retried = false;
    std::string last_why;
    std::size_t total_opened = 0;
    const std::size_t max_tries = static_cast<std::size_t>(constants::spine_retries.value);
    const double max_detour_cap = 2.0 * constants::breakout_reach.value * pair_breakout_detour_headroom.value;
    for (std::size_t attempt = 0; attempt < max_tries + (saw_detour_exceeded ? std::size_t{1} : std::size_t{0}); ++attempt) {
        const bool extra_detour_try = attempt >= max_tries;
        const bool final_try = attempt + 1 == max_tries;
        const double breakout_cap = extra_detour_try ? max_detour_cap : (final_try ? 2.0 * constants::breakout_reach.value : constants::breakout_reach.value);
        spine_setup.spurned = hard_spurned;
        if (!extra_detour_try) {
            if (!final_try) spine_setup.spurned.insert(spine_setup.spurned.end(), soft_spurned.begin(), soft_spurned.end());
            spine_setup.spurned.insert(spine_setup.spurned.end(), detour_spurned.begin(), detour_spurned.end());
        } else {
            spine_setup.guide = nullptr;
        }
        if (spine_setup.guide != nullptr) {
            spine_setup.budget = std::min(setup.budget, static_cast<std::size_t>(guided_spine_budget_cap.value));
        } else if (unguided_after_exhaust) {
            spine_setup.budget = std::min(setup.budget, static_cast<std::size_t>(unguided_spine_budget_cap.value));
        } else {
            spine_setup.budget = setup.budget;
        }
        result = {};
        const SearchResult spine = find_spine(world, spine_setup, first, shape, near_layers, far_layers, tips, near_gate, far_gate, reach);
        total_opened += spine.opened;
        result.opened = total_opened;
        if (!spine.path || spine.path->items.empty()) {
            if (spine_setup.guide != nullptr && !final_try && !extra_detour_try) {
                spine_setup.guide = nullptr;
                if (spine.exhausted) {
                    unguided_after_exhaust = true;
                    spine_setup.greed = std::max(spine_setup.greed, unguided_spine_greed.value);
                }
                continue;
            }
            if (spine.exhausted && !high_greed_retried && spine_setup.greed < unguided_spine_greed.value && !final_try && !extra_detour_try) {
                high_greed_retried = true;
                unguided_after_exhaust = true;
                spine_setup.greed = unguided_spine_greed.value;
                continue;
            }
            if (!spine.exhausted && (near_gate.held || far_gate.held) && !final_try && !extra_detour_try) {
                if (near_gate.held && spine.note.find("first") != std::string::npos) near_gate.held = false;
                else if (far_gate.held && spine.note.find("far") != std::string::npos) far_gate.held = false;
                else {
                    near_gate.held = false;
                    far_gate.held = false;
                }
                continue;
            }
            if (!soft_spurned.empty() && !final_try && !extra_detour_try) {
                soft_spurned.clear();
                attempt = max_tries - 2;
                continue;
            }
            if (saw_detour_exceeded && !extra_detour_try) continue;
            result.why = last_why.empty()
                             ? (spine.exhausted ? "search budget spent on the coupled run" : "no room for the coupled run" + (spine.note.empty() ? std::string() : " (" + spine.note + ")"))
                             : last_why;
            return result;
        }
        struct Leg {
            std::size_t layer = 0;
            bool flipped = false;
            std::vector<Point> points;
        };
        std::vector<Leg> legs;
        for (const Item& item : spine.path->items) {
            if (item.kind == ItemKind::via) {
                legs.push_back({0, item.guard != 0, {}});
                continue;
            }
            if (legs.empty() || legs.back().points.empty()) {
                if (legs.empty()) legs.push_back({});
                legs.back().layer = item.first;
                legs.back().points.push_back(item.shape.core[0]);
            }
            const Point next = item.shape.core[item.shape.count > 1 ? 1 : 0];
            std::vector<Point>& points = legs.back().points;
            if (next == points.back()) continue;
            if (points.size() > 1) {
                const Point before = points[points.size() - 2], last = points.back();
                const Nm turn = (last.x - before.x) * (next.y - last.y) - (last.y - before.y) * (next.x - last.x);
                const Nm ahead = (last.x - before.x) * (next.x - last.x) + (last.y - before.y) * (next.y - last.y);
                if (turn == 0 && ahead > 0) {
                    points.back() = next;
                    continue;
                }
            }
            points.push_back(next);
        }
        bool short_leg = false;
        for (std::size_t index = 0; index < legs.size(); ++index)
            if (legs[index].points.size() < 2) short_leg = true;
        if (short_leg) {
            result.why = "a stretch of the coupled run between two layer changes is too short to lay";
            return result;
        }
        const double away = static_cast<double>(entry.pair_width + entry.pair_gap) / 2;
        const std::vector<Point>& opening = legs.front().points;
        const std::vector<Point>& closing = legs.back().points;
        std::vector<double> signs(legs.size(), 0);
        signs[0] = side_of(unit(opening[0], opening[1]), tips.near_first, tips.near_second) > 0 ? 1 : -1;
        for (std::size_t index = 1; index < legs.size(); ++index) {
            signs[index] = legs[index].flipped ? -signs[index - 1] : signs[index - 1];
            if (!legs[index].flipped) {
                const std::vector<Point>& before = legs[index - 1].points;
                const Spot in = unit(before[before.size() - 2], before.back()), out = unit(legs[index].points[0], legs[index].points[1]);
                if (in.x * out.x + in.y * out.y < -1.0 / 2) signs[index] = -signs[index];
            }
        }
        const double start_side = side_of(unit(opening[0], opening[1]), tips.near_first, tips.near_second);
        const double end_side = side_of(unit(closing[closing.size() - 2], closing.back()), tips.far_first, tips.far_second);
        const double closing_sign = signs.back();
        if (start_side == 0 || end_side == 0 || (closing_sign > 0) != (end_side > 0)) {
            last_why = "the pair would have to cross itself to reach its far pads";
            hard_spurned.push_back(closing.back());
            continue;
        }
        const std::size_t mark = world.mark();
        const auto fail = [&](const std::string& why) {
            world.rollback(mark);
            result = {};
            result.opened = total_opened;
            result.why = why;
            return result;
        };
        std::string blocked;
        const auto can_lay = [&](const Item& item, bool check_pour) {
            if (item.kind == ItemKind::track && crosses_split(board, item)) {
                blocked = " (track crosses a split in its reference plane)";
                return false;
            }
            const Nm vip_inset = spine_setup.strict_dam ? static_cast<Nm>(constants::vip_edge_inset.value) : Nm{0};
            if (item.kind == ItemKind::via && !world.has_pad_mask_dam(item, static_cast<Nm>(constants::pad_mask_dam.value), vip_inset)) {
                blocked = " (via at " + std::to_string(layout::to_mm(item.shape.core[0].x)) + "," + std::to_string(layout::to_mm(item.shape.core[0].y)) +
                          " leaves insufficient solder mask dam to an SMD pad)";
                return false;
            }
            if (check_pour && item.kind == ItemKind::via && !world.pours_admit(item)) {
                blocked = " (via at " + std::to_string(layout::to_mm(item.shape.core[0].x)) + "," + std::to_string(layout::to_mm(item.shape.core[0].y)) +
                          " would leave a pour narrower than its current needs)";
                return false;
            }
            if (const auto hit = world.conflict(item)) {
                const Box at = item.shape.bound();
                blocked = std::string(" (") + kind_name(item.kind) + " at " + std::to_string(layout::to_mm((at.x0 + at.x1) / 2)) + "," + std::to_string(layout::to_mm((at.y0 + at.y1) / 2)) +
                          " on " + board.rules.layers[item.first].name + " against " +
                          (hit->edge ? std::string("the board edge")
                                     : std::string(kind_name(world.item(hit->item).kind)) + " " + world.item(hit->item).owner + " of " +
                                           (world.item(hit->item).net == no_net ? std::string("no net") : board.nets[static_cast<std::size_t>(world.item(hit->item).net)].name) +
                                           " at " + std::to_string(layout::to_mm(centre_of(world.item(hit->item)).x)) + "," + std::to_string(layout::to_mm(centre_of(world.item(hit->item)).y))) +
                          ")";
                return false;
            }
            return true;
        };
        const auto lay = [&](const Item& item, std::vector<std::size_t>& items) {
            if (!can_lay(item, true)) return false;
            items.push_back(world.add(item));
            return true;
        };
        const auto lay_via_pair = [&](const Item& first_v, std::vector<std::size_t>& first_items, const Item& second_v, std::vector<std::size_t>& second_items) {
            if (!can_lay(first_v, false) || !can_lay(second_v, false)) return false;
            if (!world.via_connects_plane(first_v) || !world.via_connects_plane(second_v) || !world.pours_admit_group({first_v, second_v})) {
                blocked = " (via at " + std::to_string(layout::to_mm(first_v.shape.core[0].x)) + "," + std::to_string(layout::to_mm(first_v.shape.core[0].y)) +
                          " would leave a pour narrower than its current needs)";
                return false;
            }
            first_items.push_back(world.add(first_v));
            if (!can_lay(second_v, false)) return false;
            second_items.push_back(world.add(second_v));
            return true;
        };
        Point first_start, second_start, first_end, second_end;
        Point first_start_next, second_start_next, first_end_prev, second_end_prev;
        std::optional<std::pair<Point, Point>> landing;
        std::optional<Point> failed_hub;
        bool laid_spine = true;
        std::string spine_why;
        for (std::size_t index = 0; index < legs.size(); ++index) {
            const Leg& leg = legs[index];
            const double sign = signs[index];
            std::vector<Point> first_line = offset(leg.points, sign * away), second_line = offset(leg.points, -sign * away);
            const Nm pair_half = (std::max(entry.pair_width, board.rules.least_track) + 1) / 2;
            const double fan = std::max(0.0, static_cast<double>(apart_by) / 2 - away);
            const double need_via_clear = static_cast<double>(std::max(drilled.pad / 2 + entry.clearance, drilled.drill / 2 + board.rules.hole_clearance) + pair_half + static_cast<Nm>(constants::pair_via_margin.value));
            double fan_out = fan;
            if (landing && first_line.size() >= 2) {
                const Spot fwd = unit(leg.points[0], leg.points[1]);
                const Point hub_in = leg.points.front();
                const double p1 = fwd.x * static_cast<double>(landing->first.x - hub_in.x) + fwd.y * static_cast<double>(landing->first.y - hub_in.y);
                const double p2 = fwd.x * static_cast<double>(landing->second.x - hub_in.x) + fwd.y * static_cast<double>(landing->second.y - hub_in.y);
                const double l1 = std::abs(-fwd.y * static_cast<double>(landing->first.x - hub_in.x) + fwd.x * static_cast<double>(landing->first.y - hub_in.y));
                const double l2 = std::abs(-fwd.y * static_cast<double>(landing->second.x - hub_in.x) + fwd.x * static_cast<double>(landing->second.y - hub_in.y));
                const double fwd_proj = std::max(0.0, std::max(p1, p2));
                const double lat_out = std::max(0.0, std::max(l1, l2) - away);
                const double cross_perp_out = std::min(l1, l2) + away;
                const double clear_out = cross_perp_out < need_via_clear
                                             ? std::sqrt(need_via_clear * need_via_clear - cross_perp_out * cross_perp_out) + constants::pair_via_margin.value
                                             : 0.0;
                fan_out = std::max({fan, fwd_proj + lat_out, fwd_proj + clear_out});
            }
            if (landing && fan_out > 0 && first_line.size() >= 2 &&
                length_of(first_line[0], first_line[1]) > fan_out + constants::min_pair_segment.value &&
                length_of(second_line[0], second_line[1]) > fan_out + constants::min_pair_segment.value) {
                const Spot fwd = unit(leg.points[0], leg.points[1]);
                const Point shift{static_cast<Nm>(std::llround(fwd.x * fan_out)), static_cast<Nm>(std::llround(fwd.y * fan_out))};
                first_line[0] = {first_line[0].x + shift.x, first_line[0].y + shift.y};
                second_line[0] = {second_line[0].x + shift.x, second_line[0].y + shift.y};
            }
            double fan_in = fan;
            if (index + 1 < legs.size() && first_line.size() >= 2) {
                const Spot back_dir = unit(leg.points[leg.points.size() - 2], leg.points.back());
                const Spot next_dir = unit(legs[index + 1].points[0], legs[index + 1].points[1]);
                double nx = -back_dir.y, ny = back_dir.x;
                if (std::abs(back_dir.x * next_dir.x + back_dir.y * next_dir.y) < 1.0 / 2 / 2) {
                    const double flip_sign = signs[index + 1] != signs[index] ? 1.0 : -1.0;
                    const double bx = -back_dir.y + flip_sign * next_dir.y, by = back_dir.x - flip_sign * next_dir.x;
                    const double blen = std::hypot(bx, by);
                    if (blen > 0) {
                        nx = bx / blen;
                        ny = by / blen;
                    }
                }
                const double half_apart = static_cast<double>(apart_by) / 2.0;
                const double back_proj = std::abs(nx * back_dir.x + ny * back_dir.y) * half_apart;
                const double perp_via = std::abs(-back_dir.y * nx + back_dir.x * ny) * half_apart;
                const double lat_in = std::max(0.0, perp_via - away);
                const double cross_perp_in = perp_via + away;
                const double clear_in = cross_perp_in < need_via_clear
                                            ? std::sqrt(need_via_clear * need_via_clear - cross_perp_in * cross_perp_in) + constants::pair_via_margin.value
                                            : 0.0;
                fan_in = std::max({fan, back_proj + lat_in, back_proj + clear_in});
            }
            if (index + 1 < legs.size() && fan_in > 0 && first_line.size() >= 2 &&
                length_of(first_line[first_line.size() - 2], first_line.back()) > fan_in + constants::min_pair_segment.value &&
                length_of(second_line[second_line.size() - 2], second_line.back()) > fan_in + constants::min_pair_segment.value) {
                const Spot back_dir = unit(leg.points[leg.points.size() - 2], leg.points.back());
                const Point shift{static_cast<Nm>(std::llround(back_dir.x * fan_in)), static_cast<Nm>(std::llround(back_dir.y * fan_in))};
                first_line.back() = {first_line.back().x - shift.x, first_line.back().y - shift.y};
                second_line.back() = {second_line.back().x - shift.x, second_line.back().y - shift.y};
            }
            const auto track = [&](int net, Point a, Point b) { return Item{ItemKind::track, net, leg.layer, leg.layer, capsule(a, b, pair_half), 0, {}, 0}; };
            if (index == 0) {
                first_start = first_line.front();
                second_start = second_line.front();
                first_start_next = first_line[1];
                second_start_next = second_line[1];
            }
            if (landing) {
                std::vector<Point> out_first = via_lead_points(first_line.front(), first_line[1], landing->first, landing->second, need_via_clear);
                std::vector<Point> out_second = via_lead_points(second_line.front(), second_line[1], landing->second, landing->first, need_via_clear);
                std::reverse(out_first.begin(), out_first.end());
                std::reverse(out_second.begin(), out_second.end());
                bool out_fold = false, out_acute = false;
                for (std::size_t k = 0; k + 1 < out_first.size(); ++k)
                    if (segment_folds_on_stubs(world, out_first[k], out_first[k + 1], leg.layer, ends.near_first, ends.far_first)) out_fold = true;
                for (std::size_t k = 0; k + 1 < out_second.size(); ++k)
                    if (segment_folds_on_stubs(world, out_second[k], out_second[k + 1], leg.layer, ends.near_second, ends.far_second)) out_fold = true;
                if (out_fold) {
                    laid_spine = false;
                    failed_hub = leg.points.front();
                    spine_why = "the pair folds back acutely onto an existing stub where it leaves its vias";
                    break;
                }
                if (dot128(first_line.front(), out_first[out_first.size() - 2], first_line[1]) > 0 ||
                    dot128(second_line.front(), out_second[out_second.size() - 2], second_line[1]) > 0) out_acute = true;
                if (out_acute) {
                    laid_spine = false;
                    failed_hub = leg.points.front();
                    spine_why = "the pair turns acutely where it leaves its vias";
                    break;
                }
                bool out_laid = true;
                for (std::size_t k = 0; out_laid && k + 1 < out_first.size(); ++k)
                    if (!lay(track(first, out_first[k], out_first[k + 1]), result.first_items)) out_laid = false;
                for (std::size_t k = 0; out_laid && k + 1 < out_second.size(); ++k)
                    if (!lay(track(second, out_second[k], out_second[k + 1]), result.second_items)) out_laid = false;
                if (!out_laid) {
                    laid_spine = false;
                    failed_hub = leg.points.front();
                    spine_why = "the pair does not clear its neighbours where it leaves its vias" + blocked;
                    break;
                }
            }
            for (std::size_t point = 0; point + 1 < first_line.size(); ++point) {
                if (!lay(track(first, first_line[point], first_line[point + 1]), result.first_items) || !lay(track(second, second_line[point], second_line[point + 1]), result.second_items)) {
                    laid_spine = false;
                    spine_why = "the two coupled tracks do not clear their neighbours" + blocked;
                    break;
                }
                result.runs.push_back({result.first_items.back(), result.second_items.back()});
            }
            if (!laid_spine) break;
            first_end = first_line.back();
            second_end = second_line.back();
            first_end_prev = first_line[first_line.size() - 2];
            second_end_prev = second_line[second_line.size() - 2];
            if (index + 1 == legs.size()) break;
            const Spot heading = unit(leg.points[leg.points.size() - 2], leg.points.back());
            const Spot next_heading = unit(legs[index + 1].points[0], legs[index + 1].points[1]);
            double nx = -heading.y, ny = heading.x;
            if (std::abs(heading.x * next_heading.x + heading.y * next_heading.y) < 1.0 / 2 / 2) {
                const double flip_sign = signs[index + 1] != signs[index] ? 1.0 : -1.0;
                const double bx = -heading.y + flip_sign * next_heading.y, by = heading.x - flip_sign * next_heading.x;
                const double blen = std::hypot(bx, by);
                if (blen > 0) {
                    nx = bx / blen;
                    ny = by / blen;
                }
            }
            const double half = sign * static_cast<double>(apart_by) / 2;
            const Point hub = leg.points.back();
            const Point first_via{hub.x + static_cast<Nm>(std::llround(nx * half)), hub.y + static_cast<Nm>(std::llround(ny * half))};
            const Point second_via{hub.x - static_cast<Nm>(std::llround(nx * half)), hub.y - static_cast<Nm>(std::llround(ny * half))};
            const std::vector<Point> in_first = via_lead_points(first_line.back(), first_line[first_line.size() - 2], first_via, second_via, need_via_clear);
            const std::vector<Point> in_second = via_lead_points(second_line.back(), second_line[second_line.size() - 2], second_via, first_via, need_via_clear);
            bool in_fold = false;
            for (std::size_t k = 0; k + 1 < in_first.size(); ++k)
                if (segment_folds_on_stubs(world, in_first[k], in_first[k + 1], leg.layer, ends.near_first, ends.far_first)) in_fold = true;
            for (std::size_t k = 0; k + 1 < in_second.size(); ++k)
                if (segment_folds_on_stubs(world, in_second[k], in_second[k + 1], leg.layer, ends.near_second, ends.far_second)) in_fold = true;
            if (in_fold) {
                laid_spine = false;
                failed_hub = hub;
                spine_why = "the pair folds back acutely onto an existing stub where it enters its vias";
                break;
            }
            if (dot128(first_line.back(), in_first[1], first_line[first_line.size() - 2]) > 0 ||
                dot128(second_line.back(), in_second[1], second_line[second_line.size() - 2]) > 0) {
                laid_spine = false;
                failed_hub = hub;
                spine_why = "the pair turns acutely where it enters its vias";
                break;
            }
            bool in_laid = true;
            for (std::size_t k = 0; in_laid && k + 1 < in_first.size(); ++k)
                if (!lay(track(first, in_first[k], in_first[k + 1]), result.first_items)) in_laid = false;
            for (std::size_t k = 0; in_laid && k + 1 < in_second.size(); ++k)
                if (!lay(track(second, in_second[k], in_second[k + 1]), result.second_items)) in_laid = false;
            if (!in_laid || !lay_via_pair(via(board, first, first_via), result.first_items, via(board, second, second_via), result.second_items)) {
                laid_spine = false;
                failed_hub = hub;
                spine_why = "no room for the pair's two vias side by side" + blocked;
                break;
            }
            landing = std::make_pair(first_via, second_via);
            ++result.vias;
        }
        if (!laid_spine) {
            world.rollback(mark);
            last_why = spine_why;
            if (!final_try && !extra_detour_try) {
                hard_spurned.push_back(failed_hub ? *failed_hub : (legs.size() > 1 ? legs.front().points.back() : opening.front()));
                continue;
            }
            if (saw_detour_exceeded && !extra_detour_try) {
                hard_spurned.push_back(failed_hub ? *failed_hub : (legs.size() > 1 ? legs.front().points.back() : opening.front()));
                continue;
            }
            return fail(spine_why);
        }
        result.first_trunk = result.first_items;
        result.second_trunk = result.second_items;
        std::string stuck;
        bool tight_exceeded = false;
        bool headroom_exceeded = false;
        std::vector<double> joined;
        SearchSetup own = setup;
        own.guide = nullptr;
        own.lanes.erase(std::remove_if(own.lanes.begin(), own.lanes.end(), [&](const Lane& lane) { return lane.net == first || lane.net == second; }), own.lanes.end());
        const auto join = [&](int net, const std::vector<std::size_t>& pads, Point anchor, Point trunk_next, std::size_t on, std::vector<std::size_t>& items) {
            const auto has_cross_layer_hairpin = [&](const Path& path) {
                const double cos_lim = pair_breakout_hairpin_cos.value;
                for (std::size_t idx = 0; idx < path.items.size(); ++idx) {
                    if (path.items[idx].kind != ItemKind::via) continue;
                    const Point vc = path.items[idx].shape.core[0];
                    bool has_in = false, has_out = false;
                    Point in_from{}, out_to{};
                    std::size_t in_layer = on, out_layer = on;
                    for (std::size_t p = idx; p > 0; --p) {
                        const Item& prev = path.items[p - 1];
                        if (prev.kind == ItemKind::via) break;
                        if (prev.kind == ItemKind::track && prev.shape.count >= 2 && prev.shape.core[0] != prev.shape.core[1]) {
                            in_from = prev.shape.core[1] == vc ? prev.shape.core[0] : prev.shape.core[1];
                            in_layer = prev.first;
                            has_in = in_from != vc;
                            break;
                        }
                    }
                    if (!has_in && idx == 0) {
                        for (const std::size_t pid : pads) {
                            const Item& stub = world.item(pid);
                            if (stub.kind != ItemKind::track || stub.shape.count < 2 || stub.shape.core[0] == stub.shape.core[1]) continue;
                            if (stub.shape.core[0] == vc || stub.shape.core[1] == vc) {
                                in_from = stub.shape.core[1] == vc ? stub.shape.core[0] : stub.shape.core[1];
                                in_layer = stub.first;
                                has_in = in_from != vc;
                                break;
                            }
                        }
                    }
                    for (std::size_t n = idx + 1; n < path.items.size(); ++n) {
                        const Item& nxt = path.items[n];
                        if (nxt.kind == ItemKind::via) break;
                        if (nxt.kind == ItemKind::track && nxt.shape.count >= 2 && nxt.shape.core[0] != nxt.shape.core[1]) {
                            out_to = nxt.shape.core[0] == vc ? nxt.shape.core[1] : nxt.shape.core[0];
                            out_layer = nxt.first;
                            has_out = out_to != vc;
                            break;
                        }
                    }
                    if (!has_out && vc == anchor && trunk_next != anchor) {
                        out_to = trunk_next;
                        out_layer = on;
                        has_out = true;
                    }
                    if (!has_in || !has_out || in_layer == out_layer) continue;
                    const double la = length_of(in_from, vc), lb = length_of(vc, out_to);
                    if (la <= 0.0 || lb <= 0.0) continue;
                    const double fold_cos = (static_cast<double>(in_from.x - vc.x) * static_cast<double>(out_to.x - vc.x) +
                                             static_cast<double>(in_from.y - vc.y) * static_cast<double>(out_to.y - vc.y)) /
                                            (la * lb);
                    if (fold_cos > cos_lim) return true;
                }
                return false;
            };
            enum class BreakoutFail { none, detour, hairpin, exit_fold, trunk_fold, copper };
            const auto validate_path = [&](const Path& path, std::string& reason, bool track_detour) -> BreakoutFail {
                if (path.length > breakout_cap) {
                    if (track_detour) {
                        if (path.length <= 2.0 * constants::breakout_reach.value) tight_exceeded = true;
                        else if (path.length <= max_detour_cap) headroom_exceeded = true;
                    }
                    reason = world.item(pads.front()).owner + " (uncoupled breakout detour exceeds limit)";
                    return BreakoutFail::detour;
                }
                if (has_cross_layer_hairpin(path)) {
                    reason = world.item(pads.front()).owner + " (breakout folds back across a via)";
                    return BreakoutFail::hairpin;
                }
                for (auto it = path.items.begin(); it != path.items.end(); ++it) {
                    if (it->kind != ItemKind::track || it->shape.count < 2 || it->shape.core[0] == it->shape.core[1]) continue;
                    if (folds_back_on(world, it->shape.core[0], it->shape.core[1], it->first, pads)) {
                        reason = world.item(pads.front()).owner + " (breakout folds back acutely onto its exit stub)";
                        return BreakoutFail::exit_fold;
                    }
                    break;
                }
                for (auto it = path.items.rbegin(); it != path.items.rend(); ++it) {
                    if (it->kind != ItemKind::track || it->shape.count < 2 || it->shape.core[0] == it->shape.core[1]) continue;
                    const Point prev = it->shape.core[0], tip_pt = it->shape.core[1];
                    const double tx = static_cast<double>(trunk_next.x - anchor.x), ty = static_cast<double>(trunk_next.y - anchor.y);
                    const double bx = static_cast<double>(prev.x - tip_pt.x), by = static_cast<double>(prev.y - tip_pt.y);
                    if (bx * tx + by * ty > 0) {
                        reason = world.item(pads.front()).owner + " (breakout folds back acutely onto the coupled trunk)";
                        return BreakoutFail::trunk_fold;
                    }
                    break;
                }
                for (const Item& item : path.items) {
                    if (item.kind == ItemKind::track && crosses_split(board, item)) {
                        reason = world.item(pads.front()).owner + " (track crosses a split in its reference plane)";
                        return BreakoutFail::copper;
                    }
                    if (item.kind == ItemKind::via && !world.pours_admit(item)) {
                        reason = world.item(pads.front()).owner + " (its via at " + std::to_string(layout::to_mm(item.shape.core[0].x)) + "," + std::to_string(layout::to_mm(item.shape.core[0].y)) +
                                 " would leave a pour narrower than its current needs)";
                        return BreakoutFail::copper;
                    }
                    if (const auto hit = world.conflict(item)) {
                        reason = world.item(pads.front()).owner + " (its track would touch " + (hit->edge ? std::string("the board edge") : std::string(kind_name(world.item(hit->item).kind)) + " " + world.item(hit->item).owner) + ")";
                        return BreakoutFail::copper;
                    }
                }
                return BreakoutFail::none;
            };
            const auto commit_path = [&](const Path& path) {
                for (const Item& item : path.items) items.push_back(world.add(item));
                result.loose_length += path.length;
                joined.push_back(path.length);
                return true;
            };
            const double away = length_of(centre_of(world.item(pads.front())), anchor);
            const std::size_t scaled_budget = std::max(static_cast<std::size_t>(pair_breakout_budget_floor.value),
                                                       static_cast<std::size_t>(std::llround(static_cast<double>(own.budget) * away / pair_breakout_budget_span.value)));
            SearchSetup leg_setup = own;
            leg_setup.budget = std::min(own.budget, scaled_budget);
            const bool same_layer_pads = !pads.empty() && std::all_of(pads.begin(), pads.end(), [&](const std::size_t pid) {
                const Item& pad = world.item(pid);
                return pad.first <= on && on <= pad.last && pad.first == pad.last;
            });
            if (same_layer_pads) leg_setup.via = static_cast<Nm>(std::llround(static_cast<double>(leg_setup.via) * pair_breakout_same_layer_via_mult.value));
            SearchResult found = find_path_to(world, leg_setup, net, pads, anchor, on);
            total_opened += found.opened;
            result.opened = total_opened;
            if (!found.path) {
                stuck = world.item(pads.front()).owner + (found.exhausted ? " (search budget spent)" : " (walled in)") + " to " + std::to_string(layout::to_mm(anchor.x)) + "," +
                        std::to_string(layout::to_mm(anchor.y)) + " on " + board.rules.layers[on].name;
                return false;
            }
            const BreakoutFail primary_fail = validate_path(*found.path, stuck, true);
            if (primary_fail == BreakoutFail::none) return commit_path(*found.path);
            const Net& net_entry = board.nets[static_cast<std::size_t>(net)];
            const NetClass& net_cls = board.rules.classes[net_entry.net_class];
            const Nm tail_half = (std::max({board.rules.least_track, net_cls.track, net_entry.min_track, leg_setup.min_track}) + 1) / 2;
            SearchSetup retry_setup = leg_setup;
            retry_setup.budget = std::min(leg_setup.budget, static_cast<std::size_t>(pair_breakout_retry_budget.value));
            retry_setup.greed = std::max(retry_setup.greed, unguided_spine_greed.value);
            retry_setup.margin = std::min(retry_setup.margin, static_cast<Nm>(constants::breakout_reach.value));
            retry_setup.margin_rounds = 1;
            const std::size_t dir_count = compass_x.size();
            const std::size_t lead_attempts = static_cast<std::size_t>(pair_breakout_lead_attempts.value);
            const std::size_t lead_step = static_cast<std::size_t>(pair_breakout_lead_step.value);
            if (primary_fail == BreakoutFail::trunk_fold) {
                const double tx = static_cast<double>(trunk_next.x - anchor.x), ty = static_cast<double>(trunk_next.y - anchor.y);
                if (tx != 0.0 || ty != 0.0) {
                    const std::size_t trunk_h = snap_compass(tx, ty);
                    const std::size_t opp = (trunk_h + dir_count / 2) % dir_count;
                    std::array<std::size_t, 5> dirs{
                        opp, (opp + 1) % dir_count, (opp + dir_count - 1) % dir_count,
                        (trunk_h + 2) % dir_count, (trunk_h + dir_count - 2) % dir_count};
                    const Point pad_ref = centre_of(world.item(pads.front()));
                    std::sort(dirs.begin(), dirs.end(), [&](std::size_t lhs, std::size_t rhs) {
                        const Point pl{anchor.x + compass_x[lhs] * leg_setup.pitch, anchor.y + compass_y[lhs] * leg_setup.pitch};
                        const Point pr{anchor.x + compass_x[rhs] * leg_setup.pitch, anchor.y + compass_y[rhs] * leg_setup.pitch};
                        return length_of(pad_ref, pl) < length_of(pad_ref, pr);
                    });
                    for (std::size_t mult = 1; mult <= lead_attempts; ++mult) {
                        const Nm step = static_cast<Nm>(mult * lead_step) * leg_setup.pitch;
                        for (const std::size_t dir : dirs) {
                            const Point lead_pt{anchor.x + compass_x[dir] * step, anchor.y + compass_y[dir] * step};
                            const Item tail{ItemKind::track, net, on, on, capsule(lead_pt, anchor, tail_half), 0, {}, 0};
                            if (!within(tail.shape, board.outline, board.rules.edge_clearance) || crosses_split(board, tail) || world.conflict(tail)) continue;
                            SearchResult retry = find_path_to(world, retry_setup, net, pads, lead_pt, on);
                            total_opened += retry.opened;
                            result.opened = total_opened;
                            if (!retry.path || retry.path->items.empty()) continue;
                            const Item& last_it = retry.path->items.back();
                            bool end_ok = false;
                            if (last_it.kind == ItemKind::track) {
                                end_ok = last_it.shape.count >= 2 && last_it.shape.core[1] == lead_pt &&
                                         last_it.shape.core[0] != last_it.shape.core[1] &&
                                         dot128(lead_pt, last_it.shape.core[0], anchor) <= 0;
                            } else if (last_it.kind == ItemKind::via) {
                                end_ok = last_it.shape.core[0] == lead_pt;
                            }
                            if (!end_ok) continue;
                            retry.path->items.push_back(tail);
                            retry.path->length += length_of(lead_pt, anchor);
                            std::string retry_why;
                            if (validate_path(*retry.path, retry_why, false) == BreakoutFail::none) return commit_path(*retry.path);
                        }
                    }
                }
            } else if (primary_fail == BreakoutFail::exit_fold) {
                Point s0{};
                std::size_t s_layer = on;
                std::optional<Point> stub_other;
                Nm stub_half = 0;
                for (const Item& seg : found.path->items) {
                    if (seg.kind != ItemKind::track || seg.shape.count < 2 || seg.shape.core[0] == seg.shape.core[1]) continue;
                    s0 = seg.shape.core[0];
                    s_layer = seg.first;
                    const __int128 seg_dx = static_cast<__int128>(seg.shape.core[1].x) - s0.x;
                    const __int128 seg_dy = static_cast<__int128>(seg.shape.core[1].y) - s0.y;
                    for (const std::size_t pid : pads) {
                        const Item& stub = world.item(pid);
                        if (stub.kind != ItemKind::track || stub.first != s_layer || stub.shape.count < 2) continue;
                        const Point a = stub.shape.core[0], b = stub.shape.core[1];
                        if (a == b) continue;
                        if (s0 == a || s0 == b) {
                            const Point other = s0 == a ? b : a;
                            const __int128 stub_dx = static_cast<__int128>(s0.x) - other.x;
                            const __int128 stub_dy = static_cast<__int128>(s0.y) - other.y;
                            if (seg_dx * stub_dx + seg_dy * stub_dy < 0) {
                                stub_other = other;
                                stub_half = stub.shape.radius;
                                break;
                            }
                        }
                    }
                    break;
                }
                if (stub_other) {
                    const std::size_t out_h = snap_compass(static_cast<double>(s0.x - stub_other->x), static_cast<double>(s0.y - stub_other->y));
                    const std::array<std::size_t, 3> dirs{out_h, (out_h + 1) % dir_count, (out_h + dir_count - 1) % dir_count};
                    const Nm head_half = stub_half > 0 ? stub_half : tail_half;
                    for (std::size_t mult = 1; mult <= lead_attempts; ++mult) {
                        const Nm step = static_cast<Nm>(mult * lead_step) * leg_setup.pitch;
                        for (const std::size_t dir : dirs) {
                            const Point lead_start{s0.x + compass_x[dir] * step, s0.y + compass_y[dir] * step};
                            const Item head{ItemKind::track, net, s_layer, s_layer, capsule(s0, lead_start, head_half), 0, {}, 0};
                            if (!within(head.shape, board.outline, board.rules.edge_clearance) || crosses_split(board, head) || world.conflict(head)) continue;
                            const std::size_t head_mark = world.mark();
                            world.add(head);
                            const std::size_t tip_seed = world.add(Item{ItemKind::track, net, s_layer, s_layer, disc(lead_start, head_half), 0, {}, 0});
                            SearchResult retry = find_path_to(world, retry_setup, net, {tip_seed}, anchor, on);
                            world.rollback(head_mark);
                            total_opened += retry.opened;
                            result.opened = total_opened;
                            if (!retry.path || retry.path->items.empty()) continue;
                            const Item& first_it = retry.path->items.front();
                            bool start_ok = false;
                            if (first_it.kind == ItemKind::track) {
                                start_ok = first_it.shape.count >= 2 && first_it.shape.core[0] == lead_start &&
                                           first_it.shape.core[0] != first_it.shape.core[1] &&
                                           dot128(lead_start, s0, first_it.shape.core[1]) <= 0;
                            } else if (first_it.kind == ItemKind::via && touching(head.shape, first_it.shape)) {
                                start_ok = true;
                                if (first_it.shape.core[0] != lead_start) {
                                    for (std::size_t n = 1; n < retry.path->items.size(); ++n) {
                                        const Item& nxt = retry.path->items[n];
                                        if (nxt.kind == ItemKind::via) break;
                                        if (nxt.kind == ItemKind::track && nxt.shape.count >= 2 && nxt.shape.core[0] != nxt.shape.core[1]) {
                                            const Point vc = first_it.shape.core[0];
                                            const Point out_to = nxt.shape.core[0] == vc ? nxt.shape.core[1] : nxt.shape.core[0];
                                            const double la = length_of(s0, lead_start), lb = length_of(vc, out_to);
                                            if (la > 0.0 && lb > 0.0 && nxt.first != s_layer) {
                                                const double fold_cos = (static_cast<double>(s0.x - lead_start.x) * static_cast<double>(out_to.x - vc.x) +
                                                                         static_cast<double>(s0.y - lead_start.y) * static_cast<double>(out_to.y - vc.y)) /
                                                                        (la * lb);
                                                if (fold_cos > pair_breakout_hairpin_cos.value) start_ok = false;
                                            }
                                            break;
                                        }
                                    }
                                }
                            }
                            if (!start_ok) continue;
                            Path combined;
                            combined.items.reserve(1 + retry.path->items.size());
                            combined.items.push_back(head);
                            combined.items.insert(combined.items.end(), retry.path->items.begin(), retry.path->items.end());
                            combined.length = length_of(s0, lead_start) + retry.path->length;
                            std::string retry_why;
                            if (validate_path(combined, retry_why, false) == BreakoutFail::none) return commit_path(combined);
                        }
                    }
                }
            }
            return false;
        };
        const auto group_length = [&](const std::vector<std::size_t>& group) {
            double total = 0.0;
            for (const std::size_t id : group) {
                const Item& item = world.item(id);
                if (item.kind == ItemKind::track && item.shape.count > 1) total += length_of(item.shape.core[0], item.shape.core[1]);
            }
            return total;
        };
        const Nm skew_most = ends.skew_limit ? *ends.skew_limit : board.skew_of(first, second);
        const double end_skew_tol = (skew_most > 0 ? std::min(static_cast<double>(skew_most), constants::pair_target_skew.value) : constants::pair_target_skew.value) / 2.0;
        const double near_stub_diff = ends.count_near_copper ? (group_length(ends.near_first) - group_length(ends.near_second)) : 0.0;
        const std::size_t layer = legs.front().layer, far_layer = legs.back().layer;
        const auto join_end = [&](const std::vector<std::size_t>& first_pads, Point first_anchor, Point first_trunk_next,
                                  const std::vector<std::size_t>& second_pads, Point second_anchor, Point second_trunk_next, std::size_t on,
                                  bool is_near, bool& out_tight, bool& out_headroom) {
            struct Trial {
                bool ok = false;
                bool tight_exceeded = false;
                bool headroom_exceeded = false;
                int first_vias = 0, second_vias = 0;
                double first_len = 0, second_len = 0;
                std::vector<Item> first_copper, second_copper;
                std::string why;
            };
            const auto run_order = [&](bool swap) {
                Trial trial;
                const std::size_t end_mark = world.mark();
                const double prev_loose = result.loose_length;
                const std::size_t prev_first = result.first_items.size(), prev_second = result.second_items.size();
                const std::size_t prev_joined = joined.size();
                stuck.clear();
                tight_exceeded = false;
                headroom_exceeded = false;
                bool ok = false;
                if (!swap) {
                    ok = join(first, first_pads, first_anchor, first_trunk_next, on, result.first_items) &&
                         join(second, second_pads, second_anchor, second_trunk_next, on, result.second_items);
                    if (ok) {
                        trial.first_len = joined[prev_joined];
                        trial.second_len = joined[prev_joined + 1];
                    }
                } else {
                    ok = join(second, second_pads, second_anchor, second_trunk_next, on, result.second_items) &&
                         join(first, first_pads, first_anchor, first_trunk_next, on, result.first_items);
                    if (ok) {
                        trial.second_len = joined[prev_joined];
                        trial.first_len = joined[prev_joined + 1];
                    }
                }
                trial.ok = ok;
                trial.tight_exceeded = tight_exceeded;
                trial.headroom_exceeded = headroom_exceeded;
                trial.why = stuck;
                if (ok) {
                    for (std::size_t i = prev_first; i < result.first_items.size(); ++i) {
                        const Item& item = world.item(result.first_items[i]);
                        if (item.kind == ItemKind::via) ++trial.first_vias;
                        trial.first_copper.push_back(item);
                    }
                    for (std::size_t i = prev_second; i < result.second_items.size(); ++i) {
                        const Item& item = world.item(result.second_items[i]);
                        if (item.kind == ItemKind::via) ++trial.second_vias;
                        trial.second_copper.push_back(item);
                    }
                }
                world.rollback(end_mark);
                result.loose_length = prev_loose;
                result.first_items.resize(prev_first);
                result.second_items.resize(prev_second);
                joined.resize(prev_joined);
                return trial;
            };
            const Trial direct = run_order(false);
            const bool near_phase_ok = !is_near || skew_most <= 0 || std::abs(ends.prior_skew + near_stub_diff + (direct.first_len - direct.second_len)) <= static_cast<double>(skew_most);
            const bool direct_via_sym = direct.first_vias == direct.second_vias;
            const bool direct_clean = direct.ok && direct_via_sym && std::abs(direct.first_len - direct.second_len) <= end_skew_tol && near_phase_ok;
            const Trial swapped = direct_clean ? Trial{} : run_order(true);
            const Trial* pick = nullptr;
            if (direct.ok && swapped.ok) {
                const int direct_asym = std::abs(direct.first_vias - direct.second_vias);
                const int swapped_asym = std::abs(swapped.first_vias - swapped.second_vias);
                const int direct_vias = direct.first_vias + direct.second_vias;
                const int swapped_vias = swapped.first_vias + swapped.second_vias;
                if (swapped_asym != direct_asym) pick = swapped_asym < direct_asym ? &swapped : &direct;
                else if (swapped_vias != direct_vias) pick = swapped_vias < direct_vias ? &swapped : &direct;
                else if (direct_asym == 0)
                    pick = std::abs(swapped.first_len - swapped.second_len) < std::abs(direct.first_len - direct.second_len) ? &swapped : &direct;
                else
                    pick = &direct;
            } else if (direct.ok) pick = &direct;
            else if (swapped.ok) pick = &swapped;
            if (!pick) {
                stuck = direct.why;
                out_tight = direct.tight_exceeded || swapped.tight_exceeded;
                out_headroom = direct.headroom_exceeded || swapped.headroom_exceeded;
                return false;
            }
            out_tight = false;
            out_headroom = false;
            for (const Item& item : pick->first_copper) result.first_items.push_back(world.add(item));
            for (const Item& item : pick->second_copper) result.second_items.push_back(world.add(item));
            result.loose_length += pick->first_len + pick->second_len;
            joined.push_back(pick->first_len);
            joined.push_back(pick->second_len);
            return true;
        };
        bool end_tight = false, end_headroom = false;
        if (!join_end(ends.near_first, first_start, first_start_next, ends.near_second, second_start, second_start_next, layer, true, end_tight, end_headroom)) {
            world.rollback(mark);
            last_why = "no way from " + stuck + ", its end of the coupled run";
            if (end_tight) soft_spurned.push_back(opening.front());
            else if (end_headroom && !extra_detour_try) {
                saw_detour_exceeded = true;
                detour_spurned.push_back(opening.front());
            } else hard_spurned.push_back(opening.front());
            continue;
        }
        if (!join_end(ends.far_first, first_end, first_end_prev, ends.far_second, second_end, second_end_prev, far_layer, false, end_tight, end_headroom)) {
            world.rollback(mark);
            last_why = "no way from " + stuck + ", its end of the coupled run";
            if (end_tight) soft_spurned.push_back(closing.back());
            else if (end_headroom && !extra_detour_try) {
                saw_detour_exceeded = true;
                detour_spurned.push_back(closing.back());
            } else hard_spurned.push_back(closing.back());
            continue;
        }
        const auto copper_length = [&](const std::vector<std::size_t>& laid, const std::vector<std::size_t>& near_end, const std::vector<std::size_t>& far_end) {
            double total = group_length(laid) + group_length(far_end);
            if (ends.count_near_copper) total += group_length(near_end);
            return total;
        };
        double min_hop = 0;
        if (legs.size() > 2) {
            for (std::size_t index = 1; index + 1 < legs.size(); ++index) {
                double leg_len = 0;
                const std::vector<Point>& pts = legs[index].points;
                for (std::size_t p = 0; p + 1 < pts.size(); ++p) leg_len += length_of(pts[p], pts[p + 1]);
                if (index == 1 || leg_len < min_hop) min_hop = leg_len;
            }
        }
        result.first_length = copper_length(result.first_items, ends.near_first, ends.far_first);
        result.second_length = copper_length(result.second_items, ends.near_second, ends.far_second);
        result.min_hop_length = min_hop;
        result.coupled = true;
        result.coupled_length = spine.path->length;
        result.skew_before = std::abs(ends.prior_skew + result.first_length - result.second_length);
        const double near_skew = ends.prior_skew + near_stub_diff + (joined[0] - joined[1]);
        even_out(world, entry, skew_most, result, joined[0] - joined[1] <= joined[joined.size() - 2] - joined.back(), ends.prior_skew, near_skew);
        return result;
    }
    result = {};
    result.opened = total_opened;
    result.why = last_why;
    return result;
}

PairResult route_sense_pair(World& world, const SearchSetup& setup, int first, int second, const KelvinEnds& ends) {
    PairResult result;
    if (ends.near_first.empty() || ends.near_second.empty() || ends.far_first.empty() || ends.far_second.empty()) {
        result.why = "missing Kelvin sense pair endpoint pads";
        return result;
    }
    const Board& board = world.board();
    const std::size_t nc1_idx = board.nets[static_cast<std::size_t>(first)].net_class;
    const std::size_t nc2_idx = board.nets[static_cast<std::size_t>(second)].net_class;
    const NetClass& nc1 = board.rules.classes[nc1_idx];
    const NetClass& nc2 = board.rules.classes[nc2_idx];
    const Nm track_w = std::min({nc1.track, nc2.track, board.rules.classes.front().track});
    const Nm gap = std::max({nc1.clearance, nc2.clearance, board.rules.clearance(nc1_idx, nc2_idx)});
    if (track_w <= 0) {
        result.why = "invalid Kelvin sense track width";
        return result;
    }
    const Nm track_r = (track_w + 1) / 2;
    const ViaKind& d1 = board.rules.vias[nc1.via];
    const ViaKind& d2 = board.rules.vias[nc2.via];
    const Nm via_pad = std::max(d1.pad, d2.pad);
    const Nm via_drill = std::max(d1.drill, d2.drill);
    const Nm apart_by = std::max({via_pad + gap, via_drill + board.rules.hole_spacing, (via_drill + via_pad) / 2 + board.rules.hole_clearance}) +
                        static_cast<Nm>(constants::pair_via_margin.value);
    PairShape shape;
    shape.partner = second;
    shape.half = track_w + gap / 2;
    shape.track_half = track_w / 2;
    shape.offset = (track_w + gap) / 2;
    shape.via_half = (apart_by + via_pad) / 2;
    shape.via_drill = via_drill + apart_by;
    shape.via_apart = apart_by;
    shape.via_run = via_pad + gap;

    const Item& near_one = world.item(ends.near_first.front());
    const Item& near_two = world.item(ends.near_second.front());
    const Item& far_one = world.item(ends.far_first.front());
    const Item& far_two = world.item(ends.far_second.front());
    const auto reached = [&](const Item& one, const Item& two) {
        std::vector<std::size_t> layers;
        for (std::size_t on = std::max(one.first, two.first); on <= std::min(one.last, two.last); ++on)
            if (board.routable(first, on) && board.routable(second, on)) layers.push_back(on);
        return layers;
    };
    const std::vector<std::size_t> near_layers = reached(near_one, near_two);
    const std::vector<std::size_t> far_layers = reached(far_one, far_two);
    std::vector<std::size_t> shared_outer;
    const std::size_t last_layer = board.rules.layers.empty() ? 0 : board.rules.layers.size() - 1;
    for (const std::size_t on : near_layers)
        if ((on == 0 || on == last_layer) && std::find(far_layers.begin(), far_layers.end(), on) != far_layers.end())
            shared_outer.push_back(on);

    const auto tip = [&](const std::vector<std::size_t>& items) {
        const Point pad = centre_of(world.item(items.front()));
        Point best = pad;
        for (const std::size_t id : items) {
            const Item& item = world.item(id);
            if (item.kind != ItemKind::track) continue;
            for (std::size_t corner = 0; corner < item.shape.count; ++corner)
                if (length_of(pad, item.shape.core[corner]) > length_of(pad, best)) best = item.shape.core[corner];
        }
        return best;
    };
    const PairTips tips{tip(ends.near_first), tip(ends.near_second), tip(ends.far_first), tip(ends.far_second)};
    const Point near_mid{(tips.near_first.x + tips.near_second.x) / 2, (tips.near_first.y + tips.near_second.y) / 2};
    const Point far_mid{(tips.far_first.x + tips.far_second.x) / 2, (tips.far_first.y + tips.far_second.y) / 2};
    const double span = length_of(near_mid, far_mid);
    const Nm reach = std::min(static_cast<Nm>(constants::pair_reach.value),
                              std::max(static_cast<Nm>(constants::kelvin_min_reach.value), static_cast<Nm>(std::llround(span / 2.0))));

    const auto off_plane_blocked = [&](const Item& item) {
        if (item.kind != ItemKind::via) return false;
        const Nm via_clear = board.rules.classes[board.nets[static_cast<std::size_t>(item.net)].net_class].clearance;
        for (std::size_t on = item.first; on <= item.last; ++on)
            if (board.rules.layers[on].meets(item.net, item.shape.core[0], item.shape.radius + via_clear, world.plane(on))) return true;
        return false;
    };
    const auto copper_length = [&](const std::vector<std::size_t>& laid) {
        double total = 0.0;
        for (const std::size_t id : laid) {
            const Item& item = world.item(id);
            if (item.kind == ItemKind::track && item.shape.count > 1) total += length_of(item.shape.core[0], item.shape.core[1]);
        }
        return total;
    };

    std::size_t total_opened = 0;
    std::string last_why;
    const std::size_t max_tries = static_cast<std::size_t>(constants::spine_retries.value);
    const auto run_tier1 = [&](bool surface_only, const std::vector<std::size_t>& use_near, const std::vector<std::size_t>& use_far) -> bool {
        if (use_near.empty() || use_far.empty()) return false;
        PairShape use_shape = shape;
        if (surface_only) use_shape.via_half = 0;
        SearchSetup spine_setup = setup;
        spine_setup.guide = nullptr;
        spine_setup.off_plane = true;
        spine_setup.surface = surface_only;
        spine_setup.sense = ends.first_owner;
        spine_setup.strict_dam = true;
        spine_setup.lanes.erase(std::remove_if(spine_setup.lanes.begin(), spine_setup.lanes.end(),
                                               [&](const Lane& lane) { return lane.net == first || lane.net == second; }),
                                spine_setup.lanes.end());
        const PairGate empty_gate{};
        for (std::size_t attempt = 0; attempt < max_tries; ++attempt) {
            result = {};
            const SearchResult spine = find_spine(world, spine_setup, first, use_shape, use_near, use_far, tips, empty_gate, empty_gate, reach);
            total_opened += spine.opened;
            result.opened = total_opened;
            if (!spine.path || spine.path->items.empty()) {
                last_why = spine.exhausted ? "search budget spent on Kelvin sense spine" : "no room for Kelvin sense spine";
                return false;
            }
            struct Leg {
                std::size_t layer = 0;
                std::vector<Point> points;
            };
            std::vector<Leg> legs;
            for (const Item& item : spine.path->items) {
                if (item.kind == ItemKind::via) {
                    legs.push_back({});
                    continue;
                }
                if (legs.empty() || legs.back().points.empty()) {
                    if (legs.empty()) legs.push_back({});
                    legs.back().layer = item.first;
                    legs.back().points.push_back(item.shape.core[0]);
                }
                const Point next = item.shape.core[item.shape.count > 1 ? 1 : 0];
                std::vector<Point>& points = legs.back().points;
                if (next == points.back()) continue;
                if (points.size() > 1) {
                    const Point before = points[points.size() - 2], last = points.back();
                    const Nm turn = (last.x - before.x) * (next.y - last.y) - (last.y - before.y) * (next.x - last.x);
                    const Nm ahead = (last.x - before.x) * (next.x - last.x) + (last.y - before.y) * (next.y - last.y);
                    if (turn == 0 && ahead > 0) {
                        points.back() = next;
                        continue;
                    }
                }
                points.push_back(next);
            }
            bool short_leg = legs.empty();
            for (const Leg& leg : legs)
                if (leg.points.size() < 2) short_leg = true;
            if (short_leg) {
                last_why = "Kelvin sense spine leg is too short to lay";
                return false;
            }
            const double away = static_cast<double>(track_w + gap) / 2.0;
            const std::vector<Point>& opening = legs.front().points;
            const std::vector<Point>& closing = legs.back().points;
            std::vector<double> signs(legs.size(), 0.0);
            signs[0] = side_of(unit(opening[0], opening[1]), tips.near_first, tips.near_second) > 0.0 ? 1.0 : -1.0;
            for (std::size_t index = 1; index < legs.size(); ++index) {
                signs[index] = signs[index - 1];
                const std::vector<Point>& before = legs[index - 1].points;
                const Spot in = unit(before[before.size() - 2], before.back()), out = unit(legs[index].points[0], legs[index].points[1]);
                if (in.x * out.x + in.y * out.y < -1.0 / 2.0) signs[index] = -signs[index];
            }
            const double start_side = side_of(unit(opening[0], opening[1]), tips.near_first, tips.near_second);
            const double end_side = side_of(unit(closing[closing.size() - 2], closing.back()), tips.far_first, tips.far_second);
            if (start_side == 0.0 || end_side == 0.0 || (signs.back() > 0.0) != (end_side > 0.0)) {
                last_why = "Kelvin sense pair would cross itself at its far pads";
                spine_setup.spurned.push_back(closing.back());
                continue;
            }
            const std::size_t mark = world.mark();
            std::string blocked;
            const auto can_lay = [&](Item& item, const std::string& owner, bool check_pour) {
                item.sense = true;
                item.owner = owner;
                if (!within(item.shape, board.outline, board.rules.edge_clearance)) {
                    blocked = " (outside board edge clearance)";
                    return false;
                }
                if (item.kind == ItemKind::track && crosses_split(board, item)) {
                    blocked = " (track crosses a split in its reference plane)";
                    return false;
                }
                if (item.kind == ItemKind::via) {
                    const Nm vip_inset = spine_setup.strict_dam ? static_cast<Nm>(constants::vip_edge_inset.value) : Nm{0};
                    if (!world.has_pad_mask_dam(item, static_cast<Nm>(constants::pad_mask_dam.value), vip_inset)) {
                        blocked = " (via leaves insufficient solder mask dam to an SMD pad)";
                        return false;
                    }
                    if (check_pour && !world.pours_admit(item)) {
                        blocked = " (via narrows a power pour below its current requirement)";
                        return false;
                    }
                    if (off_plane_blocked(item)) {
                        blocked = " (via would short into its rail plane)";
                        return false;
                    }
                }
                if (world.conflict(item)) {
                    blocked = " (clearance or keepout conflict)";
                    return false;
                }
                return true;
            };
            const auto lay = [&](Item item, const std::string& owner, std::vector<std::size_t>& items) {
                if (!can_lay(item, owner, true)) return false;
                items.push_back(world.add(item));
                return true;
            };
            const auto lay_via_pair = [&](Item first_v, const std::string& first_owner, std::vector<std::size_t>& first_items,
                                          Item second_v, const std::string& second_owner, std::vector<std::size_t>& second_items) {
                if (!can_lay(first_v, first_owner, false) || !can_lay(second_v, second_owner, false)) return false;
                if (!world.via_connects_plane(first_v) || !world.via_connects_plane(second_v) || !world.pours_admit_group({first_v, second_v})) {
                    blocked = " (via narrows a power pour below its current requirement)";
                    return false;
                }
                first_items.push_back(world.add(first_v));
                if (world.conflict(second_v)) {
                    blocked = " (clearance or keepout conflict)";
                    return false;
                }
                second_items.push_back(world.add(second_v));
                return true;
            };
            Point first_start{}, second_start{}, first_end{}, second_end{};
            Point first_start_next{}, second_start_next{}, first_end_prev{}, second_end_prev{};
            std::optional<std::pair<Point, Point>> landing;
            std::optional<Point> failed_hub;
            bool laid_spine = true;
            std::string spine_why;
            for (std::size_t index = 0; index < legs.size(); ++index) {
                const Leg& leg = legs[index];
                const double sign = signs[index];
                std::vector<Point> first_line = offset(leg.points, sign * away);
                std::vector<Point> second_line = offset(leg.points, -sign * away);
                const double fan = std::max(0.0, static_cast<double>(apart_by) / 2.0 - away);
                if (landing && fan > 0.0 && first_line.size() >= 2 &&
                    length_of(first_line[0], first_line[1]) > 2.0 * fan && length_of(second_line[0], second_line[1]) > 2.0 * fan) {
                    const Spot fwd = unit(leg.points[0], leg.points[1]);
                    const Point shift{static_cast<Nm>(std::llround(fwd.x * fan)), static_cast<Nm>(std::llround(fwd.y * fan))};
                    first_line[0] = {first_line[0].x + shift.x, first_line[0].y + shift.y};
                    second_line[0] = {second_line[0].x + shift.x, second_line[0].y + shift.y};
                }
                if (index + 1 < legs.size() && fan > 0.0 && first_line.size() >= 2 &&
                    length_of(first_line[first_line.size() - 2], first_line.back()) > 2.0 * fan &&
                    length_of(second_line[second_line.size() - 2], second_line.back()) > 2.0 * fan) {
                    const Spot back_dir = unit(leg.points[leg.points.size() - 2], leg.points.back());
                    const Point shift{static_cast<Nm>(std::llround(back_dir.x * fan)), static_cast<Nm>(std::llround(back_dir.y * fan))};
                    first_line.back() = {first_line.back().x - shift.x, first_line.back().y - shift.y};
                    second_line.back() = {second_line.back().x - shift.x, second_line.back().y - shift.y};
                }
                const auto track = [&](int net, Point a, Point b) {
                    return Item{ItemKind::track, net, leg.layer, leg.layer, capsule(a, b, track_r), 0, {}, 0};
                };
                if (index == 0) {
                    first_start = first_line.front();
                    second_start = second_line.front();
                    first_start_next = first_line[1];
                    second_start_next = second_line[1];
                }
                if (landing) {
                    if (dot128(first_line.front(), landing->first, first_line[1]) > 0 ||
                        dot128(second_line.front(), landing->second, second_line[1]) > 0) {
                        laid_spine = false;
                        failed_hub = leg.points.front();
                        spine_why = "Kelvin sense pair turns acutely leaving its vias";
                        break;
                    }
                    if (!lay(track(first, landing->first, first_line.front()), ends.first_owner, result.first_items) ||
                        !lay(track(second, landing->second, second_line.front()), ends.second_owner, result.second_items)) {
                        laid_spine = false;
                        failed_hub = leg.points.front();
                        spine_why = "Kelvin sense pair blocked leaving its vias" + blocked;
                        break;
                    }
                }
                for (std::size_t point = 0; point + 1 < first_line.size(); ++point) {
                    if (!lay(track(first, first_line[point], first_line[point + 1]), ends.first_owner, result.first_items) ||
                        !lay(track(second, second_line[point], second_line[point + 1]), ends.second_owner, result.second_items)) {
                        laid_spine = false;
                        spine_why = "Kelvin sense coupled tracks blocked" + blocked;
                        break;
                    }
                    result.runs.push_back({result.first_items.back(), result.second_items.back()});
                }
                if (!laid_spine) break;
                first_end = first_line.back();
                second_end = second_line.back();
                first_end_prev = first_line[first_line.size() - 2];
                second_end_prev = second_line[second_line.size() - 2];
                if (index + 1 == legs.size()) break;
                const Spot heading = unit(leg.points[leg.points.size() - 2], leg.points.back());
                const Spot next_heading = unit(legs[index + 1].points[0], legs[index + 1].points[1]);
                double nx = -heading.y, ny = heading.x;
                if (std::abs(heading.x * next_heading.x + heading.y * next_heading.y) < 1.0 / 2.0 / 2.0) {
                    const double bx = -heading.y - next_heading.y, by = heading.x + next_heading.x;
                    const double blen = std::hypot(bx, by);
                    if (blen > 0.0) {
                        nx = bx / blen;
                        ny = by / blen;
                    }
                }
                const double half = sign * static_cast<double>(apart_by) / 2.0;
                const Point hub = leg.points.back();
                const Point first_via{hub.x + static_cast<Nm>(std::llround(nx * half)), hub.y + static_cast<Nm>(std::llround(ny * half))};
                const Point second_via{hub.x - static_cast<Nm>(std::llround(nx * half)), hub.y - static_cast<Nm>(std::llround(ny * half))};
                if (dot128(first_line.back(), first_via, first_line[first_line.size() - 2]) > 0 ||
                    dot128(second_line.back(), second_via, second_line[second_line.size() - 2]) > 0) {
                    laid_spine = false;
                    failed_hub = hub;
                    spine_why = "Kelvin sense pair turns acutely entering its vias";
                    break;
                }
                if (!lay(track(first, first_line.back(), first_via), ends.first_owner, result.first_items) ||
                    !lay(track(second, second_line.back(), second_via), ends.second_owner, result.second_items) ||
                    !lay_via_pair(via(board, first, first_via), ends.first_owner, result.first_items,
                                  via(board, second, second_via), ends.second_owner, result.second_items)) {
                    laid_spine = false;
                    failed_hub = hub;
                    spine_why = "no room for Kelvin sense paired vias" + blocked;
                    break;
                }
                landing = std::make_pair(first_via, second_via);
                ++result.vias;
            }
            if (!laid_spine) {
                world.rollback(mark);
                last_why = spine_why;
                if (attempt + 1 < max_tries) {
                    spine_setup.spurned.push_back(failed_hub ? *failed_hub : (legs.size() > 1 ? legs.front().points.back() : opening.front()));
                    continue;
                }
                return false;
            }
            result.first_trunk = result.first_items;
            result.second_trunk = result.second_items;
            std::string stuck;
            SearchSetup own_base = setup;
            own_base.guide = nullptr;
            own_base.off_plane = true;
            own_base.strict_dam = true;
            own_base.surface = surface_only;
            own_base.lanes.erase(std::remove_if(own_base.lanes.begin(), own_base.lanes.end(),
                                                [&](const Lane& lane) { return lane.net == first || lane.net == second; }),
                                 own_base.lanes.end());
            const auto join = [&](int net, const std::string& owner, const std::vector<std::size_t>& pads, Point anchor, Point trunk_next, std::size_t on,
                                  std::vector<std::size_t>& items, double& out_len) {
                SearchSetup own = own_base;
                own.sense = owner;
                const SearchResult found = find_path_to(world, own, net, pads, anchor, on);
                total_opened += found.opened;
                result.opened = total_opened;
                if (!found.path) {
                    stuck = owner + (found.exhausted ? " (search budget spent)" : " (walled in)");
                    return false;
                }
                if (found.path->length > 2.0 * constants::breakout_reach.value) {
                    stuck = owner + " (Kelvin breakout exceeds reach limit)";
                    return false;
                }
                for (auto it = found.path->items.rbegin(); it != found.path->items.rend(); ++it) {
                    if (it->kind != ItemKind::track || it->shape.count < 2 || it->shape.core[0] == it->shape.core[1]) continue;
                    const Point prev = it->shape.core[0], tip_pt = it->shape.core[1];
                    const double tx = static_cast<double>(trunk_next.x - anchor.x), ty = static_cast<double>(trunk_next.y - anchor.y);
                    const double bx = static_cast<double>(prev.x - tip_pt.x), by = static_cast<double>(prev.y - tip_pt.y);
                    if (bx * tx + by * ty > 0.0) {
                        stuck = owner + " (Kelvin breakout folds back acutely onto coupled trunk)";
                        return false;
                    }
                    break;
                }
                for (Item item : found.path->items) {
                    item.sense = true;
                    item.owner = owner;
                    if (!within(item.shape, board.outline, board.rules.edge_clearance)) {
                        stuck = owner + " (breakout outside board edge clearance)";
                        return false;
                    }
                    if (item.kind == ItemKind::track && crosses_split(board, item)) {
                        stuck = owner + " (breakout crosses reference plane split)";
                        return false;
                    }
                    if (item.kind == ItemKind::via && (!world.pours_admit(item) || off_plane_blocked(item))) {
                        stuck = owner + " (breakout via blocked by power plane)";
                        return false;
                    }
                    if (world.conflict(item)) {
                        stuck = owner + " (breakout conflict)";
                        return false;
                    }
                    items.push_back(world.add(item));
                }
                out_len = found.path->length;
                return true;
            };
            const std::size_t layer = legs.front().layer, far_layer = legs.back().layer;
            const auto join_end = [&](const std::vector<std::size_t>& first_pads, Point first_anchor, Point first_trunk_next,
                                      const std::vector<std::size_t>& second_pads, Point second_anchor, Point second_trunk_next, std::size_t on) {
                struct Trial {
                    bool ok = false;
                    double first_len = 0.0, second_len = 0.0;
                    std::vector<Item> first_copper, second_copper;
                    std::string why;
                };
                const auto run_order = [&](bool swap) {
                    Trial trial;
                    const std::size_t end_mark = world.mark();
                    const std::size_t prev_first = result.first_items.size(), prev_second = result.second_items.size();
                    stuck.clear();
                    bool ok = false;
                    if (!swap) {
                        ok = join(first, ends.first_owner, first_pads, first_anchor, first_trunk_next, on, result.first_items, trial.first_len) &&
                             join(second, ends.second_owner, second_pads, second_anchor, second_trunk_next, on, result.second_items, trial.second_len);
                    } else {
                        ok = join(second, ends.second_owner, second_pads, second_anchor, second_trunk_next, on, result.second_items, trial.second_len) &&
                             join(first, ends.first_owner, first_pads, first_anchor, first_trunk_next, on, result.first_items, trial.first_len);
                    }
                    trial.ok = ok;
                    trial.why = stuck;
                    if (ok) {
                        for (std::size_t i = prev_first; i < result.first_items.size(); ++i) trial.first_copper.push_back(world.item(result.first_items[i]));
                        for (std::size_t i = prev_second; i < result.second_items.size(); ++i) trial.second_copper.push_back(world.item(result.second_items[i]));
                    }
                    world.rollback(end_mark);
                    result.first_items.resize(prev_first);
                    result.second_items.resize(prev_second);
                    return trial;
                };
                const Trial direct = run_order(false);
                const Trial swapped = run_order(true);
                const Trial* pick = nullptr;
                if (direct.ok && swapped.ok)
                    pick = std::abs(swapped.first_len - swapped.second_len) < std::abs(direct.first_len - direct.second_len) ? &swapped : &direct;
                else if (direct.ok) pick = &direct;
                else if (swapped.ok) pick = &swapped;
                if (!pick) {
                    stuck = direct.why;
                    return false;
                }
                for (const Item& item : pick->first_copper) result.first_items.push_back(world.add(item));
                for (const Item& item : pick->second_copper) result.second_items.push_back(world.add(item));
                result.loose_length += pick->first_len + pick->second_len;
                return true;
            };
            if (!join_end(ends.near_first, first_start, first_start_next, ends.near_second, second_start, second_start_next, layer)) {
                world.rollback(mark);
                last_why = "no Kelvin breakout from " + stuck;
                spine_setup.spurned.push_back(opening.front());
                continue;
            }
            if (!join_end(ends.far_first, first_end, first_end_prev, ends.far_second, second_end, second_end_prev, far_layer)) {
                world.rollback(mark);
                last_why = "no Kelvin breakout from " + stuck;
                spine_setup.spurned.push_back(closing.back());
                continue;
            }
            result.first_length = copper_length(result.first_items);
            result.second_length = copper_length(result.second_items);
            result.coupled = true;
            result.coupled_length = spine.path->length;
            result.skew_before = std::abs(result.first_length - result.second_length);
            return true;
        }
        return false;
    };

    if (!shared_outer.empty() && run_tier1(true, shared_outer, shared_outer)) return result;
    if (run_tier1(false, near_layers, far_layers)) return result;

    result = {};
    const std::size_t tier2_mark = world.mark();
    SearchSetup leg1_setup = setup;
    leg1_setup.guide = nullptr;
    leg1_setup.off_plane = true;
    leg1_setup.sense = ends.first_owner;
    leg1_setup.strict_dam = true;
    leg1_setup.lanes.erase(std::remove_if(leg1_setup.lanes.begin(), leg1_setup.lanes.end(),
                                          [&](const Lane& lane) { return lane.net == first || lane.net == second; }),
                           leg1_setup.lanes.end());
    SearchResult leg1_found;
    if (!shared_outer.empty()) {
        leg1_setup.surface = true;
        leg1_found = find_path(world, leg1_setup, first, ends.near_first, ends.far_first);
        total_opened += leg1_found.opened;
    }
    if (!leg1_found.path) {
        leg1_setup.surface = false;
        leg1_found = find_path(world, leg1_setup, first, ends.near_first, ends.far_first);
        total_opened += leg1_found.opened;
    }
    if (!leg1_found.path || leg1_found.path->items.empty()) {
        world.rollback(tier2_mark);
        result.opened = total_opened;
        result.why = last_why.empty() ? "Kelvin Tier 2 Leg 1 path not found" : last_why;
        return result;
    }
    bool single_layer = true;
    std::size_t leg1_layer = 0;
    bool have_layer = false;
    Nm max_r1 = track_r;
    std::vector<Point> poly;
    for (const Item& item : leg1_found.path->items) {
        if (item.kind != ItemKind::track || item.first != item.last || item.shape.count < 2) {
            single_layer = false;
            break;
        }
        if (!have_layer) {
            leg1_layer = item.first;
            have_layer = true;
        } else if (item.first != leg1_layer) {
            single_layer = false;
            break;
        }
        max_r1 = std::max(max_r1, item.shape.radius);
        const Point p0 = item.shape.core[0], p1 = item.shape.core[1];
        if (p0 == p1) continue;
        if (poly.empty()) {
            poly.push_back(p0);
            poly.push_back(p1);
            continue;
        }
        Point next = p1;
        if (p0 != poly.back()) {
            if (p1 == poly.back()) {
                next = p0;
            } else {
                single_layer = false;
                break;
            }
        }
        if (next == poly.back()) continue;
        if (poly.size() > 1) {
            const Point before = poly[poly.size() - 2], last = poly.back();
            const Nm turn = (last.x - before.x) * (next.y - last.y) - (last.y - before.y) * (next.x - last.x);
            const Nm ahead = (last.x - before.x) * (next.x - last.x) + (last.y - before.y) * (next.y - last.y);
            if (turn == 0 && ahead > 0) {
                poly.back() = next;
                continue;
            }
        }
        poly.push_back(next);
    }
    if (!single_layer || !have_layer || poly.size() < 2 || !board.routable(second, leg1_layer)) {
        world.rollback(tier2_mark);
        result.opened = total_opened;
        result.why = last_why.empty() ? "Kelvin Tier 2 Leg 1 is not a single-layer polyline" : last_why;
        return result;
    }
    if (length_of(poly.front(), tips.near_first) > length_of(poly.back(), tips.near_first)) std::reverse(poly.begin(), poly.end());
    std::vector<std::size_t> leg1_items;
    for (Item item : leg1_found.path->items) {
        item.sense = true;
        item.owner = ends.first_owner;
        if (!within(item.shape, board.outline, board.rules.edge_clearance) || (item.kind == ItemKind::track && crosses_split(board, item)) || world.conflict(item)) {
            world.rollback(tier2_mark);
            result.opened = total_opened;
            result.why = "Kelvin Tier 2 Leg 1 copper conflicted";
            return result;
        }
        leg1_items.push_back(world.add(item));
    }
    const double sep = static_cast<double>(std::max<Nm>(track_w + gap, max_r1 + track_r + gap));
    const double near_s = side_of(unit(poly[0], poly[1]), tips.near_second, poly[0]);
    const double far_s = side_of(unit(poly[poly.size() - 2], poly.back()), tips.far_second, poly.back());
    const double pref_sign = (near_s != 0.0 ? near_s : (far_s != 0.0 ? far_s : 1.0)) >= 0.0 ? 1.0 : -1.0;
    const std::size_t max_trims = static_cast<std::size_t>(constants::kelvin_offset_trim_steps.value);
    const auto touches_pads = [&](Point pt, std::size_t on, const std::vector<std::size_t>& pads) {
        const Shape probe = disc(pt, track_r);
        return std::any_of(pads.begin(), pads.end(), [&](std::size_t id) {
            const Item& pad = world.item(id);
            return pad.first <= on && on <= pad.last && touching(probe, pad.shape);
        });
    };
    SearchSetup own2 = setup;
    own2.guide = nullptr;
    own2.off_plane = true;
    own2.sense = ends.second_owner;
    own2.strict_dam = true;
    own2.lanes.erase(std::remove_if(own2.lanes.begin(), own2.lanes.end(),
                                    [&](const Lane& lane) { return lane.net == first || lane.net == second; }),
                     own2.lanes.end());
    const auto join_leg2 = [&](const std::vector<std::size_t>& pads, Point anchor, std::vector<std::size_t>& items, double& out_len, std::size_t& out_vias) {
        out_len = 0.0;
        out_vias = 0;
        if (touches_pads(anchor, leg1_layer, pads)) return true;
        SearchSetup try_own = own2;
        try_own.surface = true;
        SearchResult found = find_path_to(world, try_own, second, pads, anchor, leg1_layer);
        total_opened += found.opened;
        if (!found.path) {
            try_own.surface = false;
            found = find_path_to(world, try_own, second, pads, anchor, leg1_layer);
            total_opened += found.opened;
        }
        if (!found.path || found.path->length > 2.0 * constants::breakout_reach.value) return false;
        for (Item item : found.path->items) {
            item.sense = true;
            item.owner = ends.second_owner;
            if (!within(item.shape, board.outline, board.rules.edge_clearance)) return false;
            if (item.kind == ItemKind::track && crosses_split(board, item)) return false;
            if (item.kind == ItemKind::via && (!world.pours_admit(item) || off_plane_blocked(item))) return false;
            if (world.conflict(item)) return false;
            if (item.kind == ItemKind::via) ++out_vias;
            items.push_back(world.add(item));
        }
        out_len = found.path->length;
        return true;
    };
    for (const double side : {pref_sign, -pref_sign}) {
        const std::vector<Point> full_off = safe_offset(poly, side * sep);
        if (full_off.size() < 2) continue;
        for (std::size_t total_trim = 0; total_trim <= 2 * max_trims; ++total_trim) {
            const std::size_t s_limit = std::min(total_trim, max_trims);
            for (std::size_t s_trim = 0; s_trim <= s_limit; ++s_trim) {
                const std::size_t e_trim = total_trim - s_trim;
                if (e_trim > max_trims) continue;
                const std::vector<Point> trimmed = trim_polyline(full_off, static_cast<double>(s_trim * static_cast<std::size_t>(setup.pitch)),
                                                                 static_cast<double>(e_trim * static_cast<std::size_t>(setup.pitch)));
                if (trimmed.size() < 2) continue;
                const std::size_t off_mark = world.mark();
                std::vector<std::size_t> leg2_items;
                double off_len = 0.0;
                bool ok = true;
                for (std::size_t i = 0; i + 1 < trimmed.size(); ++i) {
                    if (trimmed[i] == trimmed[i + 1]) continue;
                    Item seg{ItemKind::track, second, leg1_layer, leg1_layer, capsule(trimmed[i], trimmed[i + 1], track_r), 0, ends.second_owner, 0, true};
                    if (!within(seg.shape, board.outline, board.rules.edge_clearance) || crosses_split(board, seg) || world.conflict(seg)) {
                        ok = false;
                        break;
                    }
                    leg2_items.push_back(world.add(seg));
                    off_len += length_of(trimmed[i], trimmed[i + 1]);
                }
                if (!ok || leg2_items.empty()) {
                    world.rollback(off_mark);
                    continue;
                }
                const std::vector<std::size_t> leg2_trunk = leg2_items;
                double near_len = 0.0, far_len = 0.0;
                std::size_t near_vias = 0, far_vias = 0;
                if (join_leg2(ends.near_second, trimmed.front(), leg2_items, near_len, near_vias) &&
                    join_leg2(ends.far_second, trimmed.back(), leg2_items, far_len, far_vias)) {
                    result.coupled = true;
                    result.first_trunk = leg1_items;
                    result.second_trunk = leg2_trunk;
                    result.first_items = std::move(leg1_items);
                    result.second_items = std::move(leg2_items);
                    result.first_length = copper_length(result.first_items);
                    result.second_length = copper_length(result.second_items);
                    result.coupled_length = off_len;
                    result.loose_length = near_len + far_len;
                    result.vias = near_vias + far_vias;
                    result.opened = total_opened;
                    result.skew_before = std::abs(result.first_length - result.second_length);
                    return result;
                }
                world.rollback(off_mark);
            }
        }
    }
    world.rollback(tier2_mark);
    result = {};
    result.opened = total_opened;
    result.why = last_why.empty() ? "Kelvin Tier 2 parallel companion offset failed" : last_why;
    return result;
}

}
