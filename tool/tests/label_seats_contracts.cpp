#include "schgen/label_seats.hpp"

#include "schgen/emit.hpp"
#include "schgen/pcb_checks.hpp"
#include "schgen/pcb_scan.hpp"
#include "schgen/run_config.hpp"
#include "schgen/sexpr.hpp"
#include "../src/pcb/pcb_emit_internal.hpp"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>

namespace {
schgen::PcbEmitPolicy fixture_policy() {
    auto policy = schgen::default_pcb_emit_policy();
    policy.board_stem = "Fixture_Board";
    return policy;
}

using namespace schgen;
using namespace schgen::labels;
using layout::Box;
using layout::Face;
using layout::Nm;
using layout::Point;

namespace expected {
constexpr double board_origin = 25, wide_board = 40, part_x = 45, part_y = 45;
constexpr double tight_width = 3.4, tight_height = 2.0, tight_x = 26.7, tight_y = 26.0;
constexpr Box chip_court{-1500000, -800000, 1500000, 800000};
constexpr Box chip_pad{-450000, -475000, 450000, 475000};
constexpr Nm chip_pad_offset = 800000;
constexpr double row_pitch = 3.2, row_start = 31;
constexpr std::size_t row_parts = 8;
constexpr double post_x = 45, post_y = 43.25;
constexpr Box post_pad{-1000000, -1000000, 1000000, 1000000};
constexpr double quarter = 90, half = 180;
constexpr double via_size = 0.6, via_drill = 0.3;
constexpr double text_default = 1;
constexpr Nm centre_tolerance = 1;
}

const char* chip_text = R"((footprint "fixture:chip" (layer "F.Cu")
  (property "Reference" "REF**" (at 0 -1.6 0) (layer "F.SilkS") (effects (font (size 1 1) (thickness 0.15))))
  (property "Value" "chip" (at 0 1.6 0) (layer "F.Fab") (effects (font (size 1 1) (thickness 0.15))))
  (fp_rect (start -1.5 -0.8) (end 1.5 0.8) (stroke (width 0.05) (type solid)) (fill none) (layer "F.CrtYd"))
  (pad "1" smd rect (at -0.8 0) (size 0.9 0.95) (layers "F.Cu" "F.Paste" "F.Mask"))
  (pad "2" smd rect (at 0.8 0) (size 0.9 0.95) (layers "F.Cu" "F.Paste" "F.Mask"))))";

const char* post_text = R"((footprint "fixture:post" (layer "F.Cu")
  (property "Reference" "REF**" (at 0 -2 0) (layer "F.SilkS") (effects (font (size 1 1) (thickness 0.15))))
  (property "Value" "post" (at 0 2 0) (layer "F.Fab") (effects (font (size 1 1) (thickness 0.15))))
  (fp_rect (start -1.2 -1.2) (end 1.2 1.2) (stroke (width 0.05) (type solid)) (fill none) (layer "F.CrtYd"))
  (pad "1" thru_hole circle (at 0 0) (size 2 2) (drill 1) (layers "*.Cu" "*.Mask"))))";

const char* bare_text = R"((footprint "fixture:bare" (layer "F.Cu")
  (property "Reference" "REF**" (at 0 -1.6 0) (layer "F.Fab") (effects (font (size 1 1) (thickness 0.15))))
  (fp_rect (start -1.5 -0.8) (end 1.5 0.8) (stroke (width 0.05) (type solid)) (fill none) (layer "F.CrtYd"))
  (pad "1" smd rect (at 0 0) (size 0.9 0.95) (layers "F.Cu" "F.Paste" "F.Mask"))))";

const char* overhang_text = R"((footprint "fixture:overhang" (layer "F.Cu")
  (property "Reference" "REF**" (at 0 -1.6 0) (layer "F.SilkS") (effects (font (size 1 1) (thickness 0.15))))
  (property "Value" "overhang" (at 0 1.6 0) (layer "F.Fab") (effects (font (size 1 1) (thickness 0.15))))
  (fp_rect (start -1.5 -0.8) (end 1.5 0.8) (stroke (width 0.05) (type solid)) (fill none) (layer "F.CrtYd"))
  (fp_rect (start -2.0 -1.4) (end 2.0 1.4) (stroke (width 0.1) (type solid)) (fill none) (layer "F.Fab"))
  (pad "1" smd rect (at -0.8 0) (size 0.9 0.95) (layers "F.Cu" "F.Paste" "F.Mask"))
  (pad "2" smd rect (at 0.8 0) (size 0.9 0.95) (layers "F.Cu" "F.Paste" "F.Mask"))))";

