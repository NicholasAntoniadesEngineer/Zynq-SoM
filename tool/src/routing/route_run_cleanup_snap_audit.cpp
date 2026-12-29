#include "route_run_cleanup_internal.hpp"

namespace schgen::route::run_detail {

static bool net_has_pair_skew(const Board& board, int net) {
    if (net == no_net || board.pair_skew.empty()) return false;
    for (const auto& [first, second] : board.pairs)
        if ((first == net || second == net) && board.skew_of(first, second) > 0) return true;
    return false;
}

static void collect_owned_items(NetAudit& audit) {
    std::set<std::size_t> seen;
    const bool skew_locked = net_has_pair_skew(audit.board, audit.net);
    for (const State::Laid& laid : audit.state.paths) {
        if (!laid.coupled) continue;
        if (skew_locked || (laid.trunk_items.empty() && audit.state.resumed)) {
            audit.coupled_ids.insert(laid.items.begin(), laid.items.end());
        } else if (!laid.trunk_items.empty()) {
            audit.coupled_ids.insert(laid.trunk_items.begin(), laid.trunk_items.end());
        }
    }
    const auto add_owned = [&](const std::vector<std::size_t>& ids) {
        for (const std::size_t id : ids) {
            if (id >= audit.fixed_count && audit.world.present(id) && seen.insert(id).second) {
                audit.owned.push_back(id);
            }
        }
    };
    for (const std::vector<std::size_t>& stub : audit.state.stubs) add_owned(stub);
    for (const std::vector<std::size_t>& drop : audit.state.drops) add_owned(drop);
    for (const std::vector<std::size_t>& sense : audit.state.sensed) add_owned(sense);
    for (const State::Laid& laid : audit.state.paths) add_owned(laid.items);
    add_owned(audit.state.items);
}

static void init_taps_and_load(NetAudit& audit) {
    for (const Terminal& terminal : audit.state.job.terminals) {
        for (const std::size_t pid : terminal.items) {
            const BranchNode node = branch_node(audit.board, audit.board.fixed[pid],
                                                pads_named(audit.board, audit.board.fixed[pid]));
            if (node.fed > 0 || node.drawn > 0) audit.has_load = true;
        }
    }
    for (std::size_t t = 0; t < audit.term_count; ++t) {
        if (t >= audit.state.taps.size() || audit.state.taps[t].empty()) continue;
        audit.tap_owner[t] = audit.board.fixed[audit.state.job.terminals[t].items.front()].owner;
        for (const std::size_t pid : audit.state.job.terminals[t].items) {
            if (audit.board.taps.count(audit.board.fixed[pid].owner) != 0) {
                audit.tap_owner[t] = audit.board.fixed[pid].owner;
                break;
            }
        }
        audit.tap_connected[t] = sense_reaches_tap(
            audit.world, audit.net, audit.state.job.terminals[t].items, audit.state.taps[t], audit.tap_owner[t]) ? 1 : 0;
        if (audit.tap_connected[t]) audit.active_taps.push_back(t);
    }
}

static void init_plane_terminal_state(NetAudit& audit) {
    audit.total_stated = total_stated_pads_on_net(audit.board, audit.net);
    audit.was_pour_ok = audit.world.pour_holds(audit.net);
    for (std::size_t t = 0; t < audit.term_count; ++t) {
        if (t < audit.state.taps.size() && !audit.state.taps[t].empty()) continue;
        if (t >= audit.state.done.size() || !audit.state.done[t] ||
            !reaches_own_plane(audit.world, audit.net, audit.state.job.terminals[t].items))
            continue;
        audit.was_plane_done[t] = 1;
        const std::vector<std::size_t> reach = copper_from(audit.world, audit.net, audit.state.job.terminals[t].items);
        for (const std::size_t id : reach) audit.item_terms[id].push_back(t);
        const bool leaning = t < audit.state.leans.size() && audit.state.leans[t] != 0;
        const double amps = t < audit.state.amps.size() ? audit.state.amps[t] : 0;
        if (!leaning && amps > 0) {
            std::size_t holes = 0;
            for (const std::size_t id : reach) {
                if (audit.world.item(id).kind == ItemKind::via && stands_in_own_plane(audit.board, audit.world.item(id)))
                    ++holes;
            }
            if (holes >= vias_for(amps, audit.via_drill)) audit.was_holes_ok[t] = 1;
        }
        if (plane_cluster_sound(audit.world, audit.net, audit.state.job.terminals[t].items, audit.total_stated))
            audit.was_cluster_holes_ok[t] = 1;
        if (audit.has_load) {
            std::vector<std::size_t> routed;
            for (const std::size_t id : reach) {
                if (id >= audit.fixed_count) routed.push_back(id);
            }
            if (routed.empty() || load_of(audit.world, routed, BranchCluster::finished).sound)
                audit.was_load_sound[t] = 1;
        }
    }
}

static void init_signal_terminal_state(NetAudit& audit) {
    audit.comp_before = audit.compute_components();
    if (!audit.has_load) return;
    std::set<std::size_t> checked;
    for (std::size_t t = 0; t < audit.term_count; ++t) {
        if (audit.comp_before[t] != t) continue;
        const std::vector<std::size_t> reach = copper_from(audit.world, audit.net, audit.state.job.terminals[t].items);
        std::vector<std::size_t> routed;
        for (const std::size_t id : reach) {
            if (id >= audit.fixed_count && checked.insert(id).second) routed.push_back(id);
        }
        if (routed.empty() || load_of(audit.world, routed, BranchCluster::finished).sound)
            audit.was_load_sound[t] = 1;
    }
}

static void gather_live_drilled(const World& world, std::vector<std::size_t>& ids, std::vector<const Item*>& items) {
    ids.clear();
    items.clear();
    items.reserve(world.size());
    for (std::size_t id = 0; id < world.size(); ++id) {
        if (!world.present(id)) continue;
        const Item& item = world.item(id);
        if (item.kind != ItemKind::keepout && (item.drill > 0 || item.first != item.last)) {
            ids.push_back(id);
            items.push_back(&item);
        }
    }
}

NetAudit::NetAudit(const World& w, State& s)
    : world(w),
      board(w.board()),
      state(s),
      net(s.job.net),
      fixed_count(board.fixed.size()),
      term_count(s.job.terminals.size()),
      entry(board.rules.classes[board.nets[static_cast<std::size_t>(net)].net_class]),
      was_plane_done(term_count, 0),
      was_holes_ok(term_count, 0),
      was_cluster_holes_ok(term_count, 0),
      was_load_sound(term_count, 0),
      tap_connected(term_count, 0),
      comp_before(term_count, 0),
      tap_owner(term_count) {
    via_drill = board.rules.vias[entry.via].drill;
    collect_owned_items(*this);
    if (owned.empty()) return;
    init_taps_and_load(*this);
    if (state.job.plane) init_plane_terminal_state(*this);
    else init_signal_terminal_state(*this);
    for (std::size_t layer = 0; layer < board.rules.layers.size(); ++layer) {
        const Layer& on = board.rules.layers[layer];
        if (on.kind == LayerKind::plane && on.carries(net)) plane_layers.push_back(layer);
    }
    if (plane_layers.empty()) return;
    std::vector<const Item*> live_drilled;
    gather_live_drilled(world, base_drilled_ids, live_drilled);
    base_islands.reserve(plane_layers.size());
    for (const std::size_t layer : plane_layers) {
        base_islands.emplace_back(board, layer, live_drilled);
        const Islands& isl = base_islands.back();
        std::size_t net_islands = 0;
        for (std::size_t ii = 0; ii < isl.count(); ++ii) {
            if (isl.net(ii) == net && ++net_islands > 1) {
                has_split_plane = true;
                break;
            }
        }
    }
    plane_comp_before = compute_plane_components(base_islands);
    cached_hole_changes = world.hole_changes();
}

static std::size_t uf_find_root(std::vector<std::size_t>& parent, std::size_t node) {
    while (parent[node] != node) {
        parent[node] = parent[parent[node]];
        node = parent[node];
    }
    return node;
}

static void uf_unite(std::vector<std::size_t>& parent, std::size_t a, std::size_t b) {
    const std::size_t ra = uf_find_root(parent, a);
    const std::size_t rb = uf_find_root(parent, b);
    if (ra != rb) parent[ra] = rb;
}

std::size_t NetAudit::compute_plane_components(const std::vector<Islands>& layer_islands) const {
    if (term_count == 0) return 0;
    std::vector<std::size_t> net_items;
    std::vector<std::size_t> slot_of(world.size(), invalid_cleanup_id);
    for (std::size_t id = 0; id < world.size(); ++id) {
        if (!world.present(id)) continue;
        const Item& item = world.item(id);
        if (item.net != net || item.sense || item.kind == ItemKind::keepout) continue;
        slot_of[id] = net_items.size();
        net_items.push_back(id);
    }
    std::vector<std::size_t> island_base(plane_layers.size(), net_items.size());
    std::size_t total_islands = 0;
    for (std::size_t pi = 0; pi < plane_layers.size(); ++pi) {
        island_base[pi] = net_items.size() + total_islands;
        total_islands += layer_islands[pi].count();
    }
    std::vector<std::size_t> parent(net_items.size() + total_islands);
    std::iota(parent.begin(), parent.end(), std::size_t{0});
    for (std::size_t i = 0; i < net_items.size(); ++i) {
        const std::size_t id = net_items[i];
        const Item& item = world.item(id);
        world.each_meeting(item, [&](std::size_t other_id) {
            if (other_id <= id) return;
            const std::size_t other_slot = slot_of[other_id];
            if (other_slot != invalid_cleanup_id) uf_unite(parent, i, other_slot);
        });
        if (item.kind == ItemKind::via || (item.kind == ItemKind::pad && item.first != item.last)) {
            for (std::size_t pi = 0; pi < plane_layers.size(); ++pi) {
                const std::size_t layer = plane_layers[pi];
                if (item.first > layer || layer > item.last) continue;
                for (const std::size_t isl : layer_islands[pi].under(item))
                    uf_unite(parent, i, island_base[pi] + isl);
            }
        }
    }
    std::vector<std::size_t> roots;
    roots.reserve(term_count);
    for (std::size_t t = 0; t < term_count; ++t) {
        if (t < state.taps.size() && !state.taps[t].empty()) continue;
        const auto& items = state.job.terminals[t].items;
        if (items.empty()) continue;
        const std::size_t first_slot = slot_of[items.front()];
        if (first_slot == invalid_cleanup_id) continue;
        for (std::size_t k = 1; k < items.size(); ++k) {
            const std::size_t k_slot = slot_of[items[k]];
            if (k_slot != invalid_cleanup_id) uf_unite(parent, first_slot, k_slot);
        }
        roots.push_back(uf_find_root(parent, first_slot));
    }
    for (std::size_t& r : roots) r = uf_find_root(parent, r);
    std::sort(roots.begin(), roots.end());
    roots.erase(std::unique(roots.begin(), roots.end()), roots.end());
    return roots.size();
}

bool NetAudit::plane_components_sound() const {
    if (plane_layers.empty() || term_count == 0) return true;
    const std::vector<Islands>* use_islands = nullptr;
    const std::size_t cur_holes = world.hole_changes();
    if (cur_holes == cached_hole_changes) {
        if (!cached_islands.empty()) use_islands = &cached_islands;
        else if (!has_split_plane) return true;
        else use_islands = &base_islands;
    } else {
        std::vector<std::size_t> live_drilled_ids;
        std::vector<const Item*> live_drilled;
        gather_live_drilled(world, live_drilled_ids, live_drilled);
        if (live_drilled_ids == base_drilled_ids) {
            cached_hole_changes = cur_holes;
            cached_drilled_ids.clear();
            cached_islands.clear();
            if (!has_split_plane) return true;
            use_islands = &base_islands;
        } else if (!cached_islands.empty() && live_drilled_ids == cached_drilled_ids) {
            cached_hole_changes = cur_holes;
            use_islands = &cached_islands;
        } else {
            cached_islands.clear();
            cached_islands.reserve(plane_layers.size());
            for (const std::size_t layer : plane_layers)
                cached_islands.emplace_back(board, layer, live_drilled);
            cached_drilled_ids = std::move(live_drilled_ids);
            cached_hole_changes = cur_holes;
            use_islands = &cached_islands;
        }
    }
    return compute_plane_components(*use_islands) <= plane_comp_before;
}

std::vector<std::size_t> NetAudit::compute_components() const {
    std::vector<std::size_t> comp(term_count, term_count);
    for (std::size_t t = 0; t < term_count; ++t) {
        if (comp[t] != term_count) continue;
        const std::vector<std::size_t> reach = copper_from(world, net, state.job.terminals[t].items);
        for (std::size_t u = t; u < term_count; ++u) {
            if (comp[u] == term_count &&
                std::binary_search(reach.begin(), reach.end(), state.job.terminals[u].items.front()))
                comp[u] = t;
        }
    }
    return comp;
}

void NetAudit::inherit_terms(std::size_t old_id, const std::vector<std::size_t>& new_ids) {
    if (!state.job.plane || new_ids.empty()) return;
    const auto it = item_terms.find(old_id);
    if (it == item_terms.end()) return;
    const std::vector<std::size_t> terms = it->second;
    for (const std::size_t nid : new_ids) {
        std::vector<std::size_t>& dst = item_terms[nid];
        for (const std::size_t t : terms) {
            if (std::find(dst.begin(), dst.end(), t) == dst.end()) dst.push_back(t);
        }
    }
}

bool NetAudit::plane_terminal_sound(std::size_t t) const {
    if (!was_plane_done[t]) return true;
    const std::vector<std::size_t> reach = copper_from(world, net, state.job.terminals[t].items);
    const bool hits_plane = std::any_of(reach.begin(), reach.end(), [&](std::size_t id) {
        const Item& item = world.item(id);
        return item.kind == ItemKind::via ? stands_in_own_plane(board, item) : on_own_plane(board, item);
    });
    if (!hits_plane) return false;
    if (was_holes_ok[t]) {
        const double amps = t < state.amps.size() ? state.amps[t] : 0;
        std::size_t holes = 0;
        for (const std::size_t id : reach) {
            if (world.item(id).kind == ItemKind::via && stands_in_own_plane(board, world.item(id))) ++holes;
        }
        if (holes < vias_for(amps, via_drill)) return false;
    }
    if (was_cluster_holes_ok[t] && !plane_cluster_sound(world, net, state.job.terminals[t].items, total_stated))
        return false;
    if (was_pour_ok && !world.pour_holds(net)) return false;
    if (was_load_sound[t]) {
        std::vector<std::size_t> routed;
        for (const std::size_t id : reach) {
            if (id >= fixed_count) routed.push_back(id);
        }
        if (!routed.empty() && !load_of(world, routed, BranchCluster::finished).sound) return false;
    }
    return true;
}

bool NetAudit::net_sound_for(const std::vector<std::size_t>& affected_ids) const {
    for (const std::size_t t : active_taps) {
        if (!sense_reaches_tap(world, net, state.job.terminals[t].items, state.taps[t], tap_owner[t])) return false;
    }
    if (!state.job.plane) return net_sound();
    std::vector<std::size_t> terms;
    const auto add_terms = [&](std::size_t id) {
        const auto it = item_terms.find(id);
        if (it == item_terms.end()) return;
        for (const std::size_t t : it->second) {
            if (std::find(terms.begin(), terms.end(), t) == terms.end()) terms.push_back(t);
        }
    };
    for (const std::size_t aid : affected_ids) {
        add_terms(aid);
        if (aid < world.size()) {
            world.each_meeting(world.item(aid), [&](std::size_t other_id) {
                if (world.item(other_id).net == net) add_terms(other_id);
            });
        }
    }
    if (terms.empty()) return net_sound();
    for (const std::size_t t : terms) {
        if (!plane_terminal_sound(t)) return false;
    }
    return plane_components_sound();
}

bool NetAudit::net_sound() const {
    for (const std::size_t t : active_taps) {
        if (!sense_reaches_tap(world, net, state.job.terminals[t].items, state.taps[t], tap_owner[t])) return false;
    }
    if (!plane_components_sound()) return false;
    if (state.job.plane) {
        if (was_pour_ok && !world.pour_holds(net)) return false;
        for (std::size_t t = 0; t < term_count; ++t) {
            if (!plane_terminal_sound(t)) return false;
        }
        return true;
    }
    if (compute_components() != comp_before) return false;
    if (has_load) {
        std::set<std::size_t> checked;
        for (std::size_t t = 0; t < term_count; ++t) {
            if (comp_before[t] != t) continue;
            const std::vector<std::size_t> reach = copper_from(world, net, state.job.terminals[t].items);
            std::vector<std::size_t> routed;
            for (const std::size_t id : reach) {
                if (id >= fixed_count && checked.insert(id).second) routed.push_back(id);
            }
            if (was_load_sound[t] && !routed.empty() && !load_of(world, routed, BranchCluster::finished).sound)
                return false;
        }
    }
    return true;
}

static void collect_rewritten(const World& world, const std::map<std::size_t, std::vector<std::size_t>>& replaced,
                              const std::set<std::size_t>& gone, std::size_t id,
                              std::vector<std::size_t>& out, std::set<std::size_t>& seen_out) {
    const auto found = replaced.find(id);
    if (found != replaced.end()) {
        for (const std::size_t child : found->second) {
            collect_rewritten(world, replaced, gone, child, out, seen_out);
        }
        return;
    }
    if (gone.count(id) == 0 && world.present(id) && seen_out.insert(id).second) out.push_back(id);
}

void NetAudit::finish(const std::map<std::size_t, std::vector<std::size_t>>& replaced,
                      const std::set<std::size_t>& gone, const std::vector<std::size_t>& extra_items) {
    const auto rewrite = [&](std::vector<std::size_t>& ids) {
        std::vector<std::size_t> out;
        std::set<std::size_t> seen_out;
        for (const std::size_t raw : ids) collect_rewritten(world, replaced, gone, raw, out, seen_out);
        ids = std::move(out);
    };
    std::vector<std::size_t> item_out;
    std::set<std::size_t> item_seen;
    for (const std::size_t raw : state.items) collect_rewritten(world, replaced, gone, raw, item_out, item_seen);
    for (const std::size_t raw : extra_items) collect_rewritten(world, replaced, gone, raw, item_out, item_seen);
    state.items = std::move(item_out);
    for (std::vector<std::size_t>& stub : state.stubs) rewrite(stub);
    for (State::Laid& laid : state.paths) {
        rewrite(laid.items);
        rewrite(laid.trunk_items);
    }
    for (std::vector<std::size_t>& drop : state.drops) rewrite(drop);
    for (std::vector<std::size_t>& sense : state.sensed) rewrite(sense);
    for (const std::size_t raw : extra_items) {
        if (gone.count(raw) != 0 || !world.present(raw)) continue;
        const Item& extra_item = world.item(raw);
        if (!extra_item.sense) continue;
        for (std::size_t t = 0; t < term_count; ++t) {
            if (tap_owner[t] != extra_item.owner) continue;
            std::vector<std::size_t>& bucket = state.job.plane ? state.drops[t] : state.sensed[t];
            if (std::find(bucket.begin(), bucket.end(), raw) == bucket.end()) bucket.push_back(raw);
            break;
        }
    }
    std::size_t live_vias = 0;
    double live_length = 0;
    for (const std::size_t id : state.items) {
        const Item& item = world.item(id);
        if (item.kind == ItemKind::via) ++live_vias;
        else if (item.kind == ItemKind::track && item.shape.count >= 2)
            live_length += length_of(item.shape.core[0], item.shape.core[1]);
    }
    state.outcome.vias = live_vias;
    state.outcome.length = live_length;
}

}
