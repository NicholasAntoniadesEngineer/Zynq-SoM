#include "schgen/occupancy.hpp"

#include "schgen/quantize.hpp"
#include "schgen/occupancy_precision.hpp"
#include "occupancy_axis_order_internal.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <deque>
#include <limits>
#include <functional>
#include <stdexcept>
#include <string>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace schgen {
namespace {

int axis_ia(char axis) {
    switch (axis) {
        case 'W': return 0;
        case 'E': return 1;
        case 'N': return 2;
        case 'S': return 3;
        default:
            throw std::runtime_error("occupancy: unknown fanout axis");
    }
}

int axis_ib(char axis) {
    switch (axis) {
        case 'W': return 1;
        case 'E': return 0;
        case 'N': return 3;
        case 'S': return 2;
        default:
            throw std::runtime_error("occupancy: unknown fanout axis");
    }
}

double halo_at(const Halo& h, int i) {
    switch (i) {
        case 0: return h.w;
        case 1: return h.e;
        case 2: return h.n;
        case 3: return h.s;
        default:
            throw std::runtime_error("occupancy: halo index");
    }
}

bool rect_eq(const Rect& a, const Rect& b) {
    return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h
        && a.reach.w == b.reach.w && a.reach.e == b.reach.e
        && a.reach.n == b.reach.n && a.reach.s == b.reach.s
        && a.inset.w == b.inset.w && a.inset.e == b.inset.e
        && a.inset.n == b.inset.n && a.inset.s == b.inset.s
        && a.mask == b.mask && a.pmask == b.pmask && a.main == b.main;
}

bool is_zero_halo(const Halo& h) noexcept {
    return h.w == 0.0 && h.e == 0.0 && h.n == 0.0 && h.s == 0.0;
}

int fine_bin(double v, const std::array<double, 16>& s) noexcept {
    int b = 0;
    if (v >= s[static_cast<std::size_t>(b + 8)]) b += 8;
    if (v >= s[static_cast<std::size_t>(b + 4)]) b += 4;
    if (v >= s[static_cast<std::size_t>(b + 2)]) b += 2;
    if (v >= s[static_cast<std::size_t>(b + 1)]) b += 1;
    return b;
}

struct HeapNode {
    double d;
    int i;
    int j;
    bool operator>(const HeapNode& o) const {
        if (d != o.d) return d > o.d;
        if (i != o.i) return i > o.i;
        return j > o.j;
    }
};

// A row successor is never earlier than its current head. Replace that head
// with one downward pass instead of doing a pop followed by a push.
class FrontierHeap {
    std::vector<HeapNode> nodes_;
public:
    bool empty() const { return nodes_.empty(); }
    const HeapNode& top() const { return nodes_.front(); }
    void push(HeapNode node) {
        nodes_.push_back(node);
        std::push_heap(nodes_.begin(),nodes_.end(),std::greater<HeapNode>{});
    }
    void pop() {
        std::pop_heap(nodes_.begin(),nodes_.end(),std::greater<HeapNode>{});
        nodes_.pop_back();
    }
    void replace_top(HeapNode node) {
        std::size_t parent=0;
        while(parent<nodes_.size()/2) {
            std::size_t child=parent*2+1;
            if(child+1<nodes_.size()&&nodes_[child]>nodes_[child+1])++child;
            if(!(node>nodes_[child]))break;
            nodes_[parent]=nodes_[child];parent=child;
        }
        nodes_[parent]=node;
    }
};

bool indexed_conflict(double x, double y, double w, double h,
                      const Halo& reach, const Halo& inset, int mask,
                      int parent_mask, bool main, const Rect& r, double clear) {
    if (!occ_pair_active(mask, parent_mask, main, r.mask, r.pmask, r.main))
        return false;
    const char ax = x <= r.x ? 'E' : 'W';
    const char ay = y <= r.y ? 'S' : 'N';
    const double gx = std::max(clear, fanout_sep(reach, inset, r.reach, r.inset, ax));
    const double gy = std::max(clear, fanout_sep(reach, inset, r.reach, r.inset, ay));
    return !boxes_separated(x, y, w, h, r.x, r.y, r.w, r.h, gx, gy);
}

}  // namespace

double py_round(double value, int digits) {
    static_assert(sizeof(double) == sizeof(std::uint64_t) &&
        std::numeric_limits<double>::is_iec559 &&
        std::numeric_limits<double>::digits == 53 &&
        std::numeric_limits<double>::max_exponent == 1024,
        "py_round requires IEEE binary64");
    // CPython 3.11+ round(x, ndigits) uses dtoa mode-3 then strtod:
    // quantize the exact binary value onto 10**-ndigits, half toward even.
    // Binary `value * 10**n` is not that — 11.24955 * 10000 looks like a
    // halfway case in IEEE but the real number sits below the decimal halfway.
    // Geometry kernel, not an arbitrary-precision replacement for Python:
    // support 0..15 digits and at most 2^53 quantized decimal units so both the
    // numerator and 10^digits convert to double exactly before division.
    // Integral doubles need no quantization and are supported at any magnitude.
    // Validate digits even for zero/nonfinite values for a consistent contract.
    if (digits < 0 || digits > 15) {
        throw std::runtime_error("py_round: digits must be in [0, 15]");
    }
    if (!std::isfinite(value) || value == 0) {
        return value;
    }
    const bool negative = std::signbit(value);
    const double magnitude = std::fabs(value);
    // Decode the exact binary rational instead of rounding to test integrality
    // or converting a normalized floating significand to an integer. For a
    // normal value, magnitude = mantissa * 2^(biased_exp-1075); subnormals use
    // their unnormalized fraction coefficient times 2^-1074.
    std::uint64_t encoding = 0;
    std::memcpy(&encoding, &magnitude, sizeof encoding);
    const int biased_exp = static_cast<int>(encoding >> 52);
    std::uint64_t mantissa = encoding & ((std::uint64_t{1} << 52) - 1);
    if (biased_exp >= 1075) return value; // all fraction bits are integral
    if (biased_exp >= 1023 &&
        (mantissa & ((std::uint64_t{1} << (1075 - biased_exp)) - 1)) == 0)
        return value;
    if (biased_exp != 0) mantissa |= std::uint64_t{1} << 52;
    const int binary_exp = biased_exp == 0 ? -1074 : biased_exp - 1075;

    __int128 scaled = mantissa;
    // At most 53 + ceil(log2(5^15)) = 88 bits; no product can overflow.
    for (int i = 0; i < digits; ++i) {
        scaled *= 5;
    }
    const int two_exp = binary_exp + digits;
    __int128 quantized = 0;
    if (two_exp >= 0) {
        // Nonintegral doubles have binary_exp <= -1, hence two_exp <= 14.
        // With the bound above, this left shift stays below 102 bits.
        quantized = scaled << two_exp;
    } else {
        const int shift = -two_exp;
        if (shift >= 120) {
            quantized = 0;
        } else {
            const __int128 whole = scaled >> shift;
            const __int128 remainder = scaled - (whole << shift);
            const __int128 half = (__int128)1 << (shift - 1);
            if (remainder > half || (remainder == half && (whole & 1))) {
                quantized = whole + 1;
            } else {
                quantized = whole;
            }
        }
    }
    if (quantized > (static_cast<__int128>(1) << 53)) {
        throw std::runtime_error("py_round: quantized magnitude exceeds exact kernel range");
    }
    double scale = 1.0;
    for (int i = 0; i < digits; ++i) {
        scale *= 10.0;
    }
    const double out =
        static_cast<double>(quantized) / scale;
    return negative ? -out : out;
}

