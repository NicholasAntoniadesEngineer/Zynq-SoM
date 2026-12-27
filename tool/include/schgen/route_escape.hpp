#pragma once

#include "schgen/route_board.hpp"

#include <string>
#include <vector>

namespace schgen::route {

namespace constants {
inline constexpr NamedConstant diagonal_ratio{"diagonal_ratio", 1.4142135623730951, "ratio", "geometry",
    "the square root of two: two tracks that run side by side at 45 degrees are this many times farther apart along the row than square to their run, so their offset along the row must be this many times the gap they need"};
inline constexpr NamedConstant stitch_steps{"stitch_steps", 2, "pins", "source",
    "pins along a crowded row, or across to its facing row, within which a ground pin gives a signal contact its return: K = 2 of the return-path gate, 'K=2 admits a ground at ~2 contact-steps' (docs/T2_ESCAPE_SPEC.md, the return_stitch gate). A carrier's connector rows and their facing rows mate pin for pin with the module's, so steps counted on the carrier's own rows are the same measure as steps on the module's pinout"};
inline constexpr NamedConstant stitch_reach{"stitch_reach", 2000000, "nm", "source",
    "farthest a ground via may stand from a signal contact with no ground pin within stitch_steps: RETURN_VIA_RADIUS_MM = 2.0, 'K=2 admits a ground at ~2 contact-steps; channel geometry bounds the equivalent carrier-side spur at sqrt(1.47^2+1.355^2) = 2.0 | judgment:2.0' (docs/T2_ESCAPE_SPEC.md, the return_stitch gate); every ground via on the planned board counts"};
inline constexpr NamedConstant bga_min_grid_axis{"bga_min_grid_axis", 4, "pads", "geometry",
    "minimum distinct pad rows and columns along both X and Y axes to classify a component footprint as a 2D BGA grid rather than a 1D or dual-row connector"};
inline constexpr NamedConstant bga_axis_snap_tol{"bga_axis_snap_tol", 50000, "nm", "geometry",
    "maximum coordinate tolerance (0.05 mm) when clustering BGA pad centers into discrete grid rows and columns"};
inline constexpr NamedConstant bga_outer_escape_rings{"bga_outer_escape_rings", 2, "rings", "policy",
    "number of outermost concentric BGA rings (ring 0 and ring 1) assigned to outer-layer fanout before inner-ring VIPPO drops begin"};
inline constexpr NamedConstant bga_min_pitch{"bga_min_pitch", 300000, "nm", "geometry",
    "smallest supported BGA ball pitch (0.30 mm) for 2D concentric VIPPO escape planning"};
inline constexpr NamedConstant bga_max_pitch{"bga_max_pitch", 2000000, "nm", "geometry",
    "largest supported BGA ball pitch (2.00 mm) for 2D concentric VIPPO escape planning"};
inline constexpr NamedConstant bga_aspect_tolerance{"bga_aspect_tolerance", 1.25, "ratio", "geometry",
    "maximum pad bounding-box aspect ratio for a pad to qualify as a circular or square BGA ball land"};
inline constexpr std::array route_escape_registry{diagonal_ratio, stitch_steps, stitch_reach,
    bga_min_grid_axis, bga_axis_snap_tol, bga_outer_escape_rings,
    bga_min_pitch, bga_max_pitch, bga_aspect_tolerance};
}

inline constexpr const char* planned_escape = "planned escape";
inline constexpr const char* escaped_family = "d000";

struct EscapeLane {
    Nm along = 0, width = 0, clearance = 0, via_pad = 0, via_drill = 0;
    bool drilled() const { return via_pad > 0; }
};

struct EscapeRow {
    Nm pitch = 0, span = 0, pad_width = 0, clearance = 0, hole_gap = 0;
    std::vector<EscapeLane> lanes;
};

struct EscapePath {
    Nm offset = 0, turn = 0, bend = 0, end = 0;
    std::size_t level = 0;
};

struct EscapeRoom {
    std::vector<EscapePath> paths;
    std::size_t levels = 0;
    Nm step = 0, front = 0, before = 0, after = 0;
    std::string unfit;
};

struct EscapeInward {
    Nm reach = 0, spacing = 0, between = 0;
};

EscapeRoom escape_room(const EscapeRow& row);
EscapeInward escape_inward(Nm via_pad, Nm via_drill, Nm clearance, Nm hole_gap);

enum class EscapeNeed : std::uint8_t { none, signal, pair, plane };

struct EscapePin {
    Nm along = 0;
    EscapeNeed need = EscapeNeed::none;
    Nm track = 0, clearance = 0, via_pad = 0, via_drill = 0;
};

struct EscapePlan {
    std::vector<char> inward;
    std::vector<Nm> reach, width;
    std::vector<std::size_t> laned;
    EscapeRow row;
    EscapeRoom room;
};

EscapePlan escape_plan(Nm pitch, Nm pad_width, Nm least_track, Nm hole_gap, const std::vector<EscapePin>& pins);

struct EscapeFailure {
    std::string part, pin, blocker;
};

struct EscapedRow {
    std::string part;
    std::string codes;
    EscapeRoom room;
};

struct Escape {
    std::vector<Item> copper;
    std::vector<EscapedRow> rows;
    std::vector<EscapeFailure> failures;
    std::vector<std::string> stitched, stitch_contacts;
    bool held() const { return failures.empty(); }
    std::string report() const;
};

Escape plan_escape(const Board& board, const std::string& rail_class);

enum class BgaEscapeMode : std::uint8_t { unused, outer_fanout, vippo_signal, vippo_plane };

struct BgaPadPlan {
    std::size_t pad_id = 0;
    std::string pin;
    int net = no_net;
    std::size_t row = 0, col = 0, ring = 0;
    BgaEscapeMode mode = BgaEscapeMode::unused;
    std::size_t target_layer = 0;
    Point center{};
};

struct BgaRingSummary {
    std::size_t ring = 0;
    std::size_t total_pads = 0;
    std::size_t signal_pads = 0;
    std::size_t plane_pads = 0;
    std::size_t assigned_layer = 0;
    std::size_t channel_capacity = 0;
    bool feasible = true;
};

struct BgaEscapePlan {
    std::string part;
    bool is_bga = false;
    bool feasible = false;
    std::size_t rows = 0, cols = 0, ring_count = 0;
    Nm pitch_x = 0, pitch_y = 0, pad_diameter = 0;
    Nm vippo_pad = 0, vippo_drill = 0, channel_width = 0;
    std::size_t tracks_per_channel = 0;
    std::size_t inner_signal_layers = 0;
    std::size_t outer_layer = 0;
    std::vector<BgaPadPlan> pads;
    std::vector<BgaRingSummary> rings;
    std::vector<std::string> diagnostics;
    std::string report() const;
};

BgaEscapePlan plan_bga_escape(const Board& board, const std::string& part_ref);

}
