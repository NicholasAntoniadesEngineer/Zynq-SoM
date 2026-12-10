#include "schgen/route_power.hpp"

#include "schgen/route_ampacity.hpp"
#include "schgen/route_check.hpp"
#include "schgen/route_guard.hpp"
#include "schgen/route_islands.hpp"

#include "schgen/layout_geometry.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <deque>
#include <iomanip>
#include <limits>
#include <map>
#include <queue>
#include <set>
#include <sstream>

namespace schgen::route {
namespace {

constexpr int unowned = -1;
constexpr std::array<std::int64_t, 4> side_x{1, 0, -1, 0}, side_y{0, 1, 0, -1};

struct Grid {
    Point origin;
    Nm cell = 0;
    std::int64_t columns = 0, rows = 0;
    bool inside(std::int64_t column, std::int64_t row) const { return column >= 0 && row >= 0 && column < columns && row < rows; }
    std::size_t index(std::int64_t column, std::int64_t row) const { return static_cast<std::size_t>(row * columns + column); }
    std::int64_t column_of(std::size_t index) const { return static_cast<std::int64_t>(index) % columns; }
    std::int64_t row_of(std::size_t index) const { return static_cast<std::int64_t>(index) / columns; }
    Point centre(std::int64_t column, std::int64_t row) const { return {origin.x + column * cell + cell / 2, origin.y + row * cell + cell / 2}; }
    Point corner(std::int64_t column, std::int64_t row) const { return {origin.x + column * cell, origin.y + row * cell}; }
};

struct Seat {
    std::size_t cell = 0;
    std::string owner;
    bool seated = false;
    double amps = 0;
    bool senses = false;
    std::size_t pin = 0;
};

Point centre_of(const Item& item) {
    const Box bound = item.shape.bound();
    return {(bound.x0 + bound.x1) / 2, (bound.y0 + bound.y1) / 2};
}

Nm apart_from(Point at, const Box& box) {
    const double across = static_cast<double>(std::max<Nm>({0, box.x0 - at.x, at.x - box.x1})), down = static_cast<double>(std::max<Nm>({0, box.y0 - at.y, at.y - box.y1}));
    return static_cast<Nm>(std::llround(std::sqrt(across * across + down * down)));
}

Nm spacing(Point one, Point two) {
    const double across = static_cast<double>(one.x - two.x), down = static_cast<double>(one.y - two.y);
    return static_cast<Nm>(std::llround(std::sqrt(across * across + down * down)));
}

std::vector<Point> simplify_path(const std::vector<Point>& raw) {
    std::vector<Point> pts;
    for (const Point p : raw)
        if (pts.empty() || pts.back() != p) pts.push_back(p);
    std::vector<Point> out;
    for (const Point p : pts) {
        while (out.size() >= 2) {
            const Point a = out[out.size() - 2], b = out.back();
            const __int128 ax = b.x - a.x, ay = b.y - a.y, bx = p.x - b.x, by = p.y - b.y;
            if (ax * by == ay * bx && ax * bx + ay * by >= 0) out.pop_back();
            else break;
        }
        out.push_back(p);
    }
    if (out.size() == 1) out.push_back(out.front());
    return out;
}

std::pair<Nm, Nm> octilinear_step(int ux, int uy, Nm pitch) {
    if (ux == 0 || uy == 0) return {static_cast<Nm>(ux) * pitch, static_cast<Nm>(uy) * pitch};
    Nm diag = static_cast<Nm>(std::llround(static_cast<double>(pitch) * constants::diagonal_share.value));
    while (2 * static_cast<__int128>(diag) * diag < static_cast<__int128>(pitch) * pitch) ++diag;
    return {static_cast<Nm>(ux) * diag, static_cast<Nm>(uy) * diag};
}

using Spot = std::pair<Point, Nm>;

struct Rail {
    int net = no_net;
    std::vector<Seat> seats;
    std::vector<char> open, roomy, broad, wanted, centre, owned, claimed, sensed;
    std::vector<std::int64_t> clearance;
    std::int64_t trunk = 1;
    std::vector<double> draw;
    std::vector<std::int64_t> girth;
    std::vector<std::size_t> parent, trail;
    std::size_t root = 0, sought = 0;
    double heaviest = 0;
    bool settled = false;
};

Box plan_limit(const Board& board) {
    std::optional<Box> widest;
    for (const Layer& layer : board.rules.layers)
        for (const Region& region : layer.regions) {
            if (region.outline.empty()) continue;
            Box hull{region.outline.front().x, region.outline.front().y, region.outline.front().x, region.outline.front().y};
            for (const Point& corner : region.outline) hull = layout::united(hull, Box{corner.x, corner.y, corner.x, corner.y});
            if (!widest || (hull.x1 - hull.x0) * (hull.y1 - hull.y0) > (widest->x1 - widest->x0) * (widest->y1 - widest->y0)) widest = hull;
        }
    if (widest) return *widest;
    const Nm edge = board.rules.edge_clearance;
    return {board.outline.x0 + edge, board.outline.y0 + edge, board.outline.x1 - edge, board.outline.y1 - edge};
}

std::vector<Point> outline_of(const Grid& grid, const std::vector<int>& part, int wanted) {
    using Vertex = std::pair<std::int64_t, std::int64_t>;
    std::multimap<Vertex, Vertex> edges;
    const auto same = [&](std::int64_t column, std::int64_t row) { return grid.inside(column, row) && part[grid.index(column, row)] == wanted; };
    for (std::int64_t row = 0; row < grid.rows; ++row)
        for (std::int64_t column = 0; column < grid.columns; ++column) {
            if (!same(column, row)) continue;
            if (!same(column, row - 1)) edges.emplace(Vertex{column, row}, Vertex{column + 1, row});
            if (!same(column + 1, row)) edges.emplace(Vertex{column + 1, row}, Vertex{column + 1, row + 1});
            if (!same(column, row + 1)) edges.emplace(Vertex{column + 1, row + 1}, Vertex{column, row + 1});
            if (!same(column - 1, row)) edges.emplace(Vertex{column, row + 1}, Vertex{column, row});
        }
    std::vector<Vertex> best;
    __int128 best_area = 0;
    while (!edges.empty()) {
        std::vector<Vertex> loop;
        Vertex from = edges.begin()->first, to = edges.begin()->second;
        const Vertex start = from;
        edges.erase(edges.begin());
        loop.push_back(from);
        while (to != start) {
            loop.push_back(to);
            const auto range = edges.equal_range(to);
            auto pick = range.first;
            std::int64_t pick_turn = 0;
            bool found = false;
            for (auto candidate = range.first; candidate != range.second; ++candidate) {
                const std::int64_t turn = (to.first - from.first) * (candidate->second.second - to.second) - (to.second - from.second) * (candidate->second.first - to.first);
                if (!found || turn > pick_turn) {
                    pick = candidate;
                    pick_turn = turn;
                    found = true;
                }
            }
            if (!found) break;
            from = to;
            to = pick->second;
            edges.erase(pick);
        }
        __int128 area = 0;
        for (std::size_t index = 0, last = loop.size() - 1; index < loop.size(); last = index++)
            area += static_cast<__int128>(loop[last].first) * loop[index].second - static_cast<__int128>(loop[index].first) * loop[last].second;
        if (area < 0) area = -area;
        if (area > best_area) {
            best_area = area;
            best = loop;
        }
    }
    std::vector<Point> outline;
    for (std::size_t index = 0; index < best.size(); ++index) {
        const Vertex& before = best[(index + best.size() - 1) % best.size()];
        const Vertex& here = best[index];
        const Vertex& after = best[(index + 1) % best.size()];
        if ((here.first - before.first) * (after.second - here.second) == (here.second - before.second) * (after.first - here.first)) continue;
        outline.push_back(grid.corner(here.first, here.second));
    }
    return outline;
}

bool lands(const World& world, const std::map<int, std::vector<Box>>& surface_pads, const PlanRules& rules, int net, Point at) {
    const auto own = surface_pads.find(net);
    if (!rules.pad_vias && own != surface_pads.end())
        for (const Box& box : own->second)
            if (at.x >= box.x0 && at.x <= box.x1 && at.y >= box.y0 && at.y <= box.y1) return false;
    const Item probe = via(world.board(), net, at);
    return within(probe.shape, world.board().outline, world.board().rules.edge_clearance) && world.conflicts(probe).empty();
}

LayerSurvey build_layer_survey(const World& world, std::size_t layer, Nm cell, Nm clearance) {
    const Board& board = world.board();
    const Box limit = plan_limit(board);
    const Grid grid{{limit.x0, limit.y0}, cell, (limit.x1 - limit.x0) / cell, (limit.y1 - limit.y0) / cell};
    LayerSurvey out;
    out.origin = grid.origin;
    out.cell = grid.cell;
    out.columns = grid.columns;
    out.rows = grid.rows;
    out.clearance = clearance;
    if (grid.columns <= 0 || grid.rows <= 0) return out;
    const std::size_t cells = static_cast<std::size_t>(grid.columns * grid.rows);
    out.shut.assign(cells, 0);
    out.foreign.assign(cells, {});
    std::vector<std::size_t> scratch;
    for (std::int64_t row = 0; row < grid.rows; ++row)
        for (std::int64_t column = 0; column < grid.columns; ++column) {
            const std::size_t at = grid.index(column, row);
            const Point centre = grid.centre(column, row);
            for (const Box& box : board.rules.layers[layer].voids)
                if (centre.x >= box.x0 - cell && centre.x <= box.x1 + cell && centre.y >= box.y0 - cell && centre.y <= box.y1 + cell) out.shut[at] = 1;
            world.conflicts_into(Item{ItemKind::track, no_net, layer, layer, disc(centre, cell / 2), 0, {}, clearance}, scratch);
            for (const std::size_t id : scratch) {
                const int net = world.item(id).net;
                if (net == no_net) out.shut[at] = 1;
                else if (std::find(out.foreign[at].begin(), out.foreign[at].end(), net) == out.foreign[at].end()) out.foreign[at].push_back(net);
            }
        }
    return out;
}

class Planner {
public:
    Planner(const World& world, const PowerSite& site, std::size_t layer, const std::vector<int>& nets, Nm cell, const PowerVariant& variant, const PlanRules& rules)
        : world_(world), board_(world.board()), site_(site), variant_(variant), rules_(rules), layer_(layer) {
        if (rules.clearance < 0 || rules.least < 0) throw RouteError("route: the clearance and the narrowest copper of the pours a power plan lays cannot be negative");
        const Box limit = plan_limit(board_);
        grid_ = Grid{{limit.x0, limit.y0}, cell, (limit.x1 - limit.x0) / cell, (limit.y1 - limit.y0) / cell};
        if (grid_.columns <= 0 || grid_.rows <= 0) throw RouteError("route: the board is smaller than one cell of the power plan");
        cells_ = static_cast<std::size_t>(grid_.columns * grid_.rows);
        keep_ = rules.clearance;
        solid_ = std::max<std::int64_t>(1, (rules.least + std::max<Nm>(0, keep_ - cell) + cell - 1) / cell);
        const Nm fine = static_cast<Nm>(constants::island_cell.value);
        loss_ = 2 * (rules.least / 2 / fine) * fine + 2 * static_cast<Nm>(constants::current_cell.value);
        rails_.resize(nets.size());
        for (std::size_t rail = 0; rail < nets.size(); ++rail) {
            rails_[rail].net = nets[rail];
            rail_of_[nets[rail]] = rail;
        }
        gather();
    }