Halo halo4(const Halo& reach, const Halo& inset) {
    return Halo{
        std::max(reach.w, std::max(-inset.w, 0.0)),
        std::max(reach.e, std::max(-inset.e, 0.0)),
        std::max(reach.n, std::max(-inset.n, 0.0)),
        std::max(reach.s, std::max(-inset.s, 0.0)),
    };
}

bool occ_pair_active(int a_mask, int a_pmask, bool a_main,
                     int b_mask, int b_pmask, bool b_main) {
    if ((a_mask & b_mask) == 0) {
        return false;
    }
    if (a_main && b_main) {
        return true;
    }
    return (a_pmask & b_pmask) == 0;
}

std::pair<double, double> spatial_bounds(double far_ceil, double max_reach,
                                         double clear, double place_clear,
                                         double cable_gap, double need_ceil) {
    return spatial_bounds_accounted(far_ceil, max_reach, clear, place_clear, cable_gap, need_ceil, nullptr);
}
std::pair<double, double> spatial_bounds_accounted(double far_ceil, double max_reach,
    double clear, double place_clear, double cable_gap, double need_ceil, QuantizationCounts* counts) {
    if (counts) checked_quantization_add(*counts, "quant_credit");
    const double reach_floor = occupancy_reach_precision4dp(quant_credit(need_ceil), counts);
    const double reach_bound = std::max(reach_floor, max_reach);
    const double envelope = std::max({clear, place_clear, 2.0 * reach_bound,
                                      cable_gap, far_ceil});
    return {reach_bound, envelope};
}

double fanout_sep(const Halo& a_reach, const Halo& a_inset,
                  const Halo& b_reach, const Halo& b_inset, char axis) {
    const int ia = axis_ia(axis);
    const int ib = axis_ib(axis);
    const double ar = halo_at(a_reach, ia);
    const double br = halo_at(b_reach, ib);
    const double sa = ar > 0.0 ? ar - halo_at(b_inset, ib) : 0.0;
    const double sb = br > 0.0 ? br - halo_at(a_inset, ia) : 0.0;
    return std::max(sa, sb);
}

bool boxes_separated(double ax, double ay, double aw, double ah,
                     double bx, double by, double bw, double bh,
                     double gx, double gy) {
    return ax + aw + gx <= bx || bx + bw + gx <= ax
        || ay + ah + gy <= by || by + bh + gy <= ay;
}

bool cross_edge_fanout_hold(const std::vector<EdgeFanoutBlock>& blocks,
                            double clear) {
    for (std::size_t i = 0; i < blocks.size(); ++i) {
        const EdgeFanoutBlock& a = blocks[i];
        if (a.edge != 'N' && a.edge != 'E' && a.edge != 'S' && a.edge != 'W') {
            throw std::runtime_error(
                "cross_edge_fanout_hold: edge must be N/E/S/W");
        }
        for (std::size_t j = i + 1; j < blocks.size(); ++j) {
            const EdgeFanoutBlock& b = blocks[j];
            if (b.edge != 'N' && b.edge != 'E' && b.edge != 'S'
                && b.edge != 'W') {
                throw std::runtime_error(
                    "cross_edge_fanout_hold: edge must be N/E/S/W");
            }
            if (a.edge == b.edge) {
                continue;
            }
            const double gap_x = std::max(
                clear, fanout_sep(a.reach, a.inset, b.reach, b.inset,
                                  a.x <= b.x ? 'E' : 'W'));
            const double gap_y = std::max(
                clear, fanout_sep(a.reach, a.inset, b.reach, b.inset,
                                  a.y <= b.y ? 'S' : 'N'));
            if (!boxes_separated(a.x, a.y, a.w, a.h, b.x, b.y, b.w, b.h,
                                 gap_x, gap_y)) {
                return false;
            }
        }
    }
    return true;
}

bool edge_run_margin_ok(char edge, double x, double y, double w, double h,
                        double board_w, double board_h, double edge_margin,
                        double overflow_tol) {
    if (edge != 'N' && edge != 'E' && edge != 'S' && edge != 'W') {
        throw std::runtime_error("edge_run_margin_ok: edge must be N/E/S/W");
    }
    const bool vertical = (edge == 'W' || edge == 'E');
    const double near = vertical ? y : x;
    const double span = vertical ? h : w;
    const double dim = vertical ? board_h : board_w;
    return !(near < edge_margin - overflow_tol
             || near + span > dim - edge_margin + overflow_tol);
}

