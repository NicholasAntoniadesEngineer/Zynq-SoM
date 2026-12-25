#include "layout_arrange_internal.hpp"

namespace schgen::layout {
namespace arrange_detail {
namespace {

struct SqueezedScore {
    double area = std::numeric_limits<double>::infinity();
    std::size_t crossings = std::numeric_limits<std::size_t>::max();
    Nm pulled = std::numeric_limits<Nm>::max();
    Nm start_pulled = std::numeric_limits<Nm>::max();
};

struct CandidateEval {
    bool valid = false;
    Snapshot settled_state;
    SqueezedScore score;
    Nm start_pulled = std::numeric_limits<Nm>::max();
};

auto score_tuple(const SqueezedScore& s) {
    return std::make_tuple(s.area, s.crossings, s.pulled, s.start_pulled);
}

std::array<bool, edge_count> find_anchored_sides(const Kernel& kernel, const std::vector<Cluster>& clusters,
                                                 ArrangeReport& report) {
    const Problem& problem = kernel.problem();
    std::vector<char> movable(problem.parts.size(), 0);
    for (const Cluster& cluster : clusters)
        for (const std::size_t part : cluster.members) movable[part] = 1;
    const Box outline = kernel.board().outline();
    const Box body = *kernel.board().module_body;
    const Bundles bundles = bundle(problem);
    std::vector<std::optional<Side>> unit_edge(bundles.units.size(), std::nullopt);
    for (std::size_t u = 0; u < bundles.units.size(); ++u)
        for (const std::size_t part : bundles.units[u])
            if (problem.parts[part].edge && !kernel.parked(part)) {
                unit_edge[u] = facing(problem.parts[part], kernel.placement()[part]);
                break;
            }
    std::array<bool, edge_count> anchored{};
    for (std::size_t index = 0; index < edge_count; ++index) {
        const Side side = sides[index];
        const Box strip = strip_beside(outline, body, side);
        for (std::size_t part = 0; part < problem.parts.size() && !anchored[index]; ++part) {
            if (kernel.parked(part) || problem.parts[part].corner) continue;
            if (problem.parts[part].edge) {
                if (facing(problem.parts[part], kernel.placement()[part]) == side) anchored[index] = true;
                continue;
            }
            if (movable[part]) continue;
            const std::optional<Side> es = unit_edge[bundles.unit_of[part]];
            if (es) {
                if (*es == side) anchored[index] = true;
                continue;
            }
            if (overlaps(gate_at(problem, part, kernel.placement()[part]), strip)) anchored[index] = true;
        }
        if (anchored[index])
            report.anchored_sides += std::string(report.anchored_sides.empty() ? "" : ", ") + side_name(side);
    }
    return anchored;
}

std::vector<Snapshot> build_arrange_plans(Kernel& kernel, const SqueezeOptions& options,
                                          const std::vector<Cluster>& clusters,
                                          const std::array<bool, edge_count>& anchored, const Snapshot& start,
                                          ArrangeReport& report) {
    std::vector<Snapshot> states;
    const std::size_t plans = std::size_t{1} << edge_count;
    for (std::size_t mask = 1; mask < plans; ++mask) {
        std::array<bool, edge_count> kept{};
        bool sound = true;
        for (std::size_t index = 0; index < edge_count; ++index) {
            kept[index] = (mask >> index & 1) != 0;
            sound = sound && (kept[index] || !anchored[index]);
        }
        if (!sound) continue;
        kernel.restore(start);
        const Nm widened = make_room(kernel, options, clusters, kept);
        if (widened == 0) kernel.restore(start);
        ArrangePlan plan = evacuate(kernel, clusters, kept);
        plan.widened = widened;
        plan.tightened = tighten(kernel, clusters);
        plan.span = held_extent(kernel);
        plan.routed = kernel.routed_length();
        plan.pulled = kernel.pulled_length();
        plan.crossings = ratsnest_crossings(kernel);
        report.plans.push_back(std::move(plan));
        states.push_back(kernel.snapshot());
    }
    return states;
}

CandidateEval prepare_arrange_eval(Kernel& kernel, const std::function<bool()>& settle, const Snapshot& from) {
    CandidateEval item;
    kernel.restore(from);
    const bool seated = !settle || settle();
    if (!seated || kernel.parked_count() > 0) return item;
    (void)kernel.routed_length();
    item.valid = true;
    item.start_pulled = kernel.pulled_length();
    item.settled_state = kernel.snapshot();
    return item;
}

void score_finalists(Kernel& kernel, const SqueezeOptions& options, std::vector<CandidateEval>& evals) {
    SqueezeOptions trial_opts = options;
    trial_opts.diagnose_blockers = false;
    trial_opts.workers = 1;
    const std::size_t max_workers = std::max<std::size_t>(
        1, options.workers > 0 ? options.workers : static_cast<std::size_t>(constants::squeeze_workers.value));
    const auto run_squeeze_score = [](Kernel worker, const SqueezeOptions& opts, Nm start_pulled) -> SqueezedScore {
        const SqueezeReport result = squeeze(worker, opts);
        return {to_mm(result.after.width) * to_mm(result.after.height), ratsnest_crossings(worker),
                worker.pulled_length(), start_pulled};
    };
    if (max_workers == 1 || evals.size() <= 1) {
        for (CandidateEval& item : evals) {
            if (!item.valid) continue;
            kernel.restore(item.settled_state);
            const SqueezeReport result = squeeze(kernel, trial_opts);
            item.score = {to_mm(result.after.width) * to_mm(result.after.height), ratsnest_crossings(kernel),
                          kernel.pulled_length(), item.start_pulled};
        }
        return;
    }
    for (std::size_t cursor = 0; cursor < evals.size(); cursor += max_workers) {
        const std::size_t batch = std::min(max_workers, evals.size() - cursor);
        std::vector<std::pair<std::size_t, std::future<SqueezedScore>>> futures;
        futures.reserve(batch);
        for (std::size_t j = 0; j < batch; ++j) {
            const std::size_t idx = cursor + j;
            if (!evals[idx].valid) continue;
            kernel.restore(evals[idx].settled_state);
            Kernel worker(kernel);
            futures.emplace_back(
                idx, std::async(std::launch::async, run_squeeze_score, std::move(worker), trial_opts, evals[idx].start_pulled));
        }
        for (auto& [idx, fut] : futures) evals[idx].score = fut.get();
    }
}

Snapshot select_best_finalist(const Snapshot& start, const std::vector<Snapshot>& states,
                              const std::vector<std::size_t>& ranked, std::size_t skip, std::size_t finalists,
                              const std::vector<CandidateEval>& evals, ArrangeReport& report) {
    SqueezedScore best = evals.front().score;
    report.unarranged = best.area;
    Snapshot kept_state = start;
    for (std::size_t place = skip; place < finalists; ++place) {
        ArrangePlan& plan = report.plans[ranked[place]];
        const SqueezedScore score = evals[1 + (place - skip)].score;
        plan.squeezed = score.area;
        if (!(score_tuple(score) < score_tuple(best))) continue;
        best = score;
        report.chosen = ranked[place] + 1;
        kept_state = states[ranked[place]];
    }
    return kept_state;
}

}
}

ArrangeReport arrange(Kernel& kernel, const SqueezeOptions& options, const std::function<bool()>& settle) {
    ArrangeReport report;
    report.before = held_extent(kernel);
    if (!kernel.board().module_body) return report;
    const std::vector<arrange_detail::Cluster> clusters = arrange_detail::clusters_of(kernel, true);
    report.clusters = clusters.size();
    const Snapshot start = kernel.snapshot();
    const std::array<bool, edge_count> anchored = arrange_detail::find_anchored_sides(kernel, clusters, report);
    const auto started = std::chrono::steady_clock::now();
    const std::vector<Snapshot> states =
        arrange_detail::build_arrange_plans(kernel, options, clusters, anchored, start, report);
    const auto arranged = std::chrono::steady_clock::now();
    report.plan_seconds = std::chrono::duration<double>(arranged - started).count();
    const bool unchanged = std::all_of(report.plans.begin(), report.plans.end(),
                                       [](const ArrangePlan& plan) { return plan.moved == 0 && plan.tightened == 0; });
    if (unchanged) {
        kernel.restore(start);
        report.holders = extent_holders(kernel);
        return report;
    }
    std::vector<std::size_t> ranked(report.plans.size());
    std::iota(ranked.begin(), ranked.end(), std::size_t{0});
    std::stable_sort(ranked.begin(), ranked.end(), [&](std::size_t a, std::size_t b) {
        return std::make_tuple(area_mm2(report.plans[a].span), report.plans[a].crossings, report.plans[a].pulled) <
               std::make_tuple(area_mm2(report.plans[b].span), report.plans[b].crossings, report.plans[b].pulled);
    });
    const std::size_t skip = ranked.empty() ? 0 : options.plan_skip % ranked.size();
    const std::size_t finalists =
        std::min(ranked.size(), skip + static_cast<std::size_t>(constants::arrange_finalists.value));
    std::vector<arrange_detail::CandidateEval> evals;
    evals.reserve(1 + (finalists > skip ? finalists - skip : 0));
    evals.push_back(arrange_detail::prepare_arrange_eval(kernel, settle, start));
    for (std::size_t place = skip; place < finalists; ++place)
        evals.push_back(arrange_detail::prepare_arrange_eval(kernel, settle, states[ranked[place]]));
    arrange_detail::score_finalists(kernel, options, evals);
    const Snapshot kept_state =
        arrange_detail::select_best_finalist(start, states, ranked, skip, finalists, evals, report);
    report.squeeze_seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - arranged).count();
    kernel.restore(kept_state);
    report.holders = extent_holders(kernel);
    return report;
}

}
