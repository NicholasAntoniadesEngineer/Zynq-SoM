#include "schgen/run_config.hpp"

#include "schgen/board_entry.hpp"
#include "schgen/catalog.hpp"
#include "schgen/project_catalog.hpp"
#include "schgen/project.hpp"
#include "schgen/project_cli.hpp"

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <stdexcept>

namespace schgen {

const char* const precheck_folder = "precheck";
const char* const place_folder = "place";

namespace {

int run_board_stage(const RunConfig& config, const std::string& board, const std::filesystem::path& file, bool precheck, bool place) {
    const ProjectCatalogPaths catalogue = project_catalog_paths(std::filesystem::current_path(), board);
    if (!compile_part_catalog(catalogue.parts_dir.string(), catalogue.part_catalog.string()))
        throw std::runtime_error("the part catalogue could not be compiled from " + catalogue.parts_dir.string());
    RunConfig chosen = config;
    if (chosen.output == "outputs" || chosen.output == "boards") {
        chosen.output = std::filesystem::path("boards") / "{board}" / "outputs";
    }
    if (precheck) chosen.output = chosen.output / precheck_folder;
    else if (place) chosen.output = chosen.output / place_folder;
    std::vector<std::string> arguments = chosen.board_arguments(board, file);
    if (precheck || place) {
        arguments.erase(std::remove(arguments.begin(), arguments.end(), std::string("--no-render")), arguments.end());
        arguments.push_back(precheck ? "--precheck" : "--stop-after-placement");
        arguments.push_back("--no-render");
    }
    std::vector<char*> raw;
    for (std::string& argument : arguments) raw.push_back(argument.data());
    std::cout << "== " << board << " on " << config.stackup_of(board) << " ==\n";
    const auto result = run_project_command(static_cast<int>(raw.size()), raw.data());
    if (!result) throw std::logic_error("the board command did not run");
    return *result;
}

}

int run_board(const RunConfig& config, const std::string& board, const std::filesystem::path& file, bool precheck) {
    return run_board_stage(config, board, file, precheck, false);
}

std::vector<std::string> failed_entry_boards(const std::vector<std::string>& boards, const std::filesystem::path& file) {
    std::vector<std::string> failed;
    for (const std::string& board : boards) {
        const ProjectCatalogPaths catalogue = project_catalog_paths(std::filesystem::current_path(), board);
        if (!compile_part_catalog(catalogue.parts_dir.string(), catalogue.part_catalog.string()))
            throw std::runtime_error("the part catalogue could not be compiled from " + catalogue.parts_dir.string());
        if (!open_part_catalog(catalogue.part_catalog.string()))
            throw std::runtime_error("the part catalogue could not be opened at " + catalogue.part_catalog.string());
        auto paths = resolve_project_paths(std::filesystem::current_path(), board);
        paths.run_config = std::filesystem::absolute(file);
        const auto checks = check_board_entry(paths);
        close_part_catalog();
        std::cout << board_entry_report(board, checks) << "\n";
        if (!board_entry_ok(checks)) failed.push_back(board);
    }
    return failed;
}

std::optional<int> run_config_command(int argc, char** argv) {
    const bool bare = argc == 1;
    const bool place_only = !bare && std::string(argv[1]) == "place";
    if (!bare && std::string(argv[1]) != "run" && std::string(argv[1]) != "precheck" && !place_only) return std::nullopt;
    const bool precheck_only = !bare && std::string(argv[1]) == "precheck";
    const RunArguments request = parse_run_arguments(bare ? std::vector<std::string>{} : std::vector<std::string>(argv + 2, argv + argc), {});
    const RunConfig config = load_run_config(request.file);
    const auto boards = chosen_boards(config, request.boards);
    const auto failed = failed_entry_boards(boards, request.file);
    if (!failed.empty()) {
        std::cout << "ENTRY CHECKS FAILED on";
        for (const auto& board : failed) std::cout << " " << board;
        std::cout << ": no board was run\n";
        return 1;
    }
    if (place_only) {
        std::vector<std::string> stopped;
        for (const std::string& board : boards) {
            std::cout << "== place " << board << ": bare placed seeds ==\n";
            if (run_board_stage(config, board, request.file, false, true) != 0) stopped.push_back(board);
        }
        if (!stopped.empty()) {
            std::cout << "PLACE FAILED on";
            for (const auto& board : stopped) std::cout << " " << board;
            std::cout << ": the reports are in " << (config.output / place_folder).string() << "\n";
            return 1;
        }
        std::cout << "PLACE PASSED on every board; the placed seeds are in " << (config.output / place_folder).string() << "\n";
        return 0;
    }
    std::vector<std::string> stopped;
    for (const std::string& board : boards) {
        std::cout << "== precheck " << board << ": every gate that needs no layout ==\n";
        if (run_board(config, board, request.file, true) != 0) stopped.push_back(board);
    }
    if (!stopped.empty()) {
        std::cout << "PRECHECK FAILED on";
        for (const auto& board : stopped) std::cout << " " << board;
        std::cout << ": no board was laid out; the reports are in " << (config.output / precheck_folder).string() << "\n";
        return 1;
    }
    if (precheck_only) {
        std::cout << "PRECHECK PASSED on every board; the reports are in " << (config.output / precheck_folder).string() << "\n";
        return 0;
    }
    int status = 0;
    for (const std::string& board : boards) {
        const int result = run_board(config, board, request.file, false);
        if (result != 0) status = result;
    }
    return status;
}

}
