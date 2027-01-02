#pragma once

#include <algorithm>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

namespace schgen {

inline std::filesystem::path repo_preferred_path(
    const std::filesystem::path& preferred,
    const std::filesystem::path& fallback) {
    std::error_code ec;
    if (std::filesystem::exists(preferred, ec)) {
        return preferred;
    }
    return fallback;
}

inline std::string repo_board_name(const std::filesystem::path& board_root) {
    const std::filesystem::path clean = board_root.filename().empty() ? board_root.parent_path() : board_root;
    if (clean.filename() == "inputs" || clean.filename() == "outputs") {
        return clean.parent_path().filename().string();
    }
    return clean.filename().string();
}

inline std::filesystem::path board_output_dir(const std::filesystem::path& board_root) {
    const std::filesystem::path clean = board_root.filename().empty() ? board_root.parent_path() : board_root;
    if (clean.filename() == "inputs") {
        return clean.parent_path() / "outputs";
    }
    return clean;
}

inline std::filesystem::path repo_board_dir(
    const std::filesystem::path& repo,
    const std::filesystem::path& name) {
    if (name.empty()) {
        return repo;
    }
    std::error_code ec;
    if (name.is_absolute()) {
        if (std::filesystem::is_regular_file(name / "inputs" / "board.json", ec)) {
            return name / "inputs";
        }
        return name;
    }
    if (std::filesystem::is_regular_file(repo / "boards" / name / "inputs" / "board.json", ec)) {
        return repo / "boards" / name / "inputs";
    }
    if (std::filesystem::is_regular_file(repo / name / "inputs" / "board.json", ec)) {
        return repo / name / "inputs";
    }
    return repo_preferred_path(repo / "boards" / name, repo / name);
}

inline std::filesystem::path repo_board_output_dir(
    const std::filesystem::path& repo,
    const std::filesystem::path& name) {
    return repo / "boards" / repo_board_name(name) / "outputs";
}

inline std::filesystem::path repo_parts_dir(const std::filesystem::path& repo) {
    return repo_preferred_path(repo / "library" / "parts", repo / "parts");
}

inline std::filesystem::path repo_subsystems_dir(const std::filesystem::path& repo) {
    return repo_preferred_path(repo / "library" / "subsystems", repo / "subsystems");
}

inline std::filesystem::path repo_fabricators_dir(const std::filesystem::path& repo) {
    return repo_preferred_path(repo / "library" / "fabricators", repo / "fabricators");
}

inline std::filesystem::path repo_stackups_file(const std::filesystem::path& repo) {
    return repo_preferred_path(repo / "library" / "stackups.json", repo / "tool" / "stackups.json");
}

inline std::filesystem::path repo_verify_data_dir(const std::filesystem::path& repo) {
    return repo_preferred_path(repo / "library" / "verify", repo / "schgen" / "verify" / "data");
}

inline std::filesystem::path repo_symbols_file(const std::filesystem::path& repo) {
    return repo_preferred_path(
        repo / "library" / "symbols" / "schgen.kicad_sym",
        repo / "schgen" / "lib" / "schgen.kicad_sym");
}

inline std::filesystem::path repo_som_dir(const std::filesystem::path& repo) {
    std::filesystem::path first_match;
    std::error_code ec;
    for (const std::filesystem::path& root : {repo / "boards", repo / "library" / "modules"}) {
        if (!std::filesystem::is_directory(root, ec)) {
            continue;
        }
        std::vector<std::filesystem::path> entries;
        for (const auto& entry : std::filesystem::directory_iterator(root, ec)) {
            if (entry.is_directory(ec)) {
                entries.push_back(entry.path());
            }
        }
        std::sort(entries.begin(), entries.end());
        for (const std::filesystem::path& dir : entries) {
            if (!std::filesystem::is_regular_file(dir / "module.json", ec)) {
                continue;
            }
            if (std::filesystem::is_regular_file(dir / "fp-lib-table", ec)) {
                return dir;
            }
            if (first_match.empty()) {
                first_match = dir;
            }
        }
    }
    return first_match.empty() ? repo / "som" : first_match;
}

inline std::filesystem::path repo_tool_dir(const std::filesystem::path& repo) {
    return repo_preferred_path(repo / "tool", repo / "native");
}

inline std::filesystem::path repo_catalog_file(const std::filesystem::path& repo) {
    return repo_tool_dir(repo) / "catalog.bin";
}

}
