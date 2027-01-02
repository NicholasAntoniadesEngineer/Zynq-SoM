#include "schgen/route_bridge.hpp"
#include "route_bridge_internal.hpp"

#include "schgen/perf_config.hpp"
#include "schgen/route_check.hpp"
#include "schgen/route_checkpoint.hpp"
#include "schgen/route_power.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <fstream>
#include <functional>
#include <future>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace schgen::route {
using namespace bridge_detail;

namespace {

constexpr NamedConstant uuid_layer_hex_digits{"uuid_layer_hex_digits", 3, "digits", "definition",
    "hexadecimal field width for the layer index in generated KiCad zone UUIDs"};
constexpr NamedConstant uuid_serial_hex_digits{"uuid_serial_hex_digits", 12, "digits", "definition",
    "hexadecimal field width for the serial suffix in generated KiCad zone UUIDs"};
[[maybe_unused]] constexpr std::array route_bridge_pcb_local_registry{
    uuid_layer_hex_digits, uuid_serial_hex_digits};

const char* const setup_schema = "schgen.route.setup/1";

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
    std::map<std::tuple<int, Nm, Nm>, std::vector<const Item*>> seen_vias;
    for (const Item& fixed : board.fixed)
        if (fixed.kind == ItemKind::via && fixed.net != no_net)
            seen_vias[{fixed.net, fixed.shape.core[0].x, fixed.shape.core[0].y}].push_back(&fixed);
    const auto via_already_covered = [&](const Item& item) {
        const auto it = seen_vias.find({item.net, item.shape.core[0].x, item.shape.core[0].y});
        if (it == seen_vias.end()) return false;
        return std::any_of(it->second.begin(), it->second.end(), [&](const Item* prev) {
            return prev->first <= item.first && prev->last >= item.last &&
                   prev->drill >= item.drill && prev->shape.radius >= item.shape.radius;
        });
    };
    for (const Item& item : copper) {
        const std::string& name = board.nets.at(static_cast<std::size_t>(item.net)).name;
        const auto number = numbers.find(name);
        if (number == numbers.end()) throw RouteError("route: the board file has no net named " + name);
        if (item.kind == ItemKind::via) {
            if (via_already_covered(item)) continue;
            seen_vias[{item.net, item.shape.core[0].x, item.shape.core[0].y}].push_back(&item);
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

std::string judged_text(const CheckReport& judged, std::string& left, bool named) {
    std::ostringstream out;
    const std::string report = judged.summary();
    std::string rows;
    if (named)
        for (const std::string& row : judged.opens) rows += "    " + row + "\n";
    out << report.substr(0, report.find("  open nets")) << "  open nets: " << judged.opens.size() << "\n" << rows << "  stray copper: " << judged.strays.size() << "\n";
    for (const std::string& row : judged.strays) out << "    " << row << "\n";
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
    if (!judged.pair_asymmetry.empty()) {
        out << "  pair via asymmetry: " << judged.pair_asymmetry.size() << "\n";
        for (const std::string& row : judged.pair_asymmetry) out << "    " << row << "\n";
    }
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

std::string without_copper(const std::string& board_text, const std::set<std::string>& keep_uuids, bool strip_routed = true, const std::set<int>& strip_planned_nets = {}) {
    std::string out;
    std::size_t from = 0;
    const std::string net_prefix = "(net ";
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
        const bool is_planned = block.find(prefix + planned_family + "-") != std::string::npos;
        bool strip_this_planned = false;
        if (is_planned && !strip_planned_nets.empty()) {
            const std::size_t net_pos = block.find(net_prefix);
            if (net_pos != std::string::npos) {
                try {
                    const int pcb_net = std::stoi(block.substr(net_pos + net_prefix.size()));
                    strip_this_planned = strip_planned_nets.count(pcb_net) != 0;
                } catch (...) {
                }
            }
        }
        bool kept = false;
        if (strip_routed) {
            kept = block.find("(net 0)") != std::string::npos || block.find(prefix + dropped_family + "-") != std::string::npos || (is_planned && !strip_this_planned) ||
                   block.find(prefix + sensed_family + "-") != std::string::npos || block.find(prefix + stitched_family + "-") != std::string::npos;
        } else {
            kept = !(is_planned && strip_this_planned);
        }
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

std::mutex& route_log_mutex() {
    static std::mutex mu;
    return mu;
}

void log_route_line(std::optional<std::uint64_t> seed, std::size_t order, double elapsed_s, const std::string& msg) {
    std::ostringstream out;
    out << std::fixed << std::setprecision(1) << "[route";
    if (seed) out << " seed=" << *seed;
    out << " order=" << order << "] +" << elapsed_s << "s: " << msg << "\n";
    std::lock_guard<std::mutex> lock(route_log_mutex());
    std::cerr << out.str() << std::flush;
}

bool is_route_stage_transition(const std::string& line) {
    if (line.rfind("stage ", 0) == 0) return true;
    if (line.rfind("pairs coupled ", 0) == 0) return true;
    if (line.rfind("first pass ", 0) == 0 && line.rfind("first pass open ", 0) != 0) return true;
    if (line.rfind("round ", 0) == 0 && line.find(" PathFinder pass ") != std::string::npos) return true;
    if (line.rfind("cleanslate-PF ", 0) == 0) return true;
    if (line.rfind("inter-round compact: ", 0) == 0) return true;
    if (line.rfind("round-progress ", 0) == 0) return true;
    if (line.rfind("caged ", 0) == 0) return true;
    if (line.rfind("neighborhood ", 0) == 0) return true;
    if (line.rfind("compact ", 0) == 0) return true;
    if (line.rfind("endgame ", 0) == 0) return true;
    if (line.rfind("tidy round ", 0) == 0) return true;
    if (line.rfind("bus match: ", 0) == 0) return true;
    return false;
}

void publish_lowest_clean(std::atomic<std::size_t>* lowest_clean, std::size_t order) {
    if (!lowest_clean) return;
    for (std::size_t seen = lowest_clean->load(std::memory_order_acquire);
         order < seen && !lowest_clean->compare_exchange_weak(seen, order, std::memory_order_release, std::memory_order_acquire);) {
    }
}

struct MovableCopper {
    std::vector<Item> laid;
    std::set<std::string> thermal_uuids;
    std::set<int> promoted_board_nets;
};

MovableCopper partition_movable_copper(Board& board, const RunSetup& setup) {
    MovableCopper out;
    const std::string thermal_prefix = "thermal_via:";
    const bool promote_planned = setup.only.empty() && !setup.drops_alone && !setup.senses_alone && !setup.pairs_only;
    if (!setup.resume && !promote_planned) return out;
    if (setup.resume) {
        for (const Item& item : board.fixed)
            if (item.kind == ItemKind::via && item.owner.rfind(thermal_prefix, 0) == 0)
                out.thermal_uuids.insert(item.owner.substr(thermal_prefix.size()));
    }
    const auto is_plane_carried = [&](int net) {
        return net != no_net && std::any_of(board.rules.layers.begin(), board.rules.layers.end(),
            [&](const Layer& layer) { return layer.kind == LayerKind::plane && layer.carries(net); });
    };
    const auto is_movable_routed = [&](const Item& item) {
        return setup.resume && (item.kind == ItemKind::track || item.kind == ItemKind::via) && item.net != no_net &&
               item.owner != planned_drop && item.owner != planned_track && item.owner != planned_sense &&
               item.owner != planned_stitch && item.owner.rfind(thermal_prefix, 0) != 0;
    };
    const auto is_promoted_planned = [&](const Item& item) {
        return promote_planned && (item.kind == ItemKind::track || item.kind == ItemKind::via) && item.net != no_net &&
               item.owner == planned_track && !is_plane_carried(item.net) && board.references.count(item.net) == 0;
    };
    const auto moved = std::stable_partition(board.fixed.begin(), board.fixed.end(), [&](const Item& item) {
        return !(is_movable_routed(item) || is_promoted_planned(item));
    });
    out.laid.assign(moved, board.fixed.end());
    for (const Item& item : out.laid)
        if (is_promoted_planned(item)) out.promoted_board_nets.insert(item.net);
    board.fixed.erase(moved, board.fixed.end());
    return out;
}

bool same_copper_item(const Item& a, const Item& b) {
    if (a.kind != b.kind || a.net != b.net || a.first != b.first || a.last != b.last ||
        a.drill != b.drill || a.shape.radius != b.shape.radius || a.shape.count != b.shape.count)
        return false;
    for (std::size_t i = 0; i < a.shape.count; ++i)
        if (!(a.shape.core[i] == b.shape.core[i])) return false;
    return true;
}

std::set<int> changed_promoted_nets(const MovableCopper& movable, const std::vector<Item>& routed) {
    std::set<int> changed;
    for (const int net : movable.promoted_board_nets) {
        std::vector<const Item*> before, after;
        for (const Item& item : movable.laid)
            if (item.net == net && item.owner == planned_track) before.push_back(&item);
        for (const Item& item : routed)
            if (item.net == net) after.push_back(&item);
        if (before.size() != after.size() || before.empty()) {
            changed.insert(net);
            continue;
        }
        std::vector<char> used(after.size(), 0);
        bool match = true;
        for (const Item* b : before) {
            bool found = false;
            for (std::size_t i = 0; i < after.size(); ++i) {
                if (!used[i] && same_copper_item(*b, *after[i])) {
                    used[i] = 1;
                    found = true;
                    break;
                }
            }
            if (!found) {
                match = false;
                break;
            }
        }
        if (!match) changed.insert(net);
    }
    return changed;
}

std::set<int> promoted_pcb_net_numbers(const std::string& board_text, const Board& board,
                                       const std::set<int>& promoted_board_nets) {
    std::set<int> nums;
    if (promoted_board_nets.empty()) return nums;
    std::map<std::string, int> numbers;
    static const std::regex net_rx(R"rx(\n\t\(net (\d+) "([^"]*)"\))rx");
    for (std::sregex_iterator match(board_text.begin(), board_text.end(), net_rx), last; match != last; ++match)
        numbers[(*match)[2].str()] = std::stoi((*match)[1].str());
    for (const int bnet : promoted_board_nets) {
        const std::string& name = board.nets.at(static_cast<std::size_t>(bnet)).name;
        if (const auto it = numbers.find(name); it != numbers.end()) nums.insert(it->second);
    }
    return nums;
}

RoutedBoard route_once_impl(const std::string& board_text, const JsonNode& project, const RunSetup& setup,
                            std::atomic<std::size_t>* publish_clean, std::optional<std::uint64_t> log_seed) {
    const auto started = std::chrono::steady_clock::now();
    const auto elapsed = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count(); };
    ReadNotes notes;
    Board board = board_from_pcb(sexpr_loads(board_text), project, &notes);
    keep_to_layers(board, setup);
    state_currents(board, setup.pin_current);
    state_references(board, setup.references);
    const MovableCopper movable = partition_movable_copper(board, setup);
    RunSetup effective = setup;
    if (!movable.promoted_board_nets.empty()) effective.negotiable_rails = true;
    const bool default_log = !effective.progress && log_seed.has_value();
    if (default_log) {
        const std::size_t order_id = effective.order;
        effective.progress = [log_seed, order_id, started](const std::string& line) {
            if (!is_route_stage_transition(line)) return;
            const double dt = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
            log_route_line(log_seed, order_id, dt, line);
        };
    }
    if (!effective.checkpoint_in.empty() && is_memory_route_checkpoint(effective.checkpoint_in)) {
        const bool eligible = effective.order == 0 && !effective.resume && !effective.pairs_only &&
                              !effective.drops_alone && !effective.senses_alone &&
                              effective.only.empty() && !effective.cleanup_only;
        const std::size_t board_hash = std::hash<std::string_view>{}(board_text);
        if (!eligible || !memory_route_checkpoint_matches_board(effective.checkpoint_in, board_text.size(), board_hash)) {
            effective.checkpoint_in.clear();
        } else if (default_log) {
            log_route_line(log_seed, effective.order, elapsed(), "reusing route_ready pairs checkpoint");
        }
    }
    World world(board);
    if (effective.checkpoint_in.empty())
        for (const Item& item : movable.laid) world.add(item);
    std::ostringstream out;
    out << "route: " << board.rules.layers.size() << " copper layers (" << notes.planes << " planes), " << board.nets.size() << " nets in " << board.rules.classes.size()
        << " classes, " << notes.footprints << " footprints, " << notes.pads << " pads, " << notes.tracks << " tracks and " << notes.vias << " vias already on the board, "
        << notes.keepouts << " keep-outs\n";
    for (const std::string& note : notes.approximated) out << "  approximated: " << note << "\n";
    const RunReport run = route_all(world, effective);
    if (run.stopped) {
        if (default_log) log_route_line(log_seed, effective.order, elapsed(), "stopped");
        RoutedBoard stopped;
        stopped.order = effective.order;
        stopped.stopped = true;
        return stopped;
    }
    const CheckReport judged = verify(board, world.routed());
    const bool complete = run.complete() && judged.ok();
    if (complete) publish_lowest_clean(publish_clean, effective.order);
    out << run.summary(board) << run.timing();
    std::string faults;
    out << judged_text(judged, faults, false);
    std::string left = run.links == run.joined ? std::string() : std::to_string(run.links - run.joined) + " of " + std::to_string(run.links) + " connections open";
    if (!faults.empty()) left += (left.empty() ? "" : "; ") + faults;
    const std::vector<Item> all_routed = world.routed();
    const std::set<int> changed_nets = changed_promoted_nets(movable, all_routed);
    std::vector<Item> emitted;
    emitted.reserve(all_routed.size());
    for (const Item& item : all_routed) {
        if (movable.promoted_board_nets.count(item.net) != 0 && changed_nets.count(item.net) == 0) continue;
        emitted.push_back(item);
    }
    const std::set<int> promoted_pcb_net_nums = promoted_pcb_net_numbers(board_text, board, changed_nets);
    const std::string base_text = (setup.resume || !promoted_pcb_net_nums.empty())
        ? without_copper(board_text, movable.thermal_uuids, setup.resume, promoted_pcb_net_nums)
        : board_text;
    if (default_log) {
        std::ostringstream done_msg;
        done_msg << (effective.pairs_only ? "pairs_only done" : "done")
                 << " (open=" << (run.links - run.joined) << ", faults=" << judged.faults()
                 << ", complete=" << (complete ? 1 : 0) << ")";
        log_route_line(log_seed, effective.order, elapsed(), done_msg.str());
    }
    return {with_copper(base_text, board, emitted), out.str(), left, complete, false, run.links - run.joined, judged.faults(), effective.order, run.length};
}

}

namespace bridge_detail {

std::string slurp(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw RouteError("route: cannot read " + path);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

std::string copper_into(const std::string& board_text, const Board& board, const std::vector<Item>& copper, const std::string& family) {
    std::map<std::string, int> numbers;
    static const std::regex net(R"rx(\n\t\(net (\d+) "([^"]*)"\))rx");
    for (std::sregex_iterator match(board_text.begin(), board_text.end(), net), last; match != last; ++match) numbers[(*match)[2].str()] = std::stoi((*match)[1].str());
    const std::size_t end = board_text.rfind(')');
    if (end == std::string::npos) throw RouteError("route: the board file is not a KiCad board");
    return board_text.substr(0, end) + copper_text(board, copper, numbers, family) + board_text.substr(end);
}

PlanRules pour_rules(const std::string& board_text, bool pad_vias) {
    const std::string pattern = pour_pattern(board_text);
    std::smatch gap, thinnest;
    static const std::regex spaced(R"rx(\(connect_pads[^()]*\(clearance ([0-9.]+)\))rx"), least(R"rx(\(min_thickness ([0-9.]+)\))rx");
    const bool spaced_found = std::regex_search(pattern, gap, spaced), least_found = std::regex_search(pattern, thinnest, least);
    return {spaced_found ? layout::to_nm(std::stod(gap[1].str())) : 0, least_found ? layout::to_nm(std::stod(thinnest[1].str())) : 0, pad_vias};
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

RoutedBoard route_once(const std::string& board_text, const JsonNode& project, const RunSetup& setup) {
    return route_once_impl(board_text, project, setup, nullptr, std::nullopt);
}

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
    const std::optional<std::uint64_t> log_seed = active_route_seed();
    if (setup.orders == 1) return route_once_impl(board_text, project, setup, nullptr, log_seed);
    std::atomic<std::size_t> lowest_clean{setup.stop_orders ? setup.orders : std::numeric_limits<std::size_t>::max()};
    std::atomic<std::size_t> next_order{0};
    std::vector<RoutedBoard> routed(setup.orders);
    const std::size_t order_workers =
        std::max<std::size_t>(1, std::min(setup.orders, active_perf_config().route_workers_for(setup.orders)));
    std::vector<std::future<void>> running;
    running.reserve(order_workers);
    for (std::size_t worker = 0; worker < order_workers; ++worker) {
        running.push_back(std::async(std::launch::async, [&board_text, &project, &setup, &lowest_clean, &next_order, &routed, log_seed] {
            for (;;) {
                const std::size_t order = next_order.fetch_add(1);
                if (order >= setup.orders) break;
                if (setup.stop_orders && lowest_clean.load(std::memory_order_acquire) < order) {
                    RoutedBoard stopped;
                    stopped.order = order;
                    stopped.stopped = true;
                    routed[order] = std::move(stopped);
                    continue;
                }
                RunSetup varied = setup;
                varied.order = order;
                if (order != 0) {
                    varied.tidy = false;
                    varied.checkpoint_in.clear();
                }
                varied.lowest_clean = setup.stop_orders ? &lowest_clean : nullptr;
                if (setup.progress && order != 0)
                    varied.progress = [&setup, order](const std::string& line) { setup.progress("order " + std::to_string(order) + ": " + line); };
                routed[order] = route_once_impl(board_text, project, varied, setup.stop_orders ? &lowest_clean : nullptr, log_seed);
            }
        }));
    }
    for (std::future<void>& run : running) run.get();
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
        again.checkpoint_in.clear();
        RoutedBoard tidied = route_once_impl(best.board_text, project, again, nullptr, log_seed);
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
    return {board_text, out.str(), left, judged.opens.empty() && judged.ok(), false, judged.opens.size(), judged.faults(), 0, 0, scorecard_json(judged)};
}

}
