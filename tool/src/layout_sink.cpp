#include "schgen/layout_sink.hpp"
#include "schgen/layout_squeeze.hpp"

#include "schgen/roles.hpp"
#include "schgen/rules.hpp"

#include <sstream>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <map>

namespace schgen::layout {
namespace {

constexpr NamedConstant inline_orient_max_pads{"inline_orient_max_pads", 8, "pads", "policy",
    "maximum pad count for in-place flow-through and bypass orientation refinement"};
[[maybe_unused]] constexpr std::array layout_sink_local_registry{inline_orient_max_pads};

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

}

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

namespace {

struct FaceTie {
    std::size_t first = 0, second = 0;
    std::string source;
};

const char* pinned_as(const Problem& problem, std::size_t part) {
    const Part& item = problem.parts[part];
    const Footprint& footprint = problem.footprints[item.footprint];
    if (item.fixed) return "fixed";
    if (item.top_only) return "top-only";
    if (!footprint.flippable) return "unmirrorable";
    if (!mirrors_across_x(footprint)) return "axis-less";
    return nullptr;
}

std::vector<FaceTie> face_ties(const Kernel& kernel, const std::vector<char>& leaves, bool wide) {
    const Problem& problem = kernel.problem();
    std::vector<FaceTie> ties;
    for (const auto& rule : problem.constraints.nearest_gaps)
        if (rule.same_face)
            for (const std::size_t member : rule.members) ties.push_back({rule.anchor, member, rule.source});
    for (const auto& rule : problem.constraints.face_pairs) {
        const bool held = pinned_as(problem, rule.first) || pinned_as(problem, rule.second);
        if (!wide || !rule.or_under || !held) ties.push_back({rule.first, rule.second, rule.source});
    }
    for (const auto& reserve : problem.reserves) {
        std::optional<std::size_t> hub;
        for (const std::size_t member : reserve.members) {
            if (kernel.movable_alone(member) || leaves[member]) continue;
            if (hub) ties.push_back({*hub, member, "copper field " + reserve.source});
            else hub = member;
        }
    }
    return ties;
}

std::string held_by(const Problem& problem, const Placement& placement, const std::vector<std::size_t>& members,
                    const std::vector<FaceTie>& ties) {
    const auto name = [&](std::size_t part) { return problem.parts[part].reference; };
    std::vector<std::size_t> waiting, pinned, sunk;
    for (const std::size_t part : members) {
        if (pinned_as(problem, part)) pinned.push_back(part);
        else if (placement[part].face == Face::bottom) sunk.push_back(part);
        else waiting.push_back(part);
    }
    if (waiting.empty()) return name(members.front()) + ": no part on top is free to change face";
    const std::vector<std::size_t>& holders = pinned.empty() ? sunk : pinned;
    const auto holds = [&](std::size_t part) { return std::find(holders.begin(), holders.end(), part) != holders.end(); };
    struct Step {
        std::size_t from = 0;
        const FaceTie* tie = nullptr;
    };
    std::map<std::size_t, Step> came;
    std::vector<std::size_t> queue{waiting.front()};
    came[waiting.front()] = {};
    std::optional<std::size_t> holder;
    for (std::size_t index = 0; !holder && index < queue.size(); ++index) {
        const std::size_t at = queue[index];
        if (holds(at)) {
            holder = at;
            break;
        }
        for (const FaceTie& tie : ties) {
            if (tie.first != at && tie.second != at) continue;
            const std::size_t next = tie.first == at ? tie.second : tie.first;
            if (came.count(next)) continue;
            came[next] = {at, &tie};
            queue.push_back(next);
        }
    }
    std::string text = name(waiting.front());
    if (waiting.size() > 1) text += " and " + std::to_string(waiting.size() - 1) + " more";
    if (!holder) return text + ": tied to no part that holds a face";
    text += pinned.empty() ? ": on top while " + name(*holder) : ": held on top by " + std::string(pinned_as(problem, *holder)) + " " + name(*holder);
    if (pinned.empty()) {
        if (sunk.size() > 1) text += " and " + std::to_string(sunk.size() - 1) + " more";
        text += " of the same cluster already on the rear";
    }
    std::vector<std::string> chain;
    for (std::size_t at = *holder; came[at].tie; at = came[at].from)
        chain.push_back(came[at].tie->source + " (" + name(came[at].from) + " to " + name(at) + ")");
    for (auto link = chain.rbegin(); link != chain.rend(); ++link)
        text += (link == chain.rbegin() ? "; tied through " : ", then ") + *link;
    return text;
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

}

BalanceReport balance_faces(Kernel& kernel, Nm pitch, Nm reach, BalanceScope scope) {
    const Problem& problem = kernel.problem();
    const bool wide = scope == BalanceScope::anywhere;
    const std::size_t count = problem.parts.size();
    std::vector<char> face_tied(count, 0), leaves(count, 0);
    for (const auto& rule : problem.constraints.nearest_gaps)
        if (rule.same_face) {
            face_tied[rule.anchor] = 1;
            for (const std::size_t member : rule.members) face_tied[member] = 1;
        }
    for (const auto& rule : problem.constraints.face_pairs) face_tied[rule.first] = face_tied[rule.second] = 1;
    for (std::size_t part = 0; part < count; ++part)
        leaves[part] = wide && pinned_as(problem, part) && !face_tied[part] && !kernel.movable_alone(part) &&
                       kernel.releasable(part);
    const std::vector<FaceTie> ties = face_ties(kernel, leaves, wide);
    const auto leavers_of = [&](const std::vector<std::size_t>& members) {
        std::vector<std::size_t> out;
        for (const auto& reserve : problem.reserves) {
            const bool shared = std::any_of(reserve.members.begin(), reserve.members.end(), [&](std::size_t member) {
                return !leaves[member] && !kernel.movable_alone(member) &&
                       std::find(members.begin(), members.end(), member) != members.end();
            });
            if (!shared) continue;
            for (const std::size_t member : reserve.members)
                if (leaves[member] && !kernel.movable_alone(member) && std::find(out.begin(), out.end(), member) == out.end())
                    out.push_back(member);
        }
        return out;
    };
    const auto released = [&](const std::vector<std::size_t>& members) {
        std::size_t freed = 0;
        for (const std::size_t part : leavers_of(members))
            if (kernel.release(part)) ++freed;
        return freed;
    };
    std::vector<std::size_t> parent(count);
    for (std::size_t part = 0; part < count; ++part) parent[part] = part;
    const auto root = [&](std::size_t part) {
        while (parent[part] != part) part = parent[part] = parent[parent[part]];
        return part;
    };
    for (const FaceTie& tie : ties) {
        const std::size_t a = root(tie.first), b = root(tie.second);
        if (a != b) parent[std::max(a, b)] = std::min(a, b);
    }
    std::vector<std::vector<std::size_t>> sets(count);
    for (std::size_t part = 0; part < count; ++part) sets[root(part)].push_back(part);
    BalanceReport report;
    const auto face_area = [&](Face face) {
        double total = 0;
        for (std::size_t part = 0; part < count; ++part)
            if (kernel.placement()[part].face == face) total += area_mm2(gate_at(problem, part, kernel.placement()[part]));
        return total;
    };
    report.top_before = face_area(Face::top);
    report.rear_before = face_area(Face::bottom);
    double top = report.top_before, rear = report.rear_before;
    const auto free_set = [&](const std::vector<std::size_t>& members) {
        return std::none_of(members.begin(), members.end(), [&](std::size_t part) { return pinned_as(problem, part) != nullptr; });
    };
    const auto gain_of = [&](const std::vector<std::size_t>& members) {
        double gain = 0;
        for (const std::size_t part : members) {
            const double area = area_mm2(gate_at(problem, part, kernel.placement()[part]));
            gain += kernel.placement()[part].face == Face::top ? area : -area;
        }
        return gain;
    };
    struct Candidate {
        std::size_t lead = 0;
        double area = 0;
        double score = 0;
    };
    std::vector<Candidate> candidates;
    for (std::size_t lead = 0; lead < count; ++lead) {
        const auto& members = sets[lead];
        if (members.empty()) continue;
        const bool straddles = std::any_of(members.begin(), members.end(), [&](std::size_t part) {
            return kernel.placement()[part].face == Face::bottom;
        });
        if (!free_set(members) || (!wide && straddles)) {
            double area = 0;
            for (const std::size_t part : members)
                if (kernel.placement()[part].face == Face::top && !pinned_as(problem, part))
                    area += area_mm2(gate_at(problem, part, kernel.placement()[part]));
            if (area > 0) report.kept_on_top.emplace_back(area, held_by(problem, kernel.placement(), members, ties));
            continue;
        }
        const double gain = gain_of(members);
        if (gain > 0) {
            double tallest = 0;
            for (const std::size_t part : members) tallest = std::max(tallest, to_mm(problem.parts[part].height.value_or(0)));
            candidates.push_back({lead, gain, gain / (1.0 + tallest)});
        }
    }
    std::stable_sort(candidates.begin(), candidates.end(),
                     [](const Candidate& a, const Candidate& b) { return a.score != b.score ? a.score > b.score : a.area > b.area; });
    report.sets = candidates.size();
    const std::vector<Point> near = seat_ring(pitch, reach, {0, 0});
    const std::vector<Point> far = seat_ring(static_cast<Nm>(constants::far_pitch.value),
                                             static_cast<Nm>(constants::balance_reach.value), {0, 0});
    struct Frame {
        bool about_x = true;
        Turn turn = Turn::none;
    };
    const auto frames_of = [&](const std::vector<std::size_t>& members) {
        std::size_t along_x = 0, along_y = 0;
        for (const std::size_t part : members) {
            const Part& item = problem.parts[part];
            if (!item.edge) continue;
            const Pose& pose = kernel.placement()[part];
            (turned(item.edge->mouth_on(pose.face), pose.turn).x != 0 ? along_x : along_y) += 1;
        }
        std::vector<Frame> frames;
        if (along_x != 0 && along_y != 0) return frames;
        if (along_x != 0 || along_y != 0) {
            frames.push_back({along_x == 0, Turn::none});
            return frames;
        }
        for (const Turn turn : {Turn::none, Turn::quarter})
            for (const bool about_x : {true, false}) frames.push_back({about_x, turn});
        return frames;
    };
    const auto swapped = [&](const std::vector<std::size_t>& members, const Frame& frame) {
        const Box hull = hull_at(problem, kernel.placement(), members);
        const Nm pivot = frame.about_x ? hull.x0 + hull.x1 : hull.y0 + hull.y1;
        const Point centre{(hull.x0 + hull.x1) / 2, (hull.y0 + hull.y1) / 2};
        std::vector<Move> moves;
        for (const std::size_t part : members) {
            const Pose& from = kernel.placement()[part];
            const bool across_x = *mirrors_across_x(problem.footprints[problem.parts[part].footprint]);
            const int back = (turn_count - static_cast<int>(from.turn) + (across_x == frame.about_x ? 0 : 2)) % turn_count;
            const Point at = frame.about_x ? Point{pivot - from.at.x, from.at.y} : Point{from.at.x, pivot - from.at.y};
            const Point arm{at.x - centre.x, at.y - centre.y};
            moves.push_back({part, {shifted(centre, turned(arm, frame.turn)), combined(static_cast<Turn>(back), frame.turn),
                                    opposite(from.face)}});
        }
        return moves;
    };
    const auto crowding = [&](const std::vector<Move>& moves) {
        return std::any_of(moves.begin(), moves.end(), [&](const Move& move) {
            return kernel.crowds_escape(move.part, move.pose);
        });
    };
    std::vector<std::size_t> field_sources;
    for (std::size_t part = 0; part < count; ++part)
        if (problem.parts[part].field_source) field_sources.push_back(part);
    const auto field_shadow = [&](const std::vector<Move>& moves) {
        if (field_sources.empty()) return false;
        std::vector<char> in_set(count, 0);
        for (const Move& move : moves) in_set[move.part] = 1;
        for (const Move& move : moves) {
            const Part& item = problem.parts[move.part];
            const Box gate = gate_at(problem, move.part, move.pose);
            if (item.field_source) {
                for (std::size_t other = 0; other < count; ++other) {
                    if (in_set[other] || kernel.parked(other) || problem.parts[other].field_source) continue;
                    const Pose& other_pose = kernel.placement()[other];
                    if (other_pose.face != move.pose.face && overlaps(gate, gate_at(problem, other, other_pose)))
                        return true;
                }
            } else if (!item.field_sensitive) {
                for (const std::size_t source : field_sources) {
                    if (in_set[source] || kernel.parked(source)) continue;
                    const Pose& source_pose = kernel.placement()[source];
                    if (source_pose.face != move.pose.face && overlaps(gate, gate_at(problem, source, source_pose)))
                        return true;
                }
            }
        }
        return false;
    };
    std::vector<std::size_t> active_guests, active_hosts;
    for (std::size_t part = 0; part < count; ++part) {
        if (opposite_active_guest(problem.parts[part])) active_guests.push_back(part);
        if (opposite_active_host(problem.parts[part])) active_hosts.push_back(part);
    }
    const auto active_shadow = [&](const std::vector<Move>& moves) {
        if (active_guests.empty() || active_hosts.empty()) return false;
        std::vector<char> in_set(count, 0);
        for (const Move& move : moves) in_set[move.part] = 1;
        for (const Move& move : moves) {
            const Part& item = problem.parts[move.part];
            const bool guest = opposite_active_guest(item), host = opposite_active_host(item);
            if (!guest && !host) continue;
            const Box gate = gate_at(problem, move.part, move.pose);
            const auto stacked = [&](const std::vector<std::size_t>& others) {
                for (const std::size_t other : others) {
                    if (other == move.part || in_set[other] || kernel.parked(other)) continue;
                    const Pose& other_pose = kernel.placement()[other];
                    if (other_pose.face != move.pose.face && overlaps(gate, gate_at(problem, other, other_pose))) return true;
                }
                return false;
            };
            if (guest && stacked(active_hosts)) return true;
            if (host && stacked(active_guests)) return true;
        }
        return false;
    };
    const auto in_place = [&](const std::vector<std::size_t>& members, const std::string& lead, std::string& why) {
        const std::vector<Frame> frames = frames_of(members);
        if (frames.empty()) {
            why = lead + ": edge parts face both axes";
            return false;
        }
        const std::vector<Move> mirror = swapped(members, frames.front());
        std::map<std::string, std::size_t> blocked;
        std::size_t sampled = 0;
        bool skipped_shadow = false;
        for (const bool avoid_shadow : {true, false}) {
            if (!avoid_shadow && !skipped_shadow) break;
            for (const Point by : near) {
                std::vector<Move> moves = mirror;
                for (auto& move : moves) move.pose.at = shifted(move.pose.at, by);
                if (crowding(moves)) {
                    if (avoid_shadow) ++blocked["crowds an escape on the other face"];
                    continue;
                }
                if (avoid_shadow && (field_shadow(moves) || active_shadow(moves))) {
                    skipped_shadow = true;
                    continue;
                }
                if (kernel.move_many(moves)) return true;
                if (!avoid_shadow || sampled++ >= static_cast<std::size_t>(constants::balance_samples.value)) continue;
                const Snapshot before = kernel.snapshot();
                if (!kernel.force(moves)) {
                    ++blocked["a copper field that cannot change face"];
                } else {
                    for (const std::size_t part : members)
                        if (const auto found = kernel.breach(part)) {
                            const std::size_t other = found->part == part ? found->other : found->part;
                            const bool peer = other != part && other < count;
                            ++blocked[std::string(breach_name(found->kind)) + " " + problem.parts[part].reference + "/" +
                                      (!peer ? "board"
                                             : problem.parts[other].reference +
                                                   (kernel.placement()[other].face == Face::bottom ? " on the rear" : " on top"))];
                            break;
                        }
                }
                kernel.restore(before);
            }
        }
        std::vector<std::pair<std::size_t, std::string>> ranked;
        for (const auto& [reason, tally] : blocked) ranked.emplace_back(tally, reason);
        std::sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) {
            return a.first != b.first ? a.first > b.first : a.second < b.second;
        });
        why = lead + ": no mirrored seat within reach";
        for (std::size_t index = 0; index < ranked.size() && index < static_cast<std::size_t>(constants::obstacle_rows.value); ++index)
            why += "; " + std::to_string(ranked[index].first) + " " + ranked[index].second;
        return false;
    };
    const auto elsewhere = [&](const std::vector<std::size_t>& members) {
        const std::vector<Frame> frames = frames_of(members);
        bool skipped_shadow = false;
        for (const bool avoid_shadow : {true, false}) {
            if (!avoid_shadow && !skipped_shadow) break;
            for (const std::vector<Point>* ring : {&near, &far})
                for (std::size_t index = 0; index < frames.size(); ++index) {
                    if (ring == &near && index == 0) continue;
                    const std::vector<Move> mirror = swapped(members, frames[index]);
                    for (const Point by : *ring) {
                        std::vector<Move> moves = mirror;
                        for (auto& move : moves) move.pose.at = shifted(move.pose.at, by);
                        if (crowding(moves)) continue;
                        if (avoid_shadow && (field_shadow(moves) || active_shadow(moves))) {
                            skipped_shadow = true;
                            continue;
                        }
                        if (kernel.move_many(moves)) return true;
                    }
                }
        }
        return false;
    };
    const auto with_sets = [&](std::vector<std::size_t> grown, std::vector<char>& taken, std::size_t partner) {
        for (const std::size_t part : sets[root(partner)])
            if (!taken[part]) {
                taken[part] = 1;
                grown.push_back(part);
            }
        return grown;
    };
    const auto contract_set = [&](const std::vector<std::size_t>& members) {
        std::vector<char> taken(count, 0);
        std::vector<std::size_t> grown = members;
        for (const std::size_t part : members) taken[part] = 1;
        for (std::size_t index = 0; index < grown.size(); ++index)
            for (const PadGap& tie : problem.constraints.pad_gaps) {
                if (tie.sense != Sense::at_most || (tie.anchor != grown[index] && tie.member != grown[index])) continue;
                const std::size_t partner = tie.anchor == grown[index] ? tie.member : tie.anchor;
                grown = with_sets(std::move(grown), taken, partner);
            }
        return grown;
    };
    const auto exchange_set = [&](const std::vector<std::size_t>& members, std::string& why) {
        std::vector<std::size_t> grown = members;
        for (std::size_t round = 0; round < static_cast<std::size_t>(constants::exchange_rounds.value); ++round) {
            const std::vector<Frame> frames = frames_of(grown);
            if (frames.empty() || !free_set(grown)) return members;
            std::vector<char> taken(count, 0);
            for (const std::size_t part : grown) taken[part] = 1;
            std::vector<std::size_t> met;
            const Snapshot before = kernel.snapshot();
            if (!kernel.force(swapped(grown, frames.front()))) {
                kernel.restore(before);
                return members;
            }
            for (const std::size_t part : grown)
                if (const auto found = kernel.breach(part)) {
                    const std::size_t other = found->part == part ? found->other : found->part;
                    if (other == part || other >= count) {
                        why = problem.parts[part].reference + " meets " + breach_name(found->kind) + " against the board";
                        kernel.restore(before);
                        return members;
                    }
                    if (!taken[other]) met.push_back(other);
                }
            kernel.restore(before);
            if (met.empty()) return grown;
            for (const std::size_t other : met) {
                if (!free_set(sets[root(other)])) {
                    why = problem.parts[other].reference + " is in the way and its cluster cannot change face";
                    return members;
                }
                grown = with_sets(std::move(grown), taken, other);
            }
            grown = contract_set(grown);
        }
        return grown;
    };
    const auto fits = [&](const std::vector<std::size_t>& members) {
        const double gain = gain_of(members);
        return free_set(members) && gain > 0 && rear + gain <= top - gain;
    };
    for (const auto& candidate : candidates) {
        const auto& members = sets[candidate.lead];
        const std::string lead = problem.parts[candidate.lead].reference;
        const double gain = gain_of(members);
        if (gain <= 0) continue;
        if (rear + gain > top - gain) {
            report.kept_on_top.emplace_back(gain, lead + ": the rear would hold more than the top");
            continue;
        }
        std::string why, wider_why, swap_why;
        std::vector<std::size_t> moved = members;
        const Snapshot entry = kernel.snapshot();
        const std::vector<Pose>& before = entry.placement;
        std::size_t freed = released(members);
        bool flipped = in_place(members, lead, why);
        const std::vector<std::size_t> wider = contract_set(members);
        const bool grew = wider.size() > members.size() && fits(wider) &&
                          (wide || std::all_of(wider.begin(), wider.end(), [&](std::size_t part) {
                              return kernel.placement()[part].face == Face::top;
                          }));
        if (!flipped && grew) {
            freed += released(wider);
            if (in_place(wider, lead + " with the parts its contracts tie to it", wider_why)) {
                flipped = true;
                moved = wider;
            }
        }
        const std::vector<std::size_t>& body = grew ? wider : members;
        if (!flipped && wide && elsewhere(body)) {
            flipped = true;
            moved = body;
            ++report.shifted;
        }
        if (!flipped && wide) {
            const std::vector<std::size_t> grown = exchange_set(body, swap_why);
            if (grown.size() > body.size() && fits(grown)) freed += released(grown);
            if (grown.size() > body.size() && fits(grown) && (in_place(grown, lead, swap_why) || elsewhere(grown))) {
                flipped = true;
                moved = grown;
                ++report.exchanged;
            }
        }
        if (!flipped) {
            kernel.restore(entry);
            if (freed > 0) why += "; " + std::to_string(freed) + " face-bound parts released from its copper field first";
            if (!wider_why.empty()) why += "; " + wider_why;
            if (!why.empty()) {
                std::ostringstream far_text;
                if (wide)
                    far_text << "; no rear seat in any turn within " << to_mm(static_cast<Nm>(constants::balance_reach.value))
                             << " mm";
                why += far_text.str();
                if (!swap_why.empty()) why += "; changing faces with what is under it: " + swap_why;
                report.kept_on_top.emplace_back(gain, why);
            }
            continue;
        }
        double area = 0;
        for (const std::size_t part : moved) {
            const double own = area_mm2(gate_at(problem, part, kernel.placement()[part]));
            if (before[part].face == Face::top) {
                area += own;
                ++report.parts;
            } else {
                area -= own;
                ++report.risen;
            }
        }
        ++report.flipped;
        report.released += freed;
        top -= area;
        rear += area;
    }
    report.top_after = face_area(Face::top);
    report.rear_after = face_area(Face::bottom);
    return report;
}

