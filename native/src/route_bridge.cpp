#include "schgen/route_bridge.hpp"
#include "schgen/route_ampacity.hpp"
#include "schgen/pcb_checks.hpp"

#include "schgen/route_check.hpp"
#include "schgen/route_checkpoint.hpp"
#include "schgen/route_power.hpp"
#include "schgen/route_ready.hpp"

#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <mutex>
#include <regex>
#include <set>
#include <future>
#include <sstream>
#include <tuple>

namespace schgen::route {
namespace {

constexpr NamedConstant uuid_layer_hex_digits{"uuid_layer_hex_digits", 3, "digits", "definition",
    "hexadecimal field width for the layer index in generated KiCad zone UUIDs"};
constexpr NamedConstant uuid_serial_hex_digits{"uuid_serial_hex_digits", 12, "digits", "definition",
    "hexadecimal field width for the serial suffix in generated KiCad zone UUIDs"};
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
[[maybe_unused]] constexpr std::array route_bridge_local_registry{
    uuid_layer_hex_digits, uuid_serial_hex_digits, json_control_limit, hex_nibble_shift, hex_nibble_mask,
    route_power_positional_args, route_rails_min_args, route_rails_max_args, route_ready_positional_args,
    route_try_min_args, route_try_max_args, route_cleanup_positional_args};

const char* const setup_schema = "schgen.route.setup/1";
const char* const rails_schema = "schgen.route.rails/1";
const char* const usage = "usage: schgen route-try [--resume] [--verify-faults] [--every-order] [--order N] [--passes N] [--no-tidy] [--only NET1,NET2] [--stop-after STAGE] [--checkpoint-out FILE] [--from-checkpoint FILE] BOARD PROJECT SETUP [BOARD_OUT]\n"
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
                          "       schgen route-check BOARD PROJECT SETUP\n"
                          "  judges the copper already on a routed board with the route check and routes nothing: the way to try a changed rule on boards routed before.\n"
                          "       schgen route-ready [--threads N] [--pairs-only] [--ways-only] [--checkpoint-in FILE] [--dump-shut FILE] BOARD PROJECT SETUP\n"
                          "  checks the planned, unrouted board for what would leave connections open, before it is routed: pairs split on a row of crowded pins and pads with no way out fail it,\n"
                          "  the pairs coupled by the pairs stage alone and the area the heavy-current tracks need are reported; --checkpoint-in (alias --from-checkpoint) skips pairs_only from a saved checkpoint; the last line is ROUTE READY: PASS or FAIL.\n"
                          "       schgen route-heavy BOARD PROJECT SETUP\n"
                          "  measures only that heavy-current figure (section D of route-ready) on the board, in about a second.\n"
                          "       schgen route-dfm [--project PROJECT] [--silk-clearance MM] BOARD\n"
                          "  runs the PCB DFM audit on a board file and returns zero iff it passes.\n";

std::string slurp(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw RouteError("route: cannot read " + path);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

std::string copper_text(const Board& board, const std::vector<Item>& copper, const std::map<std::string, int>& numbers, const std::string& family) {
    std::ostringstream out;
    out << std::fixed << std::setprecision(6);
    std::size_t serial = 0;
    const auto mm = [](Nm value) { return layout::to_mm(value); };
    const auto identity = [&] {
        std::ostringstream text;
        text << copper_identity << family << "-" << std::hex << std::setw(12) << std::setfill('0') << ++serial;
        return text.str();
    };
    for (const Item& item : copper) {
        const std::string& name = board.nets.at(static_cast<std::size_t>(item.net)).name;
        const auto number = numbers.find(name);
        if (number == numbers.end()) throw RouteError("route: the board file has no net named " + name);
        if (item.kind == ItemKind::via) {
            out << "\t(via\n\t\t(at " << mm(item.shape.core[0].x) << " " << mm(item.shape.core[0].y) << ")\n\t\t(size " << mm(2 * item.shape.radius) << ")\n\t\t(drill "
                << mm(item.drill) << ")\n\t\t(layers \"" << board.rules.layers[item.first].name << "\" \"" << board.rules.layers[item.last].name << "\")\n\t\t(net "
                << number->second << ")\n\t\t(uuid \"" << identity() << "\")\n\t)\n";
            continue;
        }
        const Point from = item.shape.core[0], to = item.shape.count > 1 ? item.shape.core[1] : item.shape.core[0];
        out << "\t(segment\n\t\t(start " << mm(from.x) << " " << mm(from.y) << ")\n\t\t(end " << mm(to.x) << " " << mm(to.y) << ")\n\t\t(width " << mm(2 * item.shape.radius)
            << ")\n\t\t(layer \"" << board.rules.layers[item.first].name << "\")\n\t\t(net " << number->second << ")\n\t\t(uuid \"" << identity() << "\")\n\t)\n";
    }
    return out.str();
}

std::string copper_into(const std::string& board_text, const Board& board, const std::vector<Item>& copper, const std::string& family) {
    std::map<std::string, int> numbers;
    static const std::regex net(R"rx(\n\t\(net (\d+) "([^"]*)"\))rx");
    for (std::sregex_iterator match(board_text.begin(), board_text.end(), net), last; match != last; ++match) numbers[(*match)[2].str()] = std::stoi((*match)[1].str());
    const std::size_t end = board_text.rfind(')');
    if (end == std::string::npos) throw RouteError("route: the board file is not a KiCad board");
    return board_text.substr(0, end) + copper_text(board, copper, numbers, family) + board_text.substr(end);
}

}

namespace {

std::string pour_pattern(const std::string& board_text) {
    std::string pattern;
    for (std::size_t at = board_text.find("\n\t(zone"); at != std::string::npos && pattern.empty(); at = board_text.find("\n\t(zone", at + 1)) {
        const std::size_t outline = board_text.find("\n\t\t(polygon", at), next = board_text.find("\n\t(zone", at + 1);
        if (outline == std::string::npos || (next != std::string::npos && outline > next)) continue;
        const std::string head = board_text.substr(at, outline - at);
        if (head.find("(keepout") == std::string::npos && head.find("(net_name") != std::string::npos && head.find("(connect_pads") != std::string::npos) pattern = head;
    }
    if (pattern.empty()) throw RouteError("route: the board has no pour to take the settings of the rail pours from");
    return pattern;
}

PlanRules pour_rules(const std::string& board_text, bool pad_vias) {
    const std::string pattern = pour_pattern(board_text);
    std::smatch gap, thinnest;
    static const std::regex spaced(R"rx(\(connect_pads[^()]*\(clearance ([0-9.]+)\))rx"), least(R"rx(\(min_thickness ([0-9.]+)\))rx");
    const bool spaced_found = std::regex_search(pattern, gap, spaced), least_found = std::regex_search(pattern, thinnest, least);
    return {spaced_found ? layout::to_nm(std::stod(gap[1].str())) : 0, least_found ? layout::to_nm(std::stod(thinnest[1].str())) : 0, pad_vias};
}

}

std::string with_regions(const std::string& board_text, const Board& board, const PowerPlan& plan) {
    std::map<std::string, int> numbers;
    static const std::regex net(R"rx(\n\t\(net (\d+) "([^"]*)"\))rx");
    for (std::sregex_iterator match(board_text.begin(), board_text.end(), net), last; match != last; ++match) numbers[(*match)[2].str()] = std::stoi((*match)[1].str());
    const std::string pattern = plan.regions.empty() ? std::string() : pour_pattern(board_text);
    std::ostringstream out;
    out << std::fixed << std::setprecision(6);
    std::size_t serial = 0;
    const auto next_uuid = [&] {
        std::ostringstream identity;
        identity << copper_identity << "9" << std::hex << std::setw(static_cast<int>(uuid_layer_hex_digits.value)) << std::setfill('0') << plan.layer << "-"
                 << std::setw(static_cast<int>(uuid_serial_hex_digits.value)) << ++serial;
        return identity.str();
    };
    for (const Region& region : plan.regions) {
        const std::string& name = board.nets.at(static_cast<std::size_t>(region.net)).name;
        const auto number = numbers.find(name);
        if (number == numbers.end()) throw RouteError("route: the board file has no net named " + name);
        std::string head = pattern;
        head = std::regex_replace(head, std::regex(R"rx(\(net \d+\))rx"), "(net " + std::to_string(number->second) + ")");
        head = std::regex_replace(head, std::regex(R"rx(\(net_name "[^"]*"\))rx"), "(net_name \"" + name + "\")");
        head = std::regex_replace(head, std::regex(R"rx(\(layer "[^"]*"\))rx"), "(layer \"" + board.rules.layers[plan.layer].name + "\")");
        head = std::regex_replace(head, std::regex(R"rx(\(uuid "[^"]*"\))rx"), "(uuid \"" + next_uuid() + "\")");
        head = std::regex_replace(head, std::regex(R"rx(\n\t\t\(name "[^"]*"\))rx"), "");
        head = std::regex_replace(head, std::regex(R"rx(\n\t\t\(priority \d+\))rx"), "");
        head = std::regex_replace(head, std::regex(R"rx(\(connect_pads(?:\s+(?:yes|no|thru_hole_only))?)rx"), "(connect_pads yes");
        const std::size_t after = head.find("\n\t\t(connect_pads");
        head.insert(after, "\n\t\t(priority " + std::to_string(region.priority) + ")");
        out << head << "\n\t\t(polygon\n\t\t\t(pts";
        for (const Point& corner : region.outline) out << "\n\t\t\t\t(xy " << layout::to_mm(corner.x) << " " << layout::to_mm(corner.y) << ")";
        out << "\n\t\t\t)\n\t\t)\n\t)";
    }
    for (const Box& v : plan.voids) {
        if (v.x1 <= v.x0 || v.y1 <= v.y0) continue;
        out << "\n\t(zone"
            << "\n\t\t(net 0)"
            << "\n\t\t(net_name \"\")"
            << "\n\t\t(layer \"" << board.rules.layers[plan.layer].name << "\")"
            << "\n\t\t(uuid \"" << next_uuid() << "\")"
            << "\n\t\t(name \"sense_void\")"
            << "\n\t\t(keepout"
            << "\n\t\t\t(tracks allowed)"
            << "\n\t\t\t(vias allowed)"
            << "\n\t\t\t(pads allowed)"
            << "\n\t\t\t(copperpour not_allowed)"
            << "\n\t\t\t(footprints allowed)"
            << "\n\t\t)"
            << "\n\t\t(polygon\n\t\t\t(pts"
            << "\n\t\t\t\t(xy " << layout::to_mm(v.x0) << " " << layout::to_mm(v.y0) << ")"
            << "\n\t\t\t\t(xy " << layout::to_mm(v.x1) << " " << layout::to_mm(v.y0) << ")"
            << "\n\t\t\t\t(xy " << layout::to_mm(v.x1) << " " << layout::to_mm(v.y1) << ")"
            << "\n\t\t\t\t(xy " << layout::to_mm(v.x0) << " " << layout::to_mm(v.y1) << ")"
            << "\n\t\t\t)\n\t\t)\n\t)";
    }
    const std::size_t end = board_text.rfind(')');
    if (end == std::string::npos) throw RouteError("route: the board file is not a KiCad board");
    std::string text = board_text.substr(0, end);
    while (!text.empty() && text.back() == '\n') text.pop_back();
    return text + out.str() + "\n" + board_text.substr(end);
}

namespace {

struct LaidPower {
    std::vector<PowerPlan> plans;
    std::vector<Item> stitches = {};
    std::vector<PinDrop> extra_drops = {};
    std::string moves;
    std::string splits;
};

struct TrackedRail {
    std::string pin;
    double amps = 0;
    Nm pour = 0, track = 0;
};

Nm outer_track(const Board& board, int net, double amps) {
    const std::size_t last = board.rules.layers.size() - 1;
    Nm track = std::numeric_limits<Nm>::max();
    for (const std::size_t layer : {std::size_t{0}, last}) track = std::min(track, width_for(amps, board.rules.layers[layer].copper, false));
    return std::max(track, board.rules.classes[board.nets[static_cast<std::size_t>(net)].net_class].track);
}

struct MovedRail {
    TrackedRail rail;
    std::size_t layer = 0, sweep = 0;
    Nm room = 0;
};

std::map<int, TrackedRail> heaviest_rail_currents(const Board& board, const std::string& rail_class) {
    std::map<int, std::map<std::string, double>> stated_pins;
    for (const Item& item : board.fixed) {
        if (item.kind != ItemKind::pad || item.net == no_net || board.rules.classes[board.nets[static_cast<std::size_t>(item.net)].net_class].name != rail_class || board.taps.count(item.owner) != 0) continue;
        const auto stated = board.pin_current.find(item.owner);
        if (stated != board.pin_current.end()) stated_pins[item.net][item.owner] = stated->second;
    }
    std::map<int, TrackedRail> heaviest;
    for (const auto& [net, pins] : stated_pins) {
        double fed = 0, drawn = 0;
        for (const auto& [pin, amps] : pins) (amps > 0 ? fed : drawn) += std::abs(amps);
        heaviest[net] = {fed >= drawn ? "the pins that feed it" : "the pins that draw from it", std::max(fed, drawn), 0, 0};
    }
    return heaviest;
}

std::optional<std::pair<int, MovedRail>> moved_to_tracks(const Board& board, const std::string& rail_class, const std::vector<PowerPlan>& plans, std::size_t sweep, const std::set<int>& poured) {
    const std::map<int, TrackedRail> heaviest = heaviest_rail_currents(board, rail_class);
    std::optional<std::pair<int, MovedRail>> moved;
    for (const PowerPlan& plan : plans)
        for (const RailReport& rail : plan.rails) {
            if (rail.needed <= rail.corridor || poured.count(rail.net) != 0) continue;
            const auto found = heaviest.find(rail.net);
            if (found == heaviest.end()) continue;
            TrackedRail sized = found->second;
            sized.pour = rail.needed;
            sized.track = outer_track(board, rail.net, sized.amps);
            if ((rail.corridor > 0 && sized.track >= sized.pour) || (moved && moved->second.rail.pour - moved->second.room >= rail.needed - rail.corridor)) continue;
            moved = std::make_pair(rail.net, MovedRail{sized, plan.layer, sweep, rail.corridor});
        }
    if (moved) return moved;
    const PowerPlan* tight_plan = nullptr;
    const RailReport* tight_rail = nullptr;
    for (const PowerPlan& plan : plans)
        for (const RailReport& rail : plan.rails) {
            if (rail.needed <= rail.corridor || poured.count(rail.net) == 0) continue;
            if (!tight_rail || rail.needed - rail.corridor > tight_rail->needed - tight_rail->corridor) {
                tight_plan = &plan;
                tight_rail = &rail;
            }
        }
    if (!tight_plan || !tight_rail) return moved;
    const auto pin_box = [&](int net) -> std::optional<Box> {
        std::optional<Box> box;
        for (const Item& item : board.fixed) {
            if (item.kind != ItemKind::pad || item.net != net || board.taps.count(item.owner) != 0) continue;
            const Box bound = item.shape.bound();
            box = box ? layout::united(*box, bound) : bound;
        }
        return box;
    };
    const std::optional<Box> tight_box = pin_box(tight_rail->net);
    if (!tight_box) return moved;
    const std::size_t last = board.rules.layers.size() - 1;
    const bool inner = tight_plan->layer > 0 && tight_plan->layer < last;
    const Nm layer_copper = board.rules.layers[tight_plan->layer].copper;
    const Nm tight_gap = std::max<Nm>(0, tight_rail->needed - tight_rail->corridor);
    bool best_fewer = false;
    bool best_touches_pinch = false;
    bool best_sufficient = false;
    Nm best_track_w = 0;
    Nm best_savings = 0;
    double best_near_pinch = 0.0;
    std::size_t best_pins = 0;
    for (const RailReport& donor : tight_plan->rails) {
        if (donor.net == tight_rail->net || poured.count(donor.net) != 0) continue;
        const auto found = heaviest.find(donor.net);
        if (found == heaviest.end()) continue;
        const Nm pour_w = donor.needed > 0 ? donor.needed : width_for(found->second.amps, layer_copper, inner);
        const Nm track_w = outer_track(board, donor.net, found->second.amps);
        if (track_w >= pour_w) continue;
        const std::optional<Box> donor_box = pin_box(donor.net);
        if (!donor_box) continue;
        if (donor_box->x0 > tight_box->x1 || tight_box->x0 > donor_box->x1 || donor_box->y0 > tight_box->y1 || tight_box->y0 > donor_box->y1) continue;
        double near_pinch = std::numeric_limits<double>::infinity();
        bool has_region_pts = false;
        for (const Region& region : tight_plan->regions) {
            if (region.net != donor.net) continue;
            for (const Point& pt : region.outline) {
                has_region_pts = true;
                near_pinch = std::min(near_pinch, length_of(pt, tight_rail->weakest));
            }
        }
        if (!has_region_pts) {
            const double dx = static_cast<double>(std::max<Nm>({0, donor_box->x0 - tight_rail->weakest.x, tight_rail->weakest.x - donor_box->x1}));
            const double dy = static_cast<double>(std::max<Nm>({0, donor_box->y0 - tight_rail->weakest.y, tight_rail->weakest.y - donor_box->y1}));
            near_pinch = std::sqrt(dx * dx + dy * dy);
        }
        const bool touches_pinch = near_pinch <= static_cast<double>(tight_rail->needed);
        const bool sufficient = pour_w >= tight_gap;
        const bool fewer = donor.pins < tight_rail->pins;
        const Nm savings = pour_w - track_w;
        bool better = !moved;
        if (!better) {
            if (fewer != best_fewer) better = fewer;
            else if (touches_pinch != best_touches_pinch) better = touches_pinch;
            else if (sufficient != best_sufficient) better = sufficient;
            else if (sufficient) {
                if (track_w != best_track_w) better = track_w < best_track_w;
                else if (near_pinch != best_near_pinch) better = near_pinch < best_near_pinch;
                else better = donor.pins < best_pins;
            } else {
                if (savings != best_savings) better = savings > best_savings;
                else if (near_pinch != best_near_pinch) better = near_pinch < best_near_pinch;
                else better = donor.pins < best_pins;
            }
        }
        if (!better) continue;
        best_fewer = fewer;
        best_touches_pinch = touches_pinch;
        best_sufficient = sufficient;
        best_track_w = track_w;
        best_savings = savings;
        best_near_pinch = near_pinch;
        best_pins = donor.pins;
        TrackedRail sized = found->second;
        sized.pin += " (moved to free inner-plane space for " + board.nets[static_cast<std::size_t>(tight_rail->net)].name + ")";
        sized.pour = pour_w;
        sized.track = track_w;
        const Nm room = donor.needed > 0 ? donor.corridor : pour_w;
        moved = std::make_pair(donor.net, MovedRail{sized, tight_plan->layer, sweep, room});
    }
    return moved;
}

std::optional<std::pair<int, MovedRail>> move_sensed_pour_to_tracks(const Board& board, const std::string& rail_class, const std::vector<PowerPlan>& plans, std::size_t sweep, int culprit) {
    const std::map<int, TrackedRail> heaviest = heaviest_rail_currents(board, rail_class);
    const auto found = heaviest.find(culprit);
    if (found == heaviest.end()) return std::nullopt;
    const std::size_t last = board.rules.layers.size() - 1;
    for (const PowerPlan& plan : plans) {
        for (const RailReport& rail : plan.rails) {
            if (rail.net != culprit) continue;
            const bool inner = plan.layer > 0 && plan.layer < last;
            const Nm pour_w = rail.needed > 0 ? rail.needed : width_for(found->second.amps, board.rules.layers[plan.layer].copper, inner);
            const Nm track_w = outer_track(board, culprit, found->second.amps);
            if (track_w >= pour_w) return std::nullopt;
            TrackedRail sized = found->second;
            sized.pin += " (moved because its sense track was blocked on the pour)";
            sized.pour = pour_w;
            sized.track = track_w;
            const Nm room = rail.needed > 0 ? rail.corridor : pour_w;
            return std::make_pair(culprit, MovedRail{sized, plan.layer, sweep, room});
        }
    }
    return std::nullopt;
}

std::map<int, TrackedRail> left_to_tracks(const Board& board, const std::string& rail_class, const std::vector<std::size_t>& layers) {
    std::map<int, std::set<std::string>> drawing;
    for (const Item& item : board.fixed) {
        if (item.kind != ItemKind::pad || item.net == no_net || board.rules.classes[board.nets[static_cast<std::size_t>(item.net)].net_class].name != rail_class || board.taps.count(item.owner) != 0) continue;
        const auto stated = board.pin_current.find(item.owner);
        if (stated != board.pin_current.end() && stated->second < 0) drawing[item.net].insert(item.owner);
    }
    const std::size_t last = board.rules.layers.size() - 1;
    std::map<int, TrackedRail> tracked;
    for (const auto& [net, pins] : drawing) {
        if (pins.size() != 1) continue;
        TrackedRail rail{*pins.begin(), std::abs(board.pin_current.at(*pins.begin())), std::numeric_limits<Nm>::max(), std::numeric_limits<Nm>::max()};
        for (const std::size_t layer : layers) rail.pour = std::min(rail.pour, width_for(rail.amps, board.rules.layers[layer].copper, layer > 0 && layer < last));
        rail.track = outer_track(board, net, rail.amps);
        if (rail.pour > rail.track) tracked.emplace(net, rail);
    }
    return tracked;
}

std::map<int, Box> rail_pins(const Board& board, const std::string& rail_class, const std::map<int, TrackedRail>& tracked) {
    std::map<int, Box> pins;
    std::map<int, std::size_t> counts;
    std::map<int, std::size_t> drawing_pads;
    std::map<int, std::pair<double, double>> flows;
    std::map<std::string, std::size_t> named_pads;
    for (const Item& item : board.fixed)
        if (item.kind == ItemKind::pad) ++named_pads[item.owner];
    for (const Item& item : board.fixed) {
        if (item.kind != ItemKind::pad || item.net == no_net || board.rules.classes[board.nets[static_cast<std::size_t>(item.net)].net_class].name != rail_class) continue;
        if (tracked.count(item.net) != 0) continue;
        if (std::any_of(board.rules.layers.begin(), board.rules.layers.end(), [&](const Layer& plane) { return plane.carries(item.net); })) continue;
        const auto found = pins.find(item.net);
        pins[item.net] = found == pins.end() ? item.shape.bound() : layout::united(found->second, item.shape.bound());
        ++counts[item.net];
        const auto stated = board.pin_current.find(item.owner);
        if (stated != board.pin_current.end() && named_pads[item.owner] > 0) {
            const double share = stated->second / static_cast<double>(named_pads[item.owner]);
            if (share > 0) flows[item.net].first += share;
            else {
                flows[item.net].second += std::abs(share);
                if (share < 0 && board.taps.count(item.owner) == 0) ++drawing_pads[item.net];
            }
        }
    }
    if (pins.size() > static_cast<std::size_t>(constants::plane_rail_cap.value)) {
        std::map<int, Box> bulk;
        for (const auto& [net, box] : pins) {
            const auto flow = flows.find(net);
            const double amps = flow == flows.end() ? 0.0 : std::max(flow->second.first, flow->second.second);
            if (amps >= constants::plane_min_amps.value || counts[net] >= static_cast<std::size_t>(constants::plane_min_pins.value) ||
                (amps >= constants::plane_dist_amps.value && counts[net] >= static_cast<std::size_t>(constants::plane_dist_pins.value) &&
                 drawing_pads[net] >= static_cast<std::size_t>(constants::plane_dist_sinks.value)))
                bulk.emplace(net, box);
        }
        if (!bulk.empty()) return bulk;
    }
    return pins;
}

struct DropKey {
    int net = no_net;
    std::string pin;
    std::size_t face = 0;
    std::size_t pad_face = 0;
    Nm from_x = 0, from_y = 0, width = 0, pad_stub_width = 0;
    std::vector<std::pair<Nm, Nm>> vias;
    std::vector<std::pair<Nm, Nm>> path;
    std::vector<Nm> widths;
    std::vector<std::pair<std::pair<Nm, Nm>, std::pair<Nm, Nm>>> pad_stubs;
    bool operator<(const DropKey& other) const {
        return std::tie(net, pin, face, pad_face, from_x, from_y, width, pad_stub_width, vias, path, widths, pad_stubs) <
               std::tie(other.net, other.pin, other.face, other.pad_face, other.from_x, other.from_y, other.width, other.pad_stub_width, other.vias, other.path, other.widths, other.pad_stubs);
    }
};

struct PlanMemoKey {
    std::uint64_t seed = 0;
    double press = 0.0;
    double pinch = 0.0;
    bool settle_laid = false;
    std::size_t layer = 0;
    std::vector<int> rails;
    std::map<int, double> shares;
    bool relief = false;
    std::vector<DropKey> beside_drops;
    bool operator<(const PlanMemoKey& other) const {
        return std::tie(seed, press, pinch, settle_laid, layer, rails, shares, relief, beside_drops) <
               std::tie(other.seed, other.press, other.pinch, other.settle_laid, other.layer, other.rails, other.shares, other.relief, other.beside_drops);
    }
};

struct SharedPlanMemo {
    std::mutex mutex;
    std::map<PlanMemoKey, PowerPlan> entries;
};

LaidPower lay_power(const Board& board, const World& world, const PowerSite& site, const std::vector<std::size_t>& layers, const std::vector<std::string>& layer_names, const std::string& rail_class,
                    const PowerVariant& variant, const PlanRules& rules, const std::map<int, TrackedRail>& tracked, std::size_t workers, SharedPlanMemo* shared_memo = nullptr) {
    const std::size_t shares = layers.size();
    const std::map<int, Box> pins = rail_pins(board, rail_class, tracked);
    const auto span = [&](int rail) { return (pins.at(rail).x1 - pins.at(rail).x0) + (pins.at(rail).y1 - pins.at(rail).y0); };
    const auto overlap = [&](int first, int second) {
        const Box& own = pins.at(first);
        const Box& box = pins.at(second);
        const Nm wide = std::min(own.x1, box.x1) - std::max(own.x0, box.x0), tall = std::min(own.y1, box.y1) - std::max(own.y0, box.y0);
        return wide > 0 && tall > 0 ? static_cast<double>(wide) * static_cast<double>(tall) : 0.0;
    };
    std::vector<int> widest;
    for (const auto& entry : pins) widest.push_back(entry.first);
    std::stable_sort(widest.begin(), widest.end(), [&](int a, int b) { return span(a) > span(b); });
    seed_shuffle(widest, variant.seed, constants::axis_offer.value, 0);
    std::map<int, std::size_t> given;
    std::vector<double> held(shares, 0);
    for (const int rail : widest) {
        const Box& own = pins.at(rail);
        std::vector<double> shared(shares, 0);
        for (const auto& other : given) shared[other.second] += overlap(rail, other.first);
        std::size_t best = 0;
        for (std::size_t other = 1; other < shares; ++other)
            if (shared[other] < shared[best] || (shared[other] == shared[best] && held[other] < held[best])) best = other;
        given[rail] = best;
        held[best] += static_cast<double>(own.x1 - own.x0) * static_cast<double>(own.y1 - own.y0);
    }
    SharedPlanMemo local_memo;
    SharedPlanMemo& memo = shared_memo != nullptr ? *shared_memo : local_memo;
    const bool lock_memo = shared_memo != nullptr || workers > 1;
    const auto memo_plan_power = [&](std::size_t share_layer, const std::vector<int>& rails, const std::map<int, double>& layer_shares, bool with_relief,
                                     const std::vector<const PowerPlan*>& beside_plans) -> PowerPlan {
        PlanMemoKey key{variant.seed, variant.press, variant.pinch, variant.settle_laid, share_layer, rails, layer_shares, with_relief, {}};
        for (const PowerPlan* other_plan : beside_plans) {
            for (const PinDrop& drop : other_plan->drops) {
                DropKey dk{drop.net, drop.pin, drop.face, drop.pad_face, drop.from.x, drop.from.y, drop.width, drop.pad_stub_width, {}, {}, drop.widths, {}};
                dk.vias.reserve(drop.vias.size());
                for (const Point pt : drop.vias) dk.vias.emplace_back(pt.x, pt.y);
                dk.path.reserve(drop.path.size());
                for (const Point pt : drop.path) dk.path.emplace_back(pt.x, pt.y);
                dk.pad_stubs.reserve(drop.pad_stubs.size());
                for (const auto& stub : drop.pad_stubs) dk.pad_stubs.push_back({{stub.first.x, stub.first.y}, {stub.second.x, stub.second.y}});
                key.beside_drops.push_back(std::move(dk));
            }
        }
        std::sort(key.beside_drops.begin(), key.beside_drops.end());
        if (lock_memo) {
            std::lock_guard<std::mutex> lock(memo.mutex);
            const auto cached = memo.entries.find(key);
            if (cached != memo.entries.end()) return cached->second;
        } else {
            const auto cached = memo.entries.find(key);
            if (cached != memo.entries.end()) return cached->second;
        }
        PowerSite own_site = site;
        for (const PowerPlan* other_plan : beside_plans) {
            for (const PinDrop& drop : other_plan->drops) own_site.dropped_pins[drop.pin] = drop.vias;
            for (Item& item : drop_items(board, other_plan->drops)) own_site.held.push_back(std::move(item));
        }
        PowerVariant tuned = variant;
        tuned.relief = with_relief;
        PowerPlan computed = plan_power(world, own_site, share_layer, rails, static_cast<Nm>(constants::power_cell.value), tuned, rules, layer_shares);
        if (lock_memo) {
            std::lock_guard<std::mutex> lock(memo.mutex);
            return memo.entries.emplace(std::move(key), std::move(computed)).first->second;
        }
        return memo.entries.emplace(std::move(key), std::move(computed)).first->second;
    };
    const auto planned = [&](const std::map<int, std::size_t>& shared, std::size_t share, const std::vector<PowerPlan>& beside, bool with_relief) {
        std::vector<int> rails;
        for (const auto& entry : shared)
            if (entry.second == share) rails.push_back(entry.first);
        std::stable_sort(rails.begin(), rails.end(), [&](int a, int b) { return span(a) < span(b); });
        std::vector<const PowerPlan*> beside_plans;
        for (std::size_t other = 0; other < beside.size(); ++other)
            if (other != share) beside_plans.push_back(&beside[other]);
        return memo_plan_power(layers[share], rails, {}, with_relief, beside_plans);
    };
    const auto lacking = [](const std::vector<PowerPlan>& plans) {
        Nm sum = 0;
        for (const PowerPlan& plan : plans) sum += missing_copper(plan);
        return sum;
    };
    const auto seated = [](const std::vector<PowerPlan>& plans) {
        std::size_t sum = 0;
        for (const PowerPlan& plan : plans)
            for (const RailReport& rail : plan.rails) sum += rail.joined;
        return sum;
    };
    LaidPower out;
    std::vector<PowerPlan>& plans = out.plans;
    const bool trial_relief = variant.relief && (shares == 1 || pins.size() <= static_cast<std::size_t>(constants::plane_rail_cap.value));
    for (std::size_t share = 0; share < shares; ++share) plans.push_back(planned(given, share, plans, trial_relief));
    for (std::size_t round = 0; shares > 1 && round < static_cast<std::size_t>(constants::share_rounds.value); ++round) {
        int tight = no_net;
        Nm worst = 0;
        std::size_t from = 0;
        for (std::size_t share = 0; share < shares; ++share)
            for (const RailReport& rail : plans[share].rails)
                if (rail.needed - rail.corridor > worst) {
                    worst = rail.needed - rail.corridor;
                    tight = rail.net;
                    from = share;
                }
        if (tight == no_net) break;
        std::vector<int> movers{tight};
        for (const auto& entry : given)
            if (entry.first != tight && entry.second == from && overlap(tight, entry.first) > 0) movers.push_back(entry.first);
        seed_shuffle(movers, variant.seed, constants::axis_offer.value, 2 * round + 1);
        std::vector<std::size_t> targets;
        for (std::size_t to = 0; to < shares; ++to)
            if (to != from) targets.push_back(to);
        seed_shuffle(targets, variant.seed, constants::axis_offer.value, 2 * round + 2);
        const Nm before = lacking(plans);
        const std::size_t held_before = seated(plans);
        std::optional<std::pair<int, std::size_t>> pick;
        std::vector<PowerPlan> best;
        std::vector<std::pair<int, std::size_t>> pairs;
        for (const int mover : movers)
            for (const std::size_t to : targets) pairs.emplace_back(mover, to);
        const std::size_t batch = std::max<std::size_t>(1, workers);
        for (std::size_t offset = 0; offset < pairs.size(); offset += batch) {
            const std::size_t end = std::min(pairs.size(), offset + batch);
            const auto run_pair = [&](std::size_t index) {
                std::map<int, std::size_t> tried = given;
                tried[pairs[index].first] = pairs[index].second;
                std::vector<PowerPlan> trial = plans;
                trial[from] = planned(tried, from, trial, trial_relief);
                trial[pairs[index].second] = planned(tried, pairs[index].second, trial, trial_relief);
                return trial;
            };
            std::vector<std::vector<PowerPlan>> trials;
            if (end - offset <= 1) {
                trials.push_back(run_pair(offset));
            } else {
                std::vector<std::future<std::vector<PowerPlan>>> running;
                running.reserve(end - offset);
                for (std::size_t index = offset; index < end; ++index) running.push_back(std::async(std::launch::async, run_pair, index));
                for (auto& task : running) trials.push_back(task.get());
            }
            for (std::size_t index = offset; index < end; ++index) {
                std::vector<PowerPlan>& trial = trials[index - offset];
                if (seated(trial) < held_before || lacking(trial) >= (pick ? lacking(best) : before)) continue;
                pick = pairs[index];
                best = std::move(trial);
            }
        }
        if (!pick) break;
        out.moves += "  " + board.nets[static_cast<std::size_t>(pick->first)].name + " moved from " + layer_names[from] + " to " + layer_names[pick->second] + " because " +
                     board.nets[static_cast<std::size_t>(tight)].name + " was too narrow on " + layer_names[from] + ": copper short by " + std::to_string(layout::to_mm(before)) +
                     " mm in all before, " + std::to_string(layout::to_mm(lacking(best))) + " mm after, with no fewer pins over their copper\n";
        given[pick->first] = pick->second;
        plans = std::move(best);
    }
    std::map<int, std::vector<std::size_t>> assigned;
    for (const auto& [net, share] : given) assigned[net] = {share};
    std::map<std::pair<int, std::size_t>, double> rail_shares;
    const auto planned_multi = [&](const std::map<int, std::vector<std::size_t>>& mapping, std::size_t share, const std::vector<PowerPlan>& beside, bool with_relief,
                                   const std::map<std::pair<int, std::size_t>, double>& share_table) {
        std::vector<int> rails;
        for (const auto& [net, assigned_shares] : mapping)
            if (std::find(assigned_shares.begin(), assigned_shares.end(), share) != assigned_shares.end()) rails.push_back(net);
        std::stable_sort(rails.begin(), rails.end(), [&](int a, int b) { return span(a) < span(b); });
        std::vector<const PowerPlan*> beside_plans;
        for (std::size_t other = 0; other < beside.size(); ++other)
            if (other != share) beside_plans.push_back(&beside[other]);
        std::map<int, double> layer_shares;
        for (const int net : rails) {
            const auto found = share_table.find({net, layers[share]});
            if (found != share_table.end()) layer_shares[net] = found->second;
        }
        return memo_plan_power(layers[share], rails, layer_shares, with_relief, beside_plans);
    };
    const auto seated_nets = [](const std::vector<PowerPlan>& current_plans) {
        std::map<int, std::size_t> best_joined;
        for (const PowerPlan& plan : current_plans)
            for (const RailReport& rail : plan.rails) best_joined[rail.net] = std::max(best_joined[rail.net], rail.joined);
        std::size_t sum = 0;
        for (const auto& [net, count] : best_joined) sum += count;
        return sum;
    };
    const auto split_layers_of = [&](const std::map<int, std::vector<std::size_t>>& mapping) {
        std::map<int, std::vector<std::size_t>> result;
        for (const auto& [net, assigned_shares] : mapping)
            if (assigned_shares.size() >= 2) {
                std::vector<std::size_t> board_layers;
                board_layers.reserve(assigned_shares.size());
                for (const std::size_t share : assigned_shares) board_layers.push_back(layers[share]);
                result.emplace(net, std::move(board_layers));
            }
        return result;
    };
    const auto primary_share_of = [&](int net, const std::map<int, std::vector<std::size_t>>& mapping, const std::map<std::pair<int, std::size_t>, double>& share_table) {
        const std::vector<std::size_t>& list = mapping.at(net);
        std::size_t best_share = list.front();
        double best_ratio = 0.0;
        bool has_best = false;
        for (const std::size_t share : list) {
            const auto found = share_table.find({net, layers[share]});
            const double ratio = found != share_table.end() ? found->second : 1.0 / static_cast<double>(list.size());
            if (!has_best || ratio > best_ratio) {
                best_ratio = ratio;
                best_share = share;
                has_best = true;
            }
        }
        return best_share;
    };
    const auto apply_stack_findings = [&](std::vector<PowerPlan>& target_plans, const std::map<int, std::vector<std::size_t>>& mapping,
                                          const std::map<std::pair<int, std::size_t>, double>& share_table, const std::map<int, std::vector<std::size_t>>& splits,
                                          const SplitStitch& stitch) {
        for (const auto& [net, board_layers] : splits)
            for (PowerPlan& plan : target_plans)
                for (RailReport& report : plan.rails)
                    if (report.net == net) {
                        report.needed = 0;
                        report.corridor = 0;
                        report.findings.clear();
                    }
        for (const PourFinding& finding : stitch.findings) {
            if (splits.count(finding.net) == 0) continue;
            const std::size_t primary_share = primary_share_of(finding.net, mapping, share_table);
            const std::size_t primary_layer = layers[primary_share];
            for (RailReport& report : target_plans[primary_share].rails) {
                if (report.net != finding.net) continue;
                report.findings.push_back(finding.text);
                const bool is_inner = primary_layer > 0 && primary_layer + 1 < board.rules.layers.size();
                const Nm full_needs = board.rules.layers[primary_layer].copper > 0 ? width_for(finding.amps, board.rules.layers[primary_layer].copper, is_inner) : 0;
                const Nm needs = finding.measured ? finding.needs : std::max<Nm>(1, full_needs);
                const Nm has = finding.measured ? finding.has : 0;
                if (needs - has > report.needed - report.corridor) {
                    report.needed = needs;
                    report.corridor = has;
                    if (!finding.neck.empty()) {
                        Nm sum_x = 0, sum_y = 0;
                        for (const Point pt : finding.neck) {
                            sum_x += pt.x;
                            sum_y += pt.y;
                        }
                        report.weakest = {sum_x / static_cast<Nm>(finding.neck.size()), sum_y / static_cast<Nm>(finding.neck.size())};
                    }
                }
                break;
            }
        }
    };
    const auto replan_shares = [&](std::vector<PowerPlan>& target_plans, const std::vector<std::size_t>& affected, const std::map<int, std::vector<std::size_t>>& mapping,
                                   const std::map<std::pair<int, std::size_t>, double>& share_table, int focus_net, bool with_relief) {
        std::vector<std::size_t> ordered = affected;
        std::stable_sort(ordered.begin(), ordered.end(), [&](std::size_t a, std::size_t b) {
            const auto fa = share_table.find({focus_net, layers[a]});
            const auto fb = share_table.find({focus_net, layers[b]});
            const double ra = fa != share_table.end() ? fa->second : 0.0;
            const double rb = fb != share_table.end() ? fb->second : 0.0;
            return ra > rb;
        });
        for (const std::size_t share : ordered) target_plans[share] = planned_multi(mapping, share, target_plans, with_relief, share_table);
    };
    bool stitch_fresh = false;
    if (shares >= 2 && lacking(plans) > 0) {
        std::set<int> tried_split;
        for (;;) {
            int tight = no_net;
            Nm worst_gap = 0;
            Nm worst_needed = 0;
            std::size_t from_share = 0;
            for (std::size_t share = 0; share < shares; ++share)
                for (const RailReport& rail : plans[share].rails) {
                    if (tried_split.count(rail.net) != 0 || assigned[rail.net].size() >= shares) continue;
                    const Nm gap = rail.needed - rail.corridor;
                    if (gap > worst_gap) {
                        worst_gap = gap;
                        worst_needed = rail.needed;
                        tight = rail.net;
                        from_share = share;
                    }
                }
            if (tight == no_net) break;
            tried_split.insert(tight);
            bool solo_impossible = plans[from_share].rails.size() <= 1;
            if (!solo_impossible && worst_needed < static_cast<Nm>(constants::split_min_width.value)) {
                const PowerPlan solo = memo_plan_power(layers[from_share], {tight}, {}, false, {});
                solo_impossible = !solo.ample();
            }
            if (!solo_impossible && worst_needed < static_cast<Nm>(constants::split_min_width.value)) continue;
            const Nm before = lacking(plans);
            const std::size_t held_before = seated_nets(plans);
            std::optional<std::size_t> pick_to;
            std::vector<PowerPlan> best_plans;
            std::map<int, std::vector<std::size_t>> best_assigned;
            std::map<std::pair<int, std::size_t>, double> best_shares;
            SplitStitch best_stitch;
            for (std::size_t to = 0; to < shares; ++to) {
                if (std::find(assigned[tight].begin(), assigned[tight].end(), to) != assigned[tight].end()) continue;
                std::map<int, std::vector<std::size_t>> trial_assigned = assigned;
                trial_assigned[tight].push_back(to);
                std::map<std::pair<int, std::size_t>, double> trial_shares = rail_shares;
                double total_copper = 0.0;
                for (const std::size_t share : trial_assigned[tight]) total_copper += static_cast<double>(board.rules.layers[layers[share]].copper);
                for (const std::size_t share : trial_assigned[tight]) {
                    const double ratio = total_copper > 0.0 ? static_cast<double>(board.rules.layers[layers[share]].copper) / total_copper
                                                            : 1.0 / static_cast<double>(trial_assigned[tight].size());
                    trial_shares[{tight, layers[share]}] = ratio;
                }
                std::vector<PowerPlan> trial = plans;
                replan_shares(trial, trial_assigned[tight], trial_assigned, trial_shares, tight, trial_relief);
                const std::map<int, std::vector<std::size_t>> trial_splits = split_layers_of(trial_assigned);
                SplitStitch stitch = stitch_split_rails(board, trial, trial_splits, trial_shares, rules);
                apply_stack_findings(trial, trial_assigned, trial_shares, trial_splits, stitch);
                const std::size_t rebalance_limit = static_cast<std::size_t>(constants::split_rounds.value);
                for (std::size_t round = 0; round < rebalance_limit; ++round) {
                    Nm tight_gap = 0;
                    for (const PowerPlan& plan : trial)
                        for (const RailReport& report : plan.rails)
                            if (report.net == tight) tight_gap += std::max<Nm>(0, report.needed - report.corridor);
                    if (tight_gap == 0) break;
                    std::vector<std::size_t> capped, roomy;
                    for (const std::size_t share : trial_assigned[tight]) {
                        const double target_share = trial_shares.at({tight, layers[share]});
                        const auto got = stitch.achieved_ratios.find({tight, layers[share]});
                        const double achieved = got != stitch.achieved_ratios.end() ? got->second : 0.0;
                        if (achieved < target_share) capped.push_back(share);
                        else roomy.push_back(share);
                    }
                    if (capped.empty() || roomy.empty()) break;
                    std::map<std::pair<int, std::size_t>, double> next_shares = trial_shares;
                    double fixed_sum = 0.0;
                    for (const std::size_t share : capped) {
                        const auto got = stitch.achieved_ratios.find({tight, layers[share]});
                        const double achieved = got != stitch.achieved_ratios.end() ? got->second : 0.0;
                        const double clamped = std::max(constants::split_min_share.value, achieved);
                        next_shares[{tight, layers[share]}] = clamped;
                        fixed_sum += clamped;
                    }
                    const double roomy_floor = constants::split_min_share.value * static_cast<double>(roomy.size());
                    if (fixed_sum + roomy_floor >= 1.0) break;
                    const double remainder = 1.0 - fixed_sum;
                    double roomy_copper = 0.0;
                    for (const std::size_t share : roomy) roomy_copper += static_cast<double>(board.rules.layers[layers[share]].copper);
                    for (const std::size_t share : roomy) {
                        const double weight = roomy_copper > 0.0 ? static_cast<double>(board.rules.layers[layers[share]].copper) / roomy_copper
                                                                 : 1.0 / static_cast<double>(roomy.size());
                        next_shares[{tight, layers[share]}] = remainder * weight;
                    }
                    bool changed = false;
                    for (const std::size_t share : trial_assigned[tight])
                        if (std::abs(next_shares[{tight, layers[share]}] - trial_shares[{tight, layers[share]}]) > std::numeric_limits<double>::epsilon()) changed = true;
                    if (!changed) break;
                    std::vector<PowerPlan> re_trial = trial;
                    replan_shares(re_trial, trial_assigned[tight], trial_assigned, next_shares, tight, trial_relief);
                    SplitStitch re_stitch = stitch_split_rails(board, re_trial, trial_splits, next_shares, rules);
                    apply_stack_findings(re_trial, trial_assigned, next_shares, trial_splits, re_stitch);
                    if (seated_nets(re_trial) < seated_nets(trial) || lacking(re_trial) >= lacking(trial)) break;
                    trial = std::move(re_trial);
                    trial_shares = std::move(next_shares);
                    stitch = std::move(re_stitch);
                }
                if (seated_nets(trial) < held_before || lacking(trial) >= (pick_to ? lacking(best_plans) : before)) continue;
                pick_to = to;
                best_plans = std::move(trial);
                best_assigned = std::move(trial_assigned);
                best_shares = std::move(trial_shares);
                best_stitch = std::move(stitch);
            }
            if (!pick_to) continue;
            std::string share_desc;
            for (std::size_t idx = 0; idx < best_assigned[tight].size(); ++idx) {
                const std::size_t sh = best_assigned[tight][idx];
                share_desc += (idx == 0 ? "" : " + ") + layer_names[sh] + " (" + std::to_string(best_shares[{tight, layers[sh]}]) + ")";
            }
            out.splits += "  " + board.nets[static_cast<std::size_t>(tight)].name + " split across " + share_desc + ": copper short by " + std::to_string(layout::to_mm(before)) +
                          " mm in all before, " + std::to_string(layout::to_mm(lacking(best_plans))) + " mm after, with " + std::to_string(best_stitch.stitches.size()) + " stitching vias\n";
            assigned = std::move(best_assigned);
            rail_shares = std::move(best_shares);
            plans = std::move(best_plans);
            out.stitches = std::move(best_stitch.stitches);
            out.extra_drops = std::move(best_stitch.extra_drops);
            stitch_fresh = true;
            if (lacking(plans) == 0) break;
            if (assigned[tight].size() < shares) tried_split.erase(tight);
        }
    }
    const bool ran_final_relief = shares > 1 && variant.relief && !trial_relief;
    if (ran_final_relief) {
        for (std::size_t share = 0; share < shares; ++share) plans[share] = planned_multi(assigned, share, plans, true, rail_shares);
        stitch_fresh = false;
    }
    const std::map<int, std::vector<std::size_t>> final_splits = split_layers_of(assigned);
    if (!final_splits.empty() && !stitch_fresh) {
        SplitStitch final_stitch = stitch_split_rails(board, plans, final_splits, rail_shares, rules);
        apply_stack_findings(plans, assigned, rail_shares, final_splits, final_stitch);
        out.stitches = std::move(final_stitch.stitches);
        out.extra_drops = std::move(final_stitch.extra_drops);
    }
    return out;
}

std::string drop_summary(const Board& board, const std::vector<PinDrop>& drops) {
    std::ostringstream out;
    out << std::fixed << std::setprecision(3);
    out << "PLANNED PIN DROPS: " << drops.size()
        << " pins whose vias, dropped beside the pad, would leave their pour too narrow or could not land on it at all take their current along outer copper sized for it to vias "
           "within the width that current needs of the pad, where the pour has more room; the router keeps this copper as it is, and the plan above is measured from these vias\n";
    for (const PinDrop& drop : drops) {
        const Point first = drop.vias.front(), last = drop.vias.back();
        const double across = static_cast<double>(last.x - drop.from.x), down = static_cast<double>(last.y - drop.from.y);
        out << "  " << drop.pin << " (" << board.nets.at(static_cast<std::size_t>(drop.net)).name << "): " << drop.vias.size() << " vias from " << layout::to_mm(first.x) << ", "
            << layout::to_mm(first.y) << " along " << layout::to_mm(static_cast<Nm>(std::llround(std::hypot(across, down)))) << " mm of " << board.rules.layers.at(drop.face).name << " copper "
            << layout::to_mm(drop.width) << " mm wide; when chosen, " << layout::to_mm(drop.has) << " mm of the power layer around them where " << layout::to_mm(drop.needs) << " mm is needed\n";
    }
    return out.str();
}

std::string narrow_rails(const Board& board, const LaidPower& laid) {
    std::ostringstream out;
    out << std::fixed << std::setprecision(3);
    for (const PowerPlan& plan : laid.plans)
        for (const RailReport& rail : plan.rails)
            if (rail.needed > 0)
                out << (out.tellp() > 0 ? "; " : "") << board.nets[static_cast<std::size_t>(rail.net)].name << " on " << board.rules.layers[plan.layer].name << " " << layout::to_mm(rail.corridor)
                    << " mm where " << layout::to_mm(rail.needed) << " mm is needed at " << layout::to_mm(rail.weakest.x) << ", " << layout::to_mm(rail.weakest.y);
    return out.str();
}

std::string planned_text(const std::string& board_text, const Board& board, const LaidPower& laid, bool with_drops = true) {
    std::string text = board_text;
    std::vector<PinDrop> drops;
    for (const PowerPlan& plan : laid.plans) {
        if (!plan.regions.empty() || !plan.voids.empty()) text = with_regions(text, board, plan);
        drops.insert(drops.end(), plan.drops.begin(), plan.drops.end());
    }
    drops.insert(drops.end(), laid.extra_drops.begin(), laid.extra_drops.end());
    if (with_drops && !drops.empty()) text = copper_into(text, board, drop_items(board, drops), dropped_family);
    if (with_drops && !laid.stitches.empty()) text = copper_into(text, board, laid.stitches, stitched_family);
    return text;
}

std::string unready_text(const Readiness& ready) {
    std::ostringstream out;
    for (const SplitPair& pair : ready.split)
        if (pair.hard()) out << (out.tellp() > 0 ? "; " : "") << "pair " << pair.pair << " split on " << pair.part;
    for (const ShutPad& shut : ready.shut) {
        std::vector<std::string> planned;
        for (const std::string& blocker : shut.blockers)
            if (blocker.find(planned_track) != std::string::npos || blocker.find(planned_sense) != std::string::npos || blocker.find(planned_drop) != std::string::npos ||
                blocker.find(planned_stitch) != std::string::npos)
                planned.push_back(blocker);
        out << (out.tellp() > 0 ? "; " : "") << shut.pin << " on " << shut.net << " shut in";
        for (std::size_t index = 0; index < planned.size(); ++index) out << (index == 0 ? " by " : ", ") << planned[index];
        if (planned.empty()) out << " with no planned copper among what it meets";
    }
    out << "; a pin shut in by planned copper needs exit room beside it in the layout";
    return out.str();
}

struct TrackLaying {
    bool tried = false;
    std::vector<Item> copper;
    std::vector<Item> sense;
    std::vector<Item> held;
    std::vector<NetOutcome> nets;
    std::set<int> sensed;
    int refused = no_net;
    std::string why;
    double seconds = 0;
};

Board loaded_board(const std::string& text, const JsonNode& project, const RunSetup& setup) {
    Board board = board_from_pcb(sexpr_loads(text), project);
    keep_to_layers(board, setup);
    state_currents(board, setup.pin_current);
    state_references(board, setup.references);
    return board;
}

RunSetup laying_setup(const Board& board, const RunSetup& setup, const std::set<int>& nets, bool senses) {
    RunSetup only = setup;
    only.order = 0;
    only.orders = 1;
    only.passes = std::min(only.passes, static_cast<std::size_t>(constants::rail_lay_passes.value));
    only.resume = false;
    only.pairs_only = false;
    only.senses_alone = senses;
    only.tidy = false;
    only.fail_fast_only = true;
    only.progress = {};
    for (const int net : nets) only.only.insert(board.nets[static_cast<std::size_t>(net)].name);
    return only;
}

struct PreSensed {
    Board board;
    std::set<int> sensing;
    std::vector<NetOutcome> run_nets;
    std::vector<Item> sense_items;
    std::optional<Board> sensed_board;
};

PreSensed build_pre_sensed(const std::string& planned, const JsonNode& project, const RunSetup& setup) {
    PreSensed out{loaded_board(planned, project, setup), {}, {}, {}, std::nullopt};
    for (const Item& item : out.board.fixed)
        if (item.kind == ItemKind::pad && item.net != no_net && out.board.taps.count(item.owner) != 0) out.sensing.insert(item.net);
    if (out.sensing.empty()) return out;
    World world(out.board);
    const RunReport run = route_all(world, laying_setup(out.board, setup, out.sensing, true));
    std::map<int, std::size_t> taps;
    for (const Item& item : out.board.fixed)
        if (item.kind == ItemKind::pad && out.board.taps.count(item.owner) != 0) ++taps[item.net];
    std::map<int, NetOutcome> laid;
    for (const std::size_t id : run.sensed) {
        const Item& item = world.item(id);
        NetOutcome& tally = laid[item.net];
        if (item.kind == ItemKind::via) ++tally.vias;
        else if (item.shape.count > 1) tally.length += length_of(item.shape.core[0], item.shape.core[1]);
    }
    bool all_ok = true;
    for (NetOutcome net : run.nets) {
        const std::string missed = " could not be taken on its own track to ";
        std::size_t failed = 0;
        for (std::size_t at = net.failure.find(missed); at != std::string::npos; at = net.failure.find(missed, at + 1)) ++failed;
        net.links = taps[net.net];
        net.joined = net.links - std::min(net.links, failed);
        net.length = laid[net.net].length;
        net.vias = laid[net.net].vias;
        if (!net.failure.empty()) all_ok = false;
        out.run_nets.push_back(std::move(net));
    }
    out.sense_items.reserve(run.sensed.size());
    for (const std::size_t id : run.sensed) out.sense_items.push_back(world.item(id));
    if (all_ok && !out.sense_items.empty()) out.sensed_board.emplace(loaded_board(copper_into(planned, out.board, out.sense_items, sensed_family), project, setup));
    return out;
}

TrackLaying laid_on(const std::string& planned, const JsonNode& project, const RunSetup& setup, const std::map<int, TrackedRail>& off, const std::set<int>& first = {},
                    const PreSensed* pre_sensed = nullptr) {
    TrackLaying out;
    std::optional<Board> loaded;
    if (pre_sensed == nullptr) loaded.emplace(loaded_board(planned, project, setup));
    const Board& board = pre_sensed != nullptr ? pre_sensed->board : *loaded;
    std::set<int> rails;
    for (const auto& entry : off) rails.insert(entry.first);
    std::set<int> after;
    for (const int net : rails)
        if (first.count(net) == 0) after.insert(net);
    std::set<int> local_sensing;
    if (pre_sensed == nullptr) {
        for (const Item& item : board.fixed)
            if (item.kind == ItemKind::pad && item.net != no_net && board.taps.count(item.owner) != 0) local_sensing.insert(item.net);
    }
    const std::set<int>& sensing = pre_sensed != nullptr ? pre_sensed->sensing : local_sensing;
    const auto lay_senses = [&](const Board& target_board, TrackLaying& dst) {
        World world(target_board);
        const RunReport run = route_all(world, laying_setup(target_board, setup, sensing, true));
        std::map<int, std::size_t> taps;
        for (const Item& item : target_board.fixed)
            if (item.kind == ItemKind::pad && target_board.taps.count(item.owner) != 0) ++taps[item.net];
        std::map<int, NetOutcome> laid;
        for (const std::size_t id : run.sensed) {
            const Item& item = world.item(id);
            NetOutcome& tally = laid[item.net];
            if (item.kind == ItemKind::via) ++tally.vias;
            else if (item.shape.count > 1) tally.length += length_of(item.shape.core[0], item.shape.core[1]);
        }
        for (NetOutcome net : run.nets) {
            const std::string missed = " could not be taken on its own track to ";
            std::size_t failed = 0;
            for (std::size_t at = net.failure.find(missed); at != std::string::npos; at = net.failure.find(missed, at + 1)) ++failed;
            net.links = taps[net.net];
            net.joined = net.links - std::min(net.links, failed);
            net.length = laid[net.net].length;
            net.vias = laid[net.net].vias;
            if (rails.count(net.net) == 0) {
                dst.nets.push_back(net);
                dst.sensed.insert(net.net);
            }
            if (dst.refused == no_net && !net.failure.empty()) {
                dst.refused = net.net;
                dst.why = "a sense track cannot be laid: " + net.failure;
                dst.sensed.insert(net.net);
            }
        }
        for (const std::size_t id : run.sensed) dst.sense.push_back(world.item(id));
    };
    const auto lay_rails = [&](const Board& target_board, bool defer_senses, TrackLaying& dst) {
        World world(target_board);
        for (const std::set<int>& group : {first, after}) {
            if (group.empty()) continue;
            RunSetup rs = laying_setup(target_board, setup, group, false);
            rs.defer_senses = defer_senses;
            const RunReport run = route_all(world, rs);
            dst.nets.insert(dst.nets.end(), run.nets.begin(), run.nets.end());
            for (const NetOutcome& net : run.nets)
                if (dst.refused == no_net && net.joined < net.links) {
                    dst.refused = net.net;
                    dst.why = std::to_string(net.links - net.joined) + " of " + std::to_string(net.links) + " connections open: " + net.failure;
                }
        }
        for (const Item& item : world.routed()) {
            if (item.sense) {
                if (!defer_senses) dst.sense.push_back(item);
            } else {
                dst.copper.push_back(item);
            }
        }
    };
    if (!sensing.empty()) {
        if (pre_sensed != nullptr) {
            for (const NetOutcome& net : pre_sensed->run_nets) {
                if (rails.count(net.net) == 0) {
                    out.nets.push_back(net);
                    out.sensed.insert(net.net);
                }
                if (out.refused == no_net && !net.failure.empty()) {
                    out.refused = net.net;
                    out.why = "a sense track cannot be laid: " + net.failure;
                    out.sensed.insert(net.net);
                }
            }
            out.sense = pre_sensed->sense_items;
        } else {
            lay_senses(board, out);
        }
    }
    if (out.refused == no_net && !rails.empty()) {
        std::optional<Board> local_sensed;
        const Board* sensed_ptr = &board;
        if (!out.sense.empty()) {
            if (pre_sensed != nullptr && pre_sensed->sensed_board) {
                sensed_ptr = &*pre_sensed->sensed_board;
            } else {
                local_sensed.emplace(loaded_board(copper_into(planned, board, out.sense, sensed_family), project, setup));
                sensed_ptr = &*local_sensed;
            }
        }
        lay_rails(*sensed_ptr, false, out);
    }
    if (out.refused != no_net && rails.count(out.refused) != 0 && !sensing.empty() && !rails.empty() && !out.sense.empty()) {
        TrackLaying retry;
        lay_rails(board, true, retry);
        if (retry.refused == no_net) {
            const std::string rails_text = retry.copper.empty() ? planned : copper_into(planned, board, retry.copper, planned_family);
            const Board with_rails = loaded_board(rails_text, project, setup);
            lay_senses(with_rails, retry);
        }
        if (retry.refused == no_net) return retry;
        if (retry.refused != out.refused && retry.sensed.count(retry.refused) == 0 && rails.count(retry.refused) != 0) {
            const auto joined_rails = [&](const TrackLaying& laying) {
                std::size_t count = 0;
                for (const NetOutcome& net : laying.nets)
                    if (rails.count(net.net) != 0 && net.joined == net.links) ++count;
                return count;
            };
            const bool fixed_refused = std::any_of(retry.nets.begin(), retry.nets.end(), [&](const NetOutcome& net) {
                return net.net == out.refused && net.joined == net.links;
            });
            if (fixed_refused && joined_rails(retry) > joined_rails(out)) return retry;
        }
    }
    return out;
}

std::string own_fault(const CheckReport& bare, const std::string& handed, const JsonNode& project, const RunSetup& setup) {
    const CheckReport laid = verify(loaded_board(handed, project, setup), {});
    const std::vector<std::pair<const char*, std::pair<const std::vector<std::string>*, const std::vector<std::string>*>>> kinds{
        {"short", {&bare.shorts, &laid.shorts}},         {"clearance", {&bare.clearances, &laid.clearances}}, {"hole", {&bare.holes, &laid.holes}},
        {"board edge", {&bare.edges, &laid.edges}},      {"keep-out", {&bare.keepouts, &laid.keepouts}},       {"stray copper", {&bare.strays, &laid.strays}},
        {"split crossing", {&bare.splits, &laid.splits}}, {"via in a pad", {&bare.padded, &laid.padded}}};
    for (const auto& [kind, rows] : kinds) {
        if (rows.second == &laid.padded && laid.capped) continue;
        for (const std::string& row : *rows.second)
            if (std::find(rows.first->begin(), rows.first->end(), row) == rows.first->end()) return std::string(kind) + ": " + row;
    }
    return {};
}

struct DropRoom {
    std::set<std::size_t> joined;
    std::map<std::size_t, std::vector<Item>> copper;
};

DropRoom drop_room(const std::string& text, const JsonNode& project, const RunSetup& setup) {
    const Board board = loaded_board(text, project, setup);
    RunSetup only = setup;
    only.order = 0;
    only.orders = 1;
    only.resume = false;
    only.pairs_only = false;
    only.drops_alone = true;
    only.progress = {};
    if (only.only.empty())
        for (std::size_t net = 0; net < board.nets.size(); ++net)
            if (std::any_of(board.rules.layers.begin(), board.rules.layers.end(), [&](const Layer& layer) { return layer.carries(static_cast<int>(net)); })) only.only.insert(board.nets[net].name);
    DropRoom room;
    if (only.only.empty()) return room;
    World world(board);
    const RunReport run = route_all(world, only);
    for (const TerminalState& state : run.terminals) {
        if (!state.done) continue;
        room.joined.insert(state.pad);
        room.copper[state.pad] = state.copper;
    }
    return room;
}

std::string with_laid(const std::string& planned, const Board& board, const TrackLaying& laying) {
    std::string text = laying.copper.empty() ? planned : copper_into(planned, board, laying.copper, planned_family);
    return laying.sense.empty() ? text : copper_into(text, board, laying.sense, sensed_family);
}

TrackLaying laid_in_order(const std::string& planned, const Board& board, const JsonNode& project, const RunSetup& setup, const std::map<int, TrackedRail>& off, std::set<int>& leading,
                          const PreSensed* pre_sensed = nullptr) {
    std::set<int> rails;
    for (const auto& entry : off) rails.insert(entry.first);
    TrackLaying out = laid_on(planned, project, setup, off, {}, pre_sensed);
    if (out.refused != no_net && rails.count(out.refused) != 0) {
        const std::string clause = " shut in by the copper of ";
        std::string blocker;
        for (std::size_t at = out.why.find(clause); at != std::string::npos && blocker.empty(); at = out.why.find(clause, at + 1)) {
            const std::size_t from = at + clause.size(), to = out.why.find_first_of(";,(", from);
            std::istringstream named_nets(out.why.substr(from, to == std::string::npos ? std::string::npos : to - from));
            for (std::string name; named_nets >> name && blocker.empty();)
                for (const int rail : rails)
                    if (rail != out.refused && board.nets[static_cast<std::size_t>(rail)].name == name) blocker = name;
        }
        if (!blocker.empty()) {
            const std::string behind = board.nets[static_cast<std::size_t>(out.refused)].name;
            TrackLaying again = laid_on(planned, project, setup, off, {out.refused}, pre_sensed);
            if (again.refused == no_net) {
                leading = {out.refused};
                out = std::move(again);
            }
            else
                out.why += "; an order question between " + behind + " and " + blocker + ": with " + behind + " laid first, " + board.nets[static_cast<std::size_t>(again.refused)].name + " fails: " + again.why;
        }
    }
    return out;
}

std::vector<Item> shut_corridor_witness(const Board& base_board, const World& base_world, const RunSetup& setup, const ShutPad& shut);

std::vector<Item> proactive_single_layer_witnesses(const Board& board, const RunSetup& setup, const std::map<int, TrackedRail>& off) {
    if (off.empty()) return {};
    const auto refdes_of = [](const std::string& owner) {
        const std::size_t dot = owner.find('.');
        return dot == std::string::npos ? owner : owner.substr(0, dot);
    };
    std::set<std::string> off_refs;
    for (const Item& item : board.fixed) {
        if (item.kind != ItemKind::pad || off.count(item.net) == 0 || item.owner.empty()) continue;
        off_refs.insert(refdes_of(item.owner));
    }
    if (off_refs.empty()) return {};
    std::map<int, std::vector<std::string>> target_pins;
    std::map<int, std::set<std::string>> distinct_owners;
    for (const Item& item : board.fixed) {
        if (item.kind != ItemKind::pad || item.net == no_net || board.taps.count(item.owner) != 0) continue;
        distinct_owners[item.net].insert(item.owner);
        if (!item.owner.empty() && off_refs.count(refdes_of(item.owner)) != 0) target_pins[item.net].push_back(item.owner);
    }
    World pro_world(board);
    std::vector<Item> held;
    for (const auto& entry : target_pins) {
        const int net = entry.first;
        const std::vector<std::string>& owners = entry.second;
        if (off.count(net) != 0 || board.references.count(net) != 0) continue;
        if (std::any_of(board.rules.layers.begin(), board.rules.layers.end(), [&](const Layer& layer) { return layer.carries(net); })) continue;
        std::size_t signal_layers = 0;
        for (std::size_t layer = 0; layer < board.rules.layers.size(); ++layer)
            if (board.rules.layers[layer].kind == LayerKind::signal && board.routable(net, layer)) ++signal_layers;
        if (signal_layers != 1) continue;
        std::set<std::string> tried_owners;
        for (const std::string& owner : owners) {
            if (!tried_owners.insert(owner).second) continue;
            const std::vector<Item> witness = shut_corridor_witness(board, pro_world, setup, ShutPad{owner, board.nets[static_cast<std::size_t>(net)].name, false, false, {}});
            if (witness.empty()) continue;
            const std::size_t mark = pro_world.mark();
            bool ok = true;
            for (const Item& item : witness) {
                if (pro_world.conflict(item)) {
                    ok = false;
                    break;
                }
                pro_world.add(item);
            }
            if (!ok) {
                pro_world.rollback(mark);
                continue;
            }
            held.insert(held.end(), witness.begin(), witness.end());
            if (distinct_owners[net].size() <= 2) break;
        }
    }
    return held;
}

TrackLaying lay_tracks_with(const std::string& planned, const Board& board, const JsonNode& project, const RunSetup& setup, const std::map<int, TrackedRail>& off, const std::vector<Item>& extra_held) {
    std::set<int> rails;
    for (const auto& entry : off) rails.insert(entry.first);
    std::set<int> leading;
    const std::string route_base = extra_held.empty() ? planned : copper_into(planned, board, extra_held, planned_family);
    TrackLaying out = laid_in_order(route_base, board, project, setup, off, leading);
    if (out.refused == no_net && (!out.copper.empty() || !out.sense.empty())) {
        const DropRoom before = drop_room(planned, project, setup);
        const auto lost = [&](const TrackLaying& laying) {
            const std::string text = with_laid(planned, board, laying);
            const Board after_board = loaded_board(text, project, setup);
            const World after_world(after_board);
            std::set<std::string> touched_nets;
            std::vector<std::size_t> suspect;
            for (const std::size_t pad : before.joined) {
                const auto found = before.copper.find(pad);
                if (found == before.copper.end() || found->second.empty()) continue;
                bool ok = true;
                for (const Item& item : found->second)
                    if (after_world.conflict(item) || (item.kind == ItemKind::via && !after_world.pours_admit(item))) {
                        ok = false;
                        break;
                    }
                if (!ok) {
                    suspect.push_back(pad);
                    touched_nets.insert(board.nets[static_cast<std::size_t>(board.fixed[pad].net)].name);
                }
            }
            if (suspect.empty()) return suspect;
            RunSetup sub = setup;
            sub.only = touched_nets;
            const DropRoom after = drop_room(text, project, sub);
            std::vector<std::size_t> gone;
            for (const std::size_t pad : suspect)
                if (after.joined.count(pad) == 0) gone.push_back(pad);
            return gone;
        };
        std::vector<std::size_t> gone = lost(out);
        if (!gone.empty()) {
            std::set<std::size_t> held_pads;
            const std::size_t limit = static_cast<std::size_t>(constants::drop_hold_rounds.value);
            for (std::size_t round = 0; round < limit && !gone.empty(); ++round) {
                bool added = false;
                for (const std::size_t pad : gone) added = held_pads.insert(pad).second || added;
                if (!added) {
                    out.refused = board.fixed[gone.front()].net;
                    out.why = "its copper takes the place of the via " + board.fixed[gone.front()].owner + " needs to its plane, whether laid before or after that via";
                    break;
                }
                std::vector<Item> held = extra_held;
                for (const std::size_t pad : held_pads) held.insert(held.end(), before.copper.at(pad).begin(), before.copper.at(pad).end());
                TrackLaying again = laid_on(copper_into(planned, board, held, planned_family), project, setup, off, leading);
                if (again.refused != no_net) {
                    out = std::move(again);
                    break;
                }
                gone = lost(again);
                out = std::move(again);
                if (round + 1 == limit && !gone.empty()) {
                    out.refused = board.fixed[gone.front()].net;
                    out.why = "its copper takes the place of the via " + board.fixed[gone.front()].owner + " needs to its plane, whether laid before or after that via";
                }
            }
        }
    }
    std::vector<Item> all = out.copper;
    all.insert(all.end(), out.sense.begin(), out.sense.end());
    if (out.refused == no_net && !all.empty()) {
        const CheckReport bare = verify(board, {}), laid = verify(board, all);
        const auto fresh = [&](const std::vector<std::string>& before, const std::vector<std::string>& after) {
            for (const std::string& row : after)
                if (std::find(before.begin(), before.end(), row) == before.end()) return row;
            return std::string();
        };
        std::set<int> laid_nets = rails;
        laid_nets.insert(out.sensed.begin(), out.sensed.end());
        const auto owner_net = [&](const std::string& row) -> int {
            int best = no_net;
            std::size_t best_len = 0;
            for (const Item& fixed_item : board.fixed) {
                if (fixed_item.kind != ItemKind::pad || fixed_item.owner.empty() || laid_nets.count(fixed_item.net) == 0) continue;
                if (fixed_item.owner.size() > best_len && row.find(fixed_item.owner) != std::string::npos) {
                    best = fixed_item.net;
                    best_len = fixed_item.owner.size();
                }
            }
            for (const int net : laid_nets) {
                const std::string& nm = board.nets[static_cast<std::size_t>(net)].name;
                if (nm.size() > best_len && row.find(nm) != std::string::npos) {
                    best = net;
                    best_len = nm.size();
                }
            }
            return best;
        };
        const std::vector<std::pair<const std::vector<std::string>*, const std::vector<std::string>*>> kinds{
            {&bare.shorts, &laid.shorts}, {&bare.clearances, &laid.clearances}, {&bare.holes, &laid.holes}, {&bare.edges, &laid.edges}, {&bare.keepouts, &laid.keepouts},
            {&bare.strays, &laid.strays}, {&bare.splits, &laid.splits}, {&bare.starved, &laid.starved}, {&bare.taps, &laid.taps}, {&bare.pours, &laid.pours}, {&bare.padded, &laid.padded}};
        for (const auto& [before, after] : kinds) {
            if (after == &laid.padded && laid.capped) continue;
            std::string row;
            if (after == &laid.taps) {
                for (const std::string& entry : *after) {
                    const bool ours = owner_net(entry) != no_net;
                    if (ours || std::find(before->begin(), before->end(), entry) == before->end()) {
                        row = entry;
                        break;
                    }
                }
            } else {
                row = fresh(*before, *after);
            }
            if (row.empty()) continue;
            const int blamed = owner_net(row);
            out.refused = blamed != no_net ? blamed : *laid_nets.begin();
            out.why = "the route check finds in its copper: " + row;
            break;
        }
    }
    return out;
}

TrackLaying lay_tracks(const std::string& planned, const JsonNode& project, const RunSetup& setup, const std::map<int, TrackedRail>& off, const std::vector<Item>& extra_held = {}) {
    const auto started = std::chrono::steady_clock::now();
    if (off.empty() && setup.taps.empty()) return {};
    const Board board = loaded_board(planned, project, setup);
    TrackLaying out;
    bool laid = false;
    if (extra_held.empty() && !off.empty()) {
        const std::vector<Item> proactive = proactive_single_layer_witnesses(board, setup, off);
        if (!proactive.empty()) {
            TrackLaying with_pro = lay_tracks_with(planned, board, project, setup, off, proactive);
            if (with_pro.refused == no_net) {
                with_pro.held = proactive;
                out = std::move(with_pro);
                laid = true;
            } else if (with_pro.why.find("shut in by parts and fixed copper alone") != std::string::npos) {
                const Nm reach = static_cast<Nm>(constants::keep_reach.value);
                bool near_refused = false;
                for (const Item& fixed_item : board.fixed) {
                    if (fixed_item.kind != ItemKind::pad || fixed_item.net != with_pro.refused) continue;
                    const Box box = layout::grown(fixed_item.shape.bound(), reach);
                    for (const Item& pro_item : proactive) {
                        if (layout::overlaps(pro_item.shape.bound(), box)) {
                            near_refused = true;
                            break;
                        }
                    }
                    if (near_refused) break;
                }
                if (!near_refused) {
                    out = std::move(with_pro);
                    laid = true;
                }
            }
        }
    }
    if (!laid) {
        out = lay_tracks_with(planned, board, project, setup, off, extra_held);
        if (out.refused == no_net && !extra_held.empty()) out.held = extra_held;
    }
    out.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    return out;
}

std::vector<Item> shut_corridor_witness(const Board& base_board, const World& base_world, const RunSetup& setup, const ShutPad& shut) {
    int net = no_net;
    for (std::size_t index = 0; index < base_board.nets.size(); ++index)
        if (base_board.nets[index].name == shut.net) {
            net = static_cast<int>(index);
            break;
        }
    if (net == no_net) return {};
    std::vector<std::size_t> sources;
    for (std::size_t index = 0; index < base_board.fixed.size(); ++index) {
        const Item& item = base_board.fixed[index];
        if (item.kind == ItemKind::pad && item.net == net && item.owner == shut.pin) sources.push_back(index);
    }
    if (sources.empty()) return {};
    const auto tap = base_board.taps.find(shut.pin);
    std::vector<std::size_t> goals;
    for (std::size_t index = 0; index < base_board.fixed.size(); ++index) {
        const Item& item = base_board.fixed[index];
        if (item.kind != ItemKind::pad || item.net != net) continue;
        if (tap != base_board.taps.end()) {
            if (item.owner == tap->second) goals.push_back(index);
        } else if (item.owner != shut.pin && base_board.taps.count(item.owner) == 0) {
            goals.push_back(index);
        }
    }
    const bool on_plane = std::any_of(base_board.rules.layers.begin(), base_board.rules.layers.end(),
        [&](const Layer& layer) { return layer.kind == LayerKind::plane && layer.carries(net); });
    SearchSetup search = setup.search;
    search.narrowest = true;
    search.guide = nullptr;
    search.tolls = nullptr;
    search.lanes.clear();
    if (tap != base_board.taps.end()) {
        search.off_plane = true;
        search.sense = shut.pin;
    }
    const auto middle = [](const Item& item) {
        const Box bound = item.shape.bound();
        return Point{(bound.x0 + bound.x1) / 2, (bound.y0 + bound.y1) / 2};
    };
    const auto settle = [&](std::size_t most, const auto& search_once) {
        SearchSetup wanted = search;
        for (std::size_t budget = static_cast<std::size_t>(constants::probe_budget.value);; budget *= static_cast<std::size_t>(constants::probe_growth.value)) {
            wanted.budget = std::min(budget, most);
            SearchResult result = search_once(wanted);
            if (result.path || !result.exhausted || wanted.budget == most) return result;
        }
    };
    if (on_plane && tap == base_board.taps.end()) {
        const SearchResult dropped = settle(search.budget, [&](const SearchSetup& wanted) { return find_plane_drop(base_world, wanted, net, sources); });
        if (dropped.path) return dropped.path->items;
    }
    if (!goals.empty()) {
        double nearest = std::numeric_limits<double>::max();
        for (const std::size_t goal : goals)
            for (const std::size_t source : sources) nearest = std::min(nearest, length_of(middle(base_board.fixed[source]), middle(base_board.fixed[goal])));
        const std::size_t most = tap != base_board.taps.end()
            ? search.budget
            : std::max(static_cast<std::size_t>(constants::budget_floor.value),
                       static_cast<std::size_t>(static_cast<double>(search.budget) * nearest / constants::budget_span.value));
        const SearchResult result = settle(most, [&](const SearchSetup& wanted) { return find_path(base_world, wanted, net, sources, goals); });
        if (result.path) return result.path->items;
    }
    return {};
}

bool any_shut_still_blocked(const std::string& board_text, const JsonNode& project, const RunSetup& setup, const std::vector<ShutPad>& shut) {
    if (shut.empty()) return false;
    const Board retry_board = loaded_board(board_text, project, setup);
    const World retry_world(retry_board);
    for (const ShutPad& pad : shut) {
        if (shut_corridor_witness(retry_board, retry_world, setup, pad).empty()) return true;
    }
    return false;
}

}

RailPours pour_rails(const std::string& board_text, const JsonNode& project, const std::vector<std::string>& layer_names, const std::string& rail_class, const RunSetup& setup, std::size_t power_seeds, std::size_t threads) {
    return pour_rails(board_text, project, layer_names, rail_class, setup, power_seeds, threads, PourOptions{});
}

RailPours pour_rails(const std::string& board_text, const JsonNode& project, const std::vector<std::string>& layer_names, const std::string& rail_class, const RunSetup& setup, std::size_t power_seeds, std::size_t threads, const PourOptions& options) {
    if (threads == 0) throw RouteError("route: at least one thread must plan the power seeds");
    if (layer_names.empty()) throw RouteError("route: no power layer is named");
    const PlanRules rules = pour_rules(board_text, setup.pad_vias);
    if (power_seeds == 0) throw RouteError("route: at least one power seed must be planned");
    Board board = board_from_pcb(sexpr_loads(board_text), project);
    state_currents(board, setup.pin_current);
    state_taps(board, setup.taps);
    const World world(board);
    std::vector<std::size_t> layers;
    for (const std::string& name : layer_names) {
        std::size_t layer = board.rules.layers.size();
        for (std::size_t index = 0; index < board.rules.layers.size(); ++index)
            if (board.rules.layers[index].name == name) layer = index;
        if (layer == board.rules.layers.size()) throw RouteError("route: the board has no copper layer named " + name);
        layers.push_back(layer);
    }
    const std::map<int, TrackedRail> tracked = left_to_tracks(board, rail_class, layers);
    const CheckReport bare_check = verify(loaded_board(board_text, project, setup), {});
    const Nm cell = static_cast<Nm>(constants::power_cell.value);
    struct Sweep {
        std::vector<PowerVariant> variants;
        std::vector<LaidPower> laid;
        std::vector<std::string> planned;
        std::vector<TrackLaying> tracks;
        std::vector<std::optional<Readiness>> ready;
        std::vector<double> planning, judging;
        std::vector<std::string> faults;
        std::map<int, TrackedRail> off;
        std::map<int, MovedRail> moved;
        std::map<int, std::string> poured;
        std::optional<TrackLaying> bare;
        PowerSeedChoice choice;
    };
    std::vector<Sweep> sweeps;
    std::map<int, MovedRail> moved;
    std::map<int, std::string> poured;
    const auto find_board_net = [&](const std::string& name) -> int {
        for (std::size_t index = 0; index < board.nets.size(); ++index)
            if (board.nets[index].name == name) return static_cast<int>(index);
        throw RouteError("route: the board has no net named " + name);
    };
    for (const std::string& name : options.force_poured) {
        const int net = find_board_net(name);
        poured.emplace(net, "forced to pour");
    }
    if (!options.force_moved.empty()) {
        const std::map<int, TrackedRail> heaviest = heaviest_rail_currents(board, rail_class);
        const std::size_t layer = layers.front();
        const std::size_t last_layer = board.rules.layers.size() - 1;
        const bool inner = layer > 0 && layer < last_layer;
        for (const std::string& name : options.force_moved) {
            const int net = find_board_net(name);
            if (poured.count(net) != 0) throw RouteError("route: net " + name + " cannot be both moved and poured");
            if (tracked.count(net) != 0) continue;
            TrackedRail sized{"forced to outer copper", 0.0, 0, 0};
            if (const auto found = heaviest.find(net); found != heaviest.end()) sized = found->second;
            sized.pour = sized.amps > 0.0 ? width_for(sized.amps, board.rules.layers[layer].copper, inner)
                                          : board.rules.classes[board.nets[static_cast<std::size_t>(net)].net_class].track;
            sized.track = outer_track(board, net, sized.amps);
            moved.emplace(net, MovedRail{sized, layer, 0, sized.pour});
        }
    }
    const auto named = [&](int net) { return board.nets[static_cast<std::size_t>(net)].name; };
    const auto compute_off = [&] {
        std::map<int, TrackedRail> next_off;
        for (const auto& [net, rail] : tracked)
            if (poured.count(net) == 0) next_off.emplace(net, rail);
        for (const auto& [net, rail] : moved) next_off.emplace(net, rail.rail);
        return next_off;
    };
    const auto populate_rail_lists = [&](RailPours& dst, const std::map<int, MovedRail>& m, const std::map<int, std::string>& p, const std::map<int, TrackedRail>& o) {
        dst.tracked_rails.clear();
        dst.moved_rails.clear();
        dst.poured_rails.clear();
        dst.off_rails.clear();
        for (const auto& [net, rail] : tracked) {
            (void)rail;
            dst.tracked_rails.push_back(named(net));
        }
        for (const auto& [net, rail] : m) {
            (void)rail;
            dst.moved_rails.push_back(named(net));
        }
        for (const auto& [net, why] : p) {
            (void)why;
            dst.poured_rails.push_back(named(net));
        }
        for (const auto& [net, rail] : o) {
            (void)rail;
            dst.off_rails.push_back(named(net));
        }
    };
    std::optional<PreSensed> bare_sensed;
    const auto get_bare_sensed = [&]() -> const PreSensed* {
        if (!bare_sensed) bare_sensed.emplace(build_pre_sensed(board_text, project, setup));
        return &*bare_sensed;
    };
    const auto bare_started = std::chrono::steady_clock::now();
    for (;;) {
        const std::map<int, TrackedRail> off = compute_off();
        std::set<int> leading;
        const TrackLaying bare = off.empty() && setup.taps.empty() ? TrackLaying{} : laid_in_order(board_text, board, project, setup, off, leading, get_bare_sensed());
        if (bare.refused == no_net) break;
        const std::string named_net = board.nets[static_cast<std::size_t>(bare.refused)].name;
        if ((tracked.count(bare.refused) != 0 || moved.count(bare.refused) != 0) && poured.count(bare.refused) == 0) {
            moved.erase(bare.refused);
            poured.emplace(bare.refused, "even on the board before any power plan: " + bare.why);
            continue;
        }
        RailPours out{board_text, {}, false, 0, 0, power_seeds, 0, {}, {}};
        out.outcome = "POWER SEEDS: FAILED before any power seed was planned: the " + std::string(bare.sensed.count(bare.refused) != 0 ? "sense tracks of " : "copper of ") + named_net +
                      " cannot be laid even on the board before any power plan, so no power seed can lay it: " + bare.why;
        std::ostringstream text;
        text << std::fixed << std::setprecision(1);
        text << out.outcome << "\nLAID BEFORE ANY POWER PLAN: the rails left to tracks and every sense track, laid on the board as it was handed to the planner, with no pour and no pin drop, which every power seed only adds copper to\n";
        std::ostringstream spent;
        spent << std::fixed << std::setprecision(1) << std::chrono::duration<double>(std::chrono::steady_clock::now() - bare_started).count() << " s laying before any power plan\n";
        out.timing = spent.str();
        for (const auto& [net, why] : poured) text << "  " << board.nets[static_cast<std::size_t>(net)].name << ": given a pour, as its tracks cannot be laid " << why << "\n";
        text << "  " << named_net << ": " << bare.why << "\n";
        for (const std::string& name : layer_names) text << "POWER LAYER " << name << ": not planned, as no power seed can lay the copper above\n";
        out.report = text.str();
        populate_rail_lists(out, moved, poured, off);
        return out;
    }
    if (options.bare_check_only) {
        const std::map<int, TrackedRail> off_now = compute_off();
        RailPours out{board_text, {}, true, 0, 0, power_seeds, 0, {}, {}};
        out.outcome = "POWER SEEDS: bare pre-check passed (" + std::to_string(off_now.size()) + " off-plane rail(s))";
        out.report = out.outcome + "\n";
        std::ostringstream spent;
        spent << std::fixed << std::setprecision(1) << std::chrono::duration<double>(std::chrono::steady_clock::now() - bare_started).count() << " s laying before any power plan\n";
        out.timing = spent.str();
        populate_rail_lists(out, moved, poured, off_now);
        return out;
    }
    std::set<int> bare_checked;
    for (const auto& [net, rail] : compute_off()) bare_checked.insert(net);
    std::set<int> bare_solo_ok = bare_checked;
    SharedPlanMemo shared_plan_memo;
    std::mutex log_mutex;
    const auto log_line = [&](const std::string& msg) {
        std::ostringstream out_line;
        out_line << msg << "\n";
        std::lock_guard<std::mutex> lock(log_mutex);
        std::cerr << out_line.str() << std::flush;
    };
    std::optional<PowerSite> cached_site;
    std::set<int> cached_nets;
    const auto same_off_nets = [](const std::map<int, TrackedRail>& a, const std::map<int, TrackedRail>& b) {
        if (a.size() != b.size()) return false;
        auto ia = a.begin(), ib = b.begin();
        for (; ia != a.end(); ++ia, ++ib)
            if (ia->first != ib->first) return false;
        return true;
    };
    std::vector<std::uint64_t> seed_list;
    if (options.single_seed) {
        seed_list.push_back(*options.single_seed);
    } else {
        seed_list.reserve(power_seeds);
        for (std::size_t seed = 0; seed < power_seeds; ++seed) seed_list.push_back(static_cast<std::uint64_t>(seed));
    }
    const std::size_t seed_count = seed_list.size();
    for (;;) {
        const std::map<int, TrackedRail> off = compute_off();
        const std::size_t sweep_index = sweeps.size();
        {
            std::ostringstream line;
            line << "[pour_rails] sweep " << sweep_index << ": off=" << off.size()
                 << " moved=" << moved.size() << " poured=" << poured.size();
            log_line(line.str());
        }
        std::vector<int> unchecked;
        for (const auto& entry : off)
            if (bare_checked.count(entry.first) == 0) unchecked.push_back(entry.first);
        const bool has_unchecked = !unchecked.empty();
        if (sweep_index > 0 && has_unchecked) {
            std::optional<TrackLaying> pre_bare_opt;
            if (off.size() > 1) {
                for (const auto& [net, rail] : off) {
                    if (bare_solo_ok.count(net) != 0) continue;
                    const auto solo_at = std::chrono::steady_clock::now();
                    std::set<int> solo_leading;
                    const std::map<int, TrackedRail> solo_off{{net, rail}};
                    TrackLaying solo = laid_in_order(board_text, board, project, setup, solo_off, solo_leading, get_bare_sensed());
                    const double solo_dt = std::chrono::duration<double>(std::chrono::steady_clock::now() - solo_at).count();
                    if (solo.refused != no_net) {
                        std::ostringstream line;
                        line << std::fixed << std::setprecision(1)
                             << "[pour_rails] sweep " << sweep_index << " bare solo pre-check: REFUSED "
                             << board.nets[static_cast<std::size_t>(solo.refused)].name
                             << " (" << solo_dt << "s)";
                        log_line(line.str());
                        pre_bare_opt = std::move(solo);
                        break;
                    }
                    bare_solo_ok.insert(net);
                }
            }
            if (!pre_bare_opt) {
                const auto pre_bare_at = std::chrono::steady_clock::now();
                std::set<int> leading;
                pre_bare_opt = laid_in_order(board_text, board, project, setup, off, leading, get_bare_sensed());
                const double pre_bare_dt = std::chrono::duration<double>(std::chrono::steady_clock::now() - pre_bare_at).count();
                std::ostringstream line;
                line << std::fixed << std::setprecision(1)
                     << "[pour_rails] sweep " << sweep_index << " bare pre-check: "
                     << (pre_bare_opt->refused == no_net ? std::string("OK") : "REFUSED " + board.nets[static_cast<std::size_t>(pre_bare_opt->refused)].name)
                     << " (" << pre_bare_dt << "s)";
                log_line(line.str());
            }
            const TrackLaying& pre_bare = *pre_bare_opt;
            if (pre_bare.refused != no_net) {
                int culprit = pre_bare.refused;
                if (unchecked.size() == 1 && moved.count(unchecked.front()) != 0) culprit = unchecked.front();
                if (culprit != no_net && (tracked.count(culprit) != 0 || moved.count(culprit) != 0) && poured.count(culprit) == 0) {
                    moved.erase(culprit);
                    const std::string reason =
                        culprit == pre_bare.refused
                            ? "even on the board before any power plan: " + pre_bare.why
                            : "even on the board before any power plan: conflicts with " + named(pre_bare.refused) + " (" + pre_bare.why + ")";
                    poured.emplace(culprit, reason);
                    const std::map<int, TrackedRail> updated_off = compute_off();
                    if (!sweeps.empty() && same_off_nets(updated_off, sweeps.back().off)) {
                        std::set<int> poured_nets;
                        for (const auto& entry : poured) poured_nets.insert(entry.first);
                        const Sweep& prev = sweeps.back();
                        const std::optional<std::pair<int, MovedRail>> more =
                            moved_to_tracks(board, rail_class, prev.laid[prev.choice.kept].plans, sweeps.size() - 1, poured_nets);
                        {
                            std::ostringstream line;
                            line << "[pour_rails] sweep " << sweep_index << " reuses sweep " << (sweeps.size() - 1)
                                 << " plan (same off=" << updated_off.size() << "): "
                                 << (more ? "next donor " + named(more->first) : std::string("no further donor"));
                            log_line(line.str());
                        }
                        if (!more || !moved.insert(*more).second) break;
                    }
                    continue;
                }
            }
            if (pre_bare.refused == no_net) {
                for (const auto& [net, rail] : off) {
                    bare_checked.insert(net);
                    bare_solo_ok.insert(net);
                }
            }
        }
        std::vector<int> nets;
        for (const auto& entry : rail_pins(board, rail_class, off)) nets.push_back(entry.first);
        const bool stale = !cached_site || std::any_of(nets.begin(), nets.end(), [&](int net) { return cached_nets.count(net) == 0; });
        if (stale) {
            std::map<std::size_t, std::shared_ptr<const LayerSurvey>> prev_surveys;
            if (cached_site) prev_surveys = std::move(cached_site->surveys);
            for (const int net : nets) cached_nets.insert(net);
            const std::vector<int> all_nets(cached_nets.begin(), cached_nets.end());
            cached_site.emplace(power_site(world, all_nets, cell, rules, prev_surveys.empty() ? layers : std::vector<std::size_t>{}));
            if (!prev_surveys.empty()) cached_site->surveys = std::move(prev_surveys);
        }
        const PowerSite& site = *cached_site;
        sweeps.emplace_back();
        Sweep& sweep = sweeps.back();
        sweep.off = off;
        sweep.moved = moved;
        sweep.poured = poured;
        struct SeedRun {
            PowerVariant variant;
            LaidPower laid;
            std::string planned;
            TrackLaying tracks;
            std::optional<Readiness> ready;
            PowerSeedTrial trial;
            double planning = 0, judging = 0;
            std::string fault;
        };
        const std::size_t inner_workers = std::max<std::size_t>(1, threads / std::min<std::size_t>(threads, std::max<std::size_t>(1, seed_count)));
        const std::size_t ready_workers = std::max<std::size_t>(1, threads);
        const auto plan_seed = [&](std::uint64_t seed) {
            SeedRun run;
            run.variant = power_variant(seed);
            const World own(board);
            const auto planned_at = std::chrono::steady_clock::now();
            run.laid = lay_power(board, own, site, layers, layer_names, rail_class, run.variant, rules, off, inner_workers, &shared_plan_memo);
            run.planning = std::chrono::duration<double>(std::chrono::steady_clock::now() - planned_at).count();
            run.trial = PowerSeedTrial{seed, true, 0};
            for (const PowerPlan& plan : run.laid.plans) {
                run.trial.ample = run.trial.ample && plan.ample();
                run.trial.missing += missing_copper(plan);
            }
            run.planned = planned_text(board_text, board, run.laid);
            run.fault = own_fault(bare_check, run.planned, project, setup);
            if (!run.fault.empty()) run.trial.held = false;
            {
                std::ostringstream line;
                line << std::fixed << std::setprecision(1)
                     << "[pour_rails] sweep " << sweep_index << " seed " << seed
                     << ": lay_power done (missing=" << layout::to_mm(run.trial.missing)
                     << " mm, ample=" << (run.trial.ample ? 1 : 0) << ", " << run.planning << "s)";
                log_line(line.str());
            }
            return run;
        };
        std::vector<SeedRun> runs(seed_count);
        const std::size_t stage1_workers = std::min<std::size_t>(threads, seed_count);
        if (stage1_workers <= 1) {
            for (std::size_t idx = 0; idx < seed_count; ++idx) runs[idx] = plan_seed(seed_list[idx]);
        } else {
            std::atomic<std::size_t> next_seed{0};
            std::vector<std::future<void>> workers;
            workers.reserve(stage1_workers);
            for (std::size_t w = 0; w < stage1_workers; ++w) {
                workers.push_back(std::async(std::launch::async, [&] {
                    for (;;) {
                        const std::size_t idx = next_seed.fetch_add(1);
                        if (idx >= seed_count) break;
                        runs[idx] = plan_seed(seed_list[idx]);
                    }
                }));
            }
            for (std::future<void>& worker : workers) worker.get();
        }
        const auto judge_seed = [&](SeedRun& run) {
            if (!run.trial.ample || !run.fault.empty()) return;
            if (options.stop_after_pour) {
                run.trial.held = run.fault.empty();
                return;
            }
            const std::uint64_t seed = run.trial.seed;
            const std::string base_planned = run.planned;
            {
                std::ostringstream line;
                line << "[pour_rails] sweep " << sweep_index << " seed " << seed << ": lay_tracks start";
                log_line(line.str());
            }
            run.tracks = lay_tracks(run.planned, project, setup, off);
            run.tracks.tried = true;
            run.trial.held = run.tracks.refused == no_net;
            {
                std::ostringstream line;
                line << std::fixed << std::setprecision(1)
                     << "[pour_rails] sweep " << sweep_index << " seed " << seed << ": lay_tracks "
                     << (run.tracks.refused == no_net
                             ? std::string("OK")
                             : "REFUSED " + board.nets[static_cast<std::size_t>(run.tracks.refused)].name +
                                   (run.tracks.why.empty() ? std::string() : " [" + run.tracks.why + "]"))
                     << " (" << run.tracks.seconds << "s)";
                log_line(line.str());
            }
            if (!run.trial.held) return;
            if (!run.tracks.copper.empty()) run.planned = copper_into(run.planned, board, run.tracks.copper, planned_family);
            if (!run.tracks.sense.empty()) run.planned = copper_into(run.planned, board, run.tracks.sense, sensed_family);
            run.fault = own_fault(bare_check, run.planned, project, setup);
            if (!run.fault.empty()) {
                run.trial.held = false;
                return;
            }
            if (options.skip_route_ready) return;
            {
                std::ostringstream line;
                line << "[pour_rails] sweep " << sweep_index << " seed " << seed << ": route_ready round 0 start";
                log_line(line.str());
            }
            const auto judged_at = std::chrono::steady_clock::now();
            RunSetup ready_setup = setup;
            ready_setup.progress = [&](const std::string& msg) {
                const double dt = std::chrono::duration<double>(std::chrono::steady_clock::now() - judged_at).count();
                std::ostringstream line;
                line << std::fixed << std::setprecision(1)
                     << "[pour_rails] sweep " << sweep_index << " seed " << seed << " rr0 +" << dt << "s: " << msg;
                log_line(line.str());
            };
            run.ready = route_ready(run.planned, project, ready_setup, ready_workers);
            run.judging = std::chrono::duration<double>(std::chrono::steady_clock::now() - judged_at).count();
            run.trial.held = run.ready->ready();
            {
                std::ostringstream line;
                line << std::fixed << std::setprecision(1)
                     << "[pour_rails] sweep " << sweep_index << " seed " << seed << ": route_ready round 0 "
                     << (run.ready->ready() ? std::string("PASS") : "FAIL(" + std::to_string(run.ready->findings()) + ")")
                     << " (" << run.judging << "s, pairs=" << run.ready->pairs_seconds << "s, ways=" << run.ready->ways_seconds << "s)";
                log_line(line.str());
            }
            if (!run.ready->ready() &&
                std::none_of(run.ready->split.begin(), run.ready->split.end(), [](const SplitPair& pair) { return pair.hard(); }) &&
                !run.ready->shut.empty() &&
                (!run.tracks.copper.empty() || !run.tracks.sense.empty())) {
                const Board base_board = loaded_board(base_planned, project, setup);
                const std::vector<Item> base_held = run.tracks.held;
                std::optional<World> witness_world;
                witness_world.emplace(base_board);
                for (const Item& item : base_held)
                    if (!witness_world->conflict(item)) witness_world->add(item);
                const auto distinct_pad_owners = [&](const std::string& net_name) {
                    int target = no_net;
                    for (std::size_t index = 0; index < base_board.nets.size(); ++index)
                        if (base_board.nets[index].name == net_name) {
                            target = static_cast<int>(index);
                            break;
                        }
                    if (target == no_net) return std::size_t{0};
                    std::set<std::string> owners;
                    for (const Item& item : base_board.fixed)
                        if (item.kind == ItemKind::pad && item.net == target && base_board.taps.count(item.owner) == 0) owners.insert(item.owner);
                    return owners.size();
                };
                const auto anchor_for = [&](const ShutPad& shut, const std::vector<Item>& witness) -> Box {
                    int target = no_net;
                    for (std::size_t index = 0; index < base_board.nets.size(); ++index)
                        if (base_board.nets[index].name == shut.net) {
                            target = static_cast<int>(index);
                            break;
                        }
                    std::optional<Box> anchor;
                    for (const Item& item : base_board.fixed) {
                        if (item.kind != ItemKind::pad || item.owner != shut.pin) continue;
                        if (target != no_net && item.net != target) continue;
                        const Box bound = item.shape.bound();
                        anchor = anchor ? layout::united(*anchor, bound) : bound;
                    }
                    return anchor ? *anchor : witness.front().shape.bound();
                };
                std::vector<Item> held_corridors = base_held;
                std::vector<std::vector<Item>> witness_groups;
                std::vector<Box> group_anchors;
                std::set<std::string> held_nets;
                std::set<std::pair<std::string, std::string>> held_pins;
                const auto rebuild_held = [&] {
                    held_corridors = base_held;
                    for (const std::vector<Item>& group : witness_groups)
                        held_corridors.insert(held_corridors.end(), group.begin(), group.end());
                    witness_world.emplace(base_board);
                    for (const Item& item : held_corridors)
                        if (!witness_world->conflict(item)) witness_world->add(item);
                };
                Readiness cur_ready = *run.ready;
                const std::size_t limit = static_cast<std::size_t>(constants::drop_hold_rounds.value);
                for (std::size_t round = 0; round < limit; ++round) {
                    bool added_any = false;
                    for (const ShutPad& shut : cur_ready.shut) {
                        if (held_pins.count({shut.net, shut.pin}) != 0) continue;
                        if (base_board.taps.count(shut.pin) == 0 && held_nets.count(shut.net) != 0 && distinct_pad_owners(shut.net) <= 2) continue;
                        std::vector<Item> witness = shut_corridor_witness(base_board, *witness_world, setup, shut);
                        if (witness.empty()) continue;
                        const std::size_t mark = witness_world->mark();
                        bool witness_ok = true;
                        for (const Item& item : witness) {
                            if (witness_world->conflict(item)) {
                                witness_ok = false;
                                break;
                            }
                            witness_world->add(item);
                        }
                        if (!witness_ok) {
                            witness_world->rollback(mark);
                            continue;
                        }
                        const Box anchor = anchor_for(shut, witness);
                        held_pins.insert({shut.net, shut.pin});
                        held_nets.insert(shut.net);
                        held_corridors.insert(held_corridors.end(), witness.begin(), witness.end());
                        witness_groups.push_back(std::move(witness));
                        group_anchors.push_back(anchor);
                        added_any = true;
                    }
                    {
                        std::ostringstream line;
                        line << "[pour_rails] sweep " << sweep_index << " seed " << seed
                             << " retry round " << (round + 1) << ": added=" << (added_any ? 1 : 0)
                             << " groups=" << witness_groups.size() << " held_items=" << held_corridors.size();
                        log_line(line.str());
                    }
                    if (!added_any) break;
                    TrackLaying retry = lay_tracks(base_planned, project, setup, off, held_corridors);
                    retry.tried = true;
                    if (retry.refused != no_net) {
                        {
                            std::ostringstream line;
                            line << "[pour_rails] sweep " << sweep_index << " seed " << seed
                                 << " retry round " << (round + 1) << ": lay_tracks refused "
                                 << named(retry.refused) << " (" << retry.why << "), held_items=" << held_corridors.size();
                            log_line(line.str());
                        }
                        std::vector<Box> refused_boxes;
                        const Nm reach = static_cast<Nm>(constants::keep_reach.value);
                        for (const Item& item : base_board.fixed)
                            if (item.kind == ItemKind::pad && item.net == retry.refused)
                                refused_boxes.push_back(layout::grown(item.shape.bound(), reach));
                        const auto items_overlap_refused = [&](const std::vector<Item>& items) {
                            for (const Item& item : items) {
                                const Box ib = item.shape.bound();
                                for (const Box& rb : refused_boxes)
                                    if (layout::overlaps(ib, rb)) return true;
                            }
                            return false;
                        };
                        const auto local_corridor = [&](const std::vector<Item>& group, const Box& anchor) {
                            std::vector<Item> kept;
                            const Box zone = layout::grown(anchor, reach);
                            for (const Item& item : group)
                                if (layout::overlaps(item.shape.bound(), zone)) kept.push_back(item);
                            if (kept.empty() && !group.empty()) kept.push_back(group.front());
                            return kept;
                        };
                        std::vector<std::vector<Item>> trimmed_groups;
                        std::vector<Box> trimmed_anchors;
                        bool changed = false;
                        for (std::size_t idx = 0; idx < witness_groups.size(); ++idx) {
                            const std::vector<Item>& group = witness_groups[idx];
                            const Box& anchor = group_anchors[idx];
                            if (items_overlap_refused(group)) {
                                changed = true;
                                std::vector<Item> kept = local_corridor(group, anchor);
                                if (!kept.empty() && !items_overlap_refused(kept)) {
                                    trimmed_groups.push_back(std::move(kept));
                                    trimmed_anchors.push_back(anchor);
                                }
                            } else {
                                trimmed_groups.push_back(group);
                                trimmed_anchors.push_back(anchor);
                            }
                        }
                        if (!changed) {
                            for (std::size_t idx = 0; idx < trimmed_groups.size(); ++idx) {
                                std::vector<Item> kept = local_corridor(trimmed_groups[idx], trimmed_anchors[idx]);
                                if (kept.size() != trimmed_groups[idx].size()) {
                                    trimmed_groups[idx] = std::move(kept);
                                    changed = true;
                                }
                            }
                        }
                        if (!changed || trimmed_groups.empty()) {
                            std::ostringstream line;
                            line << "[pour_rails] sweep " << sweep_index << " seed " << seed
                                 << " retry round " << (round + 1) << ": no fallback witnesses remain, aborting retry";
                            log_line(line.str());
                            break;
                        }
                        witness_groups = std::move(trimmed_groups);
                        group_anchors = std::move(trimmed_anchors);
                        rebuild_held();
                        {
                            std::ostringstream line;
                            line << "[pour_rails] sweep " << sweep_index << " seed " << seed
                                 << " retry round " << (round + 1) << ": fallback retrying with groups="
                                 << witness_groups.size() << " held_items=" << held_corridors.size();
                            log_line(line.str());
                        }
                        retry = lay_tracks(base_planned, project, setup, off, held_corridors);
                        retry.tried = true;
                        if (retry.refused != no_net) {
                            std::ostringstream line;
                            line << "[pour_rails] sweep " << sweep_index << " seed " << seed
                                 << " retry round " << (round + 1) << ": fallback still refused "
                                 << named(retry.refused) << " (" << retry.why << "), aborting retry";
                            log_line(line.str());
                            break;
                        }
                    }
                    std::string retry_planned = with_laid(base_planned, board, retry);
                    const std::string retry_fault = own_fault(bare_check, retry_planned, project, setup);
                    if (!retry_fault.empty()) {
                        std::ostringstream line;
                        line << "[pour_rails] sweep " << sweep_index << " seed " << seed
                             << " retry round " << (round + 1) << ": own_fault (" << retry_fault << "), aborting retry";
                        log_line(line.str());
                        break;
                    }
                    if (any_shut_still_blocked(retry_planned, project, setup, cur_ready.shut)) {
                        std::ostringstream line;
                        line << "[pour_rails] sweep " << sweep_index << " seed " << seed
                             << " retry round " << (round + 1) << ": shut pins still blocked, aborting retry";
                        log_line(line.str());
                        break;
                    }
                    {
                        std::ostringstream line;
                        line << "[pour_rails] sweep " << sweep_index << " seed " << seed
                             << ": route_ready round " << (round + 1) << " start";
                        log_line(line.str());
                    }
                    const auto retry_judged_at = std::chrono::steady_clock::now();
                    const Readiness retry_ready = route_ready(retry_planned, project, setup, ready_workers);
                    const double retry_ready_dt = std::chrono::duration<double>(std::chrono::steady_clock::now() - retry_judged_at).count();
                    run.judging += retry_ready_dt;
                    {
                        std::ostringstream line;
                        line << std::fixed << std::setprecision(1)
                             << "[pour_rails] sweep " << sweep_index << " seed " << seed
                             << ": route_ready round " << (round + 1) << " "
                             << (retry_ready.ready() ? std::string("PASS") : "FAIL(" + std::to_string(retry_ready.findings()) + ")")
                             << " (" << retry_ready_dt << "s, pairs=" << retry_ready.pairs_seconds << "s, ways=" << retry_ready.ways_seconds << "s)";
                        log_line(line.str());
                    }
                    cur_ready = retry_ready;
                    if (retry_ready.ready() || retry_ready.findings() < run.ready->findings()) {
                        run.tracks = std::move(retry);
                        run.planned = std::move(retry_planned);
                        run.ready = retry_ready;
                        run.trial.held = run.ready->ready();
                    }
                    if (run.ready->ready()) break;
                }
            }
        };
        sweep.choice = choose_power_seed(seed_count, [&](std::uint64_t idx) {
            SeedRun& run = runs[static_cast<std::size_t>(idx)];
            judge_seed(run);
            sweep.variants.push_back(run.variant);
            sweep.laid.push_back(std::move(run.laid));
            sweep.planned.push_back(std::move(run.planned));
            sweep.tracks.push_back(std::move(run.tracks));
            sweep.ready.push_back(std::move(run.ready));
            sweep.planning.push_back(run.planning);
            sweep.judging.push_back(run.judging);
            sweep.faults.push_back(run.fault);
            PowerSeedTrial trial = run.trial;
            trial.seed = idx;
            if (sweep.tracks.back().tried && sweep.tracks.back().refused != no_net) {
                if (!sweep.bare) {
                    std::set<int> leading;
                    sweep.bare = laid_in_order(board_text, board, project, setup, off, leading);
                }
                trial.last = sweep.bare->refused != no_net;
            }
            return trial;
        });
        for (std::size_t i = 0; i < sweep.choice.tried.size(); ++i)
            sweep.choice.tried[i].seed = seed_list[i];
        const PowerSeedTrial& best = sweep.choice.tried[sweep.choice.kept];
        if (best.ample && best.held) break;
        const bool bare_refused = sweep.bare && sweep.bare->refused != no_net;
        const TrackLaying& laying = bare_refused ? *sweep.bare : sweep.tracks[sweep.choice.kept];
        if (laying.refused != no_net) {
            int culprit = laying.refused;
            if (bare_refused && unchecked.size() == 1 && moved.count(unchecked.front()) != 0 &&
                bare_checked.count(laying.refused) != 0)
                culprit = unchecked.front();
            if (!bare_refused && laying.sensed.count(culprit) != 0 && tracked.count(culprit) == 0 &&
                moved.count(culprit) == 0 && poured.count(culprit) == 0) {
                const std::optional<std::pair<int, MovedRail>> move_sense =
                    move_sensed_pour_to_tracks(board, rail_class, sweep.laid[sweep.choice.kept].plans, sweeps.size() - 1, culprit);
                if (move_sense) {
                    {
                        std::ostringstream line;
                        line << std::fixed << std::setprecision(3)
                             << "[pour_rails] sweep " << sweep_index << ": moved poured rail " << named(culprit)
                             << " to outer copper after planned sense-track refusal (pour="
                             << layout::to_mm(move_sense->second.rail.pour) << " mm, track="
                             << layout::to_mm(move_sense->second.rail.track) << " mm)";
                        log_line(line.str());
                    }
                    moved.insert(*move_sense);
                    continue;
                }
            }
            if ((tracked.count(culprit) == 0 && moved.count(culprit) == 0) || poured.count(culprit) != 0) break;
            moved.erase(culprit);
            const std::string reason =
                culprit == laying.refused
                    ? laying.why
                    : "even on the board before any power plan: conflicts with " + named(laying.refused) + " (" + laying.why + ")";
            poured.emplace(culprit, reason);
            const std::map<int, TrackedRail> updated_off = compute_off();
            if (sweeps.size() >= 2 && same_off_nets(updated_off, sweeps[sweeps.size() - 2].off)) {
                std::set<int> poured_nets;
                for (const auto& entry : poured) poured_nets.insert(entry.first);
                const Sweep& prev = sweeps[sweeps.size() - 2];
                const std::optional<std::pair<int, MovedRail>> more =
                    moved_to_tracks(board, rail_class, prev.laid[prev.choice.kept].plans, sweeps.size() - 2, poured_nets);
                if (!more || !moved.insert(*more).second) break;
            }
            continue;
        }
        if (best.ample) break;
        const std::optional<std::pair<int, MovedRail>> more = moved_to_tracks(board, rail_class, sweep.laid[sweep.choice.kept].plans, sweeps.size() - 1, [&] {
            std::set<int> kept_on;
            for (const auto& entry : poured) kept_on.insert(entry.first);
            return kept_on;
        }());
        if (!more) break;
        moved.insert(*more);
    }
    std::size_t best_sweep_idx = sweeps.size() - 1;
    {
        const Sweep& back = sweeps.back();
        const PowerSeedTrial& back_chosen = back.choice.tried[back.choice.kept];
        if (!(back_chosen.ample && back_chosen.held)) {
            const auto sweep_rank = [](const Sweep& s) {
                const PowerSeedTrial& t = s.choice.tried[s.choice.kept];
                const bool fault_free = s.faults[s.choice.kept].empty();
                const bool bare_bad = s.bare && s.bare->refused != no_net;
                const TrackLaying& lay = bare_bad ? *s.bare : s.tracks[s.choice.kept];
                const bool ample_no_refusal = t.ample && lay.refused == no_net;
                const std::size_t findings = s.ready[s.choice.kept] ? s.ready[s.choice.kept]->findings() : std::numeric_limits<std::size_t>::max();
                return std::make_tuple(!fault_free, !ample_no_refusal, !t.ample, t.missing, findings);
            };
            best_sweep_idx = 0;
            auto best_rank = sweep_rank(sweeps[0]);
            for (std::size_t i = 1; i < sweeps.size(); ++i) {
                const auto rank = sweep_rank(sweeps[i]);
                if (rank < best_rank) {
                    best_rank = rank;
                    best_sweep_idx = i;
                }
            }
        }
    }
    const Sweep& last = sweeps[best_sweep_idx];
    const std::map<int, MovedRail>& kept_moved = last.moved;
    const std::map<int, std::string>& kept_poured = last.poured;
    const PowerSeedChoice& choice = last.choice;
    const PowerSeedTrial& chosen = choice.tried[choice.kept];
    const LaidPower& kept = last.laid[choice.kept];
    const bool hopeless = last.bare && last.bare->refused != no_net;
    const TrackLaying& laying = hopeless ? *last.bare : last.tracks[choice.kept];
    const std::string where = hopeless ? " cannot be laid even on the board before any power plan, so no power seed can lay it: " : " cannot be laid on its planned board: ";
    const std::optional<Readiness>& readiness = last.ready[choice.kept];
    const std::string& own_fault_kept = last.faults[choice.kept];
    RailPours out{chosen.held ? last.planned[choice.kept] : planned_text(board_text, board, kept, own_fault_kept.empty()), {}, chosen.ample && chosen.held, chosen.seed, choice.tried.size(), power_seeds, chosen.missing, {}, chosen.ample && chosen.held ? readiness : std::optional<Readiness>{}};
    std::ostringstream text;
    text << std::fixed << std::setprecision(3);
    if (chosen.ample && chosen.held)
        text << "POWER SEEDS: kept power seed " << chosen.seed << ", the first of the " << power_seeds << " asked for whose plane is wide enough everywhere, whose rails left to tracks are laid and whose board is route ready ("
             << out.tried << " tried)";
    else if (!own_fault_kept.empty())
        text << "POWER SEEDS: FAILED: kept power seed " << chosen.seed << " of the " << power_seeds << " asked for, whose own planned copper breaks a rule, so that copper is not handed on: " << own_fault_kept;
    else if (laying.refused != no_net && laying.sensed.count(laying.refused) != 0)
        text << "POWER SEEDS: FAILED: kept power seed " << chosen.seed << " of the " << power_seeds << " asked for, and the sense tracks of " << named(laying.refused) << where << laying.why;
    else if (laying.refused != no_net)
        text << "POWER SEEDS: FAILED: kept power seed " << chosen.seed << " of the " << power_seeds << " asked for, and the copper of the rail " << named(laying.refused)
             << where << laying.why << "; nor can it have a pour";
    else if (chosen.ample && readiness)
        text << "POWER SEEDS: FAILED: no power seed of the " << power_seeds << " asked for leaves its planned board route ready with its rails' copper in place; kept power seed " << chosen.seed << ", whose route readiness check finds "
             << readiness->findings() << " findings: " << unready_text(*readiness);
    else
        text << "POWER SEEDS: none of the " << power_seeds << " power seeds asked for gives a plane wide enough everywhere; kept power seed " << chosen.seed << ", the one with the least copper missing ("
             << layout::to_mm(chosen.missing) << " mm in all)";
    if (!kept_moved.empty()) text << ", after " << kept_moved.size() << " rails the power layer could not carry were moved to tracks on outer copper";
    if (!kept_poured.empty()) text << ", after " << kept_poured.size() << " rails whose tracks could not be laid were given a pour";
    out.outcome = text.str();
    text << "\n  power seed 0 is the reference planner; a power seed above 0 draws the order the rails are laid and settled in (A9), the order they are given a power layer and offered another (A10), the growth of the "
            "sharing charge (A11) and how much dearer a tight cell is (A12), each a SplitMix64 draw of the power seed and the axis; seeds are tried from 0 up and the first plane wide enough everywhere, whose rails "
            "left to tracks are laid on it and whose board is then route ready, is kept; else the one with the least copper missing, one whose rails are laid and route ready before one that is not, the lower seed on a tie\n";
    for (const auto& constant : splitmix_registry) text << "  constant " << constant.name << " = " << constant.value << ": " << constant.basis << "\n";
    for (const auto& constant : constants::power_seed_registry) text << "  constant " << constant.name << " = " << constant.value << ": " << constant.basis << "\n";
    for (const NamedConstant& constant : {constants::press_spread, constants::pinch_spread}) text << "  constant " << constant.name << " = " << constant.value << ": " << constant.basis << "\n";
    std::ostringstream timing;
    for (std::size_t round = 0; round < sweeps.size(); ++round) {
        const Sweep& sweep = sweeps[round];
        if (sweeps.size() > 1)
            text << "sweep " << round << (round == 0 ? ": every rail on the power layer but those left to tracks\n" : ": with the rails moved to tracks and given a pour in the sweeps before\n");
        text << "power seed | sharing growth | tight cell | copper missing mm | outcome | rails left to tracks | route ready\n";
        for (std::size_t index = 0; index < sweep.choice.tried.size(); ++index) {
            const PowerSeedTrial& trial = sweep.choice.tried[index];
            const TrackLaying& tracks = sweep.tracks[index];
            text << trial.seed << " | " << sweep.variants[index].press << " | " << sweep.variants[index].pinch << " | " << layout::to_mm(trial.missing) << " | "
                 << (trial.ample ? std::string("wide enough everywhere") : "TOO NARROW: " + narrow_rails(board, sweep.laid[index])) << " | ";
            if (!sweep.faults[index].empty()) text << "ITS OWN COPPER BREAKS A RULE, " << sweep.faults[index];
            else if (!tracks.tried) text << "not laid, as the plane is too narrow";
            else if (tracks.nets.empty() && tracks.refused == no_net) text << "none";
            else if (tracks.refused != no_net) text << "NOT LAID: " << named(tracks.refused) << ": " << tracks.why;
            else text << "laid";
            text << " | ";
            if (!sweep.ready[index]) text << "not checked";
            else if (sweep.ready[index]->ready()) text << "ready";
            else text << "NOT READY: " << sweep.ready[index]->findings() << " findings: " << unready_text(*sweep.ready[index]);
            text << (index == sweep.choice.kept ? " (kept)" : "") << "\n";
            timing << (sweeps.size() > 1 ? "sweep " + std::to_string(round) + " " : std::string()) << "power seed " << trial.seed << ": " << std::fixed << std::setprecision(1) << sweep.planning[index] << " s planning the pours, "
                   << sweep.tracks[index].seconds << " s laying the tracks, " << sweep.judging[index] << " s checking readiness" << (index == sweep.choice.kept ? " (kept)" : "") << "\n";
        }
    }
    if (!tracked.empty())
        text << "RAILS LEFT TO TRACKS: a rail whose stated current is all drawn at one pin carries it along one path, where a pour divides nothing; where its pour would have to be wider than a "
                "track sized for the same current by the same IPC-2221 table on outer copper, or than its class width, it gets no power layer and its tracks are laid here, on the planned board, "
                "before any other net, and kept as planned copper the router does not move; a rail whose tracks cannot be laid is given a pour\n";
    for (const auto& [net, rail] : tracked)
        text << "  " << named(net) << ": " << rail.amps << " A drawn at " << rail.pin << ", " << layout::to_mm(rail.pour) << " mm of pour against a " << layout::to_mm(rail.track) << " mm track"
             << (kept_poured.count(net) != 0 ? "; given a pour, as its tracks could not be laid: " + kept_poured.at(net) : std::string()) << "\n";
    if (!kept_moved.empty())
        text << "RAILS MOVED TO OUTER COPPER: of the rails that the kept power seed of a sweep leaves narrower on their power layer than their current needs there, the one with the most width missing, if its whole current, the larger of what "
                "its pins feed and what they draw, which bounds the current along any stretch of a track tree between them, needs a narrower track on outer copper by the same IPC-2221 table (or its "
                "class width, when wider), gets no power layer; its tracks are laid here with the rails left to tracks, the route check measures them, and the power seeds are planned again without it\n";
    for (const auto& [net, rail] : kept_moved)
        text << "  " << named(net) << " (sweep " << rail.sweep << "): " << layout::to_mm(rail.room) << " mm on " << board.rules.layers[rail.layer].name << " where "
             << layout::to_mm(rail.rail.pour) << " mm is needed; " << rail.rail.amps << " A from " << rail.rail.pin << " needs a " << layout::to_mm(rail.rail.track) << " mm track on outer copper\n";
    if (hopeless)
        text << "LAID BEFORE ANY POWER PLAN: the same rails and sense tracks laid on the board as it was handed to the planner, with no pour and no pin drop, which every power seed only adds copper to: "
             << named(laying.refused) << ": " << laying.why << "\n";
    const TrackLaying& planned_laying = last.tracks[choice.kept];
    if (!planned_laying.nets.empty()) {
        text << "PLANNED RAIL COPPER: the tracks and vias of the rails off the power layer, with their sense tracks, then the sense tracks of every other net, each taken on its own track to the pad it senses at, "
                "laid by the router on the planned board of the kept power seed with its pours and pin drops in place, before any other net, the rails needing the widest track first, each track as wide as its current needs; "
                "the router keeps this copper as it is, and the route check finds no fault in it, open nets aside, that the bare planned board does not have\n";
        for (const NetOutcome& net : planned_laying.nets)
            text << "  " << named(net.net) << ": " << (planned_laying.sensed.count(net.net) != 0 ? std::to_string(net.joined) + " of " + std::to_string(net.links) + " sense tracks, its other connections left to the router" : std::to_string(net.joined) + " of " + std::to_string(net.links) + " connections") << ", " << std::setprecision(1) << net.length / layout::constants::nano_scale.value << " mm of track, "
                 << net.vias << " vias" << std::setprecision(3) << (net.failure.empty() ? std::string() : ", " + net.failure) << "\n";
    }
    out.report = text.str();
    for (const PowerPlan& plan : kept.plans) out.report += plan.summary(board);
    std::vector<PinDrop> drops;
    for (const PowerPlan& plan : kept.plans) drops.insert(drops.end(), plan.drops.begin(), plan.drops.end());
    drops.insert(drops.end(), kept.extra_drops.begin(), kept.extra_drops.end());
    if (!drops.empty()) out.report += drop_summary(board, drops);
    if (!kept.moves.empty())
        out.report += "RAILS MOVED BETWEEN POWER LAYERS: a rail whose pour came out too narrow, or a neighbour over the same ground, is tried on another power layer and stays there when less copper is missing\n" + kept.moves;
    if (!kept.splits.empty()) out.report += "RAILS SPLIT ACROSS PARALLEL POWER LAYERS:\n" + kept.splits;
    if (readiness) out.report += std::string("ROUTE READINESS OF THE KEPT POWER SEED, with its pours, pin drops and rail copper in place: ") + (readiness->ready() ? "ROUTE READY: PASS" : "ROUTE READY: FAIL, " + unready_text(*readiness)) + "\n";
    out.timing = timing.str();
    populate_rail_lists(out, kept_moved, kept_poured, last.off);
    return out;
}

RunSetup read_setup(const JsonNode& root) {
    const JsonNode* schema = object_field(root, "schema");
    if (!schema || schema->string_value != setup_schema) throw RouteError(std::string("route setup: schema must be ") + setup_schema);
    reject_unknown_keys(root, {"schema", "pitch_mm", "passes", "search_budget", "route_seeds", "pairs_only", "via_in_pad", "reference_nets", "class_layers", "net_layers", "net_min_track_mm", "bulk_rails", "pin_current_a", "pair_skew_mm", "pairs", "continuous_reference", "taps", "bus_match"}, "route setup");
    const auto number = [&](const char* key) {
        const JsonNode* found = object_field(root, key);
        if (!found || found->kind != JsonKind::Number || found->number_value <= 0) throw RouteError(std::string("route setup: '") + key + "' must be a positive number");
        return found->number_value;
    };
    RunSetup setup;
    setup.search.pitch = layout::to_nm(number("pitch_mm"));
    setup.search.budget = static_cast<std::size_t>(number("search_budget"));
    setup.passes = static_cast<std::size_t>(number("passes"));
    const double orders = number("route_seeds");
    if (orders != std::floor(orders)) throw RouteError("route setup: 'route_seeds' must be a whole number of at least one: the orders of the nets a board is routed in when the first leaves anything open or faulty");
    setup.orders = static_cast<std::size_t>(orders);
    const JsonNode* only = object_field(root, "pairs_only");
    if (!only || only->kind != JsonKind::Bool) throw RouteError("route setup: 'pairs_only' must be true or false");
    setup.pairs_only = only->bool_value;
    const JsonNode* padded = object_field(root, "via_in_pad");
    if (!padded || padded->kind != JsonKind::Bool) throw RouteError("route setup: 'via_in_pad' must be true or false: whether the fabricator fills and caps vias, so that one may stand in a pad");
    setup.pad_vias = padded->bool_value;
    const JsonNode* references = object_field(root, "reference_nets");
    if (!references || references->kind != JsonKind::Array) throw RouteError("route setup: 'reference_nets' must list the nets of the ground planes, whose currents are returns and are not measured as rails");
    for (const JsonNode& name : references->array_value) {
        if (name.kind != JsonKind::String) throw RouteError("route setup: 'reference_nets' must list net names");
        setup.references.push_back(name.string_value);
    }
    const JsonNode* kept = object_field(root, "class_layers");
    if (!kept || kept->kind != JsonKind::Object) throw RouteError("route setup: 'class_layers' must be an object naming, for each net class kept to certain layers, those layers; empty when none is");
    for (const auto& [name, layers] : kept->object_value) {
        if (layers.kind != JsonKind::Array || layers.array_value.empty()) throw RouteError("route setup: class_layers '" + name + "' must list at least one layer");
        for (const JsonNode& layer : layers.array_value) {
            if (layer.kind != JsonKind::String) throw RouteError("route setup: class_layers '" + name + "' must list layer names");
            setup.class_layers[name].push_back(layer.string_value);
        }
    }
    const JsonNode* amps = object_field(root, "pin_current_a");
    if (!amps || amps->kind != JsonKind::Object)
        throw RouteError("route setup: 'pin_current_a' must be an object giving, for each pin named REFERENCE.PAD, the amperes it feeds into its net (positive) or draws from it (negative); empty when none is stated");
    for (const auto& [name, value] : amps->object_value) {
        if (value.kind != JsonKind::Number || value.number_value == 0) throw RouteError("route setup: pin_current_a '" + name + "' must be a number of amperes other than zero");
        setup.pin_current[name] = value.number_value;
    }
    const JsonNode* skews = object_field(root, "pair_skew_mm");
    if (!skews || skews->kind != JsonKind::Object)
        throw RouteError("route setup: 'pair_skew_mm' must be an object giving, for either net of a pair, the most its two tracks may differ in length; empty when no pair is matched");
    for (const auto& [name, value] : skews->object_value) {
        if (value.kind != JsonKind::Number || value.number_value <= 0) throw RouteError("route setup: pair_skew_mm '" + name + "' must be a positive length in millimetres");
        setup.pair_skew[name] = layout::to_nm(value.number_value);
    }
    const JsonNode* declared = object_field(root, "pairs");
    if (!declared || declared->kind != JsonKind::Array)
        throw RouteError("route setup: 'pairs' must list the differential pairs the circuits declare, each as the names of its two nets; empty when the board has none");
    for (const JsonNode& pair : declared->array_value) {
        if (pair.kind != JsonKind::Array || pair.array_value.size() != 2 || pair.array_value[0].kind != JsonKind::String || pair.array_value[1].kind != JsonKind::String)
            throw RouteError("route setup: each row of 'pairs' must be the names of the two nets of one pair");
        setup.pairs.emplace_back(pair.array_value[0].string_value, pair.array_value[1].string_value);
    }
    const JsonNode* bound = object_field(root, "continuous_reference");
    if (!bound || bound->kind != JsonKind::Array)
        throw RouteError("route setup: 'continuous_reference' must be a list of the nets whose tracks may not cross from one pour of their reference plane to another; empty when no net is held to that");
    for (const JsonNode& name : bound->array_value) {
        if (name.kind != JsonKind::String) throw RouteError("route setup: 'continuous_reference' must list net names");
        setup.bound.push_back(name.string_value);
    }
    const JsonNode* taps = object_field(root, "taps");
    if (!taps || taps->kind != JsonKind::Object)
        throw RouteError("route setup: 'taps' must be an object giving, for each pin that senses at another pin of its net, that other pin, both as REFERENCE.PAD; empty when no pin senses");
    for (const auto& [name, value] : taps->object_value) {
        if (value.kind != JsonKind::String || value.string_value.empty()) throw RouteError("route setup: taps '" + name + "' must name the pad it senses at");
        setup.taps[name] = value.string_value;
    }
    if (const JsonNode* matched = object_field(root, "bus_match")) {
        if (matched->kind != JsonKind::Array)
            throw RouteError("route setup: 'bus_match' must be a list of bus length-matching groups");
        for (const JsonNode& entry : matched->array_value) {
            if (entry.kind != JsonKind::Object) throw RouteError("route setup: each entry of 'bus_match' must be an object");
            reject_unknown_keys(entry, {"name", "tolerance_mm", "members"}, "route setup bus_match");
            const JsonNode* gname = object_field(entry, "name");
            const JsonNode* gtol = object_field(entry, "tolerance_mm");
            const JsonNode* gmembers = object_field(entry, "members");
            if (!gname || gname->kind != JsonKind::String || gname->string_value.empty())
                throw RouteError("route setup: bus_match 'name' must be a non-empty string");
            if (!gtol || gtol->kind != JsonKind::Number || gtol->number_value <= 0)
                throw RouteError("route setup: bus_match 'tolerance_mm' must be a positive length in millimetres");
            if (!gmembers || gmembers->kind != JsonKind::Array || gmembers->array_value.size() < 2)
                throw RouteError("route setup: bus_match 'members' must list at least two members");
            BusMatchRule rule{gname->string_value, layout::to_nm(gtol->number_value), {}};
            for (const JsonNode& member : gmembers->array_value) {
                if (member.kind != JsonKind::Array || member.array_value.empty())
                    throw RouteError("route setup: each member of bus_match '" + rule.name + "' must be a non-empty list of net names");
                std::vector<std::string> nets;
                for (const JsonNode& net : member.array_value) {
                    if (net.kind != JsonKind::String || net.string_value.empty())
                        throw RouteError("route setup: bus_match '" + rule.name + "' members must list net names");
                    nets.push_back(net.string_value);
                }
                rule.members.push_back(std::move(nets));
            }
            setup.bus_match.push_back(std::move(rule));
        }
    }
    if (const JsonNode* kept_nets = object_field(root, "net_layers")) {
        if (kept_nets->kind != JsonKind::Object)
            throw RouteError("route setup: 'net_layers' must be an object naming, for each net kept to certain layers, those layers");
        for (const auto& [name, layers] : kept_nets->object_value) {
            if (layers.kind != JsonKind::Array || layers.array_value.empty())
                throw RouteError("route setup: net_layers '" + name + "' must list at least one layer");
            for (const JsonNode& layer : layers.array_value) {
                if (layer.kind != JsonKind::String)
                    throw RouteError("route setup: net_layers '" + name + "' must list layer names");
                setup.net_layers[name].push_back(layer.string_value);
            }
        }
    }
    if (const JsonNode* min_tracks = object_field(root, "net_min_track_mm")) {
        if (min_tracks->kind != JsonKind::Object)
            throw RouteError("route setup: 'net_min_track_mm' must be an object giving, for each net, its minimum track width in millimetres");
        for (const auto& [name, value] : min_tracks->object_value) {
            if (value.kind != JsonKind::Number || value.number_value <= 0)
                throw RouteError("route setup: net_min_track_mm '" + name + "' must be a positive width in millimetres");
            setup.net_min_track[name] = layout::to_nm(value.number_value);
        }
    }
    if (const JsonNode* bulk = object_field(root, "bulk_rails")) {
        if (bulk->kind != JsonKind::Array)
            throw RouteError("route setup: 'bulk_rails' must list bulk power rail net names");
        for (const JsonNode& name : bulk->array_value) {
            if (name.kind != JsonKind::String || name.string_value.empty())
                throw RouteError("route setup: 'bulk_rails' must list non-empty net names");
            setup.bulk_rails.insert(name.string_value);
        }
    }
    return setup;
}

std::string setup_text(const RunSetup& setup) {
    std::ostringstream out;
    out << std::setprecision(std::numeric_limits<double>::max_digits10);
    const auto quoted = [](const std::string& text) {
        std::string result = "\"";
        for (const char letter : text) {
            if (letter == '"' || letter == '\\') result += '\\';
            result += letter;
        }
        return result + "\"";
    };
    out << "{\n \"schema\": \"" << setup_schema << "\",\n \"pitch_mm\": " << layout::to_mm(setup.search.pitch) << ",\n \"passes\": " << setup.passes << ",\n \"search_budget\": "
        << setup.search.budget << ",\n \"route_seeds\": " << setup.orders << ",\n \"pairs_only\": " << (setup.pairs_only ? "true" : "false") << ",\n \"via_in_pad\": " << (setup.pad_vias ? "true" : "false") << ",\n \"reference_nets\": [";
    for (std::size_t index = 0; index < setup.references.size(); ++index) out << (index ? ", " : "") << quoted(setup.references[index]);
    out << "],\n \"class_layers\": {";
    bool first = true;
    for (const auto& kept : setup.class_layers) {
        out << (first ? "\n  " : ",\n  ") << quoted(kept.first) << ": [";
        for (std::size_t index = 0; index < kept.second.size(); ++index) out << (index ? ", " : "") << quoted(kept.second[index]);
        out << "]";
        first = false;
    }
    out << (first ? "" : "\n ") << "},\n \"pin_current_a\": {";
    first = true;
    for (const auto& pin : setup.pin_current) {
        out << (first ? "\n  " : ",\n  ") << quoted(pin.first) << ": " << pin.second;
        first = false;
    }
    out << (first ? "" : "\n ") << "},\n \"pair_skew_mm\": {";
    first = true;
    for (const auto& pair : setup.pair_skew) {
        out << (first ? "\n  " : ",\n  ") << quoted(pair.first) << ": " << layout::to_mm(pair.second);
        first = false;
    }
    out << (first ? "" : "\n ") << "},\n \"pairs\": [";
    for (std::size_t index = 0; index < setup.pairs.size(); ++index)
        out << (index ? "," : "") << "\n  [" << quoted(setup.pairs[index].first) << ", " << quoted(setup.pairs[index].second) << "]";
    out << (setup.pairs.empty() ? "" : "\n ") << "],\n \"continuous_reference\": [";
    for (std::size_t index = 0; index < setup.bound.size(); ++index) out << (index ? ", " : "") << quoted(setup.bound[index]);
    out << "],\n \"taps\": {";
    first = true;
    for (const auto& tap : setup.taps) {
        out << (first ? "\n  " : ",\n  ") << quoted(tap.first) << ": " << quoted(tap.second);
        first = false;
    }
    out << (first ? "" : "\n ") << "}";
    if (!setup.bus_match.empty()) {
        out << ",\n \"bus_match\": [";
        for (std::size_t index = 0; index < setup.bus_match.size(); ++index) {
            const BusMatchRule& rule = setup.bus_match[index];
            out << (index ? "," : "") << "\n  {\"name\": " << quoted(rule.name) << ", \"tolerance_mm\": " << layout::to_mm(rule.tolerance) << ", \"members\": [";
            for (std::size_t mi = 0; mi < rule.members.size(); ++mi) {
                out << (mi ? ", [" : "[");
                for (std::size_t ni = 0; ni < rule.members[mi].size(); ++ni)
                    out << (ni ? ", " : "") << quoted(rule.members[mi][ni]);
                out << "]";
            }
            out << "]}";
        }
        out << "\n ]";
    }
    if (!setup.net_layers.empty()) {
        out << ",\n \"net_layers\": {";
        first = true;
        for (const auto& kept : setup.net_layers) {
            out << (first ? "\n  " : ",\n  ") << quoted(kept.first) << ": [";
            for (std::size_t index = 0; index < kept.second.size(); ++index) out << (index ? ", " : "") << quoted(kept.second[index]);
            out << "]";
            first = false;
        }
        out << "\n }";
    }
    if (!setup.net_min_track.empty()) {
        out << ",\n \"net_min_track_mm\": {";
        first = true;
        for (const auto& entry : setup.net_min_track) {
            out << (first ? "\n  " : ",\n  ") << quoted(entry.first) << ": " << layout::to_mm(entry.second);
            first = false;
        }
        out << "\n }";
    }
    if (!setup.bulk_rails.empty()) {
        out << ",\n \"bulk_rails\": [";
        first = true;
        for (const std::string& name : setup.bulk_rails) {
            out << (first ? "" : ", ") << quoted(name);
            first = false;
        }
        out << "]";
    }
    out << "\n}\n";
    return out.str();
}

void state_currents(Board& board, const std::map<std::string, double>& amps) {
    for (const auto& stated : amps) {
        if (std::none_of(board.fixed.begin(), board.fixed.end(), [&](const Item& item) { return item.kind == ItemKind::pad && item.owner == stated.first; }))
            throw RouteError("route: a current is stated for the pin " + stated.first + ", which the board does not have");
        board.pin_current[stated.first] = stated.second;
    }
}



void state_references(Board& board, const std::vector<std::string>& names) {
    for (const std::string& name : names) {
        const auto found = std::find_if(board.nets.begin(), board.nets.end(), [&](const Net& net) { return net.name == name; });
        if (found == board.nets.end()) throw RouteError("route setup: reference_nets names " + name + ", which the board does not have");
        board.references.insert(static_cast<int>(found - board.nets.begin()));
    }
}

void state_taps(Board& board, const std::map<std::string, std::string>& taps) {
    for (const auto& tap : taps) {
        const auto pad_of = [&](const std::string& name) {
            return std::find_if(board.fixed.begin(), board.fixed.end(), [&](const Item& item) { return item.kind == ItemKind::pad && item.owner == name; });
        };
        const auto from = pad_of(tap.first), onto = pad_of(tap.second);
        if (from == board.fixed.end() || onto == board.fixed.end()) throw RouteError("route setup: taps names " + tap.first + " and " + tap.second + ", and the board does not have both");
        if (from->net != onto->net || from->net == no_net) throw RouteError("route setup: taps joins " + tap.first + " to " + tap.second + ", which are not on one net");
        board.taps[tap.first] = tap.second;
    }
}

void keep_to_layers(Board& board, const RunSetup& setup) {
    state_taps(board, setup.taps);
    board.rules.pad_vias = setup.pad_vias;
    for (const std::string& name : setup.bound) {
        const auto net = std::find_if(board.nets.begin(), board.nets.end(), [&](const Net& candidate) { return candidate.name == name; });
        if (net == board.nets.end()) throw RouteError("route setup: continuous_reference names the net " + name + ", which the board does not have");
        net->bound = true;
    }
    for (const auto& matched : setup.pair_skew) {
        const auto net = std::find_if(board.nets.begin(), board.nets.end(), [&](const Net& candidate) { return candidate.name == matched.first; });
        if (net == board.nets.end()) throw RouteError("route setup: pair_skew_mm names the net " + matched.first + ", which the board does not have");
        if (board.rules.classes[net->net_class].pair_width <= 0) throw RouteError("route setup: pair_skew_mm names " + matched.first + ", whose class is not a class of pairs");
        board.pair_skew[matched.first] = matched.second;
    }
    std::set<int> paired;
    for (const auto& [positive, negative] : setup.pairs) {
        const auto index_of = [&](const std::string& name) {
            const auto net = std::find_if(board.nets.begin(), board.nets.end(), [&](const Net& candidate) { return candidate.name == name; });
            if (net == board.nets.end()) throw RouteError("route setup: pairs names the net " + name + ", which the board does not have");
            return static_cast<int>(net - board.nets.begin());
        };
        const int one = index_of(positive), two = index_of(negative);
        if (one == two) throw RouteError("route setup: pairs pairs the net " + positive + " with itself");
        if (!paired.insert(one).second || !paired.insert(two).second) throw RouteError("route setup: pairs names " + positive + " or " + negative + " in more than one pair");
        const std::size_t klass = board.nets[static_cast<std::size_t>(one)].net_class;
        if (board.nets[static_cast<std::size_t>(two)].net_class != klass)
            throw RouteError("route setup: the pair " + positive + " / " + negative + " has its two nets in the net classes " + board.rules.classes[klass].name + " and " +
                             board.rules.classes[board.nets[static_cast<std::size_t>(two)].net_class].name + ", and one pair is laid to one class's geometry");
        if (board.rules.classes[klass].pair_width <= 0 || board.rules.classes[klass].pair_gap <= 0)
            throw RouteError("route setup: the pair " + positive + " / " + negative + " is in the net class " + board.rules.classes[klass].name + ", which states no pair width and gap");
        board.pairs.insert({std::min(one, two), std::max(one, two)});
    }
    board.bus_matches.clear();
    for (const BusMatchRule& rule : setup.bus_match) {
        if (rule.tolerance <= 0 || rule.members.size() < 2) continue;
        BusMatchGroup group{rule.name, rule.tolerance, {}};
        for (const std::vector<std::string>& member : rule.members) {
            std::vector<int> ids;
            for (const std::string& name : member) {
                const auto net = std::find_if(board.nets.begin(), board.nets.end(), [&](const Net& candidate) { return candidate.name == name; });
                if (net == board.nets.end()) throw RouteError("route setup: bus_match names the net " + name + ", which the board does not have");
                ids.push_back(static_cast<int>(net - board.nets.begin()));
            }
            if (!ids.empty()) group.members.push_back(std::move(ids));
        }
        if (group.members.size() >= 2) board.bus_matches.push_back(std::move(group));
    }
    for (const auto& kept : setup.class_layers) {
        const std::string& name = kept.first;
        const std::vector<std::string>& layers = kept.second;
        const auto entry = std::find_if(board.rules.classes.begin(), board.rules.classes.end(), [&](const NetClass& candidate) { return candidate.name == name; });
        if (entry == board.rules.classes.end()) throw RouteError("route setup: class_layers names the net class " + name + ", which the board does not have");
        entry->layers.assign(board.rules.layers.size(), 0);
        for (const std::string& layer : layers) {
            const auto found = std::find_if(board.rules.layers.begin(), board.rules.layers.end(), [&](const Layer& candidate) { return candidate.name == layer; });
            if (found == board.rules.layers.end()) throw RouteError("route setup: class_layers of " + name + " names the layer " + layer + ", which the board does not have");
            if (found->kind != LayerKind::signal) throw RouteError("route setup: class_layers of " + name + " names " + layer + ", which carries a plane and no tracks");
            entry->layers[static_cast<std::size_t>(found - board.rules.layers.begin())] = 1;
        }
    }
    for (const auto& kept : setup.net_layers) {
        const std::string& name = kept.first;
        const std::vector<std::string>& layers = kept.second;
        const auto net = std::find_if(board.nets.begin(), board.nets.end(), [&](const Net& candidate) { return candidate.name == name; });
        if (net == board.nets.end()) throw RouteError("route setup: net_layers names the net " + name + ", which the board does not have");
        if (layers.empty()) throw RouteError("route setup: net_layers of " + name + " must list at least one layer");
        net->layers.assign(board.rules.layers.size(), 0);
        for (const std::string& layer : layers) {
            const auto found = std::find_if(board.rules.layers.begin(), board.rules.layers.end(), [&](const Layer& candidate) { return candidate.name == layer; });
            if (found == board.rules.layers.end()) throw RouteError("route setup: net_layers of " + name + " names the layer " + layer + ", which the board does not have");
            if (found->kind != LayerKind::signal) throw RouteError("route setup: net_layers of " + name + " names " + layer + ", which carries a plane and no tracks");
            net->layers[static_cast<std::size_t>(found - board.rules.layers.begin())] = 1;
        }
    }
    for (const auto& entry : setup.net_min_track) {
        const std::string& name = entry.first;
        const Nm width = entry.second;
        if (width <= 0) throw RouteError("route setup: net_min_track of " + name + " must be a positive width");
        const auto net = std::find_if(board.nets.begin(), board.nets.end(), [&](const Net& candidate) { return candidate.name == name; });
        if (net == board.nets.end()) throw RouteError("route setup: net_min_track names the net " + name + ", which the board does not have");
        net->min_track = std::max(net->min_track, width);
    }
    for (const std::string& name : setup.bulk_rails) {
        const auto net = std::find_if(board.nets.begin(), board.nets.end(), [&](const Net& candidate) { return candidate.name == name; });
        if (net == board.nets.end()) throw RouteError("route setup: bulk_rails names the net " + name + ", which the board does not have");
        net->bulk = true;
    }
}

std::string with_copper(const std::string& board_text, const Board& board, const std::vector<Item>& copper) { return copper_into(board_text, board, copper, routed_family); }

int explain(const World& world, const RunSetup& setup, const std::string& owner) {
    const Board& board = world.board();
    constexpr std::array<int, 8> step_x{1, 1, 0, -1, -1, -1, 0, 1}, step_y{0, 1, 1, 1, 0, -1, -1, -1};
    constexpr int reach_steps = 60;
    constexpr Nm explain_step = 1000;
    for (std::size_t id = 0; id < board.fixed.size(); ++id) {
        const Item& pad = board.fixed[id];
        if (pad.owner != owner || pad.net == no_net) continue;
        const Box bound = pad.shape.bound();
        const Point centre{(bound.x0 + bound.x1) / 2, (bound.y0 + bound.y1) / 2};
        const NetClass& entry = board.rules.classes[board.nets[static_cast<std::size_t>(pad.net)].net_class];
        Nm neck = std::max(board.rules.least_track, std::min(entry.track, std::min(bound.x1 - bound.x0, bound.y1 - bound.y0)));
        const auto probe_at = [&](Point at, Nm width) {
            Item probe{ItemKind::track, pad.net, pad.first, pad.first, disc(at, width / 2), 0, {}, 0};
            if (world.item(id).sense) {
                probe.sense = true;
                probe.owner = owner;
            }
            return probe;
        };
        while (neck > board.rules.least_track && world.conflict(probe_at(centre, neck))) neck -= explain_step;
        neck = std::max(neck, board.rules.least_track);
        std::cout << owner << " on " << board.nets[static_cast<std::size_t>(pad.net)].name << " (class " << entry.name << ", track " << layout::to_mm(entry.track) << ", clearance "
                  << layout::to_mm(entry.clearance) << "), pad " << layout::to_mm(bound.x1 - bound.x0) << " x " << layout::to_mm(bound.y1 - bound.y0) << " mm on layers " << pad.first
                  << "-" << pad.last << ", neck " << layout::to_mm(neck) << " mm\n";
        for (std::size_t heading = 0; heading < step_x.size(); ++heading) {
            std::string stop = "free";
            for (int steps = 1; steps <= reach_steps; ++steps) {
                const Point at{centre.x + step_x[heading] * steps * setup.search.pitch, centre.y + step_y[heading] * steps * setup.search.pitch};
                const auto hit = world.conflict(probe_at(at, neck));
                if (!hit) continue;
                std::ostringstream text;
                text << "stopped after " << layout::to_mm(steps * setup.search.pitch) << " mm by ";
                if (hit->edge) text << "the board edge";
                else text << kind_name(world.item(hit->item).kind) << " " << world.item(hit->item).owner << " on "
                          << (world.item(hit->item).net == no_net ? std::string("no net") : board.nets[static_cast<std::size_t>(world.item(hit->item).net)].name);
                stop = text.str();
                break;
            }
            std::cout << "  heading " << step_x[heading] << "," << step_y[heading] << ": " << stop << "\n";
        }
        const auto tap = board.taps.find(owner);
        std::vector<std::size_t> goals;
        for (std::size_t other = 0; other < board.fixed.size(); ++other) {
            const Item& item = board.fixed[other];
            if (other == id || item.kind != ItemKind::pad || item.net != pad.net || item.owner == owner) continue;
            if (tap == board.taps.end() || item.owner == tap->second) goals.push_back(other);
        }
        if (goals.empty()) return 0;
        SearchSetup search = setup.search;
        if (tap != board.taps.end()) {
            search.off_plane = true;
            search.sense = owner;
        }
        const SearchResult found = find_path(world, search, pad.net, {id}, goals);
        std::cout << "  search from the pad alone to " << (tap != board.taps.end() ? "the pad it senses at, " + tap->second : std::string("any other pad of its net")) << ", with no lane closed: ";
        if (found.path) {
            std::cout << "a path of " << layout::to_mm(static_cast<Nm>(found.path->length)) << " mm with " << found.path->vias << " vias\n";
            return 0;
        }
        std::cout << (found.exhausted ? "the budget was spent" : "no path") << "; stopped by:\n";
        std::vector<std::string> named;
        for (const std::size_t blocker : found.blockers) {
            const Item& item = world.item(blocker);
            named.push_back(std::string(kind_name(item.kind)) + " " + item.owner + " on " + (item.net == no_net ? std::string("no net") : board.nets[static_cast<std::size_t>(item.net)].name));
        }
        std::sort(named.begin(), named.end());
        named.erase(std::unique(named.begin(), named.end()), named.end());
        for (const std::string& name : named) std::cout << "    " << name << "\n";
        return 0;
    }
    std::cout << "no pad named " << owner << " on a net\n";
    return 1;
}

std::string judged_text(const CheckReport& judged, std::string& left, bool named) {
    std::ostringstream out;
    const std::string report = judged.summary();
    std::string rows;
    if (named)
        for (const std::string& row : judged.opens) rows += "    " + row + "\n";
    out << report.substr(0, report.find("  open nets")) << "  open nets: " << judged.opens.size() << "\n" << rows << "  stray copper: " << judged.strays.size() << "\n";
    out << "  tracks that cross a split in their reference plane: " << judged.splits.size() << "\n";
    for (const std::string& row : judged.splits) out << "    " << row << "\n";
    out << "  pins whose copper is too little for their current: " << judged.starved.size() << "\n";
    for (const std::string& row : judged.starved) out << "    " << row << "\n";
    out << "  sense pins not taken to the pad they sense at: " << judged.taps.size() << "\n";
    for (const std::string& row : judged.taps) out << "    " << row << "\n";
    out << "  pours too narrow for the current they carry, or not measured: " << judged.pours.size() << "\n";
    for (const std::string& row : judged.pours) out << "    " << row << "\n";
    const std::string capped = judged.capped ? "vias standing in a pad of their own net, which the fabricator fills and caps" : "vias standing in a pad of their own net, where the fabricator does not fill and cap them";
    out << "  " << capped << ": " << judged.padded.size() << "\n";
    for (const std::string& row : judged.padded) out << "    " << row << "\n";
    const auto count = [&](std::size_t found, const std::string& what) {
        if (found != 0) left += (left.empty() ? "" : "; ") + std::to_string(found) + " " + what;
    };
    count(judged.shorts.size(), "shorts");
    count(judged.clearances.size(), "clearances broken");
    count(judged.holes.size(), "holes too close");
    count(judged.edges.size(), "items too near the board edge");
    count(judged.keepouts.size(), "items in a keep-out");
    count(judged.strays.size(), "pieces of stray copper");
    count(judged.splits.size(), "tracks across a split in their reference plane");
    count(judged.starved.size(), "pins with too little copper for their current");
    count(judged.taps.size(), "sense pins not taken to the pad they sense at");
    count(judged.pours.size(), "pours too narrow for their current or not measured");
    if (!judged.capped) count(judged.padded.size(), "vias in pads of their own net, which the fabricator will not fill and cap");
    return out.str();
}

std::string without_copper(const std::string& board_text, const std::set<std::string>& keep_uuids) {
    std::string out;
    std::size_t from = 0;
    for (;;) {
        const std::size_t segment = board_text.find("\n\t(segment", from), drilled = board_text.find("\n\t(via", from);
        const std::size_t at = std::min(segment, drilled);
        if (at == std::string::npos) break;
        std::size_t close = at + 2, depth = 0;
        bool quoted = false;
        for (; close < board_text.size(); ++close) {
            const char letter = board_text[close];
            if (quoted) {
                if (letter == '\\') ++close;
                else if (letter == '"') quoted = false;
                continue;
            }
            if (letter == '"') quoted = true;
            else if (letter == '(') ++depth;
            else if (letter == ')' && --depth == 0) break;
        }
        if (close >= board_text.size()) throw RouteError("route: a track or via in the board file is not closed");
        const std::string block = board_text.substr(at, close + 1 - at);
        out += board_text.substr(from, at - from);
        const std::string prefix = copper_identity;
        bool kept = block.find("(net 0)") != std::string::npos || block.find(prefix + dropped_family + "-") != std::string::npos || block.find(prefix + planned_family + "-") != std::string::npos ||
                    block.find(prefix + sensed_family + "-") != std::string::npos || block.find(prefix + stitched_family + "-") != std::string::npos;
        if (!kept && !keep_uuids.empty())
            for (const std::string& id : keep_uuids)
                if (block.find(id) != std::string::npos) {
                    kept = true;
                    break;
                }
        if (kept) out += block;
        from = close + 1;
    }
    return out + board_text.substr(from);
}

RoutedBoard route_once(const std::string& board_text, const JsonNode& project, const RunSetup& setup) {
    ReadNotes notes;
    Board board = board_from_pcb(sexpr_loads(board_text), project, &notes);
    keep_to_layers(board, setup);
    state_currents(board, setup.pin_current);
    state_references(board, setup.references);
    std::vector<Item> laid;
    std::set<std::string> thermal_uuids;
    const std::string thermal_prefix = "thermal_via:";
    if (setup.resume) {
        for (const Item& item : board.fixed)
            if (item.kind == ItemKind::via && item.owner.rfind(thermal_prefix, 0) == 0) thermal_uuids.insert(item.owner.substr(thermal_prefix.size()));
        const auto moved = std::stable_partition(board.fixed.begin(), board.fixed.end(), [&](const Item& item) {
            return !((item.kind == ItemKind::track || item.kind == ItemKind::via) && item.net != no_net && item.owner != planned_drop && item.owner != planned_track && item.owner != planned_sense &&
                     item.owner != planned_stitch && item.owner.rfind(thermal_prefix, 0) != 0);
        });
        laid.assign(moved, board.fixed.end());
        board.fixed.erase(moved, board.fixed.end());
    }
    World world(board);
    for (const Item& item : laid) world.add(item);
    std::ostringstream out;
    out << "route: " << board.rules.layers.size() << " copper layers (" << notes.planes << " planes), " << board.nets.size() << " nets in " << board.rules.classes.size()
        << " classes, " << notes.footprints << " footprints, " << notes.pads << " pads, " << notes.tracks << " tracks and " << notes.vias << " vias already on the board, "
        << notes.keepouts << " keep-outs\n";
    for (const std::string& note : notes.approximated) out << "  approximated: " << note << "\n";
    const RunReport run = route_all(world, setup);
    if (run.stopped) {
        RoutedBoard stopped;
        stopped.order = setup.order;
        stopped.stopped = true;
        return stopped;
    }
    out << run.summary(board) << run.timing();
    const CheckReport judged = verify(board, world.routed());
    std::string faults;
    out << judged_text(judged, faults, false);
    std::string left = run.links == run.joined ? std::string() : std::to_string(run.links - run.joined) + " of " + std::to_string(run.links) + " connections open";
    if (!faults.empty()) left += (left.empty() ? "" : "; ") + faults;
    return {with_copper(setup.resume ? without_copper(board_text, thermal_uuids) : board_text, board, world.routed()), out.str(), left, run.complete() && judged.ok(), false, run.links - run.joined, judged.faults(), setup.order, run.length};
}

bool routed_better(const RoutedBoard& one, const RoutedBoard& two) {
    if (one.open != two.open) return one.open < two.open;
    if (one.faults != two.faults) return one.faults < two.faults;
    if (one.length != two.length) return one.length < two.length;
    return one.order < two.order;
}

std::size_t kept_route(const std::vector<RoutedBoard>& routed, std::size_t orders) {
    std::size_t clean = orders;
    for (const RoutedBoard& one : routed)
        if (one.complete && !one.stopped) clean = std::min(clean, one.order);
    std::optional<std::size_t> kept;
    for (std::size_t index = 0; index < routed.size(); ++index) {
        const RoutedBoard& one = routed[index];
        if (one.order > clean) continue;
        if (one.stopped) throw RouteError("route: order " + std::to_string(one.order) + " was stopped although no order below it is complete and clean");
        if (one.order == clean || (clean == orders && (!kept || routed_better(one, routed[*kept])))) kept = index;
    }
    if (!kept) throw RouteError("route: no order of the nets was routed");
    return *kept;
}

RoutedBoard route_board(const std::string& board_text, const JsonNode& project, const RunSetup& setup) {
    if (setup.orders == 0) throw RouteError("route: at least one order of the nets must be routed");
    if (setup.orders == 1) return route_once(board_text, project, setup);
    std::atomic<std::size_t> lowest_clean{setup.stop_orders ? setup.orders : std::numeric_limits<std::size_t>::max()};
    std::vector<std::future<RoutedBoard>> running;
    for (std::size_t order = 0; order < setup.orders; ++order)
        running.push_back(std::async(std::launch::async, [&board_text, &project, &setup, &lowest_clean, order] {
            RunSetup varied = setup;
            varied.order = order;
            if (order != 0) varied.tidy = false;
            varied.lowest_clean = setup.stop_orders ? &lowest_clean : nullptr;
            if (setup.progress && order != 0) varied.progress = [&setup, order](const std::string& line) { setup.progress("order " + std::to_string(order) + ": " + line); };
            RoutedBoard routed = route_once(board_text, project, varied);
            if (routed.complete)
                for (std::size_t seen = lowest_clean.load(); order < seen && !lowest_clean.compare_exchange_weak(seen, order);) {
                }
            return routed;
        }));
    std::vector<RoutedBoard> routed;
    for (std::future<RoutedBoard>& run : running) routed.push_back(run.get());
    if (routed.front().complete) return std::move(routed.front());
    const std::size_t kept = kept_route(routed, setup.orders);
    const std::size_t clean = routed[kept].complete ? routed[kept].order : setup.orders;
    std::ostringstream rows;
    for (std::size_t index = 0; index < routed.size(); ++index) {
        const RoutedBoard& one = routed[index];
        if (one.order > clean) {
            rows << "  order " << one.order << ": not kept, as order " << clean << " below it is complete and clean; stopped or finished, it cannot be chosen\n";
            continue;
        }
        rows << "  order " << one.order << ": " << one.open << " connections open, " << one.faults << " faults found by the check, " << std::fixed << std::setprecision(1)
             << one.length / layout::constants::nano_scale.value << " mm of track" << (one.complete ? ", complete and clean" : "") << "\n";
    }
    RoutedBoard best = std::move(routed[kept]);
    if (best.complete && best.order != 0) {
        RunSetup again = setup;
        again.resume = true;
        again.tidy_resumed = true;
        again.order = best.order;
        RoutedBoard tidied = route_once(best.board_text, project, again);
        if (tidied.complete) best = std::move(tidied);
    }
    best.report = "ROUTE ORDERS: the board was routed in " + std::to_string(setup.orders) +
                  " orders of its nets at the same time, and the first order left it open or faulty; kept order " + std::to_string(best.order) +
                  ", the lowest order complete and clean, or when none is, the one with the fewest connections open, then the fewest faults, then the least track; an order above one that is complete and clean "
                  "cannot be kept, so it stops as soon as that order is found\n" + rows.str() + best.report;
    return best;
}

RoutedBoard check_board(const std::string& board_text, const JsonNode& project, const RunSetup& setup) {
    ReadNotes notes;
    Board board = board_from_pcb(sexpr_loads(board_text), project, &notes);
    keep_to_layers(board, setup);
    state_currents(board, setup.pin_current);
    state_references(board, setup.references);
    std::ostringstream out;
    out << "route check: " << board.rules.layers.size() << " copper layers (" << notes.planes << " planes), " << board.nets.size() << " nets, " << notes.footprints << " footprints, " << notes.pads << " pads, "
        << notes.tracks << " tracks and " << notes.vias << " vias on the board, judged as they stand with nothing routed\n";
    const CheckReport judged = verify(board, {});
    std::string faults;
    out << judged_text(judged, faults, true);
    std::string left = judged.opens.empty() ? std::string() : std::to_string(judged.opens.size()) + " nets open";
    if (!faults.empty()) left += (left.empty() ? "" : "; ") + faults;
    return {board_text, out.str(), left, judged.opens.empty() && judged.ok(), false, judged.opens.size(), judged.faults(), 0, 0};
}

namespace {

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
    if (argc == 5 && std::string(argv[1]) == "route-check") {
        const auto started = std::chrono::steady_clock::now();
        const RoutedBoard judged = check_board(slurp(argv[2]), parse_json_file(argv[3]), read_setup(parse_json_file(argv[4])));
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
