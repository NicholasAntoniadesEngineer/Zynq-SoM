#pragma once

#include <filesystem>
#include <system_error>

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

inline std::filesystem::path repo_board_dir(
    const std::filesystem::path& repo,
    const std::filesystem::path& name) {
    if (name.empty()) {
        return repo;
    }
    if (name.is_absolute()) {
        return name;
    }
    return repo_preferred_path(repo / "boards" / name, repo / name);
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
    return repo_preferred_path(repo / "library" / "modules" / "zynq_som", repo / "som");
}

inline std::filesystem::path repo_tool_dir(const std::filesystem::path& repo) {
    return repo_preferred_path(repo / "tool", repo / "native");
}

inline std::filesystem::path repo_catalog_file(const std::filesystem::path& repo) {
    return repo_tool_dir(repo) / "catalog.bin";
}

}
