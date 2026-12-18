#include "schgen/route_board.hpp"
#include "schgen/route_guard.hpp"
#include "schgen/route_islands.hpp"
#include "schgen/route_power.hpp"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace schgen::route {
namespace {

const Nm cell = static_cast<Nm>(constants::index_cell.value);

Nm floor_cell(Nm value) { return value >= 0 ? value / cell : -((-value + cell - 1) / cell); }

Box reach_box(const Item& item, Nm margin) {
    Box box = item.shape.bound();
    if (item.drill > 0) box = layout::united(box, disc(drill_center(item), item.drill / 2).bound());
    return layout::grown(box, margin);
}

bool within_reach(const Box& first, const Box& second) { return first.x0 <= second.x1 && second.x0 <= first.x1 && first.y0 <= second.y1 && second.y0 <= first.y1; }

Shape mask_dam_shape(const Shape& shape) {
    if (shape.count != core_limit || shape.radius <= 0) return shape;
    const Point c0 = shape.core[0], c1 = shape.core[1], c2 = shape.core[2], c3 = shape.core[core_limit - 1];
    const double ux = static_cast<double>(c1.x - c0.x), uy = static_cast<double>(c1.y - c0.y);
    const double vx = static_cast<double>(c3.x - c0.x), vy = static_cast<double>(c3.y - c0.y);
    const double lu = std::hypot(ux, uy), lv = std::hypot(vx, vy);
    if (lu <= 0.0 || lv <= 0.0) return shape;
    const double rad = static_cast<double>(shape.radius);
    const double dux = ux / lu * rad, duy = uy / lu * rad;
    const double dvx = vx / lv * rad, dvy = vy / lv * rad;
    Shape sharp;
    sharp.core[0] = {c0.x + static_cast<Nm>(std::llround(-dux - dvx)), c0.y + static_cast<Nm>(std::llround(-duy - dvy))};
    sharp.core[1] = {c1.x + static_cast<Nm>(std::llround(dux - dvx)), c1.y + static_cast<Nm>(std::llround(duy - dvy))};
    sharp.core[2] = {c2.x + static_cast<Nm>(std::llround(dux + dvx)), c2.y + static_cast<Nm>(std::llround(duy + dvy))};
    sharp.core[core_limit - 1] = {c3.x + static_cast<Nm>(std::llround(-dux + dvx)), c3.y + static_cast<Nm>(std::llround(-duy + dvy))};
    sharp.count = core_limit;
    sharp.radius = 0;
    return sharp;
}

bool wide_power_item(const Rules& rules, const std::vector<Net>& nets, const Item& item) {
    if (item.net == no_net || rules.classes.empty() || static_cast<std::size_t>(item.net) >= nets.size()) return false;
    const Net& n = nets[static_cast<std::size_t>(item.net)];
    if (n.net_class >= rules.classes.size()) return false;
    const NetClass& c = rules.classes[n.net_class];
    return c.pair_width == 0 && (c.track > rules.classes.front().track || n.bulk);
}

void exterior_of_box(const Shape& shape, const Box& box, std::vector<Shape>& out) {
    if (shape.count == 0) return;
    if (shape.count == 1) {
        const Point c = shape.core[0];
        if (c.x >= box.x0 && c.x <= box.x1 && c.y >= box.y0 && c.y <= box.y1) return;
        out.push_back(shape);
        return;
    }
    if (shape.count > 2) {
        out.push_back(shape);
        return;
    }
    const Point p0 = shape.core[0];
    const Point p1 = shape.core[1];
    const double dx = static_cast<double>(p1.x - p0.x);
    const double dy = static_cast<double>(p1.y - p0.y);
    double t0 = 0.0;
    double t1 = 1.0;
    const auto clip = [&](double p, double q) {
        if (p == 0.0) return q >= 0.0;
        const double r = q / p;
        if (p < 0.0) {
            if (r > t1) return false;
            if (r > t0) t0 = r;
        } else {
            if (r < t0) return false;
            if (r < t1) t1 = r;
        }
        return true;
    };
    if (!clip(-dx, static_cast<double>(p0.x - box.x0)) ||
        !clip(dx, static_cast<double>(box.x1 - p0.x)) ||
        !clip(-dy, static_cast<double>(p0.y - box.y0)) ||
        !clip(dy, static_cast<double>(box.y1 - p0.y))) {
        out.push_back(shape);
        return;
    }
    if (t0 > 0.0) {
        const Point q0{p0.x + static_cast<Nm>(std::llround(t0 * dx)), p0.y + static_cast<Nm>(std::llround(t0 * dy))};
        out.push_back(capsule(p0, q0, shape.radius));
    }
    if (t1 < 1.0) {
        const Point q1{p0.x + static_cast<Nm>(std::llround(t1 * dx)), p0.y + static_cast<Nm>(std::llround(t1 * dy))};
        out.push_back(capsule(q1, p1, shape.radius));
    }
}

bool item_affects_holes(const Item& item) { return item.kind != ItemKind::track || item.drill > 0 || item.first != item.last; }

}

Nm Rules::clearance(std::size_t first, std::size_t second) const { return std::max(classes.at(first).clearance, classes.at(second).clearance); }

Nm Rules::between(const Item& first, const Item& second, const std::vector<Net>& nets) const {
    const auto class_of = [&](const Item& item) { return item.net == no_net ? std::size_t{0} : nets[static_cast<std::size_t>(item.net)].net_class; };
    Nm gap = std::max({clearance(class_of(first), class_of(second)), first.clearance, second.clearance});
    const bool via_pad = (first.kind == ItemKind::via && second.kind == ItemKind::pad) || (first.kind == ItemKind::pad && second.kind == ItemKind::via);
    if (via_pad && first.net != second.net) {
        const bool power = wide_power_item(*this, nets, first) || wide_power_item(*this, nets, second);
        gap = std::max(gap, static_cast<Nm>(power ? constants::power_via_foreign_pad_dam.value : constants::via_foreign_pad_dam.value));
    }
    return gap;
}

namespace {

bool inside_outline(const std::vector<Point>& outline, Point at) {
    bool inside = false;
    for (std::size_t index = 0, last = outline.size() - 1; index < outline.size(); last = index++) {
        const Point a = outline[index], b = outline[last];
        if ((a.y > at.y) == (b.y > at.y)) continue;
        const __int128 cross = static_cast<__int128>(b.x - a.x) * (at.y - a.y) - static_cast<__int128>(at.x - a.x) * (b.y - a.y);
        if ((b.y > a.y) == (cross > 0)) inside = !inside;
    }
    return inside;
}

constexpr std::int32_t unseen = -3, crossed = -2, bare = -1;

__int128 doubled_area(const std::vector<Point>& outline) {
    __int128 sum = 0;
    for (std::size_t index = 0, last = outline.size() - 1; index < outline.size(); last = index++)
        sum += static_cast<__int128>(outline[last].x) * outline[index].y - static_cast<__int128>(outline[index].x) * outline[last].y;
    return sum < 0 ? -sum : sum;
}

}

std::optional<std::size_t> Layer::region_at(Point at) const {
    std::optional<std::size_t> best;
    for (std::size_t index = 0; index < regions.size(); ++index) {
        const Region& region = regions[index];
        if (region.outline.empty() || !inside_outline(region.outline, at)) continue;
        if (!best || region.priority > regions[*best].priority ||
            (region.priority == regions[*best].priority && doubled_area(region.outline) < doubled_area(regions[*best].outline)))
            best = index;
    }
    return best;
}

std::optional<std::size_t> Layer::pour_at(Point at, const PlaneGrid* grid) const { return grid ? grid->region_at(*this, at) : region_at(at); }

PlaneGrid::PlaneGrid(const Layer& layer, Box outline) : box_(outline) {
    if (layer.kind != LayerKind::plane || layer.regions.empty() || outline.x1 <= outline.x0 || outline.y1 <= outline.y0) return;
    const Nm cell = static_cast<Nm>(constants::plane_cell.value);
    columns_ = (outline.x1 - outline.x0) / cell + 1;
    rows_ = (outline.y1 - outline.y0) / cell + 1;
    cells_.assign(static_cast<std::size_t>(columns_ * rows_), unseen);
    const auto column_of = [&](Nm x) { return std::clamp<Nm>((x - box_.x0) / cell - (x < box_.x0 ? 1 : 0), 0, columns_ - 1); };
    const auto row_of = [&](Nm y) { return std::clamp<Nm>((y - box_.y0) / cell - (y < box_.y0 ? 1 : 0), 0, rows_ - 1); };
    bands_.resize(layer.regions.size());
    for (std::size_t which = 0; which < layer.regions.size(); ++which) {
        const Region& region = layer.regions[which];
        bands_[which].resize(static_cast<std::size_t>(rows_));
        areas_.push_back(doubled_area(region.outline));
        Box bound{0, 0, -1, -1};
        for (std::size_t index = 0, last = region.outline.size() - 1; index < region.outline.size(); last = index++) {
            const Point a = region.outline[index], b = region.outline[last];
            bound = index == 0 ? Box{std::min(a.x, b.x), std::min(a.y, b.y), std::max(a.x, b.x), std::max(a.y, b.y)}
                               : Box{std::min({bound.x0, a.x, b.x}), std::min({bound.y0, a.y, b.y}), std::max({bound.x1, a.x, b.x}), std::max({bound.y1, a.y, b.y})};
            for (Nm row = row_of(std::min(a.y, b.y)); row <= row_of(std::max(a.y, b.y)); ++row) bands_[which][static_cast<std::size_t>(row)].push_back(static_cast<std::uint32_t>(index));
            for (Nm column = column_of(std::min(a.x, b.x) - 1); column <= column_of(std::max(a.x, b.x) + 1); ++column)
                for (Nm row = row_of(std::min(a.y, b.y) - 1); row <= row_of(std::max(a.y, b.y) + 1); ++row)
                    cells_[static_cast<std::size_t>(row * columns_ + column)] = crossed;
        }
        bounds_.push_back(bound);
    }
}

