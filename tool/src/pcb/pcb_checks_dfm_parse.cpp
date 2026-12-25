#include "pcb_checks_dfm_internal.hpp"

#include <algorithm>
#include <cmath>

namespace schgen::pcb_dfm_detail {

using namespace pcb_checks;

namespace {

std::optional<Box4> zone_poly_bbox(const Sexpr& zone_node) {
    std::optional<Box4> bbox;
    const SexprList* zl = list(zone_node);
    if (!zl) return bbox;
    for (const Sexpr& sub : *zl) {
        if (!tag(sub, "polygon") && !tag(sub, "filled_polygon")) continue;
        const SexprList* pts = child(sub, "pts");
        if (!pts) continue;
        for (const Sexpr& pt : *pts) {
            if (!tag(pt, "xy")) continue;
            const SexprList* xy_list = list(pt);
            double x = 0.0, y = 0.0;
            if (xy_list && xy_list->size() > 2 && try_num((*xy_list)[1], x) && try_num((*xy_list)[2], y))
                absorb_box(bbox, x, y);
        }
    }
    return bbox;
}

PadShape parse_pad_shape(const std::string& s) {
    if (s == "rect") return PadShape::rect;
    if (s == "circle") return PadShape::circle;
    if (s == "oval") return PadShape::oval;
    if (s == "roundrect") return PadShape::roundrect;
    if (s == "custom") return PadShape::custom;
    return PadShape::other;
}

void parse_pad_primitives(const Sexpr& pad_node, std::vector<PadPoly>& out) {
    const SexprList* prims = child(pad_node, "primitives");
    if (!prims) return;
    for (const Sexpr& item : *prims) {
        PadPoly poly;
        poly.half_width = explicit_width(item) / 2.0;
        if (tag(item, "gr_poly")) {
            const SexprList* pts = child(item, "pts");
            if (!pts) continue;
            for (const Sexpr& pt : *pts) {
                if (!tag(pt, "xy")) continue;
                const SexprList* xy_l = list(pt);
                double x = 0.0, y = 0.0;
                if (xy_l && xy_l->size() > 2 && try_num((*xy_l)[1], x) && try_num((*xy_l)[2], y))
                    poly.pts.emplace_back(x, y);
            }
        } else if (tag(item, "gr_rect")) {
            double ax = 0.0, ay = 0.0, bx = 0.0, by = 0.0;
            if (!read_xy(item, "start", ax, ay) || !read_xy(item, "end", bx, by)) continue;
            poly.pts = {{ax, ay}, {bx, ay}, {bx, by}, {ax, by}};
        } else if (tag(item, "gr_line")) {
            double ax = 0.0, ay = 0.0, bx = 0.0, by = 0.0;
            if (!read_xy(item, "start", ax, ay) || !read_xy(item, "end", bx, by)) continue;
            poly.pts = {{ax, ay}, {bx, by}};
        } else if (tag(item, "gr_circle")) {
            double cx = 0.0, cy = 0.0, ex = 0.0, ey = 0.0;
            if (!read_xy(item, "center", cx, cy) || !read_xy(item, "end", ex, ey)) continue;
            poly.pts = {{cx, cy}};
            poly.half_width += std::hypot(ex - cx, ey - cy);
        } else {
            continue;
        }
        if (!poly.pts.empty()) out.push_back(std::move(poly));
    }
}

void parse_dfm_layers(const Sexpr& node, DfmBoardData& data) {
    const SexprList* ll = list(node);
    if (!ll) return;
    for (std::size_t k = 1; k < ll->size(); ++k) {
        const SexprList* entry = list((*ll)[k]);
        double lid = 0.0;
        if (!entry || entry->size() < 2 || !try_num((*entry)[0], lid)) continue;
        const std::string lname = try_str((*entry)[1]);
        if (is_copper_layer_name(lname)) data.cu_entries.emplace_back(layout::nearest_nm(lid), lname);
    }
}

void parse_dfm_zone(const Sexpr& node, DfmBoardData& data) {
    const SexprList* nl = child(node, "net");
    double nval = 0.0;
    if (!nl || nl->size() < 2 || !try_num((*nl)[1], nval)) return;
    const layout::Nm nk = layout::nearest_nm(nval);
    const auto bb = zone_poly_bbox(node);
    if (!bb) return;
    if (const SexprList* lay = child(node, "layer"); lay && lay->size() > 1) {
        data.zones.push_back({nk, try_str((*lay)[1]), *bb});
    }
    if (const SexprList* lays = child(node, "layers")) {
        for (std::size_t k = 1; k < lays->size(); ++k) {
            data.zones.push_back({nk, try_str((*lays)[k]), *bb});
        }
    }
}

void parse_dfm_via(const Sexpr& node, DfmBoardData& data) {
    ViaRec v;
    double vrot = 0.0;
    if (!read_at(node, v.x, v.y, vrot)) return;
    if (const SexprList* sz = child(node, "size"); sz && sz->size() > 1) try_num((*sz)[1], v.size);
    if (const SexprList* dr = child(node, "drill"); dr && dr->size() > 1) try_num((*dr)[1], v.drill);
    if (const SexprList* nt = child(node, "net"); nt && nt->size() > 1) {
        double nv = 0.0;
        if (try_num((*nt)[1], nv)) v.net_key = layout::nearest_nm(nv);
    }
    if (const SexprList* lays = child(node, "layers")) {
        v.on_front = false;
        v.on_back = false;
        for (std::size_t k = 1; k < lays->size(); ++k) {
            const std::string l = try_str((*lays)[k]);
            v.layers.insert(l);
            if (l == "F.Cu" || l == "*.Cu") v.on_front = true;
            if (l == "B.Cu" || l == "*.Cu") v.on_back = true;
        }
        v.spans_multiple = v.layers.size() >= 2 || v.layers.count("*.Cu") != 0;
    }
    data.vias.push_back(std::move(v));
}

void parse_pad_layers_and_net(const Sexpr& sub, PadRec& p) {
    if (const SexprList* dr = child(sub, "drill")) {
        for (std::size_t k = 1; k < dr->size(); ++k) {
            double dv = 0.0;
            if (try_num((*dr)[k], dv) && dv > p.drill) p.drill = dv;
        }
    }
    if (const SexprList* sm = child(sub, "solder_mask_margin"); sm && sm->size() > 1) {
        double mv = 0.0;
        if (try_num((*sm)[1], mv) && mv > 0.0) p.mask_margin = mv;
    }
    if (const SexprList* nt = child(sub, "net"); nt && nt->size() > 1) {
        double nv = 0.0;
        if (try_num((*nt)[1], nv)) p.net_key = layout::nearest_nm(nv);
        if (nt->size() > 2) p.net_name = try_str((*nt)[2]);
    }
    p.on_front = p.is_tht || p.pad_type == "np_thru_hole";
    p.on_back = p.on_front;
    if (const SexprList* lays = child(sub, "layers")) {
        for (std::size_t k = 1; k < lays->size(); ++k) {
            const std::string l = try_str((*lays)[k]);
            if (l == "F.Cu" || l == "F.Mask" || l == "*.Cu" || l == "*.Mask") p.on_front = true;
            if (l == "B.Cu" || l == "B.Mask" || l == "*.Cu" || l == "*.Mask") p.on_back = true;
        }
    }
}

void compute_pad_aabbs(PadRec& p) {
    const auto [hx, hy] = rotated_half_extent(std::max(p.sw, p.drill), std::max(p.sh, p.drill), p.rot);
    p.aabb = {p.x - hx, p.y - hy, p.x + hx, p.y + hy};
    for (const PadPoly& poly : p.polys) {
        for (const auto& [qx, qy] : poly.pts) {
            const auto [wx, wy] = turn_point(qx, qy, p.rot);
            p.aabb.x0 = std::min(p.aabb.x0, p.x + wx - poly.half_width);
            p.aabb.y0 = std::min(p.aabb.y0, p.y + wy - poly.half_width);
            p.aabb.x1 = std::max(p.aabb.x1, p.x + wx + poly.half_width);
            p.aabb.y1 = std::max(p.aabb.y1, p.y + wy + poly.half_width);
        }
    }
    p.mask_aabb = grow_box(p.aabb, p.mask_margin);
}

void parse_dfm_pad(const Sexpr& sub, const std::string& ref, double fx, double fy, double frot,
                   DfmBoardData& data, std::vector<std::size_t>& fp_elec_pads) {
    const SexprList* pl = list(sub);
    if (!pl || pl->size() <= 2) return;
    PadRec p;
    p.ref = ref;
    p.pad_num = try_str((*pl)[1]);
    p.pad_type = try_str((*pl)[2]);
    if (pl->size() > 2 + 1) p.shape = parse_pad_shape(try_str((*pl)[2 + 1]));
    if (const SexprList* rr = child(sub, "roundrect_rratio"); rr && rr->size() > 1) {
        double rv = 0.0;
        if (try_num((*rr)[1], rv)) p.rratio = std::clamp(rv, 0.0, 1.0 / 2.0);
    }
    if (p.shape == PadShape::custom) {
        parse_pad_primitives(sub, p.polys);
        if (const SexprList* opts = child(sub, "options")) {
            for (const Sexpr& opt : *opts) {
                if (!tag(opt, "anchor")) continue;
                const SexprList* al = list(opt);
                if (al && al->size() > 1 && try_str((*al)[1]) == "circle") p.anchor_circle = true;
            }
        }
    }
    double px = 0.0, py = 0.0, prot = 0.0;
    if (!read_at(sub, px, py, prot) || !read_xy(sub, "size", p.sw, p.sh)) return;
    const auto [dx, dy] = turn_point(px, py, frot);
    p.x = fx + dx;
    p.y = fy + dy;
    p.rot = prot;
    p.is_smd = p.pad_type == "smd";
    p.is_tht = p.pad_type == "thru_hole";
    parse_pad_layers_and_net(sub, p);
    compute_pad_aabbs(p);
    const std::size_t pidx = data.pads.size();
    data.pads.push_back(std::move(p));
    if (data.pads[pidx].pad_type != "np_thru_hole") fp_elec_pads.push_back(pidx);
}

void parse_dfm_footprint(const Sexpr& node, DfmBoardData& data) {
    const SexprList* fl = list(node);
    double fx = 0.0, fy = 0.0, frot = 0.0;
    if (!fl || !read_at(node, fx, fy, frot)) return;
    const std::string fp_name = fl->size() > 1 ? try_str((*fl)[1]) : std::string{};
    const std::string ref = footprint_ref(*fl);
    std::vector<std::size_t> fp_elec_pads;
    for (const Sexpr& sub : *fl) {
        if (tag(sub, "pad")) parse_dfm_pad(sub, ref, fx, fy, frot, data, fp_elec_pads);
    }
    if (fp_elec_pads.size() == 2 && is_cap_footprint(ref, fp_name)) {
        const PadRec& p0 = data.pads[fp_elec_pads[0]];
        const PadRec& p1 = data.pads[fp_elec_pads[1]];
        const std::string n0 = p0.net_name.empty() && data.net_names.count(p0.net_key)
            ? data.net_names.at(p0.net_key) : p0.net_name;
        const std::string n1 = p1.net_name.empty() && data.net_names.count(p1.net_key)
            ? data.net_names.at(p1.net_key) : p1.net_name;
        if (is_ground_net(n0) && is_power_net(n1)) {
            data.decaps.push_back({ref, p0.x, p0.y, n1});
        } else if (is_ground_net(n1) && is_power_net(n0)) {
            data.decaps.push_back({ref, p1.x, p1.y, n0});
        }
    }
}

}

void parse_dfm_board_data(const SexprList& root, DfmBoardData& data) {
    for (const Sexpr& node : root) {
        if (tag(node, "layers")) {
            parse_dfm_layers(node, data);
        } else if (tag(node, "net")) {
            const SexprList* nl = list(node);
            double nval = 0.0;
            if (nl && nl->size() > 2 && try_num((*nl)[1], nval)) {
                data.net_names[layout::nearest_nm(nval)] = try_str((*nl)[2]);
            }
        } else if (tag(node, "gr_line") || tag(node, "gr_rect")) {
            const SexprList* lay = child(node, "layer");
            if (lay && lay->size() > 1 && try_str((*lay)[1]) == "Edge.Cuts") {
                double ax = 0.0, ay = 0.0, bx = 0.0, by = 0.0;
                if (read_xy(node, "start", ax, ay) && read_xy(node, "end", bx, by)) {
                    absorb_box(data.board_box, ax, ay);
                    absorb_box(data.board_box, bx, by);
                }
            }
        } else if (tag(node, "zone")) {
            parse_dfm_zone(node, data);
        } else if (tag(node, "via")) {
            parse_dfm_via(node, data);
        } else if (tag(node, "footprint") || tag(node, "module")) {
            parse_dfm_footprint(node, data);
        }
    }
    for (ViaRec& v : data.vias) {
        if (v.net_name.empty() && data.net_names.count(v.net_key)) v.net_name = data.net_names.at(v.net_key);
    }
    for (PadRec& p : data.pads) {
        if (p.net_name.empty() && data.net_names.count(p.net_key)) p.net_name = data.net_names.at(p.net_key);
    }
}

void parse_dfm_segments(const SexprList& root, DfmBoardData& data, PcbDfmAuditResult& res, double eps, int d_mm) {
    for (const Sexpr& node : root) {
        if (!tag(node, "segment")) continue;
        double x0 = 0.0, y0 = 0.0, x1 = 0.0, y1 = 0.0;
        if (!read_xy(node, "start", x0, y0) || !read_xy(node, "end", x1, y1)) continue;
        const SexprList* lay = child(node, "layer");
        const SexprList* nt = child(node, "net");
        if (!lay || lay->size() < 2) continue;
        const std::string layer = try_str((*lay)[1]);
        layout::Nm nk = 0;
        if (nt && nt->size() > 1) {
            double nv = 0.0;
            if (try_num((*nt)[1], nv)) nk = layout::nearest_nm(nv);
        }
        ++res.segments_checked;
        const layout::Point p0{layout::nearest_nm(x0), layout::nearest_nm(y0)};
        const layout::Point p1{layout::nearest_nm(x1), layout::nearest_nm(y1)};
        if (p0 == p1 || std::hypot(x1 - x0, y1 - y0) <= eps) {
            ++res.zero_length_segment_count;
            res.errors.push_back("zero-length segment on " + layer + " @" + f(x0, d_mm) + "," + f(y0, d_mm));
            continue;
        }
        auto& g = data.adj[{layer, nk}];
        g[p0].push_back(p1);
        g[p1].push_back(p0);
        data.segs.push_back({x0, y0, x1, y1, nk, layer});
    }
    data.seg_grid.init();
    for (std::size_t i = 0; i < data.segs.size(); ++i) {
        const SegRec& s = data.segs[i];
        data.seg_grid.insert(i, {std::min(s.x0, s.x1), std::min(s.y0, s.y1), std::max(s.x0, s.x1), std::max(s.y0, s.y1)});
    }
}

void build_dfm_grids(DfmBoardData& data) {
    data.via_grid.init();
    data.pad_side_grid[0].init();
    data.pad_side_grid[1].init();
    for (std::size_t i = 0; i < data.pads.size(); ++i) {
        const PadRec& p = data.pads[i];
        if (p.on_front) data.pad_side_grid[0].insert(i, p.mask_aabb);
        if (p.on_back) data.pad_side_grid[1].insert(i, p.mask_aabb);
        if (p.drill > 0.0) data.holes.push_back({p.ref + "." + p.pad_num, p.x, p.y, p.drill});
    }
    for (std::size_t i = 0; i < data.vias.size(); ++i) {
        const ViaRec& v = data.vias[i];
        const double r = std::max(v.size, v.drill) / 2.0;
        data.via_grid.insert(i, {v.x - r, v.y - r, v.x + r, v.y + r});
        if (v.drill > 0.0) data.holes.push_back({"via(" + v.net_name + ")", v.x, v.y, v.drill});
    }
}

}
