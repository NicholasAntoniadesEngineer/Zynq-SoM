#include "route_run_core_internal.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <set>

namespace schgen::route::run_detail {

namespace {

constexpr NamedConstant keep_witness_reach{"keep_witness_reach", 8000000, "nm", "policy",
    "radius around a monitored pin within which its Keeper escape witness path is retained so return vias or tracks sealing a deep connector tunnel mouth trigger rollback"};
[[maybe_unused]] constexpr std::array route_run_core_keeper_local_registry{keep_witness_reach};

bool pick_keeper_anchors(const Board& board, const Job& job, std::size_t& root_term, std::size_t& far_term) {
    if (job.plane || job.terminals.size() < 3) return false;
    std::vector<std::size_t> free_terms;
    for (std::size_t t = 0; t < job.terminals.size(); ++t) {
        const auto& items = job.terminals[t].items;
        const bool is_tapped = std::any_of(items.begin(), items.end(), [&](std::size_t id) {
            return board.taps.count(board.fixed[id].owner) != 0;
        });
        if (!is_tapped) free_terms.push_back(t);
    }
    if (free_terms.size() < 3) return false;
    double cx = 0.0, cy = 0.0;
    for (const std::size_t t : free_terms) {
        cx += static_cast<double>(job.terminals[t].centre.x);
        cy += static_cast<double>(job.terminals[t].centre.y);
    }
    cx /= static_cast<double>(free_terms.size());
    cy /= static_cast<double>(free_terms.size());
    root_term = free_terms.front();
    double best_root = -1.0;
    for (const std::size_t t : free_terms) {
        const double d = std::hypot(static_cast<double>(job.terminals[t].centre.x) - cx,
                                    static_cast<double>(job.terminals[t].centre.y) - cy);
        if (d > best_root) {
            best_root = d;
            root_term = t;
        }
    }
    far_term = free_terms.front() == root_term ? free_terms[1] : free_terms.front();
    double best_far = -1.0;
    for (const std::size_t t : free_terms) {
        if (t == root_term) continue;
        const double d = length_of(job.terminals[t].centre, job.terminals[root_term].centre);
        if (d > best_far) {
            best_far = d;
            far_term = t;
        }
    }
    return true;
}

std::vector<std::size_t> keeper_active_goals(const World& world, const State& state, const Keep& keep, bool drop) {
    std::vector<std::size_t> active_goals = keep.goals;
    for (std::size_t t = 0; t < state.job.terminals.size(); ++t) {
        if (t == keep.terminal) continue;
        const bool is_done_drop = drop && t < state.done.size() && state.done[t] != 0;
        const bool in_goals = is_done_drop ||
                              std::any_of(state.job.terminals[t].items.begin(), state.job.terminals[t].items.end(),
                                          [&](std::size_t pid) {
                                              return std::find(keep.goals.begin(), keep.goals.end(), pid) != keep.goals.end();
                                          });
        if (!in_goals) continue;
        if (is_done_drop) {
            active_goals.insert(active_goals.end(), state.job.terminals[t].items.begin(), state.job.terminals[t].items.end());
            if (t < state.drops.size())
                for (const std::size_t did : state.drops[t])
                    if (world.present(did)) active_goals.push_back(did);
        }
        if (t < state.stubs.size())
            for (const std::size_t sid : state.stubs[t])
                if (sid < world.size() && world.present(sid)) active_goals.push_back(sid);
    }
    return active_goals;
}

std::size_t keeper_budget_ceiling(const World& world, const State& state, const Keep& keep,
                                  const std::vector<std::size_t>& items, const std::vector<std::size_t>& active_goals,
                                  std::size_t base_budget, bool wide) {
    double nearest = std::numeric_limits<double>::max();
    for (const std::size_t goal : active_goals)
        for (const std::size_t id : items)
            nearest = std::min(nearest, length_of(centre_of(world.item(id)), centre_of(world.item(goal))));
    const std::size_t most =
        active_goals.empty() || !keep.sense.empty() || state.job.plane
            ? base_budget
            : std::max(static_cast<std::size_t>(constants::budget_floor.value),
                       static_cast<std::size_t>(static_cast<double>(base_budget) * nearest / constants::budget_span.value));
    return wide ? std::max(most, base_budget) : most;
}

}

Keeper::Keeper(const World& world, const std::vector<State>& states, const SearchSetup& setup)
    : states_(states), search_(setup) {
    const Board& board = world.board();
    search_.narrowest = true;
    search_.lanes.clear();
    search_.guide = nullptr;
    search_.tolls = nullptr;
    search_.shun.clear();
    search_.crosstalk = false;
    search_.need_blockers = false;
    for (std::size_t index = 0; index < states.size(); ++index) {
        const Job& job = states[index].job;
        if (states[index].coupled) continue;
        std::size_t root_term = 0, far_term = 0;
        const bool use_anchors = pick_keeper_anchors(board, job, root_term, far_term);
        for (std::size_t terminal = 0; terminal < job.terminals.size(); ++terminal) {
            if (!states[index].held.empty() && states[index].held[terminal]) continue;
            const std::vector<std::size_t>& items = job.terminals[terminal].items;
            Keep keep{index, terminal, {}, {}, board.fixed[items.front()].shape.bound(), false, {}, {}};
            std::string tapped;
            for (const std::size_t id : items) {
                keep.box = layout::united(keep.box, board.fixed[id].shape.bound());
                const auto tap = board.taps.find(board.fixed[id].owner);
                if (tap == board.taps.end()) continue;
                tapped = tap->second;
                keep.sense = board.fixed[id].owner;
            }
            if (tapped.empty() && use_anchors) {
                const std::size_t target_term = terminal == root_term ? far_term : root_term;
                keep.goals = job.terminals[target_term].items;
            } else if (tapped.empty() && job.plane) {
                for (const std::size_t planted_id : job.planted)
                    if (std::find(items.begin(), items.end(), planted_id) == items.end())
                        keep.goals.push_back(planted_id);
            } else {
                for (std::size_t other = 0; other < board.fixed.size(); ++other) {
                    const Item& item = board.fixed[other];
                    if (item.kind != ItemKind::pad || item.net != job.net || std::find(items.begin(), items.end(), other) != items.end())
                        continue;
                    if (tapped.empty() || item.owner == tapped) keep.goals.push_back(other);
                }
            }
            if (keep.goals.empty() && !job.plane) continue;
            keeps_.push_back(std::move(keep));
        }
    }
}

std::vector<std::size_t> Keeper::lay(World& world, const std::function<std::vector<std::size_t>()>& laying) {
    std::vector<std::size_t> holds, added;
    for (;;) {
        const std::size_t mark = world.mark();
        added = laying();
        if (added.empty()) break;
        const std::vector<std::size_t> shut = shut_by(world, added);
        if (shut.empty()) break;
        const Board& board = world.board();
        std::set<std::string> against;
        for (const std::size_t id : added)
            against.insert(world.item(id).net == no_net ? std::string("no net") : board.nets[static_cast<std::size_t>(world.item(id).net)].name);
        world.rollback(mark);
        added.clear();
        for (const std::size_t index : shut) {
            Keep& keep = keeps_[index];
            const SearchResult was = way_of(world, keep, true);
            keep.witness.clear();
            if (!was.path || was.path->items.empty()) continue;
            keep.witness = near_of(keep, was.path->items);
            if (!keep.witness.empty()) keep.reach = bound_of(keep.witness);
            for (const Item& item : was.path->items) holds.push_back(world.add(item));
            ++held;
            const State& state = states_[keep.state];
            std::string note = board.fixed[state.job.terminals[keep.terminal].items.front()].owner + " on " +
                               board.nets[static_cast<std::size_t>(state.job.net)].name + ", against copper of";
            for (const std::string& name : against) note += " " + name;
            notes.push_back(note);
        }
    }
    for (const std::size_t id : holds) world.remove(id);
    return added;
}

void Keeper::invalidate(std::size_t state, std::size_t terminal) {
    for (Keep& keep : keeps_)
        if (keep.state == state && keep.terminal == terminal) {
            keep.probed = false;
            keep.witness.clear();
        }
}

bool Keeper::live(const Keep& keep) const {
    const State& state = states_[keep.state];
    if (state.coupled) return false;
    return !state.job.plane || state.done.empty() || state.done[keep.terminal] == 0;
}

std::vector<Item> Keeper::near_of(const Keep& keep, const std::vector<Item>& path) {
    const Box close = layout::grown(keep.box, static_cast<Nm>(keep_witness_reach.value));
    std::vector<Item> kept;
    for (const Item& item : path)
        if (layout::overlaps(item.shape.bound(), close)) kept.push_back(item);
    return kept;
}

SearchResult Keeper::way_of(const World& world, const Keep& keep, bool wide) {
    const State& state = states_[keep.state];
    std::vector<std::size_t> items = state.job.terminals[keep.terminal].items;
    if (keep.terminal < state.stubs.size())
        items.insert(items.end(), state.stubs[keep.terminal].begin(), state.stubs[keep.terminal].end());
    SearchSetup search = search_;
    if (!keep.sense.empty()) {
        search.off_plane = true;
        search.sense = keep.sense;
    }
    const bool drop = state.job.plane && keep.sense.empty();
    const std::vector<std::size_t> active_goals = keeper_active_goals(world, state, keep, drop);
    const std::size_t ceiling = keeper_budget_ceiling(world, state, keep, items, active_goals, search_.budget, wide);
    if (!drop) {
        if (active_goals.empty()) return {};
        search.budget = ceiling;
        SearchResult found = find_path(world, search, state.job.net, items, active_goals);
        opened += found.opened;
        return found;
    }
    const std::size_t probe = std::min(static_cast<std::size_t>(constants::probe_budget.value), ceiling);
    const std::size_t drop_probe = std::max(probe, static_cast<std::size_t>(constants::budget_floor.value));
    SearchSetup drop_search = search;
    drop_search.budget = drop_probe;
    SearchResult dropped = find_plane_drop(world, drop_search, state.job.net, items);
    opened += dropped.opened;
    if (dropped.path) return dropped;
    bool drop_exhausted = dropped.exhausted;
    SearchResult found;
    if (!active_goals.empty()) {
        search.budget = probe;
        found = find_path(world, search, state.job.net, items, active_goals);
        opened += found.opened;
        if (found.path) return found;
    }
    if ((!found.exhausted && !drop_exhausted) || probe == ceiling) {
        found.exhausted = found.exhausted || drop_exhausted;
        return found;
    }
    if (drop_exhausted && ceiling > drop_probe) {
        drop_search.budget = ceiling;
        SearchResult full_drop = find_plane_drop(world, drop_search, state.job.net, items);
        opened += full_drop.opened;
        if (full_drop.path) return full_drop;
        drop_exhausted = full_drop.exhausted;
    }
    if (!active_goals.empty() && found.exhausted) {
        search.budget = ceiling;
        found = find_path(world, search, state.job.net, items, active_goals);
        opened += found.opened;
        if (found.path) return found;
    }
    found.exhausted = found.exhausted || drop_exhausted;
    return found;
}

std::vector<std::size_t> Keeper::shut_by(const World& world, const std::vector<std::size_t>& added) {
    std::set<int> nets;
    std::vector<Item> laid;
    for (const std::size_t id : added) {
        nets.insert(world.item(id).net);
        laid.push_back(world.item(id));
    }
    const Box around = layout::grown(bound_of(laid), static_cast<Nm>(constants::keep_reach.value));
    const auto beside = [&](Box box) {
        return std::any_of(laid.begin(), laid.end(), [&](const Item& item) {
            return layout::overlaps(layout::grown(item.shape.bound(), static_cast<Nm>(constants::keep_reach.value)), box);
        });
    };
    std::vector<std::size_t> shut;
    for (std::size_t index = 0; index < keeps_.size(); ++index) {
        Keep& keep = keeps_[index];
        if (nets.count(states_[keep.state].job.net) != 0 || !live(keep)) continue;
        if (keep.probed) {
            if (keep.witness.empty() || !layout::overlaps(keep.reach, around)) continue;
            if (std::none_of(keep.witness.begin(), keep.witness.end(), [&](const Item& item) {
                    return world.conflict(item).has_value() || (item.kind == ItemKind::via && !world.pierces_safely(item));
                }))
                continue;
        } else if (!layout::overlaps(keep.box, around) || !beside(keep.box)) {
            continue;
        }
        keep.probed = true;
        const SearchResult now = way_of(world, keep);
        if (now.path) {
            keep.witness = near_of(keep, now.path->items);
            if (!keep.witness.empty()) keep.reach = bound_of(keep.witness);
            continue;
        }
        if (now.exhausted) {
            keep.witness.clear();
            ++keep.exhausted_probes;
            if (keep.exhausted_probes < 2) keep.probed = false;
            continue;
        }
        shut.push_back(index);
    }
    return shut;
}

}
