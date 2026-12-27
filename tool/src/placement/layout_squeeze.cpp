#include "layout_squeeze_internal.hpp"

namespace schgen::layout {
namespace squeeze_detail {
namespace {

struct TrialOutcome {
    SqueezeReport report;
    Snapshot state;
};

double report_area(const SqueezeReport& report) {
    return to_mm(report.after.width) * to_mm(report.after.height);
}

bool same_squeeze_options(const SqueezeOptions& a, const SqueezeOptions& b) {
    return a.pitch == b.pitch && a.part_reach == b.part_reach && a.unit_reach == b.unit_reach &&
           a.first_step == b.first_step && a.last_step == b.last_step && a.rounds == b.rounds && a.order == b.order;
}

bool same_board(const Board& a, const Board& b) {
    return a.origin == b.origin && a.width == b.width && a.height == b.height &&
           a.module_core == b.module_core && a.module_body == b.module_body && a.fixed_outline == b.fixed_outline;
}

bool is_empty_field_state(const FieldState& state, std::size_t part_count) {
    if (state.fields.size() != part_count || state.freed.size() != part_count) return false;
    for (std::size_t i = 0; i < part_count; ++i)
        if (!state.fields[i].empty() || !state.freed[i].empty()) return false;
    return true;
}

bool same_field_state(const std::shared_ptr<const FieldState>& a, const std::shared_ptr<const FieldState>& b,
                      std::size_t part_count) {
    if (a == b) return true;
    if (!a) return is_empty_field_state(*b, part_count);
    if (!b) return is_empty_field_state(*a, part_count);
    return a->fields == b->fields && a->freed == b->freed;
}

bool same_pad_limits(const Kernel& kernel, const std::shared_ptr<const std::vector<Nm>>& a,
                     const std::shared_ptr<const std::vector<Nm>>& b) {
    if (a == b) return true;
    const auto& gaps = kernel.problem().constraints.pad_gaps;
    for (std::size_t i = 0; i < gaps.size(); ++i) {
        const Nm la = a ? (*a)[i] : gaps[i].limit;
        const Nm lb = b ? (*b)[i] : gaps[i].limit;
        if (la != lb) return false;
    }
    return true;
}

bool same_kernel_state(const Kernel& kernel, const Snapshot& a, const Snapshot& b) {
    return a.placement == b.placement && same_board(a.board, b.board) && a.reserves == b.reserves &&
           a.absent == b.absent && same_field_state(a.field_state, b.field_state, a.placement.size()) &&
           same_pad_limits(kernel, a.pad_limits, b.pad_limits);
}

std::vector<SqueezeOptions> build_order_variants(const SqueezeOptions& options) {
    std::vector<SqueezeOptions> variants;
    variants.reserve(edge_count * 2);
    for (const bool backwards : {false, true})
        for (std::size_t first = 0; first < edge_count; ++first) {
            SqueezeOptions variant = options;
            variant.diagnose_blockers = false;
            variant.workers = 1;
            for (std::size_t index = 0; index < edge_count; ++index)
                variant.order[index] =
                    options.order[(backwards ? first + edge_count - index : first + index) % edge_count];
            variants.push_back(variant);
        }
    return variants;
}

std::vector<TrialOutcome> run_squeeze_batch(Kernel& kernel, const Snapshot& start,
                                            const std::vector<SqueezeOptions>& variants,
                                            std::size_t cursor, std::size_t batch, std::size_t max_workers) {
    std::vector<TrialOutcome> outcomes(batch);
    kernel.restore(start);
    run_parallel_indexed(
        batch, max_workers, kernel, [&]() { return Kernel(kernel); },
        [&](std::size_t j, Kernel& worker) {
            worker.restore(start);
            SqueezeReport report = squeeze(worker, variants[cursor + j]);
            outcomes[j] = {std::move(report), worker.snapshot()};
        });
    return outcomes;
}

}

SqueezeReport Squeezer::run() {
    if (options_.pitch <= 0 || options_.last_step <= 0 || options_.first_step < options_.last_step ||
        options_.rounds == 0)
        throw LayoutError("layout: squeeze options are not usable");
    if (kernel_.parked_count() > 0) {
        std::string waiting_list;
        for (std::size_t part = 0; part < problem_.parts.size(); ++part)
            if (kernel_.parked(part)) waiting_list += " " + problem_.parts[part].reference;
        throw LayoutError("layout: the squeeze needs every part on the board, and these still wait for a seat:" +
                          waiting_list);
    }
    if (!kernel_.outline_holds())
        throw LayoutError("layout: the starting outline loses the module or fixed copper");
    SqueezeReport report;
    report.before = kernel_.board();
    report.routed_before = kernel_.routed_length();
    report.pulled_before = kernel_.pulled_length();
    if (!kernel_.violations().empty()) {
        Attempt repair;
        settled_.assign(bundles_.units.size(), 0);
        settled_parts_.assign(problem_.parts.size(), 0);
        repair.kept = settle(repair);
        if (!repair.kept)
            throw LayoutError("layout: the starting placement cannot be made legal: " + repair.blocker);
        report.attempts.push_back(std::move(repair));
    }
    const auto ratio = static_cast<Nm>(constants::step_ratio.value);
    if (!problem_.board.fixed_outline) {
        for (Nm step = options_.first_step; step >= options_.last_step; step /= ratio) {
            bool progress = true;
            while (progress) {
                progress = false;
                for (const bool along_x : {true, false}) report.fallen += fall(along_x);
                for (const bool along_x : {true, false}) {
                    Attempt attempt;
                    attempt.step = step;
                    attempt.scaled = true;
                    attempt.along_x = along_x;
                    attempt.kept = take_scale(attempt);
                    progress = progress || attempt.kept;
                    report.attempts.push_back(std::move(attempt));
                }
                for (const Side side : options_.order) {
                    Attempt attempt;
                    attempt.side = side;
                    attempt.step = step;
                    attempt.kept = take_step(attempt);
                    progress = progress || attempt.kept;
                    report.attempts.push_back(std::move(attempt));
                }
            }
        }
    }
    report.after = kernel_.board();
    report.routed_after = kernel_.routed_length();
    report.pulled_after = kernel_.pulled_length();
    return report;
}

bool Squeezer::widen(Side side, Nm by) {
    Attempt attempt;
    attempt.side = side;
    attempt.step = -by;
    return take_step(attempt);
}

std::size_t Squeezer::separate(Breach kind) {
    std::vector<char> first(bundles_.units.size(), 0);
    for (const Violation& violation : kernel_.violations())
        if (violation.kind == kind)
            for (const std::size_t part : {violation.part, violation.other})
                if (!problem_.parts[part].fixed) first[bundles_.unit_of[part]] = 1;
    const Point pivot{pivot_of(true), pivot_of(false)};
    const auto centre = [&](std::size_t unit) {
        const Box hull = hull_at(problem_, kernel_.placement(), bundles_.units[unit]);
        return Point{(hull.x0 + hull.x1) / 2 - pivot.x, (hull.y0 + hull.y1) / 2 - pivot.y};
    };
    std::vector<std::size_t> order;
    for (std::size_t unit = 0; unit < bundles_.units.size(); ++unit)
        if (first[unit]) order.push_back(unit);
    std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        const Point at_a = centre(a), at_b = centre(b);
        return squared(at_a.x) + squared(at_a.y) > squared(at_b.x) + squared(at_b.y);
    });
    const auto unit_has = [&](std::size_t unit) {
        for (const std::size_t part : bundles_.units[unit]) {
            if (problem_.parts[part].fixed) continue;
            for (const Violation& violation : kernel_.breaches(part))
                if (violation.kind == kind) return true;
        }
        return false;
    };
    std::size_t moved = 0;
    for (const std::size_t unit : order) {
        if (!unit_has(unit)) continue;
        const Point from = centre(unit);
        const Point out{from.x > 0 ? 1 : from.x < 0 ? -1 : 0, from.y > 0 ? 1 : from.y < 0 ? -1 : 0};
        if (move_unit(unit, ring(options_.pitch, options_.unit_reach, out)) ||
            move_unit(unit, ring(static_cast<Nm>(constants::wide_pitch.value),
                                 static_cast<Nm>(constants::wide_reach.value), out)))
            ++moved;
    }
    return moved;
}

