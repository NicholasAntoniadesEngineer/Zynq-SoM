#include "layout_kernel_internal.hpp"

namespace schgen::layout {
namespace {

Box connector_envelope(const Part& item, const Box& gate, const std::optional<Point>& mouth) {
    Box box = gate;
    if (!item.plug_width) return box;
    const bool across_x = !mouth || mouth->y != 0;
    const bool across_y = !mouth || mouth->x != 0;
    if (across_x && *item.plug_width > box.width()) {
        const Nm grow = (*item.plug_width - box.width() + 1) / 2;
        box.x0 -= grow;
        box.x1 += grow;
    }
    if (across_y && *item.plug_width > box.height()) {
        const Nm grow = (*item.plug_width - box.height() + 1) / 2;
        box.y0 -= grow;
        box.y1 += grow;
    }
    return box;
}

Box connector_room(const Part& item, Box box, const std::optional<Point>& mouth, Nm guard) {
    if (!item.access) return box;
    const Nm side = *item.access + guard, front = item.access_front.value_or(0) + guard;
    if (!mouth || mouth->y != 0) {
        box.x0 -= side;
        box.x1 += side;
    }
    if (!mouth || mouth->x != 0) {
        box.y0 -= side;
        box.y1 += side;
    }
    if (mouth) {
        if (mouth->x > 0) box.x1 += front;
        if (mouth->x < 0) box.x0 -= front;
        if (mouth->y > 0) box.y1 += front;
        if (mouth->y < 0) box.y0 -= front;
    }
    return box;
}

bool connector_access_blocked(const Part& first, const Box& first_gate, const Pose& first_pose,
                              const Part& second, const Box& second_gate, const Pose& second_pose, Nm guard) {
    if (!first.access && !second.access && !first.plug_width && !second.plug_width) return false;
    const auto direction = [](const Part& item, const Pose& at) -> std::optional<Point> {
        if (!item.mouth) return std::nullopt;
        return turned(*item.mouth, at.turn);
    };
    const auto first_mouth = direction(first, first_pose), second_mouth = direction(second, second_pose);
    const Box first_box = connector_envelope(first, first_gate, first_mouth);
    const Box second_box = connector_envelope(second, second_gate, second_mouth);
    const auto collides = [](const Box& a, const Box& b) {
        return std::min(a.x1, b.x1) > std::max(a.x0, b.x0) && std::min(a.y1, b.y1) > std::max(a.y0, b.y0);
    };
    return collides(first_box, second_box) ||
           collides(connector_room(first, first_box, first_mouth, guard), second_box) ||
           collides(connector_room(second, second_box, second_mouth, guard), first_box);
}

bool connector_boot_met(const Part& first, const Box& a, const Part& second, const Box& b,
                        Nm cross_x, Nm cross_y, const ConnectorRules& rules, Nm guard) {
    const bool first_boot = first.overmold, second_boot = second.overmold;
    if (!first_boot && !second_boot) return true;
    const Nm width = std::min(a.width(), b.width()), height = std::min(a.height(), b.height());
    const bool same_x = width > 0 && static_cast<double>(cross_x) >= rules.band_share * static_cast<double>(width);
    const bool same_y = height > 0 && static_cast<double>(cross_y) >= rules.band_share * static_cast<double>(height);
    if (same_x == same_y) return true;
    const Nm gap = same_y ? std::max(a.x0, b.x0) - std::min(a.x1, b.x1) : std::max(a.y0, b.y0) - std::min(a.y1, b.y1);
    return gap >= (first_boot && second_boot ? rules.overmold_gap : rules.boot_gap) + guard;
}

}

namespace detail {

bool courts_overlap(const std::vector<Box>& boxes, const std::vector<Disc>& discs,
                    const std::vector<Box>& other_boxes, const std::vector<Disc>& other_discs) {
    for (const auto& box : boxes) {
        for (const auto& other : other_boxes)
            if (overlaps(box, other)) return true;
        for (const auto& other : other_discs)
            if (overlaps(box, other)) return true;
    }
    for (const auto& disc : discs) {
        for (const auto& other : other_boxes)
            if (overlaps(other, disc)) return true;
        for (const auto& other : other_discs)
            if (overlaps(disc, other)) return true;
    }
    return false;
}

bool courts_apart(const std::vector<Box>& boxes, const std::vector<Disc>& discs,
                  const std::vector<Box>& other_boxes, const std::vector<Disc>& other_discs, Nm need) {
    for (const auto& box : boxes) {
        for (const auto& other : other_boxes)
            if (!gap_at_least(box, other, need)) return false;
        for (const auto& other : other_discs)
            if (!gap_at_least(box, other, need)) return false;
    }
    for (const auto& disc : discs) {
        for (const auto& other : other_boxes)
            if (!gap_at_least(other, disc, need)) return false;
        for (const auto& other : other_discs)
            if (!gap_at_least(disc, other, need)) return false;
    }
    return true;
}

Nm named_gap_boxes(const std::vector<Box>& a_boxes, Point a_shift, const std::vector<std::size_t>& a_names,
                   const std::vector<Box>& b_boxes, Point b_shift, const std::vector<std::size_t>& b_names) {
    Nm best = std::numeric_limits<Nm>::max();
    const bool shift_a = a_shift.x != 0 || a_shift.y != 0;
    const bool shift_b = b_shift.x != 0 || b_shift.y != 0;
    const auto scan = [&](const Box& box) {
        if (b_names.empty()) {
            for (const Box& other : b_boxes)
                best = std::min(best, squared_gap(box, shift_b ? shifted(other, b_shift) : other));
        } else {
            for (const std::size_t name : b_names)
                best = std::min(best, squared_gap(box, shift_b ? shifted(b_boxes[name], b_shift) : b_boxes[name]));
        }
    };
    if (a_names.empty()) {
        for (const Box& box : a_boxes) scan(shift_a ? shifted(box, a_shift) : box);
    } else {
        for (const std::size_t name : a_names) scan(shift_a ? shifted(a_boxes[name], a_shift) : a_boxes[name]);
    }
    return best;
}

bool face_pair_met(const Problem& problem, const Board& board, const FacePair& rule, bool first,
                   const Box& part_gate, Face part_face, const Box& peer_gate, Face peer_face, Nm under_margin) {
    const Face owner_face = first ? part_face : peer_face;
    const Face member_face = first ? peer_face : part_face;
    if (owner_face == member_face) return true;
    if (!rule.or_under) return false;
    const bool body = rules::under_region(problem.parts[rule.first].module) == rules::UnderRegion::module_body &&
                      board.module_body.has_value();
    const Box region = body ? *board.module_body : (first ? part_gate : peer_gate);
    const Box cap = first ? peer_gate : part_gate;
    return std::min(cap.x1, region.x1) - std::max(cap.x0, region.x0) > under_margin &&
           std::min(cap.y1, region.y1) - std::max(cap.y0, region.y0) > under_margin;
}

}

Nm Kernel::named_gap(const Shape& anchor, const std::vector<std::size_t>& names, const Shape& member,
                     const std::vector<std::size_t>& member_names) const {
    return detail::named_gap_boxes(anchor.named, Point{0, 0}, names, member.named, Point{0, 0}, member_names);
}

bool Kernel::pad_gap_met(const PadGap& rule, Nm limit, const Shape& anchor, const Shape& member, Nm guard) const {
    const Nm gap = named_gap(anchor, rule.anchor_names, member, rule.member_names);
    return detail::gap_within_sense(rule.sense, limit, gap, guard);
}

bool Kernel::nearest_met(const NearestGap& rule, std::size_t moved, const Shape* shape, const Pose* pose,
                         Nm guard) const {
    const auto shape_of_part = [&](std::size_t part) -> const Shape& {
        return shape && part == moved ? *shape : shapes_[part];
    };
    const auto face_of_part = [&](std::size_t part) {
        return pose && part == moved ? pose->face : placement_[part].face;
    };
    Nm best = std::numeric_limits<Nm>::max();
    bool pending = false;
    for (const std::size_t member : rule.members) {
        if (absent_[member] && !(shape && member == moved)) {
            pending = true;
            continue;
        }
        if (rule.same_face && face_of_part(member) != face_of_part(rule.anchor)) continue;
        best = std::min(best, named_gap(shape_of_part(rule.anchor), rule.anchor_names, shape_of_part(member), {}));
    }
    if (pending && best == std::numeric_limits<Nm>::max()) return true;
    return rule.limit >= guard && best <= squared(rule.limit - guard);
}

bool Kernel::taps_member(std::size_t part, const Reserve& field) const {
    return detail::part_taps_member(problem_, index_->tap_rules[part], part, field);
}

Nm Kernel::tap_allowance(std::size_t mate, const Box& land, const Shape& tap, Face face) const {
    if (!problem_.parts[mate].module) return 0;
    const Point at{(land.x0 + land.x1) / 2, (land.y0 + land.y1) / 2};
    const Nm body = std::max(tap.bound.width(), tap.bound.height());
    Nm allowance = 0;
    const Box safe = grown(board_.outline(), -(problem_.rules.edge_clearance + body));
    const auto out_of = [&](const Box& box) {
        if (at.x <= box.x0 || at.x >= box.x1 || at.y <= box.y0 || at.y >= box.y1) return;
        std::optional<Nm> best;
        const auto offer = [&](bool valid, Nm dist) {
            if (valid) best = best ? std::min(*best, dist) : dist;
        };
        offer(box.x0 >= safe.x0, at.x - box.x0);
        offer(box.x1 <= safe.x1, box.x1 - at.x);
        offer(box.y0 >= safe.y0, at.y - box.y0);
        offer(box.y1 <= safe.y1, box.y1 - at.y);
        const Nm span = best.value_or(std::min(std::min(at.x - box.x0, box.x1 - at.x),
                                               std::min(at.y - box.y0, box.y1 - at.y)));
        allowance = std::max(allowance, span + body);
    };
    if (face == Face::top && board_.module_body)
        out_of(grown(*board_.module_body,
                     module_gap_needed(Nm{0}, problem_.rules.module_stack_height, problem_.rules.module_clearance,
                                       problem_.rules.tall_module_clearance)));
    const bool mate_field = !board_.module_body && face == Face::top && placement_[mate].face == Face::bottom;
    for (std::size_t reserve = 0; reserve < reserve_boxes_.size(); ++reserve) {
        const Reserve& field = problem_.reserves[reserve];
        if ((mate_field || (face == Face::top ? field.top : field.bottom)) &&
            std::find(field.members.begin(), field.members.end(), mate) != field.members.end())
            out_of(reserve_boxes_[reserve]);
    }
    if (mate_field && !shapes_[mate].exits.empty()) {
        Box exits_hull = shapes_[mate].exits.front().hull;
        for (const Exit& exit : shapes_[mate].exits) exits_hull = united(exits_hull, exit.hull);
        out_of(grown(exits_hull, problem_.rules.copper_clearance));
    }
    return allowance;
}

bool Kernel::tap_met(const Tap& rule, std::size_t moved, const Shape* shape, const Pose* pose) const {
    const auto shape_of_part = [&](std::size_t part) -> const Shape& {
        return shape && part == moved ? *shape : shapes_[part];
    };
    const auto present = [&](std::size_t part) { return !absent_[part] || (shape && part == moved); };
    if (!present(rule.part)) return true;
    const Box tap = shape_of_part(rule.part).lands[rule.pad].box;
    const Face face = pose && rule.part == moved ? pose->face : placement_[rule.part].face;
    const auto at = detail::box_middle(tap);
    std::vector<std::pair<double, double>>& points = scratch_middles_;
    std::vector<double>& reach = scratch_reach_;
    points.clear();
    reach.clear();
    for (const Pin& pin : problem_.nets[static_cast<std::size_t>(rule.net)].pins) {
        if (pin.part == rule.part || problem_.parts[pin.part].part_class == PartClass::test_point || !present(pin.part))
            continue;
        const Box land = shape_of_part(pin.part).lands[pin.pad].box;
        if (squared_gap(tap, land) <= squared(rule.limit + tap_allowance(pin.part, land, shape_of_part(rule.part), face)))
            return true;
        points.push_back(detail::box_middle(land));
        reach.push_back(std::hypot(points.back().first - at.first, points.back().second - at.second));
    }
    if (points.empty()) return true;
    for (std::size_t first = 0; first < points.size(); ++first)
        for (std::size_t second = first + 1; second < points.size(); ++second)
            if (reach[first] + reach[second] -
                    std::hypot(points[first].first - points[second].first,
                               points[first].second - points[second].second) <=
                static_cast<double>(rule.limit))
                return true;
    return false;
}

Nm Kernel::tap_room(const Tap& rule) const {
    Nm room = 0;
    for (const Pin& pin : problem_.nets[static_cast<std::size_t>(rule.net)].pins) {
        if (pin.part == rule.part || absent_[pin.part]) continue;
        for (const Face face : {Face::top, Face::bottom})
            room = std::max(room, tap_allowance(pin.part, shapes_[pin.part].lands[pin.pad].box, shapes_[rule.part], face));
    }
    return room;
}

TapFigure Kernel::tap_figure(const Tap& rule) const {
    TapFigure figure;
    figure.met = tap_met(rule, placement_.size(), nullptr, nullptr);
    if (absent_[rule.part]) return figure;
    const Box tap = shapes_[rule.part].lands[rule.pad].box;
    const auto [x, y] = detail::box_middle(tap);
    std::vector<std::pair<double, double>> points;
    for (const Pin& pin : problem_.nets[static_cast<std::size_t>(rule.net)].pins) {
        if (pin.part == rule.part || problem_.parts[pin.part].part_class == PartClass::test_point || absent_[pin.part])
            continue;
        const Box land = shapes_[pin.part].lands[pin.pad].box;
        const double gap = std::sqrt(static_cast<double>(squared_gap(tap, land)));
        if (!figure.stub || gap < *figure.stub) {
            figure.stub = gap;
            figure.allowance = tap_allowance(pin.part, land, shapes_[rule.part], placement_[rule.part].face);
            figure.nearest = pin.part;
        }
        points.push_back(detail::box_middle(land));
    }
    for (std::size_t first = 0; first < points.size(); ++first)
        for (std::size_t second = first + 1; second < points.size(); ++second) {
            const double detour = std::hypot(points[first].first - x, points[first].second - y) +
                                  std::hypot(points[second].first - x, points[second].second - y) -
                                  std::hypot(points[first].first - points[second].first,
                                             points[first].second - points[second].second);
            if (!figure.detour || detour < *figure.detour) figure.detour = detour;
        }
    return figure;
}

Kernel::GroupSummary Kernel::summarise(std::size_t rule_index, bool second, std::size_t moved, const Shape* shape,
                                       const Pose* pose) const {
    const GroupGap& rule = problem_.constraints.group_gaps[rule_index];
    const GroupGapIds& ids = index_->group_gap_ids[rule_index];
    GroupSummary summary;
    if (second && rule.second_is_core) {
        if (!board_.module_core) return summary;
        summary.hull = board_.module_core;
        summary.x = static_cast<double>(summary.hull->x0 + summary.hull->x1) / 2;
        summary.y = static_cast<double>(summary.hull->y0 + summary.hull->y1) / 2;
        summary.count = 1;
        return summary;
    }
    if (second && !ids.has_second) return summary;
    const std::size_t gid = second ? ids.second : ids.first;
    for (const std::size_t part : index_->group_members[gid]) {
        if (absent_[part] && !(shape && part == moved)) continue;
        const Shape& item = shape && part == moved ? *shape : shapes_[part];
        const Point at = pose && part == moved ? pose->at : placement_[part].at;
        if (item.pads) summary.hull = summary.hull ? united(*summary.hull, *item.pads) : *item.pads;
        summary.x += static_cast<double>(at.x);
        summary.y += static_cast<double>(at.y);
        summary.count += 1;
    }
    if (summary.count == 0) return summary;
    summary.x /= summary.count;
    summary.y /= summary.count;
    return summary;
}

std::optional<double> Kernel::group_distance(std::size_t rule_index, std::size_t moved, const Shape* shape,
                                             const Pose* pose) const {
    const GroupGap& rule = problem_.constraints.group_gaps[rule_index];
    const GroupSummary first = summarise(rule_index, false, moved, shape, pose);
    const GroupSummary second = summarise(rule_index, true, moved, shape, pose);
    if (rule.measure == GroupMeasure::hull_gap) {
        if (!first.hull || !second.hull) return std::nullopt;
        return std::sqrt(static_cast<double>(squared_gap(*first.hull, *second.hull)));
    }
    if (first.count == 0 || second.count == 0) return std::nullopt;
    return std::hypot(first.x - second.x, first.y - second.y);
}

bool Kernel::group_gap_met(std::size_t rule_index, std::size_t moved, const Shape* shape, const Pose* pose,
                           Nm guard) const {
    const GroupGap& rule = problem_.constraints.group_gaps[rule_index];
    const GroupSummary first = summarise(rule_index, false, moved, shape, pose);
    const GroupSummary second = summarise(rule_index, true, moved, shape, pose);
    if (rule.measure == GroupMeasure::hull_gap) {
        if (!first.hull || !second.hull) return false;
        const Nm gap = squared_gap(*first.hull, *second.hull);
        return detail::gap_within_sense(rule.sense, rule.limit, gap, guard);
    }
    if (first.count == 0 || second.count == 0) return false;
    const double distance = std::hypot(first.x - second.x, first.y - second.y);
    if (rule.sense == Sense::at_least) return distance >= static_cast<double>(rule.limit + guard);
    return distance <= static_cast<double>(rule.limit - guard);
}

bool Kernel::group_dispersed(std::size_t group_id, std::size_t moved, const Shape* shape) const {
    const auto& members = index_->group_cohesion[group_id];
    if (members.size() <= problem_.rules.dispersion_floor) return false;
    const auto gate_of = [&](std::size_t part) { return shape && part == moved ? shape->gate : shapes_[part].gate; };
    std::optional<Box> hull;
    double total = 0;
    for (const std::size_t part : members) {
        if (absent_[part] && !(shape && part == moved)) continue;
        hull = hull ? united(*hull, gate_of(part)) : gate_of(part);
        total += detail::area_of(gate_of(part));
    }
    return hull && detail::area_of(*hull) > problem_.rules.dispersion_limit * total;
}

std::vector<Margin> Kernel::margins() const {
    std::vector<Margin> out;
    const Constraints& rules = problem_.constraints;
    const auto signed_margin = [](Sense sense, Nm limit, double measured) {
        return sense == Sense::at_most ? static_cast<double>(limit) - measured : measured - static_cast<double>(limit);
    };
    const auto length = [](Nm squared_length) {
        return squared_length == std::numeric_limits<Nm>::max() ? std::numeric_limits<double>::infinity()
                                                                 : std::sqrt(static_cast<double>(squared_length));
    };
    for (std::size_t index = 0; index < rules.pad_gaps.size(); ++index) {
        const auto& rule = rules.pad_gaps[index];
        out.push_back({"pad_gap", rule.source, signed_margin(rule.sense, pad_gap_limit(index),
            length(named_gap(shapes_[rule.anchor], rule.anchor_names, shapes_[rule.member], rule.member_names)))});
    }
    for (const auto& rule : rules.soft_gaps)
        out.push_back({"soft_gap", rule.source, signed_margin(rule.sense, rule.limit,
            length(named_gap(shapes_[rule.anchor], rule.anchor_names, shapes_[rule.member], rule.member_names)))});
    for (const auto& rule : rules.nearest_gaps) {
        Nm best = std::numeric_limits<Nm>::max();
        for (const std::size_t member : rule.members)
            if (!rule.same_face || placement_[member].face == placement_[rule.anchor].face)
                best = std::min(best, named_gap(shapes_[rule.anchor], rule.anchor_names, shapes_[member], {}));
        out.push_back({"nearest_gap", rule.source, signed_margin(Sense::at_most, rule.limit, length(best))});
    }
    for (std::size_t index = 0; index < rules.group_gaps.size(); ++index) {
        const auto& rule = rules.group_gaps[index];
        const auto distance = group_distance(index, placement_.size(), nullptr, nullptr);
        out.push_back({"group_gap", rule.source,
                       distance ? signed_margin(rule.sense, rule.limit, *distance)
                                : -std::numeric_limits<double>::infinity()});
    }
    return out;
}

bool Kernel::edge_met_gate(const Part& item, const Box& gate, const Pose& pose) const {
    const Box outline = board_.outline();
    const std::array<Nm, edge_count> distance{gate.y0 - outline.y0, outline.y1 - gate.y1,
                                              gate.x0 - outline.x0, outline.x1 - gate.x1};
    const std::array<Point, edge_count> outward{Point{0, -1}, Point{0, 1}, Point{-1, 0}, Point{1, 0}};
    const std::array<Nm, edge_count> seat{pose.at.y - outline.y0, outline.y1 - pose.at.y,
                                          pose.at.x - outline.x0, outline.x1 - pose.at.x};
    const auto nearest = static_cast<std::size_t>(std::min_element(distance.begin(), distance.end()) - distance.begin());
    return distance[nearest] <= item.edge->reach &&
           turned(item.edge->mouth_on(pose.face), pose.turn) == outward[nearest] &&
           seat[nearest] == item.edge->seat;
}

bool Kernel::edge_met(const Part& item, const Shape& shape, const Pose& pose) const {
    return edge_met_gate(item, shape.gate, pose);
}

bool Kernel::connectors_met(std::size_t part, const Shape& shape, const Pose& pose, std::size_t other,
                            const Shape& other_shape, Nm guard) const {
    if (!shape.pads || !other_shape.pads) return true;
    const ConnectorRules& rules = problem_.constraints.connectors;
    const Box& a = *shape.pads;
    const Box& b = *other_shape.pads;
    const Nm cross_x = std::min(a.x1, b.x1) - std::max(a.x0, b.x0);
    const Nm cross_y = std::min(a.y1, b.y1) - std::max(a.y0, b.y0);
    if (cross_x > rules.overlap_slack && cross_y > rules.overlap_slack) return false;
    const Part& first = problem_.parts[part];
    const Part& second = problem_.parts[other];
    if (connector_access_blocked(first, shape.gate, pose, second, other_shape.gate, placement_[other], guard))
        return false;
    return connector_boot_met(first, a, second, b, cross_x, cross_y, rules, guard);
}

bool Kernel::plug_blocked(std::size_t owner, const Box& path, Face face, std::size_t other, const Shape& other_shape,
                          Face other_face, Nm guard) const {
    if (face != other_face) return false;
    const std::optional<Nm>& height = problem_.parts[other].height;
    if (height && *height <= problem_.parts[owner].plug->clear_height) return false;
    return overlaps(grown(path, guard), other_shape.gate);
}

}
