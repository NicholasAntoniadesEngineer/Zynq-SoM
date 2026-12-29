#include "schgen/route_ampacity.hpp"
#include "schgen/route_board.hpp"
#include "schgen/route_bridge.hpp"
#include "schgen/route_check.hpp"
#include "schgen/route_escape.hpp"
#include "schgen/route_guard.hpp"
#include "schgen/route_pair.hpp"
#include "schgen/route_power.hpp"
#include "schgen/route_ready.hpp"
#include "schgen/route_run.hpp"

#include <algorithm>
#include <iomanip>
#include <array>
#include <cstdint>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
#include <tuple>

namespace {

using namespace schgen::route;

namespace fixture {
constexpr Nm unit = 1000000;
constexpr Nm track_width = unit / 5, clearance = 3 * unit / 20, pad_half = unit / 2;
constexpr Nm via_pad = 9 * unit / 20, via_drill = unit / 5;
constexpr Nm edge = 3 * unit / 10, hole_clear = unit / 5, hole_space = 9 * unit / 20;
constexpr Box outline{0, 0, 40 * unit, 30 * unit};
constexpr Nm wall_inset = unit;
constexpr Nm pair_width = 3 * unit / 20, pair_gap = unit / 5, pair_slack = unit / 100;
constexpr std::size_t six = 6, twelve = 12, thirteen = 13, plane_layer = 1, power_layer = 3, fence_layer = 4;
constexpr Nm power_cell = unit / 2, copper = 7 * unit / 200, half_ounce = 19 * unit / 1250;
constexpr Nm wide_pad = 3 * unit / 5, wide_drill = 2 * unit / 5;
constexpr Box roomy{0, 0, 80 * unit, 60 * unit};
constexpr std::size_t line_vias = 4;
constexpr Nm neck_step = unit / 4;
constexpr double squeeze_amps = 3.1;
constexpr PlanRules plan_rules{clearance, track_width, false};
constexpr int first_net = 0, second_net = 1, ground = 2, third = 3, fourth = 4;
constexpr std::uint64_t fnv_offset = 0xcbf29ce484222325ULL, fnv_prime = 0x100000001b3ULL;
constexpr std::uint64_t variant_draws = 64;
constexpr std::size_t sample_power_seeds = 4;
constexpr std::size_t sample_threads = 1;
constexpr std::size_t parallel_threads = 4;
constexpr double heavy_scale = 2, crowd_scale = 0.23, sample_scale = 0.55, light_scale = 0.3;
constexpr std::uint64_t crowd_seed = 2;
constexpr double trickle = 0.01;
constexpr double heavy_amps = 5, share_tolerance = 0.01, trickle_amps = 0.5;
constexpr Point left{5 * unit, 10 * unit}, right{25 * unit, 10 * unit};
constexpr Point low_left{5 * unit, 14 * unit}, low_right{25 * unit, 14 * unit};
constexpr Point ground_left{5 * unit, 20 * unit}, ground_right{25 * unit, 20 * unit};
}

int checks = 0;

void require(bool condition, const std::string& what) {
    ++checks;
    if (!condition) throw std::runtime_error("route contract failed: " + what);
}

template <typename Call> void refuses(const Call& call, const std::string& what) {
    bool refused = false;
    try {
        call();
    } catch (const RouteError&) {
        refused = true;
    }
    require(refused, what);
}

Item pad(int net, Point at, const std::string& owner, std::size_t first = 0, std::size_t last = 0) {
    using namespace fixture;
    return {ItemKind::pad, net, first, last, rectangle({at.x - pad_half, at.y - pad_half, at.x + pad_half, at.y + pad_half}), 0, owner};
}

Board board_of(std::size_t layers) {
    using namespace fixture;
    Board board;
    board.outline = outline;
    for (std::size_t layer = 0; layer < layers; ++layer)
        board.rules.layers.push_back(layer == plane_layer && layers > 2 ? Layer{"plane", LayerKind::plane, ground} : Layer{"signal " + std::to_string(layer), LayerKind::signal, no_net});
    board.rules.classes = {{"signal", track_width, clearance, 0}};
    board.rules.vias = {{"through", via_pad, via_drill, 0, layers - 1}};
    board.rules.edge_clearance = edge;
    board.rules.hole_clearance = hole_clear;
    board.rules.hole_spacing = hole_space;
    board.nets = {{"first", 0}, {"second", 0}, {"ground", 0}};
    board.fixed = {pad(first_net, left, "A.1"), pad(first_net, right, "B.1"), pad(second_net, low_left, "A.2"), pad(second_net, low_right, "B.2"),
                   pad(ground, ground_left, "A.3"), pad(ground, ground_right, "B.3")};
    return board;
}

void geometry_is_exact() {
    using namespace fixture;
    const Shape a = capsule({0, 0}, {10 * unit, 0}, track_width / 2), b = capsule({0, unit}, {10 * unit, unit}, track_width / 2);
    require(apart(a, b, unit - track_width), "parallel tracks at exactly their gap are apart");
    require(!apart(a, b, unit - track_width + 1), "one nanometre more clearance is not met");
    const Shape slanted = capsule({0, 3 * unit}, {3 * unit, 0}, 0);
    require(closer(slanted, disc({0, 0}, 0), 2121321) && !closer(slanted, disc({0, 0}, 2121320), 0), "distance to a slanted segment is compared without rounding");
    require(!closer(slanted, disc({0, 0}, 0), 2121320), "a point just outside the reach is not closer");
    const Shape box = rectangle({0, 0, 2 * unit, 2 * unit});
    require(touching(box, disc({unit, unit}, 0)) && !apart(box, disc({unit, unit}, 0), 1), "a point inside a rectangle touches it");
    require(touching(box, capsule({2 * unit, unit}, {5 * unit, unit}, 0)) && !touching(box, capsule({2 * unit + 2, unit}, {5 * unit, unit}, 0)),
            "contact is judged to the nanometre");
    require(touching(capsule({0, 0}, {4 * unit, 4 * unit}, 0), capsule({0, 4 * unit}, {4 * unit, 0}, 0)), "crossing segments touch");
    require(within(disc({unit, unit}, unit / 2), {0, 0, 2 * unit, 2 * unit}, unit / 2) && !within(disc({unit, unit}, unit / 2), {0, 0, 2 * unit, 2 * unit}, unit / 2 + 1),
            "edge margin is judged to the nanometre");
}

void layer_counts_are_input() {
    using namespace fixture;
    for (const std::size_t layers : {std::size_t{1}, std::size_t{2}, six, twelve}) {
        const Board board = board_of(layers);
        board.validate();
        require(board.rules.layers.size() == layers, "a board of " + std::to_string(layers) + " layers is accepted");
    }
    refuses([] { board_of(fixture::thirteen).validate(); }, "thirteen layers are refused");
    refuses([] {
        Board board = board_of(fixture::six);
        board.rules.layers.clear();
        board.validate();
    }, "no layers are refused");
}

void world_judges_and_undoes() {
    using namespace fixture;
    const Board board = board_of(six);
    World world(board);
    const Item joining = track(board, first_net, 0, left, right);
    require(!world.conflict(joining), "a track between its own pads is legal");
    const std::size_t start = world.mark();
    world.add(joining);
    const Item crossing = track(board, second_net, 0, {15 * unit, 5 * unit}, {15 * unit, 14 * unit});
    require(world.conflict(crossing).has_value(), "a track of another net across it is refused");
    require(!world.conflict(track(board, second_net, 2, {15 * unit, 5 * unit}, {15 * unit, 14 * unit})), "the same track on another layer is legal");
    const Nm gap = track_width + clearance;
    require(!world.conflict(track(board, second_net, 0, {7 * unit, 10 * unit + gap}, {23 * unit, 10 * unit + gap})), "a parallel track at exactly the clearance is legal");
    require(world.conflict(track(board, second_net, 0, {7 * unit, 10 * unit + gap - 1}, {23 * unit, 10 * unit + gap - 1})).has_value(), "one nanometre nearer is refused");
    require(world.conflict(track(board, second_net, 0, {unit / 5, unit}, {unit / 5, 5 * unit}))->edge, "a track inside the edge clearance is refused as an edge breach");
    const Item drilled = via(board, second_net, {15 * unit, 10 * unit + track_width / 2 + hole_clear + via_drill / 2 - 1});
    require(world.conflict(drilled).has_value(), "a via whose hole is too near other copper is refused");
    world.rollback(start);
    require(!world.conflict(crossing) && world.routed().empty(), "undo restores the board exactly");
    const std::size_t added = world.add(joining);
    world.remove(added);
    require(world.routed().empty() && !world.conflict(crossing), "a removed track no longer blocks");
    world.rollback(start);
    require(world.routed().empty(), "undoing an add and a remove leaves nothing");
    refuses([&] { world.remove(0); }, "fixed copper cannot be removed");
}

void verifier_finds_every_fault() {
    using namespace fixture;
    const Board board = board_of(six);
    require(verify(board, {}).opens.size() == 3, "an unrouted board reports every net open");
    std::vector<Item> copper{track(board, first_net, 0, left, right), track(board, second_net, 0, low_left, low_right),
                             via(board, ground, ground_left), via(board, ground, ground_right)};
    const CheckReport clean = verify(board, copper);
    require(clean.ok() && clean.joined == 3, "tracks and plane vias join every net: " + clean.summary());
    auto broken = copper;
    broken[0] = track(board, first_net, 0, left, {15 * unit, 10 * unit});
    require(verify(board, broken).opens.size() == 1 && !verify(board, broken).ok(), "a track that stops short leaves its net open");
    broken = copper;
    broken.push_back(track(board, second_net, 0, {15 * unit, 14 * unit}, {15 * unit, 10 * unit}));
    require(verify(board, broken).shorts.size() == 1, "a track onto another net is a short");
    broken = copper;
    broken.push_back(track(board, second_net, 0, {15 * unit, 14 * unit}, {15 * unit, 10 * unit + track_width + clearance - 1}));
    const CheckReport near = verify(board, broken);
    require(near.shorts.empty() && near.clearances.size() == 1, "one nanometre inside the clearance is a clearance fault: " + near.summary());
    broken.back() = track(board, second_net, 0, {15 * unit, 14 * unit}, {15 * unit, 10 * unit + track_width + clearance});
    require(verify(board, broken).ok(), "exactly the clearance passes");
    broken = copper;
    broken.push_back(track(board, first_net, 2, {30 * unit, 5 * unit}, {35 * unit, 5 * unit}));
    require(verify(board, broken).strays.size() == 1, "copper that reaches no pad of its net is reported");
    broken = copper;
    broken[2] = via(board, first_net, ground_left);
    const CheckReport wrong = verify(board, broken);
    require(!wrong.ok() && wrong.opens.size() == 1 && wrong.shorts.size() == 1, "a via of the wrong net on a pad shorts it and leaves ground open: " + wrong.summary());
    broken = copper;
    broken.push_back(track(board, ground, plane_layer, ground_left, ground_right));
    require(verify(board, broken).strays.size() == 1, "a track on a plane layer is reported");
    broken = copper;
    broken.push_back(via(board, first_net, {left.x + pad_half, left.y}));
    broken.push_back(via(board, second_net, {left.x + pad_half, left.y + hole_space + via_drill - 1}));
    require(!verify(board, broken).holes.empty(), "holes nearer than the hole spacing are reported");
    Board fenced = board;
    fenced.fixed.push_back({ItemKind::keepout, no_net, 0, 0, rectangle({14 * unit, 9 * unit, 16 * unit, 11 * unit}), 0, "fence"});
    require(verify(fenced, copper).keepouts.size() == 1, "copper in a keep-out is reported");
    World world(fenced);
    require(world.conflict(copper[0]).has_value() && !world.conflict(track(fenced, first_net, 2, left, right)), "the world refuses the same keep-out on its layer only");
    const Board single = board_of(1);
    require(verify(single, {track(single, first_net, 0, left, right), track(single, second_net, 0, low_left, low_right),
                            track(single, ground, 0, ground_left, ground_right)}).ok(), "a one-layer board routes its ground as a track");
}

void router_joins_a_board() {
    using namespace fixture;
    for (const std::size_t layers : {std::size_t{2}, six}) {
        Board board = board_of(layers);
        board.fixed.push_back(pad(second_net, {15 * unit, 6 * unit}, "C.2"));
        board.fixed.push_back({ItemKind::keepout, no_net, 0, 0, rectangle({14 * unit, 8 * unit, 16 * unit, 9 * unit}), 0, "fence"});
        if (layers == 2) {
            board.nets.pop_back();
            board.fixed.erase(std::remove_if(board.fixed.begin(), board.fixed.end(), [](const Item& item) { return item.net == ground; }), board.fixed.end());
        }
        World world(board);
        const RunReport run = route_all(world, RunSetup{});
        const CheckReport judged = verify(board, world.routed());
        require(run.complete() && judged.ok(), std::to_string(layers) + " layers: every connection made and the verifier agrees: " + run.summary(board) + judged.summary());
        if (layers == six) require(run.vias >= 2, "six layers: the ground pads reach their plane through vias");
    }
    Board walled = board_of(1);
    walled.nets.pop_back();
    walled.fixed = {pad(first_net, {wall_inset, outline.y1 / 2}, "A.1"), pad(first_net, {outline.x1 - wall_inset, outline.y1 / 2}, "B.1"),
                    pad(second_net, {outline.x1 / 2, wall_inset}, "A.2"), pad(second_net, {outline.x1 / 2, outline.y1 - wall_inset}, "B.2")};
    World world(walled);
    const RunReport run = route_all(world, RunSetup{});
    const CheckReport judged = verify(walled, world.routed());
    require(!run.complete() && judged.shorts.empty() && judged.clearances.empty() && judged.opens.size() == 1,
            "one layer cannot cross: the router reports the open net and leaves no short: " + run.summary(walled) + judged.summary());
}

Board powered(const Board& bare, const PowerPlan& plan) {
    using namespace fixture;
    Board board = bare;
    for (Item& item : drop_items(bare, plan.drops)) board.fixed.push_back(std::move(item));
    Layer& layer = board.rules.layers[plan.layer];
    layer.kind = LayerKind::plane;
    layer.plane_net = plan.regions.front().net;
    layer.regions = plan.regions;
    for (Region& region : layer.regions) {
        region.clearance = clearance;
        region.least = track_width;
    }
    return board;
}

std::string plan_print(const PowerPlan& plan) {
    std::ostringstream out;
    out << "layer " << plan.layer << "\n";
    for (const Region& region : plan.regions) {
        out << "region " << region.net << " " << region.priority;
        for (const Point& corner : region.outline) out << " " << corner.x << "," << corner.y;
        out << "\n";
    }
    for (const RailReport& rail : plan.rails) {
        out << "rail " << rail.net << " " << rail.pins << " " << rail.joined << " " << rail.regions << " " << static_cast<long long>(rail.area) << " " << rail.current << " " << rail.needed << " "
            << rail.corridor << " " << rail.weakest.x << "," << rail.weakest.y << " " << rail.findings.size();
        for (const std::string& name : rail.stranded) out << " s:" << name;
        out << "\n";
    }
    for (const std::size_t count : plan.disputed) out << "disputed " << count << "\n";
    for (const auto& [tight, other] : plan.pushes) out << "push " << tight << " " << other << "\n";
    return out.str();
}

std::uint64_t text_digest(const std::string& text) {
    using namespace fixture;
    std::uint64_t hash = fnv_offset;
    for (const char letter : text) hash = (hash ^ static_cast<unsigned char>(letter)) * fnv_prime;
    return hash;
}

std::uint64_t plan_digest(const PowerPlan& plan) { return text_digest(plan_print(plan)); }

CheckReport routed_check(const Board& board, const PowerPlan& plan) {
    const Board laid = powered(board, plan);
    World world(laid);
    const RunReport run = route_all(world, RunSetup{});
    require(run.complete(), "the planned board routes completely: " + run.summary(laid));
    return verify(laid, world.routed());
}

void planner_agrees_with_the_check() {
    using namespace fixture;
    Board gated = board_of(six);
    for (Layer& layer : gated.rules.layers) layer.copper = copper;
    gated.fixed.erase(std::remove_if(gated.fixed.begin(), gated.fixed.end(), [](const Item& item) { return item.net != ground; }), gated.fixed.end());
    const Nm gap = 3 * unit;
    gated.fixed.push_back({ItemKind::keepout, no_net, power_layer, power_layer, rectangle({19 * unit, outline.y0, 21 * unit, (outline.y1 - gap) / 2}), 0, "upper wall"});
    gated.fixed.push_back({ItemKind::keepout, no_net, power_layer, power_layer, rectangle({19 * unit, (outline.y1 + gap) / 2, 21 * unit, outline.y1}), 0, "lower wall"});
    gated.fixed.push_back(pad(first_net, {6 * unit, 10 * unit}, "L.1"));
    gated.fixed.push_back(pad(first_net, {6 * unit, 20 * unit}, "L.2"));
    gated.fixed.push_back(pad(first_net, {34 * unit, 15 * unit}, "R.1"));
    gated.pin_current = {{"R.1", 5.0}, {"L.1", -2.5}, {"L.2", -2.5}};
    const PowerPlan choked = plan_power(World(gated), power_layer, {first_net}, power_cell, power_variant(0), plan_rules);
    const CheckReport narrow = routed_check(gated, choked);
    require(!choked.ample() && !narrow.pours.empty(), "five amperes through a 3 mm gap are too narrow to the planner and to the check of the routed copper alike: " + choked.summary(gated) + narrow.summary());
    gated.fixed.erase(std::remove_if(gated.fixed.begin(), gated.fixed.end(), [](const Item& item) { return item.kind == ItemKind::keepout; }), gated.fixed.end());
    const PowerPlan open_board = plan_power(World(gated), power_layer, {first_net}, power_cell, power_variant(0), plan_rules);
    const CheckReport wide = routed_check(gated, open_board);
    require(open_board.ample() && wide.pours.empty(), "on an open layer the planner and the check of the routed copper both find the five amperes wide enough: " + open_board.summary(gated) + wide.summary());
    gated.fixed.push_back({ItemKind::keepout, no_net, power_layer, power_layer, rectangle({30 * unit, 11 * unit, 38 * unit, 19 * unit}), 0, "fence"});
    gated.pin_current = {{"R.1", 0.5}, {"L.1", -0.25}, {"L.2", -0.25}};
    const PowerPlan fenced = plan_power(World(gated), power_layer, {first_net}, power_cell, power_variant(0), plan_rules);
    const CheckReport dropped = routed_check(gated, fenced);
    require(fenced.ample() == dropped.pours.empty() && fenced.rails.front().stranded == std::vector<std::string>{"R.1"},
            "a pin of one via's current that its pour cannot reach is judged by the planner as the check judges the routed copper, from where the router drops its via: " + fenced.summary(gated) +
                dropped.summary());
}

void heavy_pins_drop_where_their_pour_has_room() {
    using namespace fixture;
    Board fenced = board_of(six);
    for (Layer& layer : fenced.rules.layers) layer.copper = copper;
    fenced.fixed.erase(std::remove_if(fenced.fixed.begin(), fenced.fixed.end(), [](const Item& item) { return item.net != ground; }), fenced.fixed.end());
    const Box fence{30 * unit, 11 * unit, 38 * unit, 19 * unit};
    fenced.fixed.push_back({ItemKind::keepout, no_net, power_layer, power_layer, rectangle(fence), 0, "fence"});
    fenced.fixed.push_back(pad(first_net, {6 * unit, 10 * unit}, "L.1"));
    fenced.fixed.push_back(pad(first_net, {6 * unit, 20 * unit}, "L.2"));
    fenced.fixed.push_back(pad(first_net, {34 * unit, 15 * unit}, "R.1"));
    const double amps = 5;
    fenced.pin_current = {{"R.1", amps}, {"L.1", -amps / 2}, {"L.2", -amps / 2}};
    const PowerPlan plan = plan_power(World(fenced), power_layer, {first_net}, power_cell, power_variant(0), plan_rules);
    const auto dropped = std::find_if(plan.drops.begin(), plan.drops.end(), [](const PinDrop& drop) { return drop.pin == "R.1"; });
    require(dropped != plan.drops.end() && plan.ample(),
            "a pin that feeds five amperes from inside a fence its pour cannot reach takes its current along outer copper to vias beyond the fence, and the plan is wide enough from there: " +
                plan.summary(fenced));
    require(dropped->face == 0 && dropped->width == std::max(width_for(amps, copper, false), track_width) && dropped->vias.size() == vias_for(amps, via_drill),
            "the copper to a planned drop is sized for the pin's current on its own outer layer, with as many vias as the via current table asks for");
    require(std::all_of(dropped->vias.begin(), dropped->vias.end(), [&](Point at) { return at.x < fence.x0 || at.x > fence.x1 || at.y < fence.y0 || at.y > fence.y1; }),
            "the vias of a planned drop stand beyond the fence, where the pour can take them");
    const Board laid = powered(fenced, plan);
    World world(laid);
    const RunReport run = route_all(world, RunSetup{});
    const std::vector<Item> copper_laid = world.routed();
    const CheckReport judged = verify(laid, copper_laid);
    require(run.complete() && judged.pours.empty(), "the router keeps a planned drop as fixed copper and the check finds the pour as wide as the plan did: " + run.summary(laid) + judged.summary());
    require(std::none_of(copper_laid.begin(), copper_laid.end(), [&](const Item& item) {
                return item.kind == ItemKind::via && item.net == first_net && item.shape.core[0].x >= fence.x0 && item.shape.core[0].x <= fence.x1 && item.shape.core[0].y >= fence.y0 &&
                       item.shape.core[0].y <= fence.y1;
            }),
            "the router lays no via of its own for a pin whose current has a planned drop");
    PowerSite beside = power_site(World(fenced), {first_net}, power_cell, plan_rules);
    for (Item item : drop_items(fenced, plan.drops)) {
        if (item.kind != ItemKind::via) continue;
        item.net = second_net;
        beside.held.push_back(item);
    }
    const PowerPlan again = plan_power(World(fenced), beside, power_layer, {first_net}, power_cell, power_variant(0), plan_rules);
    Board both = fenced;
    for (const Item& item : beside.held) both.fixed.push_back(item);
    for (Item& item : drop_items(fenced, again.drops)) both.fixed.push_back(std::move(item));
    const CheckReport crossed = verify(both, {});
    require(std::any_of(again.drops.begin(), again.drops.end(), [](const PinDrop& drop) { return drop.pin == "R.1"; }), "the pin is still given a drop beside the vias another layer holds");
    require(crossed.shorts.empty() && crossed.clearances.empty() && crossed.holes.empty(),
            "a pin drop planned on one power layer keeps clear of the drops another power layer already holds, as the board's own copper: " + crossed.summary());
}

void fixed_copper_is_judged_like_routed_copper() {
    using namespace fixture;
    Board board = board_of(2);
    board.fixed.clear();
    board.fixed.push_back(pad(first_net, {10 * unit, 10 * unit}, "A.1"));
    board.fixed.push_back(pad(second_net, {20 * unit, 10 * unit}, "B.1"));
    board.fixed.push_back(track(board, first_net, 0, {10 * unit, 10 * unit}, {15 * unit, 10 * unit}));
    board.fixed.push_back(track(board, second_net, 0, {15 * unit, 10 * unit}, {20 * unit, 10 * unit}));
    const CheckReport overlapped = verify(board, {});
    require(overlapped.shorts.size() == 1, "two tracks already on the board, of two nets, that touch are a short the check reports, as it would for routed copper: " + overlapped.summary());
    Board onto_pad = board;
    onto_pad.fixed.pop_back();
    onto_pad.fixed.push_back(track(onto_pad, first_net, 0, {15 * unit, 10 * unit}, {20 * unit, 10 * unit}));
    require(verify(onto_pad, {}).shorts.size() == 1, "a track already on the board that runs onto a pad of another net is a short");
    Board pads_only = board;
    pads_only.fixed.resize(2);
    pads_only.fixed.push_back(pad(second_net, {10 * unit, 10 * unit}, "C.1"));
    require(verify(pads_only, {}).shorts.empty(), "pads against pads are left to the footprints and the layout gates");
}

void drop_vias_spread_until_their_pour_is_wide_enough() {
    using namespace fixture;
    Board fenced = board_of(six);
    for (std::size_t layer = 0; layer < fenced.rules.layers.size(); ++layer) fenced.rules.layers[layer].copper = layer == 0 || layer + 1 == fenced.rules.layers.size() ? copper : half_ounce;
    fenced.rules.vias = {{"through", wide_pad, wide_drill, 0, six - 1}};
    fenced.outline = roomy;
    fenced.fixed.erase(std::remove_if(fenced.fixed.begin(), fenced.fixed.end(), [](const Item& item) { return item.net != ground; }), fenced.fixed.end());
    const Box fence{30 * unit, 11 * unit, 38 * unit, 19 * unit};
    fenced.fixed.push_back({ItemKind::keepout, no_net, power_layer, power_layer, rectangle(fence), 0, "fence"});
    fenced.fixed.push_back(pad(first_net, {34 * unit, 15 * unit}, "R.1"));
    const double amps = via_amps(wide_drill) * (static_cast<double>(line_vias - 1) + trickle);
    require(vias_for(amps, wide_drill) == line_vias, "the fixture's pin needs a line of four vias");
    fenced.pin_current = {{"R.1", amps}};
    for (std::size_t load = 1; load <= line_vias; ++load) {
        const std::string name = "L." + std::to_string(load);
        fenced.fixed.push_back(pad(first_net, {6 * unit, static_cast<Nm>(load) * 10 * unit}, name));
        fenced.pin_current[name] = -amps / static_cast<double>(line_vias);
    }
    const PowerPlan plan = plan_power(World(fenced), power_layer, {first_net}, power_cell, power_variant(0), plan_rules);
    const auto dropped = std::find_if(plan.drops.begin(), plan.drops.end(), [](const PinDrop& drop) { return drop.pin == "R.1"; });
    const std::string drop_text = dropped == plan.drops.end() ? std::string("no drop") : std::to_string(dropped->vias.size()) + " vias, " + std::to_string(dropped->has) + " nm around them where " + std::to_string(dropped->needs) + " nm is needed; ";
    require(dropped != plan.drops.end() && dropped->vias.size() == line_vias && dropped->has >= dropped->needs && plan.ample(),
            "a pin whose four vias at the closest pitch leave too little pour around them gets a line of vias spread until the pour around them is as wide as its current needs: " + drop_text +
                plan.summary(fenced));
    const Nm closest = wide_drill + fenced.rules.hole_spacing;
    const Nm across = std::max(std::abs(dropped->vias[1].x - dropped->vias[0].x), std::abs(dropped->vias[1].y - dropped->vias[0].y));
    require(across > closest, "the vias of that drop stand further apart than the closest pitch the hole rules allow");
    const Board laid = powered(fenced, plan);
    World world(laid);
    const RunReport run = route_all(world, RunSetup{});
    const CheckReport judged = verify(laid, world.routed());
    require(run.complete() && judged.pours.empty(), "the check of the routed copper finds the pour around the spread vias wide enough: " + run.summary(laid) + judged.summary());
}

void necks_are_judged_at_the_checks_width() {
    using namespace fixture;
    Board gated = board_of(six);
    for (Layer& layer : gated.rules.layers) layer.copper = copper;
    gated.fixed.erase(std::remove_if(gated.fixed.begin(), gated.fixed.end(), [](const Item& item) { return item.net != ground; }), gated.fixed.end());
    gated.fixed.push_back(pad(first_net, {6 * unit, 10 * unit}, "L.1"));
    gated.fixed.push_back(pad(first_net, {6 * unit, 20 * unit}, "L.2"));
    gated.fixed.push_back(pad(first_net, {34 * unit, 15 * unit}, "R.1"));
    const double amps = 5;
    gated.pin_current = {{"R.1", amps}, {"L.1", -amps / 2}, {"L.2", -amps / 2}};
    const Nm needs = width_for(amps, copper, true), hole = via_pad + 2 * clearance + track_width;
    bool margin = false;
    for (Nm gap = needs - unit; gap <= needs + 2 * hole; gap += neck_step) {
        Board walled = gated;
        walled.fixed.push_back({ItemKind::keepout, no_net, power_layer, power_layer, rectangle({19 * unit, outline.y0, 21 * unit, (outline.y1 - gap) / 2}), 0, "upper wall"});
        walled.fixed.push_back({ItemKind::keepout, no_net, power_layer, power_layer, rectangle({19 * unit, (outline.y1 + gap) / 2, 21 * unit, outline.y1}), 0, "lower wall"});
        const PowerPlan plan = plan_power(World(walled), power_layer, {first_net}, power_cell, power_variant(0), plan_rules);
        const CheckReport judged = routed_check(walled, plan);
        require(plan.ample() == judged.pours.empty(), "through a gap " + std::to_string(static_cast<double>(gap) / unit) + " mm wide the planner and the check of the routed copper judge the pour alike: " +
                                                          plan.summary(walled) + judged.summary());
        margin = margin || (plan.ample() && gap < needs + hole);
    }
    require(margin, "a gap narrower than the width the current needs plus the hole of one via of another net still passes the planner once the check passes it");
}

Board crowded_board() {
    using namespace fixture;
    Board board = board_of(six);
    for (Layer& layer : board.rules.layers) layer.copper = copper;
    board.nets = {{"first", 0}, {"second", 0}, {"ground", 0}, {"third", 0}, {"fourth", 0}};
    board.fixed.erase(std::remove_if(board.fixed.begin(), board.fixed.end(), [](const Item& item) { return item.net != ground; }), board.fixed.end());
    board.fixed.push_back({ItemKind::keepout, no_net, power_layer, power_layer, rectangle({19 * unit, outline.y0, 21 * unit, 11 * unit}), 0, "upper wall"});
    board.fixed.push_back({ItemKind::keepout, no_net, power_layer, power_layer, rectangle({19 * unit, 16 * unit, 21 * unit, 19 * unit}), 0, "middle wall"});
    board.fixed.push_back({ItemKind::keepout, no_net, power_layer, power_layer, rectangle({19 * unit, 24 * unit, 21 * unit, outline.y1}), 0, "lower wall"});
    const std::vector<std::tuple<int, Point, std::string, double>> pins{
        {first_net, {4 * unit, 6 * unit}, "A.1", 3.0},   {first_net, {36 * unit, 22 * unit}, "A.2", -2.0}, {first_net, {34 * unit, 6 * unit}, "A.3", -1.0},
        {second_net, {4 * unit, 22 * unit}, "B.1", 2.5}, {second_net, {36 * unit, 8 * unit}, "B.2", -2.5},
        {third, {12 * unit, 3 * unit}, "C.1", 2.0},      {third, {28 * unit, 27 * unit}, "C.2", -1.0},     {third, {30 * unit, 14 * unit}, "C.3", -1.0},
        {fourth, {12 * unit, 27 * unit}, "D.1", 1.5},    {fourth, {28 * unit, 3 * unit}, "D.2", -1.5},     {fourth, {24 * unit, 14 * unit}, "D.3", 0.0}};
    for (const auto& [net, at, owner, amps] : pins) {
        board.fixed.push_back(pad(net, at, owner));
        if (amps != 0) board.pin_current[owner] = amps;
    }
    return board;
}

void power_layer_is_shared() {
    using namespace fixture;
    Board crossed = board_of(six);
    crossed.fixed.erase(std::remove_if(crossed.fixed.begin(), crossed.fixed.end(), [](const Item& item) { return item.net != ground; }), crossed.fixed.end());
    for (const Nm y : {5 * unit, 12 * unit, 19 * unit, 26 * unit}) {
        crossed.fixed.push_back(pad(first_net, {6 * unit, y}, "L." + std::to_string(y / unit)));
        crossed.fixed.push_back(pad(first_net, {34 * unit, y}, "R." + std::to_string(y / unit)));
    }
    for (const Nm x : {14 * unit, 20 * unit, 26 * unit}) {
        crossed.fixed.push_back(pad(second_net, {x, 4 * unit}, "T." + std::to_string(x / unit)));
        crossed.fixed.push_back(pad(second_net, {x, 27 * unit}, "B." + std::to_string(x / unit)));
    }
    const PowerPlan plan = plan_power(World(crossed), power_layer, {first_net, second_net}, power_cell, power_variant(0), plan_rules);
    require(plan.rails.size() == 2 && plan.regions.size() == 2, "two rails share the power layer, each in one region: " + plan.summary(crossed));
    for (const RailReport& rail : plan.rails)
        require(rail.joined == rail.pins && rail.regions == 1 && rail.stranded.empty(), "rails whose pins lie crosswise both keep every pin: " + plan.summary(crossed));
    const Board laid = powered(crossed, plan);
    for (const Item& item : laid.fixed) {
        if (item.kind != ItemKind::pad || item.net == ground) continue;
        const Box bound = item.shape.bound();
        require(laid.rules.layers[power_layer].net_at({(bound.x0 + bound.x1) / 2, (bound.y0 + bound.y1) / 2}) == item.net, item.owner + " lies over the copper of its own rail");
    }
    World world(laid);
    const RunReport run = route_all(world, RunSetup{});
    const CheckReport judged = verify(laid, world.routed());
    require(run.complete() && judged.ok() && run.vias >= plan.rails.front().pins + plan.rails.back().pins,
            "every rail pin reaches its region through a via and the verifier agrees: " + run.summary(laid) + judged.summary());

    Board walled = board_of(six);
    walled.fixed.erase(std::remove_if(walled.fixed.begin(), walled.fixed.end(), [](const Item& item) { return item.net != ground; }), walled.fixed.end());
    for (Nm y = unit; y < outline.y1; y += 2 * unit) walled.fixed.push_back(pad(first_net, {20 * unit, y}, "W." + std::to_string(y / unit)));
    walled.fixed.push_back(pad(second_net, {6 * unit, 8 * unit}, "L.1"));
    walled.fixed.push_back(pad(second_net, {6 * unit, 22 * unit}, "L.2"));
    walled.fixed.push_back(pad(second_net, {34 * unit, 15 * unit}, "R.1"));
    const PowerPlan split = plan_power(World(walled), power_layer, {first_net, second_net}, power_cell, power_variant(0), plan_rules);
    const RailReport& wall = split.rails.front();
    const RailReport& cut = split.rails.back();
    require(wall.joined == wall.pins && cut.joined == 2 && cut.stranded == std::vector<std::string>{"R.1"},
            "a rail cut in two by another keeps the side with more pins and names the pin left for a track: " + split.summary(walled));
    const Board halved = powered(walled, split);
    World second(halved);
    const RunReport tracked = route_all(second, RunSetup{});
    const CheckReport checked = verify(halved, second.routed());
    require(tracked.complete() && checked.ok(), "the pin left out is joined to its rail by a track: " + tracked.summary(halved) + checked.summary());
    const Nm outer_amp = width_for(1, copper, false), inner_amp = width_for(1, copper, true);
    require(outer_amp > 29 * unit / 100 && outer_amp < 31 * unit / 100, "one ampere on an outer ounce of copper needs 0.30 mm by IPC-2221, not " + std::to_string(outer_amp) + " nm");
    require(inner_amp > 77 * unit / 100 && inner_amp < 79 * unit / 100, "the same ampere inside the board needs 0.78 mm, not " + std::to_string(inner_amp) + " nm");
    require(width_for(0, 0, true) == 0, "a net with no stated current asks for no width");
    refuses([&] { width_for(40, copper, false); }, "a current beyond the IPC-2221 curves is refused");
    refuses([&] { width_for(1, 0, true); }, "a current on a layer of unstated copper thickness is refused");
    Board gated = board_of(six);
    for (Layer& layer : gated.rules.layers) layer.copper = copper;
    gated.fixed.erase(std::remove_if(gated.fixed.begin(), gated.fixed.end(), [](const Item& item) { return item.net != ground; }), gated.fixed.end());
    const Nm gap = 3 * unit;
    gated.fixed.push_back({ItemKind::keepout, no_net, power_layer, power_layer, rectangle({19 * unit, outline.y0, 21 * unit, (outline.y1 - gap) / 2}), 0, "upper wall"});
    gated.fixed.push_back({ItemKind::keepout, no_net, power_layer, power_layer, rectangle({19 * unit, (outline.y1 + gap) / 2, 21 * unit, outline.y1}), 0, "lower wall"});
    gated.fixed.push_back(pad(first_net, {6 * unit, 10 * unit}, "L.1"));
    gated.fixed.push_back(pad(first_net, {6 * unit, 20 * unit}, "L.2"));
    gated.fixed.push_back(pad(first_net, {34 * unit, 15 * unit}, "R.1"));
    const PowerPlan slim = plan_power(World(gated), power_layer, {first_net}, power_cell, power_variant(0), plan_rules);
    require(slim.rails.front().joined == 3 && slim.rails.front().current == 0 && slim.ample(), "a rail of unstated current passes a 3 mm gap at the least width: " + slim.summary(gated));
    gated.pin_current = {{"R.1", 5.0}, {"L.1", -2.5}, {"L.2", -2.5}};
    const PowerPlan choked = plan_power(World(gated), power_layer, {first_net}, power_cell, power_variant(0), plan_rules);
    const RailReport& heavy = choked.rails.front();
    require(heavy.joined == 3 && heavy.current == 5 && !choked.ample() && heavy.needed > gap && heavy.corridor <= gap && std::abs(heavy.weakest.x - 20 * unit) <= gap,
            "five amperes through a 3 mm gap are reported as too narrow, at the gap: " + choked.summary(gated));
    gated.fixed.erase(std::remove_if(gated.fixed.begin(), gated.fixed.end(), [](const Item& item) { return item.kind == ItemKind::keepout; }), gated.fixed.end());
    const PowerPlan open_board = plan_power(World(gated), power_layer, {first_net}, power_cell, power_variant(0), plan_rules);
    require(open_board.rails.front().joined == 3 && open_board.ample(), "on an open layer the same five amperes get copper wide enough everywhere: " + open_board.summary(gated));
    gated.pin_current = {{"R.1", 5.0}, {"L.1", -4.9}, {"L.2", -0.1}};
    const PowerPlan uneven = plan_power(World(gated), power_layer, {second_net, first_net}, power_cell, power_variant(0), plan_rules);
    require(uneven.ample() && uneven.rails.back().current == 5, "the copper is sized stretch by stretch, for the current that passes each: " + uneven.summary(gated));
    const auto squeezed_through = [&](Nm opening) {
        Board squeezed = board_of(six);
        for (Layer& layer : squeezed.rules.layers) layer.copper = copper;
        squeezed.fixed.erase(std::remove_if(squeezed.fixed.begin(), squeezed.fixed.end(), [](const Item& item) { return item.net != ground; }), squeezed.fixed.end());
        squeezed.fixed.push_back({ItemKind::keepout, no_net, power_layer, power_layer, rectangle({15 * unit, outline.y0, 25 * unit, (outline.y1 - opening) / 2}), 0, "upper wall"});
        squeezed.fixed.push_back({ItemKind::keepout, no_net, power_layer, power_layer, rectangle({15 * unit, (outline.y1 + opening) / 2, 25 * unit, outline.y1}), 0, "lower wall"});
        squeezed.fixed.push_back(pad(first_net, {6 * unit, 14 * unit}, "L.1"));
        squeezed.fixed.push_back(pad(first_net, {34 * unit, 14 * unit}, "R.1"));
        squeezed.fixed.push_back(pad(second_net, {6 * unit, 17 * unit}, "L.2"));
        squeezed.fixed.push_back(pad(second_net, {34 * unit, 17 * unit}, "R.2"));
        squeezed.pin_current = {{"R.1", squeeze_amps}, {"L.1", -squeeze_amps}, {"R.2", squeeze_amps}, {"L.2", -squeeze_amps}};
        const PowerPlan both = plan_power(World(squeezed), power_layer, {first_net, second_net}, power_cell, power_variant(0), plan_rules);
        return std::make_pair(both, both.summary(squeezed));
    };
    const auto [roomy, roomy_text] = squeezed_through(10 * unit);
    require(roomy.ample() && roomy.pushes.size() == 1, "of two loaded rails through one opening, the one left too narrow takes a cell from the other, which can spare it, and both are wide enough: " + roomy_text);
    const auto [cramped, cramped_text] = squeezed_through(8 * unit);
    require(!cramped.ample() && cramped.rails.front().needed == 0 && cramped.rails.back().needed > cramped.rails.back().corridor,
            "where the opening cannot hold both, a rail gives no width it needs itself and the other is reported too narrow: " + cramped_text);
    Board fenced_board = board_of(six);
    for (Layer& layer : fenced_board.rules.layers) layer.copper = copper;
    fenced_board.fixed.erase(std::remove_if(fenced_board.fixed.begin(), fenced_board.fixed.end(), [](const Item& item) { return item.net != ground; }), fenced_board.fixed.end());
    fenced_board.fixed.push_back({ItemKind::keepout, no_net, power_layer, power_layer, rectangle({22 * unit, 3 * unit, outline.x1, 27 * unit}), 0, "fence"});
    fenced_board.fixed.push_back(pad(first_net, {6 * unit, 10 * unit}, "L.1"));
    fenced_board.fixed.push_back(pad(first_net, {6 * unit, 20 * unit}, "L.2"));
    fenced_board.fixed.push_back(pad(first_net, {34 * unit, 15 * unit}, "R.1"));
    fenced_board.pin_current = {{"R.1", 5.0}, {"L.1", -2.5}, {"L.2", -2.5}};
    const PowerPlan fenced = plan_power(World(fenced_board), power_layer, {first_net}, power_cell, power_variant(0), plan_rules);
    require(!fenced.ample() && fenced.rails.front().stranded == std::vector<std::string>{"R.1"} && fenced.summary(fenced_board).find("R.1 carry 5.000000 A, which needs 10 vias") != std::string::npos,
            "a pin that feeds five amperes through several vias but stands farther from its pour than the width of copper its current needs, so that no planned drop reaches it, is not passed, never left to the check of the routed copper: " + fenced.summary(fenced_board));
    fenced_board.pin_current = {{"R.1", 0.05}, {"L.1", -0.025}, {"L.2", -0.025}};
    const PowerPlan light = plan_power(World(fenced_board), power_layer, {first_net}, power_cell, power_variant(0), plan_rules);
    require(light.ample() && light.rails.front().findings.empty(), "a current the pour's narrowest copper holds needs no measured path: " + light.summary(fenced_board));
    fenced_board.pin_current = {{"L.1", -2.5}, {"L.2", -2.5}};
    const PowerPlan unfed = plan_power(World(fenced_board), power_layer, {first_net}, power_cell, power_variant(0), plan_rules);
    require(!unfed.ample() && unfed.summary(fenced_board).find("joins no pin that feeds it") != std::string::npos,
            "a rail whose loads are stated but no pin feeds it is not measured and not wide enough, as the check of the routed copper would find: " + unfed.summary(fenced_board));
    require(std::abs(via_amps(12 * static_cast<Nm>(constants::mil_length.value)) - constants::via_ratings[3].amps.value) < 1e-9 && via_amps(3 * unit / 10) > constants::via_ratings[2].amps.value &&
                via_amps(3 * unit / 10) < constants::via_ratings[3].amps.value && vias_for(0, 3 * unit / 10) == 1 && vias_for(2, 3 * unit / 10) == 3,
            "a 0.3 mm via carries a little under the table's 12 mil figure, so two amperes need three of them");
    refuses([&] { via_amps(unit / 10); }, "a hole smaller than any the via table rates is refused");
    Board fed = board_of(six);
    fed.rules.vias.front().drill = 3 * unit / 10;
    for (Layer& layer : fed.rules.layers) layer.copper = copper;
    fed.fixed.erase(std::remove_if(fed.fixed.begin(), fed.fixed.end(), [](const Item& item) { return item.net != ground; }), fed.fixed.end());
    fed.fixed.push_back(pad(first_net, {10 * unit, 10 * unit}, "L.1"));
    fed.fixed.push_back(pad(first_net, {30 * unit, 10 * unit}, "J.1"));
    fed.pin_current = {{"L.1", 2.0}, {"J.1", -2.0}};
    const PowerPlan rail = plan_power(World(fed), power_layer, {first_net}, power_cell, power_variant(0), plan_rules);
    const Board fed_laid = powered(fed, rail);
    World heavy_world(fed_laid);
    const RunReport heavy_run = route_all(heavy_world, RunSetup{});
    const CheckReport heavy_check = verify(fed_laid, heavy_world.routed());
    std::vector<Point> rail_vias;
    Nm widest = 0;
    for (const Item& item : heavy_world.routed()) {
        if (item.net != first_net) continue;
        if (item.kind == ItemKind::via) rail_vias.push_back(item.shape.core[0]);
        else widest = std::max(widest, 2 * item.shape.radius);
    }
    require(heavy_run.complete() && heavy_check.ok() && rail_vias.size() == 6, "a pin that carries two amperes gets three vias into its rail, at each end: " + heavy_run.summary(fed_laid) + heavy_check.summary());
    for (std::size_t one = 0; one < rail_vias.size(); ++one)
        for (std::size_t other = one + 1; other < rail_vias.size(); ++other)
            require(length_of(rail_vias[one], rail_vias[other]) >= static_cast<double>(fed.rules.vias.front().drill + fed.rules.hole_spacing), "the vias of one pin are separate holes");
    require(widest == 0 || widest >= width_for(2, copper, false),
            "a pin's vias stand against its pad where the board lets them, and any track from such a pin to its vias is as wide as two amperes need on an outer layer");
    std::vector<Item> thinned = heavy_world.routed();
    bool dropped = false;
    thinned.erase(std::remove_if(thinned.begin(), thinned.end(), [&](const Item& item) {
        if (dropped || item.net != first_net || item.kind != ItemKind::via) return false;
        dropped = true;
        return true;
    }), thinned.end());
    const CheckReport short_of_vias = verify(fed_laid, thinned);
    require(short_of_vias.starved.size() == 1 && !short_of_vias.ok(), "the check counts a pin's vias against its current: " + short_of_vias.summary());
    std::vector<Item> narrowed = heavy_world.routed();
    const Point pin{10 * unit, 10 * unit}, moved{10 * unit, 13 * unit};
    for (Item& item : narrowed)
        if (item.net == first_net && item.kind == ItemKind::track) item.shape.radius = track_width / 4;
    for (Item& item : narrowed)
        if (item.net == first_net && item.kind == ItemKind::via && length_of(item.shape.core[0], pin) < static_cast<double>(unit)) {
            item = via(fed_laid, first_net, moved);
            break;
        }
    narrowed.push_back(track(fed_laid, first_net, 0, pin, moved));
    narrowed.back().shape.radius = track_width / 4;
    require(!verify(fed_laid, narrowed).starved.empty(), "the check measures a pin's track against its current");
    Board twinned = fed_laid;
    twinned.fixed.push_back(pad(first_net, {10 * unit, 13 * unit}, "M.1"));
    twinned.pin_current["M.1"] = 2.0;
    std::vector<Item> bridged = heavy_world.routed();
    bridged.push_back(track(twinned, first_net, 0, {10 * unit, 10 * unit}, {10 * unit, 13 * unit}));
    const CheckReport shared = verify(twinned, bridged);
    require(std::any_of(shared.starved.begin(), shared.starved.end(), [](const std::string& row) { return row.find("L.1, M.1 carry 4.0") != std::string::npos; }),
            "two pins joined by a track are counted together against the vias they share: " + shared.summary());
    require(heavy_check.pours.empty(), "the routed copper of a planned rail is wide enough for its two amperes: " + heavy_check.summary());
    Board necked_rail = fed_laid;
    Region& poured = necked_rail.rules.layers[power_layer].regions.front();
    const Nm neck_low = 19 * unit / 2, neck_high = 39 * unit / 4;
    poured.outline = {{unit, unit}, {19 * unit, unit}, {19 * unit, neck_low}, {21 * unit, neck_low}, {21 * unit, unit}, {39 * unit, unit}, {39 * unit, 29 * unit}, {21 * unit, 29 * unit},
                      {21 * unit, neck_high}, {19 * unit, neck_high}, {19 * unit, 29 * unit}, {unit, 29 * unit}};
    const CheckReport choked_check = verify(necked_rail, heavy_world.routed());
    require(std::any_of(choked_check.pours.begin(), choked_check.pours.end(), [](const std::string& row) { return row.find("crosses copper") != std::string::npos; }) && !choked_check.ok(), "the check measures the routed pour between the pins that carry its current and reports a neck too narrow: " + choked_check.summary());
    Board strung = board_of(2);
    for (Layer& layer : strung.rules.layers) layer.copper = copper;
    strung.pin_current = {{"A.1", 5.0}, {"B.1", -5.0}};
    const Nm full = width_for(5, copper, false);
    const Item thin{ItemKind::track, first_net, 0, 0, capsule(left, right, pad_half), 0, {}, 0};
    require(full > 2 * pad_half && !verify(strung, {thin}).starved.empty(), "a track as narrow as its pad but longer than the neck by the pad is too narrow for five amperes");
    const Point neck_left{left.x + 2 * unit, left.y}, neck_right{right.x - 2 * unit, right.y};
    const std::vector<Item> stepped{{ItemKind::track, first_net, 0, 0, capsule(left, neck_left, pad_half), 0, {}, 0},
                                    {ItemKind::track, first_net, 0, 0, capsule(neck_left, neck_right, full / 2 + unit / 100), 0, {}, 0},
                                    {ItemKind::track, first_net, 0, 0, capsule(neck_right, right, pad_half), 0, {}, 0}};
    require(verify(strung, stepped).starved.empty(), "a track may be as narrow as its pad within the neck next to it and must be full width beyond: " + verify(strung, stepped).summary());
    Board parted = board_of(six);
    parted.nets = {{"signal", 0}, {"rail left", 0}, {"ground", 0}, {"rail right", 0}};
    const int rail_left = 1, rail_right = 3;
    parted.rules.layers[power_layer] = Layer{"power", LayerKind::plane, rail_left};
    parted.rules.layers[power_layer].regions = {Region{rail_left, {{unit, unit}, {19 * unit, unit}, {19 * unit, 29 * unit}, {unit, 29 * unit}}, 1, clearance, track_width},
                                               Region{rail_right, {{21 * unit, unit}, {39 * unit, unit}, {39 * unit, 29 * unit}, {21 * unit, 29 * unit}}, 1, clearance, track_width}};
    for (std::size_t layer = 0; layer + 1 < six; ++layer) parted.rules.layers[layer].below = layer == 2 || layer == 3 ? unit / 10 : unit / 2;
    const std::size_t last = six - 1;
    parted.fixed = {pad(first_net, {5 * unit, 15 * unit}, "A.1", 0, last), pad(first_net, {35 * unit, 15 * unit}, "B.1", 0, last), pad(ground, {5 * unit, 5 * unit}, "C.1")};
    parted.fixed.push_back({ItemKind::keepout, no_net, 0, 0, rectangle({39 * unit / 2, outline.y0, 41 * unit / 2, outline.y1}), 0, "front fence"});
    parted.fixed.push_back({ItemKind::keepout, no_net, last, last, rectangle({39 * unit / 2, outline.y0, 41 * unit / 2, outline.y1}), 0, "rear fence"});
    require(parted.reference_of(2) == std::optional<std::size_t>(power_layer) && parted.reference_of(0) == std::optional<std::size_t>(plane_layer),
            "a signal layer takes the plane nearest through the dielectric as its reference");
    require(parted.ground_under(2, {5 * unit, 15 * unit}) != parted.ground_under(2, {35 * unit, 15 * unit}) && parted.ground_under(2, {20 * unit, 15 * unit}) < 0 &&
                parted.ground_under(0, {5 * unit, 15 * unit}) == parted.ground_under(0, {35 * unit, 15 * unit}),
            "two pours of the power layer are two references for the layer beside it, and the gap between them is none");
    World free_world(parted);
    const RunReport crossing = route_all(free_world, RunSetup{});
    const CheckReport crossing_check = verify(parted, free_world.routed());
    require(crossing.complete() && crossing_check.ok(), "a net that needs no continuous reference runs on the inner layer across the gap between two pours: " + crossing.summary(parted) + crossing_check.summary());
    Board held = parted;
    held.nets[first_net].bound = true;
    const CheckReport told_off = verify(held, free_world.routed());
    require(told_off.splits.size() == 1 && !told_off.ok(), "the check reports the same copper when the net needs a continuous reference: " + told_off.summary());
    World held_world(held);
    const RunReport stays = route_all(held_world, RunSetup{});
    const CheckReport stays_check = verify(held, held_world.routed());
    require(!stays.complete() && stays_check.splits.empty(), "such a net is left open rather than taken across the gap: " + stays.summary(held) + stays_check.summary());
    Board gapped = held;
    gapped.rules.layers[power_layer].regions = {Region{rail_left, {{unit, unit}, {39 * unit, unit}, {39 * unit, 29 * unit}, {unit, 29 * unit}}, 1, clearance, track_width}};
    gapped.rules.layers[power_layer].voids = {Box{30 * unit, 10 * unit, 39 * unit, 20 * unit}};
    World gapped_world(gapped);
    const RunReport enters = route_all(gapped_world, RunSetup{});
    const CheckReport enters_check = verify(gapped, gapped_world.routed());
    require(enters.complete() && enters_check.splits.empty() && enters_check.ok(),
            "a net held to its reference may leave it into a stated gap of the plane that holds one of its own pads: " + enters.summary(gapped) + enters_check.summary());
    Board barred = gapped;
    barred.rules.layers[power_layer].voids = {Box{15 * unit, unit, 25 * unit, 29 * unit}};
    const Item into_own{ItemKind::track, first_net, 2, 2, capsule({25 * unit, 15 * unit}, {35 * unit, 15 * unit}, track_width / 2), 0, {}, 0};
    const Item into_bare{ItemKind::track, first_net, 2, 2, capsule({10 * unit, 15 * unit}, {20 * unit, 15 * unit}, track_width / 2), 0, {}, 0};
    require(verify(gapped, {into_own}).splits.empty() && verify(barred, {into_bare}).splits.size() == 1,
            "the check passes a track that enters the gap holding its own pad and reports one that enters a gap holding none");
    Board sensed = board_of(six);
    sensed.fixed.erase(std::remove_if(sensed.fixed.begin(), sensed.fixed.end(), [](const Item& item) { return item.net != ground; }), sensed.fixed.end());
    sensed.fixed.push_back(pad(first_net, {8 * unit, 10 * unit}, "L.1"));
    sensed.fixed.push_back(pad(first_net, {20 * unit, 10 * unit}, "RS.1"));
    sensed.fixed.push_back(pad(first_net, {30 * unit, 22 * unit}, "U.5"));
    const Board on_rail = powered(sensed, plan_power(World(sensed), power_layer, {first_net}, power_cell, power_variant(0), plan_rules));
    World plain(on_rail);
    const RunReport dropped_in = route_all(plain, RunSetup{});
    require(dropped_in.complete() && verify(on_rail, plain.routed()).ok() && dropped_in.vias >= 3, "with nothing said, each pin of a rail drops into the rail's pour where it stands: " + dropped_in.summary(on_rail));
    Board kelvin = on_rail;
    kelvin.taps = {{"U.5", "RS.1"}};
    const CheckReport untapped = verify(kelvin, plain.routed());
    require(untapped.taps.size() == 1 && !untapped.ok(), "the check reports a sense pin that is on the pour instead of at the pad it senses: " + untapped.summary());
    World tapped_world(kelvin);
    const RunReport tapped = route_all(tapped_world, RunSetup{});
    const CheckReport tapped_check = verify(kelvin, tapped_world.routed());
    require(tapped.complete() && tapped_check.ok() && tapped_check.taps.empty(), "a sense pin is taken on its own track to the pad it senses at: " + tapped.summary(kelvin) + tapped_check.summary());
    double sense_track = 0;
    for (const Item& item : tapped_world.routed())
        if (item.net == first_net && item.kind == ItemKind::track && item.shape.count > 1) sense_track += length_of(item.shape.core[0], item.shape.core[1]);
    require(sense_track >= length_of(Point{30 * unit, 22 * unit}, Point{20 * unit, 10 * unit}) - unit, "that track runs the whole way from the sense pin to the pad");
    World alone_world(kelvin);
    RunSetup senses;
    senses.senses_alone = true;
    const RunReport alone = route_all(alone_world, senses);
    std::vector<Item> sense_copper;
    double alone_track = 0;
    for (const std::size_t id : alone.sensed) {
        sense_copper.push_back(alone_world.item(id));
        if (sense_copper.back().kind == ItemKind::track && sense_copper.back().shape.count > 1) alone_track += length_of(sense_copper.back().shape.core[0], sense_copper.back().shape.core[1]);
    }
    require(!sense_copper.empty() && verify(kelvin, sense_copper).taps.empty() && alone_track >= length_of(Point{30 * unit, 22 * unit}, Point{20 * unit, 10 * unit}) - unit &&
                std::all_of(sense_copper.begin(), sense_copper.end(), [](const Item& item) { return item.net == first_net; }) && alone.nets.size() == 1 && alone.nets.front().failure.empty(),
            "the sense stage run alone takes the sense pin to its pad and hands back that copper alone: " + alone.summary(kelvin));
    Board kept_sense = kelvin;
    for (Item item : sense_copper) {
        item.owner = planned_sense;
        kept_sense.fixed.push_back(item);
    }
    World kept_world(kept_sense);
    const RunReport after_kept = route_all(kept_world, RunSetup{});
    const CheckReport kept_check = verify(kept_sense, kept_world.routed());
    require(after_kept.complete() && kept_check.ok(), "a sense track already on the board as fixed copper is taken as laid, and the rest of its net is routed with it: " + after_kept.summary(kept_sense) + kept_check.summary());
    Board unpoured = sensed;
    unpoured.taps = {{"U.5", "RS.1"}};
    World unpoured_world(unpoured);
    const RunReport plain_net = route_all(unpoured_world, RunSetup{});
    const CheckReport plain_check = verify(unpoured, unpoured_world.routed());
    require(plain_net.complete() && plain_check.ok() && plain_check.taps.empty(),
            "a sense pin on a rail that has no pour is still taken on its own track to the pad it senses at: " + plain_net.summary(unpoured) + plain_check.summary());
    Board crowded = kelvin;
    Point on_the_way{};
    double longest = 0;
    for (const Item& item : tapped_world.routed())
        if (item.net == first_net && item.kind == ItemKind::track && item.shape.count > 1 && length_of(item.shape.core[0], item.shape.core[1]) > longest) {
            longest = length_of(item.shape.core[0], item.shape.core[1]);
            on_the_way = {(item.shape.core[0].x + item.shape.core[1].x) / 2, (item.shape.core[0].y + item.shape.core[1].y) / 2};
        }
    crowded.fixed.push_back(pad(first_net, on_the_way, "C.1"));
    const CheckReport across = verify(crowded, tapped_world.routed());
    require(across.taps.size() == 1 && !across.ok(), "the check reports a sense track that touches another pad of its net on the way: " + across.summary());
    World crowded_world(crowded);
    const RunReport apart_run = route_all(crowded_world, RunSetup{});
    const CheckReport apart_check = verify(crowded, crowded_world.routed());
    require(apart_run.complete() && apart_check.ok() && apart_check.taps.empty(),
            "a sense track keeps clear of every other pad and track of its own net and meets them only at the pad it senses at: " + apart_run.summary(crowded) + apart_check.summary());
    refuses([&] {
        RunSetup wrong;
        wrong.taps = {{"U.5", "A.3"}};
        Board copy = on_rail;
        keep_to_layers(copy, wrong);
    }, "a sense pin and the pad it senses at must be on one net");
    refuses([&] { plan_power(World(walled), six, {first_net}, power_cell, power_variant(0), plan_rules); }, "a power plan on a layer the board does not have is refused");
    refuses([&] { plan_power(World(walled), power_layer, {first_net}, 0, power_variant(0), plan_rules); }, "a power plan without a cell size is refused");
}

const char* const sample_board = R"board((kicad_pcb
	(version 20241229)
	(layers
		(0 "F.Cu" signal)
		(1 "In1.Cu" power)
		(2 "In2.Cu" signal)
		(31 "B.Cu" signal)
		(25 "Edge.Cuts" user)
	)
	(net 0 "")
	(net 1 "GND")
	(net 2 "LINK")
	(net 3 "RAIL")
	(gr_rect (start 0 0) (end 30 20) (layer "Edge.Cuts"))
	(footprint "sample:two"
		(layer "F.Cu")
		(at 5 10 90)
		(property "Reference" "U1")
		(pad "1" smd rect (at 0 -1 90) (size 0.6 0.4) (layers "F.Cu") (net 2 "LINK"))
		(pad "2" smd roundrect (at 0 1 90) (size 0.6 0.4) (layers "F.Cu") (roundrect_rratio 0.25) (net 1 "GND"))
		(pad "3" thru_hole circle (at 2 0 90) (size 1.2 1.2) (drill 0.6) (layers "*.Cu") (net 3 "RAIL"))
	)
	(footprint "sample:two"
		(layer "B.Cu")
		(at 25 10)
		(property "Reference" "U2")
		(pad "1" smd rect (at 0 -1) (size 0.6 0.4) (layers "B.Cu") (net 2 "LINK"))
		(pad "2" smd oval (at 0 1) (size 0.8 0.4) (layers "B.Cu") (net 1 "GND"))
		(pad "3" thru_hole circle (at 2 0) (size 1.2 1.2) (drill 0.6) (layers "*.Cu") (net 3 "RAIL"))
		(pad "" np_thru_hole circle (at -3 0) (size 1 1) (drill 1) (layers "*.Cu"))
		(pad "4" thru_hole circle (at -2 6) (size 1.2 1.2) (drill 0.6) (layers "*.Cu") (net 1 "GND"))
	)
	(zone (net 1) (net_name "GND") (layer "In1.Cu") (connect_pads (clearance 0.3)) (fill yes (thermal_gap 0.5) (thermal_bridge_width 0.5)) (polygon (pts (xy 0 0) (xy 30 0) (xy 30 20) (xy 0 20))))
	(zone (net 0) (net_name "") (layers "F.Cu") (name "fence") (keepout (tracks not_allowed) (vias allowed)) (polygon (pts (xy 14 0) (xy 16 0) (xy 16 12) (xy 14 12))))
)
)board";