std::optional<std::size_t> PlaneGrid::exact(const Layer& layer, Point at) const {
    const Nm cell = static_cast<Nm>(constants::plane_cell.value);
    const auto row = static_cast<std::size_t>((at.y - box_.y0) / cell);
    std::optional<std::size_t> best;
    for (std::size_t which = 0; which < layer.regions.size(); ++which) {
        const Box& bound = bounds_[which];
        if (at.x < bound.x0 || at.x > bound.x1 || at.y < bound.y0 || at.y > bound.y1) continue;
        const std::vector<Point>& outline = layer.regions[which].outline;
        bool inside = false;
        for (const std::uint32_t index : bands_[which][row]) {
            const Point a = outline[index], b = outline[index == 0 ? outline.size() - 1 : index - 1];
            if ((a.y > at.y) == (b.y > at.y)) continue;
            const __int128 cross = static_cast<__int128>(b.x - a.x) * (at.y - a.y) - static_cast<__int128>(at.x - a.x) * (b.y - a.y);
            if ((b.y > a.y) == (cross > 0)) inside = !inside;
        }
        if (!inside) continue;
        if (!best || layer.regions[which].priority > layer.regions[*best].priority ||
            (layer.regions[which].priority == layer.regions[*best].priority && areas_[which] < areas_[*best]))
            best = which;
    }
    return best;
}

std::optional<std::size_t> PlaneGrid::region_at(const Layer& layer, Point at) const {
    const Nm cell = static_cast<Nm>(constants::plane_cell.value);
    if (columns_ == 0 || at.x < box_.x0 || at.y < box_.y0 || at.x >= box_.x0 + columns_ * cell || at.y >= box_.y0 + rows_ * cell) return layer.region_at(at);
    std::int32_t& known = cells_[static_cast<std::size_t>((at.y - box_.y0) / cell * columns_ + (at.x - box_.x0) / cell)];
    if (known == crossed) return exact(layer, at);
    if (known == unseen) {
        const std::optional<std::size_t> found = exact(layer, at);
        known = found ? static_cast<std::int32_t>(*found) : bare;
    }
    if (known == bare) return std::nullopt;
    return static_cast<std::size_t>(known);
}

bool PlaneGrid::uniform(const Layer& layer, Box box, std::int32_t* region_out) const {
    const Nm cell = static_cast<Nm>(constants::plane_cell.value);
    if (columns_ == 0 || box.x0 < box_.x0 || box.y0 < box_.y0 || box.x1 >= box_.x0 + columns_ * cell || box.y1 >= box_.y0 + rows_ * cell) return false;
    std::int32_t first = unseen;
    for (Nm row = (box.y0 - box_.y0) / cell; row <= (box.y1 - box_.y0) / cell; ++row)
        for (Nm column = (box.x0 - box_.x0) / cell; column <= (box.x1 - box_.x0) / cell; ++column) {
            std::int32_t& known = cells_[static_cast<std::size_t>(row * columns_ + column)];
            if (known == crossed) return false;
            if (known == unseen) {
                const std::optional<std::size_t> found = exact(layer, {box_.x0 + column * cell + cell / 2, box_.y0 + row * cell + cell / 2});
                known = found ? static_cast<std::int32_t>(*found) : bare;
            }
            if (first == unseen) first = known;
            else if (known != first) return false;
        }
    if (region_out != nullptr) *region_out = first;
    return true;
}

bool PlaneGrid::cell_uniform(const Layer& layer, Nm column, Nm row, std::int32_t& region_out) const {
    if (column < 0 || row < 0 || column >= columns_ || row >= rows_) return false;
    std::int32_t& known = cells_[static_cast<std::size_t>(row * columns_ + column)];
    if (known == crossed) return false;
    if (known == unseen) {
        const Nm plane = static_cast<Nm>(constants::plane_cell.value);
        const std::optional<std::size_t> found = exact(layer, {box_.x0 + column * plane + plane / 2, box_.y0 + row * plane + plane / 2});
        known = found ? static_cast<std::int32_t>(*found) : bare;
    }
    region_out = known;
    return true;
}

bool PlaneGrid::uniform_region(const Layer& layer, Box box, std::int32_t expected) const {
    const Nm cell = static_cast<Nm>(constants::plane_cell.value);
    if (columns_ == 0 || box.x0 > box.x1 || box.y0 > box.y1 || box.x0 < box_.x0 || box.y0 < box_.y0 ||
        box.x1 >= box_.x0 + columns_ * cell || box.y1 >= box_.y0 + rows_ * cell)
        return false;
    const Nm row0 = (box.y0 - box_.y0) / cell;
    const Nm row1 = (box.y1 - box_.y0) / cell;
    const Nm col0 = (box.x0 - box_.x0) / cell;
    const Nm col1 = (box.x1 - box_.x0) / cell;
    for (Nm row = row0; row <= row1; ++row)
        for (Nm column = col0; column <= col1; ++column) {
            std::int32_t found = unseen;
            if (!cell_uniform(layer, column, row, found) || found != expected) return false;
        }
    return true;
}

int Layer::net_at(Point at, const PlaneGrid* grid) const {
    if (kind != LayerKind::plane) return no_net;
    for (const Box& box : voids)
        if (at.x >= box.x0 && at.x <= box.x1 && at.y >= box.y0 && at.y <= box.y1) return no_net;
    if (regions.empty()) return plane_net;
    const auto found = pour_at(at, grid);
    return found ? regions[*found].net : no_net;
}

bool Layer::carries(int net) const {
    if (kind != LayerKind::plane) return false;
    if (regions.empty()) return plane_net == net;
    return std::any_of(regions.begin(), regions.end(), [&](const Region& region) { return region.net == net; });
}

bool Layer::holds(int net, Point at, Nm margin, const PlaneGrid* grid) const {
    if (net_at(at, grid) != net) return false;
    const std::optional<std::size_t> home = regions.empty() ? std::nullopt : pour_at(at, grid);
    for (const Point by : {Point{margin, 0}, Point{-margin, 0}, Point{0, margin}, Point{0, -margin}, Point{margin, margin}, Point{-margin, margin}, Point{margin, -margin},
                           Point{-margin, -margin}}) {
        const Point near{at.x + by.x, at.y + by.y};
        if (net_at(near, grid) != net || (!regions.empty() && pour_at(near, grid) != home)) return false;
    }
    return true;
}

bool Layer::meets(int net, Point at, Nm reach, const PlaneGrid* grid) const {
    if (kind != LayerKind::plane || !carries(net)) return false;
    for (const Point by : {Point{0, 0}, Point{reach, 0}, Point{-reach, 0}, Point{0, reach}, Point{0, -reach}, Point{reach, reach}, Point{-reach, reach}, Point{reach, -reach},
                           Point{-reach, -reach}})
        if (net_at({at.x + by.x, at.y + by.y}, grid) == net) return true;
    return false;
}

void Rules::validate() const {
    if (layers.empty() || layers.size() > static_cast<std::size_t>(constants::layer_limit.value))
        throw RouteError("route: a board states between 1 and " + std::to_string(static_cast<int>(constants::layer_limit.value)) + " copper layers, not " +
                         std::to_string(layers.size()));
    if (classes.empty()) throw RouteError("route: no net class is stated");
    for (const Layer& layer : layers)
        if ((layer.kind == LayerKind::plane) != (layer.plane_net != no_net))
            throw RouteError("route: layer " + layer.name + " must state a plane net exactly when it is a plane");
    for (const NetClass& entry : classes) {
        if (entry.track <= 0 || entry.clearance <= 0) throw RouteError("route: net class " + entry.name + " needs a positive track width and clearance");
        if (!entry.layers.empty() && entry.layers.size() != layers.size())
            throw RouteError("route: net class " + entry.name + " must say for every copper layer whether its tracks may lie there, or say nothing");
        if (entry.via >= vias.size()) throw RouteError("route: net class " + entry.name + " names a via kind that is not stated");
    }
    for (const ViaKind& entry : vias)
        if (entry.pad <= entry.drill || entry.drill <= 0 || entry.first > entry.last || entry.last >= layers.size())
            throw RouteError("route: via kind " + entry.name + " needs a drill, a larger pad and a layer span inside the stack");
    if (edge_clearance < 0 || hole_clearance < 0 || hole_spacing < 0) throw RouteError("route: clearances cannot be negative");
}

Nm Board::skew_of(int first, int second) const {
    Nm limit = 0;
    for (const int net : {first, second}) {
        const auto stated = pair_skew.find(nets[static_cast<std::size_t>(net)].name);
        if (stated != pair_skew.end()) limit = limit == 0 ? stated->second : std::min(limit, stated->second);
    }
    return limit;
}

