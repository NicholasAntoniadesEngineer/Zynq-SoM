#include "legalize_split_internal.hpp"

namespace schgen {
namespace {

struct DescendAxisGraph {
    std::vector<std::string> nodes;
    std::unordered_map<std::string, int> index;
    std::vector<int> src;
    std::vector<int> dst;
    std::vector<double> cost;
};

struct DescendContext {
    const std::vector<std::string>& names;
    const std::vector<double>& seed_x;
    const std::vector<double>& seed_y;
    const std::vector<std::pair<std::string, std::string>>& hops;
    double som_mid_x;
    double som_mid_y;
    bool has_som;
    bool seed_only;
    double hop_weight;
    double seed_weight;
    QuantizationCounts* counts;
    std::unordered_map<std::string, int> name_index;
    std::unordered_map<std::string, std::pair<double, double>> fixed_of;
    std::unordered_map<std::string, std::pair<double, double>> cent_of;
    std::vector<double> px;
    std::vector<double> py;
    DescendAxisGraph gx;
    DescendAxisGraph gy;

    std::pair<double, double> centroid_xy(const std::string& name) const {
        const auto it = cent_of.find(name);
        return it == cent_of.end() ? std::pair<double, double>{0.0, 0.0}
                                   : it->second;
    }
};

std::vector<double> axis_node_positions(
    const DescendAxisGraph& g,
    const std::unordered_map<std::string, int>& name_index,
    const std::vector<double>& pos) {
    std::vector<double> posv(g.nodes.size(), 0.0);
    for (std::size_t k = 0; k < g.nodes.size(); ++k) {
        if (g.nodes[k] == "#0") {
            posv[k] = 0.0;
            continue;
        }
        const auto it = name_index.find(g.nodes[k]);
        if (it != name_index.end()) {
            posv[k] = pos[static_cast<std::size_t>(it->second)];
        }
    }
    return posv;
}

void collect_hop_pulls(const DescendContext& ctx, const std::string& n,
                       bool axis_x,
                       std::vector<std::pair<double, double>>& pulls) {
    const auto self_c = ctx.centroid_xy(n);
    const double co = axis_x ? self_c.first : self_c.second;
    for (const auto& hop : ctx.hops) {
        const std::string* other = nullptr;
        if (hop.first == n) {
            other = &hop.second;
        } else if (hop.second == n) {
            other = &hop.first;
        }
        if (other == nullptr) {
            continue;
        }
        const auto oit = ctx.name_index.find(*other);
        const auto oc_xy = ctx.centroid_xy(*other);
        const double oc = axis_x ? oc_xy.first : oc_xy.second;
        if (oit != ctx.name_index.end()) {
            const std::size_t oi = static_cast<std::size_t>(oit->second);
            const double op = (axis_x ? ctx.px : ctx.py)[oi];
            pulls.emplace_back(ctx.hop_weight, op + oc - co);
        } else if (const auto fit = ctx.fixed_of.find(*other); fit != ctx.fixed_of.end()) {
            const auto& fp = fit->second;
            pulls.emplace_back(
                ctx.hop_weight,
                (axis_x ? fp.first : fp.second) + oc - co);
        } else if (*other == "@som" && ctx.has_som) {
            pulls.emplace_back(
                ctx.hop_weight,
                (axis_x ? ctx.som_mid_x : ctx.som_mid_y) - co);
        }
    }
}

double descend_node_axis(DescendContext& ctx, std::size_t ni, bool axis_x) {
    const std::string& n = ctx.names[ni];
    auto& pos = axis_x ? ctx.px : ctx.py;
    const auto& g = axis_x ? ctx.gx : ctx.gy;
    const std::vector<double> posv = axis_node_positions(g, ctx.name_index, pos);
    const auto nit = g.index.find(n);
    if (nit == g.index.end()) {
        return 0.0;
    }
    const auto bounds = constraint_bounds(nit->second, g.src, g.dst, g.cost, posv);
    const double lo = bounds.first;
    const double hi = bounds.second;
    if (lo > hi) {
        return 0.0;
    }
    std::vector<std::pair<double, double>> pulls;
    if (!ctx.seed_only) {
        collect_hop_pulls(ctx, n, axis_x, pulls);
    }
    pulls.emplace_back(ctx.seed_only ? 1.0 : ctx.seed_weight,
                       axis_x ? ctx.seed_x[ni] : ctx.seed_y[ni]);
    const double best = weighted_median(pulls);
    if (ctx.counts) checked_quantization_add(*ctx.counts, "legalize_pose_quantum");
    double q = legalize_pose_quantum(best);
    q = std::max(lo, std::min(q, hi));
    const double old = pos[ni];
    if (std::fabs(q - old) > 1e-12) {
        pos[ni] = q;
        return std::fabs(q - old);
    }
    return 0.0;
}

}

double weighted_median(const std::vector<std::pair<double, double>>& pulls) {
    if (pulls.empty()) {
        throw std::runtime_error("weighted_median: pulls required");
    }
    std::vector<std::pair<double, double>> ordered = pulls;
    std::stable_sort(ordered.begin(), ordered.end(),
                     [](const std::pair<double, double>& a,
                        const std::pair<double, double>& b) {
                         return a.second < b.second;
                     });
    double tot = 0.0;
    for (const auto& p : ordered) {
        tot += p.first;
    }
    double acc = 0.0;
    double best = ordered[0].second;
    for (const auto& p : ordered) {
        acc += p.first;
        if (acc >= tot / 2.0 - 1e-12) {
            best = p.second;
            break;
        }
    }
    return best;
}

bool constraint_edges_ok(const std::vector<int>& src,
                         const std::vector<int>& dst,
                         const std::vector<double>& cost,
                         const std::vector<double>& pos) {
    if (src.size() != dst.size() || src.size() != cost.size()) {
        throw std::runtime_error("constraint_edges_ok: edge arrays required");
    }
    const int n = static_cast<int>(pos.size());
    for (std::size_t i = 0; i < src.size(); ++i) {
        if (src[i] < 0 || dst[i] < 0 || src[i] >= n || dst[i] >= n) {
            throw std::runtime_error("constraint_edges_ok: endpoint out of range");
        }
        const double pu = pos[static_cast<std::size_t>(src[i])];
        const double pv = pos[static_cast<std::size_t>(dst[i])];
        if (pv - pu > cost[i] + 1e-9) {
            return false;
        }
    }
    return true;
}

std::pair<double, double> constraint_bounds(int node,
                                            const std::vector<int>& src,
                                            const std::vector<int>& dst,
                                            const std::vector<double>& cost,
                                            const std::vector<double>& pos) {
    if (src.size() != dst.size() || src.size() != cost.size()) {
        throw std::runtime_error("constraint_bounds: edge arrays required");
    }
    const int n = static_cast<int>(pos.size());
    if (node < 0 || node >= n) {
        throw std::runtime_error("constraint_bounds: node out of range");
    }
    double lo = -std::numeric_limits<double>::infinity();
    double hi = std::numeric_limits<double>::infinity();
    for (std::size_t i = 0; i < src.size(); ++i) {
        if (src[i] < 0 || dst[i] < 0 || src[i] >= n || dst[i] >= n) {
            throw std::runtime_error("constraint_bounds: endpoint out of range");
        }
        if (dst[i] == node && src[i] != node) {
            hi = std::min(hi, pos[static_cast<std::size_t>(src[i])] + cost[i]);
        }
        if (src[i] == node && dst[i] != node) {
            lo = std::max(lo, pos[static_cast<std::size_t>(dst[i])] - cost[i]);
        }
    }
    return {lo, hi};
}

std::pair<std::vector<double>, std::vector<double>> legalize_descend_passes(
    const std::vector<std::string>& names,
    const std::vector<double>& pos_x, const std::vector<double>& pos_y,
    const std::vector<double>& seed_x, const std::vector<double>& seed_y,
    const std::vector<NamedEdge>& edges_x,
    const std::vector<NamedEdge>& edges_y,
    const std::vector<std::pair<std::string, std::string>>& hops,
    const std::vector<std::pair<std::string, std::pair<double, double>>>&
        cent_off,
    const std::vector<std::pair<std::string, std::pair<double, double>>>&
        fixed_poses,
    double som_mid_x, double som_mid_y, bool has_som, bool seed_only,
    double hop_weight, double seed_weight, int median_passes) {
    return legalize_descend_passes_accounted(names, pos_x, pos_y, seed_x, seed_y,
        edges_x, edges_y, hops, cent_off, fixed_poses, som_mid_x, som_mid_y, has_som,
        seed_only, hop_weight, seed_weight, median_passes, nullptr);
}

std::pair<std::vector<double>, std::vector<double>> legalize_descend_passes_accounted(
    const std::vector<std::string>& names,
    const std::vector<double>& pos_x, const std::vector<double>& pos_y,
    const std::vector<double>& seed_x, const std::vector<double>& seed_y,
    const std::vector<NamedEdge>& edges_x, const std::vector<NamedEdge>& edges_y,
    const std::vector<std::pair<std::string, std::string>>& hops,
    const std::vector<std::pair<std::string, std::pair<double, double>>>& cent_off,
    const std::vector<std::pair<std::string, std::pair<double, double>>>& fixed_poses,
    double som_mid_x, double som_mid_y, bool has_som, bool seed_only,
    double hop_weight, double seed_weight, int median_passes, QuantizationCounts* counts) {
    if (names.size() != pos_x.size() || names.size() != pos_y.size()
        || names.size() != seed_x.size() || names.size() != seed_y.size()) {
        throw std::runtime_error(
            "legalize_descend_passes: name arrays required same length");
    }
    if (median_passes <= 0) {
        throw std::runtime_error(
            "legalize_descend_passes: median_passes required");
    }
    DescendContext ctx{names, seed_x, seed_y, hops, som_mid_x, som_mid_y,
                       has_som, seed_only, hop_weight, seed_weight, counts,
                       {}, {}, {}, pos_x, pos_y, {}, {}};
    for (std::size_t i = 0; i < names.size(); ++i) {
        ctx.name_index[names[i]] = static_cast<int>(i);
    }
    for (const auto& f : fixed_poses) {
        ctx.fixed_of[f.first] = f.second;
    }
    for (const auto& c : cent_off) {
        ctx.cent_of[c.first] = c.second;
    }
    legalize_detail::collect_nodes(edges_x, names, &ctx.gx.nodes, &ctx.gx.index);
    legalize_detail::collect_nodes(edges_y, names, &ctx.gy.nodes, &ctx.gy.index);
    legalize_detail::edges_to_arrays(edges_x, ctx.gx.index, &ctx.gx.src, &ctx.gx.dst, &ctx.gx.cost);
    legalize_detail::edges_to_arrays(edges_y, ctx.gy.index, &ctx.gy.src, &ctx.gy.dst, &ctx.gy.cost);
    for (int pass = 0; pass < median_passes; ++pass) {
        double moved = 0.0;
        for (std::size_t ni = 0; ni < names.size(); ++ni) {
            moved = std::max(moved, descend_node_axis(ctx, ni, true));
            moved = std::max(moved, descend_node_axis(ctx, ni, false));
        }
        if (moved <= 1e-9) {
            break;
        }
    }
    return {ctx.px, ctx.py};
}

}
