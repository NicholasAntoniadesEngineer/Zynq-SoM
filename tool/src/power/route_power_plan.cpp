#include "route_power_plan_internal.hpp"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <limits>
#include <map>
#include <sstream>
#include <vector>

namespace schgen::route {
namespace power_detail {
namespace {

double orphaned_sole_amps_of(const Rail& rail, Nm least_width, const std::function<Nm(int, double)>& needs_fn) {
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
        if ((is_sole_feed || is_sole_draw) && needs_fn(rail.net, std::abs(seat.amps)) > least_width)
            missed += std::abs(seat.amps);
    }
    return missed;
}

struct SavedRailState {
    std::size_t root = 0;
    std::vector<char> owned, claimed, centre;
    std::vector<std::uint8_t> flags;
    std::vector<std::size_t> parent, trail;
    std::vector<std::int64_t> girth;
    double heaviest = 0;
};

std::vector<SavedRailState> capture_rail_states(const std::vector<Rail>& rails) {
    std::vector<SavedRailState> saved(rails.size());
    for (std::size_t index = 0; index < rails.size(); ++index) {
        saved[index].root = rails[index].root;
        saved[index].owned = rails[index].owned;
        saved[index].claimed = rails[index].claimed;
        saved[index].centre = rails[index].centre;
        saved[index].flags = rails[index].flags;
        saved[index].parent = rails[index].parent;
        saved[index].trail = rails[index].trail;
        saved[index].girth = rails[index].girth;
        saved[index].heaviest = rails[index].heaviest;
    }
    return saved;
}

void restore_rail_states(std::vector<Rail>& rails, std::vector<SavedRailState>& saved) {
    for (std::size_t index = 0; index < rails.size(); ++index) {
        rails[index].root = saved[index].root;
        rails[index].owned = std::move(saved[index].owned);
        rails[index].claimed = std::move(saved[index].claimed);
        rails[index].centre = std::move(saved[index].centre);
        rails[index].flags = std::move(saved[index].flags);
        rails[index].parent = std::move(saved[index].parent);
        rails[index].trail = std::move(saved[index].trail);
        rails[index].girth = std::move(saved[index].girth);
        rails[index].heaviest = saved[index].heaviest;
    }
}

void settle_rails_in_order(std::vector<Rail>& rails, const std::vector<std::size_t>& order,
                           const std::function<bool(Rail&)>& root_again_fn,
                           const std::function<void(Rail&)>& reach_swell_fn) {
    for (const std::size_t index : order) {
        Rail& rail = rails[index];
        if (!root_again_fn(rail)) continue;
        reach_swell_fn(rail);
    }
}

std::size_t count_seated_seats(const std::vector<Rail>& rails) {
    std::size_t total = 0;
    for (const Rail& rail : rails)
        for (const Seat& seat : rail.seats)
            if (seat.seated) ++total;
    return total;
}

bool apart_within_reach(Nm x, Nm y, const Box& bound, Nm reach, Nm& out_dist) {
    const Nm dx = std::max<Nm>({0, bound.x0 - x, x - bound.x1});
    const Nm dy = std::max<Nm>({0, bound.y0 - y, y - bound.y1});
    if (dx > reach || dy > reach) return false;
    if (dx == 0) {
        out_dist = dy;
        return true;
    }
    if (dy == 0) {
        out_dist = dx;
        return true;
    }
    const __int128 bound_sq = static_cast<__int128>(reach + 1) * (reach + 1);
    if (static_cast<__int128>(dx) * dx + static_cast<__int128>(dy) * dy > bound_sq) return false;
    const double across = static_cast<double>(dx);
    const double down = static_cast<double>(dy);
    const Nm dist = static_cast<Nm>(std::llround(std::sqrt(across * across + down * down)));
    if (dist > reach) return false;
    out_dist = dist;
    return true;
}

std::vector<Spot> collect_load_landings(const World& world, const PowerSite& site, const PlanRules& rules,
                                        const PourLoad& load, Nm step, std::vector<Spot>& raw) {
    const auto snap = [&](Nm value) { return (value >= 0 ? value / step : (value - step + 1) / step) * step; };
    std::vector<Spot> spots;
    if (load.pads.size() == 1) {
        const Box bound = load.pads.front()->shape.bound();
        const Nm x_start = snap(bound.x0 - site.reach);
        const Nm x_end = bound.x1 + site.reach;
        const Nm y_start = snap(bound.y0 - site.reach);
        const Nm y_end = bound.y1 + site.reach;
        for (Nm x = x_start; x <= x_end; x += step)
            for (Nm y = y_start; y <= y_end; y += step) {
                Nm distance = 0;
                if (!apart_within_reach(x, y, bound, site.reach, distance)) continue;
                if (lands(world, site.surface_pads, rules, load.net, {x, y}, false)) spots.emplace_back(Point{x, y}, distance);
            }
        return spots;
    }
    raw.clear();
    for (const Item* pad : load.pads) {
        const Box bound = pad->shape.bound();
        const Nm y_start = snap(bound.y0 - site.reach);
        const Nm y_end = bound.y1 + site.reach;
        const Nm x_start = snap(bound.x0 - site.reach);
        const Nm x_end = bound.x1 + site.reach;
        for (Nm y = y_start; y <= y_end; y += step)
            for (Nm x = x_start; x <= x_end; x += step) {
                Nm distance = 0;
                if (apart_within_reach(x, y, bound, site.reach, distance)) raw.emplace_back(Point{x, y}, distance);
            }
    }
    std::sort(raw.begin(), raw.end(), [](const Spot& a, const Spot& b) {
        if (a.first.x != b.first.x) return a.first.x < b.first.x;
        if (a.first.y != b.first.y) return a.first.y < b.first.y;
        return a.second < b.second;
    });
    for (std::size_t i = 0; i < raw.size(); ++i) {
        if (i > 0 && raw[i].first == raw[i - 1].first) continue;
        if (lands(world, site.surface_pads, rules, load.net, raw[i].first, false)) spots.push_back(raw[i]);
    }
    return spots;
}

}

void recover_orphaned_rails(std::vector<Rail>& rails, std::vector<int>& claims, std::vector<int>& firm,
                            const std::vector<std::size_t>& order, Nm least_width,
                            const std::function<Nm(int, double)>& needs_fn,
                            const std::function<void(Rail&)>& lift_fn,
                            const std::function<bool(Rail&)>& root_again_fn,
                            const std::function<void(Rail&)>& reach_swell_fn) {
    double orphaned_before = 0.0;
    std::vector<char> had_orphan(rails.size(), 0);
    for (std::size_t index = 0; index < rails.size(); ++index) {
        const double missed = orphaned_sole_amps_of(rails[index], least_width, needs_fn);
        if (missed > 0.0) {
            orphaned_before += missed;
            had_orphan[index] = 1;
        }
    }
    if (orphaned_before <= 0.0) return;
    std::vector<SavedRailState> saved = capture_rail_states(rails);
    const std::vector<int> saved_claims = claims, saved_firm = firm;
    for (Rail& rail : rails) lift_fn(rail);
    std::vector<std::size_t> promoted_order = order;
    std::stable_sort(promoted_order.begin(), promoted_order.end(), [&](std::size_t a, std::size_t b) {
        if (had_orphan[a] != had_orphan[b]) return had_orphan[a] != 0;
        return rails[a].trunk > rails[b].trunk;
    });
    settle_rails_in_order(rails, promoted_order, root_again_fn, reach_swell_fn);
    double orphaned_after = 0.0;
    for (const Rail& rail : rails) orphaned_after += orphaned_sole_amps_of(rail, least_width, needs_fn);
    if (orphaned_after >= orphaned_before) {
        restore_rail_states(rails, saved);
        claims = saved_claims;
        firm = saved_firm;
    }
}

PowerPlan Planner::run() {
    survey();
    seat();
    open_up();
    const std::size_t seated_before = count_seated_seats(rails_);
    keep_widest();
    if (count_seated_seats(rails_) != seated_before) open_up();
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
    for (Rail& rail : rails_) {
        lift(rail);
        rail.settled = true;
    }
    std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        const Rail& one = rails_[a];
        const Rail& two = rails_[b];
        if ((one.trunk > least_) != (two.trunk > least_)) return one.trunk > least_;
        if (variant_.settle_laid) return false;
        return one.trunk > least_ && one.trunk != two.trunk ? one.trunk > two.trunk : one.sought > two.sought;
    });
    const auto root_again_fn = [&](Rail& rail) { return root_again(rail); };
    const auto reach_swell_fn = [&](Rail& rail) {
        reach(rail, std::numeric_limits<std::size_t>::max());
        swell(rail);
    };
    settle_rails_in_order(rails_, order, root_again_fn, reach_swell_fn);
    recover_orphaned_rails(
        rails_, claims_, firm_, order, rules_.least,
        [&](int net, double amps) { return needs_of(net, amps); },
        [&](Rail& rail) { lift(rail); },
        root_again_fn,
        reach_swell_fn);
    PowerPlan plan = spread();
    plan.disputed = std::move(disputed);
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
    std::vector<char> in_nets(board.nets.size(), 0);
    for (const int net : nets)
        if (net >= 0 && static_cast<std::size_t>(net) < in_nets.size()) in_nets[static_cast<std::size_t>(net)] = 1;
    std::vector<const Item*> joined;
    for (const Item& item : board.fixed) {
        if (item.kind == ItemKind::keepout) continue;
        if (item.drill > 0 || item.first != item.last) site.drilled.push_back(&item);
        if (item.net == no_net || static_cast<std::size_t>(item.net) >= in_nets.size() || !in_nets[static_cast<std::size_t>(item.net)]) continue;
        joined.push_back(&item);
        if (item.kind == ItemKind::pad && item.first == item.last) site.surface_pads[item.net].push_back(item.shape.bound());
    }
    for (PourLoad& load : pour_loads(board, joined))
        if (!load.pads.empty()) site.loads.push_back(std::move(load));
    const Nm step = static_cast<Nm>(constants::current_cell.value);
    std::vector<Spot> raw;
    for (const PourLoad& load : site.loads) site.landings.push_back(collect_load_landings(world, site, rules, load, step, raw));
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
