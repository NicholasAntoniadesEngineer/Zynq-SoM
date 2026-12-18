#include "schgen/route_bridge.hpp"
#include "route_bridge_internal.hpp"

#include "schgen/route_ampacity.hpp"
#include "schgen/route_check.hpp"
#include "schgen/route_power.hpp"
#include "schgen/route_ready.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <future>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

namespace schgen::route {
using namespace bridge_detail;

namespace {

constexpr NamedConstant extreme_pour_outer_ratio{"extreme_pour_outer_ratio", 3, "ratio", "policy",
    "minimum ratio of inner-layer pour width to outer-copper track width before a single-feed trunk rail with few sinks is left on outer tracks"};
constexpr NamedConstant extreme_pour_width_floor{"extreme_pour_width_floor", 15000000, "nm", "policy",
    "minimum required inner-layer pour width before a single-feed trunk rail with few sinks is left on outer tracks"};
constexpr NamedConstant extreme_pour_max_sinks{"extreme_pour_max_sinks", 2, "pins", "policy",
    "maximum drawing-pin count for a single-feed trunk rail with an extreme inner-layer pour width to be left on outer tracks"};
[[maybe_unused]] constexpr std::array route_power_sweep_local_registry{extreme_pour_outer_ratio, extreme_pour_width_floor, extreme_pour_max_sinks};

struct LaidPower {
    std::vector<PowerPlan> plans;
    std::vector<Item> stitches = {};
    std::vector<PinDrop> extra_drops = {};
    std::string moves;
    std::string splits;
};

Nm outer_track(const Board& board, int net, double amps) {
    const std::size_t last = board.rules.layers.size() - 1;
    Nm track = std::numeric_limits<Nm>::max();
    for (const std::size_t layer : {std::size_t{0}, last}) track = std::min(track, width_for(amps, board.rules.layers[layer].copper, false));
    return std::max(track, board.rules.classes[board.nets[static_cast<std::size_t>(net)].net_class].track);
}

struct MovedRail {
    TrackedRail rail;
    std::size_t layer = 0, sweep = 0;
    Nm room = 0;
};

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
    const auto pin_box = [&](int net) -> std::optional<Box> {
        std::optional<Box> box;
        for (const Item& item : board.fixed) {
            if (item.kind != ItemKind::pad || item.net != net || board.taps.count(item.owner) != 0) continue;
            const Box bound = item.shape.bound();
            box = box ? layout::united(*box, bound) : bound;
        }
        return box;
    };
    const std::optional<Box> tight_box = pin_box(tight_rail->net);
    if (!tight_box) return moved;
    const std::size_t last = board.rules.layers.size() - 1;
    const bool inner = tight_plan->layer > 0 && tight_plan->layer < last;
    const Nm layer_copper = board.rules.layers[tight_plan->layer].copper;
    const Nm tight_gap = std::max<Nm>(0, tight_rail->needed - tight_rail->corridor);
    bool best_fewer = false;
    bool best_touches_pinch = false;
    bool best_sufficient = false;
    Nm best_track_w = 0;
    Nm best_savings = 0;
    double best_near_pinch = 0.0;
    std::size_t best_pins = 0;
    for (const RailReport& donor : tight_plan->rails) {
        if (donor.net == tight_rail->net || poured.count(donor.net) != 0) continue;
        const auto found = heaviest.find(donor.net);
        if (found == heaviest.end()) continue;
        const Nm pour_w = donor.needed > 0 ? donor.needed : width_for(found->second.amps, layer_copper, inner);
        const Nm track_w = outer_track(board, donor.net, found->second.amps);
        if (track_w >= pour_w) continue;
        const std::optional<Box> donor_box = pin_box(donor.net);
        if (!donor_box) continue;
        if (donor_box->x0 > tight_box->x1 || tight_box->x0 > donor_box->x1 || donor_box->y0 > tight_box->y1 || tight_box->y0 > donor_box->y1) continue;
        double near_pinch = std::numeric_limits<double>::infinity();
        bool has_region_pts = false;
        for (const Region& region : tight_plan->regions) {
            if (region.net != donor.net) continue;
            for (const Point& pt : region.outline) {
                has_region_pts = true;
                near_pinch = std::min(near_pinch, length_of(pt, tight_rail->weakest));
            }
        }
        if (!has_region_pts) {
            const double dx = static_cast<double>(std::max<Nm>({0, donor_box->x0 - tight_rail->weakest.x, tight_rail->weakest.x - donor_box->x1}));
            const double dy = static_cast<double>(std::max<Nm>({0, donor_box->y0 - tight_rail->weakest.y, tight_rail->weakest.y - donor_box->y1}));
            near_pinch = std::sqrt(dx * dx + dy * dy);
        }
        const bool touches_pinch = near_pinch <= static_cast<double>(tight_rail->needed);
        const bool sufficient = pour_w >= tight_gap;
        const bool fewer = donor.pins < tight_rail->pins;
        const Nm savings = pour_w - track_w;
        bool better = !moved;
        if (!better) {
            if (fewer != best_fewer) better = fewer;
            else if (touches_pinch != best_touches_pinch) better = touches_pinch;
            else if (sufficient != best_sufficient) better = sufficient;
            else if (sufficient) {
                if (track_w != best_track_w) better = track_w < best_track_w;
                else if (near_pinch != best_near_pinch) better = near_pinch < best_near_pinch;
                else better = donor.pins < best_pins;
            } else {
                if (savings != best_savings) better = savings > best_savings;
                else if (near_pinch != best_near_pinch) better = near_pinch < best_near_pinch;
                else better = donor.pins < best_pins;
            }
        }
        if (!better) continue;
        best_fewer = fewer;
        best_touches_pinch = touches_pinch;
        best_sufficient = sufficient;
        best_track_w = track_w;
        best_savings = savings;
        best_near_pinch = near_pinch;
        best_pins = donor.pins;
        TrackedRail sized = found->second;
        sized.pin += " (moved to free inner-plane space for " + board.nets[static_cast<std::size_t>(tight_rail->net)].name + ")";
        sized.pour = pour_w;
        sized.track = track_w;
        const Nm room = donor.needed > 0 ? donor.corridor : pour_w;
        moved = std::make_pair(donor.net, MovedRail{sized, tight_plan->layer, sweep, room});
    }
    return moved;
}

std::optional<std::pair<int, MovedRail>> move_sensed_pour_to_tracks(const Board& board, const std::string& rail_class, const std::vector<PowerPlan>& plans, std::size_t sweep, int culprit) {
    const std::map<int, TrackedRail> heaviest = heaviest_rail_currents(board, rail_class);
    const auto found = heaviest.find(culprit);
    if (found == heaviest.end()) return std::nullopt;
    const std::size_t last = board.rules.layers.size() - 1;
    for (const PowerPlan& plan : plans) {
        for (const RailReport& rail : plan.rails) {
            if (rail.net != culprit) continue;
            const bool inner = plan.layer > 0 && plan.layer < last;
            const Nm pour_w = rail.needed > 0 ? rail.needed : width_for(found->second.amps, board.rules.layers[plan.layer].copper, inner);
            const Nm track_w = outer_track(board, culprit, found->second.amps);
            if (track_w >= pour_w) return std::nullopt;
            TrackedRail sized = found->second;
            sized.pin += " (moved because its sense track was blocked on the pour)";
            sized.pour = pour_w;
            sized.track = track_w;
            const Nm room = rail.needed > 0 ? rail.corridor : pour_w;
            return std::make_pair(culprit, MovedRail{sized, plan.layer, sweep, room});
        }
    }
    return std::nullopt;
}

std::map<int, TrackedRail> left_to_tracks(const Board& board, const std::string& rail_class, const std::vector<std::size_t>& layers) {
    std::map<int, std::set<std::string>> drawing, feeding;
    for (const Item& item : board.fixed) {
        if (item.kind != ItemKind::pad || item.net == no_net || board.rules.classes[board.nets[static_cast<std::size_t>(item.net)].net_class].name != rail_class || board.taps.count(item.owner) != 0) continue;
        const auto stated = board.pin_current.find(item.owner);
        if (stated == board.pin_current.end()) continue;
        if (stated->second < 0) drawing[item.net].insert(item.owner);
        else if (stated->second > 0) feeding[item.net].insert(item.owner);
    }
    const std::size_t last = board.rules.layers.size() - 1;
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
        const bool extreme_pour = single_feed_trunk &&
            rail.pour > static_cast<Nm>(extreme_pour_outer_ratio.value) * rail.track &&
            rail.pour >= static_cast<Nm>(extreme_pour_width_floor.value);
        if ((single_sink && rail.pour > rail.track) || extreme_pour) tracked.emplace(net, rail);
    }
    return tracked;
}

