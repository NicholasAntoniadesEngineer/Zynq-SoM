#include "layout_stage_internal.hpp"
#include "schgen/perf_config.hpp"

namespace schgen::layout {
namespace detail {
bool variant_is_true_2d_bga(const Variant& variant);
}
namespace {

constexpr NamedConstant bga_snap_nudge_cap{
    "bga_snap_nudge_cap", 24, "parts", "policy",
    "maximum movable parts co-shifted during minimal conflict-driven fine-pitch array lattice alignment"};
constexpr NamedConstant bga_snap_nudge_hops{
    "bga_snap_nudge_hops", 4, "hops", "policy",
    "maximum neighbor expansion hops when collecting movable parts for fine-pitch array lattice alignment"};
[[maybe_unused]] constexpr std::array layout_stage_lay_local_registry{
    bga_snap_nudge_cap, bga_snap_nudge_hops};

Nm nearest_lattice(Nm value, Nm modulus) {
    const Nm half = modulus / 2;
    const Nm rem = value % modulus;
    if (rem >= 0) return rem >= half ? value + (modulus - rem) : value - rem;
    return -rem >= half ? value - (modulus + rem) : value - rem;
}

std::optional<Point> first_smd_pad_local(const Variant& variant) {
    for (const PadShape& pad : variant.pads)
        if (!pad.through) return pad.centre;
    return std::nullopt;
}

std::vector<Point> bga_phase_candidates(Point origin, Nm rx, Nm ry, Nm modulus) {
    const Nm dx_base = nearest_lattice(rx, modulus) - rx;
    const Nm dy_base = nearest_lattice(ry, modulus) - ry;
    std::vector<Point> cands;
    cands.reserve(9);
    for (const Nm ox : {-modulus, Nm{0}, modulus})
        for (const Nm oy : {-modulus, Nm{0}, modulus})
            cands.push_back(Point{origin.x + dx_base + ox, origin.y + dy_base + oy});
    std::sort(cands.begin(), cands.end(), [&](const Point& a, const Point& b) {
        const Nm adx = a.x - origin.x, ady = a.y - origin.y;
        const Nm bdx = b.x - origin.x, bdy = b.y - origin.y;
        const Nm ad2 = adx * adx + ady * ady;
        const Nm bd2 = bdx * bdx + bdy * bdy;
        return std::tie(ad2, a.x, a.y) < std::tie(bd2, b.x, b.y);
    });
    return cands;
}

bool is_nudgeable_part(const Kernel& kernel, std::size_t part) {
    if (kernel.parked(part)) return false;
    const Part& item = kernel.problem().parts[part];
    return !item.fixed && !item.edge && !item.corner;
}

bool try_snap_unit(Kernel& kernel, const Bundles& clusters, std::size_t part, Point from,
                   const std::vector<Point>& cands) {
    const std::vector<std::size_t>& unit = clusters.units[clusters.unit_of[part]];
    if (unit.size() <= 1) return false;
    for (const std::size_t member : unit)
        if (!is_nudgeable_part(kernel, member)) return false;
    std::vector<Move> moves;
    moves.reserve(unit.size());
    for (const Point target : cands) {
        const Point delta{target.x - from.x, target.y - from.y};
        moves.clear();
        for (const std::size_t member : unit) {
            Pose mp = kernel.placement()[member];
            mp.at = shifted(mp.at, delta);
            moves.push_back({member, mp});
        }
        if (kernel.move_many(moves)) return true;
    }
    return false;
}

bool gap_breaks_under_shift(const Problem& problem, const PadGap& rule, Nm limit,
                            const Placement& before_pl, const Placement& after_pl) {
    const Nm before = pad_gap_length(problem, rule, before_pl);
    const Nm after = pad_gap_length(problem, rule, after_pl);
    const Nm guard = problem.rules.compare_guard;
    const bool ok_before = rule.sense == Sense::at_most ? before <= limit + guard : before >= limit - guard;
    const bool ok_after = rule.sense == Sense::at_most ? after <= limit + guard : after >= limit - guard;
    if (ok_after) return false;
    return ok_before || (rule.sense == Sense::at_most ? after > before : after < before);
}

bool is_nudge_partner_allowed(const Kernel& kernel, std::size_t part) {
    if (!is_nudgeable_part(kernel, part)) return false;
    const Problem& problem = kernel.problem();
    const Variant& variant = problem.footprints[problem.parts[part].footprint].on(kernel.placement()[part].face);
    return !detail::variant_is_true_2d_bga(variant);
}

bool breaks_external_pad_gap(const Kernel& kernel, std::size_t part, Point shift, const std::vector<char>& in_set) {
    const Problem& problem = kernel.problem();
    const Placement& base = kernel.placement();
    Placement trial = base;
    trial[part].at = shifted(trial[part].at, shift);
    for (std::size_t idx = 0; idx < problem.constraints.pad_gaps.size(); ++idx) {
        const PadGap& rule = problem.constraints.pad_gaps[idx];
        if (rule.anchor != part && rule.member != part) continue;
        const std::size_t other = rule.anchor == part ? rule.member : rule.anchor;
        if (in_set[other]) continue;
        if (gap_breaks_under_shift(problem, rule, kernel.pad_gap_limit(idx), base, trial)) return true;
    }
    return false;
}

Point choose_blocker_shift(const Kernel& kernel, std::size_t blocker, Point delta, const std::vector<char>& in_set) {
    if (delta.x != 0 && delta.y != 0) {
        for (const Point candidate : {delta, Point{0, delta.y}, Point{delta.x, 0}})
            if (!breaks_external_pad_gap(kernel, blocker, candidate, in_set)) return candidate;
    }
    return delta;
}

bool expand_gap_partners(const Kernel& kernel, std::vector<std::size_t>& selected,
                         std::vector<char>& in_set, std::size_t cap, Placement& shifted_pl) {
    const Problem& problem = kernel.problem();
    const Placement& base = kernel.placement();
    const auto& rules = problem.constraints.pad_gaps;
    for (bool changed = true; changed;) {
        changed = false;
        for (std::size_t idx = 0; idx < rules.size(); ++idx) {
            const PadGap& rule = rules[idx];
            if (in_set[rule.anchor] == in_set[rule.member]) continue;
            if (!gap_breaks_under_shift(problem, rule, kernel.pad_gap_limit(idx), base, shifted_pl)) continue;
            const std::size_t fixed_end = in_set[rule.anchor] ? rule.anchor : rule.member;
            const std::size_t partner = in_set[rule.anchor] ? rule.member : rule.anchor;
            if (!is_nudge_partner_allowed(kernel, partner) || selected.size() >= cap) return false;
            const Point step{shifted_pl[fixed_end].at.x - base[fixed_end].at.x,
                             shifted_pl[fixed_end].at.y - base[fixed_end].at.y};
            in_set[partner] = 1;
            selected.push_back(partner);
            shifted_pl[partner].at = shifted(shifted_pl[partner].at, step);
            changed = true;
        }
    }
    return true;
}

std::optional<Point> dispersion_counter_step(const Kernel& kernel, std::size_t part,
                                               const Pose& trial, const Box& hull,
                                               std::size_t& axis_flag) {
    const Problem& problem = kernel.problem();
    const Variant& variant = problem.footprints[problem.parts[part].footprint].on(trial.face);
    const Box moved = placed(variant.gate_box, trial.at, trial.turn);
    if (moved.y1 > hull.y1) { axis_flag = 0; return Point{0, moved.y1 - hull.y1}; }
    if (moved.y0 < hull.y0) { axis_flag = 1; return Point{0, moved.y0 - hull.y0}; }
    if (moved.x1 > hull.x1) { axis_flag = 2; return Point{moved.x1 - hull.x1, 0}; }
    if (moved.x0 < hull.x0) { axis_flag = 3; return Point{moved.x0 - hull.x0, 0}; }
    return std::nullopt;
}

bool add_dispersion_counterparts(const Kernel& kernel, std::vector<std::size_t>& selected,
                                 std::vector<char>& in_set, std::size_t cap,
                                 Placement& shifted_pl) {
    const Problem& problem = kernel.problem();
    const Placement& base = kernel.placement();
    bool added = false;
    for (std::size_t idx = 1; idx < selected.size(); ++idx) {
        const std::size_t member = selected[idx];
        const auto rej = kernel.rejection(member, shifted_pl[member]);
        if (!rej || rej->kind != Breach::dispersion) continue;
        const std::string& grp = problem.parts[member].group;
        std::optional<Box> hull;
        for (std::size_t k = 0; k < problem.parts.size(); ++k) {
            if (!problem.parts[k].cohesion_member || problem.parts[k].group != grp || kernel.parked(k)) continue;
            const Variant& v = problem.footprints[problem.parts[k].footprint].on(base[k].face);
            const Box gb = placed(v.gate_box, base[k].at, base[k].turn);
            hull = hull ? united(*hull, gb) : gb;
        }
        if (!hull) continue;
        std::size_t axis_flag = 0;
        const auto step = dispersion_counter_step(kernel, member, shifted_pl[member], *hull, axis_flag);
        if (!step) continue;
        for (std::size_t k = 0; k < problem.parts.size(); ++k) {
            if (in_set[k] || !problem.parts[k].cohesion_member || problem.parts[k].group != grp) continue;
            if (kernel.parked(k)) continue;
            const Variant& v = problem.footprints[problem.parts[k].footprint].on(base[k].face);
            const Box gb = placed(v.gate_box, base[k].at, base[k].turn);
            const bool match = (axis_flag == 0 && gb.y0 == hull->y0) || (axis_flag == 1 && gb.y1 == hull->y1) ||
                               (axis_flag == 2 && gb.x0 == hull->x0) || (axis_flag == 3 && gb.x1 == hull->x1);
            if (!match) continue;
            if (!is_nudge_partner_allowed(kernel, k) || selected.size() >= cap) return false;
            in_set[k] = 1;
            selected.push_back(k);
            shifted_pl[k].at = shifted(shifted_pl[k].at, *step);
            added = true;
        }
    }
    return added;
}

bool try_snap_nudge_target(Kernel& kernel, std::size_t part, Point delta) {
    const std::size_t cap = static_cast<std::size_t>(bga_snap_nudge_cap.value);
    const std::size_t max_hops = static_cast<std::size_t>(bga_snap_nudge_hops.value);
    std::vector<char> in_set(kernel.problem().parts.size(), 0);
    std::vector<std::size_t> selected{part};
    in_set[part] = 1;
    Placement shifted_pl = kernel.placement();
    shifted_pl[part].at = shifted(shifted_pl[part].at, delta);
    const BlockerPolicy policy{&kernel, [](const void* raw, std::size_t blocker) -> bool {
        return is_nudge_partner_allowed(*static_cast<const Kernel*>(raw), blocker);
    }, nullptr, 0};
    std::vector<Move> moves;
    for (std::size_t hop = 0; hop <= max_hops; ++hop) {
        if (!expand_gap_partners(kernel, selected, in_set, cap, shifted_pl)) return false;
        moves.clear();
        moves.reserve(selected.size());
        for (const std::size_t member : selected) moves.push_back({member, shifted_pl[member]});
        if (kernel.move_many(moves)) return true;
        if (hop == max_hops) break;
        const Probe probe = kernel.probe(moves, &policy);
        if (!probe.placeable || probe.blockers.empty()) {
            if (add_dispersion_counterparts(kernel, selected, in_set, cap, shifted_pl)) continue;
            return false;
        }
        bool added = false;
        for (const std::size_t blocker : probe.blockers) {
            if (in_set[blocker]) continue;
            if (!is_nudge_partner_allowed(kernel, blocker) || selected.size() >= cap) return false;
            const Point step = choose_blocker_shift(kernel, blocker, delta, in_set);
            in_set[blocker] = 1;
            selected.push_back(blocker);
            shifted_pl[blocker].at = shifted(shifted_pl[blocker].at, step);
            added = true;
        }
        if (!added) return false;
    }
    return false;
}

bool snap_bga_part(Kernel& kernel, const Bundles& clusters, std::size_t part, Nm modulus) {
    const Problem& problem = kernel.problem();
    const Pose pose = kernel.placement()[part];
    const Variant& variant = problem.footprints[problem.parts[part].footprint].on(pose.face);
    const std::optional<Point> local_pad = first_smd_pad_local(variant);
    const Point pad_pt = local_pad ? placed(*local_pad, pose.at, pose.turn) : pose.at;
    const Box out = problem.board.outline();
    const Nm rx = pad_pt.x - out.x0;
    const Nm ry = pad_pt.y - out.y0;
    if (rx % modulus == 0 && ry % modulus == 0) return false;
    const std::vector<Point> cands = bga_phase_candidates(pose.at, rx, ry, modulus);
    for (const Point target : cands)
        if (kernel.move(part, Pose{target, pose.turn, pose.face})) return true;
    if (try_snap_unit(kernel, clusters, part, pose.at, cands)) return true;
    for (const Point target : cands)
        if (try_snap_nudge_target(kernel, part, Point{target.x - pose.at.x, target.y - pose.at.y})) return true;
    return false;
}

bool snap_bga_phase(Kernel& kernel) {
    const Problem& problem = kernel.problem();
    const Nm modulus = static_cast<Nm>(constants::bga_phase_snap_nm.value);
    if (modulus <= 0) return false;
    const Bundles clusters = bundle(problem);
    bool moved = false;
    for (std::size_t part = 0; part < problem.parts.size(); ++part) {
        if (kernel.parked(part)) continue;
        const Part& item = problem.parts[part];
        if (item.fixed || item.edge || item.corner) continue;
        const Pose pose = kernel.placement()[part];
        const Variant& variant = problem.footprints[item.footprint].on(pose.face);
        if (!detail::variant_is_true_2d_bga(variant)) continue;
        if (snap_bga_part(kernel, clusters, part, modulus)) moved = true;
    }
    return moved;
}

double squeeze_area(const SqueezeReport& report) {
    return to_mm(report.after.width) * to_mm(report.after.height);
}

bool smaller_squeeze(const SqueezeReport& one, const SqueezeReport& other) {
    return std::make_tuple(squeeze_area(one), one.pulled_after, one.routed_after) <
           std::make_tuple(squeeze_area(other), other.pulled_after, other.routed_after);
}

Problem prepare_seated_problem(const Problem& stated, const Placement& handed, const SqueezeOptions& settings,
                               StageResult& result, Board& seated_board, Placement& placement) {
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
            pair_faced_under(problem, seated_board, rule.anchor, placement[rule.anchor],
                             rule.member, placement[rule.member], rule.or_under))
            rule.limit = std::min(rule.limit, std::max(rule.reach, pad_gap_length(problem, rule, placement)) +
                                                  hold_policy().hold_slack);
    return problem;
}

std::string listed_breaches(const Kernel& kernel, const char* when) {
    std::string text = std::string("ILLEGAL ") + when + ":";
    const Problem& entry = kernel.problem();
    std::size_t shown = 0;
    for (const Violation& violation : kernel.violations()) {
        if (++shown > stage_detail::straggler_rows) break;
        text += " " + stage_detail::format_breach_tag(entry, violation);
    }
    return text + " (" + std::to_string(kernel.violations().size()) + ")\n";
}

void append_left_convergence(const Kernel& attracted, const SqueezeOptions& settings,
                             std::size_t left, StageResult& result) {
    const Problem& entry = attracted.problem();
    for (const PadGap& rule : entry.constraints.soft_gaps)
        if (rule.same_face && !pair_faced_under(entry, attracted.board(), rule.anchor,
                                                attracted.placement()[rule.anchor], rule.member,
                                                attracted.placement()[rule.member], rule.or_under))
            result.convergence += "LEFT " + entry.parts[rule.member].reference + " -> " +
                                  entry.parts[rule.anchor].reference + " (" + rule.source + ") on the other face: " +
                                  seat_obstacles(attracted, rule, settings.pitch) + "\n";
    for (const auto& [lead, part] : stage_detail::path_face_pairs(entry))
        if (attracted.placement()[lead].face != attracted.placement()[part].face)
            result.convergence += "LEFT " + entry.parts[part].reference + " off the face of " +
                                  entry.parts[lead].reference + ", the face of their heavy-current path\n";
    for (const NetOrder& rule : net_orders_of(entry)) {
        if (net_order_met(entry, rule, attracted.placement(), rule.lead, nullptr)) continue;
        const auto at = [&](std::size_t part) {
            const Pose& pose = attracted.placement()[part];
            std::ostringstream out;
            out << entry.parts[part].reference << " at " << to_mm(pose.at.x) << "," << to_mm(pose.at.y)
                << (pose.face == Face::top ? " top" : " rear") << ", "
                << std::sqrt(static_cast<double>(squared_net_gap(entry, rule.anchor, attracted.placement()[rule.anchor],
                                                                 rule.anchor_names, part, pose, rule.net))) /
                       static_cast<double>(to_nm(1.0))
                << " mm from the pin";
            return out.str();
        };
        std::string text = "LEFT protection order: " + at(rule.lead) + "; nearer:";
        const Nm lead = squared_net_gap(entry, rule.anchor, attracted.placement()[rule.anchor], rule.anchor_names,
                                        rule.lead, attracted.placement()[rule.lead], rule.net);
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
                                 (violation.other == violation.part
                                      ? std::string("leaves the board or runs into the module")
                                      : entry.parts[violation.other].reference + " stands in");
        result.convergence += "LEFT plug path: " + line + "\n";
        shut += "\n  " + line;
    }
    if (!shut.empty())
        throw LayoutError("layout: a plug path was handed over blocked and no turn, seat or cluster move clears it:" +
                          shut + "\n" + result.convergence);
    if (left > 0)
        throw LayoutError("layout: " + std::to_string(left) +
                          " face pairs or protection orders could not be repaired within the stated budget\n" +
                          result.convergence);
}

void run_entry_repair_and_verify(Kernel& attracted, Problem& problem, const SqueezeOptions& settings,
                                 const LayFlags& flags, StageResult& result) {
    std::string illegal_entry, illegal_separated;
    if (flags.construct) {
        result.construct = construct_owned(attracted, settings.pitch, static_cast<Nm>(constants::construct_reach.value), true);
        if (!result.construct->unseated.empty())
            throw LayoutError("layout: no seat by rule for some owned parts\n" + construct_summary(*result.construct));
    }
    repair_start(attracted, settings, result, [&](bool separated) {
        (separated ? illegal_separated : illegal_entry) = listed_breaches(
            attracted, separated ? "after connector separation" : "handed over");
    });
    stage_detail::sync_relaxed_pad_gaps(attracted, problem);
    const std::size_t left = start_debt(attracted);
    result.convergence = result.paths.report +
                         (result.construct ? construct_summary(*result.construct) : std::string()) +
                         stage_detail::convergence_text(result, left) + illegal_entry + illegal_separated +
                         listed_breaches(attracted, "after repair");
    append_left_convergence(attracted, settings, left, result);
}

Problem build_held_problem(Problem problem, const Kernel& attracted, StageResult& result) {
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
    for (const auto& [lead, part] : stage_detail::path_face_pairs(problem))
        if (attracted.placement()[lead].face == attracted.placement()[part].face) {
            held.constraints.face_pairs.push_back(
                {lead, part, "face of the heavy-current path through " + problem.parts[lead].reference, false});
            ++result.faced;
        } else {
            ++result.unfaced;
        }
    tighten_holds(held, attracted.placement(), hold_policy());
    held.rules.tall_module_clearance = to_nm(constants::tall_module_clearance.value);
    return held;
}

bool evict_for_owner_pull(Kernel& kernel, const Problem& held, std::size_t part, std::size_t owner,
                          const Pose& owner_pose, const std::vector<Face>& faces,
                          const std::vector<const std::vector<Point>*>& rings, const std::vector<Point>& aside) {
    const std::size_t evict_budget = static_cast<std::size_t>(constants::evict_tries.value);
    const std::size_t probe_cap = static_cast<std::size_t>(constants::evict_probe_scans.value);
    struct EvictCtx {
        const Problem* held;
        std::size_t owner;
        int small_pins;
    } ctx{&held, owner, static_cast<int>(constants::small_pins.value)};
    const BlockerPolicy policy{&ctx, [](const void* raw, std::size_t blocker) -> bool {
        const auto* c = static_cast<const EvictCtx*>(raw);
        const Part& b = c->held->parts[blocker];
        return blocker != c->owner && !b.fixed && !b.connector && b.fanout_pins <= c->small_pins;
    }, nullptr, 0};
    std::vector<Move> moves_buf(1);
    for (const Face target_face : faces) {
        for (const std::vector<Point>* ring : rings) {
            std::size_t tries = 0, probe_scans = 0;
            for (const Point by : *ring) {
                if (tries >= evict_budget || probe_scans >= probe_cap) break;
                for (int turn = 0; turn < turn_count && tries < evict_budget && probe_scans < probe_cap; ++turn) {
                    const Pose pose{shifted(owner_pose.at, by), static_cast<Turn>(turn), target_face};
                    if (target_face == Face::bottom && kernel.crowds_escape(part, pose)) continue;
                    ++probe_scans;
                    moves_buf[0] = {part, pose};
                    const Probe probe = kernel.probe(moves_buf, &policy);
                    if (!probe.placeable || probe.blockers.empty()) continue;
                    ++tries;
                    if (takes_seat(kernel, part, pose, aside) && !kernel.breach(part)) return true;
                }
            }
        }
    }
    return false;
}

bool pull_part_to_owner(Kernel& kernel, const Problem& held, const SqueezeOptions& settings, std::size_t part) {
    if (part >= held.ownership.size() || !held.ownership[part].owner) return false;
    const std::size_t owner = *held.ownership[part].owner;
    if (owner == part || kernel.parked(owner)) return false;
    const Part& item = held.parts[part];
    if (!stage_detail::is_movable_non_edge(item, true)) return false;
    const Snapshot before = kernel.snapshot();
    if (!kernel.movable_alone(part) && !kernel.release(part)) return false;
    const Pose owner_pose = kernel.placement()[owner];
    const Pose from = kernel.placement()[part];
    std::vector<Face> faces;
    const auto can_face = [&](Face target_face) {
        return target_face == from.face || stage_detail::can_flip_to_face(held, item, target_face);
    };
    if (can_face(owner_pose.face)) faces.push_back(owner_pose.face);
    const Face alt_face = opposite(owner_pose.face);
    if (can_face(alt_face)) faces.push_back(alt_face);
    if (faces.empty()) {
        kernel.restore(before);
        return false;
    }
    const std::vector<Point> near_ring = seat_ring(settings.pitch, static_cast<Nm>(constants::ring_limit.value), {0, 0});
    const std::vector<Point> wide_ring = seat_ring(static_cast<Nm>(constants::far_pitch.value),
                                                   static_cast<Nm>(constants::wide_reach.value), {0, 0});
    const std::vector<Point> aside = seat_ring(settings.pitch, static_cast<Nm>(constants::aside_reach.value), {0, 0});
    const std::vector<const std::vector<Point>*> rings{&near_ring, &wide_ring};
    for (const Face target_face : faces)
        for (const std::vector<Point>* ring : rings)
            for (const Point by : *ring)
                for (int turn = 0; turn < turn_count; ++turn) {
                    const Pose pose{shifted(owner_pose.at, by), static_cast<Turn>(turn), target_face};
                    if (target_face == Face::bottom && kernel.crowds_escape(part, pose)) continue;
                    if (kernel.move(part, pose) && !kernel.breach(part)) return true;
                }
    if (evict_for_owner_pull(kernel, held, part, owner, owner_pose, faces, rings, aside)) return true;
    kernel.restore(before);
    return false;
}

bool try_flip_part_to_bottom(Kernel& kernel, const Problem& held, std::size_t part) {
    if (!stage_detail::can_flip_to_face(held, held.parts[part], Face::bottom)) return false;
    Pose flipped = kernel.placement()[part];
    flipped.face = Face::bottom;
    return kernel.move(part, flipped) && !kernel.breach(part);
}

bool rehome_core_crowding_unit(Kernel& kernel, Problem& held, const SqueezeOptions& settings,
                               const StageResult& result, const std::vector<std::size_t>& unit, std::size_t part) {
    bool homed = unit.size() == 1 && try_flip_part_to_bottom(kernel, held, part);
    if (!homed) homed = rehome(kernel, unit);
    if (!homed && unit.size() > 1) homed = try_flip_part_to_bottom(kernel, held, part);
    if (!homed && unit.size() > 1) homed = rehome(kernel, {part});
    if (!homed) homed = pull_part_to_owner(kernel, held, settings, part);
    for (std::size_t round = 0; !homed && round < static_cast<std::size_t>(constants::spread_rounds.value); ++round) {
        const Box hull = hull_at(held, kernel.placement(), unit);
        const Nm room = std::max(hull.width(), hull.height()) + result.spread.widest;
        bool opened = false;
        for (const Side side : {Side::north, Side::south, Side::west, Side::east}) {
            if (homed) break;
            const std::vector<Violation> known = kernel.violations();
            const Snapshot closed = kernel.snapshot();
            if (!open_side(kernel, settings, side, room) || stage_detail::adds_breach(known, kernel.violations())) {
                kernel.restore(closed);
                continue;
            }
            opened = true;
            homed = rehome(kernel, unit) || (unit.size() > 1 && rehome(kernel, {part})) ||
                    pull_part_to_owner(kernel, held, settings, part);
        }
        if (!opened) break;
    }
    if (!homed) {
        const std::vector<std::size_t> relaxed = stage_detail::collect_derived_holds_for_part(held, part, false);
        if (!relaxed.empty()) {
            const Snapshot before_relax = kernel.snapshot();
            stage_detail::relax_holds_to_span(kernel, relaxed, stage_detail::board_diagonal_span(kernel.board()));
            homed = pull_part_to_owner(kernel, held, settings, part) || rehome(kernel, {part}) || rehome(kernel, unit);
            if (homed) stage_detail::tighten_relaxed_holds(held, kernel, relaxed, &held);
            else kernel.restore(before_relax);
        }
    }
    return homed;
}

void clear_module_core_crowding(Kernel& kernel, Problem& held, const SqueezeOptions& settings,
                                StageResult& result, const Bundles& clusters) {
    bool parked_for_core = false;
    for (const Violation& crowding : kernel.violations()) {
        if (crowding.kind != Breach::module_core || !kernel.breach(crowding.part)) continue;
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
            if (unit_nets.count(tap.net) != 0 && !kernel.parked(tap.part) && !held.parts[tap.part].fixed &&
                !field_bound(tap.part)) {
                kernel.park(tap.part);
                parked_for_core = true;
            }
        if (!rehome_core_crowding_unit(kernel, held, settings, result, unit, crowding.part))
            throw LayoutError("layout: " + held.parts[crowding.part].reference +
                              " is taller than the module's underside and no place clears the module by the tall-part margin");
        ++result.cleared;
    }
    if (parked_for_core) seat_taps(kernel, settings);
}

std::vector<RepairRow> require_taps_seated(Kernel& kernel, const SqueezeOptions& settings) {
    std::vector<RepairRow> seated_points = seat_taps(kernel, settings);
    std::string why;
    for (const RepairRow& row : seated_points)
        if (!row.kept) why += "\n  " + row.subject + ": " + row.action;
    if (!why.empty())
        throw LayoutError("layout: test points lost their net when other parts moved and have no seat within the stub limit" + why);
    return seated_points;
}

DrawReport run_draw_in_safe(Kernel& kernel, const SqueezeOptions& settings) {
    const Snapshot undrawn = kernel.snapshot();
    DrawReport report = draw_in(kernel);
    seat_taps(kernel, settings);
    if (const std::string stranded = stage_detail::stranded_taps(kernel); !stranded.empty()) {
        kernel.restore(undrawn);
        report.moved = 0;
        report.routed_after = report.routed_before;
        report.pulled_after = report.pulled_before;
        report.stranded = stranded;
    }
    return report;
}

ArrangeReport run_arrange_safe(Kernel& kernel, const SqueezeOptions& settings,
                               std::optional<SqueezeSeed>* best_squeeze = nullptr) {
    return arrange(kernel, settings, [&] {
        seat_taps(kernel, settings);
        return stage_detail::stranded_taps(kernel).empty();
    }, best_squeeze);
}

void run_lay_plan_and_arrange(Kernel& kernel, const SqueezeOptions& settings, const LayFlags& flags,
                              StageResult& result, std::optional<SqueezeSeed>& plain_seed) {
    if (flags.plan) {
        const Snapshot unplanned = kernel.snapshot();
        result.lay = lay_out(kernel);
        seat_taps(kernel, settings);
        if (const std::string stranded = stage_detail::stranded_taps(kernel); !stranded.empty()) {
            kernel.restore(unplanned);
            result.lay->taken = false;
            result.lay->unseated.push_back("test points left off their nets:" + stranded);
        }
        result.draw = run_draw_in_safe(kernel, settings);
    }
    if (flags.arrange) result.arrange = run_arrange_safe(kernel, settings, &plain_seed);
}

struct ParallelJob {
    std::optional<std::size_t> trial_index;
    std::vector<RepairRow> tap_repairs;
    Snapshot start_state;
    bool needs_draw = false;
    bool needs_arrange = false;
    std::optional<SqueezeSeed> cached_squeeze;
};

struct ParallelOutcome {
    SqueezeReport report;
    Snapshot state;
    std::vector<RepairRow> tap_repairs;
};

ParallelOutcome run_balance_job(Kernel& worker, const SqueezeOptions& job_opts, const ParallelJob& job) {
    ParallelOutcome out;
    std::optional<SqueezeSeed> cached = job.cached_squeeze;
    if (job.needs_draw) (void)run_draw_in_safe(worker, job_opts);
    if (job.needs_arrange) {
        cached.reset();
        (void)run_arrange_safe(worker, job_opts, &cached);
    }
    if (job.trial_index) {
        out.tap_repairs = require_taps_seated(worker, job_opts);
        (void)worker.routed_length();
    }
    out.report = squeeze_best(worker, job_opts, cached ? &*cached : nullptr);
    out.state = worker.snapshot();
    return out;
}

std::vector<ParallelJob> collect_balance_jobs(Kernel& kernel, const SqueezeOptions& settings, const LayFlags& flags,
                                              const Snapshot& seated, StageResult& result,
                                              std::optional<SqueezeSeed> plain_seed) {
    const Nm sink_reach = static_cast<Nm>(constants::sink_reach.value);
    std::vector<RepairRow> plain_taps = require_taps_seated(kernel, settings);
    (void)kernel.routed_length();
    std::vector<ParallelJob> jobs;
    jobs.push_back({std::nullopt, std::move(plain_taps), kernel.snapshot(), false, false, std::move(plain_seed)});
    const bool should_arrange = flags.arrange && result.arrange.plans.size() > 1;
    std::vector<Placement> starts;
    for (const BalanceScope scope : {BalanceScope::mirrored, BalanceScope::anywhere}) {
        kernel.restore(seated);
        BalanceTrial trial{scope, balance_faces(kernel, settings.pitch, sink_reach, scope)};
        const bool repeats = std::find(starts.begin(), starts.end(), kernel.placement()) != starts.end();
        const std::size_t tidx = result.trials.size();
        result.trials.push_back(std::move(trial));
        if (result.trials.back().balance.flipped != 0 && !repeats) {
            starts.push_back(kernel.placement());
            jobs.push_back({tidx, {}, kernel.snapshot(), flags.plan, should_arrange, std::nullopt});
        }
    }
    return jobs;
}

std::vector<ParallelOutcome> execute_balance_jobs(Kernel& kernel, const SqueezeOptions& settings,
                                                  const std::vector<ParallelJob>& jobs) {
    std::vector<ParallelOutcome> outcomes(jobs.size());
    const std::size_t max_workers = std::max<std::size_t>(
        1, settings.workers > 0 ? settings.workers : static_cast<std::size_t>(constants::squeeze_workers.value));
    SqueezeOptions job_opts = settings;
    job_opts.diagnose_blockers = false;
    job_opts.workers = max_workers;
    run_parallel_indexed(
        jobs.size(), max_workers, kernel, [&]() { return Kernel(kernel); },
        [&](std::size_t idx, Kernel& worker) {
            worker.restore(jobs[idx].start_state);
            outcomes[idx] = run_balance_job(worker, job_opts, jobs[idx]);
        });
    return outcomes;
}

void apply_best_balance_outcome(Kernel& kernel, const std::vector<ParallelJob>& jobs,
                                std::vector<ParallelOutcome>& outcomes, StageResult& result) {
    for (std::size_t idx = 0; idx < jobs.size(); ++idx) {
        result.repairs.insert(result.repairs.end(), jobs[idx].tap_repairs.begin(), jobs[idx].tap_repairs.end());
        result.repairs.insert(result.repairs.end(), outcomes[idx].tap_repairs.begin(), outcomes[idx].tap_repairs.end());
    }
    SqueezeReport plain = std::move(outcomes.front().report);
    const Snapshot plain_state = std::move(outcomes.front().state);
    std::optional<SqueezeReport> balanced;
    std::optional<Snapshot> balanced_state;
    for (std::size_t idx = 1; idx < jobs.size(); ++idx) {
        const std::size_t tidx = *jobs[idx].trial_index;
        BalanceTrial& trial = result.trials[tidx];
        SqueezeReport squeezed = std::move(outcomes[idx].report);
        trial.area = squeeze_area(squeezed);
        trial.squeezed = true;
        if (!balanced || smaller_squeeze(squeezed, *balanced)) {
            balanced = std::move(squeezed);
            balanced_state = std::move(outcomes[idx].state);
            for (std::size_t prev = 0; prev < tidx; ++prev) result.trials[prev].kept = false;
            trial.kept = true;
        }
    }
    result.plain_area = squeeze_area(plain);
    result.balanced_area = balanced ? squeeze_area(*balanced) : result.plain_area;
    result.balanced = balanced && smaller_squeeze(*balanced, plain);
    if (!result.balanced)
        for (BalanceTrial& trial : result.trials) trial.kept = false;
    kernel.restore(result.balanced ? *balanced_state : plain_state);
    result.squeeze = result.balanced ? std::move(*balanced) : std::move(plain);
    for (const BalanceTrial& trial : result.trials) {
        if (trial.kept || (!result.balanced && trial.scope == BalanceScope::anywhere)) result.balance = trial.balance;
        if (trial.scope == BalanceScope::anywhere) result.left_on_top = trial.balance.kept_on_top;
    }
}

void run_rebalance_passes(Kernel& kernel, const SqueezeOptions& settings, StageResult& result) {
    const Nm sink_reach = static_cast<Nm>(constants::sink_reach.value);
    SqueezeOptions rebalance_opts = settings;
    rebalance_opts.diagnose_blockers = false;
    for (bool improved = true; improved;) {
        improved = false;
        std::optional<Placement> tried;
        bool anywhere_exhausted = false;
        for (const BalanceScope scope : {BalanceScope::anywhere, BalanceScope::mirrored}) {
            if (scope == BalanceScope::mirrored && anywhere_exhausted) continue;
            const Snapshot squeezed = kernel.snapshot();
            const BalanceReport again = balance_faces(kernel, settings.pitch, sink_reach, scope);
            if (scope == BalanceScope::anywhere) result.left_on_top = again.kept_on_top;
            if (again.flipped == 0) continue;
            if (tried && *tried == kernel.placement()) {
                kernel.restore(squeezed);
                continue;
            }
            tried = kernel.placement();
            const std::vector<RepairRow> seated_points = require_taps_seated(kernel, settings);
            result.repairs.insert(result.repairs.end(), seated_points.begin(), seated_points.end());
            SqueezeReport next = squeeze_best(kernel, rebalance_opts);
            Rebalance pass{again, squeeze_area(result.squeeze), squeeze_area(next),
                           squeeze_area(next) < squeeze_area(result.squeeze), scope};
            result.rebalances.push_back(pass);
            if (!pass.kept) {
                if (scope == BalanceScope::anywhere && again.risen == 0 && again.exchanged == 0 &&
                    again.top_after > again.rear_after)
                    anywhere_exhausted = true;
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
}

void finalize_lay_problem(Kernel& kernel, const SqueezeOptions& settings, StageResult& result) {
    result.reseat = attract(kernel, settings.pitch, static_cast<Nm>(constants::sink_reach.value));
    result.rear_after = stage_detail::count_rear_parts(kernel.placement());
    std::tie(result.turned, result.turned_gain) = stage_detail::turn_about(kernel, settings.pitch);
    (void)snap_bga_phase(kernel);
    const std::vector<RepairRow> settled = seat_taps(kernel, settings);
    result.repairs.insert(result.repairs.end(), settled.begin(), settled.end());
    stage_detail::follow_taps(kernel, settings, {});
    (void)snap_bga_phase(kernel);
    kernel.verify();
    if (!kernel.violations().empty() || !kernel.outline_holds()) {
        std::string left;
        std::size_t shown = 0;
        for (const Violation& violation : kernel.violations()) {
            if (++shown > stage_detail::straggler_rows) break;
            left += " " + std::string(breach_name(violation.kind)) + ":" + kernel.problem().parts[violation.part].reference;
        }
        throw LayoutError("layout: the squeeze left an illegal placement:" + left +
                          (kernel.outline_holds() ? "" : " outline"));
    }
}

}

LaidProblem lay_problem(const Problem& stated, const Placement& handed, const LayFlags& flags,
                        const SearchChoice& choice) {
    StageResult result;
    result.rear_before = stage_detail::count_rear_parts(handed);
    SqueezeOptions settings = default_squeeze();
    if (stated.board.fixed_outline) settings.pitch = static_cast<Nm>(constants::daughter_search_pitch.value);
    settings.order = choice.order;
    settings.plan_skip = choice.plan_skip;
    settings.workers = choice.workers > 0 ? choice.workers : static_cast<std::size_t>(constants::squeeze_workers.value);
    Placement placement = handed;
    Board seated_board;
    Problem problem = prepare_seated_problem(stated, handed, settings, result, seated_board, placement);
    const Problem dense = without_density(problem);
    Kernel attracted(dense, placement);
    attracted.set_board(seated_board);
    run_entry_repair_and_verify(attracted, problem, settings, flags, result);
    Problem held = build_held_problem(std::move(problem), attracted, result);
    Kernel kernel(held, attracted.placement());
    kernel.set_board(attracted.board());
    open_spacing(kernel, settings, result.spread);
    clear_module_core_crowding(kernel, held, settings, result, bundle(held));
    std::optional<SqueezeSeed> plain_seed;
    run_lay_plan_and_arrange(kernel, settings, flags, result, plain_seed);
    if (snap_bga_phase(kernel)) plain_seed.reset();
    const Snapshot seated = kernel.snapshot();
    std::vector<ParallelJob> jobs = collect_balance_jobs(kernel, settings, flags, seated, result, std::move(plain_seed));
    std::vector<ParallelOutcome> outcomes = execute_balance_jobs(kernel, settings, jobs);
    apply_best_balance_outcome(kernel, jobs, outcomes, result);
    run_rebalance_passes(kernel, settings, result);
    finalize_lay_problem(kernel, settings, result);
    return LaidProblem{std::move(result), std::move(held), kernel.placement(), kernel.board()};
}

}
