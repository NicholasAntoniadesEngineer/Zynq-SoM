#include "schgen/route_global.hpp"

#include "schgen/layout_geometry.hpp"
#include "schgen/perf_config.hpp"
#include "schgen/route_search.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <iomanip>
#include <limits>
#include <sstream>
#include <utility>

namespace schgen::route {

const std::vector<std::uint32_t>* GlobalGuide::way_of(int net) const {
    const auto found = nodes.find(net);
    return found == nodes.end() ? nullptr : &found->second;
}

std::optional<std::uint32_t> GlobalGuide::node_of(Point at, std::size_t layer) const {
    if (layer >= slot_of.size() || slot_of[layer] < 0 || at.x < box.x0 || at.y < box.y0) return std::nullopt;
    const std::size_t column = std::min(columns - 1, static_cast<std::size_t>((at.x - box.x0) / cell));
    const std::size_t row = std::min(rows - 1, static_cast<std::size_t>((at.y - box.y0) / cell));
    return static_cast<std::uint32_t>((static_cast<std::size_t>(slot_of[layer]) * rows + row) * columns + column);
}

bool GlobalGuide::on(const std::vector<std::uint32_t>& way, Point at, std::size_t layer) const {
    if (layer >= slot_of.size() || slot_of[layer] < 0) return true;
    const std::optional<std::uint32_t> node = node_of(at, layer);
    return node && std::binary_search(way.begin(), way.end(), *node);
}

std::vector<double> GlobalGuide::to_go(const std::vector<std::uint32_t>& way, const std::vector<std::uint32_t>& goals, const std::vector<char>& usable, double via_cells) const {
    const std::size_t cells = columns * rows, layers = usable.size(), count = cells * layers;
    std::vector<double> field(count, std::numeric_limits<double>::infinity());
    if (count == 0) return field;
    struct HeapItem {
        double cost = 0.0;
        std::uint32_t node = 0;
    };
    struct GuideScratch {
        std::vector<HeapItem> heap;
        std::vector<double> cell_weight;
        double weight_base = 0.0;
        std::vector<std::uint32_t> via_stamp;
        std::uint32_t epoch = 0;
        std::vector<std::size_t> usable_offsets;
        std::vector<char> active_slots;
    };
    thread_local GuideScratch scratch;
    constexpr std::size_t arity = static_cast<std::size_t>(constants::guide_heap_arity.value);
    const auto heap_push = [&](HeapItem entry) {
        std::size_t i = scratch.heap.size();
        scratch.heap.push_back(entry);
        while (i > 0) {
            const std::size_t p = (i - 1) / arity;
            if (!(entry.cost < scratch.heap[p].cost)) break;
            scratch.heap[i] = scratch.heap[p];
            i = p;
        }
        scratch.heap[i] = entry;
    };
    const auto heap_pop = [&]() -> HeapItem {
        const HeapItem top = scratch.heap.front();
        const HeapItem last = scratch.heap.back();
        scratch.heap.pop_back();
        const std::size_t n = scratch.heap.size();
        if (n > 0) {
            std::size_t i = 0;
            for (;;) {
                const std::size_t first = i * arity + 1;
                if (first >= n) break;
                std::size_t best = first;
                const std::size_t end = std::min(n, first + arity);
                for (std::size_t c = first + 1; c < end; ++c)
                    if (scratch.heap[c].cost < scratch.heap[best].cost) best = c;
                if (!(scratch.heap[best].cost < last.cost)) break;
                scratch.heap[i] = scratch.heap[best];
                i = best;
            }
            scratch.heap[i] = last;
        }
        return top;
    };
    scratch.heap.clear();
    scratch.active_slots.assign(layers, 0);
    std::size_t min_c = columns, max_c = 0, min_r = rows, max_r = 0;
    bool any_goal = false;
    for (const std::uint32_t goal : goals)
        if (goal < count && field[goal] > 0.0) {
            field[goal] = 0.0;
            heap_push({0.0, goal});
            any_goal = true;
            const std::size_t slot = goal / cells;
            const std::size_t xy = goal - slot * cells;
            const std::size_t row = xy / columns, col = xy - row * columns;
            scratch.active_slots[slot] = 1;
            min_c = std::min(min_c, col);
            max_c = std::max(max_c, col);
            min_r = std::min(min_r, row);
            max_r = std::max(max_r, row);
        }
    if (!any_goal) return field;
    scratch.usable_offsets.clear();
    bool goal_on_usable = false;
    for (std::size_t slot = 0; slot < layers; ++slot)
        if (usable[slot]) {
            scratch.usable_offsets.push_back(slot * cells);
            if (scratch.active_slots[slot]) goal_on_usable = true;
        }
    if (goal_on_usable)
        for (std::size_t slot = 0; slot < layers; ++slot)
            if (usable[slot]) scratch.active_slots[slot] = 1;
    const double off = constants::stray_ratio.value, slant = std::sqrt(2.0);
    if (scratch.cell_weight.size() < count || scratch.weight_base != off) {
        scratch.cell_weight.assign(count, off);
        scratch.weight_base = off;
    }
    for (const std::uint32_t node : way)
        if (node < count) {
            scratch.cell_weight[node] = 1.0;
            const std::size_t slot = node / cells;
            const std::size_t xy = node - slot * cells;
            const std::size_t row = xy / columns, col = xy - row * columns;
            min_c = std::min(min_c, col);
            max_c = std::max(max_c, col);
            min_r = std::min(min_r, row);
            max_r = std::max(max_r, row);
        }
    const std::size_t c0 = min_c > 0 ? min_c - 1 : 0, c1 = std::min(columns - 1, max_c + 1);
    const std::size_t r0 = min_r > 0 ? min_r - 1 : 0, r1 = std::min(rows - 1, max_r + 1);
    if (scratch.via_stamp.size() < cells) {
        scratch.via_stamp.assign(cells, 0);
        scratch.epoch = 0;
    }
    if (++scratch.epoch == 0) {
        std::fill(scratch.via_stamp.begin(), scratch.via_stamp.end(), 0);
        scratch.epoch = 1;
    }
    const std::uint32_t epoch = scratch.epoch;
    double* const f = field.data();
    const double* const w = scratch.cell_weight.data();
    const std::uint32_t stride = static_cast<std::uint32_t>(columns);
    while (!scratch.heap.empty()) {
        const HeapItem cur = heap_pop();
        const double cost = cur.cost;
        const std::uint32_t at = cur.node;
        if (cost > f[at]) continue;
        const std::size_t slot = at / cells;
        const std::size_t xy = at - slot * cells;
        const std::size_t row = xy / columns, column = xy - row * columns;
        const double here = w[at];
        const bool has_l = column > c0, has_r = column < c1, has_u = row > r0, has_d = row < r1;
        const auto relax_card = [&](std::uint32_t next) {
            const double step = cost + (here + w[next]) / 2.0;
            if (step < f[next]) {
                f[next] = step;
                heap_push({step, next});
            }
        };
        const auto relax_diag = [&](std::uint32_t next) {
            const double step = cost + slant * (here + w[next]) / 2.0;
            if (step < f[next]) {
                f[next] = step;
                heap_push({step, next});
            }
        };
        if (has_u) {
            const std::uint32_t up = at - stride;
            if (has_l) relax_diag(up - 1);
            relax_card(up);
            if (has_r) relax_diag(up + 1);
        }
        if (has_l) relax_card(at - 1);
        if (has_r) relax_card(at + 1);
        if (has_d) {
            const std::uint32_t dn = at + stride;
            if (has_l) relax_diag(dn - 1);
            relax_card(dn);
            if (has_r) relax_diag(dn + 1);
        }
        if (!usable[slot] || scratch.via_stamp[xy] == epoch) continue;
        scratch.via_stamp[xy] = epoch;
        const double via_step = cost + via_cells;
        for (const std::size_t base_off : scratch.usable_offsets) {
            const std::uint32_t next = static_cast<std::uint32_t>(base_off + xy);
            if (via_step < f[next]) {
                f[next] = via_step;
                heap_push({via_step, next});
            }
        }
    }
    for (const std::uint32_t node : way)
        if (node < count) scratch.cell_weight[node] = off;
    if (c0 > 0 || c1 + 1 < columns || r0 > 0 || r1 + 1 < rows) {
        const double card_step = off, diag_step = slant * off;
        for (std::size_t slot = 0; slot < layers; ++slot) {
            if (!scratch.active_slots[slot]) continue;
            double* const plane = f + slot * cells;
            const auto relax_above = [&](std::size_t row, std::size_t col) {
                double best = plane[row * columns + col];
                const std::size_t prev = (row - 1) * columns;
                best = std::min(best, plane[prev + col] + card_step);
                if (col > 0) best = std::min(best, plane[prev + col - 1] + diag_step);
                if (col + 1 < columns) best = std::min(best, plane[prev + col + 1] + diag_step);
                plane[row * columns + col] = best;
            };
            const auto relax_below = [&](std::size_t row, std::size_t col) {
                double best = plane[row * columns + col];
                const std::size_t nxt = (row + 1) * columns;
                best = std::min(best, plane[nxt + col] + card_step);
                if (col > 0) best = std::min(best, plane[nxt + col - 1] + diag_step);
                if (col + 1 < columns) best = std::min(best, plane[nxt + col + 1] + diag_step);
                plane[row * columns + col] = best;
            };
            for (std::size_t row = r0; row < rows; ++row) {
                const std::size_t base_row = row * columns;
                if (row <= r1) {
                    if (row > 0) {
                        for (std::size_t col = 0; col < c0; ++col) relax_above(row, col);
                        for (std::size_t col = c1 + 1; col < columns; ++col) relax_above(row, col);
                    }
                    for (std::size_t col = c0; col > 0; --col) plane[base_row + col - 1] = std::min(plane[base_row + col - 1], plane[base_row + col] + card_step);
                    for (std::size_t col = c1 + 1; col < columns; ++col) plane[base_row + col] = std::min(plane[base_row + col], plane[base_row + col - 1] + card_step);
                } else {
                    if (row > 0)
                        for (std::size_t col = 0; col < columns; ++col) relax_above(row, col);
                    for (std::size_t col = 1; col < columns; ++col) plane[base_row + col] = std::min(plane[base_row + col], plane[base_row + col - 1] + card_step);
                    for (std::size_t col = columns - 1; col > 0; --col) plane[base_row + col - 1] = std::min(plane[base_row + col - 1], plane[base_row + col] + card_step);
                }
            }
            for (std::size_t r_step = r1 + 1; r_step-- > 0;) {
                const std::size_t row = r_step;
                const std::size_t base_row = row * columns;
                if (row >= r0) {
                    if (row + 1 < rows) {
                        for (std::size_t col = 0; col < c0; ++col) relax_below(row, col);
                        for (std::size_t col = c1 + 1; col < columns; ++col) relax_below(row, col);
                    }
                    for (std::size_t col = c0; col > 0; --col) plane[base_row + col - 1] = std::min(plane[base_row + col - 1], plane[base_row + col] + card_step);
                    for (std::size_t col = c1 + 1; col < columns; ++col) plane[base_row + col] = std::min(plane[base_row + col], plane[base_row + col - 1] + card_step);
                } else {
                    if (row + 1 < rows)
                        for (std::size_t col = 0; col < columns; ++col) relax_below(row, col);
                    for (std::size_t col = 1; col < columns; ++col) plane[base_row + col] = std::min(plane[base_row + col], plane[base_row + col - 1] + card_step);
                    for (std::size_t col = columns - 1; col > 0; --col) plane[base_row + col - 1] = std::min(plane[base_row + col - 1], plane[base_row + col] + card_step);
                }
            }
        }
    }
    return field;
}

std::optional<Box> GlobalGuide::extent_of(int net) const {
    const std::vector<std::uint32_t>* way = way_of(net);
    if (way == nullptr || way->empty()) return std::nullopt;
    std::size_t first_column = columns, last_column = 0, first_row = rows, last_row = 0;
    for (const std::uint32_t node : *way) {
        const std::size_t column = node % columns, row = (node / columns) % rows;
        first_column = std::min(first_column, column);
        last_column = std::max(last_column, column);
        first_row = std::min(first_row, row);
        last_row = std::max(last_row, row);
    }
    return Box{box.x0 + static_cast<Nm>(first_column) * cell, box.y0 + static_cast<Nm>(first_row) * cell, box.x0 + static_cast<Nm>(last_column + 1) * cell, box.y0 + static_cast<Nm>(last_row + 1) * cell};
}

bool GlobalGuide::holds(int net, Point at, std::size_t layer) const {
    const std::vector<std::uint32_t>* way = way_of(net);
    return way == nullptr || on(*way, at, layer);
}

namespace {

constexpr NamedConstant slanted_edge_count{"slanted_edge_count", 4, "count", "geometry",
    "number of orthogonal cell edges averaged for a diagonal global grid step"};
constexpr NamedConstant global_measure_parallel_min_cells{"global_measure_parallel_min_cells", 256, "cells", "policy",
    "minimum global grid node count before Planner::measure fans out row measurements across worker slots"};
constexpr NamedConstant global_min_cell_nm{"global_min_cell_nm", 1800000, "nm", "policy",
    "minimum coarse global planner cell size preventing single-ball discretization aliasing on fine-pitch arrays"};
constexpr NamedConstant global_hv_min_inner_sig{"global_hv_min_inner_sig", 2, "layers", "policy",
    "minimum inner signal layer count to activate alternating H/V preferred routing directions in global planning"};
constexpr NamedConstant global_hv_wrong_way_ratio{"global_hv_wrong_way_ratio", 1.8, "ratio", "policy",
    "step cost multiplier for routing orthogonal to an inner signal layer's preferred axis"};
constexpr NamedConstant global_outer_min_inner_sig{"global_outer_min_inner_sig", 4, "layers", "policy",
    "minimum inner signal layer count to apply outer-layer transit penalty in global planning"};
constexpr NamedConstant global_outer_transit_ratio{"global_outer_transit_ratio", 3.6, "ratio", "policy",
    "step cost multiplier on outer component layers in global planning when dedicated inner signal layers carry transit"};
constexpr NamedConstant global_overuse_corridor_ratio{"global_overuse_corridor_ratio", 0.5, "ratio", "policy",
    "global overuse per link threshold above which strict global corridor enforcement is relaxed"};
constexpr NamedConstant global_bga_min_pads{"global_bga_min_pads", 64, "pads", "policy",
    "minimum single-layer SMD pad count on a component before isotropic inner-layer global escape activates"};
constexpr NamedConstant global_bga_min_axis{"global_bga_min_axis", 6, "rows", "policy",
    "minimum distinct X and Y pad-grid coordinates required to classify a component as a 2D area-array BGA in global planning"};
constexpr NamedConstant global_bga_axis_tol_nm{"global_bga_axis_tol_nm", 150000, "nm", "policy",
    "coordinate clustering tolerance used when counting distinct X and Y rows of a candidate BGA pad array in global planning"};
constexpr NamedConstant global_bga_margin_nm{"global_bga_margin_nm", 1000000, "nm", "policy",
    "outward expansion around a detected BGA pad array where inner layers allow isotropic global escape"};
[[maybe_unused]] constexpr std::array route_global_local_registry{
    slanted_edge_count, global_measure_parallel_min_cells, global_min_cell_nm,
    global_hv_min_inner_sig, global_hv_wrong_way_ratio, global_outer_min_inner_sig,
    global_outer_transit_ratio, global_overuse_corridor_ratio,
    global_bga_min_pads, global_bga_min_axis, global_bga_axis_tol_nm, global_bga_margin_nm};

enum class AxisBias : std::uint8_t { none, horizontal, vertical, outer };

struct VippoSite {
    Point at{};
    int net = no_net;
};

struct Tree {
    std::vector<std::uint32_t> nodes, edges, exits, half_edges, half_exits, vias, via_weights;
    std::size_t missed = 0;
    std::uint32_t weight_half = 2, via_weight = 1;
};

struct Open {
    double estimate = 0;
    std::uint32_t serial = 0, node = 0;
    bool operator>(const Open& other) const { return estimate != other.estimate ? estimate > other.estimate : serial > other.serial; }
};

struct NodeState {
    double cost = 0.0;
    std::uint32_t parent = 0;
    std::uint32_t stamp = 0;
};

struct VoidEdge {
    std::uint32_t edge = 0;
    std::size_t layer = 0;
    Point mid{};
};

void planner_heap_push(std::vector<Open>& heap, Open entry) {
    constexpr std::size_t arity = static_cast<std::size_t>(constants::guide_heap_arity.value);
    std::size_t i = heap.size();
    heap.push_back(entry);
    while (i > 0) {
        const std::size_t p = (i - 1) / arity;
        if (!(heap[p] > entry)) break;
        heap[i] = heap[p];
        i = p;
    }
    heap[i] = entry;
}

Open planner_heap_pop(std::vector<Open>& heap) {
    constexpr std::size_t arity = static_cast<std::size_t>(constants::guide_heap_arity.value);
    const Open top = heap.front();
    const Open last = heap.back();
    heap.pop_back();
    const std::size_t n = heap.size();
    if (n > 0) {
        std::size_t i = 0;
        for (;;) {
            const std::size_t first = i * arity + 1;
            if (first >= n) break;
            std::size_t best = first;
            const std::size_t end = std::min(n, first + arity);
            for (std::size_t c = first + 1; c < end; ++c)
                if (heap[best] > heap[c]) best = c;
            if (!(last > heap[best])) break;
            heap[i] = heap[best];
            i = best;
        }
        heap[i] = last;
    }
    return top;
}

class CostPatchGuard {
public:
    CostPatchGuard(double* ec, std::vector<std::pair<std::uint32_t, double>>& edge_undo,
                   double* dc, std::vector<std::pair<std::uint32_t, double>>& drill_undo) noexcept
        : ec_(ec), edge_undo_(edge_undo), dc_(dc), drill_undo_(drill_undo) {}
    CostPatchGuard(const CostPatchGuard&) = delete;
    CostPatchGuard& operator=(const CostPatchGuard&) = delete;
    ~CostPatchGuard() {
        if (ec_ != nullptr)
            for (std::size_t i = edge_undo_.size(); i-- > 0;) ec_[edge_undo_[i].first] = edge_undo_[i].second;
        if (dc_ != nullptr)
            for (std::size_t i = drill_undo_.size(); i-- > 0;) dc_[drill_undo_[i].first] = drill_undo_[i].second;
        edge_undo_.clear();
        drill_undo_.clear();
    }

private:
    double* ec_;
    std::vector<std::pair<std::uint32_t, double>>& edge_undo_;
    double* dc_;
    std::vector<std::pair<std::uint32_t, double>>& drill_undo_;
};

class Planner {
public:
    Planner(const World& world, Nm via_length) : world_(world), board_(world.board()) {
        const NetClass& base = board_.rules.classes.front();
        const ViaKind& kind = board_.rules.vias[base.via];
        pitch_ = base.track + base.clearance;
        half_ = base.track / 2;
        const std::size_t base_tracks = static_cast<std::size_t>(constants::global_tracks.value);
        const Nm min_cell = static_cast<Nm>(global_min_cell_nm.value);
        tracks_per_cell_ = std::max(base_tracks, static_cast<std::size_t>((min_cell + pitch_ - 1) / std::max<Nm>(1, pitch_)));
        cell_ = static_cast<Nm>(tracks_per_cell_) * pitch_;
        columns_ = std::max<std::size_t>(1, static_cast<std::size_t>((board_.outline.x1 - board_.outline.x0 + cell_ - 1) / cell_));
        rows_ = std::max<std::size_t>(1, static_cast<std::size_t>((board_.outline.y1 - board_.outline.y0 + cell_ - 1) / cell_));
        slot_of_.assign(board_.rules.layers.size(), -1);
        for (std::size_t layer = 0; layer < board_.rules.layers.size(); ++layer)
            if (board_.rules.layers[layer].kind == LayerKind::signal) {
                slot_of_[layer] = static_cast<std::int32_t>(layer_of_.size());
                layer_of_.push_back(layer);
            }
        init_axis_bias();
        cells_ = columns_ * rows_;
        count_ = cells_ * layer_of_.size();
        init_bga_cells();
        via_tracks_ = static_cast<double>(kind.pad + base.clearance) / static_cast<double>(pitch_);
        via_cost_ = static_cast<double>(via_length) / static_cast<double>(cell_);
        allocate_tables();
        measure(kind, base);
    }

