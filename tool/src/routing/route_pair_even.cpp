#include "route_pair_internal.hpp"

namespace schgen::route {
using namespace pair_detail;
namespace {

constexpr NamedConstant pair_bump_extended_cap{"pair_bump_extended_cap", 4, "pair gaps", "policy",
    "last-resort differential-pair intra-pair bump height cap in multiples of pair gap tried only when lower-profile tiers up to pair_flat cannot close skew"};
constexpr NamedConstant pair_bump_sub_scale{"pair_bump_sub_scale", 0.5, "ratio", "policy",
    "half-height fallback scale on single-gap differential-pair bumps when full pair-gap amplitude is blocked by adjacent tracks in dense buses"};
[[maybe_unused]] constexpr std::array route_pair_even_local_registry{
    pair_bump_extended_cap, pair_bump_sub_scale};

struct EvenParams {
    double limit = 0.0;
    double target = 0.0;
    double orig_gap = 0.0;
    double base_height = 0.0;
    double flat = 0.0;
    bool first_short_at_near = false;
    std::optional<double> near_skew;
};

struct EvenBackup {
    std::size_t orig_mark = 0;
    std::vector<std::size_t> orig_first_items;
    std::vector<std::size_t> orig_second_items;
    std::vector<std::size_t> orig_first_trunk;
    std::vector<std::size_t> orig_second_trunk;
    double orig_first_length = 0.0;
    double orig_second_length = 0.0;
    std::size_t orig_bumps = 0;

    static EvenBackup capture(const World& world, const PairResult& result) {
        return {world.mark(), result.first_items, result.second_items, result.first_trunk, result.second_trunk,
                result.first_length, result.second_length, result.bumps};
    }

