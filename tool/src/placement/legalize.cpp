#include "legalize_split_internal.hpp"

namespace schgen {
namespace {

struct RepairGraph {
    std::vector<WallSepEdge> wall;
    std::vector<NamedEdge> edges;
    std::vector<int> sep_of_edge;
    std::vector<std::string> nodes;
    std::unordered_map<std::string, int> index;
    std::vector<int> src;
    std::vector<int> dst;
    std::vector<double> cost;
};

RepairGraph build_repair_graph(
    bool axis_x, const std::vector<std::string>& names,
    const std::vector<double>& sizes, double span, double clear,
    const std::vector<RepairSep>& seps,
    const std::vector<std::pair<std::string, Box4>>& frects,
    const std::vector<NamedEdge>& extra) {
    std::vector<SepSpec> spec;
    spec.reserve(seps.size());
    for (const auto& sep : seps) {
        spec.push_back(SepSpec{sep.axis_x, sep.lo, sep.hi, sep.gap});
    }
    RepairGraph g;
    g.wall = wall_sep_edges(axis_x, names, sizes, span, clear, spec, frects);
    g.edges.reserve(g.wall.size() + extra.size());
    g.sep_of_edge.reserve(g.wall.size() + extra.size());
    for (const auto& edge : g.wall) {
        g.edges.push_back(NamedEdge{edge.src, edge.dst, edge.cost});
        g.sep_of_edge.push_back(edge.kind == "sep" ? edge.sep_index : -1);
    }
    for (const auto& edge : extra) {
        g.edges.push_back(edge);
        g.sep_of_edge.push_back(-1);
    }
    legalize_detail::collect_nodes(g.edges, names, &g.nodes, &g.index);
    legalize_detail::edges_to_arrays(g.edges, g.index, &g.src, &g.dst, &g.cost);
    return g;
}

std::vector<double> extract_feasible_positions(
    const std::vector<std::string>& names,
    const std::unordered_map<std::string, int>& index,
    const BellmanResult& hit) {
    const auto base_it = index.find("#0");
    if (base_it == index.end()) {
        throw std::runtime_error("legalize_repair_axis: #0 required");
    }
    const double base = hit.dist[static_cast<std::size_t>(base_it->second)];
    std::vector<double> pos(names.size());
    for (std::size_t i = 0; i < names.size(); ++i) {
        const auto nit = index.find(names[i]);
        if (nit == index.end()) {
            throw std::runtime_error(
                "legalize_repair_axis: name missing from graph");
        }
        pos[i] = hit.dist[static_cast<std::size_t>(nit->second)] - base;
    }
    return pos;
}

std::vector<int> collect_eligible_flips(const std::vector<int>& cycle_edges,
                                        const std::vector<int>& sep_of_edge,
                                        const std::vector<RepairSep>& seps) {
    std::vector<int> eligible;
    for (int edge_i : cycle_edges) {
        if (edge_i < 0 || edge_i >= static_cast<int>(sep_of_edge.size())) {
            continue;
        }
        const int sep_i = sep_of_edge[static_cast<std::size_t>(edge_i)];
        if (sep_i < 0 || sep_i >= static_cast<int>(seps.size())) {
            continue;
        }
        if (seps[static_cast<std::size_t>(sep_i)].flippable &&
            std::find(eligible.begin(), eligible.end(), sep_i) == eligible.end()) {
            eligible.push_back(sep_i);
        }
    }
    return eligible;
}

void record_infeasible_cycle(const BellmanResult& hit, const RepairGraph& g,
                             RepairAxisResult& out) {
    for (const int edge_i : hit.cycle_edges) {
        const auto& edge = g.edges.at(static_cast<std::size_t>(edge_i));
        out.infeasible_cycle.push_back({edge.src, edge.dst, edge.cost});
        const auto offset = static_cast<std::size_t>(edge_i);
        out.infeasible_cycle_separations.push_back(g.sep_of_edge.at(offset));
        if (offset >= g.wall.size()) {
            out.infeasible_cycle_origins.push_back(
                "extra[" + std::to_string(offset - g.wall.size()) + "]");
        } else if (g.wall[offset].kind == "sep") {
            const auto& sep = out.seps.at(
                static_cast<std::size_t>(g.wall[offset].sep_index));
            out.infeasible_cycle_origins.push_back(
                "separation " + sep.lo + " -> " + sep.hi);
        } else {
            out.infeasible_cycle_origins.push_back(g.wall[offset].kind);
        }
    }
}

void apply_repair_flip(int sep_i, RepairAxisResult& out) {
    const RepairSep& sep = out.seps[static_cast<std::size_t>(sep_i)];
    out.flips.emplace_back(sep.lo, sep.hi, sep.axis_x);
    RepairSep moved = sep;
    moved.axis_x = !moved.axis_x;
    if (moved.flipped_gap) std::swap(moved.gap, *moved.flipped_gap);
    if (moved.reverse_on_flip) std::swap(moved.lo, moved.hi);
    moved.reverse_on_flip = false;
    moved.flippable = false;
    out.seps.erase(out.seps.begin() + static_cast<std::ptrdiff_t>(sep_i));
    out.seps.push_back(moved);
}

void validate_joint_inputs(
    const std::vector<std::string>& names, const std::vector<double>& widths,
    const std::vector<double>& heights, double board_w, double board_h, double clear,
    const std::vector<std::vector<RepairSep>>& domains,
    const std::vector<std::pair<std::string, Box4>>& fixed,
    const std::vector<NamedEdge>& extra_x, const std::vector<NamedEdge>& extra_y,
    std::size_t max_states) {
    const auto positive = [](double v) { return std::isfinite(v) && v > 0; };
    if (!max_states || max_states > std::numeric_limits<std::size_t>::max() / 2 ||
        names.empty() || names.size() != widths.size() || names.size() != heights.size() ||
        !positive(board_w) || !positive(board_h) || !std::isfinite(clear) || clear < 0)
        throw std::invalid_argument("joint separation search: invalid dimensions or state limit");
    std::set<std::string> movable, entities;
    for (std::size_t i = 0; i < names.size(); ++i) {
        if (names[i].empty() || names[i].front() == '#' || !movable.insert(names[i]).second ||
            !positive(widths[i]) || !positive(heights[i]))
            throw std::invalid_argument("joint separation search: invalid movable");
        entities.insert(names[i]);
    }
    for (const auto& [name, b] : fixed) {
        if (name.empty() || name.front() == '#' || name == "0" || movable.count(name) ||
            !entities.insert("#" + name).second ||
            !std::isfinite(b.x0) || !std::isfinite(b.y0) || !std::isfinite(b.x1) ||
            !std::isfinite(b.y1) || b.x0 > b.x1 || b.y0 > b.y1)
            throw std::invalid_argument("joint separation search: invalid fixed rectangle");
    }
    for (const auto& domain : domains) {
        if (domain.empty()) throw std::invalid_argument("joint separation search: empty domain");
        const auto pair = std::minmax(domain.front().lo, domain.front().hi);
        for (const auto& s : domain) {
            if (s.lo == s.hi || !entities.count(s.lo) || !entities.count(s.hi) ||
                (!movable.count(s.lo) && !movable.count(s.hi)) ||
                std::minmax(s.lo, s.hi) != pair || !std::isfinite(s.gap) ||
                (!s.projected_gap && s.gap < 0))
                throw std::invalid_argument("joint separation search: invalid pair domain");
        }
    }
    for (const auto* edges : {&extra_x, &extra_y})
        for (const auto& e : *edges)
            if (!std::isfinite(e.cost) || (e.src != "#0" && !movable.count(e.src)) ||
                (e.dst != "#0" && !movable.count(e.dst)))
                throw std::invalid_argument("joint separation search: invalid additional edge");
}

struct JointSearchState {
    const std::vector<std::string>& names;
    const std::vector<double>& widths;
    const std::vector<double>& heights;
    double board_w;
    double board_h;
    double clear;
    const std::vector<std::vector<RepairSep>>& domains;
    const std::vector<std::pair<std::string, Box4>>& fixed;
    const std::vector<NamedEdge>& extra_x;
    const std::vector<NamedEdge>& extra_y;
    std::size_t max_states;
    const std::function<bool(const std::vector<std::size_t>&, const std::vector<double>&, const std::vector<double>&)>& qualify;
    JointSeparationResult& out;
    std::vector<std::vector<std::size_t>> queue;
    std::set<std::vector<std::size_t>> seen;
    std::vector<std::vector<int>> unary;
    std::map<std::pair<bool, std::vector<std::size_t>>, RepairAxisResult> axis_cache;