const char* const sample_project = R"project({
 "board": {"design_settings": {"rules": {"min_copper_edge_clearance": 0.3, "min_hole_clearance": 0.2, "min_hole_to_hole": 0.45, "min_track_width": 0.09}}},
 "net_settings": {
  "classes": [
   {"name": "WIDE", "clearance": 0.2, "track_width": 0.4, "via_diameter": 0.6, "via_drill": 0.3},
   {"name": "Default", "clearance": 0.15, "track_width": 0.2, "via_diameter": 0.6, "via_drill": 0.3}
  ],
  "netclass_patterns": [{"netclass": "WIDE", "pattern": "RAIL"}]
 }
})project";

struct SamplePin {
    std::string reference, net;
    double x = 0, y = 0, amps = 0;
};

const std::vector<SamplePin>& sample_rail_pins() {
    static const std::vector<SamplePin> pins{
        {"U1", "RAILA", 4, 6, 3.0},   {"U2", "RAILA", 36, 22, -2.0}, {"U3", "RAILA", 34, 6, -1.0}, {"U4", "RAILB", 4, 22, 2.5},  {"U5", "RAILB", 36, 8, -1.5},
        {"U6", "RAILC", 12, 3, 2.0},  {"U7", "RAILC", 28, 27, -1.0}, {"U8", "RAILC", 30, 14, -1.0}, {"U9", "RAILD", 12, 27, 1.5}, {"U10", "RAILD", 28, 3, -1.0},
        {"U11", "RAILD", 24, 14, -0.5},  {"U12", "RAILA", 16, 15, 0},   {"U13", "RAILB", 20, 4, -1.0},    {"U14", "GND", 20, 26, 0},   {"U15", "GND", 8, 14, 0}};
    return pins;
}

