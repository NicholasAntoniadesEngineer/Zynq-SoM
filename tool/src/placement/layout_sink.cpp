#include "layout_sink_internal.hpp"

namespace schgen::layout {

std::vector<Point> seat_ring(Nm pitch, Nm reach, Point preferred) {
    std::vector<Point> offsets;
    const Nm count = reach / pitch;
    for (Nm column = -count; column <= count; ++column)
        for (Nm row = -count; row <= count; ++row)
            if (squared(column) + squared(row) <= squared(count)) offsets.push_back({column * pitch, row * pitch});
    std::sort(offsets.begin(), offsets.end(), [&](Point a, Point b) {
        const Nm far_a = squared(a.x) + squared(a.y), far_b = squared(b.x) + squared(b.y);
        if (far_a != far_b) return far_a < far_b;
        const Nm along_a = a.x * preferred.x + a.y * preferred.y, along_b = b.x * preferred.x + b.y * preferred.y;
        if (along_a != along_b) return along_a > along_b;
        return a.x != b.x ? a.x < b.x : a.y < b.y;
    });
    return offsets;
}

bool may_sink(const Problem& problem, const Placement& placement, std::size_t part) {
    const Part& item = problem.parts[part];
    const Footprint& footprint = problem.footprints[item.footprint];
    return !item.fixed && !item.top_only && footprint.flippable && placement[part].face == Face::top;
}

bool crowds_escape(const Problem& problem, const Placement& placement, std::size_t part, const Pose& pose) {
    const Box gate = body_at(problem, part, pose);
    for (std::size_t other = 0; other < problem.parts.size(); ++other) {
        const Part& subject = problem.parts[other];
        if (other == part || !subject.fanout_subject || placement[other].face == pose.face) continue;
        if (!counts_as_crowder(problem.parts[part], subject)) continue;
        const Box body = body_at(problem, other, placement[other]);
        if (!inside(gate, body) && !gap_at_least(gate, body, subject.fanout_need)) return true;
    }
    return false;
}

bool sink_part(Kernel& kernel, std::size_t part, const std::vector<Point>& offsets) {
    const Problem& problem = kernel.problem();
    if (!may_sink(problem, kernel.placement(), part)) return false;
    const Pose from = kernel.placement()[part];
    const bool mounted = problem.parts[part].edge.has_value();
    for (const Point by : offsets)
        for (const Turn turn : {from.turn, combined(from.turn, Turn::half)}) {
            if (turn != from.turn && !mounted) continue;
            const Pose pose{shifted(from.at, by), turn, Face::bottom};
            if (kernel.crowds_escape(part, pose)) continue;
            if (kernel.move(part, pose)) return true;
        }
    return false;
}

bool steps_aside(Kernel& kernel, std::size_t part, const std::vector<Point>& offsets) {
    const Problem& problem = kernel.problem();
    const Pose from = kernel.placement()[part];
    const bool flips = (may_sink(problem, kernel.placement(), part) || from.face == Face::bottom) &&
                       !sink_detail::has_strict_face_tie(problem, part);
    const Face other = from.face == Face::top ? Face::bottom : Face::top;
    const auto try_face = [&](Face face, bool skip_zero_same_turn) {
        for (const Point by : offsets) {
            if (skip_zero_same_turn && by.x == 0 && by.y == 0) continue;
            const Pose pose{shifted(from.at, by), from.turn, face};
            if (!kernel.crowds_escape(part, pose) && kernel.move(part, pose)) return true;
        }
        for (const Point by : offsets)
            for (int quarter = 1; quarter < turn_count; ++quarter) {
                const Pose pose{shifted(from.at, by), combined(from.turn, static_cast<Turn>(quarter)), face};
                if (!kernel.crowds_escape(part, pose) && kernel.move(part, pose)) return true;
            }
        return false;
    };
    return try_face(from.face, true) || (flips && try_face(other, false));
}

bool pair_faced_under(const Problem& problem, const Board& board, std::size_t owner, const Pose& owner_pose,
                      std::size_t member, const Pose& member_pose, bool or_under) {
    if (owner_pose.face == member_pose.face) return true;
    if (!or_under) return false;
    const Box region = sink_detail::under_region_box(problem, board, owner, owner_pose);
    const Box cap = gate_at(problem, member, member_pose);
    return sink_detail::box_in_under_region(cap, region, sink_detail::under_face_margin(problem));
}

namespace sink_detail {

std::vector<Box> named_boxes(const Problem& problem, std::size_t part, const Pose& pose,
                             const std::vector<std::size_t>& names) {
    const Variant& variant = problem.footprints[problem.parts[part].footprint].on(pose.face);
    std::vector<Box> boxes;
    if (names.empty())
        for (const auto& box : variant.name_boxes) boxes.push_back(placed(box, pose.at, pose.turn));
    else
        for (const std::size_t name : names) boxes.push_back(placed(variant.name_boxes[name], pose.at, pose.turn));
    return boxes;
}

std::optional<Point> pin_target_centre(const std::vector<Box>& pins) {
    if (pins.empty()) return std::nullopt;
    Box pin = pins.front();
    for (const auto& box : pins) pin = united(pin, box);
    return Point{(pin.x0 + pin.x1) / 2, (pin.y0 + pin.y1) / 2};
}

Nm under_face_margin(const Problem& problem) {
    return 2 * to_nm(rules::constants::judging_resolution.value) + problem.rules.compare_guard;
}

Box under_region_box(const Problem& problem, const Board& board, std::size_t owner, const Pose& owner_pose) {
    const bool body = rules::under_region(problem.parts[owner].module) == rules::UnderRegion::module_body &&
                      board.module_body.has_value();
    return body ? *board.module_body : gate_at(problem, owner, owner_pose);
}

bool box_in_under_region(const Box& cap, const Box& region, Nm margin) {
    return std::min(cap.x1, region.x1) - std::max(cap.x0, region.x0) > margin &&
           std::min(cap.y1, region.y1) - std::max(cap.y0, region.y0) > margin;
}

std::vector<Box> placed_court_boxes(const Problem& problem, std::size_t part, const Pose& pose) {
    std::vector<Box> boxes;
    const Variant& var = problem.footprints[problem.parts[part].footprint].on(pose.face);
    boxes.reserve(var.court_boxes.size());
    for (const Box& box : var.court_boxes) boxes.push_back(placed(box, pose.at, pose.turn));
    return boxes;
}

bool overlaps_court_boxes(const std::vector<Box>& fixed_boxes, const std::vector<Box>& local_boxes, Point at) {
    for (const Box& fixed_box : fixed_boxes)
        for (const Box& local : local_boxes)
            if (overlaps(fixed_box, shifted(local, at))) return true;
    return false;
}

Nm fast_squared_gap(const std::vector<Box>& anchor_boxes, const std::vector<Box>& local_member_boxes, Point at) {
    Nm best = std::numeric_limits<Nm>::max();
    for (const Box& first : anchor_boxes)
        for (const Box& local : local_member_boxes)
            best = std::min(best, squared_gap(first, shifted(local, at)));
    return best;
}

bool is_path_part(const Problem& problem, std::size_t part) {
    for (const PadGap& rule : problem.constraints.soft_gaps)
        if (rule.path && (rule.anchor == part || rule.member == part)) return true;
    for (const PadGap& rule : problem.constraints.pad_gaps)
        if (rule.path && (rule.anchor == part || rule.member == part)) return true;
    return false;
}

bool has_strict_face_tie(const Problem& problem, std::size_t part) {
    for (const PadGap& rule : problem.constraints.soft_gaps)
        if ((rule.path || (rule.same_face && !rule.or_under)) && (rule.anchor == part || rule.member == part))
            return true;
    for (const PadGap& rule : problem.constraints.pad_gaps)
        if ((rule.path || (rule.same_face && !rule.or_under)) && (rule.anchor == part || rule.member == part))
            return true;
    for (const FacePair& rule : problem.constraints.face_pairs)
        if (!rule.or_under && (rule.first == part || rule.second == part)) return true;
    for (const NearestGap& rule : problem.constraints.nearest_gaps)
        if (rule.same_face &&
            (rule.anchor == part || std::find(rule.members.begin(), rule.members.end(), part) != rule.members.end()))
            return true;
    return false;
}

std::string format_obstacle_tally(const std::map<std::string, std::size_t>& tally) {
    std::vector<std::pair<std::size_t, std::string>> ranked;
    for (const auto& [reason, count] : tally) ranked.emplace_back(count, reason);
    std::sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) {
        return a.first != b.first ? a.first > b.first : a.second < b.second;
    });
    std::string text;
    for (std::size_t index = 0; index < ranked.size() && index < static_cast<std::size_t>(constants::obstacle_rows.value);
         ++index)
        text += "; " + std::to_string(ranked[index].first) + " " + ranked[index].second;
    return text;
}

