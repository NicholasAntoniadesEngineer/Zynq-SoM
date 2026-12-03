#include "schgen/route_search.hpp"

#include "schgen/route_ampacity.hpp"
#include "schgen/route_run.hpp"

#include <algorithm>
#include <cmath>
#include <queue>
#include <unordered_map>
#include <unordered_set>

namespace schgen::route {
namespace {

constexpr int directions = 8, undirected = 8;
constexpr std::array<int, directions> step_x{1, 1, 0, -1, -1, -1, 0, 1};
constexpr std::array<int, directions> step_y{0, 1, 1, 1, 0, -1, -1, -1};
constexpr std::int64_t straight = 1000, diagonal = 1414;
constexpr int sharpest = 2;
constexpr std::int64_t greed_base = 100;
constexpr Nm neck_step = 1000, lane_cell = 1000000;

struct Cell {
    std::int64_t column = 0, row = 0;
    std::size_t layer = 0;
};

using Key = std::uint64_t;

Key cell_key(const Cell& cell) {
    const std::uint64_t bits = 26, mask = (std::uint64_t{1} << bits) - 1;
    return (static_cast<std::uint64_t>(cell.layer) << (bits + bits)) | ((static_cast<std::uint64_t>(cell.column) & mask) << bits) |
           (static_cast<std::uint64_t>(cell.row) & mask);
}

Key posed_key(const Cell& cell, int heading, int side) {
    return (cell_key(cell) * static_cast<std::uint64_t>(directions) + static_cast<std::uint64_t>(heading)) * 2 + static_cast<std::uint64_t>(side > 0 ? 1 : 0);
}

Point beside(Point at, int heading, double by) {
    const double scale = heading % 2 == 0 ? 1.0 : 1.0 / std::sqrt(2.0);
    const std::size_t way = static_cast<std::size_t>(heading);
    return {at.x + static_cast<Nm>(std::llround(-static_cast<double>(step_y[way]) * scale * by)), at.y + static_cast<Nm>(std::llround(static_cast<double>(step_x[way]) * scale * by))};
}

Key state_key(const Cell& cell, int side, int turned) {
    const std::uint64_t sided = (cell_key(cell) << 2) | static_cast<std::uint64_t>(side == 0 ? 0 : side > 0 ? 1 : 2);
    return sided * static_cast<std::uint64_t>(2 * directions) + static_cast<std::uint64_t>(turned);
}

struct Visit {
    std::int64_t cost = 0;
    Key parent = 0;
    Cell cell;
    int heading = undirected;
    bool start = false, closed = false;
    int side = 0;
    Cell hub;
    bool jumped = false;
    std::int64_t straight_steps = 0;
    bool drilled = false;
    Point first_drill, second_drill;
    std::uint64_t written = 0;
};

struct Open {
    std::int64_t estimate = 0;
    std::uint64_t serial = 0;
    Key key = 0;
    std::uint32_t order = 0;
    std::size_t event = 0;
    bool operator>(const Open& other) const {
        if (estimate != other.estimate) return estimate > other.estimate;
        return serial != other.serial ? serial > other.serial : order > other.order;
    }
};

struct Pending {
    Visit here;
    Key key = 0;
    std::uint64_t serial = 0;
    bool done = false;
};

class Search {
public:
    Search(const World& world, const SearchSetup& setup, int net, bool guarded) : world_(world), setup_(setup), net_(net), board_(world.board()) {
        const NetClass& entry = board_.rules.classes[board_.nets[static_cast<std::size_t>(net)].net_class];
        half_ = (entry.track + 1) / 2;
        needs_.assign(board_.rules.layers.size(), 0);
        halves_.assign(board_.rules.layers.size(), half_);
        for (std::size_t layer = 0; layer < board_.rules.layers.size(); ++layer) {
            if (setup.amps <= 0 || !board_.routable(net, layer)) continue;
            needs_[layer] = width_for(setup.amps, board_.rules.layers[layer].copper, layer > 0 && layer + 1 < board_.rules.layers.size());
            halves_[layer] = (std::max(entry.track, needs_[layer]) + 1) / 2;
        }
        clearance_ = entry.clearance;
        narrow_reach_ = std::max<Nm>(0, setup.neck - static_cast<Nm>(std::ceil(static_cast<double>(setup.pitch) * std::sqrt(2.0))));
        const ViaKind& kind = board_.rules.vias[entry.via];
        const std::size_t gang = setup.amps > 0 ? vias_for(setup.amps, kind.drill) : 1;
        if (gang > 1) {
            const std::size_t columns = static_cast<std::size_t>(std::ceil(std::sqrt(static_cast<double>(gang)))), rows = (gang + columns - 1) / columns;
            const double pitch = static_cast<double>(kind.drill + board_.rules.hole_spacing);
            Nm farthest = 0;
            for (std::size_t index = 0; index < gang; ++index) {
                const double across = (static_cast<double>(index % columns) - static_cast<double>(columns - 1) / 2) * pitch;
                const double down = (static_cast<double>(index / columns) - static_cast<double>(rows - 1) / 2) * pitch;
                gang_.push_back({static_cast<Nm>(std::llround(across)), static_cast<Nm>(std::llround(down))});
                farthest = std::max(farthest, static_cast<Nm>(std::ceil(std::hypot(across, down))));
            }
            gang_reach_ = farthest + kind.pad / 2;
            gang_drill_ = 2 * farthest + kind.drill;
        }
        for (const std::size_t id : setup.shun)
            if (world_.present(id)) shunned_.push_back(id);
        bound_ = board_.nets[static_cast<std::size_t>(net)].bound;
        const Nm reach = half_ + entry.clearance;
        sag_ = guarded ? setup.pitch * setup.pitch / (4 * std::max<Nm>(reach, 1)) + 1 : 0;
        greed_ = static_cast<std::int64_t>(setup.greed * static_cast<double>(greed_base));
        index_lanes();
        cross_ = static_cast<Nm>(constants::cross_length.value) * straight / setup.pitch;
        ride_ = static_cast<Nm>(constants::ride_length.value) * straight / setup.pitch;
        way_ = setup.guide == nullptr ? nullptr : setup.guide->way_of(net);
        turn_ = setup.turn * straight / setup.pitch;
        via_ = setup.via * straight / setup.pitch;
    }

    void neck_at(const Item& pad) {
        const Box bound = pad.shape.bound();
        const Point centre{(bound.x0 + bound.x1) / 2, (bound.y0 + bound.y1) / 2};
        const auto fits = [&](Nm width) {
            Item probe = own({ItemKind::track, net_, pad.first, pad.first, disc(centre, width / 2), 0, {}, 0});
            for (std::size_t layer = pad.first; layer <= pad.last; ++layer) {
                if (board_.rules.layers[layer].kind == LayerKind::plane) continue;
                probe.first = probe.last = layer;
                if (world_.clear_of(probe)) return true;
            }
            return false;
        };
        const Nm least = std::min(bound.x1 - bound.x0, bound.y1 - bound.y0);
        Nm wide = std::min(2 * halves_[pad.first], least), narrow = board_.rules.least_track;
        if (setup_.narrowest) wide = narrow;
        if (wide >= 2 * halves_[pad.first] && fits(wide)) return;
        if (wide > narrow && !fits(wide)) {
            if (!fits(narrow)) wide = narrow;
            else {
                while (wide - narrow > neck_step) {
                    const Nm middle = narrow + (wide - narrow) / 2;
                    (fits(middle) ? narrow : wide) = middle;
                }
                wide = narrow;
            }
        }
        necks_.push_back({bound, std::max(wide, board_.rules.least_track) / 2, least});
    }

    Nm floor_at(std::size_t layer, Nm least) const { return (std::max(board_.rules.least_track, std::min(needs_[layer], least)) + 1) / 2; }