bool Squeezer::legalise(std::string& blocker) {
    Attempt attempt;
    attempt.scaled = true;
    attempt.step = options_.last_step;
    const bool saved_diagnose = options_.diagnose_blockers;
    options_.diagnose_blockers = true;
    settled_.assign(bundles_.units.size(), 0);
    const bool legal = settle(attempt);
    options_.diagnose_blockers = saved_diagnose;
    blocker = attempt.blocker;
    return legal;
}

bool Squeezer::open(Side side, Nm by) {
    if (problem_.board.fixed_outline) return false;
    Attempt attempt;
    attempt.side = side;
    attempt.step = -by;
    const Board board = shrunk(kernel_.board(), attempt.side, attempt.step);
    const Snapshot before = kernel_.snapshot();
    kernel_.set_board(board);
    if (carry_edge(attempt)) return true;
    kernel_.restore(before);
    return false;
}

}

SqueezeReport squeeze(Kernel& kernel, const SqueezeOptions& options) {
    return squeeze_detail::Squeezer(kernel, options).run();
}

bool widen(Kernel& kernel, const SqueezeOptions& options, Side side, Nm by) {
    return squeeze_detail::Squeezer(kernel, options).widen(side, by);
}

std::size_t separate(Kernel& kernel, const SqueezeOptions& options, Breach kind) {
    return squeeze_detail::Squeezer(kernel, options).separate(kind);
}

