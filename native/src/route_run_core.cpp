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

std::atomic<bool> faults_verified{false};

constexpr NamedConstant via_cluster_span_mult{"via_cluster_span_mult", 4, "ratio", "policy",
    "pad-plus-hole-spacing multiplier defining the spatial clustering radius for multi-via gang PourGuard admission in commit"};
[[maybe_unused]] constexpr std::array route_run_core_local_registry{via_cluster_span_mult};

std::optional<Item> vip_center_snap(const World& world, const Item& drilled, Nm min_inset, Nm dam) {
    if (drilled.kind != ItemKind::via || drilled.net == no_net) return std::nullopt;
    const Board& board = world.board();
    const NetClass& entry = board.rules.classes[board.nets[static_cast<std::size_t>(drilled.net)].net_class];
    for (const std::size_t id : world.meeting(drilled)) {
        const Item& other = world.item(id);
        if (other.kind != ItemKind::pad || other.net != drilled.net || other.first != other.last) continue;
        if (other.first < drilled.first || other.first > drilled.last) continue;
        if (!touching(disc(drilled.shape.core[0], 0), other.shape)) continue;
        if (contains_disc(other.shape, drilled.shape.core[0], drilled.shape.radius + min_inset)) continue;
        const Box pb = other.shape.bound();
        const Point pc{(pb.x0 + pb.x1) / 2, (pb.y0 + pb.y1) / 2};
        const Item centered = via(board, drilled.net, pc);
        if (!via_vip_inset_ok(world, centered, min_inset)) continue;
        if (!within(centered.shape, board.outline, board.rules.edge_clearance) || has_same_via(world, centered) ||
            world.conflict(centered) || !world.via_connects_plane(centered) || !world.pierces_safely(centered) ||
            !world.pours_admit(centered) || !world.has_pad_mask_dam(centered, dam, min_inset))
            continue;
        bool needed_plane = false;
        bool landed_plane = false;
        for (std::size_t layer = drilled.first; layer <= drilled.last; ++layer) {
            const Layer& on = board.rules.layers[layer];
            if (on.kind == LayerKind::plane && on.carries(drilled.net) &&
                on.holds(drilled.net, drilled.shape.core[0], drilled.shape.radius, world.plane(layer))) {
                needed_plane = true;
                if (on.holds(drilled.net, pc, centered.shape.radius + entry.clearance, world.plane(layer)) &&
                    world.lands_on_main_plane(layer, centered))
                    landed_plane = true;
            }
        }
        if (!needed_plane || landed_plane) return centered;
    }
    return std::nullopt;
}

}