bool steps_aside(Kernel& kernel, std::size_t part, const std::vector<Point>& offsets) {
    const Problem& problem = kernel.problem();
    const Pose from = kernel.placement()[part];
    const bool flips = (may_sink(problem, kernel.placement(), part) || from.face == Face::bottom) &&
                       !has_strict_face_tie(problem, part);
    const Face other = from.face == Face::top ? Face::bottom : Face::top;
    for (const Point by : offsets) {
        if (by.x == 0 && by.y == 0) continue;
        const Pose pose{shifted(from.at, by), from.turn, from.face};
        if (kernel.crowds_escape(part, pose)) continue;
        if (kernel.move(part, pose)) return true;
    }
    for (const Point by : offsets)
        for (int quarter = 1; quarter < turn_count; ++quarter) {
            const Pose pose{shifted(from.at, by), combined(from.turn, static_cast<Turn>(quarter)), from.face};
            if (kernel.crowds_escape(part, pose)) continue;
            if (kernel.move(part, pose)) return true;
        }
    if (!flips) return false;
    for (const Point by : offsets) {
        const Pose pose{shifted(from.at, by), from.turn, other};
        if (kernel.crowds_escape(part, pose)) continue;
        if (kernel.move(part, pose)) return true;
    }
    for (const Point by : offsets)
        for (int quarter = 1; quarter < turn_count; ++quarter) {
            const Pose pose{shifted(from.at, by), combined(from.turn, static_cast<Turn>(quarter)), other};
            if (kernel.crowds_escape(part, pose)) continue;
            if (kernel.move(part, pose)) return true;
        }
    return false;
}