    GlobalPlan run(const std::vector<GlobalNet>& nets) {
        GlobalPlan plan;
        std::vector<Tree> trees(nets.size());
        for (const GlobalNet& net : nets) {
            plan.report.nets += 1;
            plan.report.links += net.plane ? net.pins.size() : net.pins.size() - (net.pins.empty() ? 0 : 1);
        }
        std::vector<Tree> best;
        std::size_t best_round = 0;
        for (std::size_t round = 0; round < static_cast<std::size_t>(constants::global_rounds.value); ++round) {
            pressure_ = round == 0 ? 0 : constants::global_pressure.value * std::pow(constants::global_growth.value, static_cast<double>(round - 1));
            refresh_all_costs();
            for (std::size_t index = 0; index < nets.size(); ++index) {
                if (round > 0 && !strained(trees[index])) continue;
                lift(trees[index]);
                lay(nets[index], trees[index]);
            }
            plan.report.rounds = round + 1;
            plan.report.overuse.push_back(remember());
            if (best.empty() || plan.report.overuse.back() < plan.report.overuse[best_round]) {
                best = trees;
                best_round = round;
            }
            if (plan.report.overuse.back() <= 0 || round - best_round >= static_cast<std::size_t>(constants::global_patience.value)) break;
        }
        for (Tree& tree : trees) lift(tree);
        trees = std::move(best);
        for (const Tree& tree : trees) {
            const std::uint32_t full = tree.weight_half;
            const std::uint32_t half_w = (tree.weight_half + 1) / 2;
            for (const std::uint32_t edge : tree.edges) demand_[edge] += full;
            for (const std::uint32_t edge : tree.exits) exits_[edge] += full;
            for (const std::uint32_t edge : tree.half_edges) demand_[edge] += half_w;
            for (const std::uint32_t edge : tree.half_exits) exits_[edge] += half_w;
            for (std::size_t vi = 0; vi < tree.vias.size(); ++vi) {
                const std::uint32_t w = vi < tree.via_weights.size() ? tree.via_weights[vi] : tree.via_weight;
                via_demand_[tree.vias[vi]] += w;
            }
        }
        plan.report.kept = best_round + 1;
        plan.guide.box = board_.outline;
        plan.guide.cell = cell_;
        plan.guide.columns = columns_;
        plan.guide.rows = rows_;
        plan.guide.slot_of = slot_of_;
        double length = 0;
        for (std::size_t index = 0; index < nets.size(); ++index) {
            Tree& tree = trees[index];
            std::sort(tree.nodes.begin(), tree.nodes.end());
            tree.nodes.erase(std::unique(tree.nodes.begin(), tree.nodes.end()), tree.nodes.end());
            length += static_cast<double>(tree.edges.size() + tree.exits.size()) + std::sqrt(2.0) * static_cast<double>(tree.half_edges.size() + tree.half_exits.size()) / 4;
            plan.report.vias += tree.vias.size();
            unplanned_ += tree.missed;
            std::vector<std::uint32_t>& way = plan.guide.nodes[nets[index].net];
            way.insert(way.end(), tree.nodes.begin(), tree.nodes.end());
            std::sort(way.begin(), way.end());
            way.erase(std::unique(way.begin(), way.end()), way.end());
        }
        plan.report.text = text(plan.report, length);
        return plan;
    }

private:
    struct GoalTarget {
        bool drop = false;
        bool has_goals = false;
        bool single_xy = false;
        std::size_t goal_col = 0;
        std::size_t goal_row = 0;
        std::size_t columns = 0;
        const double* h_drop = nullptr;
        std::vector<std::pair<std::size_t, std::size_t>> multi_xy;