    PowerPlan run() {
        survey();
        seat();
        open_up();
        keep_widest();
        open_up();
        claims_.assign(cells_, 0);
        firm_.assign(cells_, 0);
        memory_.assign(cells_, 0);
        for (Rail& rail : rails_) grow(rail);
        std::vector<std::size_t> disputed;
        for (std::size_t round = 0; round < static_cast<std::size_t>(constants::power_rounds.value); ++round) {
            const std::size_t count = contested();
            disputed.push_back(count);
            if (count == 0) break;
            press_ *= variant_.press;
            for (Rail& rail : rails_) {
                lift(rail);
                grow(rail);
            }
        }
        std::vector<std::size_t> order(rails_.size());
        for (std::size_t index = 0; index < order.size(); ++index) order[index] = index;
        for (Rail& rail : rails_) lift(rail);
        for (Rail& rail : rails_) rail.settled = true;
        std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
            const Rail& one = rails_[a];
            const Rail& two = rails_[b];
            if ((one.trunk > least_) != (two.trunk > least_)) return one.trunk > least_;
            if (variant_.settle_laid) return false;
            return one.trunk > least_ && one.trunk != two.trunk ? one.trunk > two.trunk : one.sought > two.sought;
        });
        for (const std::size_t index : order) {
            Rail& rail = rails_[index];
            if (!root_again(rail)) continue;
            reach(rail, std::numeric_limits<std::size_t>::max());
            swell(rail);
        }
        PowerPlan plan = spread();
        plan.disputed = std::move(disputed);
        return plan;
    }

private:
    template <typename Visit>
    void within(std::size_t at, std::int64_t reach, Visit visit) const {
        const std::int64_t column = grid_.column_of(at), row = grid_.row_of(at);
        for (std::int64_t down = -reach; down <= reach; ++down)
            for (std::int64_t across = -reach; across <= reach; ++across)
                if (grid_.inside(column + across, row + down)) visit(grid_.index(column + across, row + down));
    }

    template <typename Visit>
    void around(std::size_t at, Visit visit) const {
        within(at, 1, visit);
    }

    bool bare(const Rail& rail, std::size_t at) const {
        return !survey_->shut[at] && !rail.sensed[at] && std::none_of(survey_->foreign[at].begin(), survey_->foreign[at].end(), [&](int other) { return other != rail.net; });
    }

    void survey() {
        const auto found = site_.surveys.find(layer_);
        if (found != site_.surveys.end() && found->second && world_.size() == board_.fixed.size() && found->second->origin == grid_.origin && found->second->cell == grid_.cell &&
            found->second->columns == grid_.columns && found->second->rows == grid_.rows && found->second->clearance == keep_) {
            survey_ = found->second.get();
            return;
        }
        local_survey_ = build_layer_survey(world_, layer_, grid_.cell, keep_);
        survey_ = &local_survey_;
    }

    bool clear_of(const Item& item, const std::vector<Item>& near) const {
        for (const Item& other : near) {
            if (other.last < item.first || item.last < other.first) continue;
            if (other.net != item.net && !apart(item.shape, other.shape, board_.rules.between(item, other, board_.nets))) return false;
            if (item.drill > 0 && other.drill > 0 && !apart(disc(item.shape.core[0], item.drill / 2), disc(other.shape.core[0], other.drill / 2), board_.rules.hole_spacing)) return false;
        }
        return true;
    }

