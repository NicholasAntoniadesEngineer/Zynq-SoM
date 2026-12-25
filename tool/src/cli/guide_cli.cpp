#include "schgen/guide_cli.hpp"

#include <iostream>
#include <sstream>
#include <string_view>

namespace schgen {
namespace {

std::string guide_layout_section() {
    return
        "# schgen Offline AI & Human Workflow Guide\n\n"
        "## 1. Repository Layout\n"
        "  tool/                                      C++17 EDA engine (src/, include/schgen/, tests/, bin/schgen)\n"
        "  library/                                   Board-agnostic parts/, subsystems/, stackups.json, verify/\n"
        "  boards/<board>/{inputs,outputs}/           Board inputs and generated outputs\n"
        "  docs/schemas/                              JSON schema templates for subsystems and boards\n"
        "  AGENTS.md                                  Top-level repo & C++ rules\n"
        "  .agents/skills/schgen-board-designer/SKILL.md  Full end-to-end designer skill reference\n\n";
}

std::string guide_parts_section() {
    return
        "## 2. Component Sourcing & Import (LCSC for JLCPCB ONLY)\n"
        "  - Hard rule: every BOM part must be an in-stock LCSC part (stock > 0) for JLCPCB assembly,\n"
        "    with a valid KiCad footprint AND 3D model (.wrl or .step). No DigiKey/Mouser-only parts.\n"
        "  - Live LCSC stock check:\n"
        "    curl -sS \"https://wmsc.lcsc.com/ftps/wm/product/detail?productCode=<Cxxxxxx>\" | \\\n"
        "      python3 -c 'import sys,json; d=json.load(sys.stdin)[\"result\"]; print(d[\"productModel\"], \"stock:\", d[\"stockNumber\"])'\n"
        "  - Import workflow:\n"
        "    1. Register courtyard class in library/parts/courtyard_classes.json\n"
        "       (general | connector | canned_capacitor | crystal | grid_array).\n"
        "    2. ./tool/bin/schgen part-import --parts-root library/parts --lcsc <Cxxxxxx>\n"
        "    3. Register metadata in: library/parts/part_facts.json, library/parts/part_ratings.json,\n"
        "       library/parts/assembly_facts.json, and library/verify/lcsc_values.json.\n"
        "    4. Rebuild catalog: cmake --build tool/build/fast -j4 --target schgen\n\n";
}

std::string guide_subsystems_section() {
    return
        "## 3. Declarative JSON Subsystems (Zero C++ Rebuild)\n"
        "  - Author library/subsystems/<name>/subsystem.json (schema: \"schgen.subsystem/1\", see docs/schemas/subsystem.json).\n"
        "    Declare interface, parts, nets, unconnected pins, ports, draws, and passive purpose.\n"
        "  - Register declarations and usages in library/subsystems/component_basis.json (schema: \"schgen.component_basis/1\"):\n"
        "    \"declarations\": [{\"name\": \"subsystems.<KEY>\", \"value\": \"...\", \"unit\": \"...\", \"basis\": \"...\", \"class\": \"datasheet\", \"numeric\": false}]\n"
        "    \"uses\": [{\"sheet\": \"<name>\", \"target\": \"<ref>\", \"attribute\": \"value\", \"declaration\": \"subsystems.<KEY>\", \"type\": \"Device:R\" | \"Device:C\"}]\n"
        "  - Validate subsystems & basis:\n"
        "    ./tool/bin/schgen subsystem-check\n"
        "    ./tool/bin/schgen basis-check\n\n";
}

std::string guide_board_section() {
    return
        "## 4. Board Creation\n"
        "  - Create boards/<name>/inputs/ with all 7 files (templates in docs/schemas/):\n"
        "    board.json, project.json, som_mapping.json, escape_triage.json,\n"
        "    sheet_index.json, component_basis.json, research/si_spec.json\n"
        "  - Add <name> to schgen.json using a zero-surcharge standard JLCPCB stackup:\n"
        "    4L: JLC04161H-3313 | 6L: JLC06161H-3313 | 8L: JLC08161H-3313 | 10L: JLC10161H-2116\n"
        "  - Validate before running:\n"
        "    ./tool/bin/schgen board-check --project <name>\n"
        "    ./tool/bin/schgen basis-check\n\n";
}

std::string guide_commands_section() {
    return
        "## 5. Build, Route, Render & Verify Commands\n"
        "  - Full end-to-end build:      ./run <board>\n"
        "  - Fast schematic precheck:    ./tool/bin/schgen board --project <name> --precheck\n"
        "  - Power plane pour:           ./tool/bin/schgen route-power BOARD PROJ LAYER[,LAYER...] CLASS SETUP POWER_SEEDS THREADS BOARD_OUT\n"
        "  - Signal routing:             ./tool/bin/schgen route-try [--resume] [--order N] BOARD PROJ SETUP BOARD_OUT\n"
        "  - EE scorecard & route check: ./tool/bin/schgen route-check --scorecard-json out.json BOARD PROJ SETUP\n"
        "  - DFM check:                  ./tool/bin/schgen route-dfm BOARD\n"
        "  - Layer copper PNGs:          ./tool/bin/schgen render-layers --pcb BOARD -o DIR --dpi 300\n"
        "  - 8x enclosure 3D renders:    ./tool/bin/schgen render3d --pcb BOARD -o DIR\n\n";
}

std::string guide_dod_section() {
    return
        "## 6. Mandatory Definition of Done Gates\n"
        "  - Schematics: ERC = 0 errors, pin_completeness = PASS, bom_values = PASS, part_rules = PASS.\n"
        "  - Routing & DRC: 100% routed (0 open nets), route-check = PASS (0 keep-outs), KiCad DRC = 0 errors, 0 unconnected.\n"
        "  - Visual outputs: per-layer PNGs + combined copper PNGs + 8x enclosure-dimensioned 3D PNGs.\n"
        "  - Holistic Lead EE audit: inspect full-board signal, power, and per-layer PNGs + SI/power/return/thermal reports\n"
        "    across high-speed signals, low-speed signals, and power/planes (0 CRITICAL findings required).\n"
        "  - Microscopic audit: 20-tile 1200-DPI signal copper inspection must achieve 0 CRITICAL findings.\n"
        "  - Build report: reports/build_metrics.json and reports/build_metrics.md written with verdict PASS.\n";
}

}

std::string offline_guide_markdown() {
    std::ostringstream out;
    out << guide_layout_section()
        << guide_parts_section()
        << guide_subsystems_section()
        << guide_board_section()
        << guide_commands_section()
        << guide_dod_section();
    return out.str();
}

std::optional<int> run_guide_command(int argc, char** argv) {
    if (argc < 2 || std::string_view(argv[1]) != "guide") return std::nullopt;
    if (argc == 3 && (std::string_view(argv[2]) == "--help" || std::string_view(argv[2]) == "-h")) {
        std::cout << "usage: schgen guide\n  prints the offline AI & human workflow guide\n";
        return 0;
    }
    if (argc != 2) {
        std::cerr << "usage: schgen guide\n";
        return 2;
    }
    std::cout << offline_guide_markdown();
    return 0;
}

}
