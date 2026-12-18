#include "route_run_internal.hpp"

#include "schgen/route_checkpoint.hpp"
#include "schgen/route_global.hpp"

#include "schgen/route_ampacity.hpp"
#include "schgen/route_branch.hpp"
#include "schgen/route_check.hpp"

#include "schgen/route_pair.hpp"
#include "schgen/route_meander.hpp"
#include "schgen/route_power.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <deque>
#include <iomanip>
#include <sstream>
#include <map>
#include <random>
#include <set>
#include <numeric>
#include <functional>
#include <limits>
#include <chrono>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace schgen::route {
using namespace run_detail;
namespace {

struct Exit {
    std::size_t pad = 0;
    Point centre, end;
    bool along_x = false;
    Nm sign = 1, narrow = 0, length = 0;
    std::size_t rank = 0;
    bool same_net_run = false;
};

std::optional<Conflict> shut_by(const World& world, const Exit& exit) {
    const Item& pad = world.board().fixed[exit.pad];
    Item stub{ItemKind::track, pad.net, pad.first, pad.first, capsule(exit.centre, exit.end, (stub_floor_of(world.board(), pad.net) + 1) / 2), 0, {}, 0};
    if (world.item(exit.pad).sense) {
        stub.sense = true;
        stub.owner = pad.owner;
    }
    return world.conflict(stub);
}

std::vector<Exit> crowded_exits(const World& world, bool turn) {
    const Board& board = world.board();
    std::map<std::string, std::vector<std::size_t>> parts, every;
    for (std::size_t id = 0; id < board.fixed.size(); ++id) {
        const Item& item = board.fixed[id];
        if (item.kind != ItemKind::pad) continue;
        const std::string part = item.owner.substr(0, item.owner.find('.'));
        every[part].push_back(id);
        if (item.first == item.last) parts[part].push_back(id);
    }
    std::vector<Exit> exits;
    for (const auto& [name, ids] : parts) {
        if (ids.size() < static_cast<std::size_t>(constants::dense_pins.value)) continue;
        double middle_x = 0, middle_y = 0;
        const std::vector<std::size_t>& all = every.at(name);
        for (const std::size_t id : all) {
            middle_x += static_cast<double>(centre_of(board.fixed[id]).x);
            middle_y += static_cast<double>(centre_of(board.fixed[id]).y);
        }
        middle_x /= static_cast<double>(all.size());
        middle_y /= static_cast<double>(all.size());
        for (const std::size_t id : ids) {
            const Item& pad = board.fixed[id];
            if (pad.net == no_net) continue;
            const Box bound = pad.shape.bound();
            const Nm wide = bound.x1 - bound.x0, tall = bound.y1 - bound.y0;
            if (wide == tall) continue;
            const NetClass& entry = board.rules.classes[board.nets[static_cast<std::size_t>(pad.net)].net_class];
            bool crowded = false;
            for (const std::size_t other : ids)
                if (other != id && !apart(pad.shape, board.fixed[other].shape, entry.track + 2 * entry.clearance)) crowded = true;
            if (!crowded) continue;
            const Point centre = centre_of(pad);
            const bool long_x = wide > tall;
            const auto outward = [&](bool along_x) { return (along_x ? static_cast<double>(centre.x) >= middle_x : static_cast<double>(centre.y) >= middle_y) ? Nm{1} : Nm{-1}; };
            const auto exit_along = [&](bool along_x, Nm sign) {
                const Nm length = along_x ? wide : tall;
                const Nm reach = length / 2 + board.rules.vias[entry.via].pad + entry.clearance;
                return Exit{id, centre, along_x ? Point{centre.x + sign * reach, centre.y} : Point{centre.x, centre.y + sign * reach}, along_x, sign, std::min(wide, tall), length, 0};
            };
            const std::array tried{exit_along(long_x, outward(long_x)), exit_along(!long_x, outward(!long_x)), exit_along(!long_x, -outward(!long_x)),
                                   exit_along(long_x, -outward(long_x))};
            const auto open = std::find_if(tried.begin(), tried.end(), [&](const Exit& exit) { return !shut_by(world, exit); });
            exits.push_back(!turn || open == tried.end() ? tried.front() : *open);
        }
    }
    std::map<std::tuple<std::string, bool, Nm, Nm>, std::vector<std::size_t>> rows;
    const Nm row_step = static_cast<Nm>(constants::stub_step.value);
    for (std::size_t index = 0; index < exits.size(); ++index) {
        const Exit& exit = exits[index];
        const std::string& owner = board.fixed[exit.pad].owner;
        const Nm raw_line = exit.along_x ? exit.centre.x : exit.centre.y;
        const Nm bucket_line = raw_line >= 0 ? (raw_line + row_step / 2) / row_step : (raw_line - row_step / 2) / row_step;
        rows[{owner.substr(0, owner.find('.')), exit.along_x, exit.sign, bucket_line}].push_back(index);
    }
    for (auto& [key, members] : rows) {
        std::sort(members.begin(), members.end(), [&](std::size_t a, std::size_t b) {
            return exits[a].along_x ? exits[a].centre.y < exits[b].centre.y : exits[a].centre.x < exits[b].centre.x;
        });
        for (std::size_t rank = 0; rank < members.size(); ++rank) exits[members[rank]].rank = rank;
        for (std::size_t start = 0; start < members.size();) {
            const int group_net = board.fixed[exits[members[start]].pad].net;
            std::size_t stop = start + 1;
            while (stop < members.size() && board.fixed[exits[members[stop]].pad].net == group_net) ++stop;
            if (stop - start >= 2) {
                for (std::size_t k = start; k < stop; ++k) exits[members[k]].same_net_run = true;
                const bool ax = exits[members[start]].along_x;
                const Nm sgn = exits[members[start]].sign;
                Nm outer_coord = ax ? exits[members[start]].end.x : exits[members[start]].end.y;
                Nm inner_coord = outer_coord;
                for (std::size_t k = start + 1; k < stop; ++k) {
                    const Nm c = ax ? exits[members[k]].end.x : exits[members[k]].end.y;
                    if (sgn > 0) {
                        outer_coord = std::max(outer_coord, c);
                        inner_coord = std::min(inner_coord, c);
                    } else {
                        outer_coord = std::min(outer_coord, c);
                        inner_coord = std::max(inner_coord, c);
                    }
                }
                if (outer_coord != inner_coord) {
                    for (const Nm target_coord : {outer_coord, inner_coord}) {
                        bool all_clear = true;
                        for (std::size_t k = start; k < stop; ++k) {
                            Exit cand = exits[members[k]];
                            if (ax) cand.end.x = target_coord;
                            else cand.end.y = target_coord;
                            if (shut_by(world, cand)) {
                                all_clear = false;
                                break;
                            }
                        }
                        if (all_clear) {
                            for (std::size_t k = start; k < stop; ++k) {
                                if (ax) exits[members[k]].end.x = target_coord;
                                else exits[members[k]].end.y = target_coord;
                            }
                            break;
                        }
                    }
                }
            }
            start = stop;
        }
    }
    return exits;
}

std::vector<std::size_t> reach_of(const World& world, int net, const std::vector<std::size_t>& from, const std::set<std::size_t>& copper, std::set<std::size_t>& pads) {
    std::vector<std::size_t> queue = from, found;
    std::set<std::size_t> seen(from.begin(), from.end());
    for (std::size_t next = 0; next < queue.size(); ++next)
        for (const std::size_t id : world.meeting(world.item(queue[next]))) {
            const Item& other = world.item(id);
            if (other.net != net || !seen.insert(id).second) continue;
            if (other.kind == ItemKind::pad) {
                pads.insert(id);
                continue;
            }
            if (copper.count(id) == 0) continue;
            queue.push_back(id);
            found.push_back(id);
        }
    std::sort(found.begin(), found.end());
    return found;
}

struct KelvinPair {
    std::size_t state_a = 0, term_a = 0;
    std::size_t state_b = 0, term_b = 0;
    std::string owner_a, owner_b;
    std::string ic_ref, target_ref;
    double span = 0.0;
};

std::vector<KelvinPair> kelvin_sense_pairs(const Board& board, const std::vector<State>& states) {
    std::map<std::string, std::set<std::string>> part_pads;
    for (const Item& item : board.fixed) {
        if (item.kind != ItemKind::pad || item.owner.empty()) continue;
        const std::size_t dot = item.owner.find('.');
        if (dot == std::string::npos || dot == 0 || dot + 1 >= item.owner.size()) continue;
        part_pads[item.owner.substr(0, dot)].insert(item.owner.substr(dot + 1));
    }
    struct TapEntry {
        std::size_t state = 0, term = 0;
        std::string owner, ic_pin, target_pad;
    };
    std::map<std::pair<std::string, std::string>, std::vector<TapEntry>> groups;
    for (std::size_t s = 0; s < states.size(); ++s) {
        const State& st = states[s];
        if (st.coupled) continue;
        for (std::size_t t = 0; t < st.job.terminals.size(); ++t) {
            if (t >= st.taps.size() || st.taps[t].empty()) continue;
            if (st.job.plane && t < st.done.size() && st.done[t] != 0) continue;
            if (!st.job.plane && t < st.sensed.size() && !st.sensed[t].empty()) continue;
            std::string src_owner;
            for (const std::size_t id : st.job.terminals[t].items)
                if (board.taps.count(board.fixed[id].owner) != 0) {
                    src_owner = board.fixed[id].owner;
                    break;
                }
            if (src_owner.empty()) src_owner = board.fixed[st.job.terminals[t].items.front()].owner;
            const std::string& dst_owner = board.fixed[st.taps[t].front()].owner;
            const std::size_t sdot = src_owner.find('.');
            const std::size_t ddot = dst_owner.find('.');
            if (sdot == std::string::npos || sdot == 0 || sdot + 1 >= src_owner.size()) continue;
            if (ddot == std::string::npos || ddot == 0 || ddot + 1 >= dst_owner.size()) continue;
            const std::string ic_ref = src_owner.substr(0, sdot);
            const std::string ic_pin = src_owner.substr(sdot + 1);
            const std::string target_ref = dst_owner.substr(0, ddot);
            const std::string target_pad = dst_owner.substr(ddot + 1);
            const auto pit = part_pads.find(target_ref);
            if (pit == part_pads.end() || pit->second.size() != 2) continue;
            groups[{ic_ref, target_ref}].push_back({s, t, src_owner, ic_pin, target_pad});
        }
    }
    std::vector<KelvinPair> out;
    for (const auto& [key, entries] : groups) {
        if (entries.size() != 2) continue;
        const TapEntry& a = entries[0];
        const TapEntry& b = entries[1];
        if (a.ic_pin == b.ic_pin || a.target_pad == b.target_pad || states[a.state].job.net == states[b.state].job.net) continue;
        const Point near_a = states[a.state].job.terminals[a.term].centre;
        const Point near_b = states[b.state].job.terminals[b.term].centre;
        const Point far_a = centre_of(board.fixed[states[a.state].taps[a.term].front()]);
        const Point far_b = centre_of(board.fixed[states[b.state].taps[b.term].front()]);
        const Point near_mid{(near_a.x + near_b.x) / 2, (near_a.y + near_b.y) / 2};
        const Point far_mid{(far_a.x + far_b.x) / 2, (far_a.y + far_b.y) / 2};
        out.push_back({a.state, a.term, b.state, b.term, a.owner, b.owner, key.first, key.second, length_of(near_mid, far_mid)});
    }
    std::stable_sort(out.begin(), out.end(), [](const KelvinPair& a, const KelvinPair& b) {
        if (a.span != b.span) return a.span < b.span;
        if (a.ic_ref != b.ic_ref) return a.ic_ref < b.ic_ref;
        return a.target_ref < b.target_ref;
    });
    return out;
}

}