    bool shunned(const Item& probe) const {
        for (const std::size_t id : shunned_) {
            const Item& item = world_.item(id);
            if (item.first <= probe.last && probe.first <= item.last && !apart(probe.shape, item.shape, clearance_)) return true;
        }
        return false;
    }

    void index_lanes() {
        lanes_.clear();
        for (std::size_t index = 0; index < setup_.lanes.size(); ++index) {
            const Lane& lane = setup_.lanes[index];
            if (lane.net == net_ || (partner_ != no_net && lane.net == partner_) || left(lane)) continue;
            for (Nm column = lane.box.x0 / lane_cell; column <= lane.box.x1 / lane_cell; ++column)
                for (Nm row = lane.box.y0 / lane_cell; row <= lane.box.y1 / lane_cell; ++row) lanes_[cell_key({column, row, lane.layer})].push_back(index);
        }
    }

    Item own(Item item) const {
        if (setup_.sense.empty()) return item;
        item.sense = true;
        item.owner = setup_.sense;
        return item;
    }

    bool left(const Lane& lane) const {
        const Item probe{ItemKind::track, no_net, lane.layer, lane.layer, disc(lane.mouth, board_.rules.least_track / 2), 0, {}, 0};
        for (const std::size_t id : world_.conflicts(probe))
            if (id != lane.stub && world_.item(id).net == lane.net && world_.item(id).kind != ItemKind::pad) return true;
        return false;
    }

    void stay_flat() { flat_ = true; }

    bool in_sight(int net, Point from, Point to, std::size_t layer) const {
        return world_.clear_of(Item{ItemKind::track, net, layer, layer, capsule(from, to, pair_half_), 0, {}, 0});
    }

    bool in_lane(const Item& drilled) const {
        if (lanes_.empty()) return false;
        const Box bound = drilled.shape.bound();
        for (std::size_t layer = drilled.first; layer <= drilled.last; ++layer)
            for (Nm column = bound.x0 / lane_cell; column <= bound.x1 / lane_cell; ++column)
                for (Nm row = bound.y0 / lane_cell; row <= bound.y1 / lane_cell; ++row) {
                    const auto bucket = lanes_.find(cell_key({column, row, layer}));
                    if (bucket == lanes_.end()) continue;
                    for (const std::size_t index : bucket->second)
                        if (touching(drilled.shape, rectangle(setup_.lanes[index].box))) return true;
                }
        return false;
    }

    void toll_ends(Point from, Point to) {
        tolled_ends_ = true;
        end_from_ = from;
        end_to_ = to;
    }

    void swing_within(Nm reach) { swing_ = reach; }

    void gate_headings(int start, int end, std::unordered_set<Key> starts, std::unordered_set<Key> ends) {
        start_heading_ = start;
        end_heading_ = end;
        gated_starts_ = std::move(starts);
        gated_ends_ = std::move(ends);
    }

    int turned_at(const Cell& cell, int heading) const {
        return swing_ > 0 && length_of(point(cell), end_to_) <= static_cast<double>(swing_) ? heading + 1 : 0;
    }

    std::int64_t end_toll(const Cell& cell, Point anchor) const {
        return tolled_ends_ ? 2 * static_cast<std::int64_t>(std::llround(length_of(point(cell), anchor))) * straight / setup_.pitch : 0;
    }

    void orient(Point near_axis, Point far_axis) {
        oriented_ = true;
        near_axis_ = near_axis;
        far_axis_ = far_axis;
    }

    static int facing(int heading, Point axis) {
        const Nm value = static_cast<Nm>(step_x[static_cast<std::size_t>(heading)]) * axis.y - static_cast<Nm>(step_y[static_cast<std::size_t>(heading)]) * axis.x;
        return value > 0 ? 1 : value < 0 ? -1 : 0;
    }

    void as_spine(const PairShape& shape) {
        turn_ *= static_cast<std::int64_t>(constants::pair_turn.value);
        partner_ = shape.partner;
        spine_half_ = shape.half;
        spine_via_ = shape.via_half;
        spine_drill_ = shape.via_drill;
        spine_run_ = shape.via_run;
        least_run_ = (2 * shape.half + setup_.pitch - 1) / setup_.pitch;
        pair_offset_ = shape.offset;
        pair_half_ = shape.track_half;
        pair_apart_ = shape.via_apart;
        pair_sag_ = setup_.pitch * setup_.pitch / (2 * std::max<Nm>(shape.track_half, 1)) + 1;
        pair_keep_ = via(board_, net_, Point{0, 0}).shape.radius + shape.track_half + board_.rules.classes[board_.nets[static_cast<std::size_t>(net_)].net_class].clearance + pair_sag_;
        index_lanes();
    }

    Nm half_at(const Cell& cell) const {
        if (spine_half_ > 0) return spine_half_;
        const Point at = point(cell);
        Nm half = halves_[cell.layer];
        for (const Neck& neck : necks_) {
            const Box& bound = neck.bound;
            const Nm dx = std::max<Nm>({bound.x0 - at.x, at.x - bound.x1, 0}), dy = std::max<Nm>({bound.y0 - at.y, at.y - bound.y1, 0});
            if (dx * dx + dy * dy <= narrow_reach_ * narrow_reach_) half = std::min(half, std::max(neck.half, floor_at(cell.layer, neck.least)));
        }
        return half;
    }

    bool barred(const Cell& cell) const { return barred_at(point(cell), cell.layer); }

    bool barred_at(Point at, std::size_t layer) const {
        if (lanes_.empty()) return false;
        const auto bucket = lanes_.find(cell_key({at.x / lane_cell, at.y / lane_cell, layer}));
        if (bucket == lanes_.end()) return false;
        for (const std::size_t index : bucket->second) {
            const Box& box = setup_.lanes[index].box;
            if (at.x >= box.x0 && at.x <= box.x1 && at.y >= box.y0 && at.y <= box.y1) return true;
        }
        return false;
    }

    Point point(const Cell& cell) const { return {board_.outline.x0 + cell.column * setup_.pitch, board_.outline.y0 + cell.row * setup_.pitch}; }

    std::vector<Cell> cells_on(const Item& item) const {
        std::vector<Cell> cells;
        const Box bound = item.shape.bound();
        const auto low = [&](Nm value, Nm origin) { return (value - origin + setup_.pitch - 1) / setup_.pitch; };
        const auto high = [&](Nm value, Nm origin) { return (value - origin) / setup_.pitch; };
        Shape spine = item.shape;
        if (item.kind == ItemKind::track) spine.radius = std::min(spine.radius, setup_.pitch / 2);
        for (const Shape& reach : {spine, item.shape}) {
            for (std::size_t layer = item.first; layer <= item.last; ++layer) {
                if (!board_.routable(net_, layer)) continue;
                for (std::int64_t column = low(bound.x0, board_.outline.x0); column <= high(bound.x1, board_.outline.x0); ++column)
                    for (std::int64_t row = low(bound.y0, board_.outline.y0); row <= high(bound.y1, board_.outline.y0); ++row) {
                        const Cell cell{column, row, layer};
                        if (touching(reach, disc(point(cell), 0))) cells.push_back(cell);
                    }
            }
            if (!cells.empty()) break;
        }
        return cells;
    }

    int under(const Cell& cell) {
        const Key key = cell_key(cell);
        const auto known = under_.find(key);
        if (known != under_.end()) return known->second;
        const int ground = board_.ground_under(cell.layer, point(cell));
        under_.emplace(key, ground);
        return ground;
    }

    bool parts(const Cell& from, const Cell& to) {
        const int before = under(from), after = under(to);
        if (before > 0 && after == 0) return !board_.gap_holds(to.layer, point(to), net_);
        return before > 0 ? after != before : before < 0 && after < 0;
    }

