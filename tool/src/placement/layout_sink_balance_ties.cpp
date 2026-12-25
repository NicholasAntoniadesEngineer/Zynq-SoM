#include "layout_sink_internal.hpp"

namespace schgen::layout::sink_detail {
namespace {

std::vector<FaceTie> collect_face_ties(const Kernel& kernel, const std::vector<char>& leaves, bool wide) {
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

bool cluster_field_shadow(const Kernel& kernel, const BalanceGraph& graph, const std::vector<Move>& moves) {
    if (graph.field_sources.empty()) return false;
    const Problem& problem = kernel.problem();
    const std::size_t count = problem.parts.size();
    std::vector<char> in_set(count, 0);
    for (const Move& move : moves) in_set[move.part] = 1;
    for (const Move& move : moves) {
        const Part& item = problem.parts[move.part];
        const Box gate = gate_at(problem, move.part, move.pose);
        if (item.field_source) {
            for (std::size_t other = 0; other < count; ++other) {
                if (in_set[other] || kernel.parked(other) || problem.parts[other].field_source) continue;
                const Pose& other_pose = kernel.placement()[other];
                if (other_pose.face != move.pose.face && overlaps(gate, gate_at(problem, other, other_pose))) return true;
            }
        } else if (!item.field_sensitive) {
            for (const std::size_t source : graph.field_sources) {
                if (in_set[source] || kernel.parked(source)) continue;
                const Pose& source_pose = kernel.placement()[source];
                if (source_pose.face != move.pose.face && overlaps(gate, gate_at(problem, source, source_pose)))
                    return true;
            }
        }
    }
    return false;
}

bool cluster_active_shadow(const Kernel& kernel, const BalanceGraph& graph, const std::vector<Move>& moves) {
    if (graph.active_guests.empty() || graph.active_hosts.empty()) return false;
    const Problem& problem = kernel.problem();
    std::vector<char> in_set(problem.parts.size(), 0);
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
        if (guest && stacked(graph.active_hosts)) return true;
        if (host && stacked(graph.active_guests)) return true;
    }
    return false;
}

bool scan_path_or_top_led(const Problem& problem, const std::vector<PadGap>& rules,
                          const std::vector<char>& in_set, std::size_t set_size) {
    for (const PadGap& rule : rules) {
        if (in_set[rule.anchor] == in_set[rule.member]) continue;
        const std::size_t ext = in_set[rule.anchor] ? rule.member : rule.anchor;
        if (rule.path) return true;
        if (set_size == 1 && problem.parts[ext].top_only && problem.parts[ext].part_class == PartClass::led)
            return true;
    }
    return false;
}

}

const char* pinned_as(const Problem& problem, std::size_t part) {
    const Part& item = problem.parts[part];
    const Footprint& footprint = problem.footprints[item.footprint];
    if (item.fixed) return "fixed";
    if (item.top_only) return "top-only";
    if (!footprint.flippable) return "unmirrorable";
    if (!mirrors_across_x(footprint)) return "axis-less";
    return nullptr;
}

std::size_t balance_root(std::vector<std::size_t>& parent, std::size_t part) {
    while (parent[part] != part) part = parent[part] = parent[parent[part]];
    return part;
}

BalanceGraph build_balance_graph(const Kernel& kernel, bool wide) {
    const Problem& problem = kernel.problem();
    const std::size_t count = problem.parts.size();
    BalanceGraph graph;
    std::vector<char> face_tied(count, 0);
    graph.leaves.assign(count, 0);
    for (const auto& rule : problem.constraints.nearest_gaps)
        if (rule.same_face) {
            face_tied[rule.anchor] = 1;
            for (const std::size_t member : rule.members) face_tied[member] = 1;
        }
    for (const auto& rule : problem.constraints.face_pairs) face_tied[rule.first] = face_tied[rule.second] = 1;
    for (std::size_t part = 0; part < count; ++part)
        graph.leaves[part] = wide && pinned_as(problem, part) && !face_tied[part] && !kernel.movable_alone(part) &&
                             kernel.releasable(part);
    graph.ties = collect_face_ties(kernel, graph.leaves, wide);
    graph.parent.resize(count);
    for (std::size_t part = 0; part < count; ++part) graph.parent[part] = part;
    for (const FaceTie& tie : graph.ties) {
        const std::size_t a = balance_root(graph.parent, tie.first);
        const std::size_t b = balance_root(graph.parent, tie.second);
        if (a != b) graph.parent[std::max(a, b)] = std::min(a, b);
    }
    graph.sets.resize(count);
    for (std::size_t part = 0; part < count; ++part) graph.sets[balance_root(graph.parent, part)].push_back(part);
    for (std::size_t part = 0; part < count; ++part) {
        if (problem.parts[part].field_source) graph.field_sources.push_back(part);
        if (opposite_active_guest(problem.parts[part])) graph.active_guests.push_back(part);
        if (opposite_active_host(problem.parts[part])) graph.active_hosts.push_back(part);
    }
    return graph;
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
    text += pinned.empty() ? ": on top while " + name(*holder)
                           : ": held on top by " + std::string(pinned_as(problem, *holder)) + " " + name(*holder);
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

std::size_t release_leavers(Kernel& kernel, const BalanceGraph& graph, const std::vector<std::size_t>& members) {
    std::vector<std::size_t> out;
    for (const auto& reserve : kernel.problem().reserves) {
        const bool shared = std::any_of(reserve.members.begin(), reserve.members.end(), [&](std::size_t member) {
            return !graph.leaves[member] && !kernel.movable_alone(member) &&
                   std::find(members.begin(), members.end(), member) != members.end();
        });
        if (!shared) continue;
        for (const std::size_t member : reserve.members)
            if (graph.leaves[member] && !kernel.movable_alone(member) &&
                std::find(out.begin(), out.end(), member) == out.end())
                out.push_back(member);
    }
    std::size_t freed = 0;
    for (const std::size_t part : out)
        if (kernel.release(part)) ++freed;
    return freed;
}

bool free_set(const Problem& problem, const std::vector<std::size_t>& members) {
    return std::none_of(members.begin(), members.end(),
                        [&](std::size_t part) { return pinned_as(problem, part) != nullptr; });
}

double gain_of(const Kernel& kernel, const std::vector<std::size_t>& members) {
    const Problem& problem = kernel.problem();
    double gain = 0;
    for (const std::size_t part : members) {
        const double area = area_mm2(gate_at(problem, part, kernel.placement()[part]));
        gain += kernel.placement()[part].face == Face::top ? area : -area;
    }
    return gain;
}

std::vector<BalanceFrame> cluster_frames(const Kernel& kernel, const std::vector<std::size_t>& members) {
    const Problem& problem = kernel.problem();
    std::size_t along_x = 0, along_y = 0;
    for (const std::size_t part : members) {
        const Part& item = problem.parts[part];
        if (!item.edge) continue;
        const Pose& pose = kernel.placement()[part];
        (turned(item.edge->mouth_on(pose.face), pose.turn).x != 0 ? along_x : along_y) += 1;
    }
    std::vector<BalanceFrame> frames;
    if (along_x != 0 && along_y != 0) return frames;
    if (along_x != 0 || along_y != 0) {
        frames.push_back({along_x == 0, Turn::none});
        return frames;
    }
    for (const Turn turn : {Turn::none, Turn::quarter})
        for (const bool about_x : {true, false}) frames.push_back({about_x, turn});
    return frames;
}

std::vector<Move> swapped_cluster_moves(const Kernel& kernel, const std::vector<std::size_t>& members,
                                        const BalanceFrame& frame) {
    const Problem& problem = kernel.problem();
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
}

bool cluster_crowds_escape(const Kernel& kernel, const std::vector<Move>& moves) {
    std::vector<char> in_set(kernel.problem().parts.size(), 0);
    for (const Move& move : moves) in_set[move.part] = 1;
    return std::any_of(moves.begin(), moves.end(), [&](const Move& move) {
        return kernel.crowds_escape(move.part, move.pose, &in_set);
    });
}

bool cluster_shadowed(const Kernel& kernel, const BalanceGraph& graph, const std::vector<Move>& moves) {
    return cluster_field_shadow(kernel, graph, moves) || cluster_active_shadow(kernel, graph, moves);
}

bool has_external_path_or_top_led(const Problem& problem, const std::vector<std::size_t>& members) {
    std::vector<char> in_set(problem.parts.size(), 0);
    for (const std::size_t part : members) in_set[part] = 1;
    return scan_path_or_top_led(problem, problem.constraints.soft_gaps, in_set, members.size()) ||
           scan_path_or_top_led(problem, problem.constraints.pad_gaps, in_set, members.size());
}

bool try_sorted_grid_candidates(Kernel& kernel, const BalanceGraph& graph,
                                const std::vector<std::vector<Move>>& frame_mirrors,
                                std::vector<GridCandidate>& cands, bool single_shadow_pass, bool avoid_shadow,
                                bool& skipped_shadow) {
    const std::size_t limit = std::min(cands.size(), static_cast<std::size_t>(constants::rehome_tries.value));
    if (limit < cands.size())
        std::partial_sort(cands.begin(), cands.begin() + static_cast<std::ptrdiff_t>(limit), cands.end(),
                          [](const GridCandidate& a, const GridCandidate& b) { return a.dist < b.dist; });
    else
        std::sort(cands.begin(), cands.end(),
                  [](const GridCandidate& a, const GridCandidate& b) { return a.dist < b.dist; });
    const auto run_pass = [&](bool check_shadow) {
        for (std::size_t ci = 0; ci < limit; ++ci) {
            std::vector<Move> moves = frame_mirrors[cands[ci].frame];
            for (auto& move : moves) move.pose.at = shifted(move.pose.at, cands[ci].by);
            if (cluster_crowds_escape(kernel, moves)) continue;
            if (check_shadow && cluster_shadowed(kernel, graph, moves)) {
                skipped_shadow = true;
                continue;
            }
            if (kernel.move_many(moves)) return true;
        }
        return false;
    };
    if (single_shadow_pass) return run_pass(avoid_shadow);
    return run_pass(true) || (skipped_shadow && run_pass(false));
}

}