namespace run_detail {

Stubs lay_stubs(World& world, std::vector<State>& states, std::vector<Lane>& lanes, const SearchSetup& setup, const std::set<int>& paired, Keeper& keeper, bool partial) {
    const Board& board = world.board();
    std::map<std::string, std::size_t> fixed_pads_named;
    for (const Item& item : board.fixed)
        if (item.kind == ItemKind::pad) ++fixed_pads_named[item.owner];
    struct NetFlow {
        double fed = 0.0, drawn = 0.0, max_feed = 0.0;
        bool boundless = false;
    };
    std::map<int, NetFlow> net_flows;
    for (const Item& item : board.fixed) {
        if (item.net == no_net || item.kind != ItemKind::pad) continue;
        const auto count_it = fixed_pads_named.find(item.owner);
        const BranchNode node = branch_node(board, item, count_it != fixed_pads_named.end() ? count_it->second : 0);
        NetFlow& flow = net_flows[item.net];
        flow.fed += node.fed;
        flow.drawn += node.drawn;
        flow.max_feed = std::max(flow.max_feed, node.fed);
        flow.boundless = flow.boundless || node.boundless;
    }
    std::map<int, double> unbalanced_whole;
    for (const auto& kv : net_flows) {
        const int net_id = kv.first;
        const NetFlow& flow = kv.second;
        if (flow.boundless) continue;
        const bool is_plane = std::any_of(board.rules.layers.begin(), board.rules.layers.end(), [&](const Layer& layer) {
            return layer.kind == LayerKind::plane && layer.carries(net_id);
        });
        if (is_plane) continue;
        const double ratio = flow.drawn > 0.0 ? flow.fed / flow.drawn : 0.0;
        const double copies = std::round(ratio);
        const bool ored = flow.drawn > 0.0 && copies >= constants::ored_sources_min.value &&
                          std::abs(ratio - copies) <= constants::balance_slack.value * copies &&
                          flow.max_feed <= flow.drawn * (1.0 + constants::balance_slack.value);
        const double whole = ored ? flow.drawn : std::max(flow.fed, flow.drawn);
        if (whole <= 0.0) continue;
        const bool balanced = ored || std::abs(flow.fed - flow.drawn) <= constants::balance_slack.value * whole;
        if (!balanced) unbalanced_whole[net_id] = whole;
    }
    std::map<std::size_t, Item> stub_of;
    std::map<std::size_t, Lane> lane_of;
    std::map<std::size_t, Exit> exit_of;
    for (const Exit& exit : crowded_exits(world, true)) {
        exit_of.emplace(exit.pad, exit);
        const Item& pad = board.fixed[exit.pad];
        const Net& net_entry = board.nets[static_cast<std::size_t>(pad.net)];
        const NetClass& entry = board.rules.classes[net_entry.net_class];
        const Nm floor = stub_floor_width(board, entry);
        const bool is_sense = world.item(exit.pad).sense || board.taps.count(pad.owner) != 0;
        double pad_amps = 0.0;
        if (!is_sense) {
            if (const auto st_it = board.pin_current.find(pad.owner); st_it != board.pin_current.end()) {
                const std::size_t n_pads = std::max<std::size_t>(1, pads_named(board, pad));
                pad_amps = std::abs(st_it->second) / static_cast<double>(n_pads);
            }
            if (const auto ub_it = unbalanced_whole.find(pad.net); ub_it != unbalanced_whole.end()) {
                pad_amps = std::max(pad_amps, ub_it->second);
            }
        }
        const Nm carry_w = pad_amps > 0.0 && board.rules.layers[pad.first].copper > 0
                               ? width_for(pad_amps, board.rules.layers[pad.first].copper, pad.first > 0 && pad.first + 1 < board.rules.layers.size())
                               : Nm{0};
        const Nm step_floor = (!is_sense && unbalanced_whole.count(pad.net) != 0 && carry_w > 0)
                                  ? std::max(floor, std::min(carry_w, exit.narrow))
                                  : floor;
        const Nm track_pref = is_sense && !board.rules.classes.empty()
                                  ? std::min(entry.track, board.rules.classes.front().track)
                                  : std::max(entry.track, carry_w);
        const Nm wanted = is_sense
                              ? std::max(floor, std::min(track_pref, exit.narrow))
                              : std::max({step_floor, std::min(track_pref, exit.narrow), net_entry.min_track});
        for (Nm width = wanted; width >= step_floor; width -= static_cast<Nm>(constants::stub_step.value)) {
            Item stub{ItemKind::track, pad.net, pad.first, pad.first, capsule(exit.centre, exit.end, (std::max(width, step_floor) + 1) / 2), 0, {}, 0};
            if (is_sense) {
                stub.sense = true;
                stub.owner = pad.owner;
            }
            if (world.conflict(stub)) continue;
            stub_of.emplace(exit.pad, stub);
            const Nm far = static_cast<Nm>(constants::lane_length.value), side = exit.narrow / 2 + entry.clearance;
            const Point end = exit.end;
            const Point beyond = exit.along_x ? Point{end.x + exit.sign * far, end.y} : Point{end.x, end.y + exit.sign * far};
            lane_of.emplace(exit.pad, Lane{Box{std::min(end.x, beyond.x) - (exit.along_x ? 0 : side), std::min(end.y, beyond.y) - (exit.along_x ? side : 0),
                                               std::max(end.x, beyond.x) + (exit.along_x ? 0 : side), std::max(end.y, beyond.y) + (exit.along_x ? side : 0)},
                                           pad.first, pad.net, 0, end});
            break;
        }
    }
    using RowKey = std::tuple<std::string, bool, Nm, Nm>;
    const Nm row_step = static_cast<Nm>(constants::stub_step.value);
    const auto row_key_of = [&](const Exit& exit) -> RowKey {
        const std::string& owner = board.fixed[exit.pad].owner;
        const Nm raw_line = exit.along_x ? exit.centre.x : exit.centre.y;
        const Nm bucket_line = raw_line >= 0 ? (raw_line + row_step / 2) / row_step : (raw_line - row_step / 2) / row_step;
        return {owner.substr(0, owner.find('.')), exit.along_x, exit.sign, bucket_line};
    };
    std::map<RowKey, std::set<std::size_t>> pair_row_ranks;
    for (const auto& [pad_id, exit] : exit_of)
        if (paired.count(board.fixed[pad_id].net) != 0) pair_row_ranks[row_key_of(exit)].insert(exit.rank);
    const auto adjacent_to_pair = [&](const Exit& exit) {
        const auto found = pair_row_ranks.find(row_key_of(exit));
        if (found == pair_row_ranks.end()) return false;
        const std::size_t r = exit.rank;
        return (r > 0 && found->second.count(r - 1) != 0) || found->second.count(r + 1) != 0;
    };
    const auto open_ahead = [&](const Exit& way, const Lane& lane, int net) {
        const Nm far = way.along_x ? lane.box.x1 - lane.box.x0 : lane.box.y1 - lane.box.y0;
        const Point beyond = way.along_x ? Point{way.end.x + way.sign * far, way.end.y} : Point{way.end.x, way.end.y + way.sign * far};
        const Item ahead{ItemKind::track, net, lane.layer, lane.layer, capsule(way.end, beyond, (stub_floor_of(board, net) + 1) / 2), 0, {}, 0};
        const std::vector<std::size_t> met = world.conflicts(ahead);
        return within(ahead.shape, board.outline, board.rules.edge_clearance) && std::none_of(met.begin(), met.end(), [&](std::size_t other) { return other < board.fixed.size(); });
    };
    const auto turned_in = [&](const Exit& exit, bool to_plane, const std::vector<std::size_t>& planted) -> std::vector<std::size_t> {
        const Item& pad = board.fixed[exit.pad];
        const Net& net_entry = board.nets[static_cast<std::size_t>(pad.net)];
        const NetClass& entry = board.rules.classes[net_entry.net_class];
        const Nm floor = stub_floor_width(board, entry);
        Nm width = std::max({floor, std::min(entry.track, exit.narrow), net_entry.min_track});
        for (; width > floor; width -= static_cast<Nm>(constants::stub_step.value)) {
            const Point probe_end = exit.along_x ? Point{exit.centre.x - exit.sign * (exit.length / 2 + setup.pitch), exit.centre.y}
                                                 : Point{exit.centre.x, exit.centre.y - exit.sign * (exit.length / 2 + setup.pitch)};
            if (!world.conflict(Item{ItemKind::track, pad.net, pad.first, pad.first, capsule(exit.centre, probe_end, (width + 1) / 2), 0, {}, 0})) break;
        }
        width = std::max(width, floor);
        for (Nm reach = exit.length / 2 + setup.pitch; to_plane && reach <= exit.length / 2 + setup.neck; reach += setup.pitch) {
            const Point at = exit.along_x ? Point{exit.centre.x - exit.sign * reach, exit.centre.y} : Point{exit.centre.x, exit.centre.y - exit.sign * reach};
            const auto joins = std::find_if(planted.begin(), planted.end(), [&](std::size_t id) {
                const Item& item = board.fixed[id];
                return item.kind == ItemKind::pad && item.first <= pad.first && pad.first <= item.last && touching(disc(at, (width + 1) / 2), item.shape);
            });
            if (joins != planted.end()) {
                const Item link{ItemKind::track, pad.net, pad.first, pad.first, capsule(exit.centre, at, (width + 1) / 2), 0, {}, 0};
                if (world.conflict(link)) break;
                const std::size_t mark = world.mark();
                const std::vector<std::size_t> joined{world.add(link)};
                if (laid_sound(world, mark, joined)) return joined;
                break;
            }
            const Item probe{ItemKind::track, pad.net, pad.first, pad.first, disc(at, (width + 1) / 2), 0, {}, 0};
            for (const std::size_t other_id : world.meeting(probe)) {
                const Item& other = world.item(other_id);
                if (other.kind != ItemKind::via || other.net != pad.net || other.sense || !stands_in_own_plane(board, other)) continue;
                const Item link{ItemKind::track, pad.net, pad.first, pad.first, capsule(exit.centre, other.shape.core[0], (width + 1) / 2), 0, {}, 0};
                if (world.conflict(link)) continue;
                const std::size_t mark = world.mark();
                const std::vector<std::size_t> joined{world.add(link)};
                if (laid_sound(world, mark, joined)) return joined;
            }
        }
        const Nm base_start = exit.length / 2 + board.rules.vias[entry.via].pad / 2;
        const Nm dam = static_cast<Nm>(constants::mask_dam_gap.value);
        const Nm vip_inset = setup.strict_dam ? static_cast<Nm>(constants::vip_edge_inset.value) : Nm{0};
        const auto try_inward = [&](Nm from_reach, Nm to_reach) -> std::vector<std::size_t> {
            for (Nm reach = from_reach; reach <= to_reach; reach += setup.pitch) {
                const Point at = exit.along_x ? Point{exit.centre.x - exit.sign * reach, exit.centre.y} : Point{exit.centre.x, exit.centre.y - exit.sign * reach};
                const Item drilled = via(board, pad.net, at);
                const Item link{ItemKind::track, pad.net, pad.first, pad.first, capsule(exit.centre, at, (width + 1) / 2), 0, {}, 0};
                if (!within(drilled.shape, board.outline, board.rules.edge_clearance) || world.conflict(drilled) || world.conflict(link) || !world.has_pad_mask_dam(drilled, dam, vip_inset) || !via_vip_inset_ok(world, drilled) || !world.pours_admit(drilled)) continue;
                bool lands = false;
                const bool fouls = !world.pierces_safely(drilled);
                for (std::size_t layer = drilled.first; layer <= drilled.last; ++layer) {
                    const Layer& on = board.rules.layers[layer];
                    if (on.kind == LayerKind::plane && on.carries(pad.net) && on.holds(pad.net, at, drilled.shape.radius + entry.clearance)) lands = true;
                }
                if (fouls || (to_plane && !lands)) continue;
                const std::size_t mark = world.mark();
                const std::size_t first = world.add(link);
                const std::vector<std::size_t> escape = has_same_via(world, drilled) ? std::vector<std::size_t>{first} : std::vector<std::size_t>{first, world.add(drilled)};
                if (laid_sound(world, mark, escape)) return escape;
            }
            return {};
        };
        return try_inward(base_start + dam, base_start + setup.neck);
    };
    const auto turned_out_plane = [&](const Exit& exit) -> std::vector<std::size_t> {
        const Item& pad = board.fixed[exit.pad];
        const Net& net_entry = board.nets[static_cast<std::size_t>(pad.net)];
        const NetClass& entry = board.rules.classes[net_entry.net_class];
        const Nm floor = stub_floor_width(board, entry);
        Nm width = std::max({floor, std::min(entry.track, exit.narrow), net_entry.min_track});
        for (; width > floor; width -= static_cast<Nm>(constants::stub_step.value)) {
            if (!world.conflict(Item{ItemKind::track, pad.net, pad.first, pad.first, capsule(exit.centre, exit.end, (width + 1) / 2), 0, {}, 0})) break;
        }
        width = std::max(width, floor);
        const Nm base_start = exit.length / 2 + board.rules.vias[entry.via].pad / 2;
        const Nm dam = static_cast<Nm>(constants::mask_dam_gap.value);
        const Nm vip_inset = setup.strict_dam ? static_cast<Nm>(constants::vip_edge_inset.value) : Nm{0};
        for (Nm reach = base_start + dam; reach <= base_start + setup.neck; reach += setup.pitch) {
            const Point at = exit.along_x ? Point{exit.centre.x + exit.sign * reach, exit.centre.y} : Point{exit.centre.x, exit.centre.y + exit.sign * reach};
            const Item drilled = via(board, pad.net, at);
            const Item link{ItemKind::track, pad.net, pad.first, pad.first, capsule(exit.centre, at, (width + 1) / 2), 0, {}, 0};
            if (!within(drilled.shape, board.outline, board.rules.edge_clearance) || world.conflict(drilled) || world.conflict(link) ||
                !world.has_pad_mask_dam(drilled, dam, vip_inset) || !world.pierces_safely(drilled) || !via_vip_inset_ok(world, drilled) || !world.pours_admit(drilled))
                continue;
            bool lands = false;
            for (std::size_t layer = drilled.first; layer <= drilled.last; ++layer) {
                const Layer& on = board.rules.layers[layer];
                if (on.kind == LayerKind::plane && on.carries(pad.net) && on.holds(pad.net, at, drilled.shape.radius + entry.clearance, world.plane(layer))) lands = true;
            }
            if (!lands) continue;
            const std::size_t mark = world.mark();
            const std::size_t first = world.add(link);
            const std::vector<std::size_t> escape = has_same_via(world, drilled) ? std::vector<std::size_t>{first} : std::vector<std::size_t>{first, world.add(drilled)};
            if (laid_sound(world, mark, escape)) return escape;
        }
        return {};
    };
    Stubs made;
    struct Placed {
        std::vector<std::size_t> items;
        bool inward = false, drilled = false, lands = false;
    };
    for (State& state : states) {
        state.stubs.assign(state.job.terminals.size(), {});
        const NetClass& entry = board.rules.classes[board.nets[static_cast<std::size_t>(state.job.net)].net_class];
        if (state.job.plane && state.done.empty()) {
            state.done.assign(state.job.terminals.size(), 0);
            state.drops.assign(state.job.terminals.size(), {});
            state.leans.assign(state.job.terminals.size(), 0);
        }
        for (std::size_t index = 0; index < state.job.terminals.size(); ++index)
            for (const std::size_t id : state.job.terminals[index].items) {
                const auto exit = exit_of.find(id);
                if (exit == exit_of.end() || !state.stubs[index].empty() || (state.job.plane && state.done[index]) || (!state.held.empty() && state.held[index])) continue;
                const bool tapped = !state.taps.empty() && !state.taps[index].empty();
                const bool bulk_multi = state.job.plane && board.nets[static_cast<std::size_t>(state.job.net)].bulk && !state.amps.empty() &&
                                        state.amps[index] >= constants::power_redundant_via_amps.value;
                const bool single = !tapped && !bulk_multi && (state.amps.empty() || vias_for(state.amps[index], board.rules.vias[entry.via].drill) <= 1);
                const auto planned = lane_of.find(id);
                const bool cut = planned != lane_of.end() && !open_ahead(exit->second, planned->second, state.job.net);
                const bool near_pair_row = adjacent_to_pair(exit->second);
                const bool hold_same_net_run = !state.job.plane && exit->second.same_net_run && !tapped && paired.count(state.job.net) == 0;
                Placed placed;
                const auto place = [&]() -> std::vector<std::size_t> {
                    placed = {};
                    if (state.job.plane && single && board.rules.pad_vias) {
                        const Item& pad = board.fixed[id];
                        const Point at = exit->second.centre;
                        const Item drilled = via(board, pad.net, at);
                        const Nm dam = static_cast<Nm>(constants::mask_dam_gap.value);
                        const Nm vip_inset = setup.strict_dam ? static_cast<Nm>(constants::vip_edge_inset.value) : Nm{0};
                        const Nm min_inset = std::max(vip_inset, static_cast<Nm>(vip_min_inset.value));
                        bool lands = false;
                        for (std::size_t layer = drilled.first; layer <= drilled.last; ++layer) {
                            const Layer& on = board.rules.layers[layer];
                            if (on.kind == LayerKind::plane && on.carries(pad.net) &&
                                on.holds(pad.net, at, drilled.shape.radius + entry.clearance, world.plane(layer)) &&
                                world.lands_on_main_plane(layer, drilled)) {
                                lands = true;
                                break;
                            }
                        }
                        if (lands && contains_disc(pad.shape, at, drilled.shape.radius + min_inset) &&
                            within(drilled.shape, board.outline, board.rules.edge_clearance) &&
                            !has_same_via(world, drilled) && !world.conflict(drilled) &&
                            world.via_connects_plane(drilled) && world.pierces_safely(drilled) &&
                            world.pours_admit(drilled) && world.has_pad_mask_dam(drilled, dam, min_inset)) {
                            const std::size_t mark = world.mark();
                            const std::vector<std::size_t> vip_items{world.add(drilled)};
                            if (laid_sound(world, mark, vip_items)) {
                                placed = {vip_items, false, true, true};
                                return vip_items;
                            }
                        }
                    }
                    if (!hold_same_net_run && !near_pair_row && paired.count(state.job.net) == 0 && single && (state.job.plane || exit->second.rank % 2 == 1 || cut)) {
                        const std::vector<std::size_t> escape = turned_in(exit->second, state.job.plane, state.job.planted);
                        if (!escape.empty()) {
                            placed = {escape, true, false, state.job.plane};
                            return escape;
                        }
                        if (state.job.plane) {
                            const std::vector<std::size_t> out_escape = turned_out_plane(exit->second);
                            if (!out_escape.empty()) {
                                placed = {out_escape, false, true, true};
                                return out_escape;
                            }
                        }
                    }
                    const auto found = stub_of.find(id);
                    if (found == stub_of.end()) return {};
                    Item laid = found->second;
                    if (tapped) {
                        laid.sense = true;
                        laid.owner = board.fixed[id].owner;
                    }
                    if (world.conflict(laid)) return {};
                    const std::size_t before = world.mark();
                    const std::size_t stub = world.add(laid);
                    if (!laid_sound(world, before, {stub})) return {};
                    placed.items = {stub};
                    if (!hold_same_net_run && !near_pair_row && paired.count(state.job.net) == 0 && single && exit->second.rank % 2 == 1) {
                        const Nm dam = static_cast<Nm>(constants::mask_dam_gap.value);
                        const Nm vip_inset = setup.strict_dam ? static_cast<Nm>(constants::vip_edge_inset.value) : Nm{0};
                        const Nm min_outer = exit->second.length / 2 + board.rules.vias[entry.via].pad / 2 + dam;
                        const Nm cur_outer = static_cast<Nm>(std::llround(length_of(exit->second.centre, exit->second.end)));
                        const Point dam_end = exit->second.along_x ? Point{exit->second.centre.x + exit->second.sign * min_outer, exit->second.centre.y}
                                                                   : Point{exit->second.centre.x, exit->second.centre.y + exit->second.sign * min_outer};
                        std::vector<Point> sites;
                        if (cur_outer < min_outer) sites.push_back(dam_end);
                        else sites.push_back(exit->second.end);
                        for (const Point& site : sites) {
                            const Item drilled = via(board, state.job.net, site);
                            const bool fouls = !within(drilled.shape, board.outline, board.rules.edge_clearance) || world.conflict(drilled).has_value() ||
                                               !world.pierces_safely(drilled) || !world.has_pad_mask_dam(drilled, dam, vip_inset) ||
                                               !via_vip_inset_ok(world, drilled) || !world.pours_admit(drilled);
                            if (fouls) continue;
                            bool site_lands = false;
                            for (std::size_t layer = drilled.first; layer <= drilled.last; ++layer) {
                                const Layer& on = board.rules.layers[layer];
                                if (on.kind == LayerKind::plane && on.carries(state.job.net) &&
                                    on.holds(state.job.net, site, drilled.shape.radius + entry.clearance, world.plane(layer)) &&
                                    world.lands_on_main_plane(layer, drilled))
                                    site_lands = true;
                            }
                            if (state.job.plane && !site_lands) continue;
                            const std::size_t holed = world.mark();
                            std::vector<std::size_t> check_items{stub};
                            if (site != exit->second.end) {
                                Item ext = laid;
                                ext.shape = capsule(exit->second.end, site, laid.shape.radius);
                                if (world.conflict(ext)) {
                                    world.rollback(holed);
                                    continue;
                                }
                                check_items.push_back(world.add(ext));
                            }
                            if (!has_same_via(world, drilled)) check_items.push_back(world.add(drilled));
                            if (laid_sound(world, holed, check_items)) {
                                for (std::size_t ci = 1; ci < check_items.size(); ++ci) placed.items.push_back(check_items[ci]);
                                placed.drilled = true;
                                placed.lands = site_lands;
                                break;
                            }
                        }
                    }
                    return placed.items;
                };
                if (keeper.lay(world, place).empty()) continue;
                ++made.laid;
                if (placed.inward) ++made.inward;
                if (placed.drilled) ++made.drilled;
                if ((placed.inward || placed.drilled) && state.job.plane && placed.lands) {
                    state.done[index] = 1;
                    state.drops[index] = placed.items;
                    state.items.insert(state.items.end(), placed.items.begin(), placed.items.end());
                    ++state.outcome.joined;
                    state.outcome.vias += static_cast<std::size_t>(std::count_if(placed.items.begin(), placed.items.end(), [&](std::size_t item) { return world.item(item).kind == ItemKind::via; }));
                    continue;
                }
                state.stubs[index] = placed.items;
                if (placed.inward || placed.drilled || cut) continue;
                Lane lane = lane_of.at(id);
                lane.stub = placed.items.front();
                lanes.push_back(lane);
            }
    }
    if (partial) {
        std::set<int> routing_nets;
        for (const State& state : states) routing_nets.insert(state.job.net);
        for (const auto& [pad_id, lane] : lane_of) {
            const int net = board.fixed[pad_id].net;
            if (routing_nets.count(net) != 0) continue;
            const auto exit = exit_of.find(pad_id);
            if (exit == exit_of.end()) continue;
            Lane guard = lane;
            guard.stub = pad_id;
            if (!open_ahead(exit->second, lane, net)) {
                const Exit& way = exit->second;
                const NetClass& entry = board.rules.classes[board.nets[static_cast<std::size_t>(net)].net_class];
                const Nm side = way.narrow / 2 + entry.clearance;
                guard.box = Box{std::min(way.centre.x, way.end.x) - (way.along_x ? 0 : side), std::min(way.centre.y, way.end.y) - (way.along_x ? side : 0),
                                std::max(way.centre.x, way.end.x) + (way.along_x ? 0 : side), std::max(way.centre.y, way.end.y) + (way.along_x ? side : 0)};
            }
            lanes.push_back(guard);
        }
    }
    return made;
}

void lift(World& world, State& state) {
    if (state.coupled) return;
    state.resumed = false;
    std::set<std::size_t> held;
    std::vector<State::Laid> kept_paths;
    for (const State::Laid& laid : state.paths) {
        if (!laid.coupled) continue;
        held.insert(laid.items.begin(), laid.items.end());
        kept_paths.push_back(laid);
    }
    std::vector<std::size_t> kept_items;
    for (const std::size_t id : state.items) {
        if (held.count(id) != 0) kept_items.push_back(id);
        else world.remove(id);
    }
    state.items = std::move(kept_items);
    state.paths = std::move(kept_paths);
    if (state.job.plane) return;
    state.outcome.joined = state.paths.size();
    state.sensed.clear();
    state.sensed_length = 0;
    state.sensed_vias = 0;
}

std::string lift_paths(World& world, State& state, const std::vector<std::size_t>& walls) {
    const auto struck = [&](const std::vector<std::size_t>& items) {
        return std::any_of(items.begin(), items.end(), [&](std::size_t id) { return std::find(walls.begin(), walls.end(), id) != walls.end(); });
    };
    const bool sensed = std::any_of(state.sensed.begin(), state.sensed.end(), struck);
    if (sensed || std::none_of(state.paths.begin(), state.paths.end(), [&](const State::Laid& laid) { return !laid.coupled && struck(laid.items); })) {
        lift(world, state);
        return sensed ? "nets lifted whole for a crossed sense track" : "nets lifted whole as no laid path of theirs was crossed";
    }
    state.resumed = false;
    std::set<std::size_t> gone;
    for (auto laid = state.paths.begin(); laid != state.paths.end();) {
        if (laid->coupled || !struck(laid->items)) {
            ++laid;
            continue;
        }
        for (const std::size_t id : laid->items) {
            world.remove(id);
            gone.insert(id);
        }
        if (state.outcome.joined > 0) --state.outcome.joined;
        laid = state.paths.erase(laid);
    }
    std::vector<std::size_t> anchors;
    for (std::size_t terminal = 0; terminal < state.job.terminals.size(); ++terminal) {
        anchors.insert(anchors.end(), state.job.terminals[terminal].items.begin(), state.job.terminals[terminal].items.end());
        if (terminal < state.stubs.size()) anchors.insert(anchors.end(), state.stubs[terminal].begin(), state.stubs[terminal].end());
    }
    const std::vector<std::size_t> held = copper_from(world, state.job.net, anchors);
    for (auto laid = state.paths.begin(); laid != state.paths.end();) {
        if (laid->coupled || std::any_of(laid->items.begin(), laid->items.end(), [&](std::size_t id) { return std::binary_search(held.begin(), held.end(), id); })) {
            ++laid;
            continue;
        }
        for (const std::size_t id : laid->items) {
            world.remove(id);
            gone.insert(id);
        }
        if (state.outcome.joined > 0) --state.outcome.joined;
        laid = state.paths.erase(laid);
    }
    state.items.erase(std::remove_if(state.items.begin(), state.items.end(), [&](std::size_t id) { return gone.count(id) != 0; }), state.items.end());
    state.outcome.vias = static_cast<std::size_t>(std::count_if(state.items.begin(), state.items.end(), [&](std::size_t id) { return world.present(id) && world.item(id).kind == ItemKind::via; }));
    return state.paths.empty() ? "nets whose every laid path was crossed" : "nets lifted by their crossed paths alone";
}

std::map<std::string, std::size_t> lift_drops(World& world, State& plane, const std::vector<std::size_t>& walls) {
    std::map<std::string, std::size_t> lifted;
    std::set<std::size_t> gone;
    const auto drop = [&](std::size_t index, const std::string& why) {
        ++lifted[why];
        for (const std::size_t id : plane.drops[index]) {
            world.remove(id);
            gone.insert(id);
        }
        plane.drops[index].clear();
        plane.done[index] = 0;
        plane.leans[index] = 0;
        --plane.outcome.joined;
    };
    for (std::size_t index = 0; index < plane.drops.size(); ++index) {
        const bool hit = std::any_of(plane.drops[index].begin(), plane.drops[index].end(), [&](std::size_t id) { return std::find(walls.begin(), walls.end(), id) != walls.end(); });
        if (plane.done[index] && hit) drop(index, "plane drops lifted as crossed");
    }
    for (bool again = true; again;) {
        again = false;
        for (std::size_t index = 0; index < plane.drops.size(); ++index) {
            if (!plane.done[index] || (!plane.taps.empty() && !plane.taps[index].empty())) continue;
            std::vector<std::size_t> from = plane.job.terminals[index].items;
            if (index < plane.stubs.size()) from.insert(from.end(), plane.stubs[index].begin(), plane.stubs[index].end());
            from.insert(from.end(), plane.drops[index].begin(), plane.drops[index].end());
            if (reaches_own_plane(world, plane.job.net, from)) continue;
            drop(index, "leaning plane drops lifted as what they lean on was lifted");
            again = true;
        }
    }
    plane.items.erase(std::remove_if(plane.items.begin(), plane.items.end(), [&](std::size_t id) { return gone.count(id) != 0; }), plane.items.end());
    return lifted;
}

Resumed resume(World& world, std::vector<State>& states) {
    const Board& board = world.board();
    std::map<int, std::vector<Item>> laid;
    for (std::size_t id = board.fixed.size(); id < world.size(); ++id) {
        if (!world.present(id)) continue;
        laid[world.item(id).net].push_back(world.item(id));
        world.remove(id);
    }
    Resumed out;
    const auto name = [&](int net) { return board.nets[static_cast<std::size_t>(net)].name; };
    std::set<int> owned;
    for (State& state : states) {
        owned.insert(state.job.net);
        const std::size_t count = state.job.terminals.size();
        state.held.assign(count, 0);
        state.sensed.assign(count, {});
        if (state.job.plane) {
            state.done.assign(count, 0);
            state.drops.assign(count, {});
            state.leans.assign(count, 0);
        }
        const auto found = laid.find(state.job.net);
        if (found == laid.end()) continue;
        const std::size_t mark = world.mark();
        std::string broken;
        std::vector<std::size_t> raw;
        for (const Item& item : found->second) raw.push_back(world.add(item));
        const std::set<std::size_t> loose(raw.begin(), raw.end());
        std::map<std::size_t, std::string> sensing;
        std::vector<std::vector<std::size_t>> tracks(count);
        for (std::size_t index = 0; index < count && broken.empty(); ++index) {
            if (state.taps.empty() || state.taps[index].empty()) continue;
            std::set<std::size_t> pads;
            const std::vector<std::size_t>& from = state.job.terminals[index].items;
            const std::vector<std::size_t> track = reach_of(world, state.job.net, from, loose, pads);
            if (track.empty()) continue;
            bool arrives = false, apart = true;
            for (const std::size_t pad : pads) {
                const bool tap = std::find(state.taps[index].begin(), state.taps[index].end(), pad) != state.taps[index].end();
                arrives = arrives || tap;
                apart = apart && (tap || std::find(from.begin(), from.end(), pad) != from.end());
            }
            for (const std::size_t id : track)
                for (std::size_t layer = world.item(id).first; layer <= world.item(id).last && world.item(id).kind == ItemKind::via; ++layer)
                    apart = apart && !board.rules.layers[layer].meets(state.job.net, world.item(id).shape.core[0], world.item(id).shape.radius);
            if (!arrives || !apart) {
                broken = world.item(from.front()).owner + " is not taken to " + world.item(state.taps[index].front()).owner + " by tracks of its own";
                break;
            }
            tracks[index] = track;
            for (const std::size_t id : track) sensing[id] = world.item(from.front()).owner;
        }
        world.rollback(mark);
        std::vector<std::size_t> ids;
        std::map<std::size_t, std::size_t> moved;
        for (std::size_t slot = 0; slot < raw.size() && broken.empty(); ++slot) {
            Item item = found->second[slot];
            const auto sense = sensing.find(raw[slot]);
            if (sense != sensing.end()) {
                item.sense = true;
                item.owner = sense->second;
            }
            if (item.kind == ItemKind::track && item.shape.count >= 2 && board.nets[static_cast<std::size_t>(item.net)].bound) {
                const Point from = item.shape.core[0], to = item.shape.core[1];
                const std::int64_t steps = std::max<std::int64_t>(1, static_cast<std::int64_t>(length_of(from, to) / constants::split_probe.value) + 1);
                int before = board.ground_under(item.first, from);
                for (std::int64_t step = 1; step <= steps; ++step) {
                    const Point at{from.x + (to.x - from.x) * step / steps, from.y + (to.y - from.y) * step / steps};
                    const int here = board.ground_under(item.first, at);
                    if (before > 0 && here == 0 ? !board.gap_holds(item.first, at, item.net) : before > 0 ? here != before : before < 0 && here < 0) {
                        broken = "a track on " + board.rules.layers[item.first].name + " crosses a split in its reference plane";
                        break;
                    }
                    before = here;
                }
            }
            if (!broken.empty()) break;
            if (item.kind == ItemKind::via && !world.pours_admit(item)) broken = "a via at " + std::to_string(layout::to_mm(item.shape.core[0].x)) + "," + std::to_string(layout::to_mm(item.shape.core[0].y)) + " leaves a pour too narrow for its current";
            else if (const auto hit = world.conflict(item))
                broken = std::string(kind_name(item.kind)) + " at " + std::to_string(layout::to_mm(centre_of(item).x)) + "," + std::to_string(layout::to_mm(centre_of(item).y)) + " is too near " +
                         (hit->edge ? std::string("the board edge") : std::string(kind_name(world.item(hit->item).kind)) + " " + world.item(hit->item).owner + " of " + (world.item(hit->item).net == no_net ? std::string("no net") : name(world.item(hit->item).net)));
            if (!broken.empty()) break;
            moved[raw[slot]] = world.add(item);
            ids.push_back(moved[raw[slot]]);
        }
        std::set<std::size_t> claimed;
        for (std::size_t index = 0; index < count && broken.empty(); ++index) {
            if (tracks[index].empty()) continue;
            for (std::size_t& id : tracks[index]) id = moved.at(id);
            std::sort(tracks[index].begin(), tracks[index].end());
            state.sensed[index] = tracks[index];
            state.held[index] = 1;
            if (state.job.plane) {
                state.done[index] = 1;
                ++state.outcome.joined;
            }
            claimed.insert(tracks[index].begin(), tracks[index].end());
        }
        std::set<std::size_t> free;
        for (const std::size_t id : ids)
            if (claimed.count(id) == 0) free.insert(id);
        std::vector<std::vector<std::size_t>> reached(count);
        std::vector<std::set<std::size_t>> touched(count);
        for (std::size_t index = 0; index < count && broken.empty(); ++index) {
            if (!state.taps.empty() && !state.taps[index].empty()) continue;
            reached[index] = reach_of(world, state.job.net, state.job.terminals[index].items, free, touched[index]);
            state.held[index] = reached[index].empty() ? 0 : 1;
        }
        std::set<std::size_t> weighed;
        for (const std::vector<std::size_t>& one : reached) {
            if (!broken.empty() || one.empty() || weighed.count(one.front()) != 0) continue;
            weighed.insert(one.begin(), one.end());
            if (!load_of(world, one).sound) broken = "its copper is too narrow, or has too few vias, for its current";
        }
        if (broken.empty() && state.job.plane) {
            const std::size_t total_stated = total_stated_pads_on_net(board, state.job.net);
            for (std::size_t index = 0; index < count && broken.empty(); ++index) {
                if (reached[index].empty() || state.done[index]) continue;
                std::size_t holes = 0;
                for (const std::size_t id : reached[index]) holes += world.item(id).kind == ItemKind::via && stands_in_own_plane(board, world.item(id)) ? 1 : 0;
                const NetClass& entry = board.rules.classes[board.nets[static_cast<std::size_t>(state.job.net)].net_class];
                const bool leans = std::any_of(touched[index].begin(), touched[index].end(), [&](std::size_t pad) {
                    if (std::find(state.job.planted.begin(), state.job.planted.end(), pad) != state.job.planted.end()) return true;
                    for (std::size_t other = 0; other < count; ++other)
                        if (other != index && std::find(state.job.terminals[other].items.begin(), state.job.terminals[other].items.end(), pad) != state.job.terminals[other].items.end()) return true;
                    return false;
                });
                std::vector<std::size_t> probe_from = state.job.terminals[index].items;
                probe_from.insert(probe_from.end(), reached[index].begin(), reached[index].end());
                if (!plane_cluster_sound(world, state.job.net, probe_from, total_stated)) {
                    broken = world.item(state.job.terminals[index].items.front()).owner + " reaches its plane through fewer vias than its island current needs";
                    break;
                }
                if (holes == 0 && leans && reaches_own_plane(world, state.job.net, probe_from)) {
                    state.done[index] = 1;
                    state.leans[index] = 1;
                    state.drops[index] = reached[index];
                    ++state.outcome.joined;
                    continue;
                }
                if (holes == 0) {
                    broken = world.item(state.job.terminals[index].items.front()).owner + " has copper that reaches no via to its plane";
                    break;
                }
                if (holes < vias_for(state.amps.empty() ? 0 : state.amps[index], board.rules.vias[entry.via].drill)) {
                    broken = world.item(state.job.terminals[index].items.front()).owner + " reaches its plane through " + std::to_string(holes) + " vias, fewer than its current needs";
                    break;
                }
                state.done[index] = 1;
                state.drops[index] = reached[index];
                ++state.outcome.joined;
            }
        }
        if (broken.empty()) {
            std::set<std::size_t> placed(claimed);
            for (const std::vector<std::size_t>& one : reached) placed.insert(one.begin(), one.end());
            if (state.job.plane)
                for (const std::size_t id : ids)
                    if (world.item(id).kind == ItemKind::via && stands_in_own_plane(board, world.item(id))) placed.insert(id);
            if (placed.size() != ids.size()) broken = "it has copper that reaches no pin of its net";
        }
        if (!broken.empty()) {
            world.rollback(mark);
            state.held.assign(count, 0);
            state.sensed.assign(count, {});
            if (state.job.plane) {
                state.done.assign(count, 0);
                state.drops.assign(count, {});
                state.outcome.joined = 0;
            }
            out.lifted.push_back(name(state.job.net) + ": " + broken);
            continue;
        }
        state.items = ids;
        state.resumed = !ids.empty();
        out.kept.insert(out.kept.end(), ids.begin(), ids.end());
        if (state.job.plane) {
            state.outcome.links = count;
            continue;
        }
        std::set<std::size_t> taken;
        std::vector<std::size_t> pads;
        for (const Terminal& terminal : state.job.terminals) pads.insert(pads.end(), terminal.items.begin(), terminal.items.end());
        for (const std::vector<std::size_t>& group : reached) {
            if (group.empty() || taken.count(group.front()) != 0) continue;
            taken.insert(group.begin(), group.end());
            for (const std::vector<std::size_t>& one : chains_of(world, group, pads)) {
                State::Laid path{one, 0, 0};
                for (const std::size_t id : one) {
                    const Item& item = world.item(id);
                    if (item.kind == ItemKind::via) ++path.vias;
                    else
                        for (std::size_t corner = 1; corner < item.shape.count; ++corner) path.length += length_of(item.shape.core[corner - 1], item.shape.core[corner]);
                }
                state.paths.push_back(std::move(path));
            }
        }
        for (std::size_t index = 0; index < count; ++index)
            for (const std::size_t id : state.sensed[index]) {
                const Item& item = world.item(id);
                if (item.kind == ItemKind::via) ++state.sensed_vias;
                else
                    for (std::size_t corner = 1; corner < item.shape.count; ++corner) state.sensed_length += length_of(item.shape.core[corner - 1], item.shape.core[corner]);
            }
    }
    for (const auto& [net, items] : laid)
        if (owned.count(net) == 0) out.lifted.push_back(name(net) + ": it has copper but no connection to make");
    return out;
}

std::map<std::size_t, std::size_t> rehome(World& world, const std::vector<std::size_t>& kept, const std::map<std::size_t, std::string>& sensing) {
    std::map<std::size_t, std::size_t> moved;
    for (const std::size_t id : kept) {
        if (!world.present(id)) continue;
        Item item = world.item(id);
        const auto sense = sensing.find(id);
        if (sense != sensing.end()) {
            item.sense = true;
            item.owner = sense->second;
        }
        world.remove(id);
        moved[id] = world.add(item);
    }
    return moved;
}

void renumber(State& state, const std::map<std::size_t, std::size_t>& moved) {
    const auto swap = [&](std::vector<std::size_t>& ids) {
        for (std::size_t& id : ids) {
            const auto found = moved.find(id);
            if (found != moved.end()) id = found->second;
        }
    };
    swap(state.items);
    for (State::Laid& path : state.paths) {
        swap(path.items);
        swap(path.trunk_items);
    }
    for (std::vector<std::size_t>& drop : state.drops) swap(drop);
    for (std::vector<std::size_t>& sensed : state.sensed) swap(sensed);
}

void route_kelvin_sense_pairs(World& world, RunSetup& setup, std::vector<State>& states, RunReport& report) {
    const Board& board = world.board();
    const std::vector<KelvinPair> pairs = kelvin_sense_pairs(board, states);
    report.kelvin_pairs += pairs.size();
    const auto measure_leg = [&](const std::vector<std::size_t>& items) {
        double len = 0.0;
        std::size_t vias = 0;
        for (const std::size_t id : items) {
            const Item& item = world.item(id);
            if (item.kind == ItemKind::via) ++vias;
            else if (item.kind == ItemKind::track && item.shape.count > 1) len += length_of(item.shape.core[0], item.shape.core[1]);
        }
        return std::make_pair(len, vias);
    };
    const auto commit_leg = [&](State& st, std::size_t term, const std::vector<std::size_t>& items) {
        const auto [len, vias] = measure_leg(items);
        st.kelvin_coupled = true;
        st.items.insert(st.items.end(), items.begin(), items.end());
        if (st.job.plane) {
            if (st.done.empty()) {
                st.done.assign(st.job.terminals.size(), 0);
                st.drops.assign(st.job.terminals.size(), {});
                st.leans.assign(st.job.terminals.size(), 0);
            }
            st.done[term] = 1;
            st.drops[term] = items;
            st.outcome.net = st.job.net;
            st.outcome.links = st.job.terminals.size();
            ++st.outcome.joined;
            st.outcome.length += len;
            st.outcome.vias += vias;
        } else {
            if (st.sensed.size() != st.job.terminals.size()) st.sensed.assign(st.job.terminals.size(), {});
            st.sensed[term] = items;
            st.sensed_length += len;
            st.sensed_vias += vias;
            st.outcome.net = st.job.net;
            st.outcome.links = st.job.terminals.size() - 1;
            ++st.outcome.joined;
            st.outcome.length = st.sensed_length;
            st.outcome.vias = st.sensed_vias;
        }
    };
    for (const KelvinPair& pair : pairs) {
        State& st_a = states[pair.state_a];
        State& st_b = states[pair.state_b];
        const bool a_done = st_a.job.plane ? (pair.term_a < st_a.done.size() && st_a.done[pair.term_a] != 0)
                                           : (pair.term_a < st_a.sensed.size() && !st_a.sensed[pair.term_a].empty());
        const bool b_done = st_b.job.plane ? (pair.term_b < st_b.done.size() && st_b.done[pair.term_b] != 0)
                                           : (pair.term_b < st_b.sensed.size() && !st_b.sensed[pair.term_b].empty());
        if (a_done || b_done) continue;
        const std::size_t pair_mark = world.mark();
        const std::vector<std::size_t> saved_stub_a = pair.term_a < st_a.stubs.size() ? st_a.stubs[pair.term_a] : std::vector<std::size_t>{};
        const std::vector<std::size_t> saved_stub_b = pair.term_b < st_b.stubs.size() ? st_b.stubs[pair.term_b] : std::vector<std::size_t>{};
        for (const std::size_t id : saved_stub_a)
            if (world.present(id)) world.remove(id);
        for (const std::size_t id : saved_stub_b)
            if (world.present(id)) world.remove(id);
        if (pair.term_a < st_a.stubs.size()) st_a.stubs[pair.term_a].clear();
        if (pair.term_b < st_b.stubs.size()) st_b.stubs[pair.term_b].clear();
        KelvinEnds ends;
        ends.near_first = st_a.job.terminals[pair.term_a].items;
        ends.near_second = st_b.job.terminals[pair.term_b].items;
        ends.far_first = st_a.taps[pair.term_a];
        ends.far_second = st_b.taps[pair.term_b];
        ends.first_owner = pair.owner_a;
        ends.second_owner = pair.owner_b;
        const PairResult res = route_sense_pair(world, setup.search, st_a.job.net, st_b.job.net, ends);
        report.opened += res.opened;
        if (!res.coupled) {
            world.rollback(pair_mark);
            if (pair.term_a < st_a.stubs.size()) st_a.stubs[pair.term_a] = saved_stub_a;
            if (pair.term_b < st_b.stubs.size()) st_b.stubs[pair.term_b] = saved_stub_b;
            continue;
        }
        std::set<std::size_t> lifted_stubs(saved_stub_a.begin(), saved_stub_a.end());
        lifted_stubs.insert(saved_stub_b.begin(), saved_stub_b.end());
        if (!lifted_stubs.empty())
            setup.search.lanes.erase(std::remove_if(setup.search.lanes.begin(), setup.search.lanes.end(),
                                                    [&](const Lane& lane) { return lifted_stubs.count(lane.stub) != 0; }),
                                     setup.search.lanes.end());
        commit_leg(st_a, pair.term_a, res.first_items);
        commit_leg(st_b, pair.term_b, res.second_items);
        ++report.kelvin_coupled;
    }
}

std::size_t guard_straddled(World& world, std::vector<State>& states, const std::vector<std::pair<std::size_t, std::size_t>>& couples, const SearchSetup& setup, Keeper& keeper) {
    const Board& board = world.board();
    std::map<int, std::size_t> state_of;
    for (std::size_t index = 0; index < states.size(); ++index) state_of[states[index].job.net] = index;
    std::set<int> paired;
    for (const auto& [one, two] : couples) {
        paired.insert(states[one].job.net);
        paired.insert(states[two].job.net);
    }
    for (const auto& [one, two] : board.pairs) {
        paired.insert(one);
        paired.insert(two);
    }
    const auto part_of = [](const Item& item) { return item.owner.substr(0, item.owner.find('.')); };
    std::size_t guarded = 0;
    for (const auto& [one, two] : couples)
        for (const Terminal& mine : states[one].coupled ? std::vector<Terminal>{} : states[one].job.terminals)
            for (const Terminal& theirs : states[two].job.terminals) {
                const Item& first = world.item(mine.items.front());
                const Item& second = world.item(theirs.items.front());
                if (first.kind != ItemKind::pad || second.kind != ItemKind::pad || first.first != first.last || second.first != first.first || part_of(first) != part_of(second)) continue;
                const Point a = centre_of(first), b = centre_of(second);
                const double span = length_of(a, b);
                if (span <= 0) continue;
                double middle_x = 0, middle_y = 0, count = 0;
                for (const Item& item : board.fixed)
                    if (item.kind == ItemKind::pad && part_of(item) == part_of(first)) {
                        middle_x += static_cast<double>(centre_of(item).x);
                        middle_y += static_cast<double>(centre_of(item).y);
                        ++count;
                    }
                const double along_x = static_cast<double>(b.x - a.x) / span, along_y = static_cast<double>(b.y - a.y) / span;
                for (std::size_t id = 0; id < board.fixed.size(); ++id) {
                    const Item& pad = board.fixed[id];
                    if (pad.kind != ItemKind::pad || pad.net == no_net || paired.count(pad.net) || pad.first != pad.last || pad.first != first.first || part_of(pad) != part_of(first)) continue;
                    const auto found = state_of.find(pad.net);
                    if (found == state_of.end()) continue;
                    const Point centre = centre_of(pad);
                    const double along = (static_cast<double>(centre.x - a.x) * along_x + static_cast<double>(centre.y - a.y) * along_y) / span;
                    const double off = std::abs(static_cast<double>(centre.x - a.x) * along_y - static_cast<double>(centre.y - a.y) * along_x);
                    const Box bound = pad.shape.bound();
                    if (along <= 0 || along >= 1 || off > static_cast<double>(std::max(bound.x1 - bound.x0, bound.y1 - bound.y0)) / 2) continue;
                    State& owner = states[found->second];
                    std::size_t terminal = owner.job.terminals.size();
                    for (std::size_t index = 0; index < owner.job.terminals.size(); ++index)
                        if (std::find(owner.job.terminals[index].items.begin(), owner.job.terminals[index].items.end(), id) != owner.job.terminals[index].items.end()) terminal = index;
                    if (terminal == owner.job.terminals.size() || !owner.stubs[terminal].empty() || (!owner.taps.empty() && !owner.taps[terminal].empty()) ||
                        (owner.job.plane && owner.done[terminal]) || (!owner.held.empty() && owner.held[terminal]))
                        continue;
                    if (!owner.job.plane && terminal < owner.amps.size() &&
                        vias_for(owner.amps[terminal], board.rules.vias[board.rules.classes[board.nets[static_cast<std::size_t>(pad.net)].net_class].via].drill) > 1)
                        continue;
                    const double side = (static_cast<double>(centre.x) - middle_x / count) * -along_y + (static_cast<double>(centre.y) - middle_y / count) * along_x >= 0 ? 1 : -1;
                    const double out_x = -along_y * side, out_y = along_x * side;
                    const NetClass& entry = board.rules.classes[board.nets[static_cast<std::size_t>(pad.net)].net_class];
                    const Nm base_start = std::max(bound.x1 - bound.x0, bound.y1 - bound.y0) / 2 + board.rules.vias[entry.via].pad / 2;
                    const Nm dam = static_cast<Nm>(constants::mask_dam_gap.value);
                    const Nm vip_inset = setup.strict_dam ? static_cast<Nm>(constants::vip_edge_inset.value) : Nm{0};
                    const Nm width = std::max(stub_floor_width(board, entry), std::min(entry.track, std::min(bound.x1 - bound.x0, bound.y1 - bound.y0)));
                    const auto seat = [&](double way, Nm from_reach, Nm to_reach) {
                        for (Nm reach = from_reach; reach <= to_reach; reach += setup.pitch) {
                            const Point at{centre.x + static_cast<Nm>(std::llround(way * out_x * static_cast<double>(reach))),
                                           centre.y + static_cast<Nm>(std::llround(way * out_y * static_cast<double>(reach)))};
                            const Item drilled = via(board, pad.net, at);
                            const Item link{ItemKind::track, pad.net, pad.first, pad.first, capsule(centre, at, (width + 1) / 2), 0, {}, 0};
                            if (!within(drilled.shape, board.outline, board.rules.edge_clearance) || world.conflict(drilled) || world.conflict(link) ||
                                !world.pierces_safely(drilled) || !world.has_pad_mask_dam(drilled, dam, vip_inset) ||
                                !via_vip_inset_ok(world, drilled))
                                continue;
                            const std::vector<std::size_t> seated = keeper.lay(world, [&]() -> std::vector<std::size_t> {
                                if (world.conflict(drilled) || world.conflict(link)) return {};
                                const std::size_t mark = world.mark();
                                const std::vector<std::size_t> laid{world.add(link), world.add(drilled)};
                                if (!laid_sound(world, mark, laid)) return {};
                                return laid;
                            });
                            if (seated.empty()) continue;
                            bool lands = false;
                            for (std::size_t layer = drilled.first; layer <= drilled.last; ++layer) {
                                const Layer& on = board.rules.layers[layer];
                                if (on.kind == LayerKind::plane && on.carries(pad.net) && on.holds(pad.net, at, drilled.shape.radius + entry.clearance, world.plane(layer))) lands = true;
                            }
                            const bool single = owner.amps.empty() || vias_for(owner.amps[terminal], board.rules.vias[entry.via].drill) == 1;
                            if (owner.job.plane && lands && single) {
                                owner.done[terminal] = 1;
                                owner.drops[terminal] = seated;
                                owner.items.insert(owner.items.end(), seated.begin(), seated.end());
                                ++owner.outcome.joined;
                                ++owner.outcome.vias;
                                return true;
                            }
                            owner.stubs[terminal].insert(owner.stubs[terminal].end(), seated.begin(), seated.end());
                            return true;
                        }
                        return false;
                    };
                    if (seat(-1, base_start + dam, base_start + setup.neck) || seat(1, base_start + dam, base_start + setup.neck))
                        ++guarded;
                }
            }
    return guarded;
}

std::vector<PairBridge> bridge_redundant_pair_pads(World& world, std::vector<State>& states, const std::vector<std::pair<std::size_t, std::size_t>>& couples,
                                                   const std::vector<char>& settled, SearchSetup& search, Keeper& keeper, std::size_t& opened) {
    const Board& board = world.board();
    std::vector<PairBridge> out(couples.size());
    const auto part_of_owner = [&](const std::string& owner) {
        const std::size_t dot = owner.find('.');
        return dot == std::string::npos ? std::string() : owner.substr(0, dot);
    };
    const auto part_of = [&](const Terminal& terminal) {
        return part_of_owner(board.fixed[terminal.items.front()].owner);
    };
    const auto within_reach = [&](const Job& job, const std::vector<std::size_t>& group) {
        if (group.size() < 2) return false;
        for (std::size_t a = 0; a < group.size(); ++a)
            for (std::size_t b = a + 1; b < group.size(); ++b)
                if (length_of(job.terminals[group[a]].centre, job.terminals[group[b]].centre) > constants::breakout_reach.value) return false;
        return true;
    };
    const Nm dam = static_cast<Nm>(constants::mask_dam_gap.value);
    std::set<int> paired_nets;
    for (const auto& [first_idx, second_idx] : couples) {
        paired_nets.insert(states[first_idx].job.net);
        paired_nets.insert(states[second_idx].job.net);
    }
    for (const auto& [first_net, second_net] : board.pairs) {
        paired_nets.insert(first_net);
        paired_nets.insert(second_net);
    }
    for (std::size_t couple = 0; couple < couples.size(); ++couple) {
        if (settled[couple]) continue;
        const std::size_t one_idx = couples[couple].first, two_idx = couples[couple].second;
        State& one = states[one_idx];
        State& two = states[two_idx];
        const NetClass& nc_one = board.rules.classes[board.nets[static_cast<std::size_t>(one.job.net)].net_class];
        const NetClass& nc_two = board.rules.classes[board.nets[static_cast<std::size_t>(two.job.net)].net_class];
        std::map<std::string, std::vector<std::size_t>> one_parts, two_parts;
        for (std::size_t t = 0; t < one.job.terminals.size(); ++t) {
            const std::string p = part_of(one.job.terminals[t]);
            if (!p.empty()) one_parts[p].push_back(t);
        }
        for (std::size_t t = 0; t < two.job.terminals.size(); ++t) {
            const std::string p = part_of(two.job.terminals[t]);
            if (!p.empty()) two_parts[p].push_back(t);
        }
        std::set<std::string> candidate_parts;
        for (const auto& [p, g] : one_parts)
            if (within_reach(one.job, g)) candidate_parts.insert(p);
        for (const auto& [p, g] : two_parts)
            if (within_reach(two.job, g)) candidate_parts.insert(p);
        for (const std::string& part : candidate_parts) {
            const std::vector<std::size_t> g1 = (one_parts.count(part) != 0 && within_reach(one.job, one_parts[part])) ? one_parts[part] : std::vector<std::size_t>{};
            const std::vector<std::size_t> g2 = (two_parts.count(part) != 0 && within_reach(two.job, two_parts[part])) ? two_parts[part] : std::vector<std::size_t>{};
            if (g1.size() < 2 && g2.size() < 2) continue;
            const std::vector<std::size_t> g1_all = !g1.empty() ? g1 : (one_parts.count(part) != 0 ? one_parts[part] : std::vector<std::size_t>{});
            const std::vector<std::size_t> g2_all = !g2.empty() ? g2 : (two_parts.count(part) != 0 ? two_parts[part] : std::vector<std::size_t>{});
            double cx = 0.0, cy = 0.0;
            std::size_t c_cnt = 0;
            for (const std::size_t t : g1_all) {
                cx += static_cast<double>(one.job.terminals[t].centre.x);
                cy += static_cast<double>(one.job.terminals[t].centre.y);
                ++c_cnt;
            }
            for (const std::size_t t : g2_all) {
                cx += static_cast<double>(two.job.terminals[t].centre.x);
                cy += static_cast<double>(two.job.terminals[t].centre.y);
                ++c_cnt;
            }
            if (c_cnt > 0) {
                cx /= static_cast<double>(c_cnt);
                cy /= static_cast<double>(c_cnt);
            }
            const Point c_pt{static_cast<Nm>(std::llround(cx)), static_cast<Nm>(std::llround(cy))};
            std::vector<std::size_t> other_one, other_two;
            for (std::size_t t = 0; t < one.job.terminals.size(); ++t)
                if (part_of(one.job.terminals[t]) != part) other_one.push_back(t);
            for (std::size_t t = 0; t < two.job.terminals.size(); ++t)
                if (part_of(two.job.terminals[t]) != part) other_two.push_back(t);
            struct PartnerMatch {
                std::size_t i = 0, j = 0;
                bool same_part = false;
                double apart = 0.0;
            };
            std::vector<PartnerMatch> pm;
            for (std::size_t i = 0; i < other_one.size(); ++i)
                for (std::size_t j = 0; j < other_two.size(); ++j) {
                    const Terminal& t1 = one.job.terminals[other_one[i]];
                    const Terminal& t2 = two.job.terminals[other_two[j]];
                    pm.push_back({i, j, part_of(t1) == part_of(t2), length_of(t1.centre, t2.centre)});
                }
            std::sort(pm.begin(), pm.end(), [](const PartnerMatch& a, const PartnerMatch& b) {
                if (a.same_part != b.same_part) return a.same_part;
                return a.apart < b.apart;
            });
            std::vector<char> used_o1(other_one.size(), 0), used_o2(other_two.size(), 0);
            bool has_partner = false;
            Point partner_pos{}, partner_neg{};
            double best_partner_d = std::numeric_limits<double>::max();
            const double max_apart = 2.0 * constants::breakout_reach.value;
            for (const PartnerMatch& cand : pm) {
                if (used_o1[cand.i] || used_o2[cand.j]) continue;
                if (!cand.same_part && cand.apart > max_apart && !(other_one.size() == 1 && other_two.size() == 1)) continue;
                used_o1[cand.i] = used_o2[cand.j] = 1;
                const Point pp = one.job.terminals[other_one[cand.i]].centre;
                const Point pn = two.job.terminals[other_two[cand.j]].centre;
                const Point t_mid{(pp.x + pn.x) / 2, (pp.y + pn.y) / 2};
                const double d = length_of(c_pt, t_mid);
                if (!has_partner || d < best_partner_d) {
                    has_partner = true;
                    best_partner_d = d;
                    partner_pos = pp;
                    partner_neg = pn;
                }
            }
            double ex = 1.0, ey = 0.0;
            bool has_dir = false;
            if (has_partner) {
                const double tx_m = static_cast<double>(partner_pos.x + partner_neg.x) / 2.0 - cx;
                const double ty_m = static_cast<double>(partner_pos.y + partner_neg.y) / 2.0 - cy;
                const double norm = std::hypot(tx_m, ty_m);
                if (norm > 0.0) {
                    ex = tx_m / norm;
                    ey = ty_m / norm;
                    has_dir = true;
                }
            }
            if (!has_dir) {
                double px = 0.0, py = 0.0;
                std::size_t p_cnt = 0;
                for (const Item& it : board.fixed)
                    if (it.kind == ItemKind::pad && part_of_owner(it.owner) == part) {
                        const Point pc = centre_of(it);
                        px += static_cast<double>(pc.x);
                        py += static_cast<double>(pc.y);
                        ++p_cnt;
                    }
                if (p_cnt > 0) {
                    const double dx_p = cx - px / static_cast<double>(p_cnt);
                    const double dy_p = cy - py / static_cast<double>(p_cnt);
                    const double norm = std::hypot(dx_p, dy_p);
                    if (norm > 0.0) {
                        ex = dx_p / norm;
                        ey = dy_p / norm;
                    }
                }
            }
            const double tx_v = -ey, ty_v = ex;
            const auto chi_of = [&](Point p_pt, Point n_pt) -> int {
                const double cv = ex * static_cast<double>(p_pt.y - n_pt.y) - ey * static_cast<double>(p_pt.x - n_pt.x);
                if (cv > constants::stub_step.value) return 1;
                if (cv < -constants::stub_step.value) return -1;
                return 0;
            };
            const int chi_target = has_partner ? chi_of(partner_pos, partner_neg) : 0;
            struct ExitChoice {
                std::size_t rep1 = 0, rep2 = 0;
                Point tip1{}, tip2{};
                bool has_shared = false;
                bool unobstructed = false;
                bool adjacent = false;
                bool chi_match = false;
                double forward = 0.0;
                double trans_sep = 0.0;
                double dist = 0.0;
            };
            std::vector<ExitChoice> exit_choices;
            if (!g1_all.empty() && !g2_all.empty()) {
                for (const std::size_t t1 : g1_all) {
                    const Item& p1 = board.fixed[one.job.terminals[t1].items.front()];
                    const Point c1 = one.job.terminals[t1].centre;
                    for (const std::size_t t2 : g2_all) {
                        const Item& p2 = board.fixed[two.job.terminals[t2].items.front()];
                        const Point c2 = two.job.terminals[t2].centre;
                        bool shared = false;
                        bool unobs = false;
                        for (std::size_t layer = std::max(p1.first, p2.first); layer <= std::min(p1.last, p2.last); ++layer) {
                            if (board.rules.layers[layer].kind != LayerKind::signal || !board.routable(one.job.net, layer) || !board.routable(two.job.net, layer)) continue;
                            shared = true;
                            bool layer_clear = true;
                            const Item probe{ItemKind::track, no_net, layer, layer, capsule(c1, c2, 0), 0, {}, 0};
                            world.each_meeting(probe, [&](std::size_t fid) -> bool {
                                if (fid >= board.fixed.size()) return true;
                                const Item& other = world.item(fid);
                                if (other.kind == ItemKind::pad && other.net != one.job.net && other.net != two.job.net) {
                                    layer_clear = false;
                                    return false;
                                }
                                return true;
                            });
                            if (layer_clear) unobs = true;
                        }
                        const double mx = static_cast<double>(c1.x + c2.x) / 2.0 - cx;
                        const double my = static_cast<double>(c1.y + c2.y) / 2.0 - cy;
                        const double fwd = ex * mx + ey * my;
                        const double tsep = std::abs(tx_v * static_cast<double>(c1.x - c2.x) + ty_v * static_cast<double>(c1.y - c2.y));
                        const bool cm = chi_target == 0 || chi_of(c1, c2) == chi_target;
                        exit_choices.push_back({t1, t2, c1, c2, shared, unobs, false, cm, fwd, tsep, length_of(c1, c2)});
                    }
                }
                double min_dist = std::numeric_limits<double>::max();
                for (const ExitChoice& ec : exit_choices)
                    if (ec.has_shared && ec.unobstructed) min_dist = std::min(min_dist, ec.dist);
                if (min_dist == std::numeric_limits<double>::max())
                    for (const ExitChoice& ec : exit_choices)
                        if (ec.has_shared) min_dist = std::min(min_dist, ec.dist);
                for (ExitChoice& ec : exit_choices)
                    ec.adjacent = ec.has_shared && ec.unobstructed && ec.dist <= min_dist + constants::stub_step.value;
            } else if (!g1_all.empty()) {
                for (const std::size_t t1 : g1_all) {
                    const Point c1 = one.job.terminals[t1].centre;
                    const double fwd = ex * (static_cast<double>(c1.x) - cx) + ey * (static_cast<double>(c1.y) - cy);
                    exit_choices.push_back({t1, 0, c1, c1, true, true, true, true, fwd, 0.0, 0.0});
                }
            } else if (!g2_all.empty()) {
                for (const std::size_t t2 : g2_all) {
                    const Point c2 = two.job.terminals[t2].centre;
                    const double fwd = ex * (static_cast<double>(c2.x) - cx) + ey * (static_cast<double>(c2.y) - cy);
                    exit_choices.push_back({0, t2, c2, c2, true, true, true, true, fwd, 0.0, 0.0});
                }
            }
            if (exit_choices.empty()) continue;
            std::stable_sort(exit_choices.begin(), exit_choices.end(), [](const ExitChoice& a, const ExitChoice& b) {
                if (a.has_shared != b.has_shared) return a.has_shared;
                if (a.unobstructed != b.unobstructed) return a.unobstructed;
                if (a.adjacent != b.adjacent) return a.adjacent;
                if (a.chi_match != b.chi_match) return a.chi_match;
                if (std::abs(a.forward - b.forward) > constants::stub_step.value) return a.forward > b.forward;
                if (std::abs(a.trans_sep - b.trans_sep) > constants::stub_step.value) return a.trans_sep < b.trans_sep;
                return a.dist < b.dist;
            });
            const ExitChoice chosen_exit = exit_choices.front();
            const Point d_front = std::abs(ex) >= std::abs(ey) ? Point{ex >= 0.0 ? 1 : -1, 0} : Point{0, ey >= 0.0 ? 1 : -1};
            const Point d_back{-d_front.x, -d_front.y};
            const Point d_trans = d_back.x != 0 ? Point{0, 1} : Point{1, 0};
            const auto proj_back = [&](Point pt) -> Nm { return pt.x * d_back.x + pt.y * d_back.y; };
            const auto proj_trans = [&](Point pt) -> Nm { return pt.x * d_trans.x + pt.y * d_trans.y; };
            const auto make_pt = [&](Nm b_coord, Nm u_coord) -> Point {
                return {d_back.x * b_coord + d_trans.x * u_coord, d_back.y * b_coord + d_trans.y * u_coord};
            };
            std::optional<Box> exit_bound;
            const auto grow_exit = [&](const std::vector<std::size_t>& ids) {
                for (const std::size_t id : ids) {
                    const Box b = board.fixed[id].shape.bound();
                    exit_bound = exit_bound ? layout::united(*exit_bound, b) : b;
                }
            };
            if (!g1_all.empty()) grow_exit(one.job.terminals[chosen_exit.rep1].items);
            if (!g2_all.empty()) grow_exit(two.job.terminals[chosen_exit.rep2].items);
            Box keep_box{};
            bool has_corridor = false;
            if (exit_bound) {
                const Nm gap = std::max({nc_one.clearance, nc_two.clearance, static_cast<Nm>(constants::stub_step.value)});
                const Nm depth = static_cast<Nm>(constants::bridge_exit_clear.value);
                if (d_front.x > 0) keep_box = {exit_bound->x1 + gap, exit_bound->y0, exit_bound->x1 + gap + depth, exit_bound->y1};
                else if (d_front.x < 0) keep_box = {exit_bound->x0 - gap - depth, exit_bound->y0, exit_bound->x0 - gap, exit_bound->y1};
                else if (d_front.y > 0) keep_box = {exit_bound->x0, exit_bound->y1 + gap, exit_bound->x1, exit_bound->y1 + gap + depth};
                else keep_box = {exit_bound->x0, exit_bound->y0 - gap - depth, exit_bound->x1, exit_bound->y0 - gap};
                keep_box.x0 = std::max(keep_box.x0, board.outline.x0);
                keep_box.y0 = std::max(keep_box.y0, board.outline.y0);
                keep_box.x1 = std::min(keep_box.x1, board.outline.x1);
                keep_box.y1 = std::min(keep_box.y1, board.outline.y1);
                has_corridor = keep_box.x1 > keep_box.x0 && keep_box.y1 > keep_box.y0;
            }
            const Shape corridor_shape = has_corridor ? rectangle(keep_box) : Shape{};
            const std::size_t part_mark = world.mark();
            std::vector<std::pair<std::size_t, std::vector<std::size_t>>> saved_one_stubs, saved_two_stubs;
            std::set<std::size_t> lifted_stub_ids;
            for (const std::size_t t : g1) {
                saved_one_stubs.emplace_back(t, one.stubs[t]);
                for (const std::size_t sid : one.stubs[t]) {
                    lifted_stub_ids.insert(sid);
                    if (world.present(sid)) world.remove(sid);
                }
                one.stubs[t].clear();
                keeper.invalidate(one_idx, t);
            }
            for (const std::size_t t : g2) {
                saved_two_stubs.emplace_back(t, two.stubs[t]);
                for (const std::size_t sid : two.stubs[t]) {
                    lifted_stub_ids.insert(sid);
                    if (world.present(sid)) world.remove(sid);
                }
                two.stubs[t].clear();
                keeper.invalidate(two_idx, t);
            }
            SearchSetup bridge_setup = search;
            bridge_setup.guide = nullptr;
            bridge_setup.lanes.erase(std::remove_if(bridge_setup.lanes.begin(), bridge_setup.lanes.end(),
                                                    [&](const Lane& lane) {
                                                        return lane.net == one.job.net || lane.net == two.job.net || lifted_stub_ids.count(lane.stub) != 0;
                                                    }),
                                     bridge_setup.lanes.end());
            struct NetBridge {
                bool ok = true;
                std::vector<Item> copper;
                double length = 0;
                std::size_t vias = 0;
            };
            struct BridgeCandidate {
                NetBridge first, second;
                std::size_t rep1 = 0, rep2 = 0;
                Point tip1{}, tip2{};
                bool corridor_clear = false;
                bool chirality_match = false;
                bool used_yield = false;
            };
            const auto corridor_is_clear = [&](const NetBridge& a, const NetBridge& b) {
                if (!has_corridor) return true;
                for (const Item& it : a.copper)
                    if (touching(it.shape, corridor_shape)) return false;
                for (const Item& it : b.copper)
                    if (touching(it.shape, corridor_shape)) return false;
                return true;
            };
            const auto commit_poly = [&](int net, std::size_t layer, const std::vector<Point>& pts, Nm rad, std::vector<std::size_t>& added, double& len) {
                const std::size_t seg_mark = world.mark();
                std::vector<std::size_t> local;
                double local_len = 0.0;
                for (std::size_t k = 0; k + 1 < pts.size(); ++k) {
                    if (pts[k] == pts[k + 1]) continue;
                    const Item seg{ItemKind::track, net, layer, layer, capsule(pts[k], pts[k + 1], rad), 0, {}, 0};
                    if (!within(seg.shape, board.outline, board.rules.edge_clearance) || track_crosses_split(board, seg) || world.conflict(seg)) {
                        world.rollback(seg_mark);
                        return false;
                    }
                    local.push_back(world.add(seg));
                    local_len += length_of(pts[k], pts[k + 1]);
                }
                if (local.empty()) return false;
                added.insert(added.end(), local.begin(), local.end());
                len += local_len;
                return true;
            };
            const auto try_direct_planar = [&](const State& st, const std::vector<std::size_t>& group, std::size_t layer, Nm rad) -> NetBridge {
                NetBridge nb;
                if (group.size() < 2) return nb;
                std::vector<std::size_t> sorted = group;
                std::sort(sorted.begin(), sorted.end(), [&](std::size_t a, std::size_t b) {
                    const Point ca = st.job.terminals[a].centre, cb = st.job.terminals[b].centre;
                    const Nm ua = proj_trans(ca), ub = proj_trans(cb);
                    return ua != ub ? ua < ub : proj_back(ca) < proj_back(cb);
                });
                const std::size_t net_mark = world.mark();
                std::vector<std::size_t> laid_ids;
                double total_len = 0.0;
                for (std::size_t k = 0; k + 1 < sorted.size(); ++k) {
                    const Point a = st.job.terminals[sorted[k]].centre;
                    const Point b = st.job.terminals[sorted[k + 1]].centre;
                    const std::vector<std::vector<Point>> paths = octilinear_paths(a, b);
                    bool step_ok = false;
                    for (const std::vector<Point>& pts : paths) {
                        if (commit_poly(st.job.net, layer, pts, rad, laid_ids, total_len)) {
                            step_ok = true;
                            break;
                        }
                    }
                    if (!step_ok) {
                        nb.ok = false;
                        break;
                    }
                }
                if (nb.ok && !laid_ids.empty() && !load_of(world, laid_ids).sound) nb.ok = false;
                if (nb.ok) {
                    nb.length = total_len;
                    for (const std::size_t id : laid_ids) nb.copper.push_back(world.item(id));
                } else {
                    world.rollback(net_mark);
                    nb.copper.clear();
                }
                return nb;
            };
            Nm back_base = std::numeric_limits<Nm>::min();
            Nm back_edge = std::numeric_limits<Nm>::min();
            Nm front_base = std::numeric_limits<Nm>::min();
            Nm front_edge = std::numeric_limits<Nm>::min();
            Nm u_edge_lo = std::numeric_limits<Nm>::max();
            Nm u_edge_hi = std::numeric_limits<Nm>::min();
            const auto measure_pads = [&](const State& st, const std::vector<std::size_t>& group) {
                for (const std::size_t t : group) {
                    const Nm cb = proj_back(st.job.terminals[t].centre);
                    back_base = std::max(back_base, cb);
                    front_base = std::max(front_base, -cb);
                    for (const std::size_t pid : st.job.terminals[t].items) {
                        const Box b = board.fixed[pid].shape.bound();
                        const std::array corners{Point{b.x0, b.y0}, Point{b.x1, b.y0}, Point{b.x1, b.y1}, Point{b.x0, b.y1}};
                        for (const Point pt : corners) {
                            const Nm pb_c = proj_back(pt);
                            back_edge = std::max(back_edge, pb_c);
                            front_edge = std::max(front_edge, -pb_c);
                            u_edge_lo = std::min(u_edge_lo, proj_trans(pt));
                            u_edge_hi = std::max(u_edge_hi, proj_trans(pt));
                        }
                    }
                }
            };
            measure_pads(one, g1_all);
            measure_pads(two, g2_all);
            const Nm clear_base = std::max(nc_one.clearance, nc_two.clearance);
            const Nm arch_max = static_cast<Nm>(constants::bridge_arch_max.value);
            const auto try_arch_planar = [&](const State& st, const std::vector<std::size_t>& group, std::size_t layer, Nm rad, bool allow_sidestep, Nm dir_sign) -> NetBridge {
                NetBridge nb;
                if (group.size() < 2) return nb;
                std::vector<std::size_t> sorted = group;
                std::sort(sorted.begin(), sorted.end(), [&](std::size_t a, std::size_t b) {
                    const Point ca = st.job.terminals[a].centre, cb = st.job.terminals[b].centre;
                    const Nm ua = proj_trans(ca), ub = proj_trans(cb);
                    return ua != ub ? ua < ub : dir_sign * proj_back(ca) < dir_sign * proj_back(cb);
                });
                const Nm step_h = std::max(search.pitch, 2 * rad + clear_base);
                const Nm edge_ref = dir_sign >= 0 ? back_edge : front_edge;
                const Nm base_ref = dir_sign >= 0 ? back_base : front_base;
                const Nm start_b = edge_ref + clear_base + rad + static_cast<Nm>(constants::stub_step.value);
                const Nm max_b = base_ref + arch_max;
                const Point pa = st.job.terminals[sorted.front()].centre;
                const Point pb = st.job.terminals[sorted.back()].centre;
                const Nm ba = dir_sign * proj_back(pa), ua = proj_trans(pa);
                const Nm bb = dir_sign * proj_back(pb), ub = proj_trans(pb);
                const Nm du = ub - ua;
                for (Nm arch_b = start_b; arch_b <= max_b; arch_b += step_h) {
                    const Nm ha = arch_b - ba, hb = arch_b - bb;
                    if (ha <= 0 || hb <= 0) continue;
                    if (du > 0) {
                        const Nm c_full = std::min({ha, hb, du / 2});
                        const Nm c_half = std::min({ha / 2, hb / 2, du / 2});
                        const std::array chamfers{c_full, c_half, Nm{0}};
                        for (const Nm ch : chamfers) {
                            const std::size_t try_mark = world.mark();
                            std::vector<std::size_t> laid_ids;
                            double total_len = 0.0;
                            std::vector<Point> pts;
                            pts.push_back(pa);
                            if (ch > 0) {
                                pts.push_back(make_pt(dir_sign * (arch_b - ch), ua));
                                pts.push_back(make_pt(dir_sign * arch_b, ua + ch));
                                pts.push_back(make_pt(dir_sign * arch_b, ub - ch));
                                pts.push_back(make_pt(dir_sign * (arch_b - ch), ub));
                            } else {
                                pts.push_back(make_pt(dir_sign * arch_b, ua));
                                pts.push_back(make_pt(dir_sign * arch_b, ub));
                            }
                            pts.push_back(pb);
                            bool ok = commit_poly(st.job.net, layer, pts, rad, laid_ids, total_len);
                            for (std::size_t m = 1; ok && m + 1 < sorted.size(); ++m) {
                                const Point pm_c = st.job.terminals[sorted[m]].centre;
                                const Nm um = proj_trans(pm_c);
                                const Point rail_pt = make_pt(dir_sign * arch_b, um);
                                ok = commit_poly(st.job.net, layer, {pm_c, rail_pt}, rad, laid_ids, total_len);
                            }
                            if (ok && !laid_ids.empty() && load_of(world, laid_ids).sound) {
                                nb.ok = true;
                                nb.length = total_len;
                                for (const std::size_t id : laid_ids) nb.copper.push_back(world.item(id));
                                return nb;
                            }
                            world.rollback(try_mark);
                        }
                    }
                    if (allow_sidestep && sorted.size() == 2) {
                        const Nm sx_start = clear_base + rad + static_cast<Nm>(constants::stub_step.value);
                        for (const Nm side_sign : {Nm{1}, Nm{-1}}) {
                            for (Nm sx = sx_start; sx <= arch_max; sx += step_h) {
                                const Nm side_u = side_sign > 0 ? u_edge_hi + sx : u_edge_lo - sx;
                                for (const bool step_first : {true, false}) {
                                    const Point p_step = step_first ? pa : pb;
                                    const Point p_back = step_first ? pb : pa;
                                    const Nm b_step = proj_back(p_step), u_back = proj_trans(p_back);
                                    const std::size_t try_mark = world.mark();
                                    std::vector<std::size_t> laid_ids;
                                    double total_len = 0.0;
                                    const std::vector<Point> pts{
                                        p_step,
                                        make_pt(b_step, side_u),
                                        make_pt(dir_sign * arch_b, side_u),
                                        make_pt(dir_sign * arch_b, u_back),
                                        p_back
                                    };
                                    if (commit_poly(st.job.net, layer, pts, rad, laid_ids, total_len) &&
                                        !laid_ids.empty() && load_of(world, laid_ids).sound) {
                                        nb.ok = true;
                                        nb.length = total_len;
                                        for (const std::size_t id : laid_ids) nb.copper.push_back(world.item(id));
                                        return nb;
                                    }
                                    world.rollback(try_mark);
                                }
                            }
                        }
                    }
                }
                nb.ok = false;
                return nb;
            };
            const auto try_back_arch_planar = [&](const State& st, const std::vector<std::size_t>& group, std::size_t layer, Nm rad, bool allow_sidestep) -> NetBridge {
                return try_arch_planar(st, group, layer, rad, allow_sidestep, Nm{1});
            };
            std::vector<std::size_t> shared_layers;
            for (std::size_t layer = 0; layer < board.rules.layers.size(); ++layer) {
                if (board.rules.layers[layer].kind != LayerKind::signal) continue;
                bool ok = true;
                for (const std::size_t t : g1) {
                    const Item& p = board.fixed[one.job.terminals[t].items.front()];
                    if (layer < p.first || layer > p.last || !board.routable(one.job.net, layer)) ok = false;
                }
                for (const std::size_t t : g2) {
                    const Item& p = board.fixed[two.job.terminals[t].items.front()];
                    if (layer < p.first || layer > p.last || !board.routable(two.job.net, layer)) ok = false;
                }
                if (ok) shared_layers.push_back(layer);
            }
            const auto min_pad_dim = [&](const State& st, const std::vector<std::size_t>& group) {
                Nm best_d = std::numeric_limits<Nm>::max();
                for (const std::size_t t : group)
                    for (const std::size_t pid : st.job.terminals[t].items) {
                        const Box b = board.fixed[pid].shape.bound();
                        best_d = std::min(best_d, std::min(b.x1 - b.x0, b.y1 - b.y0));
                    }
                return best_d;
            };
            const Nm base_w1 = nc_one.pair_width > 0 ? nc_one.pair_width : nc_one.track;
            const Nm base_w2 = nc_two.pair_width > 0 ? nc_two.pair_width : nc_two.track;
            const Nm neck_w1 = g1.empty() ? base_w1 : std::max(board.rules.least_track, std::min(base_w1, min_pad_dim(one, g1)));
            const Nm neck_w2 = g2.empty() ? base_w2 : std::max(board.rules.least_track, std::min(base_w2, min_pad_dim(two, g2)));
            std::vector<std::pair<Nm, Nm>> rad_tries{{(base_w1 + 1) / 2, (base_w2 + 1) / 2}};
            if (neck_w1 < base_w1 || neck_w2 < base_w2) rad_tries.emplace_back((neck_w1 + 1) / 2, (neck_w2 + 1) / 2);
            std::vector<BridgeCandidate> candidates;
            const auto run_analytic_planar = [&](bool used_yield) {
                const auto record_analytic = [&](const NetBridge& f, const NetBridge& s) {
                    if (!f.ok || !s.ok) return;
                    candidates.push_back({f, s, chosen_exit.rep1, chosen_exit.rep2, chosen_exit.tip1, chosen_exit.tip2,
                                          corridor_is_clear(f, s), chosen_exit.chi_match, used_yield});
                };
                for (const std::size_t layer : shared_layers) {
                    for (const auto& [r1, r2] : rad_tries) {
                        if (g1.size() >= 2 && g2.size() < 2) {
                            const std::size_t m = world.mark();
                            NetBridge f = try_direct_planar(one, g1, layer, r1);
                            if (!f.ok) f = try_back_arch_planar(one, g1, layer, r1, true);
                            world.rollback(m);
                            if (f.ok) record_analytic(f, NetBridge{});
                        } else if (g2.size() >= 2 && g1.size() < 2) {
                            const std::size_t m = world.mark();
                            NetBridge s = try_direct_planar(two, g2, layer, r2);
                            if (!s.ok) s = try_back_arch_planar(two, g2, layer, r2, true);
                            world.rollback(m);
                            if (s.ok) record_analytic(NetBridge{}, s);
                        } else {
                            auto u_span = [&](const State& st, const std::vector<std::size_t>& group) {
                                Nm lo = std::numeric_limits<Nm>::max(), hi = std::numeric_limits<Nm>::min();
                                for (const std::size_t t : group) {
                                    const Nm u = proj_trans(st.job.terminals[t].centre);
                                    lo = std::min(lo, u);
                                    hi = std::max(hi, u);
                                }
                                return std::make_pair(lo, hi);
                            };
                            const auto [u1_lo, u1_hi] = u_span(one, g1);
                            const auto [u2_lo, u2_hi] = u_span(two, g2);
                            const bool g1_in_g2 = u2_lo <= u1_lo && u1_hi <= u2_hi && (u2_lo < u1_lo || u1_hi < u2_hi);
                            const bool g2_in_g1 = u1_lo <= u2_lo && u2_hi <= u1_hi && (u1_lo < u2_lo || u2_hi < u1_hi);
                            const bool separated = u1_hi < u2_lo || u2_hi < u1_lo;
                            if (separated) {
                                const std::size_t m = world.mark();
                                NetBridge f = try_direct_planar(one, g1, layer, r1);
                                if (!f.ok) f = try_back_arch_planar(one, g1, layer, r1, false);
                                NetBridge s;
                                if (f.ok) {
                                    s = try_direct_planar(two, g2, layer, r2);
                                    if (!s.ok) s = try_back_arch_planar(two, g2, layer, r2, false);
                                }
                                world.rollback(m);
                                if (f.ok && s.ok) record_analytic(f, s);
                            } else if (g1_in_g2) {
                                const std::size_t m = world.mark();
                                NetBridge f = try_direct_planar(one, g1, layer, r1);
                                if (!f.ok) f = try_back_arch_planar(one, g1, layer, r1, false);
                                NetBridge s;
                                if (f.ok) s = try_back_arch_planar(two, g2, layer, r2, true);
                                world.rollback(m);
                                if (f.ok && s.ok) record_analytic(f, s);
                            } else if (g2_in_g1) {
                                const std::size_t m = world.mark();
                                NetBridge s = try_direct_planar(two, g2, layer, r2);
                                if (!s.ok) s = try_back_arch_planar(two, g2, layer, r2, false);
                                NetBridge f;
                                if (s.ok) f = try_back_arch_planar(one, g1, layer, r1, true);
                                world.rollback(m);
                                if (f.ok && s.ok) record_analytic(f, s);
                            } else {
                                bool got_back_planar = false;
                                {
                                    const std::size_t m = world.mark();
                                    NetBridge f = try_direct_planar(one, g1, layer, r1);
                                    NetBridge s;
                                    if (f.ok) s = try_back_arch_planar(two, g2, layer, r2, true);
                                    world.rollback(m);
                                    if (f.ok && s.ok) {
                                        record_analytic(f, s);
                                        got_back_planar = true;
                                    }
                                }
                                {
                                    const std::size_t m = world.mark();
                                    NetBridge s = try_direct_planar(two, g2, layer, r2);
                                    NetBridge f;
                                    if (s.ok) f = try_back_arch_planar(one, g1, layer, r1, true);
                                    world.rollback(m);
                                    if (f.ok && s.ok) {
                                        record_analytic(f, s);
                                        got_back_planar = true;
                                    }
                                }
                                if (!got_back_planar && !g1_all.empty() && !g2_all.empty()) {
                                    const Nm u_exit1 = proj_trans(one.job.terminals[chosen_exit.rep1].centre);
                                    const Nm u_exit2 = proj_trans(two.job.terminals[chosen_exit.rep2].centre);
                                    if (u_exit1 < u2_lo - clear_base || u_exit1 > u2_hi + clear_base) {
                                        const std::size_t m = world.mark();
                                        NetBridge f = try_arch_planar(one, g1, layer, r1, false, Nm{1});
                                        NetBridge s;
                                        if (f.ok) s = try_arch_planar(two, g2, layer, r2, false, Nm{-1});
                                        world.rollback(m);
                                        if (f.ok && s.ok) record_analytic(f, s);
                                    }
                                    if (u_exit2 < u1_lo - clear_base || u_exit2 > u1_hi + clear_base) {
                                        const std::size_t m = world.mark();
                                        NetBridge s = try_arch_planar(two, g2, layer, r2, false, Nm{1});
                                        NetBridge f;
                                        if (s.ok) f = try_arch_planar(one, g1, layer, r1, false, Nm{-1});
                                        world.rollback(m);
                                        if (f.ok && s.ok) record_analytic(f, s);
                                    }
                                }
                            }
                        }
                    }
                }
            };
            run_analytic_planar(false);
            const auto is_ideal_planar = [](const BridgeCandidate& c) {
                return c.first.vias + c.second.vias == 0 && c.corridor_clear && c.chirality_match;
            };
            bool have_ideal_planar = std::any_of(candidates.begin(), candidates.end(), is_ideal_planar);
            bool have_zero_via = std::any_of(candidates.begin(), candidates.end(), [](const BridgeCandidate& c) { return c.first.vias + c.second.vias == 0; });
            struct BridgeYield {
                std::size_t state_idx = 0, term_idx = 0;
                double dist = 0;
                std::vector<std::size_t> prev_stub;
            };
            std::vector<BridgeYield> bridge_yields;
            if (!have_ideal_planar) {
                std::optional<Box> arch_box;
                const auto grow_part = [&](const State& st, const std::vector<std::size_t>& group) {
                    for (const std::size_t t : group)
                        for (const std::size_t pid : st.job.terminals[t].items) {
                            const Box b = board.fixed[pid].shape.bound();
                            arch_box = arch_box ? layout::united(*arch_box, b) : b;
                        }
                };
                grow_part(one, g1_all);
                grow_part(two, g2_all);
                if (arch_box) {
                    Box zone = layout::grown(*arch_box, arch_max);
                    if (has_corridor) zone = layout::united(zone, keep_box);
                    for (std::size_t s = 0; s < states.size(); ++s) {
                        if (paired_nets.count(states[s].job.net) != 0) continue;
                        for (std::size_t t = 0; t < states[s].job.terminals.size(); ++t) {
                            if (t < states[s].taps.size() && !states[s].taps[t].empty()) continue;
                            if (states[s].job.plane && t < states[s].done.size() && states[s].done[t] != 0) continue;
                            if (t >= states[s].stubs.size() || states[s].stubs[t].empty()) continue;
                            std::optional<Box> sbox;
                            bool all_live = true;
                            for (const std::size_t sid : states[s].stubs[t]) {
                                if (sid < board.fixed.size() || !world.present(sid)) {
                                    all_live = false;
                                    break;
                                }
                                const Box b = world.item(sid).shape.bound();
                                sbox = sbox ? layout::united(*sbox, b) : b;
                            }
                            if (!all_live || !sbox || !layout::overlaps(*sbox, zone)) continue;
                            const Point sc{(sbox->x0 + sbox->x1) / 2, (sbox->y0 + sbox->y1) / 2};
                            bridge_yields.push_back({s, t, length_of(sc, c_pt), states[s].stubs[t]});
                        }
                    }
                    std::sort(bridge_yields.begin(), bridge_yields.end(), [](const BridgeYield& a, const BridgeYield& b) {
                        if (a.dist != b.dist) return a.dist < b.dist;
                        if (a.state_idx != b.state_idx) return a.state_idx < b.state_idx;
                        return a.term_idx < b.term_idx;
                    });
                    const std::size_t yield_cap = static_cast<std::size_t>(constants::pair_stub_yield_cap.value);
                    if (bridge_yields.size() > yield_cap) bridge_yields.resize(yield_cap);
                    if (!bridge_yields.empty()) {
                        const std::size_t yield_mark = world.mark();
                        for (const BridgeYield& by : bridge_yields)
                            for (const std::size_t sid : by.prev_stub)
                                if (world.present(sid)) world.remove(sid);
                        run_analytic_planar(true);
                        world.rollback(yield_mark);
                        have_ideal_planar = std::any_of(candidates.begin(), candidates.end(), is_ideal_planar);
                        have_zero_via = std::any_of(candidates.begin(), candidates.end(), [](const BridgeCandidate& c) { return c.first.vias + c.second.vias == 0; });
                    }
                }
            }
            if (!have_ideal_planar && !have_zero_via) {
                const auto route_group = [&](const State& st, const std::vector<std::size_t>& group) -> NetBridge {
                    NetBridge nb;
                    if (group.size() < 2) return nb;
                    const std::size_t net_mark = world.mark();
                    std::vector<std::size_t> tree = st.job.terminals[group.front()].items;
                    std::vector<char> joined(group.size(), 0);
                    joined[0] = 1;
                    std::vector<std::size_t> laid_ids;
                    for (std::size_t step = 1; step < group.size(); ++step) {
                        std::size_t best_k = group.size();
                        double best_d = std::numeric_limits<double>::max();
                        for (std::size_t k = 0; k < group.size(); ++k) {
                            if (joined[k]) continue;
                            for (std::size_t m = 0; m < group.size(); ++m) {
                                if (!joined[m]) continue;
                                const double d = length_of(st.job.terminals[group[k]].centre, st.job.terminals[group[m]].centre);
                                if (d < best_d) {
                                    best_d = d;
                                    best_k = k;
                                }
                            }
                        }
                        if (best_k == group.size()) {
                            nb.ok = false;
                            break;
                        }
                        const SearchResult found = find_path(world, bridge_setup, st.job.net, st.job.terminals[group[best_k]].items, tree);
                        opened += found.opened;
                        if (!found.path || found.path->length > 2 * constants::breakout_reach.value) {
                            nb.ok = false;
                            break;
                        }
                        bool commit_ok = true;
                        std::vector<std::size_t> step_ids;
                        for (const Item& item : found.path->items) {
                            if (item.kind == ItemKind::track && track_crosses_split(board, item)) {
                                commit_ok = false;
                                break;
                            }
                            const Nm vip_inset = bridge_setup.strict_dam ? static_cast<Nm>(constants::vip_edge_inset.value) : Nm{0};
                            if (item.kind == ItemKind::via && (!world.pours_admit(item) || !world.has_pad_mask_dam(item, dam, vip_inset) || !via_vip_inset_ok(world, item))) {
                                commit_ok = false;
                                break;
                            }
                            if (!within(item.shape, board.outline, board.rules.edge_clearance) || world.conflict(item)) {
                                commit_ok = false;
                                break;
                            }
                            step_ids.push_back(world.add(item));
                        }
                        if (!commit_ok) {
                            nb.ok = false;
                            break;
                        }
                        laid_ids.insert(laid_ids.end(), step_ids.begin(), step_ids.end());
                        tree.insert(tree.end(), step_ids.begin(), step_ids.end());
                        tree.insert(tree.end(), st.job.terminals[group[best_k]].items.begin(), st.job.terminals[group[best_k]].items.end());
                        nb.length += found.path->length;
                        nb.vias += found.path->vias;
                        joined[best_k] = 1;
                    }
                    if (nb.ok && !laid_ids.empty() && !load_of(world, laid_ids).sound) nb.ok = false;
                    if (nb.ok) {
                        for (const std::size_t id : laid_ids) nb.copper.push_back(world.item(id));
                    } else {
                        world.rollback(net_mark);
                        nb.copper.clear();
                    }
                    return nb;
                };
                const auto run_order = [&](bool swap, bool with_keepout) -> std::optional<BridgeCandidate> {
                    const std::size_t order_mark = world.mark();
                    if (with_keepout && has_corridor)
                        world.add(Item{ItemKind::keepout, no_net, 0, board.rules.layers.size() - 1, corridor_shape, 0, {}, 0});
                    NetBridge f, s;
                    if (!swap) {
                        f = route_group(one, g1);
                        if (f.ok) s = route_group(two, g2);
                    } else {
                        s = route_group(two, g2);
                        if (s.ok) f = route_group(one, g1);
                    }
                    world.rollback(order_mark);
                    if (!f.ok || !s.ok) return std::nullopt;
                    return BridgeCandidate{std::move(f), std::move(s), chosen_exit.rep1, chosen_exit.rep2, chosen_exit.tip1, chosen_exit.tip2,
                                           corridor_is_clear(f, s), chosen_exit.chi_match, false};
                };
                bool got_guarded = false;
                if (has_corridor) {
                    if (auto c = run_order(false, true)) {
                        candidates.push_back(std::move(*c));
                        got_guarded = true;
                    }
                    if (g1.size() >= 2 && g2.size() >= 2) {
                        if (auto c = run_order(true, true)) {
                            candidates.push_back(std::move(*c));
                            got_guarded = true;
                        }
                    }
                }
                if (!got_guarded) {
                    if (auto c = run_order(false, false)) candidates.push_back(std::move(*c));
                    if (g1.size() >= 2 && g2.size() >= 2) {
                        if (auto c = run_order(true, false)) candidates.push_back(std::move(*c));
                    }
                }
            }
            const auto rank_key = [](const BridgeCandidate& c) {
                const std::size_t total_vias = c.first.vias + c.second.vias;
                return std::make_tuple(total_vias == 0 ? 1 : 0, c.corridor_clear ? 1 : 0, c.chirality_match ? 1 : 0, !c.used_yield ? 1 : 0,
                                       -static_cast<long long>(total_vias), -std::abs(c.first.length - c.second.length), -(c.first.length + c.second.length));
            };
            const BridgeCandidate* pick = nullptr;
            for (const BridgeCandidate& c : candidates)
                if (!pick || rank_key(c) > rank_key(*pick)) pick = &c;
            bool committed = false;
            std::vector<std::size_t> one_ids, two_ids;
            std::vector<BridgeYield> committed_yields;
            if (pick) {
                if (pick->used_yield) {
                    committed_yields = bridge_yields;
                    for (const BridgeYield& by : committed_yields) {
                        for (const std::size_t sid : by.prev_stub) {
                            lifted_stub_ids.insert(sid);
                            if (world.present(sid)) world.remove(sid);
                        }
                        states[by.state_idx].stubs[by.term_idx].clear();
                        keeper.invalidate(by.state_idx, by.term_idx);
                    }
                }
                const std::vector<std::size_t> laid = keeper.lay(world, [&]() -> std::vector<std::size_t> {
                    one_ids.clear();
                    two_ids.clear();
                    const std::size_t commit_mark = world.mark();
                    for (const Item& item : pick->first.copper) {
                        if (world.conflict(item) || (item.kind == ItemKind::via && !world.pours_admit(item))) {
                            world.rollback(commit_mark);
                            one_ids.clear();
                            return {};
                        }
                        one_ids.push_back(world.add(item));
                    }
                    for (const Item& item : pick->second.copper) {
                        if (world.conflict(item) || (item.kind == ItemKind::via && !world.pours_admit(item))) {
                            world.rollback(commit_mark);
                            one_ids.clear();
                            two_ids.clear();
                            return {};
                        }
                        two_ids.push_back(world.add(item));
                    }
                    std::vector<std::size_t> all = one_ids;
                    all.insert(all.end(), two_ids.begin(), two_ids.end());
                    return all;
                });
                committed = !laid.empty();
            }
            if (!committed) {
                world.rollback(part_mark);
                for (const BridgeYield& by : committed_yields) {
                    states[by.state_idx].stubs[by.term_idx] = by.prev_stub;
                    keeper.invalidate(by.state_idx, by.term_idx);
                }
                for (const auto& [t, prev] : saved_one_stubs) {
                    one.stubs[t] = prev;
                    keeper.invalidate(one_idx, t);
                }
                for (const auto& [t, prev] : saved_two_stubs) {
                    two.stubs[t] = prev;
                    keeper.invalidate(two_idx, t);
                }
                continue;
            }
            search.lanes.erase(std::remove_if(search.lanes.begin(), search.lanes.end(),
                                              [&](const Lane& lane) { return lifted_stub_ids.count(lane.stub) != 0; }),
                               search.lanes.end());
            if (g1.size() >= 2 && !one_ids.empty()) {
                const std::size_t rep1 = pick->rep1;
                one.paths.push_back({one_ids, pick->first.length, pick->first.vias, true});
                one.items.insert(one.items.end(), one_ids.begin(), one_ids.end());
                out[couple].first_groups[rep1] = g1;
                out[couple].first_copper[rep1] = one_ids;
                out[couple].first_exit_tip[rep1] = pick->tip1;
                out[couple].first_links += g1.size() - 1;
                out[couple].first_length += pick->first.length;
                out[couple].first_vias += pick->first.vias;
            }
            if (g2.size() >= 2 && !two_ids.empty()) {
                const std::size_t rep2 = pick->rep2;
                two.paths.push_back({two_ids, pick->second.length, pick->second.vias, true});
                two.items.insert(two.items.end(), two_ids.begin(), two_ids.end());
                out[couple].second_groups[rep2] = g2;
                out[couple].second_copper[rep2] = two_ids;
                out[couple].second_exit_tip[rep2] = pick->tip2;
                out[couple].second_links += g2.size() - 1;
                out[couple].second_length += pick->second.length;
                out[couple].second_vias += pick->second.vias;
            }
            if (!g1_all.empty() && !g2_all.empty() && ((g1.size() >= 2 && !one_ids.empty()) || (g2.size() >= 2 && !two_ids.empty()))) {
                auto& alts = out[couple].alt_tips[{pick->rep1, pick->rep2}];
                for (const ExitChoice& ec : exit_choices) {
                    if (!ec.has_shared || !ec.unobstructed || !ec.adjacent) continue;
                    const std::pair<Point, Point> pair_tip{ec.tip1, ec.tip2};
                    if (std::find(alts.begin(), alts.end(), pair_tip) == alts.end()) alts.push_back(pair_tip);
                }
            }
        }
    }
    return out;
}

}