    std::optional<PinDrop> drop_for(const PourLoad& load, const std::vector<int>& owner, const Layer& on, const PlaneGrid& grid, const Islands& islands, const std::vector<PinDrop>& chosen,
                                    std::deque<Item>& made) const {
        const double amps = std::abs(load.amps);
        const Nm reach = needs_of(amps);
        if (amps == 0 || reach <= rules_.least) return std::nullopt;
        const auto pad = std::find_if(load.pads.begin(), load.pads.end(), [&](const Item* item) {
            return item->first == item->last && (item->first == 0 || item->first + 1 == board_.rules.layers.size());
        });
        if (pad == load.pads.end()) return std::nullopt;
        double opposite = 0;
        std::vector<const Item*> far;
        for (const PourLoad& other : loads_) {
            if (other.net != load.net || other.amps == 0 || (other.amps > 0) == (load.amps > 0)) continue;
            opposite += std::abs(other.amps);
            for (const Item* item : other.drills)
                if (item->first <= layer_ && layer_ <= item->last) far.push_back(item);
        }
        if (opposite == 0) return std::nullopt;
        const Nm needs = needs_of(std::min(amps, opposite));
        const std::size_t face = (*pad)->first;
        const Layer& skin = board_.rules.layers[face];
        if (skin.copper <= 0) throw RouteError("route: rail currents are stated, but not the copper thickness of " + skin.name + ", so the copper that takes a pin's current to its vias cannot be sized");
        const NetClass& entry = board_.rules.classes[board_.nets[static_cast<std::size_t>(load.net)].net_class];
        const Nm width = std::max(width_for(amps, skin.copper, false), entry.track);
        const ViaKind& kind = via_kind(load.net);
        const std::size_t count = vias_for(amps, kind.drill);
        const Nm closest = kind.drill + board_.rules.hole_spacing, depth = (needs + loss_ + 1) / 2, margin = landing_margin(load.net);
        const Nm widest = count > 1 ? std::max(closest, needs / static_cast<Nm>(count - 1)) : closest;
        const Box box = (*pad)->shape.bound();
        const Point from = centre_of(**pad);
        const bool tapped = std::any_of(board_.taps.begin(), board_.taps.end(), [&](const auto& tap) { return tap.second == (*pad)->owner; });
        const Nm sense_gap = entry.clearance + (board_.rules.least_track + 1) / 2;
        const int self = static_cast<int>(rail_of_.at(load.net));
        const std::int64_t first_column = std::max<std::int64_t>(0, (box.x0 - reach - grid_.origin.x) / grid_.cell), last_column = std::min(grid_.columns - 1, (box.x1 + reach - grid_.origin.x) / grid_.cell);
        const std::int64_t first_row = std::max<std::int64_t>(0, (box.y0 - reach - grid_.origin.y) / grid_.cell), last_row = std::min(grid_.rows - 1, (box.y1 + reach - grid_.origin.y) / grid_.cell);
        std::vector<std::pair<Nm, std::size_t>> cells;
        const std::int64_t stride = static_cast<std::int64_t>(constants::drop_stride.value);
        for (std::int64_t row = first_row; row <= last_row; ++row)
            for (std::int64_t column = first_column; column <= last_column; ++column) {
                const std::size_t at = grid_.index(column, row);
                if (owner[at] != self) continue;
                const Nm away = apart_from(grid_.centre(column, row), box);
                if (away > reach) continue;
                if (away > 4 * grid_.cell && ((row - first_row) % stride != 0 || (column - first_column) % stride != 0)) continue;
                cells.emplace_back(away, at);
            }
        std::stable_sort(cells.begin(), cells.end(), [](const auto& one, const auto& other) { return one.first < other.first; });
        std::vector<Item> near = drop_items(board_, chosen);
        near.insert(near.end(), site_.held.begin(), site_.held.end());
        const std::size_t steps = static_cast<std::size_t>((widest - closest) / grid_.cell);
        const auto evaluate_drop = [&](Point start, Point anchor, Nm step_x, Nm step_y, const std::vector<Point>& prefix) -> std::optional<PinDrop> {
            std::vector<Point> vias;
            vias.reserve(count);
            for (std::size_t step = 0; step < count; ++step) {
                const Point spot{start.x + static_cast<Nm>(step) * step_x, start.y + static_cast<Nm>(step) * step_y};
                if (!fits(load.net, spot) || !on.holds(load.net, spot, margin, &grid) || !clear_of(via(board_, load.net, spot), near)) return std::nullopt;
                vias.push_back(spot);
            }
            std::vector<Point> raw = prefix;
            raw.push_back(vias.back());
            std::vector<Point> path = simplify_path(raw);
            std::vector<Item> feeders;
            feeders.reserve(path.size() - 1);
            for (std::size_t idx = 0; idx + 1 < path.size(); ++idx) {
                Item seg{ItemKind::track, load.net, face, face, capsule(path[idx], path[idx + 1], (width + 1) / 2), 0, {}, 0};
                if (!schgen::route::within(seg.shape, board_.outline, board_.rules.edge_clearance) || !world_.conflicts(seg).empty() || !clear_of(seg, near)) return std::nullopt;
                feeders.push_back(std::move(seg));
            }
            if (tapped) {
                const std::array pad_corners{Point{box.x0, box.y0}, Point{box.x1, box.y0}, Point{box.x1, box.y1}, Point{box.x0, box.y1}};
                const bool sense_open = std::any_of(pad_corners.begin(), pad_corners.end(), [&](Point corner) {
                    return std::all_of(feeders.begin(), feeders.end(), [&](const Item& seg) { return apart(seg.shape, disc(corner, 0), sense_gap); });
                });
                if (!sense_open) return std::nullopt;
            }
            std::vector<const Item*> sources;
            Box hull{start.x, start.y, start.x, start.y};
            for (const Point spot : vias) {
                made.push_back(via(board_, load.net, spot));
                sources.push_back(&made.back());
                hull = layout::united(hull, Box{spot.x, spot.y, spot.x, spot.y});
            }
            const std::vector<std::size_t> under = islands.under(*sources.front());
            if (under.empty()) return std::nullopt;
            const Nm out = kind.pad / 2 + depth;
            const Point corners[] = {{hull.x0 - out, hull.y0 - out}, {hull.x1 + out, hull.y0 - out}, {hull.x1 + out, hull.y1 + out}, {hull.x0 - out, hull.y1 + out}};
            std::vector<const Item*> sinks = far;
            for (std::size_t side = 0; side < std::size(corners); ++side) {
                made.push_back(Item{ItemKind::track, load.net, layer_, layer_, capsule(corners[side], corners[(side + 1) % std::size(corners)], 0), 0, {}, 0});
                sinks.push_back(&made.back());
            }
            const Nm edge = static_cast<Nm>(constants::current_cell.value);
            const Box window{hull.x0 - out - edge, hull.y0 - out - edge, hull.x1 + out + edge, hull.y1 + out + edge};
            const Nm has = islands.width_between(under.front(), sources, sinks, needs, nullptr, &window);
            return PinDrop{load.net, (*pad)->owner, face, anchor, width, needs, has, std::move(vias), std::move(path)};
        };
        const auto search_spread = [&](const auto& make_at, std::optional<PinDrop>& best, bool& legal_found) -> std::optional<PinDrop> {
            for (std::size_t spread = steps + 1; spread-- > 0;) {
                const std::optional<PinDrop> line = make_at(closest + static_cast<Nm>(spread) * grid_.cell);
                if (!line) continue;
                legal_found = true;
                if (!best || line->has > best->has) best = line;
                if (line->has < needs) break;
                std::size_t low = 0, high = spread;
                std::optional<PinDrop> kept = line;
                while (low < high) {
                    const std::size_t mid = low + (high - low) / 2;
                    const std::optional<PinDrop> closer = make_at(closest + static_cast<Nm>(mid) * grid_.cell);
                    if (closer && closer->has >= needs) {
                        kept = closer;
                        high = mid;
                    } else {
                        low = mid + 1;
                    }
                }
                return kept;
            }
            return std::nullopt;
        };
        const std::array cardinal_dirs{std::pair<int, int>{1, 0}, std::pair<int, int>{-1, 0}, std::pair<int, int>{0, 1}, std::pair<int, int>{0, -1}};
        const std::array diagonal_dirs{std::pair<int, int>{1, 1}, std::pair<int, int>{1, -1}, std::pair<int, int>{-1, 1}, std::pair<int, int>{-1, -1}};
        std::optional<PinDrop> best;
        const std::size_t limit = static_cast<std::size_t>(constants::drop_trials.value);
        const Nm half_w = (box.x1 - box.x0) / 2, half_h = (box.y1 - box.y0) / 2;
        const Nm max_ray = reach + std::max(box.x1 - box.x0, box.y1 - box.y0);
        for (const bool diagonal : {false, true}) {
            const auto& dirs = diagonal ? diagonal_dirs : cardinal_dirs;
            struct RaySpot {
                Nm away = 0;
                Point start;
                Point anchor;
                int ux = 0, uy = 0;
            };
            std::vector<RaySpot> ray_spots;
            for (const auto& [ux, uy] : dirs) {
                Point anchor = from;
                if (tapped) {
                    if (!diagonal) {
                        anchor = {std::clamp(from.x + static_cast<Nm>(ux) * half_w, box.x0, box.x1), std::clamp(from.y + static_cast<Nm>(uy) * half_h, box.y0, box.y1)};
                    } else {
                        const Nm shift = std::min(half_w, half_h);
                        anchor = {from.x + static_cast<Nm>(ux) * shift, from.y + static_cast<Nm>(uy) * shift};
                    }
                }
                for (Nm dist = grid_.cell; dist <= max_ray; dist += grid_.cell) {
                    const Nm delta = diagonal ? static_cast<Nm>(std::llround(static_cast<double>(dist) * constants::diagonal_share.value)) : dist;
                    const Point start{from.x + static_cast<Nm>(ux) * delta, from.y + static_cast<Nm>(uy) * delta};
                    const Nm away = apart_from(start, box);
                    if (away > reach) break;
                    if (static_cast<__int128>(start.x - anchor.x) * ux + static_cast<__int128>(start.y - anchor.y) * uy < 0) continue;
                    if (start.x < grid_.origin.x || start.y < grid_.origin.y) continue;
                    const std::int64_t col = (start.x - grid_.origin.x) / grid_.cell, row = (start.y - grid_.origin.y) / grid_.cell;
                    if (!grid_.inside(col, row) || owner[grid_.index(col, row)] != self) continue;
                    ray_spots.push_back({away, start, anchor, ux, uy});
                }
            }
            std::stable_sort(ray_spots.begin(), ray_spots.end(), [](const RaySpot& one, const RaySpot& other) { return one.away < other.away; });
            std::vector<Point> tried_starts;
            for (const RaySpot& spot : ray_spots) {
                if (tried_starts.size() >= limit) break;
                if (std::any_of(tried_starts.begin(), tried_starts.end(), [&](Point done) { return spacing(done, spot.start) < kind.pad; })) continue;
                bool legal_found = false;
                const std::vector<Point> prefix{spot.anchor, spot.start};
                if (std::optional<PinDrop> kept = search_spread(
                        [&](Nm pitch) {
                            const auto [step_x, step_y] = octilinear_step(spot.ux, spot.uy, pitch);
                            return evaluate_drop(spot.start, spot.anchor, step_x, step_y, prefix);
                        },
                        best, legal_found))
                    return kept;
                if (legal_found) tried_starts.push_back(spot.start);
            }
        }
        std::vector<Point> tried_starts;
        for (const auto& [away, at] : cells) {
            if (tried_starts.size() >= limit) break;
            const Point start = grid_.centre(grid_.column_of(at), grid_.row_of(at));
            if (std::any_of(tried_starts.begin(), tried_starts.end(), [&](Point done) { return spacing(done, start) < kind.pad; })) continue;
            const Nm dx = start.x - from.x, dy = start.y - from.y;
            if (dx == 0 && dy == 0) continue;
            Point anchor = from;
            if (tapped) {
                if (std::abs(dx) > std::abs(dy)) anchor = {dx > 0 ? box.x1 : box.x0, from.y};
                else if (std::abs(dy) > std::abs(dx)) anchor = {from.x, dy > 0 ? box.y1 : box.y0};
                else {
                    const Nm shift = std::min(half_w, half_h);
                    anchor = {from.x + (dx > 0 ? shift : -shift), from.y + (dy > 0 ? shift : -shift)};
                }
            }
            const Nm ex = start.x - anchor.x, ey = start.y - anchor.y;
            const Nm ax = std::abs(ex), ay = std::abs(ey);
            std::vector<std::vector<Point>> prefixes;
            if (ax == 0 || ay == 0 || ax == ay) {
                prefixes.push_back({anchor, start});
            } else {
                const Nm diag = std::min(ax, ay);
                const Nm sx = ex > 0 ? 1 : -1, sy = ey > 0 ? 1 : -1;
                prefixes.push_back({anchor, {anchor.x + sx * diag, anchor.y + sy * diag}, start});
                const Point card_elbow = ax > ay ? Point{anchor.x + sx * (ax - diag), anchor.y} : Point{anchor.x, anchor.y + sy * (ay - diag)};
                prefixes.push_back({anchor, card_elbow, start});
            }
            bool legal_found = false;
            for (const bool diagonal : {false, true}) {
                std::vector<std::pair<int, int>> ordered_dirs;
                for (const auto& dir : (diagonal ? diagonal_dirs : cardinal_dirs)) ordered_dirs.push_back(dir);
                std::stable_sort(ordered_dirs.begin(), ordered_dirs.end(), [&](const auto& a, const auto& b) {
                    return static_cast<__int128>(a.first) * ex + static_cast<__int128>(a.second) * ey > static_cast<__int128>(b.first) * ex + static_cast<__int128>(b.second) * ey;
                });
                for (const auto& dir : ordered_dirs)
                    for (const std::vector<Point>& prefix : prefixes) {
                        if (std::optional<PinDrop> kept = search_spread(
                                [&](Nm pitch) {
                                    const auto [step_x, step_y] = octilinear_step(dir.first, dir.second, pitch);
                                    return evaluate_drop(start, anchor, step_x, step_y, prefix);
                                },
                                best, legal_found))
                            return kept;
                    }
            }
            if (legal_found) tried_starts.push_back(start);
        }
        const auto line_at = [&](Point start, double across, double down, double length, Nm pitch) -> std::optional<PinDrop> {
            Nm step_x = static_cast<Nm>(std::llround(static_cast<double>(pitch) * across / length)), step_y = static_cast<Nm>(std::llround(static_cast<double>(pitch) * down / length));
            while (static_cast<__int128>(step_x) * step_x + static_cast<__int128>(step_y) * step_y < static_cast<__int128>(pitch) * pitch) {
                if (std::abs(step_x) >= std::abs(step_y)) step_x += step_x < 0 ? -1 : 1;
                else step_y += step_y < 0 ? -1 : 1;
            }
            Point anchor = from;
            if (tapped) {
                const Nm shift_x = static_cast<Nm>(std::llround(static_cast<double>(half_w) * across / length));
                const Nm shift_y = static_cast<Nm>(std::llround(static_cast<double>(half_h) * down / length));
                anchor = {std::clamp(from.x + shift_x, box.x0, box.x1), std::clamp(from.y + shift_y, box.y0, box.y1)};
            }
            return evaluate_drop(start, anchor, step_x, step_y, {anchor});
        };
        tried_starts.clear();
        for (const auto& [away, at] : cells) {
            if (tried_starts.size() >= limit) break;
            const Point start = grid_.centre(grid_.column_of(at), grid_.row_of(at));
            if (std::any_of(tried_starts.begin(), tried_starts.end(), [&](Point done) { return spacing(done, start) < kind.pad; })) continue;
            const double across = static_cast<double>(start.x - from.x), down = static_cast<double>(start.y - from.y), length = std::hypot(across, down);
            if (length == 0) continue;
            bool legal_found = false;
            if (std::optional<PinDrop> kept = search_spread([&](Nm pitch) { return line_at(start, across, down, length, pitch); }, best, legal_found)) return kept;
            if (legal_found) tried_starts.push_back(start);
        }
        return best;
    }

