#include "route_run_internal.hpp"

#include "schgen/route_checkpoint.hpp"
#include "schgen/route_global.hpp"

#include "schgen/route_ampacity.hpp"
#include "schgen/route_branch.hpp"
#include "schgen/route_check.hpp"

#include "schgen/route_pair.hpp"
#include "schgen/route_meander.hpp"
#include "schgen/route_power.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <deque>
#include <iomanip>
#include <sstream>
#include <map>
#include <random>
#include <set>
#include <numeric>
#include <functional>
#include <limits>
#include <chrono>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace schgen::route {
using namespace run_detail;
namespace {

constexpr NamedConstant micro_weld_tol{"micro_weld_tol", 25000, "nm", "policy",
    "maximum endpoint-to-vertex or endpoint-to-segment-interior offset welded directly to eliminate sub-25-um dangling micro-stubs"};
constexpr NamedConstant pad_graze_snap_tol{"pad_graze_snap_tol", 85000, "nm", "policy",
    "maximum distance outside a same-net pad edge within which an unanchored degree-1 track endpoint is snapped into the pad interior"};
constexpr NamedConstant pad_interior_inset{"pad_interior_inset", 50000, "nm", "policy",
    "target inward copper anchoring margin inside a pad boundary when a pad-grazing track endpoint cannot snap directly to pad center"};
constexpr NamedConstant t_junction_max_cos{"t_junction_max_cos", 0.07, "ratio", "policy",
    "maximum cosine magnitude allowed at a track T-junction or endpoint kiss weld, accepting angles down to eighty-six degrees while preventing acute acid-trap corners"};
constexpr NamedConstant acute_hairpin_min_cos{"acute_hairpin_min_cos", 0.0872, "ratio", "policy",
    "cosine of 85 degrees for acute copper hairpin straightening"};
constexpr NamedConstant hairpin_vertex_tol{"hairpin_vertex_tol", 10, "nm", "policy",
    "endpoint snapping tolerance for detecting near-coincident degree-2 acute copper hairpin vertices"};
constexpr NamedConstant kiss_pullback_steps{"kiss_pullback_steps", 6, "steps", "policy",
    "number of discrete pullback distances tried when welding a kissing degree-1 stub with a two-segment knee"};
constexpr NamedConstant kiss_pullback_max_mult{"kiss_pullback_max_mult", 4.0, "ratio", "policy",
    "maximum pullback distance multiplier relative to the larger of track radius and kiss gap for a two-segment kiss weld"};
[[maybe_unused]] constexpr std::array route_run_cleanup_snap_local_registry{micro_weld_tol, pad_graze_snap_tol, pad_interior_inset, t_junction_max_cos, acute_hairpin_min_cos, hairpin_vertex_tol, kiss_pullback_steps, kiss_pullback_max_mult};

}

namespace run_detail {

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
    std::set<std::size_t> seen;
    for (const State::Laid& laid : state.paths)
        if (laid.coupled) {
            if (!laid.trunk_items.empty())
                coupled_ids.insert(laid.trunk_items.begin(), laid.trunk_items.end());
            else if (state.resumed)
                coupled_ids.insert(laid.items.begin(), laid.items.end());
        }
    const auto add_owned = [&](const std::vector<std::size_t>& ids) {
        for (const std::size_t id : ids)
            if (id >= fixed_count && world.present(id) && seen.insert(id).second) owned.push_back(id);
    };
    for (const std::vector<std::size_t>& stub : state.stubs) add_owned(stub);
    for (const std::vector<std::size_t>& drop : state.drops) add_owned(drop);
    for (const std::vector<std::size_t>& sense : state.sensed) add_owned(sense);
    for (const State::Laid& laid : state.paths) add_owned(laid.items);
    add_owned(state.items);
    if (owned.empty()) return;
    for (const Terminal& terminal : state.job.terminals)
        for (const std::size_t pid : terminal.items) {
            const BranchNode node = branch_node(board, board.fixed[pid], pads_named(board, board.fixed[pid]));
            if (node.fed > 0 || node.drawn > 0) has_load = true;
        }
    for (std::size_t t = 0; t < term_count; ++t) {
        if (t >= state.taps.size() || state.taps[t].empty()) continue;
        tap_owner[t] = board.fixed[state.job.terminals[t].items.front()].owner;
        for (const std::size_t pid : state.job.terminals[t].items)
            if (board.taps.count(board.fixed[pid].owner) != 0) {
                tap_owner[t] = board.fixed[pid].owner;
                break;
            }
        tap_connected[t] = sense_reaches_tap(world, net, state.job.terminals[t].items, state.taps[t], tap_owner[t]) ? 1 : 0;
        if (tap_connected[t]) active_taps.push_back(t);
    }
    if (state.job.plane) {
        total_stated = total_stated_pads_on_net(board, net);
        was_pour_ok = world.pour_holds(net);
        for (std::size_t t = 0; t < term_count; ++t) {
            if (t < state.taps.size() && !state.taps[t].empty()) continue;
            if (t < state.done.size() && state.done[t] && reaches_own_plane(world, net, state.job.terminals[t].items)) {
                was_plane_done[t] = 1;
                const std::vector<std::size_t> reach = copper_from(world, net, state.job.terminals[t].items);
                for (const std::size_t id : reach) item_terms[id].push_back(t);
                const bool leaning = t < state.leans.size() && state.leans[t] != 0;
                const double amps = t < state.amps.size() ? state.amps[t] : 0;
                if (!leaning && amps > 0) {
                    std::size_t holes = 0;
                    for (const std::size_t id : reach)
                        if (world.item(id).kind == ItemKind::via && stands_in_own_plane(board, world.item(id))) ++holes;
                    if (holes >= vias_for(amps, via_drill)) was_holes_ok[t] = 1;
                }
                if (plane_cluster_sound(world, net, state.job.terminals[t].items, total_stated)) was_cluster_holes_ok[t] = 1;
                if (has_load) {
                    std::vector<std::size_t> routed;
                    for (const std::size_t id : reach)
                        if (id >= fixed_count) routed.push_back(id);
                    if (routed.empty() || load_of(world, routed, BranchCluster::finished).sound) was_load_sound[t] = 1;
                }
            }
        }
    } else {
        comp_before = compute_components();
        if (has_load) {
            std::set<std::size_t> checked;
            for (std::size_t t = 0; t < term_count; ++t) {
                if (comp_before[t] != t) continue;
                const std::vector<std::size_t> reach = copper_from(world, net, state.job.terminals[t].items);
                std::vector<std::size_t> routed;
                for (const std::size_t id : reach)
                    if (id >= fixed_count && checked.insert(id).second) routed.push_back(id);
                if (routed.empty() || load_of(world, routed, BranchCluster::finished).sound) was_load_sound[t] = 1;
            }
        }
    }
    for (std::size_t layer = 0; layer < board.rules.layers.size(); ++layer) {
        const Layer& on = board.rules.layers[layer];
        if (on.kind == LayerKind::plane && on.carries(net)) plane_layers.push_back(layer);
    }
    if (!plane_layers.empty()) {
        std::vector<const Item*> live_drilled;
        live_drilled.reserve(world.size());
        for (std::size_t id = 0; id < world.size(); ++id) {
            if (!world.present(id)) continue;
            const Item& item = world.item(id);
            if (item.kind != ItemKind::keepout && (item.drill > 0 || item.first != item.last)) {
                base_drilled_ids.push_back(id);
                live_drilled.push_back(&item);
            }
        }
        base_islands.reserve(plane_layers.size());
        for (const std::size_t layer : plane_layers) {
            base_islands.emplace_back(board, layer, live_drilled);
            const Islands& isl = base_islands.back();
            std::size_t net_islands = 0;
            for (std::size_t ii = 0; ii < isl.count(); ++ii)
                if (isl.net(ii) == net && ++net_islands > 1) {
                    has_split_plane = true;
                    break;
                }
        }
        plane_comp_before = compute_plane_components(base_islands);
        cached_hole_changes = world.hole_changes();
    }
}