    bool open_cell(const Cell& cell) {
        const Key key = cell_key(cell);
        const auto known = legal_.find(key);
        if (known != legal_.end()) return known->second;
        const Point at = point(cell);
        Item probe = own({ItemKind::track, net_, cell.layer, cell.layer, disc(at, half_at(cell) + sag_), 0, {}, 0});
        bool free = at.x >= window_.x0 && at.x <= window_.x1 && at.y >= window_.y0 && at.y <= window_.y1;
        if (free) {
            if (!within(probe.shape, board_.outline, board_.rules.edge_clearance)) free = false;
            else {
                std::vector<std::size_t> found = world_.conflicts(probe);
                if (partner_ != no_net)
                    found.erase(std::remove_if(found.begin(), found.end(), [&](std::size_t id) { return world_.item(id).net == partner_; }), found.end());
                free = found.empty();
                for (const std::size_t id : found) blockers_.insert(id);
                if (!free && soft(found)) {
                    free = true;
                    soft_[key] = found;
                }
                if (free && shunned(probe)) free = false;
            }
        }
        legal_.emplace(key, free);
        return free;
    }

    bool pair_clear(const Cell& cell, int heading, int side) {
        const Key key = posed_key(cell, heading, side);
        const auto known = paired_.find(key);
        if (known != paired_.end()) return known->second;
        const Point at = point(cell);
        bool clear = true;
        for (const int which : {1, -1}) {
            const double by = static_cast<double>(side * which) * static_cast<double>(pair_offset_);
            const Point centre = beside(at, heading, by);
            const Item probe{ItemKind::track, which > 0 ? net_ : partner_, cell.layer, cell.layer, disc(centre, pair_half_ + pair_sag_), 0, {}, 0};
            if (barred_at(centre, cell.layer) || !world_.clear_of(probe)) clear = false;
        }
        paired_.emplace(key, clear);
        return clear;
    }

    bool corner_clear(const Cell& cell, int from, int to, int side) {
        const Key key = posed_key(cell, from, side) * static_cast<std::uint64_t>(directions) + static_cast<std::uint64_t>(to);
        const auto known = cornered_.find(key);
        if (known != cornered_.end()) return known->second;
        const Point at = point(cell), origin{0, 0};
        const Point before = beside(origin, from, static_cast<double>(pair_offset_)), after = beside(origin, to, static_cast<double>(pair_offset_));
        const double reach = static_cast<double>(pair_offset_) * static_cast<double>(pair_offset_);
        const double scale = reach / (reach + static_cast<double>(before.x) * static_cast<double>(after.x) + static_cast<double>(before.y) * static_cast<double>(after.y));
        bool clear = true;
        for (const int which : {1, -1}) {
            const double by = static_cast<double>(side * which) * scale;
            const Point centre{at.x + static_cast<Nm>(std::llround(static_cast<double>(before.x + after.x) * by)), at.y + static_cast<Nm>(std::llround(static_cast<double>(before.y + after.y) * by))};
            const Item probe{ItemKind::track, which > 0 ? net_ : partner_, cell.layer, cell.layer, disc(centre, pair_half_ + pair_sag_), 0, {}, 0};
            if (barred_at(centre, cell.layer) || !world_.clear_of(probe)) clear = false;
        }
        cornered_.emplace(key, clear);
        return clear;
    }

    bool clear_of_drills(const Cell& cell, int heading, int side, const Visit& from) const {
        const Point at = point(cell);
        const double reach = static_cast<double>(side) * static_cast<double>(pair_offset_);
        return length_of(beside(at, heading, reach), from.second_drill) >= static_cast<double>(pair_keep_) &&
               length_of(beside(at, heading, -reach), from.first_drill) >= static_cast<double>(pair_keep_);
    }

    bool pair_drills(const Cell& hub, int heading, int side) {
        const Key key = posed_key({hub.column, hub.row, 0}, heading, side);
        const auto known = drilled_.find(key);
        if (known != drilled_.end()) return known->second;
        const Point at = point(hub);
        std::array<Item, 2> probes;
        std::array<bool, 2> open{};
        for (std::size_t index = 0; index < probes.size(); ++index) {
            const int which = index == 0 ? 1 : -1;
            const double by = static_cast<double>(side * which) * static_cast<double>(pair_apart_) / 2;
            probes[index] = via(board_, which > 0 ? net_ : partner_, beside(at, heading, by));
            const Item& probe = probes[index];
            open[index] = within(probe.shape, board_.outline, board_.rules.edge_clearance) && !in_lane(probe) && world_.clear_of(probe);
        }
        bool clear = open[0] && open[1];
        for (std::size_t index = 0; index < probes.size(); ++index) {
            if (!open[index] || (!clear && world_.guard_quiet(probes[index]))) continue;
            if (!world_.pierces_safely(probes[index])) clear = false;
        }
        drilled_.emplace(key, clear);
        return clear;
    }

    bool soft(const std::vector<std::size_t>& found) const {
        return setup_.soft_from != 0 &&
               std::all_of(found.begin(), found.end(), [&](std::size_t id) { return id >= setup_.soft_from && !std::binary_search(setup_.firm.begin(), setup_.firm.end(), id); });
    }

    std::int64_t toll(const std::vector<std::size_t>& ids, const std::vector<std::size_t>* held) const {
        std::int64_t cost = 0;
        std::vector<int> entered;
        for (const std::size_t id : ids) {
            const int net = world_.item(id).net;
            if (std::find(entered.begin(), entered.end(), net) != entered.end()) continue;
            if (held != nullptr && std::any_of(held->begin(), held->end(), [&](std::size_t other) { return world_.item(other).net == net; })) continue;
            entered.push_back(net);
            const double factor = setup_.tolls != nullptr && net >= 0 && static_cast<std::size_t>(net) < setup_.tolls->size() ? (*setup_.tolls)[static_cast<std::size_t>(net)] : 1.0;
            cost += static_cast<std::int64_t>(static_cast<double>(cross_) * factor);
        }
        return cost;
    }

    std::int64_t crossing(const Cell& from, const Cell& cell) const {
        const auto found = soft_.find(cell_key(cell));
        if (found == soft_.end()) return 0;
        const auto before = soft_.find(cell_key(from));
        return ride_ + toll(found->second, before == soft_.end() ? nullptr : &before->second);
    }

    std::int64_t drilling(const Cell& cell) const {
        const auto found = soft_drill_.find(cell_key({cell.column, cell.row, 0}));
        return found == soft_drill_.end() ? 0 : toll(found->second, nullptr);
    }

    std::int64_t stray(const Cell& cell, std::int64_t length) const {
        if (way_ == nullptr || setup_.guide->on(*way_, point(cell), cell.layer)) return 0;
        return length * (static_cast<std::int64_t>(constants::stray_ratio.value) - 1);
    }


    Item drill_probe(const Cell& cell) const {
        Item probe = own(via(board_, net_, point(cell)));
        if (spine_via_ > 0) {
            probe.shape = disc(point(cell), spine_via_);
            probe.drill = spine_drill_;
        } else if (!gang_.empty()) {
            probe.shape = disc(point(cell), gang_reach_);
            probe.drill = gang_drill_;
        }
        return probe;
    }

    bool drill_room(const Cell& cell, const Item& probe) const {
        if (shunned(probe) || std::any_of(setup_.spurned.begin(), setup_.spurned.end(), [&](Point spot) { return !apart(probe.shape, disc(spot, probe.shape.radius), 2 * clearance_); })) return false;
        for (std::size_t layer = probe.first; setup_.off_plane && layer <= probe.last; ++layer)
            if (board_.rules.layers[layer].meets(net_, point(cell), probe.shape.radius + board_.rules.classes[board_.nets[static_cast<std::size_t>(net_)].net_class].clearance, world_.plane(layer)))
                return false;
        return !in_lane(spine_via_ > 0 ? via(board_, net_, point(cell)) : probe);
    }


