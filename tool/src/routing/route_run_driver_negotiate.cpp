#include "route_run_driver_internal.hpp"

#include <algorithm>
#include <cmath>
#include <set>
#include <unordered_set>

namespace schgen::route::run_detail {

constexpr NamedConstant negotiate_dual_rip_cap{"negotiate_dual_rip_cap", 6, "nets", "policy",
    "elevated per-step rip cap when a non-plane net's soft probe or rollback crosses blockers around multiple terminals"};
constexpr NamedConstant dual_terminal_blocker_reach{"dual_terminal_blocker_reach", 3000000, "nm", "policy",
    "proximity radius around an open non-plane net's terminals used to detect blockers at two distinct ends requiring combined rip-up"};
constexpr NamedConstant negotiate_relayout_budget{"negotiate_relayout_budget", 80000, "points", "policy",
    "upper cap on per-connection search budget when re-laying displaced crossing nets during speculative PathFinder negotiation swaps"};
constexpr NamedConstant negotiate_plane_relayout_budget{"negotiate_plane_relayout_budget", 30000, "points", "policy",
    "upper cap on per-terminal search budget when re-laying displaced plane nets during speculative PathFinder negotiation swaps so multi-drop ground rips fail fast"};
constexpr NamedConstant negotiate_max_plane_drops_lifted{"negotiate_max_plane_drops_lifted", 10, "drops", "policy",
    "maximum number of displaced plane-drop terminals allowed in a single speculative PathFinder rip-up before aborting the swap"};
constexpr NamedConstant negotiate_reshuffle_tries{"negotiate_reshuffle_tries", 1, "tries", "policy",
    "maximum priority-front relayout order reshuffles attempted after an open net lands when displaced crossing nets exceed max_lost"};
constexpr NamedConstant negotiate_reshuffle_max_nets{"negotiate_reshuffle_max_nets", 4, "nets", "policy",
    "maximum displaced crossing net count eligible for priority-front relayout order reshuffling so large speculative swaps fail fast"};
constexpr NamedConstant negotiate_max_rip_toll{"negotiate_max_rip_toll", 4.0, "ratio", "policy",
    "upper cap on per-net PathFinder crossing toll multiplier so wide power rails are not permanently frozen after one rip"};
constexpr NamedConstant high_open_rip_chain_min_nets{"high_open_rip_chain_min_nets", 40, "nets", "policy",
    "minimum queued open net count during a PathFinder round above which per-net attempt chains tighten to sweep the board faster"};
constexpr NamedConstant high_open_rip_chain_cap{"high_open_rip_chain_cap", 3, "attempts", "policy",
    "maximum negotiation rip-up attempts per open net per visit while queued open nets exceed high_open_rip_chain_min_nets"};
constexpr NamedConstant negotiate_multipin_reroute_min_terms{"negotiate_multipin_reroute_min_terms", 3, "terminals", "policy",
    "minimum terminal count for a partially-joined open non-plane net eligible to lift its own existing legs and re-route from scratch while crossing blockers are lifted"};
constexpr NamedConstant negotiate_max_probe_budget{"negotiate_max_probe_budget", 240000, "points", "policy",
    "upper cap on per-connection search budget during negotiated-congestion probes so large board budgets do not double on failed attempts"};
constexpr NamedConstant negotiate_progress_interval{"negotiate_progress_interval", 25, "nets", "policy",
    "visited open net interval for emitting round-progress milestones during PathFinder negotiation queues"};
[[maybe_unused]] constexpr std::array route_run_driver_negotiate_local_registry{
    negotiate_dual_rip_cap, dual_terminal_blocker_reach, negotiate_relayout_budget,
    negotiate_plane_relayout_budget, negotiate_max_plane_drops_lifted, negotiate_reshuffle_tries,
    negotiate_reshuffle_max_nets, negotiate_max_rip_toll, high_open_rip_chain_min_nets, high_open_rip_chain_cap,
    negotiate_multipin_reroute_min_terms, negotiate_max_probe_budget, negotiate_progress_interval};

struct CarryBlockers {
    std::vector<std::size_t> items;
};

static bool changed_within(const NegotiationState& neg, const Moved& since) {
    return std::any_of(neg.moved_log.begin(), neg.moved_log.end(),
                       [&](const Moved& entry) { return entry.when > since.when && layout::overlaps(entry.box, since.box); });
}

static bool give_up_open_net(AttemptCtx& ac, State& open, const RunSetup& held, std::size_t pin, const std::string& why) {
    if (!open.job.plane) {
        ac.tried += why;
        return false;
    }
    const std::size_t mark_bare = ac.ctx.world.mark();
    for (std::size_t id = ac.ctx.board.fixed.size(); id < ac.ctx.world.size(); ++id)
        if (ac.ctx.world.present(id)) ac.ctx.world.remove(id);
    const SearchResult bare = find_plane_drop(ac.ctx.world, held.search, open.job.net, with_stubs(open, pin));
    ac.ctx.report.opened += bare.opened;
    std::string bare_why;
    if (bare.path) {
        bare_why = why;
    } else if (bare.exhausted) {
        bare_why = " spends its search budget looking for a via to its plane even on the board without routed copper";
    } else if (held.search.strict_dam) {
        SearchSetup relaxed = held.search;
        relaxed.strict_dam = false;
        const SearchResult bare_relaxed = find_plane_drop(ac.ctx.world, relaxed, open.job.net, with_stubs(open, pin));
        ac.ctx.report.opened += bare_relaxed.opened;
        bare_why = bare_relaxed.path
                       ? " needs relaxed mask dam for a via to its plane"
                       : bare_relaxed.exhausted
                             ? " spends its search budget looking for a via to its plane even on the board without routed copper"
                             : " finds no place for a via to its plane even on the board without routed copper";
    } else {
        bare_why = " finds no place for a via to its plane even on the board without routed copper";
    }
    ac.ctx.world.rollback(mark_bare);
    ac.tried += "; " + ac.ctx.world.item(open.job.terminals[pin].items.front()).owner + bare_why;
    ac.given_up.insert(pin);
    return true;
}

static RunSetup build_held_setup(AttemptCtx& ac, const State& open) {
    RunSetup held = ac.talks;
    if (!open.job.plane && open.job.span > long_net_budget_span.value) {
        std::size_t sig_layers = 0;
        for (std::size_t l = 0; l < ac.ctx.board.rules.layers.size(); ++l)
            if (ac.ctx.board.rules.layers[l].kind == LayerKind::signal && ac.ctx.board.routable(open.job.net, l)) ++sig_layers;
        if (sig_layers >= static_cast<std::size_t>(long_net_signal_layers.value))
            held.search.budget = static_cast<std::size_t>(std::llround(static_cast<double>(held.search.budget) * long_net_budget_scale.value));
    }
    held.search.budget = std::min(held.search.budget, static_cast<std::size_t>(negotiate_max_probe_budget.value));
    std::size_t first_open = open.job.terminals.size();
    for (std::size_t terminal = 0; terminal < open.done.size() && first_open == open.job.terminals.size(); ++terminal)
        if (!open.done[terminal] && ac.given_up.count(terminal) == 0 && (!open.job.plane || open.taps.empty() || open.taps[terminal].empty()))
            first_open = terminal;
    const Nm cur_width = own_width_of(ac.ctx.board, open, first_open);
    if (ac.firm_cache_dirty || cur_width != ac.cached_width) {
        ac.cached_base_firm = firm_by_rule(ac.ctx, ac.failed, cur_width, ac.requeues, ac.requeue_cap, ac.relax_width);
        sort_unique_ids(ac.cached_base_firm);
        ac.cached_width = cur_width;
        ac.firm_cache_dirty = false;
    }
    held.search.firm = ac.cached_base_firm;
    if (!ac.cycle_firm.empty() || !ac.firm.empty()) {
        held.search.firm.insert(held.search.firm.end(), ac.cycle_firm.begin(), ac.cycle_firm.end());
        held.search.firm.insert(held.search.firm.end(), ac.firm.begin(), ac.firm.end());
        sort_unique_ids(held.search.firm);
    }
    return held;
}

static int select_plane_crossing(AttemptCtx& ac, State& open, RunSetup& held, std::size_t& pin, std::size_t& plane_attempt,
                                 std::optional<Path>& way, std::size_t& way_terminal, bool& leaning,
                                 std::vector<std::size_t>& in_way, std::vector<std::size_t>& crossing,
                                 std::vector<std::size_t>& self_pierce_vias) {
    for (std::size_t terminal = 0; terminal < open.done.size() && pin == open.job.terminals.size(); ++terminal)
        if (!open.done[terminal] && ac.given_up.count(terminal) == 0 && (open.taps.empty() || open.taps[terminal].empty())) pin = terminal;
    if (pin == open.job.terminals.size()) return 1;
    if (ac.term_attempts[pin] >= ac.rip_chain_limit) {
        ac.given_up.insert(pin);
        return 2;
    }
    if (ac.prev_plane_pin && *ac.prev_plane_pin != pin) ac.firm.clear();
    ac.prev_plane_pin = pin;
    plane_attempt = ac.term_attempts[pin]++;
    if (ac.ctx.lanes_dirty) rebuild_active_lanes(ac.ctx);
    held.search.lanes = ac.ctx.active_lanes;
    const bool can_reuse_soft = open.through.has_value() && open.through_terminal == pin && !open.wall_items.empty() &&
                                std::none_of(open.wall_items.begin(), open.wall_items.end(), [&](std::size_t id) {
                                    return !ac.ctx.world.present(id) || std::binary_search(held.search.firm.begin(), held.search.firm.end(), id);
                                });
    if (can_reuse_soft) {
        way = open.through;
        way_terminal = pin;
        in_way.clear();
        for (const std::size_t id : open.wall_items)
            if (ac.ctx.world.present(id) && ac.ctx.world.item(id).net != open.job.net) {
                in_way.push_back(id);
                take_crossing_net(ac.ctx, ac.failed, in_way, held.search.firm, ac.ctx.world.item(id).net, crossing);
            }
    } else {
        probe_plane_way(ac, open, held, pin, way, way_terminal, leaning, in_way, crossing, self_pierce_vias);
    }
    return 0;
}

static bool blockers_span_multiple_terminals(const World& world, const State& open, const std::vector<std::size_t>& in_way) {
    if (open.job.terminals.size() < 2) return false;
    const double reach = dual_terminal_blocker_reach.value;
    std::size_t hit_terms = 0;
    for (const Terminal& term : open.job.terminals) {
        bool near_term = false;
        for (const std::size_t id : in_way) {
            if (!world.present(id) || world.item(id).net == open.job.net) continue;
            const Box b = world.item(id).shape.bound();
            const Point mid{(b.x0 + b.x1) / 2, (b.y0 + b.y1) / 2};
            if (length_of(mid, term.centre) <= reach) {
                near_term = true;
                break;
            }
        }
        if (near_term && ++hit_terms >= 2) return true;
    }
    return false;
}

static void select_non_plane_crossing(AttemptCtx& ac, const State& open, const RunSetup& held, const CarryBlockers& carry,
                                      std::vector<std::size_t>& in_way, std::vector<std::size_t>& crossing) {
    for (const std::size_t id : carry.items) {
        if (id < ac.ctx.fixed || !ac.ctx.world.present(id)) continue;
        if (std::binary_search(held.search.firm.begin(), held.search.firm.end(), id)) continue;
        if (std::find(in_way.begin(), in_way.end(), id) == in_way.end()) in_way.push_back(id);
    }
    const std::size_t base_rip = static_cast<std::size_t>(constants::rip_nets.value);
    const std::size_t dual_cap = std::min(ac.rip_cap, static_cast<std::size_t>(negotiate_dual_rip_cap.value));
    std::size_t wanted = open.crossing > 0 ? open.crossing : base_rip;
    if (!carry.items.empty() || blockers_span_multiple_terminals(ac.ctx.world, open, in_way))
        wanted = std::max(wanted, dual_cap);
    const std::size_t wall_reserve = open.walls.empty() ? 0 : 1;
    for (const std::size_t id : carry.items) {
        if (crossing.size() + wall_reserve >= wanted) break;
        if (ac.ctx.world.present(id) && ac.ctx.world.item(id).net != open.job.net)
            take_crossing_net(ac.ctx, ac.failed, in_way, held.search.firm, ac.ctx.world.item(id).net, crossing);
    }
    std::set<int> in_way_nets;
    for (const std::size_t id : in_way)
        if (ac.ctx.world.present(id) && ac.ctx.world.item(id).net != open.job.net) in_way_nets.insert(ac.ctx.world.item(id).net);
    for (std::size_t slot = 0; slot < open.walls.size() && crossing.size() < wanted; ++slot)
        if (in_way_nets.count(open.walls[slot]) != 0) take_crossing_net(ac.ctx, ac.failed, in_way, held.search.firm, open.walls[slot], crossing);
    for (std::size_t slot = 0; slot < open.walls.size() && crossing.size() < wanted; ++slot)
        take_crossing_net(ac.ctx, ac.failed, in_way, held.search.firm, open.walls[slot], crossing);
    for (const std::size_t id : carry.items) {
        if (crossing.size() >= wanted) break;
        if (ac.ctx.world.present(id) && ac.ctx.world.item(id).net != open.job.net)
            take_crossing_net(ac.ctx, ac.failed, in_way, held.search.firm, ac.ctx.world.item(id).net, crossing);
    }
    for (const std::size_t id : in_way) {
        if (crossing.size() >= wanted) break;
        if (ac.ctx.world.present(id) && ac.ctx.world.item(id).net != open.job.net)
            take_crossing_net(ac.ctx, ac.failed, in_way, held.search.firm, ac.ctx.world.item(id).net, crossing);
    }
}

static std::size_t lift_crossing_and_self_pierce(AttemptCtx& ac, State& open, const RunSetup& held, std::size_t pin,
                                                 const std::vector<std::size_t>& crossing, const std::vector<std::size_t>& in_way,
                                                 const std::vector<std::size_t>& self_pierce_vias, std::optional<Path>& way,
                                                 std::size_t& way_terminal, bool& leaning) {
    const float hist_cap = static_cast<float>(constants::congestion_cap.value);
    const float rip_bump = static_cast<float>(constants::congestion_bump.value * (1.0 + static_cast<double>(ac.round) * constants::congestion_round_gain.value));
    for (const std::size_t id : in_way)
        if (ac.ctx.world.present(id)) ac.ctx.congestion.bump_item(ac.ctx.world.item(id), rip_bump, hist_cap);
    std::size_t lifted_plane_drops = 0;
    for (const std::size_t other : crossing) {
        Nm widest = ac.ctx.board.rules.least_track;
        for (const std::size_t id : in_way)
            if (ac.ctx.world.present(id) && ac.ctx.world.item(id).net == ac.ctx.states[other].job.net && ac.ctx.world.item(id).kind == ItemKind::track)
                widest = std::max(widest, 2 * ac.ctx.world.item(id).shape.radius);
        if (ac.ctx.states[other].job.plane) {
            for (const auto& [kind, count] : lift_drops(ac.ctx.world, ac.ctx.states[other], in_way)) {
                ac.ctx.lifts[kind] += count;
                lifted_plane_drops += count;
            }
        } else {
            ++ac.ctx.lifts[lift_paths(ac.ctx.world, ac.ctx.states[other], in_way)];
        }
        refresh_lanes_for(ac.ctx, other);
        double& net_toll = ac.ctx.tolls[static_cast<std::size_t>(ac.ctx.states[other].job.net)];
        net_toll = std::min(negotiate_max_rip_toll.value,
                            net_toll + constants::rip_toll.value * static_cast<double>(ac.round + 1) * static_cast<double>(widest) /
                                           static_cast<double>(std::max<Nm>(1, ac.ctx.board.rules.least_track)));
    }
    if (self_pierce_vias.empty()) return lifted_plane_drops;
    for (const auto& [kind, count] : lift_drops(ac.ctx.world, open, self_pierce_vias)) {
        ac.ctx.lifts[kind] += count;
        lifted_plane_drops += count;
    }
    refresh_lanes_for(ac.ctx, ac.failed);
    SearchSetup drop_search = held.search;
    drop_search.lanes = ac.ctx.active_lanes;
    apply_pin_amps(ac.ctx, open, drop_search, pin);
    const std::vector<std::size_t> pin_from = with_stubs(open, pin);
    SearchResult drop = find_plane_drop(ac.ctx.world, drop_search, open.job.net, pin_from);
    ac.ctx.report.opened += drop.opened;
    if (!drop.path && !drop_search.narrowest) {
        drop_search.narrowest = true;
        drop = find_plane_drop(ac.ctx.world, drop_search, open.job.net, pin_from);
        ac.ctx.report.opened += drop.opened;
    }
    if (drop.path) {
        way = drop.path;
        way_terminal = pin;
        leaning = false;
    }
    return lifted_plane_drops;
}

static bool run_crossing_order(AttemptCtx& ac, const std::vector<std::size_t>& crossing,
                               const std::vector<State>& moved_before, const std::vector<char>& other_pour_held,
                               const std::vector<std::size_t>& order, std::size_t max_lost,
                               bool& lost_excess, std::optional<std::size_t>& failed_slot) {
    lost_excess = false;
    failed_slot.reset();
    RunSetup relayout = ac.talks;
    relayout.negotiate = false;
    relayout.search.need_blockers = false;
    const std::size_t sig_budget = std::min(relayout.search.budget, static_cast<std::size_t>(negotiate_relayout_budget.value));
    const std::size_t plane_budget = std::min(sig_budget, static_cast<std::size_t>(negotiate_plane_relayout_budget.value));
    std::size_t lost = 0;
    for (const std::size_t slot : order) {
        const std::size_t other = crossing[slot];
        const State& prev = moved_before[slot];
        relayout.search.budget = prev.job.plane ? plane_budget : sig_budget;
        route_with_lanes(ac.ctx, relayout, ac.ctx.states[other], false);
        const State& ost = ac.ctx.states[other];
        if (ost.outcome.joined < prev.outcome.joined) {
            lost += prev.outcome.joined - ost.outcome.joined;
            if (lost > max_lost) {
                lost_excess = true;
                failed_slot = slot;
                return false;
            }
        }
        if (prev.planned_rail && (ost.outcome.joined < prev.outcome.joined ||
                                  !load_of(ac.ctx.world, ost.items, BranchCluster::finished).sound)) {
            failed_slot = slot;
            return false;
        }
        if (!other_pour_held[slot]) continue;
        for (std::size_t t = 0; t < ost.amps.size() && t < prev.done.size() && t < ost.done.size(); ++t)
            if (ost.amps[t] > 0.0 && prev.done[t] && !ost.done[t]) {
                failed_slot = slot;
                return false;
            }
        if (!ac.ctx.world.pour_holds(ost.job.net)) {
            failed_slot = slot;
            return false;
        }
    }
    return true;
}

static bool verify_crossing_pours(AttemptCtx& ac, const std::vector<std::size_t>& crossing,
                                  const std::vector<State>& moved_before, const std::vector<char>& other_pour_held,
                                  std::size_t max_lost, bool& lost_excess, std::optional<std::size_t>& failed_other) {
    lost_excess = false;
    failed_other.reset();
    std::vector<std::size_t> order(crossing.size());
    for (std::size_t i = 0; i < crossing.size(); ++i) order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        const State& sa = moved_before[a];
        const State& sb = moved_before[b];
        if (sa.job.plane != sb.job.plane) return !sa.job.plane;
        if (sa.outcome.links != sb.outcome.links) return sa.outcome.links > sb.outcome.links;
        return sa.job.span > sb.job.span;
    });
    const std::size_t after_open_mark = ac.ctx.world.mark();
    std::vector<State> lifted_states;
    const bool allow_reshuffle = crossing.size() >= 2 && crossing.size() <= static_cast<std::size_t>(negotiate_reshuffle_max_nets.value);
    const std::size_t max_tries = allow_reshuffle ? 1 + static_cast<std::size_t>(negotiate_reshuffle_tries.value) : 1;
    if (max_tries > 1) {
        lifted_states.reserve(crossing.size());
        for (const std::size_t other : crossing) lifted_states.push_back(ac.ctx.states[other]);
    }
    for (std::size_t attempt = 0; attempt < max_tries; ++attempt) {
        std::optional<std::size_t> failed_slot;
        if (run_crossing_order(ac, crossing, moved_before, other_pour_held, order, max_lost, lost_excess, failed_slot))
            return true;
        if (failed_slot) failed_other = crossing[*failed_slot];
        if (!lost_excess || !failed_slot || attempt + 1 >= max_tries) return false;
        const auto pos = std::find(order.begin(), order.end(), *failed_slot);
        if (pos == order.end() || pos == order.begin()) return false;
        ac.ctx.world.rollback(after_open_mark);
        for (std::size_t slot = 0; slot < crossing.size(); ++slot) ac.ctx.states[crossing[slot]] = lifted_states[slot];
        ac.ctx.lanes_dirty = true;
        const std::size_t front_slot = *pos;
        order.erase(pos);
        order.insert(order.begin(), front_slot);
    }
    return false;
}

