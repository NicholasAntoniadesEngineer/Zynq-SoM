#include "route_run_internal.hpp"

#include "schgen/route_checkpoint.hpp"
#include "schgen/route_global.hpp"

#include "schgen/route_ampacity.hpp"
#include "schgen/route_branch.hpp"
#include "schgen/route_check.hpp"

#include "schgen/route_pair.hpp"
#include "schgen/route_meander.hpp"
#include "schgen/route_power.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <deque>
#include <iomanip>
#include <sstream>
#include <map>
#include <random>
#include <set>
#include <numeric>
#include <functional>
#include <limits>
#include <chrono>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace schgen::route {
using namespace run_detail;
namespace {

bool net_has_fixed_pad(const Board& board, int net) {
    return std::any_of(board.fixed.begin(), board.fixed.end(), [net](const Item& item) { return item.kind == ItemKind::pad && item.net == net; });
}

bool overlaps_existing_hole(const World& world, const Item& drilled) {
    if (drilled.drill <= 0) return false;
    const Board& board = world.board();
    if (board.rules.layers.empty()) return false;
    const Point at = drilled.shape.core[0];
    const Nm hole_gap = board.rules.hole_spacing;
    const Item probe{ItemKind::via, no_net, 0, board.rules.layers.size() - 1, disc(at, drilled.drill / 2 + hole_gap), 0, {}};
    bool hit = false;
    world.each_meeting(probe, [&](std::size_t other_id) -> bool {
        const Item& other = world.item(other_id);
        if (other.drill <= 0) return true;
        const double min_dist = static_cast<double>(drilled.drill) / 2.0 + static_cast<double>(other.drill) / 2.0 + static_cast<double>(hole_gap);
        if (length_of(at, centre_of(other)) < min_dist) {
            hit = true;
            return false;
        }
        return true;
    });
    return hit;
}

bool first_lattice_site(Point at, Nm start, Nm reach, const std::function<bool(Point)>& try_place) {
    const Nm step = static_cast<Nm>(constants::lattice_pitch.value);
    if (step <= 0 || reach < start) return false;
    const Nm span = (reach + step - 1) / step;
    std::vector<std::pair<double, Point>> sites;
    for (Nm across = -span; across <= span; ++across)
        for (Nm down = -span; down <= span; ++down) {
            const Point spot{at.x + across * step, at.y + down * step};
            const double away = length_of(spot, at);
            if (away < static_cast<double>(start) || away > static_cast<double>(reach)) continue;
            sites.emplace_back(away, spot);
        }
    std::sort(sites.begin(), sites.end(), [](const std::pair<double, Point>& a, const std::pair<double, Point>& b) {
        if (a.first != b.first) return a.first < b.first;
        return a.second.x != b.second.x ? a.second.x < b.second.x : a.second.y < b.second.y;
    });
    for (const auto& site : sites)
        if (try_place(site.second)) return true;
    return false;
}

std::optional<std::pair<std::size_t, int>> nearest_plane_for(const World& world, std::size_t layer, Point at, const std::set<int>& wanted_nets) {
    const Board& board = world.board();
    std::optional<std::pair<std::size_t, int>> best;
    Nm least = 0;
    for (const bool down : {false, true}) {
        Nm away = 0;
        for (std::size_t steps = 1; down ? layer + steps < board.rules.layers.size() : steps <= layer; ++steps) {
            const std::size_t other = down ? layer + steps : layer - steps;
            const Nm gap = board.rules.layers[down ? other - 1 : other].below;
            away += gap > 0 ? gap : 1;
            const Layer& on = board.rules.layers[other];
            if (on.kind != LayerKind::plane) continue;
            const int pnet = on.net_at(at, world.plane(other));
            if (pnet == no_net) continue;
            if (!wanted_nets.empty() && wanted_nets.count(pnet) == 0) continue;
            if (!best || away < least || (away == least && other < best->first)) {
                best = {other, pnet};
                least = away;
            }
            break;
        }
    }
    return best;
}

std::pair<std::set<std::size_t>, int> reference_planes_to_stitch(const World& world, const std::set<std::size_t>& layers, Point at, const std::set<int>& wanted_nets) {
    const Board& board = world.board();
    for (std::size_t p = 0; p < board.rules.layers.size(); ++p) {
        const Layer& pl = board.rules.layers[p];
        if (pl.kind != LayerKind::plane) continue;
        const int pnet = pl.net_at(at, world.plane(p));
        if (pnet == no_net || (!wanted_nets.empty() && wanted_nets.count(pnet) == 0)) continue;
        const bool all_adj = std::all_of(layers.begin(), layers.end(), [&](std::size_t l) { return (l > p ? l - p : p - l) == 1; });
        if (all_adj) return {{p}, pnet};
    }
    std::set<std::size_t> ref_layers;
    std::set<int> ref_nets;
    for (const std::size_t layer : layers) {
        const auto near = nearest_plane_for(world, layer, at, wanted_nets);
        if (!near) return {{}, no_net};
        ref_layers.insert(near->first);
        ref_nets.insert(near->second);
        const std::size_t dist_layers = layer > near->first ? layer - near->first : near->first - layer;
        if (dist_layers > 1) {
            const bool look_down = near->first < layer;
            for (std::size_t steps = 1; look_down ? layer + steps < board.rules.layers.size() : steps <= layer; ++steps) {
                const std::size_t other = look_down ? layer + steps : layer - steps;
                const Layer& on = board.rules.layers[other];
                if (on.kind != LayerKind::plane) continue;
                const int pnet = on.net_at(at, world.plane(other));
                if (pnet == no_net || pnet != near->second) continue;
                ref_layers.insert(other);
                break;
            }
        }
    }
    if (ref_layers.size() < 2 || ref_nets.size() != 1 || ref_nets.count(no_net) != 0) return {{}, no_net};
    return {std::move(ref_layers), *ref_nets.begin()};
}

bool in_same_net_tht_thermal_moat(const World& world, const Item& cand) {
    const Nm moat = static_cast<Nm>(constants::tht_thermal_moat.value);
    const Item probe{ItemKind::via, cand.net, cand.first, cand.last, disc(cand.shape.core[0], cand.shape.radius + moat), 0, {}, 0};
    bool trapped = false;
    world.each_meeting(probe, [&](std::size_t oid) -> bool {
        const Item& o = world.item(oid);
        if (o.kind != ItemKind::pad || o.first == o.last || o.net != cand.net) return true;
        if (!touching(cand.shape, o.shape) && !apart(cand.shape, o.shape, moat)) {
            trapped = true;
            return false;
        }
        return true;
    });
    return trapped;
}

struct LiveMainIslands {
    std::vector<Islands> layers;
    std::vector<std::map<int, std::size_t>> largest;
    explicit LiveMainIslands(const World& world) {
        const Board& board = world.board();
        std::vector<const Item*> live_drilled;
        live_drilled.reserve(world.size());
        for (std::size_t id = 0; id < world.size(); ++id) {
            if (!world.present(id)) continue;
            const Item& item = world.item(id);
            if (item.kind != ItemKind::keepout && (item.drill > 0 || item.first != item.last)) live_drilled.push_back(&item);
        }
        layers.reserve(board.rules.layers.size());
        largest.resize(board.rules.layers.size());
        for (std::size_t idx = 0; idx < board.rules.layers.size(); ++idx) {
            layers.emplace_back(board, idx, live_drilled);
            const Islands& isl = layers.back();
            std::map<int, std::size_t> best_size;
            for (std::size_t id = 0; id < isl.count(); ++id) {
                const int net = isl.net(id);
                const std::size_t sz = isl.cells(id);
                if (best_size.count(net) == 0 || sz > best_size[net]) {
                    best_size[net] = sz;
                    largest[idx][net] = id;
                }
            }
        }
    }
    bool on_main_plane(std::size_t layer, const Item& drilled) const {
        if (layer >= layers.size() || drilled.net == no_net) return false;
        const auto found = largest[layer].find(drilled.net);
        if (found == largest[layer].end()) return false;
        const std::vector<std::size_t> hit = layers[layer].under(drilled);
        return std::find(hit.begin(), hit.end(), found->second) != hit.end();
    }
};

}

