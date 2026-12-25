#include "layout_stage_internal.hpp"

namespace schgen::layout {
namespace {

constexpr NamedConstant reface_tries{"reface_tries", 24, "seats", "policy",
    "most legal opposite-face seats tried for an anchor in reface or Level-4 tree flip before giving up"};

bool rule_faced(const Kernel& kernel, const PadGap& rule) {
    return pair_faced_under(kernel.problem(), kernel.board(), rule.anchor, kernel.placement()[rule.anchor],
                            rule.member, kernel.placement()[rule.member], rule.or_under);
}

bool rebuild_owned_rule(Kernel& kernel, const SqueezeOptions& settings, const PadGap& rule) {
    const std::vector<char> under = owned_under(kernel.problem(), rule.anchor);
    const ConstructReport rebuilt = construct_owned(
        kernel, settings.pitch, static_cast<Nm>(constants::construct_reach.value), false, &under);
    return rebuilt.unseated.empty() && rule_faced(kernel, rule);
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
        if (!stage_detail::is_movable_non_edge(item) || !stage_detail::can_flip_to_face(problem, item, to))
            return false;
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

bool reface_improves_balance(const Kernel& kernel, const PadGap& rule, Face to) {
    const Problem& problem = kernel.problem();
    const std::size_t anchor = rule.anchor;
    const Pose from = kernel.placement()[anchor];
    std::size_t gained = 0, broken = 0;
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
    for (const auto& [lead, part] : stage_detail::path_face_pairs(problem)) {
        if (lead != anchor && part != anchor) continue;
        const std::size_t peer = lead == anchor ? part : lead;
        if (kernel.placement()[peer].face == to) ++gained;
        else ++broken;
    }
    return gained > broken;
}

bool reface(Kernel& kernel, const PadGap& rule, Nm pitch, Nm radius, std::size_t& aside) {
    const Problem& problem = kernel.problem();
    const std::size_t anchor = rule.anchor;
    const Part& item = problem.parts[anchor];
    const Pose from = kernel.placement()[anchor];
    const Face to = kernel.placement()[rule.member].face;
    if (to == from.face || !stage_detail::is_movable_non_edge(item) ||
        !stage_detail::can_flip_to_face(problem, item, to))
        return false;
    if (!reface_improves_balance(kernel, rule, to)) return false;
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

bool relax_derived_holds_and_reseat(Kernel& kernel, const SqueezeOptions& settings, const PadGap& rule,
                                    std::size_t& aside) {
    const Problem& problem = kernel.problem();
    if (kernel.placement()[rule.member].face != opposite(kernel.placement()[rule.anchor].face)) return false;
    const std::vector<std::size_t> relaxed = stage_detail::collect_derived_holds_for_part(problem, rule.member, rule.path);
    if (relaxed.empty()) return false;
    const Nm board_span = stage_detail::board_diagonal_span(kernel.board());
    stage_detail::relax_holds_to_span(kernel, relaxed, board_span);
    const Nm near = static_cast<Nm>(constants::ring_limit.value);
    const Nm wide = static_cast<Nm>(constants::wide_reach.value);
    const Nm coarse = static_cast<Nm>(constants::far_pitch.value);
    const bool seated = seat_faced(kernel, rule, settings.pitch, near, false, aside) ||
                        seat_faced(kernel, rule, settings.pitch, near, true, aside) ||
                        seat_faced(kernel, rule, coarse, wide, true, aside) || [&] {
                            const Snapshot before_rebuild = kernel.snapshot();
                            if (rebuild_owned_rule(kernel, settings, rule)) return true;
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
    stage_detail::tighten_relaxed_holds(problem, kernel, relaxed);
    return true;
}

bool flip_path_root_tree(Kernel& kernel, const SqueezeOptions& settings, const PadGap& rule) {
    const Problem& problem = kernel.problem();
    const std::size_t root = owner_root(problem, rule.anchor);
    const Face target_face = kernel.placement()[rule.member].face;
    if (target_face == kernel.placement()[rule.anchor].face) return false;
    const Part& root_item = problem.parts[root];
    if (!stage_detail::is_movable_non_edge(root_item, true) ||
        !stage_detail::can_flip_to_face(problem, root_item, target_face))
        return false;
    if (!kernel.movable_alone(root) && !kernel.release(root)) return false;
    const std::size_t before_unmet = stage_detail::unmet_count(kernel);
    const Pose root_from = kernel.placement()[root];
    const std::vector<char> under = owned_under(problem, root);
    const Snapshot base = kernel.snapshot();
    park_owned(kernel, under);
    kernel.park(root);
    const Snapshot parked_snap = kernel.snapshot();
    const Nm wide = static_cast<Nm>(constants::wide_reach.value);
    const Nm coarse = static_cast<Nm>(constants::far_pitch.value);
    const Nm reach_c = static_cast<Nm>(constants::construct_reach.value);
    const std::size_t max_tries = static_cast<std::size_t>(reface_tries.value);
    std::size_t tried = 0;
    for (const Point by : seat_ring(coarse, wide, {0, 0})) {
        if (tried >= max_tries) break;
        for (int quarter = 0; quarter < turn_count && tried < max_tries; ++quarter) {
            const Pose pose{shifted(root_from.at, by), combined(root_from.turn, static_cast<Turn>(quarter)), target_face};
            if (pose.face == Face::bottom && kernel.crowds_escape(root, pose)) continue;
            if (!kernel.seat(root, pose)) continue;
            ++tried;
            const ConstructReport rebuilt = construct_owned(kernel, settings.pitch, reach_c, false, &under);
            if (rebuilt.unseated.empty() && rule_faced(kernel, rule) && stage_detail::unmet_count(kernel) < before_unmet)
                return true;
            kernel.restore(parked_snap);
        }
    }
    kernel.restore(base);
    return false;
}

bool widen_and_reseat_rule(Kernel& kernel, const SqueezeOptions& settings, const PadGap& rule, std::size_t& aside) {
    const Nm wide = static_cast<Nm>(constants::wide_reach.value);
    const Nm coarse = static_cast<Nm>(constants::far_pitch.value);
    return stage_detail::repeat_widen_step(kernel, settings, true, true, [&] {
        if (seat_faced(kernel, rule, coarse, wide, true, aside)) return true;
        const Snapshot before_rebuild = kernel.snapshot();
        if (rebuild_owned_rule(kernel, settings, rule)) return true;
        kernel.restore(before_rebuild);
        return false;
    });
}

void repair_face_rule(Kernel& kernel, const SqueezeOptions& settings, const Bundles& clusters,
                      const PadGap& rule, std::vector<RepairRow>& rows) {
    const Problem& problem = kernel.problem();
    if (!rule.same_face || rule_faced(kernel, rule)) return;
    const Nm near = static_cast<Nm>(constants::ring_limit.value);
    const Nm wide = static_cast<Nm>(constants::wide_reach.value);
    const Nm coarse = static_cast<Nm>(constants::far_pitch.value);
    const std::string subject = problem.parts[rule.member].reference + " -> " + problem.parts[rule.anchor].reference;
    std::size_t aside = 0;
    const auto metric = [&] { return stage_detail::unmet_count(kernel); };
    const auto attempt = [&](const char* level, const std::string& action, const std::function<bool()>& step) {
        return stage_detail::run_repair_attempt(kernel, {level, rule.source, subject, action}, metric, step, rows, &settings);
    };
    const auto seat = [&](Nm pitch, Nm radius, bool evict) {
        return [&, pitch, radius, evict] { return seat_faced(kernel, rule, pitch, radius, evict, aside); };
    };
    if (attempt("0", "reseat at the pin on its face", seat(settings.pitch, near, false))) return;
    if (attempt("1", "reseat after moving small parts aside", seat(settings.pitch, near, true))) return;
    if (attempt("1", "reseat in the wide ring", seat(coarse, wide, true))) return;
    if (attempt("1", "reseat together with the parts tied to it", [&] { return seat_faced_together(kernel, rule, coarse, wide); })) return;
    if (attempt("1", "take the seat at the pin and reseat the parts in it by their own rules",
                [&] { return seat_faced_chain(kernel, rule, settings.pitch, near, aside); })) return;
    if (attempt("1", "seat every part owned by " + problem.parts[rule.anchor].reference + " again by rule, face-bound parts first",
                [&] { return rebuild_owned_rule(kernel, settings, rule); })) return;
    if (attempt("2", "move " + problem.parts[rule.anchor].reference + " and its face-tied set to the other face",
                [&] { return flip_set(kernel, rule.anchor); })) return;
    if (attempt("2", "move " + problem.parts[rule.anchor].reference + " to the face of " +
                     problem.parts[rule.member].reference + " at the nearest free seat and reseat",
                [&] { return reface(kernel, rule, coarse, wide, aside); })) return;
    if (attempt("3", "re-home the cluster of " + problem.parts[rule.anchor].reference + " and reseat", [&] {
            return rehome(kernel, clusters.units[clusters.unit_of[rule.anchor]]) &&
                   seat_faced(kernel, rule, coarse, wide, true, aside);
        })) return;
    if (attempt("3", "place " + problem.parts[owner_root(problem, rule.anchor)].reference +
                     " afresh with every part it owns, each seated by rule", [&] {
            const ConstructReport rebuilt = construct_afresh(
                kernel, settings.pitch, static_cast<Nm>(constants::construct_reach.value), rule.anchor);
            return rebuilt.arranged == 1 && rebuilt.unseated.empty() && rule_faced(kernel, rule);
        })) return;
    if (attempt("4", "widen every side one step at a time and reseat",
                [&] { return widen_and_reseat_rule(kernel, settings, rule, aside); })) return;
    if (attempt("4", "relax derived holds frozen on the opposite face and reseat",
                [&] { return relax_derived_holds_and_reseat(kernel, settings, rule, aside); })) return;
    if (rule.path) {
        const std::size_t root = owner_root(problem, rule.anchor);
        attempt("4", "flip " + problem.parts[root].reference + " and its owned tree to " +
                     problem.parts[rule.member].reference + "'s face",
                [&] { return flip_path_root_tree(kernel, settings, rule); });
    }
}

bool reseat_on_face(Kernel& kernel, std::size_t part, Face target, Nm pitch, Nm radius, bool evict,
                    const std::vector<Point>& aside_ring) {
    const Problem& problem = kernel.problem();
    const Part& item = problem.parts[part];
    if (!stage_detail::is_movable_non_edge(item) || !stage_detail::can_flip_to_face(problem, item, target))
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
}

bool flip_and_rehome(Kernel& kernel, const std::vector<std::size_t>& members, Face target) {
    const Problem& problem = kernel.problem();
    const Snapshot local = kernel.snapshot();
    std::vector<Move> flipped;
    for (const std::size_t member : members) {
        const Part& item = problem.parts[member];
        if (!stage_detail::is_movable_non_edge(item, true)) {
            kernel.restore(local);
            return false;
        }
        if (!kernel.movable_alone(member) && !kernel.release(member)) {
            kernel.restore(local);
            return false;
        }
        Pose pose = kernel.placement()[member];
        if (pose.face != target) {
            if (!stage_detail::can_flip_to_face(problem, item, target)) {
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
}

void repair_path_face_group(Kernel& kernel, const SqueezeOptions& settings, const Bundles& clusters,
                            const std::vector<std::size_t>& group, const std::vector<Point>& aside_ring,
                            std::vector<RepairRow>& rows) {
    const Problem& problem = kernel.problem();
    const Nm near = static_cast<Nm>(constants::ring_limit.value);
    const Nm wide = static_cast<Nm>(constants::wide_reach.value);
    const Nm coarse = static_cast<Nm>(constants::far_pitch.value);
    const Face target = path_face(problem, kernel.placement(), group);
    const std::string lead_name = problem.parts[group.front()].reference;
    const auto metric = [&] { return stage_detail::unmet_count(kernel); };
    for (const std::size_t part : group) {
        if (face_neutral(problem, part) || kernel.placement()[part].face == target) continue;
        const std::string subject = problem.parts[part].reference + " -> " + lead_name;
        const auto attempt = [&](const char* level, const std::string& action, const std::function<bool()>& step) {
            return stage_detail::run_repair_attempt(kernel, {level, "heavy-current path face", subject, action},
                                                    metric, step, rows, &settings);
        };
        if (attempt("1", "reseat on the path face near its place", [&] {
                return reseat_on_face(kernel, part, target, settings.pitch, near, true, aside_ring) ||
                       reseat_on_face(kernel, part, target, coarse, wide, true, aside_ring);
            })) continue;
        if (attempt("2", "move the part and its face-tied set to the path face", [&] { return flip_set(kernel, part); }))
            continue;
        if (attempt("3", "flip and re-home the cluster onto the path face", [&] {
                const auto& unit = clusters.units[clusters.unit_of[part]];
                return flip_and_rehome(kernel, unit, target) || (unit.size() > 1 && flip_and_rehome(kernel, {part}, target));
            })) continue;
        attempt("4", "widen every side one step at a time and reseat on the path face", [&] {
            return stage_detail::repeat_widen_step(kernel, settings, true, true, [&] {
                if (reseat_on_face(kernel, part, target, coarse, wide, true, aside_ring)) return true;
                const auto& unit = clusters.units[clusters.unit_of[part]];
                return flip_and_rehome(kernel, unit, target) || (unit.size() > 1 && flip_and_rehome(kernel, {part}, target));
            });
        });
    }
}

bool rehome_rival_clusters(Kernel& kernel, const Bundles& clusters, const NetOrder& rule, Nm pitch) {
    const Problem& problem = kernel.problem();
    const Pose& anchor_pose = kernel.placement()[rule.anchor];
    const Nm lead_gap = squared_net_gap(problem, rule.anchor, anchor_pose, rule.anchor_names, rule.lead,
                                        kernel.placement()[rule.lead], rule.net);
    std::set<std::size_t> moved_units;
    bool any_rehomed = false;
    for (const std::size_t rival : rule.rivals) {
        if (kernel.parked(rival) || !stage_detail::is_movable_non_edge(problem.parts[rival], true)) continue;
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
    return any_rehomed && seat_first(kernel, rule, pitch);
}

void repair_single_net_order(Kernel& kernel, const SqueezeOptions& settings, const Bundles& clusters,
                             const NetOrder& rule, std::vector<RepairRow>& rows) {
    const Problem& problem = kernel.problem();
    if (net_order_met(problem, rule, kernel.placement(), rule.lead, nullptr)) return;
    const std::string subject = problem.parts[rule.lead].reference + " -> " + problem.parts[rule.anchor].reference;
    const auto metric = [&] { return stage_detail::unmet_count(kernel); };
    const auto attempt = [&](const char* level, const std::string& action, const std::function<bool()>& step) {
        return stage_detail::run_repair_attempt(kernel, {level, "protection order", subject, action},
                                                metric, step, rows, &settings);
    };
    if (attempt("1", "seat the protection part first and move the parts nearer than it back",
                [&] { return seat_first(kernel, rule, settings.pitch); })) return;
    rows.back().action += "; " + order_obstacles(kernel, rule, settings.pitch);
    if (attempt("2", "move the parts that crowd the pin back with the parts tied to them and seat the protection part",
                [&] { return clear_first(kernel, rule, settings.pitch); })) return;
    if (attempt("3", "re-home rival clusters nearer the pin and seat the protection part",
                [&] { return rehome_rival_clusters(kernel, clusters, rule, settings.pitch); })) return;
    attempt("4", "widen every side one step at a time and reorder", [&] {
        return stage_detail::repeat_widen_step(kernel, settings, true, false, [&] {
            lead_first(kernel, settings.pitch);
            return net_order_met(problem, rule, kernel.placement(), rule.lead, nullptr) ||
                   seat_first(kernel, rule, settings.pitch) ||
                   clear_first(kernel, rule, settings.pitch);
        });
    });
}

}

namespace stage_detail {

std::vector<RepairRow> repair_inherited(Kernel& kernel, const SqueezeOptions& settings, const Bundles& clusters,
                                        std::size_t& inherited) {
    const Problem& problem = kernel.problem();
    std::vector<RepairRow> rows;
    inherited = unmet_count(kernel);
    std::vector<const PadGap*> tightest;
    for (const PadGap& rule : problem.constraints.soft_gaps) tightest.push_back(&rule);
    std::stable_sort(tightest.begin(), tightest.end(), [](const PadGap* a, const PadGap* b) { return a->reach < b->reach; });
    for (const PadGap* next : tightest) repair_face_rule(kernel, settings, clusters, *next, rows);
    const std::vector<Point> aside_ring = seat_ring(settings.pitch, static_cast<Nm>(constants::aside_reach.value), {0, 0});
    for (const std::vector<std::size_t>& group : path_groups(problem))
        repair_path_face_group(kernel, settings, clusters, group, aside_ring, rows);
    for (const NetOrder& rule : net_orders_of(problem))
        repair_single_net_order(kernel, settings, clusters, rule, rows);
    return rows;
}

}
}