std::string power_sample_board() {
    const std::vector<std::string> copper{"F.Cu", "In1.Cu", "In2.Cu", "In3.Cu", "In4.Cu", "In5.Cu", "In6.Cu", "B.Cu"};
    const std::vector<std::string> nets{"GND", "RAILA", "RAILB", "RAILC", "RAILD"};
    std::ostringstream out;
    out << "(kicad_pcb\n\t(version 20241229)\n\t(layers\n";
    for (std::size_t index = 0; index < copper.size(); ++index) out << "\t\t(" << (index + 1 == copper.size() ? 31 : index) << " \"" << copper[index] << "\" signal)\n";
    out << "\t\t(25 \"Edge.Cuts\" user)\n\t)\n\t(setup\n\t\t(stackup\n";
    for (std::size_t index = 0; index < copper.size(); ++index) {
        out << "\t\t\t(layer \"" << copper[index] << "\" (type \"copper\") (thickness " << (index == 0 || index + 1 == copper.size() ? "0.035" : "0.0152") << "))\n";
        if (index + 1 < copper.size()) out << "\t\t\t(layer \"dielectric " << index + 1 << "\" (type \"core\") (thickness 0.2))\n";
    }
    out << "\t\t)\n\t)\n\t(net 0 \"\")\n";
    for (std::size_t index = 0; index < nets.size(); ++index) out << "\t(net " << index + 1 << " \"" << nets[index] << "\")\n";
    out << "\t(gr_rect (start 0 0) (end 40 30) (layer \"Edge.Cuts\"))\n";
    for (const SamplePin& pin : sample_rail_pins()) {
        const std::size_t number = static_cast<std::size_t>(std::find(nets.begin(), nets.end(), pin.net) - nets.begin()) + 1;
        out << "\t(footprint \"sample:pin\"\n\t\t(layer \"F.Cu\")\n\t\t(at " << pin.x << " " << pin.y << ")\n\t\t(property \"Reference\" \"" << pin.reference << "\")\n\t\t(pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"F.Cu\") (net "
            << number << " \"" << pin.net << "\"))\n\t)\n";
    }
    for (const char* plane : {"In1.Cu", "In6.Cu"})
        out << "\t(zone\n\t\t(net 1)\n\t\t(net_name \"GND\")\n\t\t(layer \"" << plane
            << "\")\n\t\t(connect_pads\n\t\t\t(clearance 0.3)\n\t\t)\n\t\t(fill yes (thermal_gap 0.5) (thermal_bridge_width 0.5))\n\t\t(polygon\n\t\t\t(pts (xy 0 0) (xy 40 0) (xy 40 30) (xy 0 30))\n\t\t)\n\t)\n";
    out << ")\n";
    return out.str();
}

const char* const power_sample_project = R"project({
 "board": {"design_settings": {"rules": {"min_copper_edge_clearance": 0.3, "min_hole_clearance": 0.2, "min_hole_to_hole": 0.45, "min_track_width": 0.09}}},
 "net_settings": {
  "classes": [
   {"name": "POWER", "clearance": 0.2, "track_width": 0.3, "via_diameter": 0.6, "via_drill": 0.3},
   {"name": "Default", "clearance": 0.15, "track_width": 0.2, "via_diameter": 0.6, "via_drill": 0.3}
  ],
  "netclass_patterns": [{"netclass": "POWER", "pattern": "RAILA"}, {"netclass": "POWER", "pattern": "RAILB"}, {"netclass": "POWER", "pattern": "RAILC"}, {"netclass": "POWER", "pattern": "RAILD"}]
 }
})project";

const char* const wide_power_project = R"project({
 "board": {"design_settings": {"rules": {"min_copper_edge_clearance": 0.3, "min_hole_clearance": 0.2, "min_hole_to_hole": 0.45, "min_track_width": 0.09}}},
 "net_settings": {
  "classes": [
   {"name": "POWER", "clearance": 0.2, "track_width": 30, "via_diameter": 0.6, "via_drill": 0.3},
   {"name": "Default", "clearance": 0.15, "track_width": 0.2, "via_diameter": 0.6, "via_drill": 0.3}
  ],
  "netclass_patterns": [{"netclass": "POWER", "pattern": "RAILA"}, {"netclass": "POWER", "pattern": "RAILB"}, {"netclass": "POWER", "pattern": "RAILC"}, {"netclass": "POWER", "pattern": "RAILD"}]
 }
})project";

RunSetup pour_setup(const std::map<std::string, double>& amps) {
    RunSetup setup;
    setup.pin_current = amps;
    setup.pad_vias = false;
    return setup;
}

std::map<std::string, double> sample_rail_amps() {
    std::map<std::string, double> amps;
    for (const SamplePin& pin : sample_rail_pins())
        if (pin.amps != 0) amps[pin.reference + ".1"] = pin.amps;
    return amps;
}

