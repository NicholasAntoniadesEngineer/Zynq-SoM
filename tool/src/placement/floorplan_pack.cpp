#include "floorplan_pack_internal.hpp"

namespace schgen::floorplan_detail {
namespace {

void expand_shape_replay_frontier(
    const Engine::ShapeChoiceTrace& trace,
    const std::map<std::string, int>& restrictions,
    std::size_t budget, std::size_t executed,
    std::set<std::map<std::string, int>>& seen,
    std::deque<std::map<std::string, int>>& pending,
    bool& truncated) {
    std::size_t alternatives = 0;
    for (const auto& decision : trace) alternatives = std::max(alternatives, decision.second.size());
    for (std::size_t i = 1; i < alternatives; ++i) {
        auto prefix = restrictions;
        for (const auto& [sheet, indices] : trace) {
            if (i < indices.size()) {
                auto child = prefix;
                child[sheet] = indices[i];
                if (!seen.count(child)) {
                    if (pending.size() >= budget - executed) truncated = true;
                    else { seen.insert(child); pending.push_back(std::move(child)); }
                }
            }
            prefix[sheet] = indices.front();
        }
    }
}

bool attempt_daughter_recovery(Engine& eng, bool compact,
                               const FloorplanPlan& start_plan,
                               const std::map<std::string, SideOffer>& start_offers) {
    if (!eng.in.project.daughter_mode) return false;
    const double bw = start_plan.board_w, bh = start_plan.board_h;
    struct AnchorTriple {
        FloorplanPoint a0;
        std::optional<FloorplanPoint> a1;
        std::optional<FloorplanPoint> a2;
    };
    const std::vector<AnchorTriple> anchor_triples{
        {{bw, bh / 2.0}, FloorplanPoint{0.0, bh / 2.0}, FloorplanPoint{bw / 2.0, 0.0}},
        {{bw, bh / 2.0}, FloorplanPoint{0.0, bh / 2.0}, FloorplanPoint{bw / 2.0, bh}},
        {{bw, bh / 2.0}, std::nullopt, std::nullopt},
        {{0.0, bh / 2.0}, FloorplanPoint{bw, bh / 2.0}, FloorplanPoint{bw / 2.0, bh}},
        {{0.0, bh / 2.0}, std::nullopt, std::nullopt},
        {{bw, 0.0}, FloorplanPoint{0.0, bh}, FloorplanPoint{0.0, 0.0}},
        {{bw, 0.0}, FloorplanPoint{0.0, bh}, FloorplanPoint{bw / 2.0, bh}},
        {{bw, 0.0}, FloorplanPoint{0.0, bh}, FloorplanPoint{bw, bh}},
        {{bw, 0.0}, FloorplanPoint{0.0, bh / 2.0}, FloorplanPoint{0.0, 0.0}},
        {{bw, 0.0}, FloorplanPoint{0.0, bh / 2.0}, FloorplanPoint{bw, bh}},
        {{bw, 0.0}, FloorplanPoint{0.0, 0.0}, FloorplanPoint{bw, bh}},
        {{bw, 0.0}, FloorplanPoint{0.0, 0.0}, FloorplanPoint{0.0, bh}},
        {{0.0, 0.0}, FloorplanPoint{bw, bh}, FloorplanPoint{0.0, bh}},
        {{0.0, 0.0}, FloorplanPoint{bw, 0.0}, FloorplanPoint{0.0, bh}},
        {{0.0, bh}, FloorplanPoint{bw, 0.0}, FloorplanPoint{bw, bh}},
        {{bw, bh}, FloorplanPoint{0.0, 0.0}, FloorplanPoint{bw, 0.0}}};
    std::vector<const FloorplanBlock*> interior;
    for (const auto* b : eng.blocks()) if (b->kind == "interior") interior.push_back(b);
    std::stable_sort(interior.begin(), interior.end(), [&](const auto* a, const auto* b) {
        const auto awh = eng.zbox.at(a->name), bwh = eng.zbox.at(b->name);
        return awh.first * awh.second > bwh.first * bwh.second;
    });
    for (const int edge_align : {0, -1, 1}) {
        for (const bool min_area : {true, false}) {
            for (const auto* b : interior) {
                for (const auto& triple : anchor_triples) {
                    auto accounting = std::move(eng.plan.accounting);
                    eng.plan = start_plan;
                    eng.plan.accounting = std::move(accounting);
                    eng.side_offers = start_offers;
                    if (eng.attempt_pack_impl(compact, nullptr, b->name, nullptr, 0, nullptr, true, true,
                                              triple.a0, triple.a1, triple.a2, min_area, edge_align))
                        return true;
                }
            }
        }
    }
    return false;
}

template<class RestoreFn>
bool run_experiment_continuations(Engine& eng, bool compact, bool& selected_pose,
                                  const RestoreFn& restore) {
    const auto continuations = eng.in.experiment->reseat_pose_limits
        ? eng.in.experiment->reseat_pose_limits->continuations : 0;
    const bool reuse = eng.in.experiment->reseat_pose_limits &&
                       eng.in.experiment->reseat_pose_limits->reuse_continuation;
    const Engine::ContinuationKey key{eng.plan.board_w, eng.plan.board_h, eng.plan.punch_free,
                                      compact, eng.compact_order};
    const std::size_t preferred = reuse && eng.continuation_hint && eng.continuation_hint->first == key &&
        eng.continuation_hint->second <= continuations ? eng.continuation_hint->second : 0;
    std::optional<std::size_t> exhausted;
    for (std::size_t replay = 0; selected_pose && replay < continuations; ++replay) {
        const auto branch = preferred > 1 ? (replay == 0 ? preferred : (replay < preferred ? replay : replay + 1))
                                          : replay + 1;
        if (exhausted && branch >= *exhausted) break;
        restore();
        if (preferred > 1 && replay == 0) eng.fallback("interior_reseat_pose_hint");
        eng.fallback("interior_reseat_pose_resume");
        if (eng.attempt_pack_impl(compact, nullptr, {}, nullptr, branch, &selected_pose)) {
            if (reuse) eng.continuation_hint = std::make_pair(key, branch);
            return true;
        }
        if (!selected_pose) exhausted = branch;
    }
    return false;
}

bool attempt_experiment_pack(Engine& eng, bool compact) {
    validate_floorplan_experiment(*eng.in.experiment);
    const int saved_order = eng.compact_order;
    const bool recovery = eng.in.compact_search && eng.in.experiment->failed_first_retry;
    const bool transactional = recovery || eng.in.experiment->reseat_pose_limits.has_value() ||
                               eng.in.experiment->joint_separation_states.has_value();
    const auto start = transactional ? std::optional{eng.plan} : std::nullopt;
    const auto offers = transactional ? std::optional{eng.side_offers} : std::nullopt;
    const auto restore = [&] {
        auto accounting = std::move(eng.plan.accounting);
        eng.plan = *start;
        eng.plan.accounting = std::move(accounting);
        eng.side_offers = *offers;
    };
    eng.compact_order = *eng.in.experiment->interior_order;
    try {
        std::string failed;
        bool selected_pose = false;
        bool order_independent_failure = false;
        bool ok = eng.attempt_pack_impl(compact, &order_independent_failure, {},
                                        recovery ? &failed : nullptr, 0, &selected_pose);
        if (!ok) ok = run_experiment_continuations(eng, compact, selected_pose, restore);
        if (!ok && recovery && !failed.empty()) {
            restore();
            eng.fallback("interior_failed_first_retry");
            ok = eng.attempt_pack_impl(compact, nullptr, failed);
            if (ok) eng.plan.composition.push_back("failure-directed order: " + failed + " first");
        }
        if (!ok && !order_independent_failure && eng.in.experiment->reseat_pose_limits &&
            eng.in.experiment->reseat_pose_limits->victim_shapes) {
            restore();
            eng.fallback("interior_reseat_shape_retry");
            ok = eng.attempt_pack_impl(compact, nullptr, {}, nullptr, 0, nullptr, true, true);
            if (!ok && recovery && !failed.empty()) {
                restore();
                eng.fallback("interior_failed_first_retry");
                eng.fallback("interior_reseat_shape_retry");
                ok = eng.attempt_pack_impl(compact, nullptr, failed, nullptr, 0, nullptr, true, true);
                if (ok) eng.plan.composition.push_back("failure-directed shape recovery: " + failed + " first");
            }
        }
        if (!ok && transactional) restore();
        eng.compact_order = saved_order;
        return ok;
    } catch (...) {
        if (transactional) restore();
        eng.compact_order = saved_order;
        throw;
    }
}

bool attempt_compact_portfolio(Engine& eng, bool compact) {
    if (!eng.in.compact_search) {
        if (!eng.in.project.daughter_mode) return eng.attempt_pack_impl(compact);
        const auto start = eng.plan;
        const auto offers = eng.side_offers;
        if (eng.attempt_pack_impl(compact)) return true;
        if (attempt_daughter_recovery(eng, compact, start, offers)) return true;
        auto accounting = std::move(eng.plan.accounting);
        eng.plan = start;
        eng.plan.accounting = std::move(accounting);
        eng.side_offers = offers;
        return false;
    }
    const auto start = eng.plan;
    const auto offers = eng.side_offers;
    const bool constraint_first = eng.in.experiment && eng.in.experiment->compact_constraint_first;
    for (int order : {3, 0, 1, 2}) {
        if (order == 3 && !constraint_first) continue;
        auto accounting = std::move(eng.plan.accounting);
        eng.plan = start;
        eng.plan.accounting = std::move(accounting);
        eng.side_offers = offers;
        eng.compact_order = order;
        try {
            bool order_independent_failure = false;
            if (eng.attempt_pack_impl(compact, &order_independent_failure)) {
                eng.compact_order = 0;
                return true;
            }
            if (order_independent_failure) break;
        } catch (...) {
            eng.compact_order = 0;
            auto failed_accounting = std::move(eng.plan.accounting);
            eng.plan = start;
            eng.plan.accounting = std::move(failed_accounting);
            eng.side_offers = offers;
            throw;
        }
    }
    eng.compact_order = 0;
    if (attempt_daughter_recovery(eng, compact, start, offers)) return true;
    auto accounting = std::move(eng.plan.accounting);
    eng.plan = start;
    eng.plan.accounting = std::move(accounting);
    eng.side_offers = offers;
    return false;
}

void assign_zone_anchor(const Engine& eng, const FloorplanBlock& b, PackAnchorIn& a) {
    const auto eb = std::find_if(eng.plan.edge_blocks.begin(), eng.plan.edge_blocks.end(),
                                 [&](const auto& e) { return b.zone == "@" + e.name; });
    if (eb != eng.plan.edge_blocks.end()) {
        a.zone_is_at_edge = true;
        a.zone_ax = eb->cx();
        a.zone_ay = eb->cy();
        a.eb_x = eb->x;
        a.eb_y = eb->y;
        a.eb_w = eb->w;
        a.eb_h = eb->h;
        a.eb_cx = eb->cx();
        a.eb_cy = eb->cy();
        a.edge = pack_detail::edge_char(eb->edge);
        return;
    }
    const char z = b.zone == "N" || b.zone == "E" || b.zone == "S" || b.zone == "W" ? b.zone.front() : 'E';
    std::tie(a.zone_ax, a.zone_ay) = zone_anchor(z, eng.plan.som_x, eng.plan.som_y, eng.plan.som.w,
                                                 eng.plan.som.h, eng.plan.board_w, eng.plan.board_h);
    for (const auto& jack : eng.plan.som.js) {
        if (!jack.ref.empty() && b.zone == "@" + eng.module_sheet(jack.ref)) {
            a.zone_ax = eng.plan.som_x + jack.x;
            a.zone_ay = eng.plan.som_y + jack.y;
            break;
        }
    }
}

}

PackAnchorIn Engine::anchor_row(const FloorplanBlock& b,
                                const std::map<std::string, FloorplanPoint>& centers) const {
    PackAnchorIn a;
    for (const auto& [name, face] : in.project.module_face_anchors)
        if (name == b.name && (offset.first || offset.second)) {
            a.face_override = true;
            a.face = pack_detail::edge_char(face);
            break;
        }
    a.som_x = plan.som_x;
    a.som_y = plan.som_y;
    a.som_w = plan.som.w;
    a.som_h = plan.som.h;
    a.som_halo = som_halo;
    a.block_w = b.w;
    a.block_h = b.h;
    assign_zone_anchor(*this, b, a);
    if (b.pull) {
        a.exclusive = b.pull->exclusive;
        a.inboard = b.pull->face == "inboard";
        a.pull_weight = b.pull->weight;
        const auto pt = centers.find(b.pull->to);
        if (!a.exclusive && pt != centers.end()) {
            a.has_soft_pull = true;
            a.pull_x = pt->second.first;
            a.pull_y = pt->second.second;
        }
    }
    a.zone_w = anchor_zone_weight;
    a.som_w_scale = anchor_som_weight;
    a.som_pull = pack_detail::map_get(som_pull, b.name);
    a.aff_pow = anchor_affinity_power;
    a.som_cx = plan.som_x + plan.som.w / 2;
    a.som_cy = plan.som_y + plan.som.h / 2;
    for (const auto& [name, weight] : pack_detail::map_get(affinity, b.name)) {
        const auto pt = centers.find(name);
        if (pt != centers.end()) a.affinity.emplace_back(pt->second.first, pt->second.second, weight);
    }
    return a;
}

bool Engine::attempt_shape_replays(bool compact) {
    const auto entry = plan;
    const auto offers = side_offers;
    const auto restrictions = shape_replay_choices;
    const auto restore = [&] {
        auto accounting = std::move(plan.accounting);
        plan = entry;
        plan.accounting = std::move(accounting);
        side_offers = offers;
    };
    using Choices = std::map<std::string, int>;
    std::deque<Choices> pending;
    std::set<Choices> seen{restrictions};
    const auto budget = in.experiment->shape_choice_replays;
    const ContinuationKey key{plan.board_w, plan.board_h, plan.punch_free, compact, *in.experiment->interior_order};
    std::size_t executed = 0;
    bool truncated = false;
    ShapeChoiceTrace trace;
    shape_replay_trace = &trace;
    const auto cleanup = [&] {
        shape_replay_trace = nullptr;
        shape_replay_trace_started = false;
        shape_replay_choices = restrictions;
    };
    try {
        for (;;) {
            trace.clear();
            shape_replay_trace_started = false;
            if (attempt_pack(compact)) {
                if (executed) shape_replay_hint = std::make_pair(key, shape_replay_choices);
                cleanup();
                return true;
            }
            expand_shape_replay_frontier(trace, shape_replay_choices, budget, executed, seen, pending, truncated);
            if (executed == budget || pending.empty()) break;
            if (shape_replay_hint && shape_replay_hint->first == key) {
                const auto preferred = std::find(pending.begin(), pending.end(), shape_replay_hint->second);
                if (preferred != pending.end() && preferred != pending.begin()) {
                    std::rotate(pending.begin(), preferred, preferred + 1);
                    fallback("interior_shape_choice_hint");
                }
            }
            restore();
            shape_replay_choices = std::move(pending.front());
            pending.pop_front();
            ++executed;
            fallback("interior_shape_choice_replay");
        }
        if (truncated || !pending.empty()) fallback("interior_shape_choice_budget");
        restore();
        cleanup();
        return false;
    } catch (...) {
        restore();
        cleanup();
        throw;
    }
}

bool Engine::attempt_pack(bool compact) {
    if (in.experiment && in.experiment->shape_choice_replays && !shape_replay_trace) {
        validate_floorplan_experiment(*in.experiment);
        return attempt_shape_replays(compact);
    }
    return run_floorplan_experiment_attempt(
        in.experiment.get(), plan.punch_free,
        [&] {
            if (in.experiment && in.experiment->interior_order)
                return attempt_experiment_pack(*this, compact);
            return attempt_compact_portfolio(*this, compact);
        },
        [&](bool packed) {
            return FloorplanAttemptObservation{plan.board_w, plan.board_h, packed, plan.punch_free, std::nullopt};
        });
}

bool Engine::attempt_pack_impl(bool compact, bool* order_independent_failure,
                               const std::string& promote, std::string* failed_subject,
                               std::size_t first_pose_skip, bool* selected_pose,
                               bool victim_shapes, bool incoming_shapes,
                               std::optional<FloorplanPoint> first_anchor,
                               std::optional<FloorplanPoint> second_anchor,
                               std::optional<FloorplanPoint> third_anchor,
                               bool daughter_area_first, int daughter_edge_align) {
    if (in.experiment)
        for (const auto& [sheet, tag] : in.experiment->offered_shape_tags)
            if (std::none_of(plan.interior_blocks.begin(), plan.interior_blocks.end(),
                             [name = sheet](const auto& block) { return block.name == name; }))
                throw FloorplanError("offered shape selection requires an interior block: " + sheet);
    const bool trace_choices = shape_replay_trace && !shape_replay_trace_started;
    if (shape_replay_trace) shape_replay_trace_started = true;
    if (selected_pose) *selected_pose = false;
    if (order_independent_failure) *order_independent_failure = true;
    plan.spilled.clear();
    const int policy = plan.punch_free ? 1 : 0;
    pack_detail::PackContext ctx{*this, compact, first_pose_skip, selected_pose, victim_shapes, incoming_shapes,
                                daughter_area_first, daughter_edge_align, &plan.accounting.quantization_engagements,
                                plan.board_w, plan.board_h, policy, components[policy], shape_sets[policy],
                                0, 0, {}, {}, {}, 0.0, std::nullopt, {}, {}, {}, {}, {}, {}, trace_choices, {}, {}};
    if (!pack_detail::pack_edge_blocks(ctx, order_independent_failure)) return false;
    pack_detail::init_pack_occupancy(ctx, promote);
    if (!pack_detail::seat_and_refine_interior(ctx, failed_subject, first_anchor, second_anchor, third_anchor))
        return false;
    return pack_detail::legalize_and_verify_pack(ctx);
}

double Engine::refine_screened_incumbent(double incumbent_estimate) {
    if (!std::isfinite(incumbent_estimate) || incumbent_estimate < 0)
        throw FloorplanError("floorplan: invalid screened incumbent estimate");
    auto incumbent = plan;
    auto offers = side_offers;
    auto restore = [&] {
        auto accounting = std::move(plan.accounting);
        plan = std::move(incumbent);
        plan.accounting = std::move(accounting);
        side_offers = std::move(offers);
    };
    try {
        if (attempt_pack(true)) {
            choose_connector_shapes();
            const double refined = estimate();
            if (std::isfinite(refined) && refined >= 0 && refined <= incumbent_estimate) return refined;
        }
    } catch (...) {
        restore();
        throw;
    }
    restore();
    fallback("screened_incumbent_retained");
    return estimate();
}

void Engine::choose_connector_shapes() {
    std::vector<std::string> names;
    for (const auto& b : plan.edge_blocks) names.push_back(b.name);
    std::sort(names.begin(), names.end());
    for (const auto& name : names) {
        const auto shapes = in.geometry.shapes.find(name);
        if (shapes == in.geometry.shapes.end() || shapes->second.size() < 2) continue;
        auto& b = *std::find_if(plan.edge_blocks.begin(), plan.edge_blocks.end(),
                                [&](const auto& x) { return x.name == name; });
        const double base = estimate();
        auto incumbent = plan;
        auto offers = side_offers;
        const auto restore_incumbent = [&] {
            auto accounting = std::move(plan.accounting);
            plan = std::move(incumbent);
            plan.accounting = std::move(accounting);
            side_offers = std::move(offers);
        };
        try {
            std::tie(b.fanout_reach, b.fanout_inset) = fanout(shapes->second[1]);
            b.shape_idx = 1;
            if (attempt_pack(true) && estimate() < base - 1e-6) continue;
        } catch (...) {
            restore_incumbent();
            throw;
        }
        restore_incumbent();
    }
}

}
