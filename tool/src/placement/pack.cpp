#include "pack_split_internal.hpp"

namespace schgen {
namespace {

double silk_product(double a, double b) {
    const volatile double product = a * b;
    return product;
}

bool onboard_box(const Box4& box, const std::optional<Box4>& bounds) {
    if (!bounds.has_value()) {
        return true;
    }
    return box.x0 >= bounds->x0 && box.y0 >= bounds->y0
        && box.x1 <= bounds->x1 && box.y1 <= bounds->y1;
}

struct LabelSearchState {
    bool have_best = false;
    bool have_any = false;
    double best_pen = 0.0;
    double best_any_pen = 0.0;
    ClearLabel best;
    ClearLabel best_any;
};

std::optional<ClearLabel> eval_label_candidate(
    const std::string& label, double tx, double ty, double size, double extra,
    const SilkBoxIndex& occupied, const SilkBoxIndex* placed,
    const std::optional<Box4>& bounds, QuantizationCounts* counts,
    bool update_any, LabelSearchState& state) {
    const Box4 box = text_box(label, tx, ty, size, 0.15);
    const bool onboard = onboard_box(box, bounds);
    if (!onboard && !update_any) {
        return std::nullopt;
    }
    const Box4 gb{box.x0 - 0.02, box.y0 - 0.02, box.x1 + 0.02, box.y1 + 0.02};
    const double pen = occupied.pen(gb, counts)
        + (placed == nullptr ? 0.0 : placed->pen(gb, counts));
    const ClearLabel hit{tx, ty, box, extra};
    if (onboard) {
        if (pen == 0.0) {
            return hit;
        }
        if (!state.have_best || pen < state.best_pen) {
            state.best_pen = pen;
            state.best = hit;
            state.have_best = true;
        }
    }
    if (update_any && (!state.have_any || pen < state.best_any_pen)) {
        state.best_any_pen = pen;
        state.best_any = hit;
        state.have_any = true;
    }
    return std::nullopt;
}

std::optional<ClearLabel> search_label_rings(
    double cx0, double cy0, double cx1, double cy1,
    const std::string& label, double size, double w, double h,
    const SilkBoxIndex& occupied, const SilkBoxIndex* placed,
    const std::optional<Box4>& bounds, QuantizationCounts* counts,
    LabelSearchState& state) {
    const double midx = (cx0 + cx1) / 2.0;
    const double midy = (cy0 + cy1) / 2.0;
    static const double kRing[] = {0.0, 2.2, 4.4, 6.6, 9.0, 12.0, 15.0, 18.0};
    for (double extra : kRing) {
        const double dy = board_decision_policy::pack::label_courtyard_gap_mm + extra + h / 2.0;
        const double dx = board_decision_policy::pack::label_courtyard_gap_mm + extra + w / 2.0;
        const double cands[8][2] = {
            {midx, cy1 + dy}, {midx, cy0 - dy},
            {cx1 + dx, midy}, {cx0 - dx, midy},
            {cx1 + dx, cy1 + dy}, {cx0 - dx, cy1 + dy},
            {cx1 + dx, cy0 - dy}, {cx0 - dx, cy0 - dy},
        };
        for (const auto& cand : cands) {
            if (const auto hit = eval_label_candidate(
                    label, cand[0], cand[1], size, extra, occupied, placed,
                    bounds, counts, true, state)) {
                return hit;
            }
        }
    }
    return std::nullopt;
}

std::optional<ClearLabel> search_label_orbit(
    double cx0, double cy0, double cx1, double cy1,
    const std::string& label, double size, double w, double h,
    const SilkBoxIndex& occupied, const SilkBoxIndex* placed,
    const std::optional<Box4>& bounds, QuantizationCounts* counts,
    LabelSearchState& state) {
    const double midx = (cx0 + cx1) / 2.0;
    const double midy = (cy0 + cy1) / 2.0;
    static const double kOrbit[] = {2.2, 4.4, 6.6, 9.0, 12.0, 15.0, 18.0, 21.0,
                                    24.0, 28.0, 32.0};
    for (double extra : kOrbit) {
        const double rx = (cx1 - cx0) / 2.0 + board_decision_policy::pack::label_courtyard_gap_mm + extra + w / 2.0;
        const double ry = (cy1 - cy0) / 2.0 + board_decision_policy::pack::label_courtyard_gap_mm + extra + h / 2.0;
        for (int k = 0; k < 16; ++k) {
            const double a = board_decision_policy::pack::label_orbit_tau * static_cast<double>(k) / 16.0;
            const double tx = midx + silk_product(rx, std::cos(a));
            const double ty = midy + silk_product(ry, std::sin(a));
            if (const auto hit = eval_label_candidate(
                    label, tx, ty, size, extra, occupied, placed, bounds,
                    counts, false, state)) {
                return hit;
            }
        }
    }
    return std::nullopt;
}

constexpr NamedConstant refdes_max_reach_mm{"refdes_max_reach_mm", 5.0, "mm", "policy",
    "maximum outward distance from a part courtyard searched by sweep_clear_refdes so declutter never teleports a reference label across the board"};
[[maybe_unused]] constexpr std::array pack_refdes_registry{refdes_max_reach_mm};

std::vector<Box4> collect_sweep_obstacles(const SilkBoxIndex& occupied,
                                          const SilkBoxIndex& placed) {
    std::vector<Box4> obstacles = occupied.boxes();
    const auto& labels = placed.boxes();
    obstacles.insert(obstacles.end(), labels.begin(), labels.end());
    return obstacles;
}

std::vector<double> collect_sweep_ys(const std::vector<Box4>& obstacles,
                                     double ymin, double ymax, double cy,
                                     double hy) {
    std::vector<double> ys{ymin, ymax, std::clamp(cy, ymin, ymax)};
    for (const auto& b : obstacles) {
        for (double y : {b.y0 - hy, b.y1 + hy}) {
            if (y >= ymin && y <= ymax) {
                ys.push_back(y);
            }
        }
    }
    std::sort(ys.begin(), ys.end());
    ys.erase(std::unique(ys.begin(), ys.end()), ys.end());
    std::stable_sort(ys.begin(), ys.end(),
                     [cy](double a, double b) { return std::abs(a - cy) < std::abs(b - cy); });
    return ys;
}

std::vector<double> sweep_row_xs(const std::vector<Box4>& obstacles, double y,
                                 double hx, double hy, double xmin, double xmax,
                                 double cx) {
    std::vector<std::pair<double, double>> forbidden;
    for (const auto& b : obstacles) {
        if (y + hy > b.y0 && y - hy < b.y1 && b.x1 + hx >= xmin && b.x0 - hx <= xmax) {
            forbidden.emplace_back(b.x0 - hx, b.x1 + hx);
        }
    }
    std::sort(forbidden.begin(), forbidden.end());
    std::vector<double> xs;
    double left = xmin;
    for (const auto& [lo, hi] : forbidden) {
        if (lo >= left) {
            xs.push_back(std::clamp(cx, left, std::min(lo, xmax)));
        }
        left = std::max(left, hi);
        if (left > xmax) {
            break;
        }
    }
    if (left <= xmax) {
        xs.push_back(std::clamp(cx, left, xmax));
    }
    std::stable_sort(xs.begin(), xs.end(),
                     [cx](double a, double b) { return std::abs(a - cx) < std::abs(b - cx); });
    return xs;
}

std::optional<ClearLabel> sweep_clear_refdes(
    const Box4& court, const std::string& ref, double size,
    const SilkBoxIndex& occupied, const SilkBoxIndex& placed,
    const Box4& bounds, double pad, QuantizationCounts* counts) {
    const auto shape = text_box(ref, 0, 0, size, 0.15);
    const double hx = (shape.x1 - shape.x0) / 2 + pad;
    const double hy = (shape.y1 - shape.y0) / 2 + pad;
    const double max_reach = refdes_max_reach_mm.value;
    const double xmin = std::max(bounds.x0 + hx, court.x0 - max_reach);
    const double xmax = std::min(bounds.x1 - hx, court.x1 + max_reach);
    const double ymin = std::max(bounds.y0 + hy, court.y0 - max_reach);
    const double ymax = std::min(bounds.y1 - hy, court.y1 + max_reach);
    if (xmin > xmax || ymin > ymax) {
        return std::nullopt;
    }
    const double cx = (court.x0 + court.x1) / 2;
    const double cy = (court.y0 + court.y1) / 2;
    const auto obstacles = collect_sweep_obstacles(occupied, placed);
    for (double y : collect_sweep_ys(obstacles, ymin, ymax, cy, hy)) {
        for (double x : sweep_row_xs(obstacles, y, hx, hy, xmin, xmax, cx)) {
            const double gap_x = std::max({court.x0 - x, x - court.x1, 0.0});
            const double gap_y = std::max({court.y0 - y, y - court.y1, 0.0});
            if (std::hypot(gap_x, gap_y) > max_reach) {
                continue;
            }
            const auto box = text_box(ref, x, y, size, 0.15);
            const Box4 padded{box.x0 - pad, box.y0 - pad, box.x1 + pad, box.y1 + pad};
            if (!occupied.hits(padded, counts) && !placed.hits(padded, counts)) {
                return ClearLabel{x, y, box, std::hypot(x - cx, y - cy)};
            }
        }
    }
    return std::nullopt;
}

void try_shrink_refdes(
    const Box4& court, const std::string& ref, double size,
    const SilkBoxIndex& occupied, const SilkBoxIndex& placed,
    const std::optional<Box4>& bound_opt, double min_size, double far_off,
    double pen_eps, double off_improve, const std::vector<double>& shrinks,
    QuantizationCounts* counts, double& tx, double& ty, Box4& nbox,
    double& off, double& new_size, double& cur_pen) {
    std::set<double> tried;
    tried.insert(refdes_size_precision3dp(size, counts));
    for (double shrink : shrinks) {
        const double s2 = std::max(refdes_size_precision3dp(size * shrink, counts), min_size);
        if (tried.count(s2) != 0 || s2 >= size) {
            continue;
        }
        tried.insert(s2);
        const ClearLabel alt = place_clear_label(
            court.x0, court.y0, court.x1, court.y1, ref, s2, occupied,
            &placed, bound_opt, counts);
        const double pen2 = occupied.pen(alt.box, counts) + placed.pen(alt.box, counts);
        if ((pen2 < cur_pen - pen_eps)
            || (cur_pen <= 0.0 && alt.extra < off - off_improve)) {
            tx = alt.x;
            ty = alt.y;
            nbox = alt.box;
            off = alt.extra;
            new_size = s2;
            cur_pen = pen2;
            if (cur_pen <= 0.0 && off <= far_off) {
                break;
            }
        }
    }
}

}

Box4 text_box(const std::string& txt, double x, double y, double size,
              double margin) {
    const double thick = std::max(0.12, size * 0.15);
    const double n = static_cast<double>(std::max<std::size_t>(txt.size(), 1));
    const double w = silk_product(n, size) + thick;
    const double h = size + thick;
    return Box4{x - w / 2.0 - margin, y - h / 2.0 - margin,
                x + w / 2.0 + margin, y + h / 2.0 + margin};
}

SilkBoxIndex::SilkBoxIndex(double cell) : cell_(cell) {
    if (!std::isfinite(cell) || cell <= 0.0) {
        throw std::runtime_error("SilkBoxIndex: cell required");
    }
}

int SilkBoxIndex::cell_of(double value, QuantizationCounts* counts) const {
    return silk_cell_floor(value, cell_, counts);
}

std::uint64_t SilkBoxIndex::key(int gx, int gy) const {
    return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(gx)) << 32)
        | static_cast<std::uint32_t>(gy);
}