    bool via_fits(const Cell& cell) {
        const Key key = cell_key({cell.column, cell.row, 0});
        const auto known = drill_.find(key);
        if (known != drill_.end()) return known->second;
        const Item probe = drill_probe(cell);
        const bool inside = within(probe.shape, board_.outline, board_.rules.edge_clearance);
        const bool quiet = inside && world_.guard_quiet(probe);
        bool free = inside && (quiet || world_.pierces_safely(probe)) && drill_room(cell, probe);
        if (free) {
            const std::vector<std::size_t> found = drill_conflicts(probe);
            const bool clashes = !found.empty() && !soft(found);
            const bool known = clashes && std::all_of(found.begin(), found.end(), [&](std::size_t id) { return blockers_.count(id) != 0; });
            if (quiet && !known && !world_.pierces_safely(probe)) free = false;
            else {
                free = !clashes;
                for (const std::size_t id : found) blockers_.insert(id);
                if (!found.empty() && !clashes) soft_drill_[key] = found;
            }
        }
        drill_.emplace(key, free);
        return free;
    }

    std::vector<std::size_t> drill_conflicts(const Item& probe) const {
        std::vector<std::size_t> found = world_.conflicts(probe);
        if (partner_ == no_net) return found;
        found.erase(std::remove_if(found.begin(), found.end(), [&](std::size_t id) { return world_.item(id).net == partner_ && world_.item(id).kind != ItemKind::pad; }), found.end());
        Item mirrored = probe;
        mirrored.net = partner_;
        for (const std::size_t id : world_.conflicts(mirrored))
            if (world_.item(id).net == net_ && world_.item(id).kind == ItemKind::pad) found.push_back(id);
        return found;
    }

    std::optional<std::pair<std::size_t, std::size_t>> span() const {
        const ViaKind& kind = board_.rules.vias[board_.rules.classes[board_.nets[static_cast<std::size_t>(net_)].net_class].via];
        return std::make_pair(kind.first, kind.last);
    }

    template <typename Goal, typename Estimate>
    std::optional<Path> run(const std::vector<Cell>& starts, const Goal& goal, const Estimate& estimate) {
        std::priority_queue<Open, std::vector<Open>, std::greater<Open>> open;
        std::uint64_t serial = 0;
        std::vector<Cell> sound;
        for (const Cell& cell : starts)
            if (open_cell(cell)) sound.push_back(cell);
        for (const Cell& cell : sound.empty() ? starts : sound) {
            const Key key = state_key(cell, 0, turned_at(cell, undirected));
            if (visits_.count(key)) continue;
            legal_[cell_key(cell)] = true;
            const std::int64_t cost = end_toll(cell, end_from_);
            Visit first;
            first.cost = cost;
            first.parent = key;
            first.cell = cell;
            first.start = true;
            first.written = serial;
            visits_[key] = first;
            open.push({cost + greed_ * estimate(cell) / greed_base, serial++, key});
        }
        const std::pair<std::size_t, std::size_t> layers = *span();
        const std::size_t low = layers.first, high = layers.second;
        std::optional<Path> best;
        std::int64_t best_cost = 0;
        const bool lazy = !oriented_ && spine_half_ == 0 && !tolled_ends_;
        std::vector<Pending> pending;
        const auto children = [&](const Pending& via, const auto& each) {
            for (std::size_t layer = low; layer <= high; ++layer) {
                if (layer == via.here.cell.layer || !board_.routable(net_, layer)) continue;
                each(Cell{via.here.cell.column, via.here.cell.row, layer});
            }
        };
        const auto settle_pending = [&]() {
            for (const Pending& via : pending)
                if (!via.done) note_via(via.here.cell, [&](const auto& each) { children(via, [&](const Cell& cell) { if (!goal(cell)) each(cell); }); });
        };
        while (!open.empty()) {
            const Open next = open.top();
            if (best && next.estimate >= best_cost) {
                settle_pending();
                return best;
            }
            open.pop();
            if (next.event != 0) {
                Pending& via = pending[next.event - 1];
                via.done = true;
                if (!via_fits(via.here.cell)) continue;
                std::uint32_t order = 0;
                children(via, [&](const Cell& cell) {
                    if (!goal(cell) && !open_cell(cell)) return;
                    const std::int64_t cost = via.here.cost + via_ + crossing(via.here.cell, cell) + drilling(cell);
                    const Key key = state_key(cell, via.here.side, turned_at(cell, undirected));
                    const auto found = visits_.find(key);
                    if (found != visits_.end() && (found->second.closed || found->second.cost < cost || (found->second.cost == cost && found->second.written < via.serial))) return;
                    visits_[key] = {cost, via.key, cell, undirected, false, false, via.here.side, {}, false, undirected == via.here.heading ? via.here.straight_steps + 1 : 1, via.here.drilled,
                                    via.here.first_drill, via.here.second_drill, via.serial};
                    open.push({cost + greed_ * estimate(cell) / greed_base, via.serial, key, ++order, 0});
                });
                continue;
            }
            Visit& visit = visits_[next.key];
            if (visit.closed) continue;
            visit.closed = true;
            if (++opened_ > setup_.budget) {
                exhausted_ = !best;
                settle_pending();
                return best;
            }
            const Visit here = visit;
            if (goal(here.cell) && (!oriented_ || (here.heading != undirected && here.side != 0 && here.straight_steps >= least_run_ &&
                                                          facing(here.heading, far_axis_) == here.side && (gated_ends_.count(cell_key(here.cell)) == 0 || here.heading == end_heading_)))) {
                if (!tolled_ends_) {
                    if (setup_.soft_from != 0) {
                        std::unordered_set<Key> landed;
                        for (Key key = next.key;; key = visits_.at(key).parent) {
                            const Visit& step = visits_.at(key);
                            if (step.heading == undirected) landed.insert(cell_key({step.cell.column, step.cell.row, 0}));
                            if (step.start) break;
                        }
                        for (const Pending& via : pending)
                            if (!via.done && landed.count(cell_key({via.here.cell.column, via.here.cell.row, 0})) != 0) via_fits(via.here.cell);
                    }
                    settle_pending();
                    return trace(next.key);
                }
                const std::int64_t cost = here.cost + end_toll(here.cell, end_to_);
                if (!best || cost < best_cost) {
                    crossed_.clear();
                    best = trace(next.key);
                    best_cost = cost;
                }
            }
            const auto relax = [&](const Cell& cell, int heading, std::int64_t cost) {
                int side = here.side;
                if (oriented_ && side == 0) {
                    side = heading == undirected ? 0 : facing(heading, near_axis_);
                    if (side == 0) return;
                }
                const Key key = state_key(cell, side, turned_at(cell, heading));
                const auto found = visits_.find(key);
                if (found != visits_.end() && (found->second.closed || found->second.cost <= cost)) return;
                visits_[key] = {cost, next.key, cell, heading, false, false, side, {}, false, heading == here.heading ? here.straight_steps + 1 : 1, here.drilled, here.first_drill, here.second_drill, serial};
                open.push({cost + greed_ * estimate(cell) / greed_base, serial++, key});
            };
            for (int heading = 0; heading < directions; ++heading) {
                int bend = 0;
                if (here.heading != undirected) {
                    bend = std::abs(heading - here.heading);
                    bend = std::min(bend, directions - bend);
                    if (bend > sharpest) continue;
                    if (bend > 0 && here.straight_steps < least_run_) continue;
                }
                if (here.start && heading != start_heading_ && gated_starts_.count(cell_key(here.cell)) != 0) continue;
                const Cell cell{here.cell.column + step_x[heading], here.cell.row + step_y[heading], here.cell.layer};
                if ((oriented_ || !goal(cell)) && barred(cell)) continue;
                if (!goal(cell) && !open_cell(cell)) continue;
                if (bound_ && parts(here.cell, cell)) continue;
                if (oriented_) {
                    const int side = here.side != 0 ? here.side : facing(heading, near_axis_);
                    if (side == 0 || !pair_clear(cell, heading, side)) continue;
                    if (here.drilled && !clear_of_drills(cell, heading, side, here)) continue;
                    if (here.heading == undirected && !pair_clear(here.cell, heading, side)) continue;
                    if (bend > 0 && !corner_clear(here.cell, here.heading, heading, side)) continue;
                }
                relax(cell, heading, here.cost + (heading % 2 == 0 ? straight : diagonal) + bend * turn_ + crossing(here.cell, cell) + stray(cell, heading % 2 == 0 ? straight : diagonal));
            }
            if (spine_half_ > 0) {
                if (spine_via_ == 0 || here.start || here.heading == undirected || here.cell.layer < low || here.cell.layer > high) continue;
                const std::int64_t run = (spine_run_ + setup_.pitch - 1) / setup_.pitch;
                const std::size_t way = static_cast<std::size_t>(here.heading);
                const Cell hub{here.cell.column + run * step_x[way], here.cell.row + run * step_y[way], here.cell.layer};
                bool clear = via_fits(hub) && pair_drills(hub, here.heading, here.side);
                const auto passable = [&](const Cell& cell) {
                    return open_cell(cell) && !barred(cell) && (!oriented_ || pair_clear(cell, here.heading, here.side)) && !(bound_ && parts(here.cell, cell));
                };
                for (std::int64_t step = 1; clear && step <= run; ++step) clear = passable({here.cell.column + step * step_x[way], here.cell.row + step * step_y[way], here.cell.layer});
                if (!clear) continue;
                for (std::size_t layer = low; layer <= high; ++layer) {
                    if (layer == here.cell.layer || !board_.routable(net_, layer)) continue;
                    for (const bool back : {false, true}) {
                        if (back && !oriented_) continue;
                        const int out = back ? (here.heading + directions / 2) % directions : here.heading;
                        const int side = back ? -here.side : here.side;
                        const std::size_t leave = static_cast<std::size_t>(out);
                        bool passes = true;
                        for (std::int64_t step = 0; passes && step <= run; ++step) {
                            const Cell cell{hub.column + step * step_x[leave], hub.row + step * step_y[leave], layer};
                            passes = open_cell(cell) && !barred(cell) && (!oriented_ || pair_clear(cell, out, side));
                        }
                        if (!passes) continue;
                        const Cell landing{hub.column + run * step_x[leave], hub.row + run * step_y[leave], layer};
                        const Key key = state_key(landing, side, turned_at(landing, out));
                        const auto known = visits_.find(key);
                        const std::int64_t cost = here.cost + via_ + 2 * run * (here.heading % 2 == 0 ? straight : diagonal);
                        if (known != visits_.end() && (known->second.closed || known->second.cost <= cost)) continue;
                        const double apart = static_cast<double>(here.side) * static_cast<double>(pair_apart_) / 2;
                        visits_[key] = {cost, next.key, landing, out, false, false, side, hub, true, back ? run : here.straight_steps + 2 * run, true,
                                        beside(point(hub), here.heading, apart), beside(point(hub), here.heading, -apart), serial};
                        open.push({cost + greed_ * estimate(landing) / greed_base, serial++, key});
                    }
                }
                continue;
            }
            if (flat_ || setup_.surface || here.start || here.cell.layer < low || here.cell.layer > high) continue;
            if (lazy && drill_.count(cell_key({here.cell.column, here.cell.row, 0})) == 0) {
                const Item probe = drill_probe(here.cell);
                if (within(probe.shape, board_.outline, board_.rules.edge_clearance) && world_.guard_quiet(probe)) {
                    pending.push_back({here, next.key, serial, false});
                    open.push({here.cost + via_ + greed_ * estimate(here.cell) / greed_base, serial++, 0, 0, pending.size()});
                    continue;
                }
            }
            if (!via_fits(here.cell)) continue;
            for (std::size_t layer = low; layer <= high; ++layer) {
                if (layer == here.cell.layer || !board_.routable(net_, layer)) continue;
                const Cell cell{here.cell.column, here.cell.row, layer};
                if (!goal(cell) && !open_cell(cell)) continue;
                relax(cell, undirected, here.cost + via_ + crossing(here.cell, cell) + drilling(cell));
            }
        }
        settle_pending();
        return best;
    }