static void record_negotiation_success(AttemptCtx& ac, State& open, const State& open_before,
                                       const std::vector<std::size_t>& crossing, const std::vector<State>& moved_before,
                                       std::size_t step, const std::string& names) {
    const float hist_cap = static_cast<float>(constants::congestion_cap.value);
    const float rip_bump = static_cast<float>(constants::congestion_bump.value * (1.0 + static_cast<double>(ac.round) * constants::congestion_round_gain.value));
    ac.ctx.tolls[static_cast<std::size_t>(open.job.net)] += constants::rip_toll.value;
    ac.pass_ripped += crossing.size();
    ac.firm_cache_dirty = true;
    ac.world_changed_since_route = true;
    open.through.reset();
    std::optional<Box> box;
    bound_items(ac.ctx.world, open.items, box);
    bound_items(ac.ctx.world, open_before.items, box);
    for (std::size_t slot = 0; slot < crossing.size(); ++slot) bound_items(ac.ctx.world, moved_before[slot].items, box);
    if (box) ac.neg.moved_log.push_back({++ac.neg.clock, *box});
    bool bumped_open_new = false;
    for (std::size_t slot = 0; slot < crossing.size(); ++slot) {
        const std::size_t other = crossing[slot];
        std::optional<Box> obox;
        bound_items(ac.ctx.world, ac.ctx.states[other].items, obox);
        if (obox) ac.neg.moved_log.push_back({++ac.neg.clock, *obox});
        if (!open_state(ac.ctx.states[other])) continue;
        ++ac.displaced_by[{ac.failed, other}];
        if (!bumped_open_new) {
            bumped_open_new = true;
            for (std::size_t id = step; id < ac.ctx.world.size(); ++id)
                if (ac.ctx.world.present(id) && ac.ctx.world.item(id).net == open.job.net)
                    ac.ctx.congestion.bump_item(ac.ctx.world.item(id), rip_bump, hist_cap);
        }
        ++ac.requeues[other];
        if (!ac.queued[other] && ac.requeues[other] <= ac.requeue_cap) {
            ac.queued[other] = 1;
            ac.queue.push_back(other);
        }
    }
    ac.tried += "; moved" + names;
}

