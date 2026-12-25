#pragma once

#include "schgen/layout_adapter.hpp"
#include "schgen/route_run.hpp"
#include "schgen/route_ampacity.hpp"
#include "schgen/layout_kernel.hpp"

#include "schgen/board_schematic.hpp"

#include "pcb_checks_internal.hpp"
#include "pcb_placement_gates_internal.hpp"
#include "schgen/constraints.hpp"
#include "schgen/mirror.hpp"
#include "schgen/pack.hpp"
#include "schgen/pcb_escape.hpp"
#include "schgen/pcb_scan.hpp"
#include "schgen/placement_integrity.hpp"
#include "schgen/quantize.hpp"
#include "schgen/roles.hpp"
#include "schgen/rules.hpp"
#include "schgen/ratsnest_gate.hpp"
#include "schgen/stackup.hpp"
#include "schgen/thermal_checks.hpp"
#include "schgen/thermal_via_planning.hpp"
#include "schgen/turn.hpp"

#include <algorithm>
#include <cmath>
#include <deque>
#include <filesystem>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <tuple>

namespace schgen::layout::adapter_detail {

inline constexpr std::size_t first_field = 1, second_field = 2, form_field = 3, turn_field = 3;
inline constexpr const char* foreign_group = "\x01layout-foreign-group";
inline constexpr NamedConstant local_rail_max_parts{"local_rail_max_parts", 6, "parts", "policy",
    "maximum connected parts on a non-ground power net treated as a local switched or point-of-load rail that retains placement pull"};
inline constexpr NamedConstant local_rail_max_sheets{"local_rail_max_sheets", 2, "sheets", "policy",
    "maximum sheets on a non-ground power net treated as a local switched or point-of-load rail that retains placement pull"};
inline constexpr NamedConstant via_claim_guard_mm{"via_claim_guard_mm", 1e-4, "mm", "policy",
    "guard margin added to PcbEmitPolicy clearances when claiming preferred thermal via fields so exact-boundary via sites match Problem::rules with compare_guard"};
[[maybe_unused]] inline constexpr std::array layout_adapter_local_registry{
    local_rail_max_parts, local_rail_max_sheets, via_claim_guard_mm};

struct Twins {
    PcbCheckFootprintPtr plain, mirrored;
};

bool starts_with(const std::string& text, std::string_view head);
std::size_t face_slot(Face face);
Face face_named(const std::string& side);
std::string side_name(Face face);
Variant read_variant(const PcbCheckFootprint& footprint);
bool corner_mark(PartClass part_class);
Category category_of(const PcbModel& model, const PcbEmitPolicy& policy, const AdapterOptions& options,
                     const std::string& net);
bool model_overridden(const PcbCheckInstance& instance, const PcbEmitPolicy& policy);
std::map<std::string, Twins> twins_by_name(const PcbModel& model);
PcbCheckFootprintPtr opposite_document(const PcbCheckInstance& instance, const Twins& twins);
std::array<bool, edge_count> escape_flags(const Variant& variant, const Part& part, const Problem& problem);
std::optional<CornerRule> corner_rule(const Board& board, Point at);

void translate_gates(const PcbModel& model, const PcbPlacementGatePolicy& gates, Problem& problem);
void reserve_thermal_fields(const PcbModel& model, const PcbEmitPolicy& policy, const Placement& placement,
                            Problem& problem);
void claim_via_fields(const PcbModel& model, const PcbEmitPolicy& policy, const Placement& placement, Problem& problem);
void mark_connectors(const PcbModel& model, const AdapterOptions& options, const Placement& placement,
                     Problem& problem);
void mark_plug_paths(const PcbModel& model, const Placement& placement, Problem& problem);

Intent resolved_intent(const Problem& problem, const Placement& placement, const AuthoredIntent& authored,
                       std::vector<std::string>& unresolved);

std::vector<char> apply_claim_roles(Problem& problem, Intent& intent);
void mark_crystal_passives(Problem& problem);
void mark_sense_passives(const AdapterOptions& options, Problem& problem);
void mark_thermal_hot(const PcbEmitPolicy& policy, const Intent& intent, const std::vector<char>& regulator,
                      Problem& problem);

}
