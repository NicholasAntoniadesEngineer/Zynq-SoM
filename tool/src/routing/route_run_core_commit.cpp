#include "route_run_core_internal.hpp"

#include <algorithm>
#include <cmath>
#include <set>

namespace schgen::route::run_detail {
namespace {

std::optional<Item> vip_center_snap(const World& world, const Item& drilled, Nm min_inset, Nm dam) {
    if (drilled.kind != ItemKind::via || drilled.net == no_net) return std::nullopt;
    const Board& board = world.board();
    const NetClass& entry = board.rules.classes[board.nets[static_cast<std::size_t>(drilled.net)].net_class];
    for (const std::size_t id : world.meeting(drilled)) {
        const Item& other = world.item(id);
        if (other.kind != ItemKind::pad || other.net != drilled.net || other.first != other.last) continue;
        if (other.first < drilled.first || other.first > drilled.last) continue;
        if (!touching(disc(drilled.shape.core[0], 0), other.shape)) continue;
        if (contains_disc(other.shape, drilled.shape.core[0], drilled.shape.radius + min_inset)) continue;
        const Box pb = other.shape.bound();
        const Point pc{(pb.x0 + pb.x1) / 2, (pb.y0 + pb.y1) / 2};
        const Item centered = via(board, drilled.net, pc);
        if (!via_vip_inset_ok(world, centered, min_inset)) continue;
        if (!within(centered.shape, board.outline, board.rules.edge_clearance) || has_same_via(world, centered) ||
            world.conflict(centered) || !world.via_connects_plane(centered) || !world.pierces_safely(centered) ||
            !world.pours_admit(centered) || !world.has_pad_mask_dam(centered, dam, min_inset))
            continue;
        bool needed_plane = false;
        bool landed_plane = false;
        for (std::size_t layer = drilled.first; layer <= drilled.last; ++layer) {
            const Layer& on = board.rules.layers[layer];
            if (on.kind == LayerKind::plane && on.carries(drilled.net) &&
                on.holds(drilled.net, drilled.shape.core[0], drilled.shape.radius, world.plane(layer))) {
                needed_plane = true;
                if (on.holds(drilled.net, pc, centered.shape.radius + entry.clearance, world.plane(layer)) &&
                    world.lands_on_main_plane(layer, centered))
                    landed_plane = true;
            }
        }
        if (!needed_plane || landed_plane) return centered;
    }
    return std::nullopt;
}

bool item_blocked(const World& world, const Item& item, const SearchSetup* overlap_guard) {
    if (overlap_guard == nullptr || overlap_guard->soft_from == 0) return world.conflict(item).has_value();
    std::vector<std::size_t> hits;
    world.conflicts_into(item, hits);
    for (const std::size_t id : hits) {
        if (id < overlap_guard->soft_from ||
            std::binary_search(overlap_guard->firm.begin(), overlap_guard->firm.end(), id))
            return true;
    }
    return false;
}

bool stage_commit_items(World& world, const Path& path, std::size_t mark, std::vector<std::size_t>& added,
                        std::vector<Item>& new_vias, Refusal& refusal, const SearchSetup* overlap_guard) {
    const std::vector<Point> empty_drills;
    for (const Item& item : path.items) {
        if (has_same_via(world, item)) continue;
        if (drilled(item)) {
            const bool dup = std::any_of(new_vias.begin(), new_vias.end(), [&](const Item& other) {
                return other.kind == item.kind && other.net == item.net && other.first <= item.first && other.last >= item.last &&
                       other.shape.core[0] == item.shape.core[0];
            });
            if (dup) continue;
            if (!via_vip_inset_ok(world, item)) {
                world.rollback(mark);
                added.clear();
                refusal = {item.shape.core[0], empty_drills};
                return false;
            }
            if (item_blocked(world, item, overlap_guard)) {
                world.rollback(mark);
                added.clear();
                return false;
            }
            new_vias.push_back(item);
            continue;
        }
        if (item_blocked(world, item, overlap_guard)) {
            world.rollback(mark);
            added.clear();
            return false;
        }
        added.push_back(world.add(item));
    }
    return true;
}

bool commit_via_cluster(World& world, std::size_t mark, const std::vector<Item>& cluster, std::vector<Point>& drills,
                        std::vector<std::size_t>& added, Refusal& refusal, const SearchSetup* overlap_guard) {
    for (const Item& v : cluster) {
        if (!world.via_connects_plane(v)) {
            world.rollback(mark);
            added.clear();
            refusal = {v.shape.core[0], drills};
            return false;
        }
    }
    const bool fast_ok = cluster.size() == 1 ? world.pours_admit(cluster.front()) : world.pours_admit_group(cluster);
    const std::size_t drills_before = drills.size();
    for (const Item& v : cluster) {
        if (item_blocked(world, v, overlap_guard)) {
            world.rollback(mark);
            added.clear();
            return false;
        }
        drills.push_back(v.shape.core[0]);
        added.push_back(world.add(v));
    }
    if (!fast_ok && !world.pours_hold_added(cluster)) {
        world.rollback(mark);
        added.clear();
        std::vector<Point> earlier(drills.begin(), drills.begin() + static_cast<std::ptrdiff_t>(drills_before));
        for (std::size_t i = 0; i + 1 < cluster.size(); ++i) earlier.push_back(cluster[i].shape.core[0]);
        refusal = {cluster.back().shape.core[0], std::move(earlier)};
        return false;
    }
    return true;
}

std::size_t max_joint_tries(bool use_gang, std::size_t max_spurns) {
    std::size_t max_tries = use_gang ? static_cast<std::size_t>(constants::gang_spurn_tries.value)
                                     : static_cast<std::size_t>(constants::spurn_tries.value);
    if (max_spurns > 0) max_tries = std::min(max_tries, max_spurns);
    return max_tries;
}

void try_snap_single_via(const World& world, Path& path) {
    if (path.items.size() == 1 && path.items.front().kind == ItemKind::via && !via_vip_inset_ok(world, path.items.front())) {
        if (const std::optional<Item> snapped = vip_center_snap(
                world, path.items.front(), static_cast<Nm>(vip_min_inset.value),
                static_cast<Nm>(constants::mask_dam_gap.value))) {
            path.items.front() = *snapped;
        }
    }
}

void spurn_refusal_site(const World& world, const Path& path, Point refusal_site, std::vector<Point>& spurned) {
    std::vector<Point> gang_vias;
    if (!path.items.empty()) {
        const Board& board = world.board();
        const int net = path.items.front().net;
        if (net != no_net) {
            const ViaKind& vk = board.rules.vias[board.rules.classes[board.nets[static_cast<std::size_t>(net)].net_class].via];
            const double gang_rad = 2.0 * static_cast<double>(vk.drill + board.rules.hole_spacing);
            for (const Item& item : path.items)
                if (drilled(item) && length_of(item.shape.core[0], refusal_site) <= gang_rad)
                    gang_vias.push_back(item.shape.core[0]);
        }
    }
    if (gang_vias.size() > 1) {
        double sx = 0.0, sy = 0.0;
        for (const Point& p : gang_vias) {
            sx += static_cast<double>(p.x);
            sy += static_cast<double>(p.y);
        }
        const Point centroid{static_cast<Nm>(std::llround(sx / static_cast<double>(gang_vias.size()))),
                             static_cast<Nm>(std::llround(sy / static_cast<double>(gang_vias.size())))};
        spurned.push_back(centroid);
        for (const Point& p : gang_vias) spurned.push_back(p);
    } else {
        spurned.push_back(refusal_site);
    }
}

}

bool has_same_via(const World& world, const Item& drilled) {
    if (drilled.kind != ItemKind::via) return false;
    for (const std::size_t id : world.meeting(drilled)) {
        const Item& other = world.item(id);
        if (other.kind == ItemKind::via && other.net == drilled.net && other.first <= drilled.first &&
            other.last >= drilled.last && other.shape.core[0] == drilled.shape.core[0])
            return true;
    }
    return false;
}

bool via_vip_inset_ok(const World& world, const Item& drilled, Nm min_inset) {
    if (drilled.kind != ItemKind::via || drilled.net == no_net || min_inset <= 0) return true;
    bool ok = true;
    world.each_meeting(drilled, [&](std::size_t id) {
        const Item& other = world.item(id);
        if (other.kind != ItemKind::pad || other.net != drilled.net || other.first != other.last) return true;
        if (other.first < drilled.first || other.first > drilled.last) return true;
        if (!touching(disc(drilled.shape.core[0], 0), other.shape)) return true;
        if (!contains_disc(other.shape, drilled.shape.core[0], drilled.shape.radius + min_inset)) {
            ok = false;
            return false;
        }
        return true;
    });
    if (!ok) return false;
    for (const CustomPadPart& part : world.board().custom_pad_parts) {
        if (part.net != drilled.net || part.layer < drilled.first || part.layer > drilled.last) continue;
        if (!touching(disc(drilled.shape.core[0], 0), part.shape)) continue;
        const Item& parent = world.item(part.pad_id);
        if (!contains_disc(parent.shape, drilled.shape.core[0], drilled.shape.radius + min_inset) &&
            !contains_disc(part.shape, drilled.shape.core[0], drilled.shape.radius + min_inset))
            return false;
    }
    return true;
}

bool commit(World& world, const Path& path, std::vector<std::size_t>& added, Refusal& refusal,
            const SearchSetup* overlap_guard) {
    const std::size_t mark = world.mark();
    std::vector<Item> new_vias;
    if (!stage_commit_items(world, path, mark, added, new_vias, refusal, overlap_guard)) return false;
    if (new_vias.empty()) return true;
    const Board& board = world.board();
    const auto cluster_reach_for = [&](const Item& v) -> double {
        if (v.net == no_net || static_cast<std::size_t>(v.net) >= board.nets.size()) return 0.0;
        const ViaKind& vk = board.rules.vias[board.rules.classes[board.nets[static_cast<std::size_t>(v.net)].net_class].via];
        return via_cluster_span_mult.value * static_cast<double>(vk.pad + board.rules.hole_spacing);
    };
    std::vector<Point> drills;
    std::vector<char> grouped(new_vias.size(), 0);
    for (std::size_t seed = 0; seed < new_vias.size(); ++seed) {
        if (grouped[seed]) continue;
        grouped[seed] = 1;
        std::vector<Item> cluster{new_vias[seed]};
        const double reach = cluster_reach_for(new_vias[seed]);
        for (std::size_t head = 0; head < cluster.size(); ++head) {
            const Point center = cluster[head].shape.core[0];
            for (std::size_t cand = 0; cand < new_vias.size(); ++cand) {
                if (grouped[cand]) continue;
                const double cand_reach = std::max(reach, cluster_reach_for(new_vias[cand]));
                if (length_of(center, new_vias[cand].shape.core[0]) <= cand_reach) {
                    grouped[cand] = 1;
                    cluster.push_back(new_vias[cand]);
                }
            }
        }
        if (!commit_via_cluster(world, mark, cluster, drills, added, refusal, overlap_guard)) return false;
    }
    return true;
}

void note_walls(const World& world, const std::vector<std::size_t>& blockers, std::size_t fixed, int self, Point about,
                std::map<int, double>& nearest, std::vector<std::size_t>& seen) {
    for (const std::size_t id : blockers) {
        if (id < fixed || !world.present(id) || world.item(id).net == self) continue;
        seen.push_back(id);
        const Item& item = world.item(id);
        double away = length_of(item.shape.core[0], about);
        for (std::size_t corner = 1; corner < item.shape.count; ++corner)
            away = std::min(away, length_of(item.shape.core[corner], about));
        const auto found = nearest.find(item.net);
        if (found == nearest.end() || away < found->second) nearest[item.net] = away;
    }
}

bool lay_jointly(World& world, SearchSetup& setup, const std::function<SearchResult(const SearchSetup&)>& find,
                 SearchResult& found, bool searched, std::vector<std::size_t>& added,
                 const std::function<bool(const SearchResult&)>& usable, bool sound, Load* failed_load, double floor_amps,
                 std::size_t max_spurns, const SearchSetup* overlap_guard) {
    std::vector<Point> kept = setup.spurned, instead;
    bool refused = false, flipped_earlier = false;
    std::size_t site_spurns = 0;
    for (std::size_t tried = 1;; ++tried) {
        if (tried > 1 || !searched) found = find(setup);
        added.clear();
        const std::size_t max_tries = max_joint_tries(flipped_earlier || !instead.empty(), max_spurns);
        if (!found.path && !instead.empty() && tried < max_tries) {
            flipped_earlier = true;
            setup.spurned = kept;
            setup.spurned.insert(setup.spurned.end(), instead.begin(), instead.end());
            instead.clear();
            continue;
        }
        found.spurned = refused && !found.path;
        if (!found.path || !usable(found)) return false;
        try_snap_single_via(world, *found.path);
        Refusal refusal;
        const std::size_t mark = world.mark();
        if (commit(world, *found.path, added, refusal, overlap_guard)) {
            if (!sound) return true;
            const Load load = load_of(world, added, BranchCluster::growing, floor_amps);
            if (load.sound) return true;
            if (failed_load != nullptr) *failed_load = load;
            world.rollback(mark);
            added.clear();
            return false;
        }
        if (!refusal.site) return false;
        refused = true;
        ++site_spurns;
        const std::vector<Point>& flip_src = !refusal.earlier.empty() ? refusal.earlier : instead;
        const std::size_t fail_max_tries = max_joint_tries(flipped_earlier || !flip_src.empty(), max_spurns);
        if (!flipped_earlier && !flip_src.empty() &&
            site_spurns >= static_cast<std::size_t>(constants::spurn_tries.value) / 2 && tried < fail_max_tries) {
            flipped_earlier = true;
            setup.spurned = kept;
            setup.spurned.insert(setup.spurned.end(), flip_src.begin(), flip_src.end());
            instead.clear();
            continue;
        }
        if (tried >= fail_max_tries) {
            found.path.reset();
            found.spurned = true;
            return false;
        }
        kept = setup.spurned;
        spurn_refusal_site(world, *found.path, *refusal.site, setup.spurned);
        instead = refusal.earlier;
    }
}

bool lay_admitted(World& world, SearchSetup& setup, const std::function<SearchResult(const SearchSetup&)>& find,
                  SearchResult& found, std::vector<std::size_t>& added) {
    return lay_jointly(world, setup, find, found, false, added, [](const SearchResult&) { return true; }, false);
}

std::string spurned_note(bool spurned) {
    return spurned ? ", every way found changing layer more than once where the vias together would leave a pour narrower than its current needs"
                   : "";
}

bool lay_loaded(World& world, SearchSetup setup, int net, const std::vector<std::size_t>& sources,
                std::vector<std::size_t> goals, bool drop, bool merge, std::vector<std::size_t>& added,
                SearchResult& found, std::size_t& opened, Load* failed_load) {
    const std::set<std::size_t> own(sources.begin(), sources.end());
    if (failed_load != nullptr) *failed_load = Load{};
    for (std::size_t attempt = 0; attempt < static_cast<std::size_t>(constants::merge_tries.value); ++attempt) {
        const std::size_t mark = world.mark();
        if (!lay_admitted(world, setup, [&](const SearchSetup& wanted) {
                SearchResult result =
                    drop ? find_plane_drop(world, wanted, net, sources) : find_path(world, wanted, net, sources, goals);
                opened += result.opened;
                return result;
            }, found, added))
            return false;
        const Load load = load_of(world, added);
        if (load.sound) return true;
        if (failed_load != nullptr && load.narrow_old && !load.narrow_old_items.empty() &&
            (failed_load->narrow_old_items.empty() || !load.narrow_new)) {
            *failed_load = load;
        }
        world.rollback(mark);
        added.clear();
        if (merge && load.narrow_new) setup.amps = std::max(setup.amps, load.amps);
        if (!merge || load.narrow_old || !load.narrow_new) {
            const std::vector<std::size_t> cluster =
                load.touched.empty() ? std::vector<std::size_t>{} : copper_from(world, net, load.touched);
            for (const std::size_t id : cluster)
                if (own.count(id) == 0) setup.shun.push_back(id);
        }
        std::sort(setup.shun.begin(), setup.shun.end());
        setup.shun.erase(std::unique(setup.shun.begin(), setup.shun.end()), setup.shun.end());
        goals.erase(std::remove_if(goals.begin(), goals.end(),
                                   [&](std::size_t id) { return std::binary_search(setup.shun.begin(), setup.shun.end(), id); }),
                    goals.end());
        if (!drop && goals.empty()) break;
    }
    found.path.reset();
    return false;
}

bool laid_sound(World& world, std::size_t mark, const std::vector<std::size_t>& added) {
    if (load_of(world, added).sound) return true;
    world.rollback(mark);
    return false;
}

}