namespace run_detail {

bool verifying_faults() { return faults_verified.load(); }

Point centre_of(const Item& item) {
    const Box bound = item.shape.bound();
    return {(bound.x0 + bound.x1) / 2, (bound.y0 + bound.y1) / 2};
}

bool on_own_plane(const Board& board, const Item& item) {
    for (std::size_t layer = item.first; layer <= item.last; ++layer)
        if (board.rules.layers[layer].net_at(centre_of(item)) == item.net) return true;
    return false;
}

std::vector<Job> jobs_of(const World& world) {
    const Board& board = world.board();
    std::vector<char> planar(board.nets.size(), 0);
    for (const Layer& layer : board.rules.layers)
        for (std::size_t net = 0; net < board.nets.size(); ++net)
            if (layer.carries(static_cast<int>(net))) planar[net] = 1;
    std::map<int, std::vector<std::size_t>> members;
    for (std::size_t id = 0; id < board.fixed.size(); ++id)
        if (board.fixed[id].net != no_net && board.fixed[id].kind != ItemKind::keepout) members[board.fixed[id].net].push_back(id);
    std::vector<Job> jobs;
    for (const auto& [net, ids] : members) {
        std::vector<std::size_t> group(ids.size());
        std::iota(group.begin(), group.end(), std::size_t{0});
        const auto root = [&](std::size_t node) {
            while (group[node] != node) node = group[node] = group[group[node]];
            return node;
        };
        for (std::size_t a = 0; a < ids.size(); ++a)
            for (std::size_t b = a + 1; b < ids.size(); ++b) {
                const Item& one = board.fixed[ids[a]];
                const Item& other = board.fixed[ids[b]];
                if (one.first <= other.last && other.first <= one.last && touching(one.shape, other.shape)) group[root(a)] = root(b);
            }
        Job job;
        job.net = net;
        job.plane = planar[static_cast<std::size_t>(net)] != 0;
        std::map<std::size_t, std::size_t> slot;
        for (std::size_t index = 0; index < ids.size(); ++index) {
            const auto found = slot.emplace(root(index), job.terminals.size());
            if (found.second) job.terminals.push_back({{}, centre_of(board.fixed[ids[index]])});
            job.terminals[found.first->second].items.push_back(ids[index]);
        }
        for (Terminal& terminal : job.terminals) {
            const auto sensing = [&](std::size_t id) { return board.fixed[id].owner == planned_sense || (board.fixed[id].kind == ItemKind::pad && board.taps.count(board.fixed[id].owner) != 0); };
            if (std::none_of(terminal.items.begin(), terminal.items.end(), [&](std::size_t id) { return board.fixed[id].owner == planned_sense; })) continue;
            terminal.items.erase(std::remove_if(terminal.items.begin(), terminal.items.end(), sensing), terminal.items.end());
            if (terminal.items.empty()) throw RouteError("route: the planned sense copper of " + board.nets[static_cast<std::size_t>(net)].name + " touches no pad it senses at");
            terminal.centre = centre_of(board.fixed[terminal.items.front()]);
        }
        if (job.plane) {
            std::vector<Terminal> kept;
            for (Terminal& terminal : job.terminals) {
                if (std::none_of(terminal.items.begin(), terminal.items.end(), [&](std::size_t id) { return on_own_plane(board, board.fixed[id]); })) {
                    kept.push_back(std::move(terminal));
                    continue;
                }
                job.planted.insert(job.planted.end(), terminal.items.begin(), terminal.items.end());
            }
            job.terminals = std::move(kept);
            if (job.terminals.empty()) continue;
        } else if (job.terminals.size() < 2) {
            continue;
        }
        Box hull{job.terminals.front().centre.x, job.terminals.front().centre.y, job.terminals.front().centre.x, job.terminals.front().centre.y};
        for (const Terminal& terminal : job.terminals) hull = layout::united(hull, Box{terminal.centre.x, terminal.centre.y, terminal.centre.x, terminal.centre.y});
        job.span = static_cast<double>(hull.x1 - hull.x0) + static_cast<double>(hull.y1 - hull.y0);
        jobs.push_back(std::move(job));
    }
    return jobs;
}

bool laid_before(const Board& board, const Job& a, const Job& b) {
    const auto local = [&](const Job& job) { return !job.plane && job.span <= constants::local_span.value; };
    if (local(a) != local(b)) return local(a);
    if (a.plane != b.plane) return a.plane;
    const bool stated_a = board.nets[static_cast<std::size_t>(a.net)].net_class != 0, stated_b = board.nets[static_cast<std::size_t>(b.net)].net_class != 0;
    if (stated_a != stated_b) return stated_a;
    if (a.span != b.span) return a.span < b.span;
    return a.net < b.net;
}

std::vector<std::pair<std::size_t, std::size_t>> couples_of(const Board& board, const std::vector<const Job*>& jobs) {
    std::vector<std::pair<std::size_t, std::size_t>> couples;
    std::vector<bool> taken(jobs.size(), false);
    for (std::size_t index = 0; index < jobs.size(); ++index) {
        const Job& one = *jobs[index];
        if (one.plane || taken[index] || one.terminals.size() < 2) continue;
        for (std::size_t other = index + 1; other < jobs.size(); ++other) {
            const Job& two = *jobs[other];
            if (two.plane || taken[other] || two.terminals.size() < 2 || board.pairs.count({std::min(one.net, two.net), std::max(one.net, two.net)}) == 0) continue;
            couples.emplace_back(index, other);
            taken[index] = taken[other] = true;
            break;
        }
    }
    return couples;
}

std::vector<PairSpan> pair_spans(const Board& board, const Job& one, const Job& two, const PairBridge* bridge) {
    const auto part_of = [&](const Terminal& terminal) {
        const std::string& owner = board.fixed[terminal.items.front()].owner;
        return owner.substr(0, owner.find('.'));
    };
    struct ActiveTerm {
        std::size_t rep = 0;
        Point centre{};
        std::string part;
    };
    const auto active_of = [&](const Job& job, const std::map<std::size_t, std::vector<std::size_t>>* groups,
                               const std::map<std::size_t, Point>* exit_tips) {
        std::set<std::size_t> absorbed;
        if (groups) {
            for (const auto& [rep, members] : *groups)
                for (const std::size_t m : members)
                    if (m != rep) absorbed.insert(m);
        }
        std::vector<ActiveTerm> out;
        for (std::size_t i = 0; i < job.terminals.size(); ++i) {
            if (absorbed.count(i) != 0) continue;
            Point c = job.terminals[i].centre;
            if (exit_tips) {
                const auto eit = exit_tips->find(i);
                if (eit != exit_tips->end()) {
                    c = eit->second;
                    out.push_back({i, c, part_of(job.terminals[i])});
                    continue;
                }
            }
            if (groups) {
                const auto git = groups->find(i);
                if (git != groups->end() && !git->second.empty()) {
                    double sx = 0, sy = 0;
                    for (const std::size_t m : git->second) {
                        sx += static_cast<double>(job.terminals[m].centre.x);
                        sy += static_cast<double>(job.terminals[m].centre.y);
                    }
                    c = {static_cast<Nm>(std::llround(sx / static_cast<double>(git->second.size()))),
                         static_cast<Nm>(std::llround(sy / static_cast<double>(git->second.size())))};
                }
            }
            out.push_back({i, c, part_of(job.terminals[i])});
        }
        return out;
    };
    const std::vector<ActiveTerm> one_active = active_of(one, bridge ? &bridge->first_groups : nullptr, bridge ? &bridge->first_exit_tip : nullptr);
    const std::vector<ActiveTerm> two_active = active_of(two, bridge ? &bridge->second_groups : nullptr, bridge ? &bridge->second_exit_tip : nullptr);
    if (one_active.size() < 2 || two_active.size() < 2) return {};
    if (one_active.size() == 2 && two_active.size() == 2) {
        const std::size_t near = length_of(one_active[0].centre, two_active[0].centre) <= length_of(one_active[0].centre, two_active[1].centre) ? 0 : 1;
        const Point mid_a{(one_active[0].centre.x + two_active[near].centre.x) / 2, (one_active[0].centre.y + two_active[near].centre.y) / 2};
        const Point mid_b{(one_active[1].centre.x + two_active[1 - near].centre.x) / 2, (one_active[1].centre.y + two_active[1 - near].centre.y) / 2};
        return {{one_active[0].rep, two_active[near].rep, one_active[1].rep, two_active[1 - near].rep, length_of(mid_a, mid_b)}};
    }
    struct Match {
        std::size_t first = 0, second = 0;
        bool same_part = false;
        double apart = 0;
    };
    std::vector<Match> candidates;
    for (std::size_t i = 0; i < one_active.size(); ++i)
        for (std::size_t j = 0; j < two_active.size(); ++j)
            candidates.push_back({i, j, one_active[i].part == two_active[j].part, length_of(one_active[i].centre, two_active[j].centre)});
    std::sort(candidates.begin(), candidates.end(), [](const Match& a, const Match& b) {
        if (a.same_part != b.same_part) return a.same_part;
        return a.apart < b.apart;
    });
    const auto match_with_cap = [&](double max_apart) {
        std::vector<char> used_one(one_active.size(), 0), used_two(two_active.size(), 0);
        std::vector<std::pair<std::size_t, std::size_t>> out;
        for (const Match& cand : candidates) {
            if (used_one[cand.first] || used_two[cand.second]) continue;
            if (!cand.same_part && cand.apart > max_apart) continue;
            used_one[cand.first] = used_two[cand.second] = 1;
            out.emplace_back(cand.first, cand.second);
        }
        return out;
    };
    const double strict_apart = (one_active.size() > 2 && two_active.size() > 2)
                                    ? 2.0 * constants::pair_reach.value
                                    : 2.0 * constants::breakout_reach.value;
    std::vector<std::pair<std::size_t, std::size_t>> matched = match_with_cap(strict_apart);
    if (matched.size() < 2 && strict_apart < 2.0 * constants::breakout_reach.value) {
        matched = match_with_cap(2.0 * constants::breakout_reach.value);
    }
    if (matched.size() < 2) return {};
    std::vector<Point> mids;
    for (const auto& [i, j] : matched)
        mids.push_back({(one_active[i].centre.x + two_active[j].centre.x) / 2, (one_active[i].centre.y + two_active[j].centre.y) / 2});
    std::size_t start = 0;
    double best_diam = -1;
    for (std::size_t a = 0; a < mids.size(); ++a)
        for (std::size_t b = a + 1; b < mids.size(); ++b) {
            const double d = length_of(mids[a], mids[b]);
            if (d > best_diam) {
                best_diam = d;
                start = a;
            }
        }
    std::vector<std::size_t> chain{start};
    std::vector<char> visited(matched.size(), 0);
    visited[start] = 1;
    while (chain.size() < matched.size()) {
        std::size_t next = matched.size();
        double nearest = std::numeric_limits<double>::max();
        for (std::size_t i = 0; i < matched.size(); ++i) {
            if (visited[i]) continue;
            const double d = length_of(mids[chain.back()], mids[i]);
            if (d < nearest) {
                nearest = d;
                next = i;
            }
        }
        if (next == matched.size()) break;
        visited[next] = 1;
        chain.push_back(next);
    }
    std::vector<PairSpan> spans;
    for (std::size_t k = 0; k + 1 < chain.size(); ++k) {
        const auto [a1, a2] = matched[chain[k]];
        const auto [b1, b2] = matched[chain[k + 1]];
        spans.push_back({one_active[a1].rep, two_active[a2].rep, one_active[b1].rep, two_active[b2].rep, length_of(mids[chain[k]], mids[chain[k + 1]])});
    }
    std::stable_sort(spans.begin(), spans.end(), [](const PairSpan& a, const PairSpan& b) { return a.span > b.span; });
    return spans;
}

std::size_t pads_named(const Board& board, const Item& pad) {
    if (pad.kind != ItemKind::pad) return 0;
    return static_cast<std::size_t>(std::count_if(board.fixed.begin(), board.fixed.end(), [&](const Item& item) { return item.kind == ItemKind::pad && item.owner == pad.owner; }));
}

NetBalance balance_of(const Board& board, const Job& job, std::vector<double>* fed_of,
                      std::vector<double>* drawn_of, std::vector<double>* carried) {
    if (fed_of) fed_of->assign(job.terminals.size(), 0.0);
    if (drawn_of) drawn_of->assign(job.terminals.size(), 0.0);
    if (carried) carried->assign(job.terminals.size(), 0.0);
    NetBalance out;
    for (std::size_t index = 0; index < job.terminals.size(); ++index) {
        double into = 0.0, away = 0.0;
        for (const std::size_t id : job.terminals[index].items) {
            const BranchNode node = branch_node(board, board.fixed[id], pads_named(board, board.fixed[id]));
            into += node.fed;
            away += node.drawn;
        }
        if (fed_of) (*fed_of)[index] = into;
        if (drawn_of) (*drawn_of)[index] = away;
        if (carried) (*carried)[index] = std::max(into, away);
        out.fed += into;
        out.drawn += away;
        out.max_feed = std::max(out.max_feed, into);
    }
    const double ratio = out.drawn > 0.0 ? out.fed / out.drawn : 0.0;
    const double copies = std::round(ratio);
    const bool ored = out.drawn > 0.0 && copies >= constants::ored_sources_min.value &&
                      std::abs(ratio - copies) <= constants::balance_slack.value * copies &&
                      out.max_feed <= out.drawn * (1.0 + constants::balance_slack.value);
    out.whole = ored ? out.drawn : std::max(out.fed, out.drawn);
    out.balanced = ored || std::abs(out.fed - out.drawn) <= constants::balance_slack.value * out.whole;
    out.load_floor = (!out.balanced && out.whole > 0.0) ? out.whole : 0.0;
    return out;
}

Load load_of(const World& world, const std::vector<std::size_t>& added, BranchCluster cluster, double floor_amps) {
    Load load;
    const Board& board = world.board();
    const auto wire = [&](const Item& item) { return (item.kind == ItemKind::track || item.kind == ItemKind::via) && !item.sense; };
    std::vector<std::size_t> queue;
    std::map<std::size_t, std::size_t> slot;
    for (const std::size_t id : added)
        if (wire(world.item(id)) && slot.emplace(id, queue.size()).second) queue.push_back(id);
    if (queue.empty()) return load;
    const int net = world.item(queue.front()).net;
    const std::set<std::size_t> fresh(added.begin(), added.end());
    std::vector<std::vector<std::size_t>> touching;
    for (std::size_t next = 0; next < queue.size(); ++next) {
        const bool first = fresh.count(queue[next]) != 0;
        touching.emplace_back();
        world.each_meeting(world.item(queue[next]), [&](std::size_t id) {
            const Item& other = world.item(id);
            if (other.net != net || id == queue[next]) return;
            if (first && fresh.count(id) == 0) load.touched.push_back(id);
            if (other.kind != ItemKind::pad && !wire(other)) return;
            const auto found = slot.emplace(id, queue.size());
            if (found.second) queue.push_back(id);
            touching[next].push_back(found.first->second);
        });
    }
    std::sort(load.touched.begin(), load.touched.end());
    load.touched.erase(std::unique(load.touched.begin(), load.touched.end()), load.touched.end());
    std::vector<BranchNode> nodes;
    for (const std::size_t id : queue) nodes.push_back(branch_node(board, world.item(id), pads_named(board, world.item(id))));
    if (floor_amps <= 0.0 && std::none_of(nodes.begin(), nodes.end(), [](const BranchNode& node) { return node.fed > 0 || node.drawn > 0; })) return load;
    std::vector<char> seen_comp(queue.size(), 0);
    for (std::size_t seed = 0; seed < queue.size(); ++seed) {
        if (seen_comp[seed]) continue;
        std::vector<std::size_t> comp{seed};
        seen_comp[seed] = 1;
        for (std::size_t head = 0; head < comp.size(); ++head)
            for (const std::size_t nb : touching[comp[head]])
                if (!seen_comp[nb]) {
                    seen_comp[nb] = 1;
                    comp.push_back(nb);
                }
        std::vector<BranchNode> sub_nodes;
        sub_nodes.reserve(comp.size());
        bool has_current = false;
        for (const std::size_t idx : comp) {
            sub_nodes.push_back(nodes[idx]);
            if (nodes[idx].fed > 0 || nodes[idx].drawn > 0) has_current = true;
        }
        if (!has_current && floor_amps <= 0.0) continue;
        std::vector<std::size_t> local_of(queue.size(), comp.size());
        for (std::size_t i = 0; i < comp.size(); ++i) local_of[comp[i]] = i;
        std::vector<std::vector<std::size_t>> sub_touching(comp.size());
        for (std::size_t i = 0; i < comp.size(); ++i)
            for (const std::size_t nb : touching[comp[i]])
                if (local_of[nb] < comp.size()) sub_touching[i].push_back(local_of[nb]);
        std::vector<const Item*> sub_items;
        sub_items.reserve(comp.size());
        for (const std::size_t idx : comp) sub_items.push_back(&world.item(queue[idx]));
        assign_via_gangs(board, sub_items, sub_touching, sub_nodes);
        const std::vector<double> amps = branch_amps(sub_nodes, sub_touching, cluster);
        std::vector<double> eff_amps = amps;
        if (floor_amps > 0.0)
            for (double& a : eff_amps) a = std::max(a, floor_amps);
        for (std::size_t i = 0; i < comp.size(); ++i) {
            const std::size_t orig = comp[i];
            const Item& item = world.item(queue[orig]);
            const bool own = fresh.count(queue[orig]) != 0;
            if (own && sub_nodes[i].wire) load.amps = std::max(load.amps, eff_amps[i]);
            if (item.kind != ItemKind::track || 2 * item.shape.radius >= carry_width(board, item, eff_amps[i])) continue;
            load.sound = false;
            if (own) {
                load.narrow_new = true;
            } else {
                load.narrow_old = true;
                load.narrow_old_items.push_back(queue[orig]);
            }
        }
        for (const ChangeShortfall& change : short_changes(board, sub_items, sub_touching, eff_amps)) {
            load.sound = false;
            const bool own = std::any_of(change.vias.begin(), change.vias.end(), [&](std::size_t index) { return fresh.count(queue[comp[index]]) != 0; });
            if (own) {
                load.narrow_new = true;
                load.amps = std::max(load.amps, change.amps);
            } else {
                load.narrow_old = true;
                for (const std::size_t index : change.vias) load.narrow_old_items.push_back(queue[comp[index]]);
            }
        }
    }
    return load;
}

bool drilled(const Item& item) { return item.kind != ItemKind::keepout && (item.drill > 0 || item.first != item.last); }

bool has_same_via(const World& world, const Item& drilled) {
    if (drilled.kind != ItemKind::via) return false;
    for (const std::size_t id : world.meeting(drilled)) {
        const Item& other = world.item(id);
        if (other.kind == ItemKind::via && other.net == drilled.net && other.first <= drilled.first && other.last >= drilled.last && other.shape.core[0] == drilled.shape.core[0]) return true;
    }
    return false;
}

bool via_vip_inset_ok(const World& world, const Item& drilled, Nm min_inset) {
    if (drilled.kind != ItemKind::via || drilled.net == no_net || min_inset <= 0) return true;
    bool ok = true;
    world.each_meeting(drilled, [&](std::size_t id) {
        const Item& other = world.item(id);
        if (other.kind != ItemKind::pad || other.net != drilled.net || other.first != other.last) return true;
        if (other.first < drilled.first || other.first > drilled.last) return true;
        if (!touching(disc(drilled.shape.core[0], 0), other.shape)) return true;
        if (!contains_disc(other.shape, drilled.shape.core[0], drilled.shape.radius + min_inset)) {
            ok = false;
            return false;
        }
        return true;
    });
    if (!ok) return false;
    for (const CustomPadPart& part : world.board().custom_pad_parts) {
        if (part.net != drilled.net || part.layer < drilled.first || part.layer > drilled.last) continue;
        if (!touching(disc(drilled.shape.core[0], 0), part.shape)) continue;
        const Item& parent = world.item(part.pad_id);
        if (!contains_disc(parent.shape, drilled.shape.core[0], drilled.shape.radius + min_inset) &&
            !contains_disc(part.shape, drilled.shape.core[0], drilled.shape.radius + min_inset))
            return false;
    }
    return true;
}

bool commit(World& world, const Path& path, std::vector<std::size_t>& added, Refusal& refusal) {
    const std::size_t mark = world.mark();
    std::vector<Point> drills;
    std::vector<Item> new_vias;
    for (const Item& item : path.items) {
        if (has_same_via(world, item)) continue;
        if (drilled(item)) {
            const bool dup = std::any_of(new_vias.begin(), new_vias.end(), [&](const Item& other) {
                return other.kind == item.kind && other.net == item.net && other.first <= item.first && other.last >= item.last &&
                       other.shape.core[0] == item.shape.core[0];
            });
            if (dup) continue;
            if (!via_vip_inset_ok(world, item)) {
                world.rollback(mark);
                added.clear();
                refusal = {item.shape.core[0], drills};
                return false;
            }
            if (world.conflict(item)) {
                world.rollback(mark);
                added.clear();
                return false;
            }
            new_vias.push_back(item);
            continue;
        }
        if (world.conflict(item)) {
            world.rollback(mark);
            added.clear();
            return false;
        }
        added.push_back(world.add(item));
    }
    if (new_vias.empty()) return true;
    const Board& board = world.board();
    const auto cluster_reach_for = [&](const Item& v) -> double {
        if (v.net == no_net || static_cast<std::size_t>(v.net) >= board.nets.size()) return 0.0;
        const ViaKind& vk = board.rules.vias[board.rules.classes[board.nets[static_cast<std::size_t>(v.net)].net_class].via];
        return via_cluster_span_mult.value * static_cast<double>(vk.pad + board.rules.hole_spacing);
    };
    std::vector<char> grouped(new_vias.size(), 0);
    for (std::size_t seed = 0; seed < new_vias.size(); ++seed) {
        if (grouped[seed]) continue;
        grouped[seed] = 1;
        std::vector<Item> cluster{new_vias[seed]};
        const double reach = cluster_reach_for(new_vias[seed]);
        for (std::size_t head = 0; head < cluster.size(); ++head) {
            const Point center = cluster[head].shape.core[0];
            for (std::size_t cand = 0; cand < new_vias.size(); ++cand) {
                if (grouped[cand]) continue;
                const double cand_reach = std::max(reach, cluster_reach_for(new_vias[cand]));
                if (length_of(center, new_vias[cand].shape.core[0]) <= cand_reach) {
                    grouped[cand] = 1;
                    cluster.push_back(new_vias[cand]);
                }
            }
        }
        for (const Item& v : cluster) {
            if (!world.via_connects_plane(v)) {
                world.rollback(mark);
                added.clear();
                refusal = {v.shape.core[0], drills};
                return false;
            }
        }
        const bool fast_ok = cluster.size() == 1 ? world.pours_admit(cluster.front()) : world.pours_admit_group(cluster);
        for (const Item& v : cluster) {
            if (world.conflict(v)) {
                world.rollback(mark);
                added.clear();
                return false;
            }
            drills.push_back(v.shape.core[0]);
            added.push_back(world.add(v));
        }
        if (!fast_ok && !world.pours_hold_added(cluster)) {
            world.rollback(mark);
            added.clear();
            refusal = {cluster.front().shape.core[0], drills};
            return false;
        }
    }
    return true;
}

void note_walls(const World& world, const std::vector<std::size_t>& blockers, std::size_t fixed, int self, Point about, std::map<int, double>& nearest, std::vector<std::size_t>& seen) {
    for (const std::size_t id : blockers) {
        if (id < fixed || !world.present(id) || world.item(id).net == self) continue;
        seen.push_back(id);
        const Item& item = world.item(id);
        double away = length_of(item.shape.core[0], about);
        for (std::size_t corner = 1; corner < item.shape.count; ++corner) away = std::min(away, length_of(item.shape.core[corner], about));
        const auto found = nearest.find(item.net);
        if (found == nearest.end() || away < found->second) nearest[item.net] = away;
    }
}

bool lay_jointly(World& world, SearchSetup& setup, const std::function<SearchResult(const SearchSetup&)>& find, SearchResult& found, bool searched, std::vector<std::size_t>& added,
                 const std::function<bool(const SearchResult&)>& usable, bool sound, Load* failed_load, double floor_amps, std::size_t max_spurns) {
    std::vector<Point> kept = setup.spurned, instead;
    bool refused = false;
    bool flipped_earlier = false;
    std::size_t site_spurns = 0;
    for (std::size_t tried = 1;; ++tried) {
        if (tried > 1 || !searched) found = find(setup);
        added.clear();
        std::size_t max_tries = (flipped_earlier || !instead.empty())
                                    ? static_cast<std::size_t>(constants::gang_spurn_tries.value)
                                    : static_cast<std::size_t>(constants::spurn_tries.value);
        if (max_spurns > 0) max_tries = std::min(max_tries, max_spurns);
        if (!found.path && !instead.empty() && tried < max_tries) {
            flipped_earlier = true;
            setup.spurned = kept;
            setup.spurned.insert(setup.spurned.end(), instead.begin(), instead.end());
            instead.clear();
            continue;
        }
        found.spurned = refused && !found.path;
        if (!found.path || !usable(found)) return false;
        if (found.path->items.size() == 1 && found.path->items.front().kind == ItemKind::via &&
            !via_vip_inset_ok(world, found.path->items.front())) {
            if (const std::optional<Item> snapped = vip_center_snap(
                    world, found.path->items.front(), static_cast<Nm>(vip_min_inset.value),
                    static_cast<Nm>(constants::mask_dam_gap.value))) {
                found.path->items.front() = *snapped;
            }
        }
        Refusal refusal;
        const std::size_t mark = world.mark();
        if (commit(world, *found.path, added, refusal)) {
            if (!sound) return true;
            const Load load = load_of(world, added, BranchCluster::growing, floor_amps);
            if (load.sound) return true;
            if (failed_load != nullptr) *failed_load = load;
            world.rollback(mark);
            added.clear();
            return false;
        }
        if (!refusal.site) return false;
        refused = true;
        ++site_spurns;
        const std::vector<Point>& flip_src = !refusal.earlier.empty() ? refusal.earlier : instead;
        std::size_t fail_max_tries = (flipped_earlier || !flip_src.empty())
                                         ? static_cast<std::size_t>(constants::gang_spurn_tries.value)
                                         : static_cast<std::size_t>(constants::spurn_tries.value);
        if (max_spurns > 0) fail_max_tries = std::min(fail_max_tries, max_spurns);
        if (!flipped_earlier && !flip_src.empty() &&
            site_spurns >= static_cast<std::size_t>(constants::spurn_tries.value) / 2 &&
            tried < fail_max_tries) {
            flipped_earlier = true;
            setup.spurned = kept;
            setup.spurned.insert(setup.spurned.end(), flip_src.begin(), flip_src.end());
            instead.clear();
            continue;
        }
        if (tried >= fail_max_tries) {
            found.path.reset();
            found.spurned = true;
            return false;
        }
        kept = setup.spurned;
        std::vector<Point> gang_vias;
        if (!found.path->items.empty()) {
            const Board& board = world.board();
            const int net = found.path->items.front().net;
            if (net != no_net) {
                const ViaKind& vk = board.rules.vias[board.rules.classes[board.nets[static_cast<std::size_t>(net)].net_class].via];
                const double gang_rad = 2.0 * static_cast<double>(vk.drill + board.rules.hole_spacing);
                for (const Item& item : found.path->items)
                    if (drilled(item) && length_of(item.shape.core[0], *refusal.site) <= gang_rad)
                        gang_vias.push_back(item.shape.core[0]);
            }
        }
        if (gang_vias.size() > 1) {
            double sx = 0.0, sy = 0.0;
            for (const Point& p : gang_vias) {
                sx += static_cast<double>(p.x);
                sy += static_cast<double>(p.y);
            }
            const Point centroid{static_cast<Nm>(std::llround(sx / static_cast<double>(gang_vias.size()))),
                                 static_cast<Nm>(std::llround(sy / static_cast<double>(gang_vias.size())))};
            setup.spurned.push_back(centroid);
            for (const Point& p : gang_vias) setup.spurned.push_back(p);
        } else {
            setup.spurned.push_back(*refusal.site);
        }
        instead = refusal.earlier;
    }
}

bool lay_admitted(World& world, SearchSetup& setup, const std::function<SearchResult(const SearchSetup&)>& find, SearchResult& found, std::vector<std::size_t>& added) {
    return lay_jointly(world, setup, find, found, false, added, [](const SearchResult&) { return true; }, false);
}

std::string spurned_note(bool spurned) {
    return spurned ? ", every way found changing layer more than once where the vias together would leave a pour narrower than its current needs" : "";
}

bool lay_loaded(World& world, SearchSetup setup, int net, const std::vector<std::size_t>& sources, std::vector<std::size_t> goals, bool drop, bool merge,
                std::vector<std::size_t>& added, SearchResult& found, std::size_t& opened, Load* failed_load) {
    const std::set<std::size_t> own(sources.begin(), sources.end());
    if (failed_load != nullptr) *failed_load = Load{};
    for (std::size_t attempt = 0; attempt < static_cast<std::size_t>(constants::merge_tries.value); ++attempt) {
        const std::size_t mark = world.mark();
        if (!lay_admitted(world, setup, [&](const SearchSetup& wanted) {
                SearchResult result = drop ? find_plane_drop(world, wanted, net, sources) : find_path(world, wanted, net, sources, goals);
                opened += result.opened;
                return result;
            }, found, added))
            return false;
        const Load load = load_of(world, added);
        if (load.sound) return true;
        if (failed_load != nullptr && load.narrow_old && !load.narrow_old_items.empty() &&
            (failed_load->narrow_old_items.empty() || !load.narrow_new)) {
            *failed_load = load;
        }
        world.rollback(mark);
        added.clear();
        if (merge && load.narrow_new) setup.amps = std::max(setup.amps, load.amps);
        if (!merge || load.narrow_old || !load.narrow_new) {
            const std::vector<std::size_t> cluster = load.touched.empty() ? std::vector<std::size_t>{} : copper_from(world, net, load.touched);
            for (const std::size_t id : cluster)
                if (own.count(id) == 0) setup.shun.push_back(id);
        }
        std::sort(setup.shun.begin(), setup.shun.end());
        setup.shun.erase(std::unique(setup.shun.begin(), setup.shun.end()), setup.shun.end());
        goals.erase(std::remove_if(goals.begin(), goals.end(), [&](std::size_t id) { return std::binary_search(setup.shun.begin(), setup.shun.end(), id); }), goals.end());
        if (!drop && goals.empty()) break;
    }
    found.path.reset();
    return false;
}

bool laid_sound(World& world, std::size_t mark, const std::vector<std::size_t>& added) {
    if (load_of(world, added).sound) return true;
    world.rollback(mark);
    return false;
}

std::vector<std::size_t> copper_from(const World& world, int net, std::vector<std::size_t> queue) {
    std::unordered_set<std::size_t> seen(queue.begin(), queue.end());
    for (std::size_t next = 0; next < queue.size(); ++next)
        world.each_meeting(world.item(queue[next]), [&](std::size_t id) {
            const Item& other = world.item(id);
            if (other.net != net || other.sense || !seen.insert(id).second) return;
            queue.push_back(id);
        });
    std::sort(queue.begin(), queue.end());
    return queue;
}

std::size_t total_stated_pads_on_net(const Board& board, int net) {
    std::size_t count = 0;
    for (const Item& pad : board.fixed) {
        if (pad.kind != ItemKind::pad || pad.net != net) continue;
        if (board.pin_current.find(pad.owner) != board.pin_current.end() && board.taps.count(pad.owner) == 0) ++count;
    }
    return count;
}

bool planted_in_plane(const Board& board, const Item& pad) {
    const Point centre = centre_of(pad);
    for (std::size_t layer = pad.first; layer <= pad.last; ++layer)
        if (board.rules.layers[layer].kind == LayerKind::plane && board.rules.layers[layer].net_at(centre) == pad.net) return true;
    return false;
}

PlaneClusterStatus plane_cluster_status(const World& world, int net, const std::vector<std::size_t>& seeds) {
    PlaneClusterStatus out;
    const Board& board = world.board();
    std::vector<std::size_t> clean_seeds;
    clean_seeds.reserve(seeds.size());
    for (const std::size_t id : seeds)
        if (world.present(id) && !world.item(id).sense) clean_seeds.push_back(id);
    if (!clean_seeds.empty()) {
        for (const std::size_t id : copper_from(world, net, clean_seeds)) {
            const Item& item = world.item(id);
            if (item.sense || item.net != net) continue;
            if (item.kind == ItemKind::pad) {
                out.planted = out.planted || planted_in_plane(board, item);
                const auto stated = board.pin_current.find(item.owner);
                if (stated == board.pin_current.end() || board.taps.count(item.owner) != 0) continue;
                const std::size_t n = std::max<std::size_t>(1, pads_named(board, item));
                const double share = stated->second / static_cast<double>(n);
                out.signed_amps += share;
                out.magnitude += std::abs(share);
                ++out.stated_count;
                continue;
            }
            if (item.kind == ItemKind::via && stands_in_own_plane(board, item)) {
                ++out.plane_vias;
                out.min_drill = out.min_drill == 0 ? item.drill : std::min(out.min_drill, item.drill);
            }
        }
    }
    if (out.min_drill == 0 && net != no_net && static_cast<std::size_t>(net) < board.nets.size())
        out.min_drill = board.rules.vias[board.rules.classes[board.nets[static_cast<std::size_t>(net)].net_class].via].drill;
    return out;
}

bool plane_cluster_sound(const World& world, int net, const std::vector<std::size_t>& seeds, std::size_t total_stated_on_net) {
    const Board& board = world.board();
    if (std::none_of(board.rules.layers.begin(), board.rules.layers.end(), [&](const Layer& layer) { return layer.carries(net); }))
        return true;
    const PlaneClusterStatus st = plane_cluster_status(world, net, seeds);
    return st.stated_count == 0 || st.planted || st.stated_count == total_stated_on_net || st.plane_vias >= st.needed();
}

std::vector<std::size_t> standalone_plane_vias(const World& world, int net, const std::unordered_set<std::size_t>& skip) {
    const Board& board = world.board();
    std::vector<std::size_t> out;
    for (std::size_t id = board.fixed.size(); id < world.size(); ++id) {
        if (skip.count(id) != 0 || !world.present(id)) continue;
        const Item& it = world.item(id);
        if (it.kind == ItemKind::via && it.net == net && stands_in_own_plane(board, it)) out.push_back(id);
    }
    return out;
}

void trim_local_lean_tree(const World& world, Point origin, std::vector<std::size_t>& tree) {
    std::vector<std::size_t> present;
    present.reserve(tree.size());
    std::unordered_set<std::size_t> seen;
    seen.reserve(tree.size());
    for (const std::size_t id : tree) {
        if (world.present(id) && seen.insert(id).second) present.push_back(id);
    }
    const std::size_t max_targets = static_cast<std::size_t>(constants::plane_lean_max_targets.value);
    if (present.size() <= max_targets) {
        tree = std::move(present);
        return;
    }
    const double local_reach = constants::plane_lean_local_reach.value;
    const std::size_t min_targets = std::min(static_cast<std::size_t>(constants::plane_lean_min_targets.value), present.size());
    std::vector<std::pair<double, std::size_t>> scored;
    scored.reserve(present.size());
    for (const std::size_t id : present) {
        scored.emplace_back(length_of(origin, centre_of(world.item(id))), id);
    }
    const auto mid = std::partition(scored.begin(), scored.end(), [&](const auto& entry) {
        return entry.first <= local_reach;
    });
    const std::size_t in_reach = static_cast<std::size_t>(mid - scored.begin());
    const std::size_t keep = std::clamp(in_reach, min_targets, max_targets);
    if (in_reach != keep) {
        std::nth_element(scored.begin(), scored.begin() + static_cast<std::ptrdiff_t>(keep), scored.end());
    }
    scored.resize(keep);
    std::sort(scored.begin(), scored.end());
    tree.clear();
    tree.reserve(scored.size());
    for (const auto& entry : scored) tree.push_back(entry.second);
}

Box bound_of(const std::vector<Item>& items) {
    Box box = items.front().shape.bound();
    for (const Item& item : items) box = layout::united(box, item.shape.bound());
    return box;
}

Keeper::Keeper(const World& world, const std::vector<State>& states, const SearchSetup& setup) : states_(states), search_(setup) {
    const Board& board = world.board();
    search_.narrowest = true;
    search_.lanes.clear();
    search_.guide = nullptr;
    search_.tolls = nullptr;
    search_.shun.clear();
    search_.crosstalk = false;
    for (std::size_t index = 0; index < states.size(); ++index) {
        const Job& job = states[index].job;
        if (states[index].coupled) continue;
        for (std::size_t terminal = 0; terminal < job.terminals.size(); ++terminal) {
            if (!states[index].held.empty() && states[index].held[terminal]) continue;
            const std::vector<std::size_t>& items = job.terminals[terminal].items;
            Keep keep{index, terminal, {}, {}, board.fixed[items.front()].shape.bound(), false, {}, {}};
            std::string tapped;
            for (const std::size_t id : items) {
                keep.box = layout::united(keep.box, board.fixed[id].shape.bound());
                const auto tap = board.taps.find(board.fixed[id].owner);
                if (tap == board.taps.end()) continue;
                tapped = tap->second;
                keep.sense = board.fixed[id].owner;
            }
            for (std::size_t other = 0; other < board.fixed.size(); ++other) {
                const Item& item = board.fixed[other];
                if (item.kind != ItemKind::pad || item.net != job.net || std::find(items.begin(), items.end(), other) != items.end()) continue;
                if (tapped.empty() || item.owner == tapped) keep.goals.push_back(other);
            }
            if (keep.goals.empty() && !job.plane) continue;
            keeps_.push_back(std::move(keep));
        }
    }
}

std::vector<std::size_t> Keeper::lay(World& world, const std::function<std::vector<std::size_t>()>& laying) {
    std::vector<std::size_t> holds, added;
    for (;;) {
        const std::size_t mark = world.mark();
        added = laying();
        if (added.empty()) break;
        const std::vector<std::size_t> shut = shut_by(world, added);
        if (shut.empty()) break;
        const Board& board = world.board();
        std::set<std::string> against;
        for (const std::size_t id : added) against.insert(world.item(id).net == no_net ? std::string("no net") : board.nets[static_cast<std::size_t>(world.item(id).net)].name);
        world.rollback(mark);
        added.clear();
        for (const std::size_t index : shut) {
            Keep& keep = keeps_[index];
            const SearchResult was = way_of(world, keep, true);
            keep.witness.clear();
            if (!was.path || was.path->items.empty()) continue;
            keep.witness = near_of(keep, was.path->items);
            if (!keep.witness.empty()) keep.reach = bound_of(keep.witness);
            for (const Item& item : was.path->items) holds.push_back(world.add(item));
            ++held;
            const State& state = states_[keep.state];
            std::string note = board.fixed[state.job.terminals[keep.terminal].items.front()].owner + " on " + board.nets[static_cast<std::size_t>(state.job.net)].name + ", against copper of";
            for (const std::string& name : against) note += " " + name;
            notes.push_back(note);
        }
    }
    for (const std::size_t id : holds) world.remove(id);
    return added;
}

void Keeper::invalidate(std::size_t state, std::size_t terminal) {
    for (Keep& keep : keeps_)
        if (keep.state == state && keep.terminal == terminal) {
            keep.probed = false;
            keep.witness.clear();
        }
}

bool Keeper::live(const Keep& keep) const {
    const State& state = states_[keep.state];
    if (state.coupled) return false;
    return !state.job.plane || state.done.empty() || state.done[keep.terminal] == 0;
}

std::vector<Item> Keeper::near_of(const Keep& keep, const std::vector<Item>& path) {
    const Box close = layout::grown(keep.box, static_cast<Nm>(constants::keep_reach.value));
    std::vector<Item> kept;
    for (const Item& item : path)
        if (layout::overlaps(item.shape.bound(), close)) kept.push_back(item);
    return kept;
}

SearchResult Keeper::way_of(const World& world, const Keep& keep, bool wide) {
    const State& state = states_[keep.state];
    std::vector<std::size_t> items = state.job.terminals[keep.terminal].items;
    if (keep.terminal < state.stubs.size()) items.insert(items.end(), state.stubs[keep.terminal].begin(), state.stubs[keep.terminal].end());
    SearchSetup search = search_;
    if (!keep.sense.empty()) {
        search.off_plane = true;
        search.sense = keep.sense;
    }
    const bool drop = state.job.plane && keep.sense.empty();
    double nearest = std::numeric_limits<double>::max();
    for (const std::size_t goal : keep.goals)
        for (const std::size_t id : items) nearest = std::min(nearest, length_of(centre_of(world.item(id)), centre_of(world.item(goal))));
    const std::size_t most = keep.goals.empty() || !keep.sense.empty() || state.job.plane
                                 ? search_.budget
                                 : std::max(static_cast<std::size_t>(constants::budget_floor.value), static_cast<std::size_t>(static_cast<double>(search_.budget) * nearest / constants::budget_span.value));
    const std::size_t ceiling = wide ? std::max(most, search_.budget) : most;
    bool drop_done = false;
    bool drop_exhausted = false;
    std::size_t last_drop_budget = 0;
    for (std::size_t budget = static_cast<std::size_t>(constants::probe_budget.value);; budget *= static_cast<std::size_t>(constants::probe_growth.value)) {
        search.budget = std::min(budget, ceiling);
        if (drop) {
            const std::size_t drop_budget = std::max(search.budget, static_cast<std::size_t>(constants::budget_floor.value));
            if (!drop_done && drop_budget > last_drop_budget) {
                SearchResult dropped = find_plane_drop(world, search, state.job.net, items);
                opened += dropped.opened;
                last_drop_budget = drop_budget;
                drop_exhausted = dropped.exhausted;
                if (dropped.path) return dropped;
                if (!dropped.exhausted) drop_done = true;
            }
        }
        const bool exhausted = drop_exhausted;
        SearchResult found;
        if (!keep.goals.empty()) {
            found = find_path(world, search, state.job.net, items, keep.goals);
            opened += found.opened;
            if (found.path) return found;
        }
        found.exhausted = found.exhausted || exhausted;
        if (!found.exhausted || search.budget == ceiling) return found;
    }
}

std::vector<std::size_t> Keeper::shut_by(const World& world, const std::vector<std::size_t>& added) {
    std::set<int> nets;
    std::vector<Item> laid;
    for (const std::size_t id : added) {
        nets.insert(world.item(id).net);
        laid.push_back(world.item(id));
    }
    const Box around = layout::grown(bound_of(laid), static_cast<Nm>(constants::keep_reach.value));
    const auto beside = [&](Box box) {
        return std::any_of(laid.begin(), laid.end(), [&](const Item& item) { return layout::overlaps(layout::grown(item.shape.bound(), static_cast<Nm>(constants::keep_reach.value)), box); });
    };
    std::vector<std::size_t> shut;
    for (std::size_t index = 0; index < keeps_.size(); ++index) {
        Keep& keep = keeps_[index];
        if (nets.count(states_[keep.state].job.net) != 0 || !live(keep)) continue;
        if (keep.probed) {
            if (keep.witness.empty() || !layout::overlaps(keep.reach, around)) continue;
            if (std::none_of(keep.witness.begin(), keep.witness.end(), [&](const Item& item) { return world.conflict(item).has_value() || (item.kind == ItemKind::via && !world.pierces_safely(item)); })) continue;
        } else if (!layout::overlaps(keep.box, around) || !beside(keep.box)) {
            continue;
        }
        keep.probed = true;
        const SearchResult now = way_of(world, keep);
        if (now.path) {
            keep.witness = near_of(keep, now.path->items);
            if (!keep.witness.empty()) keep.reach = bound_of(keep.witness);
            continue;
        }
        if (now.exhausted) {
            keep.witness.clear();
            ++keep.exhausted_probes;
            if (keep.exhausted_probes < 2) keep.probed = false;
            continue;
        }
        shut.push_back(index);
    }
    return shut;
}

bool try_compact_busbar_around(World& world, int net, const SearchSetup& drop, double amps, Point focus_pt,
                               const std::vector<std::size_t>& cluster_ids, std::size_t preferred_layer,
                               Nm radius_mult, std::vector<std::size_t>& out_added, double& out_len,
                               std::vector<Point>& spurned) {
    const Board& board = world.board();
    const Net& net_entry = board.nets[static_cast<std::size_t>(net)];
    const NetClass& entry = board.rules.classes[net_entry.net_class];
    std::vector<Point> anchors;
    for (const std::size_t id : cluster_ids) {
        if (!world.present(id)) continue;
        const Item& it = world.item(id);
        if (it.kind == ItemKind::via && stands_in_own_plane(board, it)) anchors.push_back(it.shape.core[0]);
    }
    if (anchors.empty()) return false;
    const ViaKind& vk = board.rules.vias[entry.via];
    const Nm pitch_margin = static_cast<Nm>(constants::power_busbar_pitch_margin.value);
    const Nm via_pitch = std::max(vk.drill + board.rules.hole_spacing, vk.pad) + pitch_margin;
    const double h = constants::half_turn.value;
    const std::array dirs{std::make_pair(1.0, 0.0), std::make_pair(-1.0, 0.0), std::make_pair(0.0, 1.0), std::make_pair(0.0, -1.0),
                          std::make_pair(h, h), std::make_pair(h, -h), std::make_pair(-h, h), std::make_pair(-h, -h)};
    const Nm dam = static_cast<Nm>(constants::mask_dam_gap.value);
    const Nm vip_inset = drop.strict_dam ? static_cast<Nm>(constants::vip_edge_inset.value) : Nm{0};
    const Nm large_span = static_cast<Nm>(constants::large_pad_vip_span.value);
    const Nm large_inset = static_cast<Nm>(constants::large_pad_vip_inset.value);
    const auto large_pad_ok = [&](const Item& drilled) {
        if (!board.rules.pad_vias) return true;
        bool ok = true;
        world.each_meeting(drilled, [&](std::size_t id) {
            const Item& other = world.item(id);
            if (other.kind != ItemKind::pad || other.net != net || other.first != other.last) return true;
            if (other.first < drilled.first || other.first > drilled.last) return true;
            const Box b = other.shape.bound();
            if (b.x1 - b.x0 < large_span || b.y1 - b.y0 < large_span) return true;
            if (!touching(drilled.shape, other.shape)) return true;
            if (!contains_disc(other.shape, drilled.shape.core[0], drilled.shape.radius + large_inset)) {
                ok = false;
                return false;
            }
            return true;
        });
        return ok;
    };
    for (const Point& v0 : anchors) {
        std::vector<std::size_t> layers;
        for (const std::size_t id : cluster_ids) {
            if (!world.present(id)) continue;
            const Item& it = world.item(id);
            if (it.kind == ItemKind::track && it.shape.count >= 2 &&
                board.rules.layers[it.first].kind == LayerKind::signal && board.routable(net, it.first) &&
                (it.shape.core[0] == v0 || it.shape.core[1] == v0)) {
                if (std::find(layers.begin(), layers.end(), it.first) == layers.end()) layers.push_back(it.first);
            }
        }
        if (preferred_layer < board.rules.layers.size() && board.rules.layers[preferred_layer].kind == LayerKind::signal &&
            board.routable(net, preferred_layer) && std::find(layers.begin(), layers.end(), preferred_layer) == layers.end()) {
            layers.push_back(preferred_layer);
        }
        if (layers.empty()) {
            for (const std::size_t fl : {std::size_t{0}, board.rules.layers.size() - 1}) {
                if (fl < board.rules.layers.size() && board.rules.layers[fl].kind == LayerKind::signal && board.routable(net, fl) &&
                    std::find(layers.begin(), layers.end(), fl) == layers.end()) {
                    layers.push_back(fl);
                }
            }
        }
        std::vector<Point> sites;
        for (Nm mult = 1; mult <= radius_mult; ++mult) {
            const Nm step_pitch = mult * via_pitch;
            for (const auto& [dx, dy] : dirs) {
                sites.push_back({v0.x + static_cast<Nm>(std::llround(dx * static_cast<double>(step_pitch))),
                                 v0.y + static_cast<Nm>(std::llround(dy * static_cast<double>(step_pitch)))});
            }
        }
        std::stable_sort(sites.begin(), sites.end(), [&](Point a, Point b) { return length_of(a, focus_pt) < length_of(b, focus_pt); });
        for (const std::size_t face_layer : layers) {
            const Nm full_w = std::max({entry.track, net_entry.min_track, drop.min_track,
                                        amps > 0 ? width_for(amps, board.rules.layers[face_layer].copper, face_layer > 0 && face_layer + 1 < board.rules.layers.size()) : Nm{0}});
            const Nm bus_half = (full_w + 1) / 2;
            for (const bool enforce_large_inset : {true, false}) {
                for (const Point& v1 : sites) {
                    const Item cand = via(board, net, v1);
                    if (!within(cand.shape, board.outline, board.rules.edge_clearance) || has_same_via(world, cand) || world.conflict(cand) ||
                        !world.pierces_safely(cand) || !world.pours_admit(cand) || !world.has_pad_mask_dam(cand, dam, vip_inset) ||
                        !via_vip_inset_ok(world, cand))
                        continue;
                    if (enforce_large_inset && !large_pad_ok(cand)) continue;
                    bool lands = false;
                    for (std::size_t layer = cand.first; layer <= cand.last; ++layer) {
                        const Layer& on = board.rules.layers[layer];
                        if (on.kind == LayerKind::plane && on.carries(net) &&
                            on.holds(net, v1, cand.shape.radius, world.plane(layer)) && world.lands_on_main_plane(layer, cand)) {
                            lands = true;
                            break;
                        }
                    }
                    if (!lands) continue;
                    const Item bus{ItemKind::track, net, face_layer, face_layer, capsule(v0, v1, bus_half), 0, {}, 0};
                    if (!within(bus.shape, board.outline, board.rules.edge_clearance) || world.conflict(bus) || track_crosses_split(board, bus)) continue;
                    const std::size_t bus_mark = world.mark();
                    const std::size_t bus_id = world.add(bus);
                    if (world.conflict(cand) || !world.pours_admit(cand)) {
                        world.rollback(bus_mark);
                        continue;
                    }
                    const std::size_t via_id = world.add(cand);
                    if (!laid_sound(world, bus_mark, {bus_id, via_id})) continue;
                    out_added.push_back(bus_id);
                    out_added.push_back(via_id);
                    out_len += length_of(v0, v1);
                    spurned.push_back(v1);
                    return true;
                }
            }
        }
    }
    return false;
}

Nm stub_floor_width(const Board& board, const NetClass& entry) {
    return std::max(board.rules.least_track, std::min(entry.track, static_cast<Nm>(constants::min_stub_floor.value)));
}

Nm stub_floor_of(const Board& board, int net) {
    if (net == no_net) return board.rules.least_track;
    return stub_floor_width(board, board.rules.classes[board.nets[static_cast<std::size_t>(net)].net_class]);
}

bool track_crosses_split(const Board& board, const Item& item) {
    if (item.kind != ItemKind::track || item.shape.count < 2 || item.net == no_net || !board.nets[static_cast<std::size_t>(item.net)].bound) return false;
    const Point from = item.shape.core[0], to = item.shape.core[1];
    const std::int64_t steps = std::max<std::int64_t>(1, static_cast<std::int64_t>(length_of(from, to) / constants::split_probe.value) + 1);
    int before = board.ground_under(item.first, from);
    for (std::int64_t step = 1; step <= steps; ++step) {
        const Point at{from.x + (to.x - from.x) * step / steps, from.y + (to.y - from.y) * step / steps};
        const int here = board.ground_under(item.first, at);
        if (before > 0 && here == 0 ? !board.gap_holds(item.first, at, item.net) : before > 0 ? here != before : before < 0 && here < 0) return true;
        before = here;
    }
    return false;
}

bool sense_reaches_tap(const World& world, int net, const std::vector<std::size_t>& pin_items, const std::vector<std::size_t>& tap_items, const std::string& owner) {
    if (pin_items.empty() || tap_items.empty()) return false;
    const std::set<std::size_t> tap_set(tap_items.begin(), tap_items.end());
    const std::set<std::size_t> pin_set(pin_items.begin(), pin_items.end());
    std::vector<std::size_t> queue = pin_items;
    std::set<std::size_t> seen(pin_items.begin(), pin_items.end());
    for (std::size_t next = 0; next < queue.size(); ++next) {
        for (const std::size_t id : world.meeting(world.item(queue[next]))) {
            const Item& other = world.item(id);
            if (other.net != net || !seen.insert(id).second) continue;
            if (tap_set.count(id) != 0) return true;
            if (pin_set.count(id) != 0 || (other.sense && other.owner == owner)) queue.push_back(id);
        }
    }
    return false;
}

__int128 cross128(Point a, Point b, Point c) {
    return (static_cast<__int128>(b.x) - a.x) * (static_cast<__int128>(c.y) - a.y) -
           (static_cast<__int128>(b.y) - a.y) * (static_cast<__int128>(c.x) - a.x);
}

__int128 dot128(Point a, Point b, Point c, Point d) {
    return (static_cast<__int128>(b.x) - a.x) * (static_cast<__int128>(d.x) - c.x) +
           (static_cast<__int128>(b.y) - a.y) * (static_cast<__int128>(d.y) - c.y);
}

double segment_distance(Point p, Point a, Point b) {
    const double dx = static_cast<double>(b.x - a.x), dy = static_cast<double>(b.y - a.y);
    const double len2 = dx * dx + dy * dy;
    if (len2 <= 0) return length_of(p, a);
    const double t = std::clamp((static_cast<double>(p.x - a.x) * dx + static_cast<double>(p.y - a.y) * dy) / len2, 0.0, 1.0);
    const double qx = static_cast<double>(a.x) + t * dx, qy = static_cast<double>(a.y) + t * dy;
    return std::hypot(static_cast<double>(p.x) - qx, static_cast<double>(p.y) - qy);
}

bool is_octilinear(Point a, Point b) {
    const Nm dx = std::abs(b.x - a.x), dy = std::abs(b.y - a.y);
    return dx == 0 || dy == 0 || dx == dy;
}

std::vector<std::vector<Point>> octilinear_paths(Point from, Point to) {
    std::vector<std::vector<Point>> out;
    const Nm dx = to.x - from.x, dy = to.y - from.y;
    if (dx == 0 && dy == 0) return out;
    const Nm ax = std::abs(dx), ay = std::abs(dy);
    if (dx == 0 || dy == 0 || ax == ay) {
        out.push_back({from, to});
        return out;
    }
    const Nm diag = std::min(ax, ay);
    const Nm sx = dx > 0 ? Nm{1} : Nm{-1}, sy = dy > 0 ? Nm{1} : Nm{-1};
    const Point knee_diag{from.x + sx * diag, from.y + sy * diag};
    const Point knee_straight = ax > ay ? Point{from.x + sx * (ax - ay), from.y} : Point{from.x, from.y + sy * (ay - ax)};
    out.push_back({from, knee_diag, to});
    out.push_back({from, knee_straight, to});
    return out;
}

std::optional<Point> project_strict_inside(Point a, Point b, Point q) {
    const Nm ux = b.x - a.x, uy = b.y - a.y;
    if (ux == 0 && uy == 0) return std::nullopt;
    Point proj{};
    if (ux == 0) {
        proj = {a.x, q.y};
    } else if (uy == 0) {
        proj = {q.x, a.y};
    } else if (std::abs(ux) == std::abs(uy)) {
        const Nm sx = ux > 0 ? Nm{1} : Nm{-1}, sy = uy > 0 ? Nm{1} : Nm{-1};
        const Nm k = ((q.x - a.x) * sx + (q.y - a.y) * sy) / 2;
        proj = {a.x + sx * k, a.y + sy * k};
    } else {
        const double fx = static_cast<double>(ux), fy = static_cast<double>(uy);
        const double len2 = fx * fx + fy * fy;
        const double t = (static_cast<double>(q.x - a.x) * fx + static_cast<double>(q.y - a.y) * fy) / len2;
        if (t <= 0 || t >= 1) return std::nullopt;
        proj = {a.x + static_cast<Nm>(std::llround(t * fx)), a.y + static_cast<Nm>(std::llround(t * fy))};
    }
    if (proj == a || proj == b) return std::nullopt;
    if (dot128(a, b, a, proj) <= 0 || dot128(a, b, proj, b) <= 0) return std::nullopt;
    return proj;
}

Point project_along_leg(Point origin, Point dest, Point query, bool ceil_bias) {
    const Nm ux = dest.x - origin.x, uy = dest.y - origin.y;
    if (ux == 0 && uy == 0) return origin;
    Point proj{};
    if (ux == 0) {
        proj = {origin.x, query.y};
    } else if (uy == 0) {
        proj = {query.x, origin.y};
    } else if (std::abs(ux) == std::abs(uy)) {
        const Nm sx = ux > 0 ? Nm{1} : Nm{-1}, sy = uy > 0 ? Nm{1} : Nm{-1};
        const Nm s = (query.x - origin.x) * sx + (query.y - origin.y) * sy;
        const Nm k = ceil_bias ? (s + 1) / 2 : s / 2;
        proj = {origin.x + sx * k, origin.y + sy * k};
    } else {
        const double fx = static_cast<double>(ux), fy = static_cast<double>(uy);
        const double len2 = fx * fx + fy * fy;
        double t = (static_cast<double>(query.x - origin.x) * fx + static_cast<double>(query.y - origin.y) * fy) / len2;
        proj = {origin.x + static_cast<Nm>(std::llround(t * fx)), origin.y + static_cast<Nm>(std::llround(t * fy))};
        if (ceil_bias && dot128(proj, dest, proj, query) > 0) {
            t += 1.0 / std::sqrt(len2);
            proj = {origin.x + static_cast<Nm>(std::llround(t * fx)), origin.y + static_cast<Nm>(std::llround(t * fy))};
        }
    }
    if (dot128(origin, dest, origin, proj) <= 0) return origin;
    if (dot128(origin, dest, proj, dest) <= 0) return dest;
    return proj;
}

}

