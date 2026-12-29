#include "schgen/json.hpp"
#include "schgen/layout_construct.hpp"
#include "schgen/layout_json.hpp"
#include "schgen/layout_sink.hpp"
#include "schgen/layout_squeeze.hpp"
#include "schgen/layout_stage.hpp"

#include <iostream>
#include <string>

namespace {

using namespace schgen::layout;

namespace fixture {
constexpr Nm unit = 1000000;
constexpr Nm board_width = 40 * unit, board_height = 30 * unit;
constexpr Nm edge_clearance = 3 * unit / 10, edge_setback = unit / 2, copper_clearance = unit / 5;
constexpr Nm pad_half = unit / 2, cap_half = unit, plug_half = 2 * unit, post_half = 2 * unit;
constexpr Nm wall_half = unit, wall_reach = 29 * unit / 2, hole_radius = unit;
constexpr Nm plug_reach = 3 * unit / 5, plug_seat = 11 * unit / 5, bond_limit = 3 * unit;
constexpr Point wall_site{20 * unit, 15 * unit}, plug_site{189 * unit / 5, 15 * unit};
constexpr Point cap_site{34 * unit, 15 * unit}, hole_site{37 * unit, 3 * unit}, hole_inset{-3 * unit, 3 * unit};
constexpr Point grid_inset{-5 * unit, -5 * unit}, grid_site{889 * unit / 25, 127 * unit / 5};
constexpr Nm hole_grid = 127 * unit / 100;
constexpr Nm owner_need = 3 * unit / 2, owner_limit = 3 * unit, seat_pitch = unit / 4, seat_reach = 3 * unit;
constexpr int owner_pins = 3;
constexpr Point owner_site{20 * unit, 15 * unit}, stray_site{34 * unit, 22 * unit};
constexpr Point ring_site{23 * unit, 15 * unit}, clear_site{26 * unit, 15 * unit};
constexpr Nm sunk_floor = 101 * unit / 4;
constexpr Point shy_site{38 * unit, 25 * unit};
constexpr Point post_site{20 * unit, 20 * unit}, field_shift{0, unit};
constexpr Box field_box{65 * unit / 2, 13 * unit, 71 * unit / 2, 17 * unit};
constexpr Point guest_site{33 * unit, 22 * unit}, guest_shift{0, -5 * unit}, crowd_shift{0, 5 * unit};
constexpr Point west_shift{-2 * unit, 0}, north_shift{0, -2 * unit};
constexpr Nm square_side = 40 * unit;
constexpr Box post_floor{35 * unit / 2, 35 * unit / 2, 45 * unit / 2, 45 * unit / 2};
constexpr Nm west_floor = 37 * unit / 2;
constexpr Point hole_floor{89 * unit / 4, 3 * unit};
constexpr double loose_limit = 1e9;
constexpr Point balance_wall_site{5 * unit, 15 * unit};
constexpr Nm stub_half = 3 * unit / 2;
constexpr Nm shaft_width = 7 * unit, shaft_height = 50 * unit, roof_half = 3 * unit, roof_reach = 19 * unit / 2;
constexpr Nm strip_reach = 10 * unit;
constexpr Point mark_site{24 * unit, 15 * unit};
constexpr Point beside_site{24 * unit, 15 * unit};
constexpr double pour_reach = 5.0;
constexpr Point roof_site{7 * unit / 2, 79 * unit / 2}, shaft_site{7 * unit / 2, 15 * unit};
constexpr std::size_t worker_count = 4;
constexpr Nm tight_path_hold = unit / 2, path_reach = 4 * unit, low_height = unit;
constexpr Nm tight_box_w = 8 * unit, tight_box_h = 5 * unit, narrow_reach = 6 * unit;
constexpr Point tight_ind_site{5 * unit / 2, 5 * unit / 2}, tight_wall_site{5 * unit, 5 * unit / 2};
constexpr Point tight_reg_site{13 * unit / 2, 5 * unit / 2};
constexpr Nm tight_wall_half_x = unit / 2;
constexpr Point cap_near_north{20 * unit, 12 * unit}, cap_near_south{20 * unit, 18 * unit};
constexpr Point cap_near_west{17 * unit, 15 * unit};
constexpr Point wall_north_site{20 * unit, 10 * unit}, wall_south_site{20 * unit, 20 * unit};
constexpr Point wall_west_site{14 * unit, 15 * unit}, wall_east_site{26 * unit, 15 * unit};
constexpr Nm barrier_half_long = 7 * unit, barrier_half_short = unit, barrier_side_half = 4 * unit;
constexpr Nm construct_test_reach = 6 * unit;
}

void require(bool condition, const std::string& what) {
    if (!condition) throw std::runtime_error("layout squeeze contract failed: " + what);
}

Variant block(Nm half_x, Nm half_y) {
    Variant variant;
    variant.gate_box = {-half_x, -half_y, half_x, half_y};
    variant.body_box = {-half_x, -half_y, half_x, half_y};
    variant.court_boxes.push_back(variant.gate_box);
    const Box pad{-fixture::pad_half, -fixture::pad_half, fixture::pad_half, fixture::pad_half};
    variant.pads.push_back({"1", {0, 0}, pad, false, 0});
    variant.pad_hull = pad;
    index_names(variant);
    return variant;
}

Variant round(Nm radius) {
    Variant variant;
    variant.gate_box = {-radius, -radius, radius, radius};
    variant.body_box = {-radius, -radius, radius, radius};
    variant.court_discs.push_back({{0, 0}, radius});
    return variant;
}

struct Scene {
    Problem problem;
    Placement placement;
    Scene(Nm width, Nm height) {
        problem.board.width = width;
        problem.board.height = height;
        problem.rules.edge_clearance = fixture::edge_clearance;
        problem.rules.edge_setback = fixture::edge_setback;
        problem.rules.copper_clearance = fixture::copper_clearance;
        problem.rules.compare_guard = 1;
        problem.rules.dispersion_limit = fixture::loose_limit;
    }
    std::size_t add(const std::string& reference, const Variant& variant, Point at, bool fixed,
                    bool flippable = false) {
        problem.footprints.push_back({reference, flippable, variant, variant});
        Part part;
        part.reference = reference;
        part.group = reference;
        part.footprint = problem.footprints.size() - 1;
        part.pad_nets.assign(variant.pads.size(), no_net);
        part.fixed = fixed;
        problem.parts.push_back(std::move(part));
        placement.push_back({at, Turn::none, Face::top});
        return problem.parts.size() - 1;
    }
};

struct Row {
    Scene scene{fixture::board_width, fixture::board_height};
    std::size_t wall = 0, plug = 0, cap = 0, hole = 0;
    Row() {
        wall = scene.add("WALL", block(fixture::wall_half, fixture::wall_reach), fixture::wall_site, true);
        plug = scene.add("PLUG", block(fixture::plug_half, fixture::plug_half), fixture::plug_site, false);
        cap = scene.add("CAP", block(fixture::cap_half, fixture::cap_half), fixture::cap_site, false);
        hole = scene.add("HOLE", round(fixture::hole_radius), fixture::hole_site, true);
        scene.problem.parts[plug].edge = EdgeRule{{1, 0}, {1, 0}, fixture::plug_reach, fixture::plug_seat};
        scene.problem.parts[hole].corner = CornerRule{true, false, fixture::hole_inset, 0};
        scene.problem.constraints.pad_gaps.push_back({plug, cap, {}, fixture::bond_limit, Sense::at_most, "bond"});
        scene.problem.nets.push_back({"LINK", Category::signal, fixture::copper_clearance, {{plug, 0}, {cap, 0}}});
        scene.problem.parts[plug].pad_nets.front() = 0;
        scene.problem.parts[cap].pad_nets.front() = 0;
    }
};

Pose moved(const Kernel& kernel, std::size_t part, Point by) {
    Pose pose = kernel.placement()[part];
    pose.at = shifted(pose.at, by);
    return pose;
}

void bundles_follow_their_rules() {
    Row row;
    const Bundles bundles = bundle(row.scene.problem);
    require(bundles.unit_of[row.plug] == bundles.unit_of[row.cap], "a bound pair is one bundle");
    require(bundles.unit_of[row.wall] != bundles.unit_of[row.plug] &&
            bundles.units.size() + 1 == row.scene.problem.parts.size(), "unbound and fixed parts stay apart");
    Kernel kernel(row.scene.problem, row.scene.placement);
    require(kernel.violations().empty() && kernel.outline_holds(), "the row starts legal");
    require(!kernel.move(row.cap, moved(kernel, row.cap, fixture::west_shift)), "a bound part cannot leave alone");
    const Nm before = kernel.routed_length();
    require(!kernel.move_many({{row.plug, moved(kernel, row.plug, fixture::west_shift)},
                               {row.cap, moved(kernel, row.cap, fixture::west_shift)}}),
            "an edge part cannot leave its edge with its bundle");
    require(kernel.move_many({{row.plug, moved(kernel, row.plug, fixture::north_shift)},
                              {row.cap, moved(kernel, row.cap, fixture::north_shift)}}),
            "a bundle slides along its edge as one");
    require(kernel.routed_length() == before && kernel.violations().empty(), "a rigid move keeps airwire and rules");
    kernel.verify();
}

void reserved_fields_travel() {
    Row row;
    row.scene.problem.reserves.push_back({fixture::field_box, {row.cap}, "field"});
    const std::size_t guest =
        row.scene.add("GUEST", block(fixture::cap_half, fixture::cap_half), fixture::guest_site, false);
    Kernel kernel(row.scene.problem, row.scene.placement);
    require(kernel.violations().empty(), "the field starts legal");
    require(kernel.rejection(row.cap, moved(kernel, row.cap, fixture::field_shift)).has_value(),
            "a single-part query keeps field members locked");
    const auto refusal = kernel.rejection(guest, moved(kernel, guest, fixture::guest_shift));
    require(refusal && refusal->kind == Breach::reserved, "a stranger may not enter the field");
    require(kernel.move_many({{row.cap, moved(kernel, row.cap, fixture::field_shift)}}), "a field follows its members");
    require(kernel.reserves().front() == shifted(fixture::field_box, fixture::field_shift), "the field box moved");
    Pose turned_pose = kernel.placement()[row.cap];
    turned_pose.turn = Turn::quarter;
    require(!kernel.move_many({{row.cap, turned_pose}}), "a field member cannot turn");
    require(!kernel.move_many({{row.cap, moved(kernel, row.cap, fixture::crowd_shift)}}),
            "a field cannot land on a stranger");
    const Probe probe = kernel.probe({{row.cap, moved(kernel, row.cap, fixture::crowd_shift)}});
    require(!probe.placeable, "a probe refuses a move that breaks the bundle rule");
    require(kernel.reserves().front() == shifted(fixture::field_box, fixture::field_shift) &&
            kernel.violations().empty(), "a probe leaves the state untouched");
    kernel.verify();
}

void probes_name_movable_blockers() {
    Scene scene(fixture::board_width, fixture::board_height);
    const std::size_t mover = scene.add("MOVER", block(fixture::cap_half, fixture::cap_half), fixture::cap_site, false);
    const std::size_t guest = scene.add("GUEST", block(fixture::cap_half, fixture::cap_half), fixture::guest_site, false);
    const std::size_t wall = scene.add("WALL", block(fixture::wall_half, fixture::wall_reach), fixture::wall_site, true);
    Kernel kernel(scene.problem, scene.placement);
    const Point onto_guest{fixture::guest_site.x - fixture::cap_site.x, fixture::guest_site.y - fixture::cap_site.y};
    const Probe probe = kernel.probe({{mover, moved(kernel, mover, onto_guest)}});
    require(probe.placeable && probe.blockers == std::vector<std::size_t>{guest}, "a probe names the movable blocker");
    const Point onto_wall{fixture::wall_site.x - fixture::cap_site.x, 0};
    require(!kernel.probe({{mover, moved(kernel, mover, onto_wall)}}).placeable, "a fixed blocker cannot be pushed");
    require(kernel.placement()[mover].at == fixture::cap_site && kernel.placement()[wall].at == fixture::wall_site,
            "probes leave every part in place");
    require(kernel.force({{mover, moved(kernel, mover, onto_guest)}}) && kernel.violations().size() > 0,
            "a forced move may leave the state illegal");
    const auto breach = kernel.breach(guest);
    require(breach && breach->other == mover, "the blocked part reports its breach");
    kernel.verify();
}

void corner_parts_snap_to_their_grid() {
    Board board;
    board.width = fixture::board_width;
    board.height = fixture::board_height;
    require(corner_site(board, {true, true, fixture::grid_inset, fixture::hole_grid}) == fixture::grid_site,
            "a corner part lands on the nearest grid point");
    require(corner_site(board, {true, false, fixture::hole_inset, 0}) == fixture::hole_site,
            "a corner part without a grid keeps its exact inset");
}

void squeeze_first_repairs_its_start() {
    Scene scene(fixture::board_width, fixture::board_height);
    const std::size_t wall = scene.add("WALL", block(fixture::wall_half, fixture::wall_reach), fixture::wall_site, true);
    const std::size_t shy = scene.add("SHY", block(fixture::cap_half, fixture::cap_half), fixture::shy_site, false);
    scene.placement[shy].at.x = fixture::board_width - fixture::cap_half - fixture::edge_setback / 2;
    Kernel kernel(scene.problem, scene.placement);
    require(kernel.violations().size() == 1, "a part inside the setback starts illegal");
    const SqueezeReport report = squeeze(kernel, default_squeeze());
    require(report.attempts.front().step == 0 && report.attempts.front().kept, "the first pass repairs the start");
    require(kernel.violations().empty() && kernel.placement()[wall].at == fixture::wall_site,
            "the repaired and squeezed board is legal");
}

void attraction_seats_a_part_under_its_owner() {
    Scene scene(fixture::board_width, fixture::board_height);
    const std::size_t owner = scene.add("OWNER", block(fixture::plug_half, fixture::plug_half), fixture::owner_site, false);
    const std::size_t stray =
        scene.add("STRAY", block(fixture::cap_half, fixture::cap_half), fixture::stray_site, false, true);
    scene.problem.parts[owner].fanout_subject = true;
    scene.problem.parts[owner].fanout_need = fixture::owner_need;
    scene.problem.parts[owner].fanout_pins = fixture::owner_pins;
    scene.problem.constraints.soft_gaps.push_back({owner, stray, {}, fixture::owner_limit, Sense::at_most, "owner"});
    require(crowds_escape(scene.problem, scene.placement, stray, {fixture::ring_site, Turn::none, Face::bottom}),
            "a rear seat in the escape ring of a top part is refused");
    require(!crowds_escape(scene.problem, scene.placement, stray, {fixture::clear_site, Turn::none, Face::bottom}) &&
            !crowds_escape(scene.problem, scene.placement, stray, {fixture::owner_site, Turn::none, Face::bottom}),
            "rear seats under the body or beyond the ring are allowed");
    Kernel kernel(scene.problem, scene.placement);
    const AttractReport report = attract(kernel, fixture::seat_pitch, fixture::seat_reach);
    require(report.wanted == 1 && report.seated == 1 && report.to_rear == 1, "the stray part is seated on the rear");
    require(report.met_before == 0 && report.met_after == 1, "its preference is met afterwards");
    require(kernel.placement()[stray].at == fixture::owner_site && kernel.placement()[stray].face == Face::bottom,
            "the seat is directly under the owner pin");
    require(kernel.violations().empty(), "attraction keeps every hard rule");
    kernel.verify();
}

void squeeze_sinks_a_jammed_part() {
    Row row;
    row.scene.problem.footprints[row.scene.problem.parts[row.cap].footprint].flippable = true;
    Kernel kernel(row.scene.problem, row.scene.placement);
    const SqueezeReport report = squeeze(kernel, default_squeeze());
    std::size_t sunk = 0;
    for (const auto& attempt : report.attempts) sunk += attempt.kept ? attempt.sunk : 0;
    require(sunk > 0 && kernel.placement()[row.cap].face == Face::bottom, "the jammed part goes to the rear");
    require(kernel.board().outline().x1 == fixture::sunk_floor, "the edge then closes until the plug meets the wall");
    require(kernel.violations().empty() && kernel.outline_holds(), "the sunk row is legal");
    kernel.verify();
}

void squeeze_stops_at_fixed_parts() {
    Scene scene(fixture::square_side, fixture::square_side);
    scene.add("POST", block(fixture::post_half, fixture::post_half), fixture::post_site, true);
    Kernel kernel(scene.problem, scene.placement);
    const SqueezeReport report = squeeze(kernel, default_squeeze());
    require(kernel.board().outline() == fixture::post_floor, "the outline stops at the setback of a fixed part");
    require(report.after.outline() == fixture::post_floor && report.before.width == fixture::square_side,
            "the report carries both outlines");
    require(kernel.violations().empty(), "the squeezed post is legal");
}

Placement squeezed_row(Board& board) {
    Row row;
    Kernel kernel(row.scene.problem, row.scene.placement);
    const SqueezeReport report = squeeze(kernel, default_squeeze());
    require(kernel.violations().empty() && kernel.outline_holds(), "the squeezed row is legal");
    kernel.verify();
    const Box outline = kernel.board().outline();
    require(outline.y0 == 0 && outline.y1 == fixture::board_height, "a full-height wall holds north and south");
    require(outline.x0 == fixture::west_floor, "the west edge stops at the wall setback");
    require(outline.x1 == fixture::sunk_floor, "the east edge stops when the bundle is packed against the wall");
    require(kernel.placement()[row.cap].face == Face::top, "non-flippable bundle member stays on the top face");
    require(kernel.placement()[row.hole].at == fixture::hole_floor, "a corner part follows its corner");
    require(kernel.placement()[row.wall].at == fixture::wall_site, "a fixed part never moves");
    std::size_t kept = 0;
    for (const auto& attempt : report.attempts) kept += attempt.kept ? 1 : 0;
    require(kept > 0 && kept < report.attempts.size(), "the report lists kept and refused steps");
    board = kernel.board();
    return kernel.placement();
}

void squeeze_packs_a_bundle_against_a_wall() {
    Board first_board, second_board;
    const Placement first = squeezed_row(first_board), second = squeezed_row(second_board);
    require(first == second && first_board.outline() == second_board.outline(), "two squeezes agree exactly");
    Row row;
    Kernel kernel(row.scene.problem, row.scene.placement);
    const SqueezeReport best = squeeze_best(kernel, default_squeeze());
    const std::size_t patience = static_cast<std::size_t>(constants::order_patience.value);
    require(best.tried.size() > patience && best.tried.size() <= 2 * edge_count && kernel.violations().empty(),
            "the edge order search tries more orders than its patience and no more than exist");
    if (best.tried.size() < 2 * edge_count) {
        const auto idle_from = best.tried.end() - static_cast<std::ptrdiff_t>(patience);
        const double leading = *std::min_element(best.tried.begin(), idle_from);
        require(std::all_of(idle_from, best.tried.end(), [&](double area) { return area >= leading; }),
                "the edge order search stops only after its patience of orders with no smaller board");
    }
    for (const double area : best.tried)
        require(to_mm(best.after.width) * to_mm(best.after.height) <= area, "the smallest outline is kept");
    require(kernel.board().outline() == best.after.outline(), "the kernel holds the kept outline");
}

void balance_names_what_holds_a_cluster() {
    Scene scene(fixture::board_width, fixture::board_height);
    const std::size_t held = scene.add("HELD", block(fixture::cap_half, fixture::cap_half), fixture::cap_site, false, true);
    const std::size_t holder =
        scene.add("HOLDER", block(fixture::plug_half, fixture::plug_half), fixture::owner_site, false, true);
    scene.problem.parts[holder].top_only = true;
    scene.problem.constraints.face_pairs.push_back({holder, held, "pairing"});
    Kernel kernel(scene.problem, scene.placement);
    const BalanceReport report = balance_faces(kernel, fixture::seat_pitch, fixture::seat_reach, BalanceScope::anywhere);
    require(report.flipped == 0 && report.kept_on_top.size() == 1 && kernel.placement()[held].face == Face::top,
            "a part tied to the face of a top-only part stays on top");
    const std::string& why = report.kept_on_top.front().second;
    require(why.rfind("HELD:", 0) == 0 && why.find("top-only HOLDER") != std::string::npos &&
            why.find("pairing (HELD to HOLDER)") != std::string::npos,
            "the report names the part left on top, the part that holds it and the rule between them");
}

void balance_swaps_a_cluster_with_the_part_under_it() {
    Scene scene(fixture::board_width, fixture::board_height);
    scene.add("WALL", block(fixture::wall_half, fixture::wall_reach), fixture::balance_wall_site, true);
    const std::size_t owner =
        scene.add("OWNER", block(fixture::plug_half, fixture::plug_half), fixture::owner_site, false, true);
    const std::size_t under = scene.add("UNDER", block(fixture::cap_half, fixture::cap_half), fixture::owner_site, false, true);
    scene.placement[under].face = Face::bottom;
    scene.problem.constraints.pad_gaps.push_back({owner, under, {}, fixture::pad_half, Sense::at_most, "hold"});
    Kernel kernel(scene.problem, scene.placement);
    require(kernel.violations().empty(), "the stacked pair starts legal");
    const BalanceReport narrow = balance_faces(kernel, fixture::seat_pitch, fixture::seat_reach, BalanceScope::mirrored);
    require(narrow.flipped == 0 && kernel.placement() == scene.placement && narrow.kept_on_top.size() == 1 &&
            narrow.kept_on_top.front().second.find("OWNER: no mirrored seat within reach") == 0 &&
            narrow.kept_on_top.front().second.find("UNDER on the rear") != std::string::npos,
            "the mirrored-only balance leaves a stacked pair alone and names the part under it");
    const BalanceReport report = balance_faces(kernel, fixture::seat_pitch, fixture::seat_reach, BalanceScope::anywhere);
    require(report.flipped == 1 && report.parts == 1 && report.risen == 1, "the owner goes down and the part under it comes up");
    require(kernel.placement()[owner].face == Face::bottom && kernel.placement()[under].face == Face::top &&
            kernel.placement()[owner].at == kernel.placement()[under].at,
            "the pair changes faces as one and stays stacked");
    require(report.top_after < report.top_before && kernel.violations().empty(), "the top face is emptier and every rule holds");
    kernel.verify();
}

void balance_seats_a_cluster_beside_a_blocked_mirror() {
    Scene scene(fixture::board_width, fixture::board_height);
    scene.add("WALL", block(fixture::wall_half, fixture::wall_reach), fixture::balance_wall_site, true);
    const std::size_t mover =
        scene.add("MOVER", block(fixture::plug_half, fixture::plug_half), fixture::owner_site, false, true);
    const std::size_t post = scene.add("POST", block(fixture::stub_half, fixture::stub_half), fixture::owner_site, true);
    scene.placement[post].face = Face::bottom;
    Kernel kernel(scene.problem, scene.placement);
    require(kernel.violations().empty(), "the part over a fixed rear part starts legal");
    require(balance_faces(kernel, fixture::seat_pitch, fixture::seat_reach, BalanceScope::mirrored).flipped == 0 &&
            kernel.placement() == scene.placement, "the mirrored-only balance finds no seat within its reach");
    const BalanceReport report = balance_faces(kernel, fixture::seat_pitch, fixture::seat_reach, BalanceScope::anywhere);
    const Pose& seat = kernel.placement()[mover];
    require(report.flipped == 1 && report.shifted == 1 && seat.face == Face::bottom, "the part takes a rear seat beside the fixed part");
    require(squared(seat.at.x - fixture::owner_site.x) + squared(seat.at.y - fixture::owner_site.y) > squared(fixture::seat_reach),
            "the seat lies beyond the reach of the mirrored-in-place search");
    require(kernel.violations().empty(), "the shifted seat keeps every rule");
    kernel.verify();
}

void balance_exchanges_faces_with_a_stranger_underneath() {
    Scene scene(fixture::shaft_width, fixture::shaft_height);
    scene.add("ROOF", block(fixture::roof_half, fixture::roof_reach), fixture::roof_site, true);
    const std::size_t floor = scene.add("FLOOR", block(fixture::cap_half, fixture::roof_reach), fixture::roof_site, true);
    scene.placement[floor].face = Face::bottom;
    const std::size_t mover =
        scene.add("MOVER", block(fixture::roof_half, fixture::roof_half), fixture::shaft_site, false, true);
    const std::size_t stranger =
        scene.add("STRANGER", block(fixture::pad_half, fixture::strip_reach), fixture::shaft_site, false, true);
    scene.placement[stranger].face = Face::bottom;
    Kernel kernel(scene.problem, scene.placement);
    require(kernel.violations().empty(), "the shaft starts legal");
    const BalanceReport report = balance_faces(kernel, fixture::seat_pitch, fixture::seat_reach, BalanceScope::anywhere);
    require(report.flipped == 1 && report.exchanged == 1 && report.parts == 1 && report.risen == 1,
            "with no free rear seat the part changes faces with the part under it");
    require(kernel.placement()[mover].face == Face::bottom && kernel.placement()[stranger].face == Face::top,
            "the larger part ends on the rear and the smaller on top");
    require(kernel.violations().empty(), "the exchange keeps every rule");
    kernel.verify();
}

void balance_releases_a_face_bound_part_from_a_field() {
    Scene scene(fixture::board_width, fixture::board_height);
    scene.add("WALL", block(fixture::wall_half, fixture::wall_reach), fixture::balance_wall_site, true);
    const std::size_t owner =
        scene.add("OWNER", block(fixture::plug_half, fixture::plug_half), fixture::owner_site, false, true);
    const std::size_t mark = scene.add("MARK", block(fixture::cap_half, fixture::cap_half), fixture::mark_site, false, true);
    scene.problem.parts[mark].top_only = true;
    const PourRule rule{owner, {-fixture::pour_reach, -fixture::pour_reach, fixture::pour_reach, fixture::pour_reach}, 0.0, false};
    scene.problem.reserves.push_back(
        {pour_box(rule, scene.placement[owner], scene.problem.board), {owner, mark}, "pour", true, true, rule});
    Kernel kernel(scene.problem, scene.placement);
    require(kernel.violations().empty() && !kernel.movable_alone(mark), "the top-only part starts inside the field as its member");
    const BalanceReport report = balance_faces(kernel, fixture::seat_pitch, fixture::seat_reach, BalanceScope::anywhere);
    require(report.flipped == 1 && report.released == 1 && kernel.placement()[owner].face == Face::bottom,
            "the field and its owner go to the rear once the top-only part is released from it");
    require(kernel.placement()[mark] == scene.placement[mark] && kernel.movable_alone(mark),
            "the top-only part stays where it was, no longer a member of the field");
    require(kernel.reserves().front() == pour_box(rule, kernel.placement()[owner], scene.problem.board),
            "the field follows its owner to the rear");
    require(kernel.violations().empty(), "the release keeps every rule");
    kernel.verify();
    scene.problem.constraints.face_pairs.push_back({owner, mark, "pairing"});
    Kernel tied(scene.problem, scene.placement);
    const BalanceReport held = balance_faces(tied, fixture::seat_pitch, fixture::seat_reach, BalanceScope::anywhere);
    require(held.flipped == 0 && held.released == 0 && tied.placement()[owner].face == Face::top,
            "a top-only part tied by a face rule is never released and keeps its cluster on top");
}

void balance_sinks_a_part_that_may_sit_under_its_top_bound_owner() {
    Scene scene(fixture::board_width, fixture::board_height);
    scene.add("WALL", block(fixture::wall_half, fixture::wall_reach), fixture::balance_wall_site, true);
    const std::size_t owner =
        scene.add("OWNER", block(fixture::roof_half, fixture::roof_half), fixture::owner_site, false, true);
    scene.problem.parts[owner].top_only = true;
    const std::size_t guest = scene.add("GUEST", block(fixture::cap_half, fixture::cap_half), fixture::beside_site, false, true);
    scene.problem.constraints.face_pairs.push_back({owner, guest, "under", true});
    Kernel kernel(scene.problem, scene.placement);
    require(kernel.violations().empty(), "the guest starts legal beside its owner");
    const BalanceReport report = balance_faces(kernel, fixture::seat_pitch, fixture::seat_reach, BalanceScope::anywhere);
    const Pose& seat = kernel.placement()[guest];
    require(report.flipped == 1 && seat.face == Face::bottom && kernel.placement()[owner].face == Face::top,
            "the guest goes to the rear while its top-only owner stays");
    require(overlaps(gate_at(scene.problem, guest, seat), gate_at(scene.problem, owner, kernel.placement()[owner])),
            "its rear seat lies under the owner, as the rule between them allows");
    require(kernel.violations().empty(), "the seat under the owner keeps every rule");
    scene.problem.constraints.face_pairs.back().or_under = false;
    Kernel strict(scene.problem, scene.placement);
    const BalanceReport held = balance_faces(strict, fixture::seat_pitch, fixture::seat_reach, BalanceScope::anywhere);
    require(held.flipped == 0 && strict.placement()[guest].face == Face::top && held.kept_on_top.size() == 1,
            "without that allowance the guest stays on its owner's face");
}

void squeeze_best_workers_bit_exact_and_capped() {
    Row first_row, parallel_row;
    Kernel serial_kernel(first_row.scene.problem, first_row.scene.placement);
    Kernel parallel_kernel(parallel_row.scene.problem, parallel_row.scene.placement);
    SqueezeOptions serial_opts = default_squeeze();
    serial_opts.workers = 1;
    SqueezeOptions parallel_opts = default_squeeze();
    parallel_opts.workers = fixture::worker_count;
    const SqueezeReport serial_report = squeeze_best(serial_kernel, serial_opts);
    const SqueezeReport parallel_report = squeeze_best(parallel_kernel, parallel_opts);
    const std::size_t patience = static_cast<std::size_t>(constants::order_patience.value);
    require(serial_report.after.outline() == parallel_report.after.outline(),
            "squeeze_best workers=1 and workers=4 agree on final outline");
    require(serial_kernel.placement() == parallel_kernel.placement(),
            "squeeze_best workers=1 and workers=4 agree bit-exactly on placement");
    require(serial_report.tried == parallel_report.tried,
            "squeeze_best workers=1 and workers=4 evaluate the exact same order sequence");
    require(parallel_report.tried.size() <= 2 * edge_count && parallel_report.tried.size() >= patience + 1,
            "squeeze_best respects order_patience batch cap");
}

void search_choice_workers_propagates_cleanly() {
    SearchChoice defaults;
    require(defaults.workers == 0, "SearchChoice::workers defaults to 0");
    Row serial_row, parallel_row;
    SearchChoice one_worker = defaults;
    one_worker.workers = 1;
    SearchChoice four_workers = defaults;
    four_workers.workers = fixture::worker_count;
    const LaidProblem laid_one = lay_problem(serial_row.scene.problem, serial_row.scene.placement, LayFlags{}, one_worker);
    const LaidProblem laid_four =
        lay_problem(parallel_row.scene.problem, parallel_row.scene.placement, LayFlags{}, four_workers);
    require(laid_one.board.outline() == laid_four.board.outline() && laid_one.placement == laid_four.placement,
            "lay_problem with SearchChoice::workers=1 matches SearchChoice::workers=4");
}

void repair_start_recovers_opposite_face_path_hold() {
    Scene scene(fixture::board_width, fixture::board_height);
    const std::size_t reg = scene.add("U1", block(fixture::plug_half, fixture::plug_half), fixture::owner_site, true, false);
    const std::size_t ind = scene.add("L1", block(fixture::cap_half, fixture::cap_half), fixture::owner_site, false, true);
    scene.problem.parts[reg].part_class = schgen::PartClass::integrated_circuit;
    scene.problem.parts[reg].top_only = true;
    scene.problem.parts[ind].part_class = schgen::PartClass::inductor;
    scene.placement[ind].face = Face::bottom;
    PadGap soft{reg, ind, {0}, fixture::path_reach, Sense::at_most, "heavy-current path from U1 to L1", true, false,
                fixture::path_reach, true, false, false, true, {0}};
    scene.problem.constraints.soft_gaps.push_back(soft);
    PadGap frozen_hold{reg, ind, {0}, fixture::tight_path_hold, Sense::at_most, "heavy-current path from U1 to L1",
                       true, true, fixture::tight_path_hold, true, false, false, true, {0}};
    scene.problem.constraints.pad_gaps.push_back(frozen_hold);
    Kernel kernel(scene.problem, scene.placement);
    require(kernel.violations().empty(), "opposite-face frozen path hold starts legal");
    require(start_debt(kernel) > 0, "opposite-face heavy-current path starts in debt");
    StageResult result;
    repair_start(kernel, default_squeeze(), result, [](bool) {});
    require(kernel.placement()[ind].face == Face::top,
            "repair_start relaxes the frozen opposite-face path hold and moves L1 to U1's face");
    require(start_debt(kernel) == 0 && kernel.violations().empty(),
            "repair_start clears path debt with zero kernel violations");
    kernel.verify();
}

void attract_prefers_same_face_for_non_module_and_bottom_under_module() {
    {
        Scene scene(fixture::board_width, fixture::board_height);
        const std::size_t ic = scene.add("U1", block(fixture::plug_half, fixture::plug_half), fixture::owner_site, true, false);
        const std::size_t cap = scene.add("C1", block(fixture::cap_half, fixture::cap_half), fixture::stray_site, false, true);
        scene.problem.parts[ic].part_class = schgen::PartClass::integrated_circuit;
        scene.problem.parts[cap].part_class = schgen::PartClass::capacitor;
        scene.problem.parts[cap].height = fixture::low_height;
        scene.problem.constraints.soft_gaps.push_back({ic, cap, {}, fixture::owner_limit, Sense::at_most, "bypass"});
        Kernel kernel(scene.problem, scene.placement);
        require(opposite_active_hits(kernel, cap, {fixture::owner_site, Turn::none, Face::bottom}) == 1,
                "opposite_active_hits flags passive overlap opposite a non-module IC");
        const AttractReport report = attract(kernel, fixture::seat_pitch, fixture::seat_reach);
        require(report.met_after == 1 && kernel.violations().empty(), "attract seats bypass cap near non-module IC");
        require(kernel.placement()[cap].face == Face::top,
                "attract prefers same-face placement for a low-profile cap owned by a non-module IC");
        require(opposite_active_hits(kernel, cap, kernel.placement()[cap]) == 0,
                "same-face seated cap incurs zero opposite-active hits");
    }
    {
        Scene scene(fixture::board_width, fixture::board_height);
        const std::size_t mod =
            scene.add("J1", block(fixture::plug_half, fixture::plug_half), fixture::owner_site, true, false);
        const std::size_t cap = scene.add("C1", block(fixture::cap_half, fixture::cap_half), fixture::stray_site, false, true);
        scene.problem.parts[mod].module = true;
        scene.problem.parts[mod].part_class = schgen::PartClass::module_connector;
        scene.problem.parts[cap].part_class = schgen::PartClass::capacitor;
        scene.problem.parts[cap].height = fixture::low_height;
        scene.problem.constraints.soft_gaps.push_back({mod, cap, {}, fixture::owner_limit, Sense::at_most, "bypass"});
        Kernel kernel(scene.problem, scene.placement);
        require(opposite_active_hits(kernel, cap, {fixture::owner_site, Turn::none, Face::bottom}) == 0,
                "opposite_active_hits exempts module connectors");
        const AttractReport report = attract(kernel, fixture::seat_pitch, fixture::seat_reach);
        require(report.met_after == 1 && kernel.violations().empty(), "attract seats bypass cap under module connector");
        require(kernel.placement()[cap].face == Face::bottom && kernel.placement()[cap].at == fixture::owner_site,
                "attract prefers bottom-face placement directly under a module connector");
    }
}

void steps_aside_and_attract_never_rear_evict_field_source_or_path_part() {
    {
        Scene scene(fixture::board_width, fixture::board_height);
        const std::size_t mover = scene.add("M1", block(fixture::cap_half, fixture::cap_half), fixture::owner_site, false, true);
        Kernel kernel(scene.problem, scene.placement);
        const std::vector<Point> offsets = seat_ring(fixture::seat_pitch, fixture::seat_reach, {0, 0});
        require(steps_aside(kernel, mover, offsets), "steps_aside moves an unconstrained part");
        require(kernel.placement()[mover].face == Face::top && kernel.placement()[mover].at != fixture::owner_site,
                "steps_aside exhausts same-face shifts before flipping to the rear face");
    }
    {
        Scene scene(fixture::tight_box_w, fixture::tight_box_h);
        const std::size_t reg = scene.add("U1", block(fixture::cap_half, fixture::cap_half), fixture::tight_reg_site, true, false);
        const std::size_t wall = scene.add("W1", block(fixture::tight_wall_half_x, fixture::plug_half), fixture::tight_wall_site, true, false);
        const std::size_t ind = scene.add("L1", block(fixture::plug_half, fixture::plug_half), fixture::tight_ind_site, false, true);
        const std::size_t guest = scene.add("G1", block(fixture::cap_half, fixture::cap_half), fixture::tight_ind_site, true, false);
        (void)wall;
        (void)guest;
        scene.problem.parts[ind].field_source = true;
        scene.problem.parts[ind].part_class = schgen::PartClass::inductor;
        const std::vector<Point> offsets = seat_ring(fixture::seat_pitch, fixture::seat_reach, {0, 0});
        {
            Kernel unconstrained(scene.problem, scene.placement);
            require(steps_aside(unconstrained, ind, offsets),
                    "without a strict face/path tie, a fully boxed-in part falls back to the opposite face");
            require(unconstrained.placement()[ind].face == Face::bottom,
                    "fallback lands on the rear face after exhausting same-face moves");
        }
        scene.problem.constraints.soft_gaps.push_back(
            {reg, ind, {0}, fixture::path_reach, Sense::at_most, "path", true, false, fixture::path_reach, true, false, false, true, {0}});
        Kernel tied(scene.problem, scene.placement);
        require(!steps_aside(tied, ind, offsets),
                "steps_aside refuses to flip a path-tied part onto the rear face when same-face moves are blocked");
        require(tied.placement()[ind].face == Face::top, "blocked path part stays on top");
    }
    {
        Scene scene(fixture::board_width, fixture::board_height);
        const std::size_t reg = scene.add("U1", block(fixture::plug_half, fixture::plug_half), fixture::owner_site, true, false);
        const std::size_t ind = scene.add("L1", block(fixture::cap_half, fixture::cap_half), fixture::ring_site, false, true);
        const std::size_t cap = scene.add("C1", block(fixture::cap_half, fixture::cap_half), fixture::stray_site, false, true);
        scene.problem.parts[reg].part_class = schgen::PartClass::integrated_circuit;
        scene.problem.parts[ind].part_class = schgen::PartClass::inductor;
        scene.problem.parts[ind].field_source = true;
        scene.problem.parts[ind].fanout_pins = 2;
        scene.problem.parts[cap].part_class = schgen::PartClass::capacitor;
        scene.problem.parts[cap].fanout_pins = 2;
        scene.problem.constraints.soft_gaps.push_back(
            {reg, ind, {0}, fixture::path_reach, Sense::at_most, "path", true, false, fixture::path_reach, true, false, false, true, {0}});
        scene.problem.constraints.soft_gaps.push_back(
            {reg, cap, {0}, fixture::owner_limit, Sense::at_most, "bypass", true, false, fixture::owner_limit, true, false, false, false, {0}});
        scene.add("N_WALL", block(fixture::barrier_half_long, fixture::barrier_half_short), fixture::wall_north_site, true);
        scene.add("S_WALL", block(fixture::barrier_half_long, fixture::barrier_half_short), fixture::wall_south_site, true);
        scene.add("W_WALL", block(fixture::barrier_half_short, fixture::barrier_side_half), fixture::wall_west_site, true);
        scene.add("E_WALL", block(fixture::barrier_half_short, fixture::barrier_side_half), fixture::wall_east_site, true);
        Kernel kernel(scene.problem, scene.placement);
        require(kernel.violations().empty(), "inductor enclosure starts legal");
        attract(kernel, fixture::seat_pitch, fixture::narrow_reach);
        require(kernel.placement()[ind].face == Face::top && kernel.placement()[ind].at == fixture::ring_site,
                "attract never rear-evicts or displaces a field_source / path inductor");
        require(kernel.violations().empty(), "board stays legal after attract");
        kernel.verify();
    }
}

void layout_json_preserves_thermal_hot() {
    Scene scene(fixture::board_width, fixture::board_height);
    const std::size_t hot = scene.add("U1", block(fixture::plug_half, fixture::plug_half), fixture::owner_site, false, true);
    const std::size_t cool = scene.add("C1", block(fixture::cap_half, fixture::cap_half), fixture::stray_site, false, true);
    scene.problem.parts[hot].thermal_hot = true;
    scene.problem.parts[cool].thermal_hot = false;
    const std::string encoded = document_json(scene.problem, scene.placement);
    const schgen::JsonNode parsed = schgen::parse_json_text(encoded);
    const Document decoded = read_document(parsed);
    require(decoded.problem.parts.size() == 2, "decoded document keeps both parts");
    require(decoded.problem.parts[hot].thermal_hot, "layout_json round-trip preserves thermal_hot=true");
    require(!decoded.problem.parts[cool].thermal_hot, "layout_json round-trip preserves thermal_hot=false");
}

void construct_owned_topk_seats_optimal_cluster() {
    Scene scene(fixture::board_width, fixture::board_height);
    const std::size_t ic = scene.add("U1", block(fixture::plug_half, fixture::plug_half), fixture::owner_site, true, false);
    const std::size_t ind = scene.add("L1", block(fixture::cap_half, fixture::cap_half), fixture::ring_site, true, false);
    const std::size_t c1 = scene.add("C1", block(fixture::cap_half, fixture::cap_half), fixture::stray_site, false, true);
    const std::size_t c2 = scene.add("C2", block(fixture::cap_half, fixture::cap_half), fixture::cap_near_north, false, true);
    const std::size_t c3 = scene.add("C3", block(fixture::cap_half, fixture::cap_half), fixture::cap_near_south, false, true);
    scene.problem.parts[ic].part_class = schgen::PartClass::integrated_circuit;
    scene.problem.parts[ind].part_class = schgen::PartClass::inductor;
    scene.problem.parts[ind].field_source = true;
    for (const std::size_t cap : {c1, c2, c3}) {
        scene.problem.parts[cap].part_class = schgen::PartClass::capacitor;
        scene.problem.parts[cap].height = fixture::low_height;
    }
    scene.problem.ownership.resize(scene.problem.parts.size());
    for (const std::size_t cap : {c1, c2, c3}) {
        scene.problem.ownership[cap] = {Tie::contract, ic};
        scene.problem.constraints.soft_gaps.push_back(
            {ic, cap, {0}, fixture::owner_limit, Sense::at_most, "bypass", true, false, fixture::owner_limit, true, false, false, false, {0}});
    }
    scene.problem.constraints.pad_gaps.push_back({c1, c2, {0}, fixture::construct_test_reach, Sense::at_most, "tie", false, false, 0, false, false, false, false, {0}});
    Kernel kernel(scene.problem, scene.placement);
    const ConstructReport report = construct_owned(kernel, fixture::seat_pitch, fixture::construct_test_reach, false);
    require(report.taken == 3 && report.seated == 3 && report.unseated.empty(),
            "construct_owned seats all three owned capacitors cleanly");
    require(kernel.violations().empty(), "construct_owned produces a legal placement");
    for (const std::size_t cap : {c1, c2, c3}) {
        require(kernel.placement()[cap].face == Face::top, "same_face owned capacitors stay on owner's face");
        require(squared_pad_gap(scene.problem, scene.problem.constraints.soft_gaps[cap - c1],
                                kernel.placement()[ic], kernel.placement()[cap]) <= squared(fixture::owner_limit),
                "each owned capacitor lands within its optimal pad-gap reach");
    }
    kernel.verify();
}

void repair_start_flips_owner_tree_for_split_path() {
    Scene scene(fixture::board_width, fixture::board_height);
    const std::size_t reg = scene.add("U1", block(fixture::plug_half, fixture::plug_half), fixture::owner_site, false, true);
    const std::size_t ind = scene.add("L1", block(fixture::cap_half, fixture::cap_half), fixture::ring_site, true, false);
    const std::size_t cap = scene.add("C1", block(fixture::cap_half, fixture::cap_half), fixture::cap_near_west, false, true);
    scene.problem.parts[reg].part_class = schgen::PartClass::integrated_circuit;
    scene.problem.parts[ind].part_class = schgen::PartClass::inductor;
    scene.problem.parts[ind].field_source = true;
    scene.problem.parts[cap].part_class = schgen::PartClass::capacitor;
    scene.placement[ind].face = Face::bottom;
    scene.problem.ownership.resize(scene.problem.parts.size());
    scene.problem.ownership[cap] = {Tie::contract, reg};
    scene.problem.constraints.soft_gaps.push_back(
        {reg, ind, {0}, fixture::path_reach, Sense::at_most, "path", true, false, fixture::path_reach, true, false, false, true, {0}});
    scene.problem.constraints.soft_gaps.push_back(
        {reg, cap, {0}, fixture::owner_limit, Sense::at_most, "bypass", true, false, fixture::owner_limit, true, false, false, false, {0}});
    Kernel kernel(scene.problem, scene.placement);
    require(kernel.violations().empty(), "split-face path tree starts legal");
    require(start_debt(kernel) > 0, "split-face path starts in debt");
    StageResult result;
    repair_start(kernel, default_squeeze(), result, [](bool) {});
    require(kernel.placement()[reg].face == Face::bottom && kernel.placement()[cap].face == Face::bottom,
            "repair_start flips owner root and owned tree onto the fixed path member's face");
    require(start_debt(kernel) == 0 && kernel.violations().empty(),
            "repair_start clears split-face path debt with zero violations");
    kernel.verify();
}

void protected_heavy_links_survive_exile_and_lay_problem_tight() {
    Scene scene(fixture::square_side, fixture::board_height);
    const auto pad_block = [&](Nm half_x, Nm half_y) {
        Variant var;
        var.gate_box = {-half_x, -half_y, half_x, half_y};
        var.body_box = var.gate_box;
        var.court_boxes.push_back(var.gate_box);
        const Box sw_box{-half_x, -fixture::pad_half, -half_x / 2, fixture::pad_half};
        const Box out_box{half_x / 2, -fixture::pad_half, half_x, fixture::pad_half};
        var.pads.push_back({"1", {-half_x / 2, 0}, sw_box, false, 0});
        var.pads.push_back({"2", {half_x / 2, 0}, out_box, false, 0});
        var.pad_hull = united(sw_box, out_box);
        index_names(var);
        return var;
    };
    const Nm conn_x = fixture::pad_half + fixture::pad_half;
    const std::size_t conn = scene.add("J1", block(fixture::cap_half, fixture::cap_half), {conn_x, fixture::owner_site.y}, true, false);
    scene.problem.parts[conn].connector = true;
    scene.problem.parts[conn].part_class = schgen::PartClass::connector;
    scene.problem.parts[conn].edge = EdgeRule{{-1, 0}, {-1, 0}, 0, fixture::cap_half};
    const std::size_t fuse = scene.add("F1", pad_block(fixture::cap_half, fixture::cap_half), fixture::shy_site, false, true);
    scene.problem.parts[fuse].part_class = schgen::PartClass::fuse;
    const std::size_t diode = scene.add("D1", block(fixture::cap_half, fixture::cap_half), {fixture::wall_east_site.x, fixture::wall_north_site.y + fixture::unit}, false, true);
    scene.problem.parts[diode].group = "sub";
    const std::size_t buck = scene.add("U1", pad_block(fixture::plug_half, fixture::plug_half), fixture::wall_east_site, false, true);
    scene.problem.parts[buck].group = "sub";
    scene.problem.parts[buck].part_class = schgen::PartClass::integrated_circuit;
    const std::size_t ind = scene.add("L1", pad_block(fixture::plug_half, fixture::cap_half), {fixture::cap_site.x - fixture::unit, fixture::wall_east_site.y}, false, true);
    scene.problem.parts[ind].group = "sub";
    scene.problem.parts[ind].part_class = schgen::PartClass::inductor;
    scene.problem.parts[ind].field_source = true;
    scene.placement[ind].turn = Turn::half;
    for (const Point at : {Point{fixture::cap_site.x - fixture::plug_half, fixture::wall_north_site.y + fixture::unit},
                           Point{fixture::cap_site.x + fixture::unit, fixture::wall_north_site.y + fixture::unit}}) {
        const std::size_t bystander = scene.add("R", block(fixture::cap_half, fixture::cap_half), at, false, true);
        scene.problem.parts[bystander].group = "sub";
        scene.problem.parts[bystander].part_class = schgen::PartClass::resistor;
    }
    scene.problem.rules.dispersion_limit = fixture::pour_reach;
    scene.problem.rules.dispersion_floor = fixture::owner_pins;
    scene.problem.reserves.push_back(
        {Box{fixture::wall_east_site.x - fixture::plug_half, fixture::wall_east_site.y - fixture::plug_half,
             fixture::wall_east_site.x + fixture::plug_half, fixture::wall_east_site.y + fixture::plug_half},
         {buck},
         "buck pour",
         true,
         true,
         PourRule{buck, {-1.0, -1.0, 1.0, 1.0}, 0.0, false}});
    const std::size_t vin = scene.problem.nets.size();
    scene.problem.nets.push_back({"VIN", Category::power, fixture::copper_clearance, {}});
    const std::size_t node = scene.problem.nets.size();
    scene.problem.nets.push_back({"VBUS", Category::power, fixture::copper_clearance, {}});
    const std::size_t sw = scene.problem.nets.size();
    scene.problem.nets.push_back({"SW", Category::power, fixture::copper_clearance, {}});
    const std::size_t vout = scene.problem.nets.size();
    scene.problem.nets.push_back({"VOUT", Category::power, fixture::copper_clearance, {}});
    const auto wire = [&](std::size_t part, std::size_t pad, std::size_t net) {
        scene.problem.parts[part].pad_nets[pad] = static_cast<int>(net);
        scene.problem.nets[net].pins.push_back({part, pad});
    };
    wire(conn, 0, vin);
    wire(fuse, 0, vin);
    wire(fuse, 1, node);
    wire(diode, 0, node);
    wire(buck, 0, node);
    wire(buck, 1, sw);
    wire(ind, 0, sw);
    wire(ind, 1, vout);
    const Nm heavy_track = 2 * fixture::unit;
    const auto add_path = [&](std::size_t anchor, std::size_t member, const std::vector<std::size_t>& anchor_names, Nm track) {
        PadGap soft{anchor, member, anchor_names, fixture::path_reach, Sense::at_most, "path", true, false, fixture::path_reach, false, false, false, true, {0}};
        soft.track = track;
        soft.same_face = !face_neutral(scene.problem, anchor) && !face_neutral(scene.problem, member);
        PadGap hard{anchor, member, anchor_names, fixture::strip_reach + fixture::wall_reach, Sense::at_most, "path", true, true, fixture::path_reach, false, false, false, true, {0}};
        hard.track = track;
        scene.problem.constraints.soft_gaps.push_back(soft);
        scene.problem.constraints.pad_gaps.push_back(hard);
    };
    add_path(conn, fuse, {0}, heavy_track);
    add_path(fuse, diode, {1}, fixture::cap_half);
    add_path(diode, buck, {0}, fixture::cap_half);
    add_path(buck, ind, {1}, heavy_track);
    scene.problem.constraints.soft_gaps.back().member_names = {};
    scene.problem.constraints.pad_gaps.back().member_names = {};
    const LaidProblem laid = lay_problem(scene.problem, scene.placement, LayFlags{});
    require(pad_gap_length(laid.held, laid.held.constraints.soft_gaps.front(), laid.placement) <= fixture::path_reach,
            "lay_problem holds the >=4A connector-to-fuse link tight beside its connector");
    bool kept_buck_link = false;
    for (const PadGap& rule : laid.held.constraints.soft_gaps) {
        if (!rule.path || rule.anchor != buck || rule.member != ind) continue;
        kept_buck_link = true;
        require(pad_gap_length(laid.held, rule, laid.placement) <= fixture::path_reach,
                "lay_problem preserves and holds the buck IC-to-inductor SW link even when subsystem is exiled");
    }
    require(kept_buck_link, "buck IC-to-inductor SW link was not cut across subsystem exile");
    const auto pad_mid = [&](std::size_t part, std::size_t pad) {
        const Pose& pose = laid.placement[part];
        const Box box = placed(laid.held.footprints[laid.held.parts[part].footprint].on(pose.face).pads[pad].box, pose.at, pose.turn);
        return Point{(box.x0 + box.x1) / 2, (box.y0 + box.y1) / 2};
    };
    const auto sq_dist = [](Point a, Point b) {
        const double dx = static_cast<double>(a.x - b.x);
        const double dy = static_cast<double>(a.y - b.y);
        return dx * dx + dy * dy;
    };
    require(sq_dist(pad_mid(ind, 0), pad_mid(buck, 1)) < sq_dist(pad_mid(ind, 1), pad_mid(buck, 1)),
            "laid inductor SW pad faces buck IC SW pad rather than opposite pad");
}

}

