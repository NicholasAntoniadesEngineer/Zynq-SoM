#include "route_board_internal.hpp"

#include <algorithm>
#include <array>
#include <cmath>

namespace schgen::route {

struct MainIslands {
    std::vector<Islands> layers;
    std::vector<std::map<int, std::size_t>> largest;
};

namespace {

const std::vector<std::pair<double, double>>& split_ring_directions() {
    static const std::vector<std::pair<double, double>> ring = [] {
        const std::size_t count = static_cast<std::size_t>(constants::ring_points.value);
        std::vector<std::pair<double, double>> out;
        for (std::size_t index = 0; index < count; ++index) {
            const double turn = std::acos(-1.0) * 2 * static_cast<double>(index) / static_cast<double>(count);
            out.emplace_back(std::cos(turn), std::sin(turn));
        }
        return out;
    }();
    return ring;
}

bool split_ring_point_held(const Board& board, const Layer& on, const PlaneGrid* grid,
                           const std::vector<std::uint8_t>& uflags, const Item& drilled, Point point,
                           const std::vector<const Item*>& holes, std::size_t& out_region) {
    if (!board_detail::point_in_box(point, board.outline)) return false;
    if (board_detail::point_in_voids(point, on.voids)) return false;
    const std::optional<std::size_t> region = on.pour_at(point, grid);
    if (!region) return false;
    const Region& reg = on.regions[*region];
    if (reg.net == drilled.net || uflags[*region] == 0) return false;
    const Nm rmargin = reg.least / 2;
    const Nm rreach = reg.clearance + rmargin;
    if (rmargin > 0) {
        for (const Point by : {Point{rmargin, 0}, Point{-rmargin, 0}, Point{0, rmargin}, Point{0, -rmargin},
                               Point{rmargin, rmargin}, Point{-rmargin, rmargin}, Point{rmargin, -rmargin},
                               Point{-rmargin, -rmargin}}) {
            const Point near{point.x + by.x, point.y + by.y};
            if (!board_detail::point_in_box(near, board.outline) || on.net_at(near, grid) != reg.net) return false;
        }
    }
    for (const Item* hole : holes)
        if (hole->net != reg.net && !apart(disc(point, 0), hole->shape, rreach)) return false;
    out_region = *region;
    return true;
}

bool split_ring_breaks_pour(const Board& board, const Layer& on, const PlaneGrid* grid,
                            const std::vector<std::uint8_t>& uflags, const Item& drilled, Point at, Nm far,
                            const std::vector<const Item*>& holes) {
    const std::vector<std::pair<double, double>>& ring = split_ring_directions();
    std::vector<std::int32_t> held(ring.size(), no_net);
    for (std::size_t index = 0; index < ring.size(); ++index) {
        const Point point{at.x + static_cast<Nm>(std::llround(static_cast<double>(far) * ring[index].first)),
                          at.y + static_cast<Nm>(std::llround(static_cast<double>(far) * ring[index].second))};
        std::size_t reg_idx = 0;
        if (split_ring_point_held(board, on, grid, uflags, drilled, point, holes, reg_idx))
            held[index] = static_cast<std::int32_t>(reg_idx);
    }
    std::vector<char> arcs(on.regions.size(), 0);
    for (std::size_t index = 0; index < held.size(); ++index) {
        if (held[index] == no_net || held[index] == held[(index + held.size() - 1) % held.size()]) continue;
        if (++arcs[static_cast<std::size_t>(held[index])] > 1) return true;
    }
    return false;
}

void plane_layer_hole_reach(const Board& board, const Layer& on, const Box& window, Nm step_cell, Nm& reach,
                            Nm& hole_pad, Box& scan_box) {
    Nm gap = 0, least = 0;
    if (on.regions.empty()) {
        least = board.rules.least_track;
        for (const NetClass& entry : board.rules.classes) gap = std::max(gap, entry.clearance);
    } else {
        for (const Region& region : on.regions) {
            gap = std::max(gap, region.clearance);
            least = std::max(least, region.least);
        }
    }
    reach = gap + least / 2;
    hole_pad = reach + step_cell;
    scan_box = {window.x0 - hole_pad, window.y0 - hole_pad, window.x1 + hole_pad, window.y1 + hole_pad};
}

bool plane_window_escapes(const Board& board, const Layer& on, const PlaneGrid* grid, int net, Nm x0, Nm y0, Nm step_cell,
                          Nm side, Nm half, const Box& window, const std::optional<Box>& holes_box,
                          const std::vector<const Item*>& foreign_holes, Nm reach) {
    const std::array<std::pair<Nm, Nm>, 2 + 2> dirs{{{-1, 0}, {1, 0}, {0, -1}, {0, 1}}};
    const auto cell_pt = [&](Nm c, Nm r) { return Point{x0 + c * step_cell, y0 + r * step_cell}; };
    const auto is_open = [&](Nm c, Nm r) {
        const Point pt = cell_pt(c, r);
        if (!board_detail::point_in_box(pt, board.outline) || on.net_at(pt, grid) != net) return false;
        for (const Item* hole : foreign_holes)
            if (!apart(disc(pt, 0), hole->shape, reach)) return false;
        return true;
    };
    const auto is_escape = [&](Nm c, Nm r) {
        if ((c == 0 && x0 >= board.outline.x0) || (c == side - 1 && window.x1 <= board.outline.x1) ||
            (r == 0 && y0 >= board.outline.y0) || (r == side - 1 && window.y1 <= board.outline.y1))
            return true;
        return holes_box && !board_detail::point_in_box(cell_pt(c, r), *holes_box);
    };
    std::vector<std::uint8_t> vis(static_cast<std::size_t>(side * side), 0);
    struct Node {
        Nm dist;
        Nm c;
        Nm r;
        bool operator<(const Node& rhs) const { return dist < rhs.dist; }
    };
    std::vector<Node> heap;
    vis[static_cast<std::size_t>(half * side + half)] = 1;
    heap.push_back({0, half, half});
    while (!heap.empty()) {
        std::pop_heap(heap.begin(), heap.end());
        const Node cur = heap.back();
        heap.pop_back();
        if (is_escape(cur.c, cur.r)) return true;
        for (const auto& [dc, dr] : dirs) {
            const Nm nc = cur.c + dc, nr = cur.r + dr;
            if (nc < 0 || nr < 0 || nc >= side || nr >= side) continue;
            const std::size_t idx = static_cast<std::size_t>(nr * side + nc);
            if (vis[idx]) continue;
            vis[idx] = 1;
            if (!is_open(nc, nr)) continue;
            const Nm dist = std::max(std::abs(nc - half), std::abs(nr - half));
            heap.push_back({dist, nc, nr});
            std::push_heap(heap.begin(), heap.end());
        }
    }
    return false;
}

bool via_touches_two_signals(const World& world, const Item& drilled) {
    const Point at = drilled.shape.core[0];
    std::vector<char> signal_layers(world.board().rules.layers.size(), 0);
    std::size_t signal_touched = 0;
    world.each_meeting(drilled, [&](std::size_t id) {
        const Item& other = world.item(id);
        if (other.net != drilled.net || (other.kind == ItemKind::via && other.shape.core[0] == at)) return true;
        for (std::size_t layer = std::max(drilled.first, other.first); layer <= std::min(drilled.last, other.last); ++layer) {
            if (world.board().rules.layers[layer].kind != LayerKind::signal || signal_layers[layer] != 0) continue;
            signal_layers[layer] = 1;
            if (++signal_touched >= 2) return false;
        }
        return true;
    });
    return signal_touched >= 2;
}

}

PourGuard& World::guard() const {
    if (!guard_) {
        std::vector<std::size_t> layers(board_.rules.layers.size());
        for (std::size_t layer = 0; layer < layers.size(); ++layer) layers[layer] = layer;
        guard_ = std::make_shared<PourGuard>(*this, layers, true);
    }
    if (!guard_->lonely().empty()) throw RouteError(guard_->lonely().front());
    return *guard_;
}

void World::note_guard_refresh() const {
    if (quiet_all_changes_.load(std::memory_order_acquire) != changes_)
        guard_refresh_gen_.fetch_add(1, std::memory_order_release);
}

bool World::guard_quiet(const Item& drilled) const {
    const std::size_t cur = changes_;
    if (quiet_all_changes_.load(std::memory_order_acquire) == cur) return true;
    const std::size_t gen = guard_refresh_gen_.load(std::memory_order_acquire);
    if (quiet_dirty_changes_.load(std::memory_order_acquire) == cur &&
        quiet_dirty_probe_gen_.load(std::memory_order_relaxed) == gen)
        return guard().quiet(drilled);
    const std::size_t last = board_.rules.layers.empty() ? 0 : board_.rules.layers.size() - 1;
    const Item span_probe{ItemKind::via, no_net, 0, last, rectangle(board_.outline), 1, {}, 0};
    if (guard().quiet(span_probe)) {
        quiet_all_changes_.store(cur, std::memory_order_release);
        return true;
    }
    quiet_dirty_probe_gen_.store(gen, std::memory_order_relaxed);
    quiet_dirty_changes_.store(cur, std::memory_order_release);
    return guard().quiet(drilled);
}

bool World::pours_admit(const Item& drilled) const {
    if (drilled.kind == ItemKind::via && !via_connects_plane(drilled)) return false;
    const bool ok = guard().admits(drilled);
    note_guard_refresh();
    if (!ok) return false;
    return split_pours_admit(drilled);
}

bool World::pours_admit_group(const std::vector<Item>& holes) const {
    if (holes.empty()) return true;
    for (const Item& hole : holes)
        if (hole.kind == ItemKind::via && !via_connects_plane(hole)) return false;
    const bool ok = guard().admits_group(holes);
    note_guard_refresh();
    if (!ok) return false;
    for (const Item& hole : holes)
        if (!split_pours_admit(hole)) return false;
    return true;
}

bool World::pours_hold_added(const std::vector<Item>& added_vias) const {
    if (added_vias.empty()) return true;
    for (const Item& via_item : added_vias)
        if (via_item.kind == ItemKind::via && !via_connects_plane(via_item)) return false;
    const bool ok = guard().holds_added(added_vias);
    note_guard_refresh();
    if (!ok) return false;
    for (const Item& via_item : added_vias)
        if (!split_pours_admit(via_item)) return false;
    return true;
}

bool World::pour_holds(int net) const {
    const bool ok = guard().holds(net);
    note_guard_refresh();
    return ok;
}

std::vector<std::size_t> World::pour_pierce_blockers(const Item& drilled, std::size_t soft_from,
                                                     const std::vector<std::size_t>& firm) const {
    if (!guard_) return {};
    std::vector<std::size_t> out = guard_->piercing_blockers(drilled, soft_from, firm);
    note_guard_refresh();
    return out;
}

std::vector<SaturatedPourPin> World::saturated_pour_pins(const Item& drilled) const {
    if (!guard_) return {};
    std::vector<SaturatedPourPin> out = guard_->saturated_pins(drilled);
    note_guard_refresh();
    return out;
}

void World::verify_guard() const { guard().verify_caches(true); }

bool World::pierces_safely(const Item& drilled) const { return pours_admit(drilled); }

void World::ensure_split_guard_cache(const PourGuard& pg) const {
    if (split_guard_ready_) return;
    const std::size_t layer_count = board_.rules.layers.size();
    unguarded_region_flags_.assign(layer_count, {});
    unguarded_boxes_.assign(layer_count, {});
    for (std::size_t layer = 0; layer < layer_count; ++layer) {
        const Layer& on = board_.rules.layers[layer];
        if (on.kind != LayerKind::plane || on.regions.empty()) continue;
        const std::vector<Box>& bounds = planes_[layer].bounds();
        unguarded_region_flags_[layer].assign(on.regions.size(), 0);
        for (std::size_t reg_idx = 0; reg_idx < on.regions.size(); ++reg_idx) {
            const Region& region = on.regions[reg_idx];
            if (board_.references.count(region.net) != 0 || pg.guards(layer, region.net)) continue;
            unguarded_region_flags_[layer][reg_idx] = 1;
            if (reg_idx < bounds.size()) unguarded_boxes_[layer].push_back({reg_idx, bounds[reg_idx]});
        }
    }
    split_guard_ready_ = true;
}

namespace {

template <typename UnguardedVec>
bool split_layer_unguarded_reach(const Layer& on, const UnguardedVec& uboxes, int drilled_net,
                                 Nm dr, Point at, Nm& reach, Nm& far, Box& around) {
    bool has_unguarded = false;
    Nm gap = 0, least = 0;
    for (const auto& ub : uboxes) {
        const Region& region = on.regions[ub.region];
        if (region.net == drilled_net) continue;
        has_unguarded = true;
        gap = std::max(gap, region.clearance);
        least = std::max(least, region.least);
    }
    if (!has_unguarded) return false;
    reach = gap + least / 2;
    const Nm margin = least / 2;
    far = dr + reach + static_cast<Nm>(constants::island_cell.value);
    around = {at.x - far - margin, at.y - far - margin, at.x + far + margin, at.y + far + margin};
    return std::any_of(uboxes.begin(), uboxes.end(), [&](const auto& ub) {
        return on.regions[ub.region].net != drilled_net && board_detail::within_reach(around, ub.box);
    });
}

}

bool World::split_pours_admit(const Item& drilled) const {
    if (drilled.kind == ItemKind::keepout || (drilled.drill == 0 && drilled.first == drilled.last)) return true;
    const Point at = drill_center(drilled);
    const Box dbox = drilled.shape.bound();
    const Nm dr = drilled.shape.count == 1
                      ? drilled.shape.radius
                      : static_cast<Nm>(std::ceil(std::hypot(static_cast<double>(dbox.x1 - dbox.x0),
                                                             static_cast<double>(dbox.y1 - dbox.y0)) / 2.0));
    const PourGuard& pg = guard();
    ensure_split_guard_cache(pg);
    for (std::size_t layer = drilled.first; layer <= drilled.last; ++layer) {
        const Layer& on = board_.rules.layers[layer];
        if (on.kind != LayerKind::plane || on.regions.empty()) continue;
        if (on.regions.size() == 1 && board_.references.count(on.regions[0].net) != 0) continue;
        const std::vector<UnguardedBox>& uboxes = unguarded_boxes_[layer];
        if (uboxes.empty()) continue;
        Nm reach = 0, far = 0;
        Box around{};
        if (!split_layer_unguarded_reach(on, uboxes, drilled.net, dr, at, reach, far, around)) continue;
        const std::vector<std::uint8_t>& uflags = unguarded_region_flags_[layer];
        const PlaneGrid* grid = &planes_[layer];
        const bool no_void = std::none_of(on.voids.begin(), on.voids.end(), [&](const Box& box) {
            return board_detail::within_reach(around, box);
        });
        std::int32_t uniform_reg = -1;
        const bool is_uniform = grid->uniform(on, around, &uniform_reg);
        if (is_uniform && no_void) {
            if (uniform_reg < 0) continue;
            const std::size_t reg_idx = static_cast<std::size_t>(uniform_reg);
            if (on.regions[reg_idx].net == drilled.net || uflags[reg_idx] == 0) continue;
        }
        std::vector<const Item*> holes;
        const Box hole_box{at.x - far - reach, at.y - far - reach, at.x + far + reach, at.y + far + reach};
        const auto scan_hole = [&](std::size_t id) {
            const Item& item = items_[id];
            if (!live_[id] || item.kind == ItemKind::keepout || (item.drill == 0 && item.first == item.last)) return;
            if ((item.net == drilled.net && drill_center(item) == at) || apart(disc(at, far), item.shape, reach)) return;
            holes.push_back(&item);
        };
        each_bucket(layer, layer, hole_box, [&](std::size_t slot) {
            for (const std::size_t id : grid_[slot]) scan_hole(id);
        });
        if (wide_count_ > 0) {
            each_wide_bucket(layer, layer, hole_box, [&](std::size_t slot) {
                for (const std::size_t id : wide_grid_[slot]) scan_hole(id);
            });
        }
        if (holes.empty() && is_uniform && no_void) continue;
        if (holes.size() > 1) {
            std::sort(holes.begin(), holes.end());
            holes.erase(std::unique(holes.begin(), holes.end()), holes.end());
        }
        if (split_ring_breaks_pour(board_, on, grid, uflags, drilled, at, far, holes)) return false;
    }
    return true;
}

void World::ensure_main_islands() const {
    if (main_islands_) return;
    auto built = std::make_shared<MainIslands>();
    std::vector<const Item*> fixed_drilled;
    for (const Item& item : board_.fixed)
        if (item.kind != ItemKind::keepout && (item.drill > 0 || item.first != item.last)) fixed_drilled.push_back(&item);
    built->layers.reserve(board_.rules.layers.size());
    built->largest.resize(board_.rules.layers.size());
    for (std::size_t idx = 0; idx < board_.rules.layers.size(); ++idx) {
        built->layers.emplace_back(board_, idx, fixed_drilled);
        const Islands& isl = built->layers.back();
        isl.populate_pictures();
        std::map<int, std::size_t> best_size;
        for (std::size_t id = 0; id < isl.count(); ++id) {
            const int net = isl.net(id);
            const std::size_t sz = isl.cells(id);
            if (best_size.count(net) == 0 || sz > best_size[net]) {
                best_size[net] = sz;
                built->largest[idx][net] = id;
            }
        }
    }
    main_islands_ = std::move(built);
}

void World::prepare_readonly() const {
    PourGuard& pg = guard();
    pg.refresh_all();
    quiet_all_changes_.store(changes_, std::memory_order_release);
    ensure_main_islands();
    ensure_split_guard_cache(pg);
}

bool World::lands_on_main_plane(std::size_t layer, const Item& drilled) const {
    if (layer >= board_.rules.layers.size() || board_.rules.layers[layer].kind != LayerKind::plane || drilled.net == no_net)
        return false;
    ensure_main_islands();
    const auto found = main_islands_->largest[layer].find(drilled.net);
    if (found == main_islands_->largest[layer].end()) return false;
    const std::vector<std::size_t> hit = main_islands_->layers[layer].under(drilled);
    return std::find(hit.begin(), hit.end(), found->second) != hit.end();
}

bool World::via_connects_plane(const Item& drilled) const {
    if (drilled.kind != ItemKind::via || drilled.net == no_net) return true;
    const Point at = drilled.shape.core[0];
    std::vector<std::size_t> own_planes;
    for (std::size_t layer = drilled.first; layer <= drilled.last && layer < board_.rules.layers.size(); ++layer) {
        const Layer& on = board_.rules.layers[layer];
        if (on.kind == LayerKind::plane && on.net_at(at, &planes_[layer]) == drilled.net) own_planes.push_back(layer);
    }
    if (own_planes.empty() || via_touches_two_signals(*this, drilled)) return true;
    const Nm step_cell = static_cast<Nm>(constants::island_cell.value);
    const Nm win_r = static_cast<Nm>(constants::pinch_window_reach.value);
    const Nm half = (win_r + step_cell - 1) / step_cell;
    const Nm side = 2 * half + 1;
    const Nm x0 = at.x - half * step_cell, y0 = at.y - half * step_cell;
    const Box window{x0, y0, x0 + (side - 1) * step_cell, y0 + (side - 1) * step_cell};
    for (const std::size_t layer : own_planes) {
        const Layer& on = board_.rules.layers[layer];
        Nm reach = 0, hole_pad = 0;
        Box scan_box{};
        plane_layer_hole_reach(board_, on, window, step_cell, reach, hole_pad, scan_box);
        std::vector<const Item*> foreign_holes;
        std::optional<Box> holes_box;
        const auto scan_hole = [&](std::size_t id) {
            const Item& item = items_[id];
            if (!live_[id] || item.kind == ItemKind::keepout || item.net == drilled.net || (item.drill == 0 && item.first == item.last))
                return;
            if (item.first > layer || layer > item.last) return;
            const Box hbox = layout::grown(item.shape.bound(), hole_pad);
            if (!board_detail::within_reach(window, hbox)) return;
            if (std::find(foreign_holes.begin(), foreign_holes.end(), &item) != foreign_holes.end()) return;
            foreign_holes.push_back(&item);
            holes_box = holes_box ? layout::united(*holes_box, hbox) : hbox;
        };
        each_bucket(layer, layer, scan_box, [&](std::size_t slot) {
            for (const std::size_t id : grid_[slot]) scan_hole(id);
        });
        if (wide_count_ > 0) {
            each_wide_bucket(layer, layer, scan_box, [&](std::size_t slot) {
                for (const std::size_t id : wide_grid_[slot]) scan_hole(id);
            });
        }
        if (foreign_holes.size() < 2) continue;
        if (!lands_on_main_plane(layer, drilled)) return false;
        if (!plane_window_escapes(board_, on, &planes_[layer], drilled.net, x0, y0, step_cell, side, half, window, holes_box,
                                  foreign_holes, reach))
            return false;
    }
    return true;
}

}