namespace {

struct Seat {
    Pose pose;
    Nm gap = 0;
    Nm return_gap = 0;
    std::size_t blocked_lanes = 0;
    std::size_t blocked_diff = 0;
    std::size_t blocked_sw = 0;
    Nm sum_gap = 0;
    double sum_euclid = 0.0;
    bool within = false;
    std::size_t under_field = 0;
    double diff_span = 0.0;
    std::size_t same_face_emi = 0;
    std::size_t loop_cross = 0;
    Nm tier = 0;
    std::size_t opposite_active = 0;
    std::size_t blocked_shield = 0;
};

struct PartLocal {
    Box gate{};
    bool has_pads = false;
    Box pad_hull{};
    std::vector<Box> court_boxes;
    std::vector<Box> rule_boxes;
    std::vector<std::vector<Box>> sib_boxes;
    Box ret_box{};
};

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

bool box_in_under_region(const Box& cap, const Box& region, Nm margin) {
    return std::min(cap.x1, region.x1) - std::max(cap.x0, region.x0) > margin &&
           std::min(cap.y1, region.y1) - std::max(cap.y0, region.y0) > margin;
}

Box under_region_box(const Problem& problem, const Board& board, std::size_t owner, const Pose& owner_pose) {
    const bool body = rules::under_region(problem.parts[owner].module) == rules::UnderRegion::module_body &&
                      board.module_body.has_value();
    return body ? *board.module_body : gate_at(problem, owner, owner_pose);
}

int orient_point(Point origin, Point a, Point b) {
    const __int128 cross = static_cast<__int128>(a.x - origin.x) * (b.y - origin.y) -
                           static_cast<__int128>(a.y - origin.y) * (b.x - origin.x);
    return cross > 0 ? 1 : cross < 0 ? -1 : 0;
}

bool point_on_segment(Point a, Point b, Point p) {
    return p.x >= std::min(a.x, b.x) && p.x <= std::max(a.x, b.x) &&
           p.y >= std::min(a.y, b.y) && p.y <= std::max(a.y, b.y);
}

bool segments_hit_pts(Point a, Point b, Point c, Point d) {
    if (a == c || a == d || b == c || b == d) return false;
    const int o1 = orient_point(a, b, c), o2 = orient_point(a, b, d);
    const int o3 = orient_point(c, d, a), o4 = orient_point(c, d, b);
    if (o1 != o2 && o3 != o4) return true;
    return (o1 == 0 && point_on_segment(a, b, c)) || (o2 == 0 && point_on_segment(a, b, d)) ||
           (o3 == 0 && point_on_segment(c, d, a)) || (o4 == 0 && point_on_segment(c, d, b));
}

bool is_local_ic_loop_part(const Problem& problem, std::size_t part) {
    const Part& subject = problem.parts[part];
    if (subject.part_class == PartClass::crystal) {
        std::vector<int> sig_nets;
        for (const int net : subject.pad_nets) {
            if (net == no_net || problem.nets[static_cast<std::size_t>(net)].category != Category::signal) continue;
            if (std::find(sig_nets.begin(), sig_nets.end(), net) == sig_nets.end()) sig_nets.push_back(net);
        }
        return sig_nets.size() == 2;
    }
    if (subject.part_class != PartClass::capacitor && subject.part_class != PartClass::resistor) return false;
    if (subject.pad_nets.size() != 2) return false;
    const int n0 = subject.pad_nets[0], n1 = subject.pad_nets[1];
    if (n0 == no_net || n1 == no_net || n0 == n1) return false;
    return problem.nets[static_cast<std::size_t>(n0)].category == Category::signal &&
           problem.nets[static_cast<std::size_t>(n1)].category == Category::signal;
}

const PadGap* primary_soft_rule(const Problem& problem, std::size_t part) {
    const std::optional<std::size_t> owned =
        part < problem.ownership.size() ? problem.ownership[part].owner : std::nullopt;
    const PadGap* best = nullptr;
    for (const PadGap& rule : problem.constraints.soft_gaps) {
        if (rule.sense != Sense::at_most || rule.path || rule.member != part) continue;
        if (owned && rule.anchor == *owned) {
            if (!best || rule.limit < best->limit) best = &rule;
        }
    }
    if (best) return best;
    for (const PadGap& rule : problem.constraints.soft_gaps) {
        if (rule.sense != Sense::at_most || rule.path || rule.member != part) continue;
        if (!best || rule.limit < best->limit) best = &rule;
    }
    return best;
}

std::tuple<int, int, int> part_priority_rank(const Problem& problem, std::size_t part, const PadGap* rule) {
    const int first = rule && rule->first ? 1 : 0;
    const int source = problem.parts[part].field_source ? 1 : 0;
    const int tier = rule ? static_cast<int>(rule->hot_tier) : 0;
    return {first, source, tier};
}

bool can_evict_settled(const Problem& problem, std::size_t guest, const PadGap* guest_rule, std::size_t blocker) {
    if (blocker == guest) return false;
    const Part& item = problem.parts[blocker];
    if (item.fixed || item.connector || item.field_source || item.fanout_pins > static_cast<int>(constants::small_pins.value))
        return false;
    if (is_path_part(problem, blocker)) return false;
    if (guest_rule && blocker == guest_rule->anchor) return false;
    const PadGap* blocker_rule = primary_soft_rule(problem, blocker);
    if (!blocker_rule) return guest_rule != nullptr;
    if (blocker_rule->first || item.field_source) return false;
    const auto g_rank = part_priority_rank(problem, guest, guest_rule);
    const auto b_rank = part_priority_rank(problem, blocker, blocker_rule);
    if (g_rank > b_rank) return !guest_rule || guest_rule->limit <= blocker_rule->limit;
    if (g_rank == b_rank && guest_rule && guest_rule->limit < blocker_rule->limit) return true;
    return false;
}

std::optional<Probe> evictable_probe(Kernel& kernel, std::size_t guest, const Pose& seat,
                                     const std::vector<char>& settled, bool allow_swap_lower_priority,
                                     const PadGap* guest_rule = nullptr) {
    const Problem& problem = kernel.problem();
    Probe probe = kernel.probe({{guest, seat}});
    if (!probe.placeable || probe.blockers.empty()) return std::nullopt;
    const int small_limit = static_cast<int>(constants::small_pins.value);
    for (const std::size_t blocker : probe.blockers) {
        const Part& item = problem.parts[blocker];
        if (item.fixed || item.connector || item.field_source || item.fanout_pins > small_limit || !kernel.movable_alone(blocker))
            return std::nullopt;
        if (is_path_part(problem, blocker)) return std::nullopt;
        if (guest_rule && blocker == guest_rule->anchor) return std::nullopt;
        if (settled[blocker]) {
            if (!allow_swap_lower_priority || !can_evict_settled(problem, guest, guest_rule, blocker))
                return std::nullopt;
        }
    }
    return probe;
}

bool repack_under_owner(Kernel& kernel, std::size_t blocker, const PadGap& blocker_rule, Nm pitch) {
    const Problem& problem = kernel.problem();
    const Pose& anchor = kernel.placement()[blocker_rule.anchor];
    const std::vector<Box> pins = named_boxes(problem, blocker_rule.anchor, anchor, blocker_rule.anchor_names);
    if (pins.empty()) return false;
    Box pin = pins.front();
    for (const auto& box : pins) pin = united(pin, box);
    const Point target{(pin.x0 + pin.x1) / 2, (pin.y0 + pin.y1) / 2};
    const Pose from = kernel.placement()[blocker];
    const bool flips = may_sink(problem, kernel.placement(), blocker) || from.face == Face::bottom;
    const Nm repack_reach = std::max(blocker_rule.limit, static_cast<Nm>(constants::aside_reach.value));
    const Nm margin = 2 * to_nm(rules::constants::judging_resolution.value) + problem.rules.compare_guard;
    const Box region = under_region_box(problem, kernel.board(), blocker_rule.anchor, anchor);
    const Face under_face = opposite(anchor.face);
    for (const Point by : seat_ring(pitch, repack_reach, {0, 0})) {
        for (const Face face : {under_face, anchor.face}) {
            if (face != from.face && !flips) continue;
            for (int turn = 0; turn < turn_count; ++turn) {
                const Pose pose{shifted(target, by), static_cast<Turn>(turn), face};
                if (face != anchor.face && !box_in_under_region(gate_at(problem, blocker, pose), region, margin))
                    continue;
                if (kernel.crowds_escape(blocker, pose)) continue;
                if (kernel.move(blocker, pose)) return true;
            }
        }
    }
    return false;
}

std::optional<std::pair<std::size_t, int>> plane_return_pad(const Problem& problem, std::size_t part) {
    const auto& nets = problem.parts[part].pad_nets;
    if (nets.size() != 2) return std::nullopt;
    const bool first_plane = nets[0] != no_net && problem.nets[static_cast<std::size_t>(nets[0])].category == Category::plane;
    const bool second_plane = nets[1] != no_net && problem.nets[static_cast<std::size_t>(nets[1])].category == Category::plane;
    if (first_plane == second_plane) return std::nullopt;
    return first_plane ? std::make_pair(std::size_t{0}, nets[0]) : std::make_pair(std::size_t{1}, nets[1]);
}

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

bool apply_evict(Kernel& kernel, std::size_t guest, const Pose& seat, const Probe& probe,
                 const std::vector<char>& settled, const std::vector<Point>& aside, std::size_t& moved_aside,
                 Nm pitch, Nm radius, const PadGap* guest_rule) {
    const Problem& problem = kernel.problem();
    const Box guest_box = gate_at(problem, guest, seat);
    const bool large_guest =
        std::max(guest_box.width(), guest_box.height()) / 2 > static_cast<Nm>(constants::aside_reach.value);
    std::vector<Point> wide_aside;
    const Snapshot before = kernel.snapshot();
    bool sound = kernel.force({{guest, seat}});
    for (std::size_t index = 0; sound && index < probe.blockers.size(); ++index) {
        const std::size_t blocker = probe.blockers[index];
        sound = kernel.movable_alone(blocker) || kernel.release(blocker);
        if (!sound) break;
        const PadGap* blocker_rule = primary_soft_rule(problem, blocker);
        if (settled[blocker] && blocker_rule) {
            std::size_t sub_moved = 0;
            const Nm reseat_radius = std::max(blocker_rule->limit, radius);
            sound = seat_faced(kernel, *blocker_rule, pitch, reseat_radius, false, sub_moved) &&
                    squared_pad_gap(problem, *blocker_rule, kernel.placement()[blocker_rule->anchor],
                                    kernel.placement()[blocker]) <= squared(blocker_rule->limit);
        } else {
            sound = steps_aside(kernel, blocker, aside);
            if (!sound && guest_rule && guest_rule->or_under && blocker_rule &&
                blocker_rule->anchor == guest_rule->anchor && blocker_rule->or_under && pitch > 0)
                sound = repack_under_owner(kernel, blocker, *blocker_rule, pitch);
            if (!sound && large_guest) {
                if (wide_aside.empty())
                    wide_aside = seat_ring(static_cast<Nm>(constants::far_pitch.value),
                                           static_cast<Nm>(constants::wide_reach.value), {0, 0});
                sound = steps_aside(kernel, blocker, wide_aside);
            }
        }
    }
    sound = sound && !kernel.breach(guest);
    for (std::size_t index = 0; sound && index < probe.blockers.size(); ++index)
        sound = !kernel.breach(probe.blockers[index]);
    if (!sound) {
        kernel.restore(before);
        return false;
    }
    moved_aside += probe.blockers.size();
    return true;
}

bool evicts(Kernel& kernel, std::size_t guest, const Pose& seat, const std::vector<char>& settled,
            const std::vector<Point>& aside, std::size_t& moved_aside) {
    const auto probe = evictable_probe(kernel, guest, seat, settled, false, nullptr);
    if (!probe) return false;
    return apply_evict(kernel, guest, seat, *probe, settled, aside, moved_aside,
                       static_cast<Nm>(constants::search_pitch.value),
                       static_cast<Nm>(constants::ring_limit.value), nullptr);
}

struct LocalLoopRef {
    bool active = false;
    std::vector<std::size_t> pads0, pads1;
    std::vector<Point> ic0, ic1;
};

LocalLoopRef local_loop_ref(const Kernel& kernel, std::size_t part) {
    LocalLoopRef ref;
    const Problem& problem = kernel.problem();
    const Part& subject = problem.parts[part];
    int net0 = no_net, net1 = no_net;
    if (subject.part_class == PartClass::crystal) {
        std::vector<int> sig_nets;
        for (const int net : subject.pad_nets) {
            if (net == no_net || problem.nets[static_cast<std::size_t>(net)].category != Category::signal) continue;
            if (std::find(sig_nets.begin(), sig_nets.end(), net) == sig_nets.end()) sig_nets.push_back(net);
        }
        if (sig_nets.size() != 2) return ref;
        net0 = sig_nets[0];
        net1 = sig_nets[1];
    } else if (subject.part_class == PartClass::capacitor || subject.part_class == PartClass::resistor) {
        if (subject.pad_nets.size() != 2) return ref;
        net0 = subject.pad_nets[0];
        net1 = subject.pad_nets[1];
        if (net0 == no_net || net1 == no_net || net0 == net1) return ref;
        if (problem.nets[static_cast<std::size_t>(net0)].category != Category::signal ||
            problem.nets[static_cast<std::size_t>(net1)].category != Category::signal)
            return ref;
    } else {
        return ref;
    }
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
    const auto part_centroid = [&](const std::vector<std::size_t>& pads) -> std::optional<Point> {
        __int128 sx = 0, sy = 0;
        std::size_t cnt = 0;
        for (const std::size_t pad : pads) {
            if (pad >= part_var.pads.size()) continue;
            const Point c = placed(part_var.pads[pad].centre, pose.at, pose.turn);
            sx += c.x;
            sy += c.y;
            ++cnt;
        }
        if (cnt == 0) return std::nullopt;
        return Point{static_cast<Nm>(sx / static_cast<__int128>(cnt)),
                     static_cast<Nm>(sy / static_cast<__int128>(cnt))};
    };
    const auto p0 = part_centroid(ref.pads0);
    const auto p1 = part_centroid(ref.pads1);
    if (!p0 || !p1) return 0;
    const auto nearest_ic = [](const std::vector<Point>& sites, Point from_pt) -> std::optional<Point> {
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
    };
    const auto ic0 = nearest_ic(ref.ic0, *p0);
    const auto ic1 = nearest_ic(ref.ic1, *p1);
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

bool pair_faced_under(const Problem& problem, const Board& board, std::size_t owner, const Pose& owner_pose,
                      std::size_t member, const Pose& member_pose, bool or_under) {
    if (owner_pose.face == member_pose.face) return true;
    if (!or_under) return false;
    const bool body = rules::under_region(problem.parts[owner].module) == rules::UnderRegion::module_body &&
                      board.module_body.has_value();
    const Box region = body ? *board.module_body : gate_at(problem, owner, owner_pose);
    const Box cap = gate_at(problem, member, member_pose);
    const Nm margin = 2 * to_nm(rules::constants::judging_resolution.value) + problem.rules.compare_guard;
    return std::min(cap.x1, region.x1) - std::max(cap.x0, region.x0) > margin &&
           std::min(cap.y1, region.y1) - std::max(cap.y0, region.y0) > margin;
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
    return local_loop_crosses_at(kernel.problem(), local_loop_ref(kernel, part), part, pose);
}

DiffPassiveCrossRef diff_passive_cross_ref(const Kernel& kernel, std::size_t part,
                                           const std::vector<DiffPassiveCouple>& couples) {
    DiffPassiveCrossRef ref;
    const Problem& problem = kernel.problem();
    const auto nearest_pad_pt = [&](std::size_t host, std::size_t net, Point to_pt) -> std::optional<Point> {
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
    };
    const auto build_side = [&](std::size_t partner, std::size_t self_pad, std::size_t partner_pad,
                                std::size_t self_net, std::size_t partner_net) {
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
            const auto host_self = nearest_pad_pt(h, self_net, partner_pt);
            const auto host_partner = nearest_pad_pt(h, partner_net, partner_pt);
            if (host_self && host_partner) side.host_pairs.emplace_back(*host_self, *host_partner);
        }
        if (!side.host_pairs.empty()) ref.sides.push_back(std::move(side));
    };
    for (const DiffPassiveCouple& couple : couples) {
        if (couple.first != part && couple.second != part) continue;
        const bool is_first = couple.first == part;
        const std::size_t partner = is_first ? couple.second : couple.first;
        if (kernel.parked(partner)) continue;
        const std::size_t self_pad = is_first ? couple.first_pad : couple.second_pad;
        const std::size_t partner_pad = is_first ? couple.second_pad : couple.first_pad;
        const std::size_t self_net = is_first ? couple.first_net : couple.second_net;
        const std::size_t partner_net = is_first ? couple.second_net : couple.first_net;
        build_side(partner, self_pad, partner_pad, self_net, partner_net);
        if (couple.other_nets && self_pad < 2 && partner_pad < 2) {
            const std::size_t self_other = is_first ? couple.other_nets->first : couple.other_nets->second;
            const std::size_t partner_other = is_first ? couple.other_nets->second : couple.other_nets->first;
            build_side(partner, 1 - self_pad, 1 - partner_pad, self_other, partner_other);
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
            if (segments_hit_pts(self_pt, host_self, side.partner_pt, host_partner)) ++crosses;
    }
    return crosses;
}

ConnectorShieldRef connector_shield_ref(const Problem& problem, std::size_t anchor, const Pose& anchor_pose,
                                        std::size_t member) {
    ConnectorShieldRef ref;
    if (anchor == member) return ref;
    const Part& owner = problem.parts[anchor];
    if (!owner.connector && !owner.edge.has_value() && owner.part_class != PartClass::connector &&
        owner.part_class != PartClass::header)
        return ref;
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
    Nm max_sig_drill = 0;
    Nm max_sig_dim = 0;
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
        __int128 sx = 0, sy = 0;
        std::size_t cnt = 0;
        for (const std::size_t pad : link.member_pads) {
            if (pad >= var.pads.size()) continue;
            const Point pt = placed(var.pads[pad].centre, member_pose.at, member_pose.turn);
            sx += pt.x;
            sy += pt.y;
            ++cnt;
        }
        if (cnt == 0) continue;
        const Point p_member{static_cast<Nm>(sx / static_cast<__int128>(cnt)),
                             static_cast<Nm>(sy / static_cast<__int128>(cnt))};
        std::optional<Point> p_anchor;
        double best_d = std::numeric_limits<double>::infinity();
        for (const Point& apt : link.anchor_pts) {
            const double d = std::hypot(static_cast<double>(apt.x - p_member.x), static_cast<double>(apt.y - p_member.y));
            if (d < best_d) {
                best_d = d;
                p_anchor = apt;
            }
        }
        if (!p_anchor) continue;
        if (std::any_of(ref.shield_boxes.begin(), ref.shield_boxes.end(),
                        [&](const Box& sb) { return segment_hits_box(p_member, *p_anchor, sb); }))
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
            if (peer == member || kernel.parked(peer)) continue;
            const Part& owner = problem.parts[peer];
            if (!owner.connector && !owner.edge.has_value() && owner.part_class != PartClass::connector &&
                owner.part_class != PartClass::header)
                continue;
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

std::vector<SwCorridor> diff_pair_corridors(const Kernel& kernel, std::size_t owner, Pose anchor, std::size_t part) {
    return diff_pair_corridors(kernel, owner, anchor, part, diff_pair_nets(kernel.problem()));
}

std::vector<SwCorridor> diff_pair_corridors(const Kernel& kernel, std::size_t owner, Pose anchor, std::size_t part,
                                            const std::vector<std::pair<std::size_t, std::size_t>>& pairs) {
    std::vector<SwCorridor> corridors;
    const Problem& problem = kernel.problem();
    if (pairs.empty()) return corridors;
    const Part& owner_part = problem.parts[owner];
    const auto& member_nets = problem.parts[part].pad_nets;
    const Variant& variant = problem.footprints[owner_part.footprint].on(anchor.face);
    const Box body = body_at(problem, owner, anchor);
    const Nm body_cx = body.x0 + body.x1, body_cy = body.y0 + body.y1;
    const Nm depth = static_cast<Nm>(constants::diff_corridor_depth.value);
    const Nm margin = static_cast<Nm>(constants::diff_corridor_margin.value);
    for (const auto& [net_p, net_n] : pairs) {
        if (std::find(member_nets.begin(), member_nets.end(), static_cast<int>(net_p)) != member_nets.end() ||
            std::find(member_nets.begin(), member_nets.end(), static_cast<int>(net_n)) != member_nets.end())
            continue;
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
        if (!span || !has_p || !has_n) continue;
        const Point owner_centre{(span->x0 + span->x1) / 2, (span->y0 + span->y1) / 2};
        std::vector<std::size_t> partners;
        for (const Pin& pin : problem.nets[net_p].pins) {
            const std::size_t peer = pin.part;
            if (peer == owner || peer == part || problem.parts[peer].part_class == PartClass::test_point) continue;
            if (std::find(partners.begin(), partners.end(), peer) != partners.end()) continue;
            const auto& pnets = problem.parts[peer].pad_nets;
            if (std::find(pnets.begin(), pnets.end(), static_cast<int>(net_n)) != pnets.end())
                partners.push_back(peer);
        }
        bool need_stub = partners.empty();
        for (const std::size_t peer : partners) {
            if (kernel.parked(peer)) {
                need_stub = true;
                continue;
            }
            const Pose peer_pose = kernel.placement()[peer];
            const Part& peer_part = problem.parts[peer];
            const Variant& peer_var = problem.footprints[peer_part.footprint].on(peer_pose.face);
            std::optional<Box> peer_span;
            for (std::size_t pad = 0; pad < peer_var.pads.size(); ++pad) {
                const int net = peer_part.pad_nets[pad];
                if (net != static_cast<int>(net_p) && net != static_cast<int>(net_n)) continue;
                const Box box = placed(peer_var.pads[pad].copper(), peer_pose.at, peer_pose.turn);
                peer_span = peer_span ? united(*peer_span, box) : box;
            }
            if (!peer_span) continue;
            const Point peer_centre{(peer_span->x0 + peer_span->x1) / 2, (peer_span->y0 + peer_span->y1) / 2};
            const Nm dx = peer_centre.x - owner_centre.x;
            const Nm dy = peer_centre.y - owner_centre.y;
            const Nm abs_dx = dx < 0 ? -dx : dx;
            const Nm abs_dy = dy < 0 ? -dy : dy;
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
        if (!need_stub) continue;
        Point dir{0, 0};
        if (owner_part.edge) {
            const Point out = turned(owner_part.edge->mouth_on(anchor.face), anchor.turn);
            dir = {-out.x, -out.y};
        } else {
            const Nm dx = (span->x0 + span->x1) - body_cx, dy = (span->y0 + span->y1) - body_cy;
            const Nm abs_dx = dx < 0 ? -dx : dx, abs_dy = dy < 0 ? -dy : dy;
            if (abs_dx == 0 && abs_dy == 0) continue;
            if (abs_dx >= abs_dy) dir = {dx > 0 ? 1 : -1, 0};
            else dir = {0, dy > 0 ? 1 : -1};
        }
        if (dir.x != 0) {
            const Point tip{dir.x > 0 ? span->x1 + depth : span->x0 - depth, owner_centre.y};
            corridors.push_back({owner_centre, tip, span->height() / 2 + margin});
        } else if (dir.y != 0) {
            const Point tip{owner_centre.x, dir.y > 0 ? span->y1 + depth : span->y0 - depth};
            corridors.push_back({owner_centre, tip, span->width() / 2 + margin});
        }
    }
    return corridors;
}

std::vector<SwCorridor> sw_node_corridors(const Kernel& kernel, std::size_t owner, Pose anchor, std::size_t part) {
    std::vector<SwCorridor> corridors;
    const Problem& problem = kernel.problem();
    const Part& owner_part = problem.parts[owner];
    if (owner_part.field_source || problem.parts[part].field_source) return corridors;
    const auto& member_nets = problem.parts[part].pad_nets;
    const Variant& owner_var = problem.footprints[owner_part.footprint].on(anchor.face);
    const Box owner_body = body_at(problem, owner, anchor);
    const Nm body_cx = owner_body.x0 + owner_body.x1;
    const Nm body_cy = owner_body.y0 + owner_body.y1;
    const Nm margin = static_cast<Nm>(constants::sw_corridor_margin.value);
    const Nm depth = static_cast<Nm>(constants::sw_corridor_depth.value);
    const std::size_t max_parts = static_cast<std::size_t>(constants::sw_node_max_parts.value);
    std::vector<int> checked_nets;
    for (const int net_id : owner_part.pad_nets) {
        if (net_id == no_net) continue;
        if (std::find(checked_nets.begin(), checked_nets.end(), net_id) != checked_nets.end()) continue;
        checked_nets.push_back(net_id);
        const Net& net = problem.nets[static_cast<std::size_t>(net_id)];
        if (net.category == Category::plane) continue;
        if (std::find(member_nets.begin(), member_nets.end(), net_id) != member_nets.end()) continue;
        std::vector<std::size_t> non_tp;
        std::vector<std::size_t> inductors;
        for (const Pin& pin : net.pins) {
            if (problem.parts[pin.part].part_class == PartClass::test_point) continue;
            if (std::find(non_tp.begin(), non_tp.end(), pin.part) == non_tp.end()) non_tp.push_back(pin.part);
            if (pin.part != owner && problem.parts[pin.part].field_source &&
                std::find(inductors.begin(), inductors.end(), pin.part) == inductors.end())
                inductors.push_back(pin.part);
        }
        if (inductors.empty() || non_tp.size() < 2 || non_tp.size() > max_parts) continue;
        std::optional<Box> owner_span;
        for (std::size_t pad = 0; pad < owner_var.pads.size(); ++pad) {
            if (owner_part.pad_nets[pad] != net_id) continue;
            const Box box = placed(owner_var.pads[pad].copper(), anchor.at, anchor.turn);
            owner_span = owner_span ? united(*owner_span, box) : box;
        }
        if (!owner_span) continue;
        const Point owner_centre{(owner_span->x0 + owner_span->x1) / 2, (owner_span->y0 + owner_span->y1) / 2};
        for (const std::size_t ind : inductors) {
            if (kernel.parked(ind)) {
                const Nm dx = (owner_span->x0 + owner_span->x1) - body_cx;
                const Nm dy = (owner_span->y0 + owner_span->y1) - body_cy;
                const Nm abs_dx = dx < 0 ? -dx : dx;
                const Nm abs_dy = dy < 0 ? -dy : dy;
                if (abs_dx == 0 && abs_dy == 0) continue;
                const Point dir = abs_dx >= abs_dy ? Point{dx > 0 ? 1 : -1, 0} : Point{0, dy > 0 ? 1 : -1};
                const Point tip{owner_centre.x + dir.x * depth, owner_centre.y + dir.y * depth};
                corridors.push_back({owner_centre, tip, margin});
                continue;
            }
            const Pose ind_pose = kernel.placement()[ind];
            if (ind_pose.face != anchor.face) continue;
            const Part& ind_part = problem.parts[ind];
            const Variant& ind_var = problem.footprints[ind_part.footprint].on(ind_pose.face);
            std::optional<Box> ind_span;
            for (std::size_t pad = 0; pad < ind_var.pads.size(); ++pad) {
                if (ind_part.pad_nets[pad] != net_id) continue;
                const Box box = placed(ind_var.pads[pad].copper(), ind_pose.at, ind_pose.turn);
                ind_span = ind_span ? united(*ind_span, box) : box;
            }
            if (!ind_span) continue;
            const Point ind_centre{(ind_span->x0 + ind_span->x1) / 2, (ind_span->y0 + ind_span->y1) / 2};
            corridors.push_back({owner_centre, ind_centre, margin});
        }
    }
    return corridors;
}

std::size_t blocked_sw_corridors(const Problem& problem, std::size_t part, const Pose& pose, Face owner_face,
                                 const std::vector<SwCorridor>& corridors) {
    if (pose.face != owner_face || corridors.empty()) return 0;
    const Box gate = gate_at(problem, part, pose);
    std::size_t blocked = 0;
    for (const SwCorridor& corridor : corridors)
        if (segment_hits_box(corridor.from, corridor.to, grown(gate, corridor.half_width))) ++blocked;
    return blocked;
}

bool seat_first(Kernel& kernel, const NetOrder& rule, Nm pitch) {
    const Problem& problem = kernel.problem();
    const Pose anchor = kernel.placement()[rule.anchor];
    const std::vector<Box> pins = named_boxes(problem, rule.anchor, anchor, rule.anchor_names);
    if (pins.empty()) return false;
    Box pin = pins.front();
    for (const auto& box : pins) pin = united(pin, box);
    const Point target{(pin.x0 + pin.x1) / 2, (pin.y0 + pin.y1) / 2};
    const std::vector<Point> ring = seat_ring(pitch, static_cast<Nm>(constants::ring_limit.value), {0, 0});
    const std::vector<Point> far_ring = seat_ring(static_cast<Nm>(constants::far_pitch.value), static_cast<Nm>(constants::wide_reach.value), {0, 0});
    const auto gap_of = [&](std::size_t part, const Pose& pose) {
        return squared_net_gap(problem, rule.anchor, anchor, rule.anchor_names, part, pose, rule.net);
    };
    const ConnectorShieldRef shield_ref = connector_shield_ref(problem, rule.anchor, anchor, rule.lead);
    std::vector<Seat> seats;
    const Pose lead_from = kernel.placement()[rule.lead];
    for (const Point by : ring)
        for (int turn = 0; turn < turn_count; ++turn) {
            const Pose pose{shifted(target, by), static_cast<Turn>(turn), lead_from.face};
            Seat s{pose, gap_of(rule.lead, pose)};
            s.blocked_shield = connector_shield_hits(problem, shield_ref, rule.lead, pose);
            seats.push_back(s);
        }
    std::stable_sort(seats.begin(), seats.end(), [](const Seat& a, const Seat& b) {
        if (a.blocked_shield != b.blocked_shield) return a.blocked_shield < b.blocked_shield;
        return a.gap < b.gap;
    });
    const auto carried_back = [&](std::size_t rival, const Pose& from, double beyond) {
        std::vector<std::size_t> set{rival};
        for (std::size_t index = 0; index < set.size(); ++index) {
            const auto follow = [&](const PadGap& tie) {
                if (tie.anchor == set[index] && tie.member != rule.lead && tie.member != rule.anchor &&
                    !problem.parts[tie.member].fixed && std::find(set.begin(), set.end(), tie.member) == set.end())
                    set.push_back(tie.member);
            };
            for (const PadGap& tie : problem.constraints.pad_gaps) follow(tie);
            for (const PadGap& tie : problem.constraints.soft_gaps) follow(tie);
        }
        if (set.size() == 1) return false;
        for (const std::vector<Point>* offsets : {&ring, &far_ring})
            for (const Point by : *offsets) {
                Pose pose = from;
                pose.at = shifted(from.at, by);
                if (gap_of(rival, pose) <= beyond || kernel.crowds_escape(rival, pose)) continue;
                std::vector<Move> moves{{rival, pose}};
                for (std::size_t index = 1; index < set.size(); ++index) {
                    Pose with = kernel.placement()[set[index]];
                    with.at = shifted(with.at, by);
                    moves.push_back({set[index], with});
                }
                const Snapshot held = kernel.snapshot();
                if (kernel.force(moves) &&
                    std::none_of(set.begin(), set.end(), [&](std::size_t member) { return kernel.breach(member).has_value(); }))
                    return true;
                kernel.restore(held);
            }
        return false;
    };
    const auto settle = [&](const Seat& seat, bool clearing) {
        const Snapshot before = kernel.snapshot();
        std::size_t stepped = 0;
        if (clearing ? !evicts(kernel, rule.lead, seat.pose, std::vector<char>(problem.parts.size(), 0),
                               seat_ring(pitch, static_cast<Nm>(constants::aside_reach.value), {0, 0}), stepped)
                     : !kernel.force({{rule.lead, seat.pose}}))
            return false;
        bool sound = true;
        for (const std::size_t rival : rule.rivals) {
            const Pose from = kernel.placement()[rival];
            if (gap_of(rival, from) > seat.gap) continue;
            if (problem.parts[rival].fixed) {
                sound = false;
                break;
            }
            bool moved = false;
            const bool flips = may_sink(problem, kernel.placement(), rival) || from.face == Face::bottom;
            const Face other = from.face == Face::top ? Face::bottom : Face::top;
            for (const std::vector<Point>* offsets : {&ring, &far_ring}) {
              for (const Point by : *offsets) {
                for (const Face face : {from.face, other}) {
                    if (face != from.face && !flips) continue;
                    for (int turn = 0; turn < turn_count && !moved; ++turn) {
                        const Pose pose{shifted(from.at, by), static_cast<Turn>(turn), face};
                        if (gap_of(rival, pose) <= seat.gap || kernel.crowds_escape(rival, pose))
                            continue;
                        moved = kernel.move(rival, pose);
                    }
                    if (moved) break;
                }
                if (moved) break;
              }
              if (moved) break;
            }
            if (!moved) moved = carried_back(rival, from, seat.gap);
            if (!moved) {
                sound = false;
                break;
            }
        }
        if (sound && !kernel.breach(rule.lead) && net_order_met(problem, rule, kernel.placement(), rule.lead, nullptr))
            return true;
        kernel.restore(before);
        return false;
        };
    std::size_t tries = 0;
    for (const Seat& seat : seats) {
        if (tries >= static_cast<std::size_t>(constants::order_tries.value)) break;
        if (kernel.crowds_escape(rule.lead, seat.pose)) continue;
        const Probe probe = kernel.probe({{rule.lead, seat.pose}});
        if (!probe.placeable || std::any_of(probe.blockers.begin(), probe.blockers.end(), [&](std::size_t blocker) {
                return std::find(rule.rivals.begin(), rule.rivals.end(), blocker) == rule.rivals.end();
            }))
            continue;
        ++tries;
        if (settle(seat, false)) return true;
    }
    if (settle({lead_from, gap_of(rule.lead, lead_from)}, false)) return true;
    std::size_t cleared = 0;
    for (const Seat& seat : seats) {
        if (cleared >= static_cast<std::size_t>(constants::evict_tries.value)) break;
        if (kernel.crowds_escape(rule.lead, seat.pose)) continue;
        const Probe probe = kernel.probe({{rule.lead, seat.pose}});
        if (!probe.placeable || std::all_of(probe.blockers.begin(), probe.blockers.end(), [&](std::size_t blocker) {
                return std::find(rule.rivals.begin(), rule.rivals.end(), blocker) != rule.rivals.end();
            }))
            continue;
        ++cleared;
        if (settle(seat, true)) return true;
    }
    return false;
}

bool seat_faced(Kernel& kernel, const PadGap& rule, Nm pitch, Nm radius, bool evict, std::size_t& moved_aside) {
    const Problem& problem = kernel.problem();
    const std::size_t part = rule.member;
    if (!kernel.release(part)) return false;
    const Pose& anchor = kernel.placement()[rule.anchor];
    const std::vector<Box> pins = named_boxes(problem, rule.anchor, anchor, rule.anchor_names);
    if (pins.empty()) return false;
    Box pin = pins.front();
    for (const auto& box : pins) pin = united(pin, box);
    const Point target{(pin.x0 + pin.x1) / 2, (pin.y0 + pin.y1) / 2};
    const Pose from = kernel.placement()[part];
    const bool flips = may_sink(problem, kernel.placement(), part) || from.face == Face::bottom;
    const Box outline = kernel.board().outline();
    const Box pad_limit = grown(outline, -problem.rules.edge_clearance);
    const Box gate_limit = grown(outline, -problem.rules.edge_setback);
    const Part& part_item = problem.parts[part];
    const Box owner_region = under_region_box(problem, kernel.board(), rule.anchor, anchor);
    const std::vector<Box> anchor_courts =
        rule.anchor != part && !kernel.parked(rule.anchor) ? placed_court_boxes(problem, rule.anchor, anchor) : std::vector<Box>{};
    const Nm under_margin = 2 * to_nm(rules::constants::judging_resolution.value) + problem.rules.compare_guard;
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
            loc.court_boxes.reserve(var.court_boxes.size());
            for (const Box& box : var.court_boxes) loc.court_boxes.push_back(turned(box, turn));
            loc.rule_boxes.reserve(mcount);
            for (std::size_t b = 0; b < mcount; ++b) {
                const std::size_t bi = rule.member_names.empty() ? b : rule.member_names[b];
                loc.rule_boxes.push_back(turned(var.name_boxes[bi], turn));
            }
        }
    }
    std::vector<Seat> seats;
    for (const Point by : seat_ring(pitch, radius, {0, 0})) {
        const Point at = shifted(target, by);
        for (const Face face : {Face::top, Face::bottom}) {
            if (face != from.face && !flips) continue;
            if (rule.same_face && !rule.or_under && face != anchor.face) continue;
            const std::size_t fi = face == Face::top ? 0 : 1;
            for (int turn = 0; turn < turn_count; ++turn) {
                const PartLocal& loc = locals[fi][static_cast<std::size_t>(turn)];
                const Box gate = shifted(loc.gate, at);
                if (loc.has_pads && !inside(shifted(loc.pad_hull, at), pad_limit)) continue;
                if (!part_item.edge && problem.rules.edge_setback > 0 && !inside(gate, gate_limit)) continue;
                if (!part_item.edge && !loc.has_pads && !inside(gate, outline)) continue;
                if (face == anchor.face && overlaps_court_boxes(anchor_courts, loc.court_boxes, at)) continue;
                if (rule.same_face && face != anchor.face && !box_in_under_region(gate, owner_region, under_margin))
                    continue;
                const Pose pose{at, static_cast<Turn>(turn), face};
                seats.push_back({pose, fast_squared_gap(pins, loc.rule_boxes, at)});
            }
        }
    }
    std::stable_sort(seats.begin(), seats.end(), [](const Seat& a, const Seat& b) { return a.gap < b.gap; });
    const std::vector<char> settled(problem.parts.size(), 0);
    const std::vector<Point> aside = seat_ring(pitch, static_cast<Nm>(constants::aside_reach.value), {0, 0});
    std::size_t tries = 0;
    std::size_t probe_scans = 0;
    const std::size_t probe_cap = static_cast<std::size_t>(constants::evict_probe_scans.value);
    for (const Seat& seat : seats) {
        if (kernel.crowds_escape(part, seat.pose)) continue;
        if (kernel.move(part, seat.pose)) return true;
        if (evict && tries < static_cast<std::size_t>(constants::evict_tries.value) && probe_scans < probe_cap) {
            ++probe_scans;
            const auto probe = evictable_probe(kernel, part, seat.pose, settled, false, &rule);
            if (!probe) continue;
            ++tries;
            if (apply_evict(kernel, part, seat.pose, *probe, settled, aside, moved_aside, pitch, radius, &rule))
                return true;
        }
    }
    return false;
}

bool seat_faced_chain(Kernel& kernel, const PadGap& rule, Nm pitch, Nm radius, std::size_t& moved_aside) {
    const Problem& problem = kernel.problem();
    const std::size_t part = rule.member;
    if (!kernel.release(part)) return false;
    const Pose anchor = kernel.placement()[rule.anchor];
    const std::vector<Box> pins = named_boxes(problem, rule.anchor, anchor, rule.anchor_names);
    if (pins.empty()) return false;
    Box pin = pins.front();
    for (const auto& box : pins) pin = united(pin, box);
    const Point target{(pin.x0 + pin.x1) / 2, (pin.y0 + pin.y1) / 2};
    std::vector<Seat> seats;
    for (const Point by : seat_ring(pitch, radius, {0, 0}))
        for (int turn = 0; turn < turn_count; ++turn) {
            const Pose pose{shifted(target, by), static_cast<Turn>(turn), anchor.face};
            if (!pair_faced_under(problem, kernel.board(), rule.anchor, anchor, part, pose, rule.or_under)) continue;
            seats.push_back({pose, squared_pad_gap(problem, rule, anchor, pose)});
        }
    std::stable_sort(seats.begin(), seats.end(), [](const Seat& a, const Seat& b) { return a.gap < b.gap; });
    const std::vector<Point> aside = seat_ring(pitch, static_cast<Nm>(constants::aside_reach.value), {0, 0});
    std::size_t tries = 0;
    for (const Seat& seat : seats) {
        if (kernel.crowds_escape(part, seat.pose)) continue;
        const Probe probe = kernel.probe({{part, seat.pose}});
        if (!probe.placeable || probe.blockers.empty()) continue;
        if (std::any_of(probe.blockers.begin(), probe.blockers.end(), [&](std::size_t blocker) {
                return blocker == rule.anchor || problem.parts[blocker].fixed || problem.parts[blocker].connector;
            }))
            continue;
        if (tries++ >= static_cast<std::size_t>(constants::evict_tries.value)) break;
        const Snapshot before = kernel.snapshot();
        std::size_t stepped = 0;
        bool sound = kernel.force({{part, seat.pose}});
        for (std::size_t index = 0; sound && index < probe.blockers.size(); ++index) {
            const std::size_t blocker = probe.blockers[index];
            const auto own = std::find_if(problem.constraints.soft_gaps.begin(), problem.constraints.soft_gaps.end(),
                                          [&](const PadGap& tie) { return tie.member == blocker && tie.same_face; });
            sound = own != problem.constraints.soft_gaps.end() ? seat_faced(kernel, *own, pitch, radius, true, stepped)
                                                                : steps_aside(kernel, blocker, aside);
            sound = sound && !kernel.breach(blocker);
        }
        if (sound && !kernel.breach(part)) {
            moved_aside += probe.blockers.size() + stepped;
            return true;
        }
        kernel.restore(before);
    }
    return false;
}

bool seat_faced_together(Kernel& kernel, const PadGap& rule, Nm pitch, Nm radius) {
    const Problem& problem = kernel.problem();
    const std::size_t part = rule.member;
    std::vector<std::size_t> set{part};
    for (std::size_t index = 0; index < set.size(); ++index) {
        const auto follow = [&](const PadGap& tie) {
            if (tie.anchor == set[index] && !problem.parts[tie.member].fixed &&
                std::find(set.begin(), set.end(), tie.member) == set.end())
                set.push_back(tie.member);
        };
        for (const PadGap& tie : problem.constraints.pad_gaps) follow(tie);
        for (const PadGap& tie : problem.constraints.soft_gaps) follow(tie);
    }
    if (set.size() == 1) return false;
    const Pose& anchor = kernel.placement()[rule.anchor];
    const std::vector<Box> pins = named_boxes(problem, rule.anchor, anchor, rule.anchor_names);
    if (pins.empty()) return false;
    Box pin = pins.front();
    for (const auto& box : pins) pin = united(pin, box);
    const Point target{(pin.x0 + pin.x1) / 2, (pin.y0 + pin.y1) / 2};
    const Pose from = kernel.placement()[part];
    std::vector<Seat> seats;
    for (const Point by : seat_ring(pitch, radius, {0, 0}))
        for (int turn = 0; turn < turn_count; ++turn) {
            const Pose pose{shifted(target, by), static_cast<Turn>(turn), anchor.face};
            if (!pair_faced_under(problem, kernel.board(), rule.anchor, anchor, part, pose, rule.or_under)) continue;
            seats.push_back({pose, squared_pad_gap(problem, rule, anchor, pose)});
        }
    std::stable_sort(seats.begin(), seats.end(), [](const Seat& a, const Seat& b) { return a.gap < b.gap; });
    for (const Seat& seat : seats) {
        const Point by{seat.pose.at.x - from.at.x, seat.pose.at.y - from.at.y};
        std::vector<Move> moves{{part, seat.pose}};
        bool possible = true;
        for (std::size_t index = 1; index < set.size(); ++index) {
            const Part& item = problem.parts[set[index]];
            Pose pose = kernel.placement()[set[index]];
            pose.at = shifted(pose.at, by);
            if (pose.face != seat.pose.face) {
                if (!problem.footprints[item.footprint].flippable || (item.top_only && seat.pose.face == Face::bottom)) {
                    possible = false;
                    break;
                }
                pose.face = seat.pose.face;
            }
            moves.push_back({set[index], pose});
        }
        if (!possible) continue;
        const Snapshot before = kernel.snapshot();
        if (kernel.force(moves) &&
            std::none_of(set.begin(), set.end(), [&](std::size_t member) { return kernel.breach(member).has_value(); }))
            return true;
        kernel.restore(before);
    }
    return false;
}

std::string seat_obstacles(const Kernel& placed_kernel, const PadGap& rule, Nm pitch) {
    const std::size_t part = rule.member;
    Kernel kernel = placed_kernel;
    if (!kernel.release(part)) return "it owns a copper pour and cannot leave it";
    const Problem& problem = kernel.problem();
    const Pose from = kernel.placement()[part];
    const Pose& anchor = kernel.placement()[rule.anchor];
    const std::vector<Box> pins = named_boxes(problem, rule.anchor, anchor, rule.anchor_names);
    if (pins.empty()) return "the served pin has no pad";
    Box pin = pins.front();
    for (const auto& box : pins) pin = united(pin, box);
    const Point target{(pin.x0 + pin.x1) / 2, (pin.y0 + pin.y1) / 2};
    const bool flips = may_sink(problem, kernel.placement(), part) || from.face == Face::bottom;
    std::map<std::string, std::size_t> tally;
    std::size_t seats = 0;
    const Nm apart = pad_gap_length(problem, rule, kernel.placement());
    const Nm coarse = static_cast<Nm>(constants::far_pitch.value);
    const bool far = apart > 2 * static_cast<Nm>(constants::ring_limit.value);
    const Nm bound = far ? apart : rule.reach;
    for (const Point by : seat_ring(far ? coarse : pitch, bound + pitch, {0, 0}))
        for (const Face face : {Face::bottom, Face::top})
            for (int turn = 0; turn < turn_count; ++turn) {
                const Pose pose{shifted(target, by), static_cast<Turn>(turn), face};
                if (squared_pad_gap(problem, rule, anchor, pose) > squared(bound)) continue;
                if (!pair_faced_under(problem, kernel.board(), rule.anchor, anchor, part, pose, rule.or_under)) continue;
                ++seats;
                if (face != from.face && !flips) {
                    ++tally[face == Face::bottom ? "rear face not permitted" : "top face not permitted"];
                } else if (kernel.crowds_escape(part, pose)) {
                    ++tally["crowds an escape on the other face"];
                } else if (const auto found = kernel.rejection(part, pose)) {
                    const std::size_t other = found->part == part ? found->other : found->part;
                    std::string holder = other < problem.parts.size() && other != part ? problem.parts[other].reference : "board";
                    if (found->kind == Breach::reserved) {
                        const Variant& part_var = problem.footprints[problem.parts[part].footprint].on(pose.face);
                        const bool has_holes = std::any_of(part_var.pads.begin(), part_var.pads.end(),
                                                           [](const PadShape& pad) { return pad.through; });
                        Box swept = placed(part_var.gate_box, pose.at, pose.turn);
                        if (part_var.pad_hull) swept = united(swept, placed(*part_var.pad_hull, pose.at, pose.turn));
                        for (std::size_t reserve = 0; reserve < kernel.reserves().size(); ++reserve) {
                            const Reserve& field = problem.reserves[reserve];
                            const bool faced = pose.face == Face::top ? field.top : field.bottom;
                            const bool owned_or_freed =
                                std::find(field.members.begin(), field.members.end(), part) != field.members.end();
                            bool guest = std::find(field.guests.begin(), field.guests.end(), part) != field.guests.end();
                            if (!guest)
                                for (const Tap& tap : problem.constraints.taps) {
                                    if (tap.part != part) continue;
                                    for (const Pin& net_pin : problem.nets[static_cast<std::size_t>(tap.net)].pins)
                                        if (!problem.parts[net_pin.part].module &&
                                            std::find(field.members.begin(), field.members.end(), net_pin.part) !=
                                                field.members.end()) {
                                            guest = true;
                                            break;
                                        }
                                    if (guest) break;
                                }
                            if ((!faced && !has_holes) || owned_or_freed || (guest && !has_holes)) continue;
                            if (overlaps(swept, kernel.reserves()[reserve])) {
                                holder = field.source;
                                break;
                            }
                        }
                    }
                    ++tally[std::string(breach_name(found->kind)) + " " + holder];
                } else {
                    ++tally["open seat"];
                }
            }
    std::vector<std::pair<std::size_t, std::string>> ranked;
    for (const auto& [reason, count] : tally) ranked.emplace_back(count, reason);
    std::sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) {
        return a.first != b.first ? a.first > b.first : a.second < b.second;
    });
    const auto where = [&](std::size_t index) {
        const Pose& pose = kernel.placement()[index];
        std::ostringstream out;
        out << problem.parts[index].reference << " at " << to_mm(pose.at.x) << "," << to_mm(pose.at.y)
            << (pose.face == Face::top ? " top" : " rear");
        return out.str();
    };
    std::string text = where(part) + ", " + where(rule.anchor) + "; " + std::to_string(seats) +
                       (far ? " seats nearer than it is now" : " seats within reach");
    for (std::size_t index = 0; index < ranked.size() && index < static_cast<std::size_t>(constants::obstacle_rows.value); ++index)
        text += "; " + std::to_string(ranked[index].first) + " " + ranked[index].second;
    return text;
}