static void filter_in_way_to_crossing(const DriverContext& ctx, const std::vector<std::size_t>& crossing, std::vector<std::size_t>& in_way) {
    if (crossing.empty()) {
        in_way.clear();
        return;
    }
    std::unordered_set<int> crossing_nets;
    for (const std::size_t other : crossing) crossing_nets.insert(ctx.states[other].job.net);
    in_way.erase(std::remove_if(in_way.begin(), in_way.end(), [&](std::size_t id) {
        return !ctx.world.present(id) || crossing_nets.count(ctx.world.item(id).net) == 0;
    }), in_way.end());
}

static void capture_crossing_snapshot(const DriverContext& ctx, const std::vector<std::size_t>& crossing,
                                      std::vector<State>& moved_before, std::vector<char>& other_pour_held) {
    for (const std::size_t other : crossing) {
        const State& ost = ctx.states[other];
        moved_before.push_back(ost);
        const bool check_pour = ost.job.plane && ctx.board.references.count(ost.job.net) == 0 &&
                                std::any_of(ost.amps.begin(), ost.amps.end(), [](double a) { return a > 0.0; });
        other_pour_held.push_back(check_pour && ctx.world.pour_holds(ost.job.net) ? 1 : 0);
    }
}

static std::vector<std::size_t> collect_residual_blockers(const AttemptCtx& ac, const State& open, const RunSetup& held,
                                                        const std::vector<std::size_t>& crossing) {
    std::unordered_set<int> moved_nets;
    for (const std::size_t other : crossing) moved_nets.insert(ac.ctx.states[other].job.net);
    std::vector<std::size_t> residual;
    for (const std::size_t id : open.wall_items) {
        if (id < ac.ctx.fixed || !ac.ctx.world.present(id)) continue;
        const int fnet = ac.ctx.world.item(id).net;
        if (fnet == no_net || fnet == open.job.net || moved_nets.count(fnet) != 0) continue;
        if (std::binary_search(held.search.firm.begin(), held.search.firm.end(), id)) continue;
        const auto fit = ac.ctx.index_of.find(fnet);
        if (fit == ac.ctx.index_of.end() || fit->second == ac.failed || ac.ctx.states[fit->second].coupled) continue;
        if (std::find(residual.begin(), residual.end(), id) == residual.end()) residual.push_back(id);
    }
    return residual;
}

