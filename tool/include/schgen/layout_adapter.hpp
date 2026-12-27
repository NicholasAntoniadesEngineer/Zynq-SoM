#pragma once

#include "schgen/roles.hpp"
#include "schgen/layout_plan.hpp"
#include "schgen/layout_problem.hpp"
#include "schgen/layout_density.hpp"
#include "schgen/pcb_emit.hpp"
#include "schgen/pcb_placement_gates.hpp"
#include "schgen/pcb_model.hpp"
#include "schgen/pcb_placement.hpp"

#include <array>
#include <map>
#include <set>

namespace schgen::layout {

namespace constants {
inline constexpr NamedConstant module_clearance{"module_clearance", 1.0, "mm", "policy",
    "gap every top-face courtyard keeps from the module body, for its outline and mating tolerance and for seating and lifting it"};
inline constexpr NamedConstant module_stack_height{"module_stack_height", 1.5, "mm", "physical",
    "board-to-board distance of the mated Hirose DF40C-100DS-0.4V(51) receptacle and DF40C-100DP-0.4V(51) header; "
    "Hirose DF40 Series catalog 2013.11, pages 3 and 4: a receptacle with no stacking-height code stacks at 1.5 mm"};
inline constexpr NamedConstant tall_module_clearance{"tall_module_clearance", 3.0, "mm", "policy",
    "gap a top-face part taller than the module's underside keeps from the module body, so the module can be gripped, seated and lifted beside it"};
inline constexpr NamedConstant fanout_floor{"fanout_floor", 3.0, "pins", "policy",
    "the fan-out gate judges only parts with at least this many connected nets"};
inline constexpr NamedConstant relief_reach{"relief_reach", 1.0, "mm", "physical",
    "thermal gap 0.5 plus bridge width 0.5 that the emitter writes for every zone"};
inline constexpr NamedConstant edge_reach{"edge_reach", 0.6, "mm", "policy",
    "the mechanical gate accepts a connector whose courtyard is within this distance of its edge"};
inline constexpr NamedConstant connector_overlap{"connector_overlap", 0.05, "mm", "policy",
    "the connector-spacing gate tolerates this much overlap of connector pad extents"};
inline constexpr NamedConstant band_share{"band_share", 0.5, "ratio", "policy",
    "the connector-spacing gate treats two connectors as sharing an edge at this overlap share"};
inline constexpr NamedConstant overmold_gap{"overmold_gap", 18.0, "mm", "physical",
    "clear gap the connector-spacing gate requires between two overmolded plugs"};
inline constexpr NamedConstant boot_gap{"boot_gap", 3.0, "mm", "physical",
    "gap the connector-spacing gate requires between an overmolded plug and a plain neighbour"};
inline constexpr NamedConstant compare_guard{"compare_guard", 1.0, "nm", "policy",
    "slack demanded of a moved part so floating-point gate comparisons cannot disagree at the limit"};
inline constexpr NamedConstant group_guard{"group_guard", 200.0, "nm", "policy",
    "slack for subsystem distances, which the flow gate rounds to four decimals"};
inline constexpr NamedConstant owner_reach{"owner_reach", 3.0, "mm", "policy",
    "preferred distance from an owned two-pin part to the pin it serves; a soft preference, never a hard rule"};
inline constexpr NamedConstant tap_reach{"tap_reach", 3.0, "mm", "policy",
    "longest stub or detour a test point may add to its net, measured to the nearest other pad of the net or through the test point between two of its pads; user ruling 2026-11-27 (3 mm for every net, so that test points are not antennas)"};
inline constexpr NamedConstant fast_tap_reach{"fast_tap_reach", 1.0, "mm", "policy",
    "longest stub or detour a test point may add to a net whose port kind is a differential pair or a clocked bus; user ruling 2026-11-27 asked for less than the 3 mm of other nets without a figure, and 1 mm is chosen as less than the 1.5 mm test pad itself, so the pad has to sit on the path"};
inline constexpr NamedConstant fast_pull{"fast_pull", 4, "ratio", "policy",
    "weight of a millimetre of airwire on a net whose port kind is a differential pair or a clocked bus, against one for a general signal; the published guides rank such nets first without giving a figure, so the figure is the integrator's"};
inline constexpr NamedConstant power_pull{"power_pull", 2, "ratio", "policy",
    "weight of a millimetre of airwire on a power net that is not a plane, against one for a general signal; a rail's copper is wide and its drop grows with length, and the figure is the integrator's"};
inline constexpr NamedConstant rail_spread{"rail_spread", 3, "sheets", "policy",
    "sheets a power net must reach to count as distribution on a board whose stack-up has a power layer: such a rail is poured on that layer wherever its loads are, so its airwire is no wiring and pulls nothing together; a rail on one or two sheets is a supply between a source and its load and keeps its pull, which keeps its pour compact"};
inline constexpr NamedConstant hole_inset{"hole_inset", 5.0, "mm", "policy",
    "distance of a corner mounting hole from both edges of its corner, before the fixed-part grid"};
inline constexpr NamedConstant mark_inset{"mark_inset", 9.0, "mm", "policy",
    "distance of a corner fiducial from both edges of its corner"};
inline constexpr NamedConstant hold_slack{"hold_slack", 0.25, "mm", "policy",
    "room an owned part keeps beyond its present distance from the pin it serves; one search pitch"};
inline constexpr NamedConstant tether_slack{"tether_slack", 5.0, "mm", "policy",
    "room a part between two multi-pin parts keeps beyond its present distance from each"};
inline constexpr NamedConstant escape_tie{"escape_tie", 2e-3, "mm", "policy",
    "tie width when choosing a pad's nearest courtyard side; twice the gate's, so the kernel never rings fewer sides"};
inline constexpr NamedConstant area_guard{"area_guard", 1e-6, "mm2", "policy",
    "slack demanded of a module-core overlap so the mechanical gate's floating-point area cannot disagree at the limit"};
inline constexpr NamedConstant rear_height_limit{"rear_height_limit", 6.0, "mm", "policy",
    "maximum component height allowed on the bottom face so tall electrolytic capacitors and power inductors stay on the top face for standoff clearance and double-sided reflow retention"};
inline constexpr NamedConstant daughter_rear_height_limit{"daughter_rear_height_limit", 1.20, "mm", "physical",
    "maximum component height allowed on the bottom face of a daughter board beneath its 1.50 mm mated board-to-board mezzanine connector stack height, leaving at least 0.30 mm mechanical clearance to the carrier PCB"};
inline constexpr NamedConstant daughter_stitch_half_width{"daughter_stitch_half_width", 1.85, "mm", "physical",
    "half-width of the opposite-face stitch-via channel centered on a bottom-face module connector so top-face pads cannot block ground stitch vias"};
inline constexpr NamedConstant daughter_stitch_seat_half_mm{"daughter_stitch_seat_half_mm", 0.6, "mm", "physical",
    "half-extent of the opposite-face floorplan reservation centered on a return-path violation contact along the connector centerline"};
inline constexpr NamedConstant local_loop_reach{"local_loop_reach", 1.5, "mm", "policy",
    "preferred same-face pad gap for a two-pin passive bridging two signal pins of the same IC such as bootstrap, charge-pump, or compensation loops"};
inline constexpr std::array adapter_registry{module_clearance, module_stack_height, tall_module_clearance, fanout_floor, relief_reach, edge_reach, owner_reach, local_loop_reach, tap_reach, fast_tap_reach, fast_pull, power_pull, rail_spread,
                                             connector_overlap, band_share, overmold_gap, boot_gap,
                                             compare_guard, group_guard, hole_inset, mark_inset, area_guard, rear_height_limit, daughter_rear_height_limit, daughter_stitch_half_width, daughter_stitch_seat_half_mm,
                                             escape_tie, hold_slack, tether_slack, bypass_reach, reservoir_reach,
                                             pull_reach, series_reach, terminate_reach, filter_reach,
                                             feedback_reach, switching_reach, timing_reach, protect_reach,
                                             sense_reach, indicate_reach, set_reach, limit_reach};
}

struct ServiceInput {
    std::string part, role, owner, pin, via, sheet;
    bool to_module = false;
};

struct AuthoredIntent {
    std::vector<ServiceInput> services;
    std::vector<std::string> released;
    std::map<std::string, std::map<std::string, std::string>> pin_names;
    std::set<std::string> fast_nets;
};

struct AdapterOptions {
    std::string plane_net;
    double edge_clearance = 0;
    std::vector<std::string> overmold_parts;
    double edge_setback = 0;
    AuthoredIntent intent;
    DensityChoice density;
    std::map<std::string, double> pin_amps;
    std::map<std::string, std::string> sense_taps;
};

struct ModelBinding {
    Problem problem;
    Placement placement;
    std::vector<std::array<PcbCheckFootprintPtr, 2>> documents;
    std::vector<bool> mirrors_bottom;
    std::vector<std::string> unresolved;
};

inline bool daughter_rear_class(PartClass part_class) {
    return !presents_on_top(part_class) &&
           part_class != PartClass::mounting_hole &&
           part_class != PartClass::fiducial &&
           part_class != PartClass::test_point;
}

AuthoredIntent authored_intent(const PcbPlacementInput& inputs);
std::set<std::string> module_served(const PcbPlacementInput& inputs);
double role_reach(const std::string& role);

HoldPolicy hold_policy();
struct PathCurrents {
    std::map<std::string, double> pin_amps;
    std::map<std::string, std::string> sense_taps;
    Nm track = 0, copper = 0, reach = 0, sense_reach = 0;
};
std::vector<Claim> heavy_paths(const Problem& problem, const Intent& intent, const PathCurrents& currents, const std::vector<char>& bound);
ModelBinding bind_model(const PcbModel& model, const PcbEmitPolicy& policy, const PcbPlacementGatePolicy* gates,
                        const AdapterOptions& options);
double project_edge_clearance(const JsonNode& project_file);
PcbModel model_with(const PcbModel& base, const ModelBinding& binding, const Placement& placement);
PcbModel model_with(const PcbModel& base, const ModelBinding& binding, const Placement& placement,
                    const Board& board);

struct GateVerdict {
    bool fanout = false, mechanical = false, on_board = false, grouped = false, contracts = false, spacing = false,
         integrity = false, integrity_as_placed = false, spacing_as_placed = false, plug_paths = false;
    bool ok() const { return fanout && mechanical && on_board && grouped && contracts && spacing && integrity && plug_paths; }
    bool ok_as_placed() const {
        return fanout && mechanical && on_board && grouped && contracts && spacing_as_placed && integrity_as_placed;
    }
    std::string text() const;
};

GateVerdict judge_model(const PcbPlacementInput& inputs, const PcbModel& model);

struct TestPointRow {
    std::string reference, net, nearest;
    std::optional<double> stub, detour;
    double limit = 0, allowance = 0;
    bool met = true, rear = false;
};
struct TestPointResult {
    bool ok = true;
    std::vector<TestPointRow> rows;
    std::string summary() const;
};
PlanFigures plan_of(const PcbPlacementInput& inputs, const PcbModel& model, const PcbEmitPolicy& policy, const AdapterOptions& options);
TestPointResult check_test_points(const PcbPlacementInput& inputs, const PcbModel& model, const PcbEmitPolicy& policy,
                                  const AdapterOptions& options);

}