bool edge_runs_margin_ok(
    const std::vector<std::tuple<char, double, double, double, double>>&
        blocks,
    double board_w, double board_h, double edge_margin, double overflow_tol) {
    for (const auto& block : blocks) {
        if (!edge_run_margin_ok(std::get<0>(block), std::get<1>(block),
                                std::get<2>(block), std::get<3>(block),
                                std::get<4>(block), board_w, board_h,
                                edge_margin, overflow_tol)) {
            return false;
        }
    }
    return true;
}

bool pairs_hold(const std::vector<std::vector<Rect>>& groups,
                std::size_t subject_count, double clear) {
    if (subject_count > groups.size()) {
        throw std::runtime_error("pairs_hold: subject_count exceeds groups");
    }
    for (std::size_t i = 0; i < subject_count; ++i) {
        for (std::size_t j = i + 1; j < groups.size(); ++j) {
            for (const Rect& a : groups[i]) {
                for (const Rect& b : groups[j]) {
                    if (!occ_pair_active(a.mask, a.pmask, a.main,
                                         b.mask, b.pmask, b.main)) {
                        continue;
                    }
                    const char ax = a.x <= b.x ? 'E' : 'W';
                    const char ay = a.y <= b.y ? 'S' : 'N';
                    const double gx = std::max(
                        clear, fanout_sep(a.reach, a.inset, b.reach, b.inset,
                                          ax));
                    const double gy = std::max(
                        clear, fanout_sep(a.reach, a.inset, b.reach, b.inset,
                                          ay));
                    if (!boxes_separated(a.x, a.y, a.w, a.h, b.x, b.y, b.w,
                                         b.h, gx, gy)) {
                        return false;
                    }
                }
            }
        }
    }
    return true;
}

std::vector<Rect> pairs_entity(double x, double y, double w, double h,
                               const Halo& reach, const Halo& inset, int mask,
                               const std::vector<Comp>& comps, QuantizationCounts* counts) {
    std::vector<Rect> entity;
    entity.reserve(1 + comps.size());
    Rect main;
    main.x = x;
    main.y = y;
    main.w = w;
    main.h = h;
    main.reach = reach;
    main.inset = inset;
    main.mask = mask;
    main.pmask = mask;
    main.main = true;
    entity.push_back(main);
    for (const Comp& comp : comps) {
        Rect child;
        child.x = occupancy_component_precision4dp(x + comp.dx, counts);
        child.y = occupancy_component_precision4dp(y + comp.dy, counts);
        child.w = comp.w;
        child.h = comp.h;
        child.reach = comp.reach;
        child.inset = comp.inset;
        child.mask = comp.mask;
        child.pmask = mask;
        child.main = false;
        entity.push_back(child);
    }
    return entity;
}

std::vector<std::vector<Rect>> pairs_hold_groups(
    const std::vector<PairsBlock>& interior,
    const std::vector<PairsBlock>& edges, double som_x, double som_y,
    double som_w, double som_h, int som_mask,
    const std::vector<Comp>& som_comps, double board_w, double board_h,
    double mh_corner_ko, int punch_mask, QuantizationCounts* counts) {
    if (mh_corner_ko < 0.0) {
        throw std::runtime_error("pairs_hold_groups: mh_corner_ko required");
    }
    std::vector<std::vector<Rect>> groups;
    groups.reserve(interior.size() + edges.size() + 5);
    for (const PairsBlock& block : interior) {
        groups.push_back(pairs_entity(block.x, block.y, block.w, block.h,
                                      block.reach, block.inset, block.mask,
                                      block.comps, counts));
    }
    for (const PairsBlock& block : edges) {
        groups.push_back(pairs_entity(block.x, block.y, block.w, block.h,
                                      block.reach, block.inset, block.mask,
                                      block.comps, counts));
    }
    const Halo zero{};
    groups.push_back(pairs_entity(som_x, som_y, som_w, som_h, zero, zero,
                                  som_mask, som_comps, counts));
    const std::pair<double, double> corners[4] = {
        {0.0, 0.0},
        {board_w - mh_corner_ko, 0.0},
        {board_w - mh_corner_ko, board_h - mh_corner_ko},
        {0.0, board_h - mh_corner_ko},
    };
    for (const auto& corner : corners) {
        groups.push_back(pairs_entity(corner.first, corner.second,
                                      mh_corner_ko, mh_corner_ko, zero, zero,
                                      punch_mask, {}, counts));
    }
    return groups;
}

bool pairs_hold_from_layout(const std::vector<PairsBlock>& interior,
                            const std::vector<PairsBlock>& edges, double som_x,
                            double som_y, double som_w, double som_h,
                            int som_mask, const std::vector<Comp>& som_comps,
                            double board_w, double board_h,
                            double mh_corner_ko, int punch_mask,
                            double clear, QuantizationCounts* counts) {
    return pairs_hold(pairs_hold_groups(interior, edges, som_x, som_y, som_w,
                                        som_h, som_mask, som_comps, board_w,
                                        board_h, mh_corner_ko, punch_mask, counts),
                      interior.size(), clear);
}

bool quads_overlap(const std::vector<std::pair<double, double>>& a,
                   const std::vector<std::pair<double, double>>& b) {
    if (a.size() < 3 || b.size() < 3) {
        throw std::runtime_error("quads_overlap: each polygon needs 3 points");
    }
    const std::vector<std::pair<double, double>>* polys[2] = {&a, &b};
    for (const auto* poly : polys) {
        const std::size_t n = poly->size();
        for (std::size_t i = 0; i < n; ++i) {
            const double x0 = (*poly)[i].first;
            const double y0 = (*poly)[i].second;
            const double x1 = (*poly)[(i + 1) % n].first;
            const double y1 = (*poly)[(i + 1) % n].second;
            const double nx = y1 - y0;
            const double ny = x0 - x1;
            double pa_min = 0.0;
            double pa_max = 0.0;
            double pb_min = 0.0;
            double pb_max = 0.0;
            for (std::size_t k = 0; k < a.size(); ++k) {
                const double d = a[k].first * nx + a[k].second * ny;
                if (k == 0) {
                    pa_min = pa_max = d;
                } else {
                    pa_min = std::min(pa_min, d);
                    pa_max = std::max(pa_max, d);
                }
            }
            for (std::size_t k = 0; k < b.size(); ++k) {
                const double d = b[k].first * nx + b[k].second * ny;
                if (k == 0) {
                    pb_min = pb_max = d;
                } else {
                    pb_min = std::min(pb_min, d);
                    pb_max = std::max(pb_max, d);
                }
            }
            if (pa_max <= pb_min + 1e-9 || pb_max <= pa_min + 1e-9) {
                return false;
            }
        }
    }
    return true;
}

