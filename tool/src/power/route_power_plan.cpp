#include "route_power_internal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <iomanip>
#include <limits>
#include <map>
#include <queue>
#include <sstream>
#include <vector>

namespace schgen::route {
namespace {

constexpr NamedConstant relief_shy_pinch_limit{"relief_shy_pinch_limit", 500000, "nm", "policy",
    "pour width shortfall threshold below which local pinch relief allows relief_shy_extra_depth additional cell-borrowing steps from spacious neighbours"};
constexpr NamedConstant relief_shy_extra_depth{"relief_shy_extra_depth", 1, "cells", "policy",
    "additional local cell-borrowing depth and relief round headroom allowed when a pour is shy by less than relief_shy_pinch_limit"};
[[maybe_unused]] constexpr std::array route_power_plan_local_registry{relief_shy_pinch_limit, relief_shy_extra_depth};

}

namespace power_detail {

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

bool within_neck_box(const Box& box, Point at) {
    const Nm reach = static_cast<Nm>(constants::neck_reach.value);
    const Nm across = std::max<Nm>({0, box.x0 - at.x, at.x - box.x1});
    const Nm down = std::max<Nm>({0, box.y0 - at.y, at.y - box.y1});
    return static_cast<double>(across) * static_cast<double>(across) + static_cast<double>(down) * static_cast<double>(down) <=
           static_cast<double>(reach) * static_cast<double>(reach);
}

std::pair<Nm, Nm> octilinear_step(int ux, int uy, Nm pitch) {
    if (ux == 0 || uy == 0) return {static_cast<Nm>(ux) * pitch, static_cast<Nm>(uy) * pitch};
    Nm diag = static_cast<Nm>(std::llround(static_cast<double>(pitch) * constants::diagonal_share.value));
    while (2 * static_cast<__int128>(diag) * diag < static_cast<__int128>(pitch) * pitch) ++diag;
    return {static_cast<Nm>(ux) * diag, static_cast<Nm>(uy) * diag};
}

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

std::vector<Point> outline_of(const Grid& grid, const std::vector<int>& part, int wanted, std::int64_t r0, std::int64_t r1, std::int64_t c0, std::int64_t c1) {
    using Vertex = std::pair<std::int64_t, std::int64_t>;
    std::multimap<Vertex, Vertex> edges;
    const auto same = [&](std::int64_t column, std::int64_t row) { return grid.inside(column, row) && part[grid.index(column, row)] == wanted; };
    const std::int64_t row_start = std::max<std::int64_t>(0, r0);
    const std::int64_t row_end = r1 < 0 ? grid.rows - 1 : std::min(grid.rows - 1, r1);
    const std::int64_t col_start = std::max<std::int64_t>(0, c0);
    const std::int64_t col_end = c1 < 0 ? grid.columns - 1 : std::min(grid.columns - 1, c1);
    for (std::int64_t row = row_start; row <= row_end; ++row)
        for (std::int64_t column = col_start; column <= col_end; ++column) {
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

bool lands(const World& world, const std::map<int, std::vector<Box>>& surface_pads, const PlanRules& rules, int net, Point at, bool require_dam, Nm vip_inset) {
    const auto own = surface_pads.find(net);
    if (!rules.pad_vias && own != surface_pads.end())
        for (const Box& box : own->second)
            if (at.x >= box.x0 && at.x <= box.x1 && at.y >= box.y0 && at.y <= box.y1) return false;
    const Item probe = via(world.board(), net, at);
    return within(probe.shape, world.board().outline, world.board().rules.edge_clearance) && world.conflicts(probe).empty() &&
           (!require_dam || world.has_pad_mask_dam(probe, static_cast<Nm>(constants::pad_mask_dam.value), vip_inset));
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

Nm coarse_floor(Nm value, Nm origin, Nm step) {
    const Nm offset = value - origin;
    return offset >= 0 ? offset / step : -((-offset + step - 1) / step);
}

bool same_drop(const PinDrop& one, const PinDrop& two) {
    return one.net == two.net && one.pin == two.pin && one.face == two.face && one.from == two.from && one.width == two.width && one.vias == two.vias && one.path == two.path &&
           one.widths == two.widths && one.pad_face == two.pad_face && one.pad_stubs == two.pad_stubs && one.pad_stub_width == two.pad_stub_width;
}

Planner::Planner(const World& world, const PowerSite& site, std::size_t layer, const std::vector<int>& nets, Nm cell, const PowerVariant& variant, const PlanRules& rules,
        const std::map<int, double>& shares)
    : world_(world), board_(world.board()), site_(site), variant_(variant), rules_(rules), shares_(shares), layer_(layer) {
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

PowerPlan Planner::run() {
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
    const auto orphaned_sole_amps_of = [&](const Rail& rail) {
        const double anchor_floor = constants::feed_anchor_amps.value;
        std::size_t feeds = 0, draws = 0;
        for (const Seat& seat : rail.seats) {
            if (!seat.seated) continue;
            if (seat.amps >= anchor_floor) ++feeds;
            else if (-seat.amps >= anchor_floor) ++draws;
        }
        double missed = 0.0;
        for (const Seat& seat : rail.seats) {
            if (!seat.seated || rail.centre[seat.cell]) continue;
            const bool is_sole_feed = feeds == 1 && seat.amps >= anchor_floor;
            const bool is_sole_draw = draws == 1 && -seat.amps >= anchor_floor;
            if ((is_sole_feed || is_sole_draw) && needs_of(rail.net, std::abs(seat.amps)) > rules_.least)
                missed += std::abs(seat.amps);
        }
        return missed;
    };
    double orphaned_before = 0.0;
    std::vector<char> had_orphan(rails_.size(), 0);
    for (std::size_t index = 0; index < rails_.size(); ++index) {
        const double missed = orphaned_sole_amps_of(rails_[index]);
        if (missed > 0.0) {
            orphaned_before += missed;
            had_orphan[index] = 1;
        }
    }
    if (orphaned_before > 0.0) {
        std::vector<std::size_t> saved_roots(rails_.size(), 0);
        std::vector<std::vector<char>> saved_owned(rails_.size()), saved_claimed(rails_.size()), saved_centre(rails_.size());
        std::vector<std::vector<std::uint8_t>> saved_flags(rails_.size());
        std::vector<std::vector<std::size_t>> saved_parent(rails_.size()), saved_trail(rails_.size());
        std::vector<std::vector<std::int64_t>> saved_girth(rails_.size());
        std::vector<double> saved_heaviest(rails_.size(), 0);
        for (std::size_t index = 0; index < rails_.size(); ++index) {
            saved_roots[index] = rails_[index].root;
            saved_owned[index] = rails_[index].owned;
            saved_claimed[index] = rails_[index].claimed;
            saved_centre[index] = rails_[index].centre;
            saved_flags[index] = rails_[index].flags;
            saved_parent[index] = rails_[index].parent;
            saved_trail[index] = rails_[index].trail;
            saved_girth[index] = rails_[index].girth;
            saved_heaviest[index] = rails_[index].heaviest;
        }
        const std::vector<int> saved_claims = claims_, saved_firm = firm_;
        for (Rail& rail : rails_) lift(rail);
        std::vector<std::size_t> promoted_order = order;
        std::stable_sort(promoted_order.begin(), promoted_order.end(), [&](std::size_t a, std::size_t b) {
            if (had_orphan[a] != had_orphan[b]) return had_orphan[a] != 0;
            return rails_[a].trunk > rails_[b].trunk;
        });
        for (const std::size_t index : promoted_order) {
            Rail& rail = rails_[index];
            if (!root_again(rail)) continue;
            reach(rail, std::numeric_limits<std::size_t>::max());
            swell(rail);
        }
        double orphaned_after = 0.0;
        for (const Rail& rail : rails_) orphaned_after += orphaned_sole_amps_of(rail);
        if (orphaned_after >= orphaned_before) {
            for (std::size_t index = 0; index < rails_.size(); ++index) {
                rails_[index].root = saved_roots[index];
                rails_[index].owned = std::move(saved_owned[index]);
                rails_[index].claimed = std::move(saved_claimed[index]);
                rails_[index].centre = std::move(saved_centre[index]);
                rails_[index].flags = std::move(saved_flags[index]);
                rails_[index].parent = std::move(saved_parent[index]);
                rails_[index].trail = std::move(saved_trail[index]);
                rails_[index].girth = std::move(saved_girth[index]);
                rails_[index].heaviest = saved_heaviest[index];
            }
            claims_ = saved_claims;
            firm_ = saved_firm;
        }
    }
    PowerPlan plan = spread();
    plan.disputed = std::move(disputed);
    return plan;
}

bool Planner::bare(const Rail& rail, std::size_t at) const {
    return !survey_->shut[at] && !rail.sensed[at] && std::none_of(survey_->foreign[at].begin(), survey_->foreign[at].end(), [&](int other) { return other != rail.net; });
}

void Planner::survey() {
    const auto found = site_.surveys.find(layer_);
    if (found != site_.surveys.end() && found->second && world_.size() == board_.fixed.size() && found->second->origin == grid_.origin && found->second->cell == grid_.cell &&
        found->second->columns == grid_.columns && found->second->rows == grid_.rows && found->second->clearance == keep_) {
        survey_ = found->second.get();
        return;
    }
    local_survey_ = build_layer_survey(world_, layer_, grid_.cell, keep_);
    survey_ = &local_survey_;
}

void Planner::seat() {
    seat_of_.assign(cells_, unowned);
    for (const Item& item : board_.fixed)
        if (item.kind == ItemKind::pad) ++pads_of_[item.owner];
    struct PendingSeat {
        std::size_t rail_index = 0;
        std::size_t seat_index = 0;
        std::int64_t column = 0;
        std::int64_t row = 0;
        int tier = 0;
        double magnitude = 0;
    };
    std::vector<PendingSeat> pending;
    std::vector<std::size_t> feed_counts(rails_.size(), 0), draw_counts(rails_.size(), 0);
    const double anchor_floor = constants::feed_anchor_amps.value;
    for (std::size_t index = 0; index < rails_.size(); ++index) {
        Rail& rail = rails_[index];
        rail.sensed.assign(cells_, 0);
        const NetClass& entry = board_.rules.classes[board_.nets[static_cast<std::size_t>(rail.net)].net_class];
        const Nm clear = board_.rules.vias[entry.via].pad + entry.clearance + std::max(entry.clearance, static_cast<Nm>(constants::mask_dam_gap.value)) + grid_.cell;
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
            const std::size_t seat_index = rail.seats.size();
            if (!seat.senses) {
                if (seat.amps >= anchor_floor) ++feed_counts[index];
                else if (-seat.amps >= anchor_floor) ++draw_counts[index];
                pending.push_back({index, seat_index, column, row, 0, std::abs(seat.amps)});
            }
            rail.seats.push_back(std::move(seat));
        }
    }
    for (PendingSeat& entry : pending) {
        const Seat& seat = rails_[entry.rail_index].seats[entry.seat_index];
        if (seat.amps >= anchor_floor) entry.tier = feed_counts[entry.rail_index] == 1 ? (2 + 2) : (2 + 1);
        else if (-seat.amps >= anchor_floor) entry.tier = draw_counts[entry.rail_index] == 1 ? 2 : 1;
    }
    std::stable_sort(pending.begin(), pending.end(), [](const PendingSeat& a, const PendingSeat& b) {
        const bool a_anchor = a.tier > 0;
        const bool b_anchor = b.tier > 0;
        if (a_anchor != b_anchor) return a_anchor;
        if (a_anchor && a.magnitude != b.magnitude) return a.magnitude > b.magnitude;
        if (a_anchor && a.tier != b.tier) return a.tier > b.tier;
        return false;
    });
    for (const PendingSeat& entry : pending) {
        Rail& rail = rails_[entry.rail_index];
        Seat& seat = rail.seats[entry.seat_index];
        const int self = static_cast<int>(entry.rail_index);
        for (std::int64_t ring = 0; ring <= static_cast<std::int64_t>(constants::power_seek.value) && !seat.seated; ++ring)
            for (std::int64_t down = -ring; down <= ring && !seat.seated; ++down)
                for (std::int64_t across = -ring; across <= ring && !seat.seated; ++across) {
                    if (std::max(std::abs(down), std::abs(across)) != ring || !grid_.inside(entry.column + across, entry.row + down)) continue;
                    const std::size_t at = grid_.index(entry.column + across, entry.row + down);
                    bool clear = bare(rail, at);
                    around(at, [&](std::size_t beside) { clear = clear && (seat_of_[beside] == unowned || seat_of_[beside] == self); });
                    if (!clear) continue;
                    seat.cell = at;
                    seat.seated = true;
                }
        if (seat.seated) seat_of_[seat.cell] = self;
    }
}

void Planner::open_up() {
    for (std::size_t index = 0; index < rails_.size(); ++index) {
        Rail& rail = rails_[index];
        const int self = static_cast<int>(index);
        rail.open.assign(cells_, 0);
        rail.roomy.assign(cells_, 0);
        rail.wanted.assign(cells_, 0);
        rail.flags.assign(cells_, 0);
        rail.wanted_cells.clear();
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
                if (!rail.wanted[seat.cell]) {
                    rail.wanted[seat.cell] = 1;
                    rail.flags[seat.cell] = static_cast<std::uint8_t>(rail.flags[seat.cell] | flag_wanted);
                    rail.wanted_cells.push_back(seat.cell);
                }
                rail.draw[seat.cell] += seat.amps;
                fed += std::max(seat.amps, 0.0);
                ++rail.sought;
            }
        rail.trunk = girth_for(rail.net, fed);
        widen(rail);
    }
}

void Planner::widen(Rail& rail) {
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
    const std::uint8_t keep_mask = static_cast<std::uint8_t>(~(flag_roomy | flag_broad));
    for (std::size_t at = 0; at < cells_; ++at) {
        std::uint8_t f = static_cast<std::uint8_t>(rail.flags[at] & keep_mask);
        if (rail.clearance[at] > least_) {
            rail.roomy[at] = 1;
            f = static_cast<std::uint8_t>(f | flag_roomy);
        }
        if (rail.clearance[at] > rail.trunk) {
            rail.broad[at] = 1;
            f = static_cast<std::uint8_t>(f | flag_broad);
        }
        rail.flags[at] = f;
    }
}

double Planner::share_of(int net) const {
    const auto found = shares_.find(net);
    if (found == shares_.end() || found->second >= 1.0) return 1.0;
    return std::max(0.0, found->second);
}

Nm Planner::needs_of(int net, double amps) const {
    const Nm full = width_for(amps, board_.rules.layers[layer_].copper, inner());
    if (full <= 0) return 0;
    const double share = share_of(net);
    if (share >= 1.0) return full;
    return static_cast<Nm>(std::ceil(static_cast<double>(full) * share));
}

std::int64_t Planner::girth_for(int net, double amps) const {
    const Nm needed = needs_of(net, amps);
    if (needed == 0) return least_;
    const Nm coarse = static_cast<Nm>(constants::current_cell.value);
    const Nm quantized = needed > 0 ? ((needed + coarse - 1) / coarse) * coarse : 0;
    const Nm target = quantized + loss_;
    return std::max<std::int64_t>(least_, ((target + grid_.cell - 1) / grid_.cell) / 2);
}

std::int64_t Planner::pad_halo_for(int net) const {
    const Nm margin = landing_margin(net) + grid_.cell / 2;
    return std::max<std::int64_t>(least_, (margin + grid_.cell - 1) / grid_.cell);
}

void Planner::gather() {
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
    gap_bound_ = std::max({board_.rules.hole_spacing, static_cast<Nm>(constants::via_foreign_pad_dam.value), static_cast<Nm>(constants::power_via_foreign_pad_dam.value)});
    for (std::size_t first = 0; first < board_.rules.classes.size(); ++first)
        for (std::size_t second = 0; second < board_.rules.classes.size(); ++second) gap_bound_ = std::max(gap_bound_, board_.rules.clearance(first, second));
    for (const Item& item : site_.held) gap_bound_ = std::max(gap_bound_, item.clearance);
}

void Planner::root_in(Rail& rail, const std::vector<int>& group, int widest) {
    bool rooted = false;
    double most = 0;
    for (const Seat& seat : rail.seats) {
        if (!seat.seated || group[seat.cell] != widest || (rooted && seat.amps <= most)) continue;
        rail.root = seat.cell;
        most = seat.amps;
        rooted = true;
    }
}

int Planner::best_group(const Rail& rail, const std::vector<int>& group, const std::vector<std::size_t>& held) const {
    std::vector<double> feed_amps(held.size(), 0.0), draw_amps(held.size(), 0.0);
    const double anchor_floor = constants::feed_anchor_amps.value;
    for (const Seat& seat : rail.seats) {
        if (!seat.seated || group[seat.cell] == unowned) continue;
        const std::size_t id = static_cast<std::size_t>(group[seat.cell]);
        if (seat.amps >= anchor_floor) feed_amps[id] += seat.amps;
        else if (-seat.amps >= anchor_floor) draw_amps[id] += -seat.amps;
    }
    int pick = 0;
    for (std::size_t id = 1; id < held.size(); ++id) {
        const std::size_t cur = static_cast<std::size_t>(pick);
        const bool id_both = feed_amps[id] > 0.0 && draw_amps[id] > 0.0;
        const bool cur_both = feed_amps[cur] > 0.0 && draw_amps[cur] > 0.0;
        if (id_both != cur_both) {
            if (id_both) pick = static_cast<int>(id);
            continue;
        }
        if (held[id] > held[cur]) pick = static_cast<int>(id);
    }
    return pick;
}

void Planner::keep_widest() {
    for (Rail& rail : rails_) {
        std::vector<std::size_t> held;
        const std::vector<int> group = groups_of(rail, [&](std::size_t at) { return rail.roomy[at] || rail.wanted[at]; }, held);
        if (held.empty()) continue;
        const int widest = best_group(rail, group, held);
        for (Seat& seat : rail.seats)
            if (seat.seated && group[seat.cell] != widest) {
                seat.seated = false;
                seat_of_[seat.cell] = unowned;
            }
        root_in(rail, group, widest);
    }
}

bool Planner::root_again(Rail& rail) {
    std::vector<std::size_t> held;
    const std::vector<int> group = groups_of(rail, [&](std::size_t at) {
        if (rail.wanted[at]) return barred(rail, at) == 0;
        if (!rail.roomy[at]) return false;
        int shut = 0;
        within(at, least_, [&](std::size_t beside) { shut += barred(rail, beside); });
        return shut == 0;
    }, held);
    if (held.empty()) return false;
    root_in(rail, group, best_group(rail, group, held));
    return true;
}

void Planner::lift(Rail& rail) {
    for (std::size_t at = 0; at < cells_; ++at)
        if (!rail.claimed.empty() && rail.claimed[at]) {
            --claims_[at];
            if (rail.settled) --firm_[at];
        }
    rail.centre.assign(cells_, 0);
    const std::uint8_t clear_centre = static_cast<std::uint8_t>(~flag_centre);
    for (std::uint8_t& f : rail.flags) f = static_cast<std::uint8_t>(f & clear_centre);
    rail.owned.assign(cells_, 0);
    rail.claimed.assign(cells_, 0);
    rail.heaviest = 0;
    rail.girth.assign(cells_, 0);
    rail.parent.assign(cells_, 0);
    rail.trail.clear();
}

void Planner::own(Rail& rail, std::size_t at) {
    if (!rail.open[at] || rail.owned[at] || barred(rail, at) > 0) return;
    rail.owned[at] = 1;
    around(at, [&](std::size_t beside) {
        if (rail.claimed[beside]) return;
        rail.claimed[beside] = 1;
        ++claims_[beside];
        if (rail.settled) ++firm_[beside];
    });
}

void Planner::take(Rail& rail, std::size_t centre) {
    rail.centre[centre] = 1;
    rail.flags[centre] = static_cast<std::uint8_t>(rail.flags[centre] | flag_centre);
    if (rail.wanted[centre]) own(rail, centre);
    else within(centre, least_, [&](std::size_t at) { own(rail, at); });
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
    const std::uint32_t sweep = sweep_;
    const std::uint32_t cost_epoch = cost_epoch_;
    constexpr std::size_t heap_arity = side_x.size();
    const auto better = [](const ReachEntry& a, const ReachEntry& b) {
        return a.cost < b.cost || (a.cost == b.cost && a.cell < b.cell);
    };
    open_.clear();
    const auto heap_push = [&](ReachEntry entry) {
        std::size_t i = open_.size();
        open_.push_back(entry);
        while (i > 0) {
            const std::size_t p = (i - 1) / heap_arity;
            if (!better(entry, open_[p])) break;
            open_[i] = open_[p];
            i = p;
        }
        open_[i] = entry;
    };
    const auto heap_pop = [&]() -> ReachEntry {
        const ReachEntry top = open_.front();
        const ReachEntry last = open_.back();
        open_.pop_back();
        const std::size_t n = open_.size();
        if (n > 0) {
            std::size_t i = 0;
            for (;;) {
                const std::size_t first = i * heap_arity + 1;
                if (first >= n) break;
                std::size_t best = first;
                const std::size_t end = std::min(n, first + heap_arity);
                for (std::size_t c = first + 1; c < end; ++c)
                    if (better(open_[c], open_[best])) best = c;
                if (!better(open_[best], last)) break;
                open_[i] = open_[best];
                i = best;
            }
            open_[i] = last;
        }
        return top;
    };
    if (rail.trail.empty()) {
        take(rail, rail.root);
        rail.parent[rail.root] = rail.root;
        rail.trail.push_back(rail.root);
    }
    ReachNode* const nodes = nodes_.data();
    const std::uint8_t* const flags = rail.flags.data();
    for (const std::size_t at : rail.trail) {
        nodes[at].cost_stamp = cost_epoch;
        nodes[at].cost = 0;
        heap_push({0, at});
    }
    std::size_t left = 0, joined = 0;
    for (const std::size_t cell : rail.wanted_cells)
        if ((flags[cell] & flag_centre) == 0) ++left;
    const std::int64_t cols = grid_.columns, rows = grid_.rows;
    const std::size_t ucols = static_cast<std::size_t>(cols);
    const double* const mem = memory_.data();
    const int* const claims = claims_.data();
    const int* const firm = firm_.data();
    const char* const claimed = rail.claimed.data();
    const bool settled = rail.settled;
    const double press = press_;
    const double pinch = variant_.pinch;
    const bool unit_reach = least_ == 1;
    while (!open_.empty() && left > 0 && joined < most) {
        const ReachEntry cur = heap_pop();
        const double spent = cur.cost;
        const std::size_t at = cur.cell;
        if (spent > nodes[at].cost) continue;
        if ((flags[at] & (flag_wanted | flag_centre)) == flag_wanted) {
            path_.clear();
            for (std::size_t step = at; (flags[step] & flag_centre) == 0; step = static_cast<std::size_t>(nodes[step].came)) path_.push_back(step);
            std::reverse(path_.begin(), path_.end());
            for (const std::size_t step : path_) {
                if ((flags[step] & flag_wanted) != 0) --left;
                take(rail, step);
                rail.parent[step] = static_cast<std::size_t>(nodes[step].came);
                rail.trail.push_back(step);
                nodes[step].cost_stamp = cost_epoch;
                nodes[step].cost = 0;
                heap_push({0, step});
            }
            ++joined;
            continue;
        }
        const auto relax = [&](std::size_t next, std::int64_t ncol, std::int64_t nrow) {
            const std::uint8_t f = flags[next];
            const bool pin = (f & flag_wanted) != 0;
            if (!pin && (f & flag_roomy) == 0) return;
            ReachNode& dst = nodes[next];
            const double min_w = (pin || (f & flag_broad) != 0) ? 1.0 : pinch;
            const bool has_cost = dst.cost_stamp == cost_epoch;
            if (has_cost && spent + min_w >= dst.cost) return;
            if (dst.weight_stamp != sweep) {
                double load = 0, crowd = 0;
                int shut = 0;
                if (pin) {
                    load = mem[next];
                    const int cl = claimed[next] ? 1 : 0;
                    crowd = static_cast<double>(claims[next] - cl);
                    if (settled) shut = firm[next] - cl;
                } else if (unit_reach && ncol > 0 && ncol + 1 < cols && nrow > 0 && nrow + 1 < rows) {
                    const auto add_cell = [&](std::size_t idx) {
                        load += mem[idx];
                        const int cl = claimed[idx] ? 1 : 0;
                        crowd += static_cast<double>(claims[idx] - cl);
                        if (settled) shut += firm[idx] - cl;
                    };
                    const std::size_t up = next - ucols, dn = next + ucols;
                    add_cell(up - 1);
                    add_cell(up);
                    add_cell(up + 1);
                    add_cell(next - 1);
                    add_cell(next);
                    add_cell(next + 1);
                    add_cell(dn - 1);
                    add_cell(dn);
                    add_cell(dn + 1);
                } else {
                    within(next, least_, [&](std::size_t beside) {
                        load += mem[beside];
                        const int cl = claimed[beside] ? 1 : 0;
                        crowd += static_cast<double>(claims[beside] - cl);
                        if (settled) shut += firm[beside] - cl;
                    });
                }
                dst.step_w = shut > 0 ? -1 : (1.0 + load) * (1.0 + press * crowd) * min_w;
                dst.weight_stamp = sweep;
            }
            if (dst.step_w < 0.0) return;
            const double reached = spent + dst.step_w;
            if (has_cost && reached >= dst.cost) return;
            dst.cost_stamp = cost_epoch;
            dst.cost = reached;
            dst.came = static_cast<std::uint32_t>(at);
            heap_push({reached, next});
        };
        const std::int64_t col = static_cast<std::int64_t>(at) % cols;
        const std::int64_t row = static_cast<std::int64_t>(at) / cols;
        if (col + 1 < cols) relax(at + 1, col + 1, row);
        if (row + 1 < rows) relax(at + ucols, col, row + 1);
        if (col > 0) relax(at - 1, col - 1, row);
        if (row > 0) relax(at - ucols, col, row - 1);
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
        rail.girth[at] = rail.wanted[at] && carry_[at] == 0 ? 0 : girth_for(rail.net, carry_[at]);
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
    if (widened) {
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
    if (rail.settled) {
        const std::int64_t halo = pad_halo_for(rail.net);
        for (const std::size_t at : rail.trail)
            if (rail.wanted[at]) within(at, halo, [&](std::size_t c) { own(rail, c); });
        if (!rules_.pad_vias) {
            for (std::size_t i = 0; i < loads_.size(); ++i) {
                if (loads_[i].net != rail.net) continue;
                std::optional<std::size_t> best_sc;
                Nm best_dist = 0;
                for (const Spot& spot : landings_[i]) {
                    if (spot.first.x < grid_.origin.x || spot.first.y < grid_.origin.y) continue;
                    const std::int64_t col = (spot.first.x - grid_.origin.x) / grid_.cell;
                    const std::int64_t row = (spot.first.y - grid_.origin.y) / grid_.cell;
                    if (!grid_.inside(col, row)) continue;
                    const std::size_t sc = grid_.index(col, row);
                    if (!rail.open[sc] || barred(rail, sc) > 0) continue;
                    if (best_sc && spot.second >= best_dist) continue;
                    bool reaches_owned = false;
                    within(sc, halo, [&](std::size_t c) { reaches_owned = reaches_owned || rail.owned[c] != 0; });
                    if (!reaches_owned) continue;
                    best_sc = sc;
                    best_dist = spot.second;
                }
                if (best_sc) within(*best_sc, halo, [&](std::size_t c) { own(rail, c); });
            }
        }
    }
}

std::size_t Planner::contested() {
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

PowerPlan Planner::spread() {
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
    std::vector<std::size_t> spread_order(rails_.size());
    for (std::size_t index = 0; index < spread_order.size(); ++index) spread_order[index] = index;
    std::stable_sort(spread_order.begin(), spread_order.end(), [&](std::size_t a, std::size_t b) {
        const Rail& one = rails_[a];
        const Rail& two = rails_[b];
        const bool one_heavy = one.heaviest > 0.0;
        const bool two_heavy = two.heaviest > 0.0;
        if (one_heavy != two_heavy) return one_heavy;
        if (one.trunk != two.trunk) return one.trunk > two.trunk;
        return one.sought > two.sought;
    });
    std::vector<std::vector<std::size_t>> frontiers(rails_.size());
    for (const std::size_t index : spread_order)
        for (std::size_t at = 0; at < cells_; ++at)
            if (owner[at] == static_cast<int>(index)) frontiers[index].push_back(at);
    std::vector<std::vector<std::size_t>> next_frontiers(rails_.size());
    bool expanded = true;
    while (expanded) {
        expanded = false;
        for (const std::size_t index : spread_order) {
            const int rail = static_cast<int>(index);
            std::vector<std::size_t>& cur = frontiers[index];
            std::vector<std::size_t>& nxt = next_frontiers[index];
            nxt.clear();
            for (const std::size_t at : cur) {
                for (std::size_t side = 0; side < side_x.size(); ++side) {
                    const std::int64_t column = grid_.column_of(at) + side_x[side], row = grid_.row_of(at) + side_y[side];
                    if (!grid_.inside(column, row)) continue;
                    const std::size_t dest = grid_.index(column, row);
                    if (owner[dest] != unowned || !usable(rail, dest)) continue;
                    owner[dest] = rail;
                    nxt.push_back(dest);
                    expanded = true;
                }
            }
            cur.swap(nxt);
        }
    }
    std::vector<std::vector<std::size_t>> necks;
    JudgeCache cache;
    PowerPlan plan = settle(owner, necks, std::nullopt, false, nullptr, nullptr, nullptr, nullptr, &cache);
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
    std::vector<int> pinned_seat(cells_, unowned);
    std::vector<int> pinned_nonzero_seat(cells_, unowned);
    for (std::size_t index = 0; index < rails_.size(); ++index)
        for (const Seat& seat : rails_[index].seats)
            if (seat.seated) {
                pinned_seat[seat.cell] = static_cast<int>(index);
                if (std::abs(seat.amps) > 0.0) pinned_nonzero_seat[seat.cell] = static_cast<int>(index);
            }
    const auto borrow_step = [&](std::vector<int>& trial, int tight, const std::vector<int>& donors, const std::vector<char>* mask,
                                 const std::vector<int>& pinned, bool claim_free = false) {
        const auto is_donor = [&](int who) { return std::find(donors.begin(), donors.end(), who) != donors.end(); };
        std::vector<std::size_t> gained;
        for (std::size_t at = 0; at < cells_; ++at) {
            if (trial[at] != unowned || !bare(rails_[static_cast<std::size_t>(tight)], at)) continue;
            if (mask != nullptr && !(*mask)[at]) continue;
            bool mine = false, theirs = false, third = false, hits_seat = false;
            around(at, [&](std::size_t near) {
                const int who = trial[near];
                if (who == tight) mine = true;
                else if (is_donor(who)) {
                    theirs = true;
                    if (pinned[near] == who) hits_seat = true;
                } else if (who != unowned) third = true;
            });
            if (mine && !third && !hits_seat && (theirs || (claim_free && !theirs))) gained.push_back(at);
        }
        if (gained.empty()) return false;
        for (const std::size_t at : gained) trial[at] = tight;
        for (const std::size_t at : gained)
            around(at, [&](std::size_t near) {
                if (is_donor(trial[near])) trial[near] = unowned;
            });
        return true;
    };
    const auto relief_spared = [&](const PowerPlan& judged, int tight) {
        for (std::size_t index = 0; index < plan.rails.size(); ++index)
            if (static_cast<int>(index) != tight && judged.rails[index].needed - judged.rails[index].corridor > plan.rails[index].needed - plan.rails[index].corridor) return false;
        return true;
    };
    std::vector<std::pair<int, int>> pushes;
    const std::size_t relief_rounds = variant_.relief ? static_cast<std::size_t>(constants::power_relief.value) : 0;
    const std::int64_t probe_cells = static_cast<std::int64_t>(constants::relief_probe_cells.value);
    const std::size_t local_depth = static_cast<std::size_t>(constants::relief_local_depth.value);
    const std::size_t drop_budget = static_cast<std::size_t>(constants::relief_drop_budget.value);
    const Nm shy_limit = static_cast<Nm>(relief_shy_pinch_limit.value);
    const std::size_t shy_extra = variant_.relief ? static_cast<std::size_t>(relief_shy_extra_depth.value) : 0;
    for (std::size_t round = 0; round < relief_rounds + shy_extra; ++round) {
        const std::size_t round_start = drop_misses_;
        const auto spent = [&]() { return drop_misses_ - round_start >= drop_budget; };
        int tight = unowned;
        Nm worst = 0;
        for (std::size_t index = 0; index < plan.rails.size(); ++index)
            if (plan.rails[index].needed - plan.rails[index].corridor > worst) {
                worst = plan.rails[index].needed - plan.rails[index].corridor;
                tight = static_cast<int>(index);
            }
        if (round >= relief_rounds && (tight == unowned || worst >= shy_limit)) break;
        if (tight != unowned) {
            const std::size_t tight_idx = static_cast<std::size_t>(tight);
            std::vector<std::size_t> focus = necks[tight_idx];
            if (focus.empty()) {
                const Point weak = plan.rails[tight_idx].weakest;
                const std::int64_t wc = (weak.x - grid_.origin.x) / grid_.cell, wr = (weak.y - grid_.origin.y) / grid_.cell;
                if (grid_.inside(wc, wr)) focus.push_back(grid_.index(wc, wr));
            }
            std::vector<int> beside;
            for (const std::size_t at : focus)
                within(at, probe_cells, [&](std::size_t near) {
                    if (owner[near] != unowned && owner[near] != tight && std::find(beside.begin(), beside.end(), owner[near]) == beside.end()) beside.push_back(owner[near]);
                });
            if (beside.empty()) {
                for (std::size_t at = 0; at < cells_; ++at) {
                    if (owner[at] != unowned || !bare(rails_[tight_idx], at)) continue;
                    bool mine = false;
                    around(at, [&](std::size_t near) { mine = mine || owner[near] == tight; });
                    if (!mine) continue;
                    around(at, [&](std::size_t near) {
                        if (owner[near] != unowned && owner[near] != tight && std::find(beside.begin(), beside.end(), owner[near]) == beside.end()) beside.push_back(owner[near]);
                    });
                }
            }
            const std::int64_t needed_cells = (plan.rails[tight_idx].needed + grid_.cell - 1) / grid_.cell;
            const std::int64_t local_radius = std::max<std::int64_t>(2 * probe_cells, needed_cells);
            std::vector<int> local_beside;
            std::vector<char> seen_local(rails_.size(), 0);
            for (const std::size_t at : focus)
                within(at, local_radius, [&](std::size_t near) {
                    const int who = owner[near];
                    if (who != unowned && who != tight && !seen_local[static_cast<std::size_t>(who)]) {
                        seen_local[static_cast<std::size_t>(who)] = 1;
                        local_beside.push_back(who);
                    }
                });
            const auto by_donor_rank = [&](int a, int b) {
                if (rails_[static_cast<std::size_t>(a)].trunk != rails_[static_cast<std::size_t>(b)].trunk)
                    return rails_[static_cast<std::size_t>(a)].trunk < rails_[static_cast<std::size_t>(b)].trunk;
                return a < b;
            };
            std::stable_sort(beside.begin(), beside.end(), by_donor_rank);
            std::stable_sort(local_beside.begin(), local_beside.end(), by_donor_rank);
            if (worst >= shy_limit && local_beside.size() > 2) local_beside.resize(2);
            const std::size_t eff_local_depth = worst < shy_limit ? local_depth + shy_extra + 1 : local_depth;
            int into = unowned;
            PowerPlan best;
            std::vector<int> best_owner;
            std::vector<std::vector<std::size_t>> best_necks;
            JudgeCache best_cache;
            const std::size_t base_seated = seated(plan);
            const Nm pinch_limit = 2 * probe_cells * grid_.cell;
            const auto try_local_relief = [&]() {
                if (focus.empty() || local_beside.empty() || eff_local_depth == 0 || plan.rails[tight_idx].corridor <= 0 || worst > pinch_limit) return;
                std::vector<char> local_mask(cells_, 0);
                for (const std::size_t at : focus) within(at, local_radius, [&](std::size_t near) { local_mask[near] = 1; });
                const Nm tight_before = plan.rails[tight_idx].needed - plan.rails[tight_idx].corridor;
                std::size_t nonzero_seated = 0;
                for (std::size_t index = 0; index < rails_.size(); ++index)
                    for (const Seat& seat : rails_[index].seats)
                        if (!seat.senses && seat.seated && cache.settled_owner[seat.cell] == static_cast<int>(index) && std::abs(seat.amps) > 0.0)
                            ++nonzero_seated;
                const auto only_zero_donor_unseated = [&](const PowerPlan& judged, const JudgeCache& trial_cache) {
                    if (judged.rails[tight_idx].joined < plan.rails[tight_idx].joined) return false;
                    if (trial_cache.settled_owner.size() != cells_ || cache.settled_owner.size() != cells_) return false;
                    for (std::size_t index = 0; index < rails_.size(); ++index) {
                        if (plan.rails[index].joined > 0 && judged.rails[index].joined == 0) return false;
                        const int self = static_cast<int>(index);
                        for (const Seat& seat : rails_[index].seats) {
                            if (seat.senses || !seat.seated) continue;
                            if (cache.settled_owner[seat.cell] == self && trial_cache.settled_owner[seat.cell] != self) {
                                if (self == tight || std::abs(seat.amps) > 0.0) return false;
                            }
                        }
                    }
                    return true;
                };
                const auto try_local_donors = [&](const std::vector<int>& donors, const std::vector<int>& pinned, bool allow_zero_unseat, int label_donor, bool* broke_spared = nullptr) {
                    std::vector<int> trial = owner;
                    for (std::size_t step = 0; step < eff_local_depth; ++step) {
                        if (spent()) break;
                        if (!borrow_step(trial, tight, donors, &local_mask, pinned, true)) break;
                        std::vector<std::vector<std::size_t>> trial_necks;
                        JudgeCache trial_cache;
                        bool screened = false;
                        const std::size_t floor_count = allow_zero_unseat ? nonzero_seated : base_seated;
                        PowerPlan judged = settle(trial, trial_necks, floor_count, false, &screened, &plan, &necks, &cache, &trial_cache);
                        if (screened) break;
                        if (!relief_spared(judged, tight)) {
                            if (step == 0 && broke_spared != nullptr) *broke_spared = true;
                            break;
                        }
                        if (allow_zero_unseat ? !only_zero_donor_unseated(judged, trial_cache) : seated(judged) < base_seated) break;
                        const Nm tight_after = judged.rails[tight_idx].needed - judged.rails[tight_idx].corridor;
                        if (tight_after < tight_before && lacking(judged) < lacking(into == unowned ? plan : best)) {
                            into = label_donor;
                            best = std::move(judged);
                            best_owner = trial;
                            best_necks = std::move(trial_necks);
                            best_cache = std::move(trial_cache);
                            if (best.rails[tight_idx].needed == 0) break;
                        }
                    }
                };
                std::vector<int> multi_donors;
                for (const int other : local_beside) {
                    if (spent()) break;
                    bool broke_spared = false;
                    try_local_donors({other}, pinned_seat, false, other, &broke_spared);
                    if (!broke_spared) multi_donors.push_back(other);
                    if (into != unowned && best.rails[tight_idx].needed == 0) break;
                }
                if (into == unowned && multi_donors.size() >= 2) {
                    try_local_donors(multi_donors, pinned_seat, false, multi_donors.front());
                }
                if (into == unowned && worst < shy_limit) {
                    std::vector<int> shy_multi_donors;
                    for (const int other : local_beside) {
                        if (spent()) break;
                        bool broke_spared = false;
                        try_local_donors({other}, pinned_nonzero_seat, true, other, &broke_spared);
                        if (!broke_spared) shy_multi_donors.push_back(other);
                        if (into != unowned && best.rails[tight_idx].needed == 0) break;
                    }
                    if (into == unowned && shy_multi_donors.size() >= 2) {
                        try_local_donors(shy_multi_donors, pinned_nonzero_seat, true, shy_multi_donors.front());
                    }
                }
            };
            bool tried_local = false;
            if (worst < shy_limit && !focus.empty() && !local_beside.empty()) {
                try_local_relief();
                tried_local = true;
            }
            if (into == unowned) {
                for (const int other : beside) {
                    if (spent()) break;
                    std::vector<int> trial = owner;
                    if (!borrow_step(trial, tight, {other}, nullptr, pinned_seat)) continue;
                    std::vector<std::vector<std::size_t>> trial_necks;
                    JudgeCache trial_cache;
                    bool screened = false;
                    PowerPlan judged = settle(trial, trial_necks, base_seated, false, &screened, &plan, &necks, &cache, &trial_cache);
                    if (screened) continue;
                    if (!relief_spared(judged, tight) || seated(judged) < base_seated || lacking(judged) >= lacking(into == unowned ? plan : best)) continue;
                    into = other;
                    best = std::move(judged);
                    best_owner = std::move(trial);
                    best_necks = std::move(trial_necks);
                    best_cache = std::move(trial_cache);
                    if (best.rails[tight_idx].needed == 0) break;
                }
            }
            if (!tried_local && into == unowned) {
                try_local_relief();
            }
            if (into == unowned) break;
            pushes.emplace_back(rails_[tight_idx].net, rails_[static_cast<std::size_t>(into)].net);
            owner = std::move(best_owner);
            plan = std::move(best);
            necks = std::move(best_necks);
            cache = std::move(best_cache);
            continue;
        }
        std::vector<std::size_t> stranded_rails;
        for (std::size_t index = 0; index < plan.rails.size(); ++index)
            if (!plan.rails[index].stranded.empty()) stranded_rails.push_back(index);
        if (stranded_rails.empty()) break;
        std::stable_sort(stranded_rails.begin(), stranded_rails.end(), [&](std::size_t a, std::size_t b) {
            return plan.rails[a].stranded.size() > plan.rails[b].stranded.size();
        });
        bool pushed = false;
        for (const std::size_t candidate : stranded_rails) {
            if (spent()) break;
            const int target = static_cast<int>(candidate);
            std::vector<int> beside;
            for (std::size_t at = 0; at < cells_; ++at) {
                if (owner[at] != unowned || !bare(rails_[candidate], at)) continue;
                bool mine = false, third = false;
                int neighbor = unowned;
                around(at, [&](std::size_t near) {
                    if (owner[near] == target) mine = true;
                    else if (owner[near] != unowned) {
                        if (neighbor == unowned || neighbor == owner[near]) neighbor = owner[near];
                        else third = true;
                    }
                });
                if (mine && neighbor != unowned && !third && std::find(beside.begin(), beside.end(), neighbor) == beside.end()) beside.push_back(neighbor);
            }
            std::sort(beside.begin(), beside.end());
            int into = unowned;
            PowerPlan best;
            std::vector<int> best_owner;
            std::vector<std::vector<std::size_t>> best_necks;
            JudgeCache best_cache;
            for (const int other : beside) {
                if (spent()) break;
                std::vector<std::size_t> gained;
                for (std::size_t at = 0; at < cells_; ++at) {
                    if (owner[at] != unowned || !bare(rails_[candidate], at)) continue;
                    bool mine = false, theirs = false, third = false;
                    around(at, [&](std::size_t near) {
                        mine = mine || owner[near] == target;
                        theirs = theirs || owner[near] == other;
                        third = third || (owner[near] != unowned && owner[near] != target && owner[near] != other);
                    });
                    if (mine && theirs && !third) gained.push_back(at);
                }
                if (gained.empty()) continue;
                std::vector<int> trial = owner;
                for (const std::size_t at : gained) trial[at] = target;
                for (const std::size_t at : gained)
                    around(at, [&](std::size_t near) {
                        if (trial[near] == other) trial[near] = unowned;
                    });
                std::vector<std::vector<std::size_t>> trial_necks;
                JudgeCache trial_cache;
                bool screened = false;
                PowerPlan judged = settle(trial, trial_necks, seated(into == unowned ? plan : best), true, &screened, &plan, &necks, &cache, &trial_cache);
                if (screened) continue;
                if (lacking(judged) != 0 || seated(judged) <= seated(into == unowned ? plan : best)) continue;
                into = other;
                best = std::move(judged);
                best_owner = std::move(trial);
                best_necks = std::move(trial_necks);
                best_cache = std::move(trial_cache);
            }
            if (into == unowned) continue;
            pushes.emplace_back(rails_[candidate].net, rails_[static_cast<std::size_t>(into)].net);
            owner = std::move(best_owner);
            plan = std::move(best);
            necks = std::move(best_necks);
            cache = std::move(best_cache);
            pushed = true;
            break;
        }
        if (!pushed) break;
    }
    plan.pushes = std::move(pushes);
    return plan;
}

}

using namespace power_detail;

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
            if (lands(world, site.surface_pads, rules, load.net, {key.first, key.second}, false)) spots.emplace_back(Point{key.first, key.second}, distance);
        site.landings.push_back(std::move(spots));
    }
    if (rules.clearance >= 0) {
        for (const std::size_t layer : layers)
            if (layer < board.rules.layers.size() && site.surveys.count(layer) == 0)
                site.surveys.emplace(layer, std::make_shared<const LayerSurvey>(build_layer_survey(world, layer, cell, rules.clearance)));
    }
    return site;
}

PowerPlan plan_power(const World& world, std::size_t layer, const std::vector<int>& rails, Nm cell, const PowerVariant& variant, const PlanRules& rules,
                     const std::map<int, double>& shares) {
    if (cell <= 0) throw RouteError("route: a power plan needs a stated layer and a positive cell size");
    return plan_power(world, power_site(world, rails, cell, rules), layer, rails, cell, variant, rules, shares);
}

PowerPlan plan_power(const World& world, const PowerSite& site, std::size_t layer, const std::vector<int>& rails, Nm cell, const PowerVariant& variant, const PlanRules& rules,
                     const std::map<int, double>& shares) {
    if (layer >= world.board().rules.layers.size() || cell <= 0) throw RouteError("route: a power plan needs a stated layer and a positive cell size");
    if (!(variant.press > 1) || !(variant.pinch >= 1)) throw RouteError("route: a power seed must grow the sharing charge each round and make a tight cell no cheaper than a roomy one");
    std::vector<int> laid = rails;
    seed_shuffle(laid, variant.seed, constants::axis_lay.value, layer);
    PowerPlan plan = Planner(world, site, layer, laid, cell, variant, rules, shares).run();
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
