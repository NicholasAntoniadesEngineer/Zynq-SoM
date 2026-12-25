#include "route_guard_internal.hpp"

namespace schgen::route {
using namespace guard_detail;

namespace {

using Pour = GuardDetail::Pour;
using Judge = GuardDetail::Judge;
using Pin = GuardDetail::Pin;
using ParallelLeg = GuardDetail::ParallelLeg;
using ParallelGroup = GuardDetail::ParallelGroup;
using GroupMemberMap = GuardDetail::GroupMemberMap;

const Judge& leg_judge_of(const std::vector<Pour>& pours, const ParallelLeg& leg) {
    const Pour& pour = pours[leg.pour];
    return leg.merged ? pour.merged_judges[leg.judge] : pour.judges[leg.judge];
}

void collect_via_load_amps(const World& world, const std::vector<PourLoad>& loads, std::map<const Item*, double>& via_load_amps,
                           std::map<std::size_t, const PourLoad*>& load_by_pad) {
    for (const PourLoad& load : loads) {
        for (const Item* pad : load.pads) load_by_pad[static_cast<std::size_t>(pad - &world.item(0))] = &load;
        if (load.amps == 0) continue;
        std::size_t via_count = 0;
        for (const Item* d : load.drills)
            if (d->kind == ItemKind::via) ++via_count;
        if (via_count == 0) continue;
        const double per_via = std::abs(load.amps) / static_cast<double>(via_count);
        for (const Item* d : load.drills)
            if (d->kind == ItemKind::via) via_load_amps[d] += per_via;
    }
}

void check_leg_side_direct(const World& world, const Pour& pour, const Judge& judge, const Islands& islands,
                           const std::map<std::size_t, const PourLoad*>& load_by_pad, const std::vector<std::size_t>& side,
                           std::vector<Box>& boxes, bool& direct_flag, bool& any_flag) {
    const auto check_load_drills = [&](const PourLoad* load) {
        for (const Item* d : load->drills) {
            if (d->first > pour.layer || pour.layer > d->last) continue;
            const std::vector<std::size_t> under = islands.under(*d);
            if (std::find(under.begin(), under.end(), pour.island) != under.end()) {
                direct_flag = true;
                any_flag = true;
                break;
            }
        }
    };
    if (side.empty()) {
        const auto found = load_by_pad.find(judge.pin_pad);
        if (found == load_by_pad.end()) return;
        for (const Item* pad : found->second->pads) boxes.push_back(pad->shape.bound());
        check_load_drills(found->second);
        return;
    }
    for (const std::size_t p : side) {
        const Pin& pin = pour.pins[p];
        for (const std::size_t pad_id : pin.pads) boxes.push_back(world.item(pad_id).shape.bound());
        if (pin.pads.empty()) continue;
        const auto found = load_by_pad.find(pin.pads.front());
        if (found != load_by_pad.end()) check_load_drills(found->second);
    }
}

std::size_t pick_best_parallel_layer(const std::map<std::size_t, double>& r_cu_layer, std::map<std::size_t, bool>& direct_from_layer,
                                     std::map<std::size_t, bool>& direct_to_layer) {
    const double eps = constants::parallel_ratio_eps.value;
    std::size_t best_layer = r_cu_layer.begin()->first;
    const auto direct_sides = [&](std::size_t layer) -> int {
        return (direct_from_layer[layer] ? 1 : 0) + (direct_to_layer[layer] ? 1 : 0);
    };
    for (const auto& [layer, ratio] : r_cu_layer) {
        if (ratio > r_cu_layer.at(best_layer) + eps ||
            (std::abs(ratio - r_cu_layer.at(best_layer)) <= eps &&
             (direct_sides(layer) > direct_sides(best_layer) || (direct_sides(layer) == direct_sides(best_layer) && layer < best_layer))))
            best_layer = layer;
    }
    return best_layer;
}

void accumulate_stitch_via_credits(const World& world, const std::vector<Pour>& pours, const std::map<std::size_t, const Islands*>& island_refs,
                                   const ParallelGroup& group, std::size_t last, const std::map<const Item*, double>& via_load_amps,
                                   const std::map<std::size_t, double>& r_cu_layer, const std::map<std::pair<std::size_t, std::size_t>, std::vector<std::size_t>>& legs_at,
                                   const std::vector<Box>& from_boxes, const std::vector<Box>& to_boxes, std::size_t best_layer,
                                   const std::map<std::size_t, bool>& direct_from_layer, const std::map<std::size_t, bool>& direct_to_layer,
                                   std::vector<double>& c_src, std::vector<double>& c_snk) {
    for (std::size_t id = 0; id < last; ++id) {
        if (!world.present(id)) continue;
        const Item& v = world.item(id);
        if (v.net != group.net || v.kind != ItemKind::via) continue;
        std::set<std::size_t> hit_layers;
        std::vector<std::size_t> hit_legs;
        for (const auto& [layer_ratio, ignored] : r_cu_layer) {
            if (v.first > layer_ratio || layer_ratio > v.last) continue;
            const Islands& islands = *island_refs.at(layer_ratio);
            for (const std::size_t u : islands.under(v)) {
                const auto it = legs_at.find({layer_ratio, u});
                if (it == legs_at.end()) continue;
                hit_layers.insert(layer_ratio);
                hit_legs.insert(hit_legs.end(), it->second.begin(), it->second.end());
            }
        }
        if (hit_layers.size() < 2) continue;
        const double rating = v.drill > 0 ? via_amps(v.drill) : 0.0;
        const auto used = via_load_amps.find(&v);
        const double credit = used == via_load_amps.end() ? rating : std::max(0.0, rating - used->second);
        const double share = credit / static_cast<double>(hit_layers.size() - 1);
        const bool is_src = GuardDetail::min_distance_to_boxes(v.shape.core[0], from_boxes) <= GuardDetail::min_distance_to_boxes(v.shape.core[0], to_boxes);
        for (const std::size_t li : hit_legs) {
            const std::size_t leg_layer = pours[group.legs[li].pour].layer;
            if (leg_layer == best_layer && direct_from_layer.at(best_layer) && direct_to_layer.at(best_layer)) continue;
            (is_src ? c_src[li] : c_snk[li]) += share;
        }
    }
}

void assign_leg_via_caps(const std::vector<Pour>& pours, ParallelGroup& group, std::size_t best_layer, bool any_direct_from, bool any_direct_to,
                         const std::map<std::size_t, bool>& direct_from_layer, const std::map<std::size_t, bool>& direct_to_layer,
                         const std::vector<double>& c_src, const std::vector<double>& c_snk) {
    for (std::size_t li = 0; li < group.legs.size(); ++li) {
        ParallelLeg& leg = group.legs[li];
        const std::size_t leg_layer = pours[leg.pour].layer;
        if (leg_layer != best_layer) {
            leg.via_cap = group.amps > 0 ? std::min(c_src[li], c_snk[li]) / group.amps : 0.0;
        } else {
            const bool need_src = any_direct_from && !direct_from_layer.at(best_layer);
            const bool need_snk = any_direct_to && !direct_to_layer.at(best_layer);
            if (need_src && need_snk) leg.via_cap = group.amps > 0 ? std::min(c_src[li], c_snk[li]) / group.amps : 0.0;
            else if (need_src) leg.via_cap = group.amps > 0 ? c_src[li] / group.amps : 0.0;
            else if (need_snk) leg.via_cap = group.amps > 0 ? c_snk[li] / group.amps : 0.0;
            else leg.via_cap = std::numeric_limits<double>::infinity();
        }
    }
}

void append_single_shortfall(const Pour& pour, const Judge& judge, Nm spare, std::vector<PourShortfall>& out) {
    if (judge.group.has_value()) return;
    const Nm step = pour.picture.step, needs = static_cast<Nm>(judge.need) * step, has = static_cast<Nm>(judge.flow) * step;
    if (has >= needs + spare) return;
    PourShortfall gap{pour.net, pour.layer, needs + spare, has, {}};
    for (const std::size_t at : judge.neck) gap.neck.push_back(pour.picture.centre(at));
    out.push_back(std::move(gap));
}

void append_group_shortfall(const std::vector<Pour>& pours, const ParallelGroup& group, Nm spare, std::vector<PourShortfall>& out) {
    if (group.legs.empty()) return;
    const double eps = constants::parallel_ratio_eps.value;
    double combined = 0.0, best_r = -1.0, worst_r = std::numeric_limits<double>::infinity();
    std::size_t ref_idx = 0;
    std::optional<std::size_t> neck_idx;
    for (std::size_t li = 0; li < group.legs.size(); ++li) {
        const ParallelLeg& leg = group.legs[li];
        const Pour& pour = pours[leg.pour];
        const Judge& judge = leg_judge_of(pours, leg);
        const double r_cu = GuardDetail::leg_cu_ratio(pour, judge, leg);
        combined += std::min(leg.via_cap, r_cu);
        if (r_cu > best_r) {
            best_r = r_cu;
            ref_idx = li;
        }
        if (!judge.neck.empty() && r_cu < worst_r) {
            worst_r = r_cu;
            neck_idx = li;
        }
    }
    const ParallelLeg& ref_leg = group.legs[ref_idx];
    const Nm needs_ref = ref_leg.full_need;
    const double req_ratio = needs_ref > 0 ? static_cast<double>(needs_ref + spare) / static_cast<double>(needs_ref) : 1.0;
    if (combined + eps >= req_ratio) return;
    const Nm has_eff = static_cast<Nm>(std::floor(combined * static_cast<double>(needs_ref)));
    PourShortfall gap{group.net, pours[ref_leg.pour].layer, needs_ref + spare, has_eff, {}};
    if (neck_idx) {
        const ParallelLeg& weak = group.legs[*neck_idx];
        const Pour& weak_pour = pours[weak.pour];
        for (const std::size_t at : leg_judge_of(pours, weak).neck) gap.neck.push_back(weak_pour.picture.centre(at));
    }
    out.push_back(std::move(gap));
}

}

const PourGuard::Judge& PourGuard::leg_judge(const ParallelLeg& leg) const {
    return leg_judge_of(pours_, leg);
}

void GuardDetail::append_parallel_groups(const PourGuard& guard, const GroupMemberMap& grouped, bool is_merged, bool routed,
                                         std::vector<ParallelGroup>& out) {
    for (const auto& [key, members] : grouped) {
        std::set<std::size_t> distinct_layers;
        for (const auto& [pi, ji] : members) distinct_layers.insert(guard.pours_[pi].layer);
        if (distinct_layers.size() < 2) continue;
        const std::size_t group_idx = out.size();
        ParallelGroup group;
        group.net = std::get<0>(key);
        group.kind = std::get<1>(key);
        group.pin_pad = std::get<2>(key);
        for (const auto& [pi, ji] : members) {
            Pour& pour = guard.pours_[pi];
            Judge& judge = is_merged ? pour.merged_judges[ji] : pour.judges[ji];
            judge.group = group_idx;
            group.amps = std::max(group.amps, judge.amps);
            group.legs.push_back({pi, ji, judge.full_need, 0.0, is_merged});
        }
        compute_via_caps_for(guard, group, routed);
        out.push_back(std::move(group));
    }
}

void PourGuard::rebuild_merged_groups() const {
    merged_groups_.clear();
    GuardDetail::GroupMemberMap grouped;
    for (std::size_t pi = 0; pi < pours_.size(); ++pi) {
        Pour& pour = pours_[pi];
        if (!pour.parallel) continue;
        for (std::size_t mji = 0; mji < pour.merged_judges.size(); ++mji) {
            Judge& mj = pour.merged_judges[mji];
            mj.group = std::nullopt;
            grouped[{pour.net, mj.kind, mj.pin_pad}].emplace_back(pi, mji);
        }
    }
    GuardDetail::append_parallel_groups(*this, grouped, true, true, merged_groups_);
}

void PourGuard::compute_via_caps(ParallelGroup& group, bool routed) const {
    const std::size_t last = routed ? world_.size() : world_.board().fixed.size();
    const std::vector<PourLoad> loads = loads_of(group.net, routed);
    std::map<const Item*, double> via_load_amps;
    std::map<std::size_t, const PourLoad*> load_by_pad;
    collect_via_load_amps(world_, loads, via_load_amps, load_by_pad);
    std::vector<Box> from_boxes, to_boxes;
    std::map<std::size_t, double> r_cu_layer;
    std::map<std::size_t, bool> direct_from_layer, direct_to_layer;
    bool any_direct_from = false, any_direct_to = false;
    std::map<std::pair<std::size_t, std::size_t>, std::vector<std::size_t>> legs_at;
    for (std::size_t li = 0; li < group.legs.size(); ++li) {
        const ParallelLeg& leg = group.legs[li];
        const Pour& pour = pours_[leg.pour];
        const Judge& judge = leg_judge(leg);
        const Islands& islands = *island_refs_.at(pour.layer);
        legs_at[{pour.layer, pour.island}].push_back(li);
        r_cu_layer[pour.layer] += GuardDetail::leg_cu_ratio(pour, judge, leg);
        check_leg_side_direct(world_, pour, judge, islands, load_by_pad, judge.from, from_boxes, direct_from_layer[pour.layer], any_direct_from);
        check_leg_side_direct(world_, pour, judge, islands, load_by_pad, judge.to, to_boxes, direct_to_layer[pour.layer], any_direct_to);
    }
    const std::size_t best_layer = pick_best_parallel_layer(r_cu_layer, direct_from_layer, direct_to_layer);
    std::vector<double> c_src(group.legs.size(), 0.0), c_snk(group.legs.size(), 0.0);
    accumulate_stitch_via_credits(world_, pours_, island_refs_, group, last, via_load_amps, r_cu_layer, legs_at, from_boxes, to_boxes,
                                  best_layer, direct_from_layer, direct_to_layer, c_src, c_snk);
    assign_leg_via_caps(pours_, group, best_layer, any_direct_from, any_direct_to, direct_from_layer, direct_to_layer, c_src, c_snk);
}

std::vector<PourShortfall> PourGuard::shortfalls(Nm spare) const {
    std::vector<PourShortfall> out;
    for (const Pour& pour : pours_) {
        for (const Judge& judge : pour.judges) append_single_shortfall(pour, judge, spare, out);
        for (const Judge& judge : pour.merged_judges) append_single_shortfall(pour, judge, spare, out);
    }
    for (const ParallelGroup& group : groups_) append_group_shortfall(pours_, group, spare, out);
    for (const ParallelGroup& group : merged_groups_) append_group_shortfall(pours_, group, spare, out);
    return out;
}

bool PourGuard::group_holds(const ParallelGroup& group) const {
    const double eps = constants::parallel_ratio_eps.value;
    double combined = 0.0;
    for (const ParallelLeg& leg : group.legs) {
        const Pour& pour = pours_[leg.pour];
        const Judge& judge = leg_judge(leg);
        combined += std::min(leg.via_cap, GuardDetail::leg_cu_ratio(pour, judge, leg));
    }
    return combined + eps >= 1.0;
}

bool PourGuard::group_zero_reroute(const ParallelGroup& group, std::uint32_t cell_epoch) const {
    Scratch& work = scratch_;
    const double eps = constants::parallel_ratio_eps.value;
    double r_min = 0.0;
    std::size_t total_crossing = 0;
    for (std::size_t li = 0; li < group.legs.size(); ++li) {
        const ParallelLeg& leg = group.legs[li];
        const Pour& pour = pours_[leg.pour];
        const Judge& judge = leg_judge(leg);
        const double unit = leg.full_need > 0 ? static_cast<double>(pour.picture.step) / static_cast<double>(leg.full_need) : 0.0;
        std::size_t leg_cross = 0;
        if (work.pour_cell_stamp[leg.pour] == cell_epoch &&
            (leg.merged || (work.pour_touch_mask[leg.pour] & touch_bit(leg.judge)) != 0)) {
            const std::size_t cross = count_crossing(pour, judge, work.pour_cells[leg.pour]);
            leg_cross = std::min(cross, judge.flow);
            total_crossing += leg_cross;
        }
        const std::size_t base_flow = judge.flow - leg_cross;
        r_min += std::min(leg.via_cap, static_cast<double>(base_flow) * unit);
    }
    return total_crossing == 0 || r_min + eps >= 1.0;
}

bool PourGuard::group_keeps_parallel(const ParallelGroup& group, std::uint32_t cell_epoch, const std::vector<Box>* min_windows, std::vector<Box>* used_windows) const {
    Scratch& work = scratch_;
    const double eps = constants::parallel_ratio_eps.value;
    std::vector<std::size_t>& crossing = work.group_crossing;
    std::vector<std::size_t>& candidates = work.group_candidates;
    crossing.assign(group.legs.size(), 0);
    candidates.clear();
    double r_min = 0.0, total_headroom = 0.0;
    std::size_t total_crossing = 0;
    for (std::size_t li = 0; li < group.legs.size(); ++li) {
        const ParallelLeg& leg = group.legs[li];
        const Pour& pour = pours_[leg.pour];
        const Judge& judge = leg_judge(leg);
        const double unit = leg.full_need > 0 ? static_cast<double>(pour.picture.step) / static_cast<double>(leg.full_need) : 0.0;
        if (work.pour_cell_stamp[leg.pour] == cell_epoch &&
            (leg.merged || (work.pour_touch_mask[leg.pour] & touch_bit(leg.judge)) != 0)) {
            const std::size_t cross = count_crossing(pour, judge, work.pour_cells[leg.pour]);
            crossing[li] = std::min(cross, judge.flow);
            total_crossing += crossing[li];
        }
        const std::size_t base_flow = judge.flow - crossing[li];
        const double r_leg_min = std::min(leg.via_cap, static_cast<double>(base_flow) * unit);
        const double r_leg_cap = std::min(leg.via_cap, static_cast<double>(judge.flow) * unit);
        const double headroom = std::max(0.0, r_leg_cap - r_leg_min);
        r_min += r_leg_min;
        total_headroom += headroom;
        if (crossing[li] > 0 && headroom > 0.0 && unit > 0.0) candidates.push_back(li);
    }
    if (total_crossing == 0 || r_min + eps >= 1.0) return true;
    if (r_min + total_headroom + eps < 1.0) return false;
    std::sort(candidates.begin(), candidates.end(), [&](std::size_t a, std::size_t b) {
        return group.legs[a].full_need < group.legs[b].full_need;
    });
    double r_post = r_min;
    for (const std::size_t li : candidates) {
        const double deficit = 1.0 - eps - r_post;
        if (deficit <= 0.0) break;
        const ParallelLeg& leg = group.legs[li];
        const Pour& pour = pours_[leg.pour];
        const Judge& judge = leg_judge(leg);
        const double unit = static_cast<double>(pour.picture.step) / static_cast<double>(leg.full_need);
        const std::size_t base_flow = judge.flow - crossing[li];
        const double r_leg_min = std::min(leg.via_cap, static_cast<double>(base_flow) * unit);
        const double leg_max_gain = std::max(0.0, std::min(leg.via_cap, static_cast<double>(judge.flow) * unit) - r_leg_min);
        if (leg_max_gain <= 0.0) continue;
        const double want_gain = std::min(deficit, leg_max_gain);
        std::size_t max_wanted = static_cast<std::size_t>(std::ceil(want_gain / unit));
        max_wanted = std::min(max_wanted, crossing[li]);
        if (max_wanted == 0) continue;
        const std::vector<std::size_t>& cells = work.pour_cells[leg.pour];
        const Box* min_w = min_windows != nullptr ? &(*min_windows)[leg.pour] : nullptr;
        Box actual_w{};
        const std::size_t best_mended = reroute_progressive(pour, judge, cells, max_wanted, min_w, used_windows != nullptr ? &actual_w : nullptr);
        if (used_windows != nullptr) (*used_windows)[leg.pour] = actual_w;
        const double r_leg_post = std::min(leg.via_cap, static_cast<double>(base_flow + best_mended) * unit);
        r_post += std::max(0.0, r_leg_post - r_leg_min);
    }
    return r_post + eps >= 1.0;
}

void GuardDetail::refresh_touched_pours_and_groups(const PourGuard& guard, const std::vector<std::size_t>& touched_pours, std::vector<std::size_t>& touched_groups) {
    std::sort(touched_groups.begin(), touched_groups.end());
    touched_groups.erase(std::unique(touched_groups.begin(), touched_groups.end()), touched_groups.end());
    for (const std::size_t pour_idx : touched_pours) guard.refresh(guard.pours_[pour_idx]);
    for (const std::size_t group_idx : touched_groups)
        for (const ParallelLeg& leg : guard.groups_[group_idx].legs) guard.refresh(guard.pours_[leg.pour]);
}

std::vector<std::size_t> GuardDetail::collect_touched_merged_groups(const PourGuard& guard, const std::vector<std::size_t>& touched_pours) {
    std::vector<std::size_t> touched_merged_groups;
    for (const std::size_t pour_idx : touched_pours)
        for (const Judge& mj : guard.pours_[pour_idx].merged_judges)
            if (mj.group.has_value()) touched_merged_groups.push_back(*mj.group);
    std::sort(touched_merged_groups.begin(), touched_merged_groups.end());
    touched_merged_groups.erase(std::unique(touched_merged_groups.begin(), touched_merged_groups.end()), touched_merged_groups.end());
    return touched_merged_groups;
}

std::uint32_t GuardDetail::prepare_pour_cell_epoch(const PourGuard& guard) {
    Scratch& work = guard.scratch_;
    if (work.pour_cells.size() < guard.pours_.size()) {
        work.pour_cells.resize(guard.pours_.size());
        work.pour_touch_mask.assign(guard.pours_.size(), 0);
        work.pour_cell_stamp.assign(guard.pours_.size(), 0);
        work.pour_cell_epoch = 0;
    }
    return next_epoch(work.pour_cell_stamp, work.pour_cell_epoch, guard.pours_.size());
}

bool GuardDetail::eval_pour_zero_reroute(const PourGuard& guard, const Pour& pour, std::size_t pour_idx, std::vector<std::size_t> cells, std::uint32_t cell_epoch) {
    std::uint64_t touched = 0;
    for (const std::size_t at : cells) touched |= pour.judge_touch_mask[at];
    const bool judges_ok = for_each_touched_judge(pour, touched, [&](const Judge& judge) {
        if (judge.group.has_value() || judge.twin) return true;
        const std::size_t crossing = guard.count_crossing(pour, judge, cells);
        return crossing == 0 || judge.flow >= judge.need + crossing;
    });
    if (!judges_ok || !guard.keeps_connectivity(pour, cells)) return false;
    Scratch& work = guard.scratch_;
    work.pour_cells[pour_idx] = std::move(cells);
    work.pour_touch_mask[pour_idx] = touched;
    work.pour_cell_stamp[pour_idx] = cell_epoch;
    return true;
}

bool GuardDetail::finish_parallel_zero_reroute(const PourGuard& guard, const std::vector<std::size_t>& touched_pours, const std::vector<std::size_t>& touched_groups, std::uint32_t cell_epoch) {
    for (const std::size_t group_idx : touched_groups)
        if (!guard.group_zero_reroute(guard.groups_[group_idx], cell_epoch)) return false;
    for (const std::size_t group_idx : collect_touched_merged_groups(guard, touched_pours))
        if (!guard.group_zero_reroute(guard.merged_groups_[group_idx], cell_epoch)) return false;
    return true;
}

void GuardDetail::prepare_keeps_parallel(const PourGuard& guard, const std::vector<std::size_t>& touched_pours, const std::vector<std::size_t>& touched_groups, std::vector<Box>* used_windows) {
    for (const std::size_t pour_idx : touched_pours) guard.refresh(guard.pours_[pour_idx]);
    for (const std::size_t group_idx : touched_groups)
        for (const ParallelLeg& leg : guard.groups_[group_idx].legs) guard.refresh(guard.pours_[leg.pour]);
    if (used_windows != nullptr) {
        used_windows->resize(guard.pours_.size());
        for (const std::size_t pour_idx : touched_pours) {
            const IslandPicture& pic = guard.pours_[pour_idx].picture;
            (*used_windows)[pour_idx] = {0, 0, std::max<Nm>(0, pic.columns - 1), std::max<Nm>(0, pic.rows - 1)};
        }
    }
}

bool GuardDetail::eval_pour_keeps_parallel(const PourGuard& guard, const Pour& pour, std::size_t pour_idx, std::vector<std::size_t> cells, std::uint32_t cell_epoch,
                                           const std::vector<Box>* min_windows, std::vector<Box>* used_windows, std::vector<std::size_t>* failed_pours) {
    std::uint64_t touched = 0;
    for (const std::size_t at : cells) touched |= pour.judge_touch_mask[at];
    Scratch& work = guard.scratch_;
    std::vector<std::pair<std::size_t, const Judge*>>& mending = work.mending;
    mending.clear();
    bool pour_ok = for_each_touched_judge(pour, touched, [&](const Judge& judge) {
        if (judge.group.has_value() || judge.twin) return true;
        const std::size_t crossing = guard.count_crossing(pour, judge, cells);
        if (crossing == 0 || judge.flow >= judge.need + crossing) return true;
        if (judge.flow < judge.need) return false;
        mending.emplace_back(crossing - (judge.flow - judge.need), &judge);
        return true;
    });
    if (pour_ok && !guard.keeps_connectivity(pour, cells)) pour_ok = false;
    if (pour_ok && !mending.empty()) {
        std::sort(mending.begin(), mending.end(), [](const auto& one, const auto& other) { return one.first > other.first; });
        const Box* min_w = min_windows != nullptr ? &(*min_windows)[pour_idx] : nullptr;
        Box actual_w{};
        for (const auto& [wanted, judge] : mending) {
            const std::size_t got = guard.reroute_progressive(pour, *judge, cells, wanted, min_w, used_windows != nullptr ? &actual_w : nullptr);
            if (used_windows != nullptr) (*used_windows)[pour_idx] = actual_w;
            if (got < wanted) {
                pour_ok = false;
                break;
            }
        }
    }
    if (!pour_ok) {
        if (failed_pours == nullptr) return false;
        failed_pours->push_back(pour_idx);
    }
    work.pour_cells[pour_idx] = std::move(cells);
    work.pour_touch_mask[pour_idx] = touched;
    work.pour_cell_stamp[pour_idx] = cell_epoch;
    return true;
}

bool GuardDetail::finish_keeps_parallel(const PourGuard& guard, const std::vector<std::size_t>& touched_pours, const std::vector<std::size_t>& touched_groups,
                                        std::uint32_t cell_epoch, std::vector<std::size_t>* failed_pours, const std::vector<Box>* min_windows, std::vector<Box>* used_windows) {
    for (const std::size_t group_idx : touched_groups) {
        if (!guard.group_keeps_parallel(guard.groups_[group_idx], cell_epoch, min_windows, used_windows)) {
            if (failed_pours == nullptr) return false;
            for (const ParallelLeg& leg : guard.groups_[group_idx].legs) failed_pours->push_back(leg.pour);
        }
    }
    for (const std::size_t group_idx : collect_touched_merged_groups(guard, touched_pours)) {
        if (failed_pours != nullptr)
            for (const ParallelLeg& leg : guard.merged_groups_[group_idx].legs) guard.refresh(guard.pours_[leg.pour]);
        if (!guard.group_keeps_parallel(guard.merged_groups_[group_idx], cell_epoch, min_windows, used_windows)) {
            if (failed_pours == nullptr) return false;
            for (const ParallelLeg& leg : guard.merged_groups_[group_idx].legs) failed_pours->push_back(leg.pour);
        }
    }
    return failed_pours == nullptr || failed_pours->empty();
}

}