std::vector<int> stagger_overlap_ranks(
    const std::vector<std::vector<std::pair<double, double>>>& quads) {
    const int n = static_cast<int>(quads.size());
    std::vector<int> parent(n);
    for (int i = 0; i < n; ++i) {
        parent[i] = i;
    }
    auto find = [&](int i) {
        while (parent[i] != i) {
            parent[i] = parent[parent[i]];
            i = parent[i];
        }
        return i;
    };
    for (int i = 0; i < n; ++i) {
        for (int j = i + 1; j < n; ++j) {
            if (quads_overlap(quads[static_cast<std::size_t>(i)],
                              quads[static_cast<std::size_t>(j)])) {
                parent[find(i)] = find(j);
            }
        }
    }
    std::vector<int> ranks(n, 0);
    std::unordered_map<int, int> seen;
    for (int i = 0; i < n; ++i) {
        const int root = find(i);
        const auto hit = seen.find(root);
        if (hit == seen.end()) {
            seen.emplace(root, 0);
            ranks[static_cast<std::size_t>(i)] = 0;
        } else {
            hit->second += 1;
            ranks[static_cast<std::size_t>(i)] = hit->second;
        }
    }
    return ranks;
}

Occupancy::Occupancy(double board_w, double board_h, double clear,
                     double bucket, double reach_bound, double step,
                     double frontier_half)
    : board_w_(board_w),
      board_h_(board_h),
      clear_(clear),
      bucket_(bucket),
      reach_bound_(reach_bound),
      step_(step),
      frontier_half_(frontier_half),
      fine_(std::make_shared<FineGrid>()) {
    init_splits();
}

void Occupancy::init_splits() {
    double bw = (std::isfinite(board_w_) && board_w_ > 0.0) ? board_w_ : 1.0;
    double bh = (std::isfinite(board_h_) && board_h_ > 0.0) ? board_h_ : 1.0;
    double sx = bw / 16.0;
    double sy = bh / 16.0;
    for (int i = 0; i < 16; ++i) {
        split_x_[static_cast<std::size_t>(i)] = static_cast<double>(i) * sx;
        split_y_[static_cast<std::size_t>(i)] = static_cast<double>(i) * sy;
    }
}

void Occupancy::detach_fine() {
    if (!fine_) {
        fine_ = std::make_shared<FineGrid>();
    } else if (fine_.use_count() > 1) {
        fine_ = std::make_shared<FineGrid>(*fine_);
    }
}

Occupancy::BinEntry Occupancy::make_bin_entry(const Rect& r, std::uint32_t idx) const {
    double c_pos = std::max(clear_, 0.0);
    double neg_in = std::max({0.0, -r.inset.w, -r.inset.e, -r.inset.n, -r.inset.s});
    double scale = std::max({std::abs(r.x), std::abs(r.y), std::abs(r.w), std::abs(r.h)});
    double eps = std::max(1e-9, scale * 1e-12);
    double rx0 = std::min(r.x, r.x + r.w);
    double rx1 = std::max(r.x, r.x + r.w);
    double ry0 = std::min(r.y, r.y + r.h);
    double ry1 = std::max(r.y, r.y + r.h);
    return BinEntry{
        rx0 - std::max(r.reach.w, 0.0) - c_pos - neg_in - eps,
        rx1 + std::max(r.reach.e, 0.0) + c_pos + neg_in + eps,
        ry0 - std::max(r.reach.n, 0.0) - c_pos - neg_in - eps,
        ry1 + std::max(r.reach.s, 0.0) + c_pos + neg_in + eps,
        idx, 0};
}

void Occupancy::insert_fine_entry(const Rect& r, std::uint32_t idx) {
    const BinEntry e = make_bin_entry(r, idx);
    const int fx0 = fine_bin(e.bx0, split_x_);
    const int fx1 = fine_bin(e.bx1, split_x_);
    const int fy0 = fine_bin(e.by0, split_y_);
    const int fy1 = fine_bin(e.by1, split_y_);
    for (int fy = fy0; fy <= fy1; ++fy) {
        for (int fx = fx0; fx <= fx1; ++fx) {
            FineCell& cell = fine_->bins[static_cast<std::size_t>(fy * 16 + fx)];
            auto& vec = (r.mask == 1) ? cell.top : (r.mask == 2 ? cell.bot : cell.both);
            vec.push_back(e);
        }
    }
}

void Occupancy::erase_fine_entry(const Rect& r, std::uint32_t idx) {
    const BinEntry e = make_bin_entry(r, idx);
    const int fx0 = fine_bin(e.bx0, split_x_);
    const int fx1 = fine_bin(e.bx1, split_x_);
    const int fy0 = fine_bin(e.by0, split_y_);
    const int fy1 = fine_bin(e.by1, split_y_);
    for (int fy = fy0; fy <= fy1; ++fy) {
        for (int fx = fx0; fx <= fx1; ++fx) {
            FineCell& cell = fine_->bins[static_cast<std::size_t>(fy * 16 + fx)];
            auto& vec = (r.mask == 1) ? cell.top : (r.mask == 2 ? cell.bot : cell.both);
            for (std::size_t k = 0; k < vec.size(); ++k) {
                if (vec[k].idx == idx) {
                    vec.erase(vec.begin() + static_cast<std::ptrdiff_t>(k));
                    break;
                }
            }
        }
    }
}

