#include "route_run_core_internal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <map>
#include <numeric>
#include <set>

namespace schgen::route::run_detail {
namespace {

constexpr NamedConstant bga_min_smd_pads{"bga_min_smd_pads", 16, "pads", "policy",
    "minimum single-layer SMD pad count on a part before testing for a 2D area-array grid"};
constexpr NamedConstant bga_min_grid_axis{"bga_min_grid_axis", 4, "tracks", "policy",
    "minimum distinct clustered rows and columns required for 2D area-array classification"};
constexpr NamedConstant bga_axis_snap_tol_nm{"bga_axis_snap_tol_nm", 50000, "nm", "policy",
    "coordinate clustering tolerance used to snap area-array pad centers onto discrete grid rows and columns"};
constexpr NamedConstant bga_min_pitch_nm{"bga_min_pitch_nm", 250000, "nm", "policy",
    "minimum nearest-neighbor pad pitch for 2D area-array pad grid detection"};
constexpr NamedConstant bga_max_pitch_nm{"bga_max_pitch_nm", 850000, "nm", "policy",
    "maximum nearest-neighbor pad pitch for 2D area-array pad grid detection"};
constexpr NamedConstant bga_min_interior_pads{"bga_min_interior_pads", 4, "pads", "policy",
    "minimum distinct interior pad names required to classify a part as a 2D area-array grid"};
constexpr NamedConstant bga_max_pad_span_nm{"bga_max_pad_span_nm", 1000000, "nm", "policy",
    "maximum pad width or height for a pad to qualify as an interior area-array ball pad"};
constexpr NamedConstant bga_interior_min_ring{"bga_interior_min_ring", 2, "rings", "policy",
    "minimum perimeter ring depth from outer array edge to prioritize inner area-array signal nets first"};
[[maybe_unused]] constexpr std::array route_run_core_jobs_local_registry{
    bga_min_smd_pads, bga_min_grid_axis, bga_axis_snap_tol_nm, bga_min_pitch_nm,
    bga_max_pitch_nm, bga_min_interior_pads, bga_max_pad_span_nm, bga_interior_min_ring};

enum class EscapeQuad : std::uint8_t { west, east, north, south };

struct BgaNetEntry {
    std::size_t max_ring = 0;
    std::uint8_t quad = 0;
    bool seen = false;
};

struct BgaNetMap {
    bool has_bga = false;
    std::vector<BgaNetEntry> by_net;

    BgaNetEntry of(int net) const {
        if (net < 0 || static_cast<std::size_t>(net) >= by_net.size()) return {};
        return by_net[static_cast<std::size_t>(net)];
    }
};

struct BgaBoardSig {
    const Board* ptr = nullptr;
    const Item* data = nullptr;
    std::size_t fixed_size = 0;
    std::size_t nets_size = 0;
    Box outline{};
    Point first_pt{};
    Point mid_pt{};
    Point last_pt{};
    int first_net = no_net;
    int last_net = no_net;

