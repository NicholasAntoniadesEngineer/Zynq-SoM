#include "layout_sink_internal.hpp"

namespace schgen::layout {
namespace {

std::vector<Box> owner_return_boxes(const Problem& problem, std::size_t owner, const Pose& anchor, int plane_net) {
    std::vector<Box> targets;
    const Part& owner_part = problem.parts[owner];
    const Variant& variant = problem.footprints[owner_part.footprint].on(anchor.face);
    for (std::size_t pad = 0; pad < variant.pads.size(); ++pad)
        if (owner_part.pad_nets[pad] == plane_net)
            targets.push_back(placed(variant.pads[pad].box, anchor.at, anchor.turn));
    if (!owner_part.via_sites.empty() &&
        (problem.rules.via_net == plane_net || problem.rules.via_net == no_net)) {
        const auto mirrors = mirrors_across_x(problem.footprints[owner_part.footprint]);
        if (anchor.face == owner_part.via_face || mirrors.has_value()) {
            const bool flipped = anchor.face != owner_part.via_face;
            const bool across_x = flipped && *mirrors;
            for (const Point& site : owner_part.via_sites) {
                const Point local = !flipped ? site : across_x ? Point{-site.x, site.y} : Point{site.x, -site.y};
                const Point at = placed(local, anchor.at, anchor.turn);
                targets.push_back({at.x, at.y, at.x, at.y});
            }
        }
    }
    return targets;
}

std::optional<Box> diff_owner_copper_span(const Problem& problem, std::size_t owner, const Pose& anchor,
                                          std::size_t net_p, std::size_t net_n) {
    const Part& owner_part = problem.parts[owner];
    const Variant& variant = problem.footprints[owner_part.footprint].on(anchor.face);
    std::optional<Box> span;
    bool has_p = false, has_n = false;
    for (std::size_t pad = 0; pad < variant.pads.size(); ++pad) {
        const int net = owner_part.pad_nets[pad];
        if (net != static_cast<int>(net_p) && net != static_cast<int>(net_n)) continue;
        if (net == static_cast<int>(net_p)) has_p = true;
        if (net == static_cast<int>(net_n)) has_n = true;
        const Box box = placed(variant.pads[pad].copper(), anchor.at, anchor.turn);
        span = span ? united(*span, box) : box;
    }
    return (span && has_p && has_n) ? span : std::nullopt;
}

std::vector<std::size_t> diff_pair_partners(const Problem& problem, std::size_t owner, std::size_t part,
                                            std::size_t net_p, std::size_t net_n) {
    std::vector<std::size_t> partners;
    for (const Pin& pin : problem.nets[net_p].pins) {
        const std::size_t peer = pin.part;
        if (peer == owner || peer == part || problem.parts[peer].part_class == PartClass::test_point) continue;
        if (std::find(partners.begin(), partners.end(), peer) != partners.end()) continue;
        const auto& pnets = problem.parts[peer].pad_nets;
        if (std::find(pnets.begin(), pnets.end(), static_cast<int>(net_n)) != pnets.end()) partners.push_back(peer);
    }
    return partners;
}

void add_diff_stub_corridor(const Part& owner_part, const Pose& anchor, const Box& body, const Box& span,
                            Point owner_centre, Nm depth, Nm margin, std::vector<SwCorridor>& corridors) {
    Point dir{0, 0};
    if (owner_part.edge) {
        const Point out = turned(owner_part.edge->mouth_on(anchor.face), anchor.turn);
        dir = {-out.x, -out.y};
    } else {
        const Nm dx = (span.x0 + span.x1) - (body.x0 + body.x1);
        const Nm dy = (span.y0 + span.y1) - (body.y0 + body.y1);
        const Nm abs_dx = dx < 0 ? -dx : dx, abs_dy = dy < 0 ? -dy : dy;
        if (abs_dx == 0 && abs_dy == 0) return;
        dir = abs_dx >= abs_dy ? Point{dx > 0 ? 1 : -1, 0} : Point{0, dy > 0 ? 1 : -1};
    }
    if (dir.x != 0) {
        const Point tip{dir.x > 0 ? span.x1 + depth : span.x0 - depth, owner_centre.y};
        corridors.push_back({owner_centre, tip, span.height() / 2 + margin});
    } else if (dir.y != 0) {
        const Point tip{owner_centre.x, dir.y > 0 ? span.y1 + depth : span.y0 - depth};
        corridors.push_back({owner_centre, tip, span.width() / 2 + margin});
    }
}

void add_diff_corridors_for_pair(const Kernel& kernel, std::size_t owner, const Pose& anchor, std::size_t part,
                                 const Box& body, std::size_t net_p, std::size_t net_n, Nm depth, Nm margin,
                                 std::vector<SwCorridor>& corridors) {
    const Problem& problem = kernel.problem();
    const auto span = diff_owner_copper_span(problem, owner, anchor, net_p, net_n);
    if (!span) return;
    const Point owner_centre{(span->x0 + span->x1) / 2, (span->y0 + span->y1) / 2};
    const std::vector<std::size_t> partners = diff_pair_partners(problem, owner, part, net_p, net_n);
    bool need_stub = partners.empty();
    for (const std::size_t peer : partners) {
        if (kernel.parked(peer)) {
            need_stub = true;
            continue;
        }
        const Pose peer_pose = kernel.placement()[peer];
        const auto peer_span = sink_detail::net_pair_copper_span(problem, peer, peer_pose, net_p, net_n);
        if (!peer_span) continue;
        const Point peer_centre{(peer_span->x0 + peer_span->x1) / 2, (peer_span->y0 + peer_span->y1) / 2};
        const Nm dx = peer_centre.x - owner_centre.x, dy = peer_centre.y - owner_centre.y;
        const Nm abs_dx = dx < 0 ? -dx : dx, abs_dy = dy < 0 ? -dy : dy;
        const Nm half_width = (abs_dx >= abs_dy ? span->height() : span->width()) / 2 + margin;
        if (peer_pose.face == anchor.face) {
            corridors.push_back({owner_centre, peer_centre, half_width});
        } else {
            const double dist = std::hypot(static_cast<double>(dx), static_cast<double>(dy));
            if (dist > 0.0) {
                const double step = std::min(dist, static_cast<double>(depth));
                const Point tip{owner_centre.x + static_cast<Nm>(std::llround(static_cast<double>(dx) * step / dist)),
                                owner_centre.y + static_cast<Nm>(std::llround(static_cast<double>(dy) * step / dist))};
                corridors.push_back({owner_centre, tip, half_width});
            }
        }
    }
    if (need_stub) add_diff_stub_corridor(problem.parts[owner], anchor, body, *span, owner_centre, depth, margin, corridors);
}

std::optional<Box> single_net_copper_span(const Problem& problem, std::size_t part, const Pose& pose, int net_id) {
    const Part& item = problem.parts[part];
    const Variant& var = problem.footprints[item.footprint].on(pose.face);
    std::optional<Box> span;
    for (std::size_t pad = 0; pad < var.pads.size(); ++pad) {
        if (item.pad_nets[pad] != net_id) continue;
        const Box box = placed(var.pads[pad].copper(), pose.at, pose.turn);
        span = span ? united(*span, box) : box;
    }
    return span;
}

void add_sw_corridors_for_net(const Kernel& kernel, std::size_t owner, const Pose& anchor, const Box& owner_body,
                              int net_id, Nm margin, Nm depth, std::size_t max_parts,
                              std::vector<SwCorridor>& corridors) {
    const Problem& problem = kernel.problem();
    const Net& net = problem.nets[static_cast<std::size_t>(net_id)];
    std::vector<std::size_t> non_tp, inductors;
    for (const Pin& pin : net.pins) {
        if (problem.parts[pin.part].part_class == PartClass::test_point) continue;
        if (std::find(non_tp.begin(), non_tp.end(), pin.part) == non_tp.end()) non_tp.push_back(pin.part);
        if (pin.part != owner && problem.parts[pin.part].field_source &&
            std::find(inductors.begin(), inductors.end(), pin.part) == inductors.end())
            inductors.push_back(pin.part);
    }
    if (inductors.empty() || non_tp.size() < 2 || non_tp.size() > max_parts) return;
    const auto owner_span = single_net_copper_span(problem, owner, anchor, net_id);
    if (!owner_span) return;
    const Point owner_centre{(owner_span->x0 + owner_span->x1) / 2, (owner_span->y0 + owner_span->y1) / 2};
    for (const std::size_t ind : inductors) {
        if (kernel.parked(ind)) {
            const Nm dx = (owner_span->x0 + owner_span->x1) - (owner_body.x0 + owner_body.x1);
            const Nm dy = (owner_span->y0 + owner_span->y1) - (owner_body.y0 + owner_body.y1);
            const Nm abs_dx = dx < 0 ? -dx : dx, abs_dy = dy < 0 ? -dy : dy;
            if (abs_dx == 0 && abs_dy == 0) continue;
            const Point dir = abs_dx >= abs_dy ? Point{dx > 0 ? 1 : -1, 0} : Point{0, dy > 0 ? 1 : -1};
            corridors.push_back({owner_centre, {owner_centre.x + dir.x * depth, owner_centre.y + dir.y * depth}, margin});
            continue;
        }
        const Pose ind_pose = kernel.placement()[ind];
        if (ind_pose.face != anchor.face) continue;
        const auto ind_span = single_net_copper_span(problem, ind, ind_pose, net_id);
        if (!ind_span) continue;
        corridors.push_back({owner_centre, {(ind_span->x0 + ind_span->x1) / 2, (ind_span->y0 + ind_span->y1) / 2}, margin});
    }
}

}

namespace sink_detail {

std::optional<std::pair<std::size_t, int>> plane_return_pad(const Problem& problem, std::size_t part) {
    const auto& nets = problem.parts[part].pad_nets;
    if (nets.size() != 2) return std::nullopt;
    const bool first_plane = nets[0] != no_net && problem.nets[static_cast<std::size_t>(nets[0])].category == Category::plane;
    const bool second_plane = nets[1] != no_net && problem.nets[static_cast<std::size_t>(nets[1])].category == Category::plane;
    if (first_plane == second_plane) return std::nullopt;
    return first_plane ? std::make_pair(std::size_t{0}, nets[0]) : std::make_pair(std::size_t{1}, nets[1]);
}

std::vector<Box> owner_signal_lanes(const Problem& problem, std::size_t owner, const Pose& anchor, std::size_t part) {
    std::vector<Box> lanes;
    const Part& owner_part = problem.parts[owner];
    if (!owner_part.fanout_subject) return lanes;
    const Variant& variant = problem.footprints[owner_part.footprint].on(anchor.face);
    const Box body = body_at(problem, owner, anchor);
    const Nm body_cx = body.x0 + body.x1, body_cy = body.y0 + body.y1;
    const Nm reach = owner_part.fanout_need > 0 ? owner_part.fanout_need : static_cast<Nm>(constants::sink_reach.value);
    const auto& member_nets = problem.parts[part].pad_nets;
    for (std::size_t pad = 0; pad < variant.pads.size(); ++pad) {
        const int net = owner_part.pad_nets[pad];
        if (net == no_net || problem.nets[static_cast<std::size_t>(net)].category != Category::signal) continue;
        if (std::find(member_nets.begin(), member_nets.end(), net) != member_nets.end()) continue;
        const Box box = placed(variant.pads[pad].copper(), anchor.at, anchor.turn);
        const Nm dx = (box.x0 + box.x1) - body_cx, dy = (box.y0 + box.y1) - body_cy;
        const Nm abs_dx = dx < 0 ? -dx : dx, abs_dy = dy < 0 ? -dy : dy;
        if (abs_dx == 0 && abs_dy == 0) continue;
        if (abs_dx >= abs_dy) {
            lanes.push_back(dx > 0 ? Box{box.x1, box.y0, box.x1 + reach, box.y1}
                                   : Box{box.x0 - reach, box.y0, box.x0, box.y1});
        } else {
            lanes.push_back(dy > 0 ? Box{box.x0, box.y1, box.x1, box.y1 + reach}
                                   : Box{box.x0, box.y0 - reach, box.x1, box.y0});
        }
    }
    return lanes;
}

std::vector<Box> return_targets_for(const Kernel& kernel, std::size_t owner, const Pose& anchor, int plane_net) {
    const Problem& problem = kernel.problem();
    std::vector<Box> targets = owner_return_boxes(problem, owner, anchor, plane_net);
    if (!targets.empty() || !problem.parts[owner].field_source) return targets;
    if (owner < problem.ownership.size() && problem.ownership[owner].owner) {
        const std::size_t reg = *problem.ownership[owner].owner;
        if (reg != owner && !kernel.parked(reg))
            targets = owner_return_boxes(problem, reg, kernel.placement()[reg], plane_net);
    }
    if (!targets.empty()) return targets;
    for (const int net_id : problem.parts[owner].pad_nets) {
        if (net_id == no_net || problem.nets[static_cast<std::size_t>(net_id)].category == Category::plane) continue;
        for (const Pin& pin : problem.nets[static_cast<std::size_t>(net_id)].pins) {
            if (pin.part == owner || kernel.parked(pin.part)) continue;
            const Part& candidate = problem.parts[pin.part];
            if (candidate.part_class != PartClass::integrated_circuit || candidate.fanout_pins <= 2) continue;
            if (candidate.group != problem.parts[owner].group) continue;
            const std::vector<Box> extra = owner_return_boxes(problem, pin.part, kernel.placement()[pin.part], plane_net);
            targets.insert(targets.end(), extra.begin(), extra.end());
        }
        if (!targets.empty()) break;
    }
    return targets;
}

}

std::vector<SwCorridor> diff_pair_corridors(const Kernel& kernel, std::size_t owner, Pose anchor, std::size_t part) {
    return diff_pair_corridors(kernel, owner, anchor, part, diff_pair_nets(kernel.problem()));
}

std::vector<SwCorridor> diff_pair_corridors(const Kernel& kernel, std::size_t owner, Pose anchor, std::size_t part,
                                            const std::vector<std::pair<std::size_t, std::size_t>>& pairs) {
    std::vector<SwCorridor> corridors;
    const Problem& problem = kernel.problem();
    if (pairs.empty()) return corridors;
    const auto& member_nets = problem.parts[part].pad_nets;
    const Box body = body_at(problem, owner, anchor);
    const Nm depth = static_cast<Nm>(constants::diff_corridor_depth.value);
    const Nm margin = static_cast<Nm>(constants::diff_corridor_margin.value);
    for (const auto& [net_p, net_n] : pairs) {
        if (std::find(member_nets.begin(), member_nets.end(), static_cast<int>(net_p)) != member_nets.end() ||
            std::find(member_nets.begin(), member_nets.end(), static_cast<int>(net_n)) != member_nets.end())
            continue;
        add_diff_corridors_for_pair(kernel, owner, anchor, part, body, net_p, net_n, depth, margin, corridors);
    }
    return corridors;
}

std::vector<SwCorridor> sw_node_corridors(const Kernel& kernel, std::size_t owner, Pose anchor, std::size_t part) {
    std::vector<SwCorridor> corridors;
    const Problem& problem = kernel.problem();
    const Part& owner_part = problem.parts[owner];
    if (owner_part.field_source || problem.parts[part].field_source) return corridors;
    const auto& member_nets = problem.parts[part].pad_nets;
    const Box owner_body = body_at(problem, owner, anchor);
    const Nm margin = static_cast<Nm>(constants::sw_corridor_margin.value);
    const Nm depth = static_cast<Nm>(constants::sw_corridor_depth.value);
    const std::size_t max_parts = static_cast<std::size_t>(constants::sw_node_max_parts.value);
    std::vector<int> checked_nets;
    for (const int net_id : owner_part.pad_nets) {
        if (net_id == no_net || std::find(checked_nets.begin(), checked_nets.end(), net_id) != checked_nets.end())
            continue;
        checked_nets.push_back(net_id);
        if (problem.nets[static_cast<std::size_t>(net_id)].category == Category::plane) continue;
        if (std::find(member_nets.begin(), member_nets.end(), net_id) != member_nets.end()) continue;
        add_sw_corridors_for_net(kernel, owner, anchor, owner_body, net_id, margin, depth, max_parts, corridors);
    }
    return corridors;
}

std::size_t blocked_sw_corridors(const Problem& problem, std::size_t part, const Pose& pose, Face owner_face,
                                 const std::vector<SwCorridor>& corridors) {
    if (pose.face != owner_face || corridors.empty()) return 0;
    const Box gate = gate_at(problem, part, pose);
    std::size_t blocked = 0;
    for (const SwCorridor& corridor : corridors)
        if (sink_detail::segment_hits_box(corridor.from, corridor.to, grown(gate, corridor.half_width))) ++blocked;
    return blocked;
}

}