    void restore(World& world, PairResult& result) const {
        world.rollback(orig_mark);
        result.first_items = orig_first_items;
        result.second_items = orig_second_items;
        result.first_trunk = orig_first_trunk;
        result.second_trunk = orig_second_trunk;
        result.first_length = orig_first_length;
        result.second_length = orig_second_length;
        result.bumps = orig_bumps;
    }
};

struct BumpScore {
    double abs_gap = 0.0;
    double peak_phase = 0.0;
};

bool better_bump_score(const BumpScore& a, const BumpScore& b, double orig_gap, double limit) {
    if (a.abs_gap > std::abs(orig_gap) && b.abs_gap <= std::abs(orig_gap)) return false;
    if (b.abs_gap > std::abs(orig_gap) && a.abs_gap <= std::abs(orig_gap)) return true;
    const bool a_ok = a.abs_gap <= limit;
    const bool b_ok = b.abs_gap <= limit;
    if (a_ok != b_ok) return a_ok;
    if (!a_ok) return a.abs_gap < b.abs_gap;
    const bool a_phase = a.peak_phase <= limit;
    const bool b_phase = b.peak_phase <= limit;
    if (a_phase != b_phase) return a_phase;
    if (std::abs(a.peak_phase - b.peak_phase) > 1.0) return a.peak_phase < b.peak_phase;
    return a.abs_gap < b.abs_gap;
}

std::vector<std::size_t> build_bump_mults(std::size_t cap, double base_height, double flat, double span, double owed) {
    std::vector<std::size_t> mults;
    for (std::size_t mult = 1; mult <= cap; ++mult) {
        const double h = static_cast<double>(mult) * base_height;
        const double g = 2.0 * h * (std::sqrt(2.0) - 1.0), s = 2.0 * h + 2.0 * flat;
        if (span >= flat + s && static_cast<double>(static_cast<std::size_t>((span - flat) / s)) * g >= owed) {
            mults.push_back(mult);
            break;
        }
    }
    for (std::size_t mult = cap; mult >= 1; --mult)
        if (std::find(mults.begin(), mults.end(), mult) == mults.end()) mults.push_back(mult);
    return mults;
}

void splice_laid_segments(std::vector<std::size_t>& vec, std::size_t target_id, const std::vector<std::size_t>& laid) {
    const auto place = std::find(vec.begin(), vec.end(), target_id);
    if (place == vec.end()) return;
    const std::size_t where = static_cast<std::size_t>(place - vec.begin());
    vec.erase(place);
    vec.insert(vec.begin() + static_cast<std::ptrdiff_t>(where), laid.begin(), laid.end());
}

bool try_lay_bump_line(World& world, PairResult& result, std::size_t run_id, const Item& straight,
                       Point from, Point to, double span, double along_x, double along_y,
                       double out_x, double out_y, std::size_t count, double rise, double stride,
                       double base_offset, const EvenParams& params, bool lengthen_first, double& out_delta) {
    const Board& board = world.board();
    const auto at = [&](double along, double out) {
        return Point{from.x + static_cast<Nm>(std::llround(along_x * along + out_x * out)),
                     from.y + static_cast<Nm>(std::llround(along_y * along + out_y * out))};
    };
    std::vector<Point> line;
    line.reserve(2 + count * (2 + 2));
    line.push_back(from);
    for (std::size_t bump = 0; bump < count; ++bump) {
        const double start = base_offset + static_cast<double>(bump) * stride;
        line.push_back(at(start, 0.0));
        line.push_back(at(start + rise, rise));
        line.push_back(at(start + rise + params.flat, rise));
        line.push_back(at(start + 2.0 * rise + params.flat, 0.0));
    }
    line.push_back(to);
    line = clean_pair_polyline(line);
    if (line.size() <= 2) return false;
    const std::size_t mark = world.mark();
    world.remove(run_id);
    std::vector<std::size_t> laid;
    laid.reserve(line.size());
    double total = 0.0;
    bool clear = true;
    for (std::size_t point = 0; clear && point + 1 < line.size(); ++point) {
        const double seg_len = length_of(line[point], line[point + 1]);
        if (seg_len < constants::min_pair_segment.value) continue;
        const Item piece{ItemKind::track, straight.net, straight.first, straight.last,
                         capsule(line[point], line[point + 1], straight.shape.radius), 0, {}, 0};
        clear = within(piece.shape, board.outline, board.rules.edge_clearance) && world.clear_of(piece) && !crosses_split(world, piece);
        if (!clear) break;
        laid.push_back(world.add(piece));
        total += seg_len;
    }
    if (!clear || laid.size() <= 1) {
        world.rollback(mark);
        return false;
    }
    std::vector<std::size_t>& items = lengthen_first ? result.first_items : result.second_items;
    std::vector<std::size_t>& trunk = lengthen_first ? result.first_trunk : result.second_trunk;
    double& length = lengthen_first ? result.first_length : result.second_length;
    splice_laid_segments(items, run_id, laid);
    splice_laid_segments(trunk, run_id, laid);
    const double added = total - span;
    length += added;
    result.bumps += count;
    out_delta = added;
    return true;
}

bool try_bump_with_height(World& world, PairResult& result, std::size_t run_id, const Item& straight,
                          Point from, Point to, double span, double along_x, double along_y,
                          double out_x, double out_y, double height, const EvenParams& params,
                          double owed, bool lengthen_first, double& out_delta) {
    const double gain_unit = 2.0 * (std::sqrt(2.0) - 1.0);
    const double gain = height * gain_unit;
    const double stride = 2.0 * height + 2.0 * params.flat;
    if (height < constants::min_bump_amplitude.value || span < params.flat + stride) return false;
    const std::size_t wanted = static_cast<std::size_t>(std::ceil(owed / gain));
    for (std::size_t count = std::min(wanted, static_cast<std::size_t>((span - params.flat) / stride)); count > 0; --count) {
        const double rise = std::min(height, owed / (static_cast<double>(count) * gain_unit));
        if (rise < constants::min_bump_amplitude.value) continue;
        const double total_used = static_cast<double>(count - 1) * stride + 2.0 * rise + params.flat;
        const double max_offset = span - params.flat - total_used;
        std::vector<double> offsets{params.flat};
        if (max_offset > params.flat) {
            offsets.push_back((params.flat + max_offset) / 2.0);
            offsets.push_back(max_offset);
        }
        for (const double base_offset : offsets)
            if (try_lay_bump_line(world, result, run_id, straight, from, to, span, along_x, along_y,
                                  out_x, out_y, count, rise, stride, base_offset, params, lengthen_first, out_delta))
                return true;
    }
    return false;
}

bool bump_run(World& world, PairResult& result, const EvenParams& params, std::size_t run_index,
              bool lengthen_first, bool dir_from_near, std::size_t cap, double owed, double& out_delta) {
    out_delta = 0.0;
    if (owed <= 0.0) return false;
    const std::size_t slot = lengthen_first ? 0 : 1;
    const std::array<std::size_t, 2>& run = result.runs[run_index];
    const Item straight = world.item(run[slot]);
    const Item& partner = world.item(run[1 - slot]);
    const Point from = straight.shape.core[dir_from_near ? 0 : 1], to = straight.shape.core[dir_from_near ? 1 : 0];
    const double span = length_of(from, to);
    const double min_height = std::max(constants::min_bump_amplitude.value, pair_bump_sub_scale.value * params.base_height);
    if (span < params.flat + 2.0 * min_height + 2.0 * params.flat) return false;
    const double along_x = static_cast<double>(to.x - from.x) / span, along_y = static_cast<double>(to.y - from.y) / span;
    double out_x = -along_y, out_y = along_x;
    const Point beside = partner.shape.core[0];
    if (out_x * static_cast<double>(from.x - beside.x) + out_y * static_cast<double>(from.y - beside.y) < 0.0) {
        out_x = -out_x;
        out_y = -out_y;
    }
    const std::vector<std::size_t> mults = build_bump_mults(cap, params.base_height, params.flat, span, owed);
    for (const std::size_t mult : mults)
        if (try_bump_with_height(world, result, run[slot], straight, from, to, span, along_x, along_y,
                                 out_x, out_y, static_cast<double>(mult) * params.base_height, params, owed, lengthen_first, out_delta))
            return true;
    const double sub_height = pair_bump_sub_scale.value * params.base_height;
    return try_bump_with_height(world, result, run[slot], straight, from, to, span, along_x, along_y,
                                out_x, out_y, sub_height, params, owed, lengthen_first, out_delta);
}

BumpScore run_single_even(World& world, PairResult& result, const EvenBackup& backup, const EvenParams& params, std::size_t cap) {
    backup.restore(world, result);
    double gap = params.orig_gap;
    double near_rem = params.near_skew ? *params.near_skew : 0.0;
    if (std::abs(gap) <= params.target)
        return {std::abs(gap), params.near_skew ? std::max(std::abs(near_rem), std::abs(gap)) : std::abs(gap)};
    const bool lengthen_first = gap < 0.0;
    const bool from_near = lengthen_first == params.first_short_at_near;
    for (std::size_t step = 0; step < result.runs.size() && std::abs(gap) > params.target / 2.0; ++step) {
        const std::size_t run_index = from_near ? step : result.runs.size() - 1 - step;
        double added = 0.0;
        if (bump_run(world, result, params, run_index, lengthen_first, from_near, cap, std::abs(gap) - params.target / 2.0, added)) {
            const double signed_added = lengthen_first ? added : -added;
            gap += signed_added;
            if (from_near && step == 0) near_rem += signed_added;
        }
    }
    return {std::abs(gap), params.near_skew ? std::max(std::abs(near_rem), std::abs(gap)) : std::abs(gap)};
}

BumpScore run_local_even(World& world, PairResult& result, const EvenBackup& backup, const EvenParams& params, std::size_t cap) {
    backup.restore(world, result);
    double gap = params.orig_gap;
    double near_rem = *params.near_skew;
    std::vector<char> used(result.runs.size(), 0);
    const std::size_t near_end = result.runs.size() - 1;
    for (std::size_t step = 0; step < near_end && std::abs(near_rem) > params.target / 2.0; ++step) {
        const bool near_first = near_rem < 0.0;
        double added = 0.0;
        if (bump_run(world, result, params, step, near_first, true, cap, std::abs(near_rem), added)) {
            used[step] = 1;
            const double signed_added = near_first ? added : -added;
            near_rem += signed_added;
            gap += signed_added;
        }
    }
    if (std::abs(gap) > params.target / 2.0) {
        const bool far_first = gap < 0.0;
        for (std::size_t step = result.runs.size(); step-- > 0 && std::abs(gap) > params.target / 2.0;) {
            if (used[step]) continue;
            double added = 0.0;
            if (bump_run(world, result, params, step, far_first, false, cap, std::abs(gap) - params.target / 2.0, added)) {
                used[step] = 1;
                gap += far_first ? added : -added;
            }
        }
    }
    return {std::abs(gap), std::max(std::abs(near_rem), std::abs(gap))};
}

}

void even_out(World& world, const NetClass& entry, Nm most, PairResult& result, bool first_short_at_near,
              double prior_skew, std::optional<double> near_skew) {
    const double limit = static_cast<double>(most);
    const double target = limit > 0.0 ? std::min(limit, constants::pair_target_skew.value) : 0.0;
    const double orig_gap = prior_skew + result.first_length - result.second_length;
    const bool can_local = near_skew && result.runs.size() >= 2 && std::abs(*near_skew) > target / 2.0;
    const bool need_near = can_local && std::abs(*near_skew) > limit;
    if (limit <= 0.0 || (std::abs(orig_gap) <= target && !need_near)) return;
    const EvenParams params{limit, target, orig_gap, static_cast<double>(entry.pair_gap),
                            constants::pair_flat.value * static_cast<double>(entry.pair_width), first_short_at_near, near_skew};
    const std::size_t max_mult = static_cast<std::size_t>(constants::pair_flat.value);
    const std::size_t soft_cap = std::min(max_mult, static_cast<std::size_t>(constants::pair_bump_cap.value));
    const std::size_t ext_cap = static_cast<std::size_t>(pair_bump_extended_cap.value);
    const EvenBackup backup = EvenBackup::capture(world, result);
    std::vector<std::size_t> tiers{1};
    if (soft_cap > 1) tiers.push_back(soft_cap);
    if (max_mult > soft_cap) tiers.push_back(max_mult);
    if (ext_cap > max_mult) tiers.push_back(ext_cap);
    BumpScore best_score{std::abs(orig_gap), near_skew ? std::max(std::abs(*near_skew), std::abs(orig_gap)) : std::abs(orig_gap)};
    std::size_t best_cap = 0, last_cap = 0;
    bool best_local = false, last_local = false;
    for (const std::size_t cap : tiers) {
        if (can_local) {
            const BumpScore local_score = run_local_even(world, result, backup, params, cap);
            last_cap = cap;
            last_local = true;
            if (better_bump_score(local_score, best_score, orig_gap, limit)) {
                best_score = local_score;
                best_cap = cap;
                best_local = true;
            }
            if (best_score.abs_gap <= target && best_score.peak_phase <= limit) return;
        }
        if (std::abs(orig_gap) > target) {
            const BumpScore single_score = run_single_even(world, result, backup, params, cap);
            last_cap = cap;
            last_local = false;
            if (better_bump_score(single_score, best_score, orig_gap, limit)) {
                best_score = single_score;
                best_cap = cap;
                best_local = false;
            }
            if (best_score.abs_gap <= target && (!can_local || best_score.peak_phase <= limit)) return;
        }
    }
    if (best_cap == 0) {
        backup.restore(world, result);
        return;
    }
    if (best_cap != last_cap || best_local != last_local) {
        if (best_local) run_local_even(world, result, backup, params, best_cap);
        else run_single_even(world, result, backup, params, best_cap);
    }
}

}