    template <typename Children> void note_via(const Cell& cell, const Children& children) {
        const Key site = cell_key({cell.column, cell.row, 0});
        const auto known = drill_.find(site);
        if (known != drill_.end()) {
            if (known->second) children([&](const Cell& child) { open_cell(child); });
            return;
        }
        const Item probe = drill_probe(cell);
        if (!drill_room(cell, probe)) return;
        const std::vector<std::size_t> found = drill_conflicts(probe);
        const bool clashes = !found.empty() && !soft(found);
        std::vector<std::size_t> named = found;
        if (!clashes)
            children([&](const Cell& child) {
                if (legal_.count(cell_key(child)) != 0) return;
                for (const std::size_t id : track_conflicts(child)) named.push_back(id);
            });
        if (std::all_of(named.begin(), named.end(), [&](std::size_t id) { return blockers_.count(id) != 0; })) return;
        if (!world_.pierces_safely(probe)) return;
        for (const std::size_t id : found) blockers_.insert(id);
        if (!clashes) children([&](const Cell& child) { open_cell(child); });
    }

    std::vector<std::size_t> track_conflicts(const Cell& cell) const {
        const Point at = point(cell);
        if (at.x < window_.x0 || at.x > window_.x1 || at.y < window_.y0 || at.y > window_.y1) return {};
        Item probe = own({ItemKind::track, net_, cell.layer, cell.layer, disc(at, half_at(cell) + sag_), 0, {}, 0});
        if (!within(probe.shape, board_.outline, board_.rules.edge_clearance)) return {};
        std::vector<std::size_t> found = world_.conflicts(probe);
        if (partner_ != no_net) found.erase(std::remove_if(found.begin(), found.end(), [&](std::size_t id) { return world_.item(id).net == partner_; }), found.end());
        return found;
    }

