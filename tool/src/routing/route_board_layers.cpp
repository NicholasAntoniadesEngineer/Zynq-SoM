#include "route_board_internal.hpp"

#include <algorithm>
#include <array>

namespace schgen::route {
namespace {

constexpr std::int32_t unseen = -3, crossed = -2, bare = -1;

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

__int128 doubled_area(const std::vector<Point>& outline) {
    __int128 sum = 0;
    for (std::size_t index = 0, last = outline.size() - 1; index < outline.size(); last = index++)
        sum += static_cast<__int128>(outline[last].x) * outline[index].y - static_cast<__int128>(outline[index].x) * outline[last].y;
    return sum < 0 ? -sum : sum;
}

}

Nm Rules::clearance(std::size_t first, std::size_t second) const {
    return std::max(classes.at(first).clearance, classes.at(second).clearance);
}

Nm Rules::between(const Item& first, const Item& second, const std::vector<Net>& nets) const {
    const auto class_of = [&](const Item& item) {
        return item.net == no_net ? std::size_t{0} : nets[static_cast<std::size_t>(item.net)].net_class;
    };
    Nm gap = std::max({clearance(class_of(first), class_of(second)), first.clearance, second.clearance});
    const bool via_pad = (first.kind == ItemKind::via && second.kind == ItemKind::pad) ||
                         (first.kind == ItemKind::pad && second.kind == ItemKind::via);
    if (via_pad && first.net != second.net) {
        const bool power = board_detail::wide_power_item(*this, nets, first) || board_detail::wide_power_item(*this, nets, second);
        gap = std::max(gap, static_cast<Nm>(power ? constants::power_via_foreign_pad_dam.value : constants::via_foreign_pad_dam.value));
    }
    return gap;
}

void Rules::validate() const {
    if (layers.empty() || layers.size() > static_cast<std::size_t>(constants::layer_limit.value))
        throw RouteError("route: a board states between 1 and " + std::to_string(static_cast<int>(constants::layer_limit.value)) +
                         " copper layers, not " + std::to_string(layers.size()));
    if (classes.empty()) throw RouteError("route: no net class is stated");
    for (const Layer& layer : layers)
        if ((layer.kind == LayerKind::plane) != (layer.plane_net != no_net))
            throw RouteError("route: layer " + layer.name + " must state a plane net exactly when it is a plane");
    for (const NetClass& entry : classes) {
        if (entry.track <= 0 || entry.clearance <= 0)
            throw RouteError("route: net class " + entry.name + " needs a positive track width and clearance");
        if (!entry.layers.empty() && entry.layers.size() != layers.size())
            throw RouteError("route: net class " + entry.name +
                             " must say for every copper layer whether its tracks may lie there, or say nothing");
        if (entry.via >= vias.size()) throw RouteError("route: net class " + entry.name + " names a via kind that is not stated");
    }
    for (const ViaKind& entry : vias)
        if (entry.pad <= entry.drill || entry.drill <= 0 || entry.first > entry.last || entry.last >= layers.size())
            throw RouteError("route: via kind " + entry.name + " needs a drill, a larger pad and a layer span inside the stack");
    if (edge_clearance < 0 || hole_clearance < 0 || hole_spacing < 0) throw RouteError("route: clearances cannot be negative");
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

std::optional<std::size_t> Layer::pour_at(Point at, const PlaneGrid* grid) const {
    return grid ? grid->region_at(*this, at) : region_at(at);
}

int Layer::net_at(Point at, const PlaneGrid* grid) const {
    if (kind != LayerKind::plane) return no_net;
    if (board_detail::point_in_voids(at, voids)) return no_net;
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
    for (const Point by : {Point{margin, 0}, Point{-margin, 0}, Point{0, margin}, Point{0, -margin}, Point{margin, margin},
                           Point{-margin, margin}, Point{margin, -margin}, Point{-margin, -margin}}) {
        const Point near{at.x + by.x, at.y + by.y};
        if (net_at(near, grid) != net || (!regions.empty() && pour_at(near, grid) != home)) return false;
    }
    return true;
}

bool Layer::meets(int net, Point at, Nm reach, const PlaneGrid* grid) const {
    if (kind != LayerKind::plane || !carries(net)) return false;
    for (const Point by : {Point{0, 0}, Point{reach, 0}, Point{-reach, 0}, Point{0, reach}, Point{0, -reach}, Point{reach, reach},
                           Point{-reach, reach}, Point{reach, -reach}, Point{-reach, -reach}})
        if (net_at({at.x + by.x, at.y + by.y}, grid) == net) return true;
    return false;
}

PlaneGrid::PlaneGrid(const Layer& layer, Box outline) : box_(outline) {
    if (layer.kind != LayerKind::plane || layer.regions.empty() || outline.x1 <= outline.x0 || outline.y1 <= outline.y0) return;
    const Nm plane_step = static_cast<Nm>(constants::plane_cell.value);
    columns_ = (outline.x1 - outline.x0) / plane_step + 1;
    rows_ = (outline.y1 - outline.y0) / plane_step + 1;
    cells_.assign(static_cast<std::size_t>(columns_ * rows_), AtomicCell(unseen));
    const auto column_of = [&](Nm x) { return std::clamp<Nm>((x - box_.x0) / plane_step - (x < box_.x0 ? 1 : 0), 0, columns_ - 1); };
    const auto row_of = [&](Nm y) { return std::clamp<Nm>((y - box_.y0) / plane_step - (y < box_.y0 ? 1 : 0), 0, rows_ - 1); };
    bands_.resize(layer.regions.size());
    for (std::size_t which = 0; which < layer.regions.size(); ++which) {
        const Region& region = layer.regions[which];
        bands_[which].resize(static_cast<std::size_t>(rows_));
        areas_.push_back(doubled_area(region.outline));
        Box bound{0, 0, -1, -1};
        for (std::size_t index = 0, last = region.outline.size() - 1; index < region.outline.size(); last = index++) {
            const Point a = region.outline[index], b = region.outline[last];
            bound = index == 0 ? Box{std::min(a.x, b.x), std::min(a.y, b.y), std::max(a.x, b.x), std::max(a.y, b.y)}
                               : Box{std::min({bound.x0, a.x, b.x}), std::min({bound.y0, a.y, b.y}), std::max({bound.x1, a.x, b.x}),
                                     std::max({bound.y1, a.y, b.y})};
            for (Nm row = row_of(std::min(a.y, b.y)); row <= row_of(std::max(a.y, b.y)); ++row)
                bands_[which][static_cast<std::size_t>(row)].push_back(static_cast<std::uint32_t>(index));
            for (Nm column = column_of(std::min(a.x, b.x) - 1); column <= column_of(std::max(a.x, b.x) + 1); ++column)
                for (Nm row = row_of(std::min(a.y, b.y) - 1); row <= row_of(std::max(a.y, b.y) + 1); ++row)
                    cells_[static_cast<std::size_t>(row * columns_ + column)].v.store(crossed, std::memory_order_relaxed);
        }
        bounds_.push_back(bound);
    }
}

std::optional<std::size_t> PlaneGrid::exact(const Layer& layer, Point at) const {
    const Nm plane_step = static_cast<Nm>(constants::plane_cell.value);
    const auto row = static_cast<std::size_t>((at.y - box_.y0) / plane_step);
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
    const Nm plane_step = static_cast<Nm>(constants::plane_cell.value);
    if (columns_ == 0 || at.x < box_.x0 || at.y < box_.y0 || at.x >= box_.x0 + columns_ * plane_step ||
        at.y >= box_.y0 + rows_ * plane_step)
        return layer.region_at(at);
    std::atomic<std::int32_t>& cell =
        cells_[static_cast<std::size_t>((at.y - box_.y0) / plane_step * columns_ + (at.x - box_.x0) / plane_step)].v;
    std::int32_t known = cell.load(std::memory_order_relaxed);
    if (known == crossed) return exact(layer, at);
    if (known == unseen) {
        const std::optional<std::size_t> found = exact(layer, at);
        known = found ? static_cast<std::int32_t>(*found) : bare;
        cell.store(known, std::memory_order_relaxed);
    }
    if (known == bare) return std::nullopt;
    return static_cast<std::size_t>(known);
}

std::optional<std::size_t> PlaneGrid::region_at_uniform(const Layer& layer, Point at, bool& cell_uniform_out) const {
    const Nm plane_step = static_cast<Nm>(constants::plane_cell.value);
    if (columns_ == 0 || at.x < box_.x0 || at.y < box_.y0 || at.x >= box_.x0 + columns_ * plane_step ||
        at.y >= box_.y0 + rows_ * plane_step) {
        cell_uniform_out = false;
        return layer.region_at(at);
    }
    std::atomic<std::int32_t>& cell =
        cells_[static_cast<std::size_t>((at.y - box_.y0) / plane_step * columns_ + (at.x - box_.x0) / plane_step)].v;
    std::int32_t known = cell.load(std::memory_order_relaxed);
    if (known == crossed) {
        cell_uniform_out = false;
        return exact(layer, at);
    }
    if (known == unseen) {
        const std::optional<std::size_t> found = exact(layer, at);
        known = found ? static_cast<std::int32_t>(*found) : bare;
        cell.store(known, std::memory_order_relaxed);
    }
    cell_uniform_out = (known != crossed && known != bare);
    if (known == bare) return std::nullopt;
    return static_cast<std::size_t>(known);
}

bool PlaneGrid::uniform(const Layer& layer, Box box, std::int32_t* region_out) const {
    const Nm plane_step = static_cast<Nm>(constants::plane_cell.value);
    if (columns_ == 0 || box.x0 < box_.x0 || box.y0 < box_.y0 || box.x1 >= box_.x0 + columns_ * plane_step ||
        box.y1 >= box_.y0 + rows_ * plane_step)
        return false;
    std::int32_t first = unseen;
    for (Nm row = (box.y0 - box_.y0) / plane_step; row <= (box.y1 - box_.y0) / plane_step; ++row)
        for (Nm column = (box.x0 - box_.x0) / plane_step; column <= (box.x1 - box_.x0) / plane_step; ++column) {
            std::int32_t found = unseen;
            if (!cell_uniform(layer, column, row, found)) return false;
            if (first == unseen) first = found;
            else if (found != first) return false;
        }
    if (region_out != nullptr) *region_out = first;
    return true;
}

bool PlaneGrid::cell_uniform(const Layer& layer, Nm column, Nm row, std::int32_t& region_out) const {
    if (column < 0 || row < 0 || column >= columns_ || row >= rows_) return false;
    std::atomic<std::int32_t>& cell = cells_[static_cast<std::size_t>(row * columns_ + column)].v;
    std::int32_t known = cell.load(std::memory_order_relaxed);
    if (known == crossed) return false;
    if (known == unseen) {
        const Nm plane_step = static_cast<Nm>(constants::plane_cell.value);
        const std::optional<std::size_t> found =
            exact(layer, {box_.x0 + column * plane_step + plane_step / 2, box_.y0 + row * plane_step + plane_step / 2});
        known = found ? static_cast<std::int32_t>(*found) : bare;
        cell.store(known, std::memory_order_relaxed);
    }
    region_out = known;
    return true;
}

bool PlaneGrid::uniform_region(const Layer& layer, Box box, std::int32_t expected) const {
    const Nm plane_step = static_cast<Nm>(constants::plane_cell.value);
    if (columns_ == 0 || box.x0 > box.x1 || box.y0 > box.y1 || box.x0 < box_.x0 || box.y0 < box_.y0 ||
        box.x1 >= box_.x0 + columns_ * plane_step || box.y1 >= box_.y0 + rows_ * plane_step)
        return false;
    const Nm row0 = (box.y0 - box_.y0) / plane_step;
    const Nm row1 = (box.y1 - box_.y0) / plane_step;
    const Nm col0 = (box.x0 - box_.x0) / plane_step;
    const Nm col1 = (box.x1 - box_.x0) / plane_step;
    for (Nm row = row0; row <= row1; ++row)
        for (Nm column = col0; column <= col1; ++column) {
            std::int32_t found = unseen;
            if (!cell_uniform(layer, column, row, found) || found != expected) return false;
        }
    return true;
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
    return board_detail::ground_region_under(rules.layers[*plane], at, nullptr);
}

bool Board::void_cache_valid(const VoidCache* cache) const {
    if (!cache || cache->fixed_count != fixed.size() || cache->nets.size() != rules.layers.size() ||
        cache->voids.size() != rules.layers.size())
        return false;
    for (std::size_t layer = 0; layer < rules.layers.size(); ++layer) {
        if (cache->nets[layer].size() != rules.layers[layer].voids.size()) return false;
        if (cache->voids[layer] != rules.layers[layer].voids) return false;
    }
    return true;
}

const Board::VoidCache* Board::ensure_void_cache() const {
    std::lock_guard<std::mutex> lock(void_cache_.mu);
    const VoidCache* existing = void_cache_.fast.load(std::memory_order_relaxed);
    if (void_cache_valid(existing)) return existing;
    auto built = std::make_shared<VoidCache>();
    built->fixed_count = fixed.size();
    built->voids.reserve(rules.layers.size());
    for (const Layer& on : rules.layers) built->voids.push_back(on.voids);
    board_detail::populate_void_nets(*this, built->nets);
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
        cache->nets.size() != rules.layers.size() || cache->voids.size() != rules.layers.size() ||
        cache->nets[*plane].size() != voids.size() || cache->voids[*plane] != voids) {
        cache = ensure_void_cache();
    }
    return board_detail::void_net_allowed(voids, cache->nets[*plane], at, net);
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
        if (item.first > item.last || item.last >= rules.layers.size())
            throw RouteError("route: " + item.owner + " lies outside the layer stack");
        if (item.net != no_net && static_cast<std::size_t>(item.net) >= nets.size())
            throw RouteError("route: " + item.owner + " names a net that is not stated");
        if (item.shape.count == 0) throw RouteError("route: " + item.owner + " has no shape");
    }
    for (const BusMatchGroup& group : bus_matches) {
        if (group.tolerance <= 0) throw RouteError("route: bus match group " + group.name + " needs a positive tolerance");
        if (group.members.size() < 2) throw RouteError("route: bus match group " + group.name + " needs at least two members");
        std::set<int> seen;
        for (const std::vector<int>& member : group.members) {
            if (member.size() != 1 && member.size() != 2)
                throw RouteError("route: bus match group " + group.name + " member must contain 1 or 2 nets");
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
    return drilled.kind == ItemKind::via && pad.kind == ItemKind::pad && pad.first == pad.last && drilled.net != no_net &&
           pad.net == drilled.net && drilled.first <= pad.first && pad.first <= drilled.last &&
           touching(disc(drill_center(drilled), drilled.drill / 2), pad.shape);
}

bool straddles_own_pad(const Item& drilled, const Item& pad) {
    if (drilled.kind != ItemKind::via || pad.kind != ItemKind::pad || pad.first != pad.last || drilled.net == no_net ||
        pad.net != drilled.net || drilled.first > pad.first || pad.first > drilled.last || apart(drilled.shape, pad.shape, 0))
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

}
