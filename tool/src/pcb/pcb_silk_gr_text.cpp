#include "pcb_silk_internal.hpp"

namespace schgen::pcb_emission::silk_detail {
namespace {

struct GrTextSeat {
    std::string text;
    double x = 0.0;
    double y = 0.0;
    double rot = 0.0;
    double size = 0.0;
    double thick = 0.0;
    Box4 box;
};

struct GrTextTarget {
    Sexpr &node_item;
    std::string txt;
    double tx = 0.0;
    double ty = 0.0;
    double trot = 0.0;
    double orig_sz = 0.0;
    double orig_th = 0.0;
    std::size_t sidx = 0;
    SilkSide side = SilkSide::front;
    bool is_title = false;
    std::vector<double> sizes;
    std::vector<std::string> texts;
    std::array<double, 2> rots{0.0, 0.0};
};

struct GrTextSearchSpec {
    bool keep_core = false;
    bool keep_indent = false;
    double step_mm = 0.0;
    double max_reach = 0.0;
    bool strict_parts = true;
    bool strict_silk_gap = true;
    bool avoid_chamfer = false;
};

void apply_gr_text_seat(Sexpr &node_item, const GrTextSeat &seat) {
    if (auto *gl = std::get_if<SexprList>(&node_item.v)) {
        if (gl->size() > 1)
            (*gl)[1] = str(seat.text);
    }
    if (Sexpr *at = child(node_item, "at"))
        *at = node("at", {num(seat.x), num(seat.y), num(seat.rot)});
    if (Sexpr *effects = child(node_item, "effects")) {
        if (Sexpr *font = child(*effects, "font")) {
            if (Sexpr *sz_node = child(*font, "size")) {
                auto *sa = std::get_if<SexprList>(&sz_node->v);
                if (sa && sa->size() > 2) {
                    (*sa)[1] = num(seat.size);
                    (*sa)[2] = num(seat.size);
                }
            }
            if (Sexpr *th_node = child(*font, "thickness")) {
                auto *ta = std::get_if<SexprList>(&th_node->v);
                if (ta && ta->size() > 1)
                    (*ta)[1] = num(seat.thick);
            }
        }
    }
}

std::string resolve_title_uuid(const PcbEmitPolicy &p, const std::string &title_uuid_in) {
    if (!title_uuid_in.empty() || p.board_stem.empty())
        return title_uuid_in;
    const std::string board_uid = schematic_stable_uuid({p.board_stem, "pcb"});
    return schematic_stable_uuid({board_uid, "pcb-id", "som-silk:label", "0"});
}

struct GrTextContext {
    const PcbModel &m;
    const PcbEmitPolicy &p;
    SanitizeClearance clr;
    double fine_step = 0.0;
    double local_reach = 0.0;
    double min_h = 0.0;
    double floor_th = 0.0;
    std::string title_uuid;
    const std::array<std::vector<PadObstacle>, labels::face_count> &obstacles;
    std::array<std::vector<CommittedBox>, labels::face_count> &committed_boxes;
    SanitizeIndex &spatial;
    std::size_t board_owner = 0;
    std::array<std::vector<Box4>, labels::face_count> part_blockers;
    std::array<SanitizeGrid, labels::face_count> part_grid;
    std::vector<std::size_t> part_scratch;

    void init_part_blockers() {
        for (std::size_t s = 0; s < labels::face_count; ++s)
            part_grid[s].init();
        for (const auto &inst : m.insts) {
            const std::size_t ps = inst.side == "bottom" ? std::size_t{1} : std::size_t{0};
            const Box4 cbox = courtyard(inst);
            part_grid[ps].insert(part_blockers[ps].size(), cbox);
            part_blockers[ps].push_back(cbox);
            if (inst.mod && inst.mod->body) {
                const Box4 bbox = body_box(inst);
                part_grid[ps].insert(part_blockers[ps].size(), bbox);
                part_blockers[ps].push_back(bbox);
            }
        }
    }

    Box4 board_inset_for(double half_th) const {
        return inset_box(clr.board, clr.silk_edge_gap + half_th + clr.guard);
    }

    bool hits_obs(const Box4 &cand, std::size_t sidx, double half_th) const {
        return box_hits_obstacles(cand, sidx, clr.silk_pad_gap + half_th + clr.guard,
                                  obstacles, spatial, false);
    }

