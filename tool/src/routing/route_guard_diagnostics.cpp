#include "route_guard_internal.hpp"

namespace schgen::route {
using namespace guard_detail;

namespace {

using Pour = GuardDetail::Pour;
using Judge = GuardDetail::Judge;
using Pin = GuardDetail::Pin;
using Hole = GuardDetail::Hole;
using ParallelLeg = GuardDetail::ParallelLeg;

struct BlockerCandidate {
    std::size_t cut_adj = 0;
    std::size_t flow_adj = 0;
    __int128 dist2 = 0;
    std::size_t id = 0;
};

struct SaturatedCandidate {
    std::ptrdiff_t flow_margin = 0;
    double amps = 0.0;
    SaturatedPourPin pin;
};

void collect_active_failing_judges(const PourGuard& guard, const Pour& pour, const std::vector<std::size_t>& drilled_cells,
                                   std::uint32_t par_epoch, std::vector<const Judge*>& active_judges, std::vector<std::size_t>& post_cut) {
    const auto is_non_group_failing = [&](const Judge& judge) -> bool {
        if (judge.twin || judge.group.has_value()) return false;
        if (judge.flow < judge.need) return true;
        const std::size_t cross = GuardDetail::count_crossing_pour(guard, pour, judge, drilled_cells);
        if (cross == 0 || judge.flow >= judge.need + cross) return false;
        const std::size_t wanted = cross - (judge.flow - judge.need);
        std::vector<std::size_t> judge_cut;
        if (GuardDetail::reroute_prog(guard, pour, judge, drilled_cells, wanted, nullptr, nullptr, &judge_cut) < wanted) {
            post_cut.insert(post_cut.end(), judge_cut.begin(), judge_cut.end());
            return true;
        }
        return false;
    };
    const auto& groups = GuardDetail::groups(guard);
    const auto& merged_groups = GuardDetail::merged_groups(guard);
    for (const Judge& judge : pour.judges) {
        if (judge.twin) continue;
        if (judge.group.has_value()) {
            if (pour.parallel && par_epoch != 0 && !GuardDetail::group_keeps(guard, groups[*judge.group], par_epoch)) active_judges.push_back(&judge);
        } else if (is_non_group_failing(judge)) {
            active_judges.push_back(&judge);
        }
    }
    for (const Judge& mj : pour.merged_judges) {
        if (mj.twin) continue;
        if (mj.group.has_value()) {
            if (pour.parallel && par_epoch != 0 && !GuardDetail::group_keeps(guard, merged_groups[*mj.group], par_epoch)) active_judges.push_back(&mj);
        } else if (is_non_group_failing(mj)) {
            active_judges.push_back(&mj);
        }
    }
    if (active_judges.empty()) {
        const auto collect_fallback = [&](const Judge& judge) {
            if (!judge.twin && (judge.maxed || judge.flow <= judge.need || GuardDetail::count_crossing_pour(guard, pour, judge, drilled_cells) > 0))
                active_judges.push_back(&judge);
        };
        for (const Judge& judge : pour.judges) collect_fallback(judge);
        for (const Judge& mj : pour.merged_judges) collect_fallback(mj);
    }
    if (active_judges.empty()) {
        for (const Judge& judge : pour.judges)
            if (!judge.twin && judge.flow > 0) active_judges.push_back(&judge);
        for (const Judge& mj : pour.merged_judges)
            if (!mj.twin && mj.flow > 0) active_judges.push_back(&mj);
    }
}

std::vector<std::uint8_t> build_piercing_cell_roles(const Pour& pour, const std::vector<const Judge*>& active_judges,
                                                    std::vector<std::size_t>& post_cut) {
    const IslandPicture& picture = pour.picture;
    const std::size_t total_cells = picture.copper.size();
    std::vector<std::uint8_t> cell_role(total_cells, 0);
    if (!post_cut.empty()) {
        std::sort(post_cut.begin(), post_cut.end());
        post_cut.erase(std::unique(post_cut.begin(), post_cut.end()), post_cut.end());
        for (const std::size_t at : post_cut) cell_role[at] |= 3u;
        return cell_role;
    }
    const std::array<std::ptrdiff_t, 4> offsets = grid_offsets(picture.columns);
    for (const Judge* jp : active_judges) {
        const Judge& j = *jp;
        for (std::size_t at = 0; at < total_cells; ++at)
            if (j.used[at]) cell_role[at] |= 1u;
        for (const std::size_t at : j.neck) cell_role[at] |= 3u;
        if (j.s_reachable.size() == total_cells) {
            for (std::size_t at = 0; at < total_cells; ++at) {
                if (!picture.copper[at] || pour.blocked[at] > 0 || j.s_reachable[at] == 0) continue;
                const std::uint8_t mask = pour.sides[at];
                for (std::size_t s = 0; s < offsets.size(); ++s) {
                    if (((mask >> s) & 1u) == 0) continue;
                    const std::size_t nb = static_cast<std::size_t>(static_cast<std::ptrdiff_t>(at) + offsets[s]);
                    if (picture.copper[nb] && pour.blocked[nb] == 0 && j.s_reachable[nb] == 0) {
                        cell_role[at] |= 2u;
                        cell_role[nb] |= 2u;
                    }
                }
            }
        }
    }
    return cell_role;
}

void score_piercing_candidates_on_pour(const World& world, const Pour& pour, const std::vector<std::uint8_t>& cell_role,
                                     std::size_t soft_from, const std::vector<std::size_t>& firm, Point origin,
                                     std::vector<BlockerCandidate>& candidates, std::unordered_map<std::size_t, std::size_t>& candidate_index) {
    const Nm cols = pour.picture.columns, rows = pour.picture.rows;
    std::vector<std::uint32_t> seen_cell(pour.picture.copper.size(), 0);
    std::uint32_t epoch = 0;
    for (const Hole& h : pour.holes) {
        if (h.id < soft_from || h.id >= world.size() || !world.present(h.id)) continue;
        const Item& it = world.item(h.id);
        if (it.kind != ItemKind::via || it.net == pour.net) continue;
        if (std::find(firm.begin(), firm.end(), h.id) != firm.end()) continue;
        const std::uint32_t tag = next_epoch(seen_cell, epoch, seen_cell.size());
        std::size_t cut_adj = 0, flow_adj = 0;
        for (const std::size_t at : h.cells) {
            const Nm r = static_cast<Nm>(at) / cols;
            const Nm c = static_cast<Nm>(at) - r * cols;
            for (Nm dr = -1; dr <= 1; ++dr) {
                const Nm nr = r + dr;
                if (nr < 0 || nr >= rows) continue;
                const std::size_t row_off = static_cast<std::size_t>(nr * cols);
                for (Nm dc = -1; dc <= 1; ++dc) {
                    const Nm nc = c + dc;
                    if (nc < 0 || nc >= cols) continue;
                    const std::size_t nb = row_off + static_cast<std::size_t>(nc);
                    if (seen_cell[nb] == tag) continue;
                    seen_cell[nb] = tag;
                    const std::uint8_t role = cell_role[nb];
                    if ((role & 2u) != 0) ++cut_adj;
                    if (role != 0) ++flow_adj;
                }
            }
        }
        const auto existing = candidate_index.find(h.id);
        if (existing != candidate_index.end()) {
            candidates[existing->second].cut_adj += cut_adj;
            candidates[existing->second].flow_adj += flow_adj;
        } else {
            const Point pos = drill_center(it);
            const __int128 dx = static_cast<__int128>(pos.x) - static_cast<__int128>(origin.x);
            const __int128 dy = static_cast<__int128>(pos.y) - static_cast<__int128>(origin.y);
            candidate_index.emplace(h.id, candidates.size());
            candidates.push_back({cut_adj, flow_adj, dx * dx + dy * dy, h.id});
        }
    }
}

std::vector<std::size_t> select_sorted_blocker_ids(const World& world, int drilled_net, std::vector<BlockerCandidate>& candidates) {
    std::sort(candidates.begin(), candidates.end(), [](const BlockerCandidate& a, const BlockerCandidate& b) {
        const bool a_cut = a.cut_adj > 0, b_cut = b.cut_adj > 0;
        if (a_cut != b_cut) return a_cut > b_cut;
        const bool a_flow = a.flow_adj > 0, b_flow = b.flow_adj > 0;
        if (a_flow != b_flow) return a_flow > b_flow;
        if (a.cut_adj != b.cut_adj) return a.cut_adj > b.cut_adj;
        if (a.flow_adj != b.flow_adj) return a.flow_adj > b.flow_adj;
        return std::tie(a.dist2, a.id) < std::tie(b.dist2, b.id);
    });
    if (!candidates.empty() && (candidates.front().cut_adj > 0 || candidates.front().flow_adj > 0)) {
        candidates.erase(std::remove_if(candidates.begin(), candidates.end(),
            [](const BlockerCandidate& c) { return c.cut_adj == 0 && c.flow_adj == 0; }), candidates.end());
    }
    std::vector<BlockerCandidate> foreign_cands, same_cands;
    for (const BlockerCandidate& c : candidates) {
        if (world.item(c.id).net == drilled_net) same_cands.push_back(c);
        else foreign_cands.push_back(c);
    }
    const std::size_t foreign_cap = static_cast<std::size_t>(constants::pour_pierce_blocker_cap.value);
    const std::size_t same_cap = static_cast<std::size_t>(constants::pour_pierce_same_cap.value);
    if (foreign_cands.size() > foreign_cap) foreign_cands.resize(foreign_cap);
    if (same_cands.size() > same_cap) same_cands.resize(same_cap);
    std::vector<std::size_t> out;
    out.reserve(foreign_cands.size() + same_cands.size());
    for (const BlockerCandidate& c : foreign_cands) out.push_back(c.id);
    for (const BlockerCandidate& c : same_cands) out.push_back(c.id);
    return out;
}

bool judge_pin_is_bottleneck(const Pour& pour, const Judge& judge, const Pin& pin, std::size_t side_size, bool is_from,
                             const std::vector<std::size_t>& post_cut, const std::array<std::ptrdiff_t, 4>& offsets) {
    if (side_size == 1) return true;
    const IslandPicture& picture = pour.picture;
    const std::size_t total_cells = picture.copper.size();
    const bool has_s_reach = judge.s_reachable.size() == total_cells;
    const auto in_post_cut = [&](std::size_t at) {
        return std::binary_search(post_cut.begin(), post_cut.end(), at);
    };
    for (const std::size_t c : pin.cells) {
        if (c >= total_cells) continue;
        if (in_post_cut(c)) return true;
        const std::uint8_t mask = pour.sides[c];
        for (std::size_t s = 0; s < offsets.size(); ++s) {
            if (((mask >> s) & 1u) == 0) continue;
            const std::size_t nb = static_cast<std::size_t>(static_cast<std::ptrdiff_t>(c) + offsets[s]);
            if (!picture.copper[nb] || pour.blocked[nb] > 0) continue;
            const bool reach_cut = has_s_reach && (is_from ? (judge.s_reachable[nb] == 0) : (judge.s_reachable[nb] != 0));
            if (reach_cut || in_post_cut(nb)) return true;
        }
    }
    return false;
}

void collect_saturated_pins_on_pour(const PourGuard& guard, const Pour& pour, const std::vector<std::size_t>& drilled_cells,
                                    std::vector<SaturatedCandidate>& candidates) {
    const std::array<std::ptrdiff_t, 4> offsets = grid_offsets(pour.picture.columns);
    for (const Judge& judge : pour.judges) {
        if (judge.twin || judge.group.has_value()) continue;
        if (judge.flow > judge.need || !judge.maxed) continue;
        std::vector<std::size_t> post_cut;
        if (judge.flow >= judge.need) {
            const std::size_t crossing = GuardDetail::count_crossing_pour(guard, pour, judge, drilled_cells);
            if (crossing == 0 || judge.flow >= judge.need + crossing) continue;
            const std::size_t wanted = crossing - (judge.flow - judge.need);
            if (GuardDetail::reroute_prog(guard, pour, judge, drilled_cells, wanted, nullptr, nullptr, &post_cut) >= wanted) continue;
        }
        std::sort(post_cut.begin(), post_cut.end());
        post_cut.erase(std::unique(post_cut.begin(), post_cut.end()), post_cut.end());
        const std::ptrdiff_t flow_margin = static_cast<std::ptrdiff_t>(judge.flow) - static_cast<std::ptrdiff_t>(judge.need);
        const auto check_side = [&](const std::vector<std::size_t>& side, bool is_from) {
            for (const std::size_t p : side) {
                const Pin& pin = pour.pins[p];
                if (pin.pads.empty()) continue;
                if (!judge_pin_is_bottleneck(pour, judge, pin, side.size(), is_from, post_cut, offsets)) continue;
                const double mag = std::abs(pin.amps);
                candidates.push_back({flow_margin, mag, SaturatedPourPin{pour.net, pour.layer, mag, pin.pads}});
            }
        };
        check_side(judge.from, true);
        check_side(judge.to, false);
    }
}

}

std::vector<std::size_t> PourGuard::piercing_blockers(const Item& drilled, std::size_t soft_from, const std::vector<std::size_t>& firm) const {
    std::lock_guard<std::mutex> lock(query_mu_);
    if (drilled.kind != ItemKind::via || !drilled_item(drilled)) return {};
    if (admits_single(drilled)) return {};
    std::vector<std::size_t> failing_pours, parallel_pours, parallel_groups;
    for (std::size_t pour_idx = 0; pour_idx < pours_.size(); ++pour_idx) {
        Pour& pour = pours_[pour_idx];
        if (!touches(pour, drilled) || pour.net == drilled.net) continue;
        if (pour.parallel) {
            parallel_pours.push_back(pour_idx);
            for (const Judge& judge : pour.judges)
                if (judge.group.has_value()) parallel_groups.push_back(*judge.group);
            continue;
        }
        if (!admits_pour_single(pour, drilled)) failing_pours.push_back(pour_idx);
    }
    std::uint32_t par_epoch = 0;
    if (!parallel_pours.empty()) {
        GuardDetail::refresh_touched_pours_and_groups(*this, parallel_pours, parallel_groups);
        std::vector<std::size_t> parallel_failed;
        keeps_parallel_with(parallel_pours, parallel_groups, [&](const Pour& pour) { return pierced_unblocked(pour, drilled); }, &parallel_failed);
        par_epoch = scratch_.pour_cell_epoch;
        failing_pours.insert(failing_pours.end(), parallel_failed.begin(), parallel_failed.end());
    }
    if (failing_pours.empty()) return {};
    std::sort(failing_pours.begin(), failing_pours.end());
    failing_pours.erase(std::unique(failing_pours.begin(), failing_pours.end()), failing_pours.end());
    const Point origin = drill_center(drilled);
    std::vector<BlockerCandidate> candidates;
    std::unordered_map<std::size_t, std::size_t> candidate_index;
    for (const std::size_t pour_idx : failing_pours) {
        const Pour& pour = pours_[pour_idx];
        const std::vector<std::size_t> drilled_cells = pierced_unblocked(pour, drilled);
        std::vector<const Judge*> active_judges;
        std::vector<std::size_t> post_cut;
        collect_active_failing_judges(*this, pour, drilled_cells, par_epoch, active_judges, post_cut);
        const std::vector<std::uint8_t> cell_role = build_piercing_cell_roles(pour, active_judges, post_cut);
        score_piercing_candidates_on_pour(world_, pour, cell_role, soft_from, firm, origin, candidates, candidate_index);
    }
    return select_sorted_blocker_ids(world_, drilled.net, candidates);
}

std::vector<SaturatedPourPin> PourGuard::saturated_pins(const Item& drilled) const {
    std::lock_guard<std::mutex> lock(query_mu_);
    if (!drilled_item(drilled)) return {};
    discover();
    std::vector<SaturatedCandidate> candidates;
    for (Pour& pour : pours_) {
        if (!touches(pour, drilled)) continue;
        refresh(pour);
        if (admits_pour_single(pour, drilled)) continue;
        const std::vector<std::size_t> drilled_cells = pierced_unblocked(pour, drilled);
        if (!drilled_cells.empty()) collect_saturated_pins_on_pour(*this, pour, drilled_cells, candidates);
    }
    std::sort(candidates.begin(), candidates.end(), [](const SaturatedCandidate& a, const SaturatedCandidate& b) {
        if (a.flow_margin != b.flow_margin) return a.flow_margin < b.flow_margin;
        if (a.amps != b.amps) return a.amps > b.amps;
        return std::tie(a.pin.net, a.pin.layer, a.pin.pads.front()) < std::tie(b.pin.net, b.pin.layer, b.pin.pads.front());
    });
    std::vector<SaturatedPourPin> out;
    std::set<std::pair<int, std::size_t>> seen;
    for (SaturatedCandidate& cand : candidates) {
        if (!seen.emplace(cand.pin.net, cand.pin.pads.front()).second) continue;
        out.push_back(std::move(cand.pin));
    }
    return out;
}

}
