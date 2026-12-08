#include "schgen/route_board.hpp"
#include "schgen/route_global.hpp"
#include "schgen/route_search.hpp"

#include <algorithm>
#include <iostream>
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

}

int main() {
    try {
        crowded_nets_spread();
        plane_pins_take_a_via_site();
        search_follows_the_planned_way();
        std::cout << "route global contracts: " << checks << " checks passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
