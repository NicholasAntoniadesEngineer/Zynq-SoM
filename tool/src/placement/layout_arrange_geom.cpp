#include "layout_arrange_internal.hpp"

namespace schgen::layout {
namespace arrange_detail {
namespace {

struct Segment {
    Point a;
    Point b;
    Box box;
    std::size_t net = 0;
};

int orient(Point origin, Point a, Point b) {
    const __int128 cross = static_cast<__int128>(a.x - origin.x) * (b.y - origin.y) -
                           static_cast<__int128>(a.y - origin.y) * (b.x - origin.x);
    return cross > 0 ? 1 : cross < 0 ? -1 : 0;
}

bool on_segment(Point a, Point b, Point p) {
    return p.x >= std::min(a.x, b.x) && p.x <= std::max(a.x, b.x) &&
           p.y >= std::min(a.y, b.y) && p.y <= std::max(a.y, b.y);
}

bool segments_hit(Point a, Point b, Point c, Point d) {
    if (a == c || a == d || b == c || b == d) return false;
    const int o1 = orient(a, b, c), o2 = orient(a, b, d);
    const int o3 = orient(c, d, a), o4 = orient(c, d, b);
    if (o1 != o2 && o3 != o4) return true;
    return (o1 == 0 && on_segment(a, b, c)) || (o2 == 0 && on_segment(a, b, d)) ||
           (o3 == 0 && on_segment(c, d, a)) || (o4 == 0 && on_segment(c, d, b));
}

void append_net_mst_segments(const Kernel& kernel, std::size_t net, std::vector<Point>& points,
                             std::vector<Nm>& best, std::vector<std::size_t>& parent, std::vector<char>& used,
                             std::vector<Segment>& segments) {
    const Problem& problem = kernel.problem();
    points.clear();
    for (const Pin& pin : problem.nets[net].pins) {
        if (kernel.parked(pin.part)) continue;
        const Pose& at = kernel.placement()[pin.part];
        const Variant& variant = problem.footprints[problem.parts[pin.part].footprint].on(at.face);
        points.push_back(placed(variant.pads[pin.pad].centre, at.at, at.turn));
    }
    const std::size_t present = points.size();
    if (present < 2) return;
    if (present == 2) {
        if (points[0] != points[1])
            segments.push_back({points[0], points[1], spanning(points[0], points[1]), net});
        return;
    }
    best.assign(present, std::numeric_limits<Nm>::max());
    parent.assign(present, 0);
    used.assign(present, 0);
    best.front() = 0;
    for (std::size_t step = 0; step < present; ++step) {
        std::size_t pick = present;
        for (std::size_t index = 0; index < present; ++index)
            if (!used[index] && (pick == present || best[index] < best[pick])) pick = index;
        if (pick == present) break;
        used[pick] = 1;
        if (step > 0 && points[parent[pick]] != points[pick])
            segments.push_back({points[parent[pick]], points[pick], spanning(points[parent[pick]], points[pick]), net});
        for (std::size_t index = 0; index < present; ++index) {
            if (used[index]) continue;
            const Nm dx = points[pick].x - points[index].x, dy = points[pick].y - points[index].y;
            const Nm length = (dx < 0 ? -dx : dx) + (dy < 0 ? -dy : dy);
            if (length < best[index]) {
                best[index] = length;
                parent[index] = pick;
            }
        }
    }
}

}

bool rides_the_outline(const Part& part) {
    return part.edge.has_value() || part.corner.has_value();
}

bool pulls_net(const Problem& problem, std::size_t net_idx) {
    const Net& net = problem.nets[net_idx];
    if (net.pull <= 0) return false;
    if (net.category == Category::plane && static_cast<int>(net_idx) == problem.rules.via_net) return false;
    return true;
}

Nm magnitude(Nm value) {
    return value < 0 ? -value : value;
}

Box hull_of(const Kernel& kernel, const std::vector<std::size_t>& members) {
    return hull_at(kernel.problem(), kernel.placement(), members);
}

std::map<std::string, std::vector<std::size_t>> sheet_anchors_of(const Kernel& kernel) {
    const Problem& problem = kernel.problem();
    std::map<std::string, std::vector<std::size_t>> anchors;
    for (std::size_t part = 0; part < problem.parts.size(); ++part)
        if (!kernel.parked(part) && rides_the_outline(problem.parts[part]) &&
            (problem.parts[part].connector || problem.parts[part].edge.has_value()))
            anchors[problem.parts[part].group].push_back(part);
    return anchors;
}

std::vector<Cluster> clusters_of(const Kernel& kernel, bool on_board) {
    const Problem& problem = kernel.problem();
    std::vector<Cluster> clusters;
    for (const auto& unit : bundle(problem).units) {
        const bool held = std::any_of(unit.begin(), unit.end(), [&](std::size_t part) {
            return problem.parts[part].fixed || rides_the_outline(problem.parts[part]);
        });
        if (held) continue;
        std::vector<std::size_t> members;
        for (const std::size_t part : unit)
            if (!on_board || !kernel.parked(part)) members.push_back(part);
        if (members.empty()) continue;
        Cluster cluster;
        cluster.sheet = problem.parts[members.front()].group;
        cluster.name = cluster.sheet + "/" + problem.parts[members.front()].reference;
        cluster.members = members;
        for (const std::size_t part : members)
            cluster.area += area_mm2(gate_at(problem, part, kernel.placement()[part]));
        clusters.push_back(std::move(cluster));
    }
    std::stable_sort(clusters.begin(), clusters.end(),
                     [](const Cluster& a, const Cluster& b) { return a.area > b.area; });
    return clusters;
}

Block as_placed(const Kernel& kernel, const std::vector<std::size_t>& members) {
    Block block;
    block.members = members;
    for (const std::size_t part : members) block.base.push_back(kernel.placement()[part]);
    return block;
}

std::vector<Block> repacked(const Kernel& kernel, const std::vector<const Cluster*>& clusters) {
    const Nm gap = static_cast<Nm>(constants::arrange_gap.value);
    std::vector<const Cluster*> order = clusters;
    std::stable_sort(order.begin(), order.end(), [&](const Cluster* a, const Cluster* b) {
        return hull_of(kernel, a->members).height() > hull_of(kernel, b->members).height();
    });
    std::vector<Box> hulls;
    double total = 0;
    Nm widest = 0;
    for (const Cluster* cluster : order) {
        hulls.push_back(hull_of(kernel, cluster->members));
        total += static_cast<double>(hulls.back().width() + gap) * static_cast<double>(hulls.back().height() + gap);
        widest = std::max(widest, hulls.back().width() + gap);
    }
    std::vector<Block> blocks;
    if (order.size() == 1) {
        blocks.push_back(as_placed(kernel, order.front()->members));
        return blocks;
    }
    std::vector<Nm> widths;
    for (const double shape : block_shapes)
        widths.push_back(std::max(widest, static_cast<Nm>(std::sqrt(total) * shape)));
    std::sort(widths.begin(), widths.end());
    widths.erase(std::unique(widths.begin(), widths.end()), widths.end());
    for (const Nm width : widths) {
        Block block;
        Nm x = 0, y = 0, shelf = 0;
        for (std::size_t index = 0; index < order.size(); ++index) {
            const Nm wide = hulls[index].width() + gap, tall = hulls[index].height() + gap;
            if (x > 0 && x + wide > width) {
                y += shelf;
                x = 0;
                shelf = 0;
            }
            const Point by{x - hulls[index].x0, y - hulls[index].y0};
            for (const std::size_t part : order[index]->members) {
                Pose pose = kernel.placement()[part];
                pose.at = shifted(pose.at, by);
                block.members.push_back(part);
                block.base.push_back(pose);
            }
            x += wide;
            shelf = std::max(shelf, tall);
        }
        blocks.push_back(std::move(block));
    }
    return blocks;
}

std::vector<Option> options_of(const Kernel& kernel, const Block& block, Nm pitch) {
    const Problem& problem = kernel.problem();
    Box hull = gate_at(problem, block.members.front(), block.base.front());
    for (std::size_t index = 0; index < block.members.size(); ++index)
        hull = united(hull, gate_at(problem, block.members[index], block.base[index]));
    const Point pivot{(hull.x0 + hull.x1) / 2 / pitch * pitch, (hull.y0 + hull.y1) / 2 / pitch * pitch};
    std::vector<Option> options;
    for (int quarter = 0; quarter < turn_count; ++quarter) {
        const Turn turn = static_cast<Turn>(quarter);
        Option option;
        std::optional<Box> swept;
        for (std::size_t index = 0; index < block.members.size(); ++index) {
            const std::size_t part = block.members[index];
            const Point arm{block.base[index].at.x - pivot.x, block.base[index].at.y - pivot.y};
            const Pose pose{shifted(pivot, turned(arm, turn)), combined(block.base[index].turn, turn),
                            block.base[index].face};
            const Box box = gate_at(problem, part, pose);
            swept = swept ? united(*swept, box) : box;
            if (pose.face == Face::top && !problem.parts[part].core_exempt) {
                const bool tall = problem.parts[part].height && *problem.parts[part].height > problem.rules.module_clearance;
                option.top_boxes.push_back(
                    tall && problem.rules.tall_module_clearance > 0 ? grown(box, problem.rules.tall_module_clearance) : box);
            }
            option.poses.push_back(pose);
        }
        option.swept = *swept;
        options.push_back(std::move(option));
    }
    return options;
}

void moves_into(const Block& block, const Option& option, Point by, std::vector<Move>& out) {
    out.clear();
    out.reserve(block.members.size());
    for (std::size_t index = 0; index < block.members.size(); ++index) {
        Pose pose = option.poses[index];
        pose.at = shifted(pose.at, by);
        out.push_back({block.members[index], pose});
    }
}

std::vector<Move> moves_of(const Block& block, const Option& option, Point by) {
    std::vector<Move> moves;
    moves_into(block, option, by, moves);
    return moves;
}

std::string refusal(Kernel& kernel, const std::vector<Move>& moves) {
    const Problem& problem = kernel.problem();
    const Snapshot before = kernel.snapshot();
    std::string reason = "its reserved area cannot follow";
    if (kernel.force(moves)) {
        reason = "the block as a whole";
        for (const Move& move : moves)
            if (const auto found = kernel.breach(move.part)) {
                const std::size_t other = found->part == move.part ? found->other : found->part;
                reason = std::string(breach_name(found->kind)) + " against " +
                         (other != move.part && other < problem.parts.size() ? problem.parts[other].reference
                                                                             : std::string("the board"));
                break;
            }
    }
    kernel.restore(before);
    return reason;
}

Box beyond(const Box& outline, const Box& body, Side side) {
    switch (side) {
    case Side::north: return {outline.x0, outline.y0, outline.x1, body.y0};
    case Side::south: return {outline.x0, body.y1, outline.x1, outline.y1};
    case Side::west: return {outline.x0, outline.y0, body.x0, outline.y1};
    case Side::east: break;
    }
    return {body.x1, outline.y0, outline.x1, outline.y1};
}

Box strip_beside(const Box& outline, const Box& body, Side side) {
    switch (side) {
    case Side::north: return {body.x0, outline.y0, body.x1, body.y0};
    case Side::south: return {body.x0, body.y1, body.x1, outline.y1};
    case Side::west: return {outline.x0, body.y0, body.x0, body.y1};
    case Side::east: break;
    }
    return {body.x1, body.y0, outline.x1, body.y1};
}

std::vector<Box> repulsion_rivals(const Kernel& kernel, const std::vector<std::size_t>& members,
                                  const std::string& sheet) {
    const Problem& problem = kernel.problem();
    const auto is_noisy = [](const Part& part) {
        return part.field_source || (part.part_class == PartClass::transistor && part.thermal_hot);
    };
    bool noisy = false, sensitive = false;
    for (const std::size_t part : members) {
        noisy = noisy || is_noisy(problem.parts[part]);
        sensitive = sensitive || problem.parts[part].field_sensitive;
    }
    std::vector<Box> rivals;
    if (!noisy && !sensitive) return rivals;
    for (std::size_t part = 0; part < problem.parts.size(); ++part) {
        if (kernel.parked(part) || problem.parts[part].group == sheet) continue;
        if ((noisy && problem.parts[part].field_sensitive) || (sensitive && is_noisy(problem.parts[part])))
            rivals.push_back(gate_at(problem, part, kernel.placement()[part]));
    }
    return rivals;
}

double repulsion_cost(const Box& swept, const std::vector<Box>& rivals) {
    if (rivals.empty()) return 0;
    const double reach = constants::domain_repulsion_reach.value;
    const double weight = constants::domain_repulsion_weight.value;
    double penalty = 0;
    for (const Box& rival : rivals) {
        const double dist = std::sqrt(static_cast<double>(squared_gap(swept, rival)));
        if (dist < reach) penalty += weight * (reach - dist);
    }
    return penalty;
}

std::size_t ratsnest_crossings(const Kernel& kernel) {
    const Problem& problem = kernel.problem();
    std::vector<Segment> segments;
    std::vector<Point> points;
    std::vector<Nm> best;
    std::vector<std::size_t> parent;
    std::vector<char> used;
    for (std::size_t net = 0; net < problem.nets.size(); ++net) {
        if (problem.nets[net].category == Category::plane || problem.nets[net].pins.size() < 2) continue;
        append_net_mst_segments(kernel, net, points, best, parent, used, segments);
    }
    std::size_t crossings = 0;
    for (std::size_t first = 0; first < segments.size(); ++first) {
        const Segment& s1 = segments[first];
        for (std::size_t second = first + 1; second < segments.size(); ++second) {
            const Segment& s2 = segments[second];
            if (s1.net == s2.net) continue;
            if (s1.box.x1 < s2.box.x0 || s2.box.x1 < s1.box.x0 || s1.box.y1 < s2.box.y0 || s2.box.y1 < s1.box.y0)
                continue;
            if (segments_hit(s1.a, s1.b, s2.a, s2.b)) ++crossings;
        }
    }
    return crossings;
}

std::vector<std::vector<std::size_t>> build_cluster_nets(const Problem& problem, const std::vector<int>& cluster_of,
                                                         std::size_t cluster_count) {
    std::vector<std::vector<std::size_t>> cluster_nets(cluster_count);
    for (std::size_t net_idx = 0; net_idx < problem.nets.size(); ++net_idx) {
        if (!pulls_net(problem, net_idx)) continue;
        const Net& net = problem.nets[net_idx];
        std::vector<std::size_t> touched;
        for (const Pin& pin : net.pins)
            if (cluster_of[pin.part] >= 0) touched.push_back(static_cast<std::size_t>(cluster_of[pin.part]));
        std::sort(touched.begin(), touched.end());
        touched.erase(std::unique(touched.begin(), touched.end()), touched.end());
        for (const std::size_t cluster_idx : touched) cluster_nets[cluster_idx].push_back(net_idx);
    }
    return cluster_nets;
}

Want cluster_want(const Kernel& kernel, const std::vector<Cluster>& clusters, const std::vector<int>& cluster_of,
                  const std::vector<std::vector<std::size_t>>& cluster_nets,
                  const std::map<std::string, std::vector<std::size_t>>& sheet_anchors, std::size_t index) {
    const Problem& problem = kernel.problem();
    Want want;
    for (const std::size_t net_idx : cluster_nets[index]) {
        const Net& net = problem.nets[net_idx];
        std::size_t outside = 0;
        for (const Pin& pin : net.pins)
            if (cluster_of[pin.part] != static_cast<int>(index) && !kernel.parked(pin.part)) ++outside;
        if (outside == 0) continue;
        for (const Pin& pin : net.pins) {
            if (cluster_of[pin.part] == static_cast<int>(index) || kernel.parked(pin.part)) continue;
            const Pose& pose = kernel.placement()[pin.part];
            const Point at =
                placed(problem.footprints[problem.parts[pin.part].footprint].on(pose.face).pads[pin.pad].centre,
                       pose.at, pose.turn);
            const double share = static_cast<double>(net.pull) / static_cast<double>(outside);
            want.x += share * static_cast<double>(at.x);
            want.y += share * static_cast<double>(at.y);
            want.pull += share;
        }
    }
    const auto found_anchors = sheet_anchors.find(clusters[index].sheet);
    if (found_anchors != sheet_anchors.end()) {
        std::size_t present_anchors = 0;
        for (const std::size_t anchor : found_anchors->second)
            if (!kernel.parked(anchor)) ++present_anchors;
        if (present_anchors > 0) {
            const double share = sheet_anchor_pull.value / static_cast<double>(present_anchors);
            for (const std::size_t anchor : found_anchors->second) {
                if (kernel.parked(anchor)) continue;
                const Box box = gate_at(problem, anchor, kernel.placement()[anchor]);
                want.x += share * static_cast<double>(box.x0 + box.x1) / 2;
                want.y += share * static_cast<double>(box.y0 + box.y1) / 2;
                want.pull += share;
            }
        }
    }
    if (want.pull > 0) {
        want.x /= want.pull;
        want.y /= want.pull;
    }
    return want;
}

}

Box held_extent(const Kernel& kernel) {
    const Problem& problem = kernel.problem();
    std::optional<Box> extent = kernel.board().module_body;
    for (std::size_t part = 0; part < problem.parts.size(); ++part) {
        if (arrange_detail::rides_the_outline(problem.parts[part]) || kernel.parked(part)) continue;
        const Box box = gate_at(problem, part, kernel.placement()[part]);
        extent = extent ? united(*extent, box) : box;
    }
    return extent ? *extent : kernel.board().outline();
}

std::string extent_holders(const Kernel& kernel) {
    const Problem& problem = kernel.problem();
    const Box extent = held_extent(kernel);
    std::array<std::string, edge_count> names;
    for (std::size_t part = 0; part < problem.parts.size(); ++part) {
        if (arrange_detail::rides_the_outline(problem.parts[part])) continue;
        const Box box = gate_at(problem, part, kernel.placement()[part]);
        const std::string label = problem.parts[part].reference + (problem.parts[part].fixed ? " (fixed)" : "");
        if (box.y0 == extent.y0) names[0] = label;
        if (box.y1 == extent.y1) names[1] = label;
        if (box.x0 == extent.x0) names[2] = label;
        if (box.x1 == extent.x1) names[3] = label;
    }
    std::string text;
    for (std::size_t index = 0; index < edge_count; ++index)
        text += std::string(index ? ", " : "") + side_name(arrange_detail::sides[index]) + " " +
                (names[index].empty() ? "the module" : names[index]);
    return text;
}

}
