#include "schgen/route_meander.hpp"

#include "schgen/route_check.hpp"
#include "schgen/route_pair.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <set>
#include <utility>

namespace schgen::route {
namespace {

constexpr NamedConstant meander_extra_rounds{"meander_extra_rounds", 3, "rounds", "policy",
    "additional bus length-matching rounds beyond meander_max_rounds so multi-pair high-speed buses converge across newly split straight segments"};
constexpr NamedConstant meander_backoff_refine_mult{"meander_backoff_refine_mult", 2, "ratio", "policy",
    "granularity multiplier on meander_amp_shrink_steps to probe finer lateral amplitudes inside congested routing corridors"};
constexpr NamedConstant meander_pair_max_amp_mult{"meander_pair_max_amp_mult", 1.5, "ratio", "policy",
    "maximum amplitude headroom multiplier for coupled differential-pair trombone waves to absorb larger inter-pair bus skew on open runs"};
[[maybe_unused]] constexpr std::array route_meander_local_registry{
    meander_extra_rounds, meander_backoff_refine_mult, meander_pair_max_amp_mult};

struct Spot {
    double x = 0, y = 0;
};

enum class WaveMode : std::uint8_t { alternating, positive, negative };
enum class AlignMode : std::uint8_t { center, start, end };

bool crosses_split(const Board& board, const Item& item) {
    if (item.kind != ItemKind::track || item.shape.count < 2 || item.net == no_net ||
        !board.nets[static_cast<std::size_t>(item.net)].bound)
        return false;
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

Spot unit_dir(Point from, Point to) {
    const double len = length_of(from, to);
    if (len <= 0) return {0, 0};
    return {static_cast<double>(to.x - from.x) / len, static_cast<double>(to.y - from.y) / len};
}

double polyline_length(const std::vector<Point>& pts) {
    double total = 0;
    for (std::size_t idx = 0; idx + 1 < pts.size(); ++idx) total += length_of(pts[idx], pts[idx + 1]);
    return total;
}

bool has_interior_junction(const World& world, std::size_t seg_id) {
    const Item& seg = world.item(seg_id);
    if (seg.kind != ItemKind::track || seg.shape.count < 2) return true;
    const Point a = seg.shape.core[0], b = seg.shape.core[1];
    const Shape end_a = disc(a, seg.shape.radius);
    const Shape end_b = disc(b, seg.shape.radius);
    for (const std::size_t other_id : world.meeting(seg)) {
        if (other_id == seg_id) continue;
        const Item& other = world.item(other_id);
        if (other.net != seg.net || other.kind == ItemKind::keepout) continue;
        if (!touching(end_a, other.shape) && !touching(end_b, other.shape)) return true;
    }
    return false;
}

bool same_net_clear(const World& world, const Item& piece, Nm margin, const std::vector<std::size_t>& own_laid) {
    if (margin <= 0 || piece.shape.count < 2) return true;
    const Item halo{ItemKind::track, piece.net, piece.first, piece.last, capsule(piece.shape.core[0], piece.shape.core[1], piece.shape.radius + margin), 0, piece.owner, 0, piece.sense, 0};
    for (const std::size_t other_id : world.meeting(halo)) {
        if (std::find(own_laid.begin(), own_laid.end(), other_id) != own_laid.end()) continue;
        const Item& other = world.item(other_id);
        if (other.net != piece.net || other.kind == ItemKind::keepout) continue;
        if (!apart(piece.shape, other.shape, margin)) return false;
    }
    return true;
}

double amplitude_for_gain(double gain_per_wave, double chamfer, double amp_min, double amp_max) {
    const double two_c = 2 * chamfer;
    const double trap_max_gain = 2 * two_c * (std::sqrt(2.0) - 1);
    double amp = 0;
    if (gain_per_wave >= trap_max_gain) {
        amp = (gain_per_wave - 2 * two_c * (std::sqrt(2.0) - 2)) / 2;
    } else {
        amp = gain_per_wave / (2 * (std::sqrt(2.0) - 1));
    }
    return std::clamp(amp, amp_min, amp_max);
}

std::vector<Point> build_single_trombone(Point from, Point to, Spot u, Spot n, std::size_t waves, double amp, double chamfer, double flat, double pitch, double inter_gap, double start_s, WaveMode mode) {
    std::vector<Point> pts;
    pts.push_back(from);
    const auto at = [&](double along, double out) -> Point {
        return {from.x + static_cast<Nm>(std::llround(u.x * along + n.x * out)),
                from.y + static_cast<Nm>(std::llround(u.y * along + n.y * out))};
    };
    const auto push_pt = [&](Point pt) {
        if (pts.empty() || pts.back().x != pt.x || pts.back().y != pt.y) pts.push_back(pt);
    };
    const double two_c = 2 * chamfer;
    const bool full = amp >= two_c;
    const double body = full ? (2 * two_c + flat) : (2 * amp + flat);
    const double wave_gap = full ? inter_gap : std::max(inter_gap, pitch - 2 * amp);
    const double step_stride = body + wave_gap;
    for (std::size_t k = 0; k < waves; ++k) {
        const double sign = mode == WaveMode::positive ? 1.0 : mode == WaveMode::negative ? -1.0 : ((k % 2 == 0) ? 1.0 : -1.0);
        const double x0 = start_s + static_cast<double>(k) * step_stride;
        push_pt(at(x0, 0));
        if (full) {
            push_pt(at(x0 + chamfer, sign * chamfer));
            if (amp > two_c) push_pt(at(x0 + chamfer, sign * (amp - chamfer)));
            push_pt(at(x0 + two_c, sign * amp));
            push_pt(at(x0 + two_c + flat, sign * amp));
            push_pt(at(x0 + two_c + chamfer + flat, sign * (amp - chamfer)));
            if (amp > two_c) push_pt(at(x0 + two_c + chamfer + flat, sign * chamfer));
            push_pt(at(x0 + 2 * two_c + flat, 0));
        } else {
            push_pt(at(x0 + amp, sign * amp));
            push_pt(at(x0 + amp + flat, sign * amp));
            push_pt(at(x0 + 2 * amp + flat, 0));
        }
    }
    push_pt(to);
    return pts;
}

std::vector<Point> offset_spine(const std::vector<Point>& spine, double by) {
    std::vector<Point> out;
    out.reserve(spine.size());
    for (std::size_t index = 0; index < spine.size(); ++index) {
        const Spot before = index == 0 ? unit_dir(spine[0], spine[1]) : unit_dir(spine[index - 1], spine[index]);
        const Spot after = index + 1 == spine.size() ? before : unit_dir(spine[index], spine[index + 1]);
        const Spot first{-before.y, before.x}, second{-after.y, after.x};
        const double denom = 1 + first.x * second.x + first.y * second.y;
        if (denom <= 0) return {};
        const double scale = by / denom;
        out.push_back({spine[index].x + static_cast<Nm>(std::llround((first.x + second.x) * scale)),
                       spine[index].y + static_cast<Nm>(std::llround((first.y + second.y) * scale))});
    }
    return out;
}

std::vector<Point> build_spine_trombone(Point origin, Spot u, Spot n, double s_entry, double s_exit, std::size_t wave_pairs, double amp, double chamfer, double flat, double pitch, double inter_gap, double start_s, bool flip) {
    std::vector<Point> pts;
    const auto at = [&](double along, double out) -> Point {
        return {origin.x + static_cast<Nm>(std::llround(u.x * along + n.x * out)),
                origin.y + static_cast<Nm>(std::llround(u.y * along + n.y * out))};
    };
    const auto push_pt = [&](Point pt) {
        if (pts.empty() || pts.back().x != pt.x || pts.back().y != pt.y) pts.push_back(pt);
    };
    push_pt(at(s_entry, 0));
    const double two_c = 2 * chamfer;
    const bool full = amp >= two_c;
    const double body = full ? (2 * two_c + flat) : (2 * amp + flat);
    const double wave_gap = full ? inter_gap : std::max(inter_gap, pitch - 2 * amp);
    const double step_stride = body + wave_gap;
    const std::size_t total_waves = 2 * wave_pairs;
    for (std::size_t k = 0; k < total_waves; ++k) {
        const bool pos = (k % 2 == 0) != flip;
        const double sign = pos ? 1.0 : -1.0;
        const double x0 = start_s + static_cast<double>(k) * step_stride;
        push_pt(at(x0, 0));
        if (full) {
            push_pt(at(x0 + chamfer, sign * chamfer));
            if (amp > two_c) push_pt(at(x0 + chamfer, sign * (amp - chamfer)));
            push_pt(at(x0 + two_c, sign * amp));
            push_pt(at(x0 + two_c + flat, sign * amp));
            push_pt(at(x0 + two_c + chamfer + flat, sign * (amp - chamfer)));
            if (amp > two_c) push_pt(at(x0 + two_c + chamfer + flat, sign * chamfer));
            push_pt(at(x0 + 2 * two_c + flat, 0));
        } else {
            push_pt(at(x0 + amp, sign * amp));
            push_pt(at(x0 + amp + flat, sign * amp));
            push_pt(at(x0 + 2 * amp + flat, 0));
        }
    }
    push_pt(at(s_exit, 0));
    return pts;
}

std::vector<std::size_t> candidate_counts(std::size_t k_start, std::size_t k_max, std::size_t steps) {
    std::vector<std::size_t> out;
    const auto add_k = [&](std::size_t k) {
        if (k >= 1 && k <= k_max && std::find(out.begin(), out.end(), k) == out.end()) out.push_back(k);
    };
    const std::size_t span = k_max > k_start ? k_max - k_start : 0;
    const std::size_t inc = std::max<std::size_t>(1, span / std::max<std::size_t>(1, steps));
    for (std::size_t k = k_start; k <= k_max; k += inc) add_k(k);
    add_k(k_max);
    if (k_start > 1) {
        if (k_start > 2) add_k(k_start - 1);
        add_k(k_start / 2);
        add_k(1);
    }
    return out;
}

double member_length(const World& world, const std::vector<int>& member) {
    if (member.size() == 1) return net_copper_length(world, member[0]);
    return (net_copper_length(world, member[0]) + net_copper_length(world, member[1])) / 2;
}

bool try_lay_single_polyline(World& world, std::size_t seg_id, const Item& orig, const std::vector<Point>& pts, Nm same_net_clr, std::vector<std::size_t>& laid_out) {
    const Board& board = world.board();
    laid_out.clear();
    if (pts.size() < 2) return false;
    const std::size_t mark = world.mark();
    world.remove(seg_id);
    bool ok = true;
    for (std::size_t idx = 0; idx + 1 < pts.size(); ++idx) {
        if (pts[idx].x == pts[idx + 1].x && pts[idx].y == pts[idx + 1].y) continue;
        Item piece = orig;
        piece.shape = capsule(pts[idx], pts[idx + 1], orig.shape.radius);
        if (!within(piece.shape, board.outline, board.rules.edge_clearance) || world.conflict(piece) || crosses_split(board, piece)) {
            ok = false;
            break;
        }
        const bool deflected = idx >= 1 && idx + 2 < pts.size();
        if (deflected && !same_net_clear(world, piece, same_net_clr, laid_out)) {
            ok = false;
            break;
        }
        laid_out.push_back(world.add(piece));
    }
    if (!ok || laid_out.empty()) {
        world.rollback(mark);
        laid_out.clear();
        return false;
    }
    return true;
}

std::size_t meander_single_net(World& world, int net, double target_len, double tol, std::map<std::size_t, std::vector<std::size_t>>& replaced) {
    const Board& board = world.board();
    const NetClass& cls = board.rules.classes[board.nets[static_cast<std::size_t>(net)].net_class];
    const std::size_t fixed_count = board.fixed.size();
    const std::size_t shrink_steps = static_cast<std::size_t>(constants::meander_amp_shrink_steps.value * meander_backoff_refine_mult.value);
    double current_len = net_copper_length(world, net);
    const double half_tol = tol / 2;
    if (target_len - current_len <= half_tol) return 0;

    struct SegCand {
        std::size_t id = 0;
        double len = 0;
    };
    std::vector<SegCand> cands;
    for (std::size_t id = fixed_count; id < world.size(); ++id) {
        if (!world.present(id)) continue;
        const Item& item = world.item(id);
        if (item.kind != ItemKind::track || item.net != net || item.sense || item.shape.count < 2) continue;
        const double len = length_of(item.shape.core[0], item.shape.core[1]);
        const double w = static_cast<double>(std::max(2 * item.shape.radius, cls.track));
        const double gap_e2e = std::max(constants::meander_gap_w.value * w, static_cast<double>(cls.clearance));
        const double pitch = gap_e2e + w;
        const double chamfer = constants::meander_chamfer_w.value * w;
        const double flat = std::max(w, pitch - 2 * chamfer);
        const double stride = 2 * (2 * chamfer) + 2 * flat;
        const double end_margin = std::max(constants::meander_end_margin_w.value * w, w + static_cast<double>(cls.clearance));
        if (len < 2 * end_margin + stride) continue;
        if (has_interior_junction(world, id)) continue;
        cands.push_back({id, len});
    }
    std::sort(cands.begin(), cands.end(), [](const SegCand& a, const SegCand& b) {
        return a.len != b.len ? a.len > b.len : a.id < b.id;
    });

    std::size_t total_waves = 0;
    for (const SegCand& cand : cands) {
        const double deficit = target_len - current_len;
        if (deficit <= half_tol) break;
        if (!world.present(cand.id)) continue;
        const Item orig = world.item(cand.id);
        const Point from = orig.shape.core[0], to = orig.shape.core[1];
        const double seg_len = length_of(from, to);
        const double w = static_cast<double>(std::max(2 * orig.shape.radius, cls.track));
        const double gap_e2e = std::max(constants::meander_gap_w.value * w, static_cast<double>(cls.clearance));
        const double pitch = gap_e2e + w;
        const double chamfer = constants::meander_chamfer_w.value * w;
        const double flat = std::max(w, pitch - 2 * chamfer);
        const double inter_gap = flat;
        const double stride = 2 * (2 * chamfer) + 2 * flat;
        const double end_margin = std::max(constants::meander_end_margin_w.value * w, w + static_cast<double>(cls.clearance));
        const double avail = seg_len - 2 * end_margin;
        if (avail < stride) continue;
        const std::size_t k_max = static_cast<std::size_t>(std::floor(avail / stride));
        if (k_max == 0) continue;
        const double amp_min = w / 2;
        const double amp_max = std::max(constants::meander_max_amp_w.value * w, 2 * chamfer);
        const double max_wave_gain = 2 * amp_max + 2 * (2 * chamfer) * (std::sqrt(2.0) - 2);
        if (max_wave_gain <= 0) continue;
        const std::size_t k_start = std::clamp<std::size_t>(static_cast<std::size_t>(std::ceil(deficit / max_wave_gain)), 1, k_max);
        const Spot u = unit_dir(from, to);
        const Spot n{-u.y, u.x};

        double best_gain = 0;
        std::size_t best_waves = 0;
        std::vector<Point> best_pts;
        bool done_seg = false;
        const std::vector<std::size_t> counts = candidate_counts(k_start, k_max, shrink_steps);
        for (const std::size_t waves : counts) {
            if (done_seg) break;
            const double want_gain = std::min(deficit / static_cast<double>(waves), max_wave_gain);
            const double amp_ideal = amplitude_for_gain(want_gain, chamfer, amp_min, amp_max);
            for (const WaveMode mode : {WaveMode::alternating, WaveMode::positive, WaveMode::negative}) {
                if (done_seg) break;
                for (std::size_t step = shrink_steps; step >= 1; --step) {
                    const double amp = amp_ideal * static_cast<double>(step) / static_cast<double>(shrink_steps);
                    if (amp < amp_min) continue;
                    const double two_c = 2 * chamfer;
                    const bool full = amp >= two_c;
                    const double body = full ? (2 * two_c + flat) : (2 * amp + flat);
                    const double wave_gap = full ? inter_gap : std::max(inter_gap, pitch - 2 * amp);
                    const double used = static_cast<double>(waves) * body + static_cast<double>(waves - 1) * wave_gap;
                    if (used > avail) continue;
                    std::vector<AlignMode> aligns{AlignMode::center};
                    if (avail - used >= flat) {
                        aligns.push_back(AlignMode::start);
                        aligns.push_back(AlignMode::end);
                    }
                    bool step_fit = false;
                    for (const AlignMode align : aligns) {
                        const double start_s = align == AlignMode::start ? end_margin
                                               : align == AlignMode::end ? (seg_len - end_margin - used)
                                                                         : (end_margin + (avail - used) / 2);
                        const std::vector<Point> pts = build_single_trombone(from, to, u, n, waves, amp, chamfer, flat, pitch, inter_gap, start_s, mode);
                        const double actual_gain = polyline_length(pts) - seg_len;
                        if (actual_gain <= 0 || current_len + actual_gain > target_len + half_tol) continue;
                        if (actual_gain <= best_gain) continue;
                        const std::size_t probe_mark = world.mark();
                        std::vector<std::size_t> laid;
                        if (!try_lay_single_polyline(world, cand.id, orig, pts, cls.clearance, laid)) continue;
                        if (actual_gain >= deficit - half_tol) {
                            replaced[cand.id] = std::move(laid);
                            current_len += actual_gain;
                            total_waves += waves;
                            done_seg = true;
                            step_fit = true;
                            break;
                        }
                        world.rollback(probe_mark);
                        best_gain = actual_gain;
                        best_waves = waves;
                        best_pts = pts;
                        step_fit = true;
                        break;
                    }
                    if (step_fit) break;
                }
            }
        }
        if (!done_seg && best_gain > 0 && !best_pts.empty()) {
            std::vector<std::size_t> laid;
            if (try_lay_single_polyline(world, cand.id, orig, best_pts, cls.clearance, laid)) {
                replaced[cand.id] = std::move(laid);
                current_len += best_gain;
                total_waves += best_waves;
            }
        }
    }
    return total_waves;
}

struct CoupledSegPair {
    std::size_t id_p = 0, id_n = 0;
    Point p0{}, p1{}, n0{}, n1{};
    Spot u{}, n{};
    double perp_avg = 0;
    double ov_start = 0, ov_end = 0;
    double len_p = 0, len_n = 0;
};

std::vector<CoupledSegPair> find_coupled_runs(const World& world, int net_p, int net_n, double d_pair, double min_overlap) {
    const Board& board = world.board();
    const std::size_t fixed_count = board.fixed.size();
    std::vector<std::size_t> segs_p, segs_n;
    for (std::size_t id = fixed_count; id < world.size(); ++id) {
        if (!world.present(id)) continue;
        const Item& item = world.item(id);
        if (item.kind != ItemKind::track || item.sense || item.shape.count < 2) continue;
        if (item.net == net_p && !has_interior_junction(world, id)) segs_p.push_back(id);
        else if (item.net == net_n && !has_interior_junction(world, id)) segs_n.push_back(id);
    }
    std::vector<CoupledSegPair> candidates;
    for (const std::size_t id_p : segs_p) {
        const Item& ip = world.item(id_p);
        const Point p0 = ip.shape.core[0], p1 = ip.shape.core[1];
        const double len_p = length_of(p0, p1);
        if (len_p < min_overlap) continue;
        const Spot u_p = unit_dir(p0, p1);
        const Spot norm{-u_p.y, u_p.x};
        for (const std::size_t id_n : segs_n) {
            const Item& in = world.item(id_n);
            if (in.first != ip.first) continue;
            Point n0 = in.shape.core[0], n1 = in.shape.core[1];
            const double len_n = length_of(n0, n1);
            if (len_n < min_overlap) continue;
            const Spot u_n = unit_dir(n0, n1);
            const double dot = u_p.x * u_n.x + u_p.y * u_n.y;
            if (std::abs(dot) < constants::meander_collinear_cos.value) continue;
            if (dot < 0) std::swap(n0, n1);
            const double perp0 = static_cast<double>(n0.x - p0.x) * norm.x + static_cast<double>(n0.y - p0.y) * norm.y;
            const double perp1 = static_cast<double>(n1.x - p0.x) * norm.x + static_cast<double>(n1.y - p0.y) * norm.y;
            if ((perp0 > 0) != (perp1 > 0)) continue;
            if (std::abs(std::abs(perp0) - d_pair) > constants::pair_via_margin.value ||
                std::abs(std::abs(perp1) - d_pair) > constants::pair_via_margin.value)
                continue;
            const double s_n0 = static_cast<double>(n0.x - p0.x) * u_p.x + static_cast<double>(n0.y - p0.y) * u_p.y;
            const double s_n1 = static_cast<double>(n1.x - p0.x) * u_p.x + static_cast<double>(n1.y - p0.y) * u_p.y;
            const double ov_start = std::max(0.0, s_n0);
            const double ov_end = std::min(len_p, s_n1);
            if (ov_end - ov_start < min_overlap) continue;
            candidates.push_back({id_p, id_n, p0, p1, n0, n1, u_p, norm, (perp0 + perp1) / 2, ov_start, ov_end, len_p, len_n});
        }
    }
    std::sort(candidates.begin(), candidates.end(), [](const CoupledSegPair& a, const CoupledSegPair& b) {
        const double ov_a = a.ov_end - a.ov_start, ov_b = b.ov_end - b.ov_start;
        if (ov_a != ov_b) return ov_a > ov_b;
        return a.id_p != b.id_p ? a.id_p < b.id_p : a.id_n < b.id_n;
    });
    std::vector<CoupledSegPair> unique_runs;
    std::set<std::size_t> used_p, used_n;
    for (const CoupledSegPair& run : candidates) {
        if (used_p.count(run.id_p) != 0 || used_n.count(run.id_n) != 0) continue;
        used_p.insert(run.id_p);
        used_n.insert(run.id_n);
        unique_runs.push_back(run);
    }
    return unique_runs;
}

bool try_lay_pair_polylines(World& world, const CoupledSegPair& run, const Item& orig_p, const Item& orig_n, const std::vector<Point>& pts_p, const std::vector<Point>& pts_n, Nm clr, double orig_len_p, double orig_len_n, double max_intra_skew, std::vector<std::size_t>& laid_p_out, std::vector<std::size_t>& laid_n_out, double& new_len_p_out, double& new_len_n_out) {
    const Board& board = world.board();
    laid_p_out.clear();
    laid_n_out.clear();
    if (pts_p.size() < 2 || pts_n.size() < 2) return false;
    const double poly_p = polyline_length(pts_p);
    const double poly_n = polyline_length(pts_n);
    const double cand_len_p = orig_len_p - run.len_p + poly_p;
    const double cand_len_n = orig_len_n - run.len_n + poly_n;
    if (std::abs(cand_len_p - cand_len_n) > max_intra_skew) return false;

    const std::size_t mark = world.mark();
    world.remove(run.id_p);
    world.remove(run.id_n);
    const auto lay_one = [&](const Item& orig, const std::vector<Point>& pts, std::vector<std::size_t>& laid) {
        for (std::size_t idx = 0; idx + 1 < pts.size(); ++idx) {
            if (pts[idx].x == pts[idx + 1].x && pts[idx].y == pts[idx + 1].y) continue;
            Item piece = orig;
            piece.shape = capsule(pts[idx], pts[idx + 1], orig.shape.radius);
            if (!within(piece.shape, board.outline, board.rules.edge_clearance) || world.conflict(piece) || crosses_split(board, piece)) return false;
            const bool deflected = idx >= 1 && idx + 2 < pts.size();
            if (deflected && !same_net_clear(world, piece, clr, laid)) return false;
            laid.push_back(world.add(piece));
        }
        return !laid.empty();
    };
    if (!lay_one(orig_p, pts_p, laid_p_out) || !lay_one(orig_n, pts_n, laid_n_out)) {
        world.rollback(mark);
        laid_p_out.clear();
        laid_n_out.clear();
        return false;
    }
    new_len_p_out = cand_len_p;
    new_len_n_out = cand_len_n;
    return true;
}

std::size_t meander_diff_pair(World& world, int net_p, int net_n, double target_len, double tol, std::map<std::size_t, std::vector<std::size_t>>& replaced) {
    const Board& board = world.board();
    const NetClass& cls = board.rules.classes[board.nets[static_cast<std::size_t>(net_p)].net_class];
    const double w_p = static_cast<double>(cls.pair_width);
    const double g_p = static_cast<double>(cls.pair_gap);
    if (w_p <= 0 || g_p <= 0) return 0;
    const double d_pair = w_p + g_p;
    const double w_bundle = 2 * w_p + g_p;
    const double gap_pair_e2e = std::max({constants::meander_pair_gap_mult.value * g_p, constants::meander_gap_w.value * w_p, static_cast<double>(cls.clearance)});
    const double pitch_pair = gap_pair_e2e + w_bundle;
    const double chamfer_pair = std::max(constants::meander_chamfer_w.value * w_p, d_pair);
    const double flat_pair = std::max(w_bundle, pitch_pair - 2 * chamfer_pair);
    const double inter_gap_pair = flat_pair;
    const double end_margin_pair = std::max(constants::meander_end_margin_w.value * w_p, w_bundle + static_cast<double>(cls.clearance));
    const double amp_min = d_pair;
    const double min_wave_body = 2 * amp_min + flat_pair;
    const double min_wave_gap = std::max(inter_gap_pair, pitch_pair - 2 * amp_min);
    const double min_pair_used = 2 * min_wave_body + min_wave_gap;
    const double min_overlap = 2 * end_margin_pair + min_pair_used;
    const std::size_t shrink_steps = static_cast<std::size_t>(constants::meander_amp_shrink_steps.value * meander_backoff_refine_mult.value);

    double cur_len_p = net_copper_length(world, net_p);
    double cur_len_n = net_copper_length(world, net_n);
    double cur_avg = (cur_len_p + cur_len_n) / 2;
    const double half_tol = tol / 2;
    if (target_len - cur_avg <= half_tol) return 0;
    const double orig_intra_skew = std::abs(cur_len_p - cur_len_n);
    const double max_intra_skew = std::max(orig_intra_skew, static_cast<double>(board.skew_of(net_p, net_n)));

    const std::vector<CoupledSegPair> runs = find_coupled_runs(world, net_p, net_n, d_pair, min_overlap);
    const double amp_max = std::max(constants::meander_max_amp_w.value * w_p, 2 * chamfer_pair + d_pair) * meander_pair_max_amp_mult.value;
    const double max_pair_cycle_gain = 2 * (2 * amp_max + 2 * (2 * chamfer_pair) * (std::sqrt(2.0) - 2));
    if (max_pair_cycle_gain <= 0) return 0;

    std::size_t total_waves = 0;
    for (const CoupledSegPair& run : runs) {
        const double deficit = target_len - cur_avg;
        if (deficit <= half_tol) break;
        if (!world.present(run.id_p) || !world.present(run.id_n)) continue;
        const Item orig_p = world.item(run.id_p);
        const Item orig_n = world.item(run.id_n);
        const double ov_len = run.ov_end - run.ov_start;
        const double avail = ov_len - 2 * end_margin_pair;
        if (avail < min_pair_used) continue;
        const std::size_t m_max = static_cast<std::size_t>(std::floor((avail + min_wave_gap) / (min_wave_body + min_wave_gap))) / 2;
        if (m_max == 0) continue;
        const std::size_t m_start = std::clamp<std::size_t>(static_cast<std::size_t>(std::ceil(deficit / max_pair_cycle_gain)), 1, m_max);
        const Point spine_origin{run.p0.x + static_cast<Nm>(std::llround(run.n.x * run.perp_avg / 2)),
                                 run.p0.y + static_cast<Nm>(std::llround(run.n.y * run.perp_avg / 2))};
        const double s_entry = run.ov_start + end_margin_pair / 2;
        const double s_exit = run.ov_end - end_margin_pair / 2;

        double best_gain = 0;
        std::size_t best_waves = 0;
        std::vector<Point> best_p, best_n;
        bool done_run = false;
        const std::vector<std::size_t> m_counts = candidate_counts(m_start, m_max, shrink_steps);
        for (const std::size_t wave_pairs : m_counts) {
            if (done_run) break;
            const double want_wave_gain = std::min(deficit / static_cast<double>(2 * wave_pairs), max_pair_cycle_gain / 2);
            const double amp_ideal = amplitude_for_gain(want_wave_gain, chamfer_pair, amp_min, amp_max);
            for (const bool flip : {false, true}) {
                if (done_run) break;
                for (std::size_t step = shrink_steps; step >= 1; --step) {
                    const double amp = amp_ideal * static_cast<double>(step) / static_cast<double>(shrink_steps);
                    if (amp < amp_min) continue;
                    const double two_c = 2 * chamfer_pair;
                    const bool full = amp >= two_c;
                    const double body = full ? (2 * two_c + flat_pair) : (2 * amp + flat_pair);
                    const double wave_gap = full ? inter_gap_pair : std::max(inter_gap_pair, pitch_pair - 2 * amp);
                    const std::size_t total_k = 2 * wave_pairs;
                    const double used = static_cast<double>(total_k) * body + static_cast<double>(total_k - 1) * wave_gap;
                    if (used > avail) continue;
                    std::vector<AlignMode> aligns{AlignMode::center};
                    if (avail - used >= flat_pair) {
                        aligns.push_back(AlignMode::start);
                        aligns.push_back(AlignMode::end);
                    }
                    bool step_fit = false;
                    for (const AlignMode align : aligns) {
                        const double start_s = align == AlignMode::start ? (run.ov_start + end_margin_pair)
                                               : align == AlignMode::end ? (run.ov_end - end_margin_pair - used)
                                                                         : (run.ov_start + end_margin_pair + (avail - used) / 2);
                        const std::vector<Point> spine = build_spine_trombone(spine_origin, run.u, run.n, s_entry, s_exit, wave_pairs, amp, chamfer_pair, flat_pair, pitch_pair, inter_gap_pair, start_s, flip);
                        std::vector<Point> pts_p = offset_spine(spine, -run.perp_avg / 2);
                        std::vector<Point> pts_n = offset_spine(spine, run.perp_avg / 2);
                        if (pts_p.size() < 2 || pts_n.size() < 2) continue;
                        pts_p.front() = run.p0;
                        pts_p.back() = run.p1;
                        pts_n.front() = run.n0;
                        pts_n.back() = run.n1;
                        const double cand_p = cur_len_p - run.len_p + polyline_length(pts_p);
                        const double cand_n = cur_len_n - run.len_n + polyline_length(pts_n);
                        const double cand_avg = (cand_p + cand_n) / 2;
                        const double actual_gain = cand_avg - cur_avg;
                        if (actual_gain <= 0 || cand_avg > target_len + half_tol) continue;
                        if (std::abs(cand_p - cand_n) > max_intra_skew) continue;
                        if (actual_gain <= best_gain) continue;
                        const std::size_t probe_mark = world.mark();
                        std::vector<std::size_t> laid_p, laid_n;
                        double new_p = 0, new_n = 0;
                        if (!try_lay_pair_polylines(world, run, orig_p, orig_n, pts_p, pts_n, cls.clearance, cur_len_p, cur_len_n, max_intra_skew, laid_p, laid_n, new_p, new_n)) continue;
                        if (actual_gain >= deficit - half_tol) {
                            replaced[run.id_p] = std::move(laid_p);
                            replaced[run.id_n] = std::move(laid_n);
                            cur_len_p = new_p;
                            cur_len_n = new_n;
                            cur_avg = (cur_len_p + cur_len_n) / 2;
                            total_waves += total_k;
                            done_run = true;
                            step_fit = true;
                            break;
                        }
                        world.rollback(probe_mark);
                        best_gain = actual_gain;
                        best_waves = total_k;
                        best_p = std::move(pts_p);
                        best_n = std::move(pts_n);
                        step_fit = true;
                        break;
                    }
                    if (step_fit) break;
                }
            }
        }
        if (!done_run && best_gain > 0 && !best_p.empty() && !best_n.empty()) {
            std::vector<std::size_t> laid_p, laid_n;
            double new_p = 0, new_n = 0;
            if (try_lay_pair_polylines(world, run, orig_p, orig_n, best_p, best_n, cls.clearance, cur_len_p, cur_len_n, max_intra_skew, laid_p, laid_n, new_p, new_n)) {
                replaced[run.id_p] = std::move(laid_p);
                replaced[run.id_n] = std::move(laid_n);
                cur_len_p = new_p;
                cur_len_n = new_n;
                cur_avg = (cur_len_p + cur_len_n) / 2;
                total_waves += best_waves;
            }
        }
    }
    return total_waves;
}

}

double net_copper_length(const World& world, int net) {
    double total = 0;
    for (std::size_t id = 0; id < world.size(); ++id) {
        if (!world.present(id)) continue;
        const Item& item = world.item(id);
        if (item.kind == ItemKind::track && item.net == net && item.shape.count >= 2)
            total += length_of(item.shape.core[0], item.shape.core[1]);
    }
    return total;
}

MeanderReport match_buses(World& world) {
    MeanderReport report;
    const Board& board = world.board();
    const std::size_t max_rounds = static_cast<std::size_t>(constants::meander_max_rounds.value + meander_extra_rounds.value);

    for (const BusMatchGroup& group : board.bus_matches) {
        ++report.groups;
        const std::size_t mcount = group.members.size();
        std::vector<double> before_lens(mcount, 0);
        std::vector<double> before_copper(mcount, 0);
        for (std::size_t m = 0; m < mcount; ++m) {
            before_lens[m] = member_length(world, group.members[m]);
            for (const int net : group.members[m]) before_copper[m] += net_copper_length(world, net);
        }
        const auto skew_of = [](const std::vector<double>& lens) -> double {
            if (lens.size() < 2) return 0;
            const auto [lo, hi] = std::minmax_element(lens.begin(), lens.end());
            return *hi - *lo;
        };
        const double skew_before = skew_of(before_lens);
        const double tol = static_cast<double>(group.tolerance);

        BusGroupSkew entry;
        entry.name = group.name;
        entry.tolerance = group.tolerance;
        entry.skew_before = skew_before;
        entry.skew_after = skew_before;

        if (skew_before <= tol) {
            entry.matched = true;
            for (std::size_t m = 0; m < mcount; ++m)
                entry.members.push_back({group.members[m], before_lens[m], before_lens[m], 0});
            ++report.matched_groups;
            report.group_skews.push_back(std::move(entry));
            continue;
        }

        const std::size_t group_mark = world.mark();
        const std::size_t before_faults = verify(board, world.routed()).faults();
        std::map<std::size_t, std::vector<std::size_t>> group_replaced;
        std::vector<std::size_t> member_waves(mcount, 0);
        std::size_t group_waves = 0;

        for (std::size_t round = 0; round < max_rounds; ++round) {
            std::vector<double> cur_lens(mcount, 0);
            for (std::size_t m = 0; m < mcount; ++m) cur_lens[m] = member_length(world, group.members[m]);
            const auto [lo_it, hi_it] = std::minmax_element(cur_lens.begin(), cur_lens.end());
            const double max_len = *hi_it;
            if (max_len - *lo_it <= tol) break;

            std::vector<std::size_t> order(mcount);
            for (std::size_t m = 0; m < mcount; ++m) order[m] = m;
            std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
                return cur_lens[a] != cur_lens[b] ? cur_lens[a] < cur_lens[b] : a < b;
            });

            std::size_t round_waves = 0;
            for (const std::size_t m : order) {
                if (max_len - cur_lens[m] <= tol / 2) continue;
                std::size_t added = 0;
                if (group.members[m].size() == 1)
                    added = meander_single_net(world, group.members[m][0], max_len, tol, group_replaced);
                else if (group.members[m].size() == 2)
                    added = meander_diff_pair(world, group.members[m][0], group.members[m][1], max_len, tol, group_replaced);
                member_waves[m] += added;
                round_waves += added;
                group_waves += added;
            }
            if (round_waves == 0) break;
        }