std::map<int, Box> rail_pins(const Board& board, const std::string& rail_class, const std::map<int, TrackedRail>& tracked) {
    std::map<int, Box> pins;
    std::map<int, std::size_t> counts;
    std::map<int, std::size_t> drawing_pads;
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

struct DropKey {
    int net = no_net;
    std::string pin;
    std::size_t face = 0;
    std::size_t pad_face = 0;
    Nm from_x = 0, from_y = 0, width = 0, pad_stub_width = 0;
    std::vector<std::pair<Nm, Nm>> vias;
    std::vector<std::pair<Nm, Nm>> path;
    std::vector<Nm> widths;
    std::vector<std::pair<std::pair<Nm, Nm>, std::pair<Nm, Nm>>> pad_stubs;
    bool operator<(const DropKey& other) const {
        return std::tie(net, pin, face, pad_face, from_x, from_y, width, pad_stub_width, vias, path, widths, pad_stubs) <
               std::tie(other.net, other.pin, other.face, other.pad_face, other.from_x, other.from_y, other.width, other.pad_stub_width, other.vias, other.path, other.widths, other.pad_stubs);
    }
};

struct PlanMemoKey {
    std::uint64_t seed = 0;
    double press = 0.0;
    double pinch = 0.0;
    bool settle_laid = false;
    std::size_t layer = 0;
    std::vector<int> rails;
    std::map<int, double> shares;
    bool relief = false;
    std::vector<DropKey> beside_drops;
    bool operator<(const PlanMemoKey& other) const {
        return std::tie(seed, press, pinch, settle_laid, layer, rails, shares, relief, beside_drops) <
               std::tie(other.seed, other.press, other.pinch, other.settle_laid, other.layer, other.rails, other.shares, other.relief, other.beside_drops);
    }
};

struct SharedPlanMemo {
    std::mutex mutex;
    std::map<PlanMemoKey, PowerPlan> entries;
};

LaidPower lay_power(const Board& board, const World& world, const PowerSite& site, const std::vector<std::size_t>& layers, const std::vector<std::string>& layer_names, const std::string& rail_class,
                    const PowerVariant& variant, const PlanRules& rules, const std::map<int, TrackedRail>& tracked, std::size_t workers, SharedPlanMemo* shared_memo = nullptr) {
    const std::size_t shares = layers.size();
    const std::map<int, Box> pins = rail_pins(board, rail_class, tracked);
    const auto span = [&](int rail) { return (pins.at(rail).x1 - pins.at(rail).x0) + (pins.at(rail).y1 - pins.at(rail).y0); };
    const auto overlap = [&](int first, int second) {
        const Box& own = pins.at(first);
        const Box& box = pins.at(second);
        const Nm wide = std::min(own.x1, box.x1) - std::max(own.x0, box.x0), tall = std::min(own.y1, box.y1) - std::max(own.y0, box.y0);
        return wide > 0 && tall > 0 ? static_cast<double>(wide) * static_cast<double>(tall) : 0.0;
    };
    std::vector<int> widest;
    for (const auto& entry : pins) widest.push_back(entry.first);
    std::stable_sort(widest.begin(), widest.end(), [&](int a, int b) { return span(a) > span(b); });
    seed_shuffle(widest, variant.seed, constants::axis_offer.value, 0);
    std::map<int, std::size_t> given;
    std::vector<double> held(shares, 0);
    for (const int rail : widest) {
        const Box& own = pins.at(rail);
        std::vector<double> shared(shares, 0);
        for (const auto& other : given) shared[other.second] += overlap(rail, other.first);
        std::size_t best = 0;
        for (std::size_t other = 1; other < shares; ++other)
            if (shared[other] < shared[best] || (shared[other] == shared[best] && held[other] < held[best])) best = other;
        given[rail] = best;
        held[best] += static_cast<double>(own.x1 - own.x0) * static_cast<double>(own.y1 - own.y0);
    }
    SharedPlanMemo local_memo;
    SharedPlanMemo& memo = shared_memo != nullptr ? *shared_memo : local_memo;
    const bool lock_memo = shared_memo != nullptr || workers > 1;
    const auto memo_plan_power = [&](std::size_t share_layer, const std::vector<int>& rails, const std::map<int, double>& layer_shares, bool with_relief,
                                     const std::vector<const PowerPlan*>& beside_plans) -> PowerPlan {
        PlanMemoKey key{variant.seed, variant.press, variant.pinch, variant.settle_laid, share_layer, rails, layer_shares, with_relief, {}};
        for (const PowerPlan* other_plan : beside_plans) {
            for (const PinDrop& drop : other_plan->drops) {
                DropKey dk{drop.net, drop.pin, drop.face, drop.pad_face, drop.from.x, drop.from.y, drop.width, drop.pad_stub_width, {}, {}, drop.widths, {}};
                dk.vias.reserve(drop.vias.size());
                for (const Point pt : drop.vias) dk.vias.emplace_back(pt.x, pt.y);
                dk.path.reserve(drop.path.size());
                for (const Point pt : drop.path) dk.path.emplace_back(pt.x, pt.y);
                dk.pad_stubs.reserve(drop.pad_stubs.size());
                for (const auto& stub : drop.pad_stubs) dk.pad_stubs.push_back({{stub.first.x, stub.first.y}, {stub.second.x, stub.second.y}});
                key.beside_drops.push_back(std::move(dk));
            }
        }
        std::sort(key.beside_drops.begin(), key.beside_drops.end());
        if (lock_memo) {
            std::lock_guard<std::mutex> lock(memo.mutex);
            const auto cached = memo.entries.find(key);
            if (cached != memo.entries.end()) return cached->second;
        } else {
            const auto cached = memo.entries.find(key);
            if (cached != memo.entries.end()) return cached->second;
        }
        PowerSite own_site = site;
        for (const PowerPlan* other_plan : beside_plans) {
            for (const PinDrop& drop : other_plan->drops) own_site.dropped_pins[drop.pin] = drop.vias;
            for (Item& item : drop_items(board, other_plan->drops)) own_site.held.push_back(std::move(item));
        }
        PowerVariant tuned = variant;
        tuned.relief = with_relief;
        PowerPlan computed = plan_power(world, own_site, share_layer, rails, static_cast<Nm>(constants::power_cell.value), tuned, rules, layer_shares);
        if (lock_memo) {
            std::lock_guard<std::mutex> lock(memo.mutex);
            return memo.entries.emplace(std::move(key), std::move(computed)).first->second;
        }
        return memo.entries.emplace(std::move(key), std::move(computed)).first->second;
    };
    const auto planned = [&](const std::map<int, std::size_t>& shared, std::size_t share, const std::vector<PowerPlan>& beside, bool with_relief) {
        std::vector<int> rails;
        for (const auto& entry : shared)
            if (entry.second == share) rails.push_back(entry.first);
        std::stable_sort(rails.begin(), rails.end(), [&](int a, int b) { return span(a) < span(b); });
        std::vector<const PowerPlan*> beside_plans;
        for (std::size_t other = 0; other < beside.size(); ++other)
            if (other != share) beside_plans.push_back(&beside[other]);
        return memo_plan_power(layers[share], rails, {}, with_relief, beside_plans);
    };
    const auto lacking = [](const std::vector<PowerPlan>& plans) {
        Nm sum = 0;
        for (const PowerPlan& plan : plans) sum += missing_copper(plan);
        return sum;
    };
    const auto seated = [](const std::vector<PowerPlan>& plans) {
        std::size_t sum = 0;
        for (const PowerPlan& plan : plans)
            for (const RailReport& rail : plan.rails) sum += rail.joined;
        return sum;
    };
    LaidPower out;
    std::vector<PowerPlan>& plans = out.plans;
    const bool trial_relief = variant.relief && (shares == 1 || pins.size() <= static_cast<std::size_t>(constants::plane_rail_cap.value));
    for (std::size_t share = 0; share < shares; ++share) plans.push_back(planned(given, share, plans, trial_relief));
    const std::map<int, std::size_t> initial_given = given;
    const std::vector<PowerPlan> initial_plans = plans;
    for (std::size_t round = 0; shares > 1 && round < static_cast<std::size_t>(constants::share_rounds.value); ++round) {
        int tight = no_net;
        Nm worst = 0;
        std::size_t from = 0;
        for (std::size_t share = 0; share < shares; ++share)
            for (const RailReport& rail : plans[share].rails)
                if (rail.needed - rail.corridor > worst) {
                    worst = rail.needed - rail.corridor;
                    tight = rail.net;
                    from = share;
                }
        if (tight == no_net) break;
        std::vector<int> movers{tight};
        for (const auto& entry : given)
            if (entry.first != tight && entry.second == from && overlap(tight, entry.first) > 0) movers.push_back(entry.first);
        seed_shuffle(movers, variant.seed, constants::axis_offer.value, 2 * round + 1);
        std::vector<std::size_t> targets;
        for (std::size_t to = 0; to < shares; ++to)
            if (to != from) targets.push_back(to);
        seed_shuffle(targets, variant.seed, constants::axis_offer.value, 2 * round + 2);
        const Nm before = lacking(plans);
        const std::size_t held_before = seated(plans);
        std::optional<std::pair<int, std::size_t>> pick;
        std::vector<PowerPlan> best;
        std::vector<std::pair<int, std::size_t>> pairs;
        for (const int mover : movers)
            for (const std::size_t to : targets) pairs.emplace_back(mover, to);
        const std::size_t batch = std::max<std::size_t>(1, workers);
        for (std::size_t offset = 0; offset < pairs.size(); offset += batch) {
            const std::size_t end = std::min(pairs.size(), offset + batch);
            const auto run_pair = [&](std::size_t index) {
                std::map<int, std::size_t> tried = given;
                tried[pairs[index].first] = pairs[index].second;
                std::vector<PowerPlan> trial = plans;
                trial[from] = planned(tried, from, trial, trial_relief);
                trial[pairs[index].second] = planned(tried, pairs[index].second, trial, trial_relief);
                return trial;
            };
            std::vector<std::vector<PowerPlan>> trials;
            if (end - offset <= 1) {
                trials.push_back(run_pair(offset));
            } else {
                std::vector<std::future<std::vector<PowerPlan>>> running;
                running.reserve(end - offset);
                for (std::size_t index = offset; index < end; ++index) running.push_back(std::async(std::launch::async, run_pair, index));
                for (auto& task : running) trials.push_back(task.get());
            }
            for (std::size_t index = offset; index < end; ++index) {
                std::vector<PowerPlan>& trial = trials[index - offset];
                if (seated(trial) < held_before || lacking(trial) >= (pick ? lacking(best) : before)) continue;
                pick = pairs[index];
                best = std::move(trial);
            }
        }
        if (!pick) break;
        out.moves += "  " + board.nets[static_cast<std::size_t>(pick->first)].name + " moved from " + layer_names[from] + " to " + layer_names[pick->second] + " because " +
                     board.nets[static_cast<std::size_t>(tight)].name + " was too narrow on " + layer_names[from] + ": copper short by " + std::to_string(layout::to_mm(before)) +
                     " mm in all before, " + std::to_string(layout::to_mm(lacking(best))) + " mm after, with no fewer pins over their copper\n";
        given[pick->first] = pick->second;
        plans = std::move(best);
    }
    std::map<int, std::vector<std::size_t>> assigned;
    for (const auto& [net, share] : given) assigned[net] = {share};
    std::map<std::pair<int, std::size_t>, double> rail_shares;
    const auto planned_multi = [&](const std::map<int, std::vector<std::size_t>>& mapping, std::size_t share, const std::vector<PowerPlan>& beside, bool with_relief,
                                   const std::map<std::pair<int, std::size_t>, double>& share_table) {
        std::vector<int> rails;
        for (const auto& [net, assigned_shares] : mapping)
            if (std::find(assigned_shares.begin(), assigned_shares.end(), share) != assigned_shares.end()) rails.push_back(net);
        std::stable_sort(rails.begin(), rails.end(), [&](int a, int b) { return span(a) < span(b); });
        std::vector<const PowerPlan*> beside_plans;
        for (std::size_t other = 0; other < beside.size(); ++other)
            if (other != share) beside_plans.push_back(&beside[other]);
        std::map<int, double> layer_shares;
        for (const int net : rails) {
            const auto found = share_table.find({net, layers[share]});
            if (found != share_table.end()) layer_shares[net] = found->second;
        }
        return memo_plan_power(layers[share], rails, layer_shares, with_relief, beside_plans);
    };
    const auto seated_nets = [](const std::vector<PowerPlan>& current_plans) {
        std::map<int, std::size_t> best_joined;
        for (const PowerPlan& plan : current_plans)
            for (const RailReport& rail : plan.rails) best_joined[rail.net] = std::max(best_joined[rail.net], rail.joined);
        std::size_t sum = 0;
        for (const auto& [net, count] : best_joined) sum += count;
        return sum;
    };
    const auto split_layers_of = [&](const std::map<int, std::vector<std::size_t>>& mapping) {
        std::map<int, std::vector<std::size_t>> result;
        for (const auto& [net, assigned_shares] : mapping)
            if (assigned_shares.size() >= 2) {
                std::vector<std::size_t> board_layers;
                board_layers.reserve(assigned_shares.size());
                for (const std::size_t share : assigned_shares) board_layers.push_back(layers[share]);
                result.emplace(net, std::move(board_layers));
            }
        return result;
    };
    const auto primary_share_of = [&](int net, const std::map<int, std::vector<std::size_t>>& mapping, const std::map<std::pair<int, std::size_t>, double>& share_table) {
        const std::vector<std::size_t>& list = mapping.at(net);
        std::size_t best_share = list.front();
        double best_ratio = 0.0;
        bool has_best = false;
        for (const std::size_t share : list) {
            const auto found = share_table.find({net, layers[share]});
            const double ratio = found != share_table.end() ? found->second : 1.0 / static_cast<double>(list.size());
            if (!has_best || ratio > best_ratio) {
                best_ratio = ratio;
                best_share = share;
                has_best = true;
            }
        }
        return best_share;
    };
    const auto apply_stack_findings = [&](std::vector<PowerPlan>& target_plans, const std::map<int, std::vector<std::size_t>>& mapping,
                                          const std::map<std::pair<int, std::size_t>, double>& share_table, const std::map<int, std::vector<std::size_t>>& splits,
                                          const SplitStitch& stitch) {
        for (const auto& [net, board_layers] : splits)
            for (PowerPlan& plan : target_plans)
                for (RailReport& report : plan.rails)
                    if (report.net == net) {
                        report.needed = 0;
                        report.corridor = 0;
                        report.findings.clear();
                    }
        for (const PourFinding& finding : stitch.findings) {
            if (splits.count(finding.net) == 0) continue;
            const std::size_t primary_share = primary_share_of(finding.net, mapping, share_table);
            const std::size_t primary_layer = layers[primary_share];
            for (RailReport& report : target_plans[primary_share].rails) {
                if (report.net != finding.net) continue;
                report.findings.push_back(finding.text);
                const bool is_inner = primary_layer > 0 && primary_layer + 1 < board.rules.layers.size();
                const Nm full_needs = board.rules.layers[primary_layer].copper > 0 ? width_for(finding.amps, board.rules.layers[primary_layer].copper, is_inner) : 0;
                const Nm needs = finding.measured ? finding.needs : std::max<Nm>(1, full_needs);
                const Nm has = finding.measured ? finding.has : 0;
                if (needs - has > report.needed - report.corridor) {
                    report.needed = needs;
                    report.corridor = has;
                    if (!finding.neck.empty()) {
                        Nm sum_x = 0, sum_y = 0;
                        for (const Point pt : finding.neck) {
                            sum_x += pt.x;
                            sum_y += pt.y;
                        }
                        report.weakest = {sum_x / static_cast<Nm>(finding.neck.size()), sum_y / static_cast<Nm>(finding.neck.size())};
                    }
                }
                break;
            }
        }
    };
    const auto replan_shares = [&](std::vector<PowerPlan>& target_plans, const std::vector<std::size_t>& affected, const std::map<int, std::vector<std::size_t>>& mapping,
                                   const std::map<std::pair<int, std::size_t>, double>& share_table, int focus_net, bool with_relief) {
        std::vector<std::size_t> ordered = affected;
        std::stable_sort(ordered.begin(), ordered.end(), [&](std::size_t a, std::size_t b) {
            const auto fa = share_table.find({focus_net, layers[a]});
            const auto fb = share_table.find({focus_net, layers[b]});
            const double ra = fa != share_table.end() ? fa->second : 0.0;
            const double rb = fb != share_table.end() ? fb->second : 0.0;
            return ra > rb;
        });
        for (const std::size_t share : ordered) target_plans[share] = planned_multi(mapping, share, target_plans, with_relief, share_table);
    };
    struct SplitState {
        std::vector<PowerPlan> plans;
        std::map<int, std::vector<std::size_t>> assigned;
        std::map<std::pair<int, std::size_t>, double> rail_shares;
        std::vector<Item> stitches;
        std::vector<PinDrop> extra_drops;
        std::string splits;
        bool stitch_fresh = false;
    };
    const auto run_splits = [&](const std::map<int, std::size_t>& start_given, std::vector<PowerPlan> start_plans) -> SplitState {
        SplitState st;
        st.plans = std::move(start_plans);
        for (const auto& [net, share] : start_given) st.assigned[net] = {share};
        if (shares >= 2 && lacking(st.plans) > 0) {
            std::set<int> tried_split;
            for (;;) {
                int tight = no_net;
                Nm worst_gap = 0;
                Nm worst_needed = 0;
                std::size_t from_share = 0;
                for (std::size_t share = 0; share < shares; ++share)
                    for (const RailReport& rail : st.plans[share].rails) {
                        if (tried_split.count(rail.net) != 0 || st.assigned[rail.net].size() >= shares) continue;
                        const Nm gap = rail.needed - rail.corridor;
                        if (gap > worst_gap) {
                            worst_gap = gap;
                            worst_needed = rail.needed;
                            tight = rail.net;
                            from_share = share;
                        }
                    }
                if (tight == no_net) break;
                tried_split.insert(tight);
                bool solo_impossible = st.plans[from_share].rails.size() <= 1;
                if (!solo_impossible && worst_needed < static_cast<Nm>(constants::split_min_width.value)) {
                    const PowerPlan solo = memo_plan_power(layers[from_share], {tight}, {}, false, {});
                    solo_impossible = !solo.ample();
                }
                if (!solo_impossible && worst_needed < static_cast<Nm>(constants::split_min_width.value)) continue;
                const Nm before = lacking(st.plans);
                const std::size_t held_before = seated_nets(st.plans);
                std::optional<std::size_t> pick_to;
                std::vector<PowerPlan> best_plans;
                std::map<int, std::vector<std::size_t>> best_assigned;
                std::map<std::pair<int, std::size_t>, double> best_shares;
                SplitStitch best_stitch;
                for (std::size_t to = 0; to < shares; ++to) {
                    if (std::find(st.assigned[tight].begin(), st.assigned[tight].end(), to) != st.assigned[tight].end()) continue;
                    std::map<int, std::vector<std::size_t>> trial_assigned = st.assigned;
                    trial_assigned[tight].push_back(to);
                    std::map<std::pair<int, std::size_t>, double> trial_shares = st.rail_shares;
                    double total_copper = 0.0;
                    for (const std::size_t share : trial_assigned[tight]) total_copper += static_cast<double>(board.rules.layers[layers[share]].copper);
                    for (const std::size_t share : trial_assigned[tight]) {
                        const double ratio = total_copper > 0.0 ? static_cast<double>(board.rules.layers[layers[share]].copper) / total_copper
                                                                : 1.0 / static_cast<double>(trial_assigned[tight].size());
                        trial_shares[{tight, layers[share]}] = ratio;
                    }
                    std::vector<PowerPlan> trial = st.plans;
                    replan_shares(trial, trial_assigned[tight], trial_assigned, trial_shares, tight, trial_relief);
                    const std::map<int, std::vector<std::size_t>> trial_splits = split_layers_of(trial_assigned);
                    SplitStitch stitch = stitch_split_rails(board, trial, trial_splits, trial_shares, rules);
                    apply_stack_findings(trial, trial_assigned, trial_shares, trial_splits, stitch);
                    const std::size_t rebalance_limit = static_cast<std::size_t>(constants::split_rounds.value);
                    for (std::size_t round = 0; round < rebalance_limit; ++round) {
                        Nm tight_gap = 0;
                        for (const PowerPlan& plan : trial)
                            for (const RailReport& report : plan.rails)
                                if (report.net == tight) tight_gap += std::max<Nm>(0, report.needed - report.corridor);
                        if (tight_gap == 0) break;
                        std::vector<std::size_t> capped, roomy;
                        for (const std::size_t share : trial_assigned[tight]) {
                            const double target_share = trial_shares.at({tight, layers[share]});
                            const auto got = stitch.achieved_ratios.find({tight, layers[share]});
                            const double achieved = got != stitch.achieved_ratios.end() ? got->second : 0.0;
                            if (achieved < target_share) capped.push_back(share);
                            else roomy.push_back(share);
                        }
                        if (capped.empty() || roomy.empty()) break;
                        std::map<std::pair<int, std::size_t>, double> next_shares = trial_shares;
                        double fixed_sum = 0.0;
                        for (const std::size_t share : capped) {
                            const auto got = stitch.achieved_ratios.find({tight, layers[share]});
                            const double achieved = got != stitch.achieved_ratios.end() ? got->second : 0.0;
                            const double clamped = std::max(constants::split_min_share.value, achieved);
                            next_shares[{tight, layers[share]}] = clamped;
                            fixed_sum += clamped;
                        }
                        const double roomy_floor = constants::split_min_share.value * static_cast<double>(roomy.size());
                        if (fixed_sum + roomy_floor >= 1.0) break;
                        const double remainder = 1.0 - fixed_sum;
                        double roomy_copper = 0.0;
                        for (const std::size_t share : roomy) roomy_copper += static_cast<double>(board.rules.layers[layers[share]].copper);
                        for (const std::size_t share : roomy) {
                            const double weight = roomy_copper > 0.0 ? static_cast<double>(board.rules.layers[layers[share]].copper) / roomy_copper
                                                                     : 1.0 / static_cast<double>(roomy.size());
                            next_shares[{tight, layers[share]}] = remainder * weight;
                        }
                        bool changed = false;
                        for (const std::size_t share : trial_assigned[tight])
                            if (std::abs(next_shares[{tight, layers[share]}] - trial_shares[{tight, layers[share]}]) > std::numeric_limits<double>::epsilon()) changed = true;
                        if (!changed) break;
                        std::vector<PowerPlan> re_trial = trial;
                        replan_shares(re_trial, trial_assigned[tight], trial_assigned, next_shares, tight, trial_relief);
                        SplitStitch re_stitch = stitch_split_rails(board, re_trial, trial_splits, next_shares, rules);
                        apply_stack_findings(re_trial, trial_assigned, next_shares, trial_splits, re_stitch);
                        if (seated_nets(re_trial) < seated_nets(trial) || lacking(re_trial) >= lacking(trial)) break;
                        trial = std::move(re_trial);
                        trial_shares = std::move(next_shares);
                        stitch = std::move(re_stitch);
                    }
                    if (seated_nets(trial) < held_before || lacking(trial) >= (pick_to ? lacking(best_plans) : before)) continue;
                    pick_to = to;
                    best_plans = std::move(trial);
                    best_assigned = std::move(trial_assigned);
                    best_shares = std::move(trial_shares);
                    best_stitch = std::move(stitch);
                }
                if (!pick_to) continue;
                std::string share_desc;
                for (std::size_t idx = 0; idx < best_assigned[tight].size(); ++idx) {
                    const std::size_t sh = best_assigned[tight][idx];
                    share_desc += (idx == 0 ? "" : " + ") + layer_names[sh] + " (" + std::to_string(best_shares[{tight, layers[sh]}]) + ")";
                }
                st.splits += "  " + board.nets[static_cast<std::size_t>(tight)].name + " split across " + share_desc + ": copper short by " + std::to_string(layout::to_mm(before)) +
                             " mm in all before, " + std::to_string(layout::to_mm(lacking(best_plans))) + " mm after, with " + std::to_string(best_stitch.stitches.size()) + " stitching vias\n";
                st.assigned = std::move(best_assigned);
                st.rail_shares = std::move(best_shares);
                st.plans = std::move(best_plans);
                st.stitches = std::move(best_stitch.stitches);
                st.extra_drops = std::move(best_stitch.extra_drops);
                st.stitch_fresh = true;
                if (lacking(st.plans) == 0) break;
                if (st.assigned[tight].size() < shares) tried_split.erase(tight);
            }
        }
        return st;
    };
    SplitState split_state = run_splits(given, std::move(plans));
    if (!out.moves.empty() && lacking(split_state.plans) > 0) {
        SplitState fallback = run_splits(initial_given, initial_plans);
        const Nm cur_lack = lacking(split_state.plans);
        const Nm fb_lack = lacking(fallback.plans);
        const std::size_t cur_seated = seated_nets(split_state.plans);
        const std::size_t fb_seated = seated_nets(fallback.plans);
        if (fb_lack < cur_lack || (fb_lack == cur_lack && fb_seated > cur_seated)) {
            split_state = std::move(fallback);
            out.moves.clear();
        }
    }
    plans = std::move(split_state.plans);
    assigned = std::move(split_state.assigned);
    rail_shares = std::move(split_state.rail_shares);
    out.stitches = std::move(split_state.stitches);
    out.extra_drops = std::move(split_state.extra_drops);
    out.splits = std::move(split_state.splits);
    bool stitch_fresh = split_state.stitch_fresh;
    const bool ran_final_relief = shares > 1 && variant.relief && !trial_relief;
    if (ran_final_relief) {
        for (std::size_t share = 0; share < shares; ++share) plans[share] = planned_multi(assigned, share, plans, true, rail_shares);
        stitch_fresh = false;
    }
    const std::map<int, std::vector<std::size_t>> final_splits = split_layers_of(assigned);
    if (!final_splits.empty() && !stitch_fresh) {
        SplitStitch final_stitch = stitch_split_rails(board, plans, final_splits, rail_shares, rules);
        apply_stack_findings(plans, assigned, rail_shares, final_splits, final_stitch);
        out.stitches = std::move(final_stitch.stitches);
        out.extra_drops = std::move(final_stitch.extra_drops);
    }
    return out;
}

std::string drop_summary(const Board& board, const std::vector<PinDrop>& drops) {
    std::ostringstream out;
    out << std::fixed << std::setprecision(3);
    out << "PLANNED PIN DROPS: " << drops.size()
        << " pins whose vias, dropped beside the pad, would leave their pour too narrow or could not land on it at all take their current along outer copper sized for it to vias "
           "within the width that current needs of the pad, where the pour has more room; the router keeps this copper as it is, and the plan above is measured from these vias\n";
    for (const PinDrop& drop : drops) {
        const Point first = drop.vias.front(), last = drop.vias.back();
        const double across = static_cast<double>(last.x - drop.from.x), down = static_cast<double>(last.y - drop.from.y);
        out << "  " << drop.pin << " (" << board.nets.at(static_cast<std::size_t>(drop.net)).name << "): " << drop.vias.size() << " vias from " << layout::to_mm(first.x) << ", "
            << layout::to_mm(first.y) << " along " << layout::to_mm(static_cast<Nm>(std::llround(std::hypot(across, down)))) << " mm of " << board.rules.layers.at(drop.face).name << " copper "
            << layout::to_mm(drop.width) << " mm wide; when chosen, " << layout::to_mm(drop.has) << " mm of the power layer around them where " << layout::to_mm(drop.needs) << " mm is needed\n";
    }
    return out.str();
}

std::string narrow_rails(const Board& board, const LaidPower& laid) {
    std::ostringstream out;
    out << std::fixed << std::setprecision(3);
    for (const PowerPlan& plan : laid.plans)
        for (const RailReport& rail : plan.rails)
            if (rail.needed > 0)
                out << (out.tellp() > 0 ? "; " : "") << board.nets[static_cast<std::size_t>(rail.net)].name << " on " << board.rules.layers[plan.layer].name << " " << layout::to_mm(rail.corridor)
                    << " mm where " << layout::to_mm(rail.needed) << " mm is needed at " << layout::to_mm(rail.weakest.x) << ", " << layout::to_mm(rail.weakest.y);
    return out.str();
}

std::string planned_text(const std::string& board_text, const Board& board, const LaidPower& laid, bool with_drops = true) {
    std::string text = board_text;
    std::vector<PinDrop> drops;
    for (const PowerPlan& plan : laid.plans) {
        if (!plan.regions.empty() || !plan.voids.empty()) text = with_regions(text, board, plan);
        drops.insert(drops.end(), plan.drops.begin(), plan.drops.end());
    }
    drops.insert(drops.end(), laid.extra_drops.begin(), laid.extra_drops.end());
    if (with_drops && !drops.empty()) text = copper_into(text, board, drop_items(board, drops), dropped_family);
    if (with_drops && !laid.stitches.empty()) text = copper_into(text, board, laid.stitches, stitched_family);
    return text;
}

std::string unready_text(const Readiness& ready) {
    std::ostringstream out;
    for (const SplitPair& pair : ready.split)
        if (pair.hard()) out << (out.tellp() > 0 ? "; " : "") << "pair " << pair.pair << " split on " << pair.part;
    for (const ShutPad& shut : ready.shut) {
        std::vector<std::string> planned;
        for (const std::string& blocker : shut.blockers)
            if (blocker.find(planned_track) != std::string::npos || blocker.find(planned_sense) != std::string::npos || blocker.find(planned_drop) != std::string::npos ||
                blocker.find(planned_stitch) != std::string::npos)
                planned.push_back(blocker);
        out << (out.tellp() > 0 ? "; " : "") << shut.pin << " on " << shut.net << " shut in";
        for (std::size_t index = 0; index < planned.size(); ++index) out << (index == 0 ? " by " : ", ") << planned[index];
        if (planned.empty()) out << " with no planned copper among what it meets";
    }
    out << "; a pin shut in by planned copper needs exit room beside it in the layout";
    return out.str();
}

}

