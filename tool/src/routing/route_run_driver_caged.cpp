#include "route_run_driver_internal.hpp"

#include <algorithm>
#include <deque>
#include <set>

namespace schgen::route::run_detail {

void collect_caged_probes(const SearchResult& sr, std::vector<Item>& collected_pour_probes) {
    const std::size_t sat_probe_cap = static_cast<std::size_t>(caged_sat_probe_cap.value);
    for (const Item& p : sr.pour_probes) {
        if (collected_pour_probes.size() >= sat_probe_cap) break;
        if (std::none_of(collected_pour_probes.begin(), collected_pour_probes.end(),
                         [&](const Item& prev) { return prev.shape.core[0] == p.shape.core[0]; }))
            collected_pour_probes.push_back(p);
    }
}

static std::vector<std::size_t> build_hard_firm(const DriverContext& ctx, std::size_t failed) {
    std::vector<std::size_t> hard_firm;
    for (std::size_t s_i = 0; s_i < ctx.states.size(); ++s_i) {
        if (s_i == failed) continue;
        const State& oth = ctx.states[s_i];
        const bool big_rail = oth.planned_rail && oth.job.terminals.size() > static_cast<std::size_t>(planned_rail_nudge_max_pins.value);
        if (oth.coupled || big_rail) {
            hard_firm.insert(hard_firm.end(), oth.items.begin(), oth.items.end());
            for (const std::vector<std::size_t>& st_ids : oth.stubs) hard_firm.insert(hard_firm.end(), st_ids.begin(), st_ids.end());
            continue;
        }
        const NetClass& onc = ctx.board.rules.classes[ctx.board.nets[static_cast<std::size_t>(oth.job.net)].net_class];
        const Nm o_drill = ctx.board.rules.vias[onc.via].drill;
        if (oth.job.plane) {
            for (std::size_t t_i = 0; t_i < oth.drops.size(); ++t_i) {
                const bool held_t = !oth.held.empty() && oth.held[t_i];
                const bool tapped_t = t_i < oth.taps.size() && !oth.taps[t_i].empty();
                const bool multi_t = t_i < oth.amps.size() && vias_for(oth.amps[t_i], o_drill) > 1;
                if (held_t || tapped_t || multi_t) {
                    hard_firm.insert(hard_firm.end(), oth.drops[t_i].begin(), oth.drops[t_i].end());
                    if (t_i < oth.stubs.size()) hard_firm.insert(hard_firm.end(), oth.stubs[t_i].begin(), oth.stubs[t_i].end());
                }
            }
            continue;
        }
        for (const State::Laid& lp : oth.paths)
            if (lp.coupled) hard_firm.insert(hard_firm.end(), lp.items.begin(), lp.items.end());
        for (std::size_t t_i = 0; t_i < oth.stubs.size(); ++t_i)
            if ((!oth.held.empty() && oth.held[t_i]) || (t_i < oth.taps.size() && !oth.taps[t_i].empty()))
                hard_firm.insert(hard_firm.end(), oth.stubs[t_i].begin(), oth.stubs[t_i].end());
    }
    const State& open = ctx.states[failed];
    std::size_t first_open = open.job.terminals.size();
    for (std::size_t t_i = 0; t_i < open.done.size() && first_open == open.job.terminals.size(); ++t_i)
        if (!open.done[t_i] && (!open.job.plane || open.taps.empty() || open.taps[t_i].empty())) first_open = t_i;
    const Nm cur_width = own_width_of(ctx.board, open, first_open);
    const std::vector<std::size_t> zero_requeues(ctx.states.size(), 0);
    const std::vector<std::size_t> rule_firm =
        firm_by_rule(ctx, failed, cur_width, zero_requeues, static_cast<std::size_t>(constants::endgame_requeues.value), true);
    hard_firm.insert(hard_firm.end(), rule_firm.begin(), rule_firm.end());
    sort_unique_ids(hard_firm);
    return hard_firm;
}

static void record_probe_hits(const DriverContext& ctx, const SearchSetup& probe_s, int open_net,
                              const SearchResult& pr, std::vector<std::size_t>& hit_items, std::vector<int>& blocker_nets) {
    auto record_list = [&](const std::vector<std::size_t>& ids) {
        for (const std::size_t id : ids) {
            if (id < ctx.board.fixed.size() || !ctx.world.present(id) || ctx.world.item(id).net == open_net ||
                std::binary_search(probe_s.firm.begin(), probe_s.firm.end(), id))
                continue;
            hit_items.push_back(id);
            const int bn = ctx.world.item(id).net;
            if (std::find(blocker_nets.begin(), blocker_nets.end(), bn) == blocker_nets.end()) blocker_nets.push_back(bn);
        }
    };
    record_list(pr.crossed);
    record_list(pr.blockers);
}

static bool caged_net_locked(const DriverContext& ctx, const std::vector<std::size_t>& firm, std::size_t b_idx) {
    const State& bst = ctx.states[b_idx];
    if (bst.coupled) return true;
    const bool big_rail =
        bst.planned_rail && bst.job.terminals.size() > static_cast<std::size_t>(planned_rail_nudge_max_pins.value);
    if (big_rail) return true;
    if (!bst.job.plane && std::any_of(bst.items.begin(), bst.items.end(), [&](std::size_t id) {
            return std::binary_search(firm.begin(), firm.end(), id);
        }))
        return true;
    return false;
}

static void append_state_walls(const DriverContext& ctx, const SearchSetup& probe_s, const State& open_st,
                               std::vector<std::size_t>& hit_items, std::vector<int>& blocker_nets) {
    for (const std::size_t wid : open_st.wall_items)
        if (wid >= ctx.board.fixed.size() && ctx.world.present(wid) && !std::binary_search(probe_s.firm.begin(), probe_s.firm.end(), wid))
            hit_items.push_back(wid);
    for (const int wn : open_st.walls) {
        const auto fit = ctx.index_of.find(wn);
        if (fit == ctx.index_of.end() || caged_net_locked(ctx, probe_s.firm, fit->second)) continue;
        if (std::find(blocker_nets.begin(), blocker_nets.end(), wn) == blocker_nets.end()) blocker_nets.push_back(wn);
    }
}

static bool any_usable_blocker(const DriverContext& ctx, std::size_t failed, const std::vector<int>& blocker_nets) {
    return std::any_of(blocker_nets.begin(), blocker_nets.end(), [&](int bn) {
        const auto fit = ctx.index_of.find(bn);
        return fit != ctx.index_of.end() && fit->second != failed && !ctx.states[fit->second].coupled;
    });
}

static void probe_caged_plane_term(DriverContext& ctx, std::size_t failed, std::size_t t_i, std::size_t dir_try,
                                   const SearchSetup& probe_s, std::vector<Item>& collected_pour_probes,
                                   std::vector<std::size_t>& hit_items, std::vector<std::size_t>& self_pour_hits,
                                   std::vector<int>& blocker_nets) {
    const State& open_st = ctx.states[failed];
    const std::vector<std::size_t> t_sources = with_stubs(open_st, t_i);
    const SearchResult pr = find_plane_drop(ctx.world, probe_s, open_st.job.net, t_sources);
    ctx.report.opened += pr.opened;
    collect_caged_probes(pr, collected_pour_probes);
    if (!pr.pour_blockers.empty()) {
        const NetClass& open_nc = ctx.board.rules.classes[ctx.board.nets[static_cast<std::size_t>(open_st.job.net)].net_class];
        const Nm open_drill = ctx.board.rules.vias[open_nc.via].drill;
        for (const std::size_t pid : pr.pour_blockers) {
            if (pid < ctx.board.fixed.size() || !ctx.world.present(pid)) continue;
            if (std::binary_search(probe_s.firm.begin(), probe_s.firm.end(), pid)) continue;
            const Item& pit = ctx.world.item(pid);
            if (pit.kind != ItemKind::via) continue;
            if (pit.net != open_st.job.net) {
                if (pit.net == no_net) continue;
                const auto fit = ctx.index_of.find(pit.net);
                if (fit == ctx.index_of.end() || fit->second == failed || ctx.states[fit->second].coupled) continue;
                if (std::find(hit_items.begin(), hit_items.end(), pid) == hit_items.end()) hit_items.push_back(pid);
                if (std::find(blocker_nets.begin(), blocker_nets.end(), pit.net) == blocker_nets.end()) blocker_nets.push_back(pit.net);
            } else if (self_pour_hits.size() < static_cast<std::size_t>(caged_self_pour_cap.value)) {
                if (std::find(self_pour_hits.begin(), self_pour_hits.end(), pid) == self_pour_hits.end() &&
                    is_movable_own_drop_via(open_st, t_i, open_drill, pid))
                    self_pour_hits.push_back(pid);
            }
        }
        if (!any_usable_blocker(ctx, failed, blocker_nets) && self_pour_hits.empty())
            record_probe_hits(ctx, probe_s, open_st.job.net, pr, hit_items, blocker_nets);
    } else {
        record_probe_hits(ctx, probe_s, open_st.job.net, pr, hit_items, blocker_nets);
    }
    const bool need_lean = pr.pour_blockers.empty()
        ? (!pr.path || !any_usable_blocker(ctx, failed, blocker_nets))
        : (!any_usable_blocker(ctx, failed, blocker_nets) && self_pour_hits.empty());
    if (need_lean) {
        const std::vector<std::size_t> lean_tree = build_plane_lean_tree(ctx.world, open_st, t_i);
        if (!lean_tree.empty()) {
            const SearchResult lpr = find_path(ctx.world, probe_s, open_st.job.net, t_sources, lean_tree);
            ctx.report.opened += lpr.opened;
            collect_caged_probes(lpr, collected_pour_probes);
            record_probe_hits(ctx, probe_s, open_st.job.net, lpr, hit_items, blocker_nets);
        }
    }
    if (dir_try == 0 && !any_usable_blocker(ctx, failed, blocker_nets) && self_pour_hits.empty())
        append_state_walls(ctx, probe_s, open_st, hit_items, blocker_nets);
}

static void probe_caged_non_plane(DriverContext& ctx, std::size_t failed, std::size_t dir_try,
                                  const SearchSetup& probe_s, std::size_t max_caged_blockers,
                                  std::vector<std::size_t>& saved_pour_blockers, std::vector<Item>& collected_pour_probes,
                                  std::vector<std::size_t>& hit_items, std::vector<int>& blocker_nets) {
    const State& open_st = ctx.states[failed];
    if (dir_try == 1 && !saved_pour_blockers.empty()) {
        for (const std::size_t pid : saved_pour_blockers) {
            if (pid < ctx.board.fixed.size() || !ctx.world.present(pid)) continue;
            if (std::binary_search(probe_s.firm.begin(), probe_s.firm.end(), pid)) continue;
            const Item& pit = ctx.world.item(pid);
            if (pit.kind != ItemKind::via || pit.net == open_st.job.net || pit.net == no_net) continue;
            const auto fit = ctx.index_of.find(pit.net);
            if (fit == ctx.index_of.end() || fit->second == failed || ctx.states[fit->second].coupled) continue;
            if (std::find(blocker_nets.begin(), blocker_nets.end(), pit.net) == blocker_nets.end()) {
                if (blocker_nets.size() >= max_caged_blockers) continue;
                blocker_nets.push_back(pit.net);
            }
            if (std::find(hit_items.begin(), hit_items.end(), pid) == hit_items.end()) hit_items.push_back(pid);
        }
        if (!blocker_nets.empty()) return;
        hit_items.clear();
    }
    std::vector<std::size_t> joined_tree, unjoined_terms;
    collect_non_plane_probe_targets(ctx.world, open_st, joined_tree, unjoined_terms);
    for (const std::size_t ut : unjoined_terms) {
        if (joined_tree.empty()) break;
        const SearchResult pr = find_path(ctx.world, probe_s, open_st.job.net, with_stubs(open_st, ut), joined_tree);
        ctx.report.opened += pr.opened;
        collect_caged_probes(pr, collected_pour_probes);
        record_probe_hits(ctx, probe_s, open_st.job.net, pr, hit_items, blocker_nets);
        if (dir_try == 0) {
            for (const std::size_t pid : pr.pour_blockers)
                if (std::find(saved_pour_blockers.begin(), saved_pour_blockers.end(), pid) == saved_pour_blockers.end())
                    saved_pour_blockers.push_back(pid);
        }
    }
    if (dir_try == 0) append_state_walls(ctx, probe_s, open_st, hit_items, blocker_nets);
}

static bool lift_caged_blockers(DriverContext& ctx, std::size_t failed, const std::vector<std::size_t>& blockers,
                                const std::vector<std::size_t>& hit_items, const std::vector<std::size_t>& self_pour_hits,
                                std::set<std::size_t>& lifted_stubs, std::set<int>& blocker_net_set) {
    const std::set<std::size_t> hit_set(hit_items.begin(), hit_items.end());
    bool lifted_any = false;
    auto clear_stub_if_hit = [&](State& bst, std::size_t t_i, bool require_hit) {
        if (t_i >= bst.stubs.size() || bst.stubs[t_i].empty()) return false;
        if (!require_hit && !std::any_of(bst.stubs[t_i].begin(), bst.stubs[t_i].end(), [&](std::size_t id) { return hit_set.count(id) != 0; }))
            return false;
        for (const std::size_t sid : bst.stubs[t_i]) {
            lifted_stubs.insert(sid);
            if (ctx.world.present(sid)) ctx.world.remove(sid);
        }
        bst.stubs[t_i].clear();
        return true;
    };
    for (const std::size_t b_idx : blockers) {
        State& bst = ctx.states[b_idx];
        blocker_net_set.insert(bst.job.net);
        const NetClass& bnc = ctx.board.rules.classes[ctx.board.nets[static_cast<std::size_t>(bst.job.net)].net_class];
        const Nm b_drill = ctx.board.rules.vias[bnc.via].drill;
        if (bst.job.plane) {
            std::vector<std::size_t> plane_hits;
            for (std::size_t t_i = 0; t_i < bst.drops.size(); ++t_i) {
                if (!bst.done[t_i] || (!bst.held.empty() && bst.held[t_i]) || (t_i < bst.taps.size() && !bst.taps[t_i].empty())) continue;
                if (t_i < bst.amps.size() && vias_for(bst.amps[t_i], b_drill) > 1) continue;
                const bool hit_d = std::any_of(bst.drops[t_i].begin(), bst.drops[t_i].end(), [&](std::size_t id) { return hit_set.count(id) != 0; });
                const bool hit_s = t_i < bst.stubs.size() && std::any_of(bst.stubs[t_i].begin(), bst.stubs[t_i].end(), [&](std::size_t id) { return hit_set.count(id) != 0; });
                if (hit_d || hit_s) {
                    plane_hits.insert(plane_hits.end(), bst.drops[t_i].begin(), bst.drops[t_i].end());
                    if (hit_s && clear_stub_if_hit(bst, t_i, true)) lifted_any = true;
                }
            }
            if (!plane_hits.empty()) {
                lift_drops(ctx.world, bst, plane_hits);
                lifted_any = true;
            }
            continue;
        }
        if (!bst.items.empty()) {
            lift(ctx.world, bst);
            lifted_any = true;
        }
        for (std::size_t t_i = 0; t_i < bst.stubs.size(); ++t_i) {
            if ((!bst.held.empty() && bst.held[t_i]) || (t_i < bst.taps.size() && !bst.taps[t_i].empty())) continue;
            if (clear_stub_if_hit(bst, t_i, false)) lifted_any = true;
        }
    }
    if (!self_pour_hits.empty()) {
        lift_drops(ctx.world, ctx.states[failed], self_pour_hits);
        lifted_any = true;
    }
    return lifted_any;
}

static SearchSetup build_caged_probe_setup(const DriverContext& ctx, const RunSetup& talks,
                                           const std::vector<std::size_t>& hard_firm,
                                           const std::vector<std::size_t>& tried_blocker_items) {
    SearchSetup probe_s = talks.search;
    probe_s.soft_from = ctx.board.fixed.size();
    probe_s.firm = hard_firm;
    probe_s.firm.insert(probe_s.firm.end(), tried_blocker_items.begin(), tried_blocker_items.end());
    sort_unique_ids(probe_s.firm);
    probe_s.lanes.clear();
    probe_s.narrowest = true;
    probe_s.strict_dam = false;
    probe_s.collect_pour_blockers_on_soft = true;
    return probe_s;
}

static bool reroute_lifted_caged_blockers(DriverContext& ctx, NegotiationState& neg, const RunSetup& talks,
                                        std::size_t caged_round, std::size_t failed,
                                        const std::vector<std::size_t>& blockers, std::size_t& sub_ripped,
                                        bool& stopped_early) {
    const std::size_t end_rounds = static_cast<std::size_t>(constants::endgame_passes.value);
    const std::size_t end_cap = static_cast<std::size_t>(constants::endgame_rip_most.value);
    const std::size_t end_requeue = static_cast<std::size_t>(constants::endgame_requeues.value);
    std::deque<std::size_t> b_queue;
    std::vector<char> b_queued(ctx.states.size(), 0);
    for (const std::size_t b_idx : blockers) {
        RunSetup clean_reroute = talks;
        clean_reroute.negotiate = false;
        clean_reroute.search.firm = ctx.states[failed].items;
        std::sort(clean_reroute.search.firm.begin(), clean_reroute.search.firm.end());
        route_with_dam_fallback(ctx, clean_reroute, ctx.states[b_idx]);
        if (open_state(ctx.states[b_idx])) {
            b_queued[b_idx] = 1;
            b_queue.push_back(b_idx);
        }
    }
    if (!b_queue.empty()) {
        std::vector<std::size_t> b_requeues(ctx.states.size(), 0);
        b_requeues[failed] = end_requeue;
        if (!run_negotiate_queue(ctx, neg, talks, ctx.setup.passes + end_rounds + caged_round, end_cap, end_requeue, false, true, b_queue, b_queued, b_requeues, sub_ripped)) {
            stopped_early = true;
            return false;
        }
    }
    retry_open_nets_non_regressive(ctx, talks);
    return true;
}

static bool planned_rails_intact(const DriverContext& ctx, const std::vector<State>& before,
                                 const std::vector<std::size_t>& blockers) {
    for (const std::size_t b_idx : blockers) {
        if (!before[b_idx].planned_rail) continue;
        const State& ost = ctx.states[b_idx];
        if (ost.outcome.joined < before[b_idx].outcome.joined) return false;
        if (!load_of(ctx.world, ost.items, BranchCluster::finished).sound) return false;
    }
    return true;
}

static bool execute_caged_reroute_step(DriverContext& ctx, NegotiationState& neg, const RunSetup& talks,
                                       std::size_t caged_round, std::size_t failed,
                                       const std::vector<std::size_t>& blockers,
                                       const std::vector<std::size_t>& hit_items,
                                       const std::vector<std::size_t>& self_pour_hits,
                                       std::size_t& round_recovered, bool& stopped_early) {
    const std::size_t total_links = links_now(ctx);
    const DriverSnapshot snap = DriverSnapshot::capture(ctx, true);
    std::set<std::size_t> lifted_stubs;
    std::set<int> blocker_net_set;
    if (!lift_caged_blockers(ctx, failed, blockers, hit_items, self_pour_hits, lifted_stubs, blocker_net_set)) {
        ctx.world.rollback(snap.mark);
        ctx.states = snap.states;
        return false;
    }
    std::vector<Lane> live_lanes, prio_lanes;
    for (const Lane& ln : snap.all_lanes) {
        if (lifted_stubs.count(ln.stub) != 0) continue;
        live_lanes.push_back(ln);
        if (blocker_net_set.count(ln.net) == 0 && ln.net != ctx.states[failed].job.net) prio_lanes.push_back(ln);
    }
    init_active_lanes(ctx, prio_lanes);
    const std::size_t failed_joined_before = snap.states[failed].outcome.joined;
    RunSetup prio = talks;
    prio.negotiate = false;
    prio.search.firm.clear();
    route_with_dam_fallback(ctx, prio, ctx.states[failed]);
    init_active_lanes(ctx, live_lanes);
    if (ctx.states[failed].outcome.joined <= failed_joined_before) {
        snap.restore(ctx, true);
        return false;
    }
    std::size_t sub_ripped = 0;
    if (!reroute_lifted_caged_blockers(ctx, neg, talks, caged_round, failed, blockers, sub_ripped, stopped_early))
        return false;
    const std::size_t now = joined_now(ctx);
    const std::pair<std::size_t, std::size_t> found_faults = now > snap.had ? faults_now(ctx) : snap.faults;
    if (now > snap.had && found_faults.first <= snap.faults.first && planned_rails_intact(ctx, snap.states, blockers) &&
        (now < total_links || found_faults.second <= snap.faults.second)) {
        ctx.known_faults = found_faults;
        ctx.report.ripped += blockers.size() + sub_ripped;
        ++round_recovered;
        tell(ctx, "caged recovery round " + std::to_string(caged_round + 1) + " kept " + net_name(ctx, failed) + ": joined " +
                  std::to_string(now) + " against " + std::to_string(snap.had) + ", faults " + std::to_string(found_faults.second));
        return true;
    }
    snap.restore(ctx, true);
    return false;
}

static bool try_caged_blocker_recovery(DriverContext& ctx, NegotiationState& neg, const RunSetup& talks,
                                       std::size_t caged_round, std::size_t failed, std::optional<std::size_t> target_term,
                                       const std::vector<std::size_t>& hard_firm, std::vector<Item>& collected_pour_probes,
                                       std::size_t& round_recovered, bool& stopped_early) {
    const std::size_t max_caged_blockers = static_cast<std::size_t>(caged_recovery_max_blockers.value);
    std::vector<std::size_t> tried_blocker_items, saved_pour_blockers;
    const std::size_t plain_dir_tries = static_cast<std::size_t>(caged_dir_tries_plain.value);
    const std::size_t pour_dir_tries = static_cast<std::size_t>(caged_dir_tries_pour.value);
    for (std::size_t dir_try = 0; dir_try < (saved_pour_blockers.empty() ? plain_dir_tries : pour_dir_tries) && open_state(ctx.states[failed]); ++dir_try) {
        if (target_term && ctx.states[failed].done[*target_term]) break;
        std::vector<std::size_t> hit_items, self_pour_hits;
        std::vector<int> blocker_nets;
        const SearchSetup probe_s = build_caged_probe_setup(ctx, talks, hard_firm, tried_blocker_items);
        if (target_term)
            probe_caged_plane_term(ctx, failed, *target_term, dir_try, probe_s, collected_pour_probes, hit_items, self_pour_hits, blocker_nets);
        else
            probe_caged_non_plane(ctx, failed, dir_try, probe_s, max_caged_blockers, saved_pour_blockers, collected_pour_probes, hit_items, blocker_nets);
        std::vector<std::size_t> blockers;
        for (const int bnet : blocker_nets) {
            if (blockers.size() >= max_caged_blockers) break;
            const auto fit = ctx.index_of.find(bnet);
            if (fit == ctx.index_of.end() || fit->second == failed || caged_net_locked(ctx, hard_firm, fit->second)) continue;
            if (std::find(blockers.begin(), blockers.end(), fit->second) == blockers.end()) blockers.push_back(fit->second);
        }
        if (blockers.empty() && self_pour_hits.empty()) break;
        if (execute_caged_reroute_step(ctx, neg, talks, caged_round, failed, blockers, hit_items, self_pour_hits, round_recovered, stopped_early))
            return true;
        if (stopped_early) return false;
        for (const std::size_t hid : hit_items)
            if (hid >= ctx.board.fixed.size() && ctx.world.present(hid)) tried_blocker_items.push_back(hid);
        for (const std::size_t sid : self_pour_hits)
            if (sid >= ctx.board.fixed.size() && ctx.world.present(sid)) tried_blocker_items.push_back(sid);
    }
    return false;
}

static std::vector<std::size_t> collect_blocking_return_records(const DriverContext& ctx, std::size_t failed,
                                                                std::optional<std::size_t> target_term,
                                                                const std::vector<std::size_t>& hit_items) {
    if (ctx.pair_returns.empty()) return {};
    const std::size_t cap = static_cast<std::size_t>(caged_return_relocate_cap.value);
    const double reach = static_cast<double>(caged_return_relocate_reach.value);
    std::map<std::size_t, std::size_t> via_to_rec;
    for (std::size_t r = 0; r < ctx.pair_returns.size(); ++r)
        for (const std::size_t vid : ctx.pair_returns[r].via_ids)
            if (ctx.world.present(vid)) via_to_rec[vid] = r;
    std::vector<std::size_t> picked;
    for (const std::size_t hid : hit_items) {
        const auto found = via_to_rec.find(hid);
        if (found == via_to_rec.end()) continue;
        if (std::find(picked.begin(), picked.end(), found->second) == picked.end()) {
            picked.push_back(found->second);
            if (picked.size() >= cap) return picked;
        }
    }
    const State& open_st = ctx.states[failed];
    std::vector<Point> anchors;
    if (target_term) {
        anchors.push_back(open_st.job.terminals[*target_term].centre);
    } else {
        std::vector<std::size_t> joined_tree, unjoined_terms;
        collect_non_plane_probe_targets(ctx.world, open_st, joined_tree, unjoined_terms);
        for (const std::size_t ut : unjoined_terms) anchors.push_back(open_st.job.terminals[ut].centre);
    }
    std::vector<std::pair<double, std::size_t>> nearby;
    for (std::size_t r = 0; r < ctx.pair_returns.size(); ++r) {
        if (std::find(picked.begin(), picked.end(), r) != picked.end()) continue;
        double best_d = reach + 1.0;
        for (const std::size_t vid : ctx.pair_returns[r].via_ids) {
            if (!ctx.world.present(vid)) continue;
            const Point vp = ctx.world.item(vid).shape.core[0];
            for (const Point& a : anchors) best_d = std::min(best_d, length_of(vp, a));
        }
        if (best_d <= reach) nearby.emplace_back(best_d, r);
    }
    std::sort(nearby.begin(), nearby.end());
    for (const auto& [dist, r] : nearby) {
        (void)dist;
        if (picked.size() >= cap) break;
        picked.push_back(r);
    }
    return picked;
}

static bool has_nearby_pair_return(const DriverContext& ctx, std::size_t failed) {
    if (ctx.pair_returns.empty()) return false;
    const State& st = ctx.states[failed];
    if (!st.job.plane) {
        return !collect_blocking_return_records(ctx, failed, std::nullopt, st.wall_items).empty();
    }
    for (std::size_t t_i = 0; t_i < st.done.size(); ++t_i) {
        if (!st.done[t_i] && !collect_blocking_return_records(ctx, failed, t_i, st.wall_items).empty()) return true;
    }
    return false;
}

static void probe_return_relocation_targets(DriverContext& ctx, const RunSetup& talks, std::size_t failed,
                                            std::optional<std::size_t> target_term,
                                            const std::vector<std::size_t>& hard_firm,
                                            std::vector<std::size_t>& rec_indices, std::vector<std::size_t>& blockers,
                                            std::vector<std::size_t>& hit_items, std::vector<std::size_t>& self_pour_hits) {
    std::vector<std::size_t> saved_pour_blockers;
    std::vector<Item> collected_pour_probes;
    std::vector<int> blocker_nets;
    const SearchSetup probe_s = build_caged_probe_setup(ctx, talks, hard_firm, {});
    const std::size_t max_caged_blockers = static_cast<std::size_t>(caged_recovery_max_blockers.value);
    if (target_term)
        probe_caged_plane_term(ctx, failed, *target_term, 0, probe_s, collected_pour_probes, hit_items, self_pour_hits, blocker_nets);
    else
        probe_caged_non_plane(ctx, failed, 0, probe_s, max_caged_blockers, saved_pour_blockers, collected_pour_probes, hit_items, blocker_nets);
    rec_indices = collect_blocking_return_records(ctx, failed, target_term, hit_items);
    for (const int bnet : blocker_nets) {
        if (blockers.size() >= max_caged_blockers) break;
        const auto fit = ctx.index_of.find(bnet);
        if (fit == ctx.index_of.end() || fit->second == failed || caged_net_locked(ctx, hard_firm, fit->second)) continue;
        if (std::find(blockers.begin(), blockers.end(), fit->second) == blockers.end()) blockers.push_back(fit->second);
    }
}

static bool execute_return_relocation_subset(DriverContext& ctx, NegotiationState& neg, const RunSetup& talks,
                                             std::size_t caged_round, std::size_t failed,
                                             const std::vector<std::size_t>& rec_subset,
                                             std::vector<std::size_t> blockers, std::vector<std::size_t> hit_items,
                                             const std::vector<std::size_t>& self_pour_hits,
                                             std::size_t& round_recovered, bool& stopped_early) {
    const std::size_t total_links = links_now(ctx);
    const DriverSnapshot snap = DriverSnapshot::capture(ctx, true);
    const std::vector<PairReturnRecord> saved_returns = ctx.pair_returns;
    std::map<std::size_t, std::vector<Point>> spurned_by_rec;
    for (const std::size_t r : rec_subset) {
        for (const std::size_t vid : ctx.pair_returns[r].via_ids) {
            if (!ctx.world.present(vid)) continue;
            const Item via_item = ctx.world.item(vid);
            spurned_by_rec[r].push_back(via_item.shape.core[0]);
            ctx.world.each_meeting(via_item, [&](std::size_t other_id) {
                if (other_id == vid || other_id < ctx.board.fixed.size() || !ctx.world.present(other_id)) return;
                const Item& other = ctx.world.item(other_id);
                if (other.net != via_item.net || other.kind == ItemKind::keepout) return;
                if (std::find(hit_items.begin(), hit_items.end(), other_id) == hit_items.end()) hit_items.push_back(other_id);
                const auto fit = ctx.index_of.find(other.net);
                if (fit != ctx.index_of.end() && fit->second != failed && !ctx.states[fit->second].coupled &&
                    std::find(blockers.begin(), blockers.end(), fit->second) == blockers.end())
                    blockers.push_back(fit->second);
            });
            ctx.world.remove(vid);
        }
        ctx.pair_returns[r].via_ids.clear();
    }
    std::set<std::size_t> lifted_stubs;
    std::set<int> blocker_net_set;
    if (!blockers.empty() || !self_pour_hits.empty())
        lift_caged_blockers(ctx, failed, blockers, hit_items, self_pour_hits, lifted_stubs, blocker_net_set);
    std::vector<Lane> live_lanes, prio_lanes;
    for (const Lane& ln : snap.all_lanes) {
        if (lifted_stubs.count(ln.stub) != 0) continue;
        live_lanes.push_back(ln);
        if (blocker_net_set.count(ln.net) == 0 && ln.net != ctx.states[failed].job.net) prio_lanes.push_back(ln);
    }
    init_active_lanes(ctx, prio_lanes);
    RunSetup prio = talks;
    prio.negotiate = false;
    prio.search.firm.clear();
    route_with_dam_fallback(ctx, prio, ctx.states[failed]);
    init_active_lanes(ctx, live_lanes);
    bool ok = ctx.states[failed].outcome.joined > snap.states[failed].outcome.joined;
    std::size_t sub_ripped = 0;
    if (ok && !blockers.empty())
        ok = reroute_lifted_caged_blockers(ctx, neg, talks, caged_round, failed, blockers, sub_ripped, stopped_early);
    if (stopped_early) return false;
    for (std::size_t slot = 0; ok && slot < rec_subset.size(); ++slot)
        ok = restitch_pair_return(ctx.world, ctx.pair_returns[rec_subset[slot]], spurned_by_rec[rec_subset[slot]]);
    if (ok) {
        const std::size_t now = joined_now(ctx);
        const std::pair<std::size_t, std::size_t> found_faults = now > snap.had ? faults_now(ctx) : snap.faults;
        if (now > snap.had && found_faults.first <= snap.faults.first && planned_rails_intact(ctx, snap.states, blockers) &&
            (now < total_links || found_faults.second <= snap.faults.second)) {
            ctx.known_faults = found_faults;
            ctx.report.ripped += blockers.size() + sub_ripped;
            ++round_recovered;
            tell(ctx, "caged return relocation round " + std::to_string(caged_round + 1) + " kept " + net_name(ctx, failed) +
                      ": joined " + std::to_string(now) + " against " + std::to_string(snap.had) + ", faults " +
                      std::to_string(found_faults.second));
            return true;
        }
    }
    snap.restore(ctx, true);
    ctx.pair_returns = saved_returns;
    return false;
}

static bool try_caged_return_via_relocation(DriverContext& ctx, NegotiationState& neg, const RunSetup& talks,
                                            std::size_t caged_round, std::size_t failed,
                                            std::optional<std::size_t> target_term,
                                            const std::vector<std::size_t>& hard_firm,
                                            std::size_t& round_recovered, bool& stopped_early) {
    if (ctx.pair_returns.empty()) return false;
    std::vector<std::size_t> rec_indices, blockers, hit_items, self_pour_hits;
    probe_return_relocation_targets(ctx, talks, failed, target_term, hard_firm, rec_indices, blockers, hit_items, self_pour_hits);
    for (std::size_t take = 1; take <= rec_indices.size(); ++take) {
        const std::vector<std::size_t> subset(rec_indices.begin(), rec_indices.begin() + static_cast<std::ptrdiff_t>(take));
        if (execute_return_relocation_subset(ctx, neg, talks, caged_round, failed, subset, blockers, hit_items,
                                             self_pour_hits, round_recovered, stopped_early))
            return true;
        if (stopped_early) return false;
    }
    return false;
}

bool run_caged_recovery_stage(DriverContext& ctx, NegotiationState& neg, const RunSetup& talks,
                              const std::function<bool(const State&)>& doomed_fixed_only) {
    const std::size_t max_caged_opens = static_cast<std::size_t>(caged_recovery_max_opens.value);
    const std::size_t max_caged_rounds = static_cast<std::size_t>(caged_recovery_rounds.value);
    for (std::size_t caged_round = 0; ctx.setup.passes > 0 && caged_round < max_caged_rounds && joined_now(ctx) < links_now(ctx); ++caged_round) {
        const std::size_t rem_opens = links_now(ctx) - joined_now(ctx);
        if (rem_opens == 0 || rem_opens > max_caged_opens) break;
        std::vector<std::size_t> open_now;
        for (std::size_t idx = 0; idx < ctx.states.size(); ++idx)
            if (open_state(ctx.states[idx]) && (!doomed_fixed_only(ctx.states[idx]) || has_nearby_pair_return(ctx, idx)))
                open_now.push_back(idx);
        if (open_now.empty()) break;
        std::size_t round_recovered = 0;
        for (const std::size_t failed : open_now) {
            if (check_stopped(ctx)) return false;
            if (!open_state(ctx.states[failed])) continue;
            if (ctx.states[failed].walls.empty() && ctx.states[failed].wall_items.empty()) {
                const std::size_t diag_mark = ctx.world.mark();
                const State diag_before = ctx.states[failed];
                route_with_lanes(ctx, talks, ctx.states[failed], false);
                if (ctx.states[failed].outcome.joined < diag_before.outcome.joined) {
                    ctx.world.rollback(diag_mark);
                    ctx.states[failed] = diag_before;
                    ctx.lanes_dirty = true;
                } else if (!open_state(ctx.states[failed])) {
                    ++round_recovered;
                    continue;
                }
            }
            std::vector<std::optional<std::size_t>> target_terms;
            if (ctx.states[failed].job.plane) {
                constexpr const char* bare_tag = " finds no place for a via to its plane even on the board without routed copper";
                const State& fst = ctx.states[failed];
                for (std::size_t t_i = 0; t_i < fst.done.size(); ++t_i) {
                    if (fst.done[t_i] || (t_i < fst.taps.size() && !fst.taps[t_i].empty())) continue;
                    if (!fst.job.terminals[t_i].items.empty() &&
                        fst.tried.find(ctx.world.item(fst.job.terminals[t_i].items.front()).owner + bare_tag) != std::string::npos)
                        continue;
                    target_terms.push_back(t_i);
                }
            } else {
                target_terms.push_back(std::nullopt);
            }
            for (const std::optional<std::size_t> target_term : target_terms) {
                if (!open_state(ctx.states[failed])) break;
                if (target_term && ctx.states[failed].done[*target_term]) continue;
                const std::vector<std::size_t> hard_firm = build_hard_firm(ctx, failed);
                std::vector<Item> collected_pour_probes;
                bool stopped_early = false;
                try_caged_blocker_recovery(ctx, neg, talks, caged_round, failed, target_term, hard_firm,
                                           collected_pour_probes, round_recovered, stopped_early);
                if (stopped_early) return false;
                if (open_state(ctx.states[failed]) && (!target_term || !ctx.states[failed].done[*target_term]))
                    try_saturated_pour_reinforcement(ctx, talks, caged_round, failed, target_term, hard_firm,
                                                     collected_pour_probes, round_recovered);
                if (open_state(ctx.states[failed]) && (!target_term || !ctx.states[failed].done[*target_term])) {
                    try_caged_return_via_relocation(ctx, neg, talks, caged_round, failed, target_term, hard_firm,
                                                    round_recovered, stopped_early);
                    if (stopped_early) return false;
                }
            }
        }
        if (round_recovered == 0) break;
    }
    return true;
}

}