void board_file_is_the_input() {
    using namespace fixture;
    ReadNotes notes;
    const Board board = board_from_pcb(schgen::sexpr_loads(sample_board), schgen::parse_json_text(sample_project), &notes);
    require(board.rules.layers.size() == 4 && notes.planes == 1 && board.rules.layers[1].kind == LayerKind::plane, "four copper layers are read and the inner zone makes its layer a plane");
    require(board.rules.classes.front().name == "Default" && board.rules.classes.size() == 2 && board.nets.size() == 3, "classes and nets come from the two files");
    require(board.rules.classes[board.nets[2].net_class].name == "WIDE" && board.rules.classes[board.nets[1].net_class].name == "Default", "a net takes the class its pattern names");
    require(notes.pads == 8 && notes.keepouts == 1 && notes.footprints == 2, "pads, footprints and track keep-outs are counted");
    const auto pad_named = [&](const std::string& owner) {
        for (const Item& item : board.fixed)
            if (item.owner == owner) return item;
        throw std::runtime_error("route contract failed: no pad " + owner);
    };
    require(pad_named("U2.4").guard == 4 * unit / 5 && pad_named("U2.3").guard == 0 && pad_named("U2.2").guard == 0,
            "a drilled pin of the plane's net is guarded by the zone's thermal gap and clearance; a pin of another net and a surface pad are not");
    const Box turned_pad = pad_named("U1.1").shape.bound();
    require(turned_pad.x0 == 4 * unit - unit / 5 && turned_pad.x1 == 4 * unit + unit / 5 && turned_pad.y0 == 10 * unit - 3 * unit / 10 && turned_pad.y1 == 10 * unit + 3 * unit / 10,
            "a pad of a footprint turned a quarter is where KiCad puts it");
    require(pad_named("U2.1").first == 3 && pad_named("U1.3").first == 0 && pad_named("U1.3").last == 3 && pad_named("U1.3").drill == 3 * unit / 5,
            "a rear pad is on the last layer and a drilled pad on all of them");
    World world(board);
    RunSetup dbg;
    dbg.progress = [](const std::string& line) { std::cerr << "[ways] " << line << "\n"; };
    const RunReport run = route_all(world, dbg);
    const CheckReport judged = verify(board, world.routed());
    require(run.complete() && judged.ok(), "the sample board routes completely: " + run.summary(board) + judged.summary());
    const std::string routed = with_copper(sample_board, board, world.routed());
    const Board again = board_from_pcb(schgen::sexpr_loads(routed), schgen::parse_json_text(sample_project));
    require(again.fixed.size() == board.fixed.size() + world.routed().size(), "the copper written into the board file is read back");
    const CheckReport kept = verify(again, {});
    require(kept.ok(), "the board file with its copper needs nothing more: " + kept.summary());
    const RoutedBoard stands = check_board(routed, schgen::parse_json_text(sample_project), RunSetup{});
    require(stands.complete && stands.left.empty() && stands.board_text == routed, "a routed board file is judged as it stands, with nothing routed and nothing written: " + stands.report);
    const RoutedBoard bare = check_board(sample_board, schgen::parse_json_text(sample_project), RunSetup{});
    require(!bare.complete && bare.left.find("nets open") != std::string::npos, "the same board before routing is judged open: " + bare.report);
    refuses([&] { board_from_pcb(schgen::sexpr_loads("(kicad_pcb (net 1 \"A\"))"), schgen::parse_json_text(sample_project)); }, "a board file without layers is refused");
}

void pairs_run_coupled() {
    using namespace fixture;
    Board board = board_of(2);
    board.rules.classes.push_back({"pair", pair_width, clearance, 0, pair_width, pair_gap});
    board.nets = {{"D_P", 1}, {"D_N", 1}, {"OTHER", 0}};
    const Nm pitch = unit;
    board.fixed = {pad(0, {5 * unit, 10 * unit}, "A.1"), pad(1, {5 * unit, 10 * unit + pitch}, "A.2"), pad(0, {30 * unit, 20 * unit}, "B.1"),
                   pad(1, {30 * unit, 20 * unit + pitch}, "B.2"), pad(2, {17 * unit, 5 * unit}, "C.1"), pad(2, {17 * unit, 25 * unit}, "D.1")};
    World named_only(board);
    const RunReport undeclared = route_all(named_only, RunSetup{});
    require(undeclared.pairs == 0 && undeclared.coupled_pairs == 0,
            "two nets named as a pair in a class with pair geometry are laid as two single nets until the circuits declare them a pair: " + undeclared.summary(board));
    RunSetup declared;
    declared.pairs = {{"D_P", "D_N"}};
    keep_to_layers(board, declared);
    require(board.pairs == std::set<std::pair<int, int>>{{0, 1}}, "a pair the setup declares is a pair of the board");
    World world(board);
    RunSetup dbg;
    dbg.progress = [](const std::string& line) { std::cerr << "[ways] " << line << "\n"; };
    const RunReport run = route_all(world, dbg);
    const CheckReport judged = verify(board, world.routed());
    require(run.pairs == 1 && run.coupled_pairs == 1 && run.complete() && judged.ok(), "a pair is routed coupled and the board completes: " + run.summary(board) + judged.summary());
    std::size_t beside = 0;
    for (const Item& one : world.routed())
        for (const Item& other : world.routed())
            if (one.net == 0 && other.net == 1 && one.shape.count == 2 && other.shape.count == 2 && apart(one.shape, other.shape, pair_gap - pair_slack) &&
                !apart(one.shape, other.shape, pair_gap + pair_slack))
                ++beside;
    require(beside >= 1, "the two tracks of the coupled run keep the stated gap");
    require(run.coupled_length > run.breakout_length, "most of the pair's length is coupled");
    Board through = board;
    through.fixed[2] = pad(0, {30 * unit, 20 * unit}, "B.1", 1, 1);
    through.fixed[3] = pad(1, {30 * unit, 20 * unit + pitch}, "B.2", 1, 1);
    World other_side(through);
    const RunReport crossed = route_all(other_side, RunSetup{});
    const CheckReport crossed_check = verify(through, other_side.routed());
    require(crossed.coupled_pairs == 1 && crossed.complete() && crossed_check.ok(), "a pair whose far pads are on the other face changes layer as a pair: " + crossed.summary(through) + crossed_check.summary());
    std::size_t drilled = 0;
    for (const Item& item : other_side.routed())
        if (item.kind == ItemKind::via && (item.net == 0 || item.net == 1)) ++drilled;
    require(drilled == 2, "the pair changes layer through exactly two vias, one for each net");
    Board swapped = board;
    swapped.fixed[2] = pad(1, {30 * unit, 20 * unit}, "B.1");
    swapped.fixed[3] = pad(0, {30 * unit, 20 * unit + pitch}, "B.2");
    World turned(swapped);
    const RunReport untwisted = route_all(turned, RunSetup{});
    const CheckReport untwisted_check = verify(swapped, turned.routed());
    require(untwisted.coupled_pairs == 1 && untwisted.complete() && untwisted_check.ok(),
            "a pair whose far pads are the other way round still arrives coupled, each track at its own pad: " + untwisted.summary(swapped) + untwisted_check.summary());
    Board nested = board_of(2);
    nested.rules.classes.push_back({"pair", pair_width, clearance, 0, pair_width, pair_gap});
    nested.nets = {{"OUTER_P", 1}, {"OUTER_N", 1}, {"INNER_P", 1}, {"INNER_N", 1}};
    nested.pairs = {{0, 1}, {2, 3}};
    const Nm row = 2 * unit;
    nested.fixed = {pad(0, {5 * unit, 10 * unit}, "A.1"),          pad(2, {5 * unit, 10 * unit + row}, "A.2"),
                    pad(3, {5 * unit, 10 * unit + 2 * row}, "A.3"), pad(1, {5 * unit, 10 * unit + 3 * row}, "A.4"),
                    pad(0, {30 * unit, 8 * unit}, "B.1"),          pad(1, {30 * unit, 8 * unit + row}, "B.2"),
                    pad(2, {30 * unit, 18 * unit}, "C.1"),         pad(3, {30 * unit, 18 * unit + row}, "C.2")};
    World shared_exit(nested);
    const RunReport both = route_all(shared_exit, RunSetup{});
    const CheckReport both_check = verify(nested, shared_exit.routed());
    require(both.pairs == 2 && both.coupled_pairs == 2 && both.complete() && both_check.ok(),
            "two pairs that leave one part between each other's pins are both coupled: " + both.summary(nested) + both_check.summary());
    Board deep = board_of(six);
    deep.rules.classes.push_back({"pair", pair_width, clearance, 0, pair_width, pair_gap});
    deep.nets = {{"D_P", 1}, {"D_N", 1}, {"ground", 0}};
    deep.pairs = {{0, 1}};
    const std::size_t rear = six - 1;
    deep.fixed = {pad(0, {5 * unit, 10 * unit}, "A.1", 0, rear), pad(1, {5 * unit, 10 * unit + 2 * pitch}, "A.2", 0, rear), pad(0, {30 * unit, 20 * unit}, "B.1", 0, rear),
                  pad(1, {30 * unit, 20 * unit + 2 * pitch}, "B.2", 0, rear), pad(2, {17 * unit, 5 * unit}, "C.1")};
    deep.fixed.push_back({ItemKind::keepout, no_net, 0, 0, rectangle({17 * unit, outline.y0, 18 * unit, outline.y1}), 0, "front fence"});
    deep.fixed.push_back({ItemKind::keepout, no_net, rear, rear, rectangle({17 * unit, outline.y0, 18 * unit, outline.y1}), 0, "rear fence"});
    World inner(deep);
    const RunReport buried = route_all(inner, RunSetup{});
    require(buried.coupled_pairs == 1 && buried.complete(), "with both faces fenced a pair on drilled pads runs on an inner layer: " + buried.summary(deep));
    require(!buried.pair_skews.empty() && buried.pair_skews.front().first > unit / 5, "the buried pair differs by more than 0.2 mm when nothing asks for a match: " + buried.pair_skews.front().second);
    Board matched = deep;
    matched.pair_skew = {{"D_N", unit / 5}};
    World evened(matched);
    const RunReport even = route_all(evened, RunSetup{});
    const CheckReport even_check = verify(matched, evened.routed());
    require(even.coupled_pairs == 1 && even.complete() && even_check.ok() && even.unmatched_pairs == 0 && even.pair_skews.front().first <= unit / 5 &&
                even.pair_skews.front().second.find("bumps") != std::string::npos,
            "a pair allowed 0.2 mm of difference gets bumps on its shorter track until it is met: " + even.summary(matched) + even_check.summary());
    double first_copper = 0, second_copper = 0;
    for (const Item& item : evened.routed())
        if (item.kind == ItemKind::track && item.shape.count > 1 && item.net != ground) (item.net == 0 ? first_copper : second_copper) += length_of(item.shape.core[0], item.shape.core[1]);
    require(std::abs(first_copper - second_copper) <= unit / 5, "the copper itself, measured afresh, is matched within the limit");
    Board faced = deep;
    RunSetup outer_only;
    outer_only.class_layers["pair"] = {deep.rules.layers.front().name, deep.rules.layers.back().name};
    keep_to_layers(faced, outer_only);
    World kept(faced);
    const RunReport held = route_all(kept, outer_only);
    require(!held.complete() && held.coupled_pairs == 0, "a pair kept to the two faces is left open rather than run on a layer its width was not solved for: " + held.summary(faced));
    for (const Item& item : kept.routed())
        require(item.kind != ItemKind::track || item.first == 0 || item.first == rear, "no track of a class kept to the faces lies on an inner layer");
    refuses([&] {
        RunSetup wrong;
        wrong.class_layers["absent"] = {deep.rules.layers.front().name};
        Board copy = deep;
        keep_to_layers(copy, wrong);
    }, "keeping a class the board does not have to a layer is refused");
    refuses([&] {
        RunSetup wrong;
        wrong.class_layers["pair"] = {deep.rules.layers[plane_layer].name};
        Board copy = deep;
        keep_to_layers(copy, wrong);
    }, "keeping a class to a plane layer is refused");
    Board two_planes = board_of(six);
    two_planes.rules.layers[six - 2] = Layer{"plane below", LayerKind::plane, ground};
    two_planes.rules.classes.push_back({"pair", pair_width, clearance, 0, pair_width, pair_gap});
    two_planes.nets = {{"D_P", 1}, {"D_N", 1}, {"ground", 0}};
    two_planes.pairs = {{0, 1}};
    two_planes.fixed = {pad(0, {5 * unit, 10 * unit}, "A.1"), pad(1, {5 * unit, 10 * unit + pitch}, "A.2"), pad(0, {30 * unit, 20 * unit}, "B.1", rear, rear),
                        pad(1, {30 * unit, 20 * unit + pitch}, "B.2", rear, rear), pad(ground, {17 * unit, 5 * unit}, "C.1")};
    RunSetup faces_only;
    faces_only.class_layers["pair"] = {two_planes.rules.layers.front().name, two_planes.rules.layers.back().name};
    keep_to_layers(two_planes, faces_only);
    World returned(two_planes);
    const RunReport stitched = route_all(returned, faces_only);
    const CheckReport stitched_check = verify(two_planes, returned.routed());
    std::vector<Point> signal_vias, ground_vias;
    for (const Item& item : returned.routed())
        if (item.kind == ItemKind::via) (item.net == ground ? ground_vias : signal_vias).push_back(item.shape.core[0]);
    require(stitched.coupled_pairs == 1 && stitched.complete() && stitched_check.ok() && stitched.returns == 1 && stitched.bare_changes.empty() && signal_vias.size() == 2 && ground_vias.size() == 3,
            "a pair that goes from one face to the other between two ground planes gets one return via on each side: " + stitched.summary(two_planes) + stitched_check.summary());
    ground_vias.erase(std::remove_if(ground_vias.begin(), ground_vias.end(), [&](const Point& at) { return length_of(at, signal_vias[0]) > constants::return_reach.value; }), ground_vias.end());
    require(ground_vias.size() == 2, "two of the ground vias stand by the pair's vias; the third is the ground pad's own");
    const Point middle{(signal_vias[0].x + signal_vias[1].x) / 2, (signal_vias[0].y + signal_vias[1].y) / 2};
    require(std::abs(ground_vias[0].x + ground_vias[1].x - 2 * middle.x) <= pair_slack && std::abs(ground_vias[0].y + ground_vias[1].y - 2 * middle.y) <= pair_slack,
            "the two return vias stand symmetrically about the pair's own vias");
    for (const Point& at : ground_vias) {
        const double nearest = std::min(length_of(at, signal_vias[0]), length_of(at, signal_vias[1]));
        require(nearest <= constants::return_reach.value, "each return via stands within 200 mil of the pair's via it serves");
    }
    RunSetup told;
    told.class_layers["pair"] = {"signal 0", "signal 5"};
    told.pin_current = {{"L.1", 2.0}, {"J.1", -0.25}};
    told.pair_skew = {{"D_P", unit / 5}};
    told.pairs = {{"D_P", "D_N"}, {"E_P", "E_N"}};
    told.pairs_only = true;
    const RunSetup back = read_setup(schgen::parse_json_text(setup_text(told)));
    require(back.class_layers == told.class_layers && back.pin_current == told.pin_current && back.pair_skew == told.pair_skew && back.pairs == told.pairs && back.pairs_only && back.passes == told.passes &&
                back.search.pitch == told.search.pitch && back.search.budget == told.search.budget,
            "a route setup written out reads back the same: " + setup_text(told));
    const auto refused_pairs = [&](const std::vector<std::pair<std::string, std::string>>& pairs, std::size_t first_class, std::size_t ground_class, const std::string& what) {
        refuses([&] {
            Board copy = deep;
            copy.nets[0].net_class = first_class;
            copy.nets[2].net_class = ground_class;
            RunSetup wrong;
            wrong.pairs = pairs;
            keep_to_layers(copy, wrong);
        }, what);
    };
    refused_pairs({{"D_P", "ABSENT"}}, 1, 0, "a declared pair naming a net the board does not have is refused");
    refused_pairs({{"D_P", "ground"}}, 1, 0, "a declared pair whose two nets are in different net classes is refused");
    refused_pairs({{"D_P", "ground"}}, 0, 0, "a declared pair in a class with no pair geometry is refused");
    refused_pairs({{"D_P", "D_N"}, {"D_N", "ground"}}, 1, 1, "a net declared in two pairs is refused");
    refused_pairs({{"D_P", "D_P"}}, 1, 1, "a net declared as a pair with itself is refused");
}


void pairs_leave_a_dense_row_coupled() {
    using namespace fixture;
    const Nm row_pitch = 2 * unit / 5, long_half = 7 * unit / 20, short_half = unit / 10, column_apart = 271 * unit / 100, far_pitch = 2 * unit;
    const Point first_column{20 * unit, 10 * unit};
    const int rows = 16, first_named_row = 4;
    using Far = std::tuple<std::string, Point, std::string>;
    const auto row_of = [&](const std::vector<std::string>& row_nets, const std::vector<std::pair<std::string, std::string>>& pairs, const std::vector<Far>& far, Nm gap) {
        Board board = board_of(2);
        board.rules.classes.push_back({"pair", pair_width, clearance, 0, pair_width, gap});
        board.nets.clear();
        for (const std::string& name : row_nets)
            board.nets.push_back({name, std::any_of(pairs.begin(), pairs.end(), [&](const auto& pair) { return pair.first == name || pair.second == name; }) ? std::size_t{1} : std::size_t{0}});
        RunSetup declared;
        declared.pairs = pairs;
        keep_to_layers(board, declared);
        const auto net_of = [&](const std::string& name) {
            return static_cast<int>(std::find(row_nets.begin(), row_nets.end(), name) - row_nets.begin());
        };
        board.fixed.clear();
        for (const Nm column : {first_column.x, first_column.x + column_apart})
            for (int row = 0; row < rows; ++row) {
                const Point at{column, first_column.y + row * row_pitch};
                const int slot = row - first_named_row;
                const bool named = column == first_column.x && slot >= 0 && slot < static_cast<int>(row_nets.size());
                board.fixed.push_back({ItemKind::pad, named ? slot : no_net, 0, 0, rectangle({at.x - long_half, at.y - short_half, at.x + long_half, at.y + short_half}), 0,
                                       "J1." + std::to_string(board.fixed.size() + 1)});
            }
        for (const auto& [name, at, owner] : far) board.fixed.push_back(pad(net_of(name), at, owner));
        return board;
    };
    const auto coupled = [&](const Board& board, std::size_t pairs, const std::string& what) {
        World world(board);
        const RunReport run = route_all(world, RunSetup{});
        const CheckReport judged = verify(board, world.routed());
        require(run.pairs == pairs && run.coupled_pairs == pairs && judged.ok(), what + ": " + run.summary(board) + judged.summary());
    };
    const std::vector<Far> outer{{"UP_OUT", {14 * unit, 3 * unit}, "U1.1"}, {"UP_IN", {28 * unit, 3 * unit}, "U2.1"},
                                 {"DOWN_OUT", {14 * unit, 27 * unit}, "D1.1"}, {"DOWN_IN", {28 * unit, 27 * unit}, "D2.1"}};
    std::vector<Far> two = outer;
    two.insert(two.end(), {Far{"A_P", {6 * unit, 3 * unit}, "P1.1"}, Far{"A_N", {6 * unit, 3 * unit + far_pitch}, "P1.2"}, Far{"B_P", {6 * unit, 25 * unit}, "P2.1"},
                           Far{"B_N", {6 * unit, 25 * unit + far_pitch}, "P2.2"}});
    coupled(row_of({"UP_OUT", "UP_IN", "A_P", "A_N", "B_P", "B_N", "DOWN_OUT", "DOWN_IN"}, {{"A_P", "A_N"}, {"B_P", "B_N"}}, two, pair_gap), 2,
            "two pairs on four adjacent pins of a row 0.4 mm apart, with other nets beside them, both leave the row as coupled pairs");
    const Nm wide_gap = 7 * unit / 10, lane_side = short_half + clearance;
    require((pair_width + wide_gap) / 2 > row_pitch * 3 / 2 - lane_side, "the wide pair's outer track would stand in the next pin's lane if it ran in front of its own pins");
    std::vector<Far> hemmed = outer;
    hemmed.insert(hemmed.end(), {Far{"B_P", {6 * unit, 13 * unit}, "P2.1"}, Far{"B_N", {6 * unit, 13 * unit + far_pitch}, "P2.2"}});
    coupled(row_of({"UP_OUT", "UP_IN", "B_P", "B_N", "DOWN_OUT", "DOWN_IN"}, {{"B_P", "B_N"}}, hemmed, wide_gap), 1,
            "a pair too wide to run coupled in front of its pins leaves the row as two straight tracks, each in its own lane, and couples past the lanes' mouth");
}

void straddled_pins_are_guarded() {
    using namespace fixture;
    Board board = board_of(2);
    board.rules.classes.push_back({"pair", pair_width, clearance, 0, pair_width, pair_gap});
    board.nets = {{"D_P", 1}, {"D_N", 1}, {"SUPPLY", 0}};
    board.pairs = {{0, 1}};
    const Nm row = 2 * unit;
    board.fixed = {pad(0, {10 * unit, 10 * unit}, "U1.1"),        pad(2, {10 * unit, 10 * unit + row}, "U1.2"), pad(1, {10 * unit, 10 * unit + 2 * row}, "U1.3"),
                   pad(0, {30 * unit, 12 * unit}, "J1.1"),        pad(1, {30 * unit, 12 * unit + row}, "J1.2"), pad(2, {30 * unit, 26 * unit}, "C1.1")};
    World world(board);
    RunSetup dbg;
    dbg.progress = [](const std::string& line) { std::cerr << "[ways] " << line << "\n"; };
    const RunReport run = route_all(world, dbg);
    const CheckReport judged = verify(board, world.routed());
    require(run.guarded == 1, "a pin between the two pads of a pair is given its via first: " + run.summary(board));
    require(run.coupled_pairs == 1 && run.complete() && judged.ok(), "the pair still couples and the pin between its pads is joined: " + run.summary(board) + judged.summary());
}

void shut_exits_are_named() {
    using namespace fixture;
    const Nm long_half = 2 * unit / 5, short_half = unit / 8, row_pitch = unit / 2;
    const int rows = 4;
    const auto chip = [&](int blocker_net, Point blocker_at) {
        Board board = board_of(2);
        board.nets = {{"SIGNAL", 0}, {"OTHER", 0}};
        board.fixed.clear();
        for (const Nm column : {10 * unit, 14 * unit})
            for (int row = 0; row < rows; ++row) {
                const Point at{column, 10 * unit + row * row_pitch};
                const bool named = column == 10 * unit && row == 1;
                board.fixed.push_back({ItemKind::pad, named ? 0 : no_net, 0, 0, rectangle({at.x - long_half, at.y - short_half, at.x + long_half, at.y + short_half}), 0,
                                       "U1." + std::to_string(board.fixed.size() + 1)});
            }
        board.fixed.push_back({ItemKind::pad, blocker_net, 0, 0,
                               rectangle({blocker_at.x - short_half, blocker_at.y - short_half, blocker_at.x + short_half, blocker_at.y + short_half}), 0, "C1.1"});
        return board;
    };
    const Point ahead{9 * unit, 10 * unit + row_pitch}, far_ahead{7 * unit, 10 * unit + row_pitch};
    const Board blocked = chip(1, ahead);
    const std::vector<ShutExit> shut = shut_exits(World(blocked));
    require(shut.size() == 1 && shut.front().pin == "U1.2" && shut.front().blocker == "pad C1.1", "a pad of another net straight ahead of a crowded pin is named as shutting it");
    const Board own = chip(0, ahead);
    require(shut_exits(World(own)).empty(), "a pad of the pin's own net does not shut its way out");
    const Board clear = chip(1, far_ahead);
    require(shut_exits(World(clear)).empty(), "a pad beyond one via site does not shut the way out");
    Board sensing = chip(0, far_ahead);
    sensing.taps = {{"U1.2", "C1.1"}};
    require(shut_exits(World(sensing)).empty(), "a pin that senses at another pad is not shut by its own pad");
    Board turned = chip(1, ahead);
    turned.fixed.push_back(pad(0, {20 * unit, 20 * unit}, "J1.1"));
    World turned_world(turned);
    const RunReport turned_run = route_all(turned_world, RunSetup{});
    require(turned_run.stubs == 1 && turned_run.complete(), "a crowded pin whose straight way out is shut is given its exit stub on a side that is open: " + turned_run.summary(turned));
}

