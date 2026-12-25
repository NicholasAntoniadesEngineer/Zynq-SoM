#include "route_run_core_internal.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <iomanip>
#include <set>
#include <sstream>

namespace schgen::route {
using namespace run_detail;
namespace {

std::atomic<bool> faults_verified{false};

void append_pair_summary(std::string& out, const RunReport& report) {
    out += "  differential pairs: " + std::to_string(report.coupled_pairs) + " of " + std::to_string(report.pairs) +
           " routed as coupled pairs, " + std::to_string(static_cast<long long>(std::llround(report.coupled_length / 1e6))) +
           " mm coupled and " + std::to_string(static_cast<long long>(std::llround(report.breakout_length / 1e6))) +
           " mm of breakout, laid in " + std::to_string(report.pair_rounds) + " orders\n";
    if (report.kelvin_pairs > 0)
        out += "  Kelvin sense pairs: " + std::to_string(report.kelvin_coupled) + " of " + std::to_string(report.kelvin_pairs) +
               " routed as coupled differential pairs\n";
    if (report.kept_pairs > 0)
        out += "    pairs whose two nets were joined whole on the board and are kept as they were laid: " +
               std::to_string(report.kept_pairs) + "\n";
    for (const std::string& row : report.loose_pairs) out += "    routed as two single tracks: " + row + "\n";
    std::vector<std::pair<double, std::string>> ranked = report.pair_skews;
    std::sort(ranked.begin(), ranked.end(),
              [](const auto& a, const auto& b) { return a.first != b.first ? a.first > b.first : a.second < b.second; });
    if (!ranked.empty()) out += "  track lengths of each coupled pair, the least equal first (exit stubs counted, vias not):\n";
    for (const auto& [gap, row] : ranked) out += "    " + row + "\n";
}

void append_bus_and_outcome_summary(std::string& out, const Board& board, const RunReport& report) {
    if (report.bus_groups > 0 || !report.bus_skews.empty()) {
        std::ostringstream bus_head;
        bus_head << std::fixed << std::setprecision(2) << "  bus length matching: " << report.matched_bus_groups << " of "
                 << report.bus_groups << " groups within tolerance, " << report.meander_waves << " meander waves adding "
                 << report.meander_length / layout::constants::nano_scale.value << " mm\n";
        out += bus_head.str();
        std::vector<std::pair<double, std::string>> ranked_buses = report.bus_skews;
        std::sort(ranked_buses.begin(), ranked_buses.end(),
                  [](const auto& a, const auto& b) { return a.first != b.first ? a.first > b.first : a.second < b.second; });
        for (const auto& [gap, row] : ranked_buses) out += "    " + row + "\n";
    }
    out += "  nets made shorter or given fewer vias when routed again alone: " + std::to_string(report.tidied) +
           ", saving the equal of " + std::to_string(static_cast<long long>(std::llround(report.tidy_saved / 1e6))) + " mm\n";
    std::size_t necked = 0;
    for (const NetOutcome& outcome : report.nets) {
        const Nm stated = board.rules.classes[board.nets[static_cast<std::size_t>(outcome.net)].net_class].track;
        if (outcome.least_width != 0 && outcome.least_width < stated) ++necked;
    }
    out += "  nets with a neck narrower than their class width: " + std::to_string(necked) + "\n";
    for (const NetOutcome& outcome : report.nets)
        if (outcome.joined != outcome.links)
            out += "  " + board.nets[static_cast<std::size_t>(outcome.net)].name + ": " + std::to_string(outcome.joined) +
                   " of " + std::to_string(outcome.links) + " (" + outcome.failure + ")\n";
}

}

namespace run_detail {

bool verifying_faults() { return faults_verified.load(); }

Point centre_of(const Item& item) {
    const Box bound = item.shape.bound();
    return {(bound.x0 + bound.x1) / 2, (bound.y0 + bound.y1) / 2};
}

bool on_own_plane(const Board& board, const Item& item) {
    for (std::size_t layer = item.first; layer <= item.last; ++layer)
        if (board.rules.layers[layer].net_at(centre_of(item)) == item.net) return true;
    return false;
}

bool drilled(const Item& item) { return item.kind != ItemKind::keepout && (item.drill > 0 || item.first != item.last); }

Box bound_of(const std::vector<Item>& items) {
    Box box = items.front().shape.bound();
    for (const Item& item : items) box = layout::united(box, item.shape.bound());
    return box;
}

Nm stub_floor_width(const Board& board, const NetClass& entry) {
    return std::max(board.rules.least_track, std::min(entry.track, static_cast<Nm>(constants::min_stub_floor.value)));
}

Nm stub_floor_of(const Board& board, int net) {
    if (net == no_net) return board.rules.least_track;
    return stub_floor_width(board, board.rules.classes[board.nets[static_cast<std::size_t>(net)].net_class]);
}

bool track_crosses_split(const Board& board, const Item& item) {
    if (item.kind != ItemKind::track || item.shape.count < 2 || item.net == no_net || !board.nets[static_cast<std::size_t>(item.net)].bound)
        return false;
    const Point from = item.shape.core[0], to = item.shape.core[1];
    const std::int64_t steps = std::max<std::int64_t>(1, static_cast<std::int64_t>(length_of(from, to) / constants::split_probe.value) + 1);
    int before = board.ground_under(item.first, from);
    for (std::int64_t step = 1; step <= steps; ++step) {
        const Point at{from.x + (to.x - from.x) * step / steps, from.y + (to.y - from.y) * step / steps};
        const int here = board.ground_under(item.first, at);
        if (before > 0 && here == 0 ? !board.gap_holds(item.first, at, item.net)
                                    : before > 0 ? here != before : before < 0 && here < 0)
            return true;
        before = here;
    }
    return false;
}

bool sense_reaches_tap(const World& world, int net, const std::vector<std::size_t>& pin_items,
                       const std::vector<std::size_t>& tap_items, const std::string& owner) {
    if (pin_items.empty() || tap_items.empty()) return false;
    const std::set<std::size_t> tap_set(tap_items.begin(), tap_items.end());
    const std::set<std::size_t> pin_set(pin_items.begin(), pin_items.end());
    std::vector<std::size_t> queue = pin_items;
    std::set<std::size_t> seen(pin_items.begin(), pin_items.end());
    for (std::size_t next = 0; next < queue.size(); ++next) {
        for (const std::size_t id : world.meeting(world.item(queue[next]))) {
            const Item& other = world.item(id);
            if (other.net != net || !seen.insert(id).second) continue;
            if (tap_set.count(id) != 0) return true;
            if (pin_set.count(id) != 0 || (other.sense && other.owner == owner)) queue.push_back(id);
        }
    }
    return false;
}

__int128 cross128(Point a, Point b, Point c) {
    return (static_cast<__int128>(b.x) - a.x) * (static_cast<__int128>(c.y) - a.y) -
           (static_cast<__int128>(b.y) - a.y) * (static_cast<__int128>(c.x) - a.x);
}

__int128 dot128(Point a, Point b, Point c, Point d) {
    return (static_cast<__int128>(b.x) - a.x) * (static_cast<__int128>(d.x) - c.x) +
           (static_cast<__int128>(b.y) - a.y) * (static_cast<__int128>(d.y) - c.y);
}

double segment_distance(Point p, Point a, Point b) {
    const double dx = static_cast<double>(b.x - a.x), dy = static_cast<double>(b.y - a.y);
    const double len2 = dx * dx + dy * dy;
    if (len2 <= 0) return length_of(p, a);
    const double t = std::clamp((static_cast<double>(p.x - a.x) * dx + static_cast<double>(p.y - a.y) * dy) / len2, 0.0, 1.0);
    const double qx = static_cast<double>(a.x) + t * dx, qy = static_cast<double>(a.y) + t * dy;
    return std::hypot(static_cast<double>(p.x) - qx, static_cast<double>(p.y) - qy);
}

bool is_octilinear(Point a, Point b) {
    const Nm dx = std::abs(b.x - a.x), dy = std::abs(b.y - a.y);
    return dx == 0 || dy == 0 || dx == dy;
}

std::vector<std::vector<Point>> octilinear_paths(Point from, Point to) {
    std::vector<std::vector<Point>> out;
    const Nm dx = to.x - from.x, dy = to.y - from.y;
    if (dx == 0 && dy == 0) return out;
    const Nm ax = std::abs(dx), ay = std::abs(dy);
    if (dx == 0 || dy == 0 || ax == ay) {
        out.push_back({from, to});
        return out;
    }
    const Nm diag = std::min(ax, ay);
    const Nm sx = dx > 0 ? Nm{1} : Nm{-1}, sy = dy > 0 ? Nm{1} : Nm{-1};
    const Point knee_diag{from.x + sx * diag, from.y + sy * diag};
    const Point knee_straight = ax > ay ? Point{from.x + sx * (ax - ay), from.y} : Point{from.x, from.y + sy * (ay - ax)};
    out.push_back({from, knee_diag, to});
    out.push_back({from, knee_straight, to});
    return out;
}

std::optional<Point> project_strict_inside(Point a, Point b, Point q) {
    const Nm ux = b.x - a.x, uy = b.y - a.y;
    if (ux == 0 && uy == 0) return std::nullopt;
    Point proj{};
    if (ux == 0) {
        proj = {a.x, q.y};
    } else if (uy == 0) {
        proj = {q.x, a.y};
    } else if (std::abs(ux) == std::abs(uy)) {
        const Nm sx = ux > 0 ? Nm{1} : Nm{-1}, sy = uy > 0 ? Nm{1} : Nm{-1};
        const Nm k = ((q.x - a.x) * sx + (q.y - a.y) * sy) / 2;
        proj = {a.x + sx * k, a.y + sy * k};
    } else {
        const double fx = static_cast<double>(ux), fy = static_cast<double>(uy);
        const double len2 = fx * fx + fy * fy;
        const double t = (static_cast<double>(q.x - a.x) * fx + static_cast<double>(q.y - a.y) * fy) / len2;
        if (t <= 0 || t >= 1) return std::nullopt;
        proj = {a.x + static_cast<Nm>(std::llround(t * fx)), a.y + static_cast<Nm>(std::llround(t * fy))};
    }
    if (proj == a || proj == b) return std::nullopt;
    if (dot128(a, b, a, proj) <= 0 || dot128(a, b, proj, b) <= 0) return std::nullopt;
    return proj;
}

Point project_along_leg(Point origin, Point dest, Point query, bool ceil_bias) {
    const Nm ux = dest.x - origin.x, uy = dest.y - origin.y;
    if (ux == 0 && uy == 0) return origin;
    Point proj{};
    if (ux == 0) {
        proj = {origin.x, query.y};
    } else if (uy == 0) {
        proj = {query.x, origin.y};
    } else if (std::abs(ux) == std::abs(uy)) {
        const Nm sx = ux > 0 ? Nm{1} : Nm{-1}, sy = uy > 0 ? Nm{1} : Nm{-1};
        const Nm s = (query.x - origin.x) * sx + (query.y - origin.y) * sy;
        const Nm k = ceil_bias ? (s + 1) / 2 : s / 2;
        proj = {origin.x + sx * k, origin.y + sy * k};
    } else {
        const double fx = static_cast<double>(ux), fy = static_cast<double>(uy);
        const double len2 = fx * fx + fy * fy;
        double t = (static_cast<double>(query.x - origin.x) * fx + static_cast<double>(query.y - origin.y) * fy) / len2;
        proj = {origin.x + static_cast<Nm>(std::llround(t * fx)), origin.y + static_cast<Nm>(std::llround(t * fy))};
        if (ceil_bias && dot128(proj, dest, proj, query) > 0) {
            t += 1.0 / std::sqrt(len2);
            proj = {origin.x + static_cast<Nm>(std::llround(t * fx)), origin.y + static_cast<Nm>(std::llround(t * fy))};
        }
    }
    if (dot128(origin, dest, origin, proj) <= 0) return origin;
    if (dot128(origin, dest, proj, dest) <= 0) return dest;
    return proj;
}

}

bool reaches_own_plane(const World& world, int net, const std::vector<std::size_t>& from) {
    const std::vector<std::size_t> reach = copper_from(world, net, from);
    return std::any_of(reach.begin(), reach.end(), [&](std::size_t id) {
        const Item& item = world.item(id);
        return item.kind == ItemKind::via ? stands_in_own_plane(world.board(), item) : on_own_plane(world.board(), item);
    });
}

std::vector<std::vector<std::size_t>> chains_of(const World& world, const std::vector<std::size_t>& group,
                                                const std::vector<std::size_t>& pads) {
    const auto meet = [&](const Item& one, const Item& other) {
        return one.first <= other.last && other.first <= one.last && touching(one.shape, other.shape);
    };
    std::vector<std::vector<std::size_t>> beside(group.size());
    for (std::size_t a = 0; a < group.size(); ++a)
        for (std::size_t b = a + 1; b < group.size(); ++b)
            if (meet(world.item(group[a]), world.item(group[b]))) {
                beside[a].push_back(b);
                beside[b].push_back(a);
            }
    std::vector<char> node(group.size(), 0), seen(group.size(), 0);
    for (std::size_t at = 0; at < group.size(); ++at)
        node[at] = beside[at].size() != 2 ||
                           std::any_of(pads.begin(), pads.end(), [&](std::size_t pad) { return meet(world.item(group[at]), world.item(pad)); })
                       ? 1
                       : 0;
    std::vector<std::vector<std::size_t>> out;
    for (std::size_t at = 0; at < group.size(); ++at) {
        if (seen[at]) continue;
        seen[at] = 1;
        if (node[at]) {
            out.push_back({group[at]});
            continue;
        }
        std::vector<std::size_t> chain{group[at]};
        std::vector<std::size_t> frontier{at};
        while (!frontier.empty()) {
            const std::size_t here = frontier.back();
            frontier.pop_back();
            for (const std::size_t next : beside[here]) {
                if (seen[next] || node[next]) continue;
                seen[next] = 1;
                chain.push_back(group[next]);
                frontier.push_back(next);
            }
        }
        out.push_back(std::move(chain));
    }
    return out;
}

void verify_faults(bool verify) { faults_verified.store(verify); }

std::optional<RouteStage> parse_route_stage(const std::string& text) {
    if (text == "start") return RouteStage::start;
    if (text == "stubs") return RouteStage::stubs;
    if (text == "pairs") return RouteStage::pairs;
    if (text == "senses") return RouteStage::senses;
    if (text == "first-pass") return RouteStage::first_pass;
    if (text == "negotiate") return RouteStage::negotiate;
    if (text == "pre-cleanup") return RouteStage::pre_cleanup;
    if (text == "complete") return RouteStage::complete;
    return std::nullopt;
}

std::string route_stage_name(RouteStage stage) {
    switch (stage) {
    case RouteStage::start: return "start";
    case RouteStage::stubs: return "stubs";
    case RouteStage::pairs: return "pairs";
    case RouteStage::senses: return "senses";
    case RouteStage::first_pass: return "first-pass";
    case RouteStage::negotiate: return "negotiate";
    case RouteStage::pre_cleanup: return "pre-cleanup";
    case RouteStage::complete: return "complete";
    }
    return "complete";
}

std::string RunReport::timing() const {
    std::string out;
    for (const RunPart& entry : parts)
        out += "SETUP PART " + entry.name + ": " + std::to_string(entry.seconds) + " s, " + std::to_string(entry.opened) + " lattice points\n";
    for (const RunStage& entry : stages)
        out += "STAGE " + entry.name + ": " + std::to_string(entry.seconds) + " s, " + std::to_string(entry.gained) +
               " connections joined in it, " + std::to_string(entry.joined) + " joined after it\n";
    return out;
}

std::string RunReport::summary(const Board& board) const {
    std::string out = "ROUTE: " + std::to_string(stubs) + " exit stubs laid at crowded pins first, " + std::to_string(inward) +
                      " of them turned inward to a via under the part, " + std::to_string(drilled_stubs) +
                      " given a via at their outer end\n";
    out += "  crowded pins whose straight way out is shut by a fixed item: " + std::to_string(shut_pins.size()) + "\n";
    for (const std::string& row : shut_pins) out += "    " + row + "\n";
    if (resumed > 0 || !lifted.empty()) {
        out += "RESUMED: " + std::to_string(resumed) + " items of copper already on the board kept as the routed copper of " +
               std::to_string(resumed_nets) + " nets; the copper of " + std::to_string(lifted.size()) + " nets lifted and laid again:\n";
        for (const std::string& row : lifted) out += "    " + row + "\n";
    }
    out += std::to_string(joined) + " of " + std::to_string(links) + " connections made (" + std::to_string(first_joined) +
           " before any net was pulled out, " + std::to_string(ripped) + " nets pulled out and routed again over " +
           std::to_string(passes) + " rounds); " + std::to_string(static_cast<long long>(std::llround(length / 1e6))) +
           " mm of track, " + std::to_string(vias) + " vias; " + std::to_string(opened) +
           " lattice points opened\n  open nets at the start of each round:";
    for (const std::size_t count : pass_failures) out += " " + std::to_string(count);
    out += "\n";
    out += "  pins between the two pads of a pair given their via before the pair was laid: " + std::to_string(guarded) + "\n";
    out += "  pins whose last way out an exit stub, a pair, its return vias or the via of a pin between its pads would have shut, that way held open while the copper was laid again elsewhere: " +
           std::to_string(held) + " (" + std::to_string(kept_opened) + " lattice points opened looking for the ways out, not counted above)\n";
    for (const std::string& row : held_pins) out += "    " + row + "\n";
    out += "  layer changes of coupled pairs given a return via on each side: " + std::to_string(returns) + "\n";
    if (bound_returns > 0) out += "  layer changes of single-ended bound signals stitched with return vias: " + std::to_string(bound_returns) + "\n";
    if (signal_returns > 0) out += "  layer changes of general signals stitched with return vias: " + std::to_string(signal_returns) + "\n";
    for (const std::string& bare : bare_changes) out += "    WITHOUT return vias: " + bare + "\n";
    out += global;
    append_pair_summary(out, *this);
    append_bus_and_outcome_summary(out, board, *this);
    return out;
}

}