    Path trace(Key end) {
        Path path;
        std::vector<const Visit*> chain;
        for (Key key = end;; key = visits_.at(key).parent) {
            chain.push_back(&visits_.at(key));
            if (visits_.at(key).start) break;
        }
        for (const Visit* visit : chain) {
            for (const auto* held : {&soft_, &soft_drill_}) {
                const auto found = held->find(held == &soft_ ? cell_key(visit->cell) : cell_key({visit->cell.column, visit->cell.row, 0}));
                if (found == held->end()) continue;
                if (held == &soft_drill_ && visit->heading != undirected) continue;
                for (const std::size_t id : found->second)
                    if (std::find(crossed_.begin(), crossed_.end(), id) == crossed_.end()) crossed_.push_back(id);
            }
        }
        std::reverse(chain.begin(), chain.end());
        std::size_t from = 0;
        const auto flush = [&](std::size_t to) {
            if (to == from) return;
            const Point a = point(chain[from]->cell), b = point(chain[to]->cell);
            Nm half = halves_[chain[from]->cell.layer];
            for (std::size_t step = from; step <= to; ++step) half = std::min(half, half_at(chain[step]->cell));
            path.items.push_back(own({ItemKind::track, net_, chain[from]->cell.layer, chain[from]->cell.layer, capsule(a, b, half), 0, {}, 0}));
            path.least_width = path.least_width == 0 ? 2 * half : std::min(path.least_width, 2 * half);
            path.length += length_of(a, b);
            from = to;
        };
        for (std::size_t index = 1; index < chain.size(); ++index) {
            if (chain[index]->cell.layer != chain[index - 1]->cell.layer) {
                flush(index - 1);
                if (chain[index]->jumped) {
                    const Point before = point(chain[index - 1]->cell), hub = point(chain[index]->hub), after = point(chain[index]->cell);
                    path.items.push_back(own({ItemKind::track, net_, chain[index - 1]->cell.layer, chain[index - 1]->cell.layer, capsule(before, hub, half_at(chain[index - 1]->cell)), 0, {}, 0}));
                    path.items.push_back(own(via(board_, net_, hub)));
                    path.items.push_back(own({ItemKind::track, net_, chain[index]->cell.layer, chain[index]->cell.layer, capsule(hub, after, half_at(chain[index]->cell)), 0, {}, 0}));
                    path.length += length_of(before, hub) + length_of(hub, after);
                } else if (gang_.empty()) {
                    path.items.push_back(own(via(board_, net_, point(chain[index]->cell))));
                } else {
                    const Point hub = point(chain[index]->cell);
                    for (const Cell& side : {chain[index - 1]->cell, chain[index]->cell})
                        path.items.push_back(own({ItemKind::track, net_, side.layer, side.layer, capsule(hub, hub, std::max(gang_reach_, half_at(side))), 0, {}, 0}));
                    for (const Point& offset : gang_) path.items.push_back(own(via(board_, net_, {hub.x + offset.x, hub.y + offset.y})));
                    path.vias += gang_.size() - 1;
                }
                ++path.vias;
                from = index;
                continue;
            }
            if (index + 1 < chain.size() && chain[index + 1]->cell.layer == chain[index]->cell.layer && chain[index + 1]->heading == chain[index]->heading &&
                half_at(chain[index + 1]->cell) == half_at(chain[index]->cell) && half_at(chain[index]->cell) == half_at(chain[index - 1]->cell))
                continue;
            flush(index);
        }
        return path;
    }

    void set_window(const Box& window) {
        window_ = window;
        legal_.clear();
        drill_.clear();
        visits_.clear();
        soft_.clear();
        soft_drill_.clear();
        paired_.clear();
        drilled_.clear();
        cornered_.clear();
    }

    SearchResult result(std::optional<Path> path) const {
        SearchResult out;
        out.path = std::move(path);
        out.blockers.assign(blockers_.begin(), blockers_.end());
        std::sort(out.blockers.begin(), out.blockers.end());
        out.crossed = crossed_;
        out.opened = opened_;
        out.exhausted = exhausted_;
        return out;
    }

    bool exhausted() const { return exhausted_; }