        double ahead(std::size_t col, std::size_t row, double diag_diff) const {
            if (drop) return h_drop != nullptr ? h_drop[row * columns + col] : 0.0;
            if (!has_goals) return 0.0;
            if (single_xy) {
                const double across = static_cast<double>(col > goal_col ? col - goal_col : goal_col - col);
                const double down = static_cast<double>(row > goal_row ? row - goal_row : goal_row - row);
                return std::max(across, down) + diag_diff * std::min(across, down);
            }
            double best = std::numeric_limits<double>::max();
            for (const auto& [gc, gr] : multi_xy) {
                const double across = static_cast<double>(col > gc ? col - gc : gc - col);
                const double down = static_cast<double>(row > gr ? row - gr : gr - row);
                best = std::min(best, std::max(across, down) + diag_diff * std::min(across, down));
            }
            return best;
        }
    };

    void init_axis_bias() {
        slot_axis_.assign(layer_of_.size(), AxisBias::none);
        std::size_t inner_sig = 0;
        for (const std::size_t layer : layer_of_)
            if (layer > 0 && layer + 1 < board_.rules.layers.size()) ++inner_sig;
        if (inner_sig < static_cast<std::size_t>(global_hv_min_inner_sig.value)) return;
        const bool penalize_outer = inner_sig >= static_cast<std::size_t>(global_outer_min_inner_sig.value);
        std::size_t inner_idx = 0;
        for (std::size_t slot = 0; slot < layer_of_.size(); ++slot) {
            const std::size_t layer = layer_of_[slot];
            if (layer == 0 || layer + 1 >= board_.rules.layers.size()) {
                if (penalize_outer) slot_axis_[slot] = AxisBias::outer;
                continue;
            }
            slot_axis_[slot] = (inner_idx % 2 == 0) ? AxisBias::horizontal : AxisBias::vertical;
            ++inner_idx;
        }
    }

    static std::size_t distinct_coord_count(std::vector<Nm>& vals, Nm tol) {
        if (vals.empty()) return 0;
        std::sort(vals.begin(), vals.end());
        std::size_t count = 1;
        Nm prev = vals.front();
        for (std::size_t i = 1; i < vals.size(); ++i)
            if (vals[i] - prev > tol) {
                prev = vals[i];
                ++count;
            }
        return count;
    }

    void init_bga_cells() {
        bga_cell_.assign(cells_, 0);
        std::unordered_map<std::string, std::vector<Point>> by_part;
        for (const Item& item : board_.fixed) {
            if (item.kind != ItemKind::pad || item.first != item.last || item.owner.empty()) continue;
            const std::size_t dot = item.owner.find('.');
            const Box pb = item.shape.bound();
            by_part[dot == std::string::npos ? item.owner : item.owner.substr(0, dot)].push_back({(pb.x0 + pb.x1) / 2, (pb.y0 + pb.y1) / 2});
        }
        const std::size_t min_pads = static_cast<std::size_t>(global_bga_min_pads.value);
        const std::size_t min_axis = static_cast<std::size_t>(global_bga_min_axis.value);
        const Nm tol = static_cast<Nm>(global_bga_axis_tol_nm.value);
        const Nm margin = static_cast<Nm>(global_bga_margin_nm.value);
        for (const auto& [part, pts] : by_part) {
            if (pts.size() < min_pads) continue;
            std::vector<Nm> xs, ys;
            xs.reserve(pts.size());
            ys.reserve(pts.size());
            Nm x0 = pts.front().x, x1 = x0, y0 = pts.front().y, y1 = y0;
            for (const Point p : pts) {
                xs.push_back(p.x);
                ys.push_back(p.y);
                x0 = std::min(x0, p.x);
                x1 = std::max(x1, p.x);
                y0 = std::min(y0, p.y);
                y1 = std::max(y1, p.y);
            }
            if (distinct_coord_count(xs, tol) < min_axis || distinct_coord_count(ys, tol) < min_axis) continue;
            const Nm gx0 = x0 - margin, gx1 = x1 + margin, gy0 = y0 - margin, gy1 = y1 + margin;
            const std::size_t c0 = gx0 <= board_.outline.x0 ? 0 : std::min(columns_ - 1, static_cast<std::size_t>((gx0 - board_.outline.x0) / cell_));
            const std::size_t c1 = gx1 <= board_.outline.x0 ? 0 : std::min(columns_ - 1, static_cast<std::size_t>((gx1 - board_.outline.x0) / cell_));
            const std::size_t r0 = gy0 <= board_.outline.y0 ? 0 : std::min(rows_ - 1, static_cast<std::size_t>((gy0 - board_.outline.y0) / cell_));
            const std::size_t r1 = gy1 <= board_.outline.y0 ? 0 : std::min(rows_ - 1, static_cast<std::size_t>((gy1 - board_.outline.y0) / cell_));
            for (std::size_t r = r0; r <= r1; ++r)
                for (std::size_t c = c0; c <= c1; ++c) bga_cell_[r * columns_ + c] = 1;
        }
    }

    std::size_t via_capacity(std::uint32_t cell) const {
        return sites_[cell].size() + vippo_sites_[cell].size();
    }

    void allocate_tables() {
        capacity_.assign(2 * count_, 0);
        split_.assign(2 * count_, 0);
        demand_.assign(2 * count_, 0);
        exits_.assign(2 * count_, 0);
        home_.assign(count_, 0);
        history_.assign(2 * count_, 0);
        sites_.assign(cells_, {});
        vippo_sites_.assign(cells_, {});
        via_demand_.assign(cells_, 0);
        via_history_.assign(cells_, 0);
        load_.assign(2 * count_, 0.0);
        edge_base_w1_.assign(2 * count_, 0.0);
        edge_cost_soft_w1_.assign(2 * count_, 0.0);
        edge_cost_bound_w1_.assign(2 * count_, 0.0);
        drill_cost_w1_.assign(cells_, 0.0);
        wide_edge_cost_.assign(2 * count_, 0.0);
        wide_edge_gen_.assign(2 * count_, 0);
        wide_drill_cost_.assign(cells_, 0.0);
        wide_slot_ready_.assign(layer_of_.size(), 0);
        h_drop_.assign(cells_, 0.0);
        drop_queue_.reserve(cells_);
        states_.assign(count_ + 1, {});
        goal_.assign(count_, 0);
        in_tree_.assign(count_, 0);
        usable_.assign(layer_of_.size(), 0);
        own_edge_.assign(2 * count_, 0);
        own_via_.assign(cells_, 0);
    }

    std::uint32_t node(std::size_t slot, std::size_t row, std::size_t column) const { return static_cast<std::uint32_t>((slot * rows_ + row) * columns_ + column); }
    std::size_t column_of(std::uint32_t at) const { return at % columns_; }
    std::size_t row_of(std::uint32_t at) const { return (at / columns_) % rows_; }
    std::size_t slot_at(std::uint32_t at) const { return at / cells_; }
    std::uint32_t cell_of(std::uint32_t at) const { return static_cast<std::uint32_t>(at % cells_); }

