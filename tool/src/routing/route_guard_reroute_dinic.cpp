#include "route_guard_internal.hpp"

namespace schgen::route {
using namespace guard_detail;

namespace {

using Pour = GuardDetail::Pour;
using Judge = GuardDetail::Judge;
using Scratch = GuardDetail::Scratch;

std::uint32_t seed_local_dinic_bfs(std::uint32_t epoch, const std::vector<std::size_t>& free_source, Scratch& work) {
    std::uint32_t tail = 0;
    for (const auto& [start_u, src_slot] : work.loc_starts) {
        const bool active = src_slot < 0 ? ((work.loc_state[start_u] & cell_lim_start) != 0) : (free_source[static_cast<std::size_t>(src_slot)] > 0);
        if (!active) continue;
        const std::uint32_t root = (start_u << 1) | 1u;
        if (work.loc_level_stamp[root] != epoch) {
            work.loc_level_stamp[root] = epoch;
            work.loc_level[root] = 0;
            work.loc_arc[root] = 0;
            work.loc_queue[tail++] = root;
        }
    }
    return tail;
}

std::uint32_t run_local_dinic_bfs(const LocalGridBox& box, std::uint32_t epoch, const std::vector<std::size_t>& free_source,
                                  const std::vector<std::size_t>& free_sink, Scratch& work) {
    const std::ptrdiff_t span_diff = static_cast<std::ptrdiff_t>(box.span);
    const std::array<std::ptrdiff_t, 4> loc_off{1, span_diff, -1, -span_diff};
    const std::uint32_t max_u32 = std::numeric_limits<std::uint32_t>::max();
    std::uint32_t head = 0, tail = seed_local_dinic_bfs(epoch, free_source, work);
    if (tail == 0) return max_u32;
    std::uint32_t deepest = max_u32;
    while (head < tail) {
        const std::uint32_t here = work.loc_queue[head++];
        const std::uint32_t cur_lvl = work.loc_level[here];
        if (cur_lvl >= deepest) break;
        const std::uint32_t at = here >> 1;
        const std::uint8_t st = work.loc_state[at];
        const std::uint32_t nxt_lvl = cur_lvl + 1;
        const auto push_lvl = [&](std::uint32_t nxt) {
            if (work.loc_level_stamp[nxt] != epoch) {
                work.loc_level_stamp[nxt] = epoch;
                work.loc_level[nxt] = nxt_lvl;
                work.loc_arc[nxt] = 0;
                if (nxt_lvl < deepest) work.loc_queue[tail++] = nxt;
            }
        };
        if ((here & 1u) != 0) {
            for (std::uint8_t side = 0; side < dir_none; ++side) {
                const std::uint32_t next = static_cast<std::uint32_t>(static_cast<std::ptrdiff_t>(at) + loc_off[side]);
                const std::uint8_t nst = work.loc_state[next];
                if ((nst & cell_open) == 0 || (nst & dir_mask) == (side ^ 2u)) continue;
                const bool is_sink = (nst & cell_sink) != 0;
                if (is_sink && free_sink[static_cast<std::size_t>(work.loc_sink_slot[next])] == 0) continue;
                const std::uint32_t nxt = next << 1;
                if (work.loc_level_stamp[nxt] != epoch) {
                    work.loc_level_stamp[nxt] = epoch;
                    work.loc_level[nxt] = nxt_lvl;
                    work.loc_arc[nxt] = 0;
                    if (is_sink || (nst & cell_lim_end) != 0) {
                        if (deepest == max_u32) deepest = nxt_lvl;
                    } else if (nxt_lvl < deepest) {
                        work.loc_queue[tail++] = nxt;
                    }
                }
            }
            if ((st & cell_used) != 0 && (st & (cell_lim_start | cell_lim_end)) == 0) push_lvl(at << 1);
        } else {
            if ((st & cell_used) == 0) push_lvl(here | 1u);
            const std::uint8_t fdir = st & dir_mask;
            if (fdir != dir_none) push_lvl((static_cast<std::uint32_t>(static_cast<std::ptrdiff_t>(at) + loc_off[fdir]) << 1) | 1u);
        }
    }
    return deepest;
}

void collect_local_cut_cells(const Pour& pour, const Judge& judge, const LocalGridBox& box, std::uint32_t hole_tag,
                             std::uint32_t epoch, const Scratch& work, std::vector<std::size_t>& cut_out) {
    cut_out.clear();
    const IslandPicture& picture = pour.picture;
    const Nm columns = picture.columns;
    for (Nm gr = box.lr; gr <= box.hr; ++gr) {
        std::uint32_t u = static_cast<std::uint32_t>(static_cast<std::size_t>(gr - box.lr + 1) * box.span + 1);
        const std::size_t row_base = static_cast<std::size_t>(gr * columns);
        for (Nm gc = box.lc; gc <= box.hc; ++gc, ++u) {
            const std::size_t g = row_base + static_cast<std::size_t>(gc);
            if (!picture.copper[g] || pour.blocked[g] > 0 || work.holed[g] == hole_tag) continue;
            bool on_cut = (work.loc_state[u] & cell_used) != 0 &&
                          work.loc_level_stamp[u << 1] == epoch &&
                          work.loc_level_stamp[(u << 1) | 1u] != epoch;
            if (!on_cut && work.loc_level_stamp[(u << 1) | 1u] == epoch) {
                const auto crosses_nb = [&](std::uint32_t nb, std::size_t g_nb) -> bool {
                    return picture.copper[g_nb] && pour.blocked[g_nb] == 0 && work.holed[g_nb] != hole_tag &&
                           judge.source_of[g_nb] == none && work.loc_level_stamp[nb << 1] != epoch;
                };
                if ((gc + 1 <= box.hc && crosses_nb(u + 1, g + 1)) ||
                    (gr + 1 <= box.hr && crosses_nb(u + static_cast<std::uint32_t>(box.span), g + static_cast<std::size_t>(columns))) ||
                    (gc > box.lc && crosses_nb(u - 1, g - 1)) ||
                    (gr > box.lr && crosses_nb(u - static_cast<std::uint32_t>(box.span), g - static_cast<std::size_t>(columns)))) {
                    on_cut = true;
                }
            }
            if (on_cut) cut_out.push_back(g);
        }
    }
}

void apply_local_dfs_augment(Scratch& work, std::ptrdiff_t span_diff, std::uint32_t start_u, std::int32_t src_slot,
                             std::uint32_t next, std::vector<std::size_t>& free_source, std::vector<std::size_t>& free_sink) {
    for (std::size_t i = 1; i < work.loc_dfs_path.size(); ++i) {
        const std::uint32_t before = work.loc_dfs_path[i - 1], step = work.loc_dfs_path[i];
        const std::uint32_t sa = step >> 1, ba = before >> 1;
        const bool s_odd = (step & 1u) != 0, b_odd = (before & 1u) != 0;
        bool keep_arc = false;
        if (!s_odd && b_odd && sa != ba) {
            if ((work.loc_state[sa] & cell_sink) == 0) {
                const std::uint8_t fd = dir_from_delta(static_cast<std::ptrdiff_t>(ba) - static_cast<std::ptrdiff_t>(sa), span_diff);
                work.loc_state[sa] = static_cast<std::uint8_t>((work.loc_state[sa] & ~dir_mask) | fd);
            } else {
                keep_arc = true;
            }
        } else if (s_odd && !b_odd && sa == ba) {
            work.loc_state[sa] = static_cast<std::uint8_t>(work.loc_state[sa] | cell_used);
        } else if (!s_odd && b_odd && sa == ba) {
            work.loc_state[sa] = static_cast<std::uint8_t>(work.loc_state[sa] & ~cell_used);
        } else if (s_odd && !b_odd && sa != ba) {
            const std::uint8_t fd = dir_from_delta(static_cast<std::ptrdiff_t>(sa) - static_cast<std::ptrdiff_t>(ba), span_diff);
            if ((work.loc_state[ba] & dir_mask) == fd) work.loc_state[ba] = static_cast<std::uint8_t>((work.loc_state[ba] & ~dir_mask) | dir_none);
        }
        if (!keep_arc) ++work.loc_arc[before];
    }
    if (src_slot < 0) work.loc_state[start_u] = static_cast<std::uint8_t>(work.loc_state[start_u] & ~cell_lim_start);
    else --free_source[static_cast<std::size_t>(src_slot)];
    if ((work.loc_state[next] & cell_lim_end) != 0) work.loc_state[next] = static_cast<std::uint8_t>(work.loc_state[next] & ~cell_lim_end);
    else --free_sink[static_cast<std::size_t>(work.loc_sink_slot[next])];
}

bool step_local_dfs_odd(Scratch& work, std::ptrdiff_t span_diff, const std::array<std::ptrdiff_t, 4>& loc_off,
                        std::uint32_t epoch, std::uint32_t deepest, std::uint32_t start_u, std::int32_t src_slot,
                        std::uint32_t cur, std::vector<std::size_t>& free_source, std::vector<std::size_t>& free_sink, bool& augmented) {
    const std::uint32_t at = cur >> 1, nxt_lvl = work.loc_level[cur] + 1;
    const std::uint8_t st = work.loc_state[at];
    while (work.loc_arc[cur] < dir_none) {
        const std::uint8_t side = work.loc_arc[cur];
        const std::uint32_t next = static_cast<std::uint32_t>(static_cast<std::ptrdiff_t>(at) + loc_off[side]);
        const std::uint8_t nst = work.loc_state[next];
        if ((nst & cell_open) != 0 && (nst & dir_mask) != (side ^ 2u)) {
            const bool is_sink = (nst & cell_sink) != 0;
            if (!is_sink || free_sink[static_cast<std::size_t>(work.loc_sink_slot[next])] > 0) {
                const std::uint32_t nxt = next << 1;
                if (work.loc_level_stamp[nxt] == epoch && work.loc_level[nxt] == nxt_lvl) {
                    if (is_sink || (nst & cell_lim_end) != 0) {
                        work.loc_dfs_path.push_back(nxt);
                        apply_local_dfs_augment(work, span_diff, start_u, src_slot, next, free_source, free_sink);
                        augmented = true;
                        return true;
                    }
                    if (nxt_lvl < deepest) {
                        work.loc_dfs_path.push_back(nxt);
                        return true;
                    }
                }
            }
        }
        ++work.loc_arc[cur];
    }
    if (work.loc_arc[cur] == dir_none) {
        if ((st & cell_used) != 0 && (st & (cell_lim_start | cell_lim_end)) == 0) {
            const std::uint32_t nxt = at << 1;
            if (work.loc_level_stamp[nxt] == epoch && work.loc_level[nxt] == nxt_lvl && nxt_lvl < deepest) {
                work.loc_dfs_path.push_back(nxt);
                return true;
            }
        }
        ++work.loc_arc[cur];
    }
    return false;
}

bool advance_local_dfs_from(Scratch& work, std::ptrdiff_t span_diff, const std::array<std::ptrdiff_t, 4>& loc_off,
                            std::uint32_t epoch, std::uint32_t deepest, std::uint32_t start_u, std::int32_t src_slot,
                            std::vector<std::size_t>& free_source, std::vector<std::size_t>& free_sink) {
    work.loc_dfs_path.clear();
    work.loc_dfs_path.push_back((start_u << 1) | 1u);
    while (!work.loc_dfs_path.empty()) {
        const std::uint32_t cur = work.loc_dfs_path.back();
        const std::uint32_t at = cur >> 1;
        const std::uint8_t st = work.loc_state[at];
        const std::uint32_t nxt_lvl = work.loc_level[cur] + 1;
        bool pushed = false;
        if ((cur & 1u) != 0) {
            bool augmented = false;
            pushed = step_local_dfs_odd(work, span_diff, loc_off, epoch, deepest, start_u, src_slot, cur, free_source, free_sink, augmented);
            if (augmented) return true;
        } else {
            if (work.loc_arc[cur] == 0) {
                if ((st & cell_used) == 0 && work.loc_level_stamp[cur | 1u] == epoch && work.loc_level[cur | 1u] == nxt_lvl && nxt_lvl < deepest) {
                    work.loc_dfs_path.push_back(cur | 1u);
                    pushed = true;
                }
                if (!pushed) ++work.loc_arc[cur];
            }
            if (!pushed && work.loc_arc[cur] == 1) {
                const std::uint8_t fdir = st & dir_mask;
                if (fdir != dir_none) {
                    const std::uint32_t nxt = (static_cast<std::uint32_t>(static_cast<std::ptrdiff_t>(at) + loc_off[fdir]) << 1) | 1u;
                    if (work.loc_level_stamp[nxt] == epoch && work.loc_level[nxt] == nxt_lvl && nxt_lvl < deepest) {
                        work.loc_dfs_path.push_back(nxt);
                        pushed = true;
                    }
                }
                if (!pushed) ++work.loc_arc[cur];
            }
        }
        if (!pushed) {
            work.loc_dfs_path.pop_back();
            if (!work.loc_dfs_path.empty()) ++work.loc_arc[work.loc_dfs_path.back()];
        }
    }
    return false;
}

}

std::size_t GuardDetail::run_local_dinic_phase(const Pour& pour, const Judge& judge, const LocalGridBox& box, std::uint32_t hole_tag,
                                             std::size_t max_wanted, std::size_t& mended, std::vector<std::size_t>* cut_out, Scratch& work) {
    const std::size_t grid_cells = box.span * (box.tall + 2);
    const std::size_t loc_nodes = 2 * grid_cells;
    if (work.loc_level_stamp.size() < loc_nodes) {
        work.loc_level_stamp.assign(loc_nodes, 0);
        work.loc_epoch = 0;
    }
    if (work.loc_level.size() < loc_nodes) work.loc_level.resize(loc_nodes);
    if (work.loc_queue.size() < loc_nodes) work.loc_queue.resize(loc_nodes);
    if (work.loc_arc.size() < loc_nodes) work.loc_arc.resize(loc_nodes);
    const std::ptrdiff_t span_diff = static_cast<std::ptrdiff_t>(box.span);
    const std::array<std::ptrdiff_t, 4> loc_off{1, span_diff, -1, -span_diff};
    const std::uint32_t max_u32 = std::numeric_limits<std::uint32_t>::max();
    while (mended < max_wanted) {
        const std::uint32_t epoch = next_epoch(work.loc_level_stamp, work.loc_epoch, loc_nodes);
        const std::uint32_t deepest = run_local_dinic_bfs(box, epoch, work.free_source, work.free_sink, work);
        if (deepest == max_u32) {
            if (cut_out != nullptr) collect_local_cut_cells(pour, judge, box, hole_tag, epoch, work, *cut_out);
            break;
        }
        for (const auto& [start_u, src_slot] : work.loc_starts) {
            if (mended >= max_wanted) break;
            const std::uint32_t root = (start_u << 1) | 1u;
            if (work.loc_level_stamp[root] != epoch) continue;
            while (mended < max_wanted && work.loc_arc[root] <= dir_none) {
                const bool active = src_slot < 0 ? ((work.loc_state[start_u] & cell_lim_start) != 0)
                                                 : (work.free_source[static_cast<std::size_t>(src_slot)] > 0);
                if (!active) break;
                if (!advance_local_dfs_from(work, span_diff, loc_off, epoch, deepest, start_u, src_slot, work.free_source, work.free_sink)) break;
                ++mended;
            }
        }
    }
    return mended;
}

}
