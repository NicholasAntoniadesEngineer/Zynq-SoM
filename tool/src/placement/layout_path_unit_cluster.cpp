#include "layout_path_unit_internal.hpp"

namespace schgen::layout::path_unit_detail {

namespace {

struct ClusterSearch {
    UnitState& state;
    std::size_t sensor = 0;
    std::vector<LevelPrep> preps;
    std::optional<std::pair<double, std::vector<Pose>>> best;
    std::vector<Pose> poses;
    std::size_t tried = 0;
    Box board_outline{};
    Box board_pad_limit{};
    Box board_gate_limit{};
    std::size_t lead_breadth = 0;
    std::size_t non_lead_breadth = 0;
    std::size_t initial_breadth = 0;
    std::size_t node_limit_best = 0;
    std::size_t node_limit_max = 0;
};

bool pose_fits_board(const ClusterSearch& ctx, const LevelPrep& prep, const Pose& pose) {
    const Problem& problem = ctx.state.shared.problem;
    const std::size_t t = static_cast<std::size_t>(pose.turn);
    const Box gate = shifted(prep.local_gate[t], pose.at);
    if (prep.has_pads && !inside(shifted(prep.local_pad_hull[t], pose.at), ctx.board_pad_limit)) return false;
    if (!prep.is_edge && problem.rules.edge_setback > 0 && !inside(gate, ctx.board_gate_limit)) return false;
    if (!prep.is_edge && !prep.has_pads && !inside(gate, ctx.board_outline)) return false;
    return true;
}

std::vector<std::size_t> collect_sensed_peers(const UnitState& state, std::size_t sensor, bool& pure) {
    const auto& own_rules = state.item.rules;
    std::vector<std::size_t> sensed;
    pure = true;
    for (std::size_t index = 0; index < own_rules.size(); ++index) {
        const PadGap* rule = own_rules[index];
        if (!rule_active(state, index) || (rule->anchor != sensor && rule->member != sensor)) continue;
        if (!rule_senses(state, rule)) pure = false;
        const std::size_t element = other_end(*rule, sensor);
        if (std::find(sensed.begin(), sensed.end(), element) == sensed.end()) sensed.push_back(element);
    }
    return sensed;
}

std::vector<std::size_t> expand_cluster_waiting(const UnitState& state, std::size_t sensor,
                                                  const std::vector<std::size_t>& sensed) {
    std::vector<std::size_t> waiting;
    for (const std::size_t element : sensed)
        if (!state.seated[element]) waiting.push_back(element);
    if (waiting.empty() || std::any_of(waiting.begin(), waiting.end(), [&](std::size_t element) {
            return !state.shared.member[element] || !state.unit[element];
        }))
        return {};
    const auto& own_rules = state.item.rules;
    for (const std::size_t element : sensed) {
        const PadGap* sense = nullptr;
        for (const PadGap* rule : own_rules)
            if (rule_senses(state, rule) && rule->member == sensor && rule->anchor == element) sense = rule;
        if (!sense) continue;
        for (std::size_t index = 0; index < own_rules.size(); ++index) {
            const PadGap* rule = own_rules[index];
            if (!rule_active(state, index) || rule->track == 0 || (rule->anchor != element && rule->member != element))
                continue;
            const std::vector<std::size_t>& landed = names_of(*rule, element);
            const bool shares = std::any_of(landed.begin(), landed.end(), [&](std::size_t name) {
                return std::find(sense->anchor_names.begin(), sense->anchor_names.end(), name) !=
                       sense->anchor_names.end();
            });
            const std::size_t peer = other_end(*rule, element);
            if (shares && !state.seated[peer] && state.shared.member[peer] && state.unit[peer] &&
                std::find(waiting.begin(), waiting.end(), peer) == waiting.end())
                waiting.push_back(peer);
        }
    }
    return waiting;
}

std::vector<std::size_t> order_cluster_waiting(const UnitState& state, const std::vector<std::size_t>& sensed,
                                               const std::vector<std::size_t>& waiting, std::size_t due) {
    const auto& own_rules = state.item.rules;
    std::vector<std::size_t> order;
    std::vector<char> placed_now(state.shared.count, 0);
    for (bool grew = true, sensed_only = true; order.size() < waiting.size() && (grew || sensed_only);) {
        if (!grew) sensed_only = false;
        grew = false;
        for (const std::size_t element : waiting) {
            if (placed_now[element]) continue;
            if (sensed_only && std::find(sensed.begin(), sensed.end(), element) == sensed.end()) continue;
            const bool reached = std::any_of(own_rules.begin(), own_rules.end(), [&](const PadGap* rule) {
                if (rule->track == 0 || (rule->anchor != element && rule->member != element)) return false;
                const std::size_t peer = other_end(*rule, element);
                return state.seated[peer] || placed_now[peer];
            });
            if (!reached) continue;
            order.push_back(element);
            placed_now[element] = 1;
            grew = true;
        }
    }
    if (order.size() != waiting.size() || order.empty() ||
        std::find(waiting.begin(), waiting.end(), due) == waiting.end())
        return {};
    return order;
}

PadGap find_lead_pin_rule(const UnitState& state, std::size_t lead) {
    for (const NetOrder& rule : state.shared.orders)
        if (rule.lead == lead) return make_lead_pin_rule(state.shared.problem, rule);
    throw LayoutError("layout: " + state.shared.problem.parts[lead].reference + " leads no protection order");
}

void prepare_level_rules(ClusterSearch& ctx, std::size_t li, const std::vector<std::size_t>& levels) {
    UnitState& state = ctx.state;
    const Problem& problem = state.shared.problem;
    LevelPrep& prep = ctx.preps[li];
    const Variant& var = problem.footprints[problem.parts[prep.part].footprint].on(state.face);
    const auto& own_rules = state.item.rules;
    for (std::size_t index = 0; index < own_rules.size(); ++index) {
        const PadGap* rule = own_rules[index];
        if (!rule_active(state, index) || (rule->anchor != prep.part && rule->member != prep.part)) continue;
        const std::size_t peer = other_end(*rule, prep.part);
        const bool static_peer = state.seated[peer] != 0;
        bool earlier_level = false;
        for (std::size_t prev = 0; prev < li; ++prev)
            if (levels[prev] == peer) earlier_level = true;
        if (!static_peer && !earlier_level) continue;
        if (!static_peer) prep.all_peers_static = false;
        LevelRule lr;
        lr.rule = rule;
        lr.peer = peer;
        lr.static_peer = static_peer;
        lr.heavy = rule->track > 0;
        lr.sense = rule_senses(state, rule) && rule->member == ctx.sensor;
        lr.rule_weight = rule_weight(state, rule);
        lr.reach_sq = squared(rule->reach);
        const std::vector<std::size_t>& part_names = names_of(*rule, prep.part);
        for (int t = 0; t < turn_count; ++t) {
            const Turn turn = static_cast<Turn>(t);
            lr.local_mid[static_cast<std::size_t>(t)] =
                middle(pads_at(problem, prep.part, Pose{{0, 0}, turn, state.face}, part_names));
            lr.local_boxes[static_cast<std::size_t>(t)] = turned_name_boxes(var, turn, part_names);
        }
        if (static_peer) {
            const Pose& peer_pose = state.cursor->placement()[peer];
            const std::vector<std::size_t>& peer_names = names_of(*rule, peer);
            lr.static_peer_boxes = placed_name_boxes(problem, peer, peer_pose, peer_names);
            lr.static_peer_centre = middle(pads_at(problem, peer, peer_pose, peer_names));
            for (int t = 0; t < turn_count; ++t) {
                const Point local = lr.local_mid[static_cast<std::size_t>(t)];
                for (const Point by : state.shared.centre_ring) {
                    const Pose pose{{on_grid(lr.static_peer_centre.x + by.x - local.x, state.shared.pitch),
                                     on_grid(lr.static_peer_centre.y + by.y - local.y, state.shared.pitch)},
                                    static_cast<Turn>(t), state.face};
                    if (pose_fits_board(ctx, prep, pose)) prep.static_grid.push_back(pose);
                }
            }
        }
        prep.rules.push_back(std::move(lr));
    }
}

void prepare_cluster_levels(ClusterSearch& ctx, const std::vector<std::size_t>& levels, std::size_t lead_count) {
    UnitState& state = ctx.state;
    const Problem& problem = state.shared.problem;
    ctx.preps.resize(levels.size());
    for (std::size_t li = 0; li < levels.size(); ++li) {
        LevelPrep& prep = ctx.preps[li];
        prep.part = levels[li];
        prep.is_lead = li < lead_count;
        prep.is_sensor = prep.part == ctx.sensor;
        const Part& item = problem.parts[prep.part];
        prep.is_edge = item.edge.has_value();
        const Variant& var = problem.footprints[item.footprint].on(state.face);
        prep.has_pads = var.pad_hull.has_value();
        for (int t = 0; t < turn_count; ++t) {
            const Turn turn = static_cast<Turn>(t);
            prep.local_gate[static_cast<std::size_t>(t)] = turned(var.gate_box, turn);
            if (var.pad_hull) prep.local_pad_hull[static_cast<std::size_t>(t)] = turned(*var.pad_hull, turn);
        }
        if (prep.is_lead) {
            prep.lead_pin = find_lead_pin_rule(state, prep.part);
            continue;
        }
        prepare_level_rules(ctx, li, levels);
        std::sort(prep.static_grid.begin(), prep.static_grid.end(), pose_less);
        prep.static_grid.erase(std::unique(prep.static_grid.begin(), prep.static_grid.end()), prep.static_grid.end());
        if (prep.all_peers_static && !prep.is_sensor) {
            prep.static_ranked.reserve(prep.static_grid.size());
            for (const Pose& pose : prep.static_grid) {
                const std::size_t t = static_cast<std::size_t>(pose.turn);
                double added = 0.0;
                for (const LevelRule& lr : prep.rules) {
                    if (!lr.heavy) continue;
                    added += lr.rule_weight *
                             std::sqrt(static_cast<double>(
                                 fast_squared_gap(lr.static_peer_boxes, lr.local_boxes[t], pose.at)));
                }
                prep.static_ranked.emplace_back(added, pose);
            }
            std::stable_sort(prep.static_ranked.begin(), prep.static_ranked.end(),
                             [](const auto& a, const auto& b) { return a.first < b.first; });
        }
    }
}

void cluster_search_recurse(ClusterSearch& ctx, std::size_t level, double sum);

void search_lead_level(ClusterSearch& ctx, std::size_t level, double sum, const LevelPrep& prep) {
    UnitState& state = ctx.state;
    const Problem& problem = state.shared.problem;
    const std::size_t part = prep.part;
    const PadGap& pin = *prep.lead_pin;
    std::vector<Choice> found;
    collect_beside(state, part, pin, found);
    std::vector<std::pair<double, Pose>> seats;
    seats.reserve(found.size());
    for (const Choice& seat : found)
        seats.emplace_back(
            static_cast<double>(squared_pad_gap(problem, pin, state.cursor->placement()[pin.anchor], seat.pose)),
            seat.pose);
    std::stable_sort(seats.begin(), seats.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    std::size_t taken = 0;
    for (const auto& [added, pose] : seats) {
        (void)added;
        if (taken >= ctx.lead_breadth || ctx.tried >= (ctx.best ? ctx.node_limit_best : ctx.node_limit_max)) break;
        if (ctx.best && sum >= ctx.best->first) break;
        ++ctx.tried;
        if (seat_refused(state, part, pose) || !state.cursor->seat(part, pose)) continue;
        ++taken;
        state.seated[part] = 1;
        ctx.poses.push_back(pose);
        cluster_search_recurse(ctx, level + 1, sum);
        ctx.poses.pop_back();
        state.cursor->park(part);
        state.seated[part] = 0;
    }
}

void search_ranked_seats(ClusterSearch& ctx, std::size_t level, double sum, std::size_t part,
                         const std::vector<std::pair<double, Pose>>& ranked) {
    UnitState& state = ctx.state;
    std::size_t taken = 0;
    for (const auto& [added, pose] : ranked) {
        const std::size_t cap = ctx.best ? ctx.non_lead_breadth : ctx.initial_breadth;
        if (taken >= cap || ctx.tried >= (ctx.best ? ctx.node_limit_best : ctx.node_limit_max)) break;
        const double next = sum + added;
        if (ctx.best && next >= ctx.best->first) break;
        ++ctx.tried;
        if (seat_refused(state, part, pose) || !state.cursor->seat(part, pose)) continue;
        ++taken;
        state.seated[part] = 1;
        ctx.poses.push_back(pose);
        cluster_search_recurse(ctx, level + 1, next);
        ctx.poses.pop_back();
        state.cursor->park(part);
        state.seated[part] = 0;
    }
}

void search_sensor_level(ClusterSearch& ctx, double sum, const LevelPrep& prep, const std::vector<Pose>& candidates,
                         const std::vector<std::vector<Box>>& peer_boxes) {
    UnitState& state = ctx.state;
    const std::size_t part = prep.part;
    for (const Pose& pose : candidates) {
        if (ctx.tried >= (ctx.best ? ctx.node_limit_best : ctx.node_limit_max)) break;
        const std::size_t t = static_cast<std::size_t>(pose.turn);
        bool sense_ok = true;
        for (std::size_t ri = 0; ri < prep.rules.size(); ++ri) {
            const LevelRule& lr = prep.rules[ri];
            if (!lr.sense) continue;
            const std::vector<Box>& pboxes = lr.static_peer ? lr.static_peer_boxes : peer_boxes[ri];
            if (fast_squared_gap(pboxes, lr.local_boxes[t], pose.at) > lr.reach_sq) {
                sense_ok = false;
                break;
            }
        }
        if (!sense_ok) continue;
        ++ctx.tried;
        if (seat_refused(state, part, pose) || !state.cursor->seat(part, pose)) continue;
        ctx.poses.push_back(pose);
        ctx.best = std::make_pair(sum, ctx.poses);
        ctx.poses.pop_back();
        state.cursor->park(part);
        return;
    }
}

void search_dynamic_level(ClusterSearch& ctx, std::size_t level, double sum, const LevelPrep& prep) {
    UnitState& state = ctx.state;
    const Problem& problem = state.shared.problem;
    std::vector<std::vector<Box>> peer_boxes(prep.rules.size());
    std::vector<Pose> candidates = prep.static_grid;
    for (std::size_t ri = 0; ri < prep.rules.size(); ++ri) {
        const LevelRule& lr = prep.rules[ri];
        if (lr.static_peer) continue;
        const Pose& peer_pose = state.cursor->placement()[lr.peer];
        const std::vector<std::size_t>& peer_names = names_of(*lr.rule, lr.peer);
        peer_boxes[ri] = placed_name_boxes(problem, lr.peer, peer_pose, peer_names);
        const Point peer_centre = middle(pads_at(problem, lr.peer, peer_pose, peer_names));
        for (int t = 0; t < turn_count; ++t) {
            const Point local = lr.local_mid[static_cast<std::size_t>(t)];
            for (const Point by : state.shared.centre_ring) {
                const Pose pose{{on_grid(peer_centre.x + by.x - local.x, state.shared.pitch),
                                 on_grid(peer_centre.y + by.y - local.y, state.shared.pitch)},
                                static_cast<Turn>(t), state.face};
                if (pose_fits_board(ctx, prep, pose)) candidates.push_back(pose);
            }
        }
    }
    std::sort(candidates.begin(), candidates.end(), pose_less);
    candidates.erase(std::unique(candidates.begin(), candidates.end()), candidates.end());
    if (prep.is_sensor) {
        search_sensor_level(ctx, sum, prep, candidates, peer_boxes);
        return;
    }
    std::vector<std::pair<double, Pose>> seats;
    seats.reserve(candidates.size());
    for (const Pose& pose : candidates) {
        const std::size_t t = static_cast<std::size_t>(pose.turn);
        double added = 0.0;
        for (std::size_t ri = 0; ri < prep.rules.size(); ++ri) {
            const LevelRule& lr = prep.rules[ri];
            if (!lr.heavy) continue;
            const std::vector<Box>& pboxes = lr.static_peer ? lr.static_peer_boxes : peer_boxes[ri];
            added += lr.rule_weight *
                     std::sqrt(static_cast<double>(fast_squared_gap(pboxes, lr.local_boxes[t], pose.at)));
        }
        if (ctx.best && sum + added >= ctx.best->first) continue;
        seats.emplace_back(added, pose);
    }
    std::stable_sort(seats.begin(), seats.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    search_ranked_seats(ctx, level, sum, prep.part, seats);
}

void cluster_search_recurse(ClusterSearch& ctx, std::size_t level, double sum) {
    if (ctx.best && sum >= ctx.best->first) return;
    if (ctx.tried >= (ctx.best ? ctx.node_limit_best : ctx.node_limit_max)) return;
    if (level == ctx.preps.size()) {
        if (!ctx.best || sum < ctx.best->first) ctx.best = std::make_pair(sum, ctx.poses);
        return;
    }
    const LevelPrep& prep = ctx.preps[level];
    if (prep.is_lead) {
        search_lead_level(ctx, level, sum, prep);
        return;
    }
    if (prep.all_peers_static && !prep.is_sensor) {
        search_ranked_seats(ctx, level, sum, prep.part, prep.static_ranked);
        return;
    }
    search_dynamic_level(ctx, level, sum, prep);
}

bool apply_cluster_solution(UnitState& state, std::size_t sensor, const std::vector<std::size_t>& leads,
                            const std::vector<Pose>& lead_from, const std::vector<std::size_t>& order,
                            const std::vector<std::size_t>& levels, const ClusterSearch& ctx, double seconds) {
    const Problem& problem = state.shared.problem;
    if (!ctx.best) {
        for (std::size_t index = 0; index < leads.size(); ++index) {
            if (!state.cursor->seat(leads[index], lead_from[index]))
                throw LayoutError("layout: " + problem.parts[leads[index]].reference +
                                  " cannot return to the seat it was taken from");
            state.seated[leads[index]] = 1;
        }
        state.failed = "no arrangement of " + problem.parts[sensor].reference +
                       " with the parts it senses at keeps every sense pin within its reach and every protection part "
                       "first on its net; refused most often by" +
                       ranked_refusals(state);
        return false;
    }
    for (const std::size_t element : order) state.sensed_with[element] = sensor;
    std::ostringstream note;
    note << std::fixed << std::setprecision(1) << " [" << problem.parts[sensor].reference
         << " composed with the parts it senses at";
    for (const std::size_t lead : leads) note << " and the protection part " << problem.parts[lead].reference;
    note << " by exact search: " << ctx.tried << " seats tried in " << seconds << " s]";
    state.order_text += note.str();
    for (std::size_t index = 0; index < levels.size(); ++index) {
        if (!state.cursor->seat(levels[index], ctx.best->second[index]))
            throw LayoutError("layout: " + problem.parts[levels[index]].reference +
                              " lost the seat its sensing cluster was composed at");
        state.seated[levels[index]] = 1;
        state.order_text += (state.order_text.empty() ? "" : ", ") + problem.parts[levels[index]].reference;
    }
    return true;
}

bool solve_sensor_cluster(UnitState& state, std::size_t sensor, const std::vector<std::size_t>& order) {
    const Problem& problem = state.shared.problem;
    std::vector<std::size_t> leads;
    for (const NetOrder& rule : state.shared.orders) {
        if (!state.unit[rule.lead] || !state.seated[rule.anchor] || state.shared.member[rule.anchor]) continue;
        const bool rivalled = std::any_of(rule.rivals.begin(), rule.rivals.end(), [&](std::size_t rival) {
            return rival == sensor || std::find(order.begin(), order.end(), rival) != order.end();
        });
        if (rivalled && std::find(leads.begin(), leads.end(), rule.lead) == leads.end()) leads.push_back(rule.lead);
    }
    std::vector<Pose> lead_from;
    for (const std::size_t lead : leads) {
        lead_from.push_back(state.cursor->placement()[lead]);
        state.cursor->park(lead);
        state.seated[lead] = 0;
    }
    std::vector<std::size_t> levels = leads;
    levels.insert(levels.end(), order.begin(), order.end());
    levels.push_back(sensor);
    const Box outline = state.cursor->board().outline();
    ClusterSearch ctx{state,
                      sensor,
                      {},
                      std::nullopt,
                      {},
                      0,
                      outline,
                      grown(outline, -problem.rules.edge_clearance),
                      grown(outline, -problem.rules.edge_setback),
                      static_cast<std::size_t>(constants::unit_lookahead.value),
                      static_cast<std::size_t>(unit_search_breadth.value),
                      static_cast<std::size_t>(unit_search_initial_breadth.value),
                      static_cast<std::size_t>(unit_search_nodes.value),
                      static_cast<std::size_t>(unit_search_max_nodes.value)};
    prepare_cluster_levels(ctx, levels, leads.size());
    state.refusals.clear();
    const auto started_at = std::chrono::steady_clock::now();
    cluster_search_recurse(ctx, 0, 0);
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started_at).count();
    return apply_cluster_solution(state, sensor, leads, lead_from, order, levels, ctx, seconds);
}

}

bool try_seat_sensor_cluster(UnitState& state, std::size_t due) {
    for (const std::size_t sensor : state.item.group) {
        if (!state.shared.member[sensor] || !state.unit[sensor] || state.seated[sensor]) continue;
        bool pure = true;
        const std::vector<std::size_t> sensed = collect_sensed_peers(state, sensor, pure);
        if (!pure || sensed.size() < 2) continue;
        const std::vector<std::size_t> waiting = expand_cluster_waiting(state, sensor, sensed);
        if (waiting.empty()) continue;
        const std::vector<std::size_t> order = order_cluster_waiting(state, sensed, waiting, due);
        if (order.empty()) continue;
        return solve_sensor_cluster(state, sensor, order);
    }
    return false;
}

}
