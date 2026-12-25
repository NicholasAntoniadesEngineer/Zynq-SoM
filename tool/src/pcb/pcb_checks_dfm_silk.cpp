#include "pcb_checks_dfm_internal.hpp"

#include <algorithm>
#include <cmath>

namespace schgen::pcb_dfm_detail {

using namespace pcb_checks;

namespace {

bool has_hide_flag(const SexprList& seq) {
    for (const Sexpr& item : seq) {
        if (const auto* sym = std::get_if<Sexpr::Sym>(&item.v); sym && sym->name == "hide") return true;
        if (tag(item, "hide")) {
            const SexprList* h = list(item);
            if (!h || h->size() < 2 || try_str((*h)[1]) != "no") return true;
        }
    }
    return false;
}

bool is_hidden(const Sexpr& node) {
    const SexprList* l = list(node);
    if (!l) return false;
    if (has_hide_flag(*l)) return true;
    const SexprList* effects = child(node, "effects");
    return effects && has_hide_flag(*effects);
}

double stroke_of(const Sexpr& node) {
    const double w = explicit_width(node);
    return w > 0.0 ? w : dfm_default_stroke_mm.value;
}

void font_dims(const Sexpr& node, double& sz, double& th) {
    sz = dfm_default_text_size_mm.value;
    th = dfm_default_stroke_mm.value;
    const SexprList* effects = child(node, "effects");
    if (!effects) return;
    for (const Sexpr& item : *effects) {
        if (!tag(item, "font")) continue;
        const SexprList* font = list(item);
        if (!font) continue;
        for (const Sexpr& sub : *font) {
            if (tag(sub, "size")) {
                const SexprList* sa = list(sub);
                double w = 0.0, h = 0.0;
                if (sa && sa->size() > 2 && try_num((*sa)[1], w) && try_num((*sa)[2], h)) {
                    sz = std::max(w, h);
                } else if (sa && sa->size() > 1 && try_num((*sa)[1], w)) {
                    sz = w;
                }
            } else if (tag(sub, "thickness")) {
                const SexprList* ta = list(sub);
                double v = 0.0;
                if (ta && ta->size() > 1 && try_num((*ta)[1], v) && v > 0.0) th = v;
            }
        }
    }
    th = std::max(th, sz * dfm_text_stroke_ratio.value);
}

Box4 silk_text_box(const Sexpr& node, const std::string& text, double wx, double wy, double rot, double sz, double th) {
    std::size_t lines = 1;
    std::size_t cur = 0;
    std::size_t max_chars = 0;
    const auto cont_mask = static_cast<unsigned char>(layout::nearest_nm(dfm_utf8_cont_mask.value) / layout::nearest_nm(1.0));
    const auto cont_val = static_cast<unsigned char>(layout::nearest_nm(dfm_utf8_cont_value.value) / layout::nearest_nm(1.0));
    for (std::size_t i = 0; i < text.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        if (c == '\n') {
            max_chars = std::max(max_chars, cur);
            cur = 0;
            ++lines;
        } else if ((c & cont_mask) != cont_val) {
            ++cur;
        }
    }
    max_chars = std::max(max_chars, cur);
    if (max_chars == 0) max_chars = 1;
    const double pitch = dfm_multiline_pitch.value;
    const double w = static_cast<double>(max_chars) * sz + th;
    const double h = (static_cast<double>(lines) * pitch - (pitch - 1.0)) * sz + th;
    const double hw = w / 2.0;
    const double hh = h / 2.0;
    double ox = 0.0;
    double oy = 0.0;
    if (const SexprList* effects = child(node, "effects")) {
        for (const Sexpr& item : *effects) {
            if (!tag(item, "justify")) continue;
            const SexprList* ja = list(item);
            if (!ja) continue;
            for (std::size_t k = 1; k < ja->size(); ++k) {
                const std::string tok = try_str((*ja)[k]);
                if (tok == "left") ox = hw;
                else if (tok == "right") ox = -hw;
                else if (tok == "top") oy = hh;
                else if (tok == "bottom") oy = -hh;
            }
        }
    }
    const Box4 turned = turn_local_box({ox - hw, oy - hh, ox + hw, oy + hh}, rot);
    return {wx + turned.x0, wy + turned.y0, wx + turned.x1, wy + turned.y1};
}

int silk_side_index(const Sexpr& node) {
    const SexprList* lay = child(node, "layer");
    if (!lay || lay->size() < 2) return -1;
    const std::string name = try_str((*lay)[1]);
    if (name == "F.SilkS") return 0;
    if (name == "B.SilkS") return 1;
    return -1;
}

struct DfmSilkPrim {
    std::string label;
    int side = 0;
    bool is_seg = false;
    bool ring_circle = false;
    double ax = 0.0;
    double ay = 0.0;
    double bx = 0.0;
    double by = 0.0;
    Box4 box{};
    double half_stroke = 0.0;
};

bool circle_ring_hits_box(double wcx, double wcy, double rad, const Box4& b, double margin) {
    const double cx_clamped = std::max(b.x0, std::min(wcx, b.x1));
    const double cy_clamped = std::max(b.y0, std::min(wcy, b.y1));
    if (std::hypot(wcx - cx_clamped, wcy - cy_clamped) >= rad + margin) return false;
    if (rad <= margin) return true;
    const double fx_far = std::max(std::fabs(wcx - b.x0), std::fabs(wcx - b.x1));
    const double fy_far = std::max(std::fabs(wcy - b.y0), std::fabs(wcy - b.y1));
    return std::hypot(fx_far, fy_far) > rad - margin;
}

void emit_silk_rect_edges(const std::string& label, int side, double half_w,
                          const std::array<std::pair<double, double>, layout::edge_count>& wc,
                          std::vector<DfmSilkPrim>& out) {
    for (std::size_t e = 0; e < wc.size(); ++e) {
        const auto& a = wc[e];
        const auto& b = wc[(e + 1) % wc.size()];
        Box4 bx{std::min(a.first, b.first), std::min(a.second, b.second),
                std::max(a.first, b.first), std::max(a.second, b.second)};
        out.push_back({label, side, true, false, a.first, a.second, b.first, b.second, bx, half_w});
    }
}

bool is_silk_filled(const Sexpr& item) {
    const SexprList* f = child(item, "fill");
    if (!f || f->size() < 2) return false;
    const std::string val = try_str((*f)[1]);
    return val == "solid" || val == "yes";
}

void collect_board_silk_node(const Sexpr& node, std::vector<DfmSilkPrim>& out) {
    const int side = silk_side_index(node);
    if (side < 0) return;
    if (tag(node, "gr_text") && !is_hidden(node)) {
        const SexprList* gl = list(node);
        double tx = 0.0, ty = 0.0, trot = 0.0;
        if (!gl || gl->size() < 2 || !read_at(node, tx, ty, trot)) return;
        double sz = 0.0, th = 0.0;
        font_dims(node, sz, th);
        const std::string txt = try_str((*gl)[1]);
        const Box4 bx = silk_text_box(node, txt, tx, ty, trot, sz, th);
        out.push_back({"gr_text(" + txt + ")", side, false, false, 0.0, 0.0, 0.0, 0.0, bx, th / 2.0});
    } else if (tag(node, "gr_line")) {
        double ax = 0.0, ay = 0.0, bx = 0.0, by = 0.0;
        if (!read_xy(node, "start", ax, ay) || !read_xy(node, "end", bx, by)) return;
        out.push_back({"gr_line", side, true, false, ax, ay, bx, by,
                       {std::min(ax, bx), std::min(ay, by), std::max(ax, bx), std::max(ay, by)}, stroke_of(node) / 2.0});
    } else if (tag(node, "gr_rect")) {
        double ax = 0.0, ay = 0.0, bx = 0.0, by = 0.0;
        if (!read_xy(node, "start", ax, ay) || !read_xy(node, "end", bx, by)) return;
        const double hw = stroke_of(node) / 2.0;
        if (is_silk_filled(node)) {
            out.push_back({"gr_rect", side, false, false, 0.0, 0.0, 0.0, 0.0,
                           {std::min(ax, bx), std::min(ay, by), std::max(ax, bx), std::max(ay, by)}, hw});
        } else {
            emit_silk_rect_edges("gr_rect", side, hw, {{{ax, ay}, {bx, ay}, {bx, by}, {ax, by}}}, out);
        }
    } else if (tag(node, "gr_circle")) {
        double cx = 0.0, cy = 0.0, ex = 0.0, ey = 0.0;
        if (!read_xy(node, "center", cx, cy) || !read_xy(node, "end", ex, ey)) return;
        const double r = std::hypot(ex - cx, ey - cy);
        out.push_back({"gr_circle", side, false, !is_silk_filled(node), 0.0, 0.0, 0.0, 0.0,
                       {cx - r, cy - r, cx + r, cy + r}, stroke_of(node) / 2.0});
    }
}

void collect_footprint_silk_arc_poly(const Sexpr& item, const std::string& ref, int side,
                                     double fx, double fy, double frot, std::vector<DfmSilkPrim>& out) {
    auto to_w = [&](double lx, double ly) -> std::pair<double, double> {
        const auto [dx, dy] = turn_point(lx, ly, frot);
        return {fx + dx, fy + dy};
    };
    std::optional<Box4> bb;
    for (const char* key : {"start", "mid", "end"}) {
        double px = 0.0, py = 0.0;
        if (read_xy(item, key, px, py)) {
            const auto [wx, wy] = to_w(px, py);
            absorb_box(bb, wx, wy);
        }
    }
    if (const SexprList* pts = child(item, "pts")) {
        for (const Sexpr& pt : *pts) {
            if (!tag(pt, "xy")) continue;
            const SexprList* xy_l = list(pt);
            double x = 0.0, y = 0.0;
            if (xy_l && xy_l->size() > 2 && try_num((*xy_l)[1], x) && try_num((*xy_l)[2], y)) {
                const auto [wx, wy] = to_w(x, y);
                absorb_box(bb, wx, wy);
            }
        }
    }
    if (bb) {
        out.push_back({ref + ":fp_gfx", side, false, false, 0.0, 0.0, 0.0, 0.0, *bb, stroke_of(item) / 2.0});
    }
}

void collect_footprint_silk_item(const Sexpr& item, const std::string& ref,
                                 double fx, double fy, double frot, std::vector<DfmSilkPrim>& out) {
    const int side = silk_side_index(item);
    if (side < 0) return;
    auto to_w = [&](double lx, double ly) -> std::pair<double, double> {
        const auto [dx, dy] = turn_point(lx, ly, frot);
        return {fx + dx, fy + dy};
    };
    if ((tag(item, "property") || tag(item, "fp_text")) && !is_hidden(item)) {
        const SexprList* tl = list(item);
        double lx = 0.0, ly = 0.0, lrot = 0.0;
        if (!tl || tl->size() <= 2 || !read_at(item, lx, ly, lrot)) return;
        double sz = 0.0, th = 0.0;
        font_dims(item, sz, th);
        const auto [wx, wy] = to_w(lx, ly);
        const std::string txt = try_str((*tl)[2]);
        const Box4 bx = silk_text_box(item, txt, wx, wy, lrot, sz, th);
        out.push_back({ref + ":" + txt, side, false, false, 0.0, 0.0, 0.0, 0.0, bx, th / 2.0});
    } else if (tag(item, "fp_line")) {
        double sx = 0.0, sy = 0.0, ex = 0.0, ey = 0.0;
        if (!read_xy(item, "start", sx, sy) || !read_xy(item, "end", ex, ey)) return;
        const auto [ax, ay] = to_w(sx, sy);
        const auto [bx, by] = to_w(ex, ey);
        out.push_back({ref + ":fp_line", side, true, false, ax, ay, bx, by,
                       {std::min(ax, bx), std::min(ay, by), std::max(ax, bx), std::max(ay, by)}, stroke_of(item) / 2.0});
    } else if (tag(item, "fp_rect")) {
        double sx = 0.0, sy = 0.0, ex = 0.0, ey = 0.0;
        if (!read_xy(item, "start", sx, sy) || !read_xy(item, "end", ex, ey)) return;
        const double hw = stroke_of(item) / 2.0;
        const std::array<std::pair<double, double>, layout::edge_count> wc{{
            to_w(sx, sy), to_w(ex, sy), to_w(ex, ey), to_w(sx, ey)}};
        if (is_silk_filled(item)) {
            std::optional<Box4> bb;
            for (const auto& pt : wc) absorb_box(bb, pt.first, pt.second);
            if (bb) out.push_back({ref + ":fp_rect", side, false, false, 0.0, 0.0, 0.0, 0.0, *bb, hw});
        } else {
            emit_silk_rect_edges(ref + ":fp_rect", side, hw, wc, out);
        }
    } else if (tag(item, "fp_circle")) {
        double cx = 0.0, cy = 0.0, ex = 0.0, ey = 0.0;
        if (!read_xy(item, "center", cx, cy) || !read_xy(item, "end", ex, ey)) return;
        const auto [wcx, wcy] = to_w(cx, cy);
        const double r = std::hypot(ex - cx, ey - cy);
        out.push_back({ref + ":fp_circle", side, false, !is_silk_filled(item), 0.0, 0.0, 0.0, 0.0,
                       {wcx - r, wcy - r, wcx + r, wcy + r}, stroke_of(item) / 2.0});
    } else if (tag(item, "fp_arc") || tag(item, "fp_poly")) {
        collect_footprint_silk_arc_poly(item, ref, side, fx, fy, frot, out);
    }
}

void collect_silk_prims(const SexprList& root, std::vector<DfmSilkPrim>& out) {
    for (const Sexpr& node : root) {
        if (tag(node, "gr_text") || tag(node, "gr_line") || tag(node, "gr_rect") || tag(node, "gr_circle")) {
            collect_board_silk_node(node, out);
            continue;
        }
        if (!tag(node, "footprint") && !tag(node, "module")) continue;
        double fx = 0.0, fy = 0.0, frot = 0.0;
        const SexprList* fl = list(node);
        if (!fl || !read_at(node, fx, fy, frot)) continue;
        const std::string ref = footprint_ref(*fl);
        for (const Sexpr& item : *fl) {
            collect_footprint_silk_item(item, ref, fx, fy, frot, out);
        }
    }
}

void check_silk_against_vias(const DfmSilkPrim& sp, double margin, const Box4& query_b,
                             DfmBoardData& data, PcbDfmAuditResult& res,
                             std::vector<std::size_t>& cand, double eps, int d_mm) {
    data.via_grid.query(query_b, cand);
    for (const std::size_t vi : cand) {
        const ViaRec& v = data.vias[vi];
        const double vr = std::max(v.size, v.drill) / 2.0;
        const Box4 vbox{v.x - vr - margin, v.y - vr - margin, v.x + vr + margin, v.y + vr + margin};
        const bool hit = sp.is_seg
            ? segment_hits_box(sp.ax, sp.ay, sp.bx, sp.by, vbox, eps)
            : rects_open_overlap(sp.box, vbox);
        if (hit) {
            ++res.silk_over_via_count;
            res.errors.push_back("silk over via: " + sp.label + " hits via(" + v.net_name + ") @" +
                                 f(v.x, d_mm) + "," + f(v.y, d_mm));
            break;
        }
    }
}

void check_silk_against_pads(const DfmSilkPrim& sp, double margin, const Box4& query_b,
                             DfmBoardData& data, PcbDfmAuditResult& res,
                             std::vector<std::size_t>& cand, double eps) {
    data.pad_side_grid[static_cast<std::size_t>(sp.side)].query(query_b, cand);
    for (const std::size_t pi : cand) {
        const PadRec& p = data.pads[pi];
        if (sp.ring_circle && p.pad_type == "np_thru_hole") {
            const double wcx = (sp.box.x0 + sp.box.x1) / 2.0;
            const double wcy = (sp.box.y0 + sp.box.y1) / 2.0;
            const double rad = (sp.box.x1 - sp.box.x0) / 2.0;
            if (circle_ring_hits_box(wcx, wcy, rad, p.mask_aabb, margin)) {
                ++res.silk_over_pad_count;
                res.errors.push_back("silk over pad: " + sp.label + " hits " + p.ref + "." + p.pad_num);
                break;
            }
            continue;
        }
        const Box4 pbox = grow_box(p.mask_aabb, margin);
        const bool broad_hit = sp.is_seg
            ? segment_hits_box(sp.ax, sp.ay, sp.bx, sp.by, pbox, eps)
            : rects_open_overlap(sp.box, pbox);
        if (!broad_hit) continue;
        const double expand = margin + p.mask_margin;
        const bool hit = sp.is_seg
            ? segment_hits_pad_exact(p, sp.ax, sp.ay, sp.bx, sp.by, expand, eps)
            : box_hits_pad_exact(p, sp.box, expand, eps);
        if (hit) {
            ++res.silk_over_pad_count;
            res.errors.push_back("silk over pad: " + sp.label + " hits " + p.ref + "." + p.pad_num);
            break;
        }
    }
}

}

void audit_silk_and_refdes(const Sexpr& routed_pcb, const SexprList& root, DfmBoardData& data,
                           const PcbDfmPolicy& policy, PcbDfmAuditResult& res, double eps, int d_mm) {
    const RefdesOverlapResult refdes = check_refdes_overlap(routed_pcb, true);
    res.refdes_overlap_count = static_cast<int>(refdes.top_pairs.size()) + refdes.bottom_pairs;
    for (const auto& [r1, r2] : refdes.top_pairs) {
        res.errors.push_back("refdes overlap (F.SilkS): " + r1 + " vs " + r2);
    }
    if (refdes.bottom_pairs > 0) {
        res.errors.push_back("refdes overlap (B.SilkS): " + std::to_string(refdes.bottom_pairs) + " pair(s)");
    }
    std::vector<DfmSilkPrim> silks;
    collect_silk_prims(root, silks);
    std::vector<std::size_t> cand;
    for (const DfmSilkPrim& sp : silks) {
        const double margin = policy.silk_clearance_mm + sp.half_stroke;
        const Box4 query_b = grow_box(sp.box, margin);
        check_silk_against_vias(sp, margin, query_b, data, res, cand, eps, d_mm);
        check_silk_against_pads(sp, margin, query_b, data, res, cand, eps);
        if (data.board_box) {
            const Box4 inset{data.board_box->x0 + margin, data.board_box->y0 + margin,
                             data.board_box->x1 - margin, data.board_box->y1 - margin};
            if (inset.x0 >= inset.x1 || inset.y0 >= inset.y1 || !box_covers(inset, sp.box)) {
                ++res.silk_over_edge_count;
                res.errors.push_back("silk over board edge: " + sp.label);
            }
        }
    }
}

}
