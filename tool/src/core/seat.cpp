#include "schgen/seat.hpp"
#include "schgen/occupancy.hpp"

#include <algorithm>
#include <cmath>
#include <functional>
#include <stdexcept>
#include <utility>

namespace schgen {
namespace {

constexpr double kUnreachable = 1e9;

Box4 union_boxes(const std::vector<Box4>& boxes) {
    Box4 u{boxes[0].x0, boxes[0].y0, boxes[0].x1, boxes[0].y1};
    for (const Box4& b : boxes) {
        u.x0 = std::min(u.x0, b.x0);
        u.y0 = std::min(u.y0, b.y0);
        u.x1 = std::max(u.x1, b.x1);
        u.y1 = std::max(u.y1, b.y1);
    }
    return u;
}

struct Att3 {
    const BoundGroup* g;
    bool has_u;
    Box4 u;
};

struct RepCol {
    const Att3* a;
    double dx;
};

double span_gap_1d(double a0, double a1, double b0, double b1) {
    double d = a0 - b1;
    const double q = b0 - a1;
    if (q > d) d = q;
    return d < 0.0 ? 0.0 : d;
}

void fill_rel_off(double cx, double cy, const std::vector<Box4>& rel,
                  std::vector<Box4>& rel_off, bool& have_off) {
    if (have_off) return;
    rel_off.clear();
    rel_off.reserve(rel.size());
    for (const Box4& rb_i : rel) {
        rel_off.push_back(Box4{cx + rb_i.x0, cy + rb_i.y0, cx + rb_i.x1, cy + rb_i.y1});
    }
    have_off = true;
}

double min_boxes_gap(const std::vector<Box4>& targets, const std::vector<Box4>& rel_off) {
    double best = kUnreachable;
    for (const Box4& tb : targets) {
        for (const Box4& ro : rel_off) {
            const double g = box_gap(tb, ro);
            if (g < best) best = g;
        }
    }
    return best;
}

bool check_att_y(double cx, double cy, double cu1, double cu3, bool has_ru,
                 const std::vector<Att3>& att3, const std::vector<double>& att_dx,
                 const std::vector<Box4>& rel, std::vector<Box4>& rel_off,
                 bool& have_off, double& dsum) {
    for (std::size_t i = 0; i < att3.size(); ++i) {
        const Att3& a = att3[i];
        if (!a.has_u || !has_ru) {
            if (kUnreachable > a.g->limit) return false;
            dsum += kUnreachable;
            continue;
        }
        const double dy = span_gap_1d(a.u.y0, a.u.y1, cu1, cu3);
        const double lb = std::hypot(att_dx[i], dy);
        if (lb > a.g->limit) return false;
        fill_rel_off(cx, cy, rel, rel_off, have_off);
        const double best = min_boxes_gap(a.g->boxes, rel_off);
        if (best < lb) {
            throw std::runtime_error(
                "seat LB TRIPWIRE: exact attractor gap below union bound");
        }
        if (best > a.g->limit) return false;
        dsum += best;
    }
    return true;
}

bool check_rep_y(double cx, double cy, double cu1, double cu3, bool has_ru,
                 const std::vector<RepCol>& col_rep, const std::vector<Box4>& rel,
                 std::vector<Box4>& rel_off, bool& have_off) {
    for (const RepCol& rc : col_rep) {
        const Att3& a = *rc.a;
        if (!a.has_u || !has_ru) {
            if (kUnreachable < a.g->limit) return false;
            continue;
        }
        const double dy = span_gap_1d(a.u.y0, a.u.y1, cu1, cu3);
        const double lb = std::hypot(rc.dx, dy);
        if (lb >= a.g->limit) continue;
        fill_rel_off(cx, cy, rel, rel_off, have_off);
        const double best = min_boxes_gap(a.g->boxes, rel_off);
        if (best < lb) {
            throw std::runtime_error(
                "seat LB TRIPWIRE: exact repulsor gap below union bound");
        }
        if (best < a.g->limit) return false;
    }
    return true;
}

bool prepare_scan_column(double cx, double halo, const Box4& rb, bool has_ru,
                         const Box4& ru, bool ys_finite,
                         const std::vector<Box4>& placed,
                         const std::vector<Box4>& forbid,
                         const std::vector<Subject>& subjects,
                         const std::vector<Att3>& att3,
                         const std::vector<Att3>& rep3,
                         std::vector<Box4>& col_placed,
                         std::vector<Box4>& col_forbid,
                         std::vector<const Subject*>& col_subjects,
                         std::vector<double>& att_dx,
                         std::vector<RepCol>& col_rep) {
    const double b0 = cx + rb.x0;
    const double b2 = cx + rb.x1;
    const double h0 = b0 - halo;
    const double h2 = b2 + halo;
    const double cu0 = cx + ru.x0;
    const double cu2 = cx + ru.x1;
    att_dx.resize(att3.size());
    for (std::size_t i = 0; i < att3.size(); ++i) {
        const Att3& a = att3[i];
        if (!a.has_u || !has_ru) {
            if (kUnreachable > a.g->limit) return false;
            att_dx[i] = 0.0;
            continue;
        }
        const double dx = span_gap_1d(a.u.x0, a.u.x1, cu0, cu2);
        att_dx[i] = dx;
        if (ys_finite && std::isfinite(a.g->limit) && std::isfinite(a.u.y0)
            && std::isfinite(a.u.y1) && std::isfinite(ru.y0) && std::isfinite(ru.y1)
            && dx > a.g->limit) {
            return false;
        }
    }
    col_placed.clear();
    for (const Box4& q : placed) {
        if (h0 < q.x1 && h2 > q.x0) col_placed.push_back(q);
    }
    col_forbid.clear();
    for (const Box4& f : forbid) {
        if (h0 < f.x1 && h2 > f.x0) col_forbid.push_back(f);
    }
    col_subjects.clear();
    for (const Subject& sb : subjects) {
        if (b0 - sb.need < sb.box.x1 && b2 + sb.need > sb.box.x0) col_subjects.push_back(&sb);
    }
    col_rep.clear();
    for (const Att3& a : rep3) {
        if (!a.has_u || !has_ru) {
            col_rep.push_back(RepCol{&a, 0.0});
            continue;
        }
        const double dx = span_gap_1d(a.u.x0, a.u.x1, cu0, cu2);
        if (ys_finite && std::isfinite(a.g->limit) && std::isfinite(a.u.y0)
            && std::isfinite(a.u.y1) && std::isfinite(ru.y0) && std::isfinite(ru.y1)
            && dx >= a.g->limit) {
            continue;
        }
        col_rep.push_back(RepCol{&a, dx});
    }
    return true;
}

bool y_clear_boxes(double h1, double h3, const std::vector<Box4>& col_boxes) {
    for (const Box4& q : col_boxes) {
        if (h1 < q.y1 && h3 > q.y0) return false;
    }
    return true;
}

bool y_clear_subjects(double b1, double b3, const std::vector<const Subject*>& col_subjects) {
    for (const Subject* sb : col_subjects) {
        if (b1 - sb->need < sb->box.y1 && b3 + sb->need > sb->box.y0) return false;
    }
    return true;
}

double align_distance(double cx, double cy, const std::vector<AlignTerm>& arr) {
    double dis = 0.0;
    for (const AlignTerm& t : arr) {
        const double px = cx + t.rxc;
        const double py = cy + t.ryc;
        double best = kUnreachable;
        for (const auto& [qx, qy] : t.pts) {
            const double man = std::abs(px - qx) + std::abs(py - qy);
            if (man < best) best = man;
        }
        dis += best;
    }
    return dis;
}

void build_scan_axis(double center, int n, double step, std::vector<double>& out) {
    out.reserve(static_cast<std::size_t>(2 * n + 1));
    for (int g = -n; g <= n; ++g) {
        out.push_back(py_round(center + g * step, 4));
    }
}

std::vector<Att3> build_bound_groups(const std::vector<BoundGroup>& groups) {
    std::vector<Att3> out;
    out.reserve(groups.size());
    for (const BoundGroup& g : groups) {
        out.push_back(g.boxes.empty() ? Att3{&g, false, Box4{}} : Att3{&g, true, union_boxes(g.boxes)});
    }
    return out;
}

void scan_column_y(double cx, double rot, double halo, double net_w, const Box4& rb,
                   bool has_ru, const Box4& ru, const std::vector<double>& ys,
                   const std::vector<Box4>& col_placed, const std::vector<Box4>& col_forbid,
                   const std::vector<const Subject*>& col_subjects,
                   const std::vector<Att3>& att3, const std::vector<double>& att_dx,
                   const std::vector<RepCol>& col_rep, const std::vector<Box4>& rel,
                   const std::vector<AlignTerm>& arr, std::vector<Box4>& rel_off,
                   std::vector<SeatHit>& scored) {
    for (const double cy : ys) {
        const double b1 = cy + rb.y0;
        const double b3 = cy + rb.y1;
        if (!y_clear_boxes(b1 - halo, b3 + halo, col_placed)
            || !y_clear_boxes(b1 - halo, b3 + halo, col_forbid)) {
            continue;
        }
        const double cu1 = cy + ru.y0;
        const double cu3 = cy + ru.y1;
        double dsum = 0.0;
        bool have_off = false;
        if (!check_att_y(cx, cy, cu1, cu3, has_ru, att3, att_dx, rel, rel_off, have_off, dsum)) continue;
        if (!check_rep_y(cx, cy, cu1, cu3, has_ru, col_rep, rel, rel_off, have_off)) continue;
        if (!y_clear_subjects(b1, b3, col_subjects)) continue;
        scored.push_back(SeatHit{
            py_round(dsum + net_w * align_distance(cx, cy, arr), 4),
            std::abs(cx), std::abs(cy), rot, cx, cy});
    }
}

}

double box_gap(const Box4& a, const Box4& b) {
    double dx = a.x0 - b.x1;
    const double qx = b.x0 - a.x1;
    if (qx > dx) {
        dx = qx;
    }
    if (dx < 0.0) {
        dx = 0.0;
    }
    double dy = a.y0 - b.y1;
    const double qy = b.y0 - a.y1;
    if (qy > dy) {
        dy = qy;
    }
    if (dy < 0.0) {
        dy = 0.0;
    }
    return std::hypot(dx, dy);
}

bool boxes_overlap(const Box4& a, const Box4& b, double halo) {
    return a.x0 - halo < b.x1 && a.x1 + halo > b.x0
        && a.y0 - halo < b.y1 && a.y1 + halo > b.y0;
}

bool spot_free(const Box4& bx, double pad,
               const std::vector<Box4>& parts,
               const std::vector<Box4>& segs,
               const std::vector<Box4>& ncs) {
    for (const Box4& b : parts) {
        if (bx.x0 - pad < b.x1 && bx.x1 + pad > b.x0
            && bx.y0 - pad < b.y1 && bx.y1 + pad > b.y0) {
            return false;
        }
    }
    for (const Box4& s : segs) {
        if (bx.x0 < s.x1 && bx.x1 > s.x0 && bx.y0 < s.y1 && bx.y1 > s.y0) {
            return false;
        }
    }
    for (const Box4& n : ncs) {
        if (bx.x0 - pad < n.x1 && bx.x1 + pad > n.x0
            && bx.y0 - pad < n.y1 && bx.y1 + pad > n.y0) {
            return false;
        }
    }
    return true;
}

SeatList seat_scan(
    double tcx, double tcy, int n, double step, double halo, double net_w,
    int cap,
    const std::vector<Box4>& placed,
    const std::vector<Box4>& forbid,
    const std::vector<Subject>& subjects,
    const std::vector<BoundGroup>& attract,
    const std::vector<BoundGroup>& repulse,
    const std::vector<double>& rots,
    const std::vector<std::vector<Box4>>& rel_pads,
    const std::vector<Box4>& body,
    const std::vector<std::vector<AlignTerm>>& align) {
    if (rots.size() != rel_pads.size() || rots.size() != body.size()
        || rots.size() != align.size()) {
        throw std::runtime_error("seat_scan: rotation tables are different lengths");
    }
    std::vector<double> xs;
    std::vector<double> ys;
    build_scan_axis(tcx, n, step, xs);
    build_scan_axis(tcy, n, step, ys);
    const bool ys_finite = std::isfinite(tcy) && std::isfinite(step);
    const std::vector<Att3> att3 = build_bound_groups(attract);
    const std::vector<Att3> rep3 = build_bound_groups(repulse);
    std::vector<Box4> col_placed;
    std::vector<Box4> col_forbid;
    std::vector<const Subject*> col_subjects;
    std::vector<double> att_dx;
    std::vector<RepCol> col_rep;
    std::vector<Box4> rel_off;
    std::vector<SeatHit> scored;
    for (std::size_t ri = 0; ri < rots.size(); ++ri) {
        const bool has_ru = !rel_pads[ri].empty();
        const Box4 ru = has_ru ? union_boxes(rel_pads[ri]) : Box4{};
        for (const double cx : xs) {
            if (!prepare_scan_column(cx, halo, body[ri], has_ru, ru, ys_finite, placed, forbid, subjects,
                                     att3, rep3, col_placed, col_forbid, col_subjects, att_dx, col_rep)) {
                continue;
            }
            scan_column_y(cx, rots[ri], halo, net_w, body[ri], has_ru, ru, ys,
                          col_placed, col_forbid, col_subjects, att3, att_dx, col_rep,
                          rel_pads[ri], align[ri], rel_off, scored);
        }
    }
    std::stable_sort(scored.begin(), scored.end(),
                     [](const SeatHit& a, const SeatHit& b) {
                         if (a.score != b.score) return a.score < b.score;
                         if (a.abs_x != b.abs_x) return a.abs_x < b.abs_x;
                         if (a.abs_y != b.abs_y) return a.abs_y < b.abs_y;
                         return a.rot < b.rot;
                     });
    SeatList out;
    out.truncated = cap >= 0 && static_cast<int>(scored.size()) > cap;
    if (out.truncated) {
        scored.resize(static_cast<std::size_t>(cap));
    }
    out.hits = std::move(scored);
    return out;
}

namespace {

double pins_to_target(double cx, double cy, const std::vector<Box4>& pads,
                      const std::vector<Box4>& targets) {
    double best = kUnreachable;
    for (const Box4& tb : targets) {
        for (const Box4& rb : pads) {
            const Box4 qb{cx + rb.x0, cy + rb.y0, cx + rb.x1, cy + rb.y1};
            const double g = box_gap(tb, qb);
            if (g < best) {
                best = g;
            }
        }
    }
    return best;
}

}  // namespace

CandList seat_candidates(
    double tcx, double tcy, int n, double step, double halo,
    double bound_eff, double keep_min, bool forbid_plus_x, int cap,
    const Box4& icb,
    const std::vector<Box4>& skeleton,
    const std::vector<double>& rots,
    const std::vector<Box4>& bodies,
    const std::vector<std::vector<Box4>>& rel_pads,
    const std::vector<Box4>& target_pins,
    const std::vector<Box4>& keep_pins) {
    if (rots.size() != bodies.size() || rots.size() != rel_pads.size()) {
        throw std::runtime_error(
            "seat_candidates: rotation tables are different lengths");
    }
    std::vector<double> xs;
    std::vector<double> ys;
    build_scan_axis(tcx, n, step, xs);
    build_scan_axis(tcy, n, step, ys);
    std::vector<CandHit> scored;
    std::vector<Box4> col_skel;
    for (std::size_t ri = 0; ri < rots.size(); ++ri) {
        const Box4 rb = bodies[ri];
        for (const double cx : xs) {
            const double b0 = cx + rb.x0;
            const double b2 = cx + rb.x1;
            if (forbid_plus_x && b2 + halo > icb.x1) continue;
            const bool icb_x_hit = b0 - halo < icb.x1 && b2 + halo > icb.x0;
            col_skel.clear();
            for (const Box4& s : skeleton) {
                if (b0 - halo < s.x1 && b2 + halo > s.x0) col_skel.push_back(s);
            }
            for (const double cy : ys) {
                const double b1 = cy + rb.y0;
                const double b3 = cy + rb.y1;
                if (icb_x_hit && b1 - halo < icb.y1 && b3 + halo > icb.y0) continue;
                if (!y_clear_boxes(b1 - halo, b3 + halo, col_skel)) continue;
                const double dist = pins_to_target(cx, cy, rel_pads[ri], target_pins);
                if (dist > bound_eff) continue;
                if (!keep_pins.empty() && pins_to_target(cx, cy, rel_pads[ri], keep_pins) < keep_min) continue;
                scored.push_back(CandHit{
                    py_round(dist, 4), std::abs(cx), std::abs(cy), rots[ri], cx, cy, Box4{b0, b1, b2, b3}});
            }
        }
    }
    std::stable_sort(scored.begin(), scored.end(),
                     [](const CandHit& a, const CandHit& b) {
                         if (a.dist != b.dist) return a.dist < b.dist;
                         if (a.abs_x != b.abs_x) return a.abs_x < b.abs_x;
                         if (a.abs_y != b.abs_y) return a.abs_y < b.abs_y;
                         return a.rot < b.rot;
                     });
    CandList out;
    out.truncated = cap >= 0 && static_cast<int>(scored.size()) > cap;
    if (out.truncated) {
        scored.resize(static_cast<std::size_t>(cap));
    }
    out.hits = std::move(scored);
    return out;
}

DfsResult seat_dfs(const std::vector<std::vector<Box4>>& cand_boxes,
                   const std::vector<Box4>& skeleton,
                   double halo, int node_budget) {
    for (const auto& row : cand_boxes) {
        for (const Box4& b : row) {
            for (const Box4& q : skeleton) {
                if (boxes_overlap(b, q, halo)) {
                    throw std::runtime_error(
                        "seat DFS TRIPWIRE: candidate conflicts with the "
                        "skeleton under halo — _candidates no longer "
                        "pre-clears the skeleton, or the expanded-box kernel "
                        "drifted from boxes_overlap");
                }
            }
        }
    }
    DfsResult out;
    const int n_ord = static_cast<int>(cand_boxes.size());
    out.pick.assign(static_cast<std::size_t>(n_ord), -1);
    std::vector<Box4> stack;
    std::function<bool(int)> bt = [&](int i) -> bool {
        if (i == n_ord) {
            return true;
        }
        out.nodes += 1;
        if (out.nodes > node_budget) {
            out.budget_hit = true;
            return false;
        }
        for (std::size_t k = 0; k < cand_boxes[static_cast<std::size_t>(i)].size();
             ++k) {
            const Box4& b = cand_boxes[static_cast<std::size_t>(i)][k];
            const double e0 = b.x0 - halo;
            const double e1 = b.y0 - halo;
            const double e2 = b.x1 + halo;
            const double e3 = b.y1 + halo;
            bool hit = false;
            for (const Box4& q : stack) {
                if (e0 < q.x1 && e2 > q.x0 && e1 < q.y1 && e3 > q.y0) {
                    hit = true;
                    break;
                }
            }
            if (hit) {
                continue;
            }
            out.pick[static_cast<std::size_t>(i)] = static_cast<int>(k);
            stack.push_back(b);
            if (bt(i + 1)) {
                return true;
            }
            stack.pop_back();
            out.pick[static_cast<std::size_t>(i)] = -1;
        }
        return false;
    };
    out.solved = bt(0);
    return out;
}

bool corridor_free(double y, double xa, double xb,
                   const std::vector<Box4>& boxes,
                   const std::vector<Seg2>& segs, double seg_pad) {
    const double x0 = std::min(xa, xb);
    const double x1 = std::max(xa, xb);
    for (const Box4& b : boxes) {
        if (b.y0 + 1e-6 < y && y < b.y1 - 1e-6 && b.x0 < x1 && b.x1 > x0) {
            return false;
        }
    }
    for (const Seg2& s : segs) {
        const double sx0 = std::min(s.x0, s.x1);
        const double sx1 = std::max(s.x0, s.x1);
        const double sy0 = std::min(s.y0, s.y1);
        const double sy1 = std::max(s.y0, s.y1);
        if (sy0 - seg_pad <= y && y <= sy1 + seg_pad
            && sx0 - seg_pad <= x1 && sx1 + seg_pad >= x0) {
            return false;
        }
    }
    return true;
}

bool corridor_clear_vert(double x, double y_pin, double ty,
                         const std::vector<Box4>& boxes,
                         const std::vector<Seg2>& segs, double seg_pad) {
    const double y0 = std::min(y_pin, ty);
    const double y1 = std::max(y_pin, ty);
    for (const Box4& b : boxes) {
        if (b.x0 - 0.2 < x && x < b.x1 + 0.2
            && b.y0 < y1 - 1e-6 && b.y1 > y0 + 1e-6
            && !(std::abs(b.y0 - y_pin) < 1e-6 || std::abs(b.y1 - y_pin) < 1e-6)) {
            return false;
        }
    }
    for (const Seg2& s : segs) {
        const double sx0 = std::min(s.x0, s.x1);
        const double sx1 = std::max(s.x0, s.x1);
        const double sy0 = std::min(s.y0, s.y1);
        const double sy1 = std::max(s.y0, s.y1);
        if (sx0 - 0.2 <= x && x <= sx1 + 0.2
            && sy0 - 0.2 <= y1 && sy1 + 0.2 >= y0
            && !(sy0 == sy1 && std::abs(sy0 - y_pin) < 1e-6)) {
            return false;
        }
    }
    (void)seg_pad;
    return true;
}

bool cell_free_point(double x, double y,
                     const std::vector<Box4>& boxes,
                     const std::vector<Seg2>& segs, double seg_pad) {
    for (const Box4& b : boxes) {
        if (b.x0 + 1e-6 < x && x < b.x1 - 1e-6
            && b.y0 + 1e-6 < y && y < b.y1 - 1e-6) {
            return false;
        }
    }
    for (const Seg2& s : segs) {
        const double sx0 = std::min(s.x0, s.x1);
        const double sx1 = std::max(s.x0, s.x1);
        const double sy0 = std::min(s.y0, s.y1);
        const double sy1 = std::max(s.y0, s.y1);
        if (sx0 - seg_pad <= x && x <= sx1 + seg_pad
            && sy0 - seg_pad <= y && y <= sy1 + seg_pad) {
            return false;
        }
    }
    return true;
}

}  // namespace schgen
