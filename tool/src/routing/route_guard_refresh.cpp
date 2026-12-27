#include "route_guard_internal.hpp"

#include <iterator>

namespace schgen::route {
using namespace guard_detail;

namespace {

using Pour = GuardDetail::Pour;
using Judge = GuardDetail::Judge;
using Join = GuardDetail::Join;
using Hole = GuardDetail::Hole;
using Flow = GuardDetail::Flow;
using Tile = GuardDetail::Tile;
using Site = GuardDetail::Site;
using BlockVerdict = GuardDetail::BlockVerdict;
using ParallelGroup = GuardDetail::ParallelGroup;
using ParallelLeg = GuardDetail::ParallelLeg;

void apply_hole_updates(const World& world, Pour& pour, std::vector<char>& moved, std::vector<std::size_t>& newly_cut,
                        std::vector<std::size_t>& freed, std::vector<std::size_t>& changed, bool& cutting, bool& freeing) {
    for (Hole& hole : pour.holes) {
        const bool live = world.present(hole.id);
        if (live == hole.applied) continue;
        hole.applied = live;
        for (const std::size_t at : hole.cells) {
            if (live) {
                if (++pour.blocked[at] == 1) {
                    newly_cut.push_back(at);
                    if (!moved[at]) {
                        moved[at] = 1;
                        changed.push_back(at);
                    }
                    cutting = true;
                }
            } else if (--pour.blocked[at] == 0) {
                freed.push_back(at);
                if (!moved[at]) {
                    moved[at] = 1;
                    changed.push_back(at);
                }
                freeing = true;
            }
        }
    }
}

void rebuild_overflow_cell(Pour& pour, std::size_t at) {
    bool any = false;
    for (std::size_t j = touch_mask_overflow; j < pour.judges.size(); ++j) {
        const Judge& other = pour.judges[j];
        if (other.used[at] || other.source_of[at] != none || other.sink_of[at] != none) {
            any = true;
            break;
        }
    }
    if (any) pour.judge_touch_mask[at] |= touch_overflow_bit;
    else pour.judge_touch_mask[at] &= ~touch_overflow_bit;
}

bool judge_can_grow_after_freeing(const Pour& pour, const Judge& judge, const std::vector<std::size_t>& freed,
                                  const std::array<std::ptrdiff_t, 4>& offsets) {
    for (const std::size_t at : freed) {
        if (pour.blocked[at] != 0 || !pour.picture.copper[at]) continue;
        if (judge.source_of[at] != none) return true;
        const std::uint8_t mask = pour.sides[at];
        for (std::size_t side = 0; side < offsets.size(); ++side) {
            if (((mask >> side) & 1u) == 0) continue;
            const std::size_t nb = static_cast<std::size_t>(static_cast<std::ptrdiff_t>(at) + offsets[side]);
            if (judge.s_reachable[nb] != 0) return true;
        }
    }
    return false;
}

void update_judge_touch_mask(Pour& pour, const Judge& judge, std::size_t idx, bool pin_hit) {
    const std::size_t cell_count = pour.picture.copper.size();
    if (pin_hit) {
        if (idx < touch_mask_overflow) {
            const std::uint64_t bit = touch_bit(idx);
            for (std::size_t at = 0; at < cell_count; ++at) {
                if (judge.used[at] || judge.source_of[at] != none || judge.sink_of[at] != none) pour.judge_touch_mask[at] |= bit;
                else pour.judge_touch_mask[at] &= ~bit;
            }
        } else {
            for (std::size_t at = 0; at < cell_count; ++at) rebuild_overflow_cell(pour, at);
        }
        return;
    }
    if (idx < touch_mask_overflow) {
        const std::uint64_t bit = touch_bit(idx);
        for (const std::size_t at : judge.wrote) {
            if (judge.used[at] || judge.source_of[at] != none || judge.sink_of[at] != none) pour.judge_touch_mask[at] |= bit;
            else pour.judge_touch_mask[at] &= ~bit;
        }
    } else {
        for (const std::size_t at : judge.wrote) rebuild_overflow_cell(pour, at);
    }
}

bool judge_hit_by_cut(const Judge& judge, std::size_t idx, bool is_merged, std::uint64_t newly_cut_mask,
                      const std::vector<std::size_t>& newly_cut) {
    if (!is_merged && idx < touch_mask_overflow) return (newly_cut_mask & touch_bit(idx)) != 0;
    if (!is_merged && (newly_cut_mask & touch_overflow_bit) == 0) return false;
    for (const std::size_t at : newly_cut)
        if (judge.used[at] || judge.source_of[at] != none || judge.sink_of[at] != none) return true;
    return false;
}

void refresh_single_judge(const PourGuard& guard, Pour& pour, Judge& judge, std::size_t idx, bool is_merged,
                          bool landed, bool cutting, bool freeing, std::uint64_t newly_cut_mask,
                          const std::vector<char>& pin_changed, const std::vector<std::size_t>& newly_cut,
                          const std::vector<std::size_t>& freed, const std::array<std::ptrdiff_t, 4>& offsets,
                          std::vector<Flow>& before) {
    judge.wrote.clear();
    bool pin_hit = false;
    if (landed) {
        for (const std::size_t p : judge.from)
            if (pin_changed[p]) {
                pin_hit = true;
                break;
            }
        for (std::size_t i = 0; !pin_hit && i < judge.to.size(); ++i)
            if (pin_changed[judge.to[i]]) pin_hit = true;
    }
    if (pin_hit) {
        GuardDetail::share_judge(guard, pour, judge);
        GuardDetail::place_judge(guard, pour, judge);
    }
    const bool hit_cut = !pin_hit && cutting && judge_hit_by_cut(judge, idx, is_merged, newly_cut_mask, newly_cut);
    bool can_grow = judge.flow < judge.cap && (!judge.maxed || freeing || pin_hit);
    if (!pin_hit && !hit_cut && can_grow && judge.maxed && freeing && !judge.s_reachable.empty())
        can_grow = judge_can_grow_after_freeing(pour, judge, freed, offsets);
    if (!pin_hit && !hit_cut && !can_grow) return;
    before.push_back({idx, judge.flow, judge.path, is_merged});
    const std::size_t old_flow = judge.flow;
    if (hit_cut || pin_hit) {
        GuardDetail::cut_judge(guard, pour, judge);
        if (judge.flow < old_flow) {
            judge.maxed = false;
            judge.s_reachable.clear();
        }
    }
    if (freeing || pin_hit) {
        judge.maxed = false;
        judge.s_reachable.clear();
    }
    if (judge.flow < judge.cap && !judge.maxed) GuardDetail::augment_judge(guard, pour, judge, judge.cap);
    if (!judge.wrote.empty() || judge.flow != old_flow) GuardDetail::label_judge(guard, judge);
    if (!is_merged) update_judge_touch_mask(pour, judge, idx, pin_hit);
}

void clear_all_tiles(Pour& pour) {
    for (Tile& tile : pour.tiles) {
        tile.verdicts.clear();
        tile.block_safe.clear();
        tile.digest_cuts.clear();
        tile.centres = {};
        tile.radius = 0;
    }
}

template <typename HitBoxFn>
void prune_tiles_clear_mode(Pour& pour, HitBoxFn&& hit_box) {
    const IslandPicture& picture = pour.picture;
    const Nm step = picture.step;
    for (Tile& tile : pour.tiles) {
        tile.verdicts.clear();
        tile.digest_cuts.clear();
        Box kept_centres{};
        Nm kept_radius = 0;
        bool has_kept = false;
        for (auto entry = tile.block_safe.begin(); entry != tile.block_safe.end();) {
            const Site& key = entry->first;
            const BlockVerdict& verdict = entry->second;
            bool keep = verdict.safe && verdict.local_only;
            if (keep) {
                const Nm range = pour.reach + key.radius;
                const Nm low_column = std::max<Nm>(0, floor_of(key.x - range - picture.origin.x, step) - 2);
                const Nm high_column = std::min(picture.columns - 1, floor_of(key.x + range - picture.origin.x, step) + 2);
                const Nm low_row = std::max<Nm>(0, floor_of(key.y - range - picture.origin.y, step) - 2);
                const Nm high_row = std::min(picture.rows - 1, floor_of(key.y + range - picture.origin.y, step) + 2);
                if (hit_box(low_column, high_column, low_row, high_row)) keep = false;
            }
            if (!keep) {
                entry = tile.block_safe.erase(entry);
            } else {
                const Box b{key.x, key.y, key.x, key.y};
                kept_centres = has_kept ? layout::united(kept_centres, b) : b;
                kept_radius = has_kept ? std::max(kept_radius, key.radius) : key.radius;
                has_kept = true;
                ++entry;
            }
        }
        tile.centres = kept_centres;
        tile.radius = kept_radius;
    }
}

template <typename HitBoxFn>
void prune_tiles_touched(Pour& pour, HitBoxFn&& hit_box) {
    const IslandPicture& picture = pour.picture;
    const Nm step = picture.step;
    const Nm reach_mult = static_cast<Nm>(std::max(constants::reroute_reach.value, constants::reroute_far.value));
    const auto touched = [&](const Box& centres, Nm radius) {
        const Nm range = pour.reach + radius;
        const Nm first_column = floor_of(centres.x0 - range - picture.origin.x, step) - 1, last_column = floor_of(centres.x1 + range - picture.origin.x, step) + 1;
        const Nm first_row = floor_of(centres.y0 - range - picture.origin.y, step) - 1, last_row = floor_of(centres.y1 + range - picture.origin.y, step) + 1;
        const Nm grow = reach_mult * (std::max(last_column - first_column, last_row - first_row) + 1) + 1;
        const Nm low_column = std::max<Nm>(0, first_column - grow), high_column = std::min(picture.columns - 1, last_column + grow);
        const Nm low_row = std::max<Nm>(0, first_row - grow), high_row = std::min(picture.rows - 1, last_row + grow);
        return hit_box(low_column, high_column, low_row, high_row);
    };
    for (Tile& tile : pour.tiles) {
        if ((tile.verdicts.empty() && tile.block_safe.empty() && tile.digest_cuts.empty()) || !touched(tile.centres, tile.radius)) continue;
        for (auto entry = tile.verdicts.begin(); entry != tile.verdicts.end();) {
            const Site& key = entry->first;
            entry = touched({key.x, key.y, key.x, key.y}, key.radius) ? tile.verdicts.erase(entry) : std::next(entry);
        }
        for (auto entry = tile.block_safe.begin(); entry != tile.block_safe.end();) {
            const Site& key = entry->first;
            entry = touched({key.x, key.y, key.x, key.y}, key.radius) ? tile.block_safe.erase(entry) : std::next(entry);
        }
        for (auto entry = tile.digest_cuts.begin(); entry != tile.digest_cuts.end();)
            entry = touched(entry->second.centres, 0) ? tile.digest_cuts.erase(entry) : std::next(entry);
    }
}

void mark_moved_from_flows(const Pour& pour, const std::vector<Flow>& before, std::vector<char>& moved) {
    const std::size_t count = moved.size();
    std::vector<char> local(count), old_hit(count), new_hit(count);
    for (const Flow& old : before) {
        const Judge& now = old.merged ? pour.merged_judges[old.index] : pour.judges[old.index];
        if (now.wrote.empty()) continue;
        std::fill(local.begin(), local.end(), 0);
        std::fill(old_hit.begin(), old_hit.end(), 0);
        std::fill(new_hit.begin(), new_hit.end(), 0);
        for (const std::size_t at : now.wrote) {
            local[at] = 1;
            if (old.path[at] != none) old_hit[static_cast<std::size_t>(old.path[at])] = 1;
            if (now.path[at] != none) new_hit[static_cast<std::size_t>(now.path[at])] = 1;
        }
        for (std::size_t at = 0; at < count; ++at)
            if (local[at] || (old.path[at] != none && old_hit[static_cast<std::size_t>(old.path[at])]) || (now.path[at] != none && new_hit[static_cast<std::size_t>(now.path[at])]))
                moved[at] = 1;
    }
}

}

void PourGuard::refresh_all() {
    std::lock_guard<std::mutex> lock(query_mu_);
    discover();
    for (Pour& pour : pours_) refresh(pour);
}

void PourGuard::discover() const {
    for (; seen_ < world_.size(); ++seen_) {
        const Item& item = world_.item(seen_);
        for (Pour& pour : pours_)
            if (item.net == pour.net && item.kind != ItemKind::keepout) pour.joins.push_back({seen_, false});
        if (!drilled_item(item)) continue;
        for (Pour& pour : pours_) {
            if (item.first > pour.layer || item.last < pour.layer || item.net == pour.net || !layout::overlaps(layout::grown(item.shape.bound(), pour.reach), pour.bound)) continue;
            std::vector<std::size_t> cells = pierced(pour.picture, item, pour.reach);
            if (!cells.empty()) pour.holes.push_back({seen_, std::move(cells), false});
        }
    }
}

bool PourGuard::touches(const Pour& pour, const Item& drilled) const {
    return drilled.first <= pour.layer && pour.layer <= drilled.last && drilled.net != pour.net && layout::overlaps(layout::grown(drilled.shape.bound(), pour.reach), pour.bound);
}

bool PourGuard::settle(Pour& pour) const {
    if (pour.settled == world_.changes()) return true;
    for (const Hole& hole : pour.holes)
        if (world_.present(hole.id) != hole.applied) return false;
    for (const Join& join : pour.joins)
        if (world_.present(join.id) != join.applied) return false;
    pour.settled = world_.changes();
    return true;
}

void PourGuard::refresh(Pour& pour) const {
    if (settle(pour)) return;
    pour.settled = world_.changes();
    bool cutting = false, freeing = false, joined = false;
    std::vector<char> moved(pour.picture.copper.size(), 0);
    std::vector<std::size_t> newly_cut, freed, changed;
    for (Join& join : pour.joins) {
        const bool live = world_.present(join.id);
        if (live == join.applied) continue;
        join.applied = live;
        joined = true;
    }
    std::vector<char> pin_changed;
    bool anchors_changed = false, merged_changed = false;
    const bool landed = joined && reland(pour, moved, pin_changed, anchors_changed, merged_changed);
    apply_hole_updates(world_, pour, moved, newly_cut, freed, changed, cutting, freeing);
    if (cutting || freeing || landed) {
        std::uint64_t newly_cut_mask = 0;
        if (cutting)
            for (const std::size_t at : newly_cut) newly_cut_mask |= pour.judge_touch_mask[at];
        std::vector<Flow> before;
        const std::array<std::ptrdiff_t, 4> offsets = grid_offsets(pour.picture.columns);
        for (std::size_t idx = 0; idx < pour.judges.size(); ++idx)
            refresh_single_judge(*this, pour, pour.judges[idx], idx, false, landed, cutting, freeing, newly_cut_mask, pin_changed, newly_cut, freed, offsets, before);
        for (std::size_t idx = 0; idx < pour.merged_judges.size(); ++idx)
            refresh_single_judge(*this, pour, pour.merged_judges[idx], idx, true, landed, cutting, freeing, newly_cut_mask, pin_changed, newly_cut, freed, offsets, before);
        forget(pour, before, moved, changed, (pour.judges.empty() && pour.merged_judges.empty()) || anchors_changed || merged_changed);
    }
    bool via_caps_changed = false;
    if (joined && pour.parallel) {
        std::set<std::size_t> affected_groups;
        for (const Judge& judge : pour.judges)
            if (judge.group.has_value()) affected_groups.insert(*judge.group);
        for (const std::size_t group_idx : affected_groups) {
            ParallelGroup& group = groups_[group_idx];
            std::vector<double> old_caps;
            old_caps.reserve(group.legs.size());
            for (const ParallelLeg& leg : group.legs) old_caps.push_back(leg.via_cap);
            compute_via_caps(group, true);
            for (std::size_t li = 0; li < group.legs.size(); ++li)
                if (group.legs[li].via_cap != old_caps[li]) {
                    via_caps_changed = true;
                    break;
                }
        }
        rebuild_merged_groups();
    }
    if (pour.parallel && (cutting || freeing || landed || via_caps_changed)) {
        ++parallel_epoch_;
        parallel_verdicts_.clear();
        parallel_block_safe_.clear();
        parallel_group_verdicts_.clear();
        parallel_digest_cuts_.clear();
        parallel_reject_cores_.clear();
    }
}

void PourGuard::forget(Pour& pour, const std::vector<Flow>& before, std::vector<char>& moved, const std::vector<std::size_t>& changed, bool full_reset) const {
    if (pour.tiles.empty()) return;
    if (full_reset) {
        clear_all_tiles(pour);
        return;
    }
    bool tight_pour = pour.judges.empty() && pour.merged_judges.empty() && pour.anchors.size() > 1;
    bool any_deficit = false;
    for (const auto* list : {&pour.judges, &pour.merged_judges})
        for (const Judge& judge : *list) {
            if (judge.flow <= judge.need) tight_pour = true;
            if (judge.flow < judge.need) any_deficit = true;
        }
    bool flow_changed = false;
    for (const Flow& old : before) {
        const Judge& now = old.merged ? pour.merged_judges[old.index] : pour.judges[old.index];
        if (old.flow != now.flow) {
            flow_changed = true;
            break;
        }
    }
    const bool clear_mode = (!changed.empty() && tight_pour) || flow_changed;
    if (clear_mode && (any_deficit || (pour.judges.empty() && pour.merged_judges.empty()))) {
        clear_all_tiles(pour);
        return;
    }
    const IslandPicture& picture = pour.picture;
    if (before.empty()) {
        if (changed.empty()) return;
        std::vector<std::pair<Nm, Nm>> pts;
        pts.reserve(changed.size());
        for (const std::size_t at : changed) pts.emplace_back(static_cast<Nm>(at) % picture.columns, static_cast<Nm>(at) / picture.columns);
        const auto pts_hit = [&](Nm low_column, Nm high_column, Nm low_row, Nm high_row) -> bool {
            if (low_column > high_column || low_row > high_row) return false;
            for (const auto& [col, row] : pts)
                if (col >= low_column && col <= high_column && row >= low_row && row <= high_row) return true;
            return false;
        };
        if (clear_mode) prune_tiles_clear_mode(pour, pts_hit);
        else prune_tiles_touched(pour, pts_hit);
        return;
    }
    mark_moved_from_flows(pour, before, moved);
    const std::size_t columns = static_cast<std::size_t>(picture.columns), rows = static_cast<std::size_t>(picture.rows);
    std::vector<std::uint32_t> sum((columns + 1) * (rows + 1), 0);
    for (std::size_t row = 0; row < rows; ++row)
        for (std::size_t column = 0; column < columns; ++column)
            sum[(row + 1) * (columns + 1) + column + 1] = sum[row * (columns + 1) + column + 1] + sum[(row + 1) * (columns + 1) + column] - sum[row * (columns + 1) + column] +
                                                          static_cast<std::uint32_t>(moved[row * columns + column]);
    const auto sum_box = [&](Nm low_column, Nm high_column, Nm low_row, Nm high_row) -> bool {
        if (low_column > high_column || low_row > high_row) return false;
        const auto at = [&](Nm row, Nm column) { return sum[static_cast<std::size_t>(row) * (columns + 1) + static_cast<std::size_t>(column)]; };
        return at(high_row + 1, high_column + 1) - at(low_row, high_column + 1) - at(high_row + 1, low_column) + at(low_row, low_column) != 0;
    };
    if (clear_mode) prune_tiles_clear_mode(pour, sum_box);
    else prune_tiles_touched(pour, sum_box);
}

}