void plane_pins_join_planted_copper() {
    using namespace fixture;
    const Nm long_half = 2 * unit / 5, short_half = unit / 8, row_pitch = unit / 2;
    const int rows = 4;
    Board board = board_of(six);
    board.fixed.clear();
    for (const Nm column : {10 * unit, 14 * unit})
        for (int row = 0; row < rows; ++row) {
            const Point at{column, 10 * unit + row * row_pitch};
            const bool grounded = column == 10 * unit && row == 1;
            board.fixed.push_back({ItemKind::pad, grounded ? ground : no_net, 0, 0, rectangle({at.x - long_half, at.y - short_half, at.x + long_half, at.y + short_half}), 0,
                                   "U1." + std::to_string(board.fixed.size() + 1)});
        }
    const Point middle{12 * unit, 10 * unit + 3 * row_pitch / 2};
    board.fixed.push_back(pad(ground, middle, "U1.9"));
    board.fixed.push_back({ItemKind::via, ground, 0, six - 1, disc(middle, via_pad / 2), via_drill, "via"});
    World world(board);
    RunSetup dbg;
    dbg.progress = [](const std::string& line) { std::cerr << "[ways] " << line << "\n"; };
    const RunReport run = route_all(world, dbg);
    const std::vector<Item> copper = world.routed();
    const CheckReport judged = verify(board, copper);
    const bool drilled = std::any_of(copper.begin(), copper.end(), [](const Item& item) { return item.kind == ItemKind::via; });
    require(run.complete() && judged.ok() && run.inward == 1 && !drilled,
            "a plane pin facing an exposed pad of its net that already reaches the plane joins it by a track and drills nothing: " + run.summary(board) + judged.summary());
    World paired_world(board);
    RunSetup pairs;
    pairs.pairs_only = true;
    const RunReport before_routing = route_all(paired_world, pairs);
    std::size_t pin = board.fixed.size();
    for (std::size_t id = 0; id < board.fixed.size(); ++id)
        if (board.fixed[id].owner == "U1.2") pin = id;
    const auto joined = std::find_if(before_routing.terminals.begin(), before_routing.terminals.end(), [&](const TerminalState& state) { return state.pad == pin; });
    require(joined != before_routing.terminals.end() && joined->done && !joined->stub.empty(),
            "the stages before routing hand back each pin's stub and whether it already reaches its plane, as the router holds them");
    const Readiness ready = route_ready(board, RunSetup{});
    require(ready.ready() && ready.shut.empty(), "a plane pin its exit stub has already joined to its plane is not searched again from its pad alone: " + ready.report);
    std::size_t lean_pin = board.fixed.size();
    for (std::size_t id = 0; id < board.fixed.size(); ++id)
        if (board.fixed[id].owner == "U1.2") lean_pin = id;
    require(reaches_own_plane(world, ground, {lean_pin}), "a pin whose copper leans on copper of its net that stands in its plane is held by that copper");
    Board bare = board;
    bare.fixed.pop_back();
    World unheld(bare);
    const Box pin_box = bare.fixed[lean_pin].shape.bound();
    unheld.add(track(bare, ground, 0, Point{(pin_box.x0 + pin_box.x1) / 2, (pin_box.y0 + pin_box.y1) / 2}, middle));
    require(!reaches_own_plane(unheld, ground, {lean_pin}), "with the via it leaned on gone, the same copper reaches no plane and its drop must be lifted");
}

void tracks_carry_their_current() {
    using namespace fixture;
    Board board = board_of(six);
    for (Layer& layer : board.rules.layers) layer.copper = copper;
    board.rules.layers[2].copper = copper / 2;
    const Point idle{10 * unit, 20 * unit}, junction{10 * unit, 10 * unit};
    board.fixed = {pad(first_net, left, "A.1"), pad(first_net, right, "B.1"), pad(first_net, idle, "C.1")};
    board.pin_current = {{"A.1", 1.5}, {"B.1", -1.5}};
    World world(board);
    RunSetup dbg;
    dbg.progress = [](const std::string& line) { std::cerr << "[ways] " << line << "\n"; };
    const RunReport run = route_all(world, dbg);
    const std::vector<Item> routed = world.routed();
    const CheckReport judged = verify(board, routed);
    require(run.complete() && judged.ok(), "a net whose pins of stated current are joined by a track of their current, with a branch to a pin of none, passes the check: " + run.summary(board) +
                                               judged.summary());
    const auto meets = [](const Item& one, const Item& other) { return one.first <= other.last && other.first <= one.last && touching(one.shape, other.shape); };
    const auto joins = [&](std::size_t skipped) {
        std::vector<char> reached(routed.size(), 0);
        std::vector<std::size_t> queue;
        for (std::size_t index = 0; index < routed.size(); ++index)
            if (index != skipped && meets(routed[index], board.fixed[0])) {
                reached[index] = 1;
                queue.push_back(index);
            }
        for (std::size_t next = 0; next < queue.size(); ++next)
            for (std::size_t index = 0; index < routed.size(); ++index)
                if (index != skipped && !reached[index] && meets(routed[queue[next]], routed[index])) {
                    reached[index] = 1;
                    queue.push_back(index);
                }
        return std::any_of(queue.begin(), queue.end(), [&](std::size_t index) { return meets(routed[index], board.fixed[1]); });
    };
    std::size_t trunk = 0, branch = 0;
    for (std::size_t index = 0; index < routed.size(); ++index) {
        const Item& item = routed[index];
        if (item.kind != ItemKind::track) continue;
        if (!joins(index)) {
            ++trunk;
            require(2 * item.shape.radius >= carry_width(board, item, 1.5), "every track between the pins of stated current is as wide as their current needs");
        }
        if (meets(item, board.fixed[2])) {
            ++branch;
            require(2 * item.shape.radius == track_width, "the branch to a pin of no stated current is laid at the width of its class");
        }
    }
    require(trunk > 0 && branch > 0, "the routed net has both a trunk and a branch");
    const Nm full = width_for(1.5, copper, false);
    const auto laid = [&](Nm trunk_width, Nm branch_width) {
        return verify(board, {{ItemKind::track, first_net, 0, 0, capsule(left, right, (trunk_width + 1) / 2), 0, {}, 0},
                              {ItemKind::track, first_net, 0, 0, capsule(junction, idle, (branch_width + 1) / 2), 0, {}, 0}});
    };
    require(laid(full, track_width).ok() && laid(full, full).ok(), "a branch to a pin of no stated current may be as narrow as its class or as wide as the trunk");
    const CheckReport narrowed = laid(track_width, full);
    const std::string middle = std::to_string(schgen::layout::to_mm((left.x + right.x) / 2)) + "," + std::to_string(schgen::layout::to_mm(left.y));
    require(narrowed.starved.size() == 1 && narrowed.starved.front().find(middle) != std::string::npos,
            "a trunk narrower than the current between its pins is reported, and the branch from it is not: " + narrowed.summary());
    Board blocked = board;
    for (std::size_t layer : {std::size_t{0}, six - 1})
        blocked.fixed.push_back({ItemKind::keepout, no_net, layer, layer, rectangle({14 * unit, outline.y0, 16 * unit, outline.y1}), 0, "wall"});
    World inner_world(blocked);
    const RunReport inner_run = route_all(inner_world, RunSetup{});
    const CheckReport inner_check = verify(blocked, inner_world.routed());
    Nm inner = 0;
    for (const Item& item : inner_world.routed())
        if (item.kind == ItemKind::track && item.first == 2) inner = std::max(inner, 2 * item.shape.radius);
    require(inner_run.complete() && inner_check.ok(), "a current-carrying net routed past a wall on the outer layers passes the check: " + inner_run.summary(blocked) + inner_check.summary());
    require(inner >= width_for(1.5, copper / 2, true), "a track on an inner layer of thinner copper is as wide as the current needs there");
}
}

void lanes_are_kept_until_left() {
    using namespace fixture;
    Board board = board_of(1);
    board.fixed = {pad(first_net, left, "A.1"), pad(first_net, right, "B.1")};
    const Point mouth{15 * unit, 4 * unit};
    SearchSetup setup;
    setup.lanes = {Lane{Box{14 * unit, 5 * unit, 16 * unit, 15 * unit}, 0, second_net, std::numeric_limits<std::size_t>::max(), mouth}};
    const double straight_run = length_of(left, right);
    World kept(board);
    const SearchResult round = find_path(kept, setup, first_net, {0}, {1});
    require(round.path && round.path->length > straight_run + 2 * static_cast<double>(unit),
            "a track of another net goes round a pin's lane while that pin has not left its stub");
    World gone(board);
    gone.add({ItemKind::track, second_net, 0, 0, capsule(mouth, Point{mouth.x, mouth.y - unit}, track_width / 2), 0, {}, 0});
    const SearchResult through = find_path(gone, setup, first_net, {0}, {1});
    require(through.path && through.path->length <= straight_run, "once the pin's own track has left the stub the lane is open to every net");
}

void plane_lookup_is_exact() {
    using namespace fixture;
    Board board = board_of(six);
    board.nets = {{"signal", 0}, {"rail left", 0}, {"ground", 0}, {"rail right", 0}};
    const int rail_left = 1, rail_right = 3;
    Layer& power = board.rules.layers[power_layer];
    power = Layer{"power", LayerKind::plane, rail_left};
    power.regions = {Region{rail_left, {{unit, unit}, {19 * unit, unit}, {19 * unit, 12 * unit}, {9 * unit, 12 * unit}, {9 * unit, 29 * unit}, {unit, 29 * unit}}, 1, clearance, track_width},
                     Region{rail_right, {{21 * unit, unit}, {39 * unit, unit}, {39 * unit, 29 * unit}, {21 * unit, 29 * unit}}, 1, clearance, track_width},
                     Region{rail_right, {{5 * unit, 3 * unit}, {30 * unit, 20 * unit}, {5 * unit, 20 * unit}}, 2, clearance, track_width}};
    const PlaneGrid grid(power, board.outline);
    const Nm step = unit / 8;
    std::size_t differing = 0, seen = 0;
    for (int round = 0; round < 2; ++round)
        for (Nm x = -unit; x <= outline.x1 + unit; x += step)
            for (Nm y = -unit; y <= outline.y1 + unit; y += step) {
                ++seen;
                if (grid.region_at(power, {x, y}) != power.region_at({x, y})) ++differing;
            }
    require(seen > 0 && differing == 0, "the plane lookup names the same pour as the outlines at every point, on outlines, at corners, off the board, and when asked twice: " + std::to_string(differing) + " differ");
    const World world(board);
    require(power.holds(rail_left, {5 * unit, 25 * unit}, unit / 4, world.plane(power_layer)) && power.meets(rail_right, {20 * unit, 10 * unit}, unit, world.plane(power_layer)),
            "the layer's questions give the same answers through the lookup");
}

void pours_are_not_cut() {
    using namespace fixture;
    Board board = board_of(six);
    board.nets = {{"signal", 0}, {"rail", 0}, {"ground", 0}, {"other rail", 0}};
    const int rail = 1, other = 3;
    const Nm low = 14 * unit, high = 17 * unit, across = 20 * unit, step = 7 * unit / 10, first_hole = low + 9 * unit / 20;
    Layer& power = board.rules.layers[power_layer];
    power = Layer{"power", LayerKind::plane, rail};
    power.regions = {Region{rail, {{unit, unit}, {15 * unit, unit}, {15 * unit, low}, {25 * unit, low}, {25 * unit, unit}, {39 * unit, unit}, {39 * unit, 29 * unit}, {25 * unit, 29 * unit},
                                   {25 * unit, high}, {15 * unit, high}, {15 * unit, 29 * unit}, {unit, 29 * unit}}, 1, clearance, track_width},
                     Region{other, {{17 * unit, 2 * unit}, {23 * unit, 2 * unit}, {23 * unit, 8 * unit}, {17 * unit, 8 * unit}}, 1, clearance, track_width}};
    const Point west{5 * unit, 15 * unit}, east{35 * unit, 15 * unit};
    board.fixed = {pad(rail, west, "A.1"), pad(rail, east, "B.1")};
    const std::vector<Item> joined{via(board, rail, west), via(board, rail, east)};
    require(verify(board, joined).opens.empty(), "two pins that reach one pour are joined by it");
    World world(board);
    for (const Item& item : joined) world.add(item);
    require(world.pierces_safely(via(board, first_net, {8 * unit, 15 * unit})) && world.pierces_safely(via(board, first_net, {15 * unit + unit / 5, 5 * unit})),
            "a hole in the middle of a wide pour, or one that only bites its edge, is allowed");
    std::vector<Item> holed = joined;
    for (std::size_t hole = 0; hole + 1 < 4; ++hole) {
        const Item drilled = via(board, first_net, {across, first_hole + static_cast<Nm>(hole) * step});
        require(world.pierces_safely(drilled), "a row of holes may grow across a pour while copper still passes its end");
        world.add(drilled);
        holed.push_back(drilled);
    }
    require(verify(board, holed).opens.empty(), "a pour with copper left past a row of holes still joins its pins");
    const Item last = via(board, first_net, {across, first_hole + 3 * step});
    require(!world.pierces_safely(last), "the hole that would close the row and cut the pour in two is refused");
    holed.push_back(last);
    require(verify(board, holed).opens.size() == 1, "the check reports pins left on two pieces of a pour that holes have cut apart");
    Board necked = board;
    necked.rules.layers[power_layer].regions[0].outline = {{unit, unit}, {15 * unit, unit}, {15 * unit, low}, {25 * unit, low}, {25 * unit, unit}, {39 * unit, unit}, {39 * unit, 29 * unit}, {25 * unit, 29 * unit},
                                                           {25 * unit, low + unit / 2}, {15 * unit, low + unit / 2}, {15 * unit, 29 * unit}, {unit, 29 * unit}};
    const World narrow(necked);
    require(!narrow.pierces_safely(via(necked, first_net, {across, low - unit / 10})) && !narrow.pierces_safely(via(necked, first_net, {across, low + unit / 4})),
            "a hole in a narrow neck, or beside it and near enough to leave it too little copper, is refused though it stands outside the pour");
    require(narrow.pierces_safely(via(necked, first_net, {across, low - unit / 2})), "a hole beside a neck that leaves it its copper is allowed");
}

void corridors_are_kept() {
    using namespace fixture;
    const double amps = 2;
    const Nm needs = width_for(amps, copper, true), middle = 10 * unit, trim = 2 * static_cast<Nm>(constants::current_cell.value);
    const auto strip = [&](Nm wide, bool drawn) {
        Board board = board_of(six);
        board.nets = {{"rail", 0}, {"signal", 0}, {"ground", 0}};
        Layer& power = board.rules.layers[power_layer];
        power = Layer{"power", LayerKind::plane, first_net};
        power.copper = copper;
        power.regions = {Region{first_net, {{2 * unit, middle}, {38 * unit, middle}, {38 * unit, middle + wide}, {2 * unit, middle + wide}}, 1, clearance, track_width}};
        board.fixed = {pad(first_net, {4 * unit, middle + wide / 2}, "F.1"), pad(first_net, {36 * unit, middle + wide / 2}, "D.1")};
        board.pin_current = {{"F.1", amps}};
        if (drawn) board.pin_current["D.1"] = -amps;
        return board;
    };
    const Nm snug = needs + trim + unit / 5;
    const Board tight = strip(snug, true);
    const World tight_world(tight);
    const Point centre{20 * unit, middle + snug / 2};
    require(!tight_world.pierces_safely(via(tight, second_net, centre)), "a via of another net may not take a current corridor below the width its current needs, as the check measures it");
    require(tight_world.pierces_safely(via(tight, first_net, centre)), "a via of the rail's own net joins its copper and takes nothing from it");
    require(!tight_world.pierces_safely(via(tight, second_net, {20 * unit, middle - via_pad / 2})),
            "a via outside the pour whose hole bites its edge is refused when the corridor has no width to spare");
    require(tight_world.pierces_safely(via(tight, second_net, {20 * unit, middle - 2 * unit})), "a via far enough outside the pour takes nothing from it");
    Board idle = strip(snug, true);
    idle.pin_current.clear();
    require(World(idle).pierces_safely(via(idle, second_net, centre)), "a pour that carries no stated current keeps no corridor");
    const Board wide = strip(4 * needs, true);
    require(World(wide).pierces_safely(via(wide, second_net, Point{20 * unit, middle + 2 * needs})), "a via where the copper across it stays wide enough is allowed");
    const Nm roomy = needs + trim + 3 * unit / 2;
    const Board holed = strip(roomy, true);
    World holed_world(holed);
    const Point first_hole{20 * unit, middle + roomy / 4};
    require(holed_world.pierces_safely(via(holed, second_net, first_hole)), "one via may stand in a corridor with room to spare for it");
    holed_world.add(via(holed, second_net, first_hole));
    require(!holed_world.pierces_safely(via(holed, second_net, Point{20 * unit + unit / 2, middle + 3 * roomy / 4})),
            "a second via beside the first is refused once the first has used the spare room, though no straight line crosses both");
    require(holed_world.pierces_safely(via(holed, second_net, Point{30 * unit, middle + 3 * roomy / 4})), "a via elsewhere along the corridor, where the copper is still whole, is allowed");
    Board beside = strip(snug, true);
    beside.fixed.push_back(pad(first_net, {7 * unit, middle + snug / 2}, "T.1"));
    beside.pin_current = {{"F.1", amps}, {"D.1", -amps * (1 - trickle)}, {"T.1", -amps * trickle}};
    require(!World(beside).pierces_safely(via(beside, second_net, centre)),
            "a pin of little current beside the one that feeds the rail does not stand in for the far pin that draws nearly all of it");
    const Board lonely = strip(snug, false);
    refuses([&] { World(lonely).pierces_safely(via(lonely, second_net, centre)); }, "a pour whose current no pin draws cannot be kept while routing and is refused, never passed");
}

void settled_pins_are_measured_as_the_check_measures() {
    using namespace fixture;
    const double amps = 8;
    const Nm branch = width_for(amps / 2, copper, true) + 2 * track_width, middle = 15 * unit, half = branch / 2;
    Board board = board_of(six);
    board.nets = {{"rail", 0}, {"signal", 0}, {"ground", 0}};
    Layer& power = board.rules.layers[power_layer];
    power = Layer{"power", LayerKind::plane, first_net};
    power.copper = copper;
    power.regions = {Region{first_net,
                            {{2 * unit, 2 * unit}, {22 * unit, 2 * unit}, {22 * unit, middle - half}, {38 * unit, middle - half}, {38 * unit, middle + half}, {22 * unit, middle + half},
                             {22 * unit, 28 * unit}, {2 * unit, 28 * unit}},
                            1, clearance, track_width}};
    const auto through = [&](Box box, const std::string& owner) { return Item{ItemKind::pad, first_net, 0, six - 1, rectangle(box), wide_drill, owner}; };
    board.fixed = {through({4 * unit, 13 * unit, 8 * unit, 17 * unit}, "F.1"), through({10 * unit, 22 * unit, 14 * unit, 26 * unit}, "T.1"),
                   through({36 * unit, middle - half + 3 * unit / 10, 37 * unit, middle + half - 3 * unit / 10}, "D.1")};
    board.pin_current = {{"F.1", amps}, {"T.1", -amps / 2}, {"D.1", -amps / 2}};
    require(verify(board, {}).pours.empty(), "the pour carries the feed's current to the two drawing pins, the narrow branch wide enough for the half its pin draws, as the check measures it");
    const World world(board);
    const PourGuard guard(world, {power_layer}, false);
    require(guard.shortfalls(0).empty(),
            "pins whose holes already stand in the pour are measured from them with no share of the current set on each, as the check measures them, so the guard is no stricter than the check: " +
                std::to_string(guard.shortfalls(0).size()));
}

void layer_changes_carry_their_current() {
    using namespace fixture;
    const double amps = 3;
    const std::size_t needed = vias_for(amps, via_drill);
    require(needed > 1, "the current needs more than one via of the fixture's drill");
    Board board = board_of(six);
    for (Layer& layer : board.rules.layers) layer.copper = copper;
    const Point feed{5 * unit, 15 * unit}, draw{35 * unit, 15 * unit}, hub{20 * unit, 15 * unit};
    board.fixed = {pad(first_net, feed, "P.1"), pad(first_net, draw, "Q.1", six - 1, six - 1)};
    board.pin_current = {{"P.1", amps}, {"Q.1", -amps}};
    const Nm wide = std::max(width_for(amps, copper, false), track_width) + 1;
    const Item top{ItemKind::track, first_net, 0, 0, capsule(feed, hub, wide / 2), 0, {}, 0}, bottom{ItemKind::track, first_net, six - 1, six - 1, capsule(hub, draw, wide / 2), 0, {}, 0};
    const CheckReport single = verify(board, {top, via(board, first_net, hub), bottom});
    require(std::any_of(single.starved.begin(), single.starved.end(), [&](const std::string& row) { return row.find("through 1 vias where " + std::to_string(needed) + " are needed") != std::string::npos; }),
            "a track that changes layer through one via where its current needs more is found by the check: " + single.summary());
    std::vector<Item> ganged{top, bottom};
    const Nm pitch = via_drill + hole_space;
    for (std::size_t index = 0; index < needed; ++index) ganged.push_back(via(board, first_net, {hub.x, hub.y + static_cast<Nm>(index) * pitch - static_cast<Nm>(needed - 1) * pitch / 2}));
    const Nm reach = static_cast<Nm>(needed - 1) * pitch / 2 + via_pad / 2;
    ganged.push_back({ItemKind::track, first_net, 0, 0, capsule(hub, hub, std::max(reach, wide / 2)), 0, {}, 0});
    ganged.push_back({ItemKind::track, first_net, six - 1, six - 1, capsule(hub, hub, std::max(reach, wide / 2)), 0, {}, 0});
    const CheckReport side = verify(board, ganged);
    require(side.starved.empty(), "the same layer change through as many vias as its current needs, side by side, passes: " + side.summary());
    World world(board);
    RunSetup dbg;
    dbg.progress = [](const std::string& line) { std::cerr << "[ways] " << line << "\n"; };
    const RunReport run = route_all(world, dbg);
    const CheckReport judged = verify(board, world.routed());
    std::size_t drilled = 0;
    for (const Item& item : world.routed()) drilled += item.kind == ItemKind::via ? 1 : 0;
    require(run.complete() && judged.ok() && drilled >= needed,
            "the router lays as many vias as the current needs where its track changes layer, and the check agrees: " + run.summary(board) + judged.summary());
    Board shut = board;
    for (const Box& fence : {Box{draw.x - 2 * unit, draw.y - 2 * unit, draw.x + 2 * unit, draw.y - 3 * unit / 2}, Box{draw.x - 2 * unit, draw.y + 3 * unit / 2, draw.x + 2 * unit, draw.y + 2 * unit},
                             Box{draw.x - 2 * unit, draw.y - 2 * unit, draw.x - 3 * unit / 2, draw.y + 2 * unit}, Box{draw.x + 3 * unit / 2, draw.y - 2 * unit, draw.x + 2 * unit, draw.y + 2 * unit}})
        shut.fixed.push_back({ItemKind::keepout, no_net, 0, six - 1, rectangle(fence), 0, "fence"});
    shut.fixed.push_back(pad(first_net, {20 * unit, 5 * unit}, "R.1"));
    shut.pin_current = {{"P.1", amps}, {"Q.1", -amps + trickle}, {"R.1", -trickle}};
    World walled(shut);
    route_all(walled, RunSetup{});
    std::vector<Item> thin = walled.routed();
    for (Item& item : thin)
        if (item.kind == ItemKind::track) item.shape.radius = track_width / 2;
    const CheckReport partial = verify(shut, thin);
    require(!partial.starved.empty() && partial.starved.front().find("is joined in part: Q.1 is not joined") != std::string::npos,
            "where a net is joined in part, the check names the pin left out first and the starved copper after it: " + partial.summary());
}