std::optional<std::size_t> Board::reference_of(std::size_t layer) const {
    std::optional<std::size_t> nearest;
    Nm least = 0;
    for (const bool down : {false, true}) {
        Nm away = 0;
        for (std::size_t steps = 1; down ? layer + steps < rules.layers.size() : steps <= layer; ++steps) {
            const std::size_t other = down ? layer + steps : layer - steps;
            const Nm gap = rules.layers[down ? other - 1 : other].below;
            away += gap > 0 ? gap : 1;
            if (rules.layers[other].kind != LayerKind::plane) continue;
            if (!nearest || away < least) {
                nearest = other;
                least = away;
            }
            break;
        }
    }
    return nearest;
}

int Board::ground_under(std::size_t layer, Point at) const {
    const std::optional<std::size_t> plane = reference_of(layer);
    if (!plane) return 0;
    const Layer& under = rules.layers[*plane];
    if (under.regions.empty()) return 0;
    for (const Box& box : under.voids)
        if (at.x >= box.x0 && at.x <= box.x1 && at.y >= box.y0 && at.y <= box.y1) return 0;
    const std::optional<std::size_t> region = under.region_at(at);
    return region ? static_cast<int>(*region) + 1 : -1;
}

bool Board::void_cache_valid(const VoidCache* cache) const {
    if (!cache || cache->fixed_count != fixed.size() || cache->nets.size() != rules.layers.size()) return false;
    for (std::size_t layer = 0; layer < rules.layers.size(); ++layer)
        if (cache->nets[layer].size() != rules.layers[layer].voids.size()) return false;
    return true;
}

const Board::VoidCache* Board::ensure_void_cache() const {
    std::lock_guard<std::mutex> lock(void_cache_.mu);
    const VoidCache* existing = void_cache_.fast.load(std::memory_order_relaxed);
    if (void_cache_valid(existing)) return existing;
    auto built = std::make_shared<VoidCache>();
    built->fixed_count = fixed.size();
    built->nets.assign(rules.layers.size(), {});
    bool any_voids = false;
    for (std::size_t layer = 0; layer < rules.layers.size(); ++layer) {
        const std::vector<Box>& voids = rules.layers[layer].voids;
        if (voids.empty()) continue;
        built->nets[layer].resize(voids.size());
        any_voids = true;
    }
    if (any_voids) {
        for (const Item& item : fixed) {
            if (item.kind != ItemKind::pad) continue;
            const Box bound = item.shape.bound();
            const Point centre{(bound.x0 + bound.x1) / 2, (bound.y0 + bound.y1) / 2};
            for (std::size_t layer = 0; layer < rules.layers.size(); ++layer) {
                const std::vector<Box>& voids = rules.layers[layer].voids;
                for (std::size_t v = 0; v < voids.size(); ++v) {
                    const Box& box = voids[v];
                    if (centre.x >= box.x0 && centre.x <= box.x1 && centre.y >= box.y0 && centre.y <= box.y1)
                        built->nets[layer][v].push_back(item.net);
                }
            }
        }
        for (std::size_t layer = 0; layer < rules.layers.size(); ++layer) {
            for (std::vector<int>& vn : built->nets[layer]) {
                std::sort(vn.begin(), vn.end());
                vn.erase(std::unique(vn.begin(), vn.end()), vn.end());
            }
        }
    }
    const VoidCache* ptr = built.get();
    if (void_cache_.data) void_cache_.retired.push_back(std::move(void_cache_.data));
    void_cache_.data = std::move(built);
    void_cache_.fast.store(ptr, std::memory_order_release);
    return ptr;
}

bool Board::gap_holds(std::size_t layer, Point at, int net) const {
    const std::optional<std::size_t> plane = reference_of(layer);
    if (!plane) return false;
    const std::vector<Box>& voids = rules.layers[*plane].voids;
    if (voids.empty()) return false;
    const VoidCache* cache = void_cache_.fast.load(std::memory_order_acquire);
    if (!cache || cache->fixed_count != fixed.size() ||
        cache->nets.size() != rules.layers.size() || cache->nets[*plane].size() != voids.size()) {
        cache = ensure_void_cache();
    }
    for (std::size_t v = 0; v < voids.size(); ++v) {
        const Box& box = voids[v];
        if (at.x < box.x0 || at.x > box.x1 || at.y < box.y0 || at.y > box.y1) continue;
        const std::vector<int>& vn = cache->nets[*plane][v];
        if (std::binary_search(vn.begin(), vn.end(), net)) return true;
    }
    return false;
}

bool Board::iso_allows(const std::string& owner, int net) const {
    if (net == no_net) return false;
    const auto found = iso_allowed.find(owner);
    return found != iso_allowed.end() && std::binary_search(found->second.begin(), found->second.end(), net);
}

bool Board::routable(int net, std::size_t layer) const {
    if (rules.layers[layer].kind != LayerKind::signal) return false;
    const Net& entry = nets[static_cast<std::size_t>(net)];
    if (!entry.layers.empty() && entry.layers[layer] == 0) return false;
    const std::vector<char>& allowed = rules.classes[entry.net_class].layers;
    return allowed.empty() || allowed[layer] != 0;
}

void Board::validate() const {
    rules.validate();
    if (outline.x1 <= outline.x0 || outline.y1 <= outline.y0) throw RouteError("route: the board outline is empty");
    for (const Net& net : nets) {
        if (net.net_class >= rules.classes.size()) throw RouteError("route: net " + net.name + " names a class that is not stated");
        if (!net.layers.empty() && net.layers.size() != rules.layers.size())
            throw RouteError("route: net " + net.name + " must say for every copper layer whether its tracks may lie there, or say nothing");
    }
    for (const Item& item : fixed) {
        if (item.first > item.last || item.last >= rules.layers.size()) throw RouteError("route: " + item.owner + " lies outside the layer stack");
        if (item.net != no_net && static_cast<std::size_t>(item.net) >= nets.size()) throw RouteError("route: " + item.owner + " names a net that is not stated");
        if (item.shape.count == 0) throw RouteError("route: " + item.owner + " has no shape");
    }
    for (const BusMatchGroup& group : bus_matches) {
        if (group.tolerance <= 0) throw RouteError("route: bus match group " + group.name + " needs a positive tolerance");
        if (group.members.size() < 2) throw RouteError("route: bus match group " + group.name + " needs at least two members");
        std::set<int> seen;
        for (const std::vector<int>& member : group.members) {
            if (member.size() != 1 && member.size() != 2) throw RouteError("route: bus match group " + group.name + " member must contain 1 or 2 nets");
            for (const int net : member) {
                if (net < 0 || static_cast<std::size_t>(net) >= nets.size())
                    throw RouteError("route: bus match group " + group.name + " names a net that is not stated");
                if (!seen.insert(net).second)
                    throw RouteError("route: bus match group " + group.name + " repeats net " + nets[static_cast<std::size_t>(net)].name);
            }
            if (member.size() == 2) {
                const int first = std::min(member[0], member[1]);
                const int second = std::max(member[0], member[1]);
                if (pairs.count({first, second}) == 0)
                    throw RouteError("route: bus match group " + group.name + " names a differential member that is not in pairs");
                const NetClass& cls_a = rules.classes[nets[static_cast<std::size_t>(first)].net_class];
                const NetClass& cls_b = rules.classes[nets[static_cast<std::size_t>(second)].net_class];
                if (cls_a.pair_width <= 0 || cls_a.pair_gap <= 0 || cls_b.pair_width <= 0 || cls_b.pair_gap <= 0)
                    throw RouteError("route: bus match group " + group.name + " differential member lacks pair width and gap");
            }
        }
    }
    if (!void_cache_valid(void_cache_.fast.load(std::memory_order_acquire))) ensure_void_cache();
}

Item track(const Board& board, int net, std::size_t layer, Point from, Point to) {
    const NetClass& entry = board.rules.classes.at(board.nets.at(static_cast<std::size_t>(net)).net_class);
    const Nm half = (std::max(entry.track, board.rules.least_track) + 1) / 2;
    return {ItemKind::track, net, layer, layer, capsule(from, to, half), 0, {}};
}

Item via(const Board& board, int net, Point at) {
    const NetClass& entry = board.rules.classes.at(board.nets.at(static_cast<std::size_t>(net)).net_class);
    const ViaKind& kind = board.rules.vias.at(entry.via);
    const Nm half = kind.pad / 2;
    return {ItemKind::via, net, kind.first, kind.last, disc(at, half), kind.drill, {}};
}

bool in_own_pad(const Item& drilled, const Item& pad) {
    return drilled.kind == ItemKind::via && pad.kind == ItemKind::pad && pad.first == pad.last && drilled.net != no_net && pad.net == drilled.net && drilled.first <= pad.first &&
           pad.first <= drilled.last && touching(disc(drill_center(drilled), drilled.drill / 2), pad.shape);
}

bool straddles_own_pad(const Item& drilled, const Item& pad) {
    if (drilled.kind != ItemKind::via || pad.kind != ItemKind::pad || pad.first != pad.last || drilled.net == no_net || pad.net != drilled.net ||
        drilled.first > pad.first || pad.first > drilled.last || apart(drilled.shape, pad.shape, 0))
        return false;
    return !contains_disc(pad.shape, drilled.shape.core[0], drilled.shape.radius);
}

const char* kind_name(ItemKind kind) {
    switch (kind) {
    case ItemKind::pad: return "pad";
    case ItemKind::track: return "track";
    case ItemKind::via: return "via";
    case ItemKind::keepout: return "keepout";
    }
    return "item";
}

