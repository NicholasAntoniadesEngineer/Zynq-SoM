#include "schgen/board_entry.hpp"

#include "schgen/board_check.hpp"
#include "schgen/board_pipeline.hpp"
#include "schgen/board_power.hpp"
#include "schgen/circuit.hpp"
#include "schgen/json.hpp"
#include "schgen/link.hpp"
#include "schgen/pcb_checks.hpp"
#include "schgen/pcb_escape.hpp"
#include "schgen/run_config.hpp"

#include <algorithm>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <sstream>

namespace schgen {

namespace {
const char* const signal_class = "SIGNAL";
}

std::vector<UncuratedModuleSignal> uncurated_module_signals(const ProjectPaths& paths,
        const std::vector<ProjectCircuit>& circuits, const SheetRoles& roles) {
    const auto mapping = link_mapping_from_json(parse_json_file((paths.project_root / "som_mapping.json").string()),
                                                paths.module.do_not_load_straps);
    auto functions = mapping.function_map;
    for (const auto& [key, value] : mapping.pudc_straps) functions[key] = value;
    const ProjectStrings function_map(functions.begin(), functions.end());
    const auto triage = load_escape_triage(paths.project_root, paths.module.escape_triage, paths.module_root.string());
    std::vector<UncuratedModuleSignal> missing;
    std::set<std::string> seen;
    for (const auto& entry : sheet_module_connectors(roles)) {
        const std::string& sheet = entry.first;
        const std::string& connector = entry.second;
        if (connector.empty()) continue;
        const auto circuit = std::find_if(circuits.begin(), circuits.end(), [&](const auto& c) { return c.name == sheet; });
        if (circuit == circuits.end()) continue;
        for (const auto& net : circuit->circuit.nets) {
            if (net.name.empty() || seen.count(net.name) || pcb_classify_net(net.name) != signal_class) continue;
            if (std::none_of(net.pins.begin(), net.pins.end(), [&](const auto& pin) { return pin.ref == connector; })) continue;
            seen.insert(net.name);
            try {
                (void)classify_pcb_escape_signal(net.name, function_map, triage);
            } catch (const PcbEscapeError&) {
                const auto found = std::find_if(function_map.begin(), function_map.end(), [&](const auto& p) { return p.first == net.name; });
                missing.push_back({sheet, net.name, found == function_map.end() ? net.name : found->second});
            }
        }
    }
    return missing;
}

std::string uncurated_module_signal_report(const std::vector<UncuratedModuleSignal>& missing) {
    std::ostringstream out;
    out << missing.size() << " signal net(s) on the module connectors have no class in escape_triage.json"
        << " (the board's file or the module's rules); add a curated row for each:";
    for (const auto& row : missing) out << "\n  " << row.sheet << ": " << row.net << " (function " << row.function << ")";
    return out.str();
}

std::vector<BoardEntryCheck> check_board_entry(const ProjectPaths& paths) {
    std::vector<BoardEntryCheck> out;
    const auto step = [&](const std::string& name, const std::function<std::pair<bool, std::string>()>& body) {
        try {
            const auto [ok, detail] = body();
            out.push_back({name, ok, detail});
            return ok;
        } catch (const std::exception& error) {
            out.push_back({name, false, error.what()});
            return false;
        }
    };
    std::optional<BoardAuthoredProject> authored;
    std::optional<SheetRoles> roles;
    const bool inputs = step("inputs", [&] {
        authored = author_board_pipeline_inputs(paths);
        return std::make_pair(true, std::to_string(authored->circuits.size()) + " sheets authored");
    });
    step("board_definition", [&] {
        const auto result = check_board_definition(paths.repository_root, paths.project_root,
            paths.run_config ? *paths.run_config : paths.repository_root / run_config_file);
        const auto text = result.text();
        return std::make_pair(result.ok(), text.substr(0, text.find('\n')));
    });
    if (!inputs) return out;
    const bool roles_loaded = step("sheet_roles", [&] {
        roles = load_sheet_roles(paths, authored->circuits);
        return std::make_pair(true, std::to_string(roles->size()) + " sheet roles");
    });
    std::vector<CircuitSheetIr> sheets;
    for (const auto& circuit : authored->circuits) sheets.push_back(circuit.circuit);
    step("layout_intent", [&] {
        const auto intent = check_layout_intent(sheets);
        return std::make_pair(intent.ok, intent.summary());
    });
    if (!roles_loaded) return out;
    step("power_policy", [&] {
        (void)load_board_power_policy(paths, authored->circuits, *roles);
        return std::make_pair(true, std::string("power data resolves on every rail"));
    });
    step("module_signal_classes", [&] {
        const auto missing = uncurated_module_signals(paths, authored->circuits, *roles);
        if (missing.empty()) return std::make_pair(true, std::string("every module-connector signal has an escape class"));
        return std::make_pair(false, uncurated_module_signal_report(missing));
    });
    return out;
}

bool board_entry_ok(const std::vector<BoardEntryCheck>& checks) {
    return !checks.empty() && std::all_of(checks.begin(), checks.end(), [](const auto& check) { return check.ok; });
}

std::string board_entry_report(const std::string& board, const std::vector<BoardEntryCheck>& checks) {
    std::ostringstream out;
    out << "ENTRY " << board << ": " << (board_entry_ok(checks) ? "PASS" : "FAIL");
    for (const auto& check : checks) out << "\n  " << (check.ok ? "PASS " : "FAIL ") << check.name << ": " << check.detail;
    return out.str();
}

}
