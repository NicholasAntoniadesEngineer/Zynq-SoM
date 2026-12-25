#include "pcb_silk_internal.hpp"

namespace schgen::pcb_emission {
namespace {

using namespace silk_detail;

DrcFloors effective_silk_floors(const PcbEmitPolicy &p) {
    if (p.drc_floors)
        return *p.drc_floors;
    return {pcb_dfm_constants::hole_to_hole_mm.value,
            labels::constants::label_height.value,
            labels::constants::silk_default_stroke.value,
            pcb_dfm_constants::mask_dam_mm.value,
            pcb_dfm_constants::silk_clearance_mm.value};
}

struct SanitizeState {
    const PcbEmitPolicy &p;
    SanitizeClearance clr;
    DrcFloors floors;
    std::array<std::vector<PadObstacle>, labels::face_count> obstacles;
    std::array<std::vector<CommittedBox>, labels::face_count> committed_boxes;
    std::array<std::vector<CommittedSeg>, labels::face_count> committed_segs;
    SanitizeIndex spatial;
    std::set<std::string> used_uuids;
    std::size_t clip_seq = 0;
    std::size_t board_owner = 0;

    void push_box(SilkSide s, const CommittedBox &cb) {
        const std::size_t si = side_index(s);
        const std::size_t bi = committed_boxes[si].size();
        committed_boxes[si].push_back(cb);
        spatial.add_box(si, bi, cb);
    }

    void push_seg(SilkSide s, const CommittedSeg &cs) {
        const std::size_t si = side_index(s);
        const std::size_t li = committed_segs[si].size();
        committed_segs[si].push_back(cs);
        spatial.add_seg(si, li, cs);
    }

    std::string next_clip_uuid() {
        for (;;) {
            std::string candidate =
                schematic_stable_uuid({p.board_stem, "pcb-id", "silk-clip", std::to_string(clip_seq++)});
            if (used_uuids.insert(candidate).second)
                return candidate;
        }
    }

    void collect_used_uuids(const SexprList &root) {
        for (const Sexpr &n : root) {
            const std::string u = uuid_of(n);
            if (!u.empty())
                used_uuids.insert(u);
            if (tag(n, "footprint") || tag(n, "module")) {
                if (const auto *fl = std::get_if<SexprList>(&n.v)) {
                    for (const Sexpr &c : *fl) {
                        const std::string cu = uuid_of(c);
                        if (!cu.empty())
                            used_uuids.insert(cu);
                    }
                }
            }
        }
    }

    void sanitize_fp_texts(SexprList &root, bool properties_pass) {
        const char *want_tag = properties_pass ? "property" : "fp_text";
        for (std::size_t idx = 0; idx < root.size(); ++idx) {
            Sexpr &node_item = root[idx];
            if (!tag(node_item, "footprint") && !tag(node_item, "module"))
                continue;
            double fx = 0, fy = 0, fp_rot = 0;
            auto *fp_list = std::get_if<SexprList>(&node_item.v);
            if (!fp_list || !at_of(node_item, fx, fy, fp_rot))
                continue;
            for (Sexpr &item : *fp_list) {
                if (!tag(item, want_tag) || is_hidden_node(item))
                    continue;
                const auto side = silk_side_of(item);
                const auto *tl = std::get_if<SexprList>(&item.v);
                double lx = 0, ly = 0, lrot = 0;
                if (!side || !tl || tl->size() <= 2 || !at_of(item, lx, ly, lrot))
                    continue;
                double sz = 0, th = 0;
                font_dims_of(item, sz, th);
                Point2 wp = to_world(lx, ly, fx, fy, fp_rot);
                Box4 box = world_text_box(item, sexpr_text((*tl)[2]), wp.x, wp.y, lrot, sz, th, true);
                const bool is_ref_prop = properties_pass && sexpr_text((*tl)[1]) == "Reference";
                const bool may_demote = !properties_pass || !p.labels || !is_ref_prop;
                if (may_demote && non_clippable_violates(box, th / 2, *side, idx, true, clr, obstacles,
                                                         committed_boxes, committed_segs, spatial)) {
                    demote_silk_layer(item, *side);
                    continue;
                }
                push_box(*side, {box, th / 2, idx, true});
            }
        }
    }