World::World(const Board& board) : board_(board) {
    board.validate();
    for (const NetClass& entry : board.rules.classes) reach_ = std::max(reach_, entry.clearance);
    for (const Item& item : board.fixed) reach_ = std::max({reach_, item.clearance, item.guard});
    const Nm foreign_dam = static_cast<Nm>(constants::power_via_foreign_pad_dam.value);
    reach_ = std::max({reach_, board.rules.hole_clearance, board.rules.hole_spacing, foreign_dam});
    base_reach_ = std::max({board.rules.hole_clearance, board.rules.hole_spacing, board.rules.classes.empty() ? Nm{0} : board.rules.classes.front().clearance, foreign_dam});
    grid_column_ = floor_cell(board.outline.x0 - reach_);
    grid_row_ = floor_cell(board.outline.y0 - reach_);
    grid_columns_ = floor_cell(board.outline.x1 + reach_) - grid_column_ + 1;
    grid_rows_ = floor_cell(board.outline.y1 + reach_) - grid_row_ + 1;
    grid_.assign(board.rules.layers.size() * static_cast<std::size_t>(grid_columns_ * grid_rows_), {});
    wide_cell_ = std::max(cell, reach_);
    wide_column_ = floor_step(board.outline.x0 - reach_, wide_cell_);
    wide_row_ = floor_step(board.outline.y0 - reach_, wide_cell_);
    wide_columns_ = floor_step(board.outline.x1 + reach_, wide_cell_) - wide_column_ + 1;
    wide_rows_ = floor_step(board.outline.y1 + reach_, wide_cell_) - wide_row_ + 1;
    wide_grid_.assign(board.rules.layers.size() * static_cast<std::size_t>(wide_columns_ * wide_rows_), {});
    xtalk_grid_.assign(grid_.size(), {});
    xtalk_flags_.assign(board.nets.size(), 0);
    std::vector<char> is_plane(board.nets.size(), 0);
    for (const Layer& layer : board.rules.layers)
        if (layer.kind == LayerKind::plane)
            for (std::size_t net = 0; net < board.nets.size(); ++net)
                if (layer.carries(static_cast<int>(net))) is_plane[net] = 1;
    for (std::size_t net = 0; net < board.nets.size(); ++net)
        if (board.nets[net].bound) xtalk_flags_[net] = static_cast<std::uint8_t>(1 | 2);
    for (const auto& [first, second] : board.pairs) {
        if (first >= 0 && static_cast<std::size_t>(first) < xtalk_flags_.size()) xtalk_flags_[static_cast<std::size_t>(first)] = static_cast<std::uint8_t>(1 | 2);
        if (second >= 0 && static_cast<std::size_t>(second) < xtalk_flags_.size()) xtalk_flags_[static_cast<std::size_t>(second)] = static_cast<std::uint8_t>(1 | 2);
    }
    for (const Item& item : board.fixed) {
        if (item.kind != ItemKind::pad || item.net < 0 || static_cast<std::size_t>(item.net) >= xtalk_flags_.size()) continue;
        if (is_plane[static_cast<std::size_t>(item.net)]) continue;
        const auto current = board.pin_current.find(item.owner);
        if (current != board.pin_current.end() && std::abs(current->second) >= constants::xtalk_aggressor_amps.value)
            xtalk_flags_[static_cast<std::size_t>(item.net)] = static_cast<std::uint8_t>(xtalk_flags_[static_cast<std::size_t>(item.net)] | 2);
    }
    adj_signal_.assign(board.rules.layers.size(), {});
    for (std::size_t layer = 0; layer < board.rules.layers.size(); ++layer) {
        if (board.rules.layers[layer].kind != LayerKind::signal) continue;
        if (layer > 0 && board.rules.layers[layer - 1].kind == LayerKind::signal) adj_signal_[layer].push_back(layer - 1);
        if (layer + 1 < board.rules.layers.size() && board.rules.layers[layer + 1].kind == LayerKind::signal) adj_signal_[layer].push_back(layer + 1);
    }
    std::vector<std::size_t> sensing;
    for (std::size_t id = 0; id < board.fixed.size(); ++id) {
        const Item& item = board.fixed[id];
        if (item.owner == planned_sense || (item.kind == ItemKind::pad && board.taps.count(item.owner) != 0)) sensing.push_back(id);
    }
    std::vector<std::size_t> group(sensing.size());
    std::iota(group.begin(), group.end(), std::size_t{0});
    const auto root = [&](std::size_t node) {
        while (group[node] != node) node = group[node] = group[group[node]];
        return node;
    };
    for (std::size_t a = 0; a < sensing.size(); ++a)
        for (std::size_t b = a + 1; b < sensing.size(); ++b) {
            const Item& one = board.fixed[sensing[a]];
            const Item& other = board.fixed[sensing[b]];
            if (one.net == other.net && one.first <= other.last && other.first <= one.last && touching(one.shape, other.shape)) group[root(a)] = root(b);
        }
    std::map<std::size_t, std::string> pin_of;
    for (std::size_t index = 0; index < sensing.size(); ++index)
        if (board.fixed[sensing[index]].kind == ItemKind::pad) pin_of[root(index)] = board.fixed[sensing[index]].owner;
    std::map<std::size_t, std::string> sensed_by;
    for (std::size_t index = 0; index < sensing.size(); ++index) {
        if (board.fixed[sensing[index]].owner != planned_sense) continue;
        const auto pin = pin_of.find(root(index));
        if (pin == pin_of.end()) throw RouteError("route: planned sense copper of " + board.nets[static_cast<std::size_t>(board.fixed[sensing[index]].net)].name + " touches no sense pin");
        sensed_by[sensing[index]] = pin->second;
    }
    for (std::size_t id = 0; id < board.fixed.size(); ++id) {
        Item item = board.fixed[id];
        item.sense = item.sense || (item.kind == ItemKind::pad && board.taps.count(item.owner) != 0);
        const auto pin = sensed_by.find(id);
        if (pin != sensed_by.end()) {
            item.sense = true;
            item.owner = pin->second;
        }
        add(item);
    }
    fixed_ = items_.size();
    journal_.clear();
    if (!board.taps.empty()) {
        std::unordered_map<std::string, std::vector<std::size_t>> tap_targets;
        for (const auto& [sense_owner, tap_owner] : board.taps) tap_targets[tap_owner];
        for (std::size_t id = 0; id < fixed_; ++id) {
            const Item& item = items_[id];
            if (item.kind != ItemKind::pad) continue;
            const auto found = tap_targets.find(item.owner);
            if (found != tap_targets.end()) found->second.push_back(id);
        }
        for (const auto& [sense_owner, tap_owner] : board.taps) {
            const auto found = tap_targets.find(tap_owner);
            if (found != tap_targets.end() && !found->second.empty()) tap_pads_[sense_owner] = found->second;
        }
    }
    std::vector<char> has_smd(board.rules.layers.size(), 0);
    for (std::size_t id = 0; id < fixed_; ++id) {
        const Item& item = items_[id];
        if (item.kind == ItemKind::pad && item.first == item.last) has_smd[item.first] = 1;
    }
    std::vector<std::int32_t> smd_slot(board.rules.layers.size(), -1);
    for (std::size_t layer = 0; layer < board.rules.layers.size(); ++layer) {
        if (!has_smd[layer]) continue;
        smd_slot[layer] = static_cast<std::int32_t>(smd_layers_.size());
        smd_layers_.push_back(layer);
    }
    if (!smd_layers_.empty()) {
        const std::size_t stride = static_cast<std::size_t>(grid_columns_ * grid_rows_);
        smd_pad_grid_.assign(smd_layers_.size() * stride, {});
        custom_pad_part_grid_.assign(smd_layers_.size() * stride, {});
        for (std::size_t id = 0; id < fixed_; ++id) {
            const Item& item = items_[id];
            if (item.kind != ItemKind::pad || item.first != item.last) continue;
            const std::size_t base = static_cast<std::size_t>(smd_slot[item.first]) * stride;
            const Box bound = item.shape.bound();
            const Nm low_col = std::clamp<Nm>(floor_cell(bound.x0) - grid_column_, 0, grid_columns_ - 1);
            const Nm high_col = std::clamp<Nm>(floor_cell(bound.x1) - grid_column_, 0, grid_columns_ - 1);
            const Nm low_row = std::clamp<Nm>(floor_cell(bound.y0) - grid_row_, 0, grid_rows_ - 1);
            const Nm high_row = std::clamp<Nm>(floor_cell(bound.y1) - grid_row_, 0, grid_rows_ - 1);
            for (Nm col = low_col; col <= high_col; ++col)
                for (Nm row = low_row; row <= high_row; ++row)
                    smd_pad_grid_[base + static_cast<std::size_t>(col * grid_rows_ + row)].push_back(id);
        }
        for (std::size_t p_idx = 0; p_idx < board.custom_pad_parts.size(); ++p_idx) {
            const CustomPadPart& part = board.custom_pad_parts[p_idx];
            if (part.layer >= smd_slot.size() || smd_slot[part.layer] < 0) continue;
            const std::size_t base = static_cast<std::size_t>(smd_slot[part.layer]) * stride;
            const Box bound = part.shape.bound();
            const Nm low_col = std::clamp<Nm>(floor_cell(bound.x0) - grid_column_, 0, grid_columns_ - 1);
            const Nm high_col = std::clamp<Nm>(floor_cell(bound.x1) - grid_column_, 0, grid_columns_ - 1);
            const Nm low_row = std::clamp<Nm>(floor_cell(bound.y0) - grid_row_, 0, grid_rows_ - 1);
            const Nm high_row = std::clamp<Nm>(floor_cell(bound.y1) - grid_row_, 0, grid_rows_ - 1);
            for (Nm col = low_col; col <= high_col; ++col)
                for (Nm row = low_row; row <= high_row; ++row)
                    custom_pad_part_grid_[base + static_cast<std::size_t>(col * grid_rows_ + row)].push_back(p_idx);
        }
    }
    for (const Layer& layer : board.rules.layers) planes_.emplace_back(layer, board.outline);
    ref_layer_.resize(board.rules.layers.size());
    void_allows_net_.resize(board.rules.layers.size());
    for (std::size_t layer = 0; layer < board.rules.layers.size(); ++layer) {
        ref_layer_[layer] = board.reference_of(layer);
        const std::vector<Box>& voids = board.rules.layers[layer].voids;
        if (voids.empty()) continue;
        void_allows_net_[layer].resize(voids.size());
        for (const Item& item : board.fixed) {
            if (item.kind != ItemKind::pad) continue;
            const Box bound = item.shape.bound();
            const Point centre{(bound.x0 + bound.x1) / 2, (bound.y0 + bound.y1) / 2};
            for (std::size_t v = 0; v < voids.size(); ++v) {
                const Box& box = voids[v];
                if (centre.x >= box.x0 && centre.x <= box.x1 && centre.y >= box.y0 && centre.y <= box.y1)
                    void_allows_net_[layer][v].push_back(item.net);
            }
        }
        for (std::vector<int>& allowed : void_allows_net_[layer]) {
            std::sort(allowed.begin(), allowed.end());
            allowed.erase(std::unique(allowed.begin(), allowed.end()), allowed.end());
        }
    }
}

