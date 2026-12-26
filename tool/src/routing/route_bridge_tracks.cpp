#include "schgen/route_bridge.hpp"
#include "route_bridge_internal.hpp"

#include "schgen/route_check.hpp"
#include "schgen/route_ready.hpp"

#include <algorithm>
#include <chrono>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <unordered_set>
#include <vector>

namespace schgen::route {
using namespace bridge_detail;

namespace {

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
    only.progress = [](const std::string& line) {
        if (line.rfind("  steps for ", 0) == 0) return;
        if (line.find("pass") != std::string::npos || line.find("round") != std::string::npos ||
            line.find("open") != std::string::npos || line.find("done") != std::string::npos) {
            std::cerr << "[route-rails] " << line << "\n" << std::flush;
        }
    };
    for (const int net : nets) only.only.insert(board.nets[static_cast<std::size_t>(net)].name);
    return only;
}

TrackLaying laid_on(const std::string& planned, const JsonNode& project, const RunSetup& setup, const std::map<int, TrackedRail>& off, const std::set<int>& first = {},
                    const PreSensed* pre_sensed = nullptr, const std::vector<Item>& extra_held_senses = {}, bool prefer_defer = false) {
    if (!extra_held_senses.empty()) pre_sensed = nullptr;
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
    const auto log_track_step = [](const std::string& msg) {
        std::cerr << "[route-rails] " << msg << "\n" << std::flush;
    };
    const auto lay_senses_subset = [&](const std::string& target_text, const Board& target_board, const std::set<int>& subset, TrackLaying& dst) {
        if (subset.empty()) return;
        const auto t0 = std::chrono::steady_clock::now();
        std::optional<Board> sense_held_board;
        const Board* effective_board = &target_board;
        if (!extra_held_senses.empty()) {
            sense_held_board.emplace(loaded_board(copper_into(target_text, target_board, extra_held_senses, planned_family), project, setup));
            effective_board = &*sense_held_board;
        }
        World world(*effective_board);
        const RunReport run = route_all(world, laying_setup(*effective_board, setup, subset, true));
        std::map<int, std::size_t> taps;
        for (const Item& item : effective_board->fixed)
            if (item.kind == ItemKind::pad && effective_board->taps.count(item.owner) != 0) ++taps[item.net];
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
        const double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        std::ostringstream oss;
        oss << std::fixed << std::setprecision(1) << "lay_senses done (" << sec << "s, items=" << dst.sense.size()
            << ", refused=" << (dst.refused == no_net ? "none" : effective_board->nets[static_cast<std::size_t>(dst.refused)].name) << ")";
        log_track_step(oss.str());
    };
    const auto lay_senses = [&](const std::string& target_text, const Board& target_board, TrackLaying& dst) {
        lay_senses_subset(target_text, target_board, sensing, dst);
    };
    const auto lay_rails = [&](const Board& target_board, bool defer_senses, TrackLaying& dst) {
        const auto t0 = std::chrono::steady_clock::now();
        World world(target_board);
        for (const std::set<int>& group : {first, after}) {
            if (group.empty()) continue;
            std::ostringstream group_msg;
            group_msg << "lay_rails group (defer_senses=" << (defer_senses ? "true" : "false") << "):";
            for (const int net : group) group_msg << " " << target_board.nets[static_cast<std::size_t>(net)].name;
            log_track_step(group_msg.str());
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
        const double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        std::ostringstream oss;
        oss << std::fixed << std::setprecision(1) << "lay_rails done (" << sec << "s, copper=" << dst.copper.size()
            << ", refused=" << (dst.refused == no_net ? "none" : target_board.nets[static_cast<std::size_t>(dst.refused)].name) << ")";
        log_track_step(oss.str());
    };
    const auto try_deferred_senses = [&](TrackLaying& dst) -> bool {
        lay_rails(board, true, dst);
        if (dst.refused == no_net) {
            const std::string rails_text = dst.copper.empty() ? planned : copper_into(planned, board, dst.copper, planned_family);
            const Board with_rails = loaded_board(rails_text, project, setup);
            lay_senses(rails_text, with_rails, dst);
        }
        if (dst.refused == no_net) {
            dst.deferred_senses = true;
            return true;
        }
        if (dst.sensed.count(dst.refused) != 0) {
            std::set<int> priority_senses;
            for (const NetOutcome& net : dst.nets)
                if (sensing.count(net.net) != 0 && !net.failure.empty()) priority_senses.insert(net.net);
            if (!priority_senses.empty() && priority_senses.size() < sensing.size()) {
                std::set<int> remaining_senses;
                for (const int net : sensing)
                    if (priority_senses.count(net) == 0) remaining_senses.insert(net);
                TrackLaying staged;
                lay_senses_subset(planned, board, priority_senses, staged);
                if (staged.refused == no_net) {
                    const std::string prio_text = staged.sense.empty() ? planned : copper_into(planned, board, staged.sense, sensed_family);
                    const Board with_prio = loaded_board(prio_text, project, setup);
                    lay_rails(with_prio, true, staged);
                    if (staged.refused == no_net && !remaining_senses.empty()) {
                        const std::string rails_text = staged.copper.empty() ? prio_text : copper_into(prio_text, with_prio, staged.copper, planned_family);
                        const Board with_rails = loaded_board(rails_text, project, setup);
                        lay_senses_subset(rails_text, with_rails, remaining_senses, staged);
                    }
                    if (staged.refused == no_net) {
                        staged.deferred_senses = true;
                        dst = std::move(staged);
                        return true;
                    }
                }
            }
        }
        return false;
    };
    if (prefer_defer && !sensing.empty() && !rails.empty()) {
        TrackLaying deferred;
        if (try_deferred_senses(deferred)) return deferred;
    }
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
            lay_senses(planned, board, out);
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
    const auto refused_involves_sense = [&]() {
        if (sensing.count(out.refused) != 0) return true;
        if (out.why.find("sense") != std::string::npos) return true;
        for (const int snet : sensing) {
            const std::string& sname = board.nets[static_cast<std::size_t>(snet)].name;
            if (!sname.empty() && out.why.find(sname) != std::string::npos) return true;
        }
        return false;
    };
    if (!prefer_defer && out.refused != no_net && rails.count(out.refused) != 0 && !sensing.empty() && !rails.empty() && !out.sense.empty() &&
        refused_involves_sense()) {
        TrackLaying retry;
        if (try_deferred_senses(retry)) return retry;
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
    only.progress = [](const std::string& line) {
        if (line.rfind("  steps for ", 0) == 0) return;
        if (line.find("pass") != std::string::npos || line.find("round") != std::string::npos ||
            line.find("open") != std::string::npos || line.find("done") != std::string::npos) {
            std::cerr << "[route-rails] " << line << "\n" << std::flush;
        }
    };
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
    std::map<int, std::map<std::string, std::vector<std::size_t>>> pad_ids;
    for (std::size_t idx = 0; idx < board.fixed.size(); ++idx) {
        const Item& item = board.fixed[idx];
        if (item.kind != ItemKind::pad || item.net == no_net || item.owner.empty() || board.taps.count(item.owner) != 0) continue;
        distinct_owners[item.net].insert(item.owner);
        pad_ids[item.net][item.owner].push_back(idx);
        if (off_refs.count(refdes_of(item.owner)) != 0) target_pins[item.net].push_back(item.owner);
    }
    World pro_world(board);
    std::vector<Item> held;
    for (const auto& entry : target_pins) {
        const int net = entry.first;
        const std::set<std::string>& net_owners = distinct_owners[net];
        if (net_owners.size() <= 1 || off.count(net) != 0 || board.references.count(net) != 0) continue;
        if (std::any_of(board.rules.layers.begin(), board.rules.layers.end(), [&](const Layer& layer) { return layer.carries(net); })) continue;
        std::size_t signal_layers = 0;
        for (std::size_t layer = 0; layer < board.rules.layers.size(); ++layer)
            if (board.rules.layers[layer].kind == LayerKind::signal && board.routable(net, layer)) ++signal_layers;
        if (signal_layers != 1) continue;
        std::vector<std::string> all_owners;
        std::set<std::string> seen_owners;
        for (const std::string& owner : entry.second)
            if (seen_owners.insert(owner).second) all_owners.push_back(owner);
        for (const std::string& owner : net_owners)
            if (seen_owners.insert(owner).second) all_owners.push_back(owner);
        const auto reachable_owners_from = [&](const std::string& start_owner) {
            std::set<std::string> reached;
            const auto found_pads = pad_ids[net].find(start_owner);
            if (found_pads == pad_ids[net].end()) return reached;
            std::unordered_set<std::size_t> visited;
            std::vector<std::size_t> queue;
            for (const std::size_t pid : found_pads->second) {
                if (visited.insert(pid).second) queue.push_back(pid);
            }
            for (std::size_t head = 0; head < queue.size(); ++head) {
                const Item& cur = pro_world.item(queue[head]);
                if (cur.kind == ItemKind::pad && !cur.owner.empty() && board.taps.count(cur.owner) == 0)
                    reached.insert(cur.owner);
                pro_world.each_meeting(cur, [&](std::size_t next_id) {
                    if (pro_world.item(next_id).net == net && visited.insert(next_id).second) queue.push_back(next_id);
                });
            }
            return reached;
        };
        if (reachable_owners_from(all_owners.front()).size() == all_owners.size()) continue;
        std::set<std::string> witnessed_owners;
        for (const std::string& owner : all_owners) {
            if (!witnessed_owners.empty()) {
                const std::set<std::string> reached = reachable_owners_from(owner);
                const bool connected_to_witnessed = std::any_of(reached.begin(), reached.end(), [&](const std::string& r) {
                    return witnessed_owners.count(r) != 0;
                });
                if (connected_to_witnessed) continue;
            }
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
            witnessed_owners.insert(owner);
            if (reachable_owners_from(all_owners.front()).size() == all_owners.size()) break;
        }
    }
    return held;
}

}

namespace bridge_detail {

Board loaded_board(const std::string& text, const JsonNode& project, const RunSetup& setup) {
    Board board = board_from_pcb(sexpr_loads(text), project);
    keep_to_layers(board, setup);
    state_currents(board, setup.pin_current);
    state_references(board, setup.references);
    return board;
}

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

std::string with_laid(const std::string& planned, const Board& board, const TrackLaying& laying) {
    std::string text = laying.copper.empty() ? planned : copper_into(planned, board, laying.copper, planned_family);
    return laying.sense.empty() ? text : copper_into(text, board, laying.sense, sensed_family);
}

TrackLaying laid_in_order(const std::string& planned, const Board& board, const JsonNode& project, const RunSetup& setup, const std::map<int, TrackedRail>& off, std::set<int>& leading,
                          const PreSensed* pre_sensed, const std::vector<Item>& extra_held_senses, bool prefer_defer) {
    std::set<int> rails;
    for (const auto& entry : off) rails.insert(entry.first);
    std::set<int> valid_leading;
    for (const int net : leading)
        if (rails.count(net) != 0) valid_leading.insert(net);
    if (!valid_leading.empty()) {
        TrackLaying hinted = laid_on(planned, project, setup, off, valid_leading, pre_sensed, extra_held_senses, prefer_defer);
        if (hinted.refused == no_net) {
            leading = valid_leading;
            hinted.leading_used = leading;
            return hinted;
        }
    }
    leading.clear();
    TrackLaying out = laid_on(planned, project, setup, off, {}, pre_sensed, extra_held_senses, prefer_defer);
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
            TrackLaying again = laid_on(planned, project, setup, off, {out.refused}, pre_sensed, extra_held_senses, prefer_defer || out.deferred_senses);
            if (again.refused == no_net) {
                leading = {out.refused};
                out = std::move(again);
            }
            else
                out.why += "; an order question between " + behind + " and " + blocker + ": with " + behind + " laid first, " + board.nets[static_cast<std::size_t>(again.refused)].name + " fails: " + again.why;
        }
    }
    out.leading_used = leading;
    return out;
}

TrackLaying lay_tracks_with(const std::string& planned, const Board& board, const JsonNode& project, const RunSetup& setup, const std::map<int, TrackedRail>& off, const std::vector<Item>& extra_held,
                            const std::vector<Item>& extra_held_senses, const std::set<int>& seed_leading, bool seed_defer) {
    std::set<int> rails;
    for (const auto& entry : off) rails.insert(entry.first);
    std::set<int> leading = seed_leading;
    const std::string route_base = extra_held.empty() ? planned : copper_into(planned, board, extra_held, planned_family);
    TrackLaying out = laid_in_order(route_base, board, project, setup, off, leading, nullptr, extra_held_senses, seed_defer);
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
            std::cerr << "[route-rails] drop_hold start: gone=" << gone.size() << "\n" << std::flush;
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
                std::cerr << "[route-rails] drop_hold round " << round << ": held_pads=" << held_pads.size() << " held_items=" << held.size() << "\n" << std::flush;
                TrackLaying again = laid_on(copper_into(planned, board, held, planned_family), project, setup, off, leading, nullptr, extra_held_senses, out.deferred_senses);
                again.leading_used = leading;
                if (again.refused != no_net) {
                    out = std::move(again);
                    break;
                }
                gone = lost(again);
                std::cerr << "[route-rails] drop_hold round " << round << " done: gone=" << gone.size() << "\n" << std::flush;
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

TrackLaying lay_tracks(const std::string& planned, const JsonNode& project, const RunSetup& setup, const std::map<int, TrackedRail>& off, const std::vector<Item>& extra_held,
                       const std::vector<Item>& extra_held_senses, const std::set<int>& seed_leading, bool seed_defer) {
    const auto started = std::chrono::steady_clock::now();
    if (off.empty() && setup.taps.empty()) return {};
    const Board board = loaded_board(planned, project, setup);
    TrackLaying out;
    bool laid = false;
    if (extra_held.empty() && extra_held_senses.empty() && !off.empty()) {
        const std::vector<Item> proactive = proactive_single_layer_witnesses(board, setup, off);
        if (!proactive.empty()) {
            TrackLaying with_pro = lay_tracks_with(planned, board, project, setup, off, proactive, {}, seed_leading, seed_defer);
            if (with_pro.refused == no_net) {
                with_pro.held = proactive;
                out = std::move(with_pro);
                laid = true;
            } else if (with_pro.why.find("shut in by parts and fixed copper alone") != std::string::npos ||
                       with_pro.why.find("no way is left through copper that can move") != std::string::npos ||
                       with_pro.why.find("before the budget was spent") != std::string::npos) {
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
        out = lay_tracks_with(planned, board, project, setup, off, extra_held, extra_held_senses, seed_leading, seed_defer);
        if (out.refused == no_net && !extra_held.empty()) out.held = extra_held;
    }
    out.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    return out;
}

std::vector<Item> shut_corridor_witness(const Board& base_board, const World& base_world, const RunSetup& setup, const ShutPad& shut,
                                        const std::vector<Item>* prefer_avoid) {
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
    const auto run_witness_search = [&](const World& w, const SearchSetup& base_search) -> std::vector<Item> {
        const auto settle = [&](std::size_t most, const auto& search_once) {
            SearchSetup wanted = base_search;
            for (std::size_t budget = static_cast<std::size_t>(constants::probe_budget.value);; budget *= static_cast<std::size_t>(constants::probe_growth.value)) {
                wanted.budget = std::min(budget, most);
                SearchResult result = search_once(wanted);
                if (result.path || !result.exhausted || wanted.budget == most) return result;
            }
        };
        if (on_plane && tap == base_board.taps.end()) {
            const SearchResult dropped = settle(base_search.budget, [&](const SearchSetup& wanted) { return find_plane_drop(w, wanted, net, sources); });
            if (dropped.path) return dropped.path->items;
        }
        if (!goals.empty()) {
            double nearest = std::numeric_limits<double>::max();
            for (const std::size_t goal : goals)
                for (const std::size_t source : sources) nearest = std::min(nearest, length_of(middle(base_board.fixed[source]), middle(base_board.fixed[goal])));
            const std::size_t most = tap != base_board.taps.end()
                ? base_search.budget
                : std::max(static_cast<std::size_t>(constants::budget_floor.value),
                           static_cast<std::size_t>(static_cast<double>(base_search.budget) * nearest / constants::budget_span.value));
            const SearchResult result = settle(most, [&](const SearchSetup& wanted) { return find_path(w, wanted, net, sources, goals); });
            if (result.path) return result.path->items;
        }
        return {};
    };
    if (prefer_avoid != nullptr && !prefer_avoid->empty()) {
        World scratch(base_board);
        for (const Item& item : base_world.routed()) scratch.add(item);
        const std::size_t soft_from = scratch.size();
        for (const Item& item : *prefer_avoid)
            if (item.net != net) scratch.add(item);
        if (scratch.size() > soft_from) {
            SearchSetup soft_search = search;
            soft_search.soft_from = soft_from;
            std::vector<Item> soft_path = run_witness_search(scratch, soft_search);
            if (!soft_path.empty()) return soft_path;
        }
    }
    return run_witness_search(base_world, search);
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

}
