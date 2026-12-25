#include "route_run_prep_internal.hpp"

namespace schgen::route::run_detail {
namespace {

std::map<std::string, std::set<std::string>> collect_part_pad_names(const Board& board) {
    std::map<std::string, std::set<std::string>> part_pads;
    for (const Item& item : board.fixed) {
        if (item.kind != ItemKind::pad || item.owner.empty()) continue;
        const std::size_t dot = item.owner.find('.');
        if (dot == std::string::npos || dot == 0 || dot + 1 >= item.owner.size()) continue;
        part_pads[item.owner.substr(0, dot)].insert(item.owner.substr(dot + 1));
    }
    return part_pads;
}

std::vector<KelvinPair> kelvin_sense_pairs(const Board& board, const std::vector<State>& states) {
    const std::map<std::string, std::set<std::string>> part_pads = collect_part_pad_names(board);
    struct TapEntry {
        std::size_t state = 0, term = 0;
        std::string owner, ic_pin, target_pad;
    };
    std::map<std::pair<std::string, std::string>, std::vector<TapEntry>> groups;
    for (std::size_t s = 0; s < states.size(); ++s) {
        const State& st = states[s];
        if (st.coupled) continue;
        for (std::size_t t = 0; t < st.job.terminals.size(); ++t) {
            if (t >= st.taps.size() || st.taps[t].empty()) continue;
            if (st.job.plane && t < st.done.size() && st.done[t] != 0) continue;
            if (!st.job.plane && t < st.sensed.size() && !st.sensed[t].empty()) continue;
            std::string src_owner;
            for (const std::size_t id : st.job.terminals[t].items)
                if (board.taps.count(board.fixed[id].owner) != 0) {
                    src_owner = board.fixed[id].owner;
                    break;
                }
            if (src_owner.empty()) src_owner = board.fixed[st.job.terminals[t].items.front()].owner;
            const std::string& dst_owner = board.fixed[st.taps[t].front()].owner;
            const std::size_t sdot = src_owner.find('.');
            const std::size_t ddot = dst_owner.find('.');
            if (sdot == std::string::npos || sdot == 0 || sdot + 1 >= src_owner.size()) continue;
            if (ddot == std::string::npos || ddot == 0 || ddot + 1 >= dst_owner.size()) continue;
            const std::string ic_ref = src_owner.substr(0, sdot);
            const std::string ic_pin = src_owner.substr(sdot + 1);
            const std::string target_ref = dst_owner.substr(0, ddot);
            const std::string target_pad = dst_owner.substr(ddot + 1);
            const auto pit = part_pads.find(target_ref);
            if (pit == part_pads.end() || pit->second.size() != 2) continue;
            groups[{ic_ref, target_ref}].push_back({s, t, src_owner, ic_pin, target_pad});
        }
    }
    std::vector<KelvinPair> out;
    for (const auto& [key, entries] : groups) {
        if (entries.size() != 2) continue;
        const TapEntry& a = entries[0];
        const TapEntry& b = entries[1];
        if (a.ic_pin == b.ic_pin || a.target_pad == b.target_pad || states[a.state].job.net == states[b.state].job.net) continue;
        const Point near_a = states[a.state].job.terminals[a.term].centre;
        const Point near_b = states[b.state].job.terminals[b.term].centre;
        const Point far_a = centre_of(board.fixed[states[a.state].taps[a.term].front()]);
        const Point far_b = centre_of(board.fixed[states[b.state].taps[b.term].front()]);
        const Point near_mid{(near_a.x + near_b.x) / 2, (near_a.y + near_b.y) / 2};
        const Point far_mid{(far_a.x + far_b.x) / 2, (far_a.y + far_b.y) / 2};
        out.push_back({a.state, a.term, b.state, b.term, a.owner, b.owner, key.first, key.second, length_of(near_mid, far_mid)});
    }
    std::stable_sort(out.begin(), out.end(), [](const KelvinPair& a, const KelvinPair& b) {
        if (a.span != b.span) return a.span < b.span;
        if (a.ic_ref != b.ic_ref) return a.ic_ref < b.ic_ref;
        return a.target_ref < b.target_ref;
    });
    return out;
}

std::pair<double, std::size_t> measure_kelvin_leg(const World& world, const std::vector<std::size_t>& items) {
    double len = 0.0;
    std::size_t vias = 0;
    for (const std::size_t id : items) {
        const Item& item = world.item(id);
        if (item.kind == ItemKind::via) ++vias;
        else if (item.kind == ItemKind::track && item.shape.count > 1) len += length_of(item.shape.core[0], item.shape.core[1]);
    }
    return {len, vias};
}

void commit_kelvin_leg(const World& world, State& st, std::size_t term, const std::vector<std::size_t>& items) {
    const auto [len, vias] = measure_kelvin_leg(world, items);
    st.kelvin_coupled = true;
    st.items.insert(st.items.end(), items.begin(), items.end());
    if (st.job.plane) {
        if (st.done.empty()) {
            st.done.assign(st.job.terminals.size(), 0);
            st.drops.assign(st.job.terminals.size(), {});
            st.leans.assign(st.job.terminals.size(), 0);
        }
        st.done[term] = 1;
        st.drops[term] = items;
        st.outcome.net = st.job.net;
        st.outcome.links = st.job.terminals.size();
        ++st.outcome.joined;
        st.outcome.length += len;
        st.outcome.vias += vias;
    } else {
        if (st.sensed.size() != st.job.terminals.size()) st.sensed.assign(st.job.terminals.size(), {});
        st.sensed[term] = items;
        st.sensed_length += len;
        st.sensed_vias += vias;
        st.outcome.net = st.job.net;
        st.outcome.links = st.job.terminals.size() - 1;
        ++st.outcome.joined;
        st.outcome.length = st.sensed_length;
        st.outcome.vias = st.sensed_vias;
    }
}

void route_one_kelvin_pair(World& world, RunSetup& setup, std::vector<State>& states, const KelvinPair& pair, RunReport& report) {
    State& st_a = states[pair.state_a];
    State& st_b = states[pair.state_b];
    const bool a_done = st_a.job.plane ? (pair.term_a < st_a.done.size() && st_a.done[pair.term_a] != 0)
                                       : (pair.term_a < st_a.sensed.size() && !st_a.sensed[pair.term_a].empty());
    const bool b_done = st_b.job.plane ? (pair.term_b < st_b.done.size() && st_b.done[pair.term_b] != 0)
                                       : (pair.term_b < st_b.sensed.size() && !st_b.sensed[pair.term_b].empty());
    if (a_done || b_done) return;
    const std::size_t pair_mark = world.mark();
    const std::vector<std::size_t> saved_stub_a = pair.term_a < st_a.stubs.size() ? st_a.stubs[pair.term_a] : std::vector<std::size_t>{};
    const std::vector<std::size_t> saved_stub_b = pair.term_b < st_b.stubs.size() ? st_b.stubs[pair.term_b] : std::vector<std::size_t>{};
    for (const std::size_t id : saved_stub_a)
        if (world.present(id)) world.remove(id);
    for (const std::size_t id : saved_stub_b)
        if (world.present(id)) world.remove(id);
    if (pair.term_a < st_a.stubs.size()) st_a.stubs[pair.term_a].clear();
    if (pair.term_b < st_b.stubs.size()) st_b.stubs[pair.term_b].clear();
    KelvinEnds ends;
    ends.near_first = st_a.job.terminals[pair.term_a].items;
    ends.near_second = st_b.job.terminals[pair.term_b].items;
    ends.far_first = st_a.taps[pair.term_a];
    ends.far_second = st_b.taps[pair.term_b];
    ends.first_owner = pair.owner_a;
    ends.second_owner = pair.owner_b;
    const PairResult res = route_sense_pair(world, setup.search, st_a.job.net, st_b.job.net, ends);
    report.opened += res.opened;
    if (!res.coupled) {
        world.rollback(pair_mark);
        if (pair.term_a < st_a.stubs.size()) st_a.stubs[pair.term_a] = saved_stub_a;
        if (pair.term_b < st_b.stubs.size()) st_b.stubs[pair.term_b] = saved_stub_b;
        return;
    }
    std::set<std::size_t> lifted_stubs(saved_stub_a.begin(), saved_stub_a.end());
    lifted_stubs.insert(saved_stub_b.begin(), saved_stub_b.end());
    if (!lifted_stubs.empty())
        setup.search.lanes.erase(std::remove_if(setup.search.lanes.begin(), setup.search.lanes.end(),
                                                [&](const Lane& lane) { return lifted_stubs.count(lane.stub) != 0; }),
                                 setup.search.lanes.end());
    commit_kelvin_leg(world, st_a, pair.term_a, res.first_items);
    commit_kelvin_leg(world, st_b, pair.term_b, res.second_items);
    ++report.kelvin_coupled;
}

void record_straddled_via(const World& world, State& owner, std::size_t terminal, const Item& pad, Point at,
                          const Item& drilled, const std::vector<std::size_t>& seated) {
    const Board& board = world.board();
    const NetClass& entry = board.rules.classes[board.nets[static_cast<std::size_t>(pad.net)].net_class];
    bool lands = false;
    for (std::size_t layer = drilled.first; layer <= drilled.last; ++layer) {
        const Layer& on = board.rules.layers[layer];
        if (on.kind == LayerKind::plane && on.carries(pad.net) && on.holds(pad.net, at, drilled.shape.radius + entry.clearance, world.plane(layer)))
            lands = true;
    }
    const bool single = owner.amps.empty() || vias_for(owner.amps[terminal], board.rules.vias[entry.via].drill) == 1;
    if (owner.job.plane && lands && single) {
        owner.done[terminal] = 1;
        owner.drops[terminal] = seated;
        owner.items.insert(owner.items.end(), seated.begin(), seated.end());
        ++owner.outcome.joined;
        ++owner.outcome.vias;
        return;
    }
    owner.stubs[terminal].insert(owner.stubs[terminal].end(), seated.begin(), seated.end());
}

bool try_seat_straddled_via(World& world, State& owner, std::size_t terminal, const Item& pad, Point centre,
                            const SearchSetup& setup, Keeper& keeper, double out_x, double out_y,
                            double way, Nm from_reach, Nm to_reach, Nm width) {
    const Board& board = world.board();
    const Nm dam = static_cast<Nm>(constants::mask_dam_gap.value);
    const Nm vip_inset = setup.strict_dam ? static_cast<Nm>(constants::vip_edge_inset.value) : Nm{0};
    for (Nm reach = from_reach; reach <= to_reach; reach += setup.pitch) {
        const Point at{centre.x + static_cast<Nm>(std::llround(way * out_x * static_cast<double>(reach))),
                       centre.y + static_cast<Nm>(std::llround(way * out_y * static_cast<double>(reach)))};
        const Item drilled = via(board, pad.net, at);
        const Item link{ItemKind::track, pad.net, pad.first, pad.first, capsule(centre, at, (width + 1) / 2), 0, {}, 0};
        if (!within(drilled.shape, board.outline, board.rules.edge_clearance) || world.conflict(drilled) || world.conflict(link) ||
            !world.pierces_safely(drilled) || !world.has_pad_mask_dam(drilled, dam, vip_inset) || !via_vip_inset_ok(world, drilled))
            continue;
        const std::vector<std::size_t> seated = keeper.lay(world, [&]() -> std::vector<std::size_t> {
            if (world.conflict(drilled) || world.conflict(link)) return {};
            const std::size_t mark = world.mark();
            const std::vector<std::size_t> laid{world.add(link), world.add(drilled)};
            if (!laid_sound(world, mark, laid)) return {};
            return laid;
        });
        if (seated.empty()) continue;
        record_straddled_via(world, owner, terminal, pad, at, drilled, seated);
        return true;
    }
    return false;
}

bool try_seat_straddled_vip(World& world, State& owner, std::size_t terminal, const Item& pad, Point centre,
                            const SearchSetup& setup, Keeper& keeper) {
    const Board& board = world.board();
    if (!board.rules.pad_vias) return false;
    const Item drilled = via(board, pad.net, centre);
    const Nm dam = static_cast<Nm>(constants::mask_dam_gap.value);
    const Nm vip_inset = setup.strict_dam ? static_cast<Nm>(constants::vip_edge_inset.value) : Nm{0};
    if (!in_own_pad(drilled, pad) || !contains_disc(pad.shape, centre, drilled.shape.radius + vip_inset) ||
        !within(drilled.shape, board.outline, board.rules.edge_clearance) || world.conflict(drilled) ||
        !world.pierces_safely(drilled) || !world.pours_admit(drilled) ||
        !world.has_pad_mask_dam(drilled, dam, vip_inset) || !via_vip_inset_ok(world, drilled))
        return false;
    const std::vector<std::size_t> seated = keeper.lay(world, [&]() -> std::vector<std::size_t> {
        if (world.conflict(drilled)) return {};
        const std::size_t mark = world.mark();
        const std::vector<std::size_t> laid{world.add(drilled)};
        if (!laid_sound(world, mark, laid)) return {};
        return laid;
    });
    if (seated.empty()) return false;
    record_straddled_via(world, owner, terminal, pad, centre, drilled, seated);
    return true;
}

std::size_t guard_straddled_between(World& world, std::vector<State>& states, const std::map<int, std::size_t>& state_of,
                                    const std::set<int>& paired, const Terminal& mine, const Terminal& theirs,
                                    const SearchSetup& setup, Keeper& keeper) {
    const Board& board = world.board();
    const auto part_of = [](const Item& item) { return item.owner.substr(0, item.owner.find('.')); };
    const Item& first = world.item(mine.items.front());
    const Item& second = world.item(theirs.items.front());
    if (first.kind != ItemKind::pad || second.kind != ItemKind::pad || first.first != first.last ||
        second.first != first.first || part_of(first) != part_of(second))
        return 0;
    const Point a = centre_of(first), b = centre_of(second);
    const double span = length_of(a, b);
    if (span <= 0) return 0;
    double middle_x = 0, middle_y = 0, count = 0;
    for (const Item& item : board.fixed)
        if (item.kind == ItemKind::pad && part_of(item) == part_of(first)) {
            middle_x += static_cast<double>(centre_of(item).x);
            middle_y += static_cast<double>(centre_of(item).y);
            ++count;
        }
    const double along_x = static_cast<double>(b.x - a.x) / span, along_y = static_cast<double>(b.y - a.y) / span;
    std::size_t guarded = 0;
    for (std::size_t id = 0; id < board.fixed.size(); ++id) {
        const Item& pad = board.fixed[id];
        if (pad.kind != ItemKind::pad || pad.net == no_net || paired.count(pad.net) || pad.first != pad.last ||
            pad.first != first.first || part_of(pad) != part_of(first))
            continue;
        const auto found = state_of.find(pad.net);
        if (found == state_of.end()) continue;
        const Point centre = centre_of(pad);
        const double along = (static_cast<double>(centre.x - a.x) * along_x + static_cast<double>(centre.y - a.y) * along_y) / span;
        const double off = std::abs(static_cast<double>(centre.x - a.x) * along_y - static_cast<double>(centre.y - a.y) * along_x);
        const Box bound = pad.shape.bound();
        if (along <= 0 || along >= 1 || off > static_cast<double>(std::max(bound.x1 - bound.x0, bound.y1 - bound.y0)) / 2) continue;
        State& owner = states[found->second];
        std::size_t terminal = owner.job.terminals.size();
        for (std::size_t index = 0; index < owner.job.terminals.size(); ++index)
            if (std::find(owner.job.terminals[index].items.begin(), owner.job.terminals[index].items.end(), id) != owner.job.terminals[index].items.end())
                terminal = index;
        if (terminal == owner.job.terminals.size() || !owner.stubs[terminal].empty() || (!owner.taps.empty() && !owner.taps[terminal].empty()) ||
            (owner.job.plane && owner.done[terminal]) || (!owner.held.empty() && owner.held[terminal]))
            continue;
        const NetClass& entry = board.rules.classes[board.nets[static_cast<std::size_t>(pad.net)].net_class];
        if (!owner.job.plane && terminal < owner.amps.size() && vias_for(owner.amps[terminal], board.rules.vias[entry.via].drill) > 1)
            continue;
        const double side = (static_cast<double>(centre.x) - middle_x / count) * -along_y + (static_cast<double>(centre.y) - middle_y / count) * along_x >= 0 ? 1 : -1;
        const double out_x = -along_y * side, out_y = along_x * side;
        const Nm base_start = std::max(bound.x1 - bound.x0, bound.y1 - bound.y0) / 2 + board.rules.vias[entry.via].pad / 2;
        const Nm dam = static_cast<Nm>(constants::mask_dam_gap.value);
        const Nm width = std::max(stub_floor_width(board, entry), std::min(entry.track, std::min(bound.x1 - bound.x0, bound.y1 - bound.y0)));
        if (try_seat_straddled_via(world, owner, terminal, pad, centre, setup, keeper, out_x, out_y, -1, base_start + dam, base_start + setup.neck, width) ||
            try_seat_straddled_vip(world, owner, terminal, pad, centre, setup, keeper))
            ++guarded;
    }
    return guarded;
}

}

void route_kelvin_sense_pairs(World& world, RunSetup& setup, std::vector<State>& states, RunReport& report) {
    const std::vector<KelvinPair> pairs = kelvin_sense_pairs(world.board(), states);
    report.kelvin_pairs += pairs.size();
    for (const KelvinPair& pair : pairs) route_one_kelvin_pair(world, setup, states, pair, report);
}

std::size_t guard_straddled(World& world, std::vector<State>& states, const std::vector<std::pair<std::size_t, std::size_t>>& couples,
                            const SearchSetup& setup, Keeper& keeper) {
    const Board& board = world.board();
    std::map<int, std::size_t> state_of;
    for (std::size_t index = 0; index < states.size(); ++index) state_of[states[index].job.net] = index;
    std::set<int> paired;
    for (const auto& [one, two] : couples) {
        paired.insert(states[one].job.net);
        paired.insert(states[two].job.net);
    }
    for (const auto& [one, two] : board.pairs) {
        paired.insert(one);
        paired.insert(two);
    }
    std::size_t guarded = 0;
    for (const auto& [one, two] : couples) {
        if (states[one].coupled) continue;
        for (const Terminal& mine : states[one].job.terminals)
            for (const Terminal& theirs : states[two].job.terminals)
                guarded += guard_straddled_between(world, states, state_of, paired, mine, theirs, setup, keeper);
    }
    return guarded;
}

}
