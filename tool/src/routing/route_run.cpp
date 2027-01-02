#include "route_run_driver_internal.hpp"

#include <algorithm>
#include <array>
#include <map>
#include <random>
#include <set>

namespace schgen::route {
using namespace run_detail;

namespace {

constexpr NamedConstant congestion_cell_pitch_mult{"congestion_cell_pitch_mult", 4, "ratio", "policy",
    "lattice pitch multiplier sizing each 3D spatial congestion history cell adaptively to routing resolution"};
constexpr NamedConstant congestion_cell_min_nm{"congestion_cell_min_nm", 300000, "nm", "policy",
    "minimum cell side for the adaptive 3D spatial congestion history grid"};
constexpr NamedConstant congestion_cell_max_nm{"congestion_cell_max_nm", 1000000, "nm", "policy",
    "maximum cell side for the adaptive 3D spatial congestion history grid"};
constexpr NamedConstant global_overuse_corridor_ratio{"global_overuse_corridor_ratio", 0.5, "ratio", "policy",
    "global overuse per link threshold above which strict global corridor enforcement is relaxed"};
[[maybe_unused]] constexpr std::array route_run_top_local_registry{
    congestion_cell_pitch_mult, congestion_cell_min_nm, congestion_cell_max_nm, global_overuse_corridor_ratio};

std::vector<State> build_initial_states(const World& world, const RunSetup& stated) {
    const Board& board = world.board();
    std::map<std::string, std::size_t> pads_named;
    for (const Item& item : board.fixed)
        if (item.kind == ItemKind::pad) ++pads_named[item.owner];
    std::vector<State> states;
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
                if (std::any_of(terminal.items.begin(), terminal.items.end(),
                                [&](std::size_t other) { return board.fixed[other].owner == tap->second; }))
                    continue;
                for (std::size_t other = 0; other < board.fixed.size(); ++other)
                    if (board.fixed[other].kind == ItemKind::pad && board.fixed[other].owner == tap->second &&
                        board.fixed[other].net == state.job.net)
                        onto.push_back(other);
            }
            state.taps.push_back(std::move(onto));
        }
        states.push_back(std::move(state));
    }
    if (!stated.only.empty()) {
        states.erase(std::remove_if(states.begin(), states.end(), [&](const State& state) {
                         return stated.only.count(board.nets[static_cast<std::size_t>(state.job.net)].name) == 0;
                     }),
                     states.end());
    }
    std::stable_sort(states.begin(), states.end(), [&](const State& a, const State& b) { return laid_before(board, a.job, b.job); });
    if (stated.order != 0) {
        std::mt19937_64 draw(stated.order);
        std::vector<std::size_t> slots;
        for (std::size_t index = 0; index < states.size(); ++index)
            if (!states[index].job.plane) slots.push_back(index);
        for (std::size_t left = slots.size(); left > 1; --left)
            std::swap(states[slots[left - 1]], states[slots[static_cast<std::size_t>(draw() % left)]]);
    }
    return states;
}

void init_couples_and_indices(DriverContext& ctx) {
    std::vector<const Job*> listed;
    listed.reserve(ctx.states.size());
    for (std::size_t i = 0; i < ctx.states.size(); ++i) {
        listed.push_back(&ctx.states[i].job);
        ctx.index_of[ctx.states[i].job.net] = i;
    }
    ctx.couples = couples_of(ctx.board, listed);
    ctx.settled.assign(ctx.couples.size(), 0);
    for (const auto& [one, two] : ctx.couples) {
        ctx.paired.insert(ctx.states[one].job.net);
        ctx.paired.insert(ctx.states[two].job.net);
    }
    for (const auto& [one, two] : ctx.board.pairs) {
        ctx.paired.insert(one);
        ctx.paired.insert(two);
    }
}

void run_stubs_stage(DriverContext& ctx) {
    const Stubs stubs = lay_stubs(ctx.world, ctx.states, ctx.setup.search.lanes, ctx.setup.search,
                                  ctx.paired, *ctx.keeper_holder, !ctx.stated.only.empty());
    tell(ctx, "exit stubs " + std::to_string(stubs.laid));
    record_part(ctx, "exit stubs");
    ctx.report.stubs = stubs.laid;
    ctx.report.inward = stubs.inward;
    ctx.report.drilled_stubs = stubs.drilled;
    ctx.report.pairs = ctx.couples.size();
}

}