    RepairAxisResult solve_axis(bool axis_x, const std::vector<std::size_t>& choices,
                                const std::vector<RepairSep>& seps) {
        auto key = choices;
        for (std::size_t i = 0; i < seps.size(); ++i)
            if (seps[i].axis_x != axis_x) key[i] = domains[i].size();
        const auto cache_key = std::make_pair(axis_x, std::move(key));
        if (const auto found = axis_cache.find(cache_key); found != axis_cache.end()) {
            ++out.axis_cache_hits;
            auto result = found->second;
            result.seps = seps;
            return result;
        }
        const auto& sizes = axis_x ? widths : heights;
        std::vector<SepSpec> specs;
        specs.reserve(seps.size());
        for (const auto& s : seps) specs.push_back({s.axis_x, s.lo, s.hi, s.gap});
        for (const auto& edge : wall_sep_edges(axis_x, names, sizes, axis_x ? board_w : board_h, clear, specs, fixed))
            if (!std::isfinite(edge.cost)) throw std::overflow_error("joint separation search: nonfinite derived edge");
        ++out.axis_solves;
        auto result = legalize_repair_axis(axis_x, names, sizes, axis_x ? board_w : board_h, clear, seps, fixed,
                                           axis_x ? extra_x : extra_y, 0);
        for (const double p : result.pos)
            if (!std::isfinite(p)) throw std::overflow_error("joint separation search: nonfinite solver position");
        auto cached = result;
        std::vector<RepairSep>{}.swap(cached.seps);
        axis_cache.emplace(cache_key, std::move(cached));
        return result;
    }

