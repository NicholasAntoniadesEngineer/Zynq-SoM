#include "route_guard_internal.hpp"

namespace schgen::route {
using namespace guard_detail;

namespace {

using Pour = GuardDetail::Pour;
using Judge = GuardDetail::Judge;
using Pin = GuardDetail::Pin;
using Scratch = GuardDetail::Scratch;

std::uint32_t reserve_hole_stamps(Scratch& work, std::uint32_t count) {
    if (work.hole_stamp > std::numeric_limits<std::uint32_t>::max() - count - 1) {
        std::fill(work.holed.begin(), work.holed.end(), 0);
        work.hole_stamp = 0;
    }
    const std::uint32_t first = work.hole_stamp + 1;
    work.hole_stamp += count;
    return first;
}

template <typename Pred>
bool all_pour_terminals_match(const Pour& pour, Pred&& pred) {
    for (const Pin& pin : pour.pins) {
        if (pin.amps == 0 || pin.cells.empty()) continue;
        if (!pred(pin.cells)) return false;
    }
    for (const Judge& mj : pour.merged_judges) {
        if (mj.merged_cells.empty()) continue;
        if (!pred(mj.merged_cells)) return false;
    }
    for (const std::vector<std::size_t>& anchor : pour.anchors) {
        if (anchor.empty()) continue;
        if (!pred(anchor)) return false;
    }
    return true;
}

bool pins_keep_open_outside_cut(const Pour& pour, const Scratch& work, std::uint32_t cut_tag, bool already_blocked) {
    const IslandPicture& picture = pour.picture;
    return all_pour_terminals_match(pour, [&](const std::vector<std::size_t>& target) {
        if (already_blocked) {
            bool touched = false;
            for (const std::size_t at : target) {
                if (!picture.copper[at]) continue;
                if (work.holed[at] == cut_tag) touched = true;
                if (pour.blocked[at] == 0) return true;
            }
            return !touched;
        }
        bool had_open = false;
        for (const std::size_t at : target) {
            if (!picture.copper[at] || pour.blocked[at] > 0) continue;
            had_open = true;
            if (work.holed[at] != cut_tag) return true;
        }
        return !had_open;
    });
}

std::uint32_t find_comp_root(Scratch& work, std::uint32_t x) {
    while (work.comp_parent[x] != x) {
        work.comp_parent[x] = work.comp_parent[work.comp_parent[x]];
        x = work.comp_parent[x];
    }
    return x;
}

std::uint32_t seed_rim_clusters(const Pour& pour, Scratch& work, const std::array<std::ptrdiff_t, 4>& offsets,
                                std::uint32_t rim_cur, std::uint32_t base_tag) {
    std::uint32_t clusters = 0;
    work.comp_parent.clear();
    work.comp_head.clear();
    work.comp_queues_alive.clear();
    work.comp_role.clear();
    work.comp_exhausted.clear();
    for (const std::uint32_t seed : work.starts) {
        if (work.holed[seed] != rim_cur) continue;
        const std::uint32_t comp = clusters++;
        if (work.comp_queues.size() < clusters) work.comp_queues.emplace_back();
        auto& q = work.comp_queues[comp];
        q.clear();
        q.push_back(seed);
        work.holed[seed] = base_tag + comp;
        std::uint8_t role = pour.pin_role[seed];
        for (std::size_t head = 0; head < q.size(); ++head) {
            const std::size_t cur = q[head];
            const std::uint8_t mask = pour.sides[cur];
            for (std::size_t side = 0; side < offsets.size(); ++side) {
                if (((mask >> side) & 1u) == 0) continue;
                const std::size_t next = static_cast<std::size_t>(static_cast<std::ptrdiff_t>(cur) + offsets[side]);
                if (work.holed[next] != rim_cur) continue;
                work.holed[next] = base_tag + comp;
                role |= pour.pin_role[next];
                q.push_back(static_cast<std::uint32_t>(next));
            }
        }
        work.comp_parent.push_back(comp);
        work.comp_head.push_back(0);
        work.comp_queues_alive.push_back(1);
        work.comp_role.push_back(role);
        work.comp_exhausted.push_back(0);
    }
    return clusters;
}

bool expand_rim_clusters_until_merged(const Pour& pour, Scratch& work, const std::array<std::ptrdiff_t, 4>& offsets,
                                      std::uint32_t clusters, std::uint32_t cut_cur, std::uint32_t base_tag,
                                      std::uint32_t& alive, bool& any_exhausted_pin) {
    const IslandPicture& picture = pour.picture;
    std::uint32_t distinct = clusters;
    alive = clusters;
    any_exhausted_pin = false;
    while (distinct > 1 && alive > 1) {
        for (std::uint32_t c = 0; c < clusters && distinct > 1 && alive > 1; ++c) {
            auto& q = work.comp_queues[c];
            if (work.comp_head[c] >= q.size()) continue;
            const std::size_t cur = q[work.comp_head[c]++];
            std::uint32_t rc = find_comp_root(work, c);
            const std::uint8_t mask = pour.sides[cur];
            for (std::size_t side = 0; side < offsets.size(); ++side) {
                if (((mask >> side) & 1u) == 0) continue;
                const std::size_t next = static_cast<std::size_t>(static_cast<std::ptrdiff_t>(cur) + offsets[side]);
                if (!picture.copper[next] || pour.blocked[next] > 0) continue;
                const std::uint32_t tag = work.holed[next];
                if (tag == cut_cur) continue;
                if (tag < base_tag) {
                    work.holed[next] = base_tag + c;
                    work.comp_role[rc] |= pour.pin_role[next];
                    q.push_back(static_cast<std::uint32_t>(next));
                } else {
                    const std::uint32_t ro = find_comp_root(work, tag - base_tag);
                    if (ro != rc) {
                        work.comp_parent[ro] = rc;
                        work.comp_role[rc] |= work.comp_role[ro];
                        work.comp_queues_alive[rc] += work.comp_queues_alive[ro];
                        if (!work.comp_exhausted[ro]) --alive;
                        --distinct;
                        if (distinct == 1) return true;
                    }
                }
            }
            if (work.comp_head[c] == q.size()) {
                rc = find_comp_root(work, c);
                --work.comp_queues_alive[rc];
                if (work.comp_queues_alive[rc] == 0) {
                    work.comp_exhausted[rc] = 1;
                    --alive;
                    if (work.comp_role[rc] != 0) any_exhausted_pin = true;
                }
            }
        }
    }
    return distinct == 1 || !any_exhausted_pin;
}

bool surviving_or_exhausted_holds_terminals(const Pour& pour, Scratch& work, std::uint32_t clusters,
                                            std::uint32_t cut_cur, std::uint32_t base_tag, std::uint32_t alive) {
    const IslandPicture& picture = pour.picture;
    const auto cells_in_surviving = [&](const std::vector<std::size_t>& target) {
        for (const std::size_t at : target) {
            if (!picture.copper[at] || pour.blocked[at] > 0) continue;
            const std::uint32_t tag = work.holed[at];
            if (tag == cut_cur) continue;
            if (tag < base_tag || !work.comp_exhausted[find_comp_root(work, tag - base_tag)]) return true;
        }
        return false;
    };
    if (alive == 1 && all_pour_terminals_match(pour, cells_in_surviving)) return true;
    for (std::uint32_t c = 0; c < clusters; ++c) {
        if (find_comp_root(work, c) != c || !work.comp_exhausted[c] || work.comp_role[c] == 0) continue;
        const auto cells_in_comp = [&](const std::vector<std::size_t>& target) {
            for (const std::size_t at : target) {
                if (!picture.copper[at] || pour.blocked[at] > 0) continue;
                const std::uint32_t tag = work.holed[at];
                if (tag >= base_tag && find_comp_root(work, tag - base_tag) == c) return true;
            }
            return false;
        };
        if (all_pour_terminals_match(pour, cells_in_comp)) return true;
    }
    return false;
}

}

bool PourGuard::keeps_connectivity(const Pour& pour, const std::vector<std::size_t>& cells, bool already_blocked, bool* local_only) const {
    if (local_only != nullptr) *local_only = false;
    if (cells.empty()) {
        if (local_only != nullptr) *local_only = true;
        return true;
    }
    const IslandPicture& picture = pour.picture;
    const std::size_t total_cells = picture.copper.size();
    const std::array<std::ptrdiff_t, 4> offsets = grid_offsets(picture.columns);
    Scratch& work = scratch_;
    if (work.holed.size() < total_cells) {
        work.holed.assign(total_cells, 0);
        work.hole_stamp = 0;
    }
    const std::uint32_t cut_tag = reserve_hole_stamps(work, 1);
    bool hits_pin = false;
    for (const std::size_t at : cells) {
        work.holed[at] = cut_tag;
        if (pour.pin_role[at] != 0) hits_pin = true;
    }
    if (hits_pin && !pins_keep_open_outside_cut(pour, work, cut_tag, already_blocked)) return false;
    const std::uint32_t rim_tag = reserve_hole_stamps(work, 1);
    work.starts.clear();
    for (const std::size_t at : cells) {
        const std::uint8_t mask = pour.sides[at];
        for (std::size_t side = 0; side < offsets.size(); ++side) {
            if (((mask >> side) & 1u) == 0) continue;
            const std::size_t next = static_cast<std::size_t>(static_cast<std::ptrdiff_t>(at) + offsets[side]);
            if (picture.copper[next] && pour.blocked[next] == 0 && work.holed[next] != cut_tag && work.holed[next] != rim_tag) {
                work.holed[next] = rim_tag;
                work.starts.push_back(static_cast<std::uint32_t>(next));
            }
        }
    }
    if (work.starts.size() < 2) {
        if (local_only != nullptr) *local_only = !hits_pin;
        return true;
    }
    const std::uint32_t max_clusters = static_cast<std::uint32_t>(work.starts.size());
    std::uint32_t cut_cur = cut_tag, rim_cur = rim_tag;
    if (work.hole_stamp > std::numeric_limits<std::uint32_t>::max() / 2 || max_clusters > std::numeric_limits<std::uint32_t>::max() / 2) {
        std::fill(work.holed.begin(), work.holed.end(), 0);
        work.hole_stamp = 0;
        cut_cur = reserve_hole_stamps(work, 1);
        for (const std::size_t at : cells) work.holed[at] = cut_cur;
        rim_cur = reserve_hole_stamps(work, 1);
        for (const std::uint32_t at : work.starts) work.holed[at] = rim_cur;
    }
    const std::uint32_t base_tag = reserve_hole_stamps(work, max_clusters);
    const std::uint32_t clusters = seed_rim_clusters(pour, work, offsets, rim_cur, base_tag);
    if (clusters < 2) {
        if (local_only != nullptr) *local_only = !hits_pin;
        return true;
    }
    std::uint32_t alive = clusters;
    bool any_exhausted_pin = false;
    if (expand_rim_clusters_until_merged(pour, work, offsets, clusters, cut_cur, base_tag, alive, any_exhausted_pin)) return true;
    return surviving_or_exhausted_holds_terminals(pour, work, clusters, cut_cur, base_tag, alive);
}

}