static bool try_reroute_open_from_scratch(AttemptCtx& ac, const RunSetup& open_try,
                                          State& open, const State& open_before) {
    if (open.job.plane || open.paths.empty() ||
        open.job.terminals.size() < static_cast<std::size_t>(negotiate_multipin_reroute_min_terms.value) ||
        std::any_of(open.paths.begin(), open.paths.end(), [](const State::Laid& laid) { return laid.coupled; })) {
        return false;
    }
    const std::size_t retry_mark = ac.ctx.world.mark();
    const State retry_before = open;
    lift(ac.ctx.world, open);
    ac.ctx.lanes_dirty = true;
    route_with_lanes(ac.ctx, open_try, open, false);
    if (open.outcome.joined > open_before.outcome.joined) return true;
    ac.ctx.world.rollback(retry_mark);
    open = retry_before;
    ac.ctx.lanes_dirty = true;
    return false;
}

static bool try_lift_crossing_siblings(AttemptCtx& ac, const RunSetup& open_try, State& open,
                                       const State& open_before, const std::vector<std::size_t>& crossing) {
    bool lifted_any = false;
    for (const std::size_t other : crossing) {
        State& st = ac.ctx.states[other];
        if (st.job.plane || st.coupled || st.paths.empty()) continue;
        if (std::any_of(st.paths.begin(), st.paths.end(), [](const State::Laid& l) { return l.coupled; })) continue;
        lift(ac.ctx.world, st);
        ac.ctx.lanes_dirty = true;
        lifted_any = true;
    }
    if (!lifted_any) return false;
    if (open_state(open)) route_with_lanes(ac.ctx, open_try, open, false);
    if (open.outcome.joined > open_before.outcome.joined) return true;
    return try_reroute_open_from_scratch(ac, open_try, open, open_before);
}

