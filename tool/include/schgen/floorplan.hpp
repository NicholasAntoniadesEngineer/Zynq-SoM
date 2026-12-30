#pragma once
#include "schgen/execution_failure.hpp"
#include "schgen/board_decision_policy.hpp"
#include "schgen/owned_shape_quality.hpp"

#include "schgen/circuit.hpp"
#include "schgen/execution_accounting.hpp"
#include "schgen/constraints.hpp"
#include "schgen/json.hpp"
#include "schgen/link.hpp"
#include "schgen/occupancy.hpp"
#include "schgen/pcb_scan.hpp"
#include "schgen/power_checks.hpp"
#include "schgen/project.hpp"
#include "schgen/sheet_roles.hpp"

#include <map>
#include <memory>
#include <filesystem>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace schgen {
struct JointSeparationWork;
struct FloorplanExperiment;

// Millimetres throughout. Box4 is x0,y0,x1,y1; Pose is x,y,width,height.
// Zone offsets are board-local until translated by the selected block pose.
// Containers whose source order affects ties use vectors; maps are sorted keys.
using FloorplanPoint = std::pair<double, double>;
using FloorplanOffsets = std::map<std::string, FloorplanPoint>;
using FloorplanRotations = std::map<std::string, double>;
using FloorplanShapeKey = std::pair<std::string, int>;

struct FloorplanPull {
    std::string to;
    double weight = 0.0;
    std::string face = "center";
    bool exclusive = false;
    std::string basis;
    // Keep omitted optional fields omitted when exporting a declarative seed.
    bool face_present = false, exclusive_present = false;
};
struct FloorplanAnchor {
    std::optional<std::string> side, near, layer;
    std::optional<FloorplanPull> pull;
};
struct FloorplanSpec {
    std::optional<FloorplanPoint> outline;  // nullopt == "auto"
    std::map<std::string, std::vector<std::string>> edges, ordered_edges;
    std::map<std::string, FloorplanAnchor> interior;
    std::string source;
    std::map<std::string, std::string> edge_of() const;
    std::map<std::string, int> edge_order() const;
    std::map<std::string, std::string> layer_of() const;
    std::set<std::string> names() const;
};
class FloorplanError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};
class FloorplanSpecError : public FloorplanError {
public:
    using FloorplanError::FloorplanError;
};
// Exhausted packing search, not malformed input or infrastructure failure.
class FloorplanPackingInfeasible : public FloorplanError {
public:
    explicit FloorplanPackingInfeasible(const std::string& message,
                                       std::set<std::string> subjects = {})
        : FloorplanError(message), rejected_subjects(std::move(subjects)) {}
    // Subjects of observed failed seating/required-shape checks across ALL
    // attempted policies and outlines. These are search hints, not a proof
    // that these sheets caused a collision or that other sheets cannot help.
    // Empty means no named rejection was observed, not that a layout exists.
    std::set<std::string> rejected_subjects;
};
// An explicitly requested diagnostic policy excludes a reservation pass;
// distinct from both exhausted packing search and malformed/failing inputs.
class FloorplanReservationExcluded : public FloorplanError {
public:
    using FloorplanError::FloorplanError;
};

// A resolved footprint is parsed once. Providers retain the exact document,
// including duplicate/unnumbered pads and mirrored variants; consumers must not
// reconstruct copper from courtyard dimensions. Keys are opaque stable IDs
// (normally source paths), never interpreted as instructions or Python modules.
struct FloorplanFootprint {
    std::string source;
    Sexpr document;
};
struct FloorplanZoneShape {
    double w = 0.0, h = 0.0;
    FloorplanOffsets top_off, bot_off;
    FloorplanRotations extra_rot;
    std::string tag, side = "top";
    std::map<std::string, std::string> mirror;  // board ref -> footprint key
    // Earlier offer whose physical geometry is identical after swapping only
    // primary-relative maps. Binding independently verifies this provenance.
    std::optional<std::size_t> reservation_source_index;
};
struct FloorplanZoneGeometry {
    std::map<std::string, FloorplanPoint> zone_box;
    std::map<std::string, FloorplanOffsets> top_off, bot_off;
    std::map<std::string, std::string> side_of, resolvable;
    std::map<std::string, Box4> bbox_of;
    std::map<std::string, std::vector<std::string>> refs_by_sheet;
    std::vector<std::string> mh_refs, deferred;
    FloorplanRotations conn_rot, zone_extra_rot;
    std::map<std::string, std::string> conn_edge;
    std::map<std::string, std::vector<FloorplanZoneShape>> shapes;
    std::set<std::string> mirror_refs;
    std::set<std::string> dual_face_refs;
    std::set<std::string> ic_refs;
    std::set<std::string> sens_refs;
    std::set<std::string> xtal_refs;
    std::map<std::string, Box4> thermal_pour_of;
};