const char* big_ic_text = R"((footprint "fixture:big_ic" (layer "F.Cu")
  (property "Reference" "REF**" (at 0 -11 0) (layer "F.SilkS") (effects (font (size 1 1) (thickness 0.15))))
  (property "Value" "big_ic" (at 0 11 0) (layer "F.Fab") (effects (font (size 1 1) (thickness 0.15))))
  (fp_rect (start -10 -10) (end 10 10) (stroke (width 0.05) (type solid)) (fill none) (layer "F.CrtYd"))
  (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu" "F.Paste" "F.Mask"))))";

const char* mid_ic_text = R"((footprint "fixture:mid_ic" (layer "F.Cu")
  (property "Reference" "REF**" (at 0 -6 0) (layer "F.SilkS") (effects (font (size 1 1) (thickness 0.15))))
  (property "Value" "mid_ic" (at 0 6 0) (layer "F.Fab") (effects (font (size 1 1) (thickness 0.15))))
  (fp_rect (start -5 -5) (end 5 5) (stroke (width 0.05) (type solid)) (fill none) (layer "F.CrtYd"))
  (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu" "F.Paste" "F.Mask"))))";

const char* mating_conn_text = R"((footprint "fixture:mating_conn" (layer "F.Cu")
  (property "Reference" "REF**" (at 0 -4.5 0) (layer "F.SilkS") (effects (font (size 1 1) (thickness 0.15))))
  (property "Value" "mating_conn" (at 0 4.5 0) (layer "F.Fab") (effects (font (size 1 1) (thickness 0.15))))
  (fp_rect (start -4.5 -3.5) (end 4.5 11.5) (stroke (width 0.05) (type solid)) (fill none) (layer "F.CrtYd"))
  (fp_rect (start -4.5 -3.5) (end 4.5 3.5) (stroke (width 0.1) (type solid)) (fill none) (layer "F.Fab"))
  (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu" "F.Paste" "F.Mask"))))";

const char* overhang_conn_text = R"((footprint "fixture:overhang_conn" (layer "F.Cu")
  (property "Reference" "REF**" (at 0 -2.5 0) (layer "F.SilkS") (effects (font (size 1 1) (thickness 0.15))))
  (property "Value" "overhang_conn" (at 0 2.5 0) (layer "F.Fab") (effects (font (size 1 1) (thickness 0.15))))
  (fp_rect (start -2.0 -1.5) (end 2.0 3.8) (stroke (width 0.05) (type solid)) (fill none) (layer "F.CrtYd"))
  (fp_rect (start -2.0 -1.5) (end 2.0 1.5) (stroke (width 0.1) (type solid)) (fill none) (layer "F.Fab"))
  (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu" "F.Paste" "F.Mask"))))";

void require(bool condition, const std::string& what) {
    if (!condition) throw std::runtime_error("label seat contract failed: " + what);
}

PcbModel board(double width, double height) {
    PcbModel model;
    model.origin_x = expected::board_origin;
    model.origin_y = expected::board_origin;
    model.board_w = width;
    model.board_h = height;
    return model;
}

void add(PcbModel& model, const std::string& reference, const char* text, const std::string& name, double x, double y,
         double rotation, const std::string& side) {
    PcbFootprintInst part;
    part.ref = reference;
    part.value = name;
    part.footprint = name;
    part.side = side;
    part.x = x;
    part.y = y;
    part.rotation = rotation;
    part.mod = pcb_check_footprint(name, text);
    model.insts.push_back(std::move(part));
}

Box court_of(const PcbCheckInstance& part, Box local) {
    return layout::placed(local, {layout::to_nm(part.x), layout::to_nm(part.y)}, layout::turn_of(part.rotation));
}

std::vector<Box> chip_pads(const PcbCheckInstance& part) {
    std::vector<Box> pads;
    for (const Nm offset : {-expected::chip_pad_offset, expected::chip_pad_offset})
        pads.push_back(court_of(part, layout::shifted(expected::chip_pad, Point{offset, 0})));
    return pads;
}

void a_free_part_is_labelled_beside_itself() {
    PcbModel model = board(expected::wide_board, expected::wide_board);
    add(model, "R1", chip_text, "fixture:chip", expected::part_x, expected::part_y, 0, "top");
    const LabelSeating seating = seat_labels(model, fixture_policy());
    const LabelSeat& seat = seating.seats.front();
    const Box court = court_of(model.insts.front(), expected::chip_court);
    require(seating.seats.size() == 1 && seat.reference == "R1" && seat.seat == Seat::beside, "a free part is seated beside");
    require(!seat.upright && seat.height == constants::label_height.value, "the first seat is flat at the preferred height");
    require(seat.box.y1 == court.y0 && seat.centre.x == (court.x0 + court.x1) / 2, "the first seat is centred above the part");
    require(!layout::overlaps(seat.box, court), "a label stays off its own part");
    require(seat.box == layout::shifted(label_extent("R1", seat.height, false), seat.centre), "the seat claims its own extent");
    require(seating.on(Face::top).beside == 1 && seating.on(Face::top).hidden == 0 && seating.on(Face::bottom).beside == 0,
            "the face tally counts the seat");
    require(seating.report.find("1 seated beside their part") != std::string::npos, "the report counts the seat");
}

void a_part_with_no_room_is_hidden_and_reported() {
    PcbModel model = board(expected::tight_width, expected::tight_height);
    add(model, "R1", chip_text, "fixture:chip", expected::tight_x, expected::tight_y, 0, "top");
    add(model, "R2", bare_text, "fixture:bare", expected::tight_x, expected::tight_y, 0, "bottom");
    const LabelSeating seating = seat_labels(model, fixture_policy());
    const LabelSeat& crowded = seating.seats[0];
    const LabelSeat& silent = seating.seats[1];
    require(crowded.seat == Seat::hidden && crowded.reason.find("off the board") != std::string::npos,
            "a part with no room has its label hidden with the reason");
    require(silent.seat == Seat::hidden && silent.reason.find("no reference on the silk layer") != std::string::npos,
            "a footprint without a silk reference is hidden with the reason");
    require(seating.on(Face::top).hidden == 1 && seating.on(Face::bottom).hidden == 1, "hidden labels are tallied per face");
    require(seating.report.find("hidden R1 (top)") != std::string::npos &&
                seating.report.find("hidden R2 (bottom)") != std::string::npos,
            "the report lists every hidden label");
    const PcbEmissionResult emitted = render_pcb(model, fixture_policy(), nullptr, &seating);
    require(collect_refdes_props(emitted.document, expected::text_default).empty(), "hidden labels are hidden on the silk");
}

void a_label_never_covers_a_pad_or_a_drill() {
    PcbModel model = board(expected::wide_board, expected::wide_board);
    add(model, "R1", chip_text, "fixture:chip", expected::part_x, expected::part_y, 0, "top");
    add(model, "J1", post_text, "fixture:post", expected::post_x, expected::post_y, 0, "bottom");
    const LabelSeating seating = seat_labels(model, fixture_policy());
    const Box drill = court_of(model.insts[1], expected::post_pad);
    const Box above = layout::shifted(label_extent("R1", constants::label_height.value, false),
                                      Point{layout::to_nm(expected::part_x),
                                            court_of(model.insts[0], expected::chip_court).y0 -
                                                label_extent("R1", constants::label_height.value, false).y1});
    require(layout::overlaps(above, drill), "the fixture drill covers the first seat");
    for (const LabelSeat& seat : seating.seats) {
        require(seat.seat != Seat::hidden, "both labels find a seat");
        require(!layout::overlaps(seat.box, drill), "no label covers a drill on either face");
        for (const Box& pad : chip_pads(model.insts[0]))
            require(seat.face == Face::bottom || !layout::overlaps(seat.box, pad), "no label covers a pad on its face");
    }
    require(seating.seats[0].box != above, "the covered seat is passed over");
}

void a_label_never_covers_a_via() {
    PcbModel model = board(expected::wide_board, expected::wide_board);
    add(model, "R1", chip_text, "fixture:chip", expected::part_x, expected::part_y, 0, "top");
    const Box court = court_of(model.insts.front(), expected::chip_court);
    const Box extent = label_extent("R1", constants::label_height.value, false);
    const Box above = layout::shifted(extent, Point{layout::to_nm(expected::part_x), court.y0 - extent.y1});
    PcbCheckCopper via;
    via.kind = "via";
    via.x = expected::part_x;
    via.y = layout::to_mm((above.y0 + above.y1) / 2);
    via.size = expected::via_size;
    via.drill = expected::via_drill;
    model.copper.push_back(via);
    const Nm reach = layout::ceil_nm(via.size / 2);
    const Point where{layout::nearest_nm(via.x), layout::nearest_nm(via.y)};
    const Box barrel{where.x - reach, where.y - reach, where.x + reach, where.y + reach};
    require(layout::overlaps(above, barrel), "the fixture via covers the first seat");
    const LabelSeating seating = seat_labels(model, fixture_policy());
    require(seating.seats.front().seat != Seat::hidden, "the label finds a seat past the via");
    require(!layout::overlaps(seating.seats.front().box, barrel), "no label covers a via");
    require(seating.seats.front().box != above, "the seat over the via is passed over");
}

void crowded_labels_keep_apart_and_pass_the_gate() {
    PcbModel model = board(expected::wide_board, expected::wide_board);
    for (std::size_t index = 0; index < expected::row_parts; ++index) {
        const double rotation = index % 2 == 0 ? 0 : expected::quarter;
        add(model, "C" + std::to_string(index + 1), chip_text, "fixture:chip",
            expected::row_start + expected::row_pitch * static_cast<double>(index), expected::part_y, rotation,
            index % 2 == 0 ? "top" : "bottom");
        add(model, "R" + std::to_string(index + 1), chip_text, "fixture:chip",
            expected::row_start + expected::row_pitch * static_cast<double>(index), expected::part_y, expected::half,
            index % 2 == 0 ? "bottom" : "top");
    }
    const LabelSeating seating = seat_labels(model, fixture_policy());
    std::size_t seated = 0, top = 0;
    for (std::size_t first = 0; first < seating.seats.size(); ++first) {
        const LabelSeat& seat = seating.seats[first];
        if (seat.seat == Seat::hidden) continue;
        ++seated;
        if (seat.face == Face::top) ++top;
        for (std::size_t second = 0; second < seating.seats.size(); ++second) {
            const LabelSeat& other = seating.seats[second];
            if (model.insts[second].side == model.insts[first].side) {
                require(!layout::overlaps(seat.box, court_of(model.insts[second], expected::chip_court)),
                        "no label covers a part on its face");
                for (const Box& pad : chip_pads(model.insts[second]))
                    require(!layout::overlaps(seat.box, pad), "no label covers a pad in the row");
            }
            if (second != first && other.seat != Seat::hidden && other.face == seat.face)
                require(!layout::overlaps(seat.box, other.box), "no two labels on a face overlap");
        }
    }
    require(seated != 0, "the row seats labels");
    const PcbEmissionResult emitted = render_pcb(model, fixture_policy(), nullptr, &seating);
    const RefdesOverlapResult gate = check_refdes_overlap(emitted.document, true);
    require(gate.ok && gate.top_pairs.empty() && gate.bottom_pairs == 0, "the silk overlap gate passes on seated labels");
    require(static_cast<std::size_t>(gate.n_top + gate.n_bottom) == seated && static_cast<std::size_t>(gate.n_top) == top,
            "the gate sees every seated label on its own face");
    const PcbEmissionResult plain = render_pcb(model, fixture_policy());
    const auto poses = [](const Sexpr& document) {
        std::vector<std::string> out;
        for (const Sexpr& node : std::get<SexprList>(document.v)) {
            const auto* footprint = std::get_if<SexprList>(&node.v);
            if (!footprint || footprint->empty() || !std::holds_alternative<Sexpr::Sym>(footprint->front().v) ||
                std::get<Sexpr::Sym>(footprint->front().v).name != "footprint")
                continue;
            for (const Sexpr& field : *footprint) {
                const auto* at = std::get_if<SexprList>(&field.v);
                if (at && !at->empty() && std::holds_alternative<Sexpr::Sym>(at->front().v) &&
                    std::get<Sexpr::Sym>(at->front().v).name == "at")
                    out.push_back(sexpr_dumps(field));
            }
        }
        return out;
    };
    require(poses(plain.document) == poses(emitted.document) && !poses(plain.document).empty(),
            "seating labels moves no part");
    for (const RefdesProp& shown : collect_refdes_props(emitted.document, expected::text_default)) {
        const auto found = std::find_if(seating.seats.begin(), seating.seats.end(),
                                        [&](const LabelSeat& seat) { return seat.reference == shown.ref; });
        require(found != seating.seats.end() && found->seat != Seat::hidden, "only seated labels are shown");
        const double x = shown.fp_x + shown.local_x * shown.cos_a + shown.local_y * shown.sin_a;
        const double y = shown.fp_y - shown.local_x * shown.sin_a + shown.local_y * shown.cos_a;
        require(std::llabs(layout::nearest_nm(x) - found->centre.x) <= expected::centre_tolerance &&
                    std::llabs(layout::nearest_nm(y) - found->centre.y) <= expected::centre_tolerance,
                "an emitted label lands on its seat whatever its part's rotation");
        require(shown.size == found->height, "an emitted label has its seated height");
    }
}

void seats_are_repeatable() {
    PcbModel model = board(expected::wide_board, expected::wide_board);
    for (std::size_t index = 0; index < expected::row_parts; ++index)
        add(model, "C" + std::to_string(index + 1), chip_text, "fixture:chip",
            expected::row_start + expected::row_pitch * static_cast<double>(index), expected::part_y, 0, "top");
    const LabelSeating first = seat_labels(model, fixture_policy());
    const LabelSeating second = seat_labels(model, fixture_policy());
    require(first.report == second.report, "two seatings report the same");
    for (std::size_t index = 0; index < first.seats.size(); ++index)
        require(first.seats[index].centre == second.seats[index].centre &&
                    first.seats[index].seat == second.seats[index].seat,
                "two seatings agree exactly");
    add(model, "C1", chip_text, "fixture:chip", expected::part_x, expected::part_x, 0, "top");
    try {
        seat_labels(model, fixture_policy());
    } catch (const LabelError&) {
        return;
    }
    throw std::runtime_error("label seat contract failed: accepted two parts with one reference");
}

void labels_respect_reach_neighbor_body_guard_and_nearest_owner() {
    constexpr NamedConstant nb_above_y{"nb_above_y", 41.35, "mm", "test", "neighbor overhang y just above J1 first seat"};
    constexpr NamedConstant nb_left_x{"nb_left_x", 40.8, "mm", "test", "neighbor overhang x left of J1"};
    constexpr NamedConstant nb_right_x{"nb_right_x", 49.0, "mm", "test", "neighbor chip x right of J1"};
    [[maybe_unused]] constexpr std::array neighbor_registry{nb_above_y, nb_left_x, nb_right_x};
    PcbModel model = board(expected::wide_board, expected::wide_board);
    add(model, "J1", chip_text, "fixture:chip", expected::part_x, expected::part_y, 0, "top");
    add(model, "J2", overhang_text, "fixture:overhang", expected::part_x, nb_above_y.value, 0, "top");
    add(model, "J3", overhang_text, "fixture:overhang", nb_left_x.value, expected::part_y, 0, "top");
    add(model, "J4", chip_text, "fixture:chip", nb_right_x.value, expected::part_y, 0, "top");
    const LabelSeating seating = seat_labels(model, fixture_policy());
    const Box first_above = layout::shifted(
        label_extent("J1", constants::label_height.value, false),
        Point{layout::to_nm(expected::part_x),
              court_of(model.insts[0], expected::chip_court).y0 -
                  label_extent("J1", constants::label_height.value, false).y1});
    require(seating.seats[0].seat != Seat::hidden, "J1 still seats cleanly away from neighbor body");
    require(seating.seats[0].box != first_above, "J1 avoids the seat violating part_body_guard against J2 Fab body");
    const auto body_of = [](const PcbCheckInstance& part) {
        const auto to_box = [](const Box4& b) {
            return Box{layout::nearest_nm(b.x0), layout::nearest_nm(b.y0), layout::nearest_nm(b.x1), layout::nearest_nm(b.y1)};
        };
        const Point at{layout::to_nm(part.x), layout::to_nm(part.y)};
        const layout::Turn turn = layout::turn_of(part.rotation);
        const Box court = layout::placed(to_box(*part.mod->bbox), at, turn);
        return part.mod->body ? layout::united(court, layout::placed(to_box(*part.mod->body), at, turn)) : court;
    };
    const Nm max_reach_sq = layout::squared(static_cast<Nm>(constants::label_reach.value));
    const Nm guard_nm = static_cast<Nm>(constants::part_body_guard.value);
    for (std::size_t i = 0; i < seating.seats.size(); ++i) {
        const LabelSeat& seat = seating.seats[i];
        require(seat.seat != Seat::hidden, "cluster part " + seat.reference + " finds a valid seat");
        const Box own_court = court_of(model.insts[i], expected::chip_court);
        const Nm own_sq = layout::squared_gap(seat.box, own_court);
        require(own_sq <= max_reach_sq, seat.reference + " stays within label_reach");
        for (std::size_t j = 0; j < model.insts.size(); ++j) {
            if (j == i || model.insts[j].side != model.insts[i].side) continue;
            const Box nb_body = body_of(model.insts[j]);
            require(layout::gap_at_least(seat.box, nb_body, guard_nm),
                    seat.reference + " maintains part_body_guard from " + model.insts[j].ref);
            require(layout::squared_gap(seat.box, nb_body) >= own_sq,
                    seat.reference + " is never strictly nearer to " + model.insts[j].ref);
        }
    }
}

void labels_respect_centre_reach_nearer_centre_and_opposite_body() {
    constexpr NamedConstant big_board{"big_board", 80.0, "mm", "test", "square test board span"};
    constexpr NamedConstant wall_x0{"wall_x0", 41.0, "mm", "test", "corridor via fence start x"};
    constexpr NamedConstant wall_x1{"wall_x1", 56.0, "mm", "test", "corridor via fence end x"};
    constexpr NamedConstant wall_top_y{"wall_top_y", 43.6, "mm", "test", "corridor upper via fence y"};
    constexpr NamedConstant wall_bot_y{"wall_bot_y", 46.4, "mm", "test", "corridor lower via fence y"};
    constexpr NamedConstant left_via_x{"left_via_x", 42.5, "mm", "test", "corridor left blocking via x"};
    constexpr NamedConstant left_via_dy{"left_via_dy", 0.7, "mm", "test", "corridor left blocking via vertical offset"};
    constexpr NamedConstant right_gate_x{"right_gate_x", 46.9, "mm", "test", "corridor right via forcing ring 1.0 mm"};
    constexpr NamedConstant guard_via_y0{"guard_via_y0", 43.5, "mm", "test", "upper via row y"};
    constexpr NamedConstant guard_via_y1{"guard_via_y1", 46.5, "mm", "test", "lower via row y"};
    constexpr NamedConstant guard_via_dx{"guard_via_dx", 1.5, "mm", "test", "horizontal via row spacing"};
    constexpr NamedConstant nb_centre_x{"nb_centre_x", 48.5, "mm", "test", "flanking neighbor x for centre-distance test"};
    constexpr NamedConstant nb_top_y{"nb_top_y", 42.7, "mm", "test", "upper flanking neighbor y"};
    constexpr NamedConstant nb_bot_y{"nb_bot_y", 47.3, "mm", "test", "lower flanking neighbor y"};
    constexpr NamedConstant opp_x{"opp_x", 65.0, "mm", "test", "opposite-face IC centre x"};
    constexpr NamedConstant opp_overhang_y{"opp_overhang_y", 42.0, "mm", "test", "overhang part y over opposite-face IC"};
    constexpr NamedConstant opp_stacked_y{"opp_stacked_y", 50.0, "mm", "test", "stacked part y over opposite-face IC"};
    constexpr NamedConstant mid_ic_y{"mid_ic_y", 40.0, "mm", "test", "offset opposite-face IC centre y"};
    [[maybe_unused]] constexpr std::array centre_opp_registry{
        big_board, wall_x0, wall_x1, wall_top_y, wall_bot_y, left_via_x, left_via_dy, right_gate_x,
        guard_via_y0, guard_via_y1, guard_via_dx, nb_centre_x, nb_top_y, nb_bot_y, opp_x,
        opp_overhang_y, opp_stacked_y, mid_ic_y};

    const auto add_via = [](PcbModel& model, double x, double y) {
        PcbCheckCopper via;
        via.kind = "via";
        via.x = x;
        via.y = y;
        via.size = expected::via_size;
        via.drill = expected::via_drill;
        model.copper.push_back(via);
    };

    const auto make_corridor = [&](const std::string& ref) {
        PcbModel model = board(big_board.value, big_board.value);
        add(model, ref, chip_text, "fixture:chip", expected::part_x, expected::part_y, 0, "top");
        for (double x = wall_x0.value; x <= wall_x1.value; x += 1.0) {
            add_via(model, x, wall_top_y.value);
            add_via(model, x, wall_top_y.value - 1.0);
            add_via(model, x, wall_top_y.value - 2.0);
            add_via(model, x, wall_bot_y.value);
            add_via(model, x, wall_bot_y.value + 1.0);
            add_via(model, x, wall_bot_y.value + 2.0);
        }
        add_via(model, left_via_x.value, expected::part_y - left_via_dy.value);
        add_via(model, left_via_x.value, expected::part_y);
        add_via(model, left_via_x.value, expected::part_y + left_via_dy.value);
        add_via(model, right_gate_x.value, expected::part_y);
        return model;
    };

    const PcbModel long_model = make_corridor("J100000001");
    const LabelSeating long_seating = seat_labels(long_model, fixture_policy());
    require(long_seating.seats.front().seat == Seat::hidden &&
                long_seating.seats.front().reason.find("nearer another part") != std::string::npos,
            "a long label whose centre drifts past label_centre_reach is rejected even within label_reach");

    const PcbModel short_model = make_corridor("J1");
    const LabelSeating short_seating = seat_labels(short_model, fixture_policy());
    const LabelSeat& short_seat = short_seating.seats.front();
    require(short_seat.seat == Seat::apart, "a short label in the same corridor seats within label_centre_reach");
    const Box short_centre{short_seat.centre.x, short_seat.centre.y, short_seat.centre.x, short_seat.centre.y};
    require(layout::squared_gap(short_centre, court_of(short_model.insts.front(), expected::chip_court)) <=
                layout::squared(static_cast<Nm>(constants::label_centre_reach.value)),
            "seated label centre stays within label_centre_reach");

    PcbModel centre_model = board(big_board.value, big_board.value);
    add(centre_model, "J101", chip_text, "fixture:chip", expected::part_x, expected::part_y, 0, "top");
    add(centre_model, "R2", chip_text, "fixture:chip", nb_centre_x.value, nb_top_y.value, 0, "top");
    add(centre_model, "R3", chip_text, "fixture:chip", nb_centre_x.value, nb_bot_y.value, 0, "top");
    for (const double dx : {-guard_via_dx.value, 0.0, guard_via_dx.value}) {
        add_via(centre_model, expected::part_x + dx, guard_via_y0.value);
        add_via(centre_model, expected::part_x + dx, guard_via_y1.value);
    }
    const LabelSeating centre_seating = seat_labels(centre_model, fixture_policy());
    const Box j_court = court_of(centre_model.insts.front(), expected::chip_court);
    require(centre_seating.seats.front().seat == Seat::beside && centre_seating.seats.front().centre.x < j_court.x0,
            "J101 refuses ring-0 right seat whose centre is nearer to R2/R3 than to J101");
    for (std::size_t i = 0; i < centre_seating.seats.size(); ++i) {
        const LabelSeat& seat = centre_seating.seats[i];
        if (seat.seat == Seat::hidden) continue;
        const Box cbox{seat.centre.x, seat.centre.y, seat.centre.x, seat.centre.y};
        const Nm own_c_sq = layout::squared_gap(cbox, court_of(centre_model.insts[i], expected::chip_court));
        for (std::size_t j = 0; j < centre_model.insts.size(); ++j) {
            if (j == i || centre_model.insts[j].side != centre_model.insts[i].side) continue;
            require(layout::squared_gap(cbox, court_of(centre_model.insts[j], expected::chip_court)) >= own_c_sq,
                    seat.reference + " centre is never strictly nearer to neighbor " + centre_model.insts[j].ref);
        }
    }

    PcbModel opp_model = board(big_board.value, big_board.value);
    add(opp_model, "U2", big_ic_text, "fixture:big_ic", opp_x.value, expected::part_y, 0, "bottom");
    add(opp_model, "J2", overhang_text, "fixture:overhang", opp_x.value, opp_overhang_y.value, 0, "top");
    add(opp_model, "J3", chip_text, "fixture:chip", opp_x.value, opp_stacked_y.value, 0, "top");
    add(opp_model, "U1", mid_ic_text, "fixture:mid_ic", expected::part_x, mid_ic_y.value, 0, "bottom");
    add(opp_model, "J4", chip_text, "fixture:chip", expected::part_x, expected::part_y, 0, "top");
    const LabelSeating opp_seating = seat_labels(opp_model, fixture_policy());
    require(opp_seating.seats[1].seat == Seat::hidden,
            "J2 forced to ring > 0 cannot drift onto opposite-face IC body U2");
    require(opp_seating.seats[2].seat == Seat::beside,
            "J3 stacked directly over U2 still labels cleanly at ring 0");
    require(opp_seating.seats[2 + 2].seat == Seat::beside &&
                opp_seating.seats[2 + 2].centre.y > court_of(opp_model.insts[2 + 2], expected::chip_court).y1,
            "J4 prefers ring-0 side clear of opposite-face IC U1 over the side overlapping U1");
}

void tiered_fallback_recovers_flanked_long_refdes_and_prioritizes_major_parts() {
    constexpr NamedConstant big_board{"big_board", 80.0, "mm", "test", "square test board span"};
    constexpr NamedConstant tp_above_y{"tp_above_y", 37.44, "mm", "test", "upper neighbor IC centre y leaving 0.30 mm above TP11001 label"};
    constexpr NamedConstant tp_below_y{"tp_below_y", 51.2, "mm", "test", "lower neighbor IC centre y blocking below TP11001"};
    constexpr NamedConstant tp_side_dx{"tp_side_dx", 3.2, "mm", "test", "flanking resistor x offset around TP11001"};
    constexpr NamedConstant tp_side_y{"tp_side_y", 45.3, "mm", "test", "flanking resistor y leaving 0.30 mm below TP11001 label"};
    constexpr NamedConstant wall_x0{"wall_x0", 41.0, "mm", "test", "corridor via fence start x"};
    constexpr NamedConstant wall_x1{"wall_x1", 54.0, "mm", "test", "corridor via fence end x"};
    constexpr NamedConstant wall_top_y{"wall_top_y", 43.6, "mm", "test", "corridor upper via fence y"};
    constexpr NamedConstant wall_bot_y{"wall_bot_y", 46.4, "mm", "test", "corridor lower via fence y"};
    constexpr NamedConstant left_via_x{"left_via_x", 42.5, "mm", "test", "corridor left blocking via x"};
    constexpr NamedConstant left_via_dy{"left_via_dy", 0.7, "mm", "test", "corridor left blocking via vertical offset"};
    constexpr NamedConstant right_cap_x{"right_cap_x", 53.76, "mm", "test", "right neighbor capacitor centre x leaving 0.30 mm past L4001 label"};
    [[maybe_unused]] constexpr std::array tiered_registry{
        big_board, tp_above_y, tp_below_y, tp_side_dx, tp_side_y, wall_x0, wall_x1,
        wall_top_y, wall_bot_y, left_via_x, left_via_dy, right_cap_x};

    const Nm strict_guard = static_cast<Nm>(constants::part_body_guard.value);
    const Nm tight_guard = static_cast<Nm>(constants::part_body_guard_tight.value);
    const Nm strict_centre_sq = layout::squared(static_cast<Nm>(constants::label_centre_reach.value));
    const Nm fallback_centre_sq = layout::squared(static_cast<Nm>(constants::label_centre_reach_fallback.value));

    PcbModel tp_model = board(big_board.value, big_board.value);
    add(tp_model, "TP11001", chip_text, "fixture:chip", expected::part_x, expected::part_y, 0, "top");
    tp_model.insts.back().part_class = PartClass::test_point;
    add(tp_model, "U11", mid_ic_text, "fixture:mid_ic", expected::part_x, tp_above_y.value, 0, "top");
    tp_model.insts.back().part_class = PartClass::integrated_circuit;
    add(tp_model, "U10", mid_ic_text, "fixture:mid_ic", expected::part_x, tp_below_y.value, 0, "top");
    tp_model.insts.back().part_class = PartClass::integrated_circuit;
    add(tp_model, "R10", chip_text, "fixture:chip", expected::part_x - tp_side_dx.value, tp_side_y.value, 0, "top");
    tp_model.insts.back().part_class = PartClass::resistor;
    add(tp_model, "R11", chip_text, "fixture:chip", expected::part_x + tp_side_dx.value, tp_side_y.value, 0, "top");
    tp_model.insts.back().part_class = PartClass::resistor;

    const LabelSeating tp_seating = seat_labels(tp_model, fixture_policy());
    const LabelSeat& tp_seat = tp_seating.seats.front();
    require(tp_seat.seat == Seat::beside, "7-char TP11001 flanked at 0.30 mm recovers a Pass 3 seat beside its part");
    const auto box_of_inst = [](const PcbCheckInstance& inst) {
        const Box local{layout::nearest_nm(inst.mod->bbox->x0), layout::nearest_nm(inst.mod->bbox->y0),
                        layout::nearest_nm(inst.mod->bbox->x1), layout::nearest_nm(inst.mod->bbox->y1)};
        return court_of(inst, local);
    };
    const Box u11_box = box_of_inst(tp_model.insts[1]);
    require(!layout::gap_at_least(tp_seat.box, u11_box, strict_guard),
            "TP11001 seat is inside strict part_body_guard and required Pass 3 fallback");
    for (std::size_t j = 1; j < tp_model.insts.size(); ++j) {
        const Box nb = box_of_inst(tp_model.insts[j]);
        require(!layout::overlaps(tp_seat.box, nb), "TP11001 Pass 3 seat never overlaps neighbor " + tp_model.insts[j].ref);
        require(layout::gap_at_least(tp_seat.box, nb, tight_guard),
                "TP11001 Pass 3 seat maintains part_body_guard_tight from " + tp_model.insts[j].ref);
        if (tp_seating.seats[j].seat != Seat::hidden)
            require(!layout::overlaps(tp_seat.box, tp_seating.seats[j].box),
                    "TP11001 Pass 3 seat never overlaps sibling label " + tp_seating.seats[j].reference);
    }

    const auto add_via = [](PcbModel& model, double x, double y) {
        PcbCheckCopper via;
        via.kind = "via";
        via.x = x;
        via.y = y;
        via.size = expected::via_size;
        via.drill = expected::via_drill;
        model.copper.push_back(via);
    };

    PcbModel ind_model = board(big_board.value, big_board.value);
    add(ind_model, "C1", chip_text, "fixture:chip", right_cap_x.value, expected::part_y, 0, "top");
    ind_model.insts.back().part_class = PartClass::capacitor;
    add(ind_model, "L4001", chip_text, "fixture:chip", expected::part_x, expected::part_y, 0, "top");
    ind_model.insts.back().part_class = PartClass::inductor;
    for (double x = wall_x0.value; x <= wall_x1.value; x += 1.0) {
        add_via(ind_model, x, wall_top_y.value);
        add_via(ind_model, x, wall_top_y.value - 1.0);
        add_via(ind_model, x, wall_top_y.value - 2.0);
        add_via(ind_model, x, wall_bot_y.value);
        add_via(ind_model, x, wall_bot_y.value + 1.0);
        add_via(ind_model, x, wall_bot_y.value + 2.0);
    }
    add_via(ind_model, left_via_x.value, expected::part_y - left_via_dy.value);
    add_via(ind_model, left_via_x.value, expected::part_y);
    add_via(ind_model, left_via_x.value, expected::part_y + left_via_dy.value);

    const LabelSeating ind_seating = seat_labels(ind_model, fixture_policy());
    const LabelSeat& cap_seat = ind_seating.seats[0];
    const LabelSeat& ind_seat = ind_seating.seats[1];
    const Box cap_court = court_of(ind_model.insts[0], expected::chip_court);
    const Box ind_court = court_of(ind_model.insts[1], expected::chip_court);
    require(ind_seat.seat == Seat::beside && ind_seat.centre.x > ind_court.x1,
            "inductor L4001 prioritizes over passive C1 and recovers a Pass 3 seat in the flanked corridor");
    const Box ind_centre{ind_seat.centre.x, ind_seat.centre.y, ind_seat.centre.x, ind_seat.centre.y};
    const Nm ind_centre_sq = layout::squared_gap(ind_centre, ind_court);
    require(ind_centre_sq > strict_centre_sq && ind_centre_sq <= fallback_centre_sq,
            "L4001 Pass 3 seat uses label_centre_reach_fallback without exceeding 3.5 mm");
    require(!layout::overlaps(ind_seat.box, cap_court) &&
                layout::gap_at_least(ind_seat.box, cap_court, tight_guard) &&
                !layout::gap_at_least(ind_seat.box, cap_court, strict_guard),
            "L4001 Pass 3 seat clears C1 by part_body_guard_tight at 0.30 mm gap");
    if (cap_seat.seat != Seat::hidden)
        require(!layout::overlaps(ind_seat.box, cap_seat.box), "L4001 and C1 labels never overlap");
}

void oversized_mating_courtyard_caps_body_reach_and_voronoi() {
    constexpr NamedConstant big_board{"big_board", 80.0, "mm", "test", "square test board span"};
    constexpr NamedConstant sw_far_y{"sw_far_y", 59.5, "mm", "test", "neighboring switch y beside connector mating zone"};
    constexpr NamedConstant fence_x0{"fence_x0", 38.0, "mm", "test", "mating connector left via fence x"};
    constexpr NamedConstant fence_x1{"fence_x1", 52.0, "mm", "test", "mating connector right via fence x"};
    constexpr NamedConstant fence_top_y{"fence_top_y", 40.5, "mm", "test", "mating connector upper via fence y"};
    constexpr NamedConstant fence_bot_y{"fence_bot_y", 56.0, "mm", "test", "mating connector lower side via fence y"};
    constexpr NamedConstant sw_near_y{"sw_near_y", 51.85, "mm", "test", "neighboring switch y just past moderate courtyard overhang"};
    constexpr NamedConstant top_blk_x0{"top_blk_x0", 43.0, "mm", "test", "upper blocking via range start x"};
    constexpr NamedConstant top_blk_x1{"top_blk_x1", 47.0, "mm", "test", "upper blocking via range end x"};
    constexpr NamedConstant top_blk_y{"top_blk_y", 42.7, "mm", "test", "upper blocking via y above overhang connector"};
    constexpr NamedConstant conn_body_half_w{"conn_body_half_w", 4.5, "mm", "test", "mating connector Fab body half width"};
    constexpr NamedConstant conn_body_half_h{"conn_body_half_h", 3.5, "mm", "test", "mating connector Fab body half height"};
    constexpr NamedConstant ov_body_half_w{"ov_body_half_w", 2.0, "mm", "test", "overhang connector Fab body half width"};
    constexpr NamedConstant ov_body_half_h{"ov_body_half_h", 1.5, "mm", "test", "overhang connector Fab body half height"};
    [[maybe_unused]] constexpr std::array mating_registry{
        big_board, sw_far_y, fence_x0, fence_x1, fence_top_y, fence_bot_y, sw_near_y,
        top_blk_x0, top_blk_x1, top_blk_y, conn_body_half_w, conn_body_half_h,
        ov_body_half_w, ov_body_half_h};

    const auto add_via = [](PcbModel& model, double x, double y) {
        PcbCheckCopper via;
        via.kind = "via";
        via.x = x;
        via.y = y;
        via.size = expected::via_size;
        via.drill = expected::via_drill;
        model.copper.push_back(via);
    };

    const Nm max_body_sq = layout::squared(static_cast<Nm>(constants::label_max_body_reach.value));

    PcbModel blocked_model = board(big_board.value, big_board.value);
    add(blocked_model, "J12001", mating_conn_text, "fixture:mating_conn", expected::part_x, expected::part_y, 0, "top");
    blocked_model.insts.back().part_class = PartClass::connector;
    add(blocked_model, "SW1001", chip_text, "fixture:chip", expected::part_x, sw_far_y.value, 0, "top");
    blocked_model.insts.back().part_class = PartClass::control_switch;
    for (double x = fence_x0.value; x <= fence_x1.value; x += 1.0) {
        add_via(blocked_model, x, fence_top_y.value);
        add_via(blocked_model, x, fence_top_y.value - 1.0);
        add_via(blocked_model, x, fence_top_y.value - 2.0);
    }
    for (double y = fence_top_y.value; y <= fence_bot_y.value; y += 1.0) {
        add_via(blocked_model, fence_x0.value, y);
        add_via(blocked_model, fence_x0.value + 1.0, y);
        add_via(blocked_model, fence_x0.value + 2.0, y);
        add_via(blocked_model, fence_x1.value, y);
        add_via(blocked_model, fence_x1.value - 1.0, y);
        add_via(blocked_model, fence_x1.value - 2.0, y);
    }
    const LabelSeating blocked_seating = seat_labels(blocked_model, fixture_policy());
    require(blocked_seating.seats[0].seat == Seat::hidden,
            "oversized mating courtyard refuses to push J12001 past label_max_body_reach onto SW1001");
    require(blocked_seating.seats[1].seat != Seat::hidden,
            "neighboring switch SW1001 still seats cleanly");

    PcbModel open_model = board(big_board.value, big_board.value);
    add(open_model, "J12001", mating_conn_text, "fixture:mating_conn", expected::part_x, expected::part_y, 0, "top");
    open_model.insts.back().part_class = PartClass::connector;
    add(open_model, "SW1001", chip_text, "fixture:chip", expected::part_x, sw_far_y.value, 0, "top");
    open_model.insts.back().part_class = PartClass::control_switch;
    const LabelSeating open_seating = seat_labels(open_model, fixture_policy());
    const LabelSeat& j_open = open_seating.seats[0];
    require(j_open.seat != Seat::hidden, "J12001 seats beside its own physical body when clear");
    const Box j_body{layout::to_nm(expected::part_x - conn_body_half_w.value),
                     layout::to_nm(expected::part_y - conn_body_half_h.value),
                     layout::to_nm(expected::part_x + conn_body_half_w.value),
                     layout::to_nm(expected::part_y + conn_body_half_h.value)};
    const Box j_centre{j_open.centre.x, j_open.centre.y, j_open.centre.x, j_open.centre.y};
    require(layout::squared_gap(j_centre, j_body) <= max_body_sq && j_open.centre.y < j_body.y0,
            "J12001 stays within label_max_body_reach on its body side rather than mating end");

    PcbModel voronoi_model = board(big_board.value, big_board.value);
    add(voronoi_model, "J12002", overhang_conn_text, "fixture:overhang_conn", expected::part_x, expected::part_y, 0, "top");
    voronoi_model.insts.back().part_class = PartClass::connector;
    add(voronoi_model, "SW1002", chip_text, "fixture:chip", expected::part_x, sw_near_y.value, 0, "top");
    voronoi_model.insts.back().part_class = PartClass::control_switch;
    for (double x = top_blk_x0.value; x <= top_blk_x1.value; x += 1.0) {
        add_via(voronoi_model, x, top_blk_y.value);
        add_via(voronoi_model, x, top_blk_y.value - 1.0);
    }
    const LabelSeating voronoi_seating = seat_labels(voronoi_model, fixture_policy());
    const LabelSeat& j_vor = voronoi_seating.seats[0];
    require(j_vor.seat != Seat::hidden, "J12002 seats on a non-ambiguous side");
    const Box ov_body{layout::to_nm(expected::part_x - ov_body_half_w.value),
                      layout::to_nm(expected::part_y - ov_body_half_h.value),
                      layout::to_nm(expected::part_x + ov_body_half_w.value),
                      layout::to_nm(expected::part_y + ov_body_half_h.value)};
    const Box sw_body = court_of(voronoi_model.insts[1], expected::chip_court);
    require(layout::squared_gap(j_vor.box, ov_body) < layout::squared_gap(j_vor.box, sw_body),
            "Voronoi check rejects ring-0 courtyard overhang closer to SW1002 than to J12002 own body");
    require(j_vor.centre.x > ov_body.x1 || j_vor.centre.x < ov_body.x0,
            "J12002 relocates to a side beside its own body instead of hovering over SW1002");
}

void gr_text_board_and_zone_labels_avoid_routed_vias() {
    constexpr NamedConstant board_w{"board_w", 90.0, "mm", "test", "board width for gr_text via avoidance regression"};
    constexpr NamedConstant board_h{"board_h", 80.0, "mm", "test", "board height for gr_text via avoidance regression"};
    constexpr NamedConstant som_x0{"som_x0", 40.0, "mm", "test", "module outline left edge"};
    constexpr NamedConstant som_y0{"som_y0", 35.0, "mm", "test", "module outline top edge"};
    constexpr NamedConstant som_x1{"som_x1", 82.0, "mm", "test", "module outline right edge"};
    constexpr NamedConstant som_y1{"som_y1", 72.0, "mm", "test", "module outline bottom edge"};
    constexpr NamedConstant via_dia{"via_dia", 0.45, "mm", "test", "routed signal via pad diameter"};
    constexpr NamedConstant via_drill{"via_drill", 0.30, "mm", "test", "routed signal via drill diameter"};
    constexpr NamedConstant title_right_clip_dx{"title_right_clip_dx", 11.70, "mm", "test", "x offset placing routed via across right edge of left-top module title"};
    constexpr NamedConstant title_right_clip_dy{"title_right_clip_dy", 0.03, "mm", "test", "y offset placing routed via across right edge of left-top module title"};
    constexpr NamedConstant fence_dx_max{"fence_dx_max", 12.0, "mm", "test", "horizontal span of local via fence around initial title"};
    constexpr NamedConstant fence_dy_max{"fence_dy_max", 7.0, "mm", "test", "vertical span of local via fence exceeding local nudge reach"};
    constexpr NamedConstant fence_pitch{"fence_pitch", 2.5, "mm", "test", "spacing of local via fence blocking default 6 mm nudge window"};
    constexpr NamedConstant fzone_x{"fzone_x", 50.0, "mm", "test", "front zone gr_text centre x"};
    constexpr NamedConstant fzone_y{"fzone_y", 82.0, "mm", "test", "front zone gr_text centre y"};
    constexpr NamedConstant bzone_x{"bzone_x", 45.0, "mm", "test", "back zone gr_text left-top x"};
    constexpr NamedConstant bzone_y{"bzone_y", 92.0, "mm", "test", "back zone gr_text left-top y"};
    constexpr NamedConstant bzone_via_dx{"bzone_via_dx", 3.5, "mm", "test", "via offset inside left-top back zone gr_text"};
    constexpr NamedConstant bzone_via_dy{"bzone_via_dy", 0.5, "mm", "test", "via vertical offset inside left-top back zone gr_text"};
    constexpr NamedConstant zone_text_h{"zone_text_h", 1.2, "mm", "test", "zone gr_text font height"};
    constexpr NamedConstant zone_text_th{"zone_text_th", 0.20, "mm", "test", "zone gr_text font stroke thickness"};
    constexpr NamedConstant move_eps{"move_eps", 1e-3, "mm", "test", "minimum displacement verifying gr_text moved"};
    [[maybe_unused]] constexpr std::array gr_text_via_registry{
        board_w, board_h, som_x0, som_y0, som_x1, som_y1, via_dia, via_drill,
        title_right_clip_dx, title_right_clip_dy, fence_dx_max, fence_dy_max, fence_pitch,
        fzone_x, fzone_y, bzone_x, bzone_y, bzone_via_dx, bzone_via_dy,
        zone_text_h, zone_text_th, move_eps};

    ProjectConfig cfg;
    auto pol = pcb_emit_policy(cfg);
    pol.board_stem = "Gr_Text_Via_Avoidance_Test";
    PcbModel model = board(board_w.value, board_h.value);
    model.som_core = Box4{som_x0.value, som_y0.value, som_x1.value, som_y1.value};
    model.som_keepout = model.som_core;
    add(model, "J1", chip_text, "fixture:chip", expected::board_origin + fence_dx_max.value,
        expected::board_origin + fence_dx_max.value, 0, "top");
    model.insts.back().part_class = PartClass::connector;

    const LabelSeating seats = seat_labels(model, pol);
    const PcbEmissionResult rendered = render_pcb(model, pol, nullptr, &seats);
    Sexpr routed_doc = rendered.document;
    auto &root = std::get<SexprList>(routed_doc.v);

    auto find_text = [](const Sexpr &doc, const std::string &needle,
                        double &x, double &y, std::string &layer) -> bool {
        for (const Sexpr &node : std::get<SexprList>(doc.v)) {
            if (!pcb_emission::tag(node, "gr_text")) continue;
            const auto &fl = std::get<SexprList>(node.v);
            if (fl.size() <= 1 || !std::holds_alternative<std::string>(fl[1].v)) continue;
            const std::string &txt = std::get<std::string>(fl[1].v);
            if (txt != needle) continue;
            const auto *at = pcb_emission::child(const_cast<Sexpr &>(node), "at");
            const auto *ly = pcb_emission::child(const_cast<Sexpr &>(node), "layer");
            if (!at || !ly) continue;
            const auto &al = std::get<SexprList>(at->v);
            const auto &ll = std::get<SexprList>(ly->v);
            if (al.size() <= 2 || ll.size() <= 1) continue;
            x = std::get<double>(al[1].v);
            y = std::get<double>(al[2].v);
            layer = std::get<std::string>(ll[1].v);
            return true;
        }
        return false;
    };

    double title_x0 = 0.0, title_y0 = 0.0;
    std::string title_layer0;
    require(find_text(routed_doc, module_title, title_x0, title_y0, title_layer0) &&
                title_layer0 == "F.SilkS",
            "initial board title gr_text is emitted on F.SilkS");

    root.push_back(emit_gr_text("POWER ZONE", fzone_x.value, fzone_y.value, 0.0, "F.SilkS",
                                "zone-front-0", zone_text_h.value, zone_text_th.value, ""));
    root.push_back(emit_gr_text("DEBUG ZONE", bzone_x.value, bzone_y.value, 0.0, "B.SilkS",
                                "zone-back-0", zone_text_h.value, zone_text_th.value, "left top"));

    std::size_t vid = 0;
    auto inject_via = [&](double vx, double vy) {
        root.push_back(emit_via(vx, vy, via_dia.value, via_drill.value, 0,
                                "routed-grtext-via-" + std::to_string(vid++), false));
    };
    inject_via(title_x0 + title_right_clip_dx.value, title_y0 + title_right_clip_dy.value);
    for (double dy = fence_pitch.value; dy <= fence_dy_max.value; dy += fence_pitch.value) {
        for (double dx = 0.0; dx <= fence_dx_max.value; dx += fence_pitch.value) {
            inject_via(title_x0 + dx, title_y0 + dy);
        }
    }
    inject_via(fzone_x.value, fzone_y.value);
    inject_via(bzone_x.value + bzone_via_dx.value, bzone_y.value + bzone_via_dy.value);

    PcbDfmPolicy dfm_pol;
    if (pol.drc_floors) dfm_pol.silk_clearance_mm = pol.drc_floors->silk_clearance;
    const PcbDfmAuditResult before_dfm = check_pcb_dfm(routed_doc, dfm_pol);
    require(before_dfm.silk_over_via_count >= 2 + 1,
            "injected routed vias collide with module title, front zone label, and back zone label before refresh");

    const std::string refreshed_text =
        pcb_emission::refresh_routed_silkscreen(model, pol, sexpr_dumps(routed_doc) + "\n");
    const Sexpr refreshed_doc = sexpr_loads(refreshed_text);
    const PcbDfmAuditResult after_dfm = check_pcb_dfm(refreshed_doc, dfm_pol);
    require(after_dfm.silk_over_via_count == 0,
            "post-route silkscreen refresh yields zero silk-over-via collisions across all gr_text labels");
    require(after_dfm.silk_over_pad_count == 0 && after_dfm.silk_over_edge_count == 0,
            "re-seated gr_text labels stay clear of all pads and board edges");

    double fzone_x1 = 0.0, fzone_y1 = 0.0;
    std::string fzone_layer1;
    require(find_text(refreshed_doc, "POWER ZONE", fzone_x1, fzone_y1, fzone_layer1) &&
                fzone_layer1 == "F.SilkS" &&
                std::hypot(fzone_x1 - fzone_x.value, fzone_y1 - fzone_y.value) > move_eps.value,
            "front zone gr_text relocates cleanly on F.SilkS away from routed via");

    double bzone_x1 = 0.0, bzone_y1 = 0.0;
    std::string bzone_layer1;
    require(find_text(refreshed_doc, "DEBUG ZONE", bzone_x1, bzone_y1, bzone_layer1) &&
                bzone_layer1 == "B.SilkS" &&
                std::hypot(bzone_x1 - bzone_x.value, bzone_y1 - bzone_y.value) > move_eps.value,
            "back left-top zone gr_text relocates cleanly on B.SilkS away from routed via");

    bool saw_title_on_front = false;
    for (const Sexpr &node : std::get<SexprList>(refreshed_doc.v)) {
        if (!pcb_emission::tag(node, "gr_text")) continue;
        const auto &fl = std::get<SexprList>(node.v);
        if (fl.size() <= 1 || !std::holds_alternative<std::string>(fl[1].v)) continue;
        const std::string &txt = std::get<std::string>(fl[1].v);
        if (txt != module_title && txt != "Zynq\nSoM") continue;
        const auto *at = pcb_emission::child(const_cast<Sexpr &>(node), "at");
        const auto *ly = pcb_emission::child(const_cast<Sexpr &>(node), "layer");
        if (!at || !ly) continue;
        const auto &al = std::get<SexprList>(at->v);
        const auto &ll = std::get<SexprList>(ly->v);
        if (al.size() > 2 && ll.size() > 1 && std::get<std::string>(ll[1].v) == "F.SilkS") {
            const double tx1 = std::get<double>(al[1].v);
            const double ty1 = std::get<double>(al[2].v);
            require(tx1 >= som_x0.value && tx1 <= som_x1.value &&
                        ty1 >= som_y0.value && ty1 <= som_y1.value,
                    "re-seated module title remains inside som_core outline");
            saw_title_on_front = true;
        }
    }
    require(saw_title_on_front, "module title stays legible on F.SilkS after escaping local via fence");
}

void footprint_silk_graphics_clip_own_pads_and_vias() {
    constexpr NamedConstant board_w{"board_w", 40.0, "mm", "test", "board width for footprint silk clipping test"};
    constexpr NamedConstant board_h{"board_h", 40.0, "mm", "test", "board height for footprint silk clipping test"};
    constexpr NamedConstant part_x{"part_x", 45.0, "mm", "test", "part centre x coordinate"};
    constexpr NamedConstant part_y{"part_y", 45.0, "mm", "test", "part centre y coordinate"};
    constexpr NamedConstant circle_y{"circle_y", 2.5, "mm", "test", "local y offset of footprint silk pin circle"};
    constexpr NamedConstant via_dia{"via_dia", 0.5, "mm", "test", "routed via diameter hitting footprint silk circle"};
    constexpr NamedConstant via_drill{"via_drill", 0.3, "mm", "test", "routed via drill diameter"};
    [[maybe_unused]] constexpr std::array fp_silk_registry{
        board_w, board_h, part_x, part_y, circle_y, via_dia, via_drill};

    const char* silk_post_text = R"((footprint "fixture:silk_post" (layer "F.Cu")
  (property "Reference" "REF**" (at 0 -2.5 0) (layer "F.SilkS") (effects (font (size 1 1) (thickness 0.15))))
  (property "Value" "silk_post" (at 0 4.0 0) (layer "F.Fab") (effects (font (size 1 1) (thickness 0.15))))
  (fp_rect (start -3.5 -2.0) (end 3.5 3.5) (stroke (width 0.05) (type solid)) (fill none) (layer "F.CrtYd"))
  (fp_line (start -3.0 0.0) (end 3.0 0.0) (stroke (width 0.12) (type solid)) (layer "F.SilkS"))
  (fp_circle (center 0.0 2.5) (end 0.4 2.5) (stroke (width 0.12) (type solid)) (fill none) (layer "F.SilkS"))
  (pad "1" thru_hole rect (at 0 0) (size 2.0 2.0) (drill 1.0) (layers "*.Cu" "*.Mask"))))";

    ProjectConfig cfg;
    auto pol = pcb_emit_policy(cfg);
    pol.board_stem = "Footprint_Silk_Clip_Test";
    PcbModel model = board(board_w.value, board_h.value);
    add(model, "J1", silk_post_text, "fixture:silk_post", part_x.value, part_y.value, 0, "top");

    const LabelSeating seats = seat_labels(model, pol);
    const PcbEmissionResult rendered = render_pcb(model, pol, nullptr, &seats);
    Sexpr routed_doc = rendered.document;
    PcbDfmPolicy dfm_pol;
    if (pol.drc_floors) dfm_pol.silk_clearance_mm = pol.drc_floors->silk_clearance;

    const PcbDfmAuditResult rendered_dfm = check_pcb_dfm(routed_doc, dfm_pol);
    require(rendered_dfm.silk_over_pad_count == 0,
            "footprint fp_line crossing its own PTH pad is clipped during PCB render");

    auto& root = std::get<SexprList>(routed_doc.v);
    root.push_back(emit_via(part_x.value, part_y.value + circle_y.value, via_dia.value, via_drill.value,
                            0, "routed-fp-silk-via-0", false));
    const PcbDfmAuditResult before_dfm = check_pcb_dfm(routed_doc, dfm_pol);
    require(before_dfm.silk_over_via_count >= 1,
            "injected routed via collides with footprint fp_circle before silk refresh");

    const std::string refreshed_text =
        pcb_emission::refresh_routed_silkscreen(model, pol, sexpr_dumps(routed_doc) + "\n");
    const Sexpr refreshed_doc = sexpr_loads(refreshed_text);
    const PcbDfmAuditResult after_dfm = check_pcb_dfm(refreshed_doc, dfm_pol);
    require(after_dfm.silk_over_pad_count == 0 && after_dfm.silk_over_via_count == 0,
            "post-route silkscreen refresh keeps footprint silk clear of own pads and routed vias");

    std::size_t surviving_fp_lines = 0;
    for (const Sexpr& node : std::get<SexprList>(refreshed_doc.v)) {
        if (!pcb_emission::tag(node, "footprint")) continue;
        for (const Sexpr& child_node : std::get<SexprList>(node.v)) {
            if (!pcb_emission::tag(child_node, "fp_line")) continue;
            const auto* ly = pcb_emission::child(const_cast<Sexpr&>(child_node), "layer");
            if (!ly) continue;
            const auto& ll = std::get<SexprList>(ly->v);
            if (ll.size() > 1 && std::holds_alternative<std::string>(ll[1].v) &&
                std::get<std::string>(ll[1].v) == "F.SilkS") {
                ++surviving_fp_lines;
            }
        }
    }
    require(surviving_fp_lines >= 2,
            "clipped footprint fp_line retains both visible outer fragments outside the PTH pad");
}

}

int main(int argc, char** argv) {
    try {
        if (argc != 2) throw std::runtime_error("usage: label_seats_contracts REPOSITORY");
        apply_run_config(std::filesystem::path(argv[1]) / run_config_file, "devkit_mini");
        a_free_part_is_labelled_beside_itself();
        a_part_with_no_room_is_hidden_and_reported();
        a_label_never_covers_a_pad_or_a_drill();
        a_label_never_covers_a_via();
        crowded_labels_keep_apart_and_pass_the_gate();
        seats_are_repeatable();
        labels_respect_reach_neighbor_body_guard_and_nearest_owner();
        labels_respect_centre_reach_nearer_centre_and_opposite_body();
        tiered_fallback_recovers_flanked_long_refdes_and_prioritizes_major_parts();
        oversized_mating_courtyard_caps_body_reach_and_voronoi();
        gr_text_board_and_zone_labels_avoid_routed_vias();
        footprint_silk_graphics_clip_own_pads_and_vias();
        std::cout << "label seat contracts ok\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << "\n";
        return 1;
    }
}