RunReport route_all(World& world, const RunSetup& stated) {
    const Board& board = world.board();
    std::vector<State> initial_states = build_initial_states(world, stated);
    if (stated.lowest_clean && stated.lowest_clean->load() < stated.order) {
        RunReport stopped_report;
        stopped_report.stopped = true;
        return stopped_report;
    }
    const auto start_now = std::chrono::steady_clock::now();
    const Nm cong_cell = std::clamp(
        stated.search.pitch * static_cast<Nm>(congestion_cell_pitch_mult.value),
        static_cast<Nm>(congestion_cell_min_nm.value),
        static_cast<Nm>(congestion_cell_max_nm.value));
    DriverContext ctx{
        world, board, stated, stated, RunReport{}, std::move(initial_states), {}, {}, {}, {},
        RouteStage::start, board.fixed.size(), std::nullopt,
        std::vector<double>(board.nets.size(), 1),
        CongestionMap(board, cong_cell),
        std::nullopt, std::nullopt, {}, {}, {}, {}, {}, true,
        start_now, start_now, 0, 0, CheckReport{}, std::nullopt, {}, {}, {}, {}
    };
    ctx.state_lane_indices.resize(ctx.states.size());
    for (const ShutExit& shut : shut_exits(world))
        ctx.report.shut_pins.push_back(shut.pin + " (" + shut.blocker + ")");
    init_couples_and_indices(ctx);
    tell(ctx, "jobs " + std::to_string(ctx.states.size()) + ", pairs " + std::to_string(ctx.couples.size()));
    init_driver_bootstrap(ctx);
    const std::size_t before_stubs = (ctx.start_stage < RouteStage::stubs && ctx.setup.senses_alone) ? world.mark() : 0;
    const std::vector<State> states_before_stubs = (ctx.start_stage < RouteStage::stubs && ctx.setup.senses_alone) ? ctx.states : std::vector<State>{};
    if (ctx.start_stage < RouteStage::stubs) run_stubs_stage(ctx);
    if (auto out = maybe_stop_after(ctx, RouteStage::stubs)) return *out;
    if (ctx.start_stage < RouteStage::pairs) {
        if (auto early = run_pairs_and_global_stage(ctx)) return *early;
    }
    ctx.keeper_holder.reset();
    if (auto out = maybe_stop_after(ctx, RouteStage::pairs)) return *out;
    if (ctx.start_stage < RouteStage::senses) {
        if (auto early = run_senses_stage(ctx, before_stubs, states_before_stubs)) return *early;
    }
    if (auto out = maybe_stop_after(ctx, RouteStage::senses)) return *out;
    if (ctx.start_stage < RouteStage::first_pass) {
        if (ctx.global_holder && ctx.global_holder->report.links > 0 &&
            ctx.report.global_overuse >
                global_overuse_corridor_ratio.value * static_cast<double>(ctx.global_holder->report.links)) {
            ctx.setup.search.guide = nullptr;
        }
        if (!run_first_pass_stage(ctx)) return ctx.report;
    }
    if (auto out = maybe_stop_after(ctx, RouteStage::first_pass)) return *out;
    RunSetup talks;
    init_negotiation_talks(ctx, talks);
    if (ctx.start_stage < RouteStage::negotiate) {
        if (!run_negotiation_stage(ctx, talks)) return ctx.report;
    }
    if (auto out = maybe_stop_after(ctx, RouteStage::negotiate)) return *out;
    if (ctx.start_stage < RouteStage::pre_cleanup) run_pre_cleanup_stage(ctx, talks);
    if (auto out = maybe_stop_after(ctx, RouteStage::pre_cleanup)) return *out;
    if (ctx.start_stage < RouteStage::complete) run_complete_stage(ctx);
    if (!ctx.stated.checkpoint_out.empty() && ctx.stated.stop_after == RouteStage::complete)
        save_stage_checkpoint(ctx, RouteStage::complete);
    return finish_report(ctx, true);
}

}