void SilkBoxIndex::add(const Box4& box, QuantizationCounts* counts) {
    if (!(box.x0 <= box.x1 && box.y0 <= box.y1)) {
        throw std::invalid_argument("SilkBoxIndex: ordered box required");
    }
    const int gx0 = cell_of(box.x0, counts);
    const int gy0 = cell_of(box.y0, counts);
    const int gx1 = cell_of(box.x1, counts);
    const int gy1 = cell_of(box.y1, counts);
    if (boxes_.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        throw std::overflow_error("SilkBoxIndex: box index must fit int");
    }
    const int i = static_cast<int>(boxes_.size());
    boxes_.push_back(box);
    for (std::int64_t gx = gx0; gx <= gx1; ++gx) {
        for (std::int64_t gy = gy0; gy <= gy1; ++gy) {
            cells_[key(static_cast<int>(gx), static_cast<int>(gy))].push_back(i);
        }
    }
}

std::vector<int> SilkBoxIndex::near(const Box4& box, QuantizationCounts* counts) const {
    if (!(box.x0 <= box.x1 && box.y0 <= box.y1)) {
        throw std::invalid_argument("SilkBoxIndex: ordered box required");
    }
    const int gx0 = cell_of(box.x0, counts);
    const int gy0 = cell_of(box.y0, counts);
    const int gx1 = cell_of(box.x1, counts);
    const int gy1 = cell_of(box.y1, counts);
    if (gx0 == gx1 && gy0 == gy1) {
        const auto it = cells_.find(key(gx0, gy0));
        if (it == cells_.end()) {
            return {};
        }
        return it->second;
    }
    std::set<int> uniq;
    for (std::int64_t gx = gx0; gx <= gx1; ++gx) {
        for (std::int64_t gy = gy0; gy <= gy1; ++gy) {
            const auto it = cells_.find(key(static_cast<int>(gx), static_cast<int>(gy)));
            if (it == cells_.end()) {
                continue;
            }
            uniq.insert(it->second.begin(), it->second.end());
        }
    }
    return {uniq.begin(), uniq.end()};
}

