#include "schgen/route_power.hpp"

#include "schgen/route_ampacity.hpp"

#include "schgen/layout_geometry.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <deque>
#include <iomanip>
#include <limits>
#include <map>
#include <queue>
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

struct Rail {
    int net = no_net;
    std::vector<Seat> seats;
    std::vector<char> open, roomy, broad, wanted, centre, owned, claimed, sensed;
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

class Planner {
public:
    Planner(const World& world, std::size_t layer, const std::vector<int>& nets, Nm cell, const PowerVariant& variant) : world_(world), board_(world.board()), variant_(variant), layer_(layer) {
        const Box limit = plan_limit(board_);
        grid_ = Grid{{limit.x0, limit.y0}, cell, (limit.x1 - limit.x0) / cell, (limit.y1 - limit.y0) / cell};
        if (grid_.columns <= 0 || grid_.rows <= 0) throw RouteError("route: the board is smaller than one cell of the power plan");
        cells_ = static_cast<std::size_t>(grid_.columns * grid_.rows);
        for (const Layer& plane : board_.rules.layers) {
            if (plane.kind != LayerKind::plane || plane.regions.empty()) continue;
            keep_ = plane.regions.front().clearance;
            const Nm lost = std::max<Nm>(0, keep_ - cell);
            solid_ = std::max<std::int64_t>(1, (plane.regions.front().least + lost + cell - 1) / cell);
            break;
        }
        rails_.resize(nets.size());
        for (std::size_t rail = 0; rail < nets.size(); ++rail) rails_[rail].net = nets[rail];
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
            disputed.push_back(contested());
            if (disputed.back() == 0) break;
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
        return !shut_[at] && !rail.sensed[at] && std::none_of(foreign_[at].begin(), foreign_[at].end(), [&](int other) { return other != rail.net; });
    }

    void survey() {
        shut_.assign(cells_, 0);
        foreign_.assign(cells_, {});
        const Nm cell = grid_.cell;
        for (std::int64_t row = 0; row < grid_.rows; ++row)
            for (std::int64_t column = 0; column < grid_.columns; ++column) {
                const std::size_t at = grid_.index(column, row);
                const Point centre = grid_.centre(column, row);
                for (const Box& box : board_.rules.layers[layer_].voids)
                    if (centre.x >= box.x0 - cell && centre.x <= box.x1 + cell && centre.y >= box.y0 - cell && centre.y <= box.y1 + cell) shut_[at] = 1;
                for (const std::size_t id : world_.conflicts(Item{ItemKind::track, no_net, layer_, layer_, disc(centre, cell / 2), 0, {}, keep_})) {
                    const int net = world_.item(id).net;
                    if (net == no_net) shut_[at] = 1;
                    else if (std::find(foreign_[at].begin(), foreign_[at].end(), net) == foreign_[at].end()) foreign_[at].push_back(net);
                }
            }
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
                const Box bound = item.shape.bound();
                const std::int64_t column = ((bound.x0 + bound.x1) / 2 - grid_.origin.x) / grid_.cell, row = ((bound.y0 + bound.y1) / 2 - grid_.origin.y) / grid_.cell;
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
        rail.roomy.assign(cells_, 0);
        for (std::size_t at = 0; at < cells_; ++at) {
            std::size_t free = 0;
            within(at, least_, [&](std::size_t beside) { free += rail.open[beside] ? 1 : 0; });
            rail.roomy[at] = free == static_cast<std::size_t>((2 * least_ + 1) * (2 * least_ + 1));
        }
        rail.broad = rail.roomy;
        if (rail.trunk == least_) return;
        for (std::size_t at = 0; at < cells_; ++at) {
            if (!rail.roomy[at]) continue;
            std::size_t free = 0;
            within(at, rail.trunk, [&](std::size_t beside) { free += rail.open[beside] ? 1 : 0; });
            rail.broad[at] = free == static_cast<std::size_t>((2 * rail.trunk + 1) * (2 * rail.trunk + 1));
        }
    }

