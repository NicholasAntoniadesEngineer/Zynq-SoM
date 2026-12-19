#include "schgen/layout_stage.hpp"

#include "schgen/placement_integrity.hpp"
#include "schgen/layout_json.hpp"
#include "schgen/json.hpp"

#include <functional>
#include <future>
#include <iomanip>
#include <optional>
#include <cmath>
#include <algorithm>
#include <map>
#include <set>
#include <sstream>
#include <tuple>

namespace schgen::layout {

std::vector<RepairRow> seat_taps(Kernel& kernel, const SqueezeOptions& settings);

namespace {

inline constexpr double percent = 100;
inline constexpr std::size_t straggler_rows = 12;
inline constexpr std::size_t stuck_rows = 4;
constexpr NamedConstant reface_tries{"reface_tries", 24, "seats", "policy",
    "most legal opposite-face seats tried for an anchor in reface or Level-4 tree flip before giving up"};

std::vector<Box> ordered(std::vector<Box> boxes) {
    std::sort(boxes.begin(), boxes.end(), [](const Box& a, const Box& b) {
        return std::tie(a.x0, a.y0, a.x1, a.y1) < std::tie(b.x0, b.y0, b.x1, b.y1);
    });
    return boxes;
}

std::string stranded_taps(const Kernel& kernel) {
    std::string names;
    for (const Tap& rule : kernel.problem().constraints.taps)
        if (kernel.parked(rule.part)) names += " " + kernel.problem().parts[rule.part].reference;
    for (const Violation& violation : kernel.violations())
        if (violation.kind == Breach::stub) names += " " + kernel.problem().parts[violation.part].reference;
    return names;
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
        text << "  path through " << problem.parts[group.front()].reference << ": " << group.size() << " parts, " << top << " on top, " << rear << " on the rear";
        if (unit) text << ", surface-mount parts span " << to_mm(unit->width()) << " x " << to_mm(unit->height()) << " mm";
        text << "\n";
        for (const PadGap& rule : problem.constraints.soft_gaps) {
            if (!rule.path || std::find(group.begin(), group.end(), rule.member) == group.end()) continue;
            const double gap = std::sqrt(static_cast<double>(squared_pad_gap(problem, rule, placement[rule.anchor], placement[rule.member])));
            weighted += to_mm(rule.track) * to_mm(static_cast<Nm>(gap));
            text << "    " << problem.parts[rule.anchor].reference << " -> " << problem.parts[rule.member].reference << ": " << to_mm(static_cast<Nm>(gap))
                 << " mm pad to pad (reach " << to_mm(rule.reach) << "), track " << std::setprecision(2) << to_mm(rule.track) << std::setprecision(1) << " mm, "
                 << (placement[rule.anchor].face == Face::top ? "top" : "rear") << "/" << (placement[rule.member].face == Face::top ? "top" : "rear") << "\n";
        }
    }
    std::size_t touching = 0;
    const std::vector<Violation> found = kernel.violations();
    for (const Violation& violation : found)
        if (on_path[violation.part] || (violation.other < on_path.size() && on_path[violation.other])) ++touching;
    text << "  track times gap over every path link: " << std::setprecision(2) << weighted << " mm2; " << found.size() << " breaches on the board, "
         << touching << " of them at path parts\n";
    return text.str();
}

namespace {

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

bool adds_breach(const std::vector<Violation>& before, const std::vector<Violation>& after) {
    const auto key = [](const Violation& violation) {
        return std::make_tuple(static_cast<int>(violation.kind), std::min(violation.part, violation.other),
                               std::max(violation.part, violation.other));
    };
    std::set<std::tuple<int, std::size_t, std::size_t>> known;
    for (const Violation& violation : before) known.insert(key(violation));
    return std::any_of(after.begin(), after.end(), [&](const Violation& violation) { return !known.count(key(violation)); });
}

std::string added_breach(const Kernel& kernel, const std::vector<Violation>& before, const std::vector<Violation>& after) {
    const auto key = [](const Violation& violation) {
        return std::make_tuple(static_cast<int>(violation.kind), std::min(violation.part, violation.other),
                               std::max(violation.part, violation.other));
    };
    std::set<std::tuple<int, std::size_t, std::size_t>> known;
    for (const Violation& violation : before) known.insert(key(violation));
    const auto& parts = kernel.problem().parts;
    for (const Violation& violation : after)
        if (!known.count(key(violation)))
            return std::string(breach_name(violation.kind)) + " " + parts[violation.part].reference +
                   (violation.other != violation.part && violation.other < parts.size() ? " / " + parts[violation.other].reference : "");
    return {};
}

bool flip_set(Kernel& kernel, std::size_t anchor) {
    const Problem& problem = kernel.problem();
    const Face to = kernel.placement()[anchor].face == Face::top ? Face::bottom : Face::top;
    std::vector<std::size_t> set{anchor};
    for (const PadGap& rule : problem.constraints.soft_gaps)
        if (rule.same_face && rule.anchor == anchor &&
            std::find(set.begin(), set.end(), rule.member) == set.end())
            set.push_back(rule.member);
    std::vector<Move> moves;
    for (const std::size_t part : set) {
        const Part& item = problem.parts[part];
        if (item.fixed || (to == Face::bottom && item.top_only) || !problem.footprints[item.footprint].flippable || item.edge) return false;
        Pose pose = kernel.placement()[part];
        pose.face = to;
        moves.push_back({part, pose});
    }
    const Snapshot before = kernel.snapshot();
    if (!kernel.force(moves)) return false;
    if (std::any_of(set.begin(), set.end(), [&](std::size_t part) { return kernel.breach(part).has_value(); })) {
        kernel.restore(before);
        return false;
    }
    return true;
}

bool reface(Kernel& kernel, const PadGap& rule, Nm pitch, Nm radius, std::size_t& aside) {
    const Problem& problem = kernel.problem();
    const std::size_t anchor = rule.anchor;
    const Part& item = problem.parts[anchor];
    const Pose from = kernel.placement()[anchor];
    const Face to = kernel.placement()[rule.member].face;
    if (to == from.face || item.fixed || item.edge || !problem.footprints[item.footprint].flippable ||
        (item.top_only && to == Face::bottom))
        return false;
    std::size_t gained = 0;
    std::size_t broken = 0;
    const Box anchor_gate = gate_at(problem, anchor, from);
    for (const PadGap& other : problem.constraints.soft_gaps) {
        if (!other.same_face || (other.anchor != anchor && other.member != anchor)) continue;
        const std::size_t peer = other.anchor == anchor ? other.member : other.anchor;
        const Pose& peer_pose = kernel.placement()[peer];
        const bool met_now = pair_faced_under(problem, kernel.board(), other.anchor,
                                              other.anchor == anchor ? from : peer_pose, other.member,
                                              other.member == anchor ? from : peer_pose, other.or_under);
        if (peer_pose.face == to) {
            if (!met_now) ++gained;
        } else if (met_now && peer != rule.member) {
            if (!other.or_under || !overlaps(anchor_gate, gate_at(problem, peer, peer_pose))) ++broken;
        }
    }
    for (const auto& [lead, part] : path_face_pairs(problem)) {
        if (lead != anchor && part != anchor) continue;
        const std::size_t peer = lead == anchor ? part : lead;
        if (kernel.placement()[peer].face == to) ++gained;
        else ++broken;
    }
    if (broken >= gained) return false;
    const Snapshot before = kernel.snapshot();
    std::size_t tries = 0;
    const std::size_t max_tries = static_cast<std::size_t>(reface_tries.value);
    for (const Point by : seat_ring(pitch, radius, {0, 0})) {
        if (tries >= max_tries) break;
        Pose pose = from;
        pose.at = shifted(from.at, by);
        pose.face = to;
        if (!kernel.move(anchor, pose)) continue;
        ++tries;
        if (seat_faced(kernel, rule, pitch, radius, true, aside)) return true;
        kernel.restore(before);
    }
    return false;
}

bool follow_taps(Kernel& kernel, const SqueezeOptions& settings, const std::vector<Violation>& known) {
    const auto key = [](const Violation& violation) {
        return std::make_tuple(static_cast<int>(violation.kind), std::min(violation.part, violation.other), std::max(violation.part, violation.other));
    };
    std::set<std::tuple<int, std::size_t, std::size_t>> before;
    for (const Violation& violation : known) before.insert(key(violation));
    std::vector<std::size_t> left;
    for (const Violation& violation : kernel.violations()) {
        if (before.count(key(violation))) continue;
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
    if (lifted && std::none_of(left.begin(), left.end(), [&](std::size_t part) { return kernel.parked(part); })) return true;
    kernel.restore(held);
    return false;
}

std::vector<RepairRow> repair_inherited(Kernel& kernel, const SqueezeOptions& settings, const Bundles& clusters,
                                        std::size_t& inherited) {
    const Problem& problem = kernel.problem();
    std::vector<RepairRow> rows;
    inherited = unmet_count(kernel);
    const Nm near = static_cast<Nm>(constants::ring_limit.value);
    const Nm wide = static_cast<Nm>(constants::wide_reach.value);
    const Nm coarse = static_cast<Nm>(constants::far_pitch.value);
    const auto attempt = [&](RepairRow row, const auto& step) {
        row.before = unmet_count(kernel);
        const std::vector<Violation> known = kernel.violations();
        const Snapshot snap = kernel.snapshot();
        const bool done = step();
        if (done && follow_taps(kernel, settings, known)) row.action += "; the test points it left behind seated again on their nets";
        row.after = unmet_count(kernel);
        const std::string added = done ? added_breach(kernel, known, kernel.violations()) : std::string();
        row.kept = done && row.after < row.before && added.empty();
        if (done && !added.empty()) row.action += "; refused: it adds " + added;
        if (!row.kept) {
            kernel.restore(snap);
            row.after = row.before;
        }
        rows.push_back(row);
        return row.kept;
    };
    std::vector<const PadGap*> tightest;
    for (const PadGap& rule : problem.constraints.soft_gaps) tightest.push_back(&rule);
    std::stable_sort(tightest.begin(), tightest.end(), [](const PadGap* a, const PadGap* b) { return a->reach < b->reach; });
    for (const PadGap* next : tightest) {
        const PadGap& rule = *next;
        const auto faced = [&] {
            return pair_faced_under(problem, kernel.board(), rule.anchor, kernel.placement()[rule.anchor], rule.member,
                                    kernel.placement()[rule.member], rule.or_under);
        };
        if (!rule.same_face || faced()) continue;
        const std::string subject = problem.parts[rule.member].reference + " -> " + problem.parts[rule.anchor].reference;
        std::size_t aside = 0;
        const auto seat = [&](Nm pitch, Nm radius, bool evict) {
            return [&, pitch, radius, evict] { return seat_faced(kernel, rule, pitch, radius, evict, aside); };
        };
        if (attempt({"0", rule.source, subject, "reseat at the pin on its face"}, seat(settings.pitch, near, false))) continue;
        if (attempt({"1", rule.source, subject, "reseat after moving small parts aside"}, seat(settings.pitch, near, true))) continue;
        if (attempt({"1", rule.source, subject, "reseat in the wide ring"}, seat(coarse, wide, true))) continue;
        if (attempt({"1", rule.source, subject, "reseat together with the parts tied to it"},
                    [&] { return seat_faced_together(kernel, rule, coarse, wide); }))
            continue;
        if (attempt({"1", rule.source, subject, "take the seat at the pin and reseat the parts in it by their own rules"},
                    [&] { return seat_faced_chain(kernel, rule, settings.pitch, near, aside); }))
            continue;
        if (attempt({"1", rule.source, subject, "seat every part owned by " + problem.parts[rule.anchor].reference + " again by rule, face-bound parts first"},
                    [&] {
                        const std::vector<char> under = owned_under(problem, rule.anchor);
                        const ConstructReport rebuilt = construct_owned(kernel, settings.pitch, static_cast<Nm>(constants::construct_reach.value), false, &under);
                        return rebuilt.unseated.empty() && faced();
                    }))
            continue;
        if (attempt({"2", rule.source, subject, "move " + problem.parts[rule.anchor].reference + " and its face-tied set to the other face"},
                    [&] { return flip_set(kernel, rule.anchor); }))
            continue;
        if (attempt({"2", rule.source, subject, "move " + problem.parts[rule.anchor].reference + " to the face of " +
                                                     problem.parts[rule.member].reference + " at the nearest free seat and reseat"},
                    [&] { return reface(kernel, rule, coarse, wide, aside); }))
            continue;
        if (attempt({"3", rule.source, subject, "re-home the cluster of " + problem.parts[rule.anchor].reference + " and reseat"}, [&] {
                return rehome(kernel, clusters.units[clusters.unit_of[rule.anchor]]) &&
                       seat_faced(kernel, rule, coarse, wide, true, aside);
            }))
            continue;
        if (attempt({"3", rule.source, subject, "place " + problem.parts[owner_root(problem, rule.anchor)].reference +
                                                     " afresh with every part it owns, each seated by rule"},
                    [&] {
                        const ConstructReport rebuilt =
                            construct_afresh(kernel, settings.pitch, static_cast<Nm>(constants::construct_reach.value), rule.anchor);
                        return rebuilt.arranged == 1 && rebuilt.unseated.empty() && faced();
                    }))
            continue;
        if (attempt({"4", rule.source, subject, "widen every side one step at a time and reseat"}, [&] {
            const std::vector<char> under = owned_under(problem, rule.anchor);
            for (std::size_t step = 0; step < static_cast<std::size_t>(constants::widen_steps.value); ++step) {
                for (const Side side : {Side::north, Side::south, Side::west, Side::east})
                    if (!widen(kernel, settings, side, settings.first_step)) open_side(kernel, settings, side, settings.first_step);
                if (seat_faced(kernel, rule, coarse, wide, true, aside)) return true;
                const Snapshot before_rebuild = kernel.snapshot();
                const ConstructReport rebuilt = construct_owned(kernel, settings.pitch, static_cast<Nm>(constants::construct_reach.value), false, &under);
                if (rebuilt.unseated.empty() && faced()) return true;
                kernel.restore(before_rebuild);
            }
            return false;
        }))
            continue;
        if (attempt({"4", rule.source, subject, "relax derived holds frozen on the opposite face and reseat"}, [&] {
            if (kernel.placement()[rule.member].face != opposite(kernel.placement()[rule.anchor].face)) return false;
            std::vector<std::size_t> relaxed;
            for (std::size_t ri = 0; ri < problem.constraints.pad_gaps.size(); ++ri) {
                const PadGap& hold = problem.constraints.pad_gaps[ri];
                if (!hold.derived || !hold.rigid || (hold.path && !rule.path) || hold.sense != Sense::at_most) continue;
                if (hold.member == rule.member || hold.anchor == rule.member) relaxed.push_back(ri);
            }
            if (relaxed.empty()) return false;
            const Board& b = kernel.board();
            const Nm board_span = std::min(
                static_cast<Nm>(std::ceil(std::hypot(static_cast<double>(b.width), static_cast<double>(b.height)))),
                static_cast<Nm>(constants::span_limit.value));
            for (const std::size_t ri : relaxed)
                kernel.set_derived_hold(ri, std::max(kernel.pad_gap_limit(ri), board_span));
            const bool seated = seat_faced(kernel, rule, settings.pitch, near, false, aside) ||
                                seat_faced(kernel, rule, settings.pitch, near, true, aside) ||
                                seat_faced(kernel, rule, coarse, wide, true, aside) || [&] {
                                    const Snapshot before_rebuild = kernel.snapshot();
                                    const std::vector<char> under = owned_under(problem, rule.anchor);
                                    const ConstructReport rebuilt = construct_owned(kernel, settings.pitch, static_cast<Nm>(constants::construct_reach.value), false, &under);
                                    if (rebuilt.unseated.empty() && faced()) return true;
                                    kernel.restore(before_rebuild);
                                    return false;
                                }();
            if (!seated) return false;
            const Nm slack = hold_policy().hold_slack;
            for (const std::size_t ri : relaxed) {
                const PadGap& hold = problem.constraints.pad_gaps[ri];
                if (!protected_heavy_link(problem, hold)) continue;
                const bool same_pair = (hold.anchor == rule.anchor && hold.member == rule.member) ||
                                       (hold.anchor == rule.member && hold.member == rule.anchor);
                const Nm cap = std::max(same_pair ? std::max(hold.reach, rule.reach) : hold.reach,
                                        hold.limit >= board_span ? Nm{0} : hold.limit);
                if (pad_gap_length(problem, hold, kernel.placement()) > cap + slack) return false;
            }
            for (const std::size_t ri : relaxed) {
                const PadGap& hold = problem.constraints.pad_gaps[ri];
                const Nm tightened = std::max(
                    hold.limit,
                    std::max(hold.reach, pad_gap_length(problem, hold, kernel.placement())) + slack);
                kernel.set_derived_hold(ri, tightened);
            }
            return true;
        }))
            continue;
        if (rule.path) {
            const std::size_t root = owner_root(problem, rule.anchor);
            attempt({"4", rule.source, subject,
                     "flip " + problem.parts[root].reference + " and its owned tree to " +
                         problem.parts[rule.member].reference + "'s face"},
                    [&] {
                        const Face target_face = kernel.placement()[rule.member].face;
                        if (target_face == kernel.placement()[rule.anchor].face) return false;
                        const Part& root_item = problem.parts[root];
                        if (root_item.fixed || root_item.edge || root_item.corner ||
                            !problem.footprints[root_item.footprint].flippable ||
                            (target_face == Face::bottom && root_item.top_only))
                            return false;
                        if (!kernel.movable_alone(root) && !kernel.release(root)) return false;
                        const std::size_t before_unmet = unmet_count(kernel);
                        const Pose root_from = kernel.placement()[root];
                        const std::vector<char> under = owned_under(problem, root);
                        const Snapshot base = kernel.snapshot();
                        park_owned(kernel, under);
                        kernel.park(root);
                        const Snapshot parked_snap = kernel.snapshot();
                        const Nm reach_c = static_cast<Nm>(constants::construct_reach.value);
                        const std::size_t max_tries = static_cast<std::size_t>(reface_tries.value);
                        std::size_t tried = 0;
                        for (const Point by : seat_ring(coarse, wide, {0, 0})) {
                            if (tried >= max_tries) break;
                            for (int quarter = 0; quarter < turn_count && tried < max_tries; ++quarter) {
                                const Pose pose{shifted(root_from.at, by),
                                                combined(root_from.turn, static_cast<Turn>(quarter)), target_face};
                                if (pose.face == Face::bottom && kernel.crowds_escape(root, pose)) continue;
                                if (!kernel.seat(root, pose)) continue;
                                ++tried;
                                const ConstructReport rebuilt =
                                    construct_owned(kernel, settings.pitch, reach_c, false, &under);
                                if (rebuilt.unseated.empty() && faced() && unmet_count(kernel) < before_unmet)
                                    return true;
                                kernel.restore(parked_snap);
                            }
                        }
                        kernel.restore(base);
                        return false;
                    });
        }
    }
    const std::vector<Point> aside_ring = seat_ring(settings.pitch, static_cast<Nm>(constants::aside_reach.value), {0, 0});
    const auto reseat_on_face = [&](std::size_t part, Face target, Nm pitch, Nm radius, bool evict) -> bool {
        const Part& item = problem.parts[part];
        if (item.fixed || item.edge || !problem.footprints[item.footprint].flippable ||
            (target == Face::bottom && item.top_only))
            return false;
        if (!kernel.movable_alone(part) && !kernel.release(part)) return false;
        const Pose from = kernel.placement()[part];
        std::size_t tries = 0;
        std::size_t probe_scans = 0;
        const std::size_t probe_cap = static_cast<std::size_t>(constants::evict_probe_scans.value);
        for (const Point by : seat_ring(pitch, radius, {0, 0}))
            for (int quarter = 0; quarter < turn_count; ++quarter) {
                const Pose pose{shifted(from.at, by), combined(from.turn, static_cast<Turn>(quarter)), target};
                if (kernel.crowds_escape(part, pose)) continue;
                if (kernel.move(part, pose)) return true;
                if (evict && tries < static_cast<std::size_t>(constants::evict_tries.value) && probe_scans < probe_cap) {
                    ++probe_scans;
                    const Probe probe = kernel.probe({{part, pose}});
                    if (probe.placeable && !probe.blockers.empty()) {
                        ++tries;
                        if (takes_seat(kernel, part, pose, aside_ring)) return true;
                    }
                }
            }
        return false;
    };
    const auto flip_and_rehome = [&](const std::vector<std::size_t>& members, Face target) -> bool {
        const Snapshot local = kernel.snapshot();
        std::vector<Move> flipped;
        for (const std::size_t member : members) {
            const Part& item = problem.parts[member];
            if (item.fixed || item.edge || item.corner) {
                kernel.restore(local);
                return false;
            }
            if (!kernel.movable_alone(member) && !kernel.release(member)) {
                kernel.restore(local);
                return false;
            }
            Pose pose = kernel.placement()[member];
            if (pose.face != target) {
                if (!problem.footprints[item.footprint].flippable || (target == Face::bottom && item.top_only)) {
                    kernel.restore(local);
                    return false;
                }
                pose.face = target;
            }
            flipped.push_back({member, pose});
        }
        if (!kernel.force(flipped)) {
            kernel.restore(local);
            return false;
        }
        if (std::none_of(members.begin(), members.end(),
                         [&](std::size_t member) { return kernel.breach(member).has_value(); }))
            return true;
        if (rehome(kernel, members)) return true;
        kernel.restore(local);
        return false;
    };
    for (const std::vector<std::size_t>& group : path_groups(problem)) {
        const Face target = path_face(problem, kernel.placement(), group);
        const std::string lead_name = problem.parts[group.front()].reference;
        for (const std::size_t part : group) {
            if (face_neutral(problem, part) || kernel.placement()[part].face == target) continue;
            const std::string subject = problem.parts[part].reference + " -> " + lead_name;
            if (attempt({"1", "heavy-current path face", subject, "reseat on the path face near its place"}, [&] {
                    return reseat_on_face(part, target, settings.pitch, near, true) ||
                           reseat_on_face(part, target, coarse, wide, true);
                }))
                continue;
            if (attempt({"2", "heavy-current path face", subject, "move the part and its face-tied set to the path face"},
                        [&] { return flip_set(kernel, part); }))
                continue;
            if (attempt({"3", "heavy-current path face", subject, "flip and re-home the cluster onto the path face"}, [&] {
                    const auto& unit = clusters.units[clusters.unit_of[part]];
                    return flip_and_rehome(unit, target) || (unit.size() > 1 && flip_and_rehome({part}, target));
                }))
                continue;
            attempt({"4", "heavy-current path face", subject, "widen every side one step at a time and reseat on the path face"},
                    [&] {
                        for (std::size_t step = 0; step < static_cast<std::size_t>(constants::widen_steps.value); ++step) {
                            for (const Side side : {Side::north, Side::south, Side::west, Side::east})
                                if (!widen(kernel, settings, side, settings.first_step))
                                    open_side(kernel, settings, side, settings.first_step);
                            if (reseat_on_face(part, target, coarse, wide, true)) return true;
                            const auto& unit = clusters.units[clusters.unit_of[part]];
                            if (flip_and_rehome(unit, target) || (unit.size() > 1 && flip_and_rehome({part}, target)))
                                return true;
                        }
                        return false;
                    });
        }
    }
    for (const NetOrder& rule : net_orders_of(problem)) {
        if (net_order_met(problem, rule, kernel.placement(), rule.lead, nullptr)) continue;
        const std::string subject = problem.parts[rule.lead].reference + " -> " + problem.parts[rule.anchor].reference;
        if (attempt({"1", "protection order", subject, "seat the protection part first and move the parts nearer than it back"},
                    [&] { return seat_first(kernel, rule, settings.pitch); }))
            continue;
        rows.back().action += "; " + order_obstacles(kernel, rule, settings.pitch);
        if (attempt({"2", "protection order", subject, "move the parts that crowd the pin back with the parts tied to them and seat the protection part"},
                    [&] { return clear_first(kernel, rule, settings.pitch); }))
            continue;
        if (attempt({"3", "protection order", subject, "re-home rival clusters nearer the pin and seat the protection part"}, [&] {
                const Pose& anchor_pose = kernel.placement()[rule.anchor];
                const Nm lead_gap = squared_net_gap(problem, rule.anchor, anchor_pose, rule.anchor_names, rule.lead,
                                                    kernel.placement()[rule.lead], rule.net);
                std::set<std::size_t> moved_units;
                bool any_rehomed = false;
                for (const std::size_t rival : rule.rivals) {
                    if (kernel.parked(rival) || problem.parts[rival].fixed || problem.parts[rival].edge ||
                        problem.parts[rival].corner)
                        continue;
                    const Nm rival_gap = squared_net_gap(problem, rule.anchor, anchor_pose, rule.anchor_names, rival,
                                                         kernel.placement()[rival], rule.net);
                    if (rival_gap >= lead_gap) continue;
                    const std::size_t unit_id = clusters.unit_of[rival];
                    if (!moved_units.insert(unit_id).second) continue;
                    const auto& unit = clusters.units[unit_id];
                    const bool safe_unit = std::none_of(unit.begin(), unit.end(), [&](std::size_t member) {
                        return member == rule.anchor || member == rule.lead;
                    });
                    bool done = safe_unit && rehome(kernel, unit);
                    if (!done && (!safe_unit || unit.size() > 1)) done = rehome(kernel, {rival});
                    any_rehomed = any_rehomed || done;
                }
                if (net_order_met(problem, rule, kernel.placement(), rule.lead, nullptr)) return true;
                return any_rehomed && seat_first(kernel, rule, settings.pitch);
            }))
            continue;
        attempt({"4", "protection order", subject, "widen every side one step at a time and reorder"}, [&] {
            for (std::size_t step = 0; step < static_cast<std::size_t>(constants::widen_steps.value); ++step) {
                for (const Side side : {Side::north, Side::south, Side::west, Side::east})
                    widen(kernel, settings, side, settings.first_step);
                lead_first(kernel, settings.pitch);
                if (net_order_met(problem, rule, kernel.placement(), rule.lead, nullptr)) return true;
                if (seat_first(kernel, rule, settings.pitch)) return true;
                if (clear_first(kernel, rule, settings.pitch)) return true;
            }
            return false;
        });
    }
    return rows;
}

std::size_t gap_count(const Kernel& kernel) {
    const auto found = kernel.violations();
    return static_cast<std::size_t>(std::count_if(found.begin(), found.end(),
        [](const Violation& violation) { return violation.kind == Breach::connector_gap; }));
}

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
    const Part& item = kernel.problem().parts[part];
    const Pose from = kernel.placement()[part];
    const auto [along_x, along_y] = slide_axes(item, from);
    const std::size_t gaps = gap_count(kernel);
    for (Nm distance = pitch; distance <= reach; distance += pitch)
        for (const Nm sign : {Nm{1}, Nm{-1}})
            for (const bool x : {true, false}) {
                if ((x && !along_x) || (!x && !along_y)) continue;
                Pose pose = from;
                pose.at = shifted(from.at, x ? Point{sign * distance, 0} : Point{0, sign * distance});
                if (const auto found = kernel.rejection(part, pose)) {
                    const std::size_t other = found->part == part ? found->other : found->part;
                    ++blocked[std::string(breach_name(found->kind)) + " " +
                              (other < kernel.problem().parts.size() && other != part ? kernel.problem().parts[other].reference : "board")];
                    continue;
                }
                const Snapshot before = kernel.snapshot();
                if (!kernel.move(part, pose)) {
                    ++blocked["move refused"];
                    continue;
                }
                if (gap_count(kernel) < gaps) return true;
                ++blocked["gap not cleared"];
                kernel.restore(before);
            }
    return false;
}

bool slide_together(Kernel& kernel, std::size_t part, std::size_t other, Nm pitch, Nm reach,
                    std::map<std::string, std::size_t>& blocked) {
    const Problem& problem = kernel.problem();
    const Part& item = problem.parts[part];
    std::vector<std::size_t> set{part};
    for (std::size_t index = 0; index < set.size(); ++index) {
        const auto follow = [&](const PadGap& tie) {
            if (tie.anchor == set[index] && tie.member != other && !problem.parts[tie.member].fixed &&
                !problem.parts[tie.member].connector && std::find(set.begin(), set.end(), tie.member) == set.end())
                set.push_back(tie.member);
        };
        for (const PadGap& tie : problem.constraints.pad_gaps) follow(tie);
        for (const PadGap& tie : problem.constraints.soft_gaps) follow(tie);
    }
    if (set.size() == 1) return false;
    const auto [along_x, along_y] = slide_axes(item, kernel.placement()[part]);
    const std::size_t gaps = gap_count(kernel);
    for (Nm distance = pitch; distance <= reach; distance += pitch)
        for (const Nm sign : {Nm{1}, Nm{-1}})
            for (const bool x : {true, false}) {
                if ((x && !along_x) || (!x && !along_y)) continue;
                const Point by = x ? Point{sign * distance, 0} : Point{0, sign * distance};
                std::vector<Move> moves;
                for (const std::size_t member : set) {
                    Pose pose = kernel.placement()[member];
                    pose.at = shifted(pose.at, by);
                    moves.push_back({member, pose});
                }
                const Snapshot before = kernel.snapshot();
                if (!kernel.force(moves)) {
                    ++blocked["move refused"];
                    continue;
                }
                const auto stuck = std::find_if(set.begin(), set.end(), [&](std::size_t member) { return kernel.breach(member).has_value(); });
                if (stuck == set.end() && gap_count(kernel) < gaps) return true;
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

bool push_along(Kernel& kernel, std::size_t part, std::size_t rival, Nm pitch, Nm reach,
                std::map<std::string, std::size_t>& blocked) {
    const Problem& problem = kernel.problem();
    const auto key = [](const Violation& violation) {
        return std::make_tuple(static_cast<int>(violation.kind), std::min(violation.part, violation.other),
                               std::max(violation.part, violation.other));
    };
    const auto [along_x, along_y] = slide_axes(problem.parts[part], kernel.placement()[part]);
    const std::size_t gaps = gap_count(kernel);
    const auto budget = static_cast<std::size_t>(constants::push_parts.value);
    for (Nm distance = pitch; distance <= reach; distance += pitch)
        for (const Nm sign : {Nm{1}, Nm{-1}})
            for (const bool x : {true, false}) {
                if ((x && !along_x) || (!x && !along_y)) continue;
                const Point by = x ? Point{sign * distance, 0} : Point{0, sign * distance};
                std::vector<std::size_t> set{part};
                for (;;) {
                    std::set<std::tuple<int, std::size_t, std::size_t>> known;
                    for (const std::size_t member : set)
                        for (const Violation& violation : kernel.breaches(member)) known.insert(key(violation));
                    std::vector<Move> moves;
                    for (const std::size_t member : set) {
                        Pose pose = kernel.placement()[member];
                        pose.at = shifted(pose.at, by);
                        moves.push_back({member, pose});
                    }
                    const Snapshot before = kernel.snapshot();
                    if (!kernel.force(moves)) {
                        ++blocked["move refused"];
                        break;
                    }
                    std::optional<Violation> fresh;
                    for (std::size_t index = 0; !fresh && index < set.size(); ++index)
                        for (const Violation& violation : kernel.breaches(set[index]))
                            if (!known.count(key(violation))) {
                                fresh = violation;
                                break;
                            }
                    if (!fresh && gap_count(kernel) < gaps) return true;
                    kernel.restore(before);
                    if (!fresh) {
                        ++blocked["gap not cleared"];
                        break;
                    }
                    const bool leads = std::find(set.begin(), set.end(), fresh->part) != set.end();
                    const std::size_t other = leads ? fresh->other : fresh->part;
                    const bool member = std::find(set.begin(), set.end(), other) != set.end();
                    if (member || other >= problem.parts.size() || other == rival || problem.parts[other].fixed ||
                        problem.parts[other].corner || kernel.parked(other) || set.size() >= budget) {
                        ++blocked[std::string(breach_name(fresh->kind)) + " " +
                                  (!member && other < problem.parts.size() ? problem.parts[other].reference : "board")];
                        break;
                    }
                    set.push_back(other);
                }
            }
    return false;
}

bool open_gap(Kernel& kernel, const SqueezeOptions& settings, const Bundles& clusters, std::size_t first, std::size_t second,
              std::map<std::string, std::size_t>& blocked) {
    const Problem& problem = kernel.problem();
    const Box a = gate_at(problem, first, kernel.placement()[first]);
    const Box b = gate_at(problem, second, kernel.placement()[second]);
    const Nm dx = (b.x0 + b.x1) - (a.x0 + a.x1), dy = (b.y0 + b.y1) - (a.y0 + a.y1);
    const bool along_x = (dx < 0 ? -dx : dx) >= (dy < 0 ? -dy : dy);
    const Box& low = (along_x ? dx : dy) >= 0 ? a : b;
    const Box& high = (along_x ? dx : dy) >= 0 ? b : a;
    const Nm split = along_x ? (low.x1 + high.x0) / 2 : (low.y1 + high.y0) / 2;
    const Nm reach = clearing_reach(problem, first, second);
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
    for (const bool move_high : {true, false}) {
        std::vector<char> moving(problem.parts.size(), 0);
        bool held = false, any = false;
        const std::size_t low_unit = clusters.unit_of[(along_x ? dx : dy) >= 0 ? first : second];
        const std::size_t high_unit = clusters.unit_of[(along_x ? dx : dy) >= 0 ? second : first];
        const std::size_t low_part = (along_x ? dx : dy) >= 0 ? first : second;
        const std::size_t high_part = (along_x ? dx : dy) >= 0 ? second : first;
        const auto tied_to = [&](std::size_t lead, std::size_t rival) {
            std::vector<char> tied(problem.parts.size(), 0);
            std::vector<std::size_t> set{lead};
            tied[lead] = 1;
            for (std::size_t index = 0; index < set.size(); ++index) {
                const auto follow = [&](const PadGap& tie) {
                    if (tie.anchor != set[index] || tie.member == rival || tied[tie.member]) return;
                    tied[tie.member] = 1;
                    set.push_back(tie.member);
                };
                for (const PadGap& tie : problem.constraints.pad_gaps) follow(tie);
                for (const PadGap& tie : problem.constraints.soft_gaps) follow(tie);
            }
            return tied;
        };
        const bool shared = low_unit == high_unit;
        const std::vector<char> with_low = shared ? tied_to(low_part, high_part) : std::vector<char>();
        const std::vector<char> with_high = shared ? tied_to(high_part, low_part) : std::vector<char>();
        for (std::size_t unit = 0; unit < clusters.units.size(); ++unit) {
            const Box hull = hull_at(problem, kernel.placement(), clusters.units[unit]);
            const Nm centre = along_x ? (hull.x0 + hull.x1) / 2 : (hull.y0 + hull.y1) / 2;
            const bool high = unit == high_unit || (unit != low_unit && centre >= split);
            if (anchored[unit]) continue;
            for (const std::size_t part : clusters.units[unit]) {
                bool above = high;
                if (shared && unit == high_unit) {
                    const Box box = gate_at(problem, part, kernel.placement()[part]);
                    const Nm middle = along_x ? (box.x0 + box.x1) / 2 : (box.y0 + box.y1) / 2;
                    above = with_high[part] != with_low[part] ? with_high[part] != 0 : middle >= split;
                }
                if (above != move_high) continue;
                if (problem.parts[part].corner) continue;
                held = held || problem.parts[part].fixed;
                moving[part] = 1;
                any = true;
            }
        }
        if (held || !any) {
            ++blocked[held ? "a fixed part is on the side to shift" : "nothing lies beyond the gap"];
            continue;
        }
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
            } else if (kernel.violations().size() >= illegal || adds_breach(known, kernel.violations())) {
                const auto found = kernel.violations();
                std::map<std::string, std::size_t> kinds;
                std::string sample;
                for (const Violation& violation : found) {
                    if (++kinds[breach_name(violation.kind)] > 2) continue;
                    sample += " " + std::string(breach_name(violation.kind)) + ":" + problem.parts[violation.part].reference + "/" +
                              (violation.other < problem.parts.size() ? problem.parts[violation.other].reference : "board");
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
    }
    return false;
}

std::vector<RepairRow> separate_pass(Kernel& kernel, const SqueezeOptions& settings, const Bundles& clusters) {
    const Problem& problem = kernel.problem();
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
        const std::string subject = problem.parts[next->part].reference + " / " + problem.parts[next->other].reference;
        const auto attempt = [&](RepairRow row, const auto& step) {
            row.before = gap_count(kernel);
            const std::vector<Violation> known = kernel.violations();
            const Snapshot snap = kernel.snapshot();
            const bool done = step();
            row.after = gap_count(kernel);
            const std::string added = done ? added_breach(kernel, known, kernel.violations()) : std::string();
            row.kept = done && row.after < row.before && added.empty();
            if (done && !added.empty()) row.action += "; refused: it adds " + added;
            if (!row.kept) {
                kernel.restore(snap);
                row.after = row.before;
            }
            rows.push_back(row);
            return row.kept;
        };
        const auto tell = [&](const std::map<std::string, std::size_t>& blocked) {
            if (rows.empty()) return;
            std::vector<std::pair<std::size_t, std::string>> ranked;
            for (const auto& [reason, count] : blocked) ranked.emplace_back(count, reason);
            std::sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) {
                return a.first != b.first ? a.first > b.first : a.second < b.second;
            });
            for (std::size_t index = 0; index < ranked.size() && index < stuck_rows; ++index)
                rows.back().action += "; " + std::to_string(ranked[index].first) + " " + ranked[index].second;
        };
        bool done = false;
        for (const std::size_t mover : {next->other, next->part}) {
            if (problem.parts[mover].fixed) continue;
            std::map<std::string, std::size_t> blocked;
            done = attempt({"0", "connector access and envelope", subject, "slide " + problem.parts[mover].reference + " along its edge"},
                           [&] { return slide(kernel, mover, settings.pitch, clearing_reach(problem, next->part, next->other), blocked); });
            if (!done) tell(blocked);
            if (done) break;
        }
        if (done) continue;
        for (const std::size_t mover : {next->other, next->part}) {
            if (problem.parts[mover].fixed) continue;
            std::map<std::string, std::size_t> blocked;
            const std::size_t peer = mover == next->other ? next->part : next->other;
            done = attempt({"1", "connector access and envelope", subject, "slide " + problem.parts[mover].reference + " with the parts tied to it"},
                           [&] { return slide_together(kernel, mover, peer, settings.pitch, clearing_reach(problem, next->part, next->other), blocked); });
            if (!done) tell(blocked);
            if (done) break;
        }
        if (done) continue;
        for (const std::size_t mover : {next->other, next->part}) {
            if (problem.parts[mover].fixed) continue;
            std::map<std::string, std::size_t> blocked;
            const std::size_t peer = mover == next->other ? next->part : next->other;
            done = attempt({"2", "connector access and envelope", subject, "push " + problem.parts[mover].reference + " along its edge with the parts in its way"},
                           [&] { return push_along(kernel, mover, peer, settings.pitch, clearing_reach(problem, next->part, next->other), blocked); });
            if (!done) tell(blocked);
            if (done) break;
        }
        if (done) continue;
        for (const std::size_t mover : {next->other, next->part}) {
            if (problem.parts[mover].edge || problem.parts[mover].fixed) continue;
            const std::vector<std::size_t>& unit = clusters.units[clusters.unit_of[mover]];
            const std::string name = problem.parts[mover].reference;
            done = attempt({"3", "connector access and envelope", subject, "re-home the cluster of " + name},
                           [&] { return rehome(kernel, unit); }) ||
                   attempt({"4", "connector access and envelope", subject, "widen every side one step at a time and re-home the cluster of " + name}, [&] {
                       for (std::size_t step = 0; step < static_cast<std::size_t>(constants::widen_steps.value); ++step) {
                           for (const Side side : {Side::north, Side::south, Side::west, Side::east})
                               open_side(kernel, settings, side, settings.first_step);
                           if (rehome(kernel, unit)) return true;
                       }
                       return false;
                   });
            if (done) break;
        }
        if (done) continue;
        std::map<std::string, std::size_t> blocked;
        const bool opened = attempt({"4", "connector access and envelope", subject, "open the board between them and shift everything beyond the gap"},
                                    [&] { return open_gap(kernel, settings, clusters, next->part, next->other, blocked); });
        if (!opened && !rows.empty())
            for (const auto& [reason, count] : blocked) rows.back().action += "; " + std::to_string(count) + " " + reason;
    }
    return rows;
}

}

std::vector<RepairRow> separate_connectors(Kernel& kernel, const SqueezeOptions& settings, const Bundles& clusters) {
    std::vector<RepairRow> rows;
    for (bool moved = true; moved && gap_count(kernel) > 0;) {
        const std::vector<RepairRow> pass = separate_pass(kernel, settings, clusters);
        moved = std::any_of(pass.begin(), pass.end(), [](const RepairRow& row) { return row.kept; });
        rows.insert(rows.end(), pass.begin(), pass.end());
    }
    return rows;
}

namespace {

std::size_t shut_count(const Kernel& kernel) {
    const auto found = kernel.violations();
    return static_cast<std::size_t>(std::count_if(found.begin(), found.end(),
        [](const Violation& violation) { return violation.kind == Breach::plug_path; }));
}

std::pair<std::size_t, Nm> turn_about(Kernel& kernel, Nm pitch) {
    if (!kernel.violations().empty()) return {0, 0};
    const Problem& problem = kernel.problem();
    const std::vector<std::pair<std::size_t, std::size_t>> all_diff_pairs = diff_pair_nets(problem);
    const auto orient = [](Point origin, Point a, Point b) -> int {
        const __int128 cross = static_cast<__int128>(a.x - origin.x) * (b.y - origin.y) -
                               static_cast<__int128>(a.y - origin.y) * (b.x - origin.x);
        return cross > 0 ? 1 : cross < 0 ? -1 : 0;
    };
    const auto on_segment = [](Point a, Point b, Point p) {
        return p.x >= std::min(a.x, b.x) && p.x <= std::max(a.x, b.x) &&
               p.y >= std::min(a.y, b.y) && p.y <= std::max(a.y, b.y);
    };
    const auto segments_hit = [&](Point a, Point b, Point c, Point d) {
        if (a == c || a == d || b == c || b == d) return false;
        const int o1 = orient(a, b, c), o2 = orient(a, b, d);
        const int o3 = orient(c, d, a), o4 = orient(c, d, b);
        if (o1 != o2 && o3 != o4) return true;
        return (o1 == 0 && on_segment(a, b, c)) || (o2 == 0 && on_segment(a, b, d)) ||
               (o3 == 0 && on_segment(c, d, a)) || (o4 == 0 && on_segment(c, d, b));
    };
    const auto pad_centres = [&](std::size_t part, std::size_t net) -> std::vector<Point> {
        std::vector<Point> centres;
        if (kernel.parked(part)) return centres;
        const Pose& at = kernel.placement()[part];
        const Variant& variant = problem.footprints[problem.parts[part].footprint].on(at.face);
        const auto& pad_nets = problem.parts[part].pad_nets;
        for (std::size_t pad = 0; pad < variant.pads.size(); ++pad) {
            if (pad_nets[pad] != static_cast<int>(net)) continue;
            centres.push_back(placed(variant.pads[pad].centre, at.at, at.turn));
        }
        return centres;
    };
    const auto pad_centroid = [&](std::size_t part, std::size_t net) -> std::optional<Point> {
        if (kernel.parked(part)) return std::nullopt;
        const Pose& at = kernel.placement()[part];
        const Variant& variant = problem.footprints[problem.parts[part].footprint].on(at.face);
        const auto& pad_nets = problem.parts[part].pad_nets;
        __int128 sx = 0, sy = 0;
        std::size_t count = 0;
        for (std::size_t pad = 0; pad < variant.pads.size(); ++pad) {
            if (pad_nets[pad] != static_cast<int>(net)) continue;
            const Point centre = placed(variant.pads[pad].centre, at.at, at.turn);
            sx += centre.x;
            sy += centre.y;
            ++count;
        }
        if (count == 0) return std::nullopt;
        return Point{static_cast<Nm>(sx / static_cast<__int128>(count)),
                     static_cast<Nm>(sy / static_cast<__int128>(count))};
    };
    struct DiffScore {
        std::size_t all_reversed = 0;
        std::size_t hard_cross = 0;
        std::size_t flow_reversals = 0;
        double diff_span = 0.0;
    };
    const auto diff_crossings = [&](std::size_t part,
                                    const std::vector<std::pair<std::size_t, std::size_t>>& pairs) -> DiffScore {
        std::size_t hard_cross = 0;
        std::size_t flow_reversals = 0;
        std::size_t links_evaluated = 0;
        double diff_span = 0.0;
        const Box body = body_at(problem, part, kernel.placement()[part]);
        const __int128 body_x2 = static_cast<__int128>(body.x0) + static_cast<__int128>(body.x1);
        const __int128 body_y2 = static_cast<__int128>(body.y0) + static_cast<__int128>(body.y1);
        for (const auto& [net_p, net_n] : pairs) {
            const auto c_part_p = pad_centroid(part, net_p);
            const auto c_part_n = pad_centroid(part, net_n);
            if (!c_part_p || !c_part_n) continue;
            std::vector<std::size_t> remotes;
            for (const Pin& pin : problem.nets[net_p].pins) {
                if (pin.part == part || kernel.parked(pin.part)) continue;
                if (std::find(remotes.begin(), remotes.end(), pin.part) != remotes.end()) continue;
                const auto& rnets = problem.parts[pin.part].pad_nets;
                if (std::find(rnets.begin(), rnets.end(), static_cast<int>(net_n)) != rnets.end())
                    remotes.push_back(pin.part);
            }
            for (const std::size_t remote : remotes) {
                const std::vector<Point> rem_p = pad_centres(remote, net_p);
                const std::vector<Point> rem_n = pad_centres(remote, net_n);
                if (rem_p.empty() || rem_n.empty()) continue;
                bool found = false;
                std::size_t best_crossed = 0;
                double best_span = std::numeric_limits<double>::infinity();
                Point best_rp{}, best_rn{};
                for (const Point rp : rem_p) {
                    for (const Point rn : rem_n) {
                        const std::size_t crossed = segments_hit(*c_part_p, rp, *c_part_n, rn) ? 1 : 0;
                        const double span =
                            std::hypot(static_cast<double>(c_part_p->x - rp.x), static_cast<double>(c_part_p->y - rp.y)) +
                            std::hypot(static_cast<double>(c_part_n->x - rn.x), static_cast<double>(c_part_n->y - rn.y));
                        if (!found || std::tie(crossed, span) < std::tie(best_crossed, best_span)) {
                            found = true;
                            best_crossed = crossed;
                            best_span = span;
                            best_rp = rp;
                            best_rn = rn;
                        }
                    }
                }
                if (!found) continue;
                hard_cross += best_crossed;
                diff_span += best_span;
                ++links_evaluated;
                const __int128 pair_vx = static_cast<__int128>(c_part_p->x) + static_cast<__int128>(c_part_n->x) - body_x2;
                const __int128 pair_vy = static_cast<__int128>(c_part_p->y) + static_cast<__int128>(c_part_n->y) - body_y2;
                const __int128 rem_vx = static_cast<__int128>(best_rp.x) + static_cast<__int128>(best_rn.x) - body_x2;
                const __int128 rem_vy = static_cast<__int128>(best_rp.y) + static_cast<__int128>(best_rn.y) - body_y2;
                if (pair_vx * rem_vx + pair_vy * rem_vy < 0) ++flow_reversals;
            }
        }
        const std::size_t all_reversed =
            (pairs.size() >= 2 && links_evaluated >= 2 && flow_reversals == links_evaluated) ? 1 : 0;
        return DiffScore{all_reversed, hard_cross, flow_reversals, diff_span};
    };
    std::vector<std::optional<std::size_t>> owner_of(problem.parts.size());
    for (std::size_t part = 0; part < problem.ownership.size() && part < owner_of.size(); ++part)
        if (problem.ownership[part].owner) owner_of[part] = problem.ownership[part].owner;
    std::vector<std::vector<const PadGap*>> member_rules(problem.parts.size()), anchor_rules(problem.parts.size());
    for (const PadGap& rule : problem.constraints.soft_gaps) {
        if (rule.sense != Sense::at_most) continue;
        if (!owner_of[rule.member]) owner_of[rule.member] = rule.anchor;
        member_rules[rule.member].push_back(&rule);
        anchor_rules[rule.anchor].push_back(&rule);
    }
    for (const PadGap& rule : problem.constraints.pad_gaps) {
        if (rule.sense != Sense::at_most || rule.derived) continue;
        if (!owner_of[rule.member]) owner_of[rule.member] = rule.anchor;
        member_rules[rule.member].push_back(&rule);
        anchor_rules[rule.anchor].push_back(&rule);
    }
    const auto collect_plane_targets = [&](std::size_t target_part, int plane_net, std::vector<Box>& out) {
        if (kernel.parked(target_part)) return;
        const Part& target = problem.parts[target_part];
        const Pose& pose = kernel.placement()[target_part];
        const Variant& variant = problem.footprints[target.footprint].on(pose.face);
        for (std::size_t pad = 0; pad < variant.pads.size(); ++pad)
            if (target.pad_nets[pad] == plane_net) out.push_back(placed(variant.pads[pad].box, pose.at, pose.turn));
        if (!target.via_sites.empty() && (problem.rules.via_net == plane_net || problem.rules.via_net == no_net)) {
            const auto mirrors = mirrors_across_x(problem.footprints[target.footprint]);
            if (pose.face == target.via_face || mirrors.has_value()) {
                const bool flipped = pose.face != target.via_face;
                const bool across_x = flipped && *mirrors;
                for (const Point& site : target.via_sites) {
                    const Point local = !flipped ? site : across_x ? Point{-site.x, site.y} : Point{site.x, -site.y};
                    const Point at = placed(local, pose.at, pose.turn);
                    out.push_back({at.x, at.y, at.x, at.y});
                }
            }
        }
    };
    const auto return_gap_of = [&](std::size_t part) -> Nm {
        const Part& subject = problem.parts[part];
        const Pose& pose = kernel.placement()[part];
        Nm total = 0;
        if (subject.pad_nets.size() == 2) {
            const int n0 = subject.pad_nets[0], n1 = subject.pad_nets[1];
            const bool p0 = n0 != no_net && problem.nets[static_cast<std::size_t>(n0)].category == Category::plane;
            const bool p1 = n1 != no_net && problem.nets[static_cast<std::size_t>(n1)].category == Category::plane;
            if (p0 != p1) {
                const std::size_t ret_pad = p0 ? 0 : 1;
                const int plane_net = p0 ? n0 : n1;
                const int other_net = p0 ? n1 : n0;
                std::vector<Box> targets;
                if (owner_of[part] && *owner_of[part] != part) collect_plane_targets(*owner_of[part], plane_net, targets);
                if (targets.empty() && other_net != no_net) {
                    for (const Pin& pin : problem.nets[static_cast<std::size_t>(other_net)].pins)
                        if (pin.part != part) collect_plane_targets(pin.part, plane_net, targets);
                }
                if (!targets.empty()) {
                    const Box ret_box = placed(problem.footprints[subject.footprint].on(pose.face).pads[ret_pad].box,
                                               pose.at, pose.turn);
                    Nm best_sq = std::numeric_limits<Nm>::max();
                    for (const Box& target : targets) best_sq = std::min(best_sq, squared_gap(ret_box, target));
                    if (best_sq != std::numeric_limits<Nm>::max())
                        total += static_cast<Nm>(std::llround(std::sqrt(static_cast<double>(best_sq))));
                }
            }
        }
        for (const PadGap* rule : member_rules[part]) {
            if (kernel.parked(rule->anchor)) continue;
            const Nm sq = squared_pad_gap(problem, *rule, kernel.placement()[rule->anchor], pose);
            if (sq != std::numeric_limits<Nm>::max())
                total += static_cast<Nm>(std::llround(std::sqrt(static_cast<double>(sq))));
        }
        for (const PadGap* rule : anchor_rules[part]) {
            if (kernel.parked(rule->member)) continue;
            const Nm sq = squared_pad_gap(problem, *rule, pose, kernel.placement()[rule->member]);
            if (sq != std::numeric_limits<Nm>::max())
                total += static_cast<Nm>(std::llround(std::sqrt(static_cast<double>(sq))));
        }
        return total;
    };
    const auto local_loop_score = [&](std::size_t part) -> std::pair<std::size_t, double> {
        const Part& subject = problem.parts[part];
        int net0 = no_net, net1 = no_net;
        if (subject.part_class == PartClass::crystal) {
            std::vector<int> sig_nets;
            for (const int net : subject.pad_nets) {
                if (net == no_net || problem.nets[static_cast<std::size_t>(net)].category != Category::signal) continue;
                if (std::find(sig_nets.begin(), sig_nets.end(), net) == sig_nets.end()) sig_nets.push_back(net);
            }
            if (sig_nets.size() != 2) return {0, 0.0};
            net0 = sig_nets[0];
            net1 = sig_nets[1];
        } else if (subject.part_class == PartClass::capacitor || subject.part_class == PartClass::resistor) {
            if (subject.pad_nets.size() != 2) return {0, 0.0};
            net0 = subject.pad_nets[0];
            net1 = subject.pad_nets[1];
            if (net0 == no_net || net1 == no_net || net0 == net1) return {0, 0.0};
            if (problem.nets[static_cast<std::size_t>(net0)].category != Category::signal ||
                problem.nets[static_cast<std::size_t>(net1)].category != Category::signal)
                return {0, 0.0};
        } else {
            return {0, 0.0};
        }
        const Net& first_net = problem.nets[static_cast<std::size_t>(net0)];
        const Net& second_net = problem.nets[static_cast<std::size_t>(net1)];
        const auto c0 = pad_centroid(part, static_cast<std::size_t>(net0));
        const auto c1 = pad_centroid(part, static_cast<std::size_t>(net1));
        if (!c0 || !c1) return {0, 0.0};
        const Point p0 = *c0;
        const Point p1 = *c1;
        const auto nearest_ic_pad = [&](std::size_t ic, const Net& net, Point from_pt) -> std::optional<Point> {
            if (kernel.parked(ic)) return std::nullopt;
            const Pose& ic_pose = kernel.placement()[ic];
            const Variant& ic_var = problem.footprints[problem.parts[ic].footprint].on(ic_pose.face);
            std::optional<Point> best;
            double best_d = std::numeric_limits<double>::infinity();
            for (const Pin& pin : net.pins) {
                if (pin.part != ic) continue;
                const Point centre = placed(ic_var.pads[pin.pad].centre, ic_pose.at, ic_pose.turn);
                const double dist = std::hypot(static_cast<double>(centre.x - from_pt.x),
                                               static_cast<double>(centre.y - from_pt.y));
                if (dist < best_d) {
                    best_d = dist;
                    best = centre;
                }
            }
            return best;
        };
        std::vector<std::size_t> shared_ics;
        for (const Pin& pin : first_net.pins) {
            const std::size_t ic = pin.part;
            if (ic == part || kernel.parked(ic) || problem.parts[ic].part_class != PartClass::integrated_circuit ||
                problem.parts[ic].fanout_pins <= 2)
                continue;
            if (std::find(shared_ics.begin(), shared_ics.end(), ic) != shared_ics.end()) continue;
            const bool on_second = std::any_of(second_net.pins.begin(), second_net.pins.end(),
                                               [&](const Pin& pin_b) { return pin_b.part == ic; });
            if (on_second) shared_ics.push_back(ic);
        }
        if (shared_ics.empty()) return {0, 0.0};
        std::size_t chosen = shared_ics.front();
        if (owner_of[part] && std::find(shared_ics.begin(), shared_ics.end(), *owner_of[part]) != shared_ics.end())
            chosen = *owner_of[part];
        const auto ic0 = nearest_ic_pad(chosen, first_net, p0);
        const auto ic1 = nearest_ic_pad(chosen, second_net, p1);
        if (!ic0 || !ic1) return {0, 0.0};
        const double loop_euclid = std::hypot(static_cast<double>(p0.x - ic0->x), static_cast<double>(p0.y - ic0->y)) +
                                   std::hypot(static_cast<double>(p1.x - ic1->x), static_cast<double>(p1.y - ic1->y));
        const std::size_t loop_cross = segments_hit(p0, *ic0, p1, *ic1) ? 1 : 0;
        return {loop_cross, loop_euclid};
    };
    const auto is_hot_loop_cap = [&](std::size_t part) {
        if (problem.parts[part].part_class != PartClass::capacitor) return false;
        for (const PadGap* rule : member_rules[part])
            if (rule->hot_tier == LoopTier::input_cap || rule->hot_tier == LoopTier::boot_cap ||
                rule->hot_tier == LoopTier::local_bypass || rule->hot_tier == LoopTier::output_cap)
                return true;
        if (owner_of[part]) {
            const Part& own_part = problem.parts[*owner_of[part]];
            if (own_part.field_source || (own_part.thermal_hot && own_part.fanout_pins > 2)) return true;
        }
        return false;
    };
    std::size_t turned = 0;
    const Nm start = kernel.routed_length();
    const std::vector<Point> nudge_offsets =
        pitch > 0 ? seat_ring(pitch, static_cast<Nm>(constants::turn_nudge_reach.value), {0, 0}) : std::vector<Point>{};
    const std::size_t rounds = static_cast<std::size_t>(constants::turn_rounds.value);
    for (std::size_t round = 0; round < rounds; ++round) {
        std::size_t round_turned = 0;
        for (std::size_t part = 0; part < problem.parts.size(); ++part) {
            const Part& subject = problem.parts[part];
            if (subject.fixed || subject.edge || subject.pad_nets.size() < 2) continue;
            if (subject.pad_nets.size() == 2 && subject.pad_nets.front() == subject.pad_nets.back()) continue;
            std::vector<std::pair<std::size_t, std::size_t>> part_diff_pairs;
            for (const auto& [net_p, net_n] : all_diff_pairs) {
                const bool has_p = std::find(subject.pad_nets.begin(), subject.pad_nets.end(), static_cast<int>(net_p)) !=
                                   subject.pad_nets.end();
                const bool has_n = std::find(subject.pad_nets.begin(), subject.pad_nets.end(), static_cast<int>(net_n)) !=
                                   subject.pad_nets.end();
                if (has_p && has_n) part_diff_pairs.emplace_back(net_p, net_n);
            }
            const bool hot_cap = is_hot_loop_cap(part);
            const Pose base = kernel.placement()[part];
            const std::size_t base_shield = connector_shield_sightline_hits(kernel, part, base);
            std::size_t best_shield = base_shield;
            const DiffScore base_ds = diff_crossings(part, part_diff_pairs);
            DiffScore best_ds = base_ds;
            const auto base_loop = local_loop_score(part);
            std::size_t best_loop_cross = base_loop.first;
            double best_loop_euclid = base_loop.second;
            const Nm base_pulled = kernel.pulled_length();
            Nm best_pulled = base_pulled, best_routed = kernel.routed_length();
            const Nm base_return = return_gap_of(part);
            Nm best_return = base_return;
            std::optional<Pose> best_pose;
            const auto consider_pose = [&](const Pose& candidate, bool is_nudged) {
                const std::size_t cand_shield = connector_shield_sightline_hits(kernel, part, candidate);
                const DiffScore ds = diff_crossings(part, part_diff_pairs);
                const auto [loop_cross, loop_euclid] = local_loop_score(part);
                const Nm pulled = kernel.pulled_length(), routed = kernel.routed_length();
                const Nm return_gap = return_gap_of(part);
                if (is_nudged) {
                    const bool shield_better = cand_shield < base_shield;
                    const bool diff_better =
                        cand_shield <= base_shield &&
                        std::tie(ds.all_reversed, ds.hard_cross, ds.flow_reversals) <
                        std::tie(base_ds.all_reversed, base_ds.hard_cross, base_ds.flow_reversals);
                    const bool diff_ok =
                        cand_shield <= base_shield &&
                        std::tie(ds.all_reversed, ds.hard_cross, ds.flow_reversals) <=
                        std::tie(base_ds.all_reversed, base_ds.hard_cross, base_ds.flow_reversals);
                    const bool loop_better =
                        base_loop.first > 0 && diff_ok &&
                        std::tie(loop_cross, loop_euclid) < std::tie(base_loop.first, base_loop.second);
                    const bool cap_better =
                        hot_cap && diff_ok && loop_cross <= base_loop.first &&
                        std::tie(pulled, return_gap) < std::tie(base_pulled, base_return);
                    if (!shield_better && !diff_better && !loop_better && !cap_better) return;
                }
                if (std::tie(cand_shield, ds.all_reversed, ds.hard_cross, ds.flow_reversals, ds.diff_span, loop_cross,
                             loop_euclid, pulled, routed, return_gap) <
                    std::tie(best_shield, best_ds.all_reversed, best_ds.hard_cross, best_ds.flow_reversals,
                             best_ds.diff_span, best_loop_cross, best_loop_euclid, best_pulled, best_routed,
                             best_return)) {
                    best_shield = cand_shield;
                    best_ds = ds;
                    best_loop_cross = loop_cross;
                    best_loop_euclid = loop_euclid;
                    best_pulled = pulled;
                    best_routed = routed;
                    best_return = return_gap;
                    best_pose = candidate;
                }
            };
            for (int quarter = 1; quarter < turn_count; ++quarter) {
                Pose pose = base;
                pose.turn = combined(base.turn, static_cast<Turn>(quarter));
                if (kernel.move(part, pose)) {
                    consider_pose(pose, false);
                    if (!kernel.move(part, base)) kernel.force({{part, base}});
                } else if (!part_diff_pairs.empty() || base_loop.first > 0 || hot_cap || base_shield > 0) {
                    for (const Point by : nudge_offsets) {
                        if (by.x == 0 && by.y == 0) continue;
                        Pose nudged = pose;
                        nudged.at = shifted(base.at, by);
                        if (!kernel.move(part, nudged)) continue;
                        consider_pose(nudged, true);
                        if (!kernel.move(part, base)) kernel.force({{part, base}});
                        break;
                    }
                }
            }
            if (best_pose && kernel.move(part, *best_pose)) {
                ++turned;
                ++round_turned;
            }
        }
        if (round_turned == 0) break;
    }
    const std::vector<DiffPassiveCouple> diff_couples = diff_pair_passive_couples(problem);
    for (const DiffPassiveCouple& couple : diff_couples) {
        const std::size_t a = couple.first;
        const std::size_t b = couple.second;
        const Part& part_a = problem.parts[a];
        const Part& part_b = problem.parts[b];
        if (kernel.parked(a) || kernel.parked(b) || part_a.fixed || part_b.fixed ||
            part_a.edge || part_b.edge || part_a.corner || part_b.corner)
            continue;
        if (part_a.footprint != part_b.footprint) continue;
        const Pose pose_a = kernel.placement()[a];
        const Pose pose_b = kernel.placement()[b];
        if (pose_a.face != pose_b.face) continue;
        const std::vector<DiffPassiveCouple> single_couple{couple};
        const DiffPassiveCrossRef base_ref = diff_passive_cross_ref(kernel, a, single_couple);
        if (!base_ref.active()) continue;
        const Variant& var_b = problem.footprints[part_b.footprint].on(pose_b.face);
        const auto partner_pt_for = [&](std::size_t self_pad, const Pose& pb) -> std::optional<Point> {
            if (self_pad == couple.first_pad && couple.second_pad < var_b.pads.size())
                return placed(var_b.pads[couple.second_pad].centre, pb.at, pb.turn);
            if (!couple.other_nets) return std::nullopt;
            __int128 sx = 0, sy = 0;
            std::size_t cnt = 0;
            for (std::size_t p = 0; p < var_b.pads.size() && p < part_b.pad_nets.size(); ++p) {
                if (part_b.pad_nets[p] != static_cast<int>(couple.other_nets->second)) continue;
                const Point pt = placed(var_b.pads[p].centre, pb.at, pb.turn);
                sx += pt.x;
                sy += pt.y;
                ++cnt;
            }
            if (cnt == 0) return std::nullopt;
            return Point{static_cast<Nm>(sx / static_cast<__int128>(cnt)),
                         static_cast<Nm>(sy / static_cast<__int128>(cnt))};
        };
        const auto count_crosses = [&](const Pose& pa, const Pose& pb) -> std::size_t {
            DiffPassiveCrossRef ref = base_ref;
            for (auto& side : ref.sides) {
                const auto pt = partner_pt_for(side.self_pad, pb);
                if (!pt) return 0;
                side.partner_pt = *pt;
            }
            return diff_passive_crosses(problem, ref, a, pa);
        };
        const std::size_t cross_before = count_crosses(pose_a, pose_b);
        if (cross_before == 0) continue;
        Pose cand_a = pose_b;
        Pose cand_b = pose_a;
        if (couple.first_pad != couple.second_pad) {
            cand_a.turn = combined(cand_a.turn, Turn::half);
            cand_b.turn = combined(cand_b.turn, Turn::half);
        }
        if (count_crosses(cand_a, cand_b) >= cross_before) continue;
        const Snapshot before = kernel.snapshot();
        if (!kernel.move_many({{a, cand_a}, {b, cand_b}})) {
            kernel.restore(before);
            continue;
        }
        turned += 2;
    }
    return {turned, start - kernel.routed_length()};
}

bool turn_in_place(Kernel& kernel, std::size_t part) {
    const Pose from = kernel.placement()[part];
    const std::size_t shut = shut_count(kernel);
    const Snapshot before = kernel.snapshot();
    for (int quarter = 1; quarter < turn_count; ++quarter) {
        Pose pose = from;
        pose.turn = combined(from.turn, static_cast<Turn>(quarter));
        if (!kernel.move(part, pose)) continue;
        if (shut_count(kernel) < shut) return true;
        kernel.restore(before);
    }
    return false;
}

bool shift_tied(Kernel& kernel, std::size_t part, std::size_t rival, const std::vector<Point>& offsets) {
    const Problem& problem = kernel.problem();
    std::vector<std::size_t> set{part};
    for (std::size_t index = 0; index < set.size(); ++index) {
        const auto follow = [&](const PadGap& tie) {
            if (tie.anchor == set[index] && tie.member != rival && !problem.parts[tie.member].fixed &&
                std::find(set.begin(), set.end(), tie.member) == set.end())
                set.push_back(tie.member);
        };
        for (const PadGap& tie : problem.constraints.pad_gaps) follow(tie);
        for (const PadGap& tie : problem.constraints.soft_gaps) follow(tie);
    }
    if (set.size() == 1) return false;
    const std::size_t shut = shut_count(kernel);
    for (const Point by : offsets) {
        if (by.x == 0 && by.y == 0) continue;
        std::vector<Move> moves;
        for (const std::size_t member : set) {
            Pose pose = kernel.placement()[member];
            pose.at = shifted(pose.at, by);
            moves.push_back({member, pose});
        }
        const Snapshot before = kernel.snapshot();
        if (!kernel.force(moves)) continue;
        const bool sound = std::none_of(set.begin(), set.end(), [&](std::size_t member) { return kernel.breach(member).has_value(); });
        if (sound && shut_count(kernel) < shut) return true;
        kernel.restore(before);
    }
    return false;
}

std::vector<RepairRow> clear_plug_paths(Kernel& kernel, const SqueezeOptions& settings, const Bundles& clusters) {
    const Problem& problem = kernel.problem();
    std::vector<RepairRow> rows;
    std::set<std::pair<std::size_t, std::size_t>> seen;
    const std::vector<Point> near = seat_ring(settings.pitch, static_cast<Nm>(constants::aside_reach.value), {0, 0});
    const std::vector<Point> wide = seat_ring(static_cast<Nm>(constants::far_pitch.value), static_cast<Nm>(constants::wide_reach.value), {0, 0});
    const char* const rule = "plug path";
    for (;;) {
        std::optional<Violation> next;
        for (const Violation& violation : kernel.violations())
            if (violation.kind == Breach::plug_path && seen.insert({violation.part, violation.other}).second) {
                next = violation;
                break;
            }
        if (!next) break;
        const std::size_t owner = next->part, blocker = next->other;
        const std::string subject = problem.parts[owner].reference +
            (blocker != owner ? " / " + problem.parts[blocker].reference : std::string());
        const auto attempt = [&](RepairRow row, const auto& step) {
            row.before = shut_count(kernel);
            const std::vector<Violation> known = kernel.violations();
            const Snapshot snap = kernel.snapshot();
            const bool done = step();
            row.after = shut_count(kernel);
            const std::string added = done ? added_breach(kernel, known, kernel.violations()) : std::string();
            row.kept = done && row.after < row.before && added.empty();
            if (done && !added.empty()) row.action += "; refused: it adds " + added;
            if (!row.kept) {
                kernel.restore(snap);
                row.after = row.before;
            }
            rows.push_back(row);
            return row.kept;
        };
        std::vector<std::size_t> movers;
        for (const std::size_t mover : {owner, blocker})
            if (std::find(movers.begin(), movers.end(), mover) == movers.end() && !problem.parts[mover].fixed &&
                !problem.parts[mover].corner)
                movers.push_back(mover);
        if (!problem.parts[owner].fixed && !problem.parts[owner].edge &&
            attempt({"0", rule, subject, "turn " + problem.parts[owner].reference + " where it stands"}, [&] { return turn_in_place(kernel, owner); }))
            continue;
        bool done = false;
        for (const std::size_t mover : movers) {
            if (problem.parts[mover].edge) continue;
            done = attempt({"2", rule, subject, "move " + problem.parts[mover].reference + " to the nearest legal seat"},
                           [&] { return (kernel.movable_alone(mover) || kernel.release(mover)) && (steps_aside(kernel, mover, near) || steps_aside(kernel, mover, wide)); });
            if (done) break;
        }
        if (done) continue;
        for (const std::size_t mover : movers) {
            if (problem.parts[mover].edge) continue;
            const std::size_t rival = mover == owner ? blocker : owner;
            done = attempt({"2", rule, subject, "move " + problem.parts[mover].reference + " with the parts tied to it"},
                           [&] { return shift_tied(kernel, mover, rival, near) || shift_tied(kernel, mover, rival, wide); });
            if (done) break;
        }
        if (done) continue;
        for (const std::size_t mover : movers) {
            if (problem.parts[mover].edge) continue;
            const std::vector<std::size_t>& unit = clusters.units[clusters.unit_of[mover]];
            const std::string name = problem.parts[mover].reference;
            done = attempt({"3", rule, subject, "re-home the cluster of " + name}, [&] { return rehome(kernel, unit); }) ||
                   attempt({"4", rule, subject, "widen every side one step at a time and re-home the cluster of " + name}, [&] {
                       for (std::size_t step = 0; step < static_cast<std::size_t>(constants::widen_steps.value); ++step) {
                           for (const Side side : {Side::north, Side::south, Side::west, Side::east})
                               open_side(kernel, settings, side, settings.first_step);
                           if (rehome(kernel, unit)) return true;
                       }
                       return false;
                   });
            if (done) break;
        }
    }
    return rows;
}

std::string convergence_text(const StageResult& result, std::size_t left) {
    std::ostringstream text;
    std::size_t kept = 0;
    for (const RepairRow& row : result.repairs) kept += row.kept ? 1 : 0;
    text << "CONVERGENCE: " << result.inherited << " breaches of staged rules (connector spacing, plug paths, face pairs, protection orders) handed over by the placer; "
         << kept << " repair steps kept of " << result.repairs.size() << " tried; " << left << " left\n"
         << "level | rule | subject | action | breaches before>after | kept\n";
    for (const RepairRow& row : result.repairs)
        text << row.level << " | " << row.rule << " | " << row.subject << " | " << row.action << " | " << row.before << ">"
             << row.after << " | " << (row.kept ? "yes" : "no") << "\n";
    return text.str();
}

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
         << after << " mm2 (" << percent * (after - before) / before << "%)\n"
         << "  routed airwire " << to_mm(report.routed_before) << " to " << to_mm(report.routed_after) << " mm\n"
         << "  " << kept << " of " << report.attempts.size() << " edge steps kept, " << relocated
         << " relocations, " << pushed << " pushes, " << sunk << " parts sunk to the rear, " << freed << " jams freed (" << ejected
         << " by moving neighbours aside in a chain, " << rehomed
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

std::string refusals(const Kernel& kernel, std::size_t part, const std::vector<Point>& offsets) {
    const Problem& problem = kernel.problem();
    const Pose from = kernel.placement()[part];
    std::map<std::string, std::size_t> tally;
    for (const Point by : offsets) {
        if (by.x == 0 && by.y == 0) continue;
        const auto refused = kernel.rejection(part, {shifted(from.at, by), from.turn, from.face});
        if (!refused) continue;
        const std::size_t against = refused->part == part ? refused->other : refused->part;
        ++tally[std::string(breach_name(refused->kind)) + (against < problem.parts.size() && against != part ? " against " + problem.parts[against].reference : std::string())];
    }
    std::vector<std::pair<std::size_t, std::string>> ranked;
    for (const auto& [what, count] : tally) ranked.emplace_back(count, what);
    std::sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) { return a.first != b.first ? a.first > b.first : a.second < b.second; });
    std::string text;
    for (std::size_t index = 0; index < ranked.size() && index < straggler_rows; ++index)
        text += (index ? ", " : "") + ranked[index].second + " (" + std::to_string(ranked[index].first) + " seats)";
    return text;
}

