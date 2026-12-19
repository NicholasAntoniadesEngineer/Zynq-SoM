#include "schgen/route_bridge.hpp"
#include "route_bridge_internal.hpp"

#include "schgen/pcb_checks.hpp"
#include "schgen/route_check.hpp"
#include "schgen/route_checkpoint.hpp"
#include "schgen/route_ready.hpp"

#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace schgen::route {
using namespace bridge_detail;

namespace {

constexpr NamedConstant json_control_limit{"json_control_limit", 32, "code", "definition",
    "first printable ASCII character code point for JSON string escaping"};
constexpr NamedConstant hex_nibble_shift{"hex_nibble_shift", 4, "bits", "definition",
    "bit shift for extracting the upper hexadecimal nibble of a byte"};
constexpr NamedConstant hex_nibble_mask{"hex_nibble_mask", 15, "mask", "definition",
    "bit mask for extracting the lower hexadecimal nibble of a byte"};
constexpr NamedConstant route_power_positional_args{"route_power_positional_args", 8, "arguments", "definition",
    "positional argument count for schgen route-power"};
constexpr NamedConstant route_rails_min_args{"route_rails_min_args", 3, "arguments", "definition",
    "minimum positional argument count for schgen route-rails"};
constexpr NamedConstant route_rails_max_args{"route_rails_max_args", 4, "arguments", "definition",
    "maximum positional argument count for schgen route-rails"};
constexpr NamedConstant route_ready_positional_args{"route_ready_positional_args", 3, "arguments", "definition",
    "positional argument count for schgen route-ready"};
constexpr NamedConstant route_try_min_args{"route_try_min_args", 3, "arguments", "definition",
    "minimum positional argument count for schgen route-try"};
constexpr NamedConstant route_try_max_args{"route_try_max_args", 4, "arguments", "definition",
    "maximum positional argument count for schgen route-try"};
constexpr NamedConstant route_cleanup_positional_args{"route_cleanup_positional_args", 4, "arguments", "definition",
    "positional argument count for schgen route-cleanup"};
constexpr NamedConstant route_check_positional_args{"route_check_positional_args", 3, "arguments", "definition",
    "positional argument count for schgen route-check"};
[[maybe_unused]] constexpr std::array route_cli_local_registry{
    json_control_limit, hex_nibble_shift, hex_nibble_mask,
    route_power_positional_args, route_rails_min_args, route_rails_max_args, route_ready_positional_args,
    route_try_min_args, route_try_max_args, route_cleanup_positional_args, route_check_positional_args};

const char* const rails_schema = "schgen.route.rails/1";
const char* const usage = "usage: schgen route-try [--resume] [--verify-faults] [--every-order] [--order N] [--passes N] [--no-tidy] [--only NET1,NET2] [--stop-after STAGE] [--checkpoint-out FILE] [--from-checkpoint FILE] [--reopen-negotiate] BOARD PROJECT SETUP [BOARD_OUT]\n"
                          "       schgen route-cleanup [--checkpoint FILE] BOARD PROJECT SETUP BOARD_OUT\n"
                          "       schgen route-exits BOARD PROJECT\n"
                          "       schgen route-power [--verify-widths] [--power-seed N] [--bare-check] [--stop-after-pour] [--skip-route-ready] [--moved R1,R2] [--poured R1,R2] [--dump-rails FILE] BOARD PROJECT LAYER[,LAYER...] CLASS SETUP POWER_SEEDS THREADS BOARD_OUT\n"
                          "       schgen route-rails [--bare] [--no-proactive] [--moved R1,R2] [--rails-json FILE] BOARD PROJECT SETUP [BOARD_OUT]\n"
                          "  routes a KiCad board file under the rules and net classes of its project file, with the search\n"
                          "  settings of a route setup file, then judges the copper with the independent route check.\n"
                          "  The layer count, plane layers, net classes and clearances are all read from the two KiCad files.\n"
                          "  With BOARD_OUT the copper is added to a copy of the board.\n"
                          "  With --every-order no order is stopped when a lower one is complete and clean, to show that stopping them leaves the result as it is.\n"
                          "  With --order N only net order N is routed; --passes N sets negotiation pass count; --no-tidy skips final tidy rounds; --only NET1,NET2 restricts routing to those nets.\n"
                          "  With --stop-after STAGE (start|stubs|pairs|senses|first-pass|negotiate|pre-cleanup|complete), --checkpoint-out FILE and --from-checkpoint FILE, route-try saves or resumes exact lossless routing checkpoints.\n"
                          "  With --verify-faults the check runs again wherever the router takes the faults of the board as known, and the run stops if the two differ.\n"
                          "  With --resume the tracks and vias already on the board are taken as routed copper: copper that breaks a rule is lifted, the rest is kept\n"
                          "  and may be lifted and laid again like copper the run laid itself, and only the connections still open are routed.\n"
                          "  route-cleanup runs final copper cleanup, return-via stitching, and the PCB DFM audit (from a --checkpoint FILE, or resuming BOARD), writes BOARD_OUT, and returns zero iff complete, clean, and DFM-clean.\n"
                          "  route-power plans the rail pours of the named power layers with power seeds 0 to POWER_SEEDS - 1 and keeps the\n"
                          "  first plane wide enough everywhere, else the one with the least copper missing; THREADS power seeds are planned at a time,\n"
                          "  and the kept seed, the report and the board are the same for any THREADS.\n"
                          "  Optional flags: --power-seed N runs only seed N; --bare-check checks bare rail widths; --stop-after-pour skips route-ready; --skip-route-ready omits readiness checks; --moved / --poured force rail assignments; --dump-rails FILE writes JSON summary.\n"
                          "  With --verify-widths every pour width is also found path by path, the slow way, and the run stops if the two differ.\n"
                          "  route-rails lays off-plane rail tracks and sense lines for the specified rails (--bare, --no-proactive, --moved R1,R2, --rails-json FILE).\n"
                          "       schgen route-explain BOARD PROJECT SETUP PAD\n"
                          "  says what stops a track leaving one pad, named REFERENCE.PAD, in each of the eight directions.\n"
                          "       schgen route-check [--scorecard-json FILE] BOARD PROJECT SETUP\n"
                          "  judges the copper already on a routed board with the route check and routes nothing: the way to try a changed rule on boards routed before.\n"
                          "       schgen route-ready [--threads N] [--pairs-only] [--ways-only] [--checkpoint-in FILE] [--dump-shut FILE] BOARD PROJECT SETUP\n"
                          "  checks the planned, unrouted board for what would leave connections open, before it is routed: pairs split on a row of crowded pins and pads with no way out fail it,\n"
                          "  the pairs coupled by the pairs stage alone and the area the heavy-current tracks need are reported; --checkpoint-in (alias --from-checkpoint) skips pairs_only from a saved checkpoint; the last line is ROUTE READY: PASS or FAIL.\n"
                          "       schgen route-heavy BOARD PROJECT SETUP\n"
                          "  measures only that heavy-current figure (section D of route-ready) on the board, in about a second.\n"
                          "       schgen route-dfm [--project PROJECT] [--silk-clearance MM] BOARD\n"
                          "  runs the PCB DFM audit on a board file and returns zero iff it passes.\n";

std::string json_escape(const std::string& text) {
    std::string out = "\"";
    const char* hex = "0123456789abcdef";
    for (unsigned char c : text) {
        if (c == '"' || c == '\\') {
            out += '\\';
            out += static_cast<char>(c);
        } else if (c < static_cast<unsigned char>(json_control_limit.value)) {
            out += "\\u00";
            out += hex[c >> static_cast<unsigned>(hex_nibble_shift.value)];
            out += hex[c & static_cast<unsigned>(hex_nibble_mask.value)];
        } else {
            out += static_cast<char>(c);
        }
    }
    return out + '"';
}

std::string json_string_array(const std::vector<std::string>& items) {
    std::string out = "[";
    for (std::size_t index = 0; index < items.size(); ++index) {
        if (index > 0) out += ", ";
        out += json_escape(items[index]);
    }
    return out + "]";
}

std::vector<std::string> split_csv_items(const std::string& text, const char* what) {
    if (text.empty()) throw RouteError(std::string(what) + " requires at least one item");
    std::vector<std::string> items;
    std::size_t start = 0;
    while (start <= text.size()) {
        const std::size_t comma = text.find(',', start);
        const std::string item = text.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
        if (item.empty()) throw RouteError(std::string(what) + " has an empty item");
        items.push_back(item);
        if (comma == std::string::npos) break;
        start = comma + 1;
    }
    return items;
}

std::uint64_t parse_whole_u64(const std::string& given, const char* what, bool allow_zero) {
    if (given.empty() || given.find_first_not_of("0123456789") != std::string::npos)
        throw RouteError(std::string(what) + " must be a whole number, not '" + given + "'");
    std::uint64_t value = 0;
    const auto parsed = std::from_chars(given.data(), given.data() + given.size(), value);
    if (parsed.ec != std::errc{} || parsed.ptr != given.data() + given.size())
        throw RouteError(std::string(what) + " is out of range: '" + given + "'");
    if (!allow_zero && value == 0)
        throw RouteError(std::string(what) + " must be a whole number of at least one, not '" + given + "'");
    return value;
}

double parse_nonneg_double(const std::string& given, const char* what) {
    if (given.empty()) throw RouteError(std::string(what) + " requires a numeric value");
    char* end = nullptr;
    const double value = std::strtod(given.c_str(), &end);
    if (end != given.c_str() + given.size() || !std::isfinite(value) || value < 0.0)
        throw RouteError(std::string(what) + " must be a non-negative number, not '" + given + "'");
    return value;
}

void write_text_file(const std::string& path, const std::string& content) {
    std::ofstream out(path, std::ios::binary);
    if (!out) throw RouteError("route: cannot write " + path);
    out << content;
    if (!out) throw RouteError("route: failed writing " + path);
}

PcbDfmPolicy dfm_policy_from_project(const JsonNode& project, const char* caller) {
    PcbDfmPolicy dfm_policy;
    if (const JsonNode* b = object_field(project, "board")) {
        if (const JsonNode* ds = object_field(*b, "design_settings")) {
            if (const JsonNode* rules = object_field(*ds, "rules")) {
                if (const JsonNode* sc = object_field(*rules, "min_silk_clearance")) {
                    if (sc->kind != JsonKind::Number || !std::isfinite(sc->number_value) || sc->number_value < 0.0)
                        throw RouteError(std::string(caller) + ": board.design_settings.rules.min_silk_clearance must be a non-negative number");
                    dfm_policy.silk_clearance_mm = sc->number_value;
                }
            }
        }
    }
    return dfm_policy;
}

}

