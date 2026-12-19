#include "schgen/layout_adapter.hpp"
#include "schgen/layout_arrange.hpp"
#include "schgen/layout_construct.hpp"
#include "schgen/layout_density.hpp"
#include "schgen/layout_json.hpp"
#include "schgen/layout_kernel.hpp"
#include "schgen/layout_stage.hpp"
#include "schgen/stackup.hpp"

#include <algorithm>
#include <iostream>
#include <optional>
#include <random>
#include <string>
#include <tuple>

namespace {

using namespace schgen::layout;

namespace fixture {
constexpr Nm unit = 1000000;
constexpr Nm board_width = 100 * unit, board_height = 80 * unit;
constexpr Box module_core{40 * unit, 30 * unit, 60 * unit, 50 * unit};
constexpr Nm module_clearance = unit;
constexpr double pour_spread = 3.0;
constexpr double dispersion_limit = 9;
constexpr std::size_t dispersion_floor = 3;
constexpr Nm body_half = unit, pad_half = unit / 2, wide_half = 3 * unit;
constexpr Nm subject_need = 3 * unit / 2, passive_need = unit / 5;
constexpr int subject_pins = 3, passive_pins = 2;
constexpr Point first_site{10 * unit, 10 * unit}, crossing_site{21 * unit / 2, 10 * unit};
constexpr Point subject_site{20 * unit, 20 * unit};
constexpr Point starved_site{23 * unit, 20 * unit}, exact_site{47 * unit / 2, 20 * unit};
constexpr Point edge_site{unit / 5, 40 * unit}, core_site{50 * unit, 40 * unit};
constexpr Point cluster_first{70 * unit, 10 * unit}, cluster_second{74 * unit, 10 * unit};
constexpr Point cluster_third{70 * unit, 14 * unit}, cluster_fourth{74 * unit, 14 * unit};
constexpr Point remote_site{90 * unit, 70 * unit};
constexpr Nm tap_limit = 3 * unit;
constexpr Nm power_track = 2 * unit / 5, outer_copper = 7 * unit / 200;
constexpr double heavy_amps = 5, light_amps = 0.1;
constexpr Nm sense_limit = 6 * unit;
constexpr Point sensor_site{60 * unit, 70 * unit}, rear_site{80 * unit, 60 * unit};
constexpr Point west_end{2 * unit, 40 * unit}, east_end{98 * unit, 40 * unit}, west_part{30 * unit, 20 * unit}, east_part{70 * unit, 60 * unit};
constexpr Nm wide_track = 2 * unit, narrow_track = unit / 2;
constexpr Nm fan_via = 9 * unit / 20, fan_pad_end = 12 * unit / 5, fan_pad_root = 8 * unit / 5, fan_pad_half = unit / 8, fan_pitch = unit / 2;
constexpr Nm centre_half = 3 * unit / 2, fan_inside = unit, fan_outside = 23 * unit / 20;
constexpr int fan_pins = 4;
constexpr Point tap_owner{20 * unit, 60 * unit}, tap_mate{40 * unit, 60 * unit};
constexpr Point tap_beside{23 * unit, 60 * unit}, tap_between{30 * unit, 61 * unit}, tap_astray{30 * unit, 70 * unit};
constexpr Point round_first{30 * unit, 60 * unit}, round_second{33 * unit, 63 * unit};
constexpr Nm round_radius = 2 * unit;
constexpr Nm copper_clearance = unit / 5, via_radius = 3 * unit / 10;
constexpr Point clear_site{21 * unit, 20 * unit}, margin_site{unit, 40 * unit};
constexpr Point touching_site{11 * unit, 10 * unit}, spaced_site{56 * unit / 5, 10 * unit};
constexpr Nm strip_reach = 3 * unit / 2, strip_pad = unit / 4, edge_reach = 3 * unit / 5;
constexpr Point limit_site{91 * unit / 4, 20 * unit}, inside_site{45 * unit / 2, 20 * unit};
constexpr Point outside_site{47 * unit / 2, 20 * unit}, apart_site{20 * unit, 91 * unit / 4};
constexpr Point close_site{20 * unit, 22 * unit}, beside_site{35 * unit / 2, 20 * unit};
constexpr Point north_first{30 * unit, 6 * unit / 5}, north_second{40 * unit, 6 * unit / 5};
constexpr Point inland_site{30 * unit, 3 * unit}, north_slide{20 * unit, 6 * unit / 5};
constexpr Point north_crowd{37 * unit, 6 * unit / 5};
constexpr Point order_lead{16 * unit, 20 * unit}, order_rival{13 * unit, 20 * unit}, order_past{10 * unit, 20 * unit};
constexpr Point via_site{3 * unit, 0}, via_near{24 * unit, 20 * unit}, via_clear{241 * unit / 10, 20 * unit};
constexpr Nm via_edge_reach = 20 * unit;
constexpr Point via_mirror{16 * unit, 20 * unit};
constexpr Nm via_pad = 11 * unit / 20, via_ground = unit / 4, via_hole = 3 * unit / 5;
constexpr Nm construct_pitch = unit / 4, construct_reach = 6 * unit;
constexpr Point abut_site{12 * unit, 10 * unit}, half_site{25 * unit / 2, 10 * unit}, quarter_site{49 * unit / 4, 10 * unit};
constexpr Point gap_site{53 * unit / 4, 10 * unit}, third_site{10 * unit, 12 * unit}, loose_site{29 * unit / 2, 10 * unit};
constexpr Point fourth_site{14 * unit, 10 * unit};
constexpr int dense_level = 10, middle_level = 5, sparse_level = 1, below_level = 0, above_level = 11;
constexpr Nm middle_gap = 5 * unit / 4, sparse_gap = 9 * unit / 4, small_gap = unit / 2;
constexpr Nm tie_reach = 3 * unit / 2;
constexpr Nm land_spill = unit / 10;
constexpr Point shaped_site{113 * unit / 10, 10 * unit};
constexpr double fraction_level = 5.5;
constexpr Nm plug_depth = 6 * unit, plug_clear = unit, tall_height = 2 * unit, low_height = unit / 2, narrow_width = unit;
constexpr Point in_path_site{16 * unit, 20 * unit}, beside_path_site{16 * unit, 108 * unit / 5};
constexpr Nm chip_half = 2 * unit, row_reach = 2 * unit / 5, row_half = unit / 8, row_pitch = unit / 2, row_start = -3 * row_pitch / 2;
constexpr int row_pins = 4;
constexpr Point chip_site{20 * unit, 20 * unit}, via_owner_site{10 * unit, 10 * unit};
constexpr Nm escape_clearance = 3 * unit / 20, escape_track = unit / 5, escape_via = 3 * unit / 5, escape_drill = 3 * unit / 10;
constexpr Nm field_via = 3 * unit / 5, field_clear = unit / 4, field_drill = 3 * unit / 10, field_hole_gap = 9 * unit / 20;
constexpr Nm seat_offset = 3 * unit / 4, far_offset = 3 * unit / 2, under_offset = 9 * unit / 20, edge_pin = 27 * unit / 20;
constexpr Nm grip_side = 2 * unit, grip_front = 3 * unit, mated_width = 15 * unit / 2;
constexpr ConnectorRules connector_rules{unit / 20, 18 * unit, 3 * unit, 0.5};
constexpr Point north_crowded{37 * unit, 6 * unit / 5};
constexpr Nm wall_long = 4 * unit, wall_thin = unit / 2, tether_limit = 4 * unit;
constexpr Point boxed_member{21 * unit, 20 * unit}, field_holder{229 * unit / 10, 20 * unit}, holder_anchor{26 * unit, 20 * unit};
constexpr Point north_wall{109 * unit / 5, 109 * unit / 5}, south_wall{109 * unit / 5, 91 * unit / 5}, west_wall{86 * unit / 5, 20 * unit};
constexpr double pour_west = -1.7, pour_north = -0.9, pour_east = 2.5, pour_south = 0.9;
constexpr Nm row_board_width = 14 * unit, revisit_board_width = 27 * unit / 2;
constexpr Point revisit_stop{107 * unit / 10, 6 * unit / 5};
constexpr Point row_anchor{3 * unit, 6 * unit / 5}, row_mover{13 * unit / 2, 6 * unit / 5};
constexpr Point row_follower{43 * unit / 5, 6 * unit / 5}, row_stop{12 * unit, 6 * unit / 5};
constexpr Point west_edge_site{6 * unit / 5, 40 * unit}, near_west_site{3 * unit, 20 * unit}, by_module_site{63 * unit, 40 * unit};
constexpr std::uint64_t walk_seed = 20261111;
constexpr int walk_steps = 400;
constexpr std::uint64_t walk_actions = 5;
constexpr Nm walk_range = 4 * unit, walk_grid = unit / 20;
constexpr Point diff_west{10 * unit, 14 * unit}, diff_east{30 * unit, 14 * unit}, diff_anchor{20 * unit, 26 * unit};
constexpr Point cap_north_site{20 * unit, 17 * unit}, cap_far_site{40 * unit, 20 * unit};
constexpr Point gnd_east_offset{2 * unit, 0};
constexpr Point sw_anchor_site{30 * unit, 20 * unit}, sw_inductor_site{35 * unit, 20 * unit};
constexpr Nm fall_board_width = 30 * unit, fall_board_height = 20 * unit;
constexpr Point fall_anchor_site{26 * unit, 10 * unit}, fall_member_site{23 * unit, 10 * unit};
constexpr int high_pull = 10;
constexpr Point rehome_fixed_site{40 * unit, 20 * unit}, rehome_start_site{10 * unit, 10 * unit};
constexpr Point escape_cap_far{35 * unit, 20 * unit};
constexpr Nm local_loop_limit = 3 * unit / 2;
constexpr Nm mlcc_0805_half_x = 57 * unit / 40, mlcc_0805_half_y = 27 * unit / 40;
constexpr Nm mlcc_0603_half_x = 23 * unit / 20, mlcc_0603_half_y = 19 * unit / 40;
constexpr Nm wide_evict_half_x = 3 * unit, wide_evict_half_y = unit / 2;
constexpr Nm reseat_wall_hx = 6 * unit, reseat_wall_hy = 2 * unit;
constexpr Nm reseat_side_hx = 2 * unit, reseat_side_hy = 5 * unit / 2;
constexpr Point reseat_owner{22 * unit, 24 * unit}, reseat_u1{21 * unit / 2, 22 * unit}, reseat_u2{47 * unit / 2, 24 * unit};
constexpr Point reseat_u3{35 * unit, 24 * unit}, reseat_tp{41 * unit / 2, 41 * unit / 2};
constexpr Point reseat_wall_n{22 * unit, 27 * unit}, reseat_wall_s{22 * unit, 18 * unit};
constexpr Point reseat_wall_w{18 * unit, 45 * unit / 2}, reseat_wall_e{26 * unit, 45 * unit / 2};
constexpr Nm reseat_u1_limit = 5 * unit, reseat_u2_limit = 6 * unit, reseat_u3_limit = 3 * unit;
constexpr Nm cavity_clear_shift = 14 * unit / 10;
constexpr Point diff_stack_near{24 * unit, 20 * unit}, diff_stack_clear{49 * unit / 2, 20 * unit};
constexpr Point usbc_site{10 * unit, 20 * unit}, usbc_east_anchor{30 * unit, 20 * unit};
constexpr Point usbc_south_anchor{20 * unit, 30 * unit};
constexpr Point esd_wall_north{20 * unit, 37 * unit / 2}, esd_wall_south{20 * unit, 43 * unit / 2};
constexpr Nm esd_half_x = 3 * unit / 2, esd_half_y = 3 * unit / 4, esd_pad_x = unit;
constexpr Nm ind_half_x = 3 * unit / 2, ind_half_y = unit;
constexpr Point sw_ind_fixed{28 * unit, 20 * unit}, sw_cap_blocking{49 * unit / 2, 20 * unit};
constexpr Point sw_cap_far_vin{40 * unit, 26 * unit}, sw_cap_far_boot{40 * unit, 14 * unit};
constexpr Point div_rtop_far{40 * unit, 16 * unit}, div_rbot_far{40 * unit, 20 * unit}, div_cff_far{40 * unit, 24 * unit};
constexpr Nm sw_loose_reach = 4 * unit;
constexpr Nm relax_jack_hx = 3 * unit / 2, relax_jack_hy = 3 * unit, relax_jack_pad_y = 2 * unit;
constexpr Nm relax_cap_half = 3 * unit, relax_cap_pad_x = 5 * unit / 2;
constexpr Nm relax_wall_half = 4 * unit;
constexpr Point relax_jack_site{50 * unit, 3 * unit};
constexpr Point relax_c1_site{45 * unit, 7 * unit / 2}, relax_c2_site{50 * unit, 19 * unit / 2};
constexpr Point relax_wall_site{115 * unit / 2, 9 * unit / 2};
constexpr Point relax_f_site{50 * unit, 17 * unit}, relax_q_site{55 * unit, 17 * unit};
constexpr Nm relax_tight_hold = 7 * unit / 4, relax_tight_reach = 5 * unit / 4;
constexpr Nm relax_authored_limit = 20 * unit, relax_probe_limit = 30 * unit;
constexpr Nm frozen_ic_half = 5 * unit, frozen_ic_pin = 3 * unit;
constexpr Point frozen_ic_site{50 * unit, 40 * unit};
constexpr Point shadow_ind_site{26 * unit, 20 * unit}, shadow_res_site{25 * unit, 20 * unit};
constexpr Nm sliver_overlap = unit / 2000;
constexpr Point diff_ic_site{40 * unit, 20 * unit};
constexpr Point diff_esd_offset{26 * unit, 24 * unit}, diff_cap_blocking{24 * unit, 20 * unit};
constexpr Nm diff_rule_limit = 8 * unit;
constexpr Point evict_wall_n{20 * unit, 16 * unit}, evict_wall_s{20 * unit, 24 * unit}, evict_wall_w{15 * unit, 20 * unit};
constexpr Point evict_blocker_site{47 * unit / 2, 20 * unit};
constexpr Point hot_wall_n{24 * unit, 37 * unit / 2}, hot_wall_s{24 * unit, 43 * unit / 2};
constexpr Point hot_bias_site{23 * unit, 20 * unit}, hot_cin_far{42 * unit, 20 * unit};
constexpr Point div_ind_west{14 * unit, 20 * unit};
constexpr Point div_p1{28 * unit, 17 * unit}, div_p2{28 * unit, 19 * unit};
constexpr Point div_p3{28 * unit, 21 * unit}, div_p4{28 * unit, 23 * unit};
constexpr Point gate_fet_site{28 * unit, 20 * unit}, gate_r_far{42 * unit, 18 * unit}, gate_d_far{42 * unit, 22 * unit};
constexpr Point sib_a_site{23 * unit, 19 * unit}, sib_b_site{23 * unit, 21 * unit};
constexpr Point emi_ind_site{26 * unit, 20 * unit}, emi_res_start{23 * unit, 20 * unit};
constexpr Point fuzz_tp_site{24 * unit, 20 * unit};
constexpr std::uint64_t fuzz_seed = 20261210;
constexpr int fuzz_steps = 160;
constexpr std::uint64_t fuzz_ops = 5;
constexpr Nm fuzz_step = unit / 4;
constexpr Nm par_board_w = 40 * unit, par_board_h = 30 * unit;
constexpr Point par_fixed{20 * unit, 15 * unit};
constexpr Point par_p1{10 * unit, 8 * unit}, par_p2{30 * unit, 8 * unit};
constexpr Point par_p3{10 * unit, 22 * unit}, par_p4{30 * unit, 22 * unit};
constexpr Point par_p5{14 * unit, 15 * unit}, par_p6{26 * unit, 15 * unit};
constexpr Nm local_board_w = 50 * unit, local_board_h = 40 * unit;
constexpr Box local_module{18 * unit, 15 * unit, 32 * unit, 25 * unit};
constexpr Nm local_edge_seat = 6 * unit / 5;
constexpr Point local_conn_site{local_board_w - local_edge_seat, 20 * unit};
constexpr Point local_switch_west{10 * unit, 20 * unit};
constexpr Nm held_exit_reach = 6 * unit / 5, held_exit_via = 2 * unit / 5;
constexpr Nm held_dot_gate = unit / 4, held_dot_pad = 3 * unit / 20;
constexpr Nm held_passive_x = 172 * unit / 10;
constexpr Nm tight_copper_clear = unit / 10, mask_dam = 3 * unit / 25;
constexpr Nm emi_conn_near = 39 * unit / 10, emi_conn_clear = 4 * unit;
constexpr Nm mh_near_offset = 7 * unit / 2, mh_clear_offset = 4 * unit;
constexpr Nm mlcc_body_near = 9 * unit / 5, mlcc_body_clear = 2 * unit, mlcc_exempt_x = 13 * unit / 10;
constexpr Nm mlcc_pad_outer = 11 * unit / 10, mlcc_body_inner = 4 * unit / 5, mlcc_pad_near_x = 19 * unit / 10;
constexpr Nm tht_drill = 4 * unit / 5, tht_pad_half = 3 * unit / 5;
constexpr Nm tht_near_x = 16 * unit / 10, tht_clear_x = 19 * unit / 10;
constexpr Nm ep_ic_half = 3 * unit, ep_big_half = unit, ep_small_half = 9 * unit / 10;
constexpr Nm ep_pin_offset = 25 * unit / 10, ep_pin_half = unit / 4, ep_clear_offset = 2 * unit;
constexpr Nm tp_circle_r_stroke = 1025 * unit / 1000, mh_circle_r_stroke = 3475 * unit / 1000;
constexpr double tp_corner_x_mm = 1.55, tp_corner_y_mm = 1.20, tp_site_mm = 20.0, mh_site_mm = 40.0;
constexpr std::uint64_t guard_fuzz_seed = 20261211;
constexpr int guard_fuzz_steps = 180;
constexpr std::uint64_t guard_fuzz_span = 5;
constexpr Point iso_a_site{20 * unit, 40 * unit}, iso_b_site{34 * unit, 40 * unit};
constexpr Point iso_bridge_site{24 * unit, 40 * unit}, iso_corridor_site{29 * unit, 40 * unit};
constexpr Point iso_outside_site{50 * unit, 40 * unit}, xtal_clear_ic_site{25 * unit, 20 * unit};
}

void require(bool condition, const std::string& what) {
    if (!condition) throw std::runtime_error("layout kernel contract failed: " + what);
}

Variant square_variant(Nm half, int pads, bool through) {
    Variant variant;
    variant.gate_box = {-half, -half, half, half};
    variant.body_box = {-half, -half, half, half};
    variant.court_boxes.push_back(variant.gate_box);
    for (int pad = 0; pad < pads; ++pad) {
        const Box box{-fixture::pad_half, -fixture::pad_half, fixture::pad_half, fixture::pad_half};
        variant.pads.push_back({std::to_string(pad + 1), {0, 0}, box, through, 0});
        variant.pad_hull = box;
    }
    index_names(variant);
    return variant;
}

Variant strip_variant() {
    Variant variant;
    variant.gate_box = {-fixture::strip_reach, -fixture::pad_half, fixture::strip_reach, fixture::pad_half};
    variant.body_box = {-fixture::strip_reach, -fixture::pad_half, fixture::strip_reach, fixture::pad_half};
    variant.court_boxes.push_back(variant.gate_box);
    for (const Nm x : {-fixture::unit, fixture::unit}) {
        const Box box{x - fixture::strip_pad, -fixture::strip_pad, x + fixture::strip_pad, fixture::strip_pad};
        variant.pads.push_back({std::to_string(variant.pads.size() + 1), {x, 0}, box, false, 0});
        variant.pad_hull = variant.pad_hull ? united(*variant.pad_hull, box) : box;
    }
    index_names(variant);
    return variant;
}

Variant round_variant(Nm radius) {
    Variant variant;
    variant.gate_box = {-radius, -radius, radius, radius};
    variant.body_box = {-radius, -radius, radius, radius};
    variant.court_discs.push_back({{0, 0}, radius});
    return variant;
}

struct Scene {
    Problem problem;
    Placement placement;
    Scene() {
        problem.board.width = fixture::board_width;
        problem.board.height = fixture::board_height;
        problem.rules.module_clearance = fixture::module_clearance;
        problem.rules.dispersion_limit = fixture::dispersion_limit;
        problem.rules.dispersion_floor = fixture::dispersion_floor;
    }
    std::size_t footprint(const std::string& key, const Variant& variant, bool flippable = true) {
        problem.footprints.push_back({key, flippable, variant, variant});
        return problem.footprints.size() - 1;
    }
    std::size_t net(const std::string& name, Category category) {
        problem.nets.push_back({name, category, problem.rules.copper_clearance, {}});
        return problem.nets.size() - 1;
    }
    Part& add(const std::string& reference, const std::string& group, std::size_t shape, Point at,
              Face face = Face::top) {
        Part part;
        part.reference = reference;
        part.group = group;
        part.footprint = shape;
        part.pad_nets.assign(problem.footprints[shape].top.pads.size(), no_net);
        part.fanout_pins = static_cast<int>(part.pad_nets.size());
        part.fanout_need = fixture::passive_need;
        part.escape_top.fill(true);
        part.escape_bottom.fill(true);
        problem.parts.push_back(std::move(part));
        placement.push_back({at, Turn::none, face});
        return problem.parts.back();
    }
    void connect(std::size_t net, std::size_t part) {
        problem.parts[part].pad_nets.front() = static_cast<int>(net);
        problem.nets[net].pins.push_back({part, 0});
    }
};

bool has(const std::vector<Violation>& found, Breach kind) {
    return std::any_of(found.begin(), found.end(), [&](const Violation& item) { return item.kind == kind; });
}

void courtyards_block_their_face() {
    Scene scene;
    const auto smd = scene.footprint("smd", square_variant(fixture::body_half, fixture::passive_pins, false));
    const auto pin = scene.footprint("pin", square_variant(fixture::body_half, fixture::passive_pins, true));
    scene.add("A", "one", smd, fixture::first_site);
    scene.add("B", "two", smd, fixture::crossing_site);
    require(has(Kernel(scene.problem, scene.placement).violations(), Breach::overlap), "same face overlap");
    scene.placement.back().face = Face::bottom;
    require(Kernel(scene.problem, scene.placement).violations().empty(), "opposite faces are independent");
    scene.problem.parts.front().footprint = pin;
    require(has(Kernel(scene.problem, scene.placement).violations(), Breach::overlap),
            "through-hole pads block the opposite face");
}

void round_courtyards_use_their_shape() {
    Scene scene;
    const auto round = scene.footprint("round", round_variant(fixture::round_radius));
    scene.add("H", "one", round, fixture::round_first);
    scene.add("F", "two", round, fixture::round_second);
    require(overlaps(placed(scene.problem.footprints[round].top.gate_box, fixture::round_first, Turn::none),
                     placed(scene.problem.footprints[round].top.gate_box, fixture::round_second, Turn::none)),
            "bounding boxes overlap");
    require(Kernel(scene.problem, scene.placement).violations().empty(), "discs beside each other are legal");
}

void fanout_follows_the_gate_rule() {
    Scene scene;
    const auto chip = scene.footprint("chip", square_variant(fixture::body_half, fixture::subject_pins, false));
    const auto small = scene.footprint("small", square_variant(fixture::body_half, fixture::passive_pins, false));
    Part& subject = scene.add("U", "one", chip, fixture::subject_site);
    subject.fanout_subject = true;
    subject.fanout_need = fixture::subject_need;
    scene.add("R", "two", small, fixture::starved_site);
    require(has(Kernel(scene.problem, scene.placement).violations(), Breach::fanout), "foreign part inside the need");
    scene.placement.back().at = fixture::exact_site;
    require(Kernel(scene.problem, scene.placement).violations().empty(), "gap equal to the need is legal");
    scene.placement.back().at = fixture::starved_site;
    scene.problem.parts.back().never_crowds = true;
    require(Kernel(scene.problem, scene.placement).violations().empty(), "exempt part never crowds");
    scene.problem.parts.back().never_crowds = false;
    scene.problem.parts.back().cluster_passive = true;
    require(has(Kernel(scene.problem, scene.placement).violations(), Breach::fanout),
            "another group's passive still crowds");
    scene.problem.parts.back().group = "one";
    require(Kernel(scene.problem, scene.placement).violations().empty(), "own cluster passive may sit close");
    scene.problem.parts.back().group = "two";
    scene.problem.parts.front().escape_top = {true, true, true, false};
    require(Kernel(scene.problem, scene.placement).violations().empty(), "a side without pins needs no ring");
    scene.problem.parts.front().escape_top = {false, false, false, true};
    require(has(Kernel(scene.problem, scene.placement).violations(), Breach::fanout), "a pin side keeps its ring");
}

void pours_follow_their_owner() {
    Scene scene;
    const auto smd = scene.footprint("smd", square_variant(fixture::body_half, fixture::passive_pins, false));
    scene.add("U", "one", smd, fixture::subject_site);
    const double reach = to_mm(fixture::body_half) * fixture::pour_spread;
    const PourRule rule{0, {-reach, -reach / fixture::pour_spread, reach, reach / fixture::pour_spread}, 0.0, false};
    scene.problem.reserves.push_back(
        {pour_box(rule, scene.placement.front(), scene.problem.board), {0}, "thermal_pour_U_F", true, true, rule});
    Kernel kernel(scene.problem, scene.placement);
    const Box before = kernel.reserves().front();
    const Pose swung{fixture::subject_site, Turn::quarter, Face::top};
    require(kernel.move_many({{0, swung}}), "a part with a thermal area may turn");
    require(kernel.reserves().front() == pour_box(rule, swung, scene.problem.board),
            "the thermal area is recomputed for the new orientation");
    require(kernel.reserves().front().width() == before.height() && kernel.reserves().front().height() == before.width(),
            "a quarter turn exchanges the thermal area's sides");
    Pose flipped = swung;
    flipped.face = Face::bottom;
    require(kernel.move_many({{0, flipped}}), "a thermal area goes to the other face with every part it holds");
    require(kernel.reserves().front() == pour_box(rule, flipped, scene.problem.board),
            "the thermal area is recomputed for the other face");
}

void single_part_rules_hold() {
    Scene scene;
    scene.problem.board.module_core = fixture::module_core;
    scene.problem.board.module_body = fixture::module_core;
    const auto smd = scene.footprint("smd", square_variant(fixture::body_half, fixture::passive_pins, false));
    const auto rigid = scene.footprint("rigid", square_variant(fixture::body_half, fixture::passive_pins, false), false);
    scene.add("A", "one", smd, fixture::first_site);
    scene.add("L", "one", rigid, fixture::subject_site);
    scene.add("X", "one", smd, fixture::remote_site).fixed = true;
    const Kernel kernel(scene.problem, scene.placement);
    require(kernel.violations().empty(), "starting scene is legal");
    const auto kind = [&](std::size_t part, Pose pose) {
        const auto found = kernel.rejection(part, pose);
        return found ? std::optional<Breach>(found->kind) : std::nullopt;
    };
    require(kind(0, {fixture::edge_site, Turn::none, Face::top}) == Breach::off_board, "pads leave the board");
    require(kind(0, {fixture::core_site, Turn::none, Face::top}) == Breach::module_core, "top over the module core");
    require(!kind(0, {fixture::core_site, Turn::none, Face::bottom}), "bottom under the module is free");
    const Nm beside = fixture::module_core.x0 - fixture::body_half;
    require(kind(0, {{beside - fixture::module_clearance / 2, 40 * fixture::unit}, Turn::none, Face::top}) ==
                Breach::module_core, "a top part closer to the module than its clearance is rejected");
    require(kind(0, {{beside - 2 * fixture::module_clearance, 40 * fixture::unit}, Turn::none, Face::top}) !=
                Breach::module_core, "a top part beyond the module clearance is not held by the module");
    require(kind(1, {fixture::subject_site, Turn::none, Face::bottom}) == Breach::locked, "rigid footprint cannot flip");
    require(kind(2, {fixture::first_site, Turn::none, Face::top}) == Breach::locked, "fixed part cannot move");
    scene.problem.rules.edge_clearance = fixture::body_half;
    require(Kernel(scene.problem, scene.placement).rejection(0, {fixture::margin_site, Turn::none, Face::top})->kind ==
                Breach::off_board, "pads keep the edge clearance");
    scene.problem.rules.edge_clearance = 0;
    require(!Kernel(scene.problem, scene.placement).rejection(0, {fixture::margin_site, Turn::none, Face::top}),
            "pads inside the outline are legal without an edge clearance");
    scene.problem.parts.front().top_only = true;
    require(Kernel(scene.problem, scene.placement).rejection(0, {fixture::first_site, Turn::none, Face::bottom})->kind ==
                Breach::bottom_face, "user-facing part stays on top");
    scene.problem.parts.front().top_only = false;
    scene.problem.parts.front().core_exempt = true;
    require(!Kernel(scene.problem, scene.placement).rejection(0, {fixture::core_site, Turn::none, Face::top}),
            "exempt part may sit over the core");
}

void fixed_copper_keeps_its_clearance() {
    Scene scene;
    scene.problem.rules.copper_clearance = fixture::copper_clearance;
    const auto smd = scene.footprint("smd", square_variant(fixture::body_half, fixture::passive_pins, false));
    scene.add("A", "one", smd, fixture::first_site);
    const auto ground = scene.net("ground", Category::plane);
    const auto other = scene.net("other", Category::signal);
    scene.connect(other, 0);
    const Disc via{fixture::subject_site, fixture::via_radius};
    scene.problem.obstacles.push_back({grown({via.centre.x, via.centre.y, via.centre.x, via.centre.y}, via.radius),
                                       via, true, true, static_cast<int>(ground)});
    const Kernel kernel(scene.problem, scene.placement);
    require(kernel.violations().empty(), "part away from the via is legal");
    const auto found = kernel.rejection(0, {fixture::subject_site, Turn::none, Face::bottom});
    require(found && found->kind == Breach::copper, "a foreign-net pad may not sit on a via");
    require(!kernel.rejection(0, {fixture::clear_site, Turn::none, Face::top}), "pad beyond the clearance is legal");
    scene.problem.parts.front().pad_nets.assign(scene.problem.parts.front().pad_nets.size(), static_cast<int>(ground));
    require(!Kernel(scene.problem, scene.placement).rejection(0, {fixture::subject_site, Turn::none, Face::top}),
            "a same-net pad may touch the via");
}

void pads_keep_copper_clearance() {
    Scene scene;
    scene.problem.rules.copper_clearance = fixture::copper_clearance;
    const auto pin = scene.footprint("pin", square_variant(fixture::pad_half, fixture::passive_pins, true));
    const auto smd = scene.footprint("smd", square_variant(fixture::pad_half, fixture::passive_pins, false));
    scene.add("J", "one", pin, fixture::first_site);
    scene.add("C", "two", smd, fixture::touching_site, Face::bottom);
    const auto first = scene.net("first", Category::signal);
    const auto second = scene.net("second", Category::signal);
    scene.connect(first, 0);
    scene.connect(second, 1);
    require(has(Kernel(scene.problem, scene.placement).violations(), Breach::copper),
            "a pad beside a hole on the other face breaks the clearance");
    scene.placement.back().at = fixture::spaced_site;
    require(Kernel(scene.problem, scene.placement).violations().empty(), "a pad at the clearance is legal");
    const auto plane = scene.net("plane", Category::plane);
    scene.problem.parts.front().pad_nets.back() = static_cast<int>(plane);
    scene.problem.nets[plane].pins.push_back({0, 1});
    scene.problem.rules.plane_margin = fixture::body_half;
    const Kernel margin(scene.problem, scene.placement);
    require(margin.rejection(0, {fixture::margin_site, Turn::none, Face::top})->kind == Breach::off_board,
            "a plane-net through pad keeps its relief margin from the edge");
    require(!margin.rejection(1, {fixture::margin_site, Turn::none, Face::bottom}),
            "a surface pad may sit inside the relief margin");
    scene.problem.rules.plane_margin = 0;
    scene.problem.nets[plane].pins.clear();
    scene.placement.back().at = fixture::touching_site;
    scene.problem.parts.front().pad_nets.assign(scene.problem.parts.front().pad_nets.size(), static_cast<int>(second));
    scene.problem.parts.back().pad_nets.assign(scene.problem.parts.back().pad_nets.size(), static_cast<int>(second));
    require(Kernel(scene.problem, scene.placement).violations().empty(), "same-net pads may touch");
}

void shaped_pads_keep_their_whole_copper_clear() {
    Scene scene;
    scene.problem.rules.copper_clearance = fixture::copper_clearance;
    const auto pin = scene.footprint("pin", square_variant(fixture::pad_half, fixture::passive_pins, true));
    Variant shaped = square_variant(fixture::pad_half, fixture::passive_pins, false);
    for (auto& pad : shaped.pads) pad.land = grown(pad.box, fixture::land_spill);
    shaped.pad_hull = grown(*shaped.pad_hull, fixture::land_spill);
    const auto smd = scene.footprint("shaped", shaped);
    scene.add("J", "one", pin, fixture::first_site);
    scene.add("Q", "two", smd, fixture::spaced_site, Face::bottom);
    scene.connect(scene.net("first", Category::signal), 0);
    scene.connect(scene.net("second", Category::signal), 1);
    require(has(Kernel(scene.problem, scene.placement).violations(), Breach::copper),
            "copper drawn beyond a pad's anchor keeps the clearance from a hole on the other face");
    scene.placement.back().at = fixture::shaped_site;
    require(Kernel(scene.problem, scene.placement).violations().empty(), "the whole land at the clearance is legal");
    const std::string exported = document_json(scene.problem, scene.placement);
    const Document restored = read_document(schgen::parse_json_text(exported));
    require(document_json(restored.problem, restored.placement) == exported &&
            restored.problem.footprints.back().top.pads.front().land == shaped.pads.front().land,
            "the drawn land survives the export");
    shaped.pad_hull = shaped.pads.front().box;
    scene.footprint("stray", shaped);
    bool refused = false;
    try {
        Kernel(scene.problem, scene.placement);
    } catch (const LayoutError&) {
        refused = true;
    }
    require(refused, "a land outside the pad extent of its footprint is refused loudly");
}

void protection_leads_its_net() {
    Scene scene;
    const auto strip = scene.footprint("strip", strip_variant());
    const auto small = scene.footprint("small", square_variant(fixture::pad_half, fixture::passive_pins, false));
    scene.add("J", "one", strip, fixture::subject_site);
    scene.add("D", "one", small, fixture::order_lead);
    scene.add("U", "one", small, fixture::order_rival);
    const auto net = scene.net("VBUS", Category::signal);
    for (std::size_t part = 0; part < scene.problem.parts.size(); ++part) scene.connect(net, part);
    scene.problem.constraints.net_orders.push_back({0, 1, {0}, static_cast<int>(net), {2}, "order"});
    const Kernel kernel(scene.problem, scene.placement);
    require(kernel.violations().empty(), "a lead nearer the pin than its rival is legal");
    const auto kind = [&](std::size_t part, Point at) {
        const auto found = kernel.rejection(part, {at, Turn::none, Face::top});
        return found ? std::optional<Breach>(found->kind) : std::nullopt;
    };
    require(kind(2, fixture::beside_site) == Breach::contract, "a rival may not pass the protection part");
    require(kind(1, fixture::order_past) == Breach::contract, "the protection part may not fall behind a rival");
    require(!kind(2, fixture::order_past), "a rival may move farther from the pin");
    scene.placement[2].at = fixture::beside_site;
    require(has(Kernel(scene.problem, scene.placement).violations(), Breach::contract),
            "a rival ahead of the protection part is a violation");
}

void contract_rules_bind_pads() {
    Scene scene;
    scene.problem.rules.compare_guard = 1;
    const auto strip = scene.footprint("strip", strip_variant());
    const auto small = scene.footprint("small", square_variant(fixture::pad_half, fixture::passive_pins, false));
    scene.add("U", "one", strip, fixture::subject_site);
    scene.add("C", "one", small, fixture::limit_site);
    scene.add("R", "one", small, fixture::apart_site);
    scene.add("N", "one", small, fixture::beside_site);
    scene.add("F", "two", small, fixture::remote_site);
    Constraints& rules = scene.problem.constraints;
    rules.pad_gaps.push_back({0, 1, {1}, fixture::unit, Sense::at_most, "near"});
    rules.pad_gaps.push_back({0, 2, {}, 2 * fixture::unit, Sense::at_least, "far"});
    rules.nearest_gaps.push_back({0, {0}, {3, 4}, fixture::unit, true, "nearest"});
    rules.face_pairs.push_back({1, 0, "face"});
    const Kernel kernel(scene.problem, scene.placement);
    require(kernel.violations().empty(), "rules at their limits are legal");
    const auto kind = [&](std::size_t part, Pose pose) {
        const auto found = kernel.rejection(part, pose);
        return found ? std::optional<Breach>(found->kind) : std::nullopt;
    };
    require(kind(1, {fixture::limit_site, Turn::none, Face::top}) == Breach::contract,
            "a moved part needs the guard beyond the exact limit");
    require(!kind(1, {fixture::inside_site, Turn::none, Face::top}), "a pad inside the limit is legal");
    require(kind(1, {fixture::outside_site, Turn::none, Face::top}) == Breach::contract, "a pad beyond the limit breaks");
    require(kind(1, {fixture::inside_site, Turn::none, Face::bottom}) == Breach::contract, "paired parts share a face");
    require(kind(2, {fixture::close_site, Turn::none, Face::top}) == Breach::contract, "a part inside its keep-away breaks");
    require(kind(3, {fixture::beside_site, Turn::none, Face::bottom}) == Breach::contract,
            "the nearest same-face member must stay within reach");
    for (const auto& margin : kernel.margins()) require(margin.value >= 0, "margin of " + margin.source);
}

void subsystem_rules_bind_groups() {
    Scene scene;
    scene.problem.rules.group_guard = 1;
    const auto small = scene.footprint("small", square_variant(fixture::pad_half, fixture::passive_pins, false));
    scene.add("A", "one", small, fixture::cluster_first);
    scene.add("B", "two", small, fixture::cluster_second);
    scene.add("C", "three", small, fixture::remote_site);
    Constraints& rules = scene.problem.constraints;
    rules.group_gaps.push_back({"one", "two", false, GroupMeasure::hull_gap, 5 * fixture::unit, Sense::at_most, "near"});
    rules.group_gaps.push_back({"one", "three", false, GroupMeasure::centre_distance, 10 * fixture::unit, Sense::at_least, "far"});
    const Kernel kernel(scene.problem, scene.placement);
    require(kernel.violations().empty(), "groups within their bounds are legal");
    require(kernel.rejection(1, {fixture::remote_site, Turn::none, Face::bottom})->kind == Breach::group_bound,
            "a subsystem may not leave its neighbour");
    require(kernel.rejection(2, {fixture::cluster_third, Turn::none, Face::top})->kind == Breach::group_bound,
            "a subsystem may not approach one it must avoid");
}

void connectors_stay_at_their_edge() {
    Scene scene;
    scene.problem.constraints.connectors = {fixture::unit / 20, 18 * fixture::unit, 3 * fixture::unit, 0.5};
    const auto jack = scene.footprint("jack", square_variant(fixture::body_half, fixture::passive_pins, false));
    for (const Point site : {fixture::north_first, fixture::north_second}) {
        Part& part = scene.add("J", "one", jack, site);
        part.connector = part.overmold = true;
        part.edge = EdgeRule{{0, -1}, {0, 1}, fixture::edge_reach, fixture::north_first.y};
    }
    require(has(Kernel(scene.problem, scene.placement).violations(), Breach::connector_gap),
            "two overmolded plugs need their gap");
    scene.problem.parts.back().overmold = false;
    const Kernel kernel(scene.problem, scene.placement);
    require(kernel.violations().empty(), "a plain neighbour needs only the boot gap");
    const auto kind = [&](Pose pose) {
        const auto found = kernel.rejection(0, pose);
        return found ? std::optional<Breach>(found->kind) : std::nullopt;
    };
    require(kind({fixture::inland_site, Turn::none, Face::top}) == Breach::edge_mount, "a connector may not leave its edge");
    require(kind({fixture::north_first, Turn::half, Face::top}) == Breach::edge_mount, "the mouth must face off the board");
    require(!kind({fixture::north_slide, Turn::none, Face::top}), "a connector may slide along its edge");
    require(!kind({fixture::north_slide, Turn::half, Face::bottom}), "a connector may mount on the rear, mouth outward");
    require(kind({fixture::north_slide, Turn::none, Face::bottom}) == Breach::edge_mount,
            "a rear connector may not face inward");
    require(kind({fixture::north_crowd, Turn::none, Face::top}) == Breach::connector_gap, "sliding into the boot gap breaks");
}

void turned_connectors_slide_along_their_edge() {
    Scene scene;
    scene.problem.rules.compare_guard = 1;
    scene.problem.constraints.connectors = fixture::connector_rules;
    const auto jack = scene.footprint("jack", square_variant(fixture::body_half, fixture::passive_pins, false));
    Part& turned_jack = scene.add("J", "one", jack, fixture::north_crowded);
    turned_jack.connector = true;
    turned_jack.access = fixture::grip_side;
    turned_jack.edge = EdgeRule{{-1, 0}, {1, 0}, fixture::edge_reach, fixture::north_first.y};
    scene.placement.back().turn = Turn::three_quarter;
    Part& held = scene.add("J", "two", jack, fixture::north_second);
    held.connector = held.fixed = true;
    held.edge = EdgeRule{{0, -1}, {0, 1}, fixture::edge_reach, fixture::north_first.y};
    scene.problem.ownership.assign(scene.problem.parts.size(), {Tie::none, std::nullopt});
    Kernel kernel(scene.problem, scene.placement);
    const auto found = kernel.violations();
    require(found.size() == 1 && found.front().kind == Breach::connector_gap,
            "a connector turned a quarter to face the north edge crowds its fixed neighbour");
    StageResult result;
    repair_start(kernel, default_squeeze(), result, [](bool) {});
    require(kernel.violations().empty(), "the turned connector is separated from its fixed neighbour");
    require(kernel.placement().front().at.y == fixture::north_crowded.y && kernel.placement().front().at.x < fixture::north_crowded.x,
            "it slides west along the north edge its turned mouth faces, not across it");
    require(std::any_of(result.repairs.begin(), result.repairs.end(),
                        [](const RepairRow& row) { return row.kept && row.rule == "connector access and envelope" && row.level == "0"; }),
            "the separation is the plain slide along its edge");
}

void crowded_connectors_push_their_row() {
    Scene scene;
    scene.problem.board.width = fixture::row_board_width;
    scene.problem.rules.compare_guard = 1;
    scene.problem.constraints.connectors = fixture::connector_rules;
    const auto jack = scene.footprint("jack", square_variant(fixture::body_half, fixture::passive_pins, false));
    Part& anchor = scene.add("J", "one", jack, fixture::row_anchor);
    anchor.connector = anchor.fixed = true;
    anchor.edge = EdgeRule{{0, -1}, {0, 1}, fixture::edge_reach, fixture::north_first.y};
    Part& mover = scene.add("J", "two", jack, fixture::row_mover);
    mover.connector = true;
    mover.access = fixture::grip_side;
    mover.edge = EdgeRule{{0, -1}, {0, 1}, fixture::edge_reach, fixture::north_first.y};
    scene.add("U", "three", jack, fixture::row_follower);
    scene.add("U", "four", jack, fixture::row_stop).fixed = true;
    scene.problem.ownership.assign(scene.problem.parts.size(), {Tie::none, std::nullopt});
    Kernel kernel(scene.problem, scene.placement);
    const auto found = kernel.violations();
    require(found.size() == 1 && found.front().kind == Breach::connector_gap,
            "the second connector crowds the fixed one, with a part pressed against its other side");
    StageResult result;
    repair_start(kernel, default_squeeze(), result, [](bool) {});
    require(kernel.violations().empty(), "the crowded connector is separated");
    const Point moved = kernel.placement()[1].at, carried = kernel.placement()[2].at;
    require(moved.y == fixture::row_mover.y && moved.x > fixture::row_mover.x && carried.x - moved.x == fixture::row_follower.x - fixture::row_mover.x,
            "it slides east along its edge and carries the part in its way the same distance");
    require(std::any_of(result.repairs.begin(), result.repairs.end(),
                        [](const RepairRow& row) { return row.kept && row.level == "2" && row.action.rfind("push J", 0) == 0; }),
            "the separation is the push along the edge, after the plain slides fail");
}

void connector_pairs_are_tried_again_once_a_neighbour_moves() {
    Scene scene;
    scene.problem.board.width = fixture::revisit_board_width;
    scene.problem.rules.compare_guard = 1;
    scene.problem.constraints.connectors = fixture::connector_rules;
    const auto jack = scene.footprint("jack", square_variant(fixture::body_half, fixture::passive_pins, false));
    Part& anchor = scene.add("J", "one", jack, fixture::row_anchor);
    anchor.connector = anchor.fixed = true;
    anchor.edge = EdgeRule{{0, -1}, {0, 1}, fixture::edge_reach, fixture::north_first.y};
    Part& mover = scene.add("J", "two", jack, fixture::row_mover);
    mover.connector = true;
    mover.access = fixture::grip_side;
    mover.edge = EdgeRule{{0, -1}, {0, 1}, fixture::edge_reach, fixture::north_first.y};
    scene.add("J", "three", jack, fixture::row_follower).connector = true;
    scene.add("U", "four", jack, fixture::revisit_stop).fixed = true;
    scene.problem.ownership.assign(scene.problem.parts.size(), {Tie::none, std::nullopt});
    Kernel kernel(scene.problem, scene.placement);
    const auto found = kernel.violations();
    require(found.size() == 2 && std::all_of(found.begin(), found.end(), [](const Violation& item) { return item.kind == Breach::connector_gap; }),
            "the middle connector crowds both its neighbours");
    StageResult result;
    repair_start(kernel, default_squeeze(), result, [](bool) {});
    require(kernel.violations().empty(), "both gaps are opened");
    const auto first = std::find_if(result.repairs.begin(), result.repairs.end(),
                                    [](const RepairRow& row) { return row.rule == "connector access and envelope" && row.subject == "J / J"; });
    const auto kept = std::find_if(result.repairs.begin(), result.repairs.end(), [](const RepairRow& row) {
        return row.kept && row.rule == "connector access and envelope" && row.action.rfind("slide J along its edge", 0) == 0 && row.before == 1;
    });
    require(first != result.repairs.end() && !first->kept, "the first pair cannot be opened while its far neighbour stands in the way");
    require(kept != result.repairs.end() && kept > first, "it is opened by a plain slide once the neighbour has moved");
}

Variant block_variant(Nm half_x, Nm half_y) {
    Variant variant = square_variant(fixture::pad_half, fixture::passive_pins, false);
    variant.gate_box = {-half_x, -half_y, half_x, half_y};
    variant.body_box = variant.gate_box;
    variant.court_boxes = {variant.gate_box};
    return variant;
}

void boxed_owners_are_seated_afresh() {
    Scene scene;
    scene.problem.rules.compare_guard = 1;
    const auto strip = scene.footprint("strip", strip_variant());
    const auto small = scene.footprint("small", square_variant(fixture::pad_half, fixture::passive_pins, false));
    const auto across = scene.footprint("across", block_variant(fixture::wall_long, fixture::wall_thin));
    const auto upright = scene.footprint("upright", block_variant(fixture::wall_thin, fixture::wall_long));
    const std::size_t owner = scene.problem.parts.size();
    scene.add("U", "one", strip, fixture::subject_site);
    const std::size_t member = scene.problem.parts.size();
    scene.add("C", "one", small, fixture::boxed_member, Face::bottom);
    const std::size_t holder = scene.problem.parts.size();
    scene.add("B", "two", small, fixture::field_holder);
    const std::size_t tether_anchor = scene.problem.parts.size();
    scene.add("F", "two", small, fixture::holder_anchor).fixed = true;
    scene.add("W", "three", across, fixture::north_wall).fixed = true;
    scene.add("W", "three", across, fixture::south_wall).fixed = true;
    scene.add("W", "three", upright, fixture::west_wall).fixed = true;
    const PourRule rule{owner, {fixture::pour_west, fixture::pour_north, fixture::pour_east, fixture::pour_south}, 0.0, false};
    scene.problem.reserves.push_back(
        {pour_box(rule, scene.placement[owner], scene.problem.board), {owner, holder}, "thermal_pour_U_F", true, true, rule, {member}});
    PadGap faced{owner, member, {1}, fixture::unit, Sense::at_most, "owner of C", true, false, fixture::unit, true};
    scene.problem.constraints.soft_gaps = {faced};
    faced.source = "hold of C";
    faced.limit = 2 * fixture::unit;
    faced.derived = true;
    PadGap tether{tether_anchor, holder, {0}, fixture::tether_limit, Sense::at_most, "hold of B", true, true, fixture::tether_limit};
    scene.problem.constraints.pad_gaps = {faced, tether};
    scene.problem.ownership.assign(scene.problem.parts.size(), {Tie::none, std::nullopt});
    scene.problem.ownership[member] = {Tie::authored, owner};
    Kernel kernel(scene.problem, scene.placement);
    require(kernel.violations().empty(), "the boxed scene is legal as handed over");
    require(!pair_faced(scene.problem, kernel.board(), owner, kernel.placement()[owner], member, kernel.placement()[member], false),
            "the owned part starts on the far face of its owner");
    StageResult result;
    repair_start(kernel, default_squeeze(), result, [](bool) {});
    require(kernel.violations().empty(), "the repair breaks no rule");
    require(kernel.placement()[member].face == kernel.placement()[owner].face, "the owned part ends on its owner's face");
    require(kernel.placement()[owner].at != fixture::subject_site, "the owner left the walls that box it in");
    require(kernel.placement()[holder] == scene.placement[holder] && kernel.placement()[tether_anchor] == scene.placement[tether_anchor],
            "the part that held the owner's copper field stays where it stood");
    require(pad_gap_length(scene.problem, faced, kernel.placement()) <= faced.limit, "the owned part sits within its hold");
    require(std::any_of(result.repairs.begin(), result.repairs.end(),
                        [](const RepairRow& row) {
                            return row.kept && row.level == "3" && row.action.rfind("place U afresh with every part it owns", 0) == 0;
                        }),
            "the repair is the owner seated afresh with the parts it owns");
}

void connector_envelopes_survive_the_export() {
    Scene scene;
    scene.problem.constraints.connectors = fixture::connector_rules;
    const auto jack = scene.footprint("jack", square_variant(fixture::body_half, fixture::passive_pins, false));
    Part& plain = scene.add("J", "one", jack, fixture::north_first);
    plain.connector = true;
    plain.edge = EdgeRule{{0, -1}, {0, 1}, fixture::edge_reach, fixture::north_first.y};
    Part& gripped = scene.add("J", "two", jack, fixture::north_second);
    gripped.connector = true;
    gripped.edge = EdgeRule{{0, -1}, {0, 1}, fixture::edge_reach, fixture::north_first.y};
    gripped.access = fixture::grip_side;
    gripped.access_front = fixture::grip_front;
    gripped.plug_width = fixture::mated_width;
    gripped.mouth = Point{0, -1};
    gripped.plug = PlugRule{{0, -1}, {0, 1}, fixture::plug_depth, fixture::narrow_width, fixture::plug_clear};
    const std::string exported = document_json(scene.problem, scene.placement);
    const Document restored = read_document(schgen::parse_json_text(exported));
    const Part& back = restored.problem.parts.back();
    require(back.access == gripped.access && back.access_front == gripped.access_front && back.plug_width == gripped.plug_width &&
                back.mouth == gripped.mouth,
            "a connector's handling room, mated width and mouth survive the export");
    require(back.plug && back.plug->mouth == gripped.plug->mouth && back.plug->rear_mouth == gripped.plug->rear_mouth &&
                back.plug->depth == gripped.plug->depth && back.plug->width == gripped.plug->width &&
                back.plug->clear_height == gripped.plug->clear_height,
            "a plug path survives the export");
    const Part& front = restored.problem.parts.front();
    require(!front.access && !front.access_front && !front.plug_width && !front.mouth && !front.plug,
            "a connector with no stated envelope comes back with none");
    require(Kernel(restored.problem, restored.placement).violations().size() == Kernel(scene.problem, scene.placement).violations().size(),
            "the restored problem breaches exactly what the original does");
    require(document_json(restored.problem, restored.placement) == exported, "the envelope round trip is lossless");
}

void groups_stay_together() {
    Scene scene;
    const auto smd = scene.footprint("smd", square_variant(fixture::body_half, fixture::passive_pins, false));
    scene.add("A", "one", smd, fixture::cluster_first);
    scene.add("B", "one", smd, fixture::cluster_second);
    scene.add("C", "one", smd, fixture::cluster_third);
    scene.add("D", "one", smd, fixture::cluster_fourth);
    Kernel kernel(scene.problem, scene.placement);
    require(kernel.violations().empty(), "tight group is legal");
    const auto found = kernel.rejection(0, {fixture::first_site, Turn::none, Face::top});
    require(found && found->kind == Breach::dispersion, "a member may not leave its group");
    scene.placement.front().at = fixture::first_site;
    require(has(Kernel(scene.problem, scene.placement).violations(), Breach::dispersion), "dispersed group is reported");
}

void density_adds_a_gap() {
    Scene scene;
    const auto smd = scene.footprint("smd", square_variant(fixture::body_half, fixture::passive_pins, false));
    scene.add("A", "one", smd, fixture::first_site);
    scene.add("B", "two", smd, fixture::abut_site);
    const auto breached = [&] { return has(Kernel(scene.problem, scene.placement).violations(), Breach::spacing); };
    const auto legal = [&] { return Kernel(scene.problem, scene.placement).violations().empty(); };
    require(density_spacing(fixture::dense_level) == 0, "the densest level adds no gap");
    require(density_spacing(fixture::middle_level) == fixture::middle_gap, "level five adds five steps");
    require(density_spacing(fixture::sparse_level) == fixture::sparse_gap, "level one adds nine steps");
    for (const int level : {fixture::below_level, fixture::above_level}) {
        bool refused = false;
        try {
            density_spacing(level);
        } catch (const LayoutError&) {
            refused = true;
        }
        require(refused, "a level outside the scale is refused");
    }
    apply_density(scene.problem, {fixture::dense_level, {}});
    require(scene.problem.parts.front().spacing == 0 && scene.problem.parts.back().spacing == 0 &&
            scene.problem.constraints.spacing_limits.empty(), "the densest level leaves every part as it was");
    require(legal(), "at the densest level touching courtyards stay legal");
    bool unstated = false;
    try {
        apply_density(scene.problem, {});
    } catch (const LayoutError&) {
        unstated = true;
    }
    require(unstated, "a board with no stated level is refused");
    apply_density(scene.problem, {fixture::dense_level, {{"one", fixture::middle_level}}});
    require(scene.problem.parts.front().spacing == fixture::middle_gap && scene.problem.parts.back().spacing == 0,
            "a subsystem's own level sets its parts only");
    require(breached(), "touching courtyards breach the gap of the sparser subsystem");
    scene.placement.back().at = fixture::half_site;
    require(breached(), "a gap smaller than asked is a breach");
    scene.placement.back().at = fixture::gap_site;
    require(legal(), "a gap equal to the one asked is legal");
    {
        Kernel kernel(scene.problem, scene.placement);
        const auto found = kernel.rejection(1, {fixture::half_site, Turn::none, Face::top});
        require(found && found->kind == Breach::spacing, "a move that closes the gap is refused by name");
        require(!kernel.move(1, {fixture::half_site, Turn::none, Face::top}), "the refused move is not made");
        require(kernel.move(1, {fixture::abut_site, Turn::none, Face::bottom}), "the other face keeps no gap");
    }
    scene.placement.back().at = fixture::abut_site;
    scene.placement.back().face = Face::bottom;
    require(legal(), "parts on opposite faces keep no gap");
    scene.placement.back().face = Face::top;
    scene.problem.parts.front().fixed = scene.problem.parts.back().fixed = true;
    require(legal(), "two fixed parts keep no gap");
    scene.problem.parts.front().fixed = scene.problem.parts.back().fixed = false;
    scene.problem.constraints.spacing_limits.push_back({0, 1, fixture::small_gap, "a rule that leaves half a millimetre"});
    require(spacing_between(scene.problem, 0, 1) == fixture::small_gap, "a pair keeps the gap another rule limits it to");
    scene.placement.back().at = fixture::half_site;
    require(legal(), "the limited gap is enough for the pair");
    scene.placement.back().at = fixture::quarter_site;
    require(breached(), "the limited gap is still kept");
    scene.problem.constraints.soft_gaps.push_back(
        {0, 1, {}, fixture::tie_reach, Sense::at_most, "owner of B", true, false, fixture::tie_reach});
    apply_density(scene.problem, {fixture::dense_level, {{"one", fixture::middle_level}}});
    require(scene.problem.constraints.spacing_limits.size() == 1 && scene.problem.constraints.spacing_limits.front().limit == 0 &&
            spacing_between(scene.problem, 0, 1) == 0, "a part keeps no added gap from the part it must stay near");
    scene.placement.back().at = fixture::abut_site;
    require(legal(), "the rule that needs the parts near wins over the gap");
    scene.add("C", "two", smd, fixture::third_site);
    scene.problem.constraints.soft_gaps.push_back(
        {0, 2, {}, fixture::tie_reach, Sense::at_most, "owner of C", true, false, fixture::tie_reach});
    apply_density(scene.problem, {fixture::middle_level, {}});
    require(spacing_between(scene.problem, 1, 2) == 0, "two parts that serve one part keep no gap between them");
    scene.problem.constraints.pad_gaps.push_back(
        {0, 1, {}, fixture::tie_reach, Sense::at_most, "contract of B", true, false, fixture::tie_reach});
    scene.add("E", "two", smd, fixture::fourth_site);
    scene.problem.constraints.pad_gaps.push_back(
        {1, 3, {}, fixture::tie_reach, Sense::at_most, "contract of E", true, false, fixture::tie_reach});
    apply_density(scene.problem, {fixture::middle_level, {}});
    require(spacing_between(scene.problem, 0, 3) == 0, "parts chained into one tied cluster keep no gap inside it");
    require(spacing_between(scene.problem, 2, 3) == fixture::middle_gap, "a part outside the cluster keeps the full gap from it");
    scene.problem.constraints.pad_gaps.clear();
    scene.problem.parts.pop_back();
    scene.placement.pop_back();
    apply_density(scene.problem, {fixture::middle_level, {}});
    scene.placement[1].at = fixture::half_site;
    scene.add("D", "two", smd, fixture::loose_site);
    apply_density(scene.problem, {fixture::middle_level, {}});
    const std::string report = density_report(scene.problem, scene.placement, {fixture::middle_level, {}});
    require(report.find("owner of B") != std::string::npos && report.find("GAPS NOT KEPT: 1") != std::string::npos,
            "the report names the limiting rule and counts the gaps not kept");
    const std::string exported = document_json(scene.problem, scene.placement);
    const Document restored = read_document(schgen::parse_json_text(exported));
    require(restored.problem.parts.front().spacing == fixture::middle_gap &&
            restored.problem.constraints.spacing_limits.size() == scene.problem.constraints.spacing_limits.size() &&
            document_json(restored.problem, restored.placement) == exported, "gaps and their limits survive the export");
    schgen::JsonNode level;
    level.kind = schgen::JsonKind::Number;
    level.number_value = fixture::middle_level;
    require(schgen::density_level(level) == fixture::middle_level, "a whole level is read");
    for (const double wrong : {fixture::fraction_level, static_cast<double>(fixture::below_level), static_cast<double>(fixture::above_level)}) {
        level.number_value = wrong;
        require(!schgen::density_level(level), "a fraction or a level outside the scale is not a level");
    }
    level.kind = schgen::JsonKind::String;
    require(!schgen::density_level(level), "text is not a level");
}

void round_courtyards_keep_the_gap() {
    Scene scene;
    const auto round = scene.footprint("round", round_variant(fixture::round_radius));
    scene.add("H", "one", round, fixture::round_first);
    scene.add("F", "two", round, fixture::round_second);
    require(Kernel(scene.problem, scene.placement).violations().empty(), "discs beside each other are legal when dense");
    apply_density(scene.problem, {fixture::middle_level, {}});
    require(has(Kernel(scene.problem, scene.placement).violations(), Breach::spacing), "discs nearer than the gap breach it");
    require(courtyard_gap(scene.problem, 0, scene.placement.front(), 1, scene.placement.back()) < to_mm(fixture::middle_gap),
            "the measured gap between the discs is below the one asked");
}

Placement checked_walk(bool checking) {
    Scene scene;
    const auto smd = scene.footprint("smd", square_variant(fixture::body_half, fixture::passive_pins, false));
    const auto wide = scene.footprint("wide", square_variant(fixture::wide_half, fixture::passive_pins, true));
    const auto dot = scene.footprint("dot", square_variant(fixture::pad_half, 1, false));
    scene.add("A", "one", smd, fixture::cluster_first);
    scene.add("B", "two", smd, fixture::cluster_second);
    scene.add("C", "three", smd, fixture::cluster_third);
    scene.add("D", "four", smd, fixture::cluster_fourth);
    scene.add("J", "five", wide, fixture::subject_site);
    scene.add("TP", "six", dot, fixture::tap_beside).part_class = schgen::PartClass::test_point;
    const auto signal = scene.net("signal", Category::signal);
    const auto power = scene.net("power", Category::power);
    for (const std::size_t part : {std::size_t{0}, std::size_t{1}, std::size_t{4}, std::size_t{5}}) scene.connect(signal, part);
    scene.connect(power, 2);
    scene.connect(power, 3);
    scene.problem.constraints.taps.push_back({5, 0, static_cast<int>(signal), fixture::construct_reach, "test point on signal"});
    Kernel kernel(scene.problem, scene.placement);
    kernel.set_checking(checking);
    std::mt19937_64 random(fixture::walk_seed);
    const Nm span = 2 * fixture::walk_range / fixture::walk_grid + 1;
    std::optional<Snapshot> saved;
    for (int step = 0; step < fixture::walk_steps; ++step) {
        const std::size_t part = random() % scene.problem.parts.size();
        Pose pose = kernel.placement()[part];
        pose.at = {pose.at.x + (static_cast<Nm>(random() % span) - span / 2) * fixture::walk_grid,
                   pose.at.y + (static_cast<Nm>(random() % span) - span / 2) * fixture::walk_grid};
        pose.turn = static_cast<Turn>(random() % turn_count);
        switch (random() % fixture::walk_actions) {
        case 0: kernel.probe({{part, pose}}); break;
        case 1: kernel.move(part, pose); break;
        case 2:
            if (kernel.parked(part)) kernel.seat(part, pose);
            else if (kernel.movable_alone(part)) kernel.park(part);
            break;
        case 3:
            if (saved) kernel.restore(*saved);
            saved = kernel.snapshot();
            break;
        default: kernel.move_many({{part, pose}, {(part + 1) % scene.problem.parts.size(), kernel.placement()[(part + 1) % scene.problem.parts.size()]}});
        }
    }
    kernel.verify();
    return kernel.placement();
}

void reused_results_match_a_full_recompute() {
    require(checked_walk(true) == checked_walk(false),
            "with every reused shape, cell list and test point stub checked against a full recompute after each step, the walk ends where it ends unchecked");
}

Placement random_walk() {
    Scene scene;
    const auto smd = scene.footprint("smd", square_variant(fixture::body_half, fixture::passive_pins, false));
    const auto wide = scene.footprint("wide", square_variant(fixture::wide_half, fixture::passive_pins, true));
    scene.add("A", "one", smd, fixture::cluster_first);
    scene.add("B", "two", smd, fixture::cluster_second);
    scene.add("C", "three", smd, fixture::cluster_third);
    scene.add("D", "four", smd, fixture::cluster_fourth);
    scene.add("J", "five", wide, fixture::subject_site);
    const auto signal = scene.net("signal", Category::signal);
    const auto power = scene.net("power", Category::power);
    const auto plane = scene.net("plane", Category::plane);
    scene.connect(signal, 0);
    scene.connect(signal, 1);
    scene.connect(signal, 4);
    scene.connect(power, 2);
    scene.connect(power, 3);
    scene.problem.parts[1].pad_nets.back() = static_cast<int>(plane);
    scene.problem.nets[plane].pins.push_back({1, 1});
    scene.problem.parts[2].pad_nets.back() = static_cast<int>(plane);
    scene.problem.nets[plane].pins.push_back({2, 1});
    Kernel kernel(scene.problem, scene.placement);
    require(kernel.violations().empty(), "walk starts legal");
    std::mt19937_64 random(fixture::walk_seed);
    int accepted = 0;
    for (int step = 0; step < fixture::walk_steps; ++step) {
        const std::size_t part = random() % scene.problem.parts.size();
        const Nm span = 2 * fixture::walk_range / fixture::walk_grid + 1;
        const Nm dx = (static_cast<Nm>(random() % span) - span / 2) * fixture::walk_grid;
        const Nm dy = (static_cast<Nm>(random() % span) - span / 2) * fixture::walk_grid;
        Pose pose = kernel.placement()[part];
        pose.at = {pose.at.x + dx, pose.at.y + dy};
        pose.turn = static_cast<Turn>(random() % turn_count);
        if (random() % 2 == 0) pose.face = opposite(pose.face);
        if (!kernel.move(part, pose)) continue;
        ++accepted;
        kernel.verify();
        require(kernel.violations().empty(), "accepted move keeps the scene legal");
    }
    require(accepted > 0, "walk accepted some moves");
    const Wirelength measured = kernel.measured_wirelength();
    require(measured.power + measured.signal == kernel.routed_length(), "incremental airwire equals a full recompute");
    const std::string exported = document_json(scene.problem, kernel.placement());
    const Document restored = read_document(schgen::parse_json_text(exported));
    require(document_json(restored.problem, restored.placement) == exported, "export round trip is lossless");
    require(Kernel(restored.problem, restored.placement).routed_length() == kernel.routed_length(),
            "reloaded problem measures the same airwire");
    bool refused = false;
    try {
        read_document(schgen::parse_json_text("{\"schema\":\"other\"}"));
    } catch (const std::exception&) {
        refused = true;
    }
    require(refused, "foreign document is refused");
    require(measured.plane > 0, "plane net is measured but not tracked");
    return kernel.placement();
}

void walks_repeat_exactly() {
    const Placement first = random_walk(), second = random_walk();
    require(first.size() == second.size(), "walk sizes");
    for (std::size_t index = 0; index < first.size(); ++index)
        require(first[index] == second[index], "two walks with one seed agree");
}

}

void via_sites_stay_clear() {
    Scene scene;
    scene.problem.rules.via_pad = fixture::via_pad;
    scene.problem.rules.via_ground = fixture::via_ground;
    scene.problem.rules.via_hole = fixture::via_hole;
    const auto body = scene.footprint("body", square_variant(fixture::body_half, fixture::passive_pins, false));
    const auto smd = scene.footprint("smd", square_variant(fixture::pad_half, fixture::passive_pins, false));
    scene.add("U", "one", body, fixture::subject_site).via_sites.push_back(fixture::via_site);
    scene.add("C", "two", smd, fixture::via_near, Face::bottom);
    const auto signal = scene.net("signal", Category::signal);
    scene.connect(signal, 1);
    scene.problem.parts.back().pad_nets.assign(scene.problem.parts.back().pad_nets.size(), static_cast<int>(signal));
    require(has(Kernel(scene.problem, scene.placement).violations(), Breach::via_field),
            "a pad on either face inside the clearance of a planned thermal via blocks it");
    scene.placement.back().at = fixture::via_clear;
    const Kernel clear(scene.problem, scene.placement);
    require(!has(clear.violations(), Breach::via_field), "a pad at the via clearance leaves the site free");
    require(clear.rejection(1, {fixture::via_near, Turn::none, Face::bottom})->kind == Breach::via_field,
            "a part may not move onto a planned thermal via");
    scene.problem.rules.via_edge = fixture::via_edge_reach;
    require(!has(Kernel(scene.problem, scene.placement).violations(), Breach::via_field),
            "a planned thermal via exactly at the board-edge keep-back is free");
    scene.problem.rules.via_edge = fixture::via_edge_reach + 1;
    require(has(Kernel(scene.problem, scene.placement).violations(), Breach::via_field),
            "a planned thermal via inside the board-edge keep-back is blocked");
    scene.problem.rules.via_edge = 0;
    scene.placement.back().at = fixture::via_near;
    scene.placement.front().turn = Turn::quarter;
    require(!has(Kernel(scene.problem, scene.placement).violations(), Breach::via_field),
            "the planned vias turn with their owner");
    scene.placement.front().turn = Turn::none;
    scene.problem.rules.via_net = static_cast<int>(signal);
    require(!has(Kernel(scene.problem, scene.placement).violations(), Breach::via_field),
            "a pad on the via net needs only the hole-to-pad distance");
    scene.problem.rules.via_net = no_net;
    scene.placement.front().face = Face::bottom;
    require(!has(Kernel(scene.problem, scene.placement).violations(), Breach::via_field),
            "the planned vias mirror with their owner when it goes to the rear");
    scene.placement.back().at = fixture::via_mirror;
    require(has(Kernel(scene.problem, scene.placement).violations(), Breach::via_field),
            "a pad at the mirrored site blocks it from either face");
}

void parts_wait_off_the_board() {
    Scene scene;
    scene.problem.rules.compare_guard = 1;
    const auto smd = scene.footprint("smd", square_variant(fixture::body_half, fixture::passive_pins, false));
    scene.add("A", "one", smd, fixture::first_site);
    scene.add("B", "two", smd, fixture::crossing_site);
    scene.add("C", "two", smd, fixture::remote_site);
    scene.problem.constraints.pad_gaps.push_back({0, 2, {}, fixture::unit, Sense::at_most, "near"});
    Kernel kernel(scene.problem, scene.placement);
    require(has(kernel.violations(), Breach::overlap) && has(kernel.violations(), Breach::contract),
            "the scene starts with an overlap and a broken tie");
    const Snapshot start = kernel.snapshot();
    kernel.park(1);
    kernel.park(2);
    require(kernel.parked(1) && kernel.parked_count() == 2 && kernel.violations().empty(),
            "a part off the board breaks no rule and binds no neighbour");
    const auto refused = kernel.seat_rejection(1, {fixture::crossing_site, Turn::none, Face::top});
    require(refused && refused->kind == Breach::overlap && !kernel.seat(1, {fixture::crossing_site, Turn::none, Face::top}),
            "a seat is judged by the same rules as a move");
    require(kernel.seat(1, {fixture::cluster_second, Turn::none, Face::top}) && !kernel.parked(1), "a legal seat puts the part on the board");
    const auto far = kernel.seat_rejection(2, {fixture::remote_site, Turn::none, Face::top});
    require(far && far->kind == Breach::contract, "a seat beyond the part's tie is refused");
    const Pose nominal{fixture::crossing_site, Turn::none, Face::top};
    require(kernel.move(2, nominal) && kernel.parked(2) && kernel.placement()[2] == nominal && kernel.violations().empty(),
            "a part off the board rides with a move as a nominal pose and stays off the board until it is seated");
    const Pose forced{fixture::remote_site, Turn::none, Face::top};
    require(kernel.force({{2, forced}}) && kernel.parked(2) && kernel.placement()[2] == forced && kernel.violations().empty(),
            "a forced move carries a waiting part's nominal pose without seating it");
    kernel.restore(start);
    require(kernel.parked_count() == 0 && has(kernel.violations(), Breach::overlap), "a snapshot restores which parts are on the board");
}

void waiting_parts_stay_off_the_board_while_others_move() {
    Scene scene;
    scene.problem.rules.compare_guard = 1;
    const auto smd = scene.footprint("smd", square_variant(fixture::pad_half, fixture::passive_pins, false));
    scene.add("A", "one", smd, fixture::first_site);
    scene.add("B", "two", smd, fixture::remote_site);
    scene.add("C", "three", smd, fixture::subject_site);
    const auto signal = scene.net("signal", Category::signal);
    for (std::size_t part = 0; part < scene.problem.parts.size(); ++part) scene.connect(signal, part);
    Kernel kernel(scene.problem, scene.placement);
    kernel.park(1);
    const Pose waiting = kernel.placement()[1];
    const DrawReport drawn = draw_in(kernel);
    require(kernel.parked(1) && kernel.placement()[1] == waiting, "a part waiting off the board is left for its own seater");
    require(drawn.clusters == scene.problem.parts.size() - 1, "only parts on the board are drawn in");
    require(kernel.violations().empty(), "drawing the others in breaks no rule");
}

void owned_parts_are_seated_by_rule() {
    Scene scene;
    scene.problem.rules.compare_guard = 1;
    const auto strip = scene.footprint("strip", strip_variant());
    const auto small = scene.footprint("small", square_variant(fixture::pad_half, fixture::passive_pins, false));
    scene.add("U", "one", strip, fixture::subject_site);
    scene.add("C", "one", small, fixture::remote_site);
    scene.add("R", "one", small, fixture::cluster_first);
    PadGap first{0, 1, {1}, fixture::unit, Sense::at_most, "owner of C", true, false, fixture::unit};
    PadGap second{0, 2, {1}, 2 * fixture::unit, Sense::at_most, "owner of R", true, false, 2 * fixture::unit};
    scene.problem.constraints.soft_gaps = {first, second};
    first.source = "hold of C";
    second.source = "hold of R";
    scene.problem.constraints.pad_gaps = {first, second};
    scene.problem.ownership = {{Tie::none, std::nullopt}, {Tie::authored, 0}, {Tie::authored, 0}};
    Kernel kernel(scene.problem, scene.placement);
    require(kernel.violations().size() == 2, "both owned parts start beyond their ties");
    const ConstructReport report = construct_owned(kernel, fixture::construct_pitch, fixture::construct_reach, false);
    require(report.taken == 2 && report.seated == 2 && report.unseated.empty() && report.returned == 0,
            "the constructor seats every owned part");
    require(kernel.parked_count() == 0 && kernel.violations().empty(), "the constructed placement breaks no rule");
    require(kernel.placement()[0] == scene.placement[0], "the owner keeps its place");
    require(pad_gap_length(scene.problem, first, kernel.placement()) <= first.limit &&
                pad_gap_length(scene.problem, second, kernel.placement()) <= second.limit,
            "each part sits within its tie");
    require(report.length_after <= report.length_before, "the constructed placement is no longer in wire");
    const std::vector<char> under = owned_under(scene.problem, 0);
    require(under == std::vector<char>{0, 1, 1}, "the parts under an owner are the ones it owns, not the owner");
    require(owned_under(scene.problem, 1) == std::vector<char>{0, 0, 0}, "an owned part with nothing tied to it has nothing under it");
    Kernel scoped(scene.problem, scene.placement);
    const std::vector<char> only{0, 1, 0};
    const ConstructReport part = construct_owned(scoped, fixture::construct_pitch, fixture::construct_reach, false, &only);
    require(part.taken == 1 && part.seated == 1 && scoped.placement()[2] == scene.placement[2],
            "a scoped constructor seats only the parts it is given and leaves the others where they stand");
    require(pad_gap_length(scene.problem, first, scoped.placement()) <= first.limit, "the scoped part sits within its tie");
}

void heavy_current_paths_tie_series_parts_in_order() {
    Scene scene;
    const auto two = scene.footprint("two", square_variant(fixture::pad_half, fixture::passive_pins, false));
    const auto one = scene.footprint("one", square_variant(fixture::pad_half, 1, false));
    scene.add("J1", "path", one, fixture::first_site).connector = true;
    scene.add("F", "path", two, fixture::subject_site);
    scene.add("Q", "path", two, fixture::core_site);
    scene.add("J2", "path", one, fixture::remote_site).connector = true;
    scene.add("C", "path", two, fixture::cluster_first);
    scene.add("U", "path", one, fixture::cluster_second);
    const auto inlet = scene.net("in", Category::power), middle = scene.net("mid", Category::power), outlet = scene.net("out", Category::power);
    const auto pin = [&](std::size_t part, std::size_t pad, std::size_t net) {
        scene.problem.parts[part].pad_nets[pad] = static_cast<int>(net);
        scene.problem.nets[net].pins.push_back({part, pad});
    };
    pin(0, 0, inlet);
    pin(1, 0, inlet);
    pin(1, 1, middle);
    pin(2, 0, middle);
    pin(2, 1, outlet);
    pin(3, 0, outlet);
    pin(4, 0, middle);
    pin(5, 0, middle);
    const std::map<std::string, double> heavy{{"J1.1", fixture::heavy_amps}, {"F.1", -fixture::heavy_amps}, {"F.2", fixture::heavy_amps},
                                              {"Q.1", -fixture::heavy_amps}, {"Q.2", fixture::heavy_amps}, {"J2.1", -fixture::heavy_amps},
                                              {"U.1", -fixture::light_amps}};
    Intent intent;
    intent.claims.push_back({2, 5, {0}, fixture::tie_reach, "sense"});
    const std::vector<char> free(scene.problem.parts.size(), 0);
    const auto links = heavy_paths(scene.problem, intent, {heavy, {}, fixture::power_track, fixture::outer_copper, fixture::tap_limit, fixture::sense_limit}, free);
    const auto linked = [&](std::size_t owner, std::size_t part) {
        return std::any_of(links.begin(), links.end(), [&](const Claim& link) { return link.owner == owner && link.part == part; });
    };
    require(links.size() == 4 && linked(0, 1) && linked(1, 2) && linked(3, 2),
            "each series part is tied to its neighbours on the heavy path, starting from the connector ends");
    require(linked(2, 5), "the part that serves a path part by an authored claim follows the path part");
    require(!std::any_of(links.begin(), links.end(), [](const Claim& link) { return link.part == 4 || link.part == 0 || link.part == 3; }),
            "a part that carries no current on the path and the connector ends are never moved by a path tie");
    std::map<std::string, double> light;
    for (const auto& [name, amps] : heavy) light[name] = amps > 0 ? fixture::light_amps : -fixture::light_amps;
    require(heavy_paths(scene.problem, intent, {light, {}, fixture::power_track, fixture::outer_copper, fixture::tap_limit, fixture::sense_limit}, free).empty(),
            "a current that fits the power class track ties nothing");
    std::vector<char> looped = free;
    looped[2] = 1;
    const auto kept_out = heavy_paths(scene.problem, intent, {heavy, {}, fixture::power_track, fixture::outer_copper, fixture::tap_limit, fixture::sense_limit}, looped);
    require(std::none_of(kept_out.begin(), kept_out.end(), [](const Claim& link) { return link.part == 2 || link.owner == 2; }),
            "a part whose place a regulator loop or a placement contract already sets is left to those rules");
    Problem owned = scene.problem;
    intent.paths = links;
    derive_ownership(owned, scene.placement, {fixture::tap_limit, fixture::land_spill, fixture::tie_reach}, intent);
    require(owned.ownership[1].tie == Tie::path && owned.ownership[2].tie == Tie::path && owned.ownership[5].tie == Tie::path,
            "a part on the path is owned by the path, not by its rail or its authored claim");
    require(std::count_if(owned.constraints.soft_gaps.begin(), owned.constraints.soft_gaps.end(), [](const PadGap& rule) { return rule.path; }) == 4,
            "every path tie is a preference the gathering pass reads");
}

void heavy_paths_cross_sheets_and_pull_kelvin_sensors() {
    Scene scene;
    const auto two = scene.footprint("two", square_variant(fixture::pad_half, fixture::passive_pins, false));
    const auto pinned = scene.footprint("pinned", square_variant(fixture::pad_half, 1, true));
    scene.add("J1", "inlet", pinned, fixture::first_site).connector = true;
    scene.add("F", "fuse", two, fixture::subject_site);
    scene.add("Q", "switch", two, fixture::core_site);
    scene.add("J2", "outlet", pinned, fixture::remote_site).connector = true;
    scene.add("U", "monitor", two, fixture::sensor_site);
    const auto inlet = scene.net("in", Category::power), middle = scene.net("mid", Category::power), outlet = scene.net("out", Category::power);
    const auto pin = [&](std::size_t part, std::size_t pad, std::size_t net) {
        scene.problem.parts[part].pad_nets[pad] = static_cast<int>(net);
        scene.problem.nets[net].pins.push_back({part, pad});
    };
    pin(0, 0, inlet);
    pin(1, 0, inlet);
    pin(1, 1, middle);
    pin(2, 0, middle);
    pin(2, 1, outlet);
    pin(3, 0, outlet);
    pin(4, 0, middle);
    pin(4, 1, outlet);
    const std::map<std::string, double> heavy{{"J1.1", fixture::heavy_amps}, {"F.1", -fixture::heavy_amps}, {"F.2", fixture::heavy_amps},
                                              {"Q.1", -fixture::heavy_amps}, {"Q.2", fixture::heavy_amps}, {"J2.1", -fixture::heavy_amps}};
    const std::map<std::string, std::string> taps{{"U.1", "Q.1"}, {"U.2", "Q.2"}};
    Intent intent;
    intent.claims.push_back({2, 4, {0}, fixture::tie_reach, "sense"});
    const std::vector<char> free(scene.problem.parts.size(), 0);
    const auto links = heavy_paths(scene.problem, intent, {heavy, taps, fixture::power_track, fixture::outer_copper, fixture::tap_limit, fixture::sense_limit}, free);
    const auto link = [&](std::size_t owner, std::size_t part) {
        return std::find_if(links.begin(), links.end(), [&](const Claim& item) { return item.owner == owner && item.part == part; });
    };
    require(link(1, 2) != links.end() && link(1, 2)->part_names == std::vector<std::size_t>{0} && link(1, 2)->same_face,
            "series parts of different sheets are tied on their heavy net, current-carrying pad to current-carrying pad, on one face");
    require(link(0, 1) != links.end() && !link(0, 1)->same_face, "a tie to a through-hole connector end leaves the face to the path");
    require(link(2, 4) != links.end() && link(2, 4)->reach == fixture::sense_limit && link(2, 4)->same_face &&
                link(2, 4)->names == std::vector<std::size_t>({0, 1}) && link(2, 4)->part_names == std::vector<std::size_t>({0, 1}),
            "a part that senses across a path part is tied to the pads it senses at, on their face, within the sense reach");
    require(std::count_if(links.begin(), links.end(), [](const Claim& item) { return item.part == 4; }) == 1,
            "the sense tie replaces the reversed authored claim of the same pair");
    std::vector<char> held = free;
    held[4] = 1;
    const auto unmoved = heavy_paths(scene.problem, intent, {heavy, taps, fixture::power_track, fixture::outer_copper, fixture::tap_limit, fixture::sense_limit}, held);
    require(std::none_of(unmoved.begin(), unmoved.end(), [](const Claim& item) { return item.part == 4 && item.reach == fixture::sense_limit; }),
            "a sensing part whose place a regulator loop or a placement contract sets is left to those rules");
    Intent tied;
    tied.paths = links;
    Problem owned = scene.problem;
    derive_ownership(owned, scene.placement, {fixture::tap_limit, fixture::land_spill, fixture::tie_reach}, tied);
    const auto rule = std::find_if(owned.constraints.soft_gaps.begin(), owned.constraints.soft_gaps.end(),
                                   [](const PadGap& gap) { return gap.path && gap.anchor == 2 && gap.member == 4; });
    require(rule != owned.constraints.soft_gaps.end() && rule->same_face && rule->member_names == std::vector<std::size_t>({0, 1}),
            "the sense tie becomes a same-face preference measured between the sensed and the sensing pads");
}

void path_faces_follow_held_parts_then_area() {
    Scene scene;
    const auto wide = scene.footprint("wide", square_variant(fixture::wide_half, 1, false));
    const auto small = scene.footprint("small", square_variant(fixture::pad_half, 1, false));
    const auto pinned = scene.footprint("pinned", square_variant(fixture::wide_half, 1, true));
    scene.add("J", "path", pinned, fixture::first_site, Face::bottom).connector = true;
    scene.add("A", "path", wide, fixture::subject_site);
    scene.add("B", "path", small, fixture::core_site, Face::bottom);
    scene.add("C", "path", small, fixture::remote_site, Face::bottom);
    scene.add("X", "other", small, fixture::cluster_first);
    for (const auto& [anchor, member] : {std::pair<std::size_t, std::size_t>{0, 1}, {1, 2}, {2, 3}}) {
        PadGap link{anchor, member, {0}, fixture::tap_limit, Sense::at_most, "path", true, false, fixture::tap_limit};
        link.path = true;
        scene.problem.constraints.soft_gaps.push_back(link);
    }
    const auto groups = path_groups(scene.problem);
    require(groups.size() == 1 && groups.front() == std::vector<std::size_t>({0, 1, 2, 3}), "the parts joined by path ties form one path");
    require(face_neutral(scene.problem, 0) && !face_neutral(scene.problem, 1), "a part with only through-hole pads is on neither face");
    require(path_face(scene.problem, scene.placement, groups.front()) == Face::top,
            "with no part held to a face, the path takes the face of the larger courtyard area, the through-hole connector not counted");
    scene.problem.parts[3].top_only = true;
    require(path_face(scene.problem, scene.placement, groups.front()) == Face::top, "a part held to the top face takes its path there");
    scene.problem.parts[3].top_only = false;
    scene.problem.parts[2].fixed = true;
    require(path_face(scene.problem, scene.placement, groups.front()) == Face::bottom, "a fixed surface-mount part takes its path to its face");
    scene.problem.parts[3].top_only = true;
    bool refused = false;
    try {
        path_face(scene.problem, scene.placement, groups.front());
    } catch (const LayoutError&) {
        refused = true;
    }
    require(refused, "a path with parts held to both faces fails loudly");
}

void path_unit_brings_a_path_to_one_face() {
    Scene scene;
    const auto small = scene.footprint("small", square_variant(fixture::pad_half, 1, false));
    const auto pinned = scene.footprint("pinned", square_variant(fixture::pad_half, 1, true));
    scene.add("J", "path", pinned, fixture::tap_owner).fixed = true;
    scene.add("F", "path", small, fixture::tap_beside);
    scene.add("Q", "path", small, fixture::rear_site, Face::bottom);
    const auto inlet = scene.net("in", Category::power), middle = scene.net("mid", Category::power);
    scene.connect(inlet, 0);
    scene.connect(inlet, 1);
    scene.connect(middle, 2);
    for (const auto& [anchor, member] : {std::pair<std::size_t, std::size_t>{0, 1}, {1, 2}}) {
        PadGap link{anchor, member, {0}, fixture::tap_limit, Sense::at_most, "heavy-current path", true, false, fixture::tap_limit};
        link.path = true;
        link.same_face = anchor != 0;
        link.member_names = {0};
        scene.problem.constraints.soft_gaps.push_back(link);
    }
    Kernel kernel(scene.problem, scene.placement);
    require(start_debt(kernel) > 0, "a path split over two faces is a staged breach");
    const std::string report = seat_path_units(kernel, default_squeeze()).report;
    require(kernel.placement()[2].face == Face::top && kernel.placement()[1].face == Face::top &&
                pad_gap_length(scene.problem, scene.problem.constraints.soft_gaps.back(), kernel.placement()) <= fixture::tap_limit &&
                report.find("on the top face") != std::string::npos,
            "the path unit seats every surface-mount part of a path on the path's face, beside the part it links to: " + report);
    require(start_debt(kernel) == 0, "a path on one face leaves no staged breach");
}

void path_ties_measure_named_pads_of_both_parts() {
    Scene scene;
    const auto strip = scene.footprint("strip", strip_variant());
    scene.add("A", "path", strip, fixture::subject_site);
    scene.add("B", "path", strip, fixture::beside_site);
    PadGap rule{0, 1, {0}, fixture::tap_limit, Sense::at_most, "heavy-current path", true, false, fixture::tap_limit};
    rule.path = true;
    const Nm any = squared_pad_gap(scene.problem, rule, scene.placement[0], scene.placement[1]);
    rule.member_names = {0};
    const Nm named = squared_pad_gap(scene.problem, rule, scene.placement[0], scene.placement[1]);
    require(named > any, "a tie that names the member's pads is measured to those pads only, not to the nearest pad of the member");
    scene.problem.constraints.soft_gaps.push_back(rule);
    const std::string exported = document_json(scene.problem, scene.placement);
    const Document restored = read_document(schgen::parse_json_text(exported));
    require(restored.problem.constraints.soft_gaps.front().member_names == rule.member_names, "the member's pads survive the problem document");
    Kernel kernel(scene.problem, scene.placement);
    const auto margins = kernel.margins();
    const auto soft = std::find_if(margins.begin(), margins.end(), [](const auto& margin) { return margin.kind == "soft_gap"; });
    require(soft != margins.end() && std::fabs(soft->value + std::sqrt(static_cast<double>(named)) - static_cast<double>(fixture::tap_limit)) <= 1,
            "the kernel measures the same named pads");
}

void path_units_cut_between_edges_and_leave_held_subsystems() {
    Scene scene;
    const auto small = scene.footprint("small", square_variant(fixture::pad_half, 1, false));
    const auto pinned = scene.footprint("pinned", square_variant(fixture::pad_half, 1, true));
    scene.add("J1", "inlet", pinned, fixture::west_end).connector = true;
    scene.add("A", "fuse", small, fixture::west_part);
    scene.add("B", "switch", small, fixture::east_part);
    scene.add("J2", "outlet", pinned, fixture::east_end).connector = true;
    const auto link = [&](std::size_t anchor, std::size_t member, Nm track) {
        PadGap rule{anchor, member, {0}, fixture::tap_limit, Sense::at_most, "heavy-current path", true, false, fixture::tap_limit};
        rule.path = true;
        rule.same_face = !face_neutral(scene.problem, anchor) && !face_neutral(scene.problem, member);
        rule.member_names = {0};
        rule.track = track;
        scene.problem.constraints.soft_gaps.push_back(rule);
    };
    link(0, 1, fixture::wide_track);
    link(1, 2, fixture::narrow_track);
    link(3, 2, fixture::wide_track);
    {
        Kernel kernel(scene.problem, scene.placement);
        const PathSeating seating = seat_path_units(kernel, default_squeeze());
        require(seating.cut == std::vector<std::pair<std::size_t, std::size_t>>{{1, 2}} && seating.report.find("cut A -> B") != std::string::npos,
                "a path held at connectors on two edges is cut at the link whose current needs the narrowest track: " + seating.report);
        require(pad_gap_length(scene.problem, scene.problem.constraints.soft_gaps[0], kernel.placement()) <= fixture::tap_limit &&
                    pad_gap_length(scene.problem, scene.problem.constraints.soft_gaps[2], kernel.placement()) <= fixture::tap_limit,
                "each side of the cut is seated at its own connector: " + seating.report);
        const Problem kept = without_cut(scene.problem, seating.cut);
        require(kept.constraints.soft_gaps.size() == 2 && path_groups(kept).size() == 2, "the cut link leaves the problem and splits the path");
    }
    Scene home;
    const auto part = home.footprint("small", square_variant(fixture::pad_half, 1, false));
    const auto pin = home.footprint("pinned", square_variant(fixture::pad_half, 1, true));
    home.add("J", "path", pin, fixture::west_end).connector = true;
    home.add("F", "path", part, fixture::west_part);
    home.add("X", "home", part, fixture::cluster_first);
    for (const Point at : {fixture::cluster_second, fixture::cluster_third, fixture::cluster_fourth}) home.add("H", "home", part, at);
    for (const auto& [anchor, member, track] : {std::tuple<std::size_t, std::size_t, Nm>{0, 1, fixture::wide_track}, {1, 2, fixture::narrow_track}}) {
        PadGap rule{anchor, member, {0}, fixture::tap_limit, Sense::at_most, "heavy-current path", true, false, fixture::tap_limit};
        rule.path = true;
        rule.same_face = anchor != 0;
        rule.member_names = {0};
        rule.track = track;
        home.problem.constraints.soft_gaps.push_back(rule);
    }
    Kernel kernel(home.problem, home.placement);
    const PathSeating seating = seat_path_units(kernel, default_squeeze());
    require(seating.cut == std::vector<std::pair<std::size_t, std::size_t>>{{1, 2}} && seating.report.find("held to its own subsystem (home)") != std::string::npos &&
                kernel.placement()[2].at == fixture::cluster_first,
            "a path part its own subsystem's spread holds elsewhere leaves the unit and stays with its subsystem: " + seating.report);
}

void warm_start_repairs_only_what_the_rules_reject() {
    Scene scene;
    const auto small = scene.footprint("small", square_variant(fixture::pad_half, 1, false));
    scene.add("A", "one", small, fixture::first_site);
    scene.add("B", "one", small, fixture::subject_site);
    scene.add("C", "two", small, fixture::core_site);
    scene.add("D", "two", small, fixture::remote_site);
    const auto net = scene.net("joined", Category::signal);
    for (std::size_t part = 0; part < scene.problem.parts.size(); ++part) scene.connect(net, part);
    require(Kernel(scene.problem, scene.placement).violations().empty(), "the fixture placement keeps every rule");
    const LaidProblem kept = warm_problem(scene.problem, scene.placement, scene.problem, scene.placement);
    require(kept.placement == scene.placement && kept.result.convergence.find("0 parts moved") != std::string::npos,
            "a saved placement that keeps every rule comes back unchanged: " + kept.result.convergence);
    Placement broken = scene.placement;
    broken[1].at = fixture::crossing_site;
    require(!Kernel(scene.problem, broken).violations().empty(), "the broken placement breaks a rule");
    const LaidProblem mended = warm_problem(scene.problem, scene.placement, scene.problem, broken);
    require(Kernel(scene.problem, mended.placement).violations().empty() && mended.placement[2] == broken[2] && mended.placement[3] == broken[3] &&
                (mended.placement[0] == broken[0]) != (mended.placement[1] == broken[1]),
            "a saved placement with one rule broken has only one of the two parts that break it moved: " + mended.result.convergence);
    Problem changed = scene.problem;
    changed.nets[net].name = "renamed";
    bool refused = false;
    try {
        warm_problem(changed, scene.placement, scene.problem, scene.placement);
    } catch (const LayoutError& error) {
        refused = std::string(error.what()).find("does not match") != std::string::npos;
    }
    require(refused, "a saved placement of a board whose nets changed is refused loudly");
}

void path_unit_seats_a_part_beside_what_stays() {
    Scene scene;
    const auto small = scene.footprint("small", square_variant(fixture::pad_half, 1, false));
    scene.add("J", "path", small, fixture::tap_owner).fixed = true;
    scene.add("F", "path", small, fixture::remote_site);
    const auto net = scene.net("heavy", Category::power);
    scene.connect(net, 0);
    scene.connect(net, 1);
    PadGap link{0, 1, {0}, fixture::tap_limit, Sense::at_most, "heavy-current path from J to F", true, false, fixture::tap_limit};
    link.path = true;
    scene.problem.constraints.soft_gaps.push_back(link);
    {
        Kernel kernel(scene.problem, scene.placement);
        const std::string report = seat_path_units(kernel, default_squeeze()).report;
        require(report.find("over its reach") == std::string::npos && report.find("LEFT") == std::string::npos &&
                pad_gap_length(scene.problem, link, kernel.placement()) <= fixture::tap_limit,
                "the path unit seats a far path part within reach of the part that stays in place: " + report);
    }
    scene.problem.parts[1].spacing = fixture::construct_reach;
    Kernel kernel(scene.problem, scene.placement);
    const std::string report = seat_path_units(kernel, default_squeeze()).report;
    require(report.find("J -> F") != std::string::npos && report.find("over its reach of 3.0 mm") != std::string::npos,
            "a link that cannot be brought within reach is named in the report with its reach: " + report);
}

void test_points_keep_no_added_gap_from_their_net() {
    Scene scene;
    const auto small = scene.footprint("small", square_variant(fixture::pad_half, 1, false));
    scene.add("U", "one", small, fixture::tap_owner);
    scene.add("R", "one", small, fixture::tap_mate);
    scene.add("TP", "two", small, fixture::tap_beside).part_class = schgen::PartClass::test_point;
    scene.add("X", "three", small, fixture::remote_site);
    const auto net = scene.net("probed", Category::signal);
    for (std::size_t part = 0; part < 3; ++part) scene.connect(net, part);
    scene.problem.constraints.taps.push_back({2, 0, static_cast<int>(net), fixture::tap_limit, "test point on probed"});
    apply_density(scene.problem, {fixture::sparse_level, {}});
    require(spacing_between(scene.problem, 2, 0) == 0 && spacing_between(scene.problem, 2, 1) == 0,
            "a test point keeps no added gap from the parts of the net it probes");
    require(spacing_between(scene.problem, 2, 3) == fixture::sparse_gap, "a test point keeps the full gap from a part off its net");
    require(Kernel(scene.problem, scene.placement).violations().empty(),
            "at the sparsest level a test point beside a pad of its net within the stub limit is legal");
}

void test_points_stay_on_their_net() {
    Scene scene;
    scene.problem.rules.compare_guard = 1;
    const auto small = scene.footprint("small", square_variant(fixture::pad_half, 1, false));
    scene.add("U", "one", small, fixture::tap_owner);
    scene.add("R", "one", small, fixture::tap_mate);
    scene.add("TP", "two", small, fixture::remote_site).part_class = schgen::PartClass::test_point;
    const auto net = scene.net("probed", Category::signal);
    for (std::size_t part = 0; part < scene.problem.parts.size(); ++part) scene.connect(net, part);
    scene.problem.constraints.taps.push_back({2, 0, static_cast<int>(net), fixture::tap_limit, "test point on probed"});
    const auto stubs = [&](Point at) {
        Placement placement = scene.placement;
        placement[2].at = at;
        const auto found = Kernel(scene.problem, placement).violations();
        return std::count_if(found.begin(), found.end(), [](const Violation& item) { return item.kind == Breach::stub; });
    };
    require(stubs(fixture::remote_site) == 1, "a test point far from every pad of its net is one stub breach");
    require(stubs(fixture::tap_beside) == 0, "a test point within its limit of a pad of its net is legal");
    require(stubs(fixture::tap_between) == 0, "a test point on the path between two pads of its net is legal however far from both");
    require(stubs(fixture::tap_astray) == 1, "a test point off the path and beyond its limit is a breach");
    scene.placement[2].at = fixture::tap_beside;
    Kernel kernel(scene.problem, scene.placement);
    const auto refused = kernel.rejection(0, {fixture::remote_site, Turn::none, Face::top});
    require(refused && refused->kind == Breach::stub && refused->other == 2, "a part may not move away from a test point that sits on its pad");
    Kernel moving(scene.problem, scene.placement);
    require(!moving.move(0, {fixture::remote_site, Turn::none, Face::top}) && moving.violations().empty(),
            "a move that carries a part away from the test point on its pad is refused, not taken");
    require(!moving.move_many({{0, {fixture::remote_site, Turn::none, Face::top}}, {1, {fixture::tap_astray, Turn::none, Face::top}}}) &&
                moving.violations().empty(),
            "a joint move that strands the test point of its parts' net is refused");
    Placement stranded = scene.placement;
    stranded[2].at = fixture::remote_site;
    Kernel loose(scene.problem, stranded);
    require(loose.move(1, {fixture::tap_astray, Turn::none, Face::top}), "a part may move when the test point of its net was already off its limit");
    const TapFigure figure = kernel.tap_figure(scene.problem.constraints.taps.front());
    require(figure.met && figure.stub && figure.nearest == 0 && figure.detour, "the figures name the nearest pad and give stub and detour");
    kernel.park(2);
    require(kernel.violations().empty() && !kernel.rejection(0, {fixture::remote_site, Turn::none, Face::top}),
            "a test point off the board breaks no rule and holds no part");
    scene.problem.nets[net].category = Category::signal;
    scene.problem.parts[1].part_class = schgen::PartClass::test_point;
    Placement lone = scene.placement;
    lone[0].at = fixture::remote_site;
    const auto alone = Kernel(scene.problem, lone).violations();
    require(std::count_if(alone.begin(), alone.end(), [](const Violation& item) { return item.kind == Breach::stub; }) == 1,
            "another test point is not a pad a test point may sit beside");
}

void plug_paths_stay_clear() {
    const auto kinds = [](const Scene& scene) { return Kernel(scene.problem, scene.placement).violations(); };
    Scene scene;
    scene.problem.rules.compare_guard = 1;
    const auto body = scene.footprint("body", square_variant(fixture::body_half, fixture::passive_pins, false));
    scene.add("BT", "one", body, fixture::subject_site).plug =
        PlugRule{{-1, 0}, {1, 0}, fixture::plug_depth, 0, fixture::plug_clear};
    scene.add("J", "two", body, fixture::in_path_site).height = fixture::tall_height;
    const auto found = kinds(scene);
    require(found.size() == 1 && found.front().kind == Breach::plug_path && found.front().part == 0 && found.front().other == 1,
            "a tall part in the path is one breach, named from the part that is entered");
    scene.problem.parts.back().height = fixture::low_height;
    require(kinds(scene).empty(), "a part below the clear height may stand in the path");
    scene.problem.parts.back().height = fixture::plug_clear;
    require(kinds(scene).empty(), "a part exactly as tall as the clear height may stand in the path");
    scene.problem.parts.back().height.reset();
    require(has(kinds(scene), Breach::plug_path), "a part of unknown height blocks the path");
    scene.placement.back().face = Face::bottom;
    require(kinds(scene).empty(), "a part on the other face is not in the path");
    scene.placement.back().face = Face::top;
    scene.problem.parts.back().height = fixture::tall_height;
    scene.placement.front().turn = Turn::half;
    require(kinds(scene).empty(), "the path turns with the part");
    scene.placement.front().turn = Turn::none;
    scene.placement.back().at = fixture::beside_path_site;
    require(has(kinds(scene), Breach::plug_path), "the path is as wide as the body when no width is stated");
    scene.problem.parts.front().plug->width = fixture::narrow_width;
    require(kinds(scene).empty(), "a stated width narrows the path about the middle of the body");
    scene.problem.parts.front().plug->width = 0;
    scene.placement.back().at = fixture::remote_site;
    {
        Kernel kernel(scene.problem, scene.placement);
        require(kernel.violations().empty(), "the scene is legal with the tall part away");
        const auto entering = kernel.rejection(1, {fixture::in_path_site, Turn::none, Face::top});
        require(entering && entering->kind == Breach::plug_path && entering->other == 0, "a tall part may not move into the path");
        require(!kernel.move(1, {fixture::in_path_site, Turn::none, Face::top}), "the move into the path is refused");
        require(!kernel.rejection(1, {fixture::in_path_site, Turn::none, Face::bottom}), "it may pass on the other face");
        const auto leaving = kernel.rejection(0, {fixture::near_west_site, Turn::none, Face::top});
        require(leaving && leaving->kind == Breach::plug_path && leaving->other == 0, "the path may not run off the board");
        require(!kernel.rejection(0, {fixture::near_west_site, Turn::half, Face::top}), "turned inward the same seat is legal");
        kernel.park(1);
        const auto seating = kernel.seat_rejection(1, {fixture::in_path_site, Turn::none, Face::top});
        require(seating && seating->kind == Breach::plug_path, "a seat in the path is refused like a move");
        kernel.park(0);
        require(kernel.seat(1, {fixture::in_path_site, Turn::none, Face::top}), "with the entered part off the board its path binds nobody");
        const auto arriving = kernel.seat_rejection(0, {fixture::subject_site, Turn::none, Face::top});
        require(arriving && arriving->kind == Breach::plug_path && arriving->other == 1,
                "the entered part may not be seated with its path across a tall part");
    }
    {
        Scene edge;
        edge.add("J", "one", edge.footprint("jack", square_variant(fixture::body_half, fixture::passive_pins, false)), fixture::west_edge_site);
        Part& jack = edge.problem.parts.back();
        jack.plug = PlugRule{{-1, 0}, {1, 0}, fixture::plug_depth, 0, fixture::plug_clear};
        require(has(kinds(edge), Breach::plug_path), "a path off the board is a breach for a part that is not edge-mounted");
        jack.connector = true;
        jack.edge = EdgeRule{{-1, 0}, {1, 0}, fixture::edge_reach, fixture::west_edge_site.x};
        require(kinds(edge).empty(), "an edge-mounted part with its mouth off the board keeps its path outside");
    }
    {
        Scene module;
        module.problem.board.module_body = fixture::module_core;
        module.add("BT", "one", module.footprint("body", square_variant(fixture::body_half, fixture::passive_pins, false)),
                   fixture::by_module_site)
            .plug = PlugRule{{-1, 0}, {1, 0}, fixture::plug_depth, 0, fixture::plug_clear};
        require(has(kinds(module), Breach::plug_path), "the module body blocks a path that runs under it");
        module.placement.front().turn = Turn::half;
        require(kinds(module).empty(), "turned away from the module the path is clear");
    }
    {
        Scene bad;
        bad.add("BT", "one", bad.footprint("body", square_variant(fixture::body_half, fixture::passive_pins, false)), fixture::subject_site).plug =
            PlugRule{{-1, 0}, {1, 0}, 0, 0, fixture::plug_clear};
        bool threw = false;
        try {
            Kernel kernel(bad.problem, bad.placement);
        } catch (const LayoutError&) {
            threw = true;
        }
        require(threw, "a plug path without a depth is refused");
    }
    require(std::string(breach_name(Breach::plug_path)) == "plug_path", "the breach has a name");
}

void blocked_plug_paths_are_repaired() {
    Scene scene;
    scene.problem.rules.compare_guard = 1;
    const auto body = scene.footprint("body", square_variant(fixture::body_half, fixture::passive_pins, false));
    scene.add("BT", "one", body, fixture::subject_site).plug =
        PlugRule{{-1, 0}, {1, 0}, fixture::plug_depth, 0, fixture::plug_clear};
    scene.add("J", "two", body, fixture::in_path_site).height = fixture::tall_height;
    scene.problem.ownership.assign(scene.problem.parts.size(), {Tie::none, std::nullopt});
    Kernel kernel(scene.problem, scene.placement);
    require(has(kernel.violations(), Breach::plug_path), "the placement handed over has a blocked path");
    StageResult result;
    repair_start(kernel, default_squeeze(), result, [](bool) {});
    require(kernel.violations().empty(), "the repair clears the path and breaks nothing else");
    require(result.inherited == 1, "the blocked path is counted among the breaches handed over");
    require(std::any_of(result.repairs.begin(), result.repairs.end(),
                        [](const RepairRow& row) { return row.kept && row.rule == "plug path" && row.before == 1 && row.after == 0; }),
            "the kept step is reported against the plug path");
}

void pin_exits_stay_clear() {
    const Nm unit = fixture::unit;
    const Nm chip_half = 2 * unit, pin_reach = 2 * unit / 5, pin_half = unit / 8, pin_pitch = unit / 2, dot_half = unit / 5, dot_body = 3 * unit / 10;
    const int side_pins = 4;
    Variant chip;
    chip.gate_box = {-chip_half, -chip_half, chip_half, chip_half};
    chip.body_box = chip.gate_box;
    chip.court_boxes.push_back(chip.gate_box);
    for (const Nm side : {Nm{-1}, Nm{1}})
        for (int pin = 0; pin < side_pins; ++pin) {
            const Point centre{side * chip_half, -3 * pin_pitch / 2 + pin * pin_pitch};
            const Box box{centre.x - pin_reach, centre.y - pin_half, centre.x + pin_reach, centre.y + pin_half};
            chip.pads.push_back({std::to_string(chip.pads.size() + 1), centre, box, false, 0});
            chip.pad_hull = chip.pad_hull ? united(*chip.pad_hull, box) : box;
        }
    index_names(chip);
    Variant dot;
    dot.gate_box = {-dot_body, -dot_body, dot_body, dot_body};
    dot.body_box = dot.gate_box;
    dot.court_boxes.push_back(dot.gate_box);
    dot.pads.push_back({"1", {0, 0}, {-dot_half, -dot_half, dot_half, dot_half}, false, 0});
    dot.pad_hull = dot.pads.front().box;
    index_names(dot);
    const Point chip_site{20 * unit, 20 * unit};
    const Point ahead{17 * unit, chip_site.y - pin_pitch / 2}, far_ahead{16 * unit, ahead.y}, beside{17 * unit, chip_site.y - 3 * unit};
    const auto scene_with = [&](Point dot_site, bool same_net, bool dot_named, bool pin_named) {
        Scene scene;
        scene.problem.rules.copper_clearance = 3 * unit / 20;
        scene.problem.rules.exit_width = unit / 5;
        scene.problem.rules.exit_reach = 3 * unit / 4;
        scene.problem.rules.exit_crowd = unit / 2;
        scene.problem.rules.exit_pins = static_cast<std::size_t>(2 * side_pins);
        const auto chip_shape = scene.footprint("chip", chip);
        const auto dot_shape = scene.footprint("dot", dot);
        const auto signal = scene.net("SIGNAL", Category::signal);
        const auto other = scene.net("OTHER", Category::signal);
        scene.add("U1", "one", chip_shape, chip_site);
        scene.add("C1", "one", dot_shape, dot_site);
        if (pin_named) {
            scene.problem.parts[0].pad_nets[1] = static_cast<int>(signal);
            scene.problem.nets[signal].pins.push_back({0, 1});
        }
        if (dot_named) scene.connect(same_net ? signal : other, 1);
        return scene;
    };
    const auto shut = [&](const Scene& scene) { return has(Kernel(scene.problem, scene.placement).violations(), Breach::exit); };
    require(shut(scene_with(ahead, false, true, true)), "a pad of another net straight ahead of a crowded pin shuts its way out");
    require(shut(scene_with(ahead, false, false, true)), "a pad of no net straight ahead of a crowded pin shuts its way out");
    require(!shut(scene_with(ahead, true, true, true)), "a pad of the pin's own net may stand ahead of it");
    require(!shut(scene_with(far_ahead, false, true, true)), "a pad beyond the reach of one via site is no bar");
    require(!shut(scene_with(beside, false, true, true)), "a pad beside the row is no bar");
    require(!shut(scene_with(ahead, false, true, false)), "a pin of no net needs no way out");
    Scene scene = scene_with(far_ahead, false, true, true);
    Kernel kernel(scene.problem, scene.placement);
    const auto refused = kernel.rejection(1, {ahead, Turn::none, Face::top});
    require(refused && refused->kind == Breach::exit && refused->other == 0, "a part may not move into a pin's way out");
    Scene edged = scene_with(far_ahead, false, true, true);
    edged.placement[0].at = {chip_half + pin_reach + unit / 2, chip_site.y};
    edged.placement[1].at = {chip_site.x, chip_site.y + 10 * unit};
    require(has(Kernel(edged.problem, edged.placement).violations(), Breach::exit), "a crowded pin may not face the board edge closer than its way out is long");
    require(std::string(breach_name(Breach::exit)) == "exit", "the breach has a name");
}

Variant fan_chip(bool centre_pad) {
    Variant chip;
    chip.gate_box = {-fixture::fan_pad_end, -fixture::fan_pad_end, fixture::fan_pad_end, fixture::fan_pad_end};
    chip.body_box = chip.gate_box;
    chip.court_boxes.push_back(chip.gate_box);
    for (const Nm side : {Nm{-1}, Nm{1}})
        for (int pin = 0; pin < fixture::fan_pins; ++pin) {
            const Nm y = (2 * pin - fixture::fan_pins + 1) * fixture::fan_pitch / 2;
            const Box box = side < 0 ? Box{-fixture::fan_pad_end, y - fixture::fan_pad_half, -fixture::fan_pad_root, y + fixture::fan_pad_half}
                                     : Box{fixture::fan_pad_root, y - fixture::fan_pad_half, fixture::fan_pad_end, y + fixture::fan_pad_half};
            chip.pads.push_back({std::to_string(chip.pads.size() + 1), {(box.x0 + box.x1) / 2, y}, box, false, 0});
            chip.pad_hull = chip.pad_hull ? united(*chip.pad_hull, box) : box;
        }
    if (centre_pad) {
        const Box centre{-fixture::centre_half, -fixture::centre_half, fixture::centre_half, fixture::centre_half};
        chip.pads.push_back({std::to_string(chip.pads.size() + 1), {0, 0}, centre, false, 0});
    }
    index_names(chip);
    return chip;
}

void pins_shut_in_by_their_own_pad_keep_room_for_a_via_fan_out() {
    const auto scene_of = [](bool centre_pad, Nm gap) {
        Scene scene;
        scene.problem.rules.copper_clearance = fixture::escape_clearance;
        scene.problem.rules.exit_width = fixture::escape_track;
        scene.problem.rules.exit_via = fixture::fan_via;
        scene.problem.rules.exit_reach = fixture::fan_via + fixture::escape_clearance;
        scene.problem.rules.exit_crowd = fixture::escape_track + 2 * fixture::escape_clearance;
        scene.problem.rules.exit_pins = static_cast<std::size_t>(2 * fixture::fan_pins);
        const auto chip = scene.footprint("chip", fan_chip(centre_pad));
        const auto dot = scene.footprint("dot", square_variant(fixture::pad_half, 1, false));
        scene.add("U", "one", chip, fixture::chip_site);
        const Nm pin_y = -fixture::fan_pitch / 2;
        scene.add("C", "two", dot, {fixture::chip_site.x - fixture::fan_pad_end - gap - fixture::pad_half, fixture::chip_site.y + pin_y});
        for (std::size_t pad = 0; pad < scene.problem.parts[0].pad_nets.size(); ++pad) {
            const auto net = scene.net("N" + std::to_string(pad), Category::signal);
            scene.problem.parts[0].pad_nets[pad] = static_cast<int>(net);
            scene.problem.nets[net].pins.push_back({0, pad});
        }
        scene.connect(scene.net("OTHER", Category::signal), 1);
        return scene;
    };
    const auto shut = [&](bool centre_pad, Nm gap) { return has(Kernel(scene_of(centre_pad, gap).problem, scene_of(centre_pad, gap).placement).violations(), Breach::exit); };
    require(shut(true, fixture::fan_inside),
            "a part's pad closer to the end of a pin than a two-row staggered via fan-out needs closes the way out when the pin's own centre pad stands behind it");
    require(!shut(true, fixture::fan_outside), "the same pad beyond the depth of the fan-out leaves the way out open");
    require(!shut(false, fixture::fan_inside), "with nothing of its own behind the pin, the pin may escape inward, and only the one via in front of it is kept");
}

Variant row_chip() {
    Variant chip;
    chip.gate_box = {-fixture::chip_half, -fixture::chip_half, fixture::chip_half, fixture::chip_half};
    chip.body_box = chip.gate_box;
    chip.court_boxes.push_back(chip.gate_box);
    for (const Nm side : {Nm{-1}, Nm{1}})
        for (int pin = 0; pin < fixture::row_pins; ++pin) {
            const Point centre{side * fixture::chip_half, fixture::row_start + pin * fixture::row_pitch};
            const Box box{centre.x - fixture::row_reach, centre.y - fixture::row_half, centre.x + fixture::row_reach, centre.y + fixture::row_half};
            chip.pads.push_back({std::to_string(chip.pads.size() + 1), centre, box, false, 0});
            chip.pad_hull = chip.pad_hull ? united(*chip.pad_hull, box) : box;
        }
    index_names(chip);
    return chip;
}

void pin_escapes_keep_room_for_a_via() {
    struct Escape {
        Scene scene;
        std::size_t chip = 0, ground = 0;
    };
    const auto escape = [] {
        Escape made;
        Scene& scene = made.scene;
        scene.problem.rules.copper_clearance = fixture::escape_clearance;
        scene.problem.rules.exit_width = fixture::escape_track;
        scene.problem.rules.exit_reach = fixture::escape_via + fixture::escape_clearance;
        scene.problem.rules.exit_crowd = fixture::escape_track + 2 * fixture::escape_clearance;
        scene.problem.rules.exit_pins = static_cast<std::size_t>(2 * fixture::row_pins);
        scene.problem.rules.exit_via = fixture::escape_via;
        scene.problem.rules.exit_drill = fixture::escape_drill;
        scene.problem.rules.via_pad = fixture::field_via / 2 + fixture::field_clear;
        scene.problem.rules.via_ground = fixture::field_drill / 2;
        scene.problem.rules.via_hole = fixture::field_drill / 2 + fixture::field_hole_gap;
        const auto chip_shape = scene.footprint("chip", row_chip());
        const auto signal = scene.net("SIGNAL", Category::signal);
        made.ground = scene.net("GND", Category::plane);
        scene.problem.rules.via_net = static_cast<int>(made.ground);
        made.chip = scene.problem.parts.size();
        scene.add("U", "one", chip_shape, fixture::chip_site);
        scene.problem.parts[made.chip].pad_nets[1] = static_cast<int>(signal);
        scene.problem.nets[signal].pins.push_back({made.chip, 1});
        return made;
    };
    const Point pin{fixture::chip_site.x - fixture::chip_half, fixture::chip_site.y + fixture::row_start + fixture::row_pitch};
    const Point seat{pin.x - fixture::row_reach - fixture::escape_via - fixture::escape_clearance, pin.y};
    const Point beside_seat{seat.x, seat.y + fixture::seat_offset}, clear_of_seat{seat.x, seat.y + fixture::far_offset};
    const auto kinds = [](const Scene& scene) { return Kernel(scene.problem, scene.placement).violations(); };
    require(kinds(escape().scene).empty(), "a crowded pin with nothing in its way out is legal");
    const auto with_site = [&](Point site, bool own, bool grounded) {
        Escape made = escape();
        Scene& scene = made.scene;
        if (grounded) {
            scene.problem.parts[made.chip].pad_nets[1] = static_cast<int>(made.ground);
            scene.problem.nets[made.ground].pins.push_back({made.chip, 1});
        }
        std::size_t owner = made.chip;
        if (!own) {
            owner = scene.problem.parts.size();
            scene.add("Q", "two", scene.footprint("dot", square_variant(fixture::pad_half, 1, false)), fixture::via_owner_site);
        }
        const Pose at = scene.placement[owner];
        scene.problem.parts[owner].via_sites = {Point{site.x - at.at.x, site.y - at.at.y}};
        scene.problem.parts[owner].via_face = Face::top;
        return scene;
    };
    require(has(kinds(with_site(beside_seat, false, false)), Breach::via_field),
            "a thermal via of another part beside the via seat of a crowded pin closes its way out, though it clears the track");
    require(has(kinds(with_site(beside_seat, true, false)), Breach::via_field), "the part's own thermal via may not close its own pin's way out");
    require(!has(kinds(with_site(clear_of_seat, false, false)), Breach::via_field), "a thermal via clear of the seat leaves the way out open");
    require(!has(kinds(with_site(beside_seat, false, true)), Breach::via_field), "a ground via does not close the way out of a ground pin");
    Escape edged = escape();
    edged.scene.placement[edged.chip].at = {fixture::chip_half + fixture::edge_pin, fixture::chip_site.y};
    require(has(kinds(edged.scene), Breach::exit), "a pin whose track fits short of the board edge but whose via does not is walled in");
    edged.scene.placement[edged.chip].at.x += fixture::seat_offset;
    require(kinds(edged.scene).empty(), "with the via clear of the edge the pin has its way out");
    Escape under = escape();
    under.scene.add("C", "two", under.scene.footprint("dot", square_variant(fixture::pad_half, 1, false)), {seat.x, seat.y + fixture::under_offset},
                    Face::bottom);
    under.scene.connect(under.scene.net("OTHER", Category::signal), under.scene.problem.parts.size() - 1);
    require(has(kinds(under.scene), Breach::exit), "a pad on the other face under the via seat closes the way out, the via being drilled through");
    const std::size_t held = under.scene.problem.parts.size() - 1;
    under.scene.problem.reserves.push_back({grown(Box{seat.x, seat.y, seat.x, seat.y}, fixture::chip_half), {under.chip, held}, "shared field", true, true});
    require(has(kinds(under.scene), Breach::exit), "sharing a copper field with the pin's part does not let a pad stand under its via seat");
}

void inductor_emi_fringe_holds_opposite_face() {
    Scene scene;
    const auto smd = scene.footprint("smd", square_variant(fixture::body_half, fixture::passive_pins, false));
    scene.add("L1", "power", smd, fixture::subject_site).field_source = true;
    scene.add("R1", "sense", smd, fixture::subject_site, Face::bottom).field_sensitive = true;
    require(has(Kernel(scene.problem, scene.placement).violations(), Breach::under_inductor),
            "a field-sensitive part directly beneath a switching inductor breaches under_inductor");
    scene.placement.back().at = fixture::starved_site;
    require(has(Kernel(scene.problem, scene.placement).violations(), Breach::under_inductor),
            "a field-sensitive part on the opposite face within the stray-field EMI fringe breaches under_inductor");
    scene.placement.back().at = fixture::exact_site;
    const Kernel clear(scene.problem, scene.placement);
    require(clear.violations().empty(), "a field-sensitive part at the stray-field EMI fringe clearance is legal");
    const auto refused = clear.rejection(1, {fixture::starved_site, Turn::none, Face::bottom});
    require(refused && refused->kind == Breach::under_inductor,
            "moving a field-sensitive part into the opposite-face EMI fringe is refused");
    scene.placement.back() = {fixture::starved_site, Turn::none, Face::top};
    require(has(Kernel(scene.problem, scene.placement).violations(), Breach::under_inductor),
            "cross-group field-sensitive part on the same face within the EMI fringe breaches under_inductor");
    scene.placement.back() = {fixture::exact_site, Turn::none, Face::top};
    require(!has(Kernel(scene.problem, scene.placement).violations(), Breach::under_inductor),
            "cross-group field-sensitive part on the same face at the EMI fringe clearance is legal");
    scene.placement.back() = {fixture::starved_site, Turn::none, Face::top};
    scene.problem.parts.back().group = "power";
    require(!has(Kernel(scene.problem, scene.placement).violations(), Breach::under_inductor),
            "same-group field-sensitive part on the same face inside the EMI fringe is legal");
    scene.problem.parts.back().group = "sense";
    scene.problem.parts.front().fixed = scene.problem.parts.back().fixed = true;
    require(!has(Kernel(scene.problem, scene.placement).violations(), Breach::under_inductor),
            "two fixed parts on the same face do not breach under_inductor");
    scene.problem.parts.front().fixed = scene.problem.parts.back().fixed = false;
    scene.placement.back() = {fixture::subject_site, Turn::none, Face::bottom};
    scene.problem.parts.back().field_sensitive = false;
    require(Kernel(scene.problem, scene.placement).violations().empty(),
            "a non-sensitive part under a switching inductor is legal");
}

void switch_and_ic_do_not_stack_opposite_faces() {
    Scene scene;
    const auto smd = scene.footprint("smd", square_variant(fixture::body_half, fixture::passive_pins, false));
    scene.add("SW1", "ctrl", smd, fixture::subject_site).part_class = schgen::PartClass::control_switch;
    scene.add("U1", "logic", smd, fixture::subject_site, Face::bottom).part_class = schgen::PartClass::integrated_circuit;
    require(has(Kernel(scene.problem, scene.placement).violations(), Breach::overlap),
            "an IC directly opposite a control switch breaches overlap");
    scene.placement.back().at = fixture::starved_site;
    const Kernel apart(scene.problem, scene.placement);
    require(apart.violations().empty(), "a non-overlapping opposite-face switch and IC are legal");
    const auto stacked = apart.rejection(1, {fixture::subject_site, Turn::none, Face::bottom});
    require(stacked && stacked->kind == Breach::overlap,
            "moving an IC directly beneath a control switch is refused");
    scene.placement.back().at = fixture::subject_site;
    scene.problem.parts.front().fixed = scene.problem.parts.back().fixed = true;
    require(Kernel(scene.problem, scene.placement).violations().empty(),
            "two fixed parts do not create an unfixable opposite-face switch/IC breach");
    scene.problem.parts.front().fixed = scene.problem.parts.back().fixed = false;
    scene.problem.parts.back().part_class = schgen::PartClass::capacitor;
    require(Kernel(scene.problem, scene.placement).violations().empty(),
            "a passive capacitor beneath a control switch is legal");
}

void derive_ownership_matches_shared_member_pad() {
    Scene scene;
    const auto strip = scene.footprint("strip", strip_variant());
    scene.add("U1", "power", strip, fixture::subject_site);
    scene.add("C1", "power", strip, fixture::cap_far_site);
    const auto vdd = scene.net("VDD", Category::power);
    const auto gnd = scene.net("GND", Category::plane);
    const auto wire = [&](std::size_t part, std::size_t pad, std::size_t net) {
        scene.problem.parts[part].pad_nets[pad] = static_cast<int>(net);
        scene.problem.nets[net].pins.push_back({part, pad});
    };
    wire(0, 0, vdd);
    wire(0, 1, gnd);
    wire(1, 0, vdd);
    wire(1, 1, gnd);
    Intent intent;
    intent.claims.push_back({1, 0, {0}, fixture::tap_limit, "bypass"});
    Problem owned = scene.problem;
    derive_ownership(owned, scene.placement, {fixture::tap_limit, fixture::land_spill, fixture::tie_reach}, intent);
    require(owned.constraints.soft_gaps.size() == 1, "authored bypass claim produces one soft gap");
    const PadGap& rule = owned.constraints.soft_gaps.front();
    require(rule.member_names == std::vector<std::size_t>{0},
            "derive_ownership binds the cap's VDD pad slot rather than its GND pad");
    const Pose facing_vdd{{fixture::subject_site.x - fixture::body_half - fixture::strip_reach - fixture::unit, fixture::subject_site.y},
                          Turn::half, Face::top};
    const Pose backwards{facing_vdd.at, Turn::none, Face::top};
    require(squared_pad_gap(owned, rule, scene.placement[0], facing_vdd) <
                squared_pad_gap(owned, rule, scene.placement[0], backwards),
            "squared_pad_gap rewards pointing the actual VDD pad toward the VDD pin");
    Scene unmatched;
    const auto s2 = unmatched.footprint("strip", strip_variant());
    unmatched.add("U1", "power", s2, fixture::subject_site);
    unmatched.add("C1", "power", s2, fixture::cap_far_site);
    Intent empty_net_intent;
    empty_net_intent.claims.push_back({1, 0, {0}, fixture::tap_limit, "bypass"});
    derive_ownership(unmatched.problem, unmatched.placement, {fixture::tap_limit, fixture::land_spill, fixture::tie_reach},
                     empty_net_intent);
    require(unmatched.problem.constraints.soft_gaps.front().member_names.empty(),
            "member_names falls back to empty when no pad shares a net with anchor_names");
}

void attract_minimizes_return_loop_and_preserves_escape_lanes() {
    Scene scene;
    scene.problem.rules.compare_guard = 1;
    const auto strip = scene.footprint("strip", strip_variant());
    scene.add("U1", "power", strip, fixture::subject_site).fixed = true;
    scene.add("C1", "power", strip, fixture::cap_far_site);
    const auto vdd = scene.net("VDD", Category::power);
    const auto gnd = scene.net("GND", Category::plane);
    const auto wire = [&](std::size_t part, std::size_t pad, std::size_t net) {
        scene.problem.parts[part].pad_nets[pad] = static_cast<int>(net);
        scene.problem.nets[net].pins.push_back({part, pad});
    };
    wire(0, 0, vdd);
    wire(0, 1, gnd);
    wire(1, 0, vdd);
    wire(1, 1, gnd);
    PadGap soft{0, 1, {0}, fixture::tap_limit, Sense::at_most, "owner of C1", true, false, fixture::tap_limit, true};
    soft.member_names = {0};
    scene.problem.constraints.soft_gaps.push_back(soft);
    Kernel kernel(scene.problem, scene.placement);
    const AttractReport report = attract(kernel, fixture::construct_pitch, fixture::tap_limit);
    require(report.met_after == 1 && kernel.violations().empty(), "attract seats the bypass capacitor legally within reach");
    const Pose seated = kernel.placement()[1];
    const Variant& u_var = scene.problem.footprints[strip].on(Face::top);
    const Box u_gnd = placed(u_var.pads[1].box, scene.placement[0].at, scene.placement[0].turn);
    const Box c_gnd = placed(u_var.pads[1].box, seated.at, seated.turn);
    const Box c_gnd_flipped = placed(u_var.pads[1].box, seated.at, combined(seated.turn, Turn::half));
    require(squared_gap(c_gnd, u_gnd) <= squared_gap(c_gnd_flipped, u_gnd),
            "attract orients the bypass capacitor so its GND pad faces the owner's GND pad");

    Scene fan;
    fan.problem.rules.compare_guard = 1;
    Variant ic_var;
    ic_var.gate_box = {-fixture::chip_half, -fixture::chip_half, fixture::chip_half, fixture::chip_half};
    ic_var.body_box = ic_var.gate_box;
    ic_var.court_boxes.push_back(ic_var.gate_box);
    const Box vdd_box{-fixture::strip_pad, -fixture::chip_half - fixture::strip_pad, fixture::strip_pad,
                      -fixture::chip_half + fixture::strip_pad};
    ic_var.pads.push_back({"1", {0, -fixture::chip_half}, vdd_box, false, 0});
    ic_var.pad_hull = vdd_box;
    for (const Nm x : {-fixture::unit, fixture::unit}) {
        const Box sig_box{x - fixture::strip_pad, fixture::chip_half - fixture::strip_pad, x + fixture::strip_pad,
                          fixture::chip_half + fixture::strip_pad};
        ic_var.pads.push_back({std::to_string(ic_var.pads.size() + 1), {x, fixture::chip_half}, sig_box, false, 0});
        ic_var.pad_hull = united(*ic_var.pad_hull, sig_box);
    }
    index_names(ic_var);
    const auto ic_fp = fan.footprint("ic", ic_var, false);
    const auto small = fan.footprint("small", square_variant(fixture::pad_half, fixture::passive_pins, false), false);
    Part& owner = fan.add("U1", "logic", ic_fp, fixture::subject_site);
    owner.fixed = true;
    owner.fanout_subject = true;
    owner.fanout_need = fixture::subject_need;
    fan.add("C1", "logic", small, fixture::escape_cap_far);
    const auto rail = fan.net("VDD", Category::power);
    const auto s_a = fan.net("SIG_A", Category::signal);
    const auto s_b = fan.net("SIG_B", Category::signal);
    fan.problem.parts[0].pad_nets = {static_cast<int>(rail), static_cast<int>(s_a), static_cast<int>(s_b)};
    fan.problem.nets[rail].pins.push_back({0, 0});
    fan.problem.nets[s_a].pins.push_back({0, 1});
    fan.problem.nets[s_b].pins.push_back({0, 2});
    fan.connect(rail, 1);
    PadGap rule{0, 1, {0}, fixture::construct_reach, Sense::at_most, "owner of C1", true, false, fixture::construct_reach, true};
    rule.member_names = {0};
    fan.problem.constraints.soft_gaps.push_back(rule);
    Kernel fan_kernel(fan.problem, fan.placement);
    const AttractReport fan_report = attract(fan_kernel, fixture::construct_pitch, fixture::construct_reach);
    require(fan_report.met_after == 1 && fan_kernel.violations().empty(),
            "attract seats the cap legally beside a fanout subject");
    require(fan_kernel.placement()[1].at.y < fixture::subject_site.y,
            "attract places the cap on the VDD side without blocking the south signal escape lanes");
}

void turn_about_minimizes_bypass_return_gap_and_faces_inductor() {
    Scene scene;
    scene.problem.rules.compare_guard = 1;
    Variant owner_var;
    owner_var.gate_box = {-fixture::wide_half, -fixture::body_half, fixture::wide_half, fixture::body_half};
    owner_var.body_box = owner_var.gate_box;
    owner_var.court_boxes.push_back(owner_var.gate_box);
    const Box p1{-fixture::strip_pad, -fixture::strip_pad, fixture::strip_pad, fixture::strip_pad};
    const Box p2{fixture::gnd_east_offset.x - fixture::strip_pad, -fixture::strip_pad,
                 fixture::gnd_east_offset.x + fixture::strip_pad, fixture::strip_pad};
    owner_var.pads.push_back({"1", {0, 0}, p1, false, 0});
    owner_var.pads.push_back({"2", fixture::gnd_east_offset, p2, false, 0});
    owner_var.pad_hull = united(p1, p2);
    index_names(owner_var);
    const auto owner_fp = scene.footprint("owner", owner_var, false);
    const auto cap_fp = scene.footprint("cap", strip_variant(), false);
    scene.add("U1", "pwr", owner_fp, fixture::subject_site).fixed = true;
    scene.add("C1", "pwr", cap_fp, fixture::cap_north_site);
    scene.placement[1].turn = Turn::half;
    const auto vdd = scene.net("VDD_POUR", Category::power);
    scene.problem.nets[vdd].pull = 0;
    const auto gnd = scene.net("GND", Category::plane);
    const auto wire = [&](std::size_t part, std::size_t pad, std::size_t net) {
        scene.problem.parts[part].pad_nets[pad] = static_cast<int>(net);
        scene.problem.nets[net].pins.push_back({part, pad});
    };
    wire(0, 0, vdd);
    wire(0, 1, gnd);
    wire(1, 0, vdd);
    wire(1, 1, gnd);
    scene.problem.ownership.assign(scene.problem.parts.size(), {Tie::none, std::nullopt});
    scene.problem.ownership[1] = {Tie::rail, 0};
    const LaidProblem laid = lay_problem(scene.problem, scene.placement, LayFlags{});
    require(laid.placement[1].turn == Turn::none,
            "turn_about rotates a backwards bypass cap on a poured rail so its GND pad faces the owner's GND pad");
    require(Kernel(laid.held, laid.placement).violations().empty(),
            "rotating the bypass cap breaks no kernel rules");

    Scene reg;
    reg.problem.rules.compare_guard = 1;
    const auto sw_fp = reg.footprint("sw", strip_variant(), false);
    reg.add("U6", "buck", sw_fp, fixture::sw_anchor_site);
    reg.placement[0].turn = Turn::none;
    reg.add("L6", "buck", sw_fp, fixture::sw_inductor_site).fixed = true;
    const auto sw = reg.net("SW", Category::power);
    const auto vin = reg.net("VIN", Category::power);
    reg.problem.nets[vin].pull = 0;
    reg.problem.parts[0].pad_nets = {static_cast<int>(vin), static_cast<int>(sw)};
    reg.problem.nets[vin].pins.push_back({0, 0});
    reg.problem.nets[sw].pins.push_back({0, 1});
    reg.problem.parts[1].pad_nets = {static_cast<int>(sw), no_net};
    reg.problem.nets[sw].pins.push_back({1, 0});
    PadGap sw_rule{0, 1, {1}, fixture::construct_reach, Sense::at_most, "sw_node", true, false, fixture::construct_reach, true};
    sw_rule.member_names = {0};
    reg.problem.constraints.soft_gaps.push_back(sw_rule);
    reg.problem.ownership.assign(reg.problem.parts.size(), {Tie::none, std::nullopt});
    const LaidProblem reg_laid = lay_problem(reg.problem, reg.placement, LayFlags{});
    const Pose u6_pose = reg_laid.placement[0];
    Pose u6_flipped = u6_pose;
    u6_flipped.turn = combined(u6_pose.turn, Turn::half);
    require(squared_pad_gap(reg.problem, sw_rule, u6_pose, reg_laid.placement[1]) <
                squared_pad_gap(reg.problem, sw_rule, u6_flipped, reg_laid.placement[1]),
            "turn_about orients the regulator so its SW pad strictly faces its inductor");
}

void fast_single_move_and_snapshot_preserve_verify() {
    Scene scene;
    scene.problem.rules.compare_guard = 1;
    const auto smd = scene.footprint("smd", square_variant(fixture::body_half, fixture::passive_pins, false));
    scene.add("A", "one", smd, fixture::first_site);
    scene.add("B", "one", smd, fixture::subject_site);
    scene.add("C", "two", smd, fixture::remote_site);
    const auto sig = scene.net("SIG", Category::signal);
    scene.connect(sig, 0);
    scene.connect(sig, 1);
    scene.problem.reserves.push_back({Box{0, 0, fixture::wide_half, fixture::wide_half}, {0, 1}, "field", true, true});
    Kernel kernel(scene.problem, scene.placement);
    kernel.set_checking(true);
    require(!kernel.move(2, {fixture::subject_site, Turn::none, Face::top}),
            "fast single-part move rejects an overlapping pose cleanly");
    require(kernel.move(2, {fixture::cluster_first, Turn::none, Face::top}),
            "fast single-part move commits a legal pose and passes Kernel::verify");
    require(kernel.move_many({{2, {fixture::cluster_fourth, Turn::quarter, Face::bottom}}}),
            "move_many of size 1 uses the fast path and passes Kernel::verify");
    const Snapshot snap_initial = kernel.snapshot();
    require(kernel.release(0), "releasing part A from its reserve succeeds");
    const Snapshot snap_after_a = kernel.snapshot();
    require(kernel.movable_alone(0) && !kernel.movable_alone(1), "part A is released while part B stays bound");
    kernel.restore(snap_initial);
    require(!kernel.movable_alone(0) && !kernel.movable_alone(1), "restoring initial snapshot rebinds part A");
    require(kernel.release(1), "releasing part B advances field epoch past snap_after_a");
    require(!kernel.movable_alone(0) && kernel.movable_alone(1), "part B is released while part A stays bound");
    kernel.restore(snap_after_a);
    require(kernel.movable_alone(0) && !kernel.movable_alone(1),
            "restoring snap_after_a detects field-epoch divergence and restores exact reserve bindings");
}

void squeezer_fall_respects_wire_slack_and_rehome_rotates() {
    Scene scene;
    scene.problem.board.width = fixture::fall_board_width;
    scene.problem.board.height = fixture::fall_board_height;
    scene.problem.rules.compare_guard = 1;
    const auto smd = scene.footprint("smd", square_variant(fixture::pad_half, 1, false), false);
    scene.add("J1", "edge", smd, fixture::fall_anchor_site).fixed = true;
    scene.add("U1", "edge", smd, fixture::fall_member_site);
    const auto fast = scene.net("FAST", Category::signal);
    scene.problem.nets[fast].pull = fixture::high_pull;
    scene.connect(fast, 0);
    scene.connect(fast, 1);
    Kernel kernel(scene.problem, scene.placement);
    const Nm before_pulled = kernel.pulled_length();
    SqueezeOptions opts = default_squeeze();
    opts.first_step = opts.last_step;
    squeeze(kernel, opts);
    require(kernel.pulled_length() <= before_pulled + static_cast<Nm>(constants::fall_wire_slack.value),
            "Squeezer::fall does not pull a high-weight part inward past fall_wire_slack");

    Scene home;
    home.problem.rules.compare_guard = 1;
    const auto strip = home.footprint("strip", strip_variant(), false);
    home.add("U1", "net", strip, fixture::rehome_fixed_site).fixed = true;
    home.add("R1", "net", strip, fixture::rehome_start_site);
    const auto link = home.net("LINK", Category::signal);
    home.problem.parts[0].pad_nets = {static_cast<int>(link), no_net};
    home.problem.nets[link].pins.push_back({0, 0});
    home.problem.parts[1].pad_nets = {static_cast<int>(link), no_net};
    home.problem.nets[link].pins.push_back({1, 0});
    Kernel home_kernel(home.problem, home.placement);
    const Nm before_home = home_kernel.pulled_length();
    require(rehome(home_kernel, {1}), "rehome succeeds for an unpinned strip part");
    const Pose homed = home_kernel.placement()[1];
    const Variant& var = home.problem.footprints[strip].top;
    const Point u_pad = placed(var.pads[0].centre, home.placement[0].at, home.placement[0].turn);
    const Point r_pad = placed(var.pads[0].centre, homed.at, homed.turn);
    const Point r_pad_flipped = placed(var.pads[0].centre, homed.at, combined(homed.turn, Turn::half));
    const auto manhattan = [](Point a, Point b) {
        return (a.x > b.x ? a.x - b.x : b.x - a.x) + (a.y > b.y ? a.y - b.y : b.y - a.y);
    };
    require(home_kernel.pulled_length() <= before_home &&
                manhattan(r_pad, u_pad) <= manhattan(r_pad_flipped, u_pad),
            "rehome uses rotation-diverse airwire evaluation to point the connected pad toward its mate");
}

void thermal_hotspots_do_not_stack_opposite_faces() {
    Scene scene;
    const auto smd = scene.footprint("smd", square_variant(fixture::body_half, fixture::passive_pins, false));
    scene.add("U1", "one", smd, fixture::subject_site).thermal_hot = true;
    scene.add("U2", "two", smd, fixture::subject_site, Face::bottom).thermal_hot = true;
    require(has(Kernel(scene.problem, scene.placement).violations(), Breach::overlap),
            "two heat-dissipating parts stacked on opposite faces breach overlap");
    scene.placement.back().at = fixture::starved_site;
    const Kernel apart(scene.problem, scene.placement);
    require(apart.violations().empty(), "non-overlapping opposite-face thermal hotspots are legal");
    const auto stacked = apart.rejection(1, {fixture::subject_site, Turn::none, Face::bottom});
    require(stacked && stacked->kind == Breach::overlap,
            "moving a thermal hotspot under another thermal hotspot is refused");
    scene.placement.back().at = fixture::subject_site;
    scene.problem.parts.front().fixed = scene.problem.parts.back().fixed = true;
    require(Kernel(scene.problem, scene.placement).violations().empty(),
            "two fixed parts do not create an unfixable opposite-face thermal breach");
    scene.problem.parts.front().fixed = scene.problem.parts.back().fixed = false;
    scene.problem.parts.back().thermal_hot = false;
    scene.problem.parts.back().field_sensitive = true;
    require(has(Kernel(scene.problem, scene.placement).violations(), Breach::overlap),
            "a foreign-group field-sensitive part under a thermal hotspot breaches overlap");
    scene.problem.parts.back().group = "one";
    require(Kernel(scene.problem, scene.placement).violations().empty(),
            "a same-group field-sensitive part under its own regulator is not rejected by thermal separation");
    scene.problem.parts.back().group = "two";
    scene.problem.parts.back().field_sensitive = false;
    require(Kernel(scene.problem, scene.placement).violations().empty(),
            "an ordinary passive under a thermal hotspot is legal");
}

Variant diff_pair_variant() {
    Variant variant;
    variant.gate_box = {-fixture::body_half, -fixture::body_half, fixture::body_half, fixture::body_half};
    variant.body_box = variant.gate_box;
    variant.court_boxes.push_back(variant.gate_box);
    for (const Nm y : {-fixture::pad_half, fixture::pad_half}) {
        const Box box{-fixture::strip_pad, y - fixture::strip_pad, fixture::strip_pad, y + fixture::strip_pad};
        variant.pads.push_back({std::to_string(variant.pads.size() + 1), {0, y}, box, false, 0});
        variant.pad_hull = variant.pad_hull ? united(*variant.pad_hull, box) : box;
    }
    index_names(variant);
    return variant;
}

void turn_about_uncrosses_differential_pair() {
    const auto check_pair = [](const std::string& pos_name, const std::string& neg_name) {
        Scene scene;
        scene.problem.rules.compare_guard = 1;
        const auto pair_fp = scene.footprint("pair", diff_pair_variant(), false);
        scene.add("J1", "link", pair_fp, fixture::diff_west).fixed = true;
        scene.add("U1", "link", pair_fp, fixture::diff_east).fixed = true;
        scene.add("W1", "anchor", pair_fp, fixture::diff_anchor).fixed = true;
        scene.add("D1", "link", pair_fp, fixture::subject_site);
        const auto pos = scene.net(pos_name, Category::signal);
        const auto neg = scene.net(neg_name, Category::signal);
        const auto wire = [&](std::size_t part, std::size_t pad, std::size_t net) {
            scene.problem.parts[part].pad_nets[pad] = static_cast<int>(net);
            scene.problem.nets[net].pins.push_back({part, pad});
        };
        wire(0, 0, pos);
        wire(0, 1, neg);
        wire(1, 0, pos);
        wire(1, 1, neg);
        wire(scene.problem.parts.size() - 1, 0, neg);
        wire(scene.problem.parts.size() - 1, 1, pos);
        scene.problem.ownership.assign(scene.problem.parts.size(), {Tie::none, std::nullopt});
        const LaidProblem laid = lay_problem(scene.problem, scene.placement, LayFlags{});
        const std::size_t moved = scene.problem.parts.size() - 1;
        require(laid.result.turned >= 1 && laid.placement[moved].turn == Turn::half,
                "turn_about rotates a swapped differential-pair part to uncross " + pos_name + "/" + neg_name);
        require(Kernel(laid.held, laid.placement).violations().empty(),
                "uncrossing a differential pair preserves all kernel rules");
    };
    check_pair("USB_D_P", "USB_D_N");
    check_pair("CAN+", "CAN-");
}

Variant box_cap_variant(Nm half_x, Nm half_y) {
    Variant variant;
    variant.gate_box = {-half_x, -half_y, half_x, half_y};
    variant.body_box = variant.gate_box;
    variant.court_boxes.push_back(variant.gate_box);
    const Nm px = half_x / 2;
    for (const Nm x : {-px, px}) {
        const Box box{x - fixture::strip_pad, -fixture::strip_pad, x + fixture::strip_pad, fixture::strip_pad};
        variant.pads.push_back({std::to_string(variant.pads.size() + 1), {x, 0}, box, false, 0});
        variant.pad_hull = variant.pad_hull ? united(*variant.pad_hull, box) : box;
    }
    index_names(variant);
    return variant;
}

void local_ic_loop_ownership_targets_both_pins() {
    const auto build = []() {
        Scene scene;
        scene.problem.rules.compare_guard = 1;
        Variant ic_var;
        ic_var.gate_box = {-fixture::chip_half, -fixture::chip_half, fixture::chip_half, fixture::chip_half};
        ic_var.body_box = ic_var.gate_box;
        ic_var.court_boxes.push_back(ic_var.gate_box);
        const auto add_pin = [&](const char* name, Point at) {
            const Box box{at.x - fixture::strip_pad, at.y - fixture::strip_pad, at.x + fixture::strip_pad,
                          at.y + fixture::strip_pad};
            ic_var.pads.push_back({name, at, box, false, 0});
            ic_var.pad_hull = ic_var.pad_hull ? united(*ic_var.pad_hull, box) : box;
        };
        add_pin("1", {fixture::chip_half, -fixture::unit});
        add_pin("2", {fixture::chip_half, fixture::unit});
        add_pin("3", {-fixture::chip_half, -fixture::unit});
        add_pin("4", {-fixture::chip_half, fixture::unit});
        index_names(ic_var);
        const auto ic_fp = scene.footprint("reg_ic", ic_var, false);
        const auto cap_fp = scene.footprint("boot_cap", box_cap_variant(fixture::unit, fixture::pad_half));
        Part& ic = scene.add("U1", "buck", ic_fp, fixture::subject_site);
        ic.part_class = schgen::PartClass::integrated_circuit;
        ic.fixed = true;
        Part& cap = scene.add("C1", "buck", cap_fp, fixture::cap_far_site);
        cap.part_class = schgen::PartClass::capacitor;
        const auto cboot = scene.net("CBOOT", Category::signal);
        const auto sw = scene.net("SW", Category::signal);
        const auto vin = scene.net("VIN", Category::power);
        const auto gnd = scene.net("GND", Category::plane);
        const auto wire = [&](std::size_t part, std::size_t pad, std::size_t net) {
            scene.problem.parts[part].pad_nets[pad] = static_cast<int>(net);
            scene.problem.nets[net].pins.push_back({part, pad});
        };
        const std::size_t pad_cboot = 0, pad_sw = 1, pad_vin = 2, pad_gnd = pad_vin + 1;
        wire(0, pad_cboot, cboot);
        wire(0, pad_sw, sw);
        wire(0, pad_vin, vin);
        wire(0, pad_gnd, gnd);
        wire(1, 0, cboot);
        wire(1, 1, sw);
        return scene;
    };
    const HoldPolicy policy{fixture::tap_limit, fixture::land_spill, fixture::tie_reach, fixture::local_loop_limit};
    {
        Scene scene = build();
        Intent intent;
        intent.claims.push_back({1, 0, {0}, fixture::tap_limit, "bypass"});
        derive_ownership(scene.problem, scene.placement, policy, intent);
        require(scene.problem.ownership[1].tie == Tie::authored && scene.problem.ownership[1].owner == 0,
                "single-pin authored bootstrap cap keeps authored ownership");
        require(scene.problem.constraints.soft_gaps.size() == 2,
                "single-pin authored bootstrap cap emits two local-loop soft gaps");
        const auto& soft = scene.problem.constraints.soft_gaps;
        require(soft[0].same_face && !soft[0].or_under && soft[1].same_face && !soft[1].or_under,
                "both local-loop soft gaps require same face without or_under");
        require(soft[0].limit == fixture::local_loop_limit && soft[1].limit == fixture::local_loop_limit,
                "both local-loop soft gaps tighten reach to local_loop_reach");
        require(soft[0].anchor_names == std::vector<std::size_t>{0} && soft[1].anchor_names == std::vector<std::size_t>{1},
                "local-loop soft gaps target both IC signal pins");
        require(soft[0].member_names == std::vector<std::size_t>{0} && soft[1].member_names == std::vector<std::size_t>{1},
                "local-loop soft gaps bind each cap pad to its matching IC pin");
        Kernel kernel(scene.problem, scene.placement);
        const ConstructReport report = construct_owned(kernel, fixture::construct_pitch, fixture::construct_reach, false);
        require(report.unseated.empty() && kernel.violations().empty(),
                "construct_owned seats the authored bootstrap cap legally");
        const AttractReport attracted = attract(kernel, fixture::construct_pitch, fixture::tap_limit);
        require(attracted.met_after == 2 && kernel.violations().empty(),
                "attract seats the authored bootstrap cap within local_loop_reach of both pins");
        require(kernel.placement()[1].face == kernel.placement()[0].face,
                "authored bootstrap cap stays on the regulator face");
        require(pad_gap_length(scene.problem, soft[0], kernel.placement()) <= fixture::local_loop_limit &&
                    pad_gap_length(scene.problem, soft[1], kernel.placement()) <= fixture::local_loop_limit,
                "authored bootstrap cap sits within local_loop_reach of both CBOOT and SW");
    }
    {
        Scene scene = build();
        derive_ownership(scene.problem, scene.placement, policy, Intent{});
        require(scene.problem.ownership[1].tie == Tie::signal && scene.problem.ownership[1].owner == 0,
                "unclaimed 2-pin local IC loop cap derives signal ownership by the IC");
        require(scene.problem.constraints.soft_gaps.size() == 2,
                "unclaimed 2-pin local IC loop cap emits two soft gaps");
        const auto& soft = scene.problem.constraints.soft_gaps;
        require(soft[0].same_face && !soft[0].or_under && soft[1].same_face && !soft[1].or_under,
                "unclaimed local-loop soft gaps require same face without or_under");
        require(soft[0].limit == fixture::local_loop_limit && soft[1].limit == fixture::local_loop_limit,
                "unclaimed local-loop soft gaps use local_loop_reach");
        Kernel kernel(scene.problem, scene.placement);
        const AttractReport attracted = attract(kernel, fixture::construct_pitch, fixture::tap_limit);
        require(attracted.met_after == 2 && kernel.violations().empty(),
                "attract seats the unclaimed bootstrap cap within local_loop_reach of both pins");
        require(pad_gap_length(scene.problem, soft[0], kernel.placement()) <= fixture::local_loop_limit &&
                    pad_gap_length(scene.problem, soft[1], kernel.placement()) <= fixture::local_loop_limit,
                "unclaimed bootstrap cap sits within local_loop_reach of both IC pins");
    }
}

void flex_crack_rejects_0805_opposite_connector_allows_0603() {
    const auto check_source = [](schgen::PartClass source_class, bool expect_breach) {
        Scene scene;
        const auto conn_fp = scene.footprint("conn", square_variant(fixture::chip_half, fixture::subject_pins, false));
        const auto cap_0805 = scene.footprint("c0805", box_cap_variant(fixture::mlcc_0805_half_x, fixture::mlcc_0805_half_y));
        const auto cap_0603 = scene.footprint("c0603", box_cap_variant(fixture::mlcc_0603_half_x, fixture::mlcc_0603_half_y));
        Part& source = scene.add("J1", "io", conn_fp, fixture::subject_site);
        source.part_class = source_class;
        source.fixed = true;
        Part& mlcc = scene.add("C1", "pwr", cap_0805, fixture::subject_site, Face::bottom);
        mlcc.part_class = schgen::PartClass::capacitor;
        const auto found = Kernel(scene.problem, scene.placement).violations();
        if (expect_breach) {
            require(has(found, Breach::overlap), "0805 MLCC opposite a mating flex source breaches overlap");
            scene.placement[1].at = fixture::cap_far_site;
            const Kernel apart(scene.problem, scene.placement);
            require(apart.violations().empty(), "0805 MLCC clear of mating flex source is legal");
            const auto refused = apart.rejection(1, {fixture::subject_site, Turn::none, Face::bottom});
            require(refused && refused->kind == Breach::overlap,
                    "moving an 0805 MLCC opposite a mating flex source is refused");
            scene.placement[1].at = fixture::subject_site;
            scene.problem.parts[1].fixed = true;
            require(Kernel(scene.problem, scene.placement).violations().empty(),
                    "two fixed parts do not create an unfixable opposite-face flex breach");
            scene.problem.parts[1].fixed = false;
        } else {
            require(found.empty(), "module connector opposite an 0805 MLCC remains legal");
        }
        scene.problem.parts[1].footprint = cap_0603;
        require(Kernel(scene.problem, scene.placement).violations().empty(),
                "0603 MLCC opposite any connector or switch remains exempt from flex-crack overlap");
    };
    check_source(schgen::PartClass::connector, true);
    check_source(schgen::PartClass::header, true);
    check_source(schgen::PartClass::control_switch, true);
    check_source(schgen::PartClass::module_connector, false);
}

void constructor_reseat_recovers_from_multipin_tap_rollback() {
    Scene scene;
    scene.problem.rules.compare_guard = 1;
    const auto small_fp = scene.footprint("small", square_variant(fixture::pad_half, fixture::passive_pins, false), false);
    const auto wide_fp = scene.footprint("wide", box_cap_variant(fixture::wide_evict_half_x, fixture::wide_evict_half_y), false);
    const auto tp_fp = scene.footprint("tp", square_variant(fixture::strip_pad, 1, false), false);
    const auto wall_h_fp = scene.footprint("wall_h", box_cap_variant(fixture::reseat_wall_hx, fixture::reseat_wall_hy), false);
    const auto wall_v_fp = scene.footprint("wall_v", box_cap_variant(fixture::reseat_side_hx, fixture::reseat_side_hy), false);
    const auto add_id = [&](const std::string& ref, const std::string& grp, std::size_t fp, Point at) {
        scene.add(ref, grp, fp, at);
        return scene.problem.parts.size() - 1;
    };
    const std::size_t q1_id = add_id("Q1", "vbat", small_fp, fixture::reseat_owner);
    scene.problem.parts[q1_id].fixed = true;
    const std::size_t u1_id = add_id("U1", "vbat", small_fp, fixture::reseat_u1);
    const std::size_t u2_id = add_id("U2", "vbat", small_fp, fixture::reseat_u2);
    const std::size_t u3_id = add_id("U3", "vbat", wide_fp, fixture::reseat_u3);
    for (const auto& [name, fp, at] : std::vector<std::tuple<std::string, std::size_t, Point>>{
             {"WN", wall_h_fp, fixture::reseat_wall_n},
             {"WS", wall_h_fp, fixture::reseat_wall_s},
             {"WW", wall_v_fp, fixture::reseat_wall_w},
             {"WE", wall_v_fp, fixture::reseat_wall_e}}) {
        const std::size_t wall = add_id(name, "wall", fp, at);
        scene.problem.parts[wall].fixed = true;
    }
    const std::size_t tp_id = add_id("TP1", "vbat", tp_fp, fixture::reseat_tp);
    scene.problem.parts[tp_id].part_class = schgen::PartClass::test_point;
    scene.problem.parts[tp_id].fixed = true;
    const auto vin = scene.net("VIN", Category::power);
    scene.connect(vin, u1_id);
    scene.connect(vin, u2_id);
    scene.connect(vin, tp_id);
    scene.problem.constraints.taps.push_back({tp_id, 0, static_cast<int>(vin), fixture::tap_limit, "test point on VIN"});
    scene.problem.ownership.assign(scene.problem.parts.size(), {Tie::none, std::nullopt});
    const auto add_owned = [&](std::size_t member, Nm soft_limit, Nm hard_limit) {
        scene.problem.ownership[member] = {Tie::path, q1_id};
        PadGap soft{q1_id, member, {}, soft_limit, Sense::at_most, "owner of " + scene.problem.parts[member].reference,
                    true, false, soft_limit, true};
        scene.problem.constraints.soft_gaps.push_back(soft);
        soft.source = "hold of " + scene.problem.parts[member].reference;
        soft.derived = true;
        soft.limit = hard_limit;
        scene.problem.constraints.pad_gaps.push_back(soft);
    };
    add_owned(u1_id, fixture::reseat_u1_limit, fixture::construct_reach);
    add_owned(u2_id, fixture::reseat_u2_limit, fixture::construct_reach);
    add_owned(u3_id, fixture::reseat_u3_limit, fixture::reseat_u3_limit);
    Kernel kernel(scene.problem, scene.placement);
    kernel.set_checking(true);
    const ConstructReport report = construct_owned(kernel, fixture::construct_pitch, fixture::construct_reach, false);
    require(!kernel.parked(u1_id) && !kernel.parked(u2_id) && report.seated == 2 && kernel.violations().empty(),
            "construct_owned rolls back multi-part tap-coupled eviction and cluster search atomically without throwing");
}

void qfn_inward_cavity_rejects_opposite_face_foreign_pad() {
    Scene scene;
    scene.problem.rules.copper_clearance = fixture::escape_clearance;
    scene.problem.rules.exit_width = fixture::escape_track;
    scene.problem.rules.exit_via = fixture::escape_via;
    scene.problem.rules.exit_drill = fixture::escape_drill;
    scene.problem.rules.exit_reach = fixture::escape_via + fixture::escape_clearance;
    scene.problem.rules.exit_crowd = fixture::escape_track + 2 * fixture::escape_clearance;
    scene.problem.rules.exit_pins = static_cast<std::size_t>(2 * fixture::row_pins);
    const auto chip_fp = scene.footprint("qfn", row_chip());
    const auto dot_fp = scene.footprint("dot", square_variant(fixture::strip_pad, 1, false));
    const auto gnd = scene.net("GND", Category::plane);
    const auto sig_a = scene.net("SIG_A", Category::signal);
    const auto sig_b = scene.net("SIG_B", Category::signal);
    const auto other = scene.net("OTHER", Category::signal);
    scene.problem.rules.via_net = static_cast<int>(gnd);
    scene.add("U6", "reg", chip_fp, fixture::chip_site);
    const auto wire = [&](std::size_t part, std::size_t pad, std::size_t net) {
        scene.problem.parts[part].pad_nets[pad] = static_cast<int>(net);
        scene.problem.nets[net].pins.push_back({part, pad});
    };
    wire(0, 0, sig_a);
    wire(0, 1, gnd);
    wire(0, 2, gnd);
    wire(0, 3, sig_b);
    const Point pin_centre{fixture::chip_site.x - fixture::chip_half,
                           fixture::chip_site.y + fixture::row_start + fixture::row_pitch};
    const Nm in_dist = fixture::row_reach + fixture::escape_via / 2 + fixture::escape_clearance;
    const Point cavity_centre{pin_centre.x + in_dist, pin_centre.y};
    const Point clear_centre{cavity_centre.x + fixture::cavity_clear_shift, pin_centre.y};
    scene.add("R6", "reg", dot_fp, cavity_centre, Face::bottom);
    scene.connect(other, 1);
    require(has(Kernel(scene.problem, scene.placement).violations(), Breach::exit),
            "an opposite-face different-net passive pad inside a flanked QFN pin inward cavity breaches exit");
    scene.problem.parts[1].pad_nets[0] = static_cast<int>(gnd);
    require(Kernel(scene.problem, scene.placement).violations().empty(),
            "an opposite-face same-net pad inside the flanked QFN pin inward cavity is legal");
    scene.problem.parts[1].pad_nets[0] = static_cast<int>(other);
    scene.placement[1].at = clear_centre;
    const Kernel clear_kernel(scene.problem, scene.placement);
    require(clear_kernel.violations().empty(),
            "an opposite-face passive pad clear of the flanked QFN pin inward cavity is legal");
    const auto refused = clear_kernel.rejection(1, {cavity_centre, Turn::none, Face::bottom});
    require(refused && refused->kind == Breach::exit,
            "moving an opposite-face foreign-net pad into the flanked QFN inward cavity is rejected");
}

void diff_pair_nets_matches_suffix_and_infix_pairs() {
    Scene scene;
    const auto usb_dp = scene.net("USB_DP", Category::signal);
    const auto usb_dn = scene.net("USB_DN", Category::signal);
    const auto uart_dp = scene.net("USB_UART_DP_CONN", Category::signal);
    const auto uart_dm = scene.net("USB_UART_DM_CONN", Category::signal);
    const auto eth_p = scene.net("eth_mdi0_p_conn", Category::signal);
    const auto eth_n = scene.net("ETH_MDI0_N_CONN", Category::signal);
    const auto can_p = scene.net("CAN+", Category::signal);
    const auto can_n = scene.net("CAN-", Category::signal);
    scene.net("CLK_SINGLE", Category::signal);
    scene.net("VDD_P", Category::power);
    scene.net("VDD_N", Category::power);
    const auto pairs = diff_pair_nets(scene.problem);
    const auto has_pair = [&](std::size_t a, std::size_t b) {
        return std::any_of(pairs.begin(), pairs.end(), [&](const auto& item) {
            return (item.first == a && item.second == b) || (item.first == b && item.second == a);
        });
    };
    require(pairs.size() == 2 + 2, "diff_pair_nets finds all four suffix and infix signal pairs and ignores power/single nets");
    require(has_pair(usb_dp, usb_dn), "diff_pair_nets matches _DP/_DN suffix pair");
    require(has_pair(uart_dp, uart_dm), "diff_pair_nets matches _DP_/_DM_ infix pair");
    require(has_pair(eth_p, eth_n), "diff_pair_nets matches case-insensitive _P_/_N_ infix pair");
    require(has_pair(can_p, can_n), "diff_pair_nets matches +/- suffix pair");
}

void diff_pair_peers_keep_opposite_face_clearance() {
    Scene scene;
    const auto chip = scene.footprint("chip", square_variant(fixture::body_half, fixture::subject_pins, false));
    const auto res = scene.footprint("res", square_variant(fixture::body_half, fixture::passive_pins, false));
    scene.add("U1", "usb", chip, fixture::subject_site).fixed = true;
    scene.add("U2", "usb", chip, fixture::subject_site, Face::bottom);
    const auto dp = scene.net("USB_DP", Category::signal);
    const auto dn = scene.net("USB_DN", Category::signal);
    const auto wire = [&](std::size_t part, std::size_t pad, std::size_t net) {
        scene.problem.parts[part].pad_nets[pad] = static_cast<int>(net);
        scene.problem.nets[net].pins.push_back({part, pad});
    };
    wire(0, 0, dp);
    wire(0, 1, dn);
    wire(1, 0, dp);
    wire(1, 1, dn);
    require(has(Kernel(scene.problem, scene.placement).violations(), Breach::overlap),
            "stacked opposite-face multi-pin diff-pair peers breach overlap");
    scene.placement[1].at = fixture::diff_stack_near;
    require(has(Kernel(scene.problem, scene.placement).violations(), Breach::overlap),
            "opposite-face multi-pin diff-pair peers closer than diff_opposite_face_gap breach overlap");
    scene.placement[1].at = fixture::diff_stack_clear;
    const Kernel clear_kernel(scene.problem, scene.placement);
    require(clear_kernel.violations().empty(),
            "opposite-face multi-pin diff-pair peers at diff_opposite_face_gap are legal");
    const auto refused = clear_kernel.rejection(1, {fixture::diff_stack_near, Turn::none, Face::bottom});
    require(refused && refused->kind == Breach::overlap,
            "moving an opposite-face diff-pair peer within diff_opposite_face_gap is rejected");
    scene.placement[1].at = fixture::subject_site;
    scene.problem.parts[1].fixed = true;
    require(Kernel(scene.problem, scene.placement).violations().empty(),
            "two fixed diff-pair peers do not create an unfixable opposite-face breach");
    scene.problem.parts[1].fixed = false;
    scene.problem.parts[1].footprint = res;
    scene.problem.parts[1].pad_nets = {static_cast<int>(dp), static_cast<int>(dn)};
    scene.problem.parts[1].fanout_pins = fixture::passive_pins;
    require(Kernel(scene.problem, scene.placement).violations().empty(),
            "two-pin termination resistor opposite a diff-pair peer remains exempt");
}

void turn_about_handles_interleaved_usbc_and_passthrough_esd() {
    {
        Scene scene;
        scene.problem.rules.compare_guard = 1;
        Variant usbc_var;
        usbc_var.gate_box = {-fixture::chip_half, -fixture::chip_half, fixture::chip_half, fixture::chip_half};
        usbc_var.body_box = usbc_var.gate_box;
        usbc_var.court_boxes.push_back(usbc_var.gate_box);
        const auto add_pad = [](Variant& var, const char* name, Point at) {
            const Box box{at.x - fixture::strip_pad, at.y - fixture::strip_pad, at.x + fixture::strip_pad,
                          at.y + fixture::strip_pad};
            var.pads.push_back({name, at, box, false, 0});
            var.pad_hull = var.pad_hull ? united(*var.pad_hull, box) : box;
        };
        add_pad(usbc_var, "A6", {fixture::unit, fixture::strip_reach});
        add_pad(usbc_var, "B6", {fixture::unit, -fixture::pad_half});
        add_pad(usbc_var, "A7", {fixture::unit, -fixture::strip_reach});
        add_pad(usbc_var, "B7", {fixture::unit, fixture::pad_half});
        index_names(usbc_var);
        Variant down_var;
        down_var.gate_box = {-fixture::body_half, -fixture::body_half, fixture::body_half, fixture::body_half};
        down_var.body_box = down_var.gate_box;
        down_var.court_boxes.push_back(down_var.gate_box);
        add_pad(down_var, "1", {-fixture::pad_half, -fixture::pad_half});
        add_pad(down_var, "2", {-fixture::pad_half, fixture::pad_half});
        index_names(down_var);
        const auto usbc_fp = scene.footprint("usbc", usbc_var, false);
        const auto down_fp = scene.footprint("down", down_var, false);
        scene.add("J1", "usb", usbc_fp, fixture::usbc_site).fixed = true;
        scene.add("W1", "anchor", down_fp, fixture::usbc_east_anchor).fixed = true;
        scene.add("W2", "anchor", down_fp, fixture::usbc_south_anchor).fixed = true;
        const std::size_t dev = scene.problem.parts.size();
        scene.add("U1", "usb", down_fp, fixture::subject_site);
        const auto dp = scene.net("USB_DP", Category::signal);
        const auto dn = scene.net("USB_DN", Category::signal);
        const auto wire = [&](std::size_t part, std::size_t pad, std::size_t net) {
            scene.problem.parts[part].pad_nets[pad] = static_cast<int>(net);
            scene.problem.nets[net].pins.push_back({part, pad});
        };
        wire(0, 0, dp);
        wire(0, 1, dp);
        wire(0, 2, dn);
        wire(0, 3, dn);
        wire(dev, 0, dp);
        wire(dev, 1, dn);
        scene.problem.ownership.assign(scene.problem.parts.size(), {Tie::none, std::nullopt});
        const LaidProblem laid = lay_problem(scene.problem, scene.placement, LayFlags{});
        require(laid.placement[dev].turn == Turn::none,
                "turn_about searches interleaved USB-C pad pairs and keeps zero-crossing 0-degree orientation");
    }
    const auto check_esd = [](Turn start_turn) {
        Scene scene;
        scene.problem.rules.compare_guard = 1;
        const auto add_pad = [](Variant& var, const char* name, Point at) {
            const Box box{at.x - fixture::strip_pad, at.y - fixture::strip_pad, at.x + fixture::strip_pad,
                          at.y + fixture::strip_pad};
            var.pads.push_back({name, at, box, false, 0});
            var.pad_hull = var.pad_hull ? united(*var.pad_hull, box) : box;
        };
        Variant esd_var;
        esd_var.gate_box = {-fixture::esd_half_x, -fixture::esd_half_y, fixture::esd_half_x, fixture::esd_half_y};
        esd_var.body_box = esd_var.gate_box;
        esd_var.court_boxes.push_back(esd_var.gate_box);
        add_pad(esd_var, "1", {-fixture::esd_pad_x, fixture::pad_half});
        add_pad(esd_var, "2", {-fixture::esd_pad_x, -fixture::pad_half});
        add_pad(esd_var, "3", {fixture::esd_pad_x, fixture::pad_half});
        add_pad(esd_var, "4", {fixture::esd_pad_x, -fixture::pad_half});
        index_names(esd_var);
        const auto pair_fp = scene.footprint("pair", diff_pair_variant(), false);
        const auto esd_fp = scene.footprint("esd", esd_var, false);
        const auto wall_fp = scene.footprint("wall", block_variant(fixture::wall_long, fixture::wall_thin), false);
        scene.add("J1", "usb", pair_fp, fixture::usbc_site).fixed = true;
        scene.add("U1", "usb", pair_fp, fixture::usbc_east_anchor).fixed = true;
        scene.add("WN", "wall", wall_fp, fixture::esd_wall_north).fixed = true;
        scene.add("WS", "wall", wall_fp, fixture::esd_wall_south).fixed = true;
        const std::size_t esd = scene.problem.parts.size();
        scene.add("D1", "usb", esd_fp, fixture::subject_site);
        scene.placement[esd].turn = start_turn;
        const auto conn_p = scene.net("USB_CONN_P", Category::signal);
        const auto conn_n = scene.net("USB_CONN_N", Category::signal);
        const auto host_p = scene.net("USB_HOST_P", Category::signal);
        const auto host_n = scene.net("USB_HOST_N", Category::signal);
        const auto wire = [&](std::size_t part, std::size_t pad, std::size_t net) {
            scene.problem.parts[part].pad_nets[pad] = static_cast<int>(net);
            scene.problem.nets[net].pins.push_back({part, pad});
        };
        wire(0, 0, conn_p);
        wire(0, 1, conn_n);
        wire(1, 0, host_p);
        wire(1, 1, host_n);
        wire(esd, 0, conn_p);
        wire(esd, 1, conn_n);
        wire(esd, 2, host_p);
        wire(esd, 3, host_n);
        scene.problem.ownership.assign(scene.problem.parts.size(), {Tie::none, std::nullopt});
        const LaidProblem laid = lay_problem(scene.problem, scene.placement, LayFlags{});
        require(laid.placement[esd].turn == Turn::none,
                "turn_about refuses 180-degree flow reversal on a pass-through ESD array");
    };
    check_esd(Turn::none);
    check_esd(Turn::half);
}

void sw_corridor_protects_switching_highway_and_exempts_cboot() {
    const auto make_reg = [](Scene& scene) {
        Variant ic_var;
        ic_var.gate_box = {-fixture::chip_half, -fixture::chip_half, fixture::chip_half, fixture::chip_half};
        ic_var.body_box = ic_var.gate_box;
        ic_var.court_boxes.push_back(ic_var.gate_box);
        const auto add_pin = [&](const char* name, Point at) {
            const Box box{at.x - fixture::strip_pad, at.y - fixture::strip_pad, at.x + fixture::strip_pad,
                          at.y + fixture::strip_pad};
            ic_var.pads.push_back({name, at, box, false, 0});
            ic_var.pad_hull = ic_var.pad_hull ? united(*ic_var.pad_hull, box) : box;
        };
        add_pin("1", {fixture::chip_half, 0});
        add_pin("2", {fixture::chip_half, -fixture::unit});
        add_pin("3", {fixture::chip_half, fixture::unit});
        add_pin("4", {-fixture::chip_half, 0});
        index_names(ic_var);
        return scene.footprint("reg_sw", ic_var, false);
    };
    const HoldPolicy policy{fixture::sw_loose_reach, fixture::land_spill, fixture::tie_reach, fixture::local_loop_limit};
    {
        Scene scene;
        scene.problem.rules.compare_guard = 1;
        const auto ic_fp = make_reg(scene);
        const auto ind_fp = scene.footprint("sw_ind", box_cap_variant(fixture::ind_half_x, fixture::ind_half_y), false);
        const auto cap_fp = scene.footprint("sw_cap", box_cap_variant(fixture::unit, fixture::pad_half));
        Part& ic = scene.add("U1", "buck", ic_fp, fixture::subject_site);
        ic.part_class = schgen::PartClass::integrated_circuit;
        ic.fixed = true;
        Part& c_vin = scene.add("C1", "buck", cap_fp, fixture::sw_cap_far_vin);
        c_vin.part_class = schgen::PartClass::capacitor;
        Part& ind = scene.add("L1", "buck", ind_fp, fixture::cap_far_site);
        ind.part_class = schgen::PartClass::inductor;
        ind.field_source = true;
        Part& c_boot = scene.add("C2", "buck", cap_fp, fixture::sw_cap_far_boot);
        c_boot.part_class = schgen::PartClass::capacitor;
        const auto sw = scene.net("SW", Category::signal);
        const auto cboot = scene.net("CBOOT", Category::signal);
        const auto vin = scene.net("VIN", Category::power);
        const auto vout = scene.net("VOUT", Category::power);
        const auto gnd = scene.net("GND", Category::plane);
        const auto wire = [&](std::size_t part, std::size_t pad, std::size_t net) {
            scene.problem.parts[part].pad_nets[pad] = static_cast<int>(net);
            scene.problem.nets[net].pins.push_back({part, pad});
        };
        const std::size_t pad_sw = 0, pad_boot = 1, pad_vin = 2, pad_gnd = pad_vin + 1;
        wire(0, pad_sw, sw);
        wire(0, pad_boot, cboot);
        wire(0, pad_vin, vin);
        wire(0, pad_gnd, gnd);
        wire(1, 0, vin);
        wire(1, 1, gnd);
        wire(2, 0, sw);
        wire(2, 1, vout);
        const std::size_t boot_id = 2 + 1;
        wire(boot_id, 0, cboot);
        wire(boot_id, 1, sw);
        Intent intent;
        intent.claims.push_back({1, 0, {pad_vin}, fixture::tap_limit, "bypass", true});
        intent.claims.push_back({2, 0, {pad_sw}, fixture::sw_loose_reach, "inductor", true});
        intent.claims.push_back({boot_id, 0, {pad_boot}, fixture::tap_limit, "bootstrap", true});
        derive_ownership(scene.problem, scene.placement, policy, intent);
        Kernel kernel(scene.problem, scene.placement);
        const ConstructReport report = construct_owned(kernel, fixture::construct_pitch, fixture::construct_reach, false);
        require(report.unseated.empty() && kernel.violations().empty(),
                "construct_owned seats switching inductor ahead of VIN cap and CBOOT legally");
        const auto vin_corridors = sw_node_corridors(kernel, 0, kernel.placement()[0], 1);
        const auto ind_corridors = sw_node_corridors(kernel, 0, kernel.placement()[0], 2);
        const auto boot_corridors = sw_node_corridors(kernel, 0, kernel.placement()[0], boot_id);
        require(!vin_corridors.empty(), "non-SW passive sees regulator SW-to-L corridor");
        require(ind_corridors.empty(), "switching inductor is exempt from its own SW corridor");
        require(boot_corridors.empty(), "CBOOT connected to SW node is exempt from SW corridor penalty");
        require(blocked_sw_corridors(scene.problem, 1, kernel.placement()[1], kernel.placement()[0].face, vin_corridors) == 0,
                "construct_owned seats VIN cap clear of the IC.SW-to-L.SW corridor");
    }
    {
        Scene scene;
        scene.problem.rules.compare_guard = 1;
        const auto ic_fp = make_reg(scene);
        const auto ind_fp = scene.footprint("sw_ind", box_cap_variant(fixture::ind_half_x, fixture::ind_half_y), false);
        const auto cap_fp = scene.footprint("sw_cap", box_cap_variant(fixture::unit, fixture::pad_half), false);
        Part& ic = scene.add("U1", "buck", ic_fp, fixture::subject_site);
        ic.part_class = schgen::PartClass::integrated_circuit;
        ic.fixed = true;
        Part& ind = scene.add("L1", "buck", ind_fp, fixture::sw_ind_fixed);
        ind.part_class = schgen::PartClass::inductor;
        ind.field_source = true;
        ind.fixed = true;
        Part& c_vin = scene.add("C1", "buck", cap_fp, fixture::sw_cap_blocking);
        c_vin.part_class = schgen::PartClass::capacitor;
        const auto sw = scene.net("SW", Category::signal);
        const auto vin = scene.net("VIN", Category::power);
        const auto vout = scene.net("VOUT", Category::power);
        const auto gnd = scene.net("GND", Category::plane);
        const auto wire = [&](std::size_t part, std::size_t pad, std::size_t net) {
            scene.problem.parts[part].pad_nets[pad] = static_cast<int>(net);
            scene.problem.nets[net].pins.push_back({part, pad});
        };
        const std::size_t pad_sw = 0, pad_vin = 2, pad_gnd = pad_vin + 1;
        wire(0, pad_sw, sw);
        wire(0, pad_vin, vin);
        wire(0, pad_gnd, gnd);
        wire(1, 0, sw);
        wire(1, 1, vout);
        wire(2, 0, vin);
        wire(2, 1, gnd);
        Intent intent;
        intent.claims.push_back({2, 0, {pad_vin}, fixture::sw_loose_reach, "bypass", true});
        derive_ownership(scene.problem, scene.placement, policy, intent);
        Kernel kernel(scene.problem, scene.placement);
        const auto corridors = sw_node_corridors(kernel, 0, kernel.placement()[0], 2);
        require(blocked_sw_corridors(scene.problem, 2, kernel.placement()[2], kernel.placement()[0].face, corridors) == 1,
                "VIN cap starts blocking the direct IC.SW-to-L.SW highway");
        attract(kernel, fixture::construct_pitch, fixture::tap_limit);
        require(blocked_sw_corridors(scene.problem, 2, kernel.placement()[2], kernel.placement()[0].face, corridors) == 0 &&
                    kernel.violations().empty(),
                "attract moves a non-SW cap out of the IC.SW-to-L.SW highway");
    }
}

void high_z_divider_clusters_beside_ic_pin_and_each_other() {
    const auto build = []() {
        Scene scene;
        scene.problem.rules.compare_guard = 1;
        Variant ic_var;
        ic_var.gate_box = {-fixture::chip_half, -fixture::chip_half, fixture::chip_half, fixture::chip_half};
        ic_var.body_box = ic_var.gate_box;
        ic_var.court_boxes.push_back(ic_var.gate_box);
        const auto add_pin = [&](const char* name, Point at) {
            const Box box{at.x - fixture::strip_pad, at.y - fixture::strip_pad, at.x + fixture::strip_pad,
                          at.y + fixture::strip_pad};
            ic_var.pads.push_back({name, at, box, false, 0});
            ic_var.pad_hull = ic_var.pad_hull ? united(*ic_var.pad_hull, box) : box;
        };
        add_pin("1", {fixture::chip_half, 0});
        add_pin("2", {-fixture::chip_half, -fixture::unit});
        add_pin("3", {-fixture::chip_half, fixture::unit});
        add_pin("4", {0, fixture::chip_half});
        index_names(ic_var);
        const auto ic_fp = scene.footprint("reg_fb", ic_var, false);
        const auto pass_fp = scene.footprint("div_pass", box_cap_variant(fixture::unit, fixture::pad_half));
        Part& ic = scene.add("U1", "buck", ic_fp, fixture::subject_site);
        ic.part_class = schgen::PartClass::integrated_circuit;
        ic.fixed = true;
        Part& r_top = scene.add("R1", "buck", pass_fp, fixture::div_rtop_far);
        r_top.part_class = schgen::PartClass::resistor;
        Part& r_bot = scene.add("R2", "buck", pass_fp, fixture::div_rbot_far);
        r_bot.part_class = schgen::PartClass::resistor;
        Part& c_ff = scene.add("C1", "buck", pass_fp, fixture::div_cff_far);
        c_ff.part_class = schgen::PartClass::capacitor;
        const auto fb = scene.net("FB", Category::signal);
        const auto vin = scene.net("VIN", Category::power);
        const auto vout = scene.net("VOUT", Category::power);
        const auto gnd = scene.net("GND", Category::plane);
        const auto wire = [&](std::size_t part, std::size_t pad, std::size_t net) {
            scene.problem.parts[part].pad_nets[pad] = static_cast<int>(net);
            scene.problem.nets[net].pins.push_back({part, pad});
        };
        const std::size_t pad_fb = 0, pad_vin = 1, pad_vout = 2, pad_gnd = pad_vout + 1;
        wire(0, pad_fb, fb);
        wire(0, pad_vin, vin);
        wire(0, pad_vout, vout);
        wire(0, pad_gnd, gnd);
        wire(1, 0, fb);
        wire(1, 1, vout);
        wire(2, 0, fb);
        wire(2, 1, gnd);
        const std::size_t cff_id = 2 + 1;
        wire(cff_id, 0, fb);
        wire(cff_id, 1, vout);
        return scene;
    };
    const HoldPolicy policy{fixture::tap_limit, fixture::land_spill, fixture::tie_reach, fixture::local_loop_limit};
    const std::size_t cff_id = 2 + 1;
    const auto verify_cluster = [&](Scene& scene, const Intent& intent) {
        derive_ownership(scene.problem, scene.placement, policy, intent);
        require(scene.problem.ownership[1].owner == 0 && scene.problem.ownership[2].owner == 0 &&
                    scene.problem.ownership[cff_id].owner == 0,
                "all three FB divider passives are owned by the regulator IC");
        const auto& soft = scene.problem.constraints.soft_gaps;
        const std::size_t expected_rules = 2 + 2 + 1;
        require(soft.size() == expected_rules,
                "three-part high-Z divider emits three IC.FB owner gaps and two acyclic sibling ties");
        for (const PadGap& rule : soft) {
            require(rule.same_face && !rule.or_under && rule.limit == fixture::local_loop_limit,
                    "divider owner and sibling rules require same face and tighten to local_loop_reach");
        }
        Kernel kernel(scene.problem, scene.placement);
        const ConstructReport built = construct_owned(kernel, fixture::construct_pitch, fixture::construct_reach, false);
        require(built.unseated.empty() && kernel.violations().empty(),
                "construct_owned seats the full FB divider cluster legally");
        const AttractReport attracted = attract(kernel, fixture::construct_pitch, fixture::tap_limit);
        require(attracted.met_after == expected_rules && kernel.violations().empty(),
                "attract satisfies every IC.FB and inter-divider proximity rule");
        for (const PadGap& rule : soft) {
            require(kernel.placement()[rule.member].face == kernel.placement()[0].face,
                    "every FB divider passive stays on the regulator face");
            require(pad_gap_length(scene.problem, rule, kernel.placement()) <= fixture::local_loop_limit,
                    "every FB divider passive sits within local_loop_reach of IC.FB and its divider lead");
        }
    };
    {
        Scene scene = build();
        verify_cluster(scene, Intent{});
    }
    {
        Scene scene = build();
        Intent intent;
        intent.claims.push_back({1, 0, {0}, fixture::sw_loose_reach, "feedback", false});
        intent.claims.push_back({2, 0, {0}, fixture::sw_loose_reach, "feedback", false});
        intent.claims.push_back({cff_id, 0, {0}, fixture::sw_loose_reach, "feedback", false});
        verify_cluster(scene, intent);
    }
}

void path_unit_relaxes_derived_hold_for_displaced_top_only_blocker() {
    Scene scene;
    scene.problem.rules.compare_guard = 1;
    Variant jack_var;
    jack_var.gate_box = {-fixture::relax_jack_hx, -fixture::relax_jack_hy, fixture::relax_jack_hx, fixture::relax_jack_hy};
    jack_var.body_box = jack_var.gate_box;
    jack_var.court_boxes.push_back(jack_var.gate_box);
    for (const Nm y : {fixture::relax_jack_pad_y, -fixture::relax_jack_pad_y}) {
        const Box box{-fixture::pad_half, y - fixture::pad_half, fixture::pad_half, y + fixture::pad_half};
        jack_var.pads.push_back({std::to_string(jack_var.pads.size() + 1), {0, y}, box, false, 0});
        jack_var.pad_hull = jack_var.pad_hull ? united(*jack_var.pad_hull, box) : box;
    }
    index_names(jack_var);
    Variant big_cap_var;
    big_cap_var.gate_box = {-fixture::relax_cap_half, -fixture::relax_cap_half, fixture::relax_cap_half, fixture::relax_cap_half};
    big_cap_var.body_box = big_cap_var.gate_box;
    big_cap_var.court_boxes.push_back(big_cap_var.gate_box);
    for (const Nm x : {-fixture::relax_cap_pad_x, fixture::relax_cap_pad_x}) {
        const Box box{x - fixture::pad_half, -fixture::pad_half, x + fixture::pad_half, fixture::pad_half};
        big_cap_var.pads.push_back({std::to_string(big_cap_var.pads.size() + 1), {x, 0}, box, false, 0});
        big_cap_var.pad_hull = big_cap_var.pad_hull ? united(*big_cap_var.pad_hull, box) : box;
    }
    index_names(big_cap_var);
    const auto jack_fp = scene.footprint("north_jack", jack_var, false);
    const auto path_fp = scene.footprint("path_smd", square_variant(fixture::body_half, fixture::passive_pins, false));
    const auto cap_fp = scene.footprint("big_cap", big_cap_var);
    const auto wall_fp = scene.footprint("east_wall", block_variant(fixture::relax_wall_half, fixture::relax_wall_half), false);
    Part& jack = scene.add("J", "inlet", jack_fp, fixture::relax_jack_site);
    jack.connector = true;
    jack.fixed = true;
    jack.edge = EdgeRule{{0, -1}, {0, 1}, fixture::edge_reach, fixture::relax_jack_site.y};
    scene.add("F", "inlet", path_fp, fixture::relax_f_site);
    scene.add("Q", "inlet", path_fp, fixture::relax_q_site);
    const std::size_t c1_id = scene.problem.parts.size();
    Part& c1 = scene.add("C1", "inlet", cap_fp, fixture::relax_c1_site);
    c1.part_class = schgen::PartClass::capacitor;
    c1.top_only = true;
    scene.placement[c1_id].turn = Turn::half;
    const std::size_t c2_id = scene.problem.parts.size();
    Part& c2 = scene.add("C2", "inlet", cap_fp, fixture::relax_c2_site);
    c2.part_class = schgen::PartClass::capacitor;
    c2.top_only = true;
    scene.placement[c2_id].turn = Turn::three_quarter;
    scene.add("W", "wall", wall_fp, fixture::relax_wall_site).fixed = true;
    const auto vin = scene.net("VIN", Category::power);
    const auto mid = scene.net("VMID", Category::power);
    const auto vout = scene.net("VOUT", Category::power);
    const auto gnd = scene.net("GND", Category::plane);
    const auto wire = [&](std::size_t part, std::size_t pad, std::size_t net) {
        scene.problem.parts[part].pad_nets[pad] = static_cast<int>(net);
        scene.problem.nets[net].pins.push_back({part, pad});
    };
    wire(0, 0, vin);
    wire(0, 1, gnd);
    wire(1, 0, vin);
    wire(1, 1, mid);
    wire(2, 0, mid);
    wire(2, 1, vout);
    wire(c1_id, 0, vin);
    wire(c1_id, 1, gnd);
    wire(c2_id, 0, vin);
    wire(c2_id, 1, gnd);
    scene.problem.ownership.assign(scene.problem.parts.size(), {Tie::none, std::nullopt});
    scene.problem.ownership[c1_id] = {Tie::rail, 0};
    scene.problem.ownership[c2_id] = {Tie::rail, 0};
    const auto add_path = [&](std::size_t anchor, std::size_t member) {
        PadGap link{anchor, member, {0}, fixture::tap_limit, Sense::at_most, "heavy-current path", true, false, fixture::tap_limit};
        link.path = true;
        link.same_face = true;
        link.member_names = {0};
        link.track = fixture::wide_track;
        scene.problem.constraints.soft_gaps.push_back(link);
    };
    add_path(0, 1);
    add_path(1, 2);
    const auto add_hold = [&](std::size_t member, bool derived, Sense sense, Nm limit) {
        PadGap hold{0, member, {0}, limit, sense, "hold", true, derived, fixture::relax_tight_reach};
        hold.member_names = {0};
        scene.problem.constraints.pad_gaps.push_back(hold);
    };
    add_hold(c1_id, true, Sense::at_most, fixture::relax_tight_hold);
    add_hold(c2_id, true, Sense::at_most, fixture::relax_tight_hold);
    const std::size_t authored_idx = scene.problem.constraints.pad_gaps.size();
    add_hold(c1_id, false, Sense::at_most, fixture::relax_authored_limit);
    const std::size_t at_least_idx = scene.problem.constraints.pad_gaps.size();
    add_hold(c1_id, true, Sense::at_least, 0);
    {
        Kernel probe_kernel(scene.problem, scene.placement);
        require(probe_kernel.violations().empty(), "path-unit relaxation fixture starts legal");
        require(!probe_kernel.set_derived_hold(authored_idx, fixture::relax_probe_limit),
                "set_derived_hold refuses non-derived authored pad_gaps");
        require(!probe_kernel.set_derived_hold(at_least_idx, fixture::relax_probe_limit),
                "set_derived_hold refuses at_least pad_gaps");
        require(!probe_kernel.set_derived_hold(1, fixture::relax_tight_hold - 1),
                "set_derived_hold refuses shrinking below the base derived hold limit");
        const Snapshot before_mut = probe_kernel.snapshot();
        require(probe_kernel.set_derived_hold(1, fixture::relax_probe_limit) &&
                    probe_kernel.pad_gap_limit(1) == fixture::relax_probe_limit,
                "set_derived_hold widens an eligible derived hold");
        probe_kernel.restore(before_mut);
        require(probe_kernel.pad_gap_limit(1) == fixture::relax_tight_hold,
                "Kernel::restore rolls back CoW pad_gap_limit atomically");
    }
    Kernel kernel(scene.problem, scene.placement);
    const PathSeating seating = seat_path_units(kernel, default_squeeze());
    require(seating.report.find("LEFT") == std::string::npos,
            "seat_path_units succeeds without leaving the path behind: " + seating.report);
    require(kernel.violations().empty(), "seat_path_units leaves zero violations after relaxing C2's derived hold");
    require(kernel.placement()[c1_id].face == Face::top && kernel.placement()[c2_id].face == Face::top,
            "both top_only capacitors remain on Face::top");
    require(std::find(seating.relaxed_parts.begin(), seating.relaxed_parts.end(), c2_id) != seating.relaxed_parts.end(),
            "seating.relaxed_parts records displaced C2");
    require(kernel.pad_gap_limit(authored_idx) == fixture::relax_authored_limit,
            "authored non-derived pad_gap limit stays strictly immutable");
    const LaidProblem laid = lay_problem(scene.problem, scene.placement, LayFlags{});
    Kernel final_kernel(laid.held, laid.placement);
    final_kernel.set_board(laid.board);
    require(final_kernel.violations().empty(), "lay_problem completes cleanly with relaxed derived hold propagated");
    require(laid.placement[c1_id].face == Face::top && laid.placement[c2_id].face == Face::top,
            "lay_problem keeps both top_only capacitors on Face::top");
}

void repair_inherited_relaxes_frozen_under_ic_derived_hold() {
    Scene scene;
    scene.problem.rules.compare_guard = 1;
    Variant ic_var;
    ic_var.gate_box = {-fixture::frozen_ic_half, -fixture::frozen_ic_half, fixture::frozen_ic_half, fixture::frozen_ic_half};
    ic_var.body_box = ic_var.gate_box;
    ic_var.court_boxes.push_back(ic_var.gate_box);
    const auto add_pin = [&](const char* name, Point at) {
        const Box box{at.x - fixture::strip_pad, at.y - fixture::strip_pad, at.x + fixture::strip_pad, at.y + fixture::strip_pad};
        ic_var.pads.push_back({name, at, box, false, 0});
        ic_var.pad_hull = ic_var.pad_hull ? united(*ic_var.pad_hull, box) : box;
    };
    add_pin("1", {-fixture::frozen_ic_pin, 0});
    add_pin("2", {fixture::frozen_ic_pin, 0});
    add_pin("3", {0, -fixture::frozen_ic_pin});
    add_pin("4", {0, fixture::frozen_ic_pin});
    index_names(ic_var);
    const auto ic_fp = scene.footprint("frozen_ic", ic_var, false);
    const auto cap_fp = scene.footprint("frozen_cap", box_cap_variant(fixture::unit, fixture::pad_half));
    Part& ic = scene.add("U1", "buck", ic_fp, fixture::frozen_ic_site);
    ic.part_class = schgen::PartClass::integrated_circuit;
    ic.fixed = true;
    Part& cap = scene.add("C1", "buck", cap_fp, fixture::frozen_ic_site, Face::bottom);
    cap.part_class = schgen::PartClass::capacitor;
    const auto cboot = scene.net("CBOOT", Category::signal);
    const auto sw = scene.net("SW", Category::signal);
    const auto vin = scene.net("VIN", Category::power);
    const auto gnd = scene.net("GND", Category::plane);
    const auto wire = [&](std::size_t part, std::size_t pad, std::size_t net) {
        scene.problem.parts[part].pad_nets[pad] = static_cast<int>(net);
        scene.problem.nets[net].pins.push_back({part, pad});
    };
    const std::size_t pad_cboot = 0, pad_sw = 1, pad_vin = 2, pad_gnd = pad_vin + 1;
    wire(0, pad_cboot, cboot);
    wire(0, pad_sw, sw);
    wire(0, pad_vin, vin);
    wire(0, pad_gnd, gnd);
    wire(1, 0, cboot);
    wire(1, 1, sw);
    derive_ownership(scene.problem, scene.placement, hold_policy(), Intent{});
    require(scene.problem.constraints.soft_gaps.size() == 2 && scene.problem.constraints.pad_gaps.size() == 2,
            "frozen under-IC loop capacitor receives two same-face soft gaps and two derived holds");
    for (const PadGap& rule : scene.problem.constraints.soft_gaps)
        require(rule.same_face && !rule.or_under, "both loop soft gaps require same face without or_under");
    require(Kernel(scene.problem, scene.placement).violations().empty(),
            "handed-over bottom placement directly under the IC starts legal under its frozen holds");
    const Nm board_span = static_cast<Nm>(std::hypot(static_cast<double>(scene.problem.board.width),
                                                     static_cast<double>(scene.problem.board.height)));
    const Nm slack = hold_policy().hold_slack;
    {
        Kernel repair_kernel(scene.problem, scene.placement);
        StageResult repaired;
        repair_start(repair_kernel, default_squeeze(), repaired, [](bool) {});
        require(repair_kernel.placement()[1].face == Face::top && repair_kernel.violations().empty(),
                "repair_start moves C1 onto Face::top with zero violations");
        bool grew = false;
        for (std::size_t ri = 0; ri < scene.problem.constraints.pad_gaps.size(); ++ri) {
            const PadGap& hold = scene.problem.constraints.pad_gaps[ri];
            const Nm actual = pad_gap_length(scene.problem, hold, repair_kernel.placement());
            const Nm expected = std::max(hold.limit, std::max(hold.reach, actual) + slack);
            const Nm active = repair_kernel.pad_gap_limit(ri);
            require(active == expected && active < board_span,
                    "repair_inherited immediately re-tightens each relaxed derived hold around the new top-face pose");
            if (active > hold.limit) grew = true;
        }
        require(grew, "at least one frozen under-IC derived hold grew to fit outside the IC courtyard");
    }
    const LaidProblem laid = lay_problem(scene.problem, scene.placement, LayFlags{});
    require(laid.placement[1].face == Face::top,
            "lay_problem moves the under-IC capacitor cleanly onto Face::top by relaxing its frozen derived holds");
    Kernel final_kernel(laid.held, laid.placement);
    final_kernel.set_board(laid.board);
    require(final_kernel.violations().empty(), "lay_problem leaves zero violations after moving C1 to Face::top");
    for (const PadGap& hold : laid.held.constraints.pad_gaps) {
        const Nm actual = pad_gap_length(laid.held, hold, laid.placement);
        require(hold.limit >= actual && hold.limit < board_span,
                "propagated derived holds remain legal and tightly bounded after lay_problem");
    }
}

void test_point_clears_opposite_face_mlcc_and_inductor_soft_penalty() {
    {
        Scene scene;
        const auto cap_fp = scene.footprint("mlcc", square_variant(fixture::body_half, fixture::passive_pins, false));
        const auto tp_fp = scene.footprint("tp", square_variant(fixture::pad_half, 1, false));
        Part& cap = scene.add("C1", "pwr", cap_fp, fixture::subject_site);
        cap.part_class = schgen::PartClass::capacitor;
        Part& tp = scene.add("TP1", "pwr", tp_fp, fixture::subject_site, Face::bottom);
        tp.part_class = schgen::PartClass::test_point;
        require(has(Kernel(scene.problem, scene.placement).violations(), Breach::overlap),
                "a test point directly opposite a 2-pin ceramic capacitor breaches overlap");
        scene.placement.back().at = fixture::starved_site;
        const Kernel apart(scene.problem, scene.placement);
        require(apart.violations().empty(), "a test point clear of an opposite-face 2-pin capacitor is legal");
        const auto stacked = apart.rejection(1, {fixture::subject_site, Turn::none, Face::bottom});
        require(stacked && stacked->kind == Breach::overlap,
                "moving a test point opposite a 2-pin capacitor is refused");
        scene.placement.back().at = fixture::subject_site;
        scene.problem.parts.front().part_class = schgen::PartClass::resistor;
        require(Kernel(scene.problem, scene.placement).violations().empty(),
                "a test point opposite a 2-pin resistor is permitted");
        scene.problem.parts.front().part_class = schgen::PartClass::capacitor;
        scene.problem.parts.front().fixed = scene.problem.parts.back().fixed = true;
        require(Kernel(scene.problem, scene.placement).violations().empty(),
                "two fixed parts do not create an unfixable test-point opposite-face breach");
    }
    {
        Scene scene;
        scene.problem.rules.compare_guard = 1;
        const auto ic_fp = scene.footprint("ic", square_variant(fixture::chip_half, fixture::row_pins, false), false);
        const auto ind_fp = scene.footprint("ind", box_cap_variant(fixture::ind_half_x, fixture::ind_half_y), false);
        const auto res_fp = scene.footprint("res", box_cap_variant(fixture::unit, fixture::pad_half));
        Part& ic = scene.add("U1", "buck", ic_fp, fixture::subject_site);
        ic.part_class = schgen::PartClass::integrated_circuit;
        ic.fixed = true;
        Part& ind = scene.add("L1", "buck", ind_fp, fixture::shadow_ind_site);
        ind.part_class = schgen::PartClass::inductor;
        ind.field_source = true;
        ind.fixed = true;
        Part& res = scene.add("R1", "buck", res_fp, fixture::shadow_res_site, Face::bottom);
        res.part_class = schgen::PartClass::resistor;
        res.field_sensitive = false;
        const auto sig = scene.net("SIG", Category::signal);
        const auto gnd = scene.net("GND", Category::plane);
        const auto wire = [&](std::size_t part, std::size_t pad, std::size_t net) {
            scene.problem.parts[part].pad_nets[pad] = static_cast<int>(net);
            scene.problem.nets[net].pins.push_back({part, pad});
        };
        wire(0, 0, sig);
        wire(0, 1, gnd);
        wire(2, 0, sig);
        wire(2, 1, gnd);
        PadGap rule{0, 2, {0}, fixture::construct_reach, Sense::at_most, "owner of R1", true, false,
                    fixture::construct_reach, false, false, false};
        rule.member_names = {0};
        scene.problem.constraints.soft_gaps.push_back(rule);
        Kernel kernel(scene.problem, scene.placement);
        require(kernel.violations().empty(),
                "Kernel itself still permits a non-sensitive passive under an opposite-face switching inductor");
        require(under_field_sources(kernel, 2, kernel.placement()[2]) == 1,
                "R1 starts overlapping the opposite-face field_source courtyard");
        attract(kernel, fixture::construct_pitch, fixture::construct_reach);
        require(under_field_sources(kernel, 2, kernel.placement()[2]) == 0 && kernel.violations().empty(),
                "attract moves a non-sensitive passive out from under an opposite-face switching inductor");
    }
    {
        Scene scene;
        scene.problem.rules.compare_guard = 1;
        const auto ic_fp = scene.footprint("ic", square_variant(fixture::chip_half, fixture::row_pins, false));
        const auto cap_fp = scene.footprint("cap", square_variant(fixture::body_half, fixture::passive_pins, false));
        scene.add("U1", "logic", ic_fp, fixture::subject_site, Face::bottom);
        const Point sliver_site{fixture::subject_site.x + fixture::chip_half + fixture::body_half - fixture::sliver_overlap,
                                fixture::subject_site.y};
        scene.add("C1", "logic", cap_fp, sliver_site, Face::top);
        scene.problem.constraints.face_pairs.push_back({0, 1, "bypass", true});
        require(has(Kernel(scene.problem, scene.placement).violations(), Breach::contract),
                "an opposite-face or_under bypass overlap below judging_resolution breaches contract");
        scene.placement[1].at = {fixture::subject_site.x + fixture::chip_half, fixture::subject_site.y};
        require(Kernel(scene.problem, scene.placement).violations().empty(),
                "an opposite-face or_under bypass with full overlap clears judging_resolution legally");
    }
}

void diff_corridor_guards_partner_segment_and_centers_esd() {
    Scene scene;
    scene.problem.rules.compare_guard = 1;
    const auto make_diff_block = [&](const char* name, Nm pad_x) {
        Variant var;
        var.gate_box = {-fixture::chip_half, -fixture::chip_half, fixture::chip_half, fixture::chip_half};
        var.body_box = var.gate_box;
        var.court_boxes.push_back(var.gate_box);
        const auto add_pin = [&](const char* pin_name, Point at) {
            const Box box{at.x - fixture::strip_pad, at.y - fixture::strip_pad, at.x + fixture::strip_pad,
                          at.y + fixture::strip_pad};
            var.pads.push_back({pin_name, at, box, false, 0});
            var.pad_hull = var.pad_hull ? united(*var.pad_hull, box) : box;
        };
        add_pin("1", {pad_x, -fixture::pad_half});
        add_pin("2", {pad_x, fixture::pad_half});
        add_pin("3", {0, -fixture::chip_half});
        add_pin("4", {0, fixture::chip_half});
        index_names(var);
        return scene.footprint(name, var, false);
    };
    const auto make_esd = [&] {
        Variant var;
        var.gate_box = {-fixture::esd_half_x, -fixture::esd_half_y, fixture::esd_half_x, fixture::esd_half_y};
        var.body_box = var.gate_box;
        var.court_boxes.push_back(var.gate_box);
        const auto add_pin = [&](const char* pin_name, Point at) {
            const Box box{at.x - fixture::strip_pad, at.y - fixture::strip_pad, at.x + fixture::strip_pad,
                          at.y + fixture::strip_pad};
            var.pads.push_back({pin_name, at, box, false, 0});
            var.pad_hull = var.pad_hull ? united(*var.pad_hull, box) : box;
        };
        add_pin("1", {-fixture::esd_pad_x, -fixture::strip_pad});
        add_pin("2", {-fixture::esd_pad_x, fixture::strip_pad});
        add_pin("3", {fixture::esd_pad_x, 0});
        index_names(var);
        return scene.footprint("esd", var, false);
    };
    const auto conn_fp = make_diff_block("conn", fixture::chip_half);
    const auto ic_fp = make_diff_block("ic", -fixture::chip_half);
    const auto esd_fp = make_esd();
    const auto cap_fp = scene.footprint("cap", box_cap_variant(fixture::unit, fixture::pad_half), false);
    Part& conn = scene.add("J1", "usb", conn_fp, fixture::subject_site);
    conn.part_class = schgen::PartClass::connector;
    conn.connector = true;
    conn.fixed = true;
    Part& ic = scene.add("U1", "usb", ic_fp, fixture::diff_ic_site);
    ic.part_class = schgen::PartClass::integrated_circuit;
    ic.fixed = true;
    Part& esd = scene.add("U2", "usb", esd_fp, fixture::diff_esd_offset);
    esd.part_class = schgen::PartClass::integrated_circuit;
    Part& cap = scene.add("C1", "usb", cap_fp, fixture::diff_cap_blocking);
    cap.part_class = schgen::PartClass::capacitor;
    const auto dp = scene.net("USB_DP", Category::signal);
    const auto dm = scene.net("USB_DM", Category::signal);
    const auto vbus = scene.net("VBUS", Category::power);
    const auto gnd = scene.net("GND", Category::plane);
    const auto wire = [&](std::size_t part, std::size_t pad, std::size_t net) {
        scene.problem.parts[part].pad_nets[pad] = static_cast<int>(net);
        scene.problem.nets[net].pins.push_back({part, pad});
    };
    const std::size_t pad_dp = 0, pad_dm = 1, pad_vbus = 2, pad_gnd = pad_vbus + 1;
    wire(0, pad_dp, dp);
    wire(0, pad_dm, dm);
    wire(0, pad_vbus, vbus);
    wire(0, pad_gnd, gnd);
    wire(1, pad_dp, dp);
    wire(1, pad_dm, dm);
    wire(1, pad_vbus, gnd);
    wire(1, pad_gnd, gnd);
    wire(2, 0, dp);
    wire(2, 1, dm);
    wire(2, 2, gnd);
    const std::size_t cap_id = 2 + 1;
    wire(cap_id, 0, vbus);
    wire(cap_id, 1, gnd);
    PadGap esd_rule{0, 2, {pad_dp, pad_dm}, fixture::diff_rule_limit, Sense::at_most, "protect", true, false,
                    fixture::diff_rule_limit, true, false, true};
    esd_rule.member_names = {0, 1};
    PadGap cap_rule{0, cap_id, {pad_vbus}, fixture::diff_rule_limit, Sense::at_most, "bypass", true, false,
                    fixture::diff_rule_limit, true, false, false};
    cap_rule.member_names = {0};
    scene.problem.constraints.soft_gaps.push_back(esd_rule);
    scene.problem.constraints.soft_gaps.push_back(cap_rule);
    Kernel kernel(scene.problem, scene.placement);
    const auto start_cap_corridors = diff_pair_corridors(kernel, 0, kernel.placement()[0], cap_id);
    const auto start_esd_corridors = diff_pair_corridors(kernel, 0, kernel.placement()[0], 2);
    require(!start_cap_corridors.empty(), "diff_pair_corridors builds partner-to-partner corridors for non-pair cap");
    require(start_esd_corridors.empty(), "diff-pair ESD part is exempt from its own diff-pair corridor");
    require(blocked_sw_corridors(scene.problem, cap_id, kernel.placement()[cap_id], Face::top, start_cap_corridors) > 0,
            "bypass cap starts blocking the partner-to-partner diff-pair corridor");
    const Nm start_offset_y = kernel.placement()[2].at.y > fixture::subject_site.y
                                  ? kernel.placement()[2].at.y - fixture::subject_site.y
                                  : fixture::subject_site.y - kernel.placement()[2].at.y;
    attract(kernel, fixture::construct_pitch, fixture::diff_rule_limit);
    const Nm after_offset_y = kernel.placement()[2].at.y > fixture::subject_site.y
                                  ? kernel.placement()[2].at.y - fixture::subject_site.y
                                  : fixture::subject_site.y - kernel.placement()[2].at.y;
    require(after_offset_y < start_offset_y && after_offset_y <= fixture::unit,
            "attract centers the diff-pair ESD inline between the connector and downstream IC");
    const auto after_cap_corridors = diff_pair_corridors(kernel, 0, kernel.placement()[0], cap_id);
    require(blocked_sw_corridors(scene.problem, cap_id, kernel.placement()[cap_id], Face::top, after_cap_corridors) == 0 &&
                kernel.violations().empty(),
            "attract relocates the bypass cap clear of the partner-to-partner diff-pair corridor");
}

void evict_tries_skips_ic_overlap() {
    Scene scene;
    scene.problem.rules.compare_guard = 1;
    Variant ic_var;
    ic_var.gate_box = {-fixture::chip_half, -fixture::chip_half, fixture::chip_half, fixture::chip_half};
    ic_var.body_box = ic_var.gate_box;
    ic_var.court_boxes.push_back(ic_var.gate_box);
    const auto add_pin = [&](const char* name, Point at) {
        const Box box{at.x - fixture::strip_pad, at.y - fixture::strip_pad, at.x + fixture::strip_pad,
                      at.y + fixture::strip_pad};
        ic_var.pads.push_back({name, at, box, false, 0});
        ic_var.pad_hull = ic_var.pad_hull ? united(*ic_var.pad_hull, box) : box;
    };
    add_pin("1", {fixture::chip_half, 0});
    add_pin("2", {-fixture::chip_half, -fixture::unit});
    add_pin("3", {-fixture::chip_half, fixture::unit});
    add_pin("4", {0, fixture::chip_half});
    index_names(ic_var);
    const auto ic_fp = scene.footprint("ic", ic_var, false);
    const auto cap_fp = scene.footprint("cap", box_cap_variant(fixture::unit, fixture::pad_half), false);
    const auto wall_h = scene.footprint("wall_h", box_cap_variant(fixture::wall_long, fixture::body_half), false);
    const auto wall_v = scene.footprint("wall_v", box_cap_variant(fixture::body_half, fixture::wall_long), false);
    Part& ic = scene.add("U1", "pwr", ic_fp, fixture::subject_site);
    ic.part_class = schgen::PartClass::integrated_circuit;
    ic.fixed = true;
    Part& blk = scene.add("R1", "pwr", cap_fp, fixture::evict_blocker_site);
    blk.part_class = schgen::PartClass::resistor;
    Part& cap = scene.add("C1", "pwr", cap_fp, fixture::cap_far_site);
    cap.part_class = schgen::PartClass::capacitor;
    scene.add("WN", "wall", wall_h, fixture::evict_wall_n).fixed = true;
    scene.add("WS", "wall", wall_h, fixture::evict_wall_s).fixed = true;
    scene.add("WW", "wall", wall_v, fixture::evict_wall_w).fixed = true;
    const auto vdd = scene.net("VDD", Category::power);
    const auto gnd = scene.net("GND", Category::plane);
    const auto wire = [&](std::size_t part, std::size_t pad, std::size_t net) {
        scene.problem.parts[part].pad_nets[pad] = static_cast<int>(net);
        scene.problem.nets[net].pins.push_back({part, pad});
    };
    wire(0, 0, vdd);
    wire(0, 1, gnd);
    wire(2, 0, vdd);
    wire(2, 1, gnd);
    PadGap rule{0, 2, {0}, fixture::tap_limit, Sense::at_most, "bypass C1", true, false, fixture::tap_limit, true};
    rule.member_names = {0};
    scene.problem.constraints.soft_gaps.push_back(rule);
    {
        Kernel kernel(scene.problem, scene.placement);
        require(kernel.violations().empty(), "evict_tries fixture starts legal");
        const AttractReport report = attract(kernel, fixture::construct_pitch, fixture::tap_limit);
        require(report.met_after == 1 && report.moved_aside > 0 && kernel.violations().empty(),
                "attract skips unevictable IC overlap seats without starving evict_tries and evicts R1");
        require(pad_gap_length(scene.problem, rule, kernel.placement()) <= fixture::tap_limit,
                "C1 seats within tap_limit after evicting R1");
    }
    {
        Kernel kernel(scene.problem, scene.placement);
        std::size_t moved_aside = 0;
        const bool seated = seat_faced(kernel, rule, fixture::construct_pitch, fixture::tap_limit, true, moved_aside);
        require(seated && moved_aside > 0 && kernel.violations().empty(),
                "seat_faced skips unevictable IC overlap seats without starving evict_tries and evicts R1");
    }
}

void hot_loop_input_cap_beats_bias_resistor() {
    Scene scene;
    scene.problem.rules.compare_guard = 1;
    Variant ic_var;
    ic_var.gate_box = {-fixture::chip_half, -fixture::chip_half, fixture::chip_half, fixture::chip_half};
    ic_var.body_box = ic_var.gate_box;
    ic_var.court_boxes.push_back(ic_var.gate_box);
    const auto add_pin = [&](const char* name, Point at) {
        const Box box{at.x - fixture::strip_pad, at.y - fixture::strip_pad, at.x + fixture::strip_pad,
                      at.y + fixture::strip_pad};
        ic_var.pads.push_back({name, at, box, false, 0});
        ic_var.pad_hull = ic_var.pad_hull ? united(*ic_var.pad_hull, box) : box;
    };
    add_pin("1", {fixture::chip_half, 0});
    add_pin("2", {fixture::chip_half, 0});
    add_pin("3", {-fixture::chip_half, -fixture::unit});
    add_pin("4", {-fixture::chip_half, fixture::unit});
    index_names(ic_var);
    const auto ic_fp = scene.footprint("reg", ic_var, false);
    const auto pass_fp = scene.footprint("pass", box_cap_variant(fixture::unit, fixture::pad_half), false);
    const auto wall_h = scene.footprint("wall_h", box_cap_variant(fixture::chip_half, fixture::body_half), false);
    const auto wall_v = scene.footprint("wall_v", box_cap_variant(fixture::body_half, fixture::wall_long), false);
    Part& ic = scene.add("U1", "buck", ic_fp, fixture::subject_site);
    ic.part_class = schgen::PartClass::integrated_circuit;
    ic.fixed = true;
    Part& r_bias = scene.add("R1", "buck", pass_fp, fixture::hot_bias_site);
    r_bias.part_class = schgen::PartClass::resistor;
    Part& c_in = scene.add("C1", "buck", pass_fp, fixture::hot_cin_far);
    c_in.part_class = schgen::PartClass::capacitor;
    scene.add("WN", "wall", wall_h, fixture::hot_wall_n).fixed = true;
    scene.add("WS", "wall", wall_h, fixture::hot_wall_s).fixed = true;
    scene.add("WW", "wall", wall_v, fixture::evict_wall_w).fixed = true;
    const auto vin = scene.net("VIN", Category::power);
    const auto bias = scene.net("BIAS", Category::signal);
    const auto gnd = scene.net("GND", Category::plane);
    const auto wire = [&](std::size_t part, std::size_t pad, std::size_t net) {
        scene.problem.parts[part].pad_nets[pad] = static_cast<int>(net);
        scene.problem.nets[net].pins.push_back({part, pad});
    };
    wire(0, 0, vin);
    wire(0, 1, bias);
    wire(0, 2, gnd);
    wire(1, 0, bias);
    wire(1, 1, gnd);
    wire(2, 0, vin);
    wire(2, 1, gnd);
    scene.problem.ownership.assign(scene.problem.parts.size(), {Tie::none, std::nullopt});
    scene.problem.ownership[1] = {Tie::authored, 0};
    scene.problem.ownership[2] = {Tie::authored, 0};
    PadGap bias_rule{0, 1, {1}, fixture::construct_reach, Sense::at_most, "bias R1", true, false,
                     fixture::construct_reach, true, false, false};
    bias_rule.member_names = {0};
    bias_rule.hot_tier = LoopTier::standard;
    PadGap cin_rule{0, 2, {0}, fixture::tap_limit, Sense::at_most, "input cap C1", true, false,
                    fixture::tap_limit, true, false, false};
    cin_rule.member_names = {0};
    cin_rule.hot_tier = LoopTier::input_cap;
    scene.problem.constraints.soft_gaps.push_back(bias_rule);
    scene.problem.constraints.soft_gaps.push_back(cin_rule);
    {
        Kernel kernel(scene.problem, scene.placement);
        require(kernel.violations().empty(), "hot-loop fixture starts legal");
        const AttractReport report = attract(kernel, fixture::construct_pitch, fixture::tap_limit);
        require(report.met_after == 2 && kernel.violations().empty(),
                "attract seats hot-loop input cap and bias resistor cleanly");
        require(pad_gap_length(scene.problem, cin_rule, kernel.placement()) <
                    pad_gap_length(scene.problem, bias_rule, kernel.placement()),
                "hot-loop input cap takes priority over standard bias resistor even when bias starts in the prime slot");
    }
    {
        Kernel kernel(scene.problem, scene.placement);
        const ConstructReport built = construct_owned(kernel, fixture::construct_pitch, fixture::construct_reach, false);
        require(built.unseated.empty() && kernel.violations().empty(),
                "construct_owned seats hot-loop input cap and bias resistor legally");
        require(pad_gap_length(scene.problem, cin_rule, kernel.placement()) <=
                    pad_gap_length(scene.problem, bias_rule, kernel.placement()),
                "construct_owned orders hot-loop input cap ahead of standard bias resistor");
    }
}

void divider_and_gate_drive_sibling_park_reseat() {
    const HoldPolicy policy{fixture::tap_limit, fixture::land_spill, fixture::tie_reach, fixture::local_loop_limit};
    {
        Scene scene;
        scene.problem.rules.compare_guard = 1;
        Variant ic_var;
        ic_var.gate_box = {-fixture::chip_half, -fixture::chip_half, fixture::chip_half, fixture::chip_half};
        ic_var.body_box = ic_var.gate_box;
        ic_var.court_boxes.push_back(ic_var.gate_box);
        const auto add_pin = [&](const char* name, Point at) {
            const Box box{at.x - fixture::strip_pad, at.y - fixture::strip_pad, at.x + fixture::strip_pad,
                          at.y + fixture::strip_pad};
            ic_var.pads.push_back({name, at, box, false, 0});
            ic_var.pad_hull = ic_var.pad_hull ? united(*ic_var.pad_hull, box) : box;
        };
        add_pin("1", {fixture::chip_half, 0});
        add_pin("2", {-fixture::chip_half, -fixture::unit});
        add_pin("3", {-fixture::chip_half, fixture::unit});
        add_pin("4", {0, fixture::chip_half});
        index_names(ic_var);
        const auto ic_fp = scene.footprint("reg5", ic_var, false);
        const auto pass_fp = scene.footprint("p5", box_cap_variant(fixture::unit, fixture::pad_half));
        Part& ic = scene.add("U1", "buck", ic_fp, fixture::subject_site);
        ic.part_class = schgen::PartClass::integrated_circuit;
        ic.fixed = true;
        Part& r1 = scene.add("R1", "buck", pass_fp, fixture::div_p1);
        r1.part_class = schgen::PartClass::resistor;
        Part& r2 = scene.add("R2", "buck", pass_fp, fixture::div_p2);
        r2.part_class = schgen::PartClass::resistor;
        Part& c1 = scene.add("C1", "buck", pass_fp, fixture::div_p3);
        c1.part_class = schgen::PartClass::capacitor;
        Part& r3 = scene.add("R3", "buck", pass_fp, fixture::div_p4);
        r3.part_class = schgen::PartClass::resistor;
        Part& l1 = scene.add("L1", "buck", pass_fp, fixture::div_ind_west);
        l1.part_class = schgen::PartClass::inductor;
        l1.field_source = true;
        l1.fixed = true;
        const auto fb = scene.net("FB", Category::signal);
        const auto sw = scene.net("SW", Category::signal);
        const auto vout = scene.net("VOUT", Category::power);
        const auto gnd = scene.net("GND", Category::plane);
        const auto wire = [&](std::size_t part, std::size_t pad, std::size_t net) {
            scene.problem.parts[part].pad_nets[pad] = static_cast<int>(net);
            scene.problem.nets[net].pins.push_back({part, pad});
        };
        const std::size_t id_c1 = 2 + 1, id_r3 = id_c1 + 1, id_l1 = id_r3 + 1;
        wire(0, 0, fb);
        wire(0, 1, sw);
        wire(0, 2, vout);
        wire(0, id_c1, gnd);
        wire(1, 0, fb);
        wire(1, 1, vout);
        wire(2, 0, fb);
        wire(2, 1, gnd);
        wire(id_c1, 0, fb);
        wire(id_c1, 1, vout);
        wire(id_r3, 0, fb);
        wire(id_r3, 1, gnd);
        wire(id_l1, 0, sw);
        wire(id_l1, 1, vout);
        derive_ownership(scene.problem, scene.placement, policy, Intent{});
        for (const std::size_t m : {std::size_t{1}, std::size_t{2}, id_c1, id_r3}) {
            require(scene.problem.ownership[m].owner == 0,
                    "5-part divider node owns all four passives under regulator IC");
            require(scene.problem.parts[m].field_sensitive,
                    "regulator-owned divider passives are marked field_sensitive");
        }
        Kernel kernel(scene.problem, scene.placement);
        require(kernel.violations().empty(), "5-part divider fixture starts legal");
        const AttractReport attracted = attract(kernel, fixture::construct_pitch, fixture::tap_limit);
        require(attracted.met_after >= id_r3 && kernel.violations().empty(),
                "attract seats 4-passive divider node cleanly with zero violations");
    }
    {
        Scene scene;
        scene.problem.rules.compare_guard = 1;
        Variant ic_var;
        ic_var.gate_box = {-fixture::chip_half, -fixture::chip_half, fixture::chip_half, fixture::chip_half};
        ic_var.body_box = ic_var.gate_box;
        ic_var.court_boxes.push_back(ic_var.gate_box);
        const auto add_pin = [&](Variant& v, const char* name, Point at) {
            const Box box{at.x - fixture::strip_pad, at.y - fixture::strip_pad, at.x + fixture::strip_pad,
                          at.y + fixture::strip_pad};
            v.pads.push_back({name, at, box, false, 0});
            v.pad_hull = v.pad_hull ? united(*v.pad_hull, box) : box;
        };
        add_pin(ic_var, "1", {fixture::chip_half, 0});
        add_pin(ic_var, "2", {-fixture::chip_half, -fixture::unit});
        add_pin(ic_var, "3", {-fixture::chip_half, fixture::unit});
        add_pin(ic_var, "4", {0, fixture::chip_half});
        index_names(ic_var);
        Variant fet_var;
        fet_var.gate_box = {-fixture::body_half, -fixture::body_half, fixture::body_half, fixture::body_half};
        fet_var.body_box = fet_var.gate_box;
        fet_var.court_boxes.push_back(fet_var.gate_box);
        add_pin(fet_var, "1", {-fixture::body_half, 0});
        add_pin(fet_var, "2", {fixture::body_half, -fixture::pad_half});
        add_pin(fet_var, "3", {fixture::body_half, fixture::pad_half});
        index_names(fet_var);
        const auto ic_fp = scene.footprint("drv", ic_var, false);
        const auto fet_fp = scene.footprint("fet", fet_var, false);
        const auto pass_fp = scene.footprint("gd_pass", box_cap_variant(fixture::unit, fixture::pad_half));
        Part& drv = scene.add("U2", "stage", ic_fp, fixture::subject_site);
        drv.part_class = schgen::PartClass::integrated_circuit;
        drv.fixed = true;
        Part& fet = scene.add("Q1", "stage", fet_fp, fixture::gate_fet_site);
        fet.part_class = schgen::PartClass::transistor;
        fet.fixed = true;
        Part& rg = scene.add("R10", "stage", pass_fp, fixture::gate_r_far);
        rg.part_class = schgen::PartClass::resistor;
        Part& dg = scene.add("D10", "stage", pass_fp, fixture::gate_d_far);
        dg.part_class = schgen::PartClass::diode;
        const auto gate_net = scene.net("GATE_NET", Category::signal);
        const auto drv_net = scene.net("DRV_OUT", Category::signal);
        const auto gnd = scene.net("GND", Category::plane);
        const auto wire = [&](std::size_t part, std::size_t pad, std::size_t net) {
            scene.problem.parts[part].pad_nets[pad] = static_cast<int>(net);
            scene.problem.nets[net].pins.push_back({part, pad});
        };
        const std::size_t id_dg = 2 + 1;
        wire(0, 0, drv_net);
        wire(0, 1, gnd);
        wire(1, 0, gate_net);
        wire(1, 1, gnd);
        wire(2, 0, drv_net);
        wire(2, 1, gate_net);
        wire(id_dg, 0, drv_net);
        wire(id_dg, 1, gate_net);
        derive_ownership(scene.problem, scene.placement, policy, Intent{});
        const auto has_same_face_tie = [&](std::size_t member, std::size_t anchor) {
            return std::any_of(scene.problem.constraints.soft_gaps.begin(), scene.problem.constraints.soft_gaps.end(),
                               [&](const PadGap& r) { return r.member == member && r.anchor == anchor && r.same_face; });
        };
        require(has_same_face_tie(2, 0) && has_same_face_tie(2, 1),
                "gate-drive resistor gets same-face soft ties to both driver IC and transistor gate");
        require(has_same_face_tie(id_dg, 0) && has_same_face_tie(id_dg, 1),
                "gate-drive diode gets same-face soft ties to both driver IC and transistor gate");
        Kernel kernel(scene.problem, scene.placement);
        attract(kernel, fixture::construct_pitch, fixture::tap_limit);
        require(kernel.violations().empty(), "attract seats gate-drive resistor and diode legally");
        require(kernel.placement()[2].face == Face::top && kernel.placement()[id_dg].face == Face::top,
                "gate-drive resistor and diode remain on the driver/transistor face");
        require(kernel.placement()[2].at.x > fixture::subject_site.x && kernel.placement()[2].at.x < fixture::gate_fet_site.x,
                "gate-drive resistor seats between driver IC pin and transistor gate pin");
    }
    {
        Scene scene;
        scene.problem.rules.compare_guard = 1;
        const auto ic_fp = scene.footprint("ic3", square_variant(fixture::chip_half, fixture::row_pins, false), false);
        const auto pass_fp = scene.footprint("p3", box_cap_variant(fixture::unit, fixture::pad_half), false);
        Part& ic = scene.add("U3", "sib", ic_fp, fixture::subject_site);
        ic.fixed = true;
        scene.add("R20", "sib", pass_fp, fixture::sib_a_site);
        scene.add("R21", "sib", pass_fp, fixture::sib_b_site);
        PadGap rule_a{0, 1, {0}, fixture::local_loop_limit, Sense::at_most, "R20", true, false,
                      fixture::local_loop_limit, true};
        PadGap rule_b{0, 2, {0}, fixture::local_loop_limit, Sense::at_most, "R21", true, false,
                      fixture::local_loop_limit, true};
        scene.problem.constraints.soft_gaps.push_back(rule_a);
        scene.problem.constraints.soft_gaps.push_back(rule_b);
        Kernel kernel(scene.problem, scene.placement);
        attract(kernel, fixture::construct_pitch, fixture::tap_limit);
        require(kernel.violations().empty() && kernel.parked_count() == 0,
                "sibling park-and-reseat leaves zero parked parts and zero breaches");
    }
}

void emi_crystal_resistor_and_sense_tap_sensitive() {
    schgen::Stackup stackup;
    const double cu_mm = to_mm(fixture::outer_copper);
    stackup.copper = {
        {0, "F.Cu", schgen::CopperRole::signal, cu_mm, "L1"},
        {1, "In1.Cu", schgen::CopperRole::ground, cu_mm, "L2"},
        {2, "In2.Cu", schgen::CopperRole::ground, cu_mm, "L3"},
        {2 + 1, "B.Cu", schgen::CopperRole::signal, cu_mm, "L4"},
    };
    schgen::select_stackup(std::move(stackup));
    const std::string two_pad_fp =
        "(footprint \"R_0603\" (layer \"F.Cu\") "
        "(fp_rect (start -1.0 -0.5) (end 1.0 0.5) (layer \"F.CrtYd\") (width 0.05)) "
        "(pad \"1\" smd rect (at -0.75 0) (size 0.5 0.5) (layers \"F.Cu\" \"F.Mask\")) "
        "(pad \"2\" smd rect (at 0.75 0) (size 0.5 0.5) (layers \"F.Cu\" \"F.Mask\")))";
    const auto fp_ptr = schgen::pcb_check_footprint("lib.pretty/R_0603.kicad_mod", two_pad_fp);
    schgen::PcbModel model;
    model.board_w = to_mm(fixture::board_width);
    model.board_h = to_mm(fixture::board_height);
    const auto add_inst = [&](const std::string& ref, const std::string& sheet, schgen::PartClass cls,
                              double x, double y, const std::string& n1, const std::string& n2) {
        schgen::PcbCheckInstance inst;
        inst.ref = ref;
        inst.value = ref;
        inst.footprint = "R_0603";
        inst.sheet = sheet;
        inst.side = "top";
        inst.x = x;
        inst.y = y;
        inst.mod = fp_ptr;
        inst.part_class = cls;
        inst.height = schgen::PartHeight{1.0, "test"};
        if (!n1.empty()) inst.pad_nets["1"] = {1, n1};
        if (!n2.empty()) inst.pad_nets["2"] = {2, n2};
        model.insts.push_back(std::move(inst));
    };
    const double step_mm = to_mm(fixture::construct_reach);
    add_inst("Y1", "clk", schgen::PartClass::crystal, step_mm * 2, step_mm * 2, "XTAL_P", "XTAL_N");
    add_inst("R1", "clk", schgen::PartClass::resistor, step_mm * 2 + step_mm, step_mm * 2, "XTAL_P", "MCU_XTAL");
    add_inst("R2", "sense", schgen::PartClass::resistor, step_mm * 2, step_mm * 2 + step_mm, "ISNS_P", "SHUNT_P");
    add_inst("C2", "sense", schgen::PartClass::capacitor, step_mm * 2 + step_mm, step_mm * 2 + step_mm, "ISNS_P", "GND");
    add_inst("U5", "sense", schgen::PartClass::integrated_circuit, step_mm * 2 + step_mm * 2, step_mm * 2 + step_mm, "ISNS_P", "GND");
    add_inst("R_SHUNT", "sense", schgen::PartClass::resistor, step_mm * 2, step_mm * 2 + step_mm * 2, "SHUNT_P", "VBAT");
    add_inst("C_PLAIN", "pwr", schgen::PartClass::capacitor, step_mm * 2 + step_mm * 2, step_mm * 2, "VBAT", "GND");
    schgen::PcbEmitPolicy policy = schgen::default_pcb_emit_policy();
    policy.board_stem = "emi_test";
    AdapterOptions opts;
    opts.density.board = 2;
    opts.plane_net = "GND";
    opts.edge_clearance = to_mm(fixture::copper_clearance);
    opts.sense_taps["U5.1"] = "R_SHUNT.1";
    const ModelBinding bound = bind_model(model, policy, nullptr, opts);
    const auto sensitive_of = [&](const std::string& ref) {
        for (const Part& p : bound.problem.parts)
            if (p.reference == ref) return p.field_sensitive;
        throw std::runtime_error("missing ref " + ref);
    };
    require(sensitive_of("R1"), "crystal-net 2-pin resistor is marked field_sensitive");
    require(sensitive_of("U5") && sensitive_of("R_SHUNT"), "parts participating in sense_taps are marked field_sensitive");
    require(sensitive_of("R2") && sensitive_of("C2"), "2-pin RC filter parts on sense_taps net are marked field_sensitive");
    require(!sensitive_of("C_PLAIN"), "unrelated bypass capacitor remains non-sensitive");

    Scene scene;
    scene.problem.rules.compare_guard = 1;
    const auto ic_fp = scene.footprint("ic", square_variant(fixture::chip_half, fixture::row_pins, false), false);
    const auto ind_fp = scene.footprint("ind", box_cap_variant(fixture::ind_half_x, fixture::ind_half_y), false);
    const auto res_fp = scene.footprint("res", box_cap_variant(fixture::unit, fixture::pad_half));
    Part& ic = scene.add("U1", "buck", ic_fp, fixture::subject_site);
    ic.fixed = true;
    Part& ind = scene.add("L1", "buck", ind_fp, fixture::emi_ind_site);
    ind.part_class = schgen::PartClass::inductor;
    ind.field_source = true;
    ind.fixed = true;
    Part& r_sens = scene.add("R1", "buck", res_fp, fixture::emi_res_start);
    r_sens.part_class = schgen::PartClass::resistor;
    r_sens.field_sensitive = true;
    Part& c_under = scene.add("C9", "buck", res_fp, fixture::emi_ind_site, Face::bottom);
    c_under.part_class = schgen::PartClass::capacitor;
    c_under.field_sensitive = false;
    c_under.fixed = true;
    PadGap rule{0, 2, {0}, fixture::construct_reach, Sense::at_most, "R1", true, false,
                fixture::construct_reach, true, false, false};
    scene.problem.constraints.soft_gaps.push_back(rule);
    Kernel kernel(scene.problem, scene.placement);
    require(kernel.violations().empty(),
            "Kernel still permits non-sensitive cap under inductor and same-sheet sensitive part near inductor");
    require(same_face_emi_hits(kernel, 2, kernel.placement()[2]) == 1,
            "same_face_emi_hits detects same-sheet field_sensitive part within inductor_same_face_emi_reach");
    attract(kernel, fixture::construct_pitch, fixture::construct_reach);
    require(same_face_emi_hits(kernel, 2, kernel.placement()[2]) == 0 && kernel.violations().empty(),
            "attract softly moves same-sheet field_sensitive resistor clear of inductor_same_face_emi_reach");
}

void kernel_speedup_bit_exact_equivalence() {
    Scene scene;
    scene.problem.rules.compare_guard = 1;
    scene.problem.rules.copper_clearance = fixture::copper_clearance;
    const auto smd = scene.footprint("smd", square_variant(fixture::body_half, fixture::passive_pins, false));
    const auto chip = scene.footprint("chip", square_variant(fixture::chip_half, fixture::row_pins, false));
    const auto tp_fp = scene.footprint("tp", square_variant(fixture::pad_half, 1, false));
    Part& u1 = scene.add("U1", "pwr", chip, fixture::subject_site);
    u1.fixed = true;
    u1.fanout_subject = true;
    u1.fanout_need = fixture::subject_need;
    scene.add("C1", "pwr", smd, fixture::cluster_first);
    scene.add("C2", "pwr", smd, fixture::cluster_second);
    scene.add("R1", "pwr", smd, fixture::cluster_third);
    scene.add("R2", "sig", smd, fixture::cluster_fourth);
    Part& l1 = scene.add("L1", "pwr", smd, fixture::first_site);
    l1.field_source = true;
    Part& r3 = scene.add("R3", "sig", smd, fixture::remote_site);
    r3.field_sensitive = true;
    Part& tp = scene.add("TP1", "pwr", tp_fp, fixture::fuzz_tp_site);
    tp.part_class = schgen::PartClass::test_point;
    const std::size_t n_parts = scene.problem.parts.size();
    const std::size_t tp_id = n_parts - 1;
    const auto net_a = scene.net("NET_A", Category::signal);
    const auto net_b = scene.net("NET_B", Category::power);
    const auto net_tp = scene.net("NET_TP", Category::signal);
    scene.problem.nets[net_b].pull = 2;
    scene.connect(net_a, 0);
    scene.connect(net_a, 1);
    scene.connect(net_a, 2);
    scene.problem.parts[0].pad_nets[1] = static_cast<int>(net_tp);
    scene.problem.nets[net_tp].pins.push_back({0, 1});
    scene.connect(net_tp, tp_id);
    scene.problem.parts[1].pad_nets[1] = static_cast<int>(net_b);
    scene.problem.nets[net_b].pins.push_back({1, 1});
    scene.connect(net_b, 2 + 1);
    scene.connect(net_b, 2 + 2);
    scene.problem.constraints.face_pairs.push_back({0, 1, "or_under_test", true});
    scene.problem.constraints.pad_gaps.push_back({1, 2, {}, fixture::construct_reach, Sense::at_most, "pair_gap"});
    scene.problem.constraints.taps.push_back({tp_id, 0, static_cast<int>(net_tp), fixture::construct_reach, "tp"});
    scene.problem.obstacles.push_back({Box{fixture::unit, fixture::unit, fixture::unit * 2, fixture::unit * 2},
                                       std::nullopt, true, false, no_net});
    Kernel kernel(scene.problem, scene.placement);
    kernel.set_checking(true);
    std::mt19937_64 rng(fixture::fuzz_seed);
    std::vector<Snapshot> history{kernel.snapshot()};
    for (int step = 0; step < fixture::fuzz_steps; ++step) {
        const std::size_t part = 1 + static_cast<std::size_t>(rng() % (n_parts - 1));
        const std::uint64_t op = rng() % fixture::fuzz_ops;
        const Nm dx = (static_cast<Nm>(rng() % (2 + 2 + 1)) - 2) * fixture::fuzz_step;
        const Nm dy = (static_cast<Nm>(rng() % (2 + 2 + 1)) - 2) * fixture::fuzz_step;
        const Pose cur = kernel.placement()[part];
        const Pose cand{shifted(cur.at, {dx, dy}), static_cast<Turn>(rng() % static_cast<std::uint64_t>(turn_count)),
                        (rng() % 2 == 0) ? Face::top : Face::bottom};
        if (op == 0) {
            if (!kernel.parked(part)) {
                const bool rejected = kernel.rejection(part, cand).has_value();
                const bool moved = kernel.move(part, cand);
                require(moved == !rejected, "fast move agrees bit-exactly with rejection");
            }
        } else if (op == 1) {
            if (kernel.parked(part)) {
                const bool rejected = kernel.seat_rejection(part, cand).has_value();
                const bool seated = kernel.seat(part, cand);
                require(seated == !rejected, "fast seat agrees bit-exactly with seat_rejection");
            } else if (kernel.movable_alone(part)) {
                kernel.park(part);
            }
        } else if (op == 2) {
            if (!kernel.parked(part)) {
                std::vector<Move> batch{{part, cand}};
                const std::size_t peer = 1 + static_cast<std::size_t>(rng() % (n_parts - 1));
                if (peer != part && !kernel.parked(peer)) {
                    Pose pc = kernel.placement()[peer];
                    pc.at = shifted(pc.at, {dx, dy});
                    batch.push_back({peer, pc});
                }
                const Snapshot before = kernel.snapshot();
                const Probe p = kernel.probe(batch);
                std::vector<std::size_t> blockers;
                const bool ok = kernel.move_or_probe(batch, blockers);
                require(ok == p.placeable && blockers == p.blockers,
                        "move_or_probe matches probe placeability and blockers bit-exactly");
                if (!ok || !blockers.empty()) {
                    require(kernel.placement() == before.placement,
                            "move_or_probe leaves board unchanged when blocked or unplaceable");
                } else {
                    const Nm r_after = kernel.routed_length();
                    const Nm p_after = kernel.pulled_length();
                    kernel.restore(before);
                    require(kernel.placement() == before.placement,
                            "restore after move_or_probe reverts placement");
                    if (kernel.move_many(batch)) {
                        require(kernel.routed_length() == r_after && kernel.pulled_length() == p_after,
                                "move_or_probe commit matches move_many wirelength bit-exactly");
                    }
                }
            }
        } else if (op == 2 + 1) {
            if (history.size() < 2 + 2 + 2) history.push_back(kernel.snapshot());
            else history[static_cast<std::size_t>(rng() % history.size())] = kernel.snapshot();
        } else {
            const Snapshot& target = history[static_cast<std::size_t>(rng() % history.size())];
            kernel.restore(target);
            require(kernel.placement() == target.placement, "incremental restore matches snapshot placement");
            if (!target.absent.empty()) {
                for (std::size_t i = 0; i < n_parts; ++i)
                    require(kernel.parked(i) == (target.absent[i] != 0),
                            "incremental restore matches snapshot absent delta");
            }
        }
        (void)kernel.routed_length();
        (void)kernel.pulled_length();
    }
    const Snapshot saved = kernel.snapshot();
    Board wider = kernel.board();
    wider.width += fixture::unit * 2;
    kernel.set_board(wider);
    kernel.restore(saved);
    kernel.verify();
    Kernel copy(kernel);
    copy.set_checking(true);
    copy.verify();
    require(copy.routed_length() == kernel.routed_length() && copy.pulled_length() == kernel.pulled_length(),
            "copied Kernel preserves lazy wirelength and spatial hash independently");
}

void parallel_squeeze_determinism() {
    Scene scene;
    scene.problem.board.width = fixture::par_board_w;
    scene.problem.board.height = fixture::par_board_h;
    scene.problem.rules.compare_guard = 1;
    const auto smd = scene.footprint("smd", square_variant(fixture::body_half, fixture::passive_pins, false));
    scene.add("U1", "core", smd, fixture::par_fixed).fixed = true;
    scene.add("C1", "a", smd, fixture::par_p1);
    scene.add("C2", "a", smd, fixture::par_p2);
    scene.add("C3", "b", smd, fixture::par_p3);
    scene.add("C4", "b", smd, fixture::par_p4);
    scene.add("R1", "c", smd, fixture::par_p5);
    scene.add("R2", "c", smd, fixture::par_p6);
    const auto n1 = scene.net("N1", Category::signal);
    const auto n2 = scene.net("N2", Category::power);
    scene.problem.nets[n2].pull = 2;
    for (std::size_t i = 0; i < scene.problem.parts.size(); ++i)
        scene.connect(i % 2 == 0 ? n1 : n2, i);
    SqueezeOptions opts1 = default_squeeze();
    opts1.first_step = fixture::unit;
    opts1.last_step = fixture::unit / 2;
    opts1.workers = 1;
    SqueezeOptions opts4 = opts1;
    opts4.workers = static_cast<std::size_t>(constants::squeeze_workers.value);
    Kernel k1(scene.problem, scene.placement);
    Kernel k4(scene.problem, scene.placement);
    const SqueezeReport r1 = squeeze_best(k1, opts1);
    const SqueezeReport r4 = squeeze_best(k4, opts4);
    require(r1.after.outline() == r4.after.outline(),
            "parallel squeeze_best matches serial board outline bit-exactly");
    require(k1.placement() == k4.placement(),
            "parallel squeeze_best matches serial placement bit-exactly");
    require(r1.routed_after == r4.routed_after && r1.pulled_after == r4.pulled_after && r1.tried == r4.tried,
            "parallel squeeze_best matches serial wirelength and tried areas bit-exactly");
    require(k1.violations().empty() && k4.violations().empty(),
            "parallel squeeze_best leaves zero violations");
}

void local_switched_rail_pulls_switch_to_connector() {
    {
        schgen::Stackup stackup;
        const double cu_mm = to_mm(fixture::outer_copper);
        stackup.copper = {
            {0, "F.Cu", schgen::CopperRole::signal, cu_mm, "L1"},
            {1, "In1.Cu", schgen::CopperRole::ground, cu_mm, "L2"},
            {2, "In2.Cu", schgen::CopperRole::power, cu_mm, "L3"},
            {2 + 1, "B.Cu", schgen::CopperRole::signal, cu_mm, "L4"},
        };
        schgen::select_stackup(std::move(stackup));
        const std::string two_pad_fp =
            "(footprint \"R_0603\" (layer \"F.Cu\") "
            "(fp_rect (start -1.0 -0.5) (end 1.0 0.5) (layer \"F.CrtYd\") (width 0.05)) "
            "(pad \"1\" smd rect (at -0.75 0) (size 0.5 0.5) (layers \"F.Cu\" \"F.Mask\")) "
            "(pad \"2\" smd rect (at 0.75 0) (size 0.5 0.5) (layers \"F.Cu\" \"F.Mask\")))";
        const auto fp_ptr = schgen::pcb_check_footprint("lib.pretty/R_0603.kicad_mod", two_pad_fp);
        schgen::PcbModel model;
        model.board_w = to_mm(fixture::board_width);
        model.board_h = to_mm(fixture::board_height);
        schgen::PcbEmitPolicy policy = schgen::default_pcb_emit_policy();
        policy.board_stem = "local_rail_test";
        model.netclass_of["+5V_FAN"] = policy.power_class;
        model.netclass_of["+5V"] = policy.power_class;
        const auto add_inst = [&](const std::string& ref, const std::string& sheet, schgen::PartClass cls,
                                  double x, double y, const std::string& n1, const std::string& n2) {
            schgen::PcbCheckInstance inst;
            inst.ref = ref;
            inst.value = ref;
            inst.footprint = "R_0603";
            inst.sheet = sheet;
            inst.side = "top";
            inst.x = x;
            inst.y = y;
            inst.mod = fp_ptr;
            inst.part_class = cls;
            inst.height = schgen::PartHeight{1.0, "test"};
            if (!n1.empty()) inst.pad_nets["1"] = {1, n1};
            if (!n2.empty()) inst.pad_nets["2"] = {2, n2};
            model.insts.push_back(std::move(inst));
        };
        const double step_mm = to_mm(fixture::construct_reach);
        add_inst("U1", "fan", schgen::PartClass::integrated_circuit, step_mm * 2, step_mm * 2, "+5V", "+5V_FAN");
        add_inst("J1", "fan", schgen::PartClass::connector, step_mm * 2 + step_mm, step_mm * 2, "+5V_FAN", "GND");
        add_inst("C1", "fan", schgen::PartClass::capacitor, step_mm * 2 + step_mm * 2, step_mm * 2, "+5V_FAN", "GND");
        add_inst("C2", "pwr", schgen::PartClass::capacitor, step_mm * 2, step_mm * 2 + step_mm, "+5V", "GND");
        add_inst("C3", "aux", schgen::PartClass::capacitor, step_mm * 2 + step_mm, step_mm * 2 + step_mm, "+5V", "GND");
        AdapterOptions opts;
        opts.density.board = 2;
        opts.plane_net = "GND";
        opts.edge_clearance = to_mm(fixture::copper_clearance);
        const ModelBinding bound = bind_model(model, policy, nullptr, opts);
        const auto pull_of = [&](const std::string& name) {
            for (const Net& net : bound.problem.nets)
                if (net.name == name) return net.pull;
            throw std::runtime_error("missing net " + name);
        };
        require(pull_of("+5V_FAN") > 0, "local switched power rail gets positive net.pull in bind_model");
        require(pull_of("GND") == 0, "ground plane net keeps zero pull in bind_model");
        require(pull_of("+5V") == 0, "wide multi-sheet distributed power rail keeps zero pull in bind_model");
    }
    {
        Scene scene;
        scene.problem.board.width = fixture::local_board_w;
        scene.problem.board.height = fixture::local_board_h;
        scene.problem.board.module_core = fixture::local_module;
        scene.problem.board.module_body = fixture::local_module;
        scene.problem.rules.compare_guard = 1;
        const auto smd = scene.footprint("smd", square_variant(fixture::body_half, fixture::passive_pins, false));
        Part& conn = scene.add("J1", "fan", smd, fixture::local_conn_site);
        conn.connector = true;
        conn.edge = EdgeRule{{1, 0}, {1, 0}, fixture::edge_reach, fixture::local_edge_seat};
        scene.add("U1", "fan", smd, fixture::local_switch_west);
        const auto local_rail = scene.net("+5V_FAN", Category::power);
        scene.problem.nets[local_rail].pull = static_cast<int>(constants::power_pull.value);
        scene.connect(local_rail, 0);
        scene.connect(local_rail, 1);
        Kernel kernel(scene.problem, scene.placement);
        require(kernel.violations().empty(), "arrange scene starts legal");
        const Nm before_gap = std::abs(kernel.placement()[1].at.x - kernel.placement()[0].at.x);
        SqueezeOptions opts = default_squeeze();
        opts.first_step = fixture::unit;
        opts.last_step = fixture::unit / 2;
        opts.workers = 1;
        (void)arrange(kernel, opts);
        const Nm after_gap = std::abs(kernel.placement()[1].at.x - kernel.placement()[0].at.x);
        require(kernel.violations().empty(), "arrange with local switched power rail leaves zero violations");
        require(kernel.placement()[1].at.x > fixture::local_module.x1 && after_gap < before_gap,
                "arrange pulls the load-switch cluster across to the east side beside its sheet connector");
    }
    {
        Scene scene;
        scene.problem.board.width = fixture::local_board_w;
        scene.problem.board.height = fixture::local_board_h;
        scene.problem.rules.compare_guard = 1;
        const auto smd = scene.footprint("smd", square_variant(fixture::body_half, fixture::passive_pins, false));
        Part& conn = scene.add("J1", "fan", smd, fixture::local_conn_site);
        conn.connector = true;
        conn.edge = EdgeRule{{1, 0}, {1, 0}, fixture::edge_reach, fixture::local_edge_seat};
        scene.add("U1", "fan", smd, fixture::local_switch_west);
        const auto local_rail = scene.net("+5V_FAN", Category::power);
        scene.problem.nets[local_rail].pull = 1;
        scene.connect(local_rail, 0);
        scene.connect(local_rail, 1);
        Kernel kernel(scene.problem, scene.placement);
        const Nm before_gap = std::abs(kernel.placement()[1].at.x - kernel.placement()[0].at.x);
        const DrawReport drawn = draw_in(kernel);
        const Nm after_gap = std::abs(kernel.placement()[1].at.x - kernel.placement()[0].at.x);
        require(drawn.moved > 0 && after_gap < before_gap && kernel.violations().empty(),
                "draw_in pulls load-switch cluster directly toward its sheet edge connector");
    }
}

void test_point_banned_opposite_hot_ic_and_inductor() {
    const auto smd_fp = [](Scene& scene) {
        return scene.footprint("smd", square_variant(fixture::body_half, fixture::passive_pins, false));
    };
    const auto tp_fp_of = [](Scene& scene) {
        return scene.footprint("tp", square_variant(fixture::pad_half, 1, false));
    };
    {
        Scene scene;
        const auto ic_fp = scene.footprint("ic", square_variant(fixture::chip_half, fixture::row_pins, false));
        const auto tp_fp = tp_fp_of(scene);
        Part& ic = scene.add("U1", "buck", ic_fp, fixture::subject_site);
        ic.part_class = schgen::PartClass::integrated_circuit;
        ic.thermal_hot = true;
        Part& tp = scene.add("TP1", "buck", tp_fp, fixture::subject_site, Face::bottom);
        tp.part_class = schgen::PartClass::test_point;
        tp.field_sensitive = false;
        require(has(Kernel(scene.problem, scene.placement).violations(), Breach::overlap),
                "same-sheet test point overlapping opposite-face thermal_hot IC triggers Breach::overlap");
        scene.placement.back().at = fixture::remote_site;
        const Kernel apart(scene.problem, scene.placement);
        require(apart.violations().empty(), "test point clear of opposite-face thermal_hot IC is legal");
        const auto refused = apart.rejection(1, {fixture::subject_site, Turn::none, Face::bottom});
        require(refused && refused->kind == Breach::overlap,
                "moving a test point under an opposite-face thermal_hot IC is rejected with Breach::overlap");
    }
    {
        Scene scene;
        const auto ind_fp = smd_fp(scene);
        const auto tp_fp = tp_fp_of(scene);
        Part& ind = scene.add("L1", "buck", ind_fp, fixture::subject_site);
        ind.part_class = schgen::PartClass::inductor;
        ind.field_source = true;
        Part& tp = scene.add("TP1", "buck", tp_fp, fixture::subject_site, Face::bottom);
        tp.part_class = schgen::PartClass::test_point;
        tp.field_sensitive = false;
        require(has(Kernel(scene.problem, scene.placement).violations(), Breach::overlap),
                "same-sheet test point overlapping opposite-face field_source inductor triggers Breach::overlap");
        scene.placement.back().at = fixture::remote_site;
        const Kernel apart(scene.problem, scene.placement);
        require(apart.violations().empty(), "test point clear of opposite-face field_source inductor is legal");
        const auto refused = apart.rejection(1, {fixture::subject_site, Turn::none, Face::bottom});
        require(refused && refused->kind == Breach::overlap,
                "moving a test point under an opposite-face field_source inductor is rejected with Breach::overlap");
    }
    {
        Scene scene;
        const auto ind_fp = smd_fp(scene);
        const auto cap_fp = smd_fp(scene);
        Part& ind = scene.add("L1", "buck", ind_fp, fixture::subject_site);
        ind.part_class = schgen::PartClass::inductor;
        ind.field_source = true;
        Part& cap = scene.add("C1", "buck", cap_fp, fixture::subject_site, Face::bottom);
        cap.part_class = schgen::PartClass::capacitor;
        cap.field_sensitive = false;
        require(Kernel(scene.problem, scene.placement).violations().empty(),
                "non-sensitive 2-pin capacitor under an opposite-face field_source inductor remains legal");
    }
}

void held_together_passive_cannot_block_foreign_pin_exit() {
    Variant tiny;
    tiny.gate_box = {-fixture::held_dot_gate, -fixture::held_dot_gate, fixture::held_dot_gate, fixture::held_dot_gate};
    tiny.body_box = tiny.gate_box;
    tiny.court_boxes.push_back(tiny.gate_box);
    tiny.pads.push_back({"1", {0, 0}, {-fixture::held_dot_pad, -fixture::held_dot_pad, fixture::held_dot_pad, fixture::held_dot_pad}, false, 0});
    tiny.pad_hull = tiny.pads.front().box;
    index_names(tiny);

    Scene scene;
    scene.problem.rules.copper_clearance = fixture::escape_clearance;
    scene.problem.rules.exit_width = fixture::escape_track;
    scene.problem.rules.exit_via = fixture::held_exit_via;
    scene.problem.rules.exit_reach = fixture::held_exit_reach;
    scene.problem.rules.exit_crowd = fixture::escape_track + 2 * fixture::escape_clearance;
    scene.problem.rules.exit_pins = static_cast<std::size_t>(2 * fixture::row_pins);
    const auto chip_fp = scene.footprint("qfn", row_chip());
    const auto dot_fp = scene.footprint("tiny", tiny);
    const auto net_a = scene.net("NET_A", Category::signal);
    const auto net_b = scene.net("NET_B", Category::signal);
    const auto net_c = scene.net("NET_C", Category::signal);
    const auto net_d = scene.net("NET_D", Category::signal);
    scene.add("U1", "reg", chip_fp, fixture::chip_site);
    const Point own_pin_site{fixture::held_passive_x, fixture::chip_site.y + fixture::row_start + fixture::row_pitch};
    const Point foreign_pin_site{fixture::held_passive_x, fixture::chip_site.y + fixture::row_start + 2 * fixture::row_pitch};
    scene.add("R1", "reg", dot_fp, own_pin_site);
    const auto wire = [&](std::size_t part, std::size_t pad, std::size_t net) {
        scene.problem.parts[part].pad_nets[pad] = static_cast<int>(net);
        scene.problem.nets[net].pins.push_back({part, pad});
    };
    wire(0, 0, net_c);
    wire(0, 1, net_a);
    wire(0, 2, net_b);
    wire(0, 2 + 1, net_d);
    wire(1, 0, net_a);
    scene.problem.reserves.push_back(
        {grown(Box{fixture::chip_site.x, fixture::chip_site.y, fixture::chip_site.x, fixture::chip_site.y},
               fixture::wall_long),
         {0, 1}, "shared field", true, true});
    Kernel legal_kernel(scene.problem, scene.placement);
    require(legal_kernel.violations().empty(),
            "held_together passive on same net is permitted directly ahead of its own IC pin");
    scene.placement[1].at = foreign_pin_site;
    const Kernel blocked_kernel(scene.problem, scene.placement);
    const auto found = blocked_kernel.breach(1);
    require(found && found->kind == Breach::exit && found->other == 0,
            "held_together passive blocking a foreign-net pin straight exit breaches Breach::exit");
    require(has(blocked_kernel.violations(), Breach::exit),
            "held_together passive blocking a foreign-net pin straight exit is reported in violations");
    require(legal_kernel.release(1), "releasing passive from shared field succeeds");
    const auto refused = legal_kernel.rejection(1, {foreign_pin_site, Turn::none, Face::top});
    require(refused && refused->kind == Breach::exit,
            "moving released passive into a foreign-net pin straight exit is rejected with Breach::exit");

    Scene dam_scene;
    dam_scene.problem.rules.copper_clearance = fixture::tight_copper_clear;
    dam_scene.problem.rules.exit_width = fixture::escape_track;
    dam_scene.problem.rules.exit_via = fixture::escape_via;
    dam_scene.problem.rules.exit_drill = fixture::escape_drill;
    dam_scene.problem.rules.exit_reach = fixture::escape_via + fixture::tight_copper_clear;
    dam_scene.problem.rules.exit_crowd = fixture::escape_track + 2 * fixture::tight_copper_clear;
    dam_scene.problem.rules.exit_pins = static_cast<std::size_t>(2 * fixture::row_pins);
    const auto dam_chip_fp = dam_scene.footprint("qfn", row_chip());
    const auto dam_dot_fp = dam_scene.footprint("tiny", tiny);
    const auto gnd = dam_scene.net("GND", Category::plane);
    const auto sa = dam_scene.net("SIG_A", Category::signal);
    const auto sb = dam_scene.net("SIG_B", Category::signal);
    const auto other = dam_scene.net("OTHER", Category::signal);
    dam_scene.problem.rules.via_net = static_cast<int>(gnd);
    dam_scene.add("U2", "reg", dam_chip_fp, fixture::chip_site);
    const auto wire_dam = [&](std::size_t part, std::size_t pad, std::size_t net) {
        dam_scene.problem.parts[part].pad_nets[pad] = static_cast<int>(net);
        dam_scene.problem.nets[net].pins.push_back({part, pad});
    };
    wire_dam(0, 0, sa);
    wire_dam(0, 1, gnd);
    wire_dam(0, 2, gnd);
    wire_dam(0, 2 + 1, sb);
    const Point pin_centre{fixture::chip_site.x - fixture::chip_half,
                           fixture::chip_site.y + fixture::row_start + fixture::row_pitch};
    const Nm dam_in_dist = fixture::row_reach + fixture::escape_via / 2 + fixture::mask_dam;
    dam_scene.add("R2", "reg", dam_dot_fp, {pin_centre.x + dam_in_dist, pin_centre.y}, Face::bottom);
    wire_dam(1, 0, other);
    require(has(Kernel(dam_scene.problem, dam_scene.placement).violations(), Breach::exit),
            "inward fanout via seat preserves at least 0.12 mm solder-mask dam standoff when copper clearance is tighter");
}

void inductor_connector_emi_fringe_holds_both_faces() {
    Scene scene;
    const auto smd = scene.footprint("smd", square_variant(fixture::body_half, fixture::passive_pins, false));
    Part& ind = scene.add("L1", "power", smd, fixture::subject_site);
    ind.field_source = true;
    Part& mod = scene.add("J1", "power", smd, {fixture::subject_site.x + fixture::emi_conn_near, fixture::subject_site.y}, Face::bottom);
    mod.module = true;
    require(has(Kernel(scene.problem, scene.placement).violations(), Breach::under_inductor),
            "module connector within opposite-face inductor_connector_emi_fringe breaches under_inductor");
    scene.placement[1].at.x = fixture::subject_site.x + fixture::emi_conn_clear;
    require(Kernel(scene.problem, scene.placement).violations().empty(),
            "module connector at inductor_connector_emi_fringe on opposite face is legal");
    scene.placement[1] = {{fixture::subject_site.x + fixture::emi_conn_near, fixture::subject_site.y}, Turn::none, Face::top};
    require(has(Kernel(scene.problem, scene.placement).violations(), Breach::under_inductor),
            "module connector within same-face inductor_connector_emi_fringe breaches under_inductor even in same group");
    scene.placement[1].at.x = fixture::subject_site.x + fixture::emi_conn_clear;
    require(Kernel(scene.problem, scene.placement).violations().empty(),
            "module connector at same-face inductor_connector_emi_fringe is legal");
    scene.problem.parts[1].module = false;
    scene.problem.parts[1].connector = true;
    scene.problem.parts[1].fanout_subject = true;
    scene.placement[1] = {{fixture::subject_site.x + fixture::emi_conn_near, fixture::subject_site.y}, Turn::none, Face::bottom};
    require(has(Kernel(scene.problem, scene.placement).violations(), Breach::under_inductor),
            "fanout_subject connector within inductor_connector_emi_fringe breaches under_inductor");
    scene.problem.parts[0].fixed = scene.problem.parts[1].fixed = true;
    require(Kernel(scene.problem, scene.placement).violations().empty(),
            "fixed-fixed inductor and connector pair is exempt from inductor_connector_emi_fringe");
    scene.problem.parts[0].fixed = scene.problem.parts[1].fixed = false;
    scene.problem.parts[1].fanout_subject = false;
    require(Kernel(scene.problem, scene.placement).violations().empty(),
            "non-fanout plain connector is not guarded by inductor_connector_emi_fringe");
    scene.problem.parts[1].connector = false;
    scene.problem.parts[1].part_class = schgen::PartClass::capacitor;
    scene.placement[1] = {fixture::subject_site, Turn::none, Face::bottom};
    require(Kernel(scene.problem, scene.placement).violations().empty(),
            "non-sensitive 2-pin passive directly under opposite-face field_source inductor stays legal");
}

void mounting_hole_standoff_holds_both_faces_and_exempts_fiducials() {
    Scene scene;
    const auto mh_fp = scene.footprint("mh", round_variant(fixture::round_radius), false);
    const auto smd_fp = scene.footprint("smd", square_variant(fixture::body_half, fixture::passive_pins, false));
    Part& mh = scene.add("H1", "mech", mh_fp, fixture::subject_site);
    mh.part_class = schgen::PartClass::mounting_hole;
    mh.fixed = true;
    Part& smd = scene.add("R1", "sig", smd_fp, {fixture::subject_site.x + fixture::mh_near_offset, fixture::subject_site.y}, Face::top);
    smd.part_class = schgen::PartClass::resistor;
    const Kernel same_near(scene.problem, scene.placement);
    require(has(same_near.violations(), Breach::overlap),
            "same-face part inside mounting_hole_standoff breaches overlap");
    const auto sym_breach = same_near.breach(1);
    require(sym_breach && sym_breach->kind == Breach::overlap && sym_breach->other == 0,
            "mounting_hole_standoff is detected symmetrically when querying the non-hole part");
    scene.placement[1].face = Face::bottom;
    require(has(Kernel(scene.problem, scene.placement).violations(), Breach::overlap),
            "opposite-face part inside mounting_hole_standoff breaches overlap");
    scene.placement[1].at.x = fixture::subject_site.x + fixture::mh_clear_offset;
    const Kernel clear_opp(scene.problem, scene.placement);
    require(clear_opp.violations().empty(), "opposite-face part at mounting_hole_standoff is legal");
    const auto refused = clear_opp.rejection(1, {{fixture::subject_site.x + fixture::mh_near_offset, fixture::subject_site.y}, Turn::none, Face::bottom});
    require(refused && refused->kind == Breach::overlap, "moving into mounting_hole_standoff is rejected");
    scene.placement[1] = {{fixture::subject_site.x + fixture::mh_clear_offset, fixture::subject_site.y}, Turn::none, Face::top};
    require(Kernel(scene.problem, scene.placement).violations().empty(), "same-face part at mounting_hole_standoff is legal");
    scene.placement[1] = {{fixture::subject_site.x + fixture::mh_near_offset, fixture::subject_site.y}, Turn::none, Face::top};
    scene.problem.parts[1].part_class = schgen::PartClass::fiducial;
    require(Kernel(scene.problem, scene.placement).violations().empty(),
            "fiducial is exempt from mounting_hole_standoff");
    scene.problem.parts[1].part_class = schgen::PartClass::resistor;
    scene.problem.parts[1].fixed = true;
    require(Kernel(scene.problem, scene.placement).violations().empty(),
            "fixed-fixed pair is exempt from mounting_hole_standoff");
}

void mlcc_edge_clearance_guards_smd_capacitor_pads_and_body() {
    Scene scene;
    scene.problem.rules.edge_clearance = fixture::copper_clearance;
    const auto body_wide_fp = scene.footprint("mlcc_body", square_variant(fixture::body_half, fixture::passive_pins, false));
    Variant pad_wide;
    pad_wide.gate_box = {-fixture::mlcc_pad_outer, -fixture::body_half, fixture::mlcc_pad_outer, fixture::body_half};
    pad_wide.body_box = {-fixture::mlcc_body_inner, -fixture::mlcc_body_inner, fixture::mlcc_body_inner, fixture::mlcc_body_inner};
    pad_wide.court_boxes.push_back(pad_wide.gate_box);
    const Box outer_pad{-fixture::mlcc_pad_outer, -fixture::pad_half, fixture::mlcc_pad_outer, fixture::pad_half};
    pad_wide.pads.push_back({"1", {0, 0}, outer_pad, false, 0});
    pad_wide.pad_hull = outer_pad;
    index_names(pad_wide);
    const auto tht_cap_fp = scene.footprint("tht_cap", square_variant(fixture::body_half, fixture::passive_pins, true));

    Part& cap = scene.add("C1", "pwr", body_wide_fp, {fixture::mlcc_body_near, fixture::subject_site.y});
    cap.part_class = schgen::PartClass::capacitor;
    require(has(Kernel(scene.problem, scene.placement).violations(), Breach::off_board),
            "SMD capacitor whose body is within mlcc_edge_clearance breaches off_board");
    scene.placement[0].at.x = fixture::mlcc_body_clear;
    Kernel ok(scene.problem, scene.placement);
    require(ok.violations().empty(), "SMD capacitor at mlcc_edge_clearance is legal");
    require(!ok.move(0, {{fixture::mlcc_body_near, fixture::subject_site.y}, Turn::none, Face::top}),
            "fast_self_reject refuses moving SMD capacitor body inside mlcc_edge_clearance");

    Scene pad_scene;
    pad_scene.problem.rules.edge_clearance = fixture::copper_clearance;
    const auto pw = pad_scene.footprint("mlcc_pad", pad_wide);
    pad_scene.add("C2", "pwr", pw, {fixture::mlcc_pad_near_x, fixture::subject_site.y}).part_class = schgen::PartClass::capacitor;
    require(has(Kernel(pad_scene.problem, pad_scene.placement).violations(), Breach::off_board),
            "SMD capacitor whose pads are within mlcc_edge_clearance breaches off_board");

    scene.placement[0].at.x = fixture::mlcc_exempt_x;
    scene.problem.parts[0].part_class = schgen::PartClass::resistor;
    require(Kernel(scene.problem, scene.placement).violations().empty(),
            "non-capacitor resistor is not constrained by mlcc_edge_clearance");
    scene.problem.parts[0].part_class = schgen::PartClass::capacitor;
    scene.problem.parts[0].fixed = true;
    require(Kernel(scene.problem, scene.placement).violations().empty(),
            "fixed SMD capacitor is exempt from mlcc_edge_clearance");
    scene.problem.parts[0].fixed = false;
    scene.problem.parts[0].footprint = tht_cap_fp;
    require(Kernel(scene.problem, scene.placement).violations().empty(),
            "THT capacitor with holes is exempt from mlcc_edge_clearance");
    scene.problem.parts[0].footprint = body_wide_fp;
    scene.problem.rules.edge_clearance = 0;
    require(Kernel(scene.problem, scene.placement).violations().empty(),
            "mlcc_edge_clearance is inactive when problem edge_clearance is zero");
}

void tht_solder_clearance_guards_opposite_face_smd_regardless_of_net() {
    Variant tht_var;
    tht_var.gate_box = {-fixture::tht_pad_half, -fixture::tht_pad_half, fixture::tht_pad_half, fixture::tht_pad_half};
    tht_var.body_box = tht_var.gate_box;
    tht_var.court_boxes.push_back(tht_var.gate_box);
    tht_var.pads.push_back({"1", {0, 0}, tht_var.gate_box, true, fixture::tht_pad_half, fixture::tht_drill});
    tht_var.pad_hull = tht_var.gate_box;
    index_names(tht_var);

    Variant smd_var;
    smd_var.gate_box = {-fixture::pad_half, -fixture::pad_half, fixture::pad_half, fixture::pad_half};
    smd_var.body_box = smd_var.gate_box;
    smd_var.court_boxes.push_back(smd_var.gate_box);
    smd_var.pads.push_back({"1", {0, 0}, smd_var.gate_box, false, 0, 0});
    smd_var.pad_hull = smd_var.gate_box;
    index_names(smd_var);

    Scene scene;
    const auto gnd = scene.net("GND", Category::plane);
    const auto tht_fp = scene.footprint("tht", tht_var, false);
    const auto smd_fp = scene.footprint("smd", smd_var);
    Part& hdr = scene.add("J1", "io", tht_fp, fixture::subject_site, Face::top);
    hdr.part_class = schgen::PartClass::header;
    Part& cap = scene.add("C1", "io", smd_fp, {fixture::subject_site.x + fixture::tht_near_x, fixture::subject_site.y}, Face::bottom);
    cap.part_class = schgen::PartClass::capacitor;
    scene.connect(gnd, 0);
    scene.connect(gnd, 1);
    require(has(Kernel(scene.problem, scene.placement).violations(), Breach::overlap),
            "opposite-face SMD pad within tht_solder_clearance of THT pad breaches overlap even on same net");
    scene.placement[1].at.x = fixture::subject_site.x + fixture::tht_clear_x;
    require(Kernel(scene.problem, scene.placement).violations().empty(),
            "opposite-face SMD pad at tht_solder_clearance from THT pad is legal");
    scene.placement[1].at.x = fixture::subject_site.x + fixture::tht_near_x;
    scene.problem.parts[0].module = true;
    require(Kernel(scene.problem, scene.placement).violations().empty(),
            "module part is exempt from tht_solder_clearance");
    scene.problem.parts[0].module = false;
    scene.problem.parts[0].fixed = scene.problem.parts[1].fixed = true;
    require(Kernel(scene.problem, scene.placement).violations().empty(),
            "fixed-fixed pair is exempt from tht_solder_clearance");
    scene.problem.parts[0].fixed = scene.problem.parts[1].fixed = false;
    scene.problem.parts[0].part_class = schgen::PartClass::mounting_hole;
    scene.problem.parts[1].part_class = schgen::PartClass::fiducial;
    require(Kernel(scene.problem, scene.placement).violations().empty(),
            "mounting hole is exempt from tht_solder_clearance");
    scene.problem.parts[0].part_class = schgen::PartClass::header;
    scene.problem.parts[1].part_class = schgen::PartClass::capacitor;
    scene.placement[1].face = Face::top;
    require(Kernel(scene.problem, scene.placement).violations().empty(),
            "same-face THT and SMD pads on same net do not trigger opposite-face tht_solder_clearance");
}

void ep_vip_min_span_blocks_opposite_face_stacking() {
    const auto make_ic = [](Nm ep_half) {
        Variant ic;
        ic.gate_box = {-fixture::ep_ic_half, -fixture::ep_ic_half, fixture::ep_ic_half, fixture::ep_ic_half};
        ic.body_box = ic.gate_box;
        ic.court_boxes.push_back(ic.gate_box);
        const Box ep{-ep_half, -ep_half, ep_half, ep_half};
        ic.pads.push_back({"EP", {0, 0}, ep, false, 0, 0});
        const std::vector<Point> pins{{-fixture::ep_pin_offset, -fixture::body_half},
                                      {-fixture::ep_pin_offset, fixture::body_half},
                                      {fixture::ep_pin_offset, 0}};
        for (std::size_t idx = 0; idx < pins.size(); ++idx) {
            const Point at = pins[idx];
            const Box pbox{at.x - fixture::ep_pin_half, at.y - fixture::ep_pin_half,
                           at.x + fixture::ep_pin_half, at.y + fixture::ep_pin_half};
            ic.pads.push_back({std::to_string(idx + 1), at, pbox, false, 0, 0});
        }
        ic.pad_hull = ic.gate_box;
        index_names(ic);
        return ic;
    };
    Scene scene;
    const auto gnd = scene.net("GND", Category::plane);
    const auto sig = scene.net("SIG", Category::signal);
    const auto big_ep_fp = scene.footprint("ic_big_ep", make_ic(fixture::ep_big_half), false);
    const auto small_ep_fp = scene.footprint("ic_small_ep", make_ic(fixture::ep_small_half), false);
    const auto dot_fp = scene.footprint("dot", square_variant(fixture::pad_half, 1, false));
    Part& ic = scene.add("U1", "pwr", big_ep_fp, fixture::subject_site, Face::top);
    ic.part_class = schgen::PartClass::integrated_circuit;
    scene.connect(gnd, 0);
    Part& passive = scene.add("R1", "sig", dot_fp, fixture::subject_site, Face::bottom);
    passive.part_class = schgen::PartClass::resistor;
    require(has(Kernel(scene.problem, scene.placement).violations(), Breach::overlap),
            "opposite-face part overlapping plane-net exposed pad >= ep_vip_min_span breaches overlap");
    scene.placement[1].at = {fixture::subject_site.x + fixture::ep_clear_offset, fixture::subject_site.y};
    require(Kernel(scene.problem, scene.placement).violations().empty(),
            "opposite-face part clear of exposed pad is legal");
    scene.placement[1].at = fixture::subject_site;
    scene.problem.parts[0].footprint = small_ep_fp;
    require(Kernel(scene.problem, scene.placement).violations().empty(),
            "exposed pad narrower than ep_vip_min_span is not guarded");
    scene.problem.parts[0].footprint = big_ep_fp;
    scene.problem.parts[0].pad_nets[0] = static_cast<int>(sig);
    require(Kernel(scene.problem, scene.placement).violations().empty(),
            "non-plane large pad is not treated as a VIP exposed pad");
    scene.problem.parts[0].pad_nets[0] = static_cast<int>(gnd);
    scene.problem.parts[0].fixed = scene.problem.parts[1].fixed = true;
    require(Kernel(scene.problem, scene.placement).violations().empty(),
            "fixed-fixed pair is exempt from ep_pads opposite-face stacking");
}

void hot_power_pad_blocks_opposite_face_capacitor() {
    constexpr Nm hot_pad_half = 2 * fixture::unit;
    constexpr Nm small_pad_half = 19 * fixture::unit / 10;
    constexpr Nm clear_shift = 4 * fixture::unit;
    const auto make_mosfet = [](Nm pad_half_x, Nm pad_half_y) {
        Variant fet;
        fet.gate_box = {-clear_shift, -clear_shift, clear_shift, clear_shift};
        fet.body_box = fet.gate_box;
        fet.court_boxes.push_back(fet.gate_box);
        const Box drain{-pad_half_x, -pad_half_y, pad_half_x, pad_half_y};
        fet.pads.push_back({"D", {0, 0}, drain, false, 0, 0});
        fet.pad_hull = drain;
        index_names(fet);
        return fet;
    };
    Scene scene;
    const auto pwr = scene.net("PWR_IN", Category::power);
    const auto big_fet = scene.footprint("fet_big_drain", make_mosfet(hot_pad_half, hot_pad_half), false);
    const auto narrow_fet = scene.footprint("fet_narrow_drain", make_mosfet(small_pad_half, hot_pad_half), false);
    const auto cap_fp = scene.footprint("cap_dot", square_variant(fixture::pad_half, 1, false));
    Part& fet = scene.add("Q1", "mosfet", big_fet, fixture::subject_site, Face::top);
    fet.part_class = schgen::PartClass::transistor;
    fet.thermal_hot = true;
    scene.connect(pwr, 0);
    Part& cap = scene.add("C1", "cap", cap_fp, fixture::subject_site, Face::bottom);
    cap.part_class = schgen::PartClass::capacitor;
    require(has(Kernel(scene.problem, scene.placement).violations(), Breach::overlap),
            "opposite-face capacitor overlapping thermal_hot SMD pad >= 4mm x 4mm breaches overlap");

    scene.placement[1].at = {fixture::subject_site.x + clear_shift, fixture::subject_site.y};
    require(Kernel(scene.problem, scene.placement).violations().empty(),
            "opposite-face capacitor clear of thermal_hot >= 4mm x 4mm pad is legal");

    scene.placement[1].at = fixture::subject_site;
    scene.problem.parts[1].part_class = schgen::PartClass::resistor;
    require(Kernel(scene.problem, scene.placement).violations().empty(),
            "opposite-face resistor under thermal_hot >= 4mm x 4mm pad is not blocked by hot_power_pads");

    scene.problem.parts[1].part_class = schgen::PartClass::capacitor;
    scene.problem.parts[0].thermal_hot = false;
    require(Kernel(scene.problem, scene.placement).violations().empty(),
            "non-thermal_hot part with >= 4mm x 4mm pad does not block opposite-face capacitor");

    scene.problem.parts[0].thermal_hot = true;
    scene.problem.parts[0].footprint = narrow_fet;
    require(Kernel(scene.problem, scene.placement).violations().empty(),
            "thermal_hot SMD pad narrower than hot_power_pad_min_span is not guarded");

    scene.problem.parts[0].footprint = big_fet;
    scene.problem.parts[0].fixed = scene.problem.parts[1].fixed = true;
    require(Kernel(scene.problem, scene.placement).violations().empty(),
            "fixed-fixed pair is exempt from hot_power_pads opposite-face stacking");
}

void test_point_bind_model_adds_square_court_boxes_and_circle_stroke() {
    schgen::Stackup stackup;
    const double cu_mm = to_mm(fixture::outer_copper);
    stackup.copper = {
        {0, "F.Cu", schgen::CopperRole::signal, cu_mm, "L1"},
        {1, "In1.Cu", schgen::CopperRole::ground, cu_mm, "L2"},
        {2, "In2.Cu", schgen::CopperRole::power, cu_mm, "L3"},
        {2 + 1, "B.Cu", schgen::CopperRole::signal, cu_mm, "L4"},
    };
    schgen::select_stackup(std::move(stackup));
    const std::string tp_sexpr =
        "(footprint \"TestPoint_Pad_D1.0mm\" (layer \"F.Cu\") "
        "(fp_circle (center 0 0) (end 1 0) (stroke (width 0.05) (type solid)) (fill no) (layer \"F.CrtYd\")) "
        "(pad \"1\" smd circle (at 0 0) (size 1 1) (layers \"F.Cu\" \"F.Mask\")))";
    const std::string mh_sexpr =
        "(footprint \"MountingHole_3.2mm_M3_Pad\" (layer \"F.Cu\") "
        "(fp_circle (center 0 0) (end 3.45 0) (stroke (width 0.05) (type solid)) (fill no) (layer \"F.CrtYd\")) "
        "(pad \"1\" thru_hole circle (at 0 0) (size 6.4 6.4) (drill 3.2) (layers \"*.Cu\" \"*.Mask\")))";
    const std::string cap_sexpr =
        "(footprint \"C_0402\" (layer \"F.Cu\") "
        "(fp_rect (start -0.8 -0.45) (end 0.8 0.45) (layer \"F.CrtYd\") (width 0.05)) "
        "(pad \"1\" smd rect (at -0.5 0) (size 0.5 0.5) (layers \"F.Cu\" \"F.Mask\")) "
        "(pad \"2\" smd rect (at 0.5 0) (size 0.5 0.5) (layers \"F.Cu\" \"F.Mask\")))";
    const auto tp_mod = schgen::pcb_check_footprint("TestPoint.pretty/TestPoint_Pad_D1.0mm.kicad_mod", tp_sexpr);
    const auto mh_mod = schgen::pcb_check_footprint("MountingHole.pretty/MountingHole_3.2mm_M3_Pad.kicad_mod", mh_sexpr);
    const auto cap_mod = schgen::pcb_check_footprint("Capacitor_SMD.pretty/C_0402.kicad_mod", cap_sexpr);
    schgen::PcbModel model;
    model.board_w = to_mm(fixture::board_width);
    model.board_h = to_mm(fixture::board_height);
    const auto push_inst = [&](const std::string& ref, const std::string& fp_name, schgen::PartClass cls,
                               double x, double y, const schgen::PcbCheckFootprintPtr& mod) {
        schgen::PcbCheckInstance inst;
        inst.ref = ref;
        inst.value = ref;
        inst.footprint = fp_name;
        inst.sheet = "sig";
        inst.side = "top";
        inst.x = x;
        inst.y = y;
        inst.mod = mod;
        inst.part_class = cls;
        inst.height = schgen::PartHeight{1.0, "test"};
        inst.pad_nets["1"] = {1, "SIG"};
        model.insts.push_back(std::move(inst));
    };
    push_inst("TP1", "TestPoint_Pad_D1.0mm", schgen::PartClass::test_point, fixture::tp_site_mm, fixture::tp_site_mm, tp_mod);
    push_inst("H1", "MountingHole_3.2mm_M3_Pad", schgen::PartClass::mounting_hole, fixture::mh_site_mm, fixture::mh_site_mm, mh_mod);
    push_inst("C1", "C_0402", schgen::PartClass::capacitor,
              fixture::tp_site_mm + fixture::tp_corner_x_mm, fixture::tp_site_mm + fixture::tp_corner_y_mm, cap_mod);
    model.insts.back().pad_nets["2"] = {2, "GND"};
    schgen::PcbEmitPolicy policy = schgen::default_pcb_emit_policy();
    policy.board_stem = "tp_court_test";
    AdapterOptions opts;
    opts.density.board = 2;
    opts.plane_net = "GND";
    opts.edge_clearance = to_mm(fixture::copper_clearance);
    const ModelBinding bound = bind_model(model, policy, nullptr, opts);
    const Footprint& tp_fp = bound.problem.footprints[bound.problem.parts[0].footprint];
    const Footprint& mh_fp = bound.problem.footprints[bound.problem.parts[1].footprint];
    require(tp_fp.top.court_discs.size() == 1 && tp_fp.top.court_discs.front().radius == fixture::tp_circle_r_stroke,
            "read_courtyard adds half stroke width to circular TestPoint courtyard disc");
    require(!tp_fp.top.court_boxes.empty() && tp_fp.top.court_boxes.front() == tp_fp.top.gate_box &&
            !tp_fp.bottom.court_boxes.empty() && tp_fp.bottom.court_boxes.front() == tp_fp.bottom.gate_box,
            "bind_model adds square gate_box to court_boxes on both faces for TestPoint");
    require(mh_fp.top.court_discs.size() == 1 && mh_fp.top.court_discs.front().radius == fixture::mh_circle_r_stroke &&
            mh_fp.top.court_boxes.empty() && mh_fp.bottom.court_boxes.empty(),
            "bind_model preserves circular court_discs without square court_boxes for MountingHole");
    const Kernel kernel(bound.problem, bound.placement);
    require(has(kernel.breaches(0), Breach::overlap),
            "capacitor tucked into circular TestPoint square corner is rejected with Breach::overlap");
}

void part_reach_and_prefill_overlap_bit_exact_with_checking() {
    Variant tht_var;
    tht_var.gate_box = {-fixture::tht_pad_half, -fixture::tht_pad_half, fixture::tht_pad_half, fixture::tht_pad_half};
    tht_var.body_box = tht_var.gate_box;
    tht_var.court_boxes.push_back(tht_var.gate_box);
    tht_var.pads.push_back({"1", {0, 0}, tht_var.gate_box, true, fixture::tht_pad_half, fixture::tht_drill});
    tht_var.pad_hull = tht_var.gate_box;
    index_names(tht_var);

    Variant ep_ic;
    ep_ic.gate_box = {-fixture::ep_ic_half, -fixture::ep_ic_half, fixture::ep_ic_half, fixture::ep_ic_half};
    ep_ic.body_box = ep_ic.gate_box;
    ep_ic.court_boxes.push_back(ep_ic.gate_box);
    const Box ep{-fixture::ep_big_half, -fixture::ep_big_half, fixture::ep_big_half, fixture::ep_big_half};
    ep_ic.pads.push_back({"EP", {0, 0}, ep, false, 0, 0});
    ep_ic.pads.push_back({"1", {-fixture::ep_pin_offset, -fixture::body_half},
                          {-fixture::ep_pin_offset - fixture::ep_pin_half, -fixture::body_half - fixture::ep_pin_half,
                           -fixture::ep_pin_offset + fixture::ep_pin_half, -fixture::body_half + fixture::ep_pin_half}, false, 0, 0});
    ep_ic.pads.push_back({"2", {-fixture::ep_pin_offset, fixture::body_half},
                          {-fixture::ep_pin_offset - fixture::ep_pin_half, fixture::body_half - fixture::ep_pin_half,
                           -fixture::ep_pin_offset + fixture::ep_pin_half, fixture::body_half + fixture::ep_pin_half}, false, 0, 0});
    ep_ic.pad_hull = ep_ic.gate_box;
    index_names(ep_ic);

    Scene scene;
    scene.problem.rules.compare_guard = 1;
    scene.problem.rules.copper_clearance = fixture::copper_clearance;
    scene.problem.rules.edge_clearance = fixture::copper_clearance;
    const auto gnd = scene.net("GND", Category::plane);
    const auto dp = scene.net("USB_D_P", Category::signal);
    const auto dn = scene.net("USB_D_N", Category::signal);
    const auto mh_fp = scene.footprint("mh", round_variant(fixture::round_radius), false);
    const auto smd_fp = scene.footprint("smd", square_variant(fixture::body_half, fixture::passive_pins, false));
    const auto tht_fp = scene.footprint("tht", tht_var, false);
    const auto ic_fp = scene.footprint("ic", ep_ic);

    Part& mh = scene.add("H1", "mech", mh_fp, fixture::first_site);
    mh.part_class = schgen::PartClass::mounting_hole;
    mh.fixed = true;
    Part& ind = scene.add("L1", "pwr", smd_fp, fixture::subject_site);
    ind.field_source = true;
    Part& conn = scene.add("J1", "io", ic_fp, fixture::cluster_first);
    conn.connector = true;
    conn.fanout_subject = true;
    conn.fanout_need = fixture::subject_need;
    Part& u1 = scene.add("U1", "pwr", ic_fp, fixture::west_part);
    u1.part_class = schgen::PartClass::integrated_circuit;
    scene.connect(gnd, 2 + 1);
    scene.problem.parts[2].pad_nets[1] = static_cast<int>(dp);
    scene.problem.parts[2].pad_nets[2] = static_cast<int>(dn);
    scene.problem.parts[2 + 1].pad_nets[1] = static_cast<int>(dp);
    scene.problem.parts[2 + 1].pad_nets[2] = static_cast<int>(dn);
    scene.problem.nets[dp].pins.push_back({2, 1});
    scene.problem.nets[dp].pins.push_back({2 + 1, 1});
    scene.problem.nets[dn].pins.push_back({2, 2});
    scene.problem.nets[dn].pins.push_back({2 + 1, 2});
    Part& hdr = scene.add("J2", "io", tht_fp, fixture::sensor_site);
    hdr.part_class = schgen::PartClass::header;
    scene.connect(gnd, 2 + 2);
    Part& cap = scene.add("C1", "pwr", smd_fp, fixture::rear_site);
    cap.part_class = schgen::PartClass::capacitor;
    scene.connect(gnd, 2 + 2 + 1);
    Part& res = scene.add("R1", "sig", smd_fp, fixture::remote_site);
    res.part_class = schgen::PartClass::resistor;
    res.field_sensitive = true;

    Kernel kernel(scene.problem, scene.placement);
    kernel.set_checking(true);
    Kernel copied(kernel);
    copied.set_checking(true);
    require(copied.violations().empty() && kernel.violations().empty(),
            "shared StaticIndex kernel and copy both start clean");
    const std::size_t n_parts = scene.problem.parts.size();
    std::mt19937_64 rng(fixture::guard_fuzz_seed);
    std::vector<Snapshot> snaps{kernel.snapshot()};
    for (int step = 0; step < fixture::guard_fuzz_steps; ++step) {
        const std::size_t part = 1 + static_cast<std::size_t>(rng() % (n_parts - 1));
        const std::uint64_t op = rng() % fixture::fuzz_ops;
        const std::size_t target = static_cast<std::size_t>(rng() % n_parts);
        const Nm dx = (static_cast<Nm>(rng() % fixture::guard_fuzz_span) - 2) * fixture::body_half;
        const Nm dy = (static_cast<Nm>(rng() % fixture::guard_fuzz_span) - 2) * fixture::body_half;
        const Pose cand{shifted(kernel.placement()[target].at, {dx, dy}),
                        static_cast<Turn>(rng() % static_cast<std::uint64_t>(turn_count)),
                        (rng() % 2 == 0) ? Face::top : Face::bottom};
        if (op == 0) {
            if (!kernel.parked(part)) {
                const bool rejected = kernel.rejection(part, cand).has_value();
                const bool moved = kernel.move(part, cand);
                require(moved == !rejected, "prefill same-face clash and part_reach move agree bit-exactly with rejection");
            }
        } else if (op == 1) {
            if (kernel.parked(part)) {
                const bool rejected = kernel.seat_rejection(part, cand).has_value();
                const bool seated = kernel.seat(part, cand);
                require(seated == !rejected, "prefill same-face clash and part_reach seat agree bit-exactly with seat_rejection");
            }
        } else if (op == 2) {
            if (!kernel.parked(part)) kernel.park(part);
        } else if (op == 2 + 1) {
            snaps.push_back(kernel.snapshot());
        } else if (!snaps.empty()) {
            kernel.restore(snaps[static_cast<std::size_t>(rng() % snaps.size())]);
        }
    }
    require(copied.placement() == scene.placement && copied.violations().empty(),
            "copy constructed kernel with shared StaticIndex stays isolated and valid");
}

void ic_under_field_source_rejects_opposite_face_passives_legal() {
    Scene scene;
    const auto smd = scene.footprint("smd", square_variant(fixture::body_half, fixture::passive_pins, false));
    Part& inductor = scene.add("L1", "buck", smd, fixture::subject_site);
    inductor.part_class = schgen::PartClass::inductor;
    inductor.field_source = true;
    Part& ic = scene.add("U1", "logic", smd, fixture::subject_site, Face::bottom);
    ic.part_class = schgen::PartClass::integrated_circuit;
    require(has(Kernel(scene.problem, scene.placement).violations(), Breach::under_inductor),
            "opposite-face integrated_circuit overlapping field_source breaches under_inductor");
    scene.placement.back().at = fixture::starved_site;
    const Kernel clear(scene.problem, scene.placement);
    require(!has(clear.violations(), Breach::under_inductor),
            "opposite-face integrated_circuit clear of field_source courtyard does not breach under_inductor");
    const auto refused = clear.rejection(1, {fixture::subject_site, Turn::none, Face::bottom});
    require(refused && refused->kind == Breach::under_inductor,
            "moving an integrated_circuit opposite a field_source is refused with under_inductor");
    scene.placement.back().at = fixture::subject_site;
    scene.problem.parts.front().fixed = scene.problem.parts.back().fixed = true;
    require(!has(Kernel(scene.problem, scene.placement).violations(), Breach::under_inductor),
            "fixed integrated_circuit and fixed field_source are exempt from opposite-face under_inductor");
    scene.problem.parts.front().fixed = scene.problem.parts.back().fixed = false;
    scene.problem.parts.back().part_class = schgen::PartClass::capacitor;
    scene.problem.parts.back().field_sensitive = false;
    require(Kernel(scene.problem, scene.placement).violations().empty(),
            "non-sensitive passive under field_source remains legal");
}

void heavy_path_keeps_fuse_and_orients_buck_inductor_sw() {
    {
        Scene scene;
        const auto small = scene.footprint("small", square_variant(fixture::pad_half, 1, false));
        const auto pinned = scene.footprint("pinned", square_variant(fixture::pad_half, 1, true));
        Part& j_in = scene.add("J1", "esc", pinned, fixture::west_end);
        j_in.connector = true;
        j_in.part_class = schgen::PartClass::connector;
        Part& fuse = scene.add("F1", "esc", small, fixture::east_part);
        fuse.part_class = schgen::PartClass::fuse;
        Part& fet = scene.add("Q1", "esc", small, fixture::west_part);
        fet.part_class = schgen::PartClass::transistor;
        Part& j_out = scene.add("J2", "esc", pinned, fixture::east_end);
        j_out.connector = true;
        j_out.part_class = schgen::PartClass::connector;
        const auto add_link = [&](std::size_t anchor, std::size_t member, Nm track) {
            PadGap rule{anchor, member, {0}, fixture::tap_limit, Sense::at_most, "heavy path", true, false, fixture::tap_limit};
            rule.path = true;
            rule.same_face = !face_neutral(scene.problem, anchor) && !face_neutral(scene.problem, member);
            rule.member_names = {0};
            rule.track = track;
            scene.problem.constraints.soft_gaps.push_back(rule);
        };
        add_link(0, 1, fixture::wide_track);
        add_link(1, 2, fixture::wide_track);
        add_link(3, 2, fixture::wide_track);
        Kernel kernel(scene.problem, scene.placement);
        const PathSeating seating = seat_path_units(kernel, default_squeeze());
        require(std::find(seating.cut.begin(), seating.cut.end(), std::pair<std::size_t, std::size_t>{0, 1}) == seating.cut.end(),
                "equal-track edge-to-edge cut skips the protected >=4A connector-to-fuse link: " + seating.report);
        require(pad_gap_length(scene.problem, scene.problem.constraints.soft_gaps[0], kernel.placement()) <= fixture::tap_limit,
                "fuse remains seated tightly beside its heavy-current input connector");
    }
    Scene buck;
    const auto make_ic_fp = [&] {
        Variant var;
        var.gate_box = {-fixture::chip_half, -fixture::chip_half, fixture::chip_half, fixture::chip_half};
        var.body_box = var.gate_box;
        var.court_boxes.push_back(var.gate_box);
        const Box sw_box{fixture::chip_half - fixture::strip_pad, -fixture::strip_pad,
                         fixture::chip_half + fixture::strip_pad, fixture::strip_pad};
        const Box gnd_box{-fixture::chip_half - fixture::strip_pad, -fixture::strip_pad,
                          -fixture::chip_half + fixture::strip_pad, fixture::strip_pad};
        var.pads.push_back({"SW", {fixture::chip_half, 0}, sw_box, false, 0});
        var.pads.push_back({"GND", {-fixture::chip_half, 0}, gnd_box, false, 0});
        var.pad_hull = united(sw_box, gnd_box);
        index_names(var);
        return buck.footprint("ic", var, false);
    };
    const auto make_ind_fp = [&] {
        Variant var;
        var.gate_box = {-fixture::chip_half, -fixture::body_half, fixture::chip_half, fixture::body_half};
        var.body_box = var.gate_box;
        var.court_boxes.push_back(var.gate_box);
        const Box left_box{-fixture::chip_half, -fixture::strip_pad, -fixture::unit, fixture::strip_pad};
        const Box right_box{fixture::unit, -fixture::strip_pad, fixture::chip_half, fixture::strip_pad};
        var.pads.push_back({"1", {-fixture::unit, 0}, left_box, false, 0});
        var.pads.push_back({"2", {fixture::unit, 0}, right_box, false, 0});
        var.pad_hull = united(left_box, right_box);
        index_names(var);
        return buck.footprint("ind", var, false);
    };
    Part& ic = buck.add("U1", "buck", make_ic_fp(), fixture::subject_site);
    ic.part_class = schgen::PartClass::integrated_circuit;
    ic.fixed = true;
    Part& ind = buck.add("L1", "buck", make_ind_fp(), fixture::sw_inductor_site);
    ind.part_class = schgen::PartClass::inductor;
    ind.field_source = true;
    buck.placement.back().turn = Turn::half;
    const std::size_t sw = buck.net("SW", Category::power);
    const std::size_t vout = buck.net("VOUT", Category::power);
    const std::size_t gnd = buck.net("GND", Category::plane);
    const auto wire = [&](std::size_t part, std::size_t pad, std::size_t net) {
        buck.problem.parts[part].pad_nets[pad] = static_cast<int>(net);
        buck.problem.nets[net].pins.push_back({part, pad});
    };
    wire(0, 0, sw);
    wire(0, 1, gnd);
    wire(1, 0, sw);
    wire(1, 1, vout);
    PadGap sw_rule{0, 1, {0}, fixture::tap_limit, Sense::at_most, "buck SW", true, false, fixture::tap_limit};
    sw_rule.path = true;
    sw_rule.same_face = true;
    sw_rule.track = fixture::wide_track;
    buck.problem.constraints.soft_gaps.push_back(sw_rule);
    Kernel kernel(buck.problem, buck.placement);
    const PathSeating seating = seat_path_units(kernel, default_squeeze());
    require(seating.cut.empty(), "buck SW link is not cut: " + seating.report);
    const Pose ic_pose = kernel.placement()[0];
    const Pose ind_pose = kernel.placement()[1];
    const auto pad_center = [&](std::size_t part, const Pose& pose, std::size_t pad) {
        const Variant& var = buck.problem.footprints[buck.problem.parts[part].footprint].on(pose.face);
        const Box box = placed(var.pads[pad].box, pose.at, pose.turn);
        return Point{(box.x0 + box.x1) / 2, (box.y0 + box.y1) / 2};
    };
    const auto sq_apart = [](Point a, Point b) {
        const double dx = static_cast<double>(a.x - b.x);
        const double dy = static_cast<double>(a.y - b.y);
        return dx * dx + dy * dy;
    };
    const Point sw_pad = pad_center(1, ind_pose, 0);
    const Point out_pad = pad_center(1, ind_pose, 1);
    const Point ic_sw = pad_center(0, ic_pose, 0);
    require(sq_apart(sw_pad, ic_sw) < sq_apart(out_pad, ic_sw),
            "seat_path_units orients 2-pad inductor SW pad closer to buck IC SW pad than opposite pad");
    require(sq_apart(sw_pad, ic_pose.at) < sq_apart(out_pad, ic_pose.at),
            "seat_path_units orients 2-pad inductor SW pad toward buck IC body rather than 180 degrees backwards");
}

void buck_loop_tier_classification_and_cboot_sw_pull() {
    schgen::Stackup stackup;
    const double cu_mm = to_mm(fixture::outer_copper);
    stackup.copper = {
        {0, "F.Cu", schgen::CopperRole::signal, cu_mm, "L1"},
        {1, "In1.Cu", schgen::CopperRole::ground, cu_mm, "L2"},
        {2, "In2.Cu", schgen::CopperRole::power, cu_mm, "L3"},
        {3, "B.Cu", schgen::CopperRole::signal, cu_mm, "L4"},
    };
    schgen::select_stackup(std::move(stackup));
    const std::string ic_sexpr =
        "(footprint \"REG_6\" (layer \"F.Cu\") "
        "(fp_rect (start -2.0 -2.0) (end 2.0 2.0) (layer \"F.CrtYd\") (width 0.05)) "
        "(pad \"1\" smd rect (at -1.5 -1.0) (size 0.5 0.5) (layers \"F.Cu\" \"F.Mask\")) "
        "(pad \"2\" smd rect (at -1.5 1.0) (size 0.5 0.5) (layers \"F.Cu\" \"F.Mask\")) "
        "(pad \"3\" smd rect (at 1.5 -1.0) (size 0.5 0.5) (layers \"F.Cu\" \"F.Mask\")) "
        "(pad \"4\" smd rect (at 1.5 1.0) (size 0.5 0.5) (layers \"F.Cu\" \"F.Mask\")) "
        "(pad \"5\" smd rect (at 0.0 -1.5) (size 0.5 0.5) (layers \"F.Cu\" \"F.Mask\")) "
        "(pad \"6\" smd rect (at 0.0 1.5) (size 0.5 0.5) (layers \"F.Cu\" \"F.Mask\")))";
    const std::string two_pad_sexpr =
        "(footprint \"TWO_PAD\" (layer \"F.Cu\") "
        "(fp_rect (start -1.0 -0.5) (end 1.0 0.5) (layer \"F.CrtYd\") (width 0.05)) "
        "(pad \"1\" smd rect (at -0.75 0) (size 0.5 0.5) (layers \"F.Cu\" \"F.Mask\")) "
        "(pad \"2\" smd rect (at 0.75 0) (size 0.5 0.5) (layers \"F.Cu\" \"F.Mask\")))";
    const auto ic_fp = schgen::pcb_check_footprint("lib.pretty/REG_6.kicad_mod", ic_sexpr);
    const auto pass_fp = schgen::pcb_check_footprint("lib.pretty/TWO_PAD.kicad_mod", two_pad_sexpr);
    schgen::PcbModel model;
    model.board_w = to_mm(fixture::board_width);
    model.board_h = to_mm(fixture::board_height);
    schgen::PcbEmitPolicy policy = schgen::default_pcb_emit_policy();
    policy.board_stem = "buck_tier_test";
    model.netclass_of["VIN"] = policy.power_class;
    model.netclass_of["VOUT"] = policy.power_class;
    const auto add_two = [&](const std::string& ref, schgen::PartClass cls, double x, double y,
                             const std::string& n1, const std::string& n2) {
        schgen::PcbCheckInstance inst;
        inst.ref = ref;
        inst.value = ref;
        inst.footprint = "TWO_PAD";
        inst.sheet = "buck";
        inst.side = "top";
        inst.x = x;
        inst.y = y;
        inst.mod = pass_fp;
        inst.part_class = cls;
        inst.height = schgen::PartHeight{1.0, "test"};
        inst.pad_nets["1"] = {1, n1};
        inst.pad_nets["2"] = {2, n2};
        model.insts.push_back(std::move(inst));
    };
    {
        schgen::PcbCheckInstance ic;
        ic.ref = "U1";
        ic.value = "REG_IC";
        ic.footprint = "REG_6";
        ic.sheet = "buck";
        ic.side = "top";
        ic.x = 30.0;
        ic.y = 30.0;
        ic.mod = ic_fp;
        ic.part_class = schgen::PartClass::integrated_circuit;
        ic.height = schgen::PartHeight{1.0, "test"};
        ic.pad_nets["1"] = {1, "VIN"};
        ic.pad_nets["2"] = {2, "GND"};
        ic.pad_nets["3"] = {3, "SW"};
        ic.pad_nets["4"] = {4, "CBOOT"};
        ic.pad_nets["5"] = {5, "VCC"};
        ic.pad_nets["6"] = {6, "FB"};
        model.insts.push_back(std::move(ic));
    }
    add_two("L1", schgen::PartClass::inductor, 38.0, 30.0, "SW", "VOUT");
    add_two("C_IN", schgen::PartClass::capacitor, 24.0, 30.0, "VIN", "GND");
    add_two("C_BULK", schgen::PartClass::capacitor, 20.0, 30.0, "VIN", "GND");
    add_two("C_BIAS", schgen::PartClass::capacitor, 30.0, 22.0, "VCC", "GND");
    add_two("C_BOOT", schgen::PartClass::capacitor, 38.0, 35.0, "CBOOT", "SW");
    AdapterOptions opts;
    opts.density.board = 2;
    opts.plane_net = "GND";
    opts.edge_clearance = to_mm(fixture::copper_clearance);
    opts.intent.services.push_back({"L1", "switching", "U1", "3", "", "buck", false});
    opts.intent.services.push_back({"C_IN", "bypass", "U1", "1", "", "buck", false});
    opts.intent.services.push_back({"C_BULK", "reservoir", "U1", "1", "", "buck", false});
    opts.intent.services.push_back({"C_BIAS", "bypass", "U1", "5", "", "buck", false});
    opts.intent.services.push_back({"C_BOOT", "switching", "U1", "4", "", "buck", false});
    const ModelBinding bound = bind_model(model, policy, nullptr, opts);
    const auto part_id = [&](const std::string& ref) {
        for (std::size_t i = 0; i < bound.problem.parts.size(); ++i)
            if (bound.problem.parts[i].reference == ref) return i;
        throw std::runtime_error("missing part " + ref);
    };
    const auto primary_tier = [&](const std::string& ref) {
        const std::size_t idx = part_id(ref);
        for (const PadGap& r : bound.problem.constraints.soft_gaps)
            if (r.member == idx && r.anchor == part_id("U1")) return r.hot_tier;
        throw std::runtime_error("missing owner rule for " + ref);
    };
    require(primary_tier("L1") == LoopTier::sw_inductor, "switching inductor gets LoopTier::sw_inductor");
    require(primary_tier("C_IN") == LoopTier::input_cap, "HF power bypass cap gets LoopTier::input_cap");
    require(primary_tier("C_BOOT") == LoopTier::boot_cap, "bootstrap cap gets LoopTier::boot_cap");
    require(primary_tier("C_BULK") == LoopTier::output_cap,
            "bulk power reservoir cap gets LoopTier::output_cap below boot_cap");
    require(primary_tier("C_BIAS") == LoopTier::local_bypass,
            "signal-pin bypass cap gets LoopTier::local_bypass above output_cap");
    require(LoopTier::sw_inductor > LoopTier::boot_cap && LoopTier::boot_cap > LoopTier::input_cap &&
                LoopTier::input_cap > LoopTier::local_bypass && LoopTier::local_bypass > LoopTier::output_cap &&
                LoopTier::output_cap > LoopTier::standard,
            "LoopTier ordering puts boot_cap above input_cap and local_bypass above bulk reservoir");
    const std::size_t cboot = part_id("C_BOOT");
    const std::size_t u1 = part_id("U1");
    const std::size_t l1 = part_id("L1");
    bool has_boot_pin = false, has_sw_pin = false, has_ind_tie = false;
    for (const PadGap& r : bound.problem.constraints.soft_gaps) {
        if (r.member != cboot) continue;
        if (r.anchor == u1 && r.anchor_names == std::vector<std::size_t>{3}) {
            has_boot_pin = r.limit == to_nm(constants::local_loop_reach.value);
        } else if (r.anchor == u1 && r.anchor_names == std::vector<std::size_t>{2}) {
            has_sw_pin = r.limit == to_nm(constants::switching_reach.value);
        } else if (r.anchor == l1) {
            has_ind_tie = r.limit == to_nm(constants::switching_reach.value);
        }
    }
    require(has_boot_pin && has_sw_pin && has_ind_tie,
            "C_BOOT keeps local_loop_reach on U1.CBOOT, expands U1.SW to switching_reach, and soft-ties to L1.SW");
}

void boot_cap_multipin_attract_evicts_lower_tier_not_input_cap() {
    const auto run_eviction_case = [&](LoopTier blocker_tier, bool expect_evicted) {
        Scene scene;
        scene.problem.rules.compare_guard = 1;
        Variant ic_var;
        ic_var.gate_box = {-fixture::chip_half, -fixture::chip_half, fixture::chip_half, fixture::chip_half};
        ic_var.body_box = ic_var.gate_box;
        ic_var.court_boxes.push_back(ic_var.gate_box);
        const auto add_pin = [&](const char* name, Point at) {
            const Box box{at.x - fixture::strip_pad, at.y - fixture::strip_pad, at.x + fixture::strip_pad,
                          at.y + fixture::strip_pad};
            ic_var.pads.push_back({name, at, box, false, 0});
            ic_var.pad_hull = ic_var.pad_hull ? united(*ic_var.pad_hull, box) : box;
        };
        add_pin("BOOT", {fixture::chip_half, -fixture::unit});
        add_pin("SW", {fixture::chip_half, fixture::unit});
        add_pin("VIN", {-fixture::chip_half, 0});
        index_names(ic_var);
        const auto ic_fp = scene.footprint("reg", ic_var, false);
        const auto cap_fp = scene.footprint("cap", box_cap_variant(fixture::unit, fixture::pad_half), false);
        const auto ind_fp = scene.footprint("ind", box_cap_variant(fixture::chip_half, fixture::body_half), false);
        const auto wall_h = scene.footprint("wall_h", box_cap_variant(fixture::chip_half, fixture::body_half), false);
        Part& ic = scene.add("U1", "buck", ic_fp, fixture::subject_site);
        ic.part_class = schgen::PartClass::integrated_circuit;
        ic.fixed = true;
        Part& ind = scene.add("L1", "buck", ind_fp, {29 * fixture::unit, 21 * fixture::unit});
        ind.part_class = schgen::PartClass::inductor;
        ind.field_source = true;
        ind.fixed = true;
        const Point prime_slot{47 * fixture::unit / 2, 19 * fixture::unit};
        Part& blocker = scene.add("C_BLK", "buck", cap_fp, prime_slot);
        blocker.part_class = schgen::PartClass::capacitor;
        Part& cboot = scene.add("C_BOOT", "buck", cap_fp, {40 * fixture::unit, 14 * fixture::unit});
        cboot.part_class = schgen::PartClass::capacitor;
        scene.add("WN", "wall", wall_h, {24 * fixture::unit, 33 * fixture::unit / 2}).fixed = true;
        scene.add("WS", "wall", wall_h, {24 * fixture::unit, 47 * fixture::unit / 2}).fixed = true;
        const auto boot = scene.net("CBOOT", Category::signal);
        const auto sw = scene.net("SW", Category::signal);
        const auto vin = scene.net("VIN", Category::power);
        const auto gnd = scene.net("GND", Category::plane);
        const auto wire = [&](std::size_t part, std::size_t pad, std::size_t net) {
            scene.problem.parts[part].pad_nets[pad] = static_cast<int>(net);
            scene.problem.nets[net].pins.push_back({part, pad});
        };
        wire(0, 0, boot);
        wire(0, 1, sw);
        wire(0, 2, vin);
        wire(1, 0, sw);
        wire(1, 1, vin);
        wire(2, 0, vin);
        wire(2, 1, gnd);
        wire(3, 0, boot);
        wire(3, 1, sw);
        scene.problem.ownership.assign(scene.problem.parts.size(), {Tie::none, std::nullopt});
        scene.problem.ownership[2] = {Tie::authored, 0};
        scene.problem.ownership[3] = {Tie::authored, 0};
        PadGap blk_rule{0, 2, {2}, fixture::sense_limit, Sense::at_most, "blocker", true, false,
                        fixture::sense_limit, true, false, false};
        blk_rule.member_names = {0};
        blk_rule.hot_tier = blocker_tier;
        PadGap boot_pin{0, 3, {0}, fixture::local_loop_limit, Sense::at_most, "boot", true, false,
                        fixture::local_loop_limit, true, false, false};
        boot_pin.member_names = {0};
        boot_pin.hot_tier = LoopTier::boot_cap;
        PadGap sw_pin{0, 3, {1}, fixture::tap_limit, Sense::at_most, "sw", true, false,
                      fixture::tap_limit, true, false, false};
        sw_pin.member_names = {1};
        sw_pin.hot_tier = LoopTier::boot_cap;
        PadGap ind_tie{1, 3, {0}, fixture::local_loop_limit, Sense::at_most, "ind sw", true, false,
                       fixture::local_loop_limit, true, false, false};
        ind_tie.member_names = {1};
        scene.problem.constraints.soft_gaps.push_back(blk_rule);
        scene.problem.constraints.soft_gaps.push_back(boot_pin);
        scene.problem.constraints.soft_gaps.push_back(sw_pin);
        scene.problem.constraints.soft_gaps.push_back(ind_tie);
        Kernel kernel(scene.problem, scene.placement);
        require(kernel.violations().empty(), "boot_cap eviction fixture starts legal");
        const Nm before_gap = pad_gap_length(scene.problem, boot_pin, kernel.placement());
        attract(kernel, fixture::construct_pitch, fixture::tap_limit);
        const Nm after_gap = pad_gap_length(scene.problem, boot_pin, kernel.placement());
        require(kernel.violations().empty(), "attract leaves zero violations after boot_cap eviction");
        if (expect_evicted) {
            require(kernel.placement()[2].at != prime_slot && after_gap < before_gap && after_gap <= fixture::local_loop_limit,
                    "boot_cap evicts lower-tier bulk cap when multi-pin Euclidean distance strictly improves even without seat.within");
        } else {
            require(kernel.placement()[2].at == prime_slot,
                    "boot_cap never evicts higher-tier sw_inductor");
        }
    };
    run_eviction_case(LoopTier::output_cap, true);
    run_eviction_case(LoopTier::input_cap, true);
    run_eviction_case(LoopTier::sw_inductor, false);
}

void construct_owned_rotates_movable_regulator_ic_for_sw_inductor() {
    Scene scene;
    scene.problem.board.width = fixture::fall_board_width;
    scene.problem.board.height = fixture::fall_board_height;
    scene.problem.rules.compare_guard = 1;
    Variant ic_var;
    ic_var.gate_box = {-fixture::chip_half, -fixture::chip_half, fixture::chip_half, fixture::chip_half};
    ic_var.body_box = ic_var.gate_box;
    ic_var.court_boxes.push_back(ic_var.gate_box);
    const Box sw_box{fixture::chip_half - fixture::strip_pad, -fixture::strip_pad,
                     fixture::chip_half + fixture::strip_pad, fixture::strip_pad};
    const Box gnd_box{-fixture::chip_half - fixture::strip_pad, -fixture::strip_pad,
                      -fixture::chip_half + fixture::strip_pad, fixture::strip_pad};
    ic_var.pads.push_back({"SW", {fixture::chip_half, 0}, sw_box, false, 0});
    ic_var.pads.push_back({"GND", {-fixture::chip_half, 0}, gnd_box, false, 0});
    ic_var.pad_hull = united(sw_box, gnd_box);
    index_names(ic_var);
    const auto ic_fp = scene.footprint("reg", ic_var, false);
    const auto ind_fp = scene.footprint("ind", box_cap_variant(fixture::chip_half, fixture::body_half), false);
    const auto wall_h = scene.footprint("wall_h", box_cap_variant(fixture::chip_half, fixture::body_half), false);
    Part& ic = scene.add("U1", "buck", ic_fp, {27 * fixture::unit, 10 * fixture::unit});
    ic.part_class = schgen::PartClass::integrated_circuit;
    ic.fixed = false;
    Part& ind = scene.add("L1", "buck", ind_fp, {15 * fixture::unit, 10 * fixture::unit});
    ind.part_class = schgen::PartClass::inductor;
    ind.field_source = true;
    scene.add("WN", "wall", wall_h, {27 * fixture::unit, 6 * fixture::unit}).fixed = true;
    scene.add("WS", "wall", wall_h, {27 * fixture::unit, 14 * fixture::unit}).fixed = true;
    const auto sw = scene.net("SW", Category::signal);
    const auto vout = scene.net("VOUT", Category::power);
    const auto gnd = scene.net("GND", Category::plane);
    const auto wire = [&](std::size_t part, std::size_t pad, std::size_t net) {
        scene.problem.parts[part].pad_nets[pad] = static_cast<int>(net);
        scene.problem.nets[net].pins.push_back({part, pad});
    };
    wire(0, 0, sw);
    wire(0, 1, gnd);
    wire(1, 0, sw);
    wire(1, 1, vout);
    scene.problem.ownership.assign(scene.problem.parts.size(), {Tie::none, std::nullopt});
    scene.problem.ownership[1] = {Tie::authored, 0};
    PadGap sw_rule{0, 1, {0}, fixture::tap_limit, Sense::at_most, "sw inductor", true, false,
                   fixture::tap_limit, true, false, false};
    sw_rule.member_names = {0};
    sw_rule.hot_tier = LoopTier::sw_inductor;
    scene.problem.constraints.soft_gaps.push_back(sw_rule);
    Kernel kernel(scene.problem, scene.placement);
    require(kernel.violations().empty(), "movable regulator IC fixture starts legal");
    const ConstructReport report = construct_owned(kernel, fixture::construct_pitch, fixture::construct_reach, false);
    require(report.unseated.empty() && kernel.violations().empty(),
            "construct_owned rotates movable regulator IC in place so sw_inductor seats legally");
    require(kernel.placement()[0].turn != Turn::none,
            "movable regulator IC rotated away from edge-facing SW turn");
    require(pad_gap_length(scene.problem, sw_rule, kernel.placement()) <= sw_rule.reach,
            "sw_inductor lands legally within rule.reach after IC rotation");
}

void iso_bridge_corridor_protects_both_faces_and_allows_bridge_passives() {
    Scene scene;
    scene.problem.rules.compare_guard = 1;
    const auto iso_fp = scene.footprint("iso", square_variant(fixture::chip_half, fixture::row_pins, false), false);
    const auto res_fp = scene.footprint("res", square_variant(fixture::body_half, fixture::passive_pins, false));
    Part& iso_a = scene.add("T1", "iso", iso_fp, fixture::iso_a_site);
    iso_a.isolated = true;
    iso_a.fixed = true;
    Part& iso_b = scene.add("J1", "iso", iso_fp, fixture::iso_b_site);
    iso_b.isolated = true;
    iso_b.fixed = true;
    Part& r_bridge = scene.add("R_BS", "iso", res_fp, fixture::iso_bridge_site, Face::top);
    r_bridge.part_class = schgen::PartClass::resistor;
    Part& c_safety = scene.add("C_HV", "iso", res_fp, fixture::iso_bridge_site, Face::bottom);
    c_safety.part_class = schgen::PartClass::capacitor;
    Part& r_led = scene.add("R_LED", "led", res_fp, fixture::iso_outside_site, Face::top);
    r_led.part_class = schgen::PartClass::resistor;
    const auto tx_p = scene.net("TX_P", Category::signal);
    const auto mct = scene.net("MCT1", Category::signal);
    const auto bs_common = scene.net("BS_COMMON", Category::signal);
    const auto gnd = scene.net("GND", Category::plane);
    const auto led_sig = scene.net("LED_SIG", Category::signal);
    const auto pwr_3v3 = scene.net("+3V3", Category::power);
    const auto wire = [&](std::size_t part, std::size_t pad, std::size_t net) {
        scene.problem.parts[part].pad_nets[pad] = static_cast<int>(net);
        scene.problem.nets[net].pins.push_back({part, pad});
    };
    wire(0, 0, tx_p);
    wire(1, 0, tx_p);
    wire(0, 1, mct);
    wire(2, 0, mct);
    wire(2, 1, bs_common);
    wire(3, 0, bs_common);
    wire(3, 1, gnd);
    wire(1, 1, led_sig);
    wire(4, 0, led_sig);
    wire(4, 1, pwr_3v3);
    Kernel kernel(scene.problem, scene.placement);
    require(kernel.violations().empty(),
            "2-pin bridge passives tied to bridge signal and plane nets are allowed inside the corridor on both faces");
    const Pose top_corridor{fixture::iso_corridor_site, Turn::none, Face::top};
    const Pose bot_corridor{fixture::iso_corridor_site, Turn::none, Face::bottom};
    require(kernel.rejection(4, top_corridor).has_value() && kernel.rejection(4, top_corridor)->kind == Breach::overlap,
            "rejection catches power-rail-tied resistor inside isolation bridge corridor on top face");
    require(!kernel.move(4, top_corridor),
            "move rejects power-rail-tied resistor inside isolation bridge corridor on top face");
    require(kernel.rejection(4, bot_corridor).has_value() && kernel.rejection(4, bot_corridor)->kind == Breach::overlap,
            "rejection catches power-rail-tied resistor inside isolation bridge corridor on bottom face");
    require(!kernel.move(4, bot_corridor),
            "move rejects power-rail-tied resistor inside isolation bridge corridor on bottom face");
    require(kernel.move(4, {fixture::remote_site, Turn::none, Face::bottom}) && kernel.violations().empty(),
            "power-rail-tied resistor outside the corridor is allowed");
    scene.placement[4] = bot_corridor;
    require(has(Kernel(scene.problem, scene.placement).violations(), Breach::overlap),
            "violations reports overlap when unrelated resistor is placed inside isolation bridge corridor");
}

void crystal_opposite_face_rejects_ic_and_allows_non_overlapping() {
    Scene scene;
    scene.problem.rules.compare_guard = 1;
    const auto xtal_fp = scene.footprint("xtal", square_variant(fixture::chip_half, fixture::passive_pins, false));
    const auto ic_fp = scene.footprint("ic", square_variant(fixture::chip_half, fixture::row_pins, false));
    Part& y1 = scene.add("Y1", "clk", xtal_fp, fixture::subject_site, Face::top);
    y1.part_class = schgen::PartClass::crystal;
    y1.fixed = true;
    Part& u1 = scene.add("U1", "logic", ic_fp, fixture::remote_site, Face::bottom);
    u1.part_class = schgen::PartClass::integrated_circuit;
    Kernel kernel(scene.problem, scene.placement);
    require(kernel.violations().empty(), "non-overlapping opposite-face IC and crystal start legal");
    const Pose overlap_pose{fixture::subject_site, Turn::none, Face::bottom};
    require(kernel.rejection(1, overlap_pose).has_value() && kernel.rejection(1, overlap_pose)->kind == Breach::overlap,
            "rejection blocks IC placed directly opposite a crystal overlapping its courtyard");
    require(!kernel.move(1, overlap_pose),
            "move blocks IC placed directly opposite a crystal overlapping its courtyard");
    const Pose clear_pose{fixture::xtal_clear_ic_site, Turn::none, Face::bottom};
    require(!kernel.rejection(1, clear_pose).has_value() && kernel.move(1, clear_pose) && kernel.violations().empty(),
            "opposite-face IC placed non-overlapping beside crystal is allowed");
    scene.placement[1] = overlap_pose;
    require(has(Kernel(scene.problem, scene.placement).violations(), Breach::overlap),
            "violations reports overlap when IC overlaps crystal courtyard on opposite face");
}

int main() {
    try {
        iso_bridge_corridor_protects_both_faces_and_allows_bridge_passives();
        crystal_opposite_face_rejects_ic_and_allows_non_overlapping();
        buck_loop_tier_classification_and_cboot_sw_pull();
        boot_cap_multipin_attract_evicts_lower_tier_not_input_cap();
        construct_owned_rotates_movable_regulator_ic_for_sw_inductor();
        inductor_connector_emi_fringe_holds_both_faces();
        ic_under_field_source_rejects_opposite_face_passives_legal();
        heavy_path_keeps_fuse_and_orients_buck_inductor_sw();
        mounting_hole_standoff_holds_both_faces_and_exempts_fiducials();
        mlcc_edge_clearance_guards_smd_capacitor_pads_and_body();
        tht_solder_clearance_guards_opposite_face_smd_regardless_of_net();
        ep_vip_min_span_blocks_opposite_face_stacking();
        hot_power_pad_blocks_opposite_face_capacitor();
        test_point_bind_model_adds_square_court_boxes_and_circle_stroke();
        part_reach_and_prefill_overlap_bit_exact_with_checking();
        local_switched_rail_pulls_switch_to_connector();
        test_point_banned_opposite_hot_ic_and_inductor();
        held_together_passive_cannot_block_foreign_pin_exit();
        evict_tries_skips_ic_overlap();
        hot_loop_input_cap_beats_bias_resistor();
        divider_and_gate_drive_sibling_park_reseat();
        emi_crystal_resistor_and_sense_tap_sensitive();
        kernel_speedup_bit_exact_equivalence();
        parallel_squeeze_determinism();
        inductor_emi_fringe_holds_opposite_face();
        test_point_clears_opposite_face_mlcc_and_inductor_soft_penalty();
        diff_corridor_guards_partner_segment_and_centers_esd();
        switch_and_ic_do_not_stack_opposite_faces();
        derive_ownership_matches_shared_member_pad();
        attract_minimizes_return_loop_and_preserves_escape_lanes();
        turn_about_minimizes_bypass_return_gap_and_faces_inductor();
        fast_single_move_and_snapshot_preserve_verify();
        squeezer_fall_respects_wire_slack_and_rehome_rotates();
        thermal_hotspots_do_not_stack_opposite_faces();
        turn_about_uncrosses_differential_pair();
        local_ic_loop_ownership_targets_both_pins();
        flex_crack_rejects_0805_opposite_connector_allows_0603();
        constructor_reseat_recovers_from_multipin_tap_rollback();
        qfn_inward_cavity_rejects_opposite_face_foreign_pad();
        diff_pair_nets_matches_suffix_and_infix_pairs();
        diff_pair_peers_keep_opposite_face_clearance();
        turn_about_handles_interleaved_usbc_and_passthrough_esd();
        sw_corridor_protects_switching_highway_and_exempts_cboot();
        high_z_divider_clusters_beside_ic_pin_and_each_other();
        path_unit_relaxes_derived_hold_for_displaced_top_only_blocker();
        repair_inherited_relaxes_frozen_under_ic_derived_hold();
        test_points_stay_on_their_net();
        test_points_keep_no_added_gap_from_their_net();
        heavy_current_paths_tie_series_parts_in_order();
        path_unit_seats_a_part_beside_what_stays();
        heavy_paths_cross_sheets_and_pull_kelvin_sensors();
        path_faces_follow_held_parts_then_area();
        path_unit_brings_a_path_to_one_face();
        path_units_cut_between_edges_and_leave_held_subsystems();
        warm_start_repairs_only_what_the_rules_reject();
        reused_results_match_a_full_recompute();
        pins_shut_in_by_their_own_pad_keep_room_for_a_via_fan_out();
        path_ties_measure_named_pads_of_both_parts();
        plug_paths_stay_clear();
        blocked_plug_paths_are_repaired();
        parts_wait_off_the_board();
        waiting_parts_stay_off_the_board_while_others_move();
        owned_parts_are_seated_by_rule();
        courtyards_block_their_face();
        round_courtyards_use_their_shape();
        fanout_follows_the_gate_rule();
        pours_follow_their_owner();
    single_part_rules_hold();
        fixed_copper_keeps_its_clearance();
        pads_keep_copper_clearance();
        shaped_pads_keep_their_whole_copper_clear();
        contract_rules_bind_pads();
        protection_leads_its_net();
        subsystem_rules_bind_groups();
        connectors_stay_at_their_edge();
        connector_envelopes_survive_the_export();
        turned_connectors_slide_along_their_edge();
        crowded_connectors_push_their_row();
        boxed_owners_are_seated_afresh();
        connector_pairs_are_tried_again_once_a_neighbour_moves();
        groups_stay_together();
        density_adds_a_gap();
        round_courtyards_keep_the_gap();
        via_sites_stay_clear();
        walks_repeat_exactly();
        pin_exits_stay_clear();
        pin_escapes_keep_room_for_a_via();
        std::cout << "layout kernel contracts ok\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << "\n";
        return 1;
    }
}