std::vector<RepairRow> legalise_rest(Kernel& kernel, const SqueezeOptions& settings) {
    const Problem& problem = kernel.problem();
    std::vector<RepairRow> rows;
    std::set<std::tuple<int, std::size_t, std::size_t>> seen;
    const std::vector<Point> near = seat_ring(settings.pitch, static_cast<Nm>(constants::aside_reach.value), {0, 0});
    const std::vector<Point> wide = seat_ring(static_cast<Nm>(constants::far_pitch.value), static_cast<Nm>(constants::wide_reach.value), {0, 0});
    for (;;) {
        std::optional<Violation> next;
        for (const Violation& violation : kernel.violations())
            if (violation.kind != Breach::connector_gap && violation.kind != Breach::plug_path && violation.kind != Breach::stub &&
                seen.insert({static_cast<int>(violation.kind), std::min(violation.part, violation.other),
                             std::max(violation.part, violation.other)}).second) {
                next = violation;
                break;
            }
        if (!next) break;
        std::vector<std::size_t> movers{next->part};
        if (next->other != next->part && next->other < problem.parts.size()) movers.push_back(next->other);
        std::stable_sort(movers.begin(), movers.end(), [&](std::size_t a, std::size_t b) {
            return problem.parts[a].fanout_pins < problem.parts[b].fanout_pins;
        });
        const std::string subject = problem.parts[next->part].reference +
            (movers.size() > 1 ? " / " + problem.parts[next->other].reference : std::string());
        for (const std::size_t mover : movers) {
            if (problem.parts[mover].fixed || problem.parts[mover].corner || problem.parts[mover].edge) continue;
            RepairRow row{"2", std::string(breach_name(next->kind)), subject,
                          "move " + problem.parts[mover].reference + " to the nearest legal seat"};
            row.before = kernel.violations().size();
            const std::vector<Violation> known = kernel.violations();
            const Snapshot snap = kernel.snapshot();
            const bool freed = kernel.movable_alone(mover) || kernel.release(mover);
            const bool done = freed && (steps_aside(kernel, mover, near) || steps_aside(kernel, mover, wide));
            row.after = kernel.violations().size();
            const std::string added = done ? added_breach(kernel, known, kernel.violations()) : std::string();
            row.kept = done && row.after < row.before && added.empty();
            if (done && !added.empty()) row.action += "; refused: it adds " + added;
            if (!freed) row.action += "; it owns a copper pour and cannot leave it";
            else if (!done) row.action += "; seats nearby refused by " + refusals(kernel, mover, near);
            if (!row.kept) {
                kernel.restore(snap);
                row.after = row.before;
            }
            rows.push_back(row);
            if (row.kept) break;
        }
    }
    return rows;
}