    std::int64_t girth_for(double amps) const {
        const Nm needed = width_for(amps, board_.rules.layers[layer_].copper, layer_ > 0 && layer_ + 1 < board_.rules.layers.size());
        return std::max<std::int64_t>(least_, ((needed + grid_.cell - 1) / grid_.cell) / 2);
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
        using Entry = std::pair<double, std::size_t>;
        std::priority_queue<Entry, std::vector<Entry>, std::greater<Entry>> open;
        std::vector<double> cost(cells_, std::numeric_limits<double>::infinity());
        std::vector<std::size_t> came(cells_, 0);
        if (rail.trail.empty()) {
            take(rail, rail.root);
            rail.parent[rail.root] = rail.root;
            rail.trail.push_back(rail.root);
        }
        for (const std::size_t at : rail.trail) {
            cost[at] = 0;
            open.push({0, at});
        }
        std::size_t left = 0, joined = 0;
        for (std::size_t at = 0; at < cells_; ++at) left += rail.wanted[at] && !rail.centre[at] ? 1 : 0;
        while (!open.empty() && left > 0 && joined < most) {
            const auto [spent, at] = open.top();
            open.pop();
            if (spent > cost[at]) continue;
            if (rail.wanted[at] && !rail.centre[at]) {
                std::vector<std::size_t> path;
                for (std::size_t step = at; !rail.centre[step]; step = came[step]) path.push_back(step);
                std::reverse(path.begin(), path.end());
                for (const std::size_t step : path) {
                    if (rail.wanted[step]) --left;
                    take(rail, step);
                    rail.parent[step] = came[step];
                    rail.trail.push_back(step);
                    cost[step] = 0;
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
                if (!pin)
                    within(next, least_, [&](std::size_t beside) {
                        load += memory_[beside];
                        crowd += others(rail, beside);
                        shut += barred(rail, beside);
                    });
                if (shut > 0) continue;
                const double reached = spent + (1 + load) * (1 + press_ * crowd) * (pin || rail.broad[next] ? 1 : variant_.pinch);
                if (reached >= cost[next]) continue;
                cost[next] = reached;
                came[next] = at;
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
        std::vector<double> through(cells_, 0), carry(cells_, 0);
        for (auto at = rail.trail.rbegin(); at != rail.trail.rend(); ++at) {
            through[*at] += rail.draw[*at];
            if (!rail.wanted[*at]) carry[*at] = std::max(carry[*at], std::abs(through[*at]));
            if (rail.parent[*at] == *at) continue;
            through[rail.parent[*at]] += through[*at];
            carry[rail.parent[*at]] = std::max(carry[rail.parent[*at]], std::abs(through[*at]));
        }
        for (const std::size_t at : rail.trail) {
            rail.girth[at] = rail.wanted[at] && carry[at] == 0 ? 0 : girth_for(carry[at]);
            rail.heaviest = std::max(rail.heaviest, carry[at]);
            if (rail.girth[at] <= least_) continue;
            bool room = true;
            within(at, rail.girth[at], [&](std::size_t beside) {
                room = room && rail.open[beside];
                own(rail, beside);
            });
            if (!room) tight_.push_back(at);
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

    std::size_t cut(const std::vector<int>& owner, int self, const std::vector<char>& from, const std::vector<char>& to, std::size_t enough, std::vector<std::size_t>& neck) const {
        std::vector<char> used(cells_, 0);
        std::vector<std::size_t> feeder(cells_, cells_);
        std::size_t flow = 0;
        const auto node = [](std::size_t at, bool leaving) { return 2 * at + (leaving ? 1 : 0); };
        std::vector<std::size_t> came(2 * cells_, 0);
        std::vector<int> seen(2 * cells_, 0);
        int stamp = 0;
        for (;; ++flow) {
            ++stamp;
            std::deque<std::size_t> open;
            for (std::size_t at = 0; at < cells_; ++at)
                if (from[at]) {
                    seen[node(at, true)] = stamp;
                    came[node(at, true)] = node(at, true);
                    open.push_back(node(at, true));
                }
            std::size_t reached = 2 * cells_;
            const auto visit = [&](std::size_t next, std::size_t via) {
                if (seen[next] == stamp) return;
                seen[next] = stamp;
                came[next] = via;
                open.push_back(next);
            };
            while (!open.empty() && reached == 2 * cells_) {
                const std::size_t here = open.front();
                open.pop_front();
                const std::size_t at = here / 2;
                if (here % 2 == 1) {
                    for (std::size_t side = 0; side < side_x.size(); ++side) {
                        const std::int64_t column = grid_.column_of(at) + side_x[side], row = grid_.row_of(at) + side_y[side];
                        if (!grid_.inside(column, row)) continue;
                        const std::size_t next = grid_.index(column, row);
                        if (owner[next] != self || from[next] || feeder[next] == at) continue;
                        visit(node(next, false), here);
                        if (to[next]) {
                            reached = node(next, false);
                            break;
                        }
                    }
                    if (used[at] && !from[at]) visit(node(at, false), here);
                } else {
                    if (!used[at]) visit(node(at, true), here);
                    if (feeder[at] != cells_) visit(node(feeder[at], true), here);
                }
            }
            if (reached == 2 * cells_ || flow == enough) {
                if (reached == 2 * cells_)
                    for (std::size_t at = 0; at < cells_; ++at)
                        if (used[at] && seen[node(at, false)] == stamp && seen[node(at, true)] != stamp) neck.push_back(at);
                return flow;
            }
            for (std::size_t step = reached; came[step] != step; step = came[step]) {
                const std::size_t before = came[step], at = step / 2, behind = before / 2;
                if (step % 2 == 0 && before % 2 == 1 && at != behind) {
                    if (!to[at]) feeder[at] = behind;
                } else if (step % 2 == 1 && before % 2 == 0 && at == behind) {
                    used[at] = 1;
                } else if (step % 2 == 0 && before % 2 == 1 && at == behind) {
                    used[at] = 0;
                } else if (step % 2 == 1 && before % 2 == 0 && at != behind) {
                    if (feeder[behind] == at) feeder[behind] = cells_;
                }
            }
        }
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
        for (std::size_t round = 0; round < static_cast<std::size_t>(constants::power_relief.value); ++round) {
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
            std::vector<char> feeds(cells_, 0), draws(cells_, 0);
            struct End {
                std::size_t cell;
                double amps;
                std::vector<std::string> pins;
            };
            std::vector<End> ends;
            std::map<std::size_t, std::size_t> slot;
            for (const Seat& seat : rail.seats) {
                if (seat.senses || seat.amps == 0) continue;
                const auto found = slot.emplace(seat.seated ? seat.cell : seat.pin, ends.size());
                if (found.second) ends.push_back({found.first->first, 0, {}});
                ends[found.first->second].amps += seat.amps;
                ends[found.first->second].pins.push_back(seat.owner);
            }
            ends.erase(std::remove_if(ends.begin(), ends.end(), [](const End& end) { return end.amps == 0; }), ends.end());
            double fed = 0, drawn = 0;
            for (const End& end : ends) (end.amps > 0 ? fed : drawn) += std::abs(end.amps);
            const Nm least = static_cast<Nm>(std::max<std::int64_t>(1, solid_)) * grid_.cell;
            const auto needs_of = [&](double amps) { return width_for(amps, board_.rules.layers[layer_].copper, layer_ > 0 && layer_ + 1 < board_.rules.layers.size()); };
            const std::int64_t seek = static_cast<std::int64_t>(constants::power_seek.value);
            report.searched = static_cast<Nm>(seek) * grid_.cell;
            const auto landing = [&](const End& end, std::vector<char>& mark) {
                bool met = false;
                within(end.cell, girth_for(std::abs(end.amps)), [&](std::size_t beside) {
                    if (owner[beside] != self) return;
                    mark[beside] = 1;
                    met = true;
                });
                if (met) return true;
                std::optional<std::size_t> nearest;
                std::int64_t best = 0;
                within(end.cell, seek, [&](std::size_t beside) {
                    if (owner[beside] != self) return;
                    const std::int64_t across = grid_.column_of(beside) - grid_.column_of(end.cell), down = grid_.row_of(beside) - grid_.row_of(end.cell);
                    if (nearest && across * across + down * down >= best) return;
                    nearest = beside;
                    best = across * across + down * down;
                });
                if (!nearest) return false;
                within(*nearest, girth_for(std::abs(end.amps)), [&](std::size_t beside) {
                    if (owner[beside] == self) mark[beside] = 1;
                });
                return true;
            };
            const auto judge = [&](const std::vector<char>& from, const std::vector<char>& to, double amps) {
                const Nm needs = needs_of(amps);
                const std::size_t wanted = static_cast<std::size_t>((needs + grid_.cell - 1) / grid_.cell);
                std::vector<std::size_t> neck;
                const std::size_t across = cut(owner, self, from, to, wanted, neck);
                const Nm has = static_cast<Nm>(across) * grid_.cell;
                if (across >= wanted || needs - has <= report.needed - report.corridor) return;
                report.needed = needs;
                report.corridor = has;
                if (neck.empty()) {
                    for (std::size_t at = 0; at < cells_; ++at)
                        if (to[at]) {
                            report.weakest = grid_.centre(grid_.column_of(at), grid_.row_of(at));
                            break;
                        }
                    necks[static_cast<std::size_t>(self)].clear();
                    return;
                }
                std::int64_t column = 0, row = 0;
                for (const std::size_t at : neck) {
                    column += grid_.column_of(at);
                    row += grid_.row_of(at);
                }
                report.weakest = grid_.centre(column / static_cast<std::int64_t>(neck.size()), row / static_cast<std::int64_t>(neck.size()));
                necks[static_cast<std::size_t>(self)] = neck;
            };
            std::vector<std::vector<char>> lands;
            bool feeding = false, drawing = false;
            for (const End& end : ends) {
                std::vector<char> one(cells_, 0);
                if (!landing(end, one)) {
                    if (needs_of(std::abs(end.amps)) > least) report.unmeasured.insert(report.unmeasured.end(), end.pins.begin(), end.pins.end());
                    lands.emplace_back();
                    continue;
                }
                std::vector<char>& side = end.amps > 0 ? feeds : draws;
                for (std::size_t at = 0; at < cells_; ++at)
                    if (one[at]) side[at] = 1;
                (end.amps > 0 ? feeding : drawing) = true;
                lands.push_back(std::move(one));
            }
            if (fed > 0 && drawn > 0 && feeding && drawing) {
                judge(feeds, draws, std::min(fed, drawn));
                for (std::size_t index = 0; index < ends.size(); ++index) {
                    if (lands[index].empty()) continue;
                    if (ends[index].amps > 0) judge(lands[index], draws, std::min(ends[index].amps, drawn));
                    else judge(feeds, lands[index], std::min(-ends[index].amps, fed));
                }
            } else if ((fed > 0 || drawn > 0) && needs_of(fed > 0 && drawn > 0 ? std::min(fed, drawn) : std::max(fed, drawn)) > least) {
                report.unmeasured_path = true;
            }
            for (const Seat& seat : rail.seats) {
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
            Region region{rail.net, outline_of(grid_, part, static_cast<int>(order[rank])), static_cast<int>(rank) + 1};
            if (region.outline.empty()) continue;
            RailReport& report = plan.rails[static_cast<std::size_t>(piece.rail)];
            ++report.regions;
            report.area += static_cast<double>(piece.count) * static_cast<double>(grid_.cell) * static_cast<double>(grid_.cell);
            plan.regions.push_back(std::move(region));
        }
        return plan;
    }

    const World& world_;
    const Board& board_;
    const PowerVariant variant_;
    std::size_t layer_ = 0, cells_ = 0;
    Grid grid_;
    std::vector<Rail> rails_;
    std::vector<char> shut_;
    std::vector<std::vector<int>> foreign_;
    std::vector<int> seat_of_, claims_, firm_;
    std::map<std::string, std::size_t> pads_of_;
    std::vector<std::size_t> tight_;
    std::vector<double> memory_;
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
        if (trial.ample) {
            choice.kept = choice.tried.size() - 1;
            break;
        }
        if (trial.missing < choice.tried[choice.kept].missing) choice.kept = choice.tried.size() - 1;
    }
    return choice;
}

PowerPlan plan_power(const World& world, std::size_t layer, const std::vector<int>& rails, Nm cell, const PowerVariant& variant) {
    if (layer >= world.board().rules.layers.size() || cell <= 0) throw RouteError("route: a power plan needs a stated layer and a positive cell size");
    if (!(variant.press > 1) || !(variant.pinch >= 1)) throw RouteError("route: a power seed must grow the sharing charge each round and make a tight cell no cheaper than a roomy one");
    std::vector<int> laid = rails;
    seed_shuffle(laid, variant.seed, constants::axis_lay.value, layer);
    PowerPlan plan = Planner(world, layer, laid, cell, variant).run();
    const auto rank = [&](int net) { return std::find(rails.begin(), rails.end(), net) - rails.begin(); };
    std::stable_sort(plan.rails.begin(), plan.rails.end(), [&](const RailReport& one, const RailReport& two) { return rank(one.net) < rank(two.net); });
    return plan;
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
    out << "\n";
    for (const RailReport& rail : rails) {
        out << "  " << board.nets[static_cast<std::size_t>(rail.net)].name << ": " << rail.area / square << " mm2 in " << rail.regions << " regions, " << rail.joined << " of " << rail.pins
            << " pins over its copper; ";
        out << std::setprecision(3);
        const bool measured = rail.unmeasured.empty() && !rail.unmeasured_path;
        if (rail.current <= 0 && measured) out << "no pin current stated, corridors at the least width";
        else if (rail.needed == 0 && measured) out << "up to " << rail.current << " A in one place, copper wide enough for it everywhere";
        else if (rail.needed == 0) out << "up to " << rail.current << " A in one place";
        else
            out << "up to " << rail.current << " A in one place; TOO NARROW at " << layout::to_mm(rail.weakest.x) << ", " << layout::to_mm(rail.weakest.y) << ": " << layout::to_mm(rail.corridor)
                << " mm where " << layout::to_mm(rail.needed) << " mm is needed";
        if (!rail.unmeasured.empty()) {
            out << "; not measured in the plan, left to the check of the routed copper, these pins carry more current than its narrowest copper holds and none of its copper lies within " << layout::to_mm(rail.searched) << " mm of them:";
            for (const std::string& name : rail.unmeasured) out << " " << name;
        }
        if (rail.unmeasured_path) out << "; not measured in the plan, left to the check of the routed copper, no pin that feeds it or none that draws from it lies on its copper";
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
