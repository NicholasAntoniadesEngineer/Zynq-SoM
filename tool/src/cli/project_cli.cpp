#include "schgen/project_cli.hpp"
#include "schgen/copper_debt.hpp"
#include "schgen/board_check.hpp"
#include "schgen/project_catalog.hpp"
#include "schgen/run_config.hpp"
#include "schgen/module_symbols.hpp"
#include "schgen/board_files.hpp"
#include "schgen/land_spacing.hpp"
#include "schgen/named_constant.hpp"
#include "schgen/stackup.hpp"
#include "schgen/native_authoring_guard.hpp"

#include "schgen/bom.hpp"
#include "schgen/board_schematic.hpp"
#include "schgen/board_pcb.hpp"
#include "schgen/board_pipeline.hpp"
#include "schgen/subsystem_build.hpp"
#include "schgen/experiment_tools.hpp"
#include "schgen/experiment_observers.hpp"
#include "schgen/net_contract.hpp"
#include "schgen/pcb_drc.hpp"
#include "schgen/subsystem_scaffold.hpp"
#include "schgen/native_render.hpp"
#include "schgen/model3d.hpp"
#include "schgen/assembly_documents.hpp"
#include "schgen/manufacturing_checks.hpp"
#include "schgen/procurement.hpp"
#include "schgen/ratsnest_documents.hpp"
#include "schgen/gallery.hpp"
#include "schgen/diagram.hpp"
#include "schgen/constraints.hpp"
#include "schgen/part_checks.hpp"
#include "schgen/bom_values.hpp"
#include "schgen/footprint_pads.hpp"
#include "schgen/pin_completeness.hpp"
#include "schgen/symbol_law.hpp"
#include "schgen/spice.hpp"
#include "schgen/board_power.hpp"
#include "schgen/firmware_docs.hpp"
#include "schgen/design_rules.hpp"
#include "schgen/link.hpp"
#include "schgen/project.hpp"
#include "schgen/project_outputs.hpp"
#include "schgen/repo_paths.hpp"
#include "schgen/som_interface.hpp"
#include "schgen/validation.hpp"
#include "schgen/selftest_full.hpp"
#include "schgen/process.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <iostream>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>
#include <unistd.h>