static NetAttemptOutcome execute_negotiation_rip(AttemptCtx& ac, State& open, const RunSetup& held, std::size_t attempt,
                                                 std::size_t pin, std::size_t plane_attempt, std::optional<Path>& way,
                                                 std::size_t& way_terminal, bool& leaning, std::vector<std::size_t>& in_way,
                                                 const std::vector<std::size_t>& crossing, const std::vector<std::size_t>& self_pierce_vias,
                                                 CarryBlockers& carry) {
    filter_in_way_to_crossing(ac.ctx, crossing, in_way);
    const auto relaid = std::chrono::steady_clock::now();
    const std::size_t relaid_opened = ac.ctx.report.opened, step = ac.ctx.world.mark();
    const State open_before = open;
    std::vector<State> moved_before;
    std::vector<char> other_pour_held;
    capture_crossing_snapshot(ac.ctx, crossing, moved_before, other_pour_held);
    for (const std::size_t id : self_pierce_vias)
        if (std::find(in_way.begin(), in_way.end(), id) == in_way.end()) in_way.push_back(id);
    const std::size_t lifted_plane_drops = lift_crossing_and_self_pierce(ac, open, held, pin, crossing, in_way, self_pierce_vias, way, way_terminal, leaning);
    if (!open.job.plane && lifted_plane_drops > static_cast<std::size_t>(negotiate_max_plane_drops_lifted.value)) {
        ac.ctx.world.rollback(step);
        open = open_before;
        for (std::size_t slot = 0; slot < crossing.size(); ++slot) ac.ctx.states[crossing[slot]] = moved_before[slot];
        ac.ctx.lanes_dirty = true;
        for (const std::size_t id : in_way) {
            if (!ac.ctx.world.present(id)) continue;
            const auto it = ac.ctx.index_of.find(ac.ctx.world.item(id).net);
            if (it != ac.ctx.index_of.end() && ac.ctx.states[it->second].job.plane) ac.firm.push_back(id);
        }
        return {false, true};
    }
    if (way && (!open.job.plane || !open.done[way_terminal])) commit_negotiation_way(ac.ctx, held, open, *way, way_terminal, leaning);
    RunSetup open_try = held;
    open_try.negotiate = false;
    open_try.search.budget = std::min(open_try.search.budget, static_cast<std::size_t>(negotiate_relayout_budget.value));
    if (open_state(open)) route_with_lanes(ac.ctx, open_try, open, false);
    bool landed = open.job.plane ? (open.done[pin] != 0 && (self_pierce_vias.empty() || open.outcome.joined > open_before.outcome.joined))
                                 : open.outcome.joined > open_before.outcome.joined;
    if (!landed) landed = try_reroute_open_from_scratch(ac, open_try, open, open_before);
    if (!landed && !open.job.plane &&
        (open.job.terminals.size() >= static_cast<std::size_t>(negotiate_multipin_reroute_min_terms.value) ||
         attempt + 1 == ac.max_total_attempts))
        landed = try_lift_crossing_siblings(ac, open_try, open, open_before, crossing);
    const std::vector<std::size_t> residual = (!open.job.plane && !landed) ? collect_residual_blockers(ac, open, held, crossing) : std::vector<std::size_t>{};
    std::string names;
    for (const std::size_t other : crossing) names += " " + net_name(ac.ctx, other);
    if (names.empty() && !self_pierce_vias.empty()) names = " sibling plane drops";
    auto rollback_step = [&](const std::string& reason, bool pour_ok, std::optional<std::size_t> blamed_other) -> NetAttemptOutcome {
        ac.ctx.world.rollback(step);
        open = open_before;
        for (std::size_t slot = 0; slot < crossing.size(); ++slot) ac.ctx.states[crossing[slot]] = moved_before[slot];
        ac.ctx.lanes_dirty = true;
        ac.ctx.spent["moved nets and the open net laid again"].seconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - relaid).count();
        ac.ctx.spent["moved nets and the open net laid again"].opened += ac.ctx.report.opened - relaid_opened;
        const std::size_t cur_attempt = open.job.plane ? plane_attempt : attempt, cur_limit = open.job.plane ? ac.rip_chain_limit : ac.max_total_attempts;
        if (!in_way.empty() && cur_attempt + 1 < cur_limit) {
            const float hist_cap = static_cast<float>(constants::congestion_cap.value), wall_bump = static_cast<float>(constants::congestion_wall_bump.value);
            for (const std::size_t id : in_way)
                if (ac.ctx.world.present(id)) ac.ctx.congestion.bump_item(ac.ctx.world.item(id), wall_bump, hist_cap);
            ac.tried += reason;
            const std::size_t dual_cap = std::min(ac.rip_cap, static_cast<std::size_t>(negotiate_dual_rip_cap.value));
            if (!open.job.plane && pour_ok && !residual.empty() && crossing.size() < dual_cap) {
                carry.items = in_way;
                for (const std::size_t id : residual)
                    if (std::find(carry.items.begin(), carry.items.end(), id) == carry.items.end()) carry.items.push_back(id);
                return {false, true};
            }
            carry.items.clear();
            if (in_way.size() <= 1 || !pour_ok || crossing.size() <= 1) {
                ac.firm.insert(ac.firm.end(), in_way.begin(), in_way.end());
            } else {
                const int blamed_net = ac.ctx.states[blamed_other.value_or(crossing.back())].job.net;
                for (const std::size_t id : in_way)
                    if (ac.ctx.world.present(id) && ac.ctx.world.item(id).net == blamed_net) ac.firm.push_back(id);
            }
            return {false, true};
        }
        carry.items.clear();
        return give_up_open_net(ac, open, held, pin, reason) ? NetAttemptOutcome{false, true} : NetAttemptOutcome{true, false};
    };
    if (!landed) return rollback_step("; moving" + names + " did not join it", true, std::nullopt);
    const std::size_t gained = open.outcome.joined > open_before.outcome.joined
        ? open.outcome.joined - open_before.outcome.joined : std::size_t{0};
    bool lost_excess = false;
    std::optional<std::size_t> blamed_other;
    if (!verify_crossing_pours(ac, crossing, moved_before, other_pour_held, gained, lost_excess, blamed_other))
        return rollback_step(lost_excess ? "; moving" + names + " lost more links than it joined" : "; moving" + names + " broke its power pour", false, blamed_other);
    carry.items.clear();
    record_negotiation_success(ac, open, open_before, crossing, moved_before, step, names);
    ac.ctx.spent["moved nets and the open net laid again"].seconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - relaid).count();
    ac.ctx.spent["moved nets and the open net laid again"].opened += ac.ctx.report.opened - relaid_opened;
    return {};
}