int main() {
    try {
        bundles_follow_their_rules();
        reserved_fields_travel();
        probes_name_movable_blockers();
        corner_parts_snap_to_their_grid();
        squeeze_first_repairs_its_start();
        attraction_seats_a_part_under_its_owner();
        squeeze_sinks_a_jammed_part();
        squeeze_stops_at_fixed_parts();
        squeeze_packs_a_bundle_against_a_wall();
        balance_names_what_holds_a_cluster();
        balance_swaps_a_cluster_with_the_part_under_it();
        balance_seats_a_cluster_beside_a_blocked_mirror();
        balance_exchanges_faces_with_a_stranger_underneath();
        balance_releases_a_face_bound_part_from_a_field();
        balance_sinks_a_part_that_may_sit_under_its_top_bound_owner();
        squeeze_best_workers_bit_exact_and_capped();
        search_choice_workers_propagates_cleanly();
        repair_start_recovers_opposite_face_path_hold();
        attract_prefers_same_face_for_non_module_and_bottom_under_module();
        steps_aside_and_attract_never_rear_evict_field_source_or_path_part();
        layout_json_preserves_thermal_hot();
        construct_owned_topk_seats_optimal_cluster();
        repair_start_flips_owner_tree_for_split_path();
        protected_heavy_links_survive_exile_and_lay_problem_tight();
        std::cout << "layout squeeze contracts ok\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << "\n";
        return 1;
    }
}