namespace schgen {
namespace {
namespace fs = std::filesystem;
constexpr NamedConstant json_ctrl_limit{"json_ctrl_limit", 32, "code", "definition", "first printable ASCII code point for JSON string escaping"};
constexpr NamedConstant json_hex_shift{"json_hex_shift", 4, "bits", "definition", "bit shift for extracting the upper hexadecimal nibble of a byte"};
constexpr NamedConstant json_hex_mask{"json_hex_mask", 15, "mask", "definition", "bit mask for extracting the lower hexadecimal nibble of a byte"};
[[maybe_unused]] constexpr std::array project_cli_registry{json_ctrl_limit, json_hex_shift, json_hex_mask};
std::string json_quote(const std::string& text) {
    std::string out = "\"";
    const char* hex = "0123456789abcdef";
    for (unsigned char c : text) {
        if (c == '"' || c == '\\') {
            out += '\\';
            out += static_cast<char>(c);
        } else if (c < static_cast<unsigned char>(json_ctrl_limit.value)) {
            out += "\\u00";
            out += hex[c >> static_cast<unsigned>(json_hex_shift.value)];
            out += hex[c & static_cast<unsigned>(json_hex_mask.value)];
        } else {
            out += static_cast<char>(c);
        }
    }
    return out + '"';
}
struct Options {
    std::string command, refs, kicad_cli = "kicad-cli";
    fs::path repository = fs::current_path(), som, contract, output, pcb, run_config;
    std::optional<fs::path> project;
    std::vector<std::string> subsystems;
    bool allow_missing = false, qualified_refs = false, no_ngspice = false, keep = false;
    bool no_render = false, timing = false, conservative_only = false, precheck = false;
    bool stop_after_placement = false, no_pour = false;
    std::size_t audit_projection_slots=1;
    bool compact_search = false;
    bool layout_squeeze = false;
    std::string plane_net;
    std::vector<std::string> overmold_parts;
    bool multiscale_outline = false;
    bool edge_feasibility = false;
    bool failed_first_retry = false;
    bool owned_quality_first = false;
    bool shape_area_first = false;
    bool granular_minor_occupancy = false, vertical_compaction = false;
    std::size_t shape_choice_replays=0;
    bool owned_extent_alternatives = false;
    bool owned_face_cohesion = false;
    std::set<std::string> contract_group_face_sheets;
    std::set<std::string> require_bottom_sheets;
    std::map<std::string,std::string> owned_shapes;
    std::optional<std::pair<double,double>> initial_outline;
    std::optional<fs::path> floorplan_spec;
    std::optional<int> interior_order;
    std::optional<std::size_t> joint_states;
    std::optional<FloorplanPoseRetryLimits> reseat_pose_limits;
    bool help = false;
    std::set<std::string> help_options;
    long long quantity = 1, minimum_stock = 50;
    int dpi = 300;
};
const std::set<std::string> commands{"selftest", "project-check", "circuit-check", "som-interface", "xdc", "bom", "link", "design-rules", "testpoints", "board-schematic", "pcb-stage", "pcb-drc", "subsystem-new", "render3d", "render-layers", "board-step", "model3d-check", "gallery", "diagram", "si-constraints", "fab-profile", "manifest", "preflight", "constraints", "powertree", "thermal", "part-rules", "bom-values", "footprint-pads", "pin-completeness", "symbol-law", "spice", "power-sequence"};
bool experiment_command(const std::string& name){
    return name=="chir-rung"||name=="w11-sweep"||name=="w12-bound"||name=="w12-stageprobe"||name=="dump-circuits";
}
bool project_command(const std::string& name){
    return commands.count(name)||experiment_command(name)||name=="board"||name=="build"||name=="nets"||name=="subsystem-check"||name=="carrier-check"||name=="basis-check"||name=="board-check";
}
Options parse(int argc, char** argv) {
    Options out;
    std::set<std::string> seen;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (project_command(arg) && out.command.empty()) { out.command = arg; continue; }
        if(arg=="--help"||arg=="-h"){out.help=true;continue;}
        if(arg=="--audit-projections"){
            if(!seen.insert(arg).second)throw ProjectError("duplicate option "+arg);
            if(++i==argc||(std::string(argv[i])!="1"&&std::string(argv[i])!="2"))
                throw ProjectError("audit-projections requires 1 or 2");
            out.audit_projection_slots=std::string(argv[i])=="2"?2:1;continue;
        }
        if(arg=="--owned-shape"){
            if(++i==argc)throw ProjectError("owned-shape requires SHEET=TAG");
            const std::string value=argv[i];const auto split=value.find('=');
            if(split==std::string::npos||split==0||split+1==value.size()||value.find('=',split+1)!=std::string::npos||
               !out.owned_shapes.emplace(value.substr(0,split),value.substr(split+1)).second)
                throw ProjectError("owned-shape requires unique SHEET=TAG");
            seen.insert(arg);continue;
        }
        if(arg=="--owned-face-cohesion"){
            if(!seen.insert(arg).second)throw ProjectError("duplicate option "+arg);
            out.owned_face_cohesion=true;continue;
        }
        if(arg=="--require-bottom-sheet"){
            if(++i==argc||std::string(argv[i]).empty()||std::string(argv[i]).front()=='-')
                throw ProjectError("require-bottom-sheet requires SHEET");
            if(!out.require_bottom_sheets.insert(argv[i]).second)
                throw ProjectError("duplicate require-bottom-sheet "+std::string(argv[i]));
            seen.insert(arg);continue;
        }
        if(arg=="--contract-group-face-sheet"){
            if(++i==argc||std::string(argv[i]).empty()||std::string(argv[i]).front()=='-')
                throw ProjectError("contract-group-face-sheet requires SHEET");
            if(!out.contract_group_face_sheets.insert(argv[i]).second)
                throw ProjectError("duplicate contract-group-face-sheet "+std::string(argv[i]));
            seen.insert(arg);continue;
        }
        if(arg=="--failed-first-retry"){
            if(!seen.insert(arg).second)throw ProjectError("duplicate option "+arg);
            out.failed_first_retry=true;continue;
        }
        if(arg=="--owned-quality-first"){
            if(!seen.insert(arg).second)throw ProjectError("duplicate option "+arg);
            out.owned_quality_first=true;continue;
        }
        if(arg=="--granular-minor-occupancy"||arg=="--vertical-compaction"){
            if(!seen.insert(arg).second)throw ProjectError("duplicate option "+arg);
            if(arg=="--granular-minor-occupancy")out.granular_minor_occupancy=true;
            else out.vertical_compaction=true;
            continue;
        }
        if(arg=="--shape-area-first"){
            if(!seen.insert(arg).second)throw ProjectError("duplicate option "+arg);
            out.shape_area_first=true;continue;
        }
        if(arg=="--owned-extent-alternatives"){
            if(!seen.insert(arg).second)throw ProjectError("duplicate option "+arg);
            out.owned_extent_alternatives=true;continue;
        }
        if(arg=="--edge-feasibility"){
            if(!seen.insert(arg).second)throw ProjectError("duplicate option "+arg);
            out.edge_feasibility=true;continue;
        }
        if(arg=="--shape-choice-replays"){
            if(!seen.insert(arg).second)throw ProjectError("duplicate option "+arg);
            if(++i==argc)throw ProjectError("shape-choice-replays requires a positive integer");
            const std::string value=argv[i];std::size_t n=0;
            const auto parsed=std::from_chars(value.data(),value.data()+value.size(),n);
            if(parsed.ec!=std::errc{}||parsed.ptr!=value.data()+value.size()||!n)
                throw ProjectError("shape-choice-replays requires a positive integer");
            out.shape_choice_replays=n;continue;
        }
        if(arg=="--joint-separation-states"){
            if(!seen.insert(arg).second)throw ProjectError("duplicate option "+arg);
            if(++i==argc)throw ProjectError("joint-separation-states requires a positive integer");
            const std::string value=argv[i];std::size_t n=0;
            const auto parsed=std::from_chars(value.data(),value.data()+value.size(),n);
            if(parsed.ec!=std::errc{}||parsed.ptr!=value.data()+value.size()||!n)
                throw ProjectError("joint-separation-states requires a positive integer");
            FloorplanExperiment experiment;experiment.joint_separation_states=n;
            validate_floorplan_experiment(experiment);out.joint_states=n;continue;
        }
        if(arg=="--reseat-victim-shapes"){
            if(!seen.insert(arg).second)throw ProjectError("duplicate option "+arg);
            if(!out.reseat_pose_limits)out.reseat_pose_limits.emplace();
            out.reseat_pose_limits->victim_shapes=true;continue;
        }
        if(arg=="--reseat-poses"||arg=="--reseat-frontier"||arg=="--reseat-continuations"){
            if(!seen.insert(arg).second)throw ProjectError("duplicate option "+arg);
            if(++i==argc)throw ProjectError("reseat limits require positive integers");
            const std::string value=argv[i];std::size_t n=0;
            const auto parsed=std::from_chars(value.data(),value.data()+value.size(),n);
            if(parsed.ec!=std::errc{}||parsed.ptr!=value.data()+value.size()||!n)
                throw ProjectError("reseat limits require positive integers");
            if(!out.reseat_pose_limits)out.reseat_pose_limits.emplace();
            if(arg=="--reseat-poses")out.reseat_pose_limits->poses=n;
            else if(arg=="--reseat-frontier")out.reseat_pose_limits->frontier_nodes=n;
            else out.reseat_pose_limits->continuations=n;
            continue;
        }
        if(arg=="--multiscale-outline"){
            if(!seen.insert(arg).second)throw ProjectError("duplicate option "+arg);
            out.multiscale_outline=true;continue;
        }
        if(arg=="--compact-placement"){
            if(!seen.insert(arg).second)throw ProjectError("duplicate option "+arg);
            out.compact_search=true;continue;
        }
        if(arg=="--layout-squeeze"){
            if(!seen.insert(arg).second)throw ProjectError("duplicate option "+arg);
            out.layout_squeeze=true;continue;
        }
        if(arg=="--plane-net"||arg=="--overmold-part"){
            if(++i==argc||std::string(argv[i]).empty()||std::string(argv[i]).front()=='-')
                throw ProjectError(arg.substr(2)+" requires a value");
            if(arg=="--overmold-part"){out.overmold_parts.push_back(argv[i]);seen.insert(arg);continue;}
            if(!seen.insert(arg).second)throw ProjectError("duplicate option "+arg);
            out.plane_net=argv[i];continue;
        }
        if(arg=="--cons-only"){
            if(!seen.insert(arg).second)throw ProjectError("duplicate option "+arg);
            out.conservative_only=true;continue;
        }
        if (arg == "--no-render" || arg == "--timing" || arg == "--precheck" || arg == "--stop-after-placement" || arg == "--no-pour") {
            if (!seen.insert(arg).second) throw std::runtime_error("duplicate option " + arg);
            if (arg == "--no-render") out.no_render = true;
            else if (arg == "--precheck") out.precheck = true;
            else if (arg == "--stop-after-placement") out.stop_after_placement = true;
            else if (arg == "--no-pour") out.no_pour = true;
            else out.timing = true;
            continue;
        }
        if (arg == "--allow-missing" || arg == "--qualified-refs" || arg == "--no-ngspice" || arg == "--keep") {
            if (!seen.insert(arg).second) throw std::runtime_error("duplicate option " + arg);
            if (arg == "--allow-missing") out.allow_missing = true;
            else if (arg == "--qualified-refs") out.qualified_refs = true;
            else if (arg == "--keep") out.keep = true;
            else out.no_ngspice = true;
            continue;
        }
        if (arg == "--repo" || arg == "--project" || arg == "--som" ||
            arg == "--contract" || arg == "--output" || arg == "-o" ||
            arg == "--refs" || arg == "--kicad-cli" || arg == "--pcb" || arg == "--dpi" ||
            arg == "--subsystem" || arg == "--qty" || arg == "--min-stock" || arg == "--initial-outline-mm" ||
            arg == "--floorplan-spec" || arg == "--interior-order" || arg == "--run-config") {
            if (++i == argc) throw std::runtime_error("missing value for " + arg);
            const std::string key = arg == "-o" ? "--output" : arg;
            if (arg != "--subsystem" && !seen.insert(key).second)
                throw std::runtime_error("duplicate option " + arg);
            const std::string value = argv[i];
            if (value.empty()) throw std::runtime_error("empty value for " + arg);
            if (arg == "--repo") out.repository = value;
            else if (arg == "--project") out.project = value;
            else if (arg == "--som") out.som = value;
            else if (arg == "--contract") out.contract = value;
            else if (arg == "--output" || arg == "-o") out.output = value;
            else if (arg == "--pcb") out.pcb = value;
            else if (arg == "--dpi") {
                int dpi = 0;
                const auto parsed = std::from_chars(value.data(), value.data() + value.size(), dpi);
                if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() || dpi < 1 || dpi > 2400)
                    throw ProjectError("dpi must be an integer in [1,2400]");
                out.dpi = dpi;
            }
            else if (arg == "--refs") out.refs = value;
            else if (arg == "--floorplan-spec") out.floorplan_spec = value;
            else if (arg == "--run-config") out.run_config = value;
            else if (arg == "--interior-order") {
                int order = 0;
                const auto parsed = std::from_chars(value.data(), value.data()+value.size(), order);
                if (parsed.ec != std::errc{} || parsed.ptr != value.data()+value.size() || order < 0 || order > 3)
                    throw ProjectError("interior-order must be an integer in [0,3]");
                out.interior_order = order;
            }
            else if (arg == "--kicad-cli") out.kicad_cli = value;
            else if (arg == "--initial-outline-mm") {
                const auto split=value.find('x');
                if(split==std::string::npos || split==0 || split+1==value.size() || value.find('x',split+1)!=std::string::npos)
                    throw ProjectError("initial-outline-mm must be WIDTHxHEIGHT");
                const auto dimension=[](const std::string& text){
                    double number=0;
                    const auto parsed=std::from_chars(text.data(),text.data()+text.size(),number);
                    if(parsed.ec!=std::errc{} || parsed.ptr!=text.data()+text.size())
                        throw ProjectError("invalid initial-outline-mm dimension");
                    return number;
                };
                FloorplanExperiment experiment;
                experiment.initial_outline={{dimension(value.substr(0,split)),dimension(value.substr(split+1))}};
                validate_floorplan_experiment(experiment);
                out.initial_outline=experiment.initial_outline;
            }
            else if (arg == "--qty" || arg == "--min-stock") {
                std::size_t used = 0;
                const auto number = std::stoll(value, &used);
                if (used != value.size()) throw ProjectError("expected integer for " + arg);
                if (arg == "--qty") out.quantity = number;
                else out.minimum_stock = number;
            }
            else out.subsystems.push_back(value);
        } else if (!arg.empty() && arg[0] != '-' && !out.command.empty()) {
            out.subsystems.push_back(arg);
        } else throw std::runtime_error("unknown project command or option: " + arg);
    }
    if (out.command.empty()) throw std::runtime_error("missing project command; use --help");
    std::set<std::string> allowed{"--repo", "--project"};
    const bool check_only = out.command == "project-check" || out.command == "circuit-check";
    if (!check_only) allowed.insert("--output");
    if(experiment_command(out.command)){
        allowed.erase("--output");allowed.insert("--kicad-cli");
        if(out.command=="w12-stageprobe")allowed.insert("--cons-only");
    } else if (out.command == "board") {
        allowed.insert("--audit-projections");
        allowed.insert("--run-config");
        allowed.insert("--reseat-victim-shapes");
        allowed.insert("--compact-placement");
        allowed.insert("--layout-squeeze");allowed.insert("--plane-net");allowed.insert("--overmold-part");
        allowed.insert("--multiscale-outline");
        allowed.insert("--edge-feasibility");
        allowed.insert("--joint-separation-states");
        allowed.insert("--shape-choice-replays");
        allowed.insert("--reseat-poses");allowed.insert("--reseat-frontier");allowed.insert("--reseat-continuations");
        allowed.insert("--failed-first-retry");
        allowed.insert("--owned-quality-first");
        allowed.insert("--shape-area-first");
        allowed.insert("--granular-minor-occupancy");allowed.insert("--vertical-compaction");
        allowed.insert("--owned-extent-alternatives");
        allowed.insert("--owned-face-cohesion");allowed.insert("--owned-shape");
        allowed.insert("--contract-group-face-sheet");
        allowed.insert("--require-bottom-sheet");
        allowed.insert("--initial-outline-mm");
        allowed.insert("--floorplan-spec");
        allowed.insert("--interior-order");
        allowed.insert("--no-render"); allowed.insert("--timing"); allowed.insert("--kicad-cli"); allowed.insert("--precheck"); allowed.insert("--stop-after-placement");
    } else if (out.command == "build") {
        allowed.insert("--no-render"); allowed.insert("--kicad-cli");
    } else if (out.command == "subsystem-check" || out.command == "carrier-check") {
        allowed.erase("--output");
    } else if (out.command == "board-check") {
        allowed.insert("--run-config");
    } else if (out.command == "basis-check") {
        allowed.erase("--output"); allowed.erase("--project"); allowed.insert("--run-config");
    } else if (out.command == "nets") {
        // Explicit selected-project net header; no SoM extraction overrides.
    } else if (out.command == "preflight") {
        allowed.insert("--qty"); allowed.insert("--min-stock"); allowed.insert("--allow-missing");
    } else if (out.command == "bom") {
        allowed.insert("--allow-missing"); allowed.insert("--qualified-refs");
    } else if (out.command == "link" || out.command == "diagram") {
        allowed.insert("--contract");
    } else if (out.command == "gallery") {
        allowed.erase("--output");
    } else if (out.command == "pcb-drc") {
        allowed.insert("--pcb");
    } else if (out.command == "subsystem-new") {
        allowed.erase("--project"); allowed.erase("--output");
    } else if (out.command == "render3d" || out.command == "render-layers" || out.command == "board-step") {
        allowed.insert("--pcb"); allowed.insert("--kicad-cli");
        if (out.command == "render-layers") allowed.insert("--dpi");
    } else if (out.command == "model3d-check") {
        // Checks the selected project's real model inventory.
    } else if (out.command == "board-schematic" || out.command == "selftest" || out.command == "pcb-stage") {
        if(out.command=="pcb-stage"){allowed.insert("--compact-placement");allowed.insert("--no-pour");}
        allowed.insert("--kicad-cli");
        if (out.command == "selftest") allowed.insert("--keep");
    } else if (out.command == "thermal" || out.command == "powertree" || out.command == "part-rules") {
        if (out.command == "thermal") allowed.insert("--pcb");
    } else if (out.command == "spice") {
        allowed.insert("--no-ngspice");
    } else if (out.command == "manifest") {
        allowed.insert("--kicad-cli");
    } else if (out.command == "power-sequence" || out.command == "si-constraints" || out.command == "fab-profile") {
        // Pure document stages use the selected circuits.
    } else if (out.command == "bom-values" || out.command == "footprint-pads" ||
               out.command == "pin-completeness" || out.command == "symbol-law") {
        // These checks consume the selected circuits, not a live SoM map.
    } else if (!check_only && out.command != "design-rules" && out.command != "testpoints" && out.command != "constraints") {
        allowed.insert("--som"); allowed.insert("--kicad-cli");
        if (out.command == "som-interface") allowed.insert("--refs");
        if (out.command != "som-interface") allowed.insert("--contract");
    }
    for (const auto& key : seen) {
        if (!allowed.count(key)) throw std::runtime_error(key + " is not valid for " + out.command);
    }
    out.help_options=std::move(allowed);
    if(out.reseat_pose_limits){
        if(!out.compact_search)throw ProjectError("reseat limits require --compact-placement");
        FloorplanExperiment experiment;experiment.reseat_pose_limits=out.reseat_pose_limits;
        experiment.interior_order=out.interior_order;experiment.failed_first_retry=out.failed_first_retry;
        validate_floorplan_experiment(experiment);
    }
    if(out.layout_squeeze!=!out.plane_net.empty()||(!out.layout_squeeze&&!out.overmold_parts.empty()))
        throw ProjectError("layout-squeeze and --plane-net NAME are given together; --overmold-part needs both");
    if(out.edge_feasibility&&!out.compact_search)
        throw ProjectError("edge-feasibility requires --compact-placement");
    if(out.joint_states&&!out.compact_search)
        throw ProjectError("joint-separation-states requires --compact-placement");
    if(out.shape_choice_replays&&(!out.compact_search||!out.interior_order))
        throw ProjectError("shape-choice-replays requires --compact-placement and --interior-order");
    if(out.failed_first_retry&&(!out.compact_search||!out.interior_order))
        throw ProjectError("failed-first-retry requires --compact-placement and --interior-order");
    if(out.owned_quality_first&&!out.compact_search)
        throw ProjectError("owned-quality-first requires --compact-placement");
    if(out.shape_area_first&&!out.compact_search)
        throw ProjectError("shape-area-first requires --compact-placement");
    if((out.granular_minor_occupancy||out.vertical_compaction)&&!out.compact_search)
        throw ProjectError("granular occupancy/vertical compaction requires --compact-placement");
    if(out.vertical_compaction&&out.contract_group_face_sheets.empty())
        throw ProjectError("vertical-compaction requires --contract-group-face-sheet");
    if(out.owned_extent_alternatives&&!out.compact_search)
        throw ProjectError("owned-extent-alternatives requires --compact-placement");
    if((out.owned_face_cohesion||!out.owned_shapes.empty()||!out.contract_group_face_sheets.empty()||!out.require_bottom_sheets.empty())&&!out.compact_search)
        throw ProjectError("owned face/shape selection requires --compact-placement");
    return out;
}
std::vector<std::string> refs(const std::string& text) {
    std::vector<std::string> out;
    std::size_t start = 0;
    while (start <= text.size()) {
        const auto end = text.find(',', start);
        auto part = text.substr(start, end == std::string::npos ? end : end - start);
        const auto first = part.find_first_not_of(" \r\n\t");
        if (first != std::string::npos) {
            part = part.substr(first, part.find_last_not_of(" \r\n\t") - first + 1);
            if (std::find(out.begin(), out.end(), part) != out.end())
                throw std::runtime_error("duplicate connector reference " + part);
            out.push_back(std::move(part));
        }
        if (end == std::string::npos) break;
        start = end + 1;
    }
    if (out.empty()) throw std::runtime_error("at least one connector reference is required");
    return out;
}
int execute_render3d(const fs::path& board, const fs::path& directory,
                     const std::string& kicad_cli,
                     const std::optional<fs::path>& source_project_directory) {
    Render3dOptions render_options;
    render_options.kicad_cli = kicad_cli;
    render_options.source_project_directory = source_project_directory;
    const auto result = render_board_3d(board, directory, render_options);
    for (const auto& failure : result.failures)
        std::cerr << failure.view << ": " << failure.diagnostic << '\n';
    if (result.ok()) std::cout << result.summary() << '\n';
    return result.ok() ? 0 : 1;
}
int execute_render_layers(const fs::path& board, const fs::path& directory,
                          const std::string& kicad_cli, int dpi) {
    LayerRenderOptions layer_options;
    layer_options.kicad_cli = kicad_cli;
    layer_options.dpi = dpi;
    const auto result = render_board_layers(board, directory, layer_options);
    for (const auto& failure : result.failures)
        std::cerr << failure.name << ": " << failure.diagnostic << '\n';
    if (result.ok()) std::cout << result.summary() << '\n';
    return result.ok() ? 0 : 1;
}
}

