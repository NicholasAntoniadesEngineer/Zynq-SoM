#include "schgen/board_pipeline.hpp"
#include "schgen/run_config.hpp"
#include "schgen/perf_config.hpp"
#include "schgen/study.hpp"
#include "schgen/catalog.hpp"
#include "schgen/circuit.hpp"
#include "schgen/legalize.hpp"
#include "schgen/occupancy.hpp"
#include "schgen/quantize.hpp"
#include "schgen/seat.hpp"
#include "schgen/sexpr.hpp"
#include "schgen/turn.hpp"
#include "schgen/project_cli.hpp"
#include "schgen/regression_cli.hpp"
#include "schgen/geometry_cli.hpp"
#include "schgen/measure.hpp"
#include "schgen/layout_cli.hpp"
#include "schgen/route_bridge.hpp"
#include "schgen/conflict_suite.hpp"
#include "schgen/rules.hpp"
#include "schgen/part_import.hpp"
#include "schgen/footprint_courtyard.hpp"
#include "schgen/assembly_refresh.hpp"
#include "schgen/guide_cli.hpp"
#include "schgen/selftest_full.hpp"

#include <charconv>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {

std::uint64_t parse_seed_value(const std::string& raw) {
    if (raw.empty()) throw std::runtime_error("--seed requires a non-negative integer");
    std::uint64_t value = 0;
    const auto parsed = std::from_chars(raw.data(), raw.data() + raw.size(), value);
    if (parsed.ec != std::errc{} || parsed.ptr != raw.data() + raw.size()) {
        throw std::runtime_error("--seed requires a non-negative integer");
    }
    return value;
}

bool accepts_board_run_overrides(const std::vector<char*>& argv_list) {
    const std::string seed_prefix = "--seed=";
    for (std::size_t i = 1; i < argv_list.size(); ++i) {
        const std::string arg = argv_list[i];
        if (arg == "--seed") {
            ++i;
            continue;
        }
        if (arg.rfind(seed_prefix, 0) == 0 || arg == "--fast-pass") continue;
        return arg == "run" || arg == "place" || arg == "board";
    }
    return true;
}

void apply_board_run_overrides(std::vector<char*>& argv_list) {
    schgen::BoardPipelineCliOverrides overrides;
    schgen::set_board_pipeline_cli_overrides(overrides);
    if (!accepts_board_run_overrides(argv_list)) return;
    std::vector<char*> kept;
    kept.reserve(argv_list.size());
    if (!argv_list.empty()) kept.push_back(argv_list[0]);
    const std::string seed_prefix = "--seed=";
    for (std::size_t i = 1; i < argv_list.size(); ++i) {
        const std::string arg = argv_list[i];
        if (arg == "--seed") {
            if (overrides.only_seed) throw std::runtime_error("duplicate option --seed");
            if (i + 1 >= argv_list.size()) throw std::runtime_error("--seed requires a non-negative integer");
            overrides.only_seed = parse_seed_value(argv_list[++i]);
            continue;
        }
        if (arg.rfind(seed_prefix, 0) == 0) {
            if (overrides.only_seed) throw std::runtime_error("duplicate option --seed");
            overrides.only_seed = parse_seed_value(arg.substr(seed_prefix.size()));
            continue;
        }
        if (arg == "--fast-pass") {
            overrides.fast_pass = true;
            continue;
        }
        kept.push_back(argv_list[i]);
    }
    schgen::set_board_pipeline_cli_overrides(overrides);
    argv_list = std::move(kept);
}

}

