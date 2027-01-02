#include "floorplan_pack_internal.hpp"

namespace schgen::floorplan_detail::pack_detail {
namespace {

constexpr NamedConstant quarter_turn_min_shapes{
    "quarter_turn_min_shapes", 4, "shapes", "policy",
    "minimum shape variants on an interior block to trigger post-seating quarter-turn orientation refinement"};
constexpr NamedConstant quarter_turn_eps{
    "quarter_turn_eps", 1e-6, "mm", "policy",
    "minimum conflict or wirelength improvement required to accept a quarter-turn orientation change"};
constexpr NamedConstant quarter_turn_window_scale{
    "quarter_turn_window_scale", 2.0, "ratio", "policy",
    "board-extent multiplier defining the default unconstrained near-domain window"};
constexpr NamedConstant daughter_reseat_victim_cap{
    "daughter_reseat_victim_cap", 12, "blocks", "policy",
    "maximum nearest placed blocks tried as eviction victims during daughter-mode reseating"};
constexpr NamedConstant daughter_refine_edge_setback_mm{
    "daughter_refine_edge_setback_mm", 0.30, "mm", "policy",
    "board-edge zone origin setback preserved during daughter-mode pose refinement"};
[[maybe_unused]] constexpr std::array floorplan_pack_reseat_local_registry{
    quarter_turn_min_shapes, quarter_turn_eps, quarter_turn_window_scale,
    daughter_reseat_victim_cap, daughter_refine_edge_setback_mm};

struct SavedParticipant {
    FloorplanBlock block;
    std::optional<std::vector<Comp>> chosen;
    std::optional<FloorplanPoint> center;
    std::optional<SideOffer> offer;
};

SavedParticipant save_participant(const PackContext& ctx, const FloorplanBlock& blk) {
    return {blk, save_entry(ctx.chosen, blk.name),
            save_entry(ctx.centers, blk.name),
            save_entry(ctx.engine.side_offers, blk.name)};
}

void restore_participant(PackContext& ctx, FloorplanBlock& blk, const SavedParticipant& saved) {
    blk = saved.block;
    restore_entry(ctx.chosen, blk.name, saved.chosen);
    restore_entry(ctx.centers, blk.name, saved.center);
    restore_entry(ctx.engine.side_offers, blk.name, saved.offer);
}

std::optional<Pose> reseat_displaced(PackContext& ctx, FloorplanBlock& e, FloorplanPoint anchor) {
    Engine& eng = ctx.engine;
    auto p = ctx.place_near_block(e, e.shape_idx, anchor, e.w, e.h, e.fanout_reach, e.fanout_inset,
                                  eng.reservation_mask(e.name, e.shape_idx, e.side),
                                  map_get(ctx.chosen, e.name), nullptr);
    if (!p && ctx.victim_shapes) {
        const auto variants = ctx.shapes.find(e.name);
        const auto restricted = eng.owned_shape_choices.find(e.name);
        if (variants != ctx.shapes.end()) {
            for (const auto k : ctx.shape_trial_order(variants->second)) {
                if (static_cast<int>(k) == e.shape_idx ||
                    (restricted != eng.owned_shape_choices.end() && static_cast<int>(k) != restricted->second))
                    continue;
                const auto& s = variants->second[k];
                if (eng.in.experiment && eng.in.experiment->require_bottom_sheets.count(e.name) && s.side != "bottom")
                    continue;
                eng.fallback("interior_reseat_shape_trial");
                p = ctx.place_near_block(e, static_cast<int>(k), anchor, s.w, s.h, s.reach, s.inset,
                                         eng.reservation_mask(e.name, static_cast<int>(k), s.side), s.comps, nullptr);
                if (!p) continue;
                e.shape_idx = static_cast<int>(k);
                e.side = s.side;
                e.w = s.w;
                e.h = s.h;
                e.fanout_reach = s.reach;
                e.fanout_inset = s.inset;
                e.area = block_area(s.w, s.h, ctx.counts);
                ctx.chosen[e.name] = s.comps;
                eng.side_offers[e.name] = {e.side, e.side, e.shape_idx, std::nullopt, std::nullopt};
                break;
            }
        }
    }
    return p;
}

bool try_reseat_pass0(PackContext& ctx, FloorplanBlock& b, FloorplanBlock& e) {
    ctx.occ_put(b);
    ctx.centers[b.name] = {b.cx(), b.cy()};
    const auto anchor = ctx.fill_anchor ? *ctx.fill_anchor : pack_anchor(ctx.engine.anchor_row(e, ctx.centers));
    const auto p = reseat_displaced(ctx, e, anchor);
    if (!p) {
        ctx.occ_pull(b);
        return false;
    }
    e.x = p->x;
    e.y = p->y;
    ctx.occ_put(e);
    ctx.centers[e.name] = {e.cx(), e.cy()};
    return true;
}

bool try_reseat_pass2_incoming_shape(PackContext& ctx, FloorplanBlock& b, FloorplanPoint a, FloorplanBlock& e) {
    Engine& eng = ctx.engine;
    const int previous = b.shape_idx;
    const auto variants = ctx.shapes.find(b.name);
    const auto restricted = eng.owned_shape_choices.find(b.name);
    if (variants == ctx.shapes.end()) return false;
    for (const auto k : ctx.shape_trial_order(variants->second)) {
        if (static_cast<int>(k) == previous ||
            (restricted != eng.owned_shape_choices.end() && static_cast<int>(k) != restricted->second))
            continue;
        const auto& s = variants->second[k];
        if (eng.in.experiment && eng.in.experiment->require_bottom_sheets.count(b.name) && s.side != "bottom")
            continue;
        eng.fallback("interior_reseat_incoming_shape_trial");
        const auto p = ctx.place_near_block(b, static_cast<int>(k), a, s.w, s.h, s.reach, s.inset,
                                            eng.reservation_mask(b.name, static_cast<int>(k), s.side), s.comps, &e);
        if (!p) continue;
        b.shape_idx = static_cast<int>(k);
        b.side = s.side;
        b.fanout_reach = s.reach;
        b.fanout_inset = s.inset;
        apply_pose(b, *p);
        b.area = block_area(b.w, b.h, ctx.counts);
        ctx.chosen[b.name] = s.comps;
        ctx.occ_put(b);
        ctx.centers[b.name] = {b.cx(), b.cy()};
        const auto anchor = ctx.fill_anchor ? *ctx.fill_anchor : pack_anchor(eng.anchor_row(e, ctx.centers));
        const auto next = reseat_displaced(ctx, e, anchor);
        if (!next) { ctx.occ_pull(b); continue; }
        e.x = next->x;
        e.y = next->y;
        ctx.occ_put(e);
        ctx.centers[e.name] = {e.cx(), e.cy()};
        eng.side_offers[b.name] = {b.side, b.side, b.shape_idx, std::nullopt, std::nullopt};
        return true;
    }
    return false;
}

bool try_reseat_pass1_pose(PackContext& ctx, FloorplanBlock& b, FloorplanPoint a, FloorplanBlock& e,
                           const SavedParticipant& saved_e, FloorplanPoseRetryObservation& observation) {
    Engine& eng = ctx.engine;
    const auto first = FloorplanPoint{b.x, b.y};
    auto win = evict_window(e.x, e.y, e.w, e.h, e.fanout_reach, e.fanout_inset, map_get(ctx.chosen, e.name),
                            b.w, b.h, b.fanout_reach, b.fanout_inset, map_get(ctx.chosen, b.name), ctx.pack_clear);
    ctx.near_domain(b, b.shape_idx, win);
    const auto limits = *eng.in.experiment->reseat_pose_limits;
    const auto poses = ctx.occ->place_near_candidates(a.first, a.second, b.w, b.h, b.fanout_reach, b.fanout_inset,
        eng.reservation_mask(b.name, b.shape_idx, b.side), map_get(ctx.chosen, b.name),
        std::get<0>(win), std::get<1>(win), std::get<2>(win), std::get<3>(win),
        limits.poses, limits.frontier_nodes, ctx.counts);
    observation.generated = poses.poses.size();
    observation.frontier_nodes = poses.frontier_nodes;
    observation.budget_exhausted = poses.budget_exhausted;
    observation.result_capped = !poses.search_complete && !poses.budget_exhausted;
    if (observation.budget_exhausted) eng.fallback("interior_reseat_pose_budget");
    if (observation.result_capped) eng.fallback("interior_reseat_pose_cap");
    for (const auto& p : poses.poses) {
        if (p.x == first.first && p.y == first.second) continue;
        eng.fallback("interior_reseat_pose_trial");
        ++observation.attempted;
        b.x = p.x;
        b.y = p.y;
        ctx.occ_put(b);
        ctx.centers[b.name] = {b.cx(), b.cy()};
        const auto anchor = ctx.fill_anchor ? *ctx.fill_anchor : pack_anchor(eng.anchor_row(e, ctx.centers));
        const auto next = reseat_displaced(ctx, e, anchor);
        if (!next) { ctx.occ_pull(b); continue; }
        if (ctx.first_recovery && ctx.first_pose_skip) {
            --ctx.first_pose_skip;
            ++observation.skipped;
            eng.fallback("interior_reseat_pose_skip");
            ctx.occ_pull(b);
            restore_participant(ctx, e, saved_e);
            continue;
        }
        ctx.first_recovery = false;
        if (ctx.selected_pose) *ctx.selected_pose = true;
        e.x = next->x;
        e.y = next->y;
        ctx.occ_put(e);
        ctx.centers[e.name] = {e.cx(), e.cy()};
        eng.side_offers[b.name] = {b.side, b.side, b.shape_idx, std::nullopt, std::nullopt};
        return true;
    }
    return false;
}

bool try_reseat_single_victim(PackContext& ctx, FloorplanBlock& b, FloorplanPoint a,
                              const std::vector<int>& ranked, bool alternatives) {
    Engine& eng = ctx.engine;
    for (int pass = 0; pass < (ctx.incoming_shapes ? 3 : (alternatives ? 2 : 1)); ++pass) {
        if (pass == 1 && !alternatives) continue;
        for (int idx : ranked) {
            auto& e = *ctx.placed[idx];
            const auto saved_b = save_participant(ctx, b);
            const auto saved_e = save_participant(ctx, e);
            FloorplanPoseRetryObservation observation;
            if (pass == 1) {
                observation.incoming = b.name;
                observation.displaced = e.name;
                eng.fallback("interior_reseat_pose_search");
            }
            ctx.occ_pull(e);
            bool ok = ctx.seat_block(b, a, &e);
            const bool incoming_seated = ok;
            if (ok && !pass) ok = try_reseat_pass0(ctx, b, e);
            else if (ok && pass == 2) ok = try_reseat_pass2_incoming_shape(ctx, b, a, e);
            else if (ok) ok = try_reseat_pass1_pose(ctx, b, a, e, saved_e, observation);
            if (ok) {
                --ctx.evict_budget;
                eng.fallback("interior_reseat_retry");
            } else {
                restore_participant(ctx, b, saved_b);
                restore_participant(ctx, e, saved_e);
                ctx.occ_put(e);
            }
            if (eng.in.experiment && eng.in.experiment->reseat_completed)
                eng.in.experiment->reseat_completed({ctx.bw, ctx.bh, b.name, e.name,
                                                     incoming_seated, ok, eng.plan.punch_free, eng.compact_order});
            if (pass == 1 && eng.in.experiment && eng.in.experiment->pose_retry_completed) {
                observation.success = ok;
                eng.in.experiment->pose_retry_completed(observation);
            }
            if (ok) return true;
        }
    }
    return false;
}

bool try_reseat_pair_second_pose(PackContext& ctx, FloorplanBlock& first, FloorplanBlock& second,
                                 FloorplanPoint first_anchor, const Pose& one_pose,
                                 bool& first_seated) {
    Engine& eng = ctx.engine;
    ctx.occ_pull(first);
    first_seated = false;
    auto win = std::make_tuple(-ctx.bw, 2 * ctx.bw, -ctx.bh, 2 * ctx.bh);
    ctx.near_domain(first, first.shape_idx, win);
    const auto limits = *eng.in.experiment->reseat_pose_limits;
    eng.fallback("interior_reseat_pair_pose_search");
    const auto poses = ctx.occ->place_near_candidates(first_anchor.first, first_anchor.second,
        first.w, first.h, first.fanout_reach, first.fanout_inset,
        eng.reservation_mask(first.name, first.shape_idx, first.side), map_get(ctx.chosen, first.name),
        std::get<0>(win), std::get<1>(win), std::get<2>(win), std::get<3>(win),
        limits.poses, limits.frontier_nodes, ctx.counts);
    if (poses.budget_exhausted) eng.fallback("interior_reseat_pair_pose_budget");
    if (!poses.search_complete && !poses.budget_exhausted) eng.fallback("interior_reseat_pair_pose_cap");
    for (const auto& p : poses.poses) {
        if (p.x == one_pose.x && p.y == one_pose.y) continue;
        eng.fallback("interior_reseat_pair_pose_trial");
        first.x = p.x;
        first.y = p.y;
        ctx.occ_put(first);
        first_seated = true;
        ctx.centers[first.name] = {first.cx(), first.cy()};
        const auto next = reseat_displaced(ctx, second, pack_anchor(eng.anchor_row(second, ctx.centers)));
        if (next) {
            second.x = next->x;
            second.y = next->y;
            ctx.occ_put(second);
            ctx.centers[second.name] = {second.cx(), second.cy()};
            eng.fallback("interior_reseat_pair_pose_recovered");
            return true;
        }
        ctx.occ_pull(first);
        first_seated = false;
    }
    return false;
}

bool attempt_pair_combo(PackContext& ctx, FloorplanBlock& b, FloorplanPoint a,
                        FloorplanBlock& first, FloorplanBlock& second) {
    Engine& eng = ctx.engine;
    const auto saved_b = save_participant(ctx, b);
    const auto saved_first = save_participant(ctx, first);
    const auto saved_second = save_participant(ctx, second);
    eng.fallback("interior_reseat_pair_trial");
    ctx.occ_pull(first);
    ctx.occ_pull(second);
    const bool incoming = ctx.seat_block(b, a, nullptr);
    bool first_seated = false, second_seated = false;
    if (incoming) {
        ctx.occ_put(b);
        ctx.centers[b.name] = {b.cx(), b.cy()};
        const auto first_anchor = pack_anchor(eng.anchor_row(first, ctx.centers));
        const auto one = reseat_displaced(ctx, first, first_anchor);
        if (one) {
            first.x = one->x;
            first.y = one->y;
            ctx.occ_put(first);
            ctx.centers[first.name] = {first.cx(), first.cy()};
            first_seated = true;
            const auto two = reseat_displaced(ctx, second, pack_anchor(eng.anchor_row(second, ctx.centers)));
            if (two) {
                second.x = two->x;
                second.y = two->y;
                ctx.occ_put(second);
                ctx.centers[second.name] = {second.cx(), second.cy()};
                second_seated = true;
            }
            if (!second_seated)
                second_seated = try_reseat_pair_second_pose(ctx, first, second, first_anchor, *one, first_seated);
        }
    }
    if (second_seated) {
        ctx.evict_budget -= 2;
        for (const auto* moved : {&b, &first, &second})
            eng.side_offers[moved->name] = {moved->side, moved->side, moved->shape_idx, std::nullopt, std::nullopt};
        eng.fallback("interior_reseat_pair_recovered");
        eng.fallback("interior_reseat_retry");
        return true;
    }
    if (first_seated) ctx.occ_pull(first);
    if (incoming) ctx.occ_pull(b);
    restore_participant(ctx, b, saved_b);
    restore_participant(ctx, first, saved_first);
    restore_participant(ctx, second, saved_second);
    ctx.occ_put(first);
    ctx.occ_put(second);
    eng.fallback("interior_reseat_pair_rejected");
    return false;
}

bool try_reseat_pair_victims(PackContext& ctx, FloorplanBlock& b, FloorplanPoint a,
                             const std::vector<int>& ranked) {
    for (std::size_t i = 0; i < ranked.size(); ++i)
        for (std::size_t j = i + 1; j < ranked.size(); ++j)
            for (bool reverse : {false, true}) {
                auto& first = *ctx.placed[ranked[reverse ? j : i]];
                auto& second = *ctx.placed[ranked[reverse ? i : j]];
                if (attempt_pair_combo(ctx, b, a, first, second)) return true;
            }
    return false;
}

bool blocks_daughter_stitch(const PackContext& ctx) {
    const Engine& eng = ctx.engine;
    if (!eng.in.project.daughter_mode || eng.daughter_stitch_windows.empty()) return false;
    const double span_diam = 2.0 * layout::constants::daughter_stitch_half_width.value;
    for (const auto* b : ctx.order) {
        const auto& comps = map_get(ctx.chosen, b->name);
        for (const auto& c : comps) {
            if ((c.mask & occ_top) == 0) continue;
            if (std::min(c.w, c.h) < span_diam) continue;
            const Box4 cb{b->x + c.dx, b->y + c.dy, b->x + c.dx + c.w, b->y + c.dy + c.h};
            for (const auto& sw : eng.daughter_stitch_windows) {
                const Box4 wb{eng.plan.som_x + sw.x0, eng.plan.som_y + sw.y0,
                              eng.plan.som_x + sw.x1, eng.plan.som_y + sw.y1};
                if (cb.x0 < wb.x1 && cb.x1 > wb.x0 && cb.y0 < wb.y1 && cb.y1 > wb.y0) return true;
            }
        }
    }
    return false;
}

std::optional<FloorplanPoint> quarter_turn_pose(
    PackContext& ctx, FloorplanBlock& b, int k, const Shape& cand,
    const FloorplanBlock& orig) {
    const int mask = ctx.engine.reservation_mask(b.name, k, cand.side);
    const double scale = quarter_turn_window_scale.value;
    auto win = std::make_tuple(-ctx.bw, scale * ctx.bw, -ctx.bh, scale * ctx.bh);
    ctx.near_domain(b, k, win);
    if (cand.w == orig.w && cand.h == orig.h) {
        if (orig.x < std::get<0>(win) || orig.x > std::get<1>(win) ||
            orig.y < std::get<2>(win) || orig.y > std::get<3>(win))
            return std::nullopt;
        if (!ctx.occ->fits_hashed(orig.x, orig.y, cand.w, cand.h, cand.reach, cand.inset, mask, cand.comps, ctx.counts))
            return std::nullopt;
        return FloorplanPoint{orig.x, orig.y};
    }
    const auto placed = ctx.place_near_block(
        b, k, {orig.cx(), orig.cy()}, cand.w, cand.h, cand.reach, cand.inset, mask, cand.comps, nullptr);
    if (!placed) return std::nullopt;
    return FloorplanPoint{placed->x, placed->y};
}

bool better_quarter_turn(double conf, double orient_score, std::size_t cross, double est,
                         double best_conf, double best_orient, std::size_t best_cross,
                         double best_est, double eps) {
    if (conf < best_conf - eps) return true;
    if (conf > best_conf + eps) return false;
    if (orient_score < best_orient - eps) return true;
    if (orient_score > best_orient + eps) return false;
    if (cross != best_cross) return cross < best_cross;
    return est < best_est - eps;
}

void apply_quarter_turn_state(PackContext& ctx, FloorplanBlock& b, int shape_idx,
                              const Shape& cand, FloorplanPoint xy) {
    b.shape_idx = shape_idx;
    b.side = cand.side;
    b.x = xy.first;
    b.y = xy.second;
    b.w = cand.w;
    b.h = cand.h;
    b.fanout_reach = cand.reach;
    b.fanout_inset = cand.inset;
    ctx.chosen[b.name] = cand.comps;
}

void refine_block_quarter_turns(PackContext& ctx, FloorplanBlock& b, const std::vector<Shape>& variants) {
    Engine& eng = ctx.engine;
    const auto saved = save_participant(ctx, b);
    const bool is_array = daughter_bay_seed(eng) && daughter_is_array_block(ctx, b.name);
    const auto saved_jm = is_array
        ? daughter_array_jack_metrics(eng, b.name, saved.block.shape_idx, saved.block.x, saved.block.y)
        : DaughterArrayJackMetrics{};
    const bool check_cross = is_array && saved_jm.edges > 0;
    double best_conf = daughter_plan_conflict(eng);
    double best_orient = check_cross ? saved_jm.orient_score_mm : 0.0;
    std::size_t best_cross = check_cross ? saved_jm.crossings : 0;
    double best_est = eng.estimate();
    int best_k = saved.block.shape_idx;
    FloorplanPoint best_xy{saved.block.x, saved.block.y};
    ctx.occ_pull(b);
    for (std::size_t k = 0; k < variants.size(); ++k) {
        if (static_cast<int>(k) == saved.block.shape_idx || variants[k].side != saved.block.side) continue;
        const auto pos = quarter_turn_pose(ctx, b, static_cast<int>(k), variants[k], saved.block);
        if (!pos) continue;
        apply_quarter_turn_state(ctx, b, static_cast<int>(k), variants[k], *pos);
        if (blocks_daughter_stitch(ctx)) continue;
        const double conf = daughter_plan_conflict(eng);
        const auto jm = check_cross
            ? daughter_array_jack_metrics(eng, b.name, static_cast<int>(k), pos->first, pos->second)
            : DaughterArrayJackMetrics{};
        const double orient_score = check_cross ? jm.orient_score_mm : 0.0;
        const std::size_t cross = check_cross ? jm.crossings : 0;
        const double est = eng.estimate();
        if (better_quarter_turn(conf, orient_score, cross, est,
                                best_conf, best_orient, best_cross, best_est, quarter_turn_eps.value)) {
            best_conf = conf;
            best_orient = orient_score;
            best_cross = cross;
            best_est = est;
            best_k = static_cast<int>(k);
            best_xy = *pos;
        }
    }
    if (best_k != saved.block.shape_idx) {
        apply_quarter_turn_state(ctx, b, best_k, variants[static_cast<std::size_t>(best_k)], best_xy);
        b.area = block_area(b.w, b.h, ctx.counts);
        ctx.centers[b.name] = {b.cx(), b.cy()};
        eng.side_offers[b.name] = {b.side, b.side, b.shape_idx, std::nullopt, std::nullopt};
        ctx.occ_put(b);
        return;
    }
    restore_participant(ctx, b, saved);
    ctx.occ_put(b);
}

void refine_quarter_turns(PackContext& ctx) {
    Engine& eng = ctx.engine;
    if (!eng.in.project.daughter_mode || eng.in.experiment || eng.shape_replay_trace) return;
    for (auto* b : ctx.order) {
        if (eng.owned_shape_choices.count(b->name) || eng.shape_replay_choices.count(b->name)) continue;
        const auto vit = ctx.shapes.find(b->name);
        if (vit == ctx.shapes.end() ||
            static_cast<double>(vit->second.size()) < quarter_turn_min_shapes.value)
            continue;
        refine_block_quarter_turns(ctx, *b, vit->second);
    }
}

void refine_interior_poses(PackContext& ctx) {
    Engine& eng = ctx.engine;
    std::vector<FloorplanPoint> pre_refine;
    pre_refine.reserve(ctx.order.size());
    for (const auto* b : ctx.order) pre_refine.emplace_back(b->x, b->y);
    std::vector<RefineBlock> refine;
    for (const auto* b : ctx.order) {
        RefineBlock row;
        row.name = b->name;
        row.x = b->x;
        row.y = b->y;
        row.w = b->w;
        row.h = b->h;
        row.reach = b->fanout_reach;
        row.inset = b->fanout_inset;
        row.mask = eng.reservation_mask(b->name, b->shape_idx, b->side);
        row.comps = map_get(ctx.chosen, b->name);
        row.anchor = eng.anchor_row(*b, ctx.centers);
        row.aff_named = map_get(eng.affinity, b->name);
        const auto unrestricted = std::make_tuple(-ctx.bw, 2 * ctx.bw, -ctx.bh, 2 * ctx.bh);
        auto win = unrestricted;
        ctx.near_domain(*b, b->shape_idx, win);
        if (eng.in.project.daughter_mode) {
            const double m = daughter_refine_edge_setback_mm.value;
            std::get<0>(win) = std::max(std::get<0>(win), m);
            std::get<1>(win) = std::min(std::get<1>(win), ctx.bw - b->w - m);
            std::get<2>(win) = std::max(std::get<2>(win), m);
            std::get<3>(win) = std::min(std::get<3>(win), ctx.bh - b->h - m);
        }
        if (win != unrestricted) row.translation_window = win;
        if (b->pull && !b->pull->exclusive) row.pull_to = b->pull->to;
        refine.push_back(std::move(row));
    }
    const double conf_before = daughter_plan_conflict(eng);
    const auto refined = refine_pack_passes(*ctx.occ, std::move(refine),
        std::unordered_map<std::string, FloorplanPoint>(ctx.centers.begin(), ctx.centers.end()),
        16, ctx.bw, ctx.bh, ctx.counts);
    for (std::size_t i = 0; i < ctx.order.size(); ++i) {
        ctx.order[i]->x = refined.poses[i].first;
        ctx.order[i]->y = refined.poses[i].second;
    }
    if (blocks_daughter_stitch(ctx) ||
        daughter_plan_conflict(eng) > conf_before + quarter_turn_eps.value) {
        for (std::size_t i = 0; i < ctx.order.size(); ++i) {
            ctx.order[i]->x = pre_refine[i].first;
            ctx.order[i]->y = pre_refine[i].second;
        }
    } else {
        for (std::size_t i = 0; i < ctx.order.size(); ++i) {
            auto* b = ctx.order[i];
            const double nx = b->x, ny = b->y;
            b->x = pre_refine[i].first;
            b->y = pre_refine[i].second;
            ctx.occ_pull(*b);
            b->x = nx;
            b->y = ny;
            ctx.occ_put(*b);
            ctx.centers[b->name] = {b->cx(), b->cy()};
        }
    }
    refine_quarter_turns(ctx);
}

}

bool retry_seat_block(PackContext& ctx, FloorplanBlock& b, FloorplanPoint a) {
    if (ctx.evict_budget < 1) return false;
    std::vector<std::tuple<double, double, double, double, std::string>> ranks;
    for (const auto* p : ctx.placed) ranks.emplace_back(p->x, p->y, p->w, p->h, p->name);
    auto ranked = reseat_rank(a.first, a.second, ranks);
    while (ctx.engine.in.project.daughter_mode &&
           static_cast<double>(ranked.size()) > daughter_reseat_victim_cap.value)
        ranked.pop_back();
    const bool alternatives = ctx.engine.in.experiment && ctx.engine.in.experiment->reseat_pose_limits.has_value();
    if (try_reseat_single_victim(ctx, b, a, ranked, alternatives)) return true;
    if (ctx.victim_shapes && ctx.incoming_shapes && alternatives && ctx.evict_budget >= 2)
        return try_reseat_pair_victims(ctx, b, a, ranked);
    return false;
}

bool seat_and_refine_interior(
    PackContext& ctx, std::string* failed_subject,
    const std::optional<FloorplanPoint>& first_anchor,
    const std::optional<FloorplanPoint>& second_anchor,
    const std::optional<FloorplanPoint>& third_anchor,
    const std::optional<FloorplanPoint>& fill_anchor) {
    Engine& eng = ctx.engine;
    ctx.fill_anchor = fill_anchor;
    for (std::size_t order_idx = 0; order_idx < ctx.order.size(); ++order_idx) {
        auto* b = ctx.order[order_idx];
        std::tie(b->w, b->h) = eng.zbox.at(b->name);
        b->area = block_area(b->w, b->h, ctx.counts);
        const auto a = (first_anchor && order_idx == 0) ? *first_anchor
                     : (second_anchor && order_idx == 1) ? *second_anchor
                     : (third_anchor && order_idx == 2) ? *third_anchor
                     : fill_anchor ? *fill_anchor
                     : pack_anchor(eng.anchor_row(*b, ctx.centers));
        if (ctx.seat_block(*b, a, nullptr)) {
            ctx.occ_put(*b);
            ctx.centers[b->name] = {b->cx(), b->cy()};
        } else if (!retry_seat_block(ctx, *b, a)) {
            if (failed_subject && b != ctx.order.front()) *failed_subject = b->name;
            ctx.rejected("interior_seating", b->name, ctx.compact);
            return false;
        }
        ctx.placed.push_back(b);
    }
    if (blocks_daughter_stitch(ctx)) {
        ctx.rejected("daughter_stitch_monolith", "", ctx.compact);
        return false;
    }
    refine_interior_poses(ctx);
    return true;
}

}