    void seat() {
        seat_of_.assign(cells_, unowned);
        for (const Item& item : board_.fixed)
            if (item.kind == ItemKind::pad) ++pads_of_[item.owner];
        for (std::size_t index = 0; index < rails_.size(); ++index) {
            Rail& rail = rails_[index];
            const int self = static_cast<int>(index);
            rail.sensed.assign(cells_, 0);
            const NetClass& entry = board_.rules.classes[board_.nets[static_cast<std::size_t>(rail.net)].net_class];
            const Nm clear = board_.rules.vias[entry.via].pad + 2 * entry.clearance + grid_.cell;
            for (const Item& item : board_.fixed) {
                if (item.kind != ItemKind::pad || item.net != rail.net || board_.taps.count(item.owner) == 0) continue;
                const Box bound = item.shape.bound();
                for (std::int64_t row = (bound.y0 - clear - grid_.origin.y) / grid_.cell; row <= (bound.y1 + clear - grid_.origin.y) / grid_.cell; ++row)
                    for (std::int64_t column = (bound.x0 - clear - grid_.origin.x) / grid_.cell; column <= (bound.x1 + clear - grid_.origin.x) / grid_.cell; ++column)
                        if (grid_.inside(column, row)) rail.sensed[grid_.index(column, row)] = 1;
            }
            for (const Item& item : board_.fixed) {
                if (item.kind != ItemKind::pad || item.net != rail.net) continue;
                const Point centre = centre_of(item);
                const std::int64_t column = (centre.x - grid_.origin.x) / grid_.cell, row = (centre.y - grid_.origin.y) / grid_.cell;
                const auto stated = board_.pin_current.find(item.owner);
                Seat seat{0, item.owner, false, stated == board_.pin_current.end() ? 0 : stated->second / static_cast<double>(pads_of_[item.owner]), board_.taps.count(item.owner) != 0,
                          grid_.index(std::clamp<std::int64_t>(column, 0, grid_.columns - 1), std::clamp<std::int64_t>(row, 0, grid_.rows - 1))};
                if (seat.senses) {
                    rail.seats.push_back(std::move(seat));
                    continue;
                }
                for (std::int64_t ring = 0; ring <= static_cast<std::int64_t>(constants::power_seek.value) && !seat.seated; ++ring)
                    for (std::int64_t down = -ring; down <= ring && !seat.seated; ++down)
                        for (std::int64_t across = -ring; across <= ring && !seat.seated; ++across) {
                            if (std::max(std::abs(down), std::abs(across)) != ring || !grid_.inside(column + across, row + down)) continue;
                            const std::size_t at = grid_.index(column + across, row + down);
                            bool clear = bare(rail, at);
                            around(at, [&](std::size_t beside) { clear = clear && (seat_of_[beside] == unowned || seat_of_[beside] == self); });
                            if (!clear) continue;
                            seat.cell = at;
                            seat.seated = true;
                        }
                if (seat.seated) seat_of_[seat.cell] = self;
                rail.seats.push_back(std::move(seat));
            }
        }
    }

    void open_up() {
        for (std::size_t index = 0; index < rails_.size(); ++index) {
            Rail& rail = rails_[index];
            const int self = static_cast<int>(index);
            rail.open.assign(cells_, 0);
            rail.roomy.assign(cells_, 0);
            rail.wanted.assign(cells_, 0);
            for (std::size_t at = 0; at < cells_; ++at) {
                bool clear = bare(rail, at);
                if (clear) around(at, [&](std::size_t beside) { clear = clear && (seat_of_[beside] == unowned || seat_of_[beside] == self); });
                rail.open[at] = clear;
            }
            rail.sought = 0;
            rail.draw.assign(cells_, 0);
            double fed = 0;
            for (const Seat& seat : rail.seats)
                if (seat.seated) {
                    rail.wanted[seat.cell] = 1;
                    rail.draw[seat.cell] += seat.amps;
                    fed += std::max(seat.amps, 0.0);
                    ++rail.sought;
                }
            rail.trunk = girth_for(fed);
            widen(rail);
        }
    }

    void widen(Rail& rail) {
        const std::int64_t cols = grid_.columns, rows = grid_.rows;
        const std::int64_t inf = cols + rows + 1;
        rail.clearance.assign(cells_, inf);
        for (std::int64_t row = 0; row < rows; ++row)
            for (std::int64_t col = 0; col < cols; ++col) {
                const std::size_t at = grid_.index(col, row);
                if (!rail.open[at]) {
                    rail.clearance[at] = 0;
                    continue;
                }
                std::int64_t best = std::min({col + 1, cols - col, row + 1, rows - row});
                if (col > 0) best = std::min(best, rail.clearance[grid_.index(col - 1, row)] + 1);
                if (row > 0) best = std::min(best, rail.clearance[grid_.index(col, row - 1)] + 1);
                if (col > 0 && row > 0) best = std::min(best, rail.clearance[grid_.index(col - 1, row - 1)] + 1);
                if (col + 1 < cols && row > 0) best = std::min(best, rail.clearance[grid_.index(col + 1, row - 1)] + 1);
                rail.clearance[at] = best;
            }
        for (std::int64_t row = rows - 1; row >= 0; --row)
            for (std::int64_t col = cols - 1; col >= 0; --col) {
                const std::size_t at = grid_.index(col, row);
                std::int64_t best = rail.clearance[at];
                if (col + 1 < cols) best = std::min(best, rail.clearance[grid_.index(col + 1, row)] + 1);
                if (row + 1 < rows) best = std::min(best, rail.clearance[grid_.index(col, row + 1)] + 1);
                if (col + 1 < cols && row + 1 < rows) best = std::min(best, rail.clearance[grid_.index(col + 1, row + 1)] + 1);
                if (col > 0 && row + 1 < rows) best = std::min(best, rail.clearance[grid_.index(col - 1, row + 1)] + 1);
                rail.clearance[at] = best;
            }
        rail.roomy.assign(cells_, 0);
        rail.broad.assign(cells_, 0);
        for (std::size_t at = 0; at < cells_; ++at) {
            if (rail.clearance[at] > least_) rail.roomy[at] = 1;
            if (rail.clearance[at] > rail.trunk) rail.broad[at] = 1;
        }
    }

    bool inner() const { return layer_ > 0 && layer_ + 1 < board_.rules.layers.size(); }

    Nm needs_of(double amps) const { return width_for(amps, board_.rules.layers[layer_].copper, inner()); }

    std::int64_t girth_for(double amps) const {
        const Nm needed = needs_of(amps);
        if (needed == 0) return least_;
        const Nm target = needed + loss_;
        return std::max<std::int64_t>(least_, ((target + grid_.cell - 1) / grid_.cell) / 2);
    }

    const ViaKind& via_kind(int net) const { return board_.rules.vias[board_.rules.classes[board_.nets[static_cast<std::size_t>(net)].net_class].via]; }

    Nm landing_margin(int net) const { return via_kind(net).pad / 2 + board_.rules.classes[board_.nets[static_cast<std::size_t>(net)].net_class].clearance; }

    void gather() {
        if (site_.reach != static_cast<Nm>(constants::power_seek.value) * grid_.cell) throw RouteError("route: the landing places of the power site were found for another cell size than the plan's");
        for (std::size_t index = 0; index < site_.loads.size(); ++index) {
            if (rail_of_.count(site_.loads[index].net) == 0) continue;
            loads_.push_back(site_.loads[index]);
            landings_.push_back(site_.landings[index]);
        }
        for (const auto& entry : rail_of_) {
            const int net = entry.first;
            if (std::none_of(loads_.begin(), loads_.end(), [&](const PourLoad& load) { return load.net == net; }) &&
                std::any_of(board_.fixed.begin(), board_.fixed.end(), [&](const Item& item) { return item.kind == ItemKind::pad && item.net == net; }))
                throw RouteError("route: the power site was found without the rail " + board_.nets[static_cast<std::size_t>(net)].name);
        }
        carrying_ = std::any_of(loads_.begin(), loads_.end(), [](const PourLoad& load) { return load.amps != 0; });
    }

    bool fits(int net, Point at) const { return lands(world_, site_.surface_pads, rules_, net, at); }

