#include "route_run_state_internal.hpp"

#include <algorithm>
#include <tuple>

namespace schgen::route::run_detail {

namespace {

inline constexpr NamedConstant low_power_signal_narrow_amps{"low_power_signal_narrow_amps", 0.20, "A", "policy",
    "maximum branch current below which non-bulk low-current power signal nets use the narrower power neck floor rather than full class trunk width"};
[[maybe_unused]] inline constexpr std::array route_run_signal_local_registry{low_power_signal_narrow_amps};

std::vector<std::size_t> held_copper(const SignalCtx& ctx, std::size_t index) {
    return copper_from(ctx.world, ctx.job.net, terminal_with_stubs(ctx.state, index));
}

void take_terminal_group(SignalCtx& ctx, const std::vector<std::size_t>& group) {
    for (std::size_t index = 0; index < ctx.job.terminals.size(); ++index) {
        if (ctx.joined[index] || !std::binary_search(group.begin(), group.end(), ctx.job.terminals[index].items.front())) {
            continue;
        }
        ctx.joined[index] = 1;
        ctx.reached.push_back(ctx.job.terminals[index].centre);
    }
}

std::size_t route_signal_senses(SignalCtx& ctx) {
    std::size_t taken = 0;
    ctx.root = ctx.job.terminals.size();
    std::vector<std::size_t> sense_order;
    for (std::size_t index = 0; index < ctx.job.terminals.size(); ++index) {
        if (ctx.state.taps.empty() || ctx.state.taps[index].empty()) {
            if (ctx.root == ctx.job.terminals.size() || ctx.carried[index] > ctx.carried[ctx.root]) ctx.root = index;
            continue;
        }
        ctx.joined[index] = 1;
        if (!ctx.state.sensed[index].empty()) {
            ++taken;
            continue;
        }
        sense_order.push_back(index);
    }
    if (!sense_order.empty() && !ctx.setup.defer_senses) {
        taken += run_sense_taps_with_retry(ctx.world, ctx.setup, ctx.state, ctx.fixed, ctx.opened, ctx.tally,
                                           sense_order, false);
    } else if (ctx.setup.defer_senses) {
        ctx.state.outcome.links -= std::min(ctx.state.outcome.links, sense_order.size());
    }
    ctx.state.outcome.joined = taken;
    ctx.state.outcome.length = ctx.state.sensed_length;
    ctx.state.outcome.vias = ctx.state.sensed_vias;
    return taken;
}

void init_signal_tree(SignalCtx& ctx, std::size_t taken, std::size_t plain) {
    if (ctx.root == ctx.job.terminals.size() || ctx.senses_only) return;
    ctx.tree = terminal_with_stubs(ctx.state, ctx.root);
    if (ctx.rejoining) {
        ctx.tree = held_copper(ctx, ctx.root);
        take_terminal_group(ctx, ctx.tree);
        std::size_t groups = 1;
        std::vector<char> counted = ctx.joined;
        for (std::size_t index = 0; index < ctx.job.terminals.size(); ++index) {
            if (counted[index]) continue;
            const std::vector<std::size_t> group = held_copper(ctx, index);
            for (std::size_t other = index; other < ctx.job.terminals.size(); ++other) {
                if (!counted[other] && std::binary_search(group.begin(), group.end(), ctx.job.terminals[other].items.front())) {
                    counted[other] = 1;
                }
            }
            ++groups;
        }
        ctx.state.outcome.joined = taken + plain - groups;
        for (const State::Laid& laid : ctx.state.paths) {
            ctx.state.outcome.length += laid.length;
            ctx.state.outcome.vias += laid.vias;
        }
    } else {
        ctx.reached.push_back(ctx.job.terminals[ctx.root].centre);
        ctx.joined[ctx.root] = 1;
    }
}

struct StubBankEntry {
    std::size_t term = 0;
    std::size_t layer = 0;
    Point tip{};
    Nm row_coord = 0;
    Nm radius = 0;
};

bool try_add_bank_bridge(SignalCtx& ctx, const StubBankEntry& a, const StubBankEntry& b) {
    if (a.tip == b.tip) return false;
    const double seg_len = length_of(a.tip, b.tip);
    if (seg_len > static_cast<double>(2 * ctx.setup.search.neck)) return false;
    const Nm rad = std::max(a.radius, b.radius);
    const Board& board = ctx.world.board();
    const Item seg{ItemKind::track, ctx.job.net, a.layer, a.layer, capsule(a.tip, b.tip, rad), 0, {}, 0};
    if (!within(seg.shape, board.outline, board.rules.edge_clearance) || !ctx.world.conflicts(seg).empty() ||
        track_crosses_split(board, seg)) {
        return false;
    }
    const std::size_t bmark = ctx.world.mark();
    const std::size_t seg_id = ctx.world.add(seg);
    if (!ctx.world.pour_holds(ctx.job.net) ||
        !load_of(ctx.world, {seg_id}, BranchCluster::growing, ctx.load_floor).sound) {
        ctx.world.rollback(bmark);
        return false;
    }
    const Nm seg_w = 2 * rad;
    ctx.state.items.push_back(seg_id);
    ctx.state.paths.push_back({{seg_id}, seg_len, 0});
    ++ctx.state.outcome.joined;
    ctx.state.outcome.length += seg_len;
    if (seg_w > 0) {
        ctx.state.outcome.least_width = ctx.state.outcome.least_width == 0
                                            ? seg_w
                                            : std::min(ctx.state.outcome.least_width, seg_w);
    }
    return true;
}

bool bridge_inline_stub_banks(SignalCtx& ctx) {
    if (ctx.senses_only || ctx.rejoining || ctx.whole <= 0.0) return false;
    using BankKey = std::tuple<std::string, std::size_t, bool, bool, Nm>;
    std::map<BankKey, std::vector<StubBankEntry>> bank_groups;
    for (std::size_t t = 0; t < ctx.job.terminals.size(); ++t) {
        if (ctx.joined[t] && t != ctx.root) continue;
        const StubAxisInfo info = analyze_straight_stub(ctx.world, ctx.job, ctx.state, t);
        if (!info.valid) continue;
        const std::string part_name = terminal_part(ctx.world, ctx.job, t);
        if (part_name.empty()) continue;
        bank_groups[{part_name, info.layer, info.horiz, info.positive, info.tip_axis_coord}]
            .push_back({t, info.layer, info.tip, info.row_coord, info.radius});
    }
    bool bridged_any = false;
    for (auto& [key, entries] : bank_groups) {
        if (entries.size() < 2) continue;
        std::sort(entries.begin(), entries.end(), [](const StubBankEntry& a, const StubBankEntry& b) {
            return a.row_coord != b.row_coord ? a.row_coord < b.row_coord : a.term < b.term;
        });
        for (std::size_t idx = 0; idx + 1 < entries.size(); ++idx) {
            if (try_add_bank_bridge(ctx, entries[idx], entries[idx + 1])) bridged_any = true;
        }
    }
    if (bridged_any && ctx.root != ctx.job.terminals.size()) {
        ctx.tree = held_copper(ctx, ctx.root);
        take_terminal_group(ctx, ctx.tree);
        ctx.connected = ctx.joined;
    }
    return bridged_any;
}

Nm term_pad_span(const SignalCtx& ctx, std::size_t term_idx) {
    Nm best = 0;
    for (const std::size_t id : ctx.job.terminals[term_idx].items) {
        const Box bound = ctx.world.item(id).shape.bound();
        best = std::max(best, std::min(bound.x1 - bound.x0, bound.y1 - bound.y0));
    }
    return best;
}

SearchSetup compute_pick_loaded_setup(const SignalCtx& ctx, std::size_t link, std::size_t pick,
                                      const std::vector<std::size_t>& pick_members,
                                      double tree_fed, double tree_drawn, double rem_unjoined,
                                      double rem_fed, double rem_drawn, double pick_fed, double pick_drawn,
                                      bool& small_single_tap) {
    const double pick_carried = std::max(pick_fed, pick_drawn);
    SearchSetup loaded = ctx.setup.search;
    const bool both_sides = ctx.fed > 0.0 && ctx.drawn > 0.0;
    const bool covers_pick = (pick_drawn > 0.0 && pick_fed == 0.0 && tree_fed >= pick_drawn && tree_drawn > 0.0) ||
                             (pick_fed > 0.0 && pick_drawn == 0.0 && tree_drawn >= pick_fed && tree_fed > 0.0);
    if (ctx.whole <= 0.0) {
        loaded.amps = 0.0;
    } else if (!both_sides || !ctx.balanced) {
        loaded.amps = ctx.whole;
    } else if (pick_carried == 0.0) {
        loaded.amps = 0.0;
    } else if (covers_pick && pick_carried < ctx.whole) {
        loaded.amps = std::min(ctx.whole, pick_carried);
    } else if (rem_fed > 0.0 && rem_drawn > 0.0) {
        loaded.amps = ctx.whole;
    } else {
        loaded.amps = ctx.balanced ? std::min(ctx.whole, rem_unjoined)
                                   : std::min(ctx.whole, std::max(pick_carried, rem_unjoined));
    }
    const double low_tap_a = low_current_tap_amps.value;
    small_single_tap = !ctx.expand_group && pick_members.size() == 1 &&
                       ctx.job.terminals[pick].items.size() == 1 && pick_carried < low_tap_a;
    if (ctx.net_entry.bulk && !(small_single_tap && loaded.amps < low_tap_a) &&
        (loaded.amps >= constants::power_redundant_via_amps.value ||
         (link == 0 && (pick_carried > 0.0 || ctx.whole <= 0.0)))) {
        loaded.min_track = std::max(loaded.min_track, static_cast<Nm>(constants::bulk_rail_min_track.value));
    }
    if (!ctx.net_entry.layers.empty() && ctx.net_entry.min_track > 0 && pick_carried > 0.0 &&
        (tree_fed > 0.0 || tree_drawn > 0.0)) {
        Nm tree_span = 0;
        for (std::size_t index = 0; index < ctx.job.terminals.size(); ++index) {
            if (ctx.connected[index] && ctx.carried[index] > 0.0) tree_span = std::max(tree_span, term_pad_span(ctx, index));
        }
        Nm pick_span = 0;
        for (const std::size_t member : pick_members) {
            if (ctx.carried[member] > 0.0) pick_span = std::max(pick_span, term_pad_span(ctx, member));
        }
        const Nm sw_cap = tree_span > 0 && pick_span > 0 ? std::min(tree_span, pick_span) : std::max(tree_span, pick_span);
        const Nm sw_target = sw_cap > 0 ? std::min(static_cast<Nm>(constants::sw_trunk_min_track.value), sw_cap)
                                        : static_cast<Nm>(constants::sw_trunk_min_track.value);
        loaded.min_track = std::max({loaded.min_track, ctx.net_entry.min_track, sw_target});
    }
    if (!ctx.net_entry.bulk && ctx.whole > 0.0 && ctx.whole < low_power_signal_narrow_amps.value &&
        loaded.amps < low_power_signal_narrow_amps.value &&
        ctx.net_entry.min_track <= static_cast<Nm>(constants::min_power_neck.value) &&
        loaded.min_track <= static_cast<Nm>(constants::min_power_neck.value)) {
        loaded.narrowest = true;
    }
    return loaded;
}

void run_signal_deferred_retries(SignalCtx& ctx, const std::vector<DeferredPick>& deferred_retries) {
    if (ctx.senses_only || !ctx.balanced || deferred_retries.empty()) return;
    const double low_tap_a = low_current_tap_amps.value;
    for (const DeferredPick& dp : deferred_retries) {
        if (ctx.connected[dp.pick] || ctx.reached.empty()) continue;
        bool sibling_connected = false;
        for (std::size_t idx = 0; idx < ctx.job.terminals.size(); ++idx) {
            if (ctx.connected[idx] && terminal_part(ctx.world, ctx.job, idx) == dp.part) {
                sibling_connected = true;
                break;
            }
        }
        if (!sibling_connected) continue;
        double retry_nearest = length_of(ctx.reached.front(), ctx.job.terminals[dp.pick].centre);
        for (const Point& from : ctx.reached) {
            retry_nearest = std::min(retry_nearest, length_of(from, ctx.job.terminals[dp.pick].centre));
        }
        SearchSetup retry_loaded = ctx.setup.search;
        retry_loaded.amps = dp.pick_carried;
        if (ctx.net_entry.bulk && !(dp.small_single_tap && retry_loaded.amps < low_tap_a) &&
            retry_loaded.amps >= constants::power_redundant_via_amps.value) {
            retry_loaded.min_track = std::max(retry_loaded.min_track, static_cast<Nm>(constants::bulk_rail_min_track.value));
        }
        if (!ctx.net_entry.layers.empty() && ctx.net_entry.min_track > 0 && dp.pick_carried > 0.0) {
            retry_loaded.min_track = std::max(retry_loaded.min_track, dp.loaded.min_track);
        }
        if (try_connect_signal_pick(ctx, dp.pick, dp.pick_members, dp.group, dp.ends, retry_loaded,
                                    retry_nearest, dp.pick_carried, dp.small_single_tap, false)) {
            if (ctx.state.outcome.joined >= ctx.state.outcome.links) ctx.state.outcome.failure.clear();
        }
    }
}

std::size_t select_next_signal_pick(const SignalCtx& ctx, double& nearest) {
    std::size_t pick = ctx.job.terminals.size();
    nearest = 0.0;
    for (std::size_t index = 0; index < ctx.job.terminals.size(); ++index) {
        if (ctx.joined[index] || ctx.reached.empty()) continue;
        double distance = length_of(ctx.reached.front(), ctx.job.terminals[index].centre);
        for (const Point& from : ctx.reached) distance = std::min(distance, length_of(from, ctx.job.terminals[index].centre));
        if (pick == ctx.job.terminals.size() || ctx.carried[index] > ctx.carried[pick] ||
            (ctx.carried[index] == ctx.carried[pick] && distance < nearest)) {
            pick = index;
            nearest = distance;
        }
    }
    return pick;
}

bool try_link_next_pick(SignalCtx& ctx, std::size_t link, std::size_t pick, double nearest,
                        std::vector<DeferredPick>& deferred_retries) {
    std::vector<std::size_t> group;
    std::vector<std::size_t> pick_members{pick};
    if (ctx.expand_group) {
        group = held_copper(ctx, pick);
        for (std::size_t index = 0; index < ctx.job.terminals.size(); ++index) {
            if (index != pick && !ctx.joined[index] &&
                std::binary_search(group.begin(), group.end(), ctx.job.terminals[index].items.front())) {
                pick_members.push_back(index);
            }
        }
    }
    double tree_fed = 0.0, tree_drawn = 0.0, rem_unjoined = 0.0, rem_fed = 0.0, rem_drawn = 0.0;
    for (std::size_t index = 0; index < ctx.job.terminals.size(); ++index) {
        if (ctx.connected[index]) {
            tree_fed += ctx.fed_of[index];
            tree_drawn += ctx.drawn_of[index];
        }
        if (!ctx.joined[index]) {
            rem_unjoined += ctx.carried[index];
            rem_fed += ctx.fed_of[index];
            rem_drawn += ctx.drawn_of[index];
        }
    }
    double pick_fed = 0.0, pick_drawn = 0.0;
    for (const std::size_t member : pick_members) {
        pick_fed += ctx.fed_of[member];
        pick_drawn += ctx.drawn_of[member];
        ctx.joined[member] = 1;
    }
    const double pick_carried = std::max(pick_fed, pick_drawn);
    bool small_single_tap = false;
    const SearchSetup loaded = compute_pick_loaded_setup(
        ctx, link, pick, pick_members, tree_fed, tree_drawn, rem_unjoined, rem_fed, rem_drawn,
        pick_fed, pick_drawn, small_single_tap);
    std::vector<std::size_t> ends = ctx.expand_group ? group : ctx.job.terminals[pick].items;
    if (!ctx.expand_group && !ctx.state.stubs[pick].empty()) {
        ends.insert(ends.end(), ctx.state.stubs[pick].begin(), ctx.state.stubs[pick].end());
    }
    if (try_connect_signal_pick(ctx, pick, pick_members, group, ends, loaded, nearest,
                                pick_carried, small_single_tap, true)) {
        return true;
    }
    if (ctx.setup.fail_fast_only && !ctx.setup.only.empty() && !ctx.setup.negotiate &&
        ctx.crossers.empty() && !ctx.state.outcome.spent) {
        deferred_retries.clear();
        return false;
    }
    const std::string ppart = terminal_part(ctx.world, ctx.job, pick);
    if (ctx.balanced && loaded.amps > pick_carried && pick_carried > 0.0 && !ppart.empty()) {
        deferred_retries.push_back({pick, std::move(pick_members), std::move(group), std::move(ends),
                                    loaded, pick_carried, small_single_tap, ppart});
    }
    return true;
}

void run_signal_link_loop(SignalCtx& ctx, std::size_t plain) {
    std::vector<DeferredPick> deferred_retries;
    for (std::size_t link = 0; !ctx.senses_only && link + 1 < plain; ++link) {
        double nearest = 0.0;
        const std::size_t pick = select_next_signal_pick(ctx, nearest);
        if (pick == ctx.job.terminals.size()) break;
        if (!try_link_next_pick(ctx, link, pick, nearest, deferred_retries)) break;
    }
    run_signal_deferred_retries(ctx, deferred_retries);
}

}

void route_signal_state(World& world, const RunSetup& setup, State& state, std::size_t fixed,
                        std::size_t& opened, std::map<int, double>& tally, std::vector<int>& crossers,
                        bool senses_only, ClearDeadCache* clear_dead, std::size_t lanes_epoch) {
    const Job& job = state.job;
    state.outcome.links = job.terminals.size() - 1;
    state.outcome.least_width = 0;
    if (state.sensed.size() != job.terminals.size()) state.sensed.assign(job.terminals.size(), {});
    std::vector<double> fed_of, drawn_of, carried;
    const NetBalance bal = balance_of(world.board(), job, &fed_of, &drawn_of, &carried);
    SignalCtx ctx{
        world, setup, state, job, fixed, opened, tally, crossers,
        world.board().nets[static_cast<std::size_t>(job.net)],
        bal.fed, bal.drawn, bal.whole, bal.balanced, bal.load_floor,
        std::move(fed_of), std::move(drawn_of), std::move(carried),
        std::vector<char>(job.terminals.size(), 0), {},
        job.terminals.size(), {}, {}, !state.paths.empty(), false, senses_only,
        clear_dead, lanes_epoch
    };
    const std::size_t taken = route_signal_senses(ctx);
    std::size_t plain = 0;
    for (std::size_t index = 0; index < job.terminals.size(); ++index) plain += ctx.joined[index] ? 0 : 1;
    init_signal_tree(ctx, taken, plain);
    ctx.connected = ctx.joined;
    const bool bridged_any = bridge_inline_stub_banks(ctx);
    ctx.expand_group = ctx.rejoining || bridged_any;
    run_signal_link_loop(ctx, plain);
}

}