bool same_copper(const Item& one, const Item& other) {
    if (one.kind != other.kind || one.net != other.net || one.first != other.first || one.last != other.last || one.drill != other.drill || one.shape.radius != other.shape.radius ||
        one.shape.count != other.shape.count)
        return false;
    for (std::size_t corner = 0; corner < one.shape.count; ++corner)
        if (!(one.shape.core[corner] == other.shape.core[corner])) return false;
    return true;
}

bool holds_copper(const std::vector<Item>& laid, const Item& item) {
    return std::any_of(laid.begin(), laid.end(), [&](const Item& other) { return same_copper(item, other); });
}

void resumed_copper_splits_into_its_connections() {
    using namespace fixture;
    Board board = board_of(2);
    board.fixed.clear();
    board.fixed.push_back(pad(first_net, {10 * unit, 10 * unit}, "A.1"));
    board.fixed.push_back(pad(first_net, {30 * unit, 10 * unit}, "B.1"));
    board.fixed.push_back(pad(first_net, {20 * unit, 20 * unit}, "C.1"));
    board.fixed.push_back(pad(first_net, {40 * unit, 20 * unit}, "D.1"));
    World world(board);
    const auto laid = [&](Point from, Point to) { return world.add(track(board, first_net, 0, from, to)); };
    const std::vector<std::size_t> tee{laid({10 * unit, 10 * unit}, {20 * unit, 10 * unit}), laid({20 * unit, 10 * unit}, {30 * unit, 10 * unit}), laid({20 * unit, 10 * unit}, {20 * unit, 20 * unit})};
    const std::vector<std::size_t> pads{0, 1, 2, 3};
    const auto chains = chains_of(world, tee, pads);
    require(chains.size() == 3 && std::all_of(chains.begin(), chains.end(), [](const std::vector<std::size_t>& chain) { return chain.size() == 1; }),
            "copper taken over from a board in a tee between three pins is split into its three arms, so a crossed arm is lifted alone");
    const std::vector<std::size_t> line{laid({30 * unit, 10 * unit}, {34 * unit, 14 * unit}), laid({34 * unit, 14 * unit}, {36 * unit, 14 * unit}), laid({36 * unit, 14 * unit}, {38 * unit, 16 * unit}),
                                        laid({38 * unit, 16 * unit}, {40 * unit, 20 * unit})};
    const auto pieces = chains_of(world, line, pads);
    require(pieces.size() == 3 && std::any_of(pieces.begin(), pieces.end(), [](const std::vector<std::size_t>& chain) { return chain.size() == 2; }),
            "a run of track between two pins keeps its middle as one connection and each end as its own piece: " + std::to_string(pieces.size()));
}

void routing_resumes_from_a_routed_board() {
    using namespace fixture;
    Board board = board_of(six);
    for (Layer& layer : board.rules.layers) layer.copper = copper;
    board.fixed.push_back(pad(second_net, {15 * unit, 6 * unit}, "C.2"));
    World first(board);
    const RunReport run = route_all(first, RunSetup{});
    const std::vector<Item> routed = first.routed();
    require(run.complete() && verify(board, routed).ok(), "the board routes whole before it is resumed: " + run.summary(board));
    std::size_t cut = routed.size();
    for (std::size_t index = 0; index < routed.size() && cut == routed.size(); ++index)
        if (routed[index].kind == ItemKind::track && routed[index].net == second_net) cut = index;
    require(cut < routed.size(), "the routed board has a track to delete");
    const Item removed = routed[cut];
    std::vector<Item> kept = routed;
    kept.erase(kept.begin() + static_cast<std::ptrdiff_t>(cut));
    RunSetup again;
    again.resume = true;
    World resumed(board);
    for (const Item& item : kept) resumed.add(item);
    const RunReport second = route_all(resumed, again);
    const std::vector<Item> now = resumed.routed();
    const CheckReport judged = verify(board, now);
    require(second.complete() && judged.ok() && second.lifted.empty(), "a routed board with one track deleted is resumed whole again: " + second.summary(board) + judged.summary());
    const auto pruned_stub_at_cut = [&](const Item& item) {
        return item.net == second_net && item.kind == ItemKind::track && item.first == removed.first &&
               touching(item.shape, removed.shape);
    };
    require(std::all_of(kept.begin(), kept.end(), [&](const Item& item) { return holds_copper(now, item) || pruned_stub_at_cut(item); }),
            "resuming keeps every non-dangling item of copper that was still on the board");
    Board heavier = board;
    heavier.pin_current = {{"A.1", squeeze_amps}, {"B.1", -squeeze_amps}};
    World raised(heavier);
    for (const Item& item : routed) raised.add(item);
    const RunReport third = route_all(raised, again);
    const std::vector<Item> after = raised.routed();
    const CheckReport heavy = verify(heavier, after);
    require(third.complete() && heavy.ok() && third.lifted.size() == 1 && third.lifted.front().rfind("first:", 0) == 0,
            "once a pin's stated current is raised, just its net is lifted and laid again for it: " + third.summary(heavier) + heavy.summary());
    require(std::all_of(routed.begin(), routed.end(), [&](const Item& item) { return item.net == first_net || holds_copper(after, item); }),
            "the copper of every other net stays where it was");
}

void side_by_side_vias_keep_their_hole_spacing() {
    using namespace fixture;
    const double amps = 3;
    Board board = board_of(six);
    for (Layer& layer : board.rules.layers) layer.copper = copper;
    const Nm apart = 6 * unit / 5;
    const Point feed{8 * unit + 10 * apart + apart / 2, 9 * unit + 5 * apart + apart / 2}, draw{feed.x + 4 * apart, feed.y};
    board.fixed = {pad(first_net, feed, "P.1"), pad(first_net, draw, "Q.1", six - 1, six - 1)};
    for (Nm across = 8 * unit; across <= 32 * unit; across += apart)
        for (Nm down = 9 * unit; down <= 21 * unit; down += apart) board.fixed.push_back(via(board, first_net, {across, down}));
    board.pin_current = {{"P.1", amps}, {"Q.1", -amps}};
    const World world(board);
    SearchSetup setup;
    setup.amps = amps;
    setup.soft_from = board.fixed.size();
    const SearchResult found = find_path(world, setup, first_net, {0}, {1});
    require(found.path.has_value(), "a way with its layer change exists among the field of the net's own vias, searched as a way through routed copper is, whose copper is laid as found");
    std::size_t drilled = 0;
    for (const Item& item : found.path->items) {
        drilled += item.kind == ItemKind::via ? 1 : 0;
        require(!world.conflict(item).has_value(), "every via of a layer change laid side by side keeps the hole spacing from the net's own vias, as the search tested it");
    }
    require(drilled >= vias_for(amps, via_drill), "the layer change has the vias its current needs");
}

void resumed_pairs_stay_as_laid() {
    using namespace fixture;
    Board board = board_of(2);
    board.rules.classes.push_back({"pair", pair_width, clearance, 0, pair_width, pair_gap});
    board.nets = {{"D_P", 1}, {"D_N", 1}, {"OTHER", 0}};
    const Nm pitch = unit;
    board.fixed = {pad(0, {5 * unit, 10 * unit}, "A.1"), pad(1, {5 * unit, 10 * unit + pitch}, "A.2"), pad(0, {30 * unit, 20 * unit}, "B.1"),
                   pad(1, {30 * unit, 20 * unit + pitch}, "B.2"), pad(2, {17 * unit, 5 * unit}, "C.1"), pad(2, {17 * unit, 25 * unit}, "D.1")};
    RunSetup declared;
    declared.pairs = {{"D_P", "D_N"}};
    keep_to_layers(board, declared);
    World first(board);
    const RunReport run = route_all(first, RunSetup{});
    require(run.coupled_pairs == 1 && run.complete(), "the pair board routes whole before it is resumed: " + run.summary(board));
    std::vector<Item> kept;
    for (const Item& item : first.routed())
        if (item.net != second_net + 1) kept.push_back(item);
    RunSetup again;
    again.resume = true;
    World resumed(board);
    for (const Item& item : kept) resumed.add(item);
    const RunReport second = route_all(resumed, again);
    const std::vector<Item> now = resumed.routed();
    const CheckReport judged = verify(board, now);
    require(second.kept_pairs == 1 && second.complete() && judged.ok(), "a pair joined whole on the board is kept as laid while the net crossing its corridor is laid again: " + second.summary(board) + judged.summary());
    require(std::all_of(kept.begin(), kept.end(), [&](const Item& item) { return holds_copper(now, item); }), "the kept pair's copper is not moved to make room for the other net");
}

void guard_verdicts_match_when_judged_again() {
    using namespace fixture;
    const double amps = 2;
    const Nm needs = width_for(amps, copper, true), middle = 10 * unit, trim = 2 * static_cast<Nm>(constants::current_cell.value);
    const Nm roomy = needs + trim + unit, row = middle + roomy / 2;
    Board board = board_of(six);
    board.nets = {{"rail", 0}, {"signal", 0}, {"ground", 0}};
    Layer& power = board.rules.layers[power_layer];
    power = Layer{"power", LayerKind::plane, first_net};
    power.copper = copper;
    power.regions = {Region{first_net, {{2 * unit, middle}, {38 * unit, middle}, {38 * unit, middle + roomy}, {2 * unit, middle + roomy}}, 1, clearance, track_width}};
    Item fed = pad(first_net, {4 * unit, row}, "F.1", 0, six - 1), drawn = pad(first_net, {36 * unit, row}, "D.1", 0, six - 1);
    fed.drill = drawn.drill = wide_drill;
    board.fixed = {fed, drawn};
    for (std::size_t index = 0; index < line_vias; ++index) {
        const Nm across = static_cast<Nm>(10 + 5 * index) * unit;
        const std::string name = std::to_string(index + 1);
        const int net = static_cast<int>(board.nets.size());
        board.nets.push_back({"crossing " + name, 0});
        board.fixed.push_back(pad(net, {across, middle - 2 * unit}, "S" + name + ".1"));
        board.fixed.push_back(pad(net, {across + 2 * unit, middle + roomy + 2 * unit}, "S" + name + ".2", six - 1, six - 1));
    }
    board.pin_current = {{"F.1", amps}, {"D.1", -amps}};
    World world(board);
    world.verify_guard();
    const RunReport run = route_all(world, RunSetup{});
    const CheckReport judged = verify(board, world.routed());
    require(run.complete() && judged.ok() && run.vias >= line_vias,
            "with every verdict the pour guard takes from its caches judged again and compared, ways that change layer across the pour are laid and no cached verdict differs: " +
                run.summary(board) + judged.summary());
}

void fenced_pins_are_negotiated_free() {
    using namespace fixture;
    Board board = board_of(1);
    board.nets.pop_back();
    board.fixed = {pad(first_net, {20 * unit, 10 * unit}, "A.1"), pad(first_net, {20 * unit, 20 * unit}, "A.2"), pad(second_net, {unit, 15 * unit}, "B.1"),
                   pad(second_net, {39 * unit, 15 * unit}, "B.2")};
    RunSetup again;
    again.resume = true;
    World world(board);
    world.add(track(board, second_net, 0, {unit, 15 * unit}, {39 * unit, 15 * unit}));
    const RunReport run = route_all(world, again);
    const CheckReport judged = verify(board, world.routed());
    require(run.lifted.empty() && run.complete() && judged.ok() && run.ripped >= 1,
            "a pin pair fenced by another net's track is joined by laying its way through that track and sending the track round: " + run.summary(board) + judged.summary());
    require(std::any_of(run.stages.begin(), run.stages.end(), [](const RunStage& stage) { return stage.name == "negotiation rounds" && stage.gained == 1; }),
            "the join is made in the negotiation rounds, and the report says so");
}

void drops_aim_at_the_nearest_place_for_a_via() {
    using namespace fixture;
    const auto board_with = [&](Nm from) {
        Board board = board_of(six);
        board.nets = {{"rail", 0}, {"signal", 0}, {"ground", 0}};
        Layer& power = board.rules.layers[power_layer];
        power = Layer{"power", LayerKind::plane, first_net};
        power.copper = copper;
        power.regions = {Region{first_net, {{from, 2 * unit}, {38 * unit, 2 * unit}, {38 * unit, 28 * unit}, {from, 28 * unit}}, 1, clearance, track_width}};
        board.fixed = {pad(first_net, {5 * unit, 15 * unit}, "P.1")};
        return board;
    };
    const Board near = board_with(9 * unit);
    const World near_world(near);
    const SearchResult reached = find_plane_drop(near_world, SearchSetup{}, first_net, {0});
    require(reached.path.has_value() && reached.path->items.back().kind == ItemKind::via && reached.path->items.back().shape.core[0].x >= 9 * unit &&
                reached.opened < static_cast<std::size_t>(constants::budget_floor.value),
            "a pin whose pour starts a few millimetres away is taken straight to the nearest place on it where a via may stand: " + std::to_string(reached.opened) + " points");
    const Board far = board_with(5 * unit + static_cast<Nm>(constants::budget_span.value) + 2 * unit);
    const World far_world(far);
    const SearchResult refused = find_plane_drop(far_world, SearchSetup{}, first_net, {0});
    require(!refused.path && refused.opened == 0 && refused.note.find("no place for a via to its plane within") != std::string::npos,
            "a pin with no place for a via within budget_span of it is named at once, without spending a search: " + refused.note);
}

void wide_copper_stays_for_thin_nets() {
    using namespace fixture;
    Board board = board_of(1);
    board.nets.pop_back();
    board.rules.classes.push_back({"rail", 5 * track_width, clearance, 0});
    board.nets[second_net].net_class = 1;
    board.fixed = {pad(first_net, {20 * unit, 10 * unit}, "A.1"), pad(first_net, {20 * unit, 20 * unit}, "A.2"), pad(second_net, {unit, 15 * unit}, "B.1"),
                   pad(second_net, {39 * unit, 15 * unit}, "B.2")};
    RunSetup again;
    again.resume = true;
    World world(board);
    const Item rail = track(board, second_net, 0, {unit, 15 * unit}, {39 * unit, 15 * unit});
    world.add(rail);
    const RunReport run = route_all(world, again);
    const std::vector<Item> after = world.routed();
    std::string failure;
    for (const NetOutcome& outcome : run.nets) failure += outcome.failure;
    require(!run.complete() && holds_copper(after, rail),
            "a thin net may not lift a rail's wider copper to pass, so the rail stays where it is and the thin net is left open: " + run.summary(board));
    require(run.tidied == 0, "a route that is not complete is not tidied");
    Board two = board;
    two.fixed[0] = pad(first_net, {30 * unit, 10 * unit}, "A.1");
    two.fixed[1] = pad(first_net, {30 * unit, 20 * unit}, "A.2");
    const int crossing = static_cast<int>(two.nets.size()), fence = crossing + 1;
    two.nets.push_back({"crossing", 0});
    two.nets.push_back({"fence", 0});
    two.fixed.push_back(pad(crossing, {10 * unit, 3 * unit}, "C.1"));
    two.fixed.push_back(pad(crossing, {10 * unit, 12 * unit}, "C.2"));
    two.fixed.push_back(pad(fence, {unit, 7 * unit}, "D.1"));
    two.fixed.push_back(pad(fence, {39 * unit, 7 * unit}, "D.2"));
    World again_world(two);
    again_world.add(rail);
    again_world.add(track(two, fence, 0, {unit, 7 * unit}, {39 * unit, 7 * unit}));
    const RunReport later = route_all(again_world, again);
    std::string told;
    for (const NetOutcome& outcome : later.nets) told += outcome.failure;
    require(told.find("not negotiated again") != std::string::npos,
            "a net whose negotiation found nothing is not negotiated again in a later round while nothing has moved where its searches went, and says so: " + later.summary(two));
}

void ways_drill_pours_together() {
    using namespace fixture;
    const double amps = 2;
    const Nm needs = width_for(amps, copper, true), middle = 10 * unit, trim = 2 * static_cast<Nm>(constants::current_cell.value);
    const Nm roomy = needs + trim + unit, row = middle + roomy / 2, wall = unit / 5, window = via_pad / 2 + unit / 10;
    Board board = board_of(six);
    board.nets = {{"rail", 0}, {"signal", 0}, {"ground", 0}};
    Layer& power = board.rules.layers[power_layer];
    power = Layer{"power", LayerKind::plane, first_net};
    power.copper = copper;
    power.regions = {Region{first_net, {{2 * unit, middle}, {38 * unit, middle}, {38 * unit, middle + roomy}, {2 * unit, middle + roomy}}, 1, clearance, track_width}};
    const Point feed{4 * unit, row}, draw{36 * unit, row};
    const Point low{19 * unit, middle + roomy / 4}, high{21 * unit, middle + 3 * roomy / 4}, above{21 * unit, middle + roomy + 2 * unit};
    Item fed = pad(first_net, feed, "F.1", 0, six - 1), drawn = pad(first_net, draw, "D.1", 0, six - 1);
    fed.drill = drawn.drill = wide_drill;
    board.fixed = {fed, drawn, pad(second_net, {low.x - 2 * unit, low.y}, "S.1"), pad(second_net, {high.x + 2 * unit, high.y}, "S.2"),
                   {ItemKind::keepout, no_net, 0, 0, rectangle({20 * unit - wall / 2, outline.y0, 20 * unit + wall / 2, outline.y1}), 0, "wall"}};
    const std::array<Point, 3> sites{low, high, above};
    std::vector<Nm> cuts{outline.x0, outline.x1};
    for (const Point& site : sites) cuts.insert(cuts.end(), {site.x - window, site.x + window});
    std::sort(cuts.begin(), cuts.end());
    for (std::size_t strip = 0; strip + 1 < cuts.size(); ++strip) {
        Nm from = outline.y0;
        std::vector<Point> open;
        for (const Point& site : sites)
            if (site.x - window <= cuts[strip] && cuts[strip + 1] <= site.x + window) open.push_back(site);
        std::sort(open.begin(), open.end(), [](Point a, Point b) { return a.y < b.y; });
        for (const Point& site : open) {
            board.fixed.push_back({ItemKind::keepout, no_net, fence_layer, fence_layer, rectangle({cuts[strip], from, cuts[strip + 1], site.y - window}), 0, "via fence"});
            from = site.y + window;
        }
        board.fixed.push_back({ItemKind::keepout, no_net, fence_layer, fence_layer, rectangle({cuts[strip], from, cuts[strip + 1], outline.y1}), 0, "via fence"});
    }
    board.pin_current = {{"F.1", amps}, {"D.1", -amps}};
    World world(board);
    const RunReport run = route_all(world, RunSetup{});
    const CheckReport judged = verify(board, world.routed());
    require(run.complete() && judged.ok(),
            "a way that must change layer twice beside a pour with room for one hole lays its vias where the pour keeps the width its current needs, each judged with the way's earlier vias standing: " +
                run.summary(board) + judged.summary());
}

void partly_landed_pins_keep_their_room() {
    using namespace fixture;
    const double amps = 1;
    const Nm needs = width_for(amps, copper, true), middle = 10 * unit, trim = 2 * static_cast<Nm>(constants::current_cell.value);
    const Nm snug = needs + trim + unit / 5, row = middle + snug / 2;
    Board board = board_of(six);
    board.nets = {{"rail", 0}, {"signal", 0}, {"ground", 0}};
    Layer& power = board.rules.layers[power_layer];
    power = Layer{"power", LayerKind::plane, first_net};
    power.copper = copper;
    power.regions = {Region{first_net, {{2 * unit, middle}, {38 * unit, middle}, {38 * unit, row + snug / 2}, {2 * unit, row + snug / 2}}, 1, clearance, track_width}};
    const Point feed{4 * unit, row}, draw{30 * unit, row}, first{31 * unit + 4 * unit / 5, row}, across{31 * unit, row};
    board.fixed = {pad(first_net, feed, "F.1"), via(board, first_net, feed), pad(first_net, draw, "D.1")};
    board.pin_current = {{"F.1", amps}, {"D.1", -amps}};
    require(vias_for(amps, via_drill) > 1, "the drawing pin needs more than one via, so one landed via leaves it only partly landed");
    const Item link{ItemKind::track, first_net, 0, 0, capsule(draw, first, track_width / 2), 0, {}, 0};
    const Item landed = via(board, first_net, first), cutting = via(board, second_net, across);
    World world(board);
    require(world.pierces_safely(cutting), "a via of another net beside the drawing pad, past where its current arrives from the feed, is allowed while the pin has no via");
    world.add(link);
    world.add(landed);
    require(!world.pierces_safely(cutting),
            "once a pin lands its first via on the pour, PourGuard immediately protects the corridor to that landed via");
}

void landed_vias_are_measured() {
    using namespace fixture;
    const double amps = 1;
    const Nm needs = width_for(amps, copper, true), middle = 10 * unit, trim = 2 * static_cast<Nm>(constants::current_cell.value);
    const Nm snug = needs + trim + unit / 5, row = middle + snug / 2;
    Board board = board_of(six);
    board.nets = {{"rail", 0}, {"signal", 0}, {"ground", 0}};
    Layer& power = board.rules.layers[power_layer];
    power = Layer{"power", LayerKind::plane, first_net};
    power.copper = copper;
    power.regions = {Region{first_net, {{2 * unit, middle}, {38 * unit, middle}, {38 * unit, row + snug / 2}, {2 * unit, row + snug / 2}}, 1, clearance, track_width}};
    const Point feed{4 * unit, row}, draw{8 * unit, row}, landing{30 * unit, row}, across{20 * unit, row};
    board.fixed = {pad(first_net, feed, "F.1"), via(board, first_net, feed), pad(first_net, draw, "D.1")};
    board.pin_current = {{"F.1", amps}, {"D.1", -amps}};
    const std::size_t count = vias_for(amps, via_drill);
    const Nm pitch = via_drill + hole_space;
    std::vector<Item> landed{Item{ItemKind::track, first_net, 0, 0, capsule(draw, {landing.x + static_cast<Nm>(count - 1) * pitch, row}, track_width / 2), 0, {}, 0}};
    for (std::size_t step = 0; step < count; ++step) landed.push_back(via(board, first_net, {landing.x + static_cast<Nm>(step) * pitch, row}));
    const Item cutting = via(board, second_net, across);
    std::vector<Item> cut = landed;
    cut.push_back(cutting);
    require(verify(board, landed).pours.empty(), "the pour carries the current from the feeding via to the far vias of the drawing pin");
    require(!verify(board, cut).pours.empty(), "a via of another net across the pour between the two pins' vias leaves it too narrow, as the check measures it");
    World world(board);
    require(world.pierces_safely(cutting), "while the drawing pin has no via, its current is taken to land beside its pad, short of the far vias");
    const std::size_t mark = world.mark();
    for (const Item& item : landed) world.add(item);
    require(!world.pierces_safely(cutting), "once the drawing pin lands all its vias far from its pad, the guard measures from them as the check does and refuses the via that would cut the pour");
    world.rollback(mark);
    require(world.pierces_safely(cutting), "when the far vias are taken away again, the guard measures from the pad once more");
}