template <typename Visit> void World::each_bucket(std::size_t first, std::size_t last, Box box, const Visit& visit) const {
    const Nm low_column = std::clamp<Nm>(floor_cell(box.x0) - grid_column_, 0, grid_columns_ - 1), high_column = std::clamp<Nm>(floor_cell(box.x1) - grid_column_, 0, grid_columns_ - 1);
    const Nm low_row = std::clamp<Nm>(floor_cell(box.y0) - grid_row_, 0, grid_rows_ - 1), high_row = std::clamp<Nm>(floor_cell(box.y1) - grid_row_, 0, grid_rows_ - 1);
    for (std::size_t layer = first; layer <= last; ++layer)
        for (Nm column = low_column; column <= high_column; ++column)
            for (Nm row = low_row; row <= high_row; ++row) visit(static_cast<std::size_t>((static_cast<Nm>(layer) * grid_columns_ + column) * grid_rows_ + row));
}

template <typename Visit> void World::each_wide_bucket(std::size_t first, std::size_t last, Box box, const Visit& visit) const {
    const Nm low_column = std::clamp<Nm>(floor_step(box.x0, wide_cell_) - wide_column_, 0, wide_columns_ - 1);
    const Nm high_column = std::clamp<Nm>(floor_step(box.x1, wide_cell_) - wide_column_, 0, wide_columns_ - 1);
    const Nm low_row = std::clamp<Nm>(floor_step(box.y0, wide_cell_) - wide_row_, 0, wide_rows_ - 1);
    const Nm high_row = std::clamp<Nm>(floor_step(box.y1, wide_cell_) - wide_row_, 0, wide_rows_ - 1);
    for (std::size_t layer = first; layer <= last; ++layer)
        for (Nm column = low_column; column <= high_column; ++column)
            for (Nm row = low_row; row <= high_row; ++row) visit(static_cast<std::size_t>((static_cast<Nm>(layer) * wide_columns_ + column) * wide_rows_ + row));
}

Nm World::own_reach(const Item& item) const {
    const Nm class_gap = item.net == no_net ? Nm{0} : board_.rules.classes[board_.nets[static_cast<std::size_t>(item.net)].net_class].clearance;
    return std::max({item.clearance, item.guard, class_gap});
}

void World::index(std::size_t id, bool insert) {
    const Item& item = items_[id];
    if (item.kind == ItemKind::track && item.net >= 0 && static_cast<std::size_t>(item.net) < xtalk_flags_.size() &&
        (xtalk_flags_[static_cast<std::size_t>(item.net)] != 0 || item.sense)) {
        each_bucket(item.first, item.last, item.shape.bound(), [&](std::size_t slot) {
            std::vector<std::size_t>& bucket = xtalk_grid_[slot];
            if (insert) bucket.push_back(id);
            else bucket.erase(std::remove(bucket.begin(), bucket.end(), id), bucket.end());
        });
    }
    if (own_reach(item) > base_reach_) {
        if (insert) ++wide_count_;
        else --wide_count_;
        each_wide_bucket(item.first, item.last, reaches_[id].box, [&](std::size_t slot) {
            std::vector<std::size_t>& bucket = wide_grid_[slot];
            if (insert) bucket.push_back(id);
            else bucket.erase(std::remove(bucket.begin(), bucket.end(), id), bucket.end());
        });
        return;
    }
    each_bucket(item.first, item.last, item.shape.bound(), [&](std::size_t slot) {
        std::vector<std::size_t>& bucket = grid_[slot];
        if (insert) bucket.push_back(id);
        else bucket.erase(std::remove(bucket.begin(), bucket.end(), id), bucket.end());
    });
}

bool World::kept_apart(const Item& candidate, const Item& other) const {
    if (!candidate.sense && !other.sense) return false;
    if (candidate.sense && other.sense) return candidate.owner != other.owner;
    const Item& sensing = candidate.sense ? candidate : other;
    const Item& met = candidate.sense ? other : candidate;
    if (met.kind != ItemKind::pad) return true;
    if (met.owner == sensing.owner) return false;
    const auto tap = board_.taps.find(sensing.owner);
    return tap == board_.taps.end() || tap->second != met.owner;
}

bool World::clash(const Item& candidate, const Item& other) const {
    if (candidate.kind == ItemKind::keepout || other.kind == ItemKind::keepout) {
        if (candidate.kind == other.kind) return false;
        const Item& ko = candidate.kind == ItemKind::keepout ? candidate : other;
        const Item& cu = candidate.kind == ItemKind::keepout ? other : candidate;
        const bool inductor_sense_block = cu.sense && ko.owner.rfind("inductor_core_keepout_", 0) == 0;
        const bool inductor_opp_ref_via = cu.kind == ItemKind::via && cu.net != no_net && board_.references.count(cu.net) != 0 &&
                                          ko.owner.rfind("inductor_opp_keepout_", 0) == 0;
        if ((board_.iso_allows(ko.owner, cu.net) && !inductor_sense_block) || inductor_opp_ref_via) return false;
        return touching(candidate.shape, other.shape);
    }
    if (candidate.kind == ItemKind::via || other.kind == ItemKind::via) {
        if (!board_.rules.pad_vias && (in_own_pad(candidate, other) || in_own_pad(other, candidate))) return true;
        if (straddles_own_pad(candidate, other) || straddles_own_pad(other, candidate)) return true;
    }
    const bool same = candidate.net != no_net && candidate.net == other.net && !kept_apart(candidate, other);
    if (candidate.drill > 0 && other.drill > 0 && !(same && drill_center(candidate) == drill_center(other))) {
        const Shape first = disc(drill_center(candidate), candidate.drill / 2), second = disc(drill_center(other), other.drill / 2);
        if (!apart(first, second, board_.rules.hole_spacing)) return true;
    }
    if (same) return false;
    if (candidate.net != no_net && candidate.net == other.net && candidate.sense != other.sense) {
        const Item& sensing = candidate.sense ? candidate : other;
        const Item& met = candidate.sense ? other : candidate;
        if (sensing.kind != ItemKind::pad && met.kind != ItemKind::pad) {
            const auto it = tap_pads_.find(sensing.owner);
            if (it != tap_pads_.end()) {
                for (const std::size_t tid : it->second) {
                    const Item& tap = items_[tid];
                    if (tap.net != sensing.net) continue;
                    if (tap.first > sensing.last || sensing.first > tap.last || tap.first > met.last || met.first > tap.last) continue;
                    const bool s_hits = touching(sensing.shape, tap.shape);
                    const bool m_hits = touching(met.shape, tap.shape);
                    if (!s_hits && !m_hits) continue;
                    if (!(s_hits && m_hits) && touching(candidate.shape, other.shape)) return true;
                    const Box box = tap.shape.bound();
                    std::vector<Shape> ext_a, ext_b;
                    if (candidate.sense ? s_hits : m_hits) exterior_of_box(candidate.shape, box, ext_a);
                    else ext_a.push_back(candidate.shape);
                    if (other.sense ? s_hits : m_hits) exterior_of_box(other.shape, box, ext_b);
                    else ext_b.push_back(other.shape);
                    if (ext_a.empty() || ext_b.empty()) return false;
                    const Nm gap = board_.rules.between(candidate, other, board_.nets);
                    for (const Shape& sa : ext_a)
                        for (const Shape& sb : ext_b)
                            if (!apart(sa, sb, gap)) return true;
                    const auto drill_clashes_exterior = [&](const Item& drilled, const Item& against, const std::vector<Shape>& ext) {
                        if (drilled.drill <= 0) return false;
                        const Point c = drill_center(drilled);
                        if (c.x >= box.x0 && c.x <= box.x1 && c.y >= box.y0 && c.y <= box.y1) return false;
                        const Shape hole = disc(c, drilled.drill / 2);
                        for (const Shape& s : ext) {
                            if (against.guard > 0 && !apart(drilled.shape, s, against.guard)) return true;
                            if (!apart(hole, s, board_.rules.hole_clearance)) return true;
                        }
                        return false;
                    };
                    if (drill_clashes_exterior(candidate, other, ext_b) || drill_clashes_exterior(other, candidate, ext_a)) return true;
                    return false;
                }
            }
        }
    }
    if (candidate.drill > 0 && other.guard > 0 && !apart(candidate.shape, other.shape, other.guard)) return true;
    if (other.drill > 0 && candidate.guard > 0 && !apart(candidate.shape, other.shape, candidate.guard)) return true;
    if (!apart(candidate.shape, other.shape, board_.rules.between(candidate, other, board_.nets))) return true;
    if (candidate.drill > 0 && !apart(disc(drill_center(candidate), candidate.drill / 2), other.shape, board_.rules.hole_clearance)) return true;
    return other.drill > 0 && !apart(disc(drill_center(other), other.drill / 2), candidate.shape, board_.rules.hole_clearance);
}

