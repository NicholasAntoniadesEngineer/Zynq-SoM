#include "pack_split_internal.hpp"

namespace schgen {
namespace {

struct EscapeAttach {
    double u = 0.0;
    std::string kind;
    double a = 0.0;
    double b = 0.0;
    std::string pad;
};

int attach_kind_rank(const std::string& kind) {
    if (kind == "column") {
        return 0;
    }
    if (kind == "pad") {
        return 1;
    }
    if (kind == "pair") {
        return 2;
    }
    throw std::runtime_error("escape_ladder_plan: unknown attach kind");
}

bool attach_less(const EscapeAttach& left, const EscapeAttach& right) {
    if (left.u != right.u) {
        return left.u < right.u;
    }
    const int left_rank = attach_kind_rank(left.kind);
    const int right_rank = attach_kind_rank(right.kind);
    if (left_rank != right_rank) {
        return left_rank < right_rank;
    }
    if (left.kind == "column") {
        return false;
    }
    if (left.a != right.a) {
        return left.a < right.a;
    }
    if (left.b != right.b) {
        return left.b < right.b;
    }
    return left.pad < right.pad;
}

bool attach_same(const EscapeAttach& left, const EscapeAttach& right) {
    return left.u == right.u && left.kind == right.kind && left.a == right.a
        && left.b == right.b && left.pad == right.pad;
}

std::vector<EscapeAttach> build_escape_attaches(
    const std::vector<std::tuple<double, double, std::string>>& gnd_pads,
    double pitch, double pitch_tol, QuantizationCounts* counts) {
    auto pads = gnd_pads;
    for (auto& pad : pads) {
        std::get<0>(pad) = pack_ladder_coordinate_precision4dp(std::get<0>(pad), counts);
        std::get<1>(pad) = pack_ladder_coordinate_precision4dp(std::get<1>(pad), counts);
    }
    std::sort(pads.begin(), pads.end());
    std::map<double, std::set<double>> cols;
    for (const auto& pad : pads) {
        cols[std::get<0>(pad)].insert(std::get<1>(pad));
    }
    std::vector<double> both_rows;
    for (const auto& col : cols) {
        if (col.second.size() >= 2) {
            both_rows.push_back(col.first);
        }
    }
    std::vector<EscapeAttach> attaches;
    std::set<double> used_cols;
    for (std::size_t i = 0; i + 1 < both_rows.size(); ++i) {
        const double left_u = both_rows[i];
        const double right_u = both_rows[i + 1];
        if (std::abs(right_u - left_u - pitch) < pitch_tol) {
            attaches.push_back(EscapeAttach{
                pack_ladder_coordinate_precision4dp((left_u + right_u) / 2.0, counts),
                "pair", left_u, right_u, ""});
            used_cols.insert(left_u);
            used_cols.insert(right_u);
        }
    }
    for (double col_u : both_rows) {
        if (used_cols.find(col_u) == used_cols.end()) {
            attaches.push_back(EscapeAttach{col_u, "column", col_u, 0.0, ""});
        }
    }
    for (const auto& pad : pads) {
        const double pad_u = std::get<0>(pad);
        if (std::find(both_rows.begin(), both_rows.end(), pad_u) == both_rows.end()) {
            attaches.push_back(EscapeAttach{
                pad_u, "pad", pad_u, std::get<1>(pad), std::get<2>(pad)});
        }
    }
    std::sort(attaches.begin(), attaches.end(), attach_less);
    return attaches;
}

std::vector<EscapeAttach> pick_via_attaches(
    double via_u, const std::vector<EscapeAttach>& attaches) {
    std::vector<EscapeAttach> left;
    std::vector<EscapeAttach> right;
    for (const auto& attach : attaches) {
        if (attach.u <= via_u) {
            left.push_back(attach);
        }
        if (attach.u >= via_u) {
            right.push_back(attach);
        }
    }
    std::vector<EscapeAttach> picks;
    if (!left.empty()) {
        picks.push_back(left.back());
    }
    if (!right.empty()) {
        picks.push_back(right.front());
    }
    if (picks.size() < 2) {
        picks = attaches;
        std::stable_sort(
            picks.begin(), picks.end(),
            [via_u](const EscapeAttach& left_a, const EscapeAttach& right_a) {
                const double left_d = std::abs(left_a.u - via_u);
                const double right_d = std::abs(right_a.u - via_u);
                if (left_d != right_d) {
                    return left_d < right_d;
                }
                return left_a.u < right_a.u;
            });
        if (picks.size() > 2) {
            picks.resize(2);
        }
    }
    return picks;
}

std::vector<EscapeAttach> collect_needed_attaches(
    const std::vector<EscapeAttach>& attaches,
    const std::vector<std::pair<double, double>>& vias) {
    auto via_rows = vias;
    std::sort(via_rows.begin(), via_rows.end(),
              [](const std::pair<double, double>& left,
                 const std::pair<double, double>& right) {
                  return left.first < right.first;
              });
    std::vector<EscapeAttach> needed;
    for (const auto& via : via_rows) {
        for (const auto& pick : pick_via_attaches(via.first, attaches)) {
            const bool seen = std::any_of(
                needed.begin(), needed.end(),
                [&pick](const EscapeAttach& have) { return attach_same(have, pick); });
            if (!seen) {
                needed.push_back(pick);
            }
        }
    }
    std::sort(needed.begin(), needed.end(), attach_less);
    return needed;
}

std::vector<EscapeLadderSeg> build_escape_stubs(
    const std::vector<EscapeAttach>& needed,
    const std::vector<std::pair<double, double>>& vias, double row_v,
    double stub_w_pair, double stub_w_single) {
    std::vector<EscapeLadderSeg> stub_segs;
    for (const auto& attach : needed) {
        EscapeLadderSeg seg;
        if (attach.kind == "pair") {
            seg = {attach.u, -row_v, attach.u, row_v, stub_w_pair, "stub_pair"};
        } else if (attach.kind == "column") {
            seg = {attach.u, -row_v, attach.u, row_v, stub_w_single, "stub_column"};
        } else {
            seg = {attach.a, std::copysign(row_v, attach.b), attach.a, 0.0,
                   stub_w_single, "stub_pad"};
        }
        stub_segs.push_back(std::move(seg));
    }
    for (const auto& via : vias) {
        if (std::abs(via.second) > 1e-9) {
            stub_segs.push_back(EscapeLadderSeg{
                via.first, 0.0, via.first, via.second, stub_w_single, "stub_via"});
        }
    }
    return stub_segs;
}

EscapeLadderSeg build_escape_spine(
    const std::vector<EscapeAttach>& needed,
    const std::vector<std::pair<double, double>>& vias, double spine_w) {
    std::vector<double> attach_us;
    attach_us.reserve(needed.size() + vias.size());
    for (const auto& attach : needed) {
        attach_us.push_back(attach.u);
    }
    for (const auto& via : vias) {
        attach_us.push_back(via.first);
    }
    if (attach_us.empty()) {
        throw std::runtime_error("escape_ladder_plan: spine span required");
    }
    EscapeLadderSeg spine;
    spine.ax = *std::min_element(attach_us.begin(), attach_us.end());
    spine.ay = 0.0;
    spine.bx = *std::max_element(attach_us.begin(), attach_us.end());
    spine.by = 0.0;
    spine.w = spine_w;
    spine.role = "spine";
    return spine;
}

using LadderVia = std::tuple<double, double, double>;
using LadderSeg = std::tuple<double, double, double, double, double, std::string>;

int escape_find(std::vector<int>& parent, int index) {
    while (parent[static_cast<std::size_t>(index)] != index) {
        const int grand =
            parent[static_cast<std::size_t>(
                parent[static_cast<std::size_t>(index)])];
        parent[static_cast<std::size_t>(index)] = grand;
        index = grand;
    }
    return index;
}

void escape_union(std::vector<int>& parent, int left, int right) {
    parent[static_cast<std::size_t>(escape_find(parent, left))] =
        escape_find(parent, right);
}

Box4 escape_pad_box(double pad_u, double pad_v, double half_w, double half_h) {
    return Box4{pad_u - half_w, pad_v - half_h, pad_u + half_w,
                pad_v + half_h};
}

bool seg_seg_touch(const LadderSeg& left, const LadderSeg& right) {
    const double hw = std::get<4>(right) / 2.0;
    const Box4 box{
        std::min(std::get<0>(right), std::get<2>(right)) - hw,
        std::min(std::get<1>(right), std::get<3>(right)) - hw,
        std::max(std::get<0>(right), std::get<2>(right)) + hw,
        std::max(std::get<1>(right), std::get<3>(right)) + hw};
    return seg_box_dist(std::get<0>(left), std::get<1>(left),
                        std::get<2>(left), std::get<3>(left), box)
        <= std::get<4>(left) / 2.0 + 1e-9;
}

bool via_seg_touch(const LadderVia& via, const LadderSeg& seg) {
    const Box4 box{std::get<0>(via), std::get<1>(via),
                   std::get<0>(via), std::get<1>(via)};
    return seg_box_dist(std::get<0>(seg), std::get<1>(seg),
                        std::get<2>(seg), std::get<3>(seg), box)
        <= std::get<4>(seg) / 2.0 + std::get<2>(via) / 2.0 + 1e-9;
}

bool escape_nodes_touch(
    int left_kind, std::size_t left_idx, int right_kind, std::size_t right_idx,
    const std::vector<LadderVia>& vias,
    const std::vector<LadderSeg>& segs,
    const std::vector<std::pair<double, double>>& pads,
    double half_w, double half_h) {
    if (left_kind > right_kind) {
        return escape_nodes_touch(right_kind, right_idx, left_kind, left_idx,
                                  vias, segs, pads, half_w, half_h);
    }
    if (left_kind == 1 && right_kind == 1) {
        return seg_seg_touch(segs[left_idx], segs[right_idx]);
    }
    if (left_kind == 0 && right_kind == 1) {
        return via_seg_touch(vias[left_idx], segs[right_idx]);
    }
    if (left_kind == 1 && right_kind == 2) {
        const auto& seg = segs[left_idx];
        const auto& pad = pads[right_idx];
        return seg_box_dist(std::get<0>(seg), std::get<1>(seg),
                            std::get<2>(seg), std::get<3>(seg),
                            escape_pad_box(pad.first, pad.second, half_w, half_h))
            <= std::get<4>(seg) / 2.0 + 1e-9;
    }
    if (left_kind == 0 && right_kind == 2) {
        const auto& via = vias[left_idx];
        const auto& pad = pads[right_idx];
        return point_box_dist(std::get<0>(via), std::get<1>(via),
                              escape_pad_box(pad.first, pad.second, half_w, half_h))
            <= std::get<2>(via) / 2.0 + 1e-9;
    }
    if (left_kind == 0 && right_kind == 0) {
        const auto& left = vias[left_idx];
        const auto& right = vias[right_idx];
        return std::hypot(std::get<0>(left) - std::get<0>(right),
                          std::get<1>(left) - std::get<1>(right))
            <= (std::get<2>(left) + std::get<2>(right)) / 2.0 + 1e-9;
    }
    return false;
}

}

std::vector<EscapeLadderSeg> escape_ladder_plan(
    const std::vector<std::tuple<double, double, std::string>>& gnd_pads,
    const std::vector<std::pair<double, double>>& vias, double pitch,
    double pitch_tol, double row_v, double stub_w_pair,
    double stub_w_single, double spine_w, QuantizationCounts* counts) {
    if (gnd_pads.empty()) {
        throw std::runtime_error("escape_ladder_plan: GND pads required");
    }
    if (vias.empty()) {
        throw std::runtime_error("escape_ladder_plan: vias required");
    }
    if (pitch_tol < 0.0) {
        throw std::runtime_error("escape_ladder_plan: pitch_tol required");
    }
    const auto attaches = build_escape_attaches(gnd_pads, pitch, pitch_tol, counts);
    if (attaches.empty()) {
        throw std::runtime_error("escape_ladder_plan: no GND attach options");
    }
    const auto needed = collect_needed_attaches(attaches, vias);
    auto stub_segs = build_escape_stubs(needed, vias, row_v, stub_w_pair, stub_w_single);
    const auto spine = build_escape_spine(needed, vias, spine_w);
    std::vector<EscapeLadderSeg> segs;
    segs.reserve(1 + stub_segs.size());
    segs.push_back(spine);
    segs.insert(segs.end(), stub_segs.begin(), stub_segs.end());
    return segs;
}

EscapeLadderCheck escape_ladder_connected(
    const std::vector<LadderVia>& vias,
    const std::vector<LadderSeg>& segs,
    const std::vector<std::pair<double, double>>& pads,
    double half_w, double half_h) {
    if (vias.empty()) {
        throw std::runtime_error("escape_ladder_connected: vias required");
    }
    const std::size_t via_count = vias.size();
    const std::size_t seg_count = segs.size();
    const std::size_t pad_count = pads.size();
    const std::size_t node_count = via_count + seg_count + pad_count;
    std::vector<int> kinds;
    std::vector<std::size_t> local;
    kinds.reserve(node_count);
    local.reserve(node_count);
    for (std::size_t i = 0; i < via_count; ++i) {
        kinds.push_back(0);
        local.push_back(i);
    }
    for (std::size_t i = 0; i < seg_count; ++i) {
        kinds.push_back(1);
        local.push_back(i);
    }
    for (std::size_t i = 0; i < pad_count; ++i) {
        kinds.push_back(2);
        local.push_back(i);
    }
    std::vector<int> parent(node_count);
    std::iota(parent.begin(), parent.end(), 0);
    for (std::size_t i = 0; i < node_count; ++i) {
        for (std::size_t j = i + 1; j < node_count; ++j) {
            if (escape_nodes_touch(kinds[i], local[i], kinds[j], local[j],
                                   vias, segs, pads, half_w, half_h)) {
                escape_union(parent, static_cast<int>(i), static_cast<int>(j));
            }
        }
    }
    std::set<int> via_seg_roots;
    for (std::size_t i = 0; i < via_count + seg_count; ++i) {
        via_seg_roots.insert(escape_find(parent, static_cast<int>(i)));
    }
    int pad_stubs = 0;
    for (const auto& seg : segs) {
        const std::string& role = std::get<5>(seg);
        if (role == "stub_pair" || role == "stub_column" || role == "stub_pad") {
            pad_stubs += 1;
        }
    }
    return EscapeLadderCheck{static_cast<int>(via_seg_roots.size()), pad_stubs};
}

}
