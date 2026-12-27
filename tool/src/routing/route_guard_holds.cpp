#include "route_guard_internal.hpp"

namespace schgen::route {
using namespace guard_detail;

namespace {

using Pour = GuardDetail::Pour;
using Judge = GuardDetail::Judge;
using Pin = GuardDetail::Pin;
using ParallelLeg = GuardDetail::ParallelLeg;
using Scratch = GuardDetail::Scratch;

bool anchor_graph_connected(const Pour& pour) {
    const IslandPicture& picture = pour.picture;
    std::vector<const std::vector<std::size_t>*> groups;
    for (const Pin& pin : pour.pins)
        if (pin.amps != 0 && !pin.cells.empty()) groups.push_back(&pin.cells);
    for (const std::vector<std::size_t>& anchor : pour.anchors)
        if (!anchor.empty()) groups.push_back(&anchor);
    if (groups.size() < 2) return true;
    const std::size_t missing = picture.copper.size();
    std::size_t start = missing;
    for (const std::size_t at : *groups.front())
        if (picture.copper[at] && pour.blocked[at] == 0) {
            start = at;
            break;
        }
    if (start == missing) return false;
    const std::array<std::ptrdiff_t, 4> offsets = grid_offsets(picture.columns);
    std::vector<std::uint8_t> seen(picture.copper.size(), 0);
    std::vector<std::size_t> queue;
    queue.push_back(start);
    seen[start] = 1;
    for (std::size_t head = 0; head < queue.size(); ++head) {
        const std::size_t cur = queue[head];
        const std::uint8_t mask = pour.sides[cur];
        for (std::size_t side = 0; side < offsets.size(); ++side) {
            if (((mask >> side) & 1u) == 0) continue;
            const std::size_t next = static_cast<std::size_t>(static_cast<std::ptrdiff_t>(cur) + offsets[side]);
            if (!picture.copper[next] || pour.blocked[next] > 0 || seen[next]) continue;
            seen[next] = 1;
            queue.push_back(next);
        }
    }
    for (const std::vector<std::size_t>* grp : groups) {
        const bool reached = std::any_of(grp->begin(), grp->end(), [&](std::size_t at) { return seen[at] != 0; });
        if (!reached) return false;
    }
    return true;
}

}

bool GuardDetail::pour_non_group_judges_hold(const Pour& pour) {
    for (const Judge& judge : pour.judges) {
        if (judge.group.has_value()) continue;
        if (judge.flow < judge.need) return false;
    }
    for (const Judge& mj : pour.merged_judges) {
        if (mj.group.has_value()) continue;
        if (mj.flow < mj.need) return false;
    }
    return true;
}

bool PourGuard::holds_locked(int net) {
    discover();
    for (Pour& pour : pours_) {
        if (pour.net != net) continue;
        refresh(pour);
        if (!GuardDetail::pour_non_group_judges_hold(pour)) return false;
        if (pour.judges.empty() && pour.merged_judges.empty() && !anchor_graph_connected(pour)) return false;
    }
    for (const ParallelGroup& group : groups_)
        if (group.net == net && !group_holds(group)) return false;
    for (const ParallelGroup& group : merged_groups_)
        if (group.net == net && !group_holds(group)) return false;
    return true;
}

bool PourGuard::holds(int net) {
    std::lock_guard<std::mutex> lock(query_mu_);
    return holds_locked(net);
}

bool PourGuard::holds_added(const std::vector<Item>& added_vias) {
    std::lock_guard<std::mutex> lock(query_mu_);
    if (added_vias.empty()) return true;
    const bool any_drilled = std::any_of(added_vias.begin(), added_vias.end(), drilled_item);
    if (!any_drilled) return true;
    discover();
    std::vector<std::size_t>& touched_pours = scratch_.group_touched_pours;
    std::vector<std::size_t>& touched_groups = scratch_.group_touched_groups;
    touched_pours.clear();
    touched_groups.clear();
    std::vector<std::uint8_t> foreign_hit(pours_.size(), 0);
    for (std::size_t pour_idx = 0; pour_idx < pours_.size(); ++pour_idx) {
        const Pour& pour = pours_[pour_idx];
        bool f_hit = false, o_hit = false;
        for (const Item& v : added_vias) {
            if (!drilled_item(v)) continue;
            if (touches(pour, v)) f_hit = true;
            else if (v.net == pour.net && v.first <= pour.layer && pour.layer <= v.last &&
                     layout::overlaps(layout::grown(v.shape.bound(), pour.reach), pour.bound))
                o_hit = true;
        }
        if (!f_hit && !o_hit) continue;
        touched_pours.push_back(pour_idx);
        foreign_hit[pour_idx] = f_hit ? 1 : 0;
        for (const Judge& judge : pour.judges)
            if (judge.group.has_value()) touched_groups.push_back(*judge.group);
    }
    if (touched_pours.empty() && touched_groups.empty()) return true;
    GuardDetail::refresh_touched_pours_and_groups(*this, touched_pours, touched_groups);
    for (const std::size_t pour_idx : touched_pours) {
        const Pour& pour = pours_[pour_idx];
        if (!GuardDetail::pour_non_group_judges_hold(pour)) return false;
        if (pour.judges.empty() && pour.merged_judges.empty() && !holds_locked(pour.net)) return false;
    }
    for (const std::size_t group_idx : touched_groups)
        if (!group_holds(groups_[group_idx])) return false;
    for (const std::size_t group_idx : GuardDetail::collect_touched_merged_groups(*this, touched_pours))
        if (!group_holds(merged_groups_[group_idx])) return false;
    for (const std::size_t pour_idx : touched_pours) {
        if (foreign_hit[pour_idx] == 0) continue;
        const Pour& pour = pours_[pour_idx];
        fill_pierced_group(pour, added_vias, group_cells_scratch_);
        if (!group_cells_scratch_.empty() && !keeps_connectivity(pour, group_cells_scratch_, true)) return false;
    }
    return true;
}

bool PourGuard::keeps(const Pour& pour, const Item& drilled) const {
    return keeps(pour, pierced_unblocked(pour, drilled));
}

bool PourGuard::keeps_zero_reroute(const Pour& pour, const std::vector<std::size_t>& cells, bool* local_only) const {
    if (cells.empty()) {
        if (local_only != nullptr) *local_only = true;
        return true;
    }
    std::uint64_t touched = 0;
    for (const std::size_t at : cells) touched |= pour.judge_touch_mask[at];
    bool all_zero_crossing = true;
    const bool judges_ok = GuardDetail::for_each_touched_judge(pour, touched, [&](const Judge& judge) {
        const std::size_t crossing = count_crossing(pour, judge, cells);
        if (crossing != 0) all_zero_crossing = false;
        if (judge.twin) return true;
        return crossing == 0 || judge.flow >= judge.need + crossing;
    });
    if (!judges_ok) {
        if (local_only != nullptr) *local_only = false;
        return false;
    }
    bool conn_local = false;
    if (!keeps_connectivity(pour, cells, false, local_only != nullptr ? &conn_local : nullptr)) {
        if (local_only != nullptr) *local_only = false;
        return false;
    }
    if (local_only != nullptr) *local_only = all_zero_crossing && conn_local;
    return true;
}

bool PourGuard::keeps(const Pour& pour, const std::vector<std::size_t>& cells) const {
    if (cells.empty()) return true;
    std::uint64_t touched = 0;
    for (const std::size_t at : cells) touched |= pour.judge_touch_mask[at];
    std::vector<std::pair<std::size_t, const Judge*>>& mending = scratch_.mending;
    mending.clear();
    const bool judges_ok = GuardDetail::for_each_touched_judge(pour, touched, [&](const Judge& judge) {
        if (judge.twin) return true;
        const std::size_t crossing = count_crossing(pour, judge, cells);
        if (crossing == 0 || judge.flow >= judge.need + crossing) return true;
        if (judge.flow < judge.need) return false;
        mending.emplace_back(crossing - (judge.flow - judge.need), &judge);
        return true;
    });
    if (!judges_ok || !keeps_connectivity(pour, cells)) return false;
    if (mending.empty()) return true;
    std::sort(mending.begin(), mending.end(), [](const auto& one, const auto& other) { return one.first > other.first; });
    for (const auto& [wanted, judge] : mending)
        if (reroute_progressive(pour, *judge, cells, wanted) < wanted) return false;
    return true;
}

bool PourGuard::parallel_zero_reroute_safe(const Item& block) const {
    Scratch& work = scratch_;
    std::vector<std::size_t>& block_pours = work.block_pours;
    std::vector<std::size_t>& block_groups = work.block_groups;
    block_pours.clear();
    block_groups.clear();
    for (std::size_t pour_idx = 0; pour_idx < pours_.size(); ++pour_idx) {
        const Pour& pour = pours_[pour_idx];
        if (!pour.parallel || !touches(pour, block)) continue;
        block_pours.push_back(pour_idx);
        for (const Judge& judge : pour.judges)
            if (judge.group.has_value()) block_groups.push_back(*judge.group);
    }
    if (block_pours.empty()) return true;
    GuardDetail::refresh_touched_pours_and_groups(*this, block_pours, block_groups);
    return parallel_zero_reroute_with(block_pours, block_groups, [&](const Pour& pour) { return pierced_unblocked(pour, block); });
}

bool PourGuard::keeps_parallel(const Item& drilled, const std::vector<std::size_t>& touched_pours, const std::vector<std::size_t>& touched_groups) const {
    return keeps_parallel_with(touched_pours, touched_groups, [&](const Pour& pour) { return pierced_unblocked(pour, drilled); });
}

void PourGuard::cuts(const Pour& pour, const Judge& judge, std::size_t at, std::vector<std::pair<std::int32_t, std::size_t>>& paths) const {
    if (judge.used[at]) {
        paths.emplace_back(judge.path[at], at);
        return;
    }
    const bool source = judge.source_of[at] != none, sink = judge.sink_of[at] != none;
    if (!source && !sink) return;
    const std::array<std::ptrdiff_t, 4> offsets = grid_offsets(pour.picture.columns);
    const std::uint8_t mask = pour.sides[at];
    for (std::size_t side = 0; side < offsets.size(); ++side) {
        if (((mask >> side) & 1u) == 0) continue;
        const std::size_t next = static_cast<std::size_t>(static_cast<std::ptrdiff_t>(at) + offsets[side]);
        if (!judge.used[next]) continue;
        if ((source && judge.feeder[next] == static_cast<std::int32_t>(at)) || (sink && judge.outlet[next] == static_cast<std::int32_t>(at)))
            paths.emplace_back(judge.path[next], next);
    }
}

std::size_t PourGuard::count_crossing(const Pour& pour, const Judge& judge, const std::vector<std::size_t>& cells) const {
    Scratch& work = scratch_;
    const std::uint32_t tag = next_epoch(work.path_seen, work.path_seen_epoch, judge.flow + 1);
    const std::array<std::ptrdiff_t, 4> offsets = grid_offsets(pour.picture.columns);
    std::size_t crossing = 0;
    const auto mark_path = [&](std::int32_t pid) {
        if (pid < 0) return;
        const std::size_t p = static_cast<std::size_t>(pid);
        if (p >= work.path_seen.size()) work.path_seen.resize(p + 1, 0);
        if (work.path_seen[p] != tag) {
            work.path_seen[p] = tag;
            ++crossing;
        }
    };
    for (const std::size_t at : cells) {
        if (judge.used[at]) {
            mark_path(judge.path[at]);
            continue;
        }
        const bool source = judge.source_of[at] != none, sink = judge.sink_of[at] != none;
        if (!source && !sink) continue;
        const std::uint8_t mask = pour.sides[at];
        for (std::size_t side = 0; side < offsets.size(); ++side) {
            if (((mask >> side) & 1u) == 0) continue;
            const std::size_t next = static_cast<std::size_t>(static_cast<std::ptrdiff_t>(at) + offsets[side]);
            if (!judge.used[next]) continue;
            if ((source && judge.feeder[next] == static_cast<std::int32_t>(at)) || (sink && judge.outlet[next] == static_cast<std::int32_t>(at)))
                mark_path(judge.path[next]);
        }
    }
    for (const auto& [from, to] : judge.direct)
        if (std::binary_search(cells.begin(), cells.end(), from) || std::binary_search(cells.begin(), cells.end(), to)) ++crossing;
    return crossing;
}

}
