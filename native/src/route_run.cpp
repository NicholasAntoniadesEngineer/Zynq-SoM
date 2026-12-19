#include "route_run_internal.hpp"

#include "schgen/route_checkpoint.hpp"
#include "schgen/route_global.hpp"

#include "schgen/route_ampacity.hpp"
#include "schgen/route_branch.hpp"
#include "schgen/route_check.hpp"
#include "schgen/route_guard.hpp"

#include "schgen/route_pair.hpp"
#include "schgen/route_meander.hpp"
#include "schgen/route_power.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <deque>
#include <iomanip>
#include <sstream>
#include <map>
#include <random>
#include <set>
#include <numeric>
#include <functional>
#include <limits>
#include <chrono>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace schgen::route {
using namespace run_detail;
namespace {

constexpr NamedConstant caged_recovery_max_opens{"caged_recovery_max_opens", 20, "links", "policy",
    "maximum remaining open connection count eligible for the late-round targeted rip-up-first recovery pass"};
constexpr NamedConstant caged_recovery_max_blockers{"caged_recovery_max_blockers", 6, "nets", "policy",
    "maximum blocking movable nets lifted together around one caged open net during late-round rip-up-first recovery"};
constexpr NamedConstant caged_recovery_rounds{"caged_recovery_rounds", 2, "rounds", "policy",
    "maximum passes of late-round rip-up-first recovery run over remaining caged open nets while open connections strictly decrease"};
constexpr NamedConstant senses_alone_retries{"senses_alone_retries", 3, "attempts", "policy",
    "maximum reordering and fallback retries attempted when isolated sense-track routing encounters a cross-net ordering block"};
constexpr NamedConstant long_net_budget_span{"long_net_budget_span", 40000000, "nm", "policy",
    "minimum Manhattan span above which a multi-layer non-plane open net scales its search budget during negotiation retries"};
constexpr NamedConstant long_net_budget_scale{"long_net_budget_scale", 2.0, "ratio", "policy",
    "multiplier applied to search budget during negotiation retries for long cross-board multi-layer non-plane nets"};
constexpr NamedConstant long_net_signal_layers{"long_net_signal_layers", 4, "layers", "policy",
    "minimum routable signal layer count required before a long open net receives negotiation retry budget scaling"};
constexpr NamedConstant plane_rip_max_terms{"plane_rip_max_terms", 16, "terminals", "policy",
    "maximum per-plane-net open terminal multiplier applied to rip_chain negotiation attempt cap"};
constexpr NamedConstant self_pierce_pre_lean_foreign_cap{"self_pierce_pre_lean_foreign_cap", 2, "tries", "policy",
    "maximum pre-lean self-pierce relocation attempts per terminal when movable foreign pour blockers exist"};
constexpr NamedConstant caged_self_pour_cap{"caged_self_pour_cap", 2, "vias", "policy",
    "maximum movable same-net sibling vias lifted per pour-unblock try during late-round caged recovery"};
constexpr NamedConstant caged_dir_tries_plain{"caged_dir_tries_plain", 2, "tries", "policy",
    "maximum directional probe tries per caged open net when no saved pour blockers are present"};
constexpr NamedConstant caged_dir_tries_pour{"caged_dir_tries_pour", 3, "tries", "policy",
    "maximum directional probe tries per caged open net when saved pour blockers add a dedicated pour-unblock pass"};
constexpr NamedConstant caged_sat_probe_cap{"caged_sat_probe_cap", 16, "probes", "policy",
    "maximum PourGuard-rejected probe items collected per open terminal for saturated-pour-pin reinforcement"};
constexpr NamedConstant caged_sat_pin_cap{"caged_sat_pin_cap", 4, "pins", "policy",
    "maximum deduplicated saturated pour pins attempted for reinforcement per caged open terminal"};
constexpr NamedConstant caged_sat_stitch_cap{"caged_sat_stitch_cap", 3, "vias", "policy",
    "maximum extra stitch vias dropped to reinforce one saturated pour pin during caged recovery"};
constexpr NamedConstant caged_sat_pocket_spurn{"caged_sat_pocket_spurn", 2000000, "nm", "policy",
    "radius around a caged open terminal within which its rejected pour probes are spurned when placing saturated-pour stitch vias"};
[[maybe_unused]] constexpr std::array route_run_local_registry{caged_recovery_max_opens, caged_recovery_max_blockers, caged_recovery_rounds, senses_alone_retries, long_net_budget_span, long_net_budget_scale, long_net_signal_layers, plane_rip_max_terms, self_pierce_pre_lean_foreign_cap, caged_self_pour_cap, caged_dir_tries_plain, caged_dir_tries_pour, caged_sat_probe_cap, caged_sat_pin_cap, caged_sat_stitch_cap, caged_sat_pocket_spurn};

}