    bool open(std::size_t layer, Point from, Point to) const {
        const Item probe{ItemKind::track, no_net, layer, layer, capsule(from, to, half_), 0, {}, 0};
        return within(probe.shape, board_.outline, board_.rules.edge_clearance) && world_.clear_of(probe);
    }

    std::uint8_t classify_split(std::size_t layer, Point from, Point to) const {
        const std::size_t probes = static_cast<std::size_t>(constants::global_split_probes.value);
        int first = 0;
        bool has_pos = false;
        bool hit_void = false;
        for (std::size_t step = 0; step <= probes; ++step) {
            const Point at{from.x + (to.x - from.x) * static_cast<Nm>(step) / static_cast<Nm>(probes),
                           from.y + (to.y - from.y) * static_cast<Nm>(step) / static_cast<Nm>(probes)};
            const int g = world_.ground_under(layer, at);
            if (g < 0) return 1;
            if (g == 0) {
                hit_void = true;
                continue;
            }
            if (!has_pos) {
                first = g;
                has_pos = true;
            } else if (g != first) {
                return 1;
            }
        }
        return hit_void ? 2 : 0;
    }

    void measure_layer_range(std::size_t slot_row_begin, std::size_t slot_row_end) {
        const std::size_t tracks = tracks_per_cell_;
        const Box& outline = board_.outline;
        for (std::size_t idx = slot_row_begin; idx < slot_row_end; ++idx) {
            const std::size_t slot = idx / rows_;
            const std::size_t row = idx % rows_;
            const std::size_t layer = layer_of_[slot];
            const std::optional<std::size_t> ref = board_.reference_of(layer);
            const bool check_split = ref && (!board_.rules.layers[*ref].regions.empty() || !board_.rules.layers[*ref].voids.empty());
            const Nm top = outline.y0 + static_cast<Nm>(row) * cell_;
            for (std::size_t column = 0; column < columns_; ++column) {
                const std::uint32_t at = node(slot, row, column);
                const Nm left = outline.x0 + static_cast<Nm>(column) * cell_;
                for (std::size_t lane = 0; lane < tracks; ++lane) {
                    const Nm along = pitch_ / 2 + static_cast<Nm>(lane) * pitch_;
                    if (column + 1 < columns_ && open(layer, {left + cell_ / 2, top + along}, {left + cell_ + cell_ / 2, top + along})) ++capacity_[2 * at];
                    if (row + 1 < rows_ && open(layer, {left + along, top + cell_ / 2}, {left + along, top + cell_ + cell_ / 2})) ++capacity_[2 * at + 1];
                }
                if (check_split) {
                    if (column + 1 < columns_) split_[2 * at] = classify_split(layer, {left + cell_ / 2, top + cell_ / 2}, {left + cell_ + cell_ / 2, top + cell_ / 2});
                    if (row + 1 < rows_) split_[2 * at + 1] = classify_split(layer, {left + cell_ / 2, top + cell_ / 2}, {left + cell_ / 2, top + cell_ + cell_ / 2});
                }
            }
        }
    }

    void measure_via_rows(const ViaKind& kind, const NetClass& base, std::size_t row_begin, std::size_t row_end) {
        const Box& outline = board_.outline;
        const Nm step = std::max({kind.pad + base.clearance, kind.drill + board_.rules.hole_spacing,
                                  (kind.drill + kind.pad) / 2 + board_.rules.hole_clearance});
        for (std::size_t row = row_begin; row < row_end; ++row)
            for (std::size_t column = 0; column < columns_; ++column) {
                const Nm left = outline.x0 + static_cast<Nm>(column) * cell_, top = outline.y0 + static_cast<Nm>(row) * cell_;
                for (Nm down = step / 2; down < cell_; down += step)
                    for (Nm across = step / 2; across < cell_; across += step) {
                        const Point at{left + across, top + down};
                        const Item probe{ItemKind::via, no_net, kind.first, kind.last, disc(at, kind.pad / 2), kind.drill, {}, 0};
                        if (within(probe.shape, outline, board_.rules.edge_clearance) && world_.clear_of(probe)) sites_[row * columns_ + column].push_back(at);
                    }
            }
    }

    void measure_vippo_sites(const ViaKind& kind) {
        if (!board_.rules.pad_vias) return;
        const Box& outline = board_.outline;
        const Nm needed = kind.pad / 2 + static_cast<Nm>(constants::vip_edge_inset.value);
        for (const Item& pad : board_.fixed) {
            if (pad.kind != ItemKind::pad || pad.net == no_net || pad.first != pad.last) continue;
            const Box b = pad.shape.bound();
            const Point centre{(b.x0 + b.x1) / 2, (b.y0 + b.y1) / 2};
            if (centre.x < outline.x0 || centre.y < outline.y0) continue;
            if (!contains_disc(pad.shape, centre, needed)) continue;
            const Item probe{ItemKind::via, pad.net, kind.first, kind.last, disc(centre, kind.pad / 2), kind.drill, {}, 0};
            if (!within(probe.shape, outline, board_.rules.edge_clearance) || !world_.clear_of(probe)) continue;
            const std::size_t col = std::min(columns_ - 1, static_cast<std::size_t>((centre.x - outline.x0) / cell_));
            const std::size_t row = std::min(rows_ - 1, static_cast<std::size_t>((centre.y - outline.y0) / cell_));
            vippo_sites_[row * columns_ + col].push_back({centre, pad.net});
        }
    }

    void measure(const ViaKind& kind, const NetClass& base) {
        const std::size_t min_cells = static_cast<std::size_t>(global_measure_parallel_min_cells.value);
        const std::size_t layer_workers = count_ >= min_cells ? active_perf_config().route_workers_for(0) : 1;
        const std::size_t total_layer_rows = layer_of_.size() * rows_;
        const std::size_t layer_chunks = total_layer_rows == 0 ? 0 : std::min(total_layer_rows, std::max<std::size_t>(1, layer_workers));
        int caller_ctx = 0;
        run_parallel_indexed(layer_chunks, layer_workers, caller_ctx, []() { return 0; }, [&](std::size_t chunk, int&) {
            const std::size_t begin = (chunk * total_layer_rows) / layer_chunks;
            const std::size_t end = ((chunk + 1) * total_layer_rows) / layer_chunks;
            measure_layer_range(begin, end);
        });
        const std::size_t via_workers = cells_ >= min_cells ? active_perf_config().route_workers_for(0) : 1;
        const std::size_t via_chunks = rows_ == 0 ? 0 : std::min(rows_, std::max<std::size_t>(1, via_workers));
        run_parallel_indexed(via_chunks, via_workers, caller_ctx, []() { return 0; }, [&](std::size_t chunk, int&) {
            const std::size_t begin = (chunk * rows_) / via_chunks;
            const std::size_t end = ((chunk + 1) * rows_) / via_chunks;
            measure_via_rows(kind, base, begin, end);
        });
        measure_vippo_sites(kind);
        void_edges_.clear();
        for (std::uint32_t edge = 0; edge < 2 * count_; ++edge)
            if (split_[edge] == 2) void_edges_.push_back({edge, layer_of_[slot_at(edge / 2)], edge_mid(edge)});
    }

    const std::vector<std::uint16_t>& over_plane(int net) {
        const auto known = over_.find(net);
        if (known != over_.end()) return known->second;
        const NetClass& entry = board_.rules.classes[board_.nets[static_cast<std::size_t>(net)].net_class];
        const ViaKind& kind = board_.rules.vias[entry.via];
        const Nm margin = kind.pad / 2 + entry.clearance;
        std::vector<std::size_t> plane_layers;
        for (std::size_t layer = kind.first; layer <= kind.last; ++layer)
            if (board_.rules.layers[layer].kind == LayerKind::plane && board_.rules.layers[layer].carries(net))
                plane_layers.push_back(layer);
        std::vector<std::uint16_t> count(cells_, 0);
        if (!plane_layers.empty()) {
            const auto hits_plane = [&](Point at) {
                for (const std::size_t layer : plane_layers)
                    if (board_.rules.layers[layer].holds(net, at, margin, world_.plane(layer))) return true;
                return false;
            };
            for (std::size_t cell = 0; cell < cells_; ++cell) {
                for (const Point& at : sites_[cell])
                    if (hits_plane(at)) {
                        count[cell] = 1;
                        break;
                    }
                if (count[cell] != 0) continue;
                for (const VippoSite& vs : vippo_sites_[cell])
                    if (vs.net == net && hits_plane(vs.at)) {
                        count[cell] = 1;
                        break;
                    }
            }
        }
        return over_.emplace(net, std::move(count)).first->second;
    }

    bool edge_valid(std::uint32_t edge) const {
        const std::uint32_t from = edge / 2;
        return (edge % 2 == 0) ? (column_of(from) + 1 < columns_) : (row_of(from) + 1 < rows_);
    }

    double compute_edge_load(std::uint32_t edge) const {
        const std::uint32_t from = edge / 2, to = from + static_cast<std::uint32_t>(edge % 2 == 0 ? 1 : columns_);
        const double via_proj = std::sqrt(static_cast<double>(via_demand_[cell_of(from)])) +
                                std::sqrt(static_cast<double>(via_demand_[cell_of(to)]));
        return static_cast<double>(demand_[edge] + exits_[edge]) / 2 + via_tracks_ * via_proj / 2;
    }

    Point edge_mid(std::uint32_t edge) const {
        const std::uint32_t from = edge / 2;
        const Nm x = board_.outline.x0 + static_cast<Nm>(column_of(from)) * cell_ + (edge % 2 == 0 ? cell_ : cell_ / 2);
        const Nm y = board_.outline.y0 + static_cast<Nm>(row_of(from)) * cell_ + (edge % 2 == 0 ? cell_ / 2 : cell_);
        return {x, y};
    }

    static bool edge_allowed_in_void(std::uint32_t edge, const std::vector<std::uint32_t>& allowed) {
        return !allowed.empty() && std::binary_search(allowed.begin(), allowed.end(), edge);
    }

