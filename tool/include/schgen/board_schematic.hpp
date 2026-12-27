#pragma once

#include "schgen/netlist_gate.hpp"
#include "schgen/schematic_place.hpp"

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace schgen {

class BoardSchematicError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// The caller assigns persistent project-local bands; sheet order controls page
// order only. Local numeric reference suffixes must be <1000. No source reloads.
std::string board_renamed_ref(const std::string& ref, std::int64_t band,
                              const std::string& sheet = {});

struct BoardPhysicalPackages {
    std::map<std::pair<std::string, std::string>, std::string> canonical_ref;
    std::map<std::string, std::string> raw_to_canonical;
    std::map<std::string, std::set<std::string>> merged_sheets;
    std::set<std::pair<std::string, std::string>> secondary_units;

    std::string ref_of(const std::string& sheet, const std::string& part_ref,
                       const std::string& fallback) const;
    std::string canonical_of_raw(const std::string& raw_ref) const;
    bool is_secondary(const std::string& sheet, const std::string& part_ref) const;
    bool owns_or_merges_sheet(const std::string& ref, const std::string& sheet) const;
};

BoardPhysicalPackages board_physical_packages(
    const std::vector<CircuitSheetIr>& sheets,
    const std::map<std::string, std::int64_t>& bands = {});
KicadNetlist merge_multi_unit_netlist(
    const KicadNetlist& netlist,
    const BoardPhysicalPackages& packages);

SchematicDesign uniquify_board_design(const SchematicDesign& design, std::int64_t band);
void strip_duplicate_board_flags(std::vector<SchematicDesign>& designs, SymbolLibrary& library);

struct BoardSheetDesign {
    SchematicDesign design;
    std::int64_t reference_band = 0;
    std::optional<std::string> page_of = std::nullopt;
};
struct BoardPlacedSheet {
    std::string name;
    SchematicDesign design;  // Uniquified, hierarchical (standalone=false).
    std::string symbol_uuid;
    std::optional<std::string> page_of = std::nullopt;
    const std::string& sheet() const { return page_of ? *page_of : name; }
};
using BoardSheetPages = std::map<std::string, std::vector<std::string>>;
std::size_t remove_stale_sheet_pages(const std::filesystem::path& directory, const std::string& suffix,
    const BoardSheetPages& drawn);
struct BoardHierarchy {
    SchematicDesign root;
    std::string root_uuid;
    std::vector<BoardPlacedSheet> sheets;
};

// Pure assembly, not a gate verdict. Child and root emission use the existing
// native emitter. Rejects collisions, unsafe output paths and an unplaceable
// hierarchy instead of silently omitting sheets. All input values are copied.
BoardHierarchy make_board_hierarchy(const std::vector<BoardSheetDesign>& sheets,
    SymbolLibrary& library, const std::string& root_name = "board",
    const std::string& sheet_subdir = {}, QuantizationCounts* counts = nullptr);

struct BoardNetlistResult {
    std::size_t failures = 0;
    std::vector<std::string> lines;
    // Root ERC is informational in the original board gate, not hidden or
    // conflated with connectivity. Command orchestration may enforce it.
    bool erc_ran = false;
    int erc_exit_code = 0;
    std::filesystem::path erc_report;
    bool ok() const { return failures == 0; }
    std::string summary() const;
};

// Every public PORT and POWER/GROUND net is checked, in sorted port-then-rail
// order. Same-sheet internal SIGNAL names are not linked by this gate.
BoardNetlistResult check_board_netlist(const std::vector<BoardPlacedSheet>& sheets,
    const ExtractedNetlist& extracted, SymbolLibrary& library);
// Live extraction and root ERC; writes board_gate.txt and board.erc.rpt in the
// requested report directory. No cached netlist or success fallback.
BoardNetlistResult check_board_netlist(const std::vector<BoardPlacedSheet>& sheets,
    const std::filesystem::path& root_path, const std::filesystem::path& reports_dir,
    SymbolLibrary& library, const NetlistExtractOptions& options = {});

struct BoardPreparedSheet {
    SchematicPlacement placement;
    SchematicRoutedSheet routed;
};
struct BoardSheetInput {
    CircuitSheetIr circuit;
    std::int64_t reference_band = 0;
    // Previously computed native placements may be reused; this never skips
    // completeness, input-driver, visual or emitted-netlist checks.
    std::optional<BoardPreparedSheet> prepared;
    std::optional<std::string> page_of = std::nullopt;
};
struct BoardSchematicOptions {
    std::string root_name = "board";
    std::string sheet_subdir;
    std::filesystem::path reports_dir;  // Empty means output directory.
    NetlistExtractOptions extraction;
    // Zero selects min(8, hardware concurrency); never exceeds sheet count.
    // Emission/library access stays sequential. Results/errors retain input order.
    std::size_t netlist_workers = 0;
    std::string project_name = {};
    QuantizationCounts* counts = nullptr;
};
struct BoardSheetGateResult {
    std::string name;
    ElectricalValidationResult electrical;
    VisualResult visual;
    NetlistGateResult netlist;
    bool ok() const { return electrical.ok() && visual.ok && netlist.ok; }
};
struct BoardSchematicResult {
    std::filesystem::path root_path, project_path;
    std::vector<BoardSheetGateResult> per_sheet;
    BoardNetlistResult board;
    std::vector<std::string> per_sheet_failures;
    std::string report;  // Ordered board-stage console report, no trailing LF.
    bool ok() const;
};

// Complete board.py stage. Missing placements use the real native placer and
// router. Every emitted uniquified sheet is independently exported and gated;
// the root hierarchy is then exported and checked even after sheet failures.
// Link/SoM policy and other whole-command gates remain caller-owned; no project
// configuration, source JSON or shared output path is inferred here.
BoardSchematicResult build_board_schematic(const std::vector<BoardSheetInput>& sheets,
    SymbolLibrary& library, const std::filesystem::path& outdir,
    const BoardSchematicOptions& options = {});

// Existing unrelated project JSON fields survive; meta and erc are replaced as
// in board.py. Output uses Python json.dumps(indent=2) spelling and final LF.
std::string board_project_json(const JsonNode& existing, const std::string& root_name);
KicadNetlist board_sheet_netlist(const KicadNetlist& extracted, const std::set<std::string>& sheets);
std::string strip_board_report_timestamp(const std::string& report);

}  // namespace schgen