static NetAttemptOutcome run_single_negotiation_attempt(AttemptCtx& ac, std::size_t attempt, CarryBlockers& carry) {
    State& open = ac.ctx.states[ac.failed];
    RunSetup held = build_held_setup(ac, open);
    const auto searched = std::chrono::steady_clock::now();
    const std::size_t searched_opened = ac.ctx.report.opened;
    if (!open.job.plane || ac.world_changed_since_route) {
        route_with_lanes(ac.ctx, held, open, false, false, &ac.clear_dead);
        ac.world_changed_since_route = false;
    }
    if (!open_state(open)) {
        ac.ctx.spent["searches through copper"].seconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - searched).count();
        ac.ctx.spent["searches through copper"].opened += ac.ctx.report.opened - searched_opened;
        return {true, false};
    }
    std::vector<std::size_t> crossing, self_pierce_vias, in_way = open.wall_items;
    bound_items(ac.ctx.world, in_way, ac.area);
    std::optional<Path> way = open.through;
    std::size_t way_terminal = open.through_terminal, pin = open.job.terminals.size(), plane_attempt = 0;
    in_way.erase(std::remove_if(in_way.begin(), in_way.end(), [&](std::size_t id) {
        return std::binary_search(held.search.firm.begin(), held.search.firm.end(), id);
    }), in_way.end());
    bool leaning = false;
    if (open.job.plane) {
        const int action = select_plane_crossing(ac, open, held, pin, plane_attempt, way, way_terminal, leaning, in_way, crossing, self_pierce_vias);
        if (action == 1) return {true, false};
        if (action == 2) return {false, true};
    } else {
        select_non_plane_crossing(ac, open, held, carry, in_way, crossing);
    }
    ac.ctx.spent["searches through copper"].seconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - searched).count();
    ac.ctx.spent["searches through copper"].opened += ac.ctx.report.opened - searched_opened;
    if (crossing.empty() && self_pierce_vias.empty())
        return give_up_open_net(ac, open, held, pin, "; no way is left through copper that can move") ? NetAttemptOutcome{false, true} : NetAttemptOutcome{true, false};
    if (crossing.size() > ac.rip_cap)
        return give_up_open_net(ac, open, held, pin, "; its way would move more than " + std::to_string(ac.rip_cap) + " nets") ? NetAttemptOutcome{false, true} : NetAttemptOutcome{true, false};
    return execute_negotiation_rip(ac, open, held, attempt, pin, plane_attempt, way, way_terminal, leaning, in_way, crossing, self_pierce_vias, carry);
}