std::optional<int> run_route_command(int argc, char** argv) {
    if (argc >= 2 && std::string(argv[1]) == "route-check") {
        std::optional<std::string> scorecard_json_file;
        bool help = false;
        std::vector<std::string> pos;
        for (int i = 2; i < argc; ++i) {
            const std::string arg = argv[i];
            if (arg == "--help" || arg == "-h") {
                help = true;
            } else if (arg == "--scorecard-json") {
                if (++i >= argc) throw RouteError("route-check: missing value for " + arg);
                scorecard_json_file = argv[i];
            } else if (arg.rfind("--", 0) == 0) {
                throw RouteError("route-check: unknown option " + arg);
            } else {
                pos.push_back(arg);
            }
        }
        if (help || pos.size() != static_cast<std::size_t>(route_check_positional_args.value)) {
            std::cout << usage;
            return help ? 0 : 2;
        }
        const auto started = std::chrono::steady_clock::now();
        const RoutedBoard judged = check_board(slurp(pos[0]), parse_json_file(pos[1]), read_setup(parse_json_file(pos[2])));
        if (scorecard_json_file) write_text_file(*scorecard_json_file, judged.scorecard);
        std::cout << judged.report << (judged.complete ? "ROUTED BOARD: PASS\n" : "ROUTED BOARD: FAIL (" + judged.left + ")\n");
        std::cerr << std::fixed << std::setprecision(1) << "route-check: judged in " << std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count() << " s\n";
        return judged.complete ? 0 : 1;
    }
    if (argc == 6 && std::string(argv[1]) == "route-explain") {
        const RunSetup setup = read_setup(parse_json_file(argv[4]));
        Board board = board_from_pcb(sexpr_loads(slurp(argv[2])), parse_json_file(argv[3]));
        keep_to_layers(board, setup);
        state_currents(board, setup.pin_current);
        state_references(board, setup.references);
            state_taps(board, setup.taps);
        const World world(board);
        return explain(world, setup, argv[5]);
    }
    if (argc >= 2 && std::string(argv[1]) == "route-power") {
        PourOptions pour_options;
        std::optional<std::string> dump_rails_file;
        bool help = false;
        std::vector<std::string> pos;
        for (int i = 2; i < argc; ++i) {
            const std::string arg = argv[i];
            if (arg == "--help" || arg == "-h") {
                help = true;
            } else if (arg == "--verify-widths") {
                verify_widths(true);
            } else if (arg == "--bare-check") {
                pour_options.bare_check_only = true;
            } else if (arg == "--stop-after-pour") {
                pour_options.stop_after_pour = true;
            } else if (arg == "--skip-route-ready") {
                pour_options.skip_route_ready = true;
            } else if (arg == "--power-seed" || arg == "--moved" || arg == "--poured" || arg == "--dump-rails") {
                if (++i >= argc) throw RouteError("route-power: missing value for " + arg);
                const std::string val = argv[i];
                if (arg == "--power-seed") {
                    pour_options.single_seed = parse_whole_u64(val, "route-power: --power-seed", true);
                } else if (arg == "--moved") {
                    for (const std::string& net : split_csv_items(val, "route-power: --moved"))
                        pour_options.force_moved.push_back(net);
                } else if (arg == "--poured") {
                    for (const std::string& net : split_csv_items(val, "route-power: --poured"))
                        pour_options.force_poured.push_back(net);
                } else {
                    dump_rails_file = val;
                }
            } else if (arg.rfind("--", 0) == 0) {
                throw RouteError("route-power: unknown option " + arg);
            } else {
                pos.push_back(arg);
            }
        }
        if (help || pos.size() != static_cast<std::size_t>(route_power_positional_args.value)) {
            std::cout << usage;
            return help ? 0 : 2;
        }
        std::size_t arg_idx = 0;
        const std::string& board_path = pos[arg_idx++];
        const std::string& project_path = pos[arg_idx++];
        const std::string& layers_csv = pos[arg_idx++];
        const std::string& rail_class = pos[arg_idx++];
        const std::string& setup_path = pos[arg_idx++];
        const std::string& seeds_str = pos[arg_idx++];
        const std::string& threads_str = pos[arg_idx++];
        const std::string& board_out_path = pos[arg_idx++];
        const std::vector<std::string> names = split_csv_items(layers_csv, "route-power: LAYER");
        const RunSetup setup = read_setup(parse_json_file(setup_path));
        const auto whole = [](const std::string& given, const char* what) {
            const std::uint64_t val = parse_whole_u64(given, ("route-power: " + std::string(what)).c_str(), false);
            if (val > std::numeric_limits<std::uint32_t>::max())
                throw RouteError(std::string("route-power: ") + what + " exceeds maximum");
            return static_cast<std::size_t>(val);
        };
        const RailPours pours = pour_rails(slurp(board_path), parse_json_file(project_path), names, rail_class, setup,
                                           whole(seeds_str, "POWER_SEEDS"), whole(threads_str, "THREADS"), pour_options);
        std::cout << pours.report;
        std::cout << "SECONDS PER POWER SEED, which vary from run to run and are kept out of the report:\n" << pours.timing;
        write_text_file(board_out_path, pours.board_text);
        std::cout << "  rail pours written into " << board_out_path << "\n";
        if (dump_rails_file) {
            std::ostringstream json;
            json << std::setprecision(std::numeric_limits<double>::max_digits10);
            json << "{\n"
                 << " \"schema\": " << json_escape(rails_schema) << ",\n"
                 << " \"power_seed\": " << pours.power_seed << ",\n"
                 << " \"ample\": " << (pours.ample ? "true" : "false") << ",\n"
                 << " \"missing_mm\": " << layout::to_mm(pours.missing) << ",\n"
                 << " \"layers\": " << json_string_array(names) << ",\n"
                 << " \"rail_class\": " << json_escape(rail_class) << ",\n"
                 << " \"tracked\": " << json_string_array(pours.tracked_rails) << ",\n"
                 << " \"moved\": " << json_string_array(pours.moved_rails) << ",\n"
                 << " \"poured\": " << json_string_array(pours.poured_rails) << ",\n"
                 << " \"off_rails\": " << json_string_array(pours.off_rails) << "\n"
                 << "}\n";
            write_text_file(*dump_rails_file, json.str());
        }
        return 0;
    }
    if (argc >= 2 && std::string(argv[1]) == "route-rails") {
        bool bare = false;
        bool no_proactive = false;
        bool help = false;
        std::vector<std::string> moved_names;
        std::optional<std::string> rails_json_file;
        std::vector<std::string> pos;
        for (int i = 2; i < argc; ++i) {
            const std::string arg = argv[i];
            if (arg == "--help" || arg == "-h") {
                help = true;
            } else if (arg == "--bare") {
                bare = true;
            } else if (arg == "--no-proactive") {
                no_proactive = true;
            } else if (arg == "--moved" || arg == "--rails-json") {
                if (++i >= argc) throw RouteError("route-rails: missing value for " + arg);
                const std::string val = argv[i];
                if (arg == "--moved") {
                    for (const std::string& net : split_csv_items(val, "route-rails: --moved"))
                        moved_names.push_back(net);
                } else {
                    rails_json_file = val;
                }
            } else if (arg.rfind("--", 0) == 0) {
                throw RouteError("route-rails: unknown option " + arg);
            } else {
                pos.push_back(arg);
            }
        }
        if (bare && no_proactive) throw RouteError("route-rails: --bare and --no-proactive cannot be used together");
        if (help || pos.size() < static_cast<std::size_t>(route_rails_min_args.value) ||
            pos.size() > static_cast<std::size_t>(route_rails_max_args.value)) {
            std::cout << usage;
            return help ? 0 : 2;
        }
        std::size_t arg_idx = 0;
        const std::string& board_path = pos[arg_idx++];
        const std::string& project_path = pos[arg_idx++];
        const std::string& setup_path = pos[arg_idx++];
        const bool has_board_out = arg_idx < pos.size();
        const std::string board_out_path = has_board_out ? pos[arg_idx] : std::string();
        const std::string board_text = slurp(board_path);
        const JsonNode project = parse_json_file(project_path);
        const RunSetup setup = read_setup(parse_json_file(setup_path));
        const Board board = loaded_board(board_text, project, setup);
        std::vector<std::string> off_names;
        if (rails_json_file) {
            const JsonNode rails_doc = parse_json_file(*rails_json_file);
            const JsonNode* off_field = object_field(rails_doc, "off_rails");
            if (!off_field || off_field->kind != JsonKind::Array)
                throw RouteError("route-rails: --rails-json file must contain an 'off_rails' array");
            for (const JsonNode& item : off_field->array_value) {
                if (item.kind != JsonKind::String || item.string_value.empty())
                    throw RouteError("route-rails: 'off_rails' entries must be non-empty net names");
                off_names.push_back(item.string_value);
            }
        }
        off_names.insert(off_names.end(), moved_names.begin(), moved_names.end());
        std::map<int, TrackedRail> off;
        for (const std::string& name : off_names) {
            int net_id = no_net;
            for (std::size_t idx = 0; idx < board.nets.size(); ++idx) {
                if (board.nets[idx].name == name) {
                    net_id = static_cast<int>(idx);
                    break;
                }
            }
            if (net_id == no_net) throw RouteError("route-rails: the board has no net named " + name);
            off.emplace(net_id, TrackedRail{});
        }
        const CheckReport bare_check = verify(board, {});
        const auto started = std::chrono::steady_clock::now();
        TrackLaying laying;
        if (bare) {
            std::set<int> leading;
            laying = laid_in_order(board_text, board, project, setup, off, leading);
        } else if (no_proactive) {
            laying = lay_tracks_with(board_text, board, project, setup, off, {});
        } else {
            laying = lay_tracks(board_text, project, setup, off);
        }
        const std::string out_board = laying.refused == no_net ? with_laid(board_text, board, laying) : board_text;
        const std::string fault = laying.refused == no_net ? own_fault(bare_check, out_board, project, setup) : std::string();
        if (has_board_out) write_text_file(board_out_path, out_board);
        const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
        const bool ok = laying.refused == no_net && fault.empty();
        if (ok) {
            std::cout << "ROUTE RAILS: OK (" << off.size() << " rail(s), " << laying.copper.size() << " rail item(s), "
                      << laying.sense.size() << " sense item(s)) in " << std::fixed << std::setprecision(1) << elapsed << " s\n";
        } else if (laying.refused != no_net) {
            std::cout << "ROUTE RAILS: REFUSED " << board.nets[static_cast<std::size_t>(laying.refused)].name
                      << ": " << laying.why << " (" << std::fixed << std::setprecision(1) << elapsed << " s)\n";
        } else {
            std::cout << "ROUTE RAILS: REFUSED own fault (" << fault << ") (" << std::fixed << std::setprecision(1) << elapsed << " s)\n";
        }
        return ok ? 0 : 1;
    }
    if (argc == 4 && std::string(argv[1]) == "route-exits") {
        const Board board = board_from_pcb(sexpr_loads(slurp(argv[2])), parse_json_file(argv[3]));
        const World world(board);
        const std::vector<ShutExit> shut = shut_exits(world);
        std::cout << "PIN EXITS: " << shut.size() << " crowded pins have their straight way out shut by a fixed item\n";
        for (const ShutExit& row : shut) std::cout << "  " << row.pin << " by " << row.blocker << "\n";
        return shut.empty() ? 0 : 1;
    }
    if (argc == 5 && std::string(argv[1]) == "route-heavy") {
        const HeavyCheck heavy = heavy_check(slurp(argv[2]), parse_json_file(argv[3]), read_setup(parse_json_file(argv[4])));
        std::cout << heavy.report;
        return 0;
    }
    if (argc >= 2 && std::string(argv[1]) == "route-ready") {
        ReadyOptions ready_options;
        std::optional<std::string> dump_shut_file;
        bool help = false;
        std::vector<std::string> pos;
        for (int i = 2; i < argc; ++i) {
            const std::string arg = argv[i];
            if (arg == "--help" || arg == "-h") {
                help = true;
            } else if (arg == "--pairs-only") {
                ready_options.pairs_only = true;
            } else if (arg == "--ways-only") {
                ready_options.ways_only = true;
            } else if (arg == "--threads" || arg == "--dump-shut" || arg == "--checkpoint-in" || arg == "--from-checkpoint") {
                if (++i >= argc) throw RouteError("route-ready: missing value for " + arg);
                const std::string val = argv[i];
                if (arg == "--threads") {
                    const std::uint64_t parsed = parse_whole_u64(val, "route-ready: --threads", false);
                    if (parsed > std::numeric_limits<std::uint32_t>::max())
                        throw RouteError("route-ready: --threads exceeds maximum");
                    ready_options.threads = static_cast<std::size_t>(parsed);
                } else if (arg == "--dump-shut") {
                    dump_shut_file = val;
                } else {
                    ready_options.checkpoint_in = val;
                }
            } else if (arg.rfind("--", 0) == 0) {
                throw RouteError("route-ready: unknown option " + arg);
            } else {
                pos.push_back(arg);
            }
        }
        if (ready_options.pairs_only && ready_options.ways_only)
            throw RouteError("route-ready: --pairs-only and --ways-only cannot be used together");
        if (help || pos.size() != static_cast<std::size_t>(route_ready_positional_args.value)) {
            std::cout << usage;
            return help ? 0 : 2;
        }
        std::size_t arg_idx = 0;
        const std::string& board_path = pos[arg_idx++];
        const std::string& project_path = pos[arg_idx++];
        const std::string& setup_path = pos[arg_idx++];
        RunSetup setup = read_setup(parse_json_file(setup_path));
        const auto started = std::chrono::steady_clock::now();
        setup.progress = [started](const std::string& line) {
            std::cerr << std::fixed << std::setprecision(1) << std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count() << " s: " << line << std::endl;
        };
        const Readiness ready = route_ready(slurp(board_path), parse_json_file(project_path), setup, ready_options);
        std::cout << ready.report;
        std::cerr << std::fixed << std::setprecision(1) << "route-ready: checked in " << std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count() << " s\n";
        if (dump_shut_file) {
            const auto shut_array = [](const std::vector<ShutPad>& pads) {
                std::ostringstream out;
                out << "[";
                for (std::size_t idx = 0; idx < pads.size(); ++idx) {
                    const ShutPad& pad = pads[idx];
                    if (idx > 0) out << ", ";
                    out << "{\"pin\": " << json_escape(pad.pin)
                        << ", \"net\": " << json_escape(pad.net)
                        << ", \"planned\": " << (pad.planned ? "true" : "false")
                        << ", \"apart\": " << (pad.apart ? "true" : "false")
                        << ", \"blockers\": " << json_string_array(pad.blockers) << "}";
                }
                out << "]";
                return out.str();
            };
            std::ostringstream json;
            json << std::setprecision(std::numeric_limits<double>::max_digits10);
            json << "{\n"
                 << " \"ready\": " << (ready.ready() ? "true" : "false") << ",\n"
                 << " \"findings\": " << ready.findings() << ",\n"
                 << " \"pairs\": " << ready.pairs << ",\n"
                 << " \"coupled\": " << ready.coupled << ",\n"
                 << " \"overuse\": " << ready.overuse << ",\n"
                 << " \"crowded\": " << json_string_array(ready.crowded) << ",\n"
                 << " \"split\": [";
            for (std::size_t idx = 0; idx < ready.split.size(); ++idx) {
                const SplitPair& sp = ready.split[idx];
                if (idx > 0) json << ", ";
                json << "{\"pair\": " << json_escape(sp.pair)
                     << ", \"part\": " << json_escape(sp.part)
                     << ", \"first_pin\": " << json_escape(sp.first_pin)
                     << ", \"second_pin\": " << json_escape(sp.second_pin)
                     << ", \"apart_mm\": " << layout::to_mm(sp.apart)
                     << ", \"same_row\": " << (sp.same_row ? "true" : "false")
                     << ", \"between\": " << sp.between
                     << ", \"hard\": " << (sp.hard() ? "true" : "false") << "}";
            }
            json << "],\n"
                 << " \"shut\": " << shut_array(ready.shut) << ",\n"
                 << " \"laned\": " << shut_array(ready.laned) << ",\n"
                 << " \"unsettled\": " << json_string_array(ready.unsettled) << "\n"
                 << "}\n";
            write_text_file(*dump_shut_file, json.str());
        }
        return ready.ready() ? 0 : 1;
    }
    if (argc >= 2 && std::string(argv[1]) == "route-dfm") {
        std::optional<std::string> project_path;
        std::optional<double> silk_clearance_mm;
        bool help = false;
        std::vector<std::string> pos;
        for (int i = 2; i < argc; ++i) {
            const std::string arg = argv[i];
            if (arg == "--help" || arg == "-h") {
                help = true;
            } else if (arg == "--project" || arg == "--silk-clearance") {
                if (++i >= argc) throw RouteError("route-dfm: missing value for " + arg);
                const std::string val = argv[i];
                if (arg == "--project") {
                    project_path = val;
                } else {
                    silk_clearance_mm = parse_nonneg_double(val, "route-dfm: --silk-clearance");
                }
            } else if (arg.rfind("--", 0) == 0) {
                throw RouteError("route-dfm: unknown option " + arg);
            } else {
                pos.push_back(arg);
            }
        }
        if (help || pos.size() != 1) {
            std::cout << usage;
            return help ? 0 : 2;
        }
        PcbDfmPolicy dfm_policy = project_path ? dfm_policy_from_project(parse_json_file(*project_path), "route-dfm") : PcbDfmPolicy{};
        if (silk_clearance_mm) dfm_policy.silk_clearance_mm = *silk_clearance_mm;
        const auto started = std::chrono::steady_clock::now();
        const PcbDfmAuditResult dfm = check_pcb_dfm(sexpr_loads(slurp(pos.front())), dfm_policy);
        const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
        std::cout << format_pcb_dfm_report(dfm);
        std::cerr << std::fixed << std::setprecision(1) << "route-dfm: checked in " << elapsed << " s\n";
        return dfm.ok ? 0 : 1;
    }
    if (argc >= 2 && std::string(argv[1]) == "route-cleanup") {
        std::string checkpoint_in;
        bool help = false;
        std::vector<std::string> pos;
        for (int i = 2; i < argc; ++i) {
            const std::string arg = argv[i];
            if (arg == "--help" || arg == "-h") {
                help = true;
            } else if (arg == "--checkpoint" || arg == "--from-checkpoint") {
                if (++i >= argc) throw RouteError("route-cleanup: missing value for " + arg);
                checkpoint_in = argv[i];
            } else if (arg.rfind("--", 0) == 0) {
                throw RouteError("route-cleanup: unknown option " + arg);
            } else {
                pos.push_back(arg);
            }
        }
        if (help || pos.size() != static_cast<std::size_t>(route_cleanup_positional_args.value)) {
            std::cout << usage;
            return help ? 0 : 2;
        }
        std::size_t arg_idx = 0;
        const std::string& board_path = pos[arg_idx++];
        const std::string& project_path = pos[arg_idx++];
        const std::string& setup_path = pos[arg_idx++];
        const std::string& board_out_path = pos[arg_idx++];
        const JsonNode project = parse_json_file(project_path);
        RunSetup setup = read_setup(parse_json_file(setup_path));
        if (!checkpoint_in.empty()) {
            const auto [ckpt_stage, ckpt_order] = peek_route_checkpoint_header(checkpoint_in);
            (void)ckpt_stage;
            if (ckpt_order > std::numeric_limits<std::size_t>::max())
                throw RouteError("route-cleanup: checkpoint order exceeds maximum");
            setup.checkpoint_in = checkpoint_in;
            setup.orders = 1;
            setup.order = static_cast<std::size_t>(ckpt_order);
        } else {
            setup.resume = true;
            setup.cleanup_only = true;
            setup.orders = 1;
        }
        const auto started = std::chrono::steady_clock::now();
        setup.progress = [started](const std::string& line) {
            std::cerr << std::fixed << std::setprecision(1) << std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count() << " s: " << line << std::endl;
        };
        const RoutedBoard routed = route_once(slurp(board_path), project, setup);
        write_text_file(board_out_path, routed.board_text);
        const PcbDfmPolicy dfm_policy = dfm_policy_from_project(project, "route-cleanup");
        const PcbDfmAuditResult dfm = check_pcb_dfm(sexpr_loads(routed.board_text), dfm_policy);
        const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
        std::cout << routed.report;
        std::cout << "  copper written into " << board_out_path << "\n";
        std::cout << format_pcb_dfm_report(dfm);
        std::cerr << std::fixed << std::setprecision(1) << "route-cleanup: finished in " << elapsed << " s\n";
        return routed.complete && dfm.ok ? 0 : 1;
    }
    if (argc < 2 || std::string(argv[1]) != "route-try") return std::nullopt;
    bool resuming = false;
    bool every_order = false;
    bool no_tidy = false;
    bool has_order = false;
    std::uint64_t forced_order = 0;
    std::optional<std::size_t> passes_override;
    std::set<std::string> only_nets;
    RouteStage stop_after = RouteStage::complete;
    std::string checkpoint_out;
    std::string checkpoint_in;
    bool reopen_negotiate = false;
    bool help = false;
    std::vector<std::string> pos;
    for (int i = 2; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--help" || arg == "-h") {
            help = true;
        } else if (arg == "--resume") {
            resuming = true;
        } else if (arg == "--verify-faults") {
            verify_faults(true);
        } else if (arg == "--every-order") {
            every_order = true;
        } else if (arg == "--no-tidy") {
            no_tidy = true;
        } else if (arg == "--reopen-negotiate") {
            reopen_negotiate = true;
        } else if (arg == "--order" || arg == "--passes" || arg == "--only" || arg == "--stop-after" ||
                   arg == "--checkpoint-out" || arg == "--from-checkpoint") {
            if (++i >= argc) throw RouteError("route-try: missing value for " + arg);
            const std::string val = argv[i];
            if (arg == "--order") {
                forced_order = parse_whole_u64(val, "route-try: --order", true);
                if (forced_order > std::numeric_limits<std::size_t>::max())
                    throw RouteError("route-try: --order exceeds maximum");
                has_order = true;
            } else if (arg == "--passes") {
                const std::uint64_t parsed = parse_whole_u64(val, "route-try: --passes", true);
                if (parsed > std::numeric_limits<std::size_t>::max())
                    throw RouteError("route-try: --passes exceeds maximum");
                passes_override = static_cast<std::size_t>(parsed);
            } else if (arg == "--only") {
                for (const std::string& net : split_csv_items(val, "route-try: --only"))
                    only_nets.insert(net);
            } else if (arg == "--stop-after") {
                const std::optional<RouteStage> stage = parse_route_stage(val);
                if (!stage) throw RouteError("route-try: unknown stage '" + val + "'");
                stop_after = *stage;
            } else if (arg == "--checkpoint-out") {
                checkpoint_out = val;
            } else {
                checkpoint_in = val;
            }
        } else if (arg.rfind("--", 0) == 0) {
            throw RouteError("route-try: unknown option " + arg);
        } else {
            pos.push_back(arg);
        }
    }
    if (help || pos.size() < static_cast<std::size_t>(route_try_min_args.value) ||
        pos.size() > static_cast<std::size_t>(route_try_max_args.value)) {
        std::cout << usage;
        return help ? 0 : 2;
    }
    if (reopen_negotiate && checkpoint_in.empty())
        throw RouteError("route-try: --reopen-negotiate requires --from-checkpoint");
    std::size_t arg_idx = 0;
    const std::string& board_path = pos[arg_idx++];
    const std::string& project_path = pos[arg_idx++];
    const std::string& setup_path = pos[arg_idx++];
    const bool has_board_out = arg_idx < pos.size();
    const std::string board_out_path = has_board_out ? pos[arg_idx] : std::string();
    RunSetup setup = read_setup(parse_json_file(setup_path));
    setup.resume = resuming;
    setup.stop_orders = !every_order;
    if (no_tidy) setup.tidy = false;
    if (passes_override) setup.passes = *passes_override;
    if (!only_nets.empty()) setup.only.insert(only_nets.begin(), only_nets.end());
    setup.stop_after = stop_after;
    setup.checkpoint_out = checkpoint_out;
    setup.checkpoint_in = checkpoint_in;
    setup.reopen_negotiate = reopen_negotiate;
    if (!setup.checkpoint_in.empty()) {
        const auto [ckpt_stage, ckpt_order] = peek_route_checkpoint_header(setup.checkpoint_in);
        (void)ckpt_stage;
        if (has_order && forced_order != ckpt_order) {
            throw RouteError("route-try: --order " + std::to_string(forced_order) +
                             " does not match checkpoint order " + std::to_string(ckpt_order));
        }
        if (ckpt_order > std::numeric_limits<std::size_t>::max())
            throw RouteError("route-try: checkpoint order exceeds maximum");
        setup.orders = 1;
        setup.order = static_cast<std::size_t>(ckpt_order);
    } else if (has_order || setup.stop_after != RouteStage::complete || !setup.checkpoint_out.empty()) {
        setup.orders = 1;
        setup.order = has_order ? static_cast<std::size_t>(forced_order) : 0;
    }
    const auto started = std::chrono::steady_clock::now();
    setup.progress = [started](const std::string& line) {
        std::cerr << std::fixed << std::setprecision(1) << std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count() << " s: " << line << std::endl;
    };
    const RoutedBoard routed = route_board(slurp(board_path), parse_json_file(project_path), setup);
    const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    std::cout << routed.report;
    if (has_board_out) {
        write_text_file(board_out_path, routed.board_text);
        std::cout << "  copper written into " << board_out_path << "\n";
    }
    if (setup.stop_after != RouteStage::complete) {
        std::cerr << std::fixed << std::setprecision(1) << "route-try: stopped after "
                  << route_stage_name(setup.stop_after) << " in " << elapsed << " s\n";
        return 0;
    }
    std::cerr << std::fixed << std::setprecision(1) << "route-try: finished in " << elapsed << " s\n";
    return routed.complete ? 0 : 1;
}

}
