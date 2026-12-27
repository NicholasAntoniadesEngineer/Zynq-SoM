#include "layout_kernel_internal.hpp"

namespace schgen::layout {
namespace {

constexpr NamedConstant layout_iso_bridge_max_span{"layout_iso_bridge_max_span", 15000000, "nm", "policy",
    "maximum edge-to-edge gap between two isolated parts sharing signal nets over which placement reserves a clear isolation bridge corridor"};
[[maybe_unused]] constexpr std::array layout_kernel_breach_registry{layout_iso_bridge_max_span};

std::optional<Box> iso_bridge_corridor(const Box& ha, const Box& hb) {
    const Nm max_span = static_cast<Nm>(layout_iso_bridge_max_span.value);
    if (std::min(ha.y1, hb.y1) > std::max(ha.y0, hb.y0)) {
        if (ha.x1 < hb.x0 && hb.x0 - ha.x1 <= max_span)
            return Box{ha.x1, std::min(ha.y0, hb.y0), hb.x0, std::max(ha.y1, hb.y1)};
        if (hb.x1 < ha.x0 && ha.x0 - hb.x1 <= max_span)
            return Box{hb.x1, std::min(ha.y0, hb.y0), ha.x0, std::max(ha.y1, hb.y1)};
    }
    if (std::min(ha.x1, hb.x1) > std::max(ha.x0, hb.x0)) {
        if (ha.y1 < hb.y0 && hb.y0 - ha.y1 <= max_span)
            return Box{std::min(ha.x0, hb.x0), ha.y1, std::max(ha.x1, hb.x1), hb.y0};
        if (hb.y1 < ha.y0 && ha.y0 - hb.y1 <= max_span)
            return Box{std::min(ha.x0, hb.x0), hb.y1, std::max(ha.x1, hb.x1), ha.y0};
    }
    return std::nullopt;
}

}

void KernelDetail::append_fanout_and_hole_peers(const Kernel& kernel, std::size_t part, const Shape& shape,
                                                std::vector<std::size_t>& peers, bool sorted) {
    const Part& subject = kernel.problem().parts[part];
    bool appended = false;
    const std::uint32_t mark = kernel.neighbour_epoch_;
    const auto offer = [&](std::size_t other) {
        kernel.seen_neighbour_[other] = mark;
        peers.push_back(other);
        appended = true;
    };
    for (const std::size_t other : kernel.index_->fanout_subjects) {
        if (other != part && !kernel.absent_[other] && kernel.seen_neighbour_[other] != mark &&
            !gap_at_least(shape.body, kernel.shapes_[other].body, kernel.problem().parts[other].fanout_need))
            offer(other);
    }
    if (!detail::is_mounting_hole(subject) && subject.part_class != PartClass::fiducial &&
        (!shape.courts.empty() || !shape.discs.empty())) {
        const Nm standoff = static_cast<Nm>(constants::mounting_hole_standoff.value);
        for (const std::size_t other : kernel.index_->mounting_holes) {
            if (other == part || kernel.absent_[other] || kernel.seen_neighbour_[other] == mark) continue;
            const Shape& other_shape = kernel.shapes_[other];
            if ((!other_shape.courts.empty() || !other_shape.discs.empty()) &&
                !gap_at_least(shape.court_bound, other_shape.court_bound, standoff))
                offer(other);
        }
    }
    if (appended && sorted) std::sort(peers.begin(), peers.end());
}

bool KernelDetail::scan_geometry_breaches(const Kernel& kernel, std::size_t part, const Shape& shape, const Pose& pose,
                                          Nm guard, bool owned, detail::ViolationSink sink, bool sorted) {
    if (const auto breach = kernel.self_breach(part, shape, pose)) {
        if (sink(Violation{*breach, part, part})) return true;
    }
    const Part& subject = kernel.problem().parts[part];
    const Nm extra = subject.fanout_subject ? subject.fanout_need : 0;
    const Box query = (shape.courts.empty() && shape.discs.empty()) ? shape.bound : united(shape.bound, shape.court_bound);
    std::vector<std::size_t>& peers = kernel.scratch_peers_;
    kernel.neighbours_into(query, part, peers, std::max(kernel.index_->part_reach[part], extra), sorted);
    append_fanout_and_hole_peers(kernel, part, shape, peers, sorted);
    for (const std::size_t other : peers) {
        if (owned && other < part) continue;
        if (const auto breach = kernel.pair_breach(part, shape, pose.face, other, kernel.shapes_[other],
                                                   kernel.placement_[other].face, guard)) {
            if (sink(Violation{*breach, part, other})) return true;
        }
    }
    return false;
}

bool KernelDetail::scan_via_and_cohesion_breaches(const Kernel& kernel, std::size_t part, const Shape& shape,
                                                  const Pose& pose, bool owned, detail::ViolationSink sink,
                                                  bool sorted) {
    const Part& item = kernel.problem().parts[part];
    const std::size_t gid = kernel.index_->part_group[part];
    if (item.cohesion_member && (!owned || kernel.index_->group_cohesion[gid].front() == part) &&
        kernel.group_dispersed(gid, part, &shape) && sink(Violation{Breach::dispersion, part, part}))
        return true;
    if (item.edge && !kernel.edge_met(item, shape, pose) && sink(Violation{Breach::edge_mount, part, part}))
        return true;
    if (pose.face != item.via_face && !item.via_sites.empty() &&
        !kernel.index_->footprint_mirrors[item.footprint].has_value() && sink(Violation{Breach::locked, part, part}))
        return true;
    if (!shape.via_sites.empty()) {
        const std::vector<Point>& sites = shape.via_sites;
        const Box& field = shape.via_field;
        if (kernel.index_->has_obstacles &&
            !gap_at_least(field, kernel.index_->obstacles_bound, kernel.problem().rules.via_pad)) {
            for (const auto& obstacle : kernel.problem().obstacles)
                if (obstacle.disc && !gap_at_least(field, obstacle.box, kernel.problem().rules.via_pad))
                    for (const Point& at : sites)
                        if (!gap_at_least(Box{at.x, at.y, at.x, at.y}, *obstacle.disc, kernel.problem().rules.via_pad) &&
                            sink(Violation{Breach::via_field, part, part}))
                            return true;
        }
        if (kernel.via_closes_exit(sites, shape) && sink(Violation{Breach::via_field, part, part})) return true;
        kernel.neighbours_into(grown(field, kernel.rules_reach()), part, kernel.scratch_peers_,
                               kernel.index_->base_reach + kernel.problem().rules.exit_drill, sorted);
        for (const std::size_t peer : kernel.scratch_peers_)
            if (kernel.via_blocked(shape, kernel.shapes_[peer]) && sink(Violation{Breach::via_field, part, peer}))
                return true;
    }
    if (!owned) {
        for (const std::size_t owner : kernel.index_->via_owners)
            if (owner != part && !kernel.absent_[owner] && kernel.via_blocked(kernel.shapes_[owner], shape) &&
                sink(Violation{Breach::via_field, part, owner}))
                return true;
    }
    return false;
}

bool KernelDetail::scan_plug_and_connector_breaches(const Kernel& kernel, std::size_t part, const Shape& shape,
                                                    const Pose& pose, Nm guard, bool owned, detail::ViolationSink sink,
                                                    bool sorted) {
    const Part& item = kernel.problem().parts[part];
    if (shape.plug) {
        const bool leaves = item.edge && item.edge->mouth_on(pose.face) == item.plug->mouth_on(pose.face);
        if (!leaves && !inside(*shape.plug, kernel.board().outline()) &&
            sink(Violation{Breach::plug_path, part, part}))
            return true;
        if (kernel.board().module_body && pose.face == Face::top &&
            overlaps(grown(*shape.plug, guard), *kernel.board().module_body) &&
            sink(Violation{Breach::plug_path, part, part}))
            return true;
        kernel.neighbours_into(*shape.plug, part, kernel.scratch_peers_, guard, sorted);
        for (const std::size_t peer : kernel.scratch_peers_)
            if (kernel.plug_blocked(part, *shape.plug, pose.face, peer, kernel.shapes_[peer],
                                    kernel.placement_[peer].face, guard) &&
                sink(Violation{Breach::plug_path, part, peer}))
                return true;
    }
    if (!owned) {
        for (const std::size_t owner : kernel.index_->plug_owners)
            if (owner != part && !kernel.absent_[owner] &&
                kernel.plug_blocked(owner, *kernel.shapes_[owner].plug, kernel.placement_[owner].face, part, shape,
                                    pose.face, guard) &&
                sink(Violation{Breach::plug_path, part, owner}))
                return true;
    }
    if (item.connector) {
        for (const std::size_t peer : kernel.index_->connectors) {
            if (peer == part || kernel.absent_[peer] || (owned && peer < part)) continue;
            if (!kernel.connectors_met(part, shape, pose, peer, kernel.shapes_[peer], guard) &&
                sink(Violation{Breach::connector_gap, part, peer}))
                return true;
        }
    }
    return false;
}

bool KernelDetail::scan_pad_nearest_tap_breaches(const Kernel& kernel, std::size_t part, const Shape& shape,
                                                   const Pose& pose, Nm guard, const std::vector<char>* moved,
                                                   bool owned, detail::ViolationSink sink) {
    const Constraints& rules = kernel.problem().constraints;
    const auto guard_for = [&](std::size_t peer) { return moved && (*moved)[peer] ? Nm{0} : guard; };
    for (const std::size_t index : kernel.index_->pad_rules[part]) {
        const PadGap& rule = rules.pad_gaps[index];
        if (owned && rule.anchor != part) continue;
        const std::size_t peer = rule.anchor == part ? rule.member : rule.anchor;
        if (peer != part && kernel.absent_[peer]) continue;
        const Shape& anchor = rule.anchor == part ? shape : kernel.shapes_[rule.anchor];
        const Shape& member = rule.member == part ? shape : kernel.shapes_[rule.member];
        if (!kernel.pad_gap_met(rule, kernel.pad_gap_limit(index), anchor, member, guard_for(peer)) &&
            sink(Violation{Breach::contract, part, peer}))
            return true;
    }
    for (const std::size_t index : kernel.index_->nearest_rules[part]) {
        const NearestGap& rule = rules.nearest_gaps[index];
        if (owned && rule.anchor != part) continue;
        if (rule.anchor != part && kernel.absent_[rule.anchor]) continue;
        if (!kernel.nearest_met(rule, part, &shape, &pose, guard) &&
            sink(Violation{Breach::contract, part, rule.anchor}))
            return true;
    }
    for (const std::size_t index : kernel.index_->tap_rules[part]) {
        const Tap& rule = rules.taps[index];
        if (moved) {
            if (!kernel.taps_met_before_[index] || kernel.tap_met(rule, part, &shape, &pose)) continue;
            if (sink(Violation{Breach::stub, part, rule.part})) return true;
            continue;
        }
        if (rule.part != part &&
            (owned || kernel.absent_[rule.part] || !kernel.tap_met(rule, kernel.placement_.size(), nullptr, nullptr)))
            continue;
        if (!kernel.tap_met(rule, part, &shape, &pose) && sink(Violation{Breach::stub, part, rule.part}))
            return true;
    }
    return false;
}

bool KernelDetail::scan_face_order_group_breaches(const Kernel& kernel, std::size_t part, const Shape& shape,
                                                  const Pose& pose, Nm guard, bool owned, detail::ViolationSink sink) {
    const Constraints& rules = kernel.problem().constraints;
    const Nm under_margin = 2 * to_nm(rules::constants::judging_resolution.value) + guard;
    for (const std::size_t index : kernel.index_->face_rules[part]) {
        const FacePair& rule = rules.face_pairs[index];
        const bool first = rule.first == part;
        const std::size_t peer = first ? rule.second : rule.first;
        if (peer == part || kernel.absent_[peer] || (owned && !first)) continue;
        if (!detail::face_pair_met(kernel.problem(), kernel.board(), rule, first, shape.gate, pose.face,
                                   kernel.shapes_[peer].gate, kernel.placement_[peer].face, under_margin) &&
            sink(Violation{Breach::contract, part, peer}))
            return true;
    }
    for (const std::size_t index : kernel.index_->order_rules[part]) {
        const NetOrder& rule = rules.net_orders[index];
        if (owned && rule.lead != part) continue;
        if ((rule.anchor != part && kernel.absent_[rule.anchor]) ||
            (rule.lead != part && kernel.absent_[rule.lead]))
            continue;
        if (!net_order_met(kernel.problem(), rule, kernel.placement_, part, &pose, &kernel.absent_) &&
            sink(Violation{Breach::contract, part, rule.lead == part ? rule.anchor : rule.lead}))
            return true;
    }
    const std::size_t gid = kernel.index_->part_group[part];
    for (const std::size_t index : kernel.index_->group_rules[gid]) {
        const GroupGapIds& ids = kernel.index_->group_gap_ids[index];
        if (owned && (ids.first != gid || kernel.index_->group_members[ids.first].front() != part)) continue;
        const auto waiting = [&](std::size_t group_id) {
            const auto& listed = kernel.index_->group_members[group_id];
            return std::all_of(listed.begin(), listed.end(),
                               [&](std::size_t member) { return member != part && kernel.absent_[member]; });
        };
        if (waiting(ids.first) || (ids.has_second && waiting(ids.second))) continue;
        if (!kernel.group_gap_met(index, part, &shape, &pose, guard > 0 ? kernel.problem().rules.group_guard : 0) &&
            sink(Violation{Breach::group_bound, part, part}))
            return true;
    }
    return false;
}

bool KernelDetail::scan_iso_bridge_breaches(const Kernel& kernel, std::size_t part, const Shape& shape, bool owned,
                                            detail::ViolationSink sink, bool sorted) {
    if (kernel.index_->iso_bridges.empty()) return false;
    const Part& item = kernel.problem().parts[part];
    const bool part_has_court = !shape.courts.empty() || !shape.discs.empty();
    for (const auto& br : kernel.index_->iso_bridges) {
        if ((kernel.absent_[br.a] && br.a != part) || (kernel.absent_[br.b] && br.b != part)) continue;
        if (part != br.a && part != br.b) {
            if (owned || br.allowed[part] || item.fixed || item.isolated || !part_has_court) continue;
            const std::optional<Box> corr =
                iso_bridge_corridor(kernel.shapes_[br.a].body, kernel.shapes_[br.b].body);
            if (corr && overlaps(shape.court_bound, *corr) && sink(Violation{Breach::overlap, part, br.a}))
                return true;
            continue;
        }
        if (owned && part != br.a) continue;
        const Box& ba = (part == br.a) ? shape.body : kernel.shapes_[br.a].body;
        const Box& bb = (part == br.b) ? shape.body : kernel.shapes_[br.b].body;
        const std::optional<Box> corr = iso_bridge_corridor(ba, bb);
        if (!corr) continue;
        kernel.neighbours_into(*corr, part, kernel.scratch_peers_, kernel.index_->max_court_overhang, sorted);
        for (const std::size_t other : kernel.scratch_peers_) {
            if (br.allowed[other]) continue;
            const Part& peer = kernel.problem().parts[other];
            if (peer.fixed || peer.isolated) continue;
            const Shape& other_shape = kernel.shapes_[other];
            if ((!other_shape.courts.empty() || !other_shape.discs.empty()) &&
                overlaps(other_shape.court_bound, *corr) && sink(Violation{Breach::overlap, part, other}))
                return true;
        }
    }
    return false;
}

bool KernelDetail::scan_rule_breaches(const Kernel& kernel, std::size_t part, const Shape& shape, const Pose& pose,
                                      Nm guard, const std::vector<char>* moved, bool owned, detail::ViolationSink sink,
                                      bool sorted) {
    return scan_via_and_cohesion_breaches(kernel, part, shape, pose, owned, sink, sorted) ||
           scan_plug_and_connector_breaches(kernel, part, shape, pose, guard, owned, sink, sorted) ||
           scan_pad_nearest_tap_breaches(kernel, part, shape, pose, guard, moved, owned, sink) ||
           scan_face_order_group_breaches(kernel, part, shape, pose, guard, owned, sink) ||
           scan_iso_bridge_breaches(kernel, part, shape, owned, sink, sorted);
}

std::optional<Violation> Kernel::first_breach(std::size_t part, const Shape& shape, const Pose& pose, Nm guard,
                                              const std::vector<char>* moved) const {
    std::optional<Violation> found;
    const auto take = [&](const Violation& violation) {
        found = violation;
        return true;
    };
    if (!geometry_breaches(part, shape, pose, guard, false, take))
        rule_breaches(part, shape, pose, guard, moved, false, take);
    return found;
}

std::optional<Violation> Kernel::breach_at(std::size_t part, Nm guard, const std::vector<char>* moved) const {
    return first_breach(part, shapes_[part], placement_[part], guard, moved);
}

std::vector<Violation> Kernel::violations() const {
    std::vector<Violation> found;
    const auto keep = [&](const Violation& violation) {
        found.push_back(violation);
        return false;
    };
    for (std::size_t part = 0; part < placement_.size(); ++part)
        if (!absent_[part]) geometry_breaches(part, shapes_[part], placement_[part], 0, true, keep);
    for (std::size_t part = 0; part < placement_.size(); ++part)
        if (!absent_[part]) rule_breaches(part, shapes_[part], placement_[part], 0, nullptr, true, keep);
    return found;
}

std::vector<Violation> Kernel::breaches(std::size_t part) const {
    std::vector<Violation> found;
    if (absent_.at(part)) return found;
    const auto keep = [&](const Violation& violation) {
        found.push_back(violation);
        return false;
    };
    geometry_breaches(part, shapes_[part], placement_[part], 0, false, keep);
    rule_breaches(part, shapes_[part], placement_[part], 0, nullptr, false, keep);
    return found;
}

void Kernel::note_taps_part(std::size_t part) {
    for (const std::size_t index : index_->tap_rules[part]) {
        if (tap_epochs_[index] == epoch_) {
            if (checking_ &&
                taps_met_before_[index] !=
                    static_cast<char>(tap_met(problem_.constraints.taps[index], placement_.size(), nullptr, nullptr)))
                throw LayoutError("layout: a remembered test point stub differs from a full recompute");
            continue;
        }
        taps_met_before_[index] = tap_met(problem_.constraints.taps[index], placement_.size(), nullptr, nullptr);
        tap_epochs_[index] = epoch_;
    }
}

void Kernel::note_taps(const std::vector<Move>& moves) {
    for (const Move& move : moves) note_taps_part(move.part);
}

}