bool clear_first(Kernel& kernel, const NetOrder& rule, Nm pitch) {
    const Problem& problem = kernel.problem();
    const Pose anchor = kernel.placement()[rule.anchor];
    const std::vector<Box> pins = named_boxes(problem, rule.anchor, anchor, rule.anchor_names);
    if (pins.empty()) return false;
    Box pin = pins.front();
    for (const auto& box : pins) pin = united(pin, box);
    const Nm near = static_cast<Nm>(constants::ring_limit.value);
    const std::vector<Point> ring = seat_ring(static_cast<Nm>(constants::far_pitch.value), near, {0, 0});
    struct Crowd {
        int priority = 0;
        Nm apart = 0;
        std::size_t part = 0;
    };
    std::vector<Crowd> crowd;
    for (std::size_t part = 0; part < problem.parts.size(); ++part) {
        const Part& item = problem.parts[part];
        if (part == rule.anchor || part == rule.lead || kernel.parked(part) || item.fixed || item.edge || item.corner || item.connector ||
            (part < problem.ownership.size() && problem.ownership[part].owner && *problem.ownership[part].owner == rule.anchor))
            continue;
        const Nm apart = squared_gap(pin, gate_at(problem, part, kernel.placement()[part]));
        if (apart <= squared(near)) crowd.push_back({item.fanout_subject ? 0 : 1, apart, part});
    }
    std::sort(crowd.begin(), crowd.end(), [](const Crowd& a, const Crowd& b) {
        return std::tie(a.priority, a.apart, a.part) < std::tie(b.priority, b.apart, b.part);
    });
    const std::size_t cap = static_cast<std::size_t>(constants::clear_crowd_cap.value);
    if (crowd.size() > cap) crowd.resize(cap);
    for (const auto& entry : crowd) {
        std::vector<std::size_t> set{entry.part};
        for (std::size_t index = 0; index < set.size(); ++index) {
            const auto follow = [&](const PadGap& tie) {
                if (tie.anchor == set[index] && tie.member != rule.lead && tie.member != rule.anchor && !problem.parts[tie.member].fixed &&
                    std::find(set.begin(), set.end(), tie.member) == set.end())
                    set.push_back(tie.member);
            };
            for (const PadGap& tie : problem.constraints.pad_gaps) follow(tie);
            for (const PadGap& tie : problem.constraints.soft_gaps) follow(tie);
        }
        std::size_t tries = 0;
        for (const Point by : ring) {
            if (tries >= static_cast<std::size_t>(constants::order_tries.value)) break;
            Pose moved = kernel.placement()[entry.part];
            moved.at = shifted(moved.at, by);
            if (squared_gap(pin, gate_at(problem, entry.part, moved)) <= entry.apart) continue;
            std::vector<Move> moves;
            for (const std::size_t member : set) {
                Pose pose = kernel.placement()[member];
                pose.at = shifted(pose.at, by);
                moves.push_back({member, pose});
            }
            const Snapshot before = kernel.snapshot();
            if (!kernel.force(moves) ||
                std::any_of(set.begin(), set.end(), [&](std::size_t member) { return kernel.breach(member).has_value(); })) {
                kernel.restore(before);
                continue;
            }
            ++tries;
            if (seat_first(kernel, rule, pitch)) return true;
            kernel.restore(before);
        }
    }
    return false;
}

