#include "schgen/json.hpp"
#include "schgen/route_ampacity.hpp"
#include "schgen/route_board.hpp"
#include "schgen/route_bridge.hpp"
#include "schgen/route_check.hpp"
#include "schgen/route_escape.hpp"
#include "schgen/route_guard.hpp"
#include "schgen/route_meander.hpp"
#include "schgen/route_pair.hpp"
#include "schgen/route_power.hpp"
#include "schgen/route_ready.hpp"
#include "schgen/route_run.hpp"
#include "schgen/sexpr.hpp"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace schgen::route;

namespace fixture {
constexpr Nm unit = 1000000;
constexpr Nm track_width = unit / 10;
constexpr Nm clearance = unit / 10;
constexpr Nm power_width = 4 * unit / 10;
constexpr Nm power_clear = 3 * unit / 20;
constexpr Nm pair_width = 3 * unit / 20;
constexpr Nm pair_gap = 3 * unit / 20;
constexpr Nm pair_skew = unit / 2;
constexpr Nm via_pad = 9 * unit / 20;
constexpr Nm via_drill = 3 * unit / 10;
constexpr Nm edge_clear = 3 * unit / 10;
constexpr Nm hole_clear = 2 * unit / 10;
constexpr Nm hole_space = 2 * unit / 10;
constexpr Nm least_track = 9 * unit / 100;
constexpr Nm outer_copper = 35000;
constexpr Nm inner_copper = 17500;
constexpr Nm core_gap = 100000;
constexpr Nm df40_pitch = 4 * unit / 10;
constexpr Nm df40_pad_w = 2 * unit / 10;
constexpr Nm df40_pad_h = 8 * unit / 10;
constexpr Nm pad_half = 25 * unit / 100;
constexpr Nm heavy_pad_half = 2 * unit;
constexpr Nm sense_pad_half = 2 * unit / 10;
constexpr Nm board_w = 24 * unit;
constexpr Nm board_h = 16 * unit;
constexpr Nm conn_x0 = 4 * unit;
constexpr Nm conn_y = 4 * unit;
constexpr Nm dest_x0 = 3 * unit;
constexpr Nm dest_step = 2 * unit;
constexpr Nm dest_y = 13 * unit;
constexpr Nm guard_inset = unit;
constexpr Nm power_x0 = 4 * unit;
constexpr Nm power_x1 = 18 * unit;
constexpr Nm power_y = 8 * unit;
constexpr Nm sense_y = 11 * unit;
constexpr Nm via_dy = 6 * unit / 10;
constexpr Nm branch_src_x = 4 * unit;
constexpr Nm branch_dst_x = 18 * unit;
constexpr Nm branch_y0 = 5 * unit;
constexpr Nm branch_y1 = 11 * unit;
constexpr Nm branch_mid_y = 8 * unit;
constexpr Nm pair_x0 = 4 * unit;
constexpr Nm pair_x1 = 18 * unit;
constexpr Nm pair_y_p = 7 * unit;
constexpr Nm pair_y_n = 7 * unit + unit;
constexpr Nm wall_x = 11 * unit;
constexpr Nm wall_y0 = 2 * unit;
constexpr Nm wall_y1 = 14 * unit;
constexpr Nm wall_step = 5 * unit / 10;
constexpr Nm sig_y0 = 5 * unit;
constexpr Nm sig_y1 = 11 * unit;
constexpr Nm gap_one_y = 6 * unit;
constexpr Nm gap_two_y = 10 * unit;
constexpr Nm gap_half = 3 * unit / 10;
constexpr Nm cascade_x0 = 4 * unit;
constexpr Nm cascade_x1 = 18 * unit;
constexpr Nm cascade_b_x0 = 7 * unit;
constexpr Nm cascade_b_x1 = 15 * unit;
constexpr Nm cascade_c_x0 = 6 * unit;
constexpr Nm cascade_c_x1 = 16 * unit;
constexpr Nm cascade_y_off = 5 * unit / 10;
constexpr std::size_t cascade_nets = 3;
constexpr std::size_t df40_pins = 8;
constexpr std::size_t four_layers = 4;
constexpr std::size_t pwr_layer = 3;
constexpr std::size_t bot_layer = 5;
constexpr double heavy_amps = 1.5;
constexpr double branch_total = 1.5;
constexpr double branch_half = 0.75;
constexpr double kelvin_amps = 2.0;
constexpr std::size_t kelvin_vias = 3;
constexpr Nm search_pitch = 100000;
constexpr Nm df40c_pad_w = 23 * unit / 100;
constexpr Nm df40c_pad_h = 66 * unit / 100;
constexpr Nm qfn_oval_w = 28 * unit / 100;
constexpr Nm qfn_oval_h = 80 * unit / 100;
constexpr Nm r0402_pad_w = 80 * unit / 100;
constexpr Nm r0402_pad_h = 95 * unit / 100;
constexpr Nm r0402_corner = unit / 10;
constexpr Nm r0402_edge_shift = 3 * unit / 10;
constexpr Nm snap_off_x = 16 * unit / 100;
constexpr Nm snap_off_y = 12 * unit / 100;
constexpr Nm chamber_left_x = 13 * unit;
constexpr Nm chamber_right_x = 17 * unit;
constexpr Nm chamber_mid_x = 15 * unit;
constexpr Nm chamber_top_y = 3 * unit;
constexpr Nm chamber_bot_y = 9 * unit;
constexpr Nm track_row_y = 6 * unit;
constexpr Nm via_one_x = 8 * unit;
constexpr Nm via_two_x = 10 * unit;
constexpr Nm pad_mid_x = 12 * unit;
constexpr Nm overhang_x = 7 * unit;
constexpr Nm jog_x = 6 * unit;
constexpr Nm jog_y = 4 * unit;
constexpr Nm dup_end_x = 9 * unit;
constexpr Nm acute_tip_x = 11 * unit;
constexpr Nm acute_back_x = 10 * unit;
constexpr Nm acute_mid_y = 5 * unit;
constexpr Nm ic_pitch = 5 * unit / 10;
constexpr Nm ic_pad_w = 25 * unit / 100;
constexpr Nm ic_pad_h = 70 * unit / 100;
constexpr Nm ic_row_y = 6 * unit;
constexpr Nm ic_back_y = 2 * unit;
constexpr Nm ic_dst_y_p = 75 * unit / 10;
constexpr Nm ic_dst_y_n = 8 * unit;
constexpr Nm ic_barrier_y = 11 * unit;
constexpr Nm split_pair_y1 = 4 * unit;
constexpr Nm split_pair_y2 = 10 * unit;
constexpr Nm split_agg_y = 3 * unit;
constexpr std::size_t yield_gpios = 3;
constexpr std::size_t ic_row_pins = 8;
constexpr Nm butt_x1 = 9 * unit;
constexpr Nm butt_x2 = 11 * unit;
constexpr Nm butt_x3 = 13 * unit;
constexpr Nm butt_x4 = 16 * unit;
constexpr Nm butt_y = 5 * unit;
constexpr Nm butt_col_gap = 95 * unit / 1000;
constexpr Nm butt_lat_dx = 90 * unit / 1000;
constexpr Nm butt_lat_dy = 30 * unit / 1000;
constexpr Nm clean_y0 = 10 * unit;
constexpr Nm clean_y1 = 11 * unit;
constexpr Nm clean_y2 = 12 * unit;
constexpr Nm tri_x = 7 * unit;
constexpr Nm tri_step = 30 * unit / 1000;
constexpr Nm tri_pad_x = 10 * unit;
constexpr Nm tri_branch_x = 11 * unit;
constexpr Nm tri_branch_y = 7 * unit;
constexpr Nm tri_dst_x = 14 * unit;
constexpr Nm tri_dst_y = 10 * unit;
constexpr Nm narrow_drop_w = 2 * unit / 10;
constexpr Nm wide_cluster_w = 6 * unit / 10;
constexpr Nm wide_gap_x = 992 * unit / 100;
constexpr Nm wide_pin_y2 = 92 * unit / 10;
constexpr Nm wide_graze_y = 846 * unit / 100;
constexpr Nm wide_graze_x0 = 6 * unit;
constexpr Nm wide_spear_x = 115 * unit / 10;
constexpr Nm wide_turn_x = 11 * unit;
constexpr Nm wide_turn_y = 87 * unit / 10;
constexpr Nm wide_dst_y = 86 * unit / 10;
constexpr Nm wide_dst_x = 16 * unit;
constexpr Nm via_off_52 = 52 * unit / 1000;
constexpr Nm via_off_40 = 40 * unit / 1000;
constexpr Nm narrow_vip_w = 532 * unit / 1000;
constexpr Nm narrow_vip_h = 900 * unit / 1000;
constexpr Nm wide_board_w = 30 * unit;
constexpr Nm bridge_x0 = 6 * unit;
constexpr Nm bridge_back_x = 5 * unit;
constexpr Nm bridge_y0 = 6 * unit;
constexpr Nm bridge_y1 = 7 * unit;
constexpr Nm bridge_y2 = 8 * unit;
constexpr Nm bridge_y3 = 9 * unit;
constexpr Nm pwr_cluster_x = 6 * unit;
constexpr Nm pwr_cap_x = 9 * unit;
constexpr Nm pwr_cap_gnd_y = 10 * unit;
constexpr Nm pwr_pad_half = unit;
constexpr Nm cap_pad_half = 4 * unit / 10;
constexpr double bulk_amps = 2.0;
constexpr double bulk_sink_amps = 1.0;
constexpr double small_amps = 0.2;
constexpr Nm vor_src_x = 4 * unit;
constexpr Nm vor_dst_x = 20 * unit;
constexpr Nm vor_dst_y0 = 4 * unit;
constexpr Nm vor_dst_y1 = 12 * unit;
constexpr Nm vor_small_x0 = 11 * unit;
constexpr Nm vor_small_x1 = 15 * unit;
constexpr Nm hs_x0 = 4 * unit;
constexpr Nm hs_x1 = 12 * unit;
constexpr Nm hs_x2 = 15 * unit;
constexpr Nm hs_x3 = 21 * unit;
constexpr Nm hs_y_top = 4 * unit;
constexpr Nm hs_y_bot = 13 * unit;
constexpr Nm skew_mid_x = 15 * unit;
constexpr Nm skew_far_x = 26 * unit;
constexpr Nm skew_stagger = 8 * unit / 10;
constexpr std::uint64_t fuzz_seed = 1010103;
constexpr std::size_t fuzz_cases = 240;
constexpr Nm fuzz_span = 20 * unit;
constexpr Nm fuzz_wide_len = 6 * unit;
constexpr Nm fuzz_reach_sm = 100000;
constexpr Nm fuzz_reach_lg = 500000;
constexpr Nm grid_step = 2 * unit;
}

int checks = 0;

void require(bool condition, const std::string& what) {
    ++checks;
    if (!condition) throw std::runtime_error("route fast contract failed: " + what);
}

std::string fault_summary(const CheckReport& report) {
    std::string out;
    const auto add = [&](const char* kind, const std::vector<std::string>& rows) {
        for (const std::string& row : rows) out += std::string(kind) + ": " + row + "; ";
    };
    add("open", report.opens);
    add("short", report.shorts);
    add("clearance", report.clearances);
    add("hole", report.holes);
    add("edge", report.edges);
    add("keepout", report.keepouts);
    add("stray", report.strays);
    add("split", report.splits);
    add("starved", report.starved);
    add("tap", report.taps);
    add("pour", report.pours);
    if (!report.capped) add("padded", report.padded);
    return out;
}

Board make_six_layer_board(int gnd_net, int pwr_net) {
    using namespace fixture;
    Board board;
    board.outline = {0, 0, board_w, board_h};
    board.rules.layers = {
        {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, core_gap},
        {"In1.Cu", LayerKind::plane, gnd_net, {}, {}, inner_copper, core_gap},
        {"In2.Cu", LayerKind::signal, no_net, {}, {}, inner_copper, core_gap},
        {"In3.Cu", LayerKind::plane, pwr_net, {}, {}, inner_copper, core_gap},
        {"In4.Cu", LayerKind::plane, gnd_net, {}, {}, inner_copper, core_gap},
        {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, 0},
    };
    board.rules.classes = {
        {"Default", track_width, clearance, 0},
        {"POWER", power_width, power_clear, 0},
        {"DIFF", pair_width, clearance, 0, pair_width, pair_gap},
    };
    board.rules.vias = {{"through", via_pad, via_drill, 0, bot_layer}};
    board.rules.edge_clearance = edge_clear;
    board.rules.hole_clearance = hole_clear;
    board.rules.hole_spacing = hole_space;
    board.rules.least_track = least_track;
    board.rules.pad_vias = true;
    board.references = {gnd_net};
    return board;
}

Item rect_pad(int net, Point at, Nm half_w, Nm half_h, const std::string& owner, std::size_t layer = 0) {
    return {ItemKind::pad, net, layer, layer, rectangle({at.x - half_w, at.y - half_h, at.x + half_w, at.y + half_h}), 0, owner};
}

void df40_pitch_escape() {
    using namespace fixture;
    const int gnd = static_cast<int>(df40_pins);
    Board board = make_six_layer_board(gnd, no_net);
    board.rules.layers[pwr_layer].kind = LayerKind::signal;
    board.rules.layers[pwr_layer].plane_net = no_net;
    for (std::size_t i = 0; i < df40_pins; ++i) board.nets.push_back({"SIG_" + std::to_string(i), 0});
    board.nets.push_back({"GND", 1});
    for (std::size_t i = 0; i < df40_pins; ++i) {
        const Nm cx = conn_x0 + static_cast<Nm>(i) * df40_pitch;
        const Nm dx = dest_x0 + static_cast<Nm>(i) * dest_step;
        board.fixed.push_back(rect_pad(static_cast<int>(i), {cx, conn_y}, df40_pad_w / 2, df40_pad_h / 2, "J1." + std::to_string(i + 1), 0));
        board.fixed.push_back(rect_pad(static_cast<int>(i), {dx, dest_y}, pad_half, pad_half, "U1." + std::to_string(i + 1), i % 2 == 0 ? 0 : bot_layer));
    }
    board.validate();
    World world(board);
    RunSetup setup;
    setup.search.pitch = search_pitch;
    const RunReport run = route_all(world, setup);
    require(run.joined == run.links && run.links == df40_pins, "all 8 DF40 0.4 mm pitch nets must escape and connect: " + std::to_string(run.joined) + "/" + std::to_string(run.links));
    const CheckReport check = verify(board, world.routed());
    require(fault_summary(check).empty(), "DF40 escape must pass route-check cleanly: " + fault_summary(check));
}

void kelvin_sense_multi_via_tally() {
    using namespace fixture;
    const int gnd = 0, pwr = 1;
    Board board = make_six_layer_board(gnd, pwr);
    board.nets = {{"GND", 1}, {"VIN", 1}};
    board.rules.layers[pwr_layer].regions = {Region{pwr, {{guard_inset, guard_inset}, {board_w - guard_inset, guard_inset}, {board_w - guard_inset, board_h - guard_inset}, {guard_inset, board_h - guard_inset}}, 1, power_clear, power_width}};
    board.fixed.push_back(rect_pad(pwr, {power_x0, power_y}, heavy_pad_half, heavy_pad_half, "J1.1", 0));
    board.fixed.push_back(rect_pad(pwr, {power_x1, power_y}, heavy_pad_half, heavy_pad_half, "Q1.2", 0));
    board.fixed.push_back(rect_pad(pwr, {power_x1, sense_y}, sense_pad_half, sense_pad_half, "U1.2", 0));
    board.pin_current["J1.1"] = kelvin_amps;
    board.pin_current["Q1.2"] = -kelvin_amps;
    board.pin_current["U1.2"] = 0;
    board.taps["U1.2"] = "Q1.2";
    board.validate();
    std::vector<Item> routed;
    for (std::size_t i = 0; i < kelvin_vias; ++i) {
        const Nm dy = static_cast<Nm>(i) * via_dy - via_dy;
        routed.push_back(via(board, pwr, {power_x0, power_y + dy}));
        routed.push_back(via(board, pwr, {power_x1, power_y + dy}));
    }
    Item sense_track{ItemKind::track, pwr, 0, 0, capsule({power_x1, sense_y}, {power_x1, power_y}, track_width / 2), 0, "U1.2", 0, true};
    routed.push_back(sense_track);
    const CheckReport check = verify(board, routed);
    require(check.starved.empty(), "Kelvin sense tap landing on 3-via power pad must not hide power vias from via tally: " + fault_summary(check));
    require(check.taps.empty(), "Kelvin sense tap must satisfy tap check: " + fault_summary(check));
    require(fault_summary(check).empty(), "Kelvin sense multi-via board must pass route-check: " + fault_summary(check));
}

void bulk_plane_and_pour_guard() {
    using namespace fixture;
    const int gnd = 0, pwr = 1, sig0 = 2, sig1 = 3;
    Board board = make_six_layer_board(gnd, pwr);
    board.nets = {{"GND", 1}, {"V3V3", 1}, {"SIG0", 0}, {"SIG1", 0}};
    board.rules.layers[pwr_layer].regions = {Region{pwr, {{guard_inset, guard_inset}, {board_w - guard_inset, guard_inset}, {board_w - guard_inset, board_h - guard_inset}, {guard_inset, board_h - guard_inset}}, 1, power_clear, power_width}};
    board.fixed.push_back(rect_pad(pwr, {power_x0, power_y}, heavy_pad_half, heavy_pad_half, "U1.1", 0));
    board.fixed.push_back(rect_pad(pwr, {power_x1, power_y}, heavy_pad_half, heavy_pad_half, "U2.1", 0));
    board.fixed.push_back(rect_pad(sig0, {power_x0, sig_y0}, pad_half, pad_half, "U3.1", 0));
    board.fixed.push_back(rect_pad(sig0, {power_x1, sig_y0}, pad_half, pad_half, "U4.1", bot_layer));
    board.fixed.push_back(rect_pad(sig1, {power_x0, sig_y1}, pad_half, pad_half, "U5.1", 0));
    board.fixed.push_back(rect_pad(sig1, {power_x1, sig_y1}, pad_half, pad_half, "U6.1", bot_layer));
    board.pin_current["U1.1"] = heavy_amps;
    board.pin_current["U2.1"] = -heavy_amps;
    board.validate();
    World world(board);
    world.verify_guard();
    RunSetup setup;
    setup.search.pitch = search_pitch;
    const RunReport run = route_all(world, setup);
    require(run.joined == run.links, "bulk plane with signal vias must route completely with PourGuard verify_caches enabled");
    const CheckReport check = verify(board, world.routed());
    require(fault_summary(check).empty(), "bulk plane with signal vias must pass route-check cleanly: " + fault_summary(check));
}

void heavy_off_plane_branch_ampacity() {
    using namespace fixture;
    const int gnd = 0, rail = 1;
    Board board = make_six_layer_board(gnd, no_net);
    board.rules.layers[pwr_layer].kind = LayerKind::signal;
    board.rules.layers[pwr_layer].plane_net = no_net;
    board.nets = {{"GND", 1}, {"V_LOCAL", 1}};
    board.fixed.push_back(rect_pad(rail, {branch_src_x, branch_mid_y}, heavy_pad_half, heavy_pad_half, "U1.1", 0));
    board.fixed.push_back(rect_pad(rail, {branch_dst_x, branch_y0}, heavy_pad_half, heavy_pad_half, "U2.1", 0));
    board.fixed.push_back(rect_pad(rail, {branch_dst_x, branch_y1}, heavy_pad_half, heavy_pad_half, "U3.1", 0));
    board.pin_current["U1.1"] = branch_total;
    board.pin_current["U2.1"] = -branch_half;
    board.pin_current["U3.1"] = -branch_half;
    board.validate();
    World world(board);
    RunSetup setup;
    setup.search.pitch = search_pitch;
    const RunReport run = route_all(world, setup);
    require(run.joined == run.links, "heavy off-plane multi-branch rail must connect all pins");
    const CheckReport check = verify(board, world.routed());
    require(check.starved.empty(), "heavy off-plane multi-branch rail must meet IPC-2221 ampacity: " + fault_summary(check));
    require(fault_summary(check).empty(), "heavy off-plane rail must pass route-check cleanly: " + fault_summary(check));
}

void coupled_diff_pair_and_return_vias() {
    using namespace fixture;
    const int gnd = 0, pos = 1, neg = 2;
    Board board;
    board.outline = {0, 0, board_w, board_h};
    board.rules.layers = {
        {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, core_gap},
        {"In1.Cu", LayerKind::plane, gnd, {}, {}, inner_copper, core_gap},
        {"In2.Cu", LayerKind::plane, gnd, {}, {}, inner_copper, core_gap},
        {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, 0},
    };
    board.rules.classes = {
        {"Default", track_width, clearance, 0},
        {"POWER", power_width, power_clear, 0},
        {"DIFF", pair_width, clearance, 0, pair_width, pair_gap},
    };
    board.rules.vias = {{"through", via_pad, via_drill, 0, four_layers - 1}};
    board.rules.edge_clearance = edge_clear;
    board.rules.hole_clearance = hole_clear;
    board.rules.hole_spacing = hole_space;
    board.rules.least_track = least_track;
    board.rules.pad_vias = true;
    board.references = {gnd};
    board.nets = {{"GND", 1}, {"USB_DP", 2}, {"USB_DN", 2}, {"WALL", 0}};
    board.pairs.insert({pos, neg});
    board.pair_skew["USB_D"] = pair_skew;
    board.fixed.push_back(rect_pad(gnd, {pair_x0, sig_y0}, pad_half, pad_half, "U1.3", 0));
    board.fixed.push_back(rect_pad(pos, {pair_x0, pair_y_p}, pad_half, pad_half, "U1.1", 0));
    board.fixed.push_back(rect_pad(neg, {pair_x0, pair_y_n}, pad_half, pad_half, "U1.2", 0));
    board.fixed.push_back(rect_pad(pos, {pair_x1, pair_y_p}, pad_half, pad_half, "J1.1", four_layers - 1));
    board.fixed.push_back(rect_pad(neg, {pair_x1, pair_y_n}, pad_half, pad_half, "J1.2", four_layers - 1));
    for (Nm y = wall_y0; y <= wall_y1; y += wall_step)
        board.fixed.push_back(rect_pad(no_net, {wall_x, y}, pad_half, pad_half, "W." + std::to_string(y / wall_step), 0));
    board.validate();
    World world(board);
    RunSetup setup;
    setup.search.pitch = search_pitch;
    const RunReport run = route_all(world, setup);
    require(run.coupled_pairs == 1, "differential pair must route coupled across layer change: " + (run.loose_pairs.empty() ? std::string("none") : run.loose_pairs.front()));
    require(run.unmatched_pairs == 0, "differential pair skew must stay within limit");
    const CheckReport check = verify(board, world.routed());
    require(fault_summary(check).empty(), "coupled differential pair must pass route-check cleanly: " + fault_summary(check));
}

void multihop_ripup_cascade() {
    using namespace fixture;
    const int net_a = 0, net_b = 1, net_c = 2;
    Board board;
    board.outline = {0, 0, board_w, board_h};
    board.rules.layers = {
        {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, core_gap},
        {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, 0},
    };
    board.rules.classes = {
        {"Default", track_width, clearance, 0, 0, 0, {1, 1}},
        {"TOP_ONLY", track_width, clearance, 0, 0, 0, {1, 0}},
    };
    board.rules.vias = {{"through", via_pad, via_drill, 0, 1}};
    board.rules.edge_clearance = edge_clear;
    board.rules.hole_clearance = hole_clear;
    board.rules.hole_spacing = hole_space;
    board.rules.least_track = least_track;
    board.rules.pad_vias = true;
    board.nets = {{"NET_A", 1}, {"NET_B", 1}, {"NET_C", 0}};
    board.fixed.push_back(rect_pad(net_b, {cascade_b_x0, gap_one_y}, pad_half, pad_half, "UB1.1", 0));
    board.fixed.push_back(rect_pad(net_b, {cascade_b_x1, gap_one_y}, pad_half, pad_half, "UB2.1", 0));
    board.fixed.push_back(rect_pad(net_c, {cascade_c_x0, gap_two_y}, pad_half, pad_half, "UC1.1", 0));
    board.fixed.push_back(rect_pad(net_c, {cascade_c_x1, gap_two_y}, pad_half, pad_half, "UC2.1", 0));
    board.fixed.push_back(rect_pad(net_a, {cascade_x0, gap_one_y - cascade_y_off}, pad_half, pad_half, "UA1.1", 0));
    board.fixed.push_back(rect_pad(net_a, {cascade_x1, gap_one_y - cascade_y_off}, pad_half, pad_half, "UA2.1", 0));
    for (Nm y = edge_clear + pad_half; y <= board_h - edge_clear - pad_half; y += wall_step) {
        if (std::abs(y - gap_one_y) <= gap_half || std::abs(y - gap_two_y) <= gap_half) continue;
        board.fixed.push_back(rect_pad(no_net, {wall_x, y}, pad_half, pad_half, "W." + std::to_string(y / wall_step), 0));
    }
    board.validate();
    World world(board);
    RunSetup setup;
    setup.search.pitch = search_pitch;
    const RunReport run = route_all(world, setup);
    require(run.joined == cascade_nets && run.links == cascade_nets, "multi-hop PathFinder cascade must connect all 3 nets: " + std::to_string(run.joined) + "/" + std::to_string(run.links));
    const CheckReport check = verify(board, world.routed());
    require(fault_summary(check).empty(), "multi-hop PathFinder cascade must pass route-check cleanly: " + fault_summary(check));
}

void outer_isolation_keepout_and_taller_meander() {
    using namespace fixture;
    const int own = 0, foreign = 1;
    Board board;
    board.outline = {0, 0, board_w, board_h};
    board.rules.layers = {
        {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, core_gap},
        {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, 0},
    };
    board.rules.classes = {{"Default", track_width, clearance, 0, pair_width, pair_gap}};
    board.rules.vias = {{"through", via_pad, via_drill, 0, 1}};
    board.rules.edge_clearance = edge_clear;
    board.rules.hole_clearance = hole_clear;
    board.rules.hole_spacing = hole_space;
    board.rules.least_track = least_track;
    board.rules.pad_vias = true;
    board.nets = {{"ETH_MDI", 0}, {"FOREIGN_5V", 0}};
    const Box iso{wall_x - unit, branch_y0, wall_x + unit, branch_y1};
    board.iso_allowed["ethernet_isolation_outer_T1_F.Cu"] = {own};
    board.iso_allowed["ethernet_isolation_outer_T1_B.Cu"] = {};
    board.fixed.push_back({ItemKind::keepout, no_net, 0, 0, rectangle(iso), 0, "ethernet_isolation_outer_T1_F.Cu", 0});
    board.fixed.push_back({ItemKind::keepout, no_net, 1, 1, rectangle(iso), 0, "ethernet_isolation_outer_T1_B.Cu", 0});
    board.fixed.push_back(rect_pad(own, {wall_x, branch_mid_y}, pad_half, pad_half, "T1.1", 0));
    board.fixed.push_back(rect_pad(own, {power_x0, branch_mid_y}, pad_half, pad_half, "U1.1", 0));
    board.fixed.push_back(rect_pad(foreign, {power_x0, branch_mid_y + unit}, pad_half, pad_half, "U2.1", 0));
    board.fixed.push_back(rect_pad(foreign, {power_x1, branch_mid_y + unit}, pad_half, pad_half, "U3.1", 0));
    board.validate();
    World world(board);
    const Item own_front = track(board, own, 0, {power_x0, branch_mid_y}, {wall_x, branch_mid_y});
    const Item own_back = track(board, own, 1, {power_x0, branch_mid_y}, {wall_x, branch_mid_y});
    const Item foreign_front = track(board, foreign, 0, {power_x0, branch_mid_y + unit}, {power_x1, branch_mid_y + unit});
    require(!world.conflict(own_front).has_value(), "isolated owner net must be allowed on its pad face");
    require(world.conflict(own_back).has_value(), "isolated SMD owner net must be blocked on opposite face");
    require(world.conflict(foreign_front).has_value(), "foreign net must be blocked from outer isolation keepout");
    const CheckReport illegal = verify(board, {foreign_front});
    require(!illegal.keepouts.empty(), "route-check must report foreign copper in outer isolation keepout");
    RunSetup setup;
    setup.search.pitch = search_pitch;
    const RunReport run = route_all(world, setup);
    require(run.joined == run.links, "router must detour foreign net around outer isolation keepout");
    const CheckReport clean = verify(board, world.routed());
    require(fault_summary(clean).empty(), "detoured board must pass route-check cleanly: " + fault_summary(clean));
    Board pair_board = board;
    pair_board.fixed.clear();
    pair_board.iso_allowed.clear();
    pair_board.nets = {{"DP_P", 0}, {"DP_N", 0}};
    World pair_world(pair_board);
    const std::size_t run_p = pair_world.add({ItemKind::track, 0, 0, 0, capsule({power_x0, branch_mid_y}, {power_x1, branch_mid_y}, pair_width / 2), 0, {}, 0});
    const std::size_t run_n = pair_world.add({ItemKind::track, 1, 0, 0, capsule({power_x0, branch_mid_y + pair_width + pair_gap}, {power_x1, branch_mid_y + pair_width + pair_gap}, pair_width / 2), 0, {}, 0});
    PairResult pr;
    pr.first_items = {run_p};
    pr.second_items = {run_n};
    pr.runs = {{run_p, run_n}};
    pr.first_length = static_cast<double>(power_x1 - power_x0);
    pr.second_length = pr.first_length + static_cast<double>(2 * unit);
    even_out(pair_world, pair_board.rules.classes[0], pair_skew, pr, true);
    require(std::abs(pr.first_length - pr.second_length) <= static_cast<double>(pair_skew), "taller serpentine meander must close 2 mm skew on a 14 mm run");
}

void pour_holds_and_no_duplicate_vias() {
    using namespace fixture;
    const int pwr = 0;
    Board board;
    board.outline = {0, 0, board_w, board_h};
    board.rules.layers = {
        {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, core_gap},
        {"In1.Cu", LayerKind::plane, pwr, {{{pwr, {{unit, unit}, {board_w - unit, unit}, {board_w - unit, board_h - unit}, {unit, board_h - unit}}, 0, clearance, least_track, 0}}}, {}, inner_copper, core_gap},
        {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, 0},
    };
    board.rules.classes = {{"Power", track_width, clearance, 0}};
    board.rules.vias = {{"through", via_pad, via_drill, 0, 2}};
    board.rules.edge_clearance = edge_clear;
    board.rules.hole_clearance = hole_clear;
    board.rules.hole_spacing = hole_space;
    board.rules.least_track = least_track;
    board.rules.pad_vias = true;
    board.nets = {{"PWR", 0}};
    board.fixed.push_back(rect_pad(pwr, {power_x0, branch_mid_y}, pad_half, pad_half, "U1.1", 0));
    board.fixed.push_back(rect_pad(pwr, {power_x1, branch_mid_y}, pad_half, pad_half, "U2.1", 0));
    board.pin_current["U1.1"] = heavy_amps;
    board.pin_current["U2.1"] = -heavy_amps;
    board.validate();
    World world(board);
    RunSetup setup;
    setup.search.pitch = search_pitch;
    const RunReport run = route_all(world, setup);
    require(run.joined == run.links, "multi-via power plane net must join cleanly");
    require(world.pour_holds(pwr), "PourGuard::holds must confirm power pour width after routing");
    std::set<std::pair<Nm, Nm>> sites;
    for (const Item& item : world.routed()) {
        if (item.kind != ItemKind::via) continue;
        const auto pos = std::make_pair(item.shape.core[0].x, item.shape.core[0].y);
        require(sites.insert(pos).second, "router must never emit duplicate co-located vias");
    }
    const CheckReport clean = verify(board, world.routed());
    require(fault_summary(clean).empty(), "multi-via power plane route must pass route-check cleanly: " + fault_summary(clean));
}

void multi_terminal_diff_pair_and_dangling_pruner() {
    using namespace fixture;
    Board board;
    board.outline = {0, 0, board_w, board_h};
    board.rules.layers = {
        {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, core_gap},
        {"In1.Cu", LayerKind::plane, 2, {{{2, {{unit, unit}, {board_w - unit, unit}, {board_w - unit, board_h - unit}, {unit, board_h - unit}}, 0, clearance, least_track, 0}}}, {}, inner_copper, core_gap},
        {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, 0},
    };
    board.rules.classes = {{"Default", track_width, clearance, 0, pair_width, pair_gap}};
    board.rules.vias = {{"through", via_pad, via_drill, 0, 2}};
    board.rules.edge_clearance = edge_clear;
    board.rules.hole_clearance = hole_clear;
    board.rules.hole_spacing = hole_space;
    board.rules.least_track = least_track;
    board.rules.pad_vias = true;
    board.nets = {{"HDMI_P", 0}, {"HDMI_N", 0}, {"GND", 0}};
    board.pairs.insert({0, 1});
    board.pair_skew[{0, 1}] = pair_skew;
    const Nm pitch_pair = pair_width + pair_gap + unit;
    board.fixed.push_back(rect_pad(0, {power_x0, branch_mid_y}, pad_half, pad_half, "J1.1", 0));
    board.fixed.push_back(rect_pad(1, {power_x0, branch_mid_y + pitch_pair}, pad_half, pad_half, "J1.2", 0));
    board.fixed.push_back(rect_pad(0, {wall_x, branch_mid_y}, pad_half, pad_half, "U1.1", 0));
    board.fixed.push_back(rect_pad(1, {wall_x, branch_mid_y + pitch_pair}, pad_half, pad_half, "U1.2", 0));
    board.fixed.push_back(rect_pad(0, {power_x1, branch_mid_y}, pad_half, pad_half, "J2.1", 0));
    board.fixed.push_back(rect_pad(1, {power_x1, branch_mid_y + pitch_pair}, pad_half, pad_half, "J2.2", 0));
    board.validate();
    World world(board);
    RunSetup setup;
    setup.search.pitch = search_pitch;
    const RunReport run = route_all(world, setup);
    require(run.pairs == 1, "3-terminal diff pair must be recognized as a differential pair");
    require(run.coupled_pairs == 1, "3-terminal daisy-chain diff pair must couple across all spans");
    require(run.joined == run.links, "3-terminal diff pair must join every terminal");
    const CheckReport clean = verify(board, world.routed());
    require(fault_summary(clean).empty(), "3-terminal coupled diff pair must pass route-check cleanly: " + fault_summary(clean));
    Board prune_board = board;
    prune_board.pairs.clear();
    prune_board.pair_skew.clear();
    prune_board.fixed.clear();
    prune_board.nets = {{"SIG", 0}, {"GND", 0}};
    prune_board.fixed.push_back(rect_pad(0, {power_x0, branch_mid_y}, pad_half, pad_half, "U1.1", 0));
    prune_board.fixed.push_back(rect_pad(0, {power_x1, branch_mid_y}, pad_half, pad_half, "U2.1", 0));
    prune_board.validate();
    World prune_world(prune_board);
    prune_world.add(track(prune_board, 0, 0, {power_x0, branch_mid_y}, {power_x1, branch_mid_y}));
    prune_world.add(track(prune_board, 0, 0, {power_x0, branch_mid_y}, {power_x0, branch_mid_y + unit}));
    prune_world.add(via(prune_board, 0, {power_x0, branch_mid_y + unit}));
    RunSetup resume_setup;
    resume_setup.search.pitch = search_pitch;
    resume_setup.resume = true;
    const RunReport pruned_run = route_all(prune_world, resume_setup);
    require(pruned_run.joined == pruned_run.links, "pruning dangling copper must keep main connection intact");
    const std::vector<Item> kept = prune_world.routed();
    require(kept.size() == 1 && kept.front().kind == ItemKind::track, "pruner must remove both the dead-end via and its feeder stub track");
    const CheckReport prune_clean = verify(prune_board, kept);
    require(fault_summary(prune_clean).empty(), "pruned board must pass route-check cleanly: " + fault_summary(prune_clean));
}

void spatial_congestion_and_weighted_global_plan() {
    using namespace fixture;
    Board board;
    board.outline = {0, 0, board_w, board_h};
    board.rules.layers = {
        {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, core_gap},
        {"In1.Cu", LayerKind::plane, 1, {
            {1, {{0, 0}, {wall_x - unit, 0}, {wall_x - unit, board_h}, {0, board_h}}, 0, clearance, track_width, 0},
            {1, {{wall_x + unit, 0}, {board_w, 0}, {board_w, board_h}, {wall_x + unit, board_h}}, 0, clearance, track_width, 0},
        }, {}, inner_copper, core_gap},
        {"In2.Cu", LayerKind::plane, 1, {{1, {{0, 0}, {board_w, 0}, {board_w, board_h}, {0, board_h}}, 0, clearance, track_width, 0}}, {}, inner_copper, core_gap},
        {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, 0},
    };
    board.rules.classes = {
        {"Default", track_width, clearance, 0, pair_width, pair_gap},
        {"Power", 2 * unit, power_clear, 0},
    };
    board.rules.vias = {{"through", via_pad, via_drill, 0, 1 + 2}};
    board.rules.edge_clearance = edge_clear;
    board.rules.hole_clearance = hole_clear;
    board.rules.hole_spacing = hole_space;
    board.rules.least_track = least_track;
    board.rules.pad_vias = true;
    board.nets = {{"HS_SIG", 0, true}, {"GND", 0}, {"WIDE_PWR", 1}};
    board.references = {1};
    board.fixed.push_back(rect_pad(0, {power_x0, branch_mid_y}, pad_half, pad_half, "U1.1", 0));
    board.fixed.push_back(rect_pad(0, {power_x1, branch_mid_y}, pad_half, pad_half, "U2.1", 0));
    board.fixed.push_back(rect_pad(2, {power_x0, branch_y0}, pad_half, pad_half, "U3.1", 0));
    board.fixed.push_back(rect_pad(2, {power_x1, branch_y0}, pad_half, pad_half, "U4.1", 0));
    board.validate();
    World world(board);
    CongestionMap cmap(board, static_cast<Nm>(constants::congestion_cell.value));
    const Item seg = track(board, 0, 0, {power_x0, branch_mid_y}, {power_x1, branch_mid_y});
    cmap.bump_item(seg, static_cast<float>(constants::congestion_bump.value), static_cast<float>(constants::congestion_cap.value));
    require(cmap.track_at(0, {wall_x, branch_mid_y}) > 0, "CongestionMap must record track history along bumped segment");
    require(cmap.track_at(0, {wall_x, branch_y0}) == 0, "CongestionMap must remain zero away from bumped segment");
    const Item drill = via(board, 0, {wall_x, branch_mid_y});
    cmap.bump_item(drill, static_cast<float>(constants::congestion_cap.value), static_cast<float>(constants::congestion_cap.value));
    require(cmap.via_at({wall_x, branch_mid_y}) == static_cast<float>(constants::congestion_cap.value), "CongestionMap must clamp via history at cap");
    const std::vector<GlobalNet> gnets{
        {0, false, {{{power_x0, branch_mid_y}, 0, 0}, {{power_x1, branch_mid_y}, 0, 0}}, track_width, clearance, 1, true},
        {2, false, {{{power_x0, branch_y0}, 0, 0}, {{power_x1, branch_y0}, 0, 0}}, 2 * unit, power_clear, 2, false},
    };
    const GlobalPlan gp = plan_global(world, gnets, static_cast<Nm>(constants::via_length.value));
    const std::vector<std::uint32_t>* hs_way = gp.guide.way_of(0);
    require(hs_way != nullptr && !hs_way->empty(), "global plan must produce a guide for bound net");
    const std::optional<std::uint32_t> split_node = gp.guide.node_of({wall_x, branch_mid_y}, 0);
    const std::optional<std::uint32_t> solid_node = gp.guide.node_of({wall_x, branch_mid_y}, 1 + 2);
    require(split_node && solid_node, "mid-board nodes must resolve on both outer signal layers");
    require(!std::binary_search(hs_way->begin(), hs_way->end(), *split_node) && std::binary_search(hs_way->begin(), hs_way->end(), *solid_node),
            "bound net global plan must detour onto continuous-plane layer instead of crossing split");
    require(gp.guide.way_of(2) != nullptr && !gp.guide.way_of(2)->empty(), "weighted wide GlobalNet must plan cleanly");
}

void bound_return_via_and_crosstalk() {
    using namespace fixture;
    const int sig = 0, gnd = 1, victim = 2;
    const std::size_t rear = 1 + 2;
    Board board;
    board.outline = {0, 0, board_w, board_h};
    board.rules.layers = {
        {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, core_gap},
        {"In1.Cu", LayerKind::plane, gnd, {{gnd, {{0, 0}, {board_w, 0}, {board_w, board_h}, {0, board_h}}, 0, clearance, track_width, 0}}, {}, inner_copper, core_gap},
        {"In2.Cu", LayerKind::plane, gnd, {{gnd, {{0, 0}, {board_w, 0}, {board_w, board_h}, {0, board_h}}, 0, clearance, track_width, 0}}, {}, inner_copper, core_gap},
        {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, 0},
    };
    board.rules.classes = {{"Default", track_width, clearance, 0, pair_width, pair_gap}};
    board.rules.vias = {{"through", via_pad, via_drill, 0, rear}};
    board.rules.edge_clearance = edge_clear;
    board.rules.hole_clearance = hole_clear;
    board.rules.hole_spacing = hole_space;
    board.rules.least_track = least_track;
    board.rules.pad_vias = true;
    board.nets = {{"CLK_BOUND", 0, true}, {"GND", 0}, {"VICTIM_BOUND", 0, true}};
    board.references = {gnd};
    board.fixed.push_back(rect_pad(sig, {power_x0, branch_mid_y}, pad_half, pad_half, "U1.1", 0));
    board.fixed.push_back(rect_pad(sig, {power_x1, branch_mid_y}, pad_half, pad_half, "U2.1", rear));
    board.fixed.push_back(rect_pad(gnd, {power_x0, branch_y0}, pad_half, pad_half, "U3.1", 0));
    board.validate();
    World world(board);
    RunSetup setup;
    setup.search.pitch = search_pitch;
    const RunReport run = route_all(world, setup);
    require(run.complete() && run.bound_returns >= 1, "single-ended bound signal crossing between two GND planes must receive a stitched return via");
    const CheckReport check = verify(board, world.routed());
    require(fault_summary(check).empty(), "board with stitched bound return via must pass route-check cleanly: " + fault_summary(check));
    Board xtalk_board;
    xtalk_board.outline = {0, 0, board_w, board_h};
    xtalk_board.rules.layers = {
        {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, core_gap},
        {"In1.Cu", LayerKind::signal, no_net, {}, {}, inner_copper, core_gap},
        {"In2.Cu", LayerKind::plane, gnd, {{gnd, {{0, 0}, {board_w, 0}, {board_w, board_h}, {0, board_h}}, 0, clearance, track_width, 0}}, {}, inner_copper, core_gap},
        {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, 0},
    };
    xtalk_board.rules.classes = {{"Default", track_width, clearance, 0, pair_width, pair_gap}};
    xtalk_board.rules.vias = {{"through", via_pad, via_drill, 0, rear}};
    xtalk_board.rules.edge_clearance = edge_clear;
    xtalk_board.rules.hole_clearance = hole_clear;
    xtalk_board.rules.hole_spacing = hole_space;
    xtalk_board.rules.least_track = least_track;
    xtalk_board.rules.pad_vias = true;
    xtalk_board.nets = {{"AGG", 0, true}, {"GND", 0}, {"VIC", 0, true}};
    xtalk_board.references = {gnd};
    xtalk_board.validate();
    World xw(xtalk_board);
    xw.add(track(xtalk_board, sig, 0, {power_x0, branch_mid_y}, {power_x1, branch_mid_y}));
    const Nm coplanar_r = static_cast<Nm>(constants::xtalk_max_reach.value);
    const XtalkMask coplanar_hit = xw.xtalk_axes(0, {wall_x, branch_mid_y + 2 * track_width}, victim, no_net, coplanar_r, coplanar_r);
    const XtalkMask broadside_hit = xw.xtalk_axes(1, {wall_x, branch_mid_y}, victim, no_net, coplanar_r, coplanar_r);
    const XtalkMask shielded_miss = xw.xtalk_axes(rear, {wall_x, branch_mid_y}, victim, no_net, coplanar_r, coplanar_r);
    require((coplanar_hit.coplanar & std::uint8_t{1}) != 0, "parallel coplanar victim within 3W must see horizontal aggressor bit");
    require((coplanar_hit.coplanar & static_cast<std::uint8_t>(std::uint8_t{1} << 2)) == 0, "orthogonal coplanar crossing must carry zero penalty bit");
    require((broadside_hit.broadside & std::uint8_t{1}) != 0, "unshielded adjacent signal layer must see horizontal broadside aggressor bit");
    require(shielded_miss.broadside == 0, "signal layer separated by a plane must see zero broadside crosstalk");
}

__int128 vec_dot(Point vertex, Point a, Point b) {
    return static_cast<__int128>(a.x - vertex.x) * static_cast<__int128>(b.x - vertex.x) +
           static_cast<__int128>(a.y - vertex.y) * static_cast<__int128>(b.y - vertex.y);
}

__int128 vec_cross(Point vertex, Point a, Point b) {
    return static_cast<__int128>(a.x - vertex.x) * static_cast<__int128>(b.y - vertex.y) -
           static_cast<__int128>(a.y - vertex.y) * static_cast<__int128>(b.x - vertex.x);
}

bool is_octilinear_seg(Point a, Point b) {
    const Nm dx = std::abs(b.x - a.x), dy = std::abs(b.y - a.y);
    return dx == 0 || dy == 0 || dx == dy;
}

void zero_straddle_via_law() {
    using namespace fixture;
    const int gnd = 0;
    const std::size_t rear = four_layers - 1;
    Board board;
    board.outline = {0, 0, board_w, board_h};
    board.rules.layers = {
        {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, core_gap},
        {"In1.Cu", LayerKind::plane, gnd, {{gnd, {{0, 0}, {board_w, 0}, {board_w, board_h}, {0, board_h}}, 0, clearance, track_width, 0}}, {}, inner_copper, core_gap},
        {"In2.Cu", LayerKind::plane, gnd, {{gnd, {{0, 0}, {board_w, 0}, {board_w, board_h}, {0, board_h}}, 0, clearance, track_width, 0}}, {}, inner_copper, core_gap},
        {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, 0},
    };
    board.rules.classes = {{"Default", track_width, clearance, 0}};
    board.rules.vias = {{"through", via_pad, via_drill, 0, rear}};
    board.rules.edge_clearance = edge_clear;
    board.rules.hole_clearance = hole_clear;
    board.rules.hole_spacing = hole_space;
    board.rules.least_track = least_track;
    board.rules.pad_vias = true;
    board.references = {gnd};
    board.nets = {{"GND", 0}};
    const Point df40_c{power_x0, branch_mid_y};
    const Point qfn_c{wall_x, branch_mid_y};
    const Point r0402_c{power_x1, branch_mid_y};
    const Item df40_pad = rect_pad(gnd, df40_c, df40c_pad_w / 2, df40c_pad_h / 2, "J1.1", 0);
    const Nm oval_r = qfn_oval_w / 2;
    const Nm oval_span = (qfn_oval_h - qfn_oval_w) / 2;
    const Item qfn_pad{ItemKind::pad, gnd, 0, 0, capsule({qfn_c.x, qfn_c.y - oval_span}, {qfn_c.x, qfn_c.y + oval_span}, oval_r), 0, "U1.1"};
    Shape rr_shape = rectangle({r0402_c.x - r0402_pad_w / 2 + r0402_corner, r0402_c.y - r0402_pad_h / 2 + r0402_corner,
                                r0402_c.x + r0402_pad_w / 2 - r0402_corner, r0402_c.y + r0402_pad_h / 2 - r0402_corner});
    rr_shape.radius = r0402_corner;
    const Item r0402_pad{ItemKind::pad, gnd, 0, 0, rr_shape, 0, "C1.1"};
    const Nm via_r = via_pad / 2;
    const Point r0402_edge{r0402_c.x + r0402_edge_shift, r0402_c.y};
    const Point df40_out{df40_c.x + df40c_pad_w / 2 + via_r, df40_c.y};
    require(!contains_disc(df40_pad.shape, df40_c, via_r), "0.45 mm via must not fit inside 0.23 x 0.66 mm DF40C rect");
    require(!contains_disc(qfn_pad.shape, qfn_c, via_r), "0.45 mm via must not fit inside 0.28 x 0.80 mm QFN oval");
    require(contains_disc(r0402_pad.shape, r0402_c, via_r), "0.45 mm via must fit centered inside 0.80 x 0.95 mm 0402 roundrect");
    require(!contains_disc(r0402_pad.shape, r0402_edge, via_r), "0.45 mm via shifted to 0402 edge must not be contained");
    board.fixed = {df40_pad, qfn_pad, r0402_pad};
    board.validate();
    World world(board);
    require(world.conflict(via(board, gnd, df40_c)).has_value(), "World::conflict must refuse via centered on narrow DF40C pad");
    require(world.conflict(via(board, gnd, qfn_c)).has_value(), "World::conflict must refuse via centered on narrow QFN oval pad");
    require(world.conflict(via(board, gnd, r0402_edge)).has_value(), "World::conflict must refuse via straddling 0402 pad edge");
    require(!world.conflict(via(board, gnd, r0402_c)).has_value(), "World::conflict must admit VIPPO via centered inside 0402 pad");
    require(!world.conflict(via(board, gnd, df40_out)).has_value(), "World::conflict must admit non-overlapping via tangent outside DF40C pad");
    const Nm dam = static_cast<Nm>(constants::pad_mask_dam.value);
    require(!world.has_pad_mask_dam(via(board, gnd, df40_out), dam), "tangent via outside DF40C pad must fail 0.12 mm mask dam check");
    require(world.has_pad_mask_dam(via(board, gnd, {df40_out.x + dam, df40_out.y}), dam), "via offset by 0.12 mm outside DF40C pad must pass mask dam check");
    Board drop_board = board;
    drop_board.fixed = {rect_pad(gnd, qfn_c, df40c_pad_w / 2, df40c_pad_h / 2, "J1.1", 0)};
    drop_board.validate();
    World drop_world(drop_board);
    SearchSetup ss;
    ss.pitch = search_pitch;
    const SearchResult drop = find_plane_drop(drop_world, ss, gnd, {0});
    require(drop.path.has_value(), "find_plane_drop must place a fanout via for DF40C GND pad: " + drop.note);
    bool found_via = false;
    for (const Item& item : drop.path->items) {
        if (item.kind != ItemKind::via) continue;
        found_via = true;
        require(apart(item.shape, drop_board.fixed.front().shape, 0), "DF40C plane-drop via must stand strictly outside the pad");
        require(apart(item.shape, drop_board.fixed.front().shape, dam), "DF40C plane-drop via must preserve at least pad_mask_dam clearance");
    }
    require(found_via, "find_plane_drop must emit a via");
    const CheckReport clean = verify(drop_board, drop.path->items);
    require(fault_summary(clean).empty(), "DF40C plane-drop must pass verify cleanly: " + fault_summary(clean));
}

void octilinear_via_center_snap() {
    using namespace fixture;
    const int net_a = 0, net_b = 1;
    Board board;
    board.outline = {0, 0, board_w, board_h};
    board.rules.layers = {
        {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, core_gap},
        {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, 0},
    };
    board.rules.classes = {
        {"Default", track_width, clearance, 0, 0, 0, {1, 1}},
        {"TOP_ONLY", track_width, clearance, 0, 0, 0, {1, 0}},
    };
    board.rules.vias = {{"through", via_pad, via_drill, 0, 1}};
    board.rules.edge_clearance = edge_clear;
    board.rules.hole_clearance = hole_clear;
    board.rules.hole_spacing = hole_space;
    board.rules.least_track = least_track;
    board.rules.pad_vias = true;
    board.nets = {{"SIG_A", 0}, {"SIG_B", 1}};
    board.fixed.push_back(rect_pad(net_a, {power_x0, track_row_y}, pad_half, pad_half, "U1.1", 0));
    board.fixed.push_back(rect_pad(net_a, {pad_mid_x, track_row_y}, pad_half, pad_half, "U2.1", 0));
    board.fixed.push_back(rect_pad(net_a, {power_x1, track_row_y}, pad_half, pad_half, "U3.1", 0));
    board.fixed.push_back(rect_pad(net_b, {chamber_mid_x, chamber_top_y}, pad_half, pad_half, "U4.1", 0));
    board.fixed.push_back(rect_pad(net_b, {chamber_mid_x, chamber_bot_y}, pad_half, pad_half, "U5.1", 0));
    for (const Nm wx : {chamber_left_x, chamber_right_x}) {
        for (Nm y = edge_clear + pad_half; y <= board_h - edge_clear - pad_half; y += wall_step) {
            if (std::abs(y - track_row_y) <= gap_half) continue;
            board.fixed.push_back(rect_pad(no_net, {wx, y}, pad_half, pad_half, "W." + std::to_string(wx / unit) + "." + std::to_string(y / wall_step), 0));
        }
    }
    board.validate();
    World world(board);
    world.add(track(board, net_a, 0, {power_x0, track_row_y + snap_off_y}, {via_one_x - snap_off_x, track_row_y + snap_off_y}));
    world.add(via(board, net_a, {via_one_x, track_row_y}));
    world.add(track(board, net_a, 1, {via_one_x, track_row_y}, {via_two_x, track_row_y}));
    world.add(via(board, net_a, {via_two_x, track_row_y}));
    world.add(track(board, net_a, 0, {via_two_x, track_row_y}, {pad_mid_x, track_row_y}));
    world.add(track(board, net_a, 0, {pad_mid_x, track_row_y}, {power_x1, track_row_y}));
    RunSetup setup;
    setup.search.pitch = search_pitch;
    setup.resume = true;
    setup.tidy = false;
    const RunReport run = route_all(world, setup);
    require(run.joined == run.links, "octilinear via-center snap board must connect all nets");
    const std::vector<Item> routed = world.routed();
    for (const Item& item : routed) {
        if (item.kind != ItemKind::track || item.shape.count < 2) continue;
        const Point p0 = item.shape.core[0], p1 = item.shape.core[1];
        require(is_octilinear_seg(p0, p1) || length_of(p0, p1) <= constants::direct_snap_limit.value,
                "every track segment must be octilinear or within direct_snap_limit");
        for (const Point ep : {p0, p1}) {
            for (const Item& other : routed) {
                if (other.kind != ItemKind::via || other.net != item.net || other.first > item.first || item.first > other.last) continue;
                if (touching(disc(ep, item.shape.radius), other.shape) && ep != other.shape.core[0]) {
                    const Point vc = other.shape.core[0];
                    const bool linked_to_center = std::any_of(routed.begin(), routed.end(), [&](const Item& seg) {
                        return seg.kind == ItemKind::track && seg.shape.count >= 2 && seg.net == item.net && seg.first == item.first &&
                               ((seg.shape.core[0] == ep && seg.shape.core[1] == vc) || (seg.shape.core[1] == ep && seg.shape.core[0] == vc));
                    });
                    require(linked_to_center, "track endpoint touching same-net via must land on via center or chain directly into it");
                }
            }
        }
    }
    for (const Item& via_item : routed) {
        if (via_item.kind != ItemKind::via || via_item.net != net_a) continue;
        const bool centered = std::any_of(routed.begin(), routed.end(), [&](const Item& seg) {
            return seg.kind == ItemKind::track && seg.shape.count >= 2 && seg.net == net_a && seg.first == 0 &&
                   (seg.shape.core[0] == via_item.shape.core[0] || seg.shape.core[1] == via_item.shape.core[0]);
        });
        require(centered, "every via on SIG_A must have an F.Cu track endpoint centered exactly on its center");
    }
    for (std::size_t i = 0; i < routed.size(); ++i) {
        const Item& a = routed[i];
        if (a.kind != ItemKind::track || a.shape.count < 2) continue;
        for (std::size_t j = i + 1; j < routed.size(); ++j) {
            const Item& b = routed[j];
            if (b.kind != ItemKind::track || b.shape.count < 2 || b.net != a.net || b.first != a.first) continue;
            for (std::size_t ea = 0; ea < 2; ++ea) {
                for (std::size_t eb = 0; eb < 2; ++eb) {
                    if (a.shape.core[ea] != b.shape.core[eb]) continue;
                    const Point v = a.shape.core[ea];
                    const Point oa = a.shape.core[1 - ea], ob = b.shape.core[1 - eb];
                    require(!(vec_cross(v, oa, ob) == 0 && vec_dot(v, oa, ob) > 0), "snapped tracks must have zero 0-degree fold-backs");
                }
            }
        }
    }
    const CheckReport clean = verify(board, routed);
    require(fault_summary(clean).empty(), "octilinear via-center snap must pass verify cleanly: " + fault_summary(clean));
}

void prune_overhang_stacked_and_acute_bends() {
    using namespace fixture;
    const int net_a = 0, net_b = 1;
    Board board;
    board.outline = {0, 0, board_w, board_h};
    board.rules.layers = {
        {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, core_gap},
        {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, 0},
    };
    board.rules.classes = {
        {"Default", track_width, clearance, 0, 0, 0, {1, 1}},
        {"TOP_ONLY", track_width, clearance, 0, 0, 0, {1, 0}},
    };
    board.rules.vias = {{"through", via_pad, via_drill, 0, 1}};
    board.rules.edge_clearance = edge_clear;
    board.rules.hole_clearance = hole_clear;
    board.rules.hole_spacing = hole_space;
    board.rules.least_track = least_track;
    board.rules.pad_vias = true;
    board.nets = {{"SIG_A", 0}, {"SIG_B", 1}};
    board.fixed.push_back(rect_pad(net_a, {power_x0, track_row_y}, pad_half, pad_half, "U1.1", 0));
    board.fixed.push_back(rect_pad(net_a, {pad_mid_x, track_row_y}, pad_half, pad_half, "U2.1", 0));
    board.fixed.push_back(rect_pad(net_a, {power_x1, track_row_y}, pad_half, pad_half, "U3.1", 0));
    board.fixed.push_back(rect_pad(net_b, {chamber_mid_x, chamber_top_y}, pad_half, pad_half, "U4.1", 0));
    board.fixed.push_back(rect_pad(net_b, {chamber_mid_x, chamber_bot_y}, pad_half, pad_half, "U5.1", 0));
    for (const Nm wx : {chamber_left_x, chamber_right_x}) {
        for (Nm y = edge_clear + pad_half; y <= board_h - edge_clear - pad_half; y += wall_step) {
            if (std::abs(y - track_row_y) <= gap_half) continue;
            board.fixed.push_back(rect_pad(no_net, {wx, y}, pad_half, pad_half, "W." + std::to_string(wx / unit) + "." + std::to_string(y / wall_step), 0));
        }
    }
    board.validate();
    World world(board);
    world.add(track(board, net_a, 0, {power_x0, track_row_y}, {overhang_x, track_row_y}));
    world.add(track(board, net_a, 0, {jog_x, track_row_y}, {jog_x, jog_y}));
    world.add(track(board, net_a, 0, {jog_x, jog_y}, {dup_end_x, jog_y}));
    world.add(track(board, net_a, 0, {jog_x, jog_y}, {dup_end_x, jog_y}));
    world.add(track(board, net_a, 0, {dup_end_x, jog_y}, {acute_tip_x, jog_y}));
    world.add(track(board, net_a, 0, {acute_tip_x, jog_y}, {acute_back_x, acute_mid_y}));
    world.add(track(board, net_a, 0, {acute_back_x, acute_mid_y}, {acute_back_x, track_row_y}));
    world.add(track(board, net_a, 0, {acute_back_x, track_row_y}, {pad_mid_x, track_row_y}));
    world.add(track(board, net_a, 0, {pad_mid_x, track_row_y}, {power_x1, track_row_y}));
    RunSetup setup;
    setup.search.pitch = search_pitch;
    setup.resume = true;
    setup.tidy = false;
    const RunReport run = route_all(world, setup);
    require(run.joined == run.links, "prune/heal board must connect all nets");
    const std::vector<Item> routed = world.routed();
    const Point overhang_tip{overhang_x, track_row_y};
    std::set<std::tuple<int, std::size_t, Nm, Nm, Nm, Nm>> seen_segs;
    for (const Item& item : routed) {
        if (item.kind != ItemKind::track || item.shape.count < 2) continue;
        const Point p0 = item.shape.core[0], p1 = item.shape.core[1];
        require(p0 != overhang_tip && p1 != overhang_tip, "overhang past mid-segment crossing must be trimmed");
        const bool swap = p1.x < p0.x || (p1.x == p0.x && p1.y < p0.y);
        const Point lo = swap ? p1 : p0, hi = swap ? p0 : p1;
        require(seen_segs.insert({item.net, item.first, lo.x, lo.y, hi.x, hi.y}).second, "stacked duplicate segments must collapse to one");
    }
    for (std::size_t i = 0; i < routed.size(); ++i) {
        const Item& a = routed[i];
        if (a.kind != ItemKind::track || a.shape.count < 2) continue;
        for (std::size_t j = i + 1; j < routed.size(); ++j) {
            const Item& b = routed[j];
            if (b.kind != ItemKind::track || b.shape.count < 2 || b.net != a.net || b.first != a.first) continue;
            for (std::size_t ea = 0; ea < 2; ++ea) {
                for (std::size_t eb = 0; eb < 2; ++eb) {
                    if (a.shape.core[ea] != b.shape.core[eb]) continue;
                    const Point v = a.shape.core[ea];
                    const Point oa = a.shape.core[1 - ea], ob = b.shape.core[1 - eb];
                    require(vec_dot(v, oa, ob) <= 0, "acute bends below 90 degrees must be healed completely");
                }
            }
        }
    }
    const CheckReport clean = verify(board, routed);
    require(fault_summary(clean).empty(), "pruned and healed board must pass verify cleanly: " + fault_summary(clean));
}

void diff_pair_stub_yield_no_short_hop() {
    using namespace fixture;
    const int gnd = 0, dp_p = 1, dp_n = 2;
    const std::size_t rear = four_layers - 1;
    Board board;
    board.outline = {0, 0, board_w, board_h};
    board.rules.layers = {
        {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, core_gap},
        {"In1.Cu", LayerKind::plane, gnd, {{gnd, {{0, 0}, {board_w, 0}, {board_w, board_h}, {0, board_h}}, 0, clearance, track_width, 0}}, {}, inner_copper, core_gap},
        {"In2.Cu", LayerKind::plane, gnd, {{gnd, {{0, 0}, {board_w, 0}, {board_w, board_h}, {0, board_h}}, 0, clearance, track_width, 0}}, {}, inner_copper, core_gap},
        {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, 0},
    };
    board.rules.classes = {
        {"Default", track_width, clearance, 0},
        {"POWER", power_width, power_clear, 0},
        {"DIFF", pair_width, clearance, 0, pair_width, pair_gap},
    };
    board.rules.vias = {{"through", via_pad, via_drill, 0, rear}};
    board.rules.edge_clearance = edge_clear;
    board.rules.hole_clearance = hole_clear;
    board.rules.hole_spacing = hole_space;
    board.rules.least_track = least_track;
    board.rules.pad_vias = true;
    board.references = {gnd};
    board.nets = {{"GND", 1}, {"DP_P", 2, true}, {"DP_N", 2, true}};
    for (std::size_t i = 0; i < yield_gpios; ++i) board.nets.push_back({"GPIO_" + std::to_string(i), 0});
    board.pairs.insert({dp_p, dp_n});
    board.pair_skew["DP_P"] = pair_skew;
    for (std::size_t i = 0; i < ic_row_pins; ++i) {
        const Nm px = power_x0 + static_cast<Nm>(i) * ic_pitch;
        int pin_net = no_net;
        if (i == 0) pin_net = dp_p;
        else if (i == 1) pin_net = dp_n;
        else if (i < 2 + yield_gpios) pin_net = static_cast<int>(i + 1);
        board.fixed.push_back(rect_pad(pin_net, {px, ic_row_y}, ic_pad_w / 2, ic_pad_h / 2, "U1." + std::to_string(i + 1), 0));
        board.fixed.push_back(rect_pad(no_net, {px, ic_back_y}, ic_pad_w / 2, ic_pad_h / 2, "U1." + std::to_string(ic_row_pins + i + 1), 0));
    }
    board.fixed.push_back(rect_pad(dp_n, {power_x1, ic_dst_y_p}, pad_half, pad_half, "J1.1", 0));
    board.fixed.push_back(rect_pad(dp_p, {power_x1, ic_dst_y_n + wall_step}, pad_half, pad_half, "J1.2", 0));
    for (std::size_t i = 0; i < yield_gpios; ++i) {
        board.fixed.push_back(rect_pad(static_cast<int>(2 + 1 + i), {pad_mid_x + static_cast<Nm>(i) * dest_step, dest_y}, pad_half, pad_half, "J2." + std::to_string(i + 1), rear));
    }
    board.fixed.push_back(rect_pad(gnd, {power_x1, sig_y0}, pad_half, pad_half, "U2.1", 0));
    for (Nm bx = power_x0; bx <= via_two_x; bx += wall_step) {
        board.fixed.push_back(rect_pad(no_net, {bx, ic_barrier_y}, pad_half, pad_half, "B." + std::to_string(bx / wall_step), 0));
    }
    board.validate();
    World world(board);
    RunSetup setup;
    setup.search.pitch = search_pitch;
    const RunReport run = route_all(world, setup);
    require(run.coupled_pairs == 1, "diff pair must couple on F.Cu after yielding blocking slow GPIO stubs");
    require(run.joined == run.links, "diff pair and all slow GPIOs must complete: " + std::to_string(run.joined) + "/" + std::to_string(run.links));
    std::size_t pair_vias = 0;
    for (const Item& item : world.routed()) {
        if (item.net != dp_p && item.net != dp_n) continue;
        if (item.kind == ItemKind::via) ++pair_vias;
        if (item.kind == ItemKind::track) require(item.first == 0, "yielded diff pair tracks must stay on F.Cu: " + run.summary(board));
    }
    require(pair_vias == 0, "diff pair must couple on F.Cu with zero vias instead of short-hop bouncing");
    const CheckReport clean = verify(board, world.routed());
    require(fault_summary(clean).empty(), "stub-yield diff pair board must pass verify cleanly: " + fault_summary(clean));
}

void flat_spine_arena_equivalence_and_multilayer() {
    using namespace fixture;
    const int gnd = 0, p1_p = 1, p1_n = 2, p2_p = 2 + 1, p2_n = 2 + 2, agg = 2 + 2 + 1;
    const std::size_t rear = four_layers - 1;
    Board board;
    board.outline = {0, 0, board_w, board_h};
    board.rules.layers = {
        {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, core_gap},
        {"In1.Cu", LayerKind::plane, gnd, {
            {gnd, {{0, 0}, {wall_x - unit, 0}, {wall_x - unit, board_h}, {0, board_h}}, 0, clearance, track_width, 0},
            {gnd, {{wall_x + unit, 0}, {board_w, 0}, {board_w, board_h}, {wall_x + unit, board_h}}, 0, clearance, track_width, 0},
        }, {}, inner_copper, core_gap},
        {"In2.Cu", LayerKind::plane, gnd, {{gnd, {{0, 0}, {board_w, 0}, {board_w, board_h}, {0, board_h}}, 0, clearance, track_width, 0}}, {}, inner_copper, core_gap},
        {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, 0},
    };
    board.rules.classes = {
        {"Default", track_width, clearance, 0},
        {"POWER", power_width, power_clear, 0},
        {"DIFF", pair_width, clearance, 0, pair_width, pair_gap},
    };
    board.rules.vias = {{"through", via_pad, via_drill, 0, rear}};
    board.rules.edge_clearance = edge_clear;
    board.rules.hole_clearance = hole_clear;
    board.rules.hole_spacing = hole_space;
    board.rules.least_track = least_track;
    board.rules.pad_vias = true;
    board.references = {gnd};
    board.nets = {{"GND", 1}, {"P1_P", 2, true}, {"P1_N", 2, true}, {"P2_P", 2, true}, {"P2_N", 2, true}, {"AGG", 0, true}};
    board.pairs.insert({p1_p, p1_n});
    board.pairs.insert({p2_p, p2_n});
    board.pair_skew["P1_P"] = pair_skew;
    board.pair_skew["P2_P"] = pair_skew;
    board.fixed.push_back(rect_pad(gnd, {power_x0, branch_mid_y}, pad_half, pad_half, "U0.1", 0));
    board.fixed.push_back(rect_pad(gnd, {power_x1, branch_mid_y}, pad_half, pad_half, "U0.2", 0));
    board.fixed.push_back(rect_pad(agg, {power_x0, split_agg_y}, pad_half, pad_half, "UA.1", rear));
    board.fixed.push_back(rect_pad(agg, {power_x1, split_agg_y}, pad_half, pad_half, "UA.2", rear));
    board.fixed.push_back(rect_pad(p1_p, {power_x0, split_pair_y1}, pad_half, pad_half, "U1.1", rear));
    board.fixed.push_back(rect_pad(p1_n, {power_x0, split_pair_y1 + ic_pitch}, pad_half, pad_half, "U1.2", rear));
    board.fixed.push_back(rect_pad(p1_p, {power_x1, split_pair_y1}, pad_half, pad_half, "J1.1", rear));
    board.fixed.push_back(rect_pad(p1_n, {power_x1, split_pair_y1 + ic_pitch}, pad_half, pad_half, "J1.2", rear));
    board.fixed.push_back(rect_pad(p2_p, {power_x0, split_pair_y2}, pad_half, pad_half, "U2.1", 0));
    board.fixed.push_back(rect_pad(p2_n, {power_x0, split_pair_y2 + ic_pitch}, pad_half, pad_half, "U2.2", 0));
    board.fixed.push_back(rect_pad(p2_p, {power_x1, split_pair_y2}, pad_half, pad_half, "J2.1", 0));
    board.fixed.push_back(rect_pad(p2_n, {power_x1, split_pair_y2 + ic_pitch}, pad_half, pad_half, "J2.2", 0));
    board.validate();
    World world(board);
    RunSetup setup;
    setup.search.pitch = search_pitch;
    const RunReport run = route_all(world, setup);
    require(run.pairs == 2 && run.coupled_pairs == 2, "both single-layer and split-plane multi-layer diff pairs must couple via FlatSpineArena");
    require(run.unmatched_pairs == 0, "FlatSpineArena coupled pairs must meet skew bounds");
    require(run.joined == run.links, "FlatSpineArena board must join all connections");
    bool p2_front = false, p2_rear = false;
    std::size_t p2_vias = 0;
    for (const Item& item : world.routed()) {
        if (item.net != p2_p && item.net != p2_n) continue;
        if (item.kind == ItemKind::via) ++p2_vias;
        if (item.kind == ItemKind::track) {
            if (item.first == 0) p2_front = true;
            if (item.first == rear) p2_rear = true;
        }
    }
    require(p2_vias >= 2 && p2_front && p2_rear, "split-plane diff pair must transition from F.Cu to B.Cu around the In1.Cu plane split");
    const CheckReport clean = verify(board, world.routed());
    require(clean.splits.empty(), "FlatSpineArena multi-layer diff pair must have zero reference-plane splits: " + fault_summary(clean));
    require(fault_summary(clean).empty(), "FlatSpineArena board must pass verify cleanly: " + fault_summary(clean));
}

void parallel_multilayer_power_split_and_stitch() {
    using namespace fixture;
    const int gnd = 0, vhigh = 1, sig = 2;
    const std::size_t in3 = 3, in4 = 4, bot8 = 7;
    const Nm split_w = 36 * unit;
    const Nm split_h = 16 * unit;
    const Nm src_x = 6 * unit;
    const Nm snk_x = 30 * unit;
    const Nm mid_x = 18 * unit;
    const Nm mid_y = 8 * unit;
    const Nm fence_step = 7 * unit / 10;
    const double high_amps = 6.8;
    const double half_share = 0.5;
    const Nm single_need = width_for(high_amps, inner_copper, true);
    require(single_need > split_h, "6.8 A on 0.5 oz inner copper must exceed single-layer corridor width");

    Board board;
    board.outline = {0, 0, split_w, split_h};
    const Region gnd_full{gnd, {{0, 0}, {split_w, 0}, {split_w, split_h}, {0, split_h}}, 0, power_clear, power_width, 0};
    board.rules.layers = {
        {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, core_gap},
        {"In1.Cu", LayerKind::plane, gnd, {gnd_full}, {}, inner_copper, core_gap},
        {"In2.Cu", LayerKind::signal, no_net, {}, {}, inner_copper, core_gap},
        {"In3.Cu", LayerKind::signal, no_net, {}, {}, inner_copper, core_gap},
        {"In4.Cu", LayerKind::signal, no_net, {}, {}, inner_copper, core_gap},
        {"In5.Cu", LayerKind::signal, no_net, {}, {}, inner_copper, core_gap},
        {"In6.Cu", LayerKind::plane, gnd, {gnd_full}, {}, inner_copper, core_gap},
        {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, 0},
    };
    board.rules.classes = {
        {"Default", track_width, clearance, 0},
        {"POWER", power_width, power_clear, 0},
    };
    board.rules.vias = {{"through", via_pad, via_drill, 0, bot8}};
    board.rules.edge_clearance = edge_clear;
    board.rules.hole_clearance = hole_clear;
    board.rules.hole_spacing = hole_space;
    board.rules.least_track = least_track;
    board.rules.pad_vias = true;
    board.references = {gnd};
    board.nets = {{"GND", 1}, {"+VHIGH", 1}, {"SIG_TEST", 0}};
    board.fixed.push_back(rect_pad(vhigh, {src_x, mid_y}, heavy_pad_half, heavy_pad_half, "J1.1", 0));
    board.fixed.push_back(rect_pad(vhigh, {snk_x, mid_y}, heavy_pad_half, heavy_pad_half, "U1.1", 0));
    board.pin_current["J1.1"] = high_amps;
    board.pin_current["U1.1"] = -high_amps;
    board.validate();

    const Nm cell = static_cast<Nm>(constants::power_cell.value);
    const PlanRules rules{power_clear, power_width, true};
    const PowerVariant variant = power_variant(0);
    const World base_world(board);
    const PowerSite site3 = power_site(base_world, {vhigh}, cell, rules, {in3, in4});
    const PowerPlan plan3 = plan_power(base_world, site3, in3, {vhigh}, cell, variant, rules, {{vhigh, half_share}});
    PowerSite site4 = site3;
    for (const PinDrop& drop : plan3.drops) site4.dropped_pins[drop.pin] = drop.vias;
    for (Item& item : drop_items(board, plan3.drops)) site4.held.push_back(std::move(item));
    const PowerPlan plan4 = plan_power(base_world, site4, in4, {vhigh}, cell, variant, rules, {{vhigh, half_share}});

    const std::vector<PowerPlan> plans{plan3, plan4};
    const std::map<int, std::vector<std::size_t>> split_layers{{vhigh, {in3, in4}}};
    const std::map<std::pair<int, std::size_t>, double> rail_shares{{{vhigh, in3}, half_share}, {{vhigh, in4}, half_share}};
    const SplitStitch stitched = stitch_split_rails(board, plans, split_layers, rail_shares, rules);
    require(!stitched.stitches.empty(), "stitch_split_rails must place at least one stitching via");
    for (const Item& st : stitched.stitches)
        require(st.kind == ItemKind::via && st.owner == planned_stitch, "stitch_split_rails must tag every stitch via with planned_stitch");
    require(stitched.achieved_ratios.count({vhigh, in3}) != 0 && stitched.achieved_ratios.count({vhigh, in4}) != 0,
            "stitch_split_rails must report achieved_ratios on both split layers");
    const double ratio_sum = stitched.achieved_ratios.at({vhigh, in3}) + stitched.achieved_ratios.at({vhigh, in4});
    require(ratio_sum >= 1.0 - constants::split_ratio_eps.value,
            "combined achieved_ratios across In3.Cu + In4.Cu must be >= 1.0: " + std::to_string(ratio_sum));
    require(stitched.findings.empty(), "stitch_split_rails must report zero stack findings on split 6.8 A rail");

    board.rules.layers[in3].kind = LayerKind::plane;
    board.rules.layers[in3].regions = plan3.regions;
    board.rules.layers[in3].plane_net = vhigh;
    board.rules.layers[in4].kind = LayerKind::plane;
    board.rules.layers[in4].regions = plan4.regions;
    board.rules.layers[in4].plane_net = vhigh;
    std::vector<PinDrop> all_drops;
    all_drops.insert(all_drops.end(), plan3.drops.begin(), plan3.drops.end());
    all_drops.insert(all_drops.end(), plan4.drops.begin(), plan4.drops.end());
    all_drops.insert(all_drops.end(), stitched.extra_drops.begin(), stitched.extra_drops.end());
    const std::vector<Item> drop_copper = drop_items(board, all_drops);
    std::vector<Item> full_copper = drop_copper;
    full_copper.insert(full_copper.end(), stitched.stitches.begin(), stitched.stitches.end());

    const CheckReport full_check = verify(board, full_copper);
    require(full_check.ok(), "stitched parallel split power stack must pass verify cleanly: " + fault_summary(full_check));
    require(full_check.shorts.empty() && full_check.clearances.empty() && full_check.opens.empty() && full_check.pours.empty() && full_check.starved.empty(),
            "stitched parallel split power stack must have zero shorts, clearances, opens, pours, and starved findings");

    const CheckReport no_stitch_check = verify(board, drop_copper);
    require(!no_stitch_check.ok() && !no_stitch_check.pours.empty(),
            "removing all stitching vias from split 6.8 A rail must fail verify with a pour/stitching shortfall");

    Board guard_board = board;
    for (const Item& item : full_copper) guard_board.fixed.push_back(item);
    guard_board.validate();
    World guard_world(guard_board);
    PourGuard guard(guard_world, {in3, in4}, true, {}, {});
    const Item mid_via = via(guard_board, sig, {mid_x, mid_y});
    require(guard.admits(mid_via), "PourGuard on split stack must admit a single non-starving via in the middle");
    std::size_t admitted_fence = 0;
    bool rejected_fence = false;
    for (Nm y = unit; y <= split_h - unit; y += fence_step) {
        const Item picket = via(guard_board, sig, {mid_x, y});
        if (guard_world.conflict(picket)) continue;
        if (guard.admits(picket)) {
            guard_world.add(picket);
            ++admitted_fence;
        } else {
            rejected_fence = true;
            break;
        }
    }
    require(admitted_fence > 0 && rejected_fence,
            "PourGuard on split stack must admit initial vias and reject a picket fence starving both layers below combined 1.0 capacity");
}

void bus_skew_3w_meander_and_interpair() {
    using namespace fixture;
    const int gnd = 0;
    const std::size_t rear = four_layers - 1;
    const Nm bus_w = 36 * unit;
    const Nm bus_h = 24 * unit;
    const Nm x_start = 4 * unit;
    const Nm bus_tol = 25 * unit / 10;
    const Nm pair_bus_tol = 15 * unit / 10;

    Board se_board;
    se_board.outline = {0, 0, bus_w, bus_h};
    const Region gnd_region{gnd, {{0, 0}, {bus_w, 0}, {bus_w, bus_h}, {0, bus_h}}, 0, clearance, track_width, 0};
    se_board.rules.layers = {
        {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, core_gap},
        {"In1.Cu", LayerKind::plane, gnd, {gnd_region}, {}, inner_copper, core_gap},
        {"In2.Cu", LayerKind::plane, gnd, {gnd_region}, {}, inner_copper, core_gap},
        {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, 0},
    };
    se_board.rules.classes = {
        {"Default", track_width, clearance, 0},
        {"POWER", power_width, power_clear, 0},
        {"DIFF", pair_width, clearance, 0, pair_width, pair_gap},
    };
    se_board.rules.vias = {{"through", via_pad, via_drill, 0, rear}};
    se_board.rules.edge_clearance = edge_clear;
    se_board.rules.hole_clearance = hole_clear;
    se_board.rules.hole_spacing = hole_space;
    se_board.rules.least_track = least_track;
    se_board.rules.pad_vias = true;
    se_board.references = {gnd};
    se_board.nets = {{"GND", 1}, {"D0", 0, true}, {"D1", 0, true}, {"D2", 0, true}, {"D3", 0, true}};
    const std::array<Nm, 4> se_lens{10 * unit, 12 * unit, 14 * unit, 22 * unit};
    const std::array<Nm, 4> se_ys{4 * unit, 9 * unit, 14 * unit, 19 * unit};
    for (std::size_t i = 0; i < se_lens.size(); ++i) {
        const int net = static_cast<int>(i + 1);
        se_board.fixed.push_back(rect_pad(net, {x_start, se_ys[i]}, pad_half, pad_half, "U1." + std::to_string(i + 1), 0));
        se_board.fixed.push_back(rect_pad(net, {x_start + se_lens[i], se_ys[i]}, pad_half, pad_half, "U2." + std::to_string(i + 1), 0));
    }
    se_board.bus_matches.push_back({"BUS:SD", bus_tol, {{1}, {2}, {3}, {4}}});
    se_board.validate();

    World se_world(se_board);
    for (std::size_t i = 0; i < se_lens.size(); ++i) {
        const int net = static_cast<int>(i + 1);
        se_world.add(track(se_board, net, 0, {x_start, se_ys[i]}, {x_start + se_lens[i], se_ys[i]}));
    }
    const MeanderReport se_report = match_buses(se_world);
    require(se_report.groups == 1, "single-ended bus match must report 1 group");
    require(se_report.waves > 0, "single-ended bus match must insert trombone meander waves");
    require(se_report.added_length > 0, "single-ended bus match must add copper length");
    require(se_report.group_skews.size() == 1, "single-ended bus match must report one group skew entry");
    require(se_report.group_skews[0].skew_after < se_report.group_skews[0].skew_before,
            "single-ended bus skew must strictly decrease after meandering");
    require(se_report.group_skews[0].matched && se_report.group_skews[0].skew_after <= static_cast<double>(bus_tol),
            "single-ended bus skew must finish within 2.5 mm tolerance");
    const CheckReport se_check = verify(se_board, se_world.routed());
    require(se_check.ok(), "meandered single-ended bus must pass verify cleanly: " + fault_summary(se_check));
    require(se_check.shorts.empty() && se_check.clearances.empty() && se_check.splits.empty() && se_check.bus_skews.empty(),
            "meandered single-ended bus must have zero shorts, clearances, split crossings, and bus_skews");

    Board dp_board = se_board;
    dp_board.fixed.clear();
    dp_board.bus_matches.clear();
    dp_board.nets = {{"GND", 1}, {"P0", 2, true}, {"N0", 2, true}, {"P1", 2, true}, {"N1", 2, true}};
    const int p0 = 1, n0 = 2, p1 = 3, n1 = 4;
    dp_board.pairs.insert({p0, n0});
    dp_board.pairs.insert({p1, n1});
    dp_board.pair_skew["P0"] = pair_skew;
    dp_board.pair_skew["P1"] = pair_skew;
    const Nm d_pair = pair_width + pair_gap;
    const Nm dp_pad_h = pair_width / 2;
    const Nm short_len = 14 * unit;
    const Nm long_len = 20 * unit;
    const Nm pair0_y = 7 * unit;
    const Nm pair1_y = 17 * unit;
    dp_board.fixed.push_back(rect_pad(p0, {x_start, pair0_y}, pad_half, dp_pad_h, "U1.1", 0));
    dp_board.fixed.push_back(rect_pad(n0, {x_start, pair0_y + d_pair}, pad_half, dp_pad_h, "U1.2", 0));
    dp_board.fixed.push_back(rect_pad(p0, {x_start + short_len, pair0_y}, pad_half, dp_pad_h, "J1.1", 0));
    dp_board.fixed.push_back(rect_pad(n0, {x_start + short_len, pair0_y + d_pair}, pad_half, dp_pad_h, "J1.2", 0));
    dp_board.fixed.push_back(rect_pad(p1, {x_start, pair1_y}, pad_half, dp_pad_h, "U1.3", 0));
    dp_board.fixed.push_back(rect_pad(n1, {x_start, pair1_y + d_pair}, pad_half, dp_pad_h, "U1.4", 0));
    dp_board.fixed.push_back(rect_pad(p1, {x_start + long_len, pair1_y}, pad_half, dp_pad_h, "J1.3", 0));
    dp_board.fixed.push_back(rect_pad(n1, {x_start + long_len, pair1_y + d_pair}, pad_half, dp_pad_h, "J1.4", 0));
    dp_board.bus_matches.push_back({"PAIR_BUS:LVDS", pair_bus_tol, {{p0, n0}, {p1, n1}}});
    dp_board.validate();

    World dp_world(dp_board);
    dp_world.add(track(dp_board, p0, 0, {x_start, pair0_y}, {x_start + short_len, pair0_y}));
    dp_world.add(track(dp_board, n0, 0, {x_start, pair0_y + d_pair}, {x_start + short_len, pair0_y + d_pair}));
    dp_world.add(track(dp_board, p1, 0, {x_start, pair1_y}, {x_start + long_len, pair1_y}));
    dp_world.add(track(dp_board, n1, 0, {x_start, pair1_y + d_pair}, {x_start + long_len, pair1_y + d_pair}));
    const MeanderReport dp_report = match_buses(dp_world);
    require(dp_report.groups == 1 && dp_report.waves > 0 && dp_report.added_length > 0,
            "inter-pair LVDS bus match must meander the shorter differential pair");
    require(dp_report.group_skews.size() == 1 && dp_report.group_skews[0].skew_after < dp_report.group_skews[0].skew_before,
            "inter-pair LVDS bus skew must strictly decrease");
    const CheckReport dp_check = verify(dp_board, dp_world.routed());
    require(dp_check.ok() && dp_check.bus_skews.empty(),
            "meandered inter-pair LVDS bus must pass verify cleanly: " + fault_summary(dp_check));
    const double intra_skew = std::abs(net_copper_length(dp_world, p0) - net_copper_length(dp_world, n0));
    require(intra_skew <= static_cast<double>(dp_board.skew_of(p0, n0)),
            "intra-pair skew of meandered P0/N0 must remain within its pair skew tolerance");
}

void butt_joint_closure_and_clean_corners() {
    using namespace fixture;
    const int sig_butt = 0, sig_clean = 1;
    Board board;
    board.outline = {0, 0, board_w, board_h};
    board.rules.layers = {
        {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, core_gap},
        {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, 0},
    };
    board.rules.classes = {{"Default", track_width, clearance, 0}};
    board.rules.vias = {{"through", via_pad, via_drill, 0, 1}};
    board.rules.edge_clearance = edge_clear;
    board.rules.hole_clearance = hole_clear;
    board.rules.hole_spacing = hole_space;
    board.rules.least_track = least_track;
    board.rules.pad_vias = true;
    board.nets = {{"SIG_BUTT", 0}, {"SIG_CLEAN", 0}};
    board.fixed.push_back(rect_pad(sig_butt, {power_x0, butt_y}, pad_half, pad_half, "U1.1", 0));
    board.fixed.push_back(rect_pad(sig_butt, {butt_x4, butt_y}, pad_half, pad_half, "U2.1", 0));
    board.fixed.push_back(rect_pad(sig_clean, {power_x0, clean_y0}, pad_half, pad_half, "U3.1", 0));
    board.fixed.push_back(rect_pad(sig_clean, {butt_x4, clean_y2}, pad_half, pad_half, "U4.1", 0));
    board.validate();
    World world(board);
    world.add(track(board, sig_butt, 0, {power_x0, butt_y}, {butt_x1, butt_y}));
    world.add(track(board, sig_butt, 0, {butt_x1 + butt_col_gap, butt_y}, {butt_x2, butt_y}));
    world.add(track(board, sig_butt, 0, {butt_x2, butt_y}, {butt_x3, butt_y}));
    world.add(track(board, sig_butt, 0, {butt_x3 + butt_lat_dx, butt_y + butt_lat_dy}, {butt_x4, butt_y + butt_lat_dy}));
    world.add(track(board, sig_clean, 0, {power_x0, clean_y0}, {via_one_x, clean_y0}));
    world.add(track(board, sig_clean, 0, {via_one_x, clean_y0}, {via_one_x, clean_y1}));
    world.add(track(board, sig_clean, 0, {via_one_x, clean_y1}, {dup_end_x, clean_y2}));
    world.add(track(board, sig_clean, 0, {dup_end_x, clean_y2}, {butt_x4, clean_y2}));
    RunSetup setup;
    setup.search.pitch = search_pitch;
    setup.resume = true;
    setup.tidy = false;
    const RunReport run = route_all(world, setup);
    require(run.complete(), "butt-joint and clean-corner board must remain fully connected");
    const std::vector<Item> routed = world.routed();
    std::vector<Item> butt_tracks, clean_tracks;
    for (const Item& item : routed) {
        if (item.kind != ItemKind::track || item.shape.count < 2) continue;
        if (item.net == sig_butt) butt_tracks.push_back(item);
        if (item.net == sig_clean) clean_tracks.push_back(item);
    }
    require(clean_tracks.size() == four_layers, "clean 90/45 corners must receive zero false bridges: got " + std::to_string(clean_tracks.size()));
    require(!butt_tracks.empty(), "SIG_BUTT must retain routed copper");
    const auto seg_dist = [](Point p, Point a, Point b) {
        const double dx = static_cast<double>(b.x - a.x), dy = static_cast<double>(b.y - a.y);
        const double len2 = dx * dx + dy * dy;
        if (len2 <= 0.0) return length_of(p, a);
        const double t = std::clamp((static_cast<double>(p.x - a.x) * dx + static_cast<double>(p.y - a.y) * dy) / len2, 0.0, 1.0);
        return std::hypot(static_cast<double>(p.x) - (static_cast<double>(a.x) + t * dx),
                          static_cast<double>(p.y) - (static_cast<double>(a.y) + t * dy));
    };
    const auto center_linked = [&](const Item& a, const Item& b) {
        const Point a0 = a.shape.core[0], a1 = a.shape.core[1], b0 = b.shape.core[0], b1 = b.shape.core[1];
        return a0 == b0 || a0 == b1 || a1 == b0 || a1 == b1 ||
               seg_dist(a0, b0, b1) <= 1.0 || seg_dist(a1, b0, b1) <= 1.0 ||
               seg_dist(b0, a0, a1) <= 1.0 || seg_dist(b1, a0, a1) <= 1.0;
    };
    std::vector<std::size_t> comp(butt_tracks.size());
    for (std::size_t i = 0; i < comp.size(); ++i) comp[i] = i;
    const auto root = [&](std::size_t x) {
        while (comp[x] != x) x = comp[x] = comp[comp[x]];
        return x;
    };
    for (std::size_t i = 0; i < butt_tracks.size(); ++i) {
        require(2 * butt_tracks[i].shape.radius >= track_width, "butt-joint closure must preserve minimum track width");
        for (std::size_t j = i + 1; j < butt_tracks.size(); ++j)
            if (center_linked(butt_tracks[i], butt_tracks[j])) comp[root(i)] = root(j);
    }
    for (std::size_t i = 0; i < butt_tracks.size(); ++i)
        for (std::size_t j = i + 1; j < butt_tracks.size(); ++j)
            if (touching(butt_tracks[i].shape, butt_tracks[j].shape))
                require(root(i) == root(j), "every touching pair on SIG_BUTT must share centerline connectivity after butt-joint closure");
    const CheckReport clean = verify(board, routed);
    require(fault_summary(clean).empty(), "butt-joint closure board must pass verify cleanly: " + fault_summary(clean));
}

void micro_triangle_collapse_and_anchored_acute_heal() {
    using namespace fixture;
    const int sig = 0;
    Board board;
    board.outline = {0, 0, board_w, board_h};
    board.rules.layers = {
        {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, core_gap},
        {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, 0},
    };
    board.rules.classes = {{"Default", track_width, clearance, 0}};
    board.rules.vias = {{"through", via_pad, via_drill, 0, 1}};
    board.rules.edge_clearance = edge_clear;
    board.rules.hole_clearance = hole_clear;
    board.rules.hole_spacing = hole_space;
    board.rules.least_track = least_track;
    board.rules.pad_vias = true;
    board.nets = {{"SIG_LOOP", 0}};
    board.fixed.push_back(rect_pad(sig, {power_x0, track_row_y}, pad_half, pad_half, "U1.1", 0));
    board.fixed.push_back(rect_pad(sig, {tri_pad_x, track_row_y}, pad_half, pad_half, "U2.1", 0));
    board.fixed.push_back(rect_pad(sig, {power_x1, track_row_y}, pad_half, pad_half, "U3.1", 0));
    board.fixed.push_back(rect_pad(sig, {tri_dst_x, tri_dst_y}, pad_half, pad_half, "U4.1", 0));
    board.validate();
    World world(board);
    const Point tri_a{tri_x, track_row_y};
    const Point tri_b{tri_x + tri_step, track_row_y};
    const Point tri_c{tri_x + tri_step, track_row_y + tri_step};
    world.add(track(board, sig, 0, {power_x0, track_row_y}, tri_a));
    world.add(track(board, sig, 0, tri_a, tri_b));
    world.add(track(board, sig, 0, tri_b, tri_c));
    world.add(track(board, sig, 0, tri_a, tri_c));
    world.add(track(board, sig, 0, tri_b, {tri_pad_x, track_row_y}));
    world.add(track(board, sig, 0, {tri_pad_x, track_row_y}, {power_x1, track_row_y}));
    world.add(track(board, sig, 0, {tri_pad_x, track_row_y}, {tri_branch_x, tri_branch_y}));
    world.add(track(board, sig, 0, {tri_branch_x, tri_branch_y}, {tri_branch_x, tri_dst_y}));
    world.add(track(board, sig, 0, {tri_branch_x, tri_dst_y}, {tri_dst_x, tri_dst_y}));
    RunSetup setup;
    setup.search.pitch = search_pitch;
    setup.resume = true;
    setup.tidy = false;
    const RunReport run = route_all(world, setup);
    require(run.complete(), "micro-triangle and anchored-acute board must remain fully connected");
    const std::vector<Item> routed = world.routed();
    for (const Item& item : routed) {
        if (item.kind != ItemKind::track || item.shape.count < 2) continue;
        require(length_of(item.shape.core[0], item.shape.core[1]) >= constants::min_split_gap.value,
                "micro-triangle collapse must leave zero sub-50 um track segments");
    }
    for (std::size_t i = 0; i < routed.size(); ++i) {
        const Item& a = routed[i];
        if (a.kind != ItemKind::track || a.shape.count < 2) continue;
        for (std::size_t j = i + 1; j < routed.size(); ++j) {
            const Item& b = routed[j];
            if (b.kind != ItemKind::track || b.shape.count < 2 || b.net != a.net || b.first != a.first) continue;
            for (std::size_t ea = 0; ea < 2; ++ea)
                for (std::size_t eb = 0; eb < 2; ++eb) {
                    if (a.shape.core[ea] != b.shape.core[eb]) continue;
                    const Point v = a.shape.core[ea];
                    const Point oa = a.shape.core[1 - ea], ob = b.shape.core[1 - eb];
                    require(vec_dot(v, oa, ob) <= 0, "micro-triangle and anchored acute bend must heal to zero acute vertices");
                }
        }
    }
    const CheckReport clean = verify(board, routed);
    require(fault_summary(clean).empty(), "healed micro-triangle board must pass verify cleanly: " + fault_summary(clean));
}

void truthful_plane_net_least_width_summary() {
    using namespace fixture;
    const int gnd = 0, v3v3 = 1;
    Board board = make_six_layer_board(gnd, v3v3);
    board.nets = {{"GND", 1}, {"V3V3", 1}};
    const Region full_gnd{gnd, {{guard_inset, guard_inset}, {board_w - guard_inset, guard_inset}, {board_w - guard_inset, board_h - guard_inset}, {guard_inset, board_h - guard_inset}}, 1, power_clear, power_width};
    const Region full_v3{v3v3, {{guard_inset, guard_inset}, {board_w - guard_inset, guard_inset}, {board_w - guard_inset, board_h - guard_inset}, {guard_inset, board_h - guard_inset}}, 1, power_clear, power_width};
    board.rules.layers[1].regions = {full_gnd};
    board.rules.layers[pwr_layer].regions = {full_v3};
    board.rules.layers[four_layers].regions = {full_gnd};
    board.fixed.push_back(rect_pad(gnd, {power_x0, power_y}, pad_half, pad_half, "U1.1", 0));
    board.fixed.push_back(rect_pad(v3v3, {power_x1, power_y}, pad_half, pad_half, "U2.1", 0));
    board.validate();
    World world(board);
    const Point gnd_via{power_x0 + unit, power_y};
    const Point v3_via{power_x1 - unit, power_y};
    Item narrow_track = track(board, gnd, 0, {power_x0, power_y}, gnd_via);
    narrow_track.shape = capsule({power_x0, power_y}, gnd_via, narrow_drop_w / 2);
    world.add(narrow_track);
    world.add(via(board, gnd, gnd_via));
    world.add(track(board, v3v3, 0, {power_x1, power_y}, v3_via));
    world.add(via(board, v3v3, v3_via));
    RunSetup setup;
    setup.search.pitch = search_pitch;
    setup.resume = true;
    setup.tidy = false;
    const RunReport run = route_all(world, setup);
    require(run.complete(), "plane-net least_width test board must complete");
    Nm gnd_least = 0, v3_least = 0;
    for (const NetOutcome& outcome : run.nets) {
        if (outcome.net == gnd) gnd_least = outcome.least_width;
        if (outcome.net == v3v3) v3_least = outcome.least_width;
    }
    require(gnd_least == narrow_drop_w, "plane net GND must truthfully report its narrowed drop width: got " + std::to_string(gnd_least));
    require(v3_least == power_width, "plane net V3V3 must truthfully report its full class width: got " + std::to_string(v3_least));
    const std::string text = run.summary(board);
    require(text.find("nets with a neck narrower than their class width: 1\n") != std::string::npos,
            "RunReport::summary must report 1 necked plane net: " + text);
    const CheckReport clean = verify(board, world.routed());
    require(fault_summary(clean).empty(), "plane-net least_width board must pass verify cleanly: " + fault_summary(clean));
}

void pour_guard_progressive_dinic_and_cache_equivalence() {
    using namespace fixture;
    const int gnd = 0, pwr = 1, dp = 2, dn = 2 + 1, sig_a = 2 + 2, sig_b = 2 + 2 + 1;
    Board board = make_six_layer_board(gnd, pwr);
    board.nets = {{"GND", 1}, {"V3V3", 1}, {"DP", 2}, {"DN", 2}, {"SIG_A", 0}, {"SIG_B", 0}};
    board.pairs.insert({dp, dn});
    board.rules.layers[pwr_layer].regions = {Region{pwr, {{guard_inset, guard_inset}, {board_w - guard_inset, guard_inset}, {board_w - guard_inset, board_h - guard_inset}, {guard_inset, board_h - guard_inset}}, 1, power_clear, power_width}};
    board.fixed.push_back(rect_pad(pwr, {power_x0, power_y}, heavy_pad_half, heavy_pad_half, "U1.1", 0));
    board.fixed.push_back(rect_pad(pwr, {power_x1, power_y}, heavy_pad_half, heavy_pad_half, "U2.1", 0));
    board.fixed.push_back(rect_pad(dp, {power_x0, sig_y0}, pad_half, pad_half, "U3.1", 0));
    board.fixed.push_back(rect_pad(dp, {power_x1, sig_y0}, pad_half, pad_half, "U4.1", bot_layer));
    board.fixed.push_back(rect_pad(dn, {power_x0, sig_y0 + unit}, pad_half, pad_half, "U3.2", 0));
    board.fixed.push_back(rect_pad(dn, {power_x1, sig_y0 + unit}, pad_half, pad_half, "U4.2", bot_layer));
    board.pin_current["U1.1"] = heavy_amps;
    board.pin_current["U2.1"] = -heavy_amps;
    board.validate();

    World world(board);
    world.verify_guard();
    PourGuard guard(world, {pwr_layer}, true);
    guard.verify_caches(true);
    require(guard.pours() == 1, "single-layer power pour must register 1 pour");

    const ViaKind& vk = board.rules.vias.front();
    const Nm pair_apart = std::max({vk.pad + clearance, vk.drill + hole_space, (vk.drill + vk.pad) / 2 + hole_clear}) + static_cast<Nm>(constants::pair_via_margin.value);
    const Nm giant_radius = (pair_apart + vk.pad) / 2;
    const Nm giant_drill = vk.drill + pair_apart;

    const auto make_giant = [&](int net, Point at) -> Item {
        return {ItemKind::via, net, 0, bot_layer, disc(at, giant_radius), giant_drill, {}, 0};
    };

    for (Nm dx = -unit; dx <= unit; dx += search_pitch * 2) {
        const Point open_pt{wall_x + dx, power_y};
        require(guard.admits(via(board, sig_a, open_pt)), "open copper single via must be admitted with verify_caches");
        require(guard.admits(via(board, sig_b, open_pt)), "repeat site on another signal net must match cached verdict");
        require(guard.admits(make_giant(dp, open_pt)), "giant diff-pair probe disc on open copper must be admitted with pair-disc slack");
    }

    const Point near_src{power_x0 + heavy_pad_half - via_pad / 2, power_y};
    const Point near_snk{power_x1 - heavy_pad_half + via_pad / 2, power_y};
    const bool src_ok = guard.admits(via(board, sig_a, near_src));
    const bool snk_ok = guard.admits(via(board, sig_a, near_snk));
    require(src_ok == guard.admits(via(board, sig_b, near_src)), "boundary hole near source pin must produce consistent verified verdict");
    require(snk_ok == guard.admits(via(board, sig_b, near_snk)), "boundary hole near sink pin must produce consistent verified verdict");

    std::vector<std::size_t> fence_ids;
    for (Nm y = guard_inset + unit; y <= board_h - guard_inset - unit; y += via_pad + hole_space) {
        if (std::abs(y - power_y) <= unit) continue;
        const Item f = via(board, sig_a, {wall_x, y});
        if (guard.admits(f)) fence_ids.push_back(world.add(f));
    }
    require(!fence_ids.empty(), "partial fence vias must be placed to force narrow corridor");
    const bool mid_probe_1 = guard.admits(via(board, sig_a, {wall_x, power_y}));
    const bool mid_probe_2 = guard.admits(via(board, sig_b, {wall_x, power_y}));
    require(mid_probe_1 == mid_probe_2, "choke corridor single via must produce deterministic verified verdict");
    const bool giant_probe_1 = guard.admits(make_giant(dp, {wall_x, power_y}));
    const bool giant_probe_2 = guard.admits(make_giant(dn, {wall_x, power_y}));
    require(giant_probe_1 == giant_probe_2, "choke corridor giant probe must produce deterministic verified verdict");

    bool refused_any = false;
    std::vector<std::size_t> choke_ids;
    for (Nm y = power_y - unit; y <= power_y + unit; y += search_pitch * 2) {
        const Item v = via(board, sig_a, {wall_x, y});
        if (guard.admits(v)) choke_ids.push_back(world.add(v));
        else refused_any = true;
    }
    require(refused_any, "sealing the power corridor completely must be refused by PourGuard");
    require(guard.holds(pwr), "PourGuard must still hold ampacity after admitting only safe choke vias");
    for (const std::size_t id : choke_ids) world.remove(id);
    for (const std::size_t id : fence_ids) world.remove(id);
    require(guard.admits(via(board, sig_a, {wall_x, power_y})), "removing choke vias must invalidate block_safe and restore admission");

    RunSetup setup;
    setup.search.pitch = search_pitch;
    const RunReport run = route_all(world, setup);
    require(run.joined == run.links, "diff-pair + power board must route cleanly with world.verify_guard() active");

    const std::size_t in3 = 2 + 1, in4 = four_layers, bot8 = four_layers + 2 + 1;
    const Nm split_w = 2 * board_w - 2 * four_layers * unit + four_layers * unit;
    const Nm split_h = board_h;
    const Nm src_x = 2 * four_layers * unit - 2 * unit;
    const Nm snk_x = split_w - src_x;
    const Nm mid_x = split_w / 2;
    const Nm mid_y = split_h / 2;
    const double high_amps = branch_total * four_layers + branch_half;
    const double half_share = 1.0 / 2.0;

    Board pboard;
    pboard.outline = {0, 0, split_w, split_h};
    const Region gnd_full{gnd, {{0, 0}, {split_w, 0}, {split_w, split_h}, {0, split_h}}, 0, power_clear, power_width, 0};
    pboard.rules.layers = {
        {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, core_gap},
        {"In1.Cu", LayerKind::plane, gnd, {gnd_full}, {}, inner_copper, core_gap},
        {"In2.Cu", LayerKind::signal, no_net, {}, {}, inner_copper, core_gap},
        {"In3.Cu", LayerKind::signal, no_net, {}, {}, inner_copper, core_gap},
        {"In4.Cu", LayerKind::signal, no_net, {}, {}, inner_copper, core_gap},
        {"In5.Cu", LayerKind::signal, no_net, {}, {}, inner_copper, core_gap},
        {"In6.Cu", LayerKind::plane, gnd, {gnd_full}, {}, inner_copper, core_gap},
        {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, 0},
    };
    pboard.rules.classes = {{"Default", track_width, clearance, 0}, {"POWER", power_width, power_clear, 0}};
    pboard.rules.vias = {{"through", via_pad, via_drill, 0, bot8}};
    pboard.rules.edge_clearance = edge_clear;
    pboard.rules.hole_clearance = hole_clear;
    pboard.rules.hole_spacing = hole_space;
    pboard.rules.least_track = least_track;
    pboard.rules.pad_vias = true;
    pboard.references = {gnd};
    pboard.nets = {{"GND", 1}, {"+VHIGH", 1}, {"SIG_1", 0}, {"SIG_2", 0}};
    pboard.fixed.push_back(rect_pad(pwr, {src_x, mid_y}, heavy_pad_half, heavy_pad_half, "J1.1", 0));
    pboard.fixed.push_back(rect_pad(pwr, {snk_x, mid_y}, heavy_pad_half, heavy_pad_half, "U1.1", 0));
    pboard.pin_current["J1.1"] = high_amps;
    pboard.pin_current["U1.1"] = -high_amps;
    pboard.validate();

    const Nm pcell = static_cast<Nm>(constants::power_cell.value);
    const PlanRules prules{power_clear, power_width, true};
    const PowerVariant pvar = power_variant(0);
    const World base_pw(pboard);
    const PowerSite ps3 = power_site(base_pw, {pwr}, pcell, prules, {in3, in4});
    const PowerPlan pp3 = plan_power(base_pw, ps3, in3, {pwr}, pcell, pvar, prules, {{pwr, half_share}});
    PowerSite ps4 = ps3;
    for (const PinDrop& drop : pp3.drops) ps4.dropped_pins[drop.pin] = drop.vias;
    for (Item& item : drop_items(pboard, pp3.drops)) ps4.held.push_back(std::move(item));
    const PowerPlan pp4 = plan_power(base_pw, ps4, in4, {pwr}, pcell, pvar, prules, {{pwr, half_share}});
    const SplitStitch pst = stitch_split_rails(pboard, {pp3, pp4}, {{pwr, {in3, in4}}}, {{{pwr, in3}, half_share}, {{pwr, in4}, half_share}}, prules);
    pboard.rules.layers[in3].kind = LayerKind::plane;
    pboard.rules.layers[in3].regions = pp3.regions;
    pboard.rules.layers[in3].plane_net = pwr;
    pboard.rules.layers[in4].kind = LayerKind::plane;
    pboard.rules.layers[in4].regions = pp4.regions;
    pboard.rules.layers[in4].plane_net = pwr;
    for (const Item& item : drop_items(pboard, pp3.drops)) pboard.fixed.push_back(item);
    for (const Item& item : drop_items(pboard, pp4.drops)) pboard.fixed.push_back(item);
    for (const Item& item : drop_items(pboard, pst.extra_drops)) pboard.fixed.push_back(item);
    for (const Item& item : pst.stitches) pboard.fixed.push_back(item);
    pboard.validate();

    World pworld(pboard);
    PourGuard pguard(pworld, {in3, in4}, true);
    pguard.verify_caches(true);
    const int psig1 = 2, psig2 = 2 + 1;
    const Item pv1 = via(pboard, psig1, {mid_x, mid_y});
    const Item pv2 = via(pboard, psig2, {mid_x, mid_y});
    const Item pv_own = via(pboard, pwr, {mid_x, mid_y});
    require(pguard.admits(pv1), "parallel PourGuard must admit signal 1 via with verify_caches");
    require(pguard.admits(pv2), "parallel PourGuard must share normalized cache entry for signal 2 via and pass verify_caches");
    require(pguard.admits(pv_own), "parallel PourGuard must keep own-net via distinct from normalized signal cache");

    bool p_refused = false;
    for (Nm y = unit; y <= split_h - unit; y += via_pad + hole_space) {
        const Item v1 = via(pboard, psig1, {mid_x, y});
        const Item v2 = via(pboard, psig2, {mid_x, y});
        const bool ok1 = pguard.admits(v1);
        const bool ok2 = pguard.admits(v2);
        require(ok1 == ok2, "normalized parallel cache must agree between distinct signal nets at every fence step");
        if (ok1) pworld.add(v1);
        else p_refused = true;
    }
    require(p_refused, "parallel PourGuard must refuse signal fence once combined parallel headroom is exhausted");
    require(pguard.holds(pwr), "parallel PourGuard must preserve combined parallel ampacity");
}

void wide_track_overlapping_cluster_cleanup() {
    using namespace fixture;
    const int pwr = 0;
    Board board;
    board.outline = {0, 0, board_w, board_h};
    board.rules.layers = {
        {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, core_gap},
        {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, 0},
    };
    board.rules.classes = {
        {"Default", track_width, clearance, 0},
        {"POWER", wide_cluster_w, power_clear, 0},
    };
    board.rules.vias = {{"through", via_pad, via_drill, 0, 1}};
    board.rules.edge_clearance = edge_clear;
    board.rules.hole_clearance = hole_clear;
    board.rules.hole_spacing = hole_space;
    board.rules.least_track = least_track;
    board.rules.pad_vias = true;
    board.nets = {{"PWR_BUS", 1}};
    board.fixed.push_back(rect_pad(pwr, {power_x0, power_y}, pad_half, pad_half, "U1.1", 0));
    board.fixed.push_back(rect_pad(pwr, {via_two_x, power_y}, pad_half, pad_half, "U2.1", 0));
    board.fixed.push_back(rect_pad(pwr, {via_two_x, wide_pin_y2}, pad_half, pad_half, "U2.2", 0));
    board.fixed.push_back(rect_pad(pwr, {wide_dst_x, wide_dst_y}, pad_half, pad_half, "U3.1", 0));
    board.fixed.push_back(rect_pad(pwr, {wide_graze_x0, clean_y0}, pad_half, pad_half, "U4.1", 0));
    board.validate();
    World world(board);
    world.add(track(board, pwr, 0, {power_x0, power_y}, {wide_gap_x, power_y}));
    world.add(track(board, pwr, 0, {power_x0, power_y}, {wide_gap_x, power_y}));
    world.add(track(board, pwr, 0, {via_two_x, power_y}, {via_two_x, wide_pin_y2}));
    world.add(track(board, pwr, 0, {wide_graze_x0, clean_y0}, {wide_graze_x0, wide_graze_y}));
    world.add(track(board, pwr, 0, {wide_graze_x0, wide_graze_y}, {via_two_x, wide_graze_y}));
    world.add(track(board, pwr, 0, {via_two_x, power_y}, {via_two_x + tri_step, power_y}));
    world.add(track(board, pwr, 0, {via_two_x + tri_step, power_y}, {via_two_x + tri_step, power_y + tri_step}));
    world.add(track(board, pwr, 0, {via_two_x, power_y}, {via_two_x + tri_step, power_y + tri_step}));
    world.add(track(board, pwr, 0, {via_two_x, wide_pin_y2}, {wide_spear_x, wide_pin_y2}));
    world.add(track(board, pwr, 0, {wide_spear_x, wide_pin_y2}, {wide_turn_x, wide_turn_y}));
    world.add(track(board, pwr, 0, {wide_turn_x, wide_turn_y}, {wide_turn_x, wide_dst_y}));
    world.add(track(board, pwr, 0, {wide_turn_x, wide_dst_y}, {wide_dst_x, wide_dst_y}));
    RunSetup setup;
    setup.search.pitch = search_pitch;
    setup.resume = true;
    setup.tidy = false;
    const RunReport run = route_all(world, setup);
    require(run.complete(), "wide-track overlapping cluster must remain fully connected after cleanup");
    const std::vector<Item> routed = world.routed();
    std::set<std::tuple<int, std::size_t, Nm, Nm, Nm, Nm>> seen;
    for (const Item& item : routed) {
        if (item.kind != ItemKind::track || item.shape.count < 2) continue;
        const Point p0 = item.shape.core[0], p1 = item.shape.core[1];
        require(length_of(p0, p1) >= constants::min_split_gap.value, "wide-track cluster cleanup must leave zero segments under 0.05 mm");
        const bool swap = p1.x < p0.x || (p1.x == p0.x && p1.y < p0.y);
        const Point lo = swap ? p1 : p0, hi = swap ? p0 : p1;
        require(seen.insert({item.net, item.first, lo.x, lo.y, hi.x, hi.y}).second, "wide-track cluster cleanup must leave zero duplicate segments");
    }
    for (std::size_t i = 0; i < routed.size(); ++i) {
        const Item& a = routed[i];
        if (a.kind != ItemKind::track || a.shape.count < 2) continue;
        for (std::size_t j = i + 1; j < routed.size(); ++j) {
            const Item& b = routed[j];
            if (b.kind != ItemKind::track || b.shape.count < 2 || b.net != a.net || b.first != a.first) continue;
            for (std::size_t ea = 0; ea < 2; ++ea)
                for (std::size_t eb = 0; eb < 2; ++eb) {
                    if (a.shape.core[ea] != b.shape.core[eb]) continue;
                    const Point v = a.shape.core[ea];
                    const Point oa = a.shape.core[1 - ea], ob = b.shape.core[1 - eb];
                    require(vec_dot(v, oa, ob) <= 0, "wide-track cluster cleanup must leave zero acute vertices");
                }
        }
    }
    const CheckReport clean = verify(board, routed);
    require(fault_summary(clean).empty(), "wide-track cluster cleanup must pass verify cleanly: " + fault_summary(clean));
}

void snap_via_center_and_heal_acute_preservation() {
    using namespace fixture;
    const int sig = 0;
    Board board;
    board.outline = {0, 0, board_w, board_h};
    board.rules.layers = {
        {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, core_gap},
        {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, 0},
    };
    board.rules.classes = {{"Default", track_width, clearance, 0}};
    board.rules.vias = {{"through", via_pad, via_drill, 0, 1}};
    board.rules.edge_clearance = edge_clear;
    board.rules.hole_clearance = hole_clear;
    board.rules.hole_spacing = hole_space;
    board.rules.least_track = least_track;
    board.rules.pad_vias = true;
    board.nets = {{"SIG_VIA", 0}};
    board.fixed.push_back(rect_pad(sig, {power_x0, track_row_y}, pad_half, pad_half, "U1.1", 0));
    board.fixed.push_back(rect_pad(sig, {power_x1, track_row_y}, pad_half, pad_half, "U2.1", 0));
    board.fixed.push_back(rect_pad(sig, {tri_dst_x, clean_y0}, pad_half, pad_half, "U3.1", 0));
    board.validate();
    World world(board);
    world.add(track(board, sig, 0, {power_x0, track_row_y + via_off_52}, {via_one_x, track_row_y + via_off_52}));
    world.add(via(board, sig, {via_one_x, track_row_y}));
    world.add(track(board, sig, 1, {via_one_x, track_row_y}, {via_two_x, track_row_y}));
    world.add(via(board, sig, {via_two_x, track_row_y}));
    world.add(track(board, sig, 0, {via_two_x, track_row_y + via_off_40}, {power_x1, track_row_y + via_off_40}));
    world.add(track(board, sig, 0, {via_two_x, track_row_y + via_off_40}, {tri_dst_x, clean_y0 + via_off_40}));
    RunSetup setup;
    setup.search.pitch = search_pitch;
    setup.resume = true;
    setup.tidy = false;
    const RunReport run = route_all(world, setup);
    require(run.complete(), "via-center preservation board must remain fully connected");
    const std::vector<Item> routed = world.routed();
    std::size_t via_count = 0;
    for (const Item& v : routed) {
        if (v.kind != ItemKind::via || v.net != sig) continue;
        ++via_count;
        const bool centered = std::any_of(routed.begin(), routed.end(), [&](const Item& seg) {
            return seg.kind == ItemKind::track && seg.shape.count >= 2 && seg.net == sig && seg.first == 0 &&
                   (seg.shape.core[0] == v.shape.core[0] || seg.shape.core[1] == v.shape.core[0]);
        });
        require(centered, "every 0.45 mm via must retain an F.Cu track endpoint centered exactly on its center after heal_acute_bends");
    }
    require(via_count == 2, "both vias must be preserved on SIG_VIA");
    const CheckReport clean = verify(board, routed);
    require(fault_summary(clean).empty(), "via-center preservation board must pass verify cleanly: " + fault_summary(clean));
}

void narrow_pad_vip_inset_plane_drop() {
    using namespace fixture;
    const int gnd = 0;
    const std::size_t rear = four_layers - 1;
    Board board;
    board.outline = {0, 0, board_w, board_h};
    board.rules.layers = {
        {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, core_gap},
        {"In1.Cu", LayerKind::plane, gnd, {{gnd, {{0, 0}, {board_w, 0}, {board_w, board_h}, {0, board_h}}, 0, clearance, track_width, 0}}, {}, inner_copper, core_gap},
        {"In2.Cu", LayerKind::plane, gnd, {{gnd, {{0, 0}, {board_w, 0}, {board_w, board_h}, {0, board_h}}, 0, clearance, track_width, 0}}, {}, inner_copper, core_gap},
        {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, 0},
    };
    board.rules.classes = {{"Default", track_width, clearance, 0}};
    board.rules.vias = {{"through", via_pad, via_drill, 0, rear}};
    board.rules.edge_clearance = edge_clear;
    board.rules.hole_clearance = hole_clear;
    board.rules.hole_spacing = hole_space;
    board.rules.least_track = least_track;
    board.rules.pad_vias = true;
    board.references = {gnd};
    board.nets = {{"GND", 0}};
    const Point pad_c{wall_x, branch_mid_y};
    board.fixed.push_back(rect_pad(gnd, pad_c, narrow_vip_w / 2, narrow_vip_h / 2, "U1.1", 0));
    board.validate();
    World world(board);
    const Nm dam = static_cast<Nm>(constants::pad_mask_dam.value);
    const Nm vip_inset = static_cast<Nm>(constants::vip_edge_inset.value);
    require(!world.has_pad_mask_dam(via(board, gnd, pad_c), dam, vip_inset),
            "0.45 mm via dead-center in 0.532 mm pad leaves 0.041 mm inset and must fail 0.050 mm vip_edge_inset check");
    SearchSetup ss;
    ss.pitch = search_pitch;
    ss.strict_dam = true;
    const SearchResult drop = find_plane_drop(world, ss, gnd, {0});
    require(drop.path.has_value(), "find_plane_drop on narrow 0.532 mm pad with strict_dam must succeed: " + drop.note);
    bool found_via = false;
    for (const Item& item : drop.path->items) {
        if (item.kind != ItemKind::via) continue;
        found_via = true;
        require(apart(item.shape, board.fixed.front().shape, 0), "plane-drop via on 0.532 mm pad must drop strictly outside the pad");
        require(apart(item.shape, board.fixed.front().shape, dam), "plane-drop via on 0.532 mm pad must preserve at least 0.12 mm solder-mask dam");
    }
    require(found_via, "find_plane_drop must place a via");
    const CheckReport clean = verify(board, drop.path->items);
    require(fault_summary(clean).empty(), "narrow 0.532 mm pad plane drop must pass verify cleanly: " + fault_summary(clean));
}

void redundant_pair_bridge_chiral_zero_via() {
    using namespace fixture;
    const int gnd = 0, dp = 1, dn = 2;
    const std::size_t rear = four_layers - 1;
    for (const int polarity : {1, -1}) {
        Board board;
        board.outline = {0, 0, board_w, board_h};
        board.rules.layers = {
            {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, core_gap},
            {"In1.Cu", LayerKind::plane, gnd, {{gnd, {{0, 0}, {board_w, 0}, {board_w, board_h}, {0, board_h}}, 0, clearance, track_width, 0}}, {}, inner_copper, core_gap},
            {"In2.Cu", LayerKind::plane, gnd, {{gnd, {{0, 0}, {board_w, 0}, {board_w, board_h}, {0, board_h}}, 0, clearance, track_width, 0}}, {}, inner_copper, core_gap},
            {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, 0},
        };
        board.rules.classes = {
            {"Default", track_width, clearance, 0},
            {"POWER", power_width, power_clear, 0},
            {"DIFF", pair_width, clearance, 0, pair_width, pair_gap},
        };
        board.rules.vias = {{"through", via_pad, via_drill, 0, rear}};
        board.rules.edge_clearance = edge_clear;
        board.rules.hole_clearance = hole_clear;
        board.rules.hole_spacing = hole_space;
        board.rules.least_track = least_track;
        board.rules.pad_vias = true;
        board.references = {gnd};
        board.nets = {{"GND", 1}, {"USB_DP", 2}, {"USB_DN", 2}};
        board.pairs.insert({dp, dn});
        board.pair_skew["USB_DP"] = unit;
        board.pair_skew["USB_DN"] = unit;
        board.fixed.push_back(rect_pad(dp, {bridge_x0, bridge_y0}, pad_half, pad_half, "U1.1", 0));
        board.fixed.push_back(rect_pad(dn, {bridge_x0, bridge_y1}, pad_half, pad_half, "U1.2", 0));
        board.fixed.push_back(rect_pad(dn, {bridge_x0, bridge_y2}, pad_half, pad_half, "U1.3", 0));
        board.fixed.push_back(rect_pad(dp, {bridge_x0, bridge_y3}, pad_half, pad_half, "U1.4", 0));
        const Nm j_dp_y = polarity > 0 ? bridge_y1 : bridge_y2;
        const Nm j_dn_y = polarity > 0 ? bridge_y2 : bridge_y1;
        board.fixed.push_back(rect_pad(dp, {pair_x1, j_dp_y}, pad_half, pad_half, "J1.1", 0));
        board.fixed.push_back(rect_pad(dn, {pair_x1, j_dn_y}, pad_half, pad_half, "J1.2", 0));
        board.validate();
        World world(board);
        RunSetup setup;
        setup.search.pitch = search_pitch;
        const RunReport run = route_all(world, setup);
        require(run.complete(), "nested redundant pair bridge must join every terminal for polarity " + std::to_string(polarity));
        require(run.coupled_pairs == 1, "nested redundant pair bridge must route as 1 coupled pair for polarity " + std::to_string(polarity));
        require(run.vias == 0, "nested redundant pair bridge must use zero vias for polarity " + std::to_string(polarity) + ", got " + std::to_string(run.vias));
        const CheckReport check = verify(board, world.routed());
        require(fault_summary(check).empty(), "nested redundant pair bridge must pass verify cleanly: " + fault_summary(check));
    }
    Board crossed;
    crossed.outline = {0, 0, board_w, board_h};
    crossed.rules.layers = {
        {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, core_gap},
        {"In1.Cu", LayerKind::plane, gnd, {{gnd, {{0, 0}, {board_w, 0}, {board_w, board_h}, {0, board_h}}, 0, clearance, track_width, 0}}, {}, inner_copper, core_gap},
        {"In2.Cu", LayerKind::plane, gnd, {{gnd, {{0, 0}, {board_w, 0}, {board_w, board_h}, {0, board_h}}, 0, clearance, track_width, 0}}, {}, inner_copper, core_gap},
        {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, 0},
    };
    crossed.rules.classes = {
        {"Default", track_width, clearance, 0},
        {"POWER", power_width, power_clear, 0},
        {"DIFF", pair_width, clearance, 0, pair_width, pair_gap},
    };
    crossed.rules.vias = {{"through", via_pad, via_drill, 0, rear}};
    crossed.rules.edge_clearance = edge_clear;
    crossed.rules.hole_clearance = hole_clear;
    crossed.rules.hole_spacing = hole_space;
    crossed.rules.least_track = least_track;
    crossed.rules.pad_vias = true;
    crossed.references = {gnd};
    crossed.nets = {{"GND", 1}, {"RX_P", 2}, {"RX_N", 2}};
    crossed.pairs.insert({dp, dn});
    crossed.pair_skew["RX_P"] = unit;
    crossed.pair_skew["RX_N"] = unit;
    crossed.fixed.push_back(rect_pad(dp, {bridge_x0, bridge_y1}, pad_half, pad_half, "U1.1", 0));
    crossed.fixed.push_back(rect_pad(dn, {bridge_x0, bridge_y2}, pad_half, pad_half, "U1.2", 0));
    crossed.fixed.push_back(rect_pad(dn, {bridge_back_x, bridge_y1}, pad_half, pad_half, "U1.3", 0));
    crossed.fixed.push_back(rect_pad(dp, {bridge_back_x, bridge_y2}, pad_half, pad_half, "U1.4", 0));
    crossed.fixed.push_back(rect_pad(dp, {pair_x1, bridge_y1}, pad_half, pad_half, "J1.1", 0));
    crossed.fixed.push_back(rect_pad(dn, {pair_x1, bridge_y2}, pad_half, pad_half, "J1.2", 0));
    crossed.validate();
    World cw(crossed);
    RunSetup cs;
    cs.search.pitch = search_pitch;
    const RunReport crun = route_all(cw, cs);
    require(crun.complete() && crun.coupled_pairs == 1 && crun.vias == 0, "two-row crossed redundant pair bridge must couple with zero vias");
    const CheckReport ccheck = verify(crossed, cw.routed());
    require(fault_summary(ccheck).empty(), "two-row crossed redundant pair bridge must pass verify cleanly: " + fault_summary(ccheck));
}

void power_cluster_same_face_cap_bridge() {
    using namespace fixture;
    const int gnd = 0, pwr = 1;
    Board board = make_six_layer_board(gnd, pwr);
    board.nets = {{"GND", 1}, {"VIN", 1}};
    board.rules.layers[pwr_layer].regions = {
        Region{pwr, {{guard_inset, guard_inset}, {board_w - guard_inset, guard_inset}, {board_w - guard_inset, board_h - guard_inset}, {guard_inset, board_h - guard_inset}}, 1, power_clear, power_width}
    };
    board.fixed.push_back(rect_pad(pwr, {pwr_cluster_x, power_y}, pwr_pad_half, pwr_pad_half, "U1.1", 0));
    board.fixed.push_back(rect_pad(pwr, {pwr_cap_x, power_y}, cap_pad_half, cap_pad_half, "C1.1", 0));
    board.fixed.push_back(rect_pad(gnd, {pwr_cap_x, pwr_cap_gnd_y}, cap_pad_half, cap_pad_half, "C1.2", 0));
    board.fixed.push_back(rect_pad(pwr, {power_x1, power_y}, pwr_pad_half, pwr_pad_half, "U2.1", 0));
    board.pin_current["U1.1"] = kelvin_amps;
    board.pin_current["U2.1"] = -kelvin_amps;
    board.validate();
    World world(board);
    RunSetup setup;
    setup.search.pitch = search_pitch;
    const RunReport run = route_all(world, setup);
    require(run.complete(), "power cluster board with adjacent shunt cap must complete cleanly");
    const std::vector<Item> routed = world.routed();
    std::vector<Item> surface;
    surface.push_back(board.fixed[0]);
    surface.push_back(board.fixed[1]);
    std::size_t cluster_vias = 0;
    for (const Item& it : routed) {
        if (it.net != pwr) continue;
        if (it.kind == ItemKind::track && it.first == 0) surface.push_back(it);
        if (it.kind == ItemKind::via && length_of(it.shape.core[0], {pwr_cluster_x, power_y}) <= constants::power_cap_bridge_reach.value + static_cast<double>(pwr_pad_half))
            ++cluster_vias;
    }
    std::vector<char> vis(surface.size(), 0);
    std::vector<std::size_t> q{0};
    vis[0] = 1;
    for (std::size_t qi = 0; qi < q.size(); ++qi)
        for (std::size_t j = 0; j < surface.size(); ++j)
            if (!vis[j] && touching(surface[q[qi]].shape, surface[j].shape)) {
                vis[j] = 1;
                q.push_back(j);
            }
    require(vis[1] != 0, "2 A source pad U1.1 and adjacent 2-pad shunt cap C1.1 must be directly bridged on F.Cu surface copper");
    require(cluster_vias >= vias_for(kelvin_amps, via_drill), "consolidated power cluster must carry at least required ampacity vias");
    const CheckReport check = verify(board, routed);
    require(fault_summary(check).empty(), "power cluster same-face cap bridge must pass verify cleanly: " + fault_summary(check));
}

void power_plane_weighted_voronoi_and_stranded_relief() {
    using namespace fixture;
    const int gnd = 0, v_bulk = 1, v_small = 2;
    const std::size_t rear = four_layers - 1;
    Board board;
    board.outline = {0, 0, board_w, board_h};
    board.rules.layers = {
        {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, core_gap},
        {"In1.Cu", LayerKind::plane, gnd, {{gnd, {{0, 0}, {board_w, 0}, {board_w, board_h}, {0, board_h}}, 0, clearance, track_width, 0}}, {}, inner_copper, core_gap},
        {"In2.Cu", LayerKind::signal, no_net, {}, {}, inner_copper, core_gap},
        {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, 0},
    };
    board.rules.classes = {
        {"Default", track_width, clearance, 0},
        {"POWER", power_width, power_clear, 0},
    };
    board.rules.vias = {{"through", via_pad, via_drill, 0, rear}};
    board.rules.edge_clearance = edge_clear;
    board.rules.hole_clearance = hole_clear;
    board.rules.hole_spacing = hole_space;
    board.rules.least_track = least_track;
    board.rules.pad_vias = true;
    board.references = {gnd};
    board.nets = {{"GND", 1}, {"V_BULK", 1}, {"V_SMALL", 1}};
    board.fixed.push_back(rect_pad(v_bulk, {vor_src_x, power_y}, heavy_pad_half, heavy_pad_half, "U1.1", 0));
    board.fixed.push_back(rect_pad(v_bulk, {vor_dst_x, vor_dst_y0}, pwr_pad_half, pwr_pad_half, "U2.1", 0));
    board.fixed.push_back(rect_pad(v_bulk, {vor_dst_x, vor_dst_y1}, pwr_pad_half, pwr_pad_half, "U3.1", 0));
    board.fixed.push_back(rect_pad(v_small, {vor_small_x0, power_y}, pad_half, pad_half, "U4.1", 0));
    board.fixed.push_back(rect_pad(v_small, {vor_small_x1, power_y}, pad_half, pad_half, "U5.1", 0));
    board.pin_current["U1.1"] = bulk_amps;
    board.pin_current["U2.1"] = -bulk_sink_amps;
    board.pin_current["U3.1"] = -bulk_sink_amps;
    board.pin_current["U4.1"] = small_amps;
    board.pin_current["U5.1"] = -small_amps;
    board.validate();
    World world(board);
    const PowerPlan plan = plan_power(world, 2, {v_bulk, v_small}, static_cast<Nm>(constants::power_cell.value),
                                      power_variant(0), PlanRules{power_clear, power_width, true});
    require(plan.rails.size() == 2, "plan_power must report both bulk and small rails");
    for (const RailReport& rail : plan.rails) {
        require(rail.stranded.empty(), "weighted Voronoi and stranded relief must leave zero stranded pads on " + board.nets[static_cast<std::size_t>(rail.net)].name);
        require(rail.joined == rail.pins, "every pad of " + board.nets[static_cast<std::size_t>(rail.net)].name + " must join its plane region");
    }
    require(plan.ample(), "shared power plane plan must be ample for both bulk and small rails: " + plan.summary(board));
}

void return_via_stitching_pad_transition_and_uncoupled_hs() {
    using namespace fixture;
    const int gnd = 0, dp = 1, dn = 2, clk = 3, dq0 = 4, udp = 5, udn = 6;
    const std::size_t rear = four_layers - 1;
    Board board;
    board.outline = {0, 0, board_w, board_h};
    board.rules.layers = {
        {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, core_gap},
        {"In1.Cu", LayerKind::plane, gnd, {{gnd, {{0, 0}, {board_w, 0}, {board_w, board_h}, {0, board_h}}, 0, clearance, track_width, 0}}, {}, inner_copper, core_gap},
        {"In2.Cu", LayerKind::plane, gnd, {{gnd, {{0, 0}, {board_w, 0}, {board_w, board_h}, {0, board_h}}, 0, clearance, track_width, 0}}, {}, inner_copper, core_gap},
        {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, 0},
    };
    board.rules.classes = {
        {"Default", track_width, clearance, 0},
        {"POWER", power_width, power_clear, 0},
        {"DIFF", pair_width, clearance, 0, pair_width, pair_gap},
    };
    board.rules.vias = {{"through", via_pad, via_drill, 0, rear}};
    board.rules.edge_clearance = edge_clear;
    board.rules.hole_clearance = hole_clear;
    board.rules.hole_spacing = hole_space;
    board.rules.least_track = least_track;
    board.rules.pad_vias = true;
    board.references = {gnd};
    board.nets = {{"GND", 1}, {"DP", 2}, {"DN", 2}, {"CLK", 0, true}, {"DQ0", 0, false}, {"U_DP", 0, false}, {"U_DN", 0, false}};
    board.pairs.insert({dp, dn});
    board.pairs.insert({udp, udn});
    board.pair_skew["DP"] = unit;
    board.bus_matches.push_back({"BUS0", unit, {{dq0}, {clk}}});
    board.fixed.push_back(rect_pad(dp, {hs_x0, bridge_y1}, r0402_pad_w / 2, r0402_pad_h / 2, "U1.1", 0));
    board.fixed.push_back(rect_pad(dn, {hs_x0, bridge_y2 + unit / 2}, r0402_pad_w / 2, r0402_pad_h / 2, "U1.2", 0));
    board.fixed.push_back(rect_pad(dp, {hs_x1, bridge_y1}, pad_half, pad_half, "J1.1", rear));
    board.fixed.push_back(rect_pad(dn, {hs_x1, bridge_y2 + unit / 2}, pad_half, pad_half, "J1.2", rear));
    board.fixed.push_back(rect_pad(clk, {hs_x0, hs_y_top}, pad_half, pad_half, "U2.1", 0));
    board.fixed.push_back(rect_pad(clk, {hs_x1, hs_y_top}, pad_half, pad_half, "U3.1", rear));
    board.fixed.push_back(rect_pad(dq0, {hs_x2, hs_y_top}, pad_half, pad_half, "U4.1", 0));
    board.fixed.push_back(rect_pad(dq0, {hs_x3, hs_y_top}, pad_half, pad_half, "U5.1", rear));
    board.fixed.push_back(rect_pad(udp, {hs_x0, hs_y_bot}, pad_half, pad_half, "U6.1", 0));
    board.fixed.push_back(rect_pad(udp, {hs_x1, hs_y_bot}, pad_half, pad_half, "U7.1", rear));
    board.fixed.push_back(rect_pad(udn, {hs_x2, hs_y_bot}, pad_half, pad_half, "U8.1", 0));
    board.fixed.push_back(rect_pad(udn, {hs_x3, hs_y_bot}, pad_half, pad_half, "U9.1", rear));
    board.fixed.push_back(rect_pad(gnd, {hs_x3, bridge_y2}, pad_half, pad_half, "U10.1", 0));
    board.validate();
    World world(board);
    RunSetup setup;
    setup.search.pitch = search_pitch;
    const RunReport run = route_all(world, setup);
    require(run.complete(), "return via stitching board must route completely");
    require(run.returns >= 1, "coupled diff pair pad-to-track transition must receive return vias");
    require(run.bound_returns >= 2 + 2, "bound clock, bus_matches net, and uncoupled diff-pair nets must all receive stitched return vias, got " + std::to_string(run.bound_returns));
    require(run.bare_changes.empty(), "same-net plane transitions with space must report zero bare changes");
    const CheckReport check = verify(board, world.routed());
    require(fault_summary(check).empty(), "return via stitching board must pass verify cleanly: " + fault_summary(check));

    const int vcc = 1, hs = 2;
    Board cross_board;
    cross_board.outline = {0, 0, board_w, board_h};
    cross_board.rules.layers = {
        {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, core_gap},
        {"In1.Cu", LayerKind::plane, gnd, {{gnd, {{0, 0}, {board_w, 0}, {board_w, board_h}, {0, board_h}}, 0, clearance, track_width, 0}}, {}, inner_copper, core_gap},
        {"In2.Cu", LayerKind::plane, vcc, {{vcc, {{0, 0}, {board_w, 0}, {board_w, board_h}, {0, board_h}}, 0, clearance, track_width, 0}}, {}, inner_copper, core_gap},
        {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, 0},
    };
    cross_board.rules.classes = {{"Default", track_width, clearance, 0}, {"POWER", power_width, power_clear, 0}};
    cross_board.rules.vias = {{"through", via_pad, via_drill, 0, rear}};
    cross_board.rules.edge_clearance = edge_clear;
    cross_board.rules.hole_clearance = hole_clear;
    cross_board.rules.hole_spacing = hole_space;
    cross_board.rules.least_track = least_track;
    cross_board.rules.pad_vias = true;
    cross_board.references = {gnd, vcc};
    cross_board.nets = {{"GND", 1}, {"VCC", 1}, {"HS_XNET", 0, true}};
    cross_board.fixed.push_back(rect_pad(hs, {power_x0, power_y}, pad_half, pad_half, "U1.1", 0));
    cross_board.fixed.push_back(rect_pad(hs, {power_x1, power_y}, pad_half, pad_half, "U2.1", rear));
    cross_board.validate();
    World xw(cross_board);
    require(xw.ref_net_at(0, {power_x0, power_y}) == gnd && xw.ref_net_at(rear, {power_x1, power_y}) == vcc, "cross-net board must expose distinct reference nets per outer face");
    const RunReport xrun = route_all(xw, setup);
    require(xrun.complete() && !xrun.bare_changes.empty(), "cross-net reference plane transition must be flagged in bare_changes");

    Board pref_board = make_six_layer_board(gnd, vcc);
    pref_board.rules.layers[pwr_layer].plane_net = gnd;
    pref_board.rules.layers[pwr_layer].regions = {{gnd, {{0, 0}, {board_w, 0}, {board_w, board_h}, {0, board_h}}, 0, clearance, track_width, 0}};
    pref_board.rules.layers[pwr_layer + 1].plane_net = vcc;
    pref_board.rules.layers[pwr_layer + 1].regions = {{vcc, {{0, 0}, {board_w, 0}, {board_w, board_h}, {0, board_h}}, 0, clearance, track_width, 0}};
    pref_board.references = {gnd, vcc};
    pref_board.nets = {{"GND", 1}, {"VCC", 1}, {"HS_PREF", 0, true}};
    pref_board.fixed.push_back(rect_pad(hs, {power_x0, power_y}, pad_half, pad_half, "U1.1", 0));
    pref_board.fixed.push_back(rect_pad(hs, {power_x1, power_y}, pad_half, pad_half, "U2.1", 0));
    for (Nm y = wall_y0; y <= wall_y1; y += wall_step)
        pref_board.fixed.push_back(rect_pad(no_net, {wall_x, y}, pad_half, pad_half, "W." + std::to_string(y / wall_step), 0));
    pref_board.validate();
    World pw(pref_board);
    SearchSetup pss;
    pss.pitch = search_pitch;
    const SearchResult pref = find_path(pw, pss, hs, {0}, {1});
    require(pref.path.has_value(), "bound signal detouring around F.Cu wall must find a path");
    bool used_same_ref = false, used_cross_ref = false;
    for (const Item& it : pref.path->items) {
        if (it.kind != ItemKind::track) continue;
        if (it.first == 2) used_same_ref = true;
        if (it.first == bot_layer) used_cross_ref = true;
    }
    require(used_same_ref && !used_cross_ref, "cross-net ref_plane_mismatch_toll must steer bound signal onto In2.Cu over GND rather than B.Cu over VCC");
}

void multi_span_pair_cumulative_skew_match() {
    using namespace fixture;
    const int gnd = 0, dp = 1, dn = 2;
    const std::size_t rear = four_layers - 1;
    Board board;
    board.outline = {0, 0, wide_board_w, board_h};
    board.rules.layers = {
        {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, core_gap},
        {"In1.Cu", LayerKind::plane, gnd, {{gnd, {{0, 0}, {wide_board_w, 0}, {wide_board_w, board_h}, {0, board_h}}, 0, clearance, track_width, 0}}, {}, inner_copper, core_gap},
        {"In2.Cu", LayerKind::plane, gnd, {{gnd, {{0, 0}, {wide_board_w, 0}, {wide_board_w, board_h}, {0, board_h}}, 0, clearance, track_width, 0}}, {}, inner_copper, core_gap},
        {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, 0},
    };
    board.rules.classes = {
        {"Default", track_width, clearance, 0},
        {"POWER", power_width, power_clear, 0},
        {"DIFF", pair_width, clearance, 0, pair_width, pair_gap},
    };
    board.rules.vias = {{"through", via_pad, via_drill, 0, rear}};
    board.rules.edge_clearance = edge_clear;
    board.rules.hole_clearance = hole_clear;
    board.rules.hole_spacing = hole_space;
    board.rules.least_track = least_track;
    board.rules.pad_vias = true;
    board.references = {gnd};
    board.nets = {{"GND", 1}, {"CSI_P", 2}, {"CSI_N", 2}};
    board.pairs.insert({dp, dn});
    board.pair_skew["CSI_P"] = pair_skew;
    board.pair_skew["CSI_N"] = pair_skew;
    board.fixed.push_back(rect_pad(dp, {pair_x0, bridge_y1}, pad_half, pad_half, "J1.1", 0));
    board.fixed.push_back(rect_pad(dn, {pair_x0 + skew_stagger, bridge_y2}, pad_half, pad_half, "J1.2", 0));
    board.fixed.push_back(rect_pad(dp, {skew_mid_x, bridge_y1}, pad_half, pad_half, "U1.1", 0));
    board.fixed.push_back(rect_pad(dn, {skew_mid_x, bridge_y2}, pad_half, pad_half, "U1.2", 0));
    board.fixed.push_back(rect_pad(dp, {skew_far_x, bridge_y1}, pad_half, pad_half, "J2.1", 0));
    board.fixed.push_back(rect_pad(dn, {skew_far_x - skew_stagger, bridge_y2}, pad_half, pad_half, "J2.2", 0));
    board.validate();
    World world(board);
    RunSetup setup;
    setup.search.pitch = search_pitch;
    const RunReport run = route_all(world, setup);
    require(run.pairs == 1 && run.coupled_pairs == 1 && run.complete(), "3-terminal 2-span pair must couple across both spans");
    require(run.unmatched_pairs == 0, "multi-span pair cumulative skew must stay within limit");
    double dp_len = 0.0, dn_len = 0.0;
    for (const Item& it : world.routed()) {
        if (it.kind != ItemKind::track || it.shape.count < 2) continue;
        const double l = length_of(it.shape.core[0], it.shape.core[1]);
        if (it.net == dp) dp_len += l;
        else if (it.net == dn) dn_len += l;
    }
    require(std::abs(dp_len - dn_len) <= static_cast<double>(pair_skew),
            "measured total copper skew across 2 spans must stay within pair_skew: " + std::to_string(std::abs(dp_len - dn_len)));
    const CheckReport check = verify(board, world.routed());
    require(fault_summary(check).empty(), "multi-span skew-matched pair must pass verify cleanly: " + fault_summary(check));
}

void closer_fastpath_and_world_grid_equivalence() {
    using namespace fixture;
    const auto pt_seg_dist = [](Point p, Point a, Point b) -> double {
        const double dx = static_cast<double>(b.x - a.x), dy = static_cast<double>(b.y - a.y);
        const double l2 = dx * dx + dy * dy;
        if (l2 <= 0.0) return length_of(p, a);
        const double t = std::clamp((static_cast<double>(p.x - a.x) * dx + static_cast<double>(p.y - a.y) * dy) / l2, 0.0, 1.0);
        return std::hypot(static_cast<double>(p.x - a.x) - t * dx, static_cast<double>(p.y - a.y) - t * dy);
    };
    const auto seg_seg_dist = [&](Point a0, Point a1, Point b0, Point b1) -> double {
        const __int128 c1 = vec_cross(a0, a1, b0), c2 = vec_cross(a0, a1, b1);
        const __int128 c3 = vec_cross(b0, b1, a0), c4 = vec_cross(b0, b1, a1);
        if (((c1 > 0 && c2 < 0) || (c1 < 0 && c2 > 0)) && ((c3 > 0 && c4 < 0) || (c3 < 0 && c4 > 0))) return 0.0;
        return std::min({pt_seg_dist(a0, b0, b1), pt_seg_dist(a1, b0, b1), pt_seg_dist(b0, a0, a1), pt_seg_dist(b1, a0, a1)});
    };
    const auto pt_in_convex = [](Point p, const Shape& s) -> bool {
        if (s.count < 2 + 1) return false;
        bool pos = false, neg = false;
        for (std::size_t i = 0; i < s.count; ++i) {
            const __int128 cr = vec_cross(s.core[i], s.core[(i + 1) % s.count], p);
            if (cr > 0) pos = true;
            if (cr < 0) neg = true;
        }
        return !(pos && neg);
    };
    const auto core_dist = [&](const Shape& a, const Shape& b) -> double {
        if (a.count == 1 && b.count == 1) return length_of(a.core[0], b.core[0]);
        for (std::size_t i = 0; i < a.count; ++i)
            if (pt_in_convex(a.core[i], b)) return 0.0;
        for (std::size_t j = 0; j < b.count; ++j)
            if (pt_in_convex(b.core[j], a)) return 0.0;
        const std::size_t na = a.count == 2 ? 1 : a.count;
        const std::size_t nb = b.count == 2 ? 1 : b.count;
        double best = std::numeric_limits<double>::max();
        for (std::size_t i = 0; i < na; ++i) {
            const Point a0 = a.core[i], a1 = a.count == 1 ? a.core[0] : a.core[(i + 1) % a.count];
            for (std::size_t j = 0; j < nb; ++j) {
                const Point b0 = b.core[j], b1 = b.count == 1 ? b.core[0] : b.core[(j + 1) % b.count];
                best = std::min(best, seg_seg_dist(a0, a1, b0, b1));
            }
        }
        return best;
    };
    std::mt19937_64 rng(fuzz_seed);
    std::uniform_int_distribution<Nm> coord(0, fuzz_span);
    std::uniform_int_distribution<Nm> half_dist(track_width / 2, unit);
    std::uniform_int_distribution<int> kind_dist(0, 2 + 1);
    const auto rand_shape = [&]() -> Shape {
        const int k = kind_dist(rng);
        const Point c{coord(rng), coord(rng)};
        if (k == 0) return disc(c, half_dist(rng));
        if (k == 1) {
            const Nm len = half_dist(rng) * 2;
            const bool horiz = (rng() & 1) != 0;
            return capsule(c, {c.x + (horiz ? len : 0), c.y + (horiz ? 0 : len)}, half_dist(rng) / 2);
        }
        if (k == 2) {
            const Point d{coord(rng), coord(rng)};
            return capsule(c, d, half_dist(rng) / 2);
        }
        const Nm hw = half_dist(rng), hh = half_dist(rng);
        Shape r = rectangle({c.x - hw, c.y - hh, c.x + hw, c.y + hh});
        if ((rng() & 1) != 0) r.radius = r0402_corner;
        return r;
    };
    for (std::size_t i = 0; i < fuzz_cases; ++i) {
        const Shape a = rand_shape(), b = rand_shape();
        const double d = core_dist(a, b);
        for (const Nm reach : {Nm{0}, fuzz_reach_sm, fuzz_reach_lg}) {
            const bool got = closer(a, b, reach);
            const bool sym = closer(b, a, reach);
            require(got == sym, "closer() must be symmetric across all shape kinds");
            const double limit = static_cast<double>(reach);
            if (std::abs(d - limit) > 2.0) {
                const bool expected = reach > 0 && d < limit;
                require(got == expected, "closer() fast path must match exact geometry oracle");
            }
            const double apart_limit = static_cast<double>(a.radius) + static_cast<double>(b.radius) + static_cast<double>(reach);
            if (std::abs(d - apart_limit) > 2.0) {
                const bool expected_apart = !(apart_limit > 0 && d < apart_limit);
                require(apart(a, b, reach) == expected_apart, "apart() fast path must match exact geometry oracle");
            }
        }
    }

    const int gnd = 0, pwr = 1, sig0 = 2, sig1 = 3;
    const std::size_t rear = four_layers - 1;
    Board board;
    board.outline = {0, 0, board_w, board_h};
    board.rules.layers = {
        {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, core_gap},
        {"In1.Cu", LayerKind::plane, gnd, {
            {gnd, {{0, 0}, {wall_x - unit, 0}, {wall_x - unit, board_h}, {0, board_h}}, 0, clearance, track_width, 0},
            {gnd, {{wall_x + unit, 0}, {board_w, 0}, {board_w, board_h}, {wall_x + unit, board_h}}, 0, clearance, track_width, 0},
        }, {{wall_x - unit, branch_y0, wall_x + unit, branch_y1}}, inner_copper, core_gap},
        {"In2.Cu", LayerKind::plane, pwr, {
            {pwr, {{0, 0}, {board_w, 0}, {board_w, board_h}, {0, board_h}}, 0, power_clear, power_width, 0},
        }, {}, inner_copper, core_gap},
        {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, 0},
    };
    board.rules.classes = {{"Default", track_width, clearance, 0}, {"POWER", power_width, power_clear, 0}};
    board.rules.vias = {{"through", via_pad, via_drill, 0, rear}};
    board.rules.edge_clearance = edge_clear;
    board.rules.hole_clearance = hole_clear;
    board.rules.hole_spacing = hole_space;
    board.rules.least_track = least_track;
    board.rules.pad_vias = true;
    board.references = {gnd, pwr};
    board.nets = {{"GND", 1}, {"PWR", 1}, {"SIG0", 0}, {"SIG1", 0}};
    board.fixed.push_back(rect_pad(sig0, {power_x0, power_y}, pad_half, pad_half, "U1.1", 0));
    board.fixed.push_back(rect_pad(sig1, {power_x0 + unit, power_y}, pad_half, pad_half, "U1.2", 0));
    board.fixed.push_back(rect_pad(gnd, {power_x0, branch_y0}, df40c_pad_w / 2, df40c_pad_h / 2, "J1.1", 0));
    board.fixed.push_back(rect_pad(gnd, {power_x0, branch_y1}, df40c_pad_w / 2, df40c_pad_h / 2, "J2.1", rear));
    board.fixed.push_back(rect_pad(pwr, {wall_x, power_y}, heavy_pad_half, heavy_pad_half, "U2.1", 0));
    board.validate();
    World world(board);
    const std::size_t wide_trk = world.add({ItemKind::track, sig0, 0, 0, capsule({power_x0, branch_y1}, {power_x0 + fuzz_wide_len, branch_y1}, power_width / 2), 0, {}, 0});
    const std::size_t fine_trk = world.add(track(board, sig1, 0, {power_x0, power_y}, {power_x0 + 2 * unit, power_y}));
    const std::size_t rear_trk = world.add(track(board, sig0, rear, {power_x0, branch_y0}, {power_x0 + fuzz_wide_len, branch_y0}));
    for (std::size_t layer = 0; layer < four_layers; ++layer) {
        require(world.ref_layer(layer) == board.reference_of(layer), "World::ref_layer must match Board::reference_of");
        for (Nm x = grid_step; x < board_w; x += grid_step)
            for (Nm y = grid_step; y < board_h; y += grid_step) {
                const Point pt{x, y};
                require(world.ground_under(layer, pt) == board.ground_under(layer, pt), "World::ground_under must match Board::ground_under");
                require(world.gap_holds(layer, pt, sig0) == board.gap_holds(layer, pt, sig0), "World::gap_holds must match Board::gap_holds");
            }
    }
    const Nm dam = static_cast<Nm>(constants::pad_mask_dam.value);
    const Point j1_c{power_x0, branch_y0};
    require(!world.has_pad_mask_dam(via(board, gnd, {j1_c.x + df40c_pad_w / 2 + via_pad / 2, j1_c.y}), dam),
            "smd_pad_grid_ must catch tangent via violating F.Cu mask dam");
    require(world.has_pad_mask_dam(via(board, gnd, {j1_c.x + df40c_pad_w / 2 + via_pad / 2 + dam, j1_c.y}), dam),
            "smd_pad_grid_ must admit via respecting F.Cu mask dam");
    const std::vector<Item> probes{
        track(board, sig1, 0, {power_x0, branch_y1 - unit}, {power_x0 + fuzz_wide_len, branch_y1 + unit}),
        track(board, sig0, 0, {power_x0, power_y}, {power_x0 + 2 * unit, power_y}),
        via(board, sig1, {wall_x, power_y}),
        track(board, sig1, rear, {power_x0, branch_y0}, {power_x0 + fuzz_wide_len, branch_y0}),
    };
    const std::vector<std::size_t> ignored_set{wide_trk, fine_trk, rear_trk};
    for (const Item& probe : probes) {
        std::vector<std::size_t> em;
        world.each_meeting(probe, [&](std::size_t id) { em.push_back(id); });
        std::sort(em.begin(), em.end());
        std::vector<std::size_t> mm = world.meeting(probe);
        std::sort(mm.begin(), mm.end());
        require(em == mm, "World::each_meeting must match World::meeting exactly including wide_grid_ items");
        if (!mm.empty()) {
            std::size_t early_cnt = 0;
            world.each_meeting(probe, [&](std::size_t) {
                ++early_cnt;
                return false;
            });
            require(early_cnt == 1, "World::each_meeting must stop immediately when callback returns false");
        }
        const std::vector<std::size_t> all_conf = world.conflicts(probe);
        for (const int ign_net : {no_net, sig0, sig1, pwr}) {
            const bool expect = std::any_of(all_conf.begin(), all_conf.end(), [&](std::size_t id) {
                return ign_net == no_net || world.item(id).net != ign_net;
            });
            std::size_t blk = 0;
            const bool got = world.first_conflict_ignoring(probe, ign_net, &blk);
            require(got == expect, "first_conflict_ignoring(ignore_net) must match filtered conflicts()");
            if (got) require(std::find(all_conf.begin(), all_conf.end(), blk) != all_conf.end(), "first_conflict_ignoring blocker must be a real conflict");
        }
        const bool expect_vec = std::any_of(all_conf.begin(), all_conf.end(), [&](std::size_t id) {
            return std::find(ignored_set.begin(), ignored_set.end(), id) == ignored_set.end();
        });
        std::size_t blk_vec = 0;
        const bool got_vec = world.first_conflict_ignoring(probe, ignored_set, &blk_vec);
        require(got_vec == expect_vec, "first_conflict_ignoring(vector) must match filtered conflicts()");
    }
}

void mask_dam_never_relaxed_on_roundrect_and_escape() {
    using namespace fixture;
    const int gnd = 0, sig = 1;
    const std::size_t rear = four_layers - 1;
    const Nm dam = static_cast<Nm>(constants::pad_mask_dam.value);
    const Nm vip_inset = static_cast<Nm>(constants::vip_edge_inset.value);
    Board board;
    board.outline = {0, 0, board_w, board_h};
    board.rules.layers = {
        {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, core_gap},
        {"In1.Cu", LayerKind::plane, gnd, {{gnd, {{0, 0}, {board_w, 0}, {board_w, board_h}, {0, board_h}}, 0, clearance, track_width, 0}}, {}, inner_copper, core_gap},
        {"In2.Cu", LayerKind::plane, gnd, {{gnd, {{0, 0}, {board_w, 0}, {board_w, board_h}, {0, board_h}}, 0, clearance, track_width, 0}}, {}, inner_copper, core_gap},
        {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, 0},
    };
    board.rules.classes = {{"Default", track_width, clearance, 0}};
    board.rules.vias = {{"through", via_pad, via_drill, 0, rear}};
    board.rules.edge_clearance = edge_clear;
    board.rules.hole_clearance = hole_clear;
    board.rules.hole_spacing = hole_space;
    board.rules.least_track = least_track;
    board.rules.pad_vias = true;
    board.references = {gnd};
    board.nets = {{"GND", 0}, {"SIG", 0}};
    const Point rr_c{power_x0 + 4 * unit, power_y};
    const Nm rr_hx = 4 * unit / 10, rr_hy = 475 * unit / 1000, rr_rad = 2 * unit / 10;
    Shape rr_shape = rectangle({rr_c.x - (rr_hx - rr_rad), rr_c.y - (rr_hy - rr_rad), rr_c.x + (rr_hx - rr_rad), rr_c.y + (rr_hy - rr_rad)});
    rr_shape.radius = rr_rad;
    board.fixed.push_back({ItemKind::pad, gnd, 0, 0, rr_shape, 0, "U1.1", 0});
    const Point tight_c{power_x1 - 2 * unit, power_y};
    const Nm tight_half = 15 * unit / 100;
    const std::size_t tight_pad_id = board.fixed.size();
    board.fixed.push_back(rect_pad(gnd, tight_c, tight_half, tight_half, "U2.1", 0));
    const Nm pocket_in = tight_half + via_pad / 2 + dam / 2;
    const Nm pocket_out = pocket_in + 4 * unit;
    const Nm pocket_slot = tight_half + via_pad / 2 + dam - 10 * unit / 1000;
    board.fixed.push_back({ItemKind::keepout, no_net, 0, rear, rectangle({tight_c.x - pocket_out, tight_c.y - pocket_out, tight_c.x - pocket_in, tight_c.y + pocket_out}), 0, "wall_l"});
    board.fixed.push_back({ItemKind::keepout, no_net, 0, rear, rectangle({tight_c.x + pocket_slot, tight_c.y - pocket_out, tight_c.x + pocket_out, tight_c.y + pocket_out}), 0, "wall_r"});
    board.fixed.push_back({ItemKind::keepout, no_net, 0, rear, rectangle({tight_c.x - pocket_out, tight_c.y - pocket_out, tight_c.x + pocket_out, tight_c.y - pocket_in}), 0, "wall_t"});
    board.fixed.push_back({ItemKind::keepout, no_net, 0, rear, rectangle({tight_c.x - pocket_out, tight_c.y + pocket_in, tight_c.x + pocket_out, tight_c.y + pocket_out}), 0, "wall_b"});
    board.validate();
    const World world(board);
    const Point bad_corner{rr_c.x + rr_hx + 2 * unit / 10, rr_c.y + rr_hy + 2 * unit / 10};
    const Point good_corner{rr_c.x + rr_hx + 25 * unit / 100, rr_c.y + rr_hy + 25 * unit / 100};
    require(!world.has_pad_mask_dam(via(board, gnd, bad_corner), dam, 0),
            "roundrect sharp-rect mask dam check must reject via within 0.12 mm of sharp corner even when > 0.12 mm from rounded arc");
    require(world.has_pad_mask_dam(via(board, gnd, good_corner), dam, 0),
            "roundrect sharp-rect mask dam check must admit via beyond 0.12 mm from sharp corner");
    SearchSetup relaxed;
    relaxed.pitch = search_pitch;
    relaxed.strict_dam = false;
    const SearchResult drop = find_plane_drop(world, relaxed, gnd, {tight_pad_id});
    if (drop.path) {
        for (const Item& it : drop.path->items)
            if (it.kind == ItemKind::via)
                require(world.has_pad_mask_dam(it, dam, 0), "strict_dam=false in find_plane_drop must still enforce 0.12 mm mask dam");
    }
    const EscapeInward inw = escape_inward(via_pad, via_drill, clearance, hole_space);
    require(inw.reach >= dam + via_pad / 2, "escape_inward reach must honor 0.12 mm pad_mask_dam floor");
    Board esc_board = make_six_layer_board(gnd, no_net);
    esc_board.rules.layers[pwr_layer].kind = LayerKind::signal;
    esc_board.rules.layers[pwr_layer].plane_net = no_net;
    esc_board.nets = {{"GND", 0}, {"SIG0", 0}, {"SIG1", 0}, {"SIG2", 0}, {"SIG3", 0}, {"SIG4", 0}, {"SIG5", 0}, {"SIG6", 0}};
    for (std::size_t pin = 0; pin < df40_pins; ++pin) {
        const int net = pin == 0 || pin == 4 ? gnd : static_cast<int>(pin % 7) + 1;
        const Nm x = conn_x0 + static_cast<Nm>(pin) * df40_pitch;
        esc_board.fixed.push_back(rect_pad(net, {x, conn_y + 2 * unit}, df40_pad_w / 2, df40_pad_h / 2, "J1." + std::to_string(pin + 1), 0));
        esc_board.fixed.push_back(rect_pad(gnd, {x, conn_y + 4 * unit + 2 * unit / 10}, df40_pad_w / 2, df40_pad_h / 2, "J1." + std::to_string(df40_pins + pin + 1), 0));
        if (net != gnd) esc_board.fixed.push_back(rect_pad(net, {dest_x0 + static_cast<Nm>(pin) * dest_step, dest_y}, pad_half, pad_half, "U1." + std::to_string(pin + 1), 0));
    }
    esc_board.validate();
    const Escape esc = plan_escape(esc_board, "POWER");
    const World esc_world(esc_board);
    std::size_t esc_vias = 0;
    for (const Item& it : esc.copper) {
        if (it.kind != ItemKind::via) continue;
        ++esc_vias;
        require(esc_world.has_pad_mask_dam(it, dam, vip_inset), "every escape via must respect the 0.12 mm mask dam");
    }
    require(esc_vias > 0, "escape test must place at least one escape via");
    (void)sig;
}

void branch_current_aware_track_rail_and_bulk_inlet() {
    using namespace fixture;
    const int gnd = 0, rail = 1;
    Board board = make_six_layer_board(gnd, no_net);
    board.rules.layers[pwr_layer].kind = LayerKind::signal;
    board.rules.layers[pwr_layer].plane_net = no_net;
    board.nets = {{"GND", 1}, {"+3V3_REG", 1}};
    board.fixed.push_back(rect_pad(rail, {4 * unit, 8 * unit}, heavy_pad_half / 2, heavy_pad_half / 2, "U1.1", 0));
    board.fixed.push_back(rect_pad(rail, {11 * unit, 8 * unit}, heavy_pad_half / 2, heavy_pad_half / 2, "U2.1", 0));
    board.fixed.push_back(rect_pad(rail, {19 * unit, 4 * unit}, 3 * unit / 10, 3 * unit / 10, "D1.2", 0));
    board.fixed.push_back(rect_pad(rail, {19 * unit, 12 * unit}, 3 * unit / 10, 3 * unit / 10, "TP1.1", 0));
    const Nm gate_x0 = 155 * unit / 10, gate_x1 = 165 * unit / 10;
    const Nm slot_half = 40 * unit / 100;
    board.fixed.push_back({ItemKind::keepout, no_net, 0, bot_layer, rectangle({gate_x0, 0, gate_x1, 4 * unit - slot_half}), 0, "g_top"});
    board.fixed.push_back({ItemKind::keepout, no_net, 0, bot_layer, rectangle({gate_x0, 4 * unit + slot_half, gate_x1, 12 * unit - slot_half}), 0, "g_mid"});
    board.fixed.push_back({ItemKind::keepout, no_net, 0, bot_layer, rectangle({gate_x0, 12 * unit + slot_half, gate_x1, board_h}), 0, "g_bot"});
    board.pin_current["U1.1"] = 3.002;
    board.pin_current["U2.1"] = -3.0;
    board.pin_current["D1.2"] = -0.002;
    board.validate();
    World world(board);
    RunSetup setup;
    setup.search.pitch = search_pitch;
    const RunReport run = route_all(world, setup);
    require(run.complete(), "branch-current-aware rail must connect trunk, 0.002 A LED, and 0 A TP through narrow 0603 slots: " + run.summary(board));
    const std::vector<Item> routed = world.routed();
    const CheckReport check = verify(board, routed);
    require(check.ok(), "branch-current-aware rail must pass verify cleanly: " + fault_summary(check));
    const Nm trunk_need = width_for(3.0, outer_copper, false);
    bool has_wide_trunk = false, has_narrow_tap = false;
    for (const Item& it : routed) {
        if (it.kind != ItemKind::track || it.net != rail) continue;
        if (2 * it.shape.radius >= trunk_need) has_wide_trunk = true;
        if (2 * it.shape.radius <= power_width + 2 * unit / 100) has_narrow_tap = true;
    }
    require(has_wide_trunk && has_narrow_tap, "branch-current-aware rail must lay wide 3 A trunk and narrow class-width taps");

    Board bulk_board = make_six_layer_board(gnd, no_net);
    bulk_board.rules.layers[pwr_layer].kind = LayerKind::signal;
    bulk_board.rules.layers[pwr_layer].plane_net = no_net;
    bulk_board.nets = {{"GND", 1}, {"VBUS_IN", 1, false, {}, 0, true}};
    bulk_board.fixed.push_back(rect_pad(rail, {4 * unit, 8 * unit}, heavy_pad_half / 2, heavy_pad_half / 2, "J1.1", 0));
    bulk_board.fixed.push_back(rect_pad(rail, {18 * unit, 8 * unit}, heavy_pad_half / 2, heavy_pad_half / 2, "U1.1", bot_layer));
    bulk_board.pin_current["J1.1"] = 1.0;
    bulk_board.pin_current["U1.1"] = -1.0;
    bulk_board.validate();
    World bulk_world(bulk_board);
    const RunReport bulk_run = route_all(bulk_world, setup);
    require(bulk_run.complete(), "bulk inlet rail must complete routing: " + bulk_run.summary(bulk_board));
    const std::vector<Item> bulk_routed = bulk_world.routed();
    const CheckReport bulk_check = verify(bulk_board, bulk_routed);
    require(bulk_check.ok(), "bulk inlet rail must pass verify cleanly: " + fault_summary(bulk_check));
    const Nm bulk_floor = static_cast<Nm>(constants::bulk_rail_min_track.value);
    std::size_t bulk_vias = 0;
    Nm bulk_max_w = 0;
    for (const Item& it : bulk_routed) {
        if (it.net != rail) continue;
        if (it.kind == ItemKind::via) ++bulk_vias;
        if (it.kind == ItemKind::track) bulk_max_w = std::max(bulk_max_w, 2 * it.shape.radius);
    }
    require(bulk_max_w >= bulk_floor, "bulk inlet rail must enforce >= 0.80 mm track width");
    require(bulk_vias >= static_cast<std::size_t>(constants::bulk_rail_min_vias.value), "bulk inlet rail layer change must place >= 2 parallel vias");
}

void sw_net_outer_layer_only_and_min_track() {
    using namespace fixture;
    const int gnd = 0, sw = 1;
    const Nm sw_min = 25 * unit / 100;
    Board board = make_six_layer_board(gnd, no_net);
    board.rules.layers[pwr_layer].kind = LayerKind::signal;
    board.rules.layers[pwr_layer].plane_net = no_net;
    board.nets = {{"GND", 1}, {"BUCK_SW", 0, false, {1, 0, 0, 0, 0, 0}, sw_min, false}};
    board.fixed.push_back(rect_pad(sw, {5 * unit, 8 * unit}, 6 * unit / 10, 6 * unit / 10, "U1.1", 0));
    board.fixed.push_back(rect_pad(sw, {15 * unit, 8 * unit}, 7 * unit / 10, 7 * unit / 10, "L1.1", 0));
    board.fixed.push_back(rect_pad(sw, {19 * unit, 11 * unit}, 3 * unit / 10, 3 * unit / 10, "C1.1", 0));
    board.fixed.push_back({ItemKind::keepout, no_net, 0, 0, rectangle({95 * unit / 10, 6 * unit, 105 * unit / 10, 10 * unit}), 0, "f_block"});
    board.pin_current["U1.1"] = 1.5;
    board.pin_current["L1.1"] = -1.5;
    board.validate();
    World world(board);
    RunSetup setup;
    setup.search.pitch = search_pitch;
    const RunReport run = route_all(world, setup);
    require(run.complete(), "outer-layer-only SW net must route cleanly on F.Cu: " + run.summary(board));
    const std::vector<Item> routed = world.routed();
    const CheckReport check = verify(board, routed);
    require(check.ok(), "outer-layer-only SW net must pass verify cleanly: " + fault_summary(check));
    std::size_t sw_vias = 0, sw_inner = 0, sw_tracks = 0;
    Nm sw_min_seen = 0, sw_max_seen = 0;
    for (const Item& it : routed) {
        if (it.net != sw) continue;
        if (it.kind == ItemKind::via) ++sw_vias;
        if (it.kind == ItemKind::track) {
            ++sw_tracks;
            if (it.first != 0 || it.last != 0) ++sw_inner;
            const Nm w = 2 * it.shape.radius;
            sw_min_seen = sw_min_seen == 0 ? w : std::min(sw_min_seen, w);
            sw_max_seen = std::max(sw_max_seen, w);
        }
    }
    require(sw_tracks > 0 && sw_vias == 0 && sw_inner == 0, "SW net with F.Cu-only layer mask must have 0 vias and 0 inner-layer tracks");
    require(sw_min_seen >= sw_min, "SW net must enforce net.min_track >= 0.25 mm on all segments");
    require(sw_max_seen >= static_cast<Nm>(constants::sw_trunk_min_track.value), "SW net power trunk must widen to sw_trunk_min_track (1.00 mm) when pads allow");
}

void cleanup_deletes_acute_bowtie_and_zero_length_micro_seg() {
    using namespace fixture;
    const int sig = 0;
    Board board;
    board.outline = {0, 0, board_w, board_h};
    board.rules.layers = {
        {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, core_gap},
        {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, 0},
    };
    board.rules.classes = {{"Default", track_width, clearance, 0}};
    board.rules.vias = {{"through", via_pad, via_drill, 0, 1}};
    board.rules.edge_clearance = edge_clear;
    board.rules.hole_clearance = hole_clear;
    board.rules.hole_spacing = hole_space;
    board.rules.least_track = least_track;
    board.rules.pad_vias = true;
    board.nets = {{"FAN_PWM", 0}};
    board.fixed.push_back(rect_pad(sig, {4 * unit, 8 * unit}, pad_half, pad_half, "U1.1", 0));
    board.fixed.push_back(rect_pad(sig, {18 * unit, 8 * unit}, pad_half, pad_half, "U2.1", 0));
    board.validate();
    World world(board);
    const Point p_start{4 * unit, 8 * unit};
    const Point p_a{10 * unit, 8 * unit};
    const Point p_b{11 * unit, 8 * unit};
    const Point p_c{11 * unit, 9 * unit};
    const Point p_m0{14 * unit, 8 * unit};
    const Point p_m1{14 * unit, 8 * unit + 100};
    const Point p_z{16 * unit, 8 * unit + 100};
    const Point p_end{18 * unit, 8 * unit + 100};
    world.add(track(board, sig, 0, p_start, p_a));
    world.add(track(board, sig, 0, p_a, p_b));
    world.add(track(board, sig, 0, p_b, p_c));
    world.add(track(board, sig, 0, p_c, p_a));
    world.add(track(board, sig, 0, p_b, p_m0));
    world.add(track(board, sig, 0, p_m0, p_m1));
    world.add(track(board, sig, 0, p_m1, p_z));
    world.add(track(board, sig, 0, p_z, p_z));
    world.add(track(board, sig, 0, p_z, p_end));
    RunSetup setup;
    setup.search.pitch = search_pitch;
    setup.resume = true;
    setup.tidy = false;
    const RunReport run = route_all(world, setup);
    require(run.complete(), "cleanup bow-tie and micro-segment board must remain connected");
    const std::vector<Item> routed = world.routed();
    const CheckReport check = verify(board, routed);
    require(check.ok(), "cleanup bow-tie and micro-segment board must pass verify cleanly: " + fault_summary(check));
    const double micro_lim = constants::micro_seg_collapse.value;
    std::map<std::pair<Nm, Nm>, std::vector<Point>> adj;
    for (const Item& it : routed) {
        if (it.kind != ItemKind::track || it.net != sig) continue;
        require(it.shape.count >= 2 && it.shape.core[0] != it.shape.core[1], "cleanup must delete all zero-length track segments");
        const double len = length_of(it.shape.core[0], it.shape.core[1]);
        require(len >= micro_lim, "cleanup must eliminate all < 0.05 mm micro-segments, found len=" + std::to_string(len));
        adj[{it.shape.core[0].x, it.shape.core[0].y}].push_back(it.shape.core[1]);
        adj[{it.shape.core[1].x, it.shape.core[1].y}].push_back(it.shape.core[0]);
    }
    for (const auto& [vk, nbrs] : adj) {
        const Point v{vk.first, vk.second};
        for (std::size_t i = 0; i < nbrs.size(); ++i)
            for (std::size_t j = i + 1; j < nbrs.size(); ++j) {
                const __int128 dot = static_cast<__int128>(nbrs[i].x - v.x) * static_cast<__int128>(nbrs[j].x - v.x) +
                                     static_cast<__int128>(nbrs[i].y - v.y) * static_cast<__int128>(nbrs[j].y - v.y);
                require(dot <= 0, "cleanup must leave 0 acute bends after bow-tie cycle deletion");
            }
    }
}

void neckdown_and_stub_floor_enforced() {
    using namespace fixture;
    const int gnd = 0, sig = 1, pwr = 2;
    const Nm gen_floor = static_cast<Nm>(constants::min_stub_floor.value);
    const Nm pwr_floor = static_cast<Nm>(constants::min_power_neck.value);
    Board board = make_six_layer_board(gnd, no_net);
    board.rules.layers[pwr_layer].kind = LayerKind::signal;
    board.rules.layers[pwr_layer].plane_net = no_net;
    board.rules.classes = {
        {"Default", 12 * unit / 100, clearance, 0},
        {"POWER", power_width, power_clear, 0},
    };
    board.rules.least_track = least_track;
    board.nets = {{"GND", 1}, {"SIG_NECK", 0}, {"PWR_NECK", 1}};
    const Nm dense_w = 18 * unit / 100;
    const Nm dense_h = 70 * unit / 100;
    const Nm dense_pitch = 4 * unit / 10;
    for (std::size_t i = 0; i < df40_pins; ++i) {
        const int net = (i == 3) ? sig : (i == 5 ? pwr : gnd);
        const Point at{conn_x0 + static_cast<Nm>(i) * dense_pitch, conn_y};
        board.fixed.push_back(rect_pad(net, at, dense_w / 2, dense_h / 2, "U1." + std::to_string(i + 1), 0));
    }
    board.fixed.push_back(rect_pad(sig, {dest_x0 + 4 * unit, dest_y}, dense_w / 2, dense_w / 2, "U2.1", 0));
    board.fixed.push_back(rect_pad(pwr, {dest_x0 + 8 * unit, dest_y}, dense_w / 2, dense_w / 2, "U2.2", 0));
    board.validate();
    World world(board);
    RunSetup setup;
    setup.search.pitch = search_pitch;
    const RunReport run = route_all(world, setup);
    require(run.complete(), "neckdown floor board must route completely: " + run.summary(board));
    const std::vector<Item> routed = world.routed();
    const CheckReport check = verify(board, routed);
    require(check.ok(), "neckdown floor board must pass verify cleanly: " + fault_summary(check));
    std::size_t sig_tracks = 0, pwr_tracks = 0;
    for (const Item& it : routed) {
        if (it.kind != ItemKind::track) continue;
        const Nm w = 2 * it.shape.radius;
        if (it.net == sig) {
            ++sig_tracks;
            require(w >= gen_floor, "general signal track/stub width must stay >= 0.100 mm, got " + std::to_string(w));
        } else if (it.net == pwr) {
            ++pwr_tracks;
            require(w >= pwr_floor, "POWER track/neck width must stay >= 0.150 mm, got " + std::to_string(w));
        }
    }
    require(sig_tracks > 0 && pwr_tracks > 0, "neckdown floor test must lay tracks on both general and POWER nets");

    const Nm odd_least = 100001;
    std::vector<EscapePin> epins;
    for (std::size_t i = 0; i < df40_pins; ++i)
        epins.push_back({static_cast<Nm>(i) * df40_pitch, EscapeNeed::signal, odd_least, clearance, via_pad, via_drill});
    const EscapePlan plan = escape_plan(df40_pitch, df40_pad_w, odd_least, hole_space, epins);
    require(plan.room.unfit.empty(), "odd-width escape plan must be fit");
    for (const Nm w : plan.width)
        require(2 * ((std::max(w, odd_least) + 1) / 2) >= odd_least, "escape ceiling half-width must never truncate below least_track");
}

void resume_preserves_gnd_return_vias_and_stitches_general_signals() {
    using namespace fixture;
    const int gnd = 0, dp = 1, dn = 2, gpio = 3;
    const std::size_t rear = four_layers - 1;
    Board board;
    board.outline = {0, 0, board_w, board_h};
    board.rules.layers = {
        {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, core_gap},
        {"In1.Cu", LayerKind::plane, gnd, {{gnd, {{0, 0}, {board_w, 0}, {board_w, board_h}, {0, board_h}}, 0, clearance, track_width, 0}}, {}, inner_copper, core_gap},
        {"In2.Cu", LayerKind::plane, gnd, {{gnd, {{0, 0}, {board_w, 0}, {board_w, board_h}, {0, board_h}}, 0, clearance, track_width, 0}}, {}, inner_copper, core_gap},
        {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, 0},
    };
    board.rules.classes = {
        {"Default", track_width, clearance, 0},
        {"POWER", power_width, power_clear, 0},
        {"DIFF", pair_width, clearance, 0, pair_width, pair_gap},
    };
    board.rules.vias = {{"through", via_pad, via_drill, 0, rear}};
    board.rules.edge_clearance = edge_clear;
    board.rules.hole_clearance = hole_clear;
    board.rules.hole_spacing = hole_space;
    board.rules.least_track = least_track;
    board.rules.pad_vias = true;
    board.references = {gnd};
    board.nets = {{"GND", 1}, {"USB_DP", 2}, {"USB_DN", 2}, {"GPIO_0", 0}};
    board.pairs.insert({dp, dn});
    board.pair_skew["USB_DP"] = unit;
    board.pair_skew["USB_DN"] = unit;
    board.fixed.push_back(rect_pad(gnd, {3 * unit, 3 * unit}, pad_half, pad_half, "U0.1", 0));
    board.fixed.push_back(rect_pad(dp, {4 * unit, 8 * unit}, pad_half, pad_half, "U1.1", 0));
    board.fixed.push_back(rect_pad(dn, {4 * unit, 9 * unit}, pad_half, pad_half, "U1.2", 0));
    board.fixed.push_back(rect_pad(dp, {18 * unit, 8 * unit}, pad_half, pad_half, "J1.1", rear));
    board.fixed.push_back(rect_pad(dn, {18 * unit, 9 * unit}, pad_half, pad_half, "J1.2", rear));
    board.fixed.push_back(rect_pad(gpio, {5 * unit, 13 * unit}, pad_half, pad_half, "U2.1", 0));
    board.fixed.push_back(rect_pad(gpio, {19 * unit, 13 * unit}, pad_half, pad_half, "U3.1", rear));
    board.validate();

    World world(board);
    const Point gnd_drop_pt{3 * unit, 4 * unit};
    const Point standalone_ret_pt{21 * unit, 3 * unit};
    world.add(track(board, gnd, 0, {3 * unit, 3 * unit}, gnd_drop_pt));
    world.add(via(board, gnd, gnd_drop_pt));
    world.add(via(board, gnd, standalone_ret_pt));

    const Point dp_via_pt{11 * unit, 8 * unit};
    const Point dn_via_pt{11 * unit, 9 * unit};
    world.add(track(board, dp, 0, {4 * unit, 8 * unit}, dp_via_pt));
    world.add(via(board, dp, dp_via_pt));
    world.add(track(board, dp, rear, dp_via_pt, {18 * unit, 8 * unit}));
    world.add(track(board, dn, 0, {4 * unit, 9 * unit}, dn_via_pt));
    world.add(via(board, dn, dn_via_pt));
    world.add(track(board, dn, rear, dn_via_pt, {18 * unit, 9 * unit}));

    RunSetup setup;
    setup.search.pitch = search_pitch;
    setup.resume = true;
    setup.tidy = false;
    const RunReport run = route_all(world, setup);
    require(run.complete(), "resume board with standalone GND return via and general signal must complete: " + run.summary(board));
    const std::vector<Item> routed = world.routed();
    const CheckReport check = verify(board, routed);
    require(check.ok(), "resume board must pass verify cleanly: " + fault_summary(check));
    for (const std::string& row : run.lifted)
        require(row.rfind("GND:", 0) != 0, "standalone GND return via must NOT trigger lifting GND on resume, got: " + row);

    bool kept_standalone = false;
    bool pair_stitched = false;
    std::vector<Point> gpio_vias;
    std::vector<Point> gnd_vias;
    for (const Item& it : routed) {
        if (it.kind != ItemKind::via) continue;
        if (it.net == gnd) {
            gnd_vias.push_back(it.shape.core[0]);
            if (it.shape.core[0] == standalone_ret_pt) kept_standalone = true;
            if (length_of(it.shape.core[0], dp_via_pt) <= constants::return_reach.value ||
                length_of(it.shape.core[0], dn_via_pt) <= constants::return_reach.value)
                pair_stitched = true;
        } else if (it.net == gpio) {
            gpio_vias.push_back(it.shape.core[0]);
        }
    }
    require(kept_standalone, "standalone GND return via must survive resume intact");
    require(pair_stitched, "post-cleanup pair return audit must stitch resumed diff pair transition");
    require(!gpio_vias.empty(), "general signal GPIO_0 must use a layer-transition via between F.Cu and B.Cu");
    require(run.signal_returns >= 1, "general signal return stitching must increment report.signal_returns");
    for (const Point& gv : gpio_vias) {
        bool near_gnd = false;
        for (const Point& rv : gnd_vias)
            if (length_of(gv, rv) <= constants::signal_return_existing.value) near_gnd = true;
        require(near_gnd, "general signal via must have a GND return via within 2.0 mm");
    }
}

void redundant_pair_adjacent_dual_chirality_combined_yield_and_no_hairpin() {
    using namespace fixture;
    const int gnd = 0, dp = 1, dn = 2, cc1 = 3, cc2 = 4, sbu = 5;
    const std::size_t rear = four_layers - 1;
    Board board;
    board.outline = {0, 0, board_w, board_h};
    board.rules.layers = {
        {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, core_gap},
        {"In1.Cu", LayerKind::plane, gnd, {{gnd, {{0, 0}, {board_w, 0}, {board_w, board_h}, {0, board_h}}, 0, clearance, track_width, 0}}, {}, inner_copper, core_gap},
        {"In2.Cu", LayerKind::plane, gnd, {{gnd, {{0, 0}, {board_w, 0}, {board_w, board_h}, {0, board_h}}, 0, clearance, track_width, 0}}, {}, inner_copper, core_gap},
        {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, 0},
    };
    board.rules.classes = {
        {"Default", track_width, clearance, 0},
        {"POWER", power_width, power_clear, 0},
        {"DIFF", pair_width, clearance, 0, pair_width, pair_gap},
    };
    board.rules.vias = {{"through", via_pad, via_drill, 0, rear}};
    board.rules.edge_clearance = edge_clear;
    board.rules.hole_clearance = hole_clear;
    board.rules.hole_spacing = hole_space;
    board.rules.least_track = least_track;
    board.rules.pad_vias = true;
    board.references = {gnd};
    board.nets = {{"GND", 1}, {"USB_DP", 2}, {"USB_DN", 2}, {"CC1", 0}, {"CC2", 0}, {"SBU1", 0}};
    board.pairs.insert({dp, dn});
    board.pair_skew["USB_DP"] = unit;
    board.pair_skew["USB_DN"] = unit;

    const Nm j_x = 5 * unit;
    const Nm row_pitch = 6 * unit / 10;
    const Nm pad_hx = 40 * unit / 100;
    const Nm pad_hy = 14 * unit / 100;
    const std::array<int, 10> j_nets{gnd, cc1, dp, dn, sbu, gnd, dn, dp, cc2, gnd};
    const Nm y0 = 5 * unit;
    for (std::size_t i = 0; i < j_nets.size(); ++i)
        board.fixed.push_back(rect_pad(j_nets[i], {j_x, y0 + static_cast<Nm>(i) * row_pitch}, pad_hx, pad_hy, "J1." + std::to_string(i + 1), 0));
    board.fixed.push_back({ItemKind::keepout, no_net, 0, 0, rectangle({j_x + pad_hx + 4 * unit / 10, y0 + row_pitch, j_x + pad_hx + 2 * unit, y0 + 5 * row_pitch}), 0, "top_exit_block"});

    const Nm u_x = 18 * unit;
    const std::array<int, 8> u_nets{gnd, cc1, dp, dn, cc2, sbu, gnd, gnd};
    const Nm uy0 = 6 * unit;
    for (std::size_t i = 0; i < u_nets.size(); ++i)
        board.fixed.push_back(rect_pad(u_nets[i], {u_x, uy0 + static_cast<Nm>(i) * row_pitch}, pad_hx, pad_hy, "U1." + std::to_string(i + 1), 0));

    board.validate();
    World world(board);
    RunSetup setup;
    setup.search.pitch = search_pitch;
    const RunReport run = route_all(world, setup);
    require(run.complete(), "dual-chirality adjacent redundant-pad connector with blocked primary exit must route completely: " + run.summary(board));
    require(run.coupled_pairs == 1, "dual-chirality adjacent redundant-pad connector must couple 1/1 pair: " + run.summary(board));
    const std::vector<Item> routed = world.routed();
    const CheckReport check = verify(board, routed);
    require(check.ok(), "dual-chirality redundant-pad board must pass verify cleanly: " + fault_summary(check));

    for (const int net : {dp, dn}) {
        std::map<std::tuple<std::size_t, Nm, Nm>, std::vector<Point>> adj;
        for (const Item& it : routed) {
            if (it.kind != ItemKind::track || it.net != net || it.shape.count < 2) continue;
            const Point a = it.shape.core[0], b = it.shape.core[1];
            if (a == b) continue;
            adj[{it.first, a.x, a.y}].push_back(b);
            adj[{it.first, b.x, b.y}].push_back(a);
        }
        for (const auto& [key, nbrs] : adj) {
            const Point v{std::get<1>(key), std::get<2>(key)};
            for (std::size_t i = 0; i < nbrs.size(); ++i)
                for (std::size_t j = i + 1; j < nbrs.size(); ++j) {
                    const __int128 dot = static_cast<__int128>(nbrs[i].x - v.x) * static_cast<__int128>(nbrs[j].x - v.x) +
                                         static_cast<__int128>(nbrs[i].y - v.y) * static_cast<__int128>(nbrs[j].y - v.y);
                    const __int128 cross = static_cast<__int128>(nbrs[i].x - v.x) * static_cast<__int128>(nbrs[j].y - v.y) -
                                           static_cast<__int128>(nbrs[i].y - v.y) * static_cast<__int128>(nbrs[j].x - v.x);
                    require(!(cross == 0 && dot > 0), "coupled differential pair must have zero 180-degree hairpins");
                    require(dot <= 0, "coupled differential pair must have zero acute bends");
                }
        }
    }
}

void power_cluster_multicap_multipin_vin_daisy_chain_zero_acute() {
    using namespace fixture;
    const int gnd = 0, vin = 1;
    Board board = make_six_layer_board(gnd, vin);
    board.nets = {{"GND", 1}, {"VIN", 1}};
    board.rules.layers[pwr_layer].regions = {
        Region{vin, {{guard_inset, guard_inset}, {board_w - guard_inset, guard_inset}, {board_w - guard_inset, board_h - guard_inset}, {guard_inset, board_h - guard_inset}}, 1, power_clear, power_width}
    };
    const Point u_p8{4 * unit, 6 * unit};
    const Point u_p12{4 * unit, 8 * unit};
    const Point c1_vin{65 * unit / 10, 6 * unit};
    const Point c2_vin{88 * unit / 10, 6 * unit};
    const Point c3_vin{10 * unit, 8 * unit};
    board.fixed.push_back(rect_pad(vin, u_p8, pwr_pad_half, pwr_pad_half, "U1.8", 0));
    board.fixed.push_back(rect_pad(vin, u_p12, pwr_pad_half, pwr_pad_half, "U1.12", 0));
    board.fixed.push_back(rect_pad(vin, c1_vin, cap_pad_half, cap_pad_half, "C1.1", 0));
    board.fixed.push_back(rect_pad(gnd, {c1_vin.x, c1_vin.y - 2 * unit}, cap_pad_half, cap_pad_half, "C1.2", 0));
    board.fixed.push_back(rect_pad(vin, c2_vin, cap_pad_half, cap_pad_half, "C2.1", 0));
    board.fixed.push_back(rect_pad(gnd, {c2_vin.x, c2_vin.y - 2 * unit}, cap_pad_half, cap_pad_half, "C2.2", 0));
    board.fixed.push_back(rect_pad(vin, c3_vin, cap_pad_half, cap_pad_half, "C3.1", 0));
    board.fixed.push_back(rect_pad(gnd, {c3_vin.x, c3_vin.y + 2 * unit}, cap_pad_half, cap_pad_half, "C3.2", 0));
    board.fixed.push_back(rect_pad(vin, {19 * unit, 8 * unit}, pwr_pad_half, pwr_pad_half, "U2.1", 0));
    board.pin_current["U1.8"] = 0.35;
    board.pin_current["U1.12"] = 0.35;
    board.pin_current["U2.1"] = -0.7;
    board.validate();

    World world(board);
    RunSetup setup;
    setup.search.pitch = search_pitch;
    const RunReport run = route_all(world, setup);
    require(run.complete(), "multi-pin VIN + 3-cap daisy-chain power cluster must complete cleanly: " + run.summary(board));
    const std::vector<Item> routed = world.routed();
    const CheckReport check = verify(board, routed);
    require(check.ok(), "multi-pin VIN + 3-cap daisy-chain power cluster must pass verify cleanly: " + fault_summary(check));

    std::vector<Item> surface;
    const std::array<std::size_t, 5> cluster_pad_indices{0, 1, 2, 4, 6};
    for (const std::size_t idx : cluster_pad_indices) surface.push_back(board.fixed[idx]);
    for (const Item& it : routed)
        if (it.net == vin && it.kind == ItemKind::track && it.first == 0) surface.push_back(it);
    std::vector<char> vis(surface.size(), 0);
    std::vector<std::size_t> q{0};
    vis[0] = 1;
    for (std::size_t qi = 0; qi < q.size(); ++qi)
        for (std::size_t j = 0; j < surface.size(); ++j)
            if (!vis[j] && touching(surface[q[qi]].shape, surface[j].shape)) {
                vis[j] = 1;
                q.push_back(j);
            }
    for (std::size_t k = 0; k < cluster_pad_indices.size(); ++k)
        require(vis[k] != 0, "multi-pin VIN sibling and all daisy-chained shunt caps (C1..C3) must join on F.Cu surface copper, missing slot " + std::to_string(k));

    std::map<std::pair<Nm, Nm>, std::vector<Point>> adj;
    for (const Item& it : routed) {
        if (it.net != vin || it.kind != ItemKind::track || it.first != 0 || it.shape.count < 2) continue;
        const Point a = it.shape.core[0], b = it.shape.core[1];
        if (a == b) continue;
        adj[{a.x, a.y}].push_back(b);
        adj[{b.x, b.y}].push_back(a);
    }
    for (const auto& [vk, nbrs] : adj) {
        const Point v{vk.first, vk.second};
        for (std::size_t i = 0; i < nbrs.size(); ++i)
            for (std::size_t j = i + 1; j < nbrs.size(); ++j) {
                const __int128 dot = static_cast<__int128>(nbrs[i].x - v.x) * static_cast<__int128>(nbrs[j].x - v.x) +
                                     static_cast<__int128>(nbrs[i].y - v.y) * static_cast<__int128>(nbrs[j].y - v.y);
                require(dot <= 0, "multi-cap VIN power cluster must have 0 acute bends on F.Cu");
            }
    }
}

void foreign_via_to_pad_clearance_enforced() {
    using namespace fixture;
    const int gnd = 0, sig_a = 1, sig_b = 2, pwr = 3;
    const std::size_t rear = four_layers - 1;
    Board board;
    board.outline = {0, 0, board_w, board_h};
    board.rules.layers = {
        {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, core_gap},
        {"In1.Cu", LayerKind::plane, gnd, {{gnd, {{0, 0}, {board_w, 0}, {board_w, board_h}, {0, board_h}}, 0, clearance, track_width, 0}}, {}, inner_copper, core_gap},
        {"In2.Cu", LayerKind::plane, gnd, {{gnd, {{0, 0}, {board_w, 0}, {board_w, board_h}, {0, board_h}}, 0, clearance, track_width, 0}}, {}, inner_copper, core_gap},
        {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, 0},
    };
    board.rules.classes = {
        {"Default", track_width, clearance, 0},
        {"POWER", power_width, clearance, 0},
    };
    board.rules.vias = {{"through", via_pad, via_drill, 0, rear}};
    board.rules.edge_clearance = edge_clear;
    board.rules.hole_clearance = hole_clear;
    board.rules.hole_spacing = hole_space;
    board.rules.least_track = least_track;
    board.rules.pad_vias = true;
    board.references = {gnd};
    board.nets = {{"GND", 1}, {"SIG_A", 0}, {"SIG_B", 0}, {"PWR_3V3", 1}};

    const Point sig_pad_pt{8 * unit, 8 * unit};
    const Point pwr_pad_pt{14 * unit, 8 * unit};
    board.fixed.push_back(rect_pad(sig_b, sig_pad_pt, pad_half, pad_half, "U1.1", 0));
    board.fixed.push_back(rect_pad(pwr, pwr_pad_pt, pad_half, pad_half, "U2.1", 0));
    board.fixed.push_back(rect_pad(sig_a, {4 * unit, 8 * unit}, pad_half, pad_half, "U3.1", 0));
    board.fixed.push_back(rect_pad(sig_a, {18 * unit, 8 * unit}, pad_half, pad_half, "U4.1", rear));
    board.validate();

    const Nm gen_dam = static_cast<Nm>(constants::via_foreign_pad_dam.value);
    const Nm pwr_dam = static_cast<Nm>(constants::power_via_foreign_pad_dam.value);
    const Nm eps = unit / 100;
    const Item sig_via_near = via(board, sig_a, {sig_pad_pt.x + pad_half + via_pad / 2 + gen_dam - eps, sig_pad_pt.y});
    const Item sig_via_ok = via(board, sig_a, {sig_pad_pt.x + pad_half + via_pad / 2 + gen_dam + eps, sig_pad_pt.y});
    const Item pwr_via_near = via(board, sig_a, {pwr_pad_pt.x + pad_half + via_pad / 2 + pwr_dam - eps, pwr_pad_pt.y});
    const Item pwr_via_ok = via(board, sig_a, {pwr_pad_pt.x + pad_half + via_pad / 2 + pwr_dam + eps, pwr_pad_pt.y});
    require(board.rules.between(sig_via_near, board.fixed[0], board.nets) >= gen_dam, "foreign general via-to-pad clearance must enforce >= 0.12 mm");
    require(board.rules.between(pwr_via_near, board.fixed[1], board.nets) >= pwr_dam, "foreign POWER via-to-pad clearance must enforce >= 0.15 mm");

    World world(board);
    require(world.conflict(sig_via_near).has_value(), "world must reject general via closer than 0.12 mm to foreign pad");
    require(!world.conflict(sig_via_ok).has_value(), "world must accept general via beyond 0.12 mm from foreign pad");
    require(world.conflict(pwr_via_near).has_value(), "world must reject via closer than 0.15 mm to foreign POWER pad");
    require(!world.conflict(pwr_via_ok).has_value(), "world must accept via beyond 0.15 mm from foreign POWER pad");

    RunSetup setup;
    setup.search.pitch = search_pitch;
    const RunReport run = route_all(world, setup);
    require(run.complete(), "foreign via-to-pad clearance board must route cleanly: " + run.summary(board));
    const std::vector<Item> routed = world.routed();
    const CheckReport check = verify(board, routed);
    require(check.ok(), "foreign via-to-pad clearance board must pass verify cleanly: " + fault_summary(check));
    for (const Item& it : routed) {
        if (it.kind != ItemKind::via) continue;
        for (const Item& pad : board.fixed) {
            if (pad.kind != ItemKind::pad || pad.net == it.net) continue;
            const bool is_pwr = board.rules.classes[board.nets[static_cast<std::size_t>(pad.net)].net_class].track > track_width ||
                                board.rules.classes[board.nets[static_cast<std::size_t>(it.net)].net_class].track > track_width;
            const Nm need = is_pwr ? pwr_dam : gen_dam;
            require(apart(it.shape, pad.shape, need), "routed via must respect foreign via-to-pad clearance (0.12 mm general / 0.15 mm POWER)");
        }
    }
}

void no_colocated_duplicate_return_vias() {
    using namespace fixture;
    const int gnd = 0, pwr = 1, dp = 2, dn = 3;
    Board board = make_six_layer_board(gnd, pwr);
    board.nets = {{"GND", 1}, {"PWR", 1}, {"USB_DP", 2}, {"USB_DN", 2}};
    board.pairs.insert({dp, dn});
    board.pair_skew["USB_DP"] = pair_skew;
    board.pair_skew["USB_DN"] = pair_skew;
    board.fixed.push_back(rect_pad(gnd, {2 * unit, 2 * unit}, pad_half, pad_half, "J0.1", 0));
    board.fixed.push_back(rect_pad(pwr, {2 * unit, 14 * unit}, pad_half, pad_half, "J0.2", 0));
    board.fixed.push_back(rect_pad(dp, {5 * unit, 7 * unit}, pad_half, pad_half, "U1.1", 0));
    board.fixed.push_back(rect_pad(dn, {5 * unit, 8 * unit}, pad_half, pad_half, "U1.2", 0));
    board.fixed.push_back(rect_pad(dp, {18 * unit, 7 * unit}, pad_half, pad_half, "U2.1", bot_layer));
    board.fixed.push_back(rect_pad(dn, {18 * unit, 8 * unit}, pad_half, pad_half, "U2.2", bot_layer));
    board.fixed.push_back({ItemKind::keepout, no_net, 0, bot_layer, rectangle({10 * unit, 55 * unit / 10, 13 * unit, 66 * unit / 10}), 0, "ko_top"});
    board.fixed.push_back({ItemKind::keepout, no_net, 0, bot_layer, rectangle({10 * unit, 84 * unit / 10, 13 * unit, 95 * unit / 10}), 0, "ko_bot"});
    board.validate();

    World world(board);
    RunSetup setup;
    setup.search.pitch = search_pitch;
    const RunReport run = route_all(world, setup);
    require(run.complete(), "return-via dedup board must route cleanly: " + run.summary(board));
    require(run.coupled_pairs == 1, "return-via dedup board must couple 1/1 pair: " + run.summary(board));
    const std::vector<Item> routed = world.routed();
    const CheckReport check = verify(board, routed);
    require(check.ok(), "return-via dedup board must pass verify cleanly: " + fault_summary(check));
    std::vector<Item> all_vias;
    for (const Item& it : routed)
        if (it.kind == ItemKind::via) all_vias.push_back(it);
    require(all_vias.size() >= 4, "pair transition must place transition and return vias");
    for (std::size_t i = 0; i < all_vias.size(); ++i)
        for (std::size_t j = i + 1; j < all_vias.size(); ++j) {
            const double d = length_of(all_vias[i].shape.core[0], all_vias[j].shape.core[0]);
            const double min_d = static_cast<double>(all_vias[i].drill) / 2.0 + static_cast<double>(all_vias[j].drill) / 2.0 + static_cast<double>(board.rules.hole_spacing);
            require(d >= min_d - 1.0, "no two vias (even same-net GND return vias) may be co-located or violate hole spacing");
        }
}

void no_sub_50um_degenerate_skew_bumps() {
    using namespace fixture;
    const int gnd = 0, pwr = 1, dp = 2, dn = 3;
    Board board = make_six_layer_board(gnd, pwr);
    board.nets = {{"GND", 1}, {"PWR", 1}, {"USB_DP", 2}, {"USB_DN", 2}};
    board.pairs.insert({dp, dn});
    board.validate();

    const NetClass& entry = board.rules.classes[2];
    const Nm half_w = (entry.pair_width + 1) / 2;
    const Nm run_len = 8 * unit;
    {
        World world(board);
        const std::size_t a_id = world.add({ItemKind::track, dp, 0, 0, capsule({4 * unit, 6 * unit}, {4 * unit + run_len, 6 * unit}, half_w), 0, {}, 0});
        const std::size_t b_id = world.add({ItemKind::track, dn, 0, 0, capsule({4 * unit, 6 * unit + entry.pair_width + entry.pair_gap}, {4 * unit + run_len, 6 * unit + entry.pair_width + entry.pair_gap}, half_w), 0, {}, 0});
        PairResult res;
        res.coupled = true;
        res.first_items = {a_id};
        res.second_items = {b_id};
        res.first_trunk = {a_id};
        res.second_trunk = {b_id};
        res.first_length = static_cast<double>(run_len);
        res.second_length = static_cast<double>(run_len);
        res.runs = {{a_id, b_id}};
        even_out(world, entry, 10000, res, true, -6000.0, std::nullopt);
        require(res.bumps == 0, "sub-50um skew amplitude must not emit degenerate micro-bumps");
        for (const Item& it : world.routed())
            if (it.kind == ItemKind::track && it.shape.count >= 2)
                require(length_of(it.shape.core[0], it.shape.core[1]) >= constants::min_pair_segment.value, "pair tracks must never emit zero-length or sub-micron stubs");
    }
    {
        World world(board);
        const std::size_t a_id = world.add({ItemKind::track, dp, 0, 0, capsule({4 * unit, 6 * unit}, {4 * unit + run_len, 6 * unit}, half_w), 0, {}, 0});
        const std::size_t b_id = world.add({ItemKind::track, dn, 0, 0, capsule({4 * unit, 6 * unit + entry.pair_width + entry.pair_gap}, {4 * unit + run_len, 6 * unit + entry.pair_width + entry.pair_gap}, half_w), 0, {}, 0});
        PairResult res;
        res.coupled = true;
        res.first_items = {a_id};
        res.second_items = {b_id};
        res.first_trunk = {a_id};
        res.second_trunk = {b_id};
        res.first_length = static_cast<double>(run_len);
        res.second_length = static_cast<double>(run_len);
        res.runs = {{a_id, b_id}};
        even_out(world, entry, pair_skew, res, true, -1200000.0, std::nullopt);
        require(res.bumps > 0, "genuine >1mm skew must still emit valid meander bumps");
        for (const Item& it : world.routed())
            if (it.kind == ItemKind::track && it.shape.count >= 2)
                require(length_of(it.shape.core[0], it.shape.core[1]) >= constants::min_pair_segment.value, "meandered pair tracks must have no sub-micron segments");
    }
}

void cross_layer_diff_pair_avoids_180_via_hairpin() {
    using namespace fixture;
    const int gnd = 0, pwr = 1, dp = 2, dn = 3;
    Board board = make_six_layer_board(gnd, pwr);
    board.nets = {{"GND", 1}, {"PWR", 1}, {"USB_DP", 2}, {"USB_DN", 2}};
    board.pairs.insert({dp, dn});
    board.pair_skew["USB_DP"] = pair_skew;
    board.pair_skew["USB_DN"] = pair_skew;
    board.fixed.push_back(rect_pad(gnd, {2 * unit, 2 * unit}, pad_half, pad_half, "J0.1", 0));
    board.fixed.push_back(rect_pad(pwr, {2 * unit, 14 * unit}, pad_half, pad_half, "J0.2", 0));
    board.fixed.push_back(rect_pad(dp, {6 * unit, 6 * unit}, pad_half, pad_half, "U1.1", bot_layer));
    board.fixed.push_back(rect_pad(dn, {6 * unit, 7 * unit}, pad_half, pad_half, "U1.2", bot_layer));
    board.fixed.push_back(rect_pad(dn, {16 * unit, 6 * unit}, pad_half, pad_half, "U2.1", 0));
    board.fixed.push_back(rect_pad(dp, {16 * unit, 7 * unit}, pad_half, pad_half, "U2.2", 0));
    board.validate();

    World world(board);
    RunSetup setup;
    setup.search.pitch = search_pitch;
    const RunReport run = route_all(world, setup);
    require(run.complete(), "cross-layer swapped-polarity diff pair must route completely: " + run.summary(board));
    require(run.coupled_pairs == 1, "cross-layer swapped-polarity diff pair must couple 1/1: " + run.summary(board));
    const std::vector<Item> routed = world.routed();
    const CheckReport check = verify(board, routed);
    require(check.ok(), "cross-layer swapped-polarity diff pair must pass verify: " + fault_summary(check));
    for (const int net : {dp, dn}) {
        for (const Item& v : routed) {
            if (v.kind != ItemKind::via || v.net != net) continue;
            const Point vc = v.shape.core[0];
            std::vector<std::pair<std::size_t, std::pair<double, double>>> dirs;
            for (const Item& seg : routed) {
                if (seg.kind != ItemKind::track || seg.net != net || seg.shape.count < 2) continue;
                const Point a = seg.shape.core[0], b = seg.shape.core[1];
                if (a != vc && b != vc) continue;
                const Point other = a == vc ? b : a;
                const double len = length_of(vc, other);
                if (len <= 0.0) continue;
                dirs.push_back({seg.first, {static_cast<double>(other.x - vc.x) / len, static_cast<double>(other.y - vc.y) / len}});
            }
            for (std::size_t i = 0; i < dirs.size(); ++i)
                for (std::size_t j = i + 1; j < dirs.size(); ++j) {
                    if (dirs[i].first == dirs[j].first) continue;
                    const double dot = dirs[i].second.first * dirs[j].second.first + dirs[i].second.second * dirs[j].second.second;
                    require(dot < 0.95, "coupled differential pair must not enter and exit a transition via in an exact 180-degree cross-layer hairpin");
                }
        }
    }
}

void signal_return_stitching_bcu_to_in2cu_ref_plane_change() {
    using namespace fixture;
    const int gnd = 0, pwr = 1, sig_b_in2 = 2, sig_f_in2 = 3;
    Board board = make_six_layer_board(gnd, pwr);
    board.rules.layers[0].below = 99400;
    board.rules.layers[1].below = 550000;
    board.rules.layers[2].below = 108800;
    board.rules.layers[3].below = 550000;
    board.rules.layers[4].below = 99400;
    board.nets = {{"GND", 1}, {"PWR", 1}, {"SIG_B_IN2", 0}, {"SIG_F_IN2", 0}};
    board.nets[static_cast<std::size_t>(sig_b_in2)].layers = {0, 0, 1, 0, 0, 1};
    board.nets[static_cast<std::size_t>(sig_f_in2)].layers = {1, 0, 1, 0, 0, 0};
    board.fixed.push_back(rect_pad(gnd, {2 * unit, 2 * unit}, pad_half, pad_half, "J0.1", 0));
    board.fixed.push_back(rect_pad(pwr, {2 * unit, 14 * unit}, pad_half, pad_half, "J0.2", 0));
    board.fixed.push_back(rect_pad(sig_b_in2, {8 * unit, 8 * unit}, pad_half, pad_half, "U1.1", bot_layer));
    board.fixed.push_back(rect_pad(sig_b_in2, {13 * unit, 8 * unit}, pad_half, pad_half, "U1.2", 2));
    board.fixed.push_back(rect_pad(sig_f_in2, {16 * unit, 12 * unit}, pad_half, pad_half, "U2.1", 0));
    board.fixed.push_back(rect_pad(sig_f_in2, {20 * unit, 12 * unit}, pad_half, pad_half, "U2.2", 2));
    board.validate();

    World world(board);
    require(world.ref_layer(2) && *world.ref_layer(2) == 3, "In2.Cu nearest plane in JLC06161H-3313 stackup is In3.Cu PWR");
    RunSetup setup;
    setup.search.pitch = search_pitch;
    const RunReport run = route_all(world, setup);
    require(run.complete(), "B.Cu<->In2.Cu vs F.Cu<->In2.Cu signal return board must complete: " + run.summary(board));
    const std::vector<Item> routed = world.routed();
    const CheckReport check = verify(board, routed);
    require(check.ok(), "signal return stitching board must pass verify: " + fault_summary(check));

    std::vector<Point> b_in2_vias, f_in2_vias, gnd_vias;
    for (const Item& it : routed) {
        if (it.kind != ItemKind::via) continue;
        if (it.net == sig_b_in2) b_in2_vias.push_back(it.shape.core[0]);
        else if (it.net == sig_f_in2) f_in2_vias.push_back(it.shape.core[0]);
        else if (it.net == gnd) gnd_vias.push_back(it.shape.core[0]);
    }
    require(!b_in2_vias.empty(), "SIG_B_IN2 must place a B.Cu<->In2.Cu transition via");
    require(!f_in2_vias.empty(), "SIG_F_IN2 must place an F.Cu<->In2.Cu transition via");
    for (const Point& v : b_in2_vias) {
        bool near_gnd = false;
        for (const Point& g : gnd_vias)
            if (length_of(v, g) <= constants::signal_return_reach.value + 1.0) near_gnd = true;
        require(near_gnd, "B.Cu<->In2.Cu transition via crossing In4.Cu<->In1.Cu must receive a stitched GND return via within signal_return_reach");
    }
    for (const Point& v : f_in2_vias) {
        bool near_gnd = false;
        for (const Point& g : gnd_vias)
            if (length_of(v, g) <= constants::signal_return_reach.value + 1.0) near_gnd = true;
        require(!near_gnd, "F.Cu<->In2.Cu transition via sharing In1.Cu reference plane must not receive an unnecessary return via");
    }
}

void escape_and_stub_min_track_and_aligned_adjacent_pin_bridge() {
    using namespace fixture;
    const Nm min_sw = 250000;
    {
        const int gnd = 0, sw = 1, sig = 2;
        Board board = make_six_layer_board(gnd, no_net);
        board.rules.layers[pwr_layer].kind = LayerKind::signal;
        board.nets = {{"GND", 0}, {"SW_NODE", 0}, {"SIG", 0}};
        board.nets[static_cast<std::size_t>(sw)].min_track = min_sw;
        const Nm y_top = 6 * unit;
        const Nm y_bot = 6 * unit + 2 * unit;
        for (std::size_t i = 0; i < 10; ++i) {
            const int n = i == 3 ? sw : (i % 2 == 0 ? gnd : sig);
            board.fixed.push_back(rect_pad(n, {4 * unit + static_cast<Nm>(i) * df40_pitch, y_top}, df40_pad_w / 2, df40_pad_h / 2, "U1." + std::to_string(i + 1), 0));
            board.fixed.push_back(rect_pad(i % 2 == 0 ? gnd : sig, {4 * unit + static_cast<Nm>(i) * df40_pitch, y_bot}, df40_pad_w / 2, df40_pad_h / 2, "U1." + std::to_string(i + 11), 0));
        }
        board.fixed.push_back(rect_pad(sw, {12 * unit, 12 * unit}, pad_half, pad_half, "L1.1", 0));
        board.fixed.push_back(rect_pad(sig, {14 * unit, 12 * unit}, pad_half, pad_half, "R1.1", 0));
        board.validate();
        const Escape esc = plan_escape(board, "POWER");
        require(esc.held(), "escape with net.min_track=0.25mm must succeed: " + esc.report());
        bool saw_sw = false;
        for (const Item& it : esc.copper) {
            if (it.kind == ItemKind::track && it.net == sw) {
                saw_sw = true;
                require(2 * it.shape.radius >= min_sw, "plan_escape stub for net.min_track=0.25mm must be at least 0.250 mm wide");
            }
        }
        require(saw_sw, "plan_escape must emit track copper for SW_NODE");
    }
    {
        const int gnd = 0, pwr = 1, cboot = 2, aux = 3;
        Board board = make_six_layer_board(gnd, pwr);
        board.nets = {{"GND", 1}, {"PWR", 1}, {"CBOOT", 0}, {"AUX", 0}};
        board.nets[static_cast<std::size_t>(cboot)].min_track = min_sw;
        const Nm pitch = 500000;
        const Nm pad_w = 240000;
        const Nm pad_h1 = 700000;
        const Nm pad_h2 = 660000;
        const Nm base_x = 6 * unit;
        const Nm top_y = 6520000;
        const Nm bot_y = 10520000;
        for (std::size_t i = 0; i < 6; ++i) {
            const int n = (i == 2 || i == 3) ? cboot : (i % 2 == 0 ? gnd : aux);
            const Nm ph = i == 3 ? pad_h2 : pad_h1;
            board.fixed.push_back(rect_pad(n, {base_x + static_cast<Nm>(i) * pitch, top_y}, pad_w / 2, ph / 2, "U1." + std::to_string(i + 1), 0));
            board.fixed.push_back(rect_pad(i % 2 == 0 ? gnd : aux, {base_x + static_cast<Nm>(i) * pitch, bot_y}, pad_w / 2, pad_h1 / 2, "U1." + std::to_string(i + 7), 0));
        }
        board.fixed.push_back(rect_pad(cboot, {15 * unit, 4 * unit}, pad_half, pad_half, "C1.1", 0));
        board.fixed.push_back(rect_pad(pwr, {2 * unit, 14 * unit}, pad_half, pad_half, "J0.1", 0));
        board.validate();

        World world(board);
        RunSetup setup;
        setup.search.pitch = search_pitch;
        const RunReport run = route_all(world, setup);
        require(run.complete(), "CBOOT adjacent same-net pins board must route completely: " + run.summary(board));
        const std::vector<Item> routed = world.routed();
        const CheckReport check = verify(board, routed);
        require(check.ok(), "CBOOT adjacent same-net pins board must pass verify: " + fault_summary(check));
        std::map<std::pair<Nm, Nm>, std::vector<Point>> adj;
        for (const Item& it : routed) {
            if (it.kind != ItemKind::track || it.net != cboot || it.shape.count < 2) continue;
            require(2 * it.shape.radius >= min_sw, "CBOOT exit stubs and tracks must satisfy net.min_track >= 0.250 mm");
            const Point a = it.shape.core[0], b = it.shape.core[1];
            if (a == b) continue;
            adj[{a.x, a.y}].push_back(b);
            adj[{b.x, b.y}].push_back(a);
        }
        for (const auto& [vk, nbrs] : adj) {
            const Point v{vk.first, vk.second};
            for (std::size_t i = 0; i < nbrs.size(); ++i)
                for (std::size_t j = i + 1; j < nbrs.size(); ++j) {
                    const __int128 dot = static_cast<__int128>(nbrs[i].x - v.x) * static_cast<__int128>(nbrs[j].x - v.x) +
                                         static_cast<__int128>(nbrs[i].y - v.y) * static_cast<__int128>(nbrs[j].y - v.y);
                    require(dot <= 0, "adjacent same-net pin stubs must bridge orthogonally with zero acute (<90 deg) bends");
                }
        }
    }
}

void pad_center_entry_and_micro_loop_contraction() {
    using namespace fixture;
    const int gnd = 0, pwr = 1, rt = 2;
    {
        Board board = make_six_layer_board(gnd, pwr);
        board.nets = {{"GND", 1}, {"PWR", 1}, {"RT_SIG", 0}};
        const Point pad_c{8265000, 6310000};
        const Item rt_pad = rect_pad(rt, pad_c, 150000, 400000, "U1.6", 0);
        board.fixed.push_back(rt_pad);
        board.fixed.push_back(rect_pad(rt, {8265000, 12000000}, pad_half, pad_half, "R1.1", 0));
        board.fixed.push_back(rect_pad(gnd, {2 * unit, 2 * unit}, pad_half, pad_half, "J0.1", 0));
        board.fixed.push_back(rect_pad(pwr, {2 * unit, 14 * unit}, pad_half, pad_half, "J0.2", 0));
        board.validate();

        World world(board);
        RunSetup setup;
        setup.search.pitch = search_pitch;
        const RunReport run = route_all(world, setup);
        require(run.complete(), "elongated off-grid pad entry board must route completely: " + run.summary(board));
        const std::vector<Item> routed = world.routed();
        bool hits_interior = false;
        for (const Item& it : routed) {
            if (it.kind != ItemKind::track || it.net != rt || it.shape.count < 2) continue;
            for (const Point ep : {it.shape.core[0], it.shape.core[1]})
                if (touching(disc(ep, 0), rt_pad.shape)) hits_interior = true;
        }
        require(hits_interior, "track entering elongated off-grid pad must terminate inside pad interior (at center), never outside pad edge");
    }
    {
        Board board = make_six_layer_board(gnd, pwr);
        board.nets = {{"GND", 1}, {"PWR", 1}, {"VBUS", 1}};
        const Point p_a{5 * unit, 8 * unit};
        const Point p_b{15 * unit, 8 * unit};
        board.fixed.push_back(rect_pad(rt, p_a, pad_half, pad_half, "U1.1", 0));
        board.fixed.push_back(rect_pad(rt, p_b, pad_half, pad_half, "U2.1", 0));
        board.fixed.push_back(rect_pad(gnd, {2 * unit, 2 * unit}, pad_half, pad_half, "J0.1", 0));
        board.fixed.push_back(rect_pad(pwr, {2 * unit, 14 * unit}, pad_half, pad_half, "J0.2", 0));
        board.validate();

        World world(board);
        const Nm r = (power_width + 1) / 2;
        const Point m0{9800000, 8000000};
        const Point m1{10000000, 8200000};
        const Point m2{10200000, 8000000};
        const Point m3{10000000, 7800000};
        const Point m4{10005000, 7805000};
        world.add({ItemKind::track, rt, 0, 0, capsule(p_a, m0, r), 0, {}, 0});
        world.add({ItemKind::track, rt, 0, 0, capsule(m0, m1, r), 0, {}, 0});
        world.add({ItemKind::track, rt, 0, 0, capsule(m1, m2, r), 0, {}, 0});
        world.add({ItemKind::track, rt, 0, 0, capsule(m0, m3, r), 0, {}, 0});
        world.add({ItemKind::track, rt, 0, 0, capsule(m3, m4, r), 0, {}, 0});
        world.add({ItemKind::track, rt, 0, 0, capsule(m4, m2, r), 0, {}, 0});
        world.add({ItemKind::track, rt, 0, 0, capsule(m2, p_b, r), 0, {}, 0});

        RunSetup setup;
        setup.resume = true;
        setup.tidy = false;
        setup.search.pitch = search_pitch;
        const RunReport run = route_all(world, setup);
        require(run.complete(), "micro-loop cleanup board must remain completely connected: " + run.summary(board));
        const std::vector<Item> routed = world.routed();
        const CheckReport check = verify(board, routed);
        require(check.ok(), "micro-loop cleanup board must pass verify: " + fault_summary(check));
        for (const Item& it : routed) {
            if (it.kind != ItemKind::track || it.net != rt || it.shape.count < 2) continue;
            require(length_of(it.shape.core[0], it.shape.core[1]) >= constants::micro_seg_collapse.value,
                    "cleanup must remove or contract < 0.05 mm micro-segments inside redundant diamond micro-loops");
        }
    }
}

void partially_blocked_power_cluster_never_throws() {
    using namespace fixture;
    const int gnd = 0, vin = 1;
    Board board = make_six_layer_board(gnd, vin);
    board.nets = {{"GND", 1}, {"VIN", 1}};
    board.rules.layers[pwr_layer].regions = {
        Region{vin, {{guard_inset, guard_inset}, {board_w - guard_inset, guard_inset}, {board_w - guard_inset, board_h - guard_inset}, {guard_inset, board_h - guard_inset}}, 1, power_clear, power_width}
    };
    const Point u_p1{5 * unit, 6 * unit};
    const Point u_p2{5 * unit, 85 * unit / 10};
    const Point c1_vin{78 * unit / 10, 6 * unit};
    const Point c2_vin{78 * unit / 10, 85 * unit / 10};
    board.fixed.push_back(rect_pad(vin, u_p1, pwr_pad_half, pwr_pad_half, "U1.1", 0));
    board.fixed.push_back(rect_pad(vin, u_p2, pwr_pad_half, pwr_pad_half, "U1.2", 0));
    board.fixed.push_back(rect_pad(vin, c1_vin, cap_pad_half, cap_pad_half, "C1.1", 0));
    board.fixed.push_back(rect_pad(gnd, {c1_vin.x, c1_vin.y - 2 * unit}, cap_pad_half, cap_pad_half, "C1.2", 0));
    board.fixed.push_back(rect_pad(vin, c2_vin, cap_pad_half, cap_pad_half, "C2.1", 0));
    board.fixed.push_back(rect_pad(gnd, {c2_vin.x, c2_vin.y + 2 * unit}, cap_pad_half, cap_pad_half, "C2.2", 0));
    board.fixed.push_back(rect_pad(vin, {19 * unit, 8 * unit}, pwr_pad_half, pwr_pad_half, "U2.1", 0));
    board.fixed.push_back({ItemKind::keepout, no_net, 0, 0, rectangle({35 * unit / 10, 70 * unit / 10, 95 * unit / 10, 76 * unit / 10}), 0, "cluster_wall"});
    board.pin_current["U1.1"] = 0.6;
    board.pin_current["U1.2"] = 0.6;
    board.pin_current["U2.1"] = -1.2;
    board.validate();

    World world(board);
    RunSetup setup;
    setup.search.pitch = search_pitch;
    const RunReport run = route_all(world, setup);
    require(run.complete(), "partially-blocked power cluster must route cleanly without throwing: " + run.summary(board));
    const std::vector<Item> routed = world.routed();
    const CheckReport check = verify(board, routed);
    require(check.ok(), "partially-blocked power cluster must pass verify cleanly: " + fault_summary(check));
}

void deg1_stub_tip_and_wide_track_via_center_snap() {
    using namespace fixture;
    const int gnd = 0, pwr = 1, sig_a = 2, sig_b = 3;
    {
        Board board = make_six_layer_board(gnd, pwr);
        board.nets = {{"GND", 1}, {"PWR", 1}, {"SIG_DIAG", 0}, {"SIG_DF40", 0}};
        const Point p_a1{4000000, 8000000};
        const Point s_a1{4445100, 8004900};
        const Point g_a0{4450000, 8000000};
        const Point g_a1{5300000, 7150000};
        const Point p_a2{6000000, 7150000};
        board.fixed.push_back(rect_pad(sig_a, p_a1, pad_half, pad_half, "U1.4", 0));
        board.fixed.push_back(rect_pad(sig_a, p_a2, pad_half, pad_half, "U2.4", 0));

        const Point p_b1{8000000, 10000000};
        const Point s_b1{8735000, 10000000};
        const Point g_b0{8700000, 10000000};
        const Point g_b1{9500000, 10800000};
        const Point p_b2{10500000, 10800000};
        board.fixed.push_back(rect_pad(sig_b, p_b1, pad_half, pad_half, "J1.1", 0));
        board.fixed.push_back(rect_pad(sig_b, p_b2, pad_half, pad_half, "J2.1", 0));
        board.fixed.push_back(rect_pad(gnd, {2 * unit, 2 * unit}, pad_half, pad_half, "J0.1", 0));
        board.fixed.push_back(rect_pad(pwr, {2 * unit, 14 * unit}, pad_half, pad_half, "J0.2", 0));
        board.validate();

        World world(board);
        const Nm sr = (track_width + 1) / 2;
        world.add({ItemKind::track, sig_a, 0, 0, capsule(p_a1, s_a1, sr), 0, {}, 0});
        world.add({ItemKind::track, sig_a, 0, 0, capsule(g_a0, g_a1, sr), 0, {}, 0});
        world.add({ItemKind::track, sig_a, 0, 0, capsule(g_a1, p_a2, sr), 0, {}, 0});

        world.add({ItemKind::track, sig_b, 0, 0, capsule(p_b1, s_b1, sr), 0, {}, 0});
        world.add({ItemKind::track, sig_b, 0, 0, capsule(g_b0, g_b1, sr), 0, {}, 0});
        world.add({ItemKind::track, sig_b, 0, 0, capsule(g_b1, p_b2, sr), 0, {}, 0});

        RunSetup setup;
        setup.resume = true;
        setup.tidy = false;
        setup.search.pitch = search_pitch;
        const RunReport run = route_all(world, setup);
        require(run.complete(), "stub-to-grid 7um and 35um mismatch cleanup board must remain connected: " + run.summary(board));
        const std::vector<Item> routed = world.routed();
        const CheckReport check = verify(board, routed);
        require(check.ok(), "stub-to-grid mismatch cleanup board must pass verify: " + fault_summary(check));

        for (const int n : {sig_a, sig_b}) {
            std::map<std::pair<Nm, Nm>, std::vector<Point>> adj;
            for (const Item& it : routed) {
                if (it.kind != ItemKind::track || it.net != n || it.shape.count < 2) continue;
                const Point a = it.shape.core[0], b = it.shape.core[1];
                if (a == b) continue;
                adj[{a.x, a.y}].push_back(b);
                adj[{b.x, b.y}].push_back(a);
            }
            std::size_t deg1_count = 0;
            for (const auto& [vk, nbrs] : adj) {
                if (nbrs.size() == 1) ++deg1_count;
                const Point v{vk.first, vk.second};
                for (std::size_t i = 0; i < nbrs.size(); ++i)
                    for (std::size_t j = i + 1; j < nbrs.size(); ++j) {
                        const __int128 dot = static_cast<__int128>(nbrs[i].x - v.x) * static_cast<__int128>(nbrs[j].x - v.x) +
                                             static_cast<__int128>(nbrs[i].y - v.y) * static_cast<__int128>(nbrs[j].y - v.y);
                        require(dot <= 0, "snapped stub-to-grid vertex must have zero acute bends");
                    }
            }
            require(deg1_count == 2, "snapped 2-pin net must have exactly 2 degree-1 endpoints (at its two pads), zero internal stub overhangs");
        }
    }
    {
        Board board = make_six_layer_board(gnd, no_net);
        board.rules.layers[pwr_layer].kind = LayerKind::signal;
        board.nets = {{"GND", 1}, {"V3V3", 1}};
        const int v3v3 = 1;
        const Point p_west{4600000, 9260000};
        const Point via_pt{7050000, 9260000};
        const Point p_south{6850000, 7500000};
        const Point stop_short{6850000, 9240000};
        const Point p_bot{9500000, 9260000};
        board.fixed.push_back(rect_pad(v3v3, p_west, pwr_pad_half, pwr_pad_half, "U1.1", 0));
        board.fixed.push_back(rect_pad(v3v3, p_south, pwr_pad_half, pwr_pad_half, "U2.1", 0));
        board.fixed.push_back(rect_pad(v3v3, p_bot, pwr_pad_half, pwr_pad_half, "U3.1", bot_layer));
        board.fixed.push_back(rect_pad(gnd, {2 * unit, 2 * unit}, pad_half, pad_half, "J0.1", 0));
        board.validate();

        World world(board);
        const Nm pr = (power_width + 1) / 2;
        world.add({ItemKind::track, v3v3, 0, 0, capsule(p_west, via_pt, pr), 0, {}, 0});
        world.add({ItemKind::track, v3v3, 0, 0, capsule(p_south, stop_short, pr), 0, {}, 0});
        world.add(via(board, v3v3, via_pt));
        world.add({ItemKind::track, v3v3, bot_layer, bot_layer, capsule(via_pt, p_bot, pr), 0, {}, 0});

        RunSetup setup;
        setup.resume = true;
        setup.tidy = false;
        setup.search.pitch = search_pitch;
        const RunReport run = route_all(world, setup);
        require(run.complete(), "wide track stopping short of via center must remain connected: " + run.summary(board));
        require(run.lifted.empty(), "wide track stopping short of via center must resume V3V3 without lifting: " + run.summary(board));
        const std::vector<Item> routed = world.routed();
        const CheckReport check = verify(board, routed);
        require(check.ok(), "wide track snapped to via center must pass verify: " + fault_summary(check));

        std::map<std::pair<Nm, Nm>, std::vector<Point>> adj;
        for (const Item& it : routed) {
            if (it.kind != ItemKind::track || it.net != v3v3 || it.first != 0 || it.shape.count < 2) continue;
            const Point a = it.shape.core[0], b = it.shape.core[1];
            if (a == b) continue;
            adj[{a.x, a.y}].push_back(b);
            adj[{b.x, b.y}].push_back(a);
        }
        for (const auto& [vk, nbrs] : adj) {
            const Point v{vk.first, vk.second};
            if (nbrs.size() == 1) {
                const bool at_anchor = v == p_west || v == p_south || v == via_pt;
                require(at_anchor, "wide F.Cu track must not stop short of via center as an unanchored degree-1 stub");
            }
            for (std::size_t i = 0; i < nbrs.size(); ++i)
                for (std::size_t j = i + 1; j < nbrs.size(); ++j) {
                    const __int128 dot = static_cast<__int128>(nbrs[i].x - v.x) * static_cast<__int128>(nbrs[j].x - v.x) +
                                         static_cast<__int128>(nbrs[i].y - v.y) * static_cast<__int128>(nbrs[j].y - v.y);
                    require(dot <= 0, "wide track snapped to via center must introduce zero acute bends");
                }
        }
    }
}

void sub_micron_global_segment_contraction() {
    using namespace fixture;
    const int gnd = 0, pwr = 1, cboot = 2;
    Board board = make_six_layer_board(gnd, pwr);
    board.nets = {{"GND", 1}, {"PWR", 1}, {"CBOOT", 0}};
    const Point p_left{7000000, 6764990};
    const Point j_hi{8425000, 6764990};
    const Point j_lo{8425000, 6764980};
    const Point p_top{8425100, 6250000};
    const Point p_right{9800000, 6764990};
    board.fixed.push_back(rect_pad(cboot, p_left, pad_half, pad_half, "U1.1", 0));
    board.fixed.push_back(rect_pad(cboot, p_top, pad_half, pad_half, "C1.1", 0));
    board.fixed.push_back(rect_pad(cboot, p_right, pad_half, pad_half, "R1.1", 0));
    board.fixed.push_back(rect_pad(gnd, {2 * unit, 2 * unit}, pad_half, pad_half, "J0.1", 0));
    board.fixed.push_back(rect_pad(pwr, {2 * unit, 14 * unit}, pad_half, pad_half, "J0.2", 0));
    board.validate();

    World world(board);
    const Nm sr = (track_width + 1) / 2;
    world.add({ItemKind::track, cboot, 0, 0, capsule(p_left, j_hi, sr), 0, {}, 0});
    world.add({ItemKind::track, cboot, 0, 0, capsule(j_hi, p_right, sr), 0, {}, 0});
    world.add({ItemKind::track, cboot, 0, 0, capsule(j_hi, j_lo, sr), 0, {}, 0});
    world.add({ItemKind::track, cboot, 0, 0, capsule(j_lo, p_top, sr), 0, {}, 0});

    RunSetup setup;
    setup.resume = true;
    setup.tidy = false;
    setup.search.pitch = search_pitch;
    const RunReport run = route_all(world, setup);
    require(run.complete(), "sub-micron 0.1um contraction board must remain completely connected: " + run.summary(board));
    const std::vector<Item> routed = world.routed();
    const CheckReport check = verify(board, routed);
    require(check.ok(), "sub-micron contraction board must pass verify: " + fault_summary(check));
    for (const Item& it : routed) {
        if (it.kind != ItemKind::track || it.shape.count < 2) continue;
        require(length_of(it.shape.core[0], it.shape.core[1]) >= constants::sub_micron_seg_limit.value,
                "global cleanup must contract all < 1 um (1000 nm) micro-segments across all nets");
    }
}

void pair_gate_and_interleaved_usb_zero_180_via_hairpin() {
    using namespace fixture;
    const int gnd = 0, pwr = 1, dp = 2, dn = 3;
    const auto assert_no_cross_layer_hairpin = [](const std::vector<Item>& routed, int net_a, int net_b) {
        for (const int net : {net_a, net_b}) {
            for (const Item& v : routed) {
                if (v.kind != ItemKind::via || v.net != net) continue;
                const Point vc = v.shape.core[0];
                std::vector<std::pair<std::size_t, std::pair<double, double>>> dirs;
                for (const Item& seg : routed) {
                    if (seg.kind != ItemKind::track || seg.net != net || seg.shape.count < 2) continue;
                    const Point a = seg.shape.core[0], b = seg.shape.core[1];
                    if (a != vc && b != vc) continue;
                    const Point other = a == vc ? b : a;
                    const double len = length_of(vc, other);
                    if (len <= 0.0) continue;
                    dirs.push_back({seg.first, {static_cast<double>(other.x - vc.x) / len, static_cast<double>(other.y - vc.y) / len}});
                }
                for (std::size_t i = 0; i < dirs.size(); ++i)
                    for (std::size_t j = i + 1; j < dirs.size(); ++j) {
                        if (dirs[i].first == dirs[j].first) continue;
                        const double dot = dirs[i].second.first * dirs[j].second.first + dirs[i].second.second * dirs[j].second.second;
                        require(dot < 0.866, "USB pair and redundant bridge must have zero <30-deg (180-deg foldback) cross-layer via hairpins");
                    }
            }
        }
    };
    {
        Board board = make_six_layer_board(gnd, pwr);
        board.nets = {{"GND", 1}, {"PWR", 1}, {"STM_USB_DP", 2}, {"STM_USB_DN", 2}};
        board.pairs.insert({dp, dn});
        board.pair_skew["STM_USB_DP"] = pair_skew;
        board.pair_skew["STM_USB_DN"] = pair_skew;
        board.fixed.push_back(rect_pad(gnd, {2 * unit, 2 * unit}, pad_half, pad_half, "J0.1", 0));
        board.fixed.push_back(rect_pad(pwr, {2 * unit, 14 * unit}, pad_half, pad_half, "J0.2", 0));
        board.fixed.push_back(rect_pad(dp, {6000000, 11000000}, pad_half, pad_half, "J8.1", bot_layer));
        board.fixed.push_back(rect_pad(dn, {5200000, 11000000}, pad_half, pad_half, "J8.2", bot_layer));

        const Nm qfp_x = 13000000;
        const Nm qfp_pitch = 500000;
        for (int i = 0; i < 6; ++i) {
            const int n = i == 2 ? dp : (i == 3 ? dn : gnd);
            board.fixed.push_back(rect_pad(n, {qfp_x, 5000000 + i * qfp_pitch}, 350000, 130000, "U3." + std::to_string(i + 1), 0));
        }
        board.fixed.push_back({ItemKind::keepout, no_net, 0, 0, rectangle({10200000, 4500000, 12550000, 8000000}), 0, "u3_body"});
        board.validate();

        World world(board);
        RunSetup setup;
        setup.search.pitch = search_pitch;
        const RunReport run = route_all(world, setup);
        require(run.complete(), "away-facing QFP B.Cu->F.Cu USB pair must route completely: " + run.summary(board));
        require(run.coupled_pairs == 1, "away-facing QFP B.Cu->F.Cu USB pair must couple 1/1: " + run.summary(board));
        const std::vector<Item> routed = world.routed();
        const CheckReport check = verify(board, routed);
        require(check.ok(), "away-facing QFP B.Cu->F.Cu USB pair must pass verify: " + fault_summary(check));
        assert_no_cross_layer_hairpin(routed, dp, dn);
    }
    {
        Board board = make_six_layer_board(gnd, pwr);
        board.nets = {{"GND", 1}, {"PWR", 1}, {"PD_USB_DP", 2}, {"PD_USB_DN", 2}};
        board.pairs.insert({dp, dn});
        board.pair_skew["PD_USB_DP"] = pair_skew;
        board.pair_skew["PD_USB_DN"] = pair_skew;
        board.fixed.push_back(rect_pad(gnd, {2 * unit, 2 * unit}, pad_half, pad_half, "J0.1", 0));
        board.fixed.push_back(rect_pad(pwr, {2 * unit, 14 * unit}, pad_half, pad_half, "J0.2", 0));
        const Nm row_y = 5000000;
        board.fixed.push_back(rect_pad(dp, {9250000, row_y}, 150000, 350000, "J3.B6", 0));
        board.fixed.push_back(rect_pad(dn, {9750000, row_y}, 150000, 350000, "J3.B7", 0));
        board.fixed.push_back(rect_pad(dp, {10250000, row_y}, 150000, 350000, "J3.A6", 0));
        board.fixed.push_back(rect_pad(dn, {10750000, row_y}, 150000, 350000, "J3.A7", 0));
        board.fixed.push_back({ItemKind::keepout, no_net, 0, 0, rectangle({8800000, 3500000, 11200000, 4500000}), 0, "j3_row2"});
        board.fixed.push_back(rect_pad(dp, {10000000, 12000000}, pad_half, pad_half, "U4.1", 0));
        board.fixed.push_back(rect_pad(dn, {10800000, 12000000}, pad_half, pad_half, "U4.2", 0));
        board.validate();

        World world(board);
        RunSetup setup;
        setup.search.pitch = search_pitch;
        const RunReport run = route_all(world, setup);
        require(run.complete(), "interleaved Type-C DP/DN redundant-pad pair must route completely: " + run.summary(board));
        require(run.coupled_pairs == 1, "interleaved Type-C DP/DN redundant-pad pair must couple 1/1: " + run.summary(board));
        const std::vector<Item> routed = world.routed();
        const CheckReport check = verify(board, routed);
        require(check.ok(), "interleaved Type-C DP/DN redundant-pad pair must pass verify: " + fault_summary(check));
        assert_no_cross_layer_hairpin(routed, dp, dn);
    }
}

void large_pad_vip_150um_edge_inset_margin() {
    using namespace fixture;
    const int gnd = 0, pwr = 1;
    Board board = make_six_layer_board(gnd, pwr);
    board.nets = {{"GND", 1}, {"V3V3_OUT", 1}};
    const Point ind_c{6000000, 8000000};
    const Nm ind_half_x = 1500000;
    const Nm ind_half_y = 2500000;
    const Item ind_pad = rect_pad(pwr, ind_c, ind_half_x, ind_half_y, "L4001.2", 0);
    const Nm plane_x0 = ind_c.x + ind_half_x - 1000000;
    board.rules.layers[pwr_layer].regions = {
        Region{pwr, {{plane_x0, guard_inset}, {board_w - guard_inset, guard_inset}, {board_w - guard_inset, board_h - guard_inset}, {plane_x0, board_h - guard_inset}}, 1, power_clear, power_width}
    };
    board.fixed.push_back(ind_pad);
    board.fixed.push_back(rect_pad(pwr, {16 * unit, 8 * unit}, pwr_pad_half, pwr_pad_half, "U1.1", 0));
    board.fixed.push_back(rect_pad(gnd, {2 * unit, 2 * unit}, pad_half, pad_half, "J0.1", 0));
    board.pin_current["L4001.2"] = 1.6;
    board.pin_current["U1.1"] = -1.6;
    board.validate();

    World world(board);
    RunSetup setup;
    setup.search.pitch = search_pitch;
    const RunReport run = route_all(world, setup);
    require(run.complete(), "large inductor pad plane-drop board must complete cleanly: " + run.summary(board));
    const std::vector<Item> routed = world.routed();
    const CheckReport check = verify(board, routed);
    require(check.ok(), "large inductor pad plane-drop board must pass verify: " + fault_summary(check));

    const Nm want_inset = static_cast<Nm>(constants::large_pad_vip_inset.value);
    std::size_t vip_count = 0;
    for (const Item& it : routed) {
        if (it.kind != ItemKind::via || it.net != pwr) continue;
        if (!touching(it.shape, ind_pad.shape)) continue;
        ++vip_count;
        require(contains_disc(ind_pad.shape, it.shape.core[0], it.shape.radius + want_inset),
                "VIP inside >=2.0mm large inductor pad must maintain >= 0.150 mm copper-to-pad-edge inset");
    }
    require(vip_count >= 1, "large inductor pad overlapping plane must receive at least one inset VIP");
}

void post_tidy_bcu_in2cu_off_ray_return_via_stitching() {
    using namespace fixture;
    const int gnd = 0, pwr = 1, scl = 2;
    Board board = make_six_layer_board(gnd, pwr);
    board.rules.layers[0].below = 99400;
    board.rules.layers[1].below = 550000;
    board.rules.layers[2].below = 108800;
    board.rules.layers[3].below = 550000;
    board.rules.layers[4].below = 99400;
    board.nets = {{"GND", 1}, {"PWR", 1}, {"I2C2_SCL", 0}};
    board.nets[static_cast<std::size_t>(scl)].layers = {0, 0, 1, 0, 0, 1};
    const Point v_pt{10000000, 8000000};
    const Point p_b{7000000, 8000000};
    const Point p_in2{13000000, 8000000};
    board.fixed.push_back(rect_pad(gnd, {2 * unit, 2 * unit}, pad_half, pad_half, "J0.1", 0));
    board.fixed.push_back(rect_pad(pwr, {2 * unit, 14 * unit}, pad_half, pad_half, "J0.2", 0));
    board.fixed.push_back(rect_pad(scl, p_b, pad_half, pad_half, "U1.1", bot_layer));
    board.fixed.push_back(rect_pad(scl, p_in2, pad_half, pad_half, "U2.1", 2));

    const Nm ray_r = 10000;
    const std::array<std::pair<int, int>, 8> oct_dirs{{{1, 0}, {-1, 0}, {0, 1}, {0, -1}, {1, 1}, {1, -1}, {-1, 1}, {-1, -1}}};
    for (std::size_t d = 0; d < oct_dirs.size(); ++d) {
        const auto [dx, dy] = oct_dirs[d];
        for (Nm dist = 600000; dist <= 2000000; dist += 150000) {
            const double s = (dx != 0 && dy != 0) ? constants::half_turn.value : 1.0;
            const Point kp{v_pt.x + static_cast<Nm>(std::llround(static_cast<double>(dx) * s * static_cast<double>(dist))),
                           v_pt.y + static_cast<Nm>(std::llround(static_cast<double>(dy) * s * static_cast<double>(dist)))};
            board.fixed.push_back({ItemKind::keepout, no_net, 0, 0, disc(kp, ray_r), 0, "ray_block_" + std::to_string(d)});
        }
    }
    board.validate();

    for (const bool with_tidy : {false, true}) {
        World world(board);
        const Nm sr = (track_width + 1) / 2;
        world.add({ItemKind::track, scl, bot_layer, bot_layer, capsule(p_b, v_pt, sr), 0, {}, 0});
        world.add(via(board, scl, v_pt));
        world.add({ItemKind::track, scl, 2, 2, capsule(v_pt, p_in2, sr), 0, {}, 0});

        RunSetup setup;
        setup.resume = true;
        setup.tidy = with_tidy;
        setup.tidy_resumed = with_tidy;
        setup.search.pitch = search_pitch;
        const RunReport run = route_all(world, setup);
        require(run.complete(), "off-ray and post-tidy B.Cu<->In2.Cu return-via board must complete: " + run.summary(board));
        require(run.signal_returns >= 1, "stitch_signal_returns must place a GND return via both off-ray and post-tidy");
        const std::vector<Item> routed = world.routed();
        const CheckReport check = verify(board, routed);
        require(check.ok(), "off-ray and post-tidy B.Cu<->In2.Cu return-via board must pass verify: " + fault_summary(check));
        std::vector<Point> scl_vias, gnd_vias;
        for (const Item& it : routed) {
            if (it.kind != ItemKind::via) continue;
            if (it.net == scl) scl_vias.push_back(it.shape.core[0]);
            else if (it.net == gnd) gnd_vias.push_back(it.shape.core[0]);
        }
        require(!scl_vias.empty(), "I2C2_SCL must have a B.Cu<->In2.Cu transition via");
        if (!with_tidy) require(scl_vias.front() == v_pt, "non-tidy subcase must keep via at ray-blocked site v_pt");
        for (const Point& sv : scl_vias) {
            bool found_gnd_ret = false;
            for (const Point& gv : gnd_vias)
                if (length_of(gv, sv) <= constants::signal_return_reach.value + 1.0) found_gnd_ret = true;
            require(found_gnd_ret, "every B.Cu<->In2.Cu via must have a stitched GND return via within signal_return_reach");
        }
    }
}

void late_round_caged_net_ripup_first_recovery() {
    using namespace fixture;
    const int caged = 0, blocker = 1;
    Board board;
    board.outline = {0, 0, board_w, board_h};
    board.rules.layers = {
        {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, core_gap},
        {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, 0},
    };
    board.rules.classes = {
        {"TOP_ONLY", track_width, clearance, 0, 0, 0, {1, 0}},
        {"WIDE_SIG", 2 * track_width, clearance, 0, 0, 0, {1, 1}},
    };
    board.rules.vias = {{"through", via_pad, via_drill, 0, 1}};
    board.rules.edge_clearance = edge_clear;
    board.rules.hole_clearance = hole_clear;
    board.rules.hole_spacing = hole_space;
    board.rules.least_track = least_track;
    board.rules.pad_vias = true;
    board.nets = {{"CAGED_SIG", 0}, {"BLOCKER_SIG", 1}};

    const Point caged_p1{6 * unit, 8 * unit};
    const Point caged_p2{14 * unit, 8 * unit};
    const Point blk_p1{8 * unit, 4 * unit};
    const Point blk_p2{8 * unit, 12 * unit};
    board.fixed.push_back(rect_pad(caged, caged_p1, pad_half, pad_half, "U1.1", 0));
    board.fixed.push_back(rect_pad(caged, caged_p2, pad_half, pad_half, "U2.1", 0));
    board.fixed.push_back(rect_pad(blocker, blk_p1, pad_half, pad_half, "U3.1", 0));
    board.fixed.push_back(rect_pad(blocker, blk_p2, pad_half, pad_half, "U4.1", 0));
    board.fixed.push_back({ItemKind::keepout, no_net, 0, 0, rectangle({4500000, 6200000, 8500000, 7200000}), 0, "cage_top"});
    board.fixed.push_back({ItemKind::keepout, no_net, 0, 0, rectangle({4500000, 8800000, 8500000, 9800000}), 0, "cage_bot"});
    board.fixed.push_back({ItemKind::keepout, no_net, 0, 0, rectangle({4500000, 7200000, 5200000, 8800000}), 0, "cage_back"});
    board.validate();

    World world(board);
    const Nm wr = track_width;
    world.add({ItemKind::track, blocker, 0, 0, capsule(blk_p1, blk_p2, wr), 0, {}, 0});

    RunSetup setup;
    setup.resume = true;
    setup.passes = 2;
    setup.search.pitch = search_pitch;
    const RunReport run = route_all(world, setup);
    require(run.complete(), "late-round caged net recovery must route both caged and blocker nets: " + run.summary(board));
    require(run.ripped >= 1, "late-round caged net recovery must rip and reroute the wider resumed blocker net");
    const CheckReport check = verify(board, world.routed());
    require(check.ok(), "late-round caged net recovery must pass verify: " + fault_summary(check));
}

void dead_end_failed_pair_stub_pruning() {
    using namespace fixture;
    const int gnd = 0, pwr = 1, dp = 2, dn = 3;
    Board board = make_six_layer_board(gnd, pwr);
    board.nets = {{"GND", 1}, {"PWR", 1}, {"USB_DP", 2}, {"USB_DN", 2}};
    board.pairs.insert({dp, dn});
    board.pair_skew["USB_DP"] = pair_skew;
    board.pair_skew["USB_DN"] = pair_skew;
    board.fixed.push_back(rect_pad(gnd, {2 * unit, 2 * unit}, pad_half, pad_half, "J0.1", 0));
    board.fixed.push_back(rect_pad(pwr, {2 * unit, 14 * unit}, pad_half, pad_half, "J0.2", 0));
    const Nm row_y = 5 * unit;
    for (std::size_t idx = 0; idx < df40_pins; ++idx) {
        const Nm px = 8 * unit + static_cast<Nm>(idx) * df40_pitch;
        const int net = idx == 2 ? dp : (idx == 3 ? dn : (idx == 5 ? dp : (idx == 6 ? dn : no_net)));
        board.fixed.push_back(rect_pad(net, {px, row_y}, df40_pad_w / 2, df40_pad_h / 2, "J1." + std::to_string(idx + 1), 0));
    }
    board.fixed.push_back(rect_pad(dp, {10 * unit, 12 * unit}, pad_half, pad_half, "U1.1", bot_layer));
    board.fixed.push_back(rect_pad(dn, {11 * unit, 12 * unit}, pad_half, pad_half, "U1.2", bot_layer));
    board.fixed.push_back({ItemKind::keepout, no_net, 0, 0, rectangle({0, 7500000, 9750000, 8500000}), 0, "wall_f_left"});
    board.fixed.push_back({ItemKind::keepout, no_net, 0, 0, rectangle({10250000, 7500000, board_w, 8500000}), 0, "wall_f_right"});
    board.fixed.push_back({ItemKind::keepout, no_net, 2, 2, rectangle({0, 7500000, board_w, 8500000}), 0, "wall_in2"});
    board.fixed.push_back({ItemKind::keepout, no_net, bot_layer, bot_layer, rectangle({0, 7500000, 13750000, 8500000}), 0, "wall_b_left"});
    board.fixed.push_back({ItemKind::keepout, no_net, bot_layer, bot_layer, rectangle({14250000, 7500000, board_w, 8500000}), 0, "wall_b_right"});
    board.validate();

    World world(board);
    RunSetup setup;
    setup.search.pitch = search_pitch;
    const RunReport run = route_all(world, setup);
    require(run.complete(), "failed-pair fallback must route completely single-ended: " + run.summary(board));
    require(run.coupled_pairs == 0, "narrow single-track slot must force coupled pair fallback: " + run.summary(board));
    const std::vector<Item> routed = world.routed();
    const CheckReport check = verify(board, routed);
    require(check.ok(), "failed-pair fallback must pass verify with zero dangling copper: " + fault_summary(check));

    for (const int net : {dp, dn}) {
        std::map<std::tuple<std::size_t, Nm, Nm>, std::size_t> deg;
        for (const Item& it : routed) {
            if (it.net != net || it.kind != ItemKind::track || it.shape.count < 2) continue;
            ++deg[{it.first, it.shape.core[0].x, it.shape.core[0].y}];
            ++deg[{it.first, it.shape.core[1].x, it.shape.core[1].y}];
        }
        for (const auto& [key, cnt] : deg) {
            if (cnt != 1) continue;
            const std::size_t layer = std::get<0>(key);
            const Point pt{std::get<1>(key), std::get<2>(key)};
            const bool anchored = std::any_of(board.fixed.begin(), board.fixed.end(), [&](const Item& f) {
                return f.net == net && f.kind == ItemKind::pad && f.first <= layer && layer <= f.last && touching(disc(pt, 0), f.shape);
            }) || std::any_of(routed.begin(), routed.end(), [&](const Item& r) {
                return r.net == net && r.kind == ItemKind::via && r.first <= layer && layer <= r.last && pt == r.shape.core[0];
            });
            require(anchored, "failed-pair fallback must leave zero unanchored degree-1 dead-end stubs");
        }
    }
}

void fallback_high_speed_return_via_stitching() {
    using namespace fixture;
    const int gnd = 0, pwr = 1, dp = 2, dn = 3;
    Board board = make_six_layer_board(gnd, pwr);
    board.rules.layers[0].below = 99400;
    board.rules.layers[1].below = 550000;
    board.rules.layers[2].below = 108800;
    board.rules.layers[3].below = 550000;
    board.rules.layers[4].below = 99400;
    board.nets = {{"GND", 1}, {"PWR", 1}, {"HS_DP", 2}, {"HS_DN", 2}};
    board.pairs.insert({dp, dn});
    board.pair_skew["HS_DP"] = pair_skew;
    board.pair_skew["HS_DN"] = pair_skew;
    board.fixed.push_back(rect_pad(gnd, {2 * unit, 2 * unit}, pad_half, pad_half, "J0.1", 0));
    board.fixed.push_back(rect_pad(pwr, {2 * unit, 14 * unit}, pad_half, pad_half, "J0.2", 0));
    const Point dp_f{7 * unit, 7 * unit};
    const Point dp_b{13 * unit, 7 * unit};
    const Point dn_f{7 * unit, 12 * unit};
    const Point dn_b{13 * unit, 12 * unit};
    const Point dp_v{10 * unit, 7 * unit};
    const Point dn_v{10 * unit, 12 * unit};
    board.fixed.push_back(rect_pad(dp, dp_f, pad_half, pad_half, "U1.1", 0));
    board.fixed.push_back(rect_pad(dp, dp_b, pad_half, pad_half, "U2.1", bot_layer));
    board.fixed.push_back(rect_pad(dn, dn_f, pad_half, pad_half, "U1.2", 0));
    board.fixed.push_back(rect_pad(dn, dn_b, pad_half, pad_half, "U2.2", bot_layer));
    const Nm fine_x = dp_v.x + 750000;
    const Nm fine_dp_y = dp_v.y - 750000;
    const Nm fine_dn_y = dn_v.y - 750000;
    const Nm via_win = via_pad / 2 + 10000;
    const Nm x_lo = 4400000, x_hi = 15600000;
    board.fixed.push_back({ItemKind::keepout, no_net, 0, 0, rectangle({11200000, 0, board_w, board_h}), 0, "force_f_via"});
    board.fixed.push_back({ItemKind::keepout, no_net, bot_layer, bot_layer, rectangle({x_lo, 0, 9500000, board_h}), 0, "force_b_via"});
    board.fixed.push_back({ItemKind::keepout, no_net, 2, 2, rectangle({x_lo, 0, dp_v.x - via_win, board_h}), 0, "mask_w"});
    board.fixed.push_back({ItemKind::keepout, no_net, 2, 2, rectangle({dp_v.x + via_win, 0, fine_x - via_win, board_h}), 0, "mask_mid_x"});
    board.fixed.push_back({ItemKind::keepout, no_net, 2, 2, rectangle({fine_x + via_win, 0, x_hi, board_h}), 0, "mask_e"});
    board.fixed.push_back({ItemKind::keepout, no_net, 2, 2, rectangle({dp_v.x - via_win, 0, dp_v.x + via_win, dp_v.y - via_win}), 0, "mask_v_s"});
    board.fixed.push_back({ItemKind::keepout, no_net, 2, 2, rectangle({dp_v.x - via_win, dp_v.y + via_win, dp_v.x + via_win, dn_v.y - via_win}), 0, "mask_v_m"});
    board.fixed.push_back({ItemKind::keepout, no_net, 2, 2, rectangle({dp_v.x - via_win, dn_v.y + via_win, dp_v.x + via_win, board_h}), 0, "mask_v_n"});
    board.fixed.push_back({ItemKind::keepout, no_net, 2, 2, rectangle({fine_x - via_win, 0, fine_x + via_win, fine_dp_y - via_win}), 0, "mask_f_s"});
    board.fixed.push_back({ItemKind::keepout, no_net, 2, 2, rectangle({fine_x - via_win, fine_dp_y + via_win, fine_x + via_win, fine_dn_y - via_win}), 0, "mask_f_m"});
    board.fixed.push_back({ItemKind::keepout, no_net, 2, 2, rectangle({fine_x - via_win, fine_dn_y + via_win, fine_x + via_win, board_h}), 0, "mask_f_n"});
    board.validate();

    World world(board);
    RunSetup setup;
    setup.search.pitch = search_pitch;
    const RunReport run = route_all(world, setup);
    require(run.complete(), "fallback high-speed return-via board must complete cleanly: " + run.summary(board));
    require(run.coupled_pairs == 0, "narrow single-via In2.Cu window must force single-ended diff-pair fallback: " + run.summary(board));
    require(run.signal_returns >= 1, "stitch_signal_returns must stitch high-speed fallback vias when coarse bound return grid misses: " + run.summary(board));
    const std::vector<Item> routed = world.routed();
    const CheckReport check = verify(board, routed);
    require(check.ok(), "fallback high-speed return-via board must pass verify: " + fault_summary(check));
    std::vector<Point> dp_vias, gnd_vias;
    for (const Item& it : routed) {
        if (it.kind != ItemKind::via) continue;
        if (it.net == dp) dp_vias.push_back(it.shape.core[0]);
        else if (it.net == gnd) gnd_vias.push_back(it.shape.core[0]);
    }
    require(!dp_vias.empty(), "fallback single-ended DP net must place a transition via");
    for (const Point& dv : dp_vias) {
        bool dp_has_ret = false;
        for (const Point& gv : gnd_vias)
            if (length_of(gv, dv) <= constants::signal_return_reach.value + 1.0) dp_has_ret = true;
        require(dp_has_ret, "fallback high-speed transition via must receive a GND return via within signal_return_reach");
    }
}

void post_snap_acute_bend_healing() {
    using namespace fixture;
    const int gnd = 0, pwr = 1, sig = 2;
    Board board = make_six_layer_board(gnd, pwr);
    board.nets = {{"GND", 1}, {"PWR", 1}, {"SIG_FOLD", 0}};
    const Point p_left{6000000, 8000000};
    const Point tip_a{8000000, 8000000};
    const Point tip_b{8000200, 8000000};
    const Point bend{7000000, 9000000};
    const Point corner{10000000, 9000000};
    const Point p_right{10000000, 8000000};
    board.fixed.push_back(rect_pad(sig, p_left, pad_half, pad_half, "U1.1", 0));
    board.fixed.push_back(rect_pad(sig, p_right, pad_half, pad_half, "U2.1", 0));
    board.fixed.push_back(rect_pad(gnd, {2 * unit, 2 * unit}, pad_half, pad_half, "J0.1", 0));
    board.fixed.push_back(rect_pad(pwr, {2 * unit, 14 * unit}, pad_half, pad_half, "J0.2", 0));
    board.validate();

    World world(board);
    const Nm sr = (track_width + 1) / 2;
    world.add({ItemKind::track, sig, 0, 0, capsule(p_left, tip_a, sr), 0, {}, 0});
    world.add({ItemKind::track, sig, 0, 0, capsule(tip_b, bend, sr), 0, {}, 0});
    world.add({ItemKind::track, sig, 0, 0, capsule(bend, corner, sr), 0, {}, 0});
    world.add({ItemKind::track, sig, 0, 0, capsule(corner, p_right, sr), 0, {}, 0});

    RunSetup setup;
    setup.resume = true;
    setup.tidy = false;
    setup.search.pitch = search_pitch;
    const RunReport run = route_all(world, setup);
    require(run.complete(), "post-snap 0.2um split 45-degree foldback board must remain connected: " + run.summary(board));
    const std::vector<Item> routed = world.routed();
    const CheckReport check = verify(board, routed);
    require(check.ok(), "post-snap 0.2um split 45-degree foldback board must pass verify: " + fault_summary(check));

    std::map<std::pair<Nm, Nm>, std::vector<Point>> adj;
    for (const Item& it : routed) {
        if (it.kind != ItemKind::track || it.net != sig || it.first != 0 || it.shape.count < 2) continue;
        const Point a = it.shape.core[0], b = it.shape.core[1];
        if (a == b) continue;
        adj[{a.x, a.y}].push_back(b);
        adj[{b.x, b.y}].push_back(a);
    }
    for (const auto& [vk, nbrs] : adj) {
        const Point v{vk.first, vk.second};
        if (nbrs.size() == 1)
            require(v == p_left || v == p_right, "post-snap healing must leave zero dangling degree-1 track endpoints");
        for (std::size_t i = 0; i < nbrs.size(); ++i)
            for (std::size_t j = i + 1; j < nbrs.size(); ++j) {
                const __int128 dot = static_cast<__int128>(nbrs[i].x - v.x) * static_cast<__int128>(nbrs[j].x - v.x) +
                                     static_cast<__int128>(nbrs[i].y - v.y) * static_cast<__int128>(nbrs[j].y - v.y);
                require(dot <= 0, "post-snap healing must eliminate the merged 45-degree acute foldback");
            }
    }
}

void senses_alone_retry_and_guard_lanes() {
    using namespace fixture;
    const int gnd = 0, pwr = 1, sense_a = 2, sense_b = 3, sig0 = 4, sig1 = 5;
    Board board = make_six_layer_board(gnd, pwr);
    board.nets = {{"GND", 1}, {"PWR", 1}, {"SENSE_A", 0}, {"SENSE_B", 0}, {"SIG0", 0}, {"SIG1", 0}};
    const Nm pitch = 500000;
    const Nm pad_w = 240000;
    const Nm pad_h = 700000;
    const Nm base_x = 6 * unit;
    const Nm top_y = 9 * unit;
    const Nm bot_y = 12 * unit;
    for (std::size_t i = 0; i < 8; ++i) {
        const int top_net = i == 2 ? sense_a : (i == 3 ? sense_b : (i % 2 == 0 ? sig0 : sig1));
        board.fixed.push_back(rect_pad(top_net, {base_x + static_cast<Nm>(i) * pitch, top_y}, pad_w / 2, pad_h / 2, "U1." + std::to_string(i + 1), 0));
        board.fixed.push_back(rect_pad(i % 2 == 0 ? gnd : sig1, {base_x + static_cast<Nm>(i) * pitch, bot_y}, pad_w / 2, pad_h / 2, "U1." + std::to_string(i + 9), 0));
    }
    const Point r1_pos{8000000, 6200000};
    const Point r2_pos{8000000, 4200000};
    board.fixed.push_back(rect_pad(sense_a, r1_pos, sense_pad_half, sense_pad_half, "R1.1", 0));
    board.fixed.push_back(rect_pad(sense_b, r2_pos, sense_pad_half, sense_pad_half, "R2.1", 0));
    board.fixed.push_back(rect_pad(gnd, {2 * unit, 2 * unit}, pad_half, pad_half, "J0.1", 0));
    board.fixed.push_back(rect_pad(pwr, {2 * unit, 14 * unit}, pad_half, pad_half, "J0.2", 0));
    board.fixed.push_back(rect_pad(sig0, {18 * unit, 14 * unit}, pad_half, pad_half, "J0.3", 0));
    board.fixed.push_back(rect_pad(sig1, {20 * unit, 14 * unit}, pad_half, pad_half, "J0.4", 0));
    for (std::size_t layer = 1; layer < board.rules.layers.size(); ++layer) {
        if (board.rules.layers[layer].kind == LayerKind::signal)
            board.fixed.push_back(Item{ItemKind::keepout, no_net, layer, layer, rectangle({4500000, 3500000, 12000000, 10000000}), 0, {}, 0});
    }
    board.fixed.push_back(Item{ItemKind::keepout, no_net, 0, 0, rectangle({4500000, 7200000, 7200000, 7600000}), 0, {}, 0});
    board.fixed.push_back(Item{ItemKind::keepout, no_net, 0, 0, rectangle({7700000, 7200000, 12000000, 7600000}), 0, {}, 0});
    board.fixed.push_back(Item{ItemKind::keepout, no_net, 0, 0, rectangle({4500000, 4800000, 7700000, 5600000}), 0, {}, 0});
    board.taps = {{"U1.3", "R1.1"}, {"U1.4", "R2.1"}};
    board.validate();

    World world(board);
    RunSetup setup;
    setup.search.pitch = search_pitch;
    setup.senses_alone = true;
    setup.only = {"SENSE_A", "SENSE_B"};
    const RunReport run = route_all(world, setup);
    require(run.nets.size() == 2, "senses_alone with two sensing nets must report both nets");
    for (const NetOutcome& net_out : run.nets)
        require(net_out.failure.empty(), "senses_alone retry must route both sensing nets cleanly: " + net_out.failure);
    std::vector<Item> sense_items;
    for (const std::size_t id : run.sensed) sense_items.push_back(world.item(id));
    const CheckReport sense_chk = verify(board, sense_items);
    require(sense_chk.taps.empty(), "senses_alone must satisfy all Kelvin sense taps: " + sense_chk.summary());
    const Box sig2_guard{base_x + 4 * pitch - 100000, top_y - pad_h / 2 - 600000, base_x + 4 * pitch + 100000, top_y - pad_h / 2 - 150000};
    for (const Item& it : sense_items) {
        if (it.kind == ItemKind::track && it.first == 0)
            require(!touching(it.shape, rectangle(sig2_guard)), "senses_alone must preserve guard lanes for non-sensing crowded pins");
    }
}

void low_current_bulk_tap_neckdown() {
    using namespace fixture;
    const int gnd = 0, pwr = 1;
    Board board = make_six_layer_board(gnd, pwr);
    board.rules.layers[pwr_layer].kind = LayerKind::signal;
    board.rules.layers[pwr_layer].plane_net = no_net;
    board.nets = {{"GND", 1}, {"+5V", 1}};
    board.nets[static_cast<std::size_t>(pwr)].bulk = true;
    board.rules.classes[1].clearance = 90000;
    const Nm sot_pitch = 950000;
    const Nm sot_pad_w = 600000;
    const Nm sot_pad_h = 700000;
    const Nm sot_x = 11 * unit;
    const Nm sot_y = 8 * unit;
    for (int col = -1; col <= 1; ++col) {
        const std::size_t pin_top = static_cast<std::size_t>(5 - col);
        const std::size_t pin_bot = static_cast<std::size_t>(col + 2);
        const int top_net = col == 0 ? pwr : gnd;
        board.fixed.push_back(rect_pad(top_net, {sot_x + static_cast<Nm>(col) * sot_pitch, sot_y}, sot_pad_w / 2, sot_pad_h / 2, "D1." + std::to_string(pin_top), 0));
        board.fixed.push_back(rect_pad(gnd, {sot_x + static_cast<Nm>(col) * sot_pitch, sot_y + 2400000}, sot_pad_w / 2, sot_pad_h / 2, "D1." + std::to_string(pin_bot), 0));
    }
    board.fixed.push_back(Item{ItemKind::keepout, no_net, 0, 0, rectangle({sot_x - 1600000, sot_y - 1200000, sot_x + 1600000, sot_y - 450000}), 0, {}, 0});
    board.fixed.push_back(rect_pad(gnd, {sot_x - 425000, sot_y + 1100000}, 250000, 350000, "G1.1", 0));
    board.fixed.push_back(rect_pad(gnd, {sot_x + 425000, sot_y + 1100000}, 250000, 350000, "G1.2", 0));
    board.fixed.push_back(Item{ItemKind::keepout, no_net, 1, board.rules.layers.size() - 1, rectangle({sot_x - 1600000, sot_y - 1200000, sot_x + 1600000, sot_y + 1600000}), 0, {}, 0});
    board.fixed.push_back(rect_pad(pwr, {4 * unit, 14 * unit}, heavy_pad_half / 2, heavy_pad_half / 2, "U1.1", 0));
    board.fixed.push_back(rect_pad(pwr, {18 * unit, 14 * unit}, heavy_pad_half / 2, heavy_pad_half / 2, "U2.1", 0));
    board.fixed.push_back(rect_pad(gnd, {2 * unit, 2 * unit}, pad_half, pad_half, "J0.1", 0));
    board.pin_current = {{"U1.1", 2.0}, {"U2.1", -1.9911}, {"D1.5", -0.0089}};
    board.validate();

    World world(board);
    RunSetup setup;
    setup.search.pitch = 50000;
    const RunReport run = route_all(world, setup);
    require(run.complete(), "low-current <50mA bulk-rail single-pin SOT-23 tap must complete: " + run.summary(board));
    const std::vector<Item> routed = world.routed();
    const CheckReport check = verify(board, routed);
    require(check.ok(), "low-current <50mA bulk-rail tap board must pass verify: " + fault_summary(check));
    bool saw_necked_tap = false;
    const Box sot_zone{sot_x - 450000, sot_y - 450000, sot_x + 450000, sot_y + 1600000};
    for (const Item& it : routed) {
        if (it.kind == ItemKind::track && it.net == pwr && touching(it.shape, rectangle(sot_zone)) && 2 * it.shape.radius < power_width)
            saw_necked_tap = true;
    }
    require(saw_necked_tap, "low-current <50mA single-pin bulk-rail tap must neck down below POWER width through 0.35mm pad gap");
}

void three_adjacent_same_net_ic_pins_bridge_all_gaps() {
    using namespace fixture;
    const int gnd = 0, pwr = 1, vin_pd = 2, aux = 3;
    Board board = make_six_layer_board(gnd, pwr);
    board.nets = {{"GND", 1}, {"PWR", 1}, {"+VIN_PD", 0}, {"AUX", 0}};
    const Nm min_sw = 250000;
    board.nets[static_cast<std::size_t>(vin_pd)].min_track = min_sw;
    const Nm pitch = 500000;
    const Nm pad_w = 240000;
    const Nm pad_h1 = 700000;
    const Nm pad_h2 = 660000;
    const Nm base_x = 6 * unit;
    const Nm top_y = 6520000;
    const Nm bot_y = 10520000;
    for (std::size_t i = 0; i < 6; ++i) {
        const int n = (i >= 2 && i <= 4) ? vin_pd : (i % 2 == 0 ? gnd : aux);
        const Nm ph = i == 3 ? pad_h2 : pad_h1;
        board.fixed.push_back(rect_pad(n, {base_x + static_cast<Nm>(i) * pitch, top_y}, pad_w / 2, ph / 2, "U1." + std::to_string(i + 1), 0));
        board.fixed.push_back(rect_pad(i % 2 == 0 ? gnd : aux, {base_x + static_cast<Nm>(i) * pitch, bot_y}, pad_w / 2, pad_h1 / 2, "U1." + std::to_string(i + 7), 0));
    }
    board.fixed.push_back(rect_pad(vin_pd, {15 * unit, 4 * unit}, pad_half, pad_half, "C1.1", 0));
    board.fixed.push_back(rect_pad(pwr, {2 * unit, 14 * unit}, pad_half, pad_half, "J0.1", 0));
    board.validate();

    World world(board);
    RunSetup setup;
    setup.search.pitch = search_pitch;
    const RunReport run = route_all(world, setup);
    require(run.complete(), "3-pin adjacent same-net IC run board must complete: " + run.summary(board));
    const std::vector<Item> routed = world.routed();
    const CheckReport check = verify(board, routed);
    require(check.ok(), "3-pin adjacent same-net IC run board must pass verify: " + fault_summary(check));
    std::map<std::pair<Nm, Nm>, std::vector<Point>> adj;
    for (const Item& it : routed) {
        if (it.kind != ItemKind::track || it.net != vin_pd || it.shape.count < 2) continue;
        require(2 * it.shape.radius >= min_sw, "all +VIN_PD tracks and bridges must satisfy net.min_track");
        const Point a = it.shape.core[0], b = it.shape.core[1];
        if (a == b) continue;
        adj[{a.x, a.y}].push_back(b);
        adj[{b.x, b.y}].push_back(a);
    }
    for (const auto& [vk, nbrs] : adj) {
        const Point v{vk.first, vk.second};
        for (std::size_t i = 0; i < nbrs.size(); ++i)
            for (std::size_t j = i + 1; j < nbrs.size(); ++j) {
                const __int128 dot = static_cast<__int128>(nbrs[i].x - v.x) * static_cast<__int128>(nbrs[j].x - v.x) +
                                     static_cast<__int128>(nbrs[i].y - v.y) * static_cast<__int128>(nbrs[j].y - v.y);
                require(dot <= 0, "3-pin adjacent same-net IC run must bridge orthogonally with zero acute bends");
            }
    }
    const Point pin2{base_x + 2 * pitch, top_y};
    const Point pin3{base_x + 3 * pitch, top_y};
    const Point pin4{base_x + 4 * pitch, top_y};
    const auto stub_tip_of = [&](Point pin) -> std::optional<Point> {
        Point cur = pin;
        Point prev = pin;
        bool started = false;
        for (const Item& it : routed) {
            if (it.kind != ItemKind::track || it.net != vin_pd || it.first != 0 || it.shape.count < 2) continue;
            const Point a = it.shape.core[0], b = it.shape.core[1];
            if (a.x != pin.x || b.x != pin.x || a.y == b.y) continue;
            const Point lo = a.y > b.y ? a : b;
            const Point hi = a.y > b.y ? b : a;
            if (lo.y <= pin.y && lo.y >= pin.y - pad_h1 / 2 && hi.y < pin.y - pad_h1 / 2) {
                prev = lo;
                cur = hi;
                started = true;
                break;
            }
        }
        if (!started) return std::nullopt;
        for (std::size_t hops = 0; hops < 4; ++hops) {
            std::optional<Point> next_pt;
            for (const Item& it : routed) {
                if (it.kind != ItemKind::track || it.net != vin_pd || it.first != 0 || it.shape.count < 2) continue;
                const Point a = it.shape.core[0], b = it.shape.core[1];
                if (a != cur && b != cur) continue;
                const Point other = a == cur ? b : a;
                if (other == prev || other.x != pin.x || other.y >= cur.y) continue;
                next_pt = other;
                break;
            }
            if (!next_pt) break;
            prev = cur;
            cur = *next_pt;
        }
        return cur == pin ? std::nullopt : std::optional<Point>{cur};
    };
    const std::optional<Point> tip2 = stub_tip_of(pin2);
    const std::optional<Point> tip3 = stub_tip_of(pin3);
    const std::optional<Point> tip4 = stub_tip_of(pin4);
    require(tip2 && tip3 && tip4 && tip2->y == tip3->y && tip3->y == tip4->y, "all 3 adjacent same-net IC pins must share an aligned exit tip line");
    const auto bridged_between = [&](Point a, Point b) {
        const Point mid{(a.x + b.x) / 2, (a.y + b.y) / 2};
        for (const Item& it : routed) {
            if (it.kind == ItemKind::track && it.net == vin_pd && it.first == 0 && it.shape.count >= 2 &&
                it.shape.core[0].y == a.y && it.shape.core[1].y == a.y &&
                touching(disc(mid, 0), capsule(it.shape.core[0], it.shape.core[1], 0)))
                return true;
        }
        return false;
    };
    require(bridged_between(*tip2, *tip3) && bridged_between(*tip3, *tip4), "3 consecutive adjacent same-net IC pins must bridge both gaps");
}

void micro_weld_and_pad_graze_cleanup() {
    using namespace fixture;
    const int gnd = 0, pwr = 1, sig = 2;
    {
        Board board = make_six_layer_board(gnd, pwr);
        board.nets = {{"GND", 1}, {"PWR", 1}, {"SIG_WELD", 0}};
        const Point p_left{5000000, 8000000};
        const Point deg2_v{8000000, 8000000};
        const Point p_right{11000000, 8000000};
        const Point p_branch{8000000, 11000000};
        const Point near_deg2{8000000, 8020000};
        board.fixed.push_back(rect_pad(sig, p_left, pad_half, pad_half, "U1.1", 0));
        board.fixed.push_back(rect_pad(sig, p_right, pad_half, pad_half, "U2.1", 0));
        board.fixed.push_back(rect_pad(sig, p_branch, pad_half, pad_half, "U3.1", 0));
        board.fixed.push_back(rect_pad(gnd, {2 * unit, 2 * unit}, pad_half, pad_half, "J0.1", 0));
        board.fixed.push_back(rect_pad(pwr, {2 * unit, 14 * unit}, pad_half, pad_half, "J0.2", 0));
        board.validate();

        World world(board);
        const Nm sr = (track_width + 1) / 2;
        world.add({ItemKind::track, sig, 0, 0, capsule(p_left, deg2_v, sr), 0, {}, 0});
        world.add({ItemKind::track, sig, 0, 0, capsule(deg2_v, p_right, sr), 0, {}, 0});
        world.add({ItemKind::track, sig, 0, 0, capsule(p_branch, near_deg2, sr), 0, {}, 0});

        RunSetup setup;
        setup.resume = true;
        setup.tidy = false;
        setup.search.pitch = search_pitch;
        const RunReport run = route_all(world, setup);
        require(run.complete(), "20um degree-1-to-degree-2 weld board must complete: " + run.summary(board));
        const std::vector<Item> routed = world.routed();
        const CheckReport check = verify(board, routed);
        require(check.ok(), "20um degree-1-to-degree-2 weld board must pass verify: " + fault_summary(check));
        std::map<std::pair<Nm, Nm>, std::vector<Point>> adj;
        for (const Item& it : routed) {
            if (it.kind != ItemKind::track || it.net != sig || it.first != 0 || it.shape.count < 2) continue;
            const Point a = it.shape.core[0], b = it.shape.core[1];
            if (a == b) continue;
            adj[{a.x, a.y}].push_back(b);
            adj[{b.x, b.y}].push_back(a);
        }
        for (const auto& [vk, nbrs] : adj) {
            const Point v{vk.first, vk.second};
            if (nbrs.size() == 1)
                require(v == p_left || v == p_right || v == p_branch, "20um vertex weld must leave zero dangling degree-1 track endpoints");
        }
    }
    {
        Board board = make_six_layer_board(gnd, pwr);
        board.nets = {{"GND", 1}, {"PWR", 1}, {"SIG_GRAZE", 0}};
        const Point p_left{5000000, 8000000};
        const Point pad_c{10000000, 8000000};
        const Item u2_pad = rect_pad(sig, pad_c, 250000, 300000, "U2.1", 0);
        const Point graze_end{9685000, 8000000};
        board.fixed.push_back(rect_pad(sig, p_left, pad_half, pad_half, "U1.1", 0));
        board.fixed.push_back(u2_pad);
        board.fixed.push_back(rect_pad(gnd, {2 * unit, 2 * unit}, pad_half, pad_half, "J0.1", 0));
        board.fixed.push_back(rect_pad(pwr, {2 * unit, 14 * unit}, pad_half, pad_half, "J0.2", 0));
        board.validate();

        World world(board);
        world.add({ItemKind::track, sig, 0, 0, capsule(p_left, graze_end, 100000), 0, {}, 0});

        RunSetup setup;
        setup.resume = true;
        setup.tidy = false;
        setup.search.pitch = search_pitch;
        const RunReport run = route_all(world, setup);
        require(run.complete(), "65um pad-graze snap board must complete: " + run.summary(board));
        const std::vector<Item> routed = world.routed();
        const CheckReport check = verify(board, routed);
        require(check.ok(), "65um pad-graze snap board must pass verify: " + fault_summary(check));
        bool anchored_inside = false;
        for (const Item& it : routed) {
            if (it.kind != ItemKind::track || it.net != sig || it.first != 0 || it.shape.count < 2) continue;
            for (const Point ep : {it.shape.core[0], it.shape.core[1]}) {
                if (touching(disc(ep, 0), u2_pad.shape)) anchored_inside = true;
                if (ep != p_left) require(touching(disc(ep, 0), u2_pad.shape), "pad-graze endpoint must snap inside pad interior");
            }
        }
        require(anchored_inside, "65um pad-graze termination must anchor cleanly inside pad interior");
    }
}

void multispan_pair_preserves_middle_stubs_and_verifies_connectivity() {
    using namespace fixture;
    const int gnd = 0, dp = 1, dn = 2, aux = 3;
    const std::size_t rear = four_layers - 1;
    {
        Board board;
        board.outline = {0, 0, wide_board_w, board_h};
        board.rules.layers = {
            {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, core_gap},
            {"In1.Cu", LayerKind::plane, gnd, {{gnd, {{0, 0}, {wide_board_w, 0}, {wide_board_w, board_h}, {0, board_h}}, 0, clearance, track_width, 0}}, {}, inner_copper, core_gap},
            {"In2.Cu", LayerKind::plane, gnd, {{gnd, {{0, 0}, {wide_board_w, 0}, {wide_board_w, board_h}, {0, board_h}}, 0, clearance, track_width, 0}}, {}, inner_copper, core_gap},
            {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, 0},
        };
        board.rules.classes = {
            {"Default", track_width, clearance, 0},
            {"POWER", power_width, power_clear, 0},
            {"DIFF", pair_width, clearance, 0, pair_width, pair_gap},
        };
        board.rules.vias = {{"through", via_pad, via_drill, 0, rear}};
        board.rules.edge_clearance = edge_clear;
        board.rules.hole_clearance = hole_clear;
        board.rules.hole_spacing = hole_space;
        board.rules.least_track = least_track;
        board.rules.pad_vias = true;
        board.references = {gnd};
        board.nets = {{"GND", 1}, {"HDMI_P", 2}, {"HDMI_N", 2}, {"AUX", 0}};
        board.pairs.insert({dp, dn});
        board.fixed.push_back(rect_pad(dp, {pair_x0, ic_row_y + 2 * unit}, pad_half, pad_half, "J1.1", 0));
        board.fixed.push_back(rect_pad(dn, {pair_x0 + ic_pitch, ic_row_y + 2 * unit}, pad_half, pad_half, "J1.2", 0));
        for (std::size_t p = 0; p < df40_pins; ++p) {
            const Nm px = skew_mid_x - 2 * ic_pitch + static_cast<Nm>(p) * ic_pitch;
            const int pnet = p == 2 ? dp : (p == 3 ? dn : gnd);
            board.fixed.push_back(rect_pad(pnet, {px, ic_row_y}, ic_pad_w / 2, ic_pad_h / 2, "U1." + std::to_string(p + 1), 0));
            board.fixed.push_back(rect_pad(gnd, {px, ic_row_y - 2 * unit}, ic_pad_w / 2, ic_pad_h / 2, "U1." + std::to_string(df40_pins + p + 1), 0));
        }
        board.fixed.push_back(rect_pad(dp, {skew_far_x, ic_row_y + 2 * unit}, pad_half, pad_half, "J2.1", 0));
        board.fixed.push_back(rect_pad(dn, {skew_far_x + ic_pitch, ic_row_y + 2 * unit}, pad_half, pad_half, "J2.2", 0));
        board.fixed.push_back(rect_pad(aux, {skew_mid_x + 4 * unit, ic_row_y + 5 * unit}, pad_half, pad_half, "U2.1", 0));
        board.fixed.push_back(rect_pad(aux, {skew_mid_x + 6 * unit, ic_row_y + 5 * unit}, pad_half, pad_half, "U2.2", 0));
        board.fixed.push_back({ItemKind::keepout, no_net, 0, 0,
                               rectangle({skew_mid_x + 2 * unit, ic_row_y + unit, skew_mid_x + 4 * unit, ic_row_y + 4 * unit}), 0, "f_block"});
        board.validate();
        World world(board);
        RunSetup setup;
        setup.search.pitch = search_pitch;
        const RunReport run = route_all(world, setup);
        require(run.complete() && run.coupled_pairs == 1,
                "2-span pair across dense middle IC must preserve middle stubs and complete: " + run.summary(board));
        const CheckReport check = verify(board, world.routed());
        require(check.ok(), "2-span pair across dense middle IC must pass verify cleanly: " + fault_summary(check));
    }
    {
        Board board;
        board.outline = {0, 0, wide_board_w, board_h};
        board.rules.layers = {
            {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, core_gap},
            {"In1.Cu", LayerKind::plane, gnd, {{gnd, {{0, 0}, {wide_board_w, 0}, {wide_board_w, board_h}, {0, board_h}}, 0, clearance, track_width, 0}}, {}, inner_copper, core_gap},
            {"In2.Cu", LayerKind::plane, gnd, {{gnd, {{0, 0}, {wide_board_w, 0}, {wide_board_w, board_h}, {0, board_h}}, 0, clearance, track_width, 0}}, {}, inner_copper, core_gap},
            {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, 0},
        };
        board.rules.classes = {
            {"Default", track_width, clearance, 0},
            {"POWER", power_width, power_clear, 0},
            {"DIFF", pair_width, clearance, 0, pair_width, pair_gap},
        };
        board.rules.vias = {{"through", via_pad, via_drill, 0, rear}};
        board.rules.edge_clearance = edge_clear;
        board.rules.hole_clearance = hole_clear;
        board.rules.hole_spacing = hole_space;
        board.rules.least_track = least_track;
        board.rules.pad_vias = true;
        board.references = {gnd};
        board.nets = {{"GND", 1}, {"HDMI_P", 2}, {"HDMI_N", 2}};
        board.pairs.insert({dp, dn});
        board.fixed.push_back(rect_pad(gnd, {2 * unit, 2 * unit}, pad_half, pad_half, "J0.1", 0));
        board.fixed.push_back(rect_pad(dp, {pair_x0, bridge_y1}, pad_half, pad_half, "J1.1", 0));
        board.fixed.push_back(rect_pad(dn, {pair_x0, bridge_y2}, pad_half, pad_half, "J1.2", 0));
        board.fixed.push_back(rect_pad(dp, {skew_mid_x, bridge_y1}, pad_half, pad_half, "U1.1", 0));
        board.fixed.push_back(rect_pad(dn, {skew_mid_x, bridge_y2}, pad_half, pad_half, "U1.2", 0));
        board.fixed.push_back(rect_pad(dp, {skew_far_x, bridge_y1}, pad_half, pad_half, "J2.1", 0));
        board.fixed.push_back(rect_pad(dn, {skew_far_x, bridge_y2}, pad_half, pad_half, "J2.2", 0));
        const Nm ring_in = pad_half + clearance + least_track;
        const Nm ring_out = ring_in + unit;
        board.fixed.push_back({ItemKind::keepout, no_net, 0, rear,
                               rectangle({skew_far_x - ring_out, bridge_y1 - ring_out, skew_far_x - ring_in, bridge_y2 + ring_out}), 0, "seal_l"});
        board.fixed.push_back({ItemKind::keepout, no_net, 0, rear,
                               rectangle({skew_far_x + ring_in, bridge_y1 - ring_out, skew_far_x + ring_out, bridge_y2 + ring_out}), 0, "seal_r"});
        board.fixed.push_back({ItemKind::keepout, no_net, 0, rear,
                               rectangle({skew_far_x - ring_out, bridge_y1 - ring_out, skew_far_x + ring_out, bridge_y1 - ring_in}), 0, "seal_t"});
        board.fixed.push_back({ItemKind::keepout, no_net, 0, rear,
                               rectangle({skew_far_x - ring_out, bridge_y2 + ring_in, skew_far_x + ring_out, bridge_y2 + ring_out}), 0, "seal_b"});
        board.validate();
        World world(board);
        RunSetup setup;
        setup.search.pitch = search_pitch;
        setup.passes = 0;
        const RunReport run = route_all(world, setup);
        require(run.coupled_pairs == 0 && !run.complete(),
                "incomplete 2-span pair with sealed far terminals must not be marked coupled or complete");
    }
}

void locked_switching_net_and_multivia_drop_priority() {
    using namespace fixture;
    const int gnd = 0, pwr = 1, sw = 2, sig = 3;
    const Nm sw_min = 25 * unit / 100;
    Board board = make_six_layer_board(gnd, pwr);
    board.nets = {
        {"GND", 1},
        {"VIN", 1},
        {"BUCK_SW", 0, false, {1, 0, 0, 0, 0, 0}, sw_min, false},
        {"LOCAL_SIG", 0},
    };
    board.fixed.push_back(rect_pad(sw, {4 * unit, 6 * unit}, 6 * unit / 10, 6 * unit / 10, "U1.1", 0));
    board.fixed.push_back(rect_pad(sw, {10 * unit, 6 * unit}, 6 * unit / 10, 6 * unit / 10, "L1.1", 0));
    board.fixed.push_back(rect_pad(gnd, {6 * unit, 6 * unit - unit}, pad_half, pad_half, "C1.1", 0));
    board.fixed.push_back(rect_pad(gnd, {6 * unit, 6 * unit + unit}, pad_half, pad_half, "C2.1", 0));
    board.fixed.push_back(rect_pad(gnd, {8 * unit, 6 * unit - unit}, pad_half, pad_half, "C3.1", 0));
    board.fixed.push_back(rect_pad(gnd, {8 * unit, 6 * unit + unit}, pad_half, pad_half, "C4.1", 0));
    const Point rs_c{16 * unit, 10 * unit};
    const Nm rs_half = 12 * unit / 10;
    board.fixed.push_back(rect_pad(pwr, rs_c, rs_half, rs_half, "RS1.2", 0));
    board.fixed.push_back(rect_pad(pwr, {21 * unit, 13 * unit}, rs_half, rs_half, "J2.1", 0));
    board.fixed.push_back(rect_pad(sig, {14 * unit, 8 * unit}, pad_half, pad_half, "U2.1", 0));
    board.fixed.push_back(rect_pad(sig, {18 * unit, 12 * unit}, pad_half, pad_half, "U3.1", 0));
    board.pin_current["U1.1"] = 1.5;
    board.pin_current["L1.1"] = -1.5;
    board.pin_current["RS1.2"] = 1.275;
    board.pin_current["J2.1"] = -1.275;
    board.validate();
    World world(board);
    RunSetup setup;
    setup.search.pitch = search_pitch;
    setup.passes = 0;
    const RunReport run = route_all(world, setup);
    require(run.complete(), "first pass must route switching net, multi-via plane drop, GND, and local signal: " + run.summary(board));
    const std::vector<Item> routed = world.routed();
    const CheckReport check = verify(board, routed);
    require(check.ok(), "priority-ordered board must pass verify cleanly: " + fault_summary(check));
    std::size_t sw_vias = 0, rs_vias = 0;
    const Item rs_pad = rect_pad(pwr, rs_c, rs_half, rs_half, "RS1.2", 0);
    for (const Item& it : routed) {
        if (it.net == sw && it.kind == ItemKind::via) ++sw_vias;
        if (it.net == pwr && it.kind == ItemKind::via && touching(disc(it.shape.core[0], 0), rs_pad.shape)) ++rs_vias;
    }
    require(sw_vias == 0, "F.Cu-locked switching net must claim its F.Cu corridor with 0 vias");
    require(rs_vias >= 2, "multi-via high-current plane pad must claim >= 2 VIP vias before local/general signals");
}

void coupled_pair_dead_tail_trimmed_and_vip_min_inset() {
    using namespace fixture;
    const int gnd = 0, dp = 1, dn = 2;
    const std::size_t rear = four_layers - 1;
    {
        Board board;
        board.outline = {0, 0, wide_board_w, board_h};
        board.rules.layers = {
            {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, core_gap},
            {"In1.Cu", LayerKind::plane, gnd, {{gnd, {{0, 0}, {wide_board_w, 0}, {wide_board_w, board_h}, {0, board_h}}, 0, clearance, track_width, 0}}, {}, inner_copper, core_gap},
            {"In2.Cu", LayerKind::plane, gnd, {{gnd, {{0, 0}, {wide_board_w, 0}, {wide_board_w, board_h}, {0, board_h}}, 0, clearance, track_width, 0}}, {}, inner_copper, core_gap},
            {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, 0},
        };
        board.rules.classes = {
            {"Default", track_width, clearance, 0},
            {"POWER", power_width, power_clear, 0},
            {"DIFF", pair_width, clearance, 0, pair_width, pair_gap},
        };
        board.rules.vias = {{"through", via_pad, via_drill, 0, rear}};
        board.rules.edge_clearance = edge_clear;
        board.rules.hole_clearance = hole_clear;
        board.rules.hole_spacing = hole_space;
        board.rules.least_track = least_track;
        board.rules.pad_vias = true;
        board.references = {gnd};
        board.nets = {{"GND", 1}, {"RX_P", 2}, {"RX_N", 2}};
        board.pairs.insert({dp, dn});
        const Point start_p{pair_x0, bridge_y1};
        const Point start_n{pair_x0, bridge_y2};
        const Point target_p{12 * unit, bridge_y1};
        const Point target_n{12 * unit, bridge_y2};
        const Point tail_p{15 * unit, bridge_y1};
        board.fixed.push_back(rect_pad(gnd, {2 * unit, 2 * unit}, pad_half, pad_half, "J0.1", 0));
        board.fixed.push_back(rect_pad(dp, start_p, pad_half, pad_half, "J1.1", 0));
        board.fixed.push_back(rect_pad(dn, start_n, pad_half, pad_half, "J1.2", 0));
        board.fixed.push_back(rect_pad(dp, target_p, pad_half, pad_half, "R1.1", 0));
        board.fixed.push_back(rect_pad(dn, target_n, pad_half, pad_half, "R1.2", 0));
        board.validate();
        World world(board);
        const Nm pr = (pair_width + 1) / 2;
        world.add({ItemKind::track, dp, 0, 0, capsule(start_p, tail_p, pr), 0, {}, 0});
        world.add({ItemKind::track, dn, 0, 0, capsule(start_n, target_n, pr), 0, {}, 0});
        RunSetup setup;
        setup.resume = true;
        setup.tidy = false;
        setup.search.pitch = search_pitch;
        const RunReport run = route_all(world, setup);
        require(run.complete(), "coupled-pair dead tail trim board must complete: " + run.summary(board));
        const std::vector<Item> routed = world.routed();
        const CheckReport check = verify(board, routed);
        require(check.ok(), "coupled-pair dead tail trim board must pass verify cleanly: " + fault_summary(check));
        for (const Item& it : routed) {
            if (it.net != dp || it.kind != ItemKind::track || it.shape.count < 2) continue;
            const Nm max_x = std::max(it.shape.core[0].x, it.shape.core[1].x);
            require(max_x <= target_p.x + pad_half,
                    "coupled-pair trunk dead tail past target pad must be trimmed by prune_dangling");
        }
    }
    {
        Board board;
        board.outline = {0, 0, board_w, board_h};
        board.rules.layers = {
            {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, core_gap},
            {"In1.Cu", LayerKind::plane, gnd, {{gnd, {{0, 0}, {board_w, 0}, {board_w, board_h}, {0, board_h}}, 0, clearance, track_width, 0}}, {}, inner_copper, core_gap},
            {"In2.Cu", LayerKind::plane, gnd, {{gnd, {{0, 0}, {board_w, 0}, {board_w, board_h}, {0, board_h}}, 0, clearance, track_width, 0}}, {}, inner_copper, core_gap},
            {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, 0},
        };
        board.rules.classes = {{"Default", track_width, clearance, 0}};
        board.rules.vias = {{"through", via_pad, via_drill, 0, rear}};
        board.rules.edge_clearance = edge_clear;
        board.rules.hole_clearance = hole_clear;
        board.rules.hole_spacing = hole_space;
        board.rules.least_track = least_track;
        board.rules.pad_vias = true;
        board.references = {gnd};
        board.nets = {{"GND", 0}};
        const Point off_grid_c{10 * unit + 35000, 8 * unit + 35000};
        const Nm half_pad = 3 * unit / 10;
        const Item c_pad = rect_pad(gnd, off_grid_c, half_pad, half_pad, "C1.2", 0);
        board.fixed.push_back(c_pad);
        board.validate();
        World world(board);
        RunSetup setup;
        setup.search.pitch = search_pitch;
        const RunReport run = route_all(world, setup);
        require(run.complete(), "off-grid 0.60 mm pad VIP board must complete: " + run.summary(board));
        const Nm vip_inset = static_cast<Nm>(constants::vip_edge_inset.value);
        bool saw_via = false;
        for (const Item& it : world.routed()) {
            if (it.kind != ItemKind::via || it.net != gnd) continue;
            saw_via = true;
            if (touching(disc(it.shape.core[0], 0), c_pad.shape))
                require(contains_disc(c_pad.shape, it.shape.core[0], it.shape.radius + vip_inset),
                        "VIP via inside same-net SMD pad must keep >= 0.050 mm edge inset");
        }
        require(saw_via, "off-grid pad must place a plane-drop via");
    }
}

void hot_loop_wide_inductor_pad_bridges_adjacent_shunt_cap() {
    using namespace fixture;
    const int gnd = 0, vout = 1, sw = 2;
    Board board = make_six_layer_board(gnd, vout);
    board.nets = {{"GND", 1}, {"+3V3", 1}, {"SW", 1}};
    board.rules.layers[pwr_layer].regions = {
        Region{vout, {{guard_inset, guard_inset}, {board_w - guard_inset, guard_inset}, {board_w - guard_inset, board_h - guard_inset}, {guard_inset, board_h - guard_inset}}, 1, power_clear, power_width}
    };
    const Nm ind_half_w = 38 * unit / 10;
    const Nm ind_half_h = 15 * unit / 10;
    const Nm ind_x = 8 * unit;
    const Nm cap_x = 13 * unit;
    board.fixed.push_back(rect_pad(sw, {2 * unit, power_y}, pad_half, ind_half_h, "L1.1", 0));
    board.fixed.push_back(rect_pad(vout, {ind_x, power_y}, ind_half_w, ind_half_h, "L1.2", 0));
    board.fixed.push_back(rect_pad(vout, {cap_x, power_y}, cap_pad_half, cap_pad_half, "C1.1", 0));
    board.fixed.push_back(rect_pad(gnd, {cap_x, power_y + 2 * unit}, cap_pad_half, cap_pad_half, "C1.2", 0));
    board.fixed.push_back(rect_pad(vout, {20 * unit, power_y}, pwr_pad_half, pwr_pad_half, "U2.1", 0));
    board.fixed.push_back(rect_pad(sw, {2 * unit, power_y + 3 * unit}, pad_half, pad_half, "U3.1", 0));
    board.pin_current["L1.2"] = kelvin_amps;
    board.pin_current["U2.1"] = -kelvin_amps;
    board.validate();
    World world(board);
    RunSetup setup;
    setup.search.pitch = search_pitch;
    const RunReport run = route_all(world, setup);
    require(run.complete(), "wide inductor hot-loop board must complete: " + run.summary(board));
    const std::vector<Item> routed = world.routed();
    const CheckReport check = verify(board, routed);
    require(check.ok(), "wide inductor hot-loop board must pass verify: " + fault_summary(check));
    std::vector<Item> surface{board.fixed[1], board.fixed[2]};
    bool cap_has_plane_via = false;
    for (const Item& it : routed) {
        if (it.net != vout) continue;
        if (it.kind == ItemKind::track && it.first == 0) surface.push_back(it);
        if (it.kind == ItemKind::via && touching(it.shape, board.fixed[2].shape)) cap_has_plane_via = true;
    }
    std::vector<char> vis(surface.size(), 0);
    std::vector<std::size_t> q{0};
    vis[0] = 1;
    for (std::size_t qi = 0; qi < q.size(); ++qi)
        for (std::size_t j = 0; j < surface.size(); ++j)
            if (!vis[j] && touching(surface[q[qi]].shape, surface[j].shape)) {
                vis[j] = 1;
                q.push_back(j);
            }
    require(vis[1] != 0, "wide 7.6 mm inductor pad L1.2 (center-to-center 5 mm > 4 mm, edge gap 0.9 mm < 4 mm) must bridge on F.Cu to shunt cap C1.1");
    require(cap_has_plane_via, "hot-loop bridge must preserve existing plane-drop via on shunt cap C1.1");
}

void bulk_rail_055a_preserves_multivia_on_narrowest_retry() {
    using namespace fixture;
    const int gnd = 0, v_bulk = 1;
    const std::size_t rear = four_layers - 1;
    Board board;
    board.outline = {0, 0, board_w, board_h};
    board.rules.layers = {
        {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, core_gap},
        {"In1.Cu", LayerKind::plane, gnd, {{gnd, {{0, 0}, {board_w, 0}, {board_w, board_h}, {0, board_h}}, 0, clearance, track_width, 0}}, {}, inner_copper, core_gap},
        {"In2.Cu", LayerKind::plane, gnd, {{gnd, {{0, 0}, {board_w, 0}, {board_w, board_h}, {0, board_h}}, 0, clearance, track_width, 0}}, {}, inner_copper, core_gap},
        {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, 0},
    };
    board.rules.classes = {
        {"Default", 2 * track_width, clearance, 0},
        {"POWER", power_width, power_clear, 0},
    };
    board.rules.vias = {{"through", via_pad, via_drill, 0, rear}};
    board.rules.edge_clearance = edge_clear;
    board.rules.hole_clearance = hole_clear;
    board.rules.hole_spacing = hole_space;
    board.rules.least_track = least_track;
    board.rules.pad_vias = true;
    board.references = {gnd};
    board.nets = {{"GND", 1}, {"+5V_BULK", 1}};
    board.nets[static_cast<std::size_t>(v_bulk)].bulk = true;
    const Nm small_half = 15 * unit / 100;
    const Nm slot_half = 24 * unit / 100;
    const Nm src_x = 4 * unit;
    board.fixed.push_back(rect_pad(gnd, {2 * unit, 2 * unit}, pad_half, pad_half, "J0.1", 0));
    board.fixed.push_back(rect_pad(v_bulk, {src_x, branch_mid_y}, small_half, small_half, "U1.1", 0));
    board.fixed.push_back(rect_pad(v_bulk, {18 * unit, branch_mid_y}, pwr_pad_half, pwr_pad_half, "U2.1", rear));
    board.fixed.push_back(Item{ItemKind::keepout, no_net, 0, 0, rectangle({src_x - unit, branch_mid_y - 2 * unit, src_x + 2 * unit, branch_mid_y - slot_half}), 0, {}, 0});
    board.fixed.push_back(Item{ItemKind::keepout, no_net, 0, 0, rectangle({src_x - unit, branch_mid_y + slot_half, src_x + 2 * unit, branch_mid_y + 2 * unit}), 0, {}, 0});
    board.fixed.push_back(Item{ItemKind::keepout, no_net, 0, 0, rectangle({src_x - unit, branch_mid_y - 2 * unit, src_x - small_half - power_clear, branch_mid_y + 2 * unit}), 0, {}, 0});
    board.fixed.push_back(Item{ItemKind::keepout, no_net, 1, rear, rectangle({src_x - unit, branch_mid_y - 2 * unit, src_x + 2 * unit, branch_mid_y + 2 * unit}), 0, {}, 0});
    const double bulk_055a = 0.55;
    board.pin_current = {{"U1.1", bulk_055a}, {"U2.1", -bulk_055a}};
    board.validate();
    World world(board);
    RunSetup setup;
    setup.search.pitch = 50000;
    const RunReport run = route_all(world, setup);
    require(run.complete(), "0.55 A bulk rail through narrowest exit channel must complete: " + run.summary(board));
    const std::vector<Item> routed = world.routed();
    const CheckReport check = verify(board, routed);
    require(check.ok(), "0.55 A bulk rail narrowest retry must pass verify cleanly: " + fault_summary(check));
    std::size_t via_count = 0;
    for (const Item& it : routed)
        if (it.net == v_bulk && it.kind == ItemKind::via) ++via_count;
    require(via_count >= static_cast<std::size_t>(constants::bulk_rail_min_vias.value),
            "0.55 A bulk rail must preserve >= bulk_rail_min_vias (2) transition vias during narrowest retry");
}

void non_bound_signal_soft_split_toll_and_fenced_crossing() {
    using namespace fixture;
    const int sig = 0, rail_a = 1, rail_b = 2, gnd = 3;
    const std::size_t rear = four_layers - 1;
    Board board;
    board.outline = {0, 0, board_w, board_h};
    board.rules.layers = {
        {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, core_gap},
        {"In1.Cu", LayerKind::plane, rail_a,
         {
             {rail_a, {{unit, unit}, {wall_x - unit, unit}, {wall_x - unit, board_h - unit}, {unit, board_h - unit}}, 0, clearance, track_width, 0},
             {rail_b, {{wall_x + unit, unit}, {board_w - unit, unit}, {board_w - unit, board_h - unit}, {wall_x + unit, board_h - unit}}, 0, clearance, track_width, 0},
         },
         {}, inner_copper, 5 * core_gap},
        {"In2.Cu", LayerKind::plane, gnd,
         {{gnd, {{0, 0}, {board_w, 0}, {board_w, board_h}, {0, board_h}}, 0, clearance, track_width, 0}},
         {}, inner_copper, core_gap},
        {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, 0},
    };
    board.rules.classes = {{"Default", track_width, clearance, 0}};
    board.rules.vias = {{"through", via_pad, via_drill, 0, rear}};
    board.rules.edge_clearance = edge_clear;
    board.rules.hole_clearance = hole_clear;
    board.rules.hole_spacing = hole_space;
    board.rules.least_track = least_track;
    board.rules.pad_vias = true;
    board.references = {gnd};
    board.nets = {{"SIG_FREE", 0, false}, {"RAIL_A", 0, false}, {"RAIL_B", 0, false}, {"GND", 0, false}};
    board.fixed.push_back(rect_pad(sig, {power_x0, branch_mid_y}, pad_half, pad_half, "U1.1", 0));
    board.fixed.push_back(rect_pad(sig, {power_x1, branch_mid_y}, pad_half, pad_half, "U2.1", 0));
    board.fixed.push_back(rect_pad(gnd, {2 * unit, 2 * unit}, pad_half, pad_half, "J0.1", 0));
    board.validate();
    require(board.reference_of(0) == std::optional<std::size_t>{1} && board.reference_of(rear) == std::optional<std::size_t>{2},
            "F.Cu must reference split In1.Cu and B.Cu must reference solid In2.Cu");
    {
        World world(board);
        SearchSetup ss;
        ss.pitch = search_pitch;
        const SearchResult res = find_path(world, ss, sig, {0}, {1});
        require(res.path.has_value(), "non-bound signal must find path over solid B.Cu");
        bool crossed_on_fcu = false;
        bool ran_on_bcu = false;
        for (const Item& it : res.path->items) {
            if (it.kind != ItemKind::track || it.shape.count < 2) continue;
            const Nm x0 = std::min(it.shape.core[0].x, it.shape.core[1].x);
            const Nm x1 = std::max(it.shape.core[0].x, it.shape.core[1].x);
            if (it.first == 0 && x0 <= wall_x && x1 >= wall_x) crossed_on_fcu = true;
            if (it.first == rear && x0 <= wall_x && x1 >= wall_x) ran_on_bcu = true;
        }
        require(!crossed_on_fcu && ran_on_bcu, "non-bound signal must prefer solid-reference B.Cu over crossing split on F.Cu");
    }
    {
        Board fenced = board;
        fenced.fixed.push_back(Item{ItemKind::keepout, no_net, rear, rear, rectangle({wall_x - unit, 0, wall_x + unit, board_h}), 0, {}, 0});
        fenced.validate();
        World world(fenced);
        SearchSetup ss;
        ss.pitch = search_pitch;
        const SearchResult res = find_path(world, ss, sig, {0}, {1});
        require(res.path.has_value(), "non-bound signal must still legally cross split on F.Cu when B.Cu is fenced off");
        const CheckReport check = verify(fenced, res.path->items);
        require(check.ok(), "fenced non-bound signal crossing split must pass verify cleanly: " + fault_summary(check));
    }
}

void girth_quantizes_to_current_cell_and_shy_triple_junction_relief() {
    using namespace fixture;
    const int gnd = 0, v_main = 1, v_top = 2, v_bot = 3;
    const std::size_t rear = four_layers - 1;
    const double main_amps = 2.054;
    const Nm main_need = width_for(main_amps, inner_copper, true);
    const Nm step_cell = static_cast<Nm>(constants::current_cell.value);
    require(main_need > 42 * step_cell && main_need < 43 * step_cell,
            "2.054 A on 0.5 oz inner copper must need between 4.2 mm and 4.3 mm (quantizes up to 4.3 mm)");

    Board board;
    board.outline = {0, 0, board_w, board_h};
    board.rules.layers = {
        {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, core_gap},
        {"In1.Cu", LayerKind::plane, gnd, {{gnd, {{0, 0}, {board_w, 0}, {board_w, board_h}, {0, board_h}}, 0, clearance, track_width, 0}}, {}, inner_copper, core_gap},
        {"In2.Cu", LayerKind::signal, no_net, {}, {}, inner_copper, core_gap},
        {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, 0},
    };
    board.rules.classes = {
        {"Default", track_width, clearance, 0},
        {"POWER", power_width, power_clear, 0},
    };
    board.rules.vias = {{"through", via_pad, via_drill, 0, rear}};
    board.rules.edge_clearance = edge_clear;
    board.rules.hole_clearance = hole_clear;
    board.rules.hole_spacing = hole_space;
    board.rules.least_track = least_track;
    board.rules.pad_vias = true;
    board.references = {gnd};
    board.nets = {{"GND", 1}, {"VMAIN", 1}, {"VTOP", 1}, {"VBOT", 1}};

    board.fixed.push_back(rect_pad(v_main, {4 * unit, 8 * unit}, heavy_pad_half, heavy_pad_half, "U1.1", 0));
    board.fixed.push_back(rect_pad(v_main, {20 * unit, 8 * unit}, heavy_pad_half, heavy_pad_half, "U2.1", 0));
    board.fixed.push_back(rect_pad(v_top, {9 * unit, 3 * unit}, pad_half, pad_half, "U3.1", 0));
    board.fixed.push_back(rect_pad(v_top, {15 * unit, 3 * unit}, pad_half, pad_half, "U3.2", 0));
    board.fixed.push_back(rect_pad(v_top, {12 * unit, 52 * unit / 10}, pad_half, pad_half, "U3.3", 0));
    board.fixed.push_back(rect_pad(v_bot, {9 * unit, 13 * unit}, pad_half, pad_half, "U4.1", 0));
    board.fixed.push_back(rect_pad(v_bot, {15 * unit, 13 * unit}, pad_half, pad_half, "U4.2", 0));
    board.fixed.push_back(rect_pad(v_bot, {12 * unit, 108 * unit / 10}, pad_half, pad_half, "U4.3", 0));
    board.pin_current["U1.1"] = main_amps;
    board.pin_current["U2.1"] = -main_amps;
    board.pin_current["U3.1"] = small_amps;
    board.pin_current["U3.2"] = -small_amps;
    board.pin_current["U4.1"] = small_amps;
    board.pin_current["U4.2"] = -small_amps;
    board.validate();

    const Nm cell = static_cast<Nm>(constants::power_cell.value);
    const Nm least_pour = 300000;
    const World world(board);
    const PowerPlan plan = plan_power(world, 2, {v_main, v_top, v_bot}, cell, power_variant(0), PlanRules{power_clear, least_pour, true});
    require(plan.ample(), "pinched rail at triple junction must reach ample() == true: " + plan.summary(board));

    Board check_board = board;
    check_board.rules.layers[2].kind = LayerKind::plane;
    check_board.rules.layers[2].regions = plan.regions;
    check_board.rules.layers[2].plane_net = v_main;
    for (const Item& item : drop_items(board, plan.drops)) check_board.fixed.push_back(item);
    check_board.validate();
    std::vector<const Item*> drilled;
    std::vector<const Item*> from_drills, to_drills;
    for (const Item& item : check_board.fixed) {
        if (item.kind != ItemKind::keepout && (item.drill > 0 || item.first != item.last)) drilled.push_back(&item);
        if (item.net == v_main && (item.kind == ItemKind::via || (item.kind == ItemKind::pad && item.first != item.last))) {
            const Point c{(item.shape.bound().x0 + item.shape.bound().x1) / 2, (item.shape.bound().y0 + item.shape.bound().y1) / 2};
            if (c.x < 12 * unit) from_drills.push_back(&item);
            else to_drills.push_back(&item);
        }
    }
    if (!from_drills.empty() && !to_drills.empty()) {
        const Islands isl(check_board, 2, drilled);
        const std::vector<std::size_t> under = isl.under(*from_drills.front());
        require(!under.empty(), "VMAIN source drill must land on planned In2.Cu island");
        const Nm measured = isl.width_between(under.front(), from_drills, to_drills, main_need);
        require(measured >= 43 * step_cell, "measured width across triple junction must be >= 4.300 mm, got " + std::to_string(schgen::layout::to_mm(measured)));
    }
}

void stitch_split_rails_no_smd_poison_and_opposite_face_drop() {
    using namespace fixture;
    const int gnd = 0, vhigh = 1;
    const std::size_t in3 = 3, in4 = 4, bot8 = 7;
    const Nm split_w = 36 * unit;
    const Nm split_h = 20 * unit;
    const Nm mid_y = split_h / 2;
    const Nm src_x = 6 * unit;
    const Nm snk_x = 28 * unit;
    const double amps_68 = 6.8;
    const std::size_t needed_vias = vias_for(amps_68, via_drill);
    const PlanRules rules{power_clear, power_width, true};

    Board board;
    board.outline = {0, 0, split_w, split_h};
    const Region gnd_full{gnd, {{0, 0}, {split_w, 0}, {split_w, split_h}, {0, split_h}}, 0, power_clear, power_width, 0};
    board.rules.layers = {
        {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, core_gap},
        {"In1.Cu", LayerKind::plane, gnd, {gnd_full}, {}, inner_copper, core_gap},
        {"In2.Cu", LayerKind::signal, no_net, {}, {}, inner_copper, core_gap},
        {"In3.Cu", LayerKind::signal, no_net, {}, {}, inner_copper, core_gap},
        {"In4.Cu", LayerKind::signal, no_net, {}, {}, inner_copper, core_gap},
        {"In5.Cu", LayerKind::signal, no_net, {}, {}, inner_copper, core_gap},
        {"In6.Cu", LayerKind::plane, gnd, {gnd_full}, {}, inner_copper, core_gap},
        {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, 0},
    };
    board.rules.classes = {
        {"Default", track_width, clearance, 0},
        {"POWER", power_width, power_clear, 0},
    };
    board.rules.vias = {{"through", via_pad, via_drill, 0, bot8}};
    board.rules.edge_clearance = edge_clear;
    board.rules.hole_clearance = hole_clear;
    board.rules.hole_spacing = hole_space;
    board.rules.least_track = least_track;
    board.rules.pad_vias = true;
    board.references = {gnd};
    board.nets = {{"GND", 1}, {"+VHIGH", 1}};

    board.fixed.push_back(rect_pad(vhigh, {src_x, mid_y}, 9 * unit / 10, 7 * unit / 10, "J1.1", 0));
    board.fixed.push_back(rect_pad(vhigh, {snk_x, mid_y}, heavy_pad_half, heavy_pad_half, "U1.1", 0));
    board.pin_current["J1.1"] = amps_68;
    board.pin_current["U1.1"] = -amps_68;

    const Nm pocket_x0 = src_x - 275 * unit / 100;
    const Nm pocket_x1 = src_x + 275 * unit / 100;
    const Nm pocket_y0 = mid_y - 175 * unit / 100;
    const Nm pocket_y1 = mid_y + 175 * unit / 100;
    board.fixed.push_back(Item{ItemKind::keepout, no_net, 0, 0, rectangle({unit, 5 * unit, pocket_x0, 15 * unit}), 0, "pocket_left", 0});
    board.fixed.push_back(Item{ItemKind::keepout, no_net, 0, 0, rectangle({pocket_x1, 5 * unit, 12 * unit, 15 * unit}), 0, "pocket_right", 0});
    board.fixed.push_back(Item{ItemKind::keepout, no_net, 0, 0, rectangle({pocket_x0, pocket_y1, pocket_x1, 15 * unit}), 0, "pocket_top", 0});
    board.fixed.push_back(Item{ItemKind::keepout, no_net, 0, 0, rectangle({pocket_x0, 5 * unit, pocket_x1, pocket_y0}), 0, "pocket_bot", 0});
    board.validate();

    const Region vhigh_full{vhigh, {{unit, unit}, {split_w - unit, unit}, {split_w - unit, split_h - unit}, {unit, split_h - unit}}, 1, power_clear, power_width, 0};
    PowerPlan p3;
    p3.layer = in3;
    p3.regions = {vhigh_full};
    PowerPlan p4;
    p4.layer = in4;
    p4.regions = {vhigh_full};

    const std::map<int, std::vector<std::size_t>> split_layers{{vhigh, {in3, in4}}};
    const std::map<std::pair<int, std::size_t>, double> rail_shares{{{vhigh, in3}, 0.5}, {{vhigh, in4}, 0.5}};
    const SplitStitch stitched = stitch_split_rails(board, {p3, p4}, split_layers, rail_shares, rules);
    require(stitched.findings.empty(), "stitch_split_rails must report zero findings with opposite-face handoff");

    const auto opp_drop = std::find_if(stitched.extra_drops.begin(), stitched.extra_drops.end(), [](const PinDrop& d) { return d.pin == "J1.1"; });
    require(opp_drop != stitched.extra_drops.end(), "J1.1 boxed in on F.Cu must receive an opposite-face PinDrop in extra_drops");
    require(opp_drop->face == bot8, "J1.1 opposite-face PinDrop feeder must run on B.Cu");
    require(opp_drop->pad_face == 0, "J1.1 opposite-face PinDrop pad_face must record F.Cu");
    require(opp_drop->vias.size() >= 2 * needed_vias, "opposite-face PinDrop must include vias_for(6.8 A) gang vias plus spread vias");
    require(opp_drop->path.size() >= 2, "opposite-face PinDrop must build B.Cu feeder segments");

    Board check_board = board;
    check_board.rules.layers[in3].kind = LayerKind::plane;
    check_board.rules.layers[in3].regions = p3.regions;
    check_board.rules.layers[in3].plane_net = vhigh;
    check_board.rules.layers[in4].kind = LayerKind::plane;
    check_board.rules.layers[in4].regions = p4.regions;
    check_board.rules.layers[in4].plane_net = vhigh;
    std::vector<Item> copper = drop_items(check_board, stitched.extra_drops);
    copper.insert(copper.end(), stitched.stitches.begin(), stitched.stitches.end());
    const CheckReport report = verify(check_board, copper);
    require(report.ok(), "opposite-face PinDrop + stitches must pass verify cleanly: " + fault_summary(report));
    require(report.shorts.empty() && report.clearances.empty() && report.starved.empty() && report.pours.empty(),
            "verify must report zero shorts, clearances, starved, and pours findings");

    Board lock_board = board;
    lock_board.rules.pad_vias = false;
    const PlanRules lock_rules{power_clear, power_width, false};
    const Nm lock_x = 16 * unit;
    const Nm lock_y = mid_y;
    const Item lock_pad = rect_pad(vhigh, {lock_x, lock_y}, 8 * unit / 10, 8 * unit / 10, "U_LOCK.1", 0);
    const Box lock_box = lock_pad.shape.bound();
    lock_board.fixed.push_back(lock_pad);
    lock_board.pin_current["J1.1"] = amps_68;
    lock_board.pin_current["U_LOCK.1"] = 2.0;
    lock_board.pin_current["U1.1"] = -8.8;
    for (const std::size_t face_layer : {std::size_t{0}, bot8}) {
        lock_board.fixed.push_back(Item{ItemKind::keepout, no_net, face_layer, face_layer, rectangle({lock_x - 2 * unit, lock_y - 2 * unit, lock_box.x0 - power_clear, lock_y + 2 * unit}), 0, "lock_l", 0});
        lock_board.fixed.push_back(Item{ItemKind::keepout, no_net, face_layer, face_layer, rectangle({lock_box.x1 + power_clear, lock_y - 2 * unit, lock_x + 2 * unit, lock_y + 2 * unit}), 0, "lock_r", 0});
        lock_board.fixed.push_back(Item{ItemKind::keepout, no_net, face_layer, face_layer, rectangle({lock_box.x0 - power_clear, lock_box.y1 + power_clear, lock_box.x1 + power_clear, lock_y + 2 * unit}), 0, "lock_t", 0});
        lock_board.fixed.push_back(Item{ItemKind::keepout, no_net, face_layer, face_layer, rectangle({lock_box.x0 - power_clear, lock_y - 2 * unit, lock_box.x1 + power_clear, lock_box.y0 - power_clear}), 0, "lock_b", 0});
    }
    lock_board.validate();
    const SplitStitch lock_stitched = stitch_split_rails(lock_board, {p3, p4}, split_layers, rail_shares, lock_rules);
    const auto lock_opp = std::find_if(lock_stitched.extra_drops.begin(), lock_stitched.extra_drops.end(), [](const PinDrop& d) { return d.pin == "J1.1"; });
    require(lock_opp != lock_stitched.extra_drops.end() && !lock_opp->pad_stubs.empty(),
            "pad_vias=false opposite-face PinDrop must emit F.Cu pad_stubs to pad-local gang vias");
    const Nm excl_gap = power_clear + via_pad / 2;
    for (const Item& st : lock_stitched.stitches) {
        const Point pt = drill_center(st);
        const Nm dx = std::max<Nm>({0, lock_box.x0 - pt.x, pt.x - lock_box.x1});
        const Nm dy = std::max<Nm>({0, lock_box.y0 - pt.y, pt.y - lock_box.y1});
        require(dx * dx + dy * dy >= excl_gap * excl_gap,
                "stitching via must never land inside or within clearance+pad/2 of an un-dropped heavy SMD pad");
    }
}

void pour_guard_dynamic_merged_load_shortfall() {
    using namespace fixture;
    const int gnd = 0, rail = 1, sig = 2;
    const std::size_t in2_layer = 2;
    const Nm x0 = 2 * unit, x_step = 16 * unit, x_end = 22 * unit;
    const Nm y0 = 2 * unit, y1 = 14 * unit;
    const Nm neck_y0 = 720 * unit / 100, neck_y1 = 880 * unit / 100;
    const Nm mid_y = 8 * unit;
    const double pin_draw = -0.35;
    const double aux_draw = -0.95;
    const double total_feed = 2.0;

    Board board = make_six_layer_board(gnd, rail);
    board.rules.layers[in2_layer].kind = LayerKind::plane;
    board.rules.layers[in2_layer].plane_net = rail;
    board.rules.layers[in2_layer].regions = {
        Region{rail, {{x0, y0}, {x_step, y0}, {x_step, neck_y0}, {x_end, neck_y0}, {x_end, neck_y1}, {x_step, neck_y1}, {x_step, y1}, {x0, y1}}, 1, power_clear, power_width, 0},
    };
    board.rules.layers[pwr_layer].kind = LayerKind::plane;
    board.rules.layers[pwr_layer].plane_net = gnd;
    board.rules.layers[pwr_layer].regions = {};
    board.nets = {{"GND", 1}, {"+5V_TEST", 1}, {"SIG", 0}};

    board.fixed.push_back(rect_pad(rail, {5 * unit, mid_y}, heavy_pad_half, heavy_pad_half, "U1.1", 0));
    board.fixed.push_back(via(board, rail, {5 * unit, 5 * unit}));
    board.fixed.push_back(via(board, rail, {5 * unit, 65 * unit / 10}));
    board.fixed.push_back(via(board, rail, {5 * unit, mid_y}));
    board.fixed.push_back(via(board, rail, {5 * unit, 95 * unit / 10}));
    board.fixed.push_back(via(board, rail, {5 * unit, 11 * unit}));
    board.fixed.push_back(Item{ItemKind::track, rail, 0, 0, capsule({5 * unit, 5 * unit}, {5 * unit, 11 * unit}, power_width / 2), 0, {}, 0});
    board.fixed.push_back(rect_pad(rail, {10 * unit, 11 * unit}, pad_half, pad_half, "U5.1", 0));
    board.fixed.push_back(via(board, rail, {10 * unit, 95 * unit / 10}));
    board.fixed.push_back(via(board, rail, {10 * unit, 11 * unit}));
    board.fixed.push_back(via(board, rail, {10 * unit, 125 * unit / 10}));
    board.fixed.push_back(Item{ItemKind::track, rail, 0, 0, capsule({10 * unit, 95 * unit / 10}, {10 * unit, 125 * unit / 10}, power_width / 2), 0, {}, 0});

    board.fixed.push_back(rect_pad(rail, {19 * unit, mid_y}, pad_half, pad_half, "U2.1", 0));
    board.fixed.push_back(rect_pad(rail, {18 * unit, 4 * unit}, pad_half, pad_half, "U3.1", 0));
    board.fixed.push_back(rect_pad(rail, {18 * unit, 12 * unit}, pad_half, pad_half, "U4.1", 0));

    board.pin_current["U1.1"] = total_feed;
    board.pin_current["U2.1"] = pin_draw;
    board.pin_current["U3.1"] = pin_draw;
    board.pin_current["U4.1"] = pin_draw;
    board.pin_current["U5.1"] = aux_draw;
    board.validate();

    World world(board);
    world.verify_guard();
    require(world.pour_holds(rail), "pre-merge unrouted low-current pins must initially hold on PourGuard");
    require(world.pours_admit(via(board, sig, {17 * unit, 75 * unit / 10})),
            "pre-merge corridor must admit a signal via before low-current pins merge");

    const std::size_t mark_before_merge = world.mark();
    world.add(Item{ItemKind::track, rail, 0, 0, capsule({18 * unit, 4 * unit}, {18 * unit, 12 * unit}, power_width / 2), 0, {}, 0});
    world.add(Item{ItemKind::track, rail, 0, 0, capsule({18 * unit, mid_y}, {19 * unit, mid_y}, power_width / 2), 0, {}, 0});
    world.add(via(board, rail, {19 * unit, mid_y}));
    require(!world.pour_holds(rail),
            "merging 3x 0.35 A pins onto 1 via in a 1.6 mm narrow pour corridor must fail pour_holds");
    require(!world.pours_admit(via(board, sig, {17 * unit, 75 * unit / 10})),
            "PourGuard::admits must invalidate tile caches on merge and reject a signal via crossing the starved 1.05 A neck");

    const std::size_t mark_before_second_via = world.mark();
    world.add(Item{ItemKind::track, rail, 0, 0, capsule({15 * unit, 4 * unit}, {18 * unit, 4 * unit}, power_width / 2), 0, {}, 0});
    world.add(via(board, rail, {15 * unit, 4 * unit}));
    world.add(Item{ItemKind::track, rail, 0, 0, capsule({15 * unit, 12 * unit}, {18 * unit, 12 * unit}, power_width / 2), 0, {}, 0});
    world.add(via(board, rail, {15 * unit, 12 * unit}));
    require(world.pour_holds(rail),
            "adding open-pour vias for the merged 1.05 A load must satisfy pour_holds");

    world.rollback(mark_before_second_via);
    require(!world.pour_holds(rail),
            "rolling back the 2nd open-pour via must restore the 1.05 A dynamic merged-load shortfall");

    world.rollback(mark_before_merge);
    require(world.pour_holds(rail),
            "rolling back the outer-copper merge must cleanly clear dynamic merged judges and restore pour_holds");
}

void off_plane_search_ignores_global_guide() {
    using namespace fixture;
    const int gnd = 0, rail = 1;
    Board board = make_six_layer_board(gnd, rail);
    board.nets = {{"GND", 1}, {"+3V3", 0}};
    board.rules.layers[pwr_layer].kind = LayerKind::plane;
    board.rules.layers[pwr_layer].plane_net = rail;
    board.rules.layers[pwr_layer].regions = {
        Region{rail, {{2 * unit, 2 * unit}, {22 * unit, 2 * unit}, {22 * unit, 9 * unit}, {2 * unit, 9 * unit}}, 1, power_clear, power_width, 0},
    };
    const std::size_t u1_id = board.fixed.size();
    board.fixed.push_back(rect_pad(rail, {4 * unit, 12 * unit}, pad_half, pad_half, "U1.1", 0));
    const std::size_t u2_id = board.fixed.size();
    board.fixed.push_back(rect_pad(rail, {20 * unit, 12 * unit}, pad_half, pad_half, "U2.1", 0));
    board.validate();

    const World world(board);
    GlobalGuide guide;
    guide.box = board.outline;
    guide.cell = 2 * unit;
    guide.columns = 12;
    guide.rows = 8;
    guide.slot_of = {0, -1, 1, -1, -1, 2};
    std::vector<std::uint32_t>& way = guide.nodes[rail];
    for (std::size_t row = 2; row <= 6; ++row) {
        way.push_back(static_cast<std::uint32_t>(row * guide.columns + 2));
        way.push_back(static_cast<std::uint32_t>(row * guide.columns + 10));
    }
    for (std::size_t col = 2; col <= 10; ++col) way.push_back(static_cast<std::uint32_t>(2 * guide.columns + col));
    std::sort(way.begin(), way.end());
    way.erase(std::unique(way.begin(), way.end()), way.end());

    SearchSetup setup;
    setup.pitch = search_pitch;
    setup.guide = &guide;
    setup.off_plane = true;
    setup.budget = 2000;
    const SearchResult res = find_path(world, setup, rail, {u1_id}, {u2_id});
    require(res.path.has_value(), "off_plane search must succeed under a tight budget without stray_ratio blowup");
    require(res.opened <= setup.budget, "off_plane search must stay within tight search budget");
}

void stitch_split_rails_avoids_crowded_exits_and_sense_targets() {
    using namespace fixture;
    const int gnd = 0, vhigh = 1, sig = 2;
    const std::size_t in3 = 3, in4 = 4, bot8 = 7;
    const Nm split_w = 36 * unit;
    const Nm split_h = 20 * unit;
    const Nm mid_y = split_h / 2;
    const double amps_68 = 6.8;
    const PlanRules rules{power_clear, power_width, true};

    Board board;
    board.outline = {0, 0, split_w, split_h};
    const Region gnd_full{gnd, {{0, 0}, {split_w, 0}, {split_w, split_h}, {0, split_h}}, 0, power_clear, power_width, 0};
    board.rules.layers = {
        {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, core_gap},
        {"In1.Cu", LayerKind::plane, gnd, {gnd_full}, {}, inner_copper, core_gap},
        {"In2.Cu", LayerKind::signal, no_net, {}, {}, inner_copper, core_gap},
        {"In3.Cu", LayerKind::signal, no_net, {}, {}, inner_copper, core_gap},
        {"In4.Cu", LayerKind::signal, no_net, {}, {}, inner_copper, core_gap},
        {"In5.Cu", LayerKind::signal, no_net, {}, {}, inner_copper, core_gap},
        {"In6.Cu", LayerKind::plane, gnd, {gnd_full}, {}, inner_copper, core_gap},
        {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, 0},
    };
    board.rules.classes = {
        {"Default", track_width, clearance, 0},
        {"POWER", power_width, power_clear, 0},
    };
    board.rules.vias = {{"through", via_pad, via_drill, 0, bot8}};
    board.rules.edge_clearance = edge_clear;
    board.rules.hole_clearance = hole_clear;
    board.rules.hole_spacing = hole_space;
    board.rules.least_track = least_track;
    board.rules.pad_vias = true;
    board.references = {gnd};
    board.nets = {{"GND", 1}, {"+VHIGH", 1}, {"SIG", 0}};

    board.fixed.push_back(Item{ItemKind::pad, vhigh, 0, bot8, disc({6 * unit, mid_y}, 8 * unit / 10), via_drill, "J1.1"});
    const Item rs_pad = rect_pad(vhigh, {26 * unit, mid_y}, unit, unit, "RS1.1", 0);
    const Box rs_box = rs_pad.shape.bound();
    board.fixed.push_back(rs_pad);
    board.fixed.push_back(rect_pad(vhigh, {26 * unit, 14 * unit}, pad_half, pad_half, "U2.1", 0));
    board.taps["U2.1"] = "RS1.1";
    board.pin_current["J1.1"] = amps_68;
    board.pin_current["RS1.1"] = -amps_68;

    const Nm qfn_x0 = 8 * unit;
    const Nm qfn_pitch = 5 * unit / 10;
    const Nm qfn_half_w = 125 * unit / 1000;
    const Nm qfn_half_h = 400 * unit / 1000;
    const Nm qfn_bot_y = 85 * unit / 10;
    const Nm qfn_top_y = 115 * unit / 10;
    std::vector<Box> guard_boxes;
    const Nm qfn_reach = qfn_half_h + via_pad + clearance;
    const Nm qfn_expand = track_width / 2 + clearance;
    for (std::size_t k = 0; k < 8; ++k) {
        const Nm cx = qfn_x0 + static_cast<Nm>(k) * qfn_pitch;
        board.fixed.push_back(rect_pad(sig, {cx, qfn_bot_y}, qfn_half_w, qfn_half_h, "U10." + std::to_string(k + 1), 0));
        const Point bot_c{cx, qfn_bot_y};
        guard_boxes.push_back(schgen::layout::grown(schgen::layout::spanning(bot_c, {cx, qfn_bot_y - qfn_reach}), qfn_expand));
        board.fixed.push_back(rect_pad(sig, {cx, qfn_top_y}, qfn_half_w, qfn_half_h, "U10." + std::to_string(k + 9), 0));
        const Point top_c{cx, qfn_top_y};
        guard_boxes.push_back(schgen::layout::grown(schgen::layout::spanning(top_c, {cx, qfn_top_y + qfn_reach}), qfn_expand));
    }
    board.validate();

    const Region vhigh_full{vhigh, {{2 * unit, 2 * unit}, {34 * unit, 2 * unit}, {34 * unit, 18 * unit}, {2 * unit, 18 * unit}}, 1, power_clear, power_width, 0};
    PowerPlan p3;
    p3.layer = in3;
    p3.regions = {vhigh_full};
    PinDrop rs_drop;
    rs_drop.net = vhigh;
    rs_drop.pin = "RS1.1";
    rs_drop.face = 0;
    rs_drop.from = {26 * unit, mid_y};
    rs_drop.width = power_width;
    rs_drop.needs = power_width;
    rs_drop.has = power_width;
    rs_drop.vias = {{24 * unit, mid_y}, {24 * unit, mid_y + 6 * unit / 10}, {24 * unit, mid_y - 6 * unit / 10}};
    rs_drop.path = {{26 * unit, mid_y}, {24 * unit, mid_y}, {24 * unit, mid_y - 6 * unit / 10}};
    rs_drop.widths = {power_width, power_width};
    p3.drops.push_back(rs_drop);
    PowerPlan p4;
    p4.layer = in4;
    p4.regions = {vhigh_full};

    const SplitStitch stitched = stitch_split_rails(board, {p3, p4}, {{vhigh, {in3, in4}}}, {{{vhigh, in3}, 0.5}, {{vhigh, in4}, 0.5}}, rules);
    require(!stitched.stitches.empty(), "stitch_split_rails must place stitching vias on the split pour");
    const Nm sense_excl = power_clear + via_pad / 2;
    for (const Item& st : stitched.stitches) {
        const Point pt = drill_center(st);
        const Nm dx = std::max<Nm>({0, rs_box.x0 - pt.x, pt.x - rs_box.x1});
        const Nm dy = std::max<Nm>({0, rs_box.y0 - pt.y, pt.y - rs_box.y1});
        require(dx * dx + dy * dy >= sense_excl * sense_excl,
                "stitch_split_rails must place 0 stitch vias inside or within clearance+pad/2 of Kelvin sense target pad");
        const bool in_guard = std::any_of(guard_boxes.begin(), guard_boxes.end(), [&](const Box& b) {
            return pt.x >= b.x0 && pt.x <= b.x1 && pt.y >= b.y0 && pt.y <= b.y1;
        });
        require(!in_guard, "stitch_split_rails must place 0 stitch vias inside any crowded pin exit guard box");
    }
}

void blockers_of_prioritizes_planned_copper_over_low_id_pads() {
    using namespace fixture;
    const int sig = 0, wall = 1;
    Board board;
    board.outline = {0, 0, board_w, board_h};
    board.rules.layers = {
        {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, core_gap},
        {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, 0},
    };
    board.rules.classes = {
        {"Default", track_width, clearance, 0, 0, 0, {1, 0}},
    };
    board.rules.vias = {{"through", via_pad, via_drill, 0, 1}};
    board.rules.edge_clearance = edge_clear;
    board.rules.hole_clearance = hole_clear;
    board.rules.hole_spacing = hole_space;
    board.rules.least_track = least_track;
    board.rules.pad_vias = true;
    board.nets = {{"SIG", 0}, {"WALL", 0}};

    const Nm wall_half = 200 * unit / 1000;
    const std::array<Point, 8> wall_centers{{
        {52 * unit / 10, 54 * unit / 10},
        {52 * unit / 10, 60 * unit / 10},
        {52 * unit / 10, 66 * unit / 10},
        {57 * unit / 10, 70 * unit / 10},
        {63 * unit / 10, 70 * unit / 10},
        {57 * unit / 10, 50 * unit / 10},
        {63 * unit / 10, 50 * unit / 10},
        {68 * unit / 10, 66 * unit / 10},
    }};
    for (std::size_t i = 0; i < wall_centers.size(); ++i) {
        board.fixed.push_back(rect_pad(wall, wall_centers[i], wall_half, wall_half, "R" + std::to_string(i + 1) + ".1", 0));
    }
    board.fixed.push_back(rect_pad(sig, {6 * unit, 6 * unit}, wall_half, wall_half, "U_SHUT.1", 0));
    board.fixed.push_back(rect_pad(sig, {20 * unit, 6 * unit}, wall_half, wall_half, "U_GOAL.1", 0));
    board.fixed.push_back(Item{ItemKind::track, wall, 0, 0, capsule({68 * unit / 10, 51 * unit / 10}, {68 * unit / 10, 65 * unit / 10}, track_width / 2), 0, planned_track, 0});
    board.validate();

    RunSetup setup;
    setup.search.pitch = search_pitch;
    const Readiness ready = route_ready(board, setup, 1);
    const auto shut_it = std::find_if(ready.shut.begin(), ready.shut.end(), [](const ShutPad& s) { return s.pin == "U_SHUT.1"; });
    require(shut_it != ready.shut.end(), "expected U_SHUT.1 to be reported as shut in (shut count=" + std::to_string(ready.shut.size()) + ")");
    const bool has_planned = std::any_of(shut_it->blockers.begin(), shut_it->blockers.end(), [](const std::string& blocker) {
        return blocker.find(planned_track) != std::string::npos;
    });
    require(has_planned, "blockers_of must prioritize planned copper over >6 low-ID static pads");
}

void pair_breakout_foldback_recovery_and_guided_fallback() {
    using namespace fixture;
    const auto assert_no_acute_bends = [](const std::vector<Item>& items, int net_a, int net_b) {
        for (const int net : {net_a, net_b}) {
            for (std::size_t i = 0; i < items.size(); ++i) {
                const Item& a = items[i];
                if (a.kind != ItemKind::track || a.net != net || a.shape.count < 2 || a.shape.core[0] == a.shape.core[1]) continue;
                for (std::size_t j = i + 1; j < items.size(); ++j) {
                    const Item& b = items[j];
                    if (b.kind != ItemKind::track || b.net != net || b.first != a.first || b.shape.count < 2 || b.shape.core[0] == b.shape.core[1]) continue;
                    for (const Point p : {a.shape.core[0], a.shape.core[1]}) {
                        if (p != b.shape.core[0] && p != b.shape.core[1]) continue;
                        const Point oa = p == a.shape.core[0] ? a.shape.core[1] : a.shape.core[0];
                        const Point ob = p == b.shape.core[0] ? b.shape.core[1] : b.shape.core[0];
                        const __int128 dot = static_cast<__int128>(oa.x - p.x) * (ob.x - p.x) +
                                             static_cast<__int128>(oa.y - p.y) * (ob.y - p.y);
                        require(dot <= 0, "recovered pair copper must have zero acute bends");
                    }
                }
            }
        }
    };
    {
        const int gnd = 0, pwr = 1, dp = 2, dn = 3, wall = 4;
        Board board = make_six_layer_board(gnd, pwr);
        board.nets = {{"GND", 1}, {"PWR", 1}, {"PAIR_P", 2}, {"PAIR_N", 2}, {"WALL", 0}};
        board.pairs.insert({dp, dn});
        board.pair_skew["PAIR_P"] = pair_skew;
        board.pair_skew["PAIR_N"] = pair_skew;

        const std::size_t near_p_pad = board.fixed.size();
        board.fixed.push_back(rect_pad(dp, {6 * unit, 8 * unit}, pad_half, pad_half, "J1.1", 0));
        const std::size_t near_n_pad = board.fixed.size();
        board.fixed.push_back(rect_pad(dn, {6 * unit, 88 * unit / 10}, pad_half, pad_half, "J1.2", 0));
        const std::size_t near_p_stub = board.fixed.size();
        board.fixed.push_back(Item{ItemKind::track, dp, 0, 0, capsule({6 * unit, 8 * unit}, {52 * unit / 10, 8 * unit}, track_width / 2), 0, "J1.1", 0});
        const std::size_t near_n_stub = board.fixed.size();
        board.fixed.push_back(Item{ItemKind::track, dn, 0, 0, capsule({6 * unit, 88 * unit / 10}, {52 * unit / 10, 88 * unit / 10}, track_width / 2), 0, "J1.2", 0});

        const std::size_t far_p_pad = board.fixed.size();
        board.fixed.push_back(rect_pad(dp, {18 * unit, 8 * unit}, pad_half, pad_half, "U1.1", 0));
        const std::size_t far_n_pad = board.fixed.size();
        board.fixed.push_back(rect_pad(dn, {18 * unit, 88 * unit / 10}, pad_half, pad_half, "U1.2", 0));

        board.fixed.push_back({ItemKind::pad, wall, 0, 0, rectangle({67 * unit / 10, 78 * unit / 10, 69 * unit / 10, 90 * unit / 10}), 0, "W1"});
        board.validate();

        World world(board);
        SearchSetup setup;
        setup.pitch = search_pitch;
        PairEnds ends;
        ends.near_first = {near_p_pad, near_p_stub};
        ends.near_second = {near_n_pad, near_n_stub};
        ends.far_first = {far_p_pad};
        ends.far_second = {far_n_pad};
        ends.near_first_tip = Point{52 * unit / 10, 8 * unit};
        ends.near_second_tip = Point{52 * unit / 10, 88 * unit / 10};
        const PairResult res = route_pair(world, setup, dp, dn, ends);
        require(res.coupled, "pair with backward-facing exit stubs must recover and couple: " + res.why);
        const std::vector<Item> routed = world.routed();
        const CheckReport check = verify(board, routed);
        require(check.ok(), "recovered exit-stub pair must pass verify: " + fault_summary(check));
        std::vector<Item> all_copper = board.fixed;
        all_copper.insert(all_copper.end(), routed.begin(), routed.end());
        assert_no_acute_bends(all_copper, dp, dn);
    }
    {
        const int gnd = 0, pwr = 1, dp = 2, dn = 3;
        Board board = make_six_layer_board(gnd, pwr);
        board.nets = {{"GND", 1}, {"PWR", 1}, {"DIFF_P", 2}, {"DIFF_N", 2}};
        board.pairs.insert({dp, dn});
        board.pair_skew["DIFF_P"] = pair_skew;
        board.pair_skew["DIFF_N"] = pair_skew;

        const std::size_t near_p = board.fixed.size();
        board.fixed.push_back(rect_pad(dp, {3 * unit, 8 * unit}, pad_half, pad_half, "J2.1", 0));
        const std::size_t near_n = board.fixed.size();
        board.fixed.push_back(rect_pad(dn, {3 * unit, 88 * unit / 10}, pad_half, pad_half, "J2.2", 0));
        const std::size_t far_p = board.fixed.size();
        board.fixed.push_back(rect_pad(dp, {21 * unit, 8 * unit}, pad_half, pad_half, "U2.1", 0));
        const std::size_t far_n = board.fixed.size();
        board.fixed.push_back(rect_pad(dn, {21 * unit, 88 * unit / 10}, pad_half, pad_half, "U2.2", 0));

        for (Nm y = 5 * unit; y <= 11 * unit; y += 6 * unit / 10) {
            board.fixed.push_back({ItemKind::pad, no_net, 0, bot_layer, rectangle({11750000, y - pad_half, 12250000, y + pad_half}), 0, "W"});
        }
        board.validate();

        World world(board);
        GlobalGuide guide;
        guide.box = board.outline;
        guide.cell = 2 * unit;
        guide.columns = 12;
        guide.rows = 8;
        guide.slot_of = {0, -1, 1, -1, -1, 2};
        std::vector<std::uint32_t>& way = guide.nodes[dp];
        for (std::size_t col = 1; col <= 10; ++col) way.push_back(static_cast<std::uint32_t>(4 * guide.columns + col));
        std::sort(way.begin(), way.end());

        SearchSetup setup;
        setup.pitch = search_pitch;
        setup.guide = &guide;
        PairEnds ends;
        ends.near_first = {near_p};
        ends.near_second = {near_n};
        ends.far_first = {far_p};
        ends.far_second = {far_n};
        const PairResult res = route_pair(world, setup, dp, dn, ends);
        require(res.coupled, "pair with blocked guided corridor must recover via unguided high-greed fallback: " + res.why);
        require(res.opened <= setup.budget, "guided fail-fast plus unguided fallback must stay within setup budget: opened=" + std::to_string(res.opened));
        const CheckReport check = verify(board, world.routed());
        require(check.ok(), "guided fallback pair must pass verify: " + fault_summary(check));
    }
}

void isolation_bridge_corridor_moat_synthesized() {
    using namespace fixture;
    const std::string pcb_text = R"((kicad_pcb
      (layers
        (0 "F.Cu" signal)
        (1 "In1.Cu" power)
        (2 "In2.Cu" signal)
        (3 "In3.Cu" signal)
        (4 "In4.Cu" power)
        (31 "B.Cu" signal)
        (44 "Edge.Cuts" user))
      (setup
        (stackup
          (layer "F.Cu" (thickness 0.035))
          (layer "dielectric 1" (thickness 0.1))
          (layer "In1.Cu" (thickness 0.0175))
          (layer "dielectric 2" (thickness 0.2))
          (layer "In2.Cu" (thickness 0.0175))
          (layer "dielectric 3" (thickness 0.2))
          (layer "In3.Cu" (thickness 0.0175))
          (layer "dielectric 4" (thickness 0.2))
          (layer "In4.Cu" (thickness 0.0175))
          (layer "dielectric 5" (thickness 0.1))
          (layer "B.Cu" (thickness 0.035))))
      (net 0 "")
      (net 1 "GND")
      (net 2 "ETH_LINE_P")
      (net 3 "ETH_LINE_N")
      (net 4 "MCT1")
      (net 5 "BS_COMMON")
      (net 6 "CHASSIS_GND")
      (net 7 "PWR_5V")
      (gr_rect (start 0 0) (end 60 50) (layer "Edge.Cuts"))
      (zone (net 1) (net_name "GND") (layers "In1.Cu" "In4.Cu") (priority 0)
        (connect_pads (clearance 0.2)) (min_thickness 0.2)
        (fill (thermal_gap 0.3) (thermal_bridge_width 0.3))
        (polygon (pts (xy 0.5 0.5) (xy 59.5 0.5) (xy 59.5 49.5) (xy 0.5 49.5))))
      (zone (net 0) (net_name "") (layers "In1.Cu" "In4.Cu") (name "ethernet_isolation_void_T1")
        (keepout (tracks allowed) (vias allowed) (pads allowed) (copperpour not_allowed) (footprints allowed))
        (polygon (pts (xy 14 19) (xy 26 19) (xy 26 31) (xy 14 31))))
      (zone (net 0) (net_name "") (layers "In2.Cu" "In3.Cu") (name "ethernet_isolation_keepout_T1_In2")
        (keepout (tracks not_allowed) (vias not_allowed) (pads allowed) (copperpour not_allowed) (footprints allowed))
        (polygon (pts (xy 15 20) (xy 25 20) (xy 25 30) (xy 15 30))))
      (zone (net 0) (net_name "") (layers "In1.Cu" "In4.Cu") (name "ethernet_isolation_void_J1")
        (keepout (tracks allowed) (vias allowed) (pads allowed) (copperpour not_allowed) (footprints allowed))
        (polygon (pts (xy 29 17) (xy 41 17) (xy 41 33) (xy 29 33))))
      (zone (net 0) (net_name "") (layers "In2.Cu" "In3.Cu") (name "ethernet_isolation_keepout_J1_In2")
        (keepout (tracks not_allowed) (vias not_allowed) (pads allowed) (copperpour not_allowed) (footprints allowed))
        (polygon (pts (xy 30 18) (xy 40 18) (xy 40 32) (xy 30 32))))
      (footprint "Iso:Mag" (layer "F.Cu") (at 20 25)
        (property "Reference" "T1")
        (pad "1" smd rect (at 4 -1) (size 0.8 0.6) (layers "F.Cu" "F.Mask") (net 2 "ETH_LINE_P"))
        (pad "2" smd rect (at 4 1) (size 0.8 0.6) (layers "F.Cu" "F.Mask") (net 3 "ETH_LINE_N"))
        (pad "3" smd rect (at 4 -3) (size 0.8 0.6) (layers "F.Cu" "F.Mask") (net 4 "MCT1")))
      (footprint "Iso:Jack" (layer "F.Cu") (at 35 25)
        (property "Reference" "J1")
        (pad "1" thru_hole circle (at -4 -1) (size 1.2 1.2) (drill 0.8) (layers "*.Cu" "*.Mask") (net 2 "ETH_LINE_P"))
        (pad "2" thru_hole circle (at -4 1) (size 1.2 1.2) (drill 0.8) (layers "*.Cu" "*.Mask") (net 3 "ETH_LINE_N"))
        (pad "3" thru_hole circle (at -2 -5) (size 1.4 1.4) (drill 1.0) (layers "*.Cu" "*.Mask") (net 6 "CHASSIS_GND")))
      (footprint "R_0603" (layer "F.Cu") (at 27.5 21.5)
        (property "Reference" "R1")
        (pad "1" smd rect (at -0.8 0) (size 0.8 0.8) (layers "F.Cu" "F.Mask") (net 4 "MCT1"))
        (pad "2" smd rect (at 0.8 0) (size 0.8 0.8) (layers "F.Cu" "F.Mask") (net 5 "BS_COMMON")))
      (footprint "C_0603" (layer "F.Cu") (at 27.5 19.5)
        (property "Reference" "C1")
        (pad "1" smd rect (at -0.8 0) (size 0.8 0.8) (layers "F.Cu" "F.Mask") (net 5 "BS_COMMON"))
        (pad "2" smd rect (at 0.8 0) (size 0.8 0.8) (layers "F.Cu" "F.Mask") (net 6 "CHASSIS_GND")))
      (footprint "Conn" (layer "B.Cu") (at 10 25)
        (property "Reference" "U1")
        (pad "1" smd rect (at 0 0) (size 1.0 1.0) (layers "B.Cu" "B.Mask") (net 7 "PWR_5V"))
        (pad "2" thru_hole circle (at 0 -4) (size 1.2 1.2) (drill 0.6) (layers "*.Cu" "*.Mask") (net 1 "GND")))
      (footprint "Conn" (layer "B.Cu") (at 46 25)
        (property "Reference" "U2")
        (pad "1" smd rect (at 0 0) (size 1.0 1.0) (layers "B.Cu" "B.Mask") (net 7 "PWR_5V")))
    ))";
    const std::string pro_text = R"({
      "board": {"design_settings": {"rules": {"min_copper_edge_clearance": 0.3, "min_hole_clearance": 0.2, "min_hole_to_hole": 0.4, "min_track_width": 0.1}}},
      "net_settings": {"classes": [{"name": "Default", "track_width": 0.15, "clearance": 0.15, "via_diameter": 0.45, "via_drill": 0.3}]}
    })";
    const Board board = board_from_pcb(schgen::sexpr_loads(pcb_text), schgen::parse_json_text(pro_text));
    const World world(board);
    const auto has_ko = [&](const std::string& owner) {
        return std::any_of(board.fixed.begin(), board.fixed.end(),
                           [&](const Item& it) { return it.kind == ItemKind::keepout && it.owner == owner; });
    };
    for (const char* layer_name : {"F.Cu", "In2.Cu", "In3.Cu", "B.Cu"}) {
        const std::string owner = std::string("ethernet_isolation_bridge_J1_T1_") + layer_name;
        require(has_ko(owner), "missing synthesized isolation bridge keepout " + owner);
        require(board.iso_allows(owner, 1), owner + " must allow shared ETH_LINE_P");
        require(board.iso_allows(owner, 2), owner + " must allow shared ETH_LINE_N");
        require(board.iso_allows(owner, 3), owner + " must allow facing MCT1");
        require(board.iso_allows(owner, 4), owner + " must allow corridor BS_COMMON");
        require(board.iso_allows(owner, 5), owner + " must allow corridor CHASSIS_GND");
        require(!board.iso_allows(owner, 6), owner + " must block non-isolated PWR_5V");
    }
    const Point cross_a{24 * unit, 24 * unit};
    const Point cross_b{31 * unit, 24 * unit};
    const Point bridge_a{25 * unit + 500000, 24 * unit};
    const Point bridge_b{30 * unit - 500000, 24 * unit};
    for (const std::size_t layer : {std::size_t{0}, std::size_t{2}, std::size_t{3}, std::size_t{5}}) {
        require(world.conflict(track(board, 6, layer, bridge_a, bridge_b)).has_value(),
                "non-isolated PWR_5V trace must be blocked across bridge corridor on layer " + std::to_string(layer));
    }
    require(!world.conflict(track(board, 1, 0, cross_a, cross_b)).has_value(),
            "shared ETH_LINE_P trace must be allowed across bridge corridor on F.Cu");
    require(!world.conflict(track(board, 1, 5, bridge_a, bridge_b)).has_value(),
            "shared ETH_LINE_P trace must be allowed across bridge corridor on B.Cu");
    {
        const std::string dual_pcb = R"((kicad_pcb (version 20240108)
          (layers
            (0 "F.Cu" signal) (1 "In1.Cu" power) (2 "In2.Cu" signal)
            (3 "In3.Cu" signal) (4 "In4.Cu" power) (31 "B.Cu" signal))
          (net 0 "")
          (net 1 "GND")
          (net 2 "ETH_LINE_P")
          (net 3 "ETH_PHY_P")
          (gr_rect (start 0 0) (end 60 50) (layer "Edge.Cuts"))
          (zone (net 1) (net_name "GND") (layers "In1.Cu" "In4.Cu") (priority 0)
            (connect_pads (clearance 0.2)) (min_thickness 0.2)
            (fill (thermal_gap 0.3) (thermal_bridge_width 0.3))
            (polygon (pts (xy 0.5 0.5) (xy 59.5 0.5) (xy 59.5 49.5) (xy 0.5 49.5))))
          (zone (net 0) (net_name "") (layers "In2.Cu" "In3.Cu") (name "ethernet_isolation_keepout_T1_In2")
            (keepout (tracks not_allowed) (vias not_allowed) (pads allowed) (copperpour not_allowed) (footprints allowed))
            (polygon (pts (xy 15 20) (xy 25 20) (xy 25 30) (xy 15 30))))
          (zone (net 0) (net_name "") (layers "In2.Cu" "In3.Cu") (name "ethernet_isolation_keepout_J1_In2")
            (keepout (tracks not_allowed) (vias not_allowed) (pads allowed) (copperpour not_allowed) (footprints allowed))
            (polygon (pts (xy 30 18) (xy 40 18) (xy 40 32) (xy 30 32))))
          (footprint "Iso:Mag" (layer "F.Cu") (at 20 25)
            (property "Reference" "T1")
            (pad "1" smd rect (at 4 0) (size 0.8 0.6) (layers "F.Cu" "F.Mask") (net 2 "ETH_LINE_P"))
            (pad "2" smd rect (at -4 0) (size 0.8 0.6) (layers "F.Cu" "F.Mask") (net 3 "ETH_PHY_P")))
          (footprint "Iso:Jack" (layer "F.Cu") (at 35 25)
            (property "Reference" "J1")
            (pad "1" thru_hole circle (at -4 0) (size 1.2 1.2) (drill 0.8) (layers "*.Cu" "*.Mask") (net 2 "ETH_LINE_P")))
        ))";
        const Board dual_board = board_from_pcb(schgen::sexpr_loads(dual_pcb), schgen::parse_json_text(pro_text));
        const World dual_world(dual_board);
        for (const char* layer_name : {"F.Cu", "In2.Cu", "In3.Cu", "B.Cu"}) {
            const std::string barrier_owner = std::string("ethernet_isolation_barrier_T1_") + layer_name;
            const bool found = std::any_of(dual_board.fixed.begin(), dual_board.fixed.end(),
                                           [&](const Item& it) { return it.kind == ItemKind::keepout && it.owner == barrier_owner; });
            require(found, "missing internal 2kV creepage barrier " + barrier_owner);
            require(!dual_board.iso_allows(barrier_owner, 1), barrier_owner + " must block secondary ETH_LINE_P");
            require(!dual_board.iso_allows(barrier_owner, 2), barrier_owner + " must block primary ETH_PHY_P");
        }
        const Point mid_a{19 * unit, 25 * unit};
        const Point mid_b{21 * unit, 25 * unit};
        require(dual_world.conflict(track(dual_board, 1, 0, mid_a, mid_b)).has_value(),
                "secondary ETH_LINE_P must be blocked inside T1 internal 2kV creepage barrier on F.Cu");
        require(dual_world.conflict(track(dual_board, 2, 0, mid_a, mid_b)).has_value(),
                "primary ETH_PHY_P must be blocked inside T1 internal 2kV creepage barrier on F.Cu");
    }

    {
        World route_world(board);
        RunSetup setup;
        setup.search.pitch = search_pitch;
        const RunReport run = route_all(route_world, setup);
        require(run.complete(), "isolation bridge board must route completely: " + run.summary(board));
        const std::vector<Item> routed = route_world.routed();
        const CheckReport check = verify(board, routed);
        require(check.ok(), "isolation bridge board must pass verify cleanly: " + fault_summary(check));
        const auto bridge_it = std::find_if(board.fixed.begin(), board.fixed.end(), [](const Item& it) {
            return it.kind == ItemKind::keepout && it.owner == "ethernet_isolation_bridge_J1_T1_B.Cu";
        });
        require(bridge_it != board.fixed.end(), "B.Cu isolation bridge keepout must exist");
        const Box bridge_check = bridge_it->shape.bound();
        require(bridge_check.x0 == 25 * unit && bridge_check.x1 == 30 * unit &&
                bridge_check.y0 == 18 * unit && bridge_check.y1 == 32 * unit,
                "isolation bridge moat box must span the full facing corridor");
        for (const Item& it : routed) {
            if (it.net != 6) continue;
            const Box b = it.shape.bound();
            require(b.x1 <= bridge_check.x0 || b.x0 >= bridge_check.x1 || b.y1 <= bridge_check.y0 || b.y0 >= bridge_check.y1,
                    "routed PWR_5V copper must detour around the isolation bridge moat");
        }
    }

    {
        const int gnd = 0, pwr = 1, sig = 2;
        Board acute_board = make_six_layer_board(gnd, pwr);
        acute_board.nets = {{"GND", 1}, {"PWR", 1}, {"SIG_T", 0}};
        const Point p_a{5 * unit, 8 * unit};
        const Point p_b{15 * unit, 8 * unit};
        const Point p_v{10 * unit, 8 * unit};
        const Point p_u3{5 * unit, 10 * unit};
        const Point p_knee{5 * unit, 8130000};
        const Point p_near{9850000, 8110000};
        acute_board.fixed.push_back(rect_pad(sig, p_a, pad_half, pad_half, "U1.1", 0));
        acute_board.fixed.push_back(rect_pad(sig, p_b, pad_half, pad_half, "U2.1", 0));
        acute_board.fixed.push_back(rect_pad(sig, p_u3, pad_half, pad_half, "U3.1", 0));
        acute_board.fixed.push_back(rect_pad(gnd, {2 * unit, 2 * unit}, pad_half, pad_half, "J0.1", 0));
        acute_board.fixed.push_back(rect_pad(pwr, {2 * unit, 14 * unit}, pad_half, pad_half, "J0.2", 0));
        acute_board.validate();

        World acute_world(acute_board);
        acute_world.add(track(acute_board, sig, 0, p_a, p_b));
        acute_world.add(via(acute_board, sig, p_v));
        acute_world.add(track(acute_board, sig, 0, p_u3, p_knee));
        acute_world.add(track(acute_board, sig, 0, p_knee, p_near));
        RunSetup setup;
        setup.resume = true;
        setup.tidy = false;
        setup.search.pitch = search_pitch;
        const RunReport run = route_all(acute_world, setup);
        require(run.complete(), "interior-T acute guard test board must complete: " + run.summary(acute_board));
        const std::vector<Item> routed = acute_world.routed();
        const CheckReport check = verify(acute_board, routed);
        require(check.ok(), "interior-T acute guard test board must pass verify: " + fault_summary(check));
        for (const Item& it : routed) {
            if (it.kind != ItemKind::track || it.net != sig || it.first != 0 || it.shape.count < 2) continue;
            const Point q0 = it.shape.core[0], q1 = it.shape.core[1];
            if ((q0 == p_a && q1 == p_b) || (q0 == p_b && q1 == p_a)) continue;
            for (const auto [pt, other] : std::array<std::pair<Point, Point>, 2>{{{q0, q1}, {q1, q0}}}) {
                if (pt.y == p_a.y && pt.x > p_a.x && pt.x < p_b.x) {
                    const __int128 c_a = static_cast<__int128>(other.x - pt.x) * (p_a.y - pt.y) -
                                         static_cast<__int128>(other.y - pt.y) * (p_a.x - pt.x);
                    const __int128 d_a = static_cast<__int128>(other.x - pt.x) * (p_a.x - pt.x) +
                                         static_cast<__int128>(other.y - pt.y) * (p_a.y - pt.y);
                    const __int128 d_b = static_cast<__int128>(other.x - pt.x) * (p_b.x - pt.x) +
                                         static_cast<__int128>(other.y - pt.y) * (p_b.y - pt.y);
                    require(!(c_a != 0 && (d_a > 0 || d_b > 0)),
                            "close_butt_joints must not snap an endpoint onto a segment interior at an acute angle: (" +
                            std::to_string(q0.x) + "," + std::to_string(q0.y) + ")->(" +
                            std::to_string(q1.x) + "," + std::to_string(q1.y) + ")");
                }
            }
        }
    }

    {
        const std::string slit_pcb_text = R"((kicad_pcb
          (layers
            (0 "F.Cu" signal)
            (1 "In1.Cu" power)
            (2 "In2.Cu" signal)
            (3 "In3.Cu" signal)
            (4 "In4.Cu" power)
            (31 "B.Cu" signal)
            (44 "Edge.Cuts" user))
          (setup
            (stackup
              (layer "F.Cu" (thickness 0.035))
              (layer "dielectric 1" (thickness 0.1))
              (layer "In1.Cu" (thickness 0.0175))
              (layer "dielectric 2" (thickness 0.2))
              (layer "In2.Cu" (thickness 0.0175))
              (layer "dielectric 3" (thickness 0.2))
              (layer "In3.Cu" (thickness 0.0175))
              (layer "dielectric 4" (thickness 0.2))
              (layer "In4.Cu" (thickness 0.0175))
              (layer "dielectric 5" (thickness 0.1))
              (layer "B.Cu" (thickness 0.035))))
          (net 0 "")
          (net 1 "GND")
          (net 2 "ETH_LINE_P")
          (net 3 "ETH_LINE_N")
          (net 4 "MCT1")
          (net 5 "BS_COMMON")
          (net 6 "PWR_5V")
          (gr_rect (start 0 0) (end 60 50) (layer "Edge.Cuts"))
          (zone (net 1) (net_name "GND") (layers "In1.Cu" "In4.Cu") (priority 0)
            (connect_pads (clearance 0.2)) (min_thickness 0.2)
            (fill (thermal_gap 0.3) (thermal_bridge_width 0.3))
            (polygon (pts (xy 0.5 0.5) (xy 59.5 0.5) (xy 59.5 49.5) (xy 0.5 49.5))))
          (zone (net 0) (net_name "") (layers "In1.Cu" "In4.Cu") (name "ethernet_isolation_void_T1")
            (keepout (tracks allowed) (vias allowed) (pads allowed) (copperpour not_allowed) (footprints allowed))
            (polygon (pts (xy 14 19) (xy 26 19) (xy 26 31) (xy 14 31))))
          (zone (net 0) (net_name "") (layers "In2.Cu" "In3.Cu") (name "ethernet_isolation_keepout_T1_In2")
            (keepout (tracks not_allowed) (vias not_allowed) (pads allowed) (copperpour not_allowed) (footprints allowed))
            (polygon (pts (xy 15 20) (xy 25 20) (xy 25 30) (xy 15 30))))
          (zone (net 0) (net_name "") (layers "In1.Cu" "In4.Cu") (name "ethernet_isolation_void_J1")
            (keepout (tracks allowed) (vias allowed) (pads allowed) (copperpour not_allowed) (footprints allowed))
            (polygon (pts (xy 29 17) (xy 41 17) (xy 41 33) (xy 29 33))))
          (zone (net 0) (net_name "") (layers "In2.Cu" "In3.Cu") (name "ethernet_isolation_keepout_J1_In2")
            (keepout (tracks not_allowed) (vias not_allowed) (pads allowed) (copperpour not_allowed) (footprints allowed))
            (polygon (pts (xy 30 18) (xy 40 18) (xy 40 32) (xy 30 32))))
          (zone (net 0) (net_name "") (layers "In2.Cu") (name "ethernet_isolation_keepout_bridge_J1_T1_In2")
            (keepout (tracks not_allowed) (vias not_allowed) (pads allowed) (copperpour not_allowed) (footprints allowed))
            (polygon (pts (xy 25 18) (xy 30 18) (xy 30 32) (xy 25 32))))
          (footprint "Iso:Mag" (layer "F.Cu") (at 20 25)
            (property "Reference" "T1")
            (pad "1" smd rect (at 4 -1) (size 0.8 0.6) (layers "F.Cu" "F.Mask") (net 2 "ETH_LINE_P"))
            (pad "2" smd rect (at 4 1) (size 0.8 0.6) (layers "F.Cu" "F.Mask") (net 3 "ETH_LINE_N"))
            (pad "3" smd rect (at 4 -3) (size 0.8 0.6) (layers "F.Cu" "F.Mask") (net 4 "MCT1")))
          (footprint "Iso:Jack" (layer "F.Cu") (at 35 25)
            (property "Reference" "J1")
            (pad "1" smd rect (at -4 -1) (size 1.0 0.8) (layers "F.Cu" "F.Mask") (net 2 "ETH_LINE_P"))
            (pad "2" smd rect (at -4 1) (size 1.0 0.8) (layers "F.Cu" "F.Mask") (net 3 "ETH_LINE_N")))
          (footprint "R_0603" (layer "F.Cu") (at 27.5 21.5)
            (property "Reference" "R1")
            (pad "1" smd rect (at -0.8 0) (size 0.8 0.8) (layers "F.Cu" "F.Mask") (net 4 "MCT1"))
            (pad "2" smd rect (at 0.8 0) (size 0.8 0.8) (layers "F.Cu" "F.Mask") (net 5 "BS_COMMON")))
          (footprint "C_0603" (layer "F.Cu") (at 28.5 23.0)
            (property "Reference" "C2")
            (pad "1" smd rect (at -0.8 0) (size 0.8 0.8) (layers "F.Cu" "F.Mask") (net 5 "BS_COMMON"))
            (pad "2" smd rect (at 0.8 0) (size 0.8 0.8) (layers "F.Cu" "F.Mask") (net 1 "GND")))
          (footprint "R_0603" (layer "B.Cu") (at 29.5 27.0)
            (property "Reference" "U3")
            (pad "1" smd rect (at 0 0) (size 1.2 1.2) (layers "B.Cu" "B.Mask") (net 6 "PWR_5V")))
          (footprint "Conn" (layer "B.Cu") (at 46 25)
            (property "Reference" "U2")
            (pad "1" smd rect (at 0 0) (size 1.0 1.0) (layers "B.Cu" "B.Mask") (net 6 "PWR_5V")))
        ))";
        const Board slit_board = board_from_pcb(schgen::sexpr_loads(slit_pcb_text), schgen::parse_json_text(pro_text));
        require(slit_board.references.empty(), "board_from_pcb leaves board.references empty before state_references");
        const auto find_ko = [&](const std::string& owner) -> Box {
            const auto it = std::find_if(slit_board.fixed.begin(), slit_board.fixed.end(), [&](const Item& item) {
                return item.kind == ItemKind::keepout && item.owner == owner;
            });
            require(it != slit_board.fixed.end(), "missing expected bridge keepout " + owner);
            return it->shape.bound();
        };
        const Box f_box = find_ko("ethernet_isolation_bridge_J1_T1_F.Cu");
        const Box in2_box = find_ko("ethernet_isolation_bridge_J1_T1_In2.Cu");
        const Box in3_box = find_ko("ethernet_isolation_bridge_J1_T1_In3.Cu");
        const Box b_box = find_ko("ethernet_isolation_bridge_J1_T1_B.Cu");
        require(f_box.x0 == 25 * unit && f_box.x1 == 30 * unit && f_box.y0 == 18 * unit && f_box.y1 == 32 * unit,
                "F.Cu bridge corridor must not be shrunk by safety cap GND pad");
        require(in2_box.x0 == 25 * unit && in2_box.x1 == 30 * unit && in2_box.y0 == 18 * unit && in2_box.y1 == 32 * unit,
                "In2.Cu bridge corridor must keep full untrimmed X and Y span");
        require(in3_box.x0 == 25 * unit && in3_box.x1 == 30 * unit && in3_box.y0 == 18 * unit && in3_box.y1 == 32 * unit,
                "In3.Cu bridge corridor must keep full untrimmed X and Y span");
        require(b_box.x0 == 25 * unit && b_box.x1 == 30 * unit && b_box.y0 == 18 * unit && b_box.y1 < 32 * unit,
                "B.Cu bridge corridor must trim transversely in Y while keeping 100% of X span sealed");
        require(slit_board.iso_allows("ethernet_isolation_bridge_J1_T1_F.Cu", 0),
                "F.Cu bridge keepout must allow single-region plane net GND where safety cap pad resides");
        for (const std::string& owner : {"ethernet_isolation_bridge_J1_T1_In2.Cu",
                                         "ethernet_isolation_bridge_J1_T1_In3.Cu",
                                         "ethernet_isolation_bridge_J1_T1_B.Cu",
                                         "ethernet_isolation_keepout_bridge_J1_T1_In2"}) {
            require(!slit_board.iso_allows(owner, 0), owner + " must block GND where no bridge ref pad resides");
            require(!slit_board.iso_allows(owner, 5), owner + " must block PWR_5V");
        }
        const World slit_world(slit_board);
        const Point right_a{29 * unit, 23 * unit};
        const Point right_b{30 * unit, 23 * unit};
        require(slit_world.conflict(track(slit_board, 5, 2, right_a, right_b)).has_value(),
                "In2.Cu must block non-isolated PWR_5V trace along right corridor edge");
        require(slit_world.conflict(track(slit_board, 0, 2, right_a, right_b)).has_value(),
                "In2.Cu must block unrelated GND trace across bridge corridor");
        require(slit_world.conflict(track(slit_board, 0, 5, right_a, right_b)).has_value(),
                "B.Cu must block unrelated GND trace across bridge corridor");
        require(!slit_board.iso_allows("ethernet_isolation_keepout_bridge_J1_T1_In2", 1),
                "Emitted KiCad In2.Cu bridge keepout must never exempt isolated nets from KiCad DRC");
        require(slit_world.conflict(via(slit_board, 1, {27 * unit, 25 * unit})).has_value(),
                "Through-hole via on ETH_LINE_P must be blocked inside emitted In2.Cu bridge keepout");
    }
}

void crystal_quiet_zone_keepout_contracts() {
    using namespace fixture;
    const std::string pro_text = R"({
      "board": {"design_settings": {"rules": {"min_copper_edge_clearance": 0.3, "min_hole_clearance": 0.2, "min_hole_to_hole": 0.4, "min_track_width": 0.1}}},
      "net_settings": {"classes": [{"name": "Default", "track_width": 0.15, "clearance": 0.15, "via_diameter": 0.45, "via_drill": 0.3}]}
    })";
    const std::string pcb_unshielded = R"((kicad_pcb
      (layers
        (0 "F.Cu" signal)
        (1 "In1.Cu" signal)
        (2 "In2.Cu" power)
        (31 "B.Cu" signal)
        (44 "Edge.Cuts" user))
      (setup
        (stackup
          (layer "F.Cu" (thickness 0.035))
          (layer "dielectric 1" (thickness 0.1))
          (layer "In1.Cu" (thickness 0.0175))
          (layer "dielectric 2" (thickness 0.2))
          (layer "In2.Cu" (thickness 0.0175))
          (layer "dielectric 3" (thickness 0.1))
          (layer "B.Cu" (thickness 0.035))))
      (net 0 "")
      (net 1 "GND")
      (net 2 "XTAL_IN")
      (net 3 "XTAL_OUT")
      (net 4 "SIG_AGG")
      (gr_rect (start 0 0) (end 30 20) (layer "Edge.Cuts"))
      (zone (net 1) (net_name "GND") (layers "In2.Cu") (priority 0)
        (connect_pads (clearance 0.2)) (min_thickness 0.2)
        (fill (thermal_gap 0.3) (thermal_bridge_width 0.3))
        (polygon (pts (xy 0.5 0.5) (xy 29.5 0.5) (xy 29.5 19.5) (xy 0.5 19.5))))
      (footprint "Timing:Crystal_SMD_3225" (layer "F.Cu") (at 10 10)
        (tags "Crystals")
        (property "Reference" "Q99")
        (fp_rect (start -1.6 -1.25) (end 1.6 1.25) (layer "F.Fab"))
        (pad "1" smd rect (at -1.1 0.8) (size 0.9 0.8) (layers "F.Cu" "F.Mask") (net 2 "XTAL_IN"))
        (pad "2" smd rect (at 1.1 0.8) (size 0.9 0.8) (layers "F.Cu" "F.Mask") (net 1 "GND"))
        (pad "3" smd rect (at 1.1 -0.8) (size 0.9 0.8) (layers "F.Cu" "F.Mask") (net 3 "XTAL_OUT"))
        (pad "4" smd rect (at -1.1 -0.8) (size 0.9 0.8) (layers "F.Cu" "F.Mask") (net 1 "GND")))
      (footprint "Timing:Resonator_2Pin" (layer "B.Cu") (at 22 10)
        (descr "Ceramic Resonator SMD 2-pad")
        (property "Reference" "U88")
        (fp_rect (start -1.5 -1.0) (end 1.5 1.0) (layer "B.Fab"))
        (pad "1" smd rect (at -1.0 0) (size 0.8 1.2) (layers "B.Cu" "B.Mask") (net 2 "XTAL_IN"))
        (pad "2" smd rect (at 1.0 0) (size 0.8 1.2) (layers "B.Cu" "B.Mask") (net 3 "XTAL_OUT")))
    ))";
    const Board board = board_from_pcb(schgen::sexpr_loads(pcb_unshielded), schgen::parse_json_text(pro_text));
    const auto has_ko = [&](const std::string& owner) {
        return std::any_of(board.fixed.begin(), board.fixed.end(),
                           [&](const Item& it) { return it.kind == ItemKind::keepout && it.owner == owner; });
    };
    require(has_ko("crystal_body_keepout_Q99"), "F.Cu SMD crystal with Crystals tag must get same-face keepout regardless of refdes");
    require(has_ko("crystal_body_keepout_Q99_In1.Cu"), "crystal must get adjacent signal-layer keepout when In1.Cu is not a plane");
    require(board.iso_allows("crystal_body_keepout_Q99", 0), "crystal keepout must allow crystal GND pad net");
    require(board.iso_allows("crystal_body_keepout_Q99", 1), "crystal keepout must allow XTAL_IN");
    require(board.iso_allows("crystal_body_keepout_Q99", 2), "crystal keepout must allow XTAL_OUT");
    require(!board.iso_allows("crystal_body_keepout_Q99", 3), "crystal keepout must block unrelated SIG_AGG");
    require(board.iso_allows("crystal_body_keepout_Q99_In1.Cu", 1), "adjacent crystal keepout must allow XTAL_IN");
    require(!board.iso_allows("crystal_body_keepout_Q99_In1.Cu", 3), "adjacent crystal keepout must block unrelated SIG_AGG");
    require(has_ko("crystal_body_keepout_U88"), "B.Cu resonator with Resonator descr must get same-face keepout");
    require(!has_ko("crystal_body_keepout_U88_In2.Cu"), "resonator adjacent to plane In2.Cu must NOT get adjacent-layer keepout");
    require(board.iso_allows("crystal_body_keepout_U88", 1) && board.iso_allows("crystal_body_keepout_U88", 2),
            "resonator keepout must allow its own nets");
    require(!board.iso_allows("crystal_body_keepout_U88", 0) && !board.iso_allows("crystal_body_keepout_U88", 3),
            "resonator keepout must block unrelated GND and SIG_AGG");
    const World world(board);
    require(world.conflict(track(board, 3, 0, {9 * unit, 10 * unit}, {11 * unit, 10 * unit})).has_value(),
            "foreign SIG_AGG trace under crystal on F.Cu must conflict");
    require(world.conflict(track(board, 3, 1, {9 * unit, 10 * unit}, {11 * unit, 10 * unit})).has_value(),
            "foreign SIG_AGG trace under crystal on unshielded In1.Cu must conflict");
    require(!world.conflict(track(board, 1, 1, {9 * unit, 10 * unit}, {11 * unit, 10 * unit})).has_value(),
            "own XTAL_IN trace under crystal on In1.Cu must be permitted");

    const std::string pcb_shielded = R"((kicad_pcb
      (layers
        (0 "F.Cu" signal)
        (1 "In1.Cu" power)
        (2 "In2.Cu" signal)
        (31 "B.Cu" signal)
        (44 "Edge.Cuts" user))
      (net 0 "")
      (net 1 "GND")
      (net 2 "XTAL_IN")
      (net 3 "XTAL_OUT")
      (gr_rect (start 0 0) (end 30 20) (layer "Edge.Cuts"))
      (zone (net 1) (net_name "GND") (layers "In1.Cu") (priority 0)
        (connect_pads (clearance 0.2)) (min_thickness 0.2)
        (fill (thermal_gap 0.3) (thermal_bridge_width 0.3))
        (polygon (pts (xy 0.5 0.5) (xy 29.5 0.5) (xy 29.5 19.5) (xy 0.5 19.5))))
      (footprint "Timing:Crystal_SMD_3225" (layer "F.Cu") (at 10 10)
        (tags "Crystals")
        (property "Reference" "Q99")
        (pad "1" smd rect (at -1.1 0) (size 0.9 0.8) (layers "F.Cu" "F.Mask") (net 2 "XTAL_IN"))
        (pad "2" smd rect (at 1.1 0) (size 0.9 0.8) (layers "F.Cu" "F.Mask") (net 3 "XTAL_OUT")))
    ))";
    const Board shielded = board_from_pcb(schgen::sexpr_loads(pcb_shielded), schgen::parse_json_text(pro_text));
    const auto has_shielded_ko = [&](const std::string& owner) {
        return std::any_of(shielded.fixed.begin(), shielded.fixed.end(),
                           [&](const Item& it) { return it.kind == ItemKind::keepout && it.owner == owner; });
    };
    require(has_shielded_ko("crystal_body_keepout_Q99"), "shielded crystal must still get same-face keepout");
    require(!has_shielded_ko("crystal_body_keepout_Q99_In1.Cu"), "crystal shielded by GND plane on In1.Cu must NOT get In1.Cu keepout");
}

void diff_pair_via_symmetry_and_scorecard_json_contracts() {
    using namespace fixture;
    const int gnd = 0, dp_p = 1, dp_n = 2;
    const std::size_t rear = four_layers - 1;
    Board board;
    board.outline = {0, 0, board_w, board_h};
    board.rules.layers = {
        {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, core_gap},
        {"In1.Cu", LayerKind::plane, gnd, {{gnd, {{0, 0}, {board_w, 0}, {board_w, board_h}, {0, board_h}}, 0, clearance, track_width, 0}}, {}, inner_copper, core_gap},
        {"In2.Cu", LayerKind::plane, gnd, {{gnd, {{0, 0}, {board_w, 0}, {board_w, board_h}, {0, board_h}}, 0, clearance, track_width, 0}}, {}, inner_copper, core_gap},
        {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, 0},
    };
    board.rules.classes = {
        {"Default", track_width, clearance, 0},
        {"DIFF", pair_width, clearance, 0, pair_width, pair_gap},
    };
    board.rules.vias = {{"through", via_pad, via_drill, 0, rear}};
    board.rules.edge_clearance = edge_clear;
    board.rules.hole_clearance = hole_clear;
    board.rules.hole_spacing = hole_space;
    board.rules.least_track = least_track;
    board.rules.pad_vias = true;
    board.references = {gnd};
    board.nets = {{"GND", 0}, {"DP_P", 1}, {"DP_N", 1}};
    board.pairs.insert({dp_p, dp_n});

    const Point p_src{4 * unit, 6 * unit}, p_dst{20 * unit, 6 * unit};
    const Point n_src{4 * unit, 7 * unit}, n_dst{20 * unit, 7 * unit};
    board.fixed.push_back(rect_pad(dp_p, p_src, pad_half, pad_half, "U1.1", 0));
    board.fixed.push_back(rect_pad(dp_p, p_dst, pad_half, pad_half, "J1.1", 0));
    board.fixed.push_back(rect_pad(dp_n, n_src, pad_half, pad_half, "U1.2", 0));
    board.fixed.push_back(rect_pad(dp_n, n_dst, pad_half, pad_half, "J1.2", 0));
    board.validate();

    const Point p_v1{8 * unit, 6 * unit}, p_v2{14 * unit, 6 * unit};
    const Point n_v1{8 * unit, 7 * unit}, n_v2{14 * unit, 7 * unit};
    const std::vector<Item> sym_copper{
        track(board, dp_p, 0, p_src, p_v1), via(board, dp_p, p_v1),
        track(board, dp_p, rear, p_v1, p_v2), via(board, dp_p, p_v2), track(board, dp_p, 0, p_v2, p_dst),
        track(board, dp_n, 0, n_src, n_v1), via(board, dp_n, n_v1),
        track(board, dp_n, rear, n_v1, n_v2), via(board, dp_n, n_v2), track(board, dp_n, 0, n_v2, n_dst),
    };
    const CheckReport sym_check = verify(board, sym_copper);
    require(sym_check.ok(), "symmetric diff pair transitions must pass verify: " + fault_summary(sym_check));
    require(sym_check.pair_asymmetry.empty(), "symmetric P/N vias within 2.5 mm must report zero pair_asymmetry");
    const schgen::JsonNode sym_json = schgen::parse_json_text(scorecard_json(sym_check));
    const schgen::JsonNode* sym_rules = schgen::object_field(sym_json, "rules");
    require(sym_rules != nullptr, "scorecard_json must include rules object");
    require(schgen::object_field(sym_json, "pass")->bool_value, "scorecard pass must be true on clean board");
    require(schgen::object_field(sym_json, "faults")->number_value == 0, "scorecard faults must be 0 on clean board");
    const schgen::JsonNode* sym_rule = schgen::object_field(*sym_rules, "pair_via_symmetry");
    require(sym_rule != nullptr && schgen::object_field(*sym_rule, "status")->string_value == "PASS" &&
            schgen::object_field(*sym_rule, "count")->number_value == 0,
            "pair_via_symmetry rule must be PASS with count 0 for symmetric vias");

    const std::vector<Item> mismatch_copper{
        track(board, dp_p, 0, p_src, p_v1), via(board, dp_p, p_v1),
        track(board, dp_p, rear, p_v1, p_v2), via(board, dp_p, p_v2), track(board, dp_p, 0, p_v2, p_dst),
        track(board, dp_n, 0, n_src, n_dst),
    };
    const CheckReport mismatch_check = verify(board, mismatch_copper);
    require(mismatch_check.ok(), "mismatched via count is advisory and must keep CheckReport::ok() true");
    require(mismatch_check.pair_asymmetry.size() == 1, "mismatched via counts must flag pair_asymmetry");
    require(mismatch_check.summary().find("pair via asymmetry:") != std::string::npos,
            "CheckReport::summary() must print pair via asymmetry section when non-empty");
    const schgen::JsonNode mismatch_json = schgen::parse_json_text(scorecard_json(mismatch_check));
    const schgen::JsonNode* mismatch_rule = schgen::object_field(*schgen::object_field(mismatch_json, "rules"), "pair_via_symmetry");
    require(mismatch_rule != nullptr && schgen::object_field(*mismatch_rule, "status")->string_value == "WARN" &&
            schgen::object_field(*mismatch_rule, "count")->number_value == 1,
            "pair_via_symmetry must emit WARN with count 1 on mismatched via counts");

    const Point n_v2_far{17500000, 7 * unit};
    const std::vector<Item> asym_copper{
        track(board, dp_p, 0, p_src, p_v1), via(board, dp_p, p_v1),
        track(board, dp_p, rear, p_v1, p_v2), via(board, dp_p, p_v2), track(board, dp_p, 0, p_v2, p_dst),
        track(board, dp_n, 0, n_src, n_v1), via(board, dp_n, n_v1),
        track(board, dp_n, rear, n_v1, n_v2_far), via(board, dp_n, n_v2_far), track(board, dp_n, 0, n_v2_far, n_dst),
    };
    const CheckReport asym_check = verify(board, asym_copper);
    require(asym_check.pair_asymmetry.size() == 2,
            "vias separated by > 2.5 mm must flag both unpaired transition vias");
    const schgen::JsonNode asym_json = schgen::parse_json_text(scorecard_json(asym_check));
    const schgen::JsonNode* asym_rule = schgen::object_field(*schgen::object_field(asym_json, "rules"), "pair_via_symmetry");
    require(asym_rule != nullptr && schgen::object_field(*asym_rule, "status")->string_value == "WARN" &&
            schgen::object_field(*asym_rule, "count")->number_value == 2,
            "pair_via_symmetry must emit WARN with count 2 when both unpaired vias exceed 2.5 mm");

    Board fail_board = board;
    fail_board.rules.pad_vias = false;
    const CheckReport fail_check = verify(fail_board, {via(fail_board, dp_p, p_src)});
    require(!fail_check.ok(), "open + uncapped via-in-pad must fail verify");
    const schgen::JsonNode fail_json = schgen::parse_json_text(scorecard_json(fail_check));
    const schgen::JsonNode* fail_rules = schgen::object_field(fail_json, "rules");
    require(!schgen::object_field(fail_json, "pass")->bool_value && schgen::object_field(fail_json, "faults")->number_value >= 3,
            "scorecard pass must be false and faults >= 3 on open + via-in-pad failure");
    require(schgen::object_field(*schgen::object_field(*fail_rules, "opens"), "status")->string_value == "FAIL",
            "opens rule must emit FAIL when open nets exist");
    require(schgen::object_field(*schgen::object_field(*fail_rules, "via_in_pad"), "status")->string_value == "FAIL",
            "via_in_pad rule must emit FAIL when uncapped pad vias exist");
}

void local_plane_lean_tree_pruning_contracts() {
    using namespace fixture;
    constexpr Nm wide_w = 60 * unit;
    constexpr Nm wide_h = 40 * unit;
    constexpr std::size_t cols = 13;
    constexpr std::size_t rows = 8;
    constexpr Nm grid_x0 = 4 * unit;
    constexpr Nm grid_y0 = 4 * unit;
    constexpr Nm grid_dx = 4 * unit;
    constexpr Nm grid_dy = 4 * unit;
    constexpr Nm island_cx = 28 * unit;
    constexpr Nm island_cy = 20 * unit;
    constexpr Nm island_half = 2 * unit;
    constexpr Nm sig_y_a = 18 * unit;
    constexpr Nm sig_y_b = 18500000;
    constexpr Nm sig_x0 = 24 * unit;
    constexpr Nm sig_x1 = 36 * unit;
    constexpr Nm ch_wall_x = 30 * unit;
    constexpr Nm ch_gap = 6 * unit / 10;

    const int gnd = 0, sig_a = 1, sig_b = 2;
    Board board = make_six_layer_board(gnd, no_net);
    board.outline = {0, 0, wide_w, wide_h};
    board.rules.layers[pwr_layer].kind = LayerKind::signal;
    board.rules.layers[pwr_layer].plane_net = no_net;
    board.nets = {{"GND", 1}, {"SIG_A", 0}, {"SIG_B", 0}};
    board.fixed.push_back({ItemKind::keepout, no_net, 1, bot_layer - 1,
                           rectangle({island_cx - island_half, island_cy - island_half, island_cx + island_half, island_cy + island_half}),
                           0, "LEAN_VIA_BLOCK", 0});
    board.fixed.push_back(rect_pad(gnd, {island_cx, island_cy}, pad_half, pad_half, "U_OPEN.1", 0));

    std::size_t gnd_idx = 1;
    for (std::size_t r = 0; r < rows; ++r) {
        for (std::size_t c = 0; c < cols; ++c) {
            const Point p{grid_x0 + static_cast<Nm>(c) * grid_dx, grid_y0 + static_cast<Nm>(r) * grid_dy};
            if (std::abs(p.x - island_cx) <= island_half + unit && std::abs(p.y - island_cy) <= island_half + unit) continue;
            board.fixed.push_back(rect_pad(gnd, p, pad_half, pad_half, "UG." + std::to_string(gnd_idx++), 0));
        }
    }
    board.fixed.push_back(rect_pad(gnd, {island_cx + island_half + unit, island_cy}, pad_half, pad_half, "U_NEAR.1", 0));
    require(gnd_idx > static_cast<std::size_t>(constants::plane_lean_max_targets.value),
            "test board must have more than plane_lean_max_targets GND pads to exercise pruning");

    board.fixed.push_back(rect_pad(sig_a, {sig_x0, sig_y_a}, pad_half, pad_half, "UA.1", 0));
    board.fixed.push_back(rect_pad(sig_a, {sig_x1, sig_y_b}, pad_half, pad_half, "UA.2", 0));
    board.fixed.push_back(rect_pad(sig_b, {sig_x0, sig_y_b}, pad_half, pad_half, "UB.1", 0));
    board.fixed.push_back(rect_pad(sig_b, {sig_x1, sig_y_a}, pad_half, pad_half, "UB.2", 0));
    for (Nm y = edge_clear + pad_half; y <= wide_h - edge_clear - pad_half; y += wall_step) {
        if (std::abs(y - sig_y_a) <= ch_gap || std::abs(y - (sig_y_a + sig_y_b) / 2) <= ch_gap) continue;
        board.fixed.push_back(rect_pad(no_net, {ch_wall_x, y}, pad_half, pad_half, "W." + std::to_string(y / wall_step), 0));
    }

    board.validate();
    World world(board);
    RunSetup setup;
    setup.search.pitch = search_pitch;
    const RunReport run = route_all(world, setup);
    require(run.joined == run.links,
            "large GND lean-pruning board + 2-net contested channel must route completely: " +
            std::to_string(run.joined) + "/" + std::to_string(run.links));
    const CheckReport check = verify(board, world.routed());
    require(fault_summary(check).empty(),
            "large GND lean-pruning board must pass route-check cleanly: " + fault_summary(check));
}

void negotiation_ping_pong_cycle_breaker_contracts() {
    using namespace fixture;
    constexpr std::size_t corridor_nets = 3;
    constexpr Nm top_y = 6 * unit;
    constexpr Nm mid_y = 7 * unit;
    constexpr Nm bot_y = 8 * unit;
    constexpr Nm left_x = 5 * unit;
    constexpr Nm right_x = 19 * unit;
    constexpr Nm inner_left_x = 8 * unit;
    constexpr Nm inner_right_x = 16 * unit;
    constexpr Nm slot_gap = 350000;

    Board board;
    board.outline = {0, 0, board_w, board_h};
    board.rules.layers = {
        {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, core_gap},
        {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, 0},
    };
    board.rules.classes = {
        {"Default", track_width, clearance, 0, 0, 0, {1, 1}},
        {"TOP_ONLY", track_width, clearance, 0, 0, 0, {1, 0}},
    };
    board.rules.vias = {{"through", via_pad, via_drill, 0, 1}};
    board.rules.edge_clearance = edge_clear;
    board.rules.hole_clearance = hole_clear;
    board.rules.hole_spacing = hole_space;
    board.rules.least_track = least_track;
    board.rules.pad_vias = true;
    board.nets = {{"NET_1", 1}, {"NET_2", 1}, {"NET_3", 0}};

    board.fixed.push_back(rect_pad(0, {inner_left_x, top_y}, pad_half, pad_half, "U1.1", 0));
    board.fixed.push_back(rect_pad(0, {inner_right_x, bot_y}, pad_half, pad_half, "U1.2", 0));
    board.fixed.push_back(rect_pad(1, {inner_left_x, bot_y}, pad_half, pad_half, "U2.1", 0));
    board.fixed.push_back(rect_pad(1, {inner_right_x, top_y}, pad_half, pad_half, "U2.2", 0));
    board.fixed.push_back(rect_pad(2, {left_x, mid_y}, pad_half, pad_half, "U3.1", 0));
    board.fixed.push_back(rect_pad(2, {right_x, mid_y}, pad_half, pad_half, "U3.2", 0));

    for (Nm y = edge_clear + pad_half; y <= board_h - edge_clear - pad_half; y += wall_step) {
        if (std::abs(y - top_y) <= slot_gap || std::abs(y - mid_y) <= slot_gap || std::abs(y - bot_y) <= slot_gap) continue;
        board.fixed.push_back(rect_pad(no_net, {wall_x, y}, pad_half, pad_half, "WL." + std::to_string(y / wall_step), 0));
    }

    board.validate();
    World world(board);
    RunSetup setup;
    setup.search.pitch = search_pitch;
    const RunReport run = route_all(world, setup);
    require(run.joined == corridor_nets && run.links == corridor_nets,
            "tight 3-net contested corridor must connect all 3 nets: " +
            std::to_string(run.joined) + "/" + std::to_string(run.links));
    const CheckReport check = verify(board, world.routed());
    require(fault_summary(check).empty(),
            "tight 3-net contested corridor must pass route-check cleanly: " + fault_summary(check));
}

void negotiable_planned_power_rail_frees_trapped_signal_contracts() {
    using namespace fixture;
    const std::string pcb_text = R"((kicad_pcb
	(version 20241229)
	(layers
		(0 "F.Cu" signal)
		(1 "In1.Cu" power)
		(2 "In2.Cu" signal)
		(31 "B.Cu" signal)
		(44 "Edge.Cuts" user)
	)
	(setup
		(stackup
			(layer "F.Cu" (thickness 0.035))
			(layer "dielectric 1" (thickness 0.1))
			(layer "In1.Cu" (thickness 0.0175))
			(layer "dielectric 2" (thickness 0.2))
			(layer "In2.Cu" (thickness 0.0175))
			(layer "dielectric 3" (thickness 0.1))
			(layer "B.Cu" (thickness 0.035))
		)
	)
	(net 0 "")
	(net 1 "GND")
	(net 2 "RAIL_PWR")
	(net 3 "SIG_NODE")
	(gr_rect (start 0 0) (end 30 22) (layer "Edge.Cuts"))
	(zone (net 1) (net_name "GND") (layer "In1.Cu") (priority 0)
		(connect_pads (clearance 0.2)) (min_thickness 0.2)
		(fill (thermal_gap 0.3) (thermal_bridge_width 0.3))
		(polygon (pts (xy 0.5 0.5) (xy 29.5 0.5) (xy 29.5 21.5) (xy 0.5 21.5)))
	)
	(footprint "Test:Pad" (layer "F.Cu") (at 9 8)
		(property "Reference" "U1")
		(pad "1" smd rect (at 0 0) (size 0.8 0.8) (layers "F.Cu" "F.Mask") (net 2 "RAIL_PWR"))
	)
	(footprint "Test:Pad" (layer "F.Cu") (at 15 8)
		(property "Reference" "U2")
		(pad "1" smd rect (at 0 0) (size 0.8 0.8) (layers "F.Cu" "F.Mask") (net 2 "RAIL_PWR"))
	)
	(footprint "Test:Wall" (layer "F.Cu") (at 12 8)
		(property "Reference" "J1")
		(pad "1" smd rect (at -1.5 0) (size 1.6 0.8) (layers "F.Cu" "F.Mask") (net 0 ""))
		(pad "2" smd rect (at 0 0) (size 1.6 0.8) (layers "F.Cu" "F.Mask") (net 0 ""))
		(pad "3" smd rect (at 1.5 0) (size 1.6 0.8) (layers "F.Cu" "F.Mask") (net 0 ""))
	)
	(footprint "Test:Pad" (layer "F.Cu") (at 12 10)
		(property "Reference" "U3")
		(pad "1" smd rect (at 0 0) (size 0.6 0.6) (layers "F.Cu" "F.Mask") (net 3 "SIG_NODE"))
	)
	(footprint "Test:Pad" (layer "F.Cu") (at 20 10)
		(property "Reference" "U4")
		(pad "1" smd rect (at 0 0) (size 0.6 0.6) (layers "F.Cu" "F.Mask") (net 3 "SIG_NODE"))
	)
	(footprint "Test:Pad" (layer "F.Cu") (at 4 4)
		(property "Reference" "U5")
		(pad "1" smd rect (at 0 0) (size 0.8 0.8) (layers "F.Cu" "F.Mask") (net 1 "GND"))
	)
	(footprint "Test:Pad" (layer "F.Cu") (at 26 4)
		(property "Reference" "U6")
		(pad "1" smd rect (at 0 0) (size 0.8 0.8) (layers "F.Cu" "F.Mask") (net 1 "GND"))
	)
	(segment
		(start 9.000000 8.000000)
		(end 9.000000 12.000000)
		(width 0.500000)
		(layer "F.Cu")
		(net 2)
		(uuid "5c68656e-726f-4575-b000-000000000001")
	)
	(segment
		(start 9.000000 12.000000)
		(end 15.000000 12.000000)
		(width 0.500000)
		(layer "F.Cu")
		(net 2)
		(uuid "5c68656e-726f-4575-b000-000000000002")
	)
	(segment
		(start 15.000000 12.000000)
		(end 15.000000 8.000000)
		(width 0.500000)
		(layer "F.Cu")
		(net 2)
		(uuid "5c68656e-726f-4575-b000-000000000003")
	)
))";
    const std::string pro_text = R"({
      "board": {"design_settings": {"rules": {"min_copper_edge_clearance": 0.3, "min_hole_clearance": 0.2, "min_hole_to_hole": 0.4, "min_track_width": 0.1}}},
      "net_settings": {"classes": [{"name": "Default", "track_width": 0.15, "clearance": 0.15, "via_diameter": 0.45, "via_drill": 0.3}]}
    })";
    const schgen::JsonNode project = schgen::parse_json_text(pro_text);
    RunSetup setup;
    setup.search.pitch = search_pitch;
    setup.orders = 1;
    setup.references = {"GND"};
    setup.net_layers["SIG_NODE"] = {"F.Cu"};
    setup.pin_current["U1.1"] = 1.0;
    setup.pin_current["U2.1"] = -1.0;

    const RoutedBoard routed = route_board(pcb_text, project, setup);
    require(routed.complete && routed.open == 0 && routed.faults == 0,
            "negotiable planned power rail must allow boxed-in signal to route cleanly: " + routed.left + "\n" + routed.report);

    const std::string planned_prefix = std::string(copper_identity) + planned_family + "-";
    require(routed.board_text.find(planned_prefix) == std::string::npos,
            "promoted planned_family segments must be stripped from output PCB to prevent duplicates");

    Board check_board = board_from_pcb(schgen::sexpr_loads(routed.board_text), project);
    keep_to_layers(check_board, setup);
    state_currents(check_board, setup.pin_current);
    state_references(check_board, setup.references);
    const CheckReport report = verify(check_board, {});
    require(report.opens.empty() && report.ok() && report.starved.empty(),
            "output PCB must have zero opens, zero faults, and full ampacity for both rail and signal");
}

void pair_breakout_via_symmetry_and_acute_stub_exit_contracts() {
    using namespace fixture;
    {
        const int gnd = 0, dp_p = 1, dp_n = 2;
        const std::size_t rear = four_layers - 1;
        Board board;
        board.outline = {0, 0, board_w, board_h};
        board.rules.layers = {
            {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, core_gap},
            {"In1.Cu", LayerKind::plane, gnd, {{gnd, {{0, 0}, {board_w, 0}, {board_w, board_h}, {0, board_h}}, 0, clearance, track_width, 0}}, {}, inner_copper, core_gap},
            {"In2.Cu", LayerKind::plane, gnd, {{gnd, {{0, 0}, {board_w, 0}, {board_w, board_h}, {0, board_h}}, 0, clearance, track_width, 0}}, {}, inner_copper, core_gap},
            {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, 0},
        };
        board.rules.classes = {
            {"Default", track_width, clearance, 0},
            {"DIFF", pair_width, clearance, 0, pair_width, pair_gap},
        };
        board.rules.vias = {{"through", via_pad, via_drill, 0, rear}};
        board.rules.edge_clearance = edge_clear;
        board.rules.hole_clearance = hole_clear;
        board.rules.hole_spacing = hole_space;
        board.rules.least_track = least_track;
        board.rules.pad_vias = true;
        board.references = {gnd};
        board.nets = {{"GND", 0}, {"DP_P", 1}, {"DP_N", 1}};
        board.pairs.insert({dp_p, dp_n});
        board.pair_skew["DP_P"] = pair_skew;
        board.pair_skew["DP_N"] = pair_skew;

        const std::size_t near_p = board.fixed.size();
        board.fixed.push_back(rect_pad(dp_p, {4 * unit, 6 * unit}, pad_half, pad_half, "U1.1", 0));
        const std::size_t near_n = board.fixed.size();
        board.fixed.push_back(rect_pad(dp_n, {4 * unit, 7 * unit}, pad_half, pad_half, "U1.2", 0));
        const std::size_t far_p = board.fixed.size();
        board.fixed.push_back(rect_pad(dp_p, {20 * unit, 6 * unit}, pad_half, pad_half, "J1.1", 0));
        const std::size_t far_n = board.fixed.size();
        board.fixed.push_back(rect_pad(dp_n, {20 * unit, 65 * unit / 10}, pad_half, pad_half, "J1.2", 0));

        board.fixed.push_back({ItemKind::pad, no_net, 0, 0, rectangle({46 * unit / 10, 52 * unit / 10, 74 * unit / 10, 57 * unit / 10}), 0, "W1"});
        board.fixed.push_back({ItemKind::pad, no_net, 0, 0, rectangle({46 * unit / 10, 625 * unit / 100, 74 * unit / 10, 90 * unit / 10}), 0, "W2"});
        board.validate();

        World world(board);
        SearchSetup setup;
        setup.pitch = search_pitch;
        PairEnds ends;
        ends.near_first = {near_p};
        ends.near_second = {near_n};
        ends.far_first = {far_p};
        ends.far_second = {far_n};
        const PairResult res = route_pair(world, setup, dp_p, dp_n, ends);
        require(res.coupled, "constrained same-layer diff pair must couple: " + res.why);
        std::size_t vias_p = 0, vias_n = 0;
        const std::vector<Item> routed = world.routed();
        for (const Item& item : routed) {
            if (item.kind != ItemKind::via) continue;
            if (item.net == dp_p) ++vias_p;
            else if (item.net == dp_n) ++vias_n;
        }
        require(vias_p == 0 && vias_n == 0,
                "reverse-order breakout retry must keep both legs planar with 0 vias each, got P=" + std::to_string(vias_p) + " N=" + std::to_string(vias_n));
        const CheckReport check = verify(board, routed);
        require(check.ok(), "planar diff pair breakout must pass verify: " + fault_summary(check));
        require(check.pair_asymmetry.empty(), "planar diff pair breakout must report empty pair_asymmetry");
    }
    {
        const int sig = 0;
        Board board;
        board.outline = {0, 0, board_w, board_h};
        board.rules.layers = {
            {"F.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, core_gap},
            {"B.Cu", LayerKind::signal, no_net, {}, {}, outer_copper, 0},
        };
        board.rules.classes = {{"Default", track_width, clearance, 0}};
        board.rules.vias = {{"through", via_pad, via_drill, 0, 1}};
        board.rules.edge_clearance = edge_clear;
        board.rules.hole_clearance = hole_clear;
        board.rules.hole_spacing = hole_space;
        board.rules.least_track = least_track;
        board.nets = {{"SIG", 0}};

        const Point stub_start{6 * unit, 6 * unit};
        const Point stub_tip{8 * unit, 6 * unit};
        const std::size_t pad_a = board.fixed.size();
        board.fixed.push_back(rect_pad(sig, stub_start, pad_half, pad_half, "U1.1", 0));
        const std::size_t pad_b = board.fixed.size();
        board.fixed.push_back(rect_pad(sig, {6 * unit, 3 * unit}, pad_half, pad_half, "U2.1", 0));

        board.fixed.push_back({ItemKind::pad, no_net, 0, 1, rectangle({5 * unit, 5 * unit, 784 * unit / 100, 58 * unit / 10}), 0, "W1"});
        board.fixed.push_back({ItemKind::pad, no_net, 0, 1, rectangle({5 * unit, 62 * unit / 10, 784 * unit / 100, 7 * unit}), 0, "W2"});
        board.fixed.push_back({ItemKind::pad, no_net, 0, 1, rectangle({5 * unit, 5 * unit, 56 * unit / 10, 7 * unit}), 0, "W3"});
        board.validate();

        World world(board);
        const std::size_t stub_id = world.add(track(board, sig, 0, stub_start, stub_tip));
        SearchSetup setup;
        setup.pitch = search_pitch;
        const SearchResult res = find_path(world, setup, sig, {pad_a, stub_id}, {pad_b});
        require(res.path.has_value() && !res.path->items.empty(), "find_path from east-pointing stub tip to NW target must succeed");
        const Item* first_track = nullptr;
        for (const Item& item : res.path->items) {
            if (item.kind == ItemKind::track && item.shape.count >= 2 && item.shape.core[0] != item.shape.core[1]) {
                first_track = &item;
                break;
            }
        }
        require(first_track != nullptr, "path leaving stub tip must start with a track segment");
        require(first_track->shape.core[0] == stub_tip,
                "first segment must depart from stub tip, got (" +
                    std::to_string(schgen::layout::to_mm(first_track->shape.core[0].x)) + "," +
                    std::to_string(schgen::layout::to_mm(first_track->shape.core[0].y)) + ")->(" +
                    std::to_string(schgen::layout::to_mm(first_track->shape.core[1].x)) + "," +
                    std::to_string(schgen::layout::to_mm(first_track->shape.core[1].y)) + ")");
        const __int128 stub_dx = static_cast<__int128>(stub_tip.x) - stub_start.x;
        const __int128 stub_dy = static_cast<__int128>(stub_tip.y) - stub_start.y;
        const __int128 step_dx = static_cast<__int128>(first_track->shape.core[1].x) - first_track->shape.core[0].x;
        const __int128 step_dy = static_cast<__int128>(first_track->shape.core[1].y) - first_track->shape.core[0].y;
        require(step_dx * stub_dx + step_dy * stub_dy >= 0,
                "first segment leaving east-pointing stub tip toward NW target must make >= 90 deg turn, not an acute foldback");
    }
}

void off_plane_heavy_lean_rebridges_narrow_inner_cluster_contracts() {
    using namespace fixture;
    constexpr Nm test_w = 32 * unit;
    constexpr Nm test_h = 20 * unit;
    constexpr Nm pour_x1 = 12 * unit;
    constexpr Nm lean_pad_half = 85 * unit / 100;
    const int gnd = 0, pwr = 1;
    Board board = make_six_layer_board(gnd, pwr);
    board.outline = {0, 0, test_w, test_h};
    board.rules.layers[0].copper = outer_copper;
    board.rules.layers[2].copper = 15200;
    board.rules.layers[bot_layer].copper = outer_copper;
    board.rules.layers[pwr_layer].regions = {
        Region{pwr, {{guard_inset, guard_inset}, {pour_x1, guard_inset}, {pour_x1, test_h - guard_inset}, {guard_inset, test_h - guard_inset}}, 1, power_clear, power_width}
    };
    board.nets = {{"GND", 1}, {"PWR_3V3", 1, false, {1, 1, 1, 1, 1, 1}, 0, true}};

    board.fixed.push_back(rect_pad(pwr, {6 * unit, 10 * unit}, pad_half, pad_half, "U1.1", 0));
    board.fixed.push_back(rect_pad(pwr, {26 * unit, 6 * unit}, r0402_pad_w / 2, r0402_pad_h / 2, "C1.1", 0));
    board.fixed.push_back({ItemKind::pad, pwr, 0, bot_layer, rectangle({24 * unit - lean_pad_half, 10 * unit - lean_pad_half, 24 * unit + lean_pad_half, 10 * unit + lean_pad_half}), via_drill, "J1.1"});
    board.fixed.push_back({ItemKind::keepout, no_net, 0, bot_layer, rectangle({19 * unit, 7 * unit, 225 * unit / 10, 15 * unit}), 0, "west_wall"});
    board.fixed.push_back({ItemKind::keepout, no_net, bot_layer, bot_layer, rectangle({115 * unit / 10, 4 * unit, 14 * unit, 10 * unit}), 0, "bcu_block"});

    board.pin_current["U1.1"] = 0.5;
    board.pin_current["J1.1"] = -0.5;
    board.validate();

    World world(board);
    const Point u1_pt{6 * unit, 10 * unit};
    world.add(via(board, pwr, u1_pt));

    const Point c1_pt{26 * unit, 6 * unit};
    const Point v_east{25 * unit, 6 * unit};
    const Point v_mid{15 * unit, 6 * unit};
    const Point v_step{13 * unit, 6 * unit};
    const Point v_west{10 * unit, 6 * unit};
    world.add(track(board, pwr, 0, c1_pt, v_east));
    world.add(via(board, pwr, v_east));
    world.add(track(board, pwr, bot_layer, v_east, v_mid));
    world.add(via(board, pwr, v_mid));
    world.add(track(board, pwr, 2, v_mid, v_step));
    world.add(track(board, pwr, 2, v_step, v_west));
    world.add(via(board, pwr, v_west));

    RunSetup setup;
    setup.search.pitch = search_pitch;
    setup.resume = true;
    setup.passes = 2;
    const RunReport run = route_all(world, setup);
    require(run.complete(), "off-plane 0.5 A pin leaning onto 0.4 mm inner-layer cluster must complete: " + run.summary(board));
    const std::vector<Item> routed = world.routed();
    const CheckReport check = verify(board, routed);
    require(check.ok(), "off-plane 0.5 A pin rebridged cluster must pass route-check cleanly: " + fault_summary(check));
    for (const Item& it : routed) {
        if (it.net == pwr && it.kind == ItemKind::track && it.first == 2) {
            const Nm need = carry_width(board, it, 0.5);
            require(2 * it.shape.radius >= need, "no starved 0.4 mm In2.Cu bottleneck may remain after rebridge");
        }
    }
}

}

int main() {
    try {
        df40_pitch_escape();
        kelvin_sense_multi_via_tally();
        bulk_plane_and_pour_guard();
        heavy_off_plane_branch_ampacity();
        coupled_diff_pair_and_return_vias();
        multihop_ripup_cascade();
        outer_isolation_keepout_and_taller_meander();
        pour_holds_and_no_duplicate_vias();
        multi_terminal_diff_pair_and_dangling_pruner();
        spatial_congestion_and_weighted_global_plan();
        bound_return_via_and_crosstalk();
        zero_straddle_via_law();
        octilinear_via_center_snap();
        prune_overhang_stacked_and_acute_bends();
        diff_pair_stub_yield_no_short_hop();
        flat_spine_arena_equivalence_and_multilayer();
        parallel_multilayer_power_split_and_stitch();
        bus_skew_3w_meander_and_interpair();
        butt_joint_closure_and_clean_corners();
        micro_triangle_collapse_and_anchored_acute_heal();
        truthful_plane_net_least_width_summary();
        pour_guard_progressive_dinic_and_cache_equivalence();
        wide_track_overlapping_cluster_cleanup();
        snap_via_center_and_heal_acute_preservation();
        narrow_pad_vip_inset_plane_drop();
        redundant_pair_bridge_chiral_zero_via();
        power_cluster_same_face_cap_bridge();
        power_plane_weighted_voronoi_and_stranded_relief();
        return_via_stitching_pad_transition_and_uncoupled_hs();
        multi_span_pair_cumulative_skew_match();
        closer_fastpath_and_world_grid_equivalence();
        mask_dam_never_relaxed_on_roundrect_and_escape();
        branch_current_aware_track_rail_and_bulk_inlet();
        sw_net_outer_layer_only_and_min_track();
        cleanup_deletes_acute_bowtie_and_zero_length_micro_seg();
        neckdown_and_stub_floor_enforced();
        resume_preserves_gnd_return_vias_and_stitches_general_signals();
        redundant_pair_adjacent_dual_chirality_combined_yield_and_no_hairpin();
        power_cluster_multicap_multipin_vin_daisy_chain_zero_acute();
        foreign_via_to_pad_clearance_enforced();
        no_colocated_duplicate_return_vias();
        no_sub_50um_degenerate_skew_bumps();
        cross_layer_diff_pair_avoids_180_via_hairpin();
        signal_return_stitching_bcu_to_in2cu_ref_plane_change();
        escape_and_stub_min_track_and_aligned_adjacent_pin_bridge();
        pad_center_entry_and_micro_loop_contraction();
        partially_blocked_power_cluster_never_throws();
        deg1_stub_tip_and_wide_track_via_center_snap();
        sub_micron_global_segment_contraction();
        pair_gate_and_interleaved_usb_zero_180_via_hairpin();
        large_pad_vip_150um_edge_inset_margin();
        post_tidy_bcu_in2cu_off_ray_return_via_stitching();
        late_round_caged_net_ripup_first_recovery();
        dead_end_failed_pair_stub_pruning();
        fallback_high_speed_return_via_stitching();
        post_snap_acute_bend_healing();
        senses_alone_retry_and_guard_lanes();
        low_current_bulk_tap_neckdown();
        three_adjacent_same_net_ic_pins_bridge_all_gaps();
        micro_weld_and_pad_graze_cleanup();
        multispan_pair_preserves_middle_stubs_and_verifies_connectivity();
        locked_switching_net_and_multivia_drop_priority();
        coupled_pair_dead_tail_trimmed_and_vip_min_inset();
        hot_loop_wide_inductor_pad_bridges_adjacent_shunt_cap();
        bulk_rail_055a_preserves_multivia_on_narrowest_retry();
        non_bound_signal_soft_split_toll_and_fenced_crossing();
        girth_quantizes_to_current_cell_and_shy_triple_junction_relief();
        stitch_split_rails_no_smd_poison_and_opposite_face_drop();
        pour_guard_dynamic_merged_load_shortfall();
        off_plane_search_ignores_global_guide();
        stitch_split_rails_avoids_crowded_exits_and_sense_targets();
        blockers_of_prioritizes_planned_copper_over_low_id_pads();
        pair_breakout_foldback_recovery_and_guided_fallback();
        isolation_bridge_corridor_moat_synthesized();
        crystal_quiet_zone_keepout_contracts();
        diff_pair_via_symmetry_and_scorecard_json_contracts();
        local_plane_lean_tree_pruning_contracts();
        negotiation_ping_pong_cycle_breaker_contracts();
        negotiable_planned_power_rail_frees_trapped_signal_contracts();
        pair_breakout_via_symmetry_and_acute_stub_exit_contracts();
        off_plane_heavy_lean_rebridges_narrow_inner_cluster_contracts();
    } catch (const std::exception& error) {
        std::cerr << error.what() << "\n";
        return 1;
    }
    std::cout << "route fast contracts: " << checks << " checks passed\n";
    return 0;
}
