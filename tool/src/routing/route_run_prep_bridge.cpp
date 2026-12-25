#include "route_run_prep_internal.hpp"

namespace schgen::route::run_detail {
namespace {

void lift_group_stubs(World& world, std::size_t state_idx, State& st, const std::vector<std::size_t>& group,
                      Keeper& keeper, std::vector<std::pair<std::size_t, std::vector<std::size_t>>>& saved,
                      std::set<std::size_t>& lifted_stub_ids) {
    for (const std::size_t t : group) {
        saved.emplace_back(t, st.stubs[t]);
        for (const std::size_t sid : st.stubs[t]) {
            lifted_stub_ids.insert(sid);
            if (world.present(sid)) world.remove(sid);
        }
        st.stubs[t].clear();
        keeper.invalidate(state_idx, t);
    }
}

std::vector<BridgeYield> collect_bridge_yields(const World& world, const std::vector<State>& states,
                                               const BridgePlanContext& ctx, const std::set<int>& paired_nets) {
    const Board& board = world.board();
    std::vector<BridgeYield> bridge_yields;
    std::optional<Box> arch_box;
    const auto grow_part = [&](const State& st, const std::vector<std::size_t>& group) {
        for (const std::size_t t : group)
            for (const std::size_t pid : st.job.terminals[t].items) {
                const Box b = board.fixed[pid].shape.bound();
                arch_box = arch_box ? layout::united(*arch_box, b) : b;
            }
    };
    grow_part(ctx.one, ctx.g1_all);
    grow_part(ctx.two, ctx.g2_all);
    if (!arch_box) return bridge_yields;
    Box zone = layout::grown(*arch_box, ctx.arch_max);
    if (ctx.has_corridor) zone = layout::united(zone, ctx.keep_box);
    for (std::size_t s = 0; s < states.size(); ++s) {
        if (paired_nets.count(states[s].job.net) != 0) continue;
        for (std::size_t t = 0; t < states[s].job.terminals.size(); ++t) {
            if (t < states[s].taps.size() && !states[s].taps[t].empty()) continue;
            if (states[s].job.plane && t < states[s].done.size() && states[s].done[t] != 0) continue;
            if (t >= states[s].stubs.size() || states[s].stubs[t].empty()) continue;
            std::optional<Box> sbox;
            bool all_live = true;
            for (const std::size_t sid : states[s].stubs[t]) {
                if (sid < board.fixed.size() || !world.present(sid)) {
                    all_live = false;
                    break;
                }
                const Box b = world.item(sid).shape.bound();
                sbox = sbox ? layout::united(*sbox, b) : b;
            }
            if (!all_live || !sbox || !layout::overlaps(*sbox, zone)) continue;
            const Point sc{(sbox->x0 + sbox->x1) / 2, (sbox->y0 + sbox->y1) / 2};
            bridge_yields.push_back({s, t, length_of(sc, ctx.c_pt), states[s].stubs[t]});
        }
    }
    std::sort(bridge_yields.begin(), bridge_yields.end(), [](const BridgeYield& a, const BridgeYield& b) {
        if (a.dist != b.dist) return a.dist < b.dist;
        if (a.state_idx != b.state_idx) return a.state_idx < b.state_idx;
        return a.term_idx < b.term_idx;
    });
    const std::size_t yield_cap = static_cast<std::size_t>(constants::pair_stub_yield_cap.value);
    if (bridge_yields.size() > yield_cap) bridge_yields.resize(yield_cap);
    return bridge_yields;
}

std::size_t pick_nearest_unjoined(const State& st, const std::vector<std::size_t>& group, const std::vector<char>& joined) {
    std::size_t best_k = group.size();
    double best_d = std::numeric_limits<double>::max();
    for (std::size_t k = 0; k < group.size(); ++k) {
        if (joined[k]) continue;
        for (std::size_t m = 0; m < group.size(); ++m) {
            if (!joined[m]) continue;
            const double d = length_of(st.job.terminals[group[k]].centre, st.job.terminals[group[m]].centre);
            if (d < best_d) {
                best_d = d;
                best_k = k;
            }
        }
    }
    return best_k;
}

bool commit_bridge_path(World& world, const Board& board, const SearchSetup& bridge_setup, Nm dam,
                        const Path& path, std::vector<std::size_t>& step_ids) {
    const Nm vip_inset = bridge_setup.strict_dam ? static_cast<Nm>(constants::vip_edge_inset.value) : Nm{0};
    for (const Item& item : path.items) {
        if (item.kind == ItemKind::track && track_crosses_split(board, item)) return false;
        if (item.kind == ItemKind::via && (!world.pours_admit(item) || !world.has_pad_mask_dam(item, dam, vip_inset) || !via_vip_inset_ok(world, item)))
            return false;
        if (!within(item.shape, board.outline, board.rules.edge_clearance) || world.conflict(item)) return false;
        step_ids.push_back(world.add(item));
    }
    return true;
}

NetBridge route_bridge_group(World& world, const SearchSetup& bridge_setup, Nm dam, const State& st,
                             const std::vector<std::size_t>& group, std::size_t& opened) {
    const Board& board = world.board();
    NetBridge nb;
    if (group.size() < 2) return nb;
    const std::size_t net_mark = world.mark();
    std::vector<std::size_t> tree = st.job.terminals[group.front()].items;
    std::vector<char> joined(group.size(), 0);
    joined[0] = 1;
    std::vector<std::size_t> laid_ids;
    for (std::size_t step = 1; step < group.size(); ++step) {
        const std::size_t best_k = pick_nearest_unjoined(st, group, joined);
        if (best_k == group.size()) {
            nb.ok = false;
            break;
        }
        const SearchResult found = find_path(world, bridge_setup, st.job.net, st.job.terminals[group[best_k]].items, tree);
        opened += found.opened;
        if (!found.path || found.path->length > 2 * constants::breakout_reach.value) {
            nb.ok = false;
            break;
        }
        std::vector<std::size_t> step_ids;
        if (!commit_bridge_path(world, board, bridge_setup, dam, *found.path, step_ids)) {
            nb.ok = false;
            break;
        }
        laid_ids.insert(laid_ids.end(), step_ids.begin(), step_ids.end());
        tree.insert(tree.end(), step_ids.begin(), step_ids.end());
        tree.insert(tree.end(), st.job.terminals[group[best_k]].items.begin(), st.job.terminals[group[best_k]].items.end());
        nb.length += found.path->length;
        nb.vias += found.path->vias;
        joined[best_k] = 1;
    }
    if (nb.ok && !laid_ids.empty() && !load_of(world, laid_ids).sound) nb.ok = false;
    if (nb.ok) {
        for (const std::size_t id : laid_ids) nb.copper.push_back(world.item(id));
    } else {
        world.rollback(net_mark);
        nb.copper.clear();
    }
    return nb;
}

void run_bridge_search_fallback(World& world, const BridgePlanContext& ctx, const SearchSetup& bridge_setup,
                                std::size_t& opened, std::vector<BridgeCandidate>& candidates) {
    const auto run_order = [&](bool swap, bool with_keepout) -> std::optional<BridgeCandidate> {
        const std::size_t order_mark = world.mark();
        if (with_keepout && ctx.has_corridor)
            world.add(Item{ItemKind::keepout, no_net, 0, ctx.board.rules.layers.size() - 1, ctx.corridor_shape, 0, {}, 0});
        NetBridge f, s;
        if (!swap) {
            f = route_bridge_group(world, bridge_setup, ctx.dam, ctx.one, ctx.g1, opened);
            if (f.ok) s = route_bridge_group(world, bridge_setup, ctx.dam, ctx.two, ctx.g2, opened);
        } else {
            s = route_bridge_group(world, bridge_setup, ctx.dam, ctx.two, ctx.g2, opened);
            if (s.ok) f = route_bridge_group(world, bridge_setup, ctx.dam, ctx.one, ctx.g1, opened);
        }
        world.rollback(order_mark);
        if (!f.ok || !s.ok) return std::nullopt;
        return BridgeCandidate{std::move(f), std::move(s), ctx.chosen_exit.rep1, ctx.chosen_exit.rep2, ctx.chosen_exit.tip1,
                               ctx.chosen_exit.tip2, bridge_corridor_clear(ctx, f, s), ctx.chosen_exit.chi_match, false};
    };
    bool got_guarded = false;
    if (ctx.has_corridor) {
        if (auto c = run_order(false, true)) {
            candidates.push_back(std::move(*c));
            got_guarded = true;
        }
        if (ctx.g1.size() >= 2 && ctx.g2.size() >= 2) {
            if (auto c = run_order(true, true)) {
                candidates.push_back(std::move(*c));
                got_guarded = true;
            }
        }
    }
    if (!got_guarded) {
        if (auto c = run_order(false, false)) candidates.push_back(std::move(*c));
        if (ctx.g1.size() >= 2 && ctx.g2.size() >= 2) {
            if (auto c = run_order(true, false)) candidates.push_back(std::move(*c));
        }
    }
}

const BridgeCandidate* select_best_bridge(const std::vector<BridgeCandidate>& candidates) {
    const auto rank_key = [](const BridgeCandidate& c) {
        const std::size_t total_vias = c.first.vias + c.second.vias;
        return std::make_tuple(total_vias == 0 ? 1 : 0, c.corridor_clear ? 1 : 0, c.chirality_match ? 1 : 0, !c.used_yield ? 1 : 0,
                               -static_cast<long long>(total_vias), -std::abs(c.first.length - c.second.length), -(c.first.length + c.second.length));
    };
    const BridgeCandidate* pick = nullptr;
    for (const BridgeCandidate& c : candidates)
        if (!pick || rank_key(c) > rank_key(*pick)) pick = &c;
    return pick;
}

bool commit_bridge_pick(World& world, std::vector<State>& states, const BridgeCandidate& pick,
                        const std::vector<BridgeYield>& bridge_yields, Keeper& keeper,
                        std::set<std::size_t>& lifted_stub_ids, std::vector<BridgeYield>& committed_yields,
                        std::vector<std::size_t>& one_ids, std::vector<std::size_t>& two_ids) {
    if (pick.used_yield) {
        committed_yields = bridge_yields;
        for (const BridgeYield& by : committed_yields) {
            for (const std::size_t sid : by.prev_stub) {
                lifted_stub_ids.insert(sid);
                if (world.present(sid)) world.remove(sid);
            }
            states[by.state_idx].stubs[by.term_idx].clear();
            keeper.invalidate(by.state_idx, by.term_idx);
        }
    }
    const std::vector<std::size_t> laid = keeper.lay(world, [&]() -> std::vector<std::size_t> {
        one_ids.clear();
        two_ids.clear();
        const std::size_t commit_mark = world.mark();
        for (const Item& item : pick.first.copper) {
            if (world.conflict(item) || (item.kind == ItemKind::via && !world.pours_admit(item))) {
                world.rollback(commit_mark);
                one_ids.clear();
                return {};
            }
            one_ids.push_back(world.add(item));
        }
        for (const Item& item : pick.second.copper) {
            if (world.conflict(item) || (item.kind == ItemKind::via && !world.pours_admit(item))) {
                world.rollback(commit_mark);
                one_ids.clear();
                two_ids.clear();
                return {};
            }
            two_ids.push_back(world.add(item));
        }
        std::vector<std::size_t> all = one_ids;
        all.insert(all.end(), two_ids.begin(), two_ids.end());
        return all;
    });
    return !laid.empty();
}

void record_committed_bridge(const BridgePlanContext& ctx, State& one, State& two, const BridgeCandidate& pick,
                             const std::vector<std::size_t>& one_ids, const std::vector<std::size_t>& two_ids,
                             PairBridge& bridge_out) {
    if (ctx.g1.size() >= 2 && !one_ids.empty()) {
        const std::size_t rep1 = pick.rep1;
        one.paths.push_back({one_ids, pick.first.length, pick.first.vias, true});
        one.items.insert(one.items.end(), one_ids.begin(), one_ids.end());
        bridge_out.first_groups[rep1] = ctx.g1;
        bridge_out.first_copper[rep1] = one_ids;
        bridge_out.first_exit_tip[rep1] = pick.tip1;
        bridge_out.first_links += ctx.g1.size() - 1;
        bridge_out.first_length += pick.first.length;
        bridge_out.first_vias += pick.first.vias;
    }
    if (ctx.g2.size() >= 2 && !two_ids.empty()) {
        const std::size_t rep2 = pick.rep2;
        two.paths.push_back({two_ids, pick.second.length, pick.second.vias, true});
        two.items.insert(two.items.end(), two_ids.begin(), two_ids.end());
        bridge_out.second_groups[rep2] = ctx.g2;
        bridge_out.second_copper[rep2] = two_ids;
        bridge_out.second_exit_tip[rep2] = pick.tip2;
        bridge_out.second_links += ctx.g2.size() - 1;
        bridge_out.second_length += pick.second.length;
        bridge_out.second_vias += pick.second.vias;
    }
    if (!ctx.g1_all.empty() && !ctx.g2_all.empty() &&
        ((ctx.g1.size() >= 2 && !one_ids.empty()) || (ctx.g2.size() >= 2 && !two_ids.empty()))) {
        auto& alts = bridge_out.alt_tips[{pick.rep1, pick.rep2}];
        for (const ExitChoice& ec : ctx.exit_choices) {
            if (!ec.has_shared || !ec.unobstructed || !ec.adjacent) continue;
            const std::pair<Point, Point> pair_tip{ec.tip1, ec.tip2};
            if (std::find(alts.begin(), alts.end(), pair_tip) == alts.end()) alts.push_back(pair_tip);
        }
    }
}

void rollback_part_bridge(World& world, std::vector<State>& states, std::size_t one_idx, std::size_t two_idx,
                          std::size_t part_mark, const std::vector<BridgeYield>& committed_yields,
                          const std::vector<std::pair<std::size_t, std::vector<std::size_t>>>& saved_one_stubs,
                          const std::vector<std::pair<std::size_t, std::vector<std::size_t>>>& saved_two_stubs,
                          Keeper& keeper) {
    world.rollback(part_mark);
    for (const BridgeYield& by : committed_yields) {
        states[by.state_idx].stubs[by.term_idx] = by.prev_stub;
        keeper.invalidate(by.state_idx, by.term_idx);
    }
    for (const auto& [t, prev] : saved_one_stubs) {
        states[one_idx].stubs[t] = prev;
        keeper.invalidate(one_idx, t);
    }
    for (const auto& [t, prev] : saved_two_stubs) {
        states[two_idx].stubs[t] = prev;
        keeper.invalidate(two_idx, t);
    }
}

void bridge_for_part(World& world, std::vector<State>& states, std::size_t one_idx, std::size_t two_idx,
                     const std::string& part, const std::vector<std::size_t>& g1, const std::vector<std::size_t>& g2,
                     const std::vector<std::size_t>& g1_all, const std::vector<std::size_t>& g2_all,
                     const std::set<int>& paired_nets, SearchSetup& search, Keeper& keeper,
                     std::size_t& opened, PairBridge& bridge_out) {
    State& one = states[one_idx];
    State& two = states[two_idx];
    const std::optional<BridgePlanContext> ctx = build_bridge_plan_context(world, one, two, part, g1, g2, g1_all, g2_all);
    if (!ctx) return;
    const std::size_t part_mark = world.mark();
    std::vector<std::pair<std::size_t, std::vector<std::size_t>>> saved_one_stubs, saved_two_stubs;
    std::set<std::size_t> lifted_stub_ids;
    lift_group_stubs(world, one_idx, one, g1, keeper, saved_one_stubs, lifted_stub_ids);
    lift_group_stubs(world, two_idx, two, g2, keeper, saved_two_stubs, lifted_stub_ids);
    SearchSetup bridge_setup = search;
    bridge_setup.guide = nullptr;
    bridge_setup.lanes.erase(std::remove_if(bridge_setup.lanes.begin(), bridge_setup.lanes.end(), [&](const Lane& lane) {
        return lane.net == one.job.net || lane.net == two.job.net || lifted_stub_ids.count(lane.stub) != 0;
    }), bridge_setup.lanes.end());
    std::vector<BridgeCandidate> candidates;
    run_analytic_planar_bridges(world, search, *ctx, false, candidates);
    const auto is_ideal_planar = [](const BridgeCandidate& c) {
        return c.first.vias + c.second.vias == 0 && c.corridor_clear && c.chirality_match;
    };
    const auto is_zero_via = [](const BridgeCandidate& c) { return c.first.vias + c.second.vias == 0; };
    bool have_ideal_planar = std::any_of(candidates.begin(), candidates.end(), is_ideal_planar);
    bool have_zero_via = std::any_of(candidates.begin(), candidates.end(), is_zero_via);
    std::vector<BridgeYield> bridge_yields;
    if (!have_ideal_planar) {
        bridge_yields = collect_bridge_yields(world, states, *ctx, paired_nets);
        if (!bridge_yields.empty()) {
            const std::size_t yield_mark = world.mark();
            for (const BridgeYield& by : bridge_yields)
                for (const std::size_t sid : by.prev_stub)
                    if (world.present(sid)) world.remove(sid);
            run_analytic_planar_bridges(world, search, *ctx, true, candidates);
            world.rollback(yield_mark);
            have_ideal_planar = std::any_of(candidates.begin(), candidates.end(), is_ideal_planar);
            have_zero_via = std::any_of(candidates.begin(), candidates.end(), is_zero_via);
        }
    }
    if (!have_ideal_planar && !have_zero_via)
        run_bridge_search_fallback(world, *ctx, bridge_setup, opened, candidates);
    const BridgeCandidate* pick = select_best_bridge(candidates);
    std::vector<std::size_t> one_ids, two_ids;
    std::vector<BridgeYield> committed_yields;
    if (!pick || !commit_bridge_pick(world, states, *pick, bridge_yields, keeper, lifted_stub_ids, committed_yields, one_ids, two_ids)) {
        rollback_part_bridge(world, states, one_idx, two_idx, part_mark, committed_yields, saved_one_stubs, saved_two_stubs, keeper);
        return;
    }
    search.lanes.erase(std::remove_if(search.lanes.begin(), search.lanes.end(),
                                      [&](const Lane& lane) { return lifted_stub_ids.count(lane.stub) != 0; }),
                       search.lanes.end());
    record_committed_bridge(*ctx, one, two, *pick, one_ids, two_ids, bridge_out);
}

}

std::vector<PairBridge> bridge_redundant_pair_pads(World& world, std::vector<State>& states,
                                                   const std::vector<std::pair<std::size_t, std::size_t>>& couples,
                                                   const std::vector<char>& settled, SearchSetup& search,
                                                   Keeper& keeper, std::size_t& opened) {
    const Board& board = world.board();
    std::vector<PairBridge> out(couples.size());
    std::set<int> paired_nets;
    for (const auto& [first_idx, second_idx] : couples) {
        paired_nets.insert(states[first_idx].job.net);
        paired_nets.insert(states[second_idx].job.net);
    }
    for (const auto& [first_net, second_net] : board.pairs) {
        paired_nets.insert(first_net);
        paired_nets.insert(second_net);
    }
    for (std::size_t couple = 0; couple < couples.size(); ++couple) {
        if (settled[couple]) continue;
        const std::size_t one_idx = couples[couple].first, two_idx = couples[couple].second;
        std::map<std::string, std::vector<std::size_t>> one_parts = bridge_parts_of(board, states[one_idx].job);
        std::map<std::string, std::vector<std::size_t>> two_parts = bridge_parts_of(board, states[two_idx].job);
        std::set<std::string> candidate_parts;
        for (const auto& [p, g] : one_parts)
            if (bridge_within_reach(states[one_idx].job, g)) candidate_parts.insert(p);
        for (const auto& [p, g] : two_parts)
            if (bridge_within_reach(states[two_idx].job, g)) candidate_parts.insert(p);
        for (const std::string& part : candidate_parts) {
            const std::vector<std::size_t> g1 = (one_parts.count(part) != 0 && bridge_within_reach(states[one_idx].job, one_parts[part])) ? one_parts[part] : std::vector<std::size_t>{};
            const std::vector<std::size_t> g2 = (two_parts.count(part) != 0 && bridge_within_reach(states[two_idx].job, two_parts[part])) ? two_parts[part] : std::vector<std::size_t>{};
            if (g1.size() < 2 && g2.size() < 2) continue;
            const std::vector<std::size_t> g1_all = !g1.empty() ? g1 : (one_parts.count(part) != 0 ? one_parts[part] : std::vector<std::size_t>{});
            const std::vector<std::size_t> g2_all = !g2.empty() ? g2 : (two_parts.count(part) != 0 ? two_parts[part] : std::vector<std::size_t>{});
            bridge_for_part(world, states, one_idx, two_idx, part, g1, g2, g1_all, g2_all, paired_nets, search, keeper, opened, out[couple]);
        }
    }
    return out;
}

}
