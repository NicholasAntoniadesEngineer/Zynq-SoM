#include "layout_stage_internal.hpp"

namespace schgen::layout {
namespace {

void reconstruct_warm_owner_part(Kernel& kernel, const Problem& problem, const SqueezeOptions& settings,
                                 std::size_t part, std::string& convergence) {
    std::vector<char> alone(problem.parts.size(), 0);
    const std::size_t owner = *problem.ownership[part].owner;
    for (std::size_t sibling = 0; sibling < alone.size(); ++sibling)
        alone[sibling] = sibling == part || (problem.ownership[sibling].owner && *problem.ownership[sibling].owner == owner);
    const Snapshot held = kernel.snapshot();
    const std::size_t breaches = kernel.violations().size();
    park_owned(kernel, alone);
    const ConstructReport rebuilt = construct_owned(
        kernel, settings.pitch, static_cast<Nm>(constants::construct_reach.value), false, &alone);
    if (rebuilt.unseated.empty() && kernel.violations().size() < breaches) return;
    kernel.restore(held);
    const Bundles clusters = bundle(problem);
    const std::vector<std::size_t>& cluster = clusters.units[clusters.unit_of[owner]];
    park_owned(kernel, alone);
    const Snapshot lifted = kernel.snapshot();
    const auto rebuilt_whole = [&] {
        if (!rehome(kernel, cluster)) return false;
        const ConstructReport again = construct_owned(
            kernel, settings.pitch, static_cast<Nm>(constants::construct_reach.value), false, &alone);
        return again.unseated.empty() && kernel.violations().size() < breaches;
    };
    bool moved_whole = rebuilt_whole();
    for (const Side side : {Side::east, Side::south, Side::west, Side::north}) {
        if (moved_whole) break;
        kernel.restore(lifted);
        const Box hull = hull_at(problem, kernel.placement(), cluster);
        moved_whole = widen(kernel, settings, side, std::max(hull.width(), hull.height())) && rebuilt_whole();
    }
    if (moved_whole) {
        convergence += "WARM START: " + problem.parts[owner].reference + " moved with the parts it owns to make room for them" +
                       (kernel.board().width != held.board.width || kernel.board().height != held.board.height
                            ? ", the outline opened for it"
                            : "") +
                       "\n";
        return;
    }
    for (const std::string& cause : rebuilt.causes) convergence += "WARM START: " + cause + "\n";
    kernel.restore(held);
}

void run_warm_repair_rounds(Kernel& kernel, const Problem& problem, const SqueezeOptions& settings,
                            StageResult& result) {
    for (std::size_t round = 0; round < static_cast<std::size_t>(constants::repair_rounds.value); ++round) {
        const std::size_t before = kernel.violations().size() + start_debt(kernel);
        std::size_t inherited = 0;
        const Bundles clusters = bundle(problem);
        for (std::vector<RepairRow> rows : {
                 separate_connectors(kernel, settings, clusters),
                 stage_detail::repair_inherited(kernel, settings, clusters, inherited),
                 stage_detail::legalise_rest(kernel, settings),
                 stage_detail::clear_plug_paths(kernel, settings, clusters),
                 seat_taps(kernel, settings),
             })
            result.repairs.insert(result.repairs.end(), rows.begin(), rows.end());
        std::vector<char> reseat(problem.parts.size(), 0);
        for (const Violation& violation : kernel.violations())
            for (const std::size_t part : {violation.part, violation.other})
                if (part < reseat.size() && !problem.ownership.empty() && problem.ownership[part].owner)
                    reseat[part] = 1;
        for (std::size_t part = 0; part < reseat.size(); ++part)
            if (reseat[part]) reconstruct_warm_owner_part(kernel, problem, settings, part, result.convergence);
        const std::size_t after = kernel.violations().size() + start_debt(kernel);
        if (after == 0 || after >= before) break;
    }
}

std::string build_warm_report(const Kernel& kernel, const Problem& problem, const Placement& placement,
                              const std::vector<Violation>& breached, std::size_t debt,
                              const std::vector<std::pair<std::size_t, std::size_t>>& cut,
                              const std::string& convergence) {
    std::vector<std::string> moved;
    for (std::size_t part = 0; part < placement.size(); ++part)
        if (kernel.placement()[part] != placement[part]) moved.push_back(problem.parts[part].reference);
    std::ostringstream text;
    text << "WARM START: the saved placement of " << placement.size() << " parts checked against the current rules: "
         << breached.size() << " breaches and " << debt << " staged rules unmet; " << cut.size()
         << " heavy-current links cut in the saved placement stay cut; " << moved.size() << " parts moved";
    for (std::size_t index = 0; index < moved.size(); ++index) text << (index == 0 ? ": " : ", ") << moved[index];
    text << "\n";
    const std::vector<Violation> left = kernel.violations();
    const std::size_t owed = start_debt(kernel);
    if (!left.empty() || owed > 0) {
        text << "WARM START: " << left.size() << " breaches and " << owed << " staged rules left:";
        for (std::size_t index = 0;
             index < left.size() && index < static_cast<std::size_t>(constants::mismatches_named.value); ++index)
            text << " " << breach_name(left[index].kind) << ":" << problem.parts[left[index].part].reference
                 << (left[index].other < problem.parts.size() && left[index].other != left[index].part
                         ? "/" + problem.parts[left[index].other].reference
                         : std::string());
        throw LayoutError("layout: " + text.str() + "\n" + convergence);
    }
    return text.str();
}

}

std::vector<std::string> placement_mismatches(const Problem& current, const Problem& saved, const Placement& placement) {
    std::vector<std::string> found;
    const auto note = [&](const std::string& line) {
        if (found.size() < static_cast<std::size_t>(constants::mismatches_named.value)) found.push_back(line);
    };
    if (saved.parts.size() != current.parts.size() || placement.size() != current.parts.size())
        note("the saved placement has " + std::to_string(saved.parts.size()) + " parts and " +
             std::to_string(placement.size()) + " poses, the board " + std::to_string(current.parts.size()) + " parts");
    if (saved.nets.size() != current.nets.size())
        note("the saved placement has " + std::to_string(saved.nets.size()) + " nets, the board " +
             std::to_string(current.nets.size()));
    for (std::size_t net = 0; net < std::min(saved.nets.size(), current.nets.size()); ++net)
        if (saved.nets[net].name != current.nets[net].name)
            note("net " + std::to_string(net) + " is " + saved.nets[net].name + " saved and " +
                 current.nets[net].name + " now");
    const auto net_name = [](const Problem& problem, int net) {
        return net == no_net ? std::string("no net") : problem.nets[static_cast<std::size_t>(net)].name;
    };
    for (std::size_t part = 0; part < std::min(saved.parts.size(), current.parts.size()); ++part) {
        const Part& was = saved.parts[part];
        const Part& now = current.parts[part];
        if (was.reference != now.reference || was.footprint_name != now.footprint_name) {
            note("part " + std::to_string(part) + " is " + was.reference + " (" + was.footprint_name +
                 ") saved and " + now.reference + " (" + now.footprint_name + ") now");
            continue;
        }
        const std::vector<PadShape>& saved_pads = saved.footprints[was.footprint].top.pads;
        const std::vector<PadShape>& pads = current.footprints[now.footprint].top.pads;
        if (saved_pads.size() != pads.size()) {
            note(now.reference + " has " + std::to_string(saved_pads.size()) + " pads saved and " +
                 std::to_string(pads.size()) + " now");
            continue;
        }
        for (std::size_t pad = 0; pad < pads.size(); ++pad)
            if (saved_pads[pad].name != pads[pad].name ||
                net_name(saved, was.pad_nets[pad]) != net_name(current, now.pad_nets[pad]))
                note(now.reference + "." + pads[pad].name + " is on " + net_name(saved, was.pad_nets[pad]) +
                     " saved and on " + net_name(current, now.pad_nets[pad]) + " now");
    }
    return found;
}

LaidProblem warm_problem(const Problem& stated, const Placement& handed, const Problem& saved,
                         const Placement& placement) {
    const std::vector<std::string> mismatched = placement_mismatches(stated, saved, placement);
    if (!mismatched.empty()) {
        std::string text = "layout: the saved placement does not match the board it is to start:";
        for (const std::string& line : mismatched) text += "\n  " + line;
        throw LayoutError(text);
    }
    std::vector<std::pair<std::size_t, std::size_t>> cut;
    for (const PadGap& rule : stated.constraints.soft_gaps)
        if (rule.path && std::none_of(saved.constraints.soft_gaps.begin(), saved.constraints.soft_gaps.end(),
                                      [&](const PadGap& kept) {
                                          return kept.path && kept.anchor == rule.anchor && kept.member == rule.member;
                                      }))
            cut.emplace_back(rule.anchor, rule.member);
    Problem problem = without_cut(stated, cut);
    for (PadGap& rule : problem.constraints.pad_gaps) {
        if (!rule.derived || !rule.rigid) continue;
        const Nm was = std::max(rule.reach, pad_gap_length(problem, rule, handed));
        const Nm now = std::max(rule.reach, pad_gap_length(problem, rule, placement));
        rule.limit = rule.limit - was + now;
    }
    problem.board = saved.board;
    Kernel kernel(problem, placement);
    kernel.set_board(saved.board);
    StageResult result;
    result.rear_before = stage_detail::count_rear_parts(placement);
    const SqueezeOptions settings = default_squeeze();
    const std::vector<Violation> breached = kernel.violations();
    const std::size_t debt = start_debt(kernel);
    if (!breached.empty() || debt > 0) run_warm_repair_rounds(kernel, problem, settings, result);
    const std::string summary = build_warm_report(kernel, problem, placement, breached, debt, cut, result.convergence);
    stage_detail::sync_relaxed_pad_gaps(kernel, problem);
    result.convergence = summary + result.convergence;
    result.paths.report = summary;
    result.paths.cut = cut;
    return {std::move(result), problem, kernel.placement(), kernel.board()};
}

}