RunReport route_all(World& world, const RunSetup& stated) {
    const Board& board = world.board();
    std::vector<State> states;
    std::map<std::string, std::size_t> pads_named;
    for (const Item& item : board.fixed)
        if (item.kind == ItemKind::pad) ++pads_named[item.owner];
    for (Job& job : jobs_of(world)) {
        State state;
        state.job = std::move(job);
        for (const Terminal& terminal : state.job.terminals) {
            double amps = 0;
            for (const std::size_t id : terminal.items) {
                const auto stated_it = board.pin_current.find(board.fixed[id].owner);
                if (stated_it != board.pin_current.end() && board.taps.count(board.fixed[id].owner) == 0)
                    amps += stated_it->second / static_cast<double>(std::max<std::size_t>(1, pads_named[board.fixed[id].owner]));
            }
            state.amps.push_back(std::abs(amps));
            std::vector<std::size_t> onto;
            for (const std::size_t id : terminal.items) {
                const auto tap = board.taps.find(board.fixed[id].owner);
                if (tap == board.taps.end()) continue;
                if (std::any_of(terminal.items.begin(), terminal.items.end(), [&](std::size_t other) { return board.fixed[other].owner == tap->second; })) continue;
                for (std::size_t other = 0; other < board.fixed.size(); ++other)
                    if (board.fixed[other].kind == ItemKind::pad && board.fixed[other].owner == tap->second && board.fixed[other].net == state.job.net) onto.push_back(other);
            }
            state.taps.push_back(std::move(onto));
        }
        states.push_back(std::move(state));
    }
    if (!stated.only.empty())
        states.erase(std::remove_if(states.begin(), states.end(), [&](const State& state) { return stated.only.count(board.nets[static_cast<std::size_t>(state.job.net)].name) == 0; }), states.end());
    std::stable_sort(states.begin(), states.end(), [&](const State& a, const State& b) { return laid_before(board, a.job, b.job); });
    if (stated.order != 0) {
        std::mt19937_64 draw(stated.order);
        std::vector<std::size_t> slots;
        for (std::size_t index = 0; index < states.size(); ++index)
            if (!states[index].job.plane) slots.push_back(index);
        for (std::size_t left = slots.size(); left > 1; --left) std::swap(states[slots[left - 1]], states[slots[static_cast<std::size_t>(draw() % left)]]);
    }
    RunReport report;
    RunSetup setup = stated;
    if (stated.lowest_clean && stated.lowest_clean->load() < stated.order) {
        report.stopped = true;
        return report;
    }
    for (const ShutExit& shut : shut_exits(world)) report.shut_pins.push_back(shut.pin + " (" + shut.blocker + ")");
    std::vector<const Job*> listed;
    for (const State& state : states) listed.push_back(&state.job);
    const std::vector<std::pair<std::size_t, std::size_t>> couples = couples_of(board, listed);
    std::set<int> paired;
    for (const auto& [one, two] : couples) {
        paired.insert(states[one].job.net);
        paired.insert(states[two].job.net);
    }
    for (const auto& [one, two] : board.pairs) {
        paired.insert(one);
        paired.insert(two);
    }
    const auto tell = [&](const std::string& line) {
        if (stated.progress) stated.progress(line);
    };
    auto stage_start = std::chrono::steady_clock::now();
    auto part_start = stage_start;
    std::size_t part_opened = 0;
    const auto part = [&](const std::string& name) {
        const auto now = std::chrono::steady_clock::now();
        report.parts.push_back({name, std::chrono::duration<double>(now - part_start).count(), report.opened - part_opened});
        part_start = now;
        part_opened = report.opened;
    };
    std::size_t stage_joined = 0;
    const auto stage = [&](const std::string& name, std::size_t joined) {
        const auto now = std::chrono::steady_clock::now();
        report.stages.push_back({name, std::chrono::duration<double>(now - stage_start).count(), joined, joined - std::min(joined, stage_joined)});
        tell("stage " + name + " done in " + std::to_string(report.stages.back().seconds) + " s, joined " + std::to_string(joined));
        stage_start = now;
        stage_joined = joined;
    };
    tell("jobs " + std::to_string(states.size()) + ", pairs " + std::to_string(couples.size()));
    std::vector<char> settled(couples.size(), 0);
    Resumed resumed;
    const auto whole = [&](const State& state) {
        if (state.job.plane) return std::all_of(state.done.begin(), state.done.end(), [](char done) { return done != 0; });
        if (state.paths.empty()) return false;
        const std::vector<std::size_t> reach = copper_from(world, state.job.net, state.job.terminals.front().items);
        return std::all_of(state.job.terminals.begin(), state.job.terminals.end(), [&](const Terminal& terminal) { return std::binary_search(reach.begin(), reach.end(), terminal.items.front()); });
    };
    RouteStage start_stage = RouteStage::start;
    std::size_t fixed = board.fixed.size();
    std::optional<GlobalPlan> global_holder;
    std::vector<double> tolls(board.nets.size(), 1);
    CongestionMap congestion(board, static_cast<Nm>(constants::congestion_cell.value));
    std::optional<RouteCheckpoint> loaded_ckpt;
    std::vector<Lane> all_lanes;
    std::vector<std::optional<std::pair<std::size_t, std::size_t>>> lane_owners;
    std::vector<std::vector<std::size_t>> state_lane_indices(states.size());
    std::vector<char> lane_active;
    std::vector<Lane> active_lanes;
    bool lanes_dirty = true;
    const auto lane_should_be_active = [&](std::size_t lane_idx) {
        if (!lane_owners[lane_idx]) return true;
        const auto [s_idx, term_idx] = *lane_owners[lane_idx];
        const State& held = states[s_idx];
        if (held.coupled) return false;
        if (held.job.plane) return !(term_idx < held.done.size() && held.done[term_idx] != 0);
        return !(held.outcome.links > 0 && held.outcome.joined == held.outcome.links);
    };
    const auto rebuild_active_lanes = [&]() {
        active_lanes.clear();
        for (std::size_t i = 0; i < all_lanes.size(); ++i) {
            const char act = lane_should_be_active(i) ? 1 : 0;
            lane_active[i] = act;
            if (act) active_lanes.push_back(all_lanes[i]);
        }
        lanes_dirty = false;
    };
    const auto refresh_lanes_for = [&](std::size_t s_idx) {
        if (lanes_dirty || s_idx >= state_lane_indices.size()) return;
        bool flipped = false;
        for (const std::size_t lane_idx : state_lane_indices[s_idx]) {
            const char act = lane_should_be_active(lane_idx) ? 1 : 0;
            if (act != lane_active[lane_idx]) {
                lane_active[lane_idx] = act;
                flipped = true;
            }
        }
        if (flipped) {
            active_lanes.clear();
            for (std::size_t i = 0; i < all_lanes.size(); ++i)
                if (lane_active[i]) active_lanes.push_back(all_lanes[i]);
        }
    };
    const auto init_active_lanes = [&](const std::vector<Lane>& source_lanes) {
        all_lanes = source_lanes;
        std::unordered_map<std::size_t, std::pair<std::size_t, std::size_t>> stub_owner;
        for (std::size_t index = 0; index < states.size(); ++index) {
            state_lane_indices[index].clear();
            for (std::size_t terminal = 0; terminal < states[index].stubs.size(); ++terminal)
                for (const std::size_t id : states[index].stubs[terminal]) stub_owner[id] = {index, terminal};
        }
        lane_owners.assign(all_lanes.size(), std::nullopt);
        for (std::size_t i = 0; i < all_lanes.size(); ++i) {
            const auto it = stub_owner.find(all_lanes[i].stub);
            if (it != stub_owner.end()) {
                lane_owners[i] = it->second;
                state_lane_indices[it->second.first].push_back(i);
            }
        }
        lane_active.assign(all_lanes.size(), 0);
        rebuild_active_lanes();
    };
    const auto route = [&](const RunSetup& base, State& state, bool senses_only, bool multi_via_only = false) {
        if (lanes_dirty) rebuild_active_lanes();
        RunSetup live = base;
        live.search.lanes = active_lanes;
        route_state(world, live, state, fixed, report.opened, senses_only, multi_via_only);
        if (!states.empty() && &state >= states.data() && &state < states.data() + states.size())
            refresh_lanes_for(static_cast<std::size_t>(&state - states.data()));
        else
            lanes_dirty = true;
    };
    const auto with_stubs = [](const State& state, std::size_t terminal) {
        std::vector<std::size_t> items = state.job.terminals[terminal].items;
        items.insert(items.end(), state.stubs[terminal].begin(), state.stubs[terminal].end());
        return items;
    };
    const auto joined_now = [&] {
        std::size_t total = 0;
        for (const State& state : states) total += state.outcome.joined;
        return total;
    };
    const auto links_now = [&] {
        std::size_t total = 0;
        for (const State& state : states) total += state.outcome.links;
        return total;
    };
    const auto stopped = [&] {
        if (!stated.lowest_clean || stated.lowest_clean->load() >= stated.order) return false;
        report.stopped = true;
        return true;
    };
    const auto run_cleanup = [&](bool verbose, std::pair<std::size_t, std::size_t>* guarded_faults = nullptr,
                               const std::function<std::pair<std::size_t, std::size_t>()>& check_faults = {}) {
        const auto run_guarded = [&](auto pass_fn, const std::vector<char>* in_filter, std::vector<char>* out_changed) -> std::size_t {
            if (!guarded_faults || !check_faults) return pass_fn(in_filter, out_changed);
            std::vector<std::size_t> initial_indices;
            initial_indices.reserve(states.size());
            for (std::size_t i = 0; i < states.size(); ++i)
                if (!in_filter || (*in_filter)[i]) initial_indices.push_back(i);
            if (initial_indices.empty()) return 0;
            std::function<std::size_t(const std::vector<std::size_t>&)> bisect = [&](const std::vector<std::size_t>& indices) -> std::size_t {
                if (indices.empty()) return 0;
                const std::size_t mark = world.mark();
                std::vector<State> saved_subset;
                saved_subset.reserve(indices.size());
                std::vector<char> mask(states.size(), 0);
                for (const std::size_t idx : indices) {
                    saved_subset.push_back(states[idx]);
                    mask[idx] = 1;
                }
                std::vector<char> local_changed(states.size(), 0);
                const std::size_t count = pass_fn(&mask, &local_changed);
                std::vector<std::size_t> dirty_indices;
                for (const std::size_t idx : indices)
                    if (local_changed[idx]) dirty_indices.push_back(idx);
                if (count == 0 && dirty_indices.empty()) return 0;
                const std::pair<std::size_t, std::size_t> after = check_faults();
                if (after.first <= guarded_faults->first && after.second <= guarded_faults->second) {
                    *guarded_faults = after;
                    if (out_changed) {
                        for (const std::size_t idx : dirty_indices) (*out_changed)[idx] = 1;
                    }
                    return count;
                }
                world.rollback(mark);
                for (std::size_t pos = 0; pos < indices.size(); ++pos) states[indices[pos]] = saved_subset[pos];
                const std::vector<std::size_t>& split_src = !dirty_indices.empty() ? dirty_indices : indices;
                if (split_src.size() <= 1) return 0;
                const std::size_t mid = split_src.size() / 2;
                const std::vector<std::size_t> left(split_src.begin(), split_src.begin() + static_cast<std::ptrdiff_t>(mid));
                const std::vector<std::size_t> right(split_src.begin() + static_cast<std::ptrdiff_t>(mid), split_src.end());
                return bisect(left) + bisect(right);
            };
            return bisect(initial_indices);
        };
        std::size_t total_snapped = 0, total_pruned = 0, total_butt = 0, total_split = 0, total_healed = 0;
        const std::size_t max_cleanup = static_cast<std::size_t>(constants::cleanup_passes.value);
        std::vector<char> dirty(states.size(), 1);
        for (std::size_t pass = 0; pass < max_cleanup; ++pass) {
            std::vector<char> next_dirty(states.size(), 0);
            const std::size_t s = run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return snap_via_centers(world, states, f, c); }, &dirty, &next_dirty);
            std::vector<char> active_dirty(states.size(), 0);
            for (std::size_t i = 0; i < states.size(); ++i) active_dirty[i] = (dirty[i] || next_dirty[i]) ? 1 : 0;
            const std::size_t p = run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return prune_dangling(world, states, f, c); }, &active_dirty, &next_dirty);
            for (std::size_t i = 0; i < states.size(); ++i) active_dirty[i] = (dirty[i] || next_dirty[i]) ? 1 : 0;
            const std::size_t b = run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return snap_butt_joints(world, states, f, c); }, &active_dirty, &next_dirty);
            for (std::size_t i = 0; i < states.size(); ++i) active_dirty[i] = (dirty[i] || next_dirty[i]) ? 1 : 0;
            const std::size_t w_in = run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return weld_micro_stubs_and_pad_grazes(world, states, f, c); }, &active_dirty, &next_dirty);
            for (std::size_t i = 0; i < states.size(); ++i) active_dirty[i] = (dirty[i] || next_dirty[i]) ? 1 : 0;
            const std::size_t t = run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return split_t_junctions(world, states, f, c); }, &active_dirty, &next_dirty);
            for (std::size_t i = 0; i < states.size(); ++i) active_dirty[i] = (dirty[i] || next_dirty[i]) ? 1 : 0;
            const std::size_t h = run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return heal_acute_bends(world, states, f, c); }, &active_dirty, &next_dirty);
            const std::size_t p2 = h > 0 ? run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return prune_dangling(world, states, f, c); }, &next_dirty, &next_dirty) : 0;
            total_snapped += s + w_in;
            total_pruned += p + p2;
            total_butt += b;
            total_split += t;
            total_healed += h;
            if (s + w_in + p + b + t + h + p2 == 0) break;
            dirty = std::move(next_dirty);
        }
        std::vector<char> dedup_dirty(states.size(), 0);
        total_healed += run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return final_dedup_and_merge(world, states, f, c); }, nullptr, &dedup_dirty);
        if (std::any_of(dedup_dirty.begin(), dedup_dirty.end(), [](char c) { return c != 0; }))
            total_pruned += run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return prune_dangling(world, states, f, c); }, &dedup_dirty, nullptr);
        std::vector<char> micron_dirty(states.size(), 0);
        const std::size_t contracted = run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return contract_sub_micron(world, states, f, c); }, nullptr, &micron_dirty);
        if (contracted > 0) {
            total_healed += contracted;
            total_healed += run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return final_dedup_and_merge(world, states, f, c); }, &micron_dirty, &micron_dirty);
            total_pruned += run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return prune_dangling(world, states, f, c); }, &micron_dirty, &micron_dirty);
        }
        std::vector<char> post_dirty(states.size(), 0);
        bool any_post_dirty = false;
        for (std::size_t i = 0; i < states.size(); ++i)
            if (dedup_dirty[i] || micron_dirty[i]) {
                post_dirty[i] = 1;
                any_post_dirty = true;
            }
        if (any_post_dirty) {
            std::vector<char> post_heal_dirty(states.size(), 0);
            const std::size_t post_h = run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return heal_acute_bends(world, states, f, c); }, &post_dirty, &post_heal_dirty);
            if (post_h > 0) {
                total_healed += post_h;
                total_pruned += run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return prune_dangling(world, states, f, c); }, &post_heal_dirty, &post_heal_dirty);
                total_healed += run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return final_dedup_and_merge(world, states, f, c); }, &post_heal_dirty, nullptr);
            }
        }
        std::vector<char> weld_dirty(states.size(), 0);
        const std::size_t w_post = run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return weld_micro_stubs_and_pad_grazes(world, states, f, c); }, nullptr, &weld_dirty);
        if (w_post > 0) {
            total_snapped += w_post;
            total_split += run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return split_t_junctions(world, states, f, c); }, &weld_dirty, &weld_dirty);
            total_healed += run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return heal_acute_bends(world, states, f, c); }, &weld_dirty, &weld_dirty);
            total_healed += run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return final_dedup_and_merge(world, states, f, c); }, &weld_dirty, &weld_dirty);
            total_pruned += run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return prune_dangling(world, states, f, c); }, &weld_dirty, nullptr);
        }
        std::vector<char> end_dirty(states.size(), 0);
        const std::size_t end_c = run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return contract_sub_micron(world, states, f, c); }, nullptr, &end_dirty);
        total_healed += end_c;
        total_healed += run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return final_dedup_and_merge(world, states, f, c); }, end_c > 0 ? &end_dirty : nullptr, &end_dirty);
        if (std::any_of(end_dirty.begin(), end_dirty.end(), [](char c) { return c != 0; }))
            total_pruned += run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return prune_dangling(world, states, f, c); }, &end_dirty, nullptr);
        if (verbose) {
            if (total_snapped > 0) tell("snapped " + std::to_string(total_snapped) + " track endpoints to via centers");
            if (total_pruned > 0) tell("pruned " + std::to_string(total_pruned) + " dangling stubs and vias");
            if (total_butt > 0) tell("closed " + std::to_string(total_butt) + " off-grid butt joints");
            if (total_split > 0) tell("split " + std::to_string(total_split) + " T-junctions and crossings");
            if (total_healed > 0) tell("healed " + std::to_string(total_healed) + " acute bends and collinear segments");
        }
    };
    const auto mark_whole_resumed_couples = [&]() {
        for (std::size_t couple = 0; couple < couples.size(); ++couple) {
            State& one = states[couples[couple].first];
            State& two = states[couples[couple].second];
            if (whole(one) && whole(two)) {
                settled[couple] = 1;
                ++report.kept_pairs;
                for (State* state : {&one, &two}) {
                    state->coupled = true;
                    state->outcome.net = state->job.net;
                    state->outcome.links = state->job.terminals.size() - 1;
                    state->outcome.joined = state->outcome.links;
                    state->outcome.length = 0;
                    state->outcome.vias = 0;
                    for (State::Laid& laid : state->paths) {
                        laid.coupled = true;
                        state->outcome.length += laid.length;
                        state->outcome.vias += laid.vias;
                    }
                    report.coupled_nets.push_back(state->job.net);
                }
                continue;
            }
            for (State* state : {&one, &two}) {
                if (state->items.empty()) continue;
                resumed.lifted.push_back(board.nets[static_cast<std::size_t>(state->job.net)].name + ": its pair is not joined whole, so both are laid again as a coupled pair");
                lift(world, *state);
                state->held.assign(state->job.terminals.size(), 0);
            }
        }
    };
    if (!stated.checkpoint_in.empty()) {
        RouteCheckpoint ckpt = load_route_checkpoint(stated.checkpoint_in);
        if (ckpt.board_fixed_count != board.fixed.size()) {
            throw RouteError("route checkpoint: board fixed item count mismatch (" + std::to_string(ckpt.board_fixed_count) + " vs " + std::to_string(board.fixed.size()) + ")");
        }
        if (ckpt.board_nets_count != board.nets.size()) {
            throw RouteError("route checkpoint: board net count mismatch (" + std::to_string(ckpt.board_nets_count) + " vs " + std::to_string(board.nets.size()) + ")");
        }
        if (ckpt.board_layers_count != board.rules.layers.size()) {
            throw RouteError("route checkpoint: board layer count mismatch (" + std::to_string(ckpt.board_layers_count) + " vs " + std::to_string(board.rules.layers.size()) + ")");
        }
        if (ckpt.states.size() != states.size()) {
            throw RouteError("route checkpoint: state count mismatch (" + std::to_string(ckpt.states.size()) + " vs " + std::to_string(states.size()) + ")");
        }
        for (std::size_t i = 0; i < states.size(); ++i) {
            const State& st = states[i];
            const CheckpointState& cs = ckpt.states[i];
            const std::string& net_name = board.nets[static_cast<std::size_t>(st.job.net)].name;
            if (cs.net != st.job.net || cs.net_name != net_name || cs.term_count != st.job.terminals.size()) {
                throw RouteError("route checkpoint: state mismatch at index " + std::to_string(i) + " (" + cs.net_name + " vs " + net_name + ")");
            }
        }
        if (world.size() != board.fixed.size()) {
            throw RouteError("route checkpoint: world must contain only fixed items before restore");
        }
        for (const Item& item : ckpt.items) world.add(item);
        if (ckpt.fixed_watermark < board.fixed.size() || ckpt.fixed_watermark > world.size()) {
            throw RouteError("route checkpoint: invalid fixed watermark");
        }
        fixed = ckpt.fixed_watermark;
        for (std::size_t i = 0; i < states.size(); ++i) {
            State& st = states[i];
            const CheckpointState& cs = ckpt.states[i];
            st.items = cs.items;
            st.done = cs.done;
            st.outcome = cs.outcome;
            st.walls = cs.walls;
            st.crossing = cs.crossing;
            st.through = cs.through;
            st.through_terminal = cs.through_terminal;
            st.stubs = cs.stubs;
            st.coupled = cs.coupled;
            st.tried = cs.tried;
            st.drops = cs.drops;
            st.leans = cs.leans;
            st.wall_items = cs.wall_items;
            st.paths.clear();
            st.paths.reserve(cs.paths.size());
            for (const CheckpointLaid& cl : cs.paths) {
                st.paths.push_back({cl.items, cl.length, cl.vias, cl.coupled, cl.trunk_items});
            }
            st.sensed = cs.sensed;
            st.held = cs.held;
            st.resumed = cs.resumed;
            st.planned_rail = cs.planned_rail;
            st.kelvin_coupled = cs.kelvin_coupled;
            st.sensed_length = cs.sensed_length;
            st.sensed_vias = cs.sensed_vias;
        }
        report = ckpt.report;
        part_opened = report.opened;
        stage_joined = joined_now();
        if (ckpt.has_global) {
            global_holder.emplace(GlobalPlan{ckpt.global_guide, ckpt.global_report});
            setup.search.guide = &global_holder->guide;
        }
        if (ckpt.has_congestion) {
            if (ckpt.tolls.size() != board.nets.size()) {
                throw RouteError("route checkpoint: tolls count mismatch");
            }
            tolls = ckpt.tolls;
            congestion = ckpt.congestion;
        }
        if (ckpt.has_keeper && ckpt.settled.size() == settled.size()) {
            settled = ckpt.settled;
        }
        if (ckpt.stage == RouteStage::stubs) {
            setup.search.lanes = ckpt.lanes;
        } else if (ckpt.stage >= RouteStage::pairs) {
            if (ckpt.stage == RouteStage::pairs) setup.search.lanes = ckpt.lanes;
            else setup.search.lanes.clear();
            init_active_lanes(ckpt.lanes);
        }
        start_stage = ckpt.stage;
        if (stated.reopen_negotiate && start_stage >= RouteStage::negotiate && start_stage < RouteStage::complete) {
            start_stage = RouteStage::first_pass;
            for (State& st : states) st.through.reset();
        }
        loaded_ckpt = std::move(ckpt);
    } else if (stated.cleanup_only) {
        std::map<int, std::size_t> by_net;
        for (std::size_t idx = 0; idx < states.size(); ++idx) by_net[states[idx].job.net] = idx;
        for (std::size_t id = board.fixed.size(); id < world.size(); ++id) {
            if (!world.present(id)) continue;
            const auto found = by_net.find(world.item(id).net);
            if (found != by_net.end()) states[found->second].items.push_back(id);
        }
        for (State& state : states) {
            state.resumed = !state.items.empty();
            state.outcome.net = state.job.net;
            if (state.job.plane) {
                state.outcome.links = state.job.terminals.size();
                state.outcome.joined = 0;
                for (std::size_t t = 0; t < state.job.terminals.size(); ++t) {
                    bool ok = false;
                    if (t < state.job.planted.size() && state.job.planted[t]) {
                        ok = true;
                    } else if (!state.job.terminals[t].items.empty()) {
                        const std::vector<std::size_t> reach = copper_from(world, state.job.net, state.job.terminals[t].items);
                        for (const std::size_t rid : reach) {
                            if (world.present(rid) && stands_in_own_plane(board, world.item(rid))) {
                                ok = true;
                                break;
                            }
                        }
                    }
                    if (t < state.done.size()) state.done[t] = ok ? 1 : 0;
                    if (ok) ++state.outcome.joined;
                }
            } else {
                state.outcome.links = state.job.terminals.empty() ? 0 : state.job.terminals.size() - 1;
                std::size_t components = 0;
                std::vector<char> seen_term(state.job.terminals.size(), 0);
                for (std::size_t t = 0; t < state.job.terminals.size(); ++t) {
                    if (seen_term[t]) continue;
                    ++components;
                    std::vector<std::size_t> queue = state.job.terminals[t].items;
                    std::unordered_set<std::size_t> seen_ids(queue.begin(), queue.end());
                    for (std::size_t q = 0; q < queue.size(); ++q) {
                        world.each_meeting(world.item(queue[q]), [&](std::size_t id) {
                            if (world.item(id).net != state.job.net || !seen_ids.insert(id).second) return;
                            queue.push_back(id);
                        });
                    }
                    for (std::size_t u = t; u < state.job.terminals.size(); ++u) {
                        if (!seen_term[u] && !state.job.terminals[u].items.empty() &&
                            seen_ids.count(state.job.terminals[u].items.front()) != 0) {
                            seen_term[u] = 1;
                        }
                    }
                }
                state.outcome.joined = state.job.terminals.size() > components
                    ? std::min(state.outcome.links, state.job.terminals.size() - components)
                    : 0;
            }
            state.outcome.vias = 0;
            state.outcome.length = 0;
            for (const std::size_t id : state.items) {
                if (!world.present(id)) continue;
                const Item& item = world.item(id);
                if (item.kind == ItemKind::via) ++state.outcome.vias;
                else if (item.kind == ItemKind::track && item.shape.count >= 2) {
                    state.outcome.length += length_of(item.shape.core[0], item.shape.core[1]);
                }
            }
        }
        for (std::size_t couple = 0; couple < couples.size(); ++couple) {
            State& one = states[couples[couple].first];
            State& two = states[couples[couple].second];
            if (one.resumed && two.resumed && one.outcome.joined == one.outcome.links && two.outcome.joined == two.outcome.links) {
                settled[couple] = 1;
                ++report.kept_pairs;
                one.coupled = true;
                two.coupled = true;
                report.coupled_nets.push_back(one.job.net);
                report.coupled_nets.push_back(two.job.net);
            }
        }
        report.pairs = couples.size();
        for (const State& state : states) {
            report.resumed += state.items.size();
            report.resumed_nets += state.items.empty() ? 0 : 1;
        }
        fixed = board.fixed.size();
        start_stage = RouteStage::pre_cleanup;
    } else if (setup.resume || setup.negotiable_rails) {
        std::set<int> planned_track_nets;
        for (std::size_t id = board.fixed.size(); id < world.size(); ++id) {
            if (world.present(id) && world.item(id).owner == planned_track) {
                planned_track_nets.insert(world.item(id).net);
            }
        }
        resumed = resume(world, states);
        mark_whole_resumed_couples();
        for (State& st : states) {
            if (planned_track_nets.count(st.job.net) != 0 && !st.items.empty()) {
                st.planned_rail = true;
            }
        }
        tell("resumed " + std::to_string(resumed.kept.size()) + " items of copper, lifted " + std::to_string(resumed.lifted.size()) + " nets");
    }
    std::optional<Keeper> keeper_holder;
    if (start_stage < RouteStage::pairs) {
        keeper_holder.emplace(world, states, setup.search);
        if (loaded_ckpt && loaded_ckpt->has_keeper) {
            std::vector<Keep>& dst_keeps = keeper_holder->mutable_keeps();
            if (dst_keeps.size() != loaded_ckpt->keeper_keeps.size()) {
                throw RouteError("route checkpoint: keeper keep count mismatch");
            }
            for (std::size_t i = 0; i < dst_keeps.size(); ++i) {
                const CheckpointKeep& ck = loaded_ckpt->keeper_keeps[i];
                if (dst_keeps[i].state != ck.state_idx || dst_keeps[i].terminal != ck.terminal_idx) {
                    throw RouteError("route checkpoint: keeper keep key mismatch");
                }
                dst_keeps[i].probed = ck.probed;
                dst_keeps[i].witness = ck.witness;
                dst_keeps[i].reach = ck.reach;
                dst_keeps[i].exhausted_probes = ck.exhausted_probes;
            }
            keeper_holder->held = loaded_ckpt->keeper_held;
            keeper_holder->opened = loaded_ckpt->keeper_opened;
            keeper_holder->notes = loaded_ckpt->keeper_notes;
        }
    }
    const auto save_stage_checkpoint = [&](RouteStage stage_id) {
        RouteCheckpoint ckpt;
        ckpt.stage = stage_id;
        ckpt.order = stated.order;
        ckpt.board_fixed_count = board.fixed.size();
        ckpt.board_nets_count = board.nets.size();
        ckpt.board_layers_count = board.rules.layers.size();
        std::unordered_map<std::size_t, std::size_t> id_map;
        const std::size_t watermark = (stage_id == RouteStage::stubs) ? world.size() : std::min(fixed, world.size());
        for (std::size_t old_id = board.fixed.size(); old_id < watermark; ++old_id) {
            if (!world.present(old_id)) continue;
            const std::size_t new_id = board.fixed.size() + ckpt.items.size();
            id_map[old_id] = new_id;
            ckpt.items.push_back(world.item(old_id));
        }
        ckpt.fixed_watermark = board.fixed.size() + ckpt.items.size();
        for (std::size_t old_id = watermark; old_id < world.size(); ++old_id) {
            if (!world.present(old_id)) continue;
            const std::size_t new_id = board.fixed.size() + ckpt.items.size();
            id_map[old_id] = new_id;
            ckpt.items.push_back(world.item(old_id));
        }
        const auto remap_vec = [&](const std::vector<std::size_t>& src) {
            std::vector<std::size_t> out;
            out.reserve(src.size());
            for (const std::size_t id : src) {
                if (id < board.fixed.size()) {
                    out.push_back(id);
                } else {
                    const auto it = id_map.find(id);
                    if (it != id_map.end()) out.push_back(it->second);
                }
            }
            return out;
        };
        const auto remap_lane = [&](Lane lane) {
            if (lane.stub >= board.fixed.size()) {
                const auto it = id_map.find(lane.stub);
                lane.stub = it != id_map.end() ? it->second : std::numeric_limits<std::size_t>::max();
            }
            return lane;
        };
        ckpt.states.reserve(states.size());
        for (const State& st : states) {
            CheckpointState cs;
            cs.net = st.job.net;
            cs.net_name = board.nets[static_cast<std::size_t>(st.job.net)].name;
            cs.term_count = st.job.terminals.size();
            cs.items = remap_vec(st.items);
            cs.done = st.done;
            cs.outcome = st.outcome;
            cs.walls = st.walls;
            cs.crossing = st.crossing;
            cs.through = st.through;
            cs.through_terminal = st.through_terminal;
            cs.stubs.reserve(st.stubs.size());
            for (const std::vector<std::size_t>& s : st.stubs) cs.stubs.push_back(remap_vec(s));
            cs.coupled = st.coupled;
            cs.tried = st.tried;
            cs.drops.reserve(st.drops.size());
            for (const std::vector<std::size_t>& d : st.drops) cs.drops.push_back(remap_vec(d));
            cs.leans = st.leans;
            cs.wall_items = remap_vec(st.wall_items);
            cs.paths.reserve(st.paths.size());
            for (const State::Laid& lp : st.paths) {
                cs.paths.push_back({remap_vec(lp.items), lp.length, lp.vias, lp.coupled, remap_vec(lp.trunk_items)});
            }
            cs.sensed.reserve(st.sensed.size());
            for (const std::vector<std::size_t>& s : st.sensed) cs.sensed.push_back(remap_vec(s));
            cs.held = st.held;
            cs.resumed = st.resumed;
            cs.planned_rail = st.planned_rail;
            cs.kelvin_coupled = st.kelvin_coupled;
            cs.sensed_length = st.sensed_length;
            cs.sensed_vias = st.sensed_vias;
            ckpt.states.push_back(std::move(cs));
        }
        const std::vector<Lane>& src_lanes = (stage_id == RouteStage::stubs) ? setup.search.lanes : all_lanes;
        ckpt.lanes.reserve(src_lanes.size());
        for (const Lane& lane : src_lanes) ckpt.lanes.push_back(remap_lane(lane));
        if (stage_id == RouteStage::stubs && keeper_holder.has_value()) {
            ckpt.has_keeper = true;
            const std::vector<Keep>& ks = keeper_holder->keeps();
            ckpt.keeper_keeps.reserve(ks.size());
            for (const Keep& k : ks) {
                ckpt.keeper_keeps.push_back({k.state, k.terminal, k.probed, k.witness, k.reach, k.exhausted_probes});
            }
            ckpt.keeper_held = keeper_holder->held;
            ckpt.keeper_opened = keeper_holder->opened;
            ckpt.keeper_notes = keeper_holder->notes;
            ckpt.settled = settled;
        }
        if (stage_id >= RouteStage::pairs && global_holder.has_value()) {
            ckpt.has_global = true;
            ckpt.global_guide = global_holder->guide;
            ckpt.global_report = global_holder->report;
        }
        if (stage_id == RouteStage::negotiate) {
            ckpt.has_congestion = true;
            ckpt.tolls = tolls;
            ckpt.congestion = congestion;
        }
        ckpt.report = report;
        ckpt.report.sensed = remap_vec(ckpt.report.sensed);
        for (TerminalState& ts : ckpt.report.terminals) ts.stub = remap_vec(ts.stub);
        for (Lane& lane : ckpt.report.lanes) lane = remap_lane(lane);
        save_route_checkpoint(stated.checkpoint_out, ckpt);
    };
    const auto finish_report = [&](bool mutate_states) -> RunReport {
        RunReport out = mutate_states ? RunReport{} : report;
        RunReport& dst = mutate_states ? report : out;
        for (State& state : states) {
            Nm least = 0;
            const auto scan_width = [&](const std::vector<std::size_t>& ids) {
                for (const std::size_t id : ids) {
                    if (!world.present(id)) continue;
                    const Item& item = world.item(id);
                    if (item.kind != ItemKind::track || item.sense) continue;
                    const Nm w = 2 * item.shape.radius;
                    if (w > 0 && (least == 0 || w < least)) least = w;
                }
            };
            scan_width(state.items);
            for (const std::vector<std::size_t>& stub : state.stubs) scan_width(stub);
            for (const std::vector<std::size_t>& drop : state.drops) scan_width(drop);
            for (const State::Laid& laid : state.paths) scan_width(laid.items);
            NetOutcome outcome = state.outcome;
            if (outcome.net == no_net) {
                outcome.net = state.job.net;
                outcome.links = state.job.plane ? state.job.terminals.size()
                    : (state.job.terminals.empty() ? 0 : state.job.terminals.size() - 1);
            }
            outcome.least_width = least;
            if (mutate_states) state.outcome.least_width = least;
            dst.links += outcome.links;
            dst.joined += outcome.joined;
            dst.vias += outcome.vias;
            dst.length += outcome.length;
            dst.nets.push_back(outcome);
            if (outcome.joined < outcome.links) dst.nets.back().failure += state.tried;
        }
        return dst;
    };
    const std::size_t before_stubs = (start_stage < RouteStage::stubs && setup.senses_alone) ? world.mark() : 0;
    const std::vector<State> states_before_stubs = (start_stage < RouteStage::stubs && setup.senses_alone) ? states : std::vector<State>{};
    if (start_stage < RouteStage::stubs) {
        const Stubs stubs = lay_stubs(world, states, setup.search.lanes, setup.search, paired, *keeper_holder, !stated.only.empty());
        tell("exit stubs " + std::to_string(stubs.laid));
        part("exit stubs");
        report.stubs = stubs.laid;
        report.inward = stubs.inward;
        report.drilled_stubs = stubs.drilled;
        report.pairs = couples.size();
    }
    if (stated.stop_after == RouteStage::stubs) {
        if (!stated.checkpoint_out.empty()) save_stage_checkpoint(RouteStage::stubs);
        return finish_report(false);
    }
    if (start_stage < RouteStage::pairs) {
        Keeper& keeper = *keeper_holder;
        report.guarded = guard_straddled(world, states, couples, setup.search, keeper);
    const std::vector<PairBridge> couple_bridges = bridge_redundant_pair_pads(world, states, couples, settled, setup.search, keeper, report.opened);
    const auto exit_tip_of = [&](bool is_first, std::size_t couple_idx, std::size_t term) -> std::optional<Point> {
        const auto& tips = is_first ? couple_bridges[couple_idx].first_exit_tip : couple_bridges[couple_idx].second_exit_tip;
        const auto it = tips.find(term);
        return it == tips.end() ? std::nullopt : std::optional<Point>{it->second};
    };
    const auto end_items = [&](const State& state, std::size_t terminal, bool is_first, std::size_t couple_idx) {
        const PairBridge& bridge = couple_bridges[couple_idx];
        const auto& groups = is_first ? bridge.first_groups : bridge.second_groups;
        const auto& copper = is_first ? bridge.first_copper : bridge.second_copper;
        const auto git = groups.find(terminal);
        if (git == groups.end()) return with_stubs(state, terminal);
        std::vector<std::size_t> items;
        for (const std::size_t member : git->second) {
            items.insert(items.end(), state.job.terminals[member].items.begin(), state.job.terminals[member].items.end());
            items.insert(items.end(), state.stubs[member].begin(), state.stubs[member].end());
        }
        const auto cit = copper.find(terminal);
        if (cit != copper.end()) items.insert(items.end(), cit->second.begin(), cit->second.end());
        return items;
    };
    std::vector<std::vector<PairSpan>> couple_spans(couples.size());
    for (std::size_t couple = 0; couple < couples.size(); ++couple)
        couple_spans[couple] = pair_spans(board, states[couples[couple].first].job, states[couples[couple].second].job, &couple_bridges[couple]);
    std::optional<GlobalPlan> pair_global;
    if (!couples.empty() && !setup.drops_alone) {
        std::vector<GlobalNet> pair_nets;
        for (std::size_t couple = 0; couple < couples.size(); ++couple) {
            if (settled[couple]) continue;
            const State& one = states[couples[couple].first];
            const State& two = states[couples[couple].second];
            const Net& net_info = board.nets[static_cast<std::size_t>(one.job.net)];
            const NetClass& nc = board.rules.classes[net_info.net_class];
            const Nm pair_w = nc.pair_width > 0 ? 2 * nc.pair_width + nc.pair_gap : 2 * nc.track;
            GlobalNet entry{one.job.net, false, {}, pair_w, nc.clearance, 2, net_info.bound};
            for (const PairSpan& span : couple_spans[couple]) {
                const auto push_mid = [&](std::size_t f_idx, std::size_t s_idx) {
                    const Item& f_pad = world.item(one.job.terminals[f_idx].items.front());
                    const Item& s_pad = world.item(two.job.terminals[s_idx].items.front());
                    const std::optional<Point> f_tip = exit_tip_of(true, couple, f_idx);
                    const std::optional<Point> s_tip = exit_tip_of(false, couple, s_idx);
                    const Point fc = f_tip ? *f_tip : one.job.terminals[f_idx].centre;
                    const Point sc = s_tip ? *s_tip : two.job.terminals[s_idx].centre;
                    const Point mid{(fc.x + sc.x) / 2, (fc.y + sc.y) / 2};
                    const std::size_t lo = std::max(f_pad.first, s_pad.first), hi = std::min(f_pad.last, s_pad.last);
                    if (lo <= hi) entry.pins.push_back({mid, lo, hi});
                };
                push_mid(span.near_first, span.near_second);
                push_mid(span.far_first, span.far_second);
            }
            if (entry.pins.size() >= 2) pair_nets.push_back(std::move(entry));
        }
        if (!pair_nets.empty()) pair_global = plan_global(world, pair_nets, setup.search.via);
    }
    struct CoupleMade {
        std::vector<PairResult> spans;
        std::size_t coupled_spans = 0;
        bool all_coupled = false;
    };
    std::vector<char> solo_failed(couples.size(), 0);
    std::set<std::pair<std::size_t, std::size_t>> solo_span_failed;
    const std::size_t spec_budget = std::max<std::size_t>(
        static_cast<std::size_t>(constants::budget_floor.value),
        static_cast<std::size_t>(constants::search_budget.value) / static_cast<std::size_t>(constants::pair_retry_budget_div.value));
    const auto lay_pairs = [&](const std::vector<std::size_t>& order, bool first_round) {
        std::vector<CoupleMade> made(couples.size());
        for (std::size_t order_index = 0; order_index < order.size(); ++order_index) {
            const auto pair_started = std::chrono::steady_clock::now();
            const std::size_t couple = order[order_index];
            const std::size_t one_idx = couples[couple].first, two_idx = couples[couple].second;
            State& one = states[one_idx];
            State& two = states[two_idx];
            const std::vector<PairSpan>& spans = couple_spans[couple];
            CoupleMade& entry = made[couple];
            entry.spans.resize(spans.size());
            std::vector<std::size_t> trunk_first, trunk_second;
            std::set<std::size_t> trunk_first_terms, trunk_second_terms;
            const Nm skew_most = board.skew_of(one.job.net, two.job.net);
            double cum_skew = 0.0;
            for (std::size_t slot = 0; slot < spans.size(); ++slot) {
                const PairSpan& span = spans[slot];
                const bool flip_span = slot > 0 && trunk_first_terms.count(span.far_first) != 0 && trunk_first_terms.count(span.near_first) == 0;
                const std::size_t nf = flip_span ? span.far_first : span.near_first;
                const std::size_t ns = flip_span ? span.far_second : span.near_second;
                const std::size_t ff = flip_span ? span.near_first : span.far_first;
                const std::size_t fs = flip_span ? span.near_second : span.far_second;
                const std::optional<Point> nf_tip = exit_tip_of(true, couple, nf);
                const std::optional<Point> ns_tip = exit_tip_of(false, couple, ns);
                const std::optional<Point> ff_tip = exit_tip_of(true, couple, ff);
                const std::optional<Point> fs_tip = exit_tip_of(false, couple, fs);
                const Point nf_pt = nf_tip ? *nf_tip : one.job.terminals[nf].centre;
                const Point ns_pt = ns_tip ? *ns_tip : two.job.terminals[ns].centre;
                const Point ff_pt = ff_tip ? *ff_tip : one.job.terminals[ff].centre;
                const Point fs_pt = fs_tip ? *fs_tip : two.job.terminals[fs].centre;
                const Point near_mid{(nf_pt.x + ns_pt.x) / 2, (nf_pt.y + ns_pt.y) / 2};
                const Point far_mid{(ff_pt.x + fs_pt.x) / 2, (ff_pt.y + fs_pt.y) / 2};
                const double span_dist = length_of(near_mid, far_mid);
                struct TipCombo {
                    std::optional<Point> nf_tip, ns_tip, ff_tip, fs_tip;
                };
                std::vector<TipCombo> tip_combos{{nf_tip, ns_tip, ff_tip, fs_tip}};
                {
                    const auto& alts_map = couple_bridges[couple].alt_tips;
                    std::vector<std::pair<std::optional<Point>, std::optional<Point>>> near_opts{{nf_tip, ns_tip}};
                    if (const auto nit = alts_map.find({nf, ns}); nit != alts_map.end())
                        for (const auto& [p1, p2] : nit->second)
                            if (!nf_tip || !ns_tip || !(*nf_tip == p1 && *ns_tip == p2)) near_opts.emplace_back(p1, p2);
                    std::vector<std::pair<std::optional<Point>, std::optional<Point>>> far_opts{{ff_tip, fs_tip}};
                    if (const auto fit = alts_map.find({ff, fs}); fit != alts_map.end())
                        for (const auto& [p1, p2] : fit->second)
                            if (!ff_tip || !fs_tip || !(*ff_tip == p1 && *fs_tip == p2)) far_opts.emplace_back(p1, p2);
                    const std::size_t max_alt_tips = static_cast<std::size_t>(constants::pair_alt_tip_cap.value);
                    for (std::size_t ni = 0; ni < near_opts.size() && tip_combos.size() <= max_alt_tips; ++ni)
                        for (std::size_t fi = 0; fi < far_opts.size() && tip_combos.size() <= max_alt_tips; ++fi) {
                            if (ni == 0 && fi == 0) continue;
                            tip_combos.push_back({near_opts[ni].first, near_opts[ni].second, far_opts[fi].first, far_opts[fi].second});
                        }
                }
                const auto make_pair_ends = [&](const TipCombo& tc) {
                    PairEnds pe;
                    pe.near_first = end_items(one, nf, true, couple);
                    pe.near_second = end_items(two, ns, false, couple);
                    pe.far_first = end_items(one, ff, true, couple);
                    pe.far_second = end_items(two, fs, false, couple);
                    pe.near_first_tip = tc.nf_tip;
                    pe.near_second_tip = tc.ns_tip;
                    pe.far_first_tip = tc.ff_tip;
                    pe.far_second_tip = tc.fs_tip;
                    pe.prior_skew = cum_skew;
                    if (skew_most > 0) pe.skew_limit = std::max<Nm>(1, skew_most / static_cast<Nm>(spans.size() - slot));
                    pe.count_near_copper = (slot == 0);
                    return pe;
                };
                const bool span_solo_failed = solo_failed[couple] != 0 || solo_span_failed.count({couple, slot}) != 0;
                SearchSetup pair_setup = setup.search;
                if (pair_global) pair_setup.guide = &pair_global->guide;
                if (span_solo_failed) pair_setup.budget = std::min(pair_setup.budget, spec_budget);
                keeper.lay(world, [&]() -> std::vector<std::size_t> {
                    entry.spans[slot] = route_pair(world, pair_setup, one.job.net, two.job.net, make_pair_ends(tip_combos.front()));
                    report.opened += entry.spans[slot].opened;
                    std::vector<std::size_t> laid = entry.spans[slot].first_items;
                    laid.insert(laid.end(), entry.spans[slot].second_items.begin(), entry.spans[slot].second_items.end());
                    return laid;
                });
                if (!entry.spans[slot].coupled && spans.size() > 1 && entry.coupled_spans > 0 && span_dist <= constants::pair_tap_span.value) {
                    const bool far_is_new = trunk_first_terms.count(span.far_first) == 0 && trunk_second_terms.count(span.far_second) == 0;
                    const bool near_is_new = trunk_first_terms.count(span.near_first) == 0 && trunk_second_terms.count(span.near_second) == 0;
                    if (far_is_new != near_is_new) {
                        const std::size_t tap_first_t = far_is_new ? span.far_first : span.near_first;
                        const std::size_t tap_second_t = far_is_new ? span.far_second : span.near_second;
                        const std::size_t anchor_first_t = far_is_new ? span.near_first : span.far_first;
                        const std::size_t anchor_second_t = far_is_new ? span.near_second : span.far_second;
                        std::vector<std::size_t> goal_first = end_items(one, anchor_first_t, true, couple);
                        goal_first.insert(goal_first.end(), trunk_first.begin(), trunk_first.end());
                        std::vector<std::size_t> goal_second = end_items(two, anchor_second_t, false, couple);
                        goal_second.insert(goal_second.end(), trunk_second.begin(), trunk_second.end());
                        SearchSetup tap_setup = setup.search;
                        tap_setup.budget = std::min(tap_setup.budget, spec_budget);
                        tap_setup.margin = std::min(tap_setup.margin, static_cast<Nm>(constants::breakout_reach.value));
                        tap_setup.margin_rounds = 1;
                        tap_setup.lanes.erase(std::remove_if(tap_setup.lanes.begin(), tap_setup.lanes.end(),
                                                             [&](const Lane& lane) { return lane.net == one.job.net || lane.net == two.job.net; }),
                                              tap_setup.lanes.end());
                        PairResult tap_res;
                        keeper.lay(world, [&]() -> std::vector<std::size_t> {
                            tap_res = {};
                            const auto try_tap = [&](bool swap) -> PairResult {
                                PairResult res;
                                const std::size_t tap_mark = world.mark();
                                const auto lay_leg = [&](int net, const std::vector<std::size_t>& src, const std::vector<std::size_t>& dst,
                                                         std::vector<std::size_t>& out_items, double& out_len, std::size_t& out_vias) {
                                    const SearchResult found = find_path(world, tap_setup, net, src, dst);
                                    res.opened += found.opened;
                                    if (!found.path || found.path->length > constants::breakout_reach.value) return false;
                                    for (const Item& item : found.path->items) {
                                        if (item.kind == ItemKind::via && !world.pours_admit(item)) return false;
                                        if (world.conflict(item)) return false;
                                        out_items.push_back(world.add(item));
                                    }
                                    out_len = found.path->length;
                                    out_vias = found.path->vias;
                                    return true;
                                };
                                std::size_t v1 = 0, v2 = 0;
                                const bool ok = swap
                                    ? (lay_leg(two.job.net, end_items(two, tap_second_t, false, couple), goal_second, res.second_items, res.second_length, v2) &&
                                       lay_leg(one.job.net, end_items(one, tap_first_t, true, couple), goal_first, res.first_items, res.first_length, v1))
                                    : (lay_leg(one.job.net, end_items(one, tap_first_t, true, couple), goal_first, res.first_items, res.first_length, v1) &&
                                       lay_leg(two.job.net, end_items(two, tap_second_t, false, couple), goal_second, res.second_items, res.second_length, v2));
                                if (!ok) {
                                    world.rollback(tap_mark);
                                    res.first_items.clear();
                                    res.second_items.clear();
                                    return res;
                                }
                                res.coupled = true;
                                res.loose_length = res.first_length + res.second_length;
                                res.vias = std::max(v1, v2);
                                return res;
                            };
                            const std::size_t best_mark = world.mark();
                            const PairResult direct = try_tap(false);
                            std::vector<Item> direct_f, direct_s;
                            if (direct.coupled) {
                                for (const std::size_t id : direct.first_items) direct_f.push_back(world.item(id));
                                for (const std::size_t id : direct.second_items) direct_s.push_back(world.item(id));
                            }
                            world.rollback(best_mark);
                            const PairResult swapped = try_tap(true);
                            std::vector<Item> swapped_f, swapped_s;
                            if (swapped.coupled) {
                                for (const std::size_t id : swapped.first_items) swapped_f.push_back(world.item(id));
                                for (const std::size_t id : swapped.second_items) swapped_s.push_back(world.item(id));
                            }
                            world.rollback(best_mark);
                            report.opened += direct.opened + swapped.opened;
                            const bool pick_swapped = swapped.coupled && (!direct.coupled || std::abs(swapped.first_length - swapped.second_length) < std::abs(direct.first_length - direct.second_length));
                            if (direct.coupled || swapped.coupled) {
                                PairResult chosen = pick_swapped ? swapped : direct;
                                const std::vector<Item>& f_src = pick_swapped ? swapped_f : direct_f;
                                const std::vector<Item>& s_src = pick_swapped ? swapped_s : direct_s;
                                chosen.first_items.clear();
                                chosen.second_items.clear();
                                for (const Item& item : f_src) chosen.first_items.push_back(world.add(item));
                                for (const Item& item : s_src) chosen.second_items.push_back(world.add(item));
                                tap_res = std::move(chosen);
                            }
                            std::vector<std::size_t> laid = tap_res.first_items;
                            laid.insert(laid.end(), tap_res.second_items.begin(), tap_res.second_items.end());
                            return laid;
                        });
                        if (tap_res.coupled) entry.spans[slot] = std::move(tap_res);
                    }
                }
                if (!entry.spans[slot].coupled && tip_combos.size() > 1) {
                    SearchSetup alt_setup = pair_setup;
                    alt_setup.budget = std::min(alt_setup.budget, spec_budget);
                    for (std::size_t tc_idx = 1; tc_idx < tip_combos.size() && !entry.spans[slot].coupled; ++tc_idx) {
                        PairResult alt_res;
                        keeper.lay(world, [&]() -> std::vector<std::size_t> {
                            alt_res = route_pair(world, alt_setup, one.job.net, two.job.net, make_pair_ends(tip_combos[tc_idx]));
                            report.opened += alt_res.opened;
                            std::vector<std::size_t> laid = alt_res.first_items;
                            laid.insert(laid.end(), alt_res.second_items.begin(), alt_res.second_items.end());
                            return laid;
                        });
                        if (alt_res.coupled) entry.spans[slot] = std::move(alt_res);
                    }
                }
                if (!span_solo_failed) {
                    struct YieldStub {
                        std::size_t state_idx = 0, term_idx = 0;
                        double dist = 0;
                        bool is_drop = false;
                    };
                    const auto collect_non_pair_yields = [&](const std::vector<Point>& hop_vias) {
                        std::optional<Box> corridor;
                        for (const Point& c : hop_vias) {
                            const Box b{c.x, c.y, c.x, c.y};
                            corridor = corridor ? layout::united(*corridor, b) : b;
                        }
                        const Box direct_box{std::min(near_mid.x, far_mid.x), std::min(near_mid.y, far_mid.y),
                                             std::max(near_mid.x, far_mid.x), std::max(near_mid.y, far_mid.y)};
                        corridor = corridor ? layout::united(*corridor, direct_box) : direct_box;
                        const Box search_box = layout::grown(*corridor, static_cast<Nm>(constants::pair_reach.value));
                        std::vector<YieldStub> found;
                        for (std::size_t s = 0; s < states.size(); ++s) {
                            if (paired.count(states[s].job.net) != 0) continue;
                            for (std::size_t t = 0; t < states[s].job.terminals.size(); ++t) {
                                if (t < states[s].taps.size() && !states[s].taps[t].empty()) continue;
                                const bool plane_drop = states[s].job.plane && t < states[s].done.size() && states[s].done[t] != 0 &&
                                                        t < states[s].drops.size() && !states[s].drops[t].empty() &&
                                                        (states[s].held.empty() || !states[s].held[t]);
                                const bool has_stub = !plane_drop && t < states[s].stubs.size() && !states[s].stubs[t].empty() &&
                                                      !(states[s].job.plane && t < states[s].done.size() && states[s].done[t] != 0);
                                if (!plane_drop && !has_stub) continue;
                                const std::vector<std::size_t>& yield_ids = plane_drop ? states[s].drops[t] : states[s].stubs[t];
                                std::optional<Box> sbox;
                                bool all_live = true;
                                for (const std::size_t sid : yield_ids) {
                                    if (sid < board.fixed.size() || !world.present(sid)) {
                                        all_live = false;
                                        break;
                                    }
                                    const Box b = world.item(sid).shape.bound();
                                    sbox = sbox ? layout::united(*sbox, b) : b;
                                }
                                if (!all_live || !sbox) continue;
                                bool hits = layout::overlaps(*sbox, search_box);
                                if (!hits && !plane_drop) {
                                    for (const Lane& lane : setup.search.lanes)
                                        if (std::find(yield_ids.begin(), yield_ids.end(), lane.stub) != yield_ids.end() &&
                                            layout::overlaps(lane.box, search_box)) {
                                            hits = true;
                                            break;
                                        }
                                }
                                if (!hits) continue;
                                const Point sc{(sbox->x0 + sbox->x1) / 2, (sbox->y0 + sbox->y1) / 2};
                                double dist = segment_distance(sc, near_mid, far_mid);
                                if (!hop_vias.empty()) {
                                    dist = length_of(sc, hop_vias.front());
                                    for (const Point& vp : hop_vias) dist = std::min(dist, length_of(sc, vp));
                                }
                                found.push_back({s, t, dist, plane_drop});
                            }
                        }
                        std::sort(found.begin(), found.end(), [](const YieldStub& a, const YieldStub& b) {
                            if (a.dist != b.dist) return a.dist < b.dist;
                            if (a.state_idx != b.state_idx) return a.state_idx < b.state_idx;
                            return a.term_idx < b.term_idx;
                        });
                        const std::size_t yield_cap = static_cast<std::size_t>(constants::pair_stub_yield_cap.value);
                        if (found.size() > yield_cap) found.resize(yield_cap);
                        return found;
                    };
                    const auto lift_non_pair_yields = [&](const std::vector<YieldStub>& cands, std::set<std::size_t>& lifted_ids,
                                                          std::map<std::size_t, State>& saved_states) {
                        for (const YieldStub& cand : cands) {
                            saved_states.emplace(cand.state_idx, states[cand.state_idx]);
                            State& st = states[cand.state_idx];
                            if (cand.is_drop) {
                                std::set<std::size_t> drop_set(st.drops[cand.term_idx].begin(), st.drops[cand.term_idx].end());
                                std::size_t drop_vias = 0;
                                for (const std::size_t sid : st.drops[cand.term_idx]) {
                                    lifted_ids.insert(sid);
                                    if (world.present(sid)) {
                                        if (world.item(sid).kind == ItemKind::via) ++drop_vias;
                                        world.remove(sid);
                                    }
                                }
                                st.items.erase(std::remove_if(st.items.begin(), st.items.end(), [&](std::size_t id) { return drop_set.count(id) != 0; }), st.items.end());
                                st.drops[cand.term_idx].clear();
                                st.done[cand.term_idx] = 0;
                                if (cand.term_idx < st.leans.size()) st.leans[cand.term_idx] = 0;
                                if (st.outcome.joined > 0) --st.outcome.joined;
                                st.outcome.vias = st.outcome.vias >= drop_vias ? st.outcome.vias - drop_vias : 0;
                            } else {
                                for (const std::size_t sid : st.stubs[cand.term_idx]) {
                                    lifted_ids.insert(sid);
                                    if (world.present(sid)) world.remove(sid);
                                }
                                st.stubs[cand.term_idx].clear();
                            }
                            keeper.invalidate(cand.state_idx, cand.term_idx);
                        }
                    };
                    const auto collect_own_stubs = [&]() {
                        std::vector<std::tuple<std::size_t, std::size_t, std::vector<std::size_t>>> own_lifted;
                        std::set<std::pair<std::size_t, std::size_t>> seen_own;
                        const auto collect_own = [&](std::size_t st_idx, std::size_t term, bool is_first) {
                            const std::set<std::size_t>& routed_terms = is_first ? trunk_first_terms : trunk_second_terms;
                            if (routed_terms.count(term) != 0) return;
                            const auto& groups = is_first ? couple_bridges[couple].first_groups : couple_bridges[couple].second_groups;
                            const auto git = groups.find(term);
                            const std::vector<std::size_t> members = git != groups.end() ? git->second : std::vector<std::size_t>{term};
                            for (const std::size_t m : members)
                                if (routed_terms.count(m) == 0 && m < states[st_idx].stubs.size() && !states[st_idx].stubs[m].empty() && seen_own.insert({st_idx, m}).second)
                                    own_lifted.emplace_back(st_idx, m, states[st_idx].stubs[m]);
                        };
                        collect_own(one_idx, span.near_first, true);
                        collect_own(one_idx, span.far_first, true);
                        collect_own(two_idx, span.near_second, false);
                        collect_own(two_idx, span.far_second, false);
                        return own_lifted;
                    };
                    const PairResult& orig = entry.spans[slot];
                    const Item& n1 = world.item(one.job.terminals[span.near_first].items.front());
                    const Item& n2 = world.item(two.job.terminals[span.near_second].items.front());
                    const Item& f1 = world.item(one.job.terminals[span.far_first].items.front());
                    const Item& f2 = world.item(two.job.terminals[span.far_second].items.front());
                    bool shared_layer = false;
                    for (std::size_t on = std::max({n1.first, n2.first, f1.first, f2.first});
                         on <= std::min({n1.last, n2.last, f1.last, f2.last}); ++on) {
                        if (board.rules.layers[on].kind == LayerKind::signal && board.routable(one.job.net, on)) {
                            shared_layer = true;
                            break;
                        }
                    }
                    bool non_pair_yield_exhausted = false;
                    bool own_yield_exhausted = false;
                    const bool avoid_vias = orig.coupled && orig.vias >= 2;
                    if ((first_round && shared_layer && avoid_vias) || !orig.coupled) {
                        std::vector<Point> hop_vias;
                        if (avoid_vias) {
                            for (const std::vector<std::size_t>* group : {&orig.first_items, &orig.second_items})
                                for (const std::size_t id : *group)
                                    if (world.present(id) && world.item(id).kind == ItemKind::via)
                                        hop_vias.push_back(world.item(id).shape.core[0]);
                        }
                        const std::vector<YieldStub> candidates = collect_non_pair_yields(hop_vias);
                        if (!candidates.empty()) {
                            const std::size_t retry_mark = world.mark();
                            for (const std::size_t id : orig.first_items)
                                if (world.present(id)) world.remove(id);
                            for (const std::size_t id : orig.second_items)
                                if (world.present(id)) world.remove(id);
                            std::set<std::size_t> lifted_stub_ids;
                            std::map<std::size_t, State> saved_states;
                            lift_non_pair_yields(candidates, lifted_stub_ids, saved_states);
                            SearchSetup retry_setup = pair_setup;
                            retry_setup.budget = std::min(retry_setup.budget, avoid_vias ? spec_budget : spec_budget * 2);
                            retry_setup.lanes.erase(
                                std::remove_if(retry_setup.lanes.begin(), retry_setup.lanes.end(),
                                               [&](const Lane& lane) { return lifted_stub_ids.count(lane.stub) != 0; }),
                                retry_setup.lanes.end());
                            PairResult retry;
                            keeper.lay(world, [&]() -> std::vector<std::size_t> {
                                retry = route_pair(world, retry_setup, one.job.net, two.job.net, make_pair_ends(tip_combos.front()));
                                report.opened += retry.opened;
                                std::vector<std::size_t> laid = retry.first_items;
                                laid.insert(laid.end(), retry.second_items.begin(), retry.second_items.end());
                                return laid;
                            });
                            if (retry.coupled && (!orig.coupled || retry.vias < orig.vias)) {
                                entry.spans[slot] = std::move(retry);
                                setup.search.lanes.erase(
                                    std::remove_if(setup.search.lanes.begin(), setup.search.lanes.end(),
                                                   [&](const Lane& lane) { return lifted_stub_ids.count(lane.stub) != 0; }),
                                    setup.search.lanes.end());
                            } else {
                                if (!retry.coupled && (retry.opened >= retry_setup.budget || retry.why.find("budget") != std::string::npos))
                                    non_pair_yield_exhausted = true;
                                world.rollback(retry_mark);
                                for (const auto& [st_idx, prev_st] : saved_states) states[st_idx] = prev_st;
                                for (const YieldStub& cand : candidates) keeper.invalidate(cand.state_idx, cand.term_idx);
                            }
                        }
                    }
                    if (!orig.coupled && (!entry.spans[slot].coupled || (shared_layer && entry.spans[slot].vias >= 2))) {
                        const auto own_lifted = collect_own_stubs();
                        if (!own_lifted.empty()) {
                            const PairResult prev_best = entry.spans[slot];
                            const std::size_t own_mark = world.mark();
                            for (const std::size_t id : prev_best.first_items)
                                if (world.present(id)) world.remove(id);
                            for (const std::size_t id : prev_best.second_items)
                                if (world.present(id)) world.remove(id);
                            std::set<std::size_t> own_stub_ids;
                            for (const auto& [st_idx, term_idx, prev_stub] : own_lifted) {
                                for (const std::size_t sid : prev_stub) {
                                    own_stub_ids.insert(sid);
                                    if (world.present(sid)) world.remove(sid);
                                }
                                states[st_idx].stubs[term_idx].clear();
                                keeper.invalidate(st_idx, term_idx);
                            }
                            SearchSetup own_retry_setup = pair_setup;
                            own_retry_setup.budget = std::min(own_retry_setup.budget, prev_best.coupled ? spec_budget : spec_budget * 2);
                            own_retry_setup.lanes.erase(
                                std::remove_if(own_retry_setup.lanes.begin(), own_retry_setup.lanes.end(),
                                               [&](const Lane& lane) {
                                                   return lane.net == one.job.net || lane.net == two.job.net || own_stub_ids.count(lane.stub) != 0;
                                               }),
                                own_retry_setup.lanes.end());
                            PairResult own_retry;
                            keeper.lay(world, [&]() -> std::vector<std::size_t> {
                                own_retry = route_pair(world, own_retry_setup, one.job.net, two.job.net, make_pair_ends(tip_combos.front()));
                                report.opened += own_retry.opened;
                                std::vector<std::size_t> laid = own_retry.first_items;
                                laid.insert(laid.end(), own_retry.second_items.begin(), own_retry.second_items.end());
                                return laid;
                            });
                            if (own_retry.coupled && (!prev_best.coupled || own_retry.vias < prev_best.vias)) {
                                entry.spans[slot] = std::move(own_retry);
                                setup.search.lanes.erase(
                                    std::remove_if(setup.search.lanes.begin(), setup.search.lanes.end(),
                                                   [&](const Lane& lane) { return own_stub_ids.count(lane.stub) != 0; }),
                                    setup.search.lanes.end());
                            } else {
                                if (!own_retry.coupled && (own_retry.opened >= own_retry_setup.budget || own_retry.why.find("budget") != std::string::npos))
                                    own_yield_exhausted = true;
                                world.rollback(own_mark);
                                for (const auto& [st_idx, term_idx, prev_stub] : own_lifted) {
                                    states[st_idx].stubs[term_idx] = prev_stub;
                                    keeper.invalidate(st_idx, term_idx);
                                }
                            }
                        }
                    }
                    if ((!entry.spans[slot].coupled || (first_round && shared_layer && entry.spans[slot].vias >= 2)) &&
                        !(non_pair_yield_exhausted && own_yield_exhausted)) {
                        const std::vector<YieldStub> comb_non_pair = collect_non_pair_yields({});
                        const auto comb_own = collect_own_stubs();
                        const bool worth_combined = (!comb_non_pair.empty() && !comb_own.empty()) ||
                                                    (!entry.spans[slot].coupled && tip_combos.size() > 1 && (!comb_non_pair.empty() || !comb_own.empty()));
                        if (worth_combined) {
                            const PairResult prev_best = entry.spans[slot];
                            const std::size_t comb_mark = world.mark();
                            for (const std::size_t id : prev_best.first_items)
                                if (world.present(id)) world.remove(id);
                            for (const std::size_t id : prev_best.second_items)
                                if (world.present(id)) world.remove(id);
                            std::set<std::size_t> comb_lifted_ids;
                            std::map<std::size_t, State> comb_saved_states;
                            lift_non_pair_yields(comb_non_pair, comb_lifted_ids, comb_saved_states);
                            for (const auto& [st_idx, term_idx, prev_stub] : comb_own) {
                                for (const std::size_t sid : prev_stub) {
                                    comb_lifted_ids.insert(sid);
                                    if (world.present(sid)) world.remove(sid);
                                }
                                states[st_idx].stubs[term_idx].clear();
                                keeper.invalidate(st_idx, term_idx);
                            }
                            SearchSetup comb_setup = pair_setup;
                            comb_setup.budget = std::min(comb_setup.budget, spec_budget);
                            comb_setup.lanes.erase(
                                std::remove_if(comb_setup.lanes.begin(), comb_setup.lanes.end(),
                                               [&](const Lane& lane) {
                                                   return (!comb_own.empty() && (lane.net == one.job.net || lane.net == two.job.net)) ||
                                                          comb_lifted_ids.count(lane.stub) != 0;
                                               }),
                                comb_setup.lanes.end());
                            const std::size_t comb_tip_limit = prev_best.coupled ? std::size_t{1}
                                                                                 : std::min(tip_combos.size(), static_cast<std::size_t>(constants::pair_comb_tip_cap.value));
                            bool improved = false;
                            for (std::size_t tc_idx = 0; tc_idx < comb_tip_limit; ++tc_idx) {
                                const TipCombo& tc = tip_combos[tc_idx];
                                PairResult comb_retry;
                                keeper.lay(world, [&]() -> std::vector<std::size_t> {
                                    comb_retry = route_pair(world, comb_setup, one.job.net, two.job.net, make_pair_ends(tc));
                                    report.opened += comb_retry.opened;
                                    std::vector<std::size_t> laid = comb_retry.first_items;
                                    laid.insert(laid.end(), comb_retry.second_items.begin(), comb_retry.second_items.end());
                                    return laid;
                                });
                                if (comb_retry.coupled && (!prev_best.coupled || comb_retry.vias < prev_best.vias)) {
                                    entry.spans[slot] = std::move(comb_retry);
                                    setup.search.lanes.erase(
                                        std::remove_if(setup.search.lanes.begin(), setup.search.lanes.end(),
                                                       [&](const Lane& lane) { return comb_lifted_ids.count(lane.stub) != 0; }),
                                        setup.search.lanes.end());
                                    improved = true;
                                    break;
                                }
                            }
                            if (!improved) {
                                world.rollback(comb_mark);
                                for (const auto& [st_idx, prev_st] : comb_saved_states) states[st_idx] = prev_st;
                                for (const YieldStub& cand : comb_non_pair) keeper.invalidate(cand.state_idx, cand.term_idx);
                                for (const auto& [st_idx, term_idx, prev_stub] : comb_own) {
                                    states[st_idx].stubs[term_idx] = prev_stub;
                                    keeper.invalidate(st_idx, term_idx);
                                }
                            }
                        }
                    }
                }
                if (entry.spans[slot].coupled) {
                    ++entry.coupled_spans;
                    cum_skew += entry.spans[slot].first_length - entry.spans[slot].second_length;
                    trunk_first.insert(trunk_first.end(), entry.spans[slot].first_items.begin(), entry.spans[slot].first_items.end());
                    trunk_second.insert(trunk_second.end(), entry.spans[slot].second_items.begin(), entry.spans[slot].second_items.end());
                    trunk_first_terms.insert(span.near_first);
                    trunk_first_terms.insert(span.far_first);
                    trunk_second_terms.insert(span.near_second);
                    trunk_second_terms.insert(span.far_second);
                }
            }
            entry.all_coupled = !spans.empty() && entry.coupled_spans == spans.size();
            if (order_index == 0) {
                if (!spans.empty() && entry.coupled_spans == 0) solo_failed[couple] = 1;
                for (std::size_t slot = 0; slot < spans.size(); ++slot)
                    if (!entry.spans[slot].coupled) solo_span_failed.insert({couple, slot});
            }
            const double pair_dt = std::chrono::duration<double>(std::chrono::steady_clock::now() - pair_started).count();
            if (setup.progress && pair_dt >= 2.0) {
                std::ostringstream line;
                line << std::fixed << std::setprecision(1) << "pair[" << order_index << "] "
                     << board.nets[static_cast<std::size_t>(one.job.net)].name << " coupled=" << entry.coupled_spans
                     << "/" << spans.size() << " (" << pair_dt << "s, opened=" << report.opened << ")";
                tell(line.str());
            }
        }
        return made;
    };
    const auto coupled_in = [](const std::vector<CoupleMade>& made) {
        std::size_t total = 0;
        for (const CoupleMade& entry : made) total += entry.coupled_spans;
        return total;
    };
    std::vector<std::size_t> order;
    std::size_t laying = 0;
    for (std::size_t couple = 0; couple < couples.size(); ++couple)
        if (!settled[couple]) {
            order.push_back(couple);
            laying += couple_spans[couple].size();
        }
    const std::size_t before_pairs = world.mark();
    const std::size_t before_items = world.size();
    std::vector<char> pre_present(before_items, 0);
    for (std::size_t id = 0; id < before_items; ++id) pre_present[id] = world.present(id) ? 1 : 0;
    const std::vector<State> saved_pair_states = states;
    const std::vector<Lane> saved_lanes = setup.search.lanes;
    const auto restore_before_pairs = [&]() {
        world.rollback(before_pairs);
        for (std::size_t s = 0; s < states.size(); ++s) {
            const bool changed = states[s].stubs != saved_pair_states[s].stubs ||
                                 states[s].drops != saved_pair_states[s].drops ||
                                 states[s].done != saved_pair_states[s].done;
            if (changed) {
                for (std::size_t t = 0; t < states[s].job.terminals.size(); ++t) keeper.invalidate(s, t);
            }
        }
        states = saved_pair_states;
        setup.search.lanes = saved_lanes;
    };
    struct BestPairSnapshot {
        std::vector<std::size_t> removed_pre;
        std::vector<std::pair<std::size_t, Item>> added_live;
        std::vector<CoupleMade> made;
        std::vector<State> states;
        std::vector<Lane> lanes;
        std::size_t round = 0;
    };
    const auto capture_snapshot = [&](std::size_t round_idx, const std::vector<CoupleMade>& cur_made) {
        BestPairSnapshot snap;
        for (std::size_t id = 0; id < before_items; ++id) {
            if (pre_present[id] != 0 && !world.present(id)) snap.removed_pre.push_back(id);
        }
        for (std::size_t id = before_items; id < world.size(); ++id) {
            if (world.present(id)) snap.added_live.emplace_back(id, world.item(id));
        }
        snap.made = cur_made;
        snap.states = states;
        snap.lanes = setup.search.lanes;
        snap.round = round_idx;
        return snap;
    };
    std::vector<std::size_t> best_order = order;
    tell("pair_round 0 start (" + std::to_string(order.size()) + " pairs)");
    std::vector<CoupleMade> made = lay_pairs(order, true);
    std::size_t best = coupled_in(made);
    std::size_t best_round = 0;
    std::size_t last_round = 0;
    std::optional<BestPairSnapshot> best_snap;
    tell("pair_round 0 done (" + std::to_string(best) + "/" + std::to_string(laying) + " spans)");
    std::vector<std::vector<std::size_t>> tried{order};
    for (std::size_t round = 1; round < static_cast<std::size_t>(constants::pair_rounds.value) && coupled_in(made) < laying; ++round) {
        std::stable_partition(order.begin(), order.end(), [&](std::size_t couple) { return !made[couple].all_coupled; });
        if (std::find(tried.begin(), tried.end(), order) != tried.end()) break;
        tried.push_back(order);
        if (!best_snap) best_snap = capture_snapshot(0, made);
        restore_before_pairs();
        tell("pair_round " + std::to_string(round) + " start");
        made = lay_pairs(order, false);
        last_round = round;
        ++report.pair_rounds;
        const std::size_t cur_coupled = coupled_in(made);
        tell("pair_round " + std::to_string(round) + " done (" + std::to_string(cur_coupled) + "/" + std::to_string(laying) + " spans)");
        if (cur_coupled > best) {
            best = cur_coupled;
            best_order = order;
            best_round = round;
            if (best < laying) best_snap = capture_snapshot(round, made);
        }
    }
    if (last_round != best_round && best_snap) {
        restore_before_pairs();
        for (const std::size_t id : best_snap->removed_pre) {
            if (world.present(id)) world.remove(id);
        }
        std::unordered_map<std::size_t, std::size_t> id_map;
        id_map.reserve(best_snap->added_live.size());
        for (const auto& [old_id, item] : best_snap->added_live) id_map[old_id] = world.add(item);
        const auto remap_id = [&](std::size_t& id) {
            const auto it = id_map.find(id);
            if (it != id_map.end()) id = it->second;
        };
        const auto remap_vec = [&](std::vector<std::size_t>& vec) {
            for (std::size_t& id : vec) remap_id(id);
        };
        for (CoupleMade& cm : best_snap->made) {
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
        made = std::move(best_snap->made);
        states = std::move(best_snap->states);
        setup.search.lanes = std::move(best_snap->lanes);
        for (std::size_t s = 0; s < states.size(); ++s) {
            const bool changed = states[s].stubs != saved_pair_states[s].stubs ||
                                 states[s].drops != saved_pair_states[s].drops ||
                                 states[s].done != saved_pair_states[s].done;
            if (changed) {
                for (std::size_t t = 0; t < states[s].job.terminals.size(); ++t) keeper.invalidate(s, t);
            }
        }
    }
    for (const std::size_t couple : best_order) {
        State& one = states[couples[couple].first];
        State& two = states[couples[couple].second];
        const CoupleMade& entry = made[couple];
        if (entry.coupled_spans == 0) {
            for (const PairResult& laid : entry.spans) {
                for (const std::size_t id : laid.first_items)
                    if (world.present(id)) world.remove(id);
                for (const std::size_t id : laid.second_items)
                    if (world.present(id)) world.remove(id);
            }
            for (State::Laid& laid : one.paths) laid.coupled = false;
            for (State::Laid& laid : two.paths) laid.coupled = false;
            std::vector<char> fallback_filter(states.size(), 0);
            fallback_filter[couples[couple].first] = 1;
            fallback_filter[couples[couple].second] = 1;
            prune_dangling(world, states, &fallback_filter, nullptr);
            const std::string why = entry.spans.empty() ? std::string("no matched terminals to pair") : entry.spans.front().why;
            report.loose_pairs.push_back(board.nets[static_cast<std::size_t>(one.job.net)].name + ": " + why);
            continue;
        }
        double total_first = 0, total_second = 0, total_coupled = 0, total_loose = 0, total_before = 0;
        std::size_t total_vias = 0, total_bumps = 0;
        std::string missed;
        for (const PairResult& laid : entry.spans) {
            if (!laid.coupled) {
                for (const std::size_t id : laid.first_items)
                    if (world.present(id)) world.remove(id);
                for (const std::size_t id : laid.second_items)
                    if (world.present(id)) world.remove(id);
                missed += (missed.empty() ? "" : "; ") + laid.why;
                continue;
            }
            report.coupled_length += laid.coupled_length;
            report.breakout_length += laid.loose_length;
            total_coupled += laid.coupled_length;
            total_loose += laid.loose_length;
            total_first += laid.first_length;
            total_second += laid.second_length;
            total_before += laid.skew_before;
            total_vias += laid.vias;
            total_bumps += laid.bumps;
            one.paths.push_back({laid.first_items, laid.first_length, laid.vias, true, laid.first_trunk});
            one.items.insert(one.items.end(), laid.first_items.begin(), laid.first_items.end());
            two.paths.push_back({laid.second_items, laid.second_length, laid.vias, true, laid.second_trunk});
            two.items.insert(two.items.end(), laid.second_items.begin(), laid.second_items.end());
            stitch_returns(world, laid, board.nets[static_cast<std::size_t>(one.job.net)].name, report, keeper);
        }
        const PairBridge& bridge = couple_bridges[couple];
        bool complete = entry.all_coupled &&
                        couple_spans[couple].size() + bridge.first_links + 1 == one.job.terminals.size() &&
                        couple_spans[couple].size() + bridge.second_links + 1 == two.job.terminals.size();
        if (complete) {
            for (const State* state : {&one, &two}) {
                const std::vector<std::size_t> reach = copper_from(world, state->job.net, state->job.terminals.front().items);
                const bool connected = std::all_of(state->job.terminals.begin(), state->job.terminals.end(), [&](const Terminal& terminal) {
                    return std::any_of(terminal.items.begin(), terminal.items.end(), [&](std::size_t id) {
                        return std::binary_search(reach.begin(), reach.end(), id);
                    });
                });
                if (!connected) {
                    complete = false;
                    break;
                }
            }
        }
        std::ostringstream row;
        row << std::fixed << std::setprecision(2) << board.nets[static_cast<std::size_t>(one.job.net)].name << " " << total_first / layout::constants::nano_scale.value << " mm, "
            << board.nets[static_cast<std::size_t>(two.job.net)].name << " " << total_second / layout::constants::nano_scale.value << " mm, apart by "
            << std::abs(total_first - total_second) / layout::constants::nano_scale.value << " mm";
        const Nm most = board.skew_of(one.job.net, two.job.net);
        if (total_bumps > 0) row << " after " << total_bumps << " bumps on the shorter track (was " << total_before / layout::constants::nano_scale.value << " mm)";
        if (complete && most > 0 && std::abs(total_first - total_second) > static_cast<double>(most)) {
            row << "; OVER the " << layout::to_mm(most) << " mm it is allowed, no room for more bumps";
            ++report.unmatched_pairs;
        }
        report.pair_skews.emplace_back(std::abs(total_first - total_second), row.str());
        if (complete) {
            ++report.coupled_pairs;
            report.coupled_nets.push_back(one.job.net);
            report.coupled_nets.push_back(two.job.net);
            for (State* state : {&one, &two}) {
                const bool is_one = state == &one;
                state->coupled = true;
                state->outcome.net = state->job.net;
                state->outcome.links = state->job.terminals.size() - 1;
                state->outcome.joined = state->outcome.links;
                state->outcome.length = total_coupled + total_loose / 2 + (is_one ? bridge.first_length : bridge.second_length);
                state->outcome.vias = total_vias + (is_one ? bridge.first_vias : bridge.second_vias);
            }
        } else {
            std::set<std::size_t> coupled_terms_one, coupled_terms_two;
            for (std::size_t slot = 0; slot < entry.spans.size() && slot < couple_spans[couple].size(); ++slot) {
                if (!entry.spans[slot].coupled) continue;
                coupled_terms_one.insert(couple_spans[couple][slot].near_first);
                coupled_terms_one.insert(couple_spans[couple][slot].far_first);
                coupled_terms_two.insert(couple_spans[couple][slot].near_second);
                coupled_terms_two.insert(couple_spans[couple][slot].far_second);
            }
            for (const auto& [rep, copper_ids] : bridge.first_copper)
                if (coupled_terms_one.count(rep) == 0) {
                    const std::set<std::size_t> cset(copper_ids.begin(), copper_ids.end());
                    for (State::Laid& lp : one.paths)
                        if (lp.coupled && lp.trunk_items.empty() && std::any_of(lp.items.begin(), lp.items.end(), [&](std::size_t id) { return cset.count(id) != 0; }))
                            lp.coupled = false;
                }
            for (const auto& [rep, copper_ids] : bridge.second_copper)
                if (coupled_terms_two.count(rep) == 0) {
                    const std::set<std::size_t> cset(copper_ids.begin(), copper_ids.end());
                    for (State::Laid& lp : two.paths)
                        if (lp.coupled && lp.trunk_items.empty() && std::any_of(lp.items.begin(), lp.items.end(), [&](std::size_t id) { return cset.count(id) != 0; }))
                            lp.coupled = false;
                }
            std::vector<char> partial_filter(states.size(), 0);
            partial_filter[couples[couple].first] = 1;
            partial_filter[couples[couple].second] = 1;
            prune_dangling(world, states, &partial_filter, nullptr);
            report.loose_pairs.push_back(board.nets[static_cast<std::size_t>(one.job.net)].name + ": " + std::to_string(entry.coupled_spans) + " of " +
                                         std::to_string(entry.spans.size()) + " spans coupled" + (missed.empty() ? "" : "; " + missed));
        }
    }
    part("pairs");
    if (!setup.drops_alone) {
        std::vector<GlobalNet> planned;
        for (const State& state : states) {
            if (state.coupled || (state.resumed && whole(state))) continue;
            const Net& net_info = board.nets[static_cast<std::size_t>(state.job.net)];
            const NetClass& nc = board.rules.classes[net_info.net_class];
            double peak_amps = 0;
            for (const double a : state.amps) peak_amps = std::max(peak_amps, a);
            const Nm outer_w = peak_amps > 0 ? width_for(peak_amps, board.rules.layers.front().copper, false) : 0;
            const std::size_t need_vias = peak_amps > 0 ? vias_for(peak_amps, board.rules.vias[nc.via].drill) : 1;
            GlobalNet entry{state.job.net, state.job.plane, {}, std::max(nc.track, outer_w), nc.clearance, need_vias, net_info.bound};
            for (std::size_t terminal = 0; terminal < state.job.terminals.size(); ++terminal) {
                const std::vector<std::size_t>& stub = state.stubs[terminal];
                GlobalPin pin{stub.empty() ? state.job.terminals[terminal].centre : centre_of(world.item(stub.back())), board.rules.layers.size(), 0};
                for (const std::vector<std::size_t>* ids : {&state.job.terminals[terminal].items, &stub})
                    for (const std::size_t id : *ids) {
                        pin.first = std::min(pin.first, world.item(id).first);
                        pin.last = std::max(pin.last, world.item(id).last);
                    }
                entry.pins.push_back(pin);
            }
            for (std::size_t terminal = 0; terminal < state.job.terminals.size(); ++terminal)
                for (const std::size_t tap : state.taps[terminal])
                    planned.push_back({state.job.net, false, {entry.pins[terminal], {centre_of(world.item(tap)), world.item(tap).first, world.item(tap).last}}, board.rules.least_track, nc.clearance, 1, false});
            planned.push_back(std::move(entry));
        }
        global_holder.emplace(plan_global(world, planned, setup.search.via * static_cast<Nm>(constants::global_via_ratio.value)));
        const GlobalPlan& global = *global_holder;
        report.global = global.report.text;
        report.global_overuse = global.report.overuse.empty() ? 0 : global.report.overuse[global.report.kept - 1];
        report.crowded_cells = global.report.crowded;
        setup.search.guide = &global.guide;
        part("global plan");
        tell("global plan in " + std::to_string(global.report.rounds) + " rounds, overuse left " + std::to_string(global.report.overuse.empty() ? 0.0 : global.report.overuse.back()));
    }
    tell("pairs coupled " + std::to_string(report.coupled_pairs) + " of " + std::to_string(couples.size()) + ", lattice points " + std::to_string(report.opened));
    report.held = keeper.held;
    report.kept_opened = keeper.opened;
    report.held_pins = keeper.notes;
    fixed = world.size();
    if ((setup.resume || setup.negotiable_rails) && stated.checkpoint_in.empty()) {
        std::map<std::size_t, std::string> sensing;
        for (const State& state : states)
            for (std::size_t index = 0; index < state.sensed.size(); ++index)
                for (const std::size_t id : state.sensed[index]) sensing[id] = world.item(state.job.terminals[index].items.front()).owner;
        std::set<std::size_t> paired_copper;
        for (const State& state : states)
            if (state.coupled) paired_copper.insert(state.items.begin(), state.items.end());
        std::vector<std::size_t> loose;
        for (const std::size_t id : resumed.kept)
            if (paired_copper.count(id) == 0) loose.push_back(id);
        const std::map<std::size_t, std::size_t> moved = rehome(world, loose, sensing);
        for (State& state : states) renumber(state, moved);
        report.resumed = moved.size() + paired_copper.size();
        for (const State& state : states) report.resumed_nets += state.items.empty() ? 0 : 1;
        report.lifted = resumed.lifted;
    }
    if (setup.pairs_only) {
        for (const Lane& lane : setup.search.lanes)
            if (std::find(report.coupled_nets.begin(), report.coupled_nets.end(), lane.net) == report.coupled_nets.end()) report.lanes.push_back(lane);
        for (const State& state : states) {
            report.links += state.coupled ? state.outcome.links : 0;
            report.joined += state.coupled ? state.outcome.joined : 0;
            for (std::size_t terminal = 0; terminal < state.job.terminals.size(); ++terminal)
                report.terminals.push_back({state.job.net, state.job.terminals[terminal].items.front(), state.job.plane && terminal < state.done.size() && state.done[terminal] != 0,
                                            state.job.plane && terminal < state.done.size() && state.done[terminal] != 0 ? state.drops[terminal]
                                            : terminal < state.stubs.size() ? state.stubs[terminal] : std::vector<std::size_t>{}});
        }
        return report;
    }
    init_active_lanes(setup.search.lanes);
    }
    keeper_holder.reset();
    if (stated.stop_after == RouteStage::pairs) {
        if (!stated.checkpoint_out.empty()) save_stage_checkpoint(RouteStage::pairs);
        return finish_report(false);
    }
    if (start_stage < RouteStage::senses) {
    std::vector<std::pair<double, std::size_t>> sensing;
    for (std::size_t index = 0; index < states.size(); ++index) {
        double nearest = -1;
        for (std::size_t terminal = 0; terminal < states[index].taps.size(); ++terminal)
            for (const std::size_t tap : states[index].taps[terminal]) {
                const double away = length_of(states[index].job.terminals[terminal].centre, centre_of(world.item(tap)));
                if (nearest < 0 || away < nearest) nearest = away;
            }
        if (nearest >= 0) sensing.emplace_back(nearest, index);
    }
    std::stable_sort(sensing.begin(), sensing.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    if (setup.drops_alone) {
        for (State& state : states) {
            if (!state.job.plane) continue;
            const std::size_t count = state.job.terminals.size();
            if (state.done.empty()) {
                state.done.assign(count, 0);
                state.drops.assign(count, {});
                state.leans.assign(count, 0);
            }
            for (std::size_t terminal = 0; terminal < count; ++terminal) {
                TerminalState known{state.job.net, state.job.terminals[terminal].items.front(), state.done[terminal] != 0};
                if (!known.done) {
                    const std::size_t mark = world.mark();
                    const State before = state;
                    for (std::size_t other = 0; other < count; ++other) state.done[other] = other == terminal ? 0 : 1;
                    lanes_dirty = true;
                    route(setup, state, false);
                    known.done = state.done[terminal] != 0;
                    if (terminal < state.stubs.size())
                        for (const std::size_t id : state.stubs[terminal]) known.copper.push_back(world.item(id));
                    for (const std::size_t id : state.drops[terminal]) known.copper.push_back(world.item(id));
                    world.rollback(mark);
                    state = before;
                    lanes_dirty = true;
                } else {
                    if (terminal < state.stubs.size())
                        for (const std::size_t id : state.stubs[terminal]) known.copper.push_back(world.item(id));
                    for (const std::size_t id : state.drops[terminal]) known.copper.push_back(world.item(id));
                }
                report.terminals.push_back(std::move(known));
            }
        }
        return report;
    }
    const auto run_cleanup = [&](bool verbose, std::pair<std::size_t, std::size_t>* guarded_faults = nullptr,
                               const std::function<std::pair<std::size_t, std::size_t>()>& check_faults = {}) {
        const auto run_guarded = [&](auto pass_fn, const std::vector<char>* in_filter, std::vector<char>* out_changed) -> std::size_t {
            if (!guarded_faults || !check_faults) return pass_fn(in_filter, out_changed);
            std::vector<std::size_t> initial_indices;
            initial_indices.reserve(states.size());
            for (std::size_t i = 0; i < states.size(); ++i)
                if (!in_filter || (*in_filter)[i]) initial_indices.push_back(i);
            if (initial_indices.empty()) return 0;
            std::function<std::size_t(const std::vector<std::size_t>&)> bisect = [&](const std::vector<std::size_t>& indices) -> std::size_t {
                if (indices.empty()) return 0;
                const std::size_t mark = world.mark();
                std::vector<State> saved_subset;
                saved_subset.reserve(indices.size());
                std::vector<char> mask(states.size(), 0);
                for (const std::size_t idx : indices) {
                    saved_subset.push_back(states[idx]);
                    mask[idx] = 1;
                }
                std::vector<char> local_changed(states.size(), 0);
                const std::size_t count = pass_fn(&mask, &local_changed);
                std::vector<std::size_t> dirty_indices;
                for (const std::size_t idx : indices)
                    if (local_changed[idx]) dirty_indices.push_back(idx);
                if (count == 0 && dirty_indices.empty()) return 0;
                const std::pair<std::size_t, std::size_t> after = check_faults();
                if (after.first <= guarded_faults->first && after.second <= guarded_faults->second) {
                    *guarded_faults = after;
                    if (out_changed) {
                        for (const std::size_t idx : dirty_indices) (*out_changed)[idx] = 1;
                    }
                    return count;
                }
                world.rollback(mark);
                for (std::size_t pos = 0; pos < indices.size(); ++pos) states[indices[pos]] = saved_subset[pos];
                const std::vector<std::size_t>& split_src = !dirty_indices.empty() ? dirty_indices : indices;
                if (split_src.size() <= 1) return 0;
                const std::size_t mid = split_src.size() / 2;
                const std::vector<std::size_t> left(split_src.begin(), split_src.begin() + static_cast<std::ptrdiff_t>(mid));
                const std::vector<std::size_t> right(split_src.begin() + static_cast<std::ptrdiff_t>(mid), split_src.end());
                return bisect(left) + bisect(right);
            };
            return bisect(initial_indices);
        };
        std::size_t total_snapped = 0, total_pruned = 0, total_butt = 0, total_split = 0, total_healed = 0;
        const std::size_t max_cleanup = static_cast<std::size_t>(constants::cleanup_passes.value);
        std::vector<char> dirty(states.size(), 1);
        for (std::size_t pass = 0; pass < max_cleanup; ++pass) {
            std::vector<char> next_dirty(states.size(), 0);
            const std::size_t s = run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return snap_via_centers(world, states, f, c); }, &dirty, &next_dirty);
            std::vector<char> active_dirty(states.size(), 0);
            for (std::size_t i = 0; i < states.size(); ++i) active_dirty[i] = (dirty[i] || next_dirty[i]) ? 1 : 0;
            const std::size_t p = run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return prune_dangling(world, states, f, c); }, &active_dirty, &next_dirty);
            for (std::size_t i = 0; i < states.size(); ++i) active_dirty[i] = (dirty[i] || next_dirty[i]) ? 1 : 0;
            const std::size_t b = run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return snap_butt_joints(world, states, f, c); }, &active_dirty, &next_dirty);
            for (std::size_t i = 0; i < states.size(); ++i) active_dirty[i] = (dirty[i] || next_dirty[i]) ? 1 : 0;
            const std::size_t w_in = run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return weld_micro_stubs_and_pad_grazes(world, states, f, c); }, &active_dirty, &next_dirty);
            for (std::size_t i = 0; i < states.size(); ++i) active_dirty[i] = (dirty[i] || next_dirty[i]) ? 1 : 0;
            const std::size_t t = run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return split_t_junctions(world, states, f, c); }, &active_dirty, &next_dirty);
            for (std::size_t i = 0; i < states.size(); ++i) active_dirty[i] = (dirty[i] || next_dirty[i]) ? 1 : 0;
            const std::size_t h = run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return heal_acute_bends(world, states, f, c); }, &active_dirty, &next_dirty);
            const std::size_t p2 = h > 0 ? run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return prune_dangling(world, states, f, c); }, &next_dirty, &next_dirty) : 0;
            total_snapped += s + w_in;
            total_pruned += p + p2;
            total_butt += b;
            total_split += t;
            total_healed += h;
            if (s + w_in + p + b + t + h + p2 == 0) break;
            dirty = std::move(next_dirty);
        }
        std::vector<char> dedup_dirty(states.size(), 0);
        total_healed += run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return final_dedup_and_merge(world, states, f, c); }, nullptr, &dedup_dirty);
        if (std::any_of(dedup_dirty.begin(), dedup_dirty.end(), [](char c) { return c != 0; }))
            total_pruned += run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return prune_dangling(world, states, f, c); }, &dedup_dirty, nullptr);
        std::vector<char> micron_dirty(states.size(), 0);
        const std::size_t contracted = run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return contract_sub_micron(world, states, f, c); }, nullptr, &micron_dirty);
        if (contracted > 0) {
            total_healed += contracted;
            total_healed += run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return final_dedup_and_merge(world, states, f, c); }, &micron_dirty, &micron_dirty);
            total_pruned += run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return prune_dangling(world, states, f, c); }, &micron_dirty, &micron_dirty);
        }
        std::vector<char> post_dirty(states.size(), 0);
        bool any_post_dirty = false;
        for (std::size_t i = 0; i < states.size(); ++i)
            if (dedup_dirty[i] || micron_dirty[i]) {
                post_dirty[i] = 1;
                any_post_dirty = true;
            }
        if (any_post_dirty) {
            std::vector<char> post_heal_dirty(states.size(), 0);
            const std::size_t post_h = run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return heal_acute_bends(world, states, f, c); }, &post_dirty, &post_heal_dirty);
            if (post_h > 0) {
                total_healed += post_h;
                total_pruned += run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return prune_dangling(world, states, f, c); }, &post_heal_dirty, &post_heal_dirty);
                total_healed += run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return final_dedup_and_merge(world, states, f, c); }, &post_heal_dirty, nullptr);
            }
        }
        std::vector<char> weld_dirty(states.size(), 0);
        const std::size_t w_post = run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return weld_micro_stubs_and_pad_grazes(world, states, f, c); }, nullptr, &weld_dirty);
        if (w_post > 0) {
            total_snapped += w_post;
            total_split += run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return split_t_junctions(world, states, f, c); }, &weld_dirty, &weld_dirty);
            total_healed += run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return heal_acute_bends(world, states, f, c); }, &weld_dirty, &weld_dirty);
            total_healed += run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return final_dedup_and_merge(world, states, f, c); }, &weld_dirty, &weld_dirty);
            total_pruned += run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return prune_dangling(world, states, f, c); }, &weld_dirty, nullptr);
        }
        std::vector<char> end_dirty(states.size(), 0);
        const std::size_t end_c = run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return contract_sub_micron(world, states, f, c); }, nullptr, &end_dirty);
        total_healed += end_c;
        total_healed += run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return final_dedup_and_merge(world, states, f, c); }, end_c > 0 ? &end_dirty : nullptr, &end_dirty);
        if (std::any_of(end_dirty.begin(), end_dirty.end(), [](char c) { return c != 0; }))
            total_pruned += run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return prune_dangling(world, states, f, c); }, &end_dirty, nullptr);
        if (verbose) {
            if (total_snapped > 0) tell("snapped " + std::to_string(total_snapped) + " track endpoints to via centers");
            if (total_pruned > 0) tell("pruned " + std::to_string(total_pruned) + " dangling stubs and vias");
            if (total_butt > 0) tell("closed " + std::to_string(total_butt) + " off-grid butt joints");
            if (total_split > 0) tell("split " + std::to_string(total_split) + " T-junctions and crossings");
            if (total_healed > 0) tell("healed " + std::to_string(total_healed) + " acute bends and collinear segments");
        }
    };
    const std::size_t before_senses = setup.senses_alone ? world.mark() : 0;
    const std::vector<State> saved_sense_states = setup.senses_alone ? states : std::vector<State>{};
    const std::vector<Lane> base_lanes = setup.senses_alone ? setup.search.lanes : std::vector<Lane>{};
    const std::size_t base_kelvin_pairs = report.kelvin_pairs;
    const std::size_t base_kelvin_coupled = report.kelvin_coupled;
    if (!setup.defer_senses || setup.senses_alone) {
        route_kelvin_sense_pairs(world, setup, states, report);
        if (report.kelvin_coupled > 0) init_active_lanes(setup.search.lanes);
        if (report.kelvin_pairs > 0)
            tell("Kelvin sense pairs coupled " + std::to_string(report.kelvin_coupled) + " of " + std::to_string(report.kelvin_pairs));
    }
    setup.search.lanes.clear();
    if (setup.senses_alone) {
        for (const auto& entry : sensing) route(setup, states[entry.second], true);
        const std::size_t max_retries = static_cast<std::size_t>(senses_alone_retries.value);
        for (std::size_t attempt = 0; attempt < max_retries; ++attempt) {
            std::vector<std::pair<double, std::size_t>> failed_sensing;
            std::vector<std::pair<double, std::size_t>> ok_sensing;
            for (const auto& entry : sensing) {
                if (!states[entry.second].outcome.failure.empty()) failed_sensing.push_back(entry);
                else ok_sensing.push_back(entry);
            }
            if (failed_sensing.empty()) break;
            sensing = std::move(failed_sensing);
            sensing.insert(sensing.end(), ok_sensing.begin(), ok_sensing.end());
            report.kelvin_pairs = base_kelvin_pairs;
            report.kelvin_coupled = base_kelvin_coupled;
            if (attempt == 0) {
                world.rollback(before_senses);
                states = saved_sense_states;
                setup.search.lanes = base_lanes;
                if (attempt + 1 < max_retries) route_kelvin_sense_pairs(world, setup, states, report);
                init_active_lanes(setup.search.lanes);
            } else if (attempt + 1 < max_retries) {
                world.rollback(before_stubs);
                states = states_before_stubs;
                report.stubs = 0;
                report.inward = 0;
                report.drilled_stubs = 0;
                report.guarded = 0;
                std::vector<Lane> unowned_lanes;
                for (const Lane& lane : base_lanes)
                    if (lane.stub < board.fixed.size()) unowned_lanes.push_back(lane);
                init_active_lanes(unowned_lanes);
            } else {
                world.rollback(before_stubs);
                states = states_before_stubs;
                report.stubs = 0;
                report.inward = 0;
                report.drilled_stubs = 0;
                report.guarded = 0;
                init_active_lanes({});
            }
            setup.search.lanes.clear();
            for (const auto& entry : sensing) route(setup, states[entry.second], true);
        }
        run_cleanup(false);
        std::set<std::size_t> emitted;
        for (const auto& entry : sensing) {
            const State& state = states[entry.second];
            report.nets.push_back(state.outcome);
            report.links += state.outcome.links;
            report.joined += state.outcome.joined;
            for (std::size_t terminal = 0; terminal < state.taps.size(); ++terminal) {
                if (state.taps[terminal].empty() || terminal >= (state.job.plane ? state.drops.size() : state.sensed.size())) continue;
                const std::vector<std::size_t>& laid = state.job.plane ? state.drops[terminal] : state.sensed[terminal];
                if (laid.empty()) continue;
                for (const std::size_t id : laid)
                    if (world.present(id) && emitted.insert(id).second) report.sensed.push_back(id);
                if (terminal < state.stubs.size())
                    for (const std::size_t id : state.stubs[terminal])
                        if (world.present(id) && emitted.insert(id).second) report.sensed.push_back(id);
            }
        }
        return report;
    }
    if (!setup.defer_senses)
        for (const auto& [away, index] : sensing) route(setup, states[index], true);
    part("sense tracks");
    stage("setup, stubs, pairs, global plan and sense tracks", joined_now());
    }
    if (stated.stop_after == RouteStage::senses) {
        if (!stated.checkpoint_out.empty()) save_stage_checkpoint(RouteStage::senses);
        return finish_report(false);
    }
    if (start_stage < RouteStage::first_pass) {
    const auto is_locked_power = [&](const State& st) {
        if (st.coupled || st.job.plane || board.references.count(st.job.net) != 0) return false;
        if (board.nets[static_cast<std::size_t>(st.job.net)].layers.empty()) return false;
        return std::any_of(st.amps.begin(), st.amps.end(), [](double a) { return a > 0.0; });
    };
    std::vector<std::size_t> locked_power_order;
    std::vector<std::size_t> rest_order;
    for (std::size_t index = 0; index < states.size(); ++index) {
        if (is_locked_power(states[index])) locked_power_order.push_back(index);
        else rest_order.push_back(index);
    }
    std::size_t first_done = 0;
    for (const std::size_t index : locked_power_order) {
        if (stopped()) return report;
        route(setup, states[index], false);
        ++first_done;
        if (states[index].outcome.joined < states[index].outcome.links)
            tell("first pass open " + board.nets[static_cast<std::size_t>(states[index].job.net)].name + ": " + std::to_string(states[index].outcome.joined) + " of " + std::to_string(states[index].outcome.links) +
                 " (" + states[index].outcome.failure + ")");
        if (first_done % static_cast<std::size_t>(constants::progress_stride.value) == 0 || first_done == states.size())
            tell("first pass " + std::to_string(first_done) + " of " + std::to_string(states.size()) + " nets, joined " + std::to_string(joined_now()) + " of " + std::to_string(links_now()) +
                 ", lattice points " + std::to_string(report.opened));
    }
    for (std::size_t index = 0; index < states.size(); ++index) {
        if (stopped()) return report;
        State& st = states[index];
        if (!st.job.plane || board.references.count(st.job.net) != 0) continue;
        const NetClass& entry = board.rules.classes[board.nets[static_cast<std::size_t>(st.job.net)].net_class];
        const Nm drill = board.rules.vias[entry.via].drill;
        const bool has_multi_via = std::any_of(st.amps.begin(), st.amps.end(), [&](double a) { return vias_for(a, drill) >= 2; });
        if (!has_multi_via) continue;
        route(setup, st, false, true);
        st.outcome.failure.clear();
        st.outcome.spent = false;
        st.wall_items.clear();
    }
    for (std::size_t index = 0; index < states.size(); ++index) {
        if (stopped()) return report;
        State& st = states[index];
        if (!st.job.plane || st.coupled || board.references.count(st.job.net) == 0) continue;
        st.outcome.links = st.job.terminals.size();
        if (st.done.empty()) {
            st.done.assign(st.job.terminals.size(), 0);
            st.drops.assign(st.job.terminals.size(), {});
            st.leans.assign(st.job.terminals.size(), 0);
        }
        const Net& net_entry = board.nets[static_cast<std::size_t>(st.job.net)];
        const NetClass& entry = board.rules.classes[net_entry.net_class];
        const Nm drill = board.rules.vias[entry.via].drill;
        const Nm dam = static_cast<Nm>(constants::mask_dam_gap.value);
        const Nm vip_std = static_cast<Nm>(constants::vip_edge_inset.value);
        const Nm large_span = static_cast<Nm>(constants::large_pad_vip_span.value);
        const Nm large_inset = static_cast<Nm>(constants::large_pad_vip_inset.value);
        const std::size_t total_stated = total_stated_pads_on_net(board, st.job.net);
        for (std::size_t t = 0; t < st.job.terminals.size(); ++t) {
            if (st.done[t] || (!st.taps.empty() && !st.taps[t].empty())) continue;
            const double amps = t < st.amps.size() ? st.amps[t] : 0.0;
            if (vias_for(amps, drill) > 1) continue;
            if (net_entry.bulk && amps >= constants::power_redundant_via_amps.value) continue;
            std::vector<std::size_t> sources = st.job.terminals[t].items;
            if (t < st.stubs.size()) sources.insert(sources.end(), st.stubs[t].begin(), st.stubs[t].end());
            std::vector<Point> cand_pts;
            bool large_pad = false;
            if (board.rules.pad_vias) {
                for (const std::size_t pid : st.job.terminals[t].items) {
                    const Item& pad = world.item(pid);
                    if (pad.kind == ItemKind::pad && pad.first == pad.last) {
                        const Box pb = pad.shape.bound();
                        if (pb.x1 - pb.x0 >= large_span && pb.y1 - pb.y0 >= large_span) large_pad = true;
                    }
                    const Point c = centre_of(pad);
                    if (std::find(cand_pts.begin(), cand_pts.end(), c) == cand_pts.end()) cand_pts.push_back(c);
                }
            }
            if (t < st.stubs.size()) {
                for (const std::size_t sid : st.stubs[t]) {
                    const Item& s = world.item(sid);
                    if (s.kind != ItemKind::track || s.shape.count < 2) continue;
                    for (const Point pt : {s.shape.core[1], s.shape.core[0]})
                        if (std::find(cand_pts.begin(), cand_pts.end(), pt) == cand_pts.end()) cand_pts.push_back(pt);
                }
            }
            if (cand_pts.empty()) continue;
            std::vector<Nm> vip_tiers;
            if (large_pad && large_inset > vip_std) vip_tiers.push_back(large_inset);
            vip_tiers.push_back(vip_std);
            vip_tiers.push_back(Nm{0});
            bool dropped = false;
            for (const Nm vip_inset : vip_tiers) {
                for (const Point spot : cand_pts) {
                    const Item cand = via(board, st.job.net, spot);
                    if (!within(cand.shape, board.outline, board.rules.edge_clearance)) continue;
                    if (!std::any_of(sources.begin(), sources.end(), [&](std::size_t sid) {
                            const Item& src = world.item(sid);
                            return src.first <= cand.last && cand.first <= src.last && touching(cand.shape, src.shape);
                        }))
                        continue;
                    bool lands = false;
                    bool pierces_non_ref = false;
                    for (std::size_t layer = cand.first; layer <= cand.last; ++layer) {
                        const Layer& on = board.rules.layers[layer];
                        if (on.kind != LayerKind::plane) continue;
                        const int pnet = on.net_at(spot, world.plane(layer));
                        if (pnet != no_net && pnet != st.job.net && board.references.count(pnet) == 0) {
                            pierces_non_ref = true;
                            break;
                        }
                        if (!lands && on.carries(st.job.net) &&
                            on.holds(st.job.net, spot, cand.shape.radius + entry.clearance, world.plane(layer)) &&
                            world.lands_on_main_plane(layer, cand)) {
                            lands = true;
                        }
                    }
                    if (pierces_non_ref || !lands || has_same_via(world, cand)) continue;
                    bool same_drill = false;
                    world.each_meeting(cand, [&](std::size_t mid) {
                        if (world.item(mid).drill > 0 && world.item(mid).shape.core[0] == spot) {
                            same_drill = true;
                            return false;
                        }
                        return true;
                    });
                    if (same_drill || world.conflict(cand) || !world.pierces_safely(cand) || !world.pours_admit(cand) ||
                        !world.has_pad_mask_dam(cand, dam, vip_inset) || !via_vip_inset_ok(world, cand))
                        continue;
                    const std::size_t mark = world.mark();
                    std::vector<std::size_t> added;
                    Refusal refusal;
                    if (!commit(world, Path{{cand}, 0.0, 1, 0}, added, refusal) || added.empty()) {
                        world.rollback(mark);
                        continue;
                    }
                    std::vector<std::size_t> check_seeds = sources;
                    check_seeds.insert(check_seeds.end(), added.begin(), added.end());
                    if (!load_of(world, added, BranchCluster::growing, amps).sound ||
                        !world.pour_holds(st.job.net) ||
                        !plane_cluster_sound(world, st.job.net, check_seeds, total_stated)) {
                        world.rollback(mark);
                        continue;
                    }
                    st.done[t] = 1;
                    ++st.outcome.joined;
                    ++st.outcome.vias;
                    st.items.insert(st.items.end(), added.begin(), added.end());
                    st.drops[t] = added;
                    refresh_lanes_for(index);
                    dropped = true;
                    break;
                }
                if (dropped) break;
            }
        }
    }
    for (const std::size_t index : rest_order) {
        if (stopped()) return report;
        route(setup, states[index], false);
        ++first_done;
        if (states[index].outcome.joined < states[index].outcome.links)
            tell("first pass open " + board.nets[static_cast<std::size_t>(states[index].job.net)].name + ": " + std::to_string(states[index].outcome.joined) + " of " + std::to_string(states[index].outcome.links) +
                 " (" + states[index].outcome.failure + ")");
        if (first_done % static_cast<std::size_t>(constants::progress_stride.value) == 0 || first_done == states.size())
            tell("first pass " + std::to_string(first_done) + " of " + std::to_string(states.size()) + " nets, joined " + std::to_string(joined_now()) + " of " + std::to_string(links_now()) +
                 ", lattice points " + std::to_string(report.opened));
    }
    report.first_joined = joined_now();
    stage("first pass", joined_now());
    }
    if (stated.stop_after == RouteStage::first_pass) {
        if (!stated.checkpoint_out.empty()) save_stage_checkpoint(RouteStage::first_pass);
        return finish_report(false);
    }
    std::map<int, std::size_t> index_of;
    for (std::size_t index = 0; index < states.size(); ++index) index_of[states[index].job.net] = index;
    RunSetup talks = setup;
    talks.negotiate = true;
    if (!loaded_ckpt || !loaded_ckpt->has_congestion) {
        for (const State& st : states) {
            if (st.planned_rail) tolls[static_cast<std::size_t>(st.job.net)] += constants::rail_negotiate_toll.value;
        }
    }
    talks.search.tolls = &tolls;
    talks.search.history = &congestion;
    const auto name_of = [&](std::size_t index) { return board.nets[static_cast<std::size_t>(states[index].job.net)].name; };
    const auto open_of = [&](const State& state) { return !state.coupled && state.outcome.joined < state.outcome.links; };
    struct Spent {
        double seconds = 0;
        std::size_t opened = 0;
    };
    std::map<std::string, Spent> spent;
    std::map<std::string, std::size_t> lifts;
    const auto timed = [&](const std::string& step, const auto& work) {
        const auto started = std::chrono::steady_clock::now();
        const std::size_t opened = report.opened;
        work();
        spent[step].seconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
        spent[step].opened += report.opened - opened;
    };
    const auto spent_text = [&](const std::string& net) {
        std::ostringstream text;
        text << std::fixed << std::setprecision(1) << "  steps for " << net << ":";
        for (const auto& [step, used] : spent) text << " " << step << " " << used.seconds << " s, " << static_cast<double>(used.opened) / constants::points_per_million.value << " M points;";
        for (const auto& [kind, count] : lifts) text << " " << kind << " " << count << ";";
        spent.clear();
        lifts.clear();
        return text.str();
    };
    CheckReport last_judged;
    const auto first_hard_fault = [&](const CheckReport& judged) -> std::string {
        if (!judged.shorts.empty()) return "short: " + judged.shorts.front();
        if (!judged.clearances.empty()) return "clearance: " + judged.clearances.front();
        if (!judged.holes.empty()) return "hole: " + judged.holes.front();
        if (!judged.edges.empty()) return "edge: " + judged.edges.front();
        if (!judged.keepouts.empty()) return "keepout: " + judged.keepouts.front();
        if (!judged.strays.empty()) return "stray: " + judged.strays.front();
        if (!judged.splits.empty()) return "split: " + judged.splits.front();
        if (!judged.taps.empty()) return "tap: " + judged.taps.front();
        if (!judged.pours.empty()) return "pour: " + judged.pours.front();
        if (!judged.capped && !judged.padded.empty()) return "padded: " + judged.padded.front();
        return {};
    };
    const auto faults_now = [&]() -> std::pair<std::size_t, std::size_t> {
        timed("checking faults", [&] { last_judged = verify(board, world.routed()); });
        const std::size_t hard = last_judged.shorts.size() + last_judged.clearances.size() + last_judged.holes.size() + last_judged.edges.size() + last_judged.keepouts.size() + last_judged.strays.size() + last_judged.splits.size() +
                                 last_judged.taps.size() + last_judged.pours.size() + (last_judged.capped ? 0 : last_judged.padded.size());
        return {hard, hard + last_judged.starved.size()};
    };
    std::optional<std::pair<std::size_t, std::size_t>> known_faults;
    const auto faults_at_start = [&]() -> std::pair<std::size_t, std::size_t> {
        if (!known_faults) return faults_now();
        if (verifying_faults()) {
            const std::pair<std::size_t, std::size_t> counted = faults_now();
            if (counted != *known_faults)
                throw RouteError("route: the check finds " + std::to_string(counted.second) + " faults on a board whose copper is the one it found " + std::to_string(known_faults->second) + " on");
        }
        return *known_faults;
    };
    if (start_stage < RouteStage::negotiate) {
    struct Moved {
        std::size_t when = 0;
        Box box{};
    };
    std::vector<Moved> moved_log;
    std::map<std::size_t, Moved> settled_fail;
    std::size_t clock = 0;
    const auto bound_items = [&](const std::vector<std::size_t>& ids, std::optional<Box>& box) {
        for (const std::size_t id : ids) {
            const Box one = world.item(id).shape.bound();
            box = box ? layout::united(*box, one) : one;
        }
    };
    const auto changed_within = [&](const Moved& since) {
        return std::any_of(moved_log.begin(), moved_log.end(), [&](const Moved& entry) { return entry.when > since.when && layout::overlaps(entry.box, since.box); });
    };
    const auto own_width = [&](const State& state, std::size_t pin) {
        const NetClass& entry = board.rules.classes[board.nets[static_cast<std::size_t>(state.job.net)].net_class];
        double amps = 0;
        if (state.job.plane) amps = pin < state.amps.size() ? state.amps[pin] : 0;
        else
            for (const Terminal& terminal : state.job.terminals)
                for (const std::size_t id : terminal.items) {
                    const auto stated = board.pin_current.find(board.fixed[id].owner);
                    if (stated != board.pin_current.end()) amps = std::max(amps, std::abs(stated->second));
                }
        const Nm skin = board.rules.layers.front().copper;
        return std::max(entry.track, amps > 0 && skin > 0 ? width_for(amps, skin, false) : 0);
    };
    const auto firm_by_rule = [&](std::size_t mover, Nm width, const std::vector<std::size_t>& requeues, std::size_t requeue_cap, bool relax_width) {
        std::vector<std::size_t> out;
        for (std::size_t index = 0; index < states.size(); ++index) {
            if (index == mover) continue;
            const State& other = states[index];
            if (other.coupled || requeues[index] >= requeue_cap || (other.planned_rail && !relax_width)) {
                out.insert(out.end(), other.items.begin(), other.items.end());
                continue;
            }
            if (other.job.plane) {
                const NetClass& entry = board.rules.classes[board.nets[static_cast<std::size_t>(other.job.net)].net_class];
                for (std::size_t terminal = 0; terminal < other.drops.size(); ++terminal)
                    if (other.done[terminal] && terminal < other.amps.size() && vias_for(other.amps[terminal], board.rules.vias[entry.via].drill) > 1)
                        out.insert(out.end(), other.drops[terminal].begin(), other.drops[terminal].end());
                continue;
            }
            for (const State::Laid& laid : other.paths)
                if (laid.coupled || ((!relax_width || (other.resumed && !other.planned_rail)) && std::any_of(laid.items.begin(), laid.items.end(), [&](std::size_t id) {
                        return world.present(id) && world.item(id).kind == ItemKind::track && 2 * world.item(id).shape.radius > width;
                    })))
                    out.insert(out.end(), laid.items.begin(), laid.items.end());
        }
        return out;
    };
    const std::size_t max_requeue = static_cast<std::size_t>(constants::rip_requeues.value);
    const std::size_t end_requeue = static_cast<std::size_t>(constants::endgame_requeues.value);
    const auto run_queue = [&](std::size_t round, std::size_t rip_cap, std::size_t requeue_cap, bool use_settled, bool relax_width, std::deque<std::size_t>& queue, std::vector<char>& queued, std::vector<std::size_t>& requeues, std::size_t& pass_ripped) -> bool {
        std::map<std::pair<std::size_t, std::size_t>, std::size_t> displaced_by;
        while (!queue.empty()) {
            if (stopped()) return false;
            const std::size_t failed = queue.front();
            queue.pop_front();
            queued[failed] = 0;
            if (!open_of(states[failed])) continue;
            if (use_settled) {
                const auto settled = settled_fail.find(failed);
                if (settled != settled_fail.end() && !changed_within(settled->second)) {
                    const std::string skipped = "; not negotiated again, as nothing has been laid or lifted where its searches went since its last negotiation";
                    if (states[failed].tried.find(skipped) == std::string::npos) states[failed].tried += skipped;
                    continue;
                }
            }
            tell("round " + std::to_string(round + 1) + " open net " + name_of(failed) + ", joined " + std::to_string(joined_now()) + ", lattice points " + std::to_string(report.opened));
            spent.clear();
            lifts.clear();
            std::optional<Box> area;
            for (const Terminal& terminal : states[failed].job.terminals) bound_items(terminal.items, area);
            bound_items(states[failed].items, area);
            const std::size_t failed_before = states[failed].outcome.joined;
            std::vector<std::size_t> firm;
            std::vector<std::size_t> cycle_firm;
            {
                const float hist_cap = static_cast<float>(constants::congestion_cap.value);
                const float cycle_bump = static_cast<float>(constants::congestion_bump.value * (1.0 + static_cast<double>(round) * constants::congestion_round_gain.value) * constants::cycle_congestion_gain.value);
                for (std::size_t other = 0; other < states.size(); ++other) {
                    if (other == failed) continue;
                    const auto it_a = displaced_by.find({failed, other});
                    const auto it_b = displaced_by.find({other, failed});
                    if (it_a != displaced_by.end() && it_a->second >= 1 && it_b != displaced_by.end() && it_b->second >= 1) {
                        for (const std::size_t id : states[other].items) {
                            if (!world.present(id)) continue;
                            cycle_firm.push_back(id);
                            congestion.bump_item(world.item(id), cycle_bump, hist_cap);
                        }
                    }
                }
            }
            std::set<std::size_t> given_up;
            bool leaning = false;
            std::string tried;
            bool firm_cache_dirty = true;
            Nm cached_width = -1;
            std::vector<std::size_t> cached_base_firm;
            bool world_changed_since_route = true;
            const std::size_t rip_chain_limit = static_cast<std::size_t>(constants::rip_chain.value);
            std::size_t open_term_count = 0;
            if (states[failed].job.plane) {
                for (std::size_t t = 0; t < states[failed].done.size(); ++t)
                    if (!states[failed].done[t] && (states[failed].taps.empty() || states[failed].taps[t].empty())) ++open_term_count;
            }
            const std::size_t max_total_attempts = states[failed].job.plane
                ? rip_chain_limit * std::max<std::size_t>(1, std::min(open_term_count, static_cast<std::size_t>(plane_rip_max_terms.value)))
                : rip_chain_limit;
            std::map<std::size_t, std::size_t> term_attempts;
            std::map<std::size_t, std::size_t> term_self_pierce;
            std::optional<std::size_t> prev_plane_pin;
            for (std::size_t attempt = 0; attempt < max_total_attempts && open_of(states[failed]); ++attempt) {
                if (stopped()) return false;
                State& open = states[failed];
                RunSetup held = talks;
                if (!open.job.plane && open.job.span > long_net_budget_span.value) {
                    std::size_t sig_layers = 0;
                    for (std::size_t l = 0; l < board.rules.layers.size(); ++l)
                        if (board.rules.layers[l].kind == LayerKind::signal && board.routable(open.job.net, l)) ++sig_layers;
                    if (sig_layers >= static_cast<std::size_t>(long_net_signal_layers.value))
                        held.search.budget = static_cast<std::size_t>(std::llround(static_cast<double>(held.search.budget) * long_net_budget_scale.value));
                }
                std::size_t first_open = open.job.terminals.size();
                for (std::size_t terminal = 0; terminal < open.done.size() && first_open == open.job.terminals.size(); ++terminal)
                    if (!open.done[terminal] && given_up.count(terminal) == 0 && (!open.job.plane || open.taps.empty() || open.taps[terminal].empty())) first_open = terminal;
                const Nm cur_width = own_width(open, first_open);
                if (firm_cache_dirty || cur_width != cached_width) {
                    cached_base_firm = firm_by_rule(failed, cur_width, requeues, requeue_cap, relax_width);
                    std::sort(cached_base_firm.begin(), cached_base_firm.end());
                    cached_base_firm.erase(std::unique(cached_base_firm.begin(), cached_base_firm.end()), cached_base_firm.end());
                    cached_width = cur_width;
                    firm_cache_dirty = false;
                }
                held.search.firm = cached_base_firm;
                if (!cycle_firm.empty() || !firm.empty()) {
                    held.search.firm.insert(held.search.firm.end(), cycle_firm.begin(), cycle_firm.end());
                    held.search.firm.insert(held.search.firm.end(), firm.begin(), firm.end());
                    std::sort(held.search.firm.begin(), held.search.firm.end());
                    held.search.firm.erase(std::unique(held.search.firm.begin(), held.search.firm.end()), held.search.firm.end());
                }
                const auto searched = std::chrono::steady_clock::now();
                const std::size_t searched_opened = report.opened;
                if (!open.job.plane || world_changed_since_route) {
                    route(held, open, false);
                    world_changed_since_route = false;
                }
                if (!open_of(open)) {
                    spent["searches through copper"].seconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - searched).count();
                    spent["searches through copper"].opened += report.opened - searched_opened;
                    break;
                }
                std::vector<std::size_t> crossing;
                std::vector<std::size_t> self_pierce_vias;
                std::vector<std::size_t> in_way = open.wall_items;
                bound_items(in_way, area);
                std::optional<Path> way = open.through;
                std::size_t way_terminal = open.through_terminal, pin = open.job.terminals.size();
                in_way.erase(std::remove_if(in_way.begin(), in_way.end(), [&](std::size_t id) { return std::binary_search(held.search.firm.begin(), held.search.firm.end(), id); }), in_way.end());
                const auto take = [&](int net) {
                    const auto found = index_of.find(net);
                    if (found == index_of.end() || found->second == failed || states[found->second].coupled ||
                        std::find(crossing.begin(), crossing.end(), found->second) != crossing.end() ||
                        std::none_of(in_way.begin(), in_way.end(), [&](std::size_t id) {
                            return world.present(id) && world.item(id).net == net && !std::binary_search(held.search.firm.begin(), held.search.firm.end(), id);
                        }))
                        return;
                    crossing.push_back(found->second);
                };
                const auto apply_pin_amps = [&](SearchSetup& target, std::size_t terminal) {
                    if (terminal >= open.amps.size() || open.amps[terminal] <= 0) return;
                    target.amps = open.amps[terminal];
                    const std::size_t layer = world.item(open.job.terminals[terminal].items.front()).first;
                    const NetClass& entry = board.rules.classes[board.nets[static_cast<std::size_t>(open.job.net)].net_class];
                    const Nm here = width_for(target.amps, board.rules.layers[layer].copper, layer > 0 && layer + 1 < board.rules.layers.size());
                    for (std::size_t other = 0; other < board.rules.layers.size(); ++other)
                        if (other != layer && board.routable(open.job.net, other) &&
                            width_for(target.amps, board.rules.layers[other].copper, other > 0 && other + 1 < board.rules.layers.size()) > std::max(here, entry.track))
                            target.surface = true;
                };
                std::size_t plane_attempt = 0;
                if (open.job.plane) {
                    for (std::size_t terminal = 0; terminal < open.done.size() && pin == open.job.terminals.size(); ++terminal)
                        if (!open.done[terminal] && given_up.count(terminal) == 0 && (open.taps.empty() || open.taps[terminal].empty())) pin = terminal;
                    if (pin == open.job.terminals.size()) break;
                    if (term_attempts[pin] >= rip_chain_limit) {
                        given_up.insert(pin);
                        continue;
                    }
                    if (prev_plane_pin && *prev_plane_pin != pin) firm.clear();
                    prev_plane_pin = pin;
                    plane_attempt = term_attempts[pin]++;
                    if (lanes_dirty) rebuild_active_lanes();
                    held.search.lanes = active_lanes;
                    const bool can_reuse_soft = open.through.has_value() && open.through_terminal == pin && !open.wall_items.empty() &&
                                                std::none_of(open.wall_items.begin(), open.wall_items.end(), [&](std::size_t id) {
                                                    return !world.present(id) || std::binary_search(held.search.firm.begin(), held.search.firm.end(), id);
                                                });
                    if (can_reuse_soft) {
                        way = open.through;
                        way_terminal = pin;
                        in_way.clear();
                        for (const std::size_t id : open.wall_items)
                            if (world.present(id) && world.item(id).net != open.job.net) {
                                in_way.push_back(id);
                                take(world.item(id).net);
                            }
                    } else {
                        const std::vector<std::size_t> hard_walls = open.wall_items;
                        std::vector<std::size_t> from = with_stubs(open, pin);
                        from.insert(from.end(), open.drops[pin].begin(), open.drops[pin].end());
                        SearchSetup soft = held.search;
                        apply_pin_amps(soft, pin);
                        soft.soft_from = fixed;
                        SearchResult through = find_plane_drop(world, soft, open.job.net, from);
                        report.opened += through.opened;
                        const std::vector<std::size_t> drop_blockers = through.blockers;
                        std::vector<std::size_t> pour_hits = through.pour_blockers;
                        const auto is_movable_foreign = [&](std::size_t id) {
                            if (id < fixed || !world.present(id)) return false;
                            const Item& it = world.item(id);
                            if (it.net == no_net || it.net == open.job.net) return false;
                            if (std::binary_search(held.search.firm.begin(), held.search.firm.end(), id)) return false;
                            const auto fit = index_of.find(it.net);
                            return fit != index_of.end() && fit->second != failed && !states[fit->second].coupled;
                        };
                        const auto collect_self_pierce = [&](const std::vector<std::size_t>& src, std::size_t cap) {
                            struct SelfPierceCand {
                                double alt_dist = std::numeric_limits<double>::infinity();
                                std::size_t rank = 0;
                                std::size_t id = 0;
                            };
                            std::vector<SelfPierceCand> cands;
                            std::vector<std::size_t> seen_ids;
                            std::vector<std::pair<std::size_t, Point>> alt_vias;
                            bool alt_vias_ready = false;
                            const auto ensure_alt_vias = [&]() {
                                if (alt_vias_ready) return;
                                alt_vias_ready = true;
                                for (const std::size_t ov : open.items) {
                                    if (world.present(ov) && world.item(ov).kind == ItemKind::via)
                                        alt_vias.emplace_back(ov, drill_center(world.item(ov)));
                                }
                                for (std::size_t ov = 0; ov < fixed; ++ov) {
                                    if (!world.present(ov)) continue;
                                    const Item& oit = world.item(ov);
                                    if (oit.net == open.job.net && (oit.kind == ItemKind::via || oit.drill > 0))
                                        alt_vias.emplace_back(ov, drill_center(oit));
                                }
                            };
                            const NetClass& open_nc = board.rules.classes[board.nets[static_cast<std::size_t>(open.job.net)].net_class];
                            const Nm open_drill = board.rules.vias[open_nc.via].drill;
                            for (std::size_t src_idx = 0; src_idx < src.size(); ++src_idx) {
                                const std::size_t id = src[src_idx];
                                if (id < fixed || !world.present(id)) continue;
                                const Item& item = world.item(id);
                                if (item.net != open.job.net || item.kind != ItemKind::via) continue;
                                if (std::binary_search(held.search.firm.begin(), held.search.firm.end(), id)) continue;
                                if (std::find(seen_ids.begin(), seen_ids.end(), id) != seen_ids.end()) continue;
                                bool has_movable_owner = false;
                                bool has_protected_owner = false;
                                std::vector<std::size_t> owners;
                                for (std::size_t other_term = 0; other_term < open.drops.size(); ++other_term) {
                                    if (other_term >= open.done.size() || !open.done[other_term]) continue;
                                    if (std::find(open.drops[other_term].begin(), open.drops[other_term].end(), id) == open.drops[other_term].end()) continue;
                                    const bool term_protected = other_term == pin ||
                                                                (other_term < open.held.size() && open.held[other_term]) ||
                                                                (other_term < open.taps.size() && !open.taps[other_term].empty()) ||
                                                                (other_term < open.amps.size() && vias_for(open.amps[other_term], open_drill) > 1);
                                    if (term_protected) {
                                        has_protected_owner = true;
                                        break;
                                    }
                                    has_movable_owner = true;
                                    owners.push_back(other_term);
                                }
                                if (!has_movable_owner || has_protected_owner) continue;
                                seen_ids.push_back(id);
                                ensure_alt_vias();
                                double worst_alt = 0.0;
                                for (const std::size_t t : owners) {
                                    double best_t = std::numeric_limits<double>::infinity();
                                    const Point t_ctr = open.job.terminals[t].centre;
                                    for (const auto& [ov, o_pos] : alt_vias) {
                                        if (ov == id) continue;
                                        if (std::find(open.drops[t].begin(), open.drops[t].end(), ov) != open.drops[t].end()) continue;
                                        best_t = std::min(best_t, length_of(t_ctr, o_pos));
                                    }
                                    worst_alt = std::max(worst_alt, best_t);
                                }
                                cands.push_back({worst_alt, src_idx, id});
                            }
                            std::sort(cands.begin(), cands.end(), [](const SelfPierceCand& a, const SelfPierceCand& b) {
                                return std::tie(a.alt_dist, a.rank, a.id) < std::tie(b.alt_dist, b.rank, b.id);
                            });
                            std::vector<std::size_t> vias;
                            const std::size_t take_count = std::min(cap, cands.size());
                            vias.reserve(take_count);
                            for (std::size_t i = 0; i < take_count; ++i) vias.push_back(cands[i].id);
                            return vias;
                        };
                        leaning = false;
                        std::vector<std::size_t> tree;
                        const bool has_foreign_pour = std::any_of(pour_hits.begin(), pour_hits.end(), is_movable_foreign);
                        const std::size_t pre_lean_cap = has_foreign_pour
                            ? static_cast<std::size_t>(self_pierce_pre_lean_foreign_cap.value)
                            : static_cast<std::size_t>(constants::self_pierce_term_cap.value);
                        if (!through.path) {
                            if (term_self_pierce[pin] < pre_lean_cap) {
                                const std::size_t cap = term_self_pierce[pin] == 0 ? std::size_t{1} : std::size_t{2};
                                self_pierce_vias = collect_self_pierce(!pour_hits.empty() ? pour_hits : drop_blockers, cap);
                                if (!self_pierce_vias.empty()) ++term_self_pierce[pin];
                            }
                            if (self_pierce_vias.empty()) {
                                const NetClass& entry = board.rules.classes[board.nets[static_cast<std::size_t>(open.job.net)].net_class];
                                const Nm outer_skin = board.rules.layers.front().copper;
                                const auto heavy_drop = [&](double amps) {
                                    return amps > 0 && (vias_for(amps, board.rules.vias[entry.via].drill) > 1 || (outer_skin > 0 && width_for(amps, outer_skin, false) > entry.track));
                                };
                                const bool light_pin = pin >= open.amps.size() || !heavy_drop(open.amps[pin]);
                                for (std::size_t other = 0; other < open.done.size(); ++other)
                                    if (other != pin && open.done[other] && (open.taps.empty() || open.taps[other].empty())) {
                                        if (light_pin && other < open.amps.size() && heavy_drop(open.amps[other])) continue;
                                        const std::vector<std::size_t> reached = with_stubs(open, other);
                                        tree.insert(tree.end(), reached.begin(), reached.end());
                                        tree.insert(tree.end(), open.drops[other].begin(), open.drops[other].end());
                                    }
                                if (!light_pin || tree.empty()) tree.insert(tree.end(), open.job.planted.begin(), open.job.planted.end());
                                {
                                    std::unordered_set<std::size_t> existing(tree.begin(), tree.end());
                                    if (!tree.empty()) {
                                        for (const std::size_t cid : copper_from(world, open.job.net, tree)) existing.insert(cid);
                                    }
                                    for (const std::size_t vid : standalone_plane_vias(world, open.job.net, existing)) {
                                        tree.push_back(vid);
                                        existing.insert(vid);
                                    }
                                }
                                trim_local_lean_tree(world, open.job.terminals[pin].centre, tree);
                                if (!tree.empty()) {
                                    SearchResult lean = find_path(world, soft, open.job.net, from, tree);
                                    report.opened += lean.opened;
                                    if (!lean.path && !soft.narrowest && !lean.exhausted) {
                                        SearchSetup narrow_soft = soft;
                                        narrow_soft.narrowest = true;
                                        SearchResult narrow_lean = find_path(world, narrow_soft, open.job.net, from, tree);
                                        report.opened += narrow_lean.opened;
                                        if (narrow_lean.path)
                                            lean = std::move(narrow_lean);
                                        else {
                                            lean.blockers.insert(lean.blockers.end(), narrow_lean.blockers.begin(), narrow_lean.blockers.end());
                                            for (const std::size_t id : narrow_lean.pour_blockers) {
                                                if (std::find(lean.pour_blockers.begin(), lean.pour_blockers.end(), id) == lean.pour_blockers.end())
                                                    lean.pour_blockers.push_back(id);
                                            }
                                        }
                                    }
                                    if (lean.path) {
                                        through = std::move(lean);
                                        leaning = true;
                                    } else {
                                        through.blockers.insert(through.blockers.end(), lean.blockers.begin(), lean.blockers.end());
                                        for (const std::size_t id : lean.pour_blockers) {
                                            if (std::find(pour_hits.begin(), pour_hits.end(), id) == pour_hits.end())
                                                pour_hits.push_back(id);
                                        }
                                    }
                                }
                            }
                        }
                        in_way.clear();
                        way.reset();
                        if (through.path) {
                            way = through.path;
                            way_terminal = pin;
                            open.through = through.path;
                            open.through_terminal = pin;
                            open.wall_items.clear();
                            for (const std::size_t id : through.crossed)
                                if (world.present(id) && world.item(id).net != open.job.net) {
                                    open.wall_items.push_back(id);
                                    in_way.push_back(id);
                                    take(world.item(id).net);
                                }
                        } else {
                            open.through.reset();
                            if (self_pierce_vias.empty()) {
                                const std::size_t rip_net_cap = static_cast<std::size_t>(constants::rip_nets.value);
                                std::unordered_set<int> selected_pour_nets;
                                for (const std::size_t id : pour_hits) {
                                    if (!is_movable_foreign(id)) continue;
                                    const int fnet = world.item(id).net;
                                    if (selected_pour_nets.count(fnet) == 0) {
                                        if (crossing.size() >= rip_net_cap) continue;
                                        crossing.push_back(index_of.at(fnet));
                                        selected_pour_nets.insert(fnet);
                                    }
                                    in_way.push_back(id);
                                }
                                if (crossing.empty() && term_self_pierce[pin] < static_cast<std::size_t>(constants::self_pierce_term_cap.value)) {
                                    const std::size_t cap = term_self_pierce[pin] == 0 ? std::size_t{1} : std::size_t{2};
                                    self_pierce_vias = collect_self_pierce(pour_hits, cap);
                                    if (!self_pierce_vias.empty()) ++term_self_pierce[pin];
                                }
                                if (crossing.empty() && self_pierce_vias.empty()) {
                                    std::map<int, double> nearest;
                                    note_walls(world, through.blockers, fixed, open.job.net, open.job.terminals[pin].centre, nearest, in_way);
                                    note_walls(world, hard_walls, fixed, open.job.net, open.job.terminals[pin].centre, nearest, in_way);
                                    in_way.erase(std::remove_if(in_way.begin(), in_way.end(), [&](std::size_t id) { return std::binary_search(held.search.firm.begin(), held.search.firm.end(), id); }), in_way.end());
                                    if (nearest.empty()) {
                                        const SearchResult blocked = find_plane_drop(world, held.search, open.job.net, from);
                                        report.opened += blocked.opened;
                                        note_walls(world, blocked.blockers, fixed, open.job.net, open.job.terminals[pin].centre, nearest, in_way);
                                        if (nearest.empty() && !tree.empty()) {
                                            const SearchResult blocked_lean = find_path(world, held.search, open.job.net, from, tree);
                                            report.opened += blocked_lean.opened;
                                            note_walls(world, blocked_lean.blockers, fixed, open.job.net, open.job.terminals[pin].centre, nearest, in_way);
                                        }
                                    }
                                    std::vector<std::pair<double, int>> ranked;
                                    for (const auto& [net, away] : nearest) ranked.emplace_back(away, net);
                                    std::sort(ranked.begin(), ranked.end());
                                    for (std::size_t slot = 0; slot < ranked.size() && crossing.size() < rip_net_cap; ++slot) take(ranked[slot].second);
                                    if (crossing.empty() && term_self_pierce[pin] < static_cast<std::size_t>(constants::self_pierce_term_cap.value)) {
                                        const std::size_t cap = term_self_pierce[pin] == 0 ? std::size_t{1} : std::size_t{2};
                                        self_pierce_vias = collect_self_pierce(through.blockers, cap);
                                        if (!self_pierce_vias.empty()) ++term_self_pierce[pin];
                                    }
                                }
                            }
                        }
                    }
                } else {
                    const std::size_t wanted = open.crossing > 0 ? open.crossing : static_cast<std::size_t>(constants::rip_nets.value);
                    std::set<int> in_way_nets;
                    for (const std::size_t id : in_way)
                        if (world.present(id) && world.item(id).net != open.job.net) in_way_nets.insert(world.item(id).net);
                    for (std::size_t slot = 0; slot < open.walls.size() && crossing.size() < wanted; ++slot)
                        if (in_way_nets.count(open.walls[slot]) != 0) take(open.walls[slot]);
                    for (const std::size_t id : in_way) {
                        if (crossing.size() >= wanted) break;
                        if (world.present(id) && world.item(id).net != open.job.net) take(world.item(id).net);
                    }
                    for (std::size_t slot = 0; slot < open.walls.size() && crossing.size() < wanted; ++slot)
                        take(open.walls[slot]);
                }
                const auto give_up = [&](const std::string& why) {
                    if (!open.job.plane) {
                        tried += why;
                        return false;
                    }
                    const std::size_t mark_bare = world.mark();
                    for (std::size_t id = board.fixed.size(); id < world.size(); ++id)
                        if (world.present(id)) world.remove(id);
                    const SearchResult bare = find_plane_drop(world, held.search, open.job.net, with_stubs(open, pin));
                    report.opened += bare.opened;
                    world.rollback(mark_bare);
                    tried += "; " + world.item(open.job.terminals[pin].items.front()).owner + (bare.path ? why : bare.exhausted ? " spends its search budget looking for a via to its plane even on the board without routed copper" : " finds no place for a via to its plane even on the board without routed copper");
                    given_up.insert(pin);
                    return true;
                };
                spent["searches through copper"].seconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - searched).count();
                spent["searches through copper"].opened += report.opened - searched_opened;
                if (crossing.empty() && self_pierce_vias.empty()) {
                    if (give_up("; no way is left through copper that can move")) continue;
                    break;
                }
                if (crossing.size() > rip_cap) {
                    if (give_up("; its way would move more than " + std::to_string(rip_cap) + " nets")) continue;
                    break;
                }
                if (!crossing.empty()) {
                    std::unordered_set<int> crossing_nets;
                    crossing_nets.reserve(crossing.size());
                    for (const std::size_t other : crossing) crossing_nets.insert(states[other].job.net);
                    in_way.erase(std::remove_if(in_way.begin(), in_way.end(), [&](std::size_t id) {
                        return !world.present(id) || crossing_nets.count(world.item(id).net) == 0;
                    }), in_way.end());
                } else {
                    in_way.clear();
                }
                const auto relaid = std::chrono::steady_clock::now();
                const std::size_t relaid_opened = report.opened;
                const std::size_t step = world.mark();
                const State open_before = open;
                std::vector<State> moved_before;
                std::vector<char> other_pour_held;
                moved_before.reserve(crossing.size());
                other_pour_held.reserve(crossing.size());
                for (const std::size_t other : crossing) {
                    const State& ost = states[other];
                    moved_before.push_back(ost);
                    const bool check_pour = ost.job.plane && board.references.count(ost.job.net) == 0 &&
                                            std::any_of(ost.amps.begin(), ost.amps.end(), [](double a) { return a > 0.0; });
                    other_pour_held.push_back(check_pour && world.pour_holds(ost.job.net) ? 1 : 0);
                }
                for (const std::size_t id : self_pierce_vias)
                    if (std::find(in_way.begin(), in_way.end(), id) == in_way.end()) in_way.push_back(id);
                const float hist_cap = static_cast<float>(constants::congestion_cap.value);
                const float rip_bump = static_cast<float>(constants::congestion_bump.value * (1.0 + static_cast<double>(round) * constants::congestion_round_gain.value));
                for (const std::size_t id : in_way)
                    if (world.present(id)) congestion.bump_item(world.item(id), rip_bump, hist_cap);
                for (const std::size_t other : crossing) {
                    Nm widest = board.rules.least_track;
                    for (const std::size_t id : in_way)
                        if (world.present(id) && world.item(id).net == states[other].job.net && world.item(id).kind == ItemKind::track) widest = std::max(widest, 2 * world.item(id).shape.radius);
                    if (states[other].job.plane)
                        for (const auto& [kind, count] : lift_drops(world, states[other], in_way)) lifts[kind] += count;
                    else ++lifts[lift_paths(world, states[other], in_way)];
                    refresh_lanes_for(other);
                    tolls[static_cast<std::size_t>(states[other].job.net)] +=
                        constants::rip_toll.value * static_cast<double>(round + 1) * static_cast<double>(widest) / static_cast<double>(std::max<Nm>(1, board.rules.least_track));
                }
                if (!self_pierce_vias.empty()) {
                    for (const auto& [kind, count] : lift_drops(world, open, self_pierce_vias)) lifts[kind] += count;
                    refresh_lanes_for(failed);
                    SearchSetup drop_search = held.search;
                    drop_search.lanes = active_lanes;
                    apply_pin_amps(drop_search, pin);
                    const std::vector<std::size_t> pin_from = with_stubs(open, pin);
                    SearchResult drop = find_plane_drop(world, drop_search, open.job.net, pin_from);
                    report.opened += drop.opened;
                    if (!drop.path && !drop_search.narrowest) {
                        drop_search.narrowest = true;
                        drop = find_plane_drop(world, drop_search, open.job.net, pin_from);
                        report.opened += drop.opened;
                    }
                    if (drop.path) {
                        way = drop.path;
                        way_terminal = pin;
                        leaning = false;
                    }
                }
                if (way && (!open.job.plane || !open.done[way_terminal])) {
                    const std::size_t way_mark = world.mark();
                    std::vector<std::size_t> added;
                    Refusal refusal;
                    if (commit(world, *way, added, refusal)) {
                        const double way_floor = open.job.plane ? 0.0 : balance_of(board, open.job).load_floor;
                        bool way_ok = true;
                        if (open.job.plane) {
                            const std::size_t total_stated = total_stated_pads_on_net(board, open.job.net);
                            const std::vector<std::size_t> way_seeds = with_stubs(open, way_terminal);
                            double extra_len = 0.0;
                            std::size_t extra_vias = 0;
                            way_ok = load_of(world, added, BranchCluster::growing, way_floor).sound;
                            if (way_ok && (!plane_cluster_sound(world, open.job.net, way_seeds, total_stated) || !world.pour_holds(open.job.net))) {
                                const PlaneClusterStatus st = plane_cluster_status(world, open.job.net, way_seeds);
                                const std::size_t extra_tries = (st.needed() > st.plane_vias ? st.needed() - st.plane_vias : std::size_t{0}) + 1;
                                SearchSetup extra_s = held.search;
                                extra_s.lanes = active_lanes;
                                const double pin_amps = way_terminal < open.amps.size() ? open.amps[way_terminal] : 0.0;
                                extra_s.amps = std::max(pin_amps, st.carried());
                                const std::size_t pad_layer = world.item(open.job.terminals[way_terminal].items.front()).first;
                                const NetClass& nc = board.rules.classes[board.nets[static_cast<std::size_t>(open.job.net)].net_class];
                                if (extra_s.amps > 0.0) {
                                    const Nm here = width_for(extra_s.amps, board.rules.layers[pad_layer].copper, pad_layer > 0 && pad_layer + 1 < board.rules.layers.size());
                                    for (std::size_t other = 0; other < board.rules.layers.size(); ++other)
                                        if (other != pad_layer && board.routable(open.job.net, other) &&
                                            width_for(extra_s.amps, board.rules.layers[other].copper, other > 0 && other + 1 < board.rules.layers.size()) > std::max(here, nc.track))
                                            extra_s.surface = true;
                                }
                                for (const std::size_t id : added)
                                    if (world.item(id).kind == ItemKind::via) extra_s.spurned.push_back(world.item(id).shape.core[0]);
                                for (std::size_t t = 0; t < extra_tries && (!plane_cluster_sound(world, open.job.net, way_seeds, total_stated) || !world.pour_holds(open.job.net)); ++t) {
                                    const std::vector<std::size_t> comp = copper_from(world, open.job.net, way_seeds);
                                    double bus_len = 0.0;
                                    if (try_compact_busbar_around(world, open.job.net, extra_s, extra_s.amps,
                                                                  open.job.terminals[way_terminal].centre, comp, pad_layer, Nm{1}, added, bus_len, extra_s.spurned)) {
                                        extra_len += bus_len;
                                        ++extra_vias;
                                        continue;
                                    }
                                    SearchResult extra_found;
                                    std::vector<std::size_t> extra_added;
                                    if (!lay_loaded(world, extra_s, open.job.net, comp, {}, true, false, extra_added, extra_found, report.opened)) {
                                        if (!extra_s.narrowest) {
                                            extra_s.narrowest = true;
                                            if (!lay_loaded(world, extra_s, open.job.net, comp, {}, true, false, extra_added, extra_found, report.opened)) break;
                                        } else {
                                            break;
                                        }
                                    }
                                    for (const std::size_t id : extra_added)
                                        if (world.item(id).kind == ItemKind::via) {
                                            extra_s.spurned.push_back(world.item(id).shape.core[0]);
                                            ++extra_vias;
                                        }
                                    added.insert(added.end(), extra_added.begin(), extra_added.end());
                                    extra_len += extra_found.path->length;
                                }
                            }
                            way_ok = way_ok && load_of(world, added, BranchCluster::growing, way_floor).sound &&
                                     plane_cluster_sound(world, open.job.net, way_seeds, total_stated) &&
                                     world.pour_holds(open.job.net);
                            if (way_ok) {
                                open.outcome.length += extra_len;
                                open.outcome.vias += extra_vias;
                            }
                        } else {
                            way_ok = load_of(world, added, BranchCluster::growing, way_floor).sound;
                        }
                        if (!way_ok) {
                            world.rollback(way_mark);
                        } else {
                            open.items.insert(open.items.end(), added.begin(), added.end());
                            if (open.job.plane) {
                                open.done[way_terminal] = 1;
                                open.drops[way_terminal] = added;
                                open.leans[way_terminal] = leaning ? 1 : 0;
                                ++open.outcome.joined;
                            } else {
                                open.paths.push_back({added, way->length, way->vias});
                            }
                        }
                    }
                }
                route(held, open, false);
                const bool landed = open.job.plane
                                        ? (open.done[pin] != 0 && (self_pierce_vias.empty() || open.outcome.joined > open_before.outcome.joined))
                                        : open.outcome.joined > open_before.outcome.joined;
                std::string names;
                for (const std::size_t other : crossing) names += " " + name_of(other);
                if (names.empty() && !self_pierce_vias.empty()) names = " sibling plane drops";
                const auto rollback_step = [&](const std::string& reason) {
                    world.rollback(step);
                    open = open_before;
                    for (std::size_t slot = 0; slot < crossing.size(); ++slot) states[crossing[slot]] = moved_before[slot];
                    lanes_dirty = true;
                    spent["moved nets and the open net laid again"].seconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - relaid).count();
                    spent["moved nets and the open net laid again"].opened += report.opened - relaid_opened;
                    const std::size_t cur_attempt = open.job.plane ? plane_attempt : attempt;
                    const std::size_t cur_limit = open.job.plane ? rip_chain_limit : max_total_attempts;
                    if (!in_way.empty() && cur_attempt + 1 < cur_limit) {
                        const float wall_bump = static_cast<float>(constants::congestion_wall_bump.value);
                        for (const std::size_t id : in_way)
                            if (world.present(id)) congestion.bump_item(world.item(id), wall_bump, hist_cap);
                        tried += reason;
                        firm.insert(firm.end(), in_way.begin(), in_way.end());
                        return true;
                    }
                    return give_up(reason);
                };
                if (!landed) {
                    if (rollback_step("; moving" + names + " did not join it")) continue;
                    break;
                }
                bool pour_broken = false;
                for (std::size_t slot = 0; slot < crossing.size(); ++slot) {
                    const std::size_t other = crossing[slot];
                    route(talks, states[other], false);
                    if (!other_pour_held[slot]) continue;
                    const State& prev = moved_before[slot];
                    const State& ost = states[other];
                    bool lost_power_pin = false;
                    for (std::size_t t = 0; t < ost.amps.size() && t < prev.done.size() && t < ost.done.size(); ++t)
                        if (ost.amps[t] > 0.0 && prev.done[t] && !ost.done[t]) {
                            lost_power_pin = true;
                            break;
                        }
                    if (lost_power_pin || !world.pour_holds(ost.job.net)) {
                        pour_broken = true;
                        break;
                    }
                }
                if (pour_broken) {
                    if (rollback_step("; moving" + names + " broke its power pour")) continue;
                    break;
                }
                tolls[static_cast<std::size_t>(open.job.net)] += constants::rip_toll.value;
                pass_ripped += crossing.size();
                firm_cache_dirty = true;
                world_changed_since_route = true;
                open.through.reset();
                {
                    std::optional<Box> box;
                    bound_items(open.items, box);
                    bound_items(open_before.items, box);
                    for (std::size_t slot = 0; slot < crossing.size(); ++slot) bound_items(moved_before[slot].items, box);
                    if (box) moved_log.push_back({++clock, *box});
                }
                bool bumped_open_new = false;
                for (std::size_t slot = 0; slot < crossing.size(); ++slot) {
                    const std::size_t other = crossing[slot];
                    std::optional<Box> box;
                    bound_items(states[other].items, box);
                    if (box) moved_log.push_back({++clock, *box});
                    if (open_of(states[other])) {
                        ++displaced_by[{failed, other}];
                        if (!bumped_open_new) {
                            bumped_open_new = true;
                            for (std::size_t id = step; id < world.size(); ++id)
                                if (world.present(id) && world.item(id).net == open.job.net)
                                    congestion.bump_item(world.item(id), rip_bump, hist_cap);
                        }
                        ++requeues[other];
                        if (!queued[other] && requeues[other] <= requeue_cap) {
                            queued[other] = 1;
                            queue.push_back(other);
                        }
                    }
                }
                spent["moved nets and the open net laid again"].seconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - relaid).count();
                spent["moved nets and the open net laid again"].opened += report.opened - relaid_opened;
                tried += "; moved" + names;
            }
            if (use_settled && open_of(states[failed]) && states[failed].outcome.joined <= failed_before && area) settled_fail[failed] = {clock, *area};
            states[failed].tried = tried;
            tell(spent_text(name_of(failed)));
        }
        return true;
    };
    const auto doomed_fixed_only = [&](const State& st) {
        if (!setup.fail_fast_only || setup.only.empty()) return false;
        if (st.outcome.spent) return false;
        if (st.outcome.failure.find("shut in by parts and fixed copper alone") == std::string::npos) return false;
        return std::none_of(st.wall_items.begin(), st.wall_items.end(), [&](std::size_t id) { return id >= fixed; });
    };
    const bool any_doomed_fixed = setup.fail_fast_only && !setup.only.empty() &&
        std::any_of(states.begin(), states.end(), [&](const State& st) { return open_of(st) && doomed_fixed_only(st); });
    std::size_t stalled_passes = 0;
    for (std::size_t round = 0; !any_doomed_fixed && round < setup.passes; ++round) {
        std::vector<std::size_t> open_now;
        for (std::size_t index = 0; index < states.size(); ++index)
            if (open_of(states[index])) open_now.push_back(index);
        if (open_now.empty()) break;
        report.pass_failures.push_back(open_now.size());
        report.passes = round + 1;
        const std::size_t pass_mark = world.mark(), pass_had = joined_now();
        const std::pair<std::size_t, std::size_t> pass_faults = faults_at_start();
        const std::vector<State> pass_states = states;
        std::deque<std::size_t> queue(open_now.begin(), open_now.end());
        std::vector<char> queued(states.size(), 0);
        for (const std::size_t idx : open_now) queued[idx] = 1;
        std::vector<std::size_t> requeues(states.size(), 0);
        std::size_t pass_ripped = 0;
        if (!run_queue(round, static_cast<std::size_t>(constants::rip_most.value), max_requeue, true, false, queue, queued, requeues, pass_ripped)) return report;
        for (State& st : states) {
            if (!open_of(st)) continue;
            const std::size_t mark = world.mark();
            const State plain = st;
            route(talks, st, false);
            if (st.outcome.joined < plain.outcome.joined) {
                world.rollback(mark);
                st = plain;
                lanes_dirty = true;
            }
        }
        const std::size_t now = joined_now(), total_links = links_now();
        const std::pair<std::size_t, std::size_t> found = now >= pass_had ? faults_now() : pass_faults;
        const bool clean_gain = now > pass_had && found.first <= pass_faults.first && (now < total_links || found.second <= pass_faults.second);
        const bool cleaner_same = now == pass_had && (found.first < pass_faults.first || (found.first == pass_faults.first && found.second < pass_faults.second));
        if (clean_gain) {
            known_faults = found;
            report.ripped += pass_ripped;
            stalled_passes = 0;
            tell("round " + std::to_string(round + 1) + " PathFinder pass kept: joined " + std::to_string(now) + " against " + std::to_string(pass_had) +
                 ", faults " + std::to_string(found.second) + " (hard " + std::to_string(found.first) + " starved " + std::to_string(found.second - found.first) + ")");
        } else if (cleaner_same) {
            known_faults = found;
            report.ripped += pass_ripped;
            stalled_passes = 0;
            tell("round " + std::to_string(round + 1) + " PathFinder pass reduced faults: " + std::to_string(found.second) +
                 " (hard " + std::to_string(found.first) + " starved " + std::to_string(found.second - found.first) + ") against " +
                 std::to_string(pass_faults.second) + " (hard " + std::to_string(pass_faults.first) + " starved " + std::to_string(pass_faults.second - pass_faults.first) + ")");
        } else if (now == pass_had && found == pass_faults && pass_ripped > 0 && round + 1 < setup.passes) {
            known_faults = found;
            report.ripped += pass_ripped;
            if (++stalled_passes >= static_cast<std::size_t>(constants::stall_passes.value)) break;
        } else {
            if (pass_ripped == 0 && now == pass_had) break;
            world.rollback(pass_mark);
            states = pass_states;
            lanes_dirty = true;
            known_faults = pass_faults;
            std::string diag;
            if (found.first > pass_faults.first) {
                const std::string hard_msg = first_hard_fault(last_judged);
                if (!hard_msg.empty()) diag = " [" + hard_msg + "]";
            }
            tell("round " + std::to_string(round + 1) + " PathFinder pass rolled back: joined " + std::to_string(now) + " against " + std::to_string(pass_had) +
                 ", faults " + std::to_string(found.second) + " (hard " + std::to_string(found.first) + " starved " + std::to_string(found.second - found.first) + ")" + diag);
            if (pass_ripped == 0 || ++stalled_passes >= static_cast<std::size_t>(constants::stall_passes.value)) break;
        }
    }
    const std::size_t end_rounds = static_cast<std::size_t>(constants::endgame_passes.value);
    const std::size_t end_cap = static_cast<std::size_t>(constants::endgame_rip_most.value);
    for (std::size_t end_round = 0; !any_doomed_fixed && setup.passes > 0 && end_round < end_rounds && joined_now() < links_now(); ++end_round) {
        std::vector<std::size_t> open_now;
        for (std::size_t index = 0; index < states.size(); ++index)
            if (open_of(states[index]) && !doomed_fixed_only(states[index])) open_now.push_back(index);
        if (open_now.empty() || open_now.size() > end_cap) break;
        std::size_t round_gained = 0;
        const std::size_t total_links = links_now();
        for (const std::size_t failed : open_now) {
            if (stopped()) return report;
            if (!open_of(states[failed])) continue;
            const std::size_t net_mark = world.mark(), net_had = joined_now();
            const std::pair<std::size_t, std::size_t> net_faults = faults_at_start();
            const std::vector<State> net_states = states;
            const std::vector<double> net_tolls = tolls;
            const CongestionMap net_congestion = congestion;
            std::deque<std::size_t> queue{failed};
            std::vector<char> queued(states.size(), 0);
            queued[failed] = 1;
            std::vector<std::size_t> requeues(states.size(), 0);
            std::size_t local_ripped = 0;
            if (!run_queue(setup.passes + end_round, end_cap, end_requeue, false, true, queue, queued, requeues, local_ripped)) return report;
            for (State& st : states) {
                if (!open_of(st)) continue;
                const std::size_t mark = world.mark();
                const State plain = st;
                route(talks, st, false);
                if (st.outcome.joined < plain.outcome.joined) {
                    world.rollback(mark);
                    st = plain;
                    lanes_dirty = true;
                }
            }
            const std::size_t now = joined_now();
            const std::pair<std::size_t, std::size_t> found = now > net_had ? faults_now() : net_faults;
            if (now > net_had && found.first <= net_faults.first && (now < total_links || found.second <= net_faults.second)) {
                known_faults = found;
                report.ripped += local_ripped;
                ++round_gained;
                tell("endgame round " + std::to_string(end_round + 1) + " kept " + name_of(failed) + ": joined " + std::to_string(now) + " against " + std::to_string(net_had) + ", faults " + std::to_string(found.second));
            } else {
                world.rollback(net_mark);
                states = net_states;
                lanes_dirty = true;
                tolls = net_tolls;
                congestion = net_congestion;
                known_faults = net_faults;
            }
        }
        if (round_gained == 0) break;
    }
    if (!any_doomed_fixed && talks.search.strict_dam && joined_now() < links_now()) {
        std::vector<std::size_t> open_now;
        for (std::size_t index = 0; index < states.size(); ++index)
            if (open_of(states[index])) open_now.push_back(index);
        if (!open_now.empty()) {
            const bool prev_strict = talks.search.strict_dam;
            talks.search.strict_dam = false;
            const std::size_t total_links = links_now();
            for (const std::size_t failed : open_now) {
                if (stopped()) {
                    talks.search.strict_dam = prev_strict;
                    return report;
                }
                if (!open_of(states[failed])) continue;
                const std::size_t net_mark = world.mark(), net_had = joined_now();
                const std::pair<std::size_t, std::size_t> net_faults = faults_at_start();
                const std::vector<State> net_states = states;
                const std::vector<double> net_tolls = tolls;
                const CongestionMap net_congestion = congestion;
                std::size_t local_ripped = 0;
                if (setup.passes > 0 && open_now.size() <= end_cap) {
                    std::deque<std::size_t> queue{failed};
                    std::vector<char> queued(states.size(), 0);
                    queued[failed] = 1;
                    std::vector<std::size_t> requeues(states.size(), 0);
                    if (!run_queue(setup.passes + end_rounds, end_cap, end_requeue, false, true, queue, queued, requeues, local_ripped)) {
                        talks.search.strict_dam = prev_strict;
                        return report;
                    }
                    for (State& st : states) {
                        if (!open_of(st)) continue;
                        const std::size_t mark = world.mark();
                        const State plain = st;
                        route(talks, st, false);
                        if (st.outcome.joined < plain.outcome.joined) {
                            world.rollback(mark);
                            st = plain;
                            lanes_dirty = true;
                        }
                    }
                } else {
                    RunSetup relaxed = setup;
                    relaxed.search.strict_dam = false;
                    route(relaxed, states[failed], false);
                }
                const std::size_t now = joined_now();
                const std::pair<std::size_t, std::size_t> found = now > net_had ? faults_now() : net_faults;
                if (now > net_had && found.first <= net_faults.first && (now < total_links || found.second <= net_faults.second)) {
                    known_faults = found;
                    report.ripped += local_ripped;
                    tell("endgame relaxed-dam kept " + name_of(failed) + ": joined " + std::to_string(now) + " against " + std::to_string(net_had) + ", faults " + std::to_string(found.second));
                } else {
                    world.rollback(net_mark);
                    states = net_states;
                    lanes_dirty = true;
                    tolls = net_tolls;
                    congestion = net_congestion;
                    known_faults = net_faults;
                }
            }
            talks.search.strict_dam = prev_strict;
        }
    }
    const std::size_t max_caged_opens = static_cast<std::size_t>(caged_recovery_max_opens.value);
    const std::size_t max_caged_blockers = static_cast<std::size_t>(caged_recovery_max_blockers.value);
    const std::size_t max_caged_rounds = static_cast<std::size_t>(caged_recovery_rounds.value);
    for (std::size_t caged_round = 0; !any_doomed_fixed && setup.passes > 0 && caged_round < max_caged_rounds && joined_now() < links_now(); ++caged_round) {
        const std::size_t total_links = links_now();
        const std::size_t rem_opens = total_links - joined_now();
        if (rem_opens == 0 || rem_opens > max_caged_opens) break;
        std::vector<std::size_t> open_now;
        for (std::size_t idx = 0; idx < states.size(); ++idx)
            if (open_of(states[idx]) && !doomed_fixed_only(states[idx])) open_now.push_back(idx);
        if (open_now.empty()) break;
        std::size_t round_recovered = 0;
        for (const std::size_t failed : open_now) {
            if (stopped()) return report;
            if (!open_of(states[failed])) continue;
            if (states[failed].walls.empty() && states[failed].wall_items.empty()) {
                const std::size_t diag_mark = world.mark();
                const State diag_before = states[failed];
                route(talks, states[failed], false);
                if (states[failed].outcome.joined < diag_before.outcome.joined) {
                    world.rollback(diag_mark);
                    states[failed] = diag_before;
                    lanes_dirty = true;
                } else if (!open_of(states[failed])) {
                    ++round_recovered;
                    continue;
                }
            }
            const auto build_hard_firm = [&]() {
                std::vector<std::size_t> hard_firm;
                for (std::size_t s_i = 0; s_i < states.size(); ++s_i) {
                    if (s_i == failed) continue;
                    const State& oth = states[s_i];
                    if (oth.coupled) {
                        hard_firm.insert(hard_firm.end(), oth.items.begin(), oth.items.end());
                        for (const std::vector<std::size_t>& st_ids : oth.stubs) hard_firm.insert(hard_firm.end(), st_ids.begin(), st_ids.end());
                        continue;
                    }
                    const NetClass& onc = board.rules.classes[board.nets[static_cast<std::size_t>(oth.job.net)].net_class];
                    const Nm o_drill = board.rules.vias[onc.via].drill;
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
                std::sort(hard_firm.begin(), hard_firm.end());
                hard_firm.erase(std::unique(hard_firm.begin(), hard_firm.end()), hard_firm.end());
                return hard_firm;
            };
            std::vector<std::optional<std::size_t>> target_terms;
            if (states[failed].job.plane) {
                for (std::size_t t_i = 0; t_i < states[failed].done.size(); ++t_i) {
                    if (!states[failed].done[t_i] && (t_i >= states[failed].taps.size() || states[failed].taps[t_i].empty()))
                        target_terms.push_back(t_i);
                }
            } else {
                target_terms.push_back(std::nullopt);
            }
            for (const std::optional<std::size_t> target_term : target_terms) {
                if (!open_of(states[failed])) break;
                if (target_term && states[failed].done[*target_term]) continue;
                const std::vector<std::size_t> hard_firm = build_hard_firm();
                std::vector<std::size_t> tried_blocker_items;
                std::vector<std::size_t> saved_pour_blockers;
                std::vector<Item> collected_pour_probes;
                const std::size_t sat_probe_cap = static_cast<std::size_t>(caged_sat_probe_cap.value);
                const auto collect_probes = [&](const SearchResult& sr) {
                    for (const Item& p : sr.pour_probes) {
                        if (collected_pour_probes.size() >= sat_probe_cap) break;
                        if (std::none_of(collected_pour_probes.begin(), collected_pour_probes.end(), [&](const Item& prev) {
                                return prev.shape.core[0] == p.shape.core[0];
                            })) {
                            collected_pour_probes.push_back(p);
                        }
                    }
                };
                const std::size_t plain_dir_tries = static_cast<std::size_t>(caged_dir_tries_plain.value);
                const std::size_t pour_dir_tries = static_cast<std::size_t>(caged_dir_tries_pour.value);
                for (std::size_t dir_try = 0; dir_try < (saved_pour_blockers.empty() ? plain_dir_tries : pour_dir_tries) && open_of(states[failed]); ++dir_try) {
                    if (target_term && states[failed].done[*target_term]) break;
                    std::vector<std::size_t> hit_items;
                    std::vector<std::size_t> self_pour_hits;
                    std::vector<int> blocker_nets;
                    {
                        State& open_st = states[failed];
                        SearchSetup probe_s = talks.search;
                        probe_s.soft_from = board.fixed.size();
                        probe_s.firm = hard_firm;
                        probe_s.firm.insert(probe_s.firm.end(), tried_blocker_items.begin(), tried_blocker_items.end());
                        std::sort(probe_s.firm.begin(), probe_s.firm.end());
                        probe_s.firm.erase(std::unique(probe_s.firm.begin(), probe_s.firm.end()), probe_s.firm.end());
                        probe_s.lanes.clear();
                        probe_s.narrowest = true;
                        probe_s.strict_dam = false;
                        probe_s.collect_pour_blockers_on_soft = true;
                        const auto record_probe = [&](const SearchResult& pr) {
                            for (const std::size_t cid : pr.crossed)
                                if (cid >= board.fixed.size() && world.present(cid) && world.item(cid).net != open_st.job.net &&
                                    !std::binary_search(probe_s.firm.begin(), probe_s.firm.end(), cid)) {
                                    hit_items.push_back(cid);
                                    const int cn = world.item(cid).net;
                                    if (std::find(blocker_nets.begin(), blocker_nets.end(), cn) == blocker_nets.end()) blocker_nets.push_back(cn);
                                }
                            for (const std::size_t bid : pr.blockers)
                                if (bid >= board.fixed.size() && world.present(bid) && world.item(bid).net != open_st.job.net &&
                                    !std::binary_search(probe_s.firm.begin(), probe_s.firm.end(), bid)) {
                                    hit_items.push_back(bid);
                                    const int bn = world.item(bid).net;
                                    if (std::find(blocker_nets.begin(), blocker_nets.end(), bn) == blocker_nets.end()) blocker_nets.push_back(bn);
                                }
                        };
                        const auto has_usable_blocker = [&]() {
                            return std::any_of(blocker_nets.begin(), blocker_nets.end(), [&](int bn) {
                                const auto fit = index_of.find(bn);
                                return fit != index_of.end() && fit->second != failed && !states[fit->second].coupled;
                            });
                        };
                        if (target_term) {
                            const std::size_t t_i = *target_term;
                            const std::vector<std::size_t> t_sources = with_stubs(open_st, t_i);
                            const SearchResult pr = find_plane_drop(world, probe_s, open_st.job.net, t_sources);
                            report.opened += pr.opened;
                            collect_probes(pr);
                            if (!pr.pour_blockers.empty()) {
                                const NetClass& open_nc = board.rules.classes[board.nets[static_cast<std::size_t>(open_st.job.net)].net_class];
                                const Nm open_drill = board.rules.vias[open_nc.via].drill;
                                for (const std::size_t pid : pr.pour_blockers) {
                                    if (pid < board.fixed.size() || !world.present(pid)) continue;
                                    if (std::binary_search(probe_s.firm.begin(), probe_s.firm.end(), pid)) continue;
                                    const Item& pit = world.item(pid);
                                    if (pit.kind != ItemKind::via) continue;
                                    if (pit.net != open_st.job.net) {
                                        if (pit.net == no_net) continue;
                                        const auto fit = index_of.find(pit.net);
                                        if (fit == index_of.end() || fit->second == failed || states[fit->second].coupled) continue;
                                        if (std::find(hit_items.begin(), hit_items.end(), pid) == hit_items.end()) hit_items.push_back(pid);
                                        if (std::find(blocker_nets.begin(), blocker_nets.end(), pit.net) == blocker_nets.end()) blocker_nets.push_back(pit.net);
                                    } else if (self_pour_hits.size() < static_cast<std::size_t>(caged_self_pour_cap.value)) {
                                        if (std::find(self_pour_hits.begin(), self_pour_hits.end(), pid) != self_pour_hits.end()) continue;
                                        bool has_movable_owner = false;
                                        bool has_protected_owner = false;
                                        for (std::size_t other_term = 0; other_term < open_st.drops.size(); ++other_term) {
                                            if (other_term >= open_st.done.size() || !open_st.done[other_term]) continue;
                                            if (std::find(open_st.drops[other_term].begin(), open_st.drops[other_term].end(), pid) == open_st.drops[other_term].end()) continue;
                                            const bool term_protected = other_term == t_i ||
                                                                        (other_term < open_st.held.size() && open_st.held[other_term]) ||
                                                                        (other_term < open_st.taps.size() && !open_st.taps[other_term].empty()) ||
                                                                        (other_term < open_st.amps.size() && vias_for(open_st.amps[other_term], open_drill) > 1);
                                            if (term_protected) {
                                                has_protected_owner = true;
                                                break;
                                            }
                                            has_movable_owner = true;
                                        }
                                        if (has_movable_owner && !has_protected_owner) self_pour_hits.push_back(pid);
                                    }
                                }
                                if (!has_usable_blocker() && self_pour_hits.empty()) record_probe(pr);
                            } else {
                                record_probe(pr);
                            }
                            const bool need_lean = pr.pour_blockers.empty()
                                ? (!pr.path || !has_usable_blocker())
                                : (!has_usable_blocker() && self_pour_hits.empty());
                            if (need_lean) {
                                std::vector<std::size_t> lean_tree;
                                const NetClass& entry = board.rules.classes[board.nets[static_cast<std::size_t>(open_st.job.net)].net_class];
                                const Nm outer_skin = board.rules.layers.front().copper;
                                const auto heavy_drop = [&](double amps) {
                                    return amps > 0 && (vias_for(amps, board.rules.vias[entry.via].drill) > 1 || (outer_skin > 0 && width_for(amps, outer_skin, false) > entry.track));
                                };
                                const bool light_pin = t_i >= open_st.amps.size() || !heavy_drop(open_st.amps[t_i]);
                                for (std::size_t other = 0; other < open_st.done.size(); ++other) {
                                    if (other != t_i && open_st.done[other] && (open_st.taps.empty() || open_st.taps[other].empty())) {
                                        if (light_pin && other < open_st.amps.size() && heavy_drop(open_st.amps[other])) continue;
                                        const std::vector<std::size_t> reached = with_stubs(open_st, other);
                                        lean_tree.insert(lean_tree.end(), reached.begin(), reached.end());
                                        lean_tree.insert(lean_tree.end(), open_st.drops[other].begin(), open_st.drops[other].end());
                                    }
                                }
                                if (!light_pin || lean_tree.empty()) lean_tree.insert(lean_tree.end(), open_st.job.planted.begin(), open_st.job.planted.end());
                                std::unordered_set<std::size_t> existing(lean_tree.begin(), lean_tree.end());
                                if (!lean_tree.empty()) {
                                    for (const std::size_t cid : copper_from(world, open_st.job.net, lean_tree)) existing.insert(cid);
                                }
                                for (const std::size_t vid : standalone_plane_vias(world, open_st.job.net, existing)) {
                                    lean_tree.push_back(vid);
                                    existing.insert(vid);
                                }
                                trim_local_lean_tree(world, open_st.job.terminals[t_i].centre, lean_tree);
                                if (!lean_tree.empty()) {
                                    const SearchResult lpr = find_path(world, probe_s, open_st.job.net, t_sources, lean_tree);
                                    report.opened += lpr.opened;
                                    collect_probes(lpr);
                                    record_probe(lpr);
                                }
                            }
                            if (dir_try == 0 && !has_usable_blocker() && self_pour_hits.empty()) {
                                for (const std::size_t wid : open_st.wall_items)
                                    if (wid >= board.fixed.size() && world.present(wid) && !std::binary_search(probe_s.firm.begin(), probe_s.firm.end(), wid))
                                        hit_items.push_back(wid);
                                for (const int wn : open_st.walls)
                                    if (std::find(blocker_nets.begin(), blocker_nets.end(), wn) == blocker_nets.end()) blocker_nets.push_back(wn);
                            }
                        } else {
                            bool ran_pour_unblock = false;
                            if (dir_try == 1 && !saved_pour_blockers.empty()) {
                                for (const std::size_t pid : saved_pour_blockers) {
                                    if (pid < board.fixed.size() || !world.present(pid)) continue;
                                    if (std::binary_search(probe_s.firm.begin(), probe_s.firm.end(), pid)) continue;
                                    const Item& pit = world.item(pid);
                                    if (pit.kind != ItemKind::via || pit.net == open_st.job.net || pit.net == no_net) continue;
                                    const auto fit = index_of.find(pit.net);
                                    if (fit == index_of.end() || fit->second == failed || states[fit->second].coupled) continue;
                                    if (std::find(blocker_nets.begin(), blocker_nets.end(), pit.net) == blocker_nets.end()) {
                                        if (blocker_nets.size() >= max_caged_blockers) continue;
                                        blocker_nets.push_back(pit.net);
                                    }
                                    if (std::find(hit_items.begin(), hit_items.end(), pid) == hit_items.end()) hit_items.push_back(pid);
                                }
                                if (!blocker_nets.empty()) ran_pour_unblock = true;
                                else hit_items.clear();
                            }
                            if (!ran_pour_unblock) {
                                std::vector<std::size_t> joined_tree;
                                std::vector<std::size_t> unjoined_terms;
                                const std::vector<std::size_t> root_reach = copper_from(world, open_st.job.net, with_stubs(open_st, 0));
                                for (std::size_t t_i = 0; t_i < open_st.job.terminals.size(); ++t_i) {
                                    if (!open_st.taps.empty() && !open_st.taps[t_i].empty()) continue;
                                    if (std::binary_search(root_reach.begin(), root_reach.end(), open_st.job.terminals[t_i].items.front())) {
                                        const std::vector<std::size_t> ws = with_stubs(open_st, t_i);
                                        joined_tree.insert(joined_tree.end(), ws.begin(), ws.end());
                                    } else {
                                        unjoined_terms.push_back(t_i);
                                    }
                                }
                                joined_tree.insert(joined_tree.end(), open_st.items.begin(), open_st.items.end());
                                for (const std::size_t ut : unjoined_terms) {
                                    if (joined_tree.empty()) break;
                                    const SearchResult pr = find_path(world, probe_s, open_st.job.net, with_stubs(open_st, ut), joined_tree);
                                    report.opened += pr.opened;
                                    collect_probes(pr);
                                    record_probe(pr);
                                    if (dir_try == 0) {
                                        for (const std::size_t pid : pr.pour_blockers) {
                                            if (std::find(saved_pour_blockers.begin(), saved_pour_blockers.end(), pid) == saved_pour_blockers.end())
                                                saved_pour_blockers.push_back(pid);
                                        }
                                    }
                                }
                                if (dir_try == 0) {
                                    for (const std::size_t wid : open_st.wall_items)
                                        if (wid >= board.fixed.size() && world.present(wid) && !std::binary_search(probe_s.firm.begin(), probe_s.firm.end(), wid))
                                            hit_items.push_back(wid);
                                    for (const int wn : open_st.walls)
                                        if (std::find(blocker_nets.begin(), blocker_nets.end(), wn) == blocker_nets.end()) blocker_nets.push_back(wn);
                                }
                            }
                        }
                    }
                    std::vector<std::size_t> blockers;
                    for (const int bnet : blocker_nets) {
                        if (blockers.size() >= max_caged_blockers) break;
                        const auto fit = index_of.find(bnet);
                        if (fit == index_of.end() || fit->second == failed || states[fit->second].coupled) continue;
                        if (std::find(blockers.begin(), blockers.end(), fit->second) != blockers.end()) continue;
                        blockers.push_back(fit->second);
                    }
                    if (blockers.empty() && self_pour_hits.empty()) break;
                    const auto record_tried = [&]() {
                        for (const std::size_t hid : hit_items)
                            if (hid >= board.fixed.size() && world.present(hid)) tried_blocker_items.push_back(hid);
                        for (const std::size_t sid : self_pour_hits)
                            if (sid >= board.fixed.size() && world.present(sid)) tried_blocker_items.push_back(sid);
                    };
                    const std::size_t rec_mark = world.mark(), rec_had = joined_now();
                    const std::pair<std::size_t, std::size_t> rec_faults = faults_at_start();
                    const std::vector<State> rec_states = states;
                    const std::vector<Lane> rec_all_lanes = all_lanes;
                    const std::vector<double> rec_tolls = tolls;
                    const CongestionMap rec_congestion = congestion;
                    const std::set<std::size_t> hit_set(hit_items.begin(), hit_items.end());
                    std::set<std::size_t> lifted_stubs;
                    std::set<int> blocker_net_set;
                    bool lifted_any = false;
                    for (const std::size_t b_idx : blockers) {
                        State& bst = states[b_idx];
                        blocker_net_set.insert(bst.job.net);
                        const NetClass& bnc = board.rules.classes[board.nets[static_cast<std::size_t>(bst.job.net)].net_class];
                        const Nm b_drill = board.rules.vias[bnc.via].drill;
                        if (bst.job.plane) {
                            std::vector<std::size_t> plane_hits;
                            for (std::size_t t_i = 0; t_i < bst.drops.size(); ++t_i) {
                                if (!bst.done[t_i]) continue;
                                if ((!bst.held.empty() && bst.held[t_i]) || (t_i < bst.taps.size() && !bst.taps[t_i].empty())) continue;
                                if (t_i < bst.amps.size() && vias_for(bst.amps[t_i], b_drill) > 1) continue;
                                const bool hit_d = std::any_of(bst.drops[t_i].begin(), bst.drops[t_i].end(), [&](std::size_t id) { return hit_set.count(id) != 0; });
                                const bool hit_s = t_i < bst.stubs.size() && std::any_of(bst.stubs[t_i].begin(), bst.stubs[t_i].end(), [&](std::size_t id) { return hit_set.count(id) != 0; });
                                if (hit_d || hit_s) {
                                    plane_hits.insert(plane_hits.end(), bst.drops[t_i].begin(), bst.drops[t_i].end());
                                    if (hit_s) {
                                        for (const std::size_t sid : bst.stubs[t_i]) {
                                            lifted_stubs.insert(sid);
                                            if (world.present(sid)) world.remove(sid);
                                        }
                                        bst.stubs[t_i].clear();
                                        lifted_any = true;
                                    }
                                }
                            }
                            if (!plane_hits.empty()) {
                                lift_drops(world, bst, plane_hits);
                                lifted_any = true;
                            }
                        } else {
                            if (!bst.items.empty()) {
                                lift(world, bst);
                                lifted_any = true;
                            }
                            for (std::size_t t_i = 0; t_i < bst.stubs.size(); ++t_i) {
                                if (bst.stubs[t_i].empty()) continue;
                                if ((!bst.held.empty() && bst.held[t_i]) || (t_i < bst.taps.size() && !bst.taps[t_i].empty())) continue;
                                if (std::any_of(bst.stubs[t_i].begin(), bst.stubs[t_i].end(), [&](std::size_t id) { return hit_set.count(id) != 0; })) {
                                    for (const std::size_t sid : bst.stubs[t_i]) {
                                        lifted_stubs.insert(sid);
                                        if (world.present(sid)) world.remove(sid);
                                    }
                                    bst.stubs[t_i].clear();
                                    lifted_any = true;
                                }
                            }
                        }
                    }
                    if (!self_pour_hits.empty()) {
                        lift_drops(world, states[failed], self_pour_hits);
                        lifted_any = true;
                    }
                    if (!lifted_any) {
                        world.rollback(rec_mark);
                        states = rec_states;
                        record_tried();
                        continue;
                    }
                    std::vector<Lane> live_lanes;
                    live_lanes.reserve(rec_all_lanes.size());
                    std::vector<Lane> prio_lanes;
                    prio_lanes.reserve(rec_all_lanes.size());
                    for (const Lane& ln : rec_all_lanes) {
                        if (lifted_stubs.count(ln.stub) != 0) continue;
                        live_lanes.push_back(ln);
                        if (blocker_net_set.count(ln.net) == 0 && ln.net != states[failed].job.net) prio_lanes.push_back(ln);
                    }
                    init_active_lanes(prio_lanes);
                    const std::size_t failed_joined_before = rec_states[failed].outcome.joined;
                    RunSetup prio = talks;
                    prio.negotiate = false;
                    prio.search.firm.clear();
                    route(prio, states[failed], false);
                    if (open_of(states[failed]) && prio.search.strict_dam) {
                        RunSetup relaxed_prio = prio;
                        relaxed_prio.search.strict_dam = false;
                        route(relaxed_prio, states[failed], false);
                    }
                    init_active_lanes(live_lanes);
                    if (states[failed].outcome.joined <= failed_joined_before) {
                        world.rollback(rec_mark);
                        states = rec_states;
                        init_active_lanes(rec_all_lanes);
                        tolls = rec_tolls;
                        congestion = rec_congestion;
                        known_faults = rec_faults;
                        record_tried();
                        continue;
                    }
                    std::deque<std::size_t> b_queue;
                    std::vector<char> b_queued(states.size(), 0);
                    for (const std::size_t b_idx : blockers) {
                        RunSetup clean_reroute = talks;
                        clean_reroute.negotiate = false;
                        clean_reroute.search.firm = states[failed].items;
                        std::sort(clean_reroute.search.firm.begin(), clean_reroute.search.firm.end());
                        route(clean_reroute, states[b_idx], false);
                        if (open_of(states[b_idx]) && clean_reroute.search.strict_dam) {
                            clean_reroute.search.strict_dam = false;
                            route(clean_reroute, states[b_idx], false);
                        }
                        if (open_of(states[b_idx])) {
                            b_queued[b_idx] = 1;
                            b_queue.push_back(b_idx);
                        }
                    }
                    std::size_t sub_ripped = 0;
                    if (!b_queue.empty()) {
                        std::vector<std::size_t> b_requeues(states.size(), 0);
                        b_requeues[failed] = end_requeue;
                        if (!run_queue(setup.passes + end_rounds + caged_round, end_cap, end_requeue, false, true, b_queue, b_queued, b_requeues, sub_ripped))
                            return report;
                    }
                    for (State& st : states) {
                        if (!open_of(st)) continue;
                        const std::size_t m = world.mark();
                        const State plain = st;
                        route(talks, st, false);
                        if (st.outcome.joined < plain.outcome.joined) {
                            world.rollback(m);
                            st = plain;
                            lanes_dirty = true;
                        }
                    }
                    const std::size_t now = joined_now();
                    const std::pair<std::size_t, std::size_t> found_faults = now > rec_had ? faults_now() : rec_faults;
                    if (now > rec_had && found_faults.first <= rec_faults.first && (now < total_links || found_faults.second <= rec_faults.second)) {
                        known_faults = found_faults;
                        report.ripped += blockers.size() + sub_ripped;
                        ++round_recovered;
                        tell("caged recovery round " + std::to_string(caged_round + 1) + " kept " + name_of(failed) + ": joined " +
                             std::to_string(now) + " against " + std::to_string(rec_had) + ", faults " + std::to_string(found_faults.second));
                        break;
                    } else {
                        world.rollback(rec_mark);
                        states = rec_states;
                        init_active_lanes(rec_all_lanes);
                        tolls = rec_tolls;
                        congestion = rec_congestion;
                        known_faults = rec_faults;
                        record_tried();
                    }
                }
                if (open_of(states[failed]) && (!target_term || !states[failed].done[*target_term])) {
                    if (collected_pour_probes.empty()) {
                        const State& open_st = states[failed];
                        SearchSetup probe_s = talks.search;
                        probe_s.soft_from = board.fixed.size();
                        probe_s.firm = hard_firm;
                        probe_s.lanes.clear();
                        probe_s.narrowest = true;
                        probe_s.strict_dam = false;
                        probe_s.need_blockers = true;
                        probe_s.collect_pour_blockers_on_soft = true;
                        if (target_term) {
                            const std::size_t t_i = *target_term;
                            const std::vector<std::size_t> t_sources = with_stubs(open_st, t_i);
                            const SearchResult pr = find_plane_drop(world, probe_s, open_st.job.net, t_sources);
                            report.opened += pr.opened;
                            collect_probes(pr);
                            if (collected_pour_probes.empty()) {
                                std::vector<std::size_t> lean_tree;
                                const NetClass& entry = board.rules.classes[board.nets[static_cast<std::size_t>(open_st.job.net)].net_class];
                                const Nm outer_skin = board.rules.layers.front().copper;
                                const auto heavy_drop = [&](double amps) {
                                    return amps > 0 && (vias_for(amps, board.rules.vias[entry.via].drill) > 1 || (outer_skin > 0 && width_for(amps, outer_skin, false) > entry.track));
                                };
                                const bool light_pin = t_i >= open_st.amps.size() || !heavy_drop(open_st.amps[t_i]);
                                for (std::size_t other = 0; other < open_st.done.size(); ++other) {
                                    if (other != t_i && open_st.done[other] && (open_st.taps.empty() || open_st.taps[other].empty())) {
                                        if (light_pin && other < open_st.amps.size() && heavy_drop(open_st.amps[other])) continue;
                                        const std::vector<std::size_t> reached = with_stubs(open_st, other);
                                        lean_tree.insert(lean_tree.end(), reached.begin(), reached.end());
                                        lean_tree.insert(lean_tree.end(), open_st.drops[other].begin(), open_st.drops[other].end());
                                    }
                                }
                                if (!light_pin || lean_tree.empty()) lean_tree.insert(lean_tree.end(), open_st.job.planted.begin(), open_st.job.planted.end());
                                std::unordered_set<std::size_t> existing(lean_tree.begin(), lean_tree.end());
                                if (!lean_tree.empty()) {
                                    for (const std::size_t cid : copper_from(world, open_st.job.net, lean_tree)) existing.insert(cid);
                                }
                                for (const std::size_t vid : standalone_plane_vias(world, open_st.job.net, existing)) {
                                    lean_tree.push_back(vid);
                                    existing.insert(vid);
                                }
                                trim_local_lean_tree(world, open_st.job.terminals[t_i].centre, lean_tree);
                                if (!lean_tree.empty()) {
                                    const SearchResult lpr = find_path(world, probe_s, open_st.job.net, t_sources, lean_tree);
                                    report.opened += lpr.opened;
                                    collect_probes(lpr);
                                }
                            }
                        } else {
                            std::vector<std::size_t> joined_tree;
                            std::vector<std::size_t> unjoined_terms;
                            const std::vector<std::size_t> root_reach = copper_from(world, open_st.job.net, with_stubs(open_st, 0));
                            for (std::size_t t_i = 0; t_i < open_st.job.terminals.size(); ++t_i) {
                                if (!open_st.taps.empty() && !open_st.taps[t_i].empty()) continue;
                                if (std::binary_search(root_reach.begin(), root_reach.end(), open_st.job.terminals[t_i].items.front())) {
                                    const std::vector<std::size_t> ws = with_stubs(open_st, t_i);
                                    joined_tree.insert(joined_tree.end(), ws.begin(), ws.end());
                                } else {
                                    unjoined_terms.push_back(t_i);
                                }
                            }
                            joined_tree.insert(joined_tree.end(), open_st.items.begin(), open_st.items.end());
                            for (const std::size_t ut : unjoined_terms) {
                                if (joined_tree.empty()) break;
                                const SearchResult pr = find_path(world, probe_s, open_st.job.net, with_stubs(open_st, ut), joined_tree);
                                report.opened += pr.opened;
                                collect_probes(pr);
                            }
                        }
                    }
                    std::vector<SaturatedPourPin> sat_pins;
                    const std::size_t sat_pin_cap = static_cast<std::size_t>(caged_sat_pin_cap.value);
                    for (const Item& probe : collected_pour_probes) {
                        if (sat_pins.size() >= sat_pin_cap) break;
                        for (const SaturatedPourPin& sp : world.saturated_pour_pins(probe)) {
                            if (sp.pads.empty() || sp.net == no_net) continue;
                            const bool dup = std::any_of(sat_pins.begin(), sat_pins.end(), [&](const SaturatedPourPin& prev) {
                                return prev.net == sp.net && prev.layer == sp.layer && prev.pads.front() == sp.pads.front();
                            });
                            if (!dup) {
                                sat_pins.push_back(sp);
                                if (sat_pins.size() >= sat_pin_cap) break;
                            }
                        }
                    }
                    tell("caged recovery round " + std::to_string(caged_round + 1) + " saturated pour check for " + name_of(failed) +
                         ": probes=" + std::to_string(collected_pour_probes.size()) + " sat_pins=" + std::to_string(sat_pins.size()));
                    for (const SaturatedPourPin& sp : sat_pins) {
                        if (lanes_dirty) rebuild_active_lanes();
                        const std::size_t rec_mark = world.mark(), rec_had = joined_now();
                        const std::pair<std::size_t, std::size_t> rec_faults = faults_at_start();
                        const std::vector<State> rec_states = states;
                        const std::vector<Lane> rec_all_lanes = all_lanes;
                        const std::vector<double> rec_tolls = tolls;
                        const CongestionMap rec_congestion = congestion;
                        SearchSetup reinforce_s = talks.search;
                        reinforce_s.lanes = active_lanes;
                        reinforce_s.firm.clear();
                        reinforce_s.soft_from = 0;
                        reinforce_s.amps = 0.0;
                        reinforce_s.narrowest = true;
                        reinforce_s.allow_single_bulk_via = true;
                        reinforce_s.strict_dam = true;
                        bool outer_thicker = false;
                        if (sp.amps > 0.0) {
                            const std::size_t pad_layer = world.item(sp.pads.front()).first;
                            const NetClass& nc = board.rules.classes[board.nets[static_cast<std::size_t>(sp.net)].net_class];
                            const Nm here = width_for(sp.amps, board.rules.layers[pad_layer].copper, pad_layer > 0 && pad_layer + 1 < board.rules.layers.size());
                            reinforce_s.min_track = std::max(nc.track, here);
                            for (std::size_t other = 0; other < board.rules.layers.size(); ++other) {
                                if (other != pad_layer && board.routable(sp.net, other) &&
                                    width_for(sp.amps, board.rules.layers[other].copper, other > 0 && other + 1 < board.rules.layers.size()) > std::max(here, nc.track)) {
                                    outer_thicker = true;
                                    break;
                                }
                            }
                        }
                        reinforce_s.surface = outer_thicker;
                        for (const std::size_t cid : copper_from(world, sp.net, sp.pads)) {
                            if (world.present(cid) && world.item(cid).kind == ItemKind::via)
                                reinforce_s.spurned.push_back(world.item(cid).shape.core[0]);
                        }
                        if (target_term) {
                            const Point term_ctr = states[failed].job.terminals[*target_term].centre;
                            const double spurn_r = static_cast<double>(caged_sat_pocket_spurn.value);
                            for (const Item& p : collected_pour_probes) {
                                if (length_of(p.shape.core[0], term_ctr) <= spurn_r)
                                    reinforce_s.spurned.push_back(p.shape.core[0]);
                            }
                        }
                        std::vector<std::size_t> added_all;
                        double added_len = 0.0;
                        std::size_t added_vias = 0;
                        bool improved = false;
                        const std::size_t stitch_cap = static_cast<std::size_t>(caged_sat_stitch_cap.value);
                        for (std::size_t step = 0; step < stitch_cap; ++step) {
                            const std::size_t step_mark = world.mark();
                            SearchResult extra_found;
                            std::vector<std::size_t> extra_added;
                            auto try_stitch = [&]() {
                                extra_added.clear();
                                return lay_loaded(world, reinforce_s, sp.net, sp.pads, {}, true, false, extra_added, extra_found, report.opened) && !extra_added.empty();
                            };
                            bool laid_stitch = try_stitch();
                            if (!laid_stitch && reinforce_s.strict_dam) {
                                reinforce_s.strict_dam = false;
                                laid_stitch = try_stitch();
                            }
                            if (!laid_stitch && !reinforce_s.lanes.empty()) {
                                reinforce_s.lanes.clear();
                                laid_stitch = try_stitch();
                            }
                            if (!laid_stitch && reinforce_s.pitch > board.rules.least_track / 2) {
                                reinforce_s.pitch = std::max<Nm>(board.rules.least_track / 2, reinforce_s.pitch / 2);
                                laid_stitch = try_stitch();
                            }
                            if (!laid_stitch) {
                                tell("caged recovery sat stitch step " + std::to_string(step) + " on " +
                                     board.nets[static_cast<std::size_t>(sp.net)].name + ": no stitch site (" + extra_found.note + ")");
                                break;
                            }
                            bool lands_on_layer = false;
                            Point via_pt{};
                            for (const std::size_t aid : extra_added) {
                                const Item& it = world.item(aid);
                                if (it.kind == ItemKind::via) {
                                    via_pt = it.shape.core[0];
                                    if (it.first <= sp.layer && sp.layer <= it.last &&
                                        sp.layer < board.rules.layers.size() && board.rules.layers[sp.layer].kind == LayerKind::plane &&
                                        board.rules.layers[sp.layer].holds(sp.net, it.shape.core[0], it.shape.radius, world.plane(sp.layer))) {
                                        lands_on_layer = true;
                                        break;
                                    }
                                }
                            }
                            const bool pour_ok = lands_on_layer && world.pour_holds(sp.net);
                            const bool load_ok = pour_ok && load_of(world, extra_added, BranchCluster::finished).sound;
                            if (!load_ok) {
                                tell("caged recovery sat stitch step " + std::to_string(step) + " on " +
                                     board.nets[static_cast<std::size_t>(sp.net)].name + " @" +
                                     std::to_string(layout::to_mm(via_pt.x)) + "," + std::to_string(layout::to_mm(via_pt.y)) +
                                     " rejected: lands=" + std::to_string(lands_on_layer) +
                                     " pour=" + std::to_string(pour_ok) + " load=" + std::to_string(load_ok));
                                for (const std::size_t aid : extra_added) {
                                    if (world.item(aid).kind == ItemKind::via)
                                        reinforce_s.spurned.push_back(world.item(aid).shape.core[0]);
                                }
                                world.rollback(step_mark);
                                continue;
                            }
                            added_all.insert(added_all.end(), extra_added.begin(), extra_added.end());
                            if (extra_found.path) added_len += extra_found.path->length;
                            for (const std::size_t aid : extra_added) {
                                if (world.item(aid).kind == ItemKind::via) {
                                    reinforce_s.spurned.push_back(world.item(aid).shape.core[0]);
                                    ++added_vias;
                                }
                            }
                            const std::size_t after_stitch_mark = world.mark();
                            const State saved_failed_state = states[failed];
                            RunSetup prio = talks;
                            prio.negotiate = false;
                            prio.search.firm.clear();
                            prio.search.soft_from = 0;
                            route(prio, states[failed], false);
                            if (open_of(states[failed]) && prio.search.strict_dam) {
                                RunSetup relaxed_prio = prio;
                                relaxed_prio.search.strict_dam = false;
                                route(relaxed_prio, states[failed], false);
                            }
                            if (open_of(states[failed]) && prio.search.pitch > board.rules.least_track / 2) {
                                RunSetup fine_prio = prio;
                                fine_prio.search.strict_dam = false;
                                fine_prio.search.narrowest = true;
                                fine_prio.search.pitch = std::max<Nm>(board.rules.least_track / 2, prio.search.pitch / 2);
                                route(fine_prio, states[failed], false);
                            }
                            const std::size_t now = joined_now();
                            tell("caged recovery sat stitch step " + std::to_string(step) + " on " +
                                 board.nets[static_cast<std::size_t>(sp.net)].name + " @" +
                                 std::to_string(layout::to_mm(via_pt.x)) + "," + std::to_string(layout::to_mm(via_pt.y)) +
                                 ": joined=" + std::to_string(now) + "/" + std::to_string(rec_had));
                            if (now > rec_had) {
                                const auto sp_it = index_of.find(sp.net);
                                if (sp_it != index_of.end()) {
                                    State& sp_st = states[sp_it->second];
                                    sp_st.items.insert(sp_st.items.end(), added_all.begin(), added_all.end());
                                    sp_st.outcome.length += added_len;
                                    sp_st.outcome.vias += added_vias;
                                    if (sp_st.job.plane) {
                                        const std::vector<std::size_t> sp_comp = copper_from(world, sp.net, sp.pads);
                                        for (std::size_t t = 0; t < sp_st.job.terminals.size(); ++t) {
                                            if (t < sp_st.done.size() && sp_st.done[t] && !sp_st.job.terminals[t].items.empty() &&
                                                std::binary_search(sp_comp.begin(), sp_comp.end(), sp_st.job.terminals[t].items.front())) {
                                                sp_st.drops[t].insert(sp_st.drops[t].end(), added_all.begin(), added_all.end());
                                                break;
                                            }
                                        }
                                    }
                                }
                                const std::pair<std::size_t, std::size_t> found_faults = faults_now();
                                if (found_faults.first <= rec_faults.first && (now < total_links || found_faults.second <= rec_faults.second)) {
                                    known_faults = found_faults;
                                    lanes_dirty = true;
                                    ++round_recovered;
                                    improved = true;
                                    tell("caged recovery round " + std::to_string(caged_round + 1) + " reinforced saturated pour pin on " +
                                         board.nets[static_cast<std::size_t>(sp.net)].name + " to close " + name_of(failed) + ": joined " +
                                         std::to_string(now) + " against " + std::to_string(rec_had) + ", faults " + std::to_string(found_faults.second));
                                }
                                break;
                            }
                            world.rollback(after_stitch_mark);
                            states[failed] = saved_failed_state;
                            lanes_dirty = true;
                        }
                        if (improved) break;
                        world.rollback(rec_mark);
                        states = rec_states;
                        init_active_lanes(rec_all_lanes);
                        tolls = rec_tolls;
                        congestion = rec_congestion;
                        known_faults = rec_faults;
                    }
                }
            }
        }
        if (round_recovered == 0) break;
    }
    stage("negotiation rounds", joined_now());
    }
    if (stated.stop_after == RouteStage::negotiate) {
        if (!stated.checkpoint_out.empty()) save_stage_checkpoint(RouteStage::negotiate);
        return finish_report(false);
    }
    if (start_stage < RouteStage::pre_cleanup) {
    RunSetup exact = setup;
    exact.search.greed = constants::tidy_greed.value;
    const auto weight = [&](const NetOutcome& outcome) { return outcome.length + static_cast<double>(outcome.vias) * static_cast<double>(setup.search.via); };
    const bool tidying = setup.tidy && joined_now() == links_now();
    for (std::size_t round = 0; tidying && round < static_cast<std::size_t>(constants::tidy_rounds.value); ++round) {
        const std::size_t tidy_mark = world.mark();
        const std::vector<State> tidy_states = states;
        const std::pair<std::size_t, std::size_t> tidy_faults = faults_at_start();
        const double saved_before = report.tidy_saved;
        std::size_t better = 0;
        for (State& state : states) {
            const bool has_coupled = std::any_of(state.paths.begin(), state.paths.end(), [](const State::Laid& laid) { return laid.coupled; });
            if (state.job.plane || state.coupled || state.kelvin_coupled || has_coupled || (state.resumed && !setup.tidy_resumed) || state.outcome.joined != state.outcome.links || state.items.empty()) continue;
            const std::size_t mark = world.mark();
            const State before = state;
            lift(world, state);
            lanes_dirty = true;
            route(exact, state, false);
            if (state.outcome.joined == before.outcome.joined && weight(state.outcome) < weight(before.outcome)) {
                report.tidy_saved += weight(before.outcome) - weight(state.outcome);
                ++better;
                continue;
            }
            world.rollback(mark);
            state = before;
            lanes_dirty = true;
        }
        if (better > 0) {
            const std::pair<std::size_t, std::size_t> after_faults = faults_now();
            if (after_faults.first > tidy_faults.first || after_faults.second > tidy_faults.second) {
                world.rollback(tidy_mark);
                states = tidy_states;
                lanes_dirty = true;
                report.tidy_saved = saved_before;
                known_faults = tidy_faults;
                tell("tidy round " + std::to_string(round + 1) + " rolled back: faults " + std::to_string(after_faults.second) + " against " + std::to_string(tidy_faults.second));
                break;
            }
            known_faults = after_faults;
        }
        report.tidied += better;
        tell("tidy round " + std::to_string(round + 1) + ": " + std::to_string(better) + " nets made shorter, lattice points " + std::to_string(report.opened));
        if (better == 0) break;
    }
    stage("tidy", joined_now());
    if (!board.bus_matches.empty() && joined_now() == links_now()) {
        const std::size_t bus_mark = world.mark();
        const std::vector<State> bus_states = states;
        const std::pair<std::size_t, std::size_t> bus_faults = faults_at_start();
        const std::size_t before_world_size = world.size();
        const MeanderReport matched = match_buses(world);
        bool rolled_back = false;
        if (matched.waves > 0) {
            const std::pair<std::size_t, std::size_t> after_faults = faults_now();
            if (after_faults.first > bus_faults.first || after_faults.second > bus_faults.second) {
                world.rollback(bus_mark);
                states = bus_states;
                known_faults = bus_faults;
                rolled_back = true;
                tell("bus length matching rolled back: faults " + std::to_string(after_faults.second) + " against " + std::to_string(bus_faults.second));
            } else {
                known_faults = after_faults;
                std::map<int, std::vector<std::size_t>> added_by_net;
                for (std::size_t id = before_world_size; id < world.size(); ++id)
                    if (world.present(id) && world.item(id).net != no_net) added_by_net[world.item(id).net].push_back(id);
                for (State& state : states) {
                    const auto added_it = added_by_net.find(state.job.net);
                    const bool touched = added_it != added_by_net.end() ||
                                         std::any_of(state.items.begin(), state.items.end(), [&](std::size_t id) { return matched.replaced.count(id) != 0 || !world.present(id); });
                    if (!touched) continue;
                    NetAudit audit(world, state);
                    std::set<std::size_t> gone;
                    for (const std::size_t id : state.items)
                        if (!world.present(id) && matched.replaced.count(id) == 0) gone.insert(id);
                    const std::vector<std::size_t> extra = added_it != added_by_net.end() ? added_it->second : std::vector<std::size_t>{};
                    audit.finish(matched.replaced, gone, extra);
                }
            }
        }
        report.bus_groups = matched.groups;
        report.meander_waves = rolled_back ? 0 : matched.waves;
        report.meander_length = rolled_back ? 0 : matched.added_length;
        report.matched_bus_groups = 0;
        for (const BusGroupSkew& group : matched.group_skews) {
            const double skew_now = rolled_back ? group.skew_before : group.skew_after;
            const std::size_t waves_now = rolled_back ? 0 : group.waves;
            const bool ok_now = skew_now <= static_cast<double>(group.tolerance);
            if (ok_now) ++report.matched_bus_groups;
            std::ostringstream row;
            row << std::fixed << std::setprecision(2) << group.name << " (" << group.members.size() << " members): skew "
                << skew_now / layout::constants::nano_scale.value << " mm (limit " << layout::to_mm(group.tolerance) << " mm)";
            if (waves_now > 0)
                row << " after " << waves_now << " meander waves (was " << group.skew_before / layout::constants::nano_scale.value << " mm)";
            if (!ok_now) row << "; OVER tolerance";
            report.bus_skews.emplace_back(skew_now, row.str());
        }
        tell("bus match: " + std::to_string(report.matched_bus_groups) + " of " + std::to_string(report.bus_groups) + " groups matched, " +
             std::to_string(report.meander_waves) + " meander waves");
        stage("bus match", joined_now());
    }
    const auto reinforce_plane_clusters = [&]() {
        std::optional<std::pair<std::size_t, std::size_t>> cur_faults;
        for (State& state : states) {
            if (!state.job.plane || state.coupled || board.references.count(state.job.net) != 0) continue;
            const int net = state.job.net;
            const std::size_t total_stated = total_stated_pads_on_net(board, net);
            std::vector<std::size_t> all_ids;
            for (std::size_t t = 0; t < state.job.terminals.size(); ++t) {
                if (!state.taps.empty() && !state.taps[t].empty()) continue;
                for (const std::size_t id : state.job.terminals[t].items)
                    if (world.present(id) && !world.item(id).sense) all_ids.push_back(id);
                if (t < state.stubs.size())
                    for (const std::size_t id : state.stubs[t])
                        if (world.present(id) && !world.item(id).sense) all_ids.push_back(id);
                if (t < state.drops.size())
                    for (const std::size_t id : state.drops[t])
                        if (world.present(id) && !world.item(id).sense) all_ids.push_back(id);
            }
            for (const std::size_t id : state.job.planted)
                if (world.present(id) && !world.item(id).sense) all_ids.push_back(id);
            for (const std::size_t id : state.items)
                if (world.present(id) && !world.item(id).sense) all_ids.push_back(id);
            std::sort(all_ids.begin(), all_ids.end());
            all_ids.erase(std::unique(all_ids.begin(), all_ids.end()), all_ids.end());
            std::set<std::size_t> seen_comp;
            for (const std::size_t seed : all_ids) {
                if (seen_comp.count(seed) != 0) continue;
                const std::vector<std::size_t> comp = copper_from(world, net, {seed});
                seen_comp.insert(comp.begin(), comp.end());
                const PlaneClusterStatus st = plane_cluster_status(world, net, comp);
                if (st.stated_count == 0 || st.planted || st.stated_count == total_stated || st.plane_vias == 0) continue;
                const bool cluster_ok = plane_cluster_sound(world, net, comp, total_stated);
                const bool pour_ok = world.pour_holds(net);
                if (cluster_ok && pour_ok) continue;
                if (!cur_faults) cur_faults = faults_at_start();
                const std::size_t before_shortfall = st.needed() > st.plane_vias ? st.needed() - st.plane_vias : std::size_t{0};
                const std::size_t comp_mark = world.mark();
                const std::size_t max_adds = std::max(before_shortfall, std::size_t{2});
                std::vector<std::size_t> added_ids;
                double added_len = 0.0;
                std::size_t added_vias = 0;
                SearchSetup drop_s = talks.search;
                drop_s.lanes = active_lanes;
                drop_s.amps = std::max(drop_s.amps, st.carried());
                drop_s.firm.clear();
                for (const std::size_t cid : comp)
                    if (world.present(cid) && world.item(cid).kind == ItemKind::via) drop_s.spurned.push_back(world.item(cid).shape.core[0]);
                std::size_t pref_layer = 0;
                Point focus_pt = centre_of(world.item(comp.front()));
                for (const std::size_t cid : comp) {
                    const Item& it = world.item(cid);
                    if (it.kind == ItemKind::pad) {
                        pref_layer = it.first;
                        focus_pt = centre_of(it);
                        break;
                    }
                }
                for (std::size_t step_i = 0; step_i < max_adds; ++step_i) {
                    const std::vector<std::size_t> cur_comp = copper_from(world, net, comp);
                    if (plane_cluster_sound(world, net, cur_comp, total_stated) && world.pour_holds(net)) break;
                    double bus_len = 0.0;
                    std::vector<std::size_t> bus_added;
                    if (try_compact_busbar_around(world, net, drop_s, st.carried(), focus_pt, cur_comp, pref_layer, Nm{2}, bus_added, bus_len, drop_s.spurned)) {
                        added_ids.insert(added_ids.end(), bus_added.begin(), bus_added.end());
                        added_len += bus_len;
                        ++added_vias;
                        continue;
                    }
                    SearchResult extra_found;
                    std::vector<std::size_t> extra_added;
                    if (!lay_loaded(world, drop_s, net, cur_comp, {}, true, false, extra_added, extra_found, report.opened)) {
                        if (!drop_s.narrowest) {
                            drop_s.narrowest = true;
                            if (!lay_loaded(world, drop_s, net, cur_comp, {}, true, false, extra_added, extra_found, report.opened)) break;
                        } else {
                            break;
                        }
                    }
                    for (const std::size_t aid : extra_added)
                        if (world.item(aid).kind == ItemKind::via) {
                            drop_s.spurned.push_back(world.item(aid).shape.core[0]);
                            ++added_vias;
                        }
                    added_ids.insert(added_ids.end(), extra_added.begin(), extra_added.end());
                    added_len += extra_found.path->length;
                }
                if (added_ids.empty()) {
                    world.rollback(comp_mark);
                    continue;
                }
                const PlaneClusterStatus after_st = plane_cluster_status(world, net, copper_from(world, net, comp));
                const std::size_t after_shortfall = after_st.needed() > after_st.plane_vias ? after_st.needed() - after_st.plane_vias : std::size_t{0};
                const bool after_pour = world.pour_holds(net);
                const bool improved = after_shortfall < before_shortfall || (!pour_ok && after_pour);
                if (!improved) {
                    world.rollback(comp_mark);
                    continue;
                }
                const std::pair<std::size_t, std::size_t> after_faults = faults_now();
                if (after_faults.first > cur_faults->first || after_faults.second > cur_faults->second) {
                    world.rollback(comp_mark);
                    continue;
                }
                *cur_faults = after_faults;
                known_faults = after_faults;
                state.items.insert(state.items.end(), added_ids.begin(), added_ids.end());
                state.outcome.length += added_len;
                state.outcome.vias += added_vias;
                for (std::size_t t = 0; t < state.job.terminals.size(); ++t) {
                    if (t < state.done.size() && state.done[t] && !state.job.terminals[t].items.empty() &&
                        std::binary_search(comp.begin(), comp.end(), state.job.terminals[t].items.front())) {
                        state.drops[t].insert(state.drops[t].end(), added_ids.begin(), added_ids.end());
                        break;
                    }
                }
            }
        }
    };
    reinforce_plane_clusters();
    }
    if (stated.stop_after == RouteStage::pre_cleanup) {
        if (!stated.checkpoint_out.empty()) save_stage_checkpoint(RouteStage::pre_cleanup);
        return finish_report(false);
    }
    if (start_stage < RouteStage::complete) {
    const bool complete_now = joined_now() == links_now();
    if (complete_now) {
        const std::size_t clean_mark = world.mark();
        const std::vector<State> clean_states = states;
        std::pair<std::size_t, std::size_t> cleanup_faults = faults_at_start();
        run_cleanup(true);
        const std::pair<std::size_t, std::size_t> after_clean = faults_now();
        if (after_clean.first > cleanup_faults.first || after_clean.second > cleanup_faults.second) {
            world.rollback(clean_mark);
            states = clean_states;
            run_cleanup(true, &cleanup_faults, faults_now);
            known_faults = cleanup_faults;
        } else {
            known_faults = after_clean;
        }
    } else {
        run_cleanup(true);
        known_faults.reset();
    }
    const auto guarded_stitch = [&](const char* label, std::size_t& counter, auto&& fn) {
        const std::size_t mark = world.mark();
        const std::size_t before_world = world.size();
        const std::size_t saved_count = counter;
        const std::size_t saved_bare = report.bare_changes.size();
        const std::pair<std::size_t, std::size_t> pre_faults = faults_at_start();
        fn();
        if (world.size() > before_world || counter > saved_count) {
            const std::pair<std::size_t, std::size_t> after = faults_now();
            if (after.first > pre_faults.first || (complete_now && after.second > pre_faults.second)) {
                world.rollback(mark);
                counter = saved_count;
                report.bare_changes.resize(saved_bare);
                known_faults = pre_faults;
                tell(std::string(label) + " rolled back: faults " + std::to_string(after.second) + " against " + std::to_string(pre_faults.second));
            } else {
                known_faults = after;
            }
        } else if (!known_faults) {
            known_faults = pre_faults;
        }
    };
    guarded_stitch("pair return stitching", report.returns, [&] {
        for (const auto& [one_idx, two_idx] : couples) {
            if (!states[one_idx].coupled || !states[two_idx].coupled) continue;
            const auto gather_ids = [&](const State& st) {
                std::vector<std::size_t> all = st.items;
                for (const std::vector<std::size_t>& stub : st.stubs) all.insert(all.end(), stub.begin(), stub.end());
                return all;
            };
            stitch_pair_returns(world, gather_ids(states[one_idx]), gather_ids(states[two_idx]),
                                board.nets[static_cast<std::size_t>(states[one_idx].job.net)].name, report, nullptr, true);
        }
    });
    if (stated.only.empty()) {
        guarded_stitch("bound return stitching", report.bound_returns, [&] {
            stitch_bound_returns(world, states, report);
        });
        if (report.bound_returns > 0) tell("stitched " + std::to_string(report.bound_returns) + " return vias for single-ended bound signal transitions");
        guarded_stitch("signal return stitching", report.signal_returns, [&] {
            stitch_signal_returns(world, states, report);
        });
        if (report.signal_returns > 0) tell("stitched " + std::to_string(report.signal_returns) + " return vias for general signal transitions");
    }
    }
    return finish_report(true);
}

}
