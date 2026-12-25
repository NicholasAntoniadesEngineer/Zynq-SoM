#include "layout_path_unit_internal.hpp"

namespace schgen::layout {
namespace path_unit_detail {
namespace {

void build_ownership_maps(UnitState& state) {
    const Problem& problem = state.shared.problem;
    const std::size_t count = state.shared.count;
    state.own.assign(count, 0);
    state.holder.assign(count, count);
    if (problem.ownership.empty()) return;
    for (std::size_t part = 0; part < count; ++part) {
        if (state.shared.member[part]) continue;
        std::size_t at = part;
        for (std::size_t depth = 0; depth < count && problem.ownership[at].owner; ++depth) {
            at = *problem.ownership[at].owner;
            if (state.shared.member[at]) {
                state.own[part] = state.in_group[at];
                state.holder[part] = at;
                break;
            }
        }
    }
}

bool cut_one_cross_edge_link(UnitState& state, std::size_t first_end, std::size_t second_end) {
    const Problem& problem = state.shared.problem;
    const Kernel& kernel = state.shared.kernel;
    const std::size_t count = state.shared.count;
    const auto& own_rules = state.item.rules;
    const Side from = nearest_side(kernel.board(), gate_at(problem, first_end, kernel.placement()[first_end]));
    const Side to = nearest_side(kernel.board(), gate_at(problem, second_end, kernel.placement()[second_end]));
    if (from == to) return false;
    std::vector<std::optional<std::size_t>> via(count);
    std::vector<char> reached(count, 0);
    std::deque<std::size_t> queue{first_end};
    reached[first_end] = 1;
    while (!queue.empty()) {
        const std::size_t at = queue.front();
        queue.pop_front();
        for (std::size_t index = 0; index < own_rules.size(); ++index) {
            const PadGap& rule = *own_rules[index];
            if (state.cut_rule[index] || rule.track == 0 || (rule.anchor != at && rule.member != at)) continue;
            const std::size_t next = other_end(rule, at);
            if (reached[next] || (!state.shared.member[next] && next != second_end)) continue;
            reached[next] = 1;
            via[next] = index;
            queue.push_back(next);
        }
    }
    if (!reached[second_end]) return false;
    std::optional<std::size_t> narrowest;
    for (std::size_t at = second_end; via[at];) {
        const std::size_t index = *via[at];
        if (!protected_heavy_link(problem, *own_rules[index]) &&
            (!narrowest || own_rules[index]->track < own_rules[*narrowest]->track))
            narrowest = index;
        at = other_end(*own_rules[index], at);
    }
    if (!narrowest) return false;
    state.cut_rule[*narrowest] = 1;
    state.cuts += "    cut " + problem.parts[own_rules[*narrowest]->anchor].reference + " -> " +
                  problem.parts[own_rules[*narrowest]->member].reference + ": the narrowest track (" +
                  millimetres(own_rules[*narrowest]->track) + ") between " + problem.parts[first_end].reference +
                  " on the " + side_name(from) + " edge and " + problem.parts[second_end].reference + " on the " +
                  side_name(to) + " edge\n";
    return true;
}

void cut_cross_edge_links(UnitState& state) {
    std::vector<std::size_t> ends;
    for (const std::size_t part : state.item.group)
        if (!state.shared.member[part]) ends.push_back(part);
    for (bool cutting = true; cutting;) {
        cutting = false;
        for (std::size_t first = 0; first < ends.size() && !cutting; ++first)
            for (std::size_t second = first + 1; second < ends.size() && !cutting; ++second)
                if (cut_one_cross_edge_link(state, ends[first], ends[second])) cutting = true;
    }
}

bool check_final_unit_breaches(UnitState& state, const std::string& lead) {
    const Problem& problem = state.shared.problem;
    std::string blocked;
    std::size_t blocking_count = 0;
    for (const Violation& violation : unit_breaches(state)) {
        if (violation.kind == Breach::dispersion) {
            const std::string& group_name = problem.parts[violation.part].group;
            state.dispersed.insert(group_name);
            if (state.item.allow_exile && group_name != lead && !state.exiled.count(group_name) &&
                subsystem_has_exilable(state, group_name)) {
                ++blocking_count;
                blocked += (blocked.empty() ? " " : ", ") + std::string(breach_name(violation.kind)) + " at " +
                           problem.parts[violation.part].reference;
            }
            continue;
        }
        ++blocking_count;
        const std::size_t mover = state.unit[violation.part] ? violation.other : violation.part;
        if (mover >= state.shared.count || state.unit[mover]) {
            blocked += (blocked.empty() ? " " : ", ") + std::string(breach_name(violation.kind)) + " at " +
                       problem.parts[violation.part].reference;
        } else {
            blocked += (blocked.empty() ? " " : ", ") + problem.parts[mover].reference + " (" +
                       breach_name(violation.kind) + ")";
        }
    }
    if (blocking_count > 0) {
        state.failed = std::to_string(blocking_count) +
                       " breaches at the composed unit that no part could step aside from:" + blocked;
        return false;
    }
    return true;
}

bool compose_unit(UnitState& state) {
    state.shared.trial_kernel.restore(state.before);
    state.cursor = &state.shared.trial_kernel;
    state.failed.clear();
    state.order_text.clear();
    state.sensed_with.clear();
    state.dispersed.clear();
    state.group_relaxed_parts.clear();
    if (!lift_unit_parts_and_taps(state)) return false;
    if (!seat_protection_leads(state)) return false;
    const std::string lead = lead_group_of(state);
    if (!compose_unit_order(state, lead)) return false;
    refine_unit_rounds(state);
    if (!apply_unit_to_kernel(state)) return false;
    resolve_unit_breaches(state);
    return check_final_unit_breaches(state, lead);
}

bool run_unit_with_exile(UnitState& state) {
    for (;;) {
        if (compose_unit(state)) return true;
        if (!state.item.allow_exile) return false;
        const std::string lead = lead_group_of(state);
        bool widened = false;
        for (const std::string& subsystem : state.dispersed) {
            if (subsystem == lead) continue;
            if (subsystem_has_exilable(state, subsystem) && state.exiled.insert(subsystem).second) widened = true;
        }
        if (!widened) return false;
    }
}

std::string exile_cut_line(const UnitState& state, const PadGap* rule) {
    const Problem& problem = state.shared.problem;
    const std::string pair = problem.parts[rule->anchor].reference + " -> " + problem.parts[rule->member].reference;
    const std::size_t away =
        (state.shared.member[rule->member] && state.exiled.count(problem.parts[rule->member].group)) ? rule->member
                                                                                                     : rule->anchor;
    return "    cut " + pair + ": " + problem.parts[away].reference + " is held to its own subsystem (" +
           problem.parts[away].group + ") by the spread allowed to a subsystem, so it stays where that subsystem placed it\n";
}

std::string format_unit_links(UnitState& state, bool placed_unit, PathSeating& seating,
                              std::vector<const PadGap*>& deferred_rules) {
    const Problem& problem = state.shared.problem;
    std::ostringstream links;
    links << std::fixed << std::setprecision(1);
    for (std::size_t index = 0; index < state.item.rules.size(); ++index) {
        const PadGap* rule = state.item.rules[index];
        const std::string pair = problem.parts[rule->anchor].reference + " -> " + problem.parts[rule->member].reference;
        if (!rule_active(state, index)) {
            if (state.cut_rule[index]) {
                if (placed_unit) seating.cut.emplace_back(rule->anchor, rule->member);
                continue;
            }
            const bool ex_a = state.shared.member[rule->anchor] && state.exiled.count(problem.parts[rule->anchor].group);
            const bool ex_m = state.shared.member[rule->member] && state.exiled.count(problem.parts[rule->member].group);
            if (placed_unit && ((ex_a && ex_m) || protected_heavy_link(problem, *rule))) {
                deferred_rules.push_back(rule);
                continue;
            }
            if (placed_unit) seating.cut.emplace_back(rule->anchor, rule->member);
            state.cuts += exile_cut_line(state, rule);
            continue;
        }
        if (state.cursor->parked(rule->anchor) || state.cursor->parked(rule->member)) {
            links << "    " << pair << ": not seated\n";
            continue;
        }
        const double gap = std::sqrt(static_cast<double>(
            squared_pad_gap(problem, *rule, state.cursor->placement()[rule->anchor], state.cursor->placement()[rule->member])));
        links << "    " << pair << ": " << to_mm(static_cast<Nm>(gap)) << " mm pad to pad"
              << (gap > static_cast<double>(rule->reach) ? " (over its reach of " : " (reach ") << to_mm(rule->reach)
              << " mm)";
        const auto gave =
            rule->track > 0 && state.sensed_with.count(rule->member) && state.sensed_with.count(rule->anchor)
                ? state.sensed_with.find(rule->member)
                : state.sensed_with.end();
        if (gap > static_cast<double>(rule->reach) && gave != state.sensed_with.end())
            links << "; " << to_mm(static_cast<Nm>(gap - static_cast<double>(rule->reach)))
                  << " mm beyond its reach, composed with the sense reach of "
                  << problem.parts[gave->second].reference << " put first";
        else if (gap > static_cast<double>(rule->reach) && state.refused_at.count(rule->member))
            links << "; seats nearer refused most often by" << state.refused_at[rule->member];
        links << "\n";
    }
    return links.str();
}

void enqueue_deferred_components(UnitState& state, const std::vector<const PadGap*>& deferred_rules,
                                 std::deque<PathWork>& work, PathSeating& seating) {
    const Problem& problem = state.shared.problem;
    for (PathWork& sub : components_of_rules(state.shared.count, deferred_rules, false, true)) {
        const bool has_protected = std::any_of(sub.rules.begin(), sub.rules.end(), [&](const PadGap* rule) {
            return protected_heavy_link(problem, *rule);
        });
        if (has_protected && sub.rules.size() < state.item.rules.size()) {
            work.push_back(std::move(sub));
            continue;
        }
        for (const PadGap* rule : sub.rules) {
            seating.cut.emplace_back(rule->anchor, rule->member);
            state.cuts += exile_cut_line(state, rule);
        }
    }
}

void handle_unplaced_unit(UnitState& state, const std::string& name, const std::string& link_report,
                          std::deque<PathWork>& work, PathSeating& seating, std::ostringstream& text) {
    const Problem& problem = state.shared.problem;
    Kernel& kernel = state.shared.kernel;
    if (state.item.allow_fallback) {
        std::vector<const PadGap*> protected_rules;
        for (std::size_t index = 0; index < state.item.rules.size(); ++index)
            if (!state.cut_rule[index] && protected_heavy_link(problem, *state.item.rules[index]))
                protected_rules.push_back(state.item.rules[index]);
        if (!protected_rules.empty() && protected_rules.size() < state.item.rules.size()) {
            for (std::size_t index = 0; index < state.item.rules.size(); ++index)
                if (!protected_heavy_link(problem, *state.item.rules[index])) {
                    const PadGap* rule = state.item.rules[index];
                    seating.cut.emplace_back(rule->anchor, rule->member);
                    state.cuts += "    cut " + problem.parts[rule->anchor].reference + " -> " +
                                  problem.parts[rule->member].reference +
                                  ": isolating protected heavy-current link after path composition failed\n";
                }
            for (PathWork& sub : components_of_rules(state.shared.count, protected_rules, false, false))
                work.push_back(std::move(sub));
            state.cursor = &kernel;
            kernel.restore(state.before);
            text << state.cuts;
            return;
        }
    }
    state.cursor = &kernel;
    kernel.restore(state.before);
    text << "  LEFT path through " << name << " where it was handed over: " << state.failed << "\n"
         << state.cuts << "  as composed when it was given up:\n"
         << link_report;
}

void process_path_work(const UnitShared& shared, const PathWork& item, std::deque<PathWork>& work,
                       PathSeating& seating, std::ostringstream& text) {
    const Problem& problem = shared.problem;
    const std::size_t count = shared.count;
    UnitState state{shared, item};
    state.face = path_face(problem, shared.kernel.placement(), item.group);
    state.in_group.assign(count, 0);
    for (const std::size_t part : item.group) state.in_group[part] = 1;
    state.floor = std::numeric_limits<Nm>::max();
    for (const PadGap* rule : item.rules)
        if (rule->track > 0) state.floor = std::min(state.floor, rule->track);
    if (state.floor == std::numeric_limits<Nm>::max()) state.floor = 1;
    build_ownership_maps(state);
    const std::string name = problem.parts[item.group.front()].reference;
    state.cut_rule.assign(item.rules.size(), 0);
    cut_cross_edge_links(state);
    for (const std::size_t part : item.group)
        if (shared.member[part]) ++state.share[problem.parts[part].group];
    state.before = shared.kernel.snapshot();
    state.cursor = &shared.kernel;
    state.seated.assign(count, 0);
    state.unit.assign(count, 0);
    state.kept_own.assign(count, 0);
    const bool placed_unit = run_unit_with_exile(state);
    std::vector<const PadGap*> deferred_rules;
    const std::string link_report = format_unit_links(state, placed_unit, seating, deferred_rules);
    if (placed_unit && !deferred_rules.empty()) enqueue_deferred_components(state, deferred_rules, work, seating);
    if (!placed_unit) {
        handle_unplaced_unit(state, name, link_report, work, seating, text);
        return;
    }
    for (const std::size_t p : state.group_relaxed_parts)
        if (std::find(seating.relaxed_parts.begin(), seating.relaxed_parts.end(), p) == seating.relaxed_parts.end())
            seating.relaxed_parts.push_back(p);
    text << "  path through " << name << " (" << item.group.size() << " parts) on the "
         << (state.face == Face::top ? "top" : "rear") << " face, composed in the order " << state.order_text << "\n"
         << state.cuts << link_report;
}

}
}

PathSeating seat_path_units(Kernel& kernel, const SqueezeOptions& settings) {
    PathSeating seating;
    const Problem& problem = kernel.problem();
    const std::size_t count = problem.parts.size();
    std::vector<const PadGap*> rules;
    std::vector<char> member(count, 0);
    for (const PadGap& rule : problem.constraints.soft_gaps)
        if (rule.path) {
            rules.push_back(&rule);
            member[rule.member] = 1;
            if (!path_unit_detail::stays(problem.parts[rule.anchor])) member[rule.anchor] = 1;
        }
    if (rules.empty()) return seating;
    const Bundles clusters = bundle(problem);
    const std::vector<std::vector<std::size_t>> groups = path_groups(problem);
    const std::vector<NetOrder> orders = net_orders_of(problem);
    std::vector<char> protecting(count, 0);
    for (const NetOrder& rule : orders) protecting[rule.lead] = 1;
    const Nm pitch = settings.pitch;
    const Nm farthest = static_cast<Nm>(constants::wide_reach.value);
    const auto slides = static_cast<int>(constants::unit_slides.value);
    const Nm slide_pitch = static_cast<Nm>(constants::far_pitch.value);
    std::ostringstream text;
    text << std::fixed << std::setprecision(1);
    text << "HEAVY-CURRENT PATHS: " << rules.size() << " links in " << groups.size()
         << " paths, each composed as one unit on a cleared board and set in: its surface-mount parts on one face "
            "(the face any part is held to, else the face holding more of their courtyard area as handed over, top on a "
            "tie); composed outward from the parts that stay in place, the link whose current needs the widest track "
            "first, each part at the seat that first keeps every link within its reach and then shortens the "
            "track-weighted links; the parts each part owns seated by rule beside it; parts of the board in the way "
            "step aside. A path held at connectors on different edges is cut at the link whose current needs the "
            "narrowest track between them; a part its own subsystem's spread holds elsewhere leaves the unit with the "
            "links that join it\n";
    Problem trial_problem = problem;
    trial_problem.rules.dispersion_limit = std::numeric_limits<double>::infinity();
    Kernel trial_kernel(trial_problem, kernel.placement());
    const path_unit_detail::UnitShared shared{
        problem, settings, count, clusters, orders, member, protecting, pitch, farthest, slides, slide_pitch,
        seat_ring(pitch, static_cast<Nm>(constants::aside_reach.value), {0, 0}),
        seat_ring(slide_pitch, farthest, {0, 0}),
        seat_ring(slide_pitch, static_cast<Nm>(constants::ring_limit.value), {0, 0}),
        kernel, trial_kernel};
    std::deque<path_unit_detail::PathWork> work;
    for (const std::vector<std::size_t>& group : groups) {
        std::vector<char> in_group(count, 0);
        for (const std::size_t part : group) in_group[part] = 1;
        std::vector<const PadGap*> own_rules;
        for (const PadGap* rule : rules)
            if (in_group[rule->member]) own_rules.push_back(rule);
        work.push_back({group, std::move(own_rules), true, true});
    }
    while (!work.empty()) {
        const path_unit_detail::PathWork item = std::move(work.front());
        work.pop_front();
        path_unit_detail::process_path_work(shared, item, work, seating, text);
    }
    seating.report = text.str();
    return seating;
}

}