    const std::vector<std::uint32_t>& void_allowed_edges(int net) {
        const auto found = void_allowed_edges_by_net_.find(net);
        if (found != void_allowed_edges_by_net_.end()) return found->second;
        std::vector<std::uint32_t> allowed;
        for (const VoidEdge& ve : void_edges_)
            if (world_.gap_holds(ve.layer, ve.mid, net)) allowed.push_back(ve.edge);
        return void_allowed_edges_by_net_.emplace(net, std::move(allowed)).first->second;
    }

    void update_wide_slot_edge(std::uint32_t edge, double l) {
        double w = own_edge_[edge] == stamp_
            ? 1.0
            : (1 + history_[edge]) * (1 + pressure_ * std::max(0.0, (l + wide_slot_add_tracks_) - static_cast<double>(capacity_[edge])));
        if (split_[edge] == 1 || (split_[edge] == 2 && !edge_allowed_in_void(edge, *wide_slot_allowed_)))
            w += wide_slot_split_pen_;
        wide_edge_cost_[edge] = w;
    }

    void update_edge_cost(std::uint32_t edge) {
        const double l = compute_edge_load(edge);
        load_[edge] = l;
        const double base = (1 + history_[edge]) * (1 + pressure_ * std::max(0.0, l + 1.0 - static_cast<double>(capacity_[edge])));
        edge_base_w1_[edge] = base;
        const bool has_split = split_[edge] != 0;
        edge_cost_soft_w1_[edge] = has_split ? base + constants::global_soft_split_penalty.value : base;
        edge_cost_bound_w1_[edge] = has_split ? base + constants::global_split_penalty.value : base;
        wide_edge_gen_[edge] = 0;
        if (wide_slot_ready_[slot_at(edge / 2)]) update_wide_slot_edge(edge, l);
    }

    void update_via_cell_cost(std::uint32_t cell) {
        drill_cost_w1_[cell] = via_cost_ * (1 + via_history_[cell]) *
                               (1 + pressure_ * std::max(0.0, static_cast<double>(via_demand_[cell]) + 1.0 - static_cast<double>(via_capacity(cell))));
        const std::size_t row = cell / columns_;
        const std::size_t column = cell % columns_;
        const std::uint32_t col_stride = static_cast<std::uint32_t>(columns_);
        for (std::size_t slot = 0; slot < layer_of_.size(); ++slot) {
            const std::uint32_t at = static_cast<std::uint32_t>(slot * cells_ + cell);
            if (column + 1 < columns_) update_edge_cost(2 * at);
            if (column > 0) update_edge_cost(2 * (at - 1));
            if (row + 1 < rows_) update_edge_cost(2 * at + 1);
            if (row > 0) update_edge_cost(2 * (at - col_stride) + 1);
        }
    }

    void refresh_all_costs() {
        for (std::uint32_t edge = 0; edge < 2 * count_; ++edge)
            if (edge_valid(edge)) update_edge_cost(edge);
        for (std::uint32_t cell = 0; cell < cells_; ++cell)
            drill_cost_w1_[cell] = via_cost_ * (1 + via_history_[cell]) *
                                   (1 + pressure_ * std::max(0.0, static_cast<double>(via_demand_[cell]) + 1.0 - static_cast<double>(via_capacity(cell))));
        wide_drill_valid_ = false;
    }

    double wide_step(std::uint32_t edge, double add_tracks, bool bound, const std::vector<std::uint32_t>& allowed) {
        if (wide_edge_gen_[edge] == wide_edge_cur_gen_) return wide_edge_cost_[edge];
        double base = 1.0;
        if (own_edge_[edge] != stamp_)
            base = (1 + history_[edge]) * (1 + pressure_ * std::max(0.0, (load_[edge] + add_tracks) - static_cast<double>(capacity_[edge])));
        if (split_[edge] == 1 || (split_[edge] == 2 && !edge_allowed_in_void(edge, allowed)))
            base += bound ? constants::global_split_penalty.value : constants::global_soft_split_penalty.value;
        wide_edge_cost_[edge] = base;
        wide_edge_gen_[edge] = wide_edge_cur_gen_;
        return base;
    }

    void ensure_wide_drill(const Tree& tree) {
        if (wide_drill_valid_) return;
        const double add_vias = static_cast<double>(tree.via_weight);
        for (std::uint32_t cell = 0; cell < cells_; ++cell)
            wide_drill_cost_[cell] = own_via_[cell] == stamp_
                ? via_cost_
                : via_cost_ * (1 + via_history_[cell]) *
                  (1 + pressure_ * std::max(0.0, static_cast<double>(via_demand_[cell]) + add_vias - static_cast<double>(via_capacity(cell))));
        wide_drill_valid_ = true;
    }

    void prepare_wide_slot(const GlobalNet& net, const Tree& tree, std::size_t slot) {
        const double add_tracks = static_cast<double>(tree.weight_half) / 2.0;
        const double split_pen = net.bound ? constants::global_split_penalty.value : constants::global_soft_split_penalty.value;
        const std::vector<std::uint32_t>& allowed = void_allowed_edges(net.net);
        wide_slot_add_tracks_ = add_tracks;
        wide_slot_split_pen_ = split_pen;
        wide_slot_allowed_ = &allowed;
        const std::uint32_t begin = static_cast<std::uint32_t>(2 * slot * cells_);
        const std::uint32_t end = static_cast<std::uint32_t>(2 * (slot + 1) * cells_);
        for (std::uint32_t edge = begin; edge < end; ++edge) {
            double base = own_edge_[edge] == stamp_
                ? 1.0
                : (1 + history_[edge]) * (1 + pressure_ * std::max(0.0, (load_[edge] + add_tracks) - static_cast<double>(capacity_[edge])));
            if (split_[edge] != 0) base += split_pen;
            wide_edge_cost_[edge] = base;
        }
        if (!allowed.empty()) {
            const auto it_begin = std::lower_bound(allowed.begin(), allowed.end(), begin);
            const auto it_end = std::lower_bound(it_begin, allowed.end(), end);
            for (auto it = it_begin; it != it_end; ++it) {
                const std::uint32_t edge = *it;
                wide_edge_cost_[edge] = own_edge_[edge] == stamp_
                    ? 1.0
                    : (1 + history_[edge]) * (1 + pressure_ * std::max(0.0, (load_[edge] + add_tracks) - static_cast<double>(capacity_[edge])));
            }
        }
        wide_slot_ready_[slot] = 1;
    }

    void prepare_search_costs(const GlobalNet& net, const Tree& tree, bool drop, const std::vector<std::uint32_t>& sources,
                              double*& ec_patch, const double*& ec_read, double*& dc_patch, const double*& dc_read) {
        ec_patch = nullptr;
        ec_read = nullptr;
        dc_patch = nullptr;
        edge_undo_.clear();
        drill_undo_.clear();
        const std::vector<std::uint32_t>& allowed = void_allowed_edges(net.net);
        if (tree.weight_half == 2) {
            ec_patch = net.bound ? edge_cost_bound_w1_.data() : edge_cost_soft_w1_.data();
            const double split_pen = net.bound ? constants::global_split_penalty.value : constants::global_soft_split_penalty.value;
            for (const std::uint32_t e : allowed) {
                if (own_edge_[e] == stamp_) continue;
                edge_undo_.emplace_back(e, ec_patch[e]);
                ec_patch[e] = edge_base_w1_[e];
            }
            const auto patch_owned = [&](const std::vector<std::uint32_t>& edges) {
                for (const std::uint32_t e : edges) {
                    double owned = 1.0;
                    if (split_[e] == 1 || (split_[e] == 2 && !edge_allowed_in_void(e, allowed))) owned += split_pen;
                    edge_undo_.emplace_back(e, ec_patch[e]);
                    ec_patch[e] = owned;
                }
            };
            patch_owned(tree.edges);
            patch_owned(tree.exits);
            patch_owned(tree.half_edges);
            patch_owned(tree.half_exits);
            ec_read = ec_patch;
        } else if (drop && !sources.empty()) {
            const std::size_t single_slot = slot_at(sources.front());
            bool same_slot = true;
            for (std::size_t i = 1; i < sources.size(); ++i)
                if (slot_at(sources[i]) != single_slot) {
                    same_slot = false;
                    break;
                }
            if (same_slot) {
                if (!wide_slot_ready_[single_slot]) prepare_wide_slot(net, tree, single_slot);
                ec_read = wide_edge_cost_.data();
            }
        }
        if (tree.via_weight == 1) {
            dc_patch = drill_cost_w1_.data();
            for (const std::uint32_t cell : tree.vias) {
                drill_undo_.emplace_back(cell, dc_patch[cell]);
                dc_patch[cell] = via_cost_;
            }
            dc_read = dc_patch;
        } else {
            ensure_wide_drill(tree);
            dc_read = wide_drill_cost_.data();
        }
    }

    std::uint32_t weight_half_of(const GlobalNet& net) const {
        if (net.width <= 0 && net.clearance <= 0) return 2;
        const Nm width = net.width > 0 ? net.width : 2 * half_;
        const Nm gap = net.clearance > 0 ? net.clearance : pitch_ - 2 * half_;
        const std::int64_t cap = static_cast<std::int64_t>(tracks_per_cell_) * 2;
        const std::int64_t raw = static_cast<std::int64_t>(std::llround(2.0 * static_cast<double>(width + gap) / static_cast<double>(std::max<Nm>(1, pitch_))));
        return static_cast<std::uint32_t>(std::clamp<std::int64_t>(raw, 2, cap));
    }

    bool strained(const Tree& tree) const {
        for (const std::vector<std::uint32_t>* edges : {&tree.edges, &tree.half_edges})
            for (const std::uint32_t edge : *edges)
                if (load_[edge] > static_cast<double>(capacity_[edge])) return true;
        for (const std::uint32_t cell : tree.vias)
            if (via_demand_[cell] > via_capacity(cell)) return true;
        return false;
    }

    void lift(Tree& tree) {
        const std::uint32_t full = tree.weight_half;
        const std::uint32_t half_w = (tree.weight_half + 1) / 2;
        for (const std::uint32_t edge : tree.edges) {
            demand_[edge] -= full;
            update_edge_cost(edge);
        }
        for (const std::uint32_t edge : tree.exits) {
            exits_[edge] -= full;
            update_edge_cost(edge);
        }
        for (const std::uint32_t edge : tree.half_edges) {
            demand_[edge] -= half_w;
            update_edge_cost(edge);
        }
        for (const std::uint32_t edge : tree.half_exits) {
            exits_[edge] -= half_w;
            update_edge_cost(edge);
        }
        for (std::size_t vi = 0; vi < tree.vias.size(); ++vi) {
            const std::uint32_t cell = tree.vias[vi];
            const std::uint32_t w = vi < tree.via_weights.size() ? tree.via_weights[vi] : tree.via_weight;
            via_demand_[cell] -= w;
            update_via_cell_cost(cell);
        }
        wide_drill_valid_ = false;
        tree = {};
    }

