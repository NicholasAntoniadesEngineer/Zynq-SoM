#include "schgen/board_entry.hpp"
#include "schgen/board_pipeline.hpp"
#include "schgen/catalog.hpp"
#include "schgen/project.hpp"
#include "schgen/sheet_roles.hpp"

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>

using namespace schgen;

namespace {
std::size_t checks = 0;
void require(bool ok, const std::string& why) {
    ++checks;
    if (!ok) throw std::runtime_error(why);
}
const char* const unclassed_net = "ZZ_UNCLASSED_SIGNAL";
}

int main(int argc, char** argv) {
    try {
        require(argc == 2, "usage: board_entry_contracts REPOSITORY");
        const auto root = std::filesystem::absolute(argv[1]);
        require(open_part_catalog((root / "native/catalog.bin").string()), "the part catalogue opens");
        for (const std::string board : {"carrier", "devkit_mini", "motor_carrier"}) {
            auto paths = resolve_project_paths(root, board);
            const auto entry = check_board_entry(paths);
            require(board_entry_ok(entry), board_entry_report(board, entry));
            require(std::any_of(entry.begin(), entry.end(), [](const auto& c) { return c.name == "module_signal_classes" && c.ok; }),
                    board + " runs the module-signal class check");
        }
        const auto paths = resolve_project_paths(root, "devkit_mini");
        auto authored = author_board_pipeline_inputs(paths);
        const auto roles = load_sheet_roles(paths, authored.circuits);
        require(uncurated_module_signals(paths, authored.circuits, roles).empty(), "the live devkit has every module signal classed");
        const auto connectors = sheet_module_connectors(roles);
        bool renamed = false;
        for (auto& circuit : authored.circuits) {
            const auto found = connectors.find(circuit.name);
            if (renamed || found == connectors.end() || found->second.empty()) continue;
            for (auto& net : circuit.circuit.nets) {
                if (net.name != "FAN_TACH") continue;
                net.name = unclassed_net;
                renamed = true;
            }
        }
        require(renamed, "the devkit carries FAN_TACH on a module-connector sheet");
        const auto missing = uncurated_module_signals(paths, authored.circuits, roles);
        require(missing.size() == 1 && missing.front().net == unclassed_net, "an unclassed module-connector signal is reported by name");
        require(uncurated_module_signal_report(missing).find(unclassed_net) != std::string::npos, "the report names the net to classify");
        close_part_catalog();
        std::cout << "board entry: " << checks << " assertions passed\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
