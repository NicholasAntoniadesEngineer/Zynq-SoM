#pragma once

#include "schgen/project.hpp"
#include "schgen/sheet_roles.hpp"

#include <string>
#include <vector>

namespace schgen {

struct UncuratedModuleSignal {
    std::string sheet, net, function;
};

std::vector<UncuratedModuleSignal> uncurated_module_signals(const ProjectPaths& paths,
    const std::vector<ProjectCircuit>& circuits, const SheetRoles& roles);
std::string uncurated_module_signal_report(const std::vector<UncuratedModuleSignal>& missing);

struct BoardEntryCheck {
    std::string name;
    bool ok = false;
    std::string detail;
};

std::vector<BoardEntryCheck> check_board_entry(const ProjectPaths& paths);
std::string board_entry_report(const std::string& board, const std::vector<BoardEntryCheck>& checks);
bool board_entry_ok(const std::vector<BoardEntryCheck>& checks);

}