void Occupancy::compact_storage() {
    std::vector<Rect> next_rects;
    next_rects.reserve(live_count_);
    for (std::size_t i = 0; i < rects_.size(); ++i) {
        if (alive_[i]) {
            next_rects.push_back(rects_[i]);
        }
    }
    rects_.swap(next_rects);
    alive_.assign(rects_.size(), 1);
    live_count_ = rects_.size();
    fine_ = std::make_shared<FineGrid>();
    for (std::size_t i = 0; i < rects_.size(); ++i) {
        if (rects_[i].mask != 0) {
            insert_fine_entry(rects_[i], static_cast<std::uint32_t>(i));
        }
    }
}

void Occupancy::set_board(double board_w, double board_h) {
    board_w_ = board_w;
    board_h_ = board_h;
    if (live_count_ == 0) {
        init_splits();
    }
}

void Occupancy::add_one(double x, double y, double w, double h,
                        const Halo& reach, const Halo& inset, int mask,
                        int pmask, bool main, OccupancyCellCounter cell_count) {
    const Halo h4 = halo4(reach, inset);
    for (const double c : {h4.w, h4.e, h4.n, h4.s}) {
        if (c > reach_bound_) {
            throw std::runtime_error(
                "spatial index: fan-out halo component exceeds the static "
                "reach bound");
        }
    }
    const Rect rect{x, y, w, h, reach, inset, mask, pmask, main};
    const double b = bucket_;
    (void)occupancy_cell_index(y - h4.n - clear_, b, cell_count);
    (void)occupancy_cell_index(y + h + h4.s + clear_, b, cell_count);
    (void)occupancy_cell_index(x - h4.w - clear_, b, cell_count);
    (void)occupancy_cell_index(x + w + h4.e + clear_, b, cell_count);
    const std::uint32_t idx = static_cast<std::uint32_t>(rects_.size());
    rects_.push_back(rect);
    alive_.push_back(1);
    ++live_count_;
    if (rect.mask != 0) {
        detach_fine();
        insert_fine_entry(rect, idx);
    }
}

void Occupancy::remove_one(double x, double y, double w, double h,
                           const Halo& reach, const Halo& inset, int mask,
                           int pmask, bool main, OccupancyCellCounter cell_count) {
    const Rect want{x, y, w, h, reach, inset, mask, pmask, main};
    std::size_t found = rects_.size();
    for (std::size_t i = 0; i < rects_.size(); ++i) {
        if (alive_[i] && rect_eq(rects_[i], want)) {
            found = i;
            break;
        }
    }
    if (found == rects_.size()) {
        return;
    }
    const Halo h4 = halo4(reach, inset);
    const double b = bucket_;
    (void)occupancy_cell_index(y - h4.n - clear_, b, cell_count);
    (void)occupancy_cell_index(y + h + h4.s + clear_, b, cell_count);
    (void)occupancy_cell_index(x - h4.w - clear_, b, cell_count);
    (void)occupancy_cell_index(x + w + h4.e + clear_, b, cell_count);
    alive_[found] = 0;
    --live_count_;
    if (want.mask != 0) {
        detach_fine();
        erase_fine_entry(want, static_cast<std::uint32_t>(found));
    }
    if (rects_.size() > 2 * live_count_ + 64) {
        compact_storage();
    }
}

void Occupancy::add(double x, double y, double w, double h, const Halo& reach,
                    const Halo& inset, int mask, const std::vector<Comp>& comps, QuantizationCounts* counts) {
    OccupancyCellSlot cell_count(counts);
    add_one(x, y, w, h, reach, inset, mask, mask, true, cell_count);
    for (const Comp& c : comps) {
        add_one(occupancy_component_precision4dp(x + c.dx, counts),
                occupancy_component_precision4dp(y + c.dy, counts), c.w, c.h,
                c.reach, c.inset, c.mask, mask, false, cell_count);
    }
}

void Occupancy::remove(double x, double y, double w, double h,
                       const Halo& reach, const Halo& inset, int mask,
                       const std::vector<Comp>& comps, QuantizationCounts* counts) {
    OccupancyCellSlot cell_count(counts);
    remove_one(x, y, w, h, reach, inset, mask, mask, true, cell_count);
    for (const Comp& c : comps) {
        remove_one(occupancy_component_precision4dp(x + c.dx, counts),
                   occupancy_component_precision4dp(y + c.dy, counts), c.w, c.h,
                   c.reach, c.inset, c.mask, mask, false, cell_count);
    }
}

bool Occupancy::body_clear(double x, double y, double w, double h,
                           const Halo& reach, const Halo& inset, int qmask,
                           int qpmask, bool qmain, bool hashed, QuantizationCounts* counts) const {
    if (hashed) {
        OccupancyCellSlot cell_count(counts);
        const Halo qh = halo4(reach, inset);
        return query_hashed_cells(x, y, w, h, qh, reach, inset, qmask, qpmask,
                                  qmain, cell_count);
    }
    for (std::size_t i = 0; i < rects_.size(); ++i) {
        if (!alive_[i]) {
            continue;
        }
        const Rect& r = rects_[i];
        if (!occ_pair_active(qmask, qpmask, qmain, r.mask, r.pmask, r.main)) {
            continue;
        }
        const char ax = x <= r.x ? 'E' : 'W';
        const char ay = y <= r.y ? 'S' : 'N';
        const double gx = std::max(clear_,
            fanout_sep(reach, inset, r.reach, r.inset, ax));
        const double gy = std::max(clear_,
            fanout_sep(reach, inset, r.reach, r.inset, ay));
        if (!boxes_separated(x, y, w, h, r.x, r.y, r.w, r.h, gx, gy)) {
            return false;
        }
    }
    return true;
}

