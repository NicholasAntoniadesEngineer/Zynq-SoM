#include "schgen/conflict_suite.hpp"

#include "schgen/atomic_file.hpp"
#include "schgen/json.hpp"
#include "schgen/named_constant.hpp"

#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <limits>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace schgen {
namespace {

namespace fs = std::filesystem;

constexpr NamedConstant cli_display_precision{"conflict_cli_display_precision", 2, "digits", "policy",
    "decimal digits printed for board dimensions and runtime metrics in conflict CLI summaries"};
[[maybe_unused]] constexpr std::array conflict_cli_registry{cli_display_precision};

const char* const conflict_usage =
    "usage: schgen conflict-crop --pcb FILE --pro FILE [--setup FILE] [--nets NET_A,NET_B] [--pins REF.PIN,...] [--margin-mm 8] -o DIR\n"
    "       schgen conflict-promote [--from DIR] --id CASE_ID --kind layout|power|pairs|negotiate|dfm [--tier cropped|full]\n"
    "                               [--nets NET_A,NET_B] [--pins REF.PIN,...] [--margin-mm 8] [--out-dir tool/tests/conflicts]\n"
    "                               [--power-layers In4.Cu] [--power-class POWER] [--power-seed N] [--power-seeds N]\n"
    "                               [--layout-seed N] [--route-order N] [--passes N] [--only NET_A,NET_B]\n"
    "                               [--pcb FILE] [--pro FILE] [--setup FILE] [--layout FILE] [--checkpoint FILE]\n"
    "                               [--construct] [--plan] [--arrange] [--allow-fail] [--no-run]\n"
    "       schgen conflict-test [--dir tool/tests/conflicts] [--only CASE_A,CASE_B] [--tier cropped|full|all]\n"
    "                            [--kind layout|power|pairs|negotiate|dfm|all] [--update-baseline] [--force-baseline]\n";

std::vector<std::string> split_csv(const std::string& text, const char* what) {
    if (text.empty()) throw std::runtime_error(std::string(what) + " requires at least one item");
    std::vector<std::string> out;
    std::size_t start = 0;
    while (start <= text.size()) {
        const std::size_t comma = text.find(',', start);
        const std::string item = text.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
        if (item.empty()) throw std::runtime_error(std::string(what) + " contains an empty item");
        out.push_back(item);
        if (comma == std::string::npos) break;
        start = comma + 1;
    }
    return out;
}

std::uint64_t parse_u64(const std::string& text, const char* what) {
    if (text.empty() || text.find_first_not_of("0123456789") != std::string::npos)
        throw std::runtime_error(std::string(what) + " must be a non-negative integer, not '" + text + "'");
    std::uint64_t val = 0;
    const auto res = std::from_chars(text.data(), text.data() + text.size(), val);
    if (res.ec != std::errc{} || res.ptr != text.data() + text.size())
        throw std::runtime_error(std::string(what) + " out of range: '" + text + "'");
    return val;
}

double parse_nonneg_mm(const std::string& text, const char* what) {
    if (text.empty()) throw std::runtime_error(std::string(what) + " requires a number");
    char* end = nullptr;
    const double val = std::strtod(text.c_str(), &end);
    if (end != text.c_str() + text.size() || !std::isfinite(val) || val < 0.0)
        throw std::runtime_error(std::string(what) + " must be a finite non-negative number, not '" + text + "'");
    return val;
}

std::string slurp_text(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("conflict-cli: cannot read " + path.string());
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

void write_out_file(const fs::path& path, const std::string& content) {
    if (path.has_parent_path()) fs::create_directories(path.parent_path());
    write_atomic_file(path.string(), std::vector<std::uint8_t>(content.begin(), content.end()));
}

bool has_help_flag(int argc, char** argv) {
    for (int i = 2; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--help" || arg == "-h") return true;
    }
    return false;
}

std::string need_arg(int& i, int argc, char** argv, const char* cmd, const std::string& flag) {
    if (++i >= argc) throw std::runtime_error(std::string(cmd) + ": missing value for " + flag);
    return argv[i];
}

int run_crop_cli(int argc, char** argv) {
    if (has_help_flag(argc, argv)) {
        std::cout << conflict_usage;
        return 0;
    }
    fs::path pcb_path, pro_path, setup_path, out_dir;
    CropRequest req;
    for (int i = 2; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--pcb") pcb_path = need_arg(i, argc, argv, "conflict-crop", arg);
        else if (arg == "--pro") pro_path = need_arg(i, argc, argv, "conflict-crop", arg);
        else if (arg == "--setup") setup_path = need_arg(i, argc, argv, "conflict-crop", arg);
        else if (arg == "-o" || arg == "--output") out_dir = need_arg(i, argc, argv, "conflict-crop", arg);
        else if (arg == "--nets" || arg == "--crop-nets") {
            for (const std::string& item : split_csv(need_arg(i, argc, argv, "conflict-crop", arg), "conflict-crop: --nets"))
                req.target_nets.push_back(item);
        } else if (arg == "--pins" || arg == "--crop-pins") {
            for (const std::string& item : split_csv(need_arg(i, argc, argv, "conflict-crop", arg), "conflict-crop: --pins"))
                req.target_pins.push_back(item);
        } else if (arg == "--margin-mm") {
            req.margin_mm = parse_nonneg_mm(need_arg(i, argc, argv, "conflict-crop", arg), "conflict-crop: --margin-mm");
        } else {
            throw std::runtime_error("conflict-crop: unknown argument " + arg);
        }
    }
    if (pcb_path.empty() || pro_path.empty() || out_dir.empty())
        throw std::runtime_error("conflict-crop: --pcb, --pro, and -o DIR are required");
    const std::string pro_text = slurp_text(pro_path);
    req.pcb_text = slurp_text(pcb_path);
    req.project = parse_json_text(pro_text, pro_path.string());
    if (!setup_path.empty()) req.setup_json = slurp_text(setup_path);
    const CropResult cropped = crop_pcb_conflict(req);
    fs::create_directories(out_dir);
    write_out_file(out_dir / "board.kicad_pcb", cropped.pcb_text);
    write_out_file(out_dir / "board.kicad_pro", pro_text);
    if (!cropped.setup_json.empty()) write_out_file(out_dir / "route_setup.json", cropped.setup_json);
    const int prec = static_cast<int>(cli_display_precision.value);
    std::cout << std::fixed << std::setprecision(prec)
              << "conflict-crop: " << cropped.width_mm << " x " << cropped.height_mm << " mm, "
              << cropped.footprints_kept << " footprints, " << cropped.nets_kept << " nets -> "
              << out_dir.string() << "\n";
    return 0;
}

bool consume_promote_path_opt(int& i, int argc, char** argv, const std::string& arg, PromoteOptions& opts) {
    const char* cmd = "conflict-promote";
    if (arg == "--from") opts.from_dir = need_arg(i, argc, argv, cmd, arg);
    else if (arg == "--pcb") opts.pcb_file = need_arg(i, argc, argv, cmd, arg);
    else if (arg == "--pro") opts.pro_file = need_arg(i, argc, argv, cmd, arg);
    else if (arg == "--setup") opts.setup_file = need_arg(i, argc, argv, cmd, arg);
    else if (arg == "--layout") opts.layout_file = need_arg(i, argc, argv, cmd, arg);
    else if (arg == "--checkpoint") opts.checkpoint_file = need_arg(i, argc, argv, cmd, arg);
    else if (arg == "--out-dir" || arg == "-o") opts.out_dir = need_arg(i, argc, argv, cmd, arg);
    else if (arg == "--id") opts.id = need_arg(i, argc, argv, cmd, arg);
    else if (arg == "--tier") opts.tier = need_arg(i, argc, argv, cmd, arg);
    else if (arg == "--board") opts.board = need_arg(i, argc, argv, cmd, arg);
    else if (arg == "--power-class") opts.power_class = need_arg(i, argc, argv, cmd, arg);
    else return false;
    return true;
}

bool consume_promote_param_opt(int& i, int argc, char** argv, const std::string& arg,
                               PromoteOptions& opts, bool& has_kind) {
    const char* cmd = "conflict-promote";
    if (arg == "--kind") {
        const std::string val = need_arg(i, argc, argv, cmd, arg);
        const auto parsed = parse_conflict_kind(val);
        if (!parsed) throw std::runtime_error("conflict-promote: unknown kind '" + val + "'");
        opts.kind = *parsed;
        has_kind = true;
    } else if (arg == "--nets" || arg == "--crop-nets") {
        for (const std::string& item : split_csv(need_arg(i, argc, argv, cmd, arg), "conflict-promote: --nets"))
            opts.target_nets.push_back(item);
    } else if (arg == "--pins" || arg == "--crop-pins") {
        for (const std::string& item : split_csv(need_arg(i, argc, argv, cmd, arg), "conflict-promote: --pins"))
            opts.target_pins.push_back(item);
    } else if (arg == "--only") {
        for (const std::string& item : split_csv(need_arg(i, argc, argv, cmd, arg), "conflict-promote: --only"))
            opts.only_nets.push_back(item);
    } else if (arg == "--power-layers") {
        for (const std::string& item : split_csv(need_arg(i, argc, argv, cmd, arg), "conflict-promote: --power-layers"))
            opts.power_layers.push_back(item);
    } else if (arg == "--margin-mm") {
        opts.margin_mm = parse_nonneg_mm(need_arg(i, argc, argv, cmd, arg), "conflict-promote: --margin-mm");
    } else if (arg == "--power-seed") {
        opts.power_seed = parse_u64(need_arg(i, argc, argv, cmd, arg), "conflict-promote: --power-seed");
    } else if (arg == "--power-seeds") {
        opts.power_seeds = static_cast<std::size_t>(parse_u64(need_arg(i, argc, argv, cmd, arg), "conflict-promote: --power-seeds"));
    } else if (arg == "--layout-seed") {
        opts.layout_seed = parse_u64(need_arg(i, argc, argv, cmd, arg), "conflict-promote: --layout-seed");
    } else if (arg == "--route-order") {
        opts.route_order = static_cast<std::size_t>(parse_u64(need_arg(i, argc, argv, cmd, arg), "conflict-promote: --route-order"));
    } else if (arg == "--passes") {
        opts.passes = static_cast<std::size_t>(parse_u64(need_arg(i, argc, argv, cmd, arg), "conflict-promote: --passes"));
    } else if (arg == "--construct") {
        opts.layout_construct = true;
    } else if (arg == "--plan") {
        opts.layout_plan = true;
    } else if (arg == "--arrange") {
        opts.layout_arrange = true;
    } else if (arg == "--allow-fail") {
        opts.expect_pass = false;
    } else if (arg == "--no-run") {
        opts.run_baseline = false;
    } else {
        return false;
    }
    return true;
}

int run_promote_cli(int argc, char** argv) {
    if (has_help_flag(argc, argv)) {
        std::cout << conflict_usage;
        return 0;
    }
    PromoteOptions opts;
    bool has_kind = false;
    for (int i = 2; i < argc; ++i) {
        const std::string arg = argv[i];
        if (!consume_promote_path_opt(i, argc, argv, arg, opts) &&
            !consume_promote_param_opt(i, argc, argv, arg, opts, has_kind)) {
            throw std::runtime_error("conflict-promote: unknown argument " + arg);
        }
    }
    if (opts.id.empty() || !has_kind)
        throw std::runtime_error("conflict-promote: --id and --kind are required");
    const ConflictMetrics metrics = promote_conflict(opts);
    const int prec = static_cast<int>(cli_display_precision.value);
    std::cout << std::fixed << std::setprecision(prec)
              << "conflict-promote: " << opts.id << " [" << conflict_kind_name(opts.kind) << "] -> "
              << (opts.out_dir / opts.id).string();
    if (opts.run_baseline) {
        std::cout << " (passed=" << (metrics.passed ? "true" : "false")
                  << ", open=" << metrics.open << ", faults=" << metrics.faults
                  << ", coupled=" << metrics.coupled << "/" << metrics.pairs
                  << ", dfm_errors=" << metrics.dfm_errors
                  << ", missing_mm=" << metrics.missing_mm
                  << ", area_mm2=" << metrics.area_mm2
                  << ", time=" << metrics.runtime_s << "s)";
    }
    std::cout << "\n";
    return 0;
}

int run_test_cli(int argc, char** argv) {
    if (has_help_flag(argc, argv)) {
        std::cout << conflict_usage;
        return 0;
    }
    SuiteOptions opts;
    for (int i = 2; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--dir") {
            opts.dir = need_arg(i, argc, argv, "conflict-test", arg);
        } else if (arg == "--only") {
            for (const std::string& item : split_csv(need_arg(i, argc, argv, "conflict-test", arg), "conflict-test: --only"))
                opts.only_ids.insert(item);
        } else if (arg == "--tier") {
            opts.tier = need_arg(i, argc, argv, "conflict-test", arg);
            if (opts.tier != "cropped" && opts.tier != "full" && opts.tier != "all")
                throw std::runtime_error("conflict-test: --tier must be cropped, full, or all");
        } else if (arg == "--kind") {
            for (const std::string& item : split_csv(need_arg(i, argc, argv, "conflict-test", arg), "conflict-test: --kind")) {
                if (item == "all") {
                    opts.kinds.clear();
                    break;
                }
                const auto parsed = parse_conflict_kind(item);
                if (!parsed) throw std::runtime_error("conflict-test: unknown kind '" + item + "'");
                opts.kinds.insert(*parsed);
            }
        } else if (arg == "--update-baseline") {
            opts.update_baseline = true;
        } else if (arg == "--force-baseline") {
            opts.update_baseline = true;
            opts.force_baseline = true;
        } else {
            throw std::runtime_error("conflict-test: unknown argument " + arg);
        }
    }
    const SuiteReport report = run_conflict_suite(opts);
    std::cout << report.scorecard;
    return report.passed ? 0 : 1;
}

}

std::optional<int> run_conflict_command(int argc, char** argv) {
    if (argc < 2) return std::nullopt;
    const std::string cmd = argv[1];
    if (cmd == "conflict-crop") return run_crop_cli(argc, argv);
    if (cmd == "conflict-promote") return run_promote_cli(argc, argv);
    if (cmd == "conflict-test") return run_test_cli(argc, argv);
    return std::nullopt;
}

}
