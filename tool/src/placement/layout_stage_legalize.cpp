#include "layout_stage_internal.hpp"

namespace schgen::layout {
namespace {

constexpr NamedConstant exit_repack_retries{"exit_repack_retries", 3, "attempts", "policy",
    "maximum sibling-order retries during local exit-breach cluster repacking before rolling back"};
[[maybe_unused]] constexpr std::array layout_stage_legalize_registry{exit_repack_retries};

bool turn_in_place(Kernel& kernel, std::size_t part) {
    const Pose from = kernel.placement()[part];
    const std::size_t shut = stage_detail::breach_count(kernel, Breach::plug_path);
    const Snapshot before = kernel.snapshot();
    for (int quarter = 1; quarter < turn_count; ++quarter) {
        Pose pose = from;
        pose.turn = combined(from.turn, static_cast<Turn>(quarter));
        if (!kernel.move(part, pose)) continue;
        if (stage_detail::breach_count(kernel, Breach::plug_path) < shut) return true;
        kernel.restore(before);
    }
    return false;
}

bool shift_tied(Kernel& kernel, std::size_t part, std::size_t rival, const std::vector<Point>& offsets) {
    const std::vector<std::size_t> set = stage_detail::tied_parts(kernel.problem(), part, rival, true, false);
    if (set.size() == 1) return false;
    const std::size_t shut = stage_detail::breach_count(kernel, Breach::plug_path);
    for (const Point by : offsets) {
        if (by.x == 0 && by.y == 0) continue;
        const Snapshot before = kernel.snapshot();
        if (!stage_detail::shift_part_set(kernel, set, by)) continue;
        const bool sound = std::none_of(set.begin(), set.end(),
                                        [&](std::size_t member) { return kernel.breach(member).has_value(); });
        if (sound && stage_detail::breach_count(kernel, Breach::plug_path) < shut) return true;
        kernel.restore(before);
    }
    return false;
}

bool run_with_relaxed_holds(Kernel& kernel, std::size_t part, const std::function<bool()>& action) {
    const Problem& problem = kernel.problem();
    const std::vector<std::size_t> relaxed = stage_detail::collect_derived_holds_for_part(problem, part, true);
    if (relaxed.empty()) return false;
    stage_detail::relax_holds_to_span(kernel, relaxed, stage_detail::board_diagonal_span(kernel.board()));
    if (!action()) return false;
    stage_detail::tighten_relaxed_holds(problem, kernel, relaxed);
    return true;
}

void clear_single_plug_path(Kernel& kernel, const SqueezeOptions& settings, const Bundles& clusters,
                            const Violation& next, const std::vector<Point>& near, const std::vector<Point>& wide,
                            std::vector<RepairRow>& rows) {
    const Problem& problem = kernel.problem();
    const std::size_t owner = next.part, blocker = next.other;
    const std::string subject = problem.parts[owner].reference +
                                (blocker != owner ? " / " + problem.parts[blocker].reference : std::string());
    const auto metric = [&] { return stage_detail::breach_count(kernel, Breach::plug_path); };
    const auto attempt = [&](const char* level, const std::string& action, const std::function<bool()>& step) {
        return stage_detail::run_repair_attempt(kernel, {level, "plug path", subject, action}, metric, step, rows);
    };
    std::vector<std::size_t> movers;
    for (const std::size_t mover : {owner, blocker})
        if (std::find(movers.begin(), movers.end(), mover) == movers.end() &&
            !problem.parts[mover].fixed && !problem.parts[mover].corner)
            movers.push_back(mover);
    if (!problem.parts[owner].fixed && !problem.parts[owner].edge &&
        (attempt("0", "turn " + problem.parts[owner].reference + " where it stands",
                 [&] { return turn_in_place(kernel, owner); }) ||
         attempt("1", "relax derived holds on " + problem.parts[owner].reference + " and turn where it stands",
                 [&] { return run_with_relaxed_holds(kernel, owner, [&] { return turn_in_place(kernel, owner); }); })))
        return;
    for (const std::size_t mover : movers) {
        if (problem.parts[mover].edge) continue;
        const auto step_mover = [&] {
            return (kernel.movable_alone(mover) || kernel.release(mover)) &&
                   (steps_aside(kernel, mover, near) || steps_aside(kernel, mover, wide));
        };
        if (attempt("2", "move " + problem.parts[mover].reference + " to the nearest legal seat", step_mover)) return;
    }
    for (const std::size_t mover : movers) {
        if (problem.parts[mover].edge) continue;
        const std::size_t rival = mover == owner ? blocker : owner;
        if (attempt("2", "move " + problem.parts[mover].reference + " with the parts tied to it",
                    [&] { return shift_tied(kernel, mover, rival, near) || shift_tied(kernel, mover, rival, wide); }))
            return;
    }
    for (const std::size_t mover : movers) {
        if (problem.parts[mover].edge) continue;
        if (attempt("2", "relax derived holds on " + problem.parts[mover].reference + " and move to the nearest legal seat",
                    [&] {
                        return run_with_relaxed_holds(kernel, mover, [&] {
                            return (kernel.movable_alone(mover) || kernel.release(mover)) &&
                                   (steps_aside(kernel, mover, near) || steps_aside(kernel, mover, wide));
                        });
                    }))
            return;
    }
    for (const std::size_t mover : movers) {
        if (problem.parts[mover].edge) continue;
        if (stage_detail::try_rehome_or_widen_cluster(kernel, settings, "plug path", subject,
                                                      problem.parts[mover].reference,
                                                      clusters.units[clusters.unit_of[mover]], metric, rows))
            return;
    }
}

Point snap_to_pitch(Point at, Nm pitch) {
    return {at.x - (at.x % pitch + pitch) % pitch, at.y - (at.y % pitch + pitch) % pitch};
}

std::tuple<int, int, Nm, double> sibling_sort_key(const Kernel& kernel, std::size_t part, std::size_t ic,
                                                  std::size_t offender) {
    const Problem& problem = kernel.problem();
    bool direct = part < problem.ownership.size() && problem.ownership[part].owner == ic;
    Nm tight = std::numeric_limits<Nm>::max();
    for (std::size_t ri = 0; ri < problem.constraints.pad_gaps.size(); ++ri) {
        const PadGap& rule = problem.constraints.pad_gaps[ri];
        if (rule.sense != Sense::at_most || (rule.anchor != part && rule.member != part)) continue;
        if (rule.anchor == ic || rule.member == ic) direct = true;
        tight = std::min(tight, kernel.pad_gap_limit(ri));
    }
    for (const PadGap& rule : problem.constraints.soft_gaps)
        if (rule.sense == Sense::at_most &&
            ((rule.anchor == ic && rule.member == part) || (rule.member == ic && rule.anchor == part)))
            direct = true;
    const Box body = problem.footprints[problem.parts[part].footprint].on(kernel.placement()[part].face).body_box;
    const double neg_area = -static_cast<double>(body.width()) * static_cast<double>(body.height());
    return {part == offender ? 0 : 1, direct ? 0 : 1, tight, neg_area};
}

std::vector<std::size_t> collect_exit_siblings(const Kernel& kernel, std::size_t ic, std::size_t offender) {
    const Problem& problem = kernel.problem();
    const Face pack_face = kernel.placement()[offender].face;
    std::vector<char> mark = owned_under(problem, ic);
    const std::vector<char> off_owned = owned_under(problem, offender);
    for (std::size_t p = 0; p < mark.size(); ++p)
        if (off_owned[p]) mark[p] = 1;
    for (const auto* rules : {&problem.constraints.pad_gaps, &problem.constraints.soft_gaps})
        for (const PadGap& rule : *rules) {
            if (rule.sense != Sense::at_most) continue;
            if (rule.anchor == ic || rule.anchor == offender) mark[rule.member] = 1;
            if (rule.member == ic || rule.member == offender) mark[rule.anchor] = 1;
        }
    mark[offender] = 1;
    mark[ic] = 0;
    const int max_pins = static_cast<int>(constants::small_pins.value);
    std::vector<std::size_t> siblings;
    for (std::size_t p = 0; p < problem.parts.size(); ++p) {
        if (!mark[p] || kernel.parked(p) || kernel.placement()[p].face != pack_face) continue;
        const Part& item = problem.parts[p];
        if (!stage_detail::is_movable_non_edge(item, true)) continue;
        if (!kernel.movable_alone(p) && !kernel.releasable(p)) continue;
        if (p != offender &&
            (item.part_class == PartClass::inductor || item.field_source || item.fanout_pins > max_pins))
            continue;
        siblings.push_back(p);
    }
    if (std::find(siblings.begin(), siblings.end(), offender) == siblings.end()) return {};
    std::stable_sort(siblings.begin(), siblings.end(), [&](std::size_t a, std::size_t b) {
        return sibling_sort_key(kernel, a, ic, offender) < sibling_sort_key(kernel, b, ic, offender);
    });
    return siblings;
}

Point sibling_target_point(const Kernel& kernel, std::size_t part, std::size_t ic, Nm pitch) {
    const Problem& problem = kernel.problem();
    std::optional<std::size_t> best_peer;
    std::vector<std::size_t> best_names;
    Nm best_limit = std::numeric_limits<Nm>::max();
    const auto consider = [&](const PadGap& rule, Nm limit) {
        if (rule.sense != Sense::at_most || (rule.anchor != part && rule.member != part)) return;
        const bool is_anchor = rule.anchor == part;
        const std::size_t peer = is_anchor ? rule.member : rule.anchor;
        if (peer == part || kernel.parked(peer) || limit >= best_limit) return;
        best_limit = limit;
        best_peer = peer;
        best_names = is_anchor ? rule.member_names : rule.anchor_names;
    };
    for (std::size_t ri = 0; ri < problem.constraints.pad_gaps.size(); ++ri)
        consider(problem.constraints.pad_gaps[ri], kernel.pad_gap_limit(ri));
    if (!best_peer)
        for (const PadGap& rule : problem.constraints.soft_gaps) consider(rule, rule.limit);
    const std::size_t peer = best_peer.value_or(ic);
    const Pose& peer_pose = kernel.placement()[peer];
    if (best_names.empty()) return snap_to_pitch(peer_pose.at, pitch);
    const Variant& var = problem.footprints[problem.parts[peer].footprint].on(peer_pose.face);
    __int128 sx = 0, sy = 0;
    std::size_t count = 0;
    for (const std::size_t name : best_names) {
        if (name >= var.name_boxes.size()) continue;
        const Box placed_box = placed(var.name_boxes[name], peer_pose.at, peer_pose.turn);
        sx += static_cast<__int128>(placed_box.x0 + placed_box.x1) / 2;
        sy += static_cast<__int128>(placed_box.y0 + placed_box.y1) / 2;
        ++count;
    }
    if (count == 0) return snap_to_pitch(peer_pose.at, pitch);
    return snap_to_pitch({static_cast<Nm>(sx / static_cast<__int128>(count)),
                          static_cast<Nm>(sy / static_cast<__int128>(count))},
                         pitch);
}

bool seat_exit_sibling(Kernel& kernel, std::size_t part, std::size_t ic, const Pose& orig, bool allow_orig,
                       Nm pitch, const std::vector<Point>& near, const std::vector<Point>& wide) {
    if (allow_orig && kernel.seat(part, orig)) return true;
    const Point target = sibling_target_point(kernel, part, ic, pitch);
    const Point orig_snap = snap_to_pitch(orig.at, pitch);
    const std::array<std::pair<Point, const std::vector<Point>*>, 3> passes =
        allow_orig ? std::array<std::pair<Point, const std::vector<Point>*>, 3>{{{orig_snap, &near}, {target, &near}, {target, &wide}}}
                   : std::array<std::pair<Point, const std::vector<Point>*>, 3>{{{target, &near}, {orig_snap, &near}, {target, &wide}}};
    for (const auto& [origin, ring] : passes) {
        for (const Point by : *ring) {
            for (int quarter = 0; quarter < turn_count; ++quarter) {
                const Pose pose{shifted(origin, by), combined(orig.turn, static_cast<Turn>(quarter)), orig.face};
                if (pose.face == Face::bottom && kernel.crowds_escape(part, pose)) continue;
                if (kernel.seat(part, pose)) return true;
            }
        }
    }
    return false;
}

bool try_repack_order(Kernel& kernel, std::size_t ic, std::size_t offender, const std::vector<std::size_t>& order,
                      const Placement& orig_poses, Nm pitch, const std::vector<Point>& near,
                      const std::vector<Point>& wide, std::size_t& failed_at) {
    for (const std::size_t part : order) {
        if (!kernel.movable_alone(part) && !kernel.release(part)) return false;
        kernel.park(part);
    }
    for (std::size_t idx = 0; idx < order.size(); ++idx) {
        const std::size_t part = order[idx];
        if (!seat_exit_sibling(kernel, part, ic, orig_poses[part], part != offender, pitch, near, wide)) {
            failed_at = idx;
            return false;
        }
    }
    return true;
}

bool repack_exit_cluster(Kernel& kernel, const SqueezeOptions& settings, const Violation& next,
                         const std::vector<Point>& near, const std::vector<Point>& wide) {
    const Problem& problem = kernel.problem();
    if (next.kind != Breach::exit || next.other == next.part || next.other >= problem.parts.size()) return false;
    const std::size_t ic =
        problem.parts[next.part].fanout_pins >= problem.parts[next.other].fanout_pins ? next.part : next.other;
    const std::size_t offender = ic == next.part ? next.other : next.part;
    std::vector<std::size_t> order = collect_exit_siblings(kernel, ic, offender);
    if (order.size() <= 1) return false;
    const Snapshot base = kernel.snapshot();
    const Placement orig_poses = kernel.placement();
    const std::size_t retries = static_cast<std::size_t>(exit_repack_retries.value);
    for (std::size_t attempt = 0; attempt < retries; ++attempt) {
        std::size_t failed_at = 0;
        if (try_repack_order(kernel, ic, offender, order, orig_poses, settings.pitch, near, wide, failed_at))
            return true;
        kernel.restore(base);
        if (failed_at <= 1) break;
        const std::size_t stuck = order[failed_at];
        order.erase(order.begin() + static_cast<std::ptrdiff_t>(failed_at));
        order.insert(order.begin() + 1, stuck);
    }
    return false;
}

void legalise_violation_pair(Kernel& kernel, const SqueezeOptions& settings, const Bundles& clusters,
                             const Violation& next, const std::vector<Point>& near, const std::vector<Point>& wide,
                             std::vector<RepairRow>& rows) {
    const Problem& problem = kernel.problem();
    std::vector<std::size_t> movers{next.part};
    if (next.other != next.part && next.other < problem.parts.size()) movers.push_back(next.other);
    std::stable_sort(movers.begin(), movers.end(), [&](std::size_t a, std::size_t b) {
        return problem.parts[a].fanout_pins < problem.parts[b].fanout_pins;
    });
    const std::string subject = problem.parts[next.part].reference +
                                (movers.size() > 1 ? " / " + problem.parts[next.other].reference : std::string());
    const std::string rule_name = std::string(breach_name(next.kind));
    const auto metric = [&] { return kernel.violations().size(); };
    for (const std::size_t mover : movers) {
        if (!stage_detail::is_movable_non_edge(problem.parts[mover], true)) continue;
        bool freed = false;
        const bool kept = stage_detail::run_repair_attempt(
            kernel, {"2", rule_name, subject, "move " + problem.parts[mover].reference + " to the nearest legal seat"},
            metric,
            [&] {
                freed = kernel.movable_alone(mover) || kernel.release(mover);
                return freed && (steps_aside(kernel, mover, near) || steps_aside(kernel, mover, wide));
            },
            rows, nullptr,
            [&](RepairRow& row, bool done) {
                if (!freed) row.action += "; it owns a copper pour and cannot leave it";
                else if (!done) row.action += "; seats nearby refused by " + stage_detail::refusals(kernel, mover, near);
            });
        if (kept) return;
    }
    if (next.kind == Breach::exit &&
        stage_detail::run_repair_attempt(
            kernel, {"2", rule_name, subject, "repack siblings of " + subject + " to clear exit lanes"}, metric,
            [&] { return repack_exit_cluster(kernel, settings, next, near, wide); }, rows))
        return;
    for (const std::size_t mover : movers) {
        if (!stage_detail::is_movable_non_edge(problem.parts[mover], true)) continue;
        const std::size_t rival = mover == next.part ? next.other : next.part;
        const std::vector<std::size_t>& unit = clusters.units[clusters.unit_of[mover]];
        bool has_heavy_partner = false;
        for (const PadGap& pg : problem.constraints.pad_gaps)
            if ((pg.anchor == mover || pg.member == mover) && protected_heavy_link(problem, pg)) {
                has_heavy_partner = true;
                break;
            }
        if (stage_detail::run_repair_attempt(
                kernel, {"2", rule_name, subject, "move " + problem.parts[mover].reference + " with the parts tied to it"},
                metric, [&] { return shift_tied(kernel, mover, rival, near) || shift_tied(kernel, mover, rival, wide); }, rows) ||
            stage_detail::run_repair_attempt(
                kernel, {"3", rule_name, subject, "re-home the cluster of " + problem.parts[mover].reference},
                metric,
                [&] {
                    return rehome(kernel, unit) || rehome(kernel, unit, settings.pitch) ||
                           (!has_heavy_partner && unit.size() > 1 && rehome(kernel, {mover}, settings.pitch));
                },
                rows))
            return;
    }
}

struct CrystalBest {
    Nm gap = 0;
    std::optional<Snapshot> state;
};

void try_seat_crystal_rule(Kernel& kernel, const SqueezeOptions& settings, const PadGap& rule,
                           std::size_t before_viol, CrystalBest& best) {
    const Problem& problem = kernel.problem();
    const Nm near = static_cast<Nm>(constants::ring_limit.value);
    const Nm wide = static_cast<Nm>(constants::wide_reach.value);
    const Nm coarse = static_cast<Nm>(constants::far_pitch.value);
    std::size_t aside = 0;
    const bool moved = seat_faced(kernel, rule, settings.pitch, near, true, aside) ||
                       seat_faced_together(kernel, rule, settings.pitch, near) ||
                       seat_faced_together(kernel, rule, coarse, wide);
    if (!moved) return;
    const std::vector<char> crystal_owned = owned_under(problem, rule.member);
    if (std::any_of(crystal_owned.begin(), crystal_owned.end(), [](char flag) { return flag != 0; })) {
        park_owned(kernel, crystal_owned);
        const ConstructReport rebuilt = construct_owned(
            kernel, settings.pitch, static_cast<Nm>(constants::construct_reach.value), false, &crystal_owned);
        if (!rebuilt.unseated.empty()) return;
    }
    if (kernel.violations().size() > before_viol) return;
    const Nm gap = pad_gap_length(problem, rule, kernel.placement());
    if (gap < best.gap) {
        best.gap = gap;
        best.state = kernel.snapshot();
    }
}

void slide_crystal_anchor(Kernel& kernel, const SqueezeOptions& settings, const PadGap& rule,
                          const Snapshot& base, std::size_t before_viol, CrystalBest& best) {
    const Problem& problem = kernel.problem();
    const Nm near = static_cast<Nm>(constants::ring_limit.value);
    const Pose anchor_from = kernel.placement()[rule.anchor];
    const std::vector<char> anchor_owned = owned_under(problem, rule.anchor);
    const std::vector<char> crystal_owned = owned_under(problem, rule.member);
    const Box outline = kernel.board().outline();
    const Point center{(outline.x0 + outline.x1) / 2, (outline.y0 + outline.y1) / 2};
    const Nm sx = anchor_from.at.x > center.x ? -settings.pitch : settings.pitch;
    const Nm sy = anchor_from.at.y > center.y ? -settings.pitch : settings.pitch;
    const std::array<Point, 4> dirs{{{sx, 0}, {0, sy}, {sx, sy}, {-sx, 0}}};
    for (const Point dir : dirs) {
        if (best.gap <= rule.reach + hold_policy().hold_slack) break;
        for (Nm step = settings.pitch; step <= near; step += settings.pitch) {
            if (best.gap <= rule.reach + hold_policy().hold_slack) break;
            kernel.restore(base);
            if (!kernel.movable_alone(rule.anchor) && !kernel.release(rule.anchor)) break;
            Pose slid = anchor_from;
            slid.at = shifted(anchor_from.at, {dir.x == 0 ? Nm{0} : (dir.x > 0 ? step : -step),
                                               dir.y == 0 ? Nm{0} : (dir.y > 0 ? step : -step)});
            std::vector<char> to_park(problem.parts.size(), 0);
            to_park[rule.member] = 1;
            for (std::size_t p = 0; p < crystal_owned.size(); ++p)
                if (crystal_owned[p]) to_park[p] = 1;
            const Probe probe = kernel.probe({{rule.anchor, slid}});
            bool blocked_by_other = false;
            for (const std::size_t blocker : probe.blockers) {
                if (blocker < anchor_owned.size() && anchor_owned[blocker]) to_park[blocker] = 1;
                else if (blocker != rule.anchor) blocked_by_other = true;
            }
            if (blocked_by_other) continue;
            park_owned(kernel, to_park);
            if (!kernel.move(rule.anchor, slid)) continue;
            const ConstructReport rebuilt = construct_owned(
                kernel, settings.pitch, static_cast<Nm>(constants::construct_reach.value), false, &to_park);
            if (!rebuilt.unseated.empty()) continue;
            if (kernel.violations().size() <= before_viol) {
                const Nm gap = pad_gap_length(problem, rule, kernel.placement());
                if (gap < best.gap) {
                    best.gap = gap;
                    best.state = kernel.snapshot();
                }
            }
            try_seat_crystal_rule(kernel, settings, rule, before_viol, best);
        }
    }
}

void pull_distant_crystals(Kernel& kernel, const SqueezeOptions& settings, const std::vector<const PadGap*>& tightest) {
    const Problem& problem = kernel.problem();
    const Nm near = static_cast<Nm>(constants::ring_limit.value);
    std::set<std::size_t> pulled_crystals;
    for (const PadGap* next : tightest) {
        const PadGap& rule = *next;
        if (problem.parts[rule.member].part_class != PartClass::crystal) continue;
        if (!pulled_crystals.insert(rule.member).second) continue;
        const Nm before_gap = pad_gap_length(problem, rule, kernel.placement());
        if (before_gap <= rule.reach + hold_policy().hold_slack) continue;
        const std::size_t before_viol = kernel.violations().size();
        const Snapshot base = kernel.snapshot();
        CrystalBest best{before_gap, std::nullopt};
        try_seat_crystal_rule(kernel, settings, rule, before_viol, best);
        if (best.gap > rule.reach + hold_policy().hold_slack &&
            stage_detail::is_movable_non_edge(problem.parts[rule.anchor], true))
            slide_crystal_anchor(kernel, settings, rule, base, before_viol, best);
        if (best.state) {
            kernel.restore(*best.state);
            attract(kernel, settings.pitch, near);
        } else {
            kernel.restore(base);
        }
    }
}

void search_small_anchor_ring(Kernel& kernel, const SqueezeOptions& settings, const PadGap& rule,
                              const Snapshot& base, const std::vector<char>& other_owned,
                              Point target, Turn base_turn, Face target_face, std::size_t before_viol,
                              Nm pitch, Nm radius, CrystalBest& best) {
    const Problem& problem = kernel.problem();
    for (const Point by : seat_ring(pitch, radius, {0, 0})) {
        if (best.gap <= rule.reach + hold_policy().hold_slack) break;
        for (int quarter = 0; quarter < turn_count; ++quarter) {
            kernel.restore(base);
            if (!kernel.movable_alone(rule.anchor) && !kernel.release(rule.anchor)) return;
            park_owned(kernel, other_owned);
            const Pose pose{shifted(target, by), combined(base_turn, static_cast<Turn>(quarter)), target_face};
            if (pose.face == Face::bottom && kernel.crowds_escape(rule.anchor, pose)) continue;
            if (!kernel.move(rule.anchor, pose)) continue;
            const Nm gap = pad_gap_length(problem, rule, kernel.placement());
            if (gap >= best.gap) continue;
            const ConstructReport rebuilt = construct_owned(
                kernel, settings.pitch, static_cast<Nm>(constants::construct_reach.value), false, &other_owned);
            if (!rebuilt.unseated.empty() || kernel.violations().size() > before_viol) continue;
            best.gap = gap;
            best.state = kernel.snapshot();
            if (best.gap <= rule.reach + hold_policy().hold_slack) break;
        }
    }
}

void pull_distant_small_anchors(Kernel& kernel, const SqueezeOptions& settings,
                                const std::vector<const PadGap*>& tightest) {
    const Problem& problem = kernel.problem();
    const Nm near = static_cast<Nm>(constants::ring_limit.value);
    const Nm wide = static_cast<Nm>(constants::wide_reach.value);
    const Nm coarse = static_cast<Nm>(constants::far_pitch.value);
    std::set<std::size_t> pulled_anchors;
    for (const PadGap* next : tightest) {
        const PadGap& rule = *next;
        if (rule.path || rule.reach <= 0) continue;
        const auto& mclass = problem.parts[rule.member].part_class;
        if (mclass == PartClass::crystal || mclass == PartClass::capacitor || mclass == PartClass::resistor) continue;
        const Nm before_gap = pad_gap_length(problem, rule, kernel.placement());
        if (before_gap <= rule.reach + hold_policy().hold_slack) continue;
        const Part& anchor_item = problem.parts[rule.anchor];
        if (!stage_detail::is_movable_non_edge(anchor_item, true) || anchor_item.connector || anchor_item.module) continue;
        const Pose anchor_from = kernel.placement()[rule.anchor];
        const Box anchor_body = problem.footprints[anchor_item.footprint].on(anchor_from.face).body_box;
        if (anchor_body.width() > near || anchor_body.height() > near) continue;
        if (!pulled_anchors.insert(rule.anchor).second) continue;
        const std::size_t before_viol = kernel.violations().size();
        const Snapshot base = kernel.snapshot();
        CrystalBest best{before_gap, std::nullopt};
        std::vector<char> other_owned = owned_under(problem, rule.anchor);
        if (rule.member < other_owned.size()) other_owned[rule.member] = 0;
        const Pose member_pose = kernel.placement()[rule.member];
        const Point target = {member_pose.at.x - (member_pose.at.x % settings.pitch + settings.pitch) % settings.pitch,
                              member_pose.at.y - (member_pose.at.y % settings.pitch + settings.pitch) % settings.pitch};
        const Face target_face = anchor_item.top_only ? Face::top : member_pose.face;
        search_small_anchor_ring(kernel, settings, rule, base, other_owned, target, anchor_from.turn,
                                 target_face, before_viol, settings.pitch, near, best);
        if (best.gap > rule.reach + hold_policy().hold_slack)
            search_small_anchor_ring(kernel, settings, rule, base, other_owned, target, anchor_from.turn,
                                     target_face, before_viol, coarse, wide, best);
        kernel.restore(best.state ? *best.state : base);
    }
}

}

namespace stage_detail {

std::vector<RepairRow> clear_plug_paths(Kernel& kernel, const SqueezeOptions& settings, const Bundles& clusters) {
    std::vector<RepairRow> rows;
    std::set<std::pair<std::size_t, std::size_t>> seen;
    const std::vector<Point> near = seat_ring(settings.pitch, static_cast<Nm>(constants::aside_reach.value), {0, 0});
    const std::vector<Point> wide = seat_ring(static_cast<Nm>(constants::far_pitch.value),
                                              static_cast<Nm>(constants::wide_reach.value), {0, 0});
    for (;;) {
        std::optional<Violation> next;
        for (const Violation& violation : kernel.violations())
            if (violation.kind == Breach::plug_path && seen.insert({violation.part, violation.other}).second) {
                next = violation;
                break;
            }
        if (!next) break;
        clear_single_plug_path(kernel, settings, clusters, *next, near, wide, rows);
    }
    return rows;
}

std::vector<RepairRow> legalise_rest(Kernel& kernel, const SqueezeOptions& settings) {
    const Bundles clusters = bundle(kernel.problem());
    std::vector<RepairRow> rows;
    std::set<ViolationKey> seen;
    const std::vector<Point> near = seat_ring(settings.pitch, static_cast<Nm>(constants::aside_reach.value), {0, 0});
    const std::vector<Point> wide = seat_ring(static_cast<Nm>(constants::far_pitch.value),
                                              static_cast<Nm>(constants::wide_reach.value), {0, 0});
    for (;;) {
        std::optional<Violation> next;
        for (const Violation& violation : kernel.violations())
            if (violation.kind != Breach::connector_gap && violation.kind != Breach::plug_path &&
                violation.kind != Breach::stub && seen.insert(violation_key(violation)).second) {
                next = violation;
                break;
            }
        if (!next) break;
        legalise_violation_pair(kernel, settings, clusters, *next, near, wide, rows);
    }
    return rows;
}

void pull_distant_anchors(Kernel& kernel, const SqueezeOptions& settings) {
    std::vector<const PadGap*> tightest;
    for (const PadGap& rule : kernel.problem().constraints.soft_gaps) tightest.push_back(&rule);
    std::stable_sort(tightest.begin(), tightest.end(),
                     [](const PadGap* a, const PadGap* b) { return a->reach < b->reach; });
    pull_distant_crystals(kernel, settings, tightest);
    pull_distant_small_anchors(kernel, settings, tightest);
}

}
}
