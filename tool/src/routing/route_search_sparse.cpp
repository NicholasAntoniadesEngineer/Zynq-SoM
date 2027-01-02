#include "route_search_internal.hpp"

#include <queue>

namespace schgen::route::search_detail {

struct SparseState {
    Search& engine;
    const std::function<bool(const Cell&)>& goal;
    const std::function<std::int64_t(const Cell&)>& estimate;
    std::priority_queue<Open, std::vector<Open>, std::greater<Open>> open;
    std::vector<Pending> pending;
    std::vector<Cell> dest_cells;
    std::uint64_t serial = 0;
    std::size_t low = 0, high = 0;
    bool lazy = false;
    std::optional<Path> best;
    std::int64_t best_cost = 0;

    void seed_starts(const std::vector<Cell>& starts);
    void note_via(const Cell& cell);
    void settle_pending();
    void expand_pending_spine(const Pending& via);
    void try_pending_spine_turn_layer(const Pending& via, const Cell& hub, std::int64_t run, std::size_t layer,
                                      int out, int side, std::int64_t lc, std::int64_t lr, std::int64_t leg_out,
                                      std::int64_t cost, std::int64_t est, Point first_via, Point second_via,
                                      int delta, bool flip, std::uint32_t& order);
    void try_pending_spine_turn(const Pending& via, const Cell& hub, std::int64_t run, std::int64_t hop_penalty,
                                std::int64_t leg_in, std::int64_t hub_dam, ViaTurn vt, std::uint32_t& order);
    void expand_pending_single(const Pending& via);
    void relax_step(Key parent_key, const Visit& here, const Cell& cell, int heading, std::int64_t cost, std::int64_t since_via);
    void expand_neighbors(const Open& next, const Visit& here, int via_in_heading);
    void expand_vias(const Open& next, const Visit& here);
    void queue_spine_pending(const Open& next, const Visit& here);
    void settle_landed_soft_vias(Key end_key);
    bool goal_reached(const Visit& here) const;
};

void SparseState::seed_starts(const std::vector<Cell>& starts) {
    std::vector<Cell> sound;
    for (const Cell& cell : starts)
        if (engine.open_cell(cell)) sound.push_back(cell);
    for (const Cell& cell : sound.empty() ? starts : sound) {
        const Key key = state_key(cell, 0, engine.turned_at(cell, undirected));
        if (engine.visits_.count(key)) continue;
        engine.legal_[cell_key(cell)] = true;
        const std::int64_t cost = engine.end_toll(cell, engine.end_from_);
        Visit first;
        first.cost = cost;
        first.parent = key;
        first.cell = cell;
        first.start = true;
        first.written = serial;
        engine.visits_[key] = first;
        open.push({cost + engine.greed_ * estimate(cell) / greed_base, serial++, key, 0, 0});
    }
}

void SparseState::note_via(const Cell& cell) {
    const Key site = cell_key({cell.column, cell.row, 0});
    const auto known = engine.drill_.find(site);
    const auto open_children = [&]() {
        for (std::size_t layer = low; layer <= high; ++layer) {
            if (layer == cell.layer || !engine.board_.routable(engine.net_, layer)) continue;
            const Cell child{cell.column, cell.row, layer};
            if (!goal(child)) engine.open_cell(child);
        }
    };
    if (known != engine.drill_.end()) {
        const auto alt_known = engine.drill_.find(cell_key({cell.column, cell.row, 1}));
        if ((known->second & val_free) != 0 || (alt_known != engine.drill_.end() && (alt_known->second & val_free) != 0))
            open_children();
        return;
    }
    std::vector<std::size_t> found;
    bool clashes = false;
    const std::vector<Item>* vias = nullptr;
    Item probe;
    bool alt = false;
    if (!engine.note_via_probe(cell, found, clashes, vias, probe, alt)) return;
    std::vector<std::size_t> named = found;
    if (!clashes) {
        for (std::size_t layer = low; layer <= high; ++layer) {
            if (layer == cell.layer || !engine.board_.routable(engine.net_, layer)) continue;
            const Cell child{cell.column, cell.row, layer};
            if (goal(child) || engine.legal_.count(cell_key(child)) != 0) continue;
            for (const std::size_t id : engine.track_conflicts(child)) named.push_back(id);
        }
    }
    if (std::all_of(named.begin(), named.end(), [&](std::size_t id) { return engine.blockers_.count(id) != 0; })) return;
    if (engine.exact_gang() ? !engine.gang_pierces_safely_cached(engine.point(cell), *vias, alt) : !engine.pierces_safely_cached(probe)) return;
    for (const std::size_t id : found) engine.blockers_.insert(id);
    if (!clashes) open_children();
}

void SparseState::settle_pending() {
    if (!engine.setup_.need_blockers || engine.spine_half_ > 0) return;
    std::unordered_set<Key> settled_xy;
    const std::size_t cap = static_cast<std::size_t>(constants::pending_settle_cap.value);
    for (const Pending& via : pending) {
        if (via.done) continue;
        const Key xy = cell_key({via.here.cell.column, via.here.cell.row, 0});
        if (!settled_xy.insert(xy).second) continue;
        note_via(via.here.cell);
        if (settled_xy.size() >= cap) break;
    }
}

void SparseState::try_pending_spine_turn_layer(const Pending& via, const Cell& hub, std::int64_t run, std::size_t layer,
                                               int out, int side, std::int64_t lc, std::int64_t lr, std::int64_t leg_out,
                                               std::int64_t cost, std::int64_t est, Point first_via, Point second_via,
                                               int delta, bool flip, std::uint32_t& order) {
    const Visit& here = via.here;
    const Point hub_pt = engine.point(hub);
    const std::int64_t ref_toll = engine.ref_mismatch_toll(here.cell.layer, layer, hub_pt);
    const std::int64_t layer_cost = cost + ref_toll;
    const std::int64_t layer_est = est + ref_toll;
    if (best && layer_est >= best_cost) return;
    if (engine.bound_) {
        const double out_off = static_cast<double>(side) * static_cast<double>(engine.pair_offset_);
        if (!engine.bound_segment_clear(first_via, beside(hub_pt, out, out_off), layer) ||
            !engine.bound_segment_clear(second_via, beside(hub_pt, out, -out_off), layer))
            return;
    }
    const std::size_t leave = static_cast<std::size_t>(out);
    bool passes = true;
    Cell prev{hub.column, hub.row, layer};
    for (std::int64_t step = 0; passes && step <= run; ++step) {
        const Cell cell{hub.column + step * step_x[leave], hub.row + step * step_y[leave], layer};
        passes = engine.open_cell(cell) && !engine.barred(cell) && (!engine.oriented_ || engine.pair_clear(cell, out, side)) &&
                 (step == 0 || !(engine.bound_ && engine.parts(prev, cell)));
        prev = cell;
    }
    if (!passes) return;
    const Cell landing{lc, lr, layer};
    const Key key = state_key(landing, side, engine.turned_at(landing, out));
    const auto known = engine.visits_.find(key);
    if (known != engine.visits_.end() && (known->second.closed || known->second.cost < layer_cost ||
                                          (known->second.cost == layer_cost && known->second.written <= via.serial)))
        return;
    engine.visits_[key] = {layer_cost, via.key, landing, out, false, false, side, hub, true,
                           delta == 0 ? here.straight_steps + 2 * run : run, true,
                           first_via, second_via, via.serial, leg_out, flip};
    open.push({layer_est, via.serial, key, ++order, 0});
}

void SparseState::try_pending_spine_turn(const Pending& via, const Cell& hub, std::int64_t run, std::int64_t hop_penalty,
                                         std::int64_t leg_in, std::int64_t hub_dam, ViaTurn vt, std::uint32_t& order) {
    const Visit& here = via.here;
    const int delta = vt.delta;
    if ((delta != 0 || vt.flip) && !engine.oriented_) return;
    const int out = (here.heading + delta + directions) % directions;
    const std::size_t leave = static_cast<std::size_t>(out);
    const std::int64_t lc = hub.column + run * step_x[leave];
    const std::int64_t lr = hub.row + run * step_y[leave];
    const Cell land_check{lc, lr, here.cell.layer};
    const Point land_pt = engine.point(land_check);
    if (land_pt.x < engine.window_.x0 || land_pt.x > engine.window_.x1 || land_pt.y < engine.window_.y0 || land_pt.y > engine.window_.y1) return;
    const int side = vt.flip ? -here.side : here.side;
    const int via_h = (delta == 2 || delta == -2) ? (here.heading + (vt.flip ? -delta : delta) / 2 + directions) % directions : here.heading;
    const Point hub_pt = engine.point(hub);
    const double apart = static_cast<double>(here.side) * static_cast<double>(engine.pair_apart_) / 2;
    const Point first_via = beside(hub_pt, via_h, apart), second_via = beside(hub_pt, via_h, -apart);
    if (here.drilled && (length_of(first_via, here.first_drill) < static_cast<double>(engine.pair_apart_) ||
                         length_of(first_via, here.second_drill) < static_cast<double>(engine.pair_apart_) ||
                         length_of(second_via, here.first_drill) < static_cast<double>(engine.pair_apart_) ||
                         length_of(second_via, here.second_drill) < static_cast<double>(engine.pair_apart_)))
        return;
    const int turn_steps = std::abs(delta) + (vt.flip ? static_cast<int>(pair_via_flip_extra_turns.value) : 0);
    const std::int64_t leg_out = run * (out % 2 == 0 ? straight : diagonal);
    const std::int64_t cost = here.cost + engine.via_ + hop_penalty + leg_in + leg_out + turn_steps * engine.turn_ + hub_dam;
    const std::int64_t est = cost + engine.greed_ * estimate(land_check) / greed_base;
    if (best && est >= best_cost) return;
    if (engine.bound_) {
        const double off = static_cast<double>(here.side) * static_cast<double>(engine.pair_offset_);
        if (!engine.bound_segment_clear(beside(hub_pt, here.heading, off), first_via, here.cell.layer) ||
            !engine.bound_segment_clear(beside(hub_pt, here.heading, -off), second_via, here.cell.layer))
            return;
    }
    if (!engine.pair_drills(hub, via_h, here.side)) return;
    for (std::size_t layer = low; layer <= high; ++layer)
        if (layer != here.cell.layer && engine.board_.routable(engine.net_, layer))
            try_pending_spine_turn_layer(via, hub, run, layer, out, side, lc, lr, leg_out, cost, est, first_via, second_via, delta, vt.flip, order);
}

void SparseState::expand_pending_spine(const Pending& via) {
    const Visit& here = via.here;
    const std::int64_t run = (engine.spine_run_ + engine.setup_.pitch - 1) / engine.setup_.pitch;
    const std::size_t way = static_cast<std::size_t>(here.heading);
    const Cell hub{here.cell.column + run * step_x[way], here.cell.row + run * step_y[way], here.cell.layer};
    for (std::int64_t step = 1; step <= run; ++step) {
        const Cell c{here.cell.column + step * step_x[way], here.cell.row + step * step_y[way], here.cell.layer};
        const bool ok = engine.open_cell(c) && !engine.barred(c) && (!engine.oriented_ || engine.pair_clear(c, here.heading, here.side)) &&
                        !(engine.bound_ && engine.parts(here.cell, c));
        if (!ok) return;
    }
    bool any_dest_open = false;
    for (std::size_t layer = low; layer <= high; ++layer) {
        if (layer == here.cell.layer || !engine.board_.routable(engine.net_, layer)) continue;
        const Cell hub_on{hub.column, hub.row, layer};
        if (engine.open_cell(hub_on) && !engine.barred(hub_on)) {
            any_dest_open = true;
            break;
        }
    }
    if (!any_dest_open || !engine.via_fits(hub)) return;
    const std::int64_t hop_penalty = (here.drilled && here.since_via < engine.min_hop_cost_) ? engine.via_ : 0;
    const std::int64_t hub_dam = engine.dam_toll(hub);
    const std::int64_t leg_in = run * (here.heading % 2 == 0 ? straight : diagonal);
    std::uint32_t order = 0;
    for (const ViaTurn vt : via_turns) try_pending_spine_turn(via, hub, run, hop_penalty, leg_in, hub_dam, vt, order);
}

void SparseState::expand_pending_single(const Pending& via) {
    dest_cells.clear();
    for (std::size_t layer = low; layer <= high; ++layer) {
        if (layer == via.here.cell.layer || !engine.board_.routable(engine.net_, layer)) continue;
        const Cell cell{via.here.cell.column, via.here.cell.row, layer};
        if ((!goal(cell) || !engine.setup_.sense.empty()) && !engine.open_cell(cell)) continue;
        dest_cells.push_back(cell);
    }
    if (dest_cells.empty()) return;
    const bool primary_base = engine.gang_side_clear(via.here.cell, false) && engine.via_fits(via.here.cell, false);
    const bool can_alt = engine.exact_gang() && !engine.gang_alt_.empty();
    if (!primary_base && (!can_alt || !engine.gang_side_clear(via.here.cell, true) || !engine.via_fits(via.here.cell, true))) return;
    std::uint32_t order = 0;
    for (const Cell& cell : dest_cells) {
        bool use_alt = false;
        if (!primary_base || !engine.gang_side_clear(cell, false)) {
            if (!can_alt || !engine.gang_side_clear(via.here.cell, true) || !engine.gang_side_clear(cell, true) || !engine.via_fits(via.here.cell, true))
                continue;
            use_alt = true;
        }
        const std::int64_t cost = via.here.cost + engine.via_cost_between(via.here.cell.layer, cell.layer) +
                                  engine.ref_mismatch_toll(via.here.cell.layer, cell.layer, engine.via_hub_for(via.here.cell)) +
                                  engine.crossing(via.here.cell, cell) + engine.drilling(cell, use_alt) + engine.hist_via(via.here.cell) +
                                  engine.dam_toll(via.here.cell, use_alt);
        const Key key = state_key(cell, via.here.side, engine.turned_at(cell, undirected));
        const auto found = engine.visits_.find(key);
        if (found != engine.visits_.end() && (found->second.closed || found->second.cost < cost ||
                                              (found->second.cost == cost && found->second.written < via.serial)))
            continue;
        engine.visits_[key] = {cost, via.key, cell, undirected, false, false, via.here.side, {}, false,
                               undirected == via.here.heading ? via.here.straight_steps + 1 : 1, via.here.drilled,
                               via.here.first_drill, via.here.second_drill, via.serial, 0};
        open.push({cost + engine.greed_ * estimate(cell) / greed_base, via.serial, key, ++order, 0});
    }
}

void SparseState::relax_step(Key parent_key, const Visit& here, const Cell& cell, int heading, std::int64_t cost, std::int64_t since_via) {
    int side = here.side;
    if (engine.oriented_ && side == 0) {
        side = heading == undirected ? 0 : Search::facing(heading, engine.near_axis_);
        if (side == 0) return;
    }
    const Key key = state_key(cell, side, engine.turned_at(cell, heading));
    const auto found = engine.visits_.find(key);
    if (found != engine.visits_.end() && (found->second.closed || found->second.cost <= cost)) return;
    engine.visits_[key] = {cost, parent_key, cell, heading, false, false, side, {}, false,
                           heading == here.heading ? here.straight_steps + 1 : 1, here.drilled,
                           here.first_drill, here.second_drill, serial, since_via};
    open.push({cost + engine.greed_ * estimate(cell) / greed_base, serial++, key, 0, 0});
}

void SparseState::expand_neighbors(const Open& next, const Visit& here, int via_in_heading) {
    const auto& dir_costs = (engine.hv_active_ && engine.is_inner_signal(here.cell.layer) &&
                             engine.in_bga_escape(engine.point(here.cell)))
                                ? engine.bga_iso_step_cost_
                                : engine.dir_step_cost_[here.cell.layer];
    for (int heading = 0; heading < directions; ++heading) {
        int bend = 0;
        std::int64_t via_rev_cost = 0;
        if (here.heading != undirected) {
            bend = std::abs(heading - here.heading);
            bend = std::min(bend, directions - bend);
            if (bend > sharpest) continue;
            if (bend > 0 && here.straight_steps < engine.least_run_) continue;
        } else if (via_in_heading != undirected) {
            int via_bend = std::abs(heading - via_in_heading);
            via_bend = std::min(via_bend, directions - via_bend);
            if (via_bend == directions / 2) via_rev_cost = engine.single_via_rev_;
            else if (via_bend > sharpest) bend = via_bend;
        }
        if (here.start) {
            if (here.heading == undirected && engine.stub_blocks_heading(here.cell, heading)) continue;
            if (!engine.start_heading_allowed(here.cell, heading, engine.gated_starts_.count(cell_key(here.cell)) != 0)) continue;
        }
        const Cell cell{here.cell.column + step_x[heading], here.cell.row + step_y[heading], here.cell.layer};
        if ((engine.oriented_ || !goal(cell)) && engine.barred(cell)) continue;
        if ((!goal(cell) || !engine.setup_.sense.empty()) && !engine.open_cell(cell)) continue;
        if (engine.guarded_ && engine.spine_half_ == 0 &&
            !engine.guarded_step_clear(here.cell, cell))
            continue;
        const bool split_step = (engine.bound_ || (engine.soft_split_active_ && engine.layer_has_split_[here.cell.layer] != 0)) && engine.parts(here.cell, cell);
        if (engine.bound_ && split_step) continue;
        if (engine.oriented_) {
            const int side = here.side != 0 ? here.side : Search::facing(heading, engine.near_axis_);
            if (side == 0 || !engine.pair_clear(cell, heading, side)) continue;
            if (here.drilled && !engine.clear_of_drills(cell, heading, side, here)) continue;
            if (here.heading == undirected && !engine.pair_clear(here.cell, heading, side)) continue;
            if (bend > 0 && !engine.corner_clear(here.cell, here.heading, heading, side)) continue;
        }
        const std::int64_t step_len = heading % 2 == 0 ? straight : diagonal;
        const std::int64_t dir_cost = dir_costs[static_cast<std::size_t>(heading)];
        const std::int64_t cost = here.cost + dir_cost + bend * engine.turn_ + via_rev_cost + engine.crossing(here.cell, cell, step_len) +
                                  engine.stray(cell, step_len) + engine.hist_step(cell, step_len) + engine.xtalk_step(cell, heading, step_len) +
                                  (split_step ? engine.soft_split_cost_ : std::int64_t{0});
        relax_step(next.key, here, cell, heading, cost, here.drilled ? here.since_via + step_len : 0);
    }
}

void SparseState::queue_spine_pending(const Open& next, const Visit& here) {
    if (engine.spine_via_ == 0 || here.start || here.heading == undirected || here.cell.layer < low || here.cell.layer > high) return;
    const std::int64_t run = (engine.spine_run_ + engine.setup_.pitch - 1) / engine.setup_.pitch;
    const std::size_t way = static_cast<std::size_t>(here.heading);
    const std::int64_t hc = here.cell.column + run * step_x[way];
    const std::int64_t hr = here.cell.row + run * step_y[way];
    const Point hub_pt = engine.point({hc, hr, here.cell.layer});
    if (hub_pt.x < engine.window_.x0 || hub_pt.x > engine.window_.x1 || hub_pt.y < engine.window_.y0 || hub_pt.y > engine.window_.y1) return;
    bool has_other_layer = false;
    for (std::size_t layer = low; layer <= high; ++layer) {
        if (layer != here.cell.layer && engine.board_.routable(engine.net_, layer)) {
            has_other_layer = true;
            break;
        }
    }
    if (!has_other_layer) return;
    const std::int64_t hop_penalty = (here.drilled && here.since_via < engine.min_hop_cost_) ? engine.via_ : 0;
    const std::int64_t leg_in = run * (here.heading % 2 == 0 ? straight : diagonal);
    bool any_delta = false;
    std::int64_t min_f = 0;
    for (const int delta : {0, 1, -1, 2, -2}) {
        if (delta != 0 && !engine.oriented_) continue;
        const int out = (here.heading + delta + directions) % directions;
        const std::size_t leave = static_cast<std::size_t>(out);
        const Cell landing{hc + run * step_x[leave], hr + run * step_y[leave], here.cell.layer};
        const Point land_pt = engine.point(landing);
        if (land_pt.x < engine.window_.x0 || land_pt.x > engine.window_.x1 || land_pt.y < engine.window_.y0 || land_pt.y > engine.window_.y1) continue;
        const std::int64_t leg_out = run * (out % 2 == 0 ? straight : diagonal);
        const std::int64_t f_lb = here.cost + engine.via_ + hop_penalty + leg_in + leg_out + std::abs(delta) * engine.turn_ +
                                  engine.greed_ * estimate(landing) / greed_base;
        if (!any_delta || f_lb < min_f) {
            min_f = f_lb;
            any_delta = true;
        }
    }
    if (!any_delta || (best && min_f >= best_cost)) return;
    pending.push_back({here, next.key, serial, false});
    open.push({min_f, serial++, 0, 0, pending.size()});
}

void SparseState::expand_vias(const Open& next, const Visit& here) {
    if (engine.spine_half_ > 0) {
        queue_spine_pending(next, here);
        return;
    }
    const bool start_vip = here.start && engine.vip_hub_for(here.cell.layer, engine.point(here.cell)).has_value();
    if (engine.flat_ || engine.setup_.surface || (here.start && !start_vip) || here.cell.layer < low || here.cell.layer > high) return;
    if (lazy && engine.drill_.count(cell_key({here.cell.column, here.cell.row, 0})) == 0 && engine.can_defer_via(here.cell)) {
        pending.push_back({here, next.key, serial, false});
        open.push({here.cost + engine.min_via_cost_from(here.cell.layer) + engine.greed_ * estimate(here.cell) / greed_base, serial++, 0, 0, pending.size()});
        return;
    }
    dest_cells.clear();
    for (std::size_t layer = low; layer <= high; ++layer) {
        if (layer == here.cell.layer || !engine.board_.routable(engine.net_, layer)) continue;
        const Cell cell{here.cell.column, here.cell.row, layer};
        if ((!goal(cell) || !engine.setup_.sense.empty()) && !engine.open_cell(cell)) continue;
        dest_cells.push_back(cell);
    }
    if (dest_cells.empty()) return;
    const bool primary_base = engine.gang_side_clear(here.cell, false) && engine.via_fits(here.cell, false);
    const bool can_alt = engine.exact_gang() && !engine.gang_alt_.empty();
    if (!primary_base && (!can_alt || !engine.gang_side_clear(here.cell, true) || !engine.via_fits(here.cell, true))) return;
    for (const Cell& cell : dest_cells) {
        bool use_alt = false;
        if (!primary_base || !engine.gang_side_clear(cell, false)) {
            if (!can_alt || !engine.gang_side_clear(here.cell, true) || !engine.gang_side_clear(cell, true) || !engine.via_fits(here.cell, true))
                continue;
            use_alt = true;
        }
        const std::int64_t cost = here.cost + engine.via_cost_between(here.cell.layer, cell.layer) +
                                  engine.ref_mismatch_toll(here.cell.layer, cell.layer, engine.via_hub_for(here.cell)) +
                                  engine.crossing(here.cell, cell) + engine.drilling(cell, use_alt) + engine.hist_via(here.cell) +
                                  engine.dam_toll(here.cell, use_alt);
        relax_step(next.key, here, cell, undirected, cost, 0);
    }
}

void SparseState::settle_landed_soft_vias(Key end_key) {
    if (engine.setup_.soft_from == 0) return;
    std::unordered_set<Key> landed;
    for (Key key = end_key;; key = engine.visits_.at(key).parent) {
        const Visit& step = engine.visits_.at(key);
        if (step.heading == undirected) landed.insert(cell_key({step.cell.column, step.cell.row, 0}));
        if (step.start) break;
    }
    for (const Pending& via : pending)
        if (!via.done && landed.count(cell_key({via.here.cell.column, via.here.cell.row, 0})) != 0) engine.via_fits(via.here.cell);
}

bool SparseState::goal_reached(const Visit& here) const {
    if (!goal(here.cell)) return false;
    if (!engine.oriented_) return true;
    const bool gated_end = engine.gated_ends_.count(cell_key(here.cell)) != 0;
    return here.heading != undirected && here.side != 0 && here.straight_steps >= engine.least_run_ &&
           Search::facing(here.heading, engine.far_axis_) == here.side &&
           (gated_end ? here.heading == engine.end_heading_ : engine.arriving_ok(here.cell, here.heading, false));
}

std::optional<Path> Search::run_sparse_loop(const std::vector<Cell>& starts, const std::function<bool(const Cell&)>& goal,
                                            const std::function<std::int64_t(const Cell&)>& estimate) {
    const std::pair<std::size_t, std::size_t> layers = *span();
    SparseState state{*this, goal, estimate, {}, {}, {}, 0, layers.first, layers.second, !oriented_ && spine_half_ == 0 && !tolled_ends_, std::nullopt, 0};
    state.seed_starts(starts);
    while (!state.open.empty()) {
        const Open next = state.open.top();
        if (state.best && next.estimate >= state.best_cost) return state.best;
        state.open.pop();
        if (next.event != 0) {
            Pending& via = state.pending[next.event - 1];
            via.done = true;
            if (spine_half_ > 0) state.expand_pending_spine(via);
            else state.expand_pending_single(via);
            continue;
        }
        Visit& visit = visits_[next.key];
        if (visit.closed) continue;
        visit.closed = true;
        if (++opened_ > setup_.budget) {
            exhausted_ = !state.best;
            state.settle_pending();
            return state.best;
        }
        const Visit here = visit;
        const int via_in_heading = (!here.start && here.heading == undirected) ? visits_.at(here.parent).heading : undirected;
        if (state.goal_reached(here)) {
            if (!tolled_ends_) {
                state.settle_landed_soft_vias(next.key);
                return trace(next.key);
            }
            const std::int64_t cost = here.cost + end_toll(here.cell, end_to_);
            if (!state.best || cost < state.best_cost) {
                crossed_.clear();
                state.best = trace(next.key);
                state.best_cost = cost;
            }
        }
        state.expand_neighbors(next, here, via_in_heading);
        state.expand_vias(next, here);
    }
    state.settle_pending();
    return state.best;
}

Path Search::trace(Key end) {
    std::vector<const Visit*> chain;
    for (Key key = end;; key = visits_.at(key).parent) {
        chain.push_back(&visits_.at(key));
        if (visits_.at(key).start) break;
    }
    for (const Visit* visit : chain) {
        const auto track_soft = soft_.find(cell_key(visit->cell));
        if (track_soft != soft_.end())
            for (const std::size_t id : track_soft->second) append_unique_id(crossed_, id);
        if (!visit->start && visit->heading == undirected) {
            const bool alt = use_alt_gang(visits_.at(visit->parent).cell, visit->cell);
            const auto via_soft = soft_drill_.find(cell_key({visit->cell.column, visit->cell.row, alt ? std::size_t{1} : std::size_t{0}}));
            if (via_soft != soft_drill_.end())
                for (const std::size_t id : via_soft->second) append_unique_id(crossed_, id);
        }
    }
    std::reverse(chain.begin(), chain.end());
    std::vector<TraceStep> steps;
    steps.reserve(chain.size());
    for (const Visit* visit : chain)
        steps.push_back({visit->cell, visit->heading, visit->jumped, visit->jumped ? point(visit->hub) : Point{}, visit->flipped});
    for (std::size_t i = 1; i < steps.size(); ++i) {
        if (steps[i].cell.layer == steps[i - 1].cell.layer || steps[i].jumped) continue;
        if (const std::optional<Point> hub = vip_hub_at(steps[i - 1].cell)) {
            steps[i].jumped = true;
            steps[i].hub = *hub;
        }
    }
    return build_path_from_steps(steps);
}

}
