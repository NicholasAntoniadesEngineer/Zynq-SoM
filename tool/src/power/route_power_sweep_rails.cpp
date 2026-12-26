#include "route_power_sweep_internal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace schgen::route {
namespace {

constexpr NamedConstant extreme_pour_outer_ratio{"extreme_pour_outer_ratio", 3, "ratio", "policy",
    "minimum ratio of inner-layer pour width to outer-copper track width before a single-feed trunk rail with few sinks is left on outer tracks"};
constexpr NamedConstant extreme_pour_width_floor{"extreme_pour_width_floor", 15000000, "nm", "policy",
    "minimum required inner-layer pour width before a single-feed trunk rail with few sinks is left on outer tracks"};
constexpr NamedConstant extreme_pour_max_sinks{"extreme_pour_max_sinks", 2, "pins", "policy",
    "maximum drawing-pin count for a single-feed trunk rail with an extreme inner-layer pour width to be left on outer tracks"};
constexpr NamedConstant extreme_pour_max_pads{"extreme_pour_max_pads", 4, "pads", "policy",
    "maximum total pad count for a single-feed trunk rail with an extreme inner-layer pour width to be left on outer tracks"};
constexpr NamedConstant extreme_pour_max_vias{"extreme_pour_max_vias", 4, "vias", "policy",
    "maximum via count for a single-feed trunk rail with an extreme inner-layer pour width to be left on outer tracks"};
constexpr NamedConstant orphan_move_max_track{"orphan_move_max_track", 800000, "nm", "policy",
    "maximum outer-copper track width for an orphaned zero-corridor rail to move itself to outer tracks before evicting healthy plane rails"};
constexpr NamedConstant orphan_move_max_pins{"orphan_move_max_pins", 20, "pins", "policy",
    "maximum pin count for an orphaned zero-corridor rail to move itself to outer tracks before evicting healthy plane rails"};
constexpr NamedConstant dead_puddle_max_joined{"dead_puddle_max_joined", 4, "pins", "policy",
    "maximum plane-joined pin count for a low-coverage plane puddle to be tested for zero over-plane via drops and auto-evicted to outer tracks"};
constexpr NamedConstant dead_puddle_pin_ratio{"dead_puddle_pin_ratio", 4, "ratio", "policy",
    "minimum ratio of total rail pins to plane-joined pins identifying a tiny low-coverage plane puddle candidate for dead-puddle eviction"};
[[maybe_unused]] constexpr std::array route_power_sweep_local_registry{
    extreme_pour_outer_ratio, extreme_pour_width_floor, extreme_pour_max_sinks,
    extreme_pour_max_pads, extreme_pour_max_vias, orphan_move_max_track, orphan_move_max_pins,
    dead_puddle_max_joined, dead_puddle_pin_ratio};

}

