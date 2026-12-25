#include "layout_stage_internal.hpp"

namespace schgen::layout {
namespace {

Nm clearing_reach(const Problem& problem, std::size_t first, std::size_t second) {
    const auto need = [&](std::size_t part) {
        const Part& item = problem.parts[part];
        return item.access.value_or(0) + item.access_front.value_or(0) + item.plug_width.value_or(0);
    };
    return static_cast<Nm>(constants::wide_reach.value) + std::max(need(first), need(second));
}

std::pair<bool, bool> slide_axes(const Part& item, const Pose& pose) {
    if (!item.edge) return {true, true};
    const Point out = turned(item.edge->mouth_on(pose.face), pose.turn);
    return {out.y != 0, out.x != 0};
}

bool slide(Kernel& kernel, std::size_t part, Nm pitch, Nm reach, std::map<std::string, std::size_t>& blocked) {
    const Problem& problem = kernel.problem();
    const Pose from = kernel.placement()[part];
    const auto [along_x, along_y] = slide_axes(problem.parts[part], from);
    const std::size_t gaps = stage_detail::breach_count(kernel, Breach::connector_gap);
    for (Nm distance = pitch; distance <= reach; distance += pitch)
        for (const Nm sign : {Nm{1}, Nm{-1}})
            for (const bool x : {true, false}) {
                if ((x && !along_x) || (!x && !along_y)) continue;
                Pose pose = from;
                pose.at = shifted(from.at, x ? Point{sign * distance, 0} : Point{0, sign * distance});
                if (const auto found = kernel.rejection(part, pose)) {
                    const std::size_t other = found->part == part ? found->other : found->part;
                    ++blocked[std::string(breach_name(found->kind)) + " " +
                              (other < problem.parts.size() && other != part ? problem.parts[other].reference : "board")];
                    continue;
                }
                const Snapshot before = kernel.snapshot();
                if (!kernel.move(part, pose)) {
                    ++blocked["move refused"];
                    continue;
                }
                if (stage_detail::breach_count(kernel, Breach::connector_gap) < gaps) return true;
                ++blocked["gap not cleared"];
                kernel.restore(before);
            }
    return false;
}

bool slide_together(Kernel& kernel, std::size_t part, std::size_t other, Nm pitch, Nm reach,
                    std::map<std::string, std::size_t>& blocked) {
    const Problem& problem = kernel.problem();
    const std::vector<std::size_t> set = stage_detail::tied_parts(problem, part, other, true, true);
    if (set.size() == 1) return false;
    const auto [along_x, along_y] = slide_axes(problem.parts[part], kernel.placement()[part]);
    const std::size_t gaps = stage_detail::breach_count(kernel, Breach::connector_gap);
    for (Nm distance = pitch; distance <= reach; distance += pitch)
        for (const Nm sign : {Nm{1}, Nm{-1}})
            for (const bool x : {true, false}) {
                if ((x && !along_x) || (!x && !along_y)) continue;
                const Point by = x ? Point{sign * distance, 0} : Point{0, sign * distance};
                const Snapshot before = kernel.snapshot();
                if (!stage_detail::shift_part_set(kernel, set, by)) {
                    ++blocked["move refused"];
                    continue;
                }
                const auto stuck = std::find_if(set.begin(), set.end(),
                                                [&](std::size_t member) { return kernel.breach(member).has_value(); });
                if (stuck == set.end() && stage_detail::breach_count(kernel, Breach::connector_gap) < gaps) return true;
                if (stuck != set.end()) {
                    const Violation found = *kernel.breach(*stuck);
                    const std::size_t peer = found.part == *stuck ? found.other : found.part;
                    ++blocked[std::string(breach_name(found.kind)) + " " + problem.parts[*stuck].reference + "/" +
                              (peer != *stuck && peer < problem.parts.size() ? problem.parts[peer].reference : "board")];
                } else {
                    ++blocked["gap not cleared"];
                }
                kernel.restore(before);
            }
    return false;
}

bool push_chain_along(Kernel& kernel, std::size_t part, std::size_t rival, Point by, std::size_t gaps,
                      std::map<std::string, std::size_t>& blocked) {
    const Problem& problem = kernel.problem();
    const auto budget = static_cast<std::size_t>(constants::push_parts.value);
    std::vector<std::size_t> set{part};
    for (;;) {
        std::set<stage_detail::ViolationKey> known;
        for (const std::size_t member : set)
            for (const Violation& violation : kernel.breaches(member))
                known.insert(stage_detail::violation_key(violation));
        const Snapshot before = kernel.snapshot();
        if (!stage_detail::shift_part_set(kernel, set, by)) {
            ++blocked["move refused"];
            return false;
        }
        std::optional<Violation> fresh;
        for (std::size_t index = 0; !fresh && index < set.size(); ++index)
            for (const Violation& violation : kernel.breaches(set[index]))
                if (!known.count(stage_detail::violation_key(violation))) {
                    fresh = violation;
                    break;
                }
        if (!fresh && stage_detail::breach_count(kernel, Breach::connector_gap) < gaps) return true;
        kernel.restore(before);
        if (!fresh) {
            ++blocked["gap not cleared"];
            return false;
        }
        const bool leads = std::find(set.begin(), set.end(), fresh->part) != set.end();
        const std::size_t other = leads ? fresh->other : fresh->part;
        const bool member = std::find(set.begin(), set.end(), other) != set.end();
        if (member || other >= problem.parts.size() || other == rival || problem.parts[other].fixed ||
            problem.parts[other].corner || kernel.parked(other) || set.size() >= budget) {
            ++blocked[std::string(breach_name(fresh->kind)) + " " +
                      (!member && other < problem.parts.size() ? problem.parts[other].reference : "board")];
            return false;
        }
        set.push_back(other);
    }
}

bool push_along(Kernel& kernel, std::size_t part, std::size_t rival, Nm pitch, Nm reach,
                std::map<std::string, std::size_t>& blocked) {
    const auto [along_x, along_y] = slide_axes(kernel.problem().parts[part], kernel.placement()[part]);
    const std::size_t gaps = stage_detail::breach_count(kernel, Breach::connector_gap);
    for (Nm distance = pitch; distance <= reach; distance += pitch)
        for (const Nm sign : {Nm{1}, Nm{-1}})
            for (const bool x : {true, false}) {
                if ((x && !along_x) || (!x && !along_y)) continue;
                const Point by = x ? Point{sign * distance, 0} : Point{0, sign * distance};
                if (push_chain_along(kernel, part, rival, by, gaps, blocked)) return true;
            }
    return false;
}

std::vector<char> anchored_units(const Problem& problem, const Bundles& clusters) {
    std::vector<char> anchored(clusters.units.size(), 0);
    for (std::size_t unit = 0; unit < clusters.units.size(); ++unit)
        anchored[unit] = std::any_of(clusters.units[unit].begin(), clusters.units[unit].end(),
                                     [&](std::size_t part) { return problem.parts[part].fixed; });
    for (bool grown = true; grown;) {
        grown = false;
        for (const PadGap& tie : problem.constraints.pad_gaps) {
            const std::size_t one = clusters.unit_of[tie.anchor], two = clusters.unit_of[tie.member];
            if (anchored[one] == anchored[two]) continue;
            anchored[one] = anchored[two] = 1;
            grown = true;
        }
    }
    return anchored;
}

std::vector<char> tied_mask(const Problem& problem, std::size_t lead, std::size_t rival) {
    std::vector<char> mask(problem.parts.size(), 0);
    for (const std::size_t part : stage_detail::tied_parts(problem, lead, rival, false, false)) mask[part] = 1;
    return mask;
}

bool collect_gap_half_movers(const Kernel& kernel, const Bundles& clusters, const std::vector<char>& anchored,
                             std::size_t low_part, std::size_t high_part, bool along_x, Nm split, bool move_high,
                             std::vector<char>& moving, std::map<std::string, std::size_t>& blocked) {
    const Problem& problem = kernel.problem();
    moving.assign(problem.parts.size(), 0);
    bool held = false, any = false;
    const std::size_t low_unit = clusters.unit_of[low_part];
    const std::size_t high_unit = clusters.unit_of[high_part];
    const bool shared = low_unit == high_unit;
    const std::vector<char> with_low = shared ? tied_mask(problem, low_part, high_part) : std::vector<char>();
    const std::vector<char> with_high = shared ? tied_mask(problem, high_part, low_part) : std::vector<char>();
    for (std::size_t unit = 0; unit < clusters.units.size(); ++unit) {
        if (anchored[unit]) continue;
        const Box hull = hull_at(problem, kernel.placement(), clusters.units[unit]);
        const Nm centre = along_x ? (hull.x0 + hull.x1) / 2 : (hull.y0 + hull.y1) / 2;
        const bool high = unit == high_unit || (unit != low_unit && centre >= split);
        for (const std::size_t part : clusters.units[unit]) {
            bool above = high;
            if (shared && unit == high_unit) {
                const Box box = gate_at(problem, part, kernel.placement()[part]);
                const Nm middle = along_x ? (box.x0 + box.x1) / 2 : (box.y0 + box.y1) / 2;
                above = with_high[part] != with_low[part] ? with_high[part] != 0 : middle >= split;
            }
            if (above != move_high || problem.parts[part].corner) continue;
            held = held || problem.parts[part].fixed;
            moving[part] = 1;
            any = true;
        }
    }
    if (held || !any) {
        ++blocked[held ? "a fixed part is on the side to shift" : "nothing lies beyond the gap"];
        return false;
    }
    return true;
}

bool try_shift_gap_half(Kernel& kernel, const SqueezeOptions& settings, std::size_t first, std::size_t second,
                        const std::vector<char>& moving, bool along_x, bool move_high, Nm reach,
                        std::map<std::string, std::size_t>& blocked) {
    const Problem& problem = kernel.problem();
    const Side side = along_x ? (move_high ? Side::east : Side::west) : (move_high ? Side::south : Side::north);
    const Nm sign = move_high ? 1 : -1;
    for (Nm by = settings.first_step; by <= reach; by += settings.first_step) {
        const Snapshot before = kernel.snapshot();
        const std::vector<Violation> known = kernel.violations();
        const std::size_t illegal = known.size();
        if (!open_side(kernel, settings, side, by)) {
            ++blocked["the board could not be widened"];
            continue;
        }
        std::vector<Move> moves;
        for (std::size_t part = 0; part < problem.parts.size(); ++part) {
            if (problem.parts[part].corner) continue;
            Pose pose = before.placement[part];
            if (moving[part]) pose.at = shifted(pose.at, along_x ? Point{sign * by, 0} : Point{0, sign * by});
            if (pose != kernel.placement()[part]) moves.push_back({part, pose});
        }
        if (!kernel.force(moves)) {
            ++blocked["the shift was refused"];
        } else if (kernel.violations().size() >= illegal || stage_detail::adds_breach(known, kernel.violations())) {
            const auto found = kernel.violations();
            std::map<std::string, std::size_t> kinds;
            std::string sample;
            for (const Violation& violation : found) {
                if (++kinds[breach_name(violation.kind)] > 2) continue;
                sample += " " + stage_detail::format_breach_tag(problem, violation);
            }
            ++blocked["the shift by " + std::to_string(by / 1000000) + " mm " + (move_high ? "high" : "low") + " half left " +
                      std::to_string(found.size()) + " breaches of " + std::to_string(illegal) + ":" + sample];
        } else if (const auto a = kernel.rejection(first, kernel.placement()[first])) {
            ++blocked[std::string(breach_name(a->kind)) + " at " + problem.parts[first].reference];
        } else if (const auto b = kernel.rejection(second, kernel.placement()[second])) {
            ++blocked[std::string(breach_name(b->kind)) + " at " + problem.parts[second].reference];
        } else {
            return true;
        }
        kernel.restore(before);
    }
    return false;
}

bool open_gap(Kernel& kernel, const SqueezeOptions& settings, const Bundles& clusters, std::size_t first,
              std::size_t second, std::map<std::string, std::size_t>& blocked) {
    const Problem& problem = kernel.problem();
    const Box a = gate_at(problem, first, kernel.placement()[first]);
    const Box b = gate_at(problem, second, kernel.placement()[second]);
    const Nm dx = (b.x0 + b.x1) - (a.x0 + a.x1), dy = (b.y0 + b.y1) - (a.y0 + a.y1);
    const bool along_x = (dx < 0 ? -dx : dx) >= (dy < 0 ? -dy : dy);
    const Box& low = (along_x ? dx : dy) >= 0 ? a : b;
    const Box& high = (along_x ? dx : dy) >= 0 ? b : a;
    const Nm split = along_x ? (low.x1 + high.x0) / 2 : (low.y1 + high.y0) / 2;
    const Nm reach = clearing_reach(problem, first, second);
    const std::vector<char> anchored = anchored_units(problem, clusters);
    const std::size_t low_part = (along_x ? dx : dy) >= 0 ? first : second;
    const std::size_t high_part = (along_x ? dx : dy) >= 0 ? second : first;
    for (const bool move_high : {true, false}) {
        std::vector<char> moving;
        if (!collect_gap_half_movers(kernel, clusters, anchored, low_part, high_part, along_x, split, move_high,
                                     moving, blocked))
            continue;
        if (try_shift_gap_half(kernel, settings, first, second, moving, along_x, move_high, reach, blocked))
            return true;
    }
    return false;
}

void append_ranked_blockers(std::vector<RepairRow>& rows, const std::map<std::string, std::size_t>& blocked) {
    if (rows.empty()) return;
    const auto ranked = stage_detail::ranked_tally(blocked);
    for (std::size_t index = 0; index < ranked.size() && index < stage_detail::stuck_rows; ++index)
        rows.back().action += "; " + std::to_string(ranked[index].first) + " " + ranked[index].second;
}

bool try_gap_mover_pass(Kernel& kernel, const Violation& next, const char* level,
                        const std::function<std::string(std::size_t)>& action,
                        const std::function<bool(std::size_t, std::size_t, std::map<std::string, std::size_t>&)>& step,
                        std::vector<RepairRow>& rows) {
    const Problem& problem = kernel.problem();
    const std::string subject = problem.parts[next.part].reference + " / " + problem.parts[next.other].reference;
    const auto metric = [&] { return stage_detail::breach_count(kernel, Breach::connector_gap); };
    for (const std::size_t mover : {next.other, next.part}) {
        if (problem.parts[mover].fixed) continue;
        std::map<std::string, std::size_t> blocked;
        const std::size_t peer = mover == next.other ? next.part : next.other;
        const bool ok = stage_detail::run_repair_attempt(
            kernel, {level, "connector access and envelope", subject, action(mover)}, metric,
            [&] { return step(mover, peer, blocked); }, rows);
        if (!ok) append_ranked_blockers(rows, blocked);
        if (ok) return true;
    }
    return false;
}

void separate_gap_pair(Kernel& kernel, const SqueezeOptions& settings, const Bundles& clusters,
                       const Violation& next, std::vector<RepairRow>& rows) {
    const Problem& problem = kernel.problem();
    const std::string subject = problem.parts[next.part].reference + " / " + problem.parts[next.other].reference;
    const auto metric = [&] { return stage_detail::breach_count(kernel, Breach::connector_gap); };
    const auto attempt = [&](RepairRow row, const std::function<bool()>& step) {
        return stage_detail::run_repair_attempt(kernel, std::move(row), metric, step, rows);
    };
    const Nm reach = clearing_reach(problem, next.part, next.other);
    if (try_gap_mover_pass(kernel, next, "0",
                           [&](std::size_t m) { return "slide " + problem.parts[m].reference + " along its edge"; },
                           [&](std::size_t m, std::size_t, std::map<std::string, std::size_t>& blocked) {
                               return slide(kernel, m, settings.pitch, reach, blocked);
                           }, rows))
        return;
    if (try_gap_mover_pass(kernel, next, "1",
                           [&](std::size_t m) { return "slide " + problem.parts[m].reference + " with the parts tied to it"; },
                           [&](std::size_t m, std::size_t p, std::map<std::string, std::size_t>& blocked) {
                               return slide_together(kernel, m, p, settings.pitch, reach, blocked);
                           }, rows))
        return;
    if (try_gap_mover_pass(kernel, next, "2",
                           [&](std::size_t m) { return "push " + problem.parts[m].reference + " along its edge with the parts in its way"; },
                           [&](std::size_t m, std::size_t p, std::map<std::string, std::size_t>& blocked) {
                               return push_along(kernel, m, p, settings.pitch, reach, blocked);
                           }, rows))
        return;
    for (const std::size_t mover : {next.other, next.part}) {
        if (problem.parts[mover].edge || problem.parts[mover].fixed) continue;
        if (stage_detail::try_rehome_or_widen_cluster(kernel, settings, "connector access and envelope", subject,
                                                      problem.parts[mover].reference,
                                                      clusters.units[clusters.unit_of[mover]], metric, rows))
            return;
    }
    std::map<std::string, std::size_t> blocked;
    if (!attempt({"4", "connector access and envelope", subject, "open the board between them and shift everything beyond the gap"},
                 [&] { return open_gap(kernel, settings, clusters, next.part, next.other, blocked); }) &&
        !rows.empty()) {
        for (const auto& [reason, count] : blocked)
            rows.back().action += "; " + std::to_string(count) + " " + reason;
    }
}

std::vector<RepairRow> separate_pass(Kernel& kernel, const SqueezeOptions& settings, const Bundles& clusters) {
    std::vector<RepairRow> rows;
    std::set<std::pair<std::size_t, std::size_t>> seen;
    for (;;) {
        std::optional<Violation> next;
        for (const Violation& violation : kernel.violations())
            if (violation.kind == Breach::connector_gap &&
                seen.insert({std::min(violation.part, violation.other), std::max(violation.part, violation.other)}).second) {
                next = violation;
                break;
            }
        if (!next) break;
        separate_gap_pair(kernel, settings, clusters, *next, rows);
    }
    return rows;
}

}

std::vector<RepairRow> separate_connectors(Kernel& kernel, const SqueezeOptions& settings, const Bundles& clusters) {
    std::vector<RepairRow> rows;
    for (bool moved = true; moved && stage_detail::breach_count(kernel, Breach::connector_gap) > 0;) {
        const std::vector<RepairRow> pass = separate_pass(kernel, settings, clusters);
        moved = std::any_of(pass.begin(), pass.end(), [](const RepairRow& row) { return row.kept; });
        rows.insert(rows.end(), pass.begin(), pass.end());
    }
    return rows;
}

}