template <typename Visit> void World::each_near(const Item& candidate, const Visit& visit) const {
    const Box bound = candidate.shape.bound();
    const Nm span = std::max(base_reach_, own_reach(candidate));
    const Box near = reach_box(candidate, span + 1);
    const Nm low_column = std::clamp<Nm>(floor_cell(bound.x0 - span) - grid_column_, 0, grid_columns_ - 1), high_column = std::clamp<Nm>(floor_cell(bound.x1 + span) - grid_column_, 0, grid_columns_ - 1);
    const Nm low_row = std::clamp<Nm>(floor_cell(bound.y0 - span) - grid_row_, 0, grid_rows_ - 1), high_row = std::clamp<Nm>(floor_cell(bound.y1 + span) - grid_row_, 0, grid_rows_ - 1);
    for (std::size_t layer = candidate.first; layer <= candidate.last; ++layer)
        for (Nm column = low_column; column <= high_column; ++column)
            for (Nm row = low_row; row <= high_row; ++row)
                for (const std::size_t id : grid_[static_cast<std::size_t>((static_cast<Nm>(layer) * grid_columns_ + column) * grid_rows_ + row)]) {
                    const Reach& seat = reaches_[id];
                    if (std::max(candidate.first, seat.layer) != layer || std::max(low_column, seat.column) != column || std::max(low_row, seat.row) != row) continue;
                    if (live_[id] && within_reach(near, seat.box) && !visit(id)) return;
                }
    if (wide_count_ > 0) {
        const Nm w_low_col = std::clamp<Nm>(floor_step(near.x0, wide_cell_) - wide_column_, 0, wide_columns_ - 1);
        const Nm w_high_col = std::clamp<Nm>(floor_step(near.x1, wide_cell_) - wide_column_, 0, wide_columns_ - 1);
        const Nm w_low_row = std::clamp<Nm>(floor_step(near.y0, wide_cell_) - wide_row_, 0, wide_rows_ - 1);
        const Nm w_high_row = std::clamp<Nm>(floor_step(near.y1, wide_cell_) - wide_row_, 0, wide_rows_ - 1);
        for (std::size_t layer = candidate.first; layer <= candidate.last; ++layer)
            for (Nm column = w_low_col; column <= w_high_col; ++column)
                for (Nm row = w_low_row; row <= w_high_row; ++row)
                    for (const std::size_t id : wide_grid_[static_cast<std::size_t>((static_cast<Nm>(layer) * wide_columns_ + column) * wide_rows_ + row)]) {
                        const Reach& seat = reaches_[id];
                        if (std::max(candidate.first, seat.layer) != layer || std::max(w_low_col, seat.column) != column || std::max(w_low_row, seat.row) != row) continue;
                        if (live_[id] && within_reach(near, seat.box) && !visit(id)) return;
                    }
    }
}

void World::conflicts_into(const Item& candidate, std::vector<std::size_t>& out, int ignore_net) const {
    out.clear();
    each_near(candidate, [&](std::size_t id) {
        if (ignore_net != no_net && items_[id].net == ignore_net) return true;
        if (clash(candidate, items_[id])) out.push_back(id);
        return true;
    });
    if (out.size() > 1) std::sort(out.begin(), out.end());
}

bool World::first_conflict_ignoring(const Item& candidate, int ignore_net, std::size_t* first_blocker) const {
    bool hit = false;
    each_near(candidate, [&](std::size_t id) {
        if (ignore_net != no_net && items_[id].net == ignore_net) return true;
        if (clash(candidate, items_[id])) {
            if (first_blocker != nullptr) *first_blocker = id;
            hit = true;
            return false;
        }
        return true;
    });
    return hit;
}

bool World::first_conflict_ignoring(const Item& candidate, const std::vector<std::size_t>& ignored, std::size_t* first_blocker) const {
    bool hit = false;
    each_near(candidate, [&](std::size_t id) {
        if (!ignored.empty() && std::find(ignored.begin(), ignored.end(), id) != ignored.end()) return true;
        if (clash(candidate, items_[id])) {
            if (first_blocker != nullptr) *first_blocker = id;
            hit = true;
            return false;
        }
        return true;
    });
    return hit;
}

std::vector<std::size_t> World::conflicts(const Item& candidate) const {
    std::vector<std::size_t> found;
    conflicts_into(candidate, found, no_net);
    return found;
}

std::vector<std::size_t> World::meeting(const Item& candidate) const {
    std::vector<std::size_t> found;
    each_meeting(candidate, [&](std::size_t id) { found.push_back(id); });
    if (found.size() > 1) std::sort(found.begin(), found.end());
    return found;
}

std::optional<std::size_t> World::ref_layer(std::size_t layer) const {
    return layer < ref_layer_.size() ? ref_layer_[layer] : std::nullopt;
}

int World::ground_under(std::size_t layer, Point at) const {
    if (layer >= ref_layer_.size() || !ref_layer_[layer]) return 0;
    const std::size_t plane = *ref_layer_[layer];
    const Layer& under = board_.rules.layers[plane];
    if (under.regions.empty()) return 0;
    for (const Box& box : under.voids)
        if (at.x >= box.x0 && at.x <= box.x1 && at.y >= box.y0 && at.y <= box.y1) return 0;
    const std::optional<std::size_t> region = under.pour_at(at, &planes_[plane]);
    return region ? static_cast<int>(*region) + 1 : -1;
}

bool World::plane_box_uniform(std::size_t layer, Box box, int region_id) const {
    if (layer >= ref_layer_.size() || !ref_layer_[layer]) return region_id == 0;
    const std::size_t plane = *ref_layer_[layer];
    const Layer& under = board_.rules.layers[plane];
    if (under.regions.empty()) return region_id == 0;
    if (region_id <= 0 || box.x0 > box.x1 || box.y0 > box.y1) return false;
    for (const Box& v : under.voids)
        if (!(box.x1 < v.x0 || box.x0 > v.x1 || box.y1 < v.y0 || box.y0 > v.y1)) return false;
    return planes_[plane].uniform_region(under, box, static_cast<std::int32_t>(region_id - 1));
}

bool World::gap_holds(std::size_t layer, Point at, int net) const {
    if (layer >= ref_layer_.size() || !ref_layer_[layer]) return false;
    const std::size_t plane = *ref_layer_[layer];
    const std::vector<Box>& voids = board_.rules.layers[plane].voids;
    for (std::size_t v = 0; v < voids.size(); ++v) {
        const Box& box = voids[v];
        if (at.x < box.x0 || at.x > box.x1 || at.y < box.y0 || at.y > box.y1) continue;
        const std::vector<int>& allowed = void_allows_net_[plane][v];
        if (std::binary_search(allowed.begin(), allowed.end(), net)) return true;
    }
    return false;
}

int World::ref_net_at(std::size_t layer, Point at) const {
    if (layer >= ref_layer_.size() || !ref_layer_[layer]) return no_net;
    const std::size_t plane = *ref_layer_[layer];
    return board_.rules.layers[plane].net_at(at, &planes_[plane]);
}

std::optional<Conflict> World::conflict(const Item& candidate) const {
    if (candidate.kind != ItemKind::keepout && !within(candidate.shape, board_.outline, board_.rules.edge_clearance)) return Conflict{0, true};
    std::optional<std::size_t> least;
    each_near(candidate, [&](std::size_t id) {
        if ((!least || id < *least) && clash(candidate, items_[id])) least = id;
        return true;
    });
    if (!least) return std::nullopt;
    return Conflict{*least, false};
}

bool World::clear_of(const Item& candidate) const {
    bool clear = true;
    each_near(candidate, [&](std::size_t id) {
        clear = !clash(candidate, items_[id]);
        return clear;
    });
    return clear;
}