std::optional<int> run_project_command(int argc, char** argv) {
    if (argc < 2) return std::nullopt;
    const std::string first = argv[1];
    if (!project_command(first) && first != "--repo" && first != "--project") return std::nullopt;
    const auto options = parse(argc, argv);
    if(options.help){
        std::cout<<"usage: schgen "<<options.command;
        if(options.command=="build"||options.command=="subsystem-new")std::cout<<" NAME";
        else if(experiment_command(options.command)&&options.command!="dump-circuits")std::cout<<(options.command=="w11-sweep"?" MM":" TAG")<<" [SHEET ...]";
        std::cout<<" [options]\nOptions:\n  --help, -h\n";
        const std::set<std::string> flags={"--no-render","--timing","--precheck","--stop-after-placement","--no-pour","--cons-only","--allow-missing","--qualified-refs","--no-ngspice","--keep","--compact-placement","--multiscale-outline","--edge-feasibility","--failed-first-retry","--owned-quality-first","--shape-area-first","--owned-face-cohesion","--owned-extent-alternatives","--granular-minor-occupancy","--vertical-compaction"};
        for(const auto& option:options.help_options)std::cout<<"  "<<option<<(flags.count(option)?"":" VALUE")<<(option=="--output"?" (alias -o)":"")<<'\n';
        if(options.command=="board")std::cout<<"--granular-minor-occupancy: reserve individual opposite-face courtyards with fanout halos and through-hole occupancy; requires compact placement.\n--vertical-compaction: also explore vertical leftover contacts for explicit contract-group sheets; all qualification gates remain active.\n";
        if(options.command=="nets"||options.command=="board-schematic"||options.command=="pcb-stage")std::cout<<"--output is required.\n";
        if(options.command=="board")std::cout<<"--initial-outline-mm WIDTHxHEIGHT: re-evaluate a starting candidate, then continue bounded optimisation. Not a fixed outline or cached acceptance; conflicts with a fixed project outline. All gates remain active.\n";
        if(options.command=="board")std::cout<<"--multiscale-outline: opt-in bounded axis/diagonal refinement; may stop at a larger local solution. Use a validated starting candidate when available. All gates remain active; fixed outlines conflict.\n";
        if(options.command=="board")std::cout<<"--edge-feasibility: opt-in sequential clearance-aware initial edge runs; requires --compact-placement. Not a complete joint solver. Rounded poses are rechecked; all gates remain active.\n";
        if(options.command=="board")std::cout<<"--joint-separation-states N: opt-in failure-only coupled-axis search, with interior-neighbour translation after constrained-only solves fail. N bounds each joint search, not total build work; hardware-fixed obstacles and all gates remain active. Requires --compact-placement.\n";
        if(options.command=="board")std::cout<<"--shape-choice-replays N: failure-only alternative shape/side prefixes. N bounds additional attempts per packing call, not total build work; successful incumbents and every hardware gate remain unchanged. Requires --compact-placement and --interior-order.\n";
        if(options.command=="board")std::cout<<"--audit-projections 1|2: simultaneous source-audit AST projections (default 1). Two trades more memory for potential throughput; audit coverage and source-change checks are unchanged.\n";
        if(options.command=="board")std::cout<<"--reseat-poses N --reseat-frontier N [--reseat-continuations N]: failure-only placement alternatives; both pose/frontier limits required. Continuations revisit early choices after downstream failure and require --interior-order. All hardware checks remain active; limits bound search effort, not feasibility. Requires --compact-placement. --reseat-victim-shapes adds one full alternate-victim-shape strategy only after original strategies fail; requires explicit --interior-order and pose/frontier limits. With --failed-first-retry, also tries combined order/shape recovery; continuations may be enabled together.\n";
        if(options.command=="board")std::cout<<"--owned-quality-first: opt-in same-pose, same-face owned proximity priority; requires --compact-placement. May increase inter-block estimate. No hardware proximity limit is implied; all gates remain active.\n";
        if(options.command=="board")std::cout<<"--shape-area-first: opt-in area-first legal shape selection and retry order; requires --compact-placement. Local envelope area does not guarantee a smaller board; all gates remain active.\n";
        if(options.command=="board")std::cout<<"--owned-extent-alternatives: append bounded extent-first owned-group candidates; requires --compact-placement. Original alternatives and all gates remain active.\n";
        if(options.command=="board")std::cout<<"--owned-face-cohesion: append owner/cap same-face initial packs, preserving existing candidates.\n--owned-shape SHEET=TAG: restrict a measured candidate by generated tag; unknown, ambiguous or infeasible choices fail without substitution. Requires --compact-placement. All gates remain active.\n";
        if(options.command=="board")std::cout<<"--contract-group-face-sheet SHEET: repeat for multiple sheets; experimental rigid-group bottom candidates, requires --compact-placement. Controlled-net owners and top-access parts remain pinned. No assembly or thermal approval is implied; all gates remain active.\n";
        if(options.command=="board")std::cout<<"--require-bottom-sheet SHEET: require an already eligible bottom-side shape; repeat for multiple sheets. Requires --compact-placement. Does not create eligibility or waive hardware checks.\n";
        if(options.command=="board")std::cout<<"--floorplan-spec PATH: read an explicit candidate specification without editing the project default.\n--interior-order 0|1|2|3: use a single connectivity/area/scarcity/constraint order; no alternate-order retries unless explicitly enabled. Diagnostic strategy selection, not cached acceptance. All gates remain active.\n--failed-first-retry: one opt-in failed-block-first restart after interior seating failure; requires --compact-placement and --interior-order. Successful incumbents are retained. Final geometry and hard-term checks remain mandatory.\n";
        if(options.command=="chir-rung"||options.command=="w11-sweep")std::cout<<"Publishes board artifacts; restores input spec and fallback baseline. Diagnostic pass=False is not a successful board gate.\n";
        return 0;
    }
    if (options.command == "subsystem-new") {
        if (options.subsystems.size() != 1) throw ProjectError("subsystem-new requires exactly one package name");
        const auto result = scaffold_subsystem(repo_subsystems_dir(fs::absolute(options.repository)), options.subsystems.front());
        std::cout << subsystem_scaffold_summary(result);
        return 0;
    }
    if(options.command=="board-check"){
        if(!options.subsystems.empty())throw ProjectError("board-check takes no subsystem selection");
        if(!options.project)throw ProjectError("board-check requires --project BOARD");
        const auto repository=fs::weakly_canonical(fs::absolute(options.repository));
        const auto board=fs::weakly_canonical(repo_board_dir(repository,*options.project));
        const auto catalogue=project_catalog_paths(repository,board);
        if(!compile_part_catalog(catalogue.parts_dir.string(),catalogue.part_catalog.string()))throw ProjectError("the part catalogue could not be compiled from "+catalogue.parts_dir.string());
        if(!open_part_catalog(catalogue.part_catalog.string()))throw ProjectError("cannot open native part catalog");
        const auto result=check_board_definition(repository,board,options.run_config.empty()?repository/run_config_file:fs::absolute(options.run_config));
        const auto text=result.text();
        if(!options.output.empty())publish_text(options.output,text);
        std::cout<<text;
        return result.ok()?0:1;
    }
    if(options.command=="basis-check"){
        if(!options.subsystems.empty())throw ProjectError("basis-check takes no subsystem selection");
        const auto repository=fs::absolute(options.repository);
        if(!open_part_catalog(repo_catalog_file(repository).string()))throw ProjectError("cannot open native part catalog");
        const auto config=options.run_config.empty()?repository/run_config_file:fs::absolute(options.run_config);
        bool audited_once=false;
        for(const auto& board:board_folders(repository)){
            apply_run_config(config,load_board(board,load_module(module_root_in(repository,board))).name);
            const auto sources=author_copper_debt_sources(repository);
            if(!audited_once){
                const auto audited=audit_component_basis(sources.circuits,sources.basis_scopes,sources.basis);
                std::cout<<component_basis_report(audited)<<'\n';
                if(!audited.ok())return 1;
                audited_once=true;
            }
            verify_copper_debt_sources(sources);
            std::cout<<"COPPER CLAIMS: PASS — "<<sources.claims.claims.size()<<" claims verified on every board folder and the library under the stack-up of "<<repo_board_name(board)<<'\n';
        }
        return 0;
    }
    if ((options.command == "render3d" || options.command == "render-layers") && !options.pcb.empty()) {
        if (!options.subsystems.empty()) throw ProjectError(options.command + " takes no subsystem names");
        const fs::path board = fs::absolute(options.pcb);
        const fs::path pcb_dir = board.parent_path();
        if (options.command == "render-layers") {
            const fs::path directory = options.output.empty() ? (pcb_dir / "renders" / "layers") : options.output;
            return execute_render_layers(board, directory, options.kicad_cli, options.dpi);
        }
        std::optional<fs::path> source_dir;
        if (options.project) {
            const auto resolved = resolve_project_paths(options.repository, options.project);
            source_dir = resolved.output_root.empty() ? resolved.project_root : resolved.output_root;
        }
        const fs::path directory = options.output.empty() ? (pcb_dir / "renders") : options.output;
        return execute_render3d(board, directory, options.kicad_cli, source_dir);
    }
    auto paths = resolve_project_paths(options.repository, options.project);
    if (!options.run_config.empty()) paths.run_config = fs::absolute(options.run_config);
    const auto config = load_project_config(paths);
    const fs::path base_out = paths.output_root.empty() ? paths.project_root : paths.output_root;
    if(options.command=="subsystem-check"||options.command=="carrier-check"){
        if(!options.subsystems.empty())throw ProjectError(options.command+" takes no subsystem selection");
        if(!open_part_catalog(repo_catalog_file(paths.repository_root).string()))throw ProjectError("cannot open native part catalog");
        if(options.command=="subsystem-check"){
            const auto result=check_subsystem_structure(repo_subsystems_dir(paths.repository_root),
                native_subsystem_factories(make_guarded_native_authoring_context(paths.repository_root)),AuthoringPackageMode::native_assets);
            std::cout<<result.summary()<<'\n';return result.exit_code(true);
        }
        const auto authored=author_board_pipeline_inputs(paths);
        const auto result=check_carrier_structure(paths.subsystems_dir,repo_subsystems_dir(paths.repository_root),
            authored.factories,AuthoringPackageMode::native_assets);
        std::cout<<result.summary()<<'\n';return result.exit_code();
    }
    if(options.command=="nets"){
        if(options.output.empty()||!options.subsystems.empty())throw ProjectError("nets requires --output HEADER and no subsystem selection");
        const auto result=write_net_contract_header(load_net_contract_input(paths),options.output);
        std::cout<<"NET CONTRACT: "<<result.som.size()<<" SoM nets, "<<result.rails.size()<<" rails -> "<<options.output.string()<<'\n';
        return 0;
    }
    if(experiment_command(options.command)){
        if(!open_part_catalog(repo_catalog_file(paths.repository_root).string()))throw ProjectError("cannot open native part catalog");
        if(options.command=="dump-circuits"){
            if(!options.subsystems.empty())throw ProjectError("dump-circuits takes no subsystem selection");
            std::cout<<run_dump_circuits(paths,repo_board_name(paths.project_root));return 0;
        }
        if(options.subsystems.empty())throw ProjectError(options.command+" requires a tag or ordinary-via cost");
        const auto argument=options.subsystems.front();
        const std::vector<std::string> selected(options.subsystems.begin()+1,options.subsystems.end());
        if(options.command=="chir-rung"||options.command=="w11-sweep"){
            ExperimentBoardPaths files{paths.project_root/"floorplan.json",paths.reports_dir/"fallback_baseline.json",
                base_out/board_file_name(paths.file_stem,BoardFileKind::Pcb),paths.reports_dir/"experiment_verdicts.json"};
            ExperimentBoardHost host;
            host.run_board=[&](const ExperimentBoardRequest& request){
                BoardPipelineOptions build;build.native_policy=true;build.no_render=request.no_render;
                build.extraction.kicad_cli=options.kicad_cli;
                if(request.ordinary_via_mm){auto experiment=std::make_shared<FloorplanExperiment>();
                    experiment->ordinary_via_mm=request.ordinary_via_mm;build.pcb.experiment=std::move(experiment);}
                const auto result=run_board_pipeline(paths,build);
                return ExperimentBoardRun{result.exit_code(),result.report(),{}};
            };
            const auto result=options.command=="chir-rung"?run_chir_rung(files,host,argument,selected):
                run_w11_sweep(files,host,argument,selected);
            std::cout<<result.output;return 0;
        }
        // Probes author and extract fresh connectivity in private scratch; the
        // source project's circuit snapshots, board and baselines stay intact.
        struct ProbeScratch{fs::path path;~ProbeScratch(){std::error_code ignored;fs::remove_all(path,ignored);}};
        auto pattern=(fs::temp_directory_path()/"schgen-probe-XXXXXX").string();
        const auto created=::mkdtemp(pattern.data());if(!created)throw ProjectError("cannot create probe scratch");
        ProbeScratch scratch{created};
        const auto authored=author_board_pipeline_inputs(paths);
        std::vector<CircuitSheetIr> sheets;std::vector<std::string> names;
        for(const auto& circuit:authored.circuits){sheets.push_back(circuit.circuit);names.push_back(circuit.name);}
        const auto index=extend_sheet_index(load_sheet_index(paths),names).index;
        const auto roles=load_sheet_roles(paths,authored.circuits);
        const auto link=link_sheets(sheets,sheet_module_connectors(roles),parse_json_file(paths.som_interface_file.string()),
            parse_json_file((paths.project_root/"som_mapping.json").string()), paths.module.do_not_load_straps);
        if(!link.ok())throw ProjectError("probe link failed: "+link.report());
        std::vector<BoardSheetInput> inputs;
        for(const auto& sheet:sheets){const auto band=std::find_if(index.begin(),index.end(),[&](const auto& entry){return entry.first==sheet.name;});
            if(band==index.end())throw ProjectError("probe sheet index missing "+sheet.name);
            inputs.push_back({sheet,band->second,std::nullopt});}
        SymbolLibrary library = project_symbol_library(paths);BoardSchematicOptions schematic;
        schematic.root_name=paths.file_stem;schematic.extraction.kicad_cli=options.kicad_cli;
        schematic.reports_dir=scratch.path/"reports";
        const auto board=build_board_schematic(inputs,library,scratch.path,schematic);
        if(!board.ok())throw ProjectError("probe schematic gate failed: "+board.report);
        auto input=load_board_inputs(paths,authored.circuits,roles,link,board_circuit_netlist(extract_netlist(board.root_path,schematic.extraction),authored.circuits));
        input.floorplan.sheet_index=index;
        const auto result=options.command=="w12-bound"?run_w12_bound(std::move(input),argument,selected):
            run_w12_stageprobe(std::move(input),argument,selected,options.conservative_only);
        std::cout<<result.output;return 0;
    }
    const auto som = options.som.empty() ? paths.som_schematic : options.som;
    if (options.command == "build") {
        if (options.subsystems.size()!=1) throw ProjectError("build requires exactly one registered subsystem name");
        if (!open_part_catalog(repo_catalog_file(paths.repository_root).string()))
            throw ProjectError("cannot open native part catalog");
        ProjectAuthoringInput input;input.project_root=paths.project_root;
        input.context=make_guarded_native_authoring_context(paths.repository_root);
        const auto circuit=author_project_subsystem(repo_board_name(paths.project_root),options.subsystems.front(),input);
        struct Scratch {fs::path path;~Scratch(){if(!path.empty()){std::error_code ignored;fs::remove_all(path,ignored);}}} scratch;
        auto output=options.output;
        if(output.empty()){
            auto pattern=(fs::temp_directory_path()/"schgen-build-XXXXXX").string();
            const auto created=::mkdtemp(pattern.data());if(!created)throw ProjectError("cannot create subsystem build scratch");
            scratch.path=created;output=scratch.path;
        }
        SymbolLibrary library = project_symbol_library(paths);SubsystemBuildOptions build;
        build.no_render=options.no_render;build.extraction.kicad_cli=options.kicad_cli;
        build.project_name=load_project_config(paths).name;
        const auto result=build_subsystem_sheet(circuit,library,output,build);
        std::cout<<result.report;return result.ok()?0:1;
    }
    if (options.command == "board") {
        if (!options.subsystems.empty()) throw ProjectError("board requires the complete project; subsystem selection is not supported");
        if (!open_part_catalog(repo_catalog_file(paths.repository_root).string()))
            throw ProjectError("cannot open native part catalog");
        BoardPipelineOptions build;
        build.output_root = options.output;
        build.no_render = options.no_render;
        build.stop_before_layout = options.precheck;
        build.stop_after_placement = options.stop_after_placement;
        build.timing = options.timing;
        build.audit.projection_slots = options.audit_projection_slots;
        build.native_policy = true;
        build.pcb.compact_search = options.compact_search;
        if(options.layout_squeeze)build.layout=layout::StageOptions{options.plane_net,options.overmold_parts};
        build.pcb.floorplan_spec = options.floorplan_spec;
        if(options.initial_outline || options.interior_order || options.multiscale_outline || options.edge_feasibility || options.owned_quality_first || options.shape_area_first || options.granular_minor_occupancy || options.vertical_compaction || options.owned_extent_alternatives || options.owned_face_cohesion || !options.owned_shapes.empty() || !options.contract_group_face_sheets.empty() || !options.require_bottom_sheets.empty() || options.joint_states || options.reseat_pose_limits){
            auto experiment=std::make_shared<FloorplanExperiment>();
            experiment->initial_outline=options.initial_outline;
            experiment->interior_order=options.interior_order;
            experiment->joint_separation_states=options.joint_states;
            experiment->shape_choice_replays=options.shape_choice_replays;
            experiment->reseat_pose_limits=options.reseat_pose_limits;
            experiment->multiscale_outline=options.multiscale_outline;
            experiment->compact_edge_feasibility=options.edge_feasibility;
            experiment->failed_first_retry=options.failed_first_retry;
            experiment->owned_quality_first=options.owned_quality_first;
            experiment->shape_area_first=options.shape_area_first;
            experiment->granular_minor_occupancy=options.granular_minor_occupancy;
            experiment->vertical_compaction=options.vertical_compaction;
            experiment->owned_extent_alternatives=options.owned_extent_alternatives;
            experiment->owned_face_cohesion=options.owned_face_cohesion;
            experiment->owned_shape_tags=options.owned_shapes;
            experiment->contract_group_face_sheets=options.contract_group_face_sheets;
            experiment->require_bottom_sheets=options.require_bottom_sheets;
            build.pcb.experiment=std::move(experiment);
        }
        build.extraction.kicad_cli = options.kicad_cli;
        const auto result = run_board_pipeline(paths, build);
        std::cout << result.report();
        return result.exit_code();
    }
    if (options.command == "model3d-check") {
        if (!options.subsystems.empty()) throw ProjectError("model3d-check takes no subsystem names");
        const auto directory = options.output.empty() ? paths.reports_dir : options.output;
        const auto result = run_model3d(paths.parts_dir, paths.project_root, directory);
        std::cout << result.line() << '\n';
        return result.ok ? 0 : 1;
    }
    if (options.command == "render3d" || options.command == "render-layers" || options.command == "board-step") {
        if (!options.subsystems.empty()) throw ProjectError(options.command + " takes no subsystem names");
        const auto pcb_name = board_file_name(paths.file_stem, BoardFileKind::Pcb);
        const auto routed = base_out / "routed" / pcb_name;
        const auto default_board = fs::is_regular_file(routed) ? routed : (base_out / pcb_name);
        const auto board = options.pcb.empty() ? default_board : options.pcb;
        if (options.command == "board-step") {
            if (options.output.empty()) throw ProjectError("board-step requires --output FILE");
            Render3dOptions render_options;
            render_options.kicad_cli = options.kicad_cli;
            export_board_step(board, options.output, render_options);
            std::cout << "STEP: " << options.output.string() << '\n';
            return 0;
        }
        if (options.command == "render-layers") {
            const fs::path directory = options.output.empty() ? (base_out / "renders" / "layers") : options.output;
            return execute_render_layers(board, directory, options.kicad_cli, options.dpi);
        }
        const fs::path directory = options.output.empty() ? (base_out / "renders") : options.output;
        return execute_render3d(board, directory, options.kicad_cli, base_out);
    }
    if (options.command == "pcb-drc") {
        if (!options.subsystems.empty()) throw ProjectError("pcb-drc takes no subsystem names");
        const auto board = options.pcb.empty() ? base_out / board_file_name(paths.file_stem, BoardFileKind::Pcb) : options.pcb;
        const auto result = run_pcb_drc(board);
        const auto errors = result.n_errors ? *result.n_errors :
            run_pcb_drc(board, std::chrono::minutes{5}, false).n_violations;
        std::string report = "PCB DRC: " + std::to_string(errors) + " errors, " +
            std::to_string(result.n_violations) + " total findings, " +
            std::to_string(result.n_unconnected) + " unconnected (unrouted)\n";
        for (const auto& [type, count] : result.by_type)
            report += "  " + type + ": " + std::to_string(count) + "\n";
        std::cout << report;
        if (!options.output.empty()) publish_text(options.output, report);
        return errors ? 1 : 0;
    }
    if (options.command == "som-interface") {
        if (!options.subsystems.empty()) throw std::runtime_error("som-interface takes no subsystem names");
        const auto output = options.output.empty() ? paths.som_interface_file : options.output;
        if (refs(options.refs).empty()) throw std::runtime_error("som-interface requires --refs");
        std::cout << write_som_interface(som, options.refs, output, {options.kicad_cli});
        return 0;
    }
    if (options.command == "selftest") {
        std::vector<SelftestSheetInput> inputs;
        if (options.subsystems.empty()) inputs.push_back({selftest_rc_fixture(), "m1_rc", "m1_rc"});
        const auto selected = load_project_circuits(paths, options.subsystems.empty()
            ? std::vector<std::string>{"uart_bridge"} : options.subsystems);
        for (const auto& circuit : selected)
            inputs.push_back({circuit.circuit, circuit.path.string(), circuit.name});
        FootprintResolutionOptions fp;
        fp.parts_dir = paths.parts_dir;
        fp.library_tables = {repo_som_dir(paths.repository_root) / "fp-lib-table"};
        for (const auto* root : {"/Applications/KiCad/KiCad.app/Contents/SharedSupport/footprints",
                                "/usr/share/kicad/footprints", "/usr/local/share/kicad/footprints"})
            if (fs::is_directory(root)) { fp.kicad_footprint_root = root; break; }
        const auto resistor = resolve_footprint("Resistor_SMD:R_0603_1608Metric",
            load_footprint_library_tables(fp), fp);
        if (!resistor) throw std::runtime_error("selftest requires the real R_0603_1608Metric footprint");
        std::ifstream source(*resistor, std::ios::binary);
        if (!source) throw std::runtime_error("cannot read selftest footprint " + resistor->string());
        const std::string bytes((std::istreambuf_iterator<char>(source)), std::istreambuf_iterator<char>());
        const auto executable = find_executable(argv[0]);
        if (!executable) throw std::runtime_error("cannot resolve selftest worker executable");
        SelftestFullOptions run;
        run.keep = options.keep;
        run.extraction.kicad_cli = options.kicad_cli;
        run.worker_command = {fs::absolute(*executable).string(), "selftest-worker"};
        run.progress = [](const std::string& text) { std::cout << text << std::flush; };
        SymbolLibrary library = project_symbol_library(paths);
        const auto result = run_full_selftest(inputs,
            selftest_model_fixtures(pcb_check_footprint(resistor->string(), bytes)), library, run);
        if (!options.output.empty()) publish_text(options.output, result.report);
        return result.exit_code();
    }
    if (options.command == "fab-profile") {
        if (!options.subsystems.empty()) throw ProjectError("fab-profile requires the emitted project board");
        const auto reports = options.output.empty() ? paths.reports_dir : options.output;
        const auto result = run_manufacturing_fab(reports, base_out / board_file_name(paths.file_stem, BoardFileKind::Pcb),
            base_out / "manufacturing" / board_file_name(paths.file_stem, BoardFileKind::DesignRules),
            base_out / board_file_name(paths.file_stem, BoardFileKind::Project));
        std::cout << result.report() << '\n';
        return result.ok ? 0 : 1;
    }
    if (options.command == "pcb-stage") {
        if (options.output.empty()) throw ProjectError("pcb-stage requires --output DIRECTORY");
        if (!options.subsystems.empty()) throw ProjectError("pcb-stage requires the complete project, not selected sheets");
        BoardInputOptions pcb_options;
        pcb_options.compact_search=options.compact_search;
        const auto stage = prepare_board_pcb(paths, {options.kicad_cli},pcb_options);
        const auto run_search = load_run_config(paths.run_config ? *paths.run_config : paths.repository_root / run_config_file).search;
        if (options.no_pour) {
            fs::create_directories(options.output);
            const auto& stem = stage.inputs.floorplan.project.file_stem;
            const auto policy = pcb_emit_policy(stage.inputs.floorplan.project);
            publish_text(options.output / board_file_name(stem, BoardFileKind::Pcb), stage.emission.pcb);
            publish_text(options.output / board_file_name(stem, BoardFileKind::Project), board_project_text(stage, options.output));
            publish_text(options.output / board_file_name(stem, BoardFileKind::ProjectRules),
                         land_spacing_kicad_rules(judge_land_spacing(PcbCheckInput(stage.placement.model))));
            publish_text(options.output / "route_setup.json", board_route_setup(stage));
            std::ostringstream layers_json;
            layers_json << "[";
            bool first_layer = true;
            for (const CopperLayer& layer : board_stackup().copper) {
                if (layer.role != CopperRole::power) continue;
                layers_json << (first_layer ? "" : ",") << json_quote(layer.name);
                first_layer = false;
            }
            layers_json << "]";
            std::ostringstream power_json;
            power_json << "{\"layers\":" << layers_json.str()
                       << ",\"rail_class\":" << json_quote(policy.power_class)
                       << ",\"power_seeds\":" << run_search.power_seeds
                       << ",\"threads\":" << run_search.threads << "}\n";
            publish_text(options.output / "power_layers.json", power_json.str());
        } else {
            PourMemo pours(run_search.power_seeds, run_search.threads);
            publish_board_pcb(stage, options.output, pours);
        }
        for (const auto& diagnostic : stage.emission.diagnostics) std::cout << diagnostic << '\n';
        std::cout << "PCB STAGE: constructed " << stage.placement.model.insts.size()
                  << " footprints -> " << options.output.string()
                  << " (construction only; independent board gates must still run)\n";
        return 0;
    }
    const auto circuits = options.subsystems.empty() ? load_project_circuits(paths)
                        : load_project_circuits(paths, options.subsystems);
    std::vector<CircuitSheetIr> sheets;
    sheets.reserve(circuits.size());
    for (const auto& circuit : circuits) sheets.push_back(circuit.circuit);
    const auto board_power = [&] {
        const auto board = options.subsystems.empty() ? circuits : load_project_circuits(paths);
        return load_board_power_policy(paths, board, load_sheet_roles(paths, board));
    };
    if (options.command == "gallery") {
        if (!options.subsystems.empty()) throw ProjectError("gallery requires the complete project");
        const auto input = load_gallery_input(paths, circuits);
        const auto changed = write_gallery(input);
        std::cout << gallery_summary(input, changed) << '\n';
        return 0;
    }
    if (options.command == "preflight") {
        const auto result = assess_procurement(procurement_inventory(circuits), live_procurement_provider(),
            options.quantity, options.minimum_stock, options.allow_missing);
        if (!options.output.empty()) publish_text(options.output, result.report);
        std::cout << result.report;
        return result.ok ? 0 : 1;
    }
    if (options.command == "manifest") {
        const auto module_pins = load_som_interface(paths.som_interface_file);
        const auto pins = stm32_pin_map(extract_som_zynq(paths.som_schematic, paths.module.controller_ref,
            som_interface_refs(module_pins), {options.kicad_cli}), module_pins);
        const auto power = board_power();
        auto input = prepare_manufacturing_manifest(circuits, pins, power);
        input.file_stem = paths.file_stem;
        const auto destination = options.output.empty() ? paths.manifest_file : options.output;
        run_manufacturing_manifest(input, base_out, destination, power);
        std::cout << "MANIFEST: " << destination.string() << '\n';
        return 0;
    }
    if (options.command == "si-constraints") {
        const auto directory = options.output.empty() ? base_out : options.output;
        const auto result = run_si_constraints(circuits, paths.project_root / "research/si_spec.json",
            directory / "manufacturing" / board_file_name(paths.file_stem, BoardFileKind::DesignRules), directory / "manufacturing/SI_CONSTRAINTS.md");
        std::cout << result.verdict.summary() << '\n';
        return result.verdict.ok ? 0 : 1;
    }
    if(options.command=="power-sequence") {
        const auto policy=board_power();const auto power=analyze_power(circuits,policy);
        const auto mapping=link_mapping_from_json(parse_json_file((paths.project_root/"som_mapping.json").string()),paths.module.do_not_load_straps);
        const auto text=render_power_sequence_svg(build_power_sequence(circuits,power,module_supply_rail(paths.module.draw,mapping),policy),load_project_config(paths).name,power.ok(),policy);
        const auto output=options.output.empty()?base_out/"docs/power_sequence.svg":options.output;
        publish_text(output,text);std::cout<<options.command<<": "<<output.string()<<'\n';return 0;
    }
    if (options.command == "bom-values" || options.command == "footprint-pads" ||
        options.command == "pin-completeness" || options.command == "symbol-law" || options.command == "spice") {
        std::string report;bool ok=false;
        const auto data=repo_verify_data_dir(paths.repository_root);
        if(options.command=="bom-values") {
            const auto r=check_bom_values(circuits,load_bom_value_catalog(data/"lcsc_values.json"));
            report=r.report();ok=r.ok;
        } else if(options.command=="spice") {
            auto r=extract_spice_checks(circuits,board_power(),load_sheet_roles(paths,options.subsystems.empty()?circuits:load_project_circuits(paths)));SpiceRunOptions run;run.allow_ngspice=!options.no_ngspice;
            run_ngspice_crosschecks(r,run);report=spice_report(r,ngspice_available().has_value());ok=r.ok();
        } else {
            SymbolLibrary library = project_symbol_library(paths);
            if(options.command=="pin-completeness") {
                const auto r=check_pin_completeness(circuits,library,load_nc_allowlist(data/"nc_allowlist.json"));
                report=r.report();ok=r.ok;
            } else if(options.command=="symbol-law") {
                const auto r=check_symbol_law(sheets,library);report=r.summary();ok=r.ok();
            } else {
                FootprintResolutionOptions fp;fp.parts_dir=repo_parts_dir(paths.repository_root);
                fp.library_tables={repo_som_dir(paths.repository_root)/"fp-lib-table"};
                for(const auto& [from,alias]:load_part_facts_in(fp.parts_dir).footprint_aliases)fp.aliases.emplace(from,alias.footprint);
                for(const auto* root:{"/Applications/KiCad/KiCad.app/Contents/SharedSupport/footprints","/usr/share/kicad/footprints","/usr/local/share/kicad/footprints"})
                    if(fs::is_directory(root)){fp.kicad_footprint_root=root;break;}
                const auto r=check_footprint_pads(circuits,library,fp);report=r.report();ok=r.ok;
            }
        }
        if(!options.output.empty())publish_text(options.output,report+"\n");
        std::cout<<report<<'\n';return ok?0:1;
    }
    if (options.command == "powertree" || options.command == "thermal" || options.command == "part-rules") {
        const auto policy = board_power();
        const auto power = analyze_power(circuits, policy);
        std::string report;
        bool ok = false;
        if (options.command == "powertree") {
            report = power_report(power, load_project_config(paths).name, policy); ok = power.ok();
        } else if (options.command == "part-rules") {
            const auto result = analyze_part_rules(circuits,power,policy);
            report = part_rules_report(result); ok = result.ok();
        } else {
            const auto pcb = options.pcb.empty() ? base_out / board_file_name(paths.file_stem, BoardFileKind::Pcb) : options.pcb;
            std::optional<ThermalCopper> copper;
            if (fs::exists(pcb)) copper = scan_thermal_copper(pcb);
            std::string source;
            if (copper) {
                const auto relative = fs::weakly_canonical(pcb).lexically_relative(paths.repository_root);
                source = !relative.empty() && *relative.begin() != ".." ? relative.string() : pcb.string();
            }
            const auto result = analyze_thermal(circuits,power,policy,copper?&*copper:nullptr,source);
            report = thermal_report(result); ok = result.ok();
        }
        if (!options.output.empty()) publish_text(options.output,report+"\n");
        std::cout << report << '\n';
        return ok ? 0 : 1;
    }
    if (options.command == "constraints") {
        const auto directory = options.output.empty() ? base_out / "manufacturing" : options.output;
        const auto result = write_layout_constraints(circuits, paths.project_root / "research/si_spec.json", directory);
        std::cout << "LAYOUT CONSTRAINTS: " << result.port_count << " ports -> " << directory.string() << '\n';
        return 0;
    }
    if (options.command == "board-schematic") {
        // A schematic-stage command, not an alias for the complete board
        // pipeline: PCB, manufacturing and model gates remain separate.
        if (options.output.empty())
            throw std::runtime_error("board-schematic requires --output DIRECTORY (schematic stage only)");
        const auto index = load_sheet_index(paths);
        std::vector<BoardSheetInput> input;
        for (const auto& c : circuits) {
            const auto band = std::find_if(index.begin(), index.end(),
                [&](const auto& item) { return item.first == c.name; });
            if (band == index.end())
                throw std::runtime_error("missing persistent sheet-index band for " + c.name);
            input.push_back({c.circuit, band->second, std::nullopt});
        }
        SymbolLibrary library = project_symbol_library(paths);
        BoardSchematicOptions build;
        build.root_name = paths.file_stem;
        build.sheet_subdir = "schematic";
        build.reports_dir = options.output / "reports";
        build.extraction.kicad_cli = options.kicad_cli;
        const auto result = build_board_schematic(input, library, options.output, build);
        std::cout << result.report << '\n';
        std::cout << "BOARD SCHEMATIC: " << (result.ok() ? "PASS" : "FAIL")
                  << " (schematic stage only; " << input.size() << " sheets)\n";
        return result.ok() ? 0 : 1;
    }
    if (options.command == "design-rules" || options.command == "testpoints") {
        std::string report;
        bool ok;
        if (options.command == "design-rules") {
            SymbolLibrary library = project_symbol_library(paths);
            const auto result = check_design_rules(sheets,
                [&](const std::string& id) -> const SymbolDef& { return library.get(id); });
            report = result.report();
            ok = result.ok();
        } else {
            const auto result = check_testpoint_coverage(sheets);
            report = result.report();
            ok = result.ok();
        }
        if (!options.output.empty()) publish_text(options.output, report + "\n");
        std::cout << report << '\n';
        return ok ? 0 : 1;
    }
    if (options.command == "circuit-check") {
        SymbolLibrary library = project_symbol_library(paths);
        bool ok = true;
        for (const auto& sheet : sheets) {
            const auto result = check_circuit_electrical(sheet, library);
            std::cout << sheet.name << ": " << result.summary() << '\n';
            ok = result.ok() && ok;
        }
        return ok ? 0 : 1;
    }
    if (options.command == "link" || options.command == "diagram") {
        SymbolLibrary library = project_symbol_library(paths);
        for (const auto& sheet : sheets) validate_circuit(sheet, library);
        const auto contract = options.contract.empty() ? paths.som_interface_file : options.contract;
        const auto contract_json = parse_json_file(contract.string());
        const auto result = link_sheets(sheets, sheet_module_connectors(load_sheet_roles(paths, circuits)), contract_json,
            parse_json_file((paths.project_root / "som_mapping.json").string()), paths.module.do_not_load_straps);
        if (options.command == "diagram") {
            const auto output = options.output.empty() ? base_out / "docs/block_diagram.svg" : options.output;
            write_block_diagram(result, link_som_nets_from_json(contract_json), output);
            std::cout << "DIAGRAM: " << output.string() << '\n';
            return result.ok() ? 0 : 1;
        }
        const auto report = result.report();
        if (!options.output.empty()) publish_text(options.output, report + "\n");
        std::cout << report << '\n';
        return result.ok() ? 0 : 1;
    }
    if (options.command == "project-check") {
        std::size_t parts = 0, nets = 0;
        for (const auto& sheet : sheets) { parts += sheet.parts.size(); nets += sheet.nets.size(); }
        std::cout << "PROJECT: PASS " << config.name << " (" << sheets.size()
                  << " circuits, " << parts << " parts, " << nets << " nets; native JSON validation)\n";
        return 0;
    }
    if (options.command == "bom") {
        const auto bom = generate_bom(sheets, options.qualified_refs);
        const auto output = options.output.empty() ? fs::current_path() / "bom_jlc.csv" : options.output;
        publish_text(output, bom.csv);
        std::cout << "BOM written: " << output.string() << " (" << bom.rows.size() << " line items)\n";
        if (!bom.missing_lcsc.empty()) {
            std::cout << "MISSING LCSC (" << bom.missing_lcsc.size() << "):\n";
            for (const auto& missing : bom.missing_lcsc) std::cout << "  " << missing << '\n';
        }
        return bom.missing_lcsc.empty() || options.allow_missing ? 0 : 1;
    }
    XdcInput live_input;
    live_input.refs = som_interface_refs(load_som_interface(options.contract.empty() ? paths.som_interface_file : options.contract));
    const auto live = extract_som_zynq(som, paths.module.fpga_ref, live_input.refs, {options.kicad_cli});
    apply_som_to_xdc(live_input, live);
    live_input.pins_file = board_file_name(paths.file_stem, BoardFileKind::PinConstraints);
    const auto input = load_project_xdc_input(paths.repository_root, paths.project_root,
        sheets, std::move(live_input), som, options.contract);
    const auto xdc = generate_xdc(input);
    const auto xdc_path = !options.output.empty() ? options.output : paths.fpga_dir / input.pins_file;
    publish_text(xdc_path, xdc.text);
    for (const auto& check : xdc.checks) std::cout << "  check: " << check << '\n';
    std::cout << "XDC: " << xdc_path.string() << " (" << xdc.entries.size() << " pins)\n";
    return 0;
}
}
