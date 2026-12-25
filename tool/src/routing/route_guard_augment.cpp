#include "route_guard_internal.hpp"

namespace schgen::route {
using namespace guard_detail;

namespace {

using Pour = GuardDetail::Pour;
using Judge = GuardDetail::Judge;

std::uint32_t global_node(std::size_t at, bool leaving) {
    return static_cast<std::uint32_t>((at << 1) | (leaving ? 1u : 0u));
}

std::size_t seed_global_dinic_bfs(const Judge& judge, const std::vector<std::size_t>& sources, std::uint32_t mark,
                                    std::vector<std::uint32_t>& stamps, std::vector<std::uint32_t>& level,
                                    std::vector<std::uint32_t>& line, std::vector<std::uint8_t>& arc) {
    std::size_t tail = 0;
    for (const std::size_t at : sources) {
        const std::size_t slot = static_cast<std::size_t>(judge.source_of[at]);
        if (judge.emitted[slot] >= judge.source_room[slot]) continue;
        const std::uint32_t root = global_node(at, true);
        stamps[root] = mark;
        level[root] = 0;
        arc[root] = 0;
        line[tail++] = root;
    }
    return tail;
}

std::uint32_t run_global_dinic_bfs(const Pour& pour, const Judge& judge, const std::vector<std::size_t>& sources,
                                   const std::array<std::ptrdiff_t, 4>& offsets, std::uint32_t mark,
                                   std::vector<std::uint32_t>& stamps, std::vector<std::uint32_t>& level,
                                   std::vector<std::uint32_t>& line, std::vector<std::uint8_t>& arc, bool& any_root) {
    const IslandPicture& picture = pour.picture;
    const auto open = [&](std::size_t at) { return picture.copper[at] && pour.blocked[at] == 0; };
    const std::uint32_t max_u32 = std::numeric_limits<std::uint32_t>::max();
    std::size_t head = 0, tail = seed_global_dinic_bfs(judge, sources, mark, stamps, level, line, arc);
    any_root = tail > 0;
    if (!any_root) return max_u32;
    std::uint32_t deepest = max_u32;
    while (head < tail) {
        const std::uint32_t here = line[head++];
        const std::uint32_t cur_lvl = level[here];
        if (cur_lvl >= deepest) break;
        const std::size_t at = static_cast<std::size_t>(here >> 1);
        const std::uint32_t nxt_lvl = cur_lvl + 1;
        const auto push_node = [&](std::uint32_t nxt) {
            if (stamps[nxt] != mark) {
                stamps[nxt] = mark;
                level[nxt] = nxt_lvl;
                arc[nxt] = 0;
                if (nxt_lvl < deepest) line[tail++] = nxt;
            }
        };
        if ((here & 1u) != 0) {
            const std::uint8_t mask = pour.sides[at];
            for (std::size_t side = 0; side < offsets.size(); ++side) {
                if (((mask >> side) & 1u) == 0) continue;
                const std::size_t next = static_cast<std::size_t>(static_cast<std::ptrdiff_t>(at) + offsets[side]);
                if (!open(next) || judge.source_of[next] != none || judge.feeder[next] == static_cast<std::int32_t>(at)) continue;
                const std::int32_t slot = judge.sink_of[next];
                if (slot != none && judge.absorbed[static_cast<std::size_t>(slot)] >= judge.sink_room[static_cast<std::size_t>(slot)]) continue;
                const std::uint32_t nxt = global_node(next, false);
                if (stamps[nxt] != mark) {
                    stamps[nxt] = mark;
                    level[nxt] = nxt_lvl;
                    arc[nxt] = 0;
                    if (slot != none) {
                        if (deepest == max_u32) deepest = nxt_lvl;
                    } else if (nxt_lvl < deepest) {
                        line[tail++] = nxt;
                    }
                }
            }
            if (judge.used[at] && judge.source_of[at] == none) push_node(global_node(at, false));
        } else {
            if (!judge.used[at]) push_node(here | 1u);
            if (judge.feeder[at] != none) push_node(global_node(static_cast<std::size_t>(judge.feeder[at]), true));
        }
    }
    return deepest;
}

void apply_global_dfs_augment(Judge& judge, std::vector<std::uint32_t>& dfs_path, std::vector<std::uint8_t>& arc,
                              std::size_t src_slot, std::size_t end, std::int32_t sink_slot) {
    for (std::size_t i = 1; i < dfs_path.size(); ++i) {
        const std::uint32_t before = dfs_path[i - 1], step = dfs_path[i];
        const std::size_t sa = static_cast<std::size_t>(step >> 1), ba = static_cast<std::size_t>(before >> 1);
        const bool s_odd = (step & 1u) != 0, b_odd = (before & 1u) != 0;
        judge.wrote.push_back(sa);
        judge.wrote.push_back(ba);
        bool keep_arc = false;
        if (!s_odd && b_odd && sa != ba) {
            if (judge.sink_of[sa] == none) judge.feeder[sa] = static_cast<std::int32_t>(ba);
            else keep_arc = true;
        } else if (s_odd && !b_odd && sa == ba) {
            judge.used[sa] = 1;
        } else if (!s_odd && b_odd && sa == ba) {
            judge.used[sa] = 0;
        } else if (s_odd && !b_odd && sa != ba) {
            if (judge.feeder[ba] == static_cast<std::int32_t>(sa)) judge.feeder[ba] = none;
        }
        if (!keep_arc) ++arc[before];
    }
    const std::size_t last = static_cast<std::size_t>(dfs_path[dfs_path.size() - 2] >> 1);
    judge.wrote.push_back(last);
    judge.wrote.push_back(end);
    if (judge.source_of[last] != none) judge.direct.emplace_back(last, end);
    else judge.outlet[last] = static_cast<std::int32_t>(end);
    ++judge.emitted[src_slot];
    ++judge.absorbed[static_cast<std::size_t>(sink_slot)];
    ++judge.flow;
}

bool step_global_dfs_odd(const Pour& pour, Judge& judge, const std::array<std::ptrdiff_t, 4>& offsets,
                         std::uint32_t mark, std::uint32_t deepest, std::size_t src_slot, std::uint32_t cur,
                         const std::vector<std::uint32_t>& stamps, const std::vector<std::uint32_t>& level,
                         std::vector<std::uint32_t>& dfs_path, std::vector<std::uint8_t>& arc, bool& augmented) {
    const IslandPicture& picture = pour.picture;
    const std::size_t at = static_cast<std::size_t>(cur >> 1);
    const std::uint32_t nxt_lvl = level[cur] + 1;
    const std::uint8_t mask = pour.sides[at];
    while (arc[cur] < dir_none) {
        const std::uint8_t side = arc[cur];
        if (((mask >> side) & 1u) != 0) {
            const std::size_t next = static_cast<std::size_t>(static_cast<std::ptrdiff_t>(at) + offsets[side]);
            if (picture.copper[next] && pour.blocked[next] == 0 && judge.source_of[next] == none && judge.feeder[next] != static_cast<std::int32_t>(at)) {
                const std::int32_t slot = judge.sink_of[next];
                if (slot == none || judge.absorbed[static_cast<std::size_t>(slot)] < judge.sink_room[static_cast<std::size_t>(slot)]) {
                    const std::uint32_t nxt = global_node(next, false);
                    if (stamps[nxt] == mark && level[nxt] == nxt_lvl) {
                        if (slot != none) {
                            dfs_path.push_back(nxt);
                            apply_global_dfs_augment(judge, dfs_path, arc, src_slot, next, slot);
                            augmented = true;
                            return true;
                        }
                        if (nxt_lvl < deepest) {
                            dfs_path.push_back(nxt);
                            return true;
                        }
                    }
                }
            }
        }
        ++arc[cur];
    }
    if (arc[cur] == dir_none) {
        if (judge.used[at] && judge.source_of[at] == none) {
            const std::uint32_t nxt = global_node(at, false);
            if (stamps[nxt] == mark && level[nxt] == nxt_lvl && nxt_lvl < deepest) {
                dfs_path.push_back(nxt);
                return true;
            }
        }
        ++arc[cur];
    }
    return false;
}

bool advance_global_dfs_from(const Pour& pour, Judge& judge, const std::array<std::ptrdiff_t, 4>& offsets,
                             std::uint32_t mark, std::uint32_t deepest, std::size_t src_at, std::size_t src_slot,
                             const std::vector<std::uint32_t>& stamps, const std::vector<std::uint32_t>& level,
                             std::vector<std::uint32_t>& dfs_path, std::vector<std::uint8_t>& arc) {
    dfs_path.clear();
    dfs_path.push_back(global_node(src_at, true));
    while (!dfs_path.empty()) {
        const std::uint32_t cur = dfs_path.back();
        const std::size_t at = static_cast<std::size_t>(cur >> 1);
        const std::uint32_t nxt_lvl = level[cur] + 1;
        bool pushed = false;
        if ((cur & 1u) != 0) {
            bool augmented = false;
            pushed = step_global_dfs_odd(pour, judge, offsets, mark, deepest, src_slot, cur, stamps, level, dfs_path, arc, augmented);
            if (augmented) return true;
        } else {
            if (arc[cur] == 0) {
                if (!judge.used[at] && stamps[cur | 1u] == mark && level[cur | 1u] == nxt_lvl && nxt_lvl < deepest) {
                    dfs_path.push_back(cur | 1u);
                    pushed = true;
                }
                if (!pushed) ++arc[cur];
            }
            if (!pushed && arc[cur] == 1) {
                if (judge.feeder[at] != none) {
                    const std::uint32_t nxt = global_node(static_cast<std::size_t>(judge.feeder[at]), true);
                    if (stamps[nxt] == mark && level[nxt] == nxt_lvl && nxt_lvl < deepest) {
                        dfs_path.push_back(nxt);
                        pushed = true;
                    }
                }
                if (!pushed) ++arc[cur];
            }
        }
        if (!pushed) {
            dfs_path.pop_back();
            if (!dfs_path.empty()) ++arc[dfs_path.back()];
        }
    }
    return false;
}

}

void PourGuard::cut(const Pour& pour, Judge& judge) const {
    const IslandPicture& picture = pour.picture;
    const std::size_t count = picture.copper.size();
    const auto open = [&](std::size_t at) { return picture.copper[at] && pour.blocked[at] == 0; };
    std::vector<std::int32_t> next(count, none);
    for (std::size_t at = 0; at < count; ++at)
        if (judge.used[at] && judge.feeder[at] != none && judge.used[static_cast<std::size_t>(judge.feeder[at])]) next[static_cast<std::size_t>(judge.feeder[at])] = static_cast<std::int32_t>(at);
    std::vector<char> keep(count, 0);
    std::fill(judge.emitted.begin(), judge.emitted.end(), 0);
    std::fill(judge.absorbed.begin(), judge.absorbed.end(), 0);
    std::size_t flow = 0;
    for (std::size_t start = 0; start < count; ++start) {
        if (!judge.used[start] || judge.feeder[start] == none || judge.used[static_cast<std::size_t>(judge.feeder[start])]) continue;
        const std::size_t source = static_cast<std::size_t>(judge.feeder[start]);
        bool whole = judge.source_of[source] != none && open(source);
        std::size_t last = start;
        for (std::int32_t at = static_cast<std::int32_t>(start); at != none; at = next[static_cast<std::size_t>(at)]) {
            const std::size_t cell = static_cast<std::size_t>(at);
            whole = whole && open(cell) && judge.source_of[cell] == none && judge.sink_of[cell] == none;
            last = cell;
        }
        const std::int32_t outlet = judge.outlet[last];
        whole = whole && outlet != none && judge.sink_of[static_cast<std::size_t>(outlet)] != none && open(static_cast<std::size_t>(outlet));
        if (!whole) continue;
        const std::size_t src_slot = static_cast<std::size_t>(judge.source_of[source]), snk_slot = static_cast<std::size_t>(judge.sink_of[static_cast<std::size_t>(outlet)]);
        if (judge.emitted[src_slot] >= judge.source_room[src_slot] || judge.absorbed[snk_slot] >= judge.sink_room[snk_slot]) continue;
        for (std::int32_t at = static_cast<std::int32_t>(start); at != none; at = next[static_cast<std::size_t>(at)]) keep[static_cast<std::size_t>(at)] = 1;
        ++judge.emitted[src_slot];
        ++judge.absorbed[snk_slot];
        ++flow;
    }
    for (std::size_t at = 0; at < count; ++at)
        if (!keep[at]) {
            if (judge.used[at] || judge.feeder[at] != none || judge.outlet[at] != none) judge.wrote.push_back(at);
            judge.used[at] = 0;
            judge.feeder[at] = none;
            judge.outlet[at] = none;
        }
    judge.direct.erase(std::remove_if(judge.direct.begin(), judge.direct.end(),
                                      [&](const std::pair<std::size_t, std::size_t>& unit) {
                                          const bool gone = !open(unit.first) || !open(unit.second) || judge.source_of[unit.first] == none || judge.sink_of[unit.second] == none ||
                                                            judge.emitted[static_cast<std::size_t>(judge.source_of[unit.first])] >= judge.source_room[static_cast<std::size_t>(judge.source_of[unit.first])] ||
                                                            judge.absorbed[static_cast<std::size_t>(judge.sink_of[unit.second])] >= judge.sink_room[static_cast<std::size_t>(judge.sink_of[unit.second])];
                                          if (gone) {
                                              judge.wrote.insert(judge.wrote.end(), {unit.first, unit.second});
                                              return true;
                                          }
                                          ++judge.emitted[static_cast<std::size_t>(judge.source_of[unit.first])];
                                          ++judge.absorbed[static_cast<std::size_t>(judge.sink_of[unit.second])];
                                          ++flow;
                                          return false;
                                      }),
                       judge.direct.end());
    judge.flow = flow;
}

void PourGuard::label(Judge& judge) const {
    const std::size_t count = judge.used.size();
    std::vector<std::int32_t>& next = judge.after;
    next.assign(count, none);
    judge.path.assign(count, none);
    for (std::size_t at = 0; at < count; ++at)
        if (judge.used[at] && judge.feeder[at] != none && judge.used[static_cast<std::size_t>(judge.feeder[at])]) next[static_cast<std::size_t>(judge.feeder[at])] = static_cast<std::int32_t>(at);
    std::int32_t serial = 0;
    for (std::size_t start = 0; start < count; ++start) {
        if (!judge.used[start] || judge.feeder[start] == none || judge.used[static_cast<std::size_t>(judge.feeder[start])]) continue;
        for (std::int32_t at = static_cast<std::int32_t>(start); at != none; at = next[static_cast<std::size_t>(at)]) judge.path[static_cast<std::size_t>(at)] = serial;
        ++serial;
    }
    for (std::size_t at = 0; at < count; ++at)
        if (judge.used[at] && judge.path[at] == none) {
            judge.wrote.push_back(at);
            judge.used[at] = 0;
            judge.feeder[at] = none;
            judge.outlet[at] = none;
            next[at] = none;
        }
}

void PourGuard::augment(const Pour& pour, Judge& judge, std::size_t goal) const {
    judge.s_reachable.clear();
    const IslandPicture& picture = pour.picture;
    const std::size_t count = picture.copper.size();
    std::vector<std::size_t> sources;
    bool sinking = false;
    for (std::size_t at = 0; at < count; ++at) {
        const bool is_open = picture.copper[at] && pour.blocked[at] == 0;
        if (judge.source_of[at] != none && is_open) sources.push_back(at);
        sinking = sinking || (judge.sink_of[at] != none && is_open);
    }
    if (sources.empty() || !sinking) {
        judge.maxed = true;
        return;
    }
    const std::size_t node_count = 2 * count;
    if (stamps_.size() < node_count) {
        stamps_.assign(node_count, 0);
        level_.assign(node_count, 0);
        line_.assign(node_count, 0);
        arc_.assign(node_count, 0);
        stamp_ = 0;
    }
    const std::array<std::ptrdiff_t, 4> offsets = grid_offsets(picture.columns);
    const std::uint32_t max_u32 = std::numeric_limits<std::uint32_t>::max();
    while (judge.flow < goal) {
        const std::uint32_t mark = next_epoch(stamps_, stamp_, node_count);
        bool any_root = false;
        const std::uint32_t deepest = run_global_dinic_bfs(pour, judge, sources, offsets, mark, stamps_, level_, line_, arc_, any_root);
        if (!any_root) {
            judge.maxed = true;
            return;
        }
        if (deepest == max_u32) {
            judge.maxed = true;
            judge.neck.clear();
            judge.s_reachable.assign(count, 0);
            for (std::size_t at = 0; at < count; ++at) {
                if (stamps_[global_node(at, false)] == mark || stamps_[global_node(at, true)] == mark) judge.s_reachable[at] = 1;
                if (judge.used[at] && stamps_[global_node(at, false)] == mark && stamps_[global_node(at, true)] != mark) judge.neck.push_back(at);
            }
            return;
        }
        for (const std::size_t src_at : sources) {
            if (judge.flow >= goal) break;
            const std::size_t src_slot = static_cast<std::size_t>(judge.source_of[src_at]);
            const std::uint32_t root = global_node(src_at, true);
            if (stamps_[root] != mark) continue;
            while (judge.flow < goal && judge.emitted[src_slot] < judge.source_room[src_slot] && arc_[root] <= dir_none) {
                if (!advance_global_dfs_from(pour, judge, offsets, mark, deepest, src_at, src_slot, stamps_, level_, dfs_path_, arc_)) break;
            }
        }
    }
}

}