    void sanitize_line_prim(Sexpr &item, SilkSide side, std::size_t owner, double fx, double fy,
                            double fp_rot, bool local_coords, SexprList &dst) {
        double sx = 0, sy = 0, ex = 0, ey = 0;
        if (!point_of(item, "start", sx, sy) || !point_of(item, "end", ex, ey)) {
            dst.push_back(std::move(item));
            return;
        }
        Point2 wa = local_coords ? to_world(sx, sy, fx, fy, fp_rot) : Point2{sx, sy};
        Point2 wb = local_coords ? to_world(ex, ey, fx, fy, fp_rot) : Point2{ex, ey};
        double half_w = stroke_width_of(item, floors.text_thickness) / 2;
        auto ivs = clip_world_segment(wa.x, wa.y, wb.x, wb.y, half_w, side, owner, clr,
                                      obstacles, committed_boxes, committed_segs, spatial);
        if (is_unchanged_intervals(ivs, clr.eps)) {
            push_seg(side, {wa.x, wa.y, wb.x, wb.y, half_w, owner});
            dst.push_back(std::move(item));
            return;
        }
        for (std::size_t k = 0; k < ivs.size(); ++k) {
            double wax = wa.x + ivs[k].t0 * (wb.x - wa.x);
            double way = wa.y + ivs[k].t0 * (wb.y - wa.y);
            double wbx = wa.x + ivs[k].t1 * (wb.x - wa.x);
            double wby = wa.y + ivs[k].t1 * (wb.y - wa.y);
            Point2 la = local_coords ? to_local(wax, way, fx, fy, fp_rot) : Point2{wax, way};
            Point2 lb = local_coords ? to_local(wbx, wby, fx, fy, fp_rot) : Point2{wbx, wby};
            Sexpr frag = item;
            set_line_endpoints(frag, la.x, la.y, lb.x, lb.y);
            if (k > 0)
                restamp_uuid(frag, next_clip_uuid());
            push_seg(side, {wax, way, wbx, wby, half_w, owner});
            dst.push_back(std::move(frag));
        }
    }

    void sanitize_nonclip_prim(Sexpr &item, SilkSide side, std::size_t owner, double fx,
                               double fy, double fp_rot, SexprList &dst) {
        double half_w = stroke_width_of(item, floors.text_thickness) / 2;
        const bool ring_circle = (tag(item, "fp_circle") || tag(item, "gr_circle")) && !is_filled_prim(item);
        auto box = prim_world_box(item, fx, fy, fp_rot, clr.eps);
        if (box && non_clippable_violates(*box, half_w, side, owner, true, clr, obstacles,
                                          committed_boxes, committed_segs, spatial, ring_circle)) {
            demote_silk_layer(item, side);
        } else if (box) {
            push_box(side, {*box, half_w, owner, false});
        }
        dst.push_back(std::move(item));
    }

    void sanitize_rect_prim(Sexpr &item, SilkSide side, std::size_t owner, double fx, double fy,
                            double fp_rot, bool local_coords, const char *line_tag, SexprList &dst) {
        double sx = 0, sy = 0, ex = 0, ey = 0;
        if (!point_of(item, "start", sx, sy) || !point_of(item, "end", ex, ey)) {
            dst.push_back(std::move(item));
            return;
        }
        if (is_filled_prim(item)) {
            sanitize_nonclip_prim(item, side, owner, fx, fy, fp_rot, dst);
            return;
        }
        double half_w = stroke_width_of(item, floors.text_thickness) / 2;
        std::array<Point2, layout::edge_count> wc =
            local_coords
                ? std::array<Point2, layout::edge_count>{{to_world(sx, sy, fx, fy, fp_rot),
                                                          to_world(ex, sy, fx, fy, fp_rot),
                                                          to_world(ex, ey, fx, fy, fp_rot),
                                                          to_world(sx, ey, fx, fy, fp_rot)}}
                : std::array<Point2, layout::edge_count>{{{sx, sy}, {ex, sy}, {ex, ey}, {sx, ey}}};
        std::array<std::vector<Interval>, layout::edge_count> edge_ivs;
        bool all_unchanged = true;
        for (std::size_t e = 0; e < layout::edge_count; ++e) {
            const Point2 &a = wc[e];
            const Point2 &b = wc[(e + 1) % layout::edge_count];
            edge_ivs[e] = clip_world_segment(a.x, a.y, b.x, b.y, half_w, side, owner, clr,
                                             obstacles, committed_boxes, committed_segs, spatial);
            if (!is_unchanged_intervals(edge_ivs[e], clr.eps))
                all_unchanged = false;
        }
        if (all_unchanged) {
            for (std::size_t e = 0; e < layout::edge_count; ++e) {
                const Point2 &a = wc[e];
                const Point2 &b = wc[(e + 1) % layout::edge_count];
                push_seg(side, {a.x, a.y, b.x, b.y, half_w, owner});
            }
            dst.push_back(std::move(item));
            return;
        }
        for (std::size_t e = 0; e < layout::edge_count; ++e) {
            const Point2 &a = wc[e];
            const Point2 &b = wc[(e + 1) % layout::edge_count];
            for (const Interval &iv : edge_ivs[e]) {
                double wax = a.x + iv.t0 * (b.x - a.x);
                double way = a.y + iv.t0 * (b.y - a.y);
                double wbx = a.x + iv.t1 * (b.x - a.x);
                double wby = a.y + iv.t1 * (b.y - a.y);
                Point2 la = local_coords ? to_local(wax, way, fx, fy, fp_rot) : Point2{wax, way};
                Point2 lb = local_coords ? to_local(wbx, wby, fx, fy, fp_rot) : Point2{wbx, wby};
                push_seg(side, {wax, way, wbx, wby, half_w, owner});
                dst.push_back(make_line_from_rect(line_tag, item, la.x, la.y, lb.x, lb.y,
                                                  next_clip_uuid()));
            }
        }
    }

