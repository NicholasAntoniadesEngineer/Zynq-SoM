#include "pack_split_internal.hpp"

namespace schgen {
namespace {

using ClusterMember = std::tuple<std::string, double, double>;

int fan_cross_count(const std::vector<std::vector<std::vector<Seg2>>>& segs,
                    const std::vector<int>& assign) {
    std::vector<Seg2> flat;
    for (std::size_t i = 0; i < assign.size(); ++i) {
        const int slot = assign[i];
        if (slot < 0 || static_cast<std::size_t>(slot) >= segs[i].size()) {
            throw std::runtime_error("reorder_cluster_assign: slot");
        }
        const auto& row = segs[i][static_cast<std::size_t>(slot)];
        flat.insert(flat.end(), row.begin(), row.end());
    }
    int n = 0;
    for (std::size_t a = 0; a < flat.size(); ++a) {
        for (std::size_t b = a + 1; b < flat.size(); ++b) {
            if (segments_cross(flat[a].x0, flat[a].y0, flat[a].x1, flat[a].y1,
                               flat[b].x0, flat[b].y0, flat[b].x1, flat[b].y1)) {
                ++n;
            }
        }
    }
    return n;
}

template <typename CoordFn>
void group_axis_clusters(
    const std::vector<ClusterMember>& sorted, double tol,
    const char* axis_tag, CoordFn&& coord_fn,
    std::vector<std::tuple<std::string, std::vector<std::string>>>& clusters,
    std::vector<ClusterMember>* singletons) {
    std::vector<ClusterMember> group;
    auto flush = [&]() {
        if (group.size() > 1) {
            std::vector<std::string> refs;
            refs.reserve(group.size());
            for (const auto& r : group) {
                refs.push_back(std::get<0>(r));
            }
            clusters.emplace_back(axis_tag, std::move(refs));
        } else if (singletons != nullptr && !group.empty()) {
            singletons->insert(singletons->end(), group.begin(), group.end());
        }
        group.clear();
    };
    for (const auto& m : sorted) {
        if (!group.empty() && std::fabs(coord_fn(m) - coord_fn(group[0])) > tol) {
            flush();
        }
        group.push_back(m);
    }
    flush();
}

}

std::vector<std::tuple<double, double, double, double, int, double>>
zone_fanout_members_rows(
    const std::vector<std::tuple<double, double, double, double, double, double,
                                 double, int>>& rows,
    int min_subject_pins,
    const std::vector<std::tuple<int, double>>& need_tiers, double top_need) {
    return zone_fanout_members_rows_accounted(
        rows, min_subject_pins, need_tiers, top_need, nullptr);
}

std::vector<std::tuple<double, double, double, double, int, double>>
zone_fanout_members_rows_accounted(
    const std::vector<std::tuple<double, double, double, double, double, double,
                                 double, int>>& rows,
    int min_subject_pins, const std::vector<std::tuple<int, double>>& need_tiers,
    double top_need, QuantizationCounts* counts) {
    std::vector<std::tuple<double, double, double, double, int, double>> out;
    out.reserve(rows.size());
    for (const auto& row : rows) {
        const double ox = std::get<0>(row);
        const double oy = std::get<1>(row);
        const Box4 rb = turn_box(Box4{std::get<2>(row), std::get<3>(row),
                                      std::get<4>(row), std::get<5>(row)},
                                 std::get<6>(row));
        const int pins = std::get<7>(row);
        if (counts && pins >= min_subject_pins) {
            checked_quantization_add(*counts, "quant_credit");
        }
        const auto* tier = pins >= min_subject_pins
            ? pack_split_detail::find_pin_tier(pins, need_tiers)
            : nullptr;
        const double lim = pins >= min_subject_pins
            ? quant_credit(tier != nullptr ? std::get<1>(*tier) : top_need)
            : 0.0;
        out.emplace_back(ox + rb.x0, oy + rb.y0, ox + rb.x1, oy + rb.y1, pins, lim);
    }
    return out;
}

std::pair<Halo, Halo> zone_fanout_reach(
    double zw, double zh,
    const std::vector<std::tuple<double, double, double, double, int, double>>&
        members,
    int min_subject_pins, QuantizationCounts* counts) {
    double rw = 0.0;
    double re = 0.0;
    double rn = 0.0;
    double rs = 0.0;
    double iw = std::numeric_limits<double>::infinity();
    double ie = std::numeric_limits<double>::infinity();
    double in_n = std::numeric_limits<double>::infinity();
    double is_s = std::numeric_limits<double>::infinity();
    for (const auto& m : members) {
        const double mw = std::get<0>(m);
        const double me = zw - std::get<2>(m);
        const double mn = std::get<1>(m);
        const double ms = zh - std::get<3>(m);
        const int pins = std::get<4>(m);
        const double lim = std::get<5>(m);
        iw = std::min(iw, mw);
        ie = std::min(ie, me);
        in_n = std::min(in_n, mn);
        is_s = std::min(is_s, ms);
        if (pins < min_subject_pins) {
            continue;
        }
        if (mw <= lim) {
            rw = std::max(rw, lim - mw);
        }
        if (me <= lim) {
            re = std::max(re, lim - me);
        }
        if (mn <= lim) {
            rn = std::max(rn, lim - mn);
        }
        if (ms <= lim) {
            rs = std::max(rs, lim - ms);
        }
    }
    if (iw == std::numeric_limits<double>::infinity()) {
        iw = ie = in_n = is_s = 0.0;
    }
    return {
        Halo{pack_fanout_reach_precision4dp(rw, counts),
             pack_fanout_reach_precision4dp(re, counts),
             pack_fanout_reach_precision4dp(rn, counts),
             pack_fanout_reach_precision4dp(rs, counts)},
        Halo{pack_fanout_reach_precision4dp(iw, counts),
             pack_fanout_reach_precision4dp(ie, counts),
             pack_fanout_reach_precision4dp(in_n, counts),
             pack_fanout_reach_precision4dp(is_s, counts)}};
}

ReorderAssign reorder_cluster_assign(
    const std::vector<std::vector<std::vector<Seg2>>>& segs,
    const std::vector<int>& assign0, int sweeps) {
    if (sweeps < 0) {
        throw std::runtime_error("reorder_cluster_assign: sweeps required");
    }
    if (segs.size() != assign0.size()) {
        throw std::runtime_error("reorder_cluster_assign: assign size");
    }
    std::vector<int> assign = assign0;
    const int before = fan_cross_count(segs, assign);
    ReorderAssign out{before, before, assign};
    if (before == 0) {
        return out;
    }
    for (int sweep = 0; sweep < sweeps; ++sweep) {
        bool improved = false;
        for (std::size_t a = 0; a < assign.size(); ++a) {
            for (std::size_t b = a + 1; b < assign.size(); ++b) {
                std::swap(assign[a], assign[b]);
                const int trial = fan_cross_count(segs, assign);
                if (trial < out.best) {
                    out.best = trial;
                    improved = true;
                } else {
                    std::swap(assign[a], assign[b]);
                }
            }
        }
        if (!improved) {
            break;
        }
    }
    out.assign = assign;
    return out;
}

std::vector<std::vector<Seg2>> cluster_slot_segs(
    const std::vector<ClusterMember>& pad_offs,
    const std::vector<std::string>& pad_nets,
    const std::vector<std::pair<double, double>>& slots,
    const std::vector<
        std::tuple<std::string, std::vector<std::pair<double, double>>>>&
        static_pts) {
    if (pad_offs.size() != pad_nets.size()) {
        throw std::runtime_error("cluster_slot_segs: pad/net size mismatch");
    }
    std::unordered_map<std::string, std::vector<std::pair<double, double>>> pts_of;
    for (const auto& row : static_pts) {
        pts_of[std::get<0>(row)] = std::get<1>(row);
    }
    std::vector<std::vector<Seg2>> out;
    out.reserve(slots.size());
    for (const auto& slot : slots) {
        std::vector<Seg2> segs;
        for (std::size_t i = 0; i < pad_offs.size(); ++i) {
            const std::string& net = pad_nets[i];
            if (net.empty()) {
                continue;
            }
            const auto found = pts_of.find(net);
            if (found == pts_of.end() || found->second.empty()) {
                continue;
            }
            const double px = slot.first + std::get<1>(pad_offs[i]);
            const double py = slot.second + std::get<2>(pad_offs[i]);
            const auto tgt = nearest_manhattan(px, py, found->second);
            segs.push_back(Seg2{px, py, tgt.first, tgt.second});
        }
        out.push_back(std::move(segs));
    }
    return out;
}

std::vector<std::tuple<std::string, std::vector<std::string>>>
cluster_interchangeable_rows(
    const std::vector<ClusterMember>& members, double tol_x, double tol_y) {
    auto by_y = members;
    std::stable_sort(by_y.begin(), by_y.end(),
                     [](const auto& a, const auto& b) {
                         if (std::get<2>(a) != std::get<2>(b)) {
                             return std::get<2>(a) < std::get<2>(b);
                         }
                         if (std::get<1>(a) != std::get<1>(b)) {
                             return std::get<1>(a) < std::get<1>(b);
                         }
                         return std::get<0>(a) < std::get<0>(b);
                     });
    std::vector<std::tuple<std::string, std::vector<std::string>>> clusters;
    std::vector<ClusterMember> rest;
    group_axis_clusters(
        by_y, tol_y, "x",
        [](const ClusterMember& m) { return std::get<2>(m); },
        clusters, &rest);
    std::stable_sort(rest.begin(), rest.end(),
                     [](const auto& a, const auto& b) {
                         if (std::get<1>(a) != std::get<1>(b)) {
                             return std::get<1>(a) < std::get<1>(b);
                         }
                         if (std::get<2>(a) != std::get<2>(b)) {
                             return std::get<2>(a) < std::get<2>(b);
                         }
                         return std::get<0>(a) < std::get<0>(b);
                     });
    group_axis_clusters(
        rest, tol_x, "y",
        [](const ClusterMember& m) { return std::get<1>(m); },
        clusters, nullptr);
    return clusters;
}

int inversion_count(
    const std::vector<std::tuple<double, double, std::string>>& pairs) {
    auto sorted = pairs;
    std::stable_sort(sorted.begin(), sorted.end(), [](const auto& left,
                                                      const auto& right) {
        if (std::get<0>(left) != std::get<0>(right)) {
            return std::get<0>(left) < std::get<0>(right);
        }
        return std::get<2>(left) < std::get<2>(right);
    });
    std::vector<double> seq;
    seq.reserve(sorted.size());
    for (const auto& row : sorted) {
        seq.push_back(std::get<1>(row));
    }
    int inversions = 0;
    for (std::size_t i = 0; i < seq.size(); ++i) {
        for (std::size_t j = i + 1; j < seq.size(); ++j) {
            if (seq[i] > seq[j] + 1e-9) {
                ++inversions;
            }
        }
    }
    return inversions;
}

}