std::string order_obstacles(const Kernel& kernel, const NetOrder& rule, Nm pitch) {
    const Problem& problem = kernel.problem();
    const Pose anchor = kernel.placement()[rule.anchor];
    const Pose from = kernel.placement()[rule.lead];
    const std::vector<Box> pins = named_boxes(problem, rule.anchor, anchor, rule.anchor_names);
    if (pins.empty()) return "the served pin has no pad";
    Box pin = pins.front();
    for (const auto& box : pins) pin = united(pin, box);
    const Point target{(pin.x0 + pin.x1) / 2, (pin.y0 + pin.y1) / 2};
    const Nm bound = rival_bound(problem, rule, kernel.placement());
    std::map<std::string, std::size_t> tally;
    std::size_t seats = 0;
    for (const Point by : seat_ring(pitch, static_cast<Nm>(constants::ring_limit.value), {0, 0}))
        for (int turn = 0; turn < turn_count; ++turn) {
            const Pose pose{shifted(target, by), static_cast<Turn>(turn), from.face};
            if (squared_net_gap(problem, rule.anchor, anchor, rule.anchor_names, rule.lead, pose, rule.net) > bound) continue;
            ++seats;
            if (kernel.crowds_escape(rule.lead, pose)) {
                ++tally["crowds an escape on the other face"];
            } else if (const auto found = kernel.rejection(rule.lead, pose)) {
                const std::size_t other = found->part == rule.lead ? found->other : found->part;
                ++tally[std::string(breach_name(found->kind)) +
                        (other < problem.parts.size() && other != rule.lead ? " against " + problem.parts[other].reference : std::string())];
            } else {
                ++tally["open seat"];
            }
        }
    std::vector<std::pair<std::size_t, std::string>> ranked;
    for (const auto& [reason, count] : tally) ranked.emplace_back(count, reason);
    std::sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) {
        return a.first != b.first ? a.first > b.first : a.second < b.second;
    });
    std::string text = std::to_string(seats) + " seats nearer the pin than every other part on the net";
    for (std::size_t index = 0; index < ranked.size() && index < static_cast<std::size_t>(constants::obstacle_rows.value); ++index)
        text += "; " + std::to_string(ranked[index].first) + " " + ranked[index].second;
    return text;
}

OrderReport lead_first(Kernel& kernel, Nm pitch) {
    const Problem& problem = kernel.problem();
    OrderReport report;
    const std::vector<Point> ring = seat_ring(pitch, static_cast<Nm>(constants::ring_limit.value), {0, 0});
    for (const NetOrder& rule : net_orders_of(problem)) {
        ++report.wanted;
        const auto met = [&] { return net_order_met(problem, rule, kernel.placement(), rule.lead, nullptr); };
        if (met()) {
            ++report.met_before;
            ++report.met_after;
            continue;
        }
        const Pose anchor = kernel.placement()[rule.anchor];
        const Nm bound = rival_bound(problem, rule, kernel.placement());
        const Nm now = squared_net_gap(problem, rule.anchor, anchor, rule.anchor_names, rule.lead,
                                       kernel.placement()[rule.lead], rule.net);
        const std::vector<Box> pins = named_boxes(problem, rule.anchor, anchor, rule.anchor_names);
        Box pin = pins.front();
        for (const auto& box : pins) pin = united(pin, box);
        const Point target{(pin.x0 + pin.x1) / 2, (pin.y0 + pin.y1) / 2};
        const ConnectorShieldRef shield_ref = connector_shield_ref(problem, rule.anchor, anchor, rule.lead);
        std::vector<Seat> seats;
        for (const Point by : ring)
            for (int turn = 0; turn < turn_count; ++turn) {
                const Pose pose{shifted(target, by), static_cast<Turn>(turn), anchor.face};
                const Nm gap = squared_net_gap(problem, rule.anchor, anchor, rule.anchor_names, rule.lead, pose, rule.net);
                if (gap <= bound || gap < now) {
                    Seat s{pose, gap};
                    s.blocked_shield = connector_shield_hits(problem, shield_ref, rule.lead, pose);
                    seats.push_back(s);
                }
            }
        std::stable_sort(seats.begin(), seats.end(), [](const Seat& a, const Seat& b) {
            if (a.blocked_shield != b.blocked_shield) return a.blocked_shield < b.blocked_shield;
            return a.gap < b.gap;
        });
        for (const Seat& seat : seats) {
            if (kernel.crowds_escape(rule.lead, seat.pose)) continue;
            if (kernel.move(rule.lead, seat.pose)) break;
        }
        const bool nearer = met();
        const Nm lead = squared_net_gap(problem, rule.anchor, anchor, rule.anchor_names, rule.lead,
                                        kernel.placement()[rule.lead], rule.net);
        for (const std::size_t rival : rule.rivals) {
            const Pose from = kernel.placement()[rival];
            const auto gap = [&](const Pose& pose) {
                return squared_net_gap(problem, rule.anchor, anchor, rule.anchor_names, rival, pose, rule.net);
            };
            if (nearer || problem.parts[rival].fixed || gap(from) >= lead) continue;
            for (const Point by : ring) {
                const Pose pose{shifted(from.at, by), from.turn, from.face};
                if (gap(pose) < lead || kernel.crowds_escape(rival, pose))
                    continue;
                if (kernel.move(rival, pose)) {
                    ++report.moved_back;
                    break;
                }
            }
        }
        if (!met()) continue;
        if (nearer) ++report.reseated;
        ++report.met_after;
    }
    return report;
}