// Shared contract transport for the compose stage. Domain logic stays native;
// JSON is only an input/report boundary, not a callback/evaluator escape hatch.
struct FloorplanTerm {
    std::string kind, sheet, subject, target_raw;
    std::optional<double> bound;
    std::string basis;
    bool enforced = false;
    std::vector<std::string> output_roles, out_refs;
    // Compact hard-facing terms cannot defer their sign check to a later gate.
    // Transport with the term so legalize(false) fallback retains enforcement.
    bool require_positive_facing = false;
    // Optimisation intent is distinct from feasibility. In particular an
    // area-derived flow distance is not an authored hardware upper bound.
    bool prefer_short_flow = false;
    std::string target() const;
};
struct FloorplanTermIndex {
    std::vector<FloorplanTerm> hard, soft, na;
};
struct FloorplanLocalMetrics {
    std::vector<std::tuple<std::string, double, double>> offsets;
    std::vector<std::tuple<std::string, double, double, double, double>> pad_union;
    FloorplanPoint zone_wh{};
};
struct FloorplanTermEval {
    FloorplanTerm term;
    double measured = 0.0, bound = 0.0, margin = 0.0;
    bool ok = false;
    std::string note;
};
struct FloorplanComposeInput {
    FloorplanTermIndex index;
    std::map<std::string, FloorplanLocalMetrics> metrics;
    std::map<FloorplanShapeKey, FloorplanLocalMetrics> shape_metrics;
    std::map<std::pair<std::string, std::string>, int> channel_demand;
    std::vector<std::pair<std::string, Box4>> corridors;
    std::set<std::string> wired_participants;
};
struct FloorplanLegalizeVar {
    std::string name;
    double w = 0.0, h = 0.0;
    FloorplanPoint seed{};
    double x = 0.0, y = 0.0;
};
struct FloorplanPrimaryFanout {
    Halo reach{}, inset{};
    // Occupancy face mask. Zero normally denotes a logical exclusion rectangle
    // with nominal separation; component_only explicitly selects a physical
    // child decomposition instead (validated below, never inferred from zero).
    int mask = 0;
    // Complete union of primary and selected child reservation faces.
    // Zero means unknown: retain conservative rectangle separation.
    int occupied_mask = 0;
    // Complete selected reservations, not an arbitrary subset. Absent keeps
    // conservative geometry; an engaged empty vector proves no children.
    std::optional<std::vector<Comp>> children = std::nullopt;
    // Explicit complete physical decomposition: mask must be zero, children
    // nonempty and occupied_mask their exact union. Not a logical keepout.
    bool component_only = false;
};
struct FloorplanLegalizeInput {
    double board_w = 0.0, board_h = 0.0;
    Box4 som_core_page;
    std::vector<std::pair<std::string, Box4>> fixed_rects;
    FloorplanTermIndex index;
    std::map<std::string, FloorplanLocalMetrics> metrics;
    std::map<std::string, FloorplanPoint> fixed_poses;
    // Planar routing-space heuristic, not an authored hardware minimum.
    // Complete disjoint occupancy masks suppress its pair separation;
    // explicit hard terms in index are still evaluated independently.
    std::map<std::pair<std::string, std::string>, int> channel_demand;
    std::map<std::string, Box4> module_rects;
    std::vector<std::pair<std::string, double>> far_guard;
    double clear = board_decision_policy::floorplan::clear;
    bool compact = false;
    FloorplanPoint origin{25.0, 25.0};
    // Empty preserves the rectangle-only primitive API. When supplied, cover
    // every movable/fixed rectangle with its selected primary geometry.
    std::map<std::string, FloorplanPrimaryFanout> primary_fanout;
    bool report_infeasible_cycle = false; // diagnostic only; no extra solve
    std::function<void()> reservation_retry_started;
    std::function<void()> facing_retry_started;
    std::optional<std::size_t> joint_separation_states;
    std::function<void()> joint_retry_started;
    std::function<void(const JointSeparationWork&,bool)> joint_retry_completed;
    // Called only when the optional compaction pass actually begins. Absence
    // of this event across a failed solve proves disabling compaction cannot
    // change that execution; callers may omit an otherwise duplicate retry.
    std::function<void()> compaction_started;
};

