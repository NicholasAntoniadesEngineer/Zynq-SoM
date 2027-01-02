#include "floorplan_pack_internal.hpp"
#include "schgen/perf_config.hpp"

namespace schgen::floorplan_detail {
namespace {

constexpr NamedConstant daughter_anchor_half{
    "daughter_anchor_half", 0.5, "ratio", "policy",
    "half-span factor positioning inboard daughter face anchors inside board bounds"};
constexpr NamedConstant daughter_center_x_frac{
    "daughter_center_x_frac", 0.5, "ratio", "policy",
    "horizontal board-center fraction for affinity-driven daughter layout trial"};
constexpr NamedConstant daughter_center_y_frac{
    "daughter_center_y_frac", 0.5, "ratio", "policy",
    "vertical board-center fraction for affinity-driven daughter layout trial"};
constexpr NamedConstant daughter_anchor_quarter{
    "daughter_anchor_quarter", 0.25, "ratio", "policy",
    "quarter-span factor diversifying daughter face anchors across board quadrants"};
constexpr NamedConstant daughter_anchor_three_quarter{
    "daughter_anchor_three_quarter", 0.75, "ratio", "policy",
    "three-quarter-span factor diversifying daughter face anchors across board quadrants"};
constexpr NamedConstant daughter_fail_first_retries{
    "daughter_fail_first_retries", 2, "retries", "policy",
    "maximum conflict-driven post-BGA fail-first promotion retries per daughter packing trial"};
constexpr NamedConstant daughter_zero_conflict_eps{
    "daughter_zero_conflict_eps", 1e-6, "mm2", "policy",
    "conflict area threshold below which a daughter packing trial is treated as zero-conflict for early completion"};
constexpr NamedConstant daughter_bay_shift_frac{
    "daughter_bay_shift_frac", 0.08, "ratio", "policy",
    "horizontal board-span offset diversifying bay-centered daughter array anchors"};
constexpr NamedConstant daughter_bay_y_shift_frac{
    "daughter_bay_y_shift_frac", 0.08, "ratio", "policy",
    "vertical board-span offset diversifying bay-centered daughter array anchors"};
constexpr NamedConstant daughter_bay_edge_bias{
    "daughter_bay_edge_bias", 0.35, "ratio", "policy",
    "fraction placing secondary anchor inboard along bay side during bay-centered packing"};
[[maybe_unused]] constexpr std::array floorplan_pack_local_registry{
    daughter_anchor_half, daughter_center_x_frac, daughter_center_y_frac,
    daughter_anchor_quarter, daughter_anchor_three_quarter,
    daughter_fail_first_retries, daughter_zero_conflict_eps,
    daughter_bay_shift_frac, daughter_bay_y_shift_frac, daughter_bay_edge_bias};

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

struct DaughterTrial {
    int edge_align = 0;
    int order_mode = 0;
    bool min_area = false;
    bool balance_faces = false;
    std::string promote;
    FloorplanPoint a0{};
    std::optional<FloorplanPoint> a1;
    std::optional<FloorplanPoint> a2;
    std::optional<FloorplanPoint> fill;
};

struct AnchorTriple {
    FloorplanPoint a0;
    std::optional<FloorplanPoint> a1;
    std::optional<FloorplanPoint> a2;
};

void append_balanced_daughter_trials(std::vector<DaughterTrial>& trials,
                                     const std::vector<int>& edge_aligns,
                                     const std::vector<const FloorplanBlock*>& interior,
                                     const std::vector<AnchorTriple>& anchor_triples,
                                     double bw, double bh) {
    if (interior.empty()) return;
    const std::array<FloorplanPoint, 4> corners{{{bw, 0.0}, {bw, bh}, {0.0, 0.0}, {0.0, bh}}};
    for (const int edge_align : edge_aligns) {
        for (std::size_t i = 0; i < anchor_triples.size(); ++i) {
            const auto& triple = anchor_triples[i];
            trials.push_back({edge_align, 4, true, true, interior.front()->name,
                              triple.a0, triple.a1, triple.a2, corners[i % corners.size()]});
        }
        for (std::size_t i = 0; i < anchor_triples.size(); ++i) {
            const auto& triple = anchor_triples[i];
            trials.push_back({edge_align, 4, true, true, interior.front()->name,
                              triple.a0, triple.a1, triple.a2, corners[(i + 2) % corners.size()]});
        }
        for (std::size_t i = 0; i < anchor_triples.size(); ++i) {
            const auto& triple = anchor_triples[i];
            trials.push_back({edge_align, 1, true, true, interior.front()->name,
                              triple.a0, triple.a1, triple.a2, corners[(i + 1) % corners.size()]});
        }
    }
}

struct TrialOutcome {
    FloorplanAccounting accounting;
    std::set<std::string> rejected_subjects;
    std::map<std::string, std::size_t> rejection_reasons;
    std::optional<FloorplanPlan> plan;
    std::map<std::string, SideOffer> offers;
    double conflict = std::numeric_limits<double>::infinity();
    double array_orient_score = std::numeric_limits<double>::infinity();
    std::size_t array_crossings = std::numeric_limits<std::size_t>::max();
    double est = std::numeric_limits<double>::infinity();
};

std::vector<AnchorTriple> build_daughter_anchor_triples(double bw, double bh) {
    const double h = daughter_anchor_half.value;
    const double q = daughter_anchor_quarter.value;
    const double t = daughter_anchor_three_quarter.value;
    return {
        {{0.0, 0.0}, FloorplanPoint{bw * h, bh * h}, FloorplanPoint{0.0, bh}},
        {{0.0, bh}, FloorplanPoint{bw * h, bh * h}, FloorplanPoint{0.0, 0.0}},
        {{0.0, 0.0}, FloorplanPoint{0.0, bh}, FloorplanPoint{bw * h, bh * h}},
        {{0.0, bh}, FloorplanPoint{0.0, 0.0}, FloorplanPoint{bw * h, bh * h}},
        {{0.0, 0.0}, FloorplanPoint{bw * t, bh * t}, FloorplanPoint{0.0, bh}},
        {{0.0, bh}, FloorplanPoint{bw * t, bh * q}, FloorplanPoint{0.0, 0.0}},
        {{0.0, bh * h}, FloorplanPoint{bw * h, bh * h}, FloorplanPoint{0.0, bh}},
        {{0.0, bh * h}, FloorplanPoint{bw * h, bh * h}, FloorplanPoint{0.0, 0.0}},
        {{0.0, 0.0}, FloorplanPoint{bw * h, bh}, FloorplanPoint{bw * t, bh * h}},
        {{0.0, bh}, FloorplanPoint{bw * h, 0.0}, FloorplanPoint{bw * t, bh * h}},
        {{0.0, 0.0}, FloorplanPoint{bw * t, bh * q}, FloorplanPoint{0.0, bh}},
        {{0.0, bh}, FloorplanPoint{bw * t, bh * t}, FloorplanPoint{0.0, 0.0}},
        {{0.0, 0.0}, FloorplanPoint{bw * q, bh}, FloorplanPoint{bw * h, bh * h}},
        {{0.0, bh}, FloorplanPoint{bw * q, 0.0}, FloorplanPoint{bw * h, bh * h}},
        {{0.0, bh * h}, FloorplanPoint{0.0, 0.0}, FloorplanPoint{bw * h, bh * h}},
        {{0.0, bh * h}, FloorplanPoint{0.0, bh}, FloorplanPoint{bw * h, bh * h}},
        {{0.0, bh * q}, FloorplanPoint{0.0, bh}, FloorplanPoint{bw * h, bh * h}},
        {{0.0, bh * t}, FloorplanPoint{0.0, 0.0}, FloorplanPoint{bw * h, bh * h}},
        {{0.0, bh * q}, FloorplanPoint{bw * h, bh * h}, FloorplanPoint{0.0, bh}},
        {{0.0, bh * t}, FloorplanPoint{bw * h, bh * h}, FloorplanPoint{0.0, 0.0}},
        {{bw, 0.0}, FloorplanPoint{0.0, bh}, FloorplanPoint{0.0, 0.0}},
        {{bw, bh}, FloorplanPoint{0.0, 0.0}, FloorplanPoint{0.0, bh}},
        {{0.0, bh * h}, FloorplanPoint{bw * t, bh * q}, FloorplanPoint{0.0, 0.0}},
        {{0.0, bh * h}, FloorplanPoint{bw * t, bh * t}, FloorplanPoint{0.0, bh}}};
}

std::vector<AnchorTriple> build_bay_triples_for_phase(
    const Engine& eng, const std::string& lead, double bw, double bh, std::size_t bay_phase) {
    const auto bay = pack_detail::daughter_receptacle_bay_center(eng);
    const auto centroid = pack_detail::daughter_receptacle_centroid(eng, lead);
    if (!bay && !centroid) return {};
    const FloorplanPoint bc = bay ? *bay : *centroid;
    const FloorplanPoint cc = centroid ? *centroid : bc;
    const double h = daughter_anchor_half.value;
    const double q = daughter_anchor_quarter.value;
    const double t = daughter_anchor_three_quarter.value;
    const double dx = bw * daughter_bay_shift_frac.value;
    const double dy = bh * daughter_bay_y_shift_frac.value;
    const double eb = daughter_bay_edge_bias.value;
    FloorplanPoint primary = bc;
    if (bay_phase == 0) primary = {bc.first, bc.second};
    else if (bay_phase == 1) primary = {std::max(0.0, bc.first - dx), bc.second};
    else if (bay_phase == 2) primary = cc;
    else if (bay_phase == 3) primary = {bc.first, std::min(bh, bc.second + dy)};
    return {
        {primary, FloorplanPoint{0.0, bh * h}, FloorplanPoint{0.0, 0.0}},
        {primary, FloorplanPoint{0.0, bh * h}, FloorplanPoint{0.0, bh}},
        {primary, FloorplanPoint{bw * eb, bh * q}, FloorplanPoint{0.0, bh}},
        {primary, FloorplanPoint{bw * eb, bh * t}, FloorplanPoint{0.0, 0.0}}};
}

void append_daughter_bay_trials(std::vector<DaughterTrial>& trials,
                                const Engine& eng,
                                const std::vector<int>& edge_aligns,
                                const std::vector<const FloorplanBlock*>& interior,
                                double bw, double bh, std::size_t bay_phase) {
    if (interior.empty()) return;
    const auto bay_triples = build_bay_triples_for_phase(eng, interior.front()->name, bw, bh, bay_phase);
    const std::array<FloorplanPoint, 4> fills{{{0.0, 0.0}, {0.0, bh}, {bw, 0.0}, {bw, bh}}};
    for (const int edge_align : edge_aligns) {
        for (const int order_mode : {4, 1, 2, 0}) {
            for (const auto& fill : fills) {
                for (const auto& triple : bay_triples) {
                    trials.push_back({edge_align, order_mode, true, true, interior.front()->name,
                                      triple.a0, triple.a1, triple.a2, fill});
                }
            }
        }
    }
}

std::pair<std::vector<DaughterTrial>, std::size_t> build_daughter_trials(
    Engine& eng, const FloorplanPlan& start_plan) {
    const auto anchor_triples = build_daughter_anchor_triples(start_plan.board_w, start_plan.board_h);
    std::vector<const FloorplanBlock*> interior;
    for (const auto* b : eng.blocks()) if (b->kind == "interior") interior.push_back(b);
    std::stable_sort(interior.begin(), interior.end(), [&](const auto* a, const auto* b) {
        const auto awh = eng.zbox.at(a->name), bwh = eng.zbox.at(b->name);
        return awh.first * awh.second > bwh.first * bwh.second;
    });
    const std::vector<int> edge_aligns =
        start_plan.edge_blocks.empty() ? std::vector<int>{0} : std::vector<int>{0, -1, 1};
    std::vector<DaughterTrial> trials;
    const double bw = start_plan.board_w, bh = start_plan.board_h;
    const std::array<FloorplanPoint, 4> corners{{{bw, bh}, {bw, 0.0}, {0.0, bh}, {0.0, 0.0}}};
    if (pack_detail::daughter_bay_seed(eng)) {
        const std::size_t stride = eng.in.daughter_stride ? eng.in.daughter_stride : std::size_t{1};
        const std::size_t bay_phase = ((eng.in.daughter_seed % stride) - (stride / 2)) % 4;
        append_daughter_bay_trials(trials, eng, edge_aligns, interior, bw, bh, bay_phase);
        const std::size_t bay_count = trials.size();
        append_balanced_daughter_trials(trials, edge_aligns, interior, anchor_triples, bw, bh);
        return {std::move(trials), bay_count};
    }
    append_balanced_daughter_trials(trials, edge_aligns, interior, anchor_triples, bw, bh);
    const std::size_t primary_count = trials.size();
    if (!interior.empty()) {
        for (const int edge_align : edge_aligns) {
            for (std::size_t i = 0; i < anchor_triples.size(); ++i) {
                const auto& triple = anchor_triples[i];
                trials.push_back({edge_align, 4, true, true, interior.front()->name,
                                  triple.a0, triple.a1, triple.a2, corners[i % corners.size()]});
            }
            for (const int order_mode : {2, 0}) {
                for (std::size_t i = 0; i < anchor_triples.size(); ++i) {
                    const auto& triple = anchor_triples[i];
                    trials.push_back({edge_align, order_mode, true, true, interior.front()->name,
                                      triple.a0, triple.a1, triple.a2, corners[i % corners.size()]});
                }
            }
        }
    }
    for (const bool balance : {true, false}) {
        for (const int edge_align : edge_aligns) {
            for (const bool min_area : {true, false}) {
                if (balance && !min_area) continue;
                for (const auto* b : interior) {
                    if (balance && min_area && b == interior.front()) continue;
                    for (const auto& triple : anchor_triples) {
                        trials.push_back({edge_align, balance ? 4 : 0, min_area, balance, b->name,
                                          triple.a0, triple.a1, triple.a2, std::nullopt});
                    }
                }
            }
        }
    }
    return {std::move(trials), primary_count};
}

void merge_trial_outcome(Engine& eng, TrialOutcome& outcome) {
    checked_quantization_merge(eng.plan.accounting.quantization_engagements,
                               outcome.accounting.quantization_engagements);
    eng.plan.accounting.fallback_events.insert(eng.plan.accounting.fallback_events.end(),
        outcome.accounting.fallback_events.begin(), outcome.accounting.fallback_events.end());
    eng.plan.accounting.decisions.insert(eng.plan.accounting.decisions.end(),
        outcome.accounting.decisions.begin(), outcome.accounting.decisions.end());
    eng.rejected_subjects.insert(outcome.rejected_subjects.begin(), outcome.rejected_subjects.end());
    for (const auto& [reason, count] : outcome.rejection_reasons) {
        eng.rejection_reasons[reason] += count;
    }
}

void run_single_daughter_trial(Engine& w, bool compact, const FloorplanPlan& start_plan,
                               const std::map<std::string, SideOffer>& start_offers,
                               const DaughterTrial& t, std::size_t idx,
                               std::atomic<std::size_t>* winner_idx, bool early_on_zero,
                               TrialOutcome& out) {
    if (winner_idx && idx >= winner_idx->load(std::memory_order_acquire)) return;
    std::vector<std::string> promoted;
    bool ok = false;
    w.rejected_subjects.clear();
    w.rejection_reasons.clear();
    FloorplanAccounting acc{};
    for (int attempt = 0; static_cast<double>(attempt) <= daughter_fail_first_retries.value; ++attempt) {
        if (winner_idx && idx >= winner_idx->load(std::memory_order_acquire)) return;
        w.plan = start_plan;
        w.plan.accounting = {};
        w.side_offers = start_offers;
        w.compact_order = t.order_mode;
        std::string failed;
        ok = w.attempt_pack_impl(compact, nullptr, t.promote, &failed, 0, nullptr,
                                 true, true, t.a0, t.a1, t.a2, t.min_area, t.edge_align,
                                 winner_idx, idx, t.balance_faces,
                                 promoted.empty() ? nullptr : &promoted, t.fill);
        w.compact_order = 0;
        checked_quantization_merge(acc.quantization_engagements, w.plan.accounting.quantization_engagements);
        acc.fallback_events.insert(acc.fallback_events.end(),
            w.plan.accounting.fallback_events.begin(), w.plan.accounting.fallback_events.end());
        acc.decisions.insert(acc.decisions.end(),
            w.plan.accounting.decisions.begin(), w.plan.accounting.decisions.end());
        if (ok || failed.empty() || failed == t.promote ||
            std::find(promoted.begin(), promoted.end(), failed) != promoted.end())
            break;
        promoted.insert(promoted.begin(), failed);
    }
    out.accounting = std::move(acc);
    out.rejected_subjects = std::move(w.rejected_subjects);
    out.rejection_reasons = std::move(w.rejection_reasons);
    if (!ok) return;
    out.conflict = pack_detail::daughter_plan_conflict(w);
    out.array_orient_score = pack_detail::daughter_array_total_orient_score(w);
    out.array_crossings = pack_detail::daughter_array_total_crossings(w);
    out.est = w.estimate();
    out.plan = std::move(w.plan);
    out.offers = std::move(w.side_offers);
    if (!winner_idx || (early_on_zero && out.conflict > daughter_zero_conflict_eps.value)) return;
    std::size_t cur = winner_idx->load(std::memory_order_relaxed);
    while (idx < cur && !winner_idx->compare_exchange_weak(
                            cur, idx, std::memory_order_acq_rel, std::memory_order_relaxed)) {
    }
}

bool run_daughter_recovery_parallel(Engine& eng, bool compact,
                                    const FloorplanPlan& start_plan,
                                    const std::map<std::string, SideOffer>& start_offers,
                                    const std::vector<DaughterTrial>& trials,
                                    bool pick_best, std::size_t pick_rank = 0) {
    auto base_accounting = std::move(eng.plan.accounting);
    auto base_rejected = std::move(eng.rejected_subjects);
    auto base_reasons = std::move(eng.rejection_reasons);
    eng.plan.accounting = {};
    eng.rejected_subjects.clear();
    eng.rejection_reasons.clear();
    std::vector<TrialOutcome> outcomes(trials.size());
    std::atomic<std::size_t> winner_idx{trials.size()};
    struct WorkerState {
        Engine* eng = nullptr;
        std::unique_ptr<Engine> owned;
    };
    WorkerState caller{&eng, nullptr};
    const auto restore_base = [&] {
        eng.plan.accounting = std::move(base_accounting);
        eng.rejected_subjects = std::move(base_rejected);
        eng.rejection_reasons = std::move(base_reasons);
    };
    try {
        run_parallel_indexed(
            trials.size(), eng.in.worker_threads, caller,
            [&] {
                auto clone = std::make_unique<Engine>(eng);
                Engine* ptr = clone.get();
                return WorkerState{ptr, std::move(clone)};
            },
            [&](std::size_t idx, WorkerState& ws) {
                run_single_daughter_trial(*ws.eng, compact, start_plan, start_offers,
                                          trials[idx], idx, &winner_idx, pick_best, outcomes[idx]);
            });
    } catch (...) {
        restore_base();
        throw;
    }
    restore_base();
    std::size_t win = trials.size();
    if (pick_best) {
        const bool bay_mode = pack_detail::daughter_bay_seed(eng);
        std::vector<std::size_t> passed;
        for (std::size_t i = 0; i < trials.size(); ++i)
            if (outcomes[i].plan) passed.push_back(i);
        std::sort(passed.begin(), passed.end(), [&](std::size_t a, std::size_t b) {
            if (bay_mode)
                return std::tie(outcomes[a].conflict, outcomes[a].array_orient_score,
                                outcomes[a].array_crossings, outcomes[a].est, a) <
                       std::tie(outcomes[b].conflict, outcomes[b].array_orient_score,
                                outcomes[b].array_crossings, outcomes[b].est, b);
            return std::tie(outcomes[a].conflict, outcomes[a].est, a) <
                   std::tie(outcomes[b].conflict, outcomes[b].est, b);
        });
        if (!passed.empty()) win = passed[pick_rank % passed.size()];
    } else {
        win = winner_idx.load(std::memory_order_acquire);
    }
    const std::size_t merge_end = pick_best ? trials.size() : (win < trials.size() ? win + 1 : trials.size());
    for (std::size_t i = 0; i < merge_end; ++i) merge_trial_outcome(eng, outcomes[i]);
    if (win >= trials.size()) return false;
    auto accounting = std::move(eng.plan.accounting);
    eng.plan = std::move(*outcomes[win].plan);
    eng.plan.accounting = std::move(accounting);
    eng.side_offers = std::move(outcomes[win].offers);
    return true;
}

bool attempt_daughter_recovery(Engine& eng, bool compact,
                               const FloorplanPlan& start_plan,
                               const std::map<std::string, SideOffer>& start_offers) {
    if (!eng.in.project.daughter_mode) return false;
    const auto [all_trials, batch] = build_daughter_trials(eng, start_plan);
    const std::size_t stride = eng.in.daughter_stride ? eng.in.daughter_stride : std::size_t{1};
    const std::size_t phase = eng.in.daughter_seed % stride;
    const bool bay_mode = pack_detail::daughter_bay_seed(eng);
    if (eng.in.worker_threads > 1 && !eng.in.experiment && !eng.shape_replay_trace && all_trials.size() > 1) {
        const std::size_t primary_end = std::min(all_trials.size(), batch);
        std::vector<DaughterTrial> slice;
        if (bay_mode) {
            slice.assign(all_trials.begin(), all_trials.begin() + static_cast<std::ptrdiff_t>(primary_end));
        } else {
            for (std::size_t i = phase; i < primary_end; i += stride) slice.push_back(all_trials[i]);
        }
        if (!slice.empty() && run_daughter_recovery_parallel(eng, compact, start_plan, start_offers, slice, true))
            return true;
        if (primary_end < all_trials.size()) {
            const std::size_t rest_end = stride > 1
                ? std::min(all_trials.size(), primary_end + batch) : all_trials.size();
            std::vector<DaughterTrial> rest;
            for (std::size_t i = primary_end + phase; i < rest_end; i += stride)
                rest.push_back(all_trials[i]);
            if (!rest.empty() && run_daughter_recovery_parallel(eng, compact, start_plan, start_offers, rest, false))
                return true;
        }
        return false;
    }
    for (const auto& t : all_trials) {
        auto accounting = std::move(eng.plan.accounting);
        eng.plan = start_plan;
        eng.plan.accounting = std::move(accounting);
        eng.side_offers = start_offers;
        eng.compact_order = t.order_mode;
        const bool ok = eng.attempt_pack_impl(compact, nullptr, t.promote, nullptr, 0, nullptr, true, true,
                                              t.a0, t.a1, t.a2, t.min_area, t.edge_align,
                                              nullptr, 0, t.balance_faces, nullptr, t.fill);
        eng.compact_order = 0;
        if (ok) return true;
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
        if (eng.in.daughter_seed == 0) {
            eng.compact_order = 4;
            const bool first_ok = eng.attempt_pack_impl(
                compact, nullptr, {}, nullptr, 0, nullptr, false, false,
                std::nullopt, std::nullopt, std::nullopt, true, 0, nullptr, 0, true);
            eng.compact_order = 0;
            if (first_ok && pack_detail::daughter_plan_conflict(eng) == 0.0) return true;
        }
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
    if (!eng.in.project.daughter_mode || eng.in.daughter_seed == 0)
    for (int order : {4, 3, 0, 1, 2}) {
        if (order == 4 && !eng.in.project.daughter_mode) continue;
        if (order == 3 && !constraint_first) continue;
        auto accounting = std::move(eng.plan.accounting);
        eng.plan = start;
        eng.plan.accounting = std::move(accounting);
        eng.side_offers = offers;
        eng.compact_order = order;
        try {
            bool order_independent_failure = false;
            if (eng.attempt_pack_impl(compact, &order_independent_failure, {}, nullptr, 0, nullptr, false, false,
                                      std::nullopt, std::nullopt, std::nullopt, eng.in.project.daughter_mode, 0,
                                      nullptr, 0, eng.in.project.daughter_mode) &&
                (!eng.in.project.daughter_mode || pack_detail::daughter_plan_conflict(eng) == 0.0)) {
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
    if (eng.in.project.daughter_mode) {
        for (const auto& [name, face] : eng.in.project.module_face_anchors) {
            if (name != b.name) continue;
            const double bw = eng.plan.board_w;
            const double bh = eng.plan.board_h;
            const double half = daughter_anchor_half.value;
            const char f = pack_detail::edge_char(face);
            if (f == 'W') { a.zone_ax = b.w * half; a.zone_ay = bh * half; return; }
            if (f == 'E') { a.zone_ax = bw - b.w * half; a.zone_ay = bh * half; return; }
            if (f == 'N') { a.zone_ax = bw * half; a.zone_ay = b.h * half; return; }
            if (f == 'S') { a.zone_ax = bw * half; a.zone_ay = bh - b.h * half; return; }
        }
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
                               bool daughter_area_first, int daughter_edge_align,
                               const std::atomic<std::size_t>* cancel_winner,
                               std::size_t trial_index,
                               bool daughter_balance_faces,
                               const std::vector<std::string>* promote_after_bga,
                               std::optional<FloorplanPoint> fill_anchor) {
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
                                daughter_area_first, daughter_edge_align, daughter_balance_faces,
                                &plan.accounting.quantization_engagements,
                                plan.board_w, plan.board_h, 0.0, 0.0, policy, components[policy], shape_sets[policy],
                                0, 0, {}, {}, {}, 0.0, clear, std::nullopt, {}, {}, {}, {}, {}, {}, trace_choices, {}, {},
                                reseat_evict_budget, true, cancel_winner, trial_index};
    if (promote_after_bga) ctx.daughter_promote_after_bga = *promote_after_bga;
    if (!pack_detail::pack_edge_blocks(ctx, order_independent_failure)) return false;
    pack_detail::init_pack_occupancy(ctx, promote);
    if (!pack_detail::seat_and_refine_interior(ctx, failed_subject, first_anchor, second_anchor, third_anchor, fill_anchor))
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
