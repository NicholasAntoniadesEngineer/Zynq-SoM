#include "route_run_state_internal.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace schgen::route::run_detail {

namespace {

struct SenseTapSnapshot {
    std::size_t mark = 0;
    std::vector<char> done;
    std::vector<std::vector<std::size_t>> drops;
    std::vector<std::vector<std::size_t>> sensed;
    double sensed_length = 0.0;
    std::size_t sensed_vias = 0;
    std::vector<std::size_t> items;
    NetOutcome outcome;
    std::vector<std::size_t> wall_items;

    static SenseTapSnapshot capture(const World& world, const State& state, bool as_plane_drop) {
        SenseTapSnapshot snap;
        snap.mark = world.mark();
        if (as_plane_drop) {
            snap.done = state.done;
            snap.drops = state.drops;
        } else {
            snap.sensed = state.sensed;
            snap.sensed_length = state.sensed_length;
            snap.sensed_vias = state.sensed_vias;
        }
        snap.items = state.items;
        snap.outcome = state.outcome;
        snap.wall_items = state.wall_items;
        return snap;
    }

    void restore(World& world, State& state, bool as_plane_drop) const {
        world.rollback(mark);
        if (as_plane_drop) {
            state.done = done;
            state.drops = drops;
        } else {
            state.sensed = sensed;
            state.sensed_length = sensed_length;
            state.sensed_vias = sensed_vias;
        }
        state.items = items;
        state.outcome = outcome;
        state.wall_items = wall_items;
    }
};

std::size_t run_sense_pass(World& world, const RunSetup& setup, State& state, std::size_t fixed,
                           std::size_t& opened, std::map<int, double>& tally,
                           const std::vector<std::size_t>& order, bool as_plane_drop,
                           std::vector<std::size_t>& missed) {
    const Job& job = state.job;
    std::size_t count = 0;
    for (const std::size_t index : order) {
        SearchSetup own = setup.search;
        own.off_plane = true;
        own.sense = world.item(job.terminals[index].items.front()).owner;
        std::vector<std::size_t> from = terminal_with_stubs(state, index);
        SearchResult found;
        std::vector<std::size_t> added;
        if (!lay_admitted(world, own, [&](const SearchSetup& wanted) {
                SearchResult result = find_path(world, wanted, job.net, from, state.taps[index]);
                opened += result.opened;
                return result;
            }, found, added)) {
            missed.push_back(index);
            note_walls(world, found.blockers, fixed, job.net, job.terminals[index].centre, tally, state.wall_items);
            state.outcome.spent = state.outcome.spent || found.exhausted;
            state.outcome.failure += (state.outcome.failure.empty() ? "" : "; ") +
                                     world.item(job.terminals[index].items.front()).owner +
                                     " could not be taken on its own track to " +
                                     world.item(state.taps[index].front()).owner + ", where it must sense" +
                                     spurned_note(found.spurned);
            continue;
        }
        ++count;
        if (as_plane_drop) {
            record_plane_terminal_done(state, index, added, found.path->length, found.path->vias, false);
        } else {
            state.sensed[index] = added;
            state.sensed_length += found.path->length;
            state.sensed_vias += found.path->vias;
            state.items.insert(state.items.end(), added.begin(), added.end());
        }
    }
    return count;
}

}

std::string part_prefix(const std::string& owner) {
    const std::size_t dot = owner.find('.');
    return dot == std::string::npos ? owner : owner.substr(0, dot);
}

std::string terminal_part(const World& world, const Job& job, std::size_t terminal) {
    for (const std::size_t id : job.terminals[terminal].items) {
        const std::string& own = world.item(id).owner;
        const std::size_t dot = own.find('.');
        if (dot != std::string::npos && dot > 0) return own.substr(0, dot);
    }
    return {};
}

const std::string& terminal_owner(const World& world, const Job& job, std::size_t terminal) {
    for (const std::size_t id : job.terminals[terminal].items) {
        const Item& it = world.item(id);
        if (it.kind == ItemKind::pad && !it.owner.empty()) return it.owner;
    }
    return world.item(job.terminals[terminal].items.front()).owner;
}

std::vector<std::size_t> terminal_with_stubs(const State& state, std::size_t terminal) {
    std::vector<std::size_t> items = state.job.terminals[terminal].items;
    items.insert(items.end(), state.stubs[terminal].begin(), state.stubs[terminal].end());
    return items;
}

double box_area(const Box& b) {
    return static_cast<double>(b.x1 - b.x0) * static_cast<double>(b.y1 - b.y0);
}

double box_gap(const Box& a, const Box& b) {
    const Nm gx = layout::axis_gap(a.x0, a.x1, b.x0, b.x1);
    const Nm gy = layout::axis_gap(a.y0, a.y1, b.y0, b.y1);
    return std::hypot(static_cast<double>(gx), static_cast<double>(gy));
}

