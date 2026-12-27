#include "schgen/perf_config.hpp"
#include "schgen/route_ampacity.hpp"
#include "schgen/route_board.hpp"
#include "schgen/route_branch.hpp"
#include "schgen/route_bridge.hpp"
#include "schgen/route_check.hpp"
#include "schgen/route_global.hpp"
#include "schgen/route_guard.hpp"
#include "schgen/route_pair.hpp"
#include "schgen/route_power.hpp"
#include "schgen/route_run.hpp"
#include "schgen/route_search.hpp"

#include <algorithm>
#include <atomic>
#include <future>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>

namespace {

using namespace schgen::route;

namespace fixture {
constexpr Nm unit = 1000000;
constexpr Nm track_width = unit / 5, clearance = 3 * unit / 20, pad_half = unit / 4;
constexpr Nm via_pad = 9 * unit / 20, via_drill = unit / 5, via_length = 5 * unit / 2;
constexpr Nm edge = 3 * unit / 10, hole_clear = unit / 5, hole_space = 9 * unit / 20;
constexpr Box outline{0, 0, 40 * unit, 30 * unit};
constexpr int ground = 4, wall = 5;
constexpr std::size_t crossing_nets = 4, plane_layer = 1;
constexpr Nm left_x = 5 * unit, right_x = 35 * unit, first_y = 13 * unit, wall_x = 20 * unit, wall_step = unit / 2;
constexpr Nm gap_from = 14 * unit, gap_to = 15 * unit, wall_from = 2 * unit, wall_to = 28 * unit;
constexpr Point far_corner{2 * unit, 2 * unit};
constexpr Nm guide_cell = 5 * unit;
constexpr std::size_t guide_columns = 8, guide_rows = 6, low_row = 4, pad_row = 2, from_column = 1, to_column = 6;
constexpr Point guided_from{7 * unit, 12 * unit}, guided_to{32 * unit, 12 * unit};
constexpr Nm low_line = 20 * unit, straight_line = 13 * unit;
}

int checks = 0;

void require(bool condition, const std::string& what) {
    ++checks;
    if (!condition) throw std::runtime_error("route global contract failed: " + what);
}

Item pad(int net, Point at, const std::string& owner, std::size_t first = 0, std::size_t last = 0) {
    using namespace fixture;
    return {ItemKind::pad, net, first, last, rectangle({at.x - pad_half, at.y - pad_half, at.x + pad_half, at.y + pad_half}), 0, owner};
}

Board board_of(std::size_t layers, bool plane) {
    using namespace fixture;
    Board board;
    board.outline = outline;
    for (std::size_t layer = 0; layer < layers; ++layer)
        board.rules.layers.push_back(plane && layer == plane_layer ? Layer{"plane", LayerKind::plane, ground} : Layer{"signal " + std::to_string(layer), LayerKind::signal, no_net});
    board.rules.classes = {{"signal", track_width, clearance, 0}};
    board.rules.vias = {{"through", via_pad, via_drill, 0, layers - 1}};
    board.rules.edge_clearance = edge;
    board.rules.hole_clearance = hole_clear;
    board.rules.hole_spacing = hole_space;
    board.nets = {{"a", 0}, {"b", 0}, {"c", 0}, {"d", 0}, {"ground", 0}, {"wall", 0}};
    return board;
}

void crowded_nets_spread() {
    using namespace fixture;
    Board board = board_of(2, false);
    std::vector<GlobalNet> nets;
    for (std::size_t index = 0; index < crossing_nets; ++index) {
        const Nm y = first_y + static_cast<Nm>(index) * unit;
        board.fixed.push_back(pad(static_cast<int>(index), {left_x, y}, "L." + std::to_string(index)));
        board.fixed.push_back(pad(static_cast<int>(index), {right_x, y}, "R." + std::to_string(index)));
        nets.push_back({static_cast<int>(index), false, {{{left_x, y}, 0, 0}, {{right_x, y}, 0, 0}}});
    }
    for (Nm y = wall_from; y <= wall_to; y += wall_step)
        if (y < gap_from || y > gap_to) board.fixed.push_back(pad(wall, {wall_x, y}, "W." + std::to_string(y / wall_step)));
    board.validate();
    const World world(board);
    const GlobalPlan plan = plan_global(world, nets, via_length);
    require(plan.report.overuse.size() > 1 && plan.report.overuse.front() > 0, "four nets planned alone all take the one gap in the wall, which carries fewer: " + plan.report.text);
    require(plan.report.kept >= 1 && plan.report.overuse[plan.report.kept - 1] <= 0, "the negotiation ends with no cell side and no via site overused: " + plan.report.text);
    require(plan.report.vias >= 2, "a net the gap has no room for goes round on the other layer: " + plan.report.text);
    for (std::size_t index = 0; index < crossing_nets; ++index) {
        const Nm y = first_y + static_cast<Nm>(index) * unit;
        require(plan.guide.planned(static_cast<int>(index)) && plan.guide.holds(static_cast<int>(index), {left_x, y}, 0) && plan.guide.holds(static_cast<int>(index), {right_x, y}, 0),
                "each net's planned way holds both its pins");
        require(!plan.guide.holds(static_cast<int>(index), far_corner, 0), "a cell far from a net's way is not on it");
    }
    require(plan.guide.holds(ground, far_corner, 0), "a net that was not planned is held to no way");
    const GlobalPlan again = plan_global(world, nets, via_length);
    require(again.report.text == plan.report.text && again.guide.nodes == plan.guide.nodes, "the same board plans the same way twice");
}

void plane_pins_take_a_via_site() {
    using namespace fixture;
    Board board = board_of(3, true);
    board.fixed = {pad(ground, {left_x, first_y}, "A.1"), pad(ground, {right_x, first_y}, "B.1")};
    board.validate();
    const World world(board);
    const GlobalPlan plan = plan_global(world, {{ground, true, {{{left_x, first_y}, 0, 0}, {{right_x, first_y}, 0, 0}}}}, via_length);
    require(plan.report.vias == 2, "each surface pin of a plane net is planned one via to its plane: " + plan.report.text);
    require(plan.report.overuse.size() == 1 && plan.report.overuse.front() <= 0, "two drops on an empty board overuse nothing");
    require(plan.guide.holds(ground, {left_x, first_y}, 0), "a plane pin's way holds the pin");
}

void search_follows_the_planned_way() {
    using namespace fixture;
    Board board = board_of(1, false);
    board.fixed = {pad(0, guided_from, "A.1"), pad(0, guided_to, "B.1")};
    board.validate();
    const World world(board);
    GlobalGuide guide;
    guide.box = outline;
    guide.cell = guide_cell;
    guide.columns = guide_columns;
    guide.rows = guide_rows;
    guide.slot_of = {0};
    std::vector<std::uint32_t>& way = guide.nodes[0];
    for (std::size_t row = pad_row; row <= low_row; ++row) {
        way.push_back(static_cast<std::uint32_t>(row * guide_columns + from_column));
        way.push_back(static_cast<std::uint32_t>(row * guide_columns + to_column));
    }
    for (std::size_t column = from_column; column <= to_column; ++column) way.push_back(static_cast<std::uint32_t>(low_row * guide_columns + column));
    std::sort(way.begin(), way.end());
    way.erase(std::unique(way.begin(), way.end()), way.end());
    const auto lowest = [](const SearchResult& found) {
        Nm most = 0;
        for (const Item& item : found.path->items)
            for (std::size_t corner = 0; corner < item.shape.count; ++corner) most = std::max(most, item.shape.core[corner].y);
        return most;
    };
    SearchSetup setup;
    const SearchResult plain = find_path(world, setup, 0, {0}, {1});
    require(plain.path && lowest(plain) < straight_line, "with no planned way the track runs straight between its pads");
    setup.guide = &guide;
    const SearchResult guided = find_path(world, setup, 0, {0}, {1});
    require(guided.path && lowest(guided) >= low_line, "with a planned way round, the track follows it, since a step off it costs three times its length");
    require(guided.path->length > plain.path->length, "the planned way is the longer one here, and is still taken");
}

void micro_pinch_bridges_moat_to_spacious_donor() {
    using namespace fixture;
    Board board = board_of(3, false);
    const Nm copper = 7 * unit / 200;
    const Nm wide_drill = 3 * unit / 10;
    const Nm power_cell = static_cast<Nm>(constants::power_cell.value);
    for (Layer& layer : board.rules.layers) layer.copper = copper;
    board.rules.vias.front().drill = wide_drill;
    const Nm lower_wall_y1 = 5 * unit, upper_wall_y0 = 24 * unit;
    board.fixed.push_back({ItemKind::keepout, no_net, plane_layer, plane_layer, rectangle({outline.x0, outline.y0, outline.x1, lower_wall_y1}), 0, "lower wall"});
    board.fixed.push_back({ItemKind::keepout, no_net, plane_layer, plane_layer, rectangle({outline.x0, upper_wall_y0, outline.x1, outline.y1}), 0, "upper wall"});
    const Nm pocket_x0 = 17 * unit + unit / 2, pocket_x1 = 22 * unit + unit / 2, pocket_wall = unit / 2;
    const Nm shelf_y1 = 9 * unit + unit / 4, pocket_y1 = 11 * unit + 3 * unit / 4;
    board.fixed.push_back({ItemKind::keepout, no_net, plane_layer, plane_layer, rectangle({pocket_x0, outline.y0, pocket_x1, shelf_y1}), 0, "neighbor shelf"});
    board.fixed.push_back({ItemKind::keepout, no_net, plane_layer, plane_layer, rectangle({pocket_x0, outline.y0, pocket_x0 + pocket_wall, pocket_y1}), 0, "pocket left"});
    board.fixed.push_back({ItemKind::keepout, no_net, plane_layer, plane_layer, rectangle({pocket_x1 - pocket_wall, outline.y0, pocket_x1, pocket_y1}), 0, "pocket right"});
    const Nm arch_bar_x0 = 6 * unit, arch_bar_x1 = 34 * unit, arch_bar_y0 = 20 * unit + unit / 2, arch_bar_y1 = 21 * unit;
    board.fixed.push_back({ItemKind::keepout, no_net, plane_layer, plane_layer, rectangle({arch_bar_x0, arch_bar_y0, arch_bar_x1, arch_bar_y1}), 0, "arch bar"});
    const Nm neighbor_left_x = 19 * unit, neighbor_right_x = 21 * unit;
    const Nm neighbor_y = 10 * unit + unit / 2;
    const Nm tight_y = 13 * unit;
    const Nm bridge_y = 14 * unit + unit / 2;
    const Nm bridge_top_y = 22 * unit + unit / 2;
    const Nm bridge_outer_left_x = 2 * unit, bridge_outer_right_x = 38 * unit;
    const Nm bridge_top_left_x = 3 * unit, bridge_top_right_x = 37 * unit;
    const Nm spacious_y = 16 * unit + 3 * unit / 4;
    const Nm spacious_left_x = 7 * unit, spacious_right_x = 33 * unit;
    board.fixed.push_back(pad(0, {left_x, tight_y}, "T.1"));
    board.fixed.push_back(pad(0, {right_x, tight_y}, "T.2"));
    board.fixed.push_back(pad(1, {neighbor_left_x, neighbor_y}, "N.1"));
    board.fixed.push_back(pad(1, {neighbor_right_x, neighbor_y}, "N.2"));
    board.fixed.push_back(pad(2, {bridge_outer_left_x, bridge_y}, "B.1"));
    board.fixed.push_back(pad(2, {bridge_outer_right_x, bridge_y}, "B.2"));
    board.fixed.push_back(pad(2, {bridge_top_left_x, bridge_top_y}, "B.3"));
    board.fixed.push_back(pad(2, {bridge_top_right_x, bridge_top_y}, "B.4"));
    board.fixed.push_back(pad(3, {spacious_left_x, spacious_y}, "S.1"));
    board.fixed.push_back(pad(3, {spacious_right_x, spacious_y}, "S.2"));
    const double tight_amps = 2.15;
    const double neighbor_amps = 2.25;
    const double spacious_amps = 2.30;
    board.pin_current = {{"T.1", tight_amps}, {"T.2", -tight_amps}, {"N.1", neighbor_amps}, {"N.2", -neighbor_amps}, {"S.1", spacious_amps}, {"S.2", -spacious_amps}};
    board.validate();
    const World world(board);
    const PlanRules rules{clearance, track_width, false};
    PowerVariant no_relief = power_variant(0);
    no_relief.relief = false;
    const PowerPlan baseline = plan_power(world, plane_layer, {0, 1, 2, 3}, power_cell, no_relief, rules);
    const PowerPlan plan = plan_power(world, plane_layer, {0, 1, 2, 3}, power_cell, power_variant(0), rules);
    std::string push_text;
    for (const auto& p : plan.pushes) push_text += "(" + std::to_string(p.first) + "->" + std::to_string(p.second) + ") ";
    require(!baseline.ample() && baseline.rails.size() == 4 && baseline.rails[0].needed > baseline.rails[0].corridor,
            "without relief the rail is pinched: " + baseline.summary(board));
    require(plan.ample(), "micro-pinched rail bridges moat across local_radius to spacious donor: " + plan.summary(board));
    require(baseline.rails[2].joined == 4, "bridge rail 2 sits cleanly between tight rail 0 and spacious rail 3: " + baseline.summary(board));
    require(std::any_of(plan.pushes.begin(), plan.pushes.end(), [](const auto& p) { return p.first == 0 && p.second == 3; }),
            "micro-pinched rail pushes into spacious donor 3 rather than stopping at closer tight neighbor 1; pushes=[" + push_text + "] base=" + baseline.summary(board));
}

void rectangular_pth_drill_center_clearance() {
    using namespace fixture;
    Board board = board_of(2, false);
    const Point pth_center{10 * unit, 10 * unit};
    const Nm pth_half = unit;
    const Nm pth_drill = unit;
    board.fixed.push_back({ItemKind::pad, 0, 0, 1, rectangle({pth_center.x - pth_half, pth_center.y - pth_half, pth_center.x + pth_half, pth_center.y + pth_half}), pth_drill, "J19.1"});
    const Item safe_track{ItemKind::track, 1, 0, 0, capsule({8 * unit, 87 * unit / 10}, {12 * unit, 87 * unit / 10}, track_width / 2), 0, {}};
    const World safe_world(board);
    require(!safe_world.conflict(safe_track).has_value(),
            "track clearing rectangular PTH center drill by > hole_clearance passes World::conflict even near pad corner core[0]");
    const CheckReport safe_report = verify(board, {safe_track});
    require(safe_report.holes.empty() && safe_report.clearances.empty() && safe_report.shorts.empty(),
            "track clearing rectangular PTH center drill passes verify without false hole fault");

    board.rules.hole_clearance = 8 * unit / 10;
    const World tight_world(board);
    require(tight_world.conflict(safe_track).has_value(),
            "track violating rectangular PTH center drill hole_clearance fails World::conflict");
    const CheckReport tight_report = verify(board, {safe_track});
    require(tight_report.holes.size() == 1,
            "track violating rectangular PTH center drill hole_clearance fails verify with 1 hole fault");
}

void branch_amps_peels_pad_grazing_ears() {
    const double sw_amps = 1.854;
    const std::vector<BranchNode> ear_nodes{
        {sw_amps, 0.0, false, false},
        {0.0, 0.0, false, true},
        {0.0, sw_amps, false, false},
        {0.0, 0.0, false, true},
        {0.0, 0.0, false, true},
        {0.0, 0.0, false, false},
    };
    const std::vector<std::vector<std::size_t>> ear_touch{
        {1, 3, 4},
        {0, 2, 3},
        {1},
        {0, 1, 4},
        {0, 3, 5},
        {4},
    };
    const std::vector<double> ear_amps = branch_amps(ear_nodes, ear_touch, BranchCluster::finished);
    require(ear_amps[1] == sw_amps, "main switching trunk carries full current");
    require(ear_amps[3] == 0.0 && ear_amps[4] == 0.0, "two-segment 0 A pad-grazing bootstrap ear is peeled to 0 A");
    require(ear_amps[5] == 0.0, "bootstrap pad carries 0 A");

    const double ring_amps = 2.0;
    const std::vector<BranchNode> ring_nodes{
        {ring_amps, 0.0, false, false},
        {0.0, 0.0, false, true},
        {0.0, 0.0, false, true},
        {0.0, ring_amps, false, false},
    };
    const std::vector<std::vector<std::size_t>> ring_touch{
        {1, 2},
        {0, 3},
        {0, 3},
        {1, 2},
    };
    const std::vector<double> real_ring = branch_amps(ring_nodes, ring_touch, BranchCluster::finished);
    require(real_ring[1] == ring_amps && real_ring[2] == ring_amps, "real parallel copper ring still carries through current");
}

void split_plane_neck_rejects_severing_foreign_via() {
    using namespace fixture;
    Board board = board_of(3, true);
    const int rail = 0, sig = 1;
    const Nm neck_least = unit / 4;
    const Nm neck_clear = unit / 5;
    const Nm reg_via_pad = 65 * unit / 100;
    const Nm reg_via_drill = 3 * unit / 10;
    board.rules.vias.front() = {"through", reg_via_pad, reg_via_drill, 0, 2};
    Layer& plane = board.rules.layers[plane_layer];
    plane = Layer{"plane", LayerKind::plane, rail};
    plane.copper = 17500;
    plane.regions = {
        Region{rail,
               {{2 * unit, 2 * unit}, {15 * unit, 2 * unit}, {15 * unit, 14 * unit}, {25 * unit, 14 * unit},
                {25 * unit, 2 * unit}, {38 * unit, 2 * unit}, {38 * unit, 28 * unit}, {25 * unit, 28 * unit},
                {25 * unit, 14 * unit + 8 * unit / 10}, {15 * unit, 14 * unit + 8 * unit / 10}, {15 * unit, 28 * unit}, {2 * unit, 28 * unit}},
               1, neck_clear, neck_least}
    };
    board.fixed = {pad(rail, {5 * unit, 15 * unit}, "U1.1"), pad(rail, {35 * unit, 15 * unit}, "U2.1")};
    board.validate();
    const World world(board);
    const Item neck_via = via(board, sig, {20 * unit, 14 * unit + 4 * unit / 10});
    require(!world.pours_admit(neck_via) && !world.pierces_safely(neck_via),
            "foreign via severing a single-region split-plane neck is rejected by both pours_admit and pierces_safely");
    const Item safe_far_via = via(board, sig, {20 * unit, 10 * unit});
    require(world.pours_admit(safe_far_via),
            "foreign via well outside the split-plane neck is admitted");
}

void non_bound_signal_prefers_solid_plane_in_global_plan() {
    using namespace fixture;
    Board board = board_of(4, false);
    const Nm outer_cu = 35000, inner_cu = 17500, core = 100000, bulk_gap = 500000;
    const int sig = 0, rail_a = 1, rail_b = 2, gnd = 3;
    board.nets = {{"SIG", 0, false}, {"RAIL_A", 0, false}, {"RAIL_B", 0, false}, {"GND", 0, false}};
    board.references = {gnd};
    board.rules.layers = {
        {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_cu, core},
        {"In1.Cu", LayerKind::plane, rail_a,
         {
             {rail_a, {{unit, unit}, {wall_x - unit, unit}, {wall_x - unit, 29 * unit}, {unit, 29 * unit}}, 0, clearance, track_width, 0},
             {rail_b, {{wall_x + unit, unit}, {39 * unit, unit}, {39 * unit, 29 * unit}, {wall_x + unit, 29 * unit}}, 0, clearance, track_width, 0},
         },
         {}, inner_cu, bulk_gap},
        {"In2.Cu", LayerKind::plane, gnd,
         {{gnd, {{0, 0}, {40 * unit, 0}, {40 * unit, 30 * unit}, {0, 30 * unit}}, 0, clearance, track_width, 0}},
         {}, inner_cu, core},
        {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_cu, 0},
    };
    board.fixed = {pad(sig, {left_x, first_y}, "U1.1", 0, 0), pad(sig, {right_x, first_y}, "U2.1", 0, 0)};
    board.validate();
    require(board.reference_of(0) == std::optional<std::size_t>{1} && board.reference_of(3) == std::optional<std::size_t>{2},
            "F.Cu must reference split In1.Cu and B.Cu must reference solid In2.Cu");
    const World world(board);
    const GlobalPlan gp = plan_global(world, {{sig, false, {{{left_x, first_y}, 0, 0}, {{right_x, first_y}, 0, 0}}, track_width, clearance, 1, false}}, via_length);
    const std::vector<std::uint32_t>* way = gp.guide.way_of(sig);
    require(way != nullptr && !way->empty(), "global plan must produce a guide for non-bound signal");
    const std::optional<std::uint32_t> split_node = gp.guide.node_of({wall_x, first_y}, 0);
    const std::optional<std::uint32_t> solid_node = gp.guide.node_of({wall_x, first_y}, 3);
    require(split_node && solid_node, "mid-board nodes must resolve on F.Cu and B.Cu");
    require(!std::binary_search(way->begin(), way->end(), *split_node) && std::binary_search(way->begin(), way->end(), *solid_node),
            "non-bound signal global plan must detour onto solid-reference B.Cu instead of crossing split under F.Cu");
}

void pour_guard_protects_multipin_part_draw_beside_larger_sink() {
    using namespace fixture;
    Board board = board_of(3, true);
    const int rail = 0, sig = 1;
    const Nm inner_cu = 17500, least = unit / 4;
    const Nm reg_via_pad = 65 * unit / 100, reg_via_drill = 3 * unit / 10;
    const double pin_amps = 0.11, tvs_amps = 1.5, feed_amps = 2.05;
    const Nm pin_need = width_for(pin_amps, inner_cu, true);
    const Nm part_need = width_for(5 * pin_amps, inner_cu, true);
    require(pin_need <= least && part_need > least, "single 0.11 A pin is below least while 5 x 0.11 A aggregate exceeds least");
    const Nm part_corridor = part_need + unit / 2;
    const Nm mid_y = 15 * unit;
    board.rules.vias.front() = {"through", reg_via_pad, reg_via_drill, 0, 2};
    Layer& plane = board.rules.layers[plane_layer];
    plane = Layer{"plane", LayerKind::plane, rail};
    plane.copper = inner_cu;
    plane.regions = {
        Region{rail,
               {{2 * unit, 8 * unit}, {18 * unit, 8 * unit}, {18 * unit, mid_y - part_corridor / 2},
                {38 * unit, mid_y - part_corridor / 2}, {38 * unit, mid_y + part_corridor / 2},
                {18 * unit, mid_y + part_corridor / 2}, {18 * unit, 22 * unit}, {2 * unit, 22 * unit}},
               1, clearance, least}
    };
    board.fixed = {
        pad(rail, {5 * unit, mid_y}, "F.1"),
        pad(rail, {12 * unit, mid_y}, "D3001.1"),
        pad(rail, {30 * unit, mid_y}, "U3001.1"),
        pad(rail, {31 * unit, mid_y}, "U3001.2"),
        pad(rail, {32 * unit, mid_y}, "U3001.3"),
        pad(rail, {33 * unit, mid_y}, "U3001.6"),
        pad(rail, {34 * unit, mid_y}, "U3001.7"),
    };
    board.pin_current = {
        {"F.1", feed_amps},
        {"D3001.1", -tvs_amps},
        {"U3001.1", -pin_amps},
        {"U3001.2", -pin_amps},
        {"U3001.3", -pin_amps},
        {"U3001.6", -pin_amps},
        {"U3001.7", -pin_amps},
    };
    board.validate();
    const World world(board);
    PourGuard pg(world, {plane_layer}, true);
    pg.verify_caches(true);
    const Item choking_via = via(board, sig, {24 * unit, mid_y});
    require(!pg.admits(choking_via) && !world.pours_admit(choking_via),
            "5 x 0.11 A multi-pin IC draw beside a closer 1.5 A sink rejects a foreign via narrowing its corridor below width_for(0.55 A)");
    const Item safe_via = via(board, sig, {24 * unit, 20 * unit});
    require(pg.admits(safe_via) && world.pours_admit(safe_via),
            "foreign via outside the multi-pin IC corridor is admitted");
}

void pour_guard_protects_low_current_pour_connectivity() {
    using namespace fixture;
    Board board = board_of(3, true);
    const int rail = 0, sig = 1;
    const Nm inner_cu = 17500, least = unit / 4;
    const double tiny_amps = 0.006;
    require(width_for(tiny_amps, inner_cu, true) <= least, "0.006 A width sits below least");
    const Nm y0 = 14 * unit, y1 = 15 * unit + 2 * unit / 10, mid_y = (y0 + y1) / 2;
    Layer& plane = board.rules.layers[plane_layer];
    plane = Layer{"plane", LayerKind::plane, rail};
    plane.copper = inner_cu;
    plane.regions = {
        Region{rail, {{2 * unit, y0}, {38 * unit, y0}, {38 * unit, y1}, {2 * unit, y1}}, 1, clearance, least}
    };
    board.fixed = {pad(rail, {5 * unit, mid_y}, "F.1"), pad(rail, {35 * unit, mid_y}, "D.1")};
    board.pin_current = {{"F.1", tiny_amps}, {"D.1", -tiny_amps}};
    board.validate();
    World world(board);
    PourGuard pg(world, {plane_layer}, true);
    pg.verify_caches(true);
    require(pg.guards(plane_layer, rail), "low-current non-reference pour stays registered in PourGuard");
    const Item first_via = via(board, sig, {20 * unit, y0 + 3 * unit / 10});
    require(pg.admits(first_via) && world.pours_admit(first_via), "first foreign via leaving open strip is admitted");
    const std::size_t mark = world.mark();
    world.add(first_via);
    const Item second_via = via(board, sig, {20 * unit, y1 + unit / 20});
    require(!pg.admits(second_via) && !world.pours_admit(second_via),
            "second foreign via outside pour edge and eclipsed by first via is rejected when it severs low-current pour");
    world.rollback(mark);
    require(pg.admits(second_via) && world.pours_admit(second_via),
            "after ripping up first via, cache invalidation restores admission of second via");

    Board cap_board = board;
    cap_board.fixed = {
        pad(rail, {5 * unit, mid_y}, "F.1"),
        pad(rail, {12 * unit, mid_y}, "D.1"),
        pad(rail, {35 * unit, mid_y}, "C1.1"),
    };
    cap_board.validate();
    World cap_world(cap_board);
    PourGuard cap_pg(cap_world, {plane_layer}, true);
    cap_pg.verify_caches(true);
    const Item pinch_a = via(cap_board, sig, {25 * unit, y0 + 3 * unit / 10});
    const Item pinch_b = via(cap_board, sig, {25 * unit, y1 + unit / 20});
    cap_world.add(pinch_a);
    require(cap_pg.admits(pinch_b), "before 0 A cap via lands, severing the empty tail beyond D.1 is admitted");
    const std::size_t cap_mark = cap_world.mark();
    cap_world.add(via(cap_board, rail, {35 * unit, mid_y}));
    require(!cap_pg.admits(pinch_b), "once 0 A cap via lands in pour island, severing it from feeder is rejected");
    cap_world.rollback(cap_mark);
    require(cap_pg.admits(pinch_b), "after ripping up 0 A cap via, severing empty tail is admitted again");
}

void pour_guard_admits_group_evaluates_joint_multi_via_gang() {
    using namespace fixture;
    const Nm inner_cu = 17500, least = unit / 4;
    const Nm reg_via_pad = 65 * unit / 100, reg_via_drill = 3 * unit / 10;
    const double rail_amps = 2.0;
    const Nm need = width_for(rail_amps, inner_cu, true);
    const Nm mid_y = 15 * unit;
    const Nm half_pitch = 45 * unit / 100;
    const int rail = 0, sig = 1;

    const auto make_board = [&](Nm corridor) {
        Board board = board_of(3, true);
        board.rules.vias.front() = {"through", reg_via_pad, reg_via_drill, 0, 2};
        Layer& plane = board.rules.layers[plane_layer];
        plane = Layer{"plane", LayerKind::plane, rail};
        plane.copper = inner_cu;
        plane.regions = {
            Region{rail, {{2 * unit, mid_y - corridor / 2}, {38 * unit, mid_y - corridor / 2}, {38 * unit, mid_y + corridor / 2}, {2 * unit, mid_y + corridor / 2}},
                   1, clearance, least}
        };
        board.fixed = {pad(rail, {5 * unit, mid_y}, "F.1"), pad(rail, {35 * unit, mid_y}, "D.1")};
        board.pin_current = {{"F.1", rail_amps}, {"D.1", -rail_amps}};
        board.validate();
        return board;
    };

    const auto make_gang = [&](const Board& board) {
        return std::vector<Item>{
            via(board, sig, {20 * unit - half_pitch, mid_y - half_pitch}),
            via(board, sig, {20 * unit + half_pitch, mid_y - half_pitch}),
            via(board, sig, {20 * unit - half_pitch, mid_y + half_pitch}),
            via(board, sig, {20 * unit + half_pitch, mid_y + half_pitch}),
        };
    };

    const Board wide_board = make_board(need + 28 * unit / 10);
    const World wide_world(wide_board);
    PourGuard wide_pg(wide_world, {plane_layer}, true);
    wide_pg.verify_caches(true);
    const PourGuard& wide_cpg = wide_pg;
    const std::vector<Item> wide_gang = make_gang(wide_board);
    require(wide_cpg.admits_group({}) && wide_world.pours_admit_group({}),
            "empty hole group is admitted by PourGuard and World");
    require(wide_cpg.admits_group(wide_gang) && wide_world.pours_admit_group(wide_gang),
            "2x2 via gang is admitted when pour has margin for all 4 vias");

    const Board tight_board = make_board(need + 16 * unit / 10);
    const World tight_world(tight_board);
    PourGuard tight_pg(tight_world, {plane_layer}, true);
    tight_pg.verify_caches(true);
    const PourGuard& tight_cpg = tight_pg;
    const std::vector<Item> tight_gang = make_gang(tight_board);
    for (const Item& single : tight_gang) {
        const bool pg_one = tight_pg.admits(single);
        const bool world_one = tight_world.pours_admit(single);
        require(pg_one && world_one, "each via of the 2x2 gang passes individually in the tight corridor");
        require(tight_cpg.admits_group({single}) == pg_one && tight_world.pours_admit_group({single}) == world_one,
                "single-item group admission matches single-item admission");
    }
    require(!tight_cpg.admits_group(tight_gang) && !tight_world.pours_admit_group(tight_gang),
            "2x2 via gang is rejected jointly when 4 vias narrow the pour below required width");
}

void exact_gang_search_and_vip_inset() {
    using namespace fixture;
    const Nm reg_via_pad = 65 * unit / 100, reg_via_drill = 3 * unit / 10;
    const Nm hole_space_2x2 = 45 * unit / 100;
    const Nm inner_cu = 17500, outer_cu = 70000, least = unit / 4;
    const double gang_amps = 2.8;
    const Nm rail_need = width_for(gang_amps, inner_cu, true);
    const Nm mid_y = 15 * unit;
    const int rail = 0, sig = 1, other = 2;

    Board board = board_of(3, true);
    board.rules.layers[0].copper = outer_cu;
    board.rules.layers[2].copper = outer_cu;
    board.rules.vias.front() = {"through", reg_via_pad, reg_via_drill, 0, 2};
    board.rules.hole_spacing = hole_space_2x2;
    Layer& plane = board.rules.layers[plane_layer];
    plane = Layer{"plane", LayerKind::plane, rail};
    plane.copper = inner_cu;
    plane.regions = {
        Region{rail, {{2 * unit, mid_y - (rail_need + 3 * unit) / 2}, {38 * unit, mid_y - (rail_need + 3 * unit) / 2},
                      {38 * unit, mid_y + (rail_need + 3 * unit) / 2}, {2 * unit, mid_y + (rail_need + 3 * unit) / 2}},
               1, clearance, least}
    };
    board.nets = {{"rail", 0}, {"sig", 0}, {"other", 0}};
    board.fixed = {
        pad(rail, {5 * unit, mid_y}, "P.1"),
        pad(rail, {35 * unit, mid_y}, "P.2"),
        pad(sig, {15 * unit, mid_y}, "S.1", 0, 0),
        pad(sig, {25 * unit, mid_y}, "S.2", 2, 2),
    };
    board.pin_current = {{"P.1", gang_amps}, {"P.2", -gang_amps}};
    const Nm obs_half = 15 * unit / 100;
    const auto add_smd_obs = [&](Point at, std::size_t layer, const std::string& name) {
        board.fixed.push_back({ItemKind::pad, other, layer, layer,
                               rectangle({at.x - obs_half, at.y - obs_half, at.x + obs_half, at.y + obs_half}), 0, name});
    };
    add_smd_obs({20 * unit + 90 * unit / 100, mid_y}, 0, "OBS.R");
    add_smd_obs({20 * unit - 90 * unit / 100, mid_y}, 0, "OBS.L");
    for (Nm y = 2 * unit; y <= 28 * unit; y += unit / 2) {
        if (std::abs(y - mid_y) > 2 * unit / 5) {
            add_smd_obs({22 * unit, y}, 0, "F0." + std::to_string(y));
            add_smd_obs({18 * unit, y}, 2, "F2." + std::to_string(y));
        }
    }
    add_smd_obs({22 * unit, mid_y}, 0, "B0");
    add_smd_obs({18 * unit, mid_y}, 2, "B2");
    board.validate();

    const World world(board);
    SearchSetup setup;
    setup.amps = gang_amps;
    setup.pitch = unit / 4;
    const SearchResult hit = find_path(world, setup, sig, {2}, {3});
    require(hit.path.has_value(), "exact 2x2 gang succeeds when foreign obstacles lie inside the circumscribing disc but clear all 4 vias");
    std::size_t via_count = 0;
    for (const Item& item : hit.path->items)
        if (item.kind == ItemKind::via) ++via_count;
    require(via_count == 4, "2x2 gang path emits 4 vias");

    SearchSetup spurned_setup = setup;
    spurned_setup.spurned.push_back({20 * unit, mid_y});
    const SearchResult spurned = find_path(world, spurned_setup, sig, {2}, {3});
    if (spurned.path) {
        for (const Item& item : spurned.path->items) {
            if (item.kind != ItemKind::via) continue;
            const double dist = length_of(item.shape.core[0], {20 * unit, mid_y});
            require(dist > static_cast<double>(reg_via_pad), "spurned gang hub moves vias away from spurned spot");
        }
    }

    Board vip_board = board_of(3, false);
    vip_board.rules.pad_vias = true;
    const Nm vip_via_pad = 45 * unit / 100;
    vip_board.rules.vias.front() = {"through", vip_via_pad, 2 * unit / 10, 0, 2};
    const Nm tight_pad_half = 266000;
    vip_board.fixed = {
        {ItemKind::pad, sig, 0, 0, rectangle({10 * unit - tight_pad_half, mid_y - tight_pad_half, 10 * unit + tight_pad_half, mid_y + tight_pad_half}), 0, "U1.1"},
        pad(sig, {10 * unit, mid_y}, "U2.1", 2, 2),
    };
    vip_board.validate();
    const World vip_world(vip_board);
    SearchSetup vip_setup;
    vip_setup.strict_dam = false;
    vip_setup.pitch = unit / 4;
    const SearchResult vip_res = find_path(vip_world, vip_setup, sig, {0}, {1});
    require(vip_res.path.has_value(), "strict_dam=false still finds a clean path by stepping off tight VIP pad");
    for (const Item& item : vip_res.path->items) {
        if (item.kind == ItemKind::via) {
            require(item.shape.core[0] != Point{10 * unit, mid_y},
                    "strict_dam=false must not propose via-in-pad violating vip_edge_inset");
        }
    }
}

void tap_pad_exterior_clipping() {
    using namespace fixture;
    Board board = board_of(2, false);
    const Nm bulk_track = 6 * unit / 10;
    board.rules.classes.push_back({"power", bulk_track, clearance, 0});
    board.nets[0].net_class = 1;
    const Point tap_center{15 * unit, 15 * unit};
    const Nm tap_half = unit / 2;
    board.fixed = {
        pad(0, {5 * unit, 15 * unit}, "U1.5"),
        {ItemKind::pad, 0, 0, 0, rectangle({tap_center.x - tap_half, tap_center.y - tap_half, tap_center.x + tap_half, tap_center.y + tap_half}), 0, "RS1.1"},
    };
    board.taps["U1.5"] = "RS1.1";
    board.validate();

    World world(board);
    const Nm bulk_half = bulk_track / 2;
    const Nm sense_half = track_width / 2;
    const Item bulk_right{ItemKind::track, 0, 0, 0, capsule(tap_center, {25 * unit, 15 * unit}, bulk_half), 0, {}, 0, false};
    world.add(bulk_right);

    const Item sense_left{ItemKind::track, 0, 0, 0, capsule(tap_center, {5 * unit, 15 * unit}, sense_half), 0, "U1.5", 0, true};
    require(!world.first_conflict_ignoring(sense_left),
            "same-net bulk and sense tracks meeting at shared tap pad center and exiting opposite edges are allowed");

    const Item sense_same_edge{ItemKind::track, 0, 0, 0, capsule(tap_center, {25 * unit, 15 * unit + unit / 10}, sense_half), 0, "U1.5", 0, true};
    require(world.first_conflict_ignoring(sense_same_edge),
            "same-net bulk and sense tracks exiting the same edge of the tap pad are still rejected");

    World via_world(board);
    const Item bulk_via{ItemKind::via, 0, 0, 1, disc(tap_center, via_pad / 2), via_drill, {}, 0, false};
    via_world.add(bulk_via);
    const Item sense_via{ItemKind::via, 0, 0, 1, disc({tap_center.x + unit / 10, tap_center.y}, via_pad / 2), via_drill, "U1.5", 0, true};
    require(via_world.first_conflict_ignoring(sense_via),
            "two same-net vias inside tap pad violating hole_spacing are still rejected");
}

void one_sided_tap_pad_moat() {
    using namespace fixture;
    Board board = board_of(2, false);
    const Nm bulk_track = 6 * unit / 10;
    const Nm sense_track = unit / 10;
    board.rules.classes = {{"signal", sense_track, clearance, 0}, {"power", bulk_track, clearance, 0}};
    board.nets[0].net_class = 1;
    const Point tap_center{15 * unit, 15 * unit};
    const Nm tap_half_x = unit / 2, tap_half_y = 3 * unit / 10;
    board.fixed = {
        pad(0, {5 * unit, 15 * unit}, "U1.5"),
        {ItemKind::pad, 0, 0, 0, rectangle({tap_center.x - tap_half_x, tap_center.y - tap_half_y, tap_center.x + tap_half_x, tap_center.y + tap_half_y}), 0, "Q21.3"},
    };
    board.taps["U1.5"] = "Q21.3";
    board.validate();

    World world(board);
    const Nm bulk_half = bulk_track / 2;
    const Nm sense_half = sense_track / 2;
    const Item bulk_mid{ItemKind::track, 0, 0, 0, capsule({10 * unit, 15 * unit}, tap_center, bulk_half), 0, {}, 0, false};
    world.add(bulk_mid);

    const Nm moat_d = 4 * unit / 10;
    const Item sense_moat{ItemKind::track, 0, 0, 0, capsule({15 * unit, 15 * unit + moat_d}, {15 * unit, 17 * unit}, sense_half), 0, "U1.5", 0, true};
    require(!world.first_conflict_ignoring(sense_moat),
            "sense track approaching narrow tap pad inside unclipped bulk clearance moat does not clash with centered bulk track");

    const Nm touch_d = 34 * unit / 100;
    const Item sense_outside_touch{ItemKind::track, 0, 0, 0, capsule({13 * unit, 15 * unit + touch_d}, {13 * unit, 17 * unit}, sense_half), 0, "U1.5", 0, true};
    require(world.first_conflict_ignoring(sense_outside_touch),
            "sense track physically touching bulk track outside tap pad is still rejected");

    World overhang_world(board);
    const Nm overhang_half = 312000;
    const Item bulk_overhang{ItemKind::track, 0, 0, 0, capsule({10 * unit, 15 * unit}, tap_center, overhang_half), 0, {}, 0, false};
    overhang_world.add(bulk_overhang);
    const Nm overhang_d = 36 * unit / 100;
    const Item sense_overhang_touch{ItemKind::track, 0, 0, 0, capsule({15 * unit, 15 * unit + overhang_d}, {15 * unit, 17 * unit}, sense_half), 0, "U1.5", 0, true};
    require(overhang_world.first_conflict_ignoring(sense_overhang_touch),
            "sense track touching overhanging bulk copper outside narrow tap pad is still rejected");
}

void widen_necked_path_preserves_narrow_tap_pad() {
    using namespace fixture;
    Board board = board_of(2, false);
    const Nm wide_power = 624000;
    const Nm tap_width = 600000;
    const Nm tap_half_x = unit / 2, tap_half_y = tap_width / 2;
    board.rules.classes = {{"signal", 15 * unit / 100, clearance, 0}, {"power", wide_power, clearance, 0}};
    board.nets[0].net_class = 1;
    board.nets[0].bulk = true;
    const Point src_center{5 * unit, 15 * unit};
    const Point tap_center{15 * unit, 15 * unit};
    const Shape tap_shape = rectangle({tap_center.x - tap_half_x, tap_center.y - tap_half_y, tap_center.x + tap_half_x, tap_center.y + tap_half_y});
    board.fixed = {
        {ItemKind::pad, 0, 0, 0, rectangle({src_center.x - unit, src_center.y - unit, src_center.x + unit, src_center.y + unit}), 0, "P.1"},
        {ItemKind::pad, 0, 0, 0, tap_shape, 0, "Q21.3"},
        {ItemKind::pad, 0, 0, 0, rectangle({tap_center.x - unit / 4, tap_center.y - 3 * unit, tap_center.x + unit / 4, tap_center.y - 2 * unit}), 0, "U1.5"},
    };
    board.taps["U1.5"] = "Q21.3";
    board.validate();

    const World world(board);
    SearchSetup setup;
    setup.pitch = unit / 10;
    setup.min_track = wide_power;
    setup.narrowest = true;
    const SearchResult hit = find_path(world, setup, 0, {0}, {1});
    require(hit.path.has_value(), "power path into narrow tap-target pad succeeds");
    bool saw_full_outside = false;
    for (const Item& item : hit.path->items) {
        if (item.kind != ItemKind::track) continue;
        if (touching(item.shape, tap_shape)) {
            require(2 * item.shape.radius <= tap_width,
                    "widen_necked_path must not widen segment touching narrow tap-target pad beyond pad width");
        } else if (2 * item.shape.radius >= wide_power) {
            saw_full_outside = true;
        }
    }
    require(saw_full_outside, "widen_necked_path still widens segments outside the narrow tap-target pad");
}

void rectangular_gang_rotated_orientation() {
    using namespace fixture;
    const Nm reg_via_pad = 65 * unit / 100, reg_via_drill = 3 * unit / 10;
    const Nm hole_space_3x2 = 45 * unit / 100;
    const Nm outer_cu = 70000;
    const double six_via_amps = 4.5;
    const Nm mid_x = 20 * unit;
    const Nm wall_half_gap = 105 * unit / 100;
    const int sig = 0;

    Board board = board_of(3, false);
    board.rules.layers[0].copper = outer_cu;
    board.rules.layers[1].copper = outer_cu;
    board.rules.layers[2].copper = outer_cu;
    board.rules.vias.front() = {"through", reg_via_pad, reg_via_drill, 0, 2};
    board.rules.hole_spacing = hole_space_3x2;
    board.nets = {{"rail", 0}, {"wall", 0}};
    board.fixed = {
        pad(sig, {mid_x, 10 * unit}, "S.1", 0, 0),
        pad(sig, {mid_x, 20 * unit}, "S.2", 2, 2),
        {ItemKind::keepout, no_net, 0, 2, rectangle({outline.x0, outline.y0, mid_x - wall_half_gap, outline.y1}), 0, "left_wall"},
        {ItemKind::keepout, no_net, 0, 2, rectangle({mid_x + wall_half_gap, outline.y0, outline.x1, outline.y1}), 0, "right_wall"},
    };
    board.validate();

    const World world(board);
    SearchSetup setup;
    setup.amps = six_via_amps;
    setup.pitch = unit / 4;
    const SearchResult hit = find_path(world, setup, sig, {0}, {1});
    require(hit.path.has_value(), "6-via rectangular gang fits narrow vertical corridor using rotated 2x3 orientation");
    std::vector<Point> vias;
    for (const Item& item : hit.path->items)
        if (item.kind == ItemKind::via) vias.push_back(item.shape.core[0]);
    require(vias.size() == 6, "rotated rectangular gang emits 6 vias");
    Nm min_x = vias.front().x, max_x = vias.front().x;
    Nm min_y = vias.front().y, max_y = vias.front().y;
    for (const Point& pt : vias) {
        min_x = std::min(min_x, pt.x);
        max_x = std::max(max_x, pt.x);
        min_y = std::min(min_y, pt.y);
        max_y = std::max(max_y, pt.y);
    }
    require(max_x - min_x < max_y - min_y, "emitted 6-via gang uses 2x3 vertical orientation rather than 3x2");
}

void star_branch_fallback_and_capable_goals() {
    using namespace fixture;
    const Nm outer_cu = 35000;
    const Nm bulk_w = 4 * unit / 10;
    const Nm star_via_pad = 45 * unit / 100;
    const Nm star_via_drill = 3 * unit / 10;
    const Nm feed_half = 22 * unit / 10;
    const Nm cap_half = 4 * unit / 10;
    const Nm branch_half = 16 * unit / 10;
    const Nm small_draw_half = unit;
    const Point feed_pt{6 * unit, 14 * unit};
    const Point cap_elbow{6 * unit, 5 * unit};
    const Point cap_pt{33 * unit, 5 * unit};
    const Point big_draw_pt{33 * unit, 14 * unit};
    const Point small_draw_pt{6 * unit, 23 * unit};
    const Nm wall_x0 = 12 * unit, wall_x1 = 14 * unit;
    const Nm gap_y0 = 122 * unit / 10, gap_y1 = 158 * unit / 10;
    const Nm slot_y0 = 42 * unit / 10, slot_y1 = 58 * unit / 10;
    const double feed_amps = 6.8;
    const double big_amps = 5.0;
    const double small_amps = 1.8;

    Board board = board_of(2, false);
    for (Layer& layer : board.rules.layers) layer.copper = outer_cu;
    board.rules.classes = {{"signal", track_width, clearance, 0}, {"bulk", bulk_w, clearance, 0}};
    board.rules.vias = {{"through", star_via_pad, star_via_drill, 0, 1}};
    board.nets = {{"VESC", 1, false, {}, bulk_w, true}, {"wall", 0}};
    board.fixed = {
        {ItemKind::pad, 0, 0, 0, rectangle({feed_pt.x - feed_half, feed_pt.y - feed_half, feed_pt.x + feed_half, feed_pt.y + feed_half}), 0, "F6001.2"},
        {ItemKind::pad, 0, 0, 0, rectangle({cap_pt.x - cap_half, cap_pt.y - cap_half, cap_pt.x + cap_half, cap_pt.y + cap_half}), 0, "C6001.1"},
        {ItemKind::pad, 0, 0, 0, rectangle({big_draw_pt.x - branch_half, big_draw_pt.y - branch_half, big_draw_pt.x + branch_half, big_draw_pt.y + branch_half}), 0, "Q6001.3"},
        {ItemKind::pad, 0, 0, 0, rectangle({small_draw_pt.x - small_draw_half, small_draw_pt.y - small_draw_half, small_draw_pt.x + small_draw_half, small_draw_pt.y + small_draw_half}), 0, "Q6002.3"},
        {ItemKind::keepout, no_net, 0, 0, rectangle({wall_x0, outline.y0, wall_x1, gap_y0}), 0, "upper_gate"},
        {ItemKind::keepout, no_net, 0, 0, rectangle({wall_x0, gap_y1, wall_x1, outline.y1}), 0, "lower_gate"},
        {ItemKind::keepout, no_net, 1, 1, rectangle({wall_x0, outline.y0, wall_x1, slot_y0}), 0, "l1_upper_gate"},
        {ItemKind::keepout, no_net, 1, 1, rectangle({wall_x0, slot_y1, wall_x1, outline.y1}), 0, "l1_lower_gate"},
    };
    board.pin_current = {{"F6001.2", feed_amps}, {"Q6001.3", -big_amps}, {"Q6002.3", -small_amps}, {"C6001.1", 0.0}};
    board.validate();

    World world(board);
    const Item feed_via = via(board, 0, feed_pt);
    const Item cap_seg1{ItemKind::track, 0, 1, 1, capsule(feed_pt, cap_elbow, bulk_w / 2), 0, {}, 0};
    const Item cap_seg2{ItemKind::track, 0, 1, 1, capsule(cap_elbow, cap_pt, bulk_w / 2), 0, {}, 0};
    const Item cap_via = via(board, 0, cap_pt);
    world.add(feed_via);
    world.add(cap_seg1);
    world.add(cap_seg2);
    world.add(cap_via);

    RunSetup setup;
    setup.search.pitch = unit / 10;
    setup.resume = true;
    setup.tidy = false;
    const RunReport run = route_all(world, setup);
    require(run.joined == run.links,
            "star power net with narrow 0 A cap branch routes all draws cleanly via pick_carried fallback and capable goals: " +
                std::to_string(run.joined) + "/" + std::to_string(run.links) +
                (run.nets.empty() ? std::string{} : " (" + run.nets.front().failure + ")"));
    const CheckReport report = verify(board, world.routed());
    require(report.ok(), "star power net passes verify cleanly: " + report.summary());
    const Nm need_big = width_for(big_amps, outer_cu, false);
    const Shape cap_pad_shape = board.fixed[1].shape;
    bool saw_wide_trunk = false;
    bool touched_cap = false;
    for (const Item& item : world.routed()) {
        if (item.kind == ItemKind::track && item.net == 0) {
            if (2 * item.shape.radius >= need_big) saw_wide_trunk = true;
            if (item.first == 0 && touching(item.shape, cap_pad_shape)) touched_cap = true;
        }
    }
    require(saw_wide_trunk, "5.0 A branch lays full 5.0 A width copper to feed");
    require(!touched_cap, "5.0 A branch routes to 6.8 A feed without poisoning by 0 A cap pad");
}

void pour_guard_forget_invalidates_far_reroute_and_tight_pours() {
    using namespace fixture;
    const Nm inner_cu = 17500, least = unit / 4;
    const Nm reg_via_pad = 65 * unit / 100, reg_via_drill = 3 * unit / 10;
    const double rail_amps = 1.6;
    const Nm need = width_for(rail_amps, inner_cu, true);
    const int rail = 0, sig = 1;

    const Nm neck_y0 = 10 * unit;
    const Nm neck_y1 = neck_y0 + need + 6 * unit / 10;
    const Nm chamber_y0 = 10 * unit;
    const Nm chamber_y1 = chamber_y0 + need + 16 * unit / 10;

    Board board = board_of(3, true);
    board.rules.vias.front() = {"through", reg_via_pad, reg_via_drill, 0, 2};
    Layer& plane = board.rules.layers[plane_layer];
    plane = Layer{"plane", LayerKind::plane, rail};
    plane.copper = inner_cu;
    plane.regions = {
        Region{rail,
               {{2 * unit, neck_y0}, {14 * unit, neck_y0}, {14 * unit, chamber_y0}, {26 * unit, chamber_y0},
                {26 * unit, neck_y0}, {38 * unit, neck_y0}, {38 * unit, neck_y1}, {26 * unit, neck_y1},
                {26 * unit, chamber_y1}, {14 * unit, chamber_y1}, {14 * unit, neck_y1}, {2 * unit, neck_y1}},
               1, clearance, least}
    };
    board.fixed = {pad(rail, {5 * unit, (neck_y0 + neck_y1) / 2}, "F.1"), pad(rail, {35 * unit, (neck_y0 + neck_y1) / 2}, "D.1")};
    board.pin_current = {{"F.1", rail_amps}, {"D.1", -rail_amps}};
    board.validate();

    World world(board);
    PourGuard pg(world, {plane_layer}, true);

    const Item via_a = via(board, sig, {20 * unit, chamber_y0 + 10 * unit / 10});
    const Item via_b = via(board, sig, {20 * unit, chamber_y1 - 6 * unit / 10});
    require(pg.admits(via_a), "via_a is initially admitted via progressive reroute around the upper chamber");
    require(pg.admits(via_a), "repeated via_a probe hits cached true verdict");
    const std::size_t mark = world.mark();
    world.add(via_b);
    require(!pg.admits(via_a),
            "drilling via_b ~3 hole-widths away invalidates cached via_a verdict once far bypass is blocked");
    require(pg.admits(via_a) == PourGuard(world, {plane_layer}, true).admits(via_a),
            "cached via_a verdict after via_b matches fresh PourGuard");
    world.rollback(mark);
    require(pg.admits(via_a), "rolling back via_b restores admission of via_a");

    Board tight_board = board_of(3, true);
    tight_board.rules.vias.front() = {"through", reg_via_pad, reg_via_drill, 0, 2};
    Layer& tight_plane = tight_board.rules.layers[plane_layer];
    tight_plane = Layer{"plane", LayerKind::plane, rail};
    tight_plane.copper = inner_cu;
    const Nm tight_y0 = 12 * unit;
    const Nm tight_y1 = tight_y0 + need + 40 * unit / 100;
    tight_plane.regions = {
        Region{rail, {{2 * unit, tight_y0}, {38 * unit, tight_y0}, {38 * unit, tight_y1}, {2 * unit, tight_y1}}, 1, clearance, least}
    };
    tight_board.fixed = {pad(rail, {5 * unit, (tight_y0 + tight_y1) / 2}, "F.1"), pad(rail, {35 * unit, (tight_y0 + tight_y1) / 2}, "D.1")};
    tight_board.pin_current = {{"F.1", rail_amps}, {"D.1", -rail_amps}};
    tight_board.validate();

    World tight_world(tight_board);
    PourGuard tight_pg(tight_world, {plane_layer}, true);
    tight_pg.verify_caches(true);
    const Item tight_edge_via = via(tight_board, sig, {20 * unit, tight_y0 - 40 * unit / 100});
    const Item tight_far_via = via(tight_board, sig, {20 * unit, tight_y1 + 20 * unit / 100});
    require(tight_pg.admits(tight_edge_via), "tight pour admits edge grazing via before opposite edge is drilled");
    const std::size_t tight_mark = tight_world.mark();
    tight_world.add(tight_far_via);
    require(!tight_pg.admits(tight_edge_via),
            "tight pour with 0 spare flow invalidates cached edge verdict after opposite-side via changes pour");
    tight_world.rollback(tight_mark);
    require(tight_pg.admits(tight_edge_via), "tight pour restores edge grazing via after rollback");
}

void pour_guard_admits_group_caches_fast_paths_soundly() {
    using namespace fixture;
    const Nm inner_cu = 17500, least = unit / 4;
    const Nm reg_via_pad = 65 * unit / 100, reg_via_drill = 3 * unit / 10;
    const double rail_amps = 2.0;
    const Nm need = width_for(rail_amps, inner_cu, true);
    const Nm mid_y = 15 * unit;
    const Nm half_pitch = 45 * unit / 100;
    const int rail = 0, sig = 1;

    const auto make_gang = [&](const Board& board) {
        return std::vector<Item>{
            via(board, sig, {20 * unit - half_pitch, mid_y - half_pitch}),
            via(board, sig, {20 * unit + half_pitch, mid_y - half_pitch}),
            via(board, sig, {20 * unit - half_pitch, mid_y + half_pitch}),
            via(board, sig, {20 * unit + half_pitch, mid_y + half_pitch}),
        };
    };

    const auto make_single_plane_board = [&](Nm corridor) {
        Board board = board_of(3, true);
        board.rules.vias.front() = {"through", reg_via_pad, reg_via_drill, 0, 2};
        Layer& plane = board.rules.layers[plane_layer];
        plane = Layer{"plane", LayerKind::plane, rail};
        plane.copper = inner_cu;
        plane.regions = {
            Region{rail, {{2 * unit, mid_y - corridor / 2}, {38 * unit, mid_y - corridor / 2}, {38 * unit, mid_y + corridor / 2}, {2 * unit, mid_y + corridor / 2}},
                   1, clearance, least}
        };
        board.fixed = {pad(rail, {5 * unit, mid_y}, "F.1"), pad(rail, {35 * unit, mid_y}, "D.1")};
        board.pin_current = {{"F.1", rail_amps}, {"D.1", -rail_amps}};
        board.validate();
        return board;
    };

    const Board wide_board = make_single_plane_board(need + 38 * unit / 10);
    World wide_world(wide_board);
    PourGuard wide_pg(wide_world, {plane_layer}, true);
    wide_pg.verify_caches(true);
    const std::vector<Item> wide_gang = make_gang(wide_board);
    require(wide_pg.admits_group(wide_gang), "wide pour admits 2x2 gang on first probe");
    require(wide_pg.admits_group(wide_gang), "wide pour admits 2x2 gang on cached block-safe hit");
    const std::size_t wide_mark = wide_world.mark();
    wide_world.add(via(wide_board, sig, {20 * unit, mid_y + 18 * unit / 10}));
    wide_world.add(via(wide_board, sig, {20 * unit, mid_y - 18 * unit / 10}));
    require(!wide_pg.admits_group(wide_gang), "wide pour rejects 2x2 gang after blocking vias invalidate block-safe cache");
    wide_world.rollback(wide_mark);
    require(wide_pg.admits_group(wide_gang), "wide pour restores 2x2 gang admission after rollback");

    const Board cut_board = make_single_plane_board(need + 24 * unit / 10);
    World cut_world(cut_board);
    PourGuard cut_pg(cut_world, {plane_layer}, true);
    cut_pg.verify_caches(true);
    const std::vector<Item> cut_gang = make_gang(cut_board);
    const bool first_cut = cut_pg.admits_group(cut_gang);
    require(cut_pg.admits_group(cut_gang) == first_cut, "repeated admits_group probe hits tile.cuts cache identically");
    const std::size_t cut_mark = cut_world.mark();
    cut_world.add(via(cut_board, sig, {20 * unit, mid_y + 14 * unit / 10}));
    require(!cut_pg.admits_group(cut_gang), "adding nearby blocking via invalidates tile.cuts cache");
    cut_world.rollback(cut_mark);
    require(cut_pg.admits_group(cut_gang) == first_cut, "rolling back blocking via restores original tile.cuts verdict");

    const auto make_parallel_board = [&](Nm corridor) {
        Board board = board_of(4, false);
        board.rules.vias.front() = {"through", reg_via_pad, reg_via_drill, 0, 3};
        for (std::size_t l : {std::size_t{1}, std::size_t{2}}) {
            board.rules.layers[l] = Layer{"plane" + std::to_string(l), LayerKind::plane, rail};
            board.rules.layers[l].copper = inner_cu;
            board.rules.layers[l].regions = {
                Region{rail, {{2 * unit, mid_y - corridor / 2}, {38 * unit, mid_y - corridor / 2}, {38 * unit, mid_y + corridor / 2}, {2 * unit, mid_y + corridor / 2}},
                       1, clearance, least}
            };
        }
        board.fixed = {
            pad(rail, {5 * unit, mid_y}, "F.1"),
            pad(rail, {35 * unit, mid_y}, "D.1"),
        };
        board.pin_current = {{"F.1", rail_amps}, {"D.1", -rail_amps}};
        board.validate();
        return board;
    };

    const Board par_wide = make_parallel_board(need + 30 * unit / 10);
    World par_wide_world(par_wide);
    PourGuard par_wide_pg(par_wide_world, {1, 2}, true);
    par_wide_pg.verify_caches(true);
    const std::vector<Item> par_wide_gang = make_gang(par_wide);
    require(par_wide_pg.admits_group(par_wide_gang), "parallel wide pour admits 2x2 gang on first probe");
    require(par_wide_pg.admits_group(par_wide_gang), "parallel wide pour admits 2x2 gang on parallel_block_safe_ hit");

    const Board par_tight = make_parallel_board(need / 2 + 12 * unit / 10);
    World par_tight_world(par_tight);
    PourGuard par_tight_pg(par_tight_world, {1, 2}, true);
    par_tight_pg.verify_caches(true);
    const std::vector<Item> par_tight_gang = make_gang(par_tight);
    const bool par_first = par_tight_pg.admits_group(par_tight_gang);
    require(par_tight_pg.admits_group(par_tight_gang) == par_first, "repeated parallel admits_group probe hits parallel_group_verdicts_ identically");
    const std::size_t par_mark = par_tight_world.mark();
    par_tight_world.add(via(par_tight, sig, {20 * unit, mid_y + 10 * unit / 10}));
    par_tight_world.add(via(par_tight, sig, {20 * unit, mid_y - 10 * unit / 10}));
    require(!par_tight_pg.admits_group(par_tight_gang), "parallel pours reject 2x2 gang after blocking vias invalidate parallel caches");
    par_tight_world.rollback(par_mark);
    require(par_tight_pg.admits_group(par_tight_gang) == par_first, "rolling back blocking vias restores parallel gang verdict");
}

void pour_guard_digest_cuts_and_monotonicity_contracts() {
    using namespace fixture;
    const Nm inner_cu = 17500, least = unit / 4;
    const Nm big_via_pad = 85 * unit / 100, big_via_drill = 40 * unit / 100;
    const double rail_amps = 2.0;
    const Nm need = width_for(rail_amps, inner_cu, true);
    const Nm mid_y = 15 * unit;
    const int rail = 0, sig = 1;
    const Nm corridor = need + 24 * unit / 10;

    Board board = board_of(3, true);
    board.rules.vias.front() = {"through", big_via_pad, big_via_drill, 0, 2};
    Layer& plane = board.rules.layers[plane_layer];
    plane = Layer{"plane", LayerKind::plane, rail};
    plane.copper = inner_cu;
    plane.regions = {
        Region{rail, {{2 * unit, mid_y - corridor / 2}, {38 * unit, mid_y - corridor / 2}, {38 * unit, mid_y + corridor / 2}, {2 * unit, mid_y + corridor / 2}},
               1, clearance, least}
    };
    board.fixed = {pad(rail, {5 * unit, mid_y}, "F.1"), pad(rail, {35 * unit, mid_y}, "D.1")};
    board.pin_current = {{"F.1", rail_amps}, {"D.1", -rail_amps}};
    board.validate();

    const Item first_via = via(board, sig, {20 * unit - 8 * unit / 10, mid_y + 9 * unit / 10});
    const Item second_via = via(board, sig, {20 * unit + 8 * unit / 10, mid_y + 9 * unit / 10});
    const std::vector<Item> big_pair{first_via, second_via};

    const Islands islands(board, plane_layer, {});
    const std::vector<std::size_t> c1 = pierced(islands.picture(0), first_via, islands.reach());
    const std::vector<std::size_t> c2 = pierced(islands.picture(0), second_via, islands.reach());
    std::vector<std::size_t> combined = c1;
    combined.insert(combined.end(), c2.begin(), c2.end());
    std::sort(combined.begin(), combined.end());
    combined.erase(std::unique(combined.begin(), combined.end()), combined.end());
    require(combined.size() > 128, "2-via pair pierces >128 cells so it exercises digest_cuts beyond old 128-cell cap");

    World world(board);
    PourGuard pg(world, {plane_layer}, true);
    pg.verify_caches(true);

    const bool first_verdict = pg.admits_group(big_pair);
    require(first_verdict, "2-via pair on open side of corridor is admitted");
    require(pg.admits_group(big_pair) == first_verdict, "repeated >128-cell admits_group probe hits digest_cuts identically");

    const std::size_t mark = world.mark();
    world.add(via(board, sig, {20 * unit, mid_y - 7 * unit / 10}));
    require(!pg.admits_group(big_pair), "adding blocking via invalidates >128-cell digest_cuts entry");
    world.rollback(mark);
    require(pg.admits_group(big_pair) == first_verdict, "rolling back blocking via restores >128-cell digest_cuts verdict");

    World mono_world(board);
    mono_world.add(via(board, sig, {20 * unit, mid_y + 9 * unit / 10}));
    const Item bad_via = via(board, sig, {20 * unit, mid_y - 6 * unit / 10});
    const Item safe_via = via(board, sig, {26 * unit, mid_y + corridor / 2 - big_via_pad / 2});

    PourGuard mono_pg(mono_world, {plane_layer}, true);
    mono_pg.verify_caches(true);
    require(!mono_pg.admits(bad_via), "single choking via alone is rejected by PourGuard");
    require(mono_pg.admits(safe_via), "distant edge via alone is admitted by PourGuard");
    const std::vector<Item> mixed_pair{bad_via, safe_via};
    require(!mono_pg.admits_group(mixed_pair), "monotonicity fast-reject rejects group containing rejected foreign via");
    require(!mono_pg.admits_group(mixed_pair), "repeat group probe hits cached digest_cuts false and matches keeps() under verify_caches");

    PourGuard cold_pg(mono_world, {plane_layer}, true);
    cold_pg.verify_caches(true);
    require(!cold_pg.admits_group(mixed_pair), "cold PourGuard rejects group via admits_pour_single monotonicity check");
    require(!cold_pg.admits_group(mixed_pair), "repeat cold PourGuard probe hits digest_cuts and matches keeps() under verify_caches");

    const Item own_net_via = via(board, rail, {20 * unit, mid_y});
    require(cold_pg.admits_group({own_net_via, safe_via}), "same-net via in group does not trigger foreign-hole rejection");
}

void board_gap_holds_void_cache_contracts() {
    using namespace fixture;
    constexpr Nm void_min = 10 * unit;
    constexpr Nm void_max = 16 * unit;
    constexpr Nm inside_x = 12 * unit;
    constexpr Nm inside_y = 12 * unit;
    constexpr Nm outside_x = 6 * unit;
    constexpr Nm outside_boundary_x = 16 * unit + 1;
    constexpr Nm probe_x = 14 * unit;
    constexpr Nm probe_y = 14 * unit;
    constexpr Nm copy_probe_x = 11 * unit;
    constexpr Nm copy_probe_y = 11 * unit;
    constexpr Nm added_x = 13 * unit;
    constexpr Nm added_y = 13 * unit;
    constexpr Nm outside_probe = 5 * unit;
    constexpr Nm outside_copy_probe = 8 * unit;
    constexpr int match_net = 0;
    constexpr int foreign_net = 1;
    constexpr int boundary_net = 2;

    Board board = board_of(3, true);
    board.rules.layers[plane_layer].voids = {{void_min, void_min, void_max, void_max}};
    board.fixed = {
        pad(match_net, {inside_x, inside_y}, "P.0"),
        pad(foreign_net, {outside_x, inside_y}, "P.1"),
        pad(boundary_net, {outside_boundary_x, inside_y}, "P.2"),
        {ItemKind::track, foreign_net, 0, 0, capsule({inside_x, inside_y}, {probe_x, probe_y}, pad_half), 0, "T.1"},
    };

    require(board.gap_holds(0, {probe_x, probe_y}, match_net), "pad inside void holds gap for matching net before validate");
    require(!board.gap_holds(0, {probe_x, probe_y}, foreign_net), "non-pad track and outside pad do not hold gap for foreign net");
    require(!board.gap_holds(0, {probe_x, probe_y}, boundary_net), "pad centred just outside void box does not hold gap");
    require(!board.gap_holds(0, {outside_probe, outside_probe}, match_net), "query outside void box returns false");

    board.validate();
    const Board copied = board;
    require(copied.gap_holds(0, {copy_probe_x, copy_probe_y}, match_net), "copied validated board preserves warm void cache hit");
    require(!copied.gap_holds(0, {copy_probe_x, copy_probe_y}, foreign_net), "copied validated board rejects foreign net inside void");
    require(!copied.gap_holds(0, {outside_copy_probe, outside_copy_probe}, match_net), "copied validated board rejects point outside void");

    board.fixed.push_back(pad(foreign_net, {added_x, added_y}, "P.3"));
    require(board.gap_holds(0, {probe_x, probe_y}, foreign_net), "appending fixed pad inside void invalidates cache and holds gap");
    board.validate();
    require(board.gap_holds(0, {probe_x, probe_y}, foreign_net), "re-validating board refreshes warm void cache");

    Board concurrent = board_of(3, true);
    concurrent.rules.layers[plane_layer].voids = {{void_min, void_min, void_max, void_max}};
    concurrent.fixed = {
        pad(match_net, {inside_x, inside_y}, "P.0"),
        pad(foreign_net, {outside_x, inside_y}, "P.1"),
    };
    const Board& shared_board = concurrent;
    constexpr std::size_t thread_count = 8;
    std::vector<std::future<bool>> futures;
    futures.reserve(thread_count);
    for (std::size_t t = 0; t < thread_count; ++t) {
        futures.push_back(std::async(std::launch::async, [&]() {
            shared_board.validate();
            return shared_board.gap_holds(0, {probe_x, probe_y}, match_net) &&
                   !shared_board.gap_holds(0, {probe_x, probe_y}, foreign_net) &&
                   !shared_board.gap_holds(0, {outside_probe, outside_probe}, match_net);
        }));
    }
    for (std::future<bool>& fut : futures)
        require(fut.get(), "concurrent validate and gap_holds on shared unvalidated board are thread-safe");
}

void flat_find_path_to_single_layer_and_exhausted_guard() {
    using namespace fixture;
    Board board = board_of(10, false);
    board.outline = {0, 0, 80 * unit, 80 * unit};
    for (std::size_t layer = 0; layer < 10; ++layer)
        board.rules.layers[layer] = (layer == 1 || layer == 3 || layer == 6 || layer == 8)
                                        ? Layer{"plane" + std::to_string(layer), LayerKind::plane, ground}
                                        : Layer{"sig" + std::to_string(layer), LayerKind::signal, no_net};
    board.rules.vias.front().last = 9;
    const Point src_pt{10 * unit, 40 * unit};
    const Point dst_pt{16 * unit + 50000, 40 * unit + 50000};
    board.fixed = {
        pad(0, src_pt, "S.1", 0, 9),
        pad(wall, {15520000, dst_pt.y}, "W.1", 0, 0),
        pad(wall, {16580000, dst_pt.y}, "W.2", 0, 0),
        pad(wall, {dst_pt.x, 40580000}, "W.3", 0, 0),
    };
    board.validate();
    const World world(board);
    SearchSetup setup;
    setup.margin = 80 * unit;
    const SearchResult landed = find_path_to(world, setup, 0, {0}, dst_pt, 0);
    require(landed.path.has_value(), "single-layer find_path_to with PTH source uses 1-layer flat arena inside flat_limit and lands on layer 0");
    require(landed.path->vias == 0, "find_path_to stays flat on target layer 0");

    Board boxed = board_of(10, false);
    boxed.outline = {0, 0, 80 * unit, 80 * unit};
    for (std::size_t layer = 0; layer < 10; ++layer)
        boxed.rules.layers[layer] = (layer == 1 || layer == 3 || layer == 6 || layer == 8)
                                        ? Layer{"plane" + std::to_string(layer), LayerKind::plane, ground}
                                        : Layer{"sig" + std::to_string(layer), LayerKind::signal, no_net};
    boxed.rules.vias.front().last = 9;
    boxed.fixed = {pad(0, src_pt, "S.1", 0, 0)};
    boxed.validate();
    const World boxed_world(boxed);
    SearchSetup tiny;
    tiny.budget = 8;
    const SearchResult spent = find_path_to(boxed_world, tiny, 0, {0}, {40 * unit, 40 * unit}, 0);
    require(!spent.path && spent.exhausted, "budget-exhausted find_path_to reports exhausted");
    require(spent.opened <= tiny.budget + 2, "budget-exhausted find_path_to skips redundant spot_pitch retry");
}

void wide_power_rail_keeps_coarse_pitch_under_narrowest() {
    using namespace fixture;
    Board board = board_of(2, false);
    board.outline = {0, 0, 100 * unit, 80 * unit};
    for (Layer& layer : board.rules.layers) layer.copper = 35000;
    const Point p0{10 * unit, 40 * unit}, p1{60 * unit, 40 * unit};
    board.fixed = {
        {ItemKind::pad, 0, 0, 1, rectangle({p0.x - unit, p0.y - unit, p0.x + unit, p0.y + unit}), 0, "P.1"},
        {ItemKind::pad, 0, 0, 1, rectangle({p1.x - unit, p1.y - unit, p1.x + unit, p1.y + unit}), 0, "P.2"},
        {ItemKind::keepout, no_net, 0, 1, rectangle({34 * unit, 20 * unit, 36 * unit, 60 * unit}), 0, "B.1"},
    };
    board.validate();
    const World world(board);

    SearchSetup sig_narrow;
    sig_narrow.narrowest = true;
    sig_narrow.surface = true;
    const SearchResult sig_res = find_path(world, sig_narrow, 0, {0}, {1});
    require(sig_res.path.has_value(), "signal narrowest search finds detour path");

    SearchSetup pwr_coarse;
    pwr_coarse.narrowest = false;
    pwr_coarse.surface = true;
    pwr_coarse.amps = 3.0;
    const SearchResult coarse_res = find_path(world, pwr_coarse, 0, {0}, {1});
    require(coarse_res.path.has_value(), "wide power rail under narrowest == false finds detour path");
    require(coarse_res.opened * 3 < sig_res.opened, "wide power rail under narrowest == false uses coarse pitch and opens far fewer nodes than 0.10 mm signal search");

    SearchSetup pwr_narrow = pwr_coarse;
    pwr_narrow.narrowest = true;
    const SearchResult pwr_res = find_path(world, pwr_narrow, 0, {0}, {1});
    require(pwr_res.path.has_value(), "wide power rail under narrowest == true finds detour path at setup.pitch");
    require(coarse_res.opened * 3 < pwr_res.opened, "wide power rail under narrowest == true uses fine setup.pitch directly instead of coarse pitch");
}

void sparse_spine_lazy_via_deferral_routes_across_wall() {
    using namespace fixture;
    Board board = board_of(6, false);
    board.outline = {0, 0, 150 * unit, 150 * unit};
    board.rules.classes = {{"diff", track_width, clearance, 0, track_width, clearance}};
    board.rules.vias.front().last = 5;
    const Point n1{20 * unit, 75 * unit}, n2{20 * unit, 75 * unit + 500000};
    const Point f1{36 * unit, 75 * unit}, f2{36 * unit, 75 * unit + 500000};
    board.fixed = {
        pad(0, n1, "N.1", 0, 0),
        pad(1, n2, "N.2", 0, 0),
        pad(0, f1, "F.1", 2, 2),
        pad(1, f2, "F.2", 2, 2),
        {ItemKind::keepout, no_net, 0, 0, rectangle({28 * unit, 40 * unit, 30 * unit, 110 * unit}), 0, "W.0"},
        {ItemKind::keepout, no_net, 2, 2, rectangle({22 * unit, 40 * unit, 24 * unit, 110 * unit}), 0, "W.2"},
    };
    board.validate();
    const World world(board);
    PairShape shape;
    shape.partner = 1;
    shape.half = track_width + clearance / 2;
    shape.track_half = track_width / 2;
    shape.offset = (track_width + clearance) / 2;
    shape.via_half = (via_pad + clearance + via_pad) / 2;
    shape.via_drill = via_drill + via_pad + clearance;
    shape.via_apart = via_pad + clearance + static_cast<Nm>(constants::pair_via_margin.value);
    shape.via_run = via_pad + clearance;
    PairTips tips{n1, n2, f1, f2};
    PairGate empty_gate;
    SearchSetup setup;
    setup.margin = 80 * unit;
    setup.budget = 200000;
    const SearchResult spine = find_spine(world, setup, 0, shape, {0}, {2}, tips, empty_gate, empty_gate, 2 * unit);
    require(spine.path.has_value(), "sparse spine search above spine_flat_limit finds coupled path with lazy via deferral");
    require(spine.path->vias >= 1, "sparse spine transitions layers across the wall");
}

void plane_box_uniform_matches_ground_under() {
    using namespace fixture;
    Board plain_board = board_of(2, false);
    plain_board.fixed = {pad(0, {5 * unit, 5 * unit}, "P.0")};
    plain_board.validate();
    const World plain_world(plain_board);
    const Box plain_box{4 * unit, 4 * unit, 6 * unit, 6 * unit};
    require(plain_world.plane_box_uniform(0, plain_box, 0), "layer without reference plane matches region 0");
    require(!plain_world.plane_box_uniform(0, plain_box, 1), "layer without reference plane rejects positive region id");

    Board board = board_of(3, true);
    Layer& plane = board.rules.layers[plane_layer];
    plane.regions = {
        {ground, {{2 * unit, 2 * unit}, {20 * unit, 2 * unit}, {20 * unit, 28 * unit}, {2 * unit, 28 * unit}}, 0},
        {0, {{20 * unit, 2 * unit}, {38 * unit, 2 * unit}, {38 * unit, 28 * unit}, {20 * unit, 28 * unit}}, 0},
    };
    plane.voids = {{8 * unit, 8 * unit, 12 * unit, 12 * unit}};
    board.fixed = {pad(0, {5 * unit, 5 * unit}, "A.1")};
    board.validate();
    const World world(board);

    const Box in_first{4 * unit, 4 * unit, 6 * unit, 6 * unit};
    require(world.ground_under(0, {5 * unit, 5 * unit}) == 1, "point inside first pour returns region 1");
    require(world.plane_box_uniform(0, in_first, 1), "uniform box inside first pour matches ground_under");
    require(!world.plane_box_uniform(0, in_first, 2), "uniform box inside first pour rejects region 2");
    require(!world.plane_box_uniform(0, in_first, 0), "uniform box inside first pour rejects region 0");
    require(!world.plane_box_uniform(0, in_first, -1), "uniform box inside first pour rejects region -1");

    const Box in_second{24 * unit, 14 * unit, 26 * unit, 16 * unit};
    require(world.ground_under(0, {25 * unit, 15 * unit}) == 2, "point inside second pour returns region 2");
    require(world.plane_box_uniform(0, in_second, 2), "uniform box inside second pour matches ground_under");
    require(!world.plane_box_uniform(0, in_second, 1), "uniform box inside second pour rejects region 1");

    const Box cross_boundary{19 * unit + unit / 2, 14 * unit, 20 * unit + unit / 2, 16 * unit};
    require(!world.plane_box_uniform(0, cross_boundary, 1), "box crossing region boundary returns false for region 1");
    require(!world.plane_box_uniform(0, cross_boundary, 2), "box crossing region boundary returns false for region 2");

    const Box overlap_void{7 * unit + unit / 2, 9 * unit, 8 * unit + unit / 2, 10 * unit};
    require(!world.plane_box_uniform(0, overlap_void, 1), "box overlapping plane void returns false for region 1");
    require(!world.plane_box_uniform(0, overlap_void, 0), "box overlapping plane void returns false for region 0");

    const Box outside_pours{unit / 2, unit / 2, unit + unit / 2, unit + unit / 2};
    require(world.ground_under(0, {unit, unit}) == -1, "point outside pours returns -1");
    require(!world.plane_box_uniform(0, outside_pours, -1), "plane_box_uniform rejects non-positive region id outside pours");
    require(!world.plane_box_uniform(0, outside_pours, 1), "plane_box_uniform rejects positive region id outside pours");

    for (Nm x = unit; x <= 38 * unit; x += 2 * unit) {
        for (Nm y = unit; y <= 28 * unit; y += 2 * unit) {
            const Box cell{x, y, x + unit / 2, y + unit / 2};
            for (const int rid : {1, 2}) {
                if (!world.plane_box_uniform(0, cell, rid)) continue;
                for (const Point pt : {Point{cell.x0, cell.y0}, Point{cell.x1, cell.y0}, Point{cell.x0, cell.y1},
                                       Point{cell.x1, cell.y1}, Point{(cell.x0 + cell.x1) / 2, (cell.y0 + cell.y1) / 2}}) {
                    require(world.ground_under(0, pt) == rid, "plane_box_uniform true implies every point in box matches ground_under");
                }
            }
        }
    }
}

void checked_narrowest_falls_back_when_coarse_exhausts() {
    using namespace fixture;
    Board board = board_of(2, false);
    for (Layer& layer : board.rules.layers) layer.copper = 70000;
    board.rules.classes = {{"pwr", 500000, clearance, 0}};
    const Nm src_x = 10 * unit;
    const Nm dst_x = 12 * unit;
    const Nm slot_y = 15 * unit + 100000;
    const Nm p_half = 300000;
    board.fixed = {
        {ItemKind::pad, 0, 0, 0, rectangle({src_x - p_half, slot_y - p_half, src_x + p_half, slot_y + p_half}), 0, "P.1"},
        {ItemKind::pad, 0, 0, 0, rectangle({dst_x - p_half, slot_y - p_half, dst_x + p_half, slot_y + p_half}), 0, "P.2"},
        {ItemKind::keepout, no_net, 0, 1, rectangle({10 * unit + 800000, 2 * unit, 11 * unit + 200000, 14 * unit + 800000}), 0, "W.low"},
        {ItemKind::keepout, no_net, 0, 1, rectangle({10 * unit + 800000, 15 * unit + 400000, 11 * unit + 200000, 28 * unit}), 0, "W.high"},
    };
    board.validate();
    const World world(board);

    SearchSetup base;
    base.surface = true;
    base.amps = 2.0;
    base.budget = 100;

    const SearchResult normal = find_path(world, base, 0, {0}, {1});
    require(!normal.path && normal.exhausted, "coarse wide power search exhausts small budget before reaching wall edge when narrowest is false");

    SearchSetup narrow = base;
    narrow.narrowest = true;
    const SearchResult fallback = find_path(world, narrow, 0, {0}, {1});
    require(fallback.path.has_value(), "narrowest wide power search succeeds at setup.pitch where coarse narrowest == false exhausts small budget");
    require(fallback.opened <= narrow.budget, "narrowest wide power search routes directly at setup.pitch within budget");
}

void pour_guard_s_reachable_skip_matches_fresh_guard() {
    using namespace fixture;
    const Nm inner_cu = 17500, least = unit / 4;
    const Nm reg_via_pad = 65 * unit / 100, reg_via_drill = 3 * unit / 10;
    const double rail_amps = 1.6;
    const Nm need = width_for(rail_amps, inner_cu, true);
    const int rail = 0, sig = 1;
    const Nm mid_y = 15 * unit;
    const Nm neck_half = need / 2 + 3 * unit / 10;
    const Nm chamber_half = need / 2 + 3 * unit / 2;

    Board board = board_of(3, true);
    board.rules.vias.front() = {"through", reg_via_pad, reg_via_drill, 0, 2};
    Layer& plane = board.rules.layers[plane_layer];
    plane = Layer{"plane", LayerKind::plane, rail};
    plane.copper = inner_cu;
    plane.regions = {
        Region{rail,
               {{2 * unit, mid_y - neck_half}, {16 * unit, mid_y - neck_half},
                {16 * unit, mid_y - chamber_half}, {38 * unit, mid_y - chamber_half},
                {38 * unit, mid_y + chamber_half}, {16 * unit, mid_y + chamber_half},
                {16 * unit, mid_y + neck_half}, {2 * unit, mid_y + neck_half}},
               1, clearance, least}
    };
    board.fixed = {pad(rail, {5 * unit, mid_y}, "F.1"), pad(rail, {35 * unit, mid_y}, "D.1")};
    board.pin_current = {{"F.1", rail_amps}, {"D.1", -rail_amps}};
    board.validate();

    World world(board);
    PourGuard pg(world, {plane_layer}, true);
    pg.verify_caches(true);

    const Item probe_neck = via(board, sig, {10 * unit, mid_y - neck_half + 2 * unit / 10});
    const Item probe_chamber = via(board, sig, {28 * unit, mid_y});
    const Item far_edge_via = via(board, sig, {32 * unit, mid_y + chamber_half - 2 * unit / 10});
    const Item cut_via = via(board, sig, {11 * unit, mid_y});

    const std::size_t m1 = world.mark();
    world.add(far_edge_via);
    require(pg.holds(rail) == PourGuard(world, {plane_layer}, true).holds(rail),
            "adding far chamber via matches fresh PourGuard");
    require(pg.admits(probe_neck) == PourGuard(world, {plane_layer}, true).admits(probe_neck),
            "neck probe with far via present matches fresh PourGuard");
    world.rollback(m1);
    require(pg.holds(rail) == PourGuard(world, {plane_layer}, true).holds(rail),
            "rolling back far via on maxed judge matches fresh PourGuard");
    require(pg.admits(probe_neck) == PourGuard(world, {plane_layer}, true).admits(probe_neck),
            "neck probe after far via rollback matches fresh PourGuard");
    require(pg.admits(probe_chamber) == PourGuard(world, {plane_layer}, true).admits(probe_chamber),
            "chamber probe after far via rollback matches fresh PourGuard");

    const std::size_t m2 = world.mark();
    world.add(cut_via);
    require(!pg.holds(rail) && !PourGuard(world, {plane_layer}, true).holds(rail),
            "adding min-cut via drops flow below need on both cached and fresh PourGuard");
    require(pg.admits(probe_chamber) == PourGuard(world, {plane_layer}, true).admits(probe_chamber),
            "chamber probe with cut via present matches fresh PourGuard");
    world.rollback(m2);
    require(pg.holds(rail) && PourGuard(world, {plane_layer}, true).holds(rail),
            "rolling back min-cut via wakes maxed judge via s_reachable and restores holds");
    require(pg.admits(probe_neck) == PourGuard(world, {plane_layer}, true).admits(probe_neck),
            "neck probe after min-cut rollback matches fresh PourGuard");
}

void world_pours_hold_added_contracts() {
    using namespace fixture;
    const Nm inner_cu = 17500, least = unit / 4;
    const Nm reg_via_pad = 65 * unit / 100, reg_via_drill = 3 * unit / 10;
    const double rail_amps = 2.0;
    const Nm need = width_for(rail_amps, inner_cu, true);
    const Nm mid_y = 15 * unit;
    const int rail = 0, sig = 1;

    const auto make_board = [&](Nm corridor, double amps) {
        Board board = board_of(3, true);
        board.rules.vias.front() = {"through", reg_via_pad, reg_via_drill, 0, 2};
        Layer& plane = board.rules.layers[plane_layer];
        plane = Layer{"plane", LayerKind::plane, rail};
        plane.copper = inner_cu;
        plane.regions = {
            Region{rail, {{2 * unit, mid_y - corridor / 2}, {38 * unit, mid_y - corridor / 2}, {38 * unit, mid_y + corridor / 2}, {2 * unit, mid_y + corridor / 2}},
                   1, clearance, least}
        };
        board.fixed = {pad(rail, {5 * unit, mid_y}, "F.1"), pad(rail, {35 * unit, mid_y}, "D.1")};
        board.pin_current = {{"F.1", amps}, {"D.1", -amps}};
        board.validate();
        return board;
    };

    const Board wide_board = make_board(need + 38 * unit / 10, rail_amps);
    World wide_world(wide_board);
    const std::vector<Item> gang3{
        via(wide_board, sig, {16 * unit, mid_y - 45 * unit / 100}),
        via(wide_board, sig, {16 * unit + 90 * unit / 100, mid_y - 45 * unit / 100}),
        via(wide_board, sig, {16 * unit, mid_y + 45 * unit / 100}),
    };
    const std::size_t m_gang3 = wide_world.mark();
    for (const Item& v : gang3) wide_world.add(v);
    require(wide_world.pours_hold_added(gang3), "pours_hold_added accepts a valid 3-via gang on a spacious power pour");
    wide_world.rollback(m_gang3);

    const std::vector<Item> two_gangs{
        via(wide_board, sig, {14 * unit, mid_y - 45 * unit / 100}),
        via(wide_board, sig, {14 * unit, mid_y + 45 * unit / 100}),
        via(wide_board, sig, {24 * unit, mid_y - 45 * unit / 100}),
        via(wide_board, sig, {24 * unit, mid_y + 45 * unit / 100}),
    };
    const std::size_t m_two = wide_world.mark();
    for (const Item& v : two_gangs) wide_world.add(v);
    require(wide_world.pours_hold_added(two_gangs), "pours_hold_added accepts a valid 2-gang path on a spacious power pour");
    wide_world.rollback(m_two);

    const Board tight_board = make_board(need + 16 * unit / 10, rail_amps);
    World tight_world(tight_board);
    const std::vector<Item> choking_gang{
        via(tight_board, sig, {20 * unit - 45 * unit / 100, mid_y - 45 * unit / 100}),
        via(tight_board, sig, {20 * unit + 45 * unit / 100, mid_y - 45 * unit / 100}),
        via(tight_board, sig, {20 * unit - 45 * unit / 100, mid_y + 45 * unit / 100}),
        via(tight_board, sig, {20 * unit + 45 * unit / 100, mid_y + 45 * unit / 100}),
    };
    const std::size_t m_choke = tight_world.mark();
    for (const Item& v : choking_gang) tight_world.add(v);
    require(!tight_world.pours_hold_added(choking_gang), "pours_hold_added rejects a gang that drops flow below need");
    tight_world.rollback(m_choke);

    const double tiny_amps = 0.006;
    const Board low_board = make_board(12 * unit / 10, tiny_amps);
    World low_world(low_board);
    const std::vector<Item> severing_gang{
        via(low_board, sig, {20 * unit, mid_y - 3 * unit / 10}),
        via(low_board, sig, {20 * unit, mid_y + 3 * unit / 10}),
    };
    const std::size_t m_sever = low_world.mark();
    for (const Item& v : severing_gang) low_world.add(v);
    require(!low_world.pours_hold_added(severing_gang), "pours_hold_added rejects a gang that disconnects a low-current pour");
    low_world.rollback(m_sever);
}

void world_split_pours_admit_fast_path_contracts() {
    using namespace fixture;
    const Nm inner_cu = 17500, least = unit / 4;
    const Nm reg_via_pad = 65 * unit / 100, reg_via_drill = 3 * unit / 10;
    const double rail_amps = 2.0;
    const Nm mid_y = 15 * unit;
    const int guarded_rail = 0, unguarded_aux = 1, sig = 2;

    Board board = board_of(3, true);
    board.rules.vias.front() = {"through", reg_via_pad, reg_via_drill, 0, 2};
    board.nets = {{"rail", 0}, {"aux", 0}, {"sig", 0}};
    Layer& plane = board.rules.layers[plane_layer];
    plane = Layer{"plane", LayerKind::plane, guarded_rail};
    plane.copper = inner_cu;
    plane.regions = {
        Region{guarded_rail, {{2 * unit, 6 * unit}, {18 * unit, 6 * unit}, {18 * unit, 24 * unit}, {2 * unit, 24 * unit}}, 1, clearance, least},
        Region{unguarded_aux,
               {{22 * unit, 14 * unit + 3 * unit / 10}, {31 * unit, 14 * unit + 3 * unit / 10},
                {31 * unit, 13 * unit}, {38 * unit, 13 * unit},
                {38 * unit, 17 * unit}, {31 * unit, 17 * unit},
                {31 * unit, 15 * unit + 7 * unit / 10}, {22 * unit, 15 * unit + 7 * unit / 10}},
               1, clearance, least},
    };
    board.fixed = {
        pad(guarded_rail, {5 * unit, mid_y}, "F.1"),
        pad(guarded_rail, {15 * unit, mid_y}, "D.1"),
    };
    board.pin_current = {{"F.1", rail_amps}, {"D.1", -rail_amps}};
    board.validate();

    World world(board);
    const Item existing_edge = via(board, sig, {29 * unit, 14 * unit + 5 * unit / 10});
    world.add(existing_edge);

    const Item deep_guarded = via(board, sig, {10 * unit, mid_y});
    require(world.pours_admit(deep_guarded), "via deep inside guarded pour passes split_pours_admit O(1) fast path");

    const Item bare_gap = via(board, sig, {20 * unit, mid_y});
    require(world.pours_admit(bare_gap), "via in bare space outside unguarded pour boxes passes split_pours_admit O(1) fast path");

    const Item inside_unguarded_clear = via(board, sig, {34 * unit + 5 * unit / 10, mid_y});
    require(world.pours_admit(inside_unguarded_clear), "via inside uniform unguarded pour chamber clear of holes is admitted");

    const Item severing_unguarded = via(board, sig, {29 * unit, 15 * unit + 6 * unit / 10});
    require(!world.pours_admit(severing_unguarded), "via near existing hole that splits unguarded pour is rejected");

    const Item inside_near_hole_safe = via(board, sig, {25 * unit, 15 * unit + 6 * unit / 10});
    require(world.pours_admit(inside_near_hole_safe), "via grazing unguarded pour edge away from existing hole leaves single arc and is admitted");
}

struct SynthPin {
    std::string ref;
    std::string net;
    double x = 0.0;
    double y = 0.0;
    double amps = 0.0;
};

struct SynthKeepout {
    std::string layer;
    double x0 = 0.0;
    double y0 = 0.0;
    double x1 = 0.0;
    double y1 = 0.0;
};

std::string make_synth_board(const std::vector<std::string>& nets, const std::vector<SynthPin>& pins, const std::vector<SynthKeepout>& keepouts) {
    const std::vector<std::string> layers{"F.Cu", "In1.Cu", "In2.Cu", "B.Cu"};
    std::ostringstream out;
    out << std::fixed << std::setprecision(4);
    out << "(kicad_pcb\n\t(version 20241229)\n\t(layers\n";
    for (std::size_t idx = 0; idx < layers.size(); ++idx)
        out << "\t\t(" << (idx + 1 == layers.size() ? std::size_t{31} : idx) << " \"" << layers[idx] << "\" signal)\n";
    out << "\t\t(25 \"Edge.Cuts\" user)\n\t)\n\t(setup\n\t\t(stackup\n";
    for (std::size_t idx = 0; idx < layers.size(); ++idx) {
        out << "\t\t\t(layer \"" << layers[idx] << "\" (type \"copper\") (thickness "
            << (idx == 0 || idx + 1 == layers.size() ? "0.035" : "0.0175") << "))\n";
        if (idx + 1 < layers.size()) out << "\t\t\t(layer \"dielectric " << idx + 1 << "\" (type \"core\") (thickness 0.2))\n";
    }
    out << "\t\t)\n\t)\n\t(net 0 \"\")\n";
    for (std::size_t idx = 0; idx < nets.size(); ++idx) out << "\t(net " << (idx + 1) << " \"" << nets[idx] << "\")\n";
    out << "\t(gr_rect (start 0 0) (end 40 30) (layer \"Edge.Cuts\"))\n";
    for (const SynthPin& p : pins) {
        const std::size_t num = static_cast<std::size_t>(std::find(nets.begin(), nets.end(), p.net) - nets.begin()) + 1;
        out << "\t(footprint \"sample:pin\"\n\t\t(layer \"F.Cu\")\n\t\t(at " << p.x << " " << p.y << ")\n\t\t(property \"Reference\" \"" << p.ref
            << "\")\n\t\t(pad \"1\" smd rect (at 0 0) (size 0.8 0.8) (layers \"F.Cu\") (net " << num << " \"" << p.net << "\"))\n\t)\n";
    }
    for (std::size_t idx = 0; idx < keepouts.size(); ++idx) {
        const SynthKeepout& k = keepouts[idx];
        out << "\t(zone\n\t\t(net 0)\n\t\t(net_name \"\")\n\t\t(layer \"" << k.layer << "\")\n\t\t(name \"ko_" << idx
            << "\")\n\t\t(keepout (tracks not_allowed) (vias not_allowed) (pads allowed) (copperpour not_allowed))\n"
            << "\t\t(polygon\n\t\t\t(pts (xy " << k.x0 << " " << k.y0 << ") (xy " << k.x1 << " " << k.y0 << ") (xy " << k.x1 << " " << k.y1
            << ") (xy " << k.x0 << " " << k.y1 << "))\n\t\t)\n\t)\n";
    }
    out << "\t(zone\n\t\t(net 1)\n\t\t(net_name \"GND\")\n\t\t(layer \"In1.Cu\")\n\t\t(connect_pads\n\t\t\t(clearance 0.2)\n\t\t)\n"
        << "\t\t(fill yes (thermal_gap 0.3) (thermal_bridge_width 0.3))\n"
        << "\t\t(polygon\n\t\t\t(pts (xy 0 0) (xy 40 0) (xy 40 30) (xy 0 30))\n\t\t)\n\t)\n";
    out << ")\n";
    return out.str();
}

schgen::JsonNode make_synth_project(const std::vector<std::string>& power_nets) {
    std::ostringstream js;
    js << R"({"board":{"design_settings":{"rules":{"min_copper_edge_clearance":0.3,"min_hole_clearance":0.2,"min_hole_to_hole":0.45,"min_track_width":0.09}}},)"
       << R"("net_settings":{"classes":[{"name":"POWER","clearance":0.2,"track_width":0.3,"via_diameter":0.6,"via_drill":0.3},)"
       << R"({"name":"Default","clearance":0.15,"track_width":0.2,"via_diameter":0.6,"via_drill":0.3}],"netclass_patterns":[)";
    for (std::size_t idx = 0; idx < power_nets.size(); ++idx) {
        if (idx > 0) js << ",";
        js << R"({"netclass":"POWER","pattern":")" << power_nets[idx] << R"("})";
    }
    js << "]}}";
    return schgen::parse_json_text(js.str(), "synth_project");
}

RunSetup make_synth_setup(const std::vector<SynthPin>& pins, bool pad_vias = false) {
    RunSetup setup;
    setup.search.pitch = 250000;
    setup.search.budget = 25000;
    setup.passes = 2;
    setup.orders = 1;
    setup.pad_vias = pad_vias;
    setup.references = {"GND"};
    for (const SynthPin& p : pins)
        if (p.amps != 0.0) setup.pin_current[p.ref + ".1"] = p.amps;
    return setup;
}

void moved_to_tracks_prefers_narrow_sufficient_pinch_donor() {
    const std::vector<std::string> nets{"GND", "TIGHT", "PINCH_NARROW", "PINCH_WIDE", "FAR_WIDE"};
    const std::vector<SynthPin> pins{
        {"U1", "TIGHT", 5.0, 15.0, 2.0},
        {"U2", "TIGHT", 35.0, 13.0, -1.0},
        {"U3", "TIGHT", 35.0, 17.0, -1.0},
        {"U4", "TIGHT", 20.0, 15.0, 0.0},
        {"U5", "PINCH_NARROW", 17.0, 13.5, 0.9},
        {"U6", "PINCH_NARROW", 23.0, 13.5, -0.45},
        {"U7", "PINCH_NARROW", 20.0, 13.5, -0.45},
        {"U8", "PINCH_WIDE", 17.0, 16.5, 1.4},
        {"U9", "PINCH_WIDE", 23.0, 16.5, -0.7},
        {"U10", "PINCH_WIDE", 20.0, 16.5, -0.7},
        {"U11", "FAR_WIDE", 6.0, 7.0, 1.5},
        {"U12", "FAR_WIDE", 34.0, 7.0, -0.75},
        {"U13", "FAR_WIDE", 20.0, 7.0, -0.75},
        {"U14", "GND", 4.0, 26.0, 0.0},
        {"U15", "GND", 36.0, 26.0, 0.0},
    };
    const std::vector<SynthKeepout> keepouts{
        {"In2.Cu", 0.0, 10.5, 40.0, 11.8},
        {"In2.Cu", 0.0, 18.2, 40.0, 30.0},
        {"F.Cu", 10.0, 0.0, 11.5, 30.0},
        {"B.Cu", 10.0, 0.0, 11.5, 30.0},
    };
    const std::string text = make_synth_board(nets, pins, keepouts);
    const schgen::JsonNode project = make_synth_project({"TIGHT", "PINCH_NARROW", "PINCH_WIDE", "FAR_WIDE"});
    const RunSetup setup = make_synth_setup(pins);
    const RailPours poured = pour_rails(text, project, {"In2.Cu"}, "POWER", setup, 1, 1);
    require(poured.report.find("PINCH_NARROW (sweep ") != std::string::npos,
            "narrow sufficient pinch-touching donor is moved over wider or non-pinch-touching donors: " + poured.report);
    require(poured.report.find("FAR_WIDE (sweep ") == std::string::npos,
            "far donor outside pinch neighborhood is not chosen ahead of pinch-local donor: " + poured.report);
}

void pour_rails_candidate_rollback_and_best_sweep() {
    const std::vector<std::string> nets{"GND", "R_KEEP", "TIGHT", "D_BAD", "D_GOOD"};
    const std::vector<SynthPin> rollback_pins{
        {"R1", "R_KEEP", 16.0, 6.0, 1.2},
        {"R2", "R_KEEP", 26.0, 6.0, -1.2},
        {"T1", "TIGHT", 5.0, 15.0, 2.0},
        {"T2", "TIGHT", 35.0, 13.0, -1.0},
        {"T3", "TIGHT", 35.0, 17.0, -1.0},
        {"T4", "TIGHT", 20.0, 15.0, 0.0},
        {"B1", "D_BAD", 17.0, 13.5, 0.9},
        {"B2", "D_BAD", 23.0, 13.5, -0.45},
        {"B3", "D_BAD", 20.0, 13.5, -0.45},
        {"G1", "D_GOOD", 17.0, 16.5, 1.4},
        {"G2", "D_GOOD", 23.0, 16.5, -0.7},
        {"G3", "D_GOOD", 20.0, 16.5, -0.7},
        {"Z1", "GND", 4.0, 26.0, 0.0},
        {"Z2", "GND", 36.0, 26.0, 0.0},
    };
    const std::vector<SynthKeepout> rollback_ko{
        {"In2.Cu", 0.0, 9.8, 40.0, 11.1},
        {"In2.Cu", 0.0, 18.9, 40.0, 30.0},
        {"F.Cu", 10.0, 0.0, 11.5, 30.0},
        {"B.Cu", 10.0, 0.0, 11.5, 30.0},
        {"F.Cu", 21.8, 12.3, 24.2, 12.6},
        {"F.Cu", 21.8, 14.4, 24.2, 14.7},
        {"F.Cu", 21.8, 12.3, 22.1, 14.7},
        {"F.Cu", 23.9, 12.3, 24.2, 14.7},
        {"B.Cu", 21.8, 12.3, 24.2, 14.7},
    };
    const std::string rollback_text = make_synth_board(nets, rollback_pins, rollback_ko);
    const schgen::JsonNode rollback_proj = make_synth_project({"R_KEEP", "TIGHT", "D_BAD", "D_GOOD"});
    const RailPours rollback_res = pour_rails(rollback_text, rollback_proj, {"In2.Cu"}, "POWER", make_synth_setup(rollback_pins), 1, 1);
    const std::size_t r_keep_pos = rollback_res.report.find("  R_KEEP: ");
    const std::size_t r_keep_end = rollback_res.report.find('\n', r_keep_pos);
    require(r_keep_pos != std::string::npos && r_keep_end != std::string::npos &&
                rollback_res.report.substr(r_keep_pos, r_keep_end - r_keep_pos).find("given a pour") == std::string::npos,
            "verified rail R_KEEP stays off-plane while blocked candidate D_BAD rolls back: " + rollback_res.report);
    require(rollback_res.report.find("D_GOOD (sweep ") != std::string::npos,
            "after D_BAD candidate rollback, sweep advances to D_GOOD: " + rollback_res.report);
    require(rollback_res.report.find("D_BAD (sweep ") == std::string::npos,
            "rolled-back candidate D_BAD is not listed as moved to outer copper: " + rollback_res.report);

    const std::vector<std::string> fallback_nets{"GND", "TIGHT", "DONOR"};
    const std::vector<SynthPin> fallback_pins{
        {"T1", "TIGHT", 5.0, 15.0, 2.5},
        {"T2", "TIGHT", 35.0, 14.0, -1.25},
        {"T3", "TIGHT", 35.0, 16.0, -1.25},
        {"T4", "TIGHT", 20.0, 15.0, 0.0},
        {"D1", "DONOR", 32.0, 9.0, 0.6},
        {"D2", "DONOR", 37.5, 9.0, -0.3},
        {"D3", "DONOR", 37.5, 20.0, -0.3},
        {"Z1", "GND", 4.0, 26.0, 0.0},
        {"Z2", "GND", 36.0, 26.0, 0.0},
    };
    const std::vector<SynthKeepout> fallback_ko{
        {"In2.Cu", 12.0, 0.0, 28.0, 13.5},
        {"In2.Cu", 12.0, 16.5, 28.0, 30.0},
        {"F.Cu", 10.0, 0.0, 11.5, 30.0},
        {"B.Cu", 10.0, 0.0, 11.5, 30.0},
    };
    const std::string fallback_text = make_synth_board(fallback_nets, fallback_pins, fallback_ko);
    const schgen::JsonNode fallback_proj = make_synth_project({"TIGHT", "DONOR"});
    const RailPours fallback_res = pour_rails(fallback_text, fallback_proj, {"In2.Cu"}, "POWER", make_synth_setup(fallback_pins), 1, 1);
    require(!fallback_res.ample && fallback_res.missing > 0, "best-sweep fallback case stays short overall");
    require(fallback_res.report.find("sweep 0") != std::string::npos && fallback_res.report.find("sweep 1") != std::string::npos,
            "fallback case exercises multiple sweeps: " + fallback_res.report);
    require(fallback_res.report.find("RAILS MOVED TO OUTER COPPER") == std::string::npos,
            "when later sweep does not improve over sweep 0, best-sweep fallback keeps sweep 0 with no moved rails: " + fallback_res.report);
}

void small_pad_escape_uses_carry_width_spokes_and_vip_center() {
    using namespace fixture;
    const Nm outer_cu = 35000, inner_cu = 17500;
    const Nm reg_via_pad = 450000, reg_via_drill = 200000;
    const Nm hole_space_sm = 450000;
    const double high_amps = 6.8;

    {
        Board board = board_of(4, false);
        board.rules.layers = {
            {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_cu, 0},
            {"In1.Cu", LayerKind::plane, ground, {{ground, {{0, 0}, {outline.x1, 0}, {outline.x1, outline.y1}, {0, outline.y1}}, 0, clearance, track_width, 0}}, {}, inner_cu, 0},
            {"In2.Cu", LayerKind::signal, no_net, {}, {}, inner_cu, 0},
            {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_cu, 0},
        };
        board.rules.vias.front() = {"through", reg_via_pad, reg_via_drill, 0, 3};
        board.rules.hole_spacing = hole_space_sm;
        board.rules.pad_vias = false;
        board.nets = {{"rail", 0, false, {}, 0, true}, {"other", 0, false}, {"gnd", 0, false}};
        const Nm sm_half = 600000;
        const Nm dst_half = unit;
        const Point src_pt{12 * unit, 15 * unit};
        const Point dst_pt{30 * unit, 15 * unit};
        const Nm slot_half = 1850000;
        board.fixed = {
            {ItemKind::pad, 0, 0, 0, rectangle({src_pt.x - sm_half, src_pt.y - sm_half, src_pt.x + sm_half, src_pt.y + sm_half}), 0, "U1.1"},
            {ItemKind::pad, 0, 3, 3, rectangle({dst_pt.x - dst_half, dst_pt.y - dst_half, dst_pt.x + dst_half, dst_pt.y + dst_half}), 0, "J1.1"},
            {ItemKind::keepout, no_net, 0, 0, rectangle({6 * unit, 10 * unit, 16 * unit, src_pt.y - slot_half}), 0, "upper_slot"},
            {ItemKind::keepout, no_net, 0, 0, rectangle({6 * unit, src_pt.y + slot_half, 16 * unit, 20 * unit}), 0, "lower_slot"},
            {ItemKind::keepout, no_net, 0, 0, rectangle({src_pt.x + sm_half + 2 * clearance, src_pt.y - slot_half, 16 * unit, src_pt.y + slot_half}), 0, "right_stop"},
            {ItemKind::keepout, no_net, 0, 0, rectangle({6 * unit, src_pt.y - slot_half, src_pt.x - 45 * unit / 10, src_pt.y + slot_half}), 0, "left_stop"},
        };
        board.pin_current = {{"U1.1", high_amps}, {"J1.1", -high_amps}};
        board.validate();

        World world(board);
        RunSetup setup;
        setup.search.pitch = unit / 4;
        setup.tidy = false;
        const RunReport run = route_all(world, setup);
        require(run.joined == run.links,
                "6.8 A small SMD pad escapes narrow F.Cu slot via carry_width spokes and drops gang to B.Cu: " +
                    std::to_string(run.joined) + "/" + std::to_string(run.links));
        const CheckReport rep = verify(board, world.routed());
        require(rep.ok(), "narrow-slot small-pad escape passes verify cleanly: " + rep.summary());
    }

    {
        Board board = board_of(4, false);
        board.rules.layers = {
            {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_cu, 0},
            {"In1.Cu", LayerKind::plane, ground, {{ground, {{0, 0}, {outline.x1, 0}, {outline.x1, outline.y1}, {0, outline.y1}}, 0, clearance, track_width, 0}}, {}, inner_cu, 0},
            {"In2.Cu", LayerKind::signal, no_net, {}, {}, inner_cu, 0},
            {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_cu, 0},
        };
        board.rules.vias.front() = {"through", reg_via_pad, reg_via_drill, 0, 3};
        board.rules.hole_spacing = hole_space_sm;
        board.rules.pad_vias = true;
        board.nets = {{"rail", 0, false, {}, 0, true}, {"other", 0, false}, {"gnd", 0, false}};
        const double vip_amps = 1.6;
        const Nm vip_hx = 850000;
        const Nm vip_hy = 750000;
        const Nm dst_half = unit;
        const Point src_pt{10 * unit, 15 * unit};
        const Point dst_pt{30 * unit, 15 * unit};
        const Nm ring_gap = 250000;
        board.fixed = {
            {ItemKind::pad, 0, 0, 0, rectangle({src_pt.x - vip_hx, src_pt.y - vip_hy, src_pt.x + vip_hx, src_pt.y + vip_hy}), 0, "U1.1"},
            {ItemKind::pad, 0, 3, 3, rectangle({dst_pt.x - dst_half, dst_pt.y - dst_half, dst_pt.x + dst_half, dst_pt.y + dst_half}), 0, "J1.1"},
            {ItemKind::keepout, no_net, 0, 0, rectangle({8 * unit, 12 * unit, 12 * unit, src_pt.y - vip_hy - ring_gap}), 0, "ko_top"},
            {ItemKind::keepout, no_net, 0, 0, rectangle({8 * unit, src_pt.y + vip_hy + ring_gap, 12 * unit, 18 * unit}), 0, "ko_bot"},
            {ItemKind::keepout, no_net, 0, 0, rectangle({8 * unit, 12 * unit, src_pt.x - vip_hx - ring_gap, 18 * unit}), 0, "ko_left"},
            {ItemKind::keepout, no_net, 0, 0, rectangle({src_pt.x + vip_hx + ring_gap, 12 * unit, 12 * unit, 18 * unit}), 0, "ko_right"},
        };
        board.pin_current = {{"U1.1", vip_amps}, {"J1.1", -vip_amps}};
        board.validate();

        World world(board);
        RunSetup setup;
        setup.search.pitch = unit / 4;
        setup.tidy = false;
        const RunReport run = route_all(world, setup);
        require(run.joined == run.links,
                "boxed-in pad with via-in-pad enabled centers gang directly on pad and routes on B.Cu: " +
                    std::to_string(run.joined) + "/" + std::to_string(run.links) + "\n" + run.summary(board));
        const CheckReport rep = verify(board, world.routed());
        require(rep.ok(), "via-in-pad centered gang escape passes verify cleanly: " + rep.summary());
    }
}

void plane_island_daisy_chain_multi_via() {
    using namespace fixture;
    const Nm outer_cu = 35000, inner_cu = 17500;
    const Nm ten_mil_drill = 254000;
    const Nm reg_via_pad = 550000;
    const int rail = 0;

    Board board = board_of(3, true);
    board.rules.layers = {
        {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_cu, 0},
        {"In1.Cu", LayerKind::plane, rail, {{rail, {{16 * unit, 0}, {outline.x1, 0}, {outline.x1, outline.y1}, {16 * unit, outline.y1}}, 0, clearance, track_width, 0}}, {}, inner_cu, 0},
        {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_cu, 0},
    };
    board.rules.vias.front() = {"through", reg_via_pad, ten_mil_drill, 0, 2};
    board.nets = {{"RAIL", 0}, {"other", 0}};
    board.fixed = {
        pad(rail, {18 * unit, 15 * unit}, "U0.1"),
        pad(rail, {13 * unit, 11 * unit}, "U1.1"),
        pad(rail, {13 * unit, 13 * unit}, "U2.1"),
        pad(rail, {13 * unit, 17 * unit}, "U3.1"),
        pad(rail, {13 * unit, 19 * unit}, "U4.1"),
        pad(rail, {35 * unit, 15 * unit}, "J1.1"),
        {ItemKind::keepout, no_net, 1, 1, rectangle({0, 0, 16 * unit, outline.y1}), 0, "off_plane"},
    };
    board.pin_current = {{"U1.1", 0.3}, {"U2.1", 0.3}, {"U3.1", 0.3}, {"U4.1", 0.3}, {"J1.1", -1.2}};
    board.validate();

    World world(board);
    const Item pre_track{ItemKind::track, rail, 0, 0, capsule({13 * unit, 11 * unit}, {13 * unit, 19 * unit}, track_width / 2), 0, {}, 0};
    const Item pre_bridge{ItemKind::track, rail, 0, 0, capsule({13 * unit, 15 * unit}, {18 * unit, 15 * unit}, track_width / 2), 0, {}, 0};
    const Item pre_via = via(board, rail, {18 * unit, 15 * unit});
    world.add(pre_track);
    world.add(pre_bridge);
    world.add(pre_via);

    RunSetup setup;
    setup.search.pitch = unit / 4;
    setup.resume = true;
    setup.tidy = false;
    const RunReport run = route_all(world, setup);
    require(run.joined == run.links,
            "daisy-chained 4x0.3 A pins on 1-via over-plane island route cleanly: " +
                std::to_string(run.joined) + "/" + std::to_string(run.links));
    const CheckReport rep = verify(board, world.routed());
    require(rep.starved.empty() && rep.pours.empty() && rep.ok(),
            "daisy-chained 1.2 A island has zero starved pins and zero pour shortfalls: " + rep.summary());

    std::size_t island_vias = 0;
    for (const Item& item : world.routed()) {
        if (item.kind == ItemKind::via && item.net == rail && item.shape.core[0].x < 25 * unit) ++island_vias;
    }
    require(island_vias >= 2, "final 1.2 A island is reinforced to >= 2 plane vias, saw " + std::to_string(island_vias));
}

void negotiation_heavy_plane_pin_multi_via() {
    using namespace fixture;
    const Nm outer_cu = 35000, inner_cu = 17500;
    const Nm ten_mil_drill = 254000;
    const Nm reg_via_pad = 550000;
    const int rail = 0, sig = 1;

    Board board = board_of(3, true);
    board.rules.layers = {
        {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_cu, 0},
        {"In1.Cu", LayerKind::plane, rail, {{rail, {{0, 0}, {outline.x1, 0}, {outline.x1, outline.y1}, {0, outline.y1}}, 0, clearance, track_width, 0}}, {}, inner_cu, 0},
        {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_cu, 0},
    };
    board.rules.vias.front() = {"through", reg_via_pad, ten_mil_drill, 0, 2};
    board.rules.pad_vias = false;
    board.nets = {{"RAIL", 0}, {"SIG", 0}};
    const Point u1{10 * unit, 15 * unit};
    board.fixed = {
        pad(rail, u1, "U1.1"),
        pad(rail, {32 * unit, 15 * unit}, "J1.1"),
        pad(sig, {12 * unit, 10 * unit}, "S1.1"),
        pad(sig, {12 * unit, 20 * unit}, "S1.2"),
        {ItemKind::keepout, no_net, 0, 0, rectangle({7 * unit, 12 * unit, 14 * unit, 14 * unit}), 0, "ko_top"},
        {ItemKind::keepout, no_net, 0, 0, rectangle({7 * unit, 16 * unit, 14 * unit, 18 * unit}), 0, "ko_bot"},
        {ItemKind::keepout, no_net, 0, 0, rectangle({7 * unit, 12 * unit, 9 * unit, 18 * unit}), 0, "ko_left"},
    };
    board.pin_current = {{"U1.1", 0.95}, {"J1.1", -0.95}};
    board.validate();

    World world(board);
    world.add(Item{ItemKind::track, sig, 0, 0, capsule({12 * unit, 10 * unit}, {12 * unit, 20 * unit}, track_width / 2), 0, {}, 0});

    RunSetup setup;
    setup.search.pitch = unit / 4;
    setup.resume = true;
    setup.tidy = false;
    const RunReport run = route_all(world, setup);
    require(run.joined == run.links,
            "negotiated 0.95 A plane pin routes all links: " + std::to_string(run.joined) + "/" + std::to_string(run.links));
    const CheckReport rep = verify(board, world.routed());
    require(rep.ok(), "negotiated 0.95 A plane pin passes verify cleanly: " + rep.summary());

    std::size_t u1_vias = 0;
    for (const Item& item : world.routed()) {
        if (item.kind == ItemKind::via && item.net == rail && item.shape.core[0].x < 20 * unit) ++u1_vias;
    }
    require(u1_vias >= 2, "0.95 A plane pin committed >= 2 plane vias after negotiation, saw " + std::to_string(u1_vias));
}

void exit_stub_turned_in_respects_pour_guard() {
    using namespace fixture;
    const Nm outer_cu = 35000, inner_cu = 17500;
    const Nm reg_via_pad = 650000, reg_via_drill = 300000;
    const double rail_amps = 1.6;
    const Nm need = width_for(rail_amps, inner_cu, true);
    const int rail = 0, sig = 1;

    const Nm neck_y0 = 13 * unit;
    const Nm neck_y1 = neck_y0 + need + 7 * unit / 10;

    Board board = board_of(3, true);
    board.rules.layers = {
        {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_cu, 0},
        {"In1.Cu", LayerKind::plane, rail,
         {{rail, {{2 * unit, neck_y0}, {38 * unit, neck_y0}, {38 * unit, neck_y1}, {2 * unit, neck_y1}}, 1, clearance, unit / 4}},
         {}, inner_cu, 0},
        {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_cu, 0},
    };
    board.rules.vias.front() = {"through", reg_via_pad, reg_via_drill, 0, 2};
    board.rules.pad_vias = false;
    board.nets = {{"RAIL", 0}, {"SIG", 0}};

    const Nm pad_w = 12 * unit / 10, pad_h = 4 * unit / 10, pitch = 7 * unit / 10;
    const Nm start_y = 11 * unit;
    for (int i = 0; i < 8; ++i) {
        const Nm cy = start_y + static_cast<Nm>(i) * pitch;
        const int pnet = (i == 4) ? rail : sig;
        board.fixed.push_back({ItemKind::pad, pnet, 0, 0,
                               rectangle({20 * unit - pad_w / 2, cy - pad_h / 2, 20 * unit + pad_w / 2, cy + pad_h / 2}),
                               0, "U1." + std::to_string(i + 1)});
    }
    board.fixed.push_back(pad(rail, {5 * unit, (neck_y0 + neck_y1) / 2}, "F1.1"));
    board.fixed.push_back(pad(rail, {35 * unit, (neck_y0 + neck_y1) / 2}, "D1.1"));
    board.fixed.push_back(pad(sig, {25 * unit, 11 * unit}, "J2.1"));
    board.fixed.push_back({ItemKind::keepout, no_net, 0, 0, rectangle({21 * unit, 13 * unit, 23 * unit, 15 * unit}), 0, "outer_block"});
    board.pin_current = {{"F1.1", rail_amps}, {"D1.1", -rail_amps}};
    board.validate();

    World world(board);
    RunSetup setup;
    setup.search.pitch = unit / 4;
    setup.tidy = false;
    const RunReport run = route_all(world, setup);
    require(run.inward == 0, "turned_in refuses inward via inside tight 1.6 A power pour neck");
    const CheckReport rep = verify(board, world.routed());
    require(rep.pours.empty() && world.pour_holds(rail),
            "pour width across tight 1.6 A neck is preserved without pour shortfalls: " + rep.summary());
}

void cleanup_per_net_bisect_and_post_weld_heal() {
    using namespace fixture;
    Board board = board_of(2, false);
    const int net_a = 0, net_b = 1;
    const Nm wide_r = 200000;
    board.rules.classes = {{"signal", track_width, clearance, 0}, {"wide", 2 * wide_r, clearance, 0}};
    board.nets = {{"sigA", 0}, {"sigB", 1}};
    board.fixed = {
        pad(net_a, {10 * unit, 15 * unit}, "A.1"),
        pad(net_a, {20 * unit, 15 * unit}, "A.2"),
        pad(net_a, {13 * unit, 17 * unit}, "A.3"),
        pad(net_b, {10 * unit, 22 * unit}, "B.1"),
        pad(net_b, {22 * unit, 22 * unit}, "B.2"),
    };
    board.validate();

    World world(board);
    world.add(Item{ItemKind::track, net_a, 0, 0, capsule({10 * unit, 15 * unit}, {20 * unit, 15 * unit}, track_width / 2), 0, {}, 0});
    world.add(Item{ItemKind::track, net_a, 0, 0, capsule({13 * unit, 17 * unit}, {15 * unit, 15 * unit}, track_width / 2), 0, {}, 0});
    world.add(Item{ItemKind::track, net_b, 0, 0, capsule({10 * unit, 22 * unit}, {16 * unit, 22 * unit}, wide_r), 0, {}, 0});
    world.add(Item{ItemKind::track, net_b, 0, 0, capsule({16 * unit + 60000, 22 * unit + 60000}, {22 * unit, 22 * unit + 60000}, wide_r), 0, {}, 0});
    world.add(Item{ItemKind::track, net_b, 0, 0, capsule({22 * unit, 22 * unit + 60000}, {22 * unit, 22 * unit}, wide_r), 0, {}, 0});

    RunSetup setup;
    setup.search.pitch = unit / 4;
    setup.resume = true;
    setup.tidy = false;
    const RunReport run = route_all(world, setup);
    require(run.joined == run.links, "resumed board with T-junction and butt joint stays 100% joined");
    const CheckReport rep = verify(board, world.routed());
    require(rep.ok(), "cleanup heals T-junction and butt joint cleanly: " + rep.summary());

    const std::vector<Item> routed = world.routed();
    for (const Item& it : routed) {
        if (it.kind != ItemKind::track) continue;
        require(it.shape.count >= 2 && it.shape.core[0] != it.shape.core[1], "zero-length track segments must not survive cleanup");
    }
    for (std::size_t i = 0; i < routed.size(); ++i) {
        if (routed[i].kind != ItemKind::track) continue;
        for (std::size_t end = 0; end < 2; ++end) {
            const Point ep = routed[i].shape.core[end];
            bool anchored = false;
            std::size_t deg = 0;
            for (const Item& fx : board.fixed) {
                if (fx.net == routed[i].net && fx.kind == ItemKind::pad && fx.first <= routed[i].first && routed[i].first <= fx.last &&
                    touching(disc(ep, 0), fx.shape)) {
                    anchored = true;
                }
            }
            for (std::size_t j = 0; j < routed.size(); ++j) {
                const Item& o = routed[j];
                if (o.net != routed[i].net) continue;
                if (o.kind == ItemKind::via && ep == o.shape.core[0]) anchored = true;
                if (j != i && o.kind == ItemKind::track && o.first == routed[i].first && (o.shape.core[0] == ep || o.shape.core[1] == ep)) {
                    ++deg;
                    const Point other_i = routed[i].shape.core[1 - end];
                    const Point other_j = o.shape.core[0] == ep ? o.shape.core[1] : o.shape.core[0];
                    const double dot = static_cast<double>(other_i.x - ep.x) * static_cast<double>(other_j.x - ep.x) +
                                       static_cast<double>(other_i.y - ep.y) * static_cast<double>(other_j.y - ep.y);
                    require(dot <= 0.0, "cleanup must leave 0 acute bends at track vertices");
                }
            }
            require(anchored || deg >= 2,
                    "cleanup must leave 0 dangling micro-stubs (net=" + std::to_string(routed[i].net) + " ep=" +
                        std::to_string(ep.x) + "," + std::to_string(ep.y) + " other=" +
                        std::to_string(routed[i].shape.core[1 - end].x) + "," +
                        std::to_string(routed[i].shape.core[1 - end].y) + ")");
        }
    }
}

void caged_recovery_alternate_direction() {
    using namespace fixture;
    const Nm outer_cu = 35000;
    const int target = 0, wall_w = 1, wall_e = 2;

    Board board = board_of(2, false);
    for (Layer& l : board.rules.layers) l.copper = outer_cu;
    board.rules.classes = {{"signal", track_width, clearance, 0}, {"wide", 3 * unit / 10, clearance, 0}};
    board.nets = {{"TARGET", 0}, {"WALL_W", 0}, {"WALL_E", 1}};
    board.fixed = {
        pad(target, {15 * unit, 15 * unit}, "T.1"),
        pad(target, {15 * unit, 23 * unit}, "T.2"),
        pad(wall_w, {13 * unit, 13 * unit}, "W.1"),
        pad(wall_w, {13 * unit, 17 * unit}, "W.2"),
        pad(wall_e, {19 * unit, 13 * unit}, "E.1"),
        pad(wall_e, {19 * unit, 17 * unit}, "E.2"),
        {ItemKind::keepout, no_net, 0, 0, rectangle({14 * unit, 11 * unit, 16 * unit, 14 * unit}), 0, "f_top"},
        {ItemKind::keepout, no_net, 0, 0, rectangle({14 * unit, 16 * unit, 16 * unit, 18 * unit}), 0, "f_bot"},
        {ItemKind::keepout, no_net, 1, 1, rectangle({12 * unit, 12 * unit, 16 * unit, 18 * unit}), 0, "b_west_cage"},
        {ItemKind::keepout, no_net, 0, 0, rectangle({10 * unit, 12 * unit, 12 * unit, 18 * unit}), 0, "f_west_wall"},
        {ItemKind::keepout, no_net, 0, 0, rectangle({12 * unit, 12 * unit, 14 * unit, 125 * unit / 10}), 0, "w_top_cap"},
        {ItemKind::keepout, no_net, 0, 0, rectangle({12 * unit, 175 * unit / 10, 14 * unit, 18 * unit}), 0, "w_bot_cap"},
    };
    board.validate();

    World world(board);
    world.add(Item{ItemKind::track, wall_w, 0, 0, capsule({13 * unit, 13 * unit}, {13 * unit, 17 * unit}, track_width / 2), 0, {}, 0});
    world.add(Item{ItemKind::track, wall_e, 0, 0, capsule({19 * unit, 13 * unit}, {19 * unit, 17 * unit}, 3 * unit / 20), 0, {}, 0});

    RunSetup setup;
    setup.search.pitch = unit / 4;
    setup.resume = true;
    setup.tidy = false;
    const RunReport run = route_all(world, setup);
    require(run.joined == run.links,
            "caged recovery escapes opposite direction when first wall cannot reroute: " +
                std::to_string(run.joined) + "/" + std::to_string(run.links));
    const CheckReport rep = verify(board, world.routed());
    require(rep.ok(), "caged recovery alternate-direction escape passes verify cleanly: " + rep.summary());
}

struct MultiLayerSynthPin {
    std::string ref;
    std::string pad;
    std::string net;
    std::string layer;
    double x = 0.0;
    double y = 0.0;
    double amps = 0.0;
};

std::string make_multi_layer_synth_board(const std::vector<std::string>& layers, const std::vector<std::string>& nets,
                                         const std::vector<MultiLayerSynthPin>& pins, const std::vector<SynthKeepout>& keepouts) {
    std::ostringstream out;
    out << std::fixed << std::setprecision(4);
    out << "(kicad_pcb\n\t(version 20241229)\n\t(layers\n";
    for (std::size_t idx = 0; idx < layers.size(); ++idx)
        out << "\t\t(" << (idx + 1 == layers.size() ? std::size_t{31} : idx) << " \"" << layers[idx] << "\" signal)\n";
    out << "\t\t(25 \"Edge.Cuts\" user)\n\t)\n\t(setup\n\t\t(stackup\n";
    for (std::size_t idx = 0; idx < layers.size(); ++idx) {
        out << "\t\t\t(layer \"" << layers[idx] << "\" (type \"copper\") (thickness "
            << (idx == 0 || idx + 1 == layers.size() ? "0.035" : "0.0175") << "))\n";
        if (idx + 1 < layers.size()) out << "\t\t\t(layer \"dielectric " << idx + 1 << "\" (type \"core\") (thickness 0.2))\n";
    }
    out << "\t\t)\n\t)\n\t(net 0 \"\")\n";
    for (std::size_t idx = 0; idx < nets.size(); ++idx) out << "\t(net " << (idx + 1) << " \"" << nets[idx] << "\")\n";
    out << "\t(gr_rect (start 0 0) (end 40 30) (layer \"Edge.Cuts\"))\n";
    for (const MultiLayerSynthPin& p : pins) {
        const std::size_t num = static_cast<std::size_t>(std::find(nets.begin(), nets.end(), p.net) - nets.begin()) + 1;
        out << "\t(footprint \"sample:pin\"\n\t\t(layer \"" << p.layer << "\")\n\t\t(at " << p.x << " " << p.y << ")\n\t\t(property \"Reference\" \"" << p.ref
            << "\")\n\t\t(pad \"" << p.pad << "\" smd rect (at 0 0) (size 0.8 0.8) (layers \"" << p.layer << "\") (net " << num << " \"" << p.net << "\"))\n\t)\n";
    }
    for (std::size_t idx = 0; idx < keepouts.size(); ++idx) {
        const SynthKeepout& k = keepouts[idx];
        out << "\t(zone\n\t\t(net 0)\n\t\t(net_name \"\")\n\t\t(layer \"" << k.layer << "\")\n\t\t(name \"ko_" << idx
            << "\")\n\t\t(keepout (tracks not_allowed) (vias not_allowed) (pads allowed) (copperpour not_allowed))\n"
            << "\t\t(polygon\n\t\t\t(pts (xy " << k.x0 << " " << k.y0 << ") (xy " << k.x1 << " " << k.y0 << ") (xy " << k.x1 << " " << k.y1
            << ") (xy " << k.x0 << " " << k.y1 << "))\n\t\t)\n\t)\n";
    }
    out << "\t(zone\n\t\t(net 1)\n\t\t(net_name \"GND\")\n\t\t(layer \"In1.Cu\")\n\t\t(connect_pads\n\t\t\t(clearance 0.2)\n\t\t)\n"
        << "\t\t(fill yes (thermal_gap 0.3) (thermal_bridge_width 0.3))\n"
        << "\t\t(polygon\n\t\t\t(pts (xy 0 0) (xy 40 0) (xy 40 30) (xy 0 30))\n\t\t)\n\t)\n";
    out << ")\n";
    return out.str();
}

void interior_sense_pin_pour_void_allows_off_plane_sense_via() {
    const std::vector<std::string> layers{"F.Cu", "In1.Cu", "In2.Cu", "In3.Cu", "In4.Cu", "B.Cu"};
    const std::vector<std::string> nets{"GND", "RAIL"};
    const std::vector<MultiLayerSynthPin> pins{
        {"F1", "1", "RAIL", "F.Cu", 6.0, 15.0, 2.0},
        {"L1", "1", "RAIL", "F.Cu", 34.0, 13.0, -1.0},
        {"L2", "1", "RAIL", "F.Cu", 34.0, 17.0, -1.0},
        {"U1", "2", "RAIL", "B.Cu", 20.0, 15.0, 0.0},
        {"R1", "2", "RAIL", "F.Cu", 20.0, 12.0, 0.0},
        {"Z1", "1", "GND", "F.Cu", 4.0, 26.0, 0.0},
        {"Z2", "1", "GND", "F.Cu", 36.0, 26.0, 0.0},
    };
    const std::string text = make_multi_layer_synth_board(layers, nets, pins, {});
    const schgen::JsonNode project = make_synth_project({"RAIL"});
    RunSetup setup;
    setup.search.pitch = 250000;
    setup.search.budget = 25000;
    setup.passes = 2;
    setup.orders = 1;
    setup.pad_vias = false;
    setup.references = {"GND"};
    setup.pin_current = {{"F1.1", 2.0}, {"L1.1", -1.0}, {"L2.1", -1.0}};
    setup.taps = {{"U1.2", "R1.2"}};

    Board board = board_from_pcb(schgen::sexpr_loads(text), project);
    keep_to_layers(board, setup);
    state_currents(board, setup.pin_current);
    state_references(board, setup.references);
    const World world(board);
    const PowerPlan plan = plan_power(world, 3, {1}, static_cast<Nm>(constants::power_cell.value), power_variant(0), PlanRules{200000, 300000, false});
    require(!plan.voids.empty(), "plan_power emits pour void around interior B.Cu sense pin U1.2");

    const RailPours poured = pour_rails(text, project, {"In3.Cu"}, "POWER", setup, 1, 1);
    require(poured.ample && poured.ready && poured.ready->ready(),
            "6-layer interior sense pin board pours and routes cleanly: " + poured.report);
    require(poured.board_text.find("(copperpour not_allowed)") != std::string::npos,
            "with_regions emits copperpour not_allowed keepout zone");
    require(poured.board_text.find("(tracks allowed)") != std::string::npos &&
                poured.board_text.find("(vias allowed)") != std::string::npos,
            "with_regions emits tracks allowed and vias allowed on sense void");
    require(poured.board_text.find("(name \"sense_void\")") != std::string::npos,
            "with_regions emits sense_void keepout zone name");

    const Board reloaded = board_from_pcb(schgen::sexpr_loads(poured.board_text), project);
    require(!reloaded.rules.layers[3].voids.empty(), "board_from_pcb reloads sense_void into Layer::voids");
    require(!reloaded.rules.layers[3].meets(1, {20 * fixture::unit, 15 * fixture::unit}, 200000),
            "Layer::meets returns false at interior sense pin U1.2 inside sense_void");

    std::size_t sensed_vias = 0;
    for (const Item& item : reloaded.fixed) {
        if (item.kind == ItemKind::via && item.net == 1 && item.owner == planned_sense) ++sensed_vias;
    }
    require(sensed_vias == 1, "sense track U1.2 -> R1.2 routes cleanly with 1 local via, saw " + std::to_string(sensed_vias));
}

void held_corridors_protects_single_layer_net_and_accumulates_witnesses() {
    const std::vector<std::string> layers{"F.Cu", "In1.Cu", "In2.Cu", "B.Cu"};
    const std::vector<std::string> nets{"GND", "OFF_RAIL", "PWR_MAIN", "SIG_1L"};
    const std::vector<MultiLayerSynthPin> pins{
        {"U1", "1", "OFF_RAIL", "F.Cu", 15.0, 15.0, -1.0},
        {"U1", "2", "SIG_1L", "F.Cu", 16.5, 15.0, 0.0},
        {"S1", "1", "OFF_RAIL", "F.Cu", 25.0, 15.0, 1.0},
        {"J1", "1", "SIG_1L", "F.Cu", 16.5, 22.0, 0.0},
        {"P1", "1", "PWR_MAIN", "F.Cu", 5.0, 6.0, 2.0},
        {"P2", "1", "PWR_MAIN", "F.Cu", 35.0, 6.0, -1.0},
        {"P3", "1", "PWR_MAIN", "F.Cu", 35.0, 9.0, -1.0},
        {"Z1", "1", "GND", "F.Cu", 4.0, 26.0, 0.0},
        {"Z2", "1", "GND", "F.Cu", 36.0, 26.0, 0.0},
    };
    const std::vector<SynthKeepout> keepouts{
        {"F.Cu", 15.7, 13.5, 17.3, 14.3},
        {"F.Cu", 17.3, 13.5, 18.2, 16.5},
    };
    const std::string text = make_multi_layer_synth_board(layers, nets, pins, keepouts);
    const schgen::JsonNode project = make_synth_project({"OFF_RAIL", "PWR_MAIN"});
    RunSetup setup;
    setup.search.pitch = 250000;
    setup.search.budget = 25000;
    setup.passes = 2;
    setup.orders = 1;
    setup.pad_vias = false;
    setup.references = {"GND"};
    setup.net_layers["SIG_1L"] = {"F.Cu"};
    setup.pin_current = {{"U1.1", -1.0}, {"S1.1", 1.0}, {"P1.1", 2.0}, {"P2.1", -1.0}, {"P3.1", -1.0}};

    const RailPours poured = pour_rails(text, project, {"In2.Cu"}, "POWER", setup, 1, 1);
    require(poured.ample && poured.ready && poured.ready->ready(),
            "single-layer net sharing IC with off-plane rail stays ready: " + poured.report);
    require(poured.ready->shut.empty(),
            "pour_rails leaves 0 shut pins on round 0 with proactive single-layer protection");
}

void pour_rails_moves_poured_rail_on_planned_only_sense_refusal() {
    const std::vector<std::string> layers{"F.Cu", "In1.Cu", "In2.Cu", "B.Cu"};
    const std::vector<std::string> nets{"GND", "R_SENSE"};
    const std::vector<MultiLayerSynthPin> pins{
        {"S1", "1", "R_SENSE", "F.Cu", 6.0, 15.0, 1.6},
        {"D1", "1", "R_SENSE", "F.Cu", 24.0, 15.0, -0.8},
        {"D2", "1", "R_SENSE", "F.Cu", 34.0, 15.0, -0.8},
        {"U1", "2", "R_SENSE", "B.Cu", 15.0, 15.0, 0.0},
        {"Z1", "1", "GND", "F.Cu", 4.0, 26.0, 0.0},
        {"Z2", "1", "GND", "F.Cu", 36.0, 26.0, 0.0},
    };
    const std::vector<SynthKeepout> keepouts{
        {"F.Cu", 19.0, 0.0, 20.5, 30.0},
        {"B.Cu", 13.0, 0.0, 28.0, 13.0},
        {"B.Cu", 13.0, 17.0, 28.0, 30.0},
        {"B.Cu", 26.0, 0.0, 28.0, 30.0},
    };
    const std::string text = make_multi_layer_synth_board(layers, nets, pins, keepouts);
    const schgen::JsonNode project = make_synth_project({"R_SENSE"});
    RunSetup setup;
    setup.search.pitch = 250000;
    setup.search.budget = 25000;
    setup.passes = 2;
    setup.orders = 1;
    setup.pad_vias = false;
    setup.references = {"GND"};
    setup.pin_current = {{"S1.1", 1.6}, {"D1.1", -0.8}, {"D2.1", -0.8}};
    setup.taps = {{"U1.2", "D1.1"}};

    const RailPours poured = pour_rails(text, project, {"In2.Cu"}, "POWER", setup, 1, 1);
    require(poured.report.find("R_SENSE (sweep 0)") != std::string::npos,
            "poured rail R_SENSE is moved to outer copper after planned-only sense refusal: " + poured.report);
    require(poured.ample && poured.ready && poured.ready->ready(),
            "after moving R_SENSE to outer copper, sweep 1 succeeds cleanly: " + poured.report);
}

void pour_guard_unwinds_saturated_feed_to_new_stitch_via() {
    using namespace fixture;
    const Nm inner_cu = 17500, least = unit / 4;
    const Nm coarse = static_cast<Nm>(constants::current_cell.value);
    const Nm reg_via_pad = 65 * unit / 100, reg_via_drill = 3 * unit / 10;
    const double rail_amps = 1.0;
    const Nm need_nm = width_for(rail_amps, inner_cu, true);
    const std::size_t need_cells = static_cast<std::size_t>((need_nm + coarse - 1) / coarse);
    const int rail = 0, sig = 1;

    const Nm neck_y0 = 14 * unit;
    const Nm neck_y1 = neck_y0 + static_cast<Nm>(need_cells + 2) * coarse;
    const Nm mid_y = neck_y0 + static_cast<Nm>((need_cells + 2) / 2) * coarse;
    const Nm pocket_y0 = neck_y0 - coarse;
    const Nm pocket_y1 = neck_y1 + coarse;
    const Nm slot_thick = 5 * coarse;
    const Nm outer_y0 = pocket_y0 - slot_thick;
    const Nm outer_y1 = pocket_y1 + slot_thick;
    const Point old_feed_pt{5 * unit, mid_y};
    const Point stitch_pt{75 * unit / 10, outer_y0 - 7 * coarse};
    const Point probe_pt{75 * unit / 10, mid_y};
    const Point draw_pt{35 * unit, mid_y};

    Board board = board_of(3, true);
    board.rules.vias.front() = {"through", reg_via_pad, reg_via_drill, 0, 2};
    Layer& plane = board.rules.layers[plane_layer];
    plane = Layer{"plane", LayerKind::plane, rail};
    plane.copper = inner_cu;
    plane.regions = {
        Region{rail,
               {{2 * unit, 8 * unit},
                {20 * unit, 8 * unit},
                {20 * unit, neck_y0},
                {38 * unit, neck_y0},
                {38 * unit, neck_y1},
                {20 * unit, neck_y1},
                {20 * unit, 22 * unit},
                {2 * unit, 22 * unit},
                {2 * unit, outer_y1},
                {8 * unit, outer_y1},
                {8 * unit, pocket_y1},
                {4 * unit, pocket_y1},
                {4 * unit, pocket_y0},
                {8 * unit, pocket_y0},
                {8 * unit, outer_y0},
                {2 * unit, outer_y0}},
               1, clearance, least}
    };
    board.fixed = {
        pad(rail, old_feed_pt, "F.1", 0, 0),
        pad(rail, draw_pt, "D.1", 0, 0),
        {ItemKind::track, rail, 0, 0, capsule(old_feed_pt, stitch_pt, track_width / 2), 0, "F.1"},
        via(board, rail, old_feed_pt),
        via(board, rail, draw_pt),
    };
    board.pin_current = {{"F.1", rail_amps}, {"D.1", -rail_amps}};
    board.validate();

    World world(board);
    PourGuard pg(world, {plane_layer}, true);
    pg.verify_caches(true);

    const Item foreign_probe = via(board, sig, probe_pt);
    const Item bottleneck_probe = via(board, sig, {28 * unit, mid_y});
    require(pg.holds(rail), "saturated pour with downstream bottleneck holds initial flow == need");
    require(!pg.admits(bottleneck_probe), "bottleneck probe fails when downstream flow == need");
    require(!pg.admits(foreign_probe),
            "before adding stitch via, foreign via at pocket mouth cutting paths with begin > 0 is rejected");

    const Item stitch_via = via(board, rail, stitch_pt);
    world.add(stitch_via);
    require(pg.holds(rail), "after reland with new stitch via, pour still holds");
    require(pg.admits(foreign_probe),
            "after reland adds same-net stitch via to saturated feed pin, PourGuard::admits unwinds begin > 0 paths to stitch via and admits foreign via");
}

Board make_global_parity_board() {
    using namespace fixture;
    const Nm outer_cu = 35000, inner_cu = 17500, core = 100000, bulk_gap = 500000;
    const Nm void_x0 = 231 * unit / 10, void_x1 = 357 * unit / 10;
    const int rail_a = 4, gnd = 5, wall_net = 6;
    Board board = board_of(4, false);
    board.outline = {0, 0, 60 * unit, 40 * unit};
    board.nets = {
        {"WIDE", 0, false}, {"BOUND", 0, true}, {"VOID_OK", 0, true}, {"WIDE_BOUND", 0, true},
        {"RAIL_A", 0, false}, {"GND", 0, false}, {"WALL", 0, false},
    };
    board.references = {gnd};
    board.rules.layers = {
        {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_cu, core},
        {"In1.Cu", LayerKind::plane, rail_a,
         {{rail_a, {{unit, unit}, {59 * unit, unit}, {59 * unit, 39 * unit}, {unit, 39 * unit}}, 0, clearance, track_width, 0}},
         {{void_x0, unit, void_x1, 27 * unit}}, inner_cu, bulk_gap},
        {"In2.Cu", LayerKind::plane, gnd,
         {{gnd, {{0, 0}, {60 * unit, 0}, {60 * unit, 40 * unit}, {0, 40 * unit}}, 0, clearance, track_width, 0}},
         {}, inner_cu, core},
        {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_cu, 0},
    };
    board.fixed = {
        pad(0, {6 * unit, 32 * unit}, "W.1", 0, 0), pad(0, {54 * unit, 32 * unit}, "W.2", 0, 0),
        pad(0, {30 * unit, 35 * unit}, "W.3", 0, 0), pad(0, {44 * unit, 36 * unit}, "W.4", 0, 0),
        pad(1, {6 * unit, 10 * unit}, "B.1", 0, 0), pad(1, {54 * unit, 10 * unit}, "B.2", 0, 0),
        pad(1, {54 * unit, 14 * unit}, "B.3", 0, 0),
        pad(2, {6 * unit, 14 * unit}, "V.1", 0, 0), pad(2, {30 * unit, 14 * unit}, "V.2", 0, 0),
        pad(2, {54 * unit, 14 * unit}, "V.3", 0, 0),
        pad(3, {6 * unit, 18 * unit}, "WB.1", 0, 0), pad(3, {54 * unit, 18 * unit}, "WB.2", 0, 0),
        pad(3, {46 * unit, 20 * unit}, "WB.3", 0, 0),
    };
    for (Nm y = 28 * unit; y <= 39 * unit; y += wall_step)
        if (y < 32 * unit || y > 33 * unit)
            board.fixed.push_back(pad(wall_net, {20 * unit, y}, "FW." + std::to_string(y / wall_step), 0, 0));
    board.validate();
    return board;
}

void global_plan_wide_multivia_bound_and_void_parity() {
    using namespace fixture;
    const Board board = make_global_parity_board();
    const World world(board);
    const std::vector<GlobalNet> nets{
        {0, false, {{{6 * unit, 32 * unit}, 0, 0}, {{54 * unit, 32 * unit}, 0, 0}, {{30 * unit, 35 * unit}, 0, 0}, {{44 * unit, 36 * unit}, 0, 0}}, 3 * track_width, 2 * clearance, 3, false},
        {1, false, {{{6 * unit, 10 * unit}, 0, 0}, {{54 * unit, 10 * unit}, 0, 0}, {{54 * unit, 14 * unit}, 0, 0}}, track_width, clearance, 1, true},
        {2, false, {{{6 * unit, 14 * unit}, 0, 0}, {{30 * unit, 14 * unit}, 0, 0}, {{54 * unit, 14 * unit}, 0, 0}}, track_width, clearance, 1, true},
        {3, false, {{{6 * unit, 18 * unit}, 0, 0}, {{54 * unit, 18 * unit}, 0, 0}, {{46 * unit, 20 * unit}, 0, 0}}, 2 * track_width, clearance, 2, true},
    };
    GlobalPlan seq_plan;
    {
        schgen::ScopedThreadBudget one(1);
        seq_plan = plan_global(world, nets, via_length);
    }
    GlobalPlan par_plan;
    {
        schgen::ScopedThreadBudget four(4);
        par_plan = plan_global(world, nets, via_length);
    }
    require(seq_plan.report.text == par_plan.report.text, "parallel global measure matches single-threaded report text identically");
    require(seq_plan.report.overuse == par_plan.report.overuse, "parallel global measure matches single-threaded overuse history identically");
    require(seq_plan.report.vias == par_plan.report.vias, "parallel global measure matches single-threaded via count identically");
    require(seq_plan.guide.nodes == par_plan.guide.nodes, "parallel global measure matches single-threaded guide nodes identically");
    for (const GlobalNet& net : nets)
        for (const GlobalPin& pin : net.pins)
            require(par_plan.guide.holds(net.net, pin.at, 0), "global plan holds every pin for wide, multi-via, bound, and void nets");
    const Point bound_void_pt{30 * unit, 10 * unit};
    require(!par_plan.guide.holds(1, bound_void_pt, 0) && par_plan.guide.holds(1, bound_void_pt, 3),
            "bound net detours onto solid-reference B.Cu instead of crossing unowned plane void on F.Cu");
    require(par_plan.guide.holds(2, {26 * unit, 14 * unit}, 0) && par_plan.guide.holds(2, {34 * unit, 14 * unit}, 0),
            "bound net owning pad inside plane void stays on F.Cu across its void");
    const Point wide_void_pt{30 * unit, 18 * unit};
    require(!par_plan.guide.holds(3, wide_void_pt, 0) && par_plan.guide.holds(3, wide_void_pt, 3),
            "wide multi-via bound net detours onto solid-reference B.Cu across unowned plane void");
}

void plane_grid_concurrent_region_and_cell_uniform_stress() {
    using namespace fixture;
    Layer plane{"In1.Cu", LayerKind::plane, 0};
    plane.regions = {
        {0, {{2 * unit, 2 * unit}, {20 * unit, 2 * unit}, {24 * unit, 28 * unit}, {2 * unit, 28 * unit}}, 0},
        {1, {{20 * unit, 2 * unit}, {38 * unit, 2 * unit}, {38 * unit, 28 * unit}, {24 * unit, 28 * unit}}, 0},
        {2, {{10 * unit, 10 * unit}, {26 * unit, 10 * unit}, {26 * unit, 18 * unit}, {10 * unit, 18 * unit}}, 2},
    };
    const PlaneGrid ref(plane, outline);
    std::vector<Point> pts;
    for (Nm y = unit; y < outline.y1; y += unit / 2)
        for (Nm x = unit; x < outline.x1; x += unit / 2) pts.push_back({x, y});
    std::vector<std::optional<std::size_t>> ref_regions;
    ref_regions.reserve(pts.size());
    for (const Point& pt : pts) ref_regions.push_back(ref.region_at(plane, pt));
    const Nm cols = ref.columns(), rows = ref.rows();
    std::vector<std::pair<bool, std::int32_t>> ref_cells;
    ref_cells.reserve(static_cast<std::size_t>(cols * rows));
    for (Nm r = 0; r < rows; ++r)
        for (Nm c = 0; c < cols; ++c) {
            std::int32_t rid = 0;
            const bool ok = ref.cell_uniform(plane, c, r, rid);
            ref_cells.emplace_back(ok, rid);
        }
    constexpr std::size_t threads = 8, rounds = 4;
    for (std::size_t round = 0; round < rounds; ++round) {
        const PlaneGrid shared(plane, outline);
        std::atomic<std::size_t> ready{0};
        std::vector<std::future<bool>> futures;
        futures.reserve(threads);
        for (std::size_t t = 0; t < threads; ++t) {
            futures.push_back(std::async(std::launch::async, [&, t]() {
                ready.fetch_add(1, std::memory_order_acq_rel);
                while (ready.load(std::memory_order_acquire) < threads) {}
                const std::size_t total_pts = pts.size();
                for (std::size_t k = 0; k < total_pts; ++k) {
                    const std::size_t idx = (t % 2 == 0) ? ((k + t * 17) % total_pts) : (total_pts - 1 - ((k + t * 13) % total_pts));
                    if (shared.region_at(plane, pts[idx]) != ref_regions[idx]) return false;
                }
                const std::size_t total_cells = ref_cells.size();
                for (std::size_t k = 0; k < total_cells; ++k) {
                    const std::size_t idx = (t % 2 == 0) ? ((k + t * 19) % total_cells) : (total_cells - 1 - ((k + t * 11) % total_cells));
                    std::int32_t rid = 0;
                    const bool ok = shared.cell_uniform(plane, static_cast<Nm>(idx % static_cast<std::size_t>(cols)),
                                                        static_cast<Nm>(idx / static_cast<std::size_t>(cols)), rid);
                    if (ok != ref_cells[idx].first || rid != ref_cells[idx].second) return false;
                }
                return true;
            }));
        }
        for (std::future<bool>& fut : futures)
            require(fut.get(), "concurrent PlaneGrid::region_at and cell_uniform match sequential reference exactly");
        PlaneGrid copied = shared;
        for (std::size_t i = 0; i < pts.size(); ++i)
            require(copied.region_at(plane, pts[i]) == ref_regions[i], "copied PlaneGrid preserves populated AtomicCell regions");
    }
}

}