void pad_vias_follow_the_setup() {
    using namespace fixture;
    Board board = board_of(six);
    board.fixed = {pad(first_net, left, "A.1"), pad(first_net, right, "B.1", six - 1, six - 1)};
    board.rules.pad_vias = false;
    RunSetup setup;
    World world(board);
    const RunReport run = route_all(world, setup);
    std::size_t padded = 0, drilled = 0;
    for (const Item& item : world.routed()) {
        if (item.kind != ItemKind::via) continue;
        ++drilled;
        for (const Item& land : board.fixed) {
            const Box bound = land.shape.bound();
            const Point at = item.shape.core[0];
            if (at.x >= bound.x0 && at.x <= bound.x1 && at.y >= bound.y0 && at.y <= bound.y1) ++padded;
        }
    }
    require(run.complete() && drilled > 0 && padded == 0, "with vias in pads refused by the setup, a net that must change layer drills beside its pads: " + run.summary(board));
    const Item inside = via(board, first_net, left);
    const Item foreign = via(board, second_net, Point{left.x, left.y + 4 * unit});
    require(World(board).conflict(inside).has_value(), "a via in a pad of its own net is refused wherever it is placed when the fabricator does not fill and cap vias");
    Board capped = board;
    capped.rules.pad_vias = true;
    require(!World(capped).conflict(inside).has_value(), "a via in a pad of its own net is allowed when the fabricator fills and caps vias");
    const Item beside = via(board, first_net, Point{left.x + pad_half + via_pad / 2, left.y});
    require(!World(board).conflict(beside).has_value(), "a via whose hole stays off the pad is not a via in the pad");
    Board lone = board;
    lone.fixed = {pad(first_net, left, "A.1")};
    Board lone_capped = capped;
    lone_capped.fixed = lone.fixed;
    const std::vector<Item> copper{inside};
    const CheckReport refused = verify(lone, copper);
    require(refused.padded.size() == 1 && !refused.ok(), "the check fails a via in a pad of its own net when the fabricator does not fill and cap vias");
    const CheckReport kept = verify(lone_capped, copper);
    require(kept.padded.size() == 1 && kept.ok(), "the check counts but allows a via in a pad of its own net when the fabricator fills and caps vias");
    require(!in_own_pad(foreign, board.fixed.front()), "a via of another net is never a via in this pad");
}

void spokes_are_kept_clear() {
    using namespace fixture;
    Board board = board_of(six);
    const Point at{15 * unit, 10 * unit};
    Item pin = pad(ground, at, "J.1", 0, six - 1);
    pin.drill = unit / 2;
    pin.guard = unit;
    board.fixed = {pin};
    const World world(board);
    const Nm beside = pad_half + via_pad / 2 + unit / 2, beyond = pad_half + via_pad / 2 + unit + unit / 10;
    require(world.conflict(via(board, first_net, {at.x + beside, at.y})).has_value(),
            "a via of another net is refused where its hole in the plane would cut the spokes that join a drilled pin to that plane");
    require(!world.conflict(via(board, first_net, {at.x + beyond, at.y})).has_value(), "the same via is taken once it stands clear of the spokes");
    require(!world.conflict(via(board, ground, {at.x + beside, at.y})).has_value(), "a via of the pin's own net cuts nothing and may stand beside it");
    require(!world.conflict(Item{ItemKind::track, first_net, 0, 0, disc({at.x + beside, at.y}, track_width / 2), 0, {}, 0}).has_value(),
            "a track makes no hole in the plane and keeps only its own clearance from the pin");
}

void tracks_carry_every_pin_they_join() {
    using namespace fixture;
    Board board = board_of(six);
    for (Layer& layer : board.rules.layers) layer.copper = copper;
    const Point feed_low{5 * unit, 6 * unit}, feed_high{5 * unit, 14 * unit}, draw_low{25 * unit, 6 * unit}, draw_high{25 * unit, 14 * unit};
    board.fixed = {pad(first_net, feed_low, "A.1"), pad(first_net, feed_high, "B.1"), pad(first_net, draw_low, "C.1"), pad(first_net, draw_high, "D.1")};
    const double each = squeeze_amps / 2;
    board.pin_current = {{"A.1", each}, {"B.1", each}, {"C.1", -each}, {"D.1", -each}};
    const Point near{10 * unit, 10 * unit}, far{20 * unit, 10 * unit};
    const auto laid = [&](Nm width) {
        std::vector<Item> copper_items;
        for (const auto& [from, to] : std::vector<std::pair<Point, Point>>{{feed_low, near}, {feed_high, near}, {near, far}, {far, draw_low}, {far, draw_high}})
            copper_items.push_back(Item{ItemKind::track, first_net, 0, 0, capsule(from, to, (width + 1) / 2), 0, {}, 0});
        return verify(board, copper_items);
    };
    const CheckReport single = laid(width_for(each, copper, false));
    require(!single.ok() && !single.starved.empty() && single.starved.front().find("and the pins its tracks join carry") != std::string::npos,
            "a trunk joining two feeding pins to two drawing pins carries both their currents, and tracks sized for one pin fail the check: " + single.summary());
    const CheckReport both = laid(width_for(squeeze_amps, copper, false));
    require(both.ok() && both.starved.empty(), "the same tree sized for the current of both pins passes: " + both.summary());
}

void single_draw_rails_are_left_to_tracks() {
    using namespace fixture;
    const std::string text = power_sample_board();
    const schgen::JsonNode project = schgen::parse_json_text(power_sample_project);
    std::map<std::string, double> amps = sample_rail_amps();
    amps["U5.1"] += amps.at("U13.1");
    amps["U10.1"] += amps.at("U11.1");
    amps.erase("U13.1");
    amps.erase("U11.1");
    for (auto& entry : amps) entry.second *= light_scale;
    const RailPours poured = pour_rails(text, project, {"In3.Cu", "In4.Cu"}, "POWER", pour_setup(amps), 1, sample_threads);
    const auto zoned = [&](const std::string& net) { return poured.board_text.find("(net_name \"" + net + "\")\n\t\t(layer \"In") != std::string::npos; };
    require(zoned("RAILA") && zoned("RAILC") && !zoned("RAILB") && !zoned("RAILD"),
            "a rail whose current is all drawn at one pin gets no pour on a power layer, and a rail drawn at two pins does: " + poured.report);
    require(poured.report.find("RAILS LEFT TO TRACKS") != std::string::npos && poured.report.find("RAILB: 0.750 A drawn at U5.1") != std::string::npos &&
                poured.report.find("RAILD: 0.450 A drawn at U10.1") != std::string::npos,
            "the report names each rail left to tracks, its current and the pin that draws it: " + poured.report);
    for (auto& entry : amps) entry.second *= trickle;
    const RailPours light = pour_rails(text, project, {"In3.Cu", "In4.Cu"}, "POWER", pour_setup(amps), 1, sample_threads);
    require(light.board_text.find("(net_name \"RAILB\")\n\t\t(layer \"In") != std::string::npos && light.report.find("RAILS LEFT TO TRACKS") == std::string::npos,
            "a rail drawn at one pin whose current needs no more pour than its class width keeps its pour: " + light.report);
}

std::vector<std::string> planned_blocks(const std::string& board_text) {
    std::vector<std::string> blocks;
    for (std::size_t at = board_text.find("\n\t("); at != std::string::npos; at = board_text.find("\n\t(", at + 1)) {
        const std::size_t end = board_text.find("\n\t)", at);
        if (end == std::string::npos) break;
        const std::string block = board_text.substr(at, end - at);
        if ((block.rfind("\n\t(segment", 0) == 0 || block.rfind("\n\t(via", 0) == 0) && (block.find(std::string(copper_identity) + planned_family + "-") != std::string::npos || block.find(std::string(copper_identity) + sensed_family + "-") != std::string::npos)) blocks.push_back(block);
    }
    std::sort(blocks.begin(), blocks.end());
    return blocks;
}

void rails_left_to_tracks_are_laid_at_plan_time() {
    using namespace fixture;
    const std::string text = power_sample_board();
    const schgen::JsonNode project = schgen::parse_json_text(power_sample_project);
    std::map<std::string, double> amps = sample_rail_amps();
    amps["U5.1"] += amps.at("U13.1");
    amps["U10.1"] += amps.at("U11.1");
    amps.erase("U13.1");
    amps.erase("U11.1");
    for (auto& entry : amps) entry.second *= light_scale;
    RunSetup setup = pour_setup(amps);
    Board bare = board_from_pcb(schgen::sexpr_loads(text), project);
    state_currents(bare, amps);
    World alone(bare);
    RunSetup only = setup;
    only.only = {"RAILB"};
    const RunReport one_net = route_all(alone, only);
    const std::vector<Item> one_copper = alone.routed();
    require(!one_copper.empty() && one_net.nets.size() == 1 && std::all_of(one_copper.begin(), one_copper.end(), [&](const Item& item) { return bare.nets[static_cast<std::size_t>(item.net)].name == "RAILB"; }),
            "a route told to lay certain nets lays those alone: " + one_net.summary(bare));
    const RailPours poured = pour_rails(text, project, {"In3.Cu", "In4.Cu"}, "POWER", setup, 1, sample_threads);
    const std::vector<std::string> laid = planned_blocks(poured.board_text);
    require(poured.ample && !laid.empty() && poured.report.find("PLANNED RAIL COPPER") != std::string::npos && poured.report.find("| laid | ready") != std::string::npos &&
                poured.report.find(" (kept)") != std::string::npos && poured.report.find("ROUTE READY: PASS") != std::string::npos,
            "the rails left to tracks are laid on the planned board of the kept power seed, which is then route ready: " + poured.report);
    require(pour_rails(text, project, {"In3.Cu", "In4.Cu"}, "POWER", setup, 1, sample_threads).report == poured.report && !poured.timing.empty(),
            "the power report is the same on every run, its seconds kept apart from it: " + poured.timing);
    const Readiness again_ready = route_ready(poured.board_text, project, setup);
    require(poured.ready && poured.ready->ready() && again_ready.ready() && poured.ready->searched == again_ready.searched && poured.ready->shut.size() == again_ready.shut.size() &&
                poured.ready->split.size() == again_ready.split.size(),
            "the readiness verdict handed back with the kept plan is the one a fresh check of that exact board reaches");
    const Board planned = board_from_pcb(schgen::sexpr_loads(poured.board_text), project);
    for (const char* rail : {"RAILB", "RAILD"}) {
        const bool owned = std::any_of(planned.fixed.begin(), planned.fixed.end(), [&](const Item& item) { return item.owner == planned_track && planned.nets[static_cast<std::size_t>(item.net)].name == rail; });
        const CheckReport judged = verify(planned, {});
        const bool open = std::any_of(judged.opens.begin(), judged.opens.end(), [&](const std::string& row) { return row.rfind(std::string(rail) + " ", 0) == 0; });
        require(owned && !open, std::string("the planned board carries the whole copper of a rail left to tracks, read back as planned copper: ") + rail);
    }
    const RoutedBoard routed = route_board(poured.board_text, project, setup);
    require(planned_blocks(routed.board_text) == laid, "the router keeps the planned rail copper as it is: " + routed.report);
    RunSetup again = setup;
    again.resume = true;
    const RoutedBoard resumed = route_board(routed.board_text, project, again);
    require(planned_blocks(resumed.board_text) == laid, "a resumed route keeps the planned rail copper as it is too: " + resumed.report);
}

void copper_no_power_seed_can_lay_fails_the_plane_at_once() {
    using namespace fixture;
    std::string text = power_sample_board();
    const schgen::JsonNode project = schgen::parse_json_text(power_sample_project);
    std::ostringstream wall;
    wall << std::fixed << std::setprecision(2);
    const auto walled = std::find_if(sample_rail_pins().begin(), sample_rail_pins().end(), [](const SamplePin& pin) { return pin.reference == "U12"; });
    const double reach = 0.85;
    const double low_x = walled->x - reach, high_x = walled->x + reach, low_y = walled->y - reach, high_y = walled->y + reach;
    const std::array<std::pair<double, double>, 4> corners{std::make_pair(low_x, low_y), std::make_pair(high_x, low_y), std::make_pair(high_x, high_y), std::make_pair(low_x, high_y)};
    for (std::size_t side = 0; side < corners.size(); ++side) {
        const auto& from = corners[side];
        const auto& to = corners[(side + 1) % corners.size()];
        wall << "\t(segment\n\t\t(start " << from.first << " " << from.second << ")\n\t\t(end " << to.first << " " << to.second << ")\n\t\t(width 0.2)\n\t\t(layer \"F.Cu\")\n\t\t(net 1)\n\t)\n";
    }
    text.insert(text.rfind(')'), wall.str());
    RunSetup setup = pour_setup(sample_rail_amps());
    setup.taps = {{"U12.1", "U1.1"}};
    const RailPours poured = pour_rails(text, project, {"In3.Cu", "In4.Cu"}, "POWER", setup, sample_power_seeds, sample_threads);
    require(!poured.ample && poured.tried == 0 && poured.outcome.find("cannot be laid even on the board before any power plan, so no power seed can lay it") != std::string::npos &&
                poured.report.find("LAID BEFORE ANY POWER PLAN") != std::string::npos && poured.report.find("U12.1") != std::string::npos && poured.report.find("POWER LAYER In3.Cu") != std::string::npos && poured.report.find("POWER LAYER In4.Cu") != std::string::npos && poured.asked == sample_power_seeds,
            "a sense pin walled in by fixed copper on the board before any power plan fails the plane before any power seed is planned, naming the pin, and still reports each power layer: " + poured.report);
}

void rails_the_power_layer_cannot_carry_move_to_tracks() {
    using namespace fixture;
    const std::string text = power_sample_board();
    const schgen::JsonNode project = schgen::parse_json_text(power_sample_project), wide = schgen::parse_json_text(wide_power_project);
    const std::vector<std::string> one{"In3.Cu"};
    std::map<std::string, double> amps = sample_rail_amps();
    for (auto& entry : amps) entry.second *= sample_scale;
    const RailPours moved = pour_rails(text, project, one, "POWER", pour_setup(amps), sample_power_seeds, sample_threads);
    const auto zoned = [&](const RailPours& poured, const std::string& net) { return poured.board_text.find("(net_name \"" + net + "\")\n\t\t(layer \"In") != std::string::npos; };
    std::size_t unzoned = 0;
    for (const char* net : {"RAILA", "RAILB", "RAILC", "RAILD"}) unzoned += zoned(moved, net) ? 0 : 1;
    require(moved.ample && moved.missing == 0 && unzoned > 0 && unzoned < 4,
            "a rail that no power seed gives copper wide enough on the one power layer goes to outer copper, and the rest are planned again wide enough without it: " + moved.report);
    require(moved.report.find("RAILS MOVED TO OUTER COPPER") != std::string::npos && moved.report.find("sweep 0: every rail on the power layer") != std::string::npos &&
                moved.report.find("sweep 1: ") != std::string::npos && moved.outcome.find("moved to tracks on outer copper") != std::string::npos,
            "the report lists every sweep and names each rail moved, with the width it lacked and the track its heaviest pin needs: " + moved.report);
    const auto count = [&](const std::string& what) {
        std::size_t found = 0;
        for (std::size_t at = moved.report.find(what); at != std::string::npos; at = moved.report.find(what, at + 1)) ++found;
        return found;
    };
    require(count("\nsweep ") == unzoned + 1 && count(" (sweep ") == unzoned,
            "each sweep after the first moves one rail, the one the sweep before left with the most width missing: " + moved.report);
    for (const char* net : {"RAILA", "RAILB", "RAILC", "RAILD"})
        require(zoned(moved, net) == (moved.report.find("\n  " + std::string(net) + " (sweep ") == std::string::npos), std::string("a rail is moved off the power layer exactly when the report names it: ") + net);
    const RailPours kept = pour_rails(text, wide, one, "POWER", pour_setup(amps), sample_power_seeds, sample_threads);
    require(!kept.ample && kept.missing > 0 && kept.report.find("RAILS MOVED TO OUTER COPPER") == std::string::npos && kept.report.find("sweep 0") == std::string::npos,
            "a rail whose class track on outer copper is no narrower than the pour it lacks stays on the power layer and the plane fails, never passed: " + kept.report);
}

void power_seeds_vary_the_plan() {
    using namespace fixture;
    const PowerVariant reference = power_variant(0);
    require(reference.seed == 0 && reference.press == constants::power_press.value && reference.pinch == constants::power_pinch.value && !reference.settle_laid,
            "power seed 0 keeps every choice of the reference planner");
    for (std::uint64_t seed = 1; seed <= variant_draws; ++seed) {
        const PowerVariant drawn = power_variant(seed), again = power_variant(seed);
        require(drawn.seed == seed && drawn.settle_laid && drawn.press == again.press && drawn.pinch == again.pinch, "power seed " + std::to_string(seed) + " draws the same variant every time");
        require(drawn.press >= constants::power_press.value / constants::press_spread.value && drawn.press <= constants::power_press.value * constants::press_spread.value && drawn.press > 1,
                "power seed " + std::to_string(seed) + " draws a growth of the sharing charge inside the stated spread");
        require(drawn.pinch >= constants::power_pinch.value / constants::pinch_spread.value && drawn.pinch <= constants::power_pinch.value * constants::pinch_spread.value,
                "power seed " + std::to_string(seed) + " draws a tight-cell ratio inside the stated spread");
    }
    Board crowded = crowded_board();
    for (auto& entry : crowded.pin_current) entry.second *= crowd_scale;
    const std::vector<int> rails{first_net, second_net, third, fourth};
    const PowerPlan laid = plan_power(World(crowded), power_layer, rails, power_cell, reference, plan_rules);
    require(plan_print(laid) == plan_print(plan_power(World(crowded), power_layer, rails, power_cell, reference, plan_rules)), "power seed 0 lays the crowded plane the same way twice");
    require(!laid.ample() && missing_copper(laid) > 0, "on the crowded plane the reference planner leaves a rail too narrow: " + laid.summary(crowded));
    const PowerPlan varied = plan_power(World(crowded), power_layer, rails, power_cell, power_variant(crowd_seed), plan_rules);
    const PowerPlan repeated = plan_power(World(crowded), power_layer, rails, power_cell, power_variant(crowd_seed), plan_rules);
    require(plan_print(varied) == plan_print(repeated), "power seed 2 lays the same plane twice");
    require(plan_digest(varied) != plan_digest(laid), "power seed 2 lays another plane than power seed 0");
    require(varied.ample() && missing_copper(varied) == 0, "on the crowded plane power seed 2 is wide enough everywhere: " + varied.summary(crowded));
    for (std::size_t index = 0; index < rails.size(); ++index)
        require(varied.rails[index].net == rails[index], "a power seed reports the rails in the order they were given, whatever order it laid them in");
    refuses([&] {
        PowerVariant flat = reference;
        flat.press = 1;
        plan_power(World(crowded), power_layer, rails, power_cell, flat, plan_rules);
    }, "a variant whose sharing charge does not grow is refused");
    refuses([&] {
        PowerVariant cheap = reference;
        cheap.pinch = 1.0 / 2;
        plan_power(World(crowded), power_layer, rails, power_cell, cheap, plan_rules);
    }, "a variant where a tight cell is cheaper than a roomy one is refused");
}

void power_seeds_are_chosen() {
    using namespace fixture;
    const auto scripted = [](const std::vector<Nm>& missing) {
        return [missing](std::uint64_t seed) { return PowerSeedTrial{seed, missing.at(seed) == 0, missing.at(seed)}; };
    };
    const PowerSeedChoice first_ample = choose_power_seed(4, scripted({5, 3, 0, 0}));
    require(first_ample.tried.size() == 3 && first_ample.kept == 2 && first_ample.tried[first_ample.kept].ample, "the first power seed whose plane is wide enough everywhere is kept and no later seed is planned");
    const PowerSeedChoice none = choose_power_seed(4, scripted({5, 3, 3, 7}));
    require(none.tried.size() == 4 && none.kept == 1, "with no plane wide enough every seed is planned and the one with the least copper missing is kept, the lower seed on a tie");
    const PowerSeedChoice only = choose_power_seed(1, scripted({5}));
    require(only.tried.size() == 1 && only.kept == 0, "one power seed is the reference planner alone");
    const auto judged = [](const std::vector<Nm>& missing, const std::vector<bool>& held) {
        return [missing, held](std::uint64_t seed) { return PowerSeedTrial{seed, missing.at(seed) == 0, missing.at(seed), held.at(seed)}; };
    };
    const PowerSeedChoice refused = choose_power_seed(4, judged({0, 0, 0, 0}, {false, false, true, true}));
    require(refused.tried.size() == 3 && refused.kept == 2, "a plane wide enough everywhere whose rails cannot be laid on it, or whose board is not route ready, is passed over for the next seed");
    const PowerSeedChoice unheld = choose_power_seed(3, judged({0, 4, 0}, {false, true, false}));
    require(unheld.tried.size() == 3 && unheld.kept == 0 && !unheld.tried[unheld.kept].held, "when no seed is both wide enough and held, the least copper missing is kept and the failure stands");
    const PowerSeedChoice tied = choose_power_seed(3, judged({4, 4, 6}, {false, true, true}));
    require(tied.kept == 1, "on a tie of copper missing a seed whose rails are laid and route ready is kept before one that is not");
    refuses([&] { choose_power_seed(0, scripted({0})); }, "planning no power seed is refused");
    refuses([&] { choose_power_seed(2, [](std::uint64_t seed) { return PowerSeedTrial{seed, true, 1}; }); }, "a trial judged wide enough with copper missing is refused");
    refuses([&] { choose_power_seed(2, [](std::uint64_t) { return PowerSeedTrial{0, false, 1}; }); }, "a trial that names another power seed is refused");
    const std::string text = power_sample_board();
    const schgen::JsonNode project = schgen::parse_json_text(power_sample_project), wide = schgen::parse_json_text(wide_power_project);
    const std::vector<std::string> one{"In3.Cu"}, two{"In3.Cu", "In4.Cu"};
    std::map<std::string, double> amps = sample_rail_amps(), light = sample_rail_amps(), heavy = sample_rail_amps();
    for (auto& entry : amps) entry.second *= sample_scale;
    for (auto& entry : light) entry.second *= light_scale;
    for (auto& entry : heavy) entry.second *= sample_scale * heavy_scale;
    const RailPours single = pour_rails(text, wide, one, "POWER", pour_setup(amps), 1, sample_threads);
    require(!single.ample && single.tried == 1 && single.power_seed == 0 && single.report.rfind("POWER SEEDS: none of the 1 power seeds", 0) == 0 && single.report.find("\n0 | ") != std::string::npos,
            "with one power seed, and rails whose class track is too wide to move to outer copper, the report says no power seed was wide enough and lists the one tried: " + single.report);
    const RailPours seeded = pour_rails(text, wide, one, "POWER", pour_setup(amps), sample_power_seeds, sample_threads);
    require(!seeded.ample && seeded.tried == sample_power_seeds && seeded.missing > 0 && seeded.report.rfind("POWER SEEDS: none of the 4 power seeds", 0) == 0 && seeded.report.find("\n3 | ") != std::string::npos,
            "when no power seed is wide enough on one layer and no rail can move to outer copper, every seed is planned, the board fails at the planner and the one with the least copper missing is kept: " + seeded.report);
    const std::size_t shared_seeds = sample_power_seeds + 1;
    const RailPours shared = pour_rails(text, project, two, "POWER", pour_setup(amps), shared_seeds, sample_threads);
    require(shared.ample && shared.power_seed > 0 && shared.tried == shared.power_seed + 1 && shared.tried < shared_seeds && shared.asked == shared_seeds && shared.missing == 0,
            "on two power layers the first power seed wide enough everywhere is kept and no later seed is planned: " + shared.report);
    const std::string kept_header = "POWER SEEDS: kept power seed " + std::to_string(shared.power_seed) + ", the first of the " + std::to_string(shared_seeds);
    const std::string skipped_row = "\n" + std::to_string(shared.power_seed + 1) + " | ";
    require(shared.report.rfind(kept_header, 0) == 0 && shared.report.find("\n0 | 2.000 | 8.000 | ") != std::string::npos &&
                shared.report.find("TOO NARROW: ") != std::string::npos && shared.report.find("wide enough everywhere | none | ready") != std::string::npos && shared.report.find(skipped_row) == std::string::npos,
            "every power seed tried is listed with its draws and outcome, the narrow places of the reference among them: " + shared.report);
    require(pour_rails(text, project, two, "POWER", pour_setup(amps), shared_seeds, sample_threads).board_text == shared.board_text, "the kept plane is the same on every run");
    const RailPours together = pour_rails(text, project, two, "POWER", pour_setup(amps), shared_seeds, parallel_threads);
    require(together.board_text == shared.board_text && together.report == shared.report && together.power_seed == shared.power_seed && together.tried == shared.tried,
            "planning the power seeds four at a time keeps the same seed and gives the same report and board as one at a time: " + together.report);
    refuses([&] { pour_rails(text, project, two, "POWER", pour_setup(amps), sample_power_seeds, 0); }, "planning with no thread is refused");
    const RailPours easy = pour_rails(text, project, two, "POWER", pour_setup(light), sample_power_seeds, sample_threads);
    require(easy.ample && easy.tried == 1 && easy.power_seed == 0, "with lighter currents the reference planner is wide enough at once and no other seed is planned: " + easy.report);
    const RailPours loaded = pour_rails(text, wide, two, "POWER", pour_setup(heavy), 1, sample_threads);
    require(!loaded.ample && loaded.missing > 0, "twice the current is too much for either layer, and with no rail able to move to outer copper the plane is not passed: " + loaded.report);
    refuses([&] { pour_rails(text, project, one, "POWER", pour_setup(sample_rail_amps()), 0, sample_threads); }, "pouring with no power seed is refused");
}