bool reaches_own_plane(const World& world, int net, const std::vector<std::size_t>& from) {
    const std::vector<std::size_t> reach = copper_from(world, net, from);
    return std::any_of(reach.begin(), reach.end(), [&](std::size_t id) {
        const Item& item = world.item(id);
        return item.kind == ItemKind::via ? stands_in_own_plane(world.board(), item) : on_own_plane(world.board(), item);
    });
}

std::vector<std::vector<std::size_t>> chains_of(const World& world, const std::vector<std::size_t>& group, const std::vector<std::size_t>& pads) {
    const auto meet = [&](const Item& one, const Item& other) { return one.first <= other.last && other.first <= one.last && touching(one.shape, other.shape); };
    std::vector<std::vector<std::size_t>> beside(group.size());
    for (std::size_t a = 0; a < group.size(); ++a)
        for (std::size_t b = a + 1; b < group.size(); ++b)
            if (meet(world.item(group[a]), world.item(group[b]))) {
                beside[a].push_back(b);
                beside[b].push_back(a);
            }
    std::vector<char> node(group.size(), 0), seen(group.size(), 0);
    for (std::size_t at = 0; at < group.size(); ++at)
        node[at] = beside[at].size() != 2 || std::any_of(pads.begin(), pads.end(), [&](std::size_t pad) { return meet(world.item(group[at]), world.item(pad)); }) ? 1 : 0;
    std::vector<std::vector<std::size_t>> out;
    for (std::size_t at = 0; at < group.size(); ++at) {
        if (seen[at]) continue;
        seen[at] = 1;
        if (node[at]) {
            out.push_back({group[at]});
            continue;
        }
        std::vector<std::size_t> chain{group[at]};
        std::vector<std::size_t> frontier{at};
        while (!frontier.empty()) {
            const std::size_t here = frontier.back();
            frontier.pop_back();
            for (const std::size_t next : beside[here]) {
                if (seen[next] || node[next]) continue;
                seen[next] = 1;
                chain.push_back(group[next]);
                frontier.push_back(next);
            }
        }
        out.push_back(std::move(chain));
    }
    return out;
}