std::size_t NetAudit::compute_plane_components(const std::vector<Islands>& layer_islands) const {
    if (term_count == 0) return 0;
    constexpr std::size_t invalid_slot = std::numeric_limits<std::size_t>::max();
    std::vector<std::size_t> net_items;
    std::vector<std::size_t> slot_of(world.size(), invalid_slot);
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
    const auto find_root = [&](std::size_t node) {
        while (parent[node] != node) {
            parent[node] = parent[parent[node]];
            node = parent[node];
        }
        return node;
    };
    const auto unite = [&](std::size_t a, std::size_t b) {
        const std::size_t ra = find_root(a);
        const std::size_t rb = find_root(b);
        if (ra != rb) parent[ra] = rb;
    };
    for (std::size_t i = 0; i < net_items.size(); ++i) {
        const std::size_t id = net_items[i];
        const Item& item = world.item(id);
        world.each_meeting(item, [&](std::size_t other_id) {
            if (other_id <= id) return;
            const std::size_t other_slot = slot_of[other_id];
            if (other_slot != invalid_slot) unite(i, other_slot);
        });
        if (item.kind == ItemKind::via || (item.kind == ItemKind::pad && item.first != item.last)) {
            for (std::size_t pi = 0; pi < plane_layers.size(); ++pi) {
                const std::size_t layer = plane_layers[pi];
                if (item.first > layer || layer > item.last) continue;
                for (const std::size_t isl : layer_islands[pi].under(item))
                    unite(i, island_base[pi] + isl);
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
        if (first_slot == invalid_slot) continue;
        for (std::size_t k = 1; k < items.size(); ++k) {
            const std::size_t k_slot = slot_of[items[k]];
            if (k_slot != invalid_slot) unite(first_slot, k_slot);
        }
        roots.push_back(find_root(first_slot));
    }
    for (std::size_t& r : roots) r = find_root(r);
    std::sort(roots.begin(), roots.end());
    roots.erase(std::unique(roots.begin(), roots.end()), roots.end());
    return roots.size();
}

bool NetAudit::plane_components_sound() const {
    if (plane_layers.empty() || term_count == 0) return true;
    const std::vector<Islands>* use_islands = nullptr;
    const std::size_t cur_holes = world.hole_changes();
    if (cur_holes == cached_hole_changes) {
        if (!cached_islands.empty()) {
            use_islands = &cached_islands;
        } else if (!has_split_plane) {
            return true;
        } else {
            use_islands = &base_islands;
        }
    } else {
        std::vector<std::size_t> live_drilled_ids;
        std::vector<const Item*> live_drilled;
        live_drilled.reserve(world.size());
        for (std::size_t id = 0; id < world.size(); ++id) {
            if (!world.present(id)) continue;
            const Item& item = world.item(id);
            if (item.kind != ItemKind::keepout && (item.drill > 0 || item.first != item.last)) {
                live_drilled_ids.push_back(id);
                live_drilled.push_back(&item);
            }
        }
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
        for (std::size_t u = t; u < term_count; ++u)
            if (comp[u] == term_count && std::binary_search(reach.begin(), reach.end(), state.job.terminals[u].items.front())) comp[u] = t;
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
        for (const std::size_t t : terms)
            if (std::find(dst.begin(), dst.end(), t) == dst.end()) dst.push_back(t);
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
        for (const std::size_t id : reach)
            if (world.item(id).kind == ItemKind::via && stands_in_own_plane(board, world.item(id))) ++holes;
        if (holes < vias_for(amps, via_drill)) return false;
    }
    if (was_cluster_holes_ok[t] && !plane_cluster_sound(world, net, state.job.terminals[t].items, total_stated)) return false;
    if (was_pour_ok && !world.pour_holds(net)) return false;
    if (was_load_sound[t]) {
        std::vector<std::size_t> routed;
        for (const std::size_t id : reach)
            if (id >= fixed_count) routed.push_back(id);
        if (!routed.empty() && !load_of(world, routed, BranchCluster::finished).sound) return false;
    }
    return true;
}

bool NetAudit::net_sound_for(const std::vector<std::size_t>& affected_ids) const {
    for (const std::size_t t : active_taps)
        if (!sense_reaches_tap(world, net, state.job.terminals[t].items, state.taps[t], tap_owner[t])) return false;
    if (!state.job.plane) return net_sound();
    std::vector<std::size_t> terms;
    const auto add_terms = [&](std::size_t id) {
        const auto it = item_terms.find(id);
        if (it == item_terms.end()) return;
        for (const std::size_t t : it->second)
            if (std::find(terms.begin(), terms.end(), t) == terms.end()) terms.push_back(t);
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
    for (const std::size_t t : terms)
        if (!plane_terminal_sound(t)) return false;
    if (!plane_components_sound()) return false;
    return true;
}

bool NetAudit::net_sound() const {
    for (const std::size_t t : active_taps)
        if (!sense_reaches_tap(world, net, state.job.terminals[t].items, state.taps[t], tap_owner[t])) return false;
    if (!plane_components_sound()) return false;
    if (state.job.plane) {
        if (was_pour_ok && !world.pour_holds(net)) return false;
        for (std::size_t t = 0; t < term_count; ++t)
            if (!plane_terminal_sound(t)) return false;
        return true;
    }
    if (compute_components() != comp_before) return false;
    if (has_load) {
        std::set<std::size_t> checked;
        for (std::size_t t = 0; t < term_count; ++t) {
            if (comp_before[t] != t) continue;
            const std::vector<std::size_t> reach = copper_from(world, net, state.job.terminals[t].items);
            std::vector<std::size_t> routed;
            for (const std::size_t id : reach)
                if (id >= fixed_count && checked.insert(id).second) routed.push_back(id);
            if (was_load_sound[t] && !routed.empty() && !load_of(world, routed, BranchCluster::finished).sound) return false;
        }
    }
    return true;
}

void NetAudit::finish(const std::map<std::size_t, std::vector<std::size_t>>& replaced, const std::set<std::size_t>& gone, const std::vector<std::size_t>& extra_items) {
    std::function<void(std::size_t, std::vector<std::size_t>&, std::set<std::size_t>&)> collect =
        [&](std::size_t id, std::vector<std::size_t>& out, std::set<std::size_t>& seen_out) {
            const auto found = replaced.find(id);
            if (found != replaced.end()) {
                for (const std::size_t child : found->second) collect(child, out, seen_out);
                return;
            }
            if (gone.count(id) == 0 && world.present(id) && seen_out.insert(id).second) out.push_back(id);
        };
    const auto rewrite = [&](std::vector<std::size_t>& ids) {
        std::vector<std::size_t> out;
        std::set<std::size_t> seen_out;
        for (const std::size_t raw : ids) collect(raw, out, seen_out);
        ids = std::move(out);
    };
    std::vector<std::size_t> item_out;
    std::set<std::size_t> item_seen;
    for (const std::size_t raw : state.items) collect(raw, item_out, item_seen);
    for (const std::size_t raw : extra_items) collect(raw, item_out, item_seen);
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
        else if (item.kind == ItemKind::track && item.shape.count >= 2) live_length += length_of(item.shape.core[0], item.shape.core[1]);
    }
    state.outcome.vias = live_vias;
    state.outcome.length = live_length;
}

std::size_t snap_via_centers(World& world, std::vector<State>& states, const std::vector<char>* filter, std::vector<char>* changed) {
    const Board& board = world.board();
    const std::size_t invalid = std::numeric_limits<std::size_t>::max();
    std::size_t total_snapped = 0;
    for (std::size_t s_idx = 0; s_idx < states.size(); ++s_idx) {
        if (filter && !(*filter)[s_idx]) continue;
        State& state = states[s_idx];
        if (state.job.terminals.empty()) continue;
        NetAudit audit(world, state);
        if (audit.owned.empty()) continue;
        const std::size_t net_mark = world.mark();
        std::size_t net_snapped = 0;
        std::map<std::size_t, std::vector<std::size_t>> replaced;
        std::set<std::size_t> gone;
        std::vector<std::size_t> extra_items;
        bool state_changed = false;
        std::set<std::size_t> stub_ids;
        for (const std::vector<std::size_t>& stub : state.stubs) stub_ids.insert(stub.begin(), stub.end());
        const Nm stub_snap_lim = static_cast<Nm>(constants::deg1_stub_snap_limit.value);
        const double sub_micron_lim = constants::sub_micron_seg_limit.value;
        const double sub_micron_cos = constants::sub_micron_acute_cos.value;
        std::map<std::size_t, std::size_t> owned_slot_of;
        for (std::size_t s = 0; s < audit.owned.size(); ++s)
            if (audit.owned[s] != invalid) owned_slot_of[audit.owned[s]] = s;
        const auto is_deg1_at = [&](Point pt, std::size_t self_id, std::size_t layer, const Item& ref_item) {
            const Item pt_probe{ItemKind::track, audit.net, layer, layer, disc(pt, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
            for (const std::size_t qid : world.meeting(pt_probe)) {
                if (qid == self_id) continue;
                const Item& q = world.item(qid);
                if (q.net != audit.net || q.kind == ItemKind::keepout || !NetAudit::compatible(ref_item, q) || q.first > layer || layer > q.last) continue;
                if (q.kind == ItemKind::pad && touching(disc(pt, 0), q.shape)) return false;
                if (q.kind == ItemKind::via && q.shape.core[0] == pt) return false;
                if (q.kind == ItemKind::track && q.shape.count >= 2 && (q.shape.core[0] == pt || q.shape.core[1] == pt)) return false;
            }
            return true;
        };
        const auto no_acute_vertex = [&](Point vertex, Point next_pt, std::size_t layer, const Item& ref_item, std::size_t ig1, std::size_t ig2) {
            if (vertex == next_pt) return true;
            const Item v_probe{ItemKind::track, audit.net, layer, layer, disc(vertex, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
            for (const std::size_t oid : world.meeting(v_probe)) {
                if (oid == ig1 || oid == ig2) continue;
                const Item& o = world.item(oid);
                if (o.kind != ItemKind::track || o.net != audit.net || o.first != layer || !NetAudit::compatible(ref_item, o) || o.shape.count < 2) continue;
                const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
                if (q0 == q1) continue;
                if (q0 == vertex || q1 == vertex) {
                    const Point q_other = q0 == vertex ? q1 : q0;
                    if (cross128(vertex, next_pt, q_other) != 0 && dot128(vertex, next_pt, vertex, q_other) > 0) return false;
                }
            }
            return true;
        };
        const auto covered_by_existing = [&](Point sa, Point sb, Nm need_r, std::size_t layer, const Item& ref_item, std::size_t ignore_id) {
            const Item c_probe{ItemKind::track, audit.net, layer, layer, capsule(sa, sb, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
            for (const std::size_t oid : world.meeting(c_probe)) {
                if (oid == ignore_id) continue;
                const Item& o = world.item(oid);
                if (o.kind != ItemKind::track || o.net != audit.net || o.first != layer || !NetAudit::compatible(ref_item, o) || o.shape.count < 2 || o.shape.radius < need_r) continue;
                const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
                if (q0 == q1 || cross128(q0, q1, sa) != 0 || cross128(q0, q1, sb) != 0) continue;
                if (dot128(q0, q1, q0, sa) >= 0 && dot128(q1, q0, q1, sa) >= 0 &&
                    dot128(q0, q1, q0, sb) >= 0 && dot128(q1, q0, q1, sb) >= 0)
                    return true;
            }
            return false;
        };
        const std::size_t owned_limit = audit.owned.size();
        for (std::size_t idx = 0; idx < owned_limit; ++idx) {
            const std::size_t id = audit.owned[idx];
            if (id == invalid || !world.present(id) || audit.coupled_ids.count(id) != 0) continue;
            const Item item = world.item(id);
            if (item.kind != ItemKind::track || item.shape.count < 2) continue;
            const Point p0 = item.shape.core[0], p1 = item.shape.core[1];
            if (p0 == p1) continue;
            const Nm r = item.shape.radius;
            for (std::size_t end_idx = 0; end_idx < 2; ++end_idx) {
                if (!world.present(id)) break;
                const Point end_pt = end_idx == 0 ? p0 : p1;
                const Point other_pt = end_idx == 0 ? p1 : p0;
                const Item probe{ItemKind::track, audit.net, item.first, item.first, disc(end_pt, r), 0, item.owner, 0, item.sense, 0};
                const std::vector<std::size_t> near_ids = world.meeting(probe);
                bool already_centered = false;
                bool has_via = false;
                Point vc{};
                double best_dist = 0;
                Nm best_via_r = 0;
                for (const std::size_t vid : near_ids) {
                    const Item& v = world.item(vid);
                    if (v.kind != ItemKind::via || v.net != audit.net || !NetAudit::compatible(item, v) || v.first > item.first || item.first > v.last) continue;
                    const Point c = v.shape.core[0];
                    if (c == end_pt) {
                        already_centered = true;
                        break;
                    }
                    const double d = length_of(end_pt, c);
                    if (d > 0 && d <= static_cast<double>(v.shape.radius + r) && (!has_via || d < best_dist)) {
                        has_via = true;
                        best_dist = d;
                        vc = c;
                        best_via_r = v.shape.radius;
                    }
                }
                if (already_centered || !has_via || other_pt == vc) {
                    if (!already_centered && !has_via) {
                        bool anchored_or_connected = false;
                        bool has_pad_edge = false;
                        Point pc{};
                        double pad_dist = 0;
                        for (const std::size_t oid : near_ids) {
                            if (oid == id) continue;
                            const Item& o = world.item(oid);
                            if (o.net != audit.net || o.kind == ItemKind::keepout || !NetAudit::compatible(item, o) || o.first > item.first || item.first > o.last) continue;
                            if (o.kind == ItemKind::via && o.shape.core[0] == end_pt) {
                                anchored_or_connected = true;
                                break;
                            }
                            if (o.kind == ItemKind::track && o.shape.count >= 2 && (o.shape.core[0] == end_pt || o.shape.core[1] == end_pt)) {
                                anchored_or_connected = true;
                                break;
                            }
                            if (o.kind == ItemKind::pad) {
                                if (touching(disc(end_pt, 0), o.shape)) {
                                    anchored_or_connected = true;
                                    break;
                                }
                                if (touching(disc(end_pt, r), o.shape)) {
                                    const Point c = centre_of(o);
                                    const double d = length_of(end_pt, c);
                                    if (!has_pad_edge || d < pad_dist) {
                                        has_pad_edge = true;
                                        pad_dist = d;
                                        pc = c;
                                    }
                                }
                            }
                        }
                        if (!anchored_or_connected) {
                            const Item tip_probe{ItemKind::track, audit.net, item.first, item.first, disc(end_pt, stub_snap_lim), 0, item.owner, 0, item.sense, 0};
                            struct TipCand {
                                std::size_t oid = 0;
                                Point tip{}, other{};
                                Nm rad = 0;
                                double dist = 0;
                                bool o_mutable = false;
                                bool o_stub = false;
                            };
                            std::vector<TipCand> tip_cands;
                            for (const std::size_t oid : world.meeting(tip_probe)) {
                                if (oid == id || !world.present(oid)) continue;
                                const Item& o = world.item(oid);
                                if (o.kind != ItemKind::track || o.net != audit.net || o.first != item.first || !NetAudit::compatible(item, o) || o.shape.count < 2) continue;
                                const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
                                if (q0 == q1) continue;
                                const bool o_mut = oid >= audit.fixed_count && owned_slot_of.count(oid) != 0 && audit.coupled_ids.count(oid) == 0;
                                const bool o_st = stub_ids.count(oid) != 0 || oid < audit.fixed_count;
                                for (std::size_t qe = 0; qe < 2; ++qe) {
                                    const Point qt = qe == 0 ? q0 : q1;
                                    const Point qo = qe == 0 ? q1 : q0;
                                    const double d = length_of(end_pt, qt);
                                    if (d <= 0.0 || d > static_cast<double>(stub_snap_lim)) continue;
                                    if (!is_deg1_at(qt, oid, item.first, o)) continue;
                                    tip_cands.push_back({oid, qt, qo, o.shape.radius, d, o_mut, o_st});
                                }
                            }
                            std::sort(tip_cands.begin(), tip_cands.end(), [](const TipCand& a, const TipCand& b) {
                                if (a.o_stub != b.o_stub) return a.o_stub;
                                return a.dist < b.dist;
                            });
                            const bool self_stub = stub_ids.count(id) != 0;
                            bool snapped_tip = false;
                            for (const TipCand& tc : tip_cands) {
                                if (self_stub && tc.o_mutable && !tc.o_stub) continue;
                                const auto commit_tip_one = [&](bool replace_self, const std::vector<std::pair<Point, Point>>& segs, Nm use_r) {
                                    const std::size_t mark = world.mark();
                                    if (replace_self) world.remove(id);
                                    std::vector<std::size_t> laid;
                                    bool ok = true;
                                    for (const auto& [sa, sb] : segs) {
                                        if (sa == sb) continue;
                                        Item seg = item;
                                        seg.shape = capsule(sa, sb, use_r);
                                        if (!within(seg.shape, board.outline, board.rules.edge_clearance) || world.conflict(seg) || track_crosses_split(board, seg)) {
                                            ok = false;
                                            break;
                                        }
                                        laid.push_back(world.add(seg));
                                    }
                                    std::vector<std::size_t> affected{id};
                                    affected.insert(affected.end(), laid.begin(), laid.end());
                                    if (ok && !laid.empty() && audit.net_sound_for(affected)) {
                                        audit.inherit_terms(id, laid);
                                        if (replace_self) {
                                            replaced[id] = laid;
                                            audit.owned[idx] = invalid;
                                            owned_slot_of.erase(id);
                                            if (self_stub) {
                                                stub_ids.erase(id);
                                                stub_ids.insert(laid.begin(), laid.end());
                                            }
                                            for (const std::size_t nid : laid) {
                                                owned_slot_of[nid] = audit.owned.size();
                                                audit.owned.push_back(nid);
                                            }
                                        } else {
                                            for (const std::size_t nid : laid) {
                                                extra_items.push_back(nid);
                                                owned_slot_of[nid] = audit.owned.size();
                                                audit.owned.push_back(nid);
                                            }
                                        }
                                        ++net_snapped;
                                        state_changed = true;
                                        return true;
                                    }
                                    world.rollback(mark);
                                    return false;
                                };
                                if (other_pt != tc.tip && dot128(tc.tip, other_pt, tc.tip, tc.other) <= 0 &&
                                    no_acute_vertex(other_pt, tc.tip, item.first, item, id, invalid) &&
                                    commit_tip_one(true, {{other_pt, tc.tip}}, r)) {
                                    snapped_tip = true;
                                    break;
                                }
                                if (tc.o_mutable) {
                                    const __int128 ax = static_cast<__int128>(end_pt.x) - other_pt.x;
                                    const __int128 ay = static_cast<__int128>(end_pt.y) - other_pt.y;
                                    const __int128 bx = static_cast<__int128>(tc.tip.x) - tc.other.x;
                                    const __int128 by = static_cast<__int128>(tc.tip.y) - tc.other.y;
                                    const __int128 denom = ax * by - ay * bx;
                                    if (denom != 0) {
                                        const __int128 dx = static_cast<__int128>(tc.other.x) - other_pt.x;
                                        const __int128 dy = static_cast<__int128>(tc.other.y) - other_pt.y;
                                        const double t = static_cast<double>(dx * by - dy * bx) / static_cast<double>(denom);
                                        const Point corner{other_pt.x + static_cast<Nm>(std::llround(t * static_cast<double>(end_pt.x - other_pt.x))),
                                                           other_pt.y + static_cast<Nm>(std::llround(t * static_cast<double>(end_pt.y - other_pt.y)))};
                                        if (corner != other_pt && corner != tc.other &&
                                            length_of(corner, end_pt) <= static_cast<double>(stub_snap_lim) &&
                                            length_of(corner, tc.tip) <= static_cast<double>(stub_snap_lim) &&
                                            dot128(corner, other_pt, corner, tc.other) <= 0 &&
                                            no_acute_vertex(other_pt, corner, item.first, item, id, tc.oid) &&
                                            no_acute_vertex(tc.other, corner, item.first, world.item(tc.oid), id, tc.oid)) {
                                            const Item o_item = world.item(tc.oid);
                                            const std::size_t mark = world.mark();
                                            world.remove(id);
                                            world.remove(tc.oid);
                                            Item s1 = item;
                                            s1.shape = capsule(other_pt, corner, r);
                                            Item s2 = o_item;
                                            s2.shape = capsule(tc.other, corner, tc.rad);
                                            bool ok = within(s1.shape, board.outline, board.rules.edge_clearance) && !world.conflict(s1) && !track_crosses_split(board, s1);
                                            std::size_t nid1 = invalid, nid2 = invalid;
                                            if (ok) {
                                                nid1 = world.add(s1);
                                                ok = within(s2.shape, board.outline, board.rules.edge_clearance) && !world.conflict(s2) && !track_crosses_split(board, s2);
                                                if (ok) nid2 = world.add(s2);
                                            }
                                            if (ok && audit.net_sound_for({id, tc.oid, nid1, nid2})) {
                                                audit.inherit_terms(id, {nid1});
                                                audit.inherit_terms(tc.oid, {nid2});
                                                replaced[id] = {nid1};
                                                replaced[tc.oid] = {nid2};
                                                audit.owned[idx] = invalid;
                                                const auto o_it = owned_slot_of.find(tc.oid);
                                                if (o_it != owned_slot_of.end()) {
                                                    audit.owned[o_it->second] = invalid;
                                                    owned_slot_of.erase(o_it);
                                                }
                                                owned_slot_of.erase(id);
                                                if (self_stub) {
                                                    stub_ids.erase(id);
                                                    stub_ids.insert(nid1);
                                                }
                                                if (stub_ids.erase(tc.oid) > 0) stub_ids.insert(nid2);
                                                owned_slot_of[nid1] = audit.owned.size();
                                                audit.owned.push_back(nid1);
                                                owned_slot_of[nid2] = audit.owned.size();
                                                audit.owned.push_back(nid2);
                                                ++net_snapped;
                                                state_changed = true;
                                                snapped_tip = true;
                                                break;
                                            }
                                            world.rollback(mark);
                                        }
                                    }
                                }
                                if (tc.dist >= sub_micron_lim &&
                                    dot128(end_pt, other_pt, end_pt, tc.tip) <= 0 &&
                                    dot128(tc.tip, end_pt, tc.tip, tc.other) <= 0 &&
                                    commit_tip_one(false, {{end_pt, tc.tip}}, std::min(r, tc.rad))) {
                                    snapped_tip = true;
                                    break;
                                }
                                if (other_pt != tc.tip) {
                                    if (tc.dist <= sub_micron_lim && commit_tip_one(true, {{other_pt, tc.tip}}, r)) {
                                        snapped_tip = true;
                                        break;
                                    }
                                    const double l1 = length_of(tc.tip, other_pt), l2 = length_of(tc.tip, tc.other);
                                    if (l1 > 0.0 && l2 > 0.0) {
                                        const double cos_ang = (static_cast<double>(other_pt.x - tc.tip.x) * static_cast<double>(tc.other.x - tc.tip.x) +
                                                                static_cast<double>(other_pt.y - tc.tip.y) * static_cast<double>(tc.other.y - tc.tip.y)) / (l1 * l2);
                                        if (cos_ang <= sub_micron_cos &&
                                            no_acute_vertex(other_pt, tc.tip, item.first, item, id, invalid) &&
                                            commit_tip_one(true, {{other_pt, tc.tip}}, r)) {
                                            snapped_tip = true;
                                            break;
                                        }
                                    }
                                }
                            }
                            if (snapped_tip) break;
                        }
                        if (!anchored_or_connected && has_pad_edge && pc != other_pt && pc != end_pt) {
                            const auto try_pad_snap = [&](bool replace_self, const std::vector<std::pair<Point, Point>>& segs) {
                                const std::size_t mark = world.mark();
                                if (replace_self) world.remove(id);
                                std::vector<std::size_t> laid;
                                bool ok = true;
                                for (const auto& [sa, sb] : segs) {
                                    if (sa == sb) continue;
                                    Item seg = item;
                                    seg.shape = capsule(sa, sb, r);
                                    if (!within(seg.shape, board.outline, board.rules.edge_clearance) || world.conflict(seg) || track_crosses_split(board, seg)) {
                                        ok = false;
                                        break;
                                    }
                                    laid.push_back(world.add(seg));
                                }
                                std::vector<std::size_t> affected{id};
                                affected.insert(affected.end(), laid.begin(), laid.end());
                                if (ok && !laid.empty() && audit.net_sound_for(affected)) {
                                    audit.inherit_terms(id, laid);
                                    if (replace_self) {
                                        replaced[id] = laid;
                                        audit.owned[idx] = invalid;
                                        for (const std::size_t nid : laid) audit.owned.push_back(nid);
                                    } else {
                                        for (const std::size_t nid : laid) extra_items.push_back(nid);
                                    }
                                    ++net_snapped;
                                    state_changed = true;
                                    return true;
                                }
                                world.rollback(mark);
                                return false;
                            };
                            if (cross128(other_pt, end_pt, pc) == 0 && dot128(other_pt, end_pt, other_pt, pc) > 0) {
                                if (try_pad_snap(true, {{other_pt, pc}})) break;
                            }
                            bool done_pad = false;
                            for (const std::vector<Point>& pts : octilinear_paths(end_pt, pc)) {
                                if (pts.size() < 2 || dot128(other_pt, end_pt, end_pt, pts[1]) < 0) continue;
                                std::vector<std::pair<Point, Point>> segs;
                                for (std::size_t k = 0; k + 1 < pts.size(); ++k) segs.emplace_back(pts[k], pts[k + 1]);
                                if (try_pad_snap(false, segs)) {
                                    done_pad = true;
                                    break;
                                }
                            }
                            if (!done_pad && dot128(other_pt, end_pt, end_pt, pc) >= 0) try_pad_snap(false, {{end_pt, pc}});
                        }
                    }
                    continue;
                }
                bool already_linked = false;
                std::vector<Point> end_neighbors;
                for (const std::size_t tid : near_ids) {
                    if (tid == id) continue;
                    const Item& t = world.item(tid);
                    if (t.kind != ItemKind::track || t.net != audit.net || t.first != item.first || !NetAudit::compatible(item, t) || t.shape.count < 2) continue;
                    const Point t0 = t.shape.core[0], t1 = t.shape.core[1];
                    if ((t0 == end_pt && t1 == vc) || (t1 == end_pt && t0 == vc)) {
                        already_linked = true;
                        break;
                    }
                    if (t0 == end_pt) end_neighbors.push_back(t1);
                    else if (t1 == end_pt) end_neighbors.push_back(t0);
                }
                if (!already_linked && !end_neighbors.empty()) {
                    const Item vc_probe{ItemKind::track, audit.net, item.first, item.first, disc(vc, 0), 0, item.owner, 0, item.sense, 0};
                    for (const std::size_t tid : world.meeting(vc_probe)) {
                        if (tid == id) continue;
                        const Item& t = world.item(tid);
                        if (t.kind != ItemKind::track || t.net != audit.net || t.first != item.first || !NetAudit::compatible(item, t) || t.shape.count < 2) continue;
                        const Point t0 = t.shape.core[0], t1 = t.shape.core[1];
                        if (t0 != vc && t1 != vc) continue;
                        const Point other_v = t0 == vc ? t1 : t0;
                        if (std::find(end_neighbors.begin(), end_neighbors.end(), other_v) != end_neighbors.end()) {
                            already_linked = true;
                            break;
                        }
                    }
                }
                if (already_linked) continue;
                const auto try_candidate = [&](bool replace_self, const std::vector<std::pair<Point, Point>>& raw_segs, Nm use_r = -1) {
                    const Nm seg_r = use_r >= 0 ? use_r : r;
                    const std::size_t ignore_id = replace_self ? id : invalid;
                    std::vector<std::pair<Point, Point>> segs;
                    for (const auto& [sa, sb] : raw_segs) {
                        if (sa == sb) continue;
                        if (covered_by_existing(sa, sb, seg_r, item.first, item, ignore_id)) continue;
                        segs.emplace_back(sa, sb);
                    }
                    if (segs.empty()) return false;
                    for (std::size_t si = 0; si < segs.size(); ++si) {
                        const auto [sa, sb] = segs[si];
                        if (!no_acute_vertex(sa, sb, item.first, item, ignore_id, invalid) ||
                            !no_acute_vertex(sb, sa, item.first, item, ignore_id, invalid))
                            return false;
                        const Item seg_probe{ItemKind::track, audit.net, item.first, item.first, capsule(sa, sb, 0), 0, item.owner, 0, item.sense, 0};
                        for (const std::size_t oid : world.meeting(seg_probe)) {
                            if (oid == ignore_id || !world.present(oid)) continue;
                            const Item& o = world.item(oid);
                            if (o.kind != ItemKind::track || o.net != audit.net || o.first != item.first || !NetAudit::compatible(item, o) || o.shape.count < 2) continue;
                            const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
                            if (q0 == q1) continue;
                            for (const Point q : {q0, q1}) {
                                if (q != sa && q != sb && segment_distance(q, sa, sb) == 0.0) {
                                    if (!no_acute_vertex(q, sa, item.first, item, ignore_id, invalid) ||
                                        !no_acute_vertex(q, sb, item.first, item, ignore_id, invalid))
                                        return false;
                                }
                            }
                            for (const auto [pt, other] : std::array<std::pair<Point, Point>, 2>{{{sa, sb}, {sb, sa}}}) {
                                if (pt != q0 && pt != q1 && segment_distance(pt, q0, q1) == 0.0) {
                                    if ((cross128(pt, other, q0) != 0 && dot128(pt, other, pt, q0) > 0) ||
                                        (cross128(pt, other, q1) != 0 && dot128(pt, other, pt, q1) > 0))
                                        return false;
                                }
                            }
                            const __int128 c1 = cross128(sa, sb, q0), c2 = cross128(sa, sb, q1);
                            const __int128 c3 = cross128(q0, q1, sa), c4 = cross128(q0, q1, sb);
                            if (((c1 > 0 && c2 < 0) || (c1 < 0 && c2 > 0)) && ((c3 > 0 && c4 < 0) || (c3 < 0 && c4 > 0))) {
                                if (dot128(sa, sb, q0, q1) != 0) return false;
                            }
                        }
                        for (std::size_t sj = si + 1; sj < segs.size(); ++sj) {
                            const auto [qa, qb] = segs[sj];
                            if ((sa == qa && sb == qb) || (sa == qb && sb == qa)) return false;
                            if (sa == qa && cross128(sa, sb, qb) != 0 && dot128(sa, sb, sa, qb) > 0) return false;
                            if (sa == qb && cross128(sa, sb, qa) != 0 && dot128(sa, sb, sa, qa) > 0) return false;
                            if (sb == qa && cross128(sb, sa, qb) != 0 && dot128(sb, sa, sb, qb) > 0) return false;
                            if (sb == qb && cross128(sb, sa, qa) != 0 && dot128(sb, sa, sb, qa) > 0) return false;
                        }
                    }
                    const std::size_t mark = world.mark();
                    if (replace_self) world.remove(id);
                    std::vector<std::size_t> laid;
                    bool ok = true;
                    for (const auto& [sa, sb] : segs) {
                        Item seg = item;
                        seg.shape = capsule(sa, sb, seg_r);
                        if (!within(seg.shape, board.outline, board.rules.edge_clearance) || world.conflict(seg) || track_crosses_split(board, seg)) {
                            ok = false;
                            break;
                        }
                        laid.push_back(world.add(seg));
                    }
                    std::vector<std::size_t> affected{id};
                    affected.insert(affected.end(), laid.begin(), laid.end());
                    if (ok && !laid.empty() && audit.net_sound_for(affected)) {
                        audit.inherit_terms(id, laid);
                        if (replace_self) {
                            replaced[id] = laid;
                            audit.owned[idx] = invalid;
                            owned_slot_of.erase(id);
                            for (const std::size_t nid : laid) {
                                owned_slot_of[nid] = audit.owned.size();
                                audit.owned.push_back(nid);
                            }
                        } else {
                            for (const std::size_t nid : laid) {
                                extra_items.push_back(nid);
                                owned_slot_of[nid] = audit.owned.size();
                                audit.owned.push_back(nid);
                            }
                        }
                        ++net_snapped;
                        state_changed = true;
                        return true;
                    }
                    world.rollback(mark);
                    return false;
                };
                if (cross128(other_pt, end_pt, vc) == 0 && dot128(other_pt, end_pt, other_pt, vc) > 0) {
                    if (try_candidate(true, {{other_pt, vc}})) break;
                }
                if (dot128(other_pt, end_pt, end_pt, vc) < 0) {
                    if (const std::optional<Point> proj = project_strict_inside(other_pt, end_pt, vc)) {
                        bool done_pull = false;
                        for (const std::vector<Point>& pts : octilinear_paths(*proj, vc)) {
                            if (pts.size() < 2 || dot128(other_pt, *proj, *proj, pts[1]) < 0) continue;
                            std::vector<std::pair<Point, Point>> segs{{other_pt, *proj}};
                            for (std::size_t k = 0; k + 1 < pts.size(); ++k) segs.emplace_back(pts[k], pts[k + 1]);
                            if (try_candidate(true, segs)) {
                                done_pull = true;
                                break;
                            }
                        }
                        if (!done_pull && length_of(*proj, vc) <= constants::via_direct_snap_limit.value && dot128(other_pt, *proj, *proj, vc) >= 0) {
                            if (try_candidate(true, {{other_pt, *proj}, {*proj, vc}})) done_pull = true;
                        }
                        if (done_pull) break;
                    }
                }
                const std::vector<std::vector<Point>> paths = octilinear_paths(end_pt, vc);
                bool done_merge = false;
                for (const std::vector<Point>& pts : paths) {
                    if (pts.size() < 2 || cross128(other_pt, end_pt, pts[1]) != 0 || dot128(other_pt, end_pt, end_pt, pts[1]) <= 0) continue;
                    std::vector<std::pair<Point, Point>> segs{{other_pt, pts[1]}};
                    for (std::size_t k = 1; k + 1 < pts.size(); ++k) segs.emplace_back(pts[k], pts[k + 1]);
                    if (try_candidate(true, segs)) {
                        done_merge = true;
                        break;
                    }
                }
                if (done_merge) break;
                bool end_deg1 = true;
                for (const std::size_t oid : near_ids) {
                    if (oid == id) continue;
                    const Item& o = world.item(oid);
                    if (o.net != audit.net || !NetAudit::compatible(item, o) || o.first > item.first || item.first > o.last) continue;
                    if (o.kind == ItemKind::pad && touching(disc(end_pt, 0), o.shape)) {
                        end_deg1 = false;
                        break;
                    }
                    if (o.kind == ItemKind::track && o.shape.count >= 2 && (o.shape.core[0] == end_pt || o.shape.core[1] == end_pt)) {
                        end_deg1 = false;
                        break;
                    }
                }
                const auto try_intercept = [&]() {
                    const __int128 ux = static_cast<__int128>(end_pt.x) - other_pt.x;
                    const __int128 uy = static_cast<__int128>(end_pt.y) - other_pt.y;
                    const __int128 vx = static_cast<__int128>(vc.x) - other_pt.x;
                    const __int128 vy = static_cast<__int128>(vc.y) - other_pt.y;
                    const bool seg_oct = is_octilinear(other_pt, end_pt);
                    const std::array rays{Point{1, 0}, Point{0, 1}, Point{1, 1}, Point{1, -1}};
                    std::vector<std::pair<double, Point>> intercepts;
                    for (const Point& dir : rays) {
                        const __int128 det = ux * dir.y - uy * dir.x;
                        if (det == 0) continue;
                        const __int128 num = vx * dir.y - vy * dir.x;
                        const bool inside = det > 0 ? (num > 0 && num < det) : (num < 0 && num > det);
                        if (!inside) continue;
                        const double frac = static_cast<double>(num) / static_cast<double>(det);
                        const Point q{other_pt.x + static_cast<Nm>(std::llround(frac * static_cast<double>(end_pt.x - other_pt.x))),
                                      other_pt.y + static_cast<Nm>(std::llround(frac * static_cast<double>(end_pt.y - other_pt.y)))};
                        if (q == other_pt || q == end_pt || q == vc) continue;
                        if (dot128(other_pt, end_pt, other_pt, q) <= 0 || dot128(other_pt, end_pt, q, end_pt) <= 0) continue;
                        if (dot128(other_pt, q, q, vc) < 0) continue;
                        if (!is_octilinear(q, vc) || (seg_oct && !is_octilinear(other_pt, q))) continue;
                        intercepts.emplace_back(length_of(q, vc), q);
                    }
                    std::sort(intercepts.begin(), intercepts.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
                    for (const auto& [dist_q, q] : intercepts) {
                        if (try_candidate(true, {{other_pt, q}, {q, vc}})) return true;
                    }
                    return false;
                };
                if (end_deg1 && try_intercept()) break;
                bool done_dogleg = false;
                for (const std::vector<Point>& pts : paths) {
                    if (pts.size() < 2 || dot128(other_pt, end_pt, end_pt, pts[1]) < 0) continue;
                    std::vector<std::pair<Point, Point>> segs;
                    for (std::size_t k = 0; k + 1 < pts.size(); ++k) segs.emplace_back(pts[k], pts[k + 1]);
                    if (try_candidate(false, segs)) {
                        done_dogleg = true;
                        break;
                    }
                }
                if (done_dogleg) continue;
                if (end_deg1 && end_pt.x != vc.x && end_pt.y != vc.y) {
                    bool done_ortho = false;
                    for (const Point elbow : {Point{end_pt.x, vc.y}, Point{vc.x, end_pt.y}}) {
                        if (elbow == end_pt || elbow == vc || elbow == other_pt) continue;
                        if (cross128(other_pt, end_pt, elbow) == 0 && dot128(other_pt, end_pt, end_pt, elbow) > 0) {
                            if (try_candidate(true, {{other_pt, elbow}, {elbow, vc}})) {
                                done_ortho = true;
                                break;
                            }
                        } else if (dot128(other_pt, end_pt, end_pt, elbow) >= 0) {
                            if (try_candidate(false, {{end_pt, elbow}, {elbow, vc}})) {
                                done_ortho = true;
                                break;
                            }
                        }
                    }
                    if (done_ortho) break;
                }
                if (!end_deg1 && try_intercept()) break;
                if (end_deg1) {
                    bool done_repath = false;
                    for (const std::vector<Point>& pts : octilinear_paths(other_pt, vc)) {
                        if (pts.size() < 2) continue;
                        std::vector<std::pair<Point, Point>> segs;
                        for (std::size_t k = 0; k + 1 < pts.size(); ++k) segs.emplace_back(pts[k], pts[k + 1]);
                        if (try_candidate(true, segs)) {
                            done_repath = true;
                            break;
                        }
                    }
                    if (!done_repath && other_pt.x != vc.x && other_pt.y != vc.y) {
                        for (const Point elbow : {Point{other_pt.x, vc.y}, Point{vc.x, other_pt.y}}) {
                            if (elbow == other_pt || elbow == vc) continue;
                            if (try_candidate(true, {{other_pt, elbow}, {elbow, vc}})) {
                                done_repath = true;
                                break;
                            }
                        }
                    }
                    if (done_repath) break;
                    if (other_pt != vc && dot128(other_pt, end_pt, other_pt, vc) > 0 && try_candidate(true, {{other_pt, vc}})) break;
                }
                bool snapped_end = false;
                if ((end_deg1 || best_dist <= constants::via_direct_snap_limit.value) && dot128(other_pt, end_pt, end_pt, vc) >= 0) {
                    snapped_end = try_candidate(false, {{end_pt, vc}});
                }
                if (!snapped_end && end_deg1 && r > best_via_r) {
                    const Nm neck_r = std::max(best_via_r, (board.rules.least_track + 1) / 2);
                    if (neck_r < r) {
                        bool done_neck = false;
                        for (const std::vector<Point>& pts : octilinear_paths(end_pt, vc)) {
                            if (pts.size() < 2 || dot128(other_pt, end_pt, end_pt, pts[1]) < 0) continue;
                            std::vector<std::pair<Point, Point>> segs;
                            for (std::size_t k = 0; k + 1 < pts.size(); ++k) segs.emplace_back(pts[k], pts[k + 1]);
                            if (try_candidate(false, segs, neck_r)) {
                                done_neck = true;
                                break;
                            }
                        }
                        if (!done_neck && dot128(other_pt, end_pt, end_pt, vc) >= 0) {
                            try_candidate(false, {{end_pt, vc}}, neck_r);
                        }
                    }
                }
            }
        }
        if (state_changed) {
            if (audit.net_sound()) {
                audit.finish(replaced, gone, extra_items);
                total_snapped += net_snapped;
                if (changed) (*changed)[s_idx] = 1;
            } else {
                world.rollback(net_mark);
            }
        }
    }
    return total_snapped;
}

std::size_t weld_micro_stubs_and_pad_grazes(World& world, std::vector<State>& states, const std::vector<char>* filter, std::vector<char>* changed) {
    const Board& board = world.board();
    const std::size_t invalid = std::numeric_limits<std::size_t>::max();
    const Nm weld_tol = static_cast<Nm>(micro_weld_tol.value);
    const Nm graze_tol_base = static_cast<Nm>(pad_graze_snap_tol.value);
    const Nm inset_margin = static_cast<Nm>(pad_interior_inset.value);
    const double split_gap = constants::min_split_gap.value;
    std::size_t total_fixed = 0;
    for (std::size_t s_idx = 0; s_idx < states.size(); ++s_idx) {
        if (filter && !(*filter)[s_idx]) continue;
        State& state = states[s_idx];
        if (state.job.terminals.empty()) continue;
        NetAudit audit(world, state);
        if (audit.owned.empty()) continue;
        const std::size_t net_mark = world.mark();
        std::size_t net_fixed = 0;
        std::map<std::size_t, std::vector<std::size_t>> replaced;
        std::set<std::size_t> gone;
        std::vector<std::size_t> extra_items;
        bool state_changed = false;
        const auto is_unanchored_deg1 = [&](Point pt, std::size_t self_id, std::size_t layer, const Item& ref_item) {
            if (!ref_item.sense && board.rules.layers[layer].kind == LayerKind::plane && board.rules.layers[layer].carries(audit.net) &&
                board.rules.layers[layer].holds(audit.net, pt, ref_item.shape.radius, world.plane(layer)))
                return false;
            const Item probe{ItemKind::track, audit.net, layer, layer, disc(pt, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
            for (const std::size_t qid : world.meeting(probe)) {
                if (qid == self_id || !world.present(qid)) continue;
                const Item& q = world.item(qid);
                if (q.net != audit.net || q.kind == ItemKind::keepout || !NetAudit::compatible(ref_item, q) || q.first > layer || layer > q.last) continue;
                if (q.kind == ItemKind::pad && touching(disc(pt, 0), q.shape)) return false;
                if (q.kind == ItemKind::via && touching(disc(pt, 0), q.shape)) return false;
                if (q.kind == ItemKind::track && q.shape.count >= 2 && q.shape.core[0] != q.shape.core[1]) {
                    const Point q0 = q.shape.core[0], q1 = q.shape.core[1];
                    if (q0 == pt || q1 == pt) return false;
                    if (segment_distance(pt, q0, q1) == 0.0 &&
                        length_of(pt, q0) >= split_gap && length_of(pt, q1) >= split_gap)
                        return false;
                }
            }
            return true;
        };
        const auto no_acute_vertex = [&](Point vertex, Point next_pt, std::size_t layer, const Item& ref_item, std::size_t ig) {
            if (vertex == next_pt) return true;
            const Item probe{ItemKind::track, audit.net, layer, layer, disc(vertex, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
            for (const std::size_t oid : world.meeting(probe)) {
                if (oid == ig || !world.present(oid)) continue;
                const Item& o = world.item(oid);
                if (o.kind != ItemKind::track || o.net != audit.net || o.first != layer || !NetAudit::compatible(ref_item, o) || o.shape.count < 2) continue;
                const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
                if (q0 == q1) continue;
                if (q0 == vertex || q1 == vertex) {
                    const Point q_other = q0 == vertex ? q1 : q0;
                    if (cross128(vertex, next_pt, q_other) != 0 && dot128(vertex, next_pt, vertex, q_other) > 0) return false;
                }
            }
            return true;
        };
        const auto no_acute_segs = [&](const std::vector<std::pair<Point, Point>>& segs, std::size_t layer, const Item& ref_item, std::size_t ig) {
            for (const auto& [sa, sb] : segs) {
                if (sa == sb) continue;
                if (!no_acute_vertex(sa, sb, layer, ref_item, ig) || !no_acute_vertex(sb, sa, layer, ref_item, ig)) return false;
                const Item seg_probe{ItemKind::track, audit.net, layer, layer, capsule(sa, sb, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
                for (const std::size_t oid : world.meeting(seg_probe)) {
                    if (oid == ig || !world.present(oid)) continue;
                    const Item& o = world.item(oid);
                    if (o.kind != ItemKind::track || o.net != audit.net || o.first != layer || !NetAudit::compatible(ref_item, o) || o.shape.count < 2) continue;
                    const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
                    if (q0 == q1) continue;
                    for (const Point q : {q0, q1}) {
                        if (q != sa && q != sb && segment_distance(q, sa, sb) == 0.0) {
                            if (!no_acute_vertex(q, sa, layer, ref_item, ig) || !no_acute_vertex(q, sb, layer, ref_item, ig)) return false;
                        }
                    }
                    for (const auto [pt, other] : std::array<std::pair<Point, Point>, 2>{{{sa, sb}, {sb, sa}}}) {
                        if (pt != q0 && pt != q1 && segment_distance(pt, q0, q1) == 0.0) {
                            if ((cross128(pt, other, q0) != 0 && dot128(pt, other, pt, q0) > 0) ||
                                (cross128(pt, other, q1) != 0 && dot128(pt, other, pt, q1) > 0))
                                return false;
                        }
                    }
                    const __int128 c1 = cross128(sa, sb, q0), c2 = cross128(sa, sb, q1);
                    const __int128 c3 = cross128(q0, q1, sa), c4 = cross128(q0, q1, sb);
                    if (((c1 > 0 && c2 < 0) || (c1 < 0 && c2 > 0)) && ((c3 > 0 && c4 < 0) || (c3 < 0 && c4 > 0))) {
                        if (dot128(sa, sb, q0, q1) != 0) return false;
                    }
                }
            }
            return true;
        };
        const auto commit_patch = [&](std::size_t id, std::size_t idx, const Item& item, bool replace_self, const std::vector<std::pair<Point, Point>>& segs, bool check_pour = false) {
            const std::size_t mark = world.mark();
            const bool was_coupled = audit.coupled_ids.count(id) != 0;
            if (replace_self) world.remove(id);
            std::vector<std::size_t> laid;
            bool ok = true;
            for (const auto& [sa, sb] : segs) {
                if (sa == sb) continue;
                Item seg = item;
                seg.shape = capsule(sa, sb, item.shape.radius);
                if (!within(seg.shape, board.outline, board.rules.edge_clearance) || world.conflict(seg) || track_crosses_split(board, seg)) {
                    ok = false;
                    break;
                }
                laid.push_back(world.add(seg));
            }
            std::vector<std::size_t> affected{id};
            affected.insert(affected.end(), laid.begin(), laid.end());
            if (ok && !laid.empty() && (!check_pour || world.pour_holds(audit.net)) && audit.net_sound_for(affected)) {
                audit.inherit_terms(id, laid);
                if (replace_self) {
                    replaced[id] = laid;
                    audit.owned[idx] = invalid;
                    if (was_coupled) {
                        audit.coupled_ids.erase(id);
                        audit.coupled_ids.insert(laid.begin(), laid.end());
                    }
                    for (const std::size_t nid : laid) audit.owned.push_back(nid);
                } else {
                    for (const std::size_t nid : laid) {
                        extra_items.push_back(nid);
                        audit.owned.push_back(nid);
                    }
                }
                ++net_fixed;
                state_changed = true;
                return true;
            }
            world.rollback(mark);
            return false;
        };
        const std::size_t owned_limit = audit.owned.size();
        for (std::size_t idx = 0; idx < owned_limit; ++idx) {
            const std::size_t id = audit.owned[idx];
            if (id == invalid || !world.present(id)) continue;
            const Item item = world.item(id);
            if (item.kind != ItemKind::track || item.shape.count < 2) continue;
            const Point p0 = item.shape.core[0], p1 = item.shape.core[1];
            if (p0 == p1) continue;
            const Nm r = item.shape.radius;
            const bool is_coupled = audit.coupled_ids.count(id) != 0;
            for (std::size_t end_idx = 0; end_idx < 2; ++end_idx) {
                if (!world.present(id)) break;
                const Point end_pt = end_idx == 0 ? p0 : p1;
                const Point other_pt = end_idx == 0 ? p1 : p0;
                if (!is_unanchored_deg1(end_pt, id, item.first, item)) continue;
                bool fixed_end = false;
                struct WeldCand {
                    Point target{};
                    double dist = 0.0;
                    bool is_vertex = false;
                };
                std::vector<WeldCand> weld_cands;
                const Item weld_probe{ItemKind::track, audit.net, item.first, item.first, disc(end_pt, weld_tol), 0, item.owner, 0, item.sense, 0};
                for (const std::size_t oid : world.meeting(weld_probe)) {
                    if (oid == id || !world.present(oid)) continue;
                    const Item& o = world.item(oid);
                    if (o.kind != ItemKind::track || o.net != audit.net || o.first != item.first || !NetAudit::compatible(item, o) || o.shape.count < 2) continue;
                    const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
                    if (q0 == q1) continue;
                    const bool on_interior = segment_distance(end_pt, q0, q1) == 0.0;
                    const Point proj = project_along_leg(q0, q1, end_pt, false);
                    const double dp = length_of(end_pt, proj);
                    bool added_q0 = false, added_q1 = false;
                    for (std::size_t qi = 0; qi < 2; ++qi) {
                        const Point q = qi == 0 ? q0 : q1;
                        const double d = length_of(end_pt, q);
                        if (d > 0.0 && (d <= static_cast<double>(weld_tol) || ((on_interior || dp <= 1.0) && d < split_gap))) {
                            weld_cands.push_back({q, d, true});
                            if (qi == 0) added_q0 = true;
                            else added_q1 = true;
                        }
                    }
                    if (dp > 0.0 && dp <= static_cast<double>(weld_tol)) {
                        const double d0 = length_of(proj, q0), d1 = length_of(proj, q1);
                        if (d0 <= static_cast<double>(weld_tol)) {
                            if (!added_q0 && q0 != end_pt) weld_cands.push_back({q0, length_of(end_pt, q0), true});
                        } else if (d1 <= static_cast<double>(weld_tol)) {
                            if (!added_q1 && q1 != end_pt) weld_cands.push_back({q1, length_of(end_pt, q1), true});
                        } else if (dp > 1.0 || (d0 >= split_gap && d1 >= split_gap)) {
                            weld_cands.push_back({proj, dp, false});
                        }
                    }
                }
                std::sort(weld_cands.begin(), weld_cands.end(), [](const WeldCand& a, const WeldCand& b) {
                    if (a.is_vertex != b.is_vertex) return a.is_vertex;
                    return a.dist < b.dist;
                });
                for (const WeldCand& wc : weld_cands) {
                    if (other_pt == wc.target) {
                        if (!is_coupled) {
                            const std::size_t mark = world.mark();
                            world.remove(id);
                            if (audit.net_sound_for({id})) {
                                gone.insert(id);
                                audit.owned[idx] = invalid;
                                ++net_fixed;
                                state_changed = true;
                                fixed_end = true;
                                break;
                            }
                            world.rollback(mark);
                        }
                        continue;
                    }
                    const bool ok_other = no_acute_vertex(other_pt, wc.target, item.first, item, id);
                    const bool ok_target = no_acute_vertex(wc.target, other_pt, item.first, item, id);
                    if ((!is_coupled || cross128(other_pt, end_pt, wc.target) == 0) &&
                        ok_other && ok_target &&
                        commit_patch(id, idx, item, true, {{other_pt, wc.target}})) {
                        fixed_end = true;
                        break;
                    }
                    if (!ok_target) {
                        const Item v_probe{ItemKind::track, audit.net, item.first, item.first, disc(wc.target, 0), 0, item.owner, 0, item.sense, 0};
                        for (const std::size_t oid : world.meeting(v_probe)) {
                            if (oid == id || !world.present(oid)) continue;
                            const Item& o = world.item(oid);
                            if (o.kind != ItemKind::track || o.net != audit.net || o.first != item.first || !NetAudit::compatible(item, o) || o.shape.count < 2) continue;
                            const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
                            if (q0 == q1 || (q0 != wc.target && q1 != wc.target)) continue;
                            const Point q_other = q0 == wc.target ? q1 : q0;
                            if (cross128(wc.target, other_pt, q_other) == 0 || dot128(wc.target, other_pt, wc.target, q_other) <= 0) continue;
                            if (q_other == other_pt || dot128(q_other, other_pt, q_other, wc.target) > 0) continue;
                            if ((!is_coupled || cross128(other_pt, end_pt, q_other) == 0) &&
                                no_acute_vertex(other_pt, q_other, item.first, item, id) &&
                                no_acute_vertex(q_other, other_pt, item.first, item, id) &&
                                commit_patch(id, idx, item, true, {{other_pt, q_other}})) {
                                fixed_end = true;
                                break;
                            }
                        }
                        if (fixed_end) break;
                    }
                    if (dot128(other_pt, end_pt, end_pt, wc.target) >= 0 &&
                        no_acute_vertex(wc.target, end_pt, item.first, item, id) &&
                        commit_patch(id, idx, item, false, {{end_pt, wc.target}})) {
                        fixed_end = true;
                        break;
                    }
                }
                if (fixed_end) {
                    if (!world.present(id)) break;
                    continue;
                }
                const Nm graze_tol = std::max(graze_tol_base, r);
                const Item pad_probe{ItemKind::track, audit.net, item.first, item.first, disc(end_pt, graze_tol), 0, item.owner, 0, item.sense, 0};
                struct PadCand {
                    std::size_t pid = 0;
                    double dist = 0.0;
                };
                std::vector<PadCand> pad_cands;
                for (const std::size_t pid : world.meeting(pad_probe)) {
                    if (!world.present(pid)) continue;
                    const Item& p = world.item(pid);
                    if (p.kind != ItemKind::pad || p.net != audit.net || p.first > item.first || item.first > p.last) continue;
                    if (!touching(disc(end_pt, graze_tol), p.shape)) continue;
                    pad_cands.push_back({pid, length_of(end_pt, centre_of(p))});
                }
                std::sort(pad_cands.begin(), pad_cands.end(), [](const PadCand& a, const PadCand& b) { return a.dist < b.dist; });
                for (const PadCand& pc : pad_cands) {
                    const Item& p = world.item(pc.pid);
                    const Point pad_c = centre_of(p);
                    const Box pb = p.shape.bound();
                    const Nm half_x = std::max<Nm>(1, (pb.x1 - pb.x0) / 2);
                    const Nm half_y = std::max<Nm>(1, (pb.y1 - pb.y0) / 2);
                    const Nm inset_x = std::min(half_x, inset_margin);
                    const Nm inset_y = std::min(half_y, inset_margin);
                    const Point clamped{std::clamp(end_pt.x, pb.x0 + inset_x, pb.x1 - inset_x), std::clamp(end_pt.y, pb.y0 + inset_y, pb.y1 - inset_y)};
                    std::vector<Point> targets;
                    const auto add_target = [&](Point pt) {
                        if (!touching(disc(pt, 0), p.shape)) return;
                        if (std::find(targets.begin(), targets.end(), pt) == targets.end()) targets.push_back(pt);
                    };
                    add_target(pad_c);
                    add_target(clamped);
                    const double d_c = length_of(end_pt, pad_c);
                    if (d_c > 0.0) {
                        double lo = 0.0, hi = 1.0;
                        while ((hi - lo) * d_c > 1.0) {
                            const double mid = (lo + hi) / 2.0;
                            if (mid <= lo || mid >= hi) break;
                            const Point probe_pt{end_pt.x + static_cast<Nm>(std::llround(mid * static_cast<double>(pad_c.x - end_pt.x))),
                                                 end_pt.y + static_cast<Nm>(std::llround(mid * static_cast<double>(pad_c.y - end_pt.y)))};
                            if (touching(disc(probe_pt, 0), p.shape)) hi = mid;
                            else lo = mid;
                        }
                        const double step_in = std::min(static_cast<double>(std::min(half_x, half_y)), static_cast<double>(inset_margin));
                        const double t_in = std::min(1.0, hi + step_in / d_c);
                        const Point ray_inset{end_pt.x + static_cast<Nm>(std::llround(t_in * static_cast<double>(pad_c.x - end_pt.x))),
                                              end_pt.y + static_cast<Nm>(std::llround(t_in * static_cast<double>(pad_c.y - end_pt.y)))};
                        add_target(ray_inset);
                    }
                    bool snapped_pad = false;
                    for (const Point target : targets) {
                        if (other_pt != target && cross128(other_pt, end_pt, target) == 0 &&
                            dot128(other_pt, end_pt, other_pt, target) > 0 &&
                            no_acute_segs({{other_pt, target}}, item.first, item, id) &&
                            commit_patch(id, idx, item, true, {{other_pt, target}})) {
                            snapped_pad = true;
                            break;
                        }
                        for (const std::vector<Point>& pts : octilinear_paths(end_pt, target)) {
                            if (pts.size() < 2 || dot128(other_pt, end_pt, end_pt, pts[1]) < 0) continue;
                            std::vector<std::pair<Point, Point>> segs;
                            for (std::size_t k = 0; k + 1 < pts.size(); ++k) segs.emplace_back(pts[k], pts[k + 1]);
                            if (no_acute_segs(segs, item.first, item, id) && commit_patch(id, idx, item, false, segs)) {
                                snapped_pad = true;
                                break;
                            }
                        }
                        if (snapped_pad) break;
                        if (dot128(other_pt, end_pt, end_pt, target) >= 0 &&
                            no_acute_segs({{end_pt, target}}, item.first, item, id) &&
                            commit_patch(id, idx, item, false, {{end_pt, target}})) {
                            snapped_pad = true;
                            break;
                        }
                        if (!is_coupled && other_pt != target && dot128(other_pt, end_pt, other_pt, target) > 0 &&
                            no_acute_segs({{other_pt, target}}, item.first, item, id) &&
                            commit_patch(id, idx, item, true, {{other_pt, target}})) {
                            snapped_pad = true;
                            break;
                        }
                        if (dot128(other_pt, end_pt, end_pt, target) < 0) {
                            if (const std::optional<Point> proj = project_strict_inside(other_pt, end_pt, target)) {
                                if (dot128(other_pt, *proj, *proj, target) >= 0 &&
                                    no_acute_segs({{other_pt, *proj}, {*proj, target}}, item.first, item, id) &&
                                    commit_patch(id, idx, item, true, {{other_pt, *proj}, {*proj, target}})) {
                                    snapped_pad = true;
                                    break;
                                }
                            }
                        }
                    }
                    if (snapped_pad) {
                        fixed_end = true;
                        break;
                    }
                }
                if (fixed_end) {
                    if (!world.present(id)) break;
                    continue;
                }
                if (!item.sense) {
                    struct KissCand {
                        Point target{};
                        double dist = 0.0;
                        bool is_vertex = false;
                        Point q0{};
                        Point q1{};
                        Nm other_r = 0;
                    };
                    std::vector<KissCand> kiss_cands;
                    const Item kiss_probe{ItemKind::track, audit.net, item.first, item.first, disc(end_pt, r + weld_tol), 0, item.owner, 0, item.sense, 0};
                    for (const std::size_t oid : world.meeting(kiss_probe)) {
                        if (oid == id || !world.present(oid)) continue;
                        const Item& o = world.item(oid);
                        if (o.kind != ItemKind::track || o.net != audit.net || o.first != item.first || o.sense || o.shape.count < 2) continue;
                        const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
                        if (q0 == q1) continue;
                        const Point proj = project_along_leg(q0, q1, end_pt, false);
                        const double dp = length_of(end_pt, proj);
                        const double max_d = static_cast<double>(r + o.shape.radius) + static_cast<double>(weld_tol);
                        if (dp <= 0.0 || dp > max_d) continue;
                        const double d0 = length_of(proj, q0), d1 = length_of(proj, q1);
                        if (d0 <= static_cast<double>(weld_tol)) kiss_cands.push_back({q0, length_of(end_pt, q0), true, q0, q1, o.shape.radius});
                        else if (d1 <= static_cast<double>(weld_tol)) kiss_cands.push_back({q1, length_of(end_pt, q1), true, q0, q1, o.shape.radius});
                        else kiss_cands.push_back({proj, dp, false, q0, q1, o.shape.radius});
                    }
                    std::sort(kiss_cands.begin(), kiss_cands.end(), [](const KissCand& a, const KissCand& b) {
                        if (a.is_vertex != b.is_vertex) return a.is_vertex;
                        return a.dist < b.dist;
                    });
                    const auto kiss_angle_ok = [&](Point vertex, Point a, Point b) {
                        if (vertex == a || vertex == b) return true;
                        const __int128 d128 = dot128(vertex, a, vertex, b);
                        if (d128 <= 0) return true;
                        return static_cast<double>(d128) <= t_junction_max_cos.value * length_of(vertex, a) * length_of(vertex, b);
                    };
                    const auto no_acute_kiss_vertex = [&](Point vertex, Point next_pt, std::size_t layer, const Item& ref_item, std::size_t ig) {
                        if (vertex == next_pt) return true;
                        const Item probe{ItemKind::track, audit.net, layer, layer, disc(vertex, 0), 0, ref_item.owner, 0, ref_item.sense, 0};
                        for (const std::size_t oid : world.meeting(probe)) {
                            if (oid == ig || !world.present(oid)) continue;
                            const Item& o = world.item(oid);
                            if (o.kind != ItemKind::track || o.net != audit.net || o.first != layer || !NetAudit::compatible(ref_item, o) || o.shape.count < 2) continue;
                            const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
                            if (q0 == q1) continue;
                            if (q0 == vertex || q1 == vertex) {
                                const Point q_other = q0 == vertex ? q1 : q0;
                                if (!kiss_angle_ok(vertex, next_pt, q_other)) return false;
                            }
                        }
                        return true;
                    };
                    for (const KissCand& kc : kiss_cands) {
                        if (kc.target != end_pt) {
                            if (dot128(other_pt, end_pt, end_pt, kc.target) >= 0 &&
                                no_acute_kiss_vertex(kc.target, end_pt, item.first, item, id) &&
                                (kc.is_vertex || (kiss_angle_ok(kc.target, end_pt, kc.q0) &&
                                                  kiss_angle_ok(kc.target, end_pt, kc.q1))) &&
                                commit_patch(id, idx, item, false, {{end_pt, kc.target}}, true)) {
                                fixed_end = true;
                                break;
                            }
                            if (other_pt != kc.target && (!is_coupled || cross128(other_pt, end_pt, kc.target) == 0) &&
                                no_acute_kiss_vertex(other_pt, kc.target, item.first, item, id) &&
                                no_acute_kiss_vertex(kc.target, other_pt, item.first, item, id) &&
                                (kc.is_vertex || (kiss_angle_ok(kc.target, other_pt, kc.q0) &&
                                                  kiss_angle_ok(kc.target, other_pt, kc.q1))) &&
                                commit_patch(id, idx, item, true, {{other_pt, kc.target}}, true)) {
                                fixed_end = true;
                                break;
                            }
                            if (!is_coupled && dot128(other_pt, end_pt, end_pt, kc.target) < 0) {
                                if (const std::optional<Point> proj_seg = project_strict_inside(other_pt, end_pt, kc.target)) {
                                    if (dot128(other_pt, *proj_seg, *proj_seg, kc.target) >= 0 &&
                                        no_acute_kiss_vertex(other_pt, *proj_seg, item.first, item, id) &&
                                        no_acute_kiss_vertex(kc.target, *proj_seg, item.first, item, id) &&
                                        (kc.is_vertex || (kiss_angle_ok(kc.target, *proj_seg, kc.q0) &&
                                                          kiss_angle_ok(kc.target, *proj_seg, kc.q1))) &&
                                        commit_patch(id, idx, item, true, {{other_pt, *proj_seg}, {*proj_seg, kc.target}}, true)) {
                                        fixed_end = true;
                                        break;
                                    }
                                }
                            }
                            if (!is_coupled) {
                                const double dx_u = static_cast<double>(other_pt.x - end_pt.x);
                                const double dy_u = static_cast<double>(other_pt.y - end_pt.y);
                                const double seg_len = std::hypot(dx_u, dy_u);
                                const double dp = std::hypot(static_cast<double>(kc.target.x - end_pt.x), static_cast<double>(kc.target.y - end_pt.y));
                                const double min_d = std::max(static_cast<double>(r), dp);
                                const double max_d = std::min(seg_len - static_cast<double>(r), min_d * kiss_pullback_max_mult.value);
                                if (seg_len > 2.0 * static_cast<double>(r) && max_d >= min_d) {
                                    const double ux = dx_u / seg_len;
                                    const double uy = dy_u / seg_len;
                                    const std::size_t n_steps = static_cast<std::size_t>(kiss_pullback_steps.value);
                                    for (std::size_t step = 0; step < n_steps; ++step) {
                                        const double d = n_steps <= 1 ? min_d : min_d + (max_d - min_d) * static_cast<double>(step) / static_cast<double>(n_steps - 1);
                                        if (d >= seg_len - static_cast<double>(r)) break;
                                        const Point mid{end_pt.x + static_cast<Nm>(std::llround(d * ux)),
                                                        end_pt.y + static_cast<Nm>(std::llround(d * uy))};
                                        if (mid == other_pt || mid == end_pt || mid == kc.target) continue;
                                        if (dot128(end_pt, mid, mid, other_pt) <= 0) continue;
                                        if (dot128(other_pt, mid, mid, kc.target) >= 0 &&
                                            no_acute_kiss_vertex(other_pt, mid, item.first, item, id) &&
                                            no_acute_kiss_vertex(kc.target, mid, item.first, item, id) &&
                                            (kc.is_vertex || (kiss_angle_ok(kc.target, mid, kc.q0) &&
                                                              kiss_angle_ok(kc.target, mid, kc.q1))) &&
                                            commit_patch(id, idx, item, true, {{other_pt, mid}, {mid, kc.target}}, true)) {
                                            fixed_end = true;
                                            break;
                                        }
                                    }
                                    if (fixed_end) break;
                                }
                            }
                        }
                        const double ep_reach = 2.0 * static_cast<double>(r + kc.other_r);
                        for (const Point ep : {kc.q0, kc.q1}) {
                            if (ep == end_pt || ep == kc.target || length_of(end_pt, ep) > ep_reach) continue;
                            const auto try_ep_segs = [&](const std::vector<std::pair<Point, Point>>& segs) {
                                if (segs.empty()) return false;
                                if (dot128(other_pt, end_pt, end_pt, segs.front().second) < 0) return false;
                                if (!no_acute_kiss_vertex(segs.back().second, segs.back().first, item.first, item, id)) return false;
                                return commit_patch(id, idx, item, false, segs, true);
                            };
                            for (const std::vector<Point>& pts : octilinear_paths(end_pt, ep)) {
                                if (pts.size() < 2) continue;
                                std::vector<std::pair<Point, Point>> segs;
                                for (std::size_t k = 0; k + 1 < pts.size(); ++k) segs.emplace_back(pts[k], pts[k + 1]);
                                if (try_ep_segs(segs)) {
                                    fixed_end = true;
                                    break;
                                }
                            }
                            if (!fixed_end && !is_octilinear(end_pt, ep) && try_ep_segs({{end_pt, ep}})) {
                                fixed_end = true;
                            }
                            if (fixed_end) break;
                        }
                        if (fixed_end) break;
                    }
                    if (fixed_end && !world.present(id)) break;
                }
            }
        }
        for (bool again = true; again;) {
            again = false;
            struct HairpinVertex {
                Point pt{};
                std::vector<std::tuple<std::size_t, std::size_t, Point>> legs;
            };
            std::map<std::size_t, std::vector<HairpinVertex>> layer_vertices;
            const Nm v_tol = static_cast<Nm>(hairpin_vertex_tol.value);
            const auto add_leg = [&](std::size_t layer, Point endpoint, Point other, std::size_t id, std::size_t slot) {
                std::vector<HairpinVertex>& verts = layer_vertices[layer];
                for (HairpinVertex& hv : verts) {
                    if (std::abs(hv.pt.x - endpoint.x) <= v_tol && std::abs(hv.pt.y - endpoint.y) <= v_tol) {
                        hv.legs.emplace_back(id, slot, other);
                        return;
                    }
                }
                verts.push_back({endpoint, {{id, slot, other}}});
            };
            for (std::size_t slot = 0; slot < audit.owned.size(); ++slot) {
                const std::size_t id = audit.owned[slot];
                if (id == invalid || !world.present(id) || audit.coupled_ids.count(id) != 0) continue;
                const Item& it = world.item(id);
                if (it.kind != ItemKind::track || it.shape.count < 2) continue;
                const Point p0 = it.shape.core[0], p1 = it.shape.core[1];
                if (p0 == p1) continue;
                add_leg(it.first, p0, p1, id, slot);
                add_leg(it.first, p1, p0, id, slot);
            }
            for (const auto& [layer, verts] : layer_vertices) {
                for (const HairpinVertex& hv : verts) {
                    if (hv.legs.size() != 2) continue;
                    const Point V = hv.pt;
                    const auto [id1, slot1, A] = hv.legs[0];
                    const auto [id2, slot2, B] = hv.legs[1];
                    if (id1 == id2 || !world.present(id1) || !world.present(id2)) continue;
                    const Item v_probe{ItemKind::track, audit.net, layer, layer, disc(V, v_tol), 0, {}, 0, false, 0};
                    bool clean_vertex = true;
                    for (const std::size_t qid : world.meeting(v_probe)) {
                        if (qid == id1 || qid == id2 || !world.present(qid)) continue;
                        const Item& q = world.item(qid);
                        if (q.net != audit.net || q.kind == ItemKind::keepout || q.first > layer || layer > q.last) continue;
                        if ((q.kind == ItemKind::pad || q.kind == ItemKind::via) && touching(disc(V, v_tol), q.shape)) {
                            clean_vertex = false;
                            break;
                        }
                        if (q.kind == ItemKind::track && touching(disc(V, v_tol), q.shape)) {
                            clean_vertex = false;
                            break;
                        }
                    }
                    if (!clean_vertex) continue;
                    const Item seg1 = world.item(id1);
                    const Item seg2 = world.item(id2);
                    if (!NetAudit::compatible(seg1, seg2)) continue;
                    if (A == V || B == V || A == B) continue;
                    const __int128 d128 = dot128(V, A, V, B);
                    if (d128 <= 0) continue;
                    const double len_a = length_of(V, A);
                    const double len_b = length_of(V, B);
                    if (len_a <= 0.0 || len_b <= 0.0) continue;
                    if (static_cast<double>(d128) <= acute_hairpin_min_cos.value * len_a * len_b) continue;
                    const std::size_t mark = world.mark();
                    Item seg_ab = seg1;
                    seg_ab.shape = capsule(A, B, std::min(seg1.shape.radius, seg2.shape.radius));
                    world.remove(id1);
                    world.remove(id2);
                    if (within(seg_ab.shape, board.outline, board.rules.edge_clearance) &&
                        !world.conflict(seg_ab) &&
                        !track_crosses_split(board, seg_ab) &&
                        no_acute_vertex(A, B, layer, seg_ab, invalid) &&
                        no_acute_vertex(B, A, layer, seg_ab, invalid)) {
                        const std::size_t nid = world.add(seg_ab);
                        if (world.pour_holds(audit.net) && audit.net_sound_for({id1, id2, nid})) {
                            audit.inherit_terms(id1, {nid});
                            audit.inherit_terms(id2, {nid});
                            replaced[id1] = {nid};
                            replaced[id2] = {nid};
                            audit.owned[slot1] = invalid;
                            audit.owned[slot2] = invalid;
                            audit.owned.push_back(nid);
                            ++net_fixed;
                            state_changed = true;
                            again = true;
                            continue;
                        }
                    }
                    world.rollback(mark);
                }
            }
        }
        if (state_changed) {
            if (audit.net_sound()) {
                audit.finish(replaced, gone, extra_items);
                total_fixed += net_fixed;
                if (changed) (*changed)[s_idx] = 1;
            } else {
                world.rollback(net_mark);
            }
        }
    }
    return total_fixed;
}

std::size_t prune_dangling(World& world, std::vector<State>& states, const std::vector<char>* filter, std::vector<char>* changed) {
    const Board& board = world.board();
    const std::size_t invalid = std::numeric_limits<std::size_t>::max();
    std::size_t total_pruned = 0;
    for (std::size_t s_idx = 0; s_idx < states.size(); ++s_idx) {
        if (filter && !(*filter)[s_idx]) continue;
        State& state = states[s_idx];
        if (state.job.terminals.empty()) continue;
        NetAudit audit(world, state);
        if (audit.owned.empty()) continue;
        const int net = audit.net;
        const std::size_t net_mark = world.mark();
        std::size_t net_pruned = 0;
        std::set<std::size_t> gone;
        std::map<std::size_t, std::vector<std::size_t>> replaced;
        std::vector<std::size_t> added_bridges;
        bool state_changed = false;
        for (bool again = true; again;) {
            again = false;
            const std::size_t owned_limit = audit.owned.size();
            for (std::size_t idx = 0; idx < owned_limit; ++idx) {
                const std::size_t id = audit.owned[idx];
                if (id == invalid || !world.present(id)) continue;
                const bool is_coupled_item = audit.coupled_ids.count(id) != 0;
                const Item item = world.item(id);
                if (item.kind == ItemKind::via) {
                    std::set<std::size_t> layers_hit;
                    if (!item.sense)
                        for (std::size_t layer = item.first; layer <= item.last; ++layer)
                            if (board.rules.layers[layer].kind == LayerKind::plane && board.rules.layers[layer].carries(net) &&
                                board.rules.layers[layer].holds(net, item.shape.core[0], item.shape.radius, world.plane(layer)))
                                layers_hit.insert(layer);
                    const std::vector<std::size_t> met = world.meeting(item);
                    for (const std::size_t other_id : met) {
                        if (other_id == id) continue;
                        const Item& other = world.item(other_id);
                        if (other.net != net || other.kind == ItemKind::keepout || !NetAudit::compatible(item, other)) continue;
                        for (std::size_t layer = std::max(item.first, other.first); layer <= std::min(item.last, other.last); ++layer) layers_hit.insert(layer);
                    }
                    if (layers_hit.size() > 1) continue;
                    const std::size_t mark = world.mark();
                    world.remove(id);
                    if (audit.net_sound_for({id})) {
                        audit.coupled_ids.erase(id);
                        gone.insert(id);
                        audit.owned[idx] = invalid;
                        ++net_pruned;
                        again = true;
                        state_changed = true;
                        continue;
                    }
                    world.rollback(mark);
                    if (is_coupled_item) continue;
                    if (layers_hit.size() == 1 && board.rules.layers[*layers_hit.begin()].kind == LayerKind::signal) {
                        const std::size_t on = *layers_hit.begin();
                        const Point c = item.shape.core[0];
                        std::vector<Item> bridges;
                        for (const std::size_t other_id : met) {
                            if (other_id == id) continue;
                            const Item& other = world.item(other_id);
                            if (other.net != net || other.kind == ItemKind::keepout || !NetAudit::compatible(item, other) || other.first > on || on > other.last) continue;
                            Point pt = centre_of(other);
                            Nm rad = std::min(item.shape.radius, (audit.entry.track + 1) / 2);
                            if (other.kind == ItemKind::track && other.shape.count >= 2) {
                                pt = length_of(c, other.shape.core[0]) <= length_of(c, other.shape.core[1]) ? other.shape.core[0] : other.shape.core[1];
                                rad = std::min(item.shape.radius, other.shape.radius);
                            }
                            rad = std::max(rad, (stub_floor_width(board, audit.entry) + 1) / 2);
                            if (pt == c) continue;
                            Item bridge{ItemKind::track, net, on, on, capsule(c, pt, rad), 0, item.owner, 0, item.sense, 0};
                            bridges.push_back(bridge);
                        }
                        if (!bridges.empty()) {
                            const std::size_t bridge_mark = world.mark();
                            world.remove(id);
                            bool ok = true;
                            std::vector<std::size_t> laid;
                            for (const Item& bridge : bridges) {
                                if (!within(bridge.shape, board.outline, board.rules.edge_clearance) || world.conflict(bridge) || track_crosses_split(board, bridge)) {
                                    ok = false;
                                    break;
                                }
                                laid.push_back(world.add(bridge));
                            }
                            std::vector<std::size_t> affected{id};
                            affected.insert(affected.end(), laid.begin(), laid.end());
                            if (ok && audit.net_sound_for(affected)) {
                                audit.inherit_terms(id, laid);
                                gone.insert(id);
                                audit.owned[idx] = invalid;
                                for (const std::size_t bid : laid) {
                                    added_bridges.push_back(bid);
                                    audit.owned.push_back(bid);
                                }
                                ++net_pruned;
                                again = true;
                                state_changed = true;
                                continue;
                            }
                            world.rollback(bridge_mark);
                        }
                    }
                    continue;
                }
                if (item.kind != ItemKind::track || item.shape.count < 2) continue;
                const Point p0 = item.shape.core[0], p1 = item.shape.core[1];
                const std::vector<std::size_t> neighbors = world.meeting(item);
                bool stacked_dup = false;
                if (!is_coupled_item) {
                    for (const std::size_t other_id : neighbors) {
                        if (other_id == id) continue;
                        const Item& other = world.item(other_id);
                        if (other.kind != ItemKind::track || other.net != net || other.first != item.first || !NetAudit::compatible(item, other) || other.shape.count < 2) continue;
                        const Point q0 = other.shape.core[0], q1 = other.shape.core[1];
                        const Shape other_line = capsule(q0, q1, 0);
                        if (!touching(disc(p0, 1), other_line) || !touching(disc(p1, 1), other_line)) continue;
                        const bool col = cross128(q0, q1, p0) == 0 && cross128(q0, q1, p1) == 0;
                        const Shape item_line = capsule(p0, p1, 0);
                        if (other.shape.radius >= item.shape.radius || (col && !(touching(disc(q0, 1), item_line) && touching(disc(q1, 1), item_line)))) {
                            stacked_dup = true;
                            break;
                        }
                    }
                }
                if (stacked_dup) {
                    const std::size_t mark = world.mark();
                    world.remove(id);
                    if (audit.net_sound_for({id})) {
                        gone.insert(id);
                        audit.owned[idx] = invalid;
                        ++net_pruned;
                        again = true;
                        state_changed = true;
                        continue;
                    }
                    world.rollback(mark);
                }
                std::size_t total_compat = 0;
                for (const std::size_t other_id : neighbors) {
                    if (other_id == id) continue;
                    const Item& other = world.item(other_id);
                    if (other.net == net && other.kind != ItemKind::keepout && NetAudit::compatible(item, other) && other.first <= item.first && item.first <= other.last) ++total_compat;
                }
                const auto anchors_at = [&](Point end) {
                    std::vector<std::size_t> hits;
                    if (!item.sense && board.rules.layers[item.first].kind == LayerKind::plane && board.rules.layers[item.first].carries(net) &&
                        board.rules.layers[item.first].holds(net, end, item.shape.radius, world.plane(item.first)))
                        hits.push_back(invalid);
                    const Shape tip = disc(end, 0);
                    const Shape line_tip = disc(end, 1);
                    for (const std::size_t other_id : neighbors) {
                        if (other_id == id) continue;
                        const Item& other = world.item(other_id);
                        if (other.net != net || other.kind == ItemKind::keepout || !NetAudit::compatible(item, other)) continue;
                        if (other.first > item.first || item.first > other.last) continue;
                        if (other.kind == ItemKind::track && other.shape.count >= 2) {
                            if (touching(line_tip, capsule(other.shape.core[0], other.shape.core[1], 0))) hits.push_back(other_id);
                        } else if (other.kind == ItemKind::via) {
                            if (end == other.shape.core[0] || (total_compat == 1 && touching(tip, other.shape))) hits.push_back(other_id);
                        } else if (touching(tip, other.shape)) {
                            hits.push_back(other_id);
                        }
                    }
                    return hits;
                };
                const auto has_unique = [](const std::vector<std::size_t>& mine, const std::vector<std::size_t>& theirs) {
                    return std::any_of(mine.begin(), mine.end(), [&](std::size_t x) { return std::find(theirs.begin(), theirs.end(), x) == theirs.end(); });
                };
                const std::vector<std::size_t> a0_set = anchors_at(p0), a1_set = anchors_at(p1);
                const bool a0 = has_unique(a0_set, a1_set), a1 = has_unique(a1_set, a0_set);
                if (a0 && a1) continue;
                const std::size_t mark = world.mark();
                world.remove(id);
                if (audit.net_sound_for({id})) {
                    audit.coupled_ids.erase(id);
                    gone.insert(id);
                    audit.owned[idx] = invalid;
                    ++net_pruned;
                    again = true;
                    state_changed = true;
                    continue;
                }
                world.rollback(mark);
                const double dx = static_cast<double>(p1.x - p0.x), dy = static_cast<double>(p1.y - p0.y);
                const double len2 = dx * dx + dy * dy;
                if (len2 <= 0) continue;
                double min_t = 1.0, max_t = 0.0;
                bool has_junction = false;
                std::vector<double> pad_via_ts;
                const auto record_t = [&](double t) {
                    t = std::clamp(t, 0.0, 1.0);
                    if (!has_junction) {
                        min_t = max_t = t;
                        has_junction = true;
                    } else {
                        min_t = std::min(min_t, t);
                        max_t = std::max(max_t, t);
                    }
                };
                const auto project_t = [&](Point pt) {
                    return (static_cast<double>(pt.x - p0.x) * dx + static_cast<double>(pt.y - p0.y) * dy) / len2;
                };
                if (!item.sense && board.rules.layers[item.first].kind == LayerKind::plane && board.rules.layers[item.first].carries(net)) {
                    if (board.rules.layers[item.first].holds(net, p0, item.shape.radius, world.plane(item.first))) record_t(0.0);
                    if (board.rules.layers[item.first].holds(net, p1, item.shape.radius, world.plane(item.first))) record_t(1.0);
                }
                if (a0) record_t(0.0);
                if (a1) record_t(1.0);
                const __int128 rx = static_cast<__int128>(p1.x) - p0.x;
                const __int128 ry = static_cast<__int128>(p1.y) - p0.y;
                for (const std::size_t other_id : neighbors) {
                    if (other_id == id) continue;
                    const Item& other = world.item(other_id);
                    if (other.net != net || other.kind == ItemKind::keepout || !NetAudit::compatible(item, other) || other.first > item.first || item.first > other.last) continue;
                    if (other.kind == ItemKind::track && other.shape.count >= 2) {
                        const Point q0 = other.shape.core[0], q1 = other.shape.core[1];
                        for (std::size_t c = 0; c < 2; ++c)
                            if (touching(disc(other.shape.core[c], other.shape.radius), item.shape)) record_t(project_t(other.shape.core[c]));
                        const __int128 sx = static_cast<__int128>(q1.x) - q0.x;
                        const __int128 sy = static_cast<__int128>(q1.y) - q0.y;
                        const __int128 qpx = static_cast<__int128>(q0.x) - p0.x;
                        const __int128 qpy = static_cast<__int128>(q0.y) - p0.y;
                        const __int128 denom = rx * sy - ry * sx;
                        const __int128 num_t = qpx * sy - qpy * sx;
                        const __int128 num_u = qpx * ry - qpy * rx;
                        if (denom != 0) {
                            const bool u_ok = denom > 0 ? (num_u >= 0 && num_u <= denom) : (num_u <= 0 && num_u >= denom);
                            const bool t_ok = denom > 0 ? (num_t > 0 && num_t < denom) : (num_t < 0 && num_t > denom);
                            if (u_ok && t_ok) record_t(static_cast<double>(num_t) / static_cast<double>(denom));
                        } else if (num_u == 0) {
                            const double t0 = project_t(q0), t1 = project_t(q1);
                            if (std::max(t0, t1) >= 0.0 && std::min(t0, t1) <= 1.0) {
                                record_t(t0);
                                record_t(t1);
                            }
                        }
                    } else {
                        const double t_pv = std::clamp(project_t(centre_of(other)), 0.0, 1.0);
                        record_t(t_pv);
                        if (t_pv > 0.0 && t_pv < 1.0) pad_via_ts.push_back(t_pv);
                    }
                }
                if (!has_junction) continue;
                const double t_lo = a0 ? 0.0 : min_t;
                const double t_hi = a1 ? 1.0 : max_t;
                if (pad_via_ts.empty() && (t_lo >= t_hi || (t_lo <= 0.0 && t_hi >= 1.0))) continue;
                const auto cut_pt = [&](double t) {
                    return Point{p0.x + static_cast<Nm>(std::llround(t * dx)), p0.y + static_cast<Nm>(std::llround(t * dy))};
                };
                const double old_len = length_of(p0, p1);
                std::vector<std::pair<Point, Point>> trim_tries;
                if (t_lo < t_hi && !(t_lo <= 0.0 && t_hi >= 1.0)) {
                    const Point cut0 = t_lo <= 0.0 ? p0 : cut_pt(t_lo);
                    const Point cut1 = t_hi >= 1.0 ? p1 : cut_pt(t_hi);
                    trim_tries.emplace_back(cut0, cut1);
                    if (t_lo > 0.0 && t_hi < 1.0) {
                        trim_tries.emplace_back(cut0, p1);
                        trim_tries.emplace_back(p0, cut1);
                    }
                }
                std::sort(pad_via_ts.begin(), pad_via_ts.end());
                const auto add_trim = [&](const std::pair<Point, Point>& cand) {
                    if (std::find(trim_tries.begin(), trim_tries.end(), cand) == trim_tries.end())
                        trim_tries.push_back(cand);
                };
                if (!a1) {
                    for (const double t : pad_via_ts) add_trim({p0, cut_pt(t)});
                }
                if (!a0) {
                    for (auto it = pad_via_ts.rbegin(); it != pad_via_ts.rend(); ++it) add_trim({cut_pt(*it), p1});
                }
                for (const auto& [ca, cb] : trim_tries) {
                    if (ca == cb || old_len - length_of(ca, cb) < constants::sub_micron_seg_limit.value) continue;
                    Item trimmed = item;
                    trimmed.shape = capsule(ca, cb, item.shape.radius);
                    if (!within(trimmed.shape, board.outline, board.rules.edge_clearance) || track_crosses_split(board, trimmed)) continue;
                    const std::size_t trim_mark = world.mark();
                    world.remove(id);
                    if (!world.conflict(trimmed)) {
                        const std::size_t next_id = world.add(trimmed);
                        if (audit.net_sound_for({id, next_id})) {
                            audit.inherit_terms(id, {next_id});
                            if (is_coupled_item) {
                                audit.coupled_ids.erase(id);
                                audit.coupled_ids.insert(next_id);
                            }
                            replaced[id] = {next_id};
                            audit.owned[idx] = next_id;
                            ++net_pruned;
                            again = true;
                            state_changed = true;
                            break;
                        }
                    }
                    world.rollback(trim_mark);
                }
            }
        }
        if (state_changed) {
            if (audit.net_sound()) {
                audit.finish(replaced, gone, added_bridges);
                total_pruned += net_pruned;
                if (changed) (*changed)[s_idx] = 1;
            } else {
                world.rollback(net_mark);
            }
        }
    }
    return total_pruned;
}

}

}