StubAxisInfo analyze_straight_stub(const World& world, const Job& job, const State& state, std::size_t terminal) {
    StubAxisInfo info;
    if (job.terminals[terminal].items.empty() || state.stubs[terminal].size() != 1 ||
        !world.present(state.stubs[terminal].front())) {
        return info;
    }
    const Item& sp = world.item(state.stubs[terminal].front());
    if (sp.kind != ItemKind::track || sp.shape.count < 2 || sp.sense) return info;
    const Point p0 = sp.shape.core[0];
    const Point p1 = sp.shape.core[1];
    const bool horiz = p0.y == p1.y && p0.x != p1.x;
    const bool vert = p0.x == p1.x && p0.y != p1.y;
    if (!horiz && !vert) return info;
    const Point centre = job.terminals[terminal].centre;
    const Point tip = length_of(p1, centre) >= length_of(p0, centre) ? p1 : p0;
    const Point base = tip == p1 ? p0 : p1;
    info.valid = true;
    info.horiz = horiz;
    info.vert = vert;
    info.positive = horiz ? (tip.x > base.x) : (tip.y > base.y);
    info.layer = sp.first;
    info.tip = tip;
    info.base = base;
    info.tip_axis_coord = horiz ? tip.x : tip.y;
    info.row_coord = horiz ? tip.y : tip.x;
    info.radius = sp.shape.radius;
    return info;
}

void record_plane_terminal_done(State& state, std::size_t index, const std::vector<std::size_t>& added,
                                double length, std::size_t vias, bool is_lean) {
    state.done[index] = 1;
    ++state.outcome.joined;
    state.outcome.length += length;
    state.outcome.vias += vias;
    state.items.insert(state.items.end(), added.begin(), added.end());
    state.drops[index] = added;
    if (is_lean) state.leans[index] = 1;
}

std::size_t run_sense_taps_with_retry(World& world, const RunSetup& setup, State& state, std::size_t fixed,
                                      std::size_t& opened, std::map<int, double>& tally,
                                      const std::vector<std::size_t>& order, bool as_plane_drop) {
    const SenseTapSnapshot snap = SenseTapSnapshot::capture(world, state, as_plane_drop);
    std::vector<std::size_t> missed;
    std::size_t got = run_sense_pass(world, setup, state, fixed, opened, tally, order, as_plane_drop, missed);
    if (!missed.empty() && missed.size() < order.size()) {
        std::vector<std::size_t> retry = missed;
        for (const std::size_t index : order) {
            if (std::find(missed.begin(), missed.end(), index) == missed.end()) retry.push_back(index);
        }
        snap.restore(world, state, as_plane_drop);
        std::vector<std::size_t> retry_missed;
        const std::size_t retry_got = run_sense_pass(world, setup, state, fixed, opened, tally, retry, as_plane_drop, retry_missed);
        if (retry_got > got) {
            got = retry_got;
        } else {
            snap.restore(world, state, as_plane_drop);
            std::vector<std::size_t> dummy;
            got = run_sense_pass(world, setup, state, fixed, opened, tally, order, as_plane_drop, dummy);
        }
    }
    return got;
}

void rank_walls(const std::map<int, double>& tally, const std::vector<int>& crossers, State& state) {
    std::vector<std::pair<double, int>> ranked;
    for (const auto& [net, away] : tally) ranked.emplace_back(away, net);
    std::sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) {
        return a.first != b.first ? a.first < b.first : a.second < b.second;
    });
    state.walls = crossers;
    state.crossing = crossers.size();
    for (const auto& entry : ranked) {
        if (std::find(state.walls.begin(), state.walls.end(), entry.second) == state.walls.end()) {
            state.walls.push_back(entry.second);
        }
    }
}

void route_state(World& world, const RunSetup& stated, State& state, std::size_t fixed, std::size_t& opened,
                 bool senses_only, bool multi_via_only, ClearDeadCache* clear_dead, std::size_t lanes_epoch) {
    if (state.coupled) return;
    if (senses_only && std::all_of(state.taps.begin(), state.taps.end(), [](const std::vector<std::size_t>& tap) { return tap.empty(); })) return;
    std::map<int, double> tally;
    std::vector<int> crossers;
    state.outcome.net = state.job.net;
    state.outcome.failure.clear();
    state.outcome.spent = false;
    state.wall_items.clear();
    state.through.reset();
    if (state.job.plane) {
        route_plane_state(world, stated, state, fixed, opened, tally, senses_only, multi_via_only);
    } else {
        route_signal_state(world, stated, state, fixed, opened, tally, crossers, senses_only, clear_dead, lanes_epoch);
    }
    rank_walls(tally, crossers, state);
}

void route_state(World& world, const RunSetup& stated, State& state, std::size_t fixed, std::size_t& opened,
                 bool senses_only, bool multi_via_only) {
    route_state(world, stated, state, fixed, opened, senses_only, multi_via_only, nullptr, 0);
}

}
