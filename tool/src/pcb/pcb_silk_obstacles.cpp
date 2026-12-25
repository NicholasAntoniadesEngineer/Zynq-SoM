#include "pcb_silk_internal.hpp"

namespace schgen::pcb_emission::silk_detail {
namespace {

void expand_pad_drill(const Sexpr &pad_node, double &sw, double &sh) {
    const Sexpr *dr = child_const(pad_node, "drill");
    const auto *da = dr ? std::get_if<SexprList>(&dr->v) : nullptr;
    if (!da)
        return;
    double dw = 0, dh = 0;
    bool got_w = false, got_h = false;
    for (std::size_t k = 1; k < da->size(); ++k) {
        double val = 0;
        if (!sexpr_num((*da)[k], val))
            continue;
        if (!got_w) {
            dw = val;
            got_w = true;
        } else if (!got_h) {
            dh = val;
            got_h = true;
        }
    }
    if (got_w) {
        sw = std::max(sw, dw);
        sh = std::max(sh, got_h ? dh : dw);
    }
}

void collect_fp_pad_obstacles(const Sexpr &fp_node, double eps,
                              std::array<std::vector<PadObstacle>, labels::face_count> &obstacles) {
    double fx = 0, fy = 0, fp_rot = 0;
    const auto *fp_items = std::get_if<SexprList>(&fp_node.v);
    if (!fp_items || !at_of(fp_node, fx, fy, fp_rot))
        return;
    for (const Sexpr &child_node : *fp_items) {
        if (!tag(child_node, "pad"))
            continue;
        const auto *pad_list = std::get_if<SexprList>(&child_node.v);
        if (!pad_list || pad_list->size() <= 2)
            continue;
        const std::string pad_type = sexpr_text((*pad_list)[2]);
        double px = 0, py = 0, pad_rot = 0, sw = 0, sh = 0;
        if (!at_of(child_node, px, py, pad_rot) || !point_of(child_node, "size", sw, sh))
            continue;
        expand_pad_drill(child_node, sw, sh);
        auto [dx, dy] = turn_point(px, py, fp_rot);
        double wx = fx + dx, wy = fy + dy;
        auto [hx, hy] = pad_half_extent(sw, sh, pad_rot);
        Box4 box{wx - hx, wy - hy, wx + hx, wy + hy};
        if (const Sexpr *prims = child_const(child_node, "primitives")) {
            if (const auto *pl = std::get_if<SexprList>(&prims->v)) {
                for (const Sexpr &prim : *pl) {
                    const auto pbox = prim_world_box(prim, wx, wy, pad_rot, eps);
                    if (!pbox)
                        continue;
                    const Box4 grown = grow_rect(*pbox, raw_prim_half_width(prim));
                    box = {std::min(box.x0, grown.x0), std::min(box.y0, grown.y0),
                           std::max(box.x1, grown.x1), std::max(box.y1, grown.y1)};
                }
            }
        }
        double margin = 0;
        if (child_num(child_node, "solder_mask_margin", margin) && margin > 0)
            box = grow_rect(box, margin);
        bool on_front = pad_type == "thru_hole" || pad_type == "np_thru_hole";
        bool on_back = on_front;
        if (const Sexpr *layers = child_const(child_node, "layers")) {
            if (const auto *la = std::get_if<SexprList>(&layers->v)) {
                for (std::size_t k = 1; k < la->size(); ++k) {
                    const std::string lyr = sexpr_text((*la)[k]);
                    if (lyr == "F.Cu" || lyr == "F.Mask" || lyr == "*.Cu" || lyr == "*.Mask")
                        on_front = true;
                    if (lyr == "B.Cu" || lyr == "B.Mask" || lyr == "*.Cu" || lyr == "*.Mask")
                        on_back = true;
                }
            }
        }
        const bool is_npth = pad_type == "np_thru_hole";
        if (on_front)
            obstacles[0].push_back({box, is_npth});
        if (on_back)
            obstacles[1].push_back({box, is_npth});
    }
}

void add_module_mating_obstacles(const PcbModel &m, SilkBoxIndex &occupied, QuantizationCounts *counts) {
    if (m.som_keepout)
        occupied.add(*m.som_keepout, counts);
    if (m.som_core)
        occupied.add(*m.som_core, counts);
    if (!m.daughter_mode && !m.som_keepout && !m.som_core && m.module_connectors.size() >= 2) {
        Box4 hull{};
        bool have = false;
        for (const auto &i : m.insts) {
            if (m.module_connectors.count(i.ref) == 0)
                continue;
            const Box4 b = courtyard(i);
            if (!have) {
                hull = b;
                have = true;
            } else {
                hull.x0 = std::min(hull.x0, b.x0);
                hull.y0 = std::min(hull.y0, b.y0);
                hull.x1 = std::max(hull.x1, b.x1);
                hull.y1 = std::max(hull.y1, b.y1);
            }
        }
        if (have)
            occupied.add(hull, counts);
    }
}

}

std::optional<ParsedVia> parse_via_node(const Sexpr &item) {
    if (!tag(item, "via"))
        return std::nullopt;
    ParsedVia via;
    double vrot = 0.0;
    if (!at_of(item, via.x, via.y, vrot))
        return std::nullopt;
    child_num(item, "size", via.size);
    child_num(item, "drill", via.drill);
    return via;
}

std::array<std::vector<PadObstacle>, labels::face_count> collect_pad_obstacles(const Sexpr &doc) {
    std::array<std::vector<PadObstacle>, labels::face_count> obstacles;
    const auto *root = std::get_if<SexprList>(&doc.v);
    if (!root)
        return obstacles;
    const double eps = labels::constants::silk_clip_epsilon.value;
    for (const Sexpr &item : *root) {
        if (const auto via = parse_via_node(item)) {
            const double rad = std::max(via->size, via->drill) / 2;
            if (rad > 0) {
                const Box4 box{via->x - rad, via->y - rad, via->x + rad, via->y + rad};
                obstacles[0].push_back({box, false, true});
                obstacles[1].push_back({box, false, true});
            }
            continue;
        }
        if (tag(item, "footprint") || tag(item, "module"))
            collect_fp_pad_obstacles(item, eps, obstacles);
    }
    return obstacles;
}

void collect_fp_property_boxes(
    const SexprList &root,
    std::array<std::vector<CommittedBox>, labels::face_count> &committed_boxes,
    SanitizeIndex &spatial) {
    for (std::size_t idx = 0; idx < root.size(); ++idx) {
        const Sexpr &node_item = root[idx];
        if (!tag(node_item, "footprint") && !tag(node_item, "module"))
            continue;
        double fx = 0, fy = 0, fp_rot = 0;
        const auto *fp_list = std::get_if<SexprList>(&node_item.v);
        if (!fp_list || !at_of(node_item, fx, fy, fp_rot))
            continue;
        for (const Sexpr &item : *fp_list) {
            if (!tag(item, "property") || is_hidden_node(item))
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
            const std::size_t sidx = side_index(*side);
            const std::size_t bi = committed_boxes[sidx].size();
            committed_boxes[sidx].push_back({box, th / 2.0, idx, true});
            spatial.add_box(sidx, bi, committed_boxes[sidx].back());
        }
    }
}

void add_dual_occupied(SilkBoxIndex &occupied, SilkBoxIndex &compact_occupied, bool daughter_mode,
                       const Box4 &box, QuantizationCounts *counts) {
    occupied.add(box, counts);
    if (daughter_mode)
        compact_occupied.add(box, counts);
}

void init_floor_occupancy(
    const PcbModel &m, const PcbEmitPolicy &p, const Sexpr &doc,
    QuantizationCounts *counts, DescriptorOccupancy &occ) {
    if (!p.silk_to_floor)
        return;
    const DrcFloors floors =
        p.drc_floors ? *p.drc_floors
                     : DrcFloors{pcb_dfm_constants::hole_to_hole_mm.value,
                                 labels::constants::label_height.value,
                                 labels::constants::silk_default_stroke.value,
                                 pcb_dfm_constants::mask_dam_mm.value,
                                 pcb_dfm_constants::silk_clearance_mm.value};
    const double silk_pad_gap = floors.silk_clearance;
    const double silk_edge_gap =
        std::max(floors.silk_clearance, labels::constant_mm(labels::constants::label_inset));
    const double clip_guard = labels::constant_mm(labels::constants::silk_clip_guard);
    occ.bounds = inset_box(occ.raw_bounds, silk_edge_gap);
    occ.min_text_height = floors.text_height;
    occ.min_text_stroke = floors.text_thickness;
    auto pad_obstacles = collect_pad_obstacles(doc);
    for (const PadObstacle &obs : pad_obstacles[0]) {
        const Box4 grown = grow_rect(obs.box, silk_pad_gap + clip_guard);
        add_dual_occupied(occ.occupied, occ.compact_occupied, m.daughter_mode, grown, counts);
    }
    for (const PcbCheckCopper &c : m.copper) {
        if (c.kind != "via")
            continue;
        double rad = std::max(c.size, c.drill) / 2 + silk_pad_gap + clip_guard;
        add_dual_occupied(occ.occupied, occ.compact_occupied, m.daughter_mode,
                          Box4{c.x - rad, c.y - rad, c.x + rad, c.y + rad}, counts);
    }
}

void populate_descriptor_occupancy(
    const PcbModel &m, const PcbEmitPolicy &p, const Sexpr &doc,
    QuantizationCounts *counts, const labels::LabelSeating *seats, DescriptorOccupancy &occ) {
    if (p.silk_to_floor) {
        add_module_mating_obstacles(m, occ.occupied, counts);
        if (m.daughter_mode)
            add_module_mating_obstacles(m, occ.compact_occupied, counts);
    }
    for (const auto &i : m.insts) {
        if (p.silk_to_floor && i.side != "top")
            continue;
        const Box4 c = courtyard(i);
        occ.occupied.add(c, counts);
        if (!p.silk_to_floor)
            continue;
        Box4 body = c;
        if (i.mod && i.mod->body) {
            const Box4 b = body_box(i);
            add_dual_occupied(occ.occupied, occ.compact_occupied, m.daughter_mode, b, counts);
            body = {std::min(body.x0, b.x0), std::min(body.y0, b.y0),
                    std::max(body.x1, b.x1), std::max(body.y1, b.y1)};
        } else if (m.daughter_mode) {
            occ.compact_occupied.add(c, counts);
        }
        const bool class_major = i.part_class.has_value() &&
                                 (*i.part_class == PartClass::connector || *i.part_class == PartClass::header ||
                                  *i.part_class == PartClass::module_connector || *i.part_class == PartClass::control_switch ||
                                  *i.part_class == PartClass::integrated_circuit);
        const bool is_major = class_major ||
                              connector_fact(p.connectors, i.value) != nullptr ||
                              lookup(p.header_descriptions, i.ref) != nullptr ||
                              lookup(p.switch_descriptions, i.ref) != nullptr;
        occ.part_bodies.push_back({i.ref, body, is_major});
    }
    for (auto b : collect_emitted_text_boxes(doc, true, 1))
        add_dual_occupied(occ.occupied, occ.compact_occupied, m.daughter_mode, b, counts);
    if (seats) {
        for (const auto &seat : seats->seats) {
            if (seat.seat != labels::Seat::hidden && seat.face == layout::Face::top) {
                const Box4 sb{layout::to_mm(seat.box.x0), layout::to_mm(seat.box.y0),
                              layout::to_mm(seat.box.x1), layout::to_mm(seat.box.y1)};
                add_dual_occupied(occ.occupied, occ.compact_occupied, m.daughter_mode, sb, counts);
            }
        }
    }
}

}