bool Occupancy::query_hashed_cells(double x, double y, double w, double h,
                                   const Halo& qh, const Halo& reach,
                                   const Halo& inset, int qmask, int qpmask,
                                   bool qmain, OccupancyCellCounter cell_count,
                                   const Rect** obstacle) const {
    const double b = bucket_;
    (void)occupancy_cell_index(y - qh.n, b, cell_count);
    (void)occupancy_cell_index(y + h + qh.s, b, cell_count);
    (void)occupancy_cell_index(x - qh.w, b, cell_count);
    (void)occupancy_cell_index(x + w + qh.e, b, cell_count);
    if (qmask == 0 || live_count_ == 0) {
        return true;
    }
    double q_neg_in = std::max({0.0, -inset.w, -inset.e, -inset.n, -inset.s});
    double qx0 = std::min(x, x + w) - std::max(reach.w, 0.0) - q_neg_in;
    double qx1 = std::max(x, x + w) + std::max(reach.e, 0.0) + q_neg_in;
    double qy0 = std::min(y, y + h) - std::max(reach.n, 0.0) - q_neg_in;
    double qy1 = std::max(y, y + h) + std::max(reach.s, 0.0) + q_neg_in;
    const int fx0 = fine_bin(qx0, split_x_);
    const int fx1 = fine_bin(qx1, split_x_);
    const int fy0 = fine_bin(qy0, split_y_);
    const int fy1 = fine_bin(qy1, split_y_);
    const bool check_top = (qmask & 1) != 0;
    const bool check_bot = (qmask & 2) != 0;
    const auto scan_list = [&](const std::vector<BinEntry>& list) -> bool {
        for (const BinEntry& e : list) {
            if (qx1 <= e.bx0 || e.bx1 <= qx0 || qy1 <= e.by0 || e.by1 <= qy0) {
                continue;
            }
            const Rect& r = rects_[e.idx];
            if (indexed_conflict(x, y, w, h, reach, inset, qmask, qpmask, qmain, r, clear_)) {
                if (obstacle) *obstacle = &r;
                return false;
            }
        }
        return true;
    };
    for (int fy = fy0; fy <= fy1; ++fy) {
        for (int fx = fx0; fx <= fx1; ++fx) {
            const FineCell& cell = fine_->bins[static_cast<std::size_t>(fy * 16 + fx)];
            if (check_top && !scan_list(cell.top)) return false;
            if (check_bot && !scan_list(cell.bot)) return false;
            if (!scan_list(cell.both)) return false;
        }
    }
    return true;
}

bool Occupancy::fits_exhaustive(double x, double y, double w, double h,
                                const Halo& reach, const Halo& inset, int mask,
                                const std::vector<Comp>& comps) const {
    if (x < clear_ || y < clear_ || x + w > board_w_ - clear_
        || y + h > board_h_ - clear_) {
        return false;
    }
    if (!body_clear(x, y, w, h, reach, inset, mask, mask, true, false, nullptr)) {
        return false;
    }
    for (const Comp& c : comps) {
        const double cx0 = x + c.dx;
        const double cy0 = y + c.dy;
        if (!body_clear(cx0, cy0, c.w, c.h, c.reach, c.inset, c.mask, mask, false,
                        false, nullptr)) {
            return false;
        }
    }
    return true;
}

bool Occupancy::fits_hashed(double x, double y, double w, double h,
                            const Halo& reach, const Halo& inset, int mask,
                            const std::vector<Comp>& comps, QuantizationCounts* counts) const {
    OccupancyCellSlot cell_count(counts);
    const Halo body_h4 = halo4(reach, inset);
    return fits_indexed(x, y, w, h, reach, inset, mask, comps, body_h4, nullptr, cell_count, nullptr);
}

bool Occupancy::fits_indexed(double x, double y, double w, double h,
                            const Halo& reach, const Halo& inset, int mask,
                            const std::vector<Comp>& comps, const Halo& body_h4,
                            const std::vector<Halo>* comp_h4,
                            OccupancyCellCounter cell_count,
                            Rejection* rejection) const {
    if (x < clear_ || y < clear_ || x + w > board_w_ - clear_
        || y + h > board_h_ - clear_) {
        return false;
    }
    if (rejection && rejection->obstacle) {
        const Comp* c = rejection->child;
        const double cx = c ? x + c->dx : x;
        const double cy = c ? y + c->dy : y;
        const auto& r = *rejection->obstacle;
        const double gx = cx <= r.x ? rejection->gaps.e : rejection->gaps.w;
        const double gy = cy <= r.y ? rejection->gaps.s : rejection->gaps.n;
        if (!boxes_separated(cx, cy, c ? c->w : w, c ? c->h : h, r.x, r.y, r.w, r.h, gx, gy)) {
            return false;
        }
    }
    const auto remember = [&](const Rect* obstacle, const Comp* child) {
        if (!rejection) return;
        const auto& r = *obstacle;
        const auto& a = child ? child->reach : reach;
        const auto& b = child ? child->inset : inset;
        if (is_zero_halo(a) && is_zero_halo(b) && is_zero_halo(r.reach) && is_zero_halo(r.inset)) {
            double g = std::max(clear_, 0.0);
            *rejection = {obstacle, child, {g, g, g, g}};
            return;
        }
        *rejection = {obstacle, child, {
            std::max(clear_, fanout_sep(a, b, r.reach, r.inset, 'W')),
            std::max(clear_, fanout_sep(a, b, r.reach, r.inset, 'E')),
            std::max(clear_, fanout_sep(a, b, r.reach, r.inset, 'N')),
            std::max(clear_, fanout_sep(a, b, r.reach, r.inset, 'S'))}};
    };
    const Rect* obstacle = nullptr;
    if (!query_hashed_cells(x, y, w, h, body_h4, reach, inset, mask,
                            mask, true, cell_count, rejection ? &obstacle : nullptr)) {
        remember(obstacle, nullptr);
        return false;
    }
    for (std::size_t i = 0; i < comps.size(); ++i) {
        const Comp& c = comps[i];
        const Halo ch = comp_h4 ? (*comp_h4)[i] : halo4(c.reach, c.inset);
        if (!query_hashed_cells(x + c.dx, y + c.dy, c.w, c.h, ch, c.reach, c.inset, c.mask,
                                mask, false, cell_count, rejection ? &obstacle : nullptr)) {
            remember(obstacle, &c);
            return false;
        }
    }
    return true;
}