        std::vector<double> after_lens(mcount, 0);
        std::vector<double> after_copper(mcount, 0);
        for (std::size_t m = 0; m < mcount; ++m) {
            after_lens[m] = member_length(world, group.members[m]);
            for (const int net : group.members[m]) after_copper[m] += net_copper_length(world, net);
        }
        double skew_after = skew_of(after_lens);

        if (group_waves > 0) {
            const double max_before = *std::max_element(before_lens.begin(), before_lens.end());
            const double max_after = *std::max_element(after_lens.begin(), after_lens.end());
            double deficit_before = 0.0;
            double deficit_after = 0.0;
            for (std::size_t m = 0; m < mcount; ++m) {
                deficit_before += std::max(0.0, max_before - before_lens[m]);
                deficit_after += std::max(0.0, max_after - after_lens[m]);
            }
            const std::size_t after_faults = verify(board, world.routed()).faults();
            const bool improved = skew_after < skew_before || (skew_after <= skew_before && deficit_after < deficit_before);
            if (after_faults > before_faults || !improved) {
                world.rollback(group_mark);
                after_lens = before_lens;
                after_copper = before_copper;
                skew_after = skew_before;
                group_waves = 0;
                member_waves.assign(mcount, 0);
                group_replaced.clear();
            } else {
                for (auto& [old_id, new_ids] : group_replaced) report.replaced[old_id] = std::move(new_ids);
            }
        }

        double added_copper = 0;
        for (std::size_t m = 0; m < mcount; ++m) {
            added_copper += std::max(0.0, after_copper[m] - before_copper[m]);
            entry.members.push_back({group.members[m], before_lens[m], after_lens[m], member_waves[m]});
        }
        entry.skew_after = skew_after;
        entry.matched = skew_after <= tol;
        entry.waves = group_waves;
        entry.added_length = added_copper;
        if (entry.matched) ++report.matched_groups;
        report.waves += group_waves;
        report.added_length += added_copper;
        report.group_skews.push_back(std::move(entry));
    }

    return report;
}

}
