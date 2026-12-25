#include "layout_sink_internal.hpp"

namespace schgen::layout::sink_detail {
namespace {

std::array<std::vector<Box>, 2> build_source_boxes(const Kernel& kernel,
                                                   const std::vector<std::size_t>& field_source_parts,
                                                   std::size_t self) {
    const Problem& problem = kernel.problem();
    std::array<std::vector<Box>, 2> boxes;
    for (const std::size_t src : field_source_parts) {
        if (src == self || kernel.parked(src)) continue;
        const Pose& sp = kernel.placement()[src];
        boxes[sp.face == Face::top ? 0 : 1].push_back(gate_at(problem, src, sp));
    }
    return boxes;
}

std::size_t count_corridors_box(const Box& gate, Face pose_face, Face owner_face,
                                const std::vector<SwCorridor>& corridors) {
    if (pose_face != owner_face || corridors.empty()) return 0;
    std::size_t blocked = 0;
    for (const SwCorridor& corridor : corridors)
        if (segment_hits_box(corridor.from, corridor.to, grown(gate, corridor.half_width))) ++blocked;
    return blocked;
}

std::size_t count_lanes_box(const Box& gate, Face pose_face, Face owner_face, const std::vector<Box>& lanes) {
    if (pose_face != owner_face || lanes.empty()) return 0;
    std::size_t blocked = 0;
    for (const Box& lane : lanes)
        if (overlaps(gate, lane)) ++blocked;
    return blocked;
}

std::size_t count_under_boxes(bool enabled, const std::array<std::vector<Box>, 2>& source_boxes, const Box& gate,
                              Face face) {
    if (!enabled) return 0;
    std::size_t hits = 0;
    for (const Box& sb : source_boxes[face == Face::top ? 1 : 0])
        if (overlaps(gate, sb)) ++hits;
    return hits;
}

std::size_t count_emi_boxes(bool enabled, const std::array<std::vector<Box>, 2>& source_boxes, const Box& gate,
                            Face face, Nm emi_reach) {
    if (!enabled) return 0;
    std::size_t hits = 0;
    for (const Box& sb : source_boxes[face == Face::top ? 0 : 1])
        if (!gap_at_least(gate, sb, emi_reach)) ++hits;
    return hits;
}

std::vector<std::pair<std::pair<std::size_t, std::size_t>, std::vector<Point>>> collect_diff_targets(
    const Kernel& kernel, std::size_t part, const std::vector<std::pair<std::size_t, std::size_t>>& all_diff_pairs) {
    const Problem& problem = kernel.problem();
    const auto& pnets = problem.parts[part].pad_nets;
    std::vector<std::pair<std::pair<std::size_t, std::size_t>, std::vector<Point>>> diff_targets;
    for (const auto& [net_p, net_n] : all_diff_pairs) {
        if (std::find(pnets.begin(), pnets.end(), static_cast<int>(net_p)) == pnets.end() ||
            std::find(pnets.begin(), pnets.end(), static_cast<int>(net_n)) == pnets.end())
            continue;
        std::vector<std::size_t> peers;
        for (const Pin& pin : problem.nets[net_p].pins) {
            const std::size_t peer = pin.part;
            if (peer == part || kernel.parked(peer) || problem.parts[peer].part_class == PartClass::test_point)
                continue;
            if (std::find(peers.begin(), peers.end(), peer) != peers.end()) continue;
            const auto& rnets = problem.parts[peer].pad_nets;
            if (std::find(rnets.begin(), rnets.end(), static_cast<int>(net_n)) != rnets.end()) peers.push_back(peer);
        }
        std::vector<Point> peer_centres;
        for (const std::size_t peer : peers) {
            const auto span = net_pair_copper_span(problem, peer, kernel.placement()[peer], net_p, net_n);
            if (span) peer_centres.push_back({(span->x0 + span->x1) / 2, (span->y0 + span->y1) / 2});
        }
        if (!peer_centres.empty()) diff_targets.emplace_back(std::make_pair(net_p, net_n), std::move(peer_centres));
    }
    return diff_targets;
}

double diff_span_of_pose(const RuleSeatContext& ctx, const Pose& pose) {
    if (!ctx.center_diff) return 0.0;
    double total = 0.0;
    for (const auto& [pair, centres] : ctx.diff_targets) {
        const auto span = net_pair_copper_span(ctx.problem, ctx.part, pose, pair.first, pair.second);
        if (!span) continue;
        const Point c{(span->x0 + span->x1) / 2, (span->y0 + span->y1) / 2};
        for (const Point& target_c : centres)
            total += std::hypot(static_cast<double>(c.x - target_c.x), static_cast<double>(c.y - target_c.y));
    }
    return total;
}

bool all_faced_fast(const RuleSeatContext& ctx, const Box& gate, Face face) {
    if (ctx.rule.same_face && face != ctx.anchor.face &&
        (!ctx.rule.or_under || !box_in_under_region(gate, ctx.owner_region, ctx.under_margin)))
        return false;
    for (std::size_t si = 0; si < ctx.sibs.size(); ++si) {
        if (ctx.sibs[si]->same_face && face != ctx.sib_faces[si] &&
            (!ctx.sibs[si]->or_under || !box_in_under_region(gate, ctx.sib_regions[si], ctx.under_margin)))
            return false;
    }
    return true;
}

GapScore measure_fast_score(const RuleSeatContext& ctx, const PartLocal& loc, Point at) {
    const Nm first_sq = fast_squared_gap(ctx.anchor_boxes, loc.rule_boxes, at);
    Nm worst = first_sq, total = first_sq;
    double sum_euclid = first_sq == std::numeric_limits<Nm>::max() ? std::numeric_limits<double>::infinity()
                                                                   : std::sqrt(static_cast<double>(first_sq));
    bool ok = first_sq <= ctx.rule_limit_sq;
    for (std::size_t si = 0; si < ctx.sibs.size(); ++si) {
        const Nm sib_gap = fast_squared_gap(ctx.sib_anchor_boxes[si], loc.sib_boxes[si], at);
        worst = std::max(worst, sib_gap);
        total += sib_gap;
        sum_euclid += sib_gap == std::numeric_limits<Nm>::max() ? std::numeric_limits<double>::infinity()
                                                                : std::sqrt(static_cast<double>(sib_gap));
        ok = ok && sib_gap <= ctx.sib_limit_sq[si];
    }
    return {worst, total, sum_euclid, ok};
}

Nm seat_tier_of(const Seat& seat) {
    const double eff = std::sqrt(static_cast<double>(seat.gap)) +
                       static_cast<double>(seat.blocked_lanes) * constants::escape_lane_penalty.value +
                       static_cast<double>(seat.blocked_diff) * constants::diff_corridor_penalty.value +
                       static_cast<double>(seat.blocked_sw + seat.under_field + seat.loop_cross) *
                           constants::sw_corridor_penalty.value +
                       static_cast<double>(seat.same_face_emi) * constants::inductor_same_face_emi_penalty.value +
                       static_cast<double>(seat.opposite_active) * constants::opposite_active_penalty.value +
                       static_cast<double>(seat.blocked_shield) * constants::connector_shield_penalty.value;
    return static_cast<Nm>(eff / constants::loop_gap_tolerance.value);
}

auto seat_loop_key(const RuleSeatContext& ctx, const Seat& seat) {
    return std::make_tuple(seat.within ? 0 : 1, seat.pose.face == ctx.anchor.face ? 0 : 1, seat.under_field,
                           seat.same_face_emi, seat.opposite_active, seat.blocked_shield, seat.blocked_diff,
                           seat.blocked_sw, seat.loop_cross, seat.diff_span, seat.sum_euclid, seat.gap);
}

Nm compute_return_gap(const RuleSeatContext& ctx, const PartLocal& loc, Point at) {
    if (!ctx.ret_pad || ctx.ret_targets.empty()) return 0;
    const Box rbox = shifted(loc.ret_box, at);
    Nm best_ret = std::numeric_limits<Nm>::max();
    for (const Box& target_box : ctx.ret_targets) best_ret = std::min(best_ret, squared_gap(rbox, target_box));
    return best_ret != std::numeric_limits<Nm>::max() ? static_cast<Nm>(std::sqrt(static_cast<double>(best_ret))) : 0;
}

void populate_context_refs(RuleSeatContext& ctx, const std::vector<char>& settled,
                           const std::function<bool(std::size_t, std::size_t)>& sib_anchor_met,
                           const std::vector<std::pair<std::size_t, std::size_t>>& all_diff_pairs,
                           const std::vector<DiffPassiveCouple>& diff_couples,
                           const std::vector<std::size_t>& field_source_parts, bool with_diff_targets) {
    const Part& part_item = ctx.problem.parts[ctx.part];
    ctx.diff_corridors = diff_pair_corridors(ctx.kernel, ctx.owner, ctx.anchor, ctx.part, all_diff_pairs);
    ctx.sw_corridors = sw_node_corridors(ctx.kernel, ctx.owner, ctx.anchor, ctx.part);
    ctx.source_boxes = build_source_boxes(ctx.kernel, field_source_parts, ctx.part);
    ctx.check_under = !part_item.field_source && !part_item.field_sensitive && !field_source_parts.empty();
    ctx.check_emi = part_item.field_sensitive && !part_item.field_source && !field_source_parts.empty();
    ctx.check_loop_cross = is_local_ic_loop_part(ctx.problem, ctx.part);
    if (ctx.check_loop_cross) ctx.loop_ref = local_loop_ref(ctx.kernel, ctx.part);
    ctx.diff_cross_ref = diff_passive_cross_ref(ctx.kernel, ctx.part, diff_couples);
    ctx.shield_ref = connector_shield_ref(ctx.problem, ctx.owner, ctx.anchor, ctx.part);
    ctx.active_boxes = opposite_active_boxes(ctx.kernel, ctx.part);
    if (with_diff_targets && ctx.rule.first && !all_diff_pairs.empty()) {
        ctx.diff_targets = collect_diff_targets(ctx.kernel, ctx.part, all_diff_pairs);
        ctx.center_diff = !ctx.diff_targets.empty();
    }
    ctx.anchor_boxes = named_boxes(ctx.problem, ctx.owner, ctx.anchor, ctx.rule.anchor_names);
    ctx.sib_anchor_boxes.reserve(ctx.sibs.size());
    ctx.sib_regions.reserve(ctx.sibs.size());
    ctx.sib_faces.reserve(ctx.sibs.size());
    ctx.sib_limit_sq.reserve(ctx.sibs.size());
    std::vector<Box> pins = ctx.anchor_boxes;
    for (const PadGap* sib : ctx.sibs) {
        const Pose& sp = ctx.kernel.placement()[sib->anchor];
        ctx.sib_faces.push_back(sp.face);
        ctx.sib_regions.push_back(under_region_box(ctx.problem, ctx.kernel.board(), sib->anchor, sp));
        ctx.sib_limit_sq.push_back(squared(sib->limit));
        std::vector<Box> extra = named_boxes(ctx.problem, sib->anchor, sp, sib->anchor_names);
        if (settled[sib->anchor] || sib_anchor_met(sib->anchor, ctx.owner))
            pins.insert(pins.end(), extra.begin(), extra.end());
        ctx.sib_anchor_boxes.push_back(std::move(extra));
    }
    const auto target = pin_target_centre(pins);
    if (!target) return;
    ctx.valid = true;
    ctx.target = *target;
    ctx.owner_region = under_region_box(ctx.problem, ctx.kernel.board(), ctx.owner, ctx.anchor);
    if (ctx.with_courts && ctx.owner != ctx.part && !ctx.kernel.parked(ctx.owner))
        ctx.anchor_courts = placed_court_boxes(ctx.problem, ctx.owner, ctx.anchor);
    ctx.ret_pad = plane_return_pad(ctx.problem, ctx.part);
    if (ctx.ret_pad) ctx.ret_targets = return_targets_for(ctx.kernel, ctx.owner, ctx.anchor, ctx.ret_pad->second);
    ctx.sig_lanes = owner_signal_lanes(ctx.problem, ctx.owner, ctx.anchor, ctx.part);
    ctx.locals = build_part_locals(ctx.problem, part_item, ctx.rule, ctx.sibs, ctx.ret_pad, ctx.with_courts);
}

void populate_context_start(RuleSeatContext& ctx) {
    const Box from_gate = gate_at(ctx.problem, ctx.part, ctx.from);
    ctx.start_blocked_diff = count_corridors_box(from_gate, ctx.from.face, ctx.anchor.face, ctx.diff_corridors);
    ctx.start_blocked_sw = count_corridors_box(from_gate, ctx.from.face, ctx.anchor.face, ctx.sw_corridors);
    ctx.start_under_field = count_under_boxes(ctx.check_under, ctx.source_boxes, from_gate, ctx.from.face);
    ctx.start_same_face_emi =
        count_emi_boxes(ctx.check_emi, ctx.source_boxes, from_gate, ctx.from.face, ctx.emi_reach);
    ctx.start_loop_cross = (ctx.check_loop_cross ? local_loop_crosses_at(ctx.problem, ctx.loop_ref, ctx.part, ctx.from) : 0) +
                           diff_passive_crosses(ctx.problem, ctx.diff_cross_ref, ctx.part, ctx.from);
    ctx.start_opposite_active = count_opposite_active(ctx.active_boxes, from_gate, ctx.from.face);
    ctx.start_blocked_shield = connector_shield_hits(ctx.problem, ctx.shield_ref, ctx.part, ctx.from);
    ctx.start_soft_hits = ctx.start_blocked_diff + ctx.start_blocked_sw + ctx.start_under_field +
                          ctx.start_same_face_emi + ctx.start_loop_cross + ctx.start_opposite_active +
                          ctx.start_blocked_shield;
    ctx.start_diff_span = diff_span_of_pose(ctx, ctx.from);
    ctx.same_face_start = ctx.from.face == ctx.anchor.face;
    if (!ctx.valid) return;
    const PartLocal& from_loc = ctx.locals[ctx.from.face == Face::top ? 0 : 1][static_cast<std::size_t>(ctx.from.turn)];
    ctx.start = measure_fast_score(ctx, from_loc, ctx.from.at);
    ctx.from_faced = all_faced_fast(ctx, from_gate, ctx.from.face);
    Seat start_seat{ctx.from, ctx.start.worst, 0, 0, ctx.start_blocked_diff, ctx.start_blocked_sw, ctx.start.total,
                    ctx.start.sum_euclid, ctx.start.ok, ctx.start_under_field, ctx.start_diff_span,
                    ctx.start_same_face_emi, ctx.start_loop_cross, 0, ctx.start_opposite_active,
                    ctx.start_blocked_shield};
    ctx.start_loop_key = seat_loop_key(ctx, start_seat);
}

void evaluate_candidate_seat(const RuleSeatContext& ctx, const Pose& pose, bool sibs_only_within,
                             std::vector<Seat>& seats) {
    const Part& part_item = ctx.problem.parts[ctx.part];
    const PartLocal& loc = ctx.locals[pose.face == Face::top ? 0 : 1][static_cast<std::size_t>(pose.turn)];
    const Box gate = shifted(loc.gate, pose.at);
    if (!seat_inside_board_limits(ctx.problem, part_item, loc, pose.at, ctx.outline, ctx.pad_limit, ctx.gate_limit))
        return;
    if (ctx.with_courts && pose.face == ctx.anchor.face &&
        overlaps_court_boxes(ctx.anchor_courts, loc.court_boxes, pose.at))
        return;
    if (!all_faced_fast(ctx, gate, pose.face)) return;
    const GapScore score = measure_fast_score(ctx, loc, pose.at);
    if (sibs_only_within && !score.ok) return;
    const std::size_t blocked_diff = count_corridors_box(gate, pose.face, ctx.anchor.face, ctx.diff_corridors);
    const std::size_t blocked_sw = count_corridors_box(gate, pose.face, ctx.anchor.face, ctx.sw_corridors);
    const std::size_t under_field = count_under_boxes(ctx.check_under, ctx.source_boxes, gate, pose.face);
    const std::size_t same_face_emi =
        count_emi_boxes(ctx.check_emi, ctx.source_boxes, gate, pose.face, ctx.emi_reach);
    const std::size_t loop_cross =
        (ctx.check_loop_cross ? local_loop_crosses_at(ctx.problem, ctx.loop_ref, ctx.part, pose) : 0) +
        diff_passive_crosses(ctx.problem, ctx.diff_cross_ref, ctx.part, pose);
    const std::size_t opposite_active = count_opposite_active(ctx.active_boxes, gate, pose.face);
    const std::size_t blocked_shield = connector_shield_hits(ctx.problem, ctx.shield_ref, ctx.part, pose);
    const double cand_diff_span = sibs_only_within ? 0.0 : diff_span_of_pose(ctx, pose);
    if (!sibs_only_within && !ctx.sibs.empty()) {
        Seat cand{pose, score.worst, 0, 0, blocked_diff, blocked_sw, score.total, score.sum_euclid, score.ok,
                  under_field, cand_diff_span, same_face_emi, loop_cross, 0, opposite_active, blocked_shield};
        if (!ctx.from_faced || !ctx.same_face_start || seat_loop_key(ctx, cand) < ctx.start_loop_key)
            seats.push_back(cand);
        return;
    }
    const std::size_t cand_soft_hits =
        blocked_diff + blocked_sw + under_field + same_face_emi + loop_cross + opposite_active + blocked_shield;
    if (!sibs_only_within) {
        const bool improves_corridor =
            score.ok && (cand_soft_hits < ctx.start_soft_hits || blocked_shield < ctx.start_blocked_shield);
        const bool improves_diff_span = ctx.center_diff && score.ok && cand_soft_hits <= ctx.start_soft_hits &&
                                        cand_diff_span + ctx.diff_eps < ctx.start_diff_span;
        const bool improves_gap =
            !ctx.all_met_start &&
            (score.worst < ctx.start.worst || (score.worst == ctx.start.worst && score.total < ctx.start.total) ||
             !ctx.from_faced);
        if (!improves_gap && !improves_corridor && !improves_diff_span) return;
    }
    const Nm ret = score.ok ? compute_return_gap(ctx, loc, pose.at) : 0;
    const std::size_t blocked = score.ok ? count_lanes_box(gate, pose.face, ctx.anchor.face, ctx.sig_lanes) : 0;
    Seat cand{pose, score.worst, ret, blocked, blocked_diff, blocked_sw, score.total, score.sum_euclid, score.ok,
              under_field, cand_diff_span, same_face_emi, loop_cross, 0, opposite_active, blocked_shield};
    if (score.ok) cand.tier = seat_tier_of(cand);
    seats.push_back(cand);
}

void sort_rule_seats(const RuleSeatContext& ctx, bool use_profile_face_tiebreak, std::vector<Seat>& seats) {
    const Part& part_item = ctx.problem.parts[ctx.part];
    const bool low_profile = part_item.height.value_or(0) <= to_nm(constants::low_profile_height.value);
    const bool prefer_bottom = low_profile && ctx.problem.parts[ctx.rule.anchor].module;
    if (!ctx.sibs.empty()) {
        std::stable_sort(seats.begin(), seats.end(),
                         [&](const Seat& a, const Seat& b) { return seat_loop_key(ctx, a) < seat_loop_key(ctx, b); });
        return;
    }
    if (ctx.center_diff) {
        std::stable_sort(seats.begin(), seats.end(), [&](const Seat& a, const Seat& b) {
            if (a.within != b.within) return a.within;
            if (a.under_field != b.under_field) return a.under_field < b.under_field;
            if (a.same_face_emi != b.same_face_emi) return a.same_face_emi < b.same_face_emi;
            if (a.blocked_shield != b.blocked_shield) return a.blocked_shield < b.blocked_shield;
            if (a.blocked_diff != b.blocked_diff) return a.blocked_diff < b.blocked_diff;
            if (a.blocked_sw != b.blocked_sw) return a.blocked_sw < b.blocked_sw;
            if (a.within && std::fabs(a.diff_span - b.diff_span) > ctx.diff_eps) return a.diff_span < b.diff_span;
            if (a.gap != b.gap) return a.gap < b.gap;
            return a.sum_gap < b.sum_gap;
        });
        return;
    }
    std::stable_sort(seats.begin(), seats.end(), [&](const Seat& a, const Seat& b) {
        if (a.within != b.within) return a.within;
        if (a.within) {
            if (a.under_field != b.under_field) return a.under_field < b.under_field;
            if (a.same_face_emi != b.same_face_emi) return a.same_face_emi < b.same_face_emi;
            if (use_profile_face_tiebreak && prefer_bottom && a.pose.face != b.pose.face)
                return a.pose.face == Face::bottom;
            if (a.tier != b.tier) return a.tier < b.tier;
            if (use_profile_face_tiebreak && low_profile && !prefer_bottom && a.pose.face != b.pose.face)
                return a.pose.face == ctx.anchor.face;
            if (a.return_gap != b.return_gap) return a.return_gap < b.return_gap;
        }
        if (a.gap != b.gap) return a.gap < b.gap;
        return a.sum_gap < b.sum_gap;
    });
}

}

RuleSeatContext make_rule_seat_context(
    const Kernel& kernel, const PadGap& rule, std::size_t owner, const Pose& from,
    const std::vector<const PadGap*>& sibs, const std::vector<char>& settled,
    const std::function<bool(std::size_t, std::size_t)>& sib_anchor_met,
    const std::vector<std::pair<std::size_t, std::size_t>>& all_diff_pairs,
    const std::vector<DiffPassiveCouple>& diff_couples, const std::vector<std::size_t>& field_source_parts,
    bool with_courts, bool with_diff_targets, bool all_met_start, bool flips) {
    const Problem& problem = kernel.problem();
    const Box outline = kernel.board().outline();
    RuleSeatContext ctx{kernel, problem, rule};
    ctx.with_courts = with_courts;
    ctx.flips = flips;
    ctx.part = rule.member;
    ctx.owner = owner;
    ctx.anchor = kernel.placement()[owner];
    ctx.from = from;
    ctx.sibs = sibs;
    ctx.rule_limit_sq = squared(rule.limit);
    ctx.diff_eps = static_cast<double>(to_nm(rules::constants::judging_resolution.value));
    ctx.outline = outline;
    ctx.pad_limit = grown(outline, -problem.rules.edge_clearance);
    ctx.gate_limit = grown(outline, -problem.rules.edge_setback);
    ctx.under_margin = under_face_margin(problem);
    ctx.emi_reach = static_cast<Nm>(constants::inductor_same_face_emi_reach.value);
    ctx.all_met_start = all_met_start;
    populate_context_refs(ctx, settled, sib_anchor_met, all_diff_pairs, diff_couples, field_source_parts,
                          with_diff_targets);
    populate_context_start(ctx);
    return ctx;
}

std::vector<Seat> build_rule_seats(const RuleSeatContext& ctx, const std::vector<Point>& offsets,
                                   bool include_in_place, bool sibs_only_within, bool use_profile_face_tiebreak) {
    std::vector<Seat> seats;
    if (include_in_place && !ctx.sibs.empty() && ctx.same_face_start) {
        for (int turn = 0; turn < turn_count; ++turn) {
            const Pose pose{ctx.from.at, static_cast<Turn>(turn), ctx.anchor.face};
            if (pose != ctx.from) evaluate_candidate_seat(ctx, pose, sibs_only_within, seats);
        }
    }
    const bool pin_same_face = ctx.rule.same_face && !ctx.rule.or_under;
    for (const Point by : offsets)
        for (const Face face : {Face::bottom, Face::top}) {
            if (face != ctx.from.face && !ctx.flips) continue;
            if (pin_same_face && face != ctx.anchor.face) continue;
            for (int turn = 0; turn < turn_count; ++turn)
                evaluate_candidate_seat(ctx, Pose{shifted(ctx.target, by), static_cast<Turn>(turn), face},
                                        sibs_only_within, seats);
        }
    sort_rule_seats(ctx, use_profile_face_tiebreak, seats);
    return seats;
}

}