    Nm width() const { return 2 * half_; }
    const Box& outline() const { return board_.outline; }

private:
    const World& world_;
    const SearchSetup& setup_;
    int net_;
    const Board& board_;
    const std::vector<std::uint32_t>* way_ = nullptr;
    Nm half_ = 0, sag_ = 0, spine_half_ = 0, spine_via_ = 0, spine_drill_ = 0, spine_run_ = 0, gang_reach_ = 0, gang_drill_ = 0, narrow_reach_ = 0;
    std::vector<Point> gang_;
    std::int64_t least_run_ = 0;
    Nm pair_offset_ = 0, pair_half_ = 0, pair_apart_ = 0, pair_sag_ = 0, pair_keep_ = 0, swing_ = 0;
    std::unordered_map<Key, bool> paired_, drilled_, cornered_;
    int partner_ = no_net;
    bool oriented_ = false, tolled_ends_ = false, flat_ = false;
    int start_heading_ = undirected, end_heading_ = undirected;
    std::unordered_set<Key> gated_starts_, gated_ends_;
    Point end_from_, end_to_;
    Point near_axis_, far_axis_;
    struct Neck {
        Box bound;
        Nm half = 0, least = 0;
    };
    std::vector<Neck> necks_;
    std::vector<Nm> needs_, halves_;
    std::vector<std::size_t> shunned_;
    Nm clearance_ = 0;
    std::int64_t turn_ = 0, via_ = 0, greed_ = 0, cross_ = 0, ride_ = 0;
    Box window_;
    std::unordered_map<Key, bool> legal_, drill_;
    std::unordered_set<Key> noted_;
    std::unordered_map<Key, std::vector<std::size_t>> lanes_, soft_, soft_drill_;
    std::unordered_map<Key, int> under_;
    bool bound_ = false;
    std::vector<std::size_t> crossed_;
    std::unordered_map<Key, Visit> visits_;
    std::unordered_set<std::size_t> blockers_;
    std::size_t opened_ = 0;
    bool exhausted_ = false;
};

Box grown_within(Box box, Nm by, const Box& limit) {
    return {std::max(limit.x0, box.x0 - by), std::max(limit.y0, box.y0 - by), std::min(limit.x1, box.x1 + by), std::min(limit.y1, box.y1 + by)};
}

bool covers(const Box& a, const Box& b) { return a.x0 <= b.x0 && a.y0 <= b.y0 && a.x1 >= b.x1 && a.y1 >= b.y1; }

SearchResult search(const World& world, const SearchSetup& setup, int net, const std::vector<std::size_t>& sources, const std::vector<std::size_t>& goals,
                    bool guarded, const std::pair<Point, std::size_t>* spot = nullptr) {
    Search engine(world, setup, net, guarded);
    if (spot) engine.stay_flat();
    std::vector<Cell> starts, ends;
    Box span = world.item(sources.front()).shape.bound();
    for (const std::size_t id : sources)
        if (world.item(id).kind == ItemKind::pad) engine.neck_at(world.item(id));
    for (const std::size_t id : goals)
        if (world.item(id).kind == ItemKind::pad) engine.neck_at(world.item(id));
    for (const std::size_t id : sources) {
        const std::vector<Cell> cells = engine.cells_on(world.item(id));
        starts.insert(starts.end(), cells.begin(), cells.end());
        span = layout::united(span, world.item(id).shape.bound());
    }
    std::unordered_set<Key> wanted;
    std::vector<Box> targets;
    for (const std::size_t id : goals) {
        for (const Cell& cell : engine.cells_on(world.item(id))) wanted.insert(cell_key(cell));
        targets.push_back(world.item(id).shape.bound());
        span = layout::united(span, world.item(id).shape.bound());
    }
    if (spot) {
        targets.push_back({spot->first.x, spot->first.y, spot->first.x, spot->first.y});
        span = layout::united(span, targets.back());
    }
    if (starts.empty() || (!spot && wanted.empty())) return engine.result(std::nullopt);
    if (setup.guide != nullptr)
        if (const std::optional<Box> way = setup.guide->extent_of(net)) span = layout::united(span, *way);
    const auto goal = [&](const Cell& cell) { return wanted.count(cell_key(cell)) != 0; };
    std::vector<double> field;
    if (setup.guide != nullptr)
        if (const std::vector<std::uint32_t>* way = setup.guide->way_of(net)) {
            const Board& board = world.board();
            std::vector<char> usable;
            for (std::size_t layer = 0; layer < board.rules.layers.size(); ++layer)
                if (layer < setup.guide->slot_of.size() && setup.guide->slot_of[layer] >= 0) usable.push_back(board.routable(net, layer) ? 1 : 0);
            std::vector<std::uint32_t> ends;
            for (const std::size_t id : goals) {
                const Item& item = world.item(id);
                const Box bound = item.shape.bound();
                for (std::size_t layer = item.first; layer <= item.last; ++layer)
                    if (const std::optional<std::uint32_t> node = setup.guide->node_of({(bound.x0 + bound.x1) / 2, (bound.y0 + bound.y1) / 2}, layer)) ends.push_back(*node);
            }
            if (spot)
                if (const std::optional<std::uint32_t> node = setup.guide->node_of(spot->first, spot->second)) ends.push_back(*node);
            if (!ends.empty()) field = setup.guide->to_go(*way, ends, usable, static_cast<double>(setup.via) / static_cast<double>(setup.guide->cell));
        }
    std::unordered_map<Key, std::int64_t> nearest;
    const auto estimate = [&](const Cell& cell) -> std::int64_t {
        const Point at = engine.point(cell);
        const auto [known, fresh] = nearest.try_emplace(cell_key({cell.column, cell.row, 0}), -1);
        if (fresh)
            for (const Box& target : targets) {
                const std::int64_t dx = std::max<Nm>({target.x0 - at.x, at.x - target.x1, 0}) / setup.pitch;
                const std::int64_t dy = std::max<Nm>({target.y0 - at.y, at.y - target.y1, 0}) / setup.pitch;
                const std::int64_t value = straight * std::max(dx, dy) + (diagonal - straight) * std::min(dx, dy);
                if (known->second < 0 || value < known->second) known->second = value;
            }
        std::int64_t best = known->second;
        if (!field.empty())
            if (const std::optional<std::uint32_t> node = setup.guide->node_of(at, cell.layer)) {
                const double coarse = field[*node] - 2;
                if (coarse > 0 && std::isfinite(coarse)) best = std::max(best, static_cast<std::int64_t>(coarse * static_cast<double>(setup.guide->cell) / static_cast<double>(setup.pitch)) * straight);
            }
        return best;
    };
    Nm margin = setup.margin;
    for (;;) {
        const Box window = grown_within(span, margin, engine.outline());
        engine.set_window(window);
        if (spot) {
            wanted.clear();
            const Box& outline = engine.outline();
            const Nm reach = engine.width() / 2;
            for (Nm x = spot->first.x - reach; x <= spot->first.x + reach + setup.pitch; x += setup.pitch)
                for (Nm y = spot->first.y - reach; y <= spot->first.y + reach + setup.pitch; y += setup.pitch) {
                    const Cell cell{(x - outline.x0) / setup.pitch, (y - outline.y0) / setup.pitch, spot->second};
                    if (length_of(engine.point(cell), spot->first) <= static_cast<double>(reach) && engine.open_cell(cell)) wanted.insert(cell_key(cell));
                }
            if (wanted.empty()) return engine.result(std::nullopt);
        }
        if (auto found = engine.run(starts, goal, estimate)) return engine.result(std::move(found));
        if (engine.exhausted() || covers(window, engine.outline())) return engine.result(std::nullopt);
        margin *= static_cast<Nm>(constants::search_growth.value);
    }
}

bool sound_path(const World& world, const SearchSetup& setup, const Path& path) {
    return std::none_of(path.items.begin(), path.items.end(), [&](const Item& item) {
        if (world.conflict(item)) return true;
        for (const std::size_t id : setup.shun) {
            if (!world.present(id)) continue;
            const Item& other = world.item(id);
            if (other.first <= item.last && item.first <= other.last && touching(item.shape, other.shape)) return true;
        }
        return false;
    });
}

SearchResult checked(const World& world, const SearchSetup& setup, int net, const std::vector<std::size_t>& sources, const std::vector<std::size_t>& goals) {
    SearchResult exact = search(world, setup, net, sources, goals, false);
    if (!exact.path || setup.soft_from != 0) return exact;
    const bool sound = sound_path(world, setup, *exact.path);
    if (sound) return exact;
    SearchResult guarded = search(world, setup, net, sources, goals, true);
    guarded.opened += exact.opened;
    return guarded;
}

}

SearchResult find_path_to(const World& world, const SearchSetup& setup, int net, const std::vector<std::size_t>& sources, Point goal, std::size_t layer) {
    if (sources.empty()) throw RouteError("route: a path needs a source");
    const std::pair<Point, std::size_t> spot{goal, layer};
    SearchResult exact = search(world, setup, net, sources, {}, false, &spot);
    if (!exact.path) return exact;
    const bool sound = sound_path(world, setup, *exact.path);
    if (sound) return exact;
    SearchResult guarded = search(world, setup, net, sources, {}, true, &spot);
    guarded.opened += exact.opened;
    return guarded;
}

namespace {

int heading_of(Point from, Point to) {
    const auto sign = [](Nm value) { return value > 0 ? 1 : value < 0 ? -1 : 0; };
    for (int heading = 0; heading < directions; ++heading)
        if (step_x[static_cast<std::size_t>(heading)] == sign(to.x - from.x) && step_y[static_cast<std::size_t>(heading)] == sign(to.y - from.y)) return heading;
    return undirected;
}

}

SearchResult find_spine(const World& world, const SearchSetup& setup, int net, const PairShape& shape, const std::vector<std::size_t>& layers,
                        const std::vector<std::size_t>& far_layers, const PairTips& tips, const PairGate& near_gate, const PairGate& far_gate, Nm reach) {
    SearchSetup wide = setup;
    wide.budget = static_cast<std::size_t>(constants::pair_budget.value);
    Search engine(world, wide, net, true);
    engine.as_spine(shape);
    const Point from{(tips.near_first.x + tips.near_second.x) / 2, (tips.near_first.y + tips.near_second.y) / 2};
    const Point to{(tips.far_first.x + tips.far_second.x) / 2, (tips.far_first.y + tips.far_second.y) / 2};
    engine.orient({tips.near_first.x - tips.near_second.x, tips.near_first.y - tips.near_second.y}, {tips.far_first.x - tips.far_second.x, tips.far_first.y - tips.far_second.y});
    engine.toll_ends(from, to);
    const auto spread = [&](const PairGate& gate) {
        return gate.held ? std::max(reach, static_cast<Nm>(std::llround(length_of(gate.inner, gate.outer)))) : reach;
    };
    const Nm far_spread = spread(far_gate);
    engine.swing_within(2 * far_spread);
    const Box span{std::min(from.x, to.x), std::min(from.y, to.y), std::max(from.x, to.x), std::max(from.y, to.y)};
    const auto near = [&](Point centre, Point first_tip, Point second_tip, const std::vector<std::size_t>& on_layers, const PairGate& gate, std::unordered_set<Key>& gated) {
        std::vector<Cell> cells;
        const Box& outline = engine.outline();
        const double run = gate.held ? length_of(gate.inner, gate.outer) : 0;
        Box scan{centre.x - reach, centre.y - reach, centre.x + reach, centre.y + reach};
        if (gate.held)
            scan = {std::min(gate.first_lane.x0, gate.second_lane.x0), std::min(gate.first_lane.y0, gate.second_lane.y0), std::max(gate.first_lane.x1, gate.second_lane.x1),
                    std::max(gate.first_lane.y1, gate.second_lane.y1)};
        for (const std::size_t on : on_layers)
            for (Nm x = scan.x0; x <= scan.x1 + setup.pitch; x += setup.pitch)
                for (Nm y = scan.y0; y <= scan.y1 + setup.pitch; y += setup.pitch) {
                    const Cell cell{(x - outline.x0) / setup.pitch, (y - outline.y0) / setup.pitch, on};
                    const Point at = engine.point(cell);
                    bool inside = length_of(at, centre) <= static_cast<double>(reach), lined = false;
                    if (gate.held) {
                        const double along = (static_cast<double>(at.x - gate.inner.x) * static_cast<double>(gate.outer.x - gate.inner.x) +
                                              static_cast<double>(at.y - gate.inner.y) * static_cast<double>(gate.outer.y - gate.inner.y)) / run;
                        const auto held_in = [&](Point track) {
                            for (const Box& box : {gate.first_lane, gate.second_lane})
                                if (track.x >= box.x0 && track.x <= box.x1 && track.y >= box.y0 && track.y <= box.y1) return true;
                            return false;
                        };
                        const double out_x = static_cast<double>(gate.outer.x - gate.inner.x) / run, out_y = static_cast<double>(gate.outer.y - gate.inner.y) / run;
                        const Point aside{static_cast<Nm>(std::llround(-out_y * static_cast<double>(shape.offset))), static_cast<Nm>(std::llround(out_x * static_cast<double>(shape.offset)))};
                        lined = along >= 0 && along <= run && held_in({at.x + aside.x, at.y + aside.y}) && held_in({at.x - aside.x, at.y - aside.y});
                        inside = lined;
                    }
                    if (inside && !engine.barred(cell) && engine.open_cell(cell) && engine.in_sight(net, first_tip, at, on) && engine.in_sight(shape.partner, second_tip, at, on)) {
                        cells.push_back(cell);
                        if (lined) gated.insert(cell_key(cell));
                    }
                }
        return cells;
    };
    Nm margin = setup.margin + std::max(spread(near_gate), far_spread);
    for (;;) {
        const Box window = grown_within(span, margin, engine.outline());
        engine.set_window(window);
        std::unordered_set<Key> gated_starts, gated_ends;
        const std::vector<Cell> starts = near(from, tips.near_first, tips.near_second, layers, near_gate, gated_starts);
        const std::vector<Cell> ends = near(to, tips.far_first, tips.far_second, far_layers, far_gate, gated_ends);
        engine.gate_headings(near_gate.held ? heading_of(near_gate.inner, near_gate.outer) : undirected, far_gate.held ? heading_of(far_gate.outer, far_gate.inner) : undirected,
                             std::move(gated_starts), std::move(gated_ends));
        if (starts.empty() || ends.empty()) {
            SearchResult none = engine.result(std::nullopt);
            none.note = std::string("no clear point within reach and in straight sight of its ") + (starts.empty() ? "first" : "far") + " pads";
            return none;
        }
        std::unordered_set<Key> wanted;
        for (const Cell& cell : ends) wanted.insert(cell_key(cell));
        const auto goal = [&](const Cell& cell) { return wanted.count(cell_key(cell)) != 0; };
        const auto estimate = [&](const Cell& cell) -> std::int64_t {
            const Point at = engine.point(cell);
            const std::int64_t dx = std::abs(at.x - to.x) / setup.pitch, dy = std::abs(at.y - to.y) / setup.pitch;
            return straight * std::max(dx, dy) + (diagonal - straight) * std::min(dx, dy);
        };
        if (auto found = engine.run(starts, goal, estimate)) return engine.result(std::move(found));
        if (engine.exhausted() || covers(window, engine.outline())) return engine.result(std::nullopt);
        margin *= static_cast<Nm>(constants::search_growth.value);
    }
}

SearchResult find_path(const World& world, const SearchSetup& setup, int net, const std::vector<std::size_t>& sources, const std::vector<std::size_t>& goals) {
    if (sources.empty() || goals.empty()) throw RouteError("route: a path needs a source and a goal");
    return checked(world, setup, net, sources, goals);
}

SearchResult find_plane_drop(const World& world, const SearchSetup& setup, int net, const std::vector<std::size_t>& sources) {
    if (sources.empty()) throw RouteError("route: a plane drop needs a source");
    const Board& board = world.board();
    const NetClass& entry = board.rules.classes[board.nets[static_cast<std::size_t>(net)].net_class];
    const Item& pad = world.item(sources.front());
    const Box bound = pad.shape.bound();
    const Point centre{(bound.x0 + bound.x1) / 2, (bound.y0 + bound.y1) / 2};
    const Nm pitch = setup.pitch, reach = static_cast<Nm>(constants::budget_span.value);
    const Nm column = (centre.x - board.outline.x0 + pitch / 2) / pitch, row = (centre.y - board.outline.y0 + pitch / 2) / pitch;
    SearchResult result;
    std::string refused;
    double refused_at = 0;
    std::size_t tried = 0;
    const auto refuse = [&](Point at, const std::string& why) {
        if (!refused.empty()) return;
        refused = "nearest refused site " + std::to_string(layout::to_mm(at.x)) + "," + std::to_string(layout::to_mm(at.y)) + ": " + why;
        refused_at = length_of(at, centre);
    };
    for (Nm ring = 0; ring * pitch <= reach && tried < static_cast<std::size_t>(constants::drop_sites.value); ++ring)
        for (Nm across = -ring; across <= ring && tried < static_cast<std::size_t>(constants::drop_sites.value); ++across)
            for (Nm down = -ring; down <= ring && tried < static_cast<std::size_t>(constants::drop_sites.value); ++down) {
                if (std::max(std::abs(across), std::abs(down)) != ring) continue;
                const Point at{board.outline.x0 + (column + across) * pitch, board.outline.y0 + (row + down) * pitch};
                const Item probe = via(board, net, at);
                if (!within(probe.shape, board.outline, board.rules.edge_clearance)) continue;
                bool lands = false;
                for (std::size_t layer = probe.first; layer <= probe.last && !lands; ++layer)
                    lands = board.rules.layers[layer].kind == LayerKind::plane && board.rules.layers[layer].holds(net, at, probe.shape.radius + entry.clearance, world.plane(layer));
                if (!lands) continue;
                if (std::any_of(setup.spurned.begin(), setup.spurned.end(), [&](Point spot) { return !apart(probe.shape, disc(spot, probe.shape.radius), 2 * entry.clearance); })) continue;
                const std::vector<std::size_t> met = world.meeting(probe);
                if (std::any_of(met.begin(), met.end(), [&](std::size_t id) { return world.item(id).drill > 0 && world.item(id).shape.core[0] == at; })) continue;
                if (const auto hit = world.conflict(probe)) {
                    refuse(at, hit->edge ? std::string("the board edge")
                                         : std::string(kind_name(world.item(hit->item).kind)) + " " + world.item(hit->item).owner + " of " +
                                               (world.item(hit->item).net == no_net ? std::string("no net") : board.nets[static_cast<std::size_t>(world.item(hit->item).net)].name));
                    continue;
                }
                if (!world.pierces_safely(probe)) {
                    refuse(at, "the pour guard, as a hole there would leave a pour narrower than its current needs");
                    continue;
                }
                ++tried;
                if (std::any_of(sources.begin(), sources.end(), [&](std::size_t id) {
                        const Item& source = world.item(id);
                        return source.first <= probe.last && probe.first <= source.last && touching(probe.shape, source.shape);
                    })) {
                    SearchResult landed = result;
                    landed.path = Path{{via(board, net, at)}, 0, 1, 0};
                    return landed;
                }
                SearchSetup aimed = setup;
                const double away = length_of(at, centre);
                aimed.budget = std::max(static_cast<std::size_t>(constants::budget_floor.value), static_cast<std::size_t>(static_cast<double>(setup.budget) * away / constants::budget_span.value));
                SearchResult found = find_path_to(world, aimed, net, sources, at, pad.first);
                result.opened += found.opened;
                result.exhausted = result.exhausted || found.exhausted;
                result.blockers.insert(result.blockers.end(), found.blockers.begin(), found.blockers.end());
                result.crossed.insert(result.crossed.end(), found.crossed.begin(), found.crossed.end());
                if (found.opened == 0) --tried;
                if (!found.path) continue;
                found.path->items.push_back(via(board, net, at));
                ++found.path->vias;
                found.opened = result.opened;
                return found;
            }
    result.note = tried > 0 ? "no way to any of the " + std::to_string(tried) + " nearest places for a via to its plane"
                            : "no place for a via to its plane within " + std::to_string(layout::to_mm(reach)) + " mm" + (refused.empty() ? "" : ", " + refused + " (" + std::to_string(layout::to_mm(static_cast<Nm>(refused_at))) + " mm away)");
    return result;
}

}