    bool hits_committed(const Box4 &cand, std::size_t sidx, double half_th, bool use_silk_gap) const {
        const double base = (use_silk_gap ? clr.silk_line_gap : 0.0) + half_th + clr.guard;
        return box_hits_committed_boxes(cand, sidx, base, board_owner, false, committed_boxes, spatial);
    }

    bool hits_parts(const Box4 &cand, std::size_t sidx, double half_th) {
        const double pm = half_th + clr.guard + labels::constants::label_margin.value;
        part_grid[sidx].query(grow_rect(cand, pm), part_scratch);
        for (const std::size_t pi : part_scratch) {
            if (rects_intersect_open(cand, grow_rect(part_blockers[sidx][pi], pm)))
                return true;
        }
        return false;
    }

    bool hits_chamfer(const Box4 &cand, double half_th) const {
        if (!m.som_core)
            return false;
        const double ch_span = labels::constants::title_indent.value;
        const Box4 ch_box{m.som_core->x0, m.som_core->y0,
                          m.som_core->x0 + ch_span, m.som_core->y0 + ch_span};
        return rects_intersect_open(cand, grow_rect(ch_box, half_th + clr.guard));
    }

    double stroke_for(double orig_sz, double orig_th, double s) const {
        double raw = orig_th;
        if (s < orig_sz - clr.eps && orig_sz > clr.eps)
            raw = orig_th * (s / orig_sz);
        raw = std::max(floor_th, std::max(raw, default_text_stroke(s)));
        return pcb_silk_stroke_precision3dp(raw, nullptr);
    }

    Box4 allowed_for(double half_th, bool keep_core, bool keep_indent) const {
        Box4 allowed = board_inset_for(half_th);
        if (keep_core && m.som_core) {
            const double core_margin =
                clr.silk_pad_gap + half_th + clr.guard + labels::constants::label_margin.value;
            const double left_min =
                keep_indent
                    ? m.som_core->x0 + std::max(core_margin, labels::constants::title_indent.value -
                                                                 labels::constants::label_margin.value)
                    : m.som_core->x0 + core_margin;
            allowed = {std::max(allowed.x0, left_min),
                       std::max(allowed.y0, m.som_core->y0 + core_margin),
                       std::min(allowed.x1, m.som_core->x1 - core_margin),
                       std::min(allowed.y1, m.som_core->y1 - core_margin)};
        }
        return allowed;
    }

    double wide_step_for(bool keep_core) const {
        const double span =
            (keep_core && m.som_core)
                ? std::max(m.som_core->x1 - m.som_core->x0, m.som_core->y1 - m.som_core->y0)
                : std::max(m.board_w, m.board_h);
        return span > gr_text_wide_scan_span_mm.value ? gr_text_coarse_step_mm.value
                                                      : gr_text_wide_step_mm.value;
    }

    std::optional<GrTextSeat> search_variant(const GrTextTarget &t, const std::string &cand_txt,
                                             double cand_sz, double cand_rot,
                                             const GrTextSearchSpec &spec);
    std::optional<GrTextSeat> try_all_variants(const GrTextTarget &t, const GrTextSearchSpec &spec);
    std::optional<GrTextSeat> choose_seat(const GrTextTarget &t);
    void seat_node(Sexpr &node_item);
};

struct SpiralCellSearch {
    GrTextContext &ctx;
    const GrTextTarget &t;
    const std::string &cand_txt;
    double cand_rot = 0.0;
    double qsz = 0.0;
    double qth = 0.0;
    double half_th = 0.0;
    const Box4 &allowed;
    const Box4 &local;
    const GrTextSearchSpec &spec;
    double base_x = 0.0;
    double base_y = 0.0;
    double base_shift = 0.0;
    layout::Nm step_nm = 0;
    layout::Nm ix_lo = 0;
    layout::Nm ix_hi = 0;
    layout::Nm iy_lo = 0;
    layout::Nm iy_hi = 0;
    bool have_best = false;
    double best_dist = 0.0;
    GrTextSeat best{};

