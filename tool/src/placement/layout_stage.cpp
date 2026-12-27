#include "layout_stage_internal.hpp"

namespace schgen::layout {
namespace stage_detail {

ViolationKey violation_key(const Violation& violation) {
    return std::make_tuple(static_cast<int>(violation.kind), std::min(violation.part, violation.other),
                           std::max(violation.part, violation.other));
}

std::set<ViolationKey> violation_keys(const std::vector<Violation>& violations) {
    std::set<ViolationKey> known;
    for (const Violation& violation : violations) known.insert(violation_key(violation));
    return known;
}

std::size_t breach_count(const Kernel& kernel, Breach kind) {
    const auto found = kernel.violations();
    return static_cast<std::size_t>(std::count_if(found.begin(), found.end(),
        [kind](const Violation& violation) { return violation.kind == kind; }));
}

bool adds_breach(const std::vector<Violation>& before, const std::vector<Violation>& after) {
    const std::set<ViolationKey> known = violation_keys(before);
    return std::any_of(after.begin(), after.end(),
                       [&](const Violation& violation) { return !known.count(violation_key(violation)); });
}

std::string format_breach_tag(const Problem& problem, const Violation& violation, char sep) {
    return std::string(breach_name(violation.kind)) + sep + problem.parts[violation.part].reference + "/" +
           (violation.other < problem.parts.size() ? problem.parts[violation.other].reference : "board");
}

std::string added_breach(const Kernel& kernel, const std::vector<Violation>& before,
                         const std::vector<Violation>& after) {
    const std::set<ViolationKey> known = violation_keys(before);
    const auto& parts = kernel.problem().parts;
    for (const Violation& violation : after)
        if (!known.count(violation_key(violation)))
            return std::string(breach_name(violation.kind)) + " " + parts[violation.part].reference +
                   (violation.other != violation.part && violation.other < parts.size()
                        ? " / " + parts[violation.other].reference
                        : "");
    return {};
}

std::vector<Box> ordered(std::vector<Box> boxes) {
    std::sort(boxes.begin(), boxes.end(), [](const Box& a, const Box& b) {
        return std::tie(a.x0, a.y0, a.x1, a.y1) < std::tie(b.x0, b.y0, b.x1, b.y1);
    });
    return boxes;
}

std::size_t count_rear_parts(const Placement& placement) {
    return static_cast<std::size_t>(std::count_if(placement.begin(), placement.end(),
        [](const Pose& pose) { return pose.face == Face::bottom; }));
}

bool can_flip_to_face(const Problem& problem, const Part& item, Face target) {
    return problem.footprints[item.footprint].flippable && !(target == Face::bottom && item.top_only);
}

bool is_movable_non_edge(const Part& item, bool reject_corner) {
    return !item.fixed && !item.edge && (!reject_corner || !item.corner);
}

std::vector<std::pair<std::size_t, std::size_t>> path_face_pairs(const Problem& problem) {
    std::vector<std::pair<std::size_t, std::size_t>> pairs;
    for (const std::vector<std::size_t>& group : path_groups(problem)) {
        std::optional<std::size_t> lead;
        for (const std::size_t part : group) {
            if (face_neutral(problem, part)) continue;
            if (lead) pairs.emplace_back(*lead, part);
            else lead = part;
        }
    }
    return pairs;
}

std::size_t unmet_count(const Kernel& kernel) {
    const Problem& problem = kernel.problem();
    std::size_t count = 0;
    for (const auto& [lead, part] : path_face_pairs(problem))
        if (kernel.placement()[lead].face != kernel.placement()[part].face) ++count;
    for (const PadGap& rule : problem.constraints.soft_gaps)
        if (rule.same_face && !pair_faced_under(problem, kernel.board(), rule.anchor, kernel.placement()[rule.anchor],
                                                rule.member, kernel.placement()[rule.member], rule.or_under))
            ++count;
    for (const NetOrder& rule : net_orders_of(problem))
        if (!net_order_met(problem, rule, kernel.placement(), rule.lead, nullptr)) ++count;
    return count;
}

std::vector<std::size_t> tied_parts(const Problem& problem, std::size_t lead, std::size_t rival,
                                    bool skip_fixed, bool skip_connector) {
    const bool bidir = problem.parts[lead].plug.has_value();
    std::vector<std::size_t> set{lead};
    for (std::size_t index = 0; index < set.size(); ++index) {
        const auto add = [&](std::size_t peer) {
            if (peer == rival) return;
            const Part& item = problem.parts[peer];
            if ((skip_fixed && item.fixed) || (skip_connector && item.connector)) return;
            if (std::find(set.begin(), set.end(), peer) == set.end()) set.push_back(peer);
        };
        const auto follow = [&](const PadGap& tie) {
            if (tie.anchor == set[index]) add(tie.member);
            else if (bidir && tie.sense == Sense::at_most && tie.member == set[index]) add(tie.anchor);
        };
        for (const PadGap& tie : problem.constraints.pad_gaps) follow(tie);
        for (const PadGap& tie : problem.constraints.soft_gaps) follow(tie);
    }
    return set;
}

bool shift_part_set(Kernel& kernel, const std::vector<std::size_t>& set, Point by) {
    std::vector<Move> moves;
    moves.reserve(set.size());
    for (const std::size_t member : set) {
        Pose pose = kernel.placement()[member];
        pose.at = shifted(pose.at, by);
        moves.push_back({member, pose});
    }
    return kernel.force(moves);
}

Nm board_diagonal_span(const Board& board) {
    return std::min(static_cast<Nm>(std::ceil(std::hypot(static_cast<double>(board.width),
                                                         static_cast<double>(board.height)))),
                    static_cast<Nm>(constants::span_limit.value));
}

void sync_relaxed_pad_gaps(const Kernel& kernel, Problem& problem) {
    for (std::size_t ri = 0; ri < problem.constraints.pad_gaps.size(); ++ri)
        if (kernel.pad_gap_limit(ri) > problem.constraints.pad_gaps[ri].limit)
            problem.constraints.pad_gaps[ri].limit = kernel.pad_gap_limit(ri);
}

std::string stranded_taps(const Kernel& kernel) {
    std::string names;
    for (const Tap& rule : kernel.problem().constraints.taps)
        if (kernel.parked(rule.part)) names += " " + kernel.problem().parts[rule.part].reference;
    for (const Violation& violation : kernel.violations())
        if (violation.kind == Breach::stub) names += " " + kernel.problem().parts[violation.part].reference;
    return names;
}

bool follow_taps(Kernel& kernel, const SqueezeOptions& settings, const std::vector<Violation>& known) {
    const std::set<ViolationKey> before = violation_keys(known);
    std::vector<std::size_t> left;
    for (const Violation& violation : kernel.violations()) {
        if (before.count(violation_key(violation))) continue;
        if (violation.kind != Breach::stub) return false;
        left.push_back(violation.part);
    }
    if (left.empty()) return false;
    const Snapshot held = kernel.snapshot();
    bool lifted = true;
    for (const std::size_t part : left) {
        if (kernel.parked(part)) continue;
        lifted = lifted && (kernel.movable_alone(part) || kernel.release(part));
        if (!lifted) break;
        kernel.park(part);
    }
    if (lifted) seat_taps(kernel, settings);
    if (lifted && std::none_of(left.begin(), left.end(), [&](std::size_t part) { return kernel.parked(part); }))
        return true;
    kernel.restore(held);
    return false;
}

std::vector<std::pair<std::size_t, std::string>> ranked_tally(const std::map<std::string, std::size_t>& tally) {
    std::vector<std::pair<std::size_t, std::string>> ranked;
    for (const auto& [what, count] : tally) ranked.emplace_back(count, what);
    std::sort(ranked.begin(), ranked.end(),
              [](const auto& a, const auto& b) { return a.first != b.first ? a.first > b.first : a.second < b.second; });
    return ranked;
}

std::string refusals(const Kernel& kernel, std::size_t part, const std::vector<Point>& offsets) {
    const Problem& problem = kernel.problem();
    const Pose from = kernel.placement()[part];
    std::map<std::string, std::size_t> tally;
    for (const Point by : offsets) {
        if (by.x == 0 && by.y == 0) continue;
        const auto refused = kernel.rejection(part, {shifted(from.at, by), from.turn, from.face});
        if (!refused) continue;
        const std::size_t against = refused->part == part ? refused->other : refused->part;
        ++tally[std::string(breach_name(refused->kind)) +
                (against < problem.parts.size() && against != part ? " against " + problem.parts[against].reference
                                                                   : std::string())];
    }
    const auto ranked = ranked_tally(tally);
    std::string text;
    for (std::size_t index = 0; index < ranked.size() && index < straggler_rows; ++index)
        text += (index ? ", " : "") + ranked[index].second + " (" + std::to_string(ranked[index].first) + " seats)";
    return text;
}

bool run_repair_attempt(Kernel& kernel, RepairRow row, const std::function<std::size_t()>& metric,
                        const std::function<bool()>& step, std::vector<RepairRow>& rows,
                        const SqueezeOptions* tap_follow, const std::function<void(RepairRow&, bool)>& decorate) {
    row.before = metric();
    const std::vector<Violation> known = kernel.violations();
    const Snapshot snap = kernel.snapshot();
    const bool done = step();
    if (tap_follow && done && follow_taps(kernel, *tap_follow, known))
        row.action += "; the test points it left behind seated again on their nets";
    row.after = metric();
    const std::string added = done ? added_breach(kernel, known, kernel.violations()) : std::string();
    row.kept = done && row.after < row.before && added.empty();
    if (done && !added.empty()) row.action += "; refused: it adds " + added;
    if (decorate) decorate(row, done);
    if (!row.kept) {
        kernel.restore(snap);
        row.after = row.before;
    }
    const bool kept = row.kept;
    rows.push_back(std::move(row));
    return kept;
}

bool repeat_widen_step(Kernel& kernel, const SqueezeOptions& settings, bool use_widen, bool fallback_open_side,
                       const std::function<bool()>& step) {
    for (std::size_t step_idx = 0; step_idx < static_cast<std::size_t>(constants::widen_steps.value); ++step_idx) {
        for (const Side side : {Side::north, Side::south, Side::west, Side::east}) {
            if (use_widen) {
                if (!widen(kernel, settings, side, settings.first_step) && fallback_open_side)
                    open_side(kernel, settings, side, settings.first_step);
            } else {
                open_side(kernel, settings, side, settings.first_step);
            }
        }
        if (step()) return true;
    }
    return false;
}

bool try_rehome_or_widen_cluster(Kernel& kernel, const SqueezeOptions& settings, const std::string& rule_name,
                                 const std::string& subject, const std::string& mover_name,
                                 const std::vector<std::size_t>& unit, const std::function<std::size_t()>& metric,
                                 std::vector<RepairRow>& rows) {
    return run_repair_attempt(kernel, {"3", rule_name, subject, "re-home the cluster of " + mover_name}, metric,
                              [&] { return rehome(kernel, unit); }, rows) ||
           run_repair_attempt(
               kernel, {"4", rule_name, subject, "widen every side one step at a time and re-home the cluster of " + mover_name},
               metric, [&] { return repeat_widen_step(kernel, settings, false, true, [&] { return rehome(kernel, unit); }); },
               rows);
}

std::vector<std::size_t> collect_derived_holds_for_part(const Problem& problem, std::size_t part, bool path_allowed) {
    std::vector<std::size_t> relaxed;
    for (std::size_t ri = 0; ri < problem.constraints.pad_gaps.size(); ++ri) {
        const PadGap& hold = problem.constraints.pad_gaps[ri];
        if (!hold.derived || !hold.rigid || (hold.path && !path_allowed) || hold.sense != Sense::at_most) continue;
        if (hold.member == part || hold.anchor == part) relaxed.push_back(ri);
    }
    return relaxed;
}

void relax_holds_to_span(Kernel& kernel, const std::vector<std::size_t>& indices, Nm span) {
    for (const std::size_t ri : indices)
        kernel.set_derived_hold(ri, std::max(kernel.pad_gap_limit(ri), span));
}

void tighten_relaxed_holds(const Problem& problem, Kernel& kernel, const std::vector<std::size_t>& indices,
                           Problem* update_problem) {
    const Nm slack = hold_policy().hold_slack;
    for (const std::size_t ri : indices) {
        const PadGap& hold = problem.constraints.pad_gaps[ri];
        const Nm tightened = std::max(hold.limit, std::max(hold.reach, pad_gap_length(problem, hold, kernel.placement())) + slack);
        kernel.set_derived_hold(ri, tightened);
        if (update_problem) update_problem->constraints.pad_gaps[ri].limit = tightened;
    }
}

std::string convergence_text(const StageResult& result, std::size_t left) {
    std::ostringstream text;
    std::size_t kept = 0;
    for (const RepairRow& row : result.repairs) kept += row.kept ? 1 : 0;
    text << "CONVERGENCE: " << result.inherited
         << " breaches of staged rules (connector spacing, plug paths, face pairs, protection orders) handed over by the placer; "
         << kept << " repair steps kept of " << result.repairs.size() << " tried; " << left << " left\n"
         << "level | rule | subject | action | breaches before>after | kept\n";
    for (const RepairRow& row : result.repairs)
        text << row.level << " | " << row.rule << " | " << row.subject << " | " << row.action << " | " << row.before
             << ">" << row.after << " | " << (row.kept ? "yes" : "no") << "\n";
    return text.str();
}

}

void open_spacing(Kernel& kernel, const SqueezeOptions& settings, SpreadReport& report) {
    const auto closed = [&] { return stage_detail::breach_count(kernel, Breach::spacing); };
    for (const Part& part : kernel.problem().parts) report.widest = std::max(report.widest, part.spacing);
    report.before = report.after = kernel.board();
    report.closed_before = report.closed_after = closed();
    if (report.widest == 0) return;
    std::string blocker;
    for (;;) {
        for (std::size_t moved = separate(kernel, settings, Breach::spacing); moved > 0;
             moved = separate(kernel, settings, Breach::spacing))
            report.moved += moved;
        if (closed() > 0) legalise(kernel, settings, blocker);
        report.closed_after = closed();
        if (report.closed_after == 0 || report.rounds == static_cast<std::size_t>(constants::spread_rounds.value)) break;
        for (const Side side : {Side::north, Side::south, Side::west, Side::east})
            open_side(kernel, settings, side, report.widest);
        ++report.rounds;
    }
    report.after = kernel.board();
    if (report.closed_after == 0) return;
    std::string left;
    std::size_t shown = 0;
    for (const Violation& violation : kernel.violations()) {
        if (violation.kind != Breach::spacing || ++shown > stage_detail::straggler_rows) continue;
        left += " " + kernel.problem().parts[violation.part].reference + "/" +
                kernel.problem().parts[violation.other].reference;
    }
    throw LayoutError("layout: " + std::to_string(report.closed_after) +
                      " courtyard gaps asked for by the density setting are still closed after the outline was opened " +
                      std::to_string(report.rounds) + " times:" + left + "; first obstacle: " + blocker);
}

void repair_start(Kernel& kernel, const SqueezeOptions& settings, StageResult& result,
                  const std::function<void(bool)>& mark) {
    for (const Tap& rule : kernel.problem().constraints.taps) {
        const Constraints& stated = kernel.problem().constraints;
        const auto tied = [&](const PadGap& gap) { return gap.anchor == rule.part || gap.member == rule.part; };
        if (std::any_of(stated.soft_gaps.begin(), stated.soft_gaps.end(), tied) ||
            std::any_of(stated.pad_gaps.begin(), stated.pad_gaps.end(), tied))
            continue;
        if (kernel.parked(rule.part) || (!kernel.movable_alone(rule.part) && !kernel.release(rule.part))) continue;
        kernel.park(rule.part);
    }
    const std::size_t gaps_inherited = stage_detail::breach_count(kernel, Breach::connector_gap) +
                                       stage_detail::breach_count(kernel, Breach::plug_path);
    const Bundles clusters = bundle(kernel.problem());
    mark(false);
    result.repairs = separate_connectors(kernel, settings, clusters);
    mark(true);
    result.attract = attract(kernel, settings.pitch, static_cast<Nm>(constants::sink_reach.value));
    result.order = lead_first(kernel, settings.pitch);
    const auto append = [&](std::vector<RepairRow> rows) {
        result.repairs.insert(result.repairs.end(), rows.begin(), rows.end());
    };
    append(stage_detail::repair_inherited(kernel, settings, clusters, result.inherited));
    append(stage_detail::legalise_rest(kernel, settings));
    append(stage_detail::clear_plug_paths(kernel, settings, clusters));
    stage_detail::pull_distant_anchors(kernel, settings);
    std::vector<RepairRow> taps = seat_taps(kernel, settings);
    append(taps);
    for (std::size_t round = 1;
         round < static_cast<std::size_t>(constants::repair_rounds.value) && stage_detail::unmet_count(kernel) > 0;
         ++round) {
        const std::size_t before = stage_detail::unmet_count(kernel);
        std::size_t again = 0;
        append(stage_detail::repair_inherited(kernel, settings, clusters, again));
        append(stage_detail::legalise_rest(kernel, settings));
        append(stage_detail::clear_plug_paths(kernel, settings, clusters));
        taps = seat_taps(kernel, settings);
        append(taps);
        if (stage_detail::unmet_count(kernel) >= before) break;
    }
    std::string waiting;
    for (const Tap& rule : kernel.problem().constraints.taps)
        if (kernel.parked(rule.part)) waiting += " " + kernel.problem().parts[rule.part].reference;
    if (!waiting.empty()) {
        std::string why;
        for (const RepairRow& row : taps)
            if (!row.kept) why += "\n  " + row.subject + ": " + row.action;
        throw LayoutError("layout: no seat within the stub limit for test points" + waiting + why);
    }
    result.inherited += gaps_inherited;
}

std::size_t start_debt(const Kernel& kernel) {
    return stage_detail::unmet_count(kernel) + stage_detail::breach_count(kernel, Breach::connector_gap) +
           stage_detail::breach_count(kernel, Breach::plug_path);
}

std::pair<SearchChoice, std::size_t> search_choice_of(std::uint64_t seed) {
    SearchChoice choice;
    if (!seed) return {choice, 0};
    std::size_t permutations = 1;
    for (std::size_t k = 2; k <= choice.order.size(); ++k) permutations *= k;
    const auto pick = static_cast<std::size_t>(seed_draw(seed, axis_orders.value, 0) % permutations);
    for (std::size_t k = 0; k < pick; ++k) std::next_permutation(choice.order.begin(), choice.order.end());
    choice.plan_skip = static_cast<std::size_t>(seed_draw(seed, axis_plans.value, 0) % plan_skips.value);
    return {choice, pick};
}

Problem without_cut(const Problem& problem, const std::vector<std::pair<std::size_t, std::size_t>>& cut) {
    Problem kept = problem;
    const auto severed = [&](const PadGap& rule) {
        return rule.path && std::find(cut.begin(), cut.end(), std::make_pair(rule.anchor, rule.member)) != cut.end();
    };
    for (std::vector<PadGap>* rules : {&kept.constraints.soft_gaps, &kept.constraints.pad_gaps})
        rules->erase(std::remove_if(rules->begin(), rules->end(), severed), rules->end());
    return kept;
}

StageResult squeeze_stage(const PcbPlacementInput& inputs, const PcbModel& model, const PcbEmitPolicy& policy,
                          const AdapterOptions& options, const SearchChoice& choice) {
    const PcbPlacementGatePolicy gates = pcb_placement_gate_policy(inputs);
    const ModelBinding binding = bind_model(model, policy, &gates, options);
    const LayFlags flags{inputs.floorplan.project.construct, inputs.floorplan.project.plan,
                         inputs.floorplan.project.arrange};
    const std::filesystem::path& warm = inputs.floorplan.project.warm_start;
    LaidProblem laid = [&] {
        if (warm.empty()) return lay_problem(binding.problem, binding.placement, flags, choice);
        const Document saved = read_document(parse_json_file(warm.string()));
        return warm_problem(binding.problem, binding.placement, saved.problem, saved.placement);
    }();
    StageResult result = std::move(laid.result);
    const Problem& held = laid.held;
    Kernel kernel(held, laid.placement);
    kernel.set_board(laid.board);
    SqueezeOptions settings = default_squeeze();
    if (held.board.fixed_outline) settings.pitch = static_cast<Nm>(constants::daughter_search_pitch.value);
    result.model = model_with(model, binding, kernel.placement(), kernel.board());
    {
        Problem placed = held;
        placed.board = kernel.board();
        result.document = document_json(placed, kernel.placement());
    }
    std::vector<Box> fields;
    for (const auto& reserve : bind_model(result.model, policy, nullptr, options).problem.reserves)
        fields.push_back(reserve.box);
    if (stage_detail::ordered(fields) != stage_detail::ordered(kernel.reserves()))
        throw LayoutError("layout: thermal fields did not follow their parts");
    result.report = stage_detail::build_stage_report(result, binding, held, kernel, settings, model, options);
    result.density = stage_detail::build_density_report(result, held, kernel, options);
    return result;
}

}