    int probe_unary(std::size_t i, std::size_t choice) {
        auto& status = unary[i][choice];
        if (!status && out.domain_probes < max_states) {
            auto s = domains[i][choice];
            s.flippable = false;
            s.flipped_gap.reset();
            s.reverse_on_flip = false;
            const auto& sizes = s.axis_x ? widths : heights;
            for (const auto& edge : wall_sep_edges(s.axis_x, names, sizes, s.axis_x ? board_w : board_h, clear,
                                                   {{s.axis_x, s.lo, s.hi, s.gap}}, fixed))
                if (!std::isfinite(edge.cost)) throw std::overflow_error("joint separation search: nonfinite derived edge");
            ++out.domain_probes;
            const auto single = legalize_repair_axis(s.axis_x, names, sizes, s.axis_x ? board_w : board_h, clear,
                                                     {s}, fixed, s.axis_x ? extra_x : extra_y, 0);
            if (!single.ok && (single.fail != "cycle" || single.infeasible_cycle.empty()))
                throw std::logic_error("joint separation search: missing unary cycle evidence");
            status = single.ok ? 1 : -1;
            if (status < 0) ++out.domain_rejections;
        }
        return status;
    }

    void expand_conflicts(const std::vector<std::size_t>& choices,
                          const std::set<std::size_t>& conflicting) {
        for (const auto i : conflicting) {
            if (out.budget_exhausted) break;
            for (std::size_t choice = 0; choice < domains.at(i).size(); ++choice) {
                if (choice == choices[i]) continue;
                auto next = choices;
                next[i] = choice;
                if (seen.count(next)) continue;
                if (probe_unary(i, choice) < 0) continue;
                if (out.generated == max_states) {
                    out.budget_exhausted = true;
                    break;
                }
                seen.insert(next);
                queue.push_back(std::move(next));
                ++out.generated;
            }
        }
    }

