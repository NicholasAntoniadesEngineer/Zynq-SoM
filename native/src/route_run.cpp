#include "schgen/route_run.hpp"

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
namespace {

std::atomic<bool> faults_verified{false};

bool verifying_faults() { return faults_verified.load(); }

constexpr NamedConstant small_pad_gang_span{"small_pad_gang_span", 1400000, "nm", "policy",
    "pad span threshold below which a multi-via high-current terminal may escape along outer copper to open board space before transitioning layers with a multi-via bundle"};
constexpr NamedConstant small_pad_escape_reach{"small_pad_escape_reach", 6000000, "nm", "policy",
    "maximum outer-copper escape radius scanned around a small high-current pad to place an open-space multi-via layer-transition bundle"};
constexpr NamedConstant small_pad_escape_sites{"small_pad_escape_sites", 6, "sites", "policy",
    "most spaced open-space multi-via bundle sites tried around a small high-current pad when direct multi-via search is blocked"};
constexpr NamedConstant caged_recovery_max_opens{"caged_recovery_max_opens", 20, "links", "policy",
    "maximum remaining open connection count eligible for the late-round targeted rip-up-first recovery pass"};
constexpr NamedConstant caged_recovery_max_blockers{"caged_recovery_max_blockers", 6, "nets", "policy",
    "maximum blocking movable nets lifted together around one caged open net during late-round rip-up-first recovery"};
constexpr NamedConstant caged_recovery_rounds{"caged_recovery_rounds", 2, "rounds", "policy",
    "maximum passes of late-round rip-up-first recovery run over remaining caged open nets while open connections strictly decrease"};
constexpr NamedConstant senses_alone_retries{"senses_alone_retries", 3, "attempts", "policy",
    "maximum reordering and fallback retries attempted when isolated sense-track routing encounters a cross-net ordering block"};
constexpr NamedConstant low_current_tap_amps{"low_current_tap_amps", 0.05, "A", "policy",
    "current threshold below which a single-pin bulk-rail tap may omit bulk trunk width and neck down to power neck floor across narrow pad gaps"};
constexpr NamedConstant micro_weld_tol{"micro_weld_tol", 25000, "nm", "policy",
    "maximum endpoint-to-vertex or endpoint-to-segment-interior offset welded directly to eliminate sub-25-um dangling micro-stubs"};
constexpr NamedConstant pad_graze_snap_tol{"pad_graze_snap_tol", 85000, "nm", "policy",
    "maximum distance outside a same-net pad edge within which an unanchored degree-1 track endpoint is snapped into the pad interior"};
constexpr NamedConstant pad_interior_inset{"pad_interior_inset", 50000, "nm", "policy",
    "target inward copper anchoring margin inside a pad boundary when a pad-grazing track endpoint cannot snap directly to pad center"};
constexpr NamedConstant vip_min_inset{"vip_min_inset", 50000, "nm", "policy",
    "minimum copper-to-pad-edge inset required whenever a via center lies inside a same-net SMD pad"};
constexpr NamedConstant long_net_budget_span{"long_net_budget_span", 40000000, "nm", "policy",
    "minimum Manhattan span above which a multi-layer non-plane open net scales its search budget during negotiation retries"};
constexpr NamedConstant long_net_budget_scale{"long_net_budget_scale", 2.0, "ratio", "policy",
    "multiplier applied to search budget during negotiation retries for long cross-board multi-layer non-plane nets"};
constexpr NamedConstant long_net_signal_layers{"long_net_signal_layers", 4, "layers", "policy",
    "minimum routable signal layer count required before a long open net receives negotiation retry budget scaling"};
constexpr NamedConstant hot_loop_bridge_min_track{"hot_loop_bridge_min_track", 250000, "nm", "policy",
    "minimum track width floor for outer-layer hot-loop decoupling capacitor bridges"};
constexpr NamedConstant surface_bridge_max_len{"surface_bridge_max_len", 12000000, "nm", "policy",
    "maximum routed copper length allowed for an outer-layer surface power cluster or hot-loop bridge"};
constexpr NamedConstant surface_bridge_detour_ratio{"surface_bridge_detour_ratio", 2.5, "ratio", "policy",
    "maximum routed-to-Euclidean detour multiplier allowed for an outer-layer surface power bridge"};
constexpr NamedConstant surface_bridge_detour_slack{"surface_bridge_detour_slack", 3000000, "nm", "policy",
    "additive length slack allowed on short outer-layer surface power bridges before rejecting detours"};
constexpr NamedConstant t_junction_max_cos{"t_junction_max_cos", 0.07, "ratio", "policy",
    "maximum cosine magnitude allowed at a track T-junction or endpoint kiss weld, accepting angles down to eighty-six degrees while preventing acute acid-trap corners"};
constexpr NamedConstant acute_hairpin_min_cos{"acute_hairpin_min_cos", 0.0872, "ratio", "policy",
    "cosine of 85 degrees for acute copper hairpin straightening"};
constexpr NamedConstant hairpin_vertex_tol{"hairpin_vertex_tol", 10, "nm", "policy",
    "endpoint snapping tolerance for detecting near-coincident degree-2 acute copper hairpin vertices"};
constexpr NamedConstant outer_surface_probe_budget{"outer_surface_probe_budget", 25000, "points", "policy",
    "bounded lattice probe budget for preferring outer copper on track-routed bulk rails before falling back to multi-layer routing"};
constexpr NamedConstant via_cluster_span_mult{"via_cluster_span_mult", 4, "ratio", "policy",
    "pad-plus-hole-spacing multiplier defining the spatial clustering radius for multi-via gang PourGuard admission in commit"};
constexpr NamedConstant small_pad_linear_gang_max{"small_pad_linear_gang_max", 4, "vias", "policy",
    "maximum gang via count for which small-pad escape also tries linear 1xN and Nx1 via-bundle shapes alongside compact grid shapes"};
constexpr NamedConstant plane_rip_max_terms{"plane_rip_max_terms", 16, "terminals", "policy",
    "maximum per-plane-net open terminal multiplier applied to rip_chain negotiation attempt cap"};
constexpr NamedConstant kiss_pullback_steps{"kiss_pullback_steps", 6, "steps", "policy",
    "number of discrete pullback distances tried when welding a kissing degree-1 stub with a two-segment knee"};
constexpr NamedConstant kiss_pullback_max_mult{"kiss_pullback_max_mult", 4.0, "ratio", "policy",
    "maximum pullback distance multiplier relative to the larger of track radius and kiss gap for a two-segment kiss weld"};
[[maybe_unused]] constexpr std::array route_run_local_registry{small_pad_gang_span, small_pad_escape_reach, small_pad_escape_sites, caged_recovery_max_opens, caged_recovery_max_blockers, caged_recovery_rounds, senses_alone_retries, low_current_tap_amps, micro_weld_tol, pad_graze_snap_tol, pad_interior_inset, vip_min_inset, long_net_budget_span, long_net_budget_scale, long_net_signal_layers, hot_loop_bridge_min_track, surface_bridge_max_len, surface_bridge_detour_ratio, surface_bridge_detour_slack, t_junction_max_cos, acute_hairpin_min_cos, hairpin_vertex_tol, outer_surface_probe_budget, via_cluster_span_mult, small_pad_linear_gang_max, plane_rip_max_terms, kiss_pullback_steps, kiss_pullback_max_mult};


struct Terminal {
    std::vector<std::size_t> items;
    Point centre;
};

struct Job {
    int net = no_net;
    bool plane = false;
    std::vector<Terminal> terminals;
    std::vector<std::size_t> planted;
    double span = 0;
    std::size_t failures = 0;
};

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

struct PairSpan {
    std::size_t near_first = 0, near_second = 0, far_first = 0, far_second = 0;
    double span = 0;
};

struct PairBridge {
    std::map<std::size_t, std::vector<std::size_t>> first_groups;
    std::map<std::size_t, std::vector<std::size_t>> second_groups;
    std::map<std::size_t, std::vector<std::size_t>> first_copper;
    std::map<std::size_t, std::vector<std::size_t>> second_copper;
    std::map<std::size_t, Point> first_exit_tip;
    std::map<std::size_t, Point> second_exit_tip;
    std::map<std::pair<std::size_t, std::size_t>, std::vector<std::pair<Point, Point>>> alt_tips;
    std::size_t first_links = 0, second_links = 0;
    double first_length = 0, second_length = 0;
    std::size_t first_vias = 0, second_vias = 0;
};

std::vector<PairSpan> pair_spans(const Board& board, const Job& one, const Job& two, const PairBridge* bridge = nullptr) {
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

struct NetBalance {
    double fed = 0.0;
    double drawn = 0.0;
    double max_feed = 0.0;
    double whole = 0.0;
    bool balanced = true;
    double load_floor = 0.0;
};

NetBalance balance_of(const Board& board, const Job& job, std::vector<double>* fed_of = nullptr,
                      std::vector<double>* drawn_of = nullptr, std::vector<double>* carried = nullptr) {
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

struct Load {
    bool sound = true, narrow_new = false, narrow_old = false;
    double amps = 0;
    std::vector<std::size_t> touched;
    std::vector<std::size_t> narrow_old_items;
};

Load load_of(const World& world, const std::vector<std::size_t>& added, BranchCluster cluster = BranchCluster::growing, double floor_amps = 0.0) {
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
        std::vector<const Item*> sub_items;
        sub_items.reserve(comp.size());
        for (const std::size_t idx : comp) sub_items.push_back(&world.item(queue[idx]));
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

struct Refusal {
    std::optional<Point> site;
    std::vector<Point> earlier;
};

bool has_same_via(const World& world, const Item& drilled) {
    if (drilled.kind != ItemKind::via) return false;
    for (const std::size_t id : world.meeting(drilled)) {
        const Item& other = world.item(id);
        if (other.kind == ItemKind::via && other.net == drilled.net && other.first <= drilled.first && other.last >= drilled.last && other.shape.core[0] == drilled.shape.core[0]) return true;
    }
    return false;
}

bool via_vip_inset_ok(const World& world, const Item& drilled, Nm min_inset = static_cast<Nm>(vip_min_inset.value)) {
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
    return ok;
}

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

struct State {
    Job job;
    std::vector<std::size_t> items;
    std::vector<char> done;
    NetOutcome outcome;
    std::vector<int> walls;
    std::size_t crossing = 0;
    std::optional<Path> through;
    std::size_t through_terminal = 0;
    std::vector<std::vector<std::size_t>> stubs;
    bool coupled = false;
    std::string tried;
    std::vector<std::vector<std::size_t>> drops;
    std::vector<char> leans;
    std::vector<std::size_t> wall_items;
    struct Laid {
        std::vector<std::size_t> items;
        double length = 0;
        std::size_t vias = 0;
        bool coupled = false;
        std::vector<std::size_t> trunk_items = {};
    };
    std::vector<Laid> paths;
    std::vector<double> amps;
    std::vector<std::vector<std::size_t>> taps;
    std::vector<std::vector<std::size_t>> sensed;
    std::vector<char> held;
    bool resumed = false;
    bool kelvin_coupled = false;
    double sensed_length = 0;
    std::size_t sensed_vias = 0;
};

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

bool laid_sound(World& world, std::size_t mark, const std::vector<std::size_t>& added);
std::vector<std::size_t> copper_from(const World& world, int net, std::vector<std::size_t> queue);
__int128 dot128(Point a, Point b, Point c, Point d);
std::vector<std::vector<Point>> octilinear_paths(Point from, Point to);

bool lay_jointly(World& world, SearchSetup& setup, const std::function<SearchResult(const SearchSetup&)>& find, SearchResult& found, bool searched, std::vector<std::size_t>& added,
                 const std::function<bool(const SearchResult&)>& usable, bool sound, Load* failed_load = nullptr, double floor_amps = 0.0, std::size_t max_spurns = 0) {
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
                std::vector<std::size_t>& added, SearchResult& found, std::size_t& opened) {
    const std::set<std::size_t> own(sources.begin(), sources.end());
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

struct PlaneClusterStatus {
    double signed_amps = 0.0;
    double magnitude = 0.0;
    std::size_t stated_count = 0;
    bool planted = false;
    std::size_t plane_vias = 0;
    Nm min_drill = 0;
    double carried() const {
        return std::abs(signed_amps) <= magnitude * static_cast<double>(stated_count) * std::numeric_limits<double>::epsilon()
                   ? 0.0
                   : std::abs(signed_amps);
    }
    std::size_t needed() const { return carried() > 0.0 ? vias_for(carried(), min_drill) : std::size_t{0}; }
};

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

struct Keep {
    std::size_t state = 0, terminal = 0;
    std::vector<std::size_t> goals;
    std::string sense;
    Box box;
    bool probed = false;
    std::vector<Item> witness;
    Box reach;
    std::size_t exhausted_probes = 0;
};

Box bound_of(const std::vector<Item>& items) {
    Box box = items.front().shape.bound();
    for (const Item& item : items) box = layout::united(box, item.shape.bound());
    return box;
}

class Keeper {
public:
    Keeper(const World& world, const std::vector<State>& states, const SearchSetup& setup) : states_(states), search_(setup) {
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

    std::vector<std::size_t> lay(World& world, const std::function<std::vector<std::size_t>()>& laying) {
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

    void invalidate(std::size_t state, std::size_t terminal) {
        for (Keep& keep : keeps_)
            if (keep.state == state && keep.terminal == terminal) {
                keep.probed = false;
                keep.witness.clear();
            }
    }

    const std::vector<Keep>& keeps() const { return keeps_; }
    std::vector<Keep>& mutable_keeps() { return keeps_; }

    std::size_t opened = 0, held = 0;
    std::vector<std::string> notes;

private:
    bool live(const Keep& keep) const {
        const State& state = states_[keep.state];
        if (state.coupled) return false;
        return !state.job.plane || state.done.empty() || state.done[keep.terminal] == 0;
    }

    static std::vector<Item> near_of(const Keep& keep, const std::vector<Item>& path) {
        const Box close = layout::grown(keep.box, static_cast<Nm>(constants::keep_reach.value));
        std::vector<Item> kept;
        for (const Item& item : path)
            if (layout::overlaps(item.shape.bound(), close)) kept.push_back(item);
        return kept;
    }

    SearchResult way_of(const World& world, const Keep& keep, bool wide = false) {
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

    std::vector<std::size_t> shut_by(const World& world, const std::vector<std::size_t>& added) {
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

    const std::vector<State>& states_;
    SearchSetup search_;
    std::vector<Keep> keeps_;
};

bool track_crosses_split(const Board& board, const Item& item);
Nm stub_floor_width(const Board& board, const NetClass& entry);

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

void route_state(World& world, const RunSetup& stated, State& state, std::size_t fixed, std::size_t& opened, bool senses_only = false, bool multi_via_only = false) {
    if (state.coupled) return;
    if (senses_only && std::all_of(state.taps.begin(), state.taps.end(), [](const std::vector<std::size_t>& tap) { return tap.empty(); })) return;
    RunSetup setup = stated;
    const Job& job = state.job;
    std::map<int, double> tally;
    std::vector<int> crossers;
    state.outcome.net = job.net;
    state.outcome.failure.clear();
    state.outcome.spent = false;
    state.wall_items.clear();
    state.through.reset();
    if (job.plane) {
        state.outcome.links = job.terminals.size();
        if (state.done.empty()) {
            state.done.assign(job.terminals.size(), 0);
            state.drops.assign(job.terminals.size(), {});
            state.leans.assign(job.terminals.size(), 0);
        }
        const auto with_stubs = [&](std::size_t terminal) {
            std::vector<std::size_t> items = job.terminals[terminal].items;
            items.insert(items.end(), state.stubs[terminal].begin(), state.stubs[terminal].end());
            return items;
        };
        const Board& board = world.board();
        const Net& net_entry = board.nets[static_cast<std::size_t>(job.net)];
        const NetClass& entry = board.rules.classes[net_entry.net_class];
        const bool is_bulk = net_entry.bulk;
        const Nm bulk_min_w = static_cast<Nm>(constants::bulk_rail_min_track.value);
        const std::size_t bulk_min_v = static_cast<std::size_t>(constants::bulk_rail_min_vias.value);
        std::map<std::string, double> part_total_amps;
        const auto part_prefix = [](const std::string& owner) -> std::string {
            const std::size_t dot = owner.find('.');
            return dot == std::string::npos ? owner : owner.substr(0, dot);
        };
        const auto terminal_owner = [&](std::size_t terminal) -> const std::string& {
            for (const std::size_t id : job.terminals[terminal].items) {
                const Item& it = world.item(id);
                if (it.kind == ItemKind::pad && !it.owner.empty()) return it.owner;
            }
            return world.item(job.terminals[terminal].items.front()).owner;
        };
        for (std::size_t t = 0; t < job.terminals.size(); ++t) {
            if (state.amps.empty() || job.terminals[t].items.empty()) continue;
            const std::string ref = part_prefix(terminal_owner(t));
            if (!ref.empty()) part_total_amps[ref] += state.amps[t];
        }
        const auto part_amps_of = [&](std::size_t terminal) -> double {
            const double own = state.amps.empty() ? 0.0 : state.amps[terminal];
            if (job.terminals[terminal].items.empty()) return own;
            const std::string ref = part_prefix(terminal_owner(terminal));
            const auto found = part_total_amps.find(ref);
            return found == part_total_amps.end() ? own : std::max(own, found->second);
        };
        const auto bulk_needs_heavy = [&](std::size_t terminal) -> bool {
            return is_bulk && part_amps_of(terminal) >= constants::power_redundant_via_amps.value;
        };
        const auto sized = [&](std::size_t terminal) {
            SearchSetup drop = setup.search;
            const double amps = state.amps.empty() ? 0 : state.amps[terminal];
            if (bulk_needs_heavy(terminal)) drop.min_track = std::max(drop.min_track, bulk_min_w);
            if (amps > 0) {
                const std::size_t layer = world.item(job.terminals[terminal].items.front()).first;
                drop.amps = amps;
                const Nm here = width_for(amps, board.rules.layers[layer].copper, layer > 0 && layer + 1 < board.rules.layers.size());
                for (std::size_t other = 0; other < board.rules.layers.size(); ++other)
                    if (other != layer && board.routable(job.net, other) &&
                        width_for(amps, board.rules.layers[other].copper, other > 0 && other + 1 < board.rules.layers.size()) > std::max(here, entry.track))
                        drop.surface = true;
            }
            return drop;
        };
        std::vector<std::size_t> tap_order;
        for (std::size_t index = 0; index < job.terminals.size(); ++index)
            if (!setup.drops_alone && !setup.defer_senses && !multi_via_only && !state.done[index] && !state.taps.empty() && !state.taps[index].empty()) tap_order.push_back(index);
        if (setup.defer_senses && !setup.drops_alone && !multi_via_only) {
            std::size_t deferred_taps = 0;
            for (std::size_t index = 0; index < job.terminals.size(); ++index)
                if (!state.done[index] && !state.taps.empty() && !state.taps[index].empty()) ++deferred_taps;
            state.outcome.links -= std::min(state.outcome.links, deferred_taps);
        }
        if (!tap_order.empty()) {
            const auto run_taps = [&](const std::vector<std::size_t>& order, std::vector<std::size_t>& missed) {
                std::size_t count = 0;
                for (const std::size_t index : order) {
                    SearchSetup own = setup.search;
                    own.off_plane = true;
                    own.sense = world.item(job.terminals[index].items.front()).owner;
                    SearchResult found;
                    std::vector<std::size_t> added;
                    if (!lay_admitted(world, own, [&](const SearchSetup& wanted) {
                            SearchResult result = find_path(world, wanted, job.net, with_stubs(index), state.taps[index]);
                            opened += result.opened;
                            return result;
                        }, found, added)) {
                        missed.push_back(index);
                        note_walls(world, found.blockers, fixed, job.net, job.terminals[index].centre, tally, state.wall_items);
                        state.outcome.spent = state.outcome.spent || found.exhausted;
                        state.outcome.failure += (state.outcome.failure.empty() ? "" : "; ") + world.item(job.terminals[index].items.front()).owner + " could not be taken on its own track to " +
                                                 world.item(state.taps[index].front()).owner + ", where it must sense" + spurned_note(found.spurned);
                        continue;
                    }
                    state.done[index] = 1;
                    ++state.outcome.joined;
                    ++count;
                    state.outcome.length += found.path->length;
                    state.outcome.vias += found.path->vias;
                    state.items.insert(state.items.end(), added.begin(), added.end());
                    state.drops[index] = added;
                }
                return count;
            };
            const std::size_t tap_mark = world.mark();
            const std::vector<char> saved_done = state.done;
            const std::vector<std::size_t> saved_items = state.items;
            const std::vector<std::vector<std::size_t>> saved_drops = state.drops;
            const NetOutcome saved_outcome = state.outcome;
            const std::vector<std::size_t> saved_walls = state.wall_items;
            std::vector<std::size_t> missed;
            const std::size_t first_count = run_taps(tap_order, missed);
            if (!missed.empty() && missed.size() < tap_order.size()) {
                std::vector<std::size_t> retry = missed;
                for (const std::size_t index : tap_order)
                    if (std::find(missed.begin(), missed.end(), index) == missed.end()) retry.push_back(index);
                const std::vector<char> best_done = state.done;
                const std::vector<std::size_t> best_items = state.items;
                const std::vector<std::vector<std::size_t>> best_drops = state.drops;
                const NetOutcome best_outcome = state.outcome;
                const std::vector<std::size_t> best_walls = state.wall_items;
                world.rollback(tap_mark);
                state.done = saved_done;
                state.items = saved_items;
                state.drops = saved_drops;
                state.outcome = saved_outcome;
                state.wall_items = saved_walls;
                std::vector<std::size_t> retry_missed;
                const std::size_t second_count = run_taps(retry, retry_missed);
                if (second_count <= first_count) {
                    world.rollback(tap_mark);
                    state.done = saved_done;
                    state.items = saved_items;
                    state.drops = saved_drops;
                    state.outcome = saved_outcome;
                    state.wall_items = saved_walls;
                    std::vector<std::size_t> dummy;
                    run_taps(tap_order, dummy);
                }
            }
        }
        std::vector<char> over_plane(job.terminals.size(), 0);
        std::vector<std::size_t> drop_order(job.terminals.size());
        std::iota(drop_order.begin(), drop_order.end(), std::size_t{0});
        for (std::size_t index = 0; index < job.terminals.size(); ++index) {
            for (const std::size_t id : job.terminals[index].items) {
                const Point c = centre_of(world.item(id));
                for (std::size_t layer = 0; layer < board.rules.layers.size(); ++layer) {
                    const Layer& on = board.rules.layers[layer];
                    if (on.kind == LayerKind::plane && on.carries(job.net) && on.net_at(c, world.plane(layer)) == job.net) {
                        over_plane[index] = 1;
                        break;
                    }
                }
                if (over_plane[index]) break;
            }
        }
        std::stable_sort(drop_order.begin(), drop_order.end(), [&](std::size_t a, std::size_t b) { return over_plane[a] > over_plane[b]; });
        const std::size_t total_stated = total_stated_pads_on_net(board, job.net);
        const auto terminal_signed_amps = [&](std::size_t terminal) -> double {
            double s = 0.0;
            for (const std::size_t id : job.terminals[terminal].items) {
                const Item& pad = world.item(id);
                if (pad.kind != ItemKind::pad || board.taps.count(pad.owner) != 0) continue;
                const auto it = board.pin_current.find(pad.owner);
                if (it == board.pin_current.end()) continue;
                const std::size_t n = std::max<std::size_t>(1, pads_named(board, pad));
                s += it->second / static_cast<double>(n);
            }
            return s;
        };
        const auto cluster_plane_vias = [&](const std::vector<std::size_t>& seeds) -> std::size_t {
            std::size_t count = 0;
            for (const std::size_t id : copper_from(world, job.net, seeds)) {
                const Item& it = world.item(id);
                if ((it.kind == ItemKind::via || (it.kind == ItemKind::pad && it.first != it.last)) && stands_in_own_plane(board, it)) ++count;
            }
            return count;
        };
        const auto build_lean_tree = [&](std::size_t index, bool* has_spare_cluster = nullptr, bool relax_bulk_vias = false, bool allow_under_via = false) {
            const double my_signed = terminal_signed_amps(index);
            const bool need_bulk_vias = bulk_needs_heavy(index);
            const bool enforce_bulk_vias = need_bulk_vias && !relax_bulk_vias;
            std::vector<std::size_t> tree = job.planted;
            bool spare = !job.planted.empty();
            std::map<std::size_t, PlaneClusterStatus> comp_cache;
            for (std::size_t other = 0; other < job.terminals.size(); ++other)
                if (other != index && state.done[other] && (state.taps.empty() || state.taps[other].empty())) {
                    const std::vector<std::size_t> reached = with_stubs(other);
                    if (!allow_under_via && (my_signed != 0.0 || enforce_bulk_vias)) {
                        const std::vector<std::size_t> comp_ids = copper_from(world, job.net, reached);
                        const std::size_t comp_key = comp_ids.empty() ? std::numeric_limits<std::size_t>::max() : comp_ids.front();
                        auto cit = comp_cache.find(comp_key);
                        if (cit == comp_cache.end()) cit = comp_cache.emplace(comp_key, plane_cluster_status(world, job.net, reached)).first;
                        const PlaneClusterStatus& comp = cit->second;
                        if (!comp.planted) {
                            const Nm drill = comp.min_drill > 0 ? comp.min_drill : board.rules.vias[entry.via].drill;
                            const double merged_carried = std::abs(my_signed + comp.signed_amps);
                            const std::size_t need_vias = std::max(merged_carried > 0.0 ? vias_for(merged_carried, drill) : std::size_t{0},
                                                                   enforce_bulk_vias ? bulk_min_v : std::size_t{0});
                            if (need_vias > comp.plane_vias) continue;
                        }
                    }
                    spare = true;
                    tree.insert(tree.end(), reached.begin(), reached.end());
                    tree.insert(tree.end(), state.drops[other].begin(), state.drops[other].end());
                }
            std::unordered_set<std::size_t> skip(tree.begin(), tree.end());
            if (!tree.empty()) {
                for (const std::size_t cid : copper_from(world, job.net, tree)) skip.insert(cid);
            }
            for (const std::size_t vid : standalone_plane_vias(world, job.net, skip)) {
                if (!allow_under_via && (my_signed != 0.0 || enforce_bulk_vias)) {
                    const PlaneClusterStatus comp = plane_cluster_status(world, job.net, {vid});
                    if (!comp.planted) {
                        const Nm drill = comp.min_drill > 0 ? comp.min_drill : board.rules.vias[entry.via].drill;
                        const double merged_carried = std::abs(my_signed + comp.signed_amps);
                        const std::size_t need_vias = std::max(merged_carried > 0.0 ? vias_for(merged_carried, drill) : std::size_t{0},
                                                               enforce_bulk_vias ? bulk_min_v : std::size_t{0});
                        if (need_vias > comp.plane_vias) continue;
                    }
                }
                spare = true;
                tree.push_back(vid);
                skip.insert(vid);
            }
            if (has_spare_cluster) *has_spare_cluster = spare;
            return tree;
        };
        const auto run_lean = [&](std::size_t index, const std::vector<std::size_t>& tree, const SearchSetup& base_lean, std::vector<std::size_t>& added, SearchResult& found, bool relax_bulk_vias = false) {
            const double my_amps = state.amps.empty() ? 0 : state.amps[index];
            const bool need_bulk_vias = bulk_needs_heavy(index);
            const bool enforce_bulk_vias = need_bulk_vias && !relax_bulk_vias;
            double nearest_d = std::numeric_limits<double>::max();
            for (const std::size_t tid : tree)
                if (world.present(tid)) nearest_d = std::min(nearest_d, length_of(job.terminals[index].centre, centre_of(world.item(tid))));
            const auto try_lean = [&](bool use_narrowest) {
                SearchSetup lean_setup = base_lean;
                if (use_narrowest) lean_setup.narrowest = true;
                if (relax_bulk_vias) lean_setup.allow_single_bulk_via = true;
                if (nearest_d < std::numeric_limits<double>::max()) {
                    const std::size_t scaled = std::max(static_cast<std::size_t>(constants::budget_floor.value),
                                                        static_cast<std::size_t>(static_cast<double>(lean_setup.budget) * nearest_d / constants::budget_span.value));
                    lean_setup.budget = std::max(lean_setup.budget, scaled);
                }
                const std::size_t lean_mark = world.mark();
                added.clear();
                if (!lay_loaded(world, lean_setup, job.net, with_stubs(index), tree, false, true, added, found, opened)) return false;
                const auto needs_more_vias = [&]() {
                    return !plane_cluster_sound(world, job.net, with_stubs(index), total_stated) ||
                           (my_amps > 0 && !world.pour_holds(job.net)) ||
                           (enforce_bulk_vias && cluster_plane_vias(with_stubs(index)) < bulk_min_v);
                };
                if (needs_more_vias()) {
                    const PlaneClusterStatus st = plane_cluster_status(world, job.net, with_stubs(index));
                    const std::size_t needed = st.needed();
                    const std::size_t holes = st.plane_vias;
                    const std::size_t tries = std::max({needed > holes ? needed - holes : std::size_t{0}, enforce_bulk_vias ? bulk_min_v : std::size_t{0}, std::size_t{2}});
                    SearchSetup extra_drop = lean_setup;
                    extra_drop.amps = std::max(extra_drop.amps, st.carried());
                    const std::size_t pad_layer = world.item(job.terminals[index].items.front()).first;
                    for (std::size_t t = 0; t < tries && needs_more_vias(); ++t) {
                        std::vector<std::size_t> seeds = with_stubs(index);
                        seeds.insert(seeds.end(), added.begin(), added.end());
                        const std::vector<std::size_t> from = copper_from(world, job.net, seeds);
                        double bus_len = 0.0;
                        if (try_compact_busbar_around(world, job.net, extra_drop, std::max(my_amps, st.carried()),
                                                      job.terminals[index].centre, from, pad_layer, Nm{1}, added, bus_len, extra_drop.spurned)) {
                            found.path->length += bus_len;
                            ++found.path->vias;
                            continue;
                        }
                        SearchResult extra_found;
                        std::vector<std::size_t> extra_added;
                        if (!lay_loaded(world, extra_drop, job.net, from, {}, true, false, extra_added, extra_found, opened)) break;
                        for (const std::size_t id : extra_added)
                            if (world.item(id).kind == ItemKind::via) extra_drop.spurned.push_back(world.item(id).shape.core[0]);
                        added.insert(added.end(), extra_added.begin(), extra_added.end());
                        found.path->length += extra_found.path->length;
                        found.path->vias += extra_found.path->vias;
                    }
                }
                if (needs_more_vias()) {
                    world.rollback(lean_mark);
                    added.clear();
                    return false;
                }
                return true;
            };
            bool leaned = try_lean(false);
            if (!leaned && !base_lean.narrowest) leaned = try_lean(true);
            return leaned;
        };
        struct DropAttempt {
            bool ok = false;
            std::size_t drilled = 0;
            double length = 0;
            std::vector<std::size_t> laid;
        };
        const auto run_drops_from = [&](const std::vector<std::size_t>& base_sources, Point focus_pt, std::size_t pad_layer, double amps,
                                        std::size_t required, std::size_t desired, const SearchSetup& base_drop, bool use_narrowest, bool record_failure) -> DropAttempt {
            SearchSetup drop = base_drop;
            if (use_narrowest) drop.narrowest = true;
            const std::size_t mark = world.mark();
            DropAttempt res;
            const auto add_drop = [&](bool note_failure) {
                std::vector<std::size_t> from = base_sources;
                from.insert(from.end(), res.laid.begin(), res.laid.end());
                SearchResult found;
                std::vector<std::size_t> added;
                if (!lay_loaded(world, drop, job.net, from, {}, true, false, added, found, opened)) {
                    if (note_failure) {
                        note_walls(world, found.blockers, fixed, job.net, focus_pt, tally, state.wall_items);
                        state.outcome.spent = state.outcome.spent || found.exhausted;
                    }
                    return false;
                }
                std::size_t fresh_vias = 0;
                for (const std::size_t id : added)
                    if (world.item(id).kind == ItemKind::via) {
                        ++fresh_vias;
                        drop.spurned.push_back(world.item(id).shape.core[0]);
                    }
                if (fresh_vias == 0) return false;
                res.laid.insert(res.laid.end(), added.begin(), added.end());
                res.length += found.path->length;
                res.drilled += fresh_vias;
                return true;
            };
            const auto try_compact_busbar = [&]() {
                if (try_compact_busbar_around(world, job.net, drop, amps, focus_pt, res.laid, pad_layer, Nm{1}, res.laid, res.length, drop.spurned)) {
                    ++res.drilled;
                    return true;
                }
                return false;
            };
            for (std::size_t count = 0; count < desired; ++count) {
                if (count == 1 && desired >= 2 && required == 1 && res.drilled == 1 && try_compact_busbar()) continue;
                if (!add_drop(record_failure && count < required)) break;
            }
            if (res.drilled < required) {
                world.rollback(mark);
                res.laid.clear();
                return res;
            }
            if (amps > 0 && !world.pour_holds(job.net)) {
                const std::size_t extra = 2 * required;
                while (res.drilled < extra && !world.pour_holds(job.net))
                    if (!add_drop(false)) break;
            }
            res.ok = true;
            return res;
        };
        const auto box_gap = [](const Box& a, const Box& b) -> double {
            const Nm gx = layout::axis_gap(a.x0, a.x1, b.x0, b.x1);
            const Nm gy = layout::axis_gap(a.y0, a.y1, b.y0, b.y1);
            return std::hypot(static_cast<double>(gx), static_cast<double>(gy));
        };
        const auto route_surface_link = [&](const std::vector<std::size_t>& src, const std::vector<std::size_t>& dst, const SearchSetup& base_s,
                                            std::vector<std::size_t>& out_ids, double& out_len) {
            const auto try_link = [&](bool narrow) {
                SearchSetup s = base_s;
                s.surface = true;
                s.off_plane = true;
                if (narrow) s.narrowest = true;
                const SearchResult found = find_path(world, s, job.net, src, dst);
                opened += found.opened;
                if (!found.path || found.path->vias > 0) return false;
                const std::size_t mark = world.mark();
                out_ids.clear();
                for (const Item& item : found.path->items) {
                    if (item.kind != ItemKind::track || !within(item.shape, board.outline, board.rules.edge_clearance) ||
                        world.conflict(item) || track_crosses_split(board, item)) {
                        world.rollback(mark);
                        out_ids.clear();
                        return false;
                    }
                    out_ids.push_back(world.add(item));
                }
                if (out_ids.empty()) {
                    world.rollback(mark);
                    return false;
                }
                out_len = found.path->length;
                return true;
            };
            return try_link(false) || (!base_s.narrowest && try_link(true));
        };
        const auto try_direct_link_items = [&](const std::vector<std::size_t>& u_items, const std::vector<std::size_t>& v_items,
                                               std::size_t face, const SearchSetup& base_s, std::vector<std::size_t>& out_ids,
                                               double& out_len, bool clamp_v = false, Nm min_width_floor = 0) {
            Point pt_u{};
            Point pt_v{};
            const Item* best_up = nullptr;
            const Item* best_vp = nullptr;
            double best_pair = std::numeric_limits<double>::max();
            double best_v_area = 0.0;
            double best_u_area = 0.0;
            double best_dist = std::numeric_limits<double>::max();
            bool found_pair = false;
            for (const std::size_t uid : u_items) {
                const Item& up = world.item(uid);
                if (up.first > face || face > up.last) continue;
                const Point cu = centre_of(up);
                const Box bu = up.shape.bound();
                const double area_u = static_cast<double>(bu.x1 - bu.x0) * static_cast<double>(bu.y1 - bu.y0);
                for (const std::size_t vid : v_items) {
                    const Item& vp = world.item(vid);
                    if (vp.first > face || face > vp.last) continue;
                    const Point cv = centre_of(vp);
                    const Box bv = vp.shape.bound();
                    const double area_v = static_cast<double>(bv.x1 - bv.x0) * static_cast<double>(bv.y1 - bv.y0);
                    const double d = length_of(cu, cv);
                    const double g = clamp_v ? box_gap(bu, bv) : d;
                    const bool better = !found_pair || g < best_pair ||
                                        (g == best_pair && (area_v > best_v_area ||
                                                            (area_v == best_v_area && (area_u > best_u_area ||
                                                                                       (area_u == best_u_area && d < best_dist)))));
                    if (better) {
                        best_pair = g;
                        best_v_area = area_v;
                        best_u_area = area_u;
                        best_dist = d;
                        pt_u = cu;
                        pt_v = cv;
                        best_up = &up;
                        best_vp = &vp;
                        found_pair = true;
                    }
                }
            }
            if (!found_pair || (!clamp_v && pt_u == pt_v)) return false;
            const auto pad_min_dim = [&](const std::vector<std::size_t>& items, const Item* fallback) -> Nm {
                Nm best = 0;
                for (const std::size_t id : items) {
                    const Item& it = world.item(id);
                    if (it.kind != ItemKind::pad || it.first > face || face > it.last) continue;
                    const Box b = it.shape.bound();
                    const Nm d = std::min(b.x1 - b.x0, b.y1 - b.y0);
                    best = best == 0 ? d : std::max(best, d);
                }
                if (best == 0 && fallback != nullptr) {
                    const Box b = fallback->shape.bound();
                    best = std::min(b.x1 - b.x0, b.y1 - b.y0);
                }
                return best;
            };
            const Nm u_pad_w = pad_min_dim(u_items, best_up);
            const Nm v_pad_w = pad_min_dim(v_items, best_vp);
            const Nm min_pad_w = (u_pad_w > 0 && v_pad_w > 0) ? std::min(u_pad_w, v_pad_w) : std::max(u_pad_w, v_pad_w);
            const bool inner = face > 0 && face + 1 < board.rules.layers.size();
            const Nm carry_w = base_s.amps > 0 ? width_for(base_s.amps, board.rules.layers[face].copper, inner) : Nm{0};
            const Nm full_w = std::max({entry.track, net_entry.min_track, base_s.min_track, carry_w});
            const Nm base_w = std::max({board.rules.least_track, entry.track, net_entry.min_track});
            const Nm neck_w = std::max({board.rules.least_track, net_entry.min_track, stub_floor_width(board, entry)});
            const Nm pad_fit_w = min_pad_w > 0 ? std::clamp(min_pad_w, std::min(neck_w, base_w), std::max(neck_w, base_w)) : base_w;
            std::vector<Nm> widths{full_w};
            if (!base_s.narrowest && base_w < full_w) widths.push_back(base_w);
            if (pad_fit_w < widths.back() && pad_fit_w > neck_w) widths.push_back(pad_fit_w);
            if (neck_w < widths.back()) widths.push_back(neck_w);
            if (min_width_floor > 0) {
                widths.erase(std::remove_if(widths.begin(), widths.end(), [&](Nm w) { return w < min_width_floor; }), widths.end());
            }
            const auto no_acute_at_pt = [&](Point vertex, Point next_pt) {
                if (vertex == next_pt) return true;
                const Item probe{ItemKind::track, job.net, face, face, disc(vertex, 0), 0, {}, 0};
                for (const std::size_t oid : world.meeting(probe)) {
                    const Item& o = world.item(oid);
                    if (o.kind != ItemKind::track || o.net != job.net || o.first != face || o.sense || o.shape.count < 2) continue;
                    if (o.owner == planned_drop && best_vp != nullptr && touching(disc(vertex, 0), best_vp->shape)) continue;
                    const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
                    if (q0 == q1) continue;
                    if (q0 == vertex || q1 == vertex) {
                        const Point q_other = q0 == vertex ? q1 : q0;
                        if (dot128(vertex, next_pt, vertex, q_other) > 0) return false;
                    }
                }
                return true;
            };
            const auto clean_interior = [&](const Item& seg, Point p0, Point p1) {
                for (const std::size_t oid : world.meeting(seg)) {
                    const Item& o = world.item(oid);
                    if (o.kind != ItemKind::track || o.net != job.net || o.first != face || o.sense || o.shape.count < 2) continue;
                    if (o.owner == planned_drop) continue;
                    if (best_vp != nullptr && touching(disc(p1, 0), best_vp->shape) && touching(o.shape, best_vp->shape)) continue;
                    const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
                    if (q0 != p0 && q1 != p0 && q0 != p1 && q1 != p1) return false;
                }
                return true;
            };
            for (const Nm w : widths) {
                const Nm rad = (w + 1) / 2;
                const Point anchor_u = pt_u;
                Point anchor_v = pt_v;
                if (clamp_v && best_vp != nullptr) {
                    const Box b = best_vp->shape.bound();
                    anchor_v = {b.x1 - b.x0 > 2 * rad ? std::clamp(anchor_u.x, b.x0 + rad, b.x1 - rad) : (b.x0 + b.x1) / 2,
                                b.y1 - b.y0 > 2 * rad ? std::clamp(anchor_u.y, b.y0 + rad, b.y1 - rad) : (b.y0 + b.y1) / 2};
                }
                if (anchor_u == anchor_v) continue;
                const std::vector<std::vector<Point>> paths = octilinear_paths(anchor_u, anchor_v);
                if (paths.empty()) continue;
                for (const std::vector<Point>& pts : paths) {
                    bool acute_ok = true;
                    for (std::size_t k = 0; k + 1 < pts.size() && acute_ok; ++k) {
                        if (!no_acute_at_pt(pts[k], pts[k + 1]) || !no_acute_at_pt(pts[k + 1], pts[k])) acute_ok = false;
                    }
                    if (!acute_ok) continue;
                    const std::size_t mark = world.mark();
                    out_ids.clear();
                    double len = 0;
                    bool ok = true;
                    for (std::size_t k = 0; k + 1 < pts.size(); ++k) {
                        if (pts[k] == pts[k + 1]) continue;
                        const Item seg{ItemKind::track, job.net, face, face, capsule(pts[k], pts[k + 1], rad), 0, {}, 0};
                        if (!within(seg.shape, board.outline, board.rules.edge_clearance) || world.conflict(seg) ||
                            track_crosses_split(board, seg) || !clean_interior(seg, pts[k], pts[k + 1])) {
                            ok = false;
                            break;
                        }
                        out_ids.push_back(world.add(seg));
                        len += length_of(pts[k], pts[k + 1]);
                    }
                    if (ok && !out_ids.empty()) {
                        out_len = len;
                        return true;
                    }
                    world.rollback(mark);
                    out_ids.clear();
                }
            }
            return false;
        };
        const auto try_direct_link = [&](std::size_t u, std::size_t v, std::size_t face, const SearchSetup& base_s,
                                         std::vector<std::size_t>& out_ids, double& out_len, bool clamp_v = false, Nm min_width_floor = 0) {
            return try_direct_link_items(job.terminals[u].items, job.terminals[v].items, face, base_s, out_ids, out_len, clamp_v, min_width_floor);
        };
        const auto bridge_local_power_clusters = [&]() {
            if (setup.drops_alone || senses_only || board.references.count(job.net) != 0) return;
            std::map<std::string, std::vector<const Item*>> comp_pads;
            for (const Item& item : board.fixed) {
                if (item.kind != ItemKind::pad || item.owner.empty()) continue;
                const std::size_t dot = item.owner.find('.');
                if (dot == std::string::npos || dot == 0) continue;
                comp_pads[item.owner.substr(0, dot)].push_back(&item);
            }
            std::vector<char> is_shunt_cap(job.terminals.size(), 0);
            for (std::size_t t = 0; t < job.terminals.size(); ++t) {
                if (state.done[t] || (!state.taps.empty() && !state.taps[t].empty()) || job.terminals[t].items.size() != 1) continue;
                const Item& pad = board.fixed[job.terminals[t].items.front()];
                if (pad.kind != ItemKind::pad || pad.first != pad.last || pad.owner.empty()) continue;
                const std::size_t dot = pad.owner.find('.');
                if (dot == std::string::npos || dot == 0) continue;
                const auto pit = comp_pads.find(pad.owner.substr(0, dot));
                if (pit == comp_pads.end() || pit->second.size() != 2) continue;
                std::size_t own_count = 0, ref_count = 0;
                for (const Item* other : pit->second) {
                    if (other->net == job.net) ++own_count;
                    else if (board.references.count(other->net) != 0) ++ref_count;
                }
                if (own_count == 1 && ref_count == 1) is_shunt_cap[t] = 1;
            }
            const double reach = constants::power_cap_bridge_reach.value;
            const double cluster_span = constants::power_cap_cluster_span.value;
            const Nm drill = board.rules.vias[entry.via].drill;
            for (const std::size_t a : drop_order) {
                if (state.done[a] || (!state.taps.empty() && !state.taps[a].empty())) continue;
                const double seed_amps = part_amps_of(a);
                const std::size_t req_a = vias_for(seed_amps, drill);
                if (multi_via_only && req_a < 2) continue;
                if (seed_amps < constants::power_redundant_via_amps.value && !bulk_needs_heavy(a) && req_a <= 1) continue;
                const Item& pad_a = board.fixed[job.terminals[a].items.front()];
                if (pad_a.first != pad_a.last || board.rules.layers[pad_a.first].kind != LayerKind::signal) continue;
                const std::size_t face_a = pad_a.first;
                const std::string seed_part = part_prefix(pad_a.owner);
                std::vector<std::size_t> siblings;
                std::vector<std::size_t> members{a};
                std::set<std::size_t> in_cluster{a};
                if (!seed_part.empty()) {
                    for (std::size_t b = 0; b < job.terminals.size(); ++b) {
                        if (b == a || state.done[b] || is_shunt_cap[b] || (!state.taps.empty() && !state.taps[b].empty())) continue;
                        const Item& pad_b = board.fixed[job.terminals[b].items.front()];
                        if (pad_b.first != face_a || pad_b.last != face_a || part_prefix(pad_b.owner) != seed_part) continue;
                        if (length_of(job.terminals[a].centre, job.terminals[b].centre) > reach) continue;
                        siblings.push_back(b);
                        members.push_back(b);
                        in_cluster.insert(b);
                    }
                }
                std::vector<std::size_t> caps;
                bool grew = true;
                while (grew) {
                    grew = false;
                    for (std::size_t b = 0; b < job.terminals.size(); ++b) {
                        if (in_cluster.count(b) != 0 || !is_shunt_cap[b] || state.done[b]) continue;
                        const Item& pad_b = board.fixed[job.terminals[b].items.front()];
                        if (pad_b.first != face_a || pad_b.last != face_a) continue;
                        if (length_of(job.terminals[a].centre, job.terminals[b].centre) > cluster_span) continue;
                        bool near_member = false;
                        for (const std::size_t m : members)
                            if (length_of(job.terminals[m].centre, job.terminals[b].centre) <= reach) {
                                near_member = true;
                                break;
                            }
                        if (!near_member) continue;
                        in_cluster.insert(b);
                        members.push_back(b);
                        caps.push_back(b);
                        grew = true;
                    }
                }
                if (siblings.empty() && caps.empty()) continue;
                double est_amps = seed_amps;
                if (!state.amps.empty()) {
                    double sum_amps = 0;
                    for (const std::size_t m : members) sum_amps += state.amps[m];
                    est_amps = std::max(est_amps, sum_amps);
                }
                const SearchSetup base_drop = sized(a);
                const std::size_t cluster_mark = world.mark();
                std::vector<std::size_t> joined_terms{a};
                std::vector<std::size_t> bridge_ids;
                struct JoinedMember {
                    std::size_t term = 0;
                    std::vector<std::size_t> ids;
                    double length = 0;
                };
                std::vector<JoinedMember> joined_links;
                const auto items_one_component = [&](const std::vector<std::size_t>& required_ids) {
                    std::vector<std::size_t> seeds;
                    for (const std::size_t id : required_ids)
                        if (world.present(id)) seeds.push_back(id);
                    if (seeds.size() <= 1) return true;
                    std::vector<std::size_t> bfs{seeds.front()};
                    std::set<std::size_t> reached{seeds.front()};
                    for (std::size_t head = 0; head < bfs.size(); ++head) {
                        world.each_meeting(world.item(bfs[head]), [&](std::size_t oid) {
                            if (reached.count(oid) != 0) return;
                            const Item& other = world.item(oid);
                            if (other.net != job.net || other.kind == ItemKind::keepout || other.sense) return;
                            reached.insert(oid);
                            bfs.push_back(oid);
                        });
                    }
                    return std::all_of(seeds.begin(), seeds.end(), [&](std::size_t id) { return reached.count(id) != 0; });
                };
                const auto connect_pool = [&](std::vector<std::size_t> pool, bool is_sibling_pool) {
                    while (!pool.empty()) {
                        std::size_t best_idx = pool.size();
                        std::size_t best_v = a;
                        double best_d = std::numeric_limits<double>::max();
                        for (std::size_t idx = 0; idx < pool.size(); ++idx) {
                            const std::size_t u = pool[idx];
                            for (const std::size_t v : joined_terms) {
                                const double d = length_of(job.terminals[u].centre, job.terminals[v].centre);
                                if (d < best_d) {
                                    best_d = d;
                                    best_idx = idx;
                                    best_v = v;
                                }
                            }
                        }
                        if (best_idx == pool.size()) break;
                        const std::size_t u = pool[best_idx];
                        pool.erase(pool.begin() + static_cast<std::ptrdiff_t>(best_idx));
                        std::vector<std::size_t> targets = joined_terms;
                        std::stable_sort(targets.begin(), targets.end(), [&](std::size_t lhs, std::size_t rhs) {
                            return length_of(job.terminals[u].centre, job.terminals[lhs].centre) < length_of(job.terminals[u].centre, job.terminals[rhs].centre);
                        });
                        SearchSetup link_s = is_sibling_pool ? base_drop : setup.search;
                        const double amps_u = state.amps.empty() ? 0 : state.amps[u];
                        link_s.amps = is_sibling_pool ? est_amps : std::max(amps_u, std::min(est_amps, seed_amps));
                        if (bulk_needs_heavy(a)) link_s.min_track = std::max(link_s.min_track, bulk_min_w);
                        const std::size_t u_mark = world.mark();
                        std::vector<std::size_t> u_ids;
                        double u_len = 0;
                        bool linked = false;
                        for (const std::size_t v : targets) {
                            if (v != best_v && length_of(job.terminals[u].centre, job.terminals[v].centre) > reach) break;
                            const bool direct_ok = try_direct_link(u, v, face_a, link_s, u_ids, u_len);
                            const bool surface_ok = !direct_ok && route_surface_link(with_stubs(u), with_stubs(v), link_s, u_ids, u_len);
                            const double bridge_cap = std::min(
                                static_cast<double>(surface_bridge_max_len.value),
                                surface_bridge_detour_ratio.value * length_of(job.terminals[u].centre, job.terminals[v].centre) +
                                    static_cast<double>(surface_bridge_detour_slack.value));
                            if (direct_ok || (surface_ok && u_len <= bridge_cap)) {
                                std::vector<std::size_t> check_ids{job.terminals[a].items.front(), job.terminals[u].items.front()};
                                check_ids.insert(check_ids.end(), u_ids.begin(), u_ids.end());
                                if (items_one_component(check_ids)) {
                                    linked = true;
                                    break;
                                }
                            }
                            world.rollback(u_mark);
                            u_ids.clear();
                        }
                        if (!linked) {
                            world.rollback(u_mark);
                            continue;
                        }
                        joined_terms.push_back(u);
                        bridge_ids.insert(bridge_ids.end(), u_ids.begin(), u_ids.end());
                        joined_links.push_back({u, std::move(u_ids), u_len});
                    }
                };
                connect_pool(siblings, true);
                connect_pool(caps, false);
                if (joined_links.empty()) {
                    world.rollback(cluster_mark);
                    continue;
                }
                double joined_amps = 0;
                if (!state.amps.empty())
                    for (const std::size_t t : joined_terms) joined_amps += state.amps[t];
                const double effective_amps = std::max(joined_amps, seed_amps);
                const std::size_t req = vias_for(joined_amps, drill);
                const std::size_t min_v = is_bulk ? bulk_min_v : std::size_t{2};
                const std::size_t des = (effective_amps >= constants::power_redundant_via_amps.value || bulk_needs_heavy(a)) ? std::max(req, min_v) : req;
                std::vector<std::size_t> drop_sources;
                for (const std::size_t t : joined_terms) {
                    const std::vector<std::size_t> t_items = with_stubs(t);
                    drop_sources.insert(drop_sources.end(), t_items.begin(), t_items.end());
                }
                SearchSetup drop_setup = base_drop;
                if (joined_amps > drop_setup.amps) drop_setup.amps = joined_amps;
                DropAttempt drop_res = run_drops_from(drop_sources, job.terminals[a].centre, face_a, joined_amps, req, des, drop_setup, false, false);
                if (!drop_res.ok && !drop_setup.narrowest)
                    drop_res = run_drops_from(drop_sources, job.terminals[a].centre, face_a, joined_amps, req, des, drop_setup, true, false);
                std::vector<std::size_t> all_cluster = bridge_ids;
                all_cluster.insert(all_cluster.end(), drop_res.laid.begin(), drop_res.laid.end());
                std::vector<std::size_t> check_cluster = all_cluster;
                for (const std::size_t t : joined_terms)
                    if (!job.terminals[t].items.empty()) check_cluster.push_back(job.terminals[t].items.front());
                const bool sound = drop_res.ok && items_one_component(check_cluster) && world.pour_holds(job.net) &&
                                   load_of(world, all_cluster, BranchCluster::finished).sound &&
                                   plane_cluster_sound(world, job.net, check_cluster, total_stated);
                if (!sound) {
                    world.rollback(cluster_mark);
                    continue;
                }
                state.done[a] = 1;
                ++state.outcome.joined;
                state.outcome.length += drop_res.length;
                state.outcome.vias += drop_res.drilled;
                state.items.insert(state.items.end(), drop_res.laid.begin(), drop_res.laid.end());
                state.drops[a] = drop_res.laid;
                for (const JoinedMember& jm : joined_links) {
                    state.done[jm.term] = 1;
                    ++state.outcome.joined;
                    state.outcome.length += jm.length;
                    state.items.insert(state.items.end(), jm.ids.begin(), jm.ids.end());
                    state.drops[jm.term] = jm.ids;
                    state.leans[jm.term] = 1;
                }
            }
        };
        bridge_local_power_clusters();
        for (const std::size_t index : drop_order) {
            if (senses_only || state.done[index] || (!state.taps.empty() && !state.taps[index].empty())) continue;
            const double amps = state.amps.empty() ? 0 : state.amps[index];
            const std::size_t required = vias_for(amps, board.rules.vias[entry.via].drill);
            if (multi_via_only && required < 2) continue;
            const std::size_t min_v = is_bulk ? bulk_min_v : std::size_t{2};
            const std::size_t desired = (amps >= constants::power_redundant_via_amps.value || bulk_needs_heavy(index)) ? std::max(required, min_v) : required;
            const SearchSetup base_drop = sized(index);
            const std::vector<std::size_t> pad_sources = with_stubs(index);
            const std::size_t pad_layer = world.item(job.terminals[index].items.front()).first;
            const std::size_t pre_drop_mark = world.mark();
            DropAttempt attempt = run_drops_from(pad_sources, job.terminals[index].centre, pad_layer, amps, required, desired, base_drop, false, base_drop.narrowest);
            std::size_t best_drilled = attempt.drilled;
            if (!attempt.ok && !base_drop.narrowest) {
                attempt = run_drops_from(pad_sources, job.terminals[index].centre, pad_layer, amps, required, desired, base_drop, true, true);
                best_drilled = std::max(best_drilled, attempt.drilled);
            }
            if (!attempt.ok && is_bulk && amps < low_current_tap_amps.value && job.terminals[index].items.size() == 1 && base_drop.min_track > net_entry.min_track) {
                SearchSetup tap_drop = base_drop;
                tap_drop.min_track = net_entry.min_track;
                attempt = run_drops_from(pad_sources, job.terminals[index].centre, pad_layer, amps, required, required, tap_drop, true, true);
                best_drilled = std::max(best_drilled, attempt.drilled);
            }
            if (!attempt.ok) {
                if (required > 1 && best_drilled > 0)
                    state.outcome.failure += (state.outcome.failure.empty() ? "" : "; ") + world.item(job.terminals[index].items.front()).owner + " has room for " + std::to_string(best_drilled) + " of the " +
                                             std::to_string(required) + " vias its current needs";
                continue;
            }
            if (!over_plane[index] && !setup.drops_alone && attempt.length > constants::lean_detour_trigger.value) {
                bool has_spare = false;
                const std::vector<std::size_t> tree = build_lean_tree(index, &has_spare);
                if (!tree.empty() && (required == 1 || has_spare)) {
                    std::vector<Item> drop_copper;
                    drop_copper.reserve(attempt.laid.size());
                    for (const std::size_t id : attempt.laid) drop_copper.push_back(world.item(id));
                    world.rollback(pre_drop_mark);
                    std::vector<std::size_t> lean_added;
                    SearchResult lean_found;
                    if (run_lean(index, tree, base_drop, lean_added, lean_found) &&
                        lean_found.path->length + constants::lean_saving_floor.value < attempt.length) {
                        state.done[index] = 1;
                        ++state.outcome.joined;
                        state.outcome.length += lean_found.path->length;
                        state.outcome.vias += lean_found.path->vias;
                        state.items.insert(state.items.end(), lean_added.begin(), lean_added.end());
                        state.drops[index] = lean_added;
                        state.leans[index] = 1;
                        continue;
                    }
                    world.rollback(pre_drop_mark);
                    attempt.laid.clear();
                    for (const Item& item : drop_copper) attempt.laid.push_back(world.add(item));
                }
            }
            state.done[index] = 1;
            ++state.outcome.joined;
            state.outcome.length += attempt.length;
            state.outcome.vias += attempt.drilled;
            state.items.insert(state.items.end(), attempt.laid.begin(), attempt.laid.end());
            state.drops[index] = attempt.laid;
        }
        for (int pass = 0; pass < 2; ++pass) {
            for (const std::size_t index : drop_order) {
                if (setup.drops_alone || senses_only || multi_via_only || state.done[index] || (!state.taps.empty() && !state.taps[index].empty())) continue;
                const SearchSetup base_lean = sized(index);
                std::vector<std::size_t> added;
                SearchResult found;
                bool ok = false;
                bool had_tree = false;
                for (const bool allow_under : {false, true}) {
                    for (const bool relax : {false, true}) {
                        const std::vector<std::size_t> tree = build_lean_tree(index, nullptr, relax, allow_under);
                        if (tree.empty()) continue;
                        had_tree = true;
                        added.clear();
                        found = SearchResult{};
                        if (run_lean(index, tree, base_lean, added, found, relax)) {
                            ok = true;
                            break;
                        }
                    }
                    if (ok) break;
                }
                if (ok) {
                    state.done[index] = 1;
                    ++state.outcome.joined;
                    state.outcome.length += found.path->length;
                    state.outcome.vias += found.path->vias;
                    state.items.insert(state.items.end(), added.begin(), added.end());
                    state.drops[index] = added;
                    state.leans[index] = 1;
                    continue;
                }
                if (pass == 1) {
                    if (had_tree) {
                        note_walls(world, found.blockers, fixed, job.net, job.terminals[index].centre, tally, state.wall_items);
                        state.outcome.spent = state.outcome.spent || found.exhausted;
                    }
                    state.outcome.failure += (state.outcome.failure.empty() ? "no place for a via to its plane, nor a track to copper that has one: " : ", ") +
                                             world.item(job.terminals[index].items.front()).owner;
                }
            }
        }
        const auto bridge_hot_loop_power_caps = [&]() {
            if (setup.drops_alone || senses_only || multi_via_only || board.references.count(job.net) != 0) return;
            std::map<std::string, std::vector<const Item*>> comp_pads;
            for (const Item& item : board.fixed) {
                if (item.kind != ItemKind::pad || item.owner.empty()) continue;
                const std::size_t dot = item.owner.find('.');
                if (dot == std::string::npos || dot == 0) continue;
                comp_pads[item.owner.substr(0, dot)].push_back(&item);
            }
            const auto box_area = [](const Box& b) -> double {
                return static_cast<double>(b.x1 - b.x0) * static_cast<double>(b.y1 - b.y0);
            };
            const auto is_outer_signal_smd = [&](const Item& pad) {
                return pad.kind == ItemKind::pad && pad.first == pad.last &&
                       (pad.first == 0 || pad.first + 1 == board.rules.layers.size()) &&
                       board.rules.layers[pad.first].kind == LayerKind::signal &&
                       board.routable(job.net, pad.first);
            };
            const auto outer_smd_pad_id = [&](std::size_t t) -> std::optional<std::size_t> {
                std::optional<std::size_t> best_id;
                double best_area = 0.0;
                for (const std::size_t id : job.terminals[t].items) {
                    const Item& pad = board.fixed[id];
                    if (!is_outer_signal_smd(pad) || pad.owner.empty()) continue;
                    const double area = box_area(pad.shape.bound());
                    if (!best_id || area > best_area) {
                        best_id = id;
                        best_area = area;
                    }
                }
                return best_id;
            };
            const auto is_hot_seed_pad = [&](const Item& pad) -> bool {
                const std::size_t dot = pad.owner.find('.');
                if (dot == std::string::npos || dot == 0) return false;
                const auto pit = comp_pads.find(pad.owner.substr(0, dot));
                if (pit == comp_pads.end()) return false;
                if (pit->second.size() == 2) {
                    std::size_t own_count = 0, other_count = 0;
                    bool all_smd = true;
                    for (const Item* other : pit->second) {
                        if (other->first != other->last) all_smd = false;
                        if (other->net == job.net) ++own_count;
                        else if (board.references.count(other->net) == 0) ++other_count;
                    }
                    return all_smd && own_count == 1 && other_count == 1;
                }
                return pit->second.size() > 2;
            };
            std::vector<std::optional<std::size_t>> smd_pad(job.terminals.size());
            std::vector<char> is_shunt_cap(job.terminals.size(), 0);
            struct HotSeed {
                std::size_t pad_id = 0;
                Point centre{};
                std::vector<std::size_t> direct_items;
                std::vector<std::size_t> surface_items;
                double amps = 0.0;
            };
            std::vector<HotSeed> hot_seeds;
            for (std::size_t t = 0; t < job.terminals.size(); ++t) {
                if (!state.taps.empty() && !state.taps[t].empty()) continue;
                const bool t_done = state.done[t] != 0 || reaches_own_plane(world, job.net, job.terminals[t].items);
                if (!t_done) continue;
                smd_pad[t] = outer_smd_pad_id(t);
                if (!smd_pad[t]) continue;
                const Item& pad = board.fixed[*smd_pad[t]];
                const std::size_t dot = pad.owner.find('.');
                if (dot == std::string::npos || dot == 0) continue;
                const auto pit = comp_pads.find(pad.owner.substr(0, dot));
                if (pit == comp_pads.end()) continue;
                if (pit->second.size() == 2) {
                    std::size_t own_count = 0, ref_count = 0, other_count = 0;
                    bool all_smd = true;
                    for (const Item* other : pit->second) {
                        if (other->first != other->last) all_smd = false;
                        if (other->net == job.net) ++own_count;
                        else if (board.references.count(other->net) != 0) ++ref_count;
                        else ++other_count;
                    }
                    if (all_smd && own_count == 1 && ref_count == 1 && job.terminals[t].items.size() == 1) {
                        is_shunt_cap[t] = 1;
                    } else if (all_smd && own_count == 1 && other_count == 1) {
                        hot_seeds.push_back({*smd_pad[t], job.terminals[t].centre, job.terminals[t].items, with_stubs(t), part_amps_of(t)});
                    }
                } else if (pit->second.size() > 2) {
                    hot_seeds.push_back({*smd_pad[t], job.terminals[t].centre, job.terminals[t].items, with_stubs(t), part_amps_of(t)});
                }
            }
            if (!job.planted.empty()) {
                std::map<std::string, double> all_part_amps = part_total_amps;
                std::vector<std::string> planted_owners;
                std::map<std::string, std::size_t> planted_best_pad;
                std::map<std::string, double> planted_best_area;
                for (const std::size_t id : job.planted) {
                    const Item& pad = board.fixed[id];
                    if (pad.kind != ItemKind::pad || pad.owner.empty()) continue;
                    const BranchNode bn = branch_node(board, pad, pads_named(board, pad));
                    const double cur = bn.fed + bn.drawn;
                    if (cur > 0.0) {
                        const std::string ref = part_prefix(pad.owner);
                        if (!ref.empty()) all_part_amps[ref] += cur;
                    }
                    if (!is_outer_signal_smd(pad) || board.taps.count(pad.owner) != 0) continue;
                    const double area = box_area(pad.shape.bound());
                    const auto [it, inserted] = planted_best_pad.emplace(pad.owner, id);
                    if (inserted) {
                        planted_owners.push_back(pad.owner);
                        planted_best_area[pad.owner] = area;
                    } else if (area > planted_best_area[pad.owner]) {
                        it->second = id;
                        planted_best_area[pad.owner] = area;
                    }
                }
                for (const std::string& owner : planted_owners) {
                    const std::size_t seed_pad_id = planted_best_pad[owner];
                    const Item& pad = board.fixed[seed_pad_id];
                    if (!is_hot_seed_pad(pad)) continue;
                    double pin_cur = 0.0;
                    if (const auto pit = board.pin_current.find(pad.owner); pit != board.pin_current.end() && board.taps.count(pad.owner) == 0)
                        pin_cur = std::abs(pit->second);
                    const std::string ref = part_prefix(pad.owner);
                    const auto p_it = all_part_amps.find(ref);
                    const double seed_amps = p_it == all_part_amps.end() ? pin_cur : std::max(pin_cur, p_it->second);
                    hot_seeds.push_back({seed_pad_id, centre_of(pad), {seed_pad_id}, {seed_pad_id}, seed_amps});
                }
            }
            if (std::none_of(is_shunt_cap.begin(), is_shunt_cap.end(), [](char c) { return c != 0; }) || hot_seeds.empty()) {
                return;
            }
            const auto connected_pads_on_layer = [&](std::size_t src_id, std::size_t dst_id, std::size_t face) -> bool {
                if (src_id == dst_id) return true;
                std::vector<std::size_t> bfs{src_id};
                std::set<std::size_t> seen{src_id};
                for (std::size_t head = 0; head < bfs.size(); ++head) {
                    Item probe = world.item(bfs[head]);
                    probe.first = face;
                    probe.last = face;
                    world.each_meeting(probe, [&](std::size_t oid) {
                        if (seen.count(oid) != 0) return;
                        const Item& other = world.item(oid);
                        if (other.net != job.net || other.kind == ItemKind::keepout || other.sense) return;
                        if (other.first > face || face > other.last) return;
                        seen.insert(oid);
                        bfs.push_back(oid);
                    });
                    if (seen.count(dst_id) != 0) return true;
                }
                return false;
            };
            const double reach = constants::power_cap_bridge_reach.value;
            const double cluster_span = constants::power_cap_cluster_span.value;
            const Nm hot_floor = std::min(entry.track, static_cast<Nm>(hot_loop_bridge_min_track.value));
            struct JoinedAnchor {
                std::size_t pad_id = 0;
                Point centre{};
                std::vector<std::size_t> direct_items;
                std::vector<std::size_t> surface_items;
            };
            for (const HotSeed& seed : hot_seeds) {
                if (!world.present(seed.pad_id)) continue;
                const Item& pad_a = board.fixed[seed.pad_id];
                const std::size_t face_a = pad_a.first;
                const Box box_a = pad_a.shape.bound();
                std::vector<std::size_t> member_pads{seed.pad_id};
                std::set<std::size_t> in_cluster;
                std::vector<std::size_t> pool;
                bool grew = true;
                while (grew) {
                    grew = false;
                    for (std::size_t b = 0; b < job.terminals.size(); ++b) {
                        if (in_cluster.count(b) != 0 || !is_shunt_cap[b] || !smd_pad[b]) continue;
                        const Item& pad_b = board.fixed[*smd_pad[b]];
                        if (pad_b.first != face_a || pad_b.last != face_a) continue;
                        const Box box_b = pad_b.shape.bound();
                        if (box_gap(box_a, box_b) > cluster_span) continue;
                        bool near_member = false;
                        for (const std::size_t m_pad_id : member_pads) {
                            const Box box_m = board.fixed[m_pad_id].shape.bound();
                            if (box_gap(box_m, box_b) <= reach) {
                                near_member = true;
                                break;
                            }
                        }
                        if (!near_member) continue;
                        in_cluster.insert(b);
                        member_pads.push_back(*smd_pad[b]);
                        pool.push_back(b);
                        grew = true;
                    }
                }
                if (pool.empty()) continue;
                std::vector<JoinedAnchor> joined_anchors{{seed.pad_id, seed.centre, seed.direct_items, seed.surface_items}};
                for (std::size_t idx = pool.size(); idx > 0; --idx) {
                    const std::size_t t = pool[idx - 1];
                    if (connected_pads_on_layer(*smd_pad[t], seed.pad_id, face_a)) {
                        joined_anchors.push_back({*smd_pad[t], job.terminals[t].centre, job.terminals[t].items, with_stubs(t)});
                        pool.erase(pool.begin() + static_cast<std::ptrdiff_t>(idx - 1));
                    }
                }
                while (!pool.empty()) {
                    std::size_t best_idx = pool.size();
                    std::size_t best_j = 0;
                    double best_g = std::numeric_limits<double>::max();
                    for (std::size_t idx = 0; idx < pool.size(); ++idx) {
                        const std::size_t u = pool[idx];
                        const Box box_u = board.fixed[*smd_pad[u]].shape.bound();
                        for (std::size_t j = 0; j < joined_anchors.size(); ++j) {
                            const double g = box_gap(box_u, board.fixed[joined_anchors[j].pad_id].shape.bound());
                            if (g < best_g) {
                                best_g = g;
                                best_idx = idx;
                                best_j = j;
                            }
                        }
                    }
                    if (best_idx == pool.size()) break;
                    const std::size_t u = pool[best_idx];
                    pool.erase(pool.begin() + static_cast<std::ptrdiff_t>(best_idx));
                    const Box box_u = board.fixed[*smd_pad[u]].shape.bound();
                    std::vector<std::size_t> targets(joined_anchors.size());
                    std::iota(targets.begin(), targets.end(), std::size_t{0});
                    std::stable_sort(targets.begin(), targets.end(), [&](std::size_t lhs, std::size_t rhs) {
                        const double gl = box_gap(box_u, board.fixed[joined_anchors[lhs].pad_id].shape.bound());
                        const double gr = box_gap(box_u, board.fixed[joined_anchors[rhs].pad_id].shape.bound());
                        if (gl != gr) return gl < gr;
                        return length_of(job.terminals[u].centre, joined_anchors[lhs].centre) <
                               length_of(job.terminals[u].centre, joined_anchors[rhs].centre);
                    });
                    SearchSetup link_s = setup.search;
                    const double amps_u = state.amps.empty() ? 0.0 : state.amps[u];
                    link_s.amps = std::max(amps_u, seed.amps);
                    link_s.min_track = std::max(link_s.min_track, hot_floor);
                    if (is_bulk && seed.amps >= constants::power_redundant_via_amps.value)
                        link_s.min_track = std::max(link_s.min_track, bulk_min_w);
                    const std::size_t u_mark = world.mark();
                    std::vector<std::size_t> u_ids;
                    double u_len = 0.0;
                    bool linked = false;
                    for (const std::size_t j : targets) {
                        const JoinedAnchor& target = joined_anchors[j];
                        if (j != best_j && box_gap(box_u, board.fixed[target.pad_id].shape.bound()) > reach) break;
                        if (connected_pads_on_layer(*smd_pad[u], target.pad_id, face_a)) {
                            linked = true;
                            break;
                        }
                        const bool clamp_v = (target.pad_id == seed.pad_id);
                        const bool direct_ok = try_direct_link_items(job.terminals[u].items, target.direct_items, face_a, link_s, u_ids, u_len, clamp_v, hot_floor);
                        const bool surface_ok = !direct_ok && route_surface_link(with_stubs(u), target.surface_items, link_s, u_ids, u_len);
                        const double bridge_cap = std::min(
                            static_cast<double>(surface_bridge_max_len.value),
                            surface_bridge_detour_ratio.value * length_of(job.terminals[u].centre, target.centre) +
                                static_cast<double>(surface_bridge_detour_slack.value));
                        if (direct_ok || (surface_ok && u_len <= bridge_cap)) {
                            const std::vector<std::size_t> check_ids = copper_from(world, job.net, {target.pad_id});
                            if (connected_pads_on_layer(*smd_pad[u], target.pad_id, face_a) && world.pour_holds(job.net) &&
                                load_of(world, check_ids, BranchCluster::finished).sound &&
                                plane_cluster_sound(world, job.net, {target.pad_id}, total_stated)) {
                                linked = true;
                                break;
                            }
                        }
                        world.rollback(u_mark);
                        u_ids.clear();
                    }
                    if (!linked) {
                        world.rollback(u_mark);
                        continue;
                    }
                    joined_anchors.push_back({*smd_pad[u], job.terminals[u].centre, job.terminals[u].items, with_stubs(u)});
                    if (!u_ids.empty()) {
                        state.outcome.length += u_len;
                        state.items.insert(state.items.end(), u_ids.begin(), u_ids.end());
                        state.drops[u].insert(state.drops[u].end(), u_ids.begin(), u_ids.end());
                    }
                }
            }
        };
        bridge_hot_loop_power_caps();
    } else {
        state.outcome.links = job.terminals.size() - 1;
        state.outcome.least_width = 0;
        std::vector<char> joined(job.terminals.size(), 0);
        const std::vector<std::vector<std::size_t>>& stubbed = state.stubs;
        if (state.sensed.size() != job.terminals.size()) state.sensed.assign(job.terminals.size(), {});
        std::vector<double> fed_of;
        std::vector<double> drawn_of;
        std::vector<double> carried;
        const NetBalance bal = balance_of(world.board(), job, &fed_of, &drawn_of, &carried);
        const double fed = bal.fed;
        const double drawn = bal.drawn;
        const double whole = bal.whole;
        const bool balanced = bal.balanced;
        const double load_floor = bal.load_floor;
        std::size_t taken = 0, root = job.terminals.size();
        std::vector<std::size_t> sense_order;
        for (std::size_t index = 0; index < job.terminals.size(); ++index) {
            if (state.taps.empty() || state.taps[index].empty()) {
                if (root == job.terminals.size() || carried[index] > carried[root]) root = index;
                continue;
            }
            joined[index] = 1;
            if (!state.sensed[index].empty()) {
                ++taken;
                continue;
            }
            sense_order.push_back(index);
        }
        if (!sense_order.empty() && !setup.defer_senses) {
            const auto run_senses = [&](const std::vector<std::size_t>& order, std::vector<std::size_t>& missed) {
                std::size_t count = 0;
                for (const std::size_t index : order) {
                    SearchSetup own = setup.search;
                    own.off_plane = true;
                    own.sense = world.item(job.terminals[index].items.front()).owner;
                    std::vector<std::size_t> from = job.terminals[index].items;
                    from.insert(from.end(), stubbed[index].begin(), stubbed[index].end());
                    SearchResult found;
                    std::vector<std::size_t> added;
                    if (!lay_admitted(world, own, [&](const SearchSetup& wanted) {
                            SearchResult result = find_path(world, wanted, job.net, from, state.taps[index]);
                            opened += result.opened;
                            return result;
                        }, found, added)) {
                        missed.push_back(index);
                        note_walls(world, found.blockers, fixed, job.net, job.terminals[index].centre, tally, state.wall_items);
                        state.outcome.spent = state.outcome.spent || found.exhausted;
                        state.outcome.failure += (state.outcome.failure.empty() ? "" : "; ") + world.item(job.terminals[index].items.front()).owner + " could not be taken on its own track to " +
                                                 world.item(state.taps[index].front()).owner + ", where it must sense" + spurned_note(found.spurned);
                        continue;
                    }
                    ++count;
                    state.sensed[index] = added;
                    state.sensed_length += found.path->length;
                    state.sensed_vias += found.path->vias;
                    state.items.insert(state.items.end(), added.begin(), added.end());
                }
                return count;
            };
            const std::size_t sense_mark = world.mark();
            const std::vector<std::vector<std::size_t>> saved_sensed = state.sensed;
            const double saved_len = state.sensed_length;
            const std::size_t saved_vias = state.sensed_vias;
            const std::vector<std::size_t> saved_items = state.items;
            const NetOutcome saved_outcome = state.outcome;
            const std::vector<std::size_t> saved_walls = state.wall_items;
            std::vector<std::size_t> missed;
            std::size_t got = run_senses(sense_order, missed);
            if (!missed.empty() && missed.size() < sense_order.size()) {
                std::vector<std::size_t> retry = missed;
                for (const std::size_t index : sense_order)
                    if (std::find(missed.begin(), missed.end(), index) == missed.end()) retry.push_back(index);
                world.rollback(sense_mark);
                state.sensed = saved_sensed;
                state.sensed_length = saved_len;
                state.sensed_vias = saved_vias;
                state.items = saved_items;
                state.outcome = saved_outcome;
                state.wall_items = saved_walls;
                std::vector<std::size_t> retry_missed;
                const std::size_t retry_got = run_senses(retry, retry_missed);
                if (retry_got > got) {
                    got = retry_got;
                } else {
                    world.rollback(sense_mark);
                    state.sensed = saved_sensed;
                    state.sensed_length = saved_len;
                    state.sensed_vias = saved_vias;
                    state.items = saved_items;
                    state.outcome = saved_outcome;
                    state.wall_items = saved_walls;
                    std::vector<std::size_t> dummy;
                    got = run_senses(sense_order, dummy);
                }
            }
            taken += got;
        } else if (setup.defer_senses) {
            state.outcome.links -= std::min(state.outcome.links, sense_order.size());
        }
        state.outcome.joined = taken;
        state.outcome.length = state.sensed_length;
        state.outcome.vias = state.sensed_vias;
        std::vector<std::size_t> tree;
        std::vector<Point> reached;
        std::size_t plain = 0;
        for (std::size_t index = 0; index < job.terminals.size(); ++index) plain += joined[index] ? 0 : 1;
        const bool rejoining = !state.paths.empty();
        const auto held = [&](std::size_t index) {
            std::vector<std::size_t> from = job.terminals[index].items;
            from.insert(from.end(), stubbed[index].begin(), stubbed[index].end());
            return copper_from(world, job.net, std::move(from));
        };
        const auto take = [&](const std::vector<std::size_t>& group) {
            std::size_t members = 0;
            for (std::size_t index = 0; index < job.terminals.size(); ++index) {
                if (joined[index] || !std::binary_search(group.begin(), group.end(), job.terminals[index].items.front())) continue;
                joined[index] = 1;
                reached.push_back(job.terminals[index].centre);
                ++members;
            }
            return members;
        };
        if (root != job.terminals.size() && !senses_only) {
            tree = job.terminals[root].items;
            tree.insert(tree.end(), stubbed[root].begin(), stubbed[root].end());
            if (rejoining) {
                tree = held(root);
                take(tree);
                std::size_t groups = 1;
                std::vector<char> counted = joined;
                for (std::size_t index = 0; index < job.terminals.size(); ++index) {
                    if (counted[index]) continue;
                    const std::vector<std::size_t> group = held(index);
                    for (std::size_t other = index; other < job.terminals.size(); ++other)
                        if (!counted[other] && std::binary_search(group.begin(), group.end(), job.terminals[other].items.front())) counted[other] = 1;
                    ++groups;
                }
                state.outcome.joined = taken + plain - groups;
                for (const State::Laid& laid : state.paths) {
                    state.outcome.length += laid.length;
                    state.outcome.vias += laid.vias;
                }
            } else {
                reached.push_back(job.terminals[root].centre);
                joined[root] = 1;
            }
        }
        std::vector<char> connected = joined;
        const auto part_of_term = [&](std::size_t tidx) -> std::string {
            for (const std::size_t id : job.terminals[tidx].items) {
                const std::string& own = world.item(id).owner;
                const std::size_t dot = own.find('.');
                if (dot != std::string::npos && dot > 0) return own.substr(0, dot);
            }
            return {};
        };
        bool bridged_any = false;
        if (!senses_only && !rejoining && whole > 0.0) {
            struct StubEntry {
                std::size_t term = 0;
                std::size_t layer = 0;
                Point tip{};
                Nm row_coord = 0;
                Nm radius = 0;
            };
            using BankKey = std::tuple<std::string, std::size_t, bool, bool, Nm>;
            std::map<BankKey, std::vector<StubEntry>> bank_groups;
            for (std::size_t t = 0; t < job.terminals.size(); ++t) {
                if ((joined[t] && t != root) || job.terminals[t].items.empty() || stubbed[t].size() != 1 || !world.present(stubbed[t].front())) continue;
                const Item& sp = world.item(stubbed[t].front());
                if (sp.kind != ItemKind::track || sp.shape.count < 2 || sp.sense) continue;
                const Point p0 = sp.shape.core[0], p1 = sp.shape.core[1];
                const bool horiz = p0.y == p1.y && p0.x != p1.x;
                const bool vert = p0.x == p1.x && p0.y != p1.y;
                if (!horiz && !vert) continue;
                const Point p_tip = length_of(p1, job.terminals[t].centre) >= length_of(p0, job.terminals[t].centre) ? p1 : p0;
                const Point p_base = p_tip == p1 ? p0 : p1;
                const bool positive = horiz ? (p_tip.x > p_base.x) : (p_tip.y > p_base.y);
                const Nm tip_axis_coord = horiz ? p_tip.x : p_tip.y;
                const Nm row_coord = horiz ? p_tip.y : p_tip.x;
                const std::string part_name = part_of_term(t);
                if (part_name.empty()) continue;
                bank_groups[{part_name, sp.first, horiz, positive, tip_axis_coord}].push_back({t, sp.first, p_tip, row_coord, sp.shape.radius});
            }
            const Board& b_board = world.board();
            for (auto& [key, entries] : bank_groups) {
                if (entries.size() < 2) continue;
                std::sort(entries.begin(), entries.end(), [](const StubEntry& a, const StubEntry& b) {
                    return a.row_coord != b.row_coord ? a.row_coord < b.row_coord : a.term < b.term;
                });
                for (std::size_t idx = 0; idx + 1 < entries.size(); ++idx) {
                    const StubEntry& a = entries[idx];
                    const StubEntry& b = entries[idx + 1];
                    if (a.tip == b.tip) continue;
                    const double seg_len = length_of(a.tip, b.tip);
                    if (seg_len > static_cast<double>(2 * setup.search.neck)) continue;
                    const Nm rad = std::max(a.radius, b.radius);
                    const Item seg{ItemKind::track, job.net, a.layer, a.layer, capsule(a.tip, b.tip, rad), 0, {}, 0};
                    if (!within(seg.shape, b_board.outline, b_board.rules.edge_clearance) || !world.conflicts(seg).empty() ||
                        track_crosses_split(b_board, seg)) {
                        continue;
                    }
                    const std::size_t bmark = world.mark();
                    const std::size_t seg_id = world.add(seg);
                    if (!world.pour_holds(job.net) || !load_of(world, {seg_id}, BranchCluster::growing, load_floor).sound) {
                        world.rollback(bmark);
                        continue;
                    }
                    const Nm seg_w = 2 * rad;
                    state.items.push_back(seg_id);
                    state.paths.push_back({{seg_id}, seg_len, 0});
                    ++state.outcome.joined;
                    state.outcome.length += seg_len;
                    if (seg_w > 0) state.outcome.least_width = state.outcome.least_width == 0 ? seg_w : std::min(state.outcome.least_width, seg_w);
                    bridged_any = true;
                }
            }
            if (bridged_any && root != job.terminals.size()) {
                tree = held(root);
                take(tree);
                connected = joined;
            }
        }
        const bool expand_group = rejoining || bridged_any;
        struct DeferredPick {
            std::size_t pick = 0;
            std::vector<std::size_t> pick_members;
            std::vector<std::size_t> group;
            std::vector<std::size_t> ends;
            SearchSetup loaded;
            double pick_carried = 0.0;
            bool small_single_tap = false;
            std::string part;
        };
        std::vector<DeferredPick> deferred_retries;
        const Net& net_entry = world.board().nets[static_cast<std::size_t>(job.net)];
        const double low_tap_a = low_current_tap_amps.value;
        const auto try_connect_pick = [&](std::size_t pick, const std::vector<std::size_t>& pick_members,
                                          const std::vector<std::size_t>& group, const std::vector<std::size_t>& ends,
                                          SearchSetup loaded, double nearest, double pick_carried,
                                          bool small_single_tap, bool record_failure) -> bool {
            loaded.budget = std::max(static_cast<std::size_t>(constants::budget_floor.value), static_cast<std::size_t>(static_cast<double>(loaded.budget) * nearest / constants::budget_span.value));
            const bool both_sides = fed > 0.0 && drawn > 0.0;
            double pick_fed = 0.0, pick_drawn = 0.0;
            for (const std::size_t member : pick_members) {
                pick_fed += fed_of[member];
                pick_drawn += drawn_of[member];
            }
            std::map<std::tuple<std::size_t, std::size_t, std::int64_t>, std::vector<std::size_t>> goals_cache;
            const auto goals_for = [&](double req_amps) -> std::vector<std::size_t> {
                if (req_amps <= 0.0) return tree;
                const auto cache_key = std::make_tuple(
                    world.changes(), tree.size(),
                    static_cast<std::int64_t>(std::llround(req_amps * constants::amps_cache_scale.value)));
                const auto cache_it = goals_cache.find(cache_key);
                if (cache_it != goals_cache.end()) return cache_it->second;
                const auto compute_goals = [&]() -> std::vector<std::size_t> {
                    std::unordered_set<std::size_t> tree_set;
                    tree_set.reserve(tree.size());
                    for (const std::size_t id : tree) {
                        if (world.present(id)) {
                            const Item& it = world.item(id);
                            if (it.net == job.net && !it.sense) tree_set.insert(id);
                        }
                    }
                    if (tree_set.empty()) return tree;
                    const Board& gb = world.board();
                    const Nm default_drill = gb.rules.vias[gb.rules.classes[net_entry.net_class].via].drill;
                    const bool pick_needs_feed = both_sides && balanced && pick_drawn > 0.0 && pick_fed == 0.0;
                    const bool pick_needs_draw = both_sides && balanced && pick_fed > 0.0 && pick_drawn == 0.0;
                    std::vector<std::size_t> anchors;
                    for (std::size_t t = 0; t < job.terminals.size(); ++t) {
                        if (!connected[t]) continue;
                        const bool ok_term = pick_needs_feed ? (fed_of[t] > 0.0)
                                           : pick_needs_draw ? (drawn_of[t] > 0.0)
                                                             : (carried[t] > 0.0);
                        if (!ok_term) continue;
                        for (const std::size_t id : job.terminals[t].items) {
                            if (tree_set.count(id) != 0) anchors.push_back(id);
                        }
                    }
                    if (anchors.empty() && root < job.terminals.size()) {
                        for (const std::size_t id : job.terminals[root].items) {
                            if (tree_set.count(id) != 0) anchors.push_back(id);
                        }
                    }
                    if (anchors.empty()) return tree;
                    const auto is_capable_nonvia = [&](const Item& it) {
                        if (it.kind == ItemKind::pad) return true;
                        if (it.kind == ItemKind::track) return 2 * it.shape.radius >= carry_width(gb, it, req_amps);
                        return false;
                    };
                    std::vector<std::size_t> nonvia_ids;
                    std::unordered_map<std::size_t, std::size_t> nonvia_idx;
                    for (const std::size_t id : tree_set) {
                        const Item& it = world.item(id);
                        if (is_capable_nonvia(it)) {
                            nonvia_idx[id] = nonvia_ids.size();
                            nonvia_ids.push_back(id);
                        }
                    }
                    std::vector<std::size_t> piece(nonvia_ids.size());
                    std::iota(piece.begin(), piece.end(), std::size_t{0});
                    const auto find_piece = [&](std::size_t x) {
                        while (piece[x] != x) {
                            piece[x] = piece[piece[x]];
                            x = piece[x];
                        }
                        return x;
                    };
                    for (std::size_t i = 0; i < nonvia_ids.size(); ++i) {
                        world.each_meeting(world.item(nonvia_ids[i]), [&](std::size_t nb) {
                            const auto it = nonvia_idx.find(nb);
                            if (it != nonvia_idx.end() && it->second > i) {
                                piece[find_piece(i)] = find_piece(it->second);
                            }
                        });
                    }
                    for (std::size_t i = 0; i < nonvia_ids.size(); ++i) piece[i] = find_piece(i);
                    std::vector<std::size_t> capable;
                    std::vector<std::size_t> queue;
                    std::unordered_set<std::size_t> seen;
                    const auto admit = [&](std::size_t id) {
                        if (seen.insert(id).second) {
                            capable.push_back(id);
                            queue.push_back(id);
                        }
                    };
                    for (const std::size_t id : anchors) admit(id);
                    std::unordered_set<std::size_t> pending_vias;
                    while (!queue.empty()) {
                        for (std::size_t qhead = 0; qhead < queue.size(); ++qhead) {
                            const std::size_t u = queue[qhead];
                            const Item& u_it = world.item(u);
                            world.each_meeting(u_it, [&](std::size_t v) {
                                if (v == u || tree_set.count(v) == 0 || seen.count(v) != 0) return;
                                const Item& v_it = world.item(v);
                                if (v_it.kind == ItemKind::via) {
                                    pending_vias.insert(v);
                                } else if (is_capable_nonvia(v_it)) {
                                    admit(v);
                                }
                            });
                        }
                        queue.clear();
                        if (pending_vias.empty()) break;
                        std::vector<std::size_t> cand_vias;
                        for (const std::size_t vid : pending_vias) {
                            if (seen.count(vid) == 0) cand_vias.push_back(vid);
                        }
                        pending_vias.clear();
                        if (cand_vias.empty()) break;
                        struct ViaInfo {
                            std::size_t id = 0;
                            std::vector<std::size_t> capable_pieces;
                            std::vector<std::size_t> all_pieces;
                        };
                        std::vector<ViaInfo> infos;
                        infos.reserve(cand_vias.size());
                        for (const std::size_t vid : cand_vias) {
                            ViaInfo info{vid, {}, {}};
                            world.each_meeting(world.item(vid), [&](std::size_t nb) {
                                const auto pit = nonvia_idx.find(nb);
                                if (pit == nonvia_idx.end()) return;
                                const std::size_t p = piece[pit->second];
                                info.all_pieces.push_back(p);
                                if (seen.count(nb) != 0) info.capable_pieces.push_back(p);
                            });
                            std::sort(info.all_pieces.begin(), info.all_pieces.end());
                            info.all_pieces.erase(std::unique(info.all_pieces.begin(), info.all_pieces.end()), info.all_pieces.end());
                            std::sort(info.capable_pieces.begin(), info.capable_pieces.end());
                            info.capable_pieces.erase(std::unique(info.capable_pieces.begin(), info.capable_pieces.end()), info.capable_pieces.end());
                            infos.push_back(std::move(info));
                        }
                        std::map<std::pair<std::size_t, std::size_t>, std::vector<std::size_t>> pair_groups;
                        std::map<std::size_t, std::vector<std::size_t>> single_groups;
                        for (std::size_t idx = 0; idx < infos.size(); ++idx) {
                            const ViaInfo& info = infos[idx];
                            if (info.capable_pieces.empty()) continue;
                            if (info.all_pieces.size() >= 2) {
                                for (const std::size_t cp : info.capable_pieces) {
                                    for (const std::size_t ap : info.all_pieces) {
                                        if (ap == cp) continue;
                                        pair_groups[{std::min(cp, ap), std::max(cp, ap)}].push_back(idx);
                                    }
                                }
                            } else {
                                for (const std::size_t cp : info.capable_pieces) {
                                    single_groups[cp].push_back(idx);
                                }
                            }
                        }
                        const auto admit_group = [&](const std::vector<std::size_t>& idxs) {
                            if (idxs.empty()) return;
                            std::vector<std::size_t> uniq = idxs;
                            std::sort(uniq.begin(), uniq.end());
                            uniq.erase(std::unique(uniq.begin(), uniq.end()), uniq.end());
                            Nm min_drill = std::numeric_limits<Nm>::max();
                            for (const std::size_t idx : uniq) {
                                const Item& vit = world.item(infos[idx].id);
                                const Nm d = vit.drill > 0 ? vit.drill : default_drill;
                                min_drill = std::min(min_drill, d);
                            }
                            const std::size_t need = vias_for(req_amps, min_drill);
                            if (uniq.size() >= need) {
                                for (const std::size_t idx : uniq) admit(infos[idx].id);
                            }
                        };
                        for (const auto& [key, idxs] : pair_groups) admit_group(idxs);
                        for (const auto& [key, idxs] : single_groups) admit_group(idxs);
                    }
                    return capable.empty() ? tree : capable;
                };
                return goals_cache.emplace(cache_key, compute_goals()).first->second;
            };
            std::vector<std::size_t> goals_now = goals_for(loaded.amps);
            bool walled = false, fenced = false;
            const auto seek = [&](SearchSetup wanted) {
                const std::size_t most = wanted.budget;
                bool back = true;
                for (std::size_t budget = static_cast<std::size_t>(constants::probe_budget.value);; budget *= static_cast<std::size_t>(constants::probe_growth.value), back = !back) {
                    wanted.budget = std::min(budget, most);
                    SearchResult result = back ? find_path(world, wanted, job.net, ends, goals_now) : find_path(world, wanted, job.net, goals_now, ends);
                    opened += result.opened;
                    walled = !result.path && !result.exhausted && back;
                    fenced = !result.path && !result.exhausted && !back;
                    if (result.path || !result.exhausted || wanted.budget == most) return result;
                }
            };
            const auto foreign = [&](const SearchResult& result) {
                std::vector<int> nets;
                if (!result.path) return nets;
                for (const std::size_t id : result.crossed)
                    if (world.present(id) && world.item(id).net != job.net && std::find(nets.begin(), nets.end(), world.item(id).net) == nets.end()) nets.push_back(world.item(id).net);
                return nets;
            };
            std::vector<std::size_t> added;
            bool bridged_orthogonal = false;
            bool bridged_already_joined = false;
            double ortho_len = 0.0;
            Nm ortho_width = 0;
            if (pick_members.size() == 1 && stubbed[pick].size() == 1 && world.present(stubbed[pick].front())) {
                const Item& sp = world.item(stubbed[pick].front());
                if (sp.kind == ItemKind::track && sp.shape.count >= 2 && !sp.sense) {
                    const Point p0 = sp.shape.core[0], p1 = sp.shape.core[1];
                    const bool p_horiz = p0.y == p1.y && p0.x != p1.x;
                    const bool p_vert = p0.x == p1.x && p0.y != p1.y;
                    if (p_horiz || p_vert) {
                        const Point p_tip = length_of(p1, job.terminals[pick].centre) >= length_of(p0, job.terminals[pick].centre) ? p1 : p0;
                        const Point p_base = p_tip == p1 ? p0 : p1;
                        const Item tip_touch_probe{ItemKind::track, job.net, sp.first, sp.first, disc(p_tip, 0), 0, {}, 0};
                        const std::vector<std::size_t> held_now = expand_group ? copper_from(world, job.net, tree) : std::vector<std::size_t>{};
                        for (const std::size_t tid : world.meeting(tip_touch_probe)) {
                            if (tid == stubbed[pick].front()) continue;
                            const Item& t_item = world.item(tid);
                            if (t_item.net != job.net || t_item.kind != ItemKind::track || t_item.first != sp.first || t_item.sense || t_item.shape.count < 2) continue;
                            const bool in_tree = expand_group
                                ? std::binary_search(held_now.begin(), held_now.end(), tid)
                                : std::find(tree.begin(), tree.end(), tid) != tree.end();
                            if (in_tree && touching(disc(p_tip, 0), capsule(t_item.shape.core[0], t_item.shape.core[1], 0))) {
                                bridged_orthogonal = true;
                                bridged_already_joined = true;
                                break;
                            }
                        }
                        if (!bridged_orthogonal) {
                            const std::string pick_part = part_of_term(pick);
                            std::optional<Point> best_t_tip;
                            std::optional<Point> best_t_base;
                            double best_d = 0.0;
                            Nm best_r = sp.shape.radius;
                            std::optional<Point> alt_t_tip;
                            std::optional<Point> alt_t_base;
                            double alt_d = 0.0;
                            Nm alt_r = sp.shape.radius;
                            for (std::size_t tidx = 0; tidx < job.terminals.size(); ++tidx) {
                                if (!connected[tidx] || stubbed[tidx].size() != 1 || !world.present(stubbed[tidx].front())) continue;
                                if (expand_group && std::find(tree.begin(), tree.end(), stubbed[tidx].front()) == tree.end()) continue;
                                const Item& st = world.item(stubbed[tidx].front());
                                if (st.kind != ItemKind::track || st.first != sp.first || st.shape.count < 2 || st.sense) continue;
                                const Point t0 = st.shape.core[0], t1 = st.shape.core[1];
                                const bool t_horiz = t0.y == t1.y && t0.x != t1.x;
                                const bool t_vert = t0.x == t1.x && t0.y != t1.y;
                                if (p_horiz != t_horiz || p_vert != t_vert) continue;
                                const Point t_tip = length_of(t1, job.terminals[tidx].centre) >= length_of(t0, job.terminals[tidx].centre) ? t1 : t0;
                                const Point t_base = t_tip == t1 ? t0 : t1;
                                if (p_horiz && (p_tip.x - p_base.x > 0) != (t_tip.x - t_base.x > 0)) continue;
                                if (p_vert && (p_tip.y - p_base.y > 0) != (t_tip.y - t_base.y > 0)) continue;
                                if (p_tip == t_tip) continue;
                                const double d = length_of(p_tip, t_tip);
                                if (d > static_cast<double>(2 * setup.search.neck)) continue;
                                const bool aligned = (p_horiz && p_tip.x == t_tip.x) || (p_vert && p_tip.y == t_tip.y);
                                if (aligned) {
                                    if (!best_t_tip || d < best_d) {
                                        best_t_tip = t_tip;
                                        best_t_base = t_base;
                                        best_d = d;
                                        best_r = std::max(sp.shape.radius, st.shape.radius);
                                    }
                                } else if (!pick_part.empty() && part_of_term(tidx) == pick_part && d <= constants::power_cap_bridge_reach.value) {
                                    if (!alt_t_tip || d < alt_d) {
                                        alt_t_tip = t_tip;
                                        alt_t_base = t_base;
                                        alt_d = d;
                                        alt_r = std::max(sp.shape.radius, st.shape.radius);
                                    }
                                }
                            }
                            const Board& b = world.board();
                            const NetClass& net_cls = b.rules.classes[net_entry.net_class];
                            const auto try_bridge_pts = [&](const std::vector<Point>& pts, Nm rad_floor, Nm use_w) {
                                if (pts.size() < 2) return false;
                                if (dot128(p_base, p_tip, p_tip, pts[1]) < 0) return false;
                                if (best_t_base && dot128(*best_t_base, *best_t_tip, *best_t_tip, pts[pts.size() - 2]) < 0) return false;
                                const std::size_t bmark = world.mark();
                                std::vector<std::size_t> laid_seg;
                                double len_sum = 0.0;
                                Nm lw = 0;
                                for (std::size_t k = 0; k + 1 < pts.size(); ++k) {
                                    if (pts[k] == pts[k + 1]) continue;
                                    const Item bridge{ItemKind::track, job.net, sp.first, sp.first, capsule(pts[k], pts[k + 1], (std::max(use_w, rad_floor) + 1) / 2), 0, {}, 0};
                                    if (!within(bridge.shape, b.outline, b.rules.edge_clearance) || world.conflict(bridge) || track_crosses_split(b, bridge)) {
                                        world.rollback(bmark);
                                        return false;
                                    }
                                    laid_seg.push_back(world.add(bridge));
                                    len_sum += length_of(pts[k], pts[k + 1]);
                                    lw = lw == 0 ? 2 * bridge.shape.radius : std::min(lw, 2 * bridge.shape.radius);
                                }
                                if (!laid_seg.empty() && load_of(world, laid_seg, BranchCluster::growing, load_floor).sound) {
                                    added = std::move(laid_seg);
                                    bridged_orthogonal = true;
                                    ortho_len = len_sum;
                                    ortho_width = lw;
                                    return true;
                                }
                                world.rollback(bmark);
                                return false;
                            };
                            const bool ortho_inner = sp.first > 0 && sp.first + 1 < b.rules.layers.size();
                            const Nm carry_w = loaded.amps > 0.0 && b.rules.layers[sp.first].copper > 0
                                                   ? width_for(loaded.amps, b.rules.layers[sp.first].copper, ortho_inner)
                                                   : Nm{0};
                            if (best_t_tip) {
                                const Nm want_w = std::max({2 * best_r, net_cls.track, net_entry.min_track, loaded.min_track, carry_w});
                                const Nm min_w = std::max(2 * best_r, net_entry.min_track);
                                std::vector<Nm> try_ws{want_w};
                                if (min_w < try_ws.back()) try_ws.push_back(min_w);
                                if (2 * best_r < try_ws.back()) try_ws.push_back(2 * best_r);
                                for (const Nm w : try_ws)
                                    if (try_bridge_pts({p_tip, *best_t_tip}, 2 * best_r, w)) break;
                            }
                            if (!bridged_orthogonal && alt_t_tip) {
                                best_t_tip = alt_t_tip;
                                best_t_base = alt_t_base;
                                const Nm want_w = std::max({2 * alt_r, net_cls.track, net_entry.min_track, loaded.min_track, carry_w});
                                const Nm min_w = std::max(2 * alt_r, net_entry.min_track);
                                std::vector<Nm> try_ws{want_w};
                                if (min_w < try_ws.back()) try_ws.push_back(min_w);
                                if (2 * alt_r < try_ws.back()) try_ws.push_back(2 * alt_r);
                                for (const Nm w : try_ws) {
                                    for (const std::vector<Point>& pts : octilinear_paths(p_tip, *alt_t_tip))
                                        if (try_bridge_pts(pts, 2 * alt_r, w)) break;
                                    if (bridged_orthogonal) break;
                                }
                            }
                        }
                    }
                }
            }
            if (bridged_orthogonal) {
                ++state.outcome.joined;
                state.outcome.length += ortho_len;
                if (!bridged_already_joined && ortho_width > 0) {
                    state.outcome.least_width = state.outcome.least_width == 0 ? ortho_width : std::min(state.outcome.least_width, ortho_width);
                    state.items.insert(state.items.end(), added.begin(), added.end());
                    state.paths.push_back({added, ortho_len, 0});
                }
                tree.insert(tree.end(), added.begin(), added.end());
                for (const std::size_t member : pick_members) {
                    tree.insert(tree.end(), job.terminals[member].items.begin(), job.terminals[member].items.end());
                    tree.insert(tree.end(), stubbed[member].begin(), stubbed[member].end());
                    connected[member] = 1;
                    reached.push_back(job.terminals[member].centre);
                }
                if (expand_group) {
                    tree.insert(tree.end(), group.begin(), group.end());
                }
                return true;
            }
            const auto settle = [&](SearchSetup& wanted, SearchResult& result) {
                goals_now = goals_for(wanted.amps);
                SearchSetup trying = wanted;
                for (std::size_t attempt = 0; attempt < static_cast<std::size_t>(constants::merge_tries.value); ++attempt) {
                    Load load;
                    if (lay_jointly(world, trying, seek, result, attempt == 0, added, [&](const SearchResult& laid) { return foreign(laid).empty(); }, true, &load, load_floor)) {
                        return true;
                    }
                    if (load.sound || !result.path || !foreign(result).empty()) return false;
                    if (load.narrow_new) {
                        trying.amps = std::max(trying.amps, load.amps);
                        std::vector<std::size_t> capable_goals = goals_for(trying.amps);
                        const std::unordered_set<std::size_t> keep(goals_now.begin(), goals_now.end());
                        capable_goals.erase(std::remove_if(capable_goals.begin(), capable_goals.end(), [&](std::size_t id) { return keep.count(id) == 0; }), capable_goals.end());
                        if (!capable_goals.empty()) goals_now = std::move(capable_goals);
                    }
                    if (load.narrow_old) {
                        const std::size_t before_goals = goals_now.size();
                        const std::size_t before_shun = trying.shun.size();
                        bool erased_non_pad = false;
                        const auto erase_goal_item = [&](std::size_t id) {
                            if (std::find(ends.begin(), ends.end(), id) != ends.end()) return;
                            if (world.item(id).kind != ItemKind::pad) {
                                const std::size_t n_before = goals_now.size();
                                goals_now.erase(std::remove(goals_now.begin(), goals_now.end(), id), goals_now.end());
                                if (goals_now.size() < n_before) erased_non_pad = true;
                            }
                        };
                        for (const std::size_t id : load.narrow_old_items) erase_goal_item(id);
                        for (const std::size_t id : load.touched) erase_goal_item(id);
                        if (!erased_non_pad) {
                            for (const std::size_t id : load.touched) {
                                if (std::find(ends.begin(), ends.end(), id) != ends.end()) continue;
                                if (goals_now.size() <= 1) break;
                                const Item& ti = world.item(id);
                                if (ti.kind == ItemKind::pad && root < job.terminals.size() &&
                                    std::find(job.terminals[root].items.begin(), job.terminals[root].items.end(), id) != job.terminals[root].items.end())
                                    continue;
                                goals_now.erase(std::remove(goals_now.begin(), goals_now.end(), id), goals_now.end());
                            }
                        }
                        const auto shun_item = [&](std::size_t id) {
                            if (std::find(ends.begin(), ends.end(), id) != ends.end()) return;
                            const Item& touched_item = world.item(id);
                            if (touched_item.kind == ItemKind::pad) return;
                            const bool hugs_goal_pad = std::any_of(goals_now.begin(), goals_now.end(), [&](std::size_t gid) {
                                const Item& g = world.item(gid);
                                return g.kind == ItemKind::pad && g.first <= touched_item.last && touched_item.first <= g.last &&
                                       touching(g.shape, touched_item.shape);
                            });
                            if (!hugs_goal_pad) trying.shun.push_back(id);
                        };
                        for (const std::size_t id : load.narrow_old_items) shun_item(id);
                        for (const std::size_t id : load.touched) shun_item(id);
                        std::sort(trying.shun.begin(), trying.shun.end());
                        trying.shun.erase(std::unique(trying.shun.begin(), trying.shun.end()), trying.shun.end());
                        if (goals_now.empty() || (!load.narrow_new && goals_now.size() == before_goals && trying.shun.size() == before_shun)) return false;
                    }
                    if (!load.narrow_new && !load.narrow_old) return false;
                }
                return false;
            };
            const Board& outer_board = world.board();
            const auto& layers = outer_board.rules.layers;
            const NetClass& net_cls = outer_board.rules.classes[net_entry.net_class];
            bool prefer_outer = false;
            if (net_entry.bulk && whole > 0.0 && !loaded.surface && loaded.sense.empty() && !layers.empty() &&
                layers.front().copper > 0) {
                const Nm outer_need = std::max(net_cls.track, width_for(whole, layers.front().copper, false));
                for (std::size_t l = 1; l + 1 < layers.size(); ++l) {
                    if (outer_board.routable(job.net, l) && layers[l].copper > 0 &&
                        width_for(whole, layers[l].copper, true) > outer_need) {
                        prefer_outer = true;
                        break;
                    }
                }
            }
            SearchSetup through = loaded;
            through.soft_from = fixed;
            SearchResult found;
            bool shut = false;
            std::vector<std::size_t> wall;
            bool laid = false;
            if (prefer_outer) {
                SearchSetup surf = setup.negotiate ? through : loaded;
                surf.surface = true;
                surf.budget = std::min(surf.budget, static_cast<std::size_t>(outer_surface_probe_budget.value));
                goals_now = goals_for(surf.amps);
                SearchResult surf_res = seek(surf);
                if (foreign(surf_res).empty() && settle(surf, surf_res)) {
                    found = std::move(surf_res);
                    laid = true;
                }
            }
            if (!laid) {
                goals_now = goals_for(loaded.amps);
                found = seek(setup.negotiate ? through : loaded);
                shut = walled;
                wall = found.blockers;
                laid = settle(setup.negotiate ? through : loaded, found);
                if (!laid && setup.negotiate && found.path) {
                    goals_now = goals_for(loaded.amps);
                    SearchResult clear = seek(loaded);
                    if (settle(loaded, clear)) {
                        found = std::move(clear);
                        laid = true;
                    }
                }
            }
            if (!laid) {
                through.narrowest = true;
                through.allow_single_bulk_via = false;
                through.min_track = std::min(through.min_track, setup.search.min_track);
                goals_now = goals_for(through.amps);
                SearchResult slim = seek(through);
                const bool spent = found.exhausted;
                const bool fewer = slim.path && (!found.path || (loaded.amps <= 0 && (!setup.negotiate || foreign(slim).size() < foreign(found).size())));
                const bool spurned = found.spurned;
                if (settle(through, slim)) {
                    found = std::move(slim);
                    laid = true;
                }
                if (!laid && balanced &&
                    ((pick_carried > 0.0 && through.amps > pick_carried) ||
                     (net_entry.bulk && small_single_tap && (through.amps >= low_tap_a || through.min_track > net_entry.min_track)))) {
                    SearchSetup tap_through = through;
                    tap_through.amps = pick_carried;
                    tap_through.min_track = (net_entry.bulk && pick_carried >= constants::power_redundant_via_amps.value)
                                                ? std::max(net_entry.min_track, static_cast<Nm>(constants::bulk_rail_min_track.value))
                                                : net_entry.min_track;
                    tap_through.narrowest = true;
                    goals_now = goals_for(tap_through.amps);
                    SearchResult tap_slim = seek(tap_through);
                    if (settle(tap_through, tap_slim)) {
                        found = std::move(tap_slim);
                        laid = true;
                    }
                }
                const Board& b = world.board();
                const NetClass& nc = b.rules.classes[net_entry.net_class];
                const ViaKind& vk = b.rules.vias[nc.via];
                const bool bulk_gang = !loaded.allow_single_bulk_via && net_entry.bulk && loaded.sense.empty() &&
                                       (loaded.amps >= constants::power_redundant_via_amps.value ||
                                        loaded.min_track >= static_cast<Nm>(constants::bulk_rail_min_track.value));
                const auto gang_need_for = [&](const SearchSetup& s) {
                    const bool s_bulk_gang = !s.allow_single_bulk_via && net_entry.bulk && s.sense.empty() &&
                                             (s.amps >= constants::power_redundant_via_amps.value ||
                                              s.min_track >= static_cast<Nm>(constants::bulk_rail_min_track.value));
                    return std::max(s.amps > 0.0 ? vias_for(s.amps, vk.drill) : std::size_t{1},
                                    s_bulk_gang ? static_cast<std::size_t>(constants::bulk_rail_min_vias.value) : std::size_t{1});
                };
                const auto try_small_pad_escape = [&](SearchSetup esc_loaded) {
                    const std::size_t gang_need = gang_need_for(esc_loaded);
                    if (gang_need < 2) return;
                    esc_loaded.min_track = std::min(esc_loaded.min_track, setup.search.min_track);
                    const Nm small_lim = static_cast<Nm>(small_pad_gang_span.value);
                    const auto find_outer_pad = [&](const std::vector<std::size_t>& group_ids, bool require_small, std::size_t& out_face, Point& out_pt) {
                        for (const std::size_t gid : group_ids) {
                            if (!world.present(gid)) continue;
                            const Item& it = world.item(gid);
                            if (it.kind != ItemKind::pad || it.first != it.last) continue;
                            if (it.first != 0 && it.first + 1 != b.rules.layers.size()) continue;
                            const Box pb = it.shape.bound();
                            if (!require_small || std::min(pb.x1 - pb.x0, pb.y1 - pb.y0) < small_lim) {
                                out_face = it.first;
                                out_pt = centre_of(it);
                                return true;
                            }
                        }
                        return false;
                    };
                    const std::vector<std::size_t> capable_tree = goals_for(esc_loaded.amps);
                    std::size_t ends_face = 0, tree_face = 0;
                    Point ends_pt{}, tree_pt{};
                    const bool small_ends = find_outer_pad(ends, true, ends_face, ends_pt);
                    const bool small_tree = find_outer_pad(capable_tree, true, tree_face, tree_pt);
                    const auto layer_mask_of = [&](const std::vector<std::size_t>& ids) {
                        std::vector<char> has(b.rules.layers.size(), 0);
                        for (const std::size_t id : ids) {
                            if (!world.present(id)) continue;
                            const Item& it = world.item(id);
                            if (it.kind == ItemKind::keepout || it.sense) continue;
                            for (std::size_t l = it.first; l <= it.last && l < has.size(); ++l)
                                if (b.rules.layers[l].kind == LayerKind::signal && b.routable(job.net, l)) has[l] = 1;
                        }
                        return has;
                    };
                    const std::vector<char> ends_layers = layer_mask_of(ends);
                    const std::vector<char> tree_layers = layer_mask_of(capable_tree);
                    bool shares_copper_layer = false;
                    for (std::size_t l = 0; l < b.rules.layers.size(); ++l) {
                        if (ends_layers[l] && tree_layers[l]) {
                            shares_copper_layer = true;
                            break;
                        }
                    }
                    const bool cross_layer_gang = !shares_copper_layer;
                    if (small_ends || small_tree) {
                        const bool prev_walled = walled;
                        const bool prev_fenced = fenced;
                        SearchSetup planar = esc_loaded;
                        planar.surface = true;
                        planar.narrowest = true;
                        goals_now = capable_tree;
                        SearchResult p_res = seek(planar);
                        if (settle(planar, p_res)) {
                            found = std::move(p_res);
                            laid = true;
                        } else {
                            walled = prev_walled;
                            fenced = prev_fenced;
                        }
                    }
                    const bool outer_ends = small_ends || (cross_layer_gang && find_outer_pad(ends, false, ends_face, ends_pt));
                    const bool outer_tree = small_tree || (cross_layer_gang && find_outer_pad(capable_tree, false, tree_face, tree_pt));
                    if (!laid && (outer_ends || outer_tree) && b.rules.layers.size() >= 2) {
                        std::vector<bool> sides;
                        if (outer_ends && outer_tree) {
                            sides = {true, false};
                        } else if (outer_ends) {
                            sides = {true};
                        } else {
                            sides = {false};
                        }
                        std::size_t total_hubs_tried = 0;
                        const std::size_t max_total_hubs = static_cast<std::size_t>(constants::escape_max_total_hubs.value);
                        for (const bool escape_ends : sides) {
                            if (laid || total_hubs_tried >= max_total_hubs) break;
                            const std::size_t pad_face = escape_ends ? ends_face : tree_face;
                            const Point pad_pt = escape_ends ? ends_pt : tree_pt;
                            const std::vector<std::size_t>& small_side = escape_ends ? ends : capable_tree;
                            const std::vector<std::size_t>& far_side = escape_ends ? capable_tree : ends;
                            Point far_pt = job.terminals[pick].centre;
                            for (const std::size_t fid : far_side)
                                if (world.present(fid)) {
                                    far_pt = centre_of(world.item(fid));
                                    break;
                                }
                            std::vector<std::size_t> target_layers;
                            const std::size_t opp_outer = pad_face == 0 ? b.rules.layers.size() - 1 : std::size_t{0};
                            if (opp_outer != pad_face && b.routable(job.net, opp_outer)) target_layers.push_back(opp_outer);
                            for (std::size_t l = 0; l < b.rules.layers.size(); ++l)
                                if (l != pad_face && l != opp_outer && b.rules.layers[l].kind == LayerKind::signal && b.routable(job.net, l))
                                    target_layers.push_back(l);
                            const std::size_t cols = static_cast<std::size_t>(std::ceil(std::sqrt(static_cast<double>(gang_need))));
                            const std::size_t rows = (gang_need + cols - 1) / cols;
                            std::vector<std::pair<std::size_t, std::size_t>> shapes;
                            const auto add_shape = [&](std::size_t c, std::size_t r) {
                                for (const auto& s : shapes)
                                    if (s.first == c && s.second == r) return;
                                shapes.emplace_back(c, r);
                            };
                            if (gang_need < static_cast<std::size_t>(small_pad_linear_gang_max.value)) {
                                add_shape(gang_need, 1);
                                add_shape(1, gang_need);
                                add_shape(cols, rows);
                            } else {
                                add_shape(cols, rows);
                                add_shape(rows, cols);
                                if (gang_need <= static_cast<std::size_t>(small_pad_linear_gang_max.value)) {
                                    add_shape(gang_need, 1);
                                    add_shape(1, gang_need);
                                }
                            }
                            const double v_pitch = static_cast<double>(vk.drill + b.rules.hole_spacing);
                            for (const std::size_t dst_layer : target_layers) {
                                if (laid || total_hubs_tried >= max_total_hubs) break;
                                std::size_t exhausted_hubs_on_layer = 0;
                                const Nm w_pad = std::max({nc.track, net_entry.min_track, esc_loaded.min_track,
                                                           b.rules.layers[pad_face].copper > 0 ? width_for(esc_loaded.amps, b.rules.layers[pad_face].copper, false) : Nm{0}});
                                const Nm w_dst = std::max({nc.track, net_entry.min_track, esc_loaded.min_track,
                                                           b.rules.layers[dst_layer].copper > 0 ? width_for(esc_loaded.amps, b.rules.layers[dst_layer].copper, dst_layer > 0 && dst_layer + 1 < b.rules.layers.size()) : Nm{0}});
                                const Nm r_dst = std::max((w_dst + 1) / 2, vk.pad / 2);
                                const auto sp1_radius = [&](Point hub, Point vp) {
                                    const Nm carry_w = carry_width(b, Item{ItemKind::track, job.net, pad_face, pad_face, capsule(hub, vp, (w_pad + 1) / 2), 0, {}, 0}, esc_loaded.amps);
                                    const Nm spoke_w = carry_w > 0 ? std::min(w_pad, carry_w) : w_pad;
                                    return std::max((spoke_w + 1) / 2, vk.pad / 2);
                                };
                                const Nm dam = static_cast<Nm>(constants::pad_mask_dam.value);
                                const Nm vip_in = esc_loaded.strict_dam ? static_cast<Nm>(constants::vip_edge_inset.value) : Nm{0};
                                const Nm scan_step = std::max(setup.search.pitch * 2, vk.pad);
                                const Nm max_esc = static_cast<Nm>(small_pad_escape_reach.value);
                                struct BundleCand {
                                    double score = 0;
                                    Point hub{};
                                };
                                const auto try_ring = [&](Nm min_r, Nm max_r, Nm step_nm, bool exclusive_min, std::size_t site_cap,
                                                          const std::vector<Point>& offsets) {
                                    std::vector<BundleCand> cands;
                                    const std::int64_t span_n = max_r / std::max<Nm>(1, step_nm);
                                    for (std::int64_t gy = -span_n; gy <= span_n; ++gy)
                                        for (std::int64_t gx = -span_n; gx <= span_n; ++gx) {
                                            if (!b.rules.pad_vias && gx == 0 && gy == 0) continue;
                                            const Point hub{pad_pt.x + static_cast<Nm>(gx) * step_nm, pad_pt.y + static_cast<Nm>(gy) * step_nm};
                                            const double d_pad = length_of(pad_pt, hub);
                                            if ((exclusive_min ? d_pad <= static_cast<double>(min_r) : d_pad < static_cast<double>(min_r)) ||
                                                d_pad > static_cast<double>(max_r))
                                                continue;
                                            bool ok = true;
                                            for (const Point& off : offsets) {
                                                const Point vp{hub.x + off.x, hub.y + off.y};
                                                const Item v_it = via(b, job.net, vp);
                                                if (!within(v_it.shape, b.outline, b.rules.edge_clearance) || world.conflict(v_it) ||
                                                    !world.has_pad_mask_dam(v_it, dam, vip_in) || !via_vip_inset_ok(world, v_it)) {
                                                    ok = false;
                                                    break;
                                                }
                                                if (vp != hub) {
                                                    const Item sp1{ItemKind::track, job.net, pad_face, pad_face, capsule(hub, vp, sp1_radius(hub, vp)), 0, {}, 0};
                                                    const Item sp2{ItemKind::track, job.net, dst_layer, dst_layer, capsule(hub, vp, r_dst), 0, {}, 0};
                                                    if (!within(sp1.shape, b.outline, b.rules.edge_clearance) || world.conflict(sp1) || track_crosses_split(b, sp1) ||
                                                        !within(sp2.shape, b.outline, b.rules.edge_clearance) || world.conflict(sp2) || track_crosses_split(b, sp2)) {
                                                        ok = false;
                                                        break;
                                                    }
                                                }
                                            }
                                            if (ok) cands.push_back({d_pad + length_of(hub, far_pt) / 2.0, hub});
                                        }
                                    std::sort(cands.begin(), cands.end(), [](const BundleCand& a, const BundleCand& b_c) { return a.score < b_c.score; });
                                    std::vector<Point> picked_hubs;
                                    for (const BundleCand& bc : cands) {
                                        if (picked_hubs.size() >= site_cap) break;
                                        if (std::any_of(picked_hubs.begin(), picked_hubs.end(), [&](Point h) { return length_of(h, bc.hub) < 2.0 * static_cast<double>(vk.pad); }))
                                            continue;
                                        std::vector<Item> gang_vias;
                                        gang_vias.reserve(offsets.size());
                                        for (const Point& off : offsets) gang_vias.push_back(via(b, job.net, {bc.hub.x + off.x, bc.hub.y + off.y}));
                                        if (!world.pours_admit_group(gang_vias)) continue;
                                        picked_hubs.push_back(bc.hub);
                                    }
                                    for (const Point hub : picked_hubs) {
                                        if (total_hubs_tried >= max_total_hubs || exhausted_hubs_on_layer >= 2) break;
                                        ++total_hubs_tried;
                                        const std::size_t esc_mark = world.mark();
                                        std::vector<std::size_t> bundle_ids;
                                        double bundle_len = 0.0;
                                        Nm bundle_least = 0;
                                        bool bundle_ok = true;
                                        std::vector<Item> bundle_vias;
                                        bundle_vias.reserve(offsets.size());
                                        for (const Point& off : offsets) {
                                            const Point vp{hub.x + off.x, hub.y + off.y};
                                            if (vp != hub) {
                                                const Nm r_sp1 = sp1_radius(hub, vp);
                                                const Item sp1{ItemKind::track, job.net, pad_face, pad_face, capsule(hub, vp, r_sp1), 0, {}, 0};
                                                const Item sp2{ItemKind::track, job.net, dst_layer, dst_layer, capsule(hub, vp, r_dst), 0, {}, 0};
                                                if (world.conflict(sp1) || world.conflict(sp2)) {
                                                    bundle_ok = false;
                                                    break;
                                                }
                                                bundle_ids.push_back(world.add(sp1));
                                                bundle_ids.push_back(world.add(sp2));
                                                bundle_len += 2.0 * length_of(hub, vp);
                                                const Nm lw = 2 * std::min(r_sp1, r_dst);
                                                bundle_least = bundle_least == 0 ? lw : std::min(bundle_least, lw);
                                            }
                                            const Item v_it = via(b, job.net, vp);
                                            if (world.conflict(v_it) || !world.via_connects_plane(v_it)) {
                                                bundle_ok = false;
                                                break;
                                            }
                                            bundle_vias.push_back(v_it);
                                        }
                                        if (bundle_ok && !world.pours_admit_group(bundle_vias)) bundle_ok = false;
                                        if (bundle_ok) {
                                            for (const Item& v_it : bundle_vias) {
                                                if (world.conflict(v_it)) {
                                                    bundle_ok = false;
                                                    break;
                                                }
                                                bundle_ids.push_back(world.add(v_it));
                                            }
                                        }
                                        if (!bundle_ok) {
                                            world.rollback(esc_mark);
                                            continue;
                                        }
                                        bool touches_small = false;
                                        for (const std::size_t sid : small_side) {
                                            if (!world.present(sid)) continue;
                                            const Item& si = world.item(sid);
                                            for (const std::size_t bid : bundle_ids) {
                                                if (!world.present(bid)) continue;
                                                const Item& bi = world.item(bid);
                                                if (bi.first <= pad_face && bi.last >= pad_face && si.first <= pad_face && si.last >= pad_face &&
                                                    touching(si.shape, bi.shape)) {
                                                    touches_small = true;
                                                    break;
                                                }
                                            }
                                            if (touches_small) break;
                                        }
                                        SearchResult leg1;
                                        std::vector<std::size_t> leg1_ids;
                                        if (!touches_small) {
                                            SearchSetup esc_s = esc_loaded;
                                            esc_s.surface = true;
                                            esc_s.narrowest = true;
                                            esc_s.need_blockers = false;
                                            esc_s.budget = std::min(esc_s.budget, static_cast<std::size_t>(constants::probe_budget.value));
                                            esc_s.margin = std::min(esc_s.margin, 2 * max_esc);
                                            leg1 = find_path(world, esc_s, job.net, small_side, bundle_ids);
                                            opened += leg1.opened;
                                            Refusal ref1;
                                            if (!leg1.path || !foreign(leg1).empty() || !commit(world, *leg1.path, leg1_ids, ref1)) {
                                                world.rollback(esc_mark);
                                                continue;
                                            }
                                        }
                                        SearchSetup far_planar = esc_loaded;
                                        far_planar.surface = true;
                                        far_planar.narrowest = true;
                                        far_planar.need_blockers = false;
                                        far_planar.budget = std::min(far_planar.budget, static_cast<std::size_t>(constants::escape_leg_budget.value));
                                        SearchResult leg2;
                                        std::vector<std::size_t> leg2_ids;
                                        bool leg2_ok = lay_jointly(world, far_planar, [&](const SearchSetup& wanted) {
                                            SearchResult r = find_path(world, wanted, job.net, bundle_ids, far_side);
                                            opened += r.opened;
                                            return r;
                                        }, leg2, false, leg2_ids, [&](const SearchResult& laid_res) { return foreign(laid_res).empty(); }, false, nullptr, load_floor, std::size_t{2});
                                        if (!leg2_ok && !leg2.spurned && (!leg2.path || !foreign(leg2).empty())) {
                                            leg2_ids.clear();
                                            SearchSetup far_multi = esc_loaded;
                                            far_multi.narrowest = true;
                                            far_multi.need_blockers = false;
                                            far_multi.budget = std::min(far_multi.budget, static_cast<std::size_t>(constants::escape_leg_budget.value));
                                            leg2_ok = lay_jointly(world, far_multi, [&](const SearchSetup& wanted) {
                                                SearchResult r = find_path(world, wanted, job.net, bundle_ids, far_side);
                                                opened += r.opened;
                                                return r;
                                            }, leg2, false, leg2_ids, [&](const SearchResult& laid_res) { return foreign(laid_res).empty(); }, false, nullptr, load_floor, std::size_t{2});
                                        }
                                        if (!leg2_ok || !leg2.path || !foreign(leg2).empty()) {
                                            const bool leg2_exhausted = leg2.exhausted;
                                            world.rollback(esc_mark);
                                            if (leg2_exhausted && ++exhausted_hubs_on_layer >= 2) break;
                                            continue;
                                        }
                                        std::vector<std::size_t> all_esc = bundle_ids;
                                        all_esc.insert(all_esc.end(), leg1_ids.begin(), leg1_ids.end());
                                        all_esc.insert(all_esc.end(), leg2_ids.begin(), leg2_ids.end());
                                        if (!load_of(world, all_esc, BranchCluster::growing, load_floor).sound) {
                                            world.rollback(esc_mark);
                                            continue;
                                        }
                                        Path merged_path;
                                        merged_path.length = bundle_len + (leg1.path ? leg1.path->length : 0.0) + leg2.path->length;
                                        merged_path.vias = gang_need + (leg1.path ? leg1.path->vias : std::size_t{0}) + leg2.path->vias;
                                        Nm lw = bundle_least;
                                        for (const Nm cand_w : {leg1.path ? leg1.path->least_width : Nm{0}, leg2.path->least_width})
                                            if (cand_w > 0) lw = lw == 0 ? cand_w : std::min(lw, cand_w);
                                        merged_path.least_width = lw;
                                        for (const std::size_t eid : all_esc) merged_path.items.push_back(world.item(eid));
                                        found.path = std::move(merged_path);
                                        added = std::move(all_esc);
                                        laid = true;
                                        return true;
                                    }
                                    return false;
                                };
                                const std::size_t max_sites = static_cast<std::size_t>(small_pad_escape_sites.value);
                                for (const bool outer_ring : {false, true}) {
                                    if (laid || total_hubs_tried >= max_total_hubs || exhausted_hubs_on_layer >= 2) break;
                                    const Nm ring_min = outer_ring ? max_esc : (b.rules.pad_vias ? Nm{0} : vk.pad);
                                    const Nm ring_max = outer_ring ? 2 * max_esc : max_esc;
                                    const Nm ring_step = outer_ring ? 2 * scan_step : scan_step;
                                    const std::size_t ring_cap = outer_ring ? std::max<std::size_t>(1, max_sites / 2) : max_sites;
                                    for (const auto& [scols, srows] : shapes) {
                                        if (laid || total_hubs_tried >= max_total_hubs || exhausted_hubs_on_layer >= 2) break;
                                        std::vector<Point> offsets;
                                        for (std::size_t vi = 0; vi < gang_need; ++vi) {
                                            const double ax = (static_cast<double>(vi % scols) - static_cast<double>(scols - 1) / 2.0) * v_pitch;
                                            const double ay = (static_cast<double>(vi / scols) - static_cast<double>(srows - 1) / 2.0) * v_pitch;
                                            offsets.push_back({static_cast<Nm>(std::llround(ax)), static_cast<Nm>(std::llround(ay))});
                                        }
                                        try_ring(ring_min, ring_max, ring_step, outer_ring, ring_cap, offsets);
                                    }
                                }
                            }
                        }
                    }
                };
                if (!laid) try_small_pad_escape(loaded);
                if (!laid && balanced && pick_carried > 0.0 && pick_carried < loaded.amps) {
                    SearchSetup esc_loaded = loaded;
                    esc_loaded.amps = pick_carried;
                    esc_loaded.min_track = (net_entry.bulk && pick_carried >= constants::power_redundant_via_amps.value)
                                               ? std::max(net_entry.min_track, static_cast<Nm>(constants::bulk_rail_min_track.value))
                                               : net_entry.min_track;
                    if (gang_need_for(esc_loaded) < gang_need_for(loaded)) try_small_pad_escape(esc_loaded);
                }
                if (!laid && bulk_gang) {
                    through.narrowest = true;
                    through.allow_single_bulk_via = true;
                    goals_now = goals_for(through.amps);
                    SearchResult single_slim = seek(through);
                    if (settle(through, single_slim)) {
                        found = std::move(single_slim);
                        laid = true;
                    }
                }
                if (!laid) {
                    if (record_failure) {
                        const SearchResult& probed = fewer ? slim : found;
                        const std::vector<int> through_nets = foreign(probed);
                        const std::string goal = world.item(job.terminals[pick].items.front()).owner;
                        std::string joined_at;
                        for (const std::size_t id : tree)
                            if (world.item(id).kind == ItemKind::pad && joined_at.empty()) joined_at = world.item(id).owner;
                        const std::string ends_named = joined_at.empty() ? goal : goal + " and " + joined_at;
                        state.outcome.failure += (state.outcome.failure.empty() ? "" : "; ") +
                                                 (spent ? "search budget spent between " + ends_named
                                                  : walled ? goal + " cannot leave, its search ending where it is enclosed"
                                                  : fenced && !joined_at.empty() ? "the copper already joined at " + joined_at + " cannot leave toward " + goal + ", its search ending where it is enclosed"
                                                           : "no path between " + ends_named) +
                                                 spurned_note(spurned || slim.spurned);
                        const std::size_t gang = loaded.amps > 0 ? vias_for(loaded.amps, world.board().rules.vias[world.board().rules.classes[world.board().nets[static_cast<std::size_t>(job.net)].net_class].via].drill) : 1;
                        if (gang > 1)
                            state.outcome.failure += ", where any layer change of its " + std::to_string(loaded.amps) + " A needs " + std::to_string(gang) + " vias side by side";
                        state.outcome.spent = state.outcome.spent || spent;
                        if (!through_nets.empty()) {
                            for (const std::size_t id : probed.crossed)
                                if (world.present(id) && world.item(id).net != job.net) state.wall_items.push_back(id);
                            for (const int net : through_nets)
                                if (std::find(crossers.begin(), crossers.end(), net) == crossers.end()) crossers.push_back(net);
                            state.through = probed.path;
                            state.outcome.failure += ", shut in by the copper of";
                            for (const int net : through_nets) state.outcome.failure += " " + world.board().nets[static_cast<std::size_t>(net)].name;
                        } else {
                            state.outcome.spent = state.outcome.spent || slim.exhausted;
                            state.outcome.failure += slim.exhausted ? ", and no way found even through routed copper before the budget was spent" : ", shut in by parts and fixed copper alone";
                            Point wall_focus = job.terminals[pick].centre;
                            if ((spent || slim.exhausted) && !reached.empty()) {
                                wall_focus = reached.front();
                                double best_d = length_of(wall_focus, job.terminals[pick].centre);
                                for (const Point& rp : reached) {
                                    const double d = length_of(rp, job.terminals[pick].centre);
                                    if (d < best_d) {
                                        best_d = d;
                                        wall_focus = rp;
                                    }
                                }
                            }
                            note_walls(world, shut ? wall : found.blockers, fixed, job.net, wall_focus, tally, state.wall_items);
                            if (!shut && !slim.blockers.empty())
                                note_walls(world, slim.blockers, fixed, job.net, wall_focus, tally, state.wall_items);
                        }
                    }
                    return false;
                }
            }
            ++state.outcome.joined;
            state.outcome.length += found.path->length;
            state.outcome.vias += found.path->vias;
            state.outcome.least_width = state.outcome.least_width == 0 ? found.path->least_width : std::min(state.outcome.least_width, found.path->least_width);
            state.items.insert(state.items.end(), added.begin(), added.end());
            state.paths.push_back({added, found.path->length, found.path->vias});
            tree.insert(tree.end(), added.begin(), added.end());
            for (const std::size_t member : pick_members) {
                tree.insert(tree.end(), job.terminals[member].items.begin(), job.terminals[member].items.end());
                tree.insert(tree.end(), stubbed[member].begin(), stubbed[member].end());
                connected[member] = 1;
                reached.push_back(job.terminals[member].centre);
            }
            tree.insert(tree.end(), group.begin(), group.end());
            if (rejoining) {
                for (std::size_t index = 0; index < job.terminals.size(); ++index) {
                    if (connected[index] || !std::binary_search(group.begin(), group.end(), job.terminals[index].items.front())) continue;
                    connected[index] = 1;
                    reached.push_back(job.terminals[index].centre);
                }
            }
            return true;
        };
        for (std::size_t link = 0; !senses_only && link + 1 < plain; ++link) {
            std::size_t pick = job.terminals.size();
            double nearest = 0;
            for (std::size_t index = 0; index < job.terminals.size(); ++index) {
                if (joined[index] || reached.empty()) continue;
                double distance = length_of(reached.front(), job.terminals[index].centre);
                for (const Point& from : reached) distance = std::min(distance, length_of(from, job.terminals[index].centre));
                if (pick == job.terminals.size() || carried[index] > carried[pick] || (carried[index] == carried[pick] && distance < nearest)) {
                    pick = index;
                    nearest = distance;
                }
            }
            if (pick == job.terminals.size()) break;
            std::vector<std::size_t> group;
            std::vector<std::size_t> pick_members{pick};
            if (expand_group) {
                group = held(pick);
                for (std::size_t index = 0; index < job.terminals.size(); ++index)
                    if (index != pick && !joined[index] && std::binary_search(group.begin(), group.end(), job.terminals[index].items.front()))
                        pick_members.push_back(index);
            }
            double tree_fed = 0, tree_drawn = 0;
            double rem_unjoined = 0, rem_fed = 0, rem_drawn = 0;
            for (std::size_t index = 0; index < job.terminals.size(); ++index) {
                if (connected[index]) {
                    tree_fed += fed_of[index];
                    tree_drawn += drawn_of[index];
                }
                if (!joined[index]) {
                    rem_unjoined += carried[index];
                    rem_fed += fed_of[index];
                    rem_drawn += drawn_of[index];
                }
            }
            double pick_fed = 0, pick_drawn = 0;
            for (const std::size_t member : pick_members) {
                pick_fed += fed_of[member];
                pick_drawn += drawn_of[member];
                joined[member] = 1;
            }
            const double pick_carried = std::max(pick_fed, pick_drawn);
            SearchSetup loaded = setup.search;
            const bool both_sides = fed > 0.0 && drawn > 0.0;
            const bool covers_pick = (pick_drawn > 0.0 && pick_fed == 0.0 && tree_fed >= pick_drawn && tree_drawn > 0.0) ||
                                     (pick_fed > 0.0 && pick_drawn == 0.0 && tree_drawn >= pick_fed && tree_fed > 0.0);
            if (whole <= 0.0) {
                loaded.amps = 0.0;
            } else if (!both_sides || !balanced) {
                loaded.amps = whole;
            } else if (pick_carried == 0.0) {
                loaded.amps = 0.0;
            } else if (covers_pick && pick_carried < whole) {
                loaded.amps = std::min(whole, pick_carried);
            } else if (rem_fed > 0.0 && rem_drawn > 0.0) {
                loaded.amps = whole;
            } else {
                loaded.amps = balanced ? std::min(whole, rem_unjoined) : std::min(whole, std::max(pick_carried, rem_unjoined));
            }
            const bool small_single_tap = !expand_group && pick_members.size() == 1 && job.terminals[pick].items.size() == 1 &&
                                          pick_carried < low_tap_a;
            if (net_entry.bulk && !(small_single_tap && loaded.amps < low_tap_a) &&
                (loaded.amps >= constants::power_redundant_via_amps.value || (link == 0 && (pick_carried > 0.0 || whole <= 0.0)))) {
                loaded.min_track = std::max(loaded.min_track, static_cast<Nm>(constants::bulk_rail_min_track.value));
            }
            if (!net_entry.layers.empty() && net_entry.min_track > 0 && pick_carried > 0.0 && (tree_fed > 0.0 || tree_drawn > 0.0)) {
                const auto term_pad_span = [&](std::size_t term_idx) -> Nm {
                    Nm best = 0;
                    for (const std::size_t id : job.terminals[term_idx].items) {
                        const Box bound = world.item(id).shape.bound();
                        best = std::max(best, std::min(bound.x1 - bound.x0, bound.y1 - bound.y0));
                    }
                    return best;
                };
                Nm tree_span = 0;
                for (std::size_t index = 0; index < job.terminals.size(); ++index)
                    if (connected[index] && carried[index] > 0.0) tree_span = std::max(tree_span, term_pad_span(index));
                Nm pick_span = 0;
                for (const std::size_t member : pick_members)
                    if (carried[member] > 0.0) pick_span = std::max(pick_span, term_pad_span(member));
                const Nm sw_cap = tree_span > 0 && pick_span > 0 ? std::min(tree_span, pick_span) : std::max(tree_span, pick_span);
                const Nm sw_target = sw_cap > 0 ? std::min(static_cast<Nm>(constants::sw_trunk_min_track.value), sw_cap)
                                                : static_cast<Nm>(constants::sw_trunk_min_track.value);
                loaded.min_track = std::max({loaded.min_track, net_entry.min_track, sw_target});
            }
            std::vector<std::size_t> ends = expand_group ? group : job.terminals[pick].items;
            if (!expand_group && !stubbed[pick].empty()) ends.insert(ends.end(), stubbed[pick].begin(), stubbed[pick].end());
            if (!try_connect_pick(pick, pick_members, group, ends, loaded, nearest, pick_carried, small_single_tap, true)) {
                if (setup.fail_fast_only && !setup.only.empty() && !setup.negotiate && crossers.empty() && !state.outcome.spent) {
                    deferred_retries.clear();
                    break;
                }
                if (balanced && loaded.amps > pick_carried && pick_carried > 0.0 && !part_of_term(pick).empty()) {
                    deferred_retries.push_back({pick, std::move(pick_members), std::move(group), std::move(ends), loaded, pick_carried, small_single_tap, part_of_term(pick)});
                }
            }
        }
        if (!senses_only && balanced && !deferred_retries.empty()) {
            for (const DeferredPick& dp : deferred_retries) {
                if (connected[dp.pick] || reached.empty()) continue;
                bool sibling_connected = false;
                for (std::size_t idx = 0; idx < job.terminals.size(); ++idx) {
                    if (connected[idx] && part_of_term(idx) == dp.part) {
                        sibling_connected = true;
                        break;
                    }
                }
                if (!sibling_connected) continue;
                double retry_nearest = length_of(reached.front(), job.terminals[dp.pick].centre);
                for (const Point& from : reached) retry_nearest = std::min(retry_nearest, length_of(from, job.terminals[dp.pick].centre));
                SearchSetup retry_loaded = setup.search;
                retry_loaded.amps = dp.pick_carried;
                if (net_entry.bulk && !(dp.small_single_tap && retry_loaded.amps < low_tap_a) &&
                    retry_loaded.amps >= constants::power_redundant_via_amps.value) {
                    retry_loaded.min_track = std::max(retry_loaded.min_track, static_cast<Nm>(constants::bulk_rail_min_track.value));
                }
                if (!net_entry.layers.empty() && net_entry.min_track > 0 && dp.pick_carried > 0.0) {
                    retry_loaded.min_track = std::max(retry_loaded.min_track, dp.loaded.min_track);
                }
                if (try_connect_pick(dp.pick, dp.pick_members, dp.group, dp.ends, retry_loaded, retry_nearest, dp.pick_carried, dp.small_single_tap, false)) {
                    if (state.outcome.joined >= state.outcome.links) state.outcome.failure.clear();
                }
            }
        }
    }
    std::vector<std::pair<double, int>> ranked;
    for (const auto& [net, away] : tally) ranked.emplace_back(away, net);
    std::sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) { return a.first != b.first ? a.first < b.first : a.second < b.second; });
    state.walls = crossers;
    state.crossing = crossers.size();
    for (const auto& entry : ranked)
        if (std::find(state.walls.begin(), state.walls.end(), entry.second) == state.walls.end()) state.walls.push_back(entry.second);
}

Nm stub_floor_width(const Board& board, const NetClass& entry) {
    return std::max(board.rules.least_track, std::min(entry.track, static_cast<Nm>(constants::min_stub_floor.value)));
}

Nm stub_floor_of(const Board& board, int net) {
    if (net == no_net) return board.rules.least_track;
    return stub_floor_width(board, board.rules.classes[board.nets[static_cast<std::size_t>(net)].net_class]);
}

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

struct Stubs {
    std::size_t laid = 0, inward = 0, drilled = 0;
};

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

namespace {

struct Resumed {
    std::vector<std::size_t> kept;
    std::vector<std::string> lifted;
};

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

struct NetAudit {
    const World& world;
    const Board& board;
    State& state;
    int net = no_net;
    std::size_t fixed_count = 0;
    std::size_t term_count = 0;
    Nm via_drill = 0;
    const NetClass& entry;
    std::set<std::size_t> coupled_ids;
    std::vector<std::size_t> owned;
    std::vector<char> was_plane_done, was_holes_ok, was_cluster_holes_ok, was_load_sound, tap_connected;
    std::vector<std::size_t> comp_before;
    std::vector<std::string> tap_owner;
    std::vector<std::size_t> active_taps;
    std::unordered_map<std::size_t, std::vector<std::size_t>> item_terms;
    std::size_t total_stated = 0;
    bool has_load = false;
    bool was_pour_ok = false;

    static bool compatible(const Item& self, const Item& other) {
        if (other.kind == ItemKind::pad) return true;
        if (self.sense) return other.sense && other.owner == self.owner;
        return !other.sense;
    }

    NetAudit(const World& w, State& s)
        : world(w),
          board(w.board()),
          state(s),
          net(s.job.net),
          fixed_count(board.fixed.size()),
          term_count(s.job.terminals.size()),
          entry(board.rules.classes[board.nets[static_cast<std::size_t>(net)].net_class]),
          was_plane_done(term_count, 0),
          was_holes_ok(term_count, 0),
          was_cluster_holes_ok(term_count, 0),
          was_load_sound(term_count, 0),
          tap_connected(term_count, 0),
          comp_before(term_count, 0),
          tap_owner(term_count) {
        via_drill = board.rules.vias[entry.via].drill;
        std::set<std::size_t> seen;
        for (const State::Laid& laid : state.paths)
            if (laid.coupled) {
                const std::vector<std::size_t>& protected_ids = laid.trunk_items.empty() ? laid.items : laid.trunk_items;
                coupled_ids.insert(protected_ids.begin(), protected_ids.end());
            }
        const auto add_owned = [&](const std::vector<std::size_t>& ids) {
            for (const std::size_t id : ids)
                if (id >= fixed_count && world.present(id) && seen.insert(id).second) owned.push_back(id);
        };
        for (const std::vector<std::size_t>& stub : state.stubs) add_owned(stub);
        for (const std::vector<std::size_t>& drop : state.drops) add_owned(drop);
        for (const std::vector<std::size_t>& sense : state.sensed) add_owned(sense);
        for (const State::Laid& laid : state.paths) add_owned(laid.items);
        add_owned(state.items);
        if (owned.empty()) return;
        for (const Terminal& terminal : state.job.terminals)
            for (const std::size_t pid : terminal.items) {
                const BranchNode node = branch_node(board, board.fixed[pid], pads_named(board, board.fixed[pid]));
                if (node.fed > 0 || node.drawn > 0) has_load = true;
            }
        for (std::size_t t = 0; t < term_count; ++t) {
            if (t >= state.taps.size() || state.taps[t].empty()) continue;
            tap_owner[t] = board.fixed[state.job.terminals[t].items.front()].owner;
            for (const std::size_t pid : state.job.terminals[t].items)
                if (board.taps.count(board.fixed[pid].owner) != 0) {
                    tap_owner[t] = board.fixed[pid].owner;
                    break;
                }
            tap_connected[t] = sense_reaches_tap(world, net, state.job.terminals[t].items, state.taps[t], tap_owner[t]) ? 1 : 0;
            if (tap_connected[t]) active_taps.push_back(t);
        }
        if (state.job.plane) {
            total_stated = total_stated_pads_on_net(board, net);
            was_pour_ok = world.pour_holds(net);
            for (std::size_t t = 0; t < term_count; ++t) {
                if (t < state.taps.size() && !state.taps[t].empty()) continue;
                if (t < state.done.size() && state.done[t] && reaches_own_plane(world, net, state.job.terminals[t].items)) {
                    was_plane_done[t] = 1;
                    const std::vector<std::size_t> reach = copper_from(world, net, state.job.terminals[t].items);
                    for (const std::size_t id : reach) item_terms[id].push_back(t);
                    const bool leaning = t < state.leans.size() && state.leans[t] != 0;
                    const double amps = t < state.amps.size() ? state.amps[t] : 0;
                    if (!leaning && amps > 0) {
                        std::size_t holes = 0;
                        for (const std::size_t id : reach)
                            if (world.item(id).kind == ItemKind::via && stands_in_own_plane(board, world.item(id))) ++holes;
                        if (holes >= vias_for(amps, via_drill)) was_holes_ok[t] = 1;
                    }
                    if (plane_cluster_sound(world, net, state.job.terminals[t].items, total_stated)) was_cluster_holes_ok[t] = 1;
                    if (has_load) {
                        std::vector<std::size_t> routed;
                        for (const std::size_t id : reach)
                            if (id >= fixed_count) routed.push_back(id);
                        if (routed.empty() || load_of(world, routed, BranchCluster::finished).sound) was_load_sound[t] = 1;
                    }
                }
            }
        } else {
            comp_before = compute_components();
            if (has_load) {
                std::set<std::size_t> checked;
                for (std::size_t t = 0; t < term_count; ++t) {
                    if (comp_before[t] != t) continue;
                    const std::vector<std::size_t> reach = copper_from(world, net, state.job.terminals[t].items);
                    std::vector<std::size_t> routed;
                    for (const std::size_t id : reach)
                        if (id >= fixed_count && checked.insert(id).second) routed.push_back(id);
                    if (routed.empty() || load_of(world, routed, BranchCluster::finished).sound) was_load_sound[t] = 1;
                }
            }
        }
    }

    std::vector<std::size_t> compute_components() const {
        std::vector<std::size_t> comp(term_count, term_count);
        for (std::size_t t = 0; t < term_count; ++t) {
            if (comp[t] != term_count) continue;
            const std::vector<std::size_t> reach = copper_from(world, net, state.job.terminals[t].items);
            for (std::size_t u = t; u < term_count; ++u)
                if (comp[u] == term_count && std::binary_search(reach.begin(), reach.end(), state.job.terminals[u].items.front())) comp[u] = t;
        }
        return comp;
    }

    void inherit_terms(std::size_t old_id, const std::vector<std::size_t>& new_ids) {
        if (!state.job.plane || new_ids.empty()) return;
        const auto it = item_terms.find(old_id);
        if (it == item_terms.end()) return;
        const std::vector<std::size_t> terms = it->second;
        for (const std::size_t nid : new_ids) {
            std::vector<std::size_t>& dst = item_terms[nid];
            for (const std::size_t t : terms)
                if (std::find(dst.begin(), dst.end(), t) == dst.end()) dst.push_back(t);
        }
    }

    bool plane_terminal_sound(std::size_t t) const {
        if (!was_plane_done[t]) return true;
        const std::vector<std::size_t> reach = copper_from(world, net, state.job.terminals[t].items);
        const bool hits_plane = std::any_of(reach.begin(), reach.end(), [&](std::size_t id) {
            const Item& item = world.item(id);
            return item.kind == ItemKind::via ? stands_in_own_plane(board, item) : on_own_plane(board, item);
        });
        if (!hits_plane) return false;
        if (was_holes_ok[t]) {
            const double amps = t < state.amps.size() ? state.amps[t] : 0;
            std::size_t holes = 0;
            for (const std::size_t id : reach)
                if (world.item(id).kind == ItemKind::via && stands_in_own_plane(board, world.item(id))) ++holes;
            if (holes < vias_for(amps, via_drill)) return false;
        }
        if (was_cluster_holes_ok[t] && !plane_cluster_sound(world, net, state.job.terminals[t].items, total_stated)) return false;
        if (was_pour_ok && !world.pour_holds(net)) return false;
        if (was_load_sound[t]) {
            std::vector<std::size_t> routed;
            for (const std::size_t id : reach)
                if (id >= fixed_count) routed.push_back(id);
            if (!routed.empty() && !load_of(world, routed, BranchCluster::finished).sound) return false;
        }
        return true;
    }

    bool net_sound_for(const std::vector<std::size_t>& affected_ids) const {
        for (const std::size_t t : active_taps)
            if (!sense_reaches_tap(world, net, state.job.terminals[t].items, state.taps[t], tap_owner[t])) return false;
        if (!state.job.plane) return net_sound();
        std::vector<std::size_t> terms;
        const auto add_terms = [&](std::size_t id) {
            const auto it = item_terms.find(id);
            if (it == item_terms.end()) return;
            for (const std::size_t t : it->second)
                if (std::find(terms.begin(), terms.end(), t) == terms.end()) terms.push_back(t);
        };
        for (const std::size_t aid : affected_ids) {
            add_terms(aid);
            if (aid < world.size()) {
                world.each_meeting(world.item(aid), [&](std::size_t other_id) {
                    if (world.item(other_id).net == net) add_terms(other_id);
                });
            }
        }
        if (terms.empty()) return net_sound();
        for (const std::size_t t : terms)
            if (!plane_terminal_sound(t)) return false;
        return true;
    }

    bool net_sound() const {
        for (const std::size_t t : active_taps)
            if (!sense_reaches_tap(world, net, state.job.terminals[t].items, state.taps[t], tap_owner[t])) return false;
        if (state.job.plane) {
            if (was_pour_ok && !world.pour_holds(net)) return false;
            for (std::size_t t = 0; t < term_count; ++t)
                if (!plane_terminal_sound(t)) return false;
            return true;
        }
        if (compute_components() != comp_before) return false;
        if (has_load) {
            std::set<std::size_t> checked;
            for (std::size_t t = 0; t < term_count; ++t) {
                if (comp_before[t] != t) continue;
                const std::vector<std::size_t> reach = copper_from(world, net, state.job.terminals[t].items);
                std::vector<std::size_t> routed;
                for (const std::size_t id : reach)
                    if (id >= fixed_count && checked.insert(id).second) routed.push_back(id);
                if (was_load_sound[t] && !routed.empty() && !load_of(world, routed, BranchCluster::finished).sound) return false;
            }
        }
        return true;
    }

    void finish(const std::map<std::size_t, std::vector<std::size_t>>& replaced, const std::set<std::size_t>& gone, const std::vector<std::size_t>& extra_items) {
        std::function<void(std::size_t, std::vector<std::size_t>&, std::set<std::size_t>&)> collect =
            [&](std::size_t id, std::vector<std::size_t>& out, std::set<std::size_t>& seen_out) {
                const auto found = replaced.find(id);
                if (found != replaced.end()) {
                    for (const std::size_t child : found->second) collect(child, out, seen_out);
                    return;
                }
                if (gone.count(id) == 0 && world.present(id) && seen_out.insert(id).second) out.push_back(id);
            };
        const auto rewrite = [&](std::vector<std::size_t>& ids) {
            std::vector<std::size_t> out;
            std::set<std::size_t> seen_out;
            for (const std::size_t raw : ids) collect(raw, out, seen_out);
            ids = std::move(out);
        };
        std::vector<std::size_t> item_out;
        std::set<std::size_t> item_seen;
        for (const std::size_t raw : state.items) collect(raw, item_out, item_seen);
        for (const std::size_t raw : extra_items) collect(raw, item_out, item_seen);
        state.items = std::move(item_out);
        for (std::vector<std::size_t>& stub : state.stubs) rewrite(stub);
        for (State::Laid& laid : state.paths) {
            rewrite(laid.items);
            rewrite(laid.trunk_items);
        }
        for (std::vector<std::size_t>& drop : state.drops) rewrite(drop);
        for (std::vector<std::size_t>& sense : state.sensed) rewrite(sense);
        for (const std::size_t raw : extra_items) {
            if (gone.count(raw) != 0 || !world.present(raw)) continue;
            const Item& extra_item = world.item(raw);
            if (!extra_item.sense) continue;
            for (std::size_t t = 0; t < term_count; ++t) {
                if (tap_owner[t] != extra_item.owner) continue;
                std::vector<std::size_t>& bucket = state.job.plane ? state.drops[t] : state.sensed[t];
                if (std::find(bucket.begin(), bucket.end(), raw) == bucket.end()) bucket.push_back(raw);
                break;
            }
        }
        std::size_t live_vias = 0;
        double live_length = 0;
        for (const std::size_t id : state.items) {
            const Item& item = world.item(id);
            if (item.kind == ItemKind::via) ++live_vias;
            else if (item.kind == ItemKind::track && item.shape.count >= 2) live_length += length_of(item.shape.core[0], item.shape.core[1]);
        }
        state.outcome.vias = live_vias;
        state.outcome.length = live_length;
    }
};

std::size_t snap_via_centers(World& world, std::vector<State>& states, const std::vector<char>* filter = nullptr, std::vector<char>* changed = nullptr) {
    const Board& board = world.board();
    const std::size_t invalid = std::numeric_limits<std::size_t>::max();
    std::size_t total_snapped = 0;
    for (std::size_t s_idx = 0; s_idx < states.size(); ++s_idx) {
        if (filter && !(*filter)[s_idx]) continue;
        State& state = states[s_idx];
        if (state.job.terminals.empty()) continue;
        NetAudit audit(world, state);
        if (audit.owned.empty()) continue;
        const std::size_t net_mark = world.mark();
        std::size_t net_snapped = 0;
        std::map<std::size_t, std::vector<std::size_t>> replaced;
        std::set<std::size_t> gone;
        std::vector<std::size_t> extra_items;
        bool state_changed = false;
        std::set<std::size_t> stub_ids;
        for (const std::vector<std::size_t>& stub : state.stubs) stub_ids.insert(stub.begin(), stub.end());
        const Nm stub_snap_lim = static_cast<Nm>(constants::deg1_stub_snap_limit.value);
        const double sub_micron_lim = constants::sub_micron_seg_limit.value;
        const double sub_micron_cos = constants::sub_micron_acute_cos.value;
        std::map<std::size_t, std::size_t> owned_slot_of;
        for (std::size_t s = 0; s < audit.owned.size(); ++s)
            if (audit.owned[s] != invalid) owned_slot_of[audit.owned[s]] = s;
        const auto is_deg1_at = [&](Point pt, std::size_t self_id, std::size_t layer, const Item& ref_item) {
            const Item pt_probe{ItemKind::track, audit.net, layer, layer, disc(pt, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
            for (const std::size_t qid : world.meeting(pt_probe)) {
                if (qid == self_id) continue;
                const Item& q = world.item(qid);
                if (q.net != audit.net || q.kind == ItemKind::keepout || !NetAudit::compatible(ref_item, q) || q.first > layer || layer > q.last) continue;
                if (q.kind == ItemKind::pad && touching(disc(pt, 0), q.shape)) return false;
                if (q.kind == ItemKind::via && q.shape.core[0] == pt) return false;
                if (q.kind == ItemKind::track && q.shape.count >= 2 && (q.shape.core[0] == pt || q.shape.core[1] == pt)) return false;
            }
            return true;
        };
        const auto no_acute_vertex = [&](Point vertex, Point next_pt, std::size_t layer, const Item& ref_item, std::size_t ig1, std::size_t ig2) {
            if (vertex == next_pt) return true;
            const Item v_probe{ItemKind::track, audit.net, layer, layer, disc(vertex, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
            for (const std::size_t oid : world.meeting(v_probe)) {
                if (oid == ig1 || oid == ig2) continue;
                const Item& o = world.item(oid);
                if (o.kind != ItemKind::track || o.net != audit.net || o.first != layer || !NetAudit::compatible(ref_item, o) || o.shape.count < 2) continue;
                const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
                if (q0 == q1) continue;
                if (q0 == vertex || q1 == vertex) {
                    const Point q_other = q0 == vertex ? q1 : q0;
                    if (cross128(vertex, next_pt, q_other) != 0 && dot128(vertex, next_pt, vertex, q_other) > 0) return false;
                }
            }
            return true;
        };
        const auto covered_by_existing = [&](Point sa, Point sb, Nm need_r, std::size_t layer, const Item& ref_item, std::size_t ignore_id) {
            const Item c_probe{ItemKind::track, audit.net, layer, layer, capsule(sa, sb, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
            for (const std::size_t oid : world.meeting(c_probe)) {
                if (oid == ignore_id) continue;
                const Item& o = world.item(oid);
                if (o.kind != ItemKind::track || o.net != audit.net || o.first != layer || !NetAudit::compatible(ref_item, o) || o.shape.count < 2 || o.shape.radius < need_r) continue;
                const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
                if (q0 == q1 || cross128(q0, q1, sa) != 0 || cross128(q0, q1, sb) != 0) continue;
                if (dot128(q0, q1, q0, sa) >= 0 && dot128(q1, q0, q1, sa) >= 0 &&
                    dot128(q0, q1, q0, sb) >= 0 && dot128(q1, q0, q1, sb) >= 0)
                    return true;
            }
            return false;
        };
        const std::size_t owned_limit = audit.owned.size();
        for (std::size_t idx = 0; idx < owned_limit; ++idx) {
            const std::size_t id = audit.owned[idx];
            if (id == invalid || !world.present(id) || audit.coupled_ids.count(id) != 0) continue;
            const Item item = world.item(id);
            if (item.kind != ItemKind::track || item.shape.count < 2) continue;
            const Point p0 = item.shape.core[0], p1 = item.shape.core[1];
            if (p0 == p1) continue;
            const Nm r = item.shape.radius;
            for (std::size_t end_idx = 0; end_idx < 2; ++end_idx) {
                if (!world.present(id)) break;
                const Point end_pt = end_idx == 0 ? p0 : p1;
                const Point other_pt = end_idx == 0 ? p1 : p0;
                const Item probe{ItemKind::track, audit.net, item.first, item.first, disc(end_pt, r), 0, item.owner, 0, item.sense, 0};
                const std::vector<std::size_t> near_ids = world.meeting(probe);
                bool already_centered = false;
                bool has_via = false;
                Point vc{};
                double best_dist = 0;
                for (const std::size_t vid : near_ids) {
                    const Item& v = world.item(vid);
                    if (v.kind != ItemKind::via || v.net != audit.net || !NetAudit::compatible(item, v) || v.first > item.first || item.first > v.last) continue;
                    const Point c = v.shape.core[0];
                    if (c == end_pt) {
                        already_centered = true;
                        break;
                    }
                    const double d = length_of(end_pt, c);
                    if (d > 0 && d <= static_cast<double>(v.shape.radius + r) && (!has_via || d < best_dist)) {
                        has_via = true;
                        best_dist = d;
                        vc = c;
                    }
                }
                if (already_centered || !has_via || other_pt == vc) {
                    if (!already_centered && !has_via) {
                        bool anchored_or_connected = false;
                        bool has_pad_edge = false;
                        Point pc{};
                        double pad_dist = 0;
                        for (const std::size_t oid : near_ids) {
                            if (oid == id) continue;
                            const Item& o = world.item(oid);
                            if (o.net != audit.net || o.kind == ItemKind::keepout || !NetAudit::compatible(item, o) || o.first > item.first || item.first > o.last) continue;
                            if (o.kind == ItemKind::via && o.shape.core[0] == end_pt) {
                                anchored_or_connected = true;
                                break;
                            }
                            if (o.kind == ItemKind::track && o.shape.count >= 2 && (o.shape.core[0] == end_pt || o.shape.core[1] == end_pt)) {
                                anchored_or_connected = true;
                                break;
                            }
                            if (o.kind == ItemKind::pad) {
                                if (touching(disc(end_pt, 0), o.shape)) {
                                    anchored_or_connected = true;
                                    break;
                                }
                                if (touching(disc(end_pt, r), o.shape)) {
                                    const Point c = centre_of(o);
                                    const double d = length_of(end_pt, c);
                                    if (!has_pad_edge || d < pad_dist) {
                                        has_pad_edge = true;
                                        pad_dist = d;
                                        pc = c;
                                    }
                                }
                            }
                        }
                        if (!anchored_or_connected) {
                            const Item tip_probe{ItemKind::track, audit.net, item.first, item.first, disc(end_pt, stub_snap_lim), 0, item.owner, 0, item.sense, 0};
                            struct TipCand {
                                std::size_t oid = 0;
                                Point tip{}, other{};
                                Nm rad = 0;
                                double dist = 0;
                                bool o_mutable = false;
                                bool o_stub = false;
                            };
                            std::vector<TipCand> tip_cands;
                            for (const std::size_t oid : world.meeting(tip_probe)) {
                                if (oid == id || !world.present(oid)) continue;
                                const Item& o = world.item(oid);
                                if (o.kind != ItemKind::track || o.net != audit.net || o.first != item.first || !NetAudit::compatible(item, o) || o.shape.count < 2) continue;
                                const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
                                if (q0 == q1) continue;
                                const bool o_mut = oid >= audit.fixed_count && owned_slot_of.count(oid) != 0 && audit.coupled_ids.count(oid) == 0;
                                const bool o_st = stub_ids.count(oid) != 0 || oid < audit.fixed_count;
                                for (std::size_t qe = 0; qe < 2; ++qe) {
                                    const Point qt = qe == 0 ? q0 : q1;
                                    const Point qo = qe == 0 ? q1 : q0;
                                    const double d = length_of(end_pt, qt);
                                    if (d <= 0.0 || d > static_cast<double>(stub_snap_lim)) continue;
                                    if (!is_deg1_at(qt, oid, item.first, o)) continue;
                                    tip_cands.push_back({oid, qt, qo, o.shape.radius, d, o_mut, o_st});
                                }
                            }
                            std::sort(tip_cands.begin(), tip_cands.end(), [](const TipCand& a, const TipCand& b) {
                                if (a.o_stub != b.o_stub) return a.o_stub;
                                return a.dist < b.dist;
                            });
                            const bool self_stub = stub_ids.count(id) != 0;
                            bool snapped_tip = false;
                            for (const TipCand& tc : tip_cands) {
                                if (self_stub && tc.o_mutable && !tc.o_stub) continue;
                                const auto commit_tip_one = [&](bool replace_self, const std::vector<std::pair<Point, Point>>& segs, Nm use_r) {
                                    const std::size_t mark = world.mark();
                                    if (replace_self) world.remove(id);
                                    std::vector<std::size_t> laid;
                                    bool ok = true;
                                    for (const auto& [sa, sb] : segs) {
                                        if (sa == sb) continue;
                                        Item seg = item;
                                        seg.shape = capsule(sa, sb, use_r);
                                        if (!within(seg.shape, board.outline, board.rules.edge_clearance) || world.conflict(seg) || track_crosses_split(board, seg)) {
                                            ok = false;
                                            break;
                                        }
                                        laid.push_back(world.add(seg));
                                    }
                                    std::vector<std::size_t> affected{id};
                                    affected.insert(affected.end(), laid.begin(), laid.end());
                                    if (ok && !laid.empty() && audit.net_sound_for(affected)) {
                                        audit.inherit_terms(id, laid);
                                        if (replace_self) {
                                            replaced[id] = laid;
                                            audit.owned[idx] = invalid;
                                            owned_slot_of.erase(id);
                                            if (self_stub) {
                                                stub_ids.erase(id);
                                                stub_ids.insert(laid.begin(), laid.end());
                                            }
                                            for (const std::size_t nid : laid) {
                                                owned_slot_of[nid] = audit.owned.size();
                                                audit.owned.push_back(nid);
                                            }
                                        } else {
                                            for (const std::size_t nid : laid) {
                                                extra_items.push_back(nid);
                                                owned_slot_of[nid] = audit.owned.size();
                                                audit.owned.push_back(nid);
                                            }
                                        }
                                        ++net_snapped;
                                        state_changed = true;
                                        return true;
                                    }
                                    world.rollback(mark);
                                    return false;
                                };
                                if (other_pt != tc.tip && dot128(tc.tip, other_pt, tc.tip, tc.other) <= 0 &&
                                    no_acute_vertex(other_pt, tc.tip, item.first, item, id, invalid) &&
                                    commit_tip_one(true, {{other_pt, tc.tip}}, r)) {
                                    snapped_tip = true;
                                    break;
                                }
                                if (tc.o_mutable) {
                                    const __int128 ax = static_cast<__int128>(end_pt.x) - other_pt.x;
                                    const __int128 ay = static_cast<__int128>(end_pt.y) - other_pt.y;
                                    const __int128 bx = static_cast<__int128>(tc.tip.x) - tc.other.x;
                                    const __int128 by = static_cast<__int128>(tc.tip.y) - tc.other.y;
                                    const __int128 denom = ax * by - ay * bx;
                                    if (denom != 0) {
                                        const __int128 dx = static_cast<__int128>(tc.other.x) - other_pt.x;
                                        const __int128 dy = static_cast<__int128>(tc.other.y) - other_pt.y;
                                        const double t = static_cast<double>(dx * by - dy * bx) / static_cast<double>(denom);
                                        const Point corner{other_pt.x + static_cast<Nm>(std::llround(t * static_cast<double>(end_pt.x - other_pt.x))),
                                                           other_pt.y + static_cast<Nm>(std::llround(t * static_cast<double>(end_pt.y - other_pt.y)))};
                                        if (corner != other_pt && corner != tc.other &&
                                            length_of(corner, end_pt) <= static_cast<double>(stub_snap_lim) &&
                                            length_of(corner, tc.tip) <= static_cast<double>(stub_snap_lim) &&
                                            dot128(corner, other_pt, corner, tc.other) <= 0 &&
                                            no_acute_vertex(other_pt, corner, item.first, item, id, tc.oid) &&
                                            no_acute_vertex(tc.other, corner, item.first, world.item(tc.oid), id, tc.oid)) {
                                            const Item o_item = world.item(tc.oid);
                                            const std::size_t mark = world.mark();
                                            world.remove(id);
                                            world.remove(tc.oid);
                                            Item s1 = item;
                                            s1.shape = capsule(other_pt, corner, r);
                                            Item s2 = o_item;
                                            s2.shape = capsule(tc.other, corner, tc.rad);
                                            bool ok = within(s1.shape, board.outline, board.rules.edge_clearance) && !world.conflict(s1) && !track_crosses_split(board, s1);
                                            std::size_t nid1 = invalid, nid2 = invalid;
                                            if (ok) {
                                                nid1 = world.add(s1);
                                                ok = within(s2.shape, board.outline, board.rules.edge_clearance) && !world.conflict(s2) && !track_crosses_split(board, s2);
                                                if (ok) nid2 = world.add(s2);
                                            }
                                            if (ok && audit.net_sound_for({id, tc.oid, nid1, nid2})) {
                                                audit.inherit_terms(id, {nid1});
                                                audit.inherit_terms(tc.oid, {nid2});
                                                replaced[id] = {nid1};
                                                replaced[tc.oid] = {nid2};
                                                audit.owned[idx] = invalid;
                                                const auto o_it = owned_slot_of.find(tc.oid);
                                                if (o_it != owned_slot_of.end()) {
                                                    audit.owned[o_it->second] = invalid;
                                                    owned_slot_of.erase(o_it);
                                                }
                                                owned_slot_of.erase(id);
                                                if (self_stub) {
                                                    stub_ids.erase(id);
                                                    stub_ids.insert(nid1);
                                                }
                                                if (stub_ids.erase(tc.oid) > 0) stub_ids.insert(nid2);
                                                owned_slot_of[nid1] = audit.owned.size();
                                                audit.owned.push_back(nid1);
                                                owned_slot_of[nid2] = audit.owned.size();
                                                audit.owned.push_back(nid2);
                                                ++net_snapped;
                                                state_changed = true;
                                                snapped_tip = true;
                                                break;
                                            }
                                            world.rollback(mark);
                                        }
                                    }
                                }
                                if (tc.dist >= sub_micron_lim &&
                                    dot128(end_pt, other_pt, end_pt, tc.tip) <= 0 &&
                                    dot128(tc.tip, end_pt, tc.tip, tc.other) <= 0 &&
                                    commit_tip_one(false, {{end_pt, tc.tip}}, std::min(r, tc.rad))) {
                                    snapped_tip = true;
                                    break;
                                }
                                if (other_pt != tc.tip) {
                                    if (tc.dist <= sub_micron_lim && commit_tip_one(true, {{other_pt, tc.tip}}, r)) {
                                        snapped_tip = true;
                                        break;
                                    }
                                    const double l1 = length_of(tc.tip, other_pt), l2 = length_of(tc.tip, tc.other);
                                    if (l1 > 0.0 && l2 > 0.0) {
                                        const double cos_ang = (static_cast<double>(other_pt.x - tc.tip.x) * static_cast<double>(tc.other.x - tc.tip.x) +
                                                                static_cast<double>(other_pt.y - tc.tip.y) * static_cast<double>(tc.other.y - tc.tip.y)) / (l1 * l2);
                                        if (cos_ang <= sub_micron_cos &&
                                            no_acute_vertex(other_pt, tc.tip, item.first, item, id, invalid) &&
                                            commit_tip_one(true, {{other_pt, tc.tip}}, r)) {
                                            snapped_tip = true;
                                            break;
                                        }
                                    }
                                }
                            }
                            if (snapped_tip) break;
                        }
                        if (!anchored_or_connected && has_pad_edge && pc != other_pt && pc != end_pt) {
                            const auto try_pad_snap = [&](bool replace_self, const std::vector<std::pair<Point, Point>>& segs) {
                                const std::size_t mark = world.mark();
                                if (replace_self) world.remove(id);
                                std::vector<std::size_t> laid;
                                bool ok = true;
                                for (const auto& [sa, sb] : segs) {
                                    if (sa == sb) continue;
                                    Item seg = item;
                                    seg.shape = capsule(sa, sb, r);
                                    if (!within(seg.shape, board.outline, board.rules.edge_clearance) || world.conflict(seg) || track_crosses_split(board, seg)) {
                                        ok = false;
                                        break;
                                    }
                                    laid.push_back(world.add(seg));
                                }
                                std::vector<std::size_t> affected{id};
                                affected.insert(affected.end(), laid.begin(), laid.end());
                                if (ok && !laid.empty() && audit.net_sound_for(affected)) {
                                    audit.inherit_terms(id, laid);
                                    if (replace_self) {
                                        replaced[id] = laid;
                                        audit.owned[idx] = invalid;
                                        for (const std::size_t nid : laid) audit.owned.push_back(nid);
                                    } else {
                                        for (const std::size_t nid : laid) extra_items.push_back(nid);
                                    }
                                    ++net_snapped;
                                    state_changed = true;
                                    return true;
                                }
                                world.rollback(mark);
                                return false;
                            };
                            if (cross128(other_pt, end_pt, pc) == 0 && dot128(other_pt, end_pt, other_pt, pc) > 0) {
                                if (try_pad_snap(true, {{other_pt, pc}})) break;
                            }
                            bool done_pad = false;
                            for (const std::vector<Point>& pts : octilinear_paths(end_pt, pc)) {
                                if (pts.size() < 2 || dot128(other_pt, end_pt, end_pt, pts[1]) < 0) continue;
                                std::vector<std::pair<Point, Point>> segs;
                                for (std::size_t k = 0; k + 1 < pts.size(); ++k) segs.emplace_back(pts[k], pts[k + 1]);
                                if (try_pad_snap(false, segs)) {
                                    done_pad = true;
                                    break;
                                }
                            }
                            if (!done_pad && dot128(other_pt, end_pt, end_pt, pc) >= 0) try_pad_snap(false, {{end_pt, pc}});
                        }
                    }
                    continue;
                }
                bool already_linked = false;
                std::vector<Point> end_neighbors;
                for (const std::size_t tid : near_ids) {
                    if (tid == id) continue;
                    const Item& t = world.item(tid);
                    if (t.kind != ItemKind::track || t.net != audit.net || t.first != item.first || !NetAudit::compatible(item, t) || t.shape.count < 2) continue;
                    const Point t0 = t.shape.core[0], t1 = t.shape.core[1];
                    if ((t0 == end_pt && t1 == vc) || (t1 == end_pt && t0 == vc)) {
                        already_linked = true;
                        break;
                    }
                    if (t0 == end_pt) end_neighbors.push_back(t1);
                    else if (t1 == end_pt) end_neighbors.push_back(t0);
                }
                if (!already_linked && !end_neighbors.empty()) {
                    const Item vc_probe{ItemKind::track, audit.net, item.first, item.first, disc(vc, 0), 0, item.owner, 0, item.sense, 0};
                    for (const std::size_t tid : world.meeting(vc_probe)) {
                        if (tid == id) continue;
                        const Item& t = world.item(tid);
                        if (t.kind != ItemKind::track || t.net != audit.net || t.first != item.first || !NetAudit::compatible(item, t) || t.shape.count < 2) continue;
                        const Point t0 = t.shape.core[0], t1 = t.shape.core[1];
                        if (t0 != vc && t1 != vc) continue;
                        const Point other_v = t0 == vc ? t1 : t0;
                        if (std::find(end_neighbors.begin(), end_neighbors.end(), other_v) != end_neighbors.end()) {
                            already_linked = true;
                            break;
                        }
                    }
                }
                if (already_linked) continue;
                const auto try_candidate = [&](bool replace_self, const std::vector<std::pair<Point, Point>>& raw_segs) {
                    const std::size_t ignore_id = replace_self ? id : invalid;
                    std::vector<std::pair<Point, Point>> segs;
                    for (const auto& [sa, sb] : raw_segs) {
                        if (sa == sb) continue;
                        if (covered_by_existing(sa, sb, r, item.first, item, ignore_id)) continue;
                        segs.emplace_back(sa, sb);
                    }
                    if (segs.empty()) return false;
                    for (std::size_t si = 0; si < segs.size(); ++si) {
                        const auto [sa, sb] = segs[si];
                        if (!no_acute_vertex(sa, sb, item.first, item, ignore_id, invalid) ||
                            !no_acute_vertex(sb, sa, item.first, item, ignore_id, invalid))
                            return false;
                        for (std::size_t sj = si + 1; sj < segs.size(); ++sj) {
                            const auto [qa, qb] = segs[sj];
                            if ((sa == qa && sb == qb) || (sa == qb && sb == qa)) return false;
                            if (sa == qa && cross128(sa, sb, qb) != 0 && dot128(sa, sb, sa, qb) > 0) return false;
                            if (sa == qb && cross128(sa, sb, qa) != 0 && dot128(sa, sb, sa, qa) > 0) return false;
                            if (sb == qa && cross128(sb, sa, qb) != 0 && dot128(sb, sa, sb, qb) > 0) return false;
                            if (sb == qb && cross128(sb, sa, qa) != 0 && dot128(sb, sa, sb, qa) > 0) return false;
                        }
                    }
                    const std::size_t mark = world.mark();
                    if (replace_self) world.remove(id);
                    std::vector<std::size_t> laid;
                    bool ok = true;
                    for (const auto& [sa, sb] : segs) {
                        Item seg = item;
                        seg.shape = capsule(sa, sb, r);
                        if (!within(seg.shape, board.outline, board.rules.edge_clearance) || world.conflict(seg) || track_crosses_split(board, seg)) {
                            ok = false;
                            break;
                        }
                        laid.push_back(world.add(seg));
                    }
                    std::vector<std::size_t> affected{id};
                    affected.insert(affected.end(), laid.begin(), laid.end());
                    if (ok && !laid.empty() && audit.net_sound_for(affected)) {
                        audit.inherit_terms(id, laid);
                        if (replace_self) {
                            replaced[id] = laid;
                            audit.owned[idx] = invalid;
                            owned_slot_of.erase(id);
                            for (const std::size_t nid : laid) {
                                owned_slot_of[nid] = audit.owned.size();
                                audit.owned.push_back(nid);
                            }
                        } else {
                            for (const std::size_t nid : laid) {
                                extra_items.push_back(nid);
                                owned_slot_of[nid] = audit.owned.size();
                                audit.owned.push_back(nid);
                            }
                        }
                        ++net_snapped;
                        state_changed = true;
                        return true;
                    }
                    world.rollback(mark);
                    return false;
                };
                if (cross128(other_pt, end_pt, vc) == 0 && dot128(other_pt, end_pt, other_pt, vc) > 0) {
                    if (try_candidate(true, {{other_pt, vc}})) break;
                }
                if (dot128(other_pt, end_pt, end_pt, vc) < 0) {
                    if (const std::optional<Point> proj = project_strict_inside(other_pt, end_pt, vc)) {
                        bool done_pull = false;
                        for (const std::vector<Point>& pts : octilinear_paths(*proj, vc)) {
                            if (pts.size() < 2 || dot128(other_pt, *proj, *proj, pts[1]) < 0) continue;
                            std::vector<std::pair<Point, Point>> segs{{other_pt, *proj}};
                            for (std::size_t k = 0; k + 1 < pts.size(); ++k) segs.emplace_back(pts[k], pts[k + 1]);
                            if (try_candidate(true, segs)) {
                                done_pull = true;
                                break;
                            }
                        }
                        if (!done_pull && length_of(*proj, vc) <= constants::via_direct_snap_limit.value && dot128(other_pt, *proj, *proj, vc) >= 0) {
                            if (try_candidate(true, {{other_pt, *proj}, {*proj, vc}})) done_pull = true;
                        }
                        if (done_pull) break;
                    }
                }
                const std::vector<std::vector<Point>> paths = octilinear_paths(end_pt, vc);
                bool done_merge = false;
                for (const std::vector<Point>& pts : paths) {
                    if (pts.size() < 2 || cross128(other_pt, end_pt, pts[1]) != 0 || dot128(other_pt, end_pt, end_pt, pts[1]) <= 0) continue;
                    std::vector<std::pair<Point, Point>> segs{{other_pt, pts[1]}};
                    for (std::size_t k = 1; k + 1 < pts.size(); ++k) segs.emplace_back(pts[k], pts[k + 1]);
                    if (try_candidate(true, segs)) {
                        done_merge = true;
                        break;
                    }
                }
                if (done_merge) break;
                bool end_deg1 = true;
                for (const std::size_t oid : near_ids) {
                    if (oid == id) continue;
                    const Item& o = world.item(oid);
                    if (o.net != audit.net || !NetAudit::compatible(item, o) || o.first > item.first || item.first > o.last) continue;
                    if (o.kind == ItemKind::pad && touching(disc(end_pt, 0), o.shape)) {
                        end_deg1 = false;
                        break;
                    }
                    if (o.kind == ItemKind::track && o.shape.count >= 2 && (o.shape.core[0] == end_pt || o.shape.core[1] == end_pt)) {
                        end_deg1 = false;
                        break;
                    }
                }
                const auto try_intercept = [&]() {
                    const __int128 ux = static_cast<__int128>(end_pt.x) - other_pt.x;
                    const __int128 uy = static_cast<__int128>(end_pt.y) - other_pt.y;
                    const __int128 vx = static_cast<__int128>(vc.x) - other_pt.x;
                    const __int128 vy = static_cast<__int128>(vc.y) - other_pt.y;
                    const bool seg_oct = is_octilinear(other_pt, end_pt);
                    const std::array rays{Point{1, 0}, Point{0, 1}, Point{1, 1}, Point{1, -1}};
                    std::vector<std::pair<double, Point>> intercepts;
                    for (const Point& dir : rays) {
                        const __int128 det = ux * dir.y - uy * dir.x;
                        if (det == 0) continue;
                        const __int128 num = vx * dir.y - vy * dir.x;
                        const bool inside = det > 0 ? (num > 0 && num < det) : (num < 0 && num > det);
                        if (!inside) continue;
                        const double frac = static_cast<double>(num) / static_cast<double>(det);
                        const Point q{other_pt.x + static_cast<Nm>(std::llround(frac * static_cast<double>(end_pt.x - other_pt.x))),
                                      other_pt.y + static_cast<Nm>(std::llround(frac * static_cast<double>(end_pt.y - other_pt.y)))};
                        if (q == other_pt || q == end_pt || q == vc) continue;
                        if (dot128(other_pt, end_pt, other_pt, q) <= 0 || dot128(other_pt, end_pt, q, end_pt) <= 0) continue;
                        if (dot128(other_pt, q, q, vc) < 0) continue;
                        if (!is_octilinear(q, vc) || (seg_oct && !is_octilinear(other_pt, q))) continue;
                        intercepts.emplace_back(length_of(q, vc), q);
                    }
                    std::sort(intercepts.begin(), intercepts.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
                    for (const auto& [dist_q, q] : intercepts) {
                        if (try_candidate(true, {{other_pt, q}, {q, vc}})) return true;
                    }
                    return false;
                };
                if (end_deg1 && try_intercept()) break;
                bool done_dogleg = false;
                for (const std::vector<Point>& pts : paths) {
                    if (pts.size() < 2 || dot128(other_pt, end_pt, end_pt, pts[1]) < 0) continue;
                    std::vector<std::pair<Point, Point>> segs;
                    for (std::size_t k = 0; k + 1 < pts.size(); ++k) segs.emplace_back(pts[k], pts[k + 1]);
                    if (try_candidate(false, segs)) {
                        done_dogleg = true;
                        break;
                    }
                }
                if (done_dogleg) continue;
                if (end_deg1 && end_pt.x != vc.x && end_pt.y != vc.y) {
                    bool done_ortho = false;
                    for (const Point elbow : {Point{end_pt.x, vc.y}, Point{vc.x, end_pt.y}}) {
                        if (elbow == end_pt || elbow == vc || elbow == other_pt) continue;
                        if (cross128(other_pt, end_pt, elbow) == 0 && dot128(other_pt, end_pt, end_pt, elbow) > 0) {
                            if (try_candidate(true, {{other_pt, elbow}, {elbow, vc}})) {
                                done_ortho = true;
                                break;
                            }
                        } else if (dot128(other_pt, end_pt, end_pt, elbow) >= 0) {
                            if (try_candidate(false, {{end_pt, elbow}, {elbow, vc}})) {
                                done_ortho = true;
                                break;
                            }
                        }
                    }
                    if (done_ortho) break;
                }
                if (!end_deg1 && try_intercept()) break;
                if (end_deg1) {
                    bool done_repath = false;
                    for (const std::vector<Point>& pts : octilinear_paths(other_pt, vc)) {
                        if (pts.size() < 2) continue;
                        std::vector<std::pair<Point, Point>> segs;
                        for (std::size_t k = 0; k + 1 < pts.size(); ++k) segs.emplace_back(pts[k], pts[k + 1]);
                        if (try_candidate(true, segs)) {
                            done_repath = true;
                            break;
                        }
                    }
                    if (!done_repath && other_pt.x != vc.x && other_pt.y != vc.y) {
                        for (const Point elbow : {Point{other_pt.x, vc.y}, Point{vc.x, other_pt.y}}) {
                            if (elbow == other_pt || elbow == vc) continue;
                            if (try_candidate(true, {{other_pt, elbow}, {elbow, vc}})) {
                                done_repath = true;
                                break;
                            }
                        }
                    }
                    if (done_repath) break;
                    if (other_pt != vc && dot128(other_pt, end_pt, other_pt, vc) > 0 && try_candidate(true, {{other_pt, vc}})) break;
                }
                if ((end_deg1 || best_dist <= constants::via_direct_snap_limit.value) && dot128(other_pt, end_pt, end_pt, vc) >= 0) {
                    try_candidate(false, {{end_pt, vc}});
                }
            }
        }
        if (state_changed) {
            if (audit.net_sound()) {
                audit.finish(replaced, gone, extra_items);
                total_snapped += net_snapped;
                if (changed) (*changed)[s_idx] = 1;
            } else {
                world.rollback(net_mark);
            }
        }
    }
    return total_snapped;
}

std::size_t weld_micro_stubs_and_pad_grazes(World& world, std::vector<State>& states, const std::vector<char>* filter = nullptr, std::vector<char>* changed = nullptr) {
    const Board& board = world.board();
    const std::size_t invalid = std::numeric_limits<std::size_t>::max();
    const Nm weld_tol = static_cast<Nm>(micro_weld_tol.value);
    const Nm graze_tol_base = static_cast<Nm>(pad_graze_snap_tol.value);
    const Nm inset_margin = static_cast<Nm>(pad_interior_inset.value);
    std::size_t total_fixed = 0;
    for (std::size_t s_idx = 0; s_idx < states.size(); ++s_idx) {
        if (filter && !(*filter)[s_idx]) continue;
        State& state = states[s_idx];
        if (state.job.terminals.empty()) continue;
        NetAudit audit(world, state);
        if (audit.owned.empty()) continue;
        const std::size_t net_mark = world.mark();
        std::size_t net_fixed = 0;
        std::map<std::size_t, std::vector<std::size_t>> replaced;
        std::set<std::size_t> gone;
        std::vector<std::size_t> extra_items;
        bool state_changed = false;
        const auto is_unanchored_deg1 = [&](Point pt, std::size_t self_id, std::size_t layer, const Item& ref_item) {
            if (!ref_item.sense && board.rules.layers[layer].kind == LayerKind::plane && board.rules.layers[layer].carries(audit.net) &&
                board.rules.layers[layer].holds(audit.net, pt, ref_item.shape.radius, world.plane(layer)))
                return false;
            const Item probe{ItemKind::track, audit.net, layer, layer, disc(pt, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
            for (const std::size_t qid : world.meeting(probe)) {
                if (qid == self_id || !world.present(qid)) continue;
                const Item& q = world.item(qid);
                if (q.net != audit.net || q.kind == ItemKind::keepout || !NetAudit::compatible(ref_item, q) || q.first > layer || layer > q.last) continue;
                if (q.kind == ItemKind::pad && touching(disc(pt, 0), q.shape)) return false;
                if (q.kind == ItemKind::via && touching(disc(pt, 0), q.shape)) return false;
                if (q.kind == ItemKind::track && q.shape.count >= 2 && q.shape.core[0] != q.shape.core[1]) {
                    if (q.shape.core[0] == pt || q.shape.core[1] == pt) return false;
                    if (segment_distance(pt, q.shape.core[0], q.shape.core[1]) == 0.0) return false;
                }
            }
            return true;
        };
        const auto no_acute_vertex = [&](Point vertex, Point next_pt, std::size_t layer, const Item& ref_item, std::size_t ig) {
            if (vertex == next_pt) return true;
            const Item probe{ItemKind::track, audit.net, layer, layer, disc(vertex, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
            for (const std::size_t oid : world.meeting(probe)) {
                if (oid == ig || !world.present(oid)) continue;
                const Item& o = world.item(oid);
                if (o.kind != ItemKind::track || o.net != audit.net || o.first != layer || !NetAudit::compatible(ref_item, o) || o.shape.count < 2) continue;
                const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
                if (q0 == q1) continue;
                if (q0 == vertex || q1 == vertex) {
                    const Point q_other = q0 == vertex ? q1 : q0;
                    if (cross128(vertex, next_pt, q_other) != 0 && dot128(vertex, next_pt, vertex, q_other) > 0) return false;
                }
            }
            return true;
        };
        const auto commit_patch = [&](std::size_t id, std::size_t idx, const Item& item, bool replace_self, const std::vector<std::pair<Point, Point>>& segs, bool check_pour = false) {
            const std::size_t mark = world.mark();
            const bool was_coupled = audit.coupled_ids.count(id) != 0;
            if (replace_self) world.remove(id);
            std::vector<std::size_t> laid;
            bool ok = true;
            for (const auto& [sa, sb] : segs) {
                if (sa == sb) continue;
                Item seg = item;
                seg.shape = capsule(sa, sb, item.shape.radius);
                if (!within(seg.shape, board.outline, board.rules.edge_clearance) || world.conflict(seg) || track_crosses_split(board, seg)) {
                    ok = false;
                    break;
                }
                laid.push_back(world.add(seg));
            }
            std::vector<std::size_t> affected{id};
            affected.insert(affected.end(), laid.begin(), laid.end());
            if (ok && !laid.empty() && (!check_pour || world.pour_holds(audit.net)) && audit.net_sound_for(affected)) {
                audit.inherit_terms(id, laid);
                if (replace_self) {
                    replaced[id] = laid;
                    audit.owned[idx] = invalid;
                    if (was_coupled) {
                        audit.coupled_ids.erase(id);
                        audit.coupled_ids.insert(laid.begin(), laid.end());
                    }
                    for (const std::size_t nid : laid) audit.owned.push_back(nid);
                } else {
                    for (const std::size_t nid : laid) {
                        extra_items.push_back(nid);
                        audit.owned.push_back(nid);
                    }
                }
                ++net_fixed;
                state_changed = true;
                return true;
            }
            world.rollback(mark);
            return false;
        };
        const std::size_t owned_limit = audit.owned.size();
        for (std::size_t idx = 0; idx < owned_limit; ++idx) {
            const std::size_t id = audit.owned[idx];
            if (id == invalid || !world.present(id)) continue;
            const Item item = world.item(id);
            if (item.kind != ItemKind::track || item.shape.count < 2) continue;
            const Point p0 = item.shape.core[0], p1 = item.shape.core[1];
            if (p0 == p1) continue;
            const Nm r = item.shape.radius;
            const bool is_coupled = audit.coupled_ids.count(id) != 0;
            for (std::size_t end_idx = 0; end_idx < 2; ++end_idx) {
                if (!world.present(id)) break;
                const Point end_pt = end_idx == 0 ? p0 : p1;
                const Point other_pt = end_idx == 0 ? p1 : p0;
                if (!is_unanchored_deg1(end_pt, id, item.first, item)) continue;
                bool fixed_end = false;
                struct WeldCand {
                    Point target{};
                    double dist = 0.0;
                    bool is_vertex = false;
                };
                std::vector<WeldCand> weld_cands;
                const Item weld_probe{ItemKind::track, audit.net, item.first, item.first, disc(end_pt, weld_tol), 0, item.owner, 0, item.sense, 0};
                for (const std::size_t oid : world.meeting(weld_probe)) {
                    if (oid == id || !world.present(oid)) continue;
                    const Item& o = world.item(oid);
                    if (o.kind != ItemKind::track || o.net != audit.net || o.first != item.first || !NetAudit::compatible(item, o) || o.shape.count < 2) continue;
                    const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
                    if (q0 == q1) continue;
                    for (const Point q : {q0, q1}) {
                        const double d = length_of(end_pt, q);
                        if (d > 0.0 && d <= static_cast<double>(weld_tol)) weld_cands.push_back({q, d, true});
                    }
                    const Point proj = project_along_leg(q0, q1, end_pt, false);
                    const double dp = length_of(end_pt, proj);
                    if (dp > 0.0 && dp <= static_cast<double>(weld_tol)) {
                        const double d0 = length_of(proj, q0), d1 = length_of(proj, q1);
                        if (d0 <= static_cast<double>(weld_tol)) weld_cands.push_back({q0, length_of(end_pt, q0), true});
                        else if (d1 <= static_cast<double>(weld_tol)) weld_cands.push_back({q1, length_of(end_pt, q1), true});
                        else weld_cands.push_back({proj, dp, false});
                    }
                }
                std::sort(weld_cands.begin(), weld_cands.end(), [](const WeldCand& a, const WeldCand& b) {
                    if (a.is_vertex != b.is_vertex) return a.is_vertex;
                    return a.dist < b.dist;
                });
                for (const WeldCand& wc : weld_cands) {
                    if (other_pt == wc.target) {
                        if (!is_coupled) {
                            const std::size_t mark = world.mark();
                            world.remove(id);
                            if (audit.net_sound_for({id})) {
                                gone.insert(id);
                                audit.owned[idx] = invalid;
                                ++net_fixed;
                                state_changed = true;
                                fixed_end = true;
                                break;
                            }
                            world.rollback(mark);
                        }
                        continue;
                    }
                    if ((!is_coupled || cross128(other_pt, end_pt, wc.target) == 0) &&
                        no_acute_vertex(other_pt, wc.target, item.first, item, id) &&
                        no_acute_vertex(wc.target, other_pt, item.first, item, id) &&
                        commit_patch(id, idx, item, true, {{other_pt, wc.target}})) {
                        fixed_end = true;
                        break;
                    }
                    if (dot128(other_pt, end_pt, end_pt, wc.target) >= 0 &&
                        no_acute_vertex(wc.target, end_pt, item.first, item, id) &&
                        commit_patch(id, idx, item, false, {{end_pt, wc.target}})) {
                        fixed_end = true;
                        break;
                    }
                }
                if (fixed_end) {
                    if (!world.present(id)) break;
                    continue;
                }
                const Nm graze_tol = std::max(graze_tol_base, r);
                const Item pad_probe{ItemKind::track, audit.net, item.first, item.first, disc(end_pt, graze_tol), 0, item.owner, 0, item.sense, 0};
                struct PadCand {
                    std::size_t pid = 0;
                    double dist = 0.0;
                };
                std::vector<PadCand> pad_cands;
                for (const std::size_t pid : world.meeting(pad_probe)) {
                    if (!world.present(pid)) continue;
                    const Item& p = world.item(pid);
                    if (p.kind != ItemKind::pad || p.net != audit.net || p.first > item.first || item.first > p.last) continue;
                    if (!touching(disc(end_pt, graze_tol), p.shape)) continue;
                    pad_cands.push_back({pid, length_of(end_pt, centre_of(p))});
                }
                std::sort(pad_cands.begin(), pad_cands.end(), [](const PadCand& a, const PadCand& b) { return a.dist < b.dist; });
                for (const PadCand& pc : pad_cands) {
                    const Item& p = world.item(pc.pid);
                    const Point pad_c = centre_of(p);
                    const Box pb = p.shape.bound();
                    const Nm half_x = std::max<Nm>(1, (pb.x1 - pb.x0) / 2);
                    const Nm half_y = std::max<Nm>(1, (pb.y1 - pb.y0) / 2);
                    const Nm inset_x = std::min(half_x, inset_margin);
                    const Nm inset_y = std::min(half_y, inset_margin);
                    const Point clamped{std::clamp(end_pt.x, pb.x0 + inset_x, pb.x1 - inset_x), std::clamp(end_pt.y, pb.y0 + inset_y, pb.y1 - inset_y)};
                    std::vector<Point> targets;
                    const auto add_target = [&](Point pt) {
                        if (!touching(disc(pt, 0), p.shape)) return;
                        if (std::find(targets.begin(), targets.end(), pt) == targets.end()) targets.push_back(pt);
                    };
                    add_target(pad_c);
                    add_target(clamped);
                    const double d_c = length_of(end_pt, pad_c);
                    if (d_c > 0.0) {
                        double lo = 0.0, hi = 1.0;
                        while ((hi - lo) * d_c > 1.0) {
                            const double mid = (lo + hi) / 2.0;
                            if (mid <= lo || mid >= hi) break;
                            const Point probe_pt{end_pt.x + static_cast<Nm>(std::llround(mid * static_cast<double>(pad_c.x - end_pt.x))),
                                                 end_pt.y + static_cast<Nm>(std::llround(mid * static_cast<double>(pad_c.y - end_pt.y)))};
                            if (touching(disc(probe_pt, 0), p.shape)) hi = mid;
                            else lo = mid;
                        }
                        const double step_in = std::min(static_cast<double>(std::min(half_x, half_y)), static_cast<double>(inset_margin));
                        const double t_in = std::min(1.0, hi + step_in / d_c);
                        const Point ray_inset{end_pt.x + static_cast<Nm>(std::llround(t_in * static_cast<double>(pad_c.x - end_pt.x))),
                                              end_pt.y + static_cast<Nm>(std::llround(t_in * static_cast<double>(pad_c.y - end_pt.y)))};
                        add_target(ray_inset);
                    }
                    bool snapped_pad = false;
                    for (const Point target : targets) {
                        if (other_pt != target && cross128(other_pt, end_pt, target) == 0 &&
                            dot128(other_pt, end_pt, other_pt, target) > 0 &&
                            no_acute_vertex(other_pt, target, item.first, item, id) &&
                            commit_patch(id, idx, item, true, {{other_pt, target}})) {
                            snapped_pad = true;
                            break;
                        }
                        for (const std::vector<Point>& pts : octilinear_paths(end_pt, target)) {
                            if (pts.size() < 2 || dot128(other_pt, end_pt, end_pt, pts[1]) < 0) continue;
                            std::vector<std::pair<Point, Point>> segs;
                            for (std::size_t k = 0; k + 1 < pts.size(); ++k) segs.emplace_back(pts[k], pts[k + 1]);
                            if (commit_patch(id, idx, item, false, segs)) {
                                snapped_pad = true;
                                break;
                            }
                        }
                        if (snapped_pad) break;
                        if (dot128(other_pt, end_pt, end_pt, target) >= 0 && commit_patch(id, idx, item, false, {{end_pt, target}})) {
                            snapped_pad = true;
                            break;
                        }
                        if (!is_coupled && other_pt != target && dot128(other_pt, end_pt, other_pt, target) > 0 &&
                            no_acute_vertex(other_pt, target, item.first, item, id) &&
                            commit_patch(id, idx, item, true, {{other_pt, target}})) {
                            snapped_pad = true;
                            break;
                        }
                        if (dot128(other_pt, end_pt, end_pt, target) < 0) {
                            if (const std::optional<Point> proj = project_strict_inside(other_pt, end_pt, target)) {
                                if (dot128(other_pt, *proj, *proj, target) >= 0 &&
                                    no_acute_vertex(other_pt, *proj, item.first, item, id) &&
                                    commit_patch(id, idx, item, true, {{other_pt, *proj}, {*proj, target}})) {
                                    snapped_pad = true;
                                    break;
                                }
                            }
                        }
                    }
                    if (snapped_pad) {
                        fixed_end = true;
                        break;
                    }
                }
                if (fixed_end) {
                    if (!world.present(id)) break;
                    continue;
                }
                if (!item.sense) {
                    struct KissCand {
                        Point target{};
                        double dist = 0.0;
                        bool is_vertex = false;
                        Point q0{};
                        Point q1{};
                        Nm other_r = 0;
                    };
                    std::vector<KissCand> kiss_cands;
                    const Item kiss_probe{ItemKind::track, audit.net, item.first, item.first, disc(end_pt, r + weld_tol), 0, item.owner, 0, item.sense, 0};
                    for (const std::size_t oid : world.meeting(kiss_probe)) {
                        if (oid == id || !world.present(oid)) continue;
                        const Item& o = world.item(oid);
                        if (o.kind != ItemKind::track || o.net != audit.net || o.first != item.first || o.sense || o.shape.count < 2) continue;
                        const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
                        if (q0 == q1) continue;
                        const Point proj = project_along_leg(q0, q1, end_pt, false);
                        const double dp = length_of(end_pt, proj);
                        const double max_d = static_cast<double>(r + o.shape.radius) + static_cast<double>(weld_tol);
                        if (dp <= 0.0 || dp > max_d) continue;
                        const double d0 = length_of(proj, q0), d1 = length_of(proj, q1);
                        if (d0 <= static_cast<double>(weld_tol)) kiss_cands.push_back({q0, length_of(end_pt, q0), true, q0, q1, o.shape.radius});
                        else if (d1 <= static_cast<double>(weld_tol)) kiss_cands.push_back({q1, length_of(end_pt, q1), true, q0, q1, o.shape.radius});
                        else kiss_cands.push_back({proj, dp, false, q0, q1, o.shape.radius});
                    }
                    std::sort(kiss_cands.begin(), kiss_cands.end(), [](const KissCand& a, const KissCand& b) {
                        if (a.is_vertex != b.is_vertex) return a.is_vertex;
                        return a.dist < b.dist;
                    });
                    const auto kiss_angle_ok = [&](Point vertex, Point a, Point b) {
                        if (vertex == a || vertex == b) return true;
                        const __int128 d128 = dot128(vertex, a, vertex, b);
                        if (d128 <= 0) return true;
                        return static_cast<double>(d128) <= t_junction_max_cos.value * length_of(vertex, a) * length_of(vertex, b);
                    };
                    const auto no_acute_kiss_vertex = [&](Point vertex, Point next_pt, std::size_t layer, const Item& ref_item, std::size_t ig) {
                        if (vertex == next_pt) return true;
                        const Item probe{ItemKind::track, audit.net, layer, layer, disc(vertex, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
                        for (const std::size_t oid : world.meeting(probe)) {
                            if (oid == ig || !world.present(oid)) continue;
                            const Item& o = world.item(oid);
                            if (o.kind != ItemKind::track || o.net != audit.net || o.first != layer || !NetAudit::compatible(ref_item, o) || o.shape.count < 2) continue;
                            const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
                            if (q0 == q1) continue;
                            if (q0 == vertex || q1 == vertex) {
                                const Point q_other = q0 == vertex ? q1 : q0;
                                if (!kiss_angle_ok(vertex, next_pt, q_other)) return false;
                            }
                        }
                        return true;
                    };
                    for (const KissCand& kc : kiss_cands) {
                        if (kc.target != end_pt) {
                            if (dot128(other_pt, end_pt, end_pt, kc.target) >= 0 &&
                                no_acute_kiss_vertex(kc.target, end_pt, item.first, item, id) &&
                                (kc.is_vertex || (kiss_angle_ok(kc.target, end_pt, kc.q0) &&
                                                  kiss_angle_ok(kc.target, end_pt, kc.q1))) &&
                                commit_patch(id, idx, item, false, {{end_pt, kc.target}}, true)) {
                                fixed_end = true;
                                break;
                            }
                            if (other_pt != kc.target && (!is_coupled || cross128(other_pt, end_pt, kc.target) == 0) &&
                                no_acute_kiss_vertex(other_pt, kc.target, item.first, item, id) &&
                                no_acute_kiss_vertex(kc.target, other_pt, item.first, item, id) &&
                                (kc.is_vertex || (kiss_angle_ok(kc.target, other_pt, kc.q0) &&
                                                  kiss_angle_ok(kc.target, other_pt, kc.q1))) &&
                                commit_patch(id, idx, item, true, {{other_pt, kc.target}}, true)) {
                                fixed_end = true;
                                break;
                            }
                            if (!is_coupled && dot128(other_pt, end_pt, end_pt, kc.target) < 0) {
                                if (const std::optional<Point> proj_seg = project_strict_inside(other_pt, end_pt, kc.target)) {
                                    if (dot128(other_pt, *proj_seg, *proj_seg, kc.target) >= 0 &&
                                        no_acute_kiss_vertex(other_pt, *proj_seg, item.first, item, id) &&
                                        no_acute_kiss_vertex(kc.target, *proj_seg, item.first, item, id) &&
                                        (kc.is_vertex || (kiss_angle_ok(kc.target, *proj_seg, kc.q0) &&
                                                          kiss_angle_ok(kc.target, *proj_seg, kc.q1))) &&
                                        commit_patch(id, idx, item, true, {{other_pt, *proj_seg}, {*proj_seg, kc.target}}, true)) {
                                        fixed_end = true;
                                        break;
                                    }
                                }
                            }
                            if (!is_coupled) {
                                const double dx_u = static_cast<double>(other_pt.x - end_pt.x);
                                const double dy_u = static_cast<double>(other_pt.y - end_pt.y);
                                const double seg_len = std::hypot(dx_u, dy_u);
                                const double dp = std::hypot(static_cast<double>(kc.target.x - end_pt.x), static_cast<double>(kc.target.y - end_pt.y));
                                const double min_d = std::max(static_cast<double>(r), dp);
                                const double max_d = std::min(seg_len - static_cast<double>(r), min_d * kiss_pullback_max_mult.value);
                                if (seg_len > 2.0 * static_cast<double>(r) && max_d >= min_d) {
                                    const double ux = dx_u / seg_len;
                                    const double uy = dy_u / seg_len;
                                    const std::size_t n_steps = static_cast<std::size_t>(kiss_pullback_steps.value);
                                    for (std::size_t step = 0; step < n_steps; ++step) {
                                        const double d = n_steps <= 1 ? min_d : min_d + (max_d - min_d) * static_cast<double>(step) / static_cast<double>(n_steps - 1);
                                        if (d >= seg_len - static_cast<double>(r)) break;
                                        const Point mid{end_pt.x + static_cast<Nm>(std::llround(d * ux)),
                                                        end_pt.y + static_cast<Nm>(std::llround(d * uy))};
                                        if (mid == other_pt || mid == end_pt || mid == kc.target) continue;
                                        if (dot128(end_pt, mid, mid, other_pt) <= 0) continue;
                                        if (dot128(other_pt, mid, mid, kc.target) >= 0 &&
                                            no_acute_kiss_vertex(other_pt, mid, item.first, item, id) &&
                                            no_acute_kiss_vertex(kc.target, mid, item.first, item, id) &&
                                            (kc.is_vertex || (kiss_angle_ok(kc.target, mid, kc.q0) &&
                                                              kiss_angle_ok(kc.target, mid, kc.q1))) &&
                                            commit_patch(id, idx, item, true, {{other_pt, mid}, {mid, kc.target}}, true)) {
                                            fixed_end = true;
                                            break;
                                        }
                                    }
                                    if (fixed_end) break;
                                }
                            }
                        }
                        const double ep_reach = 2.0 * static_cast<double>(r + kc.other_r);
                        for (const Point ep : {kc.q0, kc.q1}) {
                            if (ep == end_pt || ep == kc.target || length_of(end_pt, ep) > ep_reach) continue;
                            const auto try_ep_segs = [&](const std::vector<std::pair<Point, Point>>& segs) {
                                if (segs.empty()) return false;
                                if (dot128(other_pt, end_pt, end_pt, segs.front().second) < 0) return false;
                                if (!no_acute_kiss_vertex(segs.back().second, segs.back().first, item.first, item, id)) return false;
                                return commit_patch(id, idx, item, false, segs, true);
                            };
                            for (const std::vector<Point>& pts : octilinear_paths(end_pt, ep)) {
                                if (pts.size() < 2) continue;
                                std::vector<std::pair<Point, Point>> segs;
                                for (std::size_t k = 0; k + 1 < pts.size(); ++k) segs.emplace_back(pts[k], pts[k + 1]);
                                if (try_ep_segs(segs)) {
                                    fixed_end = true;
                                    break;
                                }
                            }
                            if (!fixed_end && !is_octilinear(end_pt, ep) && try_ep_segs({{end_pt, ep}})) {
                                fixed_end = true;
                            }
                            if (fixed_end) break;
                        }
                        if (fixed_end) break;
                    }
                    if (fixed_end && !world.present(id)) break;
                }
            }
        }
        for (bool again = true; again;) {
            again = false;
            struct HairpinVertex {
                Point pt{};
                std::vector<std::tuple<std::size_t, std::size_t, Point>> legs;
            };
            std::map<std::size_t, std::vector<HairpinVertex>> layer_vertices;
            const Nm v_tol = static_cast<Nm>(hairpin_vertex_tol.value);
            const auto add_leg = [&](std::size_t layer, Point endpoint, Point other, std::size_t id, std::size_t slot) {
                std::vector<HairpinVertex>& verts = layer_vertices[layer];
                for (HairpinVertex& hv : verts) {
                    if (std::abs(hv.pt.x - endpoint.x) <= v_tol && std::abs(hv.pt.y - endpoint.y) <= v_tol) {
                        hv.legs.emplace_back(id, slot, other);
                        return;
                    }
                }
                verts.push_back({endpoint, {{id, slot, other}}});
            };
            for (std::size_t slot = 0; slot < audit.owned.size(); ++slot) {
                const std::size_t id = audit.owned[slot];
                if (id == invalid || !world.present(id) || audit.coupled_ids.count(id) != 0) continue;
                const Item& it = world.item(id);
                if (it.kind != ItemKind::track || it.sense || it.shape.count < 2) continue;
                const Point p0 = it.shape.core[0], p1 = it.shape.core[1];
                if (p0 == p1) continue;
                add_leg(it.first, p0, p1, id, slot);
                add_leg(it.first, p1, p0, id, slot);
            }
            for (const auto& [layer, verts] : layer_vertices) {
                for (const HairpinVertex& hv : verts) {
                    if (hv.legs.size() != 2) continue;
                    const Point V = hv.pt;
                    const auto [id1, slot1, A] = hv.legs[0];
                    const auto [id2, slot2, B] = hv.legs[1];
                    if (id1 == id2 || !world.present(id1) || !world.present(id2)) continue;
                    const Item v_probe{ItemKind::track, audit.net, layer, layer, disc(V, v_tol), 0, {}, 0, false, 0};
                    bool clean_vertex = true;
                    for (const std::size_t qid : world.meeting(v_probe)) {
                        if (qid == id1 || qid == id2 || !world.present(qid)) continue;
                        const Item& q = world.item(qid);
                        if (q.net != audit.net || q.kind == ItemKind::keepout || q.first > layer || layer > q.last) continue;
                        if ((q.kind == ItemKind::pad || q.kind == ItemKind::via) && touching(disc(V, v_tol), q.shape)) {
                            clean_vertex = false;
                            break;
                        }
                        if (q.kind == ItemKind::track && touching(disc(V, v_tol), q.shape)) {
                            clean_vertex = false;
                            break;
                        }
                    }
                    if (!clean_vertex) continue;
                    const Item seg1 = world.item(id1);
                    const Item seg2 = world.item(id2);
                    if (A == V || B == V || A == B) continue;
                    const __int128 d128 = dot128(V, A, V, B);
                    if (d128 <= 0) continue;
                    const double len_a = length_of(V, A);
                    const double len_b = length_of(V, B);
                    if (len_a <= 0.0 || len_b <= 0.0) continue;
                    if (static_cast<double>(d128) <= acute_hairpin_min_cos.value * len_a * len_b) continue;
                    const std::size_t mark = world.mark();
                    Item seg_ab = seg1;
                    seg_ab.shape = capsule(A, B, std::min(seg1.shape.radius, seg2.shape.radius));
                    world.remove(id1);
                    world.remove(id2);
                    if (within(seg_ab.shape, board.outline, board.rules.edge_clearance) &&
                        !world.conflict(seg_ab) &&
                        !track_crosses_split(board, seg_ab) &&
                        no_acute_vertex(A, B, layer, seg_ab, invalid) &&
                        no_acute_vertex(B, A, layer, seg_ab, invalid)) {
                        const std::size_t nid = world.add(seg_ab);
                        if (world.pour_holds(audit.net) && audit.net_sound_for({id1, id2, nid})) {
                            audit.inherit_terms(id1, {nid});
                            audit.inherit_terms(id2, {nid});
                            replaced[id1] = {nid};
                            replaced[id2] = {nid};
                            audit.owned[slot1] = invalid;
                            audit.owned[slot2] = invalid;
                            audit.owned.push_back(nid);
                            ++net_fixed;
                            state_changed = true;
                            again = true;
                            continue;
                        }
                    }
                    world.rollback(mark);
                }
            }
        }
        if (state_changed) {
            if (audit.net_sound()) {
                audit.finish(replaced, gone, extra_items);
                total_fixed += net_fixed;
                if (changed) (*changed)[s_idx] = 1;
            } else {
                world.rollback(net_mark);
            }
        }
    }
    return total_fixed;
}

std::size_t prune_dangling(World& world, std::vector<State>& states, const std::vector<char>* filter = nullptr, std::vector<char>* changed = nullptr) {
    const Board& board = world.board();
    const std::size_t invalid = std::numeric_limits<std::size_t>::max();
    std::size_t total_pruned = 0;
    for (std::size_t s_idx = 0; s_idx < states.size(); ++s_idx) {
        if (filter && !(*filter)[s_idx]) continue;
        State& state = states[s_idx];
        if (state.job.terminals.empty()) continue;
        NetAudit audit(world, state);
        if (audit.owned.empty()) continue;
        const int net = audit.net;
        const std::size_t net_mark = world.mark();
        std::size_t net_pruned = 0;
        std::set<std::size_t> gone;
        std::map<std::size_t, std::vector<std::size_t>> replaced;
        std::vector<std::size_t> added_bridges;
        bool state_changed = false;
        for (bool again = true; again;) {
            again = false;
            const std::size_t owned_limit = audit.owned.size();
            for (std::size_t idx = 0; idx < owned_limit; ++idx) {
                const std::size_t id = audit.owned[idx];
                if (id == invalid || !world.present(id)) continue;
                const bool is_coupled_item = audit.coupled_ids.count(id) != 0;
                const Item item = world.item(id);
                if (item.kind == ItemKind::via) {
                    std::set<std::size_t> layers_hit;
                    if (!item.sense)
                        for (std::size_t layer = item.first; layer <= item.last; ++layer)
                            if (board.rules.layers[layer].kind == LayerKind::plane && board.rules.layers[layer].carries(net) &&
                                board.rules.layers[layer].holds(net, item.shape.core[0], item.shape.radius, world.plane(layer)))
                                layers_hit.insert(layer);
                    const std::vector<std::size_t> met = world.meeting(item);
                    for (const std::size_t other_id : met) {
                        if (other_id == id) continue;
                        const Item& other = world.item(other_id);
                        if (other.net != net || other.kind == ItemKind::keepout || !NetAudit::compatible(item, other)) continue;
                        for (std::size_t layer = std::max(item.first, other.first); layer <= std::min(item.last, other.last); ++layer) layers_hit.insert(layer);
                    }
                    if (layers_hit.size() > 1) continue;
                    const std::size_t mark = world.mark();
                    world.remove(id);
                    if (audit.net_sound_for({id})) {
                        audit.coupled_ids.erase(id);
                        gone.insert(id);
                        audit.owned[idx] = invalid;
                        ++net_pruned;
                        again = true;
                        state_changed = true;
                        continue;
                    }
                    world.rollback(mark);
                    if (is_coupled_item) continue;
                    if (layers_hit.size() == 1 && board.rules.layers[*layers_hit.begin()].kind == LayerKind::signal) {
                        const std::size_t on = *layers_hit.begin();
                        const Point c = item.shape.core[0];
                        std::vector<Item> bridges;
                        for (const std::size_t other_id : met) {
                            if (other_id == id) continue;
                            const Item& other = world.item(other_id);
                            if (other.net != net || other.kind == ItemKind::keepout || !NetAudit::compatible(item, other) || other.first > on || on > other.last) continue;
                            Point pt = centre_of(other);
                            Nm rad = std::min(item.shape.radius, (audit.entry.track + 1) / 2);
                            if (other.kind == ItemKind::track && other.shape.count >= 2) {
                                pt = length_of(c, other.shape.core[0]) <= length_of(c, other.shape.core[1]) ? other.shape.core[0] : other.shape.core[1];
                                rad = std::min(item.shape.radius, other.shape.radius);
                            }
                            rad = std::max(rad, (stub_floor_width(board, audit.entry) + 1) / 2);
                            if (pt == c) continue;
                            Item bridge{ItemKind::track, net, on, on, capsule(c, pt, rad), 0, item.owner, 0, item.sense, 0};
                            bridges.push_back(bridge);
                        }
                        if (!bridges.empty()) {
                            const std::size_t bridge_mark = world.mark();
                            world.remove(id);
                            bool ok = true;
                            std::vector<std::size_t> laid;
                            for (const Item& bridge : bridges) {
                                if (!within(bridge.shape, board.outline, board.rules.edge_clearance) || world.conflict(bridge) || track_crosses_split(board, bridge)) {
                                    ok = false;
                                    break;
                                }
                                laid.push_back(world.add(bridge));
                            }
                            std::vector<std::size_t> affected{id};
                            affected.insert(affected.end(), laid.begin(), laid.end());
                            if (ok && audit.net_sound_for(affected)) {
                                audit.inherit_terms(id, laid);
                                gone.insert(id);
                                audit.owned[idx] = invalid;
                                for (const std::size_t bid : laid) {
                                    added_bridges.push_back(bid);
                                    audit.owned.push_back(bid);
                                }
                                ++net_pruned;
                                again = true;
                                state_changed = true;
                                continue;
                            }
                            world.rollback(bridge_mark);
                        }
                    }
                    continue;
                }
                if (item.kind != ItemKind::track || item.shape.count < 2) continue;
                const Point p0 = item.shape.core[0], p1 = item.shape.core[1];
                const std::vector<std::size_t> neighbors = world.meeting(item);
                bool stacked_dup = false;
                if (!is_coupled_item) {
                    for (const std::size_t other_id : neighbors) {
                        if (other_id == id) continue;
                        const Item& other = world.item(other_id);
                        if (other.kind != ItemKind::track || other.net != net || other.first != item.first || !NetAudit::compatible(item, other) || other.shape.count < 2) continue;
                        const Point q0 = other.shape.core[0], q1 = other.shape.core[1];
                        const Shape other_line = capsule(q0, q1, 0);
                        if (!touching(disc(p0, 1), other_line) || !touching(disc(p1, 1), other_line)) continue;
                        const bool col = cross128(q0, q1, p0) == 0 && cross128(q0, q1, p1) == 0;
                        const Shape item_line = capsule(p0, p1, 0);
                        if (other.shape.radius >= item.shape.radius || (col && !(touching(disc(q0, 1), item_line) && touching(disc(q1, 1), item_line)))) {
                            stacked_dup = true;
                            break;
                        }
                    }
                }
                if (stacked_dup) {
                    const std::size_t mark = world.mark();
                    world.remove(id);
                    if (audit.net_sound_for({id})) {
                        gone.insert(id);
                        audit.owned[idx] = invalid;
                        ++net_pruned;
                        again = true;
                        state_changed = true;
                        continue;
                    }
                    world.rollback(mark);
                }
                std::size_t total_compat = 0;
                for (const std::size_t other_id : neighbors) {
                    if (other_id == id) continue;
                    const Item& other = world.item(other_id);
                    if (other.net == net && other.kind != ItemKind::keepout && NetAudit::compatible(item, other) && other.first <= item.first && item.first <= other.last) ++total_compat;
                }
                const auto anchors_at = [&](Point end) {
                    std::vector<std::size_t> hits;
                    if (!item.sense && board.rules.layers[item.first].kind == LayerKind::plane && board.rules.layers[item.first].carries(net) &&
                        board.rules.layers[item.first].holds(net, end, item.shape.radius, world.plane(item.first)))
                        hits.push_back(invalid);
                    const Shape tip = disc(end, 0);
                    const Shape line_tip = disc(end, 1);
                    for (const std::size_t other_id : neighbors) {
                        if (other_id == id) continue;
                        const Item& other = world.item(other_id);
                        if (other.net != net || other.kind == ItemKind::keepout || !NetAudit::compatible(item, other)) continue;
                        if (other.first > item.first || item.first > other.last) continue;
                        if (other.kind == ItemKind::track && other.shape.count >= 2) {
                            if (touching(line_tip, capsule(other.shape.core[0], other.shape.core[1], 0))) hits.push_back(other_id);
                        } else if (other.kind == ItemKind::via) {
                            if (end == other.shape.core[0] || (total_compat == 1 && touching(tip, other.shape))) hits.push_back(other_id);
                        } else if (touching(tip, other.shape)) {
                            hits.push_back(other_id);
                        }
                    }
                    return hits;
                };
                const auto has_unique = [](const std::vector<std::size_t>& mine, const std::vector<std::size_t>& theirs) {
                    return std::any_of(mine.begin(), mine.end(), [&](std::size_t x) { return std::find(theirs.begin(), theirs.end(), x) == theirs.end(); });
                };
                const std::vector<std::size_t> a0_set = anchors_at(p0), a1_set = anchors_at(p1);
                const bool a0 = has_unique(a0_set, a1_set), a1 = has_unique(a1_set, a0_set);
                if (a0 && a1) continue;
                const std::size_t mark = world.mark();
                world.remove(id);
                if (audit.net_sound_for({id})) {
                    audit.coupled_ids.erase(id);
                    gone.insert(id);
                    audit.owned[idx] = invalid;
                    ++net_pruned;
                    again = true;
                    state_changed = true;
                    continue;
                }
                world.rollback(mark);
                const double dx = static_cast<double>(p1.x - p0.x), dy = static_cast<double>(p1.y - p0.y);
                const double len2 = dx * dx + dy * dy;
                if (len2 <= 0) continue;
                double min_t = 1.0, max_t = 0.0;
                bool has_junction = false;
                const auto record_t = [&](double t) {
                    t = std::clamp(t, 0.0, 1.0);
                    if (!has_junction) {
                        min_t = max_t = t;
                        has_junction = true;
                    } else {
                        min_t = std::min(min_t, t);
                        max_t = std::max(max_t, t);
                    }
                };
                const auto project_t = [&](Point pt) {
                    return (static_cast<double>(pt.x - p0.x) * dx + static_cast<double>(pt.y - p0.y) * dy) / len2;
                };
                if (!item.sense && board.rules.layers[item.first].kind == LayerKind::plane && board.rules.layers[item.first].carries(net)) {
                    if (board.rules.layers[item.first].holds(net, p0, item.shape.radius, world.plane(item.first))) record_t(0.0);
                    if (board.rules.layers[item.first].holds(net, p1, item.shape.radius, world.plane(item.first))) record_t(1.0);
                }
                if (a0) record_t(0.0);
                if (a1) record_t(1.0);
                const __int128 rx = static_cast<__int128>(p1.x) - p0.x;
                const __int128 ry = static_cast<__int128>(p1.y) - p0.y;
                for (const std::size_t other_id : neighbors) {
                    if (other_id == id) continue;
                    const Item& other = world.item(other_id);
                    if (other.net != net || other.kind == ItemKind::keepout || !NetAudit::compatible(item, other) || other.first > item.first || item.first > other.last) continue;
                    if (other.kind == ItemKind::track && other.shape.count >= 2) {
                        const Point q0 = other.shape.core[0], q1 = other.shape.core[1];
                        for (std::size_t c = 0; c < 2; ++c)
                            if (touching(disc(other.shape.core[c], other.shape.radius), item.shape)) record_t(project_t(other.shape.core[c]));
                        const __int128 sx = static_cast<__int128>(q1.x) - q0.x;
                        const __int128 sy = static_cast<__int128>(q1.y) - q0.y;
                        const __int128 qpx = static_cast<__int128>(q0.x) - p0.x;
                        const __int128 qpy = static_cast<__int128>(q0.y) - p0.y;
                        const __int128 denom = rx * sy - ry * sx;
                        const __int128 num_t = qpx * sy - qpy * sx;
                        const __int128 num_u = qpx * ry - qpy * rx;
                        if (denom != 0) {
                            const bool u_ok = denom > 0 ? (num_u >= 0 && num_u <= denom) : (num_u <= 0 && num_u >= denom);
                            const bool t_ok = denom > 0 ? (num_t > 0 && num_t < denom) : (num_t < 0 && num_t > denom);
                            if (u_ok && t_ok) record_t(static_cast<double>(num_t) / static_cast<double>(denom));
                        } else if (num_u == 0) {
                            const double t0 = project_t(q0), t1 = project_t(q1);
                            if (std::max(t0, t1) >= 0.0 && std::min(t0, t1) <= 1.0) {
                                record_t(t0);
                                record_t(t1);
                            }
                        }
                    } else {
                        record_t(project_t(centre_of(other)));
                    }
                }
                if (!has_junction) continue;
                const double t_lo = a0 ? 0.0 : min_t;
                const double t_hi = a1 ? 1.0 : max_t;
                if (t_lo >= t_hi || (t_lo <= 0.0 && t_hi >= 1.0)) continue;
                const Point cut0 = t_lo <= 0.0 ? p0 : Point{p0.x + static_cast<Nm>(std::llround(t_lo * dx)), p0.y + static_cast<Nm>(std::llround(t_lo * dy))};
                const Point cut1 = t_hi >= 1.0 ? p1 : Point{p0.x + static_cast<Nm>(std::llround(t_hi * dx)), p0.y + static_cast<Nm>(std::llround(t_hi * dy))};
                const double old_len = length_of(p0, p1);
                std::vector<std::pair<Point, Point>> trim_tries{{cut0, cut1}};
                if (t_lo > 0.0 && t_hi < 1.0) {
                    trim_tries.emplace_back(cut0, p1);
                    trim_tries.emplace_back(p0, cut1);
                }
                for (const auto& [ca, cb] : trim_tries) {
                    if (ca == cb || old_len - length_of(ca, cb) < constants::stub_step.value) continue;
                    Item trimmed = item;
                    trimmed.shape = capsule(ca, cb, item.shape.radius);
                    if (!within(trimmed.shape, board.outline, board.rules.edge_clearance) || track_crosses_split(board, trimmed)) continue;
                    const std::size_t trim_mark = world.mark();
                    world.remove(id);
                    if (!world.conflict(trimmed)) {
                        const std::size_t next_id = world.add(trimmed);
                        if (audit.net_sound_for({id, next_id})) {
                            audit.inherit_terms(id, {next_id});
                            if (is_coupled_item) {
                                audit.coupled_ids.erase(id);
                                audit.coupled_ids.insert(next_id);
                            }
                            replaced[id] = {next_id};
                            audit.owned[idx] = next_id;
                            ++net_pruned;
                            again = true;
                            state_changed = true;
                            break;
                        }
                    }
                    world.rollback(trim_mark);
                }
            }
        }
        if (state_changed) {
            if (audit.net_sound()) {
                audit.finish(replaced, gone, added_bridges);
                total_pruned += net_pruned;
                if (changed) (*changed)[s_idx] = 1;
            } else {
                world.rollback(net_mark);
            }
        }
    }
    return total_pruned;
}

bool centerline_contact(Point a0, Point a1, Point b0, Point b1) {
    if (a0 == b0 || a0 == b1 || a1 == b0 || a1 == b1) return true;
    if (segment_distance(a0, b0, b1) <= 1.0 || segment_distance(a1, b0, b1) <= 1.0 ||
        segment_distance(b0, a0, a1) <= 1.0 || segment_distance(b1, a0, a1) <= 1.0)
        return true;
    const __int128 rx = static_cast<__int128>(a1.x) - a0.x;
    const __int128 ry = static_cast<__int128>(a1.y) - a0.y;
    const __int128 sx = static_cast<__int128>(b1.x) - b0.x;
    const __int128 sy = static_cast<__int128>(b1.y) - b0.y;
    const __int128 denom = rx * sy - ry * sx;
    if (denom == 0) return false;
    const __int128 qpx = static_cast<__int128>(b0.x) - a0.x;
    const __int128 qpy = static_cast<__int128>(b0.y) - a0.y;
    const __int128 num_t = qpx * sy - qpy * sx;
    const __int128 num_u = qpx * ry - qpy * rx;
    const bool t_ok = denom > 0 ? (num_t >= 0 && num_t <= denom) : (num_t <= 0 && num_t >= denom);
    const bool u_ok = denom > 0 ? (num_u >= 0 && num_u <= denom) : (num_u <= 0 && num_u >= denom);
    return t_ok && u_ok;
}

std::size_t snap_butt_joints(World& world, std::vector<State>& states, const std::vector<char>* filter = nullptr, std::vector<char>* changed = nullptr) {
    const Board& board = world.board();
    const std::size_t invalid = std::numeric_limits<std::size_t>::max();
    const double split_gap = constants::min_split_gap.value;
    std::size_t total_closed = 0;
    for (std::size_t s_idx = 0; s_idx < states.size(); ++s_idx) {
        if (filter && !(*filter)[s_idx]) continue;
        State& state = states[s_idx];
        if (state.job.terminals.empty()) continue;
        NetAudit audit(world, state);
        if (audit.owned.empty()) continue;
        const int net = audit.net;
        const std::size_t net_mark = world.mark();
        std::size_t net_closed = 0;
        std::map<std::size_t, std::vector<std::size_t>> replaced;
        std::set<std::size_t> gone;
        std::vector<std::size_t> extra_items;
        bool state_changed = false;
        std::map<std::size_t, std::size_t> owned_pos;
        const std::size_t owned_limit = audit.owned.size();
        for (std::size_t idx = 0; idx < owned_limit; ++idx) {
            const std::size_t id = audit.owned[idx];
            if (id != invalid && world.present(id)) owned_pos[id] = idx;
        }
        std::map<std::size_t, std::vector<std::size_t>> layer_tracks;
        std::set<std::size_t> seen_tracks;
        const auto add_track = [&](std::size_t id) {
            if (id == invalid || !world.present(id) || !seen_tracks.insert(id).second) return;
            const Item& item = world.item(id);
            if (item.kind != ItemKind::track || item.net != net || item.shape.count < 2 || item.shape.core[0] == item.shape.core[1]) return;
            layer_tracks[item.first].push_back(id);
        };
        for (std::size_t id = 0; id < audit.fixed_count; ++id) add_track(id);
        for (const std::size_t id : audit.owned) add_track(id);
        for (auto& layer_entry : layer_tracks) {
            const std::size_t layer = layer_entry.first;
            std::vector<std::size_t>& tracks = layer_entry.second;
            if (tracks.size() < 2) continue;
            std::map<std::size_t, std::size_t> slot_of;
            for (std::size_t i = 0; i < tracks.size(); ++i) slot_of[tracks[i]] = i;
            std::vector<std::size_t> parent(tracks.size());
            std::iota(parent.begin(), parent.end(), std::size_t{0});
            const auto find_root = [&](std::size_t x) {
                while (parent[x] != x) x = parent[x] = parent[parent[x]];
                return x;
            };
            const auto unite = [&](std::size_t a, std::size_t b) {
                const std::size_t ra = find_root(a), rb = find_root(b);
                if (ra != rb) parent[ra] = rb;
            };
            struct OverlapPair {
                std::size_t i = 0, j = 0;
                double min_dist = 0;
            };
            std::vector<OverlapPair> overlaps;
            for (std::size_t i = 0; i < tracks.size(); ++i) {
                const Item& ti = world.item(tracks[i]);
                for (const std::size_t oid : world.meeting(ti)) {
                    const auto found = slot_of.find(oid);
                    if (found == slot_of.end() || found->second <= i) continue;
                    const std::size_t j = found->second;
                    const Item& tj = world.item(tracks[j]);
                    if (!NetAudit::compatible(ti, tj) || !touching(ti.shape, tj.shape)) continue;
                    const double min_d = std::min({
                        segment_distance(ti.shape.core[0], tj.shape.core[0], tj.shape.core[1]),
                        segment_distance(ti.shape.core[1], tj.shape.core[0], tj.shape.core[1]),
                        segment_distance(tj.shape.core[0], ti.shape.core[0], ti.shape.core[1]),
                        segment_distance(tj.shape.core[1], ti.shape.core[0], ti.shape.core[1])
                    });
                    overlaps.push_back({i, j, min_d});
                    if (centerline_contact(ti.shape.core[0], ti.shape.core[1], tj.shape.core[0], tj.shape.core[1])) unite(i, j);
                }
            }
            if (overlaps.empty()) continue;
            std::stable_sort(overlaps.begin(), overlaps.end(), [](const OverlapPair& a, const OverlapPair& b) { return a.min_dist < b.min_dist; });
            std::map<std::tuple<std::size_t, bool, std::string>, std::vector<std::size_t>> anchor_groups;
            for (std::size_t i = 0; i < tracks.size(); ++i) {
                const Item& ti = world.item(tracks[i]);
                const std::string skey = ti.sense ? ti.owner : std::string{};
                for (const Point ep : {ti.shape.core[0], ti.shape.core[1]}) {
                    const Item probe{ItemKind::track, net, layer, layer, disc(ep, 0), 0, ti.owner, 0, ti.sense, 0};
                    for (const std::size_t oid : world.meeting(probe)) {
                        const Item& o = world.item(oid);
                        if (o.net != net || o.first > layer || layer > o.last || !NetAudit::compatible(ti, o)) continue;
                        if ((o.kind == ItemKind::pad && touching(disc(ep, 0), o.shape)) || (o.kind == ItemKind::via && ep == o.shape.core[0]))
                            anchor_groups[{oid, ti.sense, skey}].push_back(i);
                    }
                }
            }
            for (const auto& [akey, group] : anchor_groups)
                for (std::size_t k = 1; k < group.size(); ++k) unite(group[0], group[k]);
            const auto is_ep_deg1 = [&](Point ep, std::size_t self_id, const Item& self_item) {
                const Item probe{ItemKind::track, net, layer, layer, disc(ep, 0), 0, self_item.owner, 0, self_item.sense, 0};
                for (const std::size_t oid : world.meeting(probe)) {
                    if (oid == self_id) continue;
                    const Item& o = world.item(oid);
                    if (o.net != net || o.kind == ItemKind::keepout || o.first > layer || layer > o.last || !NetAudit::compatible(self_item, o)) continue;
                    if (o.kind == ItemKind::pad && touching(disc(ep, 0), o.shape)) return false;
                    if (o.kind == ItemKind::via && ep == o.shape.core[0]) return false;
                    if (o.kind == ItemKind::track && o.shape.count >= 2 && (o.shape.core[0] == ep || o.shape.core[1] == ep)) return false;
                }
                return true;
            };
            const auto no_acute_at_pt = [&](Point vertex, Point next_pt, const Item& ref_item, std::size_t ignore_id) {
                if (vertex == next_pt) return true;
                const Item probe{ItemKind::track, net, layer, layer, disc(vertex, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
                for (const std::size_t oid : world.meeting(probe)) {
                    if (oid == ignore_id) continue;
                    const Item& o = world.item(oid);
                    if (o.kind != ItemKind::track || o.net != net || o.first != layer || !NetAudit::compatible(ref_item, o) || o.shape.count < 2) continue;
                    const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
                    if (q0 == q1) continue;
                    if (q0 == vertex || q1 == vertex) {
                        const Point q_other = q0 == vertex ? q1 : q0;
                        if (dot128(vertex, next_pt, vertex, q_other) > 0) return false;
                    }
                }
                return true;
            };
            const auto seg_exists_on_layer = [&](Point a, Point b, const Item& ref_item) {
                const Item probe{ItemKind::track, net, layer, layer, disc(a, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
                for (const std::size_t oid : world.meeting(probe)) {
                    const Item& o = world.item(oid);
                    if (o.kind != ItemKind::track || o.net != net || o.first != layer || !NetAudit::compatible(ref_item, o) || o.shape.count < 2) continue;
                    const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
                    if ((q0 == a && q1 == b) || (q1 == a && q0 == b)) return true;
                }
                return false;
            };
            const auto seg_strictly_crosses = [&](Point a, Point b, const Item& ref_item) {
                const Item probe{ItemKind::track, net, layer, layer, capsule(a, b, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
                for (const std::size_t oid : world.meeting(probe)) {
                    const Item& o = world.item(oid);
                    if (o.kind != ItemKind::track || o.net != net || o.first != layer || !NetAudit::compatible(ref_item, o) || o.shape.count < 2) continue;
                    const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
                    if (q0 == q1 || a == q0 || a == q1 || b == q0 || b == q1) continue;
                    const __int128 c1 = cross128(a, b, q0), c2 = cross128(a, b, q1);
                    const __int128 c3 = cross128(q0, q1, a), c4 = cross128(q0, q1, b);
                    if (((c1 > 0 && c2 < 0) || (c1 < 0 && c2 > 0)) && ((c3 > 0 && c4 < 0) || (c3 < 0 && c4 > 0))) return true;
                }
                return false;
            };
            for (const OverlapPair& ov : overlaps) {
                const std::size_t i = ov.i, j = ov.j;
                if (find_root(i) == find_root(j)) continue;
                if (!world.present(tracks[i]) || !world.present(tracks[j])) continue;
                const Item ta = world.item(tracks[i]), tb = world.item(tracks[j]);
                if (!NetAudit::compatible(ta, tb) || !touching(ta.shape, tb.shape)) continue;
                if (centerline_contact(ta.shape.core[0], ta.shape.core[1], tb.shape.core[0], tb.shape.core[1])) {
                    unite(i, j);
                    continue;
                }
                struct ButtCand {
                    std::size_t g_slot = 0, h_slot = 0;
                    Point ep{}, other_pt{}, raw_target{}, target{};
                    double dist = 0;
                    bool guest_mutable = false, ep_deg1 = false;
                };
                std::vector<ButtCand> cands;
                for (const auto [g_slot, h_slot] : {std::make_pair(i, j), std::make_pair(j, i)}) {
                    const std::size_t g_id = tracks[g_slot], h_id = tracks[h_slot];
                    const Item& g_it = world.item(g_id);
                    const Item& h_it = world.item(h_id);
                    const bool g_mut = owned_pos.count(g_id) != 0 && audit.coupled_ids.count(g_id) == 0;
                    const Point h0 = h_it.shape.core[0], h1 = h_it.shape.core[1];
                    for (std::size_t end_idx = 0; end_idx < 2; ++end_idx) {
                        const Point ep = g_it.shape.core[end_idx];
                        const Point other_pt = g_it.shape.core[1 - end_idx];
                        const Point raw_target = project_along_leg(h0, h1, ep, false);
                        const double d0 = length_of(raw_target, h0), d1 = length_of(raw_target, h1);
                        Point target = raw_target;
                        if (d0 <= split_gap && d0 <= d1) target = h0;
                        else if (d1 <= split_gap) target = h1;
                        cands.push_back({g_slot, h_slot, ep, other_pt, raw_target, target, segment_distance(ep, h0, h1), g_mut, is_ep_deg1(ep, g_id, g_it)});
                    }
                }
                std::sort(cands.begin(), cands.end(), [](const ButtCand& a, const ButtCand& b) {
                    if (std::abs(a.dist - b.dist) > 1.0) return a.dist < b.dist;
                    if (a.guest_mutable != b.guest_mutable) return a.guest_mutable;
                    if (a.ep_deg1 != b.ep_deg1) return a.ep_deg1;
                    return length_of(a.ep, a.target) < length_of(b.ep, b.target);
                });
                for (const ButtCand& c : cands) {
                    if (c.ep == c.target) {
                        unite(i, j);
                        break;
                    }
                    const Item guest = world.item(tracks[c.g_slot]);
                    const Item host = world.item(tracks[c.h_slot]);
                    const Nm bridge_rad = std::min(guest.shape.radius, host.shape.radius);
                    const Point h0 = host.shape.core[0], h1 = host.shape.core[1];
                    const auto try_commit = [&](bool replace_guest, const std::vector<std::tuple<Point, Point, Nm>>& segs) {
                        const std::size_t mark = world.mark();
                        const std::size_t old_id = tracks[c.g_slot];
                        if (!replace_guest) {
                            for (std::size_t si = 0; si < segs.size(); ++si) {
                                const Point sa = std::get<0>(segs[si]), sb = std::get<1>(segs[si]);
                                if (sa == sb) continue;
                                if (seg_exists_on_layer(sa, sb, guest) || seg_strictly_crosses(sa, sb, guest) ||
                                    !no_acute_at_pt(sa, sb, guest, invalid) || !no_acute_at_pt(sb, sa, guest, invalid))
                                    return false;
                                for (std::size_t sj = si + 1; sj < segs.size(); ++sj) {
                                    const Point qa = std::get<0>(segs[sj]), qb = std::get<1>(segs[sj]);
                                    if ((sa == qa && sb == qb) || (sa == qb && sb == qa)) return false;
                                }
                            }
                        }
                        if (replace_guest) world.remove(old_id);
                        std::vector<std::size_t> laid;
                        bool ok = true;
                        for (const auto& [sa, sb, rad] : segs) {
                            if (sa == sb) continue;
                            Item seg = guest;
                            if (!seg.sense) seg.owner.clear();
                            seg.shape = capsule(sa, sb, rad);
                            if (!within(seg.shape, board.outline, board.rules.edge_clearance) || world.conflict(seg) || track_crosses_split(board, seg)) {
                                ok = false;
                                break;
                            }
                            laid.push_back(world.add(seg));
                        }
                        std::vector<std::size_t> affected{old_id};
                        affected.insert(affected.end(), laid.begin(), laid.end());
                        if (ok && !laid.empty() && (!replace_guest || audit.net_sound_for(affected))) {
                            audit.inherit_terms(old_id, laid);
                            if (replace_guest) {
                                replaced[old_id] = laid;
                                const auto pos_it = owned_pos.find(old_id);
                                if (pos_it != owned_pos.end()) {
                                    audit.owned[pos_it->second] = invalid;
                                    owned_pos.erase(pos_it);
                                }
                                for (const std::size_t nid : laid) {
                                    owned_pos[nid] = audit.owned.size();
                                    audit.owned.push_back(nid);
                                }
                                slot_of.erase(old_id);
                                tracks[c.g_slot] = laid.front();
                                slot_of[laid.front()] = c.g_slot;
                                for (std::size_t k = 1; k < laid.size(); ++k) {
                                    const std::size_t new_slot = tracks.size();
                                    tracks.push_back(laid[k]);
                                    parent.push_back(new_slot);
                                    slot_of[laid[k]] = new_slot;
                                    unite(c.g_slot, new_slot);
                                }
                            } else {
                                for (const std::size_t nid : laid) {
                                    extra_items.push_back(nid);
                                    owned_pos[nid] = audit.owned.size();
                                    audit.owned.push_back(nid);
                                    const std::size_t new_slot = tracks.size();
                                    tracks.push_back(nid);
                                    parent.push_back(new_slot);
                                    slot_of[nid] = new_slot;
                                    unite(c.g_slot, new_slot);
                                }
                            }
                            unite(i, j);
                            ++net_closed;
                            state_changed = true;
                            return true;
                        }
                        world.rollback(mark);
                        return false;
                    };
                    std::vector<Point> targets{c.target};
                    std::array<Point, 2> host_ends = length_of(c.ep, h0) <= length_of(c.ep, h1) ? std::array<Point, 2>{h0, h1} : std::array<Point, 2>{h1, h0};
                    for (const Point& he : host_ends)
                        if (std::find(targets.begin(), targets.end(), he) == targets.end()) targets.push_back(he);
                    bool closed = false;
                    for (const Point& tgt : targets) {
                        if (c.ep == tgt) {
                            unite(i, j);
                            closed = true;
                            break;
                        }
                        if (!closed && c.guest_mutable && c.other_pt != tgt && cross128(c.other_pt, c.ep, tgt) == 0 && dot128(c.other_pt, c.ep, c.ep, tgt) > 0) {
                            closed = try_commit(true, {{c.other_pt, tgt, guest.shape.radius}});
                        }
                        if (!closed && c.guest_mutable && c.ep_deg1 && c.other_pt != tgt) {
                            for (const std::vector<Point>& pts : octilinear_paths(c.other_pt, tgt)) {
                                if (pts.size() < 2) continue;
                                if (pts.size() > 2) {
                                    bool has_micro = false;
                                    for (std::size_t k = 0; k + 1 < pts.size(); ++k)
                                        if (length_of(pts[k], pts[k + 1]) < split_gap) has_micro = true;
                                    if (has_micro) continue;
                                }
                                if (!no_acute_at_pt(c.other_pt, pts[1], guest, tracks[c.g_slot])) continue;
                                if (tgt == h0 || tgt == h1) {
                                    const Point h_other = tgt == h0 ? h1 : h0;
                                    if (dot128(tgt, h_other, tgt, pts[pts.size() - 2]) > 0) continue;
                                }
                                std::vector<std::tuple<Point, Point, Nm>> segs;
                                for (std::size_t k = 0; k + 1 < pts.size(); ++k) segs.emplace_back(pts[k], pts[k + 1], guest.shape.radius);
                                if (try_commit(true, segs)) {
                                    closed = true;
                                    break;
                                }
                            }
                        }
                        if (!closed && c.guest_mutable && c.ep_deg1 && dot128(c.other_pt, c.ep, c.ep, tgt) < 0) {
                            if (const std::optional<Point> proj = project_strict_inside(c.other_pt, c.ep, tgt)) {
                                for (const std::vector<Point>& pts : octilinear_paths(*proj, tgt)) {
                                    if (pts.size() < 2 || dot128(c.other_pt, *proj, *proj, pts[1]) < 0) continue;
                                    if (pts.size() > 2) {
                                        bool has_micro = false;
                                        for (std::size_t k = 0; k + 1 < pts.size(); ++k)
                                            if (length_of(pts[k], pts[k + 1]) < split_gap) has_micro = true;
                                        if (has_micro) continue;
                                    }
                                    if (tgt == h0 || tgt == h1) {
                                        const Point h_other = tgt == h0 ? h1 : h0;
                                        if (dot128(tgt, h_other, tgt, pts[pts.size() - 2]) > 0) continue;
                                    }
                                    std::vector<std::tuple<Point, Point, Nm>> segs{{c.other_pt, *proj, guest.shape.radius}};
                                    for (std::size_t k = 0; k + 1 < pts.size(); ++k) segs.emplace_back(pts[k], pts[k + 1], bridge_rad);
                                    if (try_commit(true, segs)) {
                                        closed = true;
                                        break;
                                    }
                                }
                                if (!closed && dot128(c.other_pt, *proj, *proj, tgt) >= 0) {
                                    closed = try_commit(true, {{c.other_pt, *proj, guest.shape.radius}, {*proj, tgt, bridge_rad}});
                                }
                            }
                        }
                        if (!closed && c.ep != tgt) {
                            for (const std::vector<Point>& pts : octilinear_paths(c.ep, tgt)) {
                                if (pts.size() < 2) continue;
                                if (pts.size() > 2) {
                                    bool has_micro = false;
                                    for (std::size_t k = 0; k + 1 < pts.size(); ++k)
                                        if (length_of(pts[k], pts[k + 1]) < split_gap) has_micro = true;
                                    if (has_micro) continue;
                                }
                                if (dot128(c.other_pt, c.ep, c.ep, pts[1]) < 0) continue;
                                if (tgt == h0 || tgt == h1) {
                                    const Point h_other = tgt == h0 ? h1 : h0;
                                    if (dot128(tgt, h_other, tgt, pts[pts.size() - 2]) > 0) continue;
                                }
                                std::vector<std::tuple<Point, Point, Nm>> segs;
                                for (std::size_t k = 0; k + 1 < pts.size(); ++k) segs.emplace_back(pts[k], pts[k + 1], bridge_rad);
                                if (try_commit(false, segs)) {
                                    closed = true;
                                    break;
                                }
                            }
                        }
                        if (!closed && c.ep != tgt) {
                            closed = try_commit(false, {{c.ep, tgt, bridge_rad}});
                        }
                        if (!closed && tgt == c.target && c.raw_target != c.target && c.ep != c.raw_target) {
                            closed = try_commit(false, {{c.ep, c.raw_target, bridge_rad}});
                        }
                        if (closed) break;
                    }
                    if (closed) break;
                }
            }
        }
        if (state_changed) {
            if (audit.net_sound()) {
                audit.finish(replaced, gone, extra_items);
                total_closed += net_closed;
                if (changed) (*changed)[s_idx] = 1;
            } else {
                world.rollback(net_mark);
            }
        }
    }
    return total_closed;
}

std::size_t split_t_junctions(World& world, std::vector<State>& states, const std::vector<char>* filter = nullptr, std::vector<char>* changed = nullptr) {
    const Board& board = world.board();
    const std::size_t invalid = std::numeric_limits<std::size_t>::max();
    const double split_gap = constants::min_split_gap.value;
    std::size_t total_split = 0;
    for (std::size_t s_idx = 0; s_idx < states.size(); ++s_idx) {
        if (filter && !(*filter)[s_idx]) continue;
        State& state = states[s_idx];
        if (state.job.terminals.empty()) continue;
        NetAudit audit(world, state);
        if (audit.owned.empty()) continue;
        const int net = audit.net;
        const std::size_t net_mark = world.mark();
        std::size_t net_splits = 0;
        std::map<std::size_t, std::vector<std::size_t>> replaced;
        std::set<std::size_t> gone;
        std::vector<std::size_t> extra_items;
        bool state_changed = false;
        const auto linked_between = [&](Point a, Point b, std::size_t layer, const Item& ref_item) {
            const Item probe{ItemKind::track, net, layer, layer, disc(a, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
            for (const std::size_t tid : world.meeting(probe)) {
                const Item& t = world.item(tid);
                if (t.kind != ItemKind::track || t.net != net || t.first != layer || !NetAudit::compatible(ref_item, t) || t.shape.count < 2) continue;
                if ((t.shape.core[0] == a && t.shape.core[1] == b) || (t.shape.core[1] == a && t.shape.core[0] == b)) return true;
            }
            return false;
        };
        const auto ep_unanchored = [&](Point ep, std::size_t other_id, std::size_t layer, const Item& ref_item) {
            const Item probe{ItemKind::track, net, layer, layer, disc(ep, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
            for (const std::size_t oid : world.meeting(probe)) {
                if (oid == other_id) continue;
                const Item& o = world.item(oid);
                if (o.net != net || o.kind == ItemKind::keepout || !NetAudit::compatible(ref_item, o) || o.first > layer || layer > o.last) continue;
                if ((o.kind == ItemKind::pad || o.kind == ItemKind::via) && touching(disc(ep, 0), o.shape)) return false;
                if (o.kind == ItemKind::track && o.shape.count >= 2 && (o.shape.core[0] == ep || o.shape.core[1] == ep)) return false;
            }
            return true;
        };
        const std::size_t base_count = audit.owned.size();
        for (std::size_t idx = 0; idx < base_count; ++idx) {
            const std::size_t id = audit.owned[idx];
            if (id == invalid || !world.present(id) || audit.coupled_ids.count(id) != 0) continue;
            const Item host = world.item(id);
            if (host.kind != ItemKind::track || host.shape.count < 2) continue;
            const Point q0 = host.shape.core[0], q1 = host.shape.core[1];
            if (q0 == q1) continue;
            const bool host_coupled = audit.coupled_ids.count(id) != 0;
            const std::vector<std::size_t> neighbors = world.meeting(host);
            std::vector<std::pair<Point, bool>> splits;
            std::vector<Item> bridges;
            const auto snap_host_pt = [&](Point pt) {
                const double d0 = length_of(pt, q0), d1 = length_of(pt, q1);
                if (d0 <= split_gap && d0 <= d1) return q0;
                if (d1 <= split_gap) return q1;
                return pt;
            };
            const auto already_queued = [&](Point a, Point b) {
                for (const Item& br : bridges) {
                    const Point b0 = br.shape.core[0], b1 = br.shape.core[1];
                    if ((b0 == a && b1 == b) || (b1 == a && b0 == b)) return true;
                }
                return false;
            };
            const auto add_bridge = [&](Point from, Point to, Nm rad, const Item& ref_item, bool closing_butt) {
                if (from == to || linked_between(from, to, host.first, ref_item) || already_queued(from, to)) return true;
                const double dist = length_of(from, to);
                if (!closing_butt && dist < split_gap) return false;
                const auto try_direct = [&]() {
                    if (linked_between(from, to, host.first, ref_item) || already_queued(from, to)) return true;
                    Item seg = ref_item;
                    seg.shape = capsule(from, to, rad);
                    if (within(seg.shape, board.outline, board.rules.edge_clearance) && !world.conflict(seg) && !track_crosses_split(board, seg)) {
                        bridges.push_back(seg);
                        return true;
                    }
                    return false;
                };
                if (dist <= split_gap && closing_butt && try_direct()) return true;
                for (const std::vector<Point>& pts : octilinear_paths(from, to)) {
                    if (pts.size() < 2) continue;
                    if (pts.size() > 2) {
                        bool has_micro = false;
                        for (std::size_t k = 0; k + 1 < pts.size(); ++k)
                            if (length_of(pts[k], pts[k + 1]) < split_gap) has_micro = true;
                        if (has_micro) continue;
                    }
                    std::vector<Item> cand;
                    bool ok = true;
                    for (std::size_t k = 0; k + 1 < pts.size(); ++k) {
                        if (pts[k] == pts[k + 1]) continue;
                        if (!closing_butt && length_of(pts[k], pts[k + 1]) < split_gap) {
                            ok = false;
                            break;
                        }
                        if (linked_between(pts[k], pts[k + 1], host.first, ref_item) || already_queued(pts[k], pts[k + 1])) continue;
                        Item seg = ref_item;
                        seg.shape = capsule(pts[k], pts[k + 1], rad);
                        if (!within(seg.shape, board.outline, board.rules.edge_clearance) || world.conflict(seg) || track_crosses_split(board, seg)) {
                            ok = false;
                            break;
                        }
                        cand.push_back(seg);
                    }
                    if (ok) {
                        bridges.insert(bridges.end(), cand.begin(), cand.end());
                        return true;
                    }
                }
                if (dist <= constants::via_direct_snap_limit.value && try_direct()) return true;
                return false;
            };
            const __int128 rx = static_cast<__int128>(q1.x) - q0.x;
            const __int128 ry = static_cast<__int128>(q1.y) - q0.y;
            for (const std::size_t other_id : neighbors) {
                if (other_id == id || !world.present(other_id)) continue;
                const Item& other = world.item(other_id);
                if (other.kind != ItemKind::track || other.net != net || other.first != host.first || !NetAudit::compatible(host, other) || other.shape.count < 2) continue;
                const Point p0 = other.shape.core[0], p1 = other.shape.core[1];
                if (p0 == p1) continue;
                const Nm bridge_rad = std::min(host.shape.radius, other.shape.radius);
                const bool closing_butt = !centerline_contact(q0, q1, p0, p1);
                for (const Point ep : {p0, p1}) {
                    if (ep == q0 || ep == q1) continue;
                    const double d = segment_distance(ep, q0, q1);
                    if (d <= 1.0) {
                        if (cross128(q0, q1, ep) == 0 && dot128(q0, q1, q0, ep) > 0 && dot128(q0, q1, ep, q1) > 0) {
                            splits.emplace_back(ep, true);
                        } else if (const std::optional<Point> proj = project_strict_inside(q0, q1, ep)) {
                            const Point target = snap_host_pt(*proj);
                            if (target != q0 && target != q1 && length_of(target, q0) >= split_gap && length_of(target, q1) >= split_gap)
                                splits.emplace_back(target, false);
                        }
                    } else if (d <= static_cast<double>(host.shape.radius + other.shape.radius) && ep_unanchored(ep, other_id, host.first, other)) {
                        if (const std::optional<Point> proj = project_strict_inside(q0, q1, ep)) {
                            if (length_of(ep, *proj) <= static_cast<double>(host.shape.radius + other.shape.radius)) {
                                const Point target = snap_host_pt(*proj);
                                if (add_bridge(ep, target, bridge_rad, host, closing_butt) && target != q0 && target != q1)
                                    splits.emplace_back(target, false);
                            }
                        }
                    }
                }
                const __int128 sx = static_cast<__int128>(p1.x) - p0.x;
                const __int128 sy = static_cast<__int128>(p1.y) - p0.y;
                const __int128 denom = rx * sy - ry * sx;
                if (denom != 0) {
                    const __int128 qpx = static_cast<__int128>(p0.x) - q0.x;
                    const __int128 qpy = static_cast<__int128>(p0.y) - q0.y;
                    const __int128 num_t = qpx * sy - qpy * sx;
                    const __int128 num_u = qpx * ry - qpy * rx;
                    const bool t_strict = denom > 0 ? (num_t > 0 && num_t < denom) : (num_t < 0 && num_t > denom);
                    const bool u_strict = denom > 0 ? (num_u > 0 && num_u < denom) : (num_u < 0 && num_u > denom);
                    if (t_strict && u_strict) {
                        const double t = static_cast<double>(num_t) / static_cast<double>(denom);
                        const Point cross_pt{q0.x + static_cast<Nm>(std::llround(t * static_cast<double>(q1.x - q0.x))),
                                             q0.y + static_cast<Nm>(std::llround(t * static_cast<double>(q1.y - q0.y)))};
                        const Point snapped = snap_host_pt(cross_pt);
                        if (snapped != q0 && snapped != q1) {
                            if (cross128(q0, q1, snapped) == 0 && dot128(q0, q1, q0, snapped) > 0 && dot128(q0, q1, snapped, q1) > 0) {
                                splits.emplace_back(snapped, false);
                            } else if (const std::optional<Point> proj = project_strict_inside(q0, q1, snapped)) {
                                const Point target = snap_host_pt(*proj);
                                if (target != q0 && target != q1) splits.emplace_back(target, false);
                            }
                        }
                    }
                }
            }
            if (splits.empty() && bridges.empty()) continue;
            const auto dist2 = [&](Point p) -> __int128 {
                const __int128 dx = static_cast<__int128>(p.x) - q0.x;
                const __int128 dy = static_cast<__int128>(p.y) - q0.y;
                return dx * dx + dy * dy;
            };
            std::sort(splits.begin(), splits.end(), [&](const std::pair<Point, bool>& a, const std::pair<Point, bool>& b) {
                const __int128 da = dist2(a.first), db = dist2(b.first);
                if (da != db) return da < db;
                if (a.second != b.second) return a.second;
                return a.first.x != b.first.x ? a.first.x < b.first.x : a.first.y < b.first.y;
            });
            std::vector<Point> kept_splits;
            std::vector<bool> kept_exact;
            for (const auto& [pt, is_exact] : splits) {
                if (pt == q0 || pt == q1) continue;
                if (length_of(pt, q0) < split_gap || length_of(pt, q1) < split_gap) continue;
                if (!kept_splits.empty() && pt == kept_splits.back()) {
                    if (is_exact) kept_exact.back() = true;
                    continue;
                }
                if (!kept_splits.empty() && length_of(pt, kept_splits.back()) < split_gap) {
                    if (is_exact && !kept_exact.back()) {
                        kept_splits.back() = pt;
                        kept_exact.back() = true;
                    }
                    continue;
                }
                kept_splits.push_back(pt);
                kept_exact.push_back(is_exact);
            }
            if (kept_splits.empty() && bridges.empty()) continue;
            const std::size_t mark = world.mark();
            std::vector<std::size_t> sub_ids, bridge_ids;
            bool ok = true;
            if (!kept_splits.empty()) {
                std::vector<Point> chain;
                chain.push_back(q0);
                chain.insert(chain.end(), kept_splits.begin(), kept_splits.end());
                chain.push_back(q1);
                world.remove(id);
                for (std::size_t k = 0; k + 1 < chain.size(); ++k) {
                    if (chain[k] == chain[k + 1]) continue;
                    Item seg = host;
                    seg.shape = capsule(chain[k], chain[k + 1], host.shape.radius);
                    if (!within(seg.shape, board.outline, board.rules.edge_clearance) || world.conflict(seg) || track_crosses_split(board, seg)) {
                        ok = false;
                        break;
                    }
                    sub_ids.push_back(world.add(seg));
                }
            }
            for (const Item& br : bridges) {
                if (!ok) break;
                if (!within(br.shape, board.outline, board.rules.edge_clearance) || world.conflict(br) || track_crosses_split(board, br)) {
                    ok = false;
                    break;
                }
                bridge_ids.push_back(world.add(br));
            }
            if (ok && (!sub_ids.empty() || !bridge_ids.empty())) {
                if (!sub_ids.empty()) {
                    replaced[id] = sub_ids;
                    audit.owned[idx] = invalid;
                    for (const std::size_t nid : sub_ids) {
                        audit.owned.push_back(nid);
                        if (host_coupled) audit.coupled_ids.insert(nid);
                    }
                }
                for (const std::size_t bid : bridge_ids) {
                    extra_items.push_back(bid);
                    audit.owned.push_back(bid);
                }
                ++net_splits;
                state_changed = true;
            } else {
                world.rollback(mark);
            }
        }
        if (state_changed) {
            if (audit.net_sound()) {
                audit.finish(replaced, gone, extra_items);
                total_split += net_splits;
                if (changed) (*changed)[s_idx] = 1;
            } else {
                world.rollback(net_mark);
            }
        }
    }
    return total_split;
}

std::size_t heal_acute_bends(World& world, std::vector<State>& states, const std::vector<char>* filter = nullptr, std::vector<char>* changed = nullptr) {
    const Board& board = world.board();
    const std::size_t invalid = std::numeric_limits<std::size_t>::max();
    const std::size_t max_passes = static_cast<std::size_t>(constants::acute_heal_passes.value);
    const std::size_t cut_steps = static_cast<std::size_t>(constants::acute_cutback_steps.value);
    const double micro_lim = constants::micro_seg_collapse.value;
    const double cycle_lim = constants::cycle_prune_limit.value;
    const double walk_lim = cycle_lim;
    const double short_bypass_lim = 2.0 * constants::lattice_pitch.value;
    std::size_t total_healed = 0;
    for (std::size_t s_idx = 0; s_idx < states.size(); ++s_idx) {
        if (filter && !(*filter)[s_idx]) continue;
        State& state = states[s_idx];
        if (state.job.terminals.empty()) continue;
        NetAudit audit(world, state);
        if (audit.owned.empty()) continue;
        const int net = audit.net;
        const std::size_t net_mark = world.mark();
        std::size_t net_healed = 0;
        std::map<std::size_t, std::vector<std::size_t>> replaced;
        std::set<std::size_t> gone;
        std::vector<std::size_t> extra_items;
        bool state_changed = false;
        std::set<std::size_t> owned_set;
        for (const std::size_t id : audit.owned)
            if (id != invalid && world.present(id)) owned_set.insert(id);
        const auto build_adj = [&]() {
            std::map<std::tuple<std::size_t, Nm, Nm>, std::vector<std::size_t>> adj;
            for (const std::size_t id : audit.owned) {
                if (id == invalid || !world.present(id) || audit.coupled_ids.count(id) != 0) continue;
                const Item& item = world.item(id);
                if (item.kind != ItemKind::track || item.shape.count < 2 || item.shape.core[0] == item.shape.core[1]) continue;
                adj[{item.first, item.shape.core[0].x, item.shape.core[0].y}].push_back(id);
                adj[{item.first, item.shape.core[1].x, item.shape.core[1].y}].push_back(id);
            }
            return adj;
        };
        const auto mark_dead = [&](std::size_t id) {
            owned_set.erase(id);
            for (std::size_t& slot : audit.owned)
                if (slot == id) slot = invalid;
        };
        const auto is_via_center = [&](Point v, std::size_t layer, const Item& ref_item) {
            const Item probe{ItemKind::track, net, layer, layer, disc(v, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
            for (const std::size_t oid : world.meeting(probe)) {
                const Item& o = world.item(oid);
                if (o.net == net && o.kind == ItemKind::via && o.first <= layer && layer <= o.last &&
                    NetAudit::compatible(ref_item, o) && v == o.shape.core[0])
                    return true;
            }
            return false;
        };
        const auto is_anchored_vertex = [&](Point v, std::size_t layer, const Item& ref_item) {
            const Item probe{ItemKind::track, net, layer, layer, disc(v, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
            for (const std::size_t oid : world.meeting(probe)) {
                const Item& o = world.item(oid);
                if (o.net != net || o.first > layer || layer > o.last || !NetAudit::compatible(ref_item, o)) continue;
                if (o.kind == ItemKind::pad && touching(disc(v, 0), o.shape)) return true;
                if (o.kind == ItemKind::via && v == o.shape.core[0]) return true;
            }
            return false;
        };
        const auto track_degree_at = [&](Point v, std::size_t layer, const Item& ref_item, std::size_t ignore_id) {
            std::size_t deg = 0;
            const Item probe{ItemKind::track, net, layer, layer, disc(v, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
            for (const std::size_t oid : world.meeting(probe)) {
                if (oid == ignore_id) continue;
                const Item& o = world.item(oid);
                if (o.kind != ItemKind::track || o.net != net || o.first != layer || !NetAudit::compatible(ref_item, o) || o.shape.count < 2) continue;
                if (o.shape.core[0] == v || o.shape.core[1] == v) ++deg;
            }
            return deg;
        };
        const auto endpoints_locally_connected = [&](Point p0, Point p1, std::size_t layer, const Item& ref_item) {
            if (p0 == p1) return true;
            std::map<std::pair<Nm, Nm>, double> dist;
            std::set<std::pair<double, std::pair<Nm, Nm>>> open;
            const std::pair<Nm, Nm> start{p0.x, p0.y}, goal{p1.x, p1.y};
            dist[start] = 0.0;
            open.insert({0.0, start});
            while (!open.empty()) {
                const auto [d, uk] = *open.begin();
                open.erase(open.begin());
                if (uk == goal) return true;
                if (d > walk_lim) break;
                const auto dit = dist.find(uk);
                if (dit != dist.end() && d > dit->second) continue;
                const Point u{uk.first, uk.second};
                const Item probe{ItemKind::track, net, layer, layer, disc(u, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
                for (const std::size_t oid : world.meeting(probe)) {
                    const Item& o = world.item(oid);
                    if (o.net != net || o.first > layer || layer > o.last || !NetAudit::compatible(ref_item, o)) continue;
                    if (o.kind == ItemKind::pad && touching(disc(u, 0), o.shape) && touching(disc(p1, 0), o.shape))
                        return true;
                    if (o.kind == ItemKind::via && u == o.shape.core[0] && p1 == o.shape.core[0])
                        return true;
                    if (o.kind != ItemKind::track || o.first != layer || o.shape.count < 2) continue;
                    const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
                    if (q0 == q1 || (q0 != u && q1 != u)) continue;
                    const Point nxt = q0 == u ? q1 : q0;
                    const double nd = d + length_of(u, nxt);
                    if (nd > walk_lim) continue;
                    const std::pair<Nm, Nm> nk{nxt.x, nxt.y};
                    const auto nit = dist.find(nk);
                    if (nit == dist.end() || nd < nit->second) {
                        dist[nk] = nd;
                        open.insert({nd, nk});
                    }
                }
            }
            return false;
        };
        const auto count_acute_at = [&](Point v, std::size_t layer, const Item& ref_item) {
            std::vector<Point> dirs;
            const Item probe{ItemKind::track, net, layer, layer, disc(v, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
            for (const std::size_t oid : world.meeting(probe)) {
                const Item& o = world.item(oid);
                if (o.kind != ItemKind::track || o.net != net || o.first != layer || !NetAudit::compatible(ref_item, o) || o.shape.count < 2) continue;
                const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
                if (q0 == q1) continue;
                if (q0 == v) dirs.push_back(q1);
                else if (q1 == v) dirs.push_back(q0);
            }
            std::size_t count = 0;
            for (std::size_t a = 0; a < dirs.size(); ++a)
                for (std::size_t b = a + 1; b < dirs.size(); ++b)
                    if (dot128(v, dirs[a], v, dirs[b]) > 0) ++count;
            return count;
        };
        const auto no_acute_at = [&](Point vertex, Point next_pt, std::size_t layer, const Item& ref_item, std::size_t ignore1, std::size_t ignore2) {
            if (vertex == next_pt) return true;
            const Item probe{ItemKind::track, net, layer, layer, disc(vertex, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
            for (const std::size_t oid : world.meeting(probe)) {
                if (oid == ignore1 || oid == ignore2) continue;
                const Item& o = world.item(oid);
                if (o.kind != ItemKind::track || o.net != net || o.first != layer || !NetAudit::compatible(ref_item, o) || o.shape.count < 2) continue;
                const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
                if (q0 == q1) continue;
                if (q0 == vertex || q1 == vertex) {
                    const Point q_other = q0 == vertex ? q1 : q0;
                    if (dot128(vertex, next_pt, vertex, q_other) > 0) return false;
                }
            }
            return true;
        };
        const auto exact_seg_exists = [&](Point a, Point b, std::size_t layer, const Item& ref_item, std::size_t ignore1, std::size_t ignore2) {
            const Item probe{ItemKind::track, net, layer, layer, disc(a, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
            for (const std::size_t oid : world.meeting(probe)) {
                if (oid == ignore1 || oid == ignore2) continue;
                const Item& o = world.item(oid);
                if (o.kind != ItemKind::track || o.net != net || o.first != layer || !NetAudit::compatible(ref_item, o) || o.shape.count < 2) continue;
                const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
                if ((q0 == a && q1 == b) || (q1 == a && q0 == b)) return true;
            }
            return false;
        };
        const auto strictly_crosses_same_net = [&](Point a, Point b, std::size_t layer, const Item& ref_item, std::size_t ignore1, std::size_t ignore2) {
            const Item probe{ItemKind::track, net, layer, layer, capsule(a, b, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
            for (const std::size_t oid : world.meeting(probe)) {
                if (oid == ignore1 || oid == ignore2) continue;
                const Item& o = world.item(oid);
                if (o.kind != ItemKind::track || o.net != net || o.first != layer || !NetAudit::compatible(ref_item, o) || o.shape.count < 2) continue;
                const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
                if (q0 == q1 || a == q0 || a == q1 || b == q0 || b == q1) continue;
                const __int128 c1 = cross128(a, b, q0), c2 = cross128(a, b, q1);
                const __int128 c3 = cross128(q0, q1, a), c4 = cross128(q0, q1, b);
                if (((c1 > 0 && c2 < 0) || (c1 < 0 && c2 > 0)) && ((c3 > 0 && c4 < 0) || (c3 < 0 && c4 > 0))) return true;
            }
            return false;
        };
        const auto pieces_valid = [&](const std::vector<Item>& pieces, std::size_t layer, const Item& ref_item, std::size_t ignore1, std::size_t ignore2) {
            if (pieces.empty()) return false;
            for (std::size_t pi = 0; pi < pieces.size(); ++pi) {
                const Point pa = pieces[pi].shape.core[0], pb = pieces[pi].shape.core[1];
                if (pa == pb || length_of(pa, pb) < micro_lim) return false;
                if (exact_seg_exists(pa, pb, layer, ref_item, ignore1, ignore2)) return false;
                if (strictly_crosses_same_net(pa, pb, layer, ref_item, ignore1, ignore2)) return false;
                for (std::size_t pj = pi + 1; pj < pieces.size(); ++pj) {
                    const Point qa = pieces[pj].shape.core[0], qb = pieces[pj].shape.core[1];
                    if ((pa == qa && pb == qb) || (pa == qb && pb == qa)) return false;
                }
            }
            return true;
        };
        const auto commit_replace = [&](std::size_t e1, std::size_t e2, const std::vector<Item>& pieces, bool strict_acute = false) {
            const Item ref1 = world.item(e1);
            const Item ref2 = world.item(e2);
            const std::size_t layer = ref1.first;
            std::set<std::pair<Nm, Nm>> local_verts;
            std::size_t acute_before = 0;
            if (strict_acute) {
                if (!pieces_valid(pieces, layer, ref1, e1, e2)) return false;
                local_verts.insert({ref1.shape.core[0].x, ref1.shape.core[0].y});
                local_verts.insert({ref1.shape.core[1].x, ref1.shape.core[1].y});
                local_verts.insert({ref2.shape.core[0].x, ref2.shape.core[0].y});
                local_verts.insert({ref2.shape.core[1].x, ref2.shape.core[1].y});
                for (const Item& piece : pieces) {
                    local_verts.insert({piece.shape.core[0].x, piece.shape.core[0].y});
                    local_verts.insert({piece.shape.core[1].x, piece.shape.core[1].y});
                }
                for (const auto& [vx, vy] : local_verts) acute_before += count_acute_at({vx, vy}, layer, ref1);
            }
            const std::size_t mark = world.mark();
            world.remove(e1);
            world.remove(e2);
            std::vector<std::size_t> laid;
            bool ok = true;
            for (const Item& piece : pieces) {
                if (piece.shape.core[0] == piece.shape.core[1]) continue;
                if (!within(piece.shape, board.outline, board.rules.edge_clearance) || world.conflict(piece) || track_crosses_split(board, piece)) {
                    ok = false;
                    break;
                }
                laid.push_back(world.add(piece));
            }
            if (ok && !laid.empty()) {
                if (strict_acute) {
                    std::size_t acute_after = 0;
                    for (const auto& [vx, vy] : local_verts) acute_after += count_acute_at({vx, vy}, layer, ref1);
                    if (!(acute_after < acute_before)) {
                        world.rollback(mark);
                        return false;
                    }
                }
                std::vector<std::size_t> affected{e1, e2};
                affected.insert(affected.end(), laid.begin(), laid.end());
                if (audit.net_sound_for(affected)) {
                    audit.inherit_terms(e1, laid);
                    audit.inherit_terms(e2, laid);
                    const bool was_coupled = audit.coupled_ids.count(e1) != 0 || audit.coupled_ids.count(e2) != 0;
                    replaced[e1] = laid;
                    replaced[e2] = laid;
                    mark_dead(e1);
                    mark_dead(e2);
                    for (const std::size_t nid : laid) {
                        audit.owned.push_back(nid);
                        owned_set.insert(nid);
                        if (was_coupled) audit.coupled_ids.insert(nid);
                    }
                    state_changed = true;
                    ++net_healed;
                    return true;
                }
            }
            world.rollback(mark);
            return false;
        };
        const auto commit_replace_one = [&](std::size_t e_mut, const std::vector<Item>& pieces, bool strict_acute = false) {
            const Item ref = world.item(e_mut);
            const std::size_t layer = ref.first;
            std::set<std::pair<Nm, Nm>> local_verts;
            std::size_t acute_before = 0;
            if (strict_acute) {
                if (!pieces_valid(pieces, layer, ref, e_mut, invalid)) return false;
                local_verts.insert({ref.shape.core[0].x, ref.shape.core[0].y});
                local_verts.insert({ref.shape.core[1].x, ref.shape.core[1].y});
                for (const Item& piece : pieces) {
                    local_verts.insert({piece.shape.core[0].x, piece.shape.core[0].y});
                    local_verts.insert({piece.shape.core[1].x, piece.shape.core[1].y});
                }
                for (const auto& [vx, vy] : local_verts) acute_before += count_acute_at({vx, vy}, layer, ref);
            }
            const std::size_t mark = world.mark();
            world.remove(e_mut);
            std::vector<std::size_t> laid;
            bool ok = true;
            for (const Item& piece : pieces) {
                if (piece.shape.core[0] == piece.shape.core[1]) continue;
                if (!within(piece.shape, board.outline, board.rules.edge_clearance) || world.conflict(piece) || track_crosses_split(board, piece)) {
                    ok = false;
                    break;
                }
                laid.push_back(world.add(piece));
            }
            if (ok && !laid.empty()) {
                if (strict_acute) {
                    std::size_t acute_after = 0;
                    for (const auto& [vx, vy] : local_verts) acute_after += count_acute_at({vx, vy}, layer, ref);
                    if (!(acute_after < acute_before)) {
                        world.rollback(mark);
                        return false;
                    }
                }
                std::vector<std::size_t> affected{e_mut};
                affected.insert(affected.end(), laid.begin(), laid.end());
                if (audit.net_sound_for(affected)) {
                    audit.inherit_terms(e_mut, laid);
                    const bool was_coupled = audit.coupled_ids.count(e_mut) != 0;
                    replaced[e_mut] = laid;
                    mark_dead(e_mut);
                    for (const std::size_t nid : laid) {
                        audit.owned.push_back(nid);
                        owned_set.insert(nid);
                        if (was_coupled) audit.coupled_ids.insert(nid);
                    }
                    state_changed = true;
                    ++net_healed;
                    return true;
                }
            }
            world.rollback(mark);
            return false;
        };
        for (std::size_t pass = 0; pass < max_passes; ++pass) {
            bool pass_changed = false;
            {
                const std::size_t snap_count = audit.owned.size();
                for (std::size_t idx = 0; idx < snap_count; ++idx) {
                    const std::size_t id = audit.owned[idx];
                    if (id == invalid || !world.present(id) || audit.coupled_ids.count(id) != 0) continue;
                    const Item item = world.item(id);
                    if (item.kind != ItemKind::track || item.shape.count < 2) continue;
                    const Point p0 = item.shape.core[0], p1 = item.shape.core[1];
                    const double seg_len = p0 == p1 ? 0.0 : length_of(p0, p1);
                    const std::size_t acute_before = count_acute_at(p0, item.first, item) + (p0 == p1 ? std::size_t{0} : count_acute_at(p1, item.first, item));
                    const bool touches_acute = acute_before > 0;
                    const double lim = touches_acute ? cycle_lim : micro_lim;
                    if (p0 != p1 && seg_len > lim) continue;
                    const bool p0_via = is_via_center(p0, item.first, item);
                    const bool p1_via = is_via_center(p1, item.first, item);
                    const bool via_deg_one = (p1_via && !p0_via && track_degree_at(p0, item.first, item, id) == 1) ||
                                             (p0_via && !p1_via && track_degree_at(p1, item.first, item, id) == 1);
                    const std::size_t mark = world.mark();
                    world.remove(id);
                    const std::size_t acute_after = count_acute_at(p0, item.first, item) + (p0 == p1 ? std::size_t{0} : count_acute_at(p1, item.first, item));
                    const bool heals_acute = touches_acute && acute_after < acute_before;
                    const bool closes_loop = seg_len <= micro_lim && acute_after <= acute_before && endpoints_locally_connected(p0, p1, item.first, item);
                    if ((!via_deg_one || heals_acute || closes_loop) && (heals_acute || closes_loop) && audit.net_sound_for({id})) {
                        gone.insert(id);
                        mark_dead(id);
                        state_changed = true;
                        ++net_healed;
                        pass_changed = true;
                    } else {
                        world.rollback(mark);
                    }
                }
            }
            {
                const std::size_t snap_count = audit.owned.size();
                for (std::size_t idx = 0; idx < snap_count; ++idx) {
                    const std::size_t id = audit.owned[idx];
                    if (id == invalid || !world.present(id) || audit.coupled_ids.count(id) != 0) continue;
                    const Item item = world.item(id);
                    if (item.kind != ItemKind::track || item.shape.count < 2) continue;
                    const Point p0 = item.shape.core[0], p1 = item.shape.core[1];
                    const double seg_len = p0 == p1 ? 0.0 : length_of(p0, p1);
                    if (p0 == p1 || seg_len > micro_lim) continue;
                    const bool is_sub_micro = seg_len < micro_lim;
                    const std::size_t layer = item.first;
                    const auto incident_at = [&](Point v) {
                        std::vector<std::size_t> out;
                        const Item probe{ItemKind::track, net, layer, layer, disc(v, 0), 0, item.owner, 0, item.sense, 0};
                        for (const std::size_t oid : world.meeting(probe)) {
                            if (oid == id) continue;
                            const Item& o = world.item(oid);
                            if (o.kind != ItemKind::track || o.net != net || o.first != layer || !NetAudit::compatible(item, o) || o.shape.count < 2) continue;
                            if (o.shape.core[0] == v || o.shape.core[1] == v) out.push_back(oid);
                        }
                        return out;
                    };
                    const auto has_immutable = [&](const std::vector<std::size_t>& inc_list) {
                        return std::any_of(inc_list.begin(), inc_list.end(), [&](std::size_t oid) {
                            return oid < audit.fixed_count || owned_set.count(oid) == 0 || audit.coupled_ids.count(oid) != 0;
                        });
                    };
                    const std::vector<std::size_t> inc0 = incident_at(p0), inc1 = incident_at(p1);
                    const bool imm0 = has_immutable(inc0), imm1 = has_immutable(inc1);
                    if (imm0 && imm1) continue;
                    const bool anch0 = is_anchored_vertex(p0, layer, item), anch1 = is_anchored_vertex(p1, layer, item);
                    std::vector<std::pair<Point, Point>> orderings;
                    if (imm0) orderings.emplace_back(p0, p1);
                    else if (imm1) orderings.emplace_back(p1, p0);
                    else if (anch0 && !anch1) orderings.emplace_back(p0, p1);
                    else if (anch1 && !anch0) orderings.emplace_back(p1, p0);
                    else if (inc0.size() >= inc1.size()) {
                        orderings.emplace_back(p0, p1);
                        orderings.emplace_back(p1, p0);
                    } else {
                        orderings.emplace_back(p1, p0);
                        orderings.emplace_back(p0, p1);
                    }
                    for (const auto& [keep, drop] : orderings) {
                        if (is_via_center(drop, layer, item)) continue;
                        const std::vector<std::size_t> drop_inc = incident_at(drop);
                        if (has_immutable(drop_inc)) continue;
                        std::set<std::pair<Nm, Nm>> local_verts{{keep.x, keep.y}, {drop.x, drop.y}};
                        for (const std::size_t oid : drop_inc) {
                            const Item& o = world.item(oid);
                            const Point far = o.shape.core[0] == drop ? o.shape.core[1] : o.shape.core[0];
                            local_verts.insert({far.x, far.y});
                        }
                        for (const std::size_t oid : incident_at(keep)) {
                            const Item& o = world.item(oid);
                            const Point far = o.shape.core[0] == keep ? o.shape.core[1] : o.shape.core[0];
                            local_verts.insert({far.x, far.y});
                        }
                        std::size_t acute_before = 0;
                        for (const auto& [vx, vy] : local_verts) acute_before += count_acute_at({vx, vy}, layer, item);
                        const std::size_t mark = world.mark();
                        world.remove(id);
                        std::vector<std::pair<std::size_t, std::optional<std::size_t>>> rewired_list;
                        bool ok = true;
                        bool breaks_long_oct = false;
                        for (const std::size_t oid : drop_inc) {
                            if (!world.present(oid)) continue;
                            const Item inc = world.item(oid);
                            const Point far = inc.shape.core[0] == drop ? inc.shape.core[1] : inc.shape.core[0];
                            world.remove(oid);
                            if (far == keep || exact_seg_exists(far, keep, layer, inc, id, oid)) {
                                rewired_list.emplace_back(oid, std::nullopt);
                                continue;
                            }
                            if (!is_sub_micro && is_octilinear(far, drop) && !is_octilinear(far, keep) && length_of(far, keep) > constants::direct_snap_limit.value)
                                breaks_long_oct = true;
                            Item nw = inc;
                            nw.shape = capsule(far, keep, inc.shape.radius);
                            if (!within(nw.shape, board.outline, board.rules.edge_clearance) || world.conflict(nw) || track_crosses_split(board, nw)) {
                                ok = false;
                                break;
                            }
                            rewired_list.emplace_back(oid, world.add(nw));
                        }
                        std::vector<std::size_t> affected{id};
                        for (const auto& [oid, maybe_new] : rewired_list) {
                            affected.push_back(oid);
                            if (maybe_new) affected.push_back(*maybe_new);
                        }
                        if (ok && audit.net_sound_for(affected)) {
                            std::size_t acute_after = 0;
                            for (const auto& [vx, vy] : local_verts) acute_after += count_acute_at({vx, vy}, layer, item);
                            if (acute_after <= acute_before && (is_sub_micro || !breaks_long_oct || acute_after < acute_before)) {
                                gone.insert(id);
                                mark_dead(id);
                                for (const auto& [oid, maybe_new] : rewired_list) {
                                    mark_dead(oid);
                                    if (maybe_new) {
                                        audit.inherit_terms(oid, {*maybe_new});
                                        replaced[oid] = {*maybe_new};
                                        audit.owned.push_back(*maybe_new);
                                        owned_set.insert(*maybe_new);
                                    } else {
                                        gone.insert(oid);
                                    }
                                }
                                state_changed = true;
                                ++net_healed;
                                pass_changed = true;
                                break;
                            }
                        }
                        world.rollback(mark);
                    }
                }
            }
            {
                const auto adj = build_adj();
                for (const auto& [key, inc] : adj) {
                    if (inc.size() != 2) continue;
                    const std::size_t e1 = inc[0], e2 = inc[1];
                    if (e1 == e2 || !world.present(e1) || !world.present(e2) || audit.coupled_ids.count(e1) != 0 || audit.coupled_ids.count(e2) != 0) continue;
                    const Item it1 = world.item(e1), it2 = world.item(e2);
                    if (it1.net != it2.net || it1.first != it2.first || it1.shape.radius != it2.shape.radius || it1.sense != it2.sense || it1.owner != it2.owner) continue;
                    const Point v{std::get<1>(key), std::get<2>(key)};
                    if (is_via_center(v, it1.first, it1)) continue;
                    const Point a = it1.shape.core[0] == v ? it1.shape.core[1] : it1.shape.core[0];
                    const Point b = it2.shape.core[0] == v ? it2.shape.core[1] : it2.shape.core[0];
                    if (a == b || cross128(a, v, b) != 0 || dot128(a, v, v, b) <= 0) continue;
                    Item merged = it1;
                    merged.shape = capsule(a, b, it1.shape.radius);
                    if (commit_replace(e1, e2, {merged})) pass_changed = true;
                }
            }
            {
                const auto adj = build_adj();
                std::set<std::size_t> touched;
                for (const auto& [key, inc] : adj) {
                    const std::size_t layer = std::get<0>(key);
                    const Point v{std::get<1>(key), std::get<2>(key)};
                    bool anchored = false;
                    std::vector<std::size_t> fixed_inc;
                    const Item v_probe{ItemKind::track, net, layer, layer, disc(v, 0), 0, {}, 0};
                    for (const std::size_t oid : world.meeting(v_probe)) {
                        const Item& o = world.item(oid);
                        if (o.net != net || o.first > layer || layer > o.last) continue;
                        if ((o.kind == ItemKind::pad && touching(disc(v, 0), o.shape)) || (o.kind == ItemKind::via && v == o.shape.core[0])) {
                            anchored = true;
                        } else if ((oid < audit.fixed_count || audit.coupled_ids.count(oid) != 0) && o.kind == ItemKind::track && o.first == layer && o.shape.count >= 2 &&
                                   o.shape.core[0] != o.shape.core[1] && (o.shape.core[0] == v || o.shape.core[1] == v)) {
                            if (std::find(fixed_inc.begin(), fixed_inc.end(), oid) == fixed_inc.end()) fixed_inc.push_back(oid);
                        }
                    }
                    if (inc.size() + fixed_inc.size() < 2) continue;
                    const auto make_seg = [&](const Item& base, Point p_from, Point p_to, Nm rad) {
                        Item seg = base;
                        seg.shape = capsule(p_from, p_to, rad);
                        return seg;
                    };
                    bool healed_v = false;
                    const auto try_delete_acute_edge = [&](std::size_t edge_id) -> bool {
                        if (edge_id < audit.fixed_count || !world.present(edge_id) || owned_set.count(edge_id) == 0 || audit.coupled_ids.count(edge_id) != 0)
                            return false;
                        const Item edge_it = world.item(edge_id);
                        if (edge_it.kind != ItemKind::track || edge_it.shape.count < 2) return false;
                        const Point q0 = edge_it.shape.core[0], q1 = edge_it.shape.core[1];
                        if (q0 != q1 && length_of(q0, q1) > cycle_lim) return false;
                        const std::size_t acute_before = count_acute_at(q0, edge_it.first, edge_it) +
                                                         (q0 == q1 ? std::size_t{0} : count_acute_at(q1, edge_it.first, edge_it));
                        if (acute_before == 0) return false;
                        const std::size_t mark = world.mark();
                        world.remove(edge_id);
                        const std::size_t acute_after = count_acute_at(q0, edge_it.first, edge_it) +
                                                        (q0 == q1 ? std::size_t{0} : count_acute_at(q1, edge_it.first, edge_it));
                        if (acute_after < acute_before && audit.net_sound_for({edge_id})) {
                            gone.insert(edge_id);
                            mark_dead(edge_id);
                            touched.insert(edge_id);
                            state_changed = true;
                            ++net_healed;
                            healed_v = true;
                            pass_changed = true;
                            return true;
                        }
                        world.rollback(mark);
                        return false;
                    };
                    for (std::size_t i = 0; i < inc.size() && !healed_v; ++i) {
                        for (std::size_t j = i + 1; j < inc.size() && !healed_v; ++j) {
                            const std::size_t e1 = inc[i], e2 = inc[j];
                            if (e1 == e2 || touched.count(e1) != 0 || touched.count(e2) != 0 || !world.present(e1) || !world.present(e2) ||
                                audit.coupled_ids.count(e1) != 0 || audit.coupled_ids.count(e2) != 0)
                                continue;
                            const Item it1 = world.item(e1), it2 = world.item(e2);
                            if (it1.sense != it2.sense || (it1.sense && it1.owner != it2.owner)) continue;
                            const Point a = it1.shape.core[0] == v ? it1.shape.core[1] : it1.shape.core[0];
                            const Point b = it2.shape.core[0] == v ? it2.shape.core[1] : it2.shape.core[0];
                            if (a == v || b == v || dot128(v, a, v, b) <= 0) continue;
                            const std::size_t first_del = length_of(v, a) <= length_of(v, b) ? e1 : e2;
                            const std::size_t second_del = first_del == e1 ? e2 : e1;
                            if (try_delete_acute_edge(first_del) || try_delete_acute_edge(second_del)) continue;
                            if (!anchored && inc.size() == 2 && fixed_inc.empty()) {
                                for (std::size_t k = cut_steps; k >= 1 && !healed_v; --k) {
                                    const double frac = static_cast<double>(k) / static_cast<double>(cut_steps);
                                    for (std::size_t swap = 0; swap < 2 && !healed_v; ++swap) {
                                        const std::size_t eA = swap == 0 ? e1 : e2, eB = swap == 0 ? e2 : e1;
                                        const Item& itA = swap == 0 ? it1 : it2;
                                        const Item& itB = swap == 0 ? it2 : it1;
                                        const Point ptA = swap == 0 ? a : b, ptB = swap == 0 ? b : a;
                                        const double lA = length_of(v, ptA), lB = length_of(v, ptB);
                                        const double d2 = frac * std::min(lA, lB);
                                        const Point p2 = (k == cut_steps && lB <= lA)
                                                             ? ptB
                                                             : Point{v.x + static_cast<Nm>(std::llround(static_cast<double>(ptB.x - v.x) * d2 / lB)),
                                                                     v.y + static_cast<Nm>(std::llround(static_cast<double>(ptB.y - v.y) * d2 / lB))};
                                        const Point p1 = project_along_leg(v, ptA, p2, true);
                                        if (p1 == v || p2 == v) continue;
                                        if (ptA != p1 && p1 != p2 && dot128(p1, ptA, p1, p2) > 0) continue;
                                        if (p1 != p2 && p2 != ptB && dot128(p2, p1, p2, ptB) > 0) continue;
                                        const Point first_after_a = ptA != p1 ? p1 : (p1 != p2 ? p2 : ptB);
                                        const Point last_before_b = ptB != p2 ? p2 : (p1 != p2 ? p1 : ptA);
                                        if (first_after_a != ptA && !no_acute_at(ptA, first_after_a, layer, itA, eA, eB)) continue;
                                        if (last_before_b != ptB && !no_acute_at(ptB, last_before_b, layer, itB, eA, eB)) continue;
                                        std::vector<Item> pieces;
                                        if (ptA != p1) pieces.push_back(make_seg(itA, ptA, p1, itA.shape.radius));
                                        if (p1 != p2) pieces.push_back(make_seg(itA, p1, p2, std::max(itA.shape.radius, itB.shape.radius)));
                                        if (p2 != ptB) pieces.push_back(make_seg(itB, p2, ptB, itB.shape.radius));
                                        if (commit_replace(eA, eB, pieces, true)) {
                                            touched.insert(eA);
                                            touched.insert(eB);
                                            healed_v = true;
                                            pass_changed = true;
                                        }
                                    }
                                }
                            } else {
                                const bool first_shorter = length_of(v, a) <= length_of(v, b);
                                for (std::size_t swap = 0; swap < 2 && !healed_v; ++swap) {
                                    const bool use_first_as_short = swap == 0 ? first_shorter : !first_shorter;
                                    const std::size_t e_short = use_first_as_short ? e1 : e2;
                                    const std::size_t e_long = use_first_as_short ? e2 : e1;
                                    const Item& it_short = use_first_as_short ? it1 : it2;
                                    const Item& it_long = use_first_as_short ? it2 : it1;
                                    const Point pt_short = use_first_as_short ? a : b;
                                    const Point pt_long = use_first_as_short ? b : a;
                                    for (std::size_t k = cut_steps; k >= 1 && !healed_v; --k) {
                                        const double frac = static_cast<double>(k) / static_cast<double>(cut_steps);
                                        const Point p2 = k == cut_steps
                                                             ? pt_short
                                                             : Point{v.x + static_cast<Nm>(std::llround(static_cast<double>(pt_short.x - v.x) * frac)),
                                                                     v.y + static_cast<Nm>(std::llround(static_cast<double>(pt_short.y - v.y) * frac))};
                                        const Point p1 = project_along_leg(v, pt_long, p2, false);
                                        if (p1 == v || p2 == v) continue;
                                        if (p1 != p2 && dot128(p1, v, p1, p2) > 0) continue;
                                        if (pt_long != p1 && p1 != p2 && dot128(p1, pt_long, p1, p2) > 0) continue;
                                        if (p1 != p2 && p2 != pt_short && dot128(p2, p1, p2, pt_short) > 0) continue;
                                        const Point short_next = pt_short != p2 ? p2 : p1;
                                        if (short_next != pt_short && !no_acute_at(pt_short, short_next, layer, it_short, e_long, e_short)) continue;
                                        if (p1 == pt_long && p1 != p2 && !no_acute_at(pt_long, p2, layer, it_long, e_long, e_short)) continue;
                                        if (p1 != p2 && !no_acute_at(p1, p2, layer, it_short, e_long, e_short)) continue;
                                        std::vector<Item> pieces;
                                        if (pt_long != p1) pieces.push_back(make_seg(it_long, pt_long, p1, it_long.shape.radius));
                                        if (p1 != v) pieces.push_back(make_seg(it_long, p1, v, std::max(it_long.shape.radius, it_short.shape.radius)));
                                        if (pt_short != p2) pieces.push_back(make_seg(it_short, pt_short, p2, it_short.shape.radius));
                                        if (p2 != p1) pieces.push_back(make_seg(it_short, p2, p1, it_short.shape.radius));
                                        if (commit_replace(e_long, e_short, pieces, true)) {
                                            touched.insert(e_long);
                                            touched.insert(e_short);
                                            healed_v = true;
                                            pass_changed = true;
                                            break;
                                        }
                                        if (!healed_v && p2 != p1) {
                                            for (const std::vector<Point>& pts : octilinear_paths(p2, p1)) {
                                                if (pts.size() <= 2) continue;
                                                const Point first_knee = pts[1];
                                                const Point last_knee = pts[pts.size() - 2];
                                                if (pt_short != p2 && dot128(p2, pt_short, p2, first_knee) > 0) continue;
                                                if (pt_short == p2 && !no_acute_at(pt_short, first_knee, layer, it_short, e_long, e_short)) continue;
                                                if (dot128(p1, v, p1, last_knee) > 0) continue;
                                                if (pt_long != p1 && dot128(p1, pt_long, p1, last_knee) > 0) continue;
                                                if (p1 == pt_long && !no_acute_at(pt_long, last_knee, layer, it_long, e_long, e_short)) continue;
                                                std::vector<Item> oct_pieces;
                                                if (pt_long != p1) oct_pieces.push_back(make_seg(it_long, pt_long, p1, it_long.shape.radius));
                                                if (p1 != v) oct_pieces.push_back(make_seg(it_long, p1, v, std::max(it_long.shape.radius, it_short.shape.radius)));
                                                if (pt_short != p2) oct_pieces.push_back(make_seg(it_short, pt_short, p2, it_short.shape.radius));
                                                for (std::size_t m = 0; m + 1 < pts.size(); ++m)
                                                    if (pts[m] != pts[m + 1]) oct_pieces.push_back(make_seg(it_short, pts[m], pts[m + 1], it_short.shape.radius));
                                                if (no_acute_at(p1, last_knee, layer, it_short, e_long, e_short) &&
                                                    commit_replace(e_long, e_short, oct_pieces, true)) {
                                                    touched.insert(e_long);
                                                    touched.insert(e_short);
                                                    healed_v = true;
                                                    pass_changed = true;
                                                    break;
                                                }
                                            }
                                        }
                                    }
                                    if (!healed_v && length_of(v, pt_short) <= short_bypass_lim && pt_short != pt_long &&
                                        no_acute_at(pt_short, pt_long, layer, it_short, e_long, e_short) &&
                                        no_acute_at(pt_long, pt_short, layer, it_long, e_long, e_short)) {
                                        const Nm bypass_rad = std::max(it_long.shape.radius, it_short.shape.radius);
                                        if (commit_replace(e_long, e_short, {make_seg(it_short, pt_short, pt_long, bypass_rad)}, true)) {
                                            touched.insert(e_long);
                                            touched.insert(e_short);
                                            healed_v = true;
                                            pass_changed = true;
                                        } else if (dot128(pt_long, v, pt_long, pt_short) <= 0 &&
                                                   commit_replace(e_long, e_short, {make_seg(it_long, v, pt_long, it_long.shape.radius), make_seg(it_short, pt_short, pt_long, it_short.shape.radius)}, true)) {
                                            touched.insert(e_long);
                                            touched.insert(e_short);
                                            healed_v = true;
                                            pass_changed = true;
                                        }
                                    }
                                }
                            }
                        }
                    }
                    for (std::size_t i = 0; i < inc.size() && !healed_v; ++i) {
                        const std::size_t e_short = inc[i];
                        if (touched.count(e_short) != 0 || !world.present(e_short) || audit.coupled_ids.count(e_short) != 0) continue;
                        const Item it_short = world.item(e_short);
                        const Point pt_short = it_short.shape.core[0] == v ? it_short.shape.core[1] : it_short.shape.core[0];
                        if (pt_short == v) continue;
                        for (const std::size_t e_long : fixed_inc) {
                            if (healed_v || !world.present(e_long)) continue;
                            const Item it_long = world.item(e_long);
                            if (!NetAudit::compatible(it_short, it_long)) continue;
                            const Point pt_long = it_long.shape.core[0] == v ? it_long.shape.core[1] : it_long.shape.core[0];
                            if (pt_long == v || dot128(v, pt_short, v, pt_long) <= 0) continue;
                            if (try_delete_acute_edge(e_short)) continue;
                            if (!is_anchored_vertex(pt_short, layer, it_short) &&
                                !(board.rules.layers[layer].kind == LayerKind::plane && board.rules.layers[layer].carries(net) &&
                                  board.rules.layers[layer].holds(net, pt_short, it_short.shape.radius, world.plane(layer)))) {
                                std::vector<std::size_t> pt_short_inc;
                                const Item s_probe{ItemKind::track, net, layer, layer, disc(pt_short, 0), 0, it_short.owner, 0, it_short.sense, 0};
                                for (const std::size_t oid : world.meeting(s_probe)) {
                                    if (oid == e_short || !world.present(oid)) continue;
                                    const Item& o = world.item(oid);
                                    if (o.kind != ItemKind::track || o.net != net || o.first != layer || !NetAudit::compatible(it_short, o) || o.shape.count < 2) continue;
                                    if (o.shape.core[0] == o.shape.core[1]) continue;
                                    if (o.shape.core[0] == pt_short || o.shape.core[1] == pt_short) pt_short_inc.push_back(oid);
                                }
                                if (pt_short_inc.size() == 1) {
                                    const std::size_t e_prev = pt_short_inc.front();
                                    if (e_prev != e_short && touched.count(e_prev) == 0 && e_prev >= audit.fixed_count &&
                                        audit.coupled_ids.count(e_prev) == 0 && owned_set.count(e_prev) != 0) {
                                        const Item it_prev = world.item(e_prev);
                                        if (it_prev.net == it_short.net && it_prev.first == it_short.first &&
                                            it_prev.shape.radius == it_short.shape.radius) {
                                            const Point p_far = it_prev.shape.core[0] == pt_short ? it_prev.shape.core[1] : it_prev.shape.core[0];
                                            if (p_far != pt_short && p_far != v) {
                                                for (const std::vector<Point>& pts : octilinear_paths(p_far, v)) {
                                                    if (pts.size() < 2) continue;
                                                    const Point pen = pts[pts.size() - 2];
                                                    if (dot128(v, pen, v, pt_long) > 0) continue;
                                                    if (!no_acute_at(p_far, pts[1], layer, it_prev, e_prev, e_short)) continue;
                                                    if (!no_acute_at(v, pen, layer, it_short, e_prev, e_short)) continue;
                                                    bool knee_ok = true;
                                                    for (std::size_t m = 1; m + 1 < pts.size() && knee_ok; ++m) {
                                                        if (dot128(pts[m], pts[m - 1], pts[m], pts[m + 1]) > 0 ||
                                                            !no_acute_at(pts[m], pts[m - 1], layer, it_short, e_prev, e_short) ||
                                                            !no_acute_at(pts[m], pts[m + 1], layer, it_short, e_prev, e_short))
                                                            knee_ok = false;
                                                    }
                                                    if (!knee_ok) continue;
                                                    std::vector<Item> pieces;
                                                    for (std::size_t m = 0; m + 1 < pts.size(); ++m)
                                                        if (pts[m] != pts[m + 1]) pieces.push_back(make_seg(it_short, pts[m], pts[m + 1], it_short.shape.radius));
                                                    if (commit_replace(e_prev, e_short, pieces, true)) {
                                                        touched.insert(e_prev);
                                                        touched.insert(e_short);
                                                        healed_v = true;
                                                        pass_changed = true;
                                                        break;
                                                    }
                                                }
                                                if (!healed_v && p_far != v && dot128(v, p_far, v, pt_long) <= 0 &&
                                                    no_acute_at(p_far, v, layer, it_prev, e_prev, e_short) &&
                                                    no_acute_at(v, p_far, layer, it_short, e_prev, e_short) &&
                                                    commit_replace(e_prev, e_short, {make_seg(it_short, p_far, v, it_short.shape.radius)}, true)) {
                                                    touched.insert(e_prev);
                                                    touched.insert(e_short);
                                                    healed_v = true;
                                                    pass_changed = true;
                                                }
                                                if (healed_v) break;
                                            }
                                        }
                                    }
                                }
                            }
                            for (std::size_t k = cut_steps; k >= 1 && !healed_v; --k) {
                                const double frac = static_cast<double>(k) / static_cast<double>(cut_steps);
                                const Point p2 = k == cut_steps
                                                     ? pt_short
                                                     : Point{v.x + static_cast<Nm>(std::llround(static_cast<double>(pt_short.x - v.x) * frac)),
                                                             v.y + static_cast<Nm>(std::llround(static_cast<double>(pt_short.y - v.y) * frac))};
                                const Point p1 = project_along_leg(v, pt_long, p2, false);
                                if (p1 == v || p2 == v) continue;
                                if (p1 != pt_long && audit.coupled_ids.count(e_long) != 0) continue;
                                if (p1 != p2 && dot128(p1, v, p1, p2) > 0) continue;
                                if (pt_long != p1 && p1 != p2 && dot128(p1, pt_long, p1, p2) > 0) continue;
                                if (p1 != p2 && p2 != pt_short && dot128(p2, p1, p2, pt_short) > 0) continue;
                                const Point short_next = pt_short != p2 ? p2 : p1;
                                if (short_next != pt_short && !no_acute_at(pt_short, short_next, layer, it_short, e_long, e_short)) continue;
                                if (p1 == pt_long && p1 != p2 && !no_acute_at(pt_long, p2, layer, it_long, e_long, e_short)) continue;
                                if (p1 != p2 && !no_acute_at(p1, p2, layer, it_short, e_long, e_short)) continue;
                                std::vector<Item> pieces;
                                if (pt_short != p2) pieces.push_back(make_seg(it_short, pt_short, p2, it_short.shape.radius));
                                if (p2 != p1) pieces.push_back(make_seg(it_short, p2, p1, it_short.shape.radius));
                                if (commit_replace_one(e_short, pieces, true)) {
                                    touched.insert(e_short);
                                    healed_v = true;
                                    pass_changed = true;
                                    break;
                                }
                                if (!healed_v && p2 != p1) {
                                    for (const std::vector<Point>& pts : octilinear_paths(p2, p1)) {
                                        if (pts.size() <= 2) continue;
                                        const Point first_knee = pts[1];
                                        const Point last_knee = pts[pts.size() - 2];
                                        if (pt_short != p2 && dot128(p2, pt_short, p2, first_knee) > 0) continue;
                                        if (pt_short == p2 && !no_acute_at(pt_short, first_knee, layer, it_short, e_long, e_short)) continue;
                                        if (dot128(p1, v, p1, last_knee) > 0) continue;
                                        if (pt_long != p1 && dot128(p1, pt_long, p1, last_knee) > 0) continue;
                                        if (p1 == pt_long && !no_acute_at(pt_long, last_knee, layer, it_long, e_long, e_short)) continue;
                                        std::vector<Item> oct_pieces;
                                        if (pt_short != p2) oct_pieces.push_back(make_seg(it_short, pt_short, p2, it_short.shape.radius));
                                        for (std::size_t m = 0; m + 1 < pts.size(); ++m)
                                            if (pts[m] != pts[m + 1]) oct_pieces.push_back(make_seg(it_short, pts[m], pts[m + 1], it_short.shape.radius));
                                        if (no_acute_at(p1, last_knee, layer, it_short, e_long, e_short) &&
                                            commit_replace_one(e_short, oct_pieces, true)) {
                                            touched.insert(e_short);
                                            healed_v = true;
                                            pass_changed = true;
                                            break;
                                        }
                                    }
                                }
                            }
                            if (!healed_v && length_of(v, pt_short) <= short_bypass_lim && pt_short != pt_long &&
                                dot128(pt_long, v, pt_long, pt_short) <= 0 &&
                                no_acute_at(pt_short, pt_long, layer, it_short, e_long, e_short) &&
                                no_acute_at(pt_long, pt_short, layer, it_long, e_long, e_short)) {
                                if (commit_replace_one(e_short, {make_seg(it_short, pt_short, pt_long, it_short.shape.radius)}, true)) {
                                    touched.insert(e_short);
                                    healed_v = true;
                                    pass_changed = true;
                                }
                            }
                        }
                    }
                }
            }
            if (!pass_changed) break;
        }
        if (state_changed) {
            if (audit.net_sound()) {
                audit.finish(replaced, gone, extra_items);
                total_healed += net_healed;
                if (changed) (*changed)[s_idx] = 1;
            } else {
                world.rollback(net_mark);
            }
        }
    }
    return total_healed;
}

std::size_t final_dedup_and_merge(World& world, std::vector<State>& states, const std::vector<char>* filter = nullptr, std::vector<char>* changed = nullptr) {
    const Board& board = world.board();
    const std::size_t invalid = std::numeric_limits<std::size_t>::max();
    std::size_t total_swept = 0;
    for (std::size_t s_idx = 0; s_idx < states.size(); ++s_idx) {
        if (filter && !(*filter)[s_idx]) continue;
        State& state = states[s_idx];
        if (state.job.terminals.empty()) continue;
        NetAudit audit(world, state);
        if (audit.owned.empty()) continue;
        const int net = audit.net;
        const std::size_t net_mark = world.mark();
        std::size_t net_changes = 0;
        std::map<std::size_t, std::vector<std::size_t>> replaced;
        std::set<std::size_t> gone;
        std::vector<std::size_t> extra_items;
        bool state_changed = false;
        using SegKey = std::tuple<std::size_t, Nm, Nm, Nm, Nm, bool, std::string>;
        const auto make_key = [](const Item& item) -> SegKey {
            const Point p0 = item.shape.core[0], p1 = item.shape.core[1];
            const bool swap = p1.x < p0.x || (p1.x == p0.x && p1.y < p0.y);
            const Point lo = swap ? p1 : p0, hi = swap ? p0 : p1;
            return {item.first, lo.x, lo.y, hi.x, hi.y, item.sense, item.sense ? item.owner : std::string{}};
        };
        std::map<SegKey, Nm> fixed_segs;
        for (std::size_t id = 0; id < audit.fixed_count; ++id) {
            if (!world.present(id)) continue;
            const Item& item = world.item(id);
            if (item.kind != ItemKind::track || item.net != net || item.shape.count < 2 || item.shape.core[0] == item.shape.core[1]) continue;
            const SegKey key = make_key(item);
            const auto found = fixed_segs.find(key);
            if (found == fixed_segs.end() || item.shape.radius > found->second) fixed_segs[key] = item.shape.radius;
        }
        std::map<SegKey, std::vector<std::size_t>> owned_groups;
        std::map<std::size_t, std::size_t> owned_slot;
        const std::size_t owned_limit = audit.owned.size();
        for (std::size_t idx = 0; idx < owned_limit; ++idx) {
            const std::size_t id = audit.owned[idx];
            if (id == invalid || !world.present(id)) continue;
            owned_slot[id] = idx;
            const Item& item = world.item(id);
            if (item.kind != ItemKind::track || item.net != net) continue;
            if (item.shape.count < 2 || item.shape.core[0] == item.shape.core[1]) {
                if (audit.coupled_ids.count(id) == 0) {
                    const std::size_t z_mark = world.mark();
                    world.remove(id);
                    if (audit.net_sound_for({id})) {
                        gone.insert(id);
                        audit.owned[idx] = invalid;
                        state_changed = true;
                        ++net_changes;
                    } else {
                        world.rollback(z_mark);
                    }
                }
                continue;
            }
            owned_groups[make_key(item)].push_back(id);
        }
        for (const auto& [key, group] : owned_groups) {
            const auto fixed_it = fixed_segs.find(key);
            const Nm fixed_r = fixed_it != fixed_segs.end() ? fixed_it->second : Nm{-1};
            std::size_t keep = invalid;
            if (fixed_r >= 0) {
                for (const std::size_t id : group) {
                    if (audit.coupled_ids.count(id) != 0 || world.item(id).shape.radius > fixed_r) {
                        if (keep == invalid || world.item(id).shape.radius > world.item(keep).shape.radius) keep = id;
                    }
                }
            } else if (group.size() > 1) {
                keep = group.front();
                for (std::size_t k = 1; k < group.size(); ++k) {
                    const std::size_t cand = group[k];
                    const bool keep_c = audit.coupled_ids.count(keep) != 0;
                    const bool cand_c = audit.coupled_ids.count(cand) != 0;
                    if ((cand_c && !keep_c) || (cand_c == keep_c && world.item(cand).shape.radius > world.item(keep).shape.radius)) keep = cand;
                }
            } else {
                continue;
            }
            for (const std::size_t id : group) {
                if (id == keep || audit.coupled_ids.count(id) != 0 || !world.present(id)) continue;
                world.remove(id);
                gone.insert(id);
                const auto sit = owned_slot.find(id);
                if (sit != owned_slot.end()) audit.owned[sit->second] = invalid;
                state_changed = true;
                ++net_changes;
            }
        }
        const auto has_via_center = [&](Point v, std::size_t layer, const Item& ref_item) {
            const Item probe{ItemKind::track, net, layer, layer, disc(v, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
            for (const std::size_t oid : world.meeting(probe)) {
                const Item& o = world.item(oid);
                if (o.net == net && o.kind == ItemKind::via && o.first <= layer && layer <= o.last &&
                    NetAudit::compatible(ref_item, o) && v == o.shape.core[0])
                    return true;
            }
            return false;
        };
        const auto run_collinear_merge = [&]() {
            for (bool merged_any = true; merged_any;) {
                merged_any = false;
                std::map<std::tuple<std::size_t, Nm, Nm>, std::vector<std::size_t>> adj;
                std::set<std::size_t> mutable_ids;
                for (const std::size_t id : audit.owned) {
                    if (id == invalid || !world.present(id)) continue;
                    const Item& item = world.item(id);
                    if (item.kind != ItemKind::track || item.net != net || item.shape.count < 2 || item.shape.core[0] == item.shape.core[1]) continue;
                    adj[{item.first, item.shape.core[0].x, item.shape.core[0].y}].push_back(id);
                    adj[{item.first, item.shape.core[1].x, item.shape.core[1].y}].push_back(id);
                    if (audit.coupled_ids.count(id) == 0) mutable_ids.insert(id);
                }
                for (std::size_t id = 0; id < audit.fixed_count; ++id) {
                    if (!world.present(id)) continue;
                    const Item& item = world.item(id);
                    if (item.kind != ItemKind::track || item.net != net || item.shape.count < 2 || item.shape.core[0] == item.shape.core[1]) continue;
                    adj[{item.first, item.shape.core[0].x, item.shape.core[0].y}].push_back(id);
                    adj[{item.first, item.shape.core[1].x, item.shape.core[1].y}].push_back(id);
                }
                for (const auto& [key, inc] : adj) {
                    if (inc.size() != 2) continue;
                    const std::size_t e1 = inc[0], e2 = inc[1];
                    if (e1 == e2 || !world.present(e1) || !world.present(e2) || mutable_ids.count(e1) == 0 || mutable_ids.count(e2) == 0) continue;
                    const Item it1 = world.item(e1), it2 = world.item(e2);
                    if (it1.net != it2.net || it1.first != it2.first || it1.shape.radius != it2.shape.radius || it1.sense != it2.sense || it1.owner != it2.owner) continue;
                    const Point v{std::get<1>(key), std::get<2>(key)};
                    if (has_via_center(v, it1.first, it1)) continue;
                    const Point a = it1.shape.core[0] == v ? it1.shape.core[1] : it1.shape.core[0];
                    const Point b = it2.shape.core[0] == v ? it2.shape.core[1] : it2.shape.core[0];
                    if (a == b || cross128(a, v, b) != 0 || dot128(a, v, v, b) <= 0) continue;
                    Item merged = it1;
                    merged.shape = capsule(a, b, it1.shape.radius);
                    if (!within(merged.shape, board.outline, board.rules.edge_clearance) || track_crosses_split(board, merged)) continue;
                    const std::size_t step_mark = world.mark();
                    world.remove(e1);
                    world.remove(e2);
                    if (world.conflict(merged)) {
                        world.rollback(step_mark);
                        continue;
                    }
                    const std::size_t nid = world.add(merged);
                    audit.inherit_terms(e1, {nid});
                    audit.inherit_terms(e2, {nid});
                    replaced[e1] = {nid};
                    replaced[e2] = {nid};
                    for (std::size_t& slot : audit.owned)
                        if (slot == e1 || slot == e2) slot = invalid;
                    audit.owned.push_back(nid);
                    state_changed = true;
                    merged_any = true;
                    ++net_changes;
                }
            }
        };
        run_collinear_merge();
        const double micro_lim = constants::micro_seg_collapse.value;
        bool has_sub_micro = false;
        for (const std::size_t id : audit.owned) {
            if (id == invalid || !world.present(id) || audit.coupled_ids.count(id) != 0) continue;
            const Item& item = world.item(id);
            if (item.kind == ItemKind::track && item.net == net && item.shape.count >= 2 &&
                item.shape.core[0] != item.shape.core[1] && length_of(item.shape.core[0], item.shape.core[1]) < micro_lim) {
                has_sub_micro = true;
                break;
            }
        }
        if (has_sub_micro) {
            std::set<std::size_t> owned_set;
            for (const std::size_t id : audit.owned)
                if (id != invalid && world.present(id)) owned_set.insert(id);
            const auto mark_dead = [&](std::size_t id) {
                owned_set.erase(id);
                for (std::size_t& slot : audit.owned)
                    if (slot == id) slot = invalid;
            };
            const auto is_anchored_v = [&](Point v, std::size_t layer, const Item& ref_item) {
                const Item probe{ItemKind::track, net, layer, layer, disc(v, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
                for (const std::size_t oid : world.meeting(probe)) {
                    const Item& o = world.item(oid);
                    if (o.net != net || o.first > layer || layer > o.last || !NetAudit::compatible(ref_item, o)) continue;
                    if (o.kind == ItemKind::pad && touching(disc(v, 0), o.shape)) return true;
                    if (o.kind == ItemKind::via && v == o.shape.core[0]) return true;
                }
                return false;
            };
            const auto count_acute_v = [&](Point v, std::size_t layer, const Item& ref_item) {
                std::vector<Point> dirs;
                const Item probe{ItemKind::track, net, layer, layer, disc(v, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
                for (const std::size_t oid : world.meeting(probe)) {
                    const Item& o = world.item(oid);
                    if (o.kind != ItemKind::track || o.net != net || o.first != layer || !NetAudit::compatible(ref_item, o) || o.shape.count < 2) continue;
                    const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
                    if (q0 == q1) continue;
                    if (q0 == v) dirs.push_back(q1);
                    else if (q1 == v) dirs.push_back(q0);
                }
                std::size_t count = 0;
                for (std::size_t a = 0; a < dirs.size(); ++a)
                    for (std::size_t b = a + 1; b < dirs.size(); ++b)
                        if (dot128(v, dirs[a], v, dirs[b]) > 0) ++count;
                return count;
            };
            const auto exact_seg_present = [&](Point a, Point b, std::size_t layer, const Item& ref_item, std::size_t ignore1, std::size_t ignore2) {
                const Item probe{ItemKind::track, net, layer, layer, disc(a, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
                for (const std::size_t oid : world.meeting(probe)) {
                    if (oid == ignore1 || oid == ignore2) continue;
                    const Item& o = world.item(oid);
                    if (o.kind != ItemKind::track || o.net != net || o.first != layer || !NetAudit::compatible(ref_item, o) || o.shape.count < 2) continue;
                    const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
                    if ((q0 == a && q1 == b) || (q1 == a && q0 == b)) return true;
                }
                return false;
            };
            bool contracted_any = false;
            const std::size_t snap_count = audit.owned.size();
            for (std::size_t idx = 0; idx < snap_count; ++idx) {
                const std::size_t id = audit.owned[idx];
                if (id == invalid || !world.present(id) || audit.coupled_ids.count(id) != 0) continue;
                const Item item = world.item(id);
                if (item.kind != ItemKind::track || item.net != net || item.shape.count < 2) continue;
                const Point p0 = item.shape.core[0], p1 = item.shape.core[1];
                if (p0 == p1 || length_of(p0, p1) >= micro_lim) continue;
                const std::size_t layer = item.first;
                const auto incident_at = [&](Point v) {
                    std::vector<std::size_t> out;
                    const Item probe{ItemKind::track, net, layer, layer, disc(v, 0), 0, item.owner, 0, item.sense, 0};
                    for (const std::size_t oid : world.meeting(probe)) {
                        if (oid == id) continue;
                        const Item& o = world.item(oid);
                        if (o.kind != ItemKind::track || o.net != net || o.first != layer || !NetAudit::compatible(item, o) || o.shape.count < 2) continue;
                        if (o.shape.core[0] == v || o.shape.core[1] == v) out.push_back(oid);
                    }
                    return out;
                };
                const auto has_immutable = [&](const std::vector<std::size_t>& inc_list) {
                    return std::any_of(inc_list.begin(), inc_list.end(), [&](std::size_t oid) {
                        return oid < audit.fixed_count || owned_set.count(oid) == 0 || audit.coupled_ids.count(oid) != 0;
                    });
                };
                const std::vector<std::size_t> inc0 = incident_at(p0), inc1 = incident_at(p1);
                const bool imm0 = has_immutable(inc0), imm1 = has_immutable(inc1);
                if (imm0 && imm1) continue;
                const bool anch0 = is_anchored_v(p0, layer, item), anch1 = is_anchored_v(p1, layer, item);
                std::vector<std::pair<Point, Point>> orderings;
                if (imm0) orderings.emplace_back(p0, p1);
                else if (imm1) orderings.emplace_back(p1, p0);
                else if (anch0 && !anch1) orderings.emplace_back(p0, p1);
                else if (anch1 && !anch0) orderings.emplace_back(p1, p0);
                else if (inc0.size() >= inc1.size()) {
                    orderings.emplace_back(p0, p1);
                    orderings.emplace_back(p1, p0);
                } else {
                    orderings.emplace_back(p1, p0);
                    orderings.emplace_back(p0, p1);
                }
                for (const auto& [keep, drop] : orderings) {
                    if (has_via_center(drop, layer, item)) continue;
                    const std::vector<std::size_t> drop_inc = incident_at(drop);
                    if (has_immutable(drop_inc)) continue;
                    std::set<std::pair<Nm, Nm>> local_verts{{keep.x, keep.y}, {drop.x, drop.y}};
                    for (const std::size_t oid : drop_inc) {
                        const Item& o = world.item(oid);
                        const Point far = o.shape.core[0] == drop ? o.shape.core[1] : o.shape.core[0];
                        local_verts.insert({far.x, far.y});
                    }
                    for (const std::size_t oid : incident_at(keep)) {
                        const Item& o = world.item(oid);
                        const Point far = o.shape.core[0] == keep ? o.shape.core[1] : o.shape.core[0];
                        local_verts.insert({far.x, far.y});
                    }
                    std::size_t acute_before = 0;
                    for (const auto& [vx, vy] : local_verts) acute_before += count_acute_v({vx, vy}, layer, item);
                    const std::size_t mark = world.mark();
                    world.remove(id);
                    std::vector<std::pair<std::size_t, std::optional<std::size_t>>> rewired_list;
                    bool ok = true;
                    for (const std::size_t oid : drop_inc) {
                        if (!world.present(oid)) continue;
                        const Item inc = world.item(oid);
                        const Point far = inc.shape.core[0] == drop ? inc.shape.core[1] : inc.shape.core[0];
                        world.remove(oid);
                        if (far == keep || exact_seg_present(far, keep, layer, inc, id, oid)) {
                            rewired_list.emplace_back(oid, std::nullopt);
                            continue;
                        }
                        Item nw = inc;
                        nw.shape = capsule(far, keep, inc.shape.radius);
                        if (!within(nw.shape, board.outline, board.rules.edge_clearance) || world.conflict(nw) || track_crosses_split(board, nw)) {
                            ok = false;
                            break;
                        }
                        rewired_list.emplace_back(oid, world.add(nw));
                    }
                    std::vector<std::size_t> affected{id};
                    for (const auto& [oid, maybe_new] : rewired_list) {
                        affected.push_back(oid);
                        if (maybe_new) affected.push_back(*maybe_new);
                    }
                    if (ok && audit.net_sound_for(affected)) {
                        std::size_t acute_after = 0;
                        for (const auto& [vx, vy] : local_verts) acute_after += count_acute_v({vx, vy}, layer, item);
                        if (acute_after <= acute_before) {
                            gone.insert(id);
                            mark_dead(id);
                            for (const auto& [oid, maybe_new] : rewired_list) {
                                mark_dead(oid);
                                if (maybe_new) {
                                    audit.inherit_terms(oid, {*maybe_new});
                                    replaced[oid] = {*maybe_new};
                                    audit.owned.push_back(*maybe_new);
                                    owned_set.insert(*maybe_new);
                                } else {
                                    gone.insert(oid);
                                }
                            }
                            state_changed = true;
                            contracted_any = true;
                            ++net_changes;
                            break;
                        }
                    }
                    world.rollback(mark);
                }
            }
            if (contracted_any) run_collinear_merge();
        }
        if (state_changed) {
            if (audit.net_sound()) {
                audit.finish(replaced, gone, extra_items);
                total_swept += net_changes;
                if (changed) (*changed)[s_idx] = 1;
            } else {
                world.rollback(net_mark);
            }
        }
    }
    return total_swept;
}

std::size_t contract_sub_micron(World& world, std::vector<State>& states, const std::vector<char>* filter = nullptr, std::vector<char>* changed = nullptr) {
    const Board& board = world.board();
    const std::size_t invalid = std::numeric_limits<std::size_t>::max();
    const double seg_lim = constants::sub_micron_seg_limit.value;
    const double acute_cos = constants::sub_micron_acute_cos.value;
    std::size_t total = 0;
    for (std::size_t s_idx = 0; s_idx < states.size(); ++s_idx) {
        if (filter && !(*filter)[s_idx]) continue;
        State& state = states[s_idx];
        if (state.job.terminals.empty()) continue;
        NetAudit audit(world, state);
        if (audit.owned.empty()) continue;
        const int net = audit.net;
        const auto is_short = [&](std::size_t id) {
            if (id == invalid || !world.present(id)) return false;
            const Item& item = world.item(id);
            return item.kind == ItemKind::track && item.net == net && item.shape.count >= 2 && item.shape.core[0] != item.shape.core[1] &&
                   length_of(item.shape.core[0], item.shape.core[1]) < seg_lim;
        };
        if (std::none_of(audit.owned.begin(), audit.owned.end(), is_short)) continue;
        const std::size_t net_mark = world.mark();
        std::size_t net_changes = 0;
        std::map<std::size_t, std::vector<std::size_t>> replaced;
        std::set<std::size_t> gone;
        const std::vector<std::size_t> extra_items;
        bool state_changed = false;
        std::set<std::size_t> owned_set;
        for (const std::size_t id : audit.owned)
            if (id != invalid && world.present(id)) owned_set.insert(id);
        const auto mark_dead = [&](std::size_t id) {
            owned_set.erase(id);
            for (std::size_t& slot : audit.owned)
                if (slot == id) slot = invalid;
        };
        const auto incident_at = [&](Point v, std::size_t layer, const Item& ref_item, std::size_t self) {
            std::vector<std::size_t> out;
            const Item probe{ItemKind::track, net, layer, layer, disc(v, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
            for (const std::size_t oid : world.meeting(probe)) {
                if (oid == self) continue;
                const Item& o = world.item(oid);
                if (o.kind != ItemKind::track || o.net != net || o.first != layer || !NetAudit::compatible(ref_item, o) || o.shape.count < 2) continue;
                if (o.shape.core[0] == v || o.shape.core[1] == v) out.push_back(oid);
            }
            return out;
        };
        const auto anchored_at = [&](Point v, std::size_t layer, const Item& ref_item) {
            const Item probe{ItemKind::track, net, layer, layer, disc(v, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
            for (const std::size_t oid : world.meeting(probe)) {
                const Item& o = world.item(oid);
                if (o.net != net || o.first > layer || layer > o.last || !NetAudit::compatible(ref_item, o)) continue;
                if (o.kind == ItemKind::via && o.shape.core[0] == v) return true;
            }
            return false;
        };
        const auto acute_at = [&](Point v, std::size_t layer, const Item& ref_item) {
            std::vector<Point> dirs;
            const Item probe{ItemKind::track, net, layer, layer, disc(v, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
            for (const std::size_t oid : world.meeting(probe)) {
                const Item& o = world.item(oid);
                if (o.kind != ItemKind::track || o.net != net || o.first != layer || !NetAudit::compatible(ref_item, o) || o.shape.count < 2) continue;
                const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
                if (q0 == q1) continue;
                if (q0 == v) dirs.push_back(q1);
                else if (q1 == v) dirs.push_back(q0);
            }
            std::size_t count = 0;
            for (std::size_t a = 0; a < dirs.size(); ++a)
                for (std::size_t b = a + 1; b < dirs.size(); ++b) {
                    const double la = length_of(v, dirs[a]), lb = length_of(v, dirs[b]);
                    if (la <= 0.0 || lb <= 0.0) continue;
                    const double cosine = (static_cast<double>(dirs[a].x - v.x) * static_cast<double>(dirs[b].x - v.x) +
                                           static_cast<double>(dirs[a].y - v.y) * static_cast<double>(dirs[b].y - v.y)) / (la * lb);
                    if (cosine > acute_cos) ++count;
                }
            return count;
        };
        for (bool again = true; again;) {
            again = false;
            const std::size_t scan = audit.owned.size();
            for (std::size_t idx = 0; idx < scan; ++idx) {
                const std::size_t id = audit.owned[idx];
                if (!is_short(id)) continue;
                const Item item = world.item(id);
                const std::size_t layer = item.first;
                const Point p0 = item.shape.core[0], p1 = item.shape.core[1];
                const std::vector<std::size_t> inc0 = incident_at(p0, layer, item, id), inc1 = incident_at(p1, layer, item, id);
                const auto immovable = [&](const std::vector<std::size_t>& inc) {
                    return std::any_of(inc.begin(), inc.end(), [&](std::size_t oid) {
                        return oid < audit.fixed_count || owned_set.count(oid) == 0;
                    });
                };
                const bool fix0 = immovable(inc0) || anchored_at(p0, layer, item), fix1 = immovable(inc1) || anchored_at(p1, layer, item);
                std::vector<std::pair<Point, Point>> orderings;
                if (!fix1) orderings.emplace_back(p0, p1);
                if (!fix0) orderings.emplace_back(p1, p0);
                if (!fix0 && !fix1 && inc1.size() > inc0.size()) std::swap(orderings.front(), orderings.back());
                for (const auto& ordering : orderings) {
                    const Point keep = ordering.first, drop = ordering.second;
                    const std::vector<std::size_t> drop_inc = drop == p1 ? inc1 : inc0;
                    std::set<std::pair<Nm, Nm>> local{{keep.x, keep.y}, {drop.x, drop.y}};
                    for (const std::size_t oid : drop_inc) {
                        const Item& o = world.item(oid);
                        const Point far = o.shape.core[0] == drop ? o.shape.core[1] : o.shape.core[0];
                        local.insert({far.x, far.y});
                    }
                    std::size_t acute_before = 0;
                    for (const auto& [vx, vy] : local) acute_before += acute_at({vx, vy}, layer, item);
                    const std::size_t mark = world.mark();
                    world.remove(id);
                    bool ok = true;
                    std::vector<std::pair<std::size_t, std::optional<std::size_t>>> rewired;
                    for (const std::size_t oid : drop_inc) {
                        if (!world.present(oid)) continue;
                        const Item inc = world.item(oid);
                        const Point far = inc.shape.core[0] == drop ? inc.shape.core[1] : inc.shape.core[0];
                        world.remove(oid);
                        const std::vector<std::size_t> at_keep = incident_at(keep, layer, inc, invalid);
                        const bool duplicate = std::any_of(at_keep.begin(), at_keep.end(), [&](std::size_t kid) {
                            const Item& k = world.item(kid);
                            return (k.shape.core[0] == far && k.shape.core[1] == keep) || (k.shape.core[1] == far && k.shape.core[0] == keep);
                        });
                        if (far == keep || duplicate) {
                            rewired.emplace_back(oid, std::nullopt);
                            continue;
                        }
                        Item moved = inc;
                        moved.shape = capsule(far, keep, inc.shape.radius);
                        if (!within(moved.shape, board.outline, board.rules.edge_clearance) || world.conflict(moved) || track_crosses_split(board, moved)) {
                            ok = false;
                            break;
                        }
                        rewired.emplace_back(oid, world.add(moved));
                    }
                    std::vector<std::size_t> affected{id};
                    for (const auto& [oid, made] : rewired) {
                        affected.push_back(oid);
                        if (made) affected.push_back(*made);
                    }
                    if (ok && audit.net_sound_for(affected)) {
                        std::size_t acute_after = 0;
                        for (const auto& [vx, vy] : local) acute_after += acute_at({vx, vy}, layer, item);
                        if (acute_after <= acute_before) {
                            gone.insert(id);
                            audit.coupled_ids.erase(id);
                            mark_dead(id);
                            for (const auto& [oid, made] : rewired) {
                                const bool was_coupled = audit.coupled_ids.erase(oid) != 0;
                                mark_dead(oid);
                                if (made) {
                                    audit.inherit_terms(oid, {*made});
                                    replaced[oid] = {*made};
                                    audit.owned.push_back(*made);
                                    owned_set.insert(*made);
                                    if (was_coupled) audit.coupled_ids.insert(*made);
                                } else {
                                    gone.insert(oid);
                                }
                            }
                            state_changed = true;
                            again = true;
                            ++net_changes;
                            break;
                        }
                    }
                    world.rollback(mark);
                }
            }
        }
        if (state_changed) {
            if (audit.net_sound()) {
                audit.finish(replaced, gone, extra_items);
                total += net_changes;
                if (changed) (*changed)[s_idx] = 1;
            } else {
                world.rollback(net_mark);
            }
        }
    }
    return total;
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

}

bool net_has_fixed_pad(const Board& board, int net) {
    return std::any_of(board.fixed.begin(), board.fixed.end(), [net](const Item& item) { return item.kind == ItemKind::pad && item.net == net; });
}

bool overlaps_existing_hole(const World& world, const Item& drilled) {
    if (drilled.drill <= 0) return false;
    const Board& board = world.board();
    if (board.rules.layers.empty()) return false;
    const Point at = drilled.shape.core[0];
    const Nm hole_gap = board.rules.hole_spacing;
    const Item probe{ItemKind::via, no_net, 0, board.rules.layers.size() - 1, disc(at, drilled.drill / 2 + hole_gap), 0, {}};
    bool hit = false;
    world.each_meeting(probe, [&](std::size_t other_id) -> bool {
        const Item& other = world.item(other_id);
        if (other.drill <= 0) return true;
        const double min_dist = static_cast<double>(drilled.drill) / 2.0 + static_cast<double>(other.drill) / 2.0 + static_cast<double>(hole_gap);
        if (length_of(at, centre_of(other)) < min_dist) {
            hit = true;
            return false;
        }
        return true;
    });
    return hit;
}

bool first_lattice_site(Point at, Nm start, Nm reach, const std::function<bool(Point)>& try_place) {
    const Nm step = static_cast<Nm>(constants::lattice_pitch.value);
    if (step <= 0 || reach < start) return false;
    const Nm span = (reach + step - 1) / step;
    std::vector<std::pair<double, Point>> sites;
    for (Nm across = -span; across <= span; ++across)
        for (Nm down = -span; down <= span; ++down) {
            const Point spot{at.x + across * step, at.y + down * step};
            const double away = length_of(spot, at);
            if (away < static_cast<double>(start) || away > static_cast<double>(reach)) continue;
            sites.emplace_back(away, spot);
        }
    std::sort(sites.begin(), sites.end(), [](const std::pair<double, Point>& a, const std::pair<double, Point>& b) {
        if (a.first != b.first) return a.first < b.first;
        return a.second.x != b.second.x ? a.second.x < b.second.x : a.second.y < b.second.y;
    });
    for (const auto& site : sites)
        if (try_place(site.second)) return true;
    return false;
}

std::optional<std::pair<std::size_t, int>> nearest_plane_for(const World& world, std::size_t layer, Point at, const std::set<int>& wanted_nets) {
    const Board& board = world.board();
    std::optional<std::pair<std::size_t, int>> best;
    Nm least = 0;
    for (const bool down : {false, true}) {
        Nm away = 0;
        for (std::size_t steps = 1; down ? layer + steps < board.rules.layers.size() : steps <= layer; ++steps) {
            const std::size_t other = down ? layer + steps : layer - steps;
            const Nm gap = board.rules.layers[down ? other - 1 : other].below;
            away += gap > 0 ? gap : 1;
            const Layer& on = board.rules.layers[other];
            if (on.kind != LayerKind::plane) continue;
            const int pnet = on.net_at(at, world.plane(other));
            if (pnet == no_net) continue;
            if (!wanted_nets.empty() && wanted_nets.count(pnet) == 0) continue;
            if (!best || away < least || (away == least && other < best->first)) {
                best = {other, pnet};
                least = away;
            }
            break;
        }
    }
    return best;
}

std::pair<std::set<std::size_t>, int> reference_planes_to_stitch(const World& world, const std::set<std::size_t>& layers, Point at, const std::set<int>& wanted_nets) {
    const Board& board = world.board();
    for (std::size_t p = 0; p < board.rules.layers.size(); ++p) {
        const Layer& pl = board.rules.layers[p];
        if (pl.kind != LayerKind::plane) continue;
        const int pnet = pl.net_at(at, world.plane(p));
        if (pnet == no_net || (!wanted_nets.empty() && wanted_nets.count(pnet) == 0)) continue;
        const bool all_adj = std::all_of(layers.begin(), layers.end(), [&](std::size_t l) { return (l > p ? l - p : p - l) == 1; });
        if (all_adj) return {{p}, pnet};
    }
    std::set<std::size_t> ref_layers;
    std::set<int> ref_nets;
    for (const std::size_t layer : layers) {
        const auto near = nearest_plane_for(world, layer, at, wanted_nets);
        if (!near) return {{}, no_net};
        ref_layers.insert(near->first);
        ref_nets.insert(near->second);
        const std::size_t dist_layers = layer > near->first ? layer - near->first : near->first - layer;
        if (dist_layers > 1) {
            const bool look_down = near->first < layer;
            for (std::size_t steps = 1; look_down ? layer + steps < board.rules.layers.size() : steps <= layer; ++steps) {
                const std::size_t other = look_down ? layer + steps : layer - steps;
                const Layer& on = board.rules.layers[other];
                if (on.kind != LayerKind::plane) continue;
                const int pnet = on.net_at(at, world.plane(other));
                if (pnet == no_net || pnet != near->second) continue;
                ref_layers.insert(other);
                break;
            }
        }
    }
    if (ref_layers.size() < 2 || ref_nets.size() != 1 || ref_nets.count(no_net) != 0) return {{}, no_net};
    return {std::move(ref_layers), *ref_nets.begin()};
}

void stitch_pair_returns(World& world, const std::vector<std::size_t>& first_items, const std::vector<std::size_t>& second_items,
                         const std::string& name, RunReport& report, Keeper* keeper, bool record_bare) {
    const Board& board = world.board();
    std::vector<std::size_t> ups, downs;
    std::set<std::size_t> seen_up, seen_down;
    for (const std::size_t id : first_items)
        if (world.present(id) && world.item(id).kind == ItemKind::via && seen_up.insert(id).second) ups.push_back(id);
    for (const std::size_t id : second_items)
        if (world.present(id) && world.item(id).kind == ItemKind::via && seen_down.insert(id).second) downs.push_back(id);
    const auto collect_layers = [&](std::size_t via_id, std::set<std::size_t>& layers) {
        const Item& v = world.item(via_id);
        world.each_meeting(v, [&](std::size_t other_id) {
            if (other_id == via_id) return;
            const Item& other = world.item(other_id);
            if (other.net != v.net || other.kind == ItemKind::keepout) return;
            for (std::size_t layer = std::max(v.first, other.first); layer <= std::min(v.last, other.last); ++layer)
                if (board.rules.layers[layer].kind == LayerKind::signal) layers.insert(layer);
        });
    };
    const auto lay_with = [&](const std::function<std::vector<std::size_t>()>& fn) -> std::vector<std::size_t> {
        return keeper ? keeper->lay(world, fn) : fn();
    };
    for (const std::size_t up : ups) {
        const Item& up_via = world.item(up);
        const Point one = up_via.shape.core[0];
        std::size_t mate = downs.size();
        for (std::size_t index = 0; index < downs.size(); ++index)
            if (mate == downs.size() || length_of(world.item(downs[index]).shape.core[0], one) < length_of(world.item(downs[mate]).shape.core[0], one)) mate = index;
        if (mate == downs.size()) continue;
        const Point two = world.item(downs[mate]).shape.core[0];
        std::set<std::size_t> layers;
        collect_layers(up, layers);
        if (layers.size() < 2) collect_layers(downs[mate], layers);
        std::set<std::size_t> ref_layers;
        std::set<int> planes;
        for (const std::size_t layer : layers) {
            const std::optional<std::size_t> rl = world.ref_layer(layer);
            if (rl) ref_layers.insert(*rl);
            planes.insert(world.ref_net_at(layer, one));
        }
        if (layers.size() < 2 || ref_layers.size() < 2 || (planes.size() == 1 && *planes.begin() == no_net)) continue;
        const std::string where = name + " at " + std::to_string(layout::to_mm(one.x)) + ", " + std::to_string(layout::to_mm(one.y));
        if (planes.size() != 1 || planes.count(no_net) != 0) {
            if (record_bare) report.bare_changes.push_back(where + ": the layers it joins lie over planes of different nets, which no via can stitch");
            continue;
        }
        const int plane = *planes.begin();
        if (!net_has_fixed_pad(board, plane)) continue;
        const double span = length_of(one, two);
        if (span <= 0) continue;
        const std::size_t low_ref = *ref_layers.begin(), high_ref = *ref_layers.rbegin();
        const Nm existing_reach = static_cast<Nm>(constants::pair_return_existing.value);
        const Nm max_return = static_cast<Nm>(constants::return_reach.value);
        const Point mid{(one.x + two.x) / 2, (one.y + two.y) / 2};
        const Nm probe_r = max_return + static_cast<Nm>(std::ceil(span / 2.0));
        const Item existing_probe{ItemKind::via, plane, low_ref, high_ref, disc(mid, probe_r), 0, {}};
        bool already = false;
        bool has_existing = false;
        double nearest_existing = static_cast<double>(max_return) + 1.0;
        world.each_meeting(existing_probe, [&](std::size_t other_id) -> bool {
            const Item& other = world.item(other_id);
            if (other.net != plane) return true;
            if (other.kind != ItemKind::via && !(other.kind == ItemKind::pad && other.first != other.last)) return true;
            if (other.first <= low_ref && other.last >= high_ref) {
                const double dist = std::min(length_of(centre_of(other), one), length_of(centre_of(other), two));
                if (dist <= static_cast<double>(existing_reach)) {
                    already = true;
                    return false;
                }
                if (dist <= static_cast<double>(max_return)) {
                    has_existing = true;
                    if (dist < nearest_existing) nearest_existing = dist;
                }
            }
            return true;
        });
        if (already) continue;
        const double across_x = static_cast<double>(two.x - one.x) / span, across_y = static_cast<double>(two.y - one.y) / span;
        const Nm step = static_cast<Nm>(constants::lattice_pitch.value);
        const Item sample = via(board, plane, one);
        const Nm start_away = std::max(step, ((up_via.shape.radius + sample.shape.radius + board.rules.between(up_via, sample, board.nets) + step - 1) / step) * step);
        const Nm search_limit = has_existing ? std::min(max_return, static_cast<Nm>(std::floor(nearest_existing)) - step) : max_return;
        const auto fits = [&](const Item& drilled) {
            if (drilled.first > low_ref || drilled.last < high_ref || !within(drilled.shape, board.outline, board.rules.edge_clearance)) return false;
            for (const std::size_t rl : ref_layers)
                if (!board.rules.layers[rl].holds(plane, drilled.shape.core[0], drilled.shape.radius, world.plane(rl)))
                    return false;
            return !overlaps_existing_hole(world, drilled) && !world.conflict(drilled) && world.pierces_safely(drilled) &&
                   world.has_pad_mask_dam(drilled, static_cast<Nm>(constants::mask_dam_gap.value), static_cast<Nm>(constants::vip_edge_inset.value)) &&
                   via_vip_inset_ok(world, drilled);
        };
        std::size_t seated = 0;
        const std::array sym_turns{std::make_pair(1.0, 0.0), std::make_pair(constants::half_turn.value, constants::half_turn.value), std::make_pair(constants::half_turn.value, -constants::half_turn.value), std::make_pair(0.0, 1.0)};
        for (const auto& [turn_x, turn_y] : sym_turns) {
            const double way_x = across_x * turn_x - across_y * turn_y, way_y = across_x * turn_y + across_y * turn_x;
            for (Nm away = start_away; away <= search_limit && seated == 0; away += step) {
                const Point left{one.x - static_cast<Nm>(std::llround(way_x * static_cast<double>(away))), one.y - static_cast<Nm>(std::llround(way_y * static_cast<double>(away)))};
                const Point right{two.x + static_cast<Nm>(std::llround(way_x * static_cast<double>(away))), two.y + static_cast<Nm>(std::llround(way_y * static_cast<double>(away)))};
                const Item first = via(board, plane, left), second = via(board, plane, right);
                if (!fits(first) || !fits(second)) continue;
                const std::vector<std::size_t> stitched = lay_with([&]() -> std::vector<std::size_t> {
                    if (!fits(first) || !fits(second) || !world.pours_admit(first)) return {};
                    const std::size_t mark = world.mark();
                    const std::size_t one_via = world.add(first);
                    if (overlaps_existing_hole(world, second) || world.conflict(second) || !world.pours_admit(second)) {
                        world.rollback(mark);
                        return {};
                    }
                    const std::size_t two_via = world.add(second);
                    if (!laid_sound(world, mark, {one_via}) || !laid_sound(world, mark, {two_via})) return {};
                    return {one_via, two_via};
                });
                if (stitched.empty()) continue;
                seated = 2;
            }
            if (seated != 0) break;
        }
        if (seated == 0) {
            const std::array fan_turns{std::make_pair(1.0, 0.0), std::make_pair(constants::half_turn.value, constants::half_turn.value), std::make_pair(constants::half_turn.value, -constants::half_turn.value), std::make_pair(0.0, 1.0), std::make_pair(0.0, -1.0)};
            const auto place_side = [&](Point base, double dir_sign) {
                for (Nm away = start_away; away <= search_limit; away += step)
                    for (const auto& [turn_x, turn_y] : fan_turns) {
                        const double way_x = across_x * turn_x - across_y * turn_y, way_y = across_x * turn_y + across_y * turn_x;
                        const Point at{base.x + static_cast<Nm>(std::llround(dir_sign * way_x * static_cast<double>(away))),
                                       base.y + static_cast<Nm>(std::llround(dir_sign * way_y * static_cast<double>(away)))};
                        const Item drilled = via(board, plane, at);
                        if (!fits(drilled)) continue;
                        const std::vector<std::size_t> placed = lay_with([&]() -> std::vector<std::size_t> {
                            if (!fits(drilled) || !world.pours_admit(drilled)) return {};
                            const std::size_t mark = world.mark();
                            const std::size_t hole = world.add(drilled);
                            if (!laid_sound(world, mark, {hole})) return {};
                            return {hole};
                        });
                        if (!placed.empty()) return true;
                    }
                return first_lattice_site(base, start_away, std::min(search_limit, static_cast<Nm>(constants::signal_return_reach.value)), [&](Point at) {
                    const Item drilled = via(board, plane, at);
                    if (!fits(drilled)) return false;
                    const std::vector<std::size_t> placed = lay_with([&]() -> std::vector<std::size_t> {
                        if (!fits(drilled) || !world.pours_admit(drilled)) return {};
                        const std::size_t mark = world.mark();
                        const std::size_t hole = world.add(drilled);
                        if (!laid_sound(world, mark, {hole})) return {};
                        return {hole};
                    });
                    return !placed.empty();
                });
            };
            if (place_side(one, -1.0)) ++seated;
            if (place_side(two, 1.0)) ++seated;
        }
        if (seated == 0) {
            if (record_bare && !has_existing) report.bare_changes.push_back(where + ": no room for a return via on each side within " + std::to_string(layout::to_mm(max_return)) + " mm");
        } else {
            ++report.returns;
        }
    }
}

void stitch_returns(World& world, const PairResult& laid, const std::string& name, RunReport& report, Keeper& keeper) {
    stitch_pair_returns(world, laid.first_items, laid.second_items, name, report, &keeper, false);
}

void stitch_bound_returns(World& world, const std::vector<State>& states, RunReport& report) {
    const Board& board = world.board();
    std::set<int> high_speed_nets;
    for (std::size_t n = 0; n < board.nets.size(); ++n)
        if (board.nets[n].bound) high_speed_nets.insert(static_cast<int>(n));
    for (const auto& [first, second] : board.pairs) {
        high_speed_nets.insert(first);
        high_speed_nets.insert(second);
    }
    for (const BusMatchGroup& group : board.bus_matches)
        for (const std::vector<int>& member : group.members)
            for (const int n : member) high_speed_nets.insert(n);
    const Nm step = static_cast<Nm>(constants::lattice_pitch.value);
    const Nm existing_reach = static_cast<Nm>(constants::bound_return_existing.value);
    const Nm max_reach = static_cast<Nm>(constants::return_reach.value);
    const double h = constants::half_turn.value;
    const std::array dirs{std::make_pair(1.0, 0.0), std::make_pair(-1.0, 0.0), std::make_pair(0.0, 1.0), std::make_pair(0.0, -1.0),
                          std::make_pair(h, h), std::make_pair(h, -h), std::make_pair(-h, h), std::make_pair(-h, -h)};
    for (const State& state : states) {
        if (state.job.plane) continue;
        const int net = state.job.net;
        if (high_speed_nets.count(net) == 0) continue;
        std::vector<std::size_t> ids;
        std::set<std::size_t> seen_ids;
        const auto add_via_id = [&](std::size_t id) {
            if (world.present(id) && world.item(id).kind == ItemKind::via && seen_ids.insert(id).second) ids.push_back(id);
        };
        for (const std::size_t id : state.items) add_via_id(id);
        for (const std::vector<std::size_t>& stub : state.stubs)
            for (const std::size_t id : stub) add_via_id(id);
        for (const State::Laid& laid : state.paths)
            for (const std::size_t id : laid.items) add_via_id(id);
        for (const std::vector<std::size_t>& leg : state.sensed)
            for (const std::size_t id : leg) add_via_id(id);
        for (const std::size_t id : ids) {
            const Item v = world.item(id);
            const Point at = v.shape.core[0];
            std::set<std::size_t> layers;
            world.each_meeting(v, [&](std::size_t other_id) {
                if (other_id == id) return;
                const Item& other = world.item(other_id);
                if (other.net != net || other.kind == ItemKind::keepout) return;
                for (std::size_t layer = std::max(v.first, other.first); layer <= std::min(v.last, other.last); ++layer)
                    if (board.rules.layers[layer].kind == LayerKind::signal) layers.insert(layer);
            });
            if (layers.size() < 2) continue;
            std::set<std::size_t> ref_layers;
            std::set<int> ref_nets;
            for (const std::size_t layer : layers) {
                const std::optional<std::size_t> ref = world.ref_layer(layer);
                if (!ref) {
                    ref_nets.insert(no_net);
                    continue;
                }
                ref_layers.insert(*ref);
                ref_nets.insert(world.ref_net_at(layer, at));
            }
            if ((ref_layers.size() < 2 || ref_nets.size() != 1 || ref_nets.count(no_net) != 0) && !board.references.empty()) {
                auto [fb_layers, fb_net] = reference_planes_to_stitch(world, layers, at, board.references);
                if (fb_net != no_net && fb_layers.size() >= 2) {
                    ref_layers = std::move(fb_layers);
                    ref_nets = {fb_net};
                }
            }
            if (ref_layers.size() < 2 || (ref_nets.size() == 1 && *ref_nets.begin() == no_net)) continue;
            const std::string where = board.nets[static_cast<std::size_t>(net)].name + " at " + std::to_string(layout::to_mm(at.x)) + ", " + std::to_string(layout::to_mm(at.y));
            if (ref_nets.size() != 1 || ref_nets.count(no_net) != 0) {
                report.bare_changes.push_back(where + ": the layers it joins lie over planes of different nets, which no via can stitch");
                continue;
            }
            const int ref_net = *ref_nets.begin();
            if (!net_has_fixed_pad(board, ref_net)) continue;
            const std::size_t low_ref = *ref_layers.begin(), high_ref = *ref_layers.rbegin();
            const Item probe{ItemKind::via, ref_net, low_ref, high_ref, disc(at, max_reach), 0, {}};
            bool already = false;
            bool has_existing = false;
            double nearest_existing = static_cast<double>(max_reach) + 1.0;
            world.each_meeting(probe, [&](std::size_t other_id) -> bool {
                const Item& other = world.item(other_id);
                if (other.net != ref_net) return true;
                if (other.kind != ItemKind::via && !(other.kind == ItemKind::pad && other.first != other.last)) return true;
                if (other.first <= low_ref && other.last >= high_ref) {
                    const double dist = length_of(centre_of(other), at);
                    if (dist <= static_cast<double>(existing_reach)) {
                        already = true;
                        return false;
                    }
                    if (dist <= static_cast<double>(max_reach)) {
                        has_existing = true;
                        if (dist < nearest_existing) nearest_existing = dist;
                    }
                }
                return true;
            });
            if (already) continue;
            const Item sample = via(board, ref_net, at);
            const Nm start = ((v.shape.radius + sample.shape.radius + board.rules.between(v, sample, board.nets) + step - 1) / step) * step;
            const Nm search_limit = has_existing ? std::min(max_reach, static_cast<Nm>(std::floor(nearest_existing)) - step) : max_reach;
            const auto try_spot = [&](Point spot) {
                const Item cand = via(board, ref_net, spot);
                if (cand.first > low_ref || cand.last < high_ref || !within(cand.shape, board.outline, board.rules.edge_clearance)) return false;
                for (const std::size_t rl : ref_layers)
                    if (!board.rules.layers[rl].holds(ref_net, spot, cand.shape.radius, world.plane(rl))) return false;
                if (overlaps_existing_hole(world, cand) || world.conflict(cand) || !world.pierces_safely(cand) || !world.pours_admit(cand) ||
                    !world.has_pad_mask_dam(cand, static_cast<Nm>(constants::mask_dam_gap.value), static_cast<Nm>(constants::vip_edge_inset.value)) ||
                    !via_vip_inset_ok(world, cand))
                    return false;
                const std::size_t mark = world.mark();
                const std::size_t hole = world.add(cand);
                return laid_sound(world, mark, {hole});
            };
            bool placed = false;
            for (Nm away = std::max(step, start); away <= search_limit && !placed; away += step) {
                for (const auto& [dx, dy] : dirs) {
                    const Point spot{at.x + static_cast<Nm>(std::llround(dx * static_cast<double>(away))),
                                     at.y + static_cast<Nm>(std::llround(dy * static_cast<double>(away)))};
                    if (!try_spot(spot)) continue;
                    placed = true;
                    break;
                }
            }
            if (!placed) placed = first_lattice_site(at, std::max(step, start), std::min(search_limit, static_cast<Nm>(constants::signal_return_reach.value)), try_spot);
            if (placed) ++report.bound_returns;
            if (!placed && !has_existing)
                report.bare_changes.push_back(where + ": no room for a return via within " + std::to_string(layout::to_mm(max_reach)) + " mm");
        }
    }
}

void stitch_signal_returns(World& world, const std::vector<State>& states, RunReport& report) {
    const Board& board = world.board();
    std::set<int> padded_nets;
    for (const Item& item : board.fixed)
        if (item.kind == ItemKind::pad && item.net != no_net) padded_nets.insert(item.net);
    std::set<int> padded_references;
    for (const int ref : board.references)
        if (padded_nets.count(ref) != 0) padded_references.insert(ref);
    std::set<int> high_speed_nets;
    for (std::size_t n = 0; n < board.nets.size(); ++n)
        if (board.nets[n].bound) high_speed_nets.insert(static_cast<int>(n));
    for (const auto& [first, second] : board.pairs) {
        high_speed_nets.insert(first);
        high_speed_nets.insert(second);
    }
    for (const BusMatchGroup& group : board.bus_matches)
        for (const std::vector<int>& member : group.members)
            for (const int n : member) high_speed_nets.insert(n);
    const Nm step = static_cast<Nm>(constants::lattice_pitch.value);
    const Nm existing_reach = static_cast<Nm>(constants::signal_return_existing.value);
    const Nm max_reach = static_cast<Nm>(constants::signal_return_reach.value);
    const double h = constants::half_turn.value;
    const std::array dirs{std::make_pair(1.0, 0.0), std::make_pair(-1.0, 0.0), std::make_pair(0.0, 1.0), std::make_pair(0.0, -1.0),
                          std::make_pair(h, h), std::make_pair(h, -h), std::make_pair(-h, h), std::make_pair(-h, -h)};
    for (const State& state : states) {
        if (state.job.plane) continue;
        const int net = state.job.net;
        if (board.references.count(net) != 0) continue;
        std::vector<std::size_t> ids;
        std::set<std::size_t> seen_ids;
        const auto add_via_id = [&](std::size_t id) {
            if (world.present(id) && world.item(id).kind == ItemKind::via && seen_ids.insert(id).second) ids.push_back(id);
        };
        for (const std::size_t id : state.items) add_via_id(id);
        for (const std::vector<std::size_t>& stub : state.stubs)
            for (const std::size_t id : stub) add_via_id(id);
        for (const State::Laid& laid : state.paths)
            for (const std::size_t id : laid.items) add_via_id(id);
        for (const std::vector<std::size_t>& leg : state.sensed)
            for (const std::size_t id : leg) add_via_id(id);
        for (const std::size_t id : ids) {
            const Item v = world.item(id);
            const Point at = v.shape.core[0];
            std::set<std::size_t> layers;
            world.each_meeting(v, [&](std::size_t other_id) {
                if (other_id == id) return;
                const Item& other = world.item(other_id);
                if (other.net != net || other.kind == ItemKind::keepout) return;
                for (std::size_t layer = std::max(v.first, other.first); layer <= std::min(v.last, other.last); ++layer)
                    if (board.rules.layers[layer].kind == LayerKind::signal) layers.insert(layer);
            });
            if (layers.size() < 2) continue;
            std::set<std::size_t> ref_layers;
            int ref_net = no_net;
            if (!board.references.empty()) {
                if (!padded_references.empty()) {
                    auto [resolved_layers, resolved_net] = reference_planes_to_stitch(world, layers, at, padded_references);
                    if (resolved_net != no_net && resolved_layers.size() >= 2 && padded_nets.count(resolved_net) != 0) {
                        ref_layers = std::move(resolved_layers);
                        ref_net = resolved_net;
                    }
                }
            } else {
                std::set<int> direct_nets;
                std::set<std::size_t> direct_layers;
                for (const std::size_t layer : layers) {
                    const std::optional<std::size_t> ref = world.ref_layer(layer);
                    if (!ref) {
                        direct_nets.insert(no_net);
                        continue;
                    }
                    direct_layers.insert(*ref);
                    direct_nets.insert(world.ref_net_at(layer, at));
                }
                if (direct_layers.size() >= 2 && direct_nets.size() == 1 && direct_nets.count(no_net) == 0 &&
                    padded_nets.count(*direct_nets.begin()) != 0) {
                    ref_layers = std::move(direct_layers);
                    ref_net = *direct_nets.begin();
                } else {
                    for (const int cand_net : direct_nets) {
                        if (cand_net == no_net || padded_nets.count(cand_net) == 0) continue;
                        std::set<std::size_t> cand_layers;
                        bool all_resolved = true;
                        for (const std::size_t layer : layers) {
                            const auto resolved = nearest_plane_for(world, layer, at, {cand_net});
                            if (!resolved) {
                                all_resolved = false;
                                break;
                            }
                            cand_layers.insert(resolved->first);
                        }
                        if (all_resolved && cand_layers.size() >= 2) {
                            ref_layers = std::move(cand_layers);
                            ref_net = cand_net;
                            break;
                        }
                    }
                }
            }
            if (ref_net == no_net || ref_layers.size() < 2) continue;
            if (padded_nets.count(ref_net) == 0) continue;
            const std::size_t low_ref = *ref_layers.begin(), high_ref = *ref_layers.rbegin();
            const Item probe{ItemKind::via, ref_net, low_ref, high_ref, disc(at, existing_reach), 0, {}};
            bool already = false;
            world.each_meeting(probe, [&](std::size_t other_id) -> bool {
                const Item& other = world.item(other_id);
                if (other.net != ref_net) return true;
                if (other.kind != ItemKind::via && !(other.kind == ItemKind::pad && other.first != other.last)) return true;
                if (other.first <= low_ref && other.last >= high_ref && length_of(centre_of(other), at) <= static_cast<double>(existing_reach)) {
                    already = true;
                    return false;
                }
                return true;
            });
            if (already) continue;
            const Item sample = via(board, ref_net, at);
            const Nm start = ((v.shape.radius + sample.shape.radius + board.rules.between(v, sample, board.nets) + step - 1) / step) * step;
            const auto try_spot = [&](Point spot) {
                const Item cand = via(board, ref_net, spot);
                if (cand.first > low_ref || cand.last < high_ref || !within(cand.shape, board.outline, board.rules.edge_clearance)) return false;
                for (const std::size_t rl : ref_layers)
                    if (!board.rules.layers[rl].holds(ref_net, spot, cand.shape.radius, world.plane(rl))) return false;
                if (overlaps_existing_hole(world, cand) || world.conflict(cand) || !world.pierces_safely(cand) || !world.pours_admit(cand) ||
                    !world.has_pad_mask_dam(cand, static_cast<Nm>(constants::mask_dam_gap.value), static_cast<Nm>(constants::vip_edge_inset.value)) ||
                    !via_vip_inset_ok(world, cand))
                    return false;
                const std::size_t mark = world.mark();
                const std::size_t hole = world.add(cand);
                return laid_sound(world, mark, {hole});
            };
            bool placed = false;
            for (Nm away = std::max(step, start); away <= max_reach && !placed; away += step) {
                for (const auto& [dx, dy] : dirs) {
                    const Point spot{at.x + static_cast<Nm>(std::llround(dx * static_cast<double>(away))),
                                     at.y + static_cast<Nm>(std::llround(dy * static_cast<double>(away)))};
                    if (!try_spot(spot)) continue;
                    placed = true;
                    break;
                }
            }
            if (!placed) placed = first_lattice_site(at, std::max(step, start), max_reach, try_spot);
            if (!placed && high_speed_nets.count(net) != 0 && step >= 2) {
                const Nm half_step = step / 2;
                const Nm span = (max_reach + half_step - 1) / half_step;
                std::vector<std::pair<double, Point>> fine_sites;
                for (Nm across = -span; across <= span; ++across)
                    for (Nm down = -span; down <= span; ++down) {
                        if ((across % 2 == 0) && (down % 2 == 0)) continue;
                        const Point spot{at.x + across * half_step, at.y + down * half_step};
                        const double away = length_of(spot, at);
                        if (away < static_cast<double>(std::max(half_step, start)) || away > static_cast<double>(max_reach)) continue;
                        fine_sites.emplace_back(away, spot);
                    }
                std::sort(fine_sites.begin(), fine_sites.end(), [](const std::pair<double, Point>& a, const std::pair<double, Point>& b) {
                    if (a.first != b.first) return a.first < b.first;
                    return a.second.x != b.second.x ? a.second.x < b.second.x : a.second.y < b.second.y;
                });
                for (const auto& site : fine_sites)
                    if (try_spot(site.second)) {
                        placed = true;
                        break;
                    }
            }
            if (placed) ++report.signal_returns;
        }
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

void verify_faults(bool verify) { faults_verified.store(verify); }

RunReport route_all(World& world, const RunSetup& stated) {
    const Board& board = world.board();
    std::vector<State> states;
    std::map<std::string, std::size_t> pads_named;
    for (const Item& item : board.fixed)
        if (item.kind == ItemKind::pad) ++pads_named[item.owner];
    for (Job& job : jobs_of(world)) {
        State state;
        state.job = std::move(job);
        for (const Terminal& terminal : state.job.terminals) {
            double amps = 0;
            for (const std::size_t id : terminal.items) {
                const auto stated_it = board.pin_current.find(board.fixed[id].owner);
                if (stated_it != board.pin_current.end() && board.taps.count(board.fixed[id].owner) == 0)
                    amps += stated_it->second / static_cast<double>(std::max<std::size_t>(1, pads_named[board.fixed[id].owner]));
            }
            state.amps.push_back(std::abs(amps));
            std::vector<std::size_t> onto;
            for (const std::size_t id : terminal.items) {
                const auto tap = board.taps.find(board.fixed[id].owner);
                if (tap == board.taps.end()) continue;
                if (std::any_of(terminal.items.begin(), terminal.items.end(), [&](std::size_t other) { return board.fixed[other].owner == tap->second; })) continue;
                for (std::size_t other = 0; other < board.fixed.size(); ++other)
                    if (board.fixed[other].kind == ItemKind::pad && board.fixed[other].owner == tap->second && board.fixed[other].net == state.job.net) onto.push_back(other);
            }
            state.taps.push_back(std::move(onto));
        }
        states.push_back(std::move(state));
    }
    if (!stated.only.empty())
        states.erase(std::remove_if(states.begin(), states.end(), [&](const State& state) { return stated.only.count(board.nets[static_cast<std::size_t>(state.job.net)].name) == 0; }), states.end());
    std::stable_sort(states.begin(), states.end(), [&](const State& a, const State& b) { return laid_before(board, a.job, b.job); });
    if (stated.order != 0) {
        std::mt19937_64 draw(stated.order);
        std::vector<std::size_t> slots;
        for (std::size_t index = 0; index < states.size(); ++index)
            if (!states[index].job.plane) slots.push_back(index);
        for (std::size_t left = slots.size(); left > 1; --left) std::swap(states[slots[left - 1]], states[slots[static_cast<std::size_t>(draw() % left)]]);
    }
    RunReport report;
    RunSetup setup = stated;
    if (stated.lowest_clean && stated.lowest_clean->load() < stated.order) {
        report.stopped = true;
        return report;
    }
    for (const ShutExit& shut : shut_exits(world)) report.shut_pins.push_back(shut.pin + " (" + shut.blocker + ")");
    std::vector<const Job*> listed;
    for (const State& state : states) listed.push_back(&state.job);
    const std::vector<std::pair<std::size_t, std::size_t>> couples = couples_of(board, listed);
    std::set<int> paired;
    for (const auto& [one, two] : couples) {
        paired.insert(states[one].job.net);
        paired.insert(states[two].job.net);
    }
    for (const auto& [one, two] : board.pairs) {
        paired.insert(one);
        paired.insert(two);
    }
    const auto tell = [&](const std::string& line) {
        if (stated.progress) stated.progress(line);
    };
    auto stage_start = std::chrono::steady_clock::now();
    auto part_start = stage_start;
    std::size_t part_opened = 0;
    const auto part = [&](const std::string& name) {
        const auto now = std::chrono::steady_clock::now();
        report.parts.push_back({name, std::chrono::duration<double>(now - part_start).count(), report.opened - part_opened});
        part_start = now;
        part_opened = report.opened;
    };
    std::size_t stage_joined = 0;
    const auto stage = [&](const std::string& name, std::size_t joined) {
        const auto now = std::chrono::steady_clock::now();
        report.stages.push_back({name, std::chrono::duration<double>(now - stage_start).count(), joined, joined - std::min(joined, stage_joined)});
        tell("stage " + name + " done in " + std::to_string(report.stages.back().seconds) + " s, joined " + std::to_string(joined));
        stage_start = now;
        stage_joined = joined;
    };
    tell("jobs " + std::to_string(states.size()) + ", pairs " + std::to_string(couples.size()));
    std::vector<char> settled(couples.size(), 0);
    Resumed resumed;
    const auto whole = [&](const State& state) {
        if (state.job.plane) return std::all_of(state.done.begin(), state.done.end(), [](char done) { return done != 0; });
        if (state.paths.empty()) return false;
        const std::vector<std::size_t> reach = copper_from(world, state.job.net, state.job.terminals.front().items);
        return std::all_of(state.job.terminals.begin(), state.job.terminals.end(), [&](const Terminal& terminal) { return std::binary_search(reach.begin(), reach.end(), terminal.items.front()); });
    };
    RouteStage start_stage = RouteStage::start;
    std::size_t fixed = board.fixed.size();
    std::optional<GlobalPlan> global_holder;
    std::vector<double> tolls(board.nets.size(), 1);
    CongestionMap congestion(board, static_cast<Nm>(constants::congestion_cell.value));
    std::optional<RouteCheckpoint> loaded_ckpt;
    std::vector<Lane> all_lanes;
    std::vector<std::optional<std::pair<std::size_t, std::size_t>>> lane_owners;
    std::vector<std::vector<std::size_t>> state_lane_indices(states.size());
    std::vector<char> lane_active;
    std::vector<Lane> active_lanes;
    bool lanes_dirty = true;
    const auto lane_should_be_active = [&](std::size_t lane_idx) {
        if (!lane_owners[lane_idx]) return true;
        const auto [s_idx, term_idx] = *lane_owners[lane_idx];
        const State& held = states[s_idx];
        if (held.coupled) return false;
        if (held.job.plane) return !(term_idx < held.done.size() && held.done[term_idx] != 0);
        return !(held.outcome.links > 0 && held.outcome.joined == held.outcome.links);
    };
    const auto rebuild_active_lanes = [&]() {
        active_lanes.clear();
        for (std::size_t i = 0; i < all_lanes.size(); ++i) {
            const char act = lane_should_be_active(i) ? 1 : 0;
            lane_active[i] = act;
            if (act) active_lanes.push_back(all_lanes[i]);
        }
        lanes_dirty = false;
    };
    const auto refresh_lanes_for = [&](std::size_t s_idx) {
        if (lanes_dirty || s_idx >= state_lane_indices.size()) return;
        bool flipped = false;
        for (const std::size_t lane_idx : state_lane_indices[s_idx]) {
            const char act = lane_should_be_active(lane_idx) ? 1 : 0;
            if (act != lane_active[lane_idx]) {
                lane_active[lane_idx] = act;
                flipped = true;
            }
        }
        if (flipped) {
            active_lanes.clear();
            for (std::size_t i = 0; i < all_lanes.size(); ++i)
                if (lane_active[i]) active_lanes.push_back(all_lanes[i]);
        }
    };
    const auto init_active_lanes = [&](const std::vector<Lane>& source_lanes) {
        all_lanes = source_lanes;
        std::unordered_map<std::size_t, std::pair<std::size_t, std::size_t>> stub_owner;
        for (std::size_t index = 0; index < states.size(); ++index) {
            state_lane_indices[index].clear();
            for (std::size_t terminal = 0; terminal < states[index].stubs.size(); ++terminal)
                for (const std::size_t id : states[index].stubs[terminal]) stub_owner[id] = {index, terminal};
        }
        lane_owners.assign(all_lanes.size(), std::nullopt);
        for (std::size_t i = 0; i < all_lanes.size(); ++i) {
            const auto it = stub_owner.find(all_lanes[i].stub);
            if (it != stub_owner.end()) {
                lane_owners[i] = it->second;
                state_lane_indices[it->second.first].push_back(i);
            }
        }
        lane_active.assign(all_lanes.size(), 0);
        rebuild_active_lanes();
    };
    const auto route = [&](const RunSetup& base, State& state, bool senses_only, bool multi_via_only = false) {
        if (lanes_dirty) rebuild_active_lanes();
        RunSetup live = base;
        live.search.lanes = active_lanes;
        route_state(world, live, state, fixed, report.opened, senses_only, multi_via_only);
        if (!states.empty() && &state >= states.data() && &state < states.data() + states.size())
            refresh_lanes_for(static_cast<std::size_t>(&state - states.data()));
        else
            lanes_dirty = true;
    };
    const auto with_stubs = [](const State& state, std::size_t terminal) {
        std::vector<std::size_t> items = state.job.terminals[terminal].items;
        items.insert(items.end(), state.stubs[terminal].begin(), state.stubs[terminal].end());
        return items;
    };
    const auto joined_now = [&] {
        std::size_t total = 0;
        for (const State& state : states) total += state.outcome.joined;
        return total;
    };
    const auto links_now = [&] {
        std::size_t total = 0;
        for (const State& state : states) total += state.outcome.links;
        return total;
    };
    const auto stopped = [&] {
        if (!stated.lowest_clean || stated.lowest_clean->load() >= stated.order) return false;
        report.stopped = true;
        return true;
    };
    const auto run_cleanup = [&](bool verbose, std::pair<std::size_t, std::size_t>* guarded_faults = nullptr,
                               const std::function<std::pair<std::size_t, std::size_t>()>& check_faults = {}) {
        const auto run_guarded = [&](auto pass_fn, const std::vector<char>* in_filter, std::vector<char>* out_changed) -> std::size_t {
            if (!guarded_faults || !check_faults) return pass_fn(in_filter, out_changed);
            std::vector<std::size_t> initial_indices;
            initial_indices.reserve(states.size());
            for (std::size_t i = 0; i < states.size(); ++i)
                if (!in_filter || (*in_filter)[i]) initial_indices.push_back(i);
            if (initial_indices.empty()) return 0;
            std::function<std::size_t(const std::vector<std::size_t>&)> bisect = [&](const std::vector<std::size_t>& indices) -> std::size_t {
                if (indices.empty()) return 0;
                const std::size_t mark = world.mark();
                std::vector<State> saved_subset;
                saved_subset.reserve(indices.size());
                std::vector<char> mask(states.size(), 0);
                for (const std::size_t idx : indices) {
                    saved_subset.push_back(states[idx]);
                    mask[idx] = 1;
                }
                std::vector<char> local_changed(states.size(), 0);
                const std::size_t count = pass_fn(&mask, &local_changed);
                std::vector<std::size_t> dirty_indices;
                for (const std::size_t idx : indices)
                    if (local_changed[idx]) dirty_indices.push_back(idx);
                if (count == 0 && dirty_indices.empty()) return 0;
                const std::pair<std::size_t, std::size_t> after = check_faults();
                if (after.first <= guarded_faults->first && after.second <= guarded_faults->second) {
                    *guarded_faults = after;
                    if (out_changed) {
                        for (const std::size_t idx : dirty_indices) (*out_changed)[idx] = 1;
                    }
                    return count;
                }
                world.rollback(mark);
                for (std::size_t pos = 0; pos < indices.size(); ++pos) states[indices[pos]] = saved_subset[pos];
                const std::vector<std::size_t>& split_src = !dirty_indices.empty() ? dirty_indices : indices;
                if (split_src.size() <= 1) return 0;
                const std::size_t mid = split_src.size() / 2;
                const std::vector<std::size_t> left(split_src.begin(), split_src.begin() + static_cast<std::ptrdiff_t>(mid));
                const std::vector<std::size_t> right(split_src.begin() + static_cast<std::ptrdiff_t>(mid), split_src.end());
                return bisect(left) + bisect(right);
            };
            return bisect(initial_indices);
        };
        std::size_t total_snapped = 0, total_pruned = 0, total_butt = 0, total_split = 0, total_healed = 0;
        const std::size_t max_cleanup = static_cast<std::size_t>(constants::cleanup_passes.value);
        std::vector<char> dirty(states.size(), 1);
        for (std::size_t pass = 0; pass < max_cleanup; ++pass) {
            std::vector<char> next_dirty(states.size(), 0);
            const std::size_t s = run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return snap_via_centers(world, states, f, c); }, &dirty, &next_dirty);
            std::vector<char> active_dirty(states.size(), 0);
            for (std::size_t i = 0; i < states.size(); ++i) active_dirty[i] = (dirty[i] || next_dirty[i]) ? 1 : 0;
            const std::size_t p = run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return prune_dangling(world, states, f, c); }, &active_dirty, &next_dirty);
            for (std::size_t i = 0; i < states.size(); ++i) active_dirty[i] = (dirty[i] || next_dirty[i]) ? 1 : 0;
            const std::size_t b = run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return snap_butt_joints(world, states, f, c); }, &active_dirty, &next_dirty);
            for (std::size_t i = 0; i < states.size(); ++i) active_dirty[i] = (dirty[i] || next_dirty[i]) ? 1 : 0;
            const std::size_t w_in = run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return weld_micro_stubs_and_pad_grazes(world, states, f, c); }, &active_dirty, &next_dirty);
            for (std::size_t i = 0; i < states.size(); ++i) active_dirty[i] = (dirty[i] || next_dirty[i]) ? 1 : 0;
            const std::size_t t = run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return split_t_junctions(world, states, f, c); }, &active_dirty, &next_dirty);
            for (std::size_t i = 0; i < states.size(); ++i) active_dirty[i] = (dirty[i] || next_dirty[i]) ? 1 : 0;
            const std::size_t h = run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return heal_acute_bends(world, states, f, c); }, &active_dirty, &next_dirty);
            const std::size_t p2 = h > 0 ? run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return prune_dangling(world, states, f, c); }, &next_dirty, &next_dirty) : 0;
            total_snapped += s + w_in;
            total_pruned += p + p2;
            total_butt += b;
            total_split += t;
            total_healed += h;
            if (s + w_in + p + b + t + h + p2 == 0) break;
            dirty = std::move(next_dirty);
        }
        std::vector<char> dedup_dirty(states.size(), 0);
        total_healed += run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return final_dedup_and_merge(world, states, f, c); }, nullptr, &dedup_dirty);
        if (std::any_of(dedup_dirty.begin(), dedup_dirty.end(), [](char c) { return c != 0; }))
            total_pruned += run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return prune_dangling(world, states, f, c); }, &dedup_dirty, nullptr);
        std::vector<char> micron_dirty(states.size(), 0);
        const std::size_t contracted = run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return contract_sub_micron(world, states, f, c); }, nullptr, &micron_dirty);
        if (contracted > 0) {
            total_healed += contracted;
            total_healed += run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return final_dedup_and_merge(world, states, f, c); }, &micron_dirty, &micron_dirty);
            total_pruned += run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return prune_dangling(world, states, f, c); }, &micron_dirty, &micron_dirty);
        }
        std::vector<char> post_dirty(states.size(), 0);
        bool any_post_dirty = false;
        for (std::size_t i = 0; i < states.size(); ++i)
            if (dedup_dirty[i] || micron_dirty[i]) {
                post_dirty[i] = 1;
                any_post_dirty = true;
            }
        if (any_post_dirty) {
            std::vector<char> post_heal_dirty(states.size(), 0);
            const std::size_t post_h = run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return heal_acute_bends(world, states, f, c); }, &post_dirty, &post_heal_dirty);
            if (post_h > 0) {
                total_healed += post_h;
                total_pruned += run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return prune_dangling(world, states, f, c); }, &post_heal_dirty, &post_heal_dirty);
                total_healed += run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return final_dedup_and_merge(world, states, f, c); }, &post_heal_dirty, nullptr);
            }
        }
        std::vector<char> weld_dirty(states.size(), 0);
        const std::size_t w_post = run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return weld_micro_stubs_and_pad_grazes(world, states, f, c); }, nullptr, &weld_dirty);
        if (w_post > 0) {
            total_snapped += w_post;
            total_split += run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return split_t_junctions(world, states, f, c); }, &weld_dirty, &weld_dirty);
            total_healed += run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return heal_acute_bends(world, states, f, c); }, &weld_dirty, &weld_dirty);
            total_healed += run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return final_dedup_and_merge(world, states, f, c); }, &weld_dirty, &weld_dirty);
            total_pruned += run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return prune_dangling(world, states, f, c); }, &weld_dirty, nullptr);
        }
        std::vector<char> end_dirty(states.size(), 0);
        const std::size_t end_c = run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return contract_sub_micron(world, states, f, c); }, nullptr, &end_dirty);
        total_healed += end_c;
        total_healed += run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return final_dedup_and_merge(world, states, f, c); }, end_c > 0 ? &end_dirty : nullptr, &end_dirty);
        if (std::any_of(end_dirty.begin(), end_dirty.end(), [](char c) { return c != 0; }))
            total_pruned += run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return prune_dangling(world, states, f, c); }, &end_dirty, nullptr);
        if (verbose) {
            if (total_snapped > 0) tell("snapped " + std::to_string(total_snapped) + " track endpoints to via centers");
            if (total_pruned > 0) tell("pruned " + std::to_string(total_pruned) + " dangling stubs and vias");
            if (total_butt > 0) tell("closed " + std::to_string(total_butt) + " off-grid butt joints");
            if (total_split > 0) tell("split " + std::to_string(total_split) + " T-junctions and crossings");
            if (total_healed > 0) tell("healed " + std::to_string(total_healed) + " acute bends and collinear segments");
        }
    };
    const auto mark_whole_resumed_couples = [&]() {
        for (std::size_t couple = 0; couple < couples.size(); ++couple) {
            State& one = states[couples[couple].first];
            State& two = states[couples[couple].second];
            if (whole(one) && whole(two)) {
                settled[couple] = 1;
                ++report.kept_pairs;
                for (State* state : {&one, &two}) {
                    state->coupled = true;
                    state->outcome.net = state->job.net;
                    state->outcome.links = state->job.terminals.size() - 1;
                    state->outcome.joined = state->outcome.links;
                    state->outcome.length = 0;
                    state->outcome.vias = 0;
                    for (State::Laid& laid : state->paths) {
                        laid.coupled = true;
                        state->outcome.length += laid.length;
                        state->outcome.vias += laid.vias;
                    }
                    report.coupled_nets.push_back(state->job.net);
                }
                continue;
            }
            for (State* state : {&one, &two}) {
                if (state->items.empty()) continue;
                resumed.lifted.push_back(board.nets[static_cast<std::size_t>(state->job.net)].name + ": its pair is not joined whole, so both are laid again as a coupled pair");
                lift(world, *state);
                state->held.assign(state->job.terminals.size(), 0);
            }
        }
    };
    if (!stated.checkpoint_in.empty()) {
        RouteCheckpoint ckpt = load_route_checkpoint(stated.checkpoint_in);
        if (ckpt.board_fixed_count != board.fixed.size()) {
            throw RouteError("route checkpoint: board fixed item count mismatch (" + std::to_string(ckpt.board_fixed_count) + " vs " + std::to_string(board.fixed.size()) + ")");
        }
        if (ckpt.board_nets_count != board.nets.size()) {
            throw RouteError("route checkpoint: board net count mismatch (" + std::to_string(ckpt.board_nets_count) + " vs " + std::to_string(board.nets.size()) + ")");
        }
        if (ckpt.board_layers_count != board.rules.layers.size()) {
            throw RouteError("route checkpoint: board layer count mismatch (" + std::to_string(ckpt.board_layers_count) + " vs " + std::to_string(board.rules.layers.size()) + ")");
        }
        if (ckpt.states.size() != states.size()) {
            throw RouteError("route checkpoint: state count mismatch (" + std::to_string(ckpt.states.size()) + " vs " + std::to_string(states.size()) + ")");
        }
        for (std::size_t i = 0; i < states.size(); ++i) {
            const State& st = states[i];
            const CheckpointState& cs = ckpt.states[i];
            const std::string& net_name = board.nets[static_cast<std::size_t>(st.job.net)].name;
            if (cs.net != st.job.net || cs.net_name != net_name || cs.term_count != st.job.terminals.size()) {
                throw RouteError("route checkpoint: state mismatch at index " + std::to_string(i) + " (" + cs.net_name + " vs " + net_name + ")");
            }
        }
        if (world.size() != board.fixed.size()) {
            throw RouteError("route checkpoint: world must contain only fixed items before restore");
        }
        for (const Item& item : ckpt.items) world.add(item);
        if (ckpt.fixed_watermark < board.fixed.size() || ckpt.fixed_watermark > world.size()) {
            throw RouteError("route checkpoint: invalid fixed watermark");
        }
        fixed = ckpt.fixed_watermark;
        for (std::size_t i = 0; i < states.size(); ++i) {
            State& st = states[i];
            const CheckpointState& cs = ckpt.states[i];
            st.items = cs.items;
            st.done = cs.done;
            st.outcome = cs.outcome;
            st.walls = cs.walls;
            st.crossing = cs.crossing;
            st.through = cs.through;
            st.through_terminal = cs.through_terminal;
            st.stubs = cs.stubs;
            st.coupled = cs.coupled;
            st.tried = cs.tried;
            st.drops = cs.drops;
            st.leans = cs.leans;
            st.wall_items = cs.wall_items;
            st.paths.clear();
            st.paths.reserve(cs.paths.size());
            for (const CheckpointLaid& cl : cs.paths) {
                st.paths.push_back({cl.items, cl.length, cl.vias, cl.coupled, cl.trunk_items});
            }
            st.sensed = cs.sensed;
            st.held = cs.held;
            st.resumed = cs.resumed;
            st.kelvin_coupled = cs.kelvin_coupled;
            st.sensed_length = cs.sensed_length;
            st.sensed_vias = cs.sensed_vias;
        }
        report = ckpt.report;
        part_opened = report.opened;
        stage_joined = joined_now();
        if (ckpt.has_global) {
            global_holder.emplace(GlobalPlan{ckpt.global_guide, ckpt.global_report});
            setup.search.guide = &global_holder->guide;
        }
        if (ckpt.has_congestion) {
            if (ckpt.tolls.size() != board.nets.size()) {
                throw RouteError("route checkpoint: tolls count mismatch");
            }
            tolls = ckpt.tolls;
            congestion = ckpt.congestion;
        }
        if (ckpt.has_keeper && ckpt.settled.size() == settled.size()) {
            settled = ckpt.settled;
        }
        if (ckpt.stage == RouteStage::stubs) {
            setup.search.lanes = ckpt.lanes;
        } else if (ckpt.stage >= RouteStage::pairs) {
            if (ckpt.stage == RouteStage::pairs) setup.search.lanes = ckpt.lanes;
            else setup.search.lanes.clear();
            init_active_lanes(ckpt.lanes);
        }
        start_stage = ckpt.stage;
        loaded_ckpt = std::move(ckpt);
    } else if (stated.cleanup_only) {
        std::map<int, std::size_t> by_net;
        for (std::size_t idx = 0; idx < states.size(); ++idx) by_net[states[idx].job.net] = idx;
        for (std::size_t id = board.fixed.size(); id < world.size(); ++id) {
            if (!world.present(id)) continue;
            const auto found = by_net.find(world.item(id).net);
            if (found != by_net.end()) states[found->second].items.push_back(id);
        }
        for (State& state : states) {
            state.resumed = !state.items.empty();
            state.outcome.net = state.job.net;
            if (state.job.plane) {
                state.outcome.links = state.job.terminals.size();
                state.outcome.joined = 0;
                for (std::size_t t = 0; t < state.job.terminals.size(); ++t) {
                    bool ok = false;
                    if (t < state.job.planted.size() && state.job.planted[t]) {
                        ok = true;
                    } else if (!state.job.terminals[t].items.empty()) {
                        const std::vector<std::size_t> reach = copper_from(world, state.job.net, state.job.terminals[t].items);
                        for (const std::size_t rid : reach) {
                            if (world.present(rid) && stands_in_own_plane(board, world.item(rid))) {
                                ok = true;
                                break;
                            }
                        }
                    }
                    if (t < state.done.size()) state.done[t] = ok ? 1 : 0;
                    if (ok) ++state.outcome.joined;
                }
            } else {
                state.outcome.links = state.job.terminals.empty() ? 0 : state.job.terminals.size() - 1;
                std::size_t components = 0;
                std::vector<char> seen_term(state.job.terminals.size(), 0);
                for (std::size_t t = 0; t < state.job.terminals.size(); ++t) {
                    if (seen_term[t]) continue;
                    ++components;
                    std::vector<std::size_t> queue = state.job.terminals[t].items;
                    std::unordered_set<std::size_t> seen_ids(queue.begin(), queue.end());
                    for (std::size_t q = 0; q < queue.size(); ++q) {
                        world.each_meeting(world.item(queue[q]), [&](std::size_t id) {
                            if (world.item(id).net != state.job.net || !seen_ids.insert(id).second) return;
                            queue.push_back(id);
                        });
                    }
                    for (std::size_t u = t; u < state.job.terminals.size(); ++u) {
                        if (!seen_term[u] && !state.job.terminals[u].items.empty() &&
                            seen_ids.count(state.job.terminals[u].items.front()) != 0) {
                            seen_term[u] = 1;
                        }
                    }
                }
                state.outcome.joined = state.job.terminals.size() > components
                    ? std::min(state.outcome.links, state.job.terminals.size() - components)
                    : 0;
            }
            state.outcome.vias = 0;
            state.outcome.length = 0;
            for (const std::size_t id : state.items) {
                if (!world.present(id)) continue;
                const Item& item = world.item(id);
                if (item.kind == ItemKind::via) ++state.outcome.vias;
                else if (item.kind == ItemKind::track && item.shape.count >= 2) {
                    state.outcome.length += length_of(item.shape.core[0], item.shape.core[1]);
                }
            }
        }
        for (std::size_t couple = 0; couple < couples.size(); ++couple) {
            State& one = states[couples[couple].first];
            State& two = states[couples[couple].second];
            if (one.resumed && two.resumed && one.outcome.joined == one.outcome.links && two.outcome.joined == two.outcome.links) {
                settled[couple] = 1;
                ++report.kept_pairs;
                one.coupled = true;
                two.coupled = true;
                report.coupled_nets.push_back(one.job.net);
                report.coupled_nets.push_back(two.job.net);
            }
        }
        report.pairs = couples.size();
        for (const State& state : states) {
            report.resumed += state.items.size();
            report.resumed_nets += state.items.empty() ? 0 : 1;
        }
        fixed = board.fixed.size();
        start_stage = RouteStage::pre_cleanup;
    } else if (setup.resume) {
        resumed = resume(world, states);
        mark_whole_resumed_couples();
        tell("resumed " + std::to_string(resumed.kept.size()) + " items of copper, lifted " + std::to_string(resumed.lifted.size()) + " nets");
    }
    std::optional<Keeper> keeper_holder;
    if (start_stage < RouteStage::pairs) {
        keeper_holder.emplace(world, states, setup.search);
        if (loaded_ckpt && loaded_ckpt->has_keeper) {
            std::vector<Keep>& dst_keeps = keeper_holder->mutable_keeps();
            if (dst_keeps.size() != loaded_ckpt->keeper_keeps.size()) {
                throw RouteError("route checkpoint: keeper keep count mismatch");
            }
            for (std::size_t i = 0; i < dst_keeps.size(); ++i) {
                const CheckpointKeep& ck = loaded_ckpt->keeper_keeps[i];
                if (dst_keeps[i].state != ck.state_idx || dst_keeps[i].terminal != ck.terminal_idx) {
                    throw RouteError("route checkpoint: keeper keep key mismatch");
                }
                dst_keeps[i].probed = ck.probed;
                dst_keeps[i].witness = ck.witness;
                dst_keeps[i].reach = ck.reach;
                dst_keeps[i].exhausted_probes = ck.exhausted_probes;
            }
            keeper_holder->held = loaded_ckpt->keeper_held;
            keeper_holder->opened = loaded_ckpt->keeper_opened;
            keeper_holder->notes = loaded_ckpt->keeper_notes;
        }
    }
    const auto save_stage_checkpoint = [&](RouteStage stage_id) {
        RouteCheckpoint ckpt;
        ckpt.stage = stage_id;
        ckpt.order = stated.order;
        ckpt.board_fixed_count = board.fixed.size();
        ckpt.board_nets_count = board.nets.size();
        ckpt.board_layers_count = board.rules.layers.size();
        std::unordered_map<std::size_t, std::size_t> id_map;
        const std::size_t watermark = (stage_id == RouteStage::stubs) ? world.size() : std::min(fixed, world.size());
        for (std::size_t old_id = board.fixed.size(); old_id < watermark; ++old_id) {
            if (!world.present(old_id)) continue;
            const std::size_t new_id = board.fixed.size() + ckpt.items.size();
            id_map[old_id] = new_id;
            ckpt.items.push_back(world.item(old_id));
        }
        ckpt.fixed_watermark = board.fixed.size() + ckpt.items.size();
        for (std::size_t old_id = watermark; old_id < world.size(); ++old_id) {
            if (!world.present(old_id)) continue;
            const std::size_t new_id = board.fixed.size() + ckpt.items.size();
            id_map[old_id] = new_id;
            ckpt.items.push_back(world.item(old_id));
        }
        const auto remap_vec = [&](const std::vector<std::size_t>& src) {
            std::vector<std::size_t> out;
            out.reserve(src.size());
            for (const std::size_t id : src) {
                if (id < board.fixed.size()) {
                    out.push_back(id);
                } else {
                    const auto it = id_map.find(id);
                    if (it != id_map.end()) out.push_back(it->second);
                }
            }
            return out;
        };
        const auto remap_lane = [&](Lane lane) {
            if (lane.stub >= board.fixed.size()) {
                const auto it = id_map.find(lane.stub);
                lane.stub = it != id_map.end() ? it->second : std::numeric_limits<std::size_t>::max();
            }
            return lane;
        };
        ckpt.states.reserve(states.size());
        for (const State& st : states) {
            CheckpointState cs;
            cs.net = st.job.net;
            cs.net_name = board.nets[static_cast<std::size_t>(st.job.net)].name;
            cs.term_count = st.job.terminals.size();
            cs.items = remap_vec(st.items);
            cs.done = st.done;
            cs.outcome = st.outcome;
            cs.walls = st.walls;
            cs.crossing = st.crossing;
            cs.through = st.through;
            cs.through_terminal = st.through_terminal;
            cs.stubs.reserve(st.stubs.size());
            for (const std::vector<std::size_t>& s : st.stubs) cs.stubs.push_back(remap_vec(s));
            cs.coupled = st.coupled;
            cs.tried = st.tried;
            cs.drops.reserve(st.drops.size());
            for (const std::vector<std::size_t>& d : st.drops) cs.drops.push_back(remap_vec(d));
            cs.leans = st.leans;
            cs.wall_items = remap_vec(st.wall_items);
            cs.paths.reserve(st.paths.size());
            for (const State::Laid& lp : st.paths) {
                cs.paths.push_back({remap_vec(lp.items), lp.length, lp.vias, lp.coupled, remap_vec(lp.trunk_items)});
            }
            cs.sensed.reserve(st.sensed.size());
            for (const std::vector<std::size_t>& s : st.sensed) cs.sensed.push_back(remap_vec(s));
            cs.held = st.held;
            cs.resumed = st.resumed;
            cs.kelvin_coupled = st.kelvin_coupled;
            cs.sensed_length = st.sensed_length;
            cs.sensed_vias = st.sensed_vias;
            ckpt.states.push_back(std::move(cs));
        }
        const std::vector<Lane>& src_lanes = (stage_id == RouteStage::stubs) ? setup.search.lanes : all_lanes;
        ckpt.lanes.reserve(src_lanes.size());
        for (const Lane& lane : src_lanes) ckpt.lanes.push_back(remap_lane(lane));
        if (stage_id == RouteStage::stubs && keeper_holder.has_value()) {
            ckpt.has_keeper = true;
            const std::vector<Keep>& ks = keeper_holder->keeps();
            ckpt.keeper_keeps.reserve(ks.size());
            for (const Keep& k : ks) {
                ckpt.keeper_keeps.push_back({k.state, k.terminal, k.probed, k.witness, k.reach, k.exhausted_probes});
            }
            ckpt.keeper_held = keeper_holder->held;
            ckpt.keeper_opened = keeper_holder->opened;
            ckpt.keeper_notes = keeper_holder->notes;
            ckpt.settled = settled;
        }
        if (stage_id >= RouteStage::pairs && global_holder.has_value()) {
            ckpt.has_global = true;
            ckpt.global_guide = global_holder->guide;
            ckpt.global_report = global_holder->report;
        }
        if (stage_id == RouteStage::negotiate) {
            ckpt.has_congestion = true;
            ckpt.tolls = tolls;
            ckpt.congestion = congestion;
        }
        ckpt.report = report;
        ckpt.report.sensed = remap_vec(ckpt.report.sensed);
        for (TerminalState& ts : ckpt.report.terminals) ts.stub = remap_vec(ts.stub);
        for (Lane& lane : ckpt.report.lanes) lane = remap_lane(lane);
        save_route_checkpoint(stated.checkpoint_out, ckpt);
    };
    const auto finish_report = [&](bool mutate_states) -> RunReport {
        RunReport out = mutate_states ? RunReport{} : report;
        RunReport& dst = mutate_states ? report : out;
        for (State& state : states) {
            Nm least = 0;
            const auto scan_width = [&](const std::vector<std::size_t>& ids) {
                for (const std::size_t id : ids) {
                    if (!world.present(id)) continue;
                    const Item& item = world.item(id);
                    if (item.kind != ItemKind::track || item.sense) continue;
                    const Nm w = 2 * item.shape.radius;
                    if (w > 0 && (least == 0 || w < least)) least = w;
                }
            };
            scan_width(state.items);
            for (const std::vector<std::size_t>& stub : state.stubs) scan_width(stub);
            for (const std::vector<std::size_t>& drop : state.drops) scan_width(drop);
            for (const State::Laid& laid : state.paths) scan_width(laid.items);
            NetOutcome outcome = state.outcome;
            if (outcome.net == no_net) {
                outcome.net = state.job.net;
                outcome.links = state.job.plane ? state.job.terminals.size()
                    : (state.job.terminals.empty() ? 0 : state.job.terminals.size() - 1);
            }
            outcome.least_width = least;
            if (mutate_states) state.outcome.least_width = least;
            dst.links += outcome.links;
            dst.joined += outcome.joined;
            dst.vias += outcome.vias;
            dst.length += outcome.length;
            dst.nets.push_back(outcome);
            if (outcome.joined < outcome.links) dst.nets.back().failure += state.tried;
        }
        return dst;
    };
    const std::size_t before_stubs = (start_stage < RouteStage::stubs && setup.senses_alone) ? world.mark() : 0;
    const std::vector<State> states_before_stubs = (start_stage < RouteStage::stubs && setup.senses_alone) ? states : std::vector<State>{};
    if (start_stage < RouteStage::stubs) {
        const Stubs stubs = lay_stubs(world, states, setup.search.lanes, setup.search, paired, *keeper_holder, !stated.only.empty());
        tell("exit stubs " + std::to_string(stubs.laid));
        part("exit stubs");
        report.stubs = stubs.laid;
        report.inward = stubs.inward;
        report.drilled_stubs = stubs.drilled;
        report.pairs = couples.size();
    }
    if (stated.stop_after == RouteStage::stubs) {
        if (!stated.checkpoint_out.empty()) save_stage_checkpoint(RouteStage::stubs);
        return finish_report(false);
    }
    if (start_stage < RouteStage::pairs) {
        Keeper& keeper = *keeper_holder;
        report.guarded = guard_straddled(world, states, couples, setup.search, keeper);
    const std::vector<PairBridge> couple_bridges = bridge_redundant_pair_pads(world, states, couples, settled, setup.search, keeper, report.opened);
    const auto exit_tip_of = [&](bool is_first, std::size_t couple_idx, std::size_t term) -> std::optional<Point> {
        const auto& tips = is_first ? couple_bridges[couple_idx].first_exit_tip : couple_bridges[couple_idx].second_exit_tip;
        const auto it = tips.find(term);
        return it == tips.end() ? std::nullopt : std::optional<Point>{it->second};
    };
    const auto end_items = [&](const State& state, std::size_t terminal, bool is_first, std::size_t couple_idx) {
        const PairBridge& bridge = couple_bridges[couple_idx];
        const auto& groups = is_first ? bridge.first_groups : bridge.second_groups;
        const auto& copper = is_first ? bridge.first_copper : bridge.second_copper;
        const auto git = groups.find(terminal);
        if (git == groups.end()) return with_stubs(state, terminal);
        std::vector<std::size_t> items;
        for (const std::size_t member : git->second) {
            items.insert(items.end(), state.job.terminals[member].items.begin(), state.job.terminals[member].items.end());
            items.insert(items.end(), state.stubs[member].begin(), state.stubs[member].end());
        }
        const auto cit = copper.find(terminal);
        if (cit != copper.end()) items.insert(items.end(), cit->second.begin(), cit->second.end());
        return items;
    };
    std::vector<std::vector<PairSpan>> couple_spans(couples.size());
    for (std::size_t couple = 0; couple < couples.size(); ++couple)
        couple_spans[couple] = pair_spans(board, states[couples[couple].first].job, states[couples[couple].second].job, &couple_bridges[couple]);
    std::optional<GlobalPlan> pair_global;
    if (!couples.empty() && !setup.drops_alone) {
        std::vector<GlobalNet> pair_nets;
        for (std::size_t couple = 0; couple < couples.size(); ++couple) {
            if (settled[couple]) continue;
            const State& one = states[couples[couple].first];
            const State& two = states[couples[couple].second];
            const Net& net_info = board.nets[static_cast<std::size_t>(one.job.net)];
            const NetClass& nc = board.rules.classes[net_info.net_class];
            const Nm pair_w = nc.pair_width > 0 ? 2 * nc.pair_width + nc.pair_gap : 2 * nc.track;
            GlobalNet entry{one.job.net, false, {}, pair_w, nc.clearance, 2, net_info.bound};
            for (const PairSpan& span : couple_spans[couple]) {
                const auto push_mid = [&](std::size_t f_idx, std::size_t s_idx) {
                    const Item& f_pad = world.item(one.job.terminals[f_idx].items.front());
                    const Item& s_pad = world.item(two.job.terminals[s_idx].items.front());
                    const std::optional<Point> f_tip = exit_tip_of(true, couple, f_idx);
                    const std::optional<Point> s_tip = exit_tip_of(false, couple, s_idx);
                    const Point fc = f_tip ? *f_tip : one.job.terminals[f_idx].centre;
                    const Point sc = s_tip ? *s_tip : two.job.terminals[s_idx].centre;
                    const Point mid{(fc.x + sc.x) / 2, (fc.y + sc.y) / 2};
                    const std::size_t lo = std::max(f_pad.first, s_pad.first), hi = std::min(f_pad.last, s_pad.last);
                    if (lo <= hi) entry.pins.push_back({mid, lo, hi});
                };
                push_mid(span.near_first, span.near_second);
                push_mid(span.far_first, span.far_second);
            }
            if (entry.pins.size() >= 2) pair_nets.push_back(std::move(entry));
        }
        if (!pair_nets.empty()) pair_global = plan_global(world, pair_nets, setup.search.via);
    }
    struct CoupleMade {
        std::vector<PairResult> spans;
        std::size_t coupled_spans = 0;
        bool all_coupled = false;
    };
    std::vector<char> solo_failed(couples.size(), 0);
    std::set<std::pair<std::size_t, std::size_t>> solo_span_failed;
    const std::size_t spec_budget = std::max<std::size_t>(
        static_cast<std::size_t>(constants::budget_floor.value),
        static_cast<std::size_t>(constants::search_budget.value) / static_cast<std::size_t>(constants::pair_retry_budget_div.value));
    const auto lay_pairs = [&](const std::vector<std::size_t>& order, bool first_round) {
        std::vector<CoupleMade> made(couples.size());
        for (std::size_t order_index = 0; order_index < order.size(); ++order_index) {
            const auto pair_started = std::chrono::steady_clock::now();
            const std::size_t couple = order[order_index];
            const std::size_t one_idx = couples[couple].first, two_idx = couples[couple].second;
            State& one = states[one_idx];
            State& two = states[two_idx];
            const std::vector<PairSpan>& spans = couple_spans[couple];
            CoupleMade& entry = made[couple];
            entry.spans.resize(spans.size());
            std::vector<std::size_t> trunk_first, trunk_second;
            std::set<std::size_t> trunk_first_terms, trunk_second_terms;
            const Nm skew_most = board.skew_of(one.job.net, two.job.net);
            double cum_skew = 0.0;
            for (std::size_t slot = 0; slot < spans.size(); ++slot) {
                const PairSpan& span = spans[slot];
                const bool flip_span = slot > 0 && trunk_first_terms.count(span.far_first) != 0 && trunk_first_terms.count(span.near_first) == 0;
                const std::size_t nf = flip_span ? span.far_first : span.near_first;
                const std::size_t ns = flip_span ? span.far_second : span.near_second;
                const std::size_t ff = flip_span ? span.near_first : span.far_first;
                const std::size_t fs = flip_span ? span.near_second : span.far_second;
                const std::optional<Point> nf_tip = exit_tip_of(true, couple, nf);
                const std::optional<Point> ns_tip = exit_tip_of(false, couple, ns);
                const std::optional<Point> ff_tip = exit_tip_of(true, couple, ff);
                const std::optional<Point> fs_tip = exit_tip_of(false, couple, fs);
                const Point nf_pt = nf_tip ? *nf_tip : one.job.terminals[nf].centre;
                const Point ns_pt = ns_tip ? *ns_tip : two.job.terminals[ns].centre;
                const Point ff_pt = ff_tip ? *ff_tip : one.job.terminals[ff].centre;
                const Point fs_pt = fs_tip ? *fs_tip : two.job.terminals[fs].centre;
                const Point near_mid{(nf_pt.x + ns_pt.x) / 2, (nf_pt.y + ns_pt.y) / 2};
                const Point far_mid{(ff_pt.x + fs_pt.x) / 2, (ff_pt.y + fs_pt.y) / 2};
                const double span_dist = length_of(near_mid, far_mid);
                struct TipCombo {
                    std::optional<Point> nf_tip, ns_tip, ff_tip, fs_tip;
                };
                std::vector<TipCombo> tip_combos{{nf_tip, ns_tip, ff_tip, fs_tip}};
                {
                    const auto& alts_map = couple_bridges[couple].alt_tips;
                    std::vector<std::pair<std::optional<Point>, std::optional<Point>>> near_opts{{nf_tip, ns_tip}};
                    if (const auto nit = alts_map.find({nf, ns}); nit != alts_map.end())
                        for (const auto& [p1, p2] : nit->second)
                            if (!nf_tip || !ns_tip || !(*nf_tip == p1 && *ns_tip == p2)) near_opts.emplace_back(p1, p2);
                    std::vector<std::pair<std::optional<Point>, std::optional<Point>>> far_opts{{ff_tip, fs_tip}};
                    if (const auto fit = alts_map.find({ff, fs}); fit != alts_map.end())
                        for (const auto& [p1, p2] : fit->second)
                            if (!ff_tip || !fs_tip || !(*ff_tip == p1 && *fs_tip == p2)) far_opts.emplace_back(p1, p2);
                    const std::size_t max_alt_tips = static_cast<std::size_t>(constants::pair_alt_tip_cap.value);
                    for (std::size_t ni = 0; ni < near_opts.size() && tip_combos.size() <= max_alt_tips; ++ni)
                        for (std::size_t fi = 0; fi < far_opts.size() && tip_combos.size() <= max_alt_tips; ++fi) {
                            if (ni == 0 && fi == 0) continue;
                            tip_combos.push_back({near_opts[ni].first, near_opts[ni].second, far_opts[fi].first, far_opts[fi].second});
                        }
                }
                const auto make_pair_ends = [&](const TipCombo& tc) {
                    PairEnds pe;
                    pe.near_first = end_items(one, nf, true, couple);
                    pe.near_second = end_items(two, ns, false, couple);
                    pe.far_first = end_items(one, ff, true, couple);
                    pe.far_second = end_items(two, fs, false, couple);
                    pe.near_first_tip = tc.nf_tip;
                    pe.near_second_tip = tc.ns_tip;
                    pe.far_first_tip = tc.ff_tip;
                    pe.far_second_tip = tc.fs_tip;
                    pe.prior_skew = cum_skew;
                    if (skew_most > 0) pe.skew_limit = std::max<Nm>(1, skew_most / static_cast<Nm>(spans.size() - slot));
                    pe.count_near_copper = (slot == 0);
                    return pe;
                };
                const bool span_solo_failed = solo_failed[couple] != 0 || solo_span_failed.count({couple, slot}) != 0;
                SearchSetup pair_setup = setup.search;
                if (pair_global) pair_setup.guide = &pair_global->guide;
                if (span_solo_failed) pair_setup.budget = std::min(pair_setup.budget, spec_budget);
                keeper.lay(world, [&]() -> std::vector<std::size_t> {
                    entry.spans[slot] = route_pair(world, pair_setup, one.job.net, two.job.net, make_pair_ends(tip_combos.front()));
                    report.opened += entry.spans[slot].opened;
                    std::vector<std::size_t> laid = entry.spans[slot].first_items;
                    laid.insert(laid.end(), entry.spans[slot].second_items.begin(), entry.spans[slot].second_items.end());
                    return laid;
                });
                if (!entry.spans[slot].coupled && spans.size() > 1 && entry.coupled_spans > 0 && span_dist <= constants::pair_tap_span.value) {
                    const bool far_is_new = trunk_first_terms.count(span.far_first) == 0 && trunk_second_terms.count(span.far_second) == 0;
                    const bool near_is_new = trunk_first_terms.count(span.near_first) == 0 && trunk_second_terms.count(span.near_second) == 0;
                    if (far_is_new != near_is_new) {
                        const std::size_t tap_first_t = far_is_new ? span.far_first : span.near_first;
                        const std::size_t tap_second_t = far_is_new ? span.far_second : span.near_second;
                        const std::size_t anchor_first_t = far_is_new ? span.near_first : span.far_first;
                        const std::size_t anchor_second_t = far_is_new ? span.near_second : span.far_second;
                        std::vector<std::size_t> goal_first = end_items(one, anchor_first_t, true, couple);
                        goal_first.insert(goal_first.end(), trunk_first.begin(), trunk_first.end());
                        std::vector<std::size_t> goal_second = end_items(two, anchor_second_t, false, couple);
                        goal_second.insert(goal_second.end(), trunk_second.begin(), trunk_second.end());
                        SearchSetup tap_setup = setup.search;
                        tap_setup.budget = std::min(tap_setup.budget, spec_budget);
                        tap_setup.margin = std::min(tap_setup.margin, static_cast<Nm>(constants::breakout_reach.value));
                        tap_setup.margin_rounds = 1;
                        tap_setup.lanes.erase(std::remove_if(tap_setup.lanes.begin(), tap_setup.lanes.end(),
                                                             [&](const Lane& lane) { return lane.net == one.job.net || lane.net == two.job.net; }),
                                              tap_setup.lanes.end());
                        PairResult tap_res;
                        keeper.lay(world, [&]() -> std::vector<std::size_t> {
                            tap_res = {};
                            const auto try_tap = [&](bool swap) -> PairResult {
                                PairResult res;
                                const std::size_t tap_mark = world.mark();
                                const auto lay_leg = [&](int net, const std::vector<std::size_t>& src, const std::vector<std::size_t>& dst,
                                                         std::vector<std::size_t>& out_items, double& out_len, std::size_t& out_vias) {
                                    const SearchResult found = find_path(world, tap_setup, net, src, dst);
                                    res.opened += found.opened;
                                    if (!found.path || found.path->length > constants::breakout_reach.value) return false;
                                    for (const Item& item : found.path->items) {
                                        if (item.kind == ItemKind::via && !world.pours_admit(item)) return false;
                                        if (world.conflict(item)) return false;
                                        out_items.push_back(world.add(item));
                                    }
                                    out_len = found.path->length;
                                    out_vias = found.path->vias;
                                    return true;
                                };
                                std::size_t v1 = 0, v2 = 0;
                                const bool ok = swap
                                    ? (lay_leg(two.job.net, end_items(two, tap_second_t, false, couple), goal_second, res.second_items, res.second_length, v2) &&
                                       lay_leg(one.job.net, end_items(one, tap_first_t, true, couple), goal_first, res.first_items, res.first_length, v1))
                                    : (lay_leg(one.job.net, end_items(one, tap_first_t, true, couple), goal_first, res.first_items, res.first_length, v1) &&
                                       lay_leg(two.job.net, end_items(two, tap_second_t, false, couple), goal_second, res.second_items, res.second_length, v2));
                                if (!ok) {
                                    world.rollback(tap_mark);
                                    res.first_items.clear();
                                    res.second_items.clear();
                                    return res;
                                }
                                res.coupled = true;
                                res.loose_length = res.first_length + res.second_length;
                                res.vias = std::max(v1, v2);
                                return res;
                            };
                            const std::size_t best_mark = world.mark();
                            const PairResult direct = try_tap(false);
                            std::vector<Item> direct_f, direct_s;
                            if (direct.coupled) {
                                for (const std::size_t id : direct.first_items) direct_f.push_back(world.item(id));
                                for (const std::size_t id : direct.second_items) direct_s.push_back(world.item(id));
                            }
                            world.rollback(best_mark);
                            const PairResult swapped = try_tap(true);
                            std::vector<Item> swapped_f, swapped_s;
                            if (swapped.coupled) {
                                for (const std::size_t id : swapped.first_items) swapped_f.push_back(world.item(id));
                                for (const std::size_t id : swapped.second_items) swapped_s.push_back(world.item(id));
                            }
                            world.rollback(best_mark);
                            report.opened += direct.opened + swapped.opened;
                            const bool pick_swapped = swapped.coupled && (!direct.coupled || std::abs(swapped.first_length - swapped.second_length) < std::abs(direct.first_length - direct.second_length));
                            if (direct.coupled || swapped.coupled) {
                                PairResult chosen = pick_swapped ? swapped : direct;
                                const std::vector<Item>& f_src = pick_swapped ? swapped_f : direct_f;
                                const std::vector<Item>& s_src = pick_swapped ? swapped_s : direct_s;
                                chosen.first_items.clear();
                                chosen.second_items.clear();
                                for (const Item& item : f_src) chosen.first_items.push_back(world.add(item));
                                for (const Item& item : s_src) chosen.second_items.push_back(world.add(item));
                                tap_res = std::move(chosen);
                            }
                            std::vector<std::size_t> laid = tap_res.first_items;
                            laid.insert(laid.end(), tap_res.second_items.begin(), tap_res.second_items.end());
                            return laid;
                        });
                        if (tap_res.coupled) entry.spans[slot] = std::move(tap_res);
                    }
                }
                if (!entry.spans[slot].coupled && tip_combos.size() > 1) {
                    SearchSetup alt_setup = pair_setup;
                    alt_setup.budget = std::min(alt_setup.budget, spec_budget);
                    for (std::size_t tc_idx = 1; tc_idx < tip_combos.size() && !entry.spans[slot].coupled; ++tc_idx) {
                        PairResult alt_res;
                        keeper.lay(world, [&]() -> std::vector<std::size_t> {
                            alt_res = route_pair(world, alt_setup, one.job.net, two.job.net, make_pair_ends(tip_combos[tc_idx]));
                            report.opened += alt_res.opened;
                            std::vector<std::size_t> laid = alt_res.first_items;
                            laid.insert(laid.end(), alt_res.second_items.begin(), alt_res.second_items.end());
                            return laid;
                        });
                        if (alt_res.coupled) entry.spans[slot] = std::move(alt_res);
                    }
                }
                if (!span_solo_failed) {
                    struct YieldStub {
                        std::size_t state_idx = 0, term_idx = 0;
                        double dist = 0;
                        bool is_drop = false;
                    };
                    const auto collect_non_pair_yields = [&](const std::vector<Point>& hop_vias) {
                        std::optional<Box> corridor;
                        for (const Point& c : hop_vias) {
                            const Box b{c.x, c.y, c.x, c.y};
                            corridor = corridor ? layout::united(*corridor, b) : b;
                        }
                        const Box direct_box{std::min(near_mid.x, far_mid.x), std::min(near_mid.y, far_mid.y),
                                             std::max(near_mid.x, far_mid.x), std::max(near_mid.y, far_mid.y)};
                        corridor = corridor ? layout::united(*corridor, direct_box) : direct_box;
                        const Box search_box = layout::grown(*corridor, static_cast<Nm>(constants::pair_reach.value));
                        std::vector<YieldStub> found;
                        for (std::size_t s = 0; s < states.size(); ++s) {
                            if (paired.count(states[s].job.net) != 0) continue;
                            for (std::size_t t = 0; t < states[s].job.terminals.size(); ++t) {
                                if (t < states[s].taps.size() && !states[s].taps[t].empty()) continue;
                                const bool plane_drop = states[s].job.plane && t < states[s].done.size() && states[s].done[t] != 0 &&
                                                        t < states[s].drops.size() && !states[s].drops[t].empty() &&
                                                        (states[s].held.empty() || !states[s].held[t]);
                                const bool has_stub = !plane_drop && t < states[s].stubs.size() && !states[s].stubs[t].empty() &&
                                                      !(states[s].job.plane && t < states[s].done.size() && states[s].done[t] != 0);
                                if (!plane_drop && !has_stub) continue;
                                const std::vector<std::size_t>& yield_ids = plane_drop ? states[s].drops[t] : states[s].stubs[t];
                                std::optional<Box> sbox;
                                bool all_live = true;
                                for (const std::size_t sid : yield_ids) {
                                    if (sid < board.fixed.size() || !world.present(sid)) {
                                        all_live = false;
                                        break;
                                    }
                                    const Box b = world.item(sid).shape.bound();
                                    sbox = sbox ? layout::united(*sbox, b) : b;
                                }
                                if (!all_live || !sbox) continue;
                                bool hits = layout::overlaps(*sbox, search_box);
                                if (!hits && !plane_drop) {
                                    for (const Lane& lane : setup.search.lanes)
                                        if (std::find(yield_ids.begin(), yield_ids.end(), lane.stub) != yield_ids.end() &&
                                            layout::overlaps(lane.box, search_box)) {
                                            hits = true;
                                            break;
                                        }
                                }
                                if (!hits) continue;
                                const Point sc{(sbox->x0 + sbox->x1) / 2, (sbox->y0 + sbox->y1) / 2};
                                double dist = segment_distance(sc, near_mid, far_mid);
                                if (!hop_vias.empty()) {
                                    dist = length_of(sc, hop_vias.front());
                                    for (const Point& vp : hop_vias) dist = std::min(dist, length_of(sc, vp));
                                }
                                found.push_back({s, t, dist, plane_drop});
                            }
                        }
                        std::sort(found.begin(), found.end(), [](const YieldStub& a, const YieldStub& b) {
                            if (a.dist != b.dist) return a.dist < b.dist;
                            if (a.state_idx != b.state_idx) return a.state_idx < b.state_idx;
                            return a.term_idx < b.term_idx;
                        });
                        const std::size_t yield_cap = static_cast<std::size_t>(constants::pair_stub_yield_cap.value);
                        if (found.size() > yield_cap) found.resize(yield_cap);
                        return found;
                    };
                    const auto lift_non_pair_yields = [&](const std::vector<YieldStub>& cands, std::set<std::size_t>& lifted_ids,
                                                          std::map<std::size_t, State>& saved_states) {
                        for (const YieldStub& cand : cands) {
                            saved_states.emplace(cand.state_idx, states[cand.state_idx]);
                            State& st = states[cand.state_idx];
                            if (cand.is_drop) {
                                std::set<std::size_t> drop_set(st.drops[cand.term_idx].begin(), st.drops[cand.term_idx].end());
                                std::size_t drop_vias = 0;
                                for (const std::size_t sid : st.drops[cand.term_idx]) {
                                    lifted_ids.insert(sid);
                                    if (world.present(sid)) {
                                        if (world.item(sid).kind == ItemKind::via) ++drop_vias;
                                        world.remove(sid);
                                    }
                                }
                                st.items.erase(std::remove_if(st.items.begin(), st.items.end(), [&](std::size_t id) { return drop_set.count(id) != 0; }), st.items.end());
                                st.drops[cand.term_idx].clear();
                                st.done[cand.term_idx] = 0;
                                if (cand.term_idx < st.leans.size()) st.leans[cand.term_idx] = 0;
                                if (st.outcome.joined > 0) --st.outcome.joined;
                                st.outcome.vias = st.outcome.vias >= drop_vias ? st.outcome.vias - drop_vias : 0;
                            } else {
                                for (const std::size_t sid : st.stubs[cand.term_idx]) {
                                    lifted_ids.insert(sid);
                                    if (world.present(sid)) world.remove(sid);
                                }
                                st.stubs[cand.term_idx].clear();
                            }
                            keeper.invalidate(cand.state_idx, cand.term_idx);
                        }
                    };
                    const auto collect_own_stubs = [&]() {
                        std::vector<std::tuple<std::size_t, std::size_t, std::vector<std::size_t>>> own_lifted;
                        std::set<std::pair<std::size_t, std::size_t>> seen_own;
                        const auto collect_own = [&](std::size_t st_idx, std::size_t term, bool is_first) {
                            const std::set<std::size_t>& routed_terms = is_first ? trunk_first_terms : trunk_second_terms;
                            if (routed_terms.count(term) != 0) return;
                            const auto& groups = is_first ? couple_bridges[couple].first_groups : couple_bridges[couple].second_groups;
                            const auto git = groups.find(term);
                            const std::vector<std::size_t> members = git != groups.end() ? git->second : std::vector<std::size_t>{term};
                            for (const std::size_t m : members)
                                if (routed_terms.count(m) == 0 && m < states[st_idx].stubs.size() && !states[st_idx].stubs[m].empty() && seen_own.insert({st_idx, m}).second)
                                    own_lifted.emplace_back(st_idx, m, states[st_idx].stubs[m]);
                        };
                        collect_own(one_idx, span.near_first, true);
                        collect_own(one_idx, span.far_first, true);
                        collect_own(two_idx, span.near_second, false);
                        collect_own(two_idx, span.far_second, false);
                        return own_lifted;
                    };
                    const PairResult& orig = entry.spans[slot];
                    const Item& n1 = world.item(one.job.terminals[span.near_first].items.front());
                    const Item& n2 = world.item(two.job.terminals[span.near_second].items.front());
                    const Item& f1 = world.item(one.job.terminals[span.far_first].items.front());
                    const Item& f2 = world.item(two.job.terminals[span.far_second].items.front());
                    bool shared_layer = false;
                    for (std::size_t on = std::max({n1.first, n2.first, f1.first, f2.first});
                         on <= std::min({n1.last, n2.last, f1.last, f2.last}); ++on) {
                        if (board.rules.layers[on].kind == LayerKind::signal && board.routable(one.job.net, on)) {
                            shared_layer = true;
                            break;
                        }
                    }
                    bool non_pair_yield_exhausted = false;
                    bool own_yield_exhausted = false;
                    const bool avoid_vias = orig.coupled && orig.vias >= 2;
                    if ((first_round && shared_layer && avoid_vias) || !orig.coupled) {
                        std::vector<Point> hop_vias;
                        if (avoid_vias) {
                            for (const std::vector<std::size_t>* group : {&orig.first_items, &orig.second_items})
                                for (const std::size_t id : *group)
                                    if (world.present(id) && world.item(id).kind == ItemKind::via)
                                        hop_vias.push_back(world.item(id).shape.core[0]);
                        }
                        const std::vector<YieldStub> candidates = collect_non_pair_yields(hop_vias);
                        if (!candidates.empty()) {
                            const std::size_t retry_mark = world.mark();
                            for (const std::size_t id : orig.first_items)
                                if (world.present(id)) world.remove(id);
                            for (const std::size_t id : orig.second_items)
                                if (world.present(id)) world.remove(id);
                            std::set<std::size_t> lifted_stub_ids;
                            std::map<std::size_t, State> saved_states;
                            lift_non_pair_yields(candidates, lifted_stub_ids, saved_states);
                            SearchSetup retry_setup = pair_setup;
                            retry_setup.budget = std::min(retry_setup.budget, avoid_vias ? spec_budget : spec_budget * 2);
                            retry_setup.lanes.erase(
                                std::remove_if(retry_setup.lanes.begin(), retry_setup.lanes.end(),
                                               [&](const Lane& lane) { return lifted_stub_ids.count(lane.stub) != 0; }),
                                retry_setup.lanes.end());
                            PairResult retry;
                            keeper.lay(world, [&]() -> std::vector<std::size_t> {
                                retry = route_pair(world, retry_setup, one.job.net, two.job.net, make_pair_ends(tip_combos.front()));
                                report.opened += retry.opened;
                                std::vector<std::size_t> laid = retry.first_items;
                                laid.insert(laid.end(), retry.second_items.begin(), retry.second_items.end());
                                return laid;
                            });
                            if (retry.coupled && (!orig.coupled || retry.vias < orig.vias)) {
                                entry.spans[slot] = std::move(retry);
                                setup.search.lanes.erase(
                                    std::remove_if(setup.search.lanes.begin(), setup.search.lanes.end(),
                                                   [&](const Lane& lane) { return lifted_stub_ids.count(lane.stub) != 0; }),
                                    setup.search.lanes.end());
                            } else {
                                if (!retry.coupled && (retry.opened >= retry_setup.budget || retry.why.find("budget") != std::string::npos))
                                    non_pair_yield_exhausted = true;
                                world.rollback(retry_mark);
                                for (const auto& [st_idx, prev_st] : saved_states) states[st_idx] = prev_st;
                                for (const YieldStub& cand : candidates) keeper.invalidate(cand.state_idx, cand.term_idx);
                            }
                        }
                    }
                    if (!orig.coupled && (!entry.spans[slot].coupled || (shared_layer && entry.spans[slot].vias >= 2))) {
                        const auto own_lifted = collect_own_stubs();
                        if (!own_lifted.empty()) {
                            const PairResult prev_best = entry.spans[slot];
                            const std::size_t own_mark = world.mark();
                            for (const std::size_t id : prev_best.first_items)
                                if (world.present(id)) world.remove(id);
                            for (const std::size_t id : prev_best.second_items)
                                if (world.present(id)) world.remove(id);
                            std::set<std::size_t> own_stub_ids;
                            for (const auto& [st_idx, term_idx, prev_stub] : own_lifted) {
                                for (const std::size_t sid : prev_stub) {
                                    own_stub_ids.insert(sid);
                                    if (world.present(sid)) world.remove(sid);
                                }
                                states[st_idx].stubs[term_idx].clear();
                                keeper.invalidate(st_idx, term_idx);
                            }
                            SearchSetup own_retry_setup = pair_setup;
                            own_retry_setup.budget = std::min(own_retry_setup.budget, prev_best.coupled ? spec_budget : spec_budget * 2);
                            own_retry_setup.lanes.erase(
                                std::remove_if(own_retry_setup.lanes.begin(), own_retry_setup.lanes.end(),
                                               [&](const Lane& lane) {
                                                   return lane.net == one.job.net || lane.net == two.job.net || own_stub_ids.count(lane.stub) != 0;
                                               }),
                                own_retry_setup.lanes.end());
                            PairResult own_retry;
                            keeper.lay(world, [&]() -> std::vector<std::size_t> {
                                own_retry = route_pair(world, own_retry_setup, one.job.net, two.job.net, make_pair_ends(tip_combos.front()));
                                report.opened += own_retry.opened;
                                std::vector<std::size_t> laid = own_retry.first_items;
                                laid.insert(laid.end(), own_retry.second_items.begin(), own_retry.second_items.end());
                                return laid;
                            });
                            if (own_retry.coupled && (!prev_best.coupled || own_retry.vias < prev_best.vias)) {
                                entry.spans[slot] = std::move(own_retry);
                                setup.search.lanes.erase(
                                    std::remove_if(setup.search.lanes.begin(), setup.search.lanes.end(),
                                                   [&](const Lane& lane) { return own_stub_ids.count(lane.stub) != 0; }),
                                    setup.search.lanes.end());
                            } else {
                                if (!own_retry.coupled && (own_retry.opened >= own_retry_setup.budget || own_retry.why.find("budget") != std::string::npos))
                                    own_yield_exhausted = true;
                                world.rollback(own_mark);
                                for (const auto& [st_idx, term_idx, prev_stub] : own_lifted) {
                                    states[st_idx].stubs[term_idx] = prev_stub;
                                    keeper.invalidate(st_idx, term_idx);
                                }
                            }
                        }
                    }
                    if ((!entry.spans[slot].coupled || (first_round && shared_layer && entry.spans[slot].vias >= 2)) &&
                        !(non_pair_yield_exhausted && own_yield_exhausted)) {
                        const std::vector<YieldStub> comb_non_pair = collect_non_pair_yields({});
                        const auto comb_own = collect_own_stubs();
                        const bool worth_combined = (!comb_non_pair.empty() && !comb_own.empty()) ||
                                                    (!entry.spans[slot].coupled && tip_combos.size() > 1 && (!comb_non_pair.empty() || !comb_own.empty()));
                        if (worth_combined) {
                            const PairResult prev_best = entry.spans[slot];
                            const std::size_t comb_mark = world.mark();
                            for (const std::size_t id : prev_best.first_items)
                                if (world.present(id)) world.remove(id);
                            for (const std::size_t id : prev_best.second_items)
                                if (world.present(id)) world.remove(id);
                            std::set<std::size_t> comb_lifted_ids;
                            std::map<std::size_t, State> comb_saved_states;
                            lift_non_pair_yields(comb_non_pair, comb_lifted_ids, comb_saved_states);
                            for (const auto& [st_idx, term_idx, prev_stub] : comb_own) {
                                for (const std::size_t sid : prev_stub) {
                                    comb_lifted_ids.insert(sid);
                                    if (world.present(sid)) world.remove(sid);
                                }
                                states[st_idx].stubs[term_idx].clear();
                                keeper.invalidate(st_idx, term_idx);
                            }
                            SearchSetup comb_setup = pair_setup;
                            comb_setup.budget = std::min(comb_setup.budget, spec_budget);
                            comb_setup.lanes.erase(
                                std::remove_if(comb_setup.lanes.begin(), comb_setup.lanes.end(),
                                               [&](const Lane& lane) {
                                                   return (!comb_own.empty() && (lane.net == one.job.net || lane.net == two.job.net)) ||
                                                          comb_lifted_ids.count(lane.stub) != 0;
                                               }),
                                comb_setup.lanes.end());
                            const std::size_t comb_tip_limit = prev_best.coupled ? std::size_t{1}
                                                                                 : std::min(tip_combos.size(), static_cast<std::size_t>(constants::pair_comb_tip_cap.value));
                            bool improved = false;
                            for (std::size_t tc_idx = 0; tc_idx < comb_tip_limit; ++tc_idx) {
                                const TipCombo& tc = tip_combos[tc_idx];
                                PairResult comb_retry;
                                keeper.lay(world, [&]() -> std::vector<std::size_t> {
                                    comb_retry = route_pair(world, comb_setup, one.job.net, two.job.net, make_pair_ends(tc));
                                    report.opened += comb_retry.opened;
                                    std::vector<std::size_t> laid = comb_retry.first_items;
                                    laid.insert(laid.end(), comb_retry.second_items.begin(), comb_retry.second_items.end());
                                    return laid;
                                });
                                if (comb_retry.coupled && (!prev_best.coupled || comb_retry.vias < prev_best.vias)) {
                                    entry.spans[slot] = std::move(comb_retry);
                                    setup.search.lanes.erase(
                                        std::remove_if(setup.search.lanes.begin(), setup.search.lanes.end(),
                                                       [&](const Lane& lane) { return comb_lifted_ids.count(lane.stub) != 0; }),
                                        setup.search.lanes.end());
                                    improved = true;
                                    break;
                                }
                            }
                            if (!improved) {
                                world.rollback(comb_mark);
                                for (const auto& [st_idx, prev_st] : comb_saved_states) states[st_idx] = prev_st;
                                for (const YieldStub& cand : comb_non_pair) keeper.invalidate(cand.state_idx, cand.term_idx);
                                for (const auto& [st_idx, term_idx, prev_stub] : comb_own) {
                                    states[st_idx].stubs[term_idx] = prev_stub;
                                    keeper.invalidate(st_idx, term_idx);
                                }
                            }
                        }
                    }
                }
                if (entry.spans[slot].coupled) {
                    ++entry.coupled_spans;
                    cum_skew += entry.spans[slot].first_length - entry.spans[slot].second_length;
                    trunk_first.insert(trunk_first.end(), entry.spans[slot].first_items.begin(), entry.spans[slot].first_items.end());
                    trunk_second.insert(trunk_second.end(), entry.spans[slot].second_items.begin(), entry.spans[slot].second_items.end());
                    trunk_first_terms.insert(span.near_first);
                    trunk_first_terms.insert(span.far_first);
                    trunk_second_terms.insert(span.near_second);
                    trunk_second_terms.insert(span.far_second);
                }
            }
            entry.all_coupled = !spans.empty() && entry.coupled_spans == spans.size();
            if (order_index == 0) {
                if (!spans.empty() && entry.coupled_spans == 0) solo_failed[couple] = 1;
                for (std::size_t slot = 0; slot < spans.size(); ++slot)
                    if (!entry.spans[slot].coupled) solo_span_failed.insert({couple, slot});
            }
            const double pair_dt = std::chrono::duration<double>(std::chrono::steady_clock::now() - pair_started).count();
            if (setup.progress && pair_dt >= 2.0) {
                std::ostringstream line;
                line << std::fixed << std::setprecision(1) << "pair[" << order_index << "] "
                     << board.nets[static_cast<std::size_t>(one.job.net)].name << " coupled=" << entry.coupled_spans
                     << "/" << spans.size() << " (" << pair_dt << "s, opened=" << report.opened << ")";
                tell(line.str());
            }
        }
        return made;
    };
    const auto coupled_in = [](const std::vector<CoupleMade>& made) {
        std::size_t total = 0;
        for (const CoupleMade& entry : made) total += entry.coupled_spans;
        return total;
    };
    std::vector<std::size_t> order;
    std::size_t laying = 0;
    for (std::size_t couple = 0; couple < couples.size(); ++couple)
        if (!settled[couple]) {
            order.push_back(couple);
            laying += couple_spans[couple].size();
        }
    const std::size_t before_pairs = world.mark();
    const std::size_t before_items = world.size();
    std::vector<char> pre_present(before_items, 0);
    for (std::size_t id = 0; id < before_items; ++id) pre_present[id] = world.present(id) ? 1 : 0;
    const std::vector<State> saved_pair_states = states;
    const std::vector<Lane> saved_lanes = setup.search.lanes;
    const auto restore_before_pairs = [&]() {
        world.rollback(before_pairs);
        for (std::size_t s = 0; s < states.size(); ++s) {
            const bool changed = states[s].stubs != saved_pair_states[s].stubs ||
                                 states[s].drops != saved_pair_states[s].drops ||
                                 states[s].done != saved_pair_states[s].done;
            if (changed) {
                for (std::size_t t = 0; t < states[s].job.terminals.size(); ++t) keeper.invalidate(s, t);
            }
        }
        states = saved_pair_states;
        setup.search.lanes = saved_lanes;
    };
    struct BestPairSnapshot {
        std::vector<std::size_t> removed_pre;
        std::vector<std::pair<std::size_t, Item>> added_live;
        std::vector<CoupleMade> made;
        std::vector<State> states;
        std::vector<Lane> lanes;
        std::size_t round = 0;
    };
    const auto capture_snapshot = [&](std::size_t round_idx, const std::vector<CoupleMade>& cur_made) {
        BestPairSnapshot snap;
        for (std::size_t id = 0; id < before_items; ++id) {
            if (pre_present[id] != 0 && !world.present(id)) snap.removed_pre.push_back(id);
        }
        for (std::size_t id = before_items; id < world.size(); ++id) {
            if (world.present(id)) snap.added_live.emplace_back(id, world.item(id));
        }
        snap.made = cur_made;
        snap.states = states;
        snap.lanes = setup.search.lanes;
        snap.round = round_idx;
        return snap;
    };
    std::vector<std::size_t> best_order = order;
    tell("pair_round 0 start (" + std::to_string(order.size()) + " pairs)");
    std::vector<CoupleMade> made = lay_pairs(order, true);
    std::size_t best = coupled_in(made);
    std::size_t best_round = 0;
    std::size_t last_round = 0;
    std::optional<BestPairSnapshot> best_snap;
    tell("pair_round 0 done (" + std::to_string(best) + "/" + std::to_string(laying) + " spans)");
    std::vector<std::vector<std::size_t>> tried{order};
    for (std::size_t round = 1; round < static_cast<std::size_t>(constants::pair_rounds.value) && coupled_in(made) < laying; ++round) {
        std::stable_partition(order.begin(), order.end(), [&](std::size_t couple) { return !made[couple].all_coupled; });
        if (std::find(tried.begin(), tried.end(), order) != tried.end()) break;
        tried.push_back(order);
        if (!best_snap) best_snap = capture_snapshot(0, made);
        restore_before_pairs();
        tell("pair_round " + std::to_string(round) + " start");
        made = lay_pairs(order, false);
        last_round = round;
        ++report.pair_rounds;
        const std::size_t cur_coupled = coupled_in(made);
        tell("pair_round " + std::to_string(round) + " done (" + std::to_string(cur_coupled) + "/" + std::to_string(laying) + " spans)");
        if (cur_coupled > best) {
            best = cur_coupled;
            best_order = order;
            best_round = round;
            if (best < laying) best_snap = capture_snapshot(round, made);
        }
    }
    if (last_round != best_round && best_snap) {
        restore_before_pairs();
        for (const std::size_t id : best_snap->removed_pre) {
            if (world.present(id)) world.remove(id);
        }
        std::unordered_map<std::size_t, std::size_t> id_map;
        id_map.reserve(best_snap->added_live.size());
        for (const auto& [old_id, item] : best_snap->added_live) id_map[old_id] = world.add(item);
        const auto remap_id = [&](std::size_t& id) {
            const auto it = id_map.find(id);
            if (it != id_map.end()) id = it->second;
        };
        const auto remap_vec = [&](std::vector<std::size_t>& vec) {
            for (std::size_t& id : vec) remap_id(id);
        };
        for (CoupleMade& cm : best_snap->made) {
            for (PairResult& pr : cm.spans) {
                remap_vec(pr.first_items);
                remap_vec(pr.second_items);
                remap_vec(pr.first_trunk);
                remap_vec(pr.second_trunk);
                for (auto& r : pr.runs) {
                    remap_id(r[0]);
                    remap_id(r[1]);
                }
            }
        }
        made = std::move(best_snap->made);
        states = std::move(best_snap->states);
        setup.search.lanes = std::move(best_snap->lanes);
        for (std::size_t s = 0; s < states.size(); ++s) {
            const bool changed = states[s].stubs != saved_pair_states[s].stubs ||
                                 states[s].drops != saved_pair_states[s].drops ||
                                 states[s].done != saved_pair_states[s].done;
            if (changed) {
                for (std::size_t t = 0; t < states[s].job.terminals.size(); ++t) keeper.invalidate(s, t);
            }
        }
    }
    for (const std::size_t couple : best_order) {
        State& one = states[couples[couple].first];
        State& two = states[couples[couple].second];
        const CoupleMade& entry = made[couple];
        if (entry.coupled_spans == 0) {
            for (const PairResult& laid : entry.spans) {
                for (const std::size_t id : laid.first_items)
                    if (world.present(id)) world.remove(id);
                for (const std::size_t id : laid.second_items)
                    if (world.present(id)) world.remove(id);
            }
            for (State::Laid& laid : one.paths) laid.coupled = false;
            for (State::Laid& laid : two.paths) laid.coupled = false;
            std::vector<char> fallback_filter(states.size(), 0);
            fallback_filter[couples[couple].first] = 1;
            fallback_filter[couples[couple].second] = 1;
            prune_dangling(world, states, &fallback_filter, nullptr);
            const std::string why = entry.spans.empty() ? std::string("no matched terminals to pair") : entry.spans.front().why;
            report.loose_pairs.push_back(board.nets[static_cast<std::size_t>(one.job.net)].name + ": " + why);
            continue;
        }
        double total_first = 0, total_second = 0, total_coupled = 0, total_loose = 0, total_before = 0;
        std::size_t total_vias = 0, total_bumps = 0;
        std::string missed;
        for (const PairResult& laid : entry.spans) {
            if (!laid.coupled) {
                for (const std::size_t id : laid.first_items)
                    if (world.present(id)) world.remove(id);
                for (const std::size_t id : laid.second_items)
                    if (world.present(id)) world.remove(id);
                missed += (missed.empty() ? "" : "; ") + laid.why;
                continue;
            }
            report.coupled_length += laid.coupled_length;
            report.breakout_length += laid.loose_length;
            total_coupled += laid.coupled_length;
            total_loose += laid.loose_length;
            total_first += laid.first_length;
            total_second += laid.second_length;
            total_before += laid.skew_before;
            total_vias += laid.vias;
            total_bumps += laid.bumps;
            one.paths.push_back({laid.first_items, laid.first_length, laid.vias, true, laid.first_trunk});
            one.items.insert(one.items.end(), laid.first_items.begin(), laid.first_items.end());
            two.paths.push_back({laid.second_items, laid.second_length, laid.vias, true, laid.second_trunk});
            two.items.insert(two.items.end(), laid.second_items.begin(), laid.second_items.end());
            stitch_returns(world, laid, board.nets[static_cast<std::size_t>(one.job.net)].name, report, keeper);
        }
        const PairBridge& bridge = couple_bridges[couple];
        bool complete = entry.all_coupled &&
                        couple_spans[couple].size() + bridge.first_links + 1 == one.job.terminals.size() &&
                        couple_spans[couple].size() + bridge.second_links + 1 == two.job.terminals.size();
        if (complete) {
            for (const State* state : {&one, &two}) {
                const std::vector<std::size_t> reach = copper_from(world, state->job.net, state->job.terminals.front().items);
                const bool connected = std::all_of(state->job.terminals.begin(), state->job.terminals.end(), [&](const Terminal& terminal) {
                    return std::any_of(terminal.items.begin(), terminal.items.end(), [&](std::size_t id) {
                        return std::binary_search(reach.begin(), reach.end(), id);
                    });
                });
                if (!connected) {
                    complete = false;
                    break;
                }
            }
        }
        std::ostringstream row;
        row << std::fixed << std::setprecision(2) << board.nets[static_cast<std::size_t>(one.job.net)].name << " " << total_first / layout::constants::nano_scale.value << " mm, "
            << board.nets[static_cast<std::size_t>(two.job.net)].name << " " << total_second / layout::constants::nano_scale.value << " mm, apart by "
            << std::abs(total_first - total_second) / layout::constants::nano_scale.value << " mm";
        const Nm most = board.skew_of(one.job.net, two.job.net);
        if (total_bumps > 0) row << " after " << total_bumps << " bumps on the shorter track (was " << total_before / layout::constants::nano_scale.value << " mm)";
        if (complete && most > 0 && std::abs(total_first - total_second) > static_cast<double>(most)) {
            row << "; OVER the " << layout::to_mm(most) << " mm it is allowed, no room for more bumps";
            ++report.unmatched_pairs;
        }
        report.pair_skews.emplace_back(std::abs(total_first - total_second), row.str());
        if (complete) {
            ++report.coupled_pairs;
            report.coupled_nets.push_back(one.job.net);
            report.coupled_nets.push_back(two.job.net);
            for (State* state : {&one, &two}) {
                const bool is_one = state == &one;
                state->coupled = true;
                state->outcome.net = state->job.net;
                state->outcome.links = state->job.terminals.size() - 1;
                state->outcome.joined = state->outcome.links;
                state->outcome.length = total_coupled + total_loose / 2 + (is_one ? bridge.first_length : bridge.second_length);
                state->outcome.vias = total_vias + (is_one ? bridge.first_vias : bridge.second_vias);
            }
        } else {
            std::set<std::size_t> coupled_terms_one, coupled_terms_two;
            for (std::size_t slot = 0; slot < entry.spans.size() && slot < couple_spans[couple].size(); ++slot) {
                if (!entry.spans[slot].coupled) continue;
                coupled_terms_one.insert(couple_spans[couple][slot].near_first);
                coupled_terms_one.insert(couple_spans[couple][slot].far_first);
                coupled_terms_two.insert(couple_spans[couple][slot].near_second);
                coupled_terms_two.insert(couple_spans[couple][slot].far_second);
            }
            for (const auto& [rep, copper_ids] : bridge.first_copper)
                if (coupled_terms_one.count(rep) == 0) {
                    const std::set<std::size_t> cset(copper_ids.begin(), copper_ids.end());
                    for (State::Laid& lp : one.paths)
                        if (lp.coupled && lp.trunk_items.empty() && std::any_of(lp.items.begin(), lp.items.end(), [&](std::size_t id) { return cset.count(id) != 0; }))
                            lp.coupled = false;
                }
            for (const auto& [rep, copper_ids] : bridge.second_copper)
                if (coupled_terms_two.count(rep) == 0) {
                    const std::set<std::size_t> cset(copper_ids.begin(), copper_ids.end());
                    for (State::Laid& lp : two.paths)
                        if (lp.coupled && lp.trunk_items.empty() && std::any_of(lp.items.begin(), lp.items.end(), [&](std::size_t id) { return cset.count(id) != 0; }))
                            lp.coupled = false;
                }
            std::vector<char> partial_filter(states.size(), 0);
            partial_filter[couples[couple].first] = 1;
            partial_filter[couples[couple].second] = 1;
            prune_dangling(world, states, &partial_filter, nullptr);
            report.loose_pairs.push_back(board.nets[static_cast<std::size_t>(one.job.net)].name + ": " + std::to_string(entry.coupled_spans) + " of " +
                                         std::to_string(entry.spans.size()) + " spans coupled" + (missed.empty() ? "" : "; " + missed));
        }
    }
    part("pairs");
    if (!setup.drops_alone) {
        std::vector<GlobalNet> planned;
        for (const State& state : states) {
            if (state.coupled || (state.resumed && whole(state))) continue;
            const Net& net_info = board.nets[static_cast<std::size_t>(state.job.net)];
            const NetClass& nc = board.rules.classes[net_info.net_class];
            double peak_amps = 0;
            for (const double a : state.amps) peak_amps = std::max(peak_amps, a);
            const Nm outer_w = peak_amps > 0 ? width_for(peak_amps, board.rules.layers.front().copper, false) : 0;
            const std::size_t need_vias = peak_amps > 0 ? vias_for(peak_amps, board.rules.vias[nc.via].drill) : 1;
            GlobalNet entry{state.job.net, state.job.plane, {}, std::max(nc.track, outer_w), nc.clearance, need_vias, net_info.bound};
            for (std::size_t terminal = 0; terminal < state.job.terminals.size(); ++terminal) {
                const std::vector<std::size_t>& stub = state.stubs[terminal];
                GlobalPin pin{stub.empty() ? state.job.terminals[terminal].centre : centre_of(world.item(stub.back())), board.rules.layers.size(), 0};
                for (const std::vector<std::size_t>* ids : {&state.job.terminals[terminal].items, &stub})
                    for (const std::size_t id : *ids) {
                        pin.first = std::min(pin.first, world.item(id).first);
                        pin.last = std::max(pin.last, world.item(id).last);
                    }
                entry.pins.push_back(pin);
            }
            for (std::size_t terminal = 0; terminal < state.job.terminals.size(); ++terminal)
                for (const std::size_t tap : state.taps[terminal])
                    planned.push_back({state.job.net, false, {entry.pins[terminal], {centre_of(world.item(tap)), world.item(tap).first, world.item(tap).last}}, board.rules.least_track, nc.clearance, 1, false});
            planned.push_back(std::move(entry));
        }
        global_holder.emplace(plan_global(world, planned, setup.search.via * static_cast<Nm>(constants::global_via_ratio.value)));
        const GlobalPlan& global = *global_holder;
        report.global = global.report.text;
        report.global_overuse = global.report.overuse.empty() ? 0 : global.report.overuse[global.report.kept - 1];
        report.crowded_cells = global.report.crowded;
        setup.search.guide = &global.guide;
        part("global plan");
        tell("global plan in " + std::to_string(global.report.rounds) + " rounds, overuse left " + std::to_string(global.report.overuse.empty() ? 0.0 : global.report.overuse.back()));
    }
    tell("pairs coupled " + std::to_string(report.coupled_pairs) + " of " + std::to_string(couples.size()) + ", lattice points " + std::to_string(report.opened));
    report.held = keeper.held;
    report.kept_opened = keeper.opened;
    report.held_pins = keeper.notes;
    fixed = world.size();
    if (setup.resume && stated.checkpoint_in.empty()) {
        std::map<std::size_t, std::string> sensing;
        for (const State& state : states)
            for (std::size_t index = 0; index < state.sensed.size(); ++index)
                for (const std::size_t id : state.sensed[index]) sensing[id] = world.item(state.job.terminals[index].items.front()).owner;
        std::set<std::size_t> paired_copper;
        for (const State& state : states)
            if (state.coupled) paired_copper.insert(state.items.begin(), state.items.end());
        std::vector<std::size_t> loose;
        for (const std::size_t id : resumed.kept)
            if (paired_copper.count(id) == 0) loose.push_back(id);
        const std::map<std::size_t, std::size_t> moved = rehome(world, loose, sensing);
        for (State& state : states) renumber(state, moved);
        report.resumed = moved.size() + paired_copper.size();
        for (const State& state : states) report.resumed_nets += state.items.empty() ? 0 : 1;
        report.lifted = resumed.lifted;
    }
    if (setup.pairs_only) {
        for (const Lane& lane : setup.search.lanes)
            if (std::find(report.coupled_nets.begin(), report.coupled_nets.end(), lane.net) == report.coupled_nets.end()) report.lanes.push_back(lane);
        for (const State& state : states) {
            report.links += state.coupled ? state.outcome.links : 0;
            report.joined += state.coupled ? state.outcome.joined : 0;
            for (std::size_t terminal = 0; terminal < state.job.terminals.size(); ++terminal)
                report.terminals.push_back({state.job.net, state.job.terminals[terminal].items.front(), state.job.plane && terminal < state.done.size() && state.done[terminal] != 0,
                                            state.job.plane && terminal < state.done.size() && state.done[terminal] != 0 ? state.drops[terminal]
                                            : terminal < state.stubs.size() ? state.stubs[terminal] : std::vector<std::size_t>{}});
        }
        return report;
    }
    init_active_lanes(setup.search.lanes);
    }
    keeper_holder.reset();
    if (stated.stop_after == RouteStage::pairs) {
        if (!stated.checkpoint_out.empty()) save_stage_checkpoint(RouteStage::pairs);
        return finish_report(false);
    }
    if (start_stage < RouteStage::senses) {
    std::vector<std::pair<double, std::size_t>> sensing;
    for (std::size_t index = 0; index < states.size(); ++index) {
        double nearest = -1;
        for (std::size_t terminal = 0; terminal < states[index].taps.size(); ++terminal)
            for (const std::size_t tap : states[index].taps[terminal]) {
                const double away = length_of(states[index].job.terminals[terminal].centre, centre_of(world.item(tap)));
                if (nearest < 0 || away < nearest) nearest = away;
            }
        if (nearest >= 0) sensing.emplace_back(nearest, index);
    }
    std::stable_sort(sensing.begin(), sensing.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    if (setup.drops_alone) {
        for (State& state : states) {
            if (!state.job.plane) continue;
            const std::size_t count = state.job.terminals.size();
            if (state.done.empty()) {
                state.done.assign(count, 0);
                state.drops.assign(count, {});
                state.leans.assign(count, 0);
            }
            for (std::size_t terminal = 0; terminal < count; ++terminal) {
                TerminalState known{state.job.net, state.job.terminals[terminal].items.front(), state.done[terminal] != 0};
                if (!known.done) {
                    const std::size_t mark = world.mark();
                    const State before = state;
                    for (std::size_t other = 0; other < count; ++other) state.done[other] = other == terminal ? 0 : 1;
                    lanes_dirty = true;
                    route(setup, state, false);
                    known.done = state.done[terminal] != 0;
                    if (terminal < state.stubs.size())
                        for (const std::size_t id : state.stubs[terminal]) known.copper.push_back(world.item(id));
                    for (const std::size_t id : state.drops[terminal]) known.copper.push_back(world.item(id));
                    world.rollback(mark);
                    state = before;
                    lanes_dirty = true;
                } else {
                    if (terminal < state.stubs.size())
                        for (const std::size_t id : state.stubs[terminal]) known.copper.push_back(world.item(id));
                    for (const std::size_t id : state.drops[terminal]) known.copper.push_back(world.item(id));
                }
                report.terminals.push_back(std::move(known));
            }
        }
        return report;
    }
    const auto run_cleanup = [&](bool verbose, std::pair<std::size_t, std::size_t>* guarded_faults = nullptr,
                               const std::function<std::pair<std::size_t, std::size_t>()>& check_faults = {}) {
        const auto run_guarded = [&](auto pass_fn, const std::vector<char>* in_filter, std::vector<char>* out_changed) -> std::size_t {
            if (!guarded_faults || !check_faults) return pass_fn(in_filter, out_changed);
            std::vector<std::size_t> initial_indices;
            initial_indices.reserve(states.size());
            for (std::size_t i = 0; i < states.size(); ++i)
                if (!in_filter || (*in_filter)[i]) initial_indices.push_back(i);
            if (initial_indices.empty()) return 0;
            std::function<std::size_t(const std::vector<std::size_t>&)> bisect = [&](const std::vector<std::size_t>& indices) -> std::size_t {
                if (indices.empty()) return 0;
                const std::size_t mark = world.mark();
                std::vector<State> saved_subset;
                saved_subset.reserve(indices.size());
                std::vector<char> mask(states.size(), 0);
                for (const std::size_t idx : indices) {
                    saved_subset.push_back(states[idx]);
                    mask[idx] = 1;
                }
                std::vector<char> local_changed(states.size(), 0);
                const std::size_t count = pass_fn(&mask, &local_changed);
                std::vector<std::size_t> dirty_indices;
                for (const std::size_t idx : indices)
                    if (local_changed[idx]) dirty_indices.push_back(idx);
                if (count == 0 && dirty_indices.empty()) return 0;
                const std::pair<std::size_t, std::size_t> after = check_faults();
                if (after.first <= guarded_faults->first && after.second <= guarded_faults->second) {
                    *guarded_faults = after;
                    if (out_changed) {
                        for (const std::size_t idx : dirty_indices) (*out_changed)[idx] = 1;
                    }
                    return count;
                }
                world.rollback(mark);
                for (std::size_t pos = 0; pos < indices.size(); ++pos) states[indices[pos]] = saved_subset[pos];
                const std::vector<std::size_t>& split_src = !dirty_indices.empty() ? dirty_indices : indices;
                if (split_src.size() <= 1) return 0;
                const std::size_t mid = split_src.size() / 2;
                const std::vector<std::size_t> left(split_src.begin(), split_src.begin() + static_cast<std::ptrdiff_t>(mid));
                const std::vector<std::size_t> right(split_src.begin() + static_cast<std::ptrdiff_t>(mid), split_src.end());
                return bisect(left) + bisect(right);
            };
            return bisect(initial_indices);
        };
        std::size_t total_snapped = 0, total_pruned = 0, total_butt = 0, total_split = 0, total_healed = 0;
        const std::size_t max_cleanup = static_cast<std::size_t>(constants::cleanup_passes.value);
        std::vector<char> dirty(states.size(), 1);
        for (std::size_t pass = 0; pass < max_cleanup; ++pass) {
            std::vector<char> next_dirty(states.size(), 0);
            const std::size_t s = run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return snap_via_centers(world, states, f, c); }, &dirty, &next_dirty);
            std::vector<char> active_dirty(states.size(), 0);
            for (std::size_t i = 0; i < states.size(); ++i) active_dirty[i] = (dirty[i] || next_dirty[i]) ? 1 : 0;
            const std::size_t p = run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return prune_dangling(world, states, f, c); }, &active_dirty, &next_dirty);
            for (std::size_t i = 0; i < states.size(); ++i) active_dirty[i] = (dirty[i] || next_dirty[i]) ? 1 : 0;
            const std::size_t b = run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return snap_butt_joints(world, states, f, c); }, &active_dirty, &next_dirty);
            for (std::size_t i = 0; i < states.size(); ++i) active_dirty[i] = (dirty[i] || next_dirty[i]) ? 1 : 0;
            const std::size_t w_in = run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return weld_micro_stubs_and_pad_grazes(world, states, f, c); }, &active_dirty, &next_dirty);
            for (std::size_t i = 0; i < states.size(); ++i) active_dirty[i] = (dirty[i] || next_dirty[i]) ? 1 : 0;
            const std::size_t t = run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return split_t_junctions(world, states, f, c); }, &active_dirty, &next_dirty);
            for (std::size_t i = 0; i < states.size(); ++i) active_dirty[i] = (dirty[i] || next_dirty[i]) ? 1 : 0;
            const std::size_t h = run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return heal_acute_bends(world, states, f, c); }, &active_dirty, &next_dirty);
            const std::size_t p2 = h > 0 ? run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return prune_dangling(world, states, f, c); }, &next_dirty, &next_dirty) : 0;
            total_snapped += s + w_in;
            total_pruned += p + p2;
            total_butt += b;
            total_split += t;
            total_healed += h;
            if (s + w_in + p + b + t + h + p2 == 0) break;
            dirty = std::move(next_dirty);
        }
        std::vector<char> dedup_dirty(states.size(), 0);
        total_healed += run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return final_dedup_and_merge(world, states, f, c); }, nullptr, &dedup_dirty);
        if (std::any_of(dedup_dirty.begin(), dedup_dirty.end(), [](char c) { return c != 0; }))
            total_pruned += run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return prune_dangling(world, states, f, c); }, &dedup_dirty, nullptr);
        std::vector<char> micron_dirty(states.size(), 0);
        const std::size_t contracted = run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return contract_sub_micron(world, states, f, c); }, nullptr, &micron_dirty);
        if (contracted > 0) {
            total_healed += contracted;
            total_healed += run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return final_dedup_and_merge(world, states, f, c); }, &micron_dirty, &micron_dirty);
            total_pruned += run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return prune_dangling(world, states, f, c); }, &micron_dirty, &micron_dirty);
        }
        std::vector<char> post_dirty(states.size(), 0);
        bool any_post_dirty = false;
        for (std::size_t i = 0; i < states.size(); ++i)
            if (dedup_dirty[i] || micron_dirty[i]) {
                post_dirty[i] = 1;
                any_post_dirty = true;
            }
        if (any_post_dirty) {
            std::vector<char> post_heal_dirty(states.size(), 0);
            const std::size_t post_h = run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return heal_acute_bends(world, states, f, c); }, &post_dirty, &post_heal_dirty);
            if (post_h > 0) {
                total_healed += post_h;
                total_pruned += run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return prune_dangling(world, states, f, c); }, &post_heal_dirty, &post_heal_dirty);
                total_healed += run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return final_dedup_and_merge(world, states, f, c); }, &post_heal_dirty, nullptr);
            }
        }
        std::vector<char> weld_dirty(states.size(), 0);
        const std::size_t w_post = run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return weld_micro_stubs_and_pad_grazes(world, states, f, c); }, nullptr, &weld_dirty);
        if (w_post > 0) {
            total_snapped += w_post;
            total_split += run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return split_t_junctions(world, states, f, c); }, &weld_dirty, &weld_dirty);
            total_healed += run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return heal_acute_bends(world, states, f, c); }, &weld_dirty, &weld_dirty);
            total_healed += run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return final_dedup_and_merge(world, states, f, c); }, &weld_dirty, &weld_dirty);
            total_pruned += run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return prune_dangling(world, states, f, c); }, &weld_dirty, nullptr);
        }
        std::vector<char> end_dirty(states.size(), 0);
        const std::size_t end_c = run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return contract_sub_micron(world, states, f, c); }, nullptr, &end_dirty);
        total_healed += end_c;
        total_healed += run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return final_dedup_and_merge(world, states, f, c); }, end_c > 0 ? &end_dirty : nullptr, &end_dirty);
        if (std::any_of(end_dirty.begin(), end_dirty.end(), [](char c) { return c != 0; }))
            total_pruned += run_guarded([&](const std::vector<char>* f, std::vector<char>* c) { return prune_dangling(world, states, f, c); }, &end_dirty, nullptr);
        if (verbose) {
            if (total_snapped > 0) tell("snapped " + std::to_string(total_snapped) + " track endpoints to via centers");
            if (total_pruned > 0) tell("pruned " + std::to_string(total_pruned) + " dangling stubs and vias");
            if (total_butt > 0) tell("closed " + std::to_string(total_butt) + " off-grid butt joints");
            if (total_split > 0) tell("split " + std::to_string(total_split) + " T-junctions and crossings");
            if (total_healed > 0) tell("healed " + std::to_string(total_healed) + " acute bends and collinear segments");
        }
    };
    const std::size_t before_senses = setup.senses_alone ? world.mark() : 0;
    const std::vector<State> saved_sense_states = setup.senses_alone ? states : std::vector<State>{};
    const std::vector<Lane> base_lanes = setup.senses_alone ? setup.search.lanes : std::vector<Lane>{};
    const std::size_t base_kelvin_pairs = report.kelvin_pairs;
    const std::size_t base_kelvin_coupled = report.kelvin_coupled;
    if (!setup.defer_senses || setup.senses_alone) {
        route_kelvin_sense_pairs(world, setup, states, report);
        if (report.kelvin_coupled > 0) init_active_lanes(setup.search.lanes);
        if (report.kelvin_pairs > 0)
            tell("Kelvin sense pairs coupled " + std::to_string(report.kelvin_coupled) + " of " + std::to_string(report.kelvin_pairs));
    }
    setup.search.lanes.clear();
    if (setup.senses_alone) {
        for (const auto& entry : sensing) route(setup, states[entry.second], true);
        const std::size_t max_retries = static_cast<std::size_t>(senses_alone_retries.value);
        for (std::size_t attempt = 0; attempt < max_retries; ++attempt) {
            std::vector<std::pair<double, std::size_t>> failed_sensing;
            std::vector<std::pair<double, std::size_t>> ok_sensing;
            for (const auto& entry : sensing) {
                if (!states[entry.second].outcome.failure.empty()) failed_sensing.push_back(entry);
                else ok_sensing.push_back(entry);
            }
            if (failed_sensing.empty()) break;
            sensing = std::move(failed_sensing);
            sensing.insert(sensing.end(), ok_sensing.begin(), ok_sensing.end());
            report.kelvin_pairs = base_kelvin_pairs;
            report.kelvin_coupled = base_kelvin_coupled;
            if (attempt == 0) {
                world.rollback(before_senses);
                states = saved_sense_states;
                setup.search.lanes = base_lanes;
                if (attempt + 1 < max_retries) route_kelvin_sense_pairs(world, setup, states, report);
                init_active_lanes(setup.search.lanes);
            } else if (attempt + 1 < max_retries) {
                world.rollback(before_stubs);
                states = states_before_stubs;
                report.stubs = 0;
                report.inward = 0;
                report.drilled_stubs = 0;
                report.guarded = 0;
                std::vector<Lane> unowned_lanes;
                for (const Lane& lane : base_lanes)
                    if (lane.stub < board.fixed.size()) unowned_lanes.push_back(lane);
                init_active_lanes(unowned_lanes);
            } else {
                world.rollback(before_stubs);
                states = states_before_stubs;
                report.stubs = 0;
                report.inward = 0;
                report.drilled_stubs = 0;
                report.guarded = 0;
                init_active_lanes({});
            }
            setup.search.lanes.clear();
            for (const auto& entry : sensing) route(setup, states[entry.second], true);
        }
        run_cleanup(false);
        std::set<std::size_t> emitted;
        for (const auto& entry : sensing) {
            const State& state = states[entry.second];
            report.nets.push_back(state.outcome);
            report.links += state.outcome.links;
            report.joined += state.outcome.joined;
            for (std::size_t terminal = 0; terminal < state.taps.size(); ++terminal) {
                if (state.taps[terminal].empty() || terminal >= (state.job.plane ? state.drops.size() : state.sensed.size())) continue;
                const std::vector<std::size_t>& laid = state.job.plane ? state.drops[terminal] : state.sensed[terminal];
                if (laid.empty()) continue;
                for (const std::size_t id : laid)
                    if (world.present(id) && emitted.insert(id).second) report.sensed.push_back(id);
                if (terminal < state.stubs.size())
                    for (const std::size_t id : state.stubs[terminal])
                        if (world.present(id) && emitted.insert(id).second) report.sensed.push_back(id);
            }
        }
        return report;
    }
    if (!setup.defer_senses)
        for (const auto& [away, index] : sensing) route(setup, states[index], true);
    part("sense tracks");
    stage("setup, stubs, pairs, global plan and sense tracks", joined_now());
    }
    if (stated.stop_after == RouteStage::senses) {
        if (!stated.checkpoint_out.empty()) save_stage_checkpoint(RouteStage::senses);
        return finish_report(false);
    }
    if (start_stage < RouteStage::first_pass) {
    const auto is_locked_power = [&](const State& st) {
        if (st.coupled || st.job.plane || board.references.count(st.job.net) != 0) return false;
        if (board.nets[static_cast<std::size_t>(st.job.net)].layers.empty()) return false;
        return std::any_of(st.amps.begin(), st.amps.end(), [](double a) { return a > 0.0; });
    };
    std::vector<std::size_t> locked_power_order;
    std::vector<std::size_t> rest_order;
    for (std::size_t index = 0; index < states.size(); ++index) {
        if (is_locked_power(states[index])) locked_power_order.push_back(index);
        else rest_order.push_back(index);
    }
    std::size_t first_done = 0;
    for (const std::size_t index : locked_power_order) {
        if (stopped()) return report;
        route(setup, states[index], false);
        ++first_done;
        if (states[index].outcome.joined < states[index].outcome.links)
            tell("first pass open " + board.nets[static_cast<std::size_t>(states[index].job.net)].name + ": " + std::to_string(states[index].outcome.joined) + " of " + std::to_string(states[index].outcome.links) +
                 " (" + states[index].outcome.failure + ")");
        if (first_done % static_cast<std::size_t>(constants::progress_stride.value) == 0 || first_done == states.size())
            tell("first pass " + std::to_string(first_done) + " of " + std::to_string(states.size()) + " nets, joined " + std::to_string(joined_now()) + " of " + std::to_string(links_now()) +
                 ", lattice points " + std::to_string(report.opened));
    }
    for (std::size_t index = 0; index < states.size(); ++index) {
        if (stopped()) return report;
        State& st = states[index];
        if (!st.job.plane || board.references.count(st.job.net) != 0) continue;
        const NetClass& entry = board.rules.classes[board.nets[static_cast<std::size_t>(st.job.net)].net_class];
        const Nm drill = board.rules.vias[entry.via].drill;
        const bool has_multi_via = std::any_of(st.amps.begin(), st.amps.end(), [&](double a) { return vias_for(a, drill) >= 2; });
        if (!has_multi_via) continue;
        route(setup, st, false, true);
        st.outcome.failure.clear();
        st.outcome.spent = false;
        st.wall_items.clear();
    }
    for (std::size_t index = 0; index < states.size(); ++index) {
        if (stopped()) return report;
        State& st = states[index];
        if (!st.job.plane || st.coupled || board.references.count(st.job.net) == 0) continue;
        st.outcome.links = st.job.terminals.size();
        if (st.done.empty()) {
            st.done.assign(st.job.terminals.size(), 0);
            st.drops.assign(st.job.terminals.size(), {});
            st.leans.assign(st.job.terminals.size(), 0);
        }
        const Net& net_entry = board.nets[static_cast<std::size_t>(st.job.net)];
        const NetClass& entry = board.rules.classes[net_entry.net_class];
        const Nm drill = board.rules.vias[entry.via].drill;
        const Nm dam = static_cast<Nm>(constants::mask_dam_gap.value);
        const Nm vip_std = static_cast<Nm>(constants::vip_edge_inset.value);
        const Nm large_span = static_cast<Nm>(constants::large_pad_vip_span.value);
        const Nm large_inset = static_cast<Nm>(constants::large_pad_vip_inset.value);
        const std::size_t total_stated = total_stated_pads_on_net(board, st.job.net);
        for (std::size_t t = 0; t < st.job.terminals.size(); ++t) {
            if (st.done[t] || (!st.taps.empty() && !st.taps[t].empty())) continue;
            const double amps = t < st.amps.size() ? st.amps[t] : 0.0;
            if (vias_for(amps, drill) > 1) continue;
            if (net_entry.bulk && amps >= constants::power_redundant_via_amps.value) continue;
            std::vector<std::size_t> sources = st.job.terminals[t].items;
            if (t < st.stubs.size()) sources.insert(sources.end(), st.stubs[t].begin(), st.stubs[t].end());
            std::vector<Point> cand_pts;
            bool large_pad = false;
            if (board.rules.pad_vias) {
                for (const std::size_t pid : st.job.terminals[t].items) {
                    const Item& pad = world.item(pid);
                    if (pad.kind == ItemKind::pad && pad.first == pad.last) {
                        const Box pb = pad.shape.bound();
                        if (pb.x1 - pb.x0 >= large_span && pb.y1 - pb.y0 >= large_span) large_pad = true;
                    }
                    const Point c = centre_of(pad);
                    if (std::find(cand_pts.begin(), cand_pts.end(), c) == cand_pts.end()) cand_pts.push_back(c);
                }
            }
            if (t < st.stubs.size()) {
                for (const std::size_t sid : st.stubs[t]) {
                    const Item& s = world.item(sid);
                    if (s.kind != ItemKind::track || s.shape.count < 2) continue;
                    for (const Point pt : {s.shape.core[1], s.shape.core[0]})
                        if (std::find(cand_pts.begin(), cand_pts.end(), pt) == cand_pts.end()) cand_pts.push_back(pt);
                }
            }
            if (cand_pts.empty()) continue;
            std::vector<Nm> vip_tiers;
            if (large_pad && large_inset > vip_std) vip_tiers.push_back(large_inset);
            vip_tiers.push_back(vip_std);
            vip_tiers.push_back(Nm{0});
            bool dropped = false;
            for (const Nm vip_inset : vip_tiers) {
                for (const Point spot : cand_pts) {
                    const Item cand = via(board, st.job.net, spot);
                    if (!within(cand.shape, board.outline, board.rules.edge_clearance)) continue;
                    if (!std::any_of(sources.begin(), sources.end(), [&](std::size_t sid) {
                            const Item& src = world.item(sid);
                            return src.first <= cand.last && cand.first <= src.last && touching(cand.shape, src.shape);
                        }))
                        continue;
                    bool lands = false;
                    for (std::size_t layer = cand.first; layer <= cand.last; ++layer) {
                        const Layer& on = board.rules.layers[layer];
                        if (on.kind == LayerKind::plane && on.carries(st.job.net) &&
                            on.holds(st.job.net, spot, cand.shape.radius + entry.clearance, world.plane(layer)) &&
                            world.lands_on_main_plane(layer, cand)) {
                            lands = true;
                            break;
                        }
                    }
                    if (!lands || has_same_via(world, cand)) continue;
                    bool same_drill = false;
                    world.each_meeting(cand, [&](std::size_t mid) {
                        if (world.item(mid).drill > 0 && world.item(mid).shape.core[0] == spot) {
                            same_drill = true;
                            return false;
                        }
                        return true;
                    });
                    if (same_drill || world.conflict(cand) || !world.pierces_safely(cand) || !world.pours_admit(cand) ||
                        !world.has_pad_mask_dam(cand, dam, vip_inset) || !via_vip_inset_ok(world, cand))
                        continue;
                    const std::size_t mark = world.mark();
                    std::vector<std::size_t> added;
                    Refusal refusal;
                    if (!commit(world, Path{{cand}, 0.0, 1, 0}, added, refusal) || added.empty()) {
                        world.rollback(mark);
                        continue;
                    }
                    std::vector<std::size_t> check_seeds = sources;
                    check_seeds.insert(check_seeds.end(), added.begin(), added.end());
                    if (!load_of(world, added, BranchCluster::growing, amps).sound ||
                        !world.pour_holds(st.job.net) ||
                        !plane_cluster_sound(world, st.job.net, check_seeds, total_stated)) {
                        world.rollback(mark);
                        continue;
                    }
                    st.done[t] = 1;
                    ++st.outcome.joined;
                    ++st.outcome.vias;
                    st.items.insert(st.items.end(), added.begin(), added.end());
                    st.drops[t] = added;
                    refresh_lanes_for(index);
                    dropped = true;
                    break;
                }
                if (dropped) break;
            }
        }
    }
    for (const std::size_t index : rest_order) {
        if (stopped()) return report;
        route(setup, states[index], false);
        ++first_done;
        if (states[index].outcome.joined < states[index].outcome.links)
            tell("first pass open " + board.nets[static_cast<std::size_t>(states[index].job.net)].name + ": " + std::to_string(states[index].outcome.joined) + " of " + std::to_string(states[index].outcome.links) +
                 " (" + states[index].outcome.failure + ")");
        if (first_done % static_cast<std::size_t>(constants::progress_stride.value) == 0 || first_done == states.size())
            tell("first pass " + std::to_string(first_done) + " of " + std::to_string(states.size()) + " nets, joined " + std::to_string(joined_now()) + " of " + std::to_string(links_now()) +
                 ", lattice points " + std::to_string(report.opened));
    }
    report.first_joined = joined_now();
    stage("first pass", joined_now());
    }
    if (stated.stop_after == RouteStage::first_pass) {
        if (!stated.checkpoint_out.empty()) save_stage_checkpoint(RouteStage::first_pass);
        return finish_report(false);
    }
    std::map<int, std::size_t> index_of;
    for (std::size_t index = 0; index < states.size(); ++index) index_of[states[index].job.net] = index;
    RunSetup talks = setup;
    talks.negotiate = true;
    talks.search.tolls = &tolls;
    talks.search.history = &congestion;
    const auto name_of = [&](std::size_t index) { return board.nets[static_cast<std::size_t>(states[index].job.net)].name; };
    const auto open_of = [&](const State& state) { return !state.coupled && state.outcome.joined < state.outcome.links; };
    struct Spent {
        double seconds = 0;
        std::size_t opened = 0;
    };
    std::map<std::string, Spent> spent;
    std::map<std::string, std::size_t> lifts;
    const auto timed = [&](const std::string& step, const auto& work) {
        const auto started = std::chrono::steady_clock::now();
        const std::size_t opened = report.opened;
        work();
        spent[step].seconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
        spent[step].opened += report.opened - opened;
    };
    const auto spent_text = [&](const std::string& net) {
        std::ostringstream text;
        text << std::fixed << std::setprecision(1) << "  steps for " << net << ":";
        for (const auto& [step, used] : spent) text << " " << step << " " << used.seconds << " s, " << static_cast<double>(used.opened) / constants::points_per_million.value << " M points;";
        for (const auto& [kind, count] : lifts) text << " " << kind << " " << count << ";";
        spent.clear();
        lifts.clear();
        return text.str();
    };
    const auto faults_now = [&]() -> std::pair<std::size_t, std::size_t> {
        CheckReport judged;
        timed("checking faults", [&] { judged = verify(board, world.routed()); });
        const std::size_t hard = judged.shorts.size() + judged.clearances.size() + judged.holes.size() + judged.edges.size() + judged.keepouts.size() + judged.strays.size() + judged.splits.size() +
                                 judged.taps.size() + judged.pours.size() + (judged.capped ? 0 : judged.padded.size());
        return {hard, hard + judged.starved.size()};
    };
    std::optional<std::pair<std::size_t, std::size_t>> known_faults;
    const auto faults_at_start = [&]() -> std::pair<std::size_t, std::size_t> {
        if (!known_faults) return faults_now();
        if (verifying_faults()) {
            const std::pair<std::size_t, std::size_t> counted = faults_now();
            if (counted != *known_faults)
                throw RouteError("route: the check finds " + std::to_string(counted.second) + " faults on a board whose copper is the one it found " + std::to_string(known_faults->second) + " on");
        }
        return *known_faults;
    };
    if (start_stage < RouteStage::negotiate) {
    struct Moved {
        std::size_t when = 0;
        Box box{};
    };
    std::vector<Moved> moved_log;
    std::map<std::size_t, Moved> settled_fail;
    std::size_t clock = 0;
    const auto bound_items = [&](const std::vector<std::size_t>& ids, std::optional<Box>& box) {
        for (const std::size_t id : ids) {
            const Box one = world.item(id).shape.bound();
            box = box ? layout::united(*box, one) : one;
        }
    };
    const auto changed_within = [&](const Moved& since) {
        return std::any_of(moved_log.begin(), moved_log.end(), [&](const Moved& entry) { return entry.when > since.when && layout::overlaps(entry.box, since.box); });
    };
    const auto own_width = [&](const State& state, std::size_t pin) {
        const NetClass& entry = board.rules.classes[board.nets[static_cast<std::size_t>(state.job.net)].net_class];
        double amps = 0;
        if (state.job.plane) amps = pin < state.amps.size() ? state.amps[pin] : 0;
        else
            for (const Terminal& terminal : state.job.terminals)
                for (const std::size_t id : terminal.items) {
                    const auto stated = board.pin_current.find(board.fixed[id].owner);
                    if (stated != board.pin_current.end()) amps = std::max(amps, std::abs(stated->second));
                }
        const Nm skin = board.rules.layers.front().copper;
        return std::max(entry.track, amps > 0 && skin > 0 ? width_for(amps, skin, false) : 0);
    };
    const auto firm_by_rule = [&](std::size_t mover, Nm width, const std::vector<std::size_t>& requeues, std::size_t requeue_cap, bool relax_width) {
        std::vector<std::size_t> out;
        for (std::size_t index = 0; index < states.size(); ++index) {
            if (index == mover) continue;
            const State& other = states[index];
            if (other.coupled || requeues[index] >= requeue_cap) {
                out.insert(out.end(), other.items.begin(), other.items.end());
                continue;
            }
            if (other.job.plane) {
                const NetClass& entry = board.rules.classes[board.nets[static_cast<std::size_t>(other.job.net)].net_class];
                for (std::size_t terminal = 0; terminal < other.drops.size(); ++terminal)
                    if (other.done[terminal] && terminal < other.amps.size() && vias_for(other.amps[terminal], board.rules.vias[entry.via].drill) > 1)
                        out.insert(out.end(), other.drops[terminal].begin(), other.drops[terminal].end());
                continue;
            }
            for (const State::Laid& laid : other.paths)
                if (laid.coupled || ((!relax_width || other.resumed) && std::any_of(laid.items.begin(), laid.items.end(), [&](std::size_t id) {
                        return world.present(id) && world.item(id).kind == ItemKind::track && 2 * world.item(id).shape.radius > width;
                    })))
                    out.insert(out.end(), laid.items.begin(), laid.items.end());
        }
        return out;
    };
    const std::size_t max_requeue = static_cast<std::size_t>(constants::rip_requeues.value);
    const std::size_t end_requeue = static_cast<std::size_t>(constants::endgame_requeues.value);
    const auto run_queue = [&](std::size_t round, std::size_t rip_cap, std::size_t requeue_cap, bool use_settled, bool relax_width, std::deque<std::size_t>& queue, std::vector<char>& queued, std::vector<std::size_t>& requeues, std::size_t& pass_ripped) -> bool {
        while (!queue.empty()) {
            if (stopped()) return false;
            const std::size_t failed = queue.front();
            queue.pop_front();
            queued[failed] = 0;
            if (!open_of(states[failed])) continue;
            if (use_settled) {
                const auto settled = settled_fail.find(failed);
                if (settled != settled_fail.end() && !changed_within(settled->second)) {
                    const std::string skipped = "; not negotiated again, as nothing has been laid or lifted where its searches went since its last negotiation";
                    if (states[failed].tried.find(skipped) == std::string::npos) states[failed].tried += skipped;
                    continue;
                }
            }
            tell("round " + std::to_string(round + 1) + " open net " + name_of(failed) + ", joined " + std::to_string(joined_now()) + ", lattice points " + std::to_string(report.opened));
            spent.clear();
            lifts.clear();
            std::optional<Box> area;
            for (const Terminal& terminal : states[failed].job.terminals) bound_items(terminal.items, area);
            bound_items(states[failed].items, area);
            const std::size_t failed_before = states[failed].outcome.joined;
            std::vector<std::size_t> firm;
            std::set<std::size_t> given_up;
            bool leaning = false;
            std::string tried;
            bool firm_cache_dirty = true;
            Nm cached_width = -1;
            std::vector<std::size_t> cached_base_firm;
            bool world_changed_since_route = true;
            const std::size_t rip_chain_limit = static_cast<std::size_t>(constants::rip_chain.value);
            std::size_t open_term_count = 0;
            if (states[failed].job.plane) {
                for (std::size_t t = 0; t < states[failed].done.size(); ++t)
                    if (!states[failed].done[t] && (states[failed].taps.empty() || states[failed].taps[t].empty())) ++open_term_count;
            }
            const std::size_t max_total_attempts = states[failed].job.plane
                ? rip_chain_limit * std::max<std::size_t>(1, std::min(open_term_count, static_cast<std::size_t>(plane_rip_max_terms.value)))
                : rip_chain_limit;
            std::map<std::size_t, std::size_t> term_attempts;
            std::optional<std::size_t> prev_plane_pin;
            for (std::size_t attempt = 0; attempt < max_total_attempts && open_of(states[failed]); ++attempt) {
                if (stopped()) return false;
                State& open = states[failed];
                RunSetup held = talks;
                if (!open.job.plane && open.job.span > long_net_budget_span.value) {
                    std::size_t sig_layers = 0;
                    for (std::size_t l = 0; l < board.rules.layers.size(); ++l)
                        if (board.rules.layers[l].kind == LayerKind::signal && board.routable(open.job.net, l)) ++sig_layers;
                    if (sig_layers >= static_cast<std::size_t>(long_net_signal_layers.value))
                        held.search.budget = static_cast<std::size_t>(std::llround(static_cast<double>(held.search.budget) * long_net_budget_scale.value));
                }
                std::size_t first_open = open.job.terminals.size();
                for (std::size_t terminal = 0; terminal < open.done.size() && first_open == open.job.terminals.size(); ++terminal)
                    if (!open.done[terminal] && given_up.count(terminal) == 0 && (!open.job.plane || open.taps.empty() || open.taps[terminal].empty())) first_open = terminal;
                const Nm cur_width = own_width(open, first_open);
                if (firm_cache_dirty || cur_width != cached_width) {
                    cached_base_firm = firm_by_rule(failed, cur_width, requeues, requeue_cap, relax_width);
                    std::sort(cached_base_firm.begin(), cached_base_firm.end());
                    cached_base_firm.erase(std::unique(cached_base_firm.begin(), cached_base_firm.end()), cached_base_firm.end());
                    cached_width = cur_width;
                    firm_cache_dirty = false;
                }
                held.search.firm = cached_base_firm;
                if (!firm.empty()) {
                    held.search.firm.insert(held.search.firm.end(), firm.begin(), firm.end());
                    std::sort(held.search.firm.begin(), held.search.firm.end());
                    held.search.firm.erase(std::unique(held.search.firm.begin(), held.search.firm.end()), held.search.firm.end());
                }
                const auto searched = std::chrono::steady_clock::now();
                const std::size_t searched_opened = report.opened;
                if (!open.job.plane || world_changed_since_route) {
                    route(held, open, false);
                    world_changed_since_route = false;
                }
                if (!open_of(open)) {
                    spent["searches through copper"].seconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - searched).count();
                    spent["searches through copper"].opened += report.opened - searched_opened;
                    break;
                }
                std::vector<std::size_t> crossing;
                std::vector<std::size_t> in_way = open.wall_items;
                bound_items(in_way, area);
                std::optional<Path> way = open.through;
                std::size_t way_terminal = open.through_terminal, pin = open.job.terminals.size();
                in_way.erase(std::remove_if(in_way.begin(), in_way.end(), [&](std::size_t id) { return std::binary_search(held.search.firm.begin(), held.search.firm.end(), id); }), in_way.end());
                const auto take = [&](int net) {
                    const auto found = index_of.find(net);
                    if (found == index_of.end() || found->second == failed || states[found->second].coupled ||
                        std::find(crossing.begin(), crossing.end(), found->second) != crossing.end() ||
                        std::none_of(in_way.begin(), in_way.end(), [&](std::size_t id) {
                            return world.present(id) && world.item(id).net == net && !std::binary_search(held.search.firm.begin(), held.search.firm.end(), id);
                        }))
                        return;
                    crossing.push_back(found->second);
                };
                std::size_t plane_attempt = 0;
                if (open.job.plane) {
                    for (std::size_t terminal = 0; terminal < open.done.size() && pin == open.job.terminals.size(); ++terminal)
                        if (!open.done[terminal] && given_up.count(terminal) == 0 && (open.taps.empty() || open.taps[terminal].empty())) pin = terminal;
                    if (pin == open.job.terminals.size()) break;
                    if (term_attempts[pin] >= rip_chain_limit) {
                        given_up.insert(pin);
                        continue;
                    }
                    if (prev_plane_pin && *prev_plane_pin != pin) firm.clear();
                    prev_plane_pin = pin;
                    plane_attempt = term_attempts[pin]++;
                    if (lanes_dirty) rebuild_active_lanes();
                    held.search.lanes = active_lanes;
                    const bool can_reuse_soft = open.through.has_value() && open.through_terminal == pin && !open.wall_items.empty() &&
                                                std::none_of(open.wall_items.begin(), open.wall_items.end(), [&](std::size_t id) {
                                                    return !world.present(id) || std::binary_search(held.search.firm.begin(), held.search.firm.end(), id);
                                                });
                    if (can_reuse_soft) {
                        way = open.through;
                        way_terminal = pin;
                        in_way.clear();
                        for (const std::size_t id : open.wall_items)
                            if (world.present(id) && world.item(id).net != open.job.net) {
                                in_way.push_back(id);
                                take(world.item(id).net);
                            }
                    } else {
                        const std::vector<std::size_t> hard_walls = open.wall_items;
                        std::vector<std::size_t> from = with_stubs(open, pin);
                        from.insert(from.end(), open.drops[pin].begin(), open.drops[pin].end());
                        SearchSetup soft = held.search;
                        if (pin < open.amps.size() && open.amps[pin] > 0) {
                            soft.amps = open.amps[pin];
                            const std::size_t layer = world.item(open.job.terminals[pin].items.front()).first;
                            const NetClass& entry = board.rules.classes[board.nets[static_cast<std::size_t>(open.job.net)].net_class];
                            const Nm here = width_for(soft.amps, board.rules.layers[layer].copper, layer > 0 && layer + 1 < board.rules.layers.size());
                            for (std::size_t other = 0; other < board.rules.layers.size(); ++other)
                                if (other != layer && board.routable(open.job.net, other) &&
                                    width_for(soft.amps, board.rules.layers[other].copper, other > 0 && other + 1 < board.rules.layers.size()) > std::max(here, entry.track))
                                    soft.surface = true;
                        }
                        soft.soft_from = fixed;
                        SearchResult through = find_plane_drop(world, soft, open.job.net, from);
                        report.opened += through.opened;
                        leaning = false;
                        std::vector<std::size_t> tree;
                        if (!through.path) {
                            const NetClass& entry = board.rules.classes[board.nets[static_cast<std::size_t>(open.job.net)].net_class];
                            const Nm outer_skin = board.rules.layers.front().copper;
                            const auto heavy_drop = [&](double amps) {
                                return amps > 0 && (vias_for(amps, board.rules.vias[entry.via].drill) > 1 || (outer_skin > 0 && width_for(amps, outer_skin, false) > entry.track));
                            };
                            const bool light_pin = pin >= open.amps.size() || !heavy_drop(open.amps[pin]);
                            for (std::size_t other = 0; other < open.done.size(); ++other)
                                if (other != pin && open.done[other] && (open.taps.empty() || open.taps[other].empty())) {
                                    if (light_pin && other < open.amps.size() && heavy_drop(open.amps[other])) continue;
                                    const std::vector<std::size_t> reached = with_stubs(open, other);
                                    tree.insert(tree.end(), reached.begin(), reached.end());
                                    tree.insert(tree.end(), open.drops[other].begin(), open.drops[other].end());
                                }
                            if (!light_pin || tree.empty()) tree.insert(tree.end(), open.job.planted.begin(), open.job.planted.end());
                            {
                                std::unordered_set<std::size_t> existing(tree.begin(), tree.end());
                                if (!tree.empty()) {
                                    for (const std::size_t cid : copper_from(world, open.job.net, tree)) existing.insert(cid);
                                }
                                for (const std::size_t vid : standalone_plane_vias(world, open.job.net, existing)) {
                                    tree.push_back(vid);
                                    existing.insert(vid);
                                }
                            }
                            if (!tree.empty()) {
                                SearchResult lean = find_path(world, soft, open.job.net, from, tree);
                                report.opened += lean.opened;
                                if (lean.path) {
                                    through = std::move(lean);
                                    leaning = true;
                                }
                            }
                        }
                        in_way.clear();
                        way.reset();
                        if (through.path) {
                            way = through.path;
                            way_terminal = pin;
                            open.through = through.path;
                            open.through_terminal = pin;
                            open.wall_items.clear();
                            for (const std::size_t id : through.crossed)
                                if (world.present(id) && world.item(id).net != open.job.net) {
                                    open.wall_items.push_back(id);
                                    in_way.push_back(id);
                                    take(world.item(id).net);
                                }
                        } else {
                            open.through.reset();
                            std::map<int, double> nearest;
                            note_walls(world, through.blockers, fixed, open.job.net, open.job.terminals[pin].centre, nearest, in_way);
                            note_walls(world, hard_walls, fixed, open.job.net, open.job.terminals[pin].centre, nearest, in_way);
                            in_way.erase(std::remove_if(in_way.begin(), in_way.end(), [&](std::size_t id) { return std::binary_search(held.search.firm.begin(), held.search.firm.end(), id); }), in_way.end());
                            if (nearest.empty()) {
                                const SearchResult blocked = find_plane_drop(world, held.search, open.job.net, from);
                                report.opened += blocked.opened;
                                note_walls(world, blocked.blockers, fixed, open.job.net, open.job.terminals[pin].centre, nearest, in_way);
                                if (nearest.empty() && !tree.empty()) {
                                    const SearchResult blocked_lean = find_path(world, held.search, open.job.net, from, tree);
                                    report.opened += blocked_lean.opened;
                                    note_walls(world, blocked_lean.blockers, fixed, open.job.net, open.job.terminals[pin].centre, nearest, in_way);
                                }
                            }
                            std::vector<std::pair<double, int>> ranked;
                            for (const auto& [net, away] : nearest) ranked.emplace_back(away, net);
                            std::sort(ranked.begin(), ranked.end());
                            for (std::size_t slot = 0; slot < ranked.size() && crossing.size() < static_cast<std::size_t>(constants::rip_nets.value); ++slot) take(ranked[slot].second);
                        }
                    }
                } else {
                    const std::size_t wanted = open.crossing > 0 ? open.crossing : static_cast<std::size_t>(constants::rip_nets.value);
                    std::set<int> in_way_nets;
                    for (const std::size_t id : in_way)
                        if (world.present(id) && world.item(id).net != open.job.net) in_way_nets.insert(world.item(id).net);
                    for (std::size_t slot = 0; slot < open.walls.size() && crossing.size() < wanted; ++slot)
                        if (in_way_nets.count(open.walls[slot]) != 0) take(open.walls[slot]);
                    for (const std::size_t id : in_way) {
                        if (crossing.size() >= wanted) break;
                        if (world.present(id) && world.item(id).net != open.job.net) take(world.item(id).net);
                    }
                    for (std::size_t slot = 0; slot < open.walls.size() && crossing.size() < wanted; ++slot)
                        take(open.walls[slot]);
                }
                const auto give_up = [&](const std::string& why) {
                    if (!open.job.plane) {
                        tried += why;
                        return false;
                    }
                    const std::size_t mark_bare = world.mark();
                    for (std::size_t id = board.fixed.size(); id < world.size(); ++id)
                        if (world.present(id)) world.remove(id);
                    const SearchResult bare = find_plane_drop(world, held.search, open.job.net, with_stubs(open, pin));
                    report.opened += bare.opened;
                    world.rollback(mark_bare);
                    tried += "; " + world.item(open.job.terminals[pin].items.front()).owner + (bare.path ? why : bare.exhausted ? " spends its search budget looking for a via to its plane even on the board without routed copper" : " finds no place for a via to its plane even on the board without routed copper");
                    given_up.insert(pin);
                    return true;
                };
                spent["searches through copper"].seconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - searched).count();
                spent["searches through copper"].opened += report.opened - searched_opened;
                if (crossing.empty()) {
                    if (give_up("; no way is left through copper that can move")) continue;
                    break;
                }
                if (crossing.size() > rip_cap) {
                    if (give_up("; its way would move more than " + std::to_string(rip_cap) + " nets")) continue;
                    break;
                }
                const auto relaid = std::chrono::steady_clock::now();
                const std::size_t relaid_opened = report.opened;
                const std::size_t step = world.mark();
                const State open_before = open;
                std::vector<State> moved_before;
                for (const std::size_t other : crossing) moved_before.push_back(states[other]);
                const float hist_cap = static_cast<float>(constants::congestion_cap.value);
                const float rip_bump = static_cast<float>(constants::congestion_bump.value * (1.0 + static_cast<double>(round) * constants::congestion_round_gain.value));
                for (const std::size_t id : in_way)
                    if (world.present(id)) congestion.bump_item(world.item(id), rip_bump, hist_cap);
                for (const std::size_t other : crossing) {
                    Nm widest = board.rules.least_track;
                    for (const std::size_t id : in_way)
                        if (world.present(id) && world.item(id).net == states[other].job.net && world.item(id).kind == ItemKind::track) widest = std::max(widest, 2 * world.item(id).shape.radius);
                    if (states[other].job.plane)
                        for (const auto& [kind, count] : lift_drops(world, states[other], in_way)) lifts[kind] += count;
                    else ++lifts[lift_paths(world, states[other], in_way)];
                    refresh_lanes_for(other);
                    tolls[static_cast<std::size_t>(states[other].job.net)] +=
                        constants::rip_toll.value * static_cast<double>(round + 1) * static_cast<double>(widest) / static_cast<double>(std::max<Nm>(1, board.rules.least_track));
                }
                if (way && (!open.job.plane || !open.done[way_terminal])) {
                    const std::size_t way_mark = world.mark();
                    std::vector<std::size_t> added;
                    Refusal refusal;
                    if (commit(world, *way, added, refusal)) {
                        const double way_floor = open.job.plane ? 0.0 : balance_of(board, open.job).load_floor;
                        bool way_ok = true;
                        if (open.job.plane) {
                            const std::size_t total_stated = total_stated_pads_on_net(board, open.job.net);
                            const std::vector<std::size_t> way_seeds = with_stubs(open, way_terminal);
                            double extra_len = 0.0;
                            std::size_t extra_vias = 0;
                            way_ok = load_of(world, added, BranchCluster::growing, way_floor).sound;
                            if (way_ok && (!plane_cluster_sound(world, open.job.net, way_seeds, total_stated) || !world.pour_holds(open.job.net))) {
                                const PlaneClusterStatus st = plane_cluster_status(world, open.job.net, way_seeds);
                                const std::size_t extra_tries = (st.needed() > st.plane_vias ? st.needed() - st.plane_vias : std::size_t{0}) + 1;
                                SearchSetup extra_s = held.search;
                                extra_s.lanes = active_lanes;
                                const double pin_amps = way_terminal < open.amps.size() ? open.amps[way_terminal] : 0.0;
                                extra_s.amps = std::max(pin_amps, st.carried());
                                const std::size_t pad_layer = world.item(open.job.terminals[way_terminal].items.front()).first;
                                const NetClass& nc = board.rules.classes[board.nets[static_cast<std::size_t>(open.job.net)].net_class];
                                if (extra_s.amps > 0.0) {
                                    const Nm here = width_for(extra_s.amps, board.rules.layers[pad_layer].copper, pad_layer > 0 && pad_layer + 1 < board.rules.layers.size());
                                    for (std::size_t other = 0; other < board.rules.layers.size(); ++other)
                                        if (other != pad_layer && board.routable(open.job.net, other) &&
                                            width_for(extra_s.amps, board.rules.layers[other].copper, other > 0 && other + 1 < board.rules.layers.size()) > std::max(here, nc.track))
                                            extra_s.surface = true;
                                }
                                for (const std::size_t id : added)
                                    if (world.item(id).kind == ItemKind::via) extra_s.spurned.push_back(world.item(id).shape.core[0]);
                                for (std::size_t t = 0; t < extra_tries && (!plane_cluster_sound(world, open.job.net, way_seeds, total_stated) || !world.pour_holds(open.job.net)); ++t) {
                                    const std::vector<std::size_t> comp = copper_from(world, open.job.net, way_seeds);
                                    double bus_len = 0.0;
                                    if (try_compact_busbar_around(world, open.job.net, extra_s, extra_s.amps,
                                                                  open.job.terminals[way_terminal].centre, comp, pad_layer, Nm{1}, added, bus_len, extra_s.spurned)) {
                                        extra_len += bus_len;
                                        ++extra_vias;
                                        continue;
                                    }
                                    SearchResult extra_found;
                                    std::vector<std::size_t> extra_added;
                                    if (!lay_loaded(world, extra_s, open.job.net, comp, {}, true, false, extra_added, extra_found, report.opened)) {
                                        if (!extra_s.narrowest) {
                                            extra_s.narrowest = true;
                                            if (!lay_loaded(world, extra_s, open.job.net, comp, {}, true, false, extra_added, extra_found, report.opened)) break;
                                        } else {
                                            break;
                                        }
                                    }
                                    for (const std::size_t id : extra_added)
                                        if (world.item(id).kind == ItemKind::via) {
                                            extra_s.spurned.push_back(world.item(id).shape.core[0]);
                                            ++extra_vias;
                                        }
                                    added.insert(added.end(), extra_added.begin(), extra_added.end());
                                    extra_len += extra_found.path->length;
                                }
                            }
                            way_ok = way_ok && load_of(world, added, BranchCluster::growing, way_floor).sound &&
                                     plane_cluster_sound(world, open.job.net, way_seeds, total_stated) &&
                                     world.pour_holds(open.job.net);
                            if (way_ok) {
                                open.outcome.length += extra_len;
                                open.outcome.vias += extra_vias;
                            }
                        } else {
                            way_ok = load_of(world, added, BranchCluster::growing, way_floor).sound;
                        }
                        if (!way_ok) {
                            world.rollback(way_mark);
                        } else {
                            open.items.insert(open.items.end(), added.begin(), added.end());
                            if (open.job.plane) {
                                open.done[way_terminal] = 1;
                                open.drops[way_terminal] = added;
                                open.leans[way_terminal] = leaning ? 1 : 0;
                                ++open.outcome.joined;
                            } else {
                                open.paths.push_back({added, way->length, way->vias});
                            }
                        }
                    }
                }
                route(held, open, false);
                const bool landed = open.job.plane ? open.done[pin] != 0 : open.outcome.joined > open_before.outcome.joined;
                std::string names;
                for (const std::size_t other : crossing) names += " " + name_of(other);
                if (!landed) {
                    world.rollback(step);
                    open = open_before;
                    for (std::size_t slot = 0; slot < crossing.size(); ++slot) states[crossing[slot]] = moved_before[slot];
                    lanes_dirty = true;
                    spent["moved nets and the open net laid again"].seconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - relaid).count();
                    spent["moved nets and the open net laid again"].opened += report.opened - relaid_opened;
                    const std::size_t cur_attempt = open.job.plane ? plane_attempt : attempt;
                    const std::size_t cur_limit = open.job.plane ? rip_chain_limit : max_total_attempts;
                    if (!in_way.empty() && cur_attempt + 1 < cur_limit) {
                        const float wall_bump = static_cast<float>(constants::congestion_wall_bump.value);
                        for (const std::size_t id : in_way)
                            if (world.present(id)) congestion.bump_item(world.item(id), wall_bump, hist_cap);
                        tried += "; moving" + names + " did not join it";
                        firm.insert(firm.end(), in_way.begin(), in_way.end());
                        continue;
                    }
                    if (give_up("; moving" + names + " did not join it")) continue;
                    break;
                }
                tolls[static_cast<std::size_t>(open.job.net)] += constants::rip_toll.value;
                pass_ripped += crossing.size();
                firm_cache_dirty = true;
                world_changed_since_route = true;
                open.through.reset();
                {
                    std::optional<Box> box;
                    bound_items(open.items, box);
                    bound_items(open_before.items, box);
                    for (std::size_t slot = 0; slot < crossing.size(); ++slot) bound_items(moved_before[slot].items, box);
                    if (box) moved_log.push_back({++clock, *box});
                }
                for (std::size_t slot = 0; slot < crossing.size(); ++slot) {
                    const std::size_t other = crossing[slot];
                    route(talks, states[other], false);
                    std::optional<Box> box;
                    bound_items(states[other].items, box);
                    if (box) moved_log.push_back({++clock, *box});
                    if (open_of(states[other])) {
                        ++requeues[other];
                        if (!queued[other] && requeues[other] <= requeue_cap) {
                            queued[other] = 1;
                            queue.push_back(other);
                        }
                    }
                }
                spent["moved nets and the open net laid again"].seconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - relaid).count();
                spent["moved nets and the open net laid again"].opened += report.opened - relaid_opened;
                tried += "; moved" + names;
            }
            if (use_settled && open_of(states[failed]) && states[failed].outcome.joined <= failed_before && area) settled_fail[failed] = {clock, *area};
            states[failed].tried = tried;
            tell(spent_text(name_of(failed)));
        }
        return true;
    };
    std::size_t stalled_passes = 0;
    for (std::size_t round = 0; round < setup.passes; ++round) {
        std::vector<std::size_t> open_now;
        for (std::size_t index = 0; index < states.size(); ++index)
            if (open_of(states[index])) open_now.push_back(index);
        if (open_now.empty()) break;
        report.pass_failures.push_back(open_now.size());
        report.passes = round + 1;
        const std::size_t pass_mark = world.mark(), pass_had = joined_now();
        const std::pair<std::size_t, std::size_t> pass_faults = faults_at_start();
        const std::vector<State> pass_states = states;
        std::deque<std::size_t> queue(open_now.begin(), open_now.end());
        std::vector<char> queued(states.size(), 0);
        for (const std::size_t idx : open_now) queued[idx] = 1;
        std::vector<std::size_t> requeues(states.size(), 0);
        std::size_t pass_ripped = 0;
        if (!run_queue(round, static_cast<std::size_t>(constants::rip_most.value), max_requeue, true, false, queue, queued, requeues, pass_ripped)) return report;
        for (State& st : states) {
            if (!open_of(st)) continue;
            const std::size_t mark = world.mark();
            const State plain = st;
            route(talks, st, false);
            if (st.outcome.joined < plain.outcome.joined) {
                world.rollback(mark);
                st = plain;
                lanes_dirty = true;
            }
        }
        const std::size_t now = joined_now(), total_links = links_now();
        const std::pair<std::size_t, std::size_t> found = now >= pass_had ? faults_now() : pass_faults;
        const bool clean_gain = now > pass_had && found.first <= pass_faults.first && (now < total_links || found.second <= pass_faults.second);
        const bool cleaner_same = now == pass_had && (found.first < pass_faults.first || (found.first == pass_faults.first && found.second < pass_faults.second));
        if (clean_gain) {
            known_faults = found;
            report.ripped += pass_ripped;
            stalled_passes = 0;
            tell("round " + std::to_string(round + 1) + " PathFinder pass kept: joined " + std::to_string(now) + " against " + std::to_string(pass_had) + ", faults " + std::to_string(found.second));
        } else if (cleaner_same) {
            known_faults = found;
            report.ripped += pass_ripped;
            stalled_passes = 0;
            tell("round " + std::to_string(round + 1) + " PathFinder pass reduced faults: " + std::to_string(found.second) + " against " + std::to_string(pass_faults.second));
        } else if (now == pass_had && found == pass_faults && pass_ripped > 0 && round + 1 < setup.passes) {
            known_faults = found;
            report.ripped += pass_ripped;
            if (++stalled_passes >= static_cast<std::size_t>(constants::stall_passes.value)) break;
        } else {
            if (pass_ripped == 0 && now == pass_had) break;
            world.rollback(pass_mark);
            states = pass_states;
            lanes_dirty = true;
            known_faults = pass_faults;
            tell("round " + std::to_string(round + 1) + " PathFinder pass rolled back: joined " + std::to_string(now) + " against " + std::to_string(pass_had) + ", faults " + std::to_string(found.second));
            if (pass_ripped == 0 || ++stalled_passes >= static_cast<std::size_t>(constants::stall_passes.value)) break;
        }
    }
    const auto doomed_fixed_only = [&](const State& st) {
        if (!setup.fail_fast_only || setup.only.empty()) return false;
        if (st.outcome.spent) return false;
        if (st.outcome.failure.find("shut in by parts and fixed copper alone") == std::string::npos) return false;
        return std::none_of(st.wall_items.begin(), st.wall_items.end(), [&](std::size_t id) { return id >= fixed; });
    };
    const std::size_t end_rounds = static_cast<std::size_t>(constants::endgame_passes.value);
    const std::size_t end_cap = static_cast<std::size_t>(constants::endgame_rip_most.value);
    for (std::size_t end_round = 0; setup.passes > 0 && end_round < end_rounds && joined_now() < links_now(); ++end_round) {
        std::vector<std::size_t> open_now;
        for (std::size_t index = 0; index < states.size(); ++index)
            if (open_of(states[index]) && !doomed_fixed_only(states[index])) open_now.push_back(index);
        if (open_now.empty() || open_now.size() > end_cap) break;
        std::size_t round_gained = 0;
        const std::size_t total_links = links_now();
        for (const std::size_t failed : open_now) {
            if (stopped()) return report;
            if (!open_of(states[failed])) continue;
            const std::size_t net_mark = world.mark(), net_had = joined_now();
            const std::pair<std::size_t, std::size_t> net_faults = faults_at_start();
            const std::vector<State> net_states = states;
            const std::vector<double> net_tolls = tolls;
            const CongestionMap net_congestion = congestion;
            std::deque<std::size_t> queue{failed};
            std::vector<char> queued(states.size(), 0);
            queued[failed] = 1;
            std::vector<std::size_t> requeues(states.size(), 0);
            std::size_t local_ripped = 0;
            if (!run_queue(setup.passes + end_round, end_cap, end_requeue, false, true, queue, queued, requeues, local_ripped)) return report;
            for (State& st : states) {
                if (!open_of(st)) continue;
                const std::size_t mark = world.mark();
                const State plain = st;
                route(talks, st, false);
                if (st.outcome.joined < plain.outcome.joined) {
                    world.rollback(mark);
                    st = plain;
                    lanes_dirty = true;
                }
            }
            const std::size_t now = joined_now();
            const std::pair<std::size_t, std::size_t> found = now > net_had ? faults_now() : net_faults;
            if (now > net_had && found.first <= net_faults.first && (now < total_links || found.second <= net_faults.second)) {
                known_faults = found;
                report.ripped += local_ripped;
                ++round_gained;
                tell("endgame round " + std::to_string(end_round + 1) + " kept " + name_of(failed) + ": joined " + std::to_string(now) + " against " + std::to_string(net_had) + ", faults " + std::to_string(found.second));
            } else {
                world.rollback(net_mark);
                states = net_states;
                lanes_dirty = true;
                tolls = net_tolls;
                congestion = net_congestion;
                known_faults = net_faults;
            }
        }
        if (round_gained == 0) break;
    }
    if (talks.search.strict_dam && joined_now() < links_now()) {
        std::vector<std::size_t> open_now;
        for (std::size_t index = 0; index < states.size(); ++index)
            if (open_of(states[index])) open_now.push_back(index);
        if (!open_now.empty()) {
            const bool prev_strict = talks.search.strict_dam;
            talks.search.strict_dam = false;
            const std::size_t total_links = links_now();
            for (const std::size_t failed : open_now) {
                if (stopped()) {
                    talks.search.strict_dam = prev_strict;
                    return report;
                }
                if (!open_of(states[failed])) continue;
                const std::size_t net_mark = world.mark(), net_had = joined_now();
                const std::pair<std::size_t, std::size_t> net_faults = faults_at_start();
                const std::vector<State> net_states = states;
                const std::vector<double> net_tolls = tolls;
                const CongestionMap net_congestion = congestion;
                std::size_t local_ripped = 0;
                if (setup.passes > 0 && open_now.size() <= end_cap) {
                    std::deque<std::size_t> queue{failed};
                    std::vector<char> queued(states.size(), 0);
                    queued[failed] = 1;
                    std::vector<std::size_t> requeues(states.size(), 0);
                    if (!run_queue(setup.passes + end_rounds, end_cap, end_requeue, false, true, queue, queued, requeues, local_ripped)) {
                        talks.search.strict_dam = prev_strict;
                        return report;
                    }
                    for (State& st : states) {
                        if (!open_of(st)) continue;
                        const std::size_t mark = world.mark();
                        const State plain = st;
                        route(talks, st, false);
                        if (st.outcome.joined < plain.outcome.joined) {
                            world.rollback(mark);
                            st = plain;
                            lanes_dirty = true;
                        }
                    }
                } else {
                    RunSetup relaxed = setup;
                    relaxed.search.strict_dam = false;
                    route(relaxed, states[failed], false);
                }
                const std::size_t now = joined_now();
                const std::pair<std::size_t, std::size_t> found = now > net_had ? faults_now() : net_faults;
                if (now > net_had && found.first <= net_faults.first && (now < total_links || found.second <= net_faults.second)) {
                    known_faults = found;
                    report.ripped += local_ripped;
                    tell("endgame relaxed-dam kept " + name_of(failed) + ": joined " + std::to_string(now) + " against " + std::to_string(net_had) + ", faults " + std::to_string(found.second));
                } else {
                    world.rollback(net_mark);
                    states = net_states;
                    lanes_dirty = true;
                    tolls = net_tolls;
                    congestion = net_congestion;
                    known_faults = net_faults;
                }
            }
            talks.search.strict_dam = prev_strict;
        }
    }
    const std::size_t max_caged_opens = static_cast<std::size_t>(caged_recovery_max_opens.value);
    const std::size_t max_caged_blockers = static_cast<std::size_t>(caged_recovery_max_blockers.value);
    const std::size_t max_caged_rounds = static_cast<std::size_t>(caged_recovery_rounds.value);
    for (std::size_t caged_round = 0; setup.passes > 0 && caged_round < max_caged_rounds && joined_now() < links_now(); ++caged_round) {
        const std::size_t total_links = links_now();
        const std::size_t rem_opens = total_links - joined_now();
        if (rem_opens == 0 || rem_opens > max_caged_opens) break;
        std::vector<std::size_t> open_now;
        for (std::size_t idx = 0; idx < states.size(); ++idx)
            if (open_of(states[idx]) && !doomed_fixed_only(states[idx])) open_now.push_back(idx);
        if (open_now.empty()) break;
        std::size_t round_recovered = 0;
        for (const std::size_t failed : open_now) {
            if (stopped()) return report;
            if (!open_of(states[failed])) continue;
            if (states[failed].walls.empty() && states[failed].wall_items.empty()) {
                const std::size_t diag_mark = world.mark();
                const State diag_before = states[failed];
                route(talks, states[failed], false);
                if (states[failed].outcome.joined < diag_before.outcome.joined) {
                    world.rollback(diag_mark);
                    states[failed] = diag_before;
                    lanes_dirty = true;
                } else if (!open_of(states[failed])) {
                    ++round_recovered;
                    continue;
                }
            }
            const auto build_hard_firm = [&]() {
                std::vector<std::size_t> hard_firm;
                for (std::size_t s_i = 0; s_i < states.size(); ++s_i) {
                    if (s_i == failed) continue;
                    const State& oth = states[s_i];
                    if (oth.coupled) {
                        hard_firm.insert(hard_firm.end(), oth.items.begin(), oth.items.end());
                        for (const std::vector<std::size_t>& st_ids : oth.stubs) hard_firm.insert(hard_firm.end(), st_ids.begin(), st_ids.end());
                        continue;
                    }
                    const NetClass& onc = board.rules.classes[board.nets[static_cast<std::size_t>(oth.job.net)].net_class];
                    const Nm o_drill = board.rules.vias[onc.via].drill;
                    if (oth.job.plane) {
                        for (std::size_t t_i = 0; t_i < oth.drops.size(); ++t_i) {
                            const bool held_t = !oth.held.empty() && oth.held[t_i];
                            const bool tapped_t = t_i < oth.taps.size() && !oth.taps[t_i].empty();
                            const bool multi_t = t_i < oth.amps.size() && vias_for(oth.amps[t_i], o_drill) > 1;
                            if (held_t || tapped_t || multi_t) {
                                hard_firm.insert(hard_firm.end(), oth.drops[t_i].begin(), oth.drops[t_i].end());
                                if (t_i < oth.stubs.size()) hard_firm.insert(hard_firm.end(), oth.stubs[t_i].begin(), oth.stubs[t_i].end());
                            }
                        }
                        continue;
                    }
                    for (const State::Laid& lp : oth.paths)
                        if (lp.coupled) hard_firm.insert(hard_firm.end(), lp.items.begin(), lp.items.end());
                    for (std::size_t t_i = 0; t_i < oth.stubs.size(); ++t_i)
                        if ((!oth.held.empty() && oth.held[t_i]) || (t_i < oth.taps.size() && !oth.taps[t_i].empty()))
                            hard_firm.insert(hard_firm.end(), oth.stubs[t_i].begin(), oth.stubs[t_i].end());
                }
                std::sort(hard_firm.begin(), hard_firm.end());
                hard_firm.erase(std::unique(hard_firm.begin(), hard_firm.end()), hard_firm.end());
                return hard_firm;
            };
            std::vector<std::optional<std::size_t>> target_terms;
            if (states[failed].job.plane) {
                for (std::size_t t_i = 0; t_i < states[failed].done.size(); ++t_i) {
                    if (!states[failed].done[t_i] && (t_i >= states[failed].taps.size() || states[failed].taps[t_i].empty()))
                        target_terms.push_back(t_i);
                }
            } else {
                target_terms.push_back(std::nullopt);
            }
            for (const std::optional<std::size_t> target_term : target_terms) {
                if (!open_of(states[failed])) break;
                if (target_term && states[failed].done[*target_term]) continue;
                const std::vector<std::size_t> hard_firm = build_hard_firm();
                std::vector<std::size_t> tried_blocker_items;
                for (std::size_t dir_try = 0; dir_try < 2 && open_of(states[failed]); ++dir_try) {
                    if (target_term && states[failed].done[*target_term]) break;
                    std::vector<std::size_t> hit_items;
                    std::vector<int> blocker_nets;
                    {
                        State& open_st = states[failed];
                        SearchSetup probe_s = talks.search;
                        probe_s.soft_from = board.fixed.size();
                        probe_s.firm = hard_firm;
                        probe_s.firm.insert(probe_s.firm.end(), tried_blocker_items.begin(), tried_blocker_items.end());
                        std::sort(probe_s.firm.begin(), probe_s.firm.end());
                        probe_s.firm.erase(std::unique(probe_s.firm.begin(), probe_s.firm.end()), probe_s.firm.end());
                        probe_s.lanes.clear();
                        probe_s.narrowest = true;
                        probe_s.strict_dam = false;
                        const auto record_probe = [&](const SearchResult& pr) {
                            for (const std::size_t cid : pr.crossed)
                                if (cid >= board.fixed.size() && world.present(cid) && world.item(cid).net != open_st.job.net &&
                                    !std::binary_search(probe_s.firm.begin(), probe_s.firm.end(), cid)) {
                                    hit_items.push_back(cid);
                                    const int cn = world.item(cid).net;
                                    if (std::find(blocker_nets.begin(), blocker_nets.end(), cn) == blocker_nets.end()) blocker_nets.push_back(cn);
                                }
                            for (const std::size_t bid : pr.blockers)
                                if (bid >= board.fixed.size() && world.present(bid) && world.item(bid).net != open_st.job.net &&
                                    !std::binary_search(probe_s.firm.begin(), probe_s.firm.end(), bid)) {
                                    hit_items.push_back(bid);
                                    const int bn = world.item(bid).net;
                                    if (std::find(blocker_nets.begin(), blocker_nets.end(), bn) == blocker_nets.end()) blocker_nets.push_back(bn);
                                }
                        };
                        const auto has_usable_blocker = [&]() {
                            return std::any_of(blocker_nets.begin(), blocker_nets.end(), [&](int bn) {
                                const auto fit = index_of.find(bn);
                                return fit != index_of.end() && fit->second != failed && !states[fit->second].coupled;
                            });
                        };
                        if (target_term) {
                            const std::size_t t_i = *target_term;
                            const std::vector<std::size_t> t_sources = with_stubs(open_st, t_i);
                            const SearchResult pr = find_plane_drop(world, probe_s, open_st.job.net, t_sources);
                            report.opened += pr.opened;
                            record_probe(pr);
                            if (!pr.path || !has_usable_blocker()) {
                                std::vector<std::size_t> lean_tree;
                                const NetClass& entry = board.rules.classes[board.nets[static_cast<std::size_t>(open_st.job.net)].net_class];
                                const Nm outer_skin = board.rules.layers.front().copper;
                                const auto heavy_drop = [&](double amps) {
                                    return amps > 0 && (vias_for(amps, board.rules.vias[entry.via].drill) > 1 || (outer_skin > 0 && width_for(amps, outer_skin, false) > entry.track));
                                };
                                const bool light_pin = t_i >= open_st.amps.size() || !heavy_drop(open_st.amps[t_i]);
                                for (std::size_t other = 0; other < open_st.done.size(); ++other) {
                                    if (other != t_i && open_st.done[other] && (open_st.taps.empty() || open_st.taps[other].empty())) {
                                        if (light_pin && other < open_st.amps.size() && heavy_drop(open_st.amps[other])) continue;
                                        const std::vector<std::size_t> reached = with_stubs(open_st, other);
                                        lean_tree.insert(lean_tree.end(), reached.begin(), reached.end());
                                        lean_tree.insert(lean_tree.end(), open_st.drops[other].begin(), open_st.drops[other].end());
                                    }
                                }
                                if (!light_pin || lean_tree.empty()) lean_tree.insert(lean_tree.end(), open_st.job.planted.begin(), open_st.job.planted.end());
                                std::unordered_set<std::size_t> existing(lean_tree.begin(), lean_tree.end());
                                if (!lean_tree.empty()) {
                                    for (const std::size_t cid : copper_from(world, open_st.job.net, lean_tree)) existing.insert(cid);
                                }
                                for (const std::size_t vid : standalone_plane_vias(world, open_st.job.net, existing)) {
                                    lean_tree.push_back(vid);
                                    existing.insert(vid);
                                }
                                if (!lean_tree.empty()) {
                                    const SearchResult lpr = find_path(world, probe_s, open_st.job.net, t_sources, lean_tree);
                                    report.opened += lpr.opened;
                                    record_probe(lpr);
                                }
                            }
                            if (dir_try == 0 && !has_usable_blocker()) {
                                for (const std::size_t wid : open_st.wall_items)
                                    if (wid >= board.fixed.size() && world.present(wid) && !std::binary_search(probe_s.firm.begin(), probe_s.firm.end(), wid))
                                        hit_items.push_back(wid);
                                for (const int wn : open_st.walls)
                                    if (std::find(blocker_nets.begin(), blocker_nets.end(), wn) == blocker_nets.end()) blocker_nets.push_back(wn);
                            }
                        } else {
                            std::vector<std::size_t> joined_tree;
                            std::vector<std::size_t> unjoined_terms;
                            const std::vector<std::size_t> root_reach = copper_from(world, open_st.job.net, with_stubs(open_st, 0));
                            for (std::size_t t_i = 0; t_i < open_st.job.terminals.size(); ++t_i) {
                                if (!open_st.taps.empty() && !open_st.taps[t_i].empty()) continue;
                                if (std::binary_search(root_reach.begin(), root_reach.end(), open_st.job.terminals[t_i].items.front())) {
                                    const std::vector<std::size_t> ws = with_stubs(open_st, t_i);
                                    joined_tree.insert(joined_tree.end(), ws.begin(), ws.end());
                                } else {
                                    unjoined_terms.push_back(t_i);
                                }
                            }
                            joined_tree.insert(joined_tree.end(), open_st.items.begin(), open_st.items.end());
                            for (const std::size_t ut : unjoined_terms) {
                                if (joined_tree.empty()) break;
                                const SearchResult pr = find_path(world, probe_s, open_st.job.net, with_stubs(open_st, ut), joined_tree);
                                report.opened += pr.opened;
                                record_probe(pr);
                            }
                            if (dir_try == 0) {
                                for (const std::size_t wid : open_st.wall_items)
                                    if (wid >= board.fixed.size() && world.present(wid) && !std::binary_search(probe_s.firm.begin(), probe_s.firm.end(), wid))
                                        hit_items.push_back(wid);
                                for (const int wn : open_st.walls)
                                    if (std::find(blocker_nets.begin(), blocker_nets.end(), wn) == blocker_nets.end()) blocker_nets.push_back(wn);
                            }
                        }
                    }
                    std::vector<std::size_t> blockers;
                    for (const int bnet : blocker_nets) {
                        if (blockers.size() >= max_caged_blockers) break;
                        const auto fit = index_of.find(bnet);
                        if (fit == index_of.end() || fit->second == failed || states[fit->second].coupled) continue;
                        if (std::find(blockers.begin(), blockers.end(), fit->second) != blockers.end()) continue;
                        blockers.push_back(fit->second);
                    }
                    if (blockers.empty()) break;
                    const auto record_tried = [&]() {
                        for (const std::size_t hid : hit_items)
                            if (hid >= board.fixed.size() && world.present(hid)) tried_blocker_items.push_back(hid);
                    };
                    const std::size_t rec_mark = world.mark(), rec_had = joined_now();
                    const std::pair<std::size_t, std::size_t> rec_faults = faults_at_start();
                    const std::vector<State> rec_states = states;
                    const std::vector<Lane> rec_all_lanes = all_lanes;
                    const std::vector<double> rec_tolls = tolls;
                    const CongestionMap rec_congestion = congestion;
                    const std::set<std::size_t> hit_set(hit_items.begin(), hit_items.end());
                    std::set<std::size_t> lifted_stubs;
                    std::set<int> blocker_net_set;
                    bool lifted_any = false;
                    for (const std::size_t b_idx : blockers) {
                        State& bst = states[b_idx];
                        blocker_net_set.insert(bst.job.net);
                        const NetClass& bnc = board.rules.classes[board.nets[static_cast<std::size_t>(bst.job.net)].net_class];
                        const Nm b_drill = board.rules.vias[bnc.via].drill;
                        if (bst.job.plane) {
                            std::vector<std::size_t> plane_hits;
                            for (std::size_t t_i = 0; t_i < bst.drops.size(); ++t_i) {
                                if (!bst.done[t_i]) continue;
                                if ((!bst.held.empty() && bst.held[t_i]) || (t_i < bst.taps.size() && !bst.taps[t_i].empty())) continue;
                                if (t_i < bst.amps.size() && vias_for(bst.amps[t_i], b_drill) > 1) continue;
                                const bool hit_d = std::any_of(bst.drops[t_i].begin(), bst.drops[t_i].end(), [&](std::size_t id) { return hit_set.count(id) != 0; });
                                const bool hit_s = t_i < bst.stubs.size() && std::any_of(bst.stubs[t_i].begin(), bst.stubs[t_i].end(), [&](std::size_t id) { return hit_set.count(id) != 0; });
                                if (hit_d || hit_s) {
                                    plane_hits.insert(plane_hits.end(), bst.drops[t_i].begin(), bst.drops[t_i].end());
                                    if (hit_s) {
                                        for (const std::size_t sid : bst.stubs[t_i]) {
                                            lifted_stubs.insert(sid);
                                            if (world.present(sid)) world.remove(sid);
                                        }
                                        bst.stubs[t_i].clear();
                                        lifted_any = true;
                                    }
                                }
                            }
                            if (!plane_hits.empty()) {
                                lift_drops(world, bst, plane_hits);
                                lifted_any = true;
                            }
                        } else {
                            if (!bst.items.empty()) {
                                lift(world, bst);
                                lifted_any = true;
                            }
                            for (std::size_t t_i = 0; t_i < bst.stubs.size(); ++t_i) {
                                if (bst.stubs[t_i].empty()) continue;
                                if ((!bst.held.empty() && bst.held[t_i]) || (t_i < bst.taps.size() && !bst.taps[t_i].empty())) continue;
                                if (std::any_of(bst.stubs[t_i].begin(), bst.stubs[t_i].end(), [&](std::size_t id) { return hit_set.count(id) != 0; })) {
                                    for (const std::size_t sid : bst.stubs[t_i]) {
                                        lifted_stubs.insert(sid);
                                        if (world.present(sid)) world.remove(sid);
                                    }
                                    bst.stubs[t_i].clear();
                                    lifted_any = true;
                                }
                            }
                        }
                    }
                    if (!lifted_any) {
                        world.rollback(rec_mark);
                        states = rec_states;
                        record_tried();
                        continue;
                    }
                    std::vector<Lane> live_lanes;
                    live_lanes.reserve(rec_all_lanes.size());
                    std::vector<Lane> prio_lanes;
                    prio_lanes.reserve(rec_all_lanes.size());
                    for (const Lane& ln : rec_all_lanes) {
                        if (lifted_stubs.count(ln.stub) != 0) continue;
                        live_lanes.push_back(ln);
                        if (blocker_net_set.count(ln.net) == 0 && ln.net != states[failed].job.net) prio_lanes.push_back(ln);
                    }
                    init_active_lanes(prio_lanes);
                    const std::size_t failed_joined_before = states[failed].outcome.joined;
                    RunSetup prio = talks;
                    prio.negotiate = false;
                    prio.search.firm.clear();
                    route(prio, states[failed], false);
                    if (open_of(states[failed]) && prio.search.strict_dam) {
                        RunSetup relaxed_prio = prio;
                        relaxed_prio.search.strict_dam = false;
                        route(relaxed_prio, states[failed], false);
                    }
                    init_active_lanes(live_lanes);
                    if (states[failed].outcome.joined <= failed_joined_before) {
                        world.rollback(rec_mark);
                        states = rec_states;
                        init_active_lanes(rec_all_lanes);
                        tolls = rec_tolls;
                        congestion = rec_congestion;
                        known_faults = rec_faults;
                        record_tried();
                        continue;
                    }
                    std::deque<std::size_t> b_queue;
                    std::vector<char> b_queued(states.size(), 0);
                    for (const std::size_t b_idx : blockers) {
                        RunSetup clean_reroute = talks;
                        clean_reroute.negotiate = false;
                        clean_reroute.search.firm = states[failed].items;
                        std::sort(clean_reroute.search.firm.begin(), clean_reroute.search.firm.end());
                        route(clean_reroute, states[b_idx], false);
                        if (open_of(states[b_idx]) && clean_reroute.search.strict_dam) {
                            clean_reroute.search.strict_dam = false;
                            route(clean_reroute, states[b_idx], false);
                        }
                        if (open_of(states[b_idx])) {
                            b_queued[b_idx] = 1;
                            b_queue.push_back(b_idx);
                        }
                    }
                    std::size_t sub_ripped = 0;
                    if (!b_queue.empty()) {
                        std::vector<std::size_t> b_requeues(states.size(), 0);
                        b_requeues[failed] = end_requeue;
                        if (!run_queue(setup.passes + end_rounds + caged_round, end_cap, end_requeue, false, true, b_queue, b_queued, b_requeues, sub_ripped))
                            return report;
                    }
                    for (State& st : states) {
                        if (!open_of(st)) continue;
                        const std::size_t m = world.mark();
                        const State plain = st;
                        route(talks, st, false);
                        if (st.outcome.joined < plain.outcome.joined) {
                            world.rollback(m);
                            st = plain;
                            lanes_dirty = true;
                        }
                    }
                    const std::size_t now = joined_now();
                    const std::pair<std::size_t, std::size_t> found_faults = now > rec_had ? faults_now() : rec_faults;
                    if (now > rec_had && found_faults.first <= rec_faults.first && (now < total_links || found_faults.second <= rec_faults.second)) {
                        known_faults = found_faults;
                        report.ripped += blockers.size() + sub_ripped;
                        ++round_recovered;
                        tell("caged recovery round " + std::to_string(caged_round + 1) + " kept " + name_of(failed) + ": joined " +
                             std::to_string(now) + " against " + std::to_string(rec_had) + ", faults " + std::to_string(found_faults.second));
                        break;
                    } else {
                        world.rollback(rec_mark);
                        states = rec_states;
                        init_active_lanes(rec_all_lanes);
                        tolls = rec_tolls;
                        congestion = rec_congestion;
                        known_faults = rec_faults;
                        record_tried();
                    }
                }
            }
        }
        if (round_recovered == 0) break;
    }
    stage("negotiation rounds", joined_now());
    }
    if (stated.stop_after == RouteStage::negotiate) {
        if (!stated.checkpoint_out.empty()) save_stage_checkpoint(RouteStage::negotiate);
        return finish_report(false);
    }
    if (start_stage < RouteStage::pre_cleanup) {
    RunSetup exact = setup;
    exact.search.greed = constants::tidy_greed.value;
    const auto weight = [&](const NetOutcome& outcome) { return outcome.length + static_cast<double>(outcome.vias) * static_cast<double>(setup.search.via); };
    const bool tidying = setup.tidy && joined_now() == links_now();
    for (std::size_t round = 0; tidying && round < static_cast<std::size_t>(constants::tidy_rounds.value); ++round) {
        const std::size_t tidy_mark = world.mark();
        const std::vector<State> tidy_states = states;
        const std::pair<std::size_t, std::size_t> tidy_faults = faults_at_start();
        const double saved_before = report.tidy_saved;
        std::size_t better = 0;
        for (State& state : states) {
            const bool has_coupled = std::any_of(state.paths.begin(), state.paths.end(), [](const State::Laid& laid) { return laid.coupled; });
            if (state.job.plane || state.coupled || state.kelvin_coupled || has_coupled || (state.resumed && !setup.tidy_resumed) || state.outcome.joined != state.outcome.links || state.items.empty()) continue;
            const std::size_t mark = world.mark();
            const State before = state;
            lift(world, state);
            lanes_dirty = true;
            route(exact, state, false);
            if (state.outcome.joined == before.outcome.joined && weight(state.outcome) < weight(before.outcome)) {
                report.tidy_saved += weight(before.outcome) - weight(state.outcome);
                ++better;
                continue;
            }
            world.rollback(mark);
            state = before;
            lanes_dirty = true;
        }
        if (better > 0) {
            const std::pair<std::size_t, std::size_t> after_faults = faults_now();
            if (after_faults.first > tidy_faults.first || after_faults.second > tidy_faults.second) {
                world.rollback(tidy_mark);
                states = tidy_states;
                lanes_dirty = true;
                report.tidy_saved = saved_before;
                known_faults = tidy_faults;
                tell("tidy round " + std::to_string(round + 1) + " rolled back: faults " + std::to_string(after_faults.second) + " against " + std::to_string(tidy_faults.second));
                break;
            }
            known_faults = after_faults;
        }
        report.tidied += better;
        tell("tidy round " + std::to_string(round + 1) + ": " + std::to_string(better) + " nets made shorter, lattice points " + std::to_string(report.opened));
        if (better == 0) break;
    }
    stage("tidy", joined_now());
    if (!board.bus_matches.empty() && joined_now() == links_now()) {
        const std::size_t bus_mark = world.mark();
        const std::vector<State> bus_states = states;
        const std::pair<std::size_t, std::size_t> bus_faults = faults_at_start();
        const std::size_t before_world_size = world.size();
        const MeanderReport matched = match_buses(world);
        bool rolled_back = false;
        if (matched.waves > 0) {
            const std::pair<std::size_t, std::size_t> after_faults = faults_now();
            if (after_faults.first > bus_faults.first || after_faults.second > bus_faults.second) {
                world.rollback(bus_mark);
                states = bus_states;
                known_faults = bus_faults;
                rolled_back = true;
                tell("bus length matching rolled back: faults " + std::to_string(after_faults.second) + " against " + std::to_string(bus_faults.second));
            } else {
                known_faults = after_faults;
                std::map<int, std::vector<std::size_t>> added_by_net;
                for (std::size_t id = before_world_size; id < world.size(); ++id)
                    if (world.present(id) && world.item(id).net != no_net) added_by_net[world.item(id).net].push_back(id);
                for (State& state : states) {
                    const auto added_it = added_by_net.find(state.job.net);
                    const bool touched = added_it != added_by_net.end() ||
                                         std::any_of(state.items.begin(), state.items.end(), [&](std::size_t id) { return matched.replaced.count(id) != 0 || !world.present(id); });
                    if (!touched) continue;
                    NetAudit audit(world, state);
                    std::set<std::size_t> gone;
                    for (const std::size_t id : state.items)
                        if (!world.present(id) && matched.replaced.count(id) == 0) gone.insert(id);
                    const std::vector<std::size_t> extra = added_it != added_by_net.end() ? added_it->second : std::vector<std::size_t>{};
                    audit.finish(matched.replaced, gone, extra);
                }
            }
        }
        report.bus_groups = matched.groups;
        report.meander_waves = rolled_back ? 0 : matched.waves;
        report.meander_length = rolled_back ? 0 : matched.added_length;
        report.matched_bus_groups = 0;
        for (const BusGroupSkew& group : matched.group_skews) {
            const double skew_now = rolled_back ? group.skew_before : group.skew_after;
            const std::size_t waves_now = rolled_back ? 0 : group.waves;
            const bool ok_now = skew_now <= static_cast<double>(group.tolerance);
            if (ok_now) ++report.matched_bus_groups;
            std::ostringstream row;
            row << std::fixed << std::setprecision(2) << group.name << " (" << group.members.size() << " members): skew "
                << skew_now / layout::constants::nano_scale.value << " mm (limit " << layout::to_mm(group.tolerance) << " mm)";
            if (waves_now > 0)
                row << " after " << waves_now << " meander waves (was " << group.skew_before / layout::constants::nano_scale.value << " mm)";
            if (!ok_now) row << "; OVER tolerance";
            report.bus_skews.emplace_back(skew_now, row.str());
        }
        tell("bus match: " + std::to_string(report.matched_bus_groups) + " of " + std::to_string(report.bus_groups) + " groups matched, " +
             std::to_string(report.meander_waves) + " meander waves");
        stage("bus match", joined_now());
    }
    const auto reinforce_plane_clusters = [&]() {
        std::optional<std::pair<std::size_t, std::size_t>> cur_faults;
        for (State& state : states) {
            if (!state.job.plane || state.coupled || board.references.count(state.job.net) != 0) continue;
            const int net = state.job.net;
            const std::size_t total_stated = total_stated_pads_on_net(board, net);
            std::vector<std::size_t> all_ids;
            for (std::size_t t = 0; t < state.job.terminals.size(); ++t) {
                if (!state.taps.empty() && !state.taps[t].empty()) continue;
                for (const std::size_t id : state.job.terminals[t].items)
                    if (world.present(id) && !world.item(id).sense) all_ids.push_back(id);
                if (t < state.stubs.size())
                    for (const std::size_t id : state.stubs[t])
                        if (world.present(id) && !world.item(id).sense) all_ids.push_back(id);
                if (t < state.drops.size())
                    for (const std::size_t id : state.drops[t])
                        if (world.present(id) && !world.item(id).sense) all_ids.push_back(id);
            }
            for (const std::size_t id : state.job.planted)
                if (world.present(id) && !world.item(id).sense) all_ids.push_back(id);
            for (const std::size_t id : state.items)
                if (world.present(id) && !world.item(id).sense) all_ids.push_back(id);
            std::sort(all_ids.begin(), all_ids.end());
            all_ids.erase(std::unique(all_ids.begin(), all_ids.end()), all_ids.end());
            std::set<std::size_t> seen_comp;
            for (const std::size_t seed : all_ids) {
                if (seen_comp.count(seed) != 0) continue;
                const std::vector<std::size_t> comp = copper_from(world, net, {seed});
                seen_comp.insert(comp.begin(), comp.end());
                const PlaneClusterStatus st = plane_cluster_status(world, net, comp);
                if (st.stated_count == 0 || st.planted || st.stated_count == total_stated || st.plane_vias == 0) continue;
                const bool cluster_ok = plane_cluster_sound(world, net, comp, total_stated);
                const bool pour_ok = world.pour_holds(net);
                if (cluster_ok && pour_ok) continue;
                if (!cur_faults) cur_faults = faults_at_start();
                const std::size_t before_shortfall = st.needed() > st.plane_vias ? st.needed() - st.plane_vias : std::size_t{0};
                const std::size_t comp_mark = world.mark();
                const std::size_t max_adds = std::max(before_shortfall, std::size_t{2});
                std::vector<std::size_t> added_ids;
                double added_len = 0.0;
                std::size_t added_vias = 0;
                SearchSetup drop_s = talks.search;
                drop_s.lanes = active_lanes;
                drop_s.amps = std::max(drop_s.amps, st.carried());
                drop_s.firm.clear();
                for (const std::size_t cid : comp)
                    if (world.present(cid) && world.item(cid).kind == ItemKind::via) drop_s.spurned.push_back(world.item(cid).shape.core[0]);
                std::size_t pref_layer = 0;
                Point focus_pt = centre_of(world.item(comp.front()));
                for (const std::size_t cid : comp) {
                    const Item& it = world.item(cid);
                    if (it.kind == ItemKind::pad) {
                        pref_layer = it.first;
                        focus_pt = centre_of(it);
                        break;
                    }
                }
                for (std::size_t step_i = 0; step_i < max_adds; ++step_i) {
                    const std::vector<std::size_t> cur_comp = copper_from(world, net, comp);
                    if (plane_cluster_sound(world, net, cur_comp, total_stated) && world.pour_holds(net)) break;
                    double bus_len = 0.0;
                    std::vector<std::size_t> bus_added;
                    if (try_compact_busbar_around(world, net, drop_s, st.carried(), focus_pt, cur_comp, pref_layer, Nm{2}, bus_added, bus_len, drop_s.spurned)) {
                        added_ids.insert(added_ids.end(), bus_added.begin(), bus_added.end());
                        added_len += bus_len;
                        ++added_vias;
                        continue;
                    }
                    SearchResult extra_found;
                    std::vector<std::size_t> extra_added;
                    if (!lay_loaded(world, drop_s, net, cur_comp, {}, true, false, extra_added, extra_found, report.opened)) {
                        if (!drop_s.narrowest) {
                            drop_s.narrowest = true;
                            if (!lay_loaded(world, drop_s, net, cur_comp, {}, true, false, extra_added, extra_found, report.opened)) break;
                        } else {
                            break;
                        }
                    }
                    for (const std::size_t aid : extra_added)
                        if (world.item(aid).kind == ItemKind::via) {
                            drop_s.spurned.push_back(world.item(aid).shape.core[0]);
                            ++added_vias;
                        }
                    added_ids.insert(added_ids.end(), extra_added.begin(), extra_added.end());
                    added_len += extra_found.path->length;
                }
                if (added_ids.empty()) {
                    world.rollback(comp_mark);
                    continue;
                }
                const PlaneClusterStatus after_st = plane_cluster_status(world, net, copper_from(world, net, comp));
                const std::size_t after_shortfall = after_st.needed() > after_st.plane_vias ? after_st.needed() - after_st.plane_vias : std::size_t{0};
                const bool after_pour = world.pour_holds(net);
                const bool improved = after_shortfall < before_shortfall || (!pour_ok && after_pour);
                if (!improved) {
                    world.rollback(comp_mark);
                    continue;
                }
                const std::pair<std::size_t, std::size_t> after_faults = faults_now();
                if (after_faults.first > cur_faults->first || after_faults.second > cur_faults->second) {
                    world.rollback(comp_mark);
                    continue;
                }
                *cur_faults = after_faults;
                known_faults = after_faults;
                state.items.insert(state.items.end(), added_ids.begin(), added_ids.end());
                state.outcome.length += added_len;
                state.outcome.vias += added_vias;
                for (std::size_t t = 0; t < state.job.terminals.size(); ++t) {
                    if (t < state.done.size() && state.done[t] && !state.job.terminals[t].items.empty() &&
                        std::binary_search(comp.begin(), comp.end(), state.job.terminals[t].items.front())) {
                        state.drops[t].insert(state.drops[t].end(), added_ids.begin(), added_ids.end());
                        break;
                    }
                }
            }
        }
    };
    reinforce_plane_clusters();
    }
    if (stated.stop_after == RouteStage::pre_cleanup) {
        if (!stated.checkpoint_out.empty()) save_stage_checkpoint(RouteStage::pre_cleanup);
        return finish_report(false);
    }
    if (start_stage < RouteStage::complete) {
    const bool complete_now = joined_now() == links_now();
    if (complete_now) {
        const std::size_t clean_mark = world.mark();
        const std::vector<State> clean_states = states;
        std::pair<std::size_t, std::size_t> cleanup_faults = faults_at_start();
        run_cleanup(true);
        const std::pair<std::size_t, std::size_t> after_clean = faults_now();
        if (after_clean.first > cleanup_faults.first || after_clean.second > cleanup_faults.second) {
            world.rollback(clean_mark);
            states = clean_states;
            run_cleanup(true, &cleanup_faults, faults_now);
            known_faults = cleanup_faults;
        } else {
            known_faults = after_clean;
        }
    } else {
        run_cleanup(true);
    }
    const auto guarded_stitch = [&](const char* label, std::size_t& counter, auto&& fn) {
        const std::size_t mark = world.mark();
        const std::size_t before_world = world.size();
        const std::size_t saved_count = counter;
        const std::size_t saved_bare = report.bare_changes.size();
        const std::pair<std::size_t, std::size_t> pre_faults = complete_now ? faults_at_start() : std::pair<std::size_t, std::size_t>{};
        fn();
        if (complete_now && (world.size() > before_world || counter > saved_count)) {
            const std::pair<std::size_t, std::size_t> after = faults_now();
            if (after.first > pre_faults.first || after.second > pre_faults.second) {
                world.rollback(mark);
                counter = saved_count;
                report.bare_changes.resize(saved_bare);
                known_faults = pre_faults;
                tell(std::string(label) + " rolled back: faults " + std::to_string(after.second) + " against " + std::to_string(pre_faults.second));
            } else {
                known_faults = after;
            }
        }
    };
    guarded_stitch("pair return stitching", report.returns, [&] {
        for (const auto& [one_idx, two_idx] : couples) {
            if (!states[one_idx].coupled || !states[two_idx].coupled) continue;
            const auto gather_ids = [&](const State& st) {
                std::vector<std::size_t> all = st.items;
                for (const std::vector<std::size_t>& stub : st.stubs) all.insert(all.end(), stub.begin(), stub.end());
                return all;
            };
            stitch_pair_returns(world, gather_ids(states[one_idx]), gather_ids(states[two_idx]),
                                board.nets[static_cast<std::size_t>(states[one_idx].job.net)].name, report, nullptr, true);
        }
    });
    if (stated.only.empty()) {
        guarded_stitch("bound return stitching", report.bound_returns, [&] {
            stitch_bound_returns(world, states, report);
        });
        if (report.bound_returns > 0) tell("stitched " + std::to_string(report.bound_returns) + " return vias for single-ended bound signal transitions");
        guarded_stitch("signal return stitching", report.signal_returns, [&] {
            stitch_signal_returns(world, states, report);
        });
        if (report.signal_returns > 0) tell("stitched " + std::to_string(report.signal_returns) + " return vias for general signal transitions");
    }
    }
    return finish_report(true);
}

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