static std::vector<std::size_t> bump_reciprocal_cycles(DriverContext& ctx, std::size_t round, std::size_t failed,
                                                       const std::map<std::pair<std::size_t, std::size_t>, std::size_t>& displaced_by) {
    std::vector<std::size_t> cycle_firm;
    const float hist_cap = static_cast<float>(constants::congestion_cap.value);
    const float cycle_bump = static_cast<float>(constants::congestion_bump.value * (1.0 + static_cast<double>(round) * constants::congestion_round_gain.value) * constants::cycle_congestion_gain.value);
    for (std::size_t other = 0; other < ctx.states.size(); ++other) {
        if (other == failed) continue;
        const auto it_a = displaced_by.find({failed, other});
        const auto it_b = displaced_by.find({other, failed});
        if (it_a != displaced_by.end() && it_a->second >= 1 && it_b != displaced_by.end() && it_b->second >= 1) {
            for (const std::size_t id : ctx.states[other].items) {
                if (!ctx.world.present(id)) continue;
                cycle_firm.push_back(id);
                ctx.congestion.bump_item(ctx.world.item(id), cycle_bump, hist_cap);
            }
        }
    }
    return cycle_firm;
}

bool run_negotiate_queue(DriverContext& ctx, NegotiationState& neg, const RunSetup& talks, std::size_t round,
                         std::size_t rip_cap, std::size_t requeue_cap, bool use_settled, bool relax_width,
                         std::deque<std::size_t>& queue, std::vector<char>& queued, std::vector<std::size_t>& requeues, std::size_t& pass_ripped) {
    std::map<std::pair<std::size_t, std::size_t>, std::size_t> displaced_by;
    std::size_t visited = 0;
    const std::size_t progress_step = static_cast<std::size_t>(negotiate_progress_interval.value);
    while (!queue.empty()) {
        if (check_stopped(ctx)) return false;
        const std::size_t failed = queue.front();
        queue.pop_front();
        queued[failed] = 0;
        if (!open_state(ctx.states[failed])) continue;
        if (use_settled) {
            const auto settled = neg.settled_fail.find(failed);
            if (settled != neg.settled_fail.end() && !changed_within(neg, settled->second)) {
                const std::string skipped = "; not negotiated again, as nothing has been laid or lifted where its searches went since its last negotiation";
                if (ctx.states[failed].tried.find(skipped) == std::string::npos) ctx.states[failed].tried += skipped;
                continue;
            }
        }
        ++visited;
        if (visited % progress_step == 0) {
            tell(ctx, "round-progress round " + std::to_string(round + 1) + " visited " + std::to_string(visited) +
                      " remaining " + std::to_string(queue.size()) + " joined " + std::to_string(joined_now(ctx)) +
                      " lattice points " + std::to_string(ctx.report.opened));
        }
        tell(ctx, "round " + std::to_string(round + 1) + " open net " + net_name(ctx, failed) + ", joined " +
                  std::to_string(joined_now(ctx)) + ", lattice points " + std::to_string(ctx.report.opened));
        ctx.spent.clear();
        ctx.lifts.clear();
        std::optional<Box> area;
        for (const Terminal& terminal : ctx.states[failed].job.terminals) bound_items(ctx.world, terminal.items, area);
        bound_items(ctx.world, ctx.states[failed].items, area);
        bound_items(ctx.world, ctx.states[failed].wall_items, area);
        if (area) area = layout::grown(*area, talks.search.margin);
        const std::size_t failed_before = ctx.states[failed].outcome.joined;
        std::vector<std::size_t> cycle_firm = bump_reciprocal_cycles(ctx, round, failed, displaced_by);
        const std::size_t base_chain = static_cast<std::size_t>(constants::rip_chain.value);
        const std::size_t rip_chain_limit = queue.size() >= static_cast<std::size_t>(high_open_rip_chain_min_nets.value)
            ? std::min(base_chain, static_cast<std::size_t>(high_open_rip_chain_cap.value))
            : base_chain;
        std::size_t open_term_count = 0;
        if (ctx.states[failed].job.plane) {
            for (std::size_t t = 0; t < ctx.states[failed].done.size(); ++t)
                if (!ctx.states[failed].done[t] && (ctx.states[failed].taps.empty() || ctx.states[failed].taps[t].empty())) ++open_term_count;
        }
        const std::size_t max_total_attempts = ctx.states[failed].job.plane
            ? rip_chain_limit * std::max<std::size_t>(1, std::min(open_term_count, static_cast<std::size_t>(plane_rip_max_terms.value)))
            : rip_chain_limit;
        AttemptCtx ac{ctx, neg, talks, round, rip_cap, requeue_cap, relax_width, failed, queue, queued, requeues, pass_ripped, displaced_by, area,
                      {}, std::move(cycle_firm), {}, {}, true, -1, {}, true, rip_chain_limit, max_total_attempts, {}, {}, std::nullopt};
        if (ctx.states[failed].job.plane) {
            constexpr const char* bare_tag = " finds no place for a via to its plane even on the board without routed copper";
            const State& st = ctx.states[failed];
            for (std::size_t t = 0; t < st.done.size(); ++t) {
                if (st.done[t] != 0 || st.job.terminals[t].items.empty()) continue;
                const std::string marker = ctx.world.item(st.job.terminals[t].items.front()).owner + bare_tag;
                if (st.tried.find(marker) != std::string::npos) {
                    ac.given_up.insert(t);
                    ac.tried += "; " + marker;
                }
            }
        }
        CarryBlockers carry;
        for (std::size_t attempt = 0; attempt < max_total_attempts && open_state(ctx.states[failed]); ++attempt) {
            if (check_stopped(ctx)) return false;
            if (run_single_negotiation_attempt(ac, attempt, carry).break_loop) break;
        }
        if (use_settled && open_state(ctx.states[failed]) && ctx.states[failed].outcome.joined <= failed_before && area)
            neg.settled_fail[failed] = {neg.clock, *area};
        ctx.states[failed].tried = ac.tried;
        tell(ctx, spent_text(ctx, net_name(ctx, failed)));
    }
    return true;
}

}
