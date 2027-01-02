#include "route_run_driver_internal.hpp"

#include <algorithm>
#include <deque>
#include <string_view>

namespace schgen::route::run_detail {

constexpr NamedConstant relax_width_pass{"relax_width_pass", 0, "round", "policy",
    "zero-based PathFinder negotiation round at which firm_by_rule width-locking relaxes for non-resumed tracks so narrow open nets can negotiate past wider tracks before endgame"};
constexpr NamedConstant endgame_max_open_links{"endgame_max_open_links", 32, "links", "policy",
    "maximum remaining open connections eligible for per-net endgame rip-up passes so orders with a broken high-fanout net do not stall"};
constexpr NamedConstant rip_cap_escalate_min_opens{"rip_cap_escalate_min_opens", 20, "nets", "policy",
    "minimum open net count in a PathFinder negotiation round above which the per-exchange rip cap escalates progressively with round index"};
constexpr NamedConstant rip_cap_step{"rip_cap_step", 2, "nets", "policy",
    "per-round increment added to the base rip cap when open net count exceeds rip_cap_escalate_min_opens"};
constexpr NamedConstant rip_cap_max{"rip_cap_max", 6, "nets", "policy",
    "maximum per-exchange rip cap reached by progressive escalation during high-open-count PathFinder negotiation rounds"};
constexpr NamedConstant compact_detour_ratio{"compact_detour_ratio", 1.35, "ratio", "policy",
    "minimum routed-length to Manhattan-span ratio above which a complete signal net is eligible for inter-round compaction between PathFinder passes"};
constexpr NamedConstant compact_min_vias{"compact_min_vias", 3, "vias", "policy",
    "minimum via count at or above which a complete signal net is eligible for inter-round compaction between PathFinder passes"};
constexpr NamedConstant compact_net_budget{"compact_net_budget", 80000, "points", "policy",
    "upper search budget per bloated net during inter-round compaction so shortening passes stay fast"};
constexpr NamedConstant compact_via_weight_ratio{"compact_via_weight_ratio", 2.0, "ratio", "policy",
    "multiplier on base via length equivalence used by inter-round compaction to prioritize shedding redundant mid-board vias"};
constexpr NamedConstant high_open_requeue_min_nets{"high_open_requeue_min_nets", 40, "nets", "policy",
    "minimum open net count in a PathFinder round above which per-round requeues tighten so rounds complete faster and trigger inter-round compaction sooner"};
constexpr NamedConstant high_open_requeue_cap{"high_open_requeue_cap", 1, "requeues", "policy",
    "maximum per-net requeues within a single PathFinder round when open nets exceed high_open_requeue_min_nets"};
[[maybe_unused]] constexpr std::array route_run_driver_negotiate_passes_local_registry{
    relax_width_pass, endgame_max_open_links, rip_cap_escalate_min_opens, rip_cap_step, rip_cap_max,
    compact_detour_ratio, compact_min_vias, compact_net_budget, compact_via_weight_ratio,
    high_open_requeue_min_nets, high_open_requeue_cap};

void init_negotiation_talks(DriverContext& ctx, RunSetup& talks) {
    talks = ctx.setup;
    talks.negotiate = true;
    talks.search.guide = nullptr;
    if (!ctx.loaded_ckpt || !ctx.loaded_ckpt->has_congestion) {
        for (const State& st : ctx.states)
            if (st.planned_rail) ctx.tolls[static_cast<std::size_t>(st.job.net)] += constants::rail_negotiate_toll.value;
    }
    talks.search.tolls = &ctx.tolls;
    talks.search.history = &ctx.congestion;
}

void route_with_dam_fallback(DriverContext& ctx, const RunSetup& base, State& st) {
    route_with_lanes(ctx, base, st, false);
    if (open_state(st) && base.search.strict_dam) {
        RunSetup relaxed = base;
        relaxed.search.strict_dam = false;
        route_with_lanes(ctx, relaxed, st, false);
    }
}

void retry_open_nets_non_regressive(DriverContext& ctx, const RunSetup& talks) {
    for (State& st : ctx.states) {
        if (!open_state(st)) continue;
        const std::size_t mark = ctx.world.mark();
        const State plain = st;
        route_with_lanes(ctx, talks, st, false);
        if (st.outcome.joined < plain.outcome.joined) {
            ctx.world.rollback(mark);
            st = plain;
            ctx.lanes_dirty = true;
        }
    }
}

static bool moved_overlaps_since(const NegotiationState& neg, std::size_t since_clock, const Box& box) {
    return std::any_of(neg.moved_log.begin(), neg.moved_log.end(), [&](const Moved& entry) {
        return entry.when > since_clock && layout::overlaps(entry.box, box);
    });
}

static std::optional<Box> open_net_retry_box(const DriverContext& ctx, const State& st, Nm margin) {
    std::optional<Box> box;
    for (const Terminal& term : st.job.terminals) bound_items(ctx.world, term.items, box);
    bound_items(ctx.world, st.items, box);
    bound_items(ctx.world, st.wall_items, box);
    if (box) box = layout::grown(*box, margin);
    return box;
}

static void retry_open_nets_tracked(DriverContext& ctx, NegotiationState& neg, const RunSetup& talks,
                                    std::size_t since_clock, bool use_settled) {
    if (neg.clock == since_clock) return;
    for (std::size_t idx = 0; idx < ctx.states.size(); ++idx) {
        State& st = ctx.states[idx];
        if (!open_state(st)) continue;
        if (use_settled) {
            const auto settled = neg.settled_fail.find(idx);
            if (settled != neg.settled_fail.end() && !moved_overlaps_since(neg, settled->second.when, settled->second.box))
                continue;
        } else {
            const std::optional<Box> box = open_net_retry_box(ctx, st, talks.search.margin);
            if (box && !moved_overlaps_since(neg, since_clock, *box)) continue;
        }
        const std::size_t mark = ctx.world.mark();
        const State plain = st;
        route_with_lanes(ctx, talks, st, false);
        if (st.outcome.joined < plain.outcome.joined) {
            ctx.world.rollback(mark);
            st = plain;
            ctx.lanes_dirty = true;
        } else if (st.outcome.joined > plain.outcome.joined) {
            std::optional<Box> changed;
            bound_items(ctx.world, st.items, changed);
            if (changed) neg.moved_log.push_back({++neg.clock, *changed});
        }
    }
}

static bool accept_or_rollback_monotonic(DriverContext& ctx, const DriverSnapshot& snap, std::size_t total_links,
                                         std::size_t local_ripped, const std::string& label, std::size_t failed) {
    const std::size_t now = joined_now(ctx);
    const std::pair<std::size_t, std::size_t> found = now > snap.had ? faults_now(ctx) : snap.faults;
    if (now > snap.had && found.first <= snap.faults.first && (now < total_links || found.second <= snap.faults.second)) {
        ctx.known_faults = found;
        ctx.report.ripped += local_ripped;
        tell(ctx, label + " kept " + net_name(ctx, failed) + ": joined " + std::to_string(now) +
                  " against " + std::to_string(snap.had) + ", faults " + std::to_string(found.second));
        return true;
    }
    snap.restore(ctx, false);
    return false;
}

static bool evaluate_pathfinder_pass(DriverContext& ctx, std::size_t round, std::size_t pass_mark, std::size_t pass_had,
                                     const std::pair<std::size_t, std::size_t>& pass_faults,
                                     const std::vector<State>& pass_states, std::size_t pass_ripped,
                                     std::size_t& stalled_passes, bool* kept = nullptr) {
    if (kept) *kept = false;
    const std::size_t stall_cap = static_cast<std::size_t>(constants::stall_passes.value);
    const std::size_t now = joined_now(ctx), total_links = links_now(ctx);
    const std::pair<std::size_t, std::size_t> found = now >= pass_had ? faults_now(ctx) : pass_faults;
    const bool clean_gain = now > pass_had && found.first <= pass_faults.first && (now < total_links || found.second <= pass_faults.second);
    const bool cleaner_same = now == pass_had && (found.first < pass_faults.first || (found.first == pass_faults.first && found.second < pass_faults.second));
    if (clean_gain || cleaner_same) {
        if (kept) *kept = true;
        ctx.known_faults = found;
        ctx.report.ripped += pass_ripped;
        stalled_passes = 0;
        const std::string fault_desc = std::to_string(found.second) + " (hard " + std::to_string(found.first) +
                                       " starved " + std::to_string(found.second - found.first) + ")";
        if (clean_gain)
            tell(ctx, "round " + std::to_string(round + 1) + " PathFinder pass kept: joined " + std::to_string(now) +
                      " against " + std::to_string(pass_had) + ", faults " + fault_desc);
        else
            tell(ctx, "round " + std::to_string(round + 1) + " PathFinder pass reduced faults: " + fault_desc + " against " +
                      std::to_string(pass_faults.second) + " (hard " + std::to_string(pass_faults.first) + " starved " +
                      std::to_string(pass_faults.second - pass_faults.first) + ")");
        return true;
    }
    if (now == pass_had && found == pass_faults && pass_ripped > 0 && round + 1 < ctx.setup.passes) {
        ctx.known_faults = found;
        ctx.report.ripped += pass_ripped;
        return ++stalled_passes < stall_cap;
    }
    if (pass_ripped == 0 && now == pass_had) return false;
    ctx.world.rollback(pass_mark);
    ctx.states = pass_states;
    ctx.lanes_dirty = true;
    ctx.known_faults = pass_faults;
    std::string diag;
    if (found.first > pass_faults.first) {
        const std::string hard_msg = first_hard_fault(ctx.last_judged);
        if (!hard_msg.empty()) diag = " [" + hard_msg + "]";
    }
    tell(ctx, "round " + std::to_string(round + 1) + " PathFinder pass rolled back: joined " + std::to_string(now) +
              " against " + std::to_string(pass_had) + ", faults " + std::to_string(found.second) +
              " (hard " + std::to_string(found.first) + " starved " + std::to_string(found.second - found.first) + ")" + diag);
    return pass_ripped > 0 && ++stalled_passes < stall_cap;
}

static bool has_fixed_only_pin_enclosure(const std::string& failure) {
    constexpr const char* enclosed_tag = " cannot leave, its search ending where it is enclosed";
    constexpr const char* fixed_tag = ", shut in by parts and fixed copper alone";
    for (std::size_t pos = 0; pos < failure.size();) {
        const std::size_t sep = failure.find("; ", pos);
        const std::size_t end = sep == std::string::npos ? failure.size() : sep;
        const std::string_view clause(failure.data() + pos, end - pos);
        if (clause.find(enclosed_tag) != std::string_view::npos && clause.find(fixed_tag) != std::string_view::npos)
            return true;
        if (sep == std::string::npos) break;
        pos = sep + 2;
    }
    return false;
}

static bool is_bare_impossible_plane(const World& world, const State& st) {
    if (!st.job.plane || st.done.empty()) return false;
    constexpr std::string_view bare_tag = " finds no place for a via to its plane even on the board without routed copper";
    bool any_open = false;
    for (std::size_t t = 0; t < st.done.size(); ++t) {
        if (st.done[t] != 0) continue;
        if (t < st.taps.size() && !st.taps[t].empty()) return false;
        any_open = true;
        if (t >= st.job.terminals.size() || st.job.terminals[t].items.empty()) return false;
        const std::string marker = world.item(st.job.terminals[t].items.front()).owner + std::string(bare_tag);
        if (st.tried.find(marker) == std::string::npos) return false;
    }
    return any_open;
}

static bool has_relaxable_wide_copper(const DriverContext& ctx) {
    const Nm base = ctx.board.rules.classes.empty() ? ctx.board.rules.least_track : ctx.board.rules.classes.front().track;
    for (const State& st : ctx.states) {
        if (st.coupled) continue;
        if (st.planned_rail && st.job.terminals.size() <= static_cast<std::size_t>(planned_rail_nudge_max_pins.value)) return true;
        if (st.resumed || st.job.plane) continue;
        for (const State::Laid& laid : st.paths) {
            if (laid.coupled) continue;
            for (const std::size_t id : laid.items)
                if (ctx.world.present(id) && ctx.world.item(id).kind == ItemKind::track && 2 * ctx.world.item(id).shape.radius > base)
                    return true;
        }
    }
    return false;
}

static std::size_t harvest_after_compact(DriverContext& ctx, const RunSetup& compact,
                                         const std::pair<std::size_t, std::size_t>& base_faults) {
    const std::size_t harvest_mark = ctx.world.mark();
    const std::vector<State> harvest_states = ctx.states;
    const std::size_t before = joined_now(ctx);
    retry_open_nets_non_regressive(ctx, compact);
    const std::size_t harvested = joined_now(ctx) - before;
    if (harvested == 0) return 0;
    const std::pair<std::size_t, std::size_t> hf = faults_now(ctx);
    if (hf.first > base_faults.first || hf.second > base_faults.second) {
        ctx.world.rollback(harvest_mark);
        ctx.states = harvest_states;
        ctx.lanes_dirty = true;
        return 0;
    }
    ctx.known_faults = hf;
    return harvested;
}

static void compact_bloated_nets(DriverContext& ctx, NegotiationState& neg, const RunSetup& talks) {
    RunSetup compact = talks;
    compact.negotiate = false;
    compact.search.history = nullptr;
    compact.search.need_blockers = false;
    compact.search.greed = constants::tidy_greed.value;
    compact.search.budget = std::min(compact.search.budget, static_cast<std::size_t>(compact_net_budget.value));
    const double via_weight = static_cast<double>(ctx.setup.search.via) * compact_via_weight_ratio.value;
    const auto weight = [&](const NetOutcome& o) {
        return o.length + static_cast<double>(o.vias) * via_weight;
    };
    const std::size_t compact_mark = ctx.world.mark();
    const std::vector<State> saved_states = ctx.states;
    const std::pair<std::size_t, std::size_t> before_faults = faults_at_start(ctx);
    std::size_t shortened = 0;
    double saved_nm = 0.0;
    for (State& st : ctx.states) {
        if (check_stopped(ctx)) break;
        const bool has_coupled = std::any_of(st.paths.begin(), st.paths.end(), [](const State::Laid& l) { return l.coupled; });
        if (st.job.plane || st.coupled || st.kelvin_coupled || st.resumed || st.planned_rail || has_coupled ||
            st.outcome.joined != st.outcome.links || st.items.empty())
            continue;
        const bool bloated = (st.job.span > 0.0 && st.outcome.length > st.job.span * compact_detour_ratio.value) ||
                             st.outcome.vias >= static_cast<std::size_t>(compact_min_vias.value);
        if (!bloated) continue;
        const std::size_t mark = ctx.world.mark();
        const State before = st;
        lift(ctx.world, st);
        ctx.lanes_dirty = true;
        route_with_lanes(ctx, compact, st, false);
        if (st.outcome.joined == before.outcome.joined && weight(st.outcome) < weight(before.outcome)) {
            saved_nm += weight(before.outcome) - weight(st.outcome);
            ++shortened;
            std::optional<Box> area;
            bound_items(ctx.world, before.items, area);
            bound_items(ctx.world, st.items, area);
            if (area) neg.moved_log.push_back({++neg.clock, *area});
            continue;
        }
        ctx.world.rollback(mark);
        st = before;
        ctx.lanes_dirty = true;
    }
    if (shortened == 0) return;
    const std::pair<std::size_t, std::size_t> after_faults = faults_now(ctx);
    if (after_faults.first > before_faults.first || after_faults.second > before_faults.second) {
        ctx.world.rollback(compact_mark);
        ctx.states = saved_states;
        ctx.lanes_dirty = true;
        ctx.known_faults = before_faults;
        return;
    }
    ctx.known_faults = after_faults;
    neg.settled_fail.clear();
    const std::size_t harvested = harvest_after_compact(ctx, compact, after_faults);
    tell(ctx, "inter-round compact: " + std::to_string(shortened) + " nets shortened, saved " +
              std::to_string(saved_nm / layout::constants::nano_scale.value) + " mm" +
              (harvested > 0 ? ", harvested +" + std::to_string(harvested) + " links" : ""));
}

static std::pair<bool, std::vector<std::size_t>> collect_open_nets(
    const DriverContext& ctx,
    const std::function<bool(const State&)>& abort_fail_fast,
    const std::function<bool(const State&)>& skip_doomed) {
    std::vector<std::size_t> out;
    for (std::size_t index = 0; index < ctx.states.size(); ++index) {
        if (!open_state(ctx.states[index])) continue;
        if (abort_fail_fast(ctx.states[index])) return {true, {}};
        if (skip_doomed(ctx.states[index])) continue;
        out.push_back(index);
    }
    return {false, std::move(out)};
}

static bool run_pathfinder_passes(DriverContext& ctx, NegotiationState& neg, const RunSetup& talks,
                                  const std::function<bool(const State&)>& abort_fail_fast,
                                  const std::function<bool(const State&)>& skip_doomed) {
    const std::size_t max_requeue = static_cast<std::size_t>(constants::rip_requeues.value);
    const std::size_t rip_most_cap = static_cast<std::size_t>(constants::rip_most.value);
    const std::size_t relax_round = static_cast<std::size_t>(relax_width_pass.value);
    std::size_t stalled_passes = 0;
    for (std::size_t round = 0; round < ctx.setup.passes; ++round) {
        const bool relax_width = round >= relax_round;
        if (round == relax_round && has_relaxable_wide_copper(ctx)) neg.settled_fail.clear();
        auto [aborted, open_now] = collect_open_nets(ctx, abort_fail_fast, skip_doomed);
        if (aborted) return true;
        if (open_now.empty()) break;
        compact_bloated_nets(ctx, neg, talks);
        if (round == 0 && (!ctx.loaded_ckpt || !ctx.loaded_ckpt->has_congestion || ctx.stated.reopen_negotiate) && run_overlap_pathfinder_wave(ctx, neg, talks)) {
            compact_bloated_nets(ctx, neg, talks);
            if (!ctx.stated.checkpoint_out.empty() && ctx.stated.stop_after == RouteStage::complete)
                save_stage_checkpoint(ctx, RouteStage::negotiate);
        }
        auto [ab3, open3] = collect_open_nets(ctx, abort_fail_fast, skip_doomed);
        if (ab3) return true;
        open_now = std::move(open3);
        if (open_now.empty()) break;
        std::stable_sort(open_now.begin(), open_now.end(), [&](std::size_t a, std::size_t b) {
            const State& sa = ctx.states[a];
            const State& sb = ctx.states[b];
            const std::size_t la = sa.outcome.links - sa.outcome.joined;
            const std::size_t lb = sb.outcome.links - sb.outcome.joined;
            if (la != lb) return la < lb;
            return sa.job.span < sb.job.span;
        });
        ctx.report.pass_failures.push_back(open_now.size());
        ctx.report.passes = round + 1;
        const std::size_t pass_mark = ctx.world.mark(), pass_had = joined_now(ctx);
        const std::pair<std::size_t, std::size_t> pass_faults = faults_at_start(ctx);
        const std::vector<State> pass_states = ctx.states;
        std::deque<std::size_t> queue(open_now.begin(), open_now.end());
        std::vector<char> queued(ctx.states.size(), 0);
        for (const std::size_t idx : open_now) queued[idx] = 1;
        std::vector<std::size_t> requeues(ctx.states.size(), 0);
        std::size_t pass_ripped = 0;
        const std::size_t round_clock = neg.clock;
        const std::size_t round_rip_cap = open_now.size() > static_cast<std::size_t>(rip_cap_escalate_min_opens.value)
            ? std::min(static_cast<std::size_t>(rip_cap_max.value), rip_most_cap + round * static_cast<std::size_t>(rip_cap_step.value))
            : rip_most_cap;
        const std::size_t round_requeue_cap = open_now.size() >= static_cast<std::size_t>(high_open_requeue_min_nets.value)
            ? std::min(max_requeue, static_cast<std::size_t>(high_open_requeue_cap.value))
            : max_requeue;
        if (!run_negotiate_queue(ctx, neg, talks, round, round_rip_cap, round_requeue_cap, true, relax_width, queue, queued, requeues, pass_ripped))
            return false;
        retry_open_nets_tracked(ctx, neg, talks, round_clock, true);
        bool pass_kept = false;
        const bool keep_going = evaluate_pathfinder_pass(ctx, round, pass_mark, pass_had, pass_faults, pass_states, pass_ripped, stalled_passes, &pass_kept);
        if (pass_kept && !ctx.stated.checkpoint_out.empty() && ctx.stated.stop_after == RouteStage::complete)
            save_stage_checkpoint(ctx, RouteStage::negotiate);
        if (!keep_going) break;
    }
    return true;
}

static bool run_endgame_passes(DriverContext& ctx, NegotiationState& neg, const RunSetup& talks,
                               const std::function<bool(const State&)>& doomed_fixed_only) {
    const std::size_t end_rounds = static_cast<std::size_t>(constants::endgame_passes.value);
    const std::size_t end_cap = static_cast<std::size_t>(constants::endgame_rip_most.value);
    const std::size_t end_requeue = static_cast<std::size_t>(constants::endgame_requeues.value);
    const std::size_t max_end_links = static_cast<std::size_t>(endgame_max_open_links.value);
    for (std::size_t end_round = 0; ctx.setup.passes > 0 && end_round < end_rounds && joined_now(ctx) < links_now(ctx); ++end_round) {
        const std::size_t open_links = links_now(ctx) - joined_now(ctx);
        if (open_links > max_end_links) break;
        std::vector<std::size_t> open_now;
        for (std::size_t index = 0; index < ctx.states.size(); ++index)
            if (open_state(ctx.states[index]) && !doomed_fixed_only(ctx.states[index])) open_now.push_back(index);
        if (open_now.empty() || open_now.size() > end_cap) break;
        std::size_t round_gained = 0;
        const std::size_t total_links = links_now(ctx);
        for (const std::size_t failed : open_now) {
            if (check_stopped(ctx)) return false;
            if (!open_state(ctx.states[failed])) continue;
            const DriverSnapshot snap = DriverSnapshot::capture(ctx, false);
            std::deque<std::size_t> queue{failed};
            std::vector<char> queued(ctx.states.size(), 0);
            queued[failed] = 1;
            std::vector<std::size_t> requeues(ctx.states.size(), 0);
            std::size_t local_ripped = 0;
            const std::size_t attempt_clock = neg.clock;
            if (!run_negotiate_queue(ctx, neg, talks, ctx.setup.passes + end_round, end_cap, end_requeue, false, true, queue, queued, requeues, local_ripped))
                return false;
            retry_open_nets_tracked(ctx, neg, talks, attempt_clock, false);
            if (accept_or_rollback_monotonic(ctx, snap, total_links, local_ripped, "endgame round " + std::to_string(end_round + 1), failed))
                ++round_gained;
        }
        if (round_gained == 0) break;
    }
    return true;
}

static bool run_relaxed_dam_endgame(DriverContext& ctx, NegotiationState& neg, RunSetup& talks,
                                    const std::function<bool(const State&)>& skip_doomed) {
    if (!talks.search.strict_dam || joined_now(ctx) >= links_now(ctx)) return true;
    std::vector<std::size_t> open_now;
    for (std::size_t index = 0; index < ctx.states.size(); ++index)
        if (open_state(ctx.states[index]) && !skip_doomed(ctx.states[index])) open_now.push_back(index);
    if (open_now.empty()) return true;
    const std::size_t end_rounds = static_cast<std::size_t>(constants::endgame_passes.value);
    const std::size_t end_cap = static_cast<std::size_t>(constants::endgame_rip_most.value);
    const std::size_t end_requeue = static_cast<std::size_t>(constants::endgame_requeues.value);
    const std::size_t max_end_links = static_cast<std::size_t>(endgame_max_open_links.value);
    const bool prev_strict = talks.search.strict_dam;
    talks.search.strict_dam = false;
    const std::size_t total_links = links_now(ctx);
    for (const std::size_t failed : open_now) {
        if (check_stopped(ctx)) {
            talks.search.strict_dam = prev_strict;
            return false;
        }
        if (!open_state(ctx.states[failed])) continue;
        const DriverSnapshot snap = DriverSnapshot::capture(ctx, false);
        std::size_t local_ripped = 0;
        const std::size_t open_links = total_links - joined_now(ctx);
        if (ctx.setup.passes > 0 && open_now.size() <= end_cap && open_links <= max_end_links) {
            std::deque<std::size_t> queue{failed};
            std::vector<char> queued(ctx.states.size(), 0);
            queued[failed] = 1;
            std::vector<std::size_t> requeues(ctx.states.size(), 0);
            const std::size_t attempt_clock = neg.clock;
            if (!run_negotiate_queue(ctx, neg, talks, ctx.setup.passes + end_rounds, end_cap, end_requeue, false, true, queue, queued, requeues, local_ripped)) {
                talks.search.strict_dam = prev_strict;
                return false;
            }
            retry_open_nets_tracked(ctx, neg, talks, attempt_clock, false);
        } else {
            RunSetup relaxed = ctx.setup;
            relaxed.search.strict_dam = false;
            route_with_lanes(ctx, relaxed, ctx.states[failed], false);
        }
        accept_or_rollback_monotonic(ctx, snap, total_links, local_ripped, "endgame relaxed-dam", failed);
    }
    talks.search.strict_dam = prev_strict;
    return true;
}

bool run_negotiation_stage(DriverContext& ctx, RunSetup& talks) {
    NegotiationState neg;
    auto abort_fail_fast = [&](const State& st) {
        if (!ctx.setup.fail_fast_only || ctx.setup.only.empty()) return false;
        if (st.outcome.spent) return false;
        if (has_fixed_only_pin_enclosure(st.outcome.failure)) return true;
        if (st.outcome.failure.find("shut in by parts and fixed copper alone") == std::string::npos) return false;
        return std::none_of(st.wall_items.begin(), st.wall_items.end(), [&](std::size_t id) { return id >= ctx.fixed; });
    };
    auto is_doomed_net = [&](const State& st) {
        if (is_bare_impossible_plane(ctx.world, st)) return true;
        if (st.outcome.spent || !has_fixed_only_pin_enclosure(st.outcome.failure) || !st.walls.empty()) return false;
        return std::none_of(st.wall_items.begin(), st.wall_items.end(), [&](std::size_t id) { return id >= ctx.fixed; });
    };
    const bool any_doomed_fixed = ctx.setup.fail_fast_only && !ctx.setup.only.empty() &&
                                  std::any_of(ctx.states.begin(), ctx.states.end(), [&](const State& st) {
                                      return open_state(st) && abort_fail_fast(st);
                                  });
    if (!any_doomed_fixed) {
        if (!run_pathfinder_passes(ctx, neg, talks, abort_fail_fast, is_doomed_net)) return false;
        if (!ctx.setup.fail_fast_only) {
            if (!run_endgame_passes(ctx, neg, talks, is_doomed_net)) return false;
            if (!run_relaxed_dam_endgame(ctx, neg, talks, is_doomed_net)) return false;
            if (!run_caged_recovery_stage(ctx, neg, talks, is_doomed_net)) return false;
            if (!run_local_neighborhood_stage(ctx, neg, talks, is_doomed_net)) return false;
        }
    }
    record_stage(ctx, "negotiation rounds", joined_now(ctx));
    return true;
}

}