namespace {

void orient_inline_and_bypass_parts(const Problem& problem, Kernel& kernel) {
    const std::size_t max_pads = static_cast<std::size_t>(inline_orient_max_pads.value);
    const std::vector<std::pair<std::size_t, std::size_t>> all_diff_pairs = diff_pair_nets(problem);
    for (std::size_t p = 0; p < problem.parts.size(); ++p) {
        const Part& part = problem.parts[p];
        if (part.fixed || part.edge || part.corner || kernel.parked(p)) continue;
        if (part.pad_nets.size() < 2 || part.pad_nets.size() > max_pads) continue;
        const Pose base = kernel.placement()[p];
        const Variant& var = problem.footprints[part.footprint].on(base.face);
        if (var.pads.size() != part.pad_nets.size()) continue;
        std::vector<int> signal_nets;
        for (const int net : part.pad_nets) {
            if (net == no_net) continue;
            if (problem.nets[static_cast<std::size_t>(net)].category != Category::signal) continue;
            if (std::find(signal_nets.begin(), signal_nets.end(), net) == signal_nets.end())
                signal_nets.push_back(net);
        }
        std::vector<std::size_t> signal_peers;
        if (signal_nets.size() >= 2) {
            for (const int net : signal_nets) {
                for (const Pin& pin : problem.nets[static_cast<std::size_t>(net)].pins) {
                    if (pin.part == p || kernel.parked(pin.part) ||
                        problem.parts[pin.part].part_class == PartClass::test_point)
                        continue;
                    if (std::find(signal_peers.begin(), signal_peers.end(), pin.part) == signal_peers.end())
                        signal_peers.push_back(pin.part);
                }
            }
        }
        const bool is_inline = signal_nets.size() >= 2 && signal_peers.size() >= 2;
        bool is_bypass = false;
        int bypass_net = no_net;
        if (!is_inline && part.part_class == PartClass::capacitor && part.pad_nets.size() == 2) {
            const int n0 = part.pad_nets[0], n1 = part.pad_nets[1];
            if (n0 != no_net && n1 != no_net && n0 != n1) {
                const Category c0 = problem.nets[static_cast<std::size_t>(n0)].category;
                const Category c1 = problem.nets[static_cast<std::size_t>(n1)].category;
                if ((c0 == Category::plane && c1 != Category::plane) ||
                    (c1 == Category::plane && c0 != Category::plane)) {
                    bypass_net = c0 != Category::plane ? n0 : n1;
                    for (const Pin& pin : problem.nets[static_cast<std::size_t>(bypass_net)].pins) {
                        if (pin.part != p && !kernel.parked(pin.part) &&
                            problem.parts[pin.part].part_class != PartClass::test_point) {
                            is_bypass = true;
                            break;
                        }
                    }
                }
            }
        }
        if (!is_inline && !is_bypass) continue;
        const std::vector<int> target_nets = is_inline ? std::move(signal_nets) : std::vector<int>{bypass_net};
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
        if (net_targets.empty()) continue;
        const auto score_at = [&](const Pose& pose) -> Nm {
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
                    const Nm dist = dx + dy;
                    if (dist < best) best = dist;
                }
                if (best != std::numeric_limits<Nm>::max()) total += best;
            }
            return total;
        };
        std::vector<const PadGap*> part_soft_rules;
        for (const PadGap& rule : problem.constraints.soft_gaps) {
            if (rule.anchor != p && rule.member != p) continue;
            if (kernel.parked(rule.anchor) || kernel.parked(rule.member)) continue;
            part_soft_rules.push_back(&rule);
        }
        std::vector<Nm> base_soft_sq;
        base_soft_sq.reserve(part_soft_rules.size());
        for (const PadGap* rule : part_soft_rules)
            base_soft_sq.push_back(squared_pad_gap(problem, *rule, kernel.placement()[rule->anchor],
                                                   kernel.placement()[rule->member]));
        const auto preserves_soft_rules = [&](const Pose& cand) {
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
        };
        std::optional<std::size_t> owner_opt;
        if (p < problem.ownership.size() && problem.ownership[p].owner) {
            owner_opt = *problem.ownership[p].owner;
        } else {
            const PadGap* best_rule = nullptr;
            for (const PadGap* rule : part_soft_rules) {
                if (rule->member == p && rule->sense == Sense::at_most && !rule->path) {
                    if (!best_rule || rule->limit < best_rule->limit) best_rule = rule;
                }
            }
            if (best_rule) owner_opt = best_rule->anchor;
        }
        std::vector<SwCorridor> sw_c, diff_c;
        Face owner_face = Face::top;
        std::size_t base_sw = 0, base_diff = 0;
        if (owner_opt && !kernel.parked(*owner_opt)) {
            const Pose& anchor_pose = kernel.placement()[*owner_opt];
            owner_face = anchor_pose.face;
            sw_c = sw_node_corridors(kernel, *owner_opt, anchor_pose, p);
            diff_c = diff_pair_corridors(kernel, *owner_opt, anchor_pose, p, all_diff_pairs);
            base_sw = blocked_sw_corridors(problem, p, base, owner_face, sw_c);
            base_diff = blocked_sw_corridors(problem, p, base, owner_face, diff_c);
        }
        const bool base_crowds = base.face == Face::bottom && kernel.crowds_escape(p, base);
        const std::size_t base_under = under_field_sources(kernel, p, base);
        const std::size_t base_emi = same_face_emi_hits(kernel, p, base);
        const std::size_t base_active = opposite_active_hits(kernel, p, base);
        const std::size_t base_loop_cross = local_loop_crosses(kernel, p, base);
        const std::size_t base_shield = connector_shield_sightline_hits(kernel, p, base);
        Nm best_score = score_at(base);
        for (const Turn turn : {Turn::none, Turn::quarter, Turn::half, Turn::three_quarter}) {
            if (turn == base.turn) continue;
            const Pose cand{base.at, turn, base.face};
            if (cand.face == Face::bottom && !base_crowds && kernel.crowds_escape(p, cand)) continue;
            if (!preserves_soft_rules(cand)) continue;
            const Nm cand_score = score_at(cand);
            if (cand_score >= best_score) continue;
            if (owner_opt && !kernel.parked(*owner_opt)) {
                if (blocked_sw_corridors(problem, p, cand, owner_face, sw_c) > base_sw) continue;
                if (blocked_sw_corridors(problem, p, cand, owner_face, diff_c) > base_diff) continue;
            }
            if (under_field_sources(kernel, p, cand) > base_under ||
                same_face_emi_hits(kernel, p, cand) > base_emi ||
                opposite_active_hits(kernel, p, cand) > base_active ||
                local_loop_crosses(kernel, p, cand) > base_loop_cross ||
                connector_shield_sightline_hits(kernel, p, cand) > base_shield)
                continue;
            if (!kernel.move(p, cand)) continue;
            best_score = cand_score;
        }
    }
}

}