    void sanitize_footprint_node(Sexpr &node_item, std::size_t idx, SexprList &rebuilt_root) {
        double fx = 0, fy = 0, fp_rot = 0;
        auto *fp_list = std::get_if<SexprList>(&node_item.v);
        if (!fp_list || !at_of(node_item, fx, fy, fp_rot)) {
            rebuilt_root.push_back(std::move(node_item));
            return;
        }
        SexprList rebuilt_fp;
        rebuilt_fp.reserve(fp_list->size());
        for (Sexpr &item : *fp_list) {
            const auto side = silk_side_of(item);
            if (!side) {
                rebuilt_fp.push_back(std::move(item));
                continue;
            }
            if (tag(item, "fp_line")) {
                sanitize_line_prim(item, *side, idx, fx, fy, fp_rot, true, rebuilt_fp);
            } else if (tag(item, "fp_rect")) {
                sanitize_rect_prim(item, *side, idx, fx, fy, fp_rot, true, "fp_line", rebuilt_fp);
            } else if (tag(item, "fp_arc") || tag(item, "fp_circle") || tag(item, "fp_poly") ||
                       tag(item, "fp_curve")) {
                sanitize_nonclip_prim(item, *side, idx, fx, fy, fp_rot, rebuilt_fp);
            } else {
                rebuilt_fp.push_back(std::move(item));
            }
        }
        *fp_list = std::move(rebuilt_fp);
        rebuilt_root.push_back(std::move(node_item));
    }

    void sanitize_root_node(Sexpr &node_item, std::size_t idx, SexprList &rebuilt_root) {
        if (tag(node_item, "gr_line")) {
            const auto side = silk_side_of(node_item);
            if (!side)
                rebuilt_root.push_back(std::move(node_item));
            else
                sanitize_line_prim(node_item, *side, board_owner, 0.0, 0.0, 0.0, false, rebuilt_root);
            return;
        }
        if (tag(node_item, "gr_rect")) {
            const auto side = silk_side_of(node_item);
            if (!side)
                rebuilt_root.push_back(std::move(node_item));
            else
                sanitize_rect_prim(node_item, *side, board_owner, 0.0, 0.0, 0.0, false, "gr_line",
                                   rebuilt_root);
            return;
        }
        if (tag(node_item, "gr_arc") || tag(node_item, "gr_circle") || tag(node_item, "gr_poly") ||
            tag(node_item, "gr_curve")) {
            const auto side = silk_side_of(node_item);
            if (!side)
                rebuilt_root.push_back(std::move(node_item));
            else
                sanitize_nonclip_prim(node_item, *side, board_owner, 0.0, 0.0, 0.0, rebuilt_root);
            return;
        }
        if (!tag(node_item, "footprint") && !tag(node_item, "module")) {
            rebuilt_root.push_back(std::move(node_item));
            return;
        }
        sanitize_footprint_node(node_item, idx, rebuilt_root);
    }
};

}

void sanitize_silk_graphics(const PcbModel &m, const PcbEmitPolicy &p, Sexpr &doc) {
    auto *root_ptr = std::get_if<SexprList>(&doc.v);
    if (!root_ptr)
        return;
    SexprList &root = *root_ptr;
    const DrcFloors floors = effective_silk_floors(p);
    SanitizeState st{p, make_sanitize_clearance(m, floors), floors,
                     collect_pad_obstacles(doc), {}, {}, {}, {}, 0, root.size()};
    st.spatial.init(st.obstacles);
    st.sanitize_fp_texts(root, true);
    seat_gr_texts_clear_of_obstacles(m, p, doc, "", st.obstacles, st.committed_boxes, st.spatial,
                                     st.board_owner);
    st.sanitize_fp_texts(root, false);
    st.collect_used_uuids(root);
    SexprList rebuilt_root;
    rebuilt_root.reserve(root.size());
    for (std::size_t idx = 0; idx < root.size(); ++idx)
        st.sanitize_root_node(root[idx], idx, rebuilt_root);
    root = std::move(rebuilt_root);
}

}