std::vector<std::size_t> collect_pad_tie_set(const Problem& problem, std::size_t seed,
                                             std::optional<std::size_t> skip_first,
                                             std::optional<std::size_t> skip_second) {
    std::vector<std::size_t> set{seed};
    for (std::size_t index = 0; index < set.size(); ++index) {
        const auto follow = [&](const PadGap& tie) {
            if (tie.anchor != set[index] || problem.parts[tie.member].fixed) return;
            if ((skip_first && tie.member == *skip_first) || (skip_second && tie.member == *skip_second)) return;
            if (std::find(set.begin(), set.end(), tie.member) == set.end()) set.push_back(tie.member);
        };
        for (const PadGap& tie : problem.constraints.pad_gaps) follow(tie);
        for (const PadGap& tie : problem.constraints.soft_gaps) follow(tie);
    }
    return set;
}

bool seat_inside_board_limits(const Problem& problem, const Part& item, const PartLocal& loc, Point at,
                              const Box& outline, const Box& pad_limit, const Box& gate_limit) {
    const Box gate = shifted(loc.gate, at);
    if (loc.has_pads && !inside(shifted(loc.pad_hull, at), pad_limit)) return false;
    if (!item.edge && problem.rules.edge_setback > 0 && !inside(gate, gate_limit)) return false;
    if (!item.edge && !loc.has_pads && !inside(gate, outline)) return false;
    return true;
}