void verify_faults(bool verify) { faults_verified.store(verify); }

std::optional<RouteStage> parse_route_stage(const std::string& text) {
    if (text == "start") return RouteStage::start;
    if (text == "stubs") return RouteStage::stubs;
    if (text == "pairs") return RouteStage::pairs;
    if (text == "senses") return RouteStage::senses;
    if (text == "first-pass") return RouteStage::first_pass;
    if (text == "negotiate") return RouteStage::negotiate;
    if (text == "pre-cleanup") return RouteStage::pre_cleanup;
    if (text == "complete") return RouteStage::complete;
    return std::nullopt;
}

std::string route_stage_name(RouteStage stage) {
    switch (stage) {
    case RouteStage::start: return "start";
    case RouteStage::stubs: return "stubs";
    case RouteStage::pairs: return "pairs";
    case RouteStage::senses: return "senses";
    case RouteStage::first_pass: return "first-pass";
    case RouteStage::negotiate: return "negotiate";
    case RouteStage::pre_cleanup: return "pre-cleanup";
    case RouteStage::complete: return "complete";
    }
    return "complete";
}

std::string RunReport::timing() const {
    std::string out;
    for (const RunPart& entry : parts) out += "SETUP PART " + entry.name + ": " + std::to_string(entry.seconds) + " s, " + std::to_string(entry.opened) + " lattice points\n";
    for (const RunStage& entry : stages)
        out += "STAGE " + entry.name + ": " + std::to_string(entry.seconds) + " s, " + std::to_string(entry.gained) + " connections joined in it, " + std::to_string(entry.joined) + " joined after it\n";
    return out;
}