    void run() {
        queue.emplace_back(domains.size(), 0);
        seen.insert(queue.front());
        out.generated = 1;
        for (const auto& domain : domains) unary.emplace_back(domain.size(), 0);
        for (std::size_t head = 0; head < queue.size(); ++head) {
            const auto choices = queue[head];
            ++out.visited;
            std::vector<RepairSep> seps;
            seps.reserve(domains.size());
            for (std::size_t i = 0; i < domains.size(); ++i) {
                auto s = domains[i][choices[i]];
                s.flippable = false;
                s.flipped_gap.reset();
                s.reverse_on_flip = false;
                seps.push_back(std::move(s));
            }
            auto x = solve_axis(true, choices, seps);
            RepairAxisResult y;
            if (x.ok) y = solve_axis(false, choices, seps);
            std::set<std::size_t> conflicting;
            if (x.ok && y.ok) {
                bool accepted = true;
                if (qualify) {
                    ++out.qualifications;
                    accepted = qualify(choices, x.pos, y.pos);
                }
                if (accepted) {
                    out.ok = true;
                    out.choices = choices;
                    out.x = std::move(x.pos);
                    out.y = std::move(y.pos);
                    return;
                }
                ++out.qualification_rejections;
                for (std::size_t i = 0; i < domains.size(); ++i) conflicting.insert(i);
            } else {
                const auto& failed = x.ok ? y : x;
                if (failed.fail != "cycle" || failed.infeasible_cycle_separations.empty())
                    throw std::logic_error("joint separation search: missing actual cycle evidence");
                for (const int index : failed.infeasible_cycle_separations)
                    if (index >= 0) conflicting.insert(static_cast<std::size_t>(index));
            }
            if (!out.budget_exhausted) expand_conflicts(choices, conflicting);
        }
        out.complete = !out.budget_exhausted;
    }
};

}

RepairAxisResult legalize_repair_axis(
    bool axis_x, const std::vector<std::string>& names,
    const std::vector<double>& sizes, double span, double clear,
    const std::vector<RepairSep>& seps_in,
    const std::vector<std::pair<std::string, Box4>>& frects,
    const std::vector<NamedEdge>& extra, int repair_max,
    const std::vector<std::size_t>& choice_path) {
    if (names.size() != sizes.size()) {
        throw std::runtime_error(
            "legalize_repair_axis: names and sizes required same length");
    }
    if (repair_max < 0) {
        throw std::runtime_error("legalize_repair_axis: repair_max required");
    }
    RepairAxisResult out;
    out.seps = seps_in;
    for (const auto& sep : out.seps)
        if (sep.flipped_gap && (!std::isfinite(*sep.flipped_gap) || (!sep.projected_gap && *sep.flipped_gap < 0)))
            throw std::runtime_error("legalize_repair_axis: invalid flipped separation gap");
    for (int rep = 0; rep <= repair_max; ++rep) {
        const RepairGraph g = build_repair_graph(axis_x, names, sizes, span, clear, out.seps, frects, extra);
        const BellmanResult hit = bellman_ford(g.nodes.size(), g.src, g.dst, g.cost);
        if (hit.feasible) {
            out.pos = extract_feasible_positions(names, g.index, hit);
            out.ok = true;
            return out;
        }
        const std::vector<int> eligible = collect_eligible_flips(hit.cycle_edges, g.sep_of_edge, out.seps);
        if (eligible.empty()) {
            record_infeasible_cycle(hit, g, out);
            out.fail = "cycle";
            return out;
        }
        if (rep == repair_max) {
            out.fail = "exhausted";
            return out;
        }
        const auto step = out.flips.size();
        const auto choice = step < choice_path.size() ? choice_path[step] : std::size_t{0};
        if (choice >= eligible.size())
            throw std::runtime_error("legalize_repair_axis: choice outside cycle alternatives");
        out.choice_counts.push_back(eligible.size());
        apply_repair_flip(eligible[choice], out);
    }
    out.fail = "exhausted";
    return out;
}

JointSeparationResult legalize_joint_separations(
    const std::vector<std::string>& names, const std::vector<double>& widths,
    const std::vector<double>& heights, double board_w, double board_h, double clear,
    const std::vector<std::vector<RepairSep>>& domains,
    const std::vector<std::pair<std::string, Box4>>& fixed,
    const std::vector<NamedEdge>& extra_x, const std::vector<NamedEdge>& extra_y,
    std::size_t max_states, JointSeparationWork* receipt,
    const std::function<bool(const std::vector<std::size_t>&, const std::vector<double>&, const std::vector<double>&)>& qualify) {
    JointSeparationResult out;
    struct WorkReceipt {
        const JointSeparationResult& result;
        JointSeparationWork* target;
        ~WorkReceipt() { if (target) *target = static_cast<const JointSeparationWork&>(result); }
    } work_receipt{out, receipt};
    validate_joint_inputs(names, widths, heights, board_w, board_h, clear, domains, fixed, extra_x, extra_y, max_states);
    JointSearchState state{names, widths, heights, board_w, board_h, clear, domains, fixed, extra_x, extra_y, max_states, qualify, out, {}, {}, {}, {}};
    state.run();
    return out;
}

}