AttractReport attract(Kernel& kernel, Nm pitch, Nm reach) {
    const Problem& problem = kernel.problem();
    AttractReport report;
    report.routed_before = kernel.routed_length();
    const auto& rules = problem.constraints.soft_gaps;
    const auto faced = [&](const PadGap& rule, const Pose& anchor, const Pose& member) {
        return !rule.same_face ||
               pair_faced_under(problem, kernel.board(), rule.anchor, anchor, rule.member, member, rule.or_under);
    };
    const auto met = [&](const PadGap& rule) {
        if (kernel.parked(rule.anchor) || kernel.parked(rule.member)) return false;
        if (!faced(rule, kernel.placement()[rule.anchor], kernel.placement()[rule.member])) return false;
        return squared_pad_gap(problem, rule, kernel.placement()[rule.anchor], kernel.placement()[rule.member]) <=
               squared(rule.limit);
    };
    std::vector<std::size_t> order;
    for (std::size_t index = 0; index < rules.size(); ++index)
        if (rules[index].sense == Sense::at_most && !rules[index].path) order.push_back(index);
    const auto effective_tier = [&](const PadGap& rule) {
        return rule.hot_tier != LoopTier::standard
                   ? rule.hot_tier
                   : (problem.parts[rule.member].field_source ? LoopTier::sw_inductor : LoopTier::standard);
    };
    const auto is_secondary = [&](const PadGap& r) {
        return r.member < problem.ownership.size() && problem.ownership[r.member].owner.has_value() &&
               r.anchor != *problem.ownership[r.member].owner;
    };
    std::stable_sort(order.begin(), order.end(),
                     [&](std::size_t a, std::size_t b) {
                         if (rules[a].first != rules[b].first) return rules[a].first;
                         const LoopTier ta = effective_tier(rules[a]), tb = effective_tier(rules[b]);
                         if (ta != tb) return ta > tb;
                         if (rules[a].same_face != rules[b].same_face) return rules[a].same_face;
                         const bool sa = is_secondary(rules[a]), sb = is_secondary(rules[b]);
                         if (sa != sb) return !sa;
                         return rules[a].limit < rules[b].limit;
                     });
    const auto all_diff_pairs = diff_pair_nets(problem);
    const auto diff_couples = diff_pair_passive_couples(problem);
    std::vector<std::size_t> field_source_parts;
    for (std::size_t p = 0; p < problem.parts.size(); ++p)
        if (problem.parts[p].field_source) field_source_parts.push_back(p);
    for (const std::size_t index : order)
        if (met(rules[index])) ++report.met_before;
    std::vector<char> settled(problem.parts.size(), 0);
    for (const PadGap& rule : rules)
        if (rule.path) {
            settled[rule.anchor] = 1;
            settled[rule.member] = 1;
        }
    for (const PadGap& rule : problem.constraints.pad_gaps)
        if (rule.path) {
            settled[rule.anchor] = 1;
            settled[rule.member] = 1;
        }
    std::vector<std::vector<std::size_t>> served(problem.parts.size());
    for (const std::size_t index : order) served[rules[index].anchor].push_back(rules[index].member);
    const auto train = [&](std::size_t head, const Pose& pose) {
        const Point from = kernel.placement()[head].at;
        const Point by{pose.at.x - from.x, pose.at.y - from.y};
        std::vector<Move> moves{{head, pose}};
        for (std::size_t next = 0; next < moves.size(); ++next)
            for (const std::size_t follower : served[moves[next].part]) {
                if (std::any_of(moves.begin(), moves.end(), [&](const Move& move) { return move.part == follower; })) continue;
                Pose carried = kernel.placement()[follower];
                carried.at = shifted(carried.at, by);
                moves.push_back({follower, carried});
            }
        return moves;
    };
    std::map<Nm, std::vector<Point>> rings;
    const std::vector<Point> aside = seat_ring(pitch, static_cast<Nm>(constants::aside_reach.value), {0, 0});
    const auto part_siblings = [&](const PadGap& rule) {
        std::vector<const PadGap*> sibs;
        for (const PadGap& other : rules)
            if (other.sense == Sense::at_most && !other.path &&
                other.member == rule.member && &other != &rule)
                sibs.push_back(&other);
        return sibs;
    };
    const auto sib_anchor_met = [&](std::size_t sib_anchor, std::size_t primary_anchor) {
        for (const PadGap& r : rules) {
            if (r.sense != Sense::at_most || r.path || r.member != sib_anchor) continue;
            const bool is_owner = r.anchor == primary_anchor ||
                                  (sib_anchor < problem.ownership.size() && problem.ownership[sib_anchor].owner == r.anchor);
            if (is_owner && !met(r)) return false;
        }
        return true;
    };
    const Box outline = kernel.board().outline();
    const Box pad_limit = grown(outline, -problem.rules.edge_clearance);
    const Box gate_limit = grown(outline, -problem.rules.edge_setback);
    const Nm under_margin = 2 * to_nm(rules::constants::judging_resolution.value) + problem.rules.compare_guard;
    const Nm emi_reach = static_cast<Nm>(constants::inductor_same_face_emi_reach.value);
    const double tol = constants::loop_gap_tolerance.value;
    const double lane_penalty = constants::escape_lane_penalty.value;
    const double diff_penalty = constants::diff_corridor_penalty.value;
    const double sw_penalty = constants::sw_corridor_penalty.value;
    const double emi_penalty = constants::inductor_same_face_emi_penalty.value;
    const double active_penalty = constants::opposite_active_penalty.value;
    const double shield_penalty = constants::connector_shield_penalty.value;
    const std::size_t probe_cap = static_cast<std::size_t>(constants::evict_probe_scans.value);
    const auto build_source_boxes = [&](std::size_t self) {
        std::array<std::vector<Box>, 2> boxes;
        for (const std::size_t src : field_source_parts) {
            if (src == self || kernel.parked(src)) continue;
            const Pose& sp = kernel.placement()[src];
            boxes[sp.face == Face::top ? 0 : 1].push_back(gate_at(problem, src, sp));
        }
        return boxes;
    };
    const auto count_corridors_box = [](const Box& gate, Face pose_face, Face owner_face,
                                        const std::vector<SwCorridor>& corridors) -> std::size_t {
        if (pose_face != owner_face || corridors.empty()) return 0;
        std::size_t blocked = 0;
        for (const SwCorridor& corridor : corridors)
            if (segment_hits_box(corridor.from, corridor.to, grown(gate, corridor.half_width))) ++blocked;
        return blocked;
    };
    const auto count_lanes_box = [](const Box& gate, Face pose_face, Face owner_face,
                                    const std::vector<Box>& lanes) -> std::size_t {
        if (pose_face != owner_face || lanes.empty()) return 0;
        std::size_t blocked = 0;
        for (const Box& lane : lanes)
            if (overlaps(gate, lane)) ++blocked;
        return blocked;
    };
    for (const std::size_t index : order) {
        const PadGap& rule = rules[index];
        const std::size_t part = rule.member;
        const Part& part_item = problem.parts[part];
        const std::vector<const PadGap*> sibs = part_siblings(rule);
        const Pose from = kernel.placement()[part];
        const Pose& anchor = kernel.placement()[rule.anchor];
        const std::vector<SwCorridor> diff_corridors =
            diff_pair_corridors(kernel, rule.anchor, anchor, part, all_diff_pairs);
        const std::vector<SwCorridor> sw_corridors = sw_node_corridors(kernel, rule.anchor, anchor, part);
        const auto source_boxes = build_source_boxes(part);
        const bool check_under = !part_item.field_source && !part_item.field_sensitive && !field_source_parts.empty();
        const bool check_emi = part_item.field_sensitive && !part_item.field_source && !field_source_parts.empty();
        const bool check_loop_cross = is_local_ic_loop_part(problem, part);
        const LocalLoopRef loop_ref = check_loop_cross ? local_loop_ref(kernel, part) : LocalLoopRef{};
        const DiffPassiveCrossRef diff_cross_ref = diff_passive_cross_ref(kernel, part, diff_couples);
        const ConnectorShieldRef shield_ref = connector_shield_ref(problem, rule.anchor, anchor, part);
        const auto active_boxes = opposite_active_boxes(kernel, part);
        const auto count_under = [&](const Box& gate, Face face) -> std::size_t {
            if (!check_under) return 0;
            const auto& opp = source_boxes[face == Face::top ? 1 : 0];
            std::size_t hits = 0;
            for (const Box& sb : opp)
                if (overlaps(gate, sb)) ++hits;
            return hits;
        };
        const auto count_emi = [&](const Box& gate, Face face) -> std::size_t {
            if (!check_emi) return 0;
            const auto& same = source_boxes[face == Face::top ? 0 : 1];
            std::size_t hits = 0;
            for (const Box& sb : same)
                if (!gap_at_least(gate, sb, emi_reach)) ++hits;
            return hits;
        };
        const Box from_gate = gate_at(problem, part, from);
        const std::size_t start_blocked_diff = count_corridors_box(from_gate, from.face, anchor.face, diff_corridors);
        const std::size_t start_blocked_sw = count_corridors_box(from_gate, from.face, anchor.face, sw_corridors);
        const std::size_t start_under_field = count_under(from_gate, from.face);
        const std::size_t start_same_face_emi = count_emi(from_gate, from.face);
        const std::size_t start_loop_cross =
            (check_loop_cross ? local_loop_crosses_at(problem, loop_ref, part, from) : 0) +
            diff_passive_crosses(problem, diff_cross_ref, part, from);
        const std::size_t start_opposite_active = count_opposite_active(active_boxes, from_gate, from.face);
        const std::size_t start_blocked_shield = connector_shield_hits(problem, shield_ref, part, from);
        std::vector<std::pair<std::size_t, std::size_t>> part_diff_pairs;
        if (rule.first && !all_diff_pairs.empty()) {
            const auto& pnets = part_item.pad_nets;
            for (const auto& [net_p, net_n] : all_diff_pairs)
                if (std::find(pnets.begin(), pnets.end(), static_cast<int>(net_p)) != pnets.end() &&
                    std::find(pnets.begin(), pnets.end(), static_cast<int>(net_n)) != pnets.end())
                    part_diff_pairs.emplace_back(net_p, net_n);
        }
        const bool diff_first = rule.first && !part_diff_pairs.empty();
        std::vector<std::pair<std::pair<std::size_t, std::size_t>, std::vector<Point>>> diff_targets;
        if (diff_first) {
            for (const auto& [net_p, net_n] : part_diff_pairs) {
                std::vector<std::size_t> peers;
                for (const Pin& pin : problem.nets[net_p].pins) {
                    const std::size_t peer = pin.part;
                    if (peer == part || kernel.parked(peer) || problem.parts[peer].part_class == PartClass::test_point)
                        continue;
                    if (std::find(peers.begin(), peers.end(), peer) != peers.end()) continue;
                    const auto& rnets = problem.parts[peer].pad_nets;
                    if (std::find(rnets.begin(), rnets.end(), static_cast<int>(net_n)) != rnets.end())
                        peers.push_back(peer);
                }
                std::vector<Point> peer_centres;
                for (const std::size_t peer : peers) {
                    const Pose& peer_pose = kernel.placement()[peer];
                    const Part& peer_part = problem.parts[peer];
                    const Variant& peer_var = problem.footprints[peer_part.footprint].on(peer_pose.face);
                    std::optional<Box> span;
                    for (std::size_t pad = 0; pad < peer_var.pads.size(); ++pad) {
                        const int net = peer_part.pad_nets[pad];
                        if (net != static_cast<int>(net_p) && net != static_cast<int>(net_n)) continue;
                        const Box box = placed(peer_var.pads[pad].copper(), peer_pose.at, peer_pose.turn);
                        span = span ? united(*span, box) : box;
                    }
                    if (span) peer_centres.push_back({(span->x0 + span->x1) / 2, (span->y0 + span->y1) / 2});
                }
                if (!peer_centres.empty()) diff_targets.emplace_back(std::make_pair(net_p, net_n), std::move(peer_centres));
            }
        }
        const bool center_diff = diff_first && !diff_targets.empty();
        const auto diff_span_of = [&](const Pose& pose) -> double {
            if (!center_diff) return 0.0;
            const Variant& var = problem.footprints[part_item.footprint].on(pose.face);
            double total = 0.0;
            for (const auto& [pair, centres] : diff_targets) {
                std::optional<Box> span;
                for (std::size_t pad = 0; pad < var.pads.size(); ++pad) {
                    const int net = part_item.pad_nets[pad];
                    if (net != static_cast<int>(pair.first) && net != static_cast<int>(pair.second)) continue;
                    const Box box = placed(var.pads[pad].copper(), pose.at, pose.turn);
                    span = span ? united(*span, box) : box;
                }
                if (!span) continue;
                const Point c{(span->x0 + span->x1) / 2, (span->y0 + span->y1) / 2};
                for (const Point& target_c : centres)
                    total += std::hypot(static_cast<double>(c.x - target_c.x), static_cast<double>(c.y - target_c.y));
            }
            return total;
        };
        const double start_diff_span = diff_span_of(from);
        const double diff_eps = static_cast<double>(to_nm(rules::constants::judging_resolution.value));
        const bool all_met_start = met(rule) && std::all_of(sibs.begin(), sibs.end(), [&](const PadGap* sib) { return met(*sib); });
        const bool same_face_start = from.face == anchor.face;
        if (sibs.empty()) {
            if (met(rule) && start_blocked_diff == 0 && start_blocked_sw == 0 && start_under_field == 0 &&
                start_same_face_emi == 0 && start_loop_cross == 0 && start_opposite_active == 0 &&
                start_blocked_shield == 0 && !center_diff) {
                settled[part] = 1;
                continue;
            }
        } else if (settled[part] && all_met_start && same_face_start && start_blocked_diff == 0 &&
                   start_blocked_sw == 0 && start_under_field == 0 && start_same_face_emi == 0 &&
                   start_loop_cross == 0 && start_opposite_active == 0 && start_blocked_shield == 0 && !center_diff) {
            continue;
        }
        ++report.wanted;
        const std::vector<Box> anchor_boxes = named_boxes(problem, rule.anchor, anchor, rule.anchor_names);
        std::vector<std::vector<Box>> sib_anchor_boxes;
        sib_anchor_boxes.reserve(sibs.size());
        std::vector<Box> sib_regions;
        sib_regions.reserve(sibs.size());
        std::vector<Face> sib_faces;
        sib_faces.reserve(sibs.size());
        std::vector<Box> pins = anchor_boxes;
        for (const PadGap* sib : sibs) {
            const Pose& sp = kernel.placement()[sib->anchor];
            sib_faces.push_back(sp.face);
            sib_regions.push_back(under_region_box(problem, kernel.board(), sib->anchor, sp));
            std::vector<Box> extra = named_boxes(problem, sib->anchor, sp, sib->anchor_names);
            if (settled[sib->anchor] || sib_anchor_met(sib->anchor, rule.anchor))
                pins.insert(pins.end(), extra.begin(), extra.end());
            sib_anchor_boxes.push_back(std::move(extra));
        }
        if (pins.empty()) continue;
        Box pin = pins.front();
        for (const auto& box : pins) pin = united(pin, box);
        const Point target{(pin.x0 + pin.x1) / 2, (pin.y0 + pin.y1) / 2};
        const Box owner_region = under_region_box(problem, kernel.board(), rule.anchor, anchor);
        const std::vector<Box> anchor_courts =
            rule.anchor != part && !kernel.parked(rule.anchor) ? placed_court_boxes(problem, rule.anchor, anchor) : std::vector<Box>{};
        const auto ret_pad = plane_return_pad(problem, part);
        const std::vector<Box> ret_targets = ret_pad ? return_targets_for(kernel, rule.anchor, anchor, ret_pad->second)
                                                     : std::vector<Box>{};
        const std::vector<Box> sig_lanes = owner_signal_lanes(problem, rule.anchor, anchor, part);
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
                loc.court_boxes.reserve(var.court_boxes.size());
                for (const Box& box : var.court_boxes) loc.court_boxes.push_back(turned(box, turn));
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
        const auto all_faced_fast = [&](const Box& gate, Face face) {
            if (rule.same_face && face != anchor.face) {
                if (!rule.or_under || !box_in_under_region(gate, owner_region, under_margin)) return false;
            }
            for (std::size_t si = 0; si < sibs.size(); ++si) {
                if (!sibs[si]->same_face || face == sib_faces[si]) continue;
                if (!sibs[si]->or_under || !box_in_under_region(gate, sib_regions[si], under_margin)) return false;
            }
            return true;
        };
        struct GapScore {
            Nm worst = 0, total = 0;
            double sum_euclid = 0.0;
            bool ok = false;
        };
        const Nm rule_limit_sq = squared(rule.limit);
        std::vector<Nm> sib_limit_sq;
        sib_limit_sq.reserve(sibs.size());
        for (const PadGap* sib : sibs) sib_limit_sq.push_back(squared(sib->limit));
        const auto measure_fast = [&](const PartLocal& loc, Point at) {
            const Nm first_sq = fast_squared_gap(anchor_boxes, loc.rule_boxes, at);
            Nm worst = first_sq;
            Nm total = first_sq;
            double sum_euclid = first_sq == std::numeric_limits<Nm>::max()
                                    ? std::numeric_limits<double>::infinity()
                                    : std::sqrt(static_cast<double>(first_sq));
            bool ok = first_sq <= rule_limit_sq;
            for (std::size_t si = 0; si < sibs.size(); ++si) {
                const Nm sib_gap = fast_squared_gap(sib_anchor_boxes[si], loc.sib_boxes[si], at);
                worst = std::max(worst, sib_gap);
                total += sib_gap;
                sum_euclid += sib_gap == std::numeric_limits<Nm>::max()
                                  ? std::numeric_limits<double>::infinity()
                                  : std::sqrt(static_cast<double>(sib_gap));
                ok = ok && sib_gap <= sib_limit_sq[si];
            }
            return GapScore{worst, total, sum_euclid, ok};
        };
        const PartLocal& from_loc = locals[from.face == Face::top ? 0 : 1][static_cast<std::size_t>(from.turn)];
        const GapScore start = measure_fast(from_loc, from.at);
        const Nm before = start.worst, before_sum = start.total;
        const Nm radius = std::max(reach, static_cast<Nm>(constants::ring_limit.value));
        auto ring = rings.find(radius);
        if (ring == rings.end()) ring = rings.emplace(radius, seat_ring(pitch, radius, {0, 0})).first;
        const bool flips = may_sink(problem, kernel.placement(), part) || from.face == Face::bottom;
        const bool pin_same_face = rule.same_face && !rule.or_under;
        const auto tier_of = [&](const Seat& seat) {
            const double eff = std::sqrt(static_cast<double>(seat.gap)) +
                               static_cast<double>(seat.blocked_lanes) * lane_penalty +
                               static_cast<double>(seat.blocked_diff) * diff_penalty +
                               static_cast<double>(seat.blocked_sw + seat.under_field + seat.loop_cross) * sw_penalty +
                               static_cast<double>(seat.same_face_emi) * emi_penalty +
                               static_cast<double>(seat.opposite_active) * active_penalty +
                               static_cast<double>(seat.blocked_shield) * shield_penalty;
            return static_cast<Nm>(eff / tol);
        };
        const auto loop_key = [&](const Seat& seat) {
            return std::make_tuple(seat.within ? 0 : 1,
                                   seat.pose.face == anchor.face ? 0 : 1,
                                   seat.under_field,
                                   seat.same_face_emi,
                                   seat.opposite_active,
                                   seat.blocked_shield,
                                   seat.blocked_diff,
                                   seat.blocked_sw,
                                   seat.loop_cross,
                                   seat.diff_span,
                                   seat.sum_euclid,
                                   seat.gap);
        };
        Seat start_seat{from, start.worst, 0, 0, start_blocked_diff, start_blocked_sw, start.total,
                        start.sum_euclid, start.ok, start_under_field, start_diff_span,
                        start_same_face_emi, start_loop_cross, 0};
        start_seat.opposite_active = start_opposite_active;
        start_seat.blocked_shield = start_blocked_shield;
        const auto start_loop_key = loop_key(start_seat);
        const bool from_faced = all_faced_fast(from_gate, from.face);
        const std::size_t start_soft_hits =
            start_blocked_diff + start_blocked_sw + start_under_field + start_same_face_emi + start_loop_cross +
            start_opposite_active + start_blocked_shield;
        const auto seats_on = [&](const std::vector<Point>& offsets, bool include_in_place) {
            std::vector<Seat> seats;
            const auto consider = [&](const Pose& pose) {
                const PartLocal& loc = locals[pose.face == Face::top ? 0 : 1][static_cast<std::size_t>(pose.turn)];
                const Box gate = shifted(loc.gate, pose.at);
                if (loc.has_pads && !inside(shifted(loc.pad_hull, pose.at), pad_limit)) return;
                if (!part_item.edge && problem.rules.edge_setback > 0 && !inside(gate, gate_limit)) return;
                if (!part_item.edge && !loc.has_pads && !inside(gate, outline)) return;
                if (pose.face == anchor.face && overlaps_court_boxes(anchor_courts, loc.court_boxes, pose.at)) return;
                if (!all_faced_fast(gate, pose.face)) return;
                const GapScore score = measure_fast(loc, pose.at);
                const std::size_t blocked_diff = count_corridors_box(gate, pose.face, anchor.face, diff_corridors);
                const std::size_t blocked_sw = count_corridors_box(gate, pose.face, anchor.face, sw_corridors);
                const std::size_t under_field = count_under(gate, pose.face);
                const std::size_t same_face_emi = count_emi(gate, pose.face);
                const std::size_t loop_cross =
                    (check_loop_cross ? local_loop_crosses_at(problem, loop_ref, part, pose) : 0) +
                    diff_passive_crosses(problem, diff_cross_ref, part, pose);
                const std::size_t opposite_active = count_opposite_active(active_boxes, gate, pose.face);
                const std::size_t blocked_shield = connector_shield_hits(problem, shield_ref, part, pose);
                const double cand_diff_span = diff_span_of(pose);
                if (!sibs.empty()) {
                    Seat cand{pose, score.worst, 0, 0, blocked_diff, blocked_sw, score.total, score.sum_euclid,
                              score.ok, under_field, cand_diff_span, same_face_emi, loop_cross, 0};
                    cand.opposite_active = opposite_active;
                    cand.blocked_shield = blocked_shield;
                    if (!from_faced || !same_face_start || loop_key(cand) < start_loop_key) seats.push_back(cand);
                    return;
                }
                const std::size_t cand_soft_hits =
                    blocked_diff + blocked_sw + under_field + same_face_emi + loop_cross + opposite_active +
                    blocked_shield;
                const bool improves_corridor =
                    score.ok && (cand_soft_hits < start_soft_hits || blocked_shield < start_blocked_shield);
                const bool improves_diff_span =
                    center_diff && score.ok && cand_soft_hits <= start_soft_hits &&
                    cand_diff_span + diff_eps < start_diff_span;
                const bool improves_gap = !all_met_start &&
                                          (score.worst < before || (score.worst == before && score.total < before_sum) || !from_faced);
                if (improves_gap || improves_corridor || improves_diff_span) {
                    Nm ret = 0;
                    if (score.ok && ret_pad && !ret_targets.empty()) {
                        const Box rbox = shifted(loc.ret_box, pose.at);
                        Nm best_ret = std::numeric_limits<Nm>::max();
                        for (const Box& target_box : ret_targets) best_ret = std::min(best_ret, squared_gap(rbox, target_box));
                        if (best_ret != std::numeric_limits<Nm>::max())
                            ret = static_cast<Nm>(std::sqrt(static_cast<double>(best_ret)));
                    }
                    const std::size_t blocked =
                        score.ok ? count_lanes_box(gate, pose.face, anchor.face, sig_lanes) : 0;
                    Seat cand{pose, score.worst, ret, blocked, blocked_diff, blocked_sw, score.total,
                              score.sum_euclid, score.ok, under_field, cand_diff_span, same_face_emi, loop_cross, 0};
                    cand.opposite_active = opposite_active;
                    cand.blocked_shield = blocked_shield;
                    if (score.ok) cand.tier = tier_of(cand);
                    seats.push_back(cand);
                }
            };
            if (include_in_place && !sibs.empty() && same_face_start) {
                for (int turn = 0; turn < turn_count; ++turn) {
                    const Pose pose{from.at, static_cast<Turn>(turn), anchor.face};
                    if (pose != from) consider(pose);
                }
            }
            for (const Point by : offsets)
                for (const Face face : {Face::bottom, Face::top}) {
                    if (face != from.face && !flips) continue;
                    if (pin_same_face && face != anchor.face) continue;
                    for (int turn = 0; turn < turn_count; ++turn)
                        consider(Pose{shifted(target, by), static_cast<Turn>(turn), face});
                }
            const bool low_profile = part_item.height.value_or(0) <= to_nm(constants::low_profile_height.value);
            const bool prefer_bottom = low_profile && problem.parts[rule.anchor].module;
            if (!sibs.empty()) {
                std::stable_sort(seats.begin(), seats.end(), [&](const Seat& a, const Seat& b) {
                    return loop_key(a) < loop_key(b);
                });
            } else if (center_diff) {
                std::stable_sort(seats.begin(), seats.end(), [&](const Seat& a, const Seat& b) {
                    if (a.within != b.within) return a.within;
                    if (a.under_field != b.under_field) return a.under_field < b.under_field;
                    if (a.same_face_emi != b.same_face_emi) return a.same_face_emi < b.same_face_emi;
                    if (a.blocked_shield != b.blocked_shield) return a.blocked_shield < b.blocked_shield;
                    if (a.blocked_diff != b.blocked_diff) return a.blocked_diff < b.blocked_diff;
                    if (a.blocked_sw != b.blocked_sw) return a.blocked_sw < b.blocked_sw;
                    if (a.within && std::fabs(a.diff_span - b.diff_span) > diff_eps) return a.diff_span < b.diff_span;
                    if (a.gap != b.gap) return a.gap < b.gap;
                    return a.sum_gap < b.sum_gap;
                });
            } else {
                std::stable_sort(seats.begin(), seats.end(), [&](const Seat& a, const Seat& b) {
                    if (a.within != b.within) return a.within;
                    if (a.within) {
                        if (a.under_field != b.under_field) return a.under_field < b.under_field;
                        if (a.same_face_emi != b.same_face_emi) return a.same_face_emi < b.same_face_emi;
                        if (prefer_bottom && a.pose.face != b.pose.face) return a.pose.face == Face::bottom;
                        if (a.tier != b.tier) return a.tier < b.tier;
                        if (low_profile && !prefer_bottom && a.pose.face != b.pose.face) return a.pose.face == anchor.face;
                        if (a.return_gap != b.return_gap) return a.return_gap < b.return_gap;
                    }
                    if (a.gap != b.gap) return a.gap < b.gap;
                    return a.sum_gap < b.sum_gap;
                });
            }
            return seats;
        };
        bool seated = false;
        std::size_t tries = 0;
        std::size_t probe_scans = 0;
        const bool may_evict = !all_met_start || start_soft_hits > 0 || center_diff;
        const bool is_boot_loop = rule.hot_tier == LoopTier::boot_cap && !sibs.empty();
        for (const Seat& seat : seats_on(ring->second, true)) {
            if (kernel.crowds_escape(part, seat.pose)) continue;
            const bool evict_seat =
                seat.within ||
                ((is_boot_loop || (diff_cross_ref.active() && !sibs.empty())) &&
                 seat.sum_euclid + diff_eps < start.sum_euclid) ||
                (start_blocked_shield > 0 && seat.blocked_shield < start_blocked_shield);
            if (!served[part].empty()) {
                seated = kernel.move_many(train(part, seat.pose)) || kernel.move(part, seat.pose);
            } else if (kernel.move(part, seat.pose)) {
                seated = true;
            } else if (may_evict && evict_seat && tries < static_cast<std::size_t>(constants::evict_tries.value) &&
                       probe_scans < probe_cap) {
                ++probe_scans;
                const auto probe = evictable_probe(kernel, part, seat.pose, settled, true, &rule);
                if (!probe) continue;
                ++tries;
                seated = apply_evict(kernel, part, seat.pose, *probe, settled, aside, report.moved_aside,
                                     pitch, radius, &rule);
            }
            if (seated) break;
        }
        if (!seated && !all_met_start) {
            Nm apart = pad_gap_length(problem, rule, kernel.placement());
            for (const PadGap* sib : sibs) apart = std::max(apart, pad_gap_length(problem, *sib, kernel.placement()));
            const Nm coarse = static_cast<Nm>(constants::far_pitch.value);
            for (Nm wide = radius * 2; !seated && wide / 2 < apart; wide *= 2)
                for (const Seat& seat : seats_on(seat_ring(coarse, wide, {0, 0}), false)) {
                    if (kernel.crowds_escape(part, seat.pose)) continue;
                    seated = served[part].empty()
                                 ? kernel.move(part, seat.pose)
                                 : (kernel.move_many(train(part, seat.pose)) || kernel.move(part, seat.pose));
                    if (seated) {
                        ++report.far_seated;
                        break;
                    }
                }
        }
        settled[part] = 1;
        if (!seated) continue;
        ++report.seated;
        if (from.face == Face::top && kernel.placement()[part].face == Face::bottom) ++report.to_rear;
    }
    std::map<std::size_t, std::vector<std::size_t>> siblings;
    for (const std::size_t index : order) {
        if (met(rules[index])) continue;
        auto& list = siblings[rules[index].anchor];
        if (std::none_of(list.begin(), list.end(), [&](std::size_t prev) { return rules[prev].member == rules[index].member; }))
            list.push_back(index);
    }
    const Nm near_radius = std::max(reach, static_cast<Nm>(constants::ring_limit.value));
    const std::vector<Point> near = seat_ring(pitch, near_radius, {0, 0});
    const auto part_area = [&](std::size_t part) {
        const Box gate = problem.footprints[problem.parts[part].footprint].top.gate_box;
        return static_cast<double>(gate.width()) * static_cast<double>(gate.height());
    };
    for (const auto& [owner, wanting] : siblings) {
        if (wanting.size() < 2) continue;
        const Snapshot before = kernel.snapshot();
        std::vector<std::size_t> to_park;
        const auto& wanting_ref = wanting;
        for (const std::size_t index : wanting_ref) {
            const std::size_t part = rules[index].member;
            const bool all_followers_wanting = std::all_of(served[part].begin(), served[part].end(), [&](std::size_t follower) {
                return std::any_of(wanting_ref.begin(), wanting_ref.end(), [&](std::size_t w) { return rules[w].member == follower; });
            });
            if (problem.parts[part].fixed || !all_followers_wanting) continue;
            if (!kernel.movable_alone(part) && !kernel.release(part)) continue;
            to_park.push_back(index);
        }
        if (to_park.size() < 2) {
            kernel.restore(before);
            continue;
        }
        std::vector<char> in_park(problem.parts.size(), 0), is_sib_anchor(problem.parts.size(), 0);
        for (const std::size_t index : to_park) in_park[rules[index].member] = 1;
        for (const std::size_t index : to_park) {
            for (const PadGap* sib : part_siblings(rules[index]))
                if (in_park[sib->anchor]) is_sib_anchor[sib->anchor] = 1;
        }
        std::stable_sort(to_park.begin(), to_park.end(), [&](std::size_t a, std::size_t b) {
            if (rules[a].limit != rules[b].limit) return rules[a].limit < rules[b].limit;
            if (is_sib_anchor[rules[a].member] != is_sib_anchor[rules[b].member])
                return is_sib_anchor[rules[a].member] > is_sib_anchor[rules[b].member];
            const double area_a = part_area(rules[a].member), area_b = part_area(rules[b].member);
            if (area_a != area_b) return area_a > area_b;
            return a < b;
        });
        for (const std::size_t index : to_park) kernel.park(rules[index].member);
        bool all_reseated = true;
        for (const std::size_t index : to_park) {
            const PadGap& rule = rules[index];
            const std::size_t part = rule.member;
            const Part& part_item = problem.parts[part];
            const std::vector<const PadGap*> all_sibs = part_siblings(rule);
            std::vector<const PadGap*> sibs;
            for (const PadGap* sib : all_sibs)
                if (!kernel.parked(sib->anchor)) sibs.push_back(sib);
            const Pose from = before.placement[part];
            const Pose anchor = kernel.placement()[owner];
            const std::vector<Box> anchor_boxes = named_boxes(problem, owner, anchor, rule.anchor_names);
            std::vector<std::vector<Box>> sib_anchor_boxes;
            std::vector<Box> sib_regions;
            std::vector<Face> sib_faces;
            std::vector<Box> pins = anchor_boxes;
            for (const PadGap* sib : sibs) {
                const Pose& sp = kernel.placement()[sib->anchor];
                sib_faces.push_back(sp.face);
                sib_regions.push_back(under_region_box(problem, kernel.board(), sib->anchor, sp));
                std::vector<Box> extra = named_boxes(problem, sib->anchor, sp, sib->anchor_names);
                if (settled[sib->anchor] || sib_anchor_met(sib->anchor, owner))
                    pins.insert(pins.end(), extra.begin(), extra.end());
                sib_anchor_boxes.push_back(std::move(extra));
            }
            if (pins.empty()) {
                all_reseated = false;
                break;
            }
            Box pin = pins.front();
            for (const auto& box : pins) pin = united(pin, box);
            const Point target{(pin.x0 + pin.x1) / 2, (pin.y0 + pin.y1) / 2};
            const Box owner_region = under_region_box(problem, kernel.board(), owner, anchor);
            const bool flips = !part_item.fixed && !part_item.top_only && problem.footprints[part_item.footprint].flippable;
            const bool pin_same_face = rule.same_face && !rule.or_under;
            const auto ret_pad = plane_return_pad(problem, part);
            const std::vector<Box> ret_targets = ret_pad ? return_targets_for(kernel, owner, anchor, ret_pad->second)
                                                         : std::vector<Box>{};
            const std::vector<Box> sig_lanes = owner_signal_lanes(problem, owner, anchor, part);
            const std::vector<SwCorridor> diff_corridors =
                diff_pair_corridors(kernel, owner, anchor, part, all_diff_pairs);
            const std::vector<SwCorridor> sw_corridors = sw_node_corridors(kernel, owner, anchor, part);
            const auto source_boxes = build_source_boxes(part);
            const bool check_under = !part_item.field_source && !part_item.field_sensitive && !field_source_parts.empty();
            const bool check_emi = part_item.field_sensitive && !part_item.field_source && !field_source_parts.empty();
            const bool check_loop_cross = is_local_ic_loop_part(problem, part);
            const LocalLoopRef loop_ref = check_loop_cross ? local_loop_ref(kernel, part) : LocalLoopRef{};
            const DiffPassiveCrossRef diff_cross_ref = diff_passive_cross_ref(kernel, part, diff_couples);
            const ConnectorShieldRef shield_ref = connector_shield_ref(problem, owner, anchor, part);
            const auto active_boxes = opposite_active_boxes(kernel, part);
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
            const Nm rule_limit_sq = squared(rule.limit);
            std::vector<Nm> sib_limit_sq;
            sib_limit_sq.reserve(sibs.size());
            for (const PadGap* sib : sibs) sib_limit_sq.push_back(squared(sib->limit));
            std::vector<Seat> seats;
            for (const Point by : near) {
                const Point at = shifted(target, by);
                for (const Face face : {Face::bottom, Face::top}) {
                    if (face != from.face && !flips) continue;
                    if (pin_same_face && face != anchor.face) continue;
                    const std::size_t fi = face == Face::top ? 0 : 1;
                    for (int turn = 0; turn < turn_count; ++turn) {
                        const PartLocal& loc = locals[fi][static_cast<std::size_t>(turn)];
                        const Box gate = shifted(loc.gate, at);
                        if (loc.has_pads && !inside(shifted(loc.pad_hull, at), pad_limit)) continue;
                        if (!part_item.edge && problem.rules.edge_setback > 0 && !inside(gate, gate_limit)) continue;
                        if (!part_item.edge && !loc.has_pads && !inside(gate, outline)) continue;
                        if (rule.same_face && face != anchor.face &&
                            (!rule.or_under || !box_in_under_region(gate, owner_region, under_margin)))
                            continue;
                        bool sibs_faced = true;
                        for (std::size_t si = 0; si < sibs.size(); ++si) {
                            if (sibs[si]->same_face && face != sib_faces[si] &&
                                (!sibs[si]->or_under || !box_in_under_region(gate, sib_regions[si], under_margin))) {
                                sibs_faced = false;
                                break;
                            }
                        }
                        if (!sibs_faced) continue;
                        Nm gap = fast_squared_gap(anchor_boxes, loc.rule_boxes, at);
                        if (gap > rule_limit_sq) continue;
                        Nm total = gap;
                        double sum_euclid = std::sqrt(static_cast<double>(gap));
                        bool ok = true;
                        for (std::size_t si = 0; si < sibs.size(); ++si) {
                            const Nm sib_gap = fast_squared_gap(sib_anchor_boxes[si], loc.sib_boxes[si], at);
                            if (sib_gap > sib_limit_sq[si]) {
                                ok = false;
                                break;
                            }
                            gap = std::max(gap, sib_gap);
                            total += sib_gap;
                            sum_euclid += std::sqrt(static_cast<double>(sib_gap));
                        }
                        if (!ok) continue;
                        const Pose pose{at, static_cast<Turn>(turn), face};
                        Nm ret = 0;
                        if (ret_pad && !ret_targets.empty()) {
                            const Box rbox = shifted(loc.ret_box, at);
                            Nm best_ret = std::numeric_limits<Nm>::max();
                            for (const Box& target_box : ret_targets) best_ret = std::min(best_ret, squared_gap(rbox, target_box));
                            if (best_ret != std::numeric_limits<Nm>::max())
                                ret = static_cast<Nm>(std::sqrt(static_cast<double>(best_ret)));
                        }
                        const std::size_t blocked = count_lanes_box(gate, face, anchor.face, sig_lanes);
                        const std::size_t blocked_diff = count_corridors_box(gate, face, anchor.face, diff_corridors);
                        const std::size_t blocked_sw = count_corridors_box(gate, face, anchor.face, sw_corridors);
                        std::size_t under_field = 0;
                        if (check_under)
                            for (const Box& sb : source_boxes[face == Face::top ? 1 : 0])
                                if (overlaps(gate, sb)) ++under_field;
                        std::size_t same_face_emi = 0;
                        if (check_emi)
                            for (const Box& sb : source_boxes[face == Face::top ? 0 : 1])
                                if (!gap_at_least(gate, sb, emi_reach)) ++same_face_emi;
                        const std::size_t loop_cross =
                            (check_loop_cross ? local_loop_crosses_at(problem, loop_ref, part, pose) : 0) +
                            diff_passive_crosses(problem, diff_cross_ref, part, pose);
                        const std::size_t opposite_active = count_opposite_active(active_boxes, gate, face);
                        const std::size_t blocked_shield = connector_shield_hits(problem, shield_ref, part, pose);
                        const double eff = std::sqrt(static_cast<double>(gap)) +
                                           static_cast<double>(blocked) * lane_penalty +
                                           static_cast<double>(blocked_diff) * diff_penalty +
                                           static_cast<double>(blocked_sw + under_field + loop_cross) * sw_penalty +
                                           static_cast<double>(same_face_emi) * emi_penalty +
                                           static_cast<double>(opposite_active) * active_penalty +
                                           static_cast<double>(blocked_shield) * shield_penalty;
                        seats.push_back({pose, gap, ret, blocked, blocked_diff, blocked_sw, total, sum_euclid, true,
                                         under_field, 0.0, same_face_emi, loop_cross, static_cast<Nm>(eff / tol),
                                         opposite_active, blocked_shield});
                    }
                }
            }
            std::stable_sort(seats.begin(), seats.end(), [&](const Seat& a, const Seat& b) {
                if (!sibs.empty()) {
                    const auto key = [&](const Seat& s) {
                        return std::make_tuple(s.pose.face == anchor.face ? 0 : 1, s.under_field, s.same_face_emi,
                                               s.opposite_active, s.blocked_shield, s.blocked_diff, s.blocked_sw,
                                               s.loop_cross, s.sum_euclid, s.gap);
                    };
                    return key(a) < key(b);
                }
                if (a.under_field != b.under_field) return a.under_field < b.under_field;
                if (a.same_face_emi != b.same_face_emi) return a.same_face_emi < b.same_face_emi;
                if (a.tier != b.tier) return a.tier < b.tier;
                if (a.return_gap != b.return_gap) return a.return_gap < b.return_gap;
                if (a.gap != b.gap) return a.gap < b.gap;
                return a.sum_gap < b.sum_gap;
            });
            bool placed_part = false;
            for (const Seat& seat : seats) {
                if (kernel.crowds_escape(part, seat.pose)) continue;
                if (kernel.seat(part, seat.pose)) {
                    placed_part = true;
                    break;
                }
            }
            if (!placed_part) {
                all_reseated = false;
                break;
            }
        }
        const bool legal = all_reseated &&
                           std::none_of(to_park.begin(), to_park.end(), [&](std::size_t index) {
                               const std::size_t part = rules[index].member;
                               return kernel.parked(part) || kernel.breach(part).has_value();
                           }) &&
                           std::none_of(wanting.begin(), wanting.end(), [&](std::size_t index) {
                               return kernel.breach(rules[index].member).has_value();
                           });
        if (!legal) {
            kernel.restore(before);
            continue;
        }
        for (const std::size_t index : wanting)
            if (met(rules[index])) ++report.together;
    }
    orient_inline_and_bypass_parts(problem, kernel);
    for (const std::size_t index : order)
        if (met(rules[index])) ++report.met_after;
    report.routed_after = kernel.routed_length();
    return report;
}

bool takes_seat(Kernel& kernel, std::size_t guest, const Pose& seat, const std::vector<Point>& aside) {
    std::size_t moved = 0;
    return evicts(kernel, guest, seat, std::vector<char>(kernel.problem().parts.size(), 0), aside, moved);
}

}
