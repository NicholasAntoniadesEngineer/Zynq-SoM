#pragma once

#include "schgen/json.hpp"
#include "schgen/named_constant.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace schgen {

namespace conflict_constants {
inline constexpr NamedConstant default_crop_margin_mm{"conflict_default_crop_margin_mm", 8.0, "mm", "policy",
    "default spatial expansion margin around target conflict nets and pins when cropping a KiCad PCB snapshot"};
inline constexpr std::array conflict_header_registry{default_crop_margin_mm};
}

enum class ConflictKind { layout, power, pairs, negotiate, dfm };

struct CropRequest {
    std::string pcb_text;
    JsonNode project;
    std::string setup_json;
    std::vector<std::string> target_nets;
    std::vector<std::string> target_pins;
    double margin_mm = conflict_constants::default_crop_margin_mm.value;
};

struct CropResult {
    std::string pcb_text;
    std::string setup_json;
    double width_mm = 0;
    double height_mm = 0;
    std::size_t footprints_kept = 0;
    std::size_t nets_kept = 0;
};

CropResult crop_pcb_conflict(const CropRequest& req);

struct ConflictMetrics {
    bool passed = false;
    double runtime_s = 0;
    int coupled = 0;
    int pairs = 0;
    int open = 0;
    int faults = 0;
    int dfm_errors = 0;
    double missing_mm = 0;
    double area_mm2 = 0;
    std::string detail;
};

struct PromoteOptions {
    std::filesystem::path from_dir;
    std::filesystem::path pcb_file;
    std::filesystem::path pro_file;
    std::filesystem::path setup_file;
    std::filesystem::path layout_file;
    std::filesystem::path checkpoint_file;
    std::filesystem::path out_dir = std::filesystem::path("tool") / "tests" / "conflicts";
    std::string id;
    ConflictKind kind = ConflictKind::negotiate;
    std::string tier;
    std::string board;
    std::vector<std::string> target_nets;
    std::vector<std::string> target_pins;
    std::vector<std::string> only_nets;
    double margin_mm = conflict_constants::default_crop_margin_mm.value;
    std::vector<std::string> power_layers;
    std::string power_class = "POWER";
    std::optional<std::uint64_t> power_seed;
    std::size_t power_seeds = 0;
    std::uint64_t layout_seed = 0;
    bool layout_construct = false;
    bool layout_plan = false;
    bool layout_arrange = false;
    std::size_t route_order = 0;
    std::optional<std::size_t> passes;
    bool expect_pass = true;
    bool run_baseline = true;
};

struct SuiteOptions {
    std::filesystem::path dir = std::filesystem::path("tool") / "tests" / "conflicts";
    std::set<std::string> only_ids;
    std::string tier = "all";
    std::set<ConflictKind> kinds;
    bool update_baseline = false;
    bool force_baseline = false;
};

struct SuiteCaseResult {
    std::string id;
    ConflictKind kind = ConflictKind::negotiate;
    std::string tier;
    ConflictMetrics current;
    std::optional<ConflictMetrics> baseline;
    bool regressed = false;
    bool improved = false;
    bool baseline_updated = false;
    std::string status;
    std::string delta_summary;
};

struct SuiteReport {
    std::vector<SuiteCaseResult> cases;
    bool passed = true;
    std::size_t improved_count = 0;
    std::size_t regressed_count = 0;
    double total_runtime_s = 0;
    std::string scorecard;
};

std::string conflict_kind_name(ConflictKind kind);
std::optional<ConflictKind> parse_conflict_kind(const std::string& text);
std::string gzip_compress(const std::string& input);
std::string gzip_decompress(const std::string& input);
ConflictMetrics promote_conflict(const PromoteOptions& options);
SuiteReport run_conflict_suite(const SuiteOptions& options);

std::optional<int> run_conflict_command(int argc, char** argv);

void capture_conflict_bundle(const std::filesystem::path& capture_root,
                             const std::string& board_name,
                             const std::string& stage_tag,
                             const std::map<std::string, std::string>& files,
                             const std::string& meta_json);

}
