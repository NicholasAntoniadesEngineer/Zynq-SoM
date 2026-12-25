#include "layout_sink_internal.hpp"

namespace schgen::layout::sink_detail {
namespace {

std::vector<int> find_orient_target_nets(const Problem& problem, const Kernel& kernel, std::size_t p) {
    const Part& part = problem.parts[p];
    std::vector<int> signal_nets;
    for (const int net : part.pad_nets) {
        if (net == no_net || problem.nets[static_cast<std::size_t>(net)].category != Category::signal) continue;
        if (std::find(signal_nets.begin(), signal_nets.end(), net) == signal_nets.end()) signal_nets.push_back(net);
    }
    std::vector<std::size_t> signal_peers;
    if (signal_nets.size() >= 2) {
        for (const int net : signal_nets)
            for (const Pin& pin : problem.nets[static_cast<std::size_t>(net)].pins) {
                if (pin.part == p || kernel.parked(pin.part) ||
                    problem.parts[pin.part].part_class == PartClass::test_point)
                    continue;
                if (std::find(signal_peers.begin(), signal_peers.end(), pin.part) == signal_peers.end())
                    signal_peers.push_back(pin.part);
            }
    }
    if (signal_nets.size() >= 2 && signal_peers.size() >= 2) return signal_nets;
    if (part.part_class == PartClass::capacitor && part.pad_nets.size() == 2) {
        const int n0 = part.pad_nets[0], n1 = part.pad_nets[1];
        if (n0 != no_net && n1 != no_net && n0 != n1) {
            const Category c0 = problem.nets[static_cast<std::size_t>(n0)].category;
            const Category c1 = problem.nets[static_cast<std::size_t>(n1)].category;
            if ((c0 == Category::plane) != (c1 == Category::plane)) {
                const int bypass_net = c0 != Category::plane ? n0 : n1;
                for (const Pin& pin : problem.nets[static_cast<std::size_t>(bypass_net)].pins)
                    if (pin.part != p && !kernel.parked(pin.part) &&
                        problem.parts[pin.part].part_class != PartClass::test_point)
                        return {bypass_net};
            }
        }
    }
    return {};
}

std::vector<std::pair<int, std::vector<Point>>> collect_net_target_points(const Problem& problem, const Kernel& kernel,
                                                                          std::size_t p,
                                                                          const std::vector<int>& target_nets) {
    std::vector<std::pair<int, std::vector<Point>>> net_targets;
    net_targets.reserve(target_nets.size());
    for (const int net : target_nets) {
        std::vector<Point> pts;
        for (const Pin& pin : problem.nets[static_cast<std::size_t>(net)].pins) {
            if (pin.part == p || kernel.parked(pin.part) ||
                problem.parts[pin.part].part_class == PartClass::test_point)
                continue;
            const Pose& peer_pose = kernel.placement()[pin.part];
            const Variant& peer_var = problem.footprints[problem.parts[pin.part].footprint].on(peer_pose.face);
            if (pin.pad < peer_var.pads.size())
                pts.push_back(placed(peer_var.pads[pin.pad].centre, peer_pose.at, peer_pose.turn));
        }
        if (!pts.empty()) net_targets.emplace_back(net, std::move(pts));
    }
    return net_targets;
}

Nm score_orientation_manhattan(const Variant& var, const Part& part, const Pose& pose,
                               const std::vector<std::pair<int, std::vector<Point>>>& net_targets) {
    Nm total = 0;
    for (std::size_t pad = 0; pad < var.pads.size(); ++pad) {
        const int net = part.pad_nets[pad];
        const std::vector<Point>* targets = nullptr;
        for (const auto& [t_net, pts] : net_targets) {
            if (t_net == net) {
                targets = &pts;
                break;
            }
        }
        if (!targets) continue;
        const Point at = placed(var.pads[pad].centre, pose.at, pose.turn);
        Nm best = std::numeric_limits<Nm>::max();
        for (const Point& tp : *targets) {
            const Nm dx = at.x > tp.x ? at.x - tp.x : tp.x - at.x;
            const Nm dy = at.y > tp.y ? at.y - tp.y : tp.y - at.y;
            best = std::min(best, dx + dy);
        }
        if (best != std::numeric_limits<Nm>::max()) total += best;
    }
    return total;
}

bool preserves_soft_rule_bounds(const Problem& problem, const Kernel& kernel, std::size_t p,
                                const std::vector<const PadGap*>& part_soft_rules,
                                const std::vector<Nm>& base_soft_sq, const Pose& cand) {
    for (std::size_t idx = 0; idx < part_soft_rules.size(); ++idx) {
        const PadGap& rule = *part_soft_rules[idx];
        const Pose& ap = rule.anchor == p ? cand : kernel.placement()[rule.anchor];
        const Pose& mp = rule.member == p ? cand : kernel.placement()[rule.member];
        const Nm cand_sq = squared_pad_gap(problem, rule, ap, mp);
        const Nm lim_sq = squared(rule.limit);
        if (rule.sense == Sense::at_most) {
            if (cand_sq > lim_sq && cand_sq > base_soft_sq[idx]) return false;
        } else {
            if (cand_sq < lim_sq && cand_sq < base_soft_sq[idx]) return false;
        }
    }
    return true;
}

std::optional<std::size_t> resolve_part_owner(const Problem& problem, std::size_t p,
                                              const std::vector<const PadGap*>& part_soft_rules) {
    if (p < problem.ownership.size() && problem.ownership[p].owner) return *problem.ownership[p].owner;
    const PadGap* best_rule = nullptr;
    for (const PadGap* rule : part_soft_rules)
        if (rule->member == p && rule->sense == Sense::at_most && !rule->path &&
            (!best_rule || rule->limit < best_rule->limit))
            best_rule = rule;
    if (best_rule) return best_rule->anchor;
    return std::nullopt;
}

struct OrientBaseline {
    std::optional<std::size_t> owner_opt;
    std::vector<SwCorridor> sw_c;
    std::vector<SwCorridor> diff_c;
    Face owner_face = Face::top;
    std::size_t sw = 0, diff = 0, under = 0, emi = 0, active = 0, loop_cross = 0, shield = 0;
    bool crowds = false;
};

OrientBaseline build_orient_baseline(const Problem& problem, const Kernel& kernel, std::size_t p, const Pose& base,
                                     const std::vector<const PadGap*>& part_soft_rules,
                                     const std::vector<std::pair<std::size_t, std::size_t>>& all_diff_pairs) {
    OrientBaseline b;
    b.owner_opt = resolve_part_owner(problem, p, part_soft_rules);
    if (b.owner_opt && !kernel.parked(*b.owner_opt)) {
        const Pose& anchor_pose = kernel.placement()[*b.owner_opt];
        b.owner_face = anchor_pose.face;
        b.sw_c = sw_node_corridors(kernel, *b.owner_opt, anchor_pose, p);
        b.diff_c = diff_pair_corridors(kernel, *b.owner_opt, anchor_pose, p, all_diff_pairs);
        b.sw = blocked_sw_corridors(problem, p, base, b.owner_face, b.sw_c);
        b.diff = blocked_sw_corridors(problem, p, base, b.owner_face, b.diff_c);
    }
    b.crowds = base.face == Face::bottom && kernel.crowds_escape(p, base);
    b.under = under_field_sources(kernel, p, base);
    b.emi = same_face_emi_hits(kernel, p, base);
    b.active = opposite_active_hits(kernel, p, base);
    b.loop_cross = local_loop_crosses(kernel, p, base);
    b.shield = connector_shield_sightline_hits(kernel, p, base);
    return b;
}

void try_refine_part_orientation(const Problem& problem, Kernel& kernel, std::size_t p,
                                 const std::vector<std::pair<std::size_t, std::size_t>>& all_diff_pairs) {
    const Part& part = problem.parts[p];
    const Pose base = kernel.placement()[p];
    const Variant& var = problem.footprints[part.footprint].on(base.face);
    if (var.pads.size() != part.pad_nets.size()) return;
    const std::vector<int> target_nets = find_orient_target_nets(problem, kernel, p);
    if (target_nets.empty()) return;
    const auto net_targets = collect_net_target_points(problem, kernel, p, target_nets);
    if (net_targets.empty()) return;
    std::vector<const PadGap*> part_soft_rules;
    for (const PadGap& rule : problem.constraints.soft_gaps)
        if ((rule.anchor == p || rule.member == p) && !kernel.parked(rule.anchor) && !kernel.parked(rule.member))
            part_soft_rules.push_back(&rule);
    std::vector<Nm> base_soft_sq;
    base_soft_sq.reserve(part_soft_rules.size());
    for (const PadGap* rule : part_soft_rules)
        base_soft_sq.push_back(
            squared_pad_gap(problem, *rule, kernel.placement()[rule->anchor], kernel.placement()[rule->member]));
    const OrientBaseline b = build_orient_baseline(problem, kernel, p, base, part_soft_rules, all_diff_pairs);
    Nm best_score = score_orientation_manhattan(var, part, base, net_targets);
    for (const Turn turn : {Turn::none, Turn::quarter, Turn::half, Turn::three_quarter}) {
        if (turn == base.turn) continue;
        const Pose cand{base.at, turn, base.face};
        if (cand.face == Face::bottom && !b.crowds && kernel.crowds_escape(p, cand)) continue;
        if (!preserves_soft_rule_bounds(problem, kernel, p, part_soft_rules, base_soft_sq, cand)) continue;
        const Nm cand_score = score_orientation_manhattan(var, part, cand, net_targets);
        if (cand_score >= best_score) continue;
        if (b.owner_opt && !kernel.parked(*b.owner_opt) &&
            (blocked_sw_corridors(problem, p, cand, b.owner_face, b.sw_c) > b.sw ||
             blocked_sw_corridors(problem, p, cand, b.owner_face, b.diff_c) > b.diff))
            continue;
        if (under_field_sources(kernel, p, cand) > b.under || same_face_emi_hits(kernel, p, cand) > b.emi ||
            opposite_active_hits(kernel, p, cand) > b.active ||
            local_loop_crosses(kernel, p, cand) > b.loop_cross ||
            connector_shield_sightline_hits(kernel, p, cand) > b.shield)
            continue;
        if (kernel.move(p, cand)) best_score = cand_score;
    }
}

}

void orient_inline_and_bypass_parts(const Problem& problem, Kernel& kernel) {
    const std::size_t max_pads = static_cast<std::size_t>(inline_orient_max_pads.value);
    const std::vector<std::pair<std::size_t, std::size_t>> all_diff_pairs = diff_pair_nets(problem);
    for (std::size_t p = 0; p < problem.parts.size(); ++p) {
        const Part& part = problem.parts[p];
        if (part.fixed || part.edge || part.corner || kernel.parked(p)) continue;
        if (part.pad_nets.size() < 2 || part.pad_nets.size() > max_pads) continue;
        try_refine_part_orientation(problem, kernel, p, all_diff_pairs);
    }
}

}
