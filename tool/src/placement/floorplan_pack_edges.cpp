#include "floorplan_pack_internal.hpp"

namespace schgen::floorplan_detail::pack_detail {
namespace {

constexpr NamedConstant daughter_pack_lattice_step_mm{
    "daughter_pack_lattice_step_mm", 0.25, "mm", "policy",
    "fine occupancy search lattice step for dense fixed-outline daughter boards"};
constexpr NamedConstant daughter_pack_clear_mm{
    "daughter_pack_clear_mm", 0.10, "mm", "policy",
    "inter-zone courtyard clearance for dense fixed-outline daughter boards preserving non-overlapping courtyards"};
constexpr NamedConstant daughter_evict_budget{
    "daughter_evict_budget", 8, "evictions", "policy",
    "maximum single-victim reseat evictions permitted per daughter-board packing attempt"};
constexpr NamedConstant daughter_jack_court_pad_mm{
    "daughter_jack_court_pad_mm", 0.25, "mm", "physical",
    "courtyard overhang beyond mezzanine connector pad hull preserved on bottom-face occupancy"};
constexpr NamedConstant daughter_fiducial_half_mm{
    "daughter_fiducial_half_mm", 1.25, "mm", "physical",
    "courtyard half-extent of fixed top-face optical fiducials on daughter boards"};
[[maybe_unused]] constexpr std::array floorplan_pack_edges_local_registry{
    daughter_pack_lattice_step_mm, daughter_pack_clear_mm, daughter_evict_budget,
    daughter_jack_court_pad_mm, daughter_fiducial_half_mm};

std::vector<PackEdgeBlock> build_pack_edge_rows(Engine& eng, QuantizationCounts* counts) {
    std::vector<PackEdgeBlock> edge_rows;
    for (auto& b : eng.plan.edge_blocks) {
        std::tie(b.w, b.h) = eng.zbox.at(b.name);
        if (b.shape_idx != 0) {
            const auto variants = eng.in.geometry.shapes.find(b.name);
            if (variants == eng.in.geometry.shapes.end() || b.shape_idx < 0 ||
                static_cast<std::size_t>(b.shape_idx) >= variants->second.size())
                throw FloorplanError("edge block " + b.name + " selects shape " +
                                     std::to_string(b.shape_idx) + " that it does not offer");
            const auto& selected = variants->second[static_cast<std::size_t>(b.shape_idx)];
            b.w = selected.w;
            b.h = selected.h;
        }
        b.area = block_area(b.w, b.h, counts);
        PackEdgeBlock row;
        row.name = b.name;
        row.w = b.w;
        row.h = b.h;
        if (b.order_hint) row.order_hint = *b.order_hint;
        row.reach = b.fanout_reach;
        row.inset = b.fanout_inset;
        for (const auto& [j, n] : b.j_aff) row.j_aff.emplace_back(j, n);
        row.overmold = overmold(eng.in.project.connectors, b);
        row.current_edge = b.edge;
        row.assigned_edge = eng.edge_of.at(b.name);
        for (const auto& c : b.conns) {
            if (const auto* fact = connector_fact(eng.in.project.connectors, c.value)) {
                const double across = fact->mating_face.back() == 'X' ? c.h : c.w;
                if (fact->mating && fact->mating->plug_width_mm && *fact->mating->plug_width_mm > across)
                    row.overhang = std::max(row.overhang, (*fact->mating->plug_width_mm - across) / 2);
                if (fact->access) row.access = std::max(row.access, fact->access->side_mm);
            }
        }
        edge_rows.push_back(std::move(row));
    }
    return edge_rows;
}

void align_daughter_edge_groups(Engine& eng, double bw, double bh, int align_dir) {
    std::map<std::string, std::vector<FloorplanBlock*>> by_edge;
    for (auto& b : eng.plan.edge_blocks) by_edge[b.edge].push_back(&b);
    for (auto& [edge, group] : by_edge) {
        const bool horiz = (edge == "N" || edge == "S");
        double lo = std::numeric_limits<double>::infinity();
        double hi = -std::numeric_limits<double>::infinity();
        for (const auto* b : group) {
            lo = std::min(lo, horiz ? b->x : b->y);
            hi = std::max(hi, horiz ? (b->x + b->w) : (b->y + b->h));
        }
        const double limit = (horiz ? bw : bh) - edge_margin;
        const double delta = align_dir < 0 ? (edge_margin - lo) : (limit - hi);
        for (auto* b : group) {
            if (horiz) b->x += delta;
            else b->y += delta;
        }
    }
}

enum class DaughterTier { bga, constrained, mp_non_bga, single_face, flexible };

DaughterTier daughter_block_tier(const PackContext& ctx, const FloorplanBlock* block) {
    const auto it = ctx.shapes.find(block->name);
    if (it == ctx.shapes.end() || it->second.empty()) return DaughterTier::bga;
    bool is_bga = false, has_emi = false, has_ep = false, has_pour = false;
    bool has_mp = false, has_top = false, has_bot = false, mono = false;
    for (const auto& s : it->second) {
        if (s.side == "top") has_top = true;
        else has_bot = true;
        if (!s.bga_shadow_top.empty() || !s.bga_shadow_bot.empty()) is_bga = true;
        if (!s.emi_top.empty() || !s.emi_bot.empty()) has_emi = true;
        if (!s.ep_top.empty() || !s.ep_bot.empty()) has_ep = true;
        if (!s.pour_top.empty() || !s.pour_bot.empty()) has_pour = true;
        if (!s.multipin_top.empty() || !s.multipin_bot.empty()) has_mp = true;
        if (ctx.has_stitch_monolith(s.comps)) mono = true;
    }
    if (is_bga || (mono && !has_emi && !has_ep && !has_pour)) return DaughterTier::bga;
    if (has_emi || has_pour || (has_mp && has_ep)) return DaughterTier::constrained;
    if (has_mp || has_ep) return DaughterTier::mp_non_bga;
    if (!(has_top && has_bot)) return DaughterTier::single_face;
    return DaughterTier::flexible;
}

double daughter_min_shape_area(const PackContext& ctx, const FloorplanBlock* block) {
    const auto it = ctx.shapes.find(block->name);
    if (it != ctx.shapes.end() && !it->second.empty()) {
        double best = std::numeric_limits<double>::infinity();
        for (const auto& s : it->second) best = std::min(best, s.w * s.h);
        return best;
    }
    const auto wh = ctx.engine.zbox.at(block->name);
    return wh.first * wh.second;
}

void sort_daughter_constrained_first(PackContext& ctx) {
    std::stable_sort(ctx.order.begin(), ctx.order.end(), [&](const auto* a, const auto* b) {
        const auto ta = daughter_block_tier(ctx, a);
        const auto tb = daughter_block_tier(ctx, b);
        if (ta != tb) return ta < tb;
        return daughter_min_shape_area(ctx, a) > daughter_min_shape_area(ctx, b);
    });
}

void build_interior_order(PackContext& ctx, const std::string& promote) {
    Engine& eng = ctx.engine;
    std::vector<std::string> names;
    std::vector<int> tiers;
    std::vector<double> connections, areas;
    for (const auto& b : eng.plan.interior_blocks) {
        bool face = false;
        for (const auto& [n, f] : eng.in.project.module_face_anchors) {
            (void)f;
            if (b.name == n) face = true;
        }
        names.push_back(b.name);
        tiers.push_back(face ? 0 : (b.pull && b.pull->exclusive ? 1 : 2));
        std::vector<double> weights;
        for (const auto& [n, w] : map_get(eng.affinity, b.name)) {
            (void)n;
            weights.push_back(w);
        }
        connections.push_back(pack_conn_weight(weights, map_get(eng.som_pull, b.name)));
        const auto wh = eng.zbox.at(b.name);
        areas.push_back(wh.first * wh.second);
    }
    for (int i : pack_interior_order(names, tiers, connections, areas))
        ctx.order.push_back(&eng.plan.interior_blocks[i]);
    const bool alternate_order = eng.in.compact_search || eng.in.project.daughter_mode ||
                                 (eng.in.experiment && eng.in.experiment->interior_order);
    if (alternate_order && eng.compact_order == 3) {
        sort_constraint_first(ctx.order, eng.in.compose.index, eng.zbox);
    } else if (alternate_order && eng.compact_order == 4) {
        sort_daughter_constrained_first(ctx);
    } else if (alternate_order && eng.compact_order) {
        std::stable_sort(ctx.order.begin(), ctx.order.end(), [&](const auto* a, const auto* b) {
            if (eng.compact_order == 2) {
                auto count = [&](const auto* block) {
                    const auto it = ctx.shapes.find(block->name);
                    const auto selected = eng.owned_shape_choices.find(block->name);
                    const bool bottom = eng.in.experiment && eng.in.experiment->require_bottom_sheets.count(block->name);
                    const auto choice = selected == eng.owned_shape_choices.end()
                        ? std::nullopt : std::optional<int>{selected->second};
                    if (!bottom)
                        return permitted_shape_count(it == ctx.shapes.end() ? std::size_t{1} : it->second.size(), choice);
                    return permitted_shape_count(it == ctx.shapes.end() ? std::size_t{1} : it->second.size(),
                        choice, [&](std::size_t index) { return it != ctx.shapes.end() && it->second[index].side == "bottom"; });
                };
                if (count(a) != count(b)) return count(a) < count(b);
            }
            const auto awh = eng.zbox.at(a->name), bwh = eng.zbox.at(b->name);
            return awh.first * awh.second > bwh.first * bwh.second;
        });
    }
    if (eng.in.project.daughter_mode && eng.compact_order != 4) {
        auto is_bga_block = [&](const FloorplanBlock* block) {
            const auto it = ctx.shapes.find(block->name);
            if (it == ctx.shapes.end()) return false;
            for (const auto& s : it->second)
                if (!s.bga_shadow_top.empty() || !s.bga_shadow_bot.empty()) return true;
            return false;
        };
        std::stable_sort(ctx.order.begin(), ctx.order.end(), [&](const auto* a, const auto* b) {
            const bool ba = is_bga_block(a), bb = is_bga_block(b);
            if (ba != bb) return ba;
            if (ba) {
                const auto awh = eng.zbox.at(a->name), bwh = eng.zbox.at(b->name);
                return awh.first * awh.second > bwh.first * bwh.second;
            }
            return false;
        });
    }
    if (!promote.empty()) {
        const auto found = std::find_if(ctx.order.begin(), ctx.order.end(),
                                        [&](const auto* b) { return b->name == promote; });
        if (found != ctx.order.end()) std::rotate(ctx.order.begin(), found, found + 1);
    }
    if (eng.in.project.daughter_mode && !ctx.daughter_promote_after_bga.empty()) {
        auto is_bga = [&](const FloorplanBlock* block) {
            const auto it = ctx.shapes.find(block->name);
            if (it == ctx.shapes.end()) return false;
            for (const auto& s : it->second)
                if (!s.bga_shadow_top.empty() || !s.bga_shadow_bot.empty()) return true;
            return false;
        };
        std::size_t slot = 0;
        while (slot < ctx.order.size() && is_bga(ctx.order[slot])) ++slot;
        for (const auto& name : ctx.daughter_promote_after_bga) {
            if (slot >= ctx.order.size()) break;
            const auto found = std::find_if(ctx.order.begin() + static_cast<std::ptrdiff_t>(slot),
                                            ctx.order.end(),
                                            [&](const auto* b) { return b->name == name; });
            if (found != ctx.order.end()) {
                std::rotate(ctx.order.begin() + static_cast<std::ptrdiff_t>(slot), found, found + 1);
                ++slot;
            }
        }
    }
}

}

bool pack_edge_blocks(PackContext& ctx, bool* order_independent_failure) {
    Engine& eng = ctx.engine;
    const auto edge_rows = build_pack_edge_rows(eng, ctx.counts);
    std::vector<PackEdgeJack> jacks;
    for (const auto& j : eng.plan.som.js)
        jacks.push_back({j.ref, eng.plan.som_x + j.x, eng.plan.som_y + j.y});
    const bool initial_feasibility = eng.in.compact_search && eng.in.experiment &&
        eng.in.experiment->compact_edge_feasibility;
    const auto initial_keepouts = initial_feasibility ? eng.som_keepouts() : std::vector<Box4>{};
    const auto packed = pack_edges(edge_rows, jacks,
        {ctx.bw, ctx.bh, edge_margin, edge_inset, clear, cable_gap, overmold_gap, affinity_floor,
         eng.plan.som_x, eng.plan.som_y, eng.plan.som.w, eng.plan.som.h},
        ctx.counts, initial_feasibility ? &initial_keepouts : nullptr);
    if (initial_feasibility && eng.in.experiment->edge_feasibility_completed)
        eng.in.experiment->edge_feasibility_completed(packed.feasibility_runs, packed.feasibility_intervals,
                                                      packed.feasibility_rejections);
    if (initial_feasibility && !packed.rejection_reason.empty() && eng.in.experiment->edge_feasibility_rejected)
        eng.in.experiment->edge_feasibility_rejected(packed.rejected_edge, packed.rejection_reason,
                                                     packed.feasible_start_low, packed.feasible_start_high);
    if (packed.poses.size() != eng.plan.edge_blocks.size()) return false;
    for (auto& b : eng.plan.edge_blocks)
        for (const auto& p : packed.poses)
            if (p.name == b.name) { b.edge = p.edge; b.x = p.x; b.y = p.y; break; }
    if (eng.in.project.daughter_mode && ctx.daughter_edge_align != 0)
        align_daughter_edge_groups(eng, ctx.bw, ctx.bh, ctx.daughter_edge_align);
    eng.plan.spilled = packed.spilled;
    std::vector<std::tuple<char, double, double, double, double>> run_rows;
    std::vector<Box4> edge_boxes;
    std::vector<EdgeFanoutBlock> fanout_rows;
    for (const auto& b : eng.plan.edge_blocks) {
        run_rows.emplace_back(edge_char(b.edge), b.x, b.y, b.w, b.h);
        edge_boxes.push_back({b.x, b.y, b.x + b.w, b.y + b.h});
        fanout_rows.push_back({b.x, b.y, b.w, b.h, b.fanout_reach, b.fanout_inset, edge_char(b.edge)});
    }
    if (eng.in.compact_search && eng.in.experiment && eng.in.experiment->compact_edge_translation) {
        const auto shifted = translate_edge_runs(fanout_rows, eng.som_keepouts(),
                                                 ctx.bw, ctx.bh, edge_margin, clear, ctx.counts);
        if (shifted.moved_edge) {
            for (std::size_t i = 0; i < eng.plan.edge_blocks.size(); ++i) {
                auto& b = eng.plan.edge_blocks[i];
                b.x = shifted.blocks[i].x;
                b.y = shifted.blocks[i].y;
                run_rows[i] = {edge_char(b.edge), b.x, b.y, b.w, b.h};
                edge_boxes[i] = {b.x, b.y, b.x + b.w, b.y + b.h};
            }
            fanout_rows = shifted.blocks;
            eng.fallback("edge_run_translation");
        }
        if (eng.in.experiment->edge_translation_completed)
            eng.in.experiment->edge_translation_completed(shifted.candidates, shifted.moved_edge, shifted.shift);
        if (!shifted.valid) return false;
    }
    checked_quantization_add(eng.plan.accounting.quantization_engagements, "run_overflow_tol");
    if (!edge_runs_margin_ok(run_rows, ctx.bw, ctx.bh, edge_margin, native_run_overflow_tol())) return false;
    const auto som_rects = eng.som_keepouts();
    if (rects_overlap_any(edge_boxes, som_rects, 1e-6) || !cross_edge_fanout_hold(fanout_rows, clear))
        return false;
    if (order_independent_failure) *order_independent_failure = false;
    return true;
}

void init_pack_occupancy(PackContext& ctx, const std::string& promote) {
    Engine& eng = ctx.engine;
    const auto som_rects = eng.som_keepouts();
    ctx.som_mask = eng.plan.punch_free ? occ_top : occ_punch;
    ctx.edge_mask = ctx.som_mask;
    ctx.som_occ = {eng.plan.som_x - som_pad, eng.plan.som_y - som_pad,
                   eng.plan.som.w + 2 * som_pad, eng.plan.som.h + 2 * som_pad};
    if (!eng.in.project.daughter_mode && eng.plan.punch_free)
        ctx.som_comps = som_components(ctx.som_occ.x, ctx.som_occ.y, eng.plan.dec_radius,
            under_module_cells(eng.plan.som_x, eng.plan.som_y, eng.plan.som.w, eng.plan.som.h,
                               eng.plan.dec_count, dec_inset, ctx.counts),
            {som_rects.begin() + 1, som_rects.end()}, occ_bottom, occ_punch, ctx.counts);
    for (const auto& b : eng.plan.edge_blocks)
        if (eng.plan.punch_free)
            ctx.edge_comps[b.name] = edge_components(edge_char(b.edge), b.x, b.y, ctx.bw, ctx.bh, occ_punch,
                                                     map_get(ctx.co, {b.name, b.shape_idx}), ctx.counts);
    const auto [reach_bound, envelope] = spatial_bounds_accounted(eng.far_ceil, eng.max_reach, clear,
                                                                  eng.in.place_clear, cable_gap, 2.0, ctx.counts);
    if (std::max(clear, 2 * reach_bound) > envelope + 1e-9)
        throw std::logic_error("floorplan: spatial interaction envelope underbounds fan-out reach");
    ctx.lattice_step = eng.in.project.daughter_mode ? daughter_pack_lattice_step_mm.value : occ_step;
    ctx.pack_clear = eng.in.project.daughter_mode ? daughter_pack_clear_mm.value : clear;
    if (eng.in.project.daughter_mode) {
        ctx.evict_budget = 0;
        while (static_cast<double>(ctx.evict_budget) < daughter_evict_budget.value) ++ctx.evict_budget;
    }
    ctx.occ.emplace(ctx.bw, ctx.bh, ctx.pack_clear, envelope, reach_bound, ctx.lattice_step, frontier_half);
    if (eng.in.project.daughter_mode) {
        const bool has_corridors = !eng.daughter_escape_corridors.empty();
        const double nr = std::max(eng.max_reach, clear);
        const Halo never_crowd_inset{nr, nr, nr, nr};
        const double jpad = daughter_jack_court_pad_mm.value;
        for (std::size_t idx = 0; idx < eng.plan.som.js.size(); ++idx) {
            const auto& j = eng.plan.som.js[idx];
            double x0 = eng.plan.som_x + j.x - j.w / 2.0 - jpad;
            double y0 = eng.plan.som_y + j.y - j.h / 2.0 - jpad;
            double x1 = eng.plan.som_x + j.x + j.w / 2.0 + jpad;
            double y1 = eng.plan.som_y + j.y + j.h / 2.0 + jpad;
            if (idx < eng.daughter_escape_corridors.size()) {
                const auto& ec = eng.daughter_escape_corridors[idx];
                x0 = std::min(x0, eng.plan.som_x + ec.x0);
                y0 = std::min(y0, eng.plan.som_y + ec.y0);
                x1 = std::max(x1, eng.plan.som_x + ec.x1);
                y1 = std::max(y1, eng.plan.som_y + ec.y1);
            }
            ctx.occ->add(x0, y0, x1 - x0, y1 - y0, {}, never_crowd_inset, occ_bottom, {}, ctx.counts);
            ctx.daughter_bot_load += (x1 - x0) * (y1 - y0);
        }
        if (has_corridors && eng.daughter_escape_corridors.size() > eng.plan.som.js.size()) {
            for (std::size_t idx = eng.plan.som.js.size(); idx < eng.daughter_escape_corridors.size(); ++idx) {
                const auto& ec = eng.daughter_escape_corridors[idx];
                const double ew = ec.x1 - ec.x0, eh = ec.y1 - ec.y0;
                ctx.occ->add(eng.plan.som_x + ec.x0, eng.plan.som_y + ec.y0,
                             ew, eh, {}, never_crowd_inset, occ_bottom, {}, ctx.counts);
                ctx.daughter_bot_load += ew * eh;
            }
        }
        const double fh = daughter_fiducial_half_mm.value;
        for (const auto& fp : {FloorplanPoint{4.5, 4.5}, FloorplanPoint{ctx.bw - 4.5, ctx.bh - 4.5},
                               FloorplanPoint{4.5, ctx.bh - 4.5}})
            ctx.occ->add(fp.first - fh, fp.second - fh, fh + fh, fh + fh,
                         {}, never_crowd_inset, occ_top, {}, ctx.counts);
    } else {
        ctx.occ->add(ctx.som_occ.x, ctx.som_occ.y, ctx.som_occ.w, ctx.som_occ.h,
                     {}, {}, ctx.som_mask, ctx.som_comps, ctx.counts);
        ctx.corners = legalize_mh_corners(ctx.bw, ctx.bh, mh_corner);
        for (const auto& c : ctx.corners)
            ctx.occ->add(c.x0, c.y0, c.x1 - c.x0, c.y1 - c.y0, {}, {}, occ_punch, {}, ctx.counts);
    }
    for (const auto& b : eng.plan.edge_blocks) {
        ctx.occ->add(b.x, b.y, b.w, b.h, b.fanout_reach, b.fanout_inset, ctx.edge_mask,
                     map_get(ctx.edge_comps, b.name), ctx.counts);
        ctx.centers[b.name] = {b.cx(), b.cy()};
    }
    build_interior_order(ctx, promote);
}

}