    void test_cell(layout::Nm ix, layout::Nm iy) {
        const double qx = pcb_silk_position_precision3dp(base_x + layout::to_mm(ix * step_nm), nullptr);
        const double qy = pcb_silk_position_precision3dp(base_y + layout::to_mm(iy * step_nm), nullptr);
        const double dist = std::hypot(qx - t.tx, qy - t.ty);
        if (spec.max_reach > 0.0 && dist > spec.max_reach + ctx.clr.eps)
            return;
        if (have_best && dist > best_dist + ctx.clr.eps)
            return;
        const Box4 cand{qx + local.x0, qy + local.y0, qx + local.x1, qy + local.y1};
        if (!rect_covers(allowed, cand))
            return;
        if (ctx.hits_obs(cand, t.sidx, half_th) ||
            ctx.hits_committed(cand, t.sidx, half_th, spec.strict_silk_gap))
            return;
        if (spec.avoid_chamfer && ctx.hits_chamfer(cand, half_th))
            return;
        if (spec.strict_parts && ctx.hits_parts(cand, t.sidx, half_th))
            return;
        if (!have_best || dist + ctx.clr.eps < best_dist) {
            have_best = true;
            best_dist = dist;
            best = GrTextSeat{cand_txt, qx, qy, cand_rot, qsz, qth, cand};
        }
    }

