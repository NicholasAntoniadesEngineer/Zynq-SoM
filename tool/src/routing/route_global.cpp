#include "schgen/route_global.hpp"

#include "schgen/layout_geometry.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <iomanip>
#include <limits>
#include <sstream>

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
[[maybe_unused]] constexpr std::array route_global_local_registry{slanted_edge_count};

struct Tree {
    std::vector<std::uint32_t> nodes, edges, exits, half_edges, half_exits, vias;
    std::size_t missed = 0;
    std::uint32_t weight_half = 2, via_weight = 1;
};

struct Open {
    double estimate = 0;
    std::uint32_t serial = 0, node = 0;
    bool operator>(const Open& other) const { return estimate != other.estimate ? estimate > other.estimate : serial > other.serial; }
};

class Planner {
public:
    Planner(const World& world, Nm via_length) : world_(world), board_(world.board()) {
        const NetClass& base = board_.rules.classes.front();
        const ViaKind& kind = board_.rules.vias[base.via];
        pitch_ = base.track + base.clearance;
        half_ = base.track / 2;
        cell_ = static_cast<Nm>(constants::global_tracks.value) * pitch_;
        columns_ = std::max<std::size_t>(1, static_cast<std::size_t>((board_.outline.x1 - board_.outline.x0 + cell_ - 1) / cell_));
        rows_ = std::max<std::size_t>(1, static_cast<std::size_t>((board_.outline.y1 - board_.outline.y0 + cell_ - 1) / cell_));
        slot_of_.assign(board_.rules.layers.size(), -1);
        for (std::size_t layer = 0; layer < board_.rules.layers.size(); ++layer)
            if (board_.rules.layers[layer].kind == LayerKind::signal) {
                slot_of_[layer] = static_cast<std::int32_t>(layer_of_.size());
                layer_of_.push_back(layer);
            }
        cells_ = columns_ * rows_;
        count_ = cells_ * layer_of_.size();
        via_tracks_ = static_cast<double>(kind.pad + base.clearance) / static_cast<double>(pitch_);
        via_cost_ = static_cast<double>(via_length) / static_cast<double>(cell_);
        capacity_.assign(2 * count_, 0);
        split_.assign(2 * count_, 0);
        demand_.assign(2 * count_, 0);
        exits_.assign(2 * count_, 0);
        home_.assign(count_, 0);
        history_.assign(2 * count_, 0);
        sites_.assign(cells_, {});
        via_demand_.assign(cells_, 0);
        via_history_.assign(cells_, 0);
        cost_.assign(count_ + 1, 0);
        parent_.assign(count_ + 1, 0);
        seen_.assign(count_ + 1, 0);
        closed_.assign(count_ + 1, 0);
        goal_.assign(count_, 0);
        in_tree_.assign(count_, 0);
        usable_.assign(layer_of_.size(), 0);
        own_edge_.assign(2 * count_, 0);
        own_via_.assign(cells_, 0);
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
            for (const std::uint32_t cell : tree.vias) via_demand_[cell] += tree.via_weight;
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
    std::uint32_t node(std::size_t slot, std::size_t row, std::size_t column) const { return static_cast<std::uint32_t>((slot * rows_ + row) * columns_ + column); }
    std::size_t column_of(std::uint32_t at) const { return at % columns_; }
    std::size_t row_of(std::uint32_t at) const { return (at / columns_) % rows_; }
    std::size_t slot_at(std::uint32_t at) const { return at / cells_; }
    std::uint32_t cell_of(std::uint32_t at) const { return static_cast<std::uint32_t>(at % cells_); }

    bool open(std::size_t layer, Point from, Point to) const {
        const Item probe{ItemKind::track, no_net, layer, layer, capsule(from, to, half_), 0, {}, 0};
        return within(probe.shape, board_.outline, board_.rules.edge_clearance) && world_.conflicts(probe).empty();
    }

    void measure(const ViaKind& kind, const NetClass& base) {
        const std::size_t tracks = static_cast<std::size_t>(constants::global_tracks.value);
        const Box& outline = board_.outline;
        for (std::size_t slot = 0; slot < layer_of_.size(); ++slot) {
            const std::size_t layer = layer_of_[slot];
            const std::optional<std::size_t> ref = board_.reference_of(layer);
            const bool check_split = ref && (!board_.rules.layers[*ref].regions.empty() || !board_.rules.layers[*ref].voids.empty());
            const std::size_t probes = static_cast<std::size_t>(constants::global_split_probes.value);
            const auto classify = [&](Point from, Point to) -> std::uint8_t {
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
            };
            for (std::size_t row = 0; row < rows_; ++row)
                for (std::size_t column = 0; column < columns_; ++column) {
                    const std::uint32_t at = node(slot, row, column);
                    const Nm left = outline.x0 + static_cast<Nm>(column) * cell_, top = outline.y0 + static_cast<Nm>(row) * cell_;
                    for (std::size_t lane = 0; lane < tracks; ++lane) {
                        const Nm along = pitch_ / 2 + static_cast<Nm>(lane) * pitch_;
                        if (column + 1 < columns_ && open(layer, {left + cell_ / 2, top + along}, {left + cell_ + cell_ / 2, top + along})) ++capacity_[2 * at];
                        if (row + 1 < rows_ && open(layer, {left + along, top + cell_ / 2}, {left + along, top + cell_ + cell_ / 2})) ++capacity_[2 * at + 1];
                    }
                    if (check_split) {
                        if (column + 1 < columns_) split_[2 * at] = classify({left + cell_ / 2, top + cell_ / 2}, {left + cell_ + cell_ / 2, top + cell_ / 2});
                        if (row + 1 < rows_) split_[2 * at + 1] = classify({left + cell_ / 2, top + cell_ / 2}, {left + cell_ / 2, top + cell_ + cell_ / 2});
                    }
                }
        }
        const Nm step = kind.pad + base.clearance;
        for (std::size_t row = 0; row < rows_; ++row)
            for (std::size_t column = 0; column < columns_; ++column) {
                const Nm left = outline.x0 + static_cast<Nm>(column) * cell_, top = outline.y0 + static_cast<Nm>(row) * cell_;
                for (Nm down = step / 2; down < cell_; down += step)
                    for (Nm across = step / 2; across < cell_; across += step) {
                        const Point at{left + across, top + down};
                        const Item probe{ItemKind::via, no_net, kind.first, kind.last, disc(at, kind.pad / 2), kind.drill, {}, 0};
                        if (within(probe.shape, outline, board_.rules.edge_clearance) && world_.conflicts(probe).empty()) sites_[row * columns_ + column].push_back(at);
                    }
            }
    }

    const std::vector<std::uint16_t>& over_plane(int net) {
        const auto known = over_.find(net);
        if (known != over_.end()) return known->second;
        const NetClass& entry = board_.rules.classes[board_.nets[static_cast<std::size_t>(net)].net_class];
        const ViaKind& kind = board_.rules.vias[entry.via];
        const Nm margin = kind.pad / 2 + entry.clearance;
        std::vector<std::uint16_t> count(cells_, 0);
        for (std::size_t cell = 0; cell < cells_; ++cell)
            for (const Point& at : sites_[cell])
                for (std::size_t layer = kind.first; layer <= kind.last; ++layer)
                    if (board_.rules.layers[layer].kind == LayerKind::plane && board_.rules.layers[layer].holds(net, at, margin, world_.plane(layer))) {
                        ++count[cell];
                        break;
                    }
        return over_.emplace(net, std::move(count)).first->second;
    }

    double load(std::uint32_t edge) const {
        const std::uint32_t from = edge / 2, to = from + static_cast<std::uint32_t>(edge % 2 == 0 ? 1 : columns_);
        return static_cast<double>(demand_[edge] + exits_[edge]) / 2 + via_tracks_ * static_cast<double>(via_demand_[cell_of(from)] + via_demand_[cell_of(to)]) / 2;
    }

    Point edge_mid(std::uint32_t edge) const {
        const std::uint32_t from = edge / 2;
        const Nm x = board_.outline.x0 + static_cast<Nm>(column_of(from)) * cell_ + (edge % 2 == 0 ? cell_ : cell_ / 2);
        const Nm y = board_.outline.y0 + static_cast<Nm>(row_of(from)) * cell_ + (edge % 2 == 0 ? cell_ / 2 : cell_);
        return {x, y};
    }

    double step(std::uint32_t edge, double add_tracks, bool bound, int net) const {
        double base = 1;
        if (own_edge_[edge] != stamp_) base = (1 + history_[edge]) * (1 + pressure_ * std::max(0.0, load(edge) + add_tracks - static_cast<double>(capacity_[edge])));
        if (split_[edge] != 0) {
            const std::size_t layer = layer_of_[slot_at(edge / 2)];
            if (split_[edge] == 1 || !board_.gap_holds(layer, edge_mid(edge), net))
                base += bound ? constants::global_split_penalty.value : constants::global_soft_split_penalty.value;
        }
        return base;
    }

    double drill(std::uint32_t cell, double add_vias) const {
        if (own_via_[cell] == stamp_) return via_cost_;
        return via_cost_ * (1 + via_history_[cell]) * (1 + pressure_ * std::max(0.0, static_cast<double>(via_demand_[cell]) + add_vias - static_cast<double>(sites_[cell].size())));
    }

    std::uint32_t weight_half_of(const GlobalNet& net) const {
        if (net.width <= 0 && net.clearance <= 0) return 2;
        const Nm width = net.width > 0 ? net.width : 2 * half_;
        const Nm gap = net.clearance > 0 ? net.clearance : pitch_ - 2 * half_;
        const std::int64_t cap = static_cast<std::int64_t>(constants::global_tracks.value) * 2;
        const std::int64_t raw = static_cast<std::int64_t>(std::llround(2.0 * static_cast<double>(width + gap) / static_cast<double>(std::max<Nm>(1, pitch_))));
        return static_cast<std::uint32_t>(std::clamp<std::int64_t>(raw, 2, cap));
    }

    bool strained(const Tree& tree) const {
        for (const std::vector<std::uint32_t>* edges : {&tree.edges, &tree.half_edges})
            for (const std::uint32_t edge : *edges)
                if (load(edge) > static_cast<double>(capacity_[edge])) return true;
        for (const std::uint32_t cell : tree.vias)
            if (via_demand_[cell] > sites_[cell].size()) return true;
        return false;
    }

    void lift(Tree& tree) {
        const std::uint32_t full = tree.weight_half;
        const std::uint32_t half_w = (tree.weight_half + 1) / 2;
        for (const std::uint32_t edge : tree.edges) demand_[edge] -= full;
        for (const std::uint32_t edge : tree.exits) exits_[edge] -= full;
        for (const std::uint32_t edge : tree.half_edges) demand_[edge] -= half_w;
        for (const std::uint32_t edge : tree.half_exits) exits_[edge] -= half_w;
        for (const std::uint32_t cell : tree.vias) via_demand_[cell] -= tree.via_weight;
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

    void take_via(Tree& tree, std::uint32_t cell) {
        if (own_via_[cell] == stamp_) return;
        own_via_[cell] = stamp_;
        via_demand_[cell] += tree.via_weight;
        tree.vias.push_back(cell);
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

    bool search(const GlobalNet& net, Tree& tree, const std::vector<std::uint32_t>& sources, const std::vector<std::uint32_t>& goals, bool drop) {
        ++mark_;
        const std::uint32_t sink = static_cast<std::uint32_t>(count_);
        const std::vector<std::uint16_t>* over = drop ? &over_plane(net.net) : nullptr;
        for (const std::uint32_t goal : goals) goal_[goal] = mark_;
        std::vector<std::pair<std::size_t, std::size_t>> goal_xy;
        if (!drop) {
            goal_xy.reserve(goals.size());
            for (const std::uint32_t goal : goals) goal_xy.emplace_back(column_of(goal), row_of(goal));
            std::sort(goal_xy.begin(), goal_xy.end());
            goal_xy.erase(std::unique(goal_xy.begin(), goal_xy.end()), goal_xy.end());
        }
        const auto ahead = [&](std::uint32_t at) {
            if (drop || goal_xy.empty()) return 0.0;
            const std::size_t column = column_of(at), row = row_of(at);
            double best = std::numeric_limits<double>::max();
            for (const auto& [goal_column, goal_row] : goal_xy) {
                const double across = static_cast<double>(column > goal_column ? column - goal_column : goal_column - column);
                const double down = static_cast<double>(row > goal_row ? row - goal_row : goal_row - row);
                best = std::min(best, std::max(across, down) + (std::sqrt(2.0) - 1.0) * std::min(across, down));
            }
            return best;
        };
        open_heap_.clear();
        std::uint32_t serial = 0;
        const auto relax = [&](std::uint32_t at, std::uint32_t from, double cost) {
            if (seen_[at] == mark_ && cost_[at] <= cost) return;
            seen_[at] = mark_;
            cost_[at] = cost;
            parent_[at] = from;
            open_heap_.push_back({cost + (at == sink ? 0.0 : ahead(at)), serial++, at});
            std::push_heap(open_heap_.begin(), open_heap_.end(), std::greater<Open>{});
        };
        for (const std::uint32_t source : sources) relax(source, source, 0);
        for (std::size_t slot = 0; slot < layer_of_.size(); ++slot) usable_[slot] = board_.routable(net.net, layer_of_[slot]) ? 1 : 0;
        const double add_tracks = static_cast<double>(tree.weight_half) / 2.0;
        const double add_vias = static_cast<double>(tree.via_weight);
        std::uint32_t end = sink;
        bool found = false;
        while (!open_heap_.empty()) {
            std::pop_heap(open_heap_.begin(), open_heap_.end(), std::greater<Open>{});
            const Open next = open_heap_.back();
            open_heap_.pop_back();
            const std::uint32_t at = next.node;
            if (closed_[at] == mark_) continue;
            closed_[at] = mark_;
            if (at == sink || (!drop && goal_[at] == mark_)) {
                end = at;
                found = true;
                break;
            }
            const std::uint32_t cell = cell_of(at);
            const double base_cost = cost_[at];
            if (drop && (*over)[cell] > 0) relax(sink, at, base_cost + drill(cell, add_vias));
            const std::size_t column = column_of(at), row = row_of(at);
            const std::size_t slot = slot_at(at);
            const std::uint32_t col_stride = static_cast<std::uint32_t>(columns_);
            double cost_r = 0.0, cost_l = 0.0, cost_d = 0.0, cost_u = 0.0;
            if (column + 1 < columns_) {
                cost_r = step(2 * at, add_tracks, net.bound, net.net);
                relax(at + 1, at, base_cost + cost_r);
            }
            if (column > 0) {
                cost_l = step(2 * (at - 1), add_tracks, net.bound, net.net);
                relax(at - 1, at, base_cost + cost_l);
            }
            if (row + 1 < rows_) {
                cost_d = step(2 * at + 1, add_tracks, net.bound, net.net);
                relax(at + col_stride, at, base_cost + cost_d);
            }
            if (row > 0) {
                cost_u = step(2 * (at - col_stride) + 1, add_tracks, net.bound, net.net);
                relax(at - col_stride, at, base_cost + cost_u);
            }
            for (const int down : {-1, 1})
                for (const int across : {-1, 1}) {
                    const std::int64_t beside = static_cast<std::int64_t>(column) + across, below = static_cast<std::int64_t>(row) + down;
                    if (beside < 0 || below < 0 || beside >= static_cast<std::int64_t>(columns_) || below >= static_cast<std::int64_t>(rows_)) continue;
                    const std::uint32_t target = node(slot, static_cast<std::size_t>(below), static_cast<std::size_t>(beside));
                    const std::uint32_t left = static_cast<std::uint32_t>(across > 0 ? column : column - 1);
                    const std::uint32_t top = static_cast<std::uint32_t>(down > 0 ? row : row - 1);
                    const std::uint32_t upper = node(slot, top, left);
                    const std::uint32_t lower = upper + col_stride;
                    const double horiz_cardinal = across > 0 ? cost_r : cost_l;
                    const double vert_cardinal = down > 0 ? cost_d : cost_u;
                    const double e0 = down > 0 ? horiz_cardinal : step(2 * upper, add_tracks, net.bound, net.net);
                    const double e1 = down > 0 ? step(2 * lower, add_tracks, net.bound, net.net) : horiz_cardinal;
                    const double e2 = across > 0 ? vert_cardinal : step(2 * upper + 1, add_tracks, net.bound, net.net);
                    const double e3 = across > 0 ? step(2 * (upper + 1) + 1, add_tracks, net.bound, net.net) : vert_cardinal;
                    const double diag = std::sqrt(2.0) * (e0 + e1 + e2 + e3) / static_cast<double>(slanted_edge_count.value);
                    relax(target, at, base_cost + diag);
                }
            if (drop) continue;
            for (std::size_t target_slot = 0; target_slot < layer_of_.size(); ++target_slot)
                if (target_slot != slot && usable_[target_slot]) relax(node(target_slot, row, column), at, base_cost + drill(cell, add_vias));
        }
        if (!found) return false;
        std::uint32_t at = end;
        if (end == sink) {
            at = parent_[sink];
            take_via(tree, cell_of(at));
        }
        while (true) {
            add_tree_node(tree, at);
            const std::uint32_t from = parent_[at];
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
        return true;
    }

    void lay(const GlobalNet& net, Tree& tree) {
        ++stamp_;
        tree.weight_half = weight_half_of(net);
        tree.via_weight = static_cast<std::uint32_t>(std::max<std::size_t>(1, net.via_count));
        for (const GlobalPin& pin : net.pins)
            for (const std::uint32_t at : nodes_of(net, pin)) home_[at] = stamp_;
        if (net.plane) {
            for (const GlobalPin& pin : net.pins) {
                if (pin.first != pin.last) continue;
                const std::vector<std::uint32_t> from = nodes_of(net, pin);
                if (from.empty() || !search(net, tree, from, {}, true)) ++tree.missed;
            }
            return;
        }
        if (net.pins.empty()) return;
        std::vector<char> joined(net.pins.size(), 0);
        std::vector<Point> reached{net.pins.front().at};
        joined.front() = 1;
        for (const std::uint32_t at : nodes_of(net, net.pins.front())) add_tree_node(tree, at);
        for (std::size_t link = 1; link < net.pins.size(); ++link) {
            std::size_t pick = net.pins.size();
            double nearest = 0;
            for (std::size_t index = 0; index < net.pins.size(); ++index) {
                if (joined[index]) continue;
                for (const Point& from : reached) {
                    const double away = length_of(from, net.pins[index].at);
                    if (pick == net.pins.size() || away < nearest) {
                        pick = index;
                        nearest = away;
                    }
                }
            }
            joined[pick] = 1;
            reached.push_back(net.pins[pick].at);
            const std::vector<std::uint32_t> goals = nodes_of(net, net.pins[pick]);
            const std::vector<std::uint32_t> sources = tree.nodes;
            if (goals.empty() || sources.empty() || !search(net, tree, sources, goals, false)) {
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
            const double over = load(edge) - static_cast<double>(capacity_[edge]);
            if (over <= 0) continue;
            total += over;
            history_[edge] += constants::global_memory.value * over;
        }
        for (std::uint32_t cell = 0; cell < cells_; ++cell) {
            if (via_demand_[cell] <= sites_[cell].size()) continue;
            const double over = static_cast<double>(via_demand_[cell]) - static_cast<double>(sites_[cell].size());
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
                if (demand_[edge] > 0) over += std::max(0.0, load(edge) - static_cast<double>(capacity_[edge]));
            if (slot_at(at) == 0 && via_demand_[cell_of(at)] > sites_[cell_of(at)].size()) over += static_cast<double>(via_demand_[cell_of(at)]) - static_cast<double>(sites_[cell_of(at)].size());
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
    std::size_t columns_ = 0, rows_ = 0, cells_ = 0, count_ = 0, unplanned_ = 0;
    std::vector<std::int32_t> slot_of_;
    std::vector<std::size_t> layer_of_;
    double via_tracks_ = 0, via_cost_ = 0, pressure_ = 0;
    std::vector<std::uint8_t> capacity_, split_;
    std::vector<std::uint32_t> demand_, exits_, via_demand_;
    std::vector<double> history_, via_history_, cost_;
    std::vector<std::vector<Point>> sites_;
    std::unordered_map<int, std::vector<std::uint16_t>> over_;
    std::vector<Open> open_heap_;
    std::vector<std::uint32_t> parent_, seen_, closed_, goal_, in_tree_, own_edge_, own_via_, home_;
    std::vector<char> usable_;
    std::uint32_t mark_ = 0, stamp_ = 0;
};

}

GlobalPlan plan_global(const World& world, const std::vector<GlobalNet>& nets, Nm via_length) { return Planner(world, via_length).run(nets); }

}