int main(int argc, char** argv) {
    try {
        std::filesystem::path perf_config_path;
        std::vector<char*> filtered_argv;
        filtered_argv.reserve(static_cast<std::size_t>(argc));
        if (argc > 0) filtered_argv.push_back(argv[0]);
        for (int i = 1; i < argc; ++i) {
            const std::string arg = argv[i];
            if (arg == "--perf-config") {
                if (i + 1 >= argc) throw std::runtime_error("--perf-config requires a file path");
                perf_config_path = argv[++i];
                continue;
            }
            const std::string prefix = "--perf-config=";
            if (arg.rfind(prefix, 0) == 0) {
                perf_config_path = arg.substr(prefix.size());
                if (perf_config_path.empty()) throw std::runtime_error("--perf-config requires a file path");
                continue;
            }
            filtered_argv.push_back(argv[i]);
        }
        schgen::init_active_perf_config(perf_config_path);
        apply_board_run_overrides(filtered_argv);
        argc = static_cast<int>(filtered_argv.size());
        argv = filtered_argv.data();
        if (argc == 2 && std::string(argv[1]) == "--help") {
            std::cout << schgen::run_usage();
            return 0;
        }
        if (const auto status = schgen::study_command(argc, argv)) return *status;
        if (const auto status = schgen::run_config_command(argc, argv)) return *status;
        if (argc == 2 && std::string(argv[1]) == "tools") {
            std::cout << "usage: schgen <command>\n"
                         "  self-check\n"
                         "  guide (print offline AI & human workflow guide)\n"
                         "  check --tests-dir BUILD [--repo ROOT] [--project NAME_OR_PATH] [-o DIRECTORY]\n"
                         "  floorplan [--project NAME] [--export] [-o DIRECTORY]\n"
                         "  compose [--project NAME] [--measure | --repair [--dry-run]] [--allow-intent NAME:FROM->TO]\n"
                         "  selftest [--project NAME] [SUBSYSTEM ...] [--kicad-cli PATH] [-o REPORT]\n"
                         "  catalog-compile <parts_dir> <catalog.bin>\n"
                         "  circuit-compile <circuits_dir> <circuits.bin>\n"
                         "  project-check [--repo ROOT] [--project NAME] [SUBSYSTEM ...]\n"
                         "  circuit-check [--repo ROOT] [--project NAME] [SUBSYSTEM ...]\n"
                         "  board-schematic [--project NAME] [SUBSYSTEM ...] -o DIRECTORY\n"
                         "  build NAME [--project NAME] [-o DIRECTORY] [--no-render]\n"
                         "  dump-circuits [--project NAME] (publish live native-authored IR)\n"
                         "  nets [--project NAME] --output HEADER (C++ net-name contract)\n"
                         "  subsystem-check | carrier-check [--project NAME] (strict native package gates)\n"
                         "  board-check --project BOARD [--repo ROOT] [--run-config FILE] [-o FILE] (what the board must still define)\n"
                         "  basis-check [--repo ROOT] [--run-config FILE] (component basis and copper claims over every board folder)\n"
                         "  chir-rung TAG | w11-sweep MM [SHEET ...] [--project NAME] (writes board; restores inputs)\n"
                         "  w12-bound TAG | w12-stageprobe TAG [SHEET ...] [--project NAME] [--cons-only] (private probes)\n"
                         "  pcb-stage [--project NAME] [--kicad-cli PATH] [--compact-placement] -o DIRECTORY (construction only)\n"
                         "  pcb-drc [--project NAME] [--pcb FILE] [-o REPORT]\n"
                         "  measure --pcb FILE --project-file FILE --sheet-index FILE [-o REPORT] [--map SVG] (placed-board scoreboard)\n"
                         "  layout-export [--repo DIR] [--project NAME] --project-file FILE --plane-net NAME -o FILE | layout-check FILE\n"
                         "  conflict-crop --pcb FILE --pro FILE [--setup FILE] [--nets NET_A,NET_B] [--pins REF.PIN,...] [--margin-mm 8] -o DIR\n"
                         "  conflict-promote [--from DIR] --id CASE_ID --kind layout|power|pairs|negotiate|dfm [--tier cropped|full] [--nets ...] [--pins ...] [--out-dir DIR]\n"
                         "  conflict-test [--dir DIR] [--only CASE_A,CASE_B] [--tier cropped|full|all] [--kind ...] [--update-baseline]\n"
                         "  rules (print the placement rule book as markdown)\n"
                         "  subsystem-new NAME [--repo DIRECTORY] (new C++ package; never overwrites)\n"
                         "  part-import --parts-root DIRECTORY (--from-json FILE | --lcsc ID) [--name NAME] [--overwrite] [--catalog FILE]\n"
                         "  part-courtyard (--parts-root DIRECTORY [--write] | --footprint FILE ...) (derive or judge footprint courtyards)\n"
                         "  assembly-refresh [--config FILE] [--repo DIR] [--code CODE]... [--dry-run] (reads JLCPCB assembly-library facts into parts/assembly_facts.json)\n"
                         "  render3d [--project NAME] [--pcb FILE] [-o DIRECTORY]\n"
                         "  render-layers [--project NAME] [--pcb FILE] [--dpi N] [-o DIRECTORY]\n"
                         "  model3d-check [--project NAME] [-o DIRECTORY]\n"
                         "  board-step [--project NAME] [--pcb FILE] --output FILE\n"
                         "  assembly | ratsnest | si-constraints [--project NAME] [-o DIRECTORY]\n"
                         "  fab-profile [--project NAME] [-o REPORT_DIRECTORY]\n"
                         "  manifest [--project NAME] [SUBSYSTEM ...] [-o FILE]\n"
                         "  gallery [--project NAME]\n"
                         "  diagram [--project NAME] [SUBSYSTEM ...] [-o FILE]\n"
                         "  preflight [--project NAME] [SUBSYSTEM ...] [--qty N] [--min-stock N] [--allow-missing]\n"
                         "  constraints [--project NAME] [SUBSYSTEM ...] [-o DIRECTORY]\n"
                         "  bom-values | footprint-pads | pin-completeness | symbol-law [--project NAME] [-o FILE]\n"
                         "  spice [--project NAME] [SUBSYSTEM ...] [--no-ngspice] [-o FILE]\n"
                         "  power-sequence [--project NAME] [-o FILE]\n"
                         "  powertree|part-rules [--project NAME] [SUBSYSTEM ...] [-o REPORT]\n"
                         "  thermal [--project NAME] [SUBSYSTEM ...] [--pcb FILE] [-o REPORT]\n"
                         "  design-rules|testpoints [--project NAME] [SUBSYSTEM ...] [-o REPORT]\n"
                         "  som-interface [--project NAME] [--som FILE] --refs REF,REF,... [-o FILE]\n"
                         "  xdc [--project NAME] [--som FILE] [--contract FILE] [-o FILE]\n"
                         "  bom [--project NAME] [SUBSYSTEM ...] [-o FILE] [--allow-missing] [--qualified-refs]\n"
                         "  link [--project NAME] [SUBSYSTEM ...] [--contract FILE] [-o REPORT]\n"
                         "  board [--project NAME] [-o DIRECTORY] [--no-render] [--timing] [--audit-projections 1|2] [--compact-placement] [--initial-outline-mm WIDTHxHEIGHT] [--floorplan-spec PATH] [--interior-order 0|1|2|3] [--multiscale-outline]\n"
                         "    --compact-placement: experimental search; not an accepted layout or speedup. All board gates remain mandatory.\n";
            return 0;
        }
        if (argc >= 2 && std::string(argv[1]) == "selftest-worker") {
            if (argc != 4) throw std::runtime_error("selftest-worker requires request and output paths");
            std::cout << schgen::selftest_worker_emit(schgen::parse_json_file(argv[2]), argv[3]);
            return 0;
        }
        if (const auto status = schgen::run_measure_command(argc, argv)) return *status;
        if (const auto status = schgen::run_layout_command(argc, argv)) return *status;
        if (const auto status = schgen::route::run_route_command(argc, argv)) return *status;
        if (const auto status = schgen::run_conflict_command(argc, argv)) return *status;
        if (const auto status = schgen::rules::run_rules_command(argc, argv)) return *status;
        if (const auto status = schgen::run_guide_command(argc, argv)) return *status;
        if (const auto status = schgen::run_part_import_command(argc, argv)) return *status;
        if (const auto status = schgen::courtyard::run_part_courtyard_command(argc, argv)) return *status;
        if (const auto status = schgen::run_assembly_refresh_command(argc, argv)) return *status;
        if (const auto status = schgen::run_regression_command(argc, argv)) return *status;
        if (const auto status = schgen::run_geometry_command(argc, argv)) return *status;
        if (const auto status = schgen::run_project_command(argc, argv)) return *status;
        if (argc >= 2 && std::string(argv[1]) == "catalog-compile") {
            if (argc != 4) {
                throw std::runtime_error(
                    "usage: schgen catalog-compile <parts_dir> <catalog.bin>");
            }
            if (!schgen::compile_part_catalog(argv[2], argv[3])) {
                throw std::runtime_error("catalog-compile returned false");
            }
            std::cout << "catalog compiled " << argv[3] << "\n";
            return 0;
        }
        if (argc >= 2 && std::string(argv[1]) == "circuit-compile") {
            if (argc != 4) {
                throw std::runtime_error(
                    "usage: schgen circuit-compile <circuits_dir> <circuits.bin>");
            }
            if (!schgen::compile_circuit_catalog(argv[2], argv[3])) {
                throw std::runtime_error("circuit-compile returned false");
            }
            std::cout << "circuits compiled " << argv[3] << "\n";
            return 0;
        }
        if (argc != 2 || std::string(argv[1]) != "self-check") {
            throw std::runtime_error("unsupported command or arguments; use --help");
        }
        const schgen::Box4 a{0.0, 0.0, 10.0, 8.0};
        const schgen::Box4 b{12.0, 0.0, 16.0, 8.0};
        if (schgen::boxes_overlap(a, b, 0.3)) {
            throw std::runtime_error("schgen: separated boxes reported overlap");
        }
        if (!schgen::spot_free(a, 0.25, {b}, {}, {})) {
            throw std::runtime_error("schgen: spot_free rejected a free site");
        }
        schgen::Occupancy occ(160.0, 140.0, 0.3, 20.0, 3.32, 1.0, 0.05);
        occ.add(55.0, 45.0, 50.0, 50.0, {}, {}, 3, {});
        if (!occ.fits_hashed(10.0, 10.0, 16.0, 10.0, {}, {}, 3, {})) {
            throw std::runtime_error("schgen: occupancy rejected a free pose");
        }
        const auto turned = schgen::turn_box({1.0, -2.0, 9.0, 2.0}, 90.0);
        if (turned.x0 != -2.0 || turned.y0 != -9.0 || turned.x1 != 2.0
            || turned.y1 != -1.0) {
            throw std::runtime_error("schgen: turn_box missed a quarter turn");
        }
        if (schgen::outline_snap_up(161.0001) != 165.0) {
            throw std::runtime_error("schgen: outline_snap_up missed the 5 mm grid");
        }
        const auto axis = schgen::pair_axis(a, b);
        if (!axis.axis_x || !axis.a_first) {
            throw std::runtime_error("schgen: pair_axis flipped a separated pair");
        }
        const auto bf = schgen::bellman_ford(2, {0}, {1}, {1.0});
        if (!bf.feasible || bf.dist.size() != 2) {
            throw std::runtime_error("schgen: bellman_ford rejected a free edge");
        }
        const auto dfs = schgen::seat_dfs({{a}, {b}}, {}, 0.3, 1000);
        if (!dfs.solved || dfs.pick.size() != 2) {
            throw std::runtime_error("schgen: seat_dfs failed a free pair");
        }
        const std::string dumped = schgen::sexpr_dumps(
            schgen::sexpr_loads("(kicad_pcb (version 20241229))"));
        if (dumped.find("kicad_pcb") == std::string::npos) {
            throw std::runtime_error("schgen: sexpr roundtrip dropped the tag");
        }
        if (!schgen::cross_edge_fanout_hold(
                {{0.0, 10.0, 20.0, 8.0, {}, {}, 'N'},
                 {40.0, 10.0, 20.0, 8.0, {}, {}, 'S'}},
                0.3)) {
            throw std::runtime_error("schgen: cross_edge_fanout_hold rejected a free pair");
        }
        if (schgen::rects_overlap_any({{0.0, 0.0, 10.0, 8.0}},
                                      {{12.0, 0.0, 16.0, 8.0}}, 1e-6)) {
            throw std::runtime_error("schgen: rects_overlap_any flagged a gap");
        }
        std::cout << "schgen native occupancy+seat+route+sexpr+emit"
                  << " — kernel self-check ok\n";
        return 0;
    } catch (const std::exception& exc) {
        std::cerr << "schgen: " << exc.what() << "\n";
        return 1;
    }
}