std::array<std::array<PartLocal, turn_count>, 2> build_part_locals(
    const Problem& problem, const Part& part_item, const PadGap& rule, const std::vector<const PadGap*>& sibs,
    const std::optional<std::pair<std::size_t, int>>& ret_pad, bool with_courts) {
    std::array<std::array<PartLocal, turn_count>, 2> locals;
    for (int f = 0; f < 2; ++f) {
        const Face face = f == 0 ? Face::top : Face::bottom;
        const Variant& var = problem.footprints[part_item.footprint].on(face);
        const std::size_t mcount = rule.member_names.empty() ? var.name_boxes.size() : rule.member_names.size();
        for (int t = 0; t < turn_count; ++t) {
            const Turn turn = static_cast<Turn>(t);
            PartLocal& loc = locals[static_cast<std::size_t>(f)][static_cast<std::size_t>(t)];
            loc.gate = turned(var.gate_box, turn);
            if (var.pad_hull) {
                loc.has_pads = true;
                loc.pad_hull = turned(*var.pad_hull, turn);
            }
            if (with_courts) {
                loc.court_boxes.reserve(var.court_boxes.size());
                for (const Box& box : var.court_boxes) loc.court_boxes.push_back(turned(box, turn));
            }
            loc.rule_boxes.reserve(mcount);
            for (std::size_t b = 0; b < mcount; ++b) {
                const std::size_t bi = rule.member_names.empty() ? b : rule.member_names[b];
                loc.rule_boxes.push_back(turned(var.name_boxes[bi], turn));
            }
            loc.sib_boxes.resize(sibs.size());
            for (std::size_t si = 0; si < sibs.size(); ++si) {
                const PadGap* sib = sibs[si];
                const std::size_t sc = sib->member_names.empty() ? var.name_boxes.size() : sib->member_names.size();
                loc.sib_boxes[si].reserve(sc);
                for (std::size_t b = 0; b < sc; ++b) {
                    const std::size_t bi = sib->member_names.empty() ? b : sib->member_names[b];
                    loc.sib_boxes[si].push_back(turned(var.name_boxes[bi], turn));
                }
            }
            if (ret_pad) loc.ret_box = turned(var.pads[ret_pad->first].box, turn);
        }
    }
    return locals;
}

}
}
