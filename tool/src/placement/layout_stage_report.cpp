#include "layout_stage_internal.hpp"

namespace schgen::layout {
namespace {

void append_plan_and_arrange_report(std::ostringstream& text, const StageResult& result) {
    if (result.lay) {
        text << "BOARD PLAN: " << result.lay->seated << " of " << result.lay->clusters << " clusters seated by plan, "
             << result.lay->returned << " left where they stood, " << result.lay->unseated.size()
             << " without a seat, in " << result.lay->rounds << " passes; "
             << (result.lay->taken ? "taken" : "not taken") << "; airwire " << to_mm(result.lay->routed_before)
             << " to " << to_mm(result.lay->routed_after) << " mm, weighted by net kind "
             << to_mm(result.lay->pulled_before) << " to " << to_mm(result.lay->pulled_after) << "\n";
        for (const std::string& name : result.lay->unseated) text << "  no seat: " << name << "\n";
    }
    if (result.draw)
        text << "CLUSTERS DRAWN TOGETHER: " << result.draw->moved << " moves of " << result.draw->clusters
             << " clusters in " << result.draw->rounds << " passes; airwire " << to_mm(result.draw->routed_before)
             << " to " << to_mm(result.draw->routed_after) << " mm, weighted by net kind "
             << to_mm(result.draw->pulled_before) << " to " << to_mm(result.draw->pulled_after) << "\n";
    if (result.draw && !result.draw->stranded.empty())
        text << "  undone: the moves left test points off their nets:" << result.draw->stranded << "\n";
    text << "CLUSTER ARRANGEMENT: " << result.arrange.clusters << " tied clusters; parts and module span "
         << to_mm(result.arrange.before.width()) << " x " << to_mm(result.arrange.before.height())
         << " mm as placed; ";
    if (std::isinf(result.arrange.unarranged)) text << "leaves test points with no seat";
    else text << "squeezes to " << result.arrange.unarranged << " mm2";
    text << " without rearranging\n";
    for (std::size_t index = 0; index < result.arrange.plans.size(); ++index) {
        const ArrangePlan& plan = result.arrange.plans[index];
        text << (index + 1 == result.arrange.chosen ? "  TAKEN " : "        ") << "keep " << plan.kept_sides
             << ": span " << to_mm(plan.span.width()) << " x " << to_mm(plan.span.height()) << " mm, " << plan.moved
             << " clusters moved after opening " << to_mm(plan.widened) << " mm on the kept sides, "
             << plan.tightened << " tightening moves";
        if (std::isinf(plan.squeezed)) text << ", leaves test points with no seat, so it is not squeezed";
        else if (plan.squeezed > 0) text << ", squeezes to " << plan.squeezed << " mm2";
        text << ", " << plan.stuck.size() << " could not leave";
        for (std::size_t stuck = 0; stuck < plan.stuck.size() && stuck < stage_detail::stuck_rows; ++stuck)
            text << (stuck ? ", " : ": ") << plan.stuck[stuck];
        text << "\n";
    }
    text << "  span of the taken arrangement is held by: " << result.arrange.holders << "\n"
         << "  sides that cannot be cleared because a fixed or edge-bound cluster sits there: "
         << (result.arrange.anchored_sides.empty() ? "none" : result.arrange.anchored_sides) << "\n"
         << "  arranging took " << result.arrange.plan_seconds << " s for " << result.arrange.plans.size()
         << " plans and " << result.arrange.squeeze_seconds << " s to squeeze the finalists\n";
}

void append_ownership_and_attract_report(std::ostringstream& text, const StageResult& result,
                                         const ModelBinding& binding, const Problem& held,
                                         const Kernel& kernel, const SqueezeOptions& settings) {
    std::size_t holds = 0;
    Nm held_before = 0, held_after = 0;
    for (const auto& rule : held.constraints.pad_gaps) {
        if (!rule.derived || !rule.rigid) continue;
        ++holds;
        held_before = std::max(held_before, pad_gap_length(held, rule, binding.placement));
        held_after = std::max(held_after, pad_gap_length(held, rule, kernel.placement()));
    }
    std::map<std::string, std::size_t> ties;
    for (const auto& entry : binding.problem.ownership)
        if (entry.tie != Tie::none) ++ties[tie_name(entry.tie)];
    std::size_t reached_before = 0, reached_after = 0;
    for (const auto& rule : binding.problem.constraints.soft_gaps) {
        if (pad_gap_length(binding.problem, rule, binding.placement) <= rule.reach) ++reached_before;
        if (pad_gap_length(binding.problem, rule, kernel.placement()) <= rule.reach) ++reached_after;
    }
    std::vector<std::pair<Nm, std::size_t>> stragglers;
    for (std::size_t index = 0; index < binding.problem.constraints.soft_gaps.size(); ++index) {
        const auto& rule = binding.problem.constraints.soft_gaps[index];
        const Nm gap = pad_gap_length(binding.problem, rule, kernel.placement());
        if (gap > rule.reach) stragglers.emplace_back(gap, index);
    }
    std::sort(stragglers.begin(), stragglers.end(), [](const auto& a, const auto& b) {
        return a.first != b.first ? a.first > b.first : a.second < b.second;
    });
    text << "OWNERSHIP:";
    for (const auto& [tie, parts] : ties) text << " " << parts << " " << tie;
    text << "; " << binding.unresolved.size() << " off-sheet owners not found\n"
         << "  parts within reach of the pin they serve: " << reached_before << " to " << reached_after << " of "
         << binding.problem.constraints.soft_gaps.size() << "\n";
    for (std::size_t index = 0; index < stragglers.size() && index < stage_detail::straggler_rows; ++index) {
        const auto& rule = binding.problem.constraints.soft_gaps[stragglers[index].second];
        text << "    " << binding.problem.parts[rule.member].reference << " is " << to_mm(stragglers[index].first)
             << " mm from " << binding.problem.parts[rule.anchor].reference << " (reach " << to_mm(rule.reach) << " mm): "
             << seat_obstacles(kernel, rule, settings.pitch) << "\n";
    }
    text << "OWNER HOLDS: " << holds << " small parts held to the pin they serve; farthest " << to_mm(held_before)
         << " mm before, " << to_mm(held_after) << " mm after\n"
         << "OWNER ATTRACTION: " << result.attract.wanted << " parts wanted a seat at the pin they serve, "
         << result.attract.seated << " seated (" << result.attract.to_rear << " to the rear, "
         << result.attract.moved_aside << " blockers moved aside, " << result.attract.together
         << " seated together with the parts they are tied to, " << result.attract.far_seated
         << " took the nearest room beyond the first search); preferences met " << result.attract.met_before
         << " to " << result.attract.met_after << " of " << binding.problem.constraints.soft_gaps.size() << "\n"
         << "  routed airwire " << to_mm(result.attract.routed_before) << " to "
         << to_mm(result.attract.routed_after) << " mm\n";
}

void append_balance_report(std::ostringstream& text, const StageResult& result) {
    const auto scope_name = [](BalanceScope scope) {
        return scope == BalanceScope::mirrored
                   ? "mirrored in place only"
                   : "with seats away from the mirrored place, exchanges and releases";
    };
    text << "FACE BALANCE: " << result.balance.flipped << " of " << result.balance.sets
         << " movable clusters mirrored to the rear (" << result.balance.parts << " parts); courtyard area top "
         << result.balance.top_before << " to " << result.balance.top_after << " mm2, rear "
         << result.balance.rear_before << " to " << result.balance.rear_after << " mm2\n"
         << "  " << result.balance.shifted << " clusters took a rear seat away from their mirrored place, "
         << result.balance.exchanged << " changed faces together with the parts in their way, " << result.balance.risen
         << " parts came up to the top in exchange, " << result.balance.released
         << " face-bound parts were released from a copper field that went to the rear\n";
    for (const BalanceTrial& trial : result.trials) {
        text << "  tried " << scope_name(trial.scope) << ": " << trial.balance.flipped << " clusters ("
             << trial.balance.parts << " parts down, " << trial.balance.risen << " up)";
        if (trial.squeezed) text << ", squeezes to " << trial.area << " mm2";
        else text << (trial.balance.flipped == 0 ? ", nothing moved" : ", the same placement as the trial before it");
        text << (trial.kept ? "; KEPT" : "") << "\n";
    }
    text << "  squeezed area with mirroring " << result.balanced_area << " mm2, without " << result.plain_area
         << " mm2; kept the " << (result.balanced ? "mirrored" : "unmirrored") << " board\n";
    for (const Rebalance& pass : result.rebalances)
        text << "  on the squeezed board, " << scope_name(pass.scope) << ": " << pass.balance.flipped << " of "
             << pass.balance.sets << " movable clusters mirrored to the rear (" << pass.balance.parts << " parts, "
             << pass.balance.shifted << " away from their mirrored place, " << pass.balance.exchanged
             << " exchanged, " << pass.balance.risen << " parts up, " << pass.balance.released
             << " released); squeezed again " << pass.before << " to " << pass.after << " mm2; "
             << (pass.kept ? "kept" : "discarded") << "\n";
    std::vector<std::pair<double, std::string>> left = result.left_on_top;
    std::stable_sort(left.begin(), left.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    text << "  rear-capable courtyard left on top when last examined, largest clusters:\n";
    for (std::size_t index = 0; index < left.size() && index < stage_detail::straggler_rows; ++index)
        text << "    " << left[index].first << " mm2 " << left[index].second << "\n";
}

void append_edge_report(std::ostringstream& text, const Problem& held, const Kernel& kernel) {
    for (const Side side : {Side::north, Side::south, Side::west, Side::east}) {
        const bool along_x = side == Side::north || side == Side::south;
        std::vector<std::pair<Nm, std::size_t>> row;
        Nm bodies = 0;
        for (std::size_t part = 0; part < held.parts.size(); ++part) {
            const Part& item = held.parts[part];
            if (!item.edge || facing(item, kernel.placement()[part]) != side) continue;
            const Box gate = gate_at(held, part, kernel.placement()[part]);
            row.emplace_back(along_x ? gate.x0 : gate.y0, part);
            bodies += along_x ? gate.width() : gate.height();
        }
        std::sort(row.begin(), row.end());
        const Nm length = along_x ? kernel.board().width : kernel.board().height;
        text << "EDGE " << side_name(side) << ": " << to_mm(length) << " mm long, connector bodies " << to_mm(bodies)
             << " mm (" << stage_detail::percent * static_cast<double>(bodies) / static_cast<double>(length) << "%):";
        for (const auto& [at, part] : row) text << " " << held.parts[part].reference;
        text << "\n";
    }
}

const char* top_face_part_reason(const Part& item) {
    if (!item.part_class) throw LayoutError("layout: " + item.reference + " carries no part class");
    switch (*item.part_class) {
    case PartClass::test_point: return "top-only test points";
    case PartClass::led: return "top-only LEDs";
    case PartClass::control_switch: return "top-only switches";
    case PartClass::connector:
    case PartClass::header:
    case PartClass::module_connector: return "top-only connectors and headers";
    case PartClass::battery_holder: return "top-only battery holder";
    case PartClass::resistor:
    case PartClass::fuse:
    case PartClass::capacitor:
    case PartClass::inductor:
    case PartClass::ferrite:
    case PartClass::transformer:
    case PartClass::diode:
    case PartClass::transistor:
    case PartClass::integrated_circuit:
    case PartClass::crystal:
    case PartClass::mounting_hole:
    case PartClass::fiducial: return "top-only parts on controlled nets or with through holes";
    }
    throw LayoutError("layout: " + item.reference + " has a part class with no face reason");
}

void append_top_face_report(std::ostringstream& text, const Problem& held, const Kernel& kernel) {
    const std::size_t count = held.parts.size();
    std::vector<std::size_t> lead(count);
    for (std::size_t part = 0; part < count; ++part) lead[part] = part;
    const auto root = [&](std::size_t part) {
        while (lead[part] != part) part = lead[part] = lead[lead[part]];
        return part;
    };
    for (const auto& pair : held.constraints.face_pairs) lead[root(pair.first)] = root(pair.second);
    std::vector<char> pinned(count, 0);
    for (std::size_t part = 0; part < count; ++part) {
        const Part& item = held.parts[part];
        if (item.fixed || item.top_only || !held.footprints[item.footprint].flippable) pinned[root(part)] = 1;
    }
    std::map<std::string, double> top;
    double rear = 0;
    for (std::size_t part = 0; part < count; ++part) {
        const Part& item = held.parts[part];
        const Box gate = gate_at(held, part, kernel.placement()[part]);
        const double area = to_mm(gate.width()) * to_mm(gate.height());
        if (kernel.placement()[part].face == Face::bottom) {
            rear += area;
            continue;
        }
        const char* why = item.edge ? "edge connectors"
                          : item.fixed ? "fixed parts"
                          : item.top_only ? top_face_part_reason(item)
                          : !held.footprints[item.footprint].flippable ? "parts that cannot be mirrored"
                          : pinned[root(part)] ? "parts tied to the face of a top-bound part"
                          : "parts free to go to the rear";
        top[why] += area;
    }
    text << "TOP FACE courtyard area by reason (rear holds " << rear << " mm2):\n";
    for (const auto& [why, area] : top) text << "    " << area << " mm2 " << why << "\n";
}

}

std::string path_figures(const Kernel& kernel) {
    const Problem& problem = kernel.problem();
    const Placement& placement = kernel.placement();
    std::ostringstream text;
    text << std::fixed << std::setprecision(1);
    double weighted = 0;
    std::vector<char> on_path(problem.parts.size(), 0);
    for (const std::vector<std::size_t>& group : path_groups(problem)) {
        std::optional<Box> unit;
        std::size_t top = 0, rear = 0;
        for (const std::size_t part : group) {
            on_path[part] = 1;
            if (face_neutral(problem, part)) continue;
            (placement[part].face == Face::top ? top : rear) += 1;
            const Box gate = gate_at(problem, part, placement[part]);
            unit = unit ? united(*unit, gate) : gate;
        }
        text << "  path through " << problem.parts[group.front()].reference << ": " << group.size() << " parts, "
             << top << " on top, " << rear << " on the rear";
        if (unit) text << ", surface-mount parts span " << to_mm(unit->width()) << " x " << to_mm(unit->height()) << " mm";
        text << "\n";
        for (const PadGap& rule : problem.constraints.soft_gaps) {
            if (!rule.path || std::find(group.begin(), group.end(), rule.member) == group.end()) continue;
            const double gap = std::sqrt(static_cast<double>(
                squared_pad_gap(problem, rule, placement[rule.anchor], placement[rule.member])));
            weighted += to_mm(rule.track) * to_mm(static_cast<Nm>(gap));
            text << "    " << problem.parts[rule.anchor].reference << " -> " << problem.parts[rule.member].reference
                 << ": " << to_mm(static_cast<Nm>(gap)) << " mm pad to pad (reach " << to_mm(rule.reach)
                 << "), track " << std::setprecision(2) << to_mm(rule.track) << std::setprecision(1) << " mm, "
                 << (placement[rule.anchor].face == Face::top ? "top" : "rear") << "/"
                 << (placement[rule.member].face == Face::top ? "top" : "rear") << "\n";
        }
    }
    std::size_t touching = 0;
    const std::vector<Violation> found = kernel.violations();
    for (const Violation& violation : found)
        if (on_path[violation.part] || (violation.other < on_path.size() && on_path[violation.other])) ++touching;
    text << "  track times gap over every path link: " << std::setprecision(2) << weighted << " mm2; "
         << found.size() << " breaches on the board, " << touching << " of them at path parts\n";
    return text.str();
}

std::string squeeze_summary(const SqueezeReport& report) {
    std::size_t kept = 0, relocated = 0, pushed = 0, sunk = 0, freed = 0, ejected = 0, rehomed = 0;
    std::map<std::string, std::string> stops;
    for (const auto& attempt : report.attempts) {
        if (attempt.kept) {
            ++kept;
            relocated += attempt.relocated;
            pushed += attempt.pushed;
            sunk += attempt.sunk;
            freed += attempt.freed;
            ejected += attempt.ejected;
            rehomed += attempt.rehomed;
        } else {
            stops[attempt.scaled ? (attempt.along_x ? "width" : "height") : side_name(attempt.side)] = attempt.blocker;
        }
    }
    const double before = to_mm(report.before.width) * to_mm(report.before.height);
    const double after = to_mm(report.after.width) * to_mm(report.after.height);
    std::ostringstream text;
    text << "LAYOUT SQUEEZE: " << to_mm(report.before.width) << " x " << to_mm(report.before.height) << " mm to "
         << to_mm(report.after.width) << " x " << to_mm(report.after.height) << " mm, area " << before << " to "
         << after << " mm2 (" << stage_detail::percent * (after - before) / before << "%)\n"
         << "  routed airwire " << to_mm(report.routed_before) << " to " << to_mm(report.routed_after) << " mm\n"
         << "  " << kept << " of " << report.attempts.size() << " edge steps kept, " << relocated
         << " relocations, " << pushed << " pushes, " << sunk << " parts sunk to the rear, " << freed << " jams freed ("
         << ejected << " by moving neighbours aside in a chain, " << rehomed
         << " by re-seating the cluster elsewhere on the board)\n";
    for (const auto& [side, blocker] : stops) text << "  " << side << " stopped by " << blocker << "\n";
    text << "  " << report.fallen << " cluster steps taken toward the module before the edges moved\n";
    if (!report.tried.empty()) {
        text << "  best of " << report.tried.size() << " edge orders, areas mm2:";
        for (const double area : report.tried) text << " " << area;
        text << "\n";
    }
    return text.str();
}

namespace stage_detail {

std::string build_stage_report(const StageResult& result, const ModelBinding& binding, const Problem& held,
                               const Kernel& kernel, const SqueezeOptions& settings, const PcbModel& model,
                               const AdapterOptions& options) {
    std::ostringstream text;
    text << result.paths.report
         << "SAME FACE: " << result.faced
         << " parts held on the face of the pin they serve or of their heavy-current path (regulator loops, timing parts, heavy-current paths); "
         << result.unfaced << " could not be brought to that face\n"
         << "PROTECTION ORDER: " << result.order.met_after << " of " << result.order.wanted
         << " protection parts are the first part on their net after the connector pin and are held so; "
         << result.order.reseated << " were moved nearer to become so, and "
         << result.order.moved_back << " parts ahead of one were moved back\n"
         << "TALL PARTS: " << result.cleared << " clusters moved to give parts taller than the module's underside "
         << constants::tall_module_clearance.value << " mm from the module\n";
    append_plan_and_arrange_report(text, result);
    append_ownership_and_attract_report(text, result, binding, held, kernel, settings);
    append_balance_report(text, result);
    text << squeeze_summary(result.squeeze)
         << "RESEAT AFTER SQUEEZE: " << result.reseat.wanted << " parts had drifted from the pin they serve, "
         << result.reseat.seated << " reseated (" << result.reseat.to_rear << " to the rear, "
         << result.reseat.far_seated << " to the nearest room beyond the first search); preferences met "
         << result.reseat.met_before << " to " << result.reseat.met_after << "\n"
         << "TURNED ABOUT: " << result.turned
         << " two-pad parts turned half round where they stood, each because that shortened the wiring and broke no rule; airwire shorter by "
         << to_mm(result.turned_gain) << " mm\n"
         << "FACES: top " << binding.placement.size() - result.rear_before << " to "
         << binding.placement.size() - result.rear_after << ", rear " << result.rear_before << " to "
         << result.rear_after << "\n";
    append_edge_report(text, held, kernel);
    append_top_face_report(text, held, kernel);
    const PlacementIntegrityResult final_rules = check_placement_integrity(
        PcbCheckInput(result.model), result.model, options.intent);
    text << final_rules.summary(rules::Stage::layout);
    if (!final_rules.ok_at(rules::Stage::layout))
        throw LayoutError("layout: the final state breaches staged rules; not emitted\n" + result.convergence +
                          final_rules.summary(rules::Stage::layout));
    const std::vector<std::string> provenance = breach_provenance(
        check_placement_integrity(PcbCheckInput(model), model, options.intent), final_rules,
        "the placer", "the layout stage");
    if (!provenance.empty()) {
        text << "BREACH PROVENANCE (gate rules breached after the last step):\n";
        for (const std::string& line : provenance) text << "    " << line << "\n";
    }
    return text.str();
}

std::string build_density_report(const StageResult& result, const Problem& held, const Kernel& kernel,
                                 const AdapterOptions& options) {
    std::ostringstream density;
    density << density_report(held, kernel.placement(), options.density);
    if (result.spread.widest > 0)
        density << "OPENING: " << result.spread.closed_before << " gaps were closed in the placement handed over; "
                << result.spread.moved << " cluster moves opened them, and the outline was opened "
                << result.spread.rounds << " times by " << to_mm(result.spread.widest) << " mm a side, from "
                << to_mm(result.spread.before.width) << " x " << to_mm(result.spread.before.height) << " mm to "
                << to_mm(result.spread.after.width) << " x " << to_mm(result.spread.after.height)
                << " mm, before the squeeze closed it to " << to_mm(kernel.board().width) << " x "
                << to_mm(kernel.board().height) << " mm\n";
    return density.str();
}

}
}
