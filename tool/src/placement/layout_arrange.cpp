#include "schgen/layout_arrange.hpp"

#include "schgen/layout_construct.hpp"
#include "schgen/layout_sink.hpp"

#include <algorithm>
#include <functional>
#include <chrono>
#include <cmath>
#include <future>
#include <limits>
#include <map>
#include <numeric>
#include <optional>
#include <tuple>

namespace schgen::layout {
namespace {

inline constexpr std::array<Side, edge_count> sides{Side::north, Side::south, Side::west, Side::east};
inline constexpr std::array<double, 3> block_shapes{0.7, 1.0, 1.5};
constexpr NamedConstant sheet_anchor_pull{"sheet_anchor_pull", 0.5, "ratio", "policy",
    "gentle pull weight anchoring an interior cluster toward edge-mounted connectors of its own sheet"};
[[maybe_unused]] constexpr std::array layout_arrange_local_registry{sheet_anchor_pull};

bool rides_the_outline(const Part& part) { return part.edge.has_value() || part.corner.has_value(); }

bool pulls_net(const Problem& problem, std::size_t net_idx) {
    const Net& net = problem.nets[net_idx];
    if (net.pull <= 0) return false;
    if (net.category == Category::plane && static_cast<int>(net_idx) == problem.rules.via_net) return false;
    return true;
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

Nm magnitude(Nm value) { return value < 0 ? -value : value; }

struct Cluster {
    std::string sheet, name;
    std::vector<std::size_t> members;
    double area = 0;
};

struct Block {
    std::vector<std::size_t> members;
    std::vector<Pose> base;
};

struct Option {
    std::vector<Pose> poses;
    std::vector<Box> top_boxes;
    Box swept;
};

struct Seat {
    double rank = 0;
    Nm travel = 0;
    std::size_t option = 0;
    Point by;
};

Box hull_of(const Kernel& kernel, const std::vector<std::size_t>& members) {
    return hull_at(kernel.problem(), kernel.placement(), members);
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
        for (const std::size_t part : members) cluster.area += area_mm2(gate_at(problem, part, kernel.placement()[part]));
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
    std::vector<Box> hulls;
    std::stable_sort(order.begin(), order.end(), [&](const Cluster* a, const Cluster* b) {
        return hull_of(kernel, a->members).height() > hull_of(kernel, b->members).height();
    });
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
                option.top_boxes.push_back(tall && problem.rules.tall_module_clearance > 0 ? grown(box, problem.rules.tall_module_clearance) : box);
            }
            option.poses.push_back(pose);
        }
        option.swept = *swept;
        options.push_back(std::move(option));
    }
    return options;
}