    std::vector<Spot> far_spots(const PourLoad& load, int self, const std::vector<int>& owner, const Layer& on, const PlaneGrid& grid) const {
        Box box = load.pads.front()->shape.bound();
        for (const Item* pad : load.pads) box = layout::united(box, pad->shape.bound());
        std::vector<std::pair<Nm, std::size_t>> cells;
        for (std::size_t at = 0; at < cells_; ++at)
            if (owner[at] == self) cells.emplace_back(apart_from(grid_.centre(grid_.column_of(at), grid_.row_of(at)), box), at);
        std::stable_sort(cells.begin(), cells.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        const Nm margin = landing_margin(load.net);
        for (const auto& [distance, at] : cells) {
            const Point first = grid_.centre(grid_.column_of(at), grid_.row_of(at));
            if (!on.holds(load.net, first, margin, &grid) || !fits(load.net, first)) continue;
            const ViaKind& kind = via_kind(load.net);
            const Nm step = static_cast<Nm>(constants::current_cell.value);
            const Nm reach = static_cast<Nm>(vias_for(std::abs(load.amps), kind.drill)) * (kind.drill + board_.rules.hole_spacing);
            std::vector<Spot> spots;
            for (Nm y = first.y - reach; y <= first.y + reach; y += step)
                for (Nm x = first.x - reach; x <= first.x + reach; x += step) {
                    const Point at{x, y};
                    const Nm away = apart_from(at, box);
                    if (spacing(at, first) > reach || away > distance + kind.pad + reach || !on.holds(load.net, at, margin, &grid) || !fits(load.net, at)) continue;
                    spots.emplace_back(at, away);
                }
            return spots;
        }
        return {};
    }

    template <typename Passable>
    std::vector<int> groups_of(const Rail& rail, Passable passable, std::vector<std::size_t>& held) const {
        std::vector<int> group(cells_, unowned);
        for (const Seat& from : rail.seats) {
            if (!from.seated || group[from.cell] != unowned || !passable(from.cell)) continue;
            const int id = static_cast<int>(held.size());
            held.push_back(0);
            std::deque<std::size_t> open{from.cell};
            group[from.cell] = id;
            while (!open.empty()) {
                const std::size_t at = open.front();
                open.pop_front();
                for (std::size_t side = 0; side < side_x.size(); ++side) {
                    const std::int64_t column = grid_.column_of(at) + side_x[side], row = grid_.row_of(at) + side_y[side];
                    if (!grid_.inside(column, row)) continue;
                    const std::size_t next = grid_.index(column, row);
                    if (group[next] != unowned || !passable(next)) continue;
                    group[next] = id;
                    open.push_back(next);
                }
            }
        }
        for (const Seat& seat : rail.seats)
            if (seat.seated && group[seat.cell] != unowned) ++held[static_cast<std::size_t>(group[seat.cell])];
        return group;
    }

    void root_in(Rail& rail, const std::vector<int>& group, int widest) {
        bool rooted = false;
        double most = 0;
        for (const Seat& seat : rail.seats) {
            if (!seat.seated || group[seat.cell] != widest || (rooted && seat.amps <= most)) continue;
            rail.root = seat.cell;
            most = seat.amps;
            rooted = true;
        }
    }

    void keep_widest() {
        for (Rail& rail : rails_) {
            std::vector<std::size_t> held;
            const std::vector<int> group = groups_of(rail, [&](std::size_t at) { return rail.roomy[at] || rail.wanted[at]; }, held);
            if (held.empty()) continue;
            const int widest = static_cast<int>(std::max_element(held.begin(), held.end()) - held.begin());
            for (Seat& seat : rail.seats)
                if (seat.seated && group[seat.cell] != widest) {
                    seat.seated = false;
                    seat_of_[seat.cell] = unowned;
                }
            root_in(rail, group, widest);
        }
    }

    bool root_again(Rail& rail) {
        std::vector<std::size_t> held;
        const std::vector<int> group = groups_of(rail, [&](std::size_t at) {
            if (rail.wanted[at]) return barred(rail, at) == 0;
            if (!rail.roomy[at]) return false;
            int shut = 0;
            within(at, least_, [&](std::size_t beside) { shut += barred(rail, beside); });
            return shut == 0;
        }, held);
        if (held.empty()) return false;
        root_in(rail, group, static_cast<int>(std::max_element(held.begin(), held.end()) - held.begin()));
        return true;
    }

    void lift(Rail& rail) {
        for (std::size_t at = 0; at < cells_; ++at)
            if (!rail.claimed.empty() && rail.claimed[at]) {
                --claims_[at];
                if (rail.settled) --firm_[at];
            }
        rail.centre.assign(cells_, 0);
        rail.owned.assign(cells_, 0);
        rail.claimed.assign(cells_, 0);
        rail.heaviest = 0;
        rail.girth.assign(cells_, 0);
        rail.parent.assign(cells_, 0);
        rail.trail.clear();
    }

    int others(const Rail& rail, std::size_t at) const { return claims_[at] - (rail.claimed[at] ? 1 : 0); }
    int barred(const Rail& rail, std::size_t at) const { return rail.settled ? firm_[at] - (rail.claimed[at] ? 1 : 0) : 0; }

    void own(Rail& rail, std::size_t at) {
        if (!rail.open[at] || rail.owned[at] || barred(rail, at) > 0) return;
        rail.owned[at] = 1;
        around(at, [&](std::size_t beside) {
            if (rail.claimed[beside]) return;
            rail.claimed[beside] = 1;
            ++claims_[beside];
            if (rail.settled) ++firm_[beside];
        });
    }

    void take(Rail& rail, std::size_t centre) {
        rail.centre[centre] = 1;
        if (rail.wanted[centre]) own(rail, centre);
        else within(centre, least_, [&](std::size_t at) { own(rail, at); });
    }

    std::size_t reach(Rail& rail, std::size_t most) {
        if (rail.centre.empty()) lift(rail);
        if (rail.sought == 0) return 0;
        if (summed_.size() != cells_) {
            summed_.assign(cells_, 0);
            crowding_.assign(cells_, {});
            sweep_ = 0;
        }
        if (++sweep_ == 0) {
            std::fill(summed_.begin(), summed_.end(), 0);
            sweep_ = 1;
        }
        using Entry = std::pair<double, std::size_t>;
        std::priority_queue<Entry, std::vector<Entry>, std::greater<Entry>> open;
        if (cost_.size() != cells_) {
            cost_.assign(cells_, std::numeric_limits<double>::infinity());
            came_.assign(cells_, 0);
            cost_stamp_.assign(cells_, 0);
            cost_epoch_ = 0;
        }
        if (++cost_epoch_ == 0) {
            std::fill(cost_stamp_.begin(), cost_stamp_.end(), 0);
            cost_epoch_ = 1;
        }
        const auto cost_of = [&](std::size_t at) { return cost_stamp_[at] == cost_epoch_ ? cost_[at] : std::numeric_limits<double>::infinity(); };
        const auto set_cost = [&](std::size_t at, double value) {
            cost_stamp_[at] = cost_epoch_;
            cost_[at] = value;
        };
        if (rail.trail.empty()) {
            take(rail, rail.root);
            rail.parent[rail.root] = rail.root;
            rail.trail.push_back(rail.root);
        }
        for (const std::size_t at : rail.trail) {
            set_cost(at, 0);
            open.push({0, at});
        }
        std::size_t left = 0, joined = 0;
        for (std::size_t at = 0; at < cells_; ++at) left += rail.wanted[at] && !rail.centre[at] ? 1 : 0;
        while (!open.empty() && left > 0 && joined < most) {
            const auto [spent, at] = open.top();
            open.pop();
            if (spent > cost_of(at)) continue;
            if (rail.wanted[at] && !rail.centre[at]) {
                std::vector<std::size_t> path;
                for (std::size_t step = at; !rail.centre[step]; step = came_[step]) path.push_back(step);
                std::reverse(path.begin(), path.end());
                for (const std::size_t step : path) {
                    if (rail.wanted[step]) --left;
                    take(rail, step);
                    rail.parent[step] = came_[step];
                    rail.trail.push_back(step);
                    set_cost(step, 0);
                    open.push({0, step});
                }
                ++joined;
                continue;
            }
            for (std::size_t side = 0; side < side_x.size(); ++side) {
                const std::int64_t column = grid_.column_of(at) + side_x[side], row = grid_.row_of(at) + side_y[side];
                if (!grid_.inside(column, row)) continue;
                const std::size_t next = grid_.index(column, row);
                const bool pin = rail.wanted[next] != 0;
                if (!pin && !rail.roomy[next]) continue;
                double load = pin ? memory_[next] : 0, crowd = pin ? others(rail, next) : 0;
                int shut = pin ? barred(rail, next) : 0;
                if (!pin) {
                    if (summed_[next] != sweep_) {
                        double near_load = 0, near_crowd = 0;
                        int near_shut = 0;
                        within(next, least_, [&](std::size_t beside) {
                            near_load += memory_[beside];
                            near_crowd += others(rail, beside);
                            near_shut += barred(rail, beside);
                        });
                        crowding_[next] = {near_load, near_crowd, near_shut};
                        summed_[next] = sweep_;
                    }
                    load = crowding_[next].load;
                    crowd = crowding_[next].crowd;
                    shut = crowding_[next].shut;
                }
                if (shut > 0) continue;
                const double reached = spent + (1 + load) * (1 + press_ * crowd) * (pin || rail.broad[next] ? 1 : variant_.pinch);
                if (reached >= cost_of(next)) continue;
                set_cost(next, reached);
                came_[next] = at;
                open.push({reached, next});
            }
        }
        return joined;
    }

    void grow(Rail& rail) {
        reach(rail, std::numeric_limits<std::size_t>::max());
        swell(rail);
    }

    void swell(Rail& rail) {
        if (through_.size() != cells_) {
            through_.assign(cells_, 0);
            carry_.assign(cells_, 0);
            horiz_.assign(cells_, unowned);
        }
        for (auto at = rail.trail.rbegin(); at != rail.trail.rend(); ++at) {
            through_[*at] += rail.draw[*at];
            if (!rail.wanted[*at]) carry_[*at] = std::max(carry_[*at], std::abs(through_[*at]));
            if (rail.parent[*at] == *at) continue;
            through_[rail.parent[*at]] += through_[*at];
            carry_[rail.parent[*at]] = std::max(carry_[rail.parent[*at]], std::abs(through_[*at]));
        }
        const std::int64_t cols = grid_.columns, rows = grid_.rows;
        bool widened = false;
        for (const std::size_t at : rail.trail) {
            rail.girth[at] = rail.wanted[at] && carry_[at] == 0 ? 0 : girth_for(carry_[at]);
            rail.heaviest = std::max(rail.heaviest, carry_[at]);
            const std::int64_t g = rail.girth[at];
            if (g <= least_) continue;
            widened = true;
            const std::int64_t cx = grid_.column_of(at), cy = grid_.row_of(at);
            const std::int64_t x0 = std::max<std::int64_t>(0, cx - g), x1 = std::min<std::int64_t>(cols - 1, cx + g);
            for (std::int64_t x = x0; x <= x1; ++x) {
                const std::size_t cell = grid_.index(x, cy);
                if (g > horiz_[cell]) horiz_[cell] = g;
            }
            if (rail.clearance[at] <= g) {
                bool room = true;
                within(at, g, [&](std::size_t beside) { room = room && rail.open[beside]; });
                if (!room) tight_.push_back(at);
            }
        }
        for (const std::size_t at : rail.trail) {
            through_[at] = 0;
            carry_[at] = 0;
        }
        if (!widened) return;
        for (std::int64_t col = 0; col < cols; ++col) {
            std::int64_t down = unowned;
            for (std::int64_t row = 0; row < rows; ++row) {
                const std::size_t cell = grid_.index(col, row);
                down = std::max(down - 1, horiz_[cell]);
                if (down >= 0) own(rail, cell);
            }
            std::int64_t up = unowned;
            for (std::int64_t row = rows - 1; row >= 0; --row) {
                const std::size_t cell = grid_.index(col, row);
                up = std::max(up - 1, horiz_[cell]);
                horiz_[cell] = unowned;
                if (up >= 0) own(rail, cell);
            }
        }
    }

    std::size_t contested() {
        std::size_t count = tight_.size();
        for (const std::size_t at : tight_) memory_[at] += constants::power_memory.value;
        tight_.clear();
        for (const Rail& rail : rails_)
            for (std::size_t at = 0; at < cells_; ++at)
                if (rail.owned[at] && others(rail, at) > 0) {
                    memory_[at] += constants::power_memory.value;
                    ++count;
                }
        return count;
    }

    PowerPlan spread() {
        std::vector<int> owner(cells_, unowned);
        for (std::size_t index = 0; index < rails_.size(); ++index)
            for (std::size_t at = 0; at < cells_; ++at)
                if (rails_[index].owned[at]) owner[at] = static_cast<int>(index);
        const auto usable = [&](int rail, std::size_t at) {
            if (!bare(rails_[static_cast<std::size_t>(rail)], at) || (owner[at] != unowned && owner[at] != rail)) return false;
            bool clear = true;
            around(at, [&](std::size_t beside) { clear = clear && (owner[beside] == unowned || owner[beside] == rail); });
            return clear;
        };
        std::deque<std::size_t> open;
        for (std::size_t index = 0; index < rails_.size(); ++index)
            for (std::size_t at = 0; at < cells_; ++at)
                if (owner[at] == static_cast<int>(index)) open.push_back(at);
        while (!open.empty()) {
            const std::size_t at = open.front();
            open.pop_front();
            const int rail = owner[at];
            for (std::size_t side = 0; side < side_x.size(); ++side) {
                const std::int64_t column = grid_.column_of(at) + side_x[side], row = grid_.row_of(at) + side_y[side];
                if (!grid_.inside(column, row) || owner[grid_.index(column, row)] != unowned || !usable(rail, grid_.index(column, row))) continue;
                owner[grid_.index(column, row)] = rail;
                open.push_back(grid_.index(column, row));
            }
        }
        std::vector<std::vector<std::size_t>> necks;
        PowerPlan plan = settle(owner, necks);
        const auto lacking = [](const PowerPlan& judged) {
            Nm sum = 0;
            for (const RailReport& rail : judged.rails) sum += std::max<Nm>(0, rail.needed - rail.corridor);
            return sum;
        };
        const auto seated = [](const PowerPlan& judged) {
            std::size_t sum = 0;
            for (const RailReport& rail : judged.rails) sum += rail.joined;
            return sum;
        };
        std::vector<std::pair<int, int>> pushes;
        const std::size_t relief_rounds = variant_.relief ? static_cast<std::size_t>(constants::power_relief.value) : 0;
        for (std::size_t round = 0; round < relief_rounds; ++round) {
            int tight = unowned;
            Nm worst = 0;
            for (std::size_t index = 0; index < plan.rails.size(); ++index)
                if (plan.rails[index].needed - plan.rails[index].corridor > worst) {
                    worst = plan.rails[index].needed - plan.rails[index].corridor;
                    tight = static_cast<int>(index);
                }
            if (tight == unowned) break;
            std::vector<int> beside;
            for (const std::size_t at : necks[static_cast<std::size_t>(tight)])
                within(at, 2, [&](std::size_t near) {
                    if (owner[near] != unowned && owner[near] != tight && std::find(beside.begin(), beside.end(), owner[near]) == beside.end()) beside.push_back(owner[near]);
                });
            std::sort(beside.begin(), beside.end());
            int into = unowned;
            PowerPlan best;
            std::vector<int> best_owner;
            std::vector<std::vector<std::size_t>> best_necks;
            for (const int other : beside) {
                std::vector<std::size_t> gained;
                for (std::size_t at = 0; at < cells_; ++at) {
                    if (owner[at] != unowned || !bare(rails_[static_cast<std::size_t>(tight)], at)) continue;
                    bool mine = false, theirs = false, third = false;
                    around(at, [&](std::size_t near) {
                        mine = mine || owner[near] == tight;
                        theirs = theirs || owner[near] == other;
                        third = third || (owner[near] != unowned && owner[near] != tight && owner[near] != other);
                    });
                    if (mine && theirs && !third) gained.push_back(at);
                }
                if (gained.empty()) continue;
                std::vector<int> trial = owner;
                for (const std::size_t at : gained) trial[at] = tight;
                for (const std::size_t at : gained)
                    around(at, [&](std::size_t near) {
                        if (trial[near] == other) trial[near] = unowned;
                    });
                std::vector<std::vector<std::size_t>> trial_necks;
                PowerPlan judged = settle(trial, trial_necks);
                bool spared = true;
                for (std::size_t index = 0; index < plan.rails.size(); ++index)
                    spared = spared && (static_cast<int>(index) == tight || judged.rails[index].needed - judged.rails[index].corridor <= plan.rails[index].needed - plan.rails[index].corridor);
                if (!spared || seated(judged) < seated(plan) || lacking(judged) >= lacking(into == unowned ? plan : best)) continue;
                into = other;
                best = std::move(judged);
                best_owner = std::move(trial);
                best_necks = std::move(trial_necks);
            }
            if (into == unowned) break;
            pushes.emplace_back(rails_[static_cast<std::size_t>(tight)].net, rails_[static_cast<std::size_t>(into)].net);
            owner = std::move(best_owner);
            plan = std::move(best);
            necks = std::move(best_necks);
        }
        plan.pushes = std::move(pushes);
        return plan;
    }

    PowerPlan settle(std::vector<int> owner, std::vector<std::vector<std::size_t>>& necks) const {
        necks.assign(rails_.size(), {});
        if (solid_ > 1) {
            std::vector<char> kept(cells_, 0);
            for (std::int64_t row = 0; row + solid_ <= grid_.rows; ++row)
                for (std::int64_t column = 0; column + solid_ <= grid_.columns; ++column) {
                    const int rail = owner[grid_.index(column, row)];
                    if (rail == unowned) continue;
                    bool whole = true;
                    for (std::int64_t down = 0; down < solid_ && whole; ++down)
                        for (std::int64_t across = 0; across < solid_ && whole; ++across) whole = owner[grid_.index(column + across, row + down)] == rail;
                    if (!whole) continue;
                    for (std::int64_t down = 0; down < solid_; ++down)
                        for (std::int64_t across = 0; across < solid_; ++across) kept[grid_.index(column + across, row + down)] = 1;
                }
            for (std::size_t at = 0; at < cells_; ++at)
                if (!kept[at]) owner[at] = unowned;
        }
        std::vector<int> part(cells_, unowned);
        struct Piece {
            int rail = 0;
            std::size_t count = 0;
        };
        std::vector<Piece> pieces;
        for (std::size_t seed = 0; seed < cells_; ++seed) {
            if (owner[seed] == unowned || part[seed] != unowned) continue;
            const int id = static_cast<int>(pieces.size());
            pieces.push_back({owner[seed], 0});
            std::deque<std::size_t> flood{seed};
            part[seed] = id;
            while (!flood.empty()) {
                const std::size_t at = flood.front();
                flood.pop_front();
                ++pieces.back().count;
                for (std::size_t side = 0; side < side_x.size(); ++side) {
                    const std::int64_t column = grid_.column_of(at) + side_x[side], row = grid_.row_of(at) + side_y[side];
                    if (!grid_.inside(column, row)) continue;
                    const std::size_t next = grid_.index(column, row);
                    if (owner[next] != owner[seed] || part[next] != unowned) continue;
                    part[next] = id;
                    flood.push_back(next);
                }
            }
        }
        for (std::size_t at = 0; at < cells_; ++at) {
            if (owner[at] == unowned) continue;
            const Rail& rail = rails_[static_cast<std::size_t>(owner[at])];
            if (rail.sought == 0 || part[at] != part[rail.root]) owner[at] = unowned;
        }
        PowerPlan plan;
        plan.layer = layer_;
        for (const Rail& rail : rails_) {
            RailReport report;
            report.net = rail.net;
            report.pins = rail.seats.size();
            report.current = rail.heaviest;
            const int self = static_cast<int>(&rail - rails_.data());
            for (const Seat& seat : rail.seats) {
                if (!seat.senses) report.stated += std::max(seat.amps, 0.0);
                if (seat.senses) report.sensing.push_back(seat.owner);
                else if (seat.seated && rail.centre[seat.cell] && owner[seat.cell] == self) ++report.joined;
                else report.stranded.push_back(seat.owner);
            }
            plan.rails.push_back(std::move(report));
        }
        std::vector<std::size_t> order(pieces.size());
        for (std::size_t index = 0; index < order.size(); ++index) order[index] = index;
        std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return pieces[a].count > pieces[b].count; });
        for (std::size_t rank = 0; rank < order.size(); ++rank) {
            const Piece& piece = pieces[order[rank]];
            const Rail& rail = rails_[static_cast<std::size_t>(piece.rail)];
            if (rail.sought == 0 || part[rail.root] != static_cast<int>(order[rank])) continue;
            Region region{rail.net, outline_of(grid_, part, static_cast<int>(order[rank])), static_cast<int>(rank) + 1, rules_.clearance, rules_.least};
            if (region.outline.empty()) continue;
            RailReport& report = plan.rails[static_cast<std::size_t>(piece.rail)];
            ++report.regions;
            report.area += static_cast<double>(piece.count) * static_cast<double>(grid_.cell) * static_cast<double>(grid_.cell);
            plan.regions.push_back(std::move(region));
        }
        judge(plan, owner, necks);
        return plan;
    }

    void judge(PowerPlan& plan, const std::vector<int>& owner, std::vector<std::vector<std::size_t>>& necks) const {
        if (!carrying_) return;
        const Layer& base = board_.rules.layers[layer_];
        if (base.copper <= 0) throw RouteError("route: rail currents are stated, but not the copper thickness of " + base.name + ", so its pours cannot be sized");
        Board probe = board_;
        Layer& on = probe.rules.layers[layer_];
        on.kind = LayerKind::plane;
        on.regions = plan.regions;
        on.plane_net = plan.regions.empty() ? no_net : plan.regions.front().net;
        const PlaneGrid grid(on, probe.outline);
        const Islands islands(probe, layer_, site_.drilled);
        std::deque<Item> made;
        std::vector<PourLoad> loads;
        std::vector<PourFinding> findings;
        std::vector<std::pair<std::size_t, std::vector<Spot>>> entries;
        std::vector<char> landed(loads_.size(), 0);
        std::vector<double> magnitude(loads_.size(), 0);
        std::vector<PinDrop> chosen;
        const auto planted_at = [&](PourLoad& load, const PinDrop& drop) {
            load.drills.clear();
            for (const Point at : drop.vias) {
                made.push_back(via(board_, load.net, at));
                load.drills.push_back(&made.back());
            }
        };
        for (std::size_t index = 0; index < loads_.size(); ++index) {
            PourLoad load = loads_[index];
            magnitude[index] = std::abs(load.amps);
            const bool planted = std::any_of(load.drills.begin(), load.drills.end(), [&](const Item* item) {
                return item->first <= layer_ && layer_ <= item->last && on.net_at(centre_of(*item), &grid) == load.net;
            });
            landed[index] = planted;
            if (!planted) {
                const Nm margin = landing_margin(load.net);
                std::vector<Spot> legal;
                for (const Spot& spot : landings_[index])
                    if (on.holds(load.net, spot.first, margin, &grid)) legal.push_back(spot);
                const bool near = !legal.empty(), heavy = load.amps != 0 && needs_of(std::abs(load.amps)) > rules_.least && vias_for(std::abs(load.amps), via_kind(load.net).drill) > 1;
                if (!near && heavy)
                    if (std::optional<PinDrop> drop = drop_for(load, owner, on, grid, islands, chosen, made)) {
                        planted_at(load, *drop);
                        chosen.push_back(std::move(*drop));
                        landed[index] = 1;
                        loads.push_back(std::move(load));
                        continue;
                    }
                if (!near && heavy) {
                    PourFinding finding;
                    finding.net = load.net;
                    finding.measured = false;
                    finding.amps = std::abs(load.amps);
                    for (const Item* pad : load.pads) finding.neck.push_back(centre_of(*pad));
                    std::string pins;
                    for (const std::string& pin : load.pins) pins += (pins.empty() ? "" : ", ") + pin;
                    finding.text = base.name + ": " + pins + " carry " + std::to_string(finding.amps) + " A, which needs " + std::to_string(vias_for(finding.amps, via_kind(load.net).drill)) +
                                   " vias into their pour, and none can land within " + std::to_string(layout::to_mm(site_.reach)) +
                                   " mm of them, so the router would take that current along a track to a place the plan cannot foresee";
                    findings.push_back(std::move(finding));
                }
                if (!near && !heavy) legal = far_spots(load, static_cast<int>(rail_of_.at(load.net)), owner, on, grid);
                if (!legal.empty()) {
                    landed[index] = 1;
                    Nm nearest = legal.front().second;
                    for (const Spot& spot : legal) nearest = std::min(nearest, spot.second);
                    for (const Spot& spot : legal) {
                        if (near && spot.second > nearest + via_kind(load.net).pad) continue;
                        made.push_back(via(board_, load.net, spot.first));
                        load.drills.push_back(&made.back());
                    }
                    if (load.amps != 0 && needs_of(std::abs(load.amps)) > rules_.least) entries.emplace_back(index, std::move(legal));
                }
            }
            loads.push_back(std::move(load));
        }
        for (std::size_t index = 0; index < loads.size(); ++index) {
            if (landed[index] || loads[index].amps == 0) continue;
            std::optional<std::size_t> onto;
            Nm best = 0;
            for (std::size_t other = 0; other < loads.size(); ++other) {
                if (!landed[other] || loads[other].net != loads[index].net) continue;
                for (const Item* mine : loads[index].pads)
                    for (const Item* theirs : loads[other].pads) {
                        const Nm away = apart_from(centre_of(*mine), theirs->shape.bound());
                        if (onto && away >= best) continue;
                        onto = other;
                        best = away;
                    }
            }
            if (!onto) continue;
            PourLoad& target = loads[*onto];
            target.amps += loads[index].amps;
            magnitude[*onto] += magnitude[index];
            target.pins.insert(target.pins.end(), loads[index].pins.begin(), loads[index].pins.end());
            if (std::abs(target.amps) <= magnitude[*onto] * static_cast<double>(target.pins.size()) * std::numeric_limits<double>::epsilon()) target.amps = 0;
            loads[index].amps = 0;
        }
        for (auto& [index, envelope] : entries)
            if (loads[index].amps == 0 || needs_of(std::abs(loads[index].amps)) <= rules_.least) envelope.clear();
        std::map<std::size_t, PourFinding> failing;
        for (const auto& [index, envelope] : entries) {
            if (envelope.empty()) continue;
            const PourLoad& load = loads[index];
            double opposite = 0;
            std::vector<const Item*> far;
            for (const PourLoad& other : loads) {
                if (other.net != load.net || other.amps == 0 || (other.amps > 0) == (load.amps > 0)) continue;
                opposite += std::abs(other.amps);
                for (const Item* item : other.drills)
                    if (item->first <= layer_ && layer_ <= item->last) far.push_back(item);
            }
            if (opposite == 0) continue;
            const double amps = std::min(std::abs(load.amps), opposite);
            const Nm needs = needs_of(amps);
            if (needs <= rules_.least) continue;
            const ViaKind& kind = via_kind(load.net);
            const std::size_t count = vias_for(std::abs(load.amps), kind.drill);
            const Nm pitch = kind.drill + board_.rules.hole_spacing, depth = (needs + loss_ + 1) / 2;
            std::vector<Spot> ordered = envelope;
            std::stable_sort(ordered.begin(), ordered.end(), [](const Spot& a, const Spot& b) {
                return a.second != b.second ? a.second < b.second : a.first.y != b.first.y ? a.first.y < b.first.y : a.first.x < b.first.x;
            });
            const Nm nearest = ordered.front().second;
            std::vector<Point> starts;
            const std::size_t start_limit = static_cast<std::size_t>(constants::judge_starts.value);
            for (const Spot& spot : ordered)
                if (starts.size() < start_limit && spot.second <= nearest + kind.pad &&
                    std::all_of(starts.begin(), starts.end(), [&](Point start) { return spacing(start, spot.first) >= 2 * kind.pad; }))
                    starts.push_back(spot.first);
            if (starts.empty() && !ordered.empty()) starts.push_back(ordered.front().first);
            std::optional<PourFinding> worst;
            for (const Point start : starts) {
                std::vector<Point> cluster{start};
                while (cluster.size() < count) {
                    std::optional<Point> next;
                    std::pair<Nm, Nm> best{0, 0};
                    for (const Spot& spot : ordered) {
                        if (spacing(start, spot.first) > static_cast<Nm>(count) * pitch || std::any_of(cluster.begin(), cluster.end(), [&](Point taken) { return spacing(taken, spot.first) < pitch; })) continue;
                        const std::pair<Nm, Nm> rank{(spot.second - nearest) / pitch, spacing(start, spot.first)};
                        if (next && rank >= best) continue;
                        next = spot.first;
                        best = rank;
                    }
                    if (!next) break;
                    cluster.push_back(*next);
                }
                std::vector<const Item*> from;
                Box hull{start.x, start.y, start.x, start.y};
                for (const Point at : cluster) {
                    made.push_back(via(board_, load.net, at));
                    from.push_back(&made.back());
                    hull = layout::united(hull, Box{at.x, at.y, at.x, at.y});
                }
                PourFinding finding;
                finding.net = load.net;
                finding.amps = amps;
                finding.needs = needs;
                const std::vector<std::size_t> under = islands.under(*from.front());
                if (under.empty()) finding.neck.push_back(start);
                else {
                    const Nm out = kind.pad / 2 + depth;
                    const Point corners[] = {{hull.x0 - out, hull.y0 - out}, {hull.x1 + out, hull.y0 - out}, {hull.x1 + out, hull.y1 + out}, {hull.x0 - out, hull.y1 + out}};
                    std::vector<const Item*> to = far;
                    for (std::size_t side = 0; side < std::size(corners); ++side) {
                        made.push_back(Item{ItemKind::track, load.net, layer_, layer_, capsule(corners[side], corners[(side + 1) % std::size(corners)], 0), 0, {}, 0});
                        to.push_back(&made.back());
                    }
                    const Nm margin = static_cast<Nm>(constants::current_cell.value);
                    const Box window{hull.x0 - out - margin, hull.y0 - out - margin, hull.x1 + out + margin, hull.y1 + out + margin};
                    finding.has = islands.width_between(under.front(), from, to, needs, &finding.neck, &window);
                }
                if (finding.has >= needs || (worst && needs - finding.has <= worst->needs - worst->has)) continue;
                std::string pins;
                for (const std::string& pin : load.pins) pins += (pins.empty() ? "" : ", ") + pin;
                finding.text = base.name + ": " + std::to_string(amps) + " A from " + pins + " through " + std::to_string(cluster.size()) + " vias at " + std::to_string(layout::to_mm(start.x)) + "," +
                               std::to_string(layout::to_mm(start.y)) + ", where its vias can land, crosses copper " + std::to_string(layout::to_mm(finding.has)) + " mm wide within " +
                               std::to_string(layout::to_mm(depth)) + " mm of them where " + std::to_string(layout::to_mm(needs)) + " mm is needed";
                worst = std::move(finding);
            }
            if (worst) failing.emplace(index, std::move(*worst));
        }
        std::vector<std::size_t> short_entries;
        for (const auto& entry : failing) short_entries.push_back(entry.first);
        std::stable_sort(short_entries.begin(), short_entries.end(), [&](std::size_t one, std::size_t other) { return std::abs(loads[one].amps) > std::abs(loads[other].amps); });
        for (const std::size_t index : short_entries)
            if (std::optional<PinDrop> drop = drop_for(loads[index], owner, on, grid, islands, chosen, made); drop && drop->needs - drop->has < failing.at(index).needs - failing.at(index).has) {
                planted_at(loads[index], *drop);
                chosen.push_back(std::move(*drop));
                failing.erase(index);
            }
        for (auto& entry : failing) findings.push_back(std::move(entry.second));
        std::optional<Islands> carved;
        if (!chosen.empty()) {
            const std::size_t before = probe.fixed.size();
            for (Item& item : drop_items(board_, chosen)) probe.fixed.push_back(std::move(item));
            std::vector<const Item*> extra;
            for (std::size_t at = before; at < probe.fixed.size(); ++at)
                if (probe.fixed[at].kind == ItemKind::via) extra.push_back(&probe.fixed[at]);
            carved = islands.carved_with(probe, layer_, extra);
        }
        plan.drops = chosen;
        const Islands& active_islands = carved ? *carved : islands;
        for (PourFinding& finding : judge_pours(probe, layer_, active_islands, loads)) findings.push_back(std::move(finding));
        if (findings.empty() && variant_.relief) {
            const World weighed_world(probe);
            const PourGuard weighed(weighed_world, {layer_}, false, {{layer_, &active_islands}});
            for (const PourShortfall& gap : weighed.shortfalls(0)) {
                PourFinding finding;
                finding.net = gap.net;
                finding.needs = gap.needs;
                finding.has = gap.has;
                finding.neck = gap.neck;
                finding.text = base.name + ": " + board_.nets[static_cast<std::size_t>(gap.net)].name + " brings each pin its share of the current through copper " +
                               std::to_string(layout::to_mm(gap.has)) + " mm wide where " + std::to_string(layout::to_mm(gap.needs)) +
                               " mm is needed, as the router's guard of the pour measures it";
                findings.push_back(std::move(finding));
            }
        }
        for (const PourFinding& finding : findings) {
            const auto found = rail_of_.find(finding.net);
            if (found == rail_of_.end()) continue;
            RailReport& report = plan.rails[found->second];
            report.findings.push_back(finding.text);
            const Nm needs = finding.measured ? finding.needs : std::max<Nm>(1, needs_of(finding.amps)), has = finding.measured ? finding.has : 0;
            if (needs - has <= report.needed - report.corridor) continue;
            report.needed = needs;
            report.corridor = has;
            std::vector<std::size_t>& neck = necks[found->second];
            neck.clear();
            Nm column_sum = 0, row_sum = 0;
            for (const Point at : finding.neck) {
                column_sum += at.x;
                row_sum += at.y;
                const std::int64_t column = (at.x - grid_.origin.x) / grid_.cell, row = (at.y - grid_.origin.y) / grid_.cell;
                if (grid_.inside(column, row)) neck.push_back(grid_.index(column, row));
            }
            if (!finding.neck.empty()) report.weakest = {column_sum / static_cast<Nm>(finding.neck.size()), row_sum / static_cast<Nm>(finding.neck.size())};
        }
    }

    const World& world_;
    const Board& board_;
    const PowerSite& site_;
    const PowerVariant variant_;
    const PlanRules rules_;
    std::map<int, std::size_t> rail_of_;
    std::vector<PourLoad> loads_;
    std::vector<std::vector<Spot>> landings_;
    bool carrying_ = false;
    Nm loss_ = 0;
    std::size_t layer_ = 0, cells_ = 0;
    Grid grid_;
    std::vector<Rail> rails_;
    LayerSurvey local_survey_;
    const LayerSurvey* survey_ = nullptr;
    std::vector<int> seat_of_, claims_, firm_;
    std::map<std::string, std::size_t> pads_of_;
    std::vector<std::size_t> tight_;
    std::vector<double> memory_;
    std::vector<double> cost_;
    std::vector<std::size_t> came_;
    std::vector<std::uint32_t> cost_stamp_;
    std::uint32_t cost_epoch_ = 0;
    std::vector<double> through_, carry_;
    std::vector<std::int64_t> horiz_;
    struct Crowding {
        double load = 0, crowd = 0;
        int shut = 0;
    };
    std::vector<Crowding> crowding_;
    std::vector<std::uint32_t> summed_;
    std::uint32_t sweep_ = 0;
    double press_ = 1;
    std::int64_t least_ = static_cast<std::int64_t>(constants::power_reach.value), solid_ = 1;
    Nm keep_ = 0;
};

}

