#include "legalize_split_internal.hpp"

namespace schgen {
namespace legalize_detail {

std::string pair_key(const std::string& a, const std::string& b) {
    if (a <= b) {
        return a + '\x1f' + b;
    }
    return b + '\x1f' + a;
}

void collect_nodes(const std::vector<NamedEdge>& edges,
                   const std::vector<std::string>& names,
                   std::vector<std::string>* nodes,
                   std::unordered_map<std::string, int>* index) {
    auto add = [&](const std::string& name) {
        if (index->find(name) != index->end()) {
            return;
        }
        (*index)[name] = static_cast<int>(nodes->size());
        nodes->push_back(name);
    };
    add("#0");
    for (const std::string& name : names) {
        add(name);
    }
    for (const NamedEdge& e : edges) {
        add(e.src);
        add(e.dst);
    }
}

void edges_to_arrays(const std::vector<NamedEdge>& edges,
                     const std::unordered_map<std::string, int>& index,
                     std::vector<int>* src, std::vector<int>* dst,
                     std::vector<double>* cost) {
    src->clear();
    dst->clear();
    cost->clear();
    src->reserve(edges.size());
    dst->reserve(edges.size());
    cost->reserve(edges.size());
    for (const NamedEdge& e : edges) {
        src->push_back(index.at(e.src));
        dst->push_back(index.at(e.dst));
        cost->push_back(e.cost);
    }
}

}

namespace {

void validate_bellman_inputs(std::size_t node_count,
                             const std::vector<int>& src,
                             const std::vector<int>& dst,
                             const std::vector<double>& cost) {
    if (src.size() != dst.size() || src.size() != cost.size()) {
        throw std::runtime_error("bellman_ford: edge arrays required same length");
    }
    if (node_count == 0) {
        throw std::runtime_error("bellman_ford: node_count required");
    }
    const int n = static_cast<int>(node_count);
    const int ecount = static_cast<int>(src.size());
    for (int i = 0; i < ecount; ++i) {
        if (src[i] < 0 || dst[i] < 0 || src[i] >= n || dst[i] >= n) {
            throw std::runtime_error("bellman_ford: edge endpoint out of range");
        }
    }
}

std::vector<int> walk_negative_cycle(int n, int last,
                                     const std::vector<int>& pred_node,
                                     const std::vector<int>& pred_edge) {
    if (last < 0) {
        throw std::runtime_error("bellman_ford: relaxed without a last node");
    }
    int node = last;
    for (int i = 0; i < n; ++i) {
        const int prev = pred_node[static_cast<std::size_t>(node)];
        if (prev < 0) {
            throw std::runtime_error("bellman_ford: predecessor missing");
        }
        node = prev;
    }
    std::vector<int> tags;
    const int start = node;
    while (true) {
        const int prev = pred_node[static_cast<std::size_t>(node)];
        const int edge = pred_edge[static_cast<std::size_t>(node)];
        if (prev < 0 || edge < 0) {
            throw std::runtime_error("bellman_ford: cycle walk broke");
        }
        tags.push_back(edge);
        node = prev;
        if (node == start || static_cast<int>(tags.size()) > n + 1) {
            break;
        }
    }
    return tags;
}

void append_sep_wall_edge(
    bool axis_x, int si, const SepSpec& s,
    const std::unordered_map<std::string, double>& size_of,
    const std::unordered_map<std::string, Box4>& frect,
    std::vector<WallSepEdge>& out) {
    const bool lo_f = !s.lo.empty() && s.lo[0] == '#';
    const bool hi_f = !s.hi.empty() && s.hi[0] == '#';
    if (lo_f && hi_f) {
        return;
    }
    if (lo_f) {
        const auto it = frect.find(s.lo.substr(1));
        if (it == frect.end()) {
            throw std::runtime_error("wall_sep_edges: fixed lo missing");
        }
        const double hi = axis_x ? it->second.x1 : it->second.y1;
        out.push_back(WallSepEdge{s.hi, "#0", -(hi + s.gap), "sep", si, ""});
        return;
    }
    if (hi_f) {
        const auto it = frect.find(s.hi.substr(1));
        if (it == frect.end()) {
            throw std::runtime_error("wall_sep_edges: fixed hi missing");
        }
        const auto sz = size_of.find(s.lo);
        if (sz == size_of.end()) {
            throw std::runtime_error("wall_sep_edges: movable lo missing");
        }
        const double lo = axis_x ? it->second.x0 : it->second.y0;
        out.push_back(WallSepEdge{"#0", s.lo, lo - s.gap - sz->second, "sep",
                                  si, ""});
        return;
    }
    const auto sz = size_of.find(s.lo);
    if (sz == size_of.end()) {
        throw std::runtime_error("wall_sep_edges: movable pair missing");
    }
    out.push_back(WallSepEdge{s.hi, s.lo, -(sz->second + s.gap), "sep",
                              si, ""});
}

double box_c0(const Box4& b, bool use_x) { return use_x ? b.x0 : b.y0; }
double box_c1(const Box4& b, bool use_x) { return use_x ? b.x1 : b.y1; }

double required_pose_coord(const std::optional<std::pair<double, double>>& pose,
                           bool use_x) {
    if (!pose.has_value()) {
        throw std::runtime_error("near_max_edges: fixed pose required");
    }
    return use_x ? pose->first : pose->second;
}

std::vector<NearMaxEdge> near_max_envelope_edges(
    const std::string& subject, const std::string& target, double bound,
    bool axis_x, const Box4& hull_s, const Box4& hull_g,
    bool s_movable, bool g_movable,
    const std::optional<std::pair<double, double>>& pose_s,
    const std::optional<std::pair<double, double>>& pose_g) {
    std::vector<NearMaxEdge> out;
    const double forward = bound + box_c1(hull_s, axis_x) - box_c0(hull_g, axis_x);
    const double backward = bound + box_c1(hull_g, axis_x) - box_c0(hull_s, axis_x);
    if (s_movable && g_movable) {
        out.push_back({subject, target, forward, false});
        out.push_back({target, subject, backward, false});
    } else if (s_movable) {
        const double f = required_pose_coord(pose_g, axis_x);
        out.push_back({subject, "#0", forward - f, false});
        out.push_back({"#0", subject, backward + f, false});
    } else {
        const double f = required_pose_coord(pose_s, axis_x);
        out.push_back({"#0", target, forward + f, false});
        out.push_back({target, "#0", backward - f, false});
    }
    return out;
}

std::vector<NearMaxEdge> near_max_perp_edges(
    const std::string& subject, const std::string& target, bool dom_x,
    const Box4& hull_s, const Box4& hull_g, bool s_movable, bool g_movable,
    const std::optional<std::pair<double, double>>& pose_s,
    const std::optional<std::pair<double, double>>& pose_g) {
    std::vector<NearMaxEdge> out;
    const bool perp_x = !dom_x;
    const double a0 = box_c0(hull_s, perp_x);
    const double a2 = box_c1(hull_s, perp_x);
    const double b0 = box_c0(hull_g, perp_x);
    const double b2 = box_c1(hull_g, perp_x);
    if (s_movable && g_movable) {
        out.push_back(NearMaxEdge{subject, target, a2 - b0, true});
        out.push_back(NearMaxEdge{target, subject, b2 - a0, true});
    } else if (s_movable) {
        const double f = required_pose_coord(pose_g, perp_x);
        out.push_back(NearMaxEdge{subject, "#0", -(f + b0 - a2), true});
        out.push_back(NearMaxEdge{"#0", subject, f + b2 - a0, true});
    } else {
        const double f = required_pose_coord(pose_s, perp_x);
        out.push_back(NearMaxEdge{target, "#0", -(f + a0 - b2), true});
        out.push_back(NearMaxEdge{"#0", target, f + a2 - b0, true});
    }
    return out;
}

}

BellmanResult bellman_ford(std::size_t node_count,
                           const std::vector<int>& src,
                           const std::vector<int>& dst,
                           const std::vector<double>& cost) {
    validate_bellman_inputs(node_count, src, dst, cost);
    const int n = static_cast<int>(node_count);
    const int ecount = static_cast<int>(src.size());
    std::vector<double> dist(node_count, 0.0);
    std::vector<int> pred_node(node_count, -1);
    std::vector<int> pred_edge(node_count, -1);
    int last = -1;
    for (int sweep = 0; sweep < n; ++sweep) {
        bool relaxed = false;
        for (int e = 0; e < ecount; ++e) {
            const int u = src[e];
            const int v = dst[e];
            const double c = cost[e];
            if (dist[static_cast<std::size_t>(u)] + c
                < dist[static_cast<std::size_t>(v)] - 1e-12) {
                dist[static_cast<std::size_t>(v)] =
                    dist[static_cast<std::size_t>(u)] + c;
                pred_node[static_cast<std::size_t>(v)] = u;
                pred_edge[static_cast<std::size_t>(v)] = e;
                relaxed = true;
                last = v;
            }
        }
        if (!relaxed) {
            return BellmanResult{true, dist, {}};
        }
    }
    return BellmanResult{false, {}, walk_negative_cycle(n, last, pred_node, pred_edge)};
}

double channel_demand_mm(int n_airwires, int min_nets, double floor_mm,
                         double per_net_mm) {
    if (min_nets <= 0) {
        throw std::runtime_error("channel_demand_mm: min_nets required");
    }
    if (n_airwires < min_nets) {
        return 0.0;
    }
    return floor_mm + per_net_mm * static_cast<double>(n_airwires);
}

std::pair<double, std::string> channel_gap_mm(
    bool near_max_adjacent, int cross_airwire_count, double clear,
    int channel_min_nets, double channel_floor_mm, double channel_per_net_mm) {
    if (channel_min_nets <= 0) {
        throw std::runtime_error("channel_gap_mm: channel_min_nets required");
    }
    if (near_max_adjacent) {
        return {clear, "near_max-adjacency(terminus)"};
    }
    const double channel = channel_demand_mm(
        cross_airwire_count, channel_min_nets, channel_floor_mm,
        channel_per_net_mm);
    if (channel > clear) {
        return {channel,
                "D13-channel(" + std::to_string(cross_airwire_count)
                    + " nets)"};
    }
    return {clear, "CLEAR"};
}

namespace {

std::unordered_map<std::string, int> build_demand_map(
    const std::vector<std::tuple<std::string, std::string, int>>& demand_rows) {
    std::unordered_map<std::string, int> demand_of;
    for (const auto& row : demand_rows) {
        demand_of[legalize_detail::pair_key(std::get<0>(row), std::get<1>(row))] =
            std::get<2>(row);
    }
    return demand_of;
}

BuiltSep make_built_sep(
    const Box4& a_rect, const Box4& b_rect,
    const std::string& a_label, const std::string& b_label,
    const std::string& a_key, const std::string& b_key,
    const std::unordered_set<std::string>& near_of,
    const std::unordered_map<std::string, int>& demand_of,
    double clear, int channel_min_nets, double channel_floor_mm,
    double channel_per_net_mm) {
    const PairAxis axis = pair_axis(a_rect, b_rect);
    const std::string key = legalize_detail::pair_key(a_key, b_key);
    const auto near_it = near_of.find(key);
    const auto demand_it = demand_of.find(key);
    const int count = demand_it == demand_of.end() ? 0 : demand_it->second;
    const auto gap = channel_gap_mm(near_it != near_of.end(), count, clear,
                                    channel_min_nets, channel_floor_mm,
                                    channel_per_net_mm);
    const std::string lo = axis.a_first ? a_label : b_label;
    const std::string hi = axis.a_first ? b_label : a_label;
    return BuiltSep{axis.axis_x ? "x" : "y", lo, hi, gap.first, gap.second, true};
}

}

std::vector<BuiltSep> legalize_build_seps(
    const std::vector<std::string>& names,
    const std::vector<Box4>& seed_rects,
    const std::vector<std::string>& fixed_names,
    const std::vector<Box4>& fixed_rects,
    const std::vector<std::tuple<std::string, std::string, int>>& demand_rows,
    const std::vector<std::pair<std::string, std::string>>& near_max_pairs,
    double clear, int channel_min_nets, double channel_floor_mm,
    double channel_per_net_mm) {
    if (names.size() != seed_rects.size()) {
        throw std::runtime_error(
            "legalize_build_seps: names and seed_rects required same length");
    }
    if (fixed_names.size() != fixed_rects.size()) {
        throw std::runtime_error(
            "legalize_build_seps: fixed_names and fixed_rects required same "
            "length");
    }
    const auto demand_of = build_demand_map(demand_rows);
    std::unordered_set<std::string> near_of;
    for (const auto& pair : near_max_pairs) {
        near_of.insert(legalize_detail::pair_key(pair.first, pair.second));
    }
    std::vector<std::size_t> fixed_order(fixed_names.size());
    for (std::size_t i = 0; i < fixed_order.size(); ++i) {
        fixed_order[i] = i;
    }
    std::sort(fixed_order.begin(), fixed_order.end(),
              [&](std::size_t a, std::size_t b) {
                  return fixed_names[a] < fixed_names[b];
              });
    std::vector<BuiltSep> seps;
    for (std::size_t i = 0; i < names.size(); ++i) {
        for (std::size_t j = i + 1; j < names.size(); ++j) {
            seps.push_back(make_built_sep(
                seed_rects[i], seed_rects[j], names[i], names[j],
                names[i], names[j], near_of, demand_of, clear,
                channel_min_nets, channel_floor_mm, channel_per_net_mm));
        }
        for (std::size_t fi : fixed_order) {
            const std::string tagged = "#" + fixed_names[fi];
            seps.push_back(make_built_sep(
                seed_rects[i], fixed_rects[fi], names[i], tagged,
                names[i], fixed_names[fi], near_of, demand_of, clear,
                channel_min_nets, channel_floor_mm, channel_per_net_mm));
        }
    }
    return seps;
}

std::vector<WallSepEdge> wall_sep_edges(
    bool axis_x, const std::vector<std::string>& names,
    const std::vector<double>& sizes, double span, double clear,
    const std::vector<SepSpec>& seps,
    const std::vector<std::pair<std::string, Box4>>& frects) {
    if (names.size() != sizes.size()) {
        throw std::runtime_error("wall_sep_edges: names and sizes required same length");
    }
    std::unordered_map<std::string, double> size_of;
    size_of.reserve(names.size());
    for (std::size_t i = 0; i < names.size(); ++i) {
        size_of[names[i]] = sizes[i];
    }
    std::unordered_map<std::string, Box4> frect;
    frect.reserve(frects.size());
    for (const auto& row : frects) {
        frect[row.first] = row.second;
    }
    std::vector<WallSepEdge> out;
    out.reserve(names.size() * 2 + seps.size());
    for (std::size_t i = 0; i < names.size(); ++i) {
        const std::string& n = names[i];
        const double w = sizes[i];
        out.push_back(WallSepEdge{"#0", n, span - clear - w, "wall-hi", -1, n});
        out.push_back(WallSepEdge{n, "#0", -clear, "wall-lo", -1, n});
    }
    for (int si = 0; si < static_cast<int>(seps.size()); ++si) {
        const SepSpec& s = seps[static_cast<std::size_t>(si)];
        if (s.axis_x != axis_x) {
            continue;
        }
        append_sep_wall_edge(axis_x, si, s, size_of, frect, out);
    }
    return out;
}

std::vector<NearMaxEdge> near_max_edges(
    const std::string& subject, const std::string& target, double bound,
    bool axis_x, const Box4& hull_s, const Box4& hull_g, const Box4& seed_s,
    const Box4& seed_g, bool s_movable, bool g_movable,
    const std::optional<std::pair<double, double>>& pose_s,
    const std::optional<std::pair<double, double>>& pose_g,
    bool distance_envelope) {
    if (bound < 0.0 || (!s_movable && !g_movable)) {
        return {};
    }
    if (distance_envelope) {
        return near_max_envelope_edges(subject, target, bound, axis_x, hull_s, hull_g,
                                       s_movable, g_movable, pose_s, pose_g);
    }
    const PairAxis pa = pair_axis(seed_s, seed_g);
    const bool dom_x = pa.axis_x;
    if (axis_x != dom_x) {
        return near_max_perp_edges(subject, target, dom_x, hull_s, hull_g,
                                   s_movable, g_movable, pose_s, pose_g);
    }
    const std::string& lo = pa.a_first ? subject : target;
    const std::string& hi = pa.a_first ? target : subject;
    const Box4& hlo = pa.a_first ? hull_s : hull_g;
    const Box4& hhi = pa.a_first ? hull_g : hull_s;
    const bool lo_mov = pa.a_first ? s_movable : g_movable;
    const bool hi_mov = pa.a_first ? g_movable : s_movable;
    const auto& pose_lo = pa.a_first ? pose_s : pose_g;
    const auto& pose_hi = pa.a_first ? pose_g : pose_s;
    std::vector<NearMaxEdge> out;
    const double cost = bound + box_c1(hlo, dom_x) - box_c0(hhi, dom_x);
    if (lo_mov && hi_mov) {
        out.push_back(NearMaxEdge{lo, hi, cost, false});
    } else if (lo_mov) {
        const double f = required_pose_coord(pose_hi, dom_x);
        out.push_back(NearMaxEdge{
            lo, "#0", -(f + box_c0(hhi, dom_x) - bound - box_c1(hlo, dom_x)),
            false});
    } else {
        const double f = required_pose_coord(pose_lo, dom_x);
        out.push_back(NearMaxEdge{
            "#0", hi, f + box_c1(hlo, dom_x) + bound - box_c0(hhi, dom_x), false});
    }
    return out;
}

}
