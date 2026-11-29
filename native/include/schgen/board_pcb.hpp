#pragma once
#include "schgen/board_inputs.hpp"
#include "schgen/netlist_gate.hpp"
#include "schgen/pcb_emit.hpp"
#include "schgen/rules.hpp"

namespace schgen {
// Validate complete connected-pin partitions against live authored circuits.
// Internal net names may change; public rail/port identities may not.
void validate_board_input_connectivity(const std::vector<ProjectCircuit>&,
    const SheetIndex&, const KicadNetlist&);
KicadNetlist board_circuit_netlist(const KicadNetlist& extracted, const std::vector<ProjectCircuit>& circuits);
struct BoardPcbStage {
    std::vector<ProjectCircuit> circuits;
    PcbPlacementInput inputs;
    PcbPlacementResult placement;
    PcbEmissionResult emission;
    rules::Stage reached = rules::Stage::placement;
};
// Complete live construction, not an aggregate verification verdict. No cached
// netlist or placed-board input; callers must apply independent final gates.
// An explicit schematic supports freshly authored isolated builds; omission
// retains the project-root schematic. The supplied file is always extracted.
BoardPcbStage prepare_board_pcb(const ProjectPaths&,
    const NetlistExtractOptions& = {}, const BoardInputOptions& = {},
    const std::filesystem::path& schematic = {});
// Explicit destination; project configuration is read from the destination to
// preserve caller settings. Files are individually atomically replaced.
struct PouredBoard {
    std::string board_text, report;
    bool ample = true;
};
struct RoutedBoardFiles {
    std::string board_text, report, setup_text, left;
    bool complete = false;
};
std::string board_route_setup(const BoardPcbStage& stage);
RoutedBoardFiles route_board_files(const BoardPcbStage& stage, const std::string& board_text, const std::string& project_text);
PouredBoard pour_power_layers(const BoardPcbStage& stage, const std::string& project_text, const PcbEmitPolicy& policy);
PouredBoard publish_board_pcb(const BoardPcbStage&, const std::filesystem::path&,
                              QuantizationCounts* = nullptr);
}
