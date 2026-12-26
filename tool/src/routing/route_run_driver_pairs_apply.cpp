#include "route_run_driver_internal.hpp"

#include <algorithm>
#include <array>
#include <iomanip>
#include <map>
#include <set>
#include <sstream>
#include <unordered_map>

namespace schgen::route::run_detail {
namespace {

constexpr NamedConstant pair_span_solo_fail_cap{"pair_span_solo_fail_cap", 2, "failures", "policy",
    "repeated failures of the same differential pair span across rounds before capping later attempts to speculative budget and skipping yield retries"};
[[maybe_unused]] constexpr std::array route_run_driver_pairs_apply_registry{pair_span_solo_fail_cap};

}

struct BestPairSnapshot {
    std::vector<std::size_t> removed_pre;
    std::vector<std::pair<std::size_t, Item>> added_live;
    std::vector<CoupleMade> made;
    std::vector<State> states;
    std::vector<Lane> lanes;
    std::size_t round = 0;
};

static std::size_t coupled_in(const std::vector<CoupleMade>& made) {
    std::size_t total = 0;
    for (const CoupleMade& entry : made) total += entry.coupled_spans;
    return total;
}

static std::vector<CoupleMade> lay_pairs_round(DriverContext& ctx, const std::vector<PairBridge>& bridges,
                                               const std::vector<std::vector<PairSpan>>& couple_spans,
                                               const std::optional<GlobalPlan>& pair_global, std::size_t spec_budget,
                                               const std::vector<std::size_t>& order, bool first_round,
                                               std::size_t promoted_prefix, std::vector<char>& solo_failed,
                                               std::set<std::pair<std::size_t, std::size_t>>& solo_span_failed,
                                               std::map<std::pair<std::size_t, std::size_t>, std::size_t>& span_fail_count) {
    const std::size_t fail_cap = static_cast<std::size_t>(pair_span_solo_fail_cap.value);
    std::vector<CoupleMade> made(ctx.couples.size());
    std::size_t prior_coupled = 0;
    for (std::size_t order_index = 0; order_index < order.size(); ++order_index) {
        const std::size_t couple = order[order_index];
        made[couple] = lay_single_couple_spans(ctx, bridges, couple_spans, pair_global, spec_budget,
                                               couple, order_index, first_round, solo_failed, solo_span_failed);
        const CoupleMade& entry = made[couple];
        const bool in_promoted = !first_round && order_index < promoted_prefix;
        bool all_spans_solo_failed = !entry.spans.empty();
        for (std::size_t slot = 0; slot < entry.spans.size(); ++slot) {
            if (entry.spans[slot].coupled) {
                all_spans_solo_failed = false;
                continue;
            }
            const std::size_t fails = ++span_fail_count[{couple, slot}];
            if (in_promoted || fails >= fail_cap) solo_span_failed.insert({couple, slot});
            if (solo_span_failed.count({couple, slot}) == 0) all_spans_solo_failed = false;
        }
        if (!entry.spans.empty() && entry.coupled_spans == 0 && ((in_promoted && prior_coupled == 0) || all_spans_solo_failed))
            solo_failed[couple] = 1;
        prior_coupled += entry.coupled_spans;
    }
    return made;
}

static BestPairSnapshot capture_pair_snapshot(const DriverContext& ctx, std::size_t before_items,
                                              const std::vector<char>& pre_present, std::size_t round_idx,
                                              const std::vector<CoupleMade>& cur_made) {
    BestPairSnapshot snap;
    for (std::size_t id = 0; id < before_items; ++id)
        if (pre_present[id] != 0 && !ctx.world.present(id)) snap.removed_pre.push_back(id);
    for (std::size_t id = before_items; id < ctx.world.size(); ++id)
        if (ctx.world.present(id)) snap.added_live.emplace_back(id, ctx.world.item(id));
    snap.made = cur_made;
    snap.states = ctx.states;
    snap.lanes = ctx.setup.search.lanes;
    snap.round = round_idx;
    return snap;
}

static void invalidate_changed_pair_states(DriverContext& ctx, const std::vector<State>& saved_pair_states) {
    for (std::size_t s = 0; s < ctx.states.size(); ++s) {
        const bool changed = ctx.states[s].stubs != saved_pair_states[s].stubs ||
                             ctx.states[s].drops != saved_pair_states[s].drops ||
                             ctx.states[s].done != saved_pair_states[s].done;
        if (changed) {
            for (std::size_t t = 0; t < ctx.states[s].job.terminals.size(); ++t) ctx.keeper_holder->invalidate(s, t);
        }
    }
}

static void restore_best_pair_snapshot(DriverContext& ctx, BestPairSnapshot& snap, std::vector<CoupleMade>& made,
                                       const std::vector<State>& saved_pair_states) {
    for (const std::size_t id : snap.removed_pre)
        if (ctx.world.present(id)) ctx.world.remove(id);
    std::unordered_map<std::size_t, std::size_t> id_map;
    id_map.reserve(snap.added_live.size());
    for (const auto& [old_id, item] : snap.added_live) id_map[old_id] = ctx.world.add(item);
    auto remap_id = [&](std::size_t& id) {
        if (const auto it = id_map.find(id); it != id_map.end()) id = it->second;
    };
    auto remap_vec = [&](std::vector<std::size_t>& vec) {
        for (std::size_t& id : vec) remap_id(id);
    };
    for (CoupleMade& cm : snap.made) {
        for (PairResult& pr : cm.spans) {
            remap_vec(pr.first_items);
            remap_vec(pr.second_items);
            remap_vec(pr.first_trunk);
            remap_vec(pr.second_trunk);
            for (auto& r : pr.runs) {
                remap_id(r[0]);
                remap_id(r[1]);
            }
        }
    }
    made = std::move(snap.made);
    ctx.states = std::move(snap.states);
    ctx.setup.search.lanes = std::move(snap.lanes);
    invalidate_changed_pair_states(ctx, saved_pair_states);
}

static void remove_pair_result_items(World& world, const PairResult& laid) {
    for (const std::size_t id : laid.first_items)
        if (world.present(id)) world.remove(id);
    for (const std::size_t id : laid.second_items)
        if (world.present(id)) world.remove(id);
}

static bool pair_terminals_connected(const World& world, const State& state) {
    const std::vector<std::size_t> reach = copper_from(world, state.job.net, state.job.terminals.front().items);
    return std::all_of(state.job.terminals.begin(), state.job.terminals.end(), [&](const Terminal& terminal) {
        return std::any_of(terminal.items.begin(), terminal.items.end(), [&](std::size_t id) {
            return std::binary_search(reach.begin(), reach.end(), id);
        });
    });
}

static void uncouple_orphan_bridge_copper(State& state, const std::map<std::size_t, std::vector<std::size_t>>& copper,
                                          const std::set<std::size_t>& coupled_terms) {
    for (const auto& [rep, copper_ids] : copper) {
        if (coupled_terms.count(rep) != 0) continue;
        const std::set<std::size_t> cset(copper_ids.begin(), copper_ids.end());
        for (State::Laid& lp : state.paths) {
            if (lp.coupled && lp.trunk_items.empty() &&
                std::any_of(lp.items.begin(), lp.items.end(), [&](std::size_t id) { return cset.count(id) != 0; }))
                lp.coupled = false;
        }
    }
}

struct CoupleAccum {
    double total_first = 0, total_second = 0, total_coupled = 0, total_loose = 0, total_before = 0;
    std::size_t total_vias = 0, total_bumps = 0;
    std::string missed;
};

static void dedup_coincident_vias(World& world, std::vector<std::size_t>& ids) {
    std::vector<std::size_t> kept;
    kept.reserve(ids.size());
    for (const std::size_t id : ids) {
        if (!world.present(id)) continue;
        const Item& item = world.item(id);
        if (item.kind != ItemKind::via) {
            kept.push_back(id);
            continue;
        }
        bool covered = false;
        world.each_meeting(item, [&](std::size_t other_id) {
            if (covered || other_id == id || !world.present(other_id)) return;
            const Item& other = world.item(other_id);
            if (other.kind != ItemKind::via || other.net != item.net) return;
            if (other.shape.core[0] != item.shape.core[0]) return;
            if (other.first > item.first || other.last < item.last) return;
            if (other.drill < item.drill || other.shape.radius < item.shape.radius) return;
            const bool strictly_better = other.first < item.first || other.last > item.last ||
                                         other.drill > item.drill || other.shape.radius > item.shape.radius;
            if (strictly_better || other_id < id) covered = true;
        });
        if (covered) {
            world.remove(id);
        } else {
            kept.push_back(id);
        }
    }
    ids = std::move(kept);
}

static CoupleAccum record_coupled_spans_for_couple(DriverContext& ctx, std::size_t one_idx, State& one, State& two,
                                                   const CoupleMade& entry) {
    CoupleAccum acc;
    for (const PairResult& raw_laid : entry.spans) {
        if (!raw_laid.coupled) {
            remove_pair_result_items(ctx.world, raw_laid);
            acc.missed += (acc.missed.empty() ? "" : "; ") + raw_laid.why;
            continue;
        }
        PairResult laid = raw_laid;
        dedup_coincident_vias(ctx.world, laid.first_items);
        dedup_coincident_vias(ctx.world, laid.second_items);
        ctx.report.coupled_length += laid.coupled_length;
        ctx.report.breakout_length += laid.loose_length;
        acc.total_coupled += laid.coupled_length;
        acc.total_loose += laid.loose_length;
        acc.total_first += laid.first_length;
        acc.total_second += laid.second_length;
        acc.total_before += laid.skew_before;
        acc.total_vias += laid.vias;
        acc.total_bumps += laid.bumps;
        one.paths.push_back({laid.first_items, laid.first_length, laid.vias, true, laid.first_trunk});
        one.items.insert(one.items.end(), laid.first_items.begin(), laid.first_items.end());
        two.paths.push_back({laid.second_items, laid.second_length, laid.vias, true, laid.second_trunk});
        two.items.insert(two.items.end(), laid.second_items.begin(), laid.second_items.end());
        stitch_returns(ctx.world, laid, net_name(ctx, one_idx), ctx.report, *ctx.keeper_holder, &ctx.pair_returns);
    }
    return acc;
}

static void emit_couple_skew_row(DriverContext& ctx, std::size_t one_idx, std::size_t two_idx, const State& one,
                                 const State& two, const CoupleAccum& acc, bool complete) {
    std::ostringstream row;
    row << std::fixed << std::setprecision(2) << net_name(ctx, one_idx) << " " << acc.total_first / layout::constants::nano_scale.value << " mm, "
        << net_name(ctx, two_idx) << " " << acc.total_second / layout::constants::nano_scale.value << " mm, apart by "
        << std::abs(acc.total_first - acc.total_second) / layout::constants::nano_scale.value << " mm";
    const Nm most = ctx.board.skew_of(one.job.net, two.job.net);
    if (acc.total_bumps > 0)
        row << " after " << acc.total_bumps << " bumps on the shorter track (was " << acc.total_before / layout::constants::nano_scale.value << " mm)";
    if (complete && most > 0 && std::abs(acc.total_first - acc.total_second) > static_cast<double>(most)) {
        row << "; OVER the " << layout::to_mm(most) << " mm it is allowed, no room for more bumps";
        ++ctx.report.unmatched_pairs;
    }
    ctx.report.pair_skews.emplace_back(std::abs(acc.total_first - acc.total_second), row.str());
}

static void finalize_single_couple(DriverContext& ctx, std::size_t couple, const PairBridge& bridge,
                                   const std::vector<PairSpan>& spans, const CoupleMade& entry) {
    const std::size_t one_idx = ctx.couples[couple].first, two_idx = ctx.couples[couple].second;
    State& one = ctx.states[one_idx];
    State& two = ctx.states[two_idx];
    if (entry.coupled_spans == 0) {
        for (const PairResult& laid : entry.spans) remove_pair_result_items(ctx.world, laid);
        for (State::Laid& laid : one.paths) laid.coupled = false;
        for (State::Laid& laid : two.paths) laid.coupled = false;
        std::vector<char> fallback_filter(ctx.states.size(), 0);
        fallback_filter[one_idx] = 1;
        fallback_filter[two_idx] = 1;
        prune_dangling(ctx.world, ctx.states, &fallback_filter, nullptr);
        const std::string why = entry.spans.empty() ? std::string("no matched terminals to pair") : entry.spans.front().why;
        ctx.report.loose_pairs.push_back(net_name(ctx, one_idx) + ": " + why);
        return;
    }
    const CoupleAccum acc = record_coupled_spans_for_couple(ctx, one_idx, one, two, entry);
    bool complete = entry.all_coupled &&
                    spans.size() + bridge.first_links + 1 == one.job.terminals.size() &&
                    spans.size() + bridge.second_links + 1 == two.job.terminals.size();
    if (complete && (!pair_terminals_connected(ctx.world, one) || !pair_terminals_connected(ctx.world, two)))
        complete = false;
    emit_couple_skew_row(ctx, one_idx, two_idx, one, two, acc, complete);
    if (complete) {
        ++ctx.report.coupled_pairs;
        ctx.report.coupled_nets.push_back(one.job.net);
        ctx.report.coupled_nets.push_back(two.job.net);
        for (State* state : {&one, &two}) {
            const bool is_one = state == &one;
            state->coupled = true;
            state->outcome.net = state->job.net;
            state->outcome.links = state->job.terminals.size() - 1;
            state->outcome.joined = state->outcome.links;
            state->outcome.length = acc.total_coupled + acc.total_loose / 2 + (is_one ? bridge.first_length : bridge.second_length);
            state->outcome.vias = acc.total_vias + (is_one ? bridge.first_vias : bridge.second_vias);
        }
        return;
    }
    std::set<std::size_t> coupled_terms_one, coupled_terms_two;
    for (std::size_t slot = 0; slot < entry.spans.size() && slot < spans.size(); ++slot) {
        if (!entry.spans[slot].coupled) continue;
        coupled_terms_one.insert(spans[slot].near_first);
        coupled_terms_one.insert(spans[slot].far_first);
        coupled_terms_two.insert(spans[slot].near_second);
        coupled_terms_two.insert(spans[slot].far_second);
    }
    uncouple_orphan_bridge_copper(one, bridge.first_copper, coupled_terms_one);
    uncouple_orphan_bridge_copper(two, bridge.second_copper, coupled_terms_two);
    std::vector<char> partial_filter(ctx.states.size(), 0);
    partial_filter[one_idx] = 1;
    partial_filter[two_idx] = 1;
    prune_dangling(ctx.world, ctx.states, &partial_filter, nullptr);
    ctx.report.loose_pairs.push_back(net_name(ctx, one_idx) + ": " + std::to_string(entry.coupled_spans) + " of " +
                                     std::to_string(entry.spans.size()) + " spans coupled" + (acc.missed.empty() ? "" : "; " + acc.missed));
}

static void plan_full_global(DriverContext& ctx) {
    if (ctx.setup.drops_alone) return;
    std::vector<GlobalNet> planned;
    for (const State& state : ctx.states) {
        if (state.coupled || (state.resumed && whole_state(ctx.world, state))) continue;
        const Net& net_info = ctx.board.nets[static_cast<std::size_t>(state.job.net)];
        const NetClass& nc = ctx.board.rules.classes[net_info.net_class];
        double peak_amps = 0;
        for (const double a : state.amps) peak_amps = std::max(peak_amps, a);
        const Nm outer_w = peak_amps > 0 ? width_for(peak_amps, ctx.board.rules.layers.front().copper, false) : 0;
        const std::size_t need_vias = peak_amps > 0 ? vias_for(peak_amps, ctx.board.rules.vias[nc.via].drill) : 1;
        GlobalNet entry{state.job.net, state.job.plane, {}, std::max(nc.track, outer_w), nc.clearance, need_vias, net_info.bound};
        for (std::size_t terminal = 0; terminal < state.job.terminals.size(); ++terminal) {
            const std::vector<std::size_t>& stub = state.stubs[terminal];
            GlobalPin pin{stub.empty() ? state.job.terminals[terminal].centre : centre_of(ctx.world.item(stub.back())), ctx.board.rules.layers.size(), 0};
            for (const std::vector<std::size_t>* ids : {&state.job.terminals[terminal].items, &stub})
                for (const std::size_t id : *ids) {
                    pin.first = std::min(pin.first, ctx.world.item(id).first);
                    pin.last = std::max(pin.last, ctx.world.item(id).last);
                }
            entry.pins.push_back(pin);
        }
        for (std::size_t terminal = 0; terminal < state.job.terminals.size(); ++terminal)
            for (const std::size_t tap : state.taps[terminal])
                planned.push_back({state.job.net, false, {entry.pins[terminal], {centre_of(ctx.world.item(tap)), ctx.world.item(tap).first, ctx.world.item(tap).last}},
                                   ctx.board.rules.least_track, nc.clearance, 1, false});
        planned.push_back(std::move(entry));
    }
    ctx.global_holder.emplace(plan_global(ctx.world, planned, ctx.setup.search.via * static_cast<Nm>(constants::global_via_ratio.value)));
    const GlobalPlan& global = *ctx.global_holder;
    ctx.report.global = global.report.text;
    ctx.report.global_overuse = global.report.overuse.empty() ? 0 : global.report.overuse[global.report.kept - 1];
    ctx.report.crowded_cells = global.report.crowded;
    ctx.setup.search.guide = &global.guide;
    record_part(ctx, "global plan");
    tell(ctx, "global plan in " + std::to_string(global.report.rounds) + " rounds, overuse left " +
              std::to_string(global.report.overuse.empty() ? 0.0 : global.report.overuse.back()));
}

static void rehome_resumed_copper(DriverContext& ctx) {
    if (!(ctx.setup.resume || ctx.setup.negotiable_rails) || !ctx.stated.checkpoint_in.empty()) return;
    std::map<std::size_t, std::string> sensing;
    for (const State& state : ctx.states)
        for (std::size_t index = 0; index < state.sensed.size(); ++index)
            for (const std::size_t id : state.sensed[index]) sensing[id] = ctx.world.item(state.job.terminals[index].items.front()).owner;
    std::set<std::size_t> paired_copper;
    for (const State& state : ctx.states)
        if (state.coupled) paired_copper.insert(state.items.begin(), state.items.end());
    std::vector<std::size_t> loose;
    for (const std::size_t id : ctx.resumed.kept)
        if (paired_copper.count(id) == 0) loose.push_back(id);
    const std::map<std::size_t, std::size_t> moved = rehome(ctx.world, loose, sensing);
    for (State& state : ctx.states) renumber(state, moved);
    ctx.report.resumed = moved.size() + paired_copper.size();
    for (const State& state : ctx.states) ctx.report.resumed_nets += state.items.empty() ? 0 : 1;
    ctx.report.lifted = ctx.resumed.lifted;
}

static RunReport build_pairs_only_report(DriverContext& ctx) {
    for (const Lane& lane : ctx.setup.search.lanes)
        if (std::find(ctx.report.coupled_nets.begin(), ctx.report.coupled_nets.end(), lane.net) == ctx.report.coupled_nets.end())
            ctx.report.lanes.push_back(lane);
    for (const State& state : ctx.states) {
        ctx.report.links += state.coupled ? state.outcome.links : 0;
        ctx.report.joined += state.coupled ? state.outcome.joined : 0;
        for (std::size_t terminal = 0; terminal < state.job.terminals.size(); ++terminal) {
            const bool drop_done = state.job.plane && terminal < state.done.size() && state.done[terminal] != 0;
            ctx.report.terminals.push_back({state.job.net, state.job.terminals[terminal].items.front(), drop_done,
                                            drop_done ? state.drops[terminal]
                                                      : (terminal < state.stubs.size() ? state.stubs[terminal] : std::vector<std::size_t>{})});
        }
    }
    return ctx.report;
}

std::optional<RunReport> finalize_pairs_and_rehome(DriverContext& ctx, const std::vector<PairBridge>& couple_bridges,
                                                   const std::vector<std::vector<PairSpan>>& couple_spans,
                                                   const std::vector<std::size_t>& best_order, std::vector<CoupleMade>& made) {
    for (const std::size_t couple : best_order)
        finalize_single_couple(ctx, couple, couple_bridges[couple], couple_spans[couple], made[couple]);
    record_part(ctx, "pairs");
    if (!ctx.setup.pairs_only) plan_full_global(ctx);
    tell(ctx, "pairs coupled " + std::to_string(ctx.report.coupled_pairs) + " of " + std::to_string(ctx.couples.size()) +
              ", lattice points " + std::to_string(ctx.report.opened));
    ctx.report.held = ctx.keeper_holder->held;
    ctx.report.kept_opened = ctx.keeper_holder->opened;
    ctx.report.held_pins = ctx.keeper_holder->notes;
    ctx.fixed = ctx.world.size();
    rehome_resumed_copper(ctx);
    if (ctx.setup.pairs_only) return build_pairs_only_report(ctx);
    init_active_lanes(ctx, ctx.setup.search.lanes);
    return std::nullopt;
}

static std::vector<CoupleMade> run_pair_rounds(DriverContext& ctx, const std::vector<PairBridge>& couple_bridges,
                                               const std::vector<std::vector<PairSpan>>& couple_spans,
                                               const std::optional<GlobalPlan>& pair_global, std::size_t spec_budget,
                                               std::vector<std::size_t>& best_order, std::size_t laying,
                                               std::vector<char>& solo_failed,
                                               std::set<std::pair<std::size_t, std::size_t>>& solo_span_failed) {
    const std::size_t before_pairs = ctx.world.mark(), before_items = ctx.world.size();
    std::vector<char> pre_present(before_items, 0);
    for (std::size_t id = 0; id < before_items; ++id) pre_present[id] = ctx.world.present(id) ? 1 : 0;
    const std::vector<State> saved_pair_states = ctx.states;
    const std::vector<Lane> saved_lanes = ctx.setup.search.lanes;
    auto restore_before_pairs = [&]() {
        ctx.world.rollback(before_pairs);
        invalidate_changed_pair_states(ctx, saved_pair_states);
        ctx.states = saved_pair_states;
        ctx.setup.search.lanes = saved_lanes;
    };
    std::map<std::pair<std::size_t, std::size_t>, std::size_t> span_fail_count;
    std::vector<std::size_t> order = best_order;
    tell(ctx, "pair_round 0 start (" + std::to_string(order.size()) + " pairs)");
    std::vector<CoupleMade> made = lay_pairs_round(ctx, couple_bridges, couple_spans, pair_global, spec_budget, order, true,
                                                   0, solo_failed, solo_span_failed, span_fail_count);
    std::size_t best = coupled_in(made), best_round = 0, last_round = 0;
    std::optional<BestPairSnapshot> best_snap;
    tell(ctx, "pair_round 0 done (" + std::to_string(best) + "/" + std::to_string(laying) + " spans)");
    std::vector<std::vector<std::size_t>> tried{order};
    for (std::size_t round = 1; round < static_cast<std::size_t>(constants::pair_rounds.value) && coupled_in(made) < laying; ++round) {
        const auto split_it = std::stable_partition(order.begin(), order.end(), [&](std::size_t couple) { return !made[couple].all_coupled; });
        const std::size_t promoted_prefix = static_cast<std::size_t>(std::distance(order.begin(), split_it));
        const std::set<std::size_t> prev_uncoupled(order.begin(), split_it);
        if (std::find(tried.begin(), tried.end(), order) != tried.end()) break;
        tried.push_back(order);
        if (!best_snap) best_snap = capture_pair_snapshot(ctx, before_items, pre_present, 0, made);
        restore_before_pairs();
        tell(ctx, "pair_round " + std::to_string(round) + " start");
        made = lay_pairs_round(ctx, couple_bridges, couple_spans, pair_global, spec_budget, order, false,
                               promoted_prefix, solo_failed, solo_span_failed, span_fail_count);
        last_round = round;
        ++ctx.report.pair_rounds;
        const std::size_t cur_coupled = coupled_in(made);
        tell(ctx, "pair_round " + std::to_string(round) + " done (" + std::to_string(cur_coupled) + "/" + std::to_string(laying) + " spans)");
        if (cur_coupled > best) {
            best = cur_coupled;
            best_order = order;
            best_round = round;
            if (best < laying) best_snap = capture_pair_snapshot(ctx, before_items, pre_present, round, made);
        } else {
            std::set<std::size_t> cur_uncoupled;
            for (const std::size_t couple : order)
                if (!made[couple].all_coupled) cur_uncoupled.insert(couple);
            if (cur_uncoupled == prev_uncoupled) break;
        }
    }
    if (last_round != best_round && best_snap) {
        restore_before_pairs();
        restore_best_pair_snapshot(ctx, *best_snap, made, saved_pair_states);
    }
    return made;
}

std::optional<RunReport> run_pairs_and_global_stage(DriverContext& ctx) {
    Keeper& keeper = *ctx.keeper_holder;
    ctx.report.guarded = guard_straddled(ctx.world, ctx.states, ctx.couples, ctx.setup.search, keeper);
    const std::vector<PairBridge> couple_bridges = bridge_redundant_pair_pads(ctx.world, ctx.states, ctx.couples, ctx.settled, ctx.setup.search, keeper, ctx.report.opened);
    std::vector<std::vector<PairSpan>> couple_spans(ctx.couples.size());
    for (std::size_t couple = 0; couple < ctx.couples.size(); ++couple)
        couple_spans[couple] = pair_spans(ctx.board, ctx.states[ctx.couples[couple].first].job, ctx.states[ctx.couples[couple].second].job, &couple_bridges[couple]);
    const std::optional<GlobalPlan> pair_global = build_pair_global(ctx, couple_bridges, couple_spans);
    std::vector<char> solo_failed(ctx.couples.size(), 0);
    std::set<std::pair<std::size_t, std::size_t>> solo_span_failed;
    const std::size_t spec_budget = std::max<std::size_t>(
        static_cast<std::size_t>(constants::budget_floor.value),
        static_cast<std::size_t>(constants::search_budget.value) / static_cast<std::size_t>(constants::pair_retry_budget_div.value));
    std::vector<std::size_t> best_order;
    std::size_t laying = 0;
    for (std::size_t couple = 0; couple < ctx.couples.size(); ++couple) {
        if (!ctx.settled[couple]) {
            best_order.push_back(couple);
            laying += couple_spans[couple].size();
        }
    }
    std::vector<CoupleMade> made = run_pair_rounds(ctx, couple_bridges, couple_spans, pair_global, spec_budget,
                                                   best_order, laying, solo_failed, solo_span_failed);
    return finalize_pairs_and_rehome(ctx, couple_bridges, couple_spans, best_order, made);
}

}