std::vector<RepairRow> seat_taps(Kernel& kernel, const SqueezeOptions& settings) {
    const Problem& problem = kernel.problem();
    std::vector<RepairRow> rows;
    const auto unmet = [&] {
        const auto found = kernel.violations();
        return static_cast<std::size_t>(std::count_if(found.begin(), found.end(),
            [](const Violation& violation) { return violation.kind == Breach::stub; }));
    };
    std::vector<std::size_t> tap_order(problem.constraints.taps.size());
    for (std::size_t i = 0; i < tap_order.size(); ++i) tap_order[i] = i;
    std::stable_sort(tap_order.begin(), tap_order.end(), [&](std::size_t a, std::size_t b) {
        const Tap& ta = problem.constraints.taps[a];
        const Tap& tb = problem.constraints.taps[b];
        const std::size_t pa = problem.nets[static_cast<std::size_t>(ta.net)].pins.size();
        const std::size_t pb = problem.nets[static_cast<std::size_t>(tb.net)].pins.size();
        return std::tie(ta.limit, pa, a) < std::tie(tb.limit, pb, b);
    });
    for (const std::size_t tap_idx : tap_order) {
        const Tap& rule = problem.constraints.taps[tap_idx];
        const bool waiting = kernel.parked(rule.part);
        const auto broken = [&] {
            const auto found = kernel.violations();
            return std::any_of(found.begin(), found.end(), [&](const Violation& violation) {
                return violation.kind == Breach::stub && violation.part == rule.part;
            });
        };
        if (!waiting && !broken()) continue;
        const std::size_t staged = unmet_count(kernel);
        const auto take = [&](const Pose& pose) {
            const Snapshot held = kernel.snapshot();
            if (!(kernel.parked(rule.part) ? kernel.seat(rule.part, pose) : kernel.move(rule.part, pose))) return false;
            if (unmet_count(kernel) <= staged) return true;
            kernel.restore(held);
            return false;
        };
        const Pose from = kernel.placement()[rule.part];
        const Variant& variant = problem.footprints[problem.parts[rule.part].footprint].on(from.face);
        const Box pad = variant.pads[rule.pad].copper();
        const Nm reach = rule.limit + kernel.tap_room(rule) + std::max(pad.width(), pad.height());
        if (!waiting && !kernel.movable_alone(rule.part) && !kernel.release(rule.part)) continue;
        std::vector<Point> centres;
        for (const Pin& pin : problem.nets[static_cast<std::size_t>(rule.net)].pins) {
            if (pin.part == rule.part || kernel.parked(pin.part) || problem.parts[pin.part].part_class == PartClass::test_point) continue;
            const Pose mate = kernel.placement()[pin.part];
            const Box land = placed(problem.footprints[problem.parts[pin.part].footprint].on(mate.face).pads[pin.pad].copper(), mate.at, mate.turn);
            centres.push_back(Point{(land.x0 + land.x1) / 2 - (land.x0 + land.x1) / 2 % settings.pitch,
                                    (land.y0 + land.y1) / 2 - (land.y0 + land.y1) / 2 % settings.pitch});
        }
        std::vector<std::pair<double, Pose>> seats;
        std::vector<Face> faces{from.face};
        if (problem.footprints[problem.parts[rule.part].footprint].flippable && !problem.parts[rule.part].top_only)
            faces.push_back(from.face == Face::top ? Face::bottom : Face::top);
        const std::vector<Point> ring = seat_ring(settings.pitch, reach, {0, 0});
        for (const Point centre : centres)
            for (const Point by : ring) {
                const Point at = shifted(centre, by);
                const double away = std::hypot(static_cast<double>(at.x - from.at.x), static_cast<double>(at.y - from.at.y));
                for (const Face face : faces)
                    for (int turn = 0; turn < turn_count; ++turn) seats.push_back({away, Pose{at, static_cast<Turn>(turn), face}});
            }
        const Nm coarse = static_cast<Nm>(constants::far_pitch.value);
        const std::vector<Point> beside = seat_ring(coarse, rule.limit, {0, 0});
        for (std::size_t first = 0; first < centres.size(); ++first) {
            std::optional<std::size_t> nearest;
            double best = 0;
            for (std::size_t second = 0; second < centres.size(); ++second) {
                const double apart = std::hypot(static_cast<double>(centres[first].x - centres[second].x),
                                                static_cast<double>(centres[first].y - centres[second].y));
                if (second != first && apart > 0 && (!nearest || apart < best)) {
                    nearest = second;
                    best = apart;
                }
            }
            if (!nearest) continue;
            const auto steps = static_cast<std::size_t>(best / static_cast<double>(coarse));
            for (std::size_t step = 1; step < steps; ++step) {
                const double share = static_cast<double>(step) / static_cast<double>(steps);
                const Point on{centres[first].x + static_cast<Nm>(share * static_cast<double>(centres[*nearest].x - centres[first].x)),
                               centres[first].y + static_cast<Nm>(share * static_cast<double>(centres[*nearest].y - centres[first].y))};
                const Point snapped{on.x - on.x % settings.pitch, on.y - on.y % settings.pitch};
                for (const Point by : beside) {
                    const Point at = shifted(snapped, by);
                    const double away = std::hypot(static_cast<double>(at.x - from.at.x), static_cast<double>(at.y - from.at.y));
                    for (const Face face : faces)
                    for (int turn = 0; turn < turn_count; ++turn) seats.push_back({away, Pose{at, static_cast<Turn>(turn), face}});
                }
            }
        }
        std::stable_sort(seats.begin(), seats.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        RepairRow row{"2", rule.source, problem.parts[rule.part].reference, "move the test point to a pad of its net or onto the path between two"};
        row.before = unmet();
        const Snapshot snap = kernel.snapshot();
        bool done = false;
        seats.erase(std::remove_if(seats.begin(), seats.end(), [&](const auto& seat) {
            return seat.second.face == Face::bottom && kernel.crowds_escape(rule.part, seat.second);
        }), seats.end());
        for (std::size_t index = 0; !done && index < seats.size(); ++index) done = take(seats[index].second);
        const std::vector<Point> near = seat_ring(settings.pitch, static_cast<Nm>(constants::aside_reach.value), {0, 0});
        for (std::size_t index = 0, tried = 0; !waiting && !done && index < seats.size() && tried < static_cast<std::size_t>(constants::tap_evictions.value); ++index) {
            const Probe probe = kernel.probe({{rule.part, seats[index].second}});
            if (!probe.placeable || probe.blockers.empty()) continue;
            ++tried;
            done = takes_seat(kernel, rule.part, seats[index].second, near);
        }
        const std::vector<Point> wide = seat_ring(static_cast<Nm>(constants::far_pitch.value), static_cast<Nm>(constants::wide_reach.value), {0, 0});
        const int small_limit = static_cast<int>(constants::small_pins.value);
        std::map<std::size_t, int> blocker_fails;
        std::vector<std::size_t> blocker_owners;
        for (std::size_t index = 0, tried = 0; waiting && !done && index < seats.size() && tried < static_cast<std::size_t>(constants::tap_evictions.value); ++index) {
            auto refused = kernel.seat_rejection(rule.part, seats[index].second);
            if (!refused || refused->kind != Breach::overlap || refused->other >= problem.parts.size()) continue;
            const std::size_t first_id = refused->other;
            const Part& first_blocker = problem.parts[first_id];
            if (first_id == rule.part || first_blocker.fixed || first_blocker.connector ||
                first_blocker.field_source || first_blocker.fanout_pins > small_limit) continue;
            if (blocker_fails[first_id] >= 4) continue;
            ++tried;
            const Snapshot held = kernel.snapshot();
            const Box keep_clear = grown(gate_at(problem, rule.part, seats[index].second), problem.rules.copper_clearance);
            const auto push_clear = [&](std::size_t blocker, const std::vector<Point>& offsets) {
                const Pose from_b = kernel.placement()[blocker];
                for (const Point by : offsets) {
                    if (by.x == 0 && by.y == 0) continue;
                    for (int quarter = 0; quarter < turn_count; ++quarter) {
                        const Pose cand{shifted(from_b.at, by), combined(from_b.turn, static_cast<Turn>(quarter)), from_b.face};
                        if (overlaps(gate_at(problem, blocker, cand), keep_clear)) continue;
                        if (kernel.crowds_escape(blocker, cand)) continue;
                        if (kernel.move(blocker, cand)) return true;
                    }
                }
                return false;
            };
            bool cleared = false;
            std::size_t failed_at = first_id;
            std::string why_fail;
            for (int step = 0; step < 6; ++step) {
                const std::size_t blocker = refused->other;
                failed_at = blocker;
                const Part& bpart = problem.parts[blocker];
                if (blocker == rule.part || bpart.fixed || bpart.connector || bpart.field_source || bpart.fanout_pins > small_limit) { why_fail = "immov:" + bpart.reference; break; }
                if (blocker < problem.ownership.size() && problem.ownership[blocker].owner) {
                    const std::size_t ow = *problem.ownership[blocker].owner;
                    if (std::find(blocker_owners.begin(), blocker_owners.end(), ow) == blocker_owners.end())
                        blocker_owners.push_back(ow);
                }
                if (!kernel.movable_alone(blocker) && !kernel.release(blocker)) { why_fail = "rel:" + bpart.reference; break; }
                if (!push_clear(blocker, near) && !push_clear(blocker, wide)) { why_fail = "push:" + bpart.reference; break; }
                refused = kernel.seat_rejection(rule.part, seats[index].second);
                if (!refused) { cleared = true; break; }
                if (refused->kind != Breach::overlap || refused->other >= problem.parts.size()) {
                    why_fail = "other";
                    break;
                }
            }
            if (cleared && take(seats[index].second)) {
                done = true;
                break;
            }
            ++blocker_fails[first_id];
            if (failed_at != first_id && why_fail.rfind("immov:", 0) == 0)
                ++blocker_fails[failed_at];
            kernel.restore(held);
        }
        if (!done) {
            const std::size_t illegal = kernel.violations().size();
            std::vector<std::size_t> mates;
            for (const Pin& pin : problem.nets[static_cast<std::size_t>(rule.net)].pins)
                if (pin.part != rule.part && !kernel.parked(pin.part) && std::find(mates.begin(), mates.end(), pin.part) == mates.end())
                    mates.push_back(pin.part);
            for (const std::size_t ow : blocker_owners)
                if (!kernel.parked(ow) && std::find(mates.begin(), mates.end(), ow) == mates.end())
                    mates.push_back(ow);
            for (std::size_t mate = 0; !done && mate < mates.size(); ++mate) {
                const std::vector<char> under = owned_under(problem, mates[mate]);
                if (park_owned(kernel, under) == 0) {
                    kernel.restore(snap);
                    continue;
                }
                bool seated = false;
                for (std::size_t index = 0; !seated && index < seats.size(); ++index) seated = take(seats[index].second);
                done = seated &&
                       construct_owned(kernel, settings.pitch, static_cast<Nm>(constants::construct_reach.value), false, &under).unseated.empty() &&
                       (waiting ? kernel.violations().size() <= illegal : kernel.violations().size() < illegal);
                if (!done) kernel.restore(snap);
                else row.action += "; the parts owned by " + problem.parts[mates[mate]].reference + " were seated again around it";
            }
        }
        row.after = unmet();
        row.kept = done && (waiting || row.after < row.before);
        if (!row.kept) {
            kernel.restore(snap);
            row.after = row.before;
            std::map<std::string, std::size_t> tally;
            for (const auto& seat : seats)
                if (const auto refused = waiting ? kernel.seat_rejection(rule.part, seat.second) : kernel.rejection(rule.part, seat.second))
                    ++tally[std::string(breach_name(refused->kind)) + " " +
                            (refused->other < problem.parts.size() && refused->other != rule.part ? problem.parts[refused->other].reference : std::string("board"))];
            std::vector<std::pair<std::size_t, std::string>> ranked;
            for (const auto& [name, hits] : tally) ranked.push_back({hits, name});
            std::sort(ranked.rbegin(), ranked.rend());
            row.action += "; " + std::to_string(seats.size()) + " seats tried:";
            for (std::size_t index = 0; index < ranked.size() && index < straggler_rows; ++index)
                row.action += " " + std::to_string(ranked[index].first) + " " + ranked[index].second + ";";
        }
        rows.push_back(row);
    }
    return rows;
}

void open_spacing(Kernel& kernel, const SqueezeOptions& settings, SpreadReport& report) {
    const auto closed = [&] {
        const auto found = kernel.violations();
        return static_cast<std::size_t>(std::count_if(found.begin(), found.end(),
            [](const Violation& violation) { return violation.kind == Breach::spacing; }));
    };
    for (const Part& part : kernel.problem().parts) report.widest = std::max(report.widest, part.spacing);
    report.before = report.after = kernel.board();
    report.closed_before = report.closed_after = closed();
    if (report.widest == 0) return;
    std::string blocker;
    for (;;) {
        for (std::size_t moved = separate(kernel, settings, Breach::spacing); moved > 0; moved = separate(kernel, settings, Breach::spacing))
            report.moved += moved;
        if (closed() > 0) legalise(kernel, settings, blocker);
        report.closed_after = closed();
        if (report.closed_after == 0 || report.rounds == static_cast<std::size_t>(constants::spread_rounds.value)) break;
        for (const Side side : {Side::north, Side::south, Side::west, Side::east}) open_side(kernel, settings, side, report.widest);
        ++report.rounds;
    }
    report.after = kernel.board();
    if (report.closed_after == 0) return;
    std::string left;
    std::size_t shown = 0;
    for (const Violation& violation : kernel.violations()) {
        if (violation.kind != Breach::spacing || ++shown > straggler_rows) continue;
        left += " " + kernel.problem().parts[violation.part].reference + "/" + kernel.problem().parts[violation.other].reference;
    }
    throw LayoutError("layout: " + std::to_string(report.closed_after) + " courtyard gaps asked for by the density setting are still closed after the outline was opened " +
                      std::to_string(report.rounds) + " times:" + left + "; first obstacle: " + blocker);
}

void repair_start(Kernel& kernel, const SqueezeOptions& settings, StageResult& result, const std::function<void(bool)>& mark) {
    for (const Tap& rule : kernel.problem().constraints.taps) {
        const Constraints& stated = kernel.problem().constraints;
        const auto tied = [&](const PadGap& gap) { return gap.anchor == rule.part || gap.member == rule.part; };
        if (std::any_of(stated.soft_gaps.begin(), stated.soft_gaps.end(), tied) || std::any_of(stated.pad_gaps.begin(), stated.pad_gaps.end(), tied))
            continue;
        if (kernel.parked(rule.part) || (!kernel.movable_alone(rule.part) && !kernel.release(rule.part))) continue;
        kernel.park(rule.part);
    }
    const std::size_t gaps_inherited = gap_count(kernel) + shut_count(kernel);
    mark(false);
    result.repairs = separate_connectors(kernel, settings, bundle(kernel.problem()));
    mark(true);
    result.attract = attract(kernel, settings.pitch, static_cast<Nm>(constants::sink_reach.value));
    result.order = lead_first(kernel, settings.pitch);
    std::vector<RepairRow> more = repair_inherited(kernel, settings, bundle(kernel.problem()), result.inherited);
    result.repairs.insert(result.repairs.end(), more.begin(), more.end());
    std::vector<RepairRow> rest = legalise_rest(kernel, settings);
    result.repairs.insert(result.repairs.end(), rest.begin(), rest.end());
    std::vector<RepairRow> paths = clear_plug_paths(kernel, settings, bundle(kernel.problem()));
    result.repairs.insert(result.repairs.end(), paths.begin(), paths.end());
    std::vector<RepairRow> taps = seat_taps(kernel, settings);
    result.repairs.insert(result.repairs.end(), taps.begin(), taps.end());
    for (std::size_t round = 1; round < static_cast<std::size_t>(constants::repair_rounds.value) && unmet_count(kernel) > 0; ++round) {
        const std::size_t before = unmet_count(kernel);
        std::size_t again = 0;
        for (std::vector<RepairRow> rows : {repair_inherited(kernel, settings, bundle(kernel.problem()), again), legalise_rest(kernel, settings),
                                            clear_plug_paths(kernel, settings, bundle(kernel.problem()))})
            result.repairs.insert(result.repairs.end(), rows.begin(), rows.end());
        taps = seat_taps(kernel, settings);
        result.repairs.insert(result.repairs.end(), taps.begin(), taps.end());
        if (unmet_count(kernel) >= before) break;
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

std::size_t start_debt(const Kernel& kernel) { return unmet_count(kernel) + gap_count(kernel) + shut_count(kernel); }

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

LaidProblem lay_problem(const Problem& stated, const Placement& handed, const LayFlags& flags, const SearchChoice& choice) {
    const auto rear = [](const Placement& placement) {
        return static_cast<std::size_t>(std::count_if(placement.begin(), placement.end(),
            [](const Pose& pose) { return pose.face == Face::bottom; }));
    };
    StageResult result;
    result.rear_before = rear(handed);
    SqueezeOptions settings = default_squeeze();
    settings.order = choice.order;
    settings.plan_skip = choice.plan_skip;
    settings.workers = choice.workers > 0 ? choice.workers : static_cast<std::size_t>(constants::squeeze_workers.value);
    Placement placement = handed;
    Board seated_board;
    {
        const Problem whole = without_density(stated);
        Kernel gathering(whole, handed);
        separate_connectors(gathering, settings, bundle(whole));
        result.paths = seat_path_units(gathering, settings);
        placement = gathering.placement();
        seated_board = gathering.board();
    }
    Problem problem = without_cut(stated, result.paths.cut);
    if (!result.paths.relaxed_parts.empty()) {
        std::vector<char> relaxed(problem.parts.size(), 0);
        for (const std::size_t part : result.paths.relaxed_parts)
            if (part < relaxed.size()) relaxed[part] = 1;
        const Nm slack = hold_policy().hold_slack;
        for (PadGap& rule : problem.constraints.pad_gaps)
            if (!rule.path && rule.derived && rule.rigid && rule.sense == Sense::at_most &&
                (relaxed[rule.member] || relaxed[rule.anchor]))
                rule.limit = std::max(rule.limit, std::max(rule.reach, pad_gap_length(problem, rule, placement)) + slack);
    }
    for (PadGap& rule : problem.constraints.pad_gaps)
        if (rule.path && rule.derived && rule.rigid &&
            pair_faced_under(problem, seated_board, rule.anchor, placement[rule.anchor], rule.member, placement[rule.member], rule.or_under))
            rule.limit = std::min(rule.limit, std::max(rule.reach, pad_gap_length(problem, rule, placement)) + hold_policy().hold_slack);
    const Problem dense = without_density(problem);
    Kernel attracted(dense, placement);
    attracted.set_board(seated_board);
    const auto listed = [&](const char* when) {
        std::string text = std::string("ILLEGAL ") + when + ":";
        const Problem& entry = attracted.problem();
        std::size_t shown = 0;
        for (const Violation& violation : attracted.violations()) {
            if (++shown > straggler_rows) break;
            text += " " + std::string(breach_name(violation.kind)) + ":" + entry.parts[violation.part].reference + "/" +
                    (violation.other < entry.parts.size() ? entry.parts[violation.other].reference : "board");
        }
        return text + " (" + std::to_string(attracted.violations().size()) + ")\n";
    };
    std::string illegal_entry, illegal_separated;
    if (flags.construct) {
        result.construct = construct_owned(attracted, settings.pitch, static_cast<Nm>(constants::construct_reach.value), true);
        if (!result.construct->unseated.empty())
            throw LayoutError("layout: no seat by rule for some owned parts\n" + construct_summary(*result.construct));
    }
    repair_start(attracted, settings, result, [&](bool separated) { (separated ? illegal_separated : illegal_entry) = listed(separated ? "after connector separation" : "handed over"); });
    for (std::size_t ri = 0; ri < problem.constraints.pad_gaps.size(); ++ri)
        if (attracted.pad_gap_limit(ri) > problem.constraints.pad_gaps[ri].limit)
            problem.constraints.pad_gaps[ri].limit = attracted.pad_gap_limit(ri);
    {
        const std::size_t left = start_debt(attracted);
        result.convergence = result.paths.report + (result.construct ? construct_summary(*result.construct) : std::string()) + convergence_text(result, left) + illegal_entry + illegal_separated + listed("after repair");
        const Problem& entry = attracted.problem();
        for (const PadGap& rule : entry.constraints.soft_gaps)
            if (rule.same_face && !pair_faced_under(entry, attracted.board(), rule.anchor, attracted.placement()[rule.anchor], rule.member,
                                                    attracted.placement()[rule.member], rule.or_under))
                result.convergence += "LEFT " + entry.parts[rule.member].reference + " -> " + entry.parts[rule.anchor].reference +
                                      " (" + rule.source + ") on the other face: " + seat_obstacles(attracted, rule, settings.pitch) + "\n";
        for (const auto& [lead, part] : path_face_pairs(entry))
            if (attracted.placement()[lead].face != attracted.placement()[part].face)
                result.convergence += "LEFT " + entry.parts[part].reference + " off the face of " + entry.parts[lead].reference +
                                      ", the face of their heavy-current path\n";
        for (const NetOrder& rule : net_orders_of(entry)) {
            if (net_order_met(entry, rule, attracted.placement(), rule.lead, nullptr)) continue;
            const auto at = [&](std::size_t part) {
                const Pose& pose = attracted.placement()[part];
                std::ostringstream out;
                out << entry.parts[part].reference << " at " << to_mm(pose.at.x) << "," << to_mm(pose.at.y)
                    << (pose.face == Face::top ? " top" : " rear") << ", "
                    << std::sqrt(static_cast<double>(squared_net_gap(entry, rule.anchor, attracted.placement()[rule.anchor], rule.anchor_names,
                                                                     part, pose, rule.net))) / static_cast<double>(to_nm(1.0))
                    << " mm from the pin";
                return out.str();
            };
            std::string text = "LEFT protection order: " + at(rule.lead) + "; nearer:";
            const Nm lead = squared_net_gap(entry, rule.anchor, attracted.placement()[rule.anchor], rule.anchor_names, rule.lead,
                                            attracted.placement()[rule.lead], rule.net);
            for (const std::size_t rival : rule.rivals)
                if (squared_net_gap(entry, rule.anchor, attracted.placement()[rule.anchor], rule.anchor_names, rival,
                                    attracted.placement()[rival], rule.net) < lead)
                    text += " " + at(rival) + (entry.parts[rival].fixed ? " (fixed)" : "") + ";";
            result.convergence += text + "\n";
        }
        for (const Violation& violation : attracted.violations())
            if (violation.kind == Breach::connector_gap)
                result.convergence += "LEFT connector spacing " + entry.parts[violation.part].reference + " / " +
                                      entry.parts[violation.other].reference + "\n";
        std::string shut;
        for (const Violation& violation : attracted.violations()) {
            if (violation.kind != Breach::plug_path) continue;
            const std::string line = entry.parts[violation.part].reference + " is entered through a path that " +
                                     (violation.other == violation.part ? std::string("leaves the board or runs into the module")
                                                                        : entry.parts[violation.other].reference + " stands in");
            result.convergence += "LEFT plug path: " + line + "\n";
            shut += "\n  " + line;
        }
        if (!shut.empty())
            throw LayoutError("layout: a plug path was handed over blocked and no turn, seat or cluster move clears it:" + shut + "\n" +
                              result.convergence);
        if (left > 0)
            throw LayoutError("layout: " + std::to_string(left) +
                              " face pairs or protection orders could not be repaired within the stated budget\n" + result.convergence);
    }
    Problem held = problem;
    for (NetOrder& rule : net_orders_of(problem))
        if (net_order_met(problem, rule, attracted.placement(), rule.lead, nullptr))
            held.constraints.net_orders.push_back(std::move(rule));
    for (const PadGap& rule : problem.constraints.soft_gaps)
        if (rule.same_face && pair_faced_under(problem, attracted.board(), rule.anchor,
                                               attracted.placement()[rule.anchor], rule.member,
                                               attracted.placement()[rule.member], rule.or_under)) {
            held.constraints.face_pairs.push_back({rule.anchor, rule.member, "face of " + rule.source, rule.or_under});
            ++result.faced;
        } else if (rule.same_face) {
            ++result.unfaced;
        }
    for (const auto& [lead, part] : path_face_pairs(problem))
        if (attracted.placement()[lead].face == attracted.placement()[part].face) {
            held.constraints.face_pairs.push_back({lead, part, "face of the heavy-current path through " + problem.parts[lead].reference, false});
            ++result.faced;
        } else {
            ++result.unfaced;
        }
    tighten_holds(held, attracted.placement(), hold_policy());
    held.rules.tall_module_clearance = to_nm(constants::tall_module_clearance.value);
    Kernel kernel(held, attracted.placement());
    kernel.set_board(attracted.board());
    open_spacing(kernel, settings, result.spread);
    const Bundles clusters = bundle(held);
    bool parked_for_core = false;
    for (const Violation& crowding : kernel.violations()) {
        if (crowding.kind != Breach::module_core) continue;
        if (!kernel.breach(crowding.part)) continue;
        const std::vector<std::size_t>& unit = clusters.units[clusters.unit_of[crowding.part]];
        std::set<int> unit_nets;
        for (const std::size_t member : unit)
            for (const int net : held.parts[member].pad_nets)
                if (net != no_net) unit_nets.insert(net);
        const auto field_bound = [&](std::size_t part) {
            return std::any_of(held.reserves.begin(), held.reserves.end(), [&](const Reserve& reserve) {
                return std::find(reserve.members.begin(), reserve.members.end(), part) != reserve.members.end();
            });
        };
        for (const Tap& tap : held.constraints.taps)
            if (unit_nets.count(tap.net) != 0 && !kernel.parked(tap.part) && !held.parts[tap.part].fixed && !field_bound(tap.part)) {
                kernel.park(tap.part);
                parked_for_core = true;
            }
        const auto pull_to_owner = [&](std::size_t part) -> bool {
            if (part >= held.ownership.size() || !held.ownership[part].owner) return false;
            const std::size_t owner = *held.ownership[part].owner;
            if (owner == part || kernel.parked(owner)) return false;
            const Part& item = held.parts[part];
            if (item.fixed || item.edge || item.corner) return false;
            const Snapshot before = kernel.snapshot();
            if (!kernel.movable_alone(part) && !kernel.release(part)) return false;
            const Pose owner_pose = kernel.placement()[owner];
            const Pose from = kernel.placement()[part];
            std::vector<Face> faces;
            const auto can_face = [&](Face target_face) {
                return target_face == from.face ||
                       (held.footprints[item.footprint].flippable && !(target_face == Face::bottom && item.top_only));
            };
            if (can_face(owner_pose.face)) faces.push_back(owner_pose.face);
            const Face alt_face = opposite(owner_pose.face);
            if (can_face(alt_face)) faces.push_back(alt_face);
            if (faces.empty()) {
                kernel.restore(before);
                return false;
            }
            const Nm near_reach = static_cast<Nm>(constants::ring_limit.value);
            const Nm wide = static_cast<Nm>(constants::wide_reach.value);
            const Nm coarse = static_cast<Nm>(constants::far_pitch.value);
            const std::vector<Point> near_ring = seat_ring(settings.pitch, near_reach, {0, 0});
            const std::vector<Point> wide_ring = seat_ring(coarse, wide, {0, 0});
            const std::vector<Point> aside =
                seat_ring(settings.pitch, static_cast<Nm>(constants::aside_reach.value), {0, 0});
            for (const Face target_face : faces) {
                for (const std::vector<Point>* ring : {&near_ring, &wide_ring}) {
                    for (const Point by : *ring) {
                        for (int turn = 0; turn < turn_count; ++turn) {
                            const Pose pose{shifted(owner_pose.at, by), static_cast<Turn>(turn), target_face};
                            if (target_face == Face::bottom && kernel.crowds_escape(part, pose)) continue;
                            if (kernel.move(part, pose) && !kernel.breach(part)) return true;
                        }
                    }
                }
            }
            const std::size_t evict_budget = static_cast<std::size_t>(constants::evict_tries.value);
            const std::size_t probe_cap = static_cast<std::size_t>(constants::evict_probe_scans.value);
            for (const Face target_face : faces) {
                for (const std::vector<Point>* ring : {&near_ring, &wide_ring}) {
                    std::size_t tries = 0;
                    std::size_t probe_scans = 0;
                    for (const Point by : *ring) {
                        if (tries >= evict_budget || probe_scans >= probe_cap) break;
                        for (int turn = 0; turn < turn_count && tries < evict_budget && probe_scans < probe_cap; ++turn) {
                            const Pose pose{shifted(owner_pose.at, by), static_cast<Turn>(turn), target_face};
                            if (target_face == Face::bottom && kernel.crowds_escape(part, pose)) continue;
                            ++probe_scans;
                            const Probe probe = kernel.probe({{part, pose}});
                            if (!probe.placeable || probe.blockers.empty()) continue;
                            const bool evictable = std::all_of(
                                probe.blockers.begin(), probe.blockers.end(), [&](std::size_t blocker) {
                                    const Part& b = held.parts[blocker];
                                    return blocker != owner && !b.fixed && !b.connector &&
                                           b.fanout_pins <= static_cast<int>(constants::small_pins.value);
                                });
                            if (!evictable) continue;
                            ++tries;
                            if (takes_seat(kernel, part, pose, aside) && !kernel.breach(part)) return true;
                        }
                    }
                }
            }
            kernel.restore(before);
            return false;
        };
        bool homed = false;
        if (unit.size() == 1 && !held.parts[crowding.part].top_only && held.footprints[held.parts[crowding.part].footprint].flippable) {
            Pose flipped = kernel.placement()[crowding.part];
            flipped.face = Face::bottom;
            homed = kernel.move(crowding.part, flipped) && !kernel.breach(crowding.part);
        }
        if (!homed) homed = rehome(kernel, unit);
        if (!homed && unit.size() > 1 && !held.parts[crowding.part].top_only && held.footprints[held.parts[crowding.part].footprint].flippable) {
            Pose flipped = kernel.placement()[crowding.part];
            flipped.face = Face::bottom;
            homed = kernel.move(crowding.part, flipped) && !kernel.breach(crowding.part);
        }
        if (!homed && unit.size() > 1) homed = rehome(kernel, {crowding.part});
        if (!homed) homed = pull_to_owner(crowding.part);
        for (std::size_t round = 0; !homed && round < static_cast<std::size_t>(constants::spread_rounds.value); ++round) {
            const Box hull = hull_at(held, kernel.placement(), unit);
            const Nm room = std::max(hull.width(), hull.height()) + result.spread.widest;
            bool opened = false;
            for (const Side side : {Side::north, Side::south, Side::west, Side::east}) {
                if (homed) break;
                const std::vector<Violation> known = kernel.violations();
                const Snapshot closed = kernel.snapshot();
                if (!open_side(kernel, settings, side, room) || adds_breach(known, kernel.violations())) {
                    kernel.restore(closed);
                    continue;
                }
                opened = true;
                homed = rehome(kernel, unit) || (unit.size() > 1 && rehome(kernel, {crowding.part})) ||
                        pull_to_owner(crowding.part);
            }
            if (!opened) break;
        }
        if (!homed) {
            std::vector<std::size_t> relaxed;
            for (std::size_t ri = 0; ri < held.constraints.pad_gaps.size(); ++ri) {
                const PadGap& rule = held.constraints.pad_gaps[ri];
                if (!rule.derived || !rule.rigid || rule.path || rule.sense != Sense::at_most) continue;
                if (rule.member == crowding.part || rule.anchor == crowding.part) relaxed.push_back(ri);
            }
            if (!relaxed.empty()) {
                const Snapshot before_relax = kernel.snapshot();
                const Board& b = kernel.board();
                const Nm board_span = std::min(
                    static_cast<Nm>(std::ceil(std::hypot(static_cast<double>(b.width), static_cast<double>(b.height)))),
                    static_cast<Nm>(constants::span_limit.value));
                for (const std::size_t ri : relaxed)
                    kernel.set_derived_hold(ri, std::max(kernel.pad_gap_limit(ri), board_span));
                homed = pull_to_owner(crowding.part) || rehome(kernel, {crowding.part}) || rehome(kernel, unit);
                if (homed) {
                    const Nm slack = hold_policy().hold_slack;
                    for (const std::size_t ri : relaxed) {
                        const PadGap& rule = held.constraints.pad_gaps[ri];
                        const Nm tightened = std::max(
                            rule.limit,
                            std::max(rule.reach, pad_gap_length(held, rule, kernel.placement())) + slack);
                        kernel.set_derived_hold(ri, tightened);
                        held.constraints.pad_gaps[ri].limit = tightened;
                    }
                } else {
                    kernel.restore(before_relax);
                }
            }
        }
        if (!homed)
            throw LayoutError("layout: " + held.parts[crowding.part].reference +
                              " is taller than the module's underside and no place clears the module by the tall-part margin");
        ++result.cleared;
    }
    if (parked_for_core) seat_taps(kernel, settings);
    const auto area = [](const SqueezeReport& report) {
        return to_mm(report.after.width) * to_mm(report.after.height);
    };
    const auto squeeze_seated = [&] {
        const std::vector<RepairRow> seated_points = seat_taps(kernel, settings);
        result.repairs.insert(result.repairs.end(), seated_points.begin(), seated_points.end());
        std::string why;
        for (const RepairRow& row : seated_points)
            if (!row.kept) why += "\n  " + row.subject + ": " + row.action;
        if (!why.empty()) throw LayoutError("layout: test points lost their net when other parts moved and have no seat within the stub limit" + why);
        return squeeze_best(kernel, settings);
    };
    if (flags.plan) {
        const Snapshot unplanned = kernel.snapshot();
        result.lay = lay_out(kernel);
        seat_taps(kernel, settings);
        if (const std::string stranded = stranded_taps(kernel); !stranded.empty()) {
            kernel.restore(unplanned);
            result.lay->taken = false;
            result.lay->unseated.push_back("test points left off their nets:" + stranded);
        }
        const Snapshot undrawn = kernel.snapshot();
        result.draw = draw_in(kernel);
        seat_taps(kernel, settings);
        if (const std::string stranded = stranded_taps(kernel); !stranded.empty()) {
            kernel.restore(undrawn);
            result.draw->moved = 0;
            result.draw->routed_after = result.draw->routed_before;
            result.draw->pulled_after = result.draw->pulled_before;
            result.draw->stranded = stranded;
        }
    }
    if (flags.arrange) result.arrange = arrange(kernel, settings, [&] {
        seat_taps(kernel, settings);
        return stranded_taps(kernel).empty();
    });
    const Snapshot seated = kernel.snapshot();
    const Nm sink_reach = static_cast<Nm>(constants::sink_reach.value);
    const auto smaller = [&](const SqueezeReport& one, const SqueezeReport& other) {
        return std::make_tuple(area(one), one.pulled_after, one.routed_after) <
               std::make_tuple(area(other), other.pulled_after, other.routed_after);
    };
    const auto prepare_taps = [&] {
        const std::vector<RepairRow> seated_points = seat_taps(kernel, settings);
        std::string why;
        for (const RepairRow& row : seated_points)
            if (!row.kept) why += "\n  " + row.subject + ": " + row.action;
        if (!why.empty()) throw LayoutError("layout: test points lost their net when other parts moved and have no seat within the stub limit" + why);
        (void)kernel.routed_length();
        return seated_points;
    };
    struct ParallelJob {
        std::optional<std::size_t> trial_index;
        std::vector<RepairRow> tap_repairs;
        Snapshot start_state;
    };
    std::vector<ParallelJob> jobs;
    jobs.push_back({std::nullopt, prepare_taps(), kernel.snapshot()});
    std::vector<Placement> starts;
    for (const BalanceScope scope : {BalanceScope::mirrored, BalanceScope::anywhere}) {
        kernel.restore(seated);
        BalanceTrial trial{scope, balance_faces(kernel, settings.pitch, sink_reach, scope)};
        const bool repeats = std::find(starts.begin(), starts.end(), kernel.placement()) != starts.end();
        const std::size_t tidx = result.trials.size();
        result.trials.push_back(std::move(trial));
        if (result.trials.back().balance.flipped != 0 && !repeats) {
            starts.push_back(kernel.placement());
            jobs.push_back({tidx, prepare_taps(), kernel.snapshot()});
        }
    }
    struct ParallelOutcome {
        SqueezeReport report;
        Snapshot state;
    };
    std::vector<ParallelOutcome> outcomes;
    const std::size_t max_workers = std::max<std::size_t>(
        1, settings.workers > 0 ? settings.workers : static_cast<std::size_t>(constants::squeeze_workers.value));
    if (jobs.size() == 1 || max_workers == 1) {
        outcomes.reserve(jobs.size());
        for (const ParallelJob& job : jobs) {
            kernel.restore(job.start_state);
            SqueezeOptions job_opts = settings;
            job_opts.diagnose_blockers = false;
            SqueezeReport squeezed = squeeze_best(kernel, job_opts);
            outcomes.push_back({std::move(squeezed), kernel.snapshot()});
        }
    } else {
        std::vector<std::future<ParallelOutcome>> futures;
        futures.reserve(jobs.size());
        SqueezeOptions job_opts = settings;
        job_opts.diagnose_blockers = false;
        job_opts.workers = std::max<std::size_t>(1, max_workers / jobs.size());
        for (const ParallelJob& job : jobs) {
            kernel.restore(job.start_state);
            Kernel worker(kernel);
            futures.push_back(std::async(std::launch::async, [w = std::move(worker), job_opts]() mutable -> ParallelOutcome {
                SqueezeReport squeezed = squeeze_best(w, job_opts);
                return {std::move(squeezed), w.snapshot()};
            }));
        }
        outcomes.reserve(jobs.size());
        for (auto& fut : futures) outcomes.push_back(fut.get());
    }
    for (const ParallelJob& job : jobs)
        result.repairs.insert(result.repairs.end(), job.tap_repairs.begin(), job.tap_repairs.end());
    SqueezeReport plain = std::move(outcomes.front().report);
    const Snapshot plain_state = std::move(outcomes.front().state);
    std::optional<SqueezeReport> balanced;
    std::optional<Snapshot> balanced_state;
    for (std::size_t idx = 1; idx < jobs.size(); ++idx) {
        const std::size_t tidx = *jobs[idx].trial_index;
        BalanceTrial& trial = result.trials[tidx];
        SqueezeReport squeezed = std::move(outcomes[idx].report);
        trial.area = area(squeezed);
        trial.squeezed = true;
        if (!balanced || smaller(squeezed, *balanced)) {
            balanced = std::move(squeezed);
            balanced_state = std::move(outcomes[idx].state);
            for (std::size_t prev = 0; prev < tidx; ++prev) result.trials[prev].kept = false;
            trial.kept = true;
        }
    }
    result.plain_area = area(plain);
    result.balanced_area = balanced ? area(*balanced) : result.plain_area;
    result.balanced = balanced && smaller(*balanced, plain);
    if (!result.balanced)
        for (BalanceTrial& trial : result.trials) trial.kept = false;
    kernel.restore(result.balanced ? *balanced_state : plain_state);
    result.squeeze = result.balanced ? std::move(*balanced) : std::move(plain);
    for (const BalanceTrial& trial : result.trials) {
        if (trial.kept || (!result.balanced && trial.scope == BalanceScope::anywhere)) result.balance = trial.balance;
        if (trial.scope == BalanceScope::anywhere) result.left_on_top = trial.balance.kept_on_top;
    }
    for (bool improved = true; improved;) {
        improved = false;
        std::optional<Placement> tried;
        for (const BalanceScope scope : {BalanceScope::anywhere, BalanceScope::mirrored}) {
            const Snapshot squeezed = kernel.snapshot();
            const BalanceReport again = balance_faces(kernel, settings.pitch, sink_reach, scope);
            if (scope == BalanceScope::anywhere) result.left_on_top = again.kept_on_top;
            if (again.flipped == 0) continue;
            if (tried && *tried == kernel.placement()) {
                kernel.restore(squeezed);
                continue;
            }
            tried = kernel.placement();
            SqueezeReport next = squeeze_seated();
            Rebalance pass{again, area(result.squeeze), area(next), area(next) < area(result.squeeze), scope};
            result.rebalances.push_back(pass);
            if (!pass.kept) {
                kernel.restore(squeezed);
                continue;
            }
            result.squeeze.after = next.after;
            result.squeeze.routed_after = next.routed_after;
            result.squeeze.pulled_after = next.pulled_after;
            result.squeeze.fallen += next.fallen;
            result.squeeze.attempts.insert(result.squeeze.attempts.end(), next.attempts.begin(), next.attempts.end());
            improved = true;
            break;
        }
    }
    result.reseat = attract(kernel, settings.pitch, static_cast<Nm>(constants::sink_reach.value));
    result.rear_after = rear(kernel.placement());
    std::tie(result.turned, result.turned_gain) = turn_about(kernel, settings.pitch);
    const std::vector<RepairRow> settled = seat_taps(kernel, settings);
    result.repairs.insert(result.repairs.end(), settled.begin(), settled.end());
    follow_taps(kernel, settings, {});
    kernel.verify();
    if (!kernel.violations().empty() || !kernel.outline_holds()) {
        std::string left;
        std::size_t shown = 0;
        for (const Violation& violation : kernel.violations()) {
            if (++shown > straggler_rows) break;
            left += " " + std::string(breach_name(violation.kind)) + ":" + kernel.problem().parts[violation.part].reference;
        }
        throw LayoutError("layout: the squeeze left an illegal placement:" + left + (kernel.outline_holds() ? "" : " outline"));
    }
    return LaidProblem{std::move(result), std::move(held), kernel.placement(), kernel.board()};
}

std::vector<std::string> placement_mismatches(const Problem& current, const Problem& saved, const Placement& placement) {
    std::vector<std::string> found;
    const auto note = [&](const std::string& line) {
        if (found.size() < static_cast<std::size_t>(constants::mismatches_named.value)) found.push_back(line);
    };
    if (saved.parts.size() != current.parts.size() || placement.size() != current.parts.size())
        note("the saved placement has " + std::to_string(saved.parts.size()) + " parts and " + std::to_string(placement.size()) + " poses, the board " +
             std::to_string(current.parts.size()) + " parts");
    if (saved.nets.size() != current.nets.size())
        note("the saved placement has " + std::to_string(saved.nets.size()) + " nets, the board " + std::to_string(current.nets.size()));
    for (std::size_t net = 0; net < std::min(saved.nets.size(), current.nets.size()); ++net)
        if (saved.nets[net].name != current.nets[net].name) note("net " + std::to_string(net) + " is " + saved.nets[net].name + " saved and " + current.nets[net].name + " now");
    const auto net_name = [](const Problem& problem, int net) { return net == no_net ? std::string("no net") : problem.nets[static_cast<std::size_t>(net)].name; };
    for (std::size_t part = 0; part < std::min(saved.parts.size(), current.parts.size()); ++part) {
        const Part& was = saved.parts[part];
        const Part& now = current.parts[part];
        if (was.reference != now.reference || was.footprint_name != now.footprint_name) {
            note("part " + std::to_string(part) + " is " + was.reference + " (" + was.footprint_name + ") saved and " + now.reference + " (" + now.footprint_name + ") now");
            continue;
        }
        const std::vector<PadShape>& saved_pads = saved.footprints[was.footprint].top.pads;
        const std::vector<PadShape>& pads = current.footprints[now.footprint].top.pads;
        if (saved_pads.size() != pads.size()) {
            note(now.reference + " has " + std::to_string(saved_pads.size()) + " pads saved and " + std::to_string(pads.size()) + " now");
            continue;
        }
        for (std::size_t pad = 0; pad < pads.size(); ++pad)
            if (saved_pads[pad].name != pads[pad].name || net_name(saved, was.pad_nets[pad]) != net_name(current, now.pad_nets[pad]))
                note(now.reference + "." + pads[pad].name + " is on " + net_name(saved, was.pad_nets[pad]) + " saved and on " + net_name(current, now.pad_nets[pad]) + " now");
    }
    return found;
}

LaidProblem warm_problem(const Problem& stated, const Placement& handed, const Problem& saved, const Placement& placement) {
    const std::vector<std::string> mismatched = placement_mismatches(stated, saved, placement);
    if (!mismatched.empty()) {
        std::string text = "layout: the saved placement does not match the board it is to start:";
        for (const std::string& line : mismatched) text += "\n  " + line;
        throw LayoutError(text);
    }
    std::vector<std::pair<std::size_t, std::size_t>> cut;
    for (const PadGap& rule : stated.constraints.soft_gaps)
        if (rule.path && std::none_of(saved.constraints.soft_gaps.begin(), saved.constraints.soft_gaps.end(), [&](const PadGap& kept) {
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
    const Problem& dense = problem;
    Kernel kernel(problem, placement);
    kernel.set_board(saved.board);
    StageResult result;
    result.rear_before = static_cast<std::size_t>(std::count_if(placement.begin(), placement.end(), [](const Pose& pose) { return pose.face == Face::bottom; }));
    const SqueezeOptions settings = default_squeeze();
    const std::vector<Violation> breached = kernel.violations();
    const std::size_t debt = start_debt(kernel);
    if (!breached.empty() || debt > 0) {
        for (std::size_t round = 0; round < static_cast<std::size_t>(constants::repair_rounds.value); ++round) {
            const std::size_t before = kernel.violations().size() + start_debt(kernel);
            std::size_t inherited = 0;
            for (std::vector<RepairRow> rows : {separate_connectors(kernel, settings, bundle(dense)), repair_inherited(kernel, settings, bundle(dense), inherited),
                                                legalise_rest(kernel, settings), clear_plug_paths(kernel, settings, bundle(dense)), seat_taps(kernel, settings)})
                result.repairs.insert(result.repairs.end(), rows.begin(), rows.end());
            std::vector<char> reseat(problem.parts.size(), 0);
            for (const Violation& violation : kernel.violations())
                for (const std::size_t part : {violation.part, violation.other})
                    if (part < reseat.size() && !problem.ownership.empty() && problem.ownership[part].owner) reseat[part] = 1;
            for (std::size_t part = 0; part < reseat.size(); ++part) {
                if (!reseat[part]) continue;
                std::vector<char> alone(reseat.size(), 0);
                const std::size_t owner = *problem.ownership[part].owner;
                for (std::size_t sibling = 0; sibling < alone.size(); ++sibling)
                    alone[sibling] = sibling == part || (problem.ownership[sibling].owner && *problem.ownership[sibling].owner == owner);
                const Snapshot held = kernel.snapshot();
                const std::size_t breaches = kernel.violations().size();
                park_owned(kernel, alone);
                const ConstructReport rebuilt = construct_owned(kernel, settings.pitch, static_cast<Nm>(constants::construct_reach.value), false, &alone);
                if (rebuilt.unseated.empty() && kernel.violations().size() < breaches) continue;
                kernel.restore(held);
                const Bundles clusters = bundle(dense);
                const std::vector<std::size_t>& cluster = clusters.units[clusters.unit_of[owner]];
                park_owned(kernel, alone);
                const Snapshot lifted = kernel.snapshot();
                const auto rebuilt_whole = [&] {
                    if (!rehome(kernel, cluster)) return false;
                    const ConstructReport again = construct_owned(kernel, settings.pitch, static_cast<Nm>(constants::construct_reach.value), false, &alone);
                    return again.unseated.empty() && kernel.violations().size() < breaches;
                };
                bool moved_whole = rebuilt_whole();
                for (const Side side : {Side::east, Side::south, Side::west, Side::north}) {
                    if (moved_whole) break;
                    kernel.restore(lifted);
                    const Box hull = hull_at(dense, kernel.placement(), cluster);
                    moved_whole = widen(kernel, settings, side, std::max(hull.width(), hull.height())) && rebuilt_whole();
                }
                if (moved_whole) {
                    result.convergence += "WARM START: " + problem.parts[owner].reference + " moved with the parts it owns to make room for them" +
                                          (kernel.board().width != held.board.width || kernel.board().height != held.board.height ? ", the outline opened for it" : "") + "\n";
                    continue;
                }
                for (const std::string& cause : rebuilt.causes) result.convergence += "WARM START: " + cause + "\n";
                kernel.restore(held);
            }
            const std::size_t after = kernel.violations().size() + start_debt(kernel);
            if (after == 0 || after >= before) break;
        }
    }
    std::vector<std::string> moved;
    for (std::size_t part = 0; part < placement.size(); ++part)
        if (kernel.placement()[part] != placement[part]) moved.push_back(problem.parts[part].reference);
    std::ostringstream text;
    text << "WARM START: the saved placement of " << placement.size() << " parts checked against the current rules: " << breached.size() << " breaches and " << debt
         << " staged rules unmet; " << cut.size() << " heavy-current links cut in the saved placement stay cut; " << moved.size() << " parts moved";
    for (std::size_t index = 0; index < moved.size(); ++index) text << (index == 0 ? ": " : ", ") << moved[index];
    text << "\n";
    const std::vector<Violation> left = kernel.violations();
    const std::size_t owed = start_debt(kernel);
    if (!left.empty() || owed > 0) {
        text << "WARM START: " << left.size() << " breaches and " << owed << " staged rules left:";
        for (std::size_t index = 0; index < left.size() && index < static_cast<std::size_t>(constants::mismatches_named.value); ++index)
            text << " " << breach_name(left[index].kind) << ":" << problem.parts[left[index].part].reference
                 << (left[index].other < problem.parts.size() && left[index].other != left[index].part ? "/" + problem.parts[left[index].other].reference : std::string());
        throw LayoutError("layout: " + text.str() + "\n" + result.convergence);
    }
    for (std::size_t ri = 0; ri < problem.constraints.pad_gaps.size(); ++ri)
        if (kernel.pad_gap_limit(ri) > problem.constraints.pad_gaps[ri].limit)
            problem.constraints.pad_gaps[ri].limit = kernel.pad_gap_limit(ri);
    result.convergence = text.str() + result.convergence;
    result.paths.report = text.str();
    result.paths.cut = cut;
    return {std::move(result), problem, kernel.placement(), kernel.board()};
}

StageResult squeeze_stage(const PcbPlacementInput& inputs, const PcbModel& model, const PcbEmitPolicy& policy,
                          const AdapterOptions& options, const SearchChoice& choice) {
    const PcbPlacementGatePolicy gates = pcb_placement_gate_policy(inputs);
    const ModelBinding binding = bind_model(model, policy, &gates, options);
    const LayFlags flags{inputs.floorplan.project.construct, inputs.floorplan.project.plan, inputs.floorplan.project.arrange};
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
    const SqueezeOptions settings = default_squeeze();
    result.model = model_with(model, binding, kernel.placement(), kernel.board());
    {
        Problem placed = held;
        placed.board = kernel.board();
        result.document = document_json(placed, kernel.placement());
    }
    std::vector<Box> fields;
    for (const auto& reserve : bind_model(result.model, policy, nullptr, options).problem.reserves)
        fields.push_back(reserve.box);
    if (ordered(fields) != ordered(kernel.reserves()))
        throw LayoutError("layout: thermal fields did not follow their parts");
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
    std::ostringstream text;
    text << result.paths.report;
    text << "SAME FACE: " << result.faced << " parts held on the face of the pin they serve or of their heavy-current path (regulator loops, timing parts, heavy-current paths); "
         << result.unfaced << " could not be brought to that face\n";
    text << "PROTECTION ORDER: " << result.order.met_after << " of " << result.order.wanted
         << " protection parts are the first part on their net after the connector pin and are held so; "
         << result.order.reseated << " were moved nearer to become so, and "
         << result.order.moved_back << " parts ahead of one were moved back\n";
    text << "TALL PARTS: " << result.cleared << " clusters moved to give parts taller than the module's underside "
         << constants::tall_module_clearance.value << " mm from the module\n";
    if (result.lay) {
        text << "BOARD PLAN: " << result.lay->seated << " of " << result.lay->clusters << " clusters seated by plan, " << result.lay->returned << " left where they stood, "
             << result.lay->unseated.size() << " without a seat, in " << result.lay->rounds << " passes; " << (result.lay->taken ? "taken" : "not taken") << "; airwire "
             << to_mm(result.lay->routed_before) << " to " << to_mm(result.lay->routed_after) << " mm, weighted by net kind " << to_mm(result.lay->pulled_before) << " to "
             << to_mm(result.lay->pulled_after) << "\n";
        for (const std::string& name : result.lay->unseated) text << "  no seat: " << name << "\n";
    }
    if (result.draw)
        text << "CLUSTERS DRAWN TOGETHER: " << result.draw->moved << " moves of " << result.draw->clusters << " clusters in " << result.draw->rounds
             << " passes; airwire " << to_mm(result.draw->routed_before) << " to " << to_mm(result.draw->routed_after) << " mm, weighted by net kind "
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
        text << (index + 1 == result.arrange.chosen ? "  TAKEN " : "        ") << "keep " << plan.kept_sides << ": span "
             << to_mm(plan.span.width()) << " x " << to_mm(plan.span.height()) << " mm, " << plan.moved
             << " clusters moved after opening " << to_mm(plan.widened) << " mm on the kept sides, " << plan.tightened
             << " tightening moves";
        if (std::isinf(plan.squeezed)) text << ", leaves test points with no seat, so it is not squeezed";
        else if (plan.squeezed > 0) text << ", squeezes to " << plan.squeezed << " mm2";
        text << ", " << plan.stuck.size() << " could not leave";
        for (std::size_t stuck = 0; stuck < plan.stuck.size() && stuck < stuck_rows; ++stuck)
            text << (stuck ? ", " : ": ") << plan.stuck[stuck];
        text << "\n";
    }
    text << "  span of the taken arrangement is held by: " << result.arrange.holders << "\n"
         << "  sides that cannot be cleared because a fixed or edge-bound cluster sits there: "
         << (result.arrange.anchored_sides.empty() ? "none" : result.arrange.anchored_sides) << "\n"
         << "  arranging took " << result.arrange.plan_seconds << " s for " << result.arrange.plans.size()
         << " plans and " << result.arrange.squeeze_seconds << " s to squeeze the finalists\n";
    text << "OWNERSHIP:";
    for (const auto& [tie, parts] : ties) text << " " << parts << " " << tie;
    text << "; " << binding.unresolved.size() << " off-sheet owners not found\n"
         << "  parts within reach of the pin they serve: " << reached_before << " to " << reached_after << " of "
         << binding.problem.constraints.soft_gaps.size() << "\n";
    for (std::size_t index = 0; index < stragglers.size() && index < straggler_rows; ++index) {
        const auto& rule = binding.problem.constraints.soft_gaps[stragglers[index].second];
        text << "    " << binding.problem.parts[rule.member].reference << " is " << to_mm(stragglers[index].first)
             << " mm from " << binding.problem.parts[rule.anchor].reference << " (reach " << to_mm(rule.reach) << " mm): "
             << seat_obstacles(kernel, rule, settings.pitch) << "\n";
    }
    text << "OWNER HOLDS: " << holds << " small parts held to the pin they serve; farthest " << to_mm(held_before)
         << " mm before, " << to_mm(held_after) << " mm after\n";
    text << "OWNER ATTRACTION: " << result.attract.wanted << " parts wanted a seat at the pin they serve, "
         << result.attract.seated << " seated (" << result.attract.to_rear << " to the rear, "
         << result.attract.moved_aside << " blockers moved aside, " << result.attract.together
         << " seated together with the parts they are tied to, " << result.attract.far_seated
         << " took the nearest room beyond the first search); preferences met "
         << result.attract.met_before << " to " << result.attract.met_after << " of "
         << binding.problem.constraints.soft_gaps.size() << "\n"
         << "  routed airwire " << to_mm(result.attract.routed_before) << " to "
         << to_mm(result.attract.routed_after) << " mm\n";
    const auto scope_name = [](BalanceScope scope) {
        return scope == BalanceScope::mirrored ? "mirrored in place only" : "with seats away from the mirrored place, exchanges and releases";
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
        text << "  tried " << scope_name(trial.scope) << ": " << trial.balance.flipped << " clusters (" << trial.balance.parts
             << " parts down, " << trial.balance.risen << " up)";
        if (trial.squeezed) text << ", squeezes to " << trial.area << " mm2";
        else text << (trial.balance.flipped == 0 ? ", nothing moved" : ", the same placement as the trial before it");
        text << (trial.kept ? "; KEPT" : "") << "\n";
    }
    text << "  squeezed area with mirroring " << result.balanced_area << " mm2, without " << result.plain_area
         << " mm2; kept the " << (result.balanced ? "mirrored" : "unmirrored") << " board\n";
    for (const Rebalance& pass : result.rebalances)
        text << "  on the squeezed board, " << scope_name(pass.scope) << ": " << pass.balance.flipped << " of " << pass.balance.sets
             << " movable clusters mirrored to the rear (" << pass.balance.parts << " parts, " << pass.balance.shifted
             << " away from their mirrored place, " << pass.balance.exchanged << " exchanged, " << pass.balance.risen
             << " parts up, " << pass.balance.released << " released); squeezed again "
             << pass.before << " to " << pass.after << " mm2; " << (pass.kept ? "kept" : "discarded") << "\n";
    {
        std::vector<std::pair<double, std::string>> left = result.left_on_top;
        std::stable_sort(left.begin(), left.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        text << "  rear-capable courtyard left on top when last examined, largest clusters:\n";
        for (std::size_t index = 0; index < left.size() && index < straggler_rows; ++index)
            text << "    " << left[index].first << " mm2 " << left[index].second << "\n";
    }
    text << squeeze_summary(result.squeeze) << "RESEAT AFTER SQUEEZE: " << result.reseat.wanted
         << " parts had drifted from the pin they serve, " << result.reseat.seated << " reseated ("
         << result.reseat.to_rear << " to the rear, " << result.reseat.far_seated
         << " to the nearest room beyond the first search); preferences met " << result.reseat.met_before << " to "
         << result.reseat.met_after << "\n"
         << "TURNED ABOUT: " << result.turned << " two-pad parts turned half round where they stood, each because that shortened the wiring and broke no rule; airwire shorter by "
         << to_mm(result.turned_gain) << " mm\n"
         << "FACES: top "
         << binding.placement.size() - result.rear_before << " to " << binding.placement.size() - result.rear_after
         << ", rear " << result.rear_before << " to " << result.rear_after << "\n";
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
             << " mm (" << percent * static_cast<double>(bodies) / static_cast<double>(length) << "%):";
        for (const auto& [at, part] : row) text << " " << held.parts[part].reference;
        text << "\n";
    }
    {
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
        const auto kind_of = [](const Part& item) -> const char* {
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
        };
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
                              : item.top_only ? kind_of(item)
                              : !held.footprints[item.footprint].flippable ? "parts that cannot be mirrored"
                              : pinned[root(part)] ? "parts tied to the face of a top-bound part"
                              : "parts free to go to the rear";
            top[why] += area;
        }
        text << "TOP FACE courtyard area by reason (rear holds " << rear << " mm2):\n";
        for (const auto& [why, area] : top) text << "    " << area << " mm2 " << why << "\n";
    }
    const PlacementIntegrityResult final_rules = check_placement_integrity(PcbCheckInput(result.model), result.model, options.intent);
    text << final_rules.summary(rules::Stage::layout);
    if (!final_rules.ok_at(rules::Stage::layout))
        throw LayoutError("layout: the final state breaches staged rules; not emitted\n" + result.convergence +
                          final_rules.summary(rules::Stage::layout));
    const std::vector<std::string> provenance =
        breach_provenance(check_placement_integrity(PcbCheckInput(model), model, options.intent), final_rules,
                          "the placer", "the layout stage");
    if (!provenance.empty()) {
        text << "BREACH PROVENANCE (gate rules breached after the last step):\n";
        for (const std::string& line : provenance) text << "    " << line << "\n";
    }
    result.report = text.str();
    std::ostringstream density;
    density << density_report(held, kernel.placement(), options.density);
    if (result.spread.widest > 0)
        density << "OPENING: " << result.spread.closed_before << " gaps were closed in the placement handed over; " << result.spread.moved
                << " cluster moves opened them, and the outline was opened " << result.spread.rounds << " times by "
                << to_mm(result.spread.widest) << " mm a side, from "
                << to_mm(result.spread.before.width) << " x " << to_mm(result.spread.before.height) << " mm to "
                << to_mm(result.spread.after.width) << " x " << to_mm(result.spread.after.height) << " mm, before the squeeze closed it to "
                << to_mm(kernel.board().width) << " x " << to_mm(kernel.board().height) << " mm\n";
    result.density = density.str();
    return result;
}

}