std::vector<Move> moves_of(const Block& block, const Option& option, Point by) {
    std::vector<Move> moves;
    for (std::size_t index = 0; index < block.members.size(); ++index) {
        Pose pose = option.poses[index];
        pose.at = shifted(pose.at, by);
        moves.push_back({block.members[index], pose});
    }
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

std::vector<Box> repulsion_rivals(const Kernel& kernel, const std::vector<std::size_t>& members, const std::string& sheet) {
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
    const auto orient = [](Point origin, Point a, Point b) -> int {
        const __int128 cross = static_cast<__int128>(a.x - origin.x) * (b.y - origin.y) -
                               static_cast<__int128>(a.y - origin.y) * (b.x - origin.x);
        return cross > 0 ? 1 : cross < 0 ? -1 : 0;
    };
    const auto on_segment = [](Point a, Point b, Point p) {
        return p.x >= std::min(a.x, b.x) && p.x <= std::max(a.x, b.x) &&
               p.y >= std::min(a.y, b.y) && p.y <= std::max(a.y, b.y);
    };
    const auto segments_hit = [&](Point a, Point b, Point c, Point d) {
        if (a == c || a == d || b == c || b == d) return false;
        const int o1 = orient(a, b, c), o2 = orient(a, b, d);
        const int o3 = orient(c, d, a), o4 = orient(c, d, b);
        if (o1 != o2 && o3 != o4) return true;
        return (o1 == 0 && on_segment(a, b, c)) || (o2 == 0 && on_segment(a, b, d)) ||
               (o3 == 0 && on_segment(c, d, a)) || (o4 == 0 && on_segment(c, d, b));
    };
    struct Segment {
        Point a, b;
        Box box;
        std::size_t net = 0;
    };
    std::vector<Segment> segments;
    std::vector<Point> points;
    std::vector<Nm> best;
    std::vector<std::size_t> parent;
    std::vector<char> used;
    for (std::size_t net = 0; net < problem.nets.size(); ++net) {
        if (problem.nets[net].category == Category::plane || problem.nets[net].pins.size() < 2) continue;
        points.clear();
        for (const Pin& pin : problem.nets[net].pins) {
            if (kernel.parked(pin.part)) continue;
            const Pose& at = kernel.placement()[pin.part];
            const Variant& variant = problem.footprints[problem.parts[pin.part].footprint].on(at.face);
            points.push_back(placed(variant.pads[pin.pad].centre, at.at, at.turn));
        }
        const std::size_t present = points.size();
        if (present < 2) continue;
        if (present == 2) {
            if (points[0] != points[1])
                segments.push_back({points[0], points[1], spanning(points[0], points[1]), net});
            continue;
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

template <typename Rank>
bool seat_block(Kernel& kernel, const std::vector<Block>& blocks, const Box& within, const Rank& rank,
                bool by_airwire, std::size_t tries, std::string* why,
                Nm pitch = static_cast<Nm>(constants::arrange_pitch.value)) {
    const std::optional<Box> body = kernel.board().module_body;
    std::vector<std::pair<std::size_t, Option>> options;
    for (std::size_t block = 0; block < blocks.size(); ++block)
        for (Option& option : options_of(kernel, blocks[block], pitch)) options.emplace_back(block, std::move(option));
    const auto seat_less = [](const Seat& a, const Seat& b) {
        if (a.rank != b.rank) return a.rank < b.rank;
        if (a.travel != b.travel) return a.travel < b.travel;
        if (a.option != b.option) return a.option < b.option;
        return a.by.x != b.by.x ? a.by.x < b.by.x : a.by.y < b.by.y;
    };
    const auto moves_at = [&](const Seat& seat) {
        return moves_of(blocks[options[seat.option].first], options[seat.option].second, seat.by);
    };
    if (!by_airwire) {
        std::vector<Seat> seats;
        for (std::size_t choice = 0; choice < options.size(); ++choice) {
            const Option& option = options[choice].second;
            const Nm first_x = (within.x0 - option.swept.x0) / pitch, last_x = (within.x1 - option.swept.x1) / pitch;
            const Nm first_y = (within.y0 - option.swept.y0) / pitch, last_y = (within.y1 - option.swept.y1) / pitch;
            for (Nm column = first_x; column <= last_x; ++column)
                for (Nm row = first_y; row <= last_y; ++row) {
                    const Point by{column * pitch, row * pitch};
                    const Box swept = shifted(option.swept, by);
                    if (!inside(swept, within)) continue;
                    const std::optional<double> value = rank(swept);
                    if (!value) continue;
                    if (body && std::any_of(option.top_boxes.begin(), option.top_boxes.end(),
                                            [&](const Box& box) { return overlaps(shifted(box, by), *body); }))
                        continue;
                    seats.push_back({*value, magnitude(by.x) + magnitude(by.y), choice, by});
                }
        }
        const std::size_t limit = std::min(seats.size(), tries);
        if (limit < seats.size())
            std::partial_sort(seats.begin(), seats.begin() + static_cast<std::ptrdiff_t>(limit), seats.end(), seat_less);
        else
            std::sort(seats.begin(), seats.end(), seat_less);
        for (std::size_t index = 0; index < limit; ++index)
            if (kernel.move_many(moves_at(seats[index]))) return true;
        if (why) *why = seats.empty() ? "no room" : refusal(kernel, moves_at(seats.front()));
        return false;
    }
    std::array<std::vector<Seat>, turn_count> by_turn;
    for (std::size_t choice = 0; choice < options.size(); ++choice) {
        const Option& option = options[choice].second;
        auto& bucket = by_turn[choice % static_cast<std::size_t>(turn_count)];
        const Nm first_x = (within.x0 - option.swept.x0) / pitch, last_x = (within.x1 - option.swept.x1) / pitch;
        const Nm first_y = (within.y0 - option.swept.y0) / pitch, last_y = (within.y1 - option.swept.y1) / pitch;
        for (Nm column = first_x; column <= last_x; ++column)
            for (Nm row = first_y; row <= last_y; ++row) {
                const Point by{column * pitch, row * pitch};
                const Box swept = shifted(option.swept, by);
                if (!inside(swept, within)) continue;
                const std::optional<double> value = rank(swept);
                if (!value) continue;
                if (body && std::any_of(option.top_boxes.begin(), option.top_boxes.end(),
                                        [&](const Box& box) { return overlaps(shifted(box, by), *body); }))
                    continue;
                bucket.push_back({*value, magnitude(by.x) + magnitude(by.y), choice, by});
            }
    }
    for (auto& bucket : by_turn) {
        const std::size_t limit = std::min(bucket.size(), tries);
        if (limit < bucket.size())
            std::partial_sort(bucket.begin(), bucket.begin() + static_cast<std::ptrdiff_t>(limit), bucket.end(), seat_less);
        else
            std::sort(bucket.begin(), bucket.end(), seat_less);
    }
    const Snapshot before = kernel.snapshot();
    std::optional<Seat> best;
    Nm best_pulled = 0, best_routed = 0;
    std::size_t legal = 0, tried = 0;
    const std::size_t wanted = static_cast<std::size_t>(constants::arrange_choices.value);
    const std::size_t per_turn = std::max<std::size_t>(1, tries / static_cast<std::size_t>(turn_count));
    std::array<std::size_t, turn_count> cursor{};
    const auto evaluate = [&](const Seat& seat) {
        ++tried;
        if (!kernel.move_many(moves_at(seat))) return false;
        ++legal;
        const Nm pulled = kernel.pulled_length(), routed = kernel.routed_length();
        if (!best || std::tie(pulled, routed) < std::tie(best_pulled, best_routed)) {
            best = seat;
            best_pulled = pulled;
            best_routed = routed;
        }
        kernel.restore(before);
        return true;
    };
    for (std::size_t quarter = 0; quarter < static_cast<std::size_t>(turn_count) && tried < tries; ++quarter) {
        const auto& bucket = by_turn[quarter];
        const std::size_t cap = std::min(bucket.size(), per_turn);
        while (cursor[quarter] < cap && tried < tries)
            if (evaluate(bucket[cursor[quarter]++])) break;
    }
    while (legal < wanted && tried < tries) {
        std::optional<std::size_t> pick;
        for (std::size_t quarter = 0; quarter < static_cast<std::size_t>(turn_count); ++quarter) {
            if (cursor[quarter] >= by_turn[quarter].size()) continue;
            if (!pick || seat_less(by_turn[quarter][cursor[quarter]], by_turn[*pick][cursor[*pick]])) pick = quarter;
        }
        if (!pick) break;
        evaluate(by_turn[*pick][cursor[*pick]++]);
    }
    if (best && kernel.move_many(moves_at(*best))) return true;
    kernel.restore(before);
    if (why) {
        std::optional<Seat> first_seat;
        for (const auto& bucket : by_turn)
            if (!bucket.empty() && (!first_seat || seat_less(bucket.front(), *first_seat))) first_seat = bucket.front();
        *why = !first_seat ? "no room" : refusal(kernel, moves_at(*first_seat));
    }
    return false;
}

Nm make_room(Kernel& kernel, const SqueezeOptions& options, const std::vector<Cluster>& clusters,
             const std::array<bool, edge_count>& kept) {
    const Nm pitch = static_cast<Nm>(constants::arrange_pitch.value);
    const Box outline = kernel.board().outline();
    const Box body = *kernel.board().module_body;
    double leaving = 0, frontage = 0;
    for (std::size_t index = 0; index < edge_count; ++index) {
        const bool lateral = sides[index] == Side::north || sides[index] == Side::south;
        if (kept[index]) {
            frontage += to_mm(lateral ? outline.width() : outline.height());
            continue;
        }
        const Box zone = beyond(outline, body, sides[index]);
        for (const Cluster& cluster : clusters)
            if (overlaps(hull_of(kernel, cluster.members), zone)) leaving += area_mm2(hull_of(kernel, cluster.members));
    }
    if (leaving <= 0 || frontage <= 0) return 0;
    const Nm by = (static_cast<Nm>(leaving * constants::room_factor.value / frontage / to_mm(pitch)) + 1) * pitch;
    for (std::size_t index = 0; index < edge_count; ++index)
        if (kept[index] && !widen(kernel, options, sides[index], by)) return 0;
    return by;
}

ArrangePlan evacuate(Kernel& kernel, const std::vector<Cluster>& clusters, const std::array<bool, edge_count>& kept) {
    const Box outline = kernel.board().outline();
    const Box body = *kernel.board().module_body;
    const Point centre{(body.x0 + body.x1) / 2, (body.y0 + body.y1) / 2};
    ArrangePlan plan;
    std::vector<Box> closed;
    for (std::size_t index = 0; index < edge_count; ++index) {
        if (kept[index]) plan.kept_sides += std::string(plan.kept_sides.empty() ? "" : "+") + side_name(sides[index]);
        else closed.push_back(beyond(outline, body, sides[index]));
    }
    const auto shut = [&](const Box& box) {
        return std::any_of(closed.begin(), closed.end(), [&](const Box& zone) { return overlaps(box, zone); });
    };
    const Problem& problem = kernel.problem();
    const auto sheet_anchors = sheet_anchors_of(kernel);
    std::vector<std::string> order;
    std::map<std::string, std::vector<const Cluster*>> sheets;
    for (const Cluster& cluster : clusters) {
        if (!sheets.count(cluster.sheet)) order.push_back(cluster.sheet);
        sheets[cluster.sheet].push_back(&cluster);
    }
    for (const std::string& sheet : order) {
        const auto& members = sheets[sheet];
        const bool displaced = std::any_of(members.begin(), members.end(), [&](const Cluster* cluster) {
            return shut(hull_of(kernel, cluster->members));
        });
        if (!displaced) continue;
        std::optional<Point> sheet_anchor;
        const auto found_anchors = sheet_anchors.find(sheet);
        if (found_anchors != sheet_anchors.end() && !found_anchors->second.empty()) {
            double ax = 0, ay = 0;
            for (const std::size_t anchor : found_anchors->second) {
                const Box box = gate_at(problem, anchor, kernel.placement()[anchor]);
                ax += static_cast<double>(box.x0 + box.x1) / 2;
                ay += static_cast<double>(box.y0 + box.y1) / 2;
            }
            const double count = static_cast<double>(found_anchors->second.size());
            sheet_anchor = Point{static_cast<Nm>(std::llround(ax / count)), static_cast<Nm>(std::llround(ay / count))};
        }
        const auto near_module = [&](const Box& swept) -> std::optional<double> {
            if (shut(swept)) return std::nullopt;
            const Nm sx = (swept.x0 + swept.x1) / 2, sy = (swept.y0 + swept.y1) / 2;
            const Nm dx = magnitude(sx - centre.x), dy = magnitude(sy - centre.y);
            double cost = to_mm(std::max(dx, dy));
            if (sheet_anchor)
                cost += sheet_anchor_pull.value *
                        to_mm(static_cast<Nm>(std::hypot(static_cast<double>(sx - sheet_anchor->x),
                                                         static_cast<double>(sy - sheet_anchor->y))));
            return cost;
        };
        std::string why;
        if (seat_block(kernel, repacked(kernel, members), outline, near_module, true, static_cast<std::size_t>(constants::arrange_tries.value), &why)) {
            plan.moved += members.size();
            continue;
        }
        bool any_left = false;
        for (const Cluster* cluster : members) {
            if (!shut(hull_of(kernel, cluster->members))) continue;
            if (seat_block(kernel, {as_placed(kernel, cluster->members)}, outline, near_module, true, static_cast<std::size_t>(constants::arrange_tries.value), &why)) {
                ++plan.moved;
                continue;
            }
            if (!any_left) plan.stuck.push_back(cluster->name + " (" + why + ")");
            any_left = true;
        }
    }
    return plan;
}

std::size_t tighten(Kernel& kernel, const std::vector<Cluster>& clusters) {
    const Problem& problem = kernel.problem();
    const Box body = *kernel.board().module_body;
    std::size_t moved = 0;
    for (std::size_t round = 0; round < static_cast<std::size_t>(constants::tighten_rounds.value); ++round) {
        bool improved = false;
        Box extent = held_extent(kernel);
        for (const Cluster& cluster : clusters) {
            const Box bound = hull_of(kernel, cluster.members);
            if (bound.x0 > extent.x0 && bound.x1 < extent.x1 && bound.y0 > extent.y0 && bound.y1 < extent.y1) continue;
            std::vector<char> own(problem.parts.size(), 0);
            for (const std::size_t part : cluster.members) own[part] = 1;
            Box rest = body;
            for (std::size_t part = 0; part < problem.parts.size(); ++part)
                if (!own[part] && !kernel.parked(part) && !rides_the_outline(problem.parts[part]))
                    rest = united(rest, gate_at(problem, part, kernel.placement()[part]));
            const double current = area_mm2(extent);
            const auto smaller = [&](const Box& swept) -> std::optional<double> {
                const double area = area_mm2(united(rest, swept));
                return area < current ? std::optional<double>(area) : std::nullopt;
            };
            if (!seat_block(kernel, {as_placed(kernel, cluster.members)}, extent, smaller, false, static_cast<std::size_t>(constants::arrange_tries.value), nullptr)) continue;
            extent = held_extent(kernel);
            ++moved;
            improved = true;
        }
        if (!improved) break;
    }
    return moved;
}

}

Box held_extent(const Kernel& kernel) {
    const Problem& problem = kernel.problem();
    std::optional<Box> extent = kernel.board().module_body;
    for (std::size_t part = 0; part < problem.parts.size(); ++part) {
        if (rides_the_outline(problem.parts[part]) || kernel.parked(part)) continue;
        const Box box = gate_at(problem, part, kernel.placement()[part]);
        extent = extent ? united(*extent, box) : box;
    }
    return extent ? *extent : kernel.board().outline();
}

bool rehome(Kernel& kernel, const std::vector<std::size_t>& unit) {
    const Problem& problem = kernel.problem();
    std::vector<std::size_t> members;
    for (const std::size_t part : unit)
        if (!kernel.parked(part)) members.push_back(part);
    if (members.empty()) return false;
    const bool held = std::any_of(members.begin(), members.end(), [&](std::size_t part) {
        return problem.parts[part].fixed || rides_the_outline(problem.parts[part]);
    });
    if (held) return false;
    const auto nearest = [](const Box&) -> std::optional<double> { return 0.0; };
    return seat_block(kernel, {as_placed(kernel, members)}, kernel.board().outline(), nearest, true,
                      static_cast<std::size_t>(constants::rehome_tries.value), nullptr,
                      static_cast<Nm>(constants::rehome_pitch.value));
}

std::string extent_holders(const Kernel& kernel) {
    const Problem& problem = kernel.problem();
    const Box extent = held_extent(kernel);
    std::array<std::string, edge_count> names;
    for (std::size_t part = 0; part < problem.parts.size(); ++part) {
        if (rides_the_outline(problem.parts[part])) continue;
        const Box box = gate_at(problem, part, kernel.placement()[part]);
        const std::string label = problem.parts[part].reference + (problem.parts[part].fixed ? " (fixed)" : "");
        if (box.y0 == extent.y0) names[0] = label;
        if (box.y1 == extent.y1) names[1] = label;
        if (box.x0 == extent.x0) names[2] = label;
        if (box.x1 == extent.x1) names[3] = label;
    }
    std::string text;
    for (std::size_t index = 0; index < edge_count; ++index)
        text += std::string(index ? ", " : "") + side_name(sides[index]) + " " +
                (names[index].empty() ? "the module" : names[index]);
    return text;
}

LayReport lay_out(Kernel& kernel) {
    LayReport report;
    const Problem& problem = kernel.problem();
    const Snapshot start = kernel.snapshot();
    std::vector<char> tapped(problem.parts.size(), 0);
    for (const Tap& rule : problem.constraints.taps) tapped[rule.part] = 1;
    std::vector<Cluster> clusters;
    for (Cluster& cluster : clusters_of(kernel, false)) {
        if (!std::all_of(cluster.members.begin(), cluster.members.end(), [&](std::size_t part) { return kernel.releasable(part); })) continue;
        if (std::all_of(cluster.members.begin(), cluster.members.end(), [&](std::size_t part) { return tapped[part] != 0; })) {
            for (const std::size_t part : cluster.members) kernel.park(part);
            report.deferred += cluster.members.size();
            continue;
        }
        clusters.push_back(std::move(cluster));
    }
    for (bool changed = true; changed;) {
        changed = false;
        std::vector<int> home(problem.parts.size(), -1);
        for (std::size_t index = 0; index < clusters.size(); ++index)
            for (const std::size_t part : clusters[index].members) home[part] = static_cast<int>(index);
        std::vector<char> satellite(clusters.size(), 0);
        const auto bound_to = [&](std::size_t anchor, std::size_t member) {
            if (home[member] >= 0 && home[anchor] < 0 && !kernel.parked(anchor)) satellite[static_cast<std::size_t>(home[member])] = 1;
        };
        for (const PadGap& rule : problem.constraints.pad_gaps) bound_to(rule.anchor, rule.member);
        for (const PadGap& rule : problem.constraints.soft_gaps) bound_to(rule.anchor, rule.member);
        for (const NearestGap& rule : problem.constraints.nearest_gaps)
            for (const std::size_t member : rule.members) bound_to(rule.anchor, member);
        for (const NetOrder& rule : problem.constraints.net_orders) bound_to(rule.anchor, rule.lead);
        std::vector<Cluster> kept;
        for (std::size_t index = 0; index < clusters.size(); ++index) {
            if (satellite[index]) changed = true;
            else kept.push_back(std::move(clusters[index]));
        }
        clusters = std::move(kept);
    }
    report.routed_before = kernel.routed_length();
    report.pulled_before = kernel.pulled_length();
    report.clusters = clusters.size();
    if (clusters.empty()) {
        kernel.restore(start);
        return report;
    }
    std::vector<Block> blocks;
    std::vector<int> cluster_of(problem.parts.size(), -1);
    for (std::size_t index = 0; index < clusters.size(); ++index) {
        blocks.push_back(as_placed(kernel, clusters[index].members));
        for (const std::size_t part : clusters[index].members) cluster_of[part] = static_cast<int>(index);
    }
    struct Sheet {
        std::string name;
        std::vector<std::size_t> clusters;
        double pull = 0;
    };
    std::vector<Sheet> sheets;
    std::map<std::string, std::size_t> sheet_index;
    for (std::size_t index = 0; index < clusters.size(); ++index) {
        const auto found = sheet_index.emplace(clusters[index].sheet, sheets.size());
        if (found.second) sheets.push_back({clusters[index].sheet, {}, 0});
        sheets[found.first->second].clusters.push_back(index);
    }
    for (std::size_t net_idx = 0; net_idx < problem.nets.size(); ++net_idx) {
        if (!pulls_net(problem, net_idx)) continue;
        const Net& net = problem.nets[net_idx];
        const bool anchored = std::any_of(net.pins.begin(), net.pins.end(), [&](const Pin& pin) { return cluster_of[pin.part] < 0; });
        if (!anchored) continue;
        std::vector<std::size_t> touched;
        for (const Pin& pin : net.pins)
            if (cluster_of[pin.part] >= 0) touched.push_back(sheet_index.at(clusters[static_cast<std::size_t>(cluster_of[pin.part])].sheet));
        std::sort(touched.begin(), touched.end());
        touched.erase(std::unique(touched.begin(), touched.end()), touched.end());
        for (const std::size_t sheet : touched) sheets[sheet].pull += net.pull;
    }
    std::stable_sort(sheets.begin(), sheets.end(), [](const Sheet& a, const Sheet& b) { return a.pull != b.pull ? a.pull > b.pull : a.name < b.name; });
    const auto sheet_anchors = sheet_anchors_of(kernel);
    for (const Cluster& cluster : clusters)
        for (const std::size_t part : cluster.members) kernel.park(part);
    std::vector<std::vector<std::size_t>> cluster_nets(clusters.size());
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
    struct Want {
        double x = 0, y = 0, pull = 0;
    };
    const auto want_of = [&](std::size_t index) {
        Want want;
        for (const std::size_t net_idx : cluster_nets[index]) {
            const Net& net = problem.nets[net_idx];
            std::size_t present = 0;
            for (const Pin& pin : net.pins)
                if (cluster_of[pin.part] != static_cast<int>(index) && !kernel.parked(pin.part)) ++present;
            if (present == 0) continue;
            for (const Pin& pin : net.pins) {
                if (cluster_of[pin.part] == static_cast<int>(index) || kernel.parked(pin.part)) continue;
                const Pose& pose = kernel.placement()[pin.part];
                const Point at = placed(problem.footprints[problem.parts[pin.part].footprint].on(pose.face).pads[pin.pad].centre, pose.at, pose.turn);
                const double share = static_cast<double>(net.pull) / static_cast<double>(present);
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
    };
    const Box outline = kernel.board().outline();
    const std::optional<Box> body = kernel.board().module_body;
    const Nm coarse = static_cast<Nm>(constants::arrange_pitch.value);
    std::vector<std::optional<std::size_t>> tied_to(clusters.size());
    const auto seat_near = [&](std::size_t index, Want want, bool anywhere, const std::function<bool()>& accept = {}) {
        const Block& block = blocks[index];
        const bool tied = tied_to[index] && !kernel.parked(*tied_to[index]);
        const Nm pitch = tied ? static_cast<Nm>(constants::search_pitch.value) : coarse;
        const Nm reach = static_cast<Nm>(constants::construct_reach.value);
        if (tied) {
            const Point at = kernel.placement()[*tied_to[index]].at;
            want = {static_cast<double>(at.x), static_cast<double>(at.y), want.pull};
        }
        std::vector<Option> options = options_of(kernel, block, pitch);
        if (std::any_of(block.members.begin(), block.members.end(), [&](std::size_t part) { return !problem.parts[part].via_sites.empty(); })) options.resize(1);
        struct Try {
            double away = 0;
            std::size_t option = 0;
            Point by;
        };
        const std::vector<Box> rivals = repulsion_rivals(kernel, block.members, clusters[index].sheet);
        std::vector<Try> tries;
        for (std::size_t choice = 0; choice < options.size(); ++choice) {
            const Option& option = options[choice];
            Nm first_x = (outline.x0 - option.swept.x0) / pitch, last_x = (outline.x1 - option.swept.x1) / pitch;
            Nm first_y = (outline.y0 - option.swept.y0) / pitch, last_y = (outline.y1 - option.swept.y1) / pitch;
            if (tied && !anywhere) {
                const double mid_x = static_cast<double>(option.swept.x0 + option.swept.x1) / 2;
                const double mid_y = static_cast<double>(option.swept.y0 + option.swept.y1) / 2;
                const double span = static_cast<double>(reach);
                first_x = std::max(first_x, static_cast<Nm>(std::floor((want.x - span - mid_x) / static_cast<double>(pitch))) - 1);
                last_x = std::min(last_x, static_cast<Nm>(std::ceil((want.x + span - mid_x) / static_cast<double>(pitch))) + 1);
                first_y = std::max(first_y, static_cast<Nm>(std::floor((want.y - span - mid_y) / static_cast<double>(pitch))) - 1);
                last_y = std::min(last_y, static_cast<Nm>(std::ceil((want.y + span - mid_y) / static_cast<double>(pitch))) + 1);
            }
            for (Nm column = first_x; column <= last_x; ++column)
                for (Nm row = first_y; row <= last_y; ++row) {
                    const Point by{column * pitch, row * pitch};
                    const Box swept = shifted(option.swept, by);
                    if (!inside(swept, outline)) continue;
                    const double dist = std::hypot(static_cast<double>(swept.x0 + swept.x1) / 2 - want.x,
                                                   static_cast<double>(swept.y0 + swept.y1) / 2 - want.y);
                    if (tied && !anywhere && dist > static_cast<double>(reach)) continue;
                    if (body && std::any_of(option.top_boxes.begin(), option.top_boxes.end(), [&](const Box& box) { return overlaps(shifted(box, by), *body); }))
                        continue;
                    tries.push_back({dist + repulsion_cost(swept, rivals), choice, by});
                }
        }
        const auto try_less = [](const Try& a, const Try& b) {
            if (a.away != b.away) return a.away < b.away;
            if (a.option != b.option) return a.option < b.option;
            return a.by.x != b.by.x ? a.by.x < b.by.x : a.by.y < b.by.y;
        };
        const std::size_t limit = anywhere || tied ? tries.size() : std::min(tries.size(), static_cast<std::size_t>(constants::lay_tries.value));
        if (limit < tries.size())
            std::partial_sort(tries.begin(), tries.begin() + static_cast<std::ptrdiff_t>(limit), tries.end(), try_less);
        else
            std::sort(tries.begin(), tries.end(), try_less);
        std::size_t refused = 0;
        for (std::size_t attempt = 0; attempt < limit && refused < static_cast<std::size_t>(constants::lay_follow.value); ++attempt) {
            const std::vector<Move> moves = moves_of(block, options[tries[attempt].option], tries[attempt].by);
            if (!kernel.seat_together(moves)) continue;
            const bool clear = std::none_of(moves.begin(), moves.end(), [&](const Move& move) { return kernel.covers_via_sites(move.part); });
            if (clear && (!accept || accept())) return true;
            if (clear) ++refused;
            for (const Move& move : moves) kernel.park(move.part);
        }
        return false;
    };
    const auto fallback_of = [&](const Sheet& sheet, std::size_t index) {
        const Box home = body ? *body : outline;
        Want want{static_cast<double>(home.x0 + home.x1) / 2, static_cast<double>(home.y0 + home.y1) / 2, 0};
        for (const std::size_t mate : sheet.clusters)
            if (mate != index && !kernel.parked(clusters[mate].members.front())) {
                const Box hull = hull_of(kernel, clusters[mate].members);
                return Want{static_cast<double>(hull.x0 + hull.x1) / 2, static_cast<double>(hull.y0 + hull.y1) / 2, 0};
            }
        return want;
    };
    constexpr int untied = -2, held = -1;
    std::vector<int> leader(clusters.size(), untied);
    const auto tie = [&](std::size_t anchor, std::size_t member) {
        const int mine = cluster_of[member];
        if (mine < 0 || cluster_of[anchor] == mine || leader[static_cast<std::size_t>(mine)] != untied) return;
        leader[static_cast<std::size_t>(mine)] = cluster_of[anchor] < 0 ? held : cluster_of[anchor];
        tied_to[static_cast<std::size_t>(mine)] = anchor;
    };
    for (const PadGap& rule : problem.constraints.pad_gaps) tie(rule.anchor, rule.member);
    for (const PadGap& rule : problem.constraints.soft_gaps) tie(rule.anchor, rule.member);
    for (const NearestGap& rule : problem.constraints.nearest_gaps)
        for (const std::size_t member : rule.members) tie(rule.anchor, member);
    for (const NetOrder& rule : problem.constraints.net_orders) tie(rule.anchor, rule.lead);
    std::vector<std::size_t> order, sheet_of(clusters.size(), 0);
    std::vector<char> listed(clusters.size(), 0);
    const std::function<void(std::size_t)> list = [&](std::size_t index) {
        if (listed[index]) return;
        listed[index] = 1;
        order.push_back(index);
        for (std::size_t follower = 0; follower < clusters.size(); ++follower)
            if (leader[follower] == static_cast<int>(index)) list(follower);
    };
    for (std::size_t sheet = 0; sheet < sheets.size(); ++sheet)
        for (const std::size_t index : sheets[sheet].clusters) sheet_of[index] = sheet;
    for (const Sheet& sheet : sheets)
        for (const std::size_t index : sheet.clusters)
            if (leader[index] == held) list(index);
    for (const Sheet& sheet : sheets)
        for (const std::size_t index : sheet.clusters) list(index);
    const auto gathered = [&](std::size_t index, Want want) {
        std::vector<std::size_t> mates;
        for (const std::size_t mate : sheets[sheet_of[index]].clusters)
            if (mate != index && !kernel.parked(clusters[mate].members.front()))
                mates.insert(mates.end(), clusters[mate].members.begin(), clusters[mate].members.end());
        if (mates.empty()) return want;
        const Box hull = hull_of(kernel, mates);
        const double share = constants::lay_gather.value;
        want.x = want.x * (1 - share) + share * static_cast<double>(hull.x0 + hull.x1) / 2;
        want.y = want.y * (1 - share) + share * static_cast<double>(hull.y0 + hull.y1) / 2;
        return want;
    };
    const auto put_back = [&](std::size_t index) {
        const Block& block = blocks[index];
        std::vector<Move> moves;
        for (std::size_t member = 0; member < block.members.size(); ++member) moves.push_back({block.members[member], block.base[member]});
        return kernel.seat_together(moves);
    };
    const auto waits = [&](std::size_t index) { return kernel.parked(clusters[index].members.front()); };
    const std::function<bool(std::size_t)> followed = [&](std::size_t index) {
        std::vector<std::size_t> placed_now;
        for (std::size_t follower = 0; follower < clusters.size(); ++follower) {
            if (leader[follower] != static_cast<int>(index) || sheet_of[follower] != sheet_of[index] || !waits(follower)) continue;
            if (seat_near(follower, want_of(follower), false, [&] { return followed(follower); })) {
                placed_now.push_back(follower);
                continue;
            }
            for (const std::size_t undo : placed_now)
                for (const std::size_t part : clusters[undo].members)
                    if (!kernel.parked(part)) kernel.park(part);
            return false;
        }
        return true;
    };
    const auto seat_by_plan = [&](std::size_t index) {
        Want want = want_of(index);
        if (want.pull == 0) want = fallback_of(sheets[sheet_of[index]], index);
        else want = gathered(index, want);
        if (seat_near(index, want, false, [&] { return followed(index); })) return true;
        return seat_near(index, want, true, [&] { return followed(index); });
    };
    const Snapshot lifted = kernel.snapshot();
    std::vector<std::size_t> turn(sheets.size());
    std::iota(turn.begin(), turn.end(), std::size_t{0});
    for (std::size_t round = 0; round < static_cast<std::size_t>(constants::lay_rounds.value); ++round) {
    kernel.restore(lifted);
    report.unseated.clear();
    std::vector<std::size_t> failed;
    for (const std::size_t sheet : turn) {
        const Snapshot before = kernel.snapshot();
        bool whole = true;
        for (const bool tied_first : {true, false})
            for (const std::size_t index : order) {
                if (!whole || sheet_of[index] != sheet || !waits(index) || (leader[index] == held) != tied_first) continue;
                if (!seat_by_plan(index)) whole = false;
            }
        if (whole) continue;
        kernel.restore(before);
        bool back = true;
        for (const std::size_t index : sheets[sheet].clusters)
            if (waits(index) && !put_back(index)) back = false;
        if (back) continue;
        kernel.restore(before);
        report.unseated.push_back(sheets[sheet].name + " (no place by plan and its own place is taken)");
        failed.push_back(sheet);
    }
    report.rounds = round + 1;
    if (failed.empty()) break;
    std::vector<std::size_t> next = failed;
    for (const std::size_t sheet : turn)
        if (std::find(failed.begin(), failed.end(), sheet) == failed.end()) next.push_back(sheet);
    if (next == turn) break;
    turn = std::move(next);
    }
    for (std::size_t index = 0; index < clusters.size(); ++index) {
        if (waits(index)) continue;
        const Pose& now = kernel.placement()[clusters[index].members.front()];
        const Pose& was = blocks[index].base.front();
        if (now.at == was.at && now.turn == was.turn && now.face == was.face) ++report.returned;
        else ++report.seated;
    }
    report.routed_after = kernel.routed_length();
    report.pulled_after = kernel.pulled_length();
    report.taken = report.unseated.empty() && report.pulled_after < report.pulled_before;
    if (!report.taken) kernel.restore(start);
    return report;
}

DrawReport draw_in(Kernel& kernel) {
    DrawReport report;
    report.routed_before = kernel.routed_length();
    report.pulled_before = kernel.pulled_length();
    const Problem& problem = kernel.problem();
    const std::vector<Cluster> clusters = clusters_of(kernel, true);
    report.clusters = clusters.size();
    std::vector<int> cluster_of(problem.parts.size(), -1);
    for (std::size_t index = 0; index < clusters.size(); ++index)
        for (const std::size_t part : clusters[index].members) cluster_of[part] = static_cast<int>(index);
    std::vector<std::vector<std::size_t>> cluster_nets(clusters.size());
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
    const auto sheet_anchors = sheet_anchors_of(kernel);
    std::map<std::string, std::vector<std::size_t>> sheet_members;
    for (std::size_t part = 0; part < problem.parts.size(); ++part)
        if (!rides_the_outline(problem.parts[part]) && !problem.parts[part].fixed && problem.parts[part].cohesion_member)
            sheet_members[problem.parts[part].group].push_back(part);
    struct Want {
        double x = 0, y = 0, pull = 0;
    };
    const auto want_of = [&](std::size_t index) {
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
                const Point at = placed(problem.footprints[problem.parts[pin.part].footprint].on(pose.face).pads[pin.pad].centre, pose.at, pose.turn);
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
    };
    const auto away = [](const Box& box, const Want& want) {
        return std::hypot(static_cast<double>(box.x0 + box.x1) / 2 - want.x, static_cast<double>(box.y0 + box.y1) / 2 - want.y);
    };
    for (std::size_t round = 0; round < static_cast<std::size_t>(constants::draw_rounds.value); ++round) {
        std::vector<std::pair<Want, std::size_t>> order;
        for (std::size_t index = 0; index < clusters.size(); ++index) {
            const Want want = want_of(index);
            if (want.pull > 0) order.emplace_back(want, index);
        }
        std::stable_sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.first.pull > b.first.pull; });
        std::size_t moved = 0;
        for (const auto& [stale, index] : order) {
            const Cluster* cluster = &clusters[index];
            const Want want = want_of(index);
            const std::vector<Box> rivals = repulsion_rivals(kernel, cluster->members, cluster->sheet);
            const Box current_hull = hull_of(kernel, cluster->members);
            const double now = away(current_hull, want) + repulsion_cost(current_hull, rivals);
            if (now < constants::draw_slack.value) continue;
            const Nm before = kernel.pulled_length();
            const Snapshot kept = kernel.snapshot();
            const auto found_sheet = sheet_members.find(cluster->sheet);
            const auto extent = [&] {
                if (found_sheet == sheet_members.end() || found_sheet->second.empty()) return 0.0;
                const Box hull = hull_of(kernel, found_sheet->second);
                return static_cast<double>(hull.x1 - hull.x0) * static_cast<double>(hull.y1 - hull.y0);
            };
            const double held = extent();
            const auto rank = [&](const Box& swept) -> std::optional<double> {
                const double then = away(swept, want) + repulsion_cost(swept, rivals);
                if (then >= now) return std::nullopt;
                return then;
            };
            const std::size_t covering = static_cast<std::size_t>(
                std::count_if(cluster->members.begin(), cluster->members.end(), [&](std::size_t part) { return kernel.covers_via_sites(part); }));
            if (seat_block(kernel, {as_placed(kernel, cluster->members)}, kernel.board().outline(), rank, true,
                           static_cast<std::size_t>(constants::draw_tries.value), nullptr) &&
                kernel.pulled_length() < before && extent() <= held &&
                static_cast<std::size_t>(std::count_if(cluster->members.begin(), cluster->members.end(),
                                                       [&](std::size_t part) { return kernel.covers_via_sites(part); })) <= covering)
                ++moved;
            else
                kernel.restore(kept);
        }
        report.moved += moved;
        ++report.rounds;
        if (moved == 0) break;
    }
    report.routed_after = kernel.routed_length();
    report.pulled_after = kernel.pulled_length();
    return report;
}

ArrangeReport arrange(Kernel& kernel, const SqueezeOptions& options, const std::function<bool()>& settle) {
    ArrangeReport report;
    report.before = held_extent(kernel);
    if (!kernel.board().module_body) return report;
    const std::vector<Cluster> clusters = clusters_of(kernel, true);
    report.clusters = clusters.size();
    const Snapshot start = kernel.snapshot();
    struct SqueezedScore {
        double area = 0;
        std::size_t crossings = 0;
        Nm pulled = 0;
    };
    const Problem& problem = kernel.problem();
    std::vector<char> movable(problem.parts.size(), 0);
    for (const Cluster& cluster : clusters)
        for (const std::size_t part : cluster.members) movable[part] = 1;
    const Box outline = kernel.board().outline();
    const Box body = *kernel.board().module_body;
    std::array<bool, edge_count> anchored{};
    for (std::size_t index = 0; index < edge_count; ++index) {
        const Box zone = beyond(outline, body, sides[index]);
        for (std::size_t part = 0; part < problem.parts.size() && !anchored[index]; ++part)
            anchored[index] = !movable[part] && !kernel.parked(part) && !rides_the_outline(problem.parts[part]) &&
                              overlaps(gate_at(problem, part, kernel.placement()[part]), zone);
        if (anchored[index]) report.anchored_sides += std::string(report.anchored_sides.empty() ? "" : ", ") + side_name(sides[index]);
    }
    const auto started = std::chrono::steady_clock::now();
    std::vector<Snapshot> states;
    const std::size_t plans = std::size_t{1} << edge_count;
    for (std::size_t mask = 1; mask < plans; ++mask) {
        std::array<bool, edge_count> kept{};
        bool sound = true;
        for (std::size_t index = 0; index < edge_count; ++index) {
            kept[index] = (mask >> index & 1) != 0;
            sound = sound && (kept[index] || !anchored[index]);
        }
        if (!sound) continue;
        kernel.restore(start);
        const Nm widened = make_room(kernel, options, clusters, kept);
        if (widened == 0) kernel.restore(start);
        ArrangePlan plan = evacuate(kernel, clusters, kept);
        plan.widened = widened;
        plan.tightened = tighten(kernel, clusters);
        plan.span = held_extent(kernel);
        plan.routed = kernel.routed_length();
        plan.pulled = kernel.pulled_length();
        plan.crossings = ratsnest_crossings(kernel);
        report.plans.push_back(std::move(plan));
        states.push_back(kernel.snapshot());
    }
    const auto arranged = std::chrono::steady_clock::now();
    report.plan_seconds = std::chrono::duration<double>(arranged - started).count();
    const bool unchanged = std::all_of(report.plans.begin(), report.plans.end(), [](const ArrangePlan& plan) {
        return plan.moved == 0 && plan.tightened == 0;
    });
    if (unchanged) {
        kernel.restore(start);
        report.holders = extent_holders(kernel);
        return report;
    }
    std::vector<std::size_t> ranked(report.plans.size());
    for (std::size_t index = 0; index < ranked.size(); ++index) ranked[index] = index;
    std::stable_sort(ranked.begin(), ranked.end(), [&](std::size_t a, std::size_t b) {
        return std::make_tuple(area_mm2(report.plans[a].span), report.plans[a].crossings, report.plans[a].pulled) <
               std::make_tuple(area_mm2(report.plans[b].span), report.plans[b].crossings, report.plans[b].pulled);
    });
    const auto score_tuple = [](const SqueezedScore& s) { return std::make_tuple(s.area, s.crossings, s.pulled); };
    const std::size_t skip = ranked.empty() ? 0 : options.plan_skip % ranked.size();
    const std::size_t finalists = std::min(ranked.size(), skip + static_cast<std::size_t>(constants::arrange_finalists.value));
    struct CandidateEval {
        bool valid = false;
        Snapshot settled_state;
        SqueezedScore score{std::numeric_limits<double>::infinity(), std::numeric_limits<std::size_t>::max(),
                            std::numeric_limits<Nm>::max()};
    };
    const auto prepare_eval = [&](const Snapshot& from) -> CandidateEval {
        CandidateEval item;
        kernel.restore(from);
        const bool seated = !settle || settle();
        if (!seated || kernel.parked_count() > 0) return item;
        (void)kernel.routed_length();
        item.valid = true;
        item.settled_state = kernel.snapshot();
        return item;
    };
    std::vector<CandidateEval> evals;
    evals.reserve(1 + (finalists > skip ? finalists - skip : 0));
    evals.push_back(prepare_eval(start));
    for (std::size_t place = skip; place < finalists; ++place)
        evals.push_back(prepare_eval(states[ranked[place]]));
    SqueezeOptions trial_opts = options;
    trial_opts.diagnose_blockers = false;
    trial_opts.workers = 1;
    const std::size_t max_workers = std::max<std::size_t>(
        1, options.workers > 0 ? options.workers : static_cast<std::size_t>(constants::squeeze_workers.value));
    const auto run_squeeze_score = [](Kernel worker, const SqueezeOptions& opts) -> SqueezedScore {
        const SqueezeReport result = squeeze(worker, opts);
        return {to_mm(result.after.width) * to_mm(result.after.height), ratsnest_crossings(worker),
                worker.pulled_length()};
    };
    if (max_workers == 1 || evals.size() <= 1) {
        for (CandidateEval& item : evals) {
            if (!item.valid) continue;
            kernel.restore(item.settled_state);
            const SqueezeReport result = squeeze(kernel, trial_opts);
            item.score = {to_mm(result.after.width) * to_mm(result.after.height), ratsnest_crossings(kernel),
                          kernel.pulled_length()};
        }
    } else {
        for (std::size_t cursor = 0; cursor < evals.size(); cursor += max_workers) {
            const std::size_t batch = std::min(max_workers, evals.size() - cursor);
            std::vector<std::pair<std::size_t, std::future<SqueezedScore>>> futures;
            futures.reserve(batch);
            for (std::size_t j = 0; j < batch; ++j) {
                const std::size_t idx = cursor + j;
                if (!evals[idx].valid) continue;
                kernel.restore(evals[idx].settled_state);
                Kernel worker(kernel);
                futures.emplace_back(idx, std::async(std::launch::async, run_squeeze_score, std::move(worker), trial_opts));
            }
            for (auto& [idx, fut] : futures) evals[idx].score = fut.get();
        }
    }
    SqueezedScore best = evals.front().score;
    report.unarranged = best.area;
    Snapshot kept_state = start;
    for (std::size_t place = skip; place < finalists; ++place) {
        ArrangePlan& plan = report.plans[ranked[place]];
        const SqueezedScore score = evals[1 + (place - skip)].score;
        plan.squeezed = score.area;
        if (!(score_tuple(score) < score_tuple(best))) continue;
        best = score;
        report.chosen = ranked[place] + 1;
        kept_state = states[ranked[place]];
    }
    report.squeeze_seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - arranged).count();
    kernel.restore(kept_state);
    report.holders = extent_holders(kernel);
    return report;
}

}
