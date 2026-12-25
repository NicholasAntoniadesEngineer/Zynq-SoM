#include "layout_sink_internal.hpp"

namespace schgen::layout {
namespace {

int orient_point(Point origin, Point a, Point b) {
    const __int128 cross = static_cast<__int128>(a.x - origin.x) * (b.y - origin.y) -
                           static_cast<__int128>(a.y - origin.y) * (b.x - origin.x);
    return cross > 0 ? 1 : cross < 0 ? -1 : 0;
}

bool point_on_segment(Point a, Point b, Point p) {
    return p.x >= std::min(a.x, b.x) && p.x <= std::max(a.x, b.x) &&
           p.y >= std::min(a.y, b.y) && p.y <= std::max(a.y, b.y);
}

std::optional<std::pair<int, int>> two_signal_nets_of(const Problem& problem, std::size_t part) {
    const Part& subject = problem.parts[part];
    if (subject.part_class == PartClass::crystal) {
        std::vector<int> sig_nets;
        for (const int net : subject.pad_nets) {
            if (net == no_net || problem.nets[static_cast<std::size_t>(net)].category != Category::signal) continue;
            if (std::find(sig_nets.begin(), sig_nets.end(), net) == sig_nets.end()) sig_nets.push_back(net);
        }
        if (sig_nets.size() != 2) return std::nullopt;
        return std::make_pair(sig_nets[0], sig_nets[1]);
    }
    if (subject.part_class != PartClass::capacitor && subject.part_class != PartClass::resistor) return std::nullopt;
    if (subject.pad_nets.size() != 2) return std::nullopt;
    const int n0 = subject.pad_nets[0], n1 = subject.pad_nets[1];
    if (n0 == no_net || n1 == no_net || n0 == n1) return std::nullopt;
    if (problem.nets[static_cast<std::size_t>(n0)].category != Category::signal ||
        problem.nets[static_cast<std::size_t>(n1)].category != Category::signal)
        return std::nullopt;
    return std::make_pair(n0, n1);
}

std::optional<Point> nearest_pad_pt(const Kernel& kernel, std::size_t host, std::size_t net, Point to_pt) {
    const Problem& problem = kernel.problem();
    const Pose& hp = kernel.placement()[host];
    const Variant& hvar = problem.footprints[problem.parts[host].footprint].on(hp.face);
    const auto& hnets = problem.parts[host].pad_nets;
    std::optional<Point> best;
    double best_d = std::numeric_limits<double>::infinity();
    for (std::size_t pad = 0; pad < hvar.pads.size() && pad < hnets.size(); ++pad) {
        if (hnets[pad] != static_cast<int>(net)) continue;
        const Point pt = placed(hvar.pads[pad].centre, hp.at, hp.turn);
        const double d = std::hypot(static_cast<double>(pt.x - to_pt.x), static_cast<double>(pt.y - to_pt.y));
        if (d < best_d) {
            best_d = d;
            best = pt;
        }
    }
    return best;
}

void add_diff_passive_side(const Kernel& kernel, std::size_t part, std::size_t partner, std::size_t self_pad,
                           std::size_t partner_pad, std::size_t self_net, std::size_t partner_net,
                           DiffPassiveCrossRef& ref) {
    const Problem& problem = kernel.problem();
    const Pose& pp = kernel.placement()[partner];
    const Variant& pvar = problem.footprints[problem.parts[partner].footprint].on(pp.face);
    if (partner_pad >= pvar.pads.size()) return;
    const Point partner_pt = placed(pvar.pads[partner_pad].centre, pp.at, pp.turn);
    DiffPassiveCrossRef::Side side;
    side.self_pad = self_pad;
    side.partner_pt = partner_pt;
    std::vector<std::size_t> checked_hosts;
    for (const Pin& pin : problem.nets[self_net].pins) {
        const std::size_t h = pin.part;
        if (h == part || h == partner || kernel.parked(h) || problem.parts[h].pad_nets.size() <= 2) continue;
        if (std::find(checked_hosts.begin(), checked_hosts.end(), h) != checked_hosts.end()) continue;
        checked_hosts.push_back(h);
        const auto& hnets = problem.parts[h].pad_nets;
        if (std::find(hnets.begin(), hnets.end(), static_cast<int>(partner_net)) == hnets.end()) continue;
        const auto host_self = nearest_pad_pt(kernel, h, self_net, partner_pt);
        const auto host_partner = nearest_pad_pt(kernel, h, partner_net, partner_pt);
        if (host_self && host_partner) side.host_pairs.emplace_back(*host_self, *host_partner);
    }
    if (!side.host_pairs.empty()) ref.sides.push_back(std::move(side));
}

}

namespace sink_detail {

bool segments_hit_pts(Point a, Point b, Point c, Point d) {
    if (a == c || a == d || b == c || b == d) return false;
    const int o1 = orient_point(a, b, c), o2 = orient_point(a, b, d);
    const int o3 = orient_point(c, d, a), o4 = orient_point(c, d, b);
    if (o1 != o2 && o3 != o4) return true;
    return (o1 == 0 && point_on_segment(a, b, c)) || (o2 == 0 && point_on_segment(a, b, d)) ||
           (o3 == 0 && point_on_segment(c, d, a)) || (o4 == 0 && point_on_segment(c, d, b));
}

bool segment_hits_box(Point a, Point b, const Box& box) {
    const Nm dx = b.x - a.x;
    const Nm dy = b.y - a.y;
    double t0 = 0.0;
    double t1 = 1.0;
    const auto clip = [&](Nm p, Nm q) {
        if (p == 0) return q > 0;
        const double r = static_cast<double>(q) / static_cast<double>(p);
        if (p < 0) {
            if (r > t1) return false;
            if (r > t0) t0 = r;
        } else {
            if (r < t0) return false;
            if (r < t1) t1 = r;
        }
        return true;
    };
    return clip(-dx, a.x - box.x0) && clip(dx, box.x1 - a.x) &&
           clip(-dy, a.y - box.y0) && clip(dy, box.y1 - a.y) && t0 < t1;
}

std::optional<Point> nearest_point(const std::vector<Point>& sites, Point from_pt) {
    std::optional<Point> best;
    double best_d = std::numeric_limits<double>::infinity();
    for (const Point& c : sites) {
        const double d = std::hypot(static_cast<double>(c.x - from_pt.x), static_cast<double>(c.y - from_pt.y));
        if (d < best_d) {
            best_d = d;
            best = c;
        }
    }
    return best;
}

std::optional<Point> pad_centroid(const Variant& var, const Pose& pose, const std::vector<std::size_t>& pads) {
    __int128 sx = 0, sy = 0;
    std::size_t cnt = 0;
    for (const std::size_t pad : pads) {
        if (pad >= var.pads.size()) continue;
        const Point c = placed(var.pads[pad].centre, pose.at, pose.turn);
        sx += c.x;
        sy += c.y;
        ++cnt;
    }
    if (cnt == 0) return std::nullopt;
    return Point{static_cast<Nm>(sx / static_cast<__int128>(cnt)),
                 static_cast<Nm>(sy / static_cast<__int128>(cnt))};
}

bool is_connector_peer(const Part& owner) {
    return owner.connector || owner.edge.has_value() || owner.part_class == PartClass::connector ||
           owner.part_class == PartClass::header;
}

std::optional<Box> net_pair_copper_span(const Problem& problem, std::size_t part, const Pose& pose,
                                        std::size_t net_p, std::size_t net_n) {
    const Part& item = problem.parts[part];
    const Variant& var = problem.footprints[item.footprint].on(pose.face);
    std::optional<Box> span;
    for (std::size_t pad = 0; pad < var.pads.size() && pad < item.pad_nets.size(); ++pad) {
        const int net = item.pad_nets[pad];
        if (net != static_cast<int>(net_p) && net != static_cast<int>(net_n)) continue;
        const Box box = placed(var.pads[pad].copper(), pose.at, pose.turn);
        span = span ? united(*span, box) : box;
    }
    return span;
}

bool is_local_ic_loop_part(const Problem& problem, std::size_t part) {
    return two_signal_nets_of(problem, part).has_value();
}

LocalLoopRef local_loop_ref(const Kernel& kernel, std::size_t part) {
    LocalLoopRef ref;
    const Problem& problem = kernel.problem();
    const auto nets = two_signal_nets_of(problem, part);
    if (!nets) return ref;
    const int net0 = nets->first, net1 = nets->second;
    const Net& first_net = problem.nets[static_cast<std::size_t>(net0)];
    const Net& second_net = problem.nets[static_cast<std::size_t>(net1)];
    std::vector<std::size_t> shared_ics;
    for (const Pin& pin : first_net.pins) {
        const std::size_t ic = pin.part;
        if (ic == part || kernel.parked(ic) || problem.parts[ic].part_class != PartClass::integrated_circuit ||
            problem.parts[ic].fanout_pins <= 2)
            continue;
        if (std::find(shared_ics.begin(), shared_ics.end(), ic) != shared_ics.end()) continue;
        if (std::any_of(second_net.pins.begin(), second_net.pins.end(), [&](const Pin& p) { return p.part == ic; }))
            shared_ics.push_back(ic);
    }
    if (shared_ics.empty()) return ref;
    std::size_t chosen = shared_ics.front();
    if (part < problem.ownership.size() && problem.ownership[part].owner &&
        std::find(shared_ics.begin(), shared_ics.end(), *problem.ownership[part].owner) != shared_ics.end())
        chosen = *problem.ownership[part].owner;
    const Part& subject = problem.parts[part];
    for (std::size_t pad = 0; pad < subject.pad_nets.size(); ++pad) {
        if (subject.pad_nets[pad] == net0) ref.pads0.push_back(pad);
        if (subject.pad_nets[pad] == net1) ref.pads1.push_back(pad);
    }
    const Pose& ic_pose = kernel.placement()[chosen];
    const Variant& ic_var = problem.footprints[problem.parts[chosen].footprint].on(ic_pose.face);
    for (const Pin& pin : first_net.pins)
        if (pin.part == chosen) ref.ic0.push_back(placed(ic_var.pads[pin.pad].centre, ic_pose.at, ic_pose.turn));
    for (const Pin& pin : second_net.pins)
        if (pin.part == chosen) ref.ic1.push_back(placed(ic_var.pads[pin.pad].centre, ic_pose.at, ic_pose.turn));
    ref.active = true;
    return ref;
}

std::size_t local_loop_crosses_at(const Problem& problem, const LocalLoopRef& ref, std::size_t part, const Pose& pose) {
    if (!ref.active) return 0;
    const Variant& part_var = problem.footprints[problem.parts[part].footprint].on(pose.face);
    const auto p0 = pad_centroid(part_var, pose, ref.pads0);
    const auto p1 = pad_centroid(part_var, pose, ref.pads1);
    if (!p0 || !p1) return 0;
    const auto ic0 = nearest_point(ref.ic0, *p0);
    const auto ic1 = nearest_point(ref.ic1, *p1);
    if (!ic0 || !ic1) return 0;
    return segments_hit_pts(*p0, *ic0, *p1, *ic1) ? 1 : 0;
}

}

bool opposite_active_guest(const Part& part) {
    if (part.fixed || !part.part_class) return false;
    const PartClass kind = *part.part_class;
    return kind == PartClass::capacitor || kind == PartClass::resistor || kind == PartClass::diode || kind == PartClass::led;
}

bool opposite_active_host(const Part& part) {
    if (part.module || part.part_class == PartClass::module_connector) return false;
    if (part.thermal_hot || part.connector) return true;
    if (!part.part_class) return false;
    const PartClass kind = *part.part_class;
    return kind == PartClass::connector || kind == PartClass::header || kind == PartClass::control_switch ||
           kind == PartClass::integrated_circuit || kind == PartClass::led || kind == PartClass::diode;
}

std::array<std::vector<Box>, 2> opposite_active_boxes(const Kernel& kernel, std::size_t guest) {
    std::array<std::vector<Box>, 2> boxes;
    const Problem& problem = kernel.problem();
    if (!opposite_active_guest(problem.parts[guest])) return boxes;
    for (std::size_t host = 0; host < problem.parts.size(); ++host) {
        if (host == guest || kernel.parked(host) || !opposite_active_host(problem.parts[host])) continue;
        const Pose& hp = kernel.placement()[host];
        boxes[hp.face == Face::top ? 0 : 1].push_back(gate_at(problem, host, hp));
    }
    return boxes;
}

std::size_t count_opposite_active(const std::array<std::vector<Box>, 2>& boxes, const Box& gate, Face face) {
    std::size_t hits = 0;
    for (const Box& host : boxes[face == Face::top ? 1 : 0])
        if (overlaps(gate, host)) ++hits;
    return hits;
}

std::size_t opposite_active_hits(const Kernel& kernel, std::size_t part, const Pose& pose) {
    return count_opposite_active(opposite_active_boxes(kernel, part), gate_at(kernel.problem(), part, pose), pose.face);
}

std::size_t under_field_sources(const Kernel& kernel, std::size_t part, const Pose& pose) {
    const Problem& problem = kernel.problem();
    if (problem.parts[part].field_source || problem.parts[part].field_sensitive) return 0;
    const Box gate = gate_at(problem, part, pose);
    std::size_t hits = 0;
    for (std::size_t other = 0; other < problem.parts.size(); ++other) {
        if (other == part || kernel.parked(other) || !problem.parts[other].field_source) continue;
        const Pose& other_pose = kernel.placement()[other];
        if (other_pose.face != pose.face && overlaps(gate, gate_at(problem, other, other_pose))) ++hits;
    }
    return hits;
}

std::size_t same_face_emi_hits(const Kernel& kernel, std::size_t part, const Pose& pose) {
    const Problem& problem = kernel.problem();
    if (!problem.parts[part].field_sensitive || problem.parts[part].field_source) return 0;
    const Box gate = gate_at(problem, part, pose);
    const Nm emi_reach = static_cast<Nm>(constants::inductor_same_face_emi_reach.value);
    std::size_t hits = 0;
    for (std::size_t other = 0; other < problem.parts.size(); ++other) {
        if (other == part || kernel.parked(other) || !problem.parts[other].field_source) continue;
        const Pose& other_pose = kernel.placement()[other];
        if (other_pose.face == pose.face && !gap_at_least(gate, gate_at(problem, other, other_pose), emi_reach)) ++hits;
    }
    return hits;
}

std::size_t local_loop_crosses(const Kernel& kernel, std::size_t part, const Pose& pose) {
    return sink_detail::local_loop_crosses_at(kernel.problem(), sink_detail::local_loop_ref(kernel, part), part, pose);
}

DiffPassiveCrossRef diff_passive_cross_ref(const Kernel& kernel, std::size_t part,
                                           const std::vector<DiffPassiveCouple>& couples) {
    DiffPassiveCrossRef ref;
    for (const DiffPassiveCouple& couple : couples) {
        if (couple.first != part && couple.second != part) continue;
        const bool is_first = couple.first == part;
        const std::size_t partner = is_first ? couple.second : couple.first;
        if (kernel.parked(partner)) continue;
        const std::size_t self_pad = is_first ? couple.first_pad : couple.second_pad;
        const std::size_t partner_pad = is_first ? couple.second_pad : couple.first_pad;
        const std::size_t self_net = is_first ? couple.first_net : couple.second_net;
        const std::size_t partner_net = is_first ? couple.second_net : couple.first_net;
        add_diff_passive_side(kernel, part, partner, self_pad, partner_pad, self_net, partner_net, ref);
        if (couple.other_nets && self_pad < 2 && partner_pad < 2) {
            const std::size_t self_other = is_first ? couple.other_nets->first : couple.other_nets->second;
            const std::size_t partner_other = is_first ? couple.other_nets->second : couple.other_nets->first;
            add_diff_passive_side(kernel, part, partner, 1 - self_pad, 1 - partner_pad, self_other, partner_other, ref);
        }
    }
    return ref;
}

std::size_t diff_passive_crosses(const Problem& problem, const DiffPassiveCrossRef& ref, std::size_t part,
                                 const Pose& pose) {
    if (!ref.active()) return 0;
    const Variant& var = problem.footprints[problem.parts[part].footprint].on(pose.face);
    std::size_t crosses = 0;
    for (const DiffPassiveCrossRef::Side& side : ref.sides) {
        if (side.self_pad >= var.pads.size()) continue;
        const Point self_pt = placed(var.pads[side.self_pad].centre, pose.at, pose.turn);
        for (const auto& [host_self, host_partner] : side.host_pairs)
            if (sink_detail::segments_hit_pts(self_pt, host_self, side.partner_pt, host_partner)) ++crosses;
    }
    return crosses;
}

ConnectorShieldRef connector_shield_ref(const Problem& problem, std::size_t anchor, const Pose& anchor_pose,
                                        std::size_t member) {
    ConnectorShieldRef ref;
    if (anchor == member) return ref;
    const Part& owner = problem.parts[anchor];
    if (!sink_detail::is_connector_peer(owner)) return ref;
    const Part& mem = problem.parts[member];
    std::vector<int> shared_nets;
    for (const int net : mem.pad_nets) {
        if (net == no_net || problem.nets[static_cast<std::size_t>(net)].category != Category::signal) continue;
        if (std::find(shared_nets.begin(), shared_nets.end(), net) != shared_nets.end()) continue;
        if (std::find(owner.pad_nets.begin(), owner.pad_nets.end(), net) != owner.pad_nets.end())
            shared_nets.push_back(net);
    }
    if (shared_nets.empty()) return ref;
    const Variant& anchor_var = problem.footprints[owner.footprint].on(anchor_pose.face);
    bool any_smd_sig = false;
    Nm max_sig_drill = 0, max_sig_dim = 0;
    for (const int net : shared_nets) {
        ConnectorShieldRef::Link link;
        for (std::size_t pad = 0; pad < mem.pad_nets.size(); ++pad)
            if (mem.pad_nets[pad] == net) link.member_pads.push_back(pad);
        for (std::size_t pad = 0; pad < anchor_var.pads.size() && pad < owner.pad_nets.size(); ++pad) {
            if (owner.pad_nets[pad] != net) continue;
            const PadShape& pshape = anchor_var.pads[pad];
            link.anchor_pts.push_back(placed(pshape.centre, anchor_pose.at, anchor_pose.turn));
            if (!pshape.through) any_smd_sig = true;
            max_sig_drill = std::max(max_sig_drill, pshape.drill);
            const Box copper = pshape.copper();
            max_sig_dim = std::max(max_sig_dim, std::max(copper.width(), copper.height()));
        }
        if (!link.member_pads.empty() && !link.anchor_pts.empty()) ref.links.push_back(std::move(link));
    }
    if (ref.links.empty()) return {};
    const Nm margin = static_cast<Nm>(constants::connector_shield_sightline_margin.value);
    for (std::size_t pad = 0; pad < anchor_var.pads.size(); ++pad) {
        const PadShape& pshape = anchor_var.pads[pad];
        if (!pshape.through) continue;
        const int net = pad < owner.pad_nets.size() ? owner.pad_nets[pad] : no_net;
        if (net != no_net && std::find(shared_nets.begin(), shared_nets.end(), net) != shared_nets.end()) continue;
        const Box copper = pshape.copper();
        const Nm dim = std::max(copper.width(), copper.height());
        const bool is_plane = net != no_net && problem.nets[static_cast<std::size_t>(net)].category == Category::plane;
        if (any_smd_sig || pshape.drill > max_sig_drill || dim > max_sig_dim || net == no_net || is_plane)
            ref.shield_boxes.push_back(grown(placed(copper, anchor_pose.at, anchor_pose.turn), margin));
    }
    return ref;
}

std::size_t connector_shield_hits(const Problem& problem, const ConnectorShieldRef& ref, std::size_t member,
                                  const Pose& member_pose) {
    if (!ref.active()) return 0;
    const Variant& var = problem.footprints[problem.parts[member].footprint].on(member_pose.face);
    std::size_t hits = 0;
    for (const ConnectorShieldRef::Link& link : ref.links) {
        const auto p_member = sink_detail::pad_centroid(var, member_pose, link.member_pads);
        if (!p_member) continue;
        const auto p_anchor = sink_detail::nearest_point(link.anchor_pts, *p_member);
        if (!p_anchor) continue;
        if (std::any_of(ref.shield_boxes.begin(), ref.shield_boxes.end(),
                        [&](const Box& sb) { return sink_detail::segment_hits_box(*p_member, *p_anchor, sb); }))
            ++hits;
    }
    return hits;
}

std::size_t connector_shield_sightline_hits(const Kernel& kernel, std::size_t member, const Pose& member_pose) {
    const Problem& problem = kernel.problem();
    const Part& mem = problem.parts[member];
    std::vector<std::size_t> peers;
    for (const int net : mem.pad_nets) {
        if (net == no_net || problem.nets[static_cast<std::size_t>(net)].category != Category::signal) continue;
        for (const Pin& pin : problem.nets[static_cast<std::size_t>(net)].pins) {
            const std::size_t peer = pin.part;
            if (peer == member || kernel.parked(peer) || !sink_detail::is_connector_peer(problem.parts[peer])) continue;
            if (std::find(peers.begin(), peers.end(), peer) == peers.end()) peers.push_back(peer);
        }
    }
    std::size_t total = 0;
    for (const std::size_t peer : peers) {
        const ConnectorShieldRef ref = connector_shield_ref(problem, peer, kernel.placement()[peer], member);
        if (ref.active()) total += connector_shield_hits(problem, ref, member, member_pose);
    }
    return total;
}

}