void route_readiness_is_judged() {
    using namespace fixture;
    const Nm long_half = 2 * unit / 5, short_half = unit / 8, row_pitch = unit / 2;
    const int rows = 4;
    const auto row_board = [&](int partner_row) {
        Board board = board_of(2);
        board.rules.classes.push_back({"pair", pair_width, clearance, 0, pair_width, pair_gap});
        board.nets = {{"D_P", 1}, {"D_N", 1}};
        board.pairs = {{0, 1}};
        board.fixed.clear();
        for (const Nm column : {10 * unit, 14 * unit})
            for (int row = 0; row < rows; ++row) {
                const Point at{column, 10 * unit + row * row_pitch};
                const int net = column != 10 * unit ? no_net : row == 0 ? 0 : row == partner_row ? 1 : no_net;
                board.fixed.push_back({ItemKind::pad, net, 0, 0, rectangle({at.x - long_half, at.y - short_half, at.x + long_half, at.y + short_half}), 0,
                                       "U1." + std::to_string(board.fixed.size() + 1)});
            }
        board.fixed.push_back(pad(0, {30 * unit, 10 * unit}, "J1.1"));
        board.fixed.push_back(pad(1, {30 * unit, 12 * unit}, "J1.2"));
        return board;
    };
    const Board split = row_board(rows - 1);
    const std::vector<SplitPair> found = split_pairs(World(split));
    require(found.size() == 1 && found.front().part == "U1" && found.front().same_row && found.front().between == 2 && found.front().apart == (rows - 1) * row_pitch &&
                std::min(found.front().first_pin, found.front().second_pin) == "1" && std::max(found.front().first_pin, found.front().second_pin) == "4",
            "a pair on two pins of a row of crowded pins with two pins between them is reported with its part, pins and distance: " + std::to_string(found.size()) +
                (found.empty() ? std::string() : " " + found.front().part + " " + found.front().first_pin + " " + found.front().second_pin + " " + std::to_string(found.front().between) + " " + std::to_string(found.front().apart)));
    const Readiness refused = route_ready(split, RunSetup{});
    require(!refused.ready() && refused.findings() == 1 && refused.report.find("ROUTE READY: FAIL (1 findings)") != std::string::npos, "a split pair fails the board: " + refused.report);
    require(split_pairs(World(row_board(1))).empty(), "a pair on neighbouring pins of the row is not reported");
    const std::vector<SplitPair> straddled = split_pairs(World(row_board(2)));
    require(straddled.size() == 1 && straddled.front().between == 1 && !straddled.front().hard(), "a pair across one pin of its row is reported and does not fail the board");
    Board walled = board_of(2);
    const Nm reach = 2 * unit;
    const std::array<Point, 4> corners{Point{left.x - reach, left.y - reach}, Point{left.x + reach, left.y - reach}, Point{left.x + reach, left.y + reach}, Point{left.x - reach, left.y + reach}};
    for (const std::size_t layer : {std::size_t{0}, std::size_t{1}})
        for (std::size_t side = 0; side < corners.size(); ++side) walled.fixed.push_back(track(walled, ground, layer, corners[side], corners[(side + 1) % corners.size()]));
    const Readiness closed = route_ready(walled, RunSetup{});
    const auto named = std::find_if(closed.shut.begin(), closed.shut.end(), [](const ShutPad& shut) { return shut.pin == "A.1"; });
    require(!closed.ready() && named != closed.shut.end() && named->planned && !named->apart && named->net == "first",
            "a pad walled in by fixed copper of another net on every layer is reported as shut in on the planned board: " + closed.report);
    const Readiness clean = route_ready(board_of(2), RunSetup{});
    require(clean.ready() && clean.split.empty() && clean.shut.empty() && clean.report.substr(clean.report.size() - std::string("ROUTE READY: PASS\n").size()) == "ROUTE READY: PASS\n",
            "a small board with room everywhere passes: " + clean.report);
}

void stubs_leave_every_pin_a_way_out() {
    using namespace fixture;
    const Nm long_half = 2 * unit / 5, short_half = unit / 8, row_pitch = unit / 2, column = 10 * unit, far_column = 14 * unit, top = 10 * unit;
    const Nm belly_gap = unit / 5, pocket = 9 * unit / 20, blocker_wide = 11 * unit / 20, blocker_half = 23 * unit / 100;
    const int rows = 3, far_rows = 4;
    Board board = board_of(2);
    board.rules.least_track = track_width / 2;
    board.rules.pad_vias = false;
    board.nets = {{"UP", 0}, {"MID", 0}, {"DOWN", 0}, {"OTHER", 0}, {"BELLY", 0}};
    const int up = 0, middle = 1, down = 2, other = 3, belly = 4;
    board.fixed.clear();
    for (const Nm at_x : {column, far_column})
        for (int row = 0; row < (at_x == column ? rows : far_rows); ++row) {
            const Point at{at_x, top + row * row_pitch};
            const int net = at_x != column ? no_net : row == 0 ? up : row == 1 ? middle : down;
            board.fixed.push_back({ItemKind::pad, net, 0, 0, rectangle({at.x - long_half, at.y - short_half, at.x + long_half, at.y + short_half}), 0,
                                   "U1." + std::to_string(board.fixed.size() + 1)});
        }
    board.fixed.push_back({ItemKind::pad, belly, 0, 0, rectangle({column + long_half + belly_gap, top - short_half, far_column - long_half - belly_gap, top + (rows - 1) * row_pitch + short_half}), 0, "U1.8"});
    const Point ahead{column - long_half - pocket, top + row_pitch};
    board.fixed.push_back({ItemKind::pad, other, 0, 0, rectangle({ahead.x - blocker_wide, ahead.y - blocker_half, ahead.x, ahead.y + blocker_half}), 0, "C1.1"});
    board.fixed.push_back(pad(up, {30 * unit, 5 * unit}, "J1.1"));
    board.fixed.push_back(pad(middle, {30 * unit, 15 * unit}, "J1.2"));
    board.fixed.push_back(pad(down, {30 * unit, 25 * unit}, "J1.3"));
    const Readiness bare = route_ready(board, RunSetup{});
    require(bare.ready() && bare.shut.empty(),
            "a pin whose one way out runs between its neighbours' pad ends and a pad in front of it is not shut in by their exit stubs, which may not both reach past it: " + bare.report);
    World world(board);
    RunSetup dbg;
    dbg.progress = [](const std::string& line) { std::cerr << "[ways] " << line << "\n"; };
    const RunReport run = route_all(world, dbg);
    require(run.held >= 1 && run.complete(), "the router holds that way open while it lays the stubs and then joins every pin: " + run.summary(board));
}

namespace escape_fixture {
constexpr Nm pitch = 2 * fixture::unit / 5, pad_wide = 23 * fixture::unit / 100, pad_long = 33 * fixture::unit / 50;
constexpr Nm small_pad = fixture::unit / 4, small_drill = 3 * fixture::unit / 20, via_hole_gap = fixture::unit / 5, narrow_pitch = 3 * fixture::unit / 10;
constexpr std::size_t full_row = 50, short_row = 10, every_third = 3;
}

std::vector<std::vector<Item>> escape_pieces(const EscapeRow& row, const EscapeRoom& room) {
    std::vector<std::vector<Item>> pieces;
    for (std::size_t index = 0; index < row.lanes.size(); ++index) {
        const EscapeLane& lane = row.lanes[index];
        const EscapePath& path = room.paths[index];
        std::vector<Point> points{{lane.along, 0}};
        if (path.bend != 0) {
            points.push_back({lane.along, path.turn});
            points.push_back({path.offset, path.bend});
        }
        points.push_back({path.offset, path.end});
        pieces.emplace_back();
        for (std::size_t at = 0; at + 1 < points.size(); ++at)
            if (points[at].x != points[at + 1].x || points[at].y != points[at + 1].y) pieces.back().push_back({ItemKind::track, 0, 0, 0, capsule(points[at], points[at + 1], lane.width / 2), 0, {}});
        if (lane.drilled()) pieces.back().push_back({ItemKind::via, 0, 0, 0, disc(points.back(), lane.via_pad / 2), lane.via_drill, {}});
    }
    return pieces;
}

bool escape_lanes_clear(const EscapeRow& row, const EscapeRoom& room) {
    const std::vector<std::vector<Item>> pieces = escape_pieces(row, room);
    for (std::size_t one = 0; one < pieces.size(); ++one) {
        for (std::size_t two = one + 1; two < pieces.size(); ++two)
            for (const Item& first : pieces[one])
                for (const Item& second : pieces[two]) {
                    if (!apart(first.shape, second.shape, row.clearance)) return false;
                    if (first.kind == ItemKind::via && second.kind == ItemKind::via && !apart(disc(first.shape.core[0], first.drill / 2), disc(second.shape.core[0], second.drill / 2), row.hole_gap)) return false;
                }
        for (Nm along = 0; along <= row.span; along += row.pitch) {
            if (along == row.lanes[one].along) continue;
            const Shape pad = rectangle({along - row.pad_width / 2, -escape_fixture::pad_long, along + row.pad_width / 2, 0});
            for (const Item& item : pieces[one])
                if (!apart(item.shape, pad, row.clearance)) return false;
        }
    }
    return true;
}

EscapeRow escape_row_of(const std::string& pattern, std::size_t pins, Nm via_pad, Nm via_drill, Nm hole_gap) {
    using namespace fixture;
    EscapeRow row{escape_fixture::pitch, static_cast<Nm>(pins - 1) * escape_fixture::pitch, escape_fixture::pad_wide, clearance, hole_gap, {}};
    for (std::size_t pin = 0; pin < pins; ++pin) {
        const char kind = pattern[pin % pattern.size()];
        if (kind == '.') continue;
        const bool pair = kind == 'c';
        row.lanes.push_back({static_cast<Nm>(pin) * escape_fixture::pitch, track_width, clearance, pair ? 0 : via_pad, pair ? 0 : via_drill});
    }
    return row;
}

void escape_rooms_keep_every_lane_clear() {
    using namespace fixture;
    const EscapeRow full = escape_row_of("o", escape_fixture::full_row, via_pad, via_drill, hole_space);
    const EscapeRoom room = escape_room(full);
    require(room.unfit.empty() && room.levels == 2 && room.paths.size() == escape_fixture::full_row && room.before == room.after && room.before > 0,
            "a full row of fifty pins at 0.4 mm fans out to two staggered via levels, as wide on both sides: " + room.unfit);
    bool spread = true;
    for (std::size_t index = 1; index < room.paths.size(); ++index)
        spread = spread && room.paths[index].offset - room.paths[index - 1].offset == via_pad / 2 + clearance + track_width / 2;
    require(spread, "the lanes of a full row stand a via's half pad, a clearance and a half track apart, so any lane's track passes any neighbour's via");
    require(escape_lanes_clear(full, room), "no two lanes of a full row, nor a lane and a neighbour's pad, come closer than the clearance, and no two holes closer than the hole spacing");
    for (const std::string& pattern : {std::string("o.o"), std::string("oo.ooo..o"), std::string("ooccoo"), std::string("oc.co..o"), std::string("c")}) {
        const EscapeRow row = escape_row_of(pattern, escape_fixture::full_row, via_pad, via_drill, hole_space);
        const EscapeRoom laid = escape_room(row);
        require(laid.unfit.empty() && escape_lanes_clear(row, laid), "a row whose lanes follow " + pattern + " is laid clear: " + laid.unfit);
        if (pattern.find('c') == std::string::npos)
            require(laid.front <= room.front && laid.before <= room.before, "a row with fewer drilled lanes than pins needs no more room than a full one: " + pattern);
    }
    const EscapeRow small = escape_row_of("o", escape_fixture::full_row, escape_fixture::small_pad, escape_fixture::small_drill, escape_fixture::via_hole_gap);
    const EscapeRoom straight = escape_room(small);
    require(straight.unfit.empty() && straight.levels == 1 && std::all_of(straight.paths.begin(), straight.paths.end(), [](const EscapePath& path) { return path.bend == 0; }) &&
                escape_lanes_clear(small, straight) && straight.front < room.front,
            "with a 0.25 mm via and a 0.2 mm hole spacing the same row takes a via straight in front of every pin at one level: the room follows the rules it is given");
    EscapeRow tight = escape_row_of("o", escape_fixture::short_row, via_pad, via_drill, hole_space);
    tight.pitch = escape_fixture::narrow_pitch;
    for (std::size_t index = 0; index < tight.lanes.size(); ++index) tight.lanes[index].along = static_cast<Nm>(index) * escape_fixture::narrow_pitch;
    tight.span = static_cast<Nm>(escape_fixture::short_row - 1) * escape_fixture::narrow_pitch;
    require(!escape_room(tight).unfit.empty(), "a row whose pitch leaves no room for a track beside a neighbour's pad is reported unfit, not laid");
    std::vector<EscapePin> pins;
    for (std::size_t pin = 0; pin < escape_fixture::short_row; ++pin)
        pins.push_back({static_cast<Nm>(pin) * escape_fixture::pitch, pin % escape_fixture::every_third == 0 ? EscapeNeed::signal : EscapeNeed::plane, track_width, clearance, via_pad, via_drill});
    const EscapePlan plan = escape_plan(escape_fixture::pitch, escape_fixture::pad_wide, track_width / 2, hole_space, pins);
    std::size_t inward = 0;
    bool spaced = true, laned = true;
    for (std::size_t pin = 0; pin < pins.size(); ++pin) {
        inward += plan.inward[pin] ? 1 : 0;
        if (plan.inward[pin] && pin > 0 && plan.inward[pin - 1]) spaced = false;
        if (pins[pin].need == EscapeNeed::signal && plan.inward[pin]) laned = false;
    }
    require(spaced && laned && inward > 0 && plan.laned.size() + inward == pins.size() && plan.room.unfit.empty(),
            "a plane pin takes an inward slot only where no neighbour's inward via stands within the via spacing, a signal never does, and every other pin takes a lane");
}

void boards_are_routed_in_several_orders() {
    using namespace fixture;
    RoutedBoard few{"", "", "", false, false, 1, 4, 2, 90.0}, many{"", "", "", false, false, 2, 0, 1, 10.0};
    require(routed_better(few, many) && !routed_better(many, few), "the route with fewer connections open is the better one whatever else it has");
    many.open = few.open;
    require(routed_better(many, few), "with as many open, the one with fewer faults found by the check is better");
    many.faults = few.faults;
    require(routed_better(many, few), "with as many faults, the one with less track is better");
    many.length = few.length;
    require(routed_better(many, few) && !routed_better(few, many), "with all of them equal, the earlier order is kept, so the choice is the same on every run");
    const auto route_of = [](std::size_t order, bool complete, bool stopped, std::size_t open, double length) {
        RoutedBoard one{"", "", "", complete, stopped, open, 0, order, length};
        return one;
    };
    const std::vector<RoutedBoard> clean_two{route_of(0, false, false, 3, 10.0), route_of(1, false, false, 1, 10.0), route_of(2, true, false, 0, 90.0), route_of(3, true, false, 0, 10.0)};
    require(clean_two[kept_route(clean_two, 4)].order == 2, "of the orders complete and clean the lowest is kept, even when a higher one has less track");
    const std::vector<RoutedBoard> stopped_above{route_of(0, false, false, 3, 10.0), route_of(1, true, false, 0, 50.0), route_of(2, false, true, 0, 0.0), route_of(3, true, false, 0, 10.0)};
    require(stopped_above[kept_route(stopped_above, 4)].order == 1, "an order stopped above one complete and clean does not change the order kept");
    const std::vector<RoutedBoard> none_clean{route_of(0, false, false, 3, 10.0), route_of(1, false, false, 1, 50.0), route_of(2, false, false, 1, 20.0)};
    require(none_clean[kept_route(none_clean, 3)].order == 2, "with no order complete and clean the fewest open, then the least track, is kept");
    const std::vector<RoutedBoard> stopped_wrongly{route_of(0, false, false, 3, 10.0), route_of(1, false, true, 0, 0.0), route_of(2, true, false, 0, 10.0)};
    refuses([&] { kept_route(stopped_wrongly, 3); }, "an order stopped below every order complete and clean is refused");
    {
        Board stopping = board_of(2);
        stopping.validate();
        World world(stopping);
        const std::atomic<std::size_t> lowest{1};
        RunSetup late;
        late.order = 2;
        late.lowest_clean = &lowest;
        const RunReport cut = route_all(world, late);
        require(cut.stopped && world.routed().empty(), "an order above one already complete and clean stops before it lays a net");
        RunSetup early;
        early.order = 1;
        early.lowest_clean = &lowest;
        World other(stopping);
        require(!route_all(other, early).stopped, "the order complete and clean is not stopped by itself");
    }
    Board board = board_of(2);
    board.validate();
    RunSetup stated;
    stated.order = 3;
    World first(board), again(board), plain(board);
    const RunReport one = route_all(first, stated), two = route_all(again, stated), reference = route_all(plain, RunSetup{});
    require(one.complete() && reference.complete() && one.summary(board) == two.summary(board), "a board routes the same way twice in the same order of its nets");
    const RoutedBoard routed = route_board(sample_board, schgen::parse_json_text(sample_project), RunSetup{});
    require(routed.complete && routed.order == 0 && routed.report.find("ROUTE ORDERS") == std::string::npos, "a board whose first route is complete and clean is routed once, in the stated order");
    RunSetup several;
    several.orders = 3;
    const RoutedBoard together = route_board(sample_board, schgen::parse_json_text(sample_project), several);
    require(together.complete && together.order == 0 && together.board_text == routed.board_text && together.report.find("ROUTE ORDERS") == std::string::npos,
            "with several orders started at once, a first order that is complete and clean is kept exactly as when it runs alone");
    RunSetup none;
    none.orders = 0;
    refuses([&] { route_board(sample_board, schgen::parse_json_text(sample_project), none); }, "a route with no order of the nets is refused");
}

void heavy_branches_carry_their_own_current() {
    using namespace fixture;
    Board board = board_of(2);
    for (Layer& layer : board.rules.layers) layer.copper = copper;
    const Point near{left.x + 2 * unit, left.y}, far{left.x, left.y + 8 * unit};
    board.fixed = {pad(first_net, left, "A.1"), pad(first_net, near, "B.1"), pad(first_net, far, "C.1")};
    board.pin_current["A.1"] = heavy_amps;
    board.pin_current["B.1"] = -(heavy_amps - trickle_amps);
    board.pin_current["C.1"] = -trickle_amps;
    const HeavyCheck check = heavy_check(World(board));
    const double heavy_track = schgen::layout::to_mm(width_for(heavy_amps - trickle_amps, copper, false));
    const double light_track = schgen::layout::to_mm(width_for(trickle_amps, copper, false));
    const double expected = heavy_track * schgen::layout::to_mm(near.x - left.x) + light_track * schgen::layout::to_mm(far.y - left.y);
    require(check.nets.size() == 1 && std::fabs(check.area - expected) < share_tolerance,
            "each branch of a heavy net is charged the track its own current needs, not the net's largest: " + check.report);
}

void known_faults_match_the_check() {
    verify_faults(true);
    fenced_pins_are_negotiated_free();
    wide_copper_stays_for_thin_nets();
    verify_faults(false);
}

void pour_widths_match_the_path_by_path_flow() {
    verify_widths(true);
    planner_agrees_with_the_check();
    heavy_pins_drop_where_their_pour_has_room();
    drop_vias_spread_until_their_pour_is_wide_enough();
    necks_are_judged_at_the_checks_width();
    single_draw_rails_are_left_to_tracks();
    rails_the_power_layer_cannot_carry_move_to_tracks();
    verify_widths(false);
}

int main() {
    try {
        pour_widths_match_the_path_by_path_flow();
        known_faults_match_the_check();
        pad_vias_follow_the_setup();
        boards_are_routed_in_several_orders();
        planner_agrees_with_the_check();
        heavy_pins_drop_where_their_pour_has_room();
        fixed_copper_is_judged_like_routed_copper();
        drop_vias_spread_until_their_pour_is_wide_enough();
        necks_are_judged_at_the_checks_width();
        single_draw_rails_are_left_to_tracks();
        rails_left_to_tracks_are_laid_at_plan_time();
        copper_no_power_seed_can_lay_fails_the_plane_at_once();
        rails_the_power_layer_cannot_carry_move_to_tracks();
        tracks_carry_every_pin_they_join();
        plane_lookup_is_exact();
        pours_are_not_cut();
        corridors_are_kept();
        landed_vias_are_measured();
        partly_landed_pins_keep_their_room();
        spokes_are_kept_clear();
        lanes_are_kept_until_left();
        geometry_is_exact();
        layer_counts_are_input();
        world_judges_and_undoes();
        verifier_finds_every_fault();
        router_joins_a_board();
        board_file_is_the_input();
        pairs_run_coupled();
        pairs_leave_a_dense_row_coupled();
        shut_exits_are_named();
        tracks_carry_their_current();
        plane_pins_join_planted_copper();
        straddled_pins_are_guarded();
        ways_drill_pours_together();
        wide_copper_stays_for_thin_nets();
        drops_aim_at_the_nearest_place_for_a_via();
        guard_verdicts_match_when_judged_again();
        fenced_pins_are_negotiated_free();
        side_by_side_vias_keep_their_hole_spacing();
        resumed_copper_splits_into_its_connections();
        routing_resumes_from_a_routed_board();
        resumed_pairs_stay_as_laid();
        layer_changes_carry_their_current();
        settled_pins_are_measured_as_the_check_measures();
        heavy_branches_carry_their_own_current();
        power_layer_is_shared();
        power_seeds_vary_the_plan();
        power_seeds_are_chosen();
        route_readiness_is_judged();
        stubs_leave_every_pin_a_way_out();
        escape_rooms_keep_every_lane_clear();
        std::cout << "route contracts: " << checks << " checks passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << "\n";
        return 1;
    }
}
