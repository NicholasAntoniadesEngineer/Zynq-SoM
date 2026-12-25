#include "pcb_silk_internal.hpp"

namespace schgen::pcb_emission::silk_detail {
namespace {

void subtract_interval(std::vector<Interval> &intervals, double c0, double c1, double eps) {
    if (c1 <= c0 + eps)
        return;
    std::vector<Interval> next;
    next.reserve(intervals.size() + 1);
    for (const Interval &iv : intervals) {
        if (c1 <= iv.t0 + eps || c0 >= iv.t1 - eps) {
            next.push_back(iv);
            continue;
        }
        if (iv.t0 + eps < c0)
            next.push_back({iv.t0, c0});
        if (c1 + eps < iv.t1)
            next.push_back({c1, iv.t1});
    }
    intervals.swap(next);
}

void subtract_box(std::vector<Interval> &intervals, double ax, double ay, double dx, double dy,
                  const Box4 &box, double eps) {
    if (intervals.empty())
        return;
    double c0 = 0, c1 = 1;
    if (clip_against_box(ax, ay, dx, dy, box, eps, c0, c1))
        subtract_interval(intervals, c0, c1, eps);
}

void subtract_committed_seg(std::vector<Interval> &intervals, double ax, double ay, double dx, double dy,
                            const Box4 &seg_aabb, const CommittedSeg &other, double margin, double eps) {
    if (intervals.empty())
        return;
    Box4 other_box = grow_rect(
        {std::min(other.ax, other.bx), std::min(other.ay, other.by),
         std::max(other.ax, other.bx), std::max(other.ay, other.by)},
        margin);
    if (aabb_disjoint(seg_aabb, other_box))
        return;
    double vx = other.bx - other.ax, vy = other.by - other.ay;
    double len = std::hypot(vx, vy);
    if (len <= eps) {
        subtract_box(intervals, ax, ay, dx, dy,
                     {other.ax - margin, other.ay - margin, other.ax + margin, other.ay + margin}, eps);
        return;
    }
    double ux = vx / len, uy = vy / len;
    double nx = -uy, ny = ux;
    double rx = ax - other.ax, ry = ay - other.ay;
    double au = rx * ux + ry * uy, av = rx * nx + ry * ny;
    double du = dx * ux + dy * uy, dv = dx * nx + dy * ny;
    subtract_box(intervals, au, av, du, dv, {-margin, -margin, len + margin, margin}, eps);
}

bool circle_ring_hits_box(double wcx, double wcy, double rad, const Box4 &b, double margin) {
    double cx_clamped = std::max(b.x0, std::min(wcx, b.x1));
    double cy_clamped = std::max(b.y0, std::min(wcy, b.y1));
    if (std::hypot(wcx - cx_clamped, wcy - cy_clamped) >= rad + margin)
        return false;
    if (rad <= margin)
        return true;
    double fx_far = std::max(std::fabs(wcx - b.x0), std::fabs(wcx - b.x1));
    double fy_far = std::max(std::fabs(wcy - b.y0), std::fabs(wcy - b.y1));
    return std::hypot(fx_far, fy_far) > rad - margin;
}

bool box_hits_obstacles_impl(const Box4 &cand, std::size_t sidx, double pad_margin,
                             const std::array<std::vector<PadObstacle>, labels::face_count> &obstacles,
                             SanitizeIndex &spatial, bool skip_vias, bool ring_circle) {
    const double ring_cx = (cand.x0 + cand.x1) / 2;
    const double ring_cy = (cand.y0 + cand.y1) / 2;
    const double ring_rad = (cand.x1 - cand.x0) / 2;
    spatial.obs[sidx].query(grow_rect(cand, pad_margin), spatial.scratch);
    for (const std::size_t oi : spatial.scratch) {
        const PadObstacle &obs = obstacles[sidx][oi];
        if (skip_vias && obs.is_via)
            continue;
        if ((ring_circle && obs.is_npth)
                ? circle_ring_hits_box(ring_cx, ring_cy, ring_rad, obs.box, pad_margin)
                : rects_intersect_open(cand, grow_rect(obs.box, pad_margin)))
            return true;
    }
    return false;
}

}

void SanitizeGrid::init() {
    cell_nm = layout::nearest_nm(silk_sanitize_cell_mm.value);
    if (cell_nm <= 0)
        cell_nm = 1;
}

layout::Nm SanitizeGrid::cell_of(double v) const {
    const layout::Nm nm = layout::nearest_nm(v);
    return nm >= 0 ? nm / cell_nm : -((-nm + cell_nm - 1) / cell_nm);
}

void SanitizeGrid::insert(std::size_t idx, const Box4 &b) {
    const layout::Nm gx0 = cell_of(b.x0);
    const layout::Nm gx1 = cell_of(b.x1);
    const layout::Nm gy0 = cell_of(b.y0);
    const layout::Nm gy1 = cell_of(b.y1);
    for (layout::Nm gx = gx0; gx <= gx1; ++gx)
        for (layout::Nm gy = gy0; gy <= gy1; ++gy)
            buckets[{gx, gy}].push_back(idx);
    if (stamp.size() <= idx)
        stamp.resize(idx + 1, 0);
}

void SanitizeGrid::query(const Box4 &b, std::vector<std::size_t> &out) {
    out.clear();
    ++gen;
    if (gen == 0) {
        std::fill(stamp.begin(), stamp.end(), 0);
        gen = 1;
    }
    const layout::Nm gx0 = cell_of(b.x0);
    const layout::Nm gx1 = cell_of(b.x1);
    const layout::Nm gy0 = cell_of(b.y0);
    const layout::Nm gy1 = cell_of(b.y1);
    for (layout::Nm gx = gx0; gx <= gx1; ++gx) {
        for (layout::Nm gy = gy0; gy <= gy1; ++gy) {
            const auto it = buckets.find({gx, gy});
            if (it == buckets.end())
                continue;
            for (const std::size_t idx : it->second) {
                if (stamp[idx] != gen) {
                    stamp[idx] = gen;
                    out.push_back(idx);
                }
            }
        }
    }
}

void SanitizeIndex::init(const std::array<std::vector<PadObstacle>, labels::face_count> &obstacles) {
    for (std::size_t s = 0; s < labels::face_count; ++s) {
        obs[s].init();
        boxes[s].init();
        segs[s].init();
        for (std::size_t i = 0; i < obstacles[s].size(); ++i)
            obs[s].insert(i, obstacles[s][i].box);
    }
}

void SanitizeIndex::add_box(std::size_t sidx, std::size_t idx, const CommittedBox &cb) {
    boxes[sidx].insert(idx, grow_rect(cb.box, cb.half_w));
}

void SanitizeIndex::add_seg(std::size_t sidx, std::size_t idx, const CommittedSeg &cs) {
    const Box4 b{std::min(cs.ax, cs.bx) - cs.half_w, std::min(cs.ay, cs.by) - cs.half_w,
                 std::max(cs.ax, cs.bx) + cs.half_w, std::max(cs.ay, cs.by) + cs.half_w};
    segs[sidx].insert(idx, b);
}

bool clip_against_box(double ax, double ay, double dx, double dy, const Box4 &box, double eps,
                      double &t0, double &t1) {
    std::array<std::pair<double, double>, layout::edge_count> planes{{{-dx, ax - box.x0},
                                                                      {dx, box.x1 - ax},
                                                                      {-dy, ay - box.y0},
                                                                      {dy, box.y1 - ay}}};
    for (const auto &[p_val, q_val] : planes) {
        if (std::fabs(p_val) <= eps) {
            if (q_val < 0)
                return false;
            continue;
        }
        double r = q_val / p_val;
        if (p_val < 0) {
            if (r > t1)
                return false;
            if (r > t0)
                t0 = r;
        } else {
            if (r < t0)
                return false;
            if (r < t1)
                t1 = r;
        }
    }
    return t0 < t1;
}

bool box_hits_obstacles(const Box4 &cand, std::size_t sidx, double pad_margin,
                        const std::array<std::vector<PadObstacle>, labels::face_count> &obstacles,
                        SanitizeIndex &spatial, bool skip_vias) {
    return box_hits_obstacles_impl(cand, sidx, pad_margin, obstacles, spatial, skip_vias, false);
}

bool box_hits_committed_boxes(const Box4 &cand, std::size_t sidx, double line_base,
                              std::size_t owner, bool ignore_same_owner_non_text,
                              const std::array<std::vector<CommittedBox>, labels::face_count> &committed_boxes,
                              SanitizeIndex &spatial) {
    spatial.boxes[sidx].query(grow_rect(cand, line_base), spatial.scratch);
    for (const std::size_t bi : spatial.scratch) {
        const CommittedBox &cb = committed_boxes[sidx][bi];
        if (ignore_same_owner_non_text && !cb.is_text && cb.owner == owner)
            continue;
        if (rects_intersect_open(cand, grow_rect(cb.box, line_base + cb.half_w)))
            return true;
    }
    return false;
}

std::vector<Interval> clip_world_segment(
    double ax, double ay, double bx, double by, double half_stroke, SilkSide side, std::size_t owner,
    const SanitizeClearance &clr,
    const std::array<std::vector<PadObstacle>, labels::face_count> &obstacles,
    const std::array<std::vector<CommittedBox>, labels::face_count> &committed_boxes,
    const std::array<std::vector<CommittedSeg>, labels::face_count> &committed_segs,
    SanitizeIndex &spatial) {
    double dx = bx - ax, dy = by - ay;
    double seg_len = std::hypot(dx, dy);
    if (seg_len <= clr.eps)
        return {};
    Box4 inset = inset_box(clr.board, clr.silk_edge_gap + half_stroke + clr.guard);
    if (inset.x0 >= inset.x1 || inset.y0 >= inset.y1)
        return {};
    double t0 = 0, t1 = 1;
    if (!clip_against_box(ax, ay, dx, dy, inset, clr.eps, t0, t1))
        return {};
    std::vector<Interval> intervals{{t0, t1}};
    Box4 seg_aabb{std::min(ax, bx), std::min(ay, by), std::max(ax, bx), std::max(ay, by)};
    std::size_t sidx = side_index(side);
    double pad_margin = clr.silk_pad_gap + half_stroke + clr.guard;
    spatial.obs[sidx].query(grow_rect(seg_aabb, pad_margin), spatial.scratch);
    for (const std::size_t oi : spatial.scratch) {
        Box4 grown = grow_rect(obstacles[sidx][oi].box, pad_margin);
        if (!aabb_disjoint(seg_aabb, grown))
            subtract_box(intervals, ax, ay, dx, dy, grown, clr.eps);
        if (intervals.empty())
            return {};
    }
    const double line_base = clr.silk_line_gap + half_stroke + clr.guard;
    const Box4 line_query = grow_rect(seg_aabb, line_base);
    spatial.boxes[sidx].query(line_query, spatial.scratch);
    for (const std::size_t bi : spatial.scratch) {
        const CommittedBox &cb = committed_boxes[sidx][bi];
        if (!cb.is_text && cb.owner == owner)
            continue;
        Box4 grown = grow_rect(cb.box, line_base + cb.half_w);
        if (!aabb_disjoint(seg_aabb, grown))
            subtract_box(intervals, ax, ay, dx, dy, grown, clr.eps);
        if (intervals.empty())
            return {};
    }
    spatial.segs[sidx].query(line_query, spatial.scratch);
    for (const std::size_t si : spatial.scratch) {
        const CommittedSeg &cs = committed_segs[sidx][si];
        if (cs.owner == owner)
            continue;
        subtract_committed_seg(intervals, ax, ay, dx, dy, seg_aabb, cs, line_base + cs.half_w, clr.eps);
        if (intervals.empty())
            return {};
    }
    std::vector<Interval> kept;
    kept.reserve(intervals.size());
    for (const Interval &iv : intervals) {
        if ((iv.t1 - iv.t0) * seg_len >= clr.min_seg_len)
            kept.push_back(iv);
    }
    return kept;
}

bool non_clippable_violates(
    const Box4 &prim_box, double half_stroke, SilkSide side, std::size_t owner, bool check_committed,
    const SanitizeClearance &clr,
    const std::array<std::vector<PadObstacle>, labels::face_count> &obstacles,
    const std::array<std::vector<CommittedBox>, labels::face_count> &committed_boxes,
    const std::array<std::vector<CommittedSeg>, labels::face_count> &committed_segs,
    SanitizeIndex &spatial, bool ring_circle) {
    Box4 inset = inset_box(clr.board, clr.silk_edge_gap + half_stroke + clr.guard);
    if (inset.x0 >= inset.x1 || inset.y0 >= inset.y1 || !rect_covers(inset, prim_box))
        return true;
    std::size_t sidx = side_index(side);
    double pad_margin = clr.silk_pad_gap + half_stroke + clr.guard;
    if (box_hits_obstacles_impl(prim_box, sidx, pad_margin, obstacles, spatial, false, ring_circle))
        return true;
    if (!check_committed)
        return false;
    const double line_base = clr.silk_line_gap + half_stroke + clr.guard;
    if (box_hits_committed_boxes(prim_box, sidx, line_base, owner, true, committed_boxes, spatial))
        return true;
    spatial.segs[sidx].query(grow_rect(prim_box, line_base), spatial.scratch);
    for (const std::size_t si : spatial.scratch) {
        const CommittedSeg &cs = committed_segs[sidx][si];
        if (cs.owner == owner)
            continue;
        Box4 expanded = grow_rect(prim_box, line_base + cs.half_w);
        double t0 = 0, t1 = 1;
        if (clip_against_box(cs.ax, cs.ay, cs.bx - cs.ax, cs.by - cs.ay, expanded, clr.eps, t0, t1))
            return true;
    }
    return false;
}

bool is_unchanged_intervals(const std::vector<Interval> &ivs, double eps) {
    return ivs.size() == 1 && ivs.front().t0 <= eps && ivs.front().t1 >= 1 - eps;
}

}