bool World::has_pad_mask_dam(const Item& drilled, Nm dam, Nm vip_inset) const {
    if (drilled.kind != ItemKind::via || drilled.net == no_net || dam <= 0 || smd_layers_.empty()) return true;
    const Nm general_dam = static_cast<Nm>(constants::via_foreign_pad_dam.value);
    const Nm power_dam = static_cast<Nm>(constants::power_via_foreign_pad_dam.value);
    const Box box = layout::grown(drilled.shape.bound(), std::max({dam, general_dam, power_dam}) + 1);
    const bool drilled_power = wide_power_item(board_.rules, board_.nets, drilled);
    const Nm low_column = std::clamp<Nm>(floor_cell(box.x0) - grid_column_, 0, grid_columns_ - 1);
    const Nm high_column = std::clamp<Nm>(floor_cell(box.x1) - grid_column_, 0, grid_columns_ - 1);
    const Nm low_row = std::clamp<Nm>(floor_cell(box.y0) - grid_row_, 0, grid_rows_ - 1);
    const Nm high_row = std::clamp<Nm>(floor_cell(box.y1) - grid_row_, 0, grid_rows_ - 1);
    const std::size_t stride = static_cast<std::size_t>(grid_columns_ * grid_rows_);
    for (std::size_t idx = 0; idx < smd_layers_.size(); ++idx) {
        const std::size_t layer = smd_layers_[idx];
        if (layer < drilled.first || layer > drilled.last) continue;
        const std::size_t base = idx * stride;
        for (Nm column = low_column; column <= high_column; ++column)
            for (Nm row = low_row; row <= high_row; ++row) {
                const std::size_t cell_idx = base + static_cast<std::size_t>(column * grid_rows_ + row);
                for (const std::size_t id : smd_pad_grid_[cell_idx]) {
                    const Item& other = items_[id];
                    if (other.net != drilled.net) {
                        if (other.net == no_net) continue;
                        const Nm foreign_dam = (drilled_power || wide_power_item(board_.rules, board_.nets, other)) ? std::max(dam, power_dam) : std::max(dam, general_dam);
                        if (!apart(drilled.shape, other.shape, foreign_dam)) return false;
                        continue;
                    }
                    const Shape dam_shape = mask_dam_shape(other.shape);
                    if (!within_reach(box, dam_shape.bound())) continue;
                    if (!apart(drilled.shape, dam_shape, dam) && !contains_disc(other.shape, drilled.shape.core[0], drilled.shape.radius + vip_inset)) return false;
                }
                for (const std::size_t p_idx : custom_pad_part_grid_[cell_idx]) {
                    const CustomPadPart& part = board_.custom_pad_parts[p_idx];
                    if (part.net != drilled.net || !within_reach(box, part.shape.bound())) continue;
                    const Item& parent = items_[part.pad_id];
                    if (!contains_disc(parent.shape, drilled.shape.core[0], drilled.shape.radius + vip_inset) &&
                        !apart(drilled.shape, part.shape, dam) &&
                        !contains_disc(part.shape, drilled.shape.core[0], drilled.shape.radius + vip_inset))
                        return false;
                }
            }
    }
    return true;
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

bool World::guard_quiet(const Item& drilled) const { return guard().quiet(drilled); }

bool World::pours_admit(const Item& drilled) const {
    if (drilled.kind == ItemKind::via && !via_connects_plane(drilled)) return false;
    if (!guard().admits(drilled)) return false;
    return split_pours_admit(drilled);
}

bool World::pours_admit_group(const std::vector<Item>& holes) const {
    if (holes.empty()) return true;
    for (const Item& hole : holes)
        if (hole.kind == ItemKind::via && !via_connects_plane(hole)) return false;
    if (!guard().admits_group(holes)) return false;
    for (const Item& hole : holes)
        if (!split_pours_admit(hole)) return false;
    return true;
}

bool World::pours_hold_added(const std::vector<Item>& added_vias) const {
    if (added_vias.empty()) return true;
    for (const Item& via_item : added_vias)
        if (via_item.kind == ItemKind::via && !via_connects_plane(via_item)) return false;
    if (!guard().holds_added(added_vias)) return false;
    for (const Item& via_item : added_vias)
        if (!split_pours_admit(via_item)) return false;
    return true;
}

bool World::pour_holds(int net) const { return guard().holds(net); }

std::vector<std::size_t> World::pour_pierce_blockers(const Item& drilled, std::size_t soft_from, const std::vector<std::size_t>& firm) const {
    if (!guard_) return {};
    return guard_->piercing_blockers(drilled, soft_from, firm);
}

std::vector<SaturatedPourPin> World::saturated_pour_pins(const Item& drilled) const {
    if (!guard_) return {};
    return guard_->saturated_pins(drilled);
}

void World::verify_guard() const { guard().verify_caches(true); }

bool World::pierces_safely(const Item& drilled) const {
    return pours_admit(drilled);
}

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

bool World::split_pours_admit(const Item& drilled) const {
    if (drilled.kind == ItemKind::keepout || (drilled.drill == 0 && drilled.first == drilled.last)) return true;
    static const std::vector<std::pair<double, double>> ring = [] {
        const std::size_t count = static_cast<std::size_t>(constants::ring_points.value);
        std::vector<std::pair<double, double>> out;
        for (std::size_t index = 0; index < count; ++index) {
            const double turn = std::acos(-1.0) * 2 * static_cast<double>(index) / static_cast<double>(count);
            out.emplace_back(std::cos(turn), std::sin(turn));
        }
        return out;
    }();
    const Point at = drill_center(drilled);
    const Box dbox = drilled.shape.bound();
    const Nm dr = drilled.shape.count == 1
                      ? drilled.shape.radius
                      : static_cast<Nm>(std::ceil(std::hypot(static_cast<double>(dbox.x1 - dbox.x0), static_cast<double>(dbox.y1 - dbox.y0)) / 2.0));
    const auto in_outline = [&](Point p) {
        return p.x >= board_.outline.x0 && p.x <= board_.outline.x1 && p.y >= board_.outline.y0 && p.y <= board_.outline.y1;
    };
    const PourGuard& pg = guard();
    ensure_split_guard_cache(pg);
    for (std::size_t layer = drilled.first; layer <= drilled.last; ++layer) {
        const Layer& on = board_.rules.layers[layer];
        if (on.kind != LayerKind::plane || on.regions.empty()) continue;
        if (on.regions.size() == 1 && board_.references.count(on.regions[0].net) != 0) continue;
        const std::vector<UnguardedBox>& uboxes = unguarded_boxes_[layer];
        if (uboxes.empty()) continue;
        const std::vector<std::uint8_t>& uflags = unguarded_region_flags_[layer];
        bool has_unguarded = false;
        Nm gap = 0, least = 0;
        for (const UnguardedBox& ub : uboxes) {
            const Region& region = on.regions[ub.region];
            if (region.net == drilled.net) continue;
            has_unguarded = true;
            gap = std::max(gap, region.clearance);
            least = std::max(least, region.least);
        }
        if (!has_unguarded) continue;
        const Nm reach = gap + least / 2;
        const Nm margin = least / 2;
        const Nm far = dr + reach + static_cast<Nm>(constants::island_cell.value);
        const Box around{at.x - far - margin, at.y - far - margin, at.x + far + margin, at.y + far + margin};
        bool overlaps_unguarded = false;
        for (const UnguardedBox& ub : uboxes) {
            if (on.regions[ub.region].net == drilled.net) continue;
            if (within_reach(around, ub.box)) {
                overlaps_unguarded = true;
                break;
            }
        }
        if (!overlaps_unguarded) continue;
        const PlaneGrid* grid = &planes_[layer];
        const bool no_void = std::none_of(on.voids.begin(), on.voids.end(), [&](const Box& box) {
            return box.x0 <= around.x1 && around.x0 <= box.x1 && box.y0 <= around.y1 && around.y0 <= box.y1;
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
        std::vector<std::int32_t> held(ring.size(), no_net);
        for (std::size_t index = 0; index < ring.size(); ++index) {
            const Point point{at.x + static_cast<Nm>(std::llround(static_cast<double>(far) * ring[index].first)),
                              at.y + static_cast<Nm>(std::llround(static_cast<double>(far) * ring[index].second))};
            if (!in_outline(point)) continue;
            bool in_void = false;
            for (const Box& box : on.voids)
                if (point.x >= box.x0 && point.x <= box.x1 && point.y >= box.y0 && point.y <= box.y1) {
                    in_void = true;
                    break;
                }
            if (in_void) continue;
            const std::optional<std::size_t> region = on.pour_at(point, grid);
            if (!region) continue;
            const Region& reg = on.regions[*region];
            if (reg.net == drilled.net || uflags[*region] == 0) continue;
            const Nm rmargin = reg.least / 2;
            const Nm rreach = reg.clearance + rmargin;
            bool solid = true;
            if (rmargin > 0) {
                for (const Point by : {Point{rmargin, 0}, Point{-rmargin, 0}, Point{0, rmargin}, Point{0, -rmargin},
                                       Point{rmargin, rmargin}, Point{-rmargin, rmargin}, Point{rmargin, -rmargin}, Point{-rmargin, -rmargin}}) {
                    const Point near{point.x + by.x, point.y + by.y};
                    if (!in_outline(near) || on.net_at(near, grid) != reg.net) {
                        solid = false;
                        break;
                    }
                }
            }
            if (!solid) continue;
            for (const Item* hole : holes)
                if (hole->net != reg.net && !apart(disc(point, 0), hole->shape, rreach)) {
                    solid = false;
                    break;
                }
            if (solid) held[index] = static_cast<std::int32_t>(*region);
        }
        std::vector<char> arcs(on.regions.size(), 0);
        for (std::size_t index = 0; index < held.size(); ++index) {
            if (held[index] == no_net || held[index] == held[(index + held.size() - 1) % held.size()]) continue;
            if (++arcs[static_cast<std::size_t>(held[index])] > 1) return false;
        }
    }
    return true;
}

struct MainIslands {
    std::vector<Islands> layers;
    std::vector<std::map<int, std::size_t>> largest;
};

bool World::lands_on_main_plane(std::size_t layer, const Item& drilled) const {
    if (layer >= board_.rules.layers.size() || board_.rules.layers[layer].kind != LayerKind::plane || drilled.net == no_net) return false;
    if (!main_islands_) {
        auto built = std::make_shared<MainIslands>();
        std::vector<const Item*> fixed_drilled;
        for (const Item& item : board_.fixed)
            if (item.kind != ItemKind::keepout && (item.drill > 0 || item.first != item.last)) fixed_drilled.push_back(&item);
        built->layers.reserve(board_.rules.layers.size());
        built->largest.resize(board_.rules.layers.size());
        for (std::size_t idx = 0; idx < board_.rules.layers.size(); ++idx) {
            built->layers.emplace_back(board_, idx, fixed_drilled);
            const Islands& isl = built->layers.back();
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
    if (own_planes.empty()) return true;
    std::vector<char> signal_layers(board_.rules.layers.size(), 0);
    std::size_t signal_touched = 0;
    each_meeting(drilled, [&](std::size_t id) {
        const Item& other = items_[id];
        if (other.net != drilled.net || (other.kind == ItemKind::via && other.shape.core[0] == at)) return true;
        for (std::size_t layer = std::max(drilled.first, other.first); layer <= std::min(drilled.last, other.last); ++layer) {
            if (board_.rules.layers[layer].kind != LayerKind::signal || signal_layers[layer] != 0) continue;
            signal_layers[layer] = 1;
            if (++signal_touched >= 2) return false;
        }
        return true;
    });
    if (signal_touched >= 2) return true;
    const Nm step_cell = static_cast<Nm>(constants::island_cell.value);
    const Nm win_r = static_cast<Nm>(constants::pinch_window_reach.value);
    const Nm half = (win_r + step_cell - 1) / step_cell;
    const Nm side = 2 * half + 1;
    const Nm x0 = at.x - half * step_cell;
    const Nm y0 = at.y - half * step_cell;
    const Box window{x0, y0, x0 + (side - 1) * step_cell, y0 + (side - 1) * step_cell};
    const std::array<std::pair<Nm, Nm>, 2 + 2> dirs{{{-1, 0}, {1, 0}, {0, -1}, {0, 1}}};
    for (const std::size_t layer : own_planes) {
        const Layer& on = board_.rules.layers[layer];
        Nm gap = 0, least = 0;
        if (on.regions.empty()) {
            least = board_.rules.least_track;
            for (const NetClass& entry : board_.rules.classes) gap = std::max(gap, entry.clearance);
        } else {
            for (const Region& region : on.regions) {
                gap = std::max(gap, region.clearance);
                least = std::max(least, region.least);
            }
        }
        const Nm reach = gap + least / 2;
        const Nm hole_pad = reach + step_cell;
        const Box scan_box{window.x0 - hole_pad, window.y0 - hole_pad, window.x1 + hole_pad, window.y1 + hole_pad};
        std::vector<const Item*> foreign_holes;
        std::optional<Box> holes_box;
        const auto scan_hole = [&](std::size_t id) {
            const Item& item = items_[id];
            if (!live_[id] || item.kind == ItemKind::keepout || item.net == drilled.net || (item.drill == 0 && item.first == item.last)) return;
            if (item.first > layer || layer > item.last) return;
            const Box hbox = layout::grown(item.shape.bound(), hole_pad);
            if (!within_reach(window, hbox)) return;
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
        const auto cell_pt = [&](Nm c, Nm r) { return Point{x0 + c * step_cell, y0 + r * step_cell}; };
        const auto in_board = [&](Point pt) {
            return pt.x >= board_.outline.x0 && pt.x <= board_.outline.x1 && pt.y >= board_.outline.y0 && pt.y <= board_.outline.y1;
        };
        const auto is_open = [&](Nm c, Nm r) {
            const Point pt = cell_pt(c, r);
            if (!in_board(pt) || on.net_at(pt, &planes_[layer]) != drilled.net) return false;
            for (const Item* hole : foreign_holes)
                if (!apart(disc(pt, 0), hole->shape, reach)) return false;
            return true;
        };
        const auto is_escape = [&](Nm c, Nm r) {
            if ((c == 0 && x0 >= board_.outline.x0) || (c == side - 1 && window.x1 <= board_.outline.x1) ||
                (r == 0 && y0 >= board_.outline.y0) || (r == side - 1 && window.y1 <= board_.outline.y1))
                return true;
            if (holes_box) {
                const Point pt = cell_pt(c, r);
                if (pt.x < holes_box->x0 || pt.x > holes_box->x1 || pt.y < holes_box->y0 || pt.y > holes_box->y1) return true;
            }
            return false;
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
        bool escaped = false;
        while (!heap.empty()) {
            std::pop_heap(heap.begin(), heap.end());
            const Node cur = heap.back();
            heap.pop_back();
            if (is_escape(cur.c, cur.r)) {
                escaped = true;
                break;
            }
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
        if (!escaped) return false;
    }
    return true;
}

std::uint8_t World::xtalk_flags(int net) const {
    return net >= 0 && static_cast<std::size_t>(net) < xtalk_flags_.size() ? xtalk_flags_[static_cast<std::size_t>(net)] : 0;
}

XtalkMask World::xtalk_axes(std::size_t layer, Point at, int net, int partner, Nm coplanar_reach, Nm broadside_reach) const {
    XtalkMask mask{};
    if (layer >= adj_signal_.size()) return mask;
    const std::uint8_t raw_self = xtalk_flags(net);
    const std::uint8_t self = raw_self != 0 ? raw_self : std::uint8_t{1};
    const auto axis_bit = [](Point a, Point b) -> std::uint8_t {
        const Nm dx = b.x - a.x, dy = b.y - a.y;
        const Nm ax = std::abs(dx), ay = std::abs(dy);
        if (ax == 0 && ay == 0) return 0;
        if (ay * 2 < ax) return std::uint8_t{1};
        if (ax * 2 < ay) return static_cast<std::uint8_t>(std::uint8_t{1} << 2);
        return (dx > 0) == (dy > 0) ? static_cast<std::uint8_t>(std::uint8_t{1} << 1) : static_cast<std::uint8_t>(std::uint8_t{1} << (1 + 2));
    };
    const auto scan_layer = [&](std::size_t target_layer, Nm reach, std::uint8_t& out) {
        if (reach <= 0) return;
        const Shape probe = disc(at, 0);
        each_bucket(target_layer, target_layer, {at.x - reach, at.y - reach, at.x + reach, at.y + reach}, [&](std::size_t slot) {
            for (const std::size_t id : xtalk_grid_[slot]) {
                if (!live_[id]) continue;
                const Item& item = items_[id];
                if (item.net == net || item.net == partner || item.shape.count < 2) continue;
                const std::uint8_t other = xtalk_flags(item.net);
                const bool victim_vs_aggressor = ((self & 1) != 0 && (other & 2) != 0) || ((self & 2) != 0 && ((other & 1) != 0 || item.sense));
                if (!victim_vs_aggressor) continue;
                if (!apart(probe, item.shape, reach)) out = static_cast<std::uint8_t>(out | axis_bit(item.shape.core[0], item.shape.core[1]));
            }
        });
    };
    scan_layer(layer, coplanar_reach, mask.coplanar);
    for (const std::size_t adj : adj_signal_[layer]) scan_layer(adj, broadside_reach, mask.broadside);
    return mask;
}

std::size_t World::add(const Item& item) {
    items_.push_back(item);
    live_.push_back(1);
    const Box bound = item.shape.bound();
    const Nm own = own_reach(item);
    const Box rbox = reach_box(item, own);
    const bool is_wide = own > base_reach_;
    const Nm col = is_wide ? std::clamp<Nm>(floor_step(rbox.x0, wide_cell_) - wide_column_, 0, wide_columns_ - 1)
                           : std::clamp<Nm>(floor_cell(bound.x0) - grid_column_, 0, grid_columns_ - 1);
    const Nm row = is_wide ? std::clamp<Nm>(floor_step(rbox.y0, wide_cell_) - wide_row_, 0, wide_rows_ - 1)
                           : std::clamp<Nm>(floor_cell(bound.y0) - grid_row_, 0, grid_rows_ - 1);
    reaches_.push_back({rbox, col, row, item.first});
    index(items_.size() - 1, true);
    journal_.emplace_back(items_.size() - 1, true);
    ++changes_;
    if (item_affects_holes(item)) ++hole_changes_;
    return items_.size() - 1;
}

void World::remove(std::size_t id) {
    if (id < fixed_) throw RouteError("route: fixed copper cannot be removed");
    if (!live_.at(id)) return;
    index(id, false);
    live_[id] = 0;
    journal_.emplace_back(id, false);
    ++changes_;
    if (item_affects_holes(items_[id])) ++hole_changes_;
}

void World::rollback(std::size_t mark) {
    while (journal_.size() > mark) {
        const auto [id, added] = journal_.back();
        journal_.pop_back();
        ++changes_;
        if (item_affects_holes(items_[id])) ++hole_changes_;
        if (added) {
            index(id, false);
            live_[id] = 0;
        } else {
            index(id, true);
            live_[id] = 1;
        }
    }
}

std::vector<Item> World::routed() const {
    std::vector<Item> out;
    for (std::size_t id = fixed_; id < items_.size(); ++id)
        if (live_[id]) out.push_back(items_[id]);
    return out;
}

}