    std::optional<GrTextSeat> run() {
        const layout::Nm max_k = std::max({-ix_lo, ix_hi, -iy_lo, iy_hi});
        for (layout::Nm k = 0; k <= max_k; ++k) {
            if (have_best && layout::to_mm(k * step_nm) - base_shift > best_dist + ctx.clr.eps)
                break;
            if (k == 0) {
                test_cell(0, 0);
                continue;
            }
            const layout::Nm x0 = std::max(-k, ix_lo);
            const layout::Nm x1 = std::min(k, ix_hi);
            if (-k >= iy_lo && -k <= iy_hi)
                for (layout::Nm ix = x0; ix <= x1; ++ix)
                    test_cell(ix, -k);
            if (k >= iy_lo && k <= iy_hi)
                for (layout::Nm ix = x0; ix <= x1; ++ix)
                    test_cell(ix, k);
            const layout::Nm y0 = std::max(-k + 1, iy_lo);
            const layout::Nm y1 = std::min(k - 1, iy_hi);
            if (-k >= ix_lo && -k <= ix_hi)
                for (layout::Nm iy = y0; iy <= y1; ++iy)
                    test_cell(-k, iy);
            if (k >= ix_lo && k <= ix_hi)
                for (layout::Nm iy = y0; iy <= y1; ++iy)
                    test_cell(k, iy);
        }
        if (!have_best)
            return std::nullopt;
        return best;
    }
};

std::optional<GrTextSeat> GrTextContext::search_variant(
    const GrTextTarget &t, const std::string &cand_txt, double cand_sz,
    double cand_rot, const GrTextSearchSpec &spec) {
    const double qsz = pcb_silk_position_precision3dp(cand_sz, nullptr);
    const double qth = stroke_for(t.orig_sz, t.orig_th, qsz);
    const double half_th = qth / 2.0;
    const Box4 allowed = allowed_for(half_th, spec.keep_core, spec.keep_indent);
    if (allowed.x0 >= allowed.x1 || allowed.y0 >= allowed.y1)
        return std::nullopt;
    const Box4 local = world_text_box(t.node_item, cand_txt, 0.0, 0.0, cand_rot, qsz, qth, true);
    const double ax_min = allowed.x0 - local.x0;
    const double ax_max = allowed.x1 - local.x1;
    const double ay_min = allowed.y0 - local.y0;
    const double ay_max = allowed.y1 - local.y1;
    if (ax_min > ax_max + clr.eps || ay_min > ay_max + clr.eps)
        return std::nullopt;
    const double base_x = std::clamp(t.tx, ax_min, ax_max);
    const double base_y = std::clamp(t.ty, ay_min, ay_max);
    const double base_shift = std::hypot(base_x - t.tx, base_y - t.ty);
    if (spec.max_reach > 0.0 && base_shift > spec.max_reach + clr.eps)
        return std::nullopt;
    const layout::Nm step_nm = std::max(layout::Nm{1}, layout::nearest_nm(spec.step_mm));
    const layout::Nm reach_steps =
        spec.max_reach > 0.0 ? layout::nearest_nm(spec.max_reach) / step_nm + 1 : layout::Nm{0};
    layout::Nm ix_lo = -(layout::nearest_nm(std::max(0.0, base_x - ax_min)) / step_nm + 1);
    layout::Nm ix_hi = layout::nearest_nm(std::max(0.0, ax_max - base_x)) / step_nm + 1;
    layout::Nm iy_lo = -(layout::nearest_nm(std::max(0.0, base_y - ay_min)) / step_nm + 1);
    layout::Nm iy_hi = layout::nearest_nm(std::max(0.0, ay_max - base_y)) / step_nm + 1;
    if (spec.max_reach > 0.0) {
        ix_lo = std::max(ix_lo, -reach_steps);
        ix_hi = std::min(ix_hi, reach_steps);
        iy_lo = std::max(iy_lo, -reach_steps);
        iy_hi = std::min(iy_hi, reach_steps);
    }
    SpiralCellSearch spiral{*this, t, cand_txt, cand_rot, qsz, qth, half_th, allowed, local, spec,
                            base_x, base_y, base_shift, step_nm, ix_lo, ix_hi, iy_lo, iy_hi};
    return spiral.run();
}

std::optional<GrTextSeat> GrTextContext::try_all_variants(const GrTextTarget &t,
                                                          const GrTextSearchSpec &spec) {
    for (const double r : t.rots) {
        for (const std::string &cand_txt : t.texts) {
            for (const double cand_sz : t.sizes) {
                if (auto seat = search_variant(t, cand_txt, cand_sz, r, spec))
                    return seat;
            }
        }
    }
    return std::nullopt;
}

std::optional<GrTextSeat> GrTextContext::choose_seat(const GrTextTarget &t) {
    std::optional<GrTextSeat> chosen;
    const bool keep_in_core = t.is_title && p.title_inside && m.som_core.has_value();
    if (keep_in_core) {
        const double core_step = wide_step_for(true);
        chosen = search_variant(t, t.txt, t.orig_sz, t.trot, {true, true, fine_step, local_reach, true, true, false});
        if (!chosen)
            chosen = search_variant(t, t.txt, t.orig_sz, t.trot, {true, true, core_step, 0.0, true, true, false});
        if (!chosen)
            chosen = try_all_variants(t, {true, true, fine_step, local_reach, true, true, false});
        if (!chosen)
            chosen = try_all_variants(t, {true, true, core_step, 0.0, true, true, false});
        if (!chosen)
            chosen = try_all_variants(t, {true, false, fine_step, local_reach, true, true, true});
        if (!chosen)
            chosen = try_all_variants(t, {true, false, core_step, 0.0, true, true, true});
        if (!chosen)
            chosen = try_all_variants(t, {true, false, core_step, 0.0, false, false, true});
    }
    if (!chosen) {
        const double board_step = wide_step_for(false);
        chosen = search_variant(t, t.txt, t.orig_sz, t.trot, {false, false, fine_step, local_reach, true, true, false});
        if (!chosen)
            chosen = try_all_variants(t, {false, false, fine_step, local_reach, true, true, false});
        if (!chosen)
            chosen = try_all_variants(t, {false, false, board_step, 0.0, true, true, false});
        if (!chosen)
            chosen = try_all_variants(t, {false, false, fine_step, local_reach, false, false, false});
        if (!chosen)
            chosen = try_all_variants(t, {false, false, board_step, 0.0, false, false, false});
    }
    return chosen;
}

void GrTextContext::seat_node(Sexpr &node_item) {
    if (!tag(node_item, "gr_text") || is_hidden_node(node_item))
        return;
    const auto side = silk_side_of(node_item);
    const auto *gl = std::get_if<SexprList>(&node_item.v);
    double tx = 0.0, ty = 0.0, trot = 0.0;
    if (!side || !gl || gl->size() <= 1 || !at_of(node_item, tx, ty, trot))
        return;
    const std::string txt = sexpr_text((*gl)[1]);
    const std::string id = uuid_of(node_item);
    const bool is_title = (!title_uuid.empty() && id == title_uuid) || txt == labels::module_title;
    double orig_sz = 0.0, orig_th = 0.0;
    font_dims_of(node_item, orig_sz, orig_th);
    const std::size_t sidx = side_index(*side);
    const double orig_half_th = orig_th / 2.0;
    const Box4 cur_box = world_text_box(node_item, txt, tx, ty, trot, orig_sz, orig_th, true);
    const Box4 cur_inset = board_inset_for(orig_half_th);
    const bool cur_bad = cur_inset.x0 >= cur_inset.x1 || cur_inset.y0 >= cur_inset.y1 ||
                         !rect_covers(cur_inset, cur_box) ||
                         hits_obs(cur_box, sidx, orig_half_th) ||
                         hits_committed(cur_box, sidx, orig_half_th, false);
    if (!cur_bad) {
        const std::size_t bi = committed_boxes[sidx].size();
        committed_boxes[sidx].push_back({cur_box, orig_half_th, board_owner, true});
        spatial.add_box(sidx, bi, committed_boxes[sidx].back());
        return;
    }
    std::vector<double> sizes{orig_sz};
    if (orig_sz > min_h + clr.eps) {
        const double mid_sz = pcb_silk_position_precision3dp((orig_sz + min_h) / 2.0, nullptr);
        if (mid_sz > min_h + clr.eps && mid_sz < orig_sz - clr.eps)
            sizes.push_back(mid_sz);
        sizes.push_back(min_h);
    }
    std::vector<std::string> texts{txt};
    if (const auto w2 = wrap_two_lines(txt))
        texts.push_back(*w2);
    if (const auto w3 = wrap_three_lines(txt))
        texts.push_back(*w3);
    const double alt_rot = std::fabs(trot) <= clr.eps ? layout::constants::quarter_degrees.value : 0.0;
    GrTextTarget target{node_item, txt, tx, ty, trot, orig_sz, orig_th, sidx, *side, is_title,
                        std::move(sizes), std::move(texts), {trot, alt_rot}};
    if (const auto chosen = choose_seat(target)) {
        apply_gr_text_seat(node_item, *chosen);
        const std::size_t bi = committed_boxes[sidx].size();
        committed_boxes[sidx].push_back({chosen->box, chosen->thick / 2.0, board_owner, true});
        spatial.add_box(sidx, bi, committed_boxes[sidx].back());
    } else {
        demote_silk_layer(node_item, *side);
    }
}

}

void seat_gr_texts_clear_of_obstacles(
    const PcbModel &m, const PcbEmitPolicy &p, Sexpr &doc, const std::string &title_uuid_in,
    const std::array<std::vector<PadObstacle>, labels::face_count> &obstacles,
    std::array<std::vector<CommittedBox>, labels::face_count> &committed_boxes,
    SanitizeIndex &spatial, std::size_t board_owner) {
    auto *root_ptr = std::get_if<SexprList>(&doc.v);
    if (!root_ptr || m.board_w <= 0.0 || m.board_h <= 0.0)
        return;
    const double silk_pad_gap =
        p.drc_floors ? p.drc_floors->silk_clearance : pcb_dfm_constants::silk_clearance_mm.value;
    const double silk_edge_gap =
        std::max(silk_pad_gap, labels::constant_mm(labels::constants::label_inset));
    const SanitizeClearance clr{
        {m.origin_x, m.origin_y, m.origin_x + m.board_w, m.origin_y + m.board_h},
        silk_pad_gap, silk_edge_gap, silk_pad_gap,
        labels::constant_mm(labels::constants::silk_clip_guard),
        labels::constant_mm(labels::constants::min_silk_segment),
        labels::constants::silk_clip_epsilon.value};
    const double min_h = (p.drc_floors && p.drc_floors->text_height > 0.0)
                             ? p.drc_floors->text_height
                             : labels::constants::label_height.value;
    const double floor_th = (p.drc_floors && p.drc_floors->text_thickness > 0.0)
                                ? p.drc_floors->text_thickness
                                : labels::constants::silk_default_stroke.value;
    GrTextContext ctx{m, p, clr, title_nudge_step_mm.value, title_nudge_reach_mm.value, min_h,
                      floor_th, resolve_title_uuid(p, title_uuid_in), obstacles,
                      committed_boxes, spatial, board_owner, {}, {}, {}};
    ctx.init_part_blockers();
    for (Sexpr &node_item : *root_ptr)
        ctx.seat_node(node_item);
}

}
