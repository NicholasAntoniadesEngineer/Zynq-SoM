#include "route_power_plan_internal.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <vector>

namespace schgen::route::power_detail {
namespace {

template <std::size_t Arity, typename Entry, typename Better>
void reach_heap_push(std::vector<Entry>& open, Entry entry, Better better) {
    std::size_t i = open.size();
    open.push_back(entry);
    while (i > 0) {
        const std::size_t p = (i - 1) / Arity;
        if (!better(entry, open[p])) break;
        open[i] = open[p];
        i = p;
    }
    open[i] = entry;
}

template <std::size_t Arity, typename Entry, typename Better>
Entry reach_heap_pop(std::vector<Entry>& open, Better better) {
    const Entry top = open.front();
    const Entry last = open.back();
    open.pop_back();
    const std::size_t n = open.size();
    if (n > 0) {
        std::size_t i = 0;
        for (;;) {
            const std::size_t first = i * Arity + 1;
            if (first >= n) break;
            std::size_t best = first;
            if (first + Arity <= n) {
                for (std::size_t k = 1; k < Arity; ++k)
                    if (better(open[first + k], open[best])) best = first + k;
            } else {
                for (std::size_t c = first + 1; c < n; ++c)
                    if (better(open[c], open[best])) best = c;
            }
            if (!better(open[best], last)) break;
            open[i] = open[best];
            i = best;
        }
        open[i] = last;
    }
    return top;
}

void build_reach_sat(std::int64_t rows, std::int64_t cols, const double* __restrict mem,
                     const int* __restrict claims, const int* __restrict firm, const char* __restrict claimed,
                     bool settled, std::vector<ReachSatCell>& sat) {
    const std::size_t ucols = static_cast<std::size_t>(cols);
    const std::size_t stride = ucols + 1;
    sat.resize(static_cast<std::size_t>(rows + 1) * stride);
    std::fill_n(sat.data(), stride, ReachSatCell{});
    ReachSatCell* __restrict dst = sat.data();
    if (!settled) {
        for (std::int64_t r = 0; r < rows; ++r) {
            const std::size_t row_off = static_cast<std::size_t>(r) * ucols;
            const double* __restrict mem_row = mem + row_off;
            const int* __restrict claims_row = claims + row_off;
            const char* __restrict claimed_row = claimed + row_off;
            const ReachSatCell* __restrict prev = dst + static_cast<std::size_t>(r) * stride;
            ReachSatCell* __restrict cur = dst + static_cast<std::size_t>(r + 1) * stride;
            cur[0] = ReachSatCell{};
            double rmem = 0.0;
            std::int32_t rclaims = 0;
            for (std::int64_t c = 0; c < cols; ++c) {
                rmem += mem_row[c];
                rclaims += static_cast<std::int32_t>(claims_row[c] - (claimed_row[c] ? 1 : 0));
                cur[c + 1].mem = prev[c + 1].mem + rmem;
                cur[c + 1].claims = prev[c + 1].claims + rclaims;
                cur[c + 1].firm = 0;
            }
        }
        return;
    }
    for (std::int64_t r = 0; r < rows; ++r) {
        const std::size_t row_off = static_cast<std::size_t>(r) * ucols;
        const double* __restrict mem_row = mem + row_off;
        const int* __restrict claims_row = claims + row_off;
        const int* __restrict firm_row = firm + row_off;
        const char* __restrict claimed_row = claimed + row_off;
        const ReachSatCell* __restrict prev = dst + static_cast<std::size_t>(r) * stride;
        ReachSatCell* __restrict cur = dst + static_cast<std::size_t>(r + 1) * stride;
        cur[0] = ReachSatCell{};
        double rmem = 0.0;
        std::int32_t rclaims = 0;
        std::int32_t rfirm = 0;
        for (std::int64_t c = 0; c < cols; ++c) {
            const int cl = claimed_row[c] ? 1 : 0;
            rmem += mem_row[c];
            rclaims += static_cast<std::int32_t>(claims_row[c] - cl);
            rfirm += static_cast<std::int32_t>(firm_row[c] - cl);
            cur[c + 1].mem = prev[c + 1].mem + rmem;
            cur[c + 1].claims = prev[c + 1].claims + rclaims;
            cur[c + 1].firm = prev[c + 1].firm + rfirm;
        }
    }
}

template <typename WithinFn>
inline double compute_reach_step_weight(std::size_t next, std::int64_t ncol, std::int64_t nrow, bool pin, double min_w,
                                        const ReachEvalParams& p, WithinFn&& within_least) {
    if (pin) {
        const int cl = p.claimed[next] ? 1 : 0;
        if (p.settled && p.firm[next] - cl > 0) return -1.0;
        const double load = p.mem[next];
        const double crowd = static_cast<double>(p.claims[next] - cl);
        return (1.0 + load) * (1.0 + p.press * crowd) * min_w;
    }
    if (p.sat != nullptr) {
        const std::size_t r0 = static_cast<std::size_t>(nrow > p.least ? nrow - p.least : 0);
        const std::size_t r1 = static_cast<std::size_t>(nrow + p.least + 1 < p.rows ? nrow + p.least + 1 : p.rows);
        const std::size_t c0 = static_cast<std::size_t>(ncol > p.least ? ncol - p.least : 0);
        const std::size_t c1 = static_cast<std::size_t>(ncol + p.least + 1 < p.cols ? ncol + p.least + 1 : p.cols);
        const ReachSatCell* row0 = p.sat + r0 * p.sat_stride;
        const ReachSatCell* row1 = p.sat + r1 * p.sat_stride;
        const ReachSatCell& tl = row0[c0];
        const ReachSatCell& tr = row0[c1];
        const ReachSatCell& bl = row1[c0];
        const ReachSatCell& br = row1[c1];
        if (p.settled && (br.firm - tr.firm) - (bl.firm - tl.firm) > 0) return -1.0;
        const double load = (br.mem - tr.mem) - (bl.mem - tl.mem);
        const double crowd = static_cast<double>((br.claims - tr.claims) - (bl.claims - tl.claims));
        return (1.0 + load) * (1.0 + p.press * crowd) * min_w;
    }
    double load = 0;
    double crowd = 0;
    int shut = 0;
    within_least(next, [&](std::size_t idx) {
        load += p.mem[idx];
        const int cl = p.claimed[idx] ? 1 : 0;
        crowd += static_cast<double>(p.claims[idx] - cl);
        if (p.settled) shut += p.firm[idx] - cl;
    });
    return shut > 0 ? -1.0 : (1.0 + load) * (1.0 + p.press * crowd) * min_w;
}

template <std::size_t Arity, typename Node, typename Entry, typename Better, typename WithinFn>
inline void relax_reach_neighbor(std::size_t at, std::size_t next, std::int64_t ncol, std::int64_t nrow, double spent,
                                 Node* nodes, const ReachEvalParams& p, std::vector<Entry>& open,
                                 Better better, WithinFn&& within_least) {
    const std::uint8_t f = p.flags[next];
    if ((f & flag_centre) != 0 || (f & (flag_wanted | flag_roomy)) == 0) return;
    const bool pin = (f & flag_wanted) != 0;
    Node& dst = nodes[next];
    const double min_w = (pin || (f & flag_broad) != 0) ? 1.0 : p.pinch;
    const bool has_cost = dst.cost_stamp == p.cost_epoch;
    if (has_cost && spent + min_w >= dst.cost) return;
    if (dst.weight_stamp != p.sweep) {
        dst.step_w = compute_reach_step_weight(next, ncol, nrow, pin, min_w, p, within_least);
        dst.weight_stamp = p.sweep;
    }
    if (dst.step_w < 0.0) return;
    const double reached = spent + dst.step_w;
    if (has_cost && reached >= dst.cost) return;
    dst.cost_stamp = p.cost_epoch;
    dst.cost = reached;
    dst.came = static_cast<std::uint32_t>(at);
    reach_heap_push<Arity>(open, Entry{reached, next}, better);
}

template <std::size_t Arity, typename Node, typename Entry, typename Better, typename TakeFn>
void commit_reach_path(std::size_t at, Rail& rail, Node* nodes, const std::uint8_t* flags,
                       std::uint32_t cost_epoch, std::vector<std::size_t>& path, std::vector<Entry>& open,
                       Better better, TakeFn&& take_fn, std::size_t& left) {
    path.clear();
    for (std::size_t step = at; (flags[step] & flag_centre) == 0; step = static_cast<std::size_t>(nodes[step].came))
        path.push_back(step);
    std::reverse(path.begin(), path.end());
    for (const std::size_t step : path) {
        if ((flags[step] & flag_wanted) != 0) --left;
        take_fn(step);
        rail.parent[step] = static_cast<std::size_t>(nodes[step].came);
        rail.trail.push_back(step);
        nodes[step].cost_stamp = cost_epoch;
        nodes[step].cost = 0;
        reach_heap_push<Arity>(open, Entry{0, step}, better);
    }
}

struct HorizBounds {
    std::int64_t min_row = 0;
    std::int64_t max_row = -1;
    std::int64_t min_col = 0;
    std::int64_t max_col = -1;
    std::int64_t max_g = 0;
};

bool box_has_closed_cell(const Grid& grid, const char* open, std::int64_t cx, std::int64_t cy, std::int64_t g) {
    const std::int64_t r0 = cy > g ? cy - g : 0;
    const std::int64_t r1 = cy + g < grid.rows ? cy + g : grid.rows - 1;
    const std::int64_t c0 = cx > g ? cx - g : 0;
    const std::int64_t c1 = cx + g < grid.columns ? cx + g : grid.columns - 1;
    const std::size_t ucols = static_cast<std::size_t>(grid.columns);
    for (std::int64_t r = r0; r <= r1; ++r) {
        const char* row_open = open + static_cast<std::size_t>(r) * ucols;
        for (std::int64_t c = c0; c <= c1; ++c)
            if (!row_open[c]) return true;
    }
    return false;
}

template <typename GirthFn>
bool accumulate_trail_girth(const Grid& grid, std::int64_t least, Rail& rail, std::vector<double>& through,
                            std::vector<double>& carry, std::vector<std::int64_t>& horiz,
                            std::vector<std::size_t>& tight, HorizBounds& bounds, GirthFn&& girth_fn) {
    for (auto at = rail.trail.rbegin(); at != rail.trail.rend(); ++at) {
        through[*at] += rail.draw[*at];
        if (!rail.wanted[*at]) carry[*at] = std::max(carry[*at], std::abs(through[*at]));
        if (rail.parent[*at] == *at) continue;
        through[rail.parent[*at]] += through[*at];
        carry[rail.parent[*at]] = std::max(carry[rail.parent[*at]], std::abs(through[*at]));
    }
    const std::int64_t cols = grid.columns, rows = grid.rows;
    const std::size_t ucols = static_cast<std::size_t>(cols);
    const char* open = rail.open.data();
    std::int64_t* horiz_ptr = horiz.data();
    bool widened = false;
    for (const std::size_t at : rail.trail) {
        rail.girth[at] = rail.wanted[at] && carry[at] == 0 ? 0 : girth_fn(rail.net, carry[at]);
        rail.heaviest = std::max(rail.heaviest, carry[at]);
        const std::int64_t g = rail.girth[at];
        if (g <= least) continue;
        const std::size_t urow = at / ucols;
        const std::int64_t cy = static_cast<std::int64_t>(urow);
        const std::int64_t cx = static_cast<std::int64_t>(at - urow * ucols);
        const std::int64_t x0 = cx > g ? cx - g : 0;
        const std::int64_t x1 = cx + g < cols ? cx + g : cols - 1;
        if (!widened) {
            widened = true;
            bounds = {cy, cy, x0, x1, g};
        } else {
            bounds.min_row = std::min(bounds.min_row, cy);
            bounds.max_row = std::max(bounds.max_row, cy);
            bounds.min_col = std::min(bounds.min_col, x0);
            bounds.max_col = std::max(bounds.max_col, x1);
            bounds.max_g = std::max(bounds.max_g, g);
        }
        std::int64_t* hrow = horiz_ptr + urow * ucols;
        for (std::int64_t x = x0; x <= x1; ++x)
            if (g > hrow[x]) hrow[x] = g;
        if (rail.clearance[at] <= g) {
            const bool interior = cx >= g && cx + g < cols && cy >= g && cy + g < rows;
            if (interior || box_has_closed_cell(grid, open, cx, cy, g)) tight.push_back(at);
        }
    }
    for (const std::size_t at : rail.trail) {
        through[at] = 0;
        carry[at] = 0;
    }
    return widened;
}

template <typename OwnFn>
void apply_horizontal_sweep(const Grid& grid, std::vector<std::int64_t>& horiz, const HorizBounds& bounds, OwnFn&& own_fn) {
    const std::size_t ucols = static_cast<std::size_t>(grid.columns);
    const std::size_t width = static_cast<std::size_t>(bounds.max_col - bounds.min_col + 1);
    const std::size_t c0 = static_cast<std::size_t>(bounds.min_col);
    thread_local std::vector<std::int64_t> active;
    active.assign(width, unowned);
    const std::int64_t down_end = std::min<std::int64_t>(grid.rows - 1, bounds.max_row + bounds.max_g);
    for (std::int64_t row = bounds.min_row; row <= down_end; ++row) {
        const std::size_t off = static_cast<std::size_t>(row) * ucols + c0;
        const std::int64_t* hrow = horiz.data() + off;
        for (std::size_t k = 0; k < width; ++k) {
            const std::int64_t v = std::max(active[k] - 1, hrow[k]);
            active[k] = v;
            if (v >= 0) own_fn(off + k);
        }
    }
    active.assign(width, unowned);
    const std::int64_t up_start = std::max<std::int64_t>(0, bounds.min_row - bounds.max_g);
    for (std::int64_t row = bounds.max_row; row >= up_start; --row) {
        const std::size_t off = static_cast<std::size_t>(row) * ucols + c0;
        std::int64_t* hrow = horiz.data() + off;
        for (std::size_t k = 0; k < width; ++k) {
            const std::int64_t h = hrow[k];
            if (h != unowned) hrow[k] = unowned;
            const std::int64_t v = std::max(active[k] - 1, h);
            active[k] = v;
            if (v >= 0) own_fn(off + k);
        }
    }
}

bool box_reaches_owned(const Grid& grid, const char* owned, std::int64_t col, std::int64_t row, std::int64_t halo) {
    const std::int64_t r0 = row > halo ? row - halo : 0;
    const std::int64_t r1 = row + halo < grid.rows ? row + halo : grid.rows - 1;
    const std::int64_t c0 = col > halo ? col - halo : 0;
    const std::int64_t c1 = col + halo < grid.columns ? col + halo : grid.columns - 1;
    const std::size_t ucols = static_cast<std::size_t>(grid.columns);
    for (std::int64_t r = r0; r <= r1; ++r) {
        const char* row_owned = owned + static_cast<std::size_t>(r) * ucols;
        for (std::int64_t c = c0; c <= c1; ++c)
            if (row_owned[c] != 0) return true;
    }
    return false;
}

template <typename OwnFn, typename BarredFn>
void apply_settled_pad_halos(const Grid& grid, const PlanRules& rules, const std::vector<PourLoad>& loads,
                             const std::vector<std::vector<Spot>>& landings, std::int64_t halo, Rail& rail,
                             OwnFn&& own_fn, BarredFn&& barred_fn) {
    for (const std::size_t at : rail.trail)
        if (rail.wanted[at]) grid_within(grid, at, halo, own_fn);
    if (rules.pad_vias) return;
    const char* owned = rail.owned.data();
    for (std::size_t i = 0; i < loads.size(); ++i) {
        if (loads[i].net != rail.net) continue;
        std::optional<std::size_t> best_sc;
        Nm best_dist = 0;
        for (const Spot& spot : landings[i]) {
            if (best_sc && spot.second >= best_dist) continue;
            if (spot.first.x < grid.origin.x || spot.first.y < grid.origin.y) continue;
            const std::int64_t col = (spot.first.x - grid.origin.x) / grid.cell;
            const std::int64_t row = (spot.first.y - grid.origin.y) / grid.cell;
            if (!grid.inside(col, row)) continue;
            const std::size_t sc = grid.index(col, row);
            if (!rail.open[sc] || barred_fn(sc) > 0) continue;
            if (!box_reaches_owned(grid, owned, col, row, halo)) continue;
            best_sc = sc;
            best_dist = spot.second;
        }
        if (best_sc) grid_within(grid, *best_sc, halo, own_fn);
    }
}

}

std::size_t Planner::reach(Rail& rail, std::size_t most) {
    if (rail.centre.empty()) lift(rail);
    if (rail.sought == 0) return 0;
    if (nodes_.size() != cells_) {
        nodes_.assign(cells_, ReachNode{});
        cost_epoch_ = 0;
        sweep_ = 0;
    }
    if (++sweep_ == 0) {
        for (ReachNode& node : nodes_) node.weight_stamp = 0;
        sweep_ = 1;
    }
    if (++cost_epoch_ == 0) {
        for (ReachNode& node : nodes_) node.cost_stamp = 0;
        cost_epoch_ = 1;
    }
    constexpr std::size_t heap_arity = side_x.size();
    const auto better = [](const ReachEntry& a, const ReachEntry& b) {
        return a.cost < b.cost || (a.cost == b.cost && a.cell < b.cell);
    };
    open_.clear();
    if (rail.trail.empty()) {
        take(rail, rail.root);
        rail.parent[rail.root] = rail.root;
        rail.trail.push_back(rail.root);
    }
    ReachNode* const nodes = nodes_.data();
    const std::uint8_t* const flags = rail.flags.data();
    std::size_t left = 0, joined = 0, sole_goal = 0;
    for (const std::size_t cell : rail.wanted_cells)
        if ((flags[cell] & flag_centre) == 0) {
            ++left;
            sole_goal = cell;
        }
    if (left == 0 || most == 0) return 0;
    for (const std::size_t at : rail.trail) {
        nodes[at].cost_stamp = cost_epoch_;
        nodes[at].cost = 0;
        reach_heap_push<heap_arity>(open_, ReachEntry{0, at}, better);
    }
    thread_local std::vector<ReachSatCell> sat_buf;
    const bool use_sat = static_cast<std::int64_t>(cells_) * static_cast<std::int64_t>(std::max<std::size_t>(1, rails_.size())) <=
                         std::numeric_limits<std::int32_t>::max();
    if (use_sat) build_reach_sat(grid_.rows, grid_.columns, memory_.data(), claims_.data(), firm_.data(), rail.claimed.data(), rail.settled, sat_buf);
    const std::size_t ucols = static_cast<std::size_t>(grid_.columns);
    const ReachEvalParams params{flags, memory_.data(), claims_.data(), firm_.data(), rail.claimed.data(),
                                 use_sat ? sat_buf.data() : nullptr, ucols + 1, least_, rail.settled,
                                 press_, variant_.pinch, least_ == 1, grid_.columns, grid_.rows, ucols, sweep_, cost_epoch_};
    const auto within_least = [&](std::size_t next, auto&& fn) { within(next, least_, fn); };
    const auto take_fn = [&](std::size_t step) { take(rail, step); };
    while (!open_.empty() && left > 0 && joined < most) {
        const ReachEntry cur = reach_heap_pop<heap_arity>(open_, better);
        if (cur.cost > nodes[cur.cell].cost) continue;
        if (left == 1 && cur.cell != sole_goal && nodes[sole_goal].cost_stamp == cost_epoch_ &&
            cur.cost + 1.0 >= nodes[sole_goal].cost) {
            commit_reach_path<heap_arity>(sole_goal, rail, nodes, flags, cost_epoch_, path_, open_, better, take_fn, left);
            ++joined;
            break;
        }
        if ((flags[cur.cell] & (flag_wanted | flag_centre)) == flag_wanted) {
            commit_reach_path<heap_arity>(cur.cell, rail, nodes, flags, cost_epoch_, path_, open_, better, take_fn, left);
            ++joined;
            if (left == 1) {
                for (const std::size_t cell : rail.wanted_cells)
                    if ((flags[cell] & flag_centre) == 0) {
                        sole_goal = cell;
                        break;
                    }
            }
            continue;
        }
        const std::size_t urow = cur.cell / params.ucols;
        const std::int64_t row = static_cast<std::int64_t>(urow);
        const std::int64_t col = static_cast<std::int64_t>(cur.cell - urow * params.ucols);
        if (col + 1 < params.cols) relax_reach_neighbor<heap_arity>(cur.cell, cur.cell + 1, col + 1, row, cur.cost, nodes, params, open_, better, within_least);
        if (row + 1 < params.rows) relax_reach_neighbor<heap_arity>(cur.cell, cur.cell + params.ucols, col, row + 1, cur.cost, nodes, params, open_, better, within_least);
        if (col > 0) relax_reach_neighbor<heap_arity>(cur.cell, cur.cell - 1, col - 1, row, cur.cost, nodes, params, open_, better, within_least);
        if (row > 0) relax_reach_neighbor<heap_arity>(cur.cell, cur.cell - params.ucols, col, row - 1, cur.cost, nodes, params, open_, better, within_least);
    }
    return joined;
}

void Planner::grow(Rail& rail) {
    reach(rail, std::numeric_limits<std::size_t>::max());
    swell(rail);
}

void Planner::swell(Rail& rail) {
    if (through_.size() != cells_) {
        through_.assign(cells_, 0);
        carry_.assign(cells_, 0);
        horiz_.assign(cells_, unowned);
    }
    HorizBounds bounds;
    const bool widened = accumulate_trail_girth(
        grid_, least_, rail, through_, carry_, horiz_, tight_, bounds,
        [&](int net, double amps) { return girth_for(net, amps); });
    if (widened) apply_horizontal_sweep(grid_, horiz_, bounds, [&](std::size_t cell) { own(rail, cell); });
    if (rail.settled) {
        apply_settled_pad_halos(
            grid_, rules_, loads_, landings_, pad_halo_for(rail.net), rail,
            [&](std::size_t cell) { own(rail, cell); },
            [&](std::size_t cell) { return barred(rail, cell); });
    }
}

std::size_t Planner::contested() {
    std::size_t count = tight_.size();
    const double step = constants::power_memory.value;
    double* __restrict mem = memory_.data();
    for (const std::size_t at : tight_) mem[at] += step;
    tight_.clear();
    const int* __restrict claims = claims_.data();
    for (std::size_t at = 0; at < cells_; ++at) {
        if (claims[at] <= 1) continue;
        std::size_t hits = 0;
        for (const Rail& rail : rails_)
            if (rail.owned[at]) ++hits;
        if (hits > 0) {
            mem[at] += static_cast<double>(hits) * step;
            count += hits;
        }
    }
    return count;
}

}
