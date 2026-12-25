#include "route_run_prep_internal.hpp"

namespace schgen::route::run_detail {
namespace {

std::string collect_resume_sense_tracks(World& world, const State& state, const std::vector<Item>& items,
                                        std::vector<std::size_t>& raw, std::map<std::size_t, std::string>& sensing,
                                        std::vector<std::vector<std::size_t>>& tracks) {
    const Board& board = world.board();
    const std::size_t count = state.job.terminals.size();
    for (const Item& item : items) raw.push_back(world.add(item));
    const std::set<std::size_t> loose(raw.begin(), raw.end());
    for (std::size_t index = 0; index < count; ++index) {
        if (state.taps.empty() || state.taps[index].empty()) continue;
        std::set<std::size_t> pads;
        const std::vector<std::size_t>& from = state.job.terminals[index].items;
        const std::vector<std::size_t> track = reach_of(world, state.job.net, from, loose, pads);
        if (track.empty()) continue;
        bool arrives = false;
        bool apart = true;
        for (const std::size_t pad : pads) {
            const bool tap = std::find(state.taps[index].begin(), state.taps[index].end(), pad) != state.taps[index].end();
            arrives = arrives || tap;
            apart = apart && (tap || std::find(from.begin(), from.end(), pad) != from.end());
        }
        for (const std::size_t id : track)
            for (std::size_t layer = world.item(id).first; layer <= world.item(id).last && world.item(id).kind == ItemKind::via; ++layer)
                apart = apart && !board.rules.layers[layer].meets(state.job.net, world.item(id).shape.core[0], world.item(id).shape.radius);
        if (!arrives || !apart)
            return world.item(from.front()).owner + " is not taken to " + world.item(state.taps[index].front()).owner + " by tracks of its own";
        tracks[index] = track;
        for (const std::size_t id : track) sensing[id] = world.item(from.front()).owner;
    }
    return {};
}

std::string relocate_resumed_items(World& world, const std::vector<Item>& items, const std::vector<std::size_t>& raw,
                                   const std::map<std::size_t, std::string>& sensing,
                                   std::vector<std::size_t>& ids, std::map<std::size_t, std::size_t>& moved) {
    const Board& board = world.board();
    const auto name = [&](int net) { return board.nets[static_cast<std::size_t>(net)].name; };
    for (std::size_t slot = 0; slot < raw.size(); ++slot) {
        Item item = items[slot];
        const auto sense = sensing.find(raw[slot]);
        if (sense != sensing.end()) {
            item.sense = true;
            item.owner = sense->second;
        }
        if (item.kind == ItemKind::track && item.shape.count >= 2 && board.nets[static_cast<std::size_t>(item.net)].bound) {
            const Point from = item.shape.core[0];
            const Point to = item.shape.core[1];
            const std::int64_t steps = std::max<std::int64_t>(1, static_cast<std::int64_t>(length_of(from, to) / constants::split_probe.value) + 1);
            int before = board.ground_under(item.first, from);
            for (std::int64_t step = 1; step <= steps; ++step) {
                const Point at{from.x + (to.x - from.x) * step / steps, from.y + (to.y - from.y) * step / steps};
                const int here = board.ground_under(item.first, at);
                if (before > 0 && here == 0 ? !board.gap_holds(item.first, at, item.net) : before > 0 ? here != before : before < 0 && here < 0)
                    return "a track on " + board.rules.layers[item.first].name + " crosses a split in its reference plane";
                before = here;
            }
        }
        if (item.kind == ItemKind::via && !world.pours_admit(item))
            return "a via at " + std::to_string(layout::to_mm(item.shape.core[0].x)) + "," + std::to_string(layout::to_mm(item.shape.core[0].y)) + " leaves a pour too narrow for its current";
        if (const auto hit = world.conflict(item)) {
            return std::string(kind_name(item.kind)) + " at " + std::to_string(layout::to_mm(centre_of(item).x)) + "," + std::to_string(layout::to_mm(centre_of(item).y)) + " is too near " +
                   (hit->edge ? std::string("the board edge") : std::string(kind_name(world.item(hit->item).kind)) + " " + world.item(hit->item).owner + " of " + (world.item(hit->item).net == no_net ? std::string("no net") : name(world.item(hit->item).net)));
        }
        moved[raw[slot]] = world.add(item);
        ids.push_back(moved[raw[slot]]);
    }
    return {};
}

std::string check_plane_resume(const World& world, State& state, const std::vector<std::vector<std::size_t>>& reached,
                               const std::vector<std::set<std::size_t>>& touched) {
    const Board& board = world.board();
    const std::size_t count = state.job.terminals.size();
    const std::size_t total_stated = total_stated_pads_on_net(board, state.job.net);
    for (std::size_t index = 0; index < count; ++index) {
        if (reached[index].empty() || state.done[index]) continue;
        std::size_t holes = 0;
        for (const std::size_t id : reached[index])
            holes += world.item(id).kind == ItemKind::via && stands_in_own_plane(board, world.item(id)) ? 1 : 0;
        const NetClass& entry = board.rules.classes[board.nets[static_cast<std::size_t>(state.job.net)].net_class];
        const bool leans = std::any_of(touched[index].begin(), touched[index].end(), [&](std::size_t pad) {
            if (std::find(state.job.planted.begin(), state.job.planted.end(), pad) != state.job.planted.end()) return true;
            for (std::size_t other = 0; other < count; ++other)
                if (other != index && std::find(state.job.terminals[other].items.begin(), state.job.terminals[other].items.end(), pad) != state.job.terminals[other].items.end()) return true;
            return false;
        });
        std::vector<std::size_t> probe_from = state.job.terminals[index].items;
        probe_from.insert(probe_from.end(), reached[index].begin(), reached[index].end());
        if (!plane_cluster_sound(world, state.job.net, probe_from, total_stated))
            return world.item(state.job.terminals[index].items.front()).owner + " reaches its plane through fewer vias than its island current needs";
        if (holes == 0 && leans && reaches_own_plane(world, state.job.net, probe_from)) {
            state.done[index] = 1;
            state.leans[index] = 1;
            state.drops[index] = reached[index];
            ++state.outcome.joined;
            continue;
        }
        if (holes == 0)
            return world.item(state.job.terminals[index].items.front()).owner + " has copper that reaches no via to its plane";
        if (holes < vias_for(state.amps.empty() ? 0 : state.amps[index], board.rules.vias[entry.via].drill))
            return world.item(state.job.terminals[index].items.front()).owner + " reaches its plane through " + std::to_string(holes) + " vias, fewer than its current needs";
        state.done[index] = 1;
        state.drops[index] = reached[index];
        ++state.outcome.joined;
    }
    return {};
}

void record_resumed_paths(const World& world, State& state, const std::vector<std::vector<std::size_t>>& reached) {
    const std::size_t count = state.job.terminals.size();
    std::set<std::size_t> taken;
    std::vector<std::size_t> pads;
    for (const Terminal& terminal : state.job.terminals) pads.insert(pads.end(), terminal.items.begin(), terminal.items.end());
    for (const std::vector<std::size_t>& group : reached) {
        if (group.empty() || taken.count(group.front()) != 0) continue;
        taken.insert(group.begin(), group.end());
        for (const std::vector<std::size_t>& one : chains_of(world, group, pads)) {
            State::Laid path{one, 0, 0};
            for (const std::size_t id : one) {
                const Item& item = world.item(id);
                if (item.kind == ItemKind::via) ++path.vias;
                else
                    for (std::size_t corner = 1; corner < item.shape.count; ++corner)
                        path.length += length_of(item.shape.core[corner - 1], item.shape.core[corner]);
            }
            state.paths.push_back(std::move(path));
        }
    }
    for (std::size_t index = 0; index < count; ++index)
        for (const std::size_t id : state.sensed[index]) {
            const Item& item = world.item(id);
            if (item.kind == ItemKind::via) ++state.sensed_vias;
            else
                for (std::size_t corner = 1; corner < item.shape.count; ++corner)
                    state.sensed_length += length_of(item.shape.core[corner - 1], item.shape.core[corner]);
        }
}

std::string check_resume_reach_and_load(const World& world, State& state, const std::vector<std::size_t>& ids,
                                      const std::set<std::size_t>& claimed, const std::set<std::size_t>& free,
                                      std::vector<std::vector<std::size_t>>& reached) {
    const Board& board = world.board();
    const std::size_t count = state.job.terminals.size();
    std::vector<std::set<std::size_t>> touched(count);
    for (std::size_t index = 0; index < count; ++index) {
        if (!state.taps.empty() && !state.taps[index].empty()) continue;
        reached[index] = reach_of(world, state.job.net, state.job.terminals[index].items, free, touched[index]);
        state.held[index] = reached[index].empty() ? 0 : 1;
    }
    std::set<std::size_t> weighed;
    for (const std::vector<std::size_t>& one : reached) {
        if (one.empty() || weighed.count(one.front()) != 0) continue;
        weighed.insert(one.begin(), one.end());
        if (!load_of(world, one).sound) return "its copper is too narrow, or has too few vias, for its current";
    }
    if (state.job.plane) {
        const std::string plane_err = check_plane_resume(world, state, reached, touched);
        if (!plane_err.empty()) return plane_err;
    }
    std::set<std::size_t> placed(claimed);
    for (const std::vector<std::size_t>& one : reached) placed.insert(one.begin(), one.end());
    if (state.job.plane)
        for (const std::size_t id : ids)
            if (world.item(id).kind == ItemKind::via && stands_in_own_plane(board, world.item(id))) placed.insert(id);
    if (placed.size() != ids.size()) return "it has copper that reaches no pin of its net";
    return {};
}

void resume_single_state(World& world, State& state, const std::vector<Item>& items, Resumed& out) {
    const Board& board = world.board();
    const std::size_t count = state.job.terminals.size();
    const std::size_t mark = world.mark();
    std::vector<std::size_t> raw;
    std::map<std::size_t, std::string> sensing;
    std::vector<std::vector<std::size_t>> tracks(count);
    std::string broken = collect_resume_sense_tracks(world, state, items, raw, sensing, tracks);
    world.rollback(mark);
    std::vector<std::size_t> ids;
    std::map<std::size_t, std::size_t> moved;
    if (broken.empty()) broken = relocate_resumed_items(world, items, raw, sensing, ids, moved);
    std::set<std::size_t> claimed;
    for (std::size_t index = 0; index < count && broken.empty(); ++index) {
        if (tracks[index].empty()) continue;
        for (std::size_t& id : tracks[index]) id = moved.at(id);
        std::sort(tracks[index].begin(), tracks[index].end());
        state.sensed[index] = tracks[index];
        state.held[index] = 1;
        if (state.job.plane) {
            state.done[index] = 1;
            ++state.outcome.joined;
        }
        claimed.insert(tracks[index].begin(), tracks[index].end());
    }
    std::set<std::size_t> free;
    for (const std::size_t id : ids)
        if (claimed.count(id) == 0) free.insert(id);
    std::vector<std::vector<std::size_t>> reached(count);
    if (broken.empty()) broken = check_resume_reach_and_load(world, state, ids, claimed, free, reached);
    if (!broken.empty()) {
        world.rollback(mark);
        state.held.assign(count, 0);
        state.sensed.assign(count, {});
        if (state.job.plane) {
            state.done.assign(count, 0);
            state.drops.assign(count, {});
            state.outcome.joined = 0;
        }
        out.lifted.push_back(board.nets[static_cast<std::size_t>(state.job.net)].name + ": " + broken);
        return;
    }
    state.items = ids;
    state.resumed = !ids.empty();
    out.kept.insert(out.kept.end(), ids.begin(), ids.end());
    if (state.job.plane) {
        state.outcome.links = count;
        return;
    }
    record_resumed_paths(world, state, reached);
}

}

std::vector<std::size_t> reach_of(const World& world, int net, const std::vector<std::size_t>& from,
                                  const std::set<std::size_t>& copper, std::set<std::size_t>& pads) {
    std::vector<std::size_t> queue = from, found;
    std::set<std::size_t> seen(from.begin(), from.end());
    for (std::size_t next = 0; next < queue.size(); ++next)
        for (const std::size_t id : world.meeting(world.item(queue[next]))) {
            const Item& other = world.item(id);
            if (other.net != net || !seen.insert(id).second) continue;
            if (other.kind == ItemKind::pad) {
                pads.insert(id);
                continue;
            }
            if (copper.count(id) == 0) continue;
            queue.push_back(id);
            found.push_back(id);
        }
    std::sort(found.begin(), found.end());
    return found;
}

void lift(World& world, State& state) {
    if (state.coupled) return;
    state.resumed = false;
    std::set<std::size_t> held;
    std::vector<State::Laid> kept_paths;
    for (const State::Laid& laid : state.paths) {
        if (!laid.coupled) continue;
        held.insert(laid.items.begin(), laid.items.end());
        kept_paths.push_back(laid);
    }
    std::vector<std::size_t> kept_items;
    for (const std::size_t id : state.items) {
        if (held.count(id) != 0) kept_items.push_back(id);
        else world.remove(id);
    }
    state.items = std::move(kept_items);
    state.paths = std::move(kept_paths);
    if (state.job.plane) return;
    state.outcome.joined = state.paths.size();
    state.sensed.clear();
    state.sensed_length = 0;
    state.sensed_vias = 0;
}

std::string lift_paths(World& world, State& state, const std::vector<std::size_t>& walls) {
    const auto struck = [&](const std::vector<std::size_t>& items) {
        return std::any_of(items.begin(), items.end(), [&](std::size_t id) { return std::find(walls.begin(), walls.end(), id) != walls.end(); });
    };
    const bool sensed = std::any_of(state.sensed.begin(), state.sensed.end(), struck);
    if (sensed || std::none_of(state.paths.begin(), state.paths.end(), [&](const State::Laid& laid) { return !laid.coupled && struck(laid.items); })) {
        lift(world, state);
        return sensed ? "nets lifted whole for a crossed sense track" : "nets lifted whole as no laid path of theirs was crossed";
    }
    state.resumed = false;
    std::set<std::size_t> gone;
    for (auto laid = state.paths.begin(); laid != state.paths.end();) {
        if (laid->coupled || !struck(laid->items)) {
            ++laid;
            continue;
        }
        for (const std::size_t id : laid->items) {
            world.remove(id);
            gone.insert(id);
        }
        if (state.outcome.joined > 0) --state.outcome.joined;
        laid = state.paths.erase(laid);
    }
    std::vector<std::size_t> anchors;
    for (std::size_t terminal = 0; terminal < state.job.terminals.size(); ++terminal) {
        anchors.insert(anchors.end(), state.job.terminals[terminal].items.begin(), state.job.terminals[terminal].items.end());
        if (terminal < state.stubs.size()) anchors.insert(anchors.end(), state.stubs[terminal].begin(), state.stubs[terminal].end());
    }
    const std::vector<std::size_t> held = copper_from(world, state.job.net, anchors);
    for (auto laid = state.paths.begin(); laid != state.paths.end();) {
        if (laid->coupled || std::any_of(laid->items.begin(), laid->items.end(), [&](std::size_t id) { return std::binary_search(held.begin(), held.end(), id); })) {
            ++laid;
            continue;
        }
        for (const std::size_t id : laid->items) {
            world.remove(id);
            gone.insert(id);
        }
        if (state.outcome.joined > 0) --state.outcome.joined;
        laid = state.paths.erase(laid);
    }
    state.items.erase(std::remove_if(state.items.begin(), state.items.end(), [&](std::size_t id) { return gone.count(id) != 0; }), state.items.end());
    state.outcome.vias = static_cast<std::size_t>(std::count_if(state.items.begin(), state.items.end(), [&](std::size_t id) {
        return world.present(id) && world.item(id).kind == ItemKind::via;
    }));
    return state.paths.empty() ? "nets whose every laid path was crossed" : "nets lifted by their crossed paths alone";
}

std::map<std::string, std::size_t> lift_drops(World& world, State& plane, const std::vector<std::size_t>& walls) {
    std::map<std::string, std::size_t> lifted;
    std::set<std::size_t> gone;
    const auto drop = [&](std::size_t index, const std::string& why) {
        ++lifted[why];
        for (const std::size_t id : plane.drops[index]) {
            world.remove(id);
            gone.insert(id);
        }
        plane.drops[index].clear();
        plane.done[index] = 0;
        plane.leans[index] = 0;
        --plane.outcome.joined;
    };
    for (std::size_t index = 0; index < plane.drops.size(); ++index) {
        const bool hit = std::any_of(plane.drops[index].begin(), plane.drops[index].end(), [&](std::size_t id) {
            return std::find(walls.begin(), walls.end(), id) != walls.end();
        });
        if (plane.done[index] && hit) drop(index, "plane drops lifted as crossed");
    }
    for (bool again = true; again;) {
        again = false;
        for (std::size_t index = 0; index < plane.drops.size(); ++index) {
            if (!plane.done[index] || (!plane.taps.empty() && !plane.taps[index].empty())) continue;
            std::vector<std::size_t> from = plane.job.terminals[index].items;
            if (index < plane.stubs.size()) from.insert(from.end(), plane.stubs[index].begin(), plane.stubs[index].end());
            from.insert(from.end(), plane.drops[index].begin(), plane.drops[index].end());
            if (reaches_own_plane(world, plane.job.net, from)) continue;
            drop(index, "leaning plane drops lifted as what they lean on was lifted");
            again = true;
        }
    }
    plane.items.erase(std::remove_if(plane.items.begin(), plane.items.end(), [&](std::size_t id) { return gone.count(id) != 0; }), plane.items.end());
    return lifted;
}

Resumed resume(World& world, std::vector<State>& states) {
    const Board& board = world.board();
    std::map<int, std::vector<Item>> laid;
    for (std::size_t id = board.fixed.size(); id < world.size(); ++id) {
        if (!world.present(id)) continue;
        laid[world.item(id).net].push_back(world.item(id));
        world.remove(id);
    }
    Resumed out;
    std::set<int> owned;
    for (State& state : states) {
        owned.insert(state.job.net);
        const std::size_t count = state.job.terminals.size();
        state.held.assign(count, 0);
        state.sensed.assign(count, {});
        if (state.job.plane) {
            state.done.assign(count, 0);
            state.drops.assign(count, {});
            state.leans.assign(count, 0);
        }
        const auto found = laid.find(state.job.net);
        if (found == laid.end()) continue;
        resume_single_state(world, state, found->second, out);
    }
    for (const auto& [net, items] : laid)
        if (owned.count(net) == 0) out.lifted.push_back(board.nets[static_cast<std::size_t>(net)].name + ": it has copper but no connection to make");
    return out;
}

std::map<std::size_t, std::size_t> rehome(World& world, const std::vector<std::size_t>& kept,
                                          const std::map<std::size_t, std::string>& sensing) {
    std::map<std::size_t, std::size_t> moved;
    for (const std::size_t id : kept) {
        if (!world.present(id)) continue;
        Item item = world.item(id);
        const auto sense = sensing.find(id);
        if (sense != sensing.end()) {
            item.sense = true;
            item.owner = sense->second;
        }
        world.remove(id);
        moved[id] = world.add(item);
    }
    return moved;
}

void renumber(State& state, const std::map<std::size_t, std::size_t>& moved) {
    const auto swap = [&](std::vector<std::size_t>& ids) {
        for (std::size_t& id : ids) {
            const auto found = moved.find(id);
            if (found != moved.end()) id = found->second;
        }
    };
    swap(state.items);
    for (State::Laid& path : state.paths) {
        swap(path.items);
        swap(path.trunk_items);
    }
    for (std::vector<std::size_t>& drop : state.drops) swap(drop);
    for (std::vector<std::size_t>& sensed : state.sensed) swap(sensed);
}

}