double SilkBoxIndex::pen(const Box4& gb, QuantizationCounts* counts) const {
    double acc = 0.0;
    for (int i : near(gb, counts)) {
        acc += overlap_area(gb, boxes_[static_cast<std::size_t>(i)]);
    }
    return acc;
}

bool SilkBoxIndex::hits(const Box4& gb, QuantizationCounts* counts) const {
    for (int i : near(gb, counts)) {
        if (overlap_area(gb, boxes_[static_cast<std::size_t>(i)]) > 0.0) {
            return true;
        }
    }
    return false;
}

ClearLabel place_clear_label(double cx0, double cy0, double cx1, double cy1,
                             const std::string& label, double size,
                             const SilkBoxIndex& occupied,
                             const SilkBoxIndex* placed,
                             const std::optional<Box4>& bounds,
                             QuantizationCounts* counts) {
    const double thick = std::max(0.12, size * 0.15);
    const double n = static_cast<double>(std::max<std::size_t>(label.size(), 1));
    const double w = silk_product(n, size) + thick;
    const double h = size + thick;
    LabelSearchState state;
    if (const auto hit = search_label_rings(
            cx0, cy0, cx1, cy1, label, size, w, h, occupied, placed, bounds,
            counts, state)) {
        return *hit;
    }
    if (const auto hit = search_label_orbit(
            cx0, cy0, cx1, cy1, label, size, w, h, occupied, placed, bounds,
            counts, state)) {
        return *hit;
    }
    return state.have_best ? state.best : state.best_any;
}