    void take_edge(Tree& tree, std::uint32_t edge, bool whole) {
        if (own_edge_[edge] == stamp_) return;
        own_edge_[edge] = stamp_;
        const std::uint32_t from = edge / 2, to = from + static_cast<std::uint32_t>(edge % 2 == 0 ? 1 : columns_);
        const bool exit = home_[from] == stamp_ || home_[to] == stamp_;
        const std::uint32_t amount = whole ? tree.weight_half : (tree.weight_half + 1) / 2;
        (exit ? exits_ : demand_)[edge] += amount;
        (exit ? (whole ? tree.exits : tree.half_exits) : (whole ? tree.edges : tree.half_edges)).push_back(edge);
        update_edge_cost(edge);
    }

    std::array<std::uint32_t, 4> corner(std::uint32_t from, std::uint32_t to) const {
        const std::uint32_t slot = static_cast<std::uint32_t>(slot_at(from)), row_from = static_cast<std::uint32_t>(row_of(from)), row_to = static_cast<std::uint32_t>(row_of(to));
        const std::uint32_t column_from = static_cast<std::uint32_t>(column_of(from)), column_to = static_cast<std::uint32_t>(column_of(to));
        const std::uint32_t left = std::min(column_from, column_to), top = std::min(row_from, row_to);
        const std::uint32_t upper = node(slot, top, left), lower = node(slot, top + 1, left);
        return {2 * upper, 2 * lower, 2 * upper + 1, 2 * (upper + 1) + 1};
    }

    void add_tree_node(Tree& tree, std::uint32_t at) {
        if (in_tree_[at] == stamp_) return;
        in_tree_[at] = stamp_;
        tree.nodes.push_back(at);
    }

    void build_h_drop(const std::vector<std::uint16_t>& over, const double* dc_base) {
        const double inf = std::numeric_limits<double>::infinity();
        const double diag = std::sqrt(2.0);
        h_drop_.assign(cells_, inf);
        for (std::uint32_t c = 0; c < cells_; ++c)
            if (over[c] > 0) h_drop_[c] = own_via_[c] == stamp_ ? via_cost_ : dc_base[c];
        for (std::size_t r = 0; r < rows_; ++r)
            for (std::size_t c = 0; c < columns_; ++c) {
                const std::size_t idx = r * columns_ + c;
                double best = h_drop_[idx];
                if (c > 0) best = std::min(best, h_drop_[idx - 1] + 1.0);
                if (r > 0) {
                    best = std::min(best, h_drop_[idx - columns_] + 1.0);
                    if (c > 0) best = std::min(best, h_drop_[idx - columns_ - 1] + diag);
                    if (c + 1 < columns_) best = std::min(best, h_drop_[idx - columns_ + 1] + diag);
                }
                h_drop_[idx] = best;
            }
        for (std::size_t r = rows_; r-- > 0;)
            for (std::size_t c = columns_; c-- > 0;) {
                const std::size_t idx = r * columns_ + c;
                double best = h_drop_[idx];
                if (c + 1 < columns_) best = std::min(best, h_drop_[idx + 1] + 1.0);
                if (r + 1 < rows_) {
                    best = std::min(best, h_drop_[idx + columns_] + 1.0);
                    if (c + 1 < columns_) best = std::min(best, h_drop_[idx + columns_ + 1] + diag);
                    if (c > 0) best = std::min(best, h_drop_[idx + columns_ - 1] + diag);
                }
                h_drop_[idx] = best;
            }
        h_drop_valid_ = true;
    }

    void relax_h_drop_from(std::uint32_t start) {
        if (!h_drop_valid_ || !(via_cost_ < h_drop_[start])) return;
        const double diag = std::sqrt(2.0);
        const std::uint32_t stride = static_cast<std::uint32_t>(columns_);
        h_drop_[start] = via_cost_;
        drop_queue_.clear();
        drop_queue_.push_back(start);
        for (std::size_t head = 0; head < drop_queue_.size(); ++head) {
            const std::uint32_t u = drop_queue_[head];
            const double base = h_drop_[u];
            const std::size_t r = u / columns_, c = u - r * columns_;
            const auto try_relax = [&](std::uint32_t v, double cand) {
                if (cand < h_drop_[v]) {
                    h_drop_[v] = cand;
                    drop_queue_.push_back(v);
                }
            };
            if (c + 1 < columns_) try_relax(u + 1, base + 1.0);
            if (c > 0) try_relax(u - 1, base + 1.0);
            if (r + 1 < rows_) try_relax(u + stride, base + 1.0);
            if (r > 0) try_relax(u - stride, base + 1.0);
            if (r > 0 && c > 0) try_relax(u - stride - 1, base + diag);
            if (r > 0 && c + 1 < columns_) try_relax(u - stride + 1, base + diag);
            if (r + 1 < rows_ && c > 0) try_relax(u + stride - 1, base + diag);
            if (r + 1 < rows_ && c + 1 < columns_) try_relax(u + stride + 1, base + diag);
        }
    }

    void take_via(Tree& tree, std::uint32_t cell) {
        if (own_via_[cell] == stamp_) return;
        own_via_[cell] = stamp_;
        via_demand_[cell] += tree.via_weight;
        tree.vias.push_back(cell);
        tree.via_weights.push_back(tree.via_weight);
        update_via_cell_cost(cell);
        if (wide_drill_valid_) wide_drill_cost_[cell] = via_cost_;
        if (drop_over_ != nullptr && (*drop_over_)[cell] > 0) {
            min_over_dc_ = std::min(min_over_dc_, via_cost_);
            relax_h_drop_from(cell);
        }
    }

    std::vector<std::uint32_t> nodes_of(const GlobalNet& net, const GlobalPin& pin) const {
        std::vector<std::uint32_t> out;
        if (pin.at.x < board_.outline.x0 || pin.at.y < board_.outline.y0) return out;
        const std::size_t column = std::min(columns_ - 1, static_cast<std::size_t>((pin.at.x - board_.outline.x0) / cell_));
        const std::size_t row = std::min(rows_ - 1, static_cast<std::size_t>((pin.at.y - board_.outline.y0) / cell_));
        for (std::size_t layer = pin.first; layer <= pin.last && layer < slot_of_.size(); ++layer)
            if (slot_of_[layer] >= 0 && board_.routable(net.net, layer)) out.push_back(node(static_cast<std::size_t>(slot_of_[layer]), row, column));
        return out;
    }

    GoalTarget build_goal_target(const std::vector<std::uint32_t>& goals, bool drop) const {
        GoalTarget target;
        target.drop = drop;
        target.has_goals = !goals.empty();
        target.columns = columns_;
        target.h_drop = (drop && h_drop_valid_) ? h_drop_.data() : nullptr;
        if (drop || goals.empty()) return target;
        target.goal_col = column_of(goals.front());
        target.goal_row = row_of(goals.front());
        target.single_xy = true;
        for (std::size_t i = 1; i < goals.size(); ++i)
            if (column_of(goals[i]) != target.goal_col || row_of(goals[i]) != target.goal_row) {
                target.single_xy = false;
                break;
            }
        if (!target.single_xy) {
            target.multi_xy.reserve(goals.size());
            for (const std::uint32_t g : goals) target.multi_xy.emplace_back(column_of(g), row_of(g));
            std::sort(target.multi_xy.begin(), target.multi_xy.end());
            target.multi_xy.erase(std::unique(target.multi_xy.begin(), target.multi_xy.end()), target.multi_xy.end());
        }
        return target;
    }

    void relax_node(std::uint32_t at, std::uint32_t from, double cost, double h,
                    std::uint32_t seen_mark, std::uint32_t closed_mark, std::uint32_t& serial) {
        NodeState& st = states_[at];
        if (st.stamp >= seen_mark && st.cost <= cost) return;
        if (st.stamp != closed_mark) st.stamp = seen_mark;
        st.cost = cost;
        st.parent = from;
        planner_heap_push(open_heap_, {cost + h, serial++, at});
    }

    void relax_grid(std::uint32_t at, std::uint32_t from, double cost, const GoalTarget& target,
                    std::size_t col, std::size_t row, double diag_diff,
                    std::uint32_t seen_mark, std::uint32_t& serial) {
        NodeState& st = states_[at];
        if (st.stamp >= seen_mark && st.cost <= cost) return;
        st.stamp = seen_mark;
        st.cost = cost;
        st.parent = from;
        planner_heap_push(open_heap_, {cost + target.ahead(col, row, diag_diff), serial++, at});
    }

    void expand_vias(std::uint32_t at, std::size_t slot, std::uint32_t cell, std::size_t col, std::size_t row,
                     double via_total, const GoalTarget& target, double diag_diff,
                     std::uint32_t seen_mark, std::uint32_t closed_mark, std::uint32_t& serial,
                     std::size_t slot_bias) {
        bool has_h = false;
        double h_here = 0.0;
        const std::size_t n_slots = layer_of_.size();
        for (std::size_t off = 0; off < n_slots; ++off) {
            const std::size_t target_slot = (slot_bias + off) % n_slots;
            if (target_slot == slot || !usable_[target_slot]) continue;
            const std::uint32_t nbr = static_cast<std::uint32_t>(target_slot * cells_ + cell);
            NodeState& st = states_[nbr];
            if (st.stamp == closed_mark || (st.stamp >= seen_mark && st.cost <= via_total)) continue;
            if (!has_h) {
                h_here = target.ahead(col, row, diag_diff);
                has_h = true;
            }
            st.stamp = seen_mark;
            st.cost = via_total;
            st.parent = at;
            planner_heap_push(open_heap_, {via_total + h_here, serial++, nbr});
        }
    }