std::string RunReport::summary(const Board& board) const {
    std::string out = "ROUTE: " + std::to_string(stubs) + " exit stubs laid at crowded pins first, " + std::to_string(inward) + " of them turned inward to a via under the part, " + std::to_string(drilled_stubs) + " given a via at their outer end\n";
    out += "  crowded pins whose straight way out is shut by a fixed item: " + std::to_string(shut_pins.size()) + "\n";
    for (const std::string& row : shut_pins) out += "    " + row + "\n";
    if (resumed > 0 || !lifted.empty()) {
        out += "RESUMED: " + std::to_string(resumed) + " items of copper already on the board kept as the routed copper of " + std::to_string(resumed_nets) + " nets; the copper of " +
               std::to_string(lifted.size()) + " nets lifted and laid again:\n";
        for (const std::string& row : lifted) out += "    " + row + "\n";
    }
    out += std::to_string(joined) + " of " + std::to_string(links) + " connections made (" + std::to_string(first_joined) + " before any net was pulled out, " +
                      std::to_string(ripped) + " nets pulled out and routed again over " + std::to_string(passes) + " rounds); " +
                      std::to_string(static_cast<long long>(std::llround(length / 1e6))) + " mm of track, " + std::to_string(vias) + " vias; " + std::to_string(opened) +
                      " lattice points opened\n  open nets at the start of each round:";
    for (const std::size_t count : pass_failures) out += " " + std::to_string(count);
    out += "\n";
    out += "  pins between the two pads of a pair given their via before the pair was laid: " + std::to_string(guarded) + "\n";
    out += "  pins whose last way out an exit stub, a pair, its return vias or the via of a pin between its pads would have shut, that way held open while the copper was laid again elsewhere: " + std::to_string(held) + " (" + std::to_string(kept_opened) + " lattice points opened looking for the ways out, not counted above)\n";
    for (const std::string& row : held_pins) out += "    " + row + "\n";
    out += "  layer changes of coupled pairs given a return via on each side: " + std::to_string(returns) + "\n";
    if (bound_returns > 0) out += "  layer changes of single-ended bound signals stitched with return vias: " + std::to_string(bound_returns) + "\n";
    if (signal_returns > 0) out += "  layer changes of general signals stitched with return vias: " + std::to_string(signal_returns) + "\n";
    for (const std::string& bare : bare_changes) out += "    WITHOUT return vias: " + bare + "\n";
    out += global;
    out += "  differential pairs: " + std::to_string(coupled_pairs) + " of " + std::to_string(pairs) + " routed as coupled pairs, " +
           std::to_string(static_cast<long long>(std::llround(coupled_length / 1e6))) + " mm coupled and " +
           std::to_string(static_cast<long long>(std::llround(breakout_length / 1e6))) + " mm of breakout, laid in " + std::to_string(pair_rounds) + " orders\n";
    if (kelvin_pairs > 0)
        out += "  Kelvin sense pairs: " + std::to_string(kelvin_coupled) + " of " + std::to_string(kelvin_pairs) + " routed as coupled differential pairs\n";
    if (kept_pairs > 0) out += "    pairs whose two nets were joined whole on the board and are kept as they were laid: " + std::to_string(kept_pairs) + "\n";
    for (const std::string& row : loose_pairs) out += "    routed as two single tracks: " + row + "\n";
    std::vector<std::pair<double, std::string>> ranked = pair_skews;
    std::sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) { return a.first != b.first ? a.first > b.first : a.second < b.second; });
    if (!ranked.empty()) out += "  track lengths of each coupled pair, the least equal first (exit stubs counted, vias not):\n";
    for (const auto& [gap, row] : ranked) out += "    " + row + "\n";
    if (bus_groups > 0 || !bus_skews.empty()) {
        std::ostringstream bus_head;
        bus_head << std::fixed << std::setprecision(2) << "  bus length matching: " << matched_bus_groups << " of " << bus_groups
                 << " groups within tolerance, " << meander_waves << " meander waves adding "
                 << meander_length / layout::constants::nano_scale.value << " mm\n";
        out += bus_head.str();
        std::vector<std::pair<double, std::string>> ranked_buses = bus_skews;
        std::sort(ranked_buses.begin(), ranked_buses.end(), [](const auto& a, const auto& b) { return a.first != b.first ? a.first > b.first : a.second < b.second; });
        for (const auto& [gap, row] : ranked_buses) out += "    " + row + "\n";
    }
    out += "  nets made shorter or given fewer vias when routed again alone: " + std::to_string(tidied) + ", saving the equal of " +
           std::to_string(static_cast<long long>(std::llround(tidy_saved / 1e6))) + " mm\n";
    std::size_t necked = 0;
    for (const NetOutcome& outcome : nets) {
        const Nm stated = board.rules.classes[board.nets[static_cast<std::size_t>(outcome.net)].net_class].track;
        if (outcome.least_width != 0 && outcome.least_width < stated) ++necked;
    }
    out += "  nets with a neck narrower than their class width: " + std::to_string(necked) + "\n";
    for (const NetOutcome& outcome : nets)
        if (outcome.joined != outcome.links)
            out += "  " + board.nets[static_cast<std::size_t>(outcome.net)].name + ": " + std::to_string(outcome.joined) + " of " + std::to_string(outcome.links) + " (" +
                   outcome.failure + ")\n";
    return out;
}

}