PowerVariant power_variant(std::uint64_t seed) {
    PowerVariant variant;
    variant.seed = seed;
    if (seed == 0) return variant;
    variant.press = constants::power_press.value * std::pow(constants::press_spread.value, 2 * seed_fraction(seed, constants::axis_press.value, 0) - 1);
    variant.pinch = constants::power_pinch.value * std::pow(constants::pinch_spread.value, 2 * seed_fraction(seed, constants::axis_pinch.value, 0) - 1);
    variant.settle_laid = true;
    return variant;
}

PowerSeedChoice choose_power_seed(std::size_t seeds, const std::function<PowerSeedTrial(std::uint64_t)>& plan) {
    if (seeds == 0) throw RouteError("route: at least one power seed must be planned");
    PowerSeedChoice choice;
    for (std::uint64_t seed = 0; seed < seeds; ++seed) {
        choice.tried.push_back(plan(seed));
        const PowerSeedTrial& trial = choice.tried.back();
        if (trial.seed != seed) throw RouteError("route: the plan of power seed " + std::to_string(seed) + " came back as power seed " + std::to_string(trial.seed));
        if (trial.ample != (trial.missing == 0)) throw RouteError("route: power seed " + std::to_string(seed) + " is judged wide enough while copper is missing, or the other way round");
        if (trial.ample && trial.held) {
            choice.kept = choice.tried.size() - 1;
            break;
        }
        if (trial.last) {
            choice.kept = choice.tried.size() - 1;
            break;
        }
        const PowerSeedTrial& best = choice.tried[choice.kept];
        if (trial.missing < best.missing || (trial.missing == best.missing && trial.held && !best.held)) choice.kept = choice.tried.size() - 1;
    }
    return choice;
}