// Compose consumes resolved, selected-shape metrics. A rejected candidate
// leaves movable values intact and appends its reason to log. Malformed
// typed input throws; it must never be interpreted as a feasible candidate.
bool floorplan_legalize_compact(const FloorplanLegalizeInput& input,
    std::vector<FloorplanLegalizeVar>& movable, std::vector<std::string>& log);
bool floorplan_legalize_compact_accounted(const FloorplanLegalizeInput& input,
    std::vector<FloorplanLegalizeVar>& movable, std::vector<std::string>& log,
    QuantizationCounts& counts);
std::vector<FloorplanTermEval> floorplan_evaluate_terms(
    const FloorplanLegalizeInput& input, const FloorplanOffsets& poses);

using FloorplanRegulator = PowerReg;
using FloorplanSiPair = PairSignalSpec;
struct FloorplanConnector {
    std::string ref, value;
    double w = 0.0, h = 0.0;
};
struct FloorplanBlock {
    std::string name, kind;
    double x = 0.0, y = 0.0, w = 0.0, h = 0.0;
    std::string edge;
    std::vector<FloorplanConnector> conns;
    std::vector<std::string> reserved;
    int n_parts = 0;
    double area = 0.0;
    std::vector<std::pair<std::string, int>> j_aff;
    std::string zone;
    std::vector<int> notes;
    std::optional<int> order_hint;
    bool pinned = false;
    std::optional<FloorplanPull> pull;
    int shape_idx = 0;
    std::string side = "top", layer_pref = "top";
    Halo fanout_reach, fanout_inset;
    double cx() const { return x + w / 2; }
    double cy() const { return y + h / 2; }
};
struct FloorplanDecision {
    std::string step, kind, name;
    JsonNode value;  // heterogeneous diagnostic scalar, never executable
    std::vector<std::pair<std::string, JsonNode>> inputs;
    // Registered explanatory text, including formula/source and indentation.
    // Kept with the value so a replay never needs a process-global registry.
    int depth;  // Every decision construction supplies its nesting depth.
    std::string text;
};
struct FloorplanAccounting {
    std::vector<FloorplanDecision> decisions;
    std::vector<std::string> fallback_events;  // ordered, snapshot/replay exact
    std::map<std::string, std::size_t> quantization_engagements;
};
struct FloorplanPlan {
    SomOutline som;
    std::string som_source;
    double board_w = 0.0, board_h = 0.0, som_x = 0.0, som_y = 0.0;
    std::string outline_note;
    std::vector<FloorplanBlock> edge_blocks, interior_blocks;
    double factor = board_decision_policy::floorplan::small_part_routing_factor;
    std::vector<std::string> spilled, composition;
    int dec_count = 0;
    double dec_radius = 0.0;
    bool punch_free = true;
    FloorplanAccounting accounting;
};

