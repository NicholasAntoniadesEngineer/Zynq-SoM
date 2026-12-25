#include "layout_sink_internal.hpp"

namespace schgen::layout {
namespace {

double face_area_mm2(const Kernel& kernel, Face face) {
    const Problem& problem = kernel.problem();
    double total = 0;
    for (std::size_t part = 0; part < problem.parts.size(); ++part)
        if (kernel.placement()[part].face == face) total += area_mm2(gate_at(problem, part, kernel.placement()[part]));
    if (face == Face::top && kernel.board().module_body) total += area_mm2(*kernel.board().module_body);
    return total;
}

std::vector<sink_detail::BalanceCandidate> collect_balance_candidates(const Kernel& kernel,
                                                                      const sink_detail::BalanceGraph& graph,
                                                                      bool wide, BalanceReport& report) {
    const Problem& problem = kernel.problem();
    std::vector<sink_detail::BalanceCandidate> candidates;
    for (std::size_t lead = 0; lead < problem.parts.size(); ++lead) {
        const auto& members = graph.sets[lead];
        if (members.empty()) continue;
        const bool straddles = std::any_of(members.begin(), members.end(), [&](std::size_t part) {
            return kernel.placement()[part].face == Face::bottom;
        });
        if (!sink_detail::free_set(problem, members) || (!wide && straddles)) {
            double area = 0;
            for (const std::size_t part : members)
                if (kernel.placement()[part].face == Face::top && !sink_detail::pinned_as(problem, part))
                    area += area_mm2(gate_at(problem, part, kernel.placement()[part]));
            if (area > 0)
                report.kept_on_top.emplace_back(
                    area, sink_detail::held_by(problem, kernel.placement(), members, graph.ties));
            continue;
        }
        const double gain = sink_detail::gain_of(kernel, members);
        if (gain > 0) {
            double tallest = 0;
            for (const std::size_t part : members) tallest = std::max(tallest, to_mm(problem.parts[part].height.value_or(0)));
            candidates.push_back({lead, gain, gain / (1.0 + tallest)});
        }
    }
    std::stable_sort(candidates.begin(), candidates.end(),
                     [](const sink_detail::BalanceCandidate& a, const sink_detail::BalanceCandidate& b) {
                         return a.score != b.score ? a.score > b.score : a.area > b.area;
                     });
    return candidates;
}

void record_in_place_blocker(Kernel& kernel, const std::vector<std::size_t>& members, const std::vector<Move>& moves,
                             std::map<std::string, std::size_t>& blocked) {
    const Problem& problem = kernel.problem();
    const std::size_t count = problem.parts.size();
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

bool try_cluster_in_place(Kernel& kernel, const sink_detail::BalanceGraph& graph, const std::vector<Point>& near,
                          const std::vector<std::size_t>& members, const std::string& lead, std::string& why) {
    const std::vector<sink_detail::BalanceFrame> frames = sink_detail::cluster_frames(kernel, members);
    if (frames.empty()) {
        why = lead + ": edge parts face both axes";
        return false;
    }
    const std::vector<Move> mirror = sink_detail::swapped_cluster_moves(kernel, members, frames.front());
    std::map<std::string, std::size_t> blocked;
    std::size_t sampled = 0;
    bool skipped_shadow = false;
    for (const bool avoid_shadow : {true, false}) {
        if (!avoid_shadow && !skipped_shadow) break;
        for (const Point by : near) {
            std::vector<Move> moves = mirror;
            for (auto& move : moves) move.pose.at = shifted(move.pose.at, by);
            if (sink_detail::cluster_crowds_escape(kernel, moves)) {
                if (avoid_shadow) ++blocked["crowds an escape on the other face"];
                continue;
            }
            if (avoid_shadow && sink_detail::cluster_shadowed(kernel, graph, moves)) {
                skipped_shadow = true;
                continue;
            }
            if (kernel.move_many(moves)) return true;
            if (!avoid_shadow || sampled++ >= static_cast<std::size_t>(constants::balance_samples.value)) continue;
            record_in_place_blocker(kernel, members, moves, blocked);
        }
    }
    why = lead + ": no mirrored seat within reach" + sink_detail::format_obstacle_tally(blocked);
    return false;
}

Point compute_module_pull_target(const Kernel& kernel, const std::vector<std::size_t>& members) {
    const Problem& problem = kernel.problem();
    std::vector<char> in_set(problem.parts.size(), 0);
    for (const std::size_t part : members) in_set[part] = 1;
    double tx = 0, ty = 0, tw = 0;
    for (const Net& net : problem.nets) {
        if (net.pull <= 0 || net.category == Category::plane) continue;
        const bool touches =
            std::any_of(net.pins.begin(), net.pins.end(), [&](const Pin& pin) { return in_set[pin.part] != 0; });
        if (!touches) continue;
        for (const Pin& pin : net.pins) {
            if (in_set[pin.part] || kernel.parked(pin.part)) continue;
            const Box b = gate_at(problem, pin.part, kernel.placement()[pin.part]);
            const double w = static_cast<double>(net.pull) * (problem.parts[pin.part].fixed ? 2.0 : 1.0);
            tx += w * static_cast<double>(b.x0 + b.x1) / 2.0;
            ty += w * static_cast<double>(b.y0 + b.y1) / 2.0;
            tw += w;
        }
    }
    const Box orig_hull = hull_at(problem, kernel.placement(), members);
    return tw > 0 ? Point{static_cast<Nm>(std::llround(tx / tw)), static_cast<Nm>(std::llround(ty / tw))}
                  : Point{(orig_hull.x0 + orig_hull.x1) / 2, (orig_hull.y0 + orig_hull.y1) / 2};
}

bool try_cluster_under_module(Kernel& kernel, const sink_detail::BalanceGraph& graph,
                              const std::vector<std::size_t>& members) {
    if (!kernel.board().module_body) return false;
    const Problem& problem = kernel.problem();
    const bool edge_bound = std::any_of(members.begin(), members.end(), [&](std::size_t part) {
        return problem.parts[part].edge.has_value() || problem.parts[part].corner.has_value();
    });
    if (edge_bound || sink_detail::has_external_path_or_top_led(problem, members)) return false;
    const std::vector<sink_detail::BalanceFrame> frames = sink_detail::cluster_frames(kernel, members);
    if (frames.empty()) return false;
    const Box body = *kernel.board().module_body;
    const Point target = compute_module_pull_target(kernel, members);
    const Box reach_box = grown(body, static_cast<Nm>(sink_detail::under_module_pull_reach.value));
    if (target.x < reach_box.x0 || target.x > reach_box.x1 || target.y < reach_box.y0 || target.y > reach_box.y1)
        return false;
    const Nm step = static_cast<Nm>(constants::far_pitch.value);
    std::vector<sink_detail::GridCandidate> cands;
    std::vector<std::vector<Move>> frame_mirrors;
    frame_mirrors.reserve(frames.size());
    for (std::size_t index = 0; index < frames.size(); ++index) {
        frame_mirrors.push_back(sink_detail::swapped_cluster_moves(kernel, members, frames[index]));
        const std::vector<Move>& mirror = frame_mirrors.back();
        Box mh = gate_at(problem, mirror.front().part, mirror.front().pose);
        for (const Move& m : mirror) mh = united(mh, gate_at(problem, m.part, m.pose));
        if (mh.width() > body.width() || mh.height() > body.height()) continue;
        const Nm min_dx = ((body.x0 - mh.x0) / step - 1) * step;
        const Nm max_dx = ((body.x1 - mh.x1) / step + 1) * step;
        const Nm min_dy = ((body.y0 - mh.y0) / step - 1) * step;
        const Nm max_dy = ((body.y1 - mh.y1) / step + 1) * step;
        for (Nm dx = min_dx; dx <= max_dx; dx += step)
            for (Nm dy = min_dy; dy <= max_dy; dy += step) {
                if (mh.x0 + dx < body.x0 || mh.x1 + dx > body.x1 || mh.y0 + dy < body.y0 || mh.y1 + dy > body.y1)
                    continue;
                const Nm cx = (mh.x0 + mh.x1) / 2 + dx, cy = (mh.y0 + mh.y1) / 2 + dy;
                cands.push_back(
                    {std::hypot(static_cast<double>(cx - target.x), static_cast<double>(cy - target.y)), index, {dx, dy}});
            }
    }
    if (cands.empty()) return false;
    bool skipped_shadow = false;
    return sink_detail::try_sorted_grid_candidates(kernel, graph, frame_mirrors, cands, false, true, skipped_shadow);
}

bool try_cluster_elsewhere(Kernel& kernel, const sink_detail::BalanceGraph& graph, const std::vector<Point>& near,
                           const std::vector<Point>& far, const std::vector<std::size_t>& members) {
    const Problem& problem = kernel.problem();
    const std::vector<sink_detail::BalanceFrame> frames = sink_detail::cluster_frames(kernel, members);
    const Box outline = kernel.board().outline();
    const Nm step = static_cast<Nm>(constants::rehome_pitch.value);
    const Box orig_hull = hull_at(problem, kernel.placement(), members);
    const Point orig_c{(orig_hull.x0 + orig_hull.x1) / 2, (orig_hull.y0 + orig_hull.y1) / 2};
    const bool allow_board_grid = !sink_detail::has_external_path_or_top_led(problem, members);
    bool skipped_shadow = false;
    for (const bool avoid_shadow : {true, false}) {
        if (!avoid_shadow && !skipped_shadow) break;
        for (const std::vector<Point>* ring : {&near, &far})
            for (std::size_t index = 0; index < frames.size(); ++index) {
                if (ring == &near && index == 0) continue;
                const std::vector<Move> mirror = sink_detail::swapped_cluster_moves(kernel, members, frames[index]);
                for (const Point by : *ring) {
                    std::vector<Move> moves = mirror;
                    for (auto& move : moves) move.pose.at = shifted(move.pose.at, by);
                    if (sink_detail::cluster_crowds_escape(kernel, moves)) continue;
                    if (avoid_shadow && sink_detail::cluster_shadowed(kernel, graph, moves)) {
                        skipped_shadow = true;
                        continue;
                    }
                    if (kernel.move_many(moves)) return true;
                }
            }
        if (!allow_board_grid) continue;
        std::vector<sink_detail::GridCandidate> board_cands;
        std::vector<std::vector<Move>> frame_mirrors;
        frame_mirrors.reserve(frames.size());
        for (std::size_t index = 0; index < frames.size(); ++index) {
            frame_mirrors.push_back(sink_detail::swapped_cluster_moves(kernel, members, frames[index]));
            const std::vector<Move>& mirror = frame_mirrors.back();
            Box mh = gate_at(problem, mirror.front().part, mirror.front().pose);
            for (const Move& m : mirror) mh = united(mh, gate_at(problem, m.part, m.pose));
            const Nm min_dx = ((outline.x0 - mh.x0) / step) * step, max_dx = ((outline.x1 - mh.x1) / step) * step;
            const Nm min_dy = ((outline.y0 - mh.y0) / step) * step, max_dy = ((outline.y1 - mh.y1) / step) * step;
            for (Nm dx = min_dx; dx <= max_dx; dx += step)
                for (Nm dy = min_dy; dy <= max_dy; dy += step) {
                    const Nm cx = (mh.x0 + mh.x1) / 2 + dx, cy = (mh.y0 + mh.y1) / 2 + dy;
                    const double dist = std::hypot(static_cast<double>(cx - orig_c.x), static_cast<double>(cy - orig_c.y));
                    if (dist > constants::balance_reach.value) board_cands.push_back({dist, index, {dx, dy}});
                }
        }
        if (sink_detail::try_sorted_grid_candidates(kernel, graph, frame_mirrors, board_cands, true, avoid_shadow,
                                                    skipped_shadow))
            return true;
    }
    return false;
}

std::vector<std::size_t> with_cluster_sets(const sink_detail::BalanceGraph& graph, std::vector<std::size_t> grown,
                                           std::vector<char>& taken, std::size_t partner) {
    auto parent = graph.parent;
    for (const std::size_t part : graph.sets[sink_detail::balance_root(parent, partner)])
        if (!taken[part]) {
            taken[part] = 1;
            grown.push_back(part);
        }
    return grown;
}

std::vector<std::size_t> contract_cluster_set(const Problem& problem, const sink_detail::BalanceGraph& graph,
                                              const std::vector<std::size_t>& members) {
    std::vector<char> taken(problem.parts.size(), 0);
    std::vector<std::size_t> grown = members;
    for (const std::size_t part : members) taken[part] = 1;
    for (std::size_t index = 0; index < grown.size(); ++index)
        for (const PadGap& tie : problem.constraints.pad_gaps) {
            if (tie.sense != Sense::at_most || (tie.anchor != grown[index] && tie.member != grown[index])) continue;
            const std::size_t partner = tie.anchor == grown[index] ? tie.member : tie.anchor;
            grown = with_cluster_sets(graph, std::move(grown), taken, partner);
        }
    return grown;
}

std::vector<std::size_t> exchange_cluster_set(Kernel& kernel, const sink_detail::BalanceGraph& graph,
                                              const std::vector<std::size_t>& members, std::string& why) {
    const Problem& problem = kernel.problem();
    const std::size_t count = problem.parts.size();
    std::vector<std::size_t> grown = members;
    for (std::size_t round = 0; round < static_cast<std::size_t>(constants::exchange_rounds.value); ++round) {
        const std::vector<sink_detail::BalanceFrame> frames = sink_detail::cluster_frames(kernel, grown);
        if (frames.empty() || !sink_detail::free_set(problem, grown)) return members;
        std::vector<char> taken(count, 0);
        for (const std::size_t part : grown) taken[part] = 1;
        std::vector<std::size_t> met;
        const Snapshot before = kernel.snapshot();
        if (!kernel.force(sink_detail::swapped_cluster_moves(kernel, grown, frames.front()))) {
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
        auto parent = graph.parent;
        for (const std::size_t other : met) {
            if (!sink_detail::free_set(problem, graph.sets[sink_detail::balance_root(parent, other)])) {
                why = problem.parts[other].reference + " is in the way and its cluster cannot change face";
                return members;
            }
            grown = with_cluster_sets(graph, std::move(grown), taken, other);
        }
        grown = contract_cluster_set(problem, graph, grown);
    }
    return grown;
}

void record_unflipped_cluster(double gain, bool wide, std::size_t freed, std::string& why, const std::string& wider_why,
                              const std::string& swap_why, BalanceReport& report) {
    if (freed > 0) why += "; " + std::to_string(freed) + " face-bound parts released from its copper field first";
    if (!wider_why.empty()) why += "; " + wider_why;
    if (why.empty()) return;
    if (wide) {
        std::ostringstream far_text;
        far_text << "; no rear seat in any turn within "
                 << to_mm(static_cast<Nm>(constants::balance_reach.value)) << " mm";
        why += far_text.str();
    }
    if (!swap_why.empty()) why += "; changing faces with what is under it: " + swap_why;
    report.kept_on_top.emplace_back(gain, why);
}

void record_flipped_cluster(const Kernel& kernel, const std::vector<Pose>& before,
                            const std::vector<std::size_t>& moved, std::size_t freed, double& top, double& rear,
                            BalanceReport& report) {
    const Problem& problem = kernel.problem();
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

void try_flip_candidate(Kernel& kernel, const sink_detail::BalanceGraph& graph, const std::vector<Point>& near,
                        const std::vector<Point>& far, bool wide, const sink_detail::BalanceCandidate& candidate,
                        double& top, double& rear, BalanceReport& report) {
    const Problem& problem = kernel.problem();
    const auto& members = graph.sets[candidate.lead];
    const std::string lead = problem.parts[candidate.lead].reference;
    const double gain = sink_detail::gain_of(kernel, members);
    if (gain <= 0) return;
    if (rear + gain > top - gain) {
        report.kept_on_top.emplace_back(gain, lead + ": the rear would hold more than the top");
        return;
    }
    const auto fits = [&](const std::vector<std::size_t>& set) {
        const double g = sink_detail::gain_of(kernel, set);
        return sink_detail::free_set(problem, set) && g > 0 && rear + g <= top - g;
    };
    std::string why, wider_why, swap_why;
    std::vector<std::size_t> moved = members;
    const Snapshot entry = kernel.snapshot();
    std::size_t freed = sink_detail::release_leavers(kernel, graph, members);
    bool flipped = (wide && try_cluster_under_module(kernel, graph, members)) ||
                   try_cluster_in_place(kernel, graph, near, members, lead, why);
    const std::vector<std::size_t> wider = contract_cluster_set(problem, graph, members);
    const bool grew = wider.size() > members.size() && fits(wider) &&
                      (wide || std::all_of(wider.begin(), wider.end(), [&](std::size_t part) {
                           return kernel.placement()[part].face == Face::top;
                       }));
    if (!flipped && grew) {
        freed += sink_detail::release_leavers(kernel, graph, wider);
        if ((wide && try_cluster_under_module(kernel, graph, wider)) ||
            try_cluster_in_place(kernel, graph, near, wider, lead + " with the parts its contracts tie to it", wider_why)) {
            flipped = true;
            moved = wider;
        }
    }
    const std::vector<std::size_t>& body = grew ? wider : members;
    if (!flipped && wide && try_cluster_elsewhere(kernel, graph, near, far, body)) {
        flipped = true;
        moved = body;
        ++report.shifted;
    }
    if (!flipped && wide) {
        const std::vector<std::size_t> grown = exchange_cluster_set(kernel, graph, body, swap_why);
        if (grown.size() > body.size() && fits(grown)) freed += sink_detail::release_leavers(kernel, graph, grown);
        if (grown.size() > body.size() && fits(grown) &&
            (try_cluster_in_place(kernel, graph, near, grown, lead, swap_why) ||
             try_cluster_elsewhere(kernel, graph, near, far, grown))) {
            flipped = true;
            moved = grown;
            ++report.exchanged;
        }
    }
    if (!flipped) {
        kernel.restore(entry);
        record_unflipped_cluster(gain, wide, freed, why, wider_why, swap_why, report);
        return;
    }
    record_flipped_cluster(kernel, entry.placement, moved, freed, top, rear, report);
}

}

BalanceReport balance_faces(Kernel& kernel, Nm pitch, Nm reach, BalanceScope scope) {
    const bool wide = scope == BalanceScope::anywhere;
    const sink_detail::BalanceGraph graph = sink_detail::build_balance_graph(kernel, wide);
    BalanceReport report;
    report.top_before = face_area_mm2(kernel, Face::top);
    report.rear_before = face_area_mm2(kernel, Face::bottom);
    double top = report.top_before, rear = report.rear_before;
    const std::vector<sink_detail::BalanceCandidate> candidates =
        collect_balance_candidates(kernel, graph, wide, report);
    report.sets = candidates.size();
    const std::vector<Point> near = seat_ring(pitch, reach, {0, 0});
    const std::vector<Point> far =
        seat_ring(static_cast<Nm>(constants::far_pitch.value), static_cast<Nm>(constants::balance_reach.value), {0, 0});
    for (const auto& candidate : candidates) try_flip_candidate(kernel, graph, near, far, wide, candidate, top, rear, report);
    report.top_after = face_area_mm2(kernel, Face::top);
    report.rear_after = face_area_mm2(kernel, Face::bottom);
    return report;
}

}