    template <typename EdgeCostFn>
    void expand_node(std::uint32_t at, double base_cost, const GoalTarget& target, const std::vector<std::uint16_t>* over,
                     const double* dc, EdgeCostFn&& edge_cost, std::uint32_t seen_mark, std::uint32_t closed_mark,
                     std::uint32_t& serial, double diag_diff, double diag_scale, std::size_t slot_bias) {
        const std::uint32_t sink = static_cast<std::uint32_t>(count_);
        const std::size_t slot = at / cells_;
        const std::uint32_t cell = static_cast<std::uint32_t>(at - slot * cells_);
        const std::size_t row = cell / columns_, column = cell - row * columns_;
        const double dcost = dc[cell];
        if (target.drop && (*over)[cell] > 0) relax_node(sink, at, base_cost + dcost, 0.0, seen_mark, closed_mark, serial);
        const std::uint32_t col_stride = static_cast<std::uint32_t>(columns_);
        const bool has_r = column + 1 < columns_, has_l = column > 0, has_d = row + 1 < rows_, has_u = row > 0;
        const bool open_r = has_r && states_[at + 1].stamp != closed_mark;
        const bool open_l = has_l && states_[at - 1].stamp != closed_mark;
        const bool open_d = has_d && states_[at + col_stride].stamp != closed_mark;
        const bool open_u = has_u && states_[at - col_stride].stamp != closed_mark;
        const bool open_ul = has_u && has_l && states_[at - col_stride - 1].stamp != closed_mark;
        const bool open_ur = has_u && has_r && states_[at - col_stride + 1].stamp != closed_mark;
        const bool open_dl = has_d && has_l && states_[at + col_stride - 1].stamp != closed_mark;
        const bool open_dr = has_d && has_r && states_[at + col_stride + 1].stamp != closed_mark;
        const AxisBias axis = slot_axis_[slot];
        const bool bga_iso = axis != AxisBias::outer && bga_cell_[cell_of(at)] != 0;
        const double h_mult = axis == AxisBias::outer ? global_outer_transit_ratio.value
                                                      : ((!bga_iso && axis == AxisBias::vertical) ? global_hv_wrong_way_ratio.value : 1.0);
        const double v_mult = axis == AxisBias::outer ? global_outer_transit_ratio.value
                                                      : ((!bga_iso && axis == AxisBias::horizontal) ? global_hv_wrong_way_ratio.value : 1.0);
        const double cost_r = (open_r || open_ur || open_dr) ? edge_cost(2 * at) * h_mult : 0.0;
        const double cost_l = (open_l || open_ul || open_dl) ? edge_cost(2 * (at - 1)) * h_mult : 0.0;
        const double cost_d = (open_d || open_dl || open_dr) ? edge_cost(2 * at + 1) * v_mult : 0.0;
        const double cost_u = (open_u || open_ul || open_ur) ? edge_cost(2 * (at - col_stride) + 1) * v_mult : 0.0;
        if (open_r) relax_grid(at + 1, at, base_cost + cost_r, target, column + 1, row, diag_diff, seen_mark, serial);
        if (open_l) relax_grid(at - 1, at, base_cost + cost_l, target, column - 1, row, diag_diff, seen_mark, serial);
        if (open_d) relax_grid(at + col_stride, at, base_cost + cost_d, target, column, row + 1, diag_diff, seen_mark, serial);
        if (open_u) relax_grid(at - col_stride, at, base_cost + cost_u, target, column, row - 1, diag_diff, seen_mark, serial);
        if (open_ul) {
            const std::uint32_t upper = at - col_stride - 1;
            const double diag = diag_scale * (edge_cost(2 * upper) * h_mult + cost_l + edge_cost(2 * upper + 1) * v_mult + cost_u);
            relax_grid(upper, at, base_cost + diag, target, column - 1, row - 1, diag_diff, seen_mark, serial);
        }
        if (open_ur) {
            const std::uint32_t upper = at - col_stride;
            const double diag = diag_scale * (edge_cost(2 * upper) * h_mult + cost_r + cost_u + edge_cost(2 * (upper + 1) + 1) * v_mult);
            relax_grid(upper + 1, at, base_cost + diag, target, column + 1, row - 1, diag_diff, seen_mark, serial);
        }
        if (open_dl) {
            const std::uint32_t upper = at - 1, lower = at + col_stride - 1;
            const double diag = diag_scale * (cost_l + edge_cost(2 * lower) * h_mult + edge_cost(2 * upper + 1) * v_mult + cost_d);
            relax_grid(lower, at, base_cost + diag, target, column - 1, row + 1, diag_diff, seen_mark, serial);
        }
        if (open_dr) {
            const std::uint32_t lower = at + col_stride;
            const double diag = diag_scale * (cost_r + edge_cost(2 * lower) * h_mult + cost_d + edge_cost(2 * (at + 1) + 1) * v_mult);
            relax_grid(lower + 1, at, base_cost + diag, target, column + 1, row + 1, diag_diff, seen_mark, serial);
        }
        if (!target.drop)
            expand_vias(at, slot, cell, column, row, base_cost + dcost, target, diag_diff, seen_mark, closed_mark, serial, slot_bias);
    }

    template <typename EdgeCostFn>
    std::optional<std::uint32_t> run_astar(const std::vector<std::uint32_t>& sources, const GoalTarget& target,
                                           const std::vector<std::uint16_t>* over, const double* dc, EdgeCostFn&& edge_cost,
                                           std::uint32_t seen_mark, std::uint32_t closed_mark, std::size_t slot_bias) {
        const std::uint32_t sink = static_cast<std::uint32_t>(count_);
        const double diag_diff = std::sqrt(2.0) - 1.0;
        const double diag_scale = std::sqrt(2.0) / static_cast<double>(slanted_edge_count.value);
        open_heap_.clear();
        std::uint32_t serial = 0;
        for (const std::uint32_t source : sources)
            relax_node(source, source, 0.0, target.ahead(column_of(source), row_of(source), diag_diff), seen_mark, closed_mark, serial);
        while (!open_heap_.empty()) {
            const Open next = planner_heap_pop(open_heap_);
            const std::uint32_t at = next.node;
            if (states_[at].stamp == closed_mark) continue;
            states_[at].stamp = closed_mark;
            if (at == sink || (!target.drop && goal_[at] == mark_)) return at;
            expand_node(at, states_[at].cost, target, over, dc, edge_cost, seen_mark, closed_mark, serial, diag_diff, diag_scale, slot_bias);
        }
        return std::nullopt;
    }

    void commit_path(Tree& tree, std::uint32_t end, std::uint32_t sink) {
        std::uint32_t at = end;
        if (end == sink) {
            at = states_[sink].parent;
            take_via(tree, cell_of(at));
        }
        while (true) {
            add_tree_node(tree, at);
            const std::uint32_t from = states_[at].parent;
            if (from == at) break;
            if (slot_at(from) != slot_at(at)) take_via(tree, cell_of(at));
            else if (column_of(from) != column_of(at) && row_of(from) != row_of(at)) {
                for (const std::uint32_t edge : corner(from, at)) take_edge(tree, edge, false);
            } else {
                const std::uint32_t low = std::min(from, at);
                take_edge(tree, 2 * low + (std::max(from, at) - low == 1 ? 0 : 1), true);
            }
            at = from;
        }
    }

    bool search(const GlobalNet& net, Tree& tree, const std::vector<std::uint32_t>& sources, const std::vector<std::uint32_t>& goals, bool drop) {
        if (mark_ >= std::numeric_limits<std::uint32_t>::max() / 2) {
            for (NodeState& st : states_) st.stamp = 0;
            std::fill(goal_.begin(), goal_.end(), 0);
            mark_ = 1;
        } else {
            ++mark_;
        }
        const std::uint32_t seen_mark = 2 * mark_;
        const std::uint32_t closed_mark = seen_mark + 1;
        const std::vector<std::uint16_t>* over = drop ? (drop_over_ != nullptr ? drop_over_ : &over_plane(net.net)) : nullptr;
        for (const std::uint32_t goal : goals) goal_[goal] = mark_;
        const GoalTarget target = build_goal_target(goals, drop);
        if (!drop)
            for (std::size_t slot = 0; slot < layer_of_.size(); ++slot) usable_[slot] = board_.routable(net.net, layer_of_[slot]) ? 1 : 0;
        std::optional<std::uint32_t> found;
        {
            double* ec_patch = nullptr;
            const double* ec_read = nullptr;
            double* dc_patch = nullptr;
            const double* dc_read = nullptr;
            prepare_search_costs(net, tree, drop, sources, ec_patch, ec_read, dc_patch, dc_read);
            CostPatchGuard guard(ec_patch, edge_undo_, dc_patch, drill_undo_);
            const std::size_t slot_bias = layer_of_.empty() ? 0 : static_cast<std::size_t>(net.net) % layer_of_.size();
            if (ec_read != nullptr) {
                const double* ec = ec_read;
                found = run_astar(sources, target, over, dc_read, [ec](std::uint32_t edge) { return ec[edge]; }, seen_mark, closed_mark, slot_bias);
            } else {
                const double add_tracks = static_cast<double>(tree.weight_half) / 2.0;
                const std::vector<std::uint32_t>& allowed = void_allowed_edges(net.net);
                found = run_astar(sources, target, over, dc_read,
                                  [&](std::uint32_t edge) { return wide_step(edge, add_tracks, net.bound, allowed); },
                                  seen_mark, closed_mark, slot_bias);
            }
        }
        if (!found) return false;
        commit_path(tree, *found, static_cast<std::uint32_t>(count_));
        return true;
    }

