#pragma once
#include "schgen/named_constant.hpp"
#include <array>
#include <memory>
#include "schgen/pcb_escape.hpp"
#include "schgen/pcb_stage_templates.hpp"
#include "schgen/pcb_owned_groups_adapter.hpp"

namespace schgen {
namespace placement_constants {
inline constexpr NamedConstant edge_replan_rounds{"edge_replan_rounds", 4, "rebuilds", "policy",
    "full model rebuilds after a selected-edge mismatch, one per board side: each rebuild fixes the edges the packer chose, so a spill can move a block at most once per side before the assignment repeats"};
inline constexpr std::array placement_registry{edge_replan_rounds};
}
// A packed spill needs a new edge-conditioned zone solve, not a connector-only
// translation. The retry specification preserves non-edge policy verbatim.
FloorplanSpec pcb_edge_replan_spec(const FloorplanSpec&, const FloorplanPlan&);
class PcbEdgeGeometryMismatch : public PcbZoneInfeasible {
  public:
    FloorplanSpec retry_spec;
    PcbEdgeGeometryMismatch(const std::string& message, FloorplanSpec spec)
        : PcbZoneInfeasible(message), retry_spec(std::move(spec)) {}
};
struct PcbPlacementExperiment;
struct PcbPlacementInput {
    FloorplanInput floorplan;
    // Opaque footprint keys agree with floorplan.footprint_of. These are exact
    // source documents, not posed models. Mirroring stays in memory.
    PcbFootprintPool footprints;
    std::map<std::pair<std::string, std::string>, PartFact> part_facts;
    std::optional<PartHeight> fiducial_height;
    std::map<std::string, JsonNode> contracts; // all authored, including inert
    KicadNetlist netlist; // independently extracted board schematic connectivity
    SomInterface som_interface;
    std::map<std::string, PcbCheckFootprintPtr> return_path_footprints;
    std::string interface_bytes;
    ProjectStrings function_map;
    PcbEscapeTriage escape_triage;
    bool two_side = true;
    std::optional<LandSpacingPolicy> land_spacing;
    std::shared_ptr<const PcbPlacementExperiment> experiment;
    TrustedOwnedGroupInputs owned_groups; // compact-only, validated board inputs
};
struct PcbZoneResult {
    FloorplanZoneGeometry geometry;
    PcbFootprintPool footprints;
    std::vector<std::string> fallback_events;
    std::map<std::string, std::size_t> quantization_engagements;
    // Sheet + stable shape index (zero also covers the implicit incumbent).
    // Selector transport is a separate integration; no geometry is replaced.
    std::map<FloorplanShapeKey, OwnedShapeQuality> owned_shape_quality;
};
using PcbPlacementPose = std::tuple<double, double, double, std::string>;
enum class PcbZoneAccountingOwnership { Unspecified, IncludedInFloorplan, SeparateFromFloorplan };
struct PcbPlacementResult {
    PcbModel model;
    FloorplanStage floorplan;
    std::map<std::string, std::map<std::string, PcbPlacementPose>> stages;
    std::vector<std::string> fallback_events;
    // Legacy fallback_events above remains zone prefix + placement events.
    // Import these disjoint observations, never that legacy vector as a delta.
    ExecutionAccounting placement_accounting; // only post-floorplan placement/refit
    ExecutionAccounting zone_accounting;      // actual placement-zone invocation
    PcbZoneAccountingOwnership zone_accounting_ownership = PcbZoneAccountingOwnership::Unspecified;
};
PcbZoneResult build_pcb_zone_geometry(const PcbPlacementInput &, ExecutionFailureReceipt* failure = nullptr);
FloorplanZoneGeometry bind_pcb_zone_shapes(const PcbZoneResult &,
                                           const std::map<std::string, int> &chosen);
// Rebuilds compose terms, metrics, side offers and impedance classes from live
// authored inputs. Caller-supplied prior escape corridors are retained; no
// other precomputed geometry or compose result is reused.
FloorplanInput prepare_pcb_floorplan(const PcbPlacementInput &, const PcbZoneResult &);
// Executes the placed-board stages against an explicitly owned native solve.
// Useful when board generation already owns the physical floorplan result.
PcbPlacementResult place_pcb_model(const PcbPlacementInput &, const PcbZoneResult &,
                                   const FloorplanStage &);
// Explicit ownership for an externally supplied solve; no ancestry guessing.
PcbPlacementResult place_pcb_model_accounted(const PcbPlacementInput &, const PcbZoneResult &,
    const FloorplanStage &, PcbZoneAccountingOwnership, ExecutionFailureReceipt* failure = nullptr);
// Complete build-owned aggregate: plan + separate zones (if any) + placement.
// Unknown ownership rejects. Counts are added with overflow checks; no math runs.
ExecutionAccounting pcb_placement_accounting(const PcbPlacementResult &);
// Production path: derive zones -> native floorplan -> all placement stages ->
// return-path remediation and escape plan. No fixture/model deserialization.
// This constructs a model, not a verification verdict: independent final-model
// placement-contract, placement-flow, compose/coverage and PCB checks remain
// mandatory orchestration steps. Solver feasibility does not replace them.
PcbPlacementResult build_pcb_model(const PcbPlacementInput &, ExecutionFailureReceipt* failure = nullptr);
struct PcbZoneCache;
std::shared_ptr<PcbZoneCache> make_pcb_zone_cache();
PcbPlacementResult build_pcb_model_cached(const PcbPlacementInput& input,
                                          ExecutionFailureReceipt* failure,
                                          PcbZoneCache* cache);
} // namespace schgen