PowerSite power_site(const World& world, const std::vector<int>& nets, Nm cell, const PlanRules& rules, const std::vector<std::size_t>& layers) {
    if (cell <= 0) throw RouteError("route: a power site needs a positive cell size");
    const Board& board = world.board();
    PowerSite site;
    site.reach = static_cast<Nm>(constants::power_seek.value) * cell;
    std::vector<const Item*> joined;
    for (const Item& item : board.fixed) {
        if (item.kind == ItemKind::keepout) continue;
        if (item.drill > 0 || item.first != item.last) site.drilled.push_back(&item);
        if (item.net == no_net || std::find(nets.begin(), nets.end(), item.net) == nets.end()) continue;
        joined.push_back(&item);
        if (item.kind == ItemKind::pad && item.first == item.last) site.surface_pads[item.net].push_back(item.shape.bound());
    }
    for (PourLoad& load : pour_loads(board, joined))
        if (!load.pads.empty()) site.loads.push_back(std::move(load));
    const Nm step = static_cast<Nm>(constants::current_cell.value);
    const auto snap = [&](Nm value) { return (value >= 0 ? value / step : (value - step + 1) / step) * step; };
    for (const PourLoad& load : site.loads) {
        std::map<std::pair<Nm, Nm>, Nm> nearest;
        for (const Item* pad : load.pads) {
            const Box bound = pad->shape.bound();
            for (Nm y = snap(bound.y0 - site.reach); y <= bound.y1 + site.reach; y += step)
                for (Nm x = snap(bound.x0 - site.reach); x <= bound.x1 + site.reach; x += step) {
                    const Nm distance = apart_from({x, y}, bound);
                    if (distance > site.reach) continue;
                    const auto placed = nearest.emplace(std::make_pair(x, y), distance);
                    if (!placed.second) placed.first->second = std::min(placed.first->second, distance);
                }
        }
        std::vector<Spot> spots;
        for (const auto& [key, distance] : nearest)
            if (lands(world, site.surface_pads, rules, load.net, {key.first, key.second})) spots.emplace_back(Point{key.first, key.second}, distance);
        site.landings.push_back(std::move(spots));
    }
    if (rules.clearance >= 0) {
        for (const std::size_t layer : layers)
            if (layer < board.rules.layers.size() && site.surveys.count(layer) == 0)
                site.surveys.emplace(layer, std::make_shared<const LayerSurvey>(build_layer_survey(world, layer, cell, rules.clearance)));
    }
    return site;
}

