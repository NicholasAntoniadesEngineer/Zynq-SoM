#include "floorplan_pack_internal.hpp"

namespace schgen::floorplan_detail::pack_detail {
namespace {

constexpr NamedConstant legalize_conflict_eps{
    "legalize_conflict_eps", 1e-6, "mm2", "policy",
    "conflict-area tolerance preventing Stage-1 legalization from introducing daughter opposite-face conflicts"};
[[maybe_unused]] constexpr std::array floorplan_pack_legalize_local_registry{
    legalize_conflict_eps};

int occupied_faces(int primary, const std::vector<Comp>& children) {
    for (const auto& child : children) primary |= child.mask;
    return primary;
}

void attach_legalize_callbacks(Engine& eng, FloorplanLegalizeInput& li) {
    li.reservation_retry_started = [&] { eng.fallback("legalize_reservation_retry"); };
    li.facing_retry_started = [&] { eng.fallback("legalize_facing_retry"); };
    if (eng.in.experiment) li.joint_separation_states = eng.in.experiment->joint_separation_states;
    li.joint_retry_started = [&] { eng.fallback("legalize_joint_retry"); };
    li.joint_retry_completed = [&](const JointSeparationWork& work, bool ok) {
        for (std::size_t i = 0; i < work.visited; ++i) eng.fallback("legalize_joint_state");
        for (std::size_t i = 0; i < work.axis_solves; ++i) eng.fallback("legalize_joint_axis");
        for (std::size_t i = 0; i < work.axis_cache_hits; ++i) eng.fallback("legalize_joint_axis_reuse");
        for (std::size_t i = 0; i < work.domain_probes; ++i) eng.fallback("legalize_joint_domain_probe");
        for (std::size_t i = 0; i < work.domain_rejections; ++i) eng.fallback("legalize_joint_domain_reject");
        for (std::size_t i = 0; i < work.qualifications; ++i) eng.fallback("legalize_joint_proposal");
        for (std::size_t i = 0; i < work.qualification_rejections; ++i) eng.fallback("legalize_joint_reject");
        if (work.budget_exhausted) eng.fallback("legalize_joint_budget");
        if (eng.in.experiment && eng.in.experiment->joint_retry_completed)
            eng.in.experiment->joint_retry_completed(work, ok);
    };
}

void populate_legalize_fanout(const PackContext& ctx, FloorplanLegalizeInput& li) {
    const Engine& eng = ctx.engine;
    if (!eng.in.project.daughter_mode) {
        li.fixed_rects.emplace_back("som", legalize_som_rect(eng.plan.som_x, eng.plan.som_y, eng.plan.som.w, eng.plan.som.h, som_pad));
        li.primary_fanout["som"] = {{}, {}, ctx.som_mask, occupied_faces(ctx.som_mask, ctx.som_comps), ctx.som_comps};
    }
    for (const auto& c : ctx.corners) {
        const auto name = "corner@" + number(c.x0) + "," + number(c.y0);
        li.fixed_rects.emplace_back(name, c);
        li.primary_fanout[name] = {{}, {}, occ_punch, occ_punch, std::vector<Comp>{}};
    }
    for (const auto& b : eng.plan.edge_blocks)
        li.primary_fanout[b.name] = {b.fanout_reach, b.fanout_inset, ctx.edge_mask,
                                     occupied_faces(ctx.edge_mask, map_get(ctx.edge_comps, b.name)),
                                     map_get(ctx.edge_comps, b.name)};
    for (const auto& b : eng.plan.interior_blocks) {
        const int mask = eng.reservation_mask(b.name, b.shape_idx, b.side);
        li.primary_fanout[b.name] = {b.fanout_reach, b.fanout_inset, mask,
                                     occupied_faces(mask, map_get(ctx.chosen, b.name)),
                                     map_get(ctx.chosen, b.name),
                                     eng.component_shapes.count({b.name, b.shape_idx}) != 0};
    }
}

FloorplanLegalizeInput build_legalize_input(PackContext& ctx, const std::set<std::string>& movable) {
    Engine& eng = ctx.engine;
    FloorplanLegalizeInput li;
    li.board_w = ctx.bw;
    li.board_h = ctx.bh;
    li.index = eng.in.compose.index;
    li.metrics = eng.in.compose.metrics;
    li.channel_demand = eng.channel_demand;
    li.clear = ctx.pack_clear;
    li.origin = eng.in.origin;
    li.far_guard = sheet_far_guards(eng.in.roles);
    for (const auto& b : eng.plan.interior_blocks) {
        if (b.shape_idx) {
            const auto m = eng.in.compose.shape_metrics.find({b.name, b.shape_idx});
            if (m == eng.in.compose.shape_metrics.end())
                throw std::logic_error("floorplan: " + b.name + " chose shape " + std::to_string(b.shape_idx) +
                                       " but no per-shape zone metrics were registered — the legalizer would judge shape-0 geometry (silent breakage)");
            li.metrics[b.name] = m->second;
        }
    }
    populate_legalize_fanout(ctx, li);
    attach_legalize_callbacks(eng, li);
    auto fix = [&](const FloorplanBlock& b) {
        li.fixed_rects.emplace_back(b.name, Box4{b.x, b.y, b.x + b.w, b.y + b.h});
        li.fixed_poses[b.name] = {b.x, b.y};
    };
    for (const auto& b : eng.plan.edge_blocks) fix(b);
    for (const auto& b : eng.plan.interior_blocks) if (!movable.count(b.name)) fix(b);
    const auto corridors = eng.current_escape_corridors();
    li.fixed_rects.insert(li.fixed_rects.end(), corridors.begin(), corridors.end());
    for (const auto& [name, box] : corridors) {
        (void)box;
        li.primary_fanout[name] = {};
    }
    li.som_core_page = som_core_rect(eng.plan.som_x, eng.plan.som_y, eng.plan.som.w, eng.plan.som.h,
                                     eng.in.origin.first, eng.in.origin.second, .03);
    std::vector<std::tuple<std::string, double, double, double, double>> rows;
    for (const auto& j : eng.plan.som.js) rows.emplace_back(j.ref, j.x, j.y, j.w, j.h);
    for (const auto& [n, x0, y0, x1, y1] : module_connector_rects(eng.plan.som_x, eng.plan.som_y, rows, eng.module_sheet_of))
        li.module_rects[n] = {x0, y0, x1, y1};
    return li;
}

bool run_legalize_attempt(PackContext& ctx, const FloorplanLegalizeInput& li,
                          const std::vector<FloorplanBlock>& orig,
                          const std::set<std::string>& movable,
                          bool do_compact, bool release_neighbours,
                          bool& compaction_attempted) {
    Engine& eng = ctx.engine;
    eng.plan.interior_blocks = orig;
    auto active = li;
    compaction_attempted = false;
    active.compaction_started = [&] { compaction_attempted = true; };
    auto moving = movable;
    if (release_neighbours) {
        eng.fallback("legalize_neighbour_retry");
        for (const auto& b : orig) {
            moving.insert(b.name);
            active.fixed_poses.erase(b.name);
        }
        active.fixed_rects.erase(
            std::remove_if(active.fixed_rects.begin(), active.fixed_rects.end(),
                           [&](const auto& row) { return moving.count(row.first); }),
            active.fixed_rects.end());
    }
    std::vector<FloorplanLegalizeVar> vars;
    for (const auto& b : eng.plan.interior_blocks)
        if (moving.count(b.name)) vars.push_back({b.name, b.w, b.h, {b.x, b.y}, b.x, b.y});
    std::vector<std::string> log;
    active.compact = do_compact;
    if (release_neighbours)
        log.push_back("retry: jointly translate interior neighbours; hardware-fixed obstacles retained");
    active.report_infeasible_cycle = eng.in.experiment && bool(eng.in.experiment->stage_rejected);
    const double conf_before = daughter_plan_conflict(eng);
    if (!floorplan_legalize_compact_accounted(active, vars, log, eng.plan.accounting.quantization_engagements)) {
        ctx.rejected("legalizer", "", do_compact, log);
        return false;
    }
    for (auto& b : eng.plan.interior_blocks)
        for (const auto& v : vars)
            if (v.name == b.name) { b.x = v.x; b.y = v.y; break; }
    if (eng.in.project.daughter_mode &&
        daughter_plan_conflict(eng) > conf_before + legalize_conflict_eps.value) {
        ctx.rejected("post_legalizer_geometry", "", do_compact, log);
        return false;
    }
    std::vector<PairsBlock> ints, edges;
    for (const auto& b : eng.plan.interior_blocks)
        ints.push_back({b.x, b.y, b.w, b.h, b.fanout_reach, b.fanout_inset,
                        eng.reservation_mask(b.name, b.shape_idx, b.side), map_get(ctx.chosen, b.name)});
    for (const auto& b : eng.plan.edge_blocks)
        edges.push_back({b.x, b.y, b.w, b.h, b.fanout_reach, b.fanout_inset,
                         ctx.edge_mask, map_get(ctx.edge_comps, b.name)});
    const int som_check_mask = eng.in.project.daughter_mode ? 0 : ctx.som_mask;
    const double mh_check = eng.in.project.daughter_mode ? 0.0 : mh_corner;
    if (!pairs_hold_from_layout(ints, edges, ctx.som_occ.x, ctx.som_occ.y, ctx.som_occ.w, ctx.som_occ.h,
                                som_check_mask, ctx.som_comps, ctx.bw, ctx.bh, mh_check, occ_punch, ctx.pack_clear, ctx.counts)) {
        ctx.rejected("post_legalizer_geometry", "", do_compact, log);
        return false;
    }
    eng.plan.composition = std::move(log);
    return true;
}

bool verify_experiment_postconditions(const PackContext& ctx) {
    const Engine& eng = ctx.engine;
    if (eng.in.experiment) {
        for (const auto& [sheet, tag] : eng.in.experiment->offered_shape_tags) {
            const auto found = std::find_if(eng.plan.interior_blocks.begin(), eng.plan.interior_blocks.end(),
                                            [name = sheet](const auto& b) { return b.name == name; });
            const auto& variants = eng.in.geometry.shapes.at(sheet);
            if (found == eng.plan.interior_blocks.end() || found->shape_idx < 0 ||
                static_cast<std::size_t>(found->shape_idx) >= variants.size() ||
                variants[static_cast<std::size_t>(found->shape_idx)].tag != tag) {
                ctx.rejected("required_offered_shape", sheet, ctx.compact);
                return false;
            }
        }
        for (const auto& sheet : eng.in.experiment->require_bottom_sheets) {
            const auto found = std::find_if(eng.plan.interior_blocks.begin(), eng.plan.interior_blocks.end(),
                                            [&](const auto& b) { return b.name == sheet; });
            if (found == eng.plan.interior_blocks.end() || found->side != "bottom") {
                ctx.rejected("required_bottom_side", sheet, ctx.compact);
                return false;
            }
        }
    }
    return true;
}

}

bool legalize_and_verify_pack(PackContext& ctx) {
    Engine& eng = ctx.engine;
    if (!eng.in.compose.index.hard.empty() ||
        std::any_of(eng.in.compose.index.soft.begin(), eng.in.compose.index.soft.end(),
                    [](const auto& t) { return t.prefer_short_flow; })) {
        std::set<std::string> participants, movable;
        for (const auto* terms : {&eng.in.compose.index.hard, &eng.in.compose.index.soft})
            for (const auto& t : *terms)
                if ((terms == &eng.in.compose.index.hard &&
                     (t.kind == "flow_hop" || t.kind == "near_max" || t.kind == "facing")) ||
                    t.prefer_short_flow) {
                    participants.insert(t.subject);
                    participants.insert(t.target());
                }
        for (const auto& b : eng.plan.interior_blocks)
            if (participants.count(b.name) && eng.in.compose.wired_participants.count(b.name))
                movable.insert(b.name);
        if (!movable.empty()) {
            const FloorplanLegalizeInput li = build_legalize_input(ctx, movable);
            const auto orig = eng.plan.interior_blocks;
            bool compaction_attempted = false;
            auto legalize = [&](bool do_compact, bool release_neighbours = false) {
                return run_legalize_attempt(ctx, li, orig, movable, do_compact, release_neighbours, compaction_attempted);
            };
            if (!legalize(ctx.compact)) {
                if (ctx.compact && (!li.joint_separation_states || compaction_attempted) && legalize(false)) {
                    eng.fallback("legalize_only_compaction");
                } else {
                    if (!li.joint_separation_states || movable.size() == orig.size()) return false;
                    if (!legalize(ctx.compact, true)) {
                        if (!(ctx.compact && compaction_attempted && legalize(false, true))) return false;
                        eng.fallback("legalize_only_compaction");
                    }
                }
            }
        }
    }
    return verify_experiment_postconditions(ctx);
}

}
