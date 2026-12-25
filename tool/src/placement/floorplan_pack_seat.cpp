#include "floorplan_pack_internal.hpp"

namespace schgen::floorplan_detail::pack_detail {
namespace {

std::vector<SeatShapeCand> build_shape_candidates(
    PackContext& ctx, const FloorplanBlock& b,
    const std::vector<Shape>& variants, FloorplanPoint a,
    const FloorplanBlock* evicted, bool& monolith) {
    (void)a;
    Engine& eng = ctx.engine;
    std::vector<SeatShapeCand> cands;
    const auto restricted = eng.owned_shape_choices.find(b.name);
    const auto replay = eng.shape_replay_choices.find(b.name);
    const bool first_choice = replay != eng.shape_replay_choices.end() &&
                              ctx.initial_shape_choices.insert(b.name).second;
    for (std::size_t k = 0; k < variants.size(); ++k) {
        if (restricted != eng.owned_shape_choices.end() && static_cast<int>(k) != restricted->second) continue;
        if (first_choice && replay != eng.shape_replay_choices.end() && static_cast<int>(k) != replay->second) continue;
        const auto& s = variants[k];
        if (eng.in.experiment && eng.in.experiment->require_bottom_sheets.count(b.name) && s.side != "bottom") continue;
        if (ctx.has_stitch_monolith(s.comps)) monolith = true;
        auto win = std::make_tuple(-ctx.bw, 2 * ctx.bw, -ctx.bh, 2 * ctx.bh);
        if (evicted)
            win = evict_window(evicted->x, evicted->y, evicted->w, evicted->h,
                               evicted->fanout_reach, evicted->fanout_inset,
                               map_get(ctx.chosen, evicted->name),
                               s.w, s.h, s.reach, s.inset, s.comps, clear);
        ctx.near_domain(b, static_cast<int>(k), win);
        cands.push_back({static_cast<int>(k), s.w, s.h, s.reach, s.inset,
                         eng.reservation_mask(b.name, static_cast<int>(k), s.side),
                         s.side, s.comps, std::get<0>(win), std::get<1>(win),
                         std::get<2>(win), std::get<3>(win)});
    }
    return cands;
}

double daughter_stitch_overlap_penalty(const Engine& eng, const std::vector<Comp>& comps,
                                       const SeatShapeHit& h) {
    double ov = 0;
    for (const auto& c : comps) {
        if (c.w < 8. || c.h < 8.) continue;
        const double cx0 = h.x + c.dx, cy0 = h.y + c.dy;
        const double cx1 = cx0 + c.w, cy1 = cy0 + c.h;
        for (const auto& j : eng.in.som.js) {
            const double jx0 = eng.plan.som_x + j.x - j.w / 2. - 2.0;
            const double jy0 = eng.plan.som_y + j.y - j.h / 2. - 2.0;
            const double jx1 = eng.plan.som_x + j.x + j.w / 2. + 2.0;
            const double jy1 = eng.plan.som_y + j.y + j.h / 2. + 2.0;
            const double ix = std::max(0., std::min(cx1, jx1) - std::max(cx0, jx0));
            const double iy = std::max(0., std::min(cy1, jy1) - std::max(cy0, jy0));
            ov += ix * iy;
        }
    }
    return ov;
}

template<class EvalFn>
void select_area_first_hit(PackContext& ctx, const std::vector<Shape>& variants,
                           const std::vector<SeatShapeHit>& hits,
                           double incumbent, double challenger, EvalFn& evaluate,
                           SeatShapeHit& best, double& selected) {
    Engine& eng = ctx.engine;
    std::vector<double> areas;
    areas.reserve(hits.size());
    for (const auto& h : hits) areas.push_back(block_area(h.w, h.h, ctx.counts));
    const double minimum = *std::min_element(areas.begin(), areas.end());
    std::optional<OutlineCandidate> rank;
    for (std::size_t i = 0; i < hits.size(); ++i) {
        const auto& h = hits[i];
        const bool competitive = areas[i] == minimum;
        auto value = i == 0 ? std::optional<double>(incumbent)
                            : (i == 1 ? std::optional<double>(challenger)
                                      : evaluate(h, competitive));
        if (!competitive) continue;
        double est = value.value();
        if (eng.in.project.daughter_mode)
            est += daughter_stitch_overlap_penalty(eng, variants[h.index].comps, h) * 100.;
        const OutlineCandidate candidate{areas[i], h.w, h.h, est, 0};
        if (!rank || prefer_outline(candidate, *rank)) {
            rank = candidate;
            best = h;
            selected = *value;
        }
    }
}

void apply_quality_tiebreak(const Engine& eng, const std::string& name,
                            const std::vector<SeatShapeHit>& hits,
                            const std::vector<double>& evaluated,
                            SeatShapeHit& best, double& selected) {
    const OwnedShapeTieRank primary{best.index, true, best.w, best.h,
                                    selected, best.dist_key, best.side};
    std::vector<OwnedShapeTieRank> bucket;
    for (std::size_t i = 0; i < hits.size(); ++i) {
        const auto& h = hits[i];
        OwnedShapeTieRank rank{h.index, true, h.w, h.h, evaluated.at(i), h.dist_key, h.side};
        if (owned_shape_same_primary_rank(rank, primary)) bucket.push_back(rank);
    }
    const auto winner = owned_shape_select_tied_bucket(true, eng.in.owned_shape_quality, name, bucket);
    if (winner) {
        for (std::size_t i = 0; i < hits.size(); ++i) {
            if (hits[i].index == *winner) {
                best = hits[i];
                selected = evaluated.at(i);
                break;
            }
        }
    }
    if (eng.in.experiment && eng.in.experiment->owned_quality_first) {
        std::vector<OwnedShapeLocatedRank> alternatives;
        for (std::size_t i = 0; i < hits.size(); ++i) {
            const auto& h = hits[i];
            alternatives.push_back({{h.index, true, h.w, h.h, evaluated.at(i), h.dist_key, h.side}, h.x, h.y});
        }
        const int choice = owned_shape_select_same_pose_quality(eng.in.owned_shape_quality, name,
                                                                  alternatives, best.index);
        for (std::size_t i = 0; i < hits.size(); ++i) {
            if (hits[i].index == choice) {
                best = hits[i];
                selected = evaluated.at(i);
                break;
            }
        }
    }
}

void record_shape_selection(PackContext& ctx, const FloorplanBlock& b,
                            const std::vector<SeatShapeHit>& hits,
                            const std::vector<double>& evaluated,
                            const SeatShapeHit& best,
                            double incumbent, double challenger, double selected,
                            bool observe_selection) {
    Engine& eng = ctx.engine;
    if (ctx.trace_choices && ctx.traced_choices.insert(b.name).second) {
        auto indices = face_diverse_replay_indices(hits, best);
        eng.shape_replay_trace->emplace_back(b.name, std::move(indices));
    }
    if (observe_selection) {
        std::vector<OwnedShapeTieRank> alternatives;
        alternatives.reserve(evaluated.size());
        for (std::size_t i = 0; i < evaluated.size(); ++i) {
            const auto& h = hits[i];
            alternatives.push_back({h.index, true, h.w, h.h, evaluated.at(i), h.dist_key, h.side});
        }
        eng.in.experiment->owned_shape_selection_completed(b.name, alternatives, eng.in.owned_shape_quality, best.index);
    }
    eng.side_offers[b.name] = {hits[0].side + "(incumbent)/" + (eng.in.compact_search ? "all-shapes" : hits[1].side),
                               best.side, best.index, incumbent, eng.in.compact_search ? selected : challenger};
    if (eng.in.compact_search && std::all_of(hits.begin(), hits.end(), [&](const auto& h) { return h.side == hits[0].side; }))
        eng.side_offers[b.name] = {best.side, best.side, best.index, std::nullopt, std::nullopt};
}

template<class EvalFn>
void select_best_from_multiple_hits(PackContext& ctx, FloorplanBlock& b,
                                    const std::vector<Shape>& variants,
                                    const std::vector<SeatShapeHit>& hits,
                                    EvalFn& evaluate, SeatShapeHit& best) {
    Engine& eng = ctx.engine;
    const auto judge = [&](const SeatShapeHit& h) { return evaluate(h, true).value(); };
    const double incumbent = judge(hits[0]);
    const double challenger = judge(hits[1]);
    const auto quality = eng.in.owned_shape_quality.lower_bound({b.name, 0});
    const bool has_quality = eng.in.compact_search && quality != eng.in.owned_shape_quality.end() &&
                             quality->first.first == b.name;
    const bool observe_selection = eng.in.experiment && bool(eng.in.experiment->owned_shape_selection_completed);
    const bool area_first = (eng.in.compact_search && eng.in.experiment && eng.in.experiment->shape_area_first) ||
                            (eng.in.project.daughter_mode && ctx.daughter_area_first);
    double selected = incumbent;
    std::vector<double> evaluated;
    if (area_first && !observe_selection) {
        select_area_first_hit(ctx, variants, hits, incumbent, challenger, evaluate, best, selected);
    } else {
        if (has_quality || observe_selection || area_first) {
            evaluated.reserve(hits.size());
            evaluated = {incumbent, challenger};
        }
        if (pick_sided_challenger(incumbent, challenger, 1e-6)) best = hits[1];
        selected = best.index == hits[1].index ? challenger : incumbent;
        if (eng.in.compact_search) {
            for (std::size_t i = 2; i < hits.size(); ++i) {
                const double value = judge(hits[i]);
                if (has_quality || observe_selection || area_first) evaluated.push_back(value);
                if (pick_sided_challenger(selected, value, 1e-6)) { best = hits[i]; selected = value; }
            }
        }
        if (has_quality) apply_quality_tiebreak(eng, b.name, hits, evaluated, best, selected);
        if (area_first) {
            std::optional<OutlineCandidate> rank;
            for (std::size_t i = 0; i < hits.size(); ++i) {
                const auto& h = hits[i];
                const OutlineCandidate candidate{block_area(h.w, h.h, ctx.counts), h.w, h.h, evaluated.at(i), 0};
                if (!rank || prefer_outline(candidate, *rank)) {
                    rank = candidate;
                    best = h;
                    selected = evaluated.at(i);
                }
            }
        }
    }
    record_shape_selection(ctx, b, hits, evaluated, best, incumbent, challenger, selected, observe_selection);
}

}

void PackContext::rejected(const std::string& stage, const std::string& subject, bool phase_compact,
                           const std::vector<std::string>& diagnostics) const {
    if (!subject.empty()) engine.rejected_subjects.insert(subject);
    std::string reason = stage + (subject.empty() ? "" : " " + subject);
    for (const auto& line : diagnostics) {
        if (line.rfind("REJECT", 0) == 0) {
            std::string kept;
            for (std::size_t at = 0; at < line.size();) {
                const auto margin = line.find(" margin ", at);
                if (margin == std::string::npos) { kept += line.substr(at); break; }
                kept += line.substr(at, margin - at);
                const auto next = line.find(';', margin);
                at = next == std::string::npos ? line.size() : next;
            }
            reason += ": " + kept;
            break;
        }
    }
    ++engine.rejection_reasons[reason];
    if (engine.in.experiment && engine.in.experiment->stage_rejected)
        engine.in.experiment->stage_rejected({bw, bh, stage, subject, phase_compact,
                                              engine.plan.punch_free, engine.compact_order, diagnostics});
}

void PackContext::occ_put(const FloorplanBlock& b) {
    occ->add(b.x, b.y, b.w, b.h, b.fanout_reach, b.fanout_inset,
             engine.reservation_mask(b.name, b.shape_idx, b.side), map_get(chosen, b.name), counts);
}

void PackContext::occ_pull(const FloorplanBlock& b) {
    occ->remove(b.x, b.y, b.w, b.h, b.fanout_reach, b.fanout_inset,
                engine.reservation_mask(b.name, b.shape_idx, b.side), map_get(chosen, b.name), counts);
}

std::optional<Box4> PackContext::selected_hull(const std::string& name, int shape_index) const {
    if (shape_index) {
        const auto m = engine.in.compose.shape_metrics.find({name, shape_index});
        return m == engine.in.compose.shape_metrics.end() ? std::nullopt : pad_union_hull(m->second.pad_union);
    }
    const auto m = engine.in.compose.metrics.find(name);
    return m == engine.in.compose.metrics.end() ? std::nullopt : pad_union_hull(m->second.pad_union);
}

void PackContext::near_domain(const FloorplanBlock& b, int shape_index,
                              std::tuple<double, double, double, double>& window) {
    const auto key = std::make_pair(b.name, shape_index);
    auto found = near_domains.find(key);
    if (found == near_domains.end()) {
        const auto infinity = std::numeric_limits<double>::infinity();
        auto win = std::make_tuple(-infinity, infinity, -infinity, infinity);
        for (const auto& term : engine.in.compose.index.hard) {
            if (term.kind != "near_max" || !term.bound) continue;
            const auto other = term.subject == b.name ? term.target()
                                                      : (term.target() == b.name ? term.subject : std::string{});
            if (other.empty()) continue;
            const auto hull = selected_hull(b.name, shape_index);
            if (!hull) continue;
            std::optional<Box4> target;
            for (const auto& jack : engine.plan.som.js) {
                if (jack.ref.empty() || other != engine.module_sheet(jack.ref)) continue;
                target = Box4{engine.plan.som_x + jack.x - jack.w / 2, engine.plan.som_y + jack.y - jack.h / 2,
                              engine.plan.som_x + jack.x + jack.w / 2, engine.plan.som_y + jack.y + jack.h / 2};
                break;
            }
            if (!target) {
                for (const auto& edge : engine.plan.edge_blocks) {
                    if (edge.name == other) {
                        if (const auto local = selected_hull(edge.name, edge.shape_idx))
                            target = Box4{edge.x + local->x0, edge.y + local->y0,
                                          edge.x + local->x1, edge.y + local->y1};
                        break;
                    }
                }
            }
            if (target) {
                const auto domain = near_translation_domain(*hull, *target, *term.bound, lattice_step);
                std::get<0>(win) = std::max(std::get<0>(win), domain.x0);
                std::get<1>(win) = std::min(std::get<1>(win), domain.x1);
                std::get<2>(win) = std::max(std::get<2>(win), domain.y0);
                std::get<3>(win) = std::min(std::get<3>(win), domain.y1);
            }
        }
        found = near_domains.emplace(key, win).first;
    }
    const auto& domain = found->second;
    std::get<0>(window) = std::max(std::get<0>(window), std::get<0>(domain));
    std::get<1>(window) = std::min(std::get<1>(window), std::get<1>(domain));
    std::get<2>(window) = std::max(std::get<2>(window), std::get<2>(domain));
    std::get<3>(window) = std::min(std::get<3>(window), std::get<3>(domain));
}

bool PackContext::has_stitch_monolith(const std::vector<Comp>& comps) const {
    if (!engine.in.project.daughter_mode || engine.daughter_stitch_windows.empty()) return false;
    const double stitch_monolith_diam = 2.0 * layout::constants::daughter_stitch_half_width.value;
    for (const auto& c : comps)
        if ((c.mask & occ_top) != 0 && std::min(c.w, c.h) >= stitch_monolith_diam) return true;
    return false;
}

std::optional<Pose> PackContext::place_near_block(const FloorplanBlock& b, int shape_index, FloorplanPoint a,
                                                  double w, double h, Halo reach, Halo inset, int mask,
                                                  const std::vector<Comp>& comps,
                                                  const FloorplanBlock* evicted) {
    std::tuple<double, double, double, double> win{-bw, 2 * bw, -bh, 2 * bh};
    if (evicted)
        win = evict_window(evicted->x, evicted->y, evicted->w, evicted->h,
                           evicted->fanout_reach, evicted->fanout_inset,
                           map_get(chosen, evicted->name), w, h, reach, inset, comps, clear);
    near_domain(b, shape_index, win);
    StitchWindowGuard guard(*occ, engine.daughter_stitch_windows, engine.plan.som_x,
                            engine.plan.som_y, counts, has_stitch_monolith(comps));
    return occ->place_near(a.first, a.second, w, h, reach, inset, mask, comps,
                           std::get<0>(win), std::get<1>(win), std::get<2>(win), std::get<3>(win), counts);
}

std::vector<std::size_t> PackContext::shape_trial_order(const std::vector<Shape>& variants) const {
    std::vector<std::size_t> ord;
    if ((engine.in.compact_search && engine.in.experiment && engine.in.experiment->shape_area_first) ||
        (engine.in.project.daughter_mode && daughter_area_first)) {
        std::vector<double> areas;
        areas.reserve(variants.size());
        for (const auto& shape : variants) areas.push_back(block_area(shape.w, shape.h, counts));
        return shape_area_trial_order(areas);
    }
    for (std::size_t i = 0; i < variants.size(); ++i) ord.push_back(i);
    return ord;
}

bool PackContext::seat_block(FloorplanBlock& b, FloorplanPoint a, const FloorplanBlock* evicted) {
    const auto variants = shapes.find(b.name);
    if (variants == shapes.end()) {
        const auto& cc = map_get(co, {b.name, 0});
        const auto p = place_near_block(b, 0, a, b.w, b.h, b.fanout_reach, b.fanout_inset,
                                        engine.reservation_mask(b.name, 0, "top"), cc, evicted);
        if (!p) return false;
        b.shape_idx = 0;
        b.side = "top";
        chosen[b.name] = cc;
        apply_pose(b, *p);
        return true;
    }
    bool monolith = false;
    const auto cands = build_shape_candidates(*this, b, variants->second, a, evicted, monolith);
    auto hits = [&]() {
        StitchWindowGuard guard(*occ, engine.daughter_stitch_windows,
                                engine.plan.som_x, engine.plan.som_y, counts, monolith);
        return (engine.in.compact_search || engine.in.project.daughter_mode)
            ? seat_shape_candidates_on_current_board(*occ, a.first, a.second, cands, bw, bh, clear, counts)
            : seat_shape_sides_on_current_board(*occ, a.first, a.second, cands, bw, bh, clear, counts);
    }();
    if (hits.empty()) return false;
    std::sort(hits.begin(), hits.end(),
              [](const auto& x, const auto& y) { return std::tie(x.dist_key, x.index) < std::tie(y.dist_key, y.index); });
    auto best = hits.front();
    if (hits.size() == 1) {
        engine.side_offers[b.name] = {best.side, best.side, best.index, std::nullopt, std::nullopt};
    } else {
        std::vector<const FloorplanBlock*> partial;
        partial.reserve(engine.plan.edge_blocks.size() + placed.size() + 1);
        for (const auto& e : engine.plan.edge_blocks) partial.push_back(&e);
        partial.insert(partial.end(), placed.begin(), placed.end());
        partial.push_back(&b);
        auto evaluate = [&](const SeatShapeHit& h, bool score) {
            const auto saved = b;
            apply_pose(b, {h.x, h.y, h.w, h.h});
            b.shape_idx = h.index;
            b.side = h.side;
            std::optional<double> value;
            try { value = engine.evaluate_estimate(partial, b.name, score); } catch (...) { b = saved; throw; }
            b = saved;
            return value;
        };
        select_best_from_multiple_hits(*this, b, variants->second, hits, evaluate, best);
    }
    apply_pose(b, {best.x, best.y, best.w, best.h});
    b.shape_idx = best.index;
    b.side = best.side;
    b.fanout_reach = best.reach;
    b.fanout_inset = best.inset;
    b.area = block_area(b.w, b.h, counts);
    chosen[b.name] = best.comps;
    return true;
}

}