PowerPlan plan_power(const World& world, std::size_t layer, const std::vector<int>& rails, Nm cell, const PowerVariant& variant, const PlanRules& rules) {
    if (cell <= 0) throw RouteError("route: a power plan needs a stated layer and a positive cell size");
    return plan_power(world, power_site(world, rails, cell, rules), layer, rails, cell, variant, rules);
}

PowerPlan plan_power(const World& world, const PowerSite& site, std::size_t layer, const std::vector<int>& rails, Nm cell, const PowerVariant& variant, const PlanRules& rules) {
    if (layer >= world.board().rules.layers.size() || cell <= 0) throw RouteError("route: a power plan needs a stated layer and a positive cell size");
    if (!(variant.press > 1) || !(variant.pinch >= 1)) throw RouteError("route: a power seed must grow the sharing charge each round and make a tight cell no cheaper than a roomy one");
    std::vector<int> laid = rails;
    seed_shuffle(laid, variant.seed, constants::axis_lay.value, layer);
    PowerPlan plan = Planner(world, site, layer, laid, cell, variant, rules).run();
    const auto rank = [&](int net) { return std::find(rails.begin(), rails.end(), net) - rails.begin(); };
    std::stable_sort(plan.rails.begin(), plan.rails.end(), [&](const RailReport& one, const RailReport& two) { return rank(one.net) < rank(two.net); });
    return plan;
}

std::vector<Item> drop_items(const Board& board, const std::vector<PinDrop>& drops) {
    std::vector<Item> out;
    for (const PinDrop& drop : drops) {
        if (drop.vias.empty()) throw RouteError("route: a planned drop of " + drop.pin + " has no vias");
        const Nm radius = (drop.width + 1) / 2;
        if (drop.path.size() >= 2) {
            for (std::size_t idx = 0; idx + 1 < drop.path.size(); ++idx)
                out.push_back(Item{ItemKind::track, drop.net, drop.face, drop.face, capsule(drop.path[idx], drop.path[idx + 1], radius), 0, planned_drop, 0});
        } else {
            out.push_back(Item{ItemKind::track, drop.net, drop.face, drop.face, capsule(drop.from, drop.vias.back(), radius), 0, planned_drop, 0});
        }
        for (const Point at : drop.vias) {
            Item made = via(board, drop.net, at);
            made.owner = planned_drop;
            out.push_back(std::move(made));
        }
    }
    return out;
}

Nm missing_copper(const PowerPlan& plan) {
    Nm sum = 0;
    for (const RailReport& rail : plan.rails) sum += std::max<Nm>(0, rail.needed - rail.corridor);
    return sum;
}

bool PowerPlan::ample() const {
    return std::all_of(rails.begin(), rails.end(), [](const RailReport& rail) { return rail.needed == 0; });
}

std::string PowerPlan::summary(const Board& board) const {
    std::ostringstream out;
    out << std::fixed << std::setprecision(1);
    const double square = layout::constants::nano_scale.value * layout::constants::nano_scale.value;
    double covered = 0;
    for (const RailReport& rail : rails) covered += rail.area;
    const double whole = static_cast<double>(board.outline.x1 - board.outline.x0) * static_cast<double>(board.outline.y1 - board.outline.y0);
    out << "POWER LAYER " << board.rules.layers[layer].name << ": " << rails.size() << " rails in " << regions.size() << " regions over " << covered / square << " mm2 ("
        << (whole > 0 ? covered / whole * 100 : 0) << "% of the board)\n";
    std::size_t pins = 0, joined = 0;
    for (const RailReport& rail : rails) {
        pins += rail.pins;
        joined += rail.joined;
    }
    out << "  " << joined << " of " << pins << " rail pins over their own copper; cells two rails wanted, round by round:";
    for (const std::size_t count : disputed) out << " " << count;
    out << "\n  each rail is measured as the route check measures routed copper, from the vias the router will drop at its pins, against the width its current needs\n";
    for (const RailReport& rail : rails) {
        out << "  " << board.nets[static_cast<std::size_t>(rail.net)].name << ": " << rail.area / square << " mm2 in " << rail.regions << " regions, " << rail.joined << " of " << rail.pins
            << " pins over its copper; ";
        out << std::setprecision(3);
        if (rail.current > 0) out << "up to " << rail.current << " A in one place";
        else if (rail.stated > 0) out << rail.stated << " A stated, none of it laid across its copper";
        else out << "no pin current stated, corridors at the least width";
        if (rail.needed == 0 && (rail.current > 0 || rail.stated > 0)) out << ", copper wide enough for it everywhere, measured as the check measures routed copper from where its pins' vias can land";
        else if (rail.needed > 0)
            out << "; TOO NARROW at " << layout::to_mm(rail.weakest.x) << ", " << layout::to_mm(rail.weakest.y) << ": " << layout::to_mm(rail.corridor) << " mm where " << layout::to_mm(rail.needed)
                << " mm is needed";
        for (const std::string& finding : rail.findings) out << "; " << finding;
        out << std::setprecision(1);
        if (!rail.stranded.empty()) {
            out << "; left for tracks:";
            for (const std::string& name : rail.stranded) out << " " << name;
        }
        if (!rail.sensing.empty()) {
            out << "; copper kept clear of the sense pins:";
            for (const std::string& name : rail.sensing) out << " " << name;
        }
        out << "\n";
    }
    for (const auto& [tight, other] : pushes)
        out << "  " << board.nets[static_cast<std::size_t>(tight)].name << " was too narrow for its current and took one cell along its whole boundary with " << board.nets[static_cast<std::size_t>(other)].name
            << ", which keeps the width its own current needs\n";
    return out.str();
}

}
