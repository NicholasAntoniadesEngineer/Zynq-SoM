#include "schgen/route_ready.hpp"

#include "schgen/route_ampacity.hpp"
#include "schgen/route_bridge.hpp"
#include "schgen/route_checkpoint.hpp"
#include "schgen/route_power.hpp"
#include "schgen/sexpr.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <exception>
#include <iomanip>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <thread>

namespace schgen::route {
namespace {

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
    std::vector<std::size_t> blockers;
};

Probe probe_terminal(const World& world, const SearchSetup& stated, const JoinJob& job, std::size_t terminal, const std::vector<Lane>& lanes, const std::vector<std::size_t>& stub = {}) {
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
    std::vector<std::size_t> goals;
    for (std::size_t other = 0; other < board.fixed.size(); ++other) {
        const Item& item = board.fixed[other];
        if (item.kind != ItemKind::pad || item.net != job.net || std::find(items.begin(), items.end(), other) != items.end()) continue;
        if (tapped.empty() ? board.taps.count(item.owner) == 0 : item.owner == tapped) goals.push_back(other);
    }
    double nearest = std::numeric_limits<double>::max();
    for (const std::size_t goal : goals)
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
        if (dropped.path) return probe;
        probe.blockers = dropped.blockers;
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
    Ways ways;
    for (std::size_t job_index = 0; job_index < jobs.size(); ++job_index) {
        const JoinJob& job = jobs[job_index];
        if (done.count(job.net) != 0) continue;
        for (std::size_t terminal = 0; terminal < job.terminals.size(); ++terminal) {
            ++ways.searched;
            const auto state = std::find_if(reached.begin(), reached.end(), [&](const TerminalState& known) { return known.net == job.net && known.pad == job.terminals[terminal].front(); });
            if (state != reached.end() && state->done) continue;
            tasks.push_back({job_index, terminal, state == reached.end() ? std::vector<std::size_t>{} : state->stub});
        }
    }
    enum class OutcomeKind : std::uint8_t { open, laned, unsettled, shut };
    struct TaskOutcome {
        OutcomeKind kind = OutcomeKind::open;
        bool planned_shut = false;
        bool apart = false;
        std::vector<std::size_t> blockers;
        std::exception_ptr error;
    };
    const auto evaluate_task = [&](const World& cur_world, const auto& get_planned, const Task& task) {
        TaskOutcome out;
        const JoinJob& job = jobs[task.job_index];
        const Probe kept = probe_terminal(cur_world, setup, job, task.terminal, lanes, task.stub);
        if (kept.way == Way::open) return out;
        const Probe laid = lanes.empty() ? kept : probe_terminal(cur_world, setup, job, task.terminal, open, task.stub);
        if (laid.way == Way::open) {
            if (kept.way == Way::shut) {
                out.kind = OutcomeKind::laned;
                out.apart = kept.apart;
                out.blockers = kept.blockers;
            }
            return out;
        }
        if (laid.way == Way::unsettled) {
            out.kind = OutcomeKind::unsettled;
            return out;
        }
        out.kind = OutcomeKind::shut;
        out.planned_shut = probe_terminal(get_planned(), setup, job, task.terminal, open).way == Way::shut;
        out.apart = laid.apart;
        out.blockers = laid.blockers;
        return out;
    };
    const auto record_outcome = [&](const Task& task, const TaskOutcome& outcome) {
        if (outcome.error) std::rethrow_exception(outcome.error);
        if (outcome.kind == OutcomeKind::open) return;
        const JoinJob& job = jobs[task.job_index];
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
        const auto get_planned = [&]() -> const World& { return planned; };
        for (const Task& task : tasks) record_outcome(task, evaluate_task(world, get_planned, task));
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
                    const auto get_planned = [&]() -> const World& {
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
    if (options.pairs_only && options.ways_only) throw RouteError("route ready: pairs_only and ways_only cannot both be set");
    const World planned(board);
    Readiness ready;
    ready.split = split_pairs(planned);
    ready.heavy = heavy_check(planned);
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
        ready.pairs = ckpt.report.pairs;
        ready.coupled = ckpt.report.coupled_pairs;
        ready.overuse = ckpt.report.global_overuse;
        ready.crowded = ckpt.report.crowded_cells;
        for (const CheckpointState& st : ckpt.states)
            if (st.coupled) coupled_nets.push_back(st.net);
        for (const Lane& lane : ckpt.lanes)
            if (std::find(coupled_nets.begin(), coupled_nets.end(), lane.net) == coupled_nets.end()) lanes.push_back(lane);
        if (!ckpt.report.terminals.empty()) {
            terminals = ckpt.report.terminals;
        } else {
            const std::vector<JoinJob> jobs = join_jobs(world);
            if (ckpt.states.size() == jobs.size()) {
                for (std::size_t idx = 0; idx < jobs.size(); ++idx) {
                    const CheckpointState& cs = ckpt.states[idx];
                    const JoinJob& job = jobs[idx];
                    if (cs.net != job.net || cs.term_count != job.terminals.size()) continue;
                    for (std::size_t terminal = 0; terminal < job.terminals.size(); ++terminal) {
                        const bool is_done = job.plane && terminal < cs.done.size() && cs.done[terminal] != 0;
                        const std::vector<std::size_t>& stub = is_done && terminal < cs.drops.size()
                            ? cs.drops[terminal]
                            : (terminal < cs.stubs.size() ? cs.stubs[terminal] : std::vector<std::size_t>{});
                        terminals.push_back({job.net, job.terminals[terminal].front(), is_done, stub});
                    }
                }
            }
        }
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
        const RunReport run = route_all(world, pairs);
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
        Ways ways = ways_out(world, planned, setup.search, coupled_nets, lanes, terminals, options.threads);
        ready.shut = std::move(ways.shut);
        ready.laned = std::move(ways.laned);
        ready.unsettled = std::move(ways.unsettled);
        ready.searched = ways.searched;
        ready.ways_seconds = seconds_since(searched);
    }
    std::ostringstream out;
    out << std::fixed << std::setprecision(3);
    out << "ROUTE READY: what can be known of the planned, unrouted board before it is routed; A and B fail the board, C and D are figures\n";
    out << "A. differential pairs whose two pins in a row of crowded pins are not neighbours: " << ready.split.size() << ", of which " << std::count_if(ready.split.begin(), ready.split.end(), [](const SplitPair& pair) { return pair.hard(); })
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
    ready.report = out.str();
    return ready;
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
    return route_ready(board, setup, options);
}

Readiness route_ready(const std::string& board_text, const JsonNode& project, const RunSetup& setup, std::size_t threads) {
    ReadyOptions options;
    options.threads = threads;
    return route_ready(board_text, project, setup, options);
}

}