bool legalise(Kernel& kernel, const SqueezeOptions& options, std::string& blocker) {
    return squeeze_detail::Squeezer(kernel, options).legalise(blocker);
}

bool open_side(Kernel& kernel, const SqueezeOptions& options, Side side, Nm by) {
    return squeeze_detail::Squeezer(kernel, options).open(side, by);
}

SqueezeReport squeeze_best(Kernel& kernel, const SqueezeOptions& options, const SqueezeSeed* order0_seed) {
    (void)kernel.routed_length();
    const Snapshot start = kernel.snapshot();
    const std::vector<SqueezeOptions> variants = squeeze_detail::build_order_variants(options);
    const std::size_t max_workers = std::max<std::size_t>(
        1, options.workers > 0 ? options.workers : static_cast<std::size_t>(constants::squeeze_workers.value));
    const std::size_t patience = static_cast<std::size_t>(constants::order_patience.value);
    std::optional<SqueezeReport> best;
    Snapshot kept = start;
    std::vector<double> tried;
    std::size_t idle = 0;
    std::size_t cursor = 0;
    if (order0_seed && squeeze_detail::same_squeeze_options(variants[0], order0_seed->options) &&
        squeeze_detail::same_kernel_state(kernel, start, order0_seed->start_state)) {
        best = order0_seed->report;
        kept = order0_seed->end_state;
        tried.push_back(squeeze_detail::report_area(*best));
        cursor = 1;
    }
    for (; cursor < variants.size() && idle < patience;) {
        const std::size_t needed = best ? patience - idle : patience + 1;
        const std::size_t batch = std::min({max_workers, variants.size() - cursor, needed});
        std::vector<squeeze_detail::TrialOutcome> outcomes =
            squeeze_detail::run_squeeze_batch(kernel, start, variants, cursor, batch, max_workers);
        for (std::size_t j = 0; j < outcomes.size() && idle < patience; ++j) {
            SqueezeReport& report = outcomes[j].report;
            const double area = squeeze_detail::report_area(report);
            tried.push_back(area);
            const bool better = !best ||
                                std::make_tuple(area, report.pulled_after, report.routed_after) <
                                    std::make_tuple(squeeze_detail::report_area(*best), best->pulled_after,
                                                    best->routed_after);
            idle = better ? 0 : idle + 1;
            if (!better) continue;
            best = std::move(report);
            kept = std::move(outcomes[j].state);
        }
        cursor += batch;
    }
    kernel.restore(kept);
    best->tried = std::move(tried);
    return *best;
}

}