    bool operator==(const BgaBoardSig& o) const {
        return ptr == o.ptr && data == o.data && fixed_size == o.fixed_size && nets_size == o.nets_size &&
               outline.x0 == o.outline.x0 && outline.y0 == o.outline.y0 && outline.x1 == o.outline.x1 &&
               outline.y1 == o.outline.y1 && first_pt == o.first_pt && mid_pt == o.mid_pt && last_pt == o.last_pt &&
               first_net == o.first_net && last_net == o.last_net;
    }
};

std::vector<Nm> cluster_bga_axis(std::vector<Nm> coords, Nm tol) {
    if (coords.empty()) return {};
    std::sort(coords.begin(), coords.end());
    std::vector<Nm> centers;
    double sum = static_cast<double>(coords.front());
    std::size_t count = 1;
    Nm anchor = coords.front();
    for (std::size_t i = 1; i < coords.size(); ++i) {
        if (coords[i] - anchor <= tol) {
            sum += static_cast<double>(coords[i]);
            ++count;
        } else {
            centers.push_back(static_cast<Nm>(std::llround(sum / static_cast<double>(count))));
            sum = static_cast<double>(coords[i]);
            count = 1;
            anchor = coords[i];
        }
    }
    centers.push_back(static_cast<Nm>(std::llround(sum / static_cast<double>(count))));
    return centers;
}

Nm min_bga_step(const std::vector<Nm>& axis) {
    Nm pitch = 0;
    for (std::size_t i = 1; i < axis.size(); ++i) {
        const Nm step = axis[i] - axis[i - 1];
        if (step > 0 && (pitch == 0 || step < pitch)) pitch = step;
    }
    return pitch;
}

void classify_bga_part(const Board& board, const std::vector<std::size_t>& ids, BgaNetMap& out) {
    if (ids.size() < static_cast<std::size_t>(bga_min_smd_pads.value)) return;
    std::vector<Nm> xs, ys;
    xs.reserve(ids.size());
    ys.reserve(ids.size());
    for (const std::size_t id : ids) {
        const Point at = centre_of(board.fixed[id]);
        xs.push_back(at.x);
        ys.push_back(at.y);
    }
    const Nm tol = static_cast<Nm>(bga_axis_snap_tol_nm.value);
    const std::vector<Nm> axis_x = cluster_bga_axis(std::move(xs), tol);
    const std::vector<Nm> axis_y = cluster_bga_axis(std::move(ys), tol);
    const std::size_t min_axis = static_cast<std::size_t>(bga_min_grid_axis.value);
    if (axis_x.size() < min_axis || axis_y.size() < min_axis) return;
    const Nm pitch_x = min_bga_step(axis_x), pitch_y = min_bga_step(axis_y);
    const Nm min_p = static_cast<Nm>(bga_min_pitch_nm.value), max_p = static_cast<Nm>(bga_max_pitch_nm.value);
    if (pitch_x < min_p || pitch_x > max_p || pitch_y < min_p || pitch_y > max_p) return;
    const std::size_t cols = static_cast<std::size_t>(std::llround(static_cast<double>(axis_x.back() - axis_x.front()) / static_cast<double>(pitch_x))) + 1;
    const std::size_t rows = static_cast<std::size_t>(std::llround(static_cast<double>(axis_y.back() - axis_y.front()) / static_cast<double>(pitch_y))) + 1;
    const Nm max_pad_span = static_cast<Nm>(bga_max_pad_span_nm.value);
    std::set<std::string> interior_names;
    for (const std::size_t id : ids) {
        const Item& pad = board.fixed[id];
        const Box b = pad.shape.bound();
        if (std::max(b.x1 - b.x0, b.y1 - b.y0) > max_pad_span) continue;
        const Point at{(b.x0 + b.x1) / 2, (b.y0 + b.y1) / 2};
        const std::size_t col = std::min(cols - 1, static_cast<std::size_t>(std::max<long long>(0, std::llround(static_cast<double>(at.x - axis_x.front()) / static_cast<double>(pitch_x)))));
        const std::size_t row = std::min(rows - 1, static_cast<std::size_t>(std::max<long long>(0, std::llround(static_cast<double>(at.y - axis_y.front()) / static_cast<double>(pitch_y)))));
        if (col > 0 && col + 1 < cols && row > 0 && row + 1 < rows) interior_names.insert(pad.owner);
    }
    if (interior_names.size() < static_cast<std::size_t>(bga_min_interior_pads.value)) return;
    out.has_bga = true;
    const Nm cx = (axis_x.front() + axis_x.back()) / 2, cy = (axis_y.front() + axis_y.back()) / 2;
    for (const std::size_t id : ids) {
        const Item& pad = board.fixed[id];
        if (pad.net < 0 || static_cast<std::size_t>(pad.net) >= out.by_net.size()) continue;
        const Point at = centre_of(pad);
        const std::size_t col = std::min(cols - 1, static_cast<std::size_t>(std::max<long long>(0, std::llround(static_cast<double>(at.x - axis_x.front()) / static_cast<double>(pitch_x)))));
        const std::size_t row = std::min(rows - 1, static_cast<std::size_t>(std::max<long long>(0, std::llround(static_cast<double>(at.y - axis_y.front()) / static_cast<double>(pitch_y)))));
        const std::size_t ring = std::min({row, rows - 1 - row, col, cols - 1 - col});
        const Nm dx = at.x - cx, dy = at.y - cy;
        const EscapeQuad eq = std::abs(dx) >= std::abs(dy) ? (dx < 0 ? EscapeQuad::west : EscapeQuad::east)
                                                           : (dy < 0 ? EscapeQuad::north : EscapeQuad::south);
        const std::uint8_t quad = static_cast<std::uint8_t>(eq);
        BgaNetEntry& entry = out.by_net[static_cast<std::size_t>(pad.net)];
        if (!entry.seen || ring > entry.max_ring || (ring == entry.max_ring && quad < entry.quad)) {
            entry = {ring, quad, true};
        }
    }
}

BgaNetMap build_bga_net_map(const Board& board) {
    BgaNetMap out;
    out.by_net.resize(board.nets.size());
    std::map<std::string, std::vector<std::size_t>> part_pads;
    for (std::size_t id = 0; id < board.fixed.size(); ++id) {
        const Item& item = board.fixed[id];
        if (item.kind != ItemKind::pad || item.first != item.last || item.owner.empty()) continue;
        const std::size_t dot = item.owner.find('.');
        part_pads[dot == std::string::npos ? item.owner : item.owner.substr(0, dot)].push_back(id);
    }
    for (const auto& [part, ids] : part_pads) classify_bga_part(board, ids, out);
    return out;
}

const BgaNetMap& bga_nets_for(const Board& board) {
    BgaBoardSig sig{&board, board.fixed.data(), board.fixed.size(), board.nets.size(), board.outline};
    if (!board.fixed.empty()) {
        sig.first_pt = centre_of(board.fixed.front());
        sig.mid_pt = centre_of(board.fixed[board.fixed.size() / 2]);
        sig.last_pt = centre_of(board.fixed.back());
        sig.first_net = board.fixed.front().net;
        sig.last_net = board.fixed.back().net;
    }
    thread_local bool valid = false;
    thread_local BgaBoardSig cached_sig{};
    thread_local BgaNetMap cached_map{};
    if (!valid || !(cached_sig == sig)) {
        cached_map = build_bga_net_map(board);
        cached_sig = sig;
        valid = true;
    }
    return cached_map;
}

struct ActivePairTerm {
    std::size_t rep = 0;
    Point centre{};
    std::string part;
};

std::optional<Job> build_net_job(const Board& board, int net, const std::vector<std::size_t>& ids, bool is_plane) {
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
    job.plane = is_plane;
    std::map<std::size_t, std::size_t> slot;
    for (std::size_t index = 0; index < ids.size(); ++index) {
        const auto found = slot.emplace(root(index), job.terminals.size());
        if (found.second) job.terminals.push_back({{}, centre_of(board.fixed[ids[index]])});
        job.terminals[found.first->second].items.push_back(ids[index]);
    }
    for (Terminal& terminal : job.terminals) {
        const auto sensing = [&](std::size_t id) {
            return board.fixed[id].owner == planned_sense || (board.fixed[id].kind == ItemKind::pad && board.taps.count(board.fixed[id].owner) != 0);
        };
        if (std::none_of(terminal.items.begin(), terminal.items.end(), [&](std::size_t id) { return board.fixed[id].owner == planned_sense; }))
            continue;
        terminal.items.erase(std::remove_if(terminal.items.begin(), terminal.items.end(), sensing), terminal.items.end());
        if (terminal.items.empty())
            throw RouteError("route: the planned sense copper of " + board.nets[static_cast<std::size_t>(net)].name +
                             " touches no pad it senses at");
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
        if (job.terminals.empty()) return std::nullopt;
    } else if (job.terminals.size() < 2) {
        return std::nullopt;
    }
    Box hull{job.terminals.front().centre.x, job.terminals.front().centre.y, job.terminals.front().centre.x, job.terminals.front().centre.y};
    for (const Terminal& terminal : job.terminals)
        hull = layout::united(hull, Box{terminal.centre.x, terminal.centre.y, terminal.centre.x, terminal.centre.y});
    job.span = static_cast<double>(hull.x1 - hull.x0) + static_cast<double>(hull.y1 - hull.y0);
    return job;
}

std::vector<ActivePairTerm> collect_active_pair_terms(const Board& board, const Job& job,
                                                      const std::map<std::size_t, std::vector<std::size_t>>* groups,
                                                      const std::map<std::size_t, Point>* exit_tips) {
    const auto part_of = [&](const Terminal& terminal) {
        const std::string& owner = board.fixed[terminal.items.front()].owner;
        return owner.substr(0, owner.find('.'));
    };
    std::set<std::size_t> absorbed;
    if (groups) {
        for (const auto& [rep, members] : *groups)
            for (const std::size_t m : members)
                if (m != rep) absorbed.insert(m);
    }
    std::vector<ActivePairTerm> out;
    for (std::size_t i = 0; i < job.terminals.size(); ++i) {
        if (absorbed.count(i) != 0) continue;
        Point c = job.terminals[i].centre;
        if (exit_tips) {
            const auto eit = exit_tips->find(i);
            if (eit != exit_tips->end()) {
                out.push_back({i, eit->second, part_of(job.terminals[i])});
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
}

std::vector<std::pair<std::size_t, std::size_t>> match_pair_terms(const std::vector<ActivePairTerm>& one_active,
                                                                  const std::vector<ActivePairTerm>& two_active) {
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
    std::vector<char> used_one(one_active.size(), 0), used_two(two_active.size(), 0);
    std::vector<std::pair<std::size_t, std::size_t>> matched;
    const auto match_into = [&](double max_apart) {
        for (const Match& cand : candidates) {
            if (used_one[cand.first] || used_two[cand.second]) continue;
            if (!cand.same_part && cand.apart > max_apart) continue;
            used_one[cand.first] = used_two[cand.second] = 1;
            matched.emplace_back(cand.first, cand.second);
        }
    };
    const double strict_apart =
        (one_active.size() > 2 && two_active.size() > 2) ? 2.0 * constants::pair_reach.value : 2.0 * constants::breakout_reach.value;
    match_into(strict_apart);
    const std::size_t max_pairs = std::min(one_active.size(), two_active.size());
    if (matched.size() < max_pairs && strict_apart < 2.0 * constants::breakout_reach.value)
        match_into(2.0 * constants::breakout_reach.value);
    return matched;
}

std::vector<std::size_t> order_matched_chain(const std::vector<Point>& mids) {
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
    std::vector<char> visited(mids.size(), 0);
    visited[start] = 1;
    while (chain.size() < mids.size()) {
        std::size_t next = mids.size();
        double nearest = std::numeric_limits<double>::max();
        for (std::size_t i = 0; i < mids.size(); ++i) {
            if (visited[i]) continue;
            const double d = length_of(mids[chain.back()], mids[i]);
            if (d < nearest) {
                nearest = d;
                next = i;
            }
        }
        if (next == mids.size()) break;
        visited[next] = 1;
        chain.push_back(next);
    }
    return chain;
}

void collect_load_graph(const World& world, const std::vector<std::size_t>& added, const std::set<std::size_t>& fresh,
                        std::vector<std::size_t>& queue, std::vector<std::vector<std::size_t>>& touching, Load& load) {
    const auto wire = [&](const Item& item) { return (item.kind == ItemKind::track || item.kind == ItemKind::via) && !item.sense; };
    std::map<std::size_t, std::size_t> slot;
    for (const std::size_t id : added)
        if (wire(world.item(id)) && slot.emplace(id, queue.size()).second) queue.push_back(id);
    if (queue.empty()) return;
    const int net = world.item(queue.front()).net;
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
}

void eval_load_component(const World& world, const std::vector<std::size_t>& queue,
                         const std::vector<std::vector<std::size_t>>& touching, const std::vector<BranchNode>& nodes,
                         const std::vector<std::size_t>& comp, const std::set<std::size_t>& fresh, BranchCluster cluster,
                         double floor_amps, Load& load) {
    const Board& board = world.board();
    std::vector<BranchNode> sub_nodes;
    sub_nodes.reserve(comp.size());
    bool has_current = false;
    for (const std::size_t idx : comp) {
        sub_nodes.push_back(nodes[idx]);
        if (nodes[idx].fed > 0 || nodes[idx].drawn > 0) has_current = true;
    }
    if (!has_current && floor_amps <= 0.0) return;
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
    std::vector<double> eff_amps = branch_amps(sub_nodes, sub_touching, cluster);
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
        if (std::optional<Job> job = build_net_job(board, net, ids, planar[static_cast<std::size_t>(net)] != 0))
            jobs.push_back(std::move(*job));
    }
    return jobs;
}

bool laid_before(const Board& board, const Job& a, const Job& b) {
    const auto local = [&](const Job& job) { return !job.plane && job.span <= constants::local_span.value; };
    if (local(a) != local(b)) return local(a);
    if (a.plane != b.plane) return a.plane;
    const Nm base_track = board.rules.classes.empty() ? board.rules.least_track : board.rules.classes.front().track;
    const auto wide_trunk = [&](const Job& job) {
        if (job.plane) return false;
        const Net& ne = board.nets[static_cast<std::size_t>(job.net)];
        const NetClass& nc = board.rules.classes[ne.net_class];
        return nc.track > base_track || ne.min_track > base_track;
    };
    const bool wide_a = wide_trunk(a), wide_b = wide_trunk(b);
    if (wide_a != wide_b) return wide_a;
    if (!local(a) && !a.plane && !wide_a) {
        const BgaNetMap& bga = bga_nets_for(board);
        if (bga.has_bga) {
            const std::size_t min_ring = static_cast<std::size_t>(bga_interior_min_ring.value);
            const BgaNetEntry ka = bga.of(a.net), kb = bga.of(b.net);
            const bool inner_a = ka.max_ring >= min_ring, inner_b = kb.max_ring >= min_ring;
            if (inner_a != inner_b) return inner_a;
            if (inner_a) {
                if (ka.max_ring != kb.max_ring) return ka.max_ring > kb.max_ring;
                if (ka.quad != kb.quad) return ka.quad < kb.quad;
            }
        }
    }
    const bool stated_a = board.nets[static_cast<std::size_t>(a.net)].net_class != 0;
    const bool stated_b = board.nets[static_cast<std::size_t>(b.net)].net_class != 0;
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
            if (two.plane || taken[other] || two.terminals.size() < 2 ||
                board.pairs.count({std::min(one.net, two.net), std::max(one.net, two.net)}) == 0)
                continue;
            couples.emplace_back(index, other);
            taken[index] = taken[other] = true;
            break;
        }
    }
    return couples;
}

std::vector<PairSpan> pair_spans(const Board& board, const Job& one, const Job& two, const PairBridge* bridge) {
    const std::vector<ActivePairTerm> one_active =
        collect_active_pair_terms(board, one, bridge ? &bridge->first_groups : nullptr, bridge ? &bridge->first_exit_tip : nullptr);
    const std::vector<ActivePairTerm> two_active =
        collect_active_pair_terms(board, two, bridge ? &bridge->second_groups : nullptr, bridge ? &bridge->second_exit_tip : nullptr);
    if (one_active.size() < 2 || two_active.size() < 2) return {};
    if (one_active.size() == 2 && two_active.size() == 2) {
        const std::size_t near = length_of(one_active[0].centre, two_active[0].centre) <= length_of(one_active[0].centre, two_active[1].centre) ? 0 : 1;
        const Point mid_a{(one_active[0].centre.x + two_active[near].centre.x) / 2, (one_active[0].centre.y + two_active[near].centre.y) / 2};
        const Point mid_b{(one_active[1].centre.x + two_active[1 - near].centre.x) / 2, (one_active[1].centre.y + two_active[1 - near].centre.y) / 2};
        return {{one_active[0].rep, two_active[near].rep, one_active[1].rep, two_active[1 - near].rep, length_of(mid_a, mid_b)}};
    }
    const std::vector<std::pair<std::size_t, std::size_t>> matched = match_pair_terms(one_active, two_active);
    if (matched.size() < 2) return {};
    std::vector<Point> mids;
    for (const auto& [i, j] : matched)
        mids.push_back({(one_active[i].centre.x + two_active[j].centre.x) / 2, (one_active[i].centre.y + two_active[j].centre.y) / 2});
    const auto is_passive_ref = [](const std::string& ref) {
        return ref.size() >= 2 && (ref[0] == 'R' || ref[0] == 'C') && ref[1] >= '0' && ref[1] <= '9';
    };
    const auto node_is_passive = [&](std::size_t idx) {
        const auto [i, j] = matched[idx];
        return is_passive_ref(one_active[i].part) || is_passive_ref(two_active[j].part);
    };
    std::vector<std::size_t> active_nodes, passive_nodes;
    for (std::size_t idx = 0; idx < matched.size(); ++idx) {
        if (matched.size() >= 3 && node_is_passive(idx)) passive_nodes.push_back(idx);
        else active_nodes.push_back(idx);
    }
    struct SpanEntry {
        PairSpan span;
        bool leaf_passive = false;
        bool same_part = false;
    };
    std::vector<SpanEntry> entries;
    if (active_nodes.size() >= 2 && !passive_nodes.empty()) {
        std::vector<Point> active_mids;
        active_mids.reserve(active_nodes.size());
        for (const std::size_t idx : active_nodes) active_mids.push_back(mids[idx]);
        const std::vector<std::size_t> active_chain = order_matched_chain(active_mids);
        for (std::size_t k = 0; k + 1 < active_chain.size(); ++k) {
            const std::size_t ma = active_nodes[active_chain[k]];
            const std::size_t mb = active_nodes[active_chain[k + 1]];
            const auto [a1, a2] = matched[ma];
            const auto [b1, b2] = matched[mb];
            const double dist = length_of(mids[ma], mids[mb]);
            const bool same_part = !one_active[a1].part.empty() && one_active[a1].part == one_active[b1].part;
            entries.push_back({{one_active[a1].rep, two_active[a2].rep, one_active[b1].rep, two_active[b2].rep, dist},
                               false, same_part});
        }
        for (const std::size_t mp : passive_nodes) {
            std::size_t best_act = active_nodes.front();
            double best_d = length_of(mids[mp], mids[best_act]);
            for (const std::size_t ma : active_nodes) {
                const double d = length_of(mids[mp], mids[ma]);
                if (d < best_d) {
                    best_d = d;
                    best_act = ma;
                }
            }
            const auto [a1, a2] = matched[best_act];
            const auto [b1, b2] = matched[mp];
            const bool same_part = !one_active[a1].part.empty() && one_active[a1].part == one_active[b1].part;
            entries.push_back({{one_active[a1].rep, two_active[a2].rep, one_active[b1].rep, two_active[b2].rep, best_d},
                               true, same_part});
        }
    } else {
        const std::vector<std::size_t> chain = order_matched_chain(mids);
        for (std::size_t k = 0; k + 1 < chain.size(); ++k) {
            const auto [a1, a2] = matched[chain[k]];
            const auto [b1, b2] = matched[chain[k + 1]];
            const double dist = length_of(mids[chain[k]], mids[chain[k + 1]]);
            const bool same_part = !one_active[a1].part.empty() && one_active[a1].part == one_active[b1].part;
            const bool left_leaf_passive = k == 0 && node_is_passive(chain[k]);
            const bool right_leaf_passive = k + 2 == chain.size() && node_is_passive(chain[k + 1]);
            const bool leaf_passive = chain.size() >= 3 && dist <= constants::pair_tap_span.value && (left_leaf_passive || right_leaf_passive);
            entries.push_back({{one_active[a1].rep, two_active[a2].rep, one_active[b1].rep, two_active[b2].rep, dist},
                               leaf_passive, same_part});
        }
    }
    std::stable_sort(entries.begin(), entries.end(), [](const SpanEntry& a, const SpanEntry& b) {
        if (a.same_part != b.same_part) return !a.same_part;
        if (a.leaf_passive != b.leaf_passive) return !a.leaf_passive;
        return a.span.span < b.span.span;
    });
    std::vector<PairSpan> spans;
    spans.reserve(entries.size());
    for (const SpanEntry& e : entries) spans.push_back(e.span);
    return spans;
}

std::size_t pads_named(const Board& board, const Item& pad) {
    if (pad.kind != ItemKind::pad) return 0;
    return static_cast<std::size_t>(std::count_if(board.fixed.begin(), board.fixed.end(), [&](const Item& item) {
        return item.kind == ItemKind::pad && item.owner == pad.owner;
    }));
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
    const std::set<std::size_t> fresh(added.begin(), added.end());
    std::vector<std::size_t> queue;
    std::vector<std::vector<std::size_t>> touching;
    collect_load_graph(world, added, fresh, queue, touching, load);
    if (queue.empty()) return load;
    std::vector<BranchNode> nodes;
    for (const std::size_t id : queue) nodes.push_back(branch_node(board, world.item(id), pads_named(board, world.item(id))));
    if (floor_amps <= 0.0 && std::none_of(nodes.begin(), nodes.end(), [](const BranchNode& node) { return node.fed > 0 || node.drawn > 0; }))
        return load;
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
        eval_load_component(world, queue, touching, nodes, comp, fresh, cluster, floor_amps, load);
    }
    return load;
}

}
