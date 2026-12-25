#include "route_pcb_internal.hpp"

#include <algorithm>
#include <cmath>

namespace schgen::route::pcb_detail {

namespace {

struct Crossing {
    double x_mid = 0.0;
    Nm x_lo = 0;
    Nm x_hi = 0;
};

struct InscribedBest {
    std::optional<Box> box;
    bool fits_vip = false;
    __int128 area = 0;
    Nm min_dim = 0;
    bool has_anchor = false;
    __int128 anchor_d2 = 0;
};

std::vector<Point> normalize_poly_ring(const std::vector<Point>& raw_ring) {
    std::vector<Point> ring;
    ring.reserve(raw_ring.size());
    for (const Point pt : raw_ring) {
        if (ring.empty() || !(ring.back() == pt)) ring.push_back(pt);
    }
    if (ring.size() > 1 && ring.back() == ring.front()) ring.pop_back();
    return ring;
}

std::vector<Crossing> scanline_crossings(const std::vector<Point>& ring, Nm ry0, Nm ry1) {
    const double y_mid = (static_cast<double>(ry0) + static_cast<double>(ry1)) / 2.0;
    std::vector<Crossing> crossings;
    for (std::size_t idx = 0; idx < ring.size(); ++idx) {
        const Point a = ring[idx];
        const Point b = ring[(idx + 1) % ring.size()];
        if (std::min(a.y, b.y) > ry0 || std::max(a.y, b.y) < ry1 || a.y == b.y) continue;
        if (a.x == b.x) {
            crossings.push_back({static_cast<double>(a.x), a.x, a.x});
        } else {
            const double dy = static_cast<double>(b.y - a.y);
            const double dx = static_cast<double>(b.x - a.x);
            const double xm = static_cast<double>(a.x) + dx * (y_mid - static_cast<double>(a.y)) / dy;
            const double x0_d = static_cast<double>(a.x) + dx * (static_cast<double>(ry0 - a.y) / dy);
            const double x1_d = static_cast<double>(a.x) + dx * (static_cast<double>(ry1 - a.y) / dy);
            const Nm x_lo = static_cast<Nm>(std::floor(std::min(x0_d, x1_d)));
            const Nm x_hi = static_cast<Nm>(std::ceil(std::max(x0_d, x1_d)));
            crossings.push_back({xm, x_lo, x_hi});
        }
    }
    std::sort(crossings.begin(), crossings.end(),
              [](const Crossing& first, const Crossing& second) { return first.x_mid < second.x_mid; });
    return crossings;
}

PolyFit analyze_gr_poly(const std::vector<Point>& raw_ring) {
    PolyFit out;
    const std::vector<Point> ring = normalize_poly_ring(raw_ring);
    if (ring.size() <= 2) return out;
    std::vector<Nm> ys;
    ys.reserve(ring.size());
    for (const Point pt : ring) ys.push_back(pt.y);
    std::sort(ys.begin(), ys.end());
    ys.erase(std::unique(ys.begin(), ys.end()), ys.end());
    for (std::size_t yi = 0; yi + 1 < ys.size(); ++yi) {
        const Nm ry0 = ys[yi];
        const Nm ry1 = ys[yi + 1];
        if (ry1 <= ry0) continue;
        const std::vector<Crossing> crossings = scanline_crossings(ring, ry0, ry1);
        Slab slab{ry0, ry1, {}};
        for (std::size_t k = 0; k + 1 < crossings.size(); k += 2) {
            const Nm ix0 = crossings[k].x_hi;
            const Nm ix1 = crossings[k + 1].x_lo;
            if (ix0 < ix1) slab.inner.push_back({ix0, ix1});
            const Nm ox0 = crossings[k].x_lo;
            const Nm ox1 = crossings[k + 1].x_hi;
            if (ox0 < ox1) out.outer_slabs.push_back({ox0, ry0, ox1, ry1});
        }
        if (!slab.inner.empty()) out.slabs.push_back(std::move(slab));
    }
    return out;
}

std::vector<SlabInterval> intersect_slab_intervals(const std::vector<SlabInterval>& a_list,
                                                   const std::vector<SlabInterval>& b_list) {
    std::vector<SlabInterval> next;
    for (const SlabInterval& a : a_list) {
        for (const SlabInterval& b : b_list) {
            const Nm ix0 = std::max(a.x0, b.x0);
            const Nm ix1 = std::min(a.x1, b.x1);
            if (ix0 < ix1) next.push_back({ix0, ix1});
        }
    }
    return next;
}

void consider_inscribed_interval(const SlabInterval& iv, Nm y0, Nm y1, Nm vip_need, InscribedBest& best) {
    const Nm w = iv.x1 - iv.x0;
    const Nm h = y1 - y0;
    if (w <= 0 || h <= 0) return;
    const __int128 area = static_cast<__int128>(w) * static_cast<__int128>(h);
    const Nm min_dim = std::min(w, h);
    const bool fits_vip = min_dim >= vip_need;
    const bool has_anchor = iv.x0 <= 0 && 0 <= iv.x1 && y0 <= 0 && 0 <= y1;
    const Nm dx = 0 < iv.x0 ? iv.x0 : (0 > iv.x1 ? -iv.x1 : 0);
    const Nm dy = 0 < y0 ? y0 : (0 > y1 ? -y1 : 0);
    const __int128 d2 = static_cast<__int128>(dx) * dx + static_cast<__int128>(dy) * dy;
    bool better = !best.box.has_value();
    if (!better && fits_vip != best.fits_vip) better = fits_vip;
    if (!better && fits_vip == best.fits_vip && area != best.area) better = area > best.area;
    if (!better && fits_vip == best.fits_vip && area == best.area && min_dim != best.min_dim)
        better = min_dim > best.min_dim;
    if (!better && fits_vip == best.fits_vip && area == best.area && min_dim == best.min_dim &&
        has_anchor != best.has_anchor)
        better = has_anchor;
    if (!better && fits_vip == best.fits_vip && area == best.area && min_dim == best.min_dim &&
        has_anchor == best.has_anchor && d2 < best.anchor_d2)
        better = true;
    if (better) {
        best = {Box{iv.x0, y0, iv.x1, y1}, fits_vip, area, min_dim, has_anchor, d2};
    }
}

std::optional<Box> max_inscribed_box(const std::vector<Slab>& slabs, Nm vip_need) {
    InscribedBest best;
    for (std::size_t start = 0; start < slabs.size(); ++start) {
        std::vector<SlabInterval> active = slabs[start].inner;
        for (std::size_t end = start; end < slabs.size(); ++end) {
            if (end > start) {
                if (slabs[end].y0 != slabs[end - 1].y1) break;
                active = intersect_slab_intervals(active, slabs[end].inner);
            }
            if (active.empty()) break;
            const Nm y0 = slabs[start].y0;
            const Nm y1 = slabs[end].y1;
            if (y1 <= y0) continue;
            for (const SlabInterval& iv : active) consider_inscribed_interval(iv, y0, y1, vip_need, best);
        }
    }
    return best.box;
}

void append_box_diff(const Box& outer, const Box& cut, Nm sliver_tol, std::vector<Box>& out) {
    if (outer.x1 <= cut.x0 || outer.x0 >= cut.x1 || outer.y1 <= cut.y0 || outer.y0 >= cut.y1) {
        if (outer.x1 - outer.x0 >= sliver_tol && outer.y1 - outer.y0 >= sliver_tol) out.push_back(outer);
        return;
    }
    const auto push_if = [&](Nm x0, Nm y0, Nm x1, Nm y1) {
        if (x1 - x0 >= sliver_tol && y1 - y0 >= sliver_tol) out.push_back({x0, y0, x1, y1});
    };
    push_if(outer.x0, outer.y0, std::min(outer.x1, cut.x0), outer.y1);
    push_if(std::max(outer.x0, cut.x1), outer.y0, outer.x1, outer.y1);
    const Nm mx0 = std::max(outer.x0, cut.x0);
    const Nm mx1 = std::min(outer.x1, cut.x1);
    if (mx0 < mx1) {
        push_if(mx0, outer.y0, mx1, std::min(outer.y1, cut.y0));
        push_if(mx0, std::max(outer.y0, cut.y1), mx1, outer.y1);
    }
}

void expand_prim_bounds(CustomPadPrimitives& out, double x, double y, double half) {
    out.x0 = std::min(out.x0, x - half);
    out.y0 = std::min(out.y0, y - half);
    out.x1 = std::max(out.x1, x + half);
    out.y1 = std::max(out.y1, y + half);
    ++out.corners;
}

void collect_extra_primitive(const Sexpr& primitive, double half, CustomPadPrimitives& out) {
    out.has_non_poly = true;
    double px0 = 0.0, py0 = 0.0, px1 = 0.0, py1 = 0.0;
    bool have_p = false;
    const auto take_extra = [&](double x, double y) {
        expand_prim_bounds(out, x, y, half);
        px0 = have_p ? std::min(px0, x - half) : x - half;
        py0 = have_p ? std::min(py0, y - half) : y - half;
        px1 = have_p ? std::max(px1, x + half) : x + half;
        py1 = have_p ? std::max(py1, y + half) : y + half;
        have_p = true;
    };
    if (const Sexpr* points = child(primitive, "pts"))
        for (const Sexpr* at : children(*points, "xy"))
            take_extra(need(*at, 1, "pad outline"), need(*at, 2, "pad outline"));
    for (const char* point : {"start", "end", "center", "mid"})
        if (const Sexpr* at = child(primitive, point))
            take_extra(need(*at, 1, "pad outline"), need(*at, 2, "pad outline"));
    if (have_p) out.extra_boxes.push_back({nm(px0), nm(py0), nm(px1), nm(py1)});
}

CustomPadPrimitives collect_custom_pad_primitives(const Sexpr& pad, double wide, double tall) {
    CustomPadPrimitives out;
    out.x0 = -wide / 2;
    out.y0 = -tall / 2;
    out.x1 = wide / 2;
    out.y1 = tall / 2;
    const Sexpr* primitives = child(pad, "primitives");
    if (!primitives) {
        out.has_non_poly = true;
        return out;
    }
    for (const Sexpr& primitive : *list_of(*primitives)) {
        const std::string tag = head(primitive);
        if (tag == "primitives") continue;
        const Sexpr* stroke = child(primitive, "width");
        const double half = stroke ? need(*stroke, 1, "primitive width") / 2 : 0;
        if (tag == "gr_poly" && half == 0) {
            std::vector<Point> ring;
            if (const Sexpr* points = child(primitive, "pts"))
                for (const Sexpr* at : children(*points, "xy")) {
                    const double px = need(*at, 1, "pad outline"), py = need(*at, 2, "pad outline");
                    expand_prim_bounds(out, px, py, half);
                    ring.push_back({nm(px), nm(py)});
                }
            if (ring.size() <= 2) out.has_non_poly = true;
            else out.polys.push_back(std::move(ring));
        } else {
            collect_extra_primitive(primitive, half, out);
        }
    }
    return out;
}

void emit_custom_pad_guards(const Box& best_poly_box, const std::vector<Box>& poly_outer_slabs,
                            const std::vector<Box>& extra_boxes, const Frame& home, double angle,
                            const Item& item, Board& board, std::vector<Shape>& custom_part_shapes) {
    const Nm sliver_tol = static_cast<Nm>(custom_pad_sliver_tol.value);
    std::vector<Box> guard_boxes;
    for (const Box& slab : poly_outer_slabs) append_box_diff(slab, best_poly_box, sliver_tol, guard_boxes);
    for (const Box& extra : extra_boxes) append_box_diff(extra, best_poly_box, sliver_tol, guard_boxes);
    if (guard_boxes.empty()) return;
    const Nm pad_class_clear =
        item.net == no_net ? board.rules.classes.front().clearance
                           : board.rules.classes[board.nets[static_cast<std::size_t>(item.net)].net_class].clearance;
    const Nm ko_margin = std::max({item.clearance, pad_class_clear,
                                   static_cast<Nm>(constants::power_via_foreign_pad_dam.value)});
    std::size_t guard_seq = 0;
    for (const Box& gbox : guard_boxes) {
        custom_part_shapes.push_back(turned_box(gbox, angle, home));
        const Box grown = layout::grown(gbox, ko_margin);
        const Shape ko_shape = turned_box(grown, angle, home);
        const std::string ko_owner = "custom_pad_guard_" + item.owner + "_" + std::to_string(guard_seq++);
        if (item.net != no_net) board.iso_allowed[ko_owner] = {item.net};
        board.fixed.push_back({ItemKind::keepout, no_net, item.first, item.last, ko_shape, 0, ko_owner, 0});
    }
}

}

void resolve_custom_pad_shape(const Sexpr& pad, Point centre, double wide, double tall, double angle,
                              Item& item, Board& board, ReadNotes& read,
                              std::vector<Shape>& custom_part_shapes) {
    const CustomPadPrimitives prims = collect_custom_pad_primitives(pad, wide, tall);
    const Frame home{layout::to_mm(centre.x), layout::to_mm(centre.y), 0};
    std::optional<Box> best_poly_box;
    std::vector<Box> poly_outer_slabs;
    if (!prims.polys.empty()) {
        const Nm vip_need = board.rules.vias.empty() ? Nm{0} : board.rules.vias.front().pad;
        for (const std::vector<Point>& ring : prims.polys) {
            const PolyFit fit = analyze_gr_poly(ring);
            poly_outer_slabs.insert(poly_outer_slabs.end(), fit.outer_slabs.begin(), fit.outer_slabs.end());
            const std::optional<Box> cand = max_inscribed_box(fit.slabs, vip_need);
            if (!cand) continue;
            if (!best_poly_box) {
                best_poly_box = cand;
            } else {
                const __int128 cur_a = static_cast<__int128>(best_poly_box->x1 - best_poly_box->x0) *
                                       static_cast<__int128>(best_poly_box->y1 - best_poly_box->y0);
                const __int128 new_a = static_cast<__int128>(cand->x1 - cand->x0) *
                                       static_cast<__int128>(cand->y1 - cand->y0);
                if (new_a > cur_a) best_poly_box = cand;
            }
        }
    }
    if (best_poly_box) {
        item.shape = turned_box(*best_poly_box, angle, home);
        emit_custom_pad_guards(*best_poly_box, poly_outer_slabs, prims.extra_boxes, home, angle, item, board,
                               custom_part_shapes);
        if (prims.has_non_poly)
            read.approximated.push_back(item.owner + " (custom pad inscribed rectangle with non-polygon primitives guarded)");
    } else {
        item.shape.core = {turned(prims.x0, prims.y0, angle, home), turned(prims.x1, prims.y0, angle, home),
                           turned(prims.x1, prims.y1, angle, home), turned(prims.x0, prims.y1, angle, home)};
        item.shape.count = core_limit;
        read.approximated.push_back(item.owner + " (custom pad taken as the rectangle around its " +
                                    std::to_string(prims.corners) + " outline points)");
    }
}

}