    void lay_plane(const GlobalNet& net, Tree& tree) {
        const std::vector<std::uint16_t>& over = over_plane(net.net);
        if (tree.via_weight > 1) ensure_wide_drill(tree);
        const double* dc_base = tree.via_weight == 1 ? drill_cost_w1_.data() : wide_drill_cost_.data();
        bool any_over = false;
        double min_over = std::numeric_limits<double>::infinity();
        for (std::uint32_t c = 0; c < cells_; ++c)
            if (over[c] > 0) {
                any_over = true;
                min_over = std::min(min_over, dc_base[c]);
            }
        drop_over_ = &over;
        min_over_dc_ = min_over;
        h_drop_valid_ = false;
        if (tree.weight_half > 2) {
            wide_slot_add_tracks_ = static_cast<double>(tree.weight_half) / 2.0;
            wide_slot_split_pen_ = net.bound ? constants::global_split_penalty.value : constants::global_soft_split_penalty.value;
            wide_slot_allowed_ = &void_allowed_edges(net.net);
        }
        std::vector<std::size_t> plane_layers;
        for (std::size_t layer = 0; layer < board_.rules.layers.size(); ++layer)
            if (board_.rules.layers[layer].kind == LayerKind::plane && board_.rules.layers[layer].carries(net.net))
                plane_layers.push_back(layer);
        const auto spans_plane = [&](const GlobalPin& pin) {
            for (const std::size_t pl : plane_layers)
                if (pin.first <= pl && pl <= pin.last) return true;
            return false;
        };
        const auto refresh_pin_via_cost = [&](std::uint32_t pin_w) -> const double* {
            if (pin_w != tree.via_weight) {
                tree.via_weight = pin_w;
                wide_drill_valid_ = false;
                h_drop_valid_ = false;
            }
            if (tree.via_weight > 1) ensure_wide_drill(tree);
            const double* dc = tree.via_weight == 1 ? drill_cost_w1_.data() : wide_drill_cost_.data();
            double cur_min = std::numeric_limits<double>::infinity();
            for (std::uint32_t c = 0; c < cells_; ++c)
                if (over[c] > 0) cur_min = std::min(cur_min, dc[c]);
            min_over_dc_ = cur_min;
            return dc;
        };
        for (const GlobalPin& pin : net.pins) {
            if (spans_plane(pin)) continue;
            const std::uint32_t pin_w = static_cast<std::uint32_t>(std::max<std::size_t>(1, pin.via_count));
            if (pin_w != tree.via_weight) dc_base = refresh_pin_via_cost(pin_w);
            const std::vector<std::uint32_t> from = nodes_of(net, pin);
            if (from.empty() || !any_over) {
                ++tree.missed;
                continue;
            }
            if (from.size() == 1) {
                const std::uint32_t sc = cell_of(from[0]);
                const double sc_dc = own_via_[sc] == stamp_ ? via_cost_ : dc_base[sc];
                if (over[sc] > 0 && sc_dc <= min_over_dc_ + 1.0) {
                    take_via(tree, sc);
                    add_tree_node(tree, from[0]);
                    continue;
                }
            }
            if (!h_drop_valid_) build_h_drop(over, dc_base);
            if (!search(net, tree, from, {}, true)) ++tree.missed;
        }
        drop_over_ = nullptr;
        h_drop_valid_ = false;
        std::fill(wide_slot_ready_.begin(), wide_slot_ready_.end(), 0);
    }

    void lay(const GlobalNet& net, Tree& tree) {
        ++stamp_;
        if (++wide_edge_cur_gen_ == 0) {
            std::fill(wide_edge_gen_.begin(), wide_edge_gen_.end(), 0);
            wide_edge_cur_gen_ = 1;
        }
        wide_drill_valid_ = false;
        tree.weight_half = weight_half_of(net);
        tree.via_weight = static_cast<std::uint32_t>(std::max<std::size_t>(1, net.via_count));
        for (const GlobalPin& pin : net.pins)
            for (const std::uint32_t at : nodes_of(net, pin)) home_[at] = stamp_;
        if (net.plane) {
            lay_plane(net, tree);
            return;
        }
        if (net.pins.empty()) return;
        std::vector<char> joined(net.pins.size(), 0);
        std::vector<double> min_dist(net.pins.size(), 0.0);
        joined.front() = 1;
        const Point first_at = net.pins.front().at;
        for (std::size_t index = 1; index < net.pins.size(); ++index) min_dist[index] = length_of(first_at, net.pins[index].at);
        for (const std::uint32_t at : nodes_of(net, net.pins.front())) add_tree_node(tree, at);
        for (std::size_t link = 1; link < net.pins.size(); ++link) {
            std::size_t pick = net.pins.size();
            double nearest = 0.0;
            for (std::size_t index = 1; index < net.pins.size(); ++index) {
                if (joined[index]) continue;
                if (pick == net.pins.size() || min_dist[index] < nearest) {
                    pick = index;
                    nearest = min_dist[index];
                }
            }
            joined[pick] = 1;
            const Point added_at = net.pins[pick].at;
            for (std::size_t index = 1; index < net.pins.size(); ++index) {
                if (joined[index]) continue;
                const double away = length_of(added_at, net.pins[index].at);
                if (away < min_dist[index]) min_dist[index] = away;
            }
            const std::vector<std::uint32_t> goals = nodes_of(net, net.pins[pick]);
            if (goals.empty() || tree.nodes.empty() || !search(net, tree, tree.nodes, goals, false)) {
                ++tree.missed;
                for (const std::uint32_t at : goals) add_tree_node(tree, at);
                continue;
            }
            for (const std::uint32_t at : goals) add_tree_node(tree, at);
        }
    }

    double remember() {
        double total = 0;
        for (std::uint32_t edge = 0; edge < 2 * count_; ++edge) {
            if (demand_[edge] == 0) continue;
            const double over = load_[edge] - static_cast<double>(capacity_[edge]);
            if (over <= 0) continue;
            total += over;
            history_[edge] += constants::global_memory.value * over;
        }
        for (std::uint32_t cell = 0; cell < cells_; ++cell) {
            const std::size_t cap = via_capacity(cell);
            if (via_demand_[cell] <= cap) continue;
            const double over = static_cast<double>(via_demand_[cell]) - static_cast<double>(cap);
            total += over;
            via_history_[cell] += constants::global_memory.value * over;
        }
        return total;
    }

    std::string text(GlobalReport& report, double length) const {
        std::ostringstream out;
        out << std::fixed << std::setprecision(1);
        out << "GLOBAL PLAN: " << report.nets << " nets (" << report.links << " connections) planned on a grid of " << columns_ << " x " << rows_ << " cells of " << layout::to_mm(cell_) << " mm over "
            << layer_of_.size() << " signal layers, each cell side measured for the tracks it still carries and each cell for the vias it still takes; " << report.rounds
            << " rounds of negotiation, round " << report.kept << " kept\n";
        out << "  overuse after each round, in track widths and via sites (a pin's way out of its own cell is not counted against the cell):";
        for (const double over : report.overuse) out << " " << over;
        out << "\n  planned " << length * layout::to_mm(cell_) << " mm of track and " << report.vias << " vias";
        if (unplanned_ > 0) out << "; " << unplanned_ << " connections found no way on the grid and are left to the detailed search";
        out << "\n";
        if (report.overuse.empty() || report.overuse[report.kept - 1] <= 0) {
            out << "  no cell side and no via site is asked for more than it carries\n";
            return out.str();
        }
        std::vector<std::pair<double, std::uint32_t>> crowded;
        for (std::uint32_t at = 0; at < count_; ++at) {
            double over = 0;
            for (const std::uint32_t edge : {2 * at, 2 * at + 1})
                if (demand_[edge] > 0) over += std::max(0.0, compute_edge_load(edge) - static_cast<double>(capacity_[edge]));
            if (slot_at(at) == 0 && via_demand_[cell_of(at)] > via_capacity(cell_of(at))) over += static_cast<double>(via_demand_[cell_of(at)]) - static_cast<double>(via_capacity(cell_of(at)));
            if (over > 0) crowded.emplace_back(over, at);
        }
        std::sort(crowded.begin(), crowded.end(), [](const auto& a, const auto& b) { return a.first != b.first ? a.first > b.first : a.second < b.second; });
        out << "  STILL OVERUSED in " << crowded.size() << " cells; the most crowded:";
        for (std::size_t index = 0; index < crowded.size() && index < static_cast<std::size_t>(constants::crowded_listed.value); ++index) {
            const std::uint32_t at = crowded[index].second;
            std::ostringstream cell;
            cell << std::fixed << std::setprecision(1) << board_.rules.layers[layer_of_[slot_at(at)]].name << " at " << layout::to_mm(board_.outline.x0 + static_cast<Nm>(column_of(at)) * cell_ + cell_ / 2) << ", "
                 << layout::to_mm(board_.outline.y0 + static_cast<Nm>(row_of(at)) * cell_ + cell_ / 2) << " (" << crowded[index].first << " over)";
            report.crowded.push_back(cell.str());
            out << (index == 0 ? " " : ", ") << cell.str();
        }
        out << "\n";
        return out.str();
    }

    const World& world_;
    const Board& board_;
    Nm pitch_ = 0, half_ = 0, cell_ = 0;
    std::size_t tracks_per_cell_ = 0, columns_ = 0, rows_ = 0, cells_ = 0, count_ = 0, unplanned_ = 0;
    std::vector<std::int32_t> slot_of_;
    std::vector<std::size_t> layer_of_;
    std::vector<AxisBias> slot_axis_;
    std::vector<char> bga_cell_;
    double via_tracks_ = 0, via_cost_ = 0, pressure_ = 0;
    std::vector<std::uint16_t> capacity_;
    std::vector<std::uint8_t> split_;
    std::vector<std::uint32_t> demand_, exits_, via_demand_;
    std::vector<double> history_, via_history_;
    std::vector<double> load_, edge_base_w1_, edge_cost_soft_w1_, edge_cost_bound_w1_, drill_cost_w1_;
    std::vector<double> wide_edge_cost_, wide_drill_cost_, h_drop_;
    std::vector<std::uint32_t> wide_edge_gen_, drop_queue_;
    std::vector<VoidEdge> void_edges_;
    std::unordered_map<int, std::vector<std::uint32_t>> void_allowed_edges_by_net_;
    std::vector<std::pair<std::uint32_t, double>> edge_undo_, drill_undo_;
    std::vector<std::vector<Point>> sites_;
    std::vector<std::vector<VippoSite>> vippo_sites_;
    std::unordered_map<int, std::vector<std::uint16_t>> over_;
    std::vector<Open> open_heap_;
    std::vector<NodeState> states_;
    std::vector<std::uint32_t> goal_, in_tree_, own_edge_, own_via_, home_;
    std::vector<char> usable_, wide_slot_ready_;
    std::uint32_t mark_ = 0, stamp_ = 0, wide_edge_cur_gen_ = 0;
    bool wide_drill_valid_ = false, h_drop_valid_ = false;
    const std::vector<std::uint16_t>* drop_over_ = nullptr;
    const std::vector<std::uint32_t>* wide_slot_allowed_ = nullptr;
    double min_over_dc_ = 0.0, wide_slot_add_tracks_ = 0.0, wide_slot_split_pen_ = 0.0;
};

}

GlobalPlan plan_global(const World& world, const std::vector<GlobalNet>& nets, Nm via_length) { return Planner(world, via_length).run(nets); }

}