RefdesMove place_refdes(
    const Box4& court, const std::string& ref, double size, const Box4& box,
    const SilkBoxIndex& occupied, const SilkBoxIndex& placed,
    const Box4& bounds, double fx, double fy, double ca, double sa,
    double min_size, double box_pad, double far_off, double pen_eps,
    double off_improve, const std::vector<double>& shrinks,
    QuantizationCounts* counts) {
    const Box4 padded{box.x0 - box_pad, box.y0 - box_pad, box.x1 + box_pad,
                      box.y1 + box_pad};
    if (!occupied.hits(padded, counts) && !placed.hits(padded, counts)) {
        return RefdesMove{false, 0.0, 0.0, size, box};
    }
    const std::optional<Box4> bound_opt{bounds};
    const ClearLabel hit = place_clear_label(
        court.x0, court.y0, court.x1, court.y1, ref, size, occupied, &placed,
        bound_opt, counts);
    double tx = hit.x;
    double ty = hit.y;
    Box4 nbox = hit.box;
    double off = hit.extra;
    double new_size = size;
    double cur_pen = occupied.pen(nbox, counts) + placed.pen(nbox, counts);
    if (off > far_off || cur_pen > 0.0) {
        try_shrink_refdes(court, ref, size, occupied, placed, bound_opt, min_size,
                          far_off, pen_eps, off_improve, shrinks, counts, tx, ty,
                          nbox, off, new_size, cur_pen);
    }
    if (cur_pen > 0) {
        if (const auto clear = sweep_clear_refdes(
                court, ref, new_size, occupied, placed, bounds, box_pad, counts)) {
            tx = clear->x;
            ty = clear->y;
            nbox = clear->box;
        }
    }
    const double dx = tx - fx;
    const double dy = ty - fy;
    return RefdesMove{
        true,
        refdes_pose_precision4dp(silk_product(dx, ca) - silk_product(dy, sa), counts),
        refdes_pose_precision4dp(silk_product(dx, sa) + silk_product(dy, ca), counts),
        new_size, nbox};
}

std::tuple<double, double, double, double, double, double> refdes_hit_court(
    double fx, double fy, double ca, double sa, double lx, double ly,
    const std::optional<Box4>& court) {
    const auto pt = pack_split_detail::turn_point_cs(fx, fy, lx, ly, ca, sa);
    if (court.has_value()) {
        return {pt.first, pt.second, court->x0, court->y0, court->x1, court->y1};
    }
    return {pt.first, pt.second, pt.first - 1.0, pt.second - 1.0, pt.first + 1.0, pt.second + 1.0};
}

}
