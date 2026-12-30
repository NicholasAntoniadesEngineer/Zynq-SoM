#include "schgen/route_ready.hpp"

#include "schgen/route_ampacity.hpp"
#include "schgen/route_bridge.hpp"
#include "schgen/route_checkpoint.hpp"
#include "schgen/route_global.hpp"
#include "schgen/route_power.hpp"
#include "schgen/sexpr.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <exception>
#include <functional>
#include <iomanip>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string_view>
#include <thread>
#include <unordered_set>

namespace schgen::route {

namespace run_detail {
void set_pair_replay_mode(bool allow_replay, bool record_cache);
std::size_t last_pair_replay_hits();
std::vector<std::string> last_pair_replay_nets();
}

namespace {

constexpr NamedConstant global_multilayer_sig_min{"global_multilayer_sig_min", 4, "layers", "policy",
    "minimum signal layer count above which global planning lowers its layer-change via cost multiplier to utilize inner layers"};
constexpr NamedConstant global_multilayer_via_ratio{"global_multilayer_via_ratio", 1.5, "ratio", "policy",
    "via cost multiplier used by the global planner on multilayer boards with at least global_multilayer_sig_min signal layers"};
[[maybe_unused]] constexpr std::array route_ready_local_registry{global_multilayer_sig_min, global_multilayer_via_ratio};

double global_via_ratio_for(const Board& board) {
    std::size_t sig_layers = 0;
    for (const Layer& layer : board.rules.layers)
        if (layer.kind == LayerKind::signal) ++sig_layers;
    return sig_layers >= static_cast<std::size_t>(global_multilayer_sig_min.value)
               ? global_multilayer_via_ratio.value
               : constants::global_via_ratio.value;
}

struct PairReplayScope {
    PairReplayScope(bool allow_replay, bool record_cache) { run_detail::set_pair_replay_mode(allow_replay, record_cache); }
    ~PairReplayScope() { run_detail::set_pair_replay_mode(false, false); }
    PairReplayScope(const PairReplayScope&) = delete;
    PairReplayScope& operator=(const PairReplayScope&) = delete;
};

bool needs_clean_pairs_fallback(const Readiness& ready, std::size_t replay_hits,
                                const std::vector<std::string>& replay_nets) {
    if (replay_hits == 0 || ready.ready() || replay_nets.empty()) return false;
    static constexpr std::string_view marker = " of the router on ";
    const std::unordered_set<std::string> net_set(replay_nets.begin(), replay_nets.end());
    for (const ShutPad& shut : ready.shut) {
        if (shut.planned) continue;
        for (const std::string& blocker : shut.blockers) {
            const std::size_t pos = blocker.find(marker);
            if (pos == std::string::npos) continue;
            if (net_set.count(blocker.substr(pos + marker.size())) != 0) return true;
        }
    }
    return false;
}

Point middle_of(const Item& item) {
    const Box bound = item.shape.bound();
    return {(bound.x0 + bound.x1) / 2, (bound.y0 + bound.y1) / 2};
}

std::string pin_of(const std::string& owner) { return owner.substr(owner.find('.') + 1); }

std::string net_name(const Board& board, int net) { return net == no_net ? std::string("no net") : board.nets[static_cast<std::size_t>(net)].name; }

double seconds_since(std::chrono::steady_clock::time_point started) { return std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count(); }

enum class Way : std::uint8_t { open, shut, unsettled };

struct Probe {
    Way way = Way::open;
    bool apart = false;
    bool plane_dropped = false;
    bool plane_drop_unsettled = false;
    std::vector<std::size_t> blockers;
};

bool is_tap_terminal(const Board& board, const std::vector<std::size_t>& items) {
    for (const std::size_t id : items) {
        const auto tap = board.taps.find(board.fixed[id].owner);
        if (tap == board.taps.end()) continue;
        if (std::any_of(items.begin(), items.end(), [&](std::size_t other) { return board.fixed[other].owner == tap->second; })) continue;
        return true;
    }
    return false;
}

double terminal_stated_amps(const Board& board, const std::vector<std::size_t>& items) {
    std::set<std::string> seen;
    double amps = 0.0;
    for (const std::size_t id : items) {
        const Item& item = board.fixed[id];
        if (item.kind != ItemKind::pad || board.taps.count(item.owner) != 0 || !seen.insert(item.owner).second) continue;
        const auto stated = board.pin_current.find(item.owner);
        if (stated != board.pin_current.end()) amps += std::abs(stated->second);
    }
    return amps;
}

bool drop_holds_pour(World& world, int net, const SearchSetup& search, const std::vector<std::size_t>& sources,
                     const Path& first_path, double amps) {
    if (amps <= 0.0) return true;
    const std::size_t mark = world.mark();
    SearchSetup second = search;
    for (const Item& item : first_path.items) {
        world.add(item);
        if (item.kind == ItemKind::via) second.spurned.push_back(item.shape.core[0]);
    }
    bool ok = world.pour_holds(net);
    if (!ok) {
        const SearchResult extra = find_plane_drop(world, second, net, sources);
        if (extra.path) {
            for (const Item& item : extra.path->items) world.add(item);
            ok = world.pour_holds(net);
        }
    }
    world.rollback(mark);
    return ok;
}

void append_unreachable_plane_shuts(const Board& board, const std::vector<JoinJob>& jobs, const std::set<int>& done,
                                    const std::vector<char>& has_plane_access, const std::vector<char>& has_plane_unsettled,
                                    const std::vector<std::optional<std::size_t>>& first_non_tap, Ways& ways) {
    for (std::size_t job_index = 0; job_index < jobs.size(); ++job_index) {
        const JoinJob& job = jobs[job_index];
        if (!job.plane || done.count(job.net) != 0 || !first_non_tap[job_index]) continue;
        if (has_plane_access[job_index] != 0 || has_plane_unsettled[job_index] != 0) continue;
        const std::string& owner = board.fixed[job.terminals[*first_non_tap[job_index]].front()].owner;
        const std::string nname = net_name(board, job.net);
        const auto existing = std::find_if(ways.shut.begin(), ways.shut.end(),
                                           [&](const ShutPad& shut) { return shut.pin == owner && shut.net == nname; });
        if (existing != ways.shut.end()) {
            existing->blockers.push_back("plane pour unreachable by any pin via");
            continue;
        }
        ways.shut.push_back({owner, nname, true, false, {"plane pour unreachable by any pin via"}});
    }
}

bool run_planned_ways_prescreen(const World& planned, const RunSetup& setup, const ReadyOptions& options, Readiness& ready) {
    const auto pre_started = std::chrono::steady_clock::now();
    Ways pre_ways = ways_out(planned, planned, setup.search, {}, {}, {}, options.threads);
    const double pre_seconds = seconds_since(pre_started);
    if (pre_ways.shut.empty()) {
        if (setup.progress) {
            std::ostringstream msg;
            msg << std::fixed << std::setprecision(1) << "ways_out pre-screen clear (0 shut in " << pre_seconds << "s); starting pairs_only";
            setup.progress(msg.str());
        }
        return false;
    }
    ready.shut = std::move(pre_ways.shut);
    ready.laned = std::move(pre_ways.laned);
    ready.unsettled = std::move(pre_ways.unsettled);
    ready.searched = pre_ways.searched;
    ready.ways_seconds = pre_seconds;
    ready.pairs_seconds = 0;
    ready.pairs = planned.board().pairs.size();
    ready.coupled = 0;
    if (setup.progress) {
        std::ostringstream msg;
        msg << std::fixed << std::setprecision(1) << "ways_out pre-screen found " << ready.shut.size()
            << " planned-board shut pin(s) in " << ready.ways_seconds << "s; skipping pairs_only";
        setup.progress(msg.str());
    }
    return true;
}

std::vector<std::size_t> goal_items_for(const World& world, const JoinJob& job, std::size_t terminal,
                                        const std::string& tapped,
                                        const std::vector<std::vector<std::size_t>>& job_stubs) {
    const Board& board = world.board();
    const std::vector<std::size_t>& items = job.terminals[terminal];
    const auto admitted = [&](const Item& item) {
        return tapped.empty() ? board.taps.count(item.owner) == 0 : item.owner == tapped;
    };
    std::vector<std::size_t> goals;
    for (std::size_t other = 0; other < board.fixed.size(); ++other) {
        const Item& item = board.fixed[other];
        if (item.kind != ItemKind::pad || item.net != job.net ||
            std::find(items.begin(), items.end(), other) != items.end())
            continue;
        if (admitted(item)) goals.push_back(other);
    }
    for (std::size_t t = 0; t < job.terminals.size() && t < job_stubs.size(); ++t) {
        if (t == terminal || job_stubs[t].empty()) continue;
        if (!std::any_of(job.terminals[t].begin(), job.terminals[t].end(),
                         [&](std::size_t pid) { return admitted(board.fixed[pid]); }))
            continue;
        for (const std::size_t sid : job_stubs[t])
            if (sid < world.size() && world.present(sid)) goals.push_back(sid);
    }
    return goals;
}

Probe probe_terminal(World& world, const SearchSetup& stated, const JoinJob& job, std::size_t terminal,
                     const std::vector<Lane>& lanes, const std::vector<std::size_t>& stub = {},
                     const std::vector<std::vector<std::size_t>>& job_stubs = {}) {
    const Board& board = world.board();
    const std::vector<std::size_t>& items = job.terminals[terminal];
    std::vector<std::size_t> sources = items;
    sources.insert(sources.end(), stub.begin(), stub.end());
    SearchSetup search = stated;
    search.lanes = lanes;
    search.guide = nullptr;
    search.tolls = nullptr;
    search.narrowest = true;
    std::string tapped;
    for (const std::size_t id : items) {
        const auto tap = board.taps.find(board.fixed[id].owner);
        if (tap == board.taps.end()) continue;
        if (std::any_of(items.begin(), items.end(), [&](std::size_t other) { return board.fixed[other].owner == tap->second; })) continue;
        tapped = tap->second;
        search.off_plane = true;
        search.sense = board.fixed[id].owner;
    }
    const std::vector<std::size_t> goals = goal_items_for(world, job, terminal, tapped, job_stubs);
    double nearest = std::numeric_limits<double>::max();
    for (const std::size_t goal : goals)
        if (goal < board.fixed.size())
            for (const std::size_t id : items) nearest = std::min(nearest, length_of(middle_of(board.fixed[id]), middle_of(board.fixed[goal])));
    const std::size_t most = goals.empty() || !tapped.empty() || job.plane ? stated.budget
                                           : std::max(static_cast<std::size_t>(constants::budget_floor.value), static_cast<std::size_t>(static_cast<double>(stated.budget) * nearest / constants::budget_span.value));
    const auto settle = [&](const auto& search_once) {
        SearchSetup wanted = search;
        for (std::size_t budget = static_cast<std::size_t>(constants::probe_budget.value);; budget *= static_cast<std::size_t>(constants::probe_growth.value)) {
            wanted.budget = std::min(budget, most);
            SearchResult result = search_once(wanted);
            if (result.path || !result.exhausted || wanted.budget == most) return result;
        }
    };
    Probe probe;
    if (job.plane && tapped.empty()) {
        const SearchResult dropped = settle([&](const SearchSetup& wanted) { return find_plane_drop(world, wanted, job.net, sources); });
        if (dropped.path) {
            SearchSetup hold_search = search;
            hold_search.budget = most;
            if (drop_holds_pour(world, job.net, hold_search, sources, *dropped.path, terminal_stated_amps(board, items))) {
                probe.plane_dropped = true;
                return probe;
            }
        } else {
            probe.plane_drop_unsettled = dropped.exhausted;
            probe.blockers = dropped.blockers;
        }
        if (goals.empty()) {
            probe.way = dropped.exhausted ? Way::unsettled : Way::shut;
            return probe;
        }
    }
    if (goals.empty()) throw RouteError("route ready: " + board.fixed[items.front()].owner + " on " + net_name(board, job.net) + " has no other pad of its net to be joined to");
    SearchSetup wanted = search;
    bool last = false;
    for (std::size_t budget = static_cast<std::size_t>(constants::probe_budget.value);; budget *= static_cast<std::size_t>(constants::probe_growth.value)) {
        wanted.budget = std::min(budget, most);
        last = wanted.budget == most;
        for (const bool outward : {true, false}) {
            const SearchResult found = outward ? find_path(world, wanted, job.net, sources, goals) : find_path(world, wanted, job.net, goals, sources);
            if (found.path) {
                probe.blockers.clear();
                return probe;
            }
            if (outward) probe.blockers.insert(probe.blockers.end(), found.blockers.begin(), found.blockers.end());
            if (!found.exhausted) {
                if (!outward && !found.blockers.empty()) probe.blockers = found.blockers;
                probe.way = Way::shut;
                probe.apart = !outward;
                return probe;
            }
        }
        if (last) break;
    }
    probe.way = Way::unsettled;
    return probe;
}

void replay_world_items(const World& source, World& target) {
    const std::size_t fixed_count = source.board().fixed.size();
    for (std::size_t id = fixed_count; id < source.size(); ++id) {
        const std::size_t added = target.add(source.item(id));
        if (!source.present(id)) target.remove(added);
    }
}

struct BoardTextIdentity {
    std::size_t size = 0;
    std::size_t hash = 0;
};

std::vector<Item> partition_promoted_rails(Board& board, const RunSetup& setup) {
    if (!setup.only.empty() || setup.drops_alone || setup.senses_alone || setup.pairs_only) return {};
    const auto is_plane_carried = [&](int net) {
        return net != no_net && std::any_of(board.rules.layers.begin(), board.rules.layers.end(),
            [&](const Layer& layer) { return layer.kind == LayerKind::plane && layer.carries(net); });
    };
    const auto is_promoted = [&](const Item& item) {
        return (item.kind == ItemKind::track || item.kind == ItemKind::via) && item.net != no_net &&
               item.owner == planned_track && !is_plane_carried(item.net) && board.references.count(item.net) == 0;
    };
    const auto moved = std::stable_partition(board.fixed.begin(), board.fixed.end(),
        [&](const Item& item) { return !is_promoted(item); });
    std::vector<Item> laid(moved, board.fixed.end());
    board.fixed.erase(moved, board.fixed.end());
    return laid;
}

void unpack_checkpoint_for_ways(const World& world, const RouteCheckpoint& ckpt, Readiness& ready,
                                std::vector<int>& done_nets, std::vector<Lane>& lanes,
                                std::vector<TerminalState>& terminals) {
    ready.pairs = ckpt.report.pairs;
    ready.coupled = ckpt.report.coupled_pairs;
    ready.overuse = ckpt.report.global_overuse;
    ready.crowded = ckpt.report.crowded_cells;
    std::map<int, const CheckpointState*> by_net;
    for (const CheckpointState& st : ckpt.states) {
        by_net[st.net] = &st;
        if (st.coupled || (st.planned_rail && st.outcome.joined == st.outcome.links)) done_nets.push_back(st.net);
    }
    for (const Lane& lane : ckpt.lanes)
        if (std::find(done_nets.begin(), done_nets.end(), lane.net) == done_nets.end()) lanes.push_back(lane);
    if (!ckpt.report.terminals.empty()) {
        terminals = ckpt.report.terminals;
        return;
    }
    for (const JoinJob& job : join_jobs(world)) {
        const auto found = by_net.find(job.net);
        if (found == by_net.end()) continue;
        const CheckpointState& cs = *found->second;
        if (cs.term_count != job.terminals.size()) continue;
        for (std::size_t terminal = 0; terminal < job.terminals.size(); ++terminal) {
            const bool is_done = job.plane && terminal < cs.done.size() && cs.done[terminal] != 0;
            const std::vector<std::size_t>& stub = is_done && terminal < cs.drops.size()
                ? cs.drops[terminal]
                : (terminal < cs.stubs.size() ? cs.stubs[terminal] : std::vector<std::size_t>{});
            terminals.push_back({job.net, job.terminals[terminal].front(), is_done, stub});
        }
    }
}

struct CapturedPairsState {
    Board route_board;
    std::vector<Item> promoted_laid;
    std::string ckpt_key;
    std::shared_ptr<const void> ckpt_lease;
    RouteCheckpoint ckpt;
};

bool checkpoint_state_whole(const World& world, const JoinJob& job, const CheckpointState& cs) {
    if (job.plane) return std::all_of(cs.done.begin(), cs.done.end(), [](char d) { return d != 0; });
    if (cs.paths.empty() || job.terminals.empty()) return false;
    std::vector<std::size_t> queue = job.terminals.front();
    std::unordered_set<std::size_t> seen(queue.begin(), queue.end());
    for (std::size_t next = 0; next < queue.size(); ++next) {
        world.each_meeting(world.item(queue[next]), [&](std::size_t id) {
            const Item& other = world.item(id);
            if (other.net != job.net || other.sense || !seen.insert(id).second) return;
            queue.push_back(id);
        });
    }
    return std::all_of(job.terminals.begin(), job.terminals.end(),
                       [&](const std::vector<std::size_t>& term) { return !term.empty() && seen.count(term.front()) != 0; });
}

std::vector<GlobalNet> build_deferred_global_nets(const World& world, const RouteCheckpoint& ckpt) {
    const Board& board = world.board();
    std::map<std::string, std::size_t> pads_named;
    for (const Item& item : board.fixed)
        if (item.kind == ItemKind::pad) ++pads_named[item.owner];
    std::map<int, JoinJob> jobs_by_net;
    for (JoinJob& job : join_jobs(world)) jobs_by_net.emplace(job.net, std::move(job));
    std::vector<GlobalNet> planned;
    for (const CheckpointState& cs : ckpt.states) {
        const auto jit = jobs_by_net.find(cs.net);
        if (jit == jobs_by_net.end()) continue;
        const JoinJob& job = jit->second;
        if (cs.coupled || (cs.resumed && checkpoint_state_whole(world, job, cs))) continue;
        const Net& net_info = board.nets[static_cast<std::size_t>(job.net)];
        const NetClass& nc = board.rules.classes[net_info.net_class];
        std::vector<double> term_amps(job.terminals.size(), 0.0);
        double peak_amps = 0.0;
        for (std::size_t terminal = 0; terminal < job.terminals.size(); ++terminal) {
            double amps = 0.0;
            for (const std::size_t id : job.terminals[terminal]) {
                const auto stated_it = board.pin_current.find(board.fixed[id].owner);
                if (stated_it != board.pin_current.end() && board.taps.count(board.fixed[id].owner) == 0)
                    amps += stated_it->second / static_cast<double>(std::max<std::size_t>(1, pads_named[board.fixed[id].owner]));
            }
            term_amps[terminal] = std::abs(amps);
            peak_amps = std::max(peak_amps, term_amps[terminal]);
        }
        const Nm outer_w = peak_amps > 0 ? width_for(peak_amps, board.rules.layers.front().copper, false) : 0;
        const Nm drill = board.rules.vias[nc.via].drill;
        const std::size_t need_vias = peak_amps > 0 ? vias_for(peak_amps, drill) : 1;
        GlobalNet entry{job.net, job.plane, {}, std::max(nc.track, outer_w), nc.clearance, need_vias, net_info.bound};
        std::vector<GlobalPin> all_pins(job.terminals.size());
        for (std::size_t terminal = 0; terminal < job.terminals.size(); ++terminal) {
            const std::vector<std::size_t>& stub = terminal < cs.stubs.size() ? cs.stubs[terminal] : std::vector<std::size_t>{};
            const Point centre = stub.empty() ? middle_of(board.fixed[job.terminals[terminal].front()]) : middle_of(world.item(stub.back()));
            const std::size_t pin_vias = term_amps[terminal] > 0 ? vias_for(term_amps[terminal], drill) : 1;
            GlobalPin pin{centre, board.rules.layers.size(), 0, pin_vias};
            for (const std::vector<std::size_t>* ids : {&job.terminals[terminal], &stub})
                for (const std::size_t id : *ids) {
                    pin.first = std::min(pin.first, world.item(id).first);
                    pin.last = std::max(pin.last, world.item(id).last);
                }
            all_pins[terminal] = pin;
            if (job.plane && terminal < cs.done.size() && cs.done[terminal] != 0) continue;
            entry.pins.push_back(pin);
        }
        for (std::size_t terminal = 0; terminal < job.terminals.size(); ++terminal) {
            for (const std::size_t id : job.terminals[terminal]) {
                const auto tap = board.taps.find(board.fixed[id].owner);
                if (tap == board.taps.end()) continue;
                if (std::any_of(job.terminals[terminal].begin(), job.terminals[terminal].end(),
                                [&](std::size_t other) { return board.fixed[other].owner == tap->second; }))
                    continue;
                for (std::size_t other = 0; other < board.fixed.size(); ++other) {
                    if (board.fixed[other].kind != ItemKind::pad || board.fixed[other].owner != tap->second ||
                        board.fixed[other].net != job.net)
                        continue;
                    planned.push_back({job.net, false, {all_pins[terminal], {middle_of(world.item(other)), world.item(other).first, world.item(other).last, 1}},
                                       board.rules.least_track, nc.clearance, 1, false});
                }
            }
        }
        if (!entry.pins.empty()) planned.push_back(std::move(entry));
    }
    return planned;
}

void attach_deferred_global_plan(const World& world, const RunSetup& setup, const BoardTextIdentity& identity,
                                 CapturedPairsState& captured, Readiness& ready) {
    if (captured.ckpt.has_global || setup.drops_alone) return;
    const auto started = std::chrono::steady_clock::now();
    const std::vector<GlobalNet> planned = build_deferred_global_nets(world, captured.ckpt);
    const Nm global_via = static_cast<Nm>(std::llround(static_cast<double>(setup.search.via) * global_via_ratio_for(world.board())));
    GlobalPlan global = plan_global(world, planned, global_via);
    const double global_seconds = seconds_since(started);
    captured.ckpt.has_global = true;
    captured.ckpt.global_guide = global.guide;
    captured.ckpt.global_report = global.report;
    captured.ckpt.report.global = global.report.text;
    captured.ckpt.report.global_overuse = global.report.overuse.empty() ? 0 : global.report.overuse[global.report.kept - 1];
    captured.ckpt.report.crowded_cells = global.report.crowded;
    captured.ckpt.report.parts.push_back({"global plan", global_seconds, 0});
    ready.overuse = captured.ckpt.report.global_overuse;
    ready.crowded = captured.ckpt.report.crowded_cells;
    save_route_checkpoint(captured.ckpt_key, captured.ckpt);
    tag_memory_route_checkpoint_board(captured.ckpt_key, identity.size, identity.hash);
    if (setup.progress) {
        std::ostringstream msg;
        msg << std::fixed << std::setprecision(1) << "deferred global plan done (" << global_seconds
            << "s, overuse=" << ready.overuse << ")";
        setup.progress(msg.str());
    }
}

CapturedPairsState run_captured_pairs_stage(const Board& board, const RunSetup& setup, const ReadyOptions& options,
                                            const BoardTextIdentity& identity, Readiness& ready) {
    Board route_board = board;
    std::vector<Item> promoted_laid = partition_promoted_rails(route_board, setup);
    World pairs_world(route_board);
    for (const Item& item : promoted_laid) pairs_world.add(item);
    RunSetup pairs = setup;
    pairs.pairs_only = false;
    pairs.stop_after = RouteStage::pairs;
    pairs.order = 0;
    pairs.lowest_clean = nullptr;
    pairs.checkpoint_in.clear();
    const std::string ckpt_key = allocate_memory_route_checkpoint_key();
    pairs.checkpoint_out = ckpt_key;
    if (!promoted_laid.empty()) pairs.negotiable_rails = true;
    std::shared_ptr<const void> ckpt_lease(new std::string(ckpt_key), [](const void* ptr) {
        const auto* key = static_cast<const std::string*>(ptr);
        release_memory_route_checkpoint(*key);
        delete key;
    });
    const auto paired = std::chrono::steady_clock::now();
    (void)route_all(pairs_world, pairs);
    ready.pairs_seconds = seconds_since(paired);
    tag_memory_route_checkpoint_board(ckpt_key, identity.size, identity.hash);
    RouteCheckpoint ckpt = load_route_checkpoint(ckpt_key);
    if (setup.progress) {
        std::ostringstream msg;
        msg << std::fixed << std::setprecision(1) << "pairs_only done (" << ready.pairs_seconds
            << "s, coupled=" << ckpt.report.coupled_pairs << "/" << ckpt.report.pairs
            << "); starting ways_out (" << options.threads << " threads)";
        setup.progress(msg.str());
    }
    return {std::move(route_board), std::move(promoted_laid), ckpt_key, std::move(ckpt_lease), std::move(ckpt)};
}

std::string format_readiness_report(const Readiness& ready) {
    std::ostringstream out;
    out << std::fixed << std::setprecision(3);
    out << "ROUTE READY: what can be known of the planned, unrouted board before it is routed; A and B fail the board, C and D are figures\n";
    out << "A. differential pairs whose two pins in a row of crowded pins are not neighbours: " << ready.split.size() << ", of which "
        << std::count_if(ready.split.begin(), ready.split.end(), [](const SplitPair& pair) { return pair.hard(); })
        << " fail the board, being in different rows or with more than " << static_cast<std::size_t>(constants::straddle_most.value) << " pin between them, so the pair cannot leave the part coupled\n";
    for (const SplitPair& split : ready.split) {
        out << "  " << split.pair << " on " << split.part << ": pins " << split.first_pin << " and " << split.second_pin << ", " << layout::to_mm(split.apart) << " mm apart, ";
        if (split.same_row) out << split.between << " pins between them in their row";
        else out << "in different rows";
        out << (split.hard() ? "\n" : "; reported and not failed, the router lays a pair across this many pins\n");
    }
    out << "B. pin groups the router must join that have no way out at the narrowest track to another pad of their net (or, on a plane net, to a via to the plane), searched with no lane closed once the "
           "exit stubs and coupled pairs are laid, as the router has them before it lays any other net: "
        << ready.shut.size() << " of " << ready.searched << " searched in " << std::setprecision(1) << ready.ways_seconds << " s\n" << std::setprecision(3);
    for (const ShutPad& shut : ready.shut) {
        out << "  " << shut.pin << " on " << shut.net << ": " << (shut.apart ? "the other pads of its net are shut in away from it" : "shut in") << (shut.planned ? " on the planned board itself" : " only once the exit stubs and coupled pairs are laid") << "; met";
        for (std::size_t index = 0; index < shut.blockers.size(); ++index) out << (index == 0 ? " " : ", ") << shut.blockers[index];
        out << "\n";
    }
    out << "  pin groups with a way out only across the exit lane the router keeps in front of another pin's stub until that pin is routed (lanes of coupled pairs open), reported and not failed: " << ready.laned.size() << "\n";
    for (const ShutPad& shut : ready.laned) {
        out << "    " << shut.pin << " on " << shut.net << "; met";
        for (std::size_t index = 0; index < shut.blockers.size(); ++index) out << (index == 0 ? " " : ", ") << shut.blockers[index];
        out << "\n";
    }
    out << "  not settled within the search budget either way: " << ready.unsettled.size() << "\n";
    for (const std::string& row : ready.unsettled) out << "    " << row << "\n";
    out << "C. pairs coupled by the pairs stage alone: " << ready.coupled << " of " << ready.pairs << " in " << std::setprecision(1) << ready.pairs_seconds << " s; global plan overuse left "
        << ready.overuse << " track widths and via sites";
    for (std::size_t index = 0; index < ready.crowded.size(); ++index) out << (index == 0 ? "; most crowded cells: " : ", ") << ready.crowded[index];
    out << "\n" << std::setprecision(3);
    out << ready.heavy.report;
    out << (ready.ready() ? std::string("ROUTE READY: PASS\n") : "ROUTE READY: FAIL (" + std::to_string(ready.findings()) + " findings)\n");
    return out.str();
}

void record_ways_result(Ways&& ways, double elapsed_seconds, Readiness& ready) {
    ready.shut = std::move(ways.shut);
    ready.laned = std::move(ways.laned);
    ready.unsettled = std::move(ways.unsettled);
    ready.searched = ways.searched;
    ready.ways_seconds = elapsed_seconds;
}

void run_standard_ready_pass(const Board& board, const World& planned, const RunSetup& setup,
                             const ReadyOptions& options, bool allow_replay, Readiness& ready,
                             std::size_t& replay_hits, std::vector<std::string>& replay_nets) {
    World world(board);
    std::vector<int> coupled_nets;
    std::vector<Lane> lanes;
    std::vector<TerminalState> terminals;
    if (!options.checkpoint_in.empty()) {
        const RouteCheckpoint ckpt = load_route_checkpoint(options.checkpoint_in);
        if (ckpt.board_fixed_count != board.fixed.size())
            throw RouteError("route ready: checkpoint board fixed item count mismatch (" + std::to_string(ckpt.board_fixed_count) + " vs " + std::to_string(board.fixed.size()) + ")");
        if (ckpt.board_nets_count != board.nets.size())
            throw RouteError("route ready: checkpoint board net count mismatch (" + std::to_string(ckpt.board_nets_count) + " vs " + std::to_string(board.nets.size()) + ")");
        if (ckpt.board_layers_count != board.rules.layers.size())
            throw RouteError("route ready: checkpoint board layer count mismatch (" + std::to_string(ckpt.board_layers_count) + " vs " + std::to_string(board.rules.layers.size()) + ")");
        for (const Item& item : ckpt.items) world.add(item);
        unpack_checkpoint_for_ways(world, ckpt, ready, coupled_nets, lanes, terminals);
        if (setup.progress && !options.pairs_only) {
            std::ostringstream msg;
            msg << std::fixed << std::setprecision(1) << "checkpoint loaded (stage=" << route_stage_name(ckpt.stage)
                << ", coupled=" << ready.coupled << "/" << ready.pairs << "); starting ways_out (" << options.threads << " threads)";
            setup.progress(msg.str());
        }
    } else if (!options.ways_only) {
        RunSetup pairs = setup;
        pairs.pairs_only = true;
        const auto paired = std::chrono::steady_clock::now();
        RunReport run;
        {
            const PairReplayScope scope(allow_replay, true);
            run = route_all(world, pairs);
            replay_hits = run_detail::last_pair_replay_hits();
            replay_nets = run_detail::last_pair_replay_nets();
        }
        ready.pairs_seconds = seconds_since(paired);
        ready.pairs = run.pairs;
        ready.coupled = run.coupled_pairs;
        ready.overuse = run.global_overuse;
        ready.crowded = run.crowded_cells;
        coupled_nets = run.coupled_nets;
        lanes = run.lanes;
        terminals = run.terminals;
        if (setup.progress && !options.pairs_only) {
            std::ostringstream msg;
            msg << std::fixed << std::setprecision(1) << "pairs_only done (" << ready.pairs_seconds << "s, coupled=" << ready.coupled
                << "/" << ready.pairs << "); starting ways_out (" << options.threads << " threads)";
            setup.progress(msg.str());
        }
    }
    if (!options.pairs_only) {
        const auto searched = std::chrono::steady_clock::now();
        record_ways_result(ways_out(world, planned, setup.search, coupled_nets, lanes, terminals, options.threads),
                           seconds_since(searched), ready);
    }
}

void run_standard_ready_stages(const Board& board, const World& planned, const RunSetup& setup,
                               const ReadyOptions& options, Readiness& ready) {
    std::size_t replay_hits = 0;
    std::vector<std::string> replay_nets;
    run_standard_ready_pass(board, planned, setup, options, true, ready, replay_hits, replay_nets);
    if (!options.pairs_only && needs_clean_pairs_fallback(ready, replay_hits, replay_nets)) {
        if (setup.progress) setup.progress("warm-start pairs blocked a shut pin; retrying clean pairs_only");
        Readiness clean = ready;
        clean.shut.clear();
        clean.laned.clear();
        clean.unsettled.clear();
        std::size_t clean_hits = 0;
        std::vector<std::string> clean_nets;
        run_standard_ready_pass(board, planned, setup, options, false, clean, clean_hits, clean_nets);
        if (clean.findings() <= ready.findings()) ready = std::move(clean);
    }
}

void run_captured_ready_pass(const Board& board, const RunSetup& setup, const ReadyOptions& options,
                             const BoardTextIdentity& identity, bool allow_replay, Readiness& ready,
                             std::size_t& replay_hits, std::vector<std::string>& replay_nets) {
    CapturedPairsState captured;
    {
        const PairReplayScope scope(allow_replay, true);
        captured = run_captured_pairs_stage(board, setup, options, identity, ready);
        replay_hits = run_detail::last_pair_replay_hits();
        replay_nets = run_detail::last_pair_replay_nets();
    }
    World ways_world(captured.route_board);
    for (const Item& item : captured.ckpt.items) ways_world.add(item);
    World ways_planned(captured.route_board);
    for (const Item& item : captured.promoted_laid) ways_planned.add(item);
    std::vector<int> done_nets;
    std::vector<Lane> lanes;
    std::vector<TerminalState> terminals;
    unpack_checkpoint_for_ways(ways_world, captured.ckpt, ready, done_nets, lanes, terminals);
    const auto searched = std::chrono::steady_clock::now();
    record_ways_result(ways_out(ways_world, ways_planned, setup.search, done_nets, lanes, terminals, options.threads),
                       seconds_since(searched), ready);
    if (ready.ready()) {
        attach_deferred_global_plan(ways_world, setup, identity, captured, ready);
        ready.pairs_checkpoint_path = std::move(captured.ckpt_key);
        ready.pairs_checkpoint_lease = std::move(captured.ckpt_lease);
    }
}

Readiness route_ready_impl(const Board& board, const RunSetup& setup, const ReadyOptions& options,
                           std::optional<BoardTextIdentity> board_identity) {
    if (options.pairs_only && options.ways_only) throw RouteError("route ready: pairs_only and ways_only cannot both be set");
    const World planned(board);
    Readiness ready;
    ready.split = split_pairs(planned);
    ready.heavy = heavy_check(planned);
    const bool prescreen_shut = !options.pairs_only && !options.ways_only && options.checkpoint_in.empty() &&
                                run_planned_ways_prescreen(planned, setup, options, ready);
    const bool capture_ckpt = !prescreen_shut && !options.pairs_only && !options.ways_only &&
                              options.checkpoint_in.empty() && options.capture_pairs_checkpoint &&
                              board_identity.has_value() && !setup.resume && setup.only.empty() &&
                              !setup.drops_alone && !setup.senses_alone && !setup.pairs_only && setup.order == 0;
    if (capture_ckpt) {
        std::size_t replay_hits = 0;
        std::vector<std::string> replay_nets;
        run_captured_ready_pass(board, setup, options, *board_identity, true, ready, replay_hits, replay_nets);
        if (needs_clean_pairs_fallback(ready, replay_hits, replay_nets)) {
            if (setup.progress) setup.progress("warm-start pairs blocked a shut pin; retrying clean pairs_only");
            Readiness clean;
            clean.split = ready.split;
            clean.heavy = ready.heavy;
            std::size_t clean_hits = 0;
            std::vector<std::string> clean_nets;
            run_captured_ready_pass(board, setup, options, *board_identity, false, clean, clean_hits, clean_nets);
            if (clean.findings() <= ready.findings()) ready = std::move(clean);
        }
    } else if (!prescreen_shut) {
        run_standard_ready_stages(board, planned, setup, options, ready);
    }
    ready.report = format_readiness_report(ready);
    return ready;
}

}

std::vector<SplitPair> split_pairs(const World& world) {
    const Board& board = world.board();
    const std::vector<CrowdedPin> pins = crowded_pins(world);
    std::vector<SplitPair> out;
    for (const PairNets& pair : differential_pairs(world)) {
        std::map<std::string, std::pair<std::vector<const CrowdedPin*>, std::vector<const CrowdedPin*>>> parts;
        for (const CrowdedPin& pin : pins) {
            const int net = board.fixed[pin.pad].net;
            if (net == pair.first) parts[pin.part].first.push_back(&pin);
            if (net == pair.second) parts[pin.part].second.push_back(&pin);
        }
        for (const auto& [part, sides] : parts) {
            if (sides.first.empty() || sides.second.empty()) continue;
            const CrowdedPin* one = nullptr;
            const CrowdedPin* two = nullptr;
            double nearest = std::numeric_limits<double>::max();
            for (const CrowdedPin* first : sides.first)
                for (const CrowdedPin* second : sides.second) {
                    const double apart = length_of(middle_of(board.fixed[first->pad]), middle_of(board.fixed[second->pad]));
                    if (apart >= nearest) continue;
                    nearest = apart;
                    one = first;
                    two = second;
                }
            const bool same_row = one->along_x == two->along_x && one->sign == two->sign && one->line == two->line;
            std::size_t between = 0;
            if (same_row) {
                const Point from = middle_of(board.fixed[one->pad]), to = middle_of(board.fixed[two->pad]);
                const Nm low = one->along_x ? std::min(from.y, to.y) : std::min(from.x, to.x), high = one->along_x ? std::max(from.y, to.y) : std::max(from.x, to.x);
                for (const Item& item : board.fixed) {
                    if (item.kind != ItemKind::pad || item.owner.substr(0, item.owner.find('.')) != part) continue;
                    const Point at = middle_of(item);
                    const Nm across = one->along_x ? at.x : at.y, along = one->along_x ? at.y : at.x;
                    if (across == one->line && along > low && along < high) ++between;
                }
                if (between == 0) continue;
            }
            out.push_back({net_name(board, pair.first) + " / " + net_name(board, pair.second), part, pin_of(board.fixed[one->pad].owner), pin_of(board.fixed[two->pad].owner),
                           static_cast<Nm>(std::llround(nearest)), same_row, between});
        }
    }
    return out;
}

std::vector<std::string> blockers_of(const World& world, const std::vector<std::size_t>& ids) {
    const Board& board = world.board();
    const auto is_planned = [&](std::size_t id, const Item& item) {
        return id >= board.fixed.size() || item.owner.find(planned_track) != std::string::npos ||
               item.owner.find(planned_sense) != std::string::npos || item.owner.find(planned_drop) != std::string::npos ||
               item.owner.find(planned_stitch) != std::string::npos;
    };
    std::vector<std::string> planned_names;
    std::vector<std::string> static_names;
    for (const std::size_t id : ids) {
        const Item& item = id < board.fixed.size() ? board.fixed[id] : world.item(id);
        const std::string name = std::string(kind_name(item.kind)) + " " + (item.owner.empty() ? std::string("of the router") : item.owner) + " on " + net_name(board, item.net);
        std::vector<std::string>& bucket = is_planned(id, item) ? planned_names : static_names;
        if (std::find(bucket.begin(), bucket.end(), name) == bucket.end()) bucket.push_back(name);
    }
    const std::size_t cap = static_cast<std::size_t>(constants::blockers_listed.value);
    std::vector<std::string> names;
    for (const std::vector<std::string>* bucket : {&planned_names, &static_names}) {
        for (const std::string& name : *bucket) {
            if (names.size() >= cap) return names;
            if (std::find(names.begin(), names.end(), name) == names.end()) names.push_back(name);
        }
    }
    return names;
}

Ways ways_out(const World& world, const World& planned, const SearchSetup& setup, const std::vector<int>& joined, const std::vector<Lane>& lanes, const std::vector<TerminalState>& reached, std::size_t threads) {
    const Board& board = world.board();
    const std::set<int> done(joined.begin(), joined.end());
    const std::vector<Lane> open;
    const std::vector<JoinJob> jobs = join_jobs(world);
    struct Task {
        std::size_t job_index = 0;
        std::size_t terminal = 0;
        std::vector<std::size_t> stub;
    };
    std::vector<Task> tasks;
    std::vector<std::vector<std::vector<std::size_t>>> job_stubs(jobs.size());
    std::vector<char> has_plane_access(jobs.size(), 0);
    std::vector<char> has_plane_unsettled(jobs.size(), 0);
    std::vector<std::optional<std::size_t>> first_non_tap(jobs.size());
    Ways ways;
    for (std::size_t job_index = 0; job_index < jobs.size(); ++job_index) {
        const JoinJob& job = jobs[job_index];
        if (done.count(job.net) != 0) continue;
        job_stubs[job_index].resize(job.terminals.size());
        if (job.plane && !job.planted.empty()) has_plane_access[job_index] = 1;
        for (std::size_t terminal = 0; terminal < job.terminals.size(); ++terminal) {
            ++ways.searched;
            const bool non_tap = !is_tap_terminal(board, job.terminals[terminal]);
            if (non_tap && !first_non_tap[job_index]) first_non_tap[job_index] = terminal;
            const auto state = std::find_if(reached.begin(), reached.end(), [&](const TerminalState& known) { return known.net == job.net && known.pad == job.terminals[terminal].front(); });
            if (state != reached.end()) job_stubs[job_index][terminal] = state->stub;
            if (state != reached.end() && state->done) {
                if (job.plane && non_tap) has_plane_access[job_index] = 1;
                continue;
            }
            tasks.push_back({job_index, terminal, state == reached.end() ? std::vector<std::size_t>{} : state->stub});
        }
    }
    enum class OutcomeKind : std::uint8_t { open, laned, unsettled, shut };
    struct TaskOutcome {
        OutcomeKind kind = OutcomeKind::open;
        bool planned_shut = false;
        bool apart = false;
        bool plane_dropped = false;
        bool plane_drop_unsettled = false;
        std::vector<std::size_t> blockers;
        std::exception_ptr error;
    };
    const auto evaluate_task = [&](World& cur_world, const auto& get_planned, const Task& task) {
        TaskOutcome out;
        const JoinJob& job = jobs[task.job_index];
        const auto& stubs = job_stubs[task.job_index];
        const Probe kept = probe_terminal(cur_world, setup, job, task.terminal, lanes, task.stub, stubs);
        if (kept.way == Way::open) {
            out.plane_dropped = kept.plane_dropped;
            out.plane_drop_unsettled = kept.plane_drop_unsettled;
            return out;
        }
        const Probe laid = lanes.empty() ? kept : probe_terminal(cur_world, setup, job, task.terminal, open, task.stub, stubs);
        if (laid.way == Way::open) {
            out.plane_dropped = laid.plane_dropped;
            out.plane_drop_unsettled = laid.plane_drop_unsettled;
            if (kept.way == Way::shut) {
                out.kind = OutcomeKind::laned;
                out.apart = kept.apart;
                out.blockers = kept.blockers;
            }
            return out;
        }
        if (laid.way == Way::unsettled) {
            out.kind = OutcomeKind::unsettled;
            out.plane_drop_unsettled = true;
            return out;
        }
        out.kind = OutcomeKind::shut;
        out.plane_drop_unsettled = laid.plane_drop_unsettled;
        out.planned_shut = (&world == &planned && task.stub.empty()) ? true : probe_terminal(get_planned(), setup, job, task.terminal, open).way == Way::shut;
        out.apart = laid.apart;
        out.blockers = laid.blockers;
        return out;
    };
    const auto record_outcome = [&](const Task& task, const TaskOutcome& outcome) {
        if (outcome.error) std::rethrow_exception(outcome.error);
        const JoinJob& job = jobs[task.job_index];
        if (job.plane && !is_tap_terminal(board, job.terminals[task.terminal])) {
            if (outcome.plane_dropped) has_plane_access[task.job_index] = 1;
            if (outcome.kind == OutcomeKind::unsettled || outcome.plane_drop_unsettled) has_plane_unsettled[task.job_index] = 1;
        }
        if (outcome.kind == OutcomeKind::open) return;
        const std::string& owner = board.fixed[job.terminals[task.terminal].front()].owner;
        if (outcome.kind == OutcomeKind::laned) {
            ways.laned.push_back({owner, net_name(board, job.net), false, outcome.apart, blockers_of(world, outcome.blockers)});
            return;
        }
        if (outcome.kind == OutcomeKind::unsettled) {
            ways.unsettled.push_back(owner + " on " + net_name(board, job.net));
            return;
        }
        ways.shut.push_back({owner, net_name(board, job.net), outcome.planned_shut, outcome.apart, blockers_of(world, outcome.blockers)});
    };
    if (threads <= 1 || tasks.size() <= 1) {
        World local_world(board);
        replay_world_items(world, local_world);
        std::unique_ptr<World> local_planned;
        const auto get_planned = [&]() -> World& {
            if (!local_planned) {
                local_planned = std::make_unique<World>(planned.board());
                replay_world_items(planned, *local_planned);
            }
            return *local_planned;
        };
        for (const Task& task : tasks) record_outcome(task, evaluate_task(local_world, get_planned, task));
        append_unreachable_plane_shuts(board, jobs, done, has_plane_access, has_plane_unsettled, first_non_tap, ways);
        return ways;
    }
    const std::size_t worker_count = std::min(threads, tasks.size());
    std::vector<TaskOutcome> outcomes(tasks.size());
    std::vector<std::exception_ptr> worker_errors(worker_count);
    std::atomic<std::size_t> next_task{0};
    std::vector<std::thread> workers;
    workers.reserve(worker_count);
    try {
        for (std::size_t worker_id = 0; worker_id < worker_count; ++worker_id) {
            workers.emplace_back([&, worker_id]() {
                try {
                    World worker_world(board);
                    replay_world_items(world, worker_world);
                    std::unique_ptr<World> worker_planned;
                    const auto get_planned = [&]() -> World& {
                        if (!worker_planned) {
                            worker_planned = std::make_unique<World>(planned.board());
                            replay_world_items(planned, *worker_planned);
                        }
                        return *worker_planned;
                    };
                    for (;;) {
                        const std::size_t idx = next_task.fetch_add(1, std::memory_order_relaxed);
                        if (idx >= tasks.size()) break;
                        try {
                            outcomes[idx] = evaluate_task(worker_world, get_planned, tasks[idx]);
                        } catch (...) {
                            outcomes[idx].error = std::current_exception();
                        }
                    }
                } catch (...) {
                    worker_errors[worker_id] = std::current_exception();
                }
            });
        }
    } catch (...) {
        next_task.store(tasks.size(), std::memory_order_relaxed);
        for (std::thread& worker : workers)
            if (worker.joinable()) worker.join();
        throw;
    }
    for (std::thread& worker : workers) worker.join();
    for (const std::exception_ptr& err : worker_errors)
        if (err) std::rethrow_exception(err);
    for (std::size_t idx = 0; idx < tasks.size(); ++idx) record_outcome(tasks[idx], outcomes[idx]);
    append_unreachable_plane_shuts(board, jobs, done, has_plane_access, has_plane_unsettled, first_non_tap, ways);
    return ways;
}

std::vector<HeavyNet> heavy_nets(const World& world) {
    const Board& board = world.board();
    const double area = layout::to_mm(board.outline.x1 - board.outline.x0) * layout::to_mm(board.outline.y1 - board.outline.y0);
    std::vector<HeavyNet> out;
    for (const JoinJob& job : join_jobs(world)) {
        if (job.plane) continue;
        std::map<std::string, Point> carrying;
        double fed = 0, drawn = 0;
        for (const std::vector<std::size_t>& terminal : job.terminals)
            for (const std::size_t id : terminal) {
                const Item& pad = board.fixed[id];
                const auto stated = board.pin_current.find(pad.owner);
                if (stated == board.pin_current.end() || !carrying.emplace(pad.owner, middle_of(pad)).second) continue;
                (stated->second > 0 ? fed : drawn) += std::abs(stated->second);
            }
        if (carrying.size() < 2) continue;
        HeavyNet heavy;
        heavy.net = net_name(board, job.net);
        heavy.amps = std::max(fed, drawn);
        heavy.pins = carrying.size();
        heavy.width = std::numeric_limits<Nm>::max();
        for (const std::size_t layer : {std::size_t{0}, board.rules.layers.size() - 1}) heavy.width = std::min(heavy.width, width_for(heavy.amps, board.rules.layers[layer].copper, false));
        std::vector<Point> points;
        std::vector<double> amps;
        for (const auto& entry : carrying) {
            points.push_back(entry.second);
            amps.push_back(board.pin_current.at(entry.first));
        }
        std::vector<double> reach(points.size(), std::numeric_limits<double>::max());
        std::vector<std::size_t> from(points.size(), 0);
        std::vector<char> in_tree(points.size(), 0);
        reach[0] = 0;
        std::vector<std::pair<std::size_t, std::size_t>> edges;
        double spanned = 0;
        for (std::size_t round = 0; round < points.size(); ++round) {
            std::size_t pick = points.size();
            for (std::size_t index = 0; index < points.size(); ++index)
                if (!in_tree[index] && (pick == points.size() || reach[index] < reach[pick])) pick = index;
            in_tree[pick] = 1;
            spanned += reach[pick];
            if (round > 0) edges.emplace_back(from[pick], pick);
            for (std::size_t index = 0; index < points.size(); ++index)
                if (!in_tree[index] && length_of(points[pick], points[index]) < reach[index]) {
                    reach[index] = length_of(points[pick], points[index]);
                    from[index] = pick;
                }
        }
        heavy.length = spanned / layout::constants::nano_scale.value;
        heavy.area = 0;
        for (const auto& [parent, child] : edges) {
            std::vector<char> below(points.size(), 0);
            below[child] = 1;
            for (bool grew = true; grew;) {
                grew = false;
                for (const auto& [up, down] : edges)
                    if (below[up] && !below[down] && !(up == parent && down == child)) below[down] = grew = true;
            }
            double side = 0, rest = 0;
            for (std::size_t index = 0; index < points.size(); ++index) (below[index] ? side : rest) += amps[index];
            const double branch = std::max(std::abs(side), std::abs(rest));
            Nm width = std::numeric_limits<Nm>::max();
            for (const std::size_t layer : {std::size_t{0}, board.rules.layers.size() - 1}) width = std::min(width, width_for(branch, board.rules.layers[layer].copper, false));
            heavy.area += layout::to_mm(width) * length_of(points[parent], points[child]) / layout::constants::nano_scale.value;
        }
        heavy.share = area > 0 ? heavy.area / area : 0;
        out.push_back(std::move(heavy));
    }
    std::stable_sort(out.begin(), out.end(), [](const HeavyNet& a, const HeavyNet& b) { return a.area > b.area; });
    return out;
}

HeavyCheck heavy_check(const World& world) {
    const Board& board = world.board();
    HeavyCheck check;
    check.board_area = layout::to_mm(board.outline.x1 - board.outline.x0) * layout::to_mm(board.outline.y1 - board.outline.y0);
    check.nets = heavy_nets(world);
    for (const HeavyNet& heavy : check.nets) check.area += heavy.area;
    std::ostringstream out;
    out << std::fixed << std::setprecision(3);
    out << "D. nets off their plane with stated current: each branch of the shortest tree between their current-carrying pins, times the track the current through that branch needs on outer copper (IPC-2221; the current through a branch is the sum of the pin currents on one side of it), against the "
        << check.board_area << " mm2 of the board's bounding box: " << check.nets.size() << " nets, " << check.area << " mm2 in all, " << std::setprecision(2) << check.share()
        << " % of the board\n";
    for (std::size_t index = 0; index < check.nets.size() && index < static_cast<std::size_t>(constants::heavy_listed.value); ++index) {
        const HeavyNet& heavy = check.nets[index];
        out << std::setprecision(3) << "  " << heavy.net << ": " << heavy.amps << " A, " << layout::to_mm(heavy.width) << " mm widest track, " << heavy.length << " mm between " << heavy.pins << " pins, "
            << heavy.area << " mm2 charged branch by branch, " << std::setprecision(2) << heavy.share * constants::per_cent.value << " % of the board\n";
    }
    check.report = out.str();
    return check;
}

HeavyCheck heavy_check(const std::string& board_text, const JsonNode& project, const RunSetup& setup) {
    Board board = board_from_pcb(sexpr_loads(board_text), project);
    keep_to_layers(board, setup);
    state_currents(board, setup.pin_current);
    state_references(board, setup.references);
    HeavyCheck check = heavy_check(World(board));
    check.report = "HEAVY CURRENT: the heavy-current figure of the route readiness check (section D), on the planned, unrouted board\n" + check.report;
    return check;
}

Readiness route_ready(const Board& board, const RunSetup& setup, const ReadyOptions& options) {
    return route_ready_impl(board, setup, options, std::nullopt);
}

Readiness route_ready(const Board& board, const RunSetup& setup, std::size_t threads) {
    ReadyOptions options;
    options.threads = threads;
    return route_ready(board, setup, options);
}

Readiness route_ready(const std::string& board_text, const JsonNode& project, const RunSetup& setup, const ReadyOptions& options) {
    Board board = board_from_pcb(sexpr_loads(board_text), project);
    keep_to_layers(board, setup);
    state_currents(board, setup.pin_current);
    state_references(board, setup.references);
    const BoardTextIdentity identity{board_text.size(), std::hash<std::string_view>{}(board_text)};
    return route_ready_impl(board, setup, options, identity);
}

Readiness route_ready(const std::string& board_text, const JsonNode& project, const RunSetup& setup, std::size_t threads) {
    ReadyOptions options;
    options.threads = threads;
    return route_ready(board_text, project, setup, options);
}

}