std::optional<Pose> Occupancy::place_near(
    double ax, double ay, double w, double h, const Halo& reach,
    const Halo& inset, int mask, const std::vector<Comp>& comps,
    double win_x0, double win_x1, double win_y0, double win_y1, QuantizationCounts* counts) const {
    return place_near_impl(ax, ay, w, h, reach, inset, mask, comps,
                           win_x0, win_x1, win_y0, win_y1, counts, nullptr, 0, 0);
}

NearPoseCandidates Occupancy::place_near_candidates(
    double ax, double ay, double w, double h, const Halo& reach, const Halo& inset,
    int mask, const std::vector<Comp>& comps, double win_x0, double win_x1, double win_y0, double win_y1,
    std::size_t max_poses, std::size_t max_frontier_nodes, QuantizationCounts* counts) const {
    if (!max_poses || !max_frontier_nodes)
        throw std::invalid_argument("place_near_candidates requires positive result and frontier limits");
    if (!std::isfinite(ax) || !std::isfinite(ay) || !std::isfinite(w) || !std::isfinite(h) || w <= 0 || h <= 0 ||
        !std::isfinite(win_x0) || !std::isfinite(win_x1) || !std::isfinite(win_y0) || !std::isfinite(win_y1))
        throw std::invalid_argument("place_near_candidates requires finite query coordinates and positive dimensions");
    NearPoseCandidates result;
    (void)place_near_impl(ax, ay, w, h, reach, inset, mask, comps,
                          win_x0, win_x1, win_y0, win_y1, counts, &result, max_poses, max_frontier_nodes);
    return result;
}

std::optional<Pose> Occupancy::place_near_unbounded(
    double w, double h, const Halo& reach, const Halo& inset, int mask,
    const std::vector<Comp>& comps, const Halo& body_h4,
    const std::vector<Halo>& comp_h4,
    const std::vector<std::pair<double, double>>& xs,
    const std::vector<std::pair<double, double>>& ys,
    OccupancyCellCounter cell_count, QuantizationCounts* counts) const {
    std::optional<std::tuple<double, double, double>> best;
    OccupancyFrontierSlot frontier_count(counts);
    Rejection rejection;
    for (const auto& [xcost, x] : xs) {
        for (const auto& [ycost, y] : ys) {
            std::optional<double> key;
            if (best) {
                key = occupancy_frontier_key1dp(xcost + ycost, frontier_count);
                if (*key > std::get<0>(*best)) break;
            }
            if (!fits_indexed(x, y, w, h, reach, inset, mask, comps, body_h4, &comp_h4, cell_count, &rejection)) {
                continue;
            }
            const auto candidate = std::make_tuple(
                key ? *key : occupancy_frontier_key1dp(xcost + ycost, frontier_count), x, y);
            if (!best || candidate < *best) best = candidate;
        }
    }
    if (best) return Pose{std::get<1>(*best), std::get<2>(*best), w, h};
    return std::nullopt;
}

std::optional<Pose> Occupancy::place_near_bounded(
    double w, double h, const Halo& reach, const Halo& inset, int mask,
    const std::vector<Comp>& comps, const Halo& body_h4,
    const std::vector<Halo>& comp_h4,
    const std::vector<std::pair<double, double>>& xs,
    const std::vector<std::pair<double, double>>& ys,
    OccupancyCellCounter cell_count, QuantizationCounts* counts,
    NearPoseCandidates* alternatives, std::size_t max_poses,
    std::size_t max_frontier_nodes) const {
    FrontierHeap heap;
    heap.push(HeapNode{xs[0].first + ys[0].first, 0, 0});
    std::deque<std::pair<double, std::vector<std::pair<double, double>>>> buckets;
    std::vector<std::pair<double, double>> spare;
    Rejection rejection;
    auto flush = [&](double thresh) -> std::optional<Pose> {
        while (!buckets.empty() && buckets.front().first < thresh) {
            auto cell = std::move(buckets.front().second);
            buckets.pop_front();
            std::sort(cell.begin(), cell.end());
            for (const auto& [x, y] : cell) {
                if (!fits_indexed(x, y, w, h, reach, inset, mask, comps, body_h4, &comp_h4, cell_count, &rejection))
                    continue;
                if (alternatives) {
                    alternatives->poses.push_back({x, y, w, h});
                    if (alternatives->poses.size() < max_poses) continue;
                }
                return Pose{x, y, w, h};
            }
            cell.clear();
            spare.swap(cell);
        }
        return std::nullopt;
    };
    OccupancyFrontierSlot frontier_count(counts);
    std::optional<std::pair<double, double>> last_distance_key;
    while (!heap.empty()) {
        if (alternatives) {
            if (alternatives->frontier_nodes == max_frontier_nodes) {
                alternatives->budget_exhausted = true;
                return std::nullopt;
            }
            ++alternatives->frontier_nodes;
        }
        const HeapNode node = heap.top();
        const double distance = xs[static_cast<std::size_t>(node.i)].first + ys[static_cast<std::size_t>(node.j)].first;
        const double x = xs[static_cast<std::size_t>(node.i)].second;
        const double y = ys[static_cast<std::size_t>(node.j)].second;
        if (!last_distance_key || last_distance_key->first != distance)
            last_distance_key = std::make_pair(distance, occupancy_frontier_key1dp(distance, frontier_count));
        const double key = last_distance_key->second;
        if (buckets.empty() || buckets.back().first != key) {
            std::vector<std::pair<double, double>> cell;
            cell.swap(spare);
            cell.emplace_back(x, y);
            buckets.emplace_back(key, std::move(cell));
        } else buckets.back().second.emplace_back(x, y);
        if (node.j + 1 < static_cast<int>(ys.size()))
            heap.replace_top(HeapNode{xs[static_cast<std::size_t>(node.i)].first + ys[static_cast<std::size_t>(node.j + 1)].first, node.i, node.j + 1});
        else heap.pop();
        if (node.j == 0 && node.i + 1 < static_cast<int>(xs.size()))
            heap.push(HeapNode{xs[static_cast<std::size_t>(node.i + 1)].first + ys[static_cast<std::size_t>(node.j)].first, node.i + 1, node.j});
        if (auto hit = flush((heap.empty() ? INFINITY : heap.top().d) - frontier_half_)) return hit;
    }
    if (auto hit = flush(INFINITY)) return hit;
    if (alternatives) alternatives->search_complete = true;
    return std::nullopt;
}

