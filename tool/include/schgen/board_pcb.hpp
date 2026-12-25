#pragma once
#include "schgen/board_inputs.hpp"
#include "schgen/netlist_gate.hpp"
#include "schgen/pcb_emit.hpp"
#include "schgen/rules.hpp"
#include "schgen/rail_currents.hpp"

#include <functional>
#include <list>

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
RailPinCurrents model_pin_currents(const std::vector<ProjectCircuit>& circuits, const PcbPlacementInput& inputs, const PcbModel& model);
// Explicit destination; project configuration is read from the destination to
// preserve caller settings. Files are individually atomically replaced.
struct PlaneChoice {
    bool planned = false, ample = true;
    std::uint64_t power_seed = 0;
    std::size_t tried = 0, asked = 0;
    double missing_mm = 0;
    std::string outcome;
};
struct PouredBoard {
    std::string board_text, report;
    PlaneChoice plane;
};
struct RoutedBoardFiles {
    std::string board_text, report, setup_text, left;
    bool complete = false, ready = false;
    std::string ready_report;
    bool dfm_ok = true;
    std::string dfm_report = {};
};
struct SeriesPairContinuation {
    std::string one, two, net_class, source_one, source_two;
};
std::vector<SeriesPairContinuation> series_pair_continuations(
    const std::vector<CircuitSheetIr>& sheets, const SheetIndex& index, const PcbModel& model);
void propagate_series_pair_classes(
    const std::vector<CircuitSheetIr>& sheets, const SheetIndex& index, PcbModel& model);
std::vector<std::pair<std::string, std::string>> declared_pairs(const std::vector<ProjectCircuit>& circuits);
std::string board_route_setup(const BoardPcbStage& stage);
RoutedBoardFiles route_board_files(const BoardPcbStage& stage, const std::string& board_text, const std::string& project_text);
PouredBoard pour_power_layers(const BoardPcbStage& stage, const std::string& project_text, const PcbEmitPolicy& policy, std::size_t power_seeds, std::size_t threads);
class PourMemo {
public:
    PourMemo(std::size_t power_seeds, std::size_t threads);
    std::size_t power_seeds() const { return seeds_; }
    const PouredBoard& pour(const BoardPcbStage& stage, const std::string& project_text, const PcbEmitPolicy& policy);
private:
    struct Row {
        std::string board, project;
        PouredBoard poured;
    };
    std::size_t seeds_ = 0, threads_ = 0;
    std::list<Row> rows_;
};
struct LayoutSeedChoice {
    std::size_t chosen = 0;
    std::vector<std::size_t> planned;
    bool ample = false;
};
LayoutSeedChoice choose_layout_seed(const std::vector<std::size_t>& order, const std::function<PlaneChoice(std::size_t)>& plan);
std::string board_project_text(const BoardPcbStage& stage, const std::filesystem::path& directory, QuantizationCounts* counts = nullptr);
PouredBoard publish_board_pcb(const BoardPcbStage&, const std::filesystem::path&, PourMemo& pours,
                              QuantizationCounts* = nullptr);
}