RailPours pour_rails(const std::string& board_text, const JsonNode& project, const std::vector<std::string>& layer_names, const std::string& rail_class, const RunSetup& setup, std::size_t power_seeds, std::size_t threads) {
    return pour_rails(board_text, project, layer_names, rail_class, setup, power_seeds, threads, PourOptions{});
}

RailPours pour_rails(const std::string& board_text, const JsonNode& project, const std::vector<std::string>& layer_names, const std::string& rail_class, const RunSetup& setup, std::size_t power_seeds, std::size_t threads, const PourOptions& options) {
    if (threads == 0) throw RouteError("route: at least one thread must plan the power seeds");
    if (layer_names.empty()) throw RouteError("route: no power layer is named");
    const PlanRules rules = pour_rules(board_text, setup.pad_vias);
    if (power_seeds == 0) throw RouteError("route: at least one power seed must be planned");
    Board board = board_from_pcb(sexpr_loads(board_text), project);
    state_currents(board, setup.pin_current);
    state_taps(board, setup.taps);
    const World world(board);
    std::vector<std::size_t> layers;
    for (const std::string& name : layer_names) {
        std::size_t layer = board.rules.layers.size();
        for (std::size_t index = 0; index < board.rules.layers.size(); ++index)
            if (board.rules.layers[index].name == name) layer = index;
        if (layer == board.rules.layers.size()) throw RouteError("route: the board has no copper layer named " + name);
        layers.push_back(layer);
    }
    const std::map<int, TrackedRail> tracked = left_to_tracks(board, rail_class, layers);
    const CheckReport bare_check = verify(loaded_board(board_text, project, setup), {});
    const Nm cell = static_cast<Nm>(constants::power_cell.value);
    struct Sweep {
        std::vector<PowerVariant> variants;
        std::vector<LaidPower> laid;
        std::vector<std::string> planned;
        std::vector<TrackLaying> tracks;
        std::vector<std::optional<Readiness>> ready;
        std::vector<double> planning, judging;
        std::vector<std::string> faults;
        std::map<int, TrackedRail> off;
        std::map<int, MovedRail> moved;
        std::map<int, std::string> poured;
        std::optional<TrackLaying> bare;
        PowerSeedChoice choice;
    };
    std::vector<Sweep> sweeps;
    std::map<int, MovedRail> moved;
    std::map<int, std::string> poured;
    const auto find_board_net = [&](const std::string& name) -> int {
        for (std::size_t index = 0; index < board.nets.size(); ++index)
            if (board.nets[index].name == name) return static_cast<int>(index);
        throw RouteError("route: the board has no net named " + name);
    };
    for (const std::string& name : options.force_poured) {
        const int net = find_board_net(name);
        poured.emplace(net, "forced to pour");
    }
    if (!options.force_moved.empty()) {
        const std::map<int, TrackedRail> heaviest = heaviest_rail_currents(board, rail_class);
        const std::size_t layer = layers.front();
        const std::size_t last_layer = board.rules.layers.size() - 1;
        const bool inner = layer > 0 && layer < last_layer;
        for (const std::string& name : options.force_moved) {
            const int net = find_board_net(name);
            if (poured.count(net) != 0) throw RouteError("route: net " + name + " cannot be both moved and poured");
            if (tracked.count(net) != 0) continue;
            TrackedRail sized{"forced to outer copper", 0.0, 0, 0};
            if (const auto found = heaviest.find(net); found != heaviest.end()) sized = found->second;
            sized.pour = sized.amps > 0.0 ? width_for(sized.amps, board.rules.layers[layer].copper, inner)
                                          : board.rules.classes[board.nets[static_cast<std::size_t>(net)].net_class].track;
            sized.track = outer_track(board, net, sized.amps);
            moved.emplace(net, MovedRail{sized, layer, 0, sized.pour});
        }
    }
    const auto named = [&](int net) { return board.nets[static_cast<std::size_t>(net)].name; };
    const auto compute_off = [&] {
        std::map<int, TrackedRail> next_off;
        for (const auto& [net, rail] : tracked)
            if (poured.count(net) == 0) next_off.emplace(net, rail);
        for (const auto& [net, rail] : moved) next_off.emplace(net, rail.rail);
        return next_off;
    };
    const auto populate_rail_lists = [&](RailPours& dst, const std::map<int, MovedRail>& m, const std::map<int, std::string>& p, const std::map<int, TrackedRail>& o) {
        dst.tracked_rails.clear();
        dst.moved_rails.clear();
        dst.poured_rails.clear();
        dst.off_rails.clear();
        for (const auto& [net, rail] : tracked) {
            (void)rail;
            dst.tracked_rails.push_back(named(net));
        }
        for (const auto& [net, rail] : m) {
            (void)rail;
            dst.moved_rails.push_back(named(net));
        }
        for (const auto& [net, why] : p) {
            (void)why;
            dst.poured_rails.push_back(named(net));
        }
        for (const auto& [net, rail] : o) {
            (void)rail;
            dst.off_rails.push_back(named(net));
        }
    };
    std::optional<PreSensed> bare_sensed;
    const auto get_bare_sensed = [&]() -> const PreSensed* {
        if (!bare_sensed) bare_sensed.emplace(build_pre_sensed(board_text, project, setup));
        return &*bare_sensed;
    };
    const auto bare_started = std::chrono::steady_clock::now();
    for (;;) {
        const std::map<int, TrackedRail> off = compute_off();
        std::set<int> leading;
        const TrackLaying bare = off.empty() && setup.taps.empty() ? TrackLaying{} : laid_in_order(board_text, board, project, setup, off, leading, get_bare_sensed());
        if (bare.refused == no_net) break;
        const std::string named_net = board.nets[static_cast<std::size_t>(bare.refused)].name;
        if ((tracked.count(bare.refused) != 0 || moved.count(bare.refused) != 0) && poured.count(bare.refused) == 0) {
            moved.erase(bare.refused);
            poured.emplace(bare.refused, "even on the board before any power plan: " + bare.why);
            continue;
        }
        RailPours out{board_text, {}, false, 0, 0, power_seeds, 0, {}, {}};
        out.outcome = "POWER SEEDS: FAILED before any power seed was planned: the " + std::string(bare.sensed.count(bare.refused) != 0 ? "sense tracks of " : "copper of ") + named_net +
                      " cannot be laid even on the board before any power plan, so no power seed can lay it: " + bare.why;
        std::ostringstream text;
        text << std::fixed << std::setprecision(1);
        text << out.outcome << "\nLAID BEFORE ANY POWER PLAN: the rails left to tracks and every sense track, laid on the board as it was handed to the planner, with no pour and no pin drop, which every power seed only adds copper to\n";
        std::ostringstream spent;
        spent << std::fixed << std::setprecision(1) << std::chrono::duration<double>(std::chrono::steady_clock::now() - bare_started).count() << " s laying before any power plan\n";
        out.timing = spent.str();
        for (const auto& [net, why] : poured) text << "  " << board.nets[static_cast<std::size_t>(net)].name << ": given a pour, as its tracks cannot be laid " << why << "\n";
        text << "  " << named_net << ": " << bare.why << "\n";
        for (const std::string& name : layer_names) text << "POWER LAYER " << name << ": not planned, as no power seed can lay the copper above\n";
        out.report = text.str();
        populate_rail_lists(out, moved, poured, off);
        return out;
    }
    if (options.bare_check_only) {
        const std::map<int, TrackedRail> off_now = compute_off();
        RailPours out{board_text, {}, true, 0, 0, power_seeds, 0, {}, {}};
        out.outcome = "POWER SEEDS: bare pre-check passed (" + std::to_string(off_now.size()) + " off-plane rail(s))";
        out.report = out.outcome + "\n";
        std::ostringstream spent;
        spent << std::fixed << std::setprecision(1) << std::chrono::duration<double>(std::chrono::steady_clock::now() - bare_started).count() << " s laying before any power plan\n";
        out.timing = spent.str();
        populate_rail_lists(out, moved, poured, off_now);
        return out;
    }
    std::set<int> bare_checked;
    for (const auto& [net, rail] : compute_off()) bare_checked.insert(net);
    std::set<int> bare_solo_ok = bare_checked;
    SharedPlanMemo shared_plan_memo;
    std::mutex log_mutex;
    const auto log_line = [&](const std::string& msg) {
        std::ostringstream out_line;
        out_line << msg << "\n";
        std::lock_guard<std::mutex> lock(log_mutex);
        std::cerr << out_line.str() << std::flush;
    };
    std::optional<PowerSite> cached_site;
    std::set<int> cached_nets;
    const auto same_off_nets = [](const std::map<int, TrackedRail>& a, const std::map<int, TrackedRail>& b) {
        if (a.size() != b.size()) return false;
        auto ia = a.begin(), ib = b.begin();
        for (; ia != a.end(); ++ia, ++ib)
            if (ia->first != ib->first) return false;
        return true;
    };
    std::vector<std::uint64_t> seed_list;
    if (options.single_seed) {
        seed_list.push_back(*options.single_seed);
    } else {
        seed_list.reserve(power_seeds);
        for (std::size_t seed = 0; seed < power_seeds; ++seed) seed_list.push_back(static_cast<std::uint64_t>(seed));
    }
    const std::size_t seed_count = seed_list.size();
    for (;;) {
        const std::map<int, TrackedRail> off = compute_off();
        const std::size_t sweep_index = sweeps.size();
        {
            std::ostringstream line;
            line << "[pour_rails] sweep " << sweep_index << ": off=" << off.size()
                 << " moved=" << moved.size() << " poured=" << poured.size();
            log_line(line.str());
        }
        std::vector<int> unchecked;
        for (const auto& entry : off)
            if (bare_checked.count(entry.first) == 0) unchecked.push_back(entry.first);
        const bool has_unchecked = !unchecked.empty();
        if (sweep_index > 0 && has_unchecked) {
            std::optional<TrackLaying> pre_bare_opt;
            if (off.size() > 1) {
                for (const auto& [net, rail] : off) {
                    if (bare_solo_ok.count(net) != 0) continue;
                    const auto solo_at = std::chrono::steady_clock::now();
                    std::set<int> solo_leading;
                    const std::map<int, TrackedRail> solo_off{{net, rail}};
                    TrackLaying solo = laid_in_order(board_text, board, project, setup, solo_off, solo_leading, get_bare_sensed());
                    const double solo_dt = std::chrono::duration<double>(std::chrono::steady_clock::now() - solo_at).count();
                    if (solo.refused != no_net) {
                        std::ostringstream line;
                        line << std::fixed << std::setprecision(1)
                             << "[pour_rails] sweep " << sweep_index << " bare solo pre-check: REFUSED "
                             << board.nets[static_cast<std::size_t>(solo.refused)].name
                             << " (" << solo_dt << "s)";
                        log_line(line.str());
                        pre_bare_opt = std::move(solo);
                        break;
                    }
                    bare_solo_ok.insert(net);
                }
            }
            if (!pre_bare_opt) {
                const auto pre_bare_at = std::chrono::steady_clock::now();
                std::set<int> leading;
                pre_bare_opt = laid_in_order(board_text, board, project, setup, off, leading, get_bare_sensed());
                const double pre_bare_dt = std::chrono::duration<double>(std::chrono::steady_clock::now() - pre_bare_at).count();
                std::ostringstream line;
                line << std::fixed << std::setprecision(1)
                     << "[pour_rails] sweep " << sweep_index << " bare pre-check: "
                     << (pre_bare_opt->refused == no_net ? std::string("OK") : "REFUSED " + board.nets[static_cast<std::size_t>(pre_bare_opt->refused)].name)
                     << " (" << pre_bare_dt << "s)";
                log_line(line.str());
            }
            const TrackLaying& pre_bare = *pre_bare_opt;
            if (pre_bare.refused != no_net) {
                int culprit = pre_bare.refused;
                if (unchecked.size() == 1 && moved.count(unchecked.front()) != 0) culprit = unchecked.front();
                if (culprit != no_net && (tracked.count(culprit) != 0 || moved.count(culprit) != 0) && poured.count(culprit) == 0) {
                    moved.erase(culprit);
                    const std::string reason =
                        culprit == pre_bare.refused
                            ? "even on the board before any power plan: " + pre_bare.why
                            : "even on the board before any power plan: conflicts with " + named(pre_bare.refused) + " (" + pre_bare.why + ")";
                    poured.emplace(culprit, reason);
                    const std::map<int, TrackedRail> updated_off = compute_off();
                    if (!sweeps.empty() && same_off_nets(updated_off, sweeps.back().off)) {
                        std::set<int> poured_nets;
                        for (const auto& entry : poured) poured_nets.insert(entry.first);
                        const Sweep& prev = sweeps.back();
                        const std::optional<std::pair<int, MovedRail>> more =
                            moved_to_tracks(board, rail_class, prev.laid[prev.choice.kept].plans, sweeps.size() - 1, poured_nets);
                        {
                            std::ostringstream line;
                            line << "[pour_rails] sweep " << sweep_index << " reuses sweep " << (sweeps.size() - 1)
                                 << " plan (same off=" << updated_off.size() << "): "
                                 << (more ? "next donor " + named(more->first) : std::string("no further donor"));
                            log_line(line.str());
                        }
                        if (!more || !moved.insert(*more).second) break;
                    }
                    continue;
                }
            }
            if (pre_bare.refused == no_net) {
                for (const auto& [net, rail] : off) {
                    bare_checked.insert(net);
                    bare_solo_ok.insert(net);
                }
            }
        }
        std::vector<int> nets;
        for (const auto& entry : rail_pins(board, rail_class, off)) nets.push_back(entry.first);
        const bool stale = !cached_site || std::any_of(nets.begin(), nets.end(), [&](int net) { return cached_nets.count(net) == 0; });
        if (stale) {
            std::map<std::size_t, std::shared_ptr<const LayerSurvey>> prev_surveys;
            if (cached_site) prev_surveys = std::move(cached_site->surveys);
            for (const int net : nets) cached_nets.insert(net);
            const std::vector<int> all_nets(cached_nets.begin(), cached_nets.end());
            cached_site.emplace(power_site(world, all_nets, cell, rules, prev_surveys.empty() ? layers : std::vector<std::size_t>{}));
            if (!prev_surveys.empty()) cached_site->surveys = std::move(prev_surveys);
        }
        const PowerSite& site = *cached_site;
        sweeps.emplace_back();
        Sweep& sweep = sweeps.back();
        sweep.off = off;
        sweep.moved = moved;
        sweep.poured = poured;
        struct SeedRun {
            PowerVariant variant;
            LaidPower laid;
            std::string planned;
            TrackLaying tracks;
            std::optional<Readiness> ready;
            PowerSeedTrial trial;
            double planning = 0, judging = 0;
            std::string fault;
        };
        const std::size_t inner_workers = std::max<std::size_t>(1, threads / std::min<std::size_t>(threads, std::max<std::size_t>(1, seed_count)));
        const std::size_t ready_workers = std::max<std::size_t>(1, threads);
        const auto plan_seed = [&](std::uint64_t seed) {
            SeedRun run;
            run.variant = power_variant(seed);
            const World own(board);
            const auto planned_at = std::chrono::steady_clock::now();
            run.laid = lay_power(board, own, site, layers, layer_names, rail_class, run.variant, rules, off, inner_workers, &shared_plan_memo);
            run.planning = std::chrono::duration<double>(std::chrono::steady_clock::now() - planned_at).count();
            run.trial = PowerSeedTrial{seed, true, 0};
            for (const PowerPlan& plan : run.laid.plans) {
                run.trial.ample = run.trial.ample && plan.ample();
                run.trial.missing += missing_copper(plan);
            }
            run.planned = planned_text(board_text, board, run.laid);
            run.fault = own_fault(bare_check, run.planned, project, setup);
            if (!run.fault.empty()) run.trial.held = false;
            {
                std::ostringstream line;
                line << std::fixed << std::setprecision(1)
                     << "[pour_rails] sweep " << sweep_index << " seed " << seed
                     << ": lay_power done (missing=" << layout::to_mm(run.trial.missing)
                     << " mm, ample=" << (run.trial.ample ? 1 : 0) << ", " << run.planning << "s)";
                log_line(line.str());
            }
            return run;
        };
        std::vector<SeedRun> runs(seed_count);
        const std::size_t stage1_workers = std::min<std::size_t>(threads, seed_count);
        if (stage1_workers <= 1) {
            for (std::size_t idx = 0; idx < seed_count; ++idx) runs[idx] = plan_seed(seed_list[idx]);
        } else {
            std::atomic<std::size_t> next_seed{0};
            std::vector<std::future<void>> workers;
            workers.reserve(stage1_workers);
            for (std::size_t w = 0; w < stage1_workers; ++w) {
                workers.push_back(std::async(std::launch::async, [&] {
                    for (;;) {
                        const std::size_t idx = next_seed.fetch_add(1);
                        if (idx >= seed_count) break;
                        runs[idx] = plan_seed(seed_list[idx]);
                    }
                }));
            }
            for (std::future<void>& worker : workers) worker.get();
        }
        const auto judge_seed = [&](SeedRun& run) {
            if (!run.trial.ample || !run.fault.empty()) return;
            if (options.stop_after_pour) {
                run.trial.held = run.fault.empty();
                return;
            }
            const std::uint64_t seed = run.trial.seed;
            const std::string base_planned = run.planned;
            {
                std::ostringstream line;
                line << "[pour_rails] sweep " << sweep_index << " seed " << seed << ": lay_tracks start";
                log_line(line.str());
            }
            run.tracks = lay_tracks(run.planned, project, setup, off);
            run.tracks.tried = true;
            run.trial.held = run.tracks.refused == no_net;
            {
                std::ostringstream line;
                line << std::fixed << std::setprecision(1)
                     << "[pour_rails] sweep " << sweep_index << " seed " << seed << ": lay_tracks "
                     << (run.tracks.refused == no_net
                             ? std::string("OK")
                             : "REFUSED " + board.nets[static_cast<std::size_t>(run.tracks.refused)].name +
                                   (run.tracks.why.empty() ? std::string() : " [" + run.tracks.why + "]"))
                     << " (" << run.tracks.seconds << "s)";
                log_line(line.str());
            }
            if (!run.trial.held) return;
            if (!run.tracks.copper.empty()) run.planned = copper_into(run.planned, board, run.tracks.copper, planned_family);
            if (!run.tracks.sense.empty()) run.planned = copper_into(run.planned, board, run.tracks.sense, sensed_family);
            run.fault = own_fault(bare_check, run.planned, project, setup);
            if (!run.fault.empty()) {
                run.trial.held = false;
                return;
            }
            if (options.skip_route_ready) return;
            {
                std::ostringstream line;
                line << "[pour_rails] sweep " << sweep_index << " seed " << seed << ": route_ready round 0 start";
                log_line(line.str());
            }
            const auto judged_at = std::chrono::steady_clock::now();
            RunSetup ready_setup = setup;
            ready_setup.progress = [&](const std::string& msg) {
                const double dt = std::chrono::duration<double>(std::chrono::steady_clock::now() - judged_at).count();
                std::ostringstream line;
                line << std::fixed << std::setprecision(1)
                     << "[pour_rails] sweep " << sweep_index << " seed " << seed << " rr0 +" << dt << "s: " << msg;
                log_line(line.str());
            };
            run.ready = route_ready(run.planned, project, ready_setup, ready_workers);
            run.judging = std::chrono::duration<double>(std::chrono::steady_clock::now() - judged_at).count();
            run.trial.held = run.ready->ready();
            {
                std::ostringstream line;
                line << std::fixed << std::setprecision(1)
                     << "[pour_rails] sweep " << sweep_index << " seed " << seed << ": route_ready round 0 "
                     << (run.ready->ready() ? std::string("PASS") : "FAIL(" + std::to_string(run.ready->findings()) + ")")
                     << " (" << run.judging << "s, pairs=" << run.ready->pairs_seconds << "s, ways=" << run.ready->ways_seconds << "s)";
                log_line(line.str());
            }
            if (!run.ready->ready() &&
                std::none_of(run.ready->split.begin(), run.ready->split.end(), [](const SplitPair& pair) { return pair.hard(); }) &&
                !run.ready->shut.empty() &&
                (!run.tracks.copper.empty() || !run.tracks.sense.empty())) {
                const Board base_board = loaded_board(base_planned, project, setup);
                std::vector<Item> base_held = run.tracks.held;
                RunSetup stub_setup = setup;
                stub_setup.stop_after = RouteStage::stubs;
                stub_setup.passes = 0;
                stub_setup.tidy = false;
                stub_setup.progress = {};
                std::optional<World> witness_world;
                const auto reset_witness_world = [&](const std::vector<Item>& rail_items, const std::vector<Item>& sense_items) {
                    witness_world.emplace(base_board);
                    route_all(*witness_world, stub_setup);
                    for (const Item& item : rail_items)
                        if (!witness_world->conflict(item)) witness_world->add(item);
                    for (const Item& item : sense_items)
                        if (!witness_world->conflict(item)) witness_world->add(item);
                };
                reset_witness_world(base_held, {});
                const auto distinct_pad_owners = [&](const std::string& net_name) {
                    int target = no_net;
                    for (std::size_t index = 0; index < base_board.nets.size(); ++index)
                        if (base_board.nets[index].name == net_name) {
                            target = static_cast<int>(index);
                            break;
                        }
                    if (target == no_net) return std::size_t{0};
                    std::set<std::string> owners;
                    for (const Item& item : base_board.fixed)
                        if (item.kind == ItemKind::pad && item.net == target && base_board.taps.count(item.owner) == 0) owners.insert(item.owner);
                    return owners.size();
                };
                const auto anchors_for = [&](const ShutPad& shut, const std::vector<Item>& witness) -> std::vector<Box> {
                    int target = no_net;
                    for (std::size_t index = 0; index < base_board.nets.size(); ++index)
                        if (base_board.nets[index].name == shut.net) {
                            target = static_cast<int>(index);
                            break;
                        }
                    std::optional<Box> anchor;
                    for (const Item& item : base_board.fixed) {
                        if (item.kind != ItemKind::pad || item.owner != shut.pin) continue;
                        if (target != no_net && item.net != target) continue;
                        const Box bound = item.shape.bound();
                        anchor = anchor ? layout::united(*anchor, bound) : bound;
                    }
                    std::vector<Box> anchors;
                    if (anchor) anchors.push_back(*anchor);
                    if (shut.apart && target != no_net && !witness.empty()) {
                        std::vector<Box> touched;
                        std::optional<Box> nearest_box;
                        double nearest_dist = std::numeric_limits<double>::max();
                        const auto center_of = [](const Box& b) -> Point { return {(b.x0 + b.x1) / 2, (b.y0 + b.y1) / 2}; };
                        const Point tail = center_of(witness.back().shape.bound());
                        for (const Item& item : base_board.fixed) {
                            if (item.kind != ItemKind::pad || item.net != target || item.owner == shut.pin || base_board.taps.count(item.owner) != 0) continue;
                            const Box bound = item.shape.bound();
                            const bool touches_witness = std::any_of(witness.begin(), witness.end(), [&](const Item& w) {
                                return item.first <= w.last && w.first <= item.last && touching(item.shape, w.shape);
                            });
                            if (touches_witness) {
                                touched.push_back(bound);
                            } else if (touched.empty()) {
                                const double dist = length_of(center_of(bound), tail);
                                if (dist < nearest_dist) {
                                    nearest_dist = dist;
                                    nearest_box = bound;
                                }
                            }
                        }
                        if (!touched.empty())
                            anchors.insert(anchors.end(), touched.begin(), touched.end());
                        else if (nearest_box)
                            anchors.push_back(*nearest_box);
                    }
                    if (anchors.empty() && !witness.empty()) anchors.push_back(witness.front().shape.bound());
                    return anchors;
                };
                const Nm reach = static_cast<Nm>(constants::keep_reach.value);
                const Nm exit_reach = static_cast<Nm>(constants::witness_exit_reach.value);
                const Nm via_reach = static_cast<Nm>(constants::witness_exit_via_reach.value);
                const Nm tight_reach = static_cast<Nm>(constants::witness_exit_tight_reach.value);
                const auto local_corridor = [&](const std::vector<Item>& group, const std::vector<Box>& anchors) {
                    std::vector<Item> kept;
                    for (const Item& item : group) {
                        const Box ib = item.shape.bound();
                        const bool near = std::any_of(anchors.begin(), anchors.end(), [&](const Box& anchor) {
                            return layout::overlaps(ib, layout::grown(anchor, reach));
                        });
                        if (near) kept.push_back(item);
                    }
                    if (kept.empty() && !group.empty()) kept.push_back(group.front());
                    return kept;
                };
                const auto exit_prefix = [&](const std::vector<Item>& group, const Box& pad_box, Nm prefix_reach, Nm prefix_via_reach) {
                    if (group.empty()) return std::vector<Item>{};
                    const Box seed_box = layout::grown(pad_box, static_cast<Nm>(constants::stub_step.value));
                    const Box reach_box = layout::grown(pad_box, prefix_reach);
                    const Box via_box = layout::grown(pad_box, prefix_via_reach);
                    const Shape pad_rect = rectangle(pad_box);
                    const Point pad_center{(pad_box.x0 + pad_box.x1) / 2, (pad_box.y0 + pad_box.y1) / 2};
                    const double reach_d = static_cast<double>(prefix_reach);
                    const auto in_box = [](Point p, const Box& box) {
                        return p.x >= box.x0 && p.x <= box.x1 && p.y >= box.y0 && p.y <= box.y1;
                    };
                    const auto try_track = [&](const Item& item) -> std::optional<Item> {
                        if (item.shape.count < 2) {
                            if (in_box(item.shape.core[0], reach_box)) return item;
                            return std::nullopt;
                        }
                        const Point p0 = item.shape.core[0];
                        const Point p1 = item.shape.core[1];
                        const Point mid{(p0.x + p1.x) / 2, (p0.y + p1.y) / 2};
                        const double d0 = length_of(p0, pad_center);
                        const double d1 = length_of(p1, pad_center);
                        const bool zero_first = d0 <= d1;
                        const Point near_pt = zero_first ? p0 : p1;
                        const Point far_pt = zero_first ? p1 : p0;
                        if (!in_box(mid, reach_box) && !in_box(near_pt, reach_box)) return std::nullopt;
                        const double near_d = zero_first ? d0 : d1;
                        const double far_d = zero_first ? d1 : d0;
                        if (in_box(near_pt, reach_box) && near_d < reach_d && far_d > reach_d) {
                            const double dx = static_cast<double>(far_pt.x - near_pt.x);
                            const double dy = static_cast<double>(far_pt.y - near_pt.y);
                            const double ax = static_cast<double>(near_pt.x - pad_center.x);
                            const double ay = static_cast<double>(near_pt.y - pad_center.y);
                            const double a = dx * dx + dy * dy;
                            const double b = 2.0 * (ax * dx + ay * dy);
                            const double c = ax * ax + ay * ay - reach_d * reach_d;
                            const double disc = b * b - 4.0 * a * c;
                            if (a > 0.0 && disc >= 0.0) {
                                const double t = (-b + std::sqrt(disc)) / (2.0 * a);
                                if (t > 0.0 && t < 1.0) {
                                    const Point clipped_far{
                                        near_pt.x + static_cast<Nm>(std::llround(t * dx)),
                                        near_pt.y + static_cast<Nm>(std::llround(t * dy))};
                                    if (clipped_far != near_pt) {
                                        Item clipped = item;
                                        clipped.shape = zero_first
                                            ? capsule(p0, clipped_far, item.shape.radius)
                                            : capsule(clipped_far, p1, item.shape.radius);
                                        return clipped;
                                    }
                                }
                            }
                        }
                        return item;
                    };
                    std::vector<char> visited(group.size(), 0);
                    std::vector<std::size_t> queue;
                    std::vector<Item> kept;
                    const auto accept = [&](std::size_t idx) {
                        const Item& item = group[idx];
                        if (item.kind == ItemKind::via) {
                            if (layout::overlaps(item.shape.bound(), via_box)) {
                                visited[idx] = 1;
                                kept.push_back(item);
                            }
                            return;
                        }
                        if (const std::optional<Item> kept_item = try_track(item)) {
                            visited[idx] = 1;
                            kept.push_back(*kept_item);
                            queue.push_back(idx);
                        }
                    };
                    for (std::size_t idx = 0; idx < group.size(); ++idx) {
                        const Item& item = group[idx];
                        if (touching(item.shape, pad_rect) || layout::overlaps(item.shape.bound(), seed_box)) accept(idx);
                    }
                    for (std::size_t head = 0; head < queue.size(); ++head) {
                        const Item& cur = group[queue[head]];
                        for (std::size_t next = 0; next < group.size(); ++next) {
                            if (visited[next]) continue;
                            const Item& cand = group[next];
                            if (cur.first <= cand.last && cand.first <= cur.last && touching(cur.shape, cand.shape)) accept(next);
                        }
                    }
                    return kept;
                };
                const auto is_sense_only = [](const ShutPad& shut) {
                    if (shut.blockers.empty()) return false;
                    bool has_sense = false;
                    for (const std::string& blocker : shut.blockers) {
                        if (blocker.find(planned_track) != std::string::npos) return false;
                        if (blocker.find(planned_sense) != std::string::npos) has_sense = true;
                    }
                    return has_sense;
                };
                const auto same_items = [](const std::vector<Item>& a, const std::vector<Item>& b) {
                    if (a.size() != b.size()) return false;
                    for (std::size_t i = 0; i < a.size(); ++i) {
                        if (a[i].kind != b[i].kind || a[i].net != b[i].net || a[i].first != b[i].first ||
                            a[i].last != b[i].last || a[i].shape.count != b[i].shape.count ||
                            a[i].shape.radius != b[i].shape.radius)
                            return false;
                        for (std::size_t c = 0; c < a[i].shape.count; ++c)
                            if (a[i].shape.core[c] != b[i].shape.core[c]) return false;
                    }
                    return true;
                };
                struct WitnessGroup {
                    std::vector<Item> items;
                    std::vector<Box> anchors;
                    bool apart = false;
                    bool sense_only = false;
                };
                const auto trim_group = [&](const WitnessGroup& group, Nm non_apart_reach) {
                    if (!group.apart && !group.items.empty()) {
                        const Box pad_box = !group.anchors.empty() ? group.anchors.front() : group.items.front().shape.bound();
                        std::vector<Item> kept = exit_prefix(group.items, pad_box, non_apart_reach, via_reach);
                        if (!kept.empty()) return kept;
                    }
                    return local_corridor(group.items, group.anchors);
                };
                const auto log_shut_details = [&](std::size_t round_num, const std::string& phase, const Readiness& report) {
                    for (const ShutPad& shut : report.shut) {
                        std::ostringstream detail;
                        detail << "[pour_rails] sweep " << sweep_index << " seed " << seed
                               << " " << phase << " round " << round_num << " shut: pin=" << shut.pin
                               << " net=" << shut.net << " apart=" << (shut.apart ? 1 : 0) << " blockers=[";
                        for (std::size_t b = 0; b < shut.blockers.size(); ++b) {
                            if (b > 0) detail << ", ";
                            detail << shut.blockers[b];
                        }
                        detail << "]";
                        log_line(detail.str());
                    }
                };
                std::vector<Item> held_rail_corridors = base_held;
                std::vector<Item> held_sense_corridors;
                std::vector<WitnessGroup> witness_groups;
                std::set<std::string> held_nets;
                std::set<std::pair<std::string, std::string>> held_pins;
                const auto rebuild_held = [&] {
                    held_rail_corridors = base_held;
                    held_sense_corridors.clear();
                    for (const WitnessGroup& group : witness_groups) {
                        std::vector<Item>& dst = group.sense_only ? held_sense_corridors : held_rail_corridors;
                        dst.insert(dst.end(), group.items.begin(), group.items.end());
                    }
                    reset_witness_world(held_rail_corridors, held_sense_corridors);
                };
                Readiness cur_ready = *run.ready;
                bool tried_bare_fallback = false;
                const std::size_t limit = static_cast<std::size_t>(constants::drop_hold_rounds.value);
                for (std::size_t round = 0; round < limit; ++round) {
                    std::size_t added_count = 0;
                    for (const ShutPad& shut : cur_ready.shut) {
                        if (held_pins.count({shut.net, shut.pin}) != 0) continue;
                        if (base_board.taps.count(shut.pin) == 0 && held_nets.count(shut.net) != 0 && distinct_pad_owners(shut.net) <= 2) continue;
                        const std::vector<Item>* prefer_avoid = shut.apart && !run.tracks.copper.empty() ? &run.tracks.copper : nullptr;
                        std::vector<Item> witness = shut_corridor_witness(base_board, *witness_world, setup, shut, prefer_avoid);
                        if (witness.empty()) continue;
                        const std::vector<Box> anchors = anchors_for(shut, witness);
                        std::vector<Item> compact;
                        if (!shut.apart) {
                            const Box pad_box = !anchors.empty() ? anchors.front() : witness.front().shape.bound();
                            compact = exit_prefix(witness, pad_box, exit_reach, via_reach);
                        }
                        if (compact.empty()) compact = local_corridor(witness, anchors);
                        if (!compact.empty()) witness = std::move(compact);
                        const std::size_t mark = witness_world->mark();
                        bool witness_ok = true;
                        for (const Item& item : witness) {
                            if (witness_world->conflict(item)) {
                                witness_ok = false;
                                break;
                            }
                            witness_world->add(item);
                        }
                        if (!witness_ok) {
                            witness_world->rollback(mark);
                            continue;
                        }
                        const bool sense_only = is_sense_only(shut);
                        held_pins.insert({shut.net, shut.pin});
                        held_nets.insert(shut.net);
                        std::vector<Item>& dst = sense_only ? held_sense_corridors : held_rail_corridors;
                        dst.insert(dst.end(), witness.begin(), witness.end());
                        witness_groups.push_back({std::move(witness), anchors, shut.apart, sense_only});
                        ++added_count;
                    }
                    {
                        std::ostringstream line;
                        line << "[pour_rails] sweep " << sweep_index << " seed " << seed
                             << " retry round " << (round + 1) << ": added=" << added_count
                             << " groups=" << witness_groups.size()
                             << " rail_items=" << held_rail_corridors.size()
                             << " sense_items=" << held_sense_corridors.size();
                        log_line(line.str());
                    }
                    if (added_count == 0) break;
                    TrackLaying retry = lay_tracks(base_planned, project, setup, off, held_rail_corridors, held_sense_corridors);
                    retry.tried = true;
                    if (retry.refused != no_net) {
                        {
                            std::ostringstream line;
                            line << "[pour_rails] sweep " << sweep_index << " seed " << seed
                                 << " retry round " << (round + 1) << ": lay_tracks refused "
                                 << named(retry.refused) << " (" << retry.why << "), rail_items=" << held_rail_corridors.size()
                                 << " sense_items=" << held_sense_corridors.size();
                            log_line(line.str());
                        }
                        std::vector<Box> refused_boxes;
                        for (const Item& item : base_board.fixed)
                            if (item.kind == ItemKind::pad && item.net == retry.refused)
                                refused_boxes.push_back(layout::grown(item.shape.bound(), reach));
                        const auto items_overlap_refused = [&](const std::vector<Item>& items) {
                            for (const Item& item : items) {
                                const Box ib = item.shape.bound();
                                for (const Box& rb : refused_boxes)
                                    if (layout::overlaps(ib, rb)) return true;
                            }
                            return false;
                        };
                        std::vector<WitnessGroup> trimmed_groups;
                        bool changed = false;
                        for (const WitnessGroup& group : witness_groups) {
                            if (items_overlap_refused(group.items)) {
                                changed = true;
                                std::vector<Item> kept = trim_group(group, tight_reach);
                                if (!kept.empty() && !items_overlap_refused(kept))
                                    trimmed_groups.push_back({std::move(kept), group.anchors, group.apart, group.sense_only});
                            } else {
                                trimmed_groups.push_back(group);
                            }
                        }
                        if (!changed) {
                            for (WitnessGroup& group : trimmed_groups) {
                                std::vector<Item> kept = trim_group(group, tight_reach);
                                if (!same_items(kept, group.items)) {
                                    group.items = std::move(kept);
                                    changed = true;
                                }
                            }
                        }
                        if (!changed || trimmed_groups.empty()) {
                            std::ostringstream line;
                            line << "[pour_rails] sweep " << sweep_index << " seed " << seed
                                 << " retry round " << (round + 1) << ": no fallback witnesses remain, aborting retry";
                            log_line(line.str());
                            break;
                        }
                        witness_groups = std::move(trimmed_groups);
                        rebuild_held();
                        {
                            std::ostringstream line;
                            line << "[pour_rails] sweep " << sweep_index << " seed " << seed
                                 << " retry round " << (round + 1) << ": fallback retrying with groups="
                                 << witness_groups.size() << " rail_items=" << held_rail_corridors.size()
                                 << " sense_items=" << held_sense_corridors.size();
                            log_line(line.str());
                        }
                        retry = lay_tracks(base_planned, project, setup, off, held_rail_corridors, held_sense_corridors);
                        retry.tried = true;
                        if (retry.refused != no_net) {
                            std::ostringstream line;
                            line << "[pour_rails] sweep " << sweep_index << " seed " << seed
                                 << " retry round " << (round + 1) << ": fallback still refused "
                                 << named(retry.refused) << " (" << retry.why << "), aborting retry";
                            log_line(line.str());
                            break;
                        }
                    }
                    std::string retry_planned = with_laid(base_planned, board, retry);
                    const std::string retry_fault = own_fault(bare_check, retry_planned, project, setup);
                    if (!retry_fault.empty()) {
                        std::ostringstream line;
                        line << "[pour_rails] sweep " << sweep_index << " seed " << seed
                             << " retry round " << (round + 1) << ": own_fault (" << retry_fault << "), aborting retry";
                        log_line(line.str());
                        break;
                    }
                    if (any_shut_still_blocked(retry_planned, project, setup, cur_ready.shut)) {
                        std::ostringstream line;
                        line << "[pour_rails] sweep " << sweep_index << " seed " << seed
                             << " retry round " << (round + 1) << ": shut pins still blocked, aborting retry";
                        log_line(line.str());
                        break;
                    }
                    {
                        std::ostringstream line;
                        line << "[pour_rails] sweep " << sweep_index << " seed " << seed
                             << ": route_ready round " << (round + 1) << " start";
                        log_line(line.str());
                    }
                    const auto retry_judged_at = std::chrono::steady_clock::now();
                    const Readiness retry_ready = route_ready(retry_planned, project, setup, ready_workers);
                    const double retry_ready_dt = std::chrono::duration<double>(std::chrono::steady_clock::now() - retry_judged_at).count();
                    run.judging += retry_ready_dt;
                    {
                        std::ostringstream line;
                        line << std::fixed << std::setprecision(1)
                             << "[pour_rails] sweep " << sweep_index << " seed " << seed
                             << ": route_ready round " << (round + 1) << " "
                             << (retry_ready.ready() ? std::string("PASS") : "FAIL(" + std::to_string(retry_ready.findings()) + ")")
                             << " (" << retry_ready_dt << "s, pairs=" << retry_ready.pairs_seconds << "s, ways=" << retry_ready.ways_seconds << "s)";
                        log_line(line.str());
                    }
                    if (!retry_ready.ready()) log_shut_details(round + 1, "retry", retry_ready);
                    if (retry_ready.ready() || retry_ready.findings() < run.ready->findings()) {
                        cur_ready = retry_ready;
                        run.tracks = std::move(retry);
                        run.planned = std::move(retry_planned);
                        run.ready = retry_ready;
                        run.trial.held = run.ready->ready();
                    } else if (!tried_bare_fallback && (!base_held.empty() || !held_rail_corridors.empty() || !held_sense_corridors.empty())) {
                        tried_bare_fallback = true;
                        base_held.clear();
                        for (WitnessGroup& group : witness_groups) {
                            if (!group.apart) {
                                std::vector<Item> trimmed = trim_group(group, tight_reach);
                                if (!trimmed.empty()) group.items = std::move(trimmed);
                            }
                        }
                        rebuild_held();
                        {
                            std::ostringstream line;
                            line << "[pour_rails] sweep " << sweep_index << " seed " << seed
                                 << " retry round " << (round + 1) << ": regression fallback with rail_items="
                                 << held_rail_corridors.size() << " sense_items=" << held_sense_corridors.size();
                            log_line(line.str());
                        }
                        TrackLaying fb_tracks = lay_tracks(base_planned, project, setup, off, held_rail_corridors, held_sense_corridors);
                        fb_tracks.tried = true;
                        if (fb_tracks.refused != no_net) break;
                        std::string fb_planned = with_laid(base_planned, board, fb_tracks);
                        if (!own_fault(bare_check, fb_planned, project, setup).empty()) break;
                        if (any_shut_still_blocked(fb_planned, project, setup, cur_ready.shut)) break;
                        const auto fb_judged_at = std::chrono::steady_clock::now();
                        const Readiness fb_ready = route_ready(fb_planned, project, setup, ready_workers);
                        const double fb_ready_dt = std::chrono::duration<double>(std::chrono::steady_clock::now() - fb_judged_at).count();
                        run.judging += fb_ready_dt;
                        {
                            std::ostringstream line;
                            line << std::fixed << std::setprecision(1)
                                 << "[pour_rails] sweep " << sweep_index << " seed " << seed
                                 << ": route_ready round " << (round + 1) << " bare-fallback "
                                 << (fb_ready.ready() ? std::string("PASS") : "FAIL(" + std::to_string(fb_ready.findings()) + ")")
                                 << " (" << fb_ready_dt << "s, pairs=" << fb_ready.pairs_seconds << "s, ways=" << fb_ready.ways_seconds << "s)";
                            log_line(line.str());
                        }
                        if (!fb_ready.ready()) log_shut_details(round + 1, "bare-fallback", fb_ready);
                        if (fb_ready.ready() || fb_ready.findings() < run.ready->findings()) {
                            cur_ready = fb_ready;
                            run.tracks = std::move(fb_tracks);
                            run.planned = std::move(fb_planned);
                            run.ready = fb_ready;
                            run.trial.held = run.ready->ready();
                        } else {
                            break;
                        }
                    } else {
                        break;
                    }
                    if (run.ready->ready()) break;
                }
            }
        };
        sweep.choice = choose_power_seed(seed_count, [&](std::uint64_t idx) {
            SeedRun& run = runs[static_cast<std::size_t>(idx)];
            judge_seed(run);
            sweep.variants.push_back(run.variant);
            sweep.laid.push_back(std::move(run.laid));
            sweep.planned.push_back(std::move(run.planned));
            sweep.tracks.push_back(std::move(run.tracks));
            sweep.ready.push_back(std::move(run.ready));
            sweep.planning.push_back(run.planning);
            sweep.judging.push_back(run.judging);
            sweep.faults.push_back(run.fault);
            PowerSeedTrial trial = run.trial;
            trial.seed = idx;
            if (sweep.tracks.back().tried && sweep.tracks.back().refused != no_net) {
                if (!sweep.bare) {
                    std::set<int> leading;
                    sweep.bare = laid_in_order(board_text, board, project, setup, off, leading);
                }
                trial.last = sweep.bare->refused != no_net;
            }
            return trial;
        });
        for (std::size_t i = 0; i < sweep.choice.tried.size(); ++i)
            sweep.choice.tried[i].seed = seed_list[i];
        const PowerSeedTrial& best = sweep.choice.tried[sweep.choice.kept];
        if (best.ample && best.held) break;
        const bool bare_refused = sweep.bare && sweep.bare->refused != no_net;
        const TrackLaying& laying = bare_refused ? *sweep.bare : sweep.tracks[sweep.choice.kept];
        if (laying.refused != no_net) {
            int culprit = laying.refused;
            if (bare_refused && unchecked.size() == 1 && moved.count(unchecked.front()) != 0 &&
                bare_checked.count(laying.refused) != 0)
                culprit = unchecked.front();
            if (!bare_refused && laying.sensed.count(culprit) != 0 && tracked.count(culprit) == 0 &&
                moved.count(culprit) == 0 && poured.count(culprit) == 0) {
                const std::optional<std::pair<int, MovedRail>> move_sense =
                    move_sensed_pour_to_tracks(board, rail_class, sweep.laid[sweep.choice.kept].plans, sweeps.size() - 1, culprit);
                if (move_sense) {
                    {
                        std::ostringstream line;
                        line << std::fixed << std::setprecision(3)
                             << "[pour_rails] sweep " << sweep_index << ": moved poured rail " << named(culprit)
                             << " to outer copper after planned sense-track refusal (pour="
                             << layout::to_mm(move_sense->second.rail.pour) << " mm, track="
                             << layout::to_mm(move_sense->second.rail.track) << " mm)";
                        log_line(line.str());
                    }
                    moved.insert(*move_sense);
                    continue;
                }
            }
            if ((tracked.count(culprit) == 0 && moved.count(culprit) == 0) || poured.count(culprit) != 0) break;
            moved.erase(culprit);
            const std::string reason =
                culprit == laying.refused
                    ? laying.why
                    : "even on the board before any power plan: conflicts with " + named(laying.refused) + " (" + laying.why + ")";
            poured.emplace(culprit, reason);
            const std::map<int, TrackedRail> updated_off = compute_off();
            if (sweeps.size() >= 2 && same_off_nets(updated_off, sweeps[sweeps.size() - 2].off)) {
                std::set<int> poured_nets;
                for (const auto& entry : poured) poured_nets.insert(entry.first);
                const Sweep& prev = sweeps[sweeps.size() - 2];
                const std::optional<std::pair<int, MovedRail>> more =
                    moved_to_tracks(board, rail_class, prev.laid[prev.choice.kept].plans, sweeps.size() - 2, poured_nets);
                if (!more || !moved.insert(*more).second) break;
            }
            continue;
        }
        if (best.ample) break;
        const std::optional<std::pair<int, MovedRail>> more = moved_to_tracks(board, rail_class, sweep.laid[sweep.choice.kept].plans, sweeps.size() - 1, [&] {
            std::set<int> kept_on;
            for (const auto& entry : poured) kept_on.insert(entry.first);
            return kept_on;
        }());
        if (!more) break;
        moved.insert(*more);
    }
    std::size_t best_sweep_idx = sweeps.size() - 1;
    {
        const Sweep& back = sweeps.back();
        const PowerSeedTrial& back_chosen = back.choice.tried[back.choice.kept];
        if (!(back_chosen.ample && back_chosen.held)) {
            const auto sweep_rank = [](const Sweep& s) {
                const PowerSeedTrial& t = s.choice.tried[s.choice.kept];
                const bool fault_free = s.faults[s.choice.kept].empty();
                const bool bare_bad = s.bare && s.bare->refused != no_net;
                const TrackLaying& lay = bare_bad ? *s.bare : s.tracks[s.choice.kept];
                const bool ample_no_refusal = t.ample && lay.refused == no_net;
                const std::size_t findings = s.ready[s.choice.kept] ? s.ready[s.choice.kept]->findings() : std::numeric_limits<std::size_t>::max();
                return std::make_tuple(!fault_free, !ample_no_refusal, !t.ample, t.missing, findings);
            };
            best_sweep_idx = 0;
            auto best_rank = sweep_rank(sweeps[0]);
            for (std::size_t i = 1; i < sweeps.size(); ++i) {
                const auto rank = sweep_rank(sweeps[i]);
                if (rank < best_rank) {
                    best_rank = rank;
                    best_sweep_idx = i;
                }
            }
        }
    }
    const Sweep& last = sweeps[best_sweep_idx];
    const std::map<int, MovedRail>& kept_moved = last.moved;
    const std::map<int, std::string>& kept_poured = last.poured;
    const PowerSeedChoice& choice = last.choice;
    const PowerSeedTrial& chosen = choice.tried[choice.kept];
    const LaidPower& kept = last.laid[choice.kept];
    const bool hopeless = last.bare && last.bare->refused != no_net;
    const TrackLaying& laying = hopeless ? *last.bare : last.tracks[choice.kept];
    const std::string where = hopeless ? " cannot be laid even on the board before any power plan, so no power seed can lay it: " : " cannot be laid on its planned board: ";
    const std::optional<Readiness>& readiness = last.ready[choice.kept];
    const std::string& own_fault_kept = last.faults[choice.kept];
    RailPours out{chosen.held ? last.planned[choice.kept] : planned_text(board_text, board, kept, own_fault_kept.empty()), {}, chosen.ample && chosen.held, chosen.seed, choice.tried.size(), power_seeds, chosen.missing, {}, chosen.ample && chosen.held ? readiness : std::optional<Readiness>{}};
    std::ostringstream text;
    text << std::fixed << std::setprecision(3);
    if (chosen.ample && chosen.held)
        text << "POWER SEEDS: kept power seed " << chosen.seed << ", the first of the " << power_seeds << " asked for whose plane is wide enough everywhere, whose rails left to tracks are laid and whose board is route ready ("
             << out.tried << " tried)";
    else if (!own_fault_kept.empty())
        text << "POWER SEEDS: FAILED: kept power seed " << chosen.seed << " of the " << power_seeds << " asked for, whose own planned copper breaks a rule, so that copper is not handed on: " << own_fault_kept;
    else if (laying.refused != no_net && laying.sensed.count(laying.refused) != 0)
        text << "POWER SEEDS: FAILED: kept power seed " << chosen.seed << " of the " << power_seeds << " asked for, and the sense tracks of " << named(laying.refused) << where << laying.why;
    else if (laying.refused != no_net)
        text << "POWER SEEDS: FAILED: kept power seed " << chosen.seed << " of the " << power_seeds << " asked for, and the copper of the rail " << named(laying.refused)
             << where << laying.why << "; nor can it have a pour";
    else if (chosen.ample && readiness)
        text << "POWER SEEDS: FAILED: no power seed of the " << power_seeds << " asked for leaves its planned board route ready with its rails' copper in place; kept power seed " << chosen.seed << ", whose route readiness check finds "
             << readiness->findings() << " findings: " << unready_text(*readiness);
    else
        text << "POWER SEEDS: none of the " << power_seeds << " power seeds asked for gives a plane wide enough everywhere; kept power seed " << chosen.seed << ", the one with the least copper missing ("
             << layout::to_mm(chosen.missing) << " mm in all)";
    if (!kept_moved.empty()) text << ", after " << kept_moved.size() << " rails the power layer could not carry were moved to tracks on outer copper";
    if (!kept_poured.empty()) text << ", after " << kept_poured.size() << " rails whose tracks could not be laid were given a pour";
    out.outcome = text.str();
    text << "\n  power seed 0 is the reference planner; a power seed above 0 draws the order the rails are laid and settled in (A9), the order they are given a power layer and offered another (A10), the growth of the "
            "sharing charge (A11) and how much dearer a tight cell is (A12), each a SplitMix64 draw of the power seed and the axis; seeds are tried from 0 up and the first plane wide enough everywhere, whose rails "
            "left to tracks are laid on it and whose board is then route ready, is kept; else the one with the least copper missing, one whose rails are laid and route ready before one that is not, the lower seed on a tie\n";
    for (const auto& constant : splitmix_registry) text << "  constant " << constant.name << " = " << constant.value << ": " << constant.basis << "\n";
    for (const auto& constant : constants::power_seed_registry) text << "  constant " << constant.name << " = " << constant.value << ": " << constant.basis << "\n";
    for (const NamedConstant& constant : {constants::press_spread, constants::pinch_spread}) text << "  constant " << constant.name << " = " << constant.value << ": " << constant.basis << "\n";
    std::ostringstream timing;
    for (std::size_t round = 0; round < sweeps.size(); ++round) {
        const Sweep& sweep = sweeps[round];
        if (sweeps.size() > 1)
            text << "sweep " << round << (round == 0 ? ": every rail on the power layer but those left to tracks\n" : ": with the rails moved to tracks and given a pour in the sweeps before\n");
        text << "power seed | sharing growth | tight cell | copper missing mm | outcome | rails left to tracks | route ready\n";
        for (std::size_t index = 0; index < sweep.choice.tried.size(); ++index) {
            const PowerSeedTrial& trial = sweep.choice.tried[index];
            const TrackLaying& tracks = sweep.tracks[index];
            text << trial.seed << " | " << sweep.variants[index].press << " | " << sweep.variants[index].pinch << " | " << layout::to_mm(trial.missing) << " | "
                 << (trial.ample ? std::string("wide enough everywhere") : "TOO NARROW: " + narrow_rails(board, sweep.laid[index])) << " | ";
            if (!sweep.faults[index].empty()) text << "ITS OWN COPPER BREAKS A RULE, " << sweep.faults[index];
            else if (!tracks.tried) text << "not laid, as the plane is too narrow";
            else if (tracks.nets.empty() && tracks.refused == no_net) text << "none";
            else if (tracks.refused != no_net) text << "NOT LAID: " << named(tracks.refused) << ": " << tracks.why;
            else text << "laid";
            text << " | ";
            if (!sweep.ready[index]) text << "not checked";
            else if (sweep.ready[index]->ready()) text << "ready";
            else text << "NOT READY: " << sweep.ready[index]->findings() << " findings: " << unready_text(*sweep.ready[index]);
            text << (index == sweep.choice.kept ? " (kept)" : "") << "\n";
            timing << (sweeps.size() > 1 ? "sweep " + std::to_string(round) + " " : std::string()) << "power seed " << trial.seed << ": " << std::fixed << std::setprecision(1) << sweep.planning[index] << " s planning the pours, "
                   << sweep.tracks[index].seconds << " s laying the tracks, " << sweep.judging[index] << " s checking readiness" << (index == sweep.choice.kept ? " (kept)" : "") << "\n";
        }
    }
    if (!tracked.empty())
        text << "RAILS LEFT TO TRACKS: a rail whose stated current is all drawn at one pin carries it along one path, where a pour divides nothing; where its pour would have to be wider than a "
                "track sized for the same current by the same IPC-2221 table on outer copper, or than its class width, it gets no power layer and its tracks are laid here, on the planned board, "
                "before any other net, and kept as planned copper the router does not move; a rail whose tracks cannot be laid is given a pour\n";
    for (const auto& [net, rail] : tracked)
        text << "  " << named(net) << ": " << rail.amps << " A drawn at " << rail.pin << ", " << layout::to_mm(rail.pour) << " mm of pour against a " << layout::to_mm(rail.track) << " mm track"
             << (kept_poured.count(net) != 0 ? "; given a pour, as its tracks could not be laid: " + kept_poured.at(net) : std::string()) << "\n";
    if (!kept_moved.empty())
        text << "RAILS MOVED TO OUTER COPPER: of the rails that the kept power seed of a sweep leaves narrower on their power layer than their current needs there, the one with the most width missing, if its whole current, the larger of what "
                "its pins feed and what they draw, which bounds the current along any stretch of a track tree between them, needs a narrower track on outer copper by the same IPC-2221 table (or its "
                "class width, when wider), gets no power layer; its tracks are laid here with the rails left to tracks, the route check measures them, and the power seeds are planned again without it\n";
    for (const auto& [net, rail] : kept_moved)
        text << "  " << named(net) << " (sweep " << rail.sweep << "): " << layout::to_mm(rail.room) << " mm on " << board.rules.layers[rail.layer].name << " where "
             << layout::to_mm(rail.rail.pour) << " mm is needed; " << rail.rail.amps << " A from " << rail.rail.pin << " needs a " << layout::to_mm(rail.rail.track) << " mm track on outer copper\n";
    if (hopeless)
        text << "LAID BEFORE ANY POWER PLAN: the same rails and sense tracks laid on the board as it was handed to the planner, with no pour and no pin drop, which every power seed only adds copper to: "
             << named(laying.refused) << ": " << laying.why << "\n";
    const TrackLaying& planned_laying = last.tracks[choice.kept];
    if (!planned_laying.nets.empty()) {
        text << "PLANNED RAIL COPPER: the tracks and vias of the rails off the power layer, with their sense tracks, then the sense tracks of every other net, each taken on its own track to the pad it senses at, "
                "laid by the router on the planned board of the kept power seed with its pours and pin drops in place, before any other net, the rails needing the widest track first, each track as wide as its current needs; "
                "the router keeps this copper as it is, and the route check finds no fault in it, open nets aside, that the bare planned board does not have\n";
        for (const NetOutcome& net : planned_laying.nets)
            text << "  " << named(net.net) << ": " << (planned_laying.sensed.count(net.net) != 0 ? std::to_string(net.joined) + " of " + std::to_string(net.links) + " sense tracks, its other connections left to the router" : std::to_string(net.joined) + " of " + std::to_string(net.links) + " connections") << ", " << std::setprecision(1) << net.length / layout::constants::nano_scale.value << " mm of track, "
                 << net.vias << " vias" << std::setprecision(3) << (net.failure.empty() ? std::string() : ", " + net.failure) << "\n";
    }
    out.report = text.str();
    for (const PowerPlan& plan : kept.plans) out.report += plan.summary(board);
    std::vector<PinDrop> drops;
    for (const PowerPlan& plan : kept.plans) drops.insert(drops.end(), plan.drops.begin(), plan.drops.end());
    drops.insert(drops.end(), kept.extra_drops.begin(), kept.extra_drops.end());
    if (!drops.empty()) out.report += drop_summary(board, drops);
    if (!kept.moves.empty())
        out.report += "RAILS MOVED BETWEEN POWER LAYERS: a rail whose pour came out too narrow, or a neighbour over the same ground, is tried on another power layer and stays there when less copper is missing\n" + kept.moves;
    if (!kept.splits.empty()) out.report += "RAILS SPLIT ACROSS PARALLEL POWER LAYERS:\n" + kept.splits;
    if (readiness) out.report += std::string("ROUTE READINESS OF THE KEPT POWER SEED, with its pours, pin drops and rail copper in place: ") + (readiness->ready() ? "ROUTE READY: PASS" : "ROUTE READY: FAIL, " + unready_text(*readiness)) + "\n";
    out.timing = timing.str();
    populate_rail_lists(out, kept_moved, kept_poured, last.off);
    return out;
}

}