std::optional<Pose> Occupancy::place_near_impl(
    double ax, double ay, double w, double h, const Halo& reach, const Halo& inset,
    int mask, const std::vector<Comp>& comps, double win_x0, double win_x1, double win_y0, double win_y1,
    QuantizationCounts* counts, NearPoseCandidates* alternatives,
    std::size_t max_poses, std::size_t max_frontier_nodes) const {
    const double s = step_;
    const int nx = occupancy_axis_count(board_w_, s, counts);
    const int ny = occupancy_axis_count(board_h_, s, counts);
    const double hw = w / 2.0;
    const double hh = h / 2.0;
    std::vector<std::pair<double, double>> xs;
    std::vector<std::pair<double, double>> ys;
    xs.reserve(static_cast<std::size_t>(nx));
    ys.reserve(static_cast<std::size_t>(ny));
    for (int ix = 0; ix < nx; ++ix) {
        const double xv = ix * s;
        if (win_x0 <= xv && xv <= win_x1 && !(xv < clear_ || xv + w > board_w_ - clear_)) {
            xs.emplace_back(std::abs(xv + hw - ax), xv);
        }
    }
    for (int iy = 0; iy < ny; ++iy) {
        const double yv = iy * s;
        if (win_y0 <= yv && yv <= win_y1 && !(yv < clear_ || yv + h > board_h_ - clear_)) {
            ys.emplace_back(std::abs(yv + hh - ay), yv);
        }
    }
    auto try_bound = [](std::vector<std::pair<double, double>>& axis, double v,
                        double lo, double hi, double limit, double clear, double size,
                        double half, double anchor) {
        if (!std::isfinite(v) || v < lo || v > hi || v < clear || v + size > limit - clear) return;
        for (const auto& entry : axis) if (entry.second == v) return;
        axis.emplace_back(std::abs(v + half - anchor), v);
    };
    try_bound(xs, win_x0, win_x0, win_x1, board_w_, clear_, w, hw, ax);
    try_bound(xs, win_x1, win_x0, win_x1, board_w_, clear_, w, hw, ax);
    try_bound(ys, win_y0, win_y0, win_y1, board_h_, clear_, h, hh, ay);
    try_bound(ys, win_y1, win_y0, win_y1, board_h_, clear_, h, hh, ay);
    occupancy_detail::order_axis(xs);
    occupancy_detail::order_axis(ys);
    if (xs.empty() || ys.empty()) {
        if (alternatives) alternatives->search_complete = true;
        return std::nullopt;
    }
    const Halo body_h4 = halo4(reach, inset);
    std::vector<Halo> comp_h4;
    comp_h4.reserve(comps.size());
    for (const Comp& c : comps) {
        comp_h4.push_back(halo4(c.reach, c.inset));
    }
    OccupancyCellSlot cell_count(counts);
    if (!alternatives) {
        return place_near_unbounded(w, h, reach, inset, mask, comps, body_h4, comp_h4, xs, ys, cell_count, counts);
    }
    return place_near_bounded(w, h, reach, inset, mask, comps, body_h4, comp_h4, xs, ys,
                              cell_count, counts, alternatives, max_poses, max_frontier_nodes);
}

std::tuple<double, double, double, double> evict_window(
    double ex, double ey, double ew, double eh, const Halo& e_reach,
    const Halo& e_inset, const std::vector<Comp>& e_comps, double w, double h,
    const Halo& rch, const Halo& ins, const std::vector<Comp>& cc,
    double clear) {
    struct ERect {
        double x = 0.0;
        double y = 0.0;
        double ww = 0.0;
        double hh = 0.0;
        Halo reach;
        Halo inset;
    };
    std::vector<ERect> erects;
    erects.push_back(ERect{ex, ey, ew, eh, e_reach, e_inset});
    const Halo zero{};
    for (const Comp& c : e_comps) {
        erects.push_back(ERect{ex + c.dx, ey + c.dy, c.w, c.h, c.reach, c.inset});
    }
    double g = clear;
    const Halo reaches[2] = {rch, zero};
    const Halo insets[2] = {ins, zero};
    const char axes[4] = {'E', 'W', 'N', 'S'};
    for (const ERect& r : erects) {
        for (int k = 0; k < 2; ++k) {
            for (char axis : axes) {
                g = std::max(g, fanout_sep(reaches[k], insets[k], r.reach,
                                           r.inset, axis));
            }
        }
        for (const Comp& c : cc)
            for (char axis : axes)
                g = std::max(g, fanout_sep(c.reach,c.inset,r.reach,r.inset,axis));
    }
    double ex_lo = w;
    double ex_hi = 0.0;
    double ey_lo = h;
    double ey_hi = 0.0;
    for (const Comp& c : cc) {
        ex_lo = std::max(ex_lo, c.dx + c.w);
        ex_hi = std::min(ex_hi, c.dx);
        ey_lo = std::max(ey_lo, c.dy + c.h);
        ey_hi = std::min(ey_hi, c.dy);
    }
    double x0 = erects[0].x;
    double x1 = erects[0].x + erects[0].ww;
    double y0 = erects[0].y;
    double y1 = erects[0].y + erects[0].hh;
    for (const ERect& r : erects) {
        x0 = std::min(x0, r.x);
        x1 = std::max(x1, r.x + r.ww);
        y0 = std::min(y0, r.y);
        y1 = std::max(y1, r.y + r.hh);
    }
    return {x0 - ex_lo - g, x1 + g - ex_hi, y0 - ey_lo - g, y1 + g - ey_hi};
}

}  // namespace schgen
