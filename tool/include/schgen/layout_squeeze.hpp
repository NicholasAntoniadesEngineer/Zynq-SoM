#pragma once

#include "schgen/layout_kernel.hpp"

#include <string>

namespace schgen::layout {

namespace constants {
inline constexpr NamedConstant search_pitch{"search_pitch", 0.25e6, "nm", "policy",
    "lattice pitch of the relocation search"};
inline constexpr NamedConstant part_reach{"part_reach", 2e6, "nm", "policy",
    "largest relocation tried for one part on its own"};
inline constexpr NamedConstant unit_reach{"unit_reach", 6e6, "nm", "policy",
    "largest relocation tried for one bundle"};
inline constexpr NamedConstant first_step{"first_step", 2e6, "nm", "policy",
    "largest distance one edge moves in a single attempt"};
inline constexpr NamedConstant last_step{"last_step", 0.25e6, "nm", "policy",
    "smallest distance one edge moves in a single attempt"};
inline constexpr NamedConstant step_ratio{"step_ratio", 2.0, "ratio", "policy",
    "factor between successive edge steps"};
inline constexpr NamedConstant settle_rounds{"settle_rounds", 4.0, "count", "policy",
    "full rule sweeps allowed while one edge step settles"};
inline constexpr NamedConstant wide_reach{"wide_reach", 24e6, "nm", "policy",
    "largest relocation tried for a jammed part or its partner before an edge step is given up"};
inline constexpr NamedConstant wide_pitch{"wide_pitch", 1e6, "nm", "policy",
    "lattice pitch of the wide relocation search; coarse because it only has to find room, not a best seat"};
inline constexpr NamedConstant eject_depth{"eject_depth", 3, "moves", "policy",
    "neighbours in a row that may be moved aside, each to make room for the one before, to free a jammed cluster"};
inline constexpr NamedConstant eject_width{"eject_width", 3, "clusters", "policy",
    "clusters a single move may displace at once when freeing a jam"};
inline constexpr NamedConstant eject_branch{"eject_branch", 6, "positions", "policy",
    "positions that displace neighbours tried for one cluster before it is left jammed"};
inline constexpr NamedConstant eject_budget{"eject_budget", 4000, "positions", "policy",
    "positions checked in total to free one jam"};
inline constexpr NamedConstant pinned_rows{"pinned_rows", 4, "rows", "report",
    "most frequent reasons named for a cluster that stops an edge"};
inline constexpr NamedConstant order_patience{"order_patience", 3, "orders", "policy",
    "edge orders tried in a row without a smaller board or shorter airwire before the search stops"};
inline constexpr NamedConstant relocate_choices{"relocate_choices", 4, "seats", "policy",
    "legal relocation seats compared by weighted airwire length before one is taken for a jammed part or bundle"};
inline constexpr NamedConstant fall_wire_slack{"fall_wire_slack", 2.0e6, "nm", "policy",
    "maximum weighted airwire increase permitted when a cluster falls inward before an edge step"};
inline constexpr NamedConstant fall_edge_margin{"fall_edge_margin", 6.0e6, "nm", "policy",
    "distance from an outer board edge within which a perimeter-blocking cluster receives relaxed inward-fall wire slack"};
inline constexpr NamedConstant fall_edge_slack{"fall_edge_slack", 8.0e6, "nm", "policy",
    "maximum weighted airwire increase permitted when a perimeter-blocking cluster falls inward before an edge step"};
inline constexpr NamedConstant bundle_rigid_max{"bundle_rigid_max", 10.0e6, "nm", "policy",
    "maximum rigid pad-gap reach that welds two parts into one indivisible squeeze bundle"};
inline constexpr NamedConstant squeeze_workers{"squeeze_workers", 4, "threads", "policy",
    "maximum parallel worker threads used for independent deterministic squeeze trials"};
inline constexpr NamedConstant daughter_search_pitch{"daughter_search_pitch", 200000, "nm", "policy",
    "squeeze translation step for fixed-outline boards preserving 0.10 mm routing lattice phase"};
inline constexpr NamedConstant bga_phase_snap_nm{"bga_phase_snap_nm", 100000, "nm", "policy",
    "routing lattice modulus for aligning fine-pitch array footprint origins"};
inline constexpr std::array squeeze_registry{search_pitch, part_reach, unit_reach, first_step, last_step,
                                             step_ratio, settle_rounds, wide_reach, wide_pitch, order_patience, eject_depth,
                                             eject_width, eject_branch, eject_budget, pinned_rows, relocate_choices,
                                             fall_wire_slack, fall_edge_margin, fall_edge_slack, bundle_rigid_max,
                                             squeeze_workers, daughter_search_pitch, bga_phase_snap_nm};
}

enum class Side : std::uint8_t { north, south, west, east };

const char* side_name(Side side);
Side facing(const Part& part, const Pose& pose);

struct Bundles {
    std::vector<std::vector<std::size_t>> units;
    std::vector<std::size_t> unit_of;
};

Bundles bundle(const Problem& problem);

struct SqueezeOptions {
    Nm pitch = 0, part_reach = 0, unit_reach = 0, first_step = 0, last_step = 0;
    std::size_t rounds = 0;
    std::array<Side, edge_count> order{Side::east, Side::south, Side::west, Side::north};
    std::size_t plan_skip = 0;
    bool diagnose_blockers = false;
    std::size_t workers = 0;
};

SqueezeOptions default_squeeze();

struct Attempt {
    Side side = Side::north;
    Nm step = 0;
    bool kept = false, scaled = false, along_x = false;
    std::size_t relocated = 0, pushed = 0, sunk = 0, freed = 0, ejected = 0, rehomed = 0;
    std::string blocker;
};

struct SqueezeReport {
    Board before, after;
    Nm routed_before = 0, routed_after = 0;
    Nm pulled_before = 0, pulled_after = 0;
    std::vector<Attempt> attempts;
    std::vector<double> tried;
    std::size_t fallen = 0;
};

struct SqueezeSeed {
    Snapshot start_state;
    Snapshot end_state;
    SqueezeOptions options;
    SqueezeReport report;
};

SqueezeReport squeeze(Kernel& kernel, const SqueezeOptions& options);
bool widen(Kernel& kernel, const SqueezeOptions& options, Side side, Nm by);
bool open_side(Kernel& kernel, const SqueezeOptions& options, Side side, Nm by);
std::size_t separate(Kernel& kernel, const SqueezeOptions& options, Breach kind);
bool legalise(Kernel& kernel, const SqueezeOptions& options, std::string& blocker);
SqueezeReport squeeze_best(Kernel& kernel, const SqueezeOptions& options, const SqueezeSeed* order0_seed = nullptr);

}