// The PCB provider resolves each source footprint once and supplies both the
// zone model and fixed-part footprints. Missing resolutions remain explicit;
// missing keys referenced by geometry are errors, not guessed dimensions.
struct FloorplanInput {
    std::vector<CircuitSheetIr> sheets;
    SheetRoles roles;
    LinkResult link;
    std::vector<FloorplanRegulator> regulators;
    PowerPolicy power;
    // Researched per-net SI data for Markdown reporting. No per-kind fallback.
    std::vector<FloorplanSiPair> si_pairs;
    std::string si_source;
    SomOutline som;
    std::string som_source;
    std::optional<FloorplanSpec> spec;
    ProjectConfig project;
    SheetIndex sheet_index;
    FloorplanZoneGeometry geometry;
    std::map<std::string, FloorplanFootprint> footprints;
    std::map<std::string, std::string> footprint_of;  // source footprint -> key
    std::map<std::string, FloorplanPoint> courtyard_dims; // part library -> w,h
    std::map<std::string, std::string> impedance_net_classes; // net -> class
    FloorplanComposeInput compose;
    FloorplanPoint origin{25.0, 25.0};
    std::optional<FloorplanPoint> module_offset;  // explicit env/CLI override
    double cross_budget_k = 3.0;
    double place_clear = 0.5;  // explicit SCHGEN_PLACE_CLEAR equivalent
    // Opt-in compact-placement search; independent final board gates unchanged.
    bool compact_search = false;
    // Prior native zone-stage accounting is retained, not reset by sizing.
    FloorplanAccounting accounting;
    // Null by default: no observation snapshots or experiment parameter changes.
    std::shared_ptr<const FloorplanExperiment> experiment;
    OwnedShapeQualityTable owned_shape_quality; // compact zone snapshot, stable sheet/index keys
    std::map<std::string, std::size_t> edge_choice;
    std::size_t daughter_seed = 0;
    std::size_t daughter_stride = 0;
    std::vector<std::pair<std::string, std::string>> return_path_violations;
    std::size_t worker_threads = 0;
};

struct FloorplanSheetEdge {
    std::string edge;
    bool stated = false;
    std::vector<std::string> candidates;
};
std::map<std::string, FloorplanSheetEdge> floorplan_sheet_edges(const FloorplanInput& in);

FloorplanSpec floorplan_spec_from_json(
    const JsonNode& raw, const std::string& source,
    const std::optional<std::set<std::string>>& valid_names = std::nullopt);
std::optional<FloorplanSpec> load_floorplan_spec(
    const std::string& path,
    const std::optional<std::set<std::string>>& valid_names = std::nullopt);
JsonNode export_floorplan_spec(const FloorplanPlan& plan);
// Declarative seed bytes: Python-compatible indent=2, ASCII escapes, final LF.
// Pull weights are typed doubles and are emitted with float spelling.
std::string render_floorplan_spec_json(const FloorplanPlan& plan);
std::filesystem::path write_floorplan_spec(const FloorplanPlan& plan,
                                         const std::filesystem::path& path);
FloorplanPlan build_floorplan(const FloorplanInput& input, ExecutionFailureReceipt* failure = nullptr);
std::string render_floorplan_svg(const FloorplanPlan& plan,
                                 QuantizationCounts* counts = nullptr);
std::string render_floorplan_md(const FloorplanPlan& plan,
                                const FloorplanInput& input);
std::string render_floorplan_ledger(const FloorplanPlan& plan);
JsonNode floorplan_plan_json(const FloorplanPlan& plan);

// Report reuse is explicit and value-owned: no board globals, source reload,
// solver callback, or mutable process-wide render context. A PCB invocation
// retains this stage before mutating its downstream instance placement.
struct FloorplanDocuments {
    std::string svg, markdown;
    ExecutionAccounting accounting;
};
struct FloorplanStage {
    FloorplanPlan plan;
    FloorplanDocuments documents;
};
FloorplanDocuments render_floorplan_documents(const FloorplanPlan& plan,
                                               const FloorplanInput& input, ExecutionFailureReceipt* failure = nullptr);
FloorplanStage generate_floorplan(const FloorplanInput& input, ExecutionFailureReceipt* failure = nullptr);
// Explicit publication boundary; render all documents before calling it.
// Each file is replaced atomically, not a multi-file filesystem transaction.
std::vector<std::filesystem::path> write_floorplan_documents(
    const FloorplanDocuments& documents, const std::filesystem::path& directory);

}  // namespace schgen