int main() {
    try {
        crowded_nets_spread();
        plane_pins_take_a_via_site();
        search_follows_the_planned_way();
        micro_pinch_bridges_moat_to_spacious_donor();
        rectangular_pth_drill_center_clearance();
        branch_amps_peels_pad_grazing_ears();
        split_plane_neck_rejects_severing_foreign_via();
        non_bound_signal_prefers_solid_plane_in_global_plan();
        pour_guard_protects_multipin_part_draw_beside_larger_sink();
        pour_guard_protects_low_current_pour_connectivity();
        pour_guard_admits_group_evaluates_joint_multi_via_gang();
        exact_gang_search_and_vip_inset();
        tap_pad_exterior_clipping();
        one_sided_tap_pad_moat();
        widen_necked_path_preserves_narrow_tap_pad();
        rectangular_gang_rotated_orientation();
        star_branch_fallback_and_capable_goals();
        pour_guard_forget_invalidates_far_reroute_and_tight_pours();
        pour_guard_admits_group_caches_fast_paths_soundly();
        pour_guard_digest_cuts_and_monotonicity_contracts();
        board_gap_holds_void_cache_contracts();
        flat_find_path_to_single_layer_and_exhausted_guard();
        wide_power_rail_keeps_coarse_pitch_under_narrowest();
        sparse_spine_lazy_via_deferral_routes_across_wall();
        plane_box_uniform_matches_ground_under();
        checked_narrowest_falls_back_when_coarse_exhausts();
        pour_guard_s_reachable_skip_matches_fresh_guard();
        world_pours_hold_added_contracts();
        world_split_pours_admit_fast_path_contracts();
        moved_to_tracks_prefers_narrow_sufficient_pinch_donor();
        pour_rails_candidate_rollback_and_best_sweep();
        small_pad_escape_uses_carry_width_spokes_and_vip_center();
        plane_island_daisy_chain_multi_via();
        negotiation_heavy_plane_pin_multi_via();
        exit_stub_turned_in_respects_pour_guard();
        cleanup_per_net_bisect_and_post_weld_heal();
        caged_recovery_alternate_direction();
        interior_sense_pin_pour_void_allows_off_plane_sense_via();
        held_corridors_protects_single_layer_net_and_accumulates_witnesses();
        pour_rails_moves_poured_rail_on_planned_only_sense_refusal();
        pour_guard_unwinds_saturated_feed_to_new_stitch_via();
        global_plan_wide_multivia_bound_and_void_parity();
        plane_grid_concurrent_region_and_cell_uniform_stress();
        std::cout << "route global contracts: " << checks << " checks passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