std::vector<ShutExit> shut_exits(const World& world) {
    std::vector<ShutExit> shut;
    for (const Exit& exit : crowded_exits(world, false))
        if (const auto hit = shut_by(world, exit); hit && (hit->edge || hit->item < world.board().fixed.size()))
            shut.push_back({world.board().fixed[exit.pad].owner, hit->edge ? std::string("the board edge") : std::string(kind_name(world.item(hit->item).kind)) + " " + world.item(hit->item).owner});
    return shut;
}

std::vector<PairNets> differential_pairs(const World& world) {
    const Board& board = world.board();
    std::vector<Job> jobs = jobs_of(world);
    std::stable_sort(jobs.begin(), jobs.end(), [&](const Job& a, const Job& b) { return laid_before(board, a, b); });
    std::vector<const Job*> listed;
    for (const Job& job : jobs) listed.push_back(&job);
    std::vector<PairNets> pairs;
    for (const auto& [one, two] : couples_of(board, listed)) pairs.push_back({jobs[one].net, jobs[two].net});
    return pairs;
}

std::vector<CrowdedPin> crowded_pins(const World& world) {
    std::vector<CrowdedPin> pins;
    for (const Exit& exit : crowded_exits(world, false)) {
        const std::string& owner = world.board().fixed[exit.pad].owner;
        pins.push_back({exit.pad, owner.substr(0, owner.find('.')), exit.along_x, exit.sign, exit.along_x ? exit.centre.x : exit.centre.y, exit.rank});
    }
    return pins;
}

std::vector<JoinJob> join_jobs(const World& world) {
    std::vector<JoinJob> out;
    for (const Job& job : jobs_of(world)) {
        JoinJob entry{job.net, job.plane, {}, job.planted};
        for (const Terminal& terminal : job.terminals) entry.terminals.push_back(terminal.items);
        out.push_back(std::move(entry));
    }
    return out;
}

}