namespace power_sweep_detail {
namespace {

double donor_near_pinch(const PowerPlan& tight_plan, const RailReport& tight_rail, int donor_net, const Box& donor_box) {
    double near_pinch = std::numeric_limits<double>::infinity();
    bool has_region_pts = false;
    for (const Region& region : tight_plan.regions) {
        if (region.net != donor_net) continue;
        for (const Point& pt : region.outline) {
            has_region_pts = true;
            near_pinch = std::min(near_pinch, length_of(pt, tight_rail.weakest));
        }
    }
    if (has_region_pts) return near_pinch;
    const double dx = static_cast<double>(std::max<Nm>({0, donor_box.x0 - tight_rail.weakest.x, tight_rail.weakest.x - donor_box.x1}));
    const double dy = static_cast<double>(std::max<Nm>({0, donor_box.y0 - tight_rail.weakest.y, tight_rail.weakest.y - donor_box.y1}));
    return std::sqrt(dx * dx + dy * dy);
}

struct DonorRank {
    bool low_fanout = false;
    bool below_floor = false;
    bool fewer = false;
    bool touches_pinch = false;
    bool sufficient = false;
    double amps = std::numeric_limits<double>::infinity();
    Nm track_w = 0;
    Nm savings = 0;
    double near_pinch = 0.0;
    std::size_t pins = 0;
};

bool is_better_donor(const DonorRank& cand, const DonorRank& best) {
    if (cand.low_fanout != best.low_fanout) return cand.low_fanout;
    if (cand.below_floor != best.below_floor) return cand.below_floor;
    if (cand.touches_pinch != best.touches_pinch) return cand.touches_pinch;
    if (cand.below_floor && cand.amps != best.amps) return cand.amps < best.amps;
    if (cand.fewer != best.fewer) return cand.fewer;
    if (cand.sufficient != best.sufficient) return cand.sufficient;
    if (cand.sufficient) {
        const double cand_cost = static_cast<double>(cand.track_w) * static_cast<double>(std::max<std::size_t>(1, cand.pins));
        const double best_cost = static_cast<double>(best.track_w) * static_cast<double>(std::max<std::size_t>(1, best.pins));
        if (cand_cost != best_cost) return cand_cost < best_cost;
        if (cand.track_w != best.track_w) return cand.track_w < best.track_w;
        if (cand.near_pinch != best.near_pinch) return cand.near_pinch < best.near_pinch;
        return cand.pins < best.pins;
    }
    if (cand.savings != best.savings) return cand.savings > best.savings;
    if (cand.near_pinch != best.near_pinch) return cand.near_pinch < best.near_pinch;
    return cand.pins < best.pins;
}

std::optional<std::pair<int, MovedRail>> donor_for_tight_rail(const Board& board, const std::map<int, TrackedRail>& heaviest,
                                                              const std::set<int>& poured, std::size_t sweep,
                                                              const PowerPlan& tight_plan, const RailReport& tight_rail,
                                                              double max_donor_amps) {
    std::optional<std::pair<int, MovedRail>> picked;
    const std::optional<Box> tight_box = pin_bounding_box(board, tight_rail.net);
    if (!tight_box) return picked;
    const std::size_t last = board.rules.layers.size() - 1;
    const bool inner = tight_plan.layer > 0 && tight_plan.layer < last;
    const Nm layer_copper = board.rules.layers[tight_plan.layer].copper;
    const Nm tight_gap = std::max<Nm>(0, tight_rail.needed - tight_rail.corridor);
    const std::size_t low_fanout_cap = static_cast<std::size_t>(constants::plane_min_pins.value);
    DonorRank best;
    for (const RailReport& donor : tight_plan.rails) {
        if (donor.net == tight_rail.net || poured.count(donor.net) != 0) continue;
        const auto found = heaviest.find(donor.net);
        if (found == heaviest.end() || found->second.amps >= max_donor_amps) continue;
        const Nm pour_w = donor.needed > 0 ? donor.needed : width_for(found->second.amps, layer_copper, inner);
        const Nm track_w = outer_track(board, donor.net, found->second.amps);
        if (track_w >= pour_w && found->second.amps >= constants::plane_min_amps.value) continue;
        const std::optional<Box> donor_box = pin_bounding_box(board, donor.net);
        if (!donor_box) continue;
        if (donor_box->x0 > tight_box->x1 || tight_box->x0 > donor_box->x1 || donor_box->y0 > tight_box->y1 || tight_box->y0 > donor_box->y1) continue;
        const double near_pinch = donor_near_pinch(tight_plan, tight_rail, donor.net, *donor_box);
        const DonorRank cand{
            donor.pins < low_fanout_cap,
            found->second.amps < constants::plane_min_amps.value,
            donor.pins < tight_rail.pins,
            near_pinch <= static_cast<double>(tight_rail.needed),
            pour_w >= tight_gap,
            found->second.amps,
            track_w,
            pour_w - track_w,
            near_pinch,
            donor.pins,
        };
        if (picked && !is_better_donor(cand, best)) continue;
        best = cand;
        TrackedRail sized = found->second;
        sized.pin += " (moved to free inner-plane space for " + board.nets[static_cast<std::size_t>(tight_rail.net)].name + ")";
        sized.pour = pour_w;
        sized.track = track_w;
        const Nm room = donor.needed > 0 ? donor.corridor : pour_w;
        picked = std::make_pair(donor.net, MovedRail{sized, tight_plan.layer, sweep, room});
    }
    return picked;
}

std::optional<std::pair<int, MovedRail>> orphaned_rail_self_move(const Board& board, const std::map<int, TrackedRail>& heaviest,
                                                                 const std::vector<PowerPlan>& plans, std::size_t sweep,
                                                                 const std::set<int>& poured) {
    const Nm max_track = static_cast<Nm>(orphan_move_max_track.value);
    const std::size_t max_pins = static_cast<std::size_t>(orphan_move_max_pins.value);
    std::optional<std::pair<int, MovedRail>> picked;
    for (const PowerPlan& plan : plans) {
        for (const RailReport& rail : plan.rails) {
            if (rail.needed <= 0 || rail.corridor != 0 || poured.count(rail.net) != 0 || rail.pins > max_pins) continue;
            const auto found = heaviest.find(rail.net);
            if (found == heaviest.end()) continue;
            const Nm track_w = outer_track(board, rail.net, found->second.amps);
            if (track_w > max_track) continue;
            if (picked && picked->second.rail.pour >= rail.needed) continue;
            TrackedRail sized = found->second;
            sized.pour = rail.needed;
            sized.track = track_w;
            picked = std::make_pair(rail.net, MovedRail{sized, plan.layer, sweep, rail.corridor});
        }
    }
    return picked;
}

bool is_tap_terminal_items(const Board& board, const std::vector<std::size_t>& items) {
    for (const std::size_t id : items) {
        const auto tap = board.taps.find(board.fixed[id].owner);
        if (tap == board.taps.end()) continue;
        if (std::any_of(items.begin(), items.end(), [&](std::size_t other) { return board.fixed[other].owner == tap->second; })) continue;
        return true;
    }
    return false;
}

bool terminal_over_own_plane(const World& world, int net, const std::vector<std::size_t>& items) {
    const Board& board = world.board();
    for (const std::size_t id : items) {
        const Box bound = board.fixed[id].shape.bound();
        const Point at{(bound.x0 + bound.x1) / 2, (bound.y0 + bound.y1) / 2};
        for (std::size_t layer = 0; layer < board.rules.layers.size(); ++layer) {
            const Layer& on = board.rules.layers[layer];
            if (on.kind == LayerKind::plane && on.carries(net) && on.net_at(at, world.plane(layer)) == net) return true;
        }
    }
    return false;
}

double terminal_amps_on_board(const Board& board, const std::vector<std::size_t>& items) {
    std::set<std::string> seen;
    double amps = 0.0;
    for (const std::size_t id : items) {
        const Item& item = board.fixed[id];
        if (item.kind != ItemKind::pad || board.taps.count(item.owner) != 0 || !seen.insert(item.owner).second) continue;
        const auto stated = board.pin_current.find(item.owner);
        if (stated != board.pin_current.end()) amps += std::abs(stated->second);
    }
    return amps;
}

bool drop_holds_pour(World& world, int net, const SearchSetup& search, const std::vector<std::size_t>& sources,
                     const Path& first_path, double amps) {
    if (amps <= 0.0) return true;
    const std::size_t mark = world.mark();
    SearchSetup second = search;
    for (const Item& item : first_path.items) {
        world.add(item);
        if (item.kind == ItemKind::via) second.spurned.push_back(item.shape.core[0]);
    }
    bool ok = world.pour_holds(net);
    if (!ok) {
        const SearchResult extra = find_plane_drop(world, second, net, sources);
        if (extra.path) {
            for (const Item& item : extra.path->items) world.add(item);
            ok = world.pour_holds(net);
        }
    }
    world.rollback(mark);
    return ok;
}

bool plane_net_reachable(World& world, const SearchSetup& probe_search, std::size_t full_budget,
                         const JoinJob& job, bool tiny_puddle) {
    if (!job.planted.empty()) return true;
    const Board& board = world.board();
    std::vector<const std::vector<std::size_t>*> over_plane, off_plane;
    for (const std::vector<std::size_t>& terminal : job.terminals) {
        if (is_tap_terminal_items(board, terminal)) continue;
        if (terminal_over_own_plane(world, job.net, terminal)) over_plane.push_back(&terminal);
        else off_plane.push_back(&terminal);
    }
    if (over_plane.empty() && off_plane.empty()) return true;
    const auto can_drop = [&](const std::vector<std::size_t>& term) {
        SearchResult dropped = find_plane_drop(world, probe_search, job.net, term);
        SearchSetup used = probe_search;
        if (!dropped.path && dropped.exhausted && full_budget > probe_search.budget) {
            used.budget = full_budget;
            dropped = find_plane_drop(world, used, job.net, term);
        }
        if (dropped.path) {
            return drop_holds_pour(world, job.net, used, term, *dropped.path, terminal_amps_on_board(board, term));
        }
        return dropped.exhausted;
    };
    for (const std::vector<std::size_t>* term : over_plane)
        if (can_drop(*term)) return true;
    if (tiny_puddle && !over_plane.empty()) return false;
    for (const std::vector<std::size_t>* term : off_plane)
        if (can_drop(*term)) return true;
    return false;
}

}

std::optional<Box> pin_bounding_box(const Board& board, int net) {
    std::optional<Box> box;
    for (const Item& item : board.fixed) {
        if (item.kind != ItemKind::pad || item.net != net || board.taps.count(item.owner) != 0) continue;
        const Box bound = item.shape.bound();
        box = box ? layout::united(*box, bound) : bound;
    }
    return box;
}

Nm outer_track(const Board& board, int net, double amps) {
    const std::size_t last = board.rules.layers.size() - 1;
    Nm track = std::numeric_limits<Nm>::max();
    for (const std::size_t layer : {std::size_t{0}, last}) track = std::min(track, width_for(amps, board.rules.layers[layer].copper, false));
    return std::max(track, board.rules.classes[board.nets[static_cast<std::size_t>(net)].net_class].track);
}

std::map<int, TrackedRail> heaviest_rail_currents(const Board& board, const std::string& rail_class) {
    std::map<int, std::map<std::string, double>> stated_pins;
    for (const Item& item : board.fixed) {
        if (item.kind != ItemKind::pad || item.net == no_net || board.rules.classes[board.nets[static_cast<std::size_t>(item.net)].net_class].name != rail_class || board.taps.count(item.owner) != 0) continue;
        const auto stated = board.pin_current.find(item.owner);
        if (stated != board.pin_current.end()) stated_pins[item.net][item.owner] = stated->second;
    }
    std::map<int, TrackedRail> heaviest;
    for (const auto& [net, pins] : stated_pins) {
        double fed = 0, drawn = 0;
        for (const auto& [pin, amps] : pins) (amps > 0 ? fed : drawn) += std::abs(amps);
        heaviest[net] = {fed >= drawn ? "the pins that feed it" : "the pins that draw from it", std::max(fed, drawn), 0, 0};
    }
    return heaviest;
}

std::optional<std::pair<int, MovedRail>> moved_to_tracks(const Board& board, const std::string& rail_class, const std::vector<PowerPlan>& plans, std::size_t sweep, const std::set<int>& poured) {
    const std::map<int, TrackedRail> heaviest = heaviest_rail_currents(board, rail_class);
    if (auto orphan = orphaned_rail_self_move(board, heaviest, plans, sweep, poured)) return orphan;
    const PowerPlan* tight_heavy_plan = nullptr;
    const RailReport* tight_heavy_rail = nullptr;
    double tight_heavy_amps = 0.0;
    for (const PowerPlan& plan : plans)
        for (const RailReport& rail : plan.rails) {
            if (rail.needed <= rail.corridor) continue;
            const auto found = heaviest.find(rail.net);
            if (found == heaviest.end() || found->second.amps < constants::plane_min_amps.value) continue;
            if (!tight_heavy_rail || rail.needed - rail.corridor > tight_heavy_rail->needed - tight_heavy_rail->corridor) {
                tight_heavy_plan = &plan;
                tight_heavy_rail = &rail;
                tight_heavy_amps = found->second.amps;
            }
        }
    if (tight_heavy_plan && tight_heavy_rail) {
        if (auto donor = donor_for_tight_rail(board, heaviest, poured, sweep, *tight_heavy_plan, *tight_heavy_rail, tight_heavy_amps)) return donor;
    }
    std::optional<std::pair<int, MovedRail>> moved;
    for (const PowerPlan& plan : plans)
        for (const RailReport& rail : plan.rails) {
            if (rail.needed <= rail.corridor || poured.count(rail.net) != 0) continue;
            const auto found = heaviest.find(rail.net);
            if (found == heaviest.end()) continue;
            TrackedRail sized = found->second;
            sized.pour = rail.needed;
            sized.track = outer_track(board, rail.net, sized.amps);
            if ((rail.corridor > 0 && sized.track >= sized.pour) || (moved && moved->second.rail.pour - moved->second.room >= rail.needed - rail.corridor)) continue;
            moved = std::make_pair(rail.net, MovedRail{sized, plan.layer, sweep, rail.corridor});
        }
    if (moved) return moved;
    const PowerPlan* tight_plan = nullptr;
    const RailReport* tight_rail = nullptr;
    for (const PowerPlan& plan : plans)
        for (const RailReport& rail : plan.rails) {
            if (rail.needed <= rail.corridor || poured.count(rail.net) == 0) continue;
            if (!tight_rail || rail.needed - rail.corridor > tight_rail->needed - tight_rail->corridor) {
                tight_plan = &plan;
                tight_rail = &rail;
            }
        }
    if (!tight_plan || !tight_rail) return moved;
    return donor_for_tight_rail(board, heaviest, poured, sweep, *tight_plan, *tight_rail, std::numeric_limits<double>::infinity());
}

std::optional<std::pair<int, MovedRail>> move_poured_rail_to_tracks(const Board& board, const std::string& rail_class,
                                                                    const std::vector<PowerPlan>& plans, std::size_t sweep,
                                                                    int culprit, const std::string& reason_suffix,
                                                                    bool allow_wider_track) {
    const std::map<int, TrackedRail> heaviest = heaviest_rail_currents(board, rail_class);
    const auto found = heaviest.find(culprit);
    if (!allow_wider_track && found == heaviest.end()) return std::nullopt;
    const std::size_t last = board.rules.layers.size() - 1;
    for (const PowerPlan& plan : plans) {
        for (const RailReport& rail : plan.rails) {
            if (rail.net != culprit) continue;
            const bool inner = plan.layer > 0 && plan.layer < last;
            TrackedRail sized = found != heaviest.end() ? found->second : TrackedRail{"the pins on it", 0.0, 0, 0};
            const Nm pour_w = rail.needed > 0
                ? rail.needed
                : (sized.amps > 0.0 ? width_for(sized.amps, board.rules.layers[plan.layer].copper, inner)
                                    : board.rules.classes[board.nets[static_cast<std::size_t>(culprit)].net_class].track);
            const Nm track_w = outer_track(board, culprit, sized.amps);
            if (!allow_wider_track && track_w >= pour_w) return std::nullopt;
            sized.pin += reason_suffix;
            sized.pour = pour_w;
            sized.track = track_w;
            const Nm room = rail.needed > 0 ? rail.corridor : pour_w;
            return std::make_pair(culprit, MovedRail{sized, plan.layer, sweep, room});
        }
    }
    return std::nullopt;
}

std::optional<std::pair<int, MovedRail>> move_sensed_pour_to_tracks(const Board& board, const std::string& rail_class, const std::vector<PowerPlan>& plans, std::size_t sweep, int culprit) {
    return move_poured_rail_to_tracks(board, rail_class, plans, sweep, culprit,
                                      " (moved because its sense track was blocked on the pour)", false);
}

int find_unreachable_plane_net(const std::string& planned_text, const JsonNode& project, const RunSetup& setup,
                               const std::vector<PowerPlan>& plans, const std::map<int, TrackedRail>& off) {
    if (plans.empty()) return no_net;
    const Board board = loaded_board(planned_text, project, setup);
    World world(board);
    struct RailCheck {
        std::size_t max_pins = 0;
        std::size_t max_joined = 0;
    };
    std::map<int, RailCheck> checks;
    for (const PowerPlan& plan : plans) {
        for (const RailReport& rail : plan.rails) {
            if (rail.pins == 0 || rail.net == no_net || off.count(rail.net) != 0 || board.references.count(rail.net) != 0) continue;
            if (rail.net < 0 || static_cast<std::size_t>(rail.net) >= board.nets.size()) continue;
            RailCheck& entry = checks[rail.net];
            entry.max_pins = std::max(entry.max_pins, rail.pins);
            entry.max_joined = std::max(entry.max_joined, rail.joined);
        }
    }
    if (checks.empty()) return no_net;
    const std::vector<JoinJob> jobs = join_jobs(world);
    std::map<int, const JoinJob*> job_by_net;
    for (const JoinJob& job : jobs) job_by_net[job.net] = &job;
    SearchSetup probe_search = setup.search;
    probe_search.narrowest = true;
    probe_search.guide = nullptr;
    probe_search.tolls = nullptr;
    probe_search.lanes.clear();
    probe_search.budget = std::min(probe_search.budget, static_cast<std::size_t>(constants::probe_budget.value));
    const std::size_t puddle_joined_cap = static_cast<std::size_t>(dead_puddle_max_joined.value);
    const std::size_t puddle_ratio = static_cast<std::size_t>(dead_puddle_pin_ratio.value);
    for (const auto& [net, entry] : checks) {
        const auto found = job_by_net.find(net);
        if (found == job_by_net.end() || !found->second->plane) continue;
        const bool tiny_puddle = entry.max_joined > 0 && entry.max_joined <= puddle_joined_cap &&
                                 entry.max_joined * puddle_ratio < entry.max_pins;
        if (!plane_net_reachable(world, probe_search, setup.search.budget, *found->second, tiny_puddle)) return net;
    }
    return no_net;
}

std::map<int, TrackedRail> left_to_tracks(const Board& board, const std::string& rail_class, const std::vector<std::size_t>& layers) {
    std::map<int, std::set<std::string>> drawing, feeding;
    std::map<int, std::size_t> total_pads;
    for (const Item& item : board.fixed) {
        if (item.kind != ItemKind::pad || item.net == no_net || board.rules.classes[board.nets[static_cast<std::size_t>(item.net)].net_class].name != rail_class || board.taps.count(item.owner) != 0) continue;
        ++total_pads[item.net];
        const auto stated = board.pin_current.find(item.owner);
        if (stated == board.pin_current.end()) continue;
        if (stated->second < 0) drawing[item.net].insert(item.owner);
        else if (stated->second > 0) feeding[item.net].insert(item.owner);
    }
    const std::size_t last = board.rules.layers.size() - 1;
    const std::size_t max_trunk_pads = static_cast<std::size_t>(extreme_pour_max_pads.value);
    const std::size_t max_trunk_vias = static_cast<std::size_t>(extreme_pour_max_vias.value);
    std::map<int, TrackedRail> tracked;
    for (const auto& [net, pins] : drawing) {
        const bool single_sink = pins.size() == 1;
        const auto feed_it = feeding.find(net);
        const bool single_feed_trunk = feed_it != feeding.end() && feed_it->second.size() == 1 && pins.size() <= static_cast<std::size_t>(extreme_pour_max_sinks.value);
        if (!single_sink && !single_feed_trunk) continue;
        double fed_amps = 0.0, drawn_amps = 0.0;
        if (feed_it != feeding.end())
            for (const std::string& pin : feed_it->second) fed_amps += std::abs(board.pin_current.at(pin));
        for (const std::string& pin : pins) drawn_amps += std::abs(board.pin_current.at(pin));
        const double amps = single_sink ? drawn_amps : std::max(fed_amps, drawn_amps);
        const std::string label = single_sink ? *pins.begin() : "the pins that draw from it";
        TrackedRail rail{label, amps, std::numeric_limits<Nm>::max(), std::numeric_limits<Nm>::max()};
        for (const std::size_t layer : layers) rail.pour = std::min(rail.pour, width_for(rail.amps, board.rules.layers[layer].copper, layer > 0 && layer < last));
        rail.track = outer_track(board, net, rail.amps);
        const ViaKind& kind = board.rules.vias[board.rules.classes[board.nets[static_cast<std::size_t>(net)].net_class].via];
        const bool localized_trunk = total_pads[net] <= max_trunk_pads || vias_for(rail.amps, kind.drill) <= max_trunk_vias;
        const bool extreme_pour = single_feed_trunk && localized_trunk &&
            rail.pour > static_cast<Nm>(extreme_pour_outer_ratio.value) * rail.track &&
            rail.pour >= static_cast<Nm>(extreme_pour_width_floor.value);
        if ((single_sink && rail.pour > rail.track) || extreme_pour) tracked.emplace(net, rail);
    }
    return tracked;
}

std::map<int, Box> rail_pins(const Board& board, const std::string& rail_class, const std::map<int, TrackedRail>& tracked) {
    std::map<int, Box> pins;
    std::map<int, std::size_t> counts, drawing_pads;
    std::map<int, std::pair<double, double>> flows;
    std::map<std::string, std::size_t> named_pads;
    for (const Item& item : board.fixed)
        if (item.kind == ItemKind::pad) ++named_pads[item.owner];
    for (const Item& item : board.fixed) {
        if (item.kind != ItemKind::pad || item.net == no_net || board.rules.classes[board.nets[static_cast<std::size_t>(item.net)].net_class].name != rail_class) continue;
        if (tracked.count(item.net) != 0) continue;
        if (std::any_of(board.rules.layers.begin(), board.rules.layers.end(), [&](const Layer& plane) { return plane.carries(item.net); })) continue;
        const auto found = pins.find(item.net);
        pins[item.net] = found == pins.end() ? item.shape.bound() : layout::united(found->second, item.shape.bound());
        ++counts[item.net];
        const auto stated = board.pin_current.find(item.owner);
        if (stated != board.pin_current.end() && named_pads[item.owner] > 0) {
            const double share = stated->second / static_cast<double>(named_pads[item.owner]);
            if (share > 0) flows[item.net].first += share;
            else {
                flows[item.net].second += std::abs(share);
                if (share < 0 && board.taps.count(item.owner) == 0) ++drawing_pads[item.net];
            }
        }
    }
    if (pins.size() > static_cast<std::size_t>(constants::plane_rail_cap.value)) {
        std::map<int, Box> bulk;
        for (const auto& [net, box] : pins) {
            const auto flow = flows.find(net);
            const double amps = flow == flows.end() ? 0.0 : std::max(flow->second.first, flow->second.second);
            if (amps >= constants::plane_min_amps.value || counts[net] >= static_cast<std::size_t>(constants::plane_min_pins.value) ||
                (amps >= constants::plane_dist_amps.value && counts[net] >= static_cast<std::size_t>(constants::plane_dist_pins.value) &&
                 drawing_pads[net] >= static_cast<std::size_t>(constants::plane_dist_sinks.value)))
                bulk.emplace(net, box);
        }
        if (!bulk.empty()) return bulk;
    }
    return pins;
}

}
}