namespace run_detail {

void stitch_pair_returns(World& world, const std::vector<std::size_t>& first_items, const std::vector<std::size_t>& second_items,
                         const std::string& name, RunReport& report, Keeper* keeper, bool record_bare) {
    const Board& board = world.board();
    std::vector<std::size_t> ups, downs;
    std::set<std::size_t> seen_up, seen_down;
    for (const std::size_t id : first_items)
        if (world.present(id) && world.item(id).kind == ItemKind::via && seen_up.insert(id).second) ups.push_back(id);
    for (const std::size_t id : second_items)
        if (world.present(id) && world.item(id).kind == ItemKind::via && seen_down.insert(id).second) downs.push_back(id);
    const auto collect_layers = [&](std::size_t via_id, std::set<std::size_t>& layers) {
        const Item& v = world.item(via_id);
        world.each_meeting(v, [&](std::size_t other_id) {
            if (other_id == via_id) return;
            const Item& other = world.item(other_id);
            if (other.net != v.net || other.kind == ItemKind::keepout) return;
            for (std::size_t layer = std::max(v.first, other.first); layer <= std::min(v.last, other.last); ++layer)
                if (board.rules.layers[layer].kind == LayerKind::signal) layers.insert(layer);
        });
    };
    const auto lay_with = [&](const std::function<std::vector<std::size_t>()>& fn) -> std::vector<std::size_t> {
        return keeper ? keeper->lay(world, fn) : fn();
    };
    std::optional<LiveMainIslands> live_islands;
    const auto on_main_plane = [&](std::size_t rl, const Item& drilled) {
        if (keeper) return world.lands_on_main_plane(rl, drilled);
        if (!live_islands) live_islands.emplace(world);
        return live_islands->on_main_plane(rl, drilled);
    };
    for (const std::size_t up : ups) {
        const Item& up_via = world.item(up);
        const Point one = up_via.shape.core[0];
        std::size_t mate = downs.size();
        for (std::size_t index = 0; index < downs.size(); ++index)
            if (mate == downs.size() || length_of(world.item(downs[index]).shape.core[0], one) < length_of(world.item(downs[mate]).shape.core[0], one)) mate = index;
        if (mate == downs.size()) continue;
        const Point two = world.item(downs[mate]).shape.core[0];
        std::set<std::size_t> layers;
        collect_layers(up, layers);
        if (layers.size() < 2) collect_layers(downs[mate], layers);
        std::set<std::size_t> ref_layers;
        std::set<int> planes;
        for (const std::size_t layer : layers) {
            const std::optional<std::size_t> rl = world.ref_layer(layer);
            if (rl) ref_layers.insert(*rl);
            planes.insert(world.ref_net_at(layer, one));
        }
        if (layers.size() < 2 || ref_layers.size() < 2 || (planes.size() == 1 && *planes.begin() == no_net)) continue;
        const std::string where = name + " at " + std::to_string(layout::to_mm(one.x)) + ", " + std::to_string(layout::to_mm(one.y));
        if (planes.size() != 1 || planes.count(no_net) != 0) {
            if (record_bare) report.bare_changes.push_back(where + ": the layers it joins lie over planes of different nets, which no via can stitch");
            continue;
        }
        const int plane = *planes.begin();
        if (!net_has_fixed_pad(board, plane)) continue;
        const double span = length_of(one, two);
        if (span <= 0) continue;
        const std::size_t low_ref = *ref_layers.begin(), high_ref = *ref_layers.rbegin();
        const Nm existing_reach = static_cast<Nm>(constants::pair_return_existing.value);
        const Nm max_return = static_cast<Nm>(constants::return_reach.value);
        const Point mid{(one.x + two.x) / 2, (one.y + two.y) / 2};
        const Nm probe_r = max_return + static_cast<Nm>(std::ceil(span / 2.0));
        const Item existing_probe{ItemKind::via, plane, low_ref, high_ref, disc(mid, probe_r), 0, {}};
        bool already = false;
        bool has_existing = false;
        double nearest_existing = static_cast<double>(max_return) + 1.0;
        world.each_meeting(existing_probe, [&](std::size_t other_id) -> bool {
            const Item& other = world.item(other_id);
            if (other.net != plane) return true;
            if (other.kind != ItemKind::via && !(other.kind == ItemKind::pad && other.first != other.last)) return true;
            if (other.first <= low_ref && other.last >= high_ref) {
                const double dist = std::min(length_of(centre_of(other), one), length_of(centre_of(other), two));
                if (dist <= static_cast<double>(existing_reach)) {
                    already = true;
                    return false;
                }
                if (dist <= static_cast<double>(max_return)) {
                    has_existing = true;
                    if (dist < nearest_existing) nearest_existing = dist;
                }
            }
            return true;
        });
        if (already) continue;
        const double across_x = static_cast<double>(two.x - one.x) / span, across_y = static_cast<double>(two.y - one.y) / span;
        const Nm step = static_cast<Nm>(constants::lattice_pitch.value);
        const Item sample = via(board, plane, one);
        const Nm start_away = std::max(step, ((up_via.shape.radius + sample.shape.radius + board.rules.between(up_via, sample, board.nets) + step - 1) / step) * step);
        const Nm search_limit = has_existing ? std::min(max_return, static_cast<Nm>(std::floor(nearest_existing)) - step) : max_return;
        const auto fits = [&](const Item& drilled) {
            if (drilled.first > low_ref || drilled.last < high_ref || !within(drilled.shape, board.outline, board.rules.edge_clearance)) return false;
            if (in_same_net_tht_thermal_moat(world, drilled)) return false;
            for (const std::size_t rl : ref_layers)
                if (!board.rules.layers[rl].holds(plane, drilled.shape.core[0], drilled.shape.radius, world.plane(rl)) ||
                    !on_main_plane(rl, drilled))
                    return false;
            return !overlaps_existing_hole(world, drilled) && !world.conflict(drilled) && world.pierces_safely(drilled) &&
                   world.has_pad_mask_dam(drilled, static_cast<Nm>(constants::mask_dam_gap.value), static_cast<Nm>(constants::vip_edge_inset.value)) &&
                   via_vip_inset_ok(world, drilled);
        };
        std::size_t seated = 0;
        const std::array sym_turns{std::make_pair(1.0, 0.0), std::make_pair(constants::half_turn.value, constants::half_turn.value), std::make_pair(constants::half_turn.value, -constants::half_turn.value), std::make_pair(0.0, 1.0)};
        for (const auto& [turn_x, turn_y] : sym_turns) {
            const double way_x = across_x * turn_x - across_y * turn_y, way_y = across_x * turn_y + across_y * turn_x;
            for (Nm away = start_away; away <= search_limit && seated == 0; away += step) {
                const Point left{one.x - static_cast<Nm>(std::llround(way_x * static_cast<double>(away))), one.y - static_cast<Nm>(std::llround(way_y * static_cast<double>(away)))};
                const Point right{two.x + static_cast<Nm>(std::llround(way_x * static_cast<double>(away))), two.y + static_cast<Nm>(std::llround(way_y * static_cast<double>(away)))};
                const Item first = via(board, plane, left), second = via(board, plane, right);
                if (!fits(first) || !fits(second)) continue;
                const std::vector<std::size_t> stitched = lay_with([&]() -> std::vector<std::size_t> {
                    if (!fits(first) || !fits(second) || !world.pours_admit(first)) return {};
                    const std::size_t mark = world.mark();
                    const std::size_t one_via = world.add(first);
                    if (overlaps_existing_hole(world, second) || world.conflict(second) || !world.pours_admit(second)) {
                        world.rollback(mark);
                        return {};
                    }
                    const std::size_t two_via = world.add(second);
                    if (!laid_sound(world, mark, {one_via}) || !laid_sound(world, mark, {two_via})) return {};
                    return {one_via, two_via};
                });
                if (stitched.empty()) continue;
                seated = 2;
            }
            if (seated != 0) break;
        }
        if (seated == 0) {
            const std::array fan_turns{std::make_pair(1.0, 0.0), std::make_pair(constants::half_turn.value, constants::half_turn.value), std::make_pair(constants::half_turn.value, -constants::half_turn.value), std::make_pair(0.0, 1.0), std::make_pair(0.0, -1.0)};
            const auto place_side = [&](Point base, double dir_sign) {
                for (Nm away = start_away; away <= search_limit; away += step)
                    for (const auto& [turn_x, turn_y] : fan_turns) {
                        const double way_x = across_x * turn_x - across_y * turn_y, way_y = across_x * turn_y + across_y * turn_x;
                        const Point at{base.x + static_cast<Nm>(std::llround(dir_sign * way_x * static_cast<double>(away))),
                                       base.y + static_cast<Nm>(std::llround(dir_sign * way_y * static_cast<double>(away)))};
                        const Item drilled = via(board, plane, at);
                        if (!fits(drilled)) continue;
                        const std::vector<std::size_t> placed = lay_with([&]() -> std::vector<std::size_t> {
                            if (!fits(drilled) || !world.pours_admit(drilled)) return {};
                            const std::size_t mark = world.mark();
                            const std::size_t hole = world.add(drilled);
                            if (!laid_sound(world, mark, {hole})) return {};
                            return {hole};
                        });
                        if (!placed.empty()) return true;
                    }
                return first_lattice_site(base, start_away, std::min(search_limit, static_cast<Nm>(constants::signal_return_reach.value)), [&](Point at) {
                    const Item drilled = via(board, plane, at);
                    if (!fits(drilled)) return false;
                    const std::vector<std::size_t> placed = lay_with([&]() -> std::vector<std::size_t> {
                        if (!fits(drilled) || !world.pours_admit(drilled)) return {};
                        const std::size_t mark = world.mark();
                        const std::size_t hole = world.add(drilled);
                        if (!laid_sound(world, mark, {hole})) return {};
                        return {hole};
                    });
                    return !placed.empty();
                });
            };
            if (place_side(one, -1.0)) ++seated;
            if (place_side(two, 1.0)) ++seated;
        }
        if (seated == 0) {
            if (record_bare && !has_existing) report.bare_changes.push_back(where + ": no room for a return via on each side within " + std::to_string(layout::to_mm(max_return)) + " mm");
        } else {
            ++report.returns;
        }
    }
}

void stitch_returns(World& world, const PairResult& laid, const std::string& name, RunReport& report, Keeper& keeper) {
    stitch_pair_returns(world, laid.first_items, laid.second_items, name, report, &keeper, false);
}

void stitch_bound_returns(World& world, const std::vector<State>& states, RunReport& report) {
    const Board& board = world.board();
    std::optional<LiveMainIslands> live_islands;
    const auto on_main_plane = [&](std::size_t rl, const Item& cand) {
        if (!live_islands) live_islands.emplace(world);
        return live_islands->on_main_plane(rl, cand);
    };
    std::set<int> high_speed_nets;
    for (std::size_t n = 0; n < board.nets.size(); ++n)
        if (board.nets[n].bound) high_speed_nets.insert(static_cast<int>(n));
    for (const auto& [first, second] : board.pairs) {
        high_speed_nets.insert(first);
        high_speed_nets.insert(second);
    }
    for (const BusMatchGroup& group : board.bus_matches)
        for (const std::vector<int>& member : group.members)
            for (const int n : member) high_speed_nets.insert(n);
    const Nm step = static_cast<Nm>(constants::lattice_pitch.value);
    const Nm existing_reach = static_cast<Nm>(constants::bound_return_existing.value);
    const Nm max_reach = static_cast<Nm>(constants::return_reach.value);
    const double h = constants::half_turn.value;
    const std::array dirs{std::make_pair(1.0, 0.0), std::make_pair(-1.0, 0.0), std::make_pair(0.0, 1.0), std::make_pair(0.0, -1.0),
                          std::make_pair(h, h), std::make_pair(h, -h), std::make_pair(-h, h), std::make_pair(-h, -h)};
    for (const State& state : states) {
        if (state.job.plane) continue;
        const int net = state.job.net;
        if (high_speed_nets.count(net) == 0) continue;
        std::vector<std::size_t> ids;
        std::set<std::size_t> seen_ids;
        const auto add_via_id = [&](std::size_t id) {
            if (world.present(id) && world.item(id).kind == ItemKind::via && seen_ids.insert(id).second) ids.push_back(id);
        };
        for (const std::size_t id : state.items) add_via_id(id);
        for (const std::vector<std::size_t>& stub : state.stubs)
            for (const std::size_t id : stub) add_via_id(id);
        for (const State::Laid& laid : state.paths)
            for (const std::size_t id : laid.items) add_via_id(id);
        for (const std::vector<std::size_t>& leg : state.sensed)
            for (const std::size_t id : leg) add_via_id(id);
        for (const std::size_t id : ids) {
            const Item v = world.item(id);
            const Point at = v.shape.core[0];
            std::set<std::size_t> layers;
            world.each_meeting(v, [&](std::size_t other_id) {
                if (other_id == id) return;
                const Item& other = world.item(other_id);
                if (other.net != net || other.kind == ItemKind::keepout) return;
                for (std::size_t layer = std::max(v.first, other.first); layer <= std::min(v.last, other.last); ++layer)
                    if (board.rules.layers[layer].kind == LayerKind::signal) layers.insert(layer);
            });
            if (layers.size() < 2) continue;
            std::set<std::size_t> ref_layers;
            std::set<int> ref_nets;
            for (const std::size_t layer : layers) {
                const std::optional<std::size_t> ref = world.ref_layer(layer);
                if (!ref) {
                    ref_nets.insert(no_net);
                    continue;
                }
                ref_layers.insert(*ref);
                ref_nets.insert(world.ref_net_at(layer, at));
            }
            if ((ref_layers.size() < 2 || ref_nets.size() != 1 || ref_nets.count(no_net) != 0) && !board.references.empty()) {
                auto [fb_layers, fb_net] = reference_planes_to_stitch(world, layers, at, board.references);
                if (fb_net != no_net && fb_layers.size() >= 2) {
                    ref_layers = std::move(fb_layers);
                    ref_nets = {fb_net};
                }
            }
            if (ref_layers.size() < 2 || (ref_nets.size() == 1 && *ref_nets.begin() == no_net)) continue;
            const std::string where = board.nets[static_cast<std::size_t>(net)].name + " at " + std::to_string(layout::to_mm(at.x)) + ", " + std::to_string(layout::to_mm(at.y));
            if (ref_nets.size() != 1 || ref_nets.count(no_net) != 0) {
                report.bare_changes.push_back(where + ": the layers it joins lie over planes of different nets, which no via can stitch");
                continue;
            }
            const int ref_net = *ref_nets.begin();
            if (!net_has_fixed_pad(board, ref_net)) continue;
            const std::size_t low_ref = *ref_layers.begin(), high_ref = *ref_layers.rbegin();
            const Item probe{ItemKind::via, ref_net, low_ref, high_ref, disc(at, max_reach), 0, {}};
            bool already = false;
            bool has_existing = false;
            double nearest_existing = static_cast<double>(max_reach) + 1.0;
            world.each_meeting(probe, [&](std::size_t other_id) -> bool {
                const Item& other = world.item(other_id);
                if (other.net != ref_net) return true;
                if (other.kind != ItemKind::via && !(other.kind == ItemKind::pad && other.first != other.last)) return true;
                if (other.first <= low_ref && other.last >= high_ref) {
                    const double dist = length_of(centre_of(other), at);
                    if (dist <= static_cast<double>(existing_reach)) {
                        already = true;
                        return false;
                    }
                    if (dist <= static_cast<double>(max_reach)) {
                        has_existing = true;
                        if (dist < nearest_existing) nearest_existing = dist;
                    }
                }
                return true;
            });
            if (already) continue;
            const Item sample = via(board, ref_net, at);
            const Nm start = ((v.shape.radius + sample.shape.radius + board.rules.between(v, sample, board.nets) + step - 1) / step) * step;
            const Nm search_limit = has_existing ? std::min(max_reach, static_cast<Nm>(std::floor(nearest_existing)) - step) : max_reach;
            const auto try_spot = [&](Point spot) {
                const Item cand = via(board, ref_net, spot);
                if (cand.first > low_ref || cand.last < high_ref || !within(cand.shape, board.outline, board.rules.edge_clearance)) return false;
                if (in_same_net_tht_thermal_moat(world, cand)) return false;
                for (const std::size_t rl : ref_layers)
                    if (!board.rules.layers[rl].holds(ref_net, spot, cand.shape.radius, world.plane(rl)) ||
                        !on_main_plane(rl, cand)) return false;
                if (overlaps_existing_hole(world, cand) || world.conflict(cand) || !world.pierces_safely(cand) || !world.pours_admit(cand) ||
                    !world.has_pad_mask_dam(cand, static_cast<Nm>(constants::mask_dam_gap.value), static_cast<Nm>(constants::vip_edge_inset.value)) ||
                    !via_vip_inset_ok(world, cand))
                    return false;
                const std::size_t mark = world.mark();
                const std::size_t hole = world.add(cand);
                return laid_sound(world, mark, {hole});
            };
            bool placed = false;
            for (Nm away = std::max(step, start); away <= search_limit && !placed; away += step) {
                for (const auto& [dx, dy] : dirs) {
                    const Point spot{at.x + static_cast<Nm>(std::llround(dx * static_cast<double>(away))),
                                     at.y + static_cast<Nm>(std::llround(dy * static_cast<double>(away)))};
                    if (!try_spot(spot)) continue;
                    placed = true;
                    break;
                }
            }
            if (!placed) placed = first_lattice_site(at, std::max(step, start), std::min(search_limit, static_cast<Nm>(constants::signal_return_reach.value)), try_spot);
            if (placed) ++report.bound_returns;
            if (!placed && !has_existing)
                report.bare_changes.push_back(where + ": no room for a return via within " + std::to_string(layout::to_mm(max_reach)) + " mm");
        }
    }
}

void stitch_signal_returns(World& world, const std::vector<State>& states, RunReport& report) {
    const Board& board = world.board();
    std::optional<LiveMainIslands> live_islands;
    const auto on_main_plane = [&](std::size_t rl, const Item& cand) {
        if (!live_islands) live_islands.emplace(world);
        return live_islands->on_main_plane(rl, cand);
    };
    std::set<int> padded_nets;
    for (const Item& item : board.fixed)
        if (item.kind == ItemKind::pad && item.net != no_net) padded_nets.insert(item.net);
    std::set<int> padded_references;
    for (const int ref : board.references)
        if (padded_nets.count(ref) != 0) padded_references.insert(ref);
    std::set<int> high_speed_nets;
    for (std::size_t n = 0; n < board.nets.size(); ++n)
        if (board.nets[n].bound) high_speed_nets.insert(static_cast<int>(n));
    for (const auto& [first, second] : board.pairs) {
        high_speed_nets.insert(first);
        high_speed_nets.insert(second);
    }
    for (const BusMatchGroup& group : board.bus_matches)
        for (const std::vector<int>& member : group.members)
            for (const int n : member) high_speed_nets.insert(n);
    const Nm step = static_cast<Nm>(constants::lattice_pitch.value);
    const Nm existing_reach = static_cast<Nm>(constants::signal_return_existing.value);
    const Nm max_reach = static_cast<Nm>(constants::signal_return_reach.value);
    const double h = constants::half_turn.value;
    const std::array dirs{std::make_pair(1.0, 0.0), std::make_pair(-1.0, 0.0), std::make_pair(0.0, 1.0), std::make_pair(0.0, -1.0),
                          std::make_pair(h, h), std::make_pair(h, -h), std::make_pair(-h, h), std::make_pair(-h, -h)};
    for (const State& state : states) {
        if (state.job.plane) continue;
        const int net = state.job.net;
        if (board.references.count(net) != 0) continue;
        std::vector<std::size_t> ids;
        std::set<std::size_t> seen_ids;
        const auto add_via_id = [&](std::size_t id) {
            if (world.present(id) && world.item(id).kind == ItemKind::via && seen_ids.insert(id).second) ids.push_back(id);
        };
        for (const std::size_t id : state.items) add_via_id(id);
        for (const std::vector<std::size_t>& stub : state.stubs)
            for (const std::size_t id : stub) add_via_id(id);
        for (const State::Laid& laid : state.paths)
            for (const std::size_t id : laid.items) add_via_id(id);
        for (const std::vector<std::size_t>& leg : state.sensed)
            for (const std::size_t id : leg) add_via_id(id);
        for (const std::size_t id : ids) {
            const Item v = world.item(id);
            const Point at = v.shape.core[0];
            std::set<std::size_t> layers;
            world.each_meeting(v, [&](std::size_t other_id) {
                if (other_id == id) return;
                const Item& other = world.item(other_id);
                if (other.net != net || other.kind == ItemKind::keepout) return;
                for (std::size_t layer = std::max(v.first, other.first); layer <= std::min(v.last, other.last); ++layer)
                    if (board.rules.layers[layer].kind == LayerKind::signal) layers.insert(layer);
            });
            if (layers.size() < 2) continue;
            std::set<std::size_t> ref_layers;
            int ref_net = no_net;
            if (!board.references.empty()) {
                if (!padded_references.empty()) {
                    auto [resolved_layers, resolved_net] = reference_planes_to_stitch(world, layers, at, padded_references);
                    if (resolved_net != no_net && resolved_layers.size() >= 2 && padded_nets.count(resolved_net) != 0) {
                        ref_layers = std::move(resolved_layers);
                        ref_net = resolved_net;
                    }
                }
            } else {
                std::set<int> direct_nets;
                std::set<std::size_t> direct_layers;
                for (const std::size_t layer : layers) {
                    const std::optional<std::size_t> ref = world.ref_layer(layer);
                    if (!ref) {
                        direct_nets.insert(no_net);
                        continue;
                    }
                    direct_layers.insert(*ref);
                    direct_nets.insert(world.ref_net_at(layer, at));
                }
                if (direct_layers.size() >= 2 && direct_nets.size() == 1 && direct_nets.count(no_net) == 0 &&
                    padded_nets.count(*direct_nets.begin()) != 0) {
                    ref_layers = std::move(direct_layers);
                    ref_net = *direct_nets.begin();
                } else {
                    for (const int cand_net : direct_nets) {
                        if (cand_net == no_net || padded_nets.count(cand_net) == 0) continue;
                        std::set<std::size_t> cand_layers;
                        bool all_resolved = true;
                        for (const std::size_t layer : layers) {
                            const auto resolved = nearest_plane_for(world, layer, at, {cand_net});
                            if (!resolved) {
                                all_resolved = false;
                                break;
                            }
                            cand_layers.insert(resolved->first);
                        }
                        if (all_resolved && cand_layers.size() >= 2) {
                            ref_layers = std::move(cand_layers);
                            ref_net = cand_net;
                            break;
                        }
                    }
                }
            }
            if (ref_net == no_net || ref_layers.size() < 2) continue;
            if (padded_nets.count(ref_net) == 0) continue;
            const std::size_t low_ref = *ref_layers.begin(), high_ref = *ref_layers.rbegin();
            const Item probe{ItemKind::via, ref_net, low_ref, high_ref, disc(at, existing_reach), 0, {}};
            bool already = false;
            world.each_meeting(probe, [&](std::size_t other_id) -> bool {
                const Item& other = world.item(other_id);
                if (other.net != ref_net) return true;
                if (other.kind != ItemKind::via && !(other.kind == ItemKind::pad && other.first != other.last)) return true;
                if (other.first <= low_ref && other.last >= high_ref && length_of(centre_of(other), at) <= static_cast<double>(existing_reach)) {
                    already = true;
                    return false;
                }
                return true;
            });
            if (already) continue;
            const Item sample = via(board, ref_net, at);
            const Nm start = ((v.shape.radius + sample.shape.radius + board.rules.between(v, sample, board.nets) + step - 1) / step) * step;
            const auto try_spot = [&](Point spot) {
                const Item cand = via(board, ref_net, spot);
                if (cand.first > low_ref || cand.last < high_ref || !within(cand.shape, board.outline, board.rules.edge_clearance)) return false;
                if (in_same_net_tht_thermal_moat(world, cand)) return false;
                for (const std::size_t rl : ref_layers)
                    if (!board.rules.layers[rl].holds(ref_net, spot, cand.shape.radius, world.plane(rl)) ||
                        !on_main_plane(rl, cand)) return false;
                if (overlaps_existing_hole(world, cand) || world.conflict(cand) || !world.pierces_safely(cand) || !world.pours_admit(cand) ||
                    !world.has_pad_mask_dam(cand, static_cast<Nm>(constants::mask_dam_gap.value), static_cast<Nm>(constants::vip_edge_inset.value)) ||
                    !via_vip_inset_ok(world, cand))
                    return false;
                const std::size_t mark = world.mark();
                const std::size_t hole = world.add(cand);
                return laid_sound(world, mark, {hole});
            };
            bool placed = false;
            for (Nm away = std::max(step, start); away <= max_reach && !placed; away += step) {
                for (const auto& [dx, dy] : dirs) {
                    const Point spot{at.x + static_cast<Nm>(std::llround(dx * static_cast<double>(away))),
                                     at.y + static_cast<Nm>(std::llround(dy * static_cast<double>(away)))};
                    if (!try_spot(spot)) continue;
                    placed = true;
                    break;
                }
            }
            if (!placed) placed = first_lattice_site(at, std::max(step, start), max_reach, try_spot);
            if (!placed && high_speed_nets.count(net) != 0 && step >= 2) {
                const Nm half_step = step / 2;
                const Nm span = (max_reach + half_step - 1) / half_step;
                std::vector<std::pair<double, Point>> fine_sites;
                for (Nm across = -span; across <= span; ++across)
                    for (Nm down = -span; down <= span; ++down) {
                        if ((across % 2 == 0) && (down % 2 == 0)) continue;
                        const Point spot{at.x + across * half_step, at.y + down * half_step};
                        const double away = length_of(spot, at);
                        if (away < static_cast<double>(std::max(half_step, start)) || away > static_cast<double>(max_reach)) continue;
                        fine_sites.emplace_back(away, spot);
                    }
                std::sort(fine_sites.begin(), fine_sites.end(), [](const std::pair<double, Point>& a, const std::pair<double, Point>& b) {
                    if (a.first != b.first) return a.first < b.first;
                    return a.second.x != b.second.x ? a.second.x < b.second.x : a.second.y < b.second.y;
                });
                for (const auto& site : fine_sites)
                    if (try_spot(site.second)) {
                        placed = true;
                        break;
                    }
            }
            if (placed) ++report.signal_returns;
        }
    }
}

}

}
