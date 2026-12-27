#include "route_guard_internal.hpp"

namespace schgen::route {
using namespace guard_detail;

namespace {

using Pour = GuardDetail::Pour;
using Judge = GuardDetail::Judge;
using Tile = GuardDetail::Tile;
using Site = GuardDetail::Site;
using CutDigest = GuardDetail::CutDigest;
using ParallelHoleKey = GuardDetail::ParallelHoleKey;
using ParallelGroupKey = GuardDetail::ParallelGroupKey;
using ParallelRejectCore = GuardDetail::ParallelRejectCore;
using Scratch = GuardDetail::Scratch;

struct GroupEnvelope {
    Item env;
    Point center{};
    Nm radius = 0;
    int common_net = no_net;
    bool same_net = true;
    bool any_drilled = false;
};

GroupEnvelope compute_group_envelope(const std::vector<Item>& holes) {
    GroupEnvelope out;
    Nm min_x = std::numeric_limits<Nm>::max(), max_x = std::numeric_limits<Nm>::min();
    Nm min_y = std::numeric_limits<Nm>::max(), max_y = std::numeric_limits<Nm>::min();
    std::size_t min_first = std::numeric_limits<std::size_t>::max(), max_last = 0;
    for (const Item& hole : holes) {
        if (!drilled_item(hole)) continue;
        if (!out.any_drilled) {
            out.common_net = hole.net;
            out.any_drilled = true;
        } else if (hole.net != out.common_net) {
            out.same_net = false;
        }
        min_first = std::min(min_first, hole.first);
        max_last = std::max(max_last, hole.last);
        for (std::uint8_t k = 0; k < hole.shape.count; ++k) {
            const Point pt = hole.shape.core[k];
            min_x = std::min(min_x, pt.x);
            max_x = std::max(max_x, pt.x);
            min_y = std::min(min_y, pt.y);
            max_y = std::max(max_y, pt.y);
        }
    }
    if (!out.any_drilled) return out;
    out.center = {(min_x + max_x) / 2, (min_y + max_y) / 2};
    Nm env_r = 0, env_drill = 0;
    for (const Item& hole : holes) {
        if (!drilled_item(hole)) continue;
        for (std::uint8_t k = 0; k < hole.shape.count; ++k) {
            const Nm dist = static_cast<Nm>(std::ceil(length_of(out.center, hole.shape.core[k])));
            env_r = std::max(env_r, dist + hole.shape.radius);
            env_drill = std::max(env_drill, 2 * dist + hole.drill);
        }
    }
    env_drill = std::max(env_drill, Nm{1});
    out.radius = env_r;
    out.env = Item{ItemKind::via, out.same_net ? out.common_net : no_net, min_first, max_last, disc(out.center, env_r), env_drill, {}, 0};
    return out;
}

bool admits_non_parallel_pour_group(const PourGuard& guard, Pour& pour, const std::vector<Item>& holes,
                                    const GroupEnvelope& group_env) {
    GuardDetail::refresh_pour(guard, pour);
    std::vector<std::size_t>& scratch_cells = GuardDetail::group_cells_scratch(guard);
    if (GuardDetail::check_single_pour_block_safe(guard, pour, group_env.env, group_env.center)) {
        if (GuardDetail::verify(guard)) {
            GuardDetail::fill_pierced_unblocked(guard, pour, holes, scratch_cells);
            if (!scratch_cells.empty() && !GuardDetail::keeps_pour(guard, pour, scratch_cells))
                throw RouteError("route: the pour guard's cached block-safe verdict for a hole group at " + std::to_string(layout::to_mm(group_env.center.x)) + "," +
                                 std::to_string(layout::to_mm(group_env.center.y)) + " differs from the verdict judged again");
        }
        return true;
    }
    GuardDetail::fill_pierced_unblocked(guard, pour, holes, scratch_cells);
    if (scratch_cells.empty()) return true;
    const Site group_key{group_env.center.x, group_env.center.y, group_env.radius};
    Tile& tile = GuardDetail::tile_of_pour(guard, pour, group_key);
    const CutDigest digest = GuardDetail::digest(scratch_cells);
    const auto cut_found = tile.digest_cuts.find(digest);
    if (cut_found != tile.digest_cuts.end()) {
        const bool kept = cut_found->second.kept;
        if (GuardDetail::verify(guard) && GuardDetail::keeps_pour(guard, pour, scratch_cells) != kept)
            throw RouteError("route: the pour guard's cached group cut verdict at " + std::to_string(layout::to_mm(group_env.center.x)) + "," +
                             std::to_string(layout::to_mm(group_env.center.y)) + " differs from the verdict judged again");
        return kept;
    }
    if (GuardDetail::keeps_zero_reroute_pour(guard, pour, scratch_cells)) {
        GuardDetail::cache_digest(guard, tile, pour, digest, scratch_cells, group_env.center, group_env.radius, true);
        return true;
    }
    bool single_rejected = false;
    for (const Item& hole : holes) {
        if (!drilled_item(hole) || hole.net == pour.net || !GuardDetail::touches_pour(guard, pour, hole)) continue;
        if (!GuardDetail::admits_pour(guard, pour, hole)) {
            single_rejected = true;
            break;
        }
    }
    const bool kept = !single_rejected && GuardDetail::keeps_pour(guard, pour, scratch_cells);
    GuardDetail::cache_digest(guard, tile, pour, digest, scratch_cells, group_env.center, group_env.radius, kept);
    return kept;
}

void fill_parallel_group_key(const std::unordered_set<int>& parallel_nets, const std::vector<Item>& group_holes, ParallelGroupKey& key) {
    key.holes.clear();
    for (const Item& hole : group_holes) {
        if (!drilled_item(hole)) continue;
        ParallelHoleKey hk;
        hk.count = static_cast<std::int64_t>(hole.shape.count);
        for (std::uint8_t k = 0; k < hole.shape.count; ++k) hk.core[k] = hole.shape.core[k];
        hk.radius = hole.shape.radius;
        hk.first = static_cast<std::int64_t>(hole.first);
        hk.last = static_cast<std::int64_t>(hole.last);
        hk.net = static_cast<std::int64_t>(parallel_nets.count(hole.net) != 0 ? hole.net : no_net);
        key.holes.push_back(hk);
    }
    std::sort(key.holes.begin(), key.holes.end());
    key.holes.erase(std::unique(key.holes.begin(), key.holes.end()), key.holes.end());
    key.hash = std::hash<std::string_view>{}(
        std::string_view(reinterpret_cast<const char*>(key.holes.data()), key.holes.size() * sizeof(ParallelHoleKey)));
}

CutDigest combined_pour_digest(const std::vector<std::size_t>& touched_pours, const std::vector<std::vector<std::size_t>>& pour_cells,
                              std::uint32_t& total_count) {
    std::uint64_t h1 = splitmix_gamma.value;
    std::uint64_t h2 = splitmix_second.value;
    total_count = 0;
    for (std::size_t ti = 0; ti < touched_pours.size(); ++ti) {
        const std::vector<std::size_t>& cells = pour_cells[ti];
        if (cells.empty()) continue;
        const CutDigest pd = GuardDetail::digest(cells);
        const std::uint64_t p_tag = static_cast<std::uint64_t>(touched_pours[ti]);
        h1 = splitmix(h1 ^ pd.h1 ^ (p_tag * splitmix_first.value) ^ static_cast<std::uint64_t>(pd.count));
        h2 = splitmix(h2 + pd.h2 + (p_tag ^ splitmix_gamma.value) + static_cast<std::uint64_t>(pd.count));
        total_count += pd.count;
    }
    return {h1, h2, total_count};
}

bool hits_parallel_reject_core(const std::vector<ParallelRejectCore>& cores, const std::vector<std::size_t>& touched_pours,
                               const std::vector<Box>& curr_windows, const std::vector<std::vector<std::size_t>>& pour_cells) {
    for (std::size_t ci = cores.size(); ci-- > 0;) {
        const ParallelRejectCore& entry = cores[ci];
        if (entry.pours.size() > touched_pours.size()) continue;
        std::size_t ti = 0;
        bool matched = true;
        for (std::size_t ei = 0; ei < entry.pours.size(); ++ei) {
            while (ti < touched_pours.size() && touched_pours[ti] < entry.pours[ei]) ++ti;
            if (ti == touched_pours.size() || touched_pours[ti] != entry.pours[ei] ||
                !window_covers(entry.windows[ei], curr_windows[ti]) ||
                entry.cells[ei].size() > pour_cells[ti].size() ||
                !std::includes(pour_cells[ti].begin(), pour_cells[ti].end(), entry.cells[ei].begin(), entry.cells[ei].end())) {
                matched = false;
                break;
            }
        }
        if (matched) return true;
    }
    return false;
}

void cache_eroded_or_exact_reject(const PourGuard& guard, const std::vector<std::size_t>& touched_pours,
                                  const std::vector<std::size_t>& touched_groups, const std::vector<Box>& curr_windows,
                                  const std::vector<std::vector<std::size_t>>& base_cells, const std::vector<Box>& base_used_windows) {
    const std::vector<Pour>& pours = GuardDetail::pours(guard);
    std::vector<std::vector<std::size_t>> eroded_cells(touched_pours.size());
    bool any_eroded = false;
    for (std::size_t ti = 0; ti < touched_pours.size(); ++ti) {
        eroded_cells[ti] = GuardDetail::erode_8(guard, pours[touched_pours[ti]], base_cells[ti]);
        if (!eroded_cells[ti].empty()) any_eroded = true;
    }
    if (any_eroded) {
        std::vector<Box> pad_min_windows(pours.size());
        const Nm pad = static_cast<Nm>(constants::gang_reject_erode_pad.value);
        for (std::size_t ti = 0; ti < touched_pours.size(); ++ti) {
            const Pour& pour = pours[touched_pours[ti]];
            const Box& cw = curr_windows[ti];
            pad_min_windows[touched_pours[ti]] = {
                std::max<Nm>(0, cw.x0 - pad),
                std::max<Nm>(0, cw.y0 - pad),
                std::min(pour.picture.columns - 1, cw.x1 + pad),
                std::min(pour.picture.rows - 1, cw.y1 + pad)
            };
        }
        std::vector<Box> eroded_used_windows;
        std::size_t eti = 0;
        if (!GuardDetail::keeps_parallel_fn(guard, touched_pours, touched_groups,
                                            [&](const Pour&) { return eroded_cells[eti++]; },
                                            nullptr, &pad_min_windows, &eroded_used_windows)) {
            std::vector<Box> compact_wins;
            compact_wins.reserve(touched_pours.size());
            for (const std::size_t pour_idx : touched_pours) compact_wins.push_back(eroded_used_windows[pour_idx]);
            GuardDetail::record_reject_core(guard, touched_pours, std::move(eroded_cells), std::move(compact_wins));
            return;
        }
    }
    std::vector<Box> compact_wins;
    compact_wins.reserve(touched_pours.size());
    for (const std::size_t pour_idx : touched_pours) compact_wins.push_back(base_used_windows[pour_idx]);
    GuardDetail::record_reject_core(guard, touched_pours, base_cells, std::move(compact_wins));
}

bool any_single_hole_rejected_parallel(const PourGuard& guard, const std::vector<Item>& holes,
                                       const std::vector<std::size_t>& touched_pours) {
    const std::vector<Pour>& pours = GuardDetail::pours(guard);
    for (const Item& hole : holes) {
        if (!drilled_item(hole)) continue;
        for (const std::size_t pour_idx : touched_pours)
            if (hole.net == pours[pour_idx].net) return false;
    }
    for (const Item& hole : holes) {
        if (!drilled_item(hole)) continue;
        bool touches_any = false;
        for (const std::size_t pour_idx : touched_pours) {
            if (GuardDetail::touches_pour(guard, pours[pour_idx], hole)) {
                touches_any = true;
                break;
            }
        }
        if (touches_any && !GuardDetail::admits_one(guard, hole)) return true;
    }
    return false;
}

std::vector<Item> pick_gang_subset(const std::vector<Item>& holes, Point center) {
    const std::size_t target = static_cast<std::size_t>(constants::gang_subset_target.value);
    std::size_t idx_min_x = holes.size(), idx_max_x = holes.size(), idx_min_y = holes.size(), idx_max_y = holes.size(), idx_ctr = holes.size();
    Nm min_bx = std::numeric_limits<Nm>::max(), max_bx = std::numeric_limits<Nm>::min();
    Nm min_by = std::numeric_limits<Nm>::max(), max_by = std::numeric_limits<Nm>::min();
    __int128 best_ctr_d2 = std::numeric_limits<__int128>::max();
    for (std::size_t i = 0; i < holes.size(); ++i) {
        if (!drilled_item(holes[i])) continue;
        const Box b = holes[i].shape.bound();
        if (b.x0 < min_bx) { min_bx = b.x0; idx_min_x = i; }
        if (b.x1 > max_bx) { max_bx = b.x1; idx_max_x = i; }
        if (b.y0 < min_by) { min_by = b.y0; idx_min_y = i; }
        if (b.y1 > max_by) { max_by = b.y1; idx_max_y = i; }
        const Point hc = drill_center(holes[i]);
        const __int128 dx = static_cast<__int128>(hc.x) - static_cast<__int128>(center.x);
        const __int128 dy = static_cast<__int128>(hc.y) - static_cast<__int128>(center.y);
        const __int128 d2 = dx * dx + dy * dy;
        if (d2 < best_ctr_d2) { best_ctr_d2 = d2; idx_ctr = i; }
    }
    std::vector<Item> sub;
    std::vector<std::size_t> sub_indices;
    for (const std::size_t idx : {idx_min_x, idx_max_x, idx_min_y, idx_max_y, idx_ctr}) {
        if (idx < holes.size() && sub_indices.size() < target &&
            std::find(sub_indices.begin(), sub_indices.end(), idx) == sub_indices.end()) {
            sub_indices.push_back(idx);
            sub.push_back(holes[idx]);
        }
    }
    return sub;
}

bool resolve_subset_cached(const PourGuard& guard, const ParallelGroupKey& sub_key, const CutDigest& sub_digest,
                           bool sub_windows_cover, bool& sub_kept) {
    if (!sub_windows_cover) return false;
    auto& group_verdicts = GuardDetail::parallel_group_verdicts(guard);
    const auto sub_v = group_verdicts.find(sub_key);
    if (sub_v != group_verdicts.end()) {
        sub_kept = sub_v->second;
        return true;
    }
    auto& digest_cuts = GuardDetail::parallel_digest_cuts(guard);
    const auto sub_d = digest_cuts.find(sub_digest);
    if (sub_d != digest_cuts.end()) {
        sub_kept = sub_d->second;
        group_verdicts.emplace(sub_key, sub_kept);
        return true;
    }
    return false;
}

bool gang_subset_rejects_parallel(const PourGuard& guard, const std::vector<Item>& holes, Point center,
                                  const std::vector<std::size_t>& touched_pours, const std::vector<std::size_t>& touched_groups,
                                  const std::vector<Box>& curr_windows) {
    if (holes.size() < static_cast<std::size_t>(constants::gang_subset_min.value)) return false;
    const std::vector<Item> sub = pick_gang_subset(holes, center);
    if (sub.empty() || sub.size() >= holes.size()) return false;
    const std::vector<Pour>& pours = GuardDetail::pours(guard);
    for (const std::size_t pour_idx : touched_pours)
        if (!std::any_of(sub.begin(), sub.end(), [&](const Item& sh) { return GuardDetail::touches_pour(guard, pours[pour_idx], sh); }))
            return false;
    ParallelGroupKey sub_key;
    fill_parallel_group_key(GuardDetail::parallel_nets(guard), sub, sub_key);
    std::vector<std::vector<std::size_t>> sub_cells(touched_pours.size());
    std::vector<Box> sub_windows(touched_pours.size());
    bool sub_windows_cover = true;
    for (std::size_t ti = 0; ti < touched_pours.size(); ++ti) {
        GuardDetail::fill_pierced_unblocked(guard, pours[touched_pours[ti]], sub, sub_cells[ti]);
        sub_windows[ti] = GuardDetail::far_window(pours[touched_pours[ti]], sub_cells[ti]);
        if (!window_covers(sub_windows[ti], curr_windows[ti])) sub_windows_cover = false;
    }
    std::uint32_t sub_total_count = 0;
    const CutDigest sub_digest = combined_pour_digest(touched_pours, sub_cells, sub_total_count);
    if (sub_total_count == 0) return false;
    bool sub_kept = true;
    std::vector<Box> sub_used_windows;
    if (!resolve_subset_cached(guard, sub_key, sub_digest, sub_windows_cover, sub_kept)) {
        std::size_t sub_zero_ti = 0;
        if (GuardDetail::parallel_zero_reroute_fn(guard, touched_pours, touched_groups, [&](const Pour&) { return sub_cells[sub_zero_ti++]; })) {
            sub_kept = true;
        } else {
            std::vector<Box> min_wins_by_pour;
            const std::vector<Box>* min_wins_ptr = nullptr;
            if (!sub_windows_cover) {
                min_wins_by_pour.resize(pours.size());
                for (std::size_t ti = 0; ti < touched_pours.size(); ++ti) min_wins_by_pour[touched_pours[ti]] = curr_windows[ti];
                min_wins_ptr = &min_wins_by_pour;
            }
            std::size_t sub_keep_ti = 0;
            sub_kept = GuardDetail::keeps_parallel_fn(guard, touched_pours, touched_groups, [&](const Pour&) { return sub_cells[sub_keep_ti++]; },
                                                      nullptr, min_wins_ptr, &sub_used_windows);
        }
        if (sub_windows_cover) {
            auto& digest_cuts = GuardDetail::parallel_digest_cuts(guard);
            if (digest_cuts.size() < static_cast<std::size_t>(constants::parallel_digest_cuts_cap.value)) digest_cuts.emplace(sub_digest, sub_kept);
            GuardDetail::parallel_group_verdicts(guard).emplace(sub_key, sub_kept);
        }
    }
    if (sub_kept) return false;
    if (sub_used_windows.empty()) {
        sub_used_windows.resize(pours.size());
        for (std::size_t ti = 0; ti < touched_pours.size(); ++ti) sub_used_windows[touched_pours[ti]] = sub_windows[ti];
    }
    cache_eroded_or_exact_reject(guard, touched_pours, touched_groups, curr_windows, sub_cells, sub_used_windows);
    return true;
}

bool admits_parallel_group_pours(const PourGuard& guard, const std::vector<Item>& holes, const GroupEnvelope& group_env,
                                 const std::vector<std::size_t>& touched_pours, std::vector<std::size_t>& touched_groups) {
    GuardDetail::refresh_touched_pours_and_groups(guard, touched_pours, touched_groups);
    const auto check_parallel_group = [&](bool kept) {
        if (GuardDetail::verify(guard) &&
            GuardDetail::keeps_parallel_fn(guard, touched_pours, touched_groups, [&](const Pour& pour) { return GuardDetail::pierced_unblocked_grp(guard, pour, holes); }) != kept)
            throw RouteError("route: the pour guard's cached parallel group verdict at " + std::to_string(layout::to_mm(group_env.center.x)) + "," +
                             std::to_string(layout::to_mm(group_env.center.y)) + " differs from the verdict judged again");
        return kept;
    };
    ParallelGroupKey& group_key = GuardDetail::parallel_group_key_scratch(guard);
    fill_parallel_group_key(GuardDetail::parallel_nets(guard), holes, group_key);
    auto& group_verdicts = GuardDetail::parallel_group_verdicts(guard);
    const auto found = group_verdicts.find(group_key);
    if (found != group_verdicts.end()) return check_parallel_group(found->second);
    const std::vector<Pour>& pours = GuardDetail::pours(guard);
    const int cache_net = (group_env.same_net && GuardDetail::parallel_nets(guard).count(group_env.common_net) != 0) ? group_env.common_net : no_net;
    if (GuardDetail::check_parallel_block_safe(guard, group_env.env, group_env.center, pours[touched_pours.front()].picture.step,
                                               group_env.env.first, group_env.env.last, cache_net))
        return check_parallel_group(true);
    Scratch& scratch = GuardDetail::scratch(guard);
    scratch.group_pour_cells.resize(touched_pours.size());
    for (std::size_t ti = 0; ti < touched_pours.size(); ++ti)
        GuardDetail::fill_pierced_unblocked(guard, pours[touched_pours[ti]], holes, scratch.group_pour_cells[ti]);
    std::uint32_t total_count = 0;
    const CutDigest digest = combined_pour_digest(touched_pours, scratch.group_pour_cells, total_count);
    if (total_count == 0) return check_parallel_group(true);
    auto& digest_cuts = GuardDetail::parallel_digest_cuts(guard);
    const auto digest_found = digest_cuts.find(digest);
    if (digest_found != digest_cuts.end()) return check_parallel_group(digest_found->second);
    std::size_t zero_ti = 0;
    bool kept = GuardDetail::parallel_zero_reroute_fn(guard, touched_pours, touched_groups, [&](const Pour&) { return scratch.group_pour_cells[zero_ti++]; });
    if (!kept && !any_single_hole_rejected_parallel(guard, holes, touched_pours)) {
        std::vector<Box> curr_windows(touched_pours.size());
        for (std::size_t ti = 0; ti < touched_pours.size(); ++ti)
            curr_windows[ti] = GuardDetail::far_window(pours[touched_pours[ti]], scratch.group_pour_cells[ti]);
        if (hits_parallel_reject_core(GuardDetail::parallel_reject_cores(guard), touched_pours, curr_windows, scratch.group_pour_cells) ||
            gang_subset_rejects_parallel(guard, holes, group_env.center, touched_pours, touched_groups, curr_windows)) {
            if (digest_cuts.size() < static_cast<std::size_t>(constants::parallel_digest_cuts_cap.value)) digest_cuts.emplace(digest, false);
            group_verdicts.emplace(group_key, false);
            return check_parallel_group(false);
        }
        std::vector<Box> full_used_windows;
        std::size_t keep_ti = 0;
        kept = GuardDetail::keeps_parallel_fn(guard, touched_pours, touched_groups, [&](const Pour&) { return scratch.group_pour_cells[keep_ti++]; },
                                              nullptr, nullptr, &full_used_windows);
        if (!kept) cache_eroded_or_exact_reject(guard, touched_pours, touched_groups, curr_windows, scratch.group_pour_cells, full_used_windows);
    }
    if (digest_cuts.size() < static_cast<std::size_t>(constants::parallel_digest_cuts_cap.value)) digest_cuts.emplace(digest, kept);
    group_verdicts.emplace(group_key, kept);
    return check_parallel_group(kept);
}

}

Box PourGuard::far_window_of(const Pour& pour, const std::vector<std::size_t>& cells, Nm pad) {
    const Nm cols = pour.picture.columns, rows = pour.picture.rows;
    if (cells.empty() || cols <= 0 || rows <= 0) return {0, 0, std::max<Nm>(0, cols - 1), std::max<Nm>(0, rows - 1)};
    Nm lc = cols, lr = rows, hc = -1, hr = -1;
    for (const std::size_t at : cells) {
        const Nm r = static_cast<Nm>(at) / cols;
        const Nm c = static_cast<Nm>(at) - r * cols;
        lc = std::min(lc, c);
        hc = std::max(hc, c);
        lr = std::min(lr, r);
        hr = std::max(hr, r);
    }
    const Nm far_w = static_cast<Nm>(std::max(constants::reroute_reach.value, constants::reroute_far.value));
    const Nm reach = far_w * (std::max(hc - lc, hr - lr) + 1) + pad;
    return {std::max<Nm>(0, lc - reach), std::max<Nm>(0, lr - reach), std::min(cols - 1, hc + reach), std::min(rows - 1, hr + reach)};
}

std::vector<std::size_t> PourGuard::erode_cells_8(const Pour& pour, const std::vector<std::size_t>& cells) const {
    if (cells.empty()) return {};
    const Nm cols = pour.picture.columns, rows = pour.picture.rows;
    Scratch& work = scratch_;
    const std::uint32_t tag = next_epoch(work.holed, work.hole_stamp, pour.picture.copper.size());
    for (const std::size_t at : cells) work.holed[at] = tag;
    std::vector<std::size_t> out;
    out.reserve(cells.size());
    for (const std::size_t at : cells) {
        const Nm r = static_cast<Nm>(at) / cols;
        const Nm c = static_cast<Nm>(at) - r * cols;
        if (c == 0 || c + 1 >= cols || r == 0 || r + 1 >= rows) continue;
        bool interior = true;
        for (Nm dr = -1; dr <= 1 && interior; ++dr) {
            const std::size_t row_off = static_cast<std::size_t>((r + dr) * cols);
            for (Nm dc = -1; dc <= 1; ++dc) {
                if (work.holed[row_off + static_cast<std::size_t>(c + dc)] != tag) {
                    interior = false;
                    break;
                }
            }
        }
        if (interior) out.push_back(at);
    }
    return out;
}

void PourGuard::record_parallel_reject_core(std::vector<std::size_t> pours, std::vector<std::vector<std::size_t>> cells, std::vector<Box> windows) const {
    const std::size_t cap = static_cast<std::size_t>(constants::gang_reject_cache_cap.value);
    if (cap == 0) return;
    if (parallel_reject_cores_.size() >= cap) parallel_reject_cores_.erase(parallel_reject_cores_.begin());
    parallel_reject_cores_.push_back({std::move(pours), std::move(cells), std::move(windows)});
}

bool PourGuard::admits_group(const std::vector<Item>& holes) const {
    std::lock_guard<std::mutex> lock(query_mu_);
    if (holes.empty()) return true;
    if (holes.size() == 1) return admits_single(holes.front());
    const GroupEnvelope group_env = compute_group_envelope(holes);
    if (!group_env.any_drilled) return true;
    discover();
    std::vector<std::size_t>& touched_pours = scratch_.group_touched_pours;
    std::vector<std::size_t>& touched_groups = scratch_.group_touched_groups;
    touched_pours.clear();
    touched_groups.clear();
    for (std::size_t pour_idx = 0; pour_idx < pours_.size(); ++pour_idx) {
        Pour& pour = pours_[pour_idx];
        if (!touches(pour, group_env.env)) continue;
        const bool pour_touched = std::any_of(holes.begin(), holes.end(), [&](const Item& hole) {
            return drilled_item(hole) && touches(pour, hole);
        });
        if (!pour_touched) continue;
        if (pour.parallel) {
            touched_pours.push_back(pour_idx);
            for (const Judge& judge : pour.judges)
                if (judge.group.has_value()) touched_groups.push_back(*judge.group);
            continue;
        }
        if (!admits_non_parallel_pour_group(*this, pour, holes, group_env)) return false;
    }
    if (touched_pours.empty()) return true;
    return admits_parallel_group_pours(*this, holes, group_env, touched_pours, touched_groups);
}

}
