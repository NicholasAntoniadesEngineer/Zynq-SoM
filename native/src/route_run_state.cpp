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

constexpr NamedConstant small_pad_gang_span{"small_pad_gang_span", 1400000, "nm", "policy",
    "pad span threshold below which a multi-via high-current terminal may escape along outer copper to open board space before transitioning layers with a multi-via bundle"};
constexpr NamedConstant small_pad_escape_reach{"small_pad_escape_reach", 6000000, "nm", "policy",
    "maximum outer-copper escape radius scanned around a small high-current pad to place an open-space multi-via layer-transition bundle"};
constexpr NamedConstant small_pad_escape_sites{"small_pad_escape_sites", 6, "sites", "policy",
    "most spaced open-space multi-via bundle sites tried around a small high-current pad when direct multi-via search is blocked"};
constexpr NamedConstant low_current_tap_amps{"low_current_tap_amps", 0.05, "A", "policy",
    "current threshold below which a single-pin bulk-rail tap may omit bulk trunk width and neck down to power neck floor across narrow pad gaps"};
constexpr NamedConstant hot_loop_bridge_min_track{"hot_loop_bridge_min_track", 250000, "nm", "policy",
    "minimum track width floor for outer-layer hot-loop decoupling capacitor bridges"};
constexpr NamedConstant surface_bridge_max_len{"surface_bridge_max_len", 12000000, "nm", "policy",
    "maximum routed copper length allowed for an outer-layer surface power cluster or hot-loop bridge"};
constexpr NamedConstant surface_bridge_detour_ratio{"surface_bridge_detour_ratio", 2.5, "ratio", "policy",
    "maximum routed-to-Euclidean detour multiplier allowed for an outer-layer surface power bridge"};
constexpr NamedConstant surface_bridge_detour_slack{"surface_bridge_detour_slack", 3000000, "nm", "policy",
    "additive length slack allowed on short outer-layer surface power bridges before rejecting detours"};
constexpr NamedConstant outer_surface_probe_budget{"outer_surface_probe_budget", 25000, "points", "policy",
    "bounded lattice probe budget for preferring outer copper on track-routed bulk rails before falling back to multi-layer routing"};
constexpr NamedConstant small_pad_linear_gang_max{"small_pad_linear_gang_max", 4, "vias", "policy",
    "maximum gang via count for which small-pad escape also tries linear 1xN and Nx1 via-bundle shapes alongside compact grid shapes"};
constexpr NamedConstant gang_anchor_tol{"gang_anchor_tol", 1000, "nm", "geometry",
    "distance tolerance within which minimum-distance non-zero gang offsets are treated as tied when selecting a single anchor spoke"};
[[maybe_unused]] constexpr std::array route_run_state_local_registry{small_pad_gang_span, small_pad_escape_reach, small_pad_escape_sites, low_current_tap_amps, hot_loop_bridge_min_track, surface_bridge_max_len, surface_bridge_detour_ratio, surface_bridge_detour_slack, outer_surface_probe_budget, small_pad_linear_gang_max, gang_anchor_tol};

}

namespace run_detail {

void route_state(World& world, const RunSetup& stated, State& state, std::size_t fixed, std::size_t& opened, bool senses_only, bool multi_via_only) {
    if (state.coupled) return;
    if (senses_only && std::all_of(state.taps.begin(), state.taps.end(), [](const std::vector<std::size_t>& tap) { return tap.empty(); })) return;
    RunSetup setup = stated;
    const Job& job = state.job;
    std::map<int, double> tally;
    std::vector<int> crossers;
    state.outcome.net = job.net;
    state.outcome.failure.clear();
    state.outcome.spent = false;
    state.wall_items.clear();
    state.through.reset();
    if (job.plane) {
        state.outcome.links = job.terminals.size();
        if (state.done.empty()) {
            state.done.assign(job.terminals.size(), 0);
            state.drops.assign(job.terminals.size(), {});
            state.leans.assign(job.terminals.size(), 0);
        }
        const auto with_stubs = [&](std::size_t terminal) {
            std::vector<std::size_t> items = job.terminals[terminal].items;
            items.insert(items.end(), state.stubs[terminal].begin(), state.stubs[terminal].end());
            return items;
        };
        const Board& board = world.board();
        const Net& net_entry = board.nets[static_cast<std::size_t>(job.net)];
        const NetClass& entry = board.rules.classes[net_entry.net_class];
        const bool is_bulk = net_entry.bulk;
        const Nm bulk_min_w = static_cast<Nm>(constants::bulk_rail_min_track.value);
        const std::size_t bulk_min_v = static_cast<std::size_t>(constants::bulk_rail_min_vias.value);
        std::map<std::string, double> part_total_amps;
        const auto part_prefix = [](const std::string& owner) -> std::string {
            const std::size_t dot = owner.find('.');
            return dot == std::string::npos ? owner : owner.substr(0, dot);
        };
        const auto terminal_owner = [&](std::size_t terminal) -> const std::string& {
            for (const std::size_t id : job.terminals[terminal].items) {
                const Item& it = world.item(id);
                if (it.kind == ItemKind::pad && !it.owner.empty()) return it.owner;
            }
            return world.item(job.terminals[terminal].items.front()).owner;
        };
        for (std::size_t t = 0; t < job.terminals.size(); ++t) {
            if (state.amps.empty() || job.terminals[t].items.empty()) continue;
            const std::string ref = part_prefix(terminal_owner(t));
            if (!ref.empty()) part_total_amps[ref] += state.amps[t];
        }
        const auto part_amps_of = [&](std::size_t terminal) -> double {
            const double own = state.amps.empty() ? 0.0 : state.amps[terminal];
            if (job.terminals[terminal].items.empty()) return own;
            const std::string ref = part_prefix(terminal_owner(terminal));
            const auto found = part_total_amps.find(ref);
            return found == part_total_amps.end() ? own : std::max(own, found->second);
        };
        const auto bulk_needs_heavy = [&](std::size_t terminal) -> bool {
            return is_bulk && part_amps_of(terminal) >= constants::power_redundant_via_amps.value;
        };
        const auto sized = [&](std::size_t terminal) {
            SearchSetup drop = setup.search;
            const double amps = state.amps.empty() ? 0 : state.amps[terminal];
            if (bulk_needs_heavy(terminal)) drop.min_track = std::max(drop.min_track, bulk_min_w);
            if (amps > 0) {
                const std::size_t layer = world.item(job.terminals[terminal].items.front()).first;
                drop.amps = amps;
                const Nm here = width_for(amps, board.rules.layers[layer].copper, layer > 0 && layer + 1 < board.rules.layers.size());
                for (std::size_t other = 0; other < board.rules.layers.size(); ++other)
                    if (other != layer && board.routable(job.net, other) &&
                        width_for(amps, board.rules.layers[other].copper, other > 0 && other + 1 < board.rules.layers.size()) > std::max(here, entry.track))
                        drop.surface = true;
            }
            return drop;
        };
        std::vector<std::size_t> tap_order;
        for (std::size_t index = 0; index < job.terminals.size(); ++index)
            if (!setup.drops_alone && !setup.defer_senses && !multi_via_only && !state.done[index] && !state.taps.empty() && !state.taps[index].empty()) tap_order.push_back(index);
        if (setup.defer_senses && !setup.drops_alone && !multi_via_only) {
            std::size_t deferred_taps = 0;
            for (std::size_t index = 0; index < job.terminals.size(); ++index)
                if (!state.done[index] && !state.taps.empty() && !state.taps[index].empty()) ++deferred_taps;
            state.outcome.links -= std::min(state.outcome.links, deferred_taps);
        }
        if (!tap_order.empty()) {
            const auto run_taps = [&](const std::vector<std::size_t>& order, std::vector<std::size_t>& missed) {
                std::size_t count = 0;
                for (const std::size_t index : order) {
                    SearchSetup own = setup.search;
                    own.off_plane = true;
                    own.sense = world.item(job.terminals[index].items.front()).owner;
                    SearchResult found;
                    std::vector<std::size_t> added;
                    if (!lay_admitted(world, own, [&](const SearchSetup& wanted) {
                            SearchResult result = find_path(world, wanted, job.net, with_stubs(index), state.taps[index]);
                            opened += result.opened;
                            return result;
                        }, found, added)) {
                        missed.push_back(index);
                        note_walls(world, found.blockers, fixed, job.net, job.terminals[index].centre, tally, state.wall_items);
                        state.outcome.spent = state.outcome.spent || found.exhausted;
                        state.outcome.failure += (state.outcome.failure.empty() ? "" : "; ") + world.item(job.terminals[index].items.front()).owner + " could not be taken on its own track to " +
                                                 world.item(state.taps[index].front()).owner + ", where it must sense" + spurned_note(found.spurned);
                        continue;
                    }
                    state.done[index] = 1;
                    ++state.outcome.joined;
                    ++count;
                    state.outcome.length += found.path->length;
                    state.outcome.vias += found.path->vias;
                    state.items.insert(state.items.end(), added.begin(), added.end());
                    state.drops[index] = added;
                }
                return count;
            };
            const std::size_t tap_mark = world.mark();
            const std::vector<char> saved_done = state.done;
            const std::vector<std::size_t> saved_items = state.items;
            const std::vector<std::vector<std::size_t>> saved_drops = state.drops;
            const NetOutcome saved_outcome = state.outcome;
            const std::vector<std::size_t> saved_walls = state.wall_items;
            std::vector<std::size_t> missed;
            const std::size_t first_count = run_taps(tap_order, missed);
            if (!missed.empty() && missed.size() < tap_order.size()) {
                std::vector<std::size_t> retry = missed;
                for (const std::size_t index : tap_order)
                    if (std::find(missed.begin(), missed.end(), index) == missed.end()) retry.push_back(index);
                const std::vector<char> best_done = state.done;
                const std::vector<std::size_t> best_items = state.items;
                const std::vector<std::vector<std::size_t>> best_drops = state.drops;
                const NetOutcome best_outcome = state.outcome;
                const std::vector<std::size_t> best_walls = state.wall_items;
                world.rollback(tap_mark);
                state.done = saved_done;
                state.items = saved_items;
                state.drops = saved_drops;
                state.outcome = saved_outcome;
                state.wall_items = saved_walls;
                std::vector<std::size_t> retry_missed;
                const std::size_t second_count = run_taps(retry, retry_missed);
                if (second_count <= first_count) {
                    world.rollback(tap_mark);
                    state.done = saved_done;
                    state.items = saved_items;
                    state.drops = saved_drops;
                    state.outcome = saved_outcome;
                    state.wall_items = saved_walls;
                    std::vector<std::size_t> dummy;
                    run_taps(tap_order, dummy);
                }
            }
        }
        std::vector<char> over_plane(job.terminals.size(), 0);
        std::vector<std::size_t> drop_order(job.terminals.size());
        std::iota(drop_order.begin(), drop_order.end(), std::size_t{0});
        for (std::size_t index = 0; index < job.terminals.size(); ++index) {
            for (const std::size_t id : job.terminals[index].items) {
                const Point c = centre_of(world.item(id));
                for (std::size_t layer = 0; layer < board.rules.layers.size(); ++layer) {
                    const Layer& on = board.rules.layers[layer];
                    if (on.kind == LayerKind::plane && on.carries(job.net) && on.net_at(c, world.plane(layer)) == job.net) {
                        over_plane[index] = 1;
                        break;
                    }
                }
                if (over_plane[index]) break;
            }
        }
        std::stable_sort(drop_order.begin(), drop_order.end(), [&](std::size_t a, std::size_t b) { return over_plane[a] > over_plane[b]; });
        const std::size_t total_stated = total_stated_pads_on_net(board, job.net);
        const auto terminal_signed_amps = [&](std::size_t terminal) -> double {
            double s = 0.0;
            for (const std::size_t id : job.terminals[terminal].items) {
                const Item& pad = world.item(id);
                if (pad.kind != ItemKind::pad || board.taps.count(pad.owner) != 0) continue;
                const auto it = board.pin_current.find(pad.owner);
                if (it == board.pin_current.end()) continue;
                const std::size_t n = std::max<std::size_t>(1, pads_named(board, pad));
                s += it->second / static_cast<double>(n);
            }
            return s;
        };
        const auto cluster_plane_vias = [&](const std::vector<std::size_t>& seeds) -> std::size_t {
            std::size_t count = 0;
            for (const std::size_t id : copper_from(world, job.net, seeds)) {
                const Item& it = world.item(id);
                if ((it.kind == ItemKind::via || (it.kind == ItemKind::pad && it.first != it.last)) && stands_in_own_plane(board, it)) ++count;
            }
            return count;
        };
        const auto build_lean_tree = [&](std::size_t index, bool* has_spare_cluster = nullptr, bool relax_bulk_vias = false, bool allow_under_via = false) {
            const double my_signed = terminal_signed_amps(index);
            const bool need_bulk_vias = bulk_needs_heavy(index);
            const bool enforce_bulk_vias = need_bulk_vias && !relax_bulk_vias;
            std::vector<std::size_t> tree = job.planted;
            bool spare = !job.planted.empty();
            std::map<std::size_t, PlaneClusterStatus> comp_cache;
            for (std::size_t other = 0; other < job.terminals.size(); ++other)
                if (other != index && state.done[other] && (state.taps.empty() || state.taps[other].empty())) {
                    const std::vector<std::size_t> reached = with_stubs(other);
                    if (!allow_under_via && (my_signed != 0.0 || enforce_bulk_vias)) {
                        const std::vector<std::size_t> comp_ids = copper_from(world, job.net, reached);
                        const std::size_t comp_key = comp_ids.empty() ? std::numeric_limits<std::size_t>::max() : comp_ids.front();
                        auto cit = comp_cache.find(comp_key);
                        if (cit == comp_cache.end()) cit = comp_cache.emplace(comp_key, plane_cluster_status(world, job.net, reached)).first;
                        const PlaneClusterStatus& comp = cit->second;
                        if (!comp.planted) {
                            const Nm drill = comp.min_drill > 0 ? comp.min_drill : board.rules.vias[entry.via].drill;
                            const double merged_carried = std::abs(my_signed + comp.signed_amps);
                            const std::size_t need_vias = std::max(merged_carried > 0.0 ? vias_for(merged_carried, drill) : std::size_t{0},
                                                                   enforce_bulk_vias ? bulk_min_v : std::size_t{0});
                            if (need_vias > comp.plane_vias) continue;
                        }
                    }
                    spare = true;
                    tree.insert(tree.end(), reached.begin(), reached.end());
                    tree.insert(tree.end(), state.drops[other].begin(), state.drops[other].end());
                }
            std::unordered_set<std::size_t> skip(tree.begin(), tree.end());
            if (!tree.empty()) {
                for (const std::size_t cid : copper_from(world, job.net, tree)) skip.insert(cid);
            }
            for (const std::size_t vid : standalone_plane_vias(world, job.net, skip)) {
                if (!allow_under_via && (my_signed != 0.0 || enforce_bulk_vias)) {
                    const PlaneClusterStatus comp = plane_cluster_status(world, job.net, {vid});
                    if (!comp.planted) {
                        const Nm drill = comp.min_drill > 0 ? comp.min_drill : board.rules.vias[entry.via].drill;
                        const double merged_carried = std::abs(my_signed + comp.signed_amps);
                        const std::size_t need_vias = std::max(merged_carried > 0.0 ? vias_for(merged_carried, drill) : std::size_t{0},
                                                               enforce_bulk_vias ? bulk_min_v : std::size_t{0});
                        if (need_vias > comp.plane_vias) continue;
                    }
                }
                spare = true;
                tree.push_back(vid);
                skip.insert(vid);
            }
            trim_local_lean_tree(world, job.terminals[index].centre, tree);
            if (has_spare_cluster) *has_spare_cluster = spare;
            return tree;
        };
        const auto run_lean = [&](std::size_t index, const std::vector<std::size_t>& tree, const SearchSetup& base_lean, std::vector<std::size_t>& added, SearchResult& found, bool relax_bulk_vias = false) {
            const double my_amps = state.amps.empty() ? 0 : state.amps[index];
            const bool need_bulk_vias = bulk_needs_heavy(index);
            const bool enforce_bulk_vias = need_bulk_vias && !relax_bulk_vias;
            double nearest_d = std::numeric_limits<double>::max();
            for (const std::size_t tid : tree)
                if (world.present(tid)) nearest_d = std::min(nearest_d, length_of(job.terminals[index].centre, centre_of(world.item(tid))));
            const auto try_lean = [&](bool use_narrowest, bool relax_min_track = false) {
                SearchSetup lean_setup = base_lean;
                if (use_narrowest) lean_setup.narrowest = true;
                if (relax_bulk_vias) lean_setup.allow_single_bulk_via = true;
                if (relax_min_track) lean_setup.min_track = std::min(lean_setup.min_track, net_entry.min_track);
                if (nearest_d < std::numeric_limits<double>::max()) {
                    const std::size_t scaled = std::max(static_cast<std::size_t>(constants::budget_floor.value),
                                                        static_cast<std::size_t>(static_cast<double>(lean_setup.budget) * nearest_d / constants::budget_span.value));
                    lean_setup.budget = std::max(lean_setup.budget, scaled);
                }
                const auto needs_more_vias = [&]() {
                    return !plane_cluster_sound(world, job.net, with_stubs(index), total_stated) ||
                           (my_amps > 0 && !world.pour_holds(job.net)) ||
                           (enforce_bulk_vias && cluster_plane_vias(with_stubs(index)) < bulk_min_v);
                };
                const auto try_rebridge_narrow_old = [&](const Load& failed_load) {
                    if (!failed_load.narrow_old || failed_load.narrow_old_items.empty()) return false;
                    std::unordered_set<std::size_t> protected_ids(job.planted.begin(), job.planted.end());
                    for (const std::vector<std::size_t>& st : state.stubs)
                        protected_ids.insert(st.begin(), st.end());
                    for (const std::vector<std::size_t>& sn : state.sensed)
                        protected_ids.insert(sn.begin(), sn.end());
                    for (const std::size_t id : failed_load.narrow_old_items) {
                        if (id < fixed || !world.present(id) || protected_ids.count(id) != 0) return false;
                        const Item& it = world.item(id);
                        if (it.net != job.net || it.sense) return false;
                    }
                    const std::size_t rebridge_mark = world.mark();
                    SearchSetup lean_only = lean_setup;
                    lean_only.amps = std::max(lean_only.amps, failed_load.amps);
                    std::vector<std::size_t> lean_added;
                    SearchResult lean_res;
                    if (!lay_admitted(world, lean_only, [&](const SearchSetup& wanted) {
                            SearchResult result = find_path(world, wanted, job.net, with_stubs(index), tree);
                            opened += result.opened;
                            return result;
                        }, lean_res, lean_added) || lean_added.empty()) {
                        world.rollback(rebridge_mark);
                        return false;
                    }
                    const Load after_lean = load_of(world, lean_added);
                    if (after_lean.sound) {
                        added = std::move(lean_added);
                        found = std::move(lean_res);
                        if (!needs_more_vias()) return true;
                        world.rollback(rebridge_mark);
                        return false;
                    }
                    if (after_lean.narrow_new || !after_lean.narrow_old || after_lean.narrow_old_items.empty()) {
                        world.rollback(rebridge_mark);
                        return false;
                    }
                    std::unordered_set<std::size_t> lift_set;
                    for (const std::size_t id : after_lean.narrow_old_items) {
                        if (id < fixed || !world.present(id) || protected_ids.count(id) != 0) {
                            world.rollback(rebridge_mark);
                            return false;
                        }
                        const Item& it = world.item(id);
                        if (it.net != job.net || it.sense) {
                            world.rollback(rebridge_mark);
                            return false;
                        }
                        lift_set.insert(id);
                    }
                    const std::vector<std::size_t> orig_cluster = copper_from(world, job.net, with_stubs(index));
                    const std::unordered_set<std::size_t> orig_cluster_set(orig_cluster.begin(), orig_cluster.end());
                    const std::unordered_set<std::size_t> lean_added_set(lean_added.begin(), lean_added.end());
                    std::vector<std::size_t> orig_done_terms;
                    for (std::size_t t = 0; t < job.terminals.size(); ++t) {
                        if (t == index || !state.done[t] || (!state.taps.empty() && !state.taps[t].empty()) || job.terminals[t].items.empty()) continue;
                        if (orig_cluster_set.count(job.terminals[t].items.front()) != 0) orig_done_terms.push_back(t);
                    }
                    std::vector<std::size_t> boundary_candidates;
                    std::unordered_set<std::size_t> boundary_seen;
                    for (const std::size_t lid : lift_set) {
                        world.each_meeting(world.item(lid), [&](std::size_t nb) {
                            if (lift_set.count(nb) == 0 && orig_cluster_set.count(nb) != 0 && boundary_seen.insert(nb).second)
                                boundary_candidates.push_back(nb);
                        });
                    }
                    std::vector<std::size_t> removed_ids(lift_set.begin(), lift_set.end());
                    for (const std::size_t lid : lift_set) world.remove(lid);
                    std::deque<std::size_t> prune_q(boundary_candidates.begin(), boundary_candidates.end());
                    std::unordered_set<std::size_t> in_prune_q(boundary_candidates.begin(), boundary_candidates.end());
                    const auto is_dangling_track = [&](std::size_t cid) {
                        const Item& it = world.item(cid);
                        if (it.kind != ItemKind::track || it.shape.count < 2 || stands_in_own_plane(board, it)) return false;
                        const Shape end0 = disc(it.shape.core[0], it.shape.radius);
                        const Shape end1 = disc(it.shape.core[1], it.shape.radius);
                        bool hit0 = false, hit1 = false;
                        world.each_meeting(it, [&](std::size_t oid) {
                            if (oid == cid || !world.present(oid)) return true;
                            const Item& other = world.item(oid);
                            if (other.net != job.net || other.sense || other.first > it.last || it.first > other.last) return true;
                            if (!hit0 && touching(end0, other.shape)) hit0 = true;
                            if (!hit1 && touching(end1, other.shape)) hit1 = true;
                            return !(hit0 && hit1);
                        });
                        return !hit0 || !hit1;
                    };
                    const auto via_active_layers = [&](std::size_t cid) {
                        const Item& it = world.item(cid);
                        std::vector<char> hit(board.rules.layers.size(), 0);
                        for (std::size_t layer = it.first; layer <= it.last; ++layer) {
                            if (board.rules.layers[layer].kind == LayerKind::plane && board.rules.layers[layer].carries(job.net) &&
                                board.rules.layers[layer].holds(job.net, it.shape.core[0], it.shape.radius, world.plane(layer)))
                                hit[layer] = 1;
                        }
                        world.each_meeting(it, [&](std::size_t oid) {
                            if (oid == cid || !world.present(oid)) return;
                            const Item& other = world.item(oid);
                            if (other.net != job.net || other.sense) return;
                            for (std::size_t layer = std::max(it.first, other.first); layer <= std::min(it.last, other.last); ++layer) hit[layer] = 1;
                        });
                        std::size_t count = 0;
                        for (const char h : hit) count += h ? std::size_t{1} : std::size_t{0};
                        return count;
                    };
                    while (!prune_q.empty()) {
                        const std::size_t cid = prune_q.front();
                        prune_q.pop_front();
                        in_prune_q.erase(cid);
                        if (cid < fixed || !world.present(cid) || protected_ids.count(cid) != 0 || lean_added_set.count(cid) != 0) continue;
                        const Item it = world.item(cid);
                        if (it.net != job.net || it.sense) continue;
                        bool prune = false;
                        if (it.kind == ItemKind::track) prune = is_dangling_track(cid);
                        else if (it.kind == ItemKind::via) prune = via_active_layers(cid) == 0;
                        if (!prune) continue;
                        world.each_meeting(it, [&](std::size_t nb) {
                            if (nb == cid || !world.present(nb) || orig_cluster_set.count(nb) == 0) return;
                            if (boundary_seen.insert(nb).second) boundary_candidates.push_back(nb);
                            if (in_prune_q.insert(nb).second) prune_q.push_back(nb);
                        });
                        world.remove(cid);
                        removed_ids.push_back(cid);
                    }
                    const std::vector<std::size_t> east_comp = copper_from(world, job.net, with_stubs(index));
                    const std::unordered_set<std::size_t> east_set(east_comp.begin(), east_comp.end());
                    std::vector<std::size_t> east_anchors;
                    for (const std::size_t cid : boundary_candidates) {
                        if (world.present(cid) && east_set.count(cid) != 0) east_anchors.push_back(cid);
                    }
                    std::vector<std::size_t> west_targets;
                    std::unordered_set<std::size_t> west_seen;
                    for (const std::size_t tid : tree) {
                        if (world.present(tid) && east_set.count(tid) == 0 && west_seen.insert(tid).second) west_targets.push_back(tid);
                    }
                    for (const std::size_t cid : boundary_candidates) {
                        if (world.present(cid) && east_set.count(cid) == 0 && west_seen.insert(cid).second &&
                            reaches_own_plane(world, job.net, {cid}))
                            west_targets.push_back(cid);
                    }
                    const double bridge_amps = std::max(my_amps, after_lean.amps);
                    const auto verify_rebridge = [&](const std::vector<std::size_t>& bridge_added) {
                        if (!load_of(world, lean_added).sound) return false;
                        if (!bridge_added.empty() && !load_of(world, bridge_added).sound) return false;
                        if (needs_more_vias()) return false;
                        for (const std::size_t t : orig_done_terms) {
                            const std::vector<std::size_t> tf = with_stubs(t);
                            if (!reaches_own_plane(world, job.net, tf) ||
                                !plane_cluster_sound(world, job.net, tf, total_stated))
                                return false;
                        }
                        return true;
                    };
                    const auto commit_rebridge = [&](std::vector<std::size_t>& bridge_added, const SearchResult& bridge_res) {
                        for (const std::size_t cid : boundary_candidates) {
                            if (cid < fixed || !world.present(cid) || protected_ids.count(cid) != 0 || lean_added_set.count(cid) != 0) continue;
                            if (world.item(cid).kind != ItemKind::via || via_active_layers(cid) > 1) continue;
                            const std::size_t via_mark = world.mark();
                            world.remove(cid);
                            if (verify_rebridge(bridge_added)) {
                                removed_ids.push_back(cid);
                            } else {
                                world.rollback(via_mark);
                            }
                        }
                        const std::unordered_set<std::size_t> removed_set(removed_ids.begin(), removed_ids.end());
                        const auto prune_vec = [&](std::vector<std::size_t>& vec) {
                            vec.erase(std::remove_if(vec.begin(), vec.end(), [&](std::size_t id) { return removed_set.count(id) != 0; }), vec.end());
                        };
                        prune_vec(state.items);
                        for (std::vector<std::size_t>& dvec : state.drops) prune_vec(dvec);
                        added = std::move(lean_added);
                        added.insert(added.end(), bridge_added.begin(), bridge_added.end());
                        found = std::move(lean_res);
                        if (bridge_res.path) {
                            found.path->length += bridge_res.path->length;
                            found.path->vias += bridge_res.path->vias;
                        }
                        return true;
                    };
                    if (reaches_own_plane(world, job.net, with_stubs(index))) {
                        std::vector<std::size_t> no_bridge;
                        if (verify_rebridge(no_bridge)) return commit_rebridge(no_bridge, SearchResult{});
                    }
                    struct BridgeTier {
                        bool narrow = false;
                        bool surface = false;
                        Nm min_track = 0;
                    };
                    std::vector<BridgeTier> tiers;
                    const auto push_tier = [&](bool narrow, bool surface, Nm min_track) {
                        for (const BridgeTier& prev : tiers) {
                            if (prev.narrow == narrow && prev.surface == surface && prev.min_track == min_track) return;
                        }
                        tiers.push_back({narrow, surface, min_track});
                    };
                    push_tier(lean_setup.narrowest, lean_setup.surface, lean_setup.min_track);
                    push_tier(true, lean_setup.surface, lean_setup.min_track);
                    push_tier(true, false, lean_setup.min_track);
                    if (lean_setup.min_track > net_entry.min_track) {
                        push_tier(true, lean_setup.surface, net_entry.min_track);
                        push_tier(true, false, net_entry.min_track);
                    }
                    for (const BridgeTier& tier : tiers) {
                        SearchSetup bs = lean_setup;
                        bs.amps = bridge_amps;
                        bs.narrowest = tier.narrow;
                        bs.surface = tier.surface;
                        bs.min_track = tier.min_track;
                        bs.shun.clear();
                        const std::vector<std::size_t> drop_anchors = !east_anchors.empty() ? east_anchors : with_stubs(index);
                        for (const std::size_t anchor : drop_anchors) {
                            const std::size_t tier_mark = world.mark();
                            std::vector<std::size_t> bridge_added;
                            SearchResult bridge_res;
                            if (lay_admitted(world, bs, [&](const SearchSetup& wanted) {
                                    SearchResult result = find_plane_drop(world, wanted, job.net, {anchor});
                                    opened += result.opened;
                                    return result;
                                }, bridge_res, bridge_added) && verify_rebridge(bridge_added)) {
                                return commit_rebridge(bridge_added, bridge_res);
                            }
                            world.rollback(tier_mark);
                        }
                        if (!west_targets.empty()) {
                            const std::size_t tier_mark = world.mark();
                            std::vector<std::size_t> bridge_added;
                            SearchResult bridge_res;
                            if (lay_admitted(world, bs, [&](const SearchSetup& wanted) {
                                    SearchResult result = find_path(world, wanted, job.net, east_comp, west_targets);
                                    opened += result.opened;
                                    return result;
                                }, bridge_res, bridge_added) && verify_rebridge(bridge_added)) {
                                return commit_rebridge(bridge_added, bridge_res);
                            }
                            world.rollback(tier_mark);
                        }
                    }
                    world.rollback(rebridge_mark);
                    return false;
                };
                const std::size_t lean_mark = world.mark();
                added.clear();
                Load lean_load;
                if (!lay_loaded(world, lean_setup, job.net, with_stubs(index), tree, false, true, added, found, opened, &lean_load)) {
                    return try_rebridge_narrow_old(lean_load);
                }
                if (needs_more_vias()) {
                    const PlaneClusterStatus st = plane_cluster_status(world, job.net, with_stubs(index));
                    const std::size_t needed = st.needed();
                    const std::size_t holes = st.plane_vias;
                    const std::size_t tries = std::max({needed > holes ? needed - holes : std::size_t{0}, enforce_bulk_vias ? bulk_min_v : std::size_t{0}, std::size_t{2}});
                    SearchSetup extra_drop = lean_setup;
                    extra_drop.amps = std::max(extra_drop.amps, st.carried());
                    const std::size_t pad_layer = world.item(job.terminals[index].items.front()).first;
                    for (std::size_t t = 0; t < tries && needs_more_vias(); ++t) {
                        std::vector<std::size_t> seeds = with_stubs(index);
                        seeds.insert(seeds.end(), added.begin(), added.end());
                        const std::vector<std::size_t> from = copper_from(world, job.net, seeds);
                        double bus_len = 0.0;
                        if (try_compact_busbar_around(world, job.net, extra_drop, std::max(my_amps, st.carried()),
                                                      job.terminals[index].centre, from, pad_layer, Nm{1}, added, bus_len, extra_drop.spurned)) {
                            found.path->length += bus_len;
                            ++found.path->vias;
                            continue;
                        }
                        SearchResult extra_found;
                        std::vector<std::size_t> extra_added;
                        if (!lay_loaded(world, extra_drop, job.net, from, {}, true, false, extra_added, extra_found, opened)) break;
                        for (const std::size_t id : extra_added)
                            if (world.item(id).kind == ItemKind::via) extra_drop.spurned.push_back(world.item(id).shape.core[0]);
                        added.insert(added.end(), extra_added.begin(), extra_added.end());
                        found.path->length += extra_found.path->length;
                        found.path->vias += extra_found.path->vias;
                    }
                }
                if (needs_more_vias()) {
                    world.rollback(lean_mark);
                    added.clear();
                    return try_rebridge_narrow_old(lean_load);
                }
                return true;
            };
            bool leaned = try_lean(false);
            if (!leaned && !base_lean.narrowest) leaned = try_lean(true);
            if (!leaned && base_lean.min_track > net_entry.min_track) leaned = try_lean(true, true);
            return leaned;
        };
        struct DropAttempt {
            bool ok = false;
            std::size_t drilled = 0;
            double length = 0;
            std::vector<std::size_t> laid;
        };
        const auto run_drops_from = [&](const std::vector<std::size_t>& base_sources, Point focus_pt, std::size_t pad_layer, double amps,
                                        std::size_t required, std::size_t desired, const SearchSetup& base_drop, bool use_narrowest, bool record_failure) -> DropAttempt {
            SearchSetup drop = base_drop;
            if (use_narrowest) drop.narrowest = true;
            const std::size_t mark = world.mark();
            DropAttempt res;
            const auto add_drop = [&](bool note_failure) {
                std::vector<std::size_t> from = base_sources;
                from.insert(from.end(), res.laid.begin(), res.laid.end());
                SearchResult found;
                std::vector<std::size_t> added;
                if (!lay_loaded(world, drop, job.net, from, {}, true, false, added, found, opened)) {
                    if (note_failure) {
                        note_walls(world, found.blockers, fixed, job.net, focus_pt, tally, state.wall_items);
                        state.outcome.spent = state.outcome.spent || found.exhausted;
                    }
                    return false;
                }
                std::size_t fresh_vias = 0;
                for (const std::size_t id : added)
                    if (world.item(id).kind == ItemKind::via) {
                        ++fresh_vias;
                        drop.spurned.push_back(world.item(id).shape.core[0]);
                    }
                if (fresh_vias == 0) return false;
                res.laid.insert(res.laid.end(), added.begin(), added.end());
                res.length += found.path->length;
                res.drilled += fresh_vias;
                return true;
            };
            const auto try_compact_busbar = [&]() {
                if (try_compact_busbar_around(world, job.net, drop, amps, focus_pt, res.laid, pad_layer, Nm{1}, res.laid, res.length, drop.spurned)) {
                    ++res.drilled;
                    return true;
                }
                return false;
            };
            for (std::size_t count = 0; count < desired; ++count) {
                if (count == 1 && desired >= 2 && required == 1 && res.drilled == 1 && try_compact_busbar()) continue;
                if (!add_drop(record_failure && count < required)) break;
            }
            if (res.drilled < required) {
                world.rollback(mark);
                res.laid.clear();
                return res;
            }
            if (amps > 0 && !world.pour_holds(job.net)) {
                const std::size_t extra = 2 * required;
                while (res.drilled < extra && !world.pour_holds(job.net))
                    if (!add_drop(false)) break;
            }
            if (amps > 0 && !world.pour_holds(job.net)) {
                world.rollback(mark);
                res.laid.clear();
                res.drilled = 0;
                res.length = 0;
                res.ok = false;
                return res;
            }
            res.ok = true;
            return res;
        };
        const auto box_gap = [](const Box& a, const Box& b) -> double {
            const Nm gx = layout::axis_gap(a.x0, a.x1, b.x0, b.x1);
            const Nm gy = layout::axis_gap(a.y0, a.y1, b.y0, b.y1);
            return std::hypot(static_cast<double>(gx), static_cast<double>(gy));
        };
        const auto route_surface_link = [&](const std::vector<std::size_t>& src, const std::vector<std::size_t>& dst, const SearchSetup& base_s,
                                            std::vector<std::size_t>& out_ids, double& out_len) {
            const auto try_link = [&](bool narrow) {
                SearchSetup s = base_s;
                s.surface = true;
                s.off_plane = true;
                if (narrow) s.narrowest = true;
                const SearchResult found = find_path(world, s, job.net, src, dst);
                opened += found.opened;
                if (!found.path || found.path->vias > 0) return false;
                const std::size_t mark = world.mark();
                out_ids.clear();
                for (const Item& item : found.path->items) {
                    if (item.kind != ItemKind::track || !within(item.shape, board.outline, board.rules.edge_clearance) ||
                        world.conflict(item) || track_crosses_split(board, item)) {
                        world.rollback(mark);
                        out_ids.clear();
                        return false;
                    }
                    out_ids.push_back(world.add(item));
                }
                if (out_ids.empty()) {
                    world.rollback(mark);
                    return false;
                }
                out_len = found.path->length;
                return true;
            };
            return try_link(false) || (!base_s.narrowest && try_link(true));
        };
        const auto try_direct_link_items = [&](const std::vector<std::size_t>& u_items, const std::vector<std::size_t>& v_items,
                                               std::size_t face, const SearchSetup& base_s, std::vector<std::size_t>& out_ids,
                                               double& out_len, bool clamp_v = false, Nm min_width_floor = 0) {
            Point pt_u{};
            Point pt_v{};
            const Item* best_up = nullptr;
            const Item* best_vp = nullptr;
            double best_pair = std::numeric_limits<double>::max();
            double best_v_area = 0.0;
            double best_u_area = 0.0;
            double best_dist = std::numeric_limits<double>::max();
            bool found_pair = false;
            for (const std::size_t uid : u_items) {
                const Item& up = world.item(uid);
                if (up.first > face || face > up.last) continue;
                const Point cu = centre_of(up);
                const Box bu = up.shape.bound();
                const double area_u = static_cast<double>(bu.x1 - bu.x0) * static_cast<double>(bu.y1 - bu.y0);
                for (const std::size_t vid : v_items) {
                    const Item& vp = world.item(vid);
                    if (vp.first > face || face > vp.last) continue;
                    const Point cv = centre_of(vp);
                    const Box bv = vp.shape.bound();
                    const double area_v = static_cast<double>(bv.x1 - bv.x0) * static_cast<double>(bv.y1 - bv.y0);
                    const double d = length_of(cu, cv);
                    const double g = clamp_v ? box_gap(bu, bv) : d;
                    const bool better = !found_pair || g < best_pair ||
                                        (g == best_pair && (area_v > best_v_area ||
                                                            (area_v == best_v_area && (area_u > best_u_area ||
                                                                                       (area_u == best_u_area && d < best_dist)))));
                    if (better) {
                        best_pair = g;
                        best_v_area = area_v;
                        best_u_area = area_u;
                        best_dist = d;
                        pt_u = cu;
                        pt_v = cv;
                        best_up = &up;
                        best_vp = &vp;
                        found_pair = true;
                    }
                }
            }
            if (!found_pair || (!clamp_v && pt_u == pt_v)) return false;
            const auto pad_min_dim = [&](const std::vector<std::size_t>& items, const Item* fallback) -> Nm {
                Nm best = 0;
                for (const std::size_t id : items) {
                    const Item& it = world.item(id);
                    if (it.kind != ItemKind::pad || it.first > face || face > it.last) continue;
                    const Box b = it.shape.bound();
                    const Nm d = std::min(b.x1 - b.x0, b.y1 - b.y0);
                    best = best == 0 ? d : std::max(best, d);
                }
                if (best == 0 && fallback != nullptr) {
                    const Box b = fallback->shape.bound();
                    best = std::min(b.x1 - b.x0, b.y1 - b.y0);
                }
                return best;
            };
            const Nm u_pad_w = pad_min_dim(u_items, best_up);
            const Nm v_pad_w = pad_min_dim(v_items, best_vp);
            const Nm min_pad_w = (u_pad_w > 0 && v_pad_w > 0) ? std::min(u_pad_w, v_pad_w) : std::max(u_pad_w, v_pad_w);
            const bool inner = face > 0 && face + 1 < board.rules.layers.size();
            const Nm carry_w = base_s.amps > 0 ? width_for(base_s.amps, board.rules.layers[face].copper, inner) : Nm{0};
            const Nm full_w = std::max({entry.track, net_entry.min_track, base_s.min_track, carry_w});
            const Nm base_w = std::max({board.rules.least_track, entry.track, net_entry.min_track});
            const Nm neck_w = std::max({board.rules.least_track, net_entry.min_track, stub_floor_width(board, entry)});
            const Nm pad_fit_w = min_pad_w > 0 ? std::clamp(min_pad_w, std::min(neck_w, base_w), std::max(neck_w, base_w)) : base_w;
            std::vector<Nm> widths{full_w};
            if (!base_s.narrowest && base_w < full_w) widths.push_back(base_w);
            if (pad_fit_w < widths.back() && pad_fit_w > neck_w) widths.push_back(pad_fit_w);
            if (neck_w < widths.back()) widths.push_back(neck_w);
            if (min_width_floor > 0) {
                widths.erase(std::remove_if(widths.begin(), widths.end(), [&](Nm w) { return w < min_width_floor; }), widths.end());
            }
            const auto no_acute_at_pt = [&](Point vertex, Point next_pt) {
                if (vertex == next_pt) return true;
                const Item probe{ItemKind::track, job.net, face, face, disc(vertex, 0), 0, {}, 0};
                for (const std::size_t oid : world.meeting(probe)) {
                    const Item& o = world.item(oid);
                    if (o.kind != ItemKind::track || o.net != job.net || o.first != face || o.sense || o.shape.count < 2) continue;
                    if (o.owner == planned_drop && best_vp != nullptr && touching(disc(vertex, 0), best_vp->shape)) continue;
                    const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
                    if (q0 == q1) continue;
                    if (q0 == vertex || q1 == vertex) {
                        const Point q_other = q0 == vertex ? q1 : q0;
                        if (dot128(vertex, next_pt, vertex, q_other) > 0) return false;
                    }
                }
                return true;
            };
            const auto clean_interior = [&](const Item& seg, Point p0, Point p1) {
                for (const std::size_t oid : world.meeting(seg)) {
                    const Item& o = world.item(oid);
                    if (o.kind != ItemKind::track || o.net != job.net || o.first != face || o.sense || o.shape.count < 2) continue;
                    if (o.owner == planned_drop) continue;
                    if (best_vp != nullptr && touching(disc(p1, 0), best_vp->shape) && touching(o.shape, best_vp->shape)) continue;
                    const Point q0 = o.shape.core[0], q1 = o.shape.core[1];
                    if (q0 != p0 && q1 != p0 && q0 != p1 && q1 != p1) return false;
                }
                return true;
            };
            for (const Nm w : widths) {
                const Nm rad = (w + 1) / 2;
                const Point anchor_u = pt_u;
                Point anchor_v = pt_v;
                if (clamp_v && best_vp != nullptr) {
                    const Box b = best_vp->shape.bound();
                    anchor_v = {b.x1 - b.x0 > 2 * rad ? std::clamp(anchor_u.x, b.x0 + rad, b.x1 - rad) : (b.x0 + b.x1) / 2,
                                b.y1 - b.y0 > 2 * rad ? std::clamp(anchor_u.y, b.y0 + rad, b.y1 - rad) : (b.y0 + b.y1) / 2};
                }
                if (anchor_u == anchor_v) continue;
                const std::vector<std::vector<Point>> paths = octilinear_paths(anchor_u, anchor_v);
                if (paths.empty()) continue;
                for (const std::vector<Point>& pts : paths) {
                    bool acute_ok = true;
                    for (std::size_t k = 0; k + 1 < pts.size() && acute_ok; ++k) {
                        if (!no_acute_at_pt(pts[k], pts[k + 1]) || !no_acute_at_pt(pts[k + 1], pts[k])) acute_ok = false;
                    }
                    if (!acute_ok) continue;
                    const std::size_t mark = world.mark();
                    out_ids.clear();
                    double len = 0;
                    bool ok = true;
                    for (std::size_t k = 0; k + 1 < pts.size(); ++k) {
                        if (pts[k] == pts[k + 1]) continue;
                        const Item seg{ItemKind::track, job.net, face, face, capsule(pts[k], pts[k + 1], rad), 0, {}, 0};
                        if (!within(seg.shape, board.outline, board.rules.edge_clearance) || world.conflict(seg) ||
                            track_crosses_split(board, seg) || !clean_interior(seg, pts[k], pts[k + 1])) {
                            ok = false;
                            break;
                        }
                        out_ids.push_back(world.add(seg));
                        len += length_of(pts[k], pts[k + 1]);
                    }
                    if (ok && !out_ids.empty()) {
                        out_len = len;
                        return true;
                    }
                    world.rollback(mark);
                    out_ids.clear();
                }
            }
            return false;
        };
        const auto try_direct_link = [&](std::size_t u, std::size_t v, std::size_t face, const SearchSetup& base_s,
                                         std::vector<std::size_t>& out_ids, double& out_len, bool clamp_v = false, Nm min_width_floor = 0) {
            return try_direct_link_items(job.terminals[u].items, job.terminals[v].items, face, base_s, out_ids, out_len, clamp_v, min_width_floor);
        };
        const auto bridge_local_power_clusters = [&]() {
            if (setup.drops_alone || senses_only || board.references.count(job.net) != 0) return;
            std::map<std::string, std::vector<const Item*>> comp_pads;
            for (const Item& item : board.fixed) {
                if (item.kind != ItemKind::pad || item.owner.empty()) continue;
                const std::size_t dot = item.owner.find('.');
                if (dot == std::string::npos || dot == 0) continue;
                comp_pads[item.owner.substr(0, dot)].push_back(&item);
            }
            std::vector<char> is_shunt_cap(job.terminals.size(), 0);
            for (std::size_t t = 0; t < job.terminals.size(); ++t) {
                if (state.done[t] || (!state.taps.empty() && !state.taps[t].empty()) || job.terminals[t].items.size() != 1) continue;
                const Item& pad = board.fixed[job.terminals[t].items.front()];
                if (pad.kind != ItemKind::pad || pad.first != pad.last || pad.owner.empty()) continue;
                const std::size_t dot = pad.owner.find('.');
                if (dot == std::string::npos || dot == 0) continue;
                const auto pit = comp_pads.find(pad.owner.substr(0, dot));
                if (pit == comp_pads.end() || pit->second.size() != 2) continue;
                std::size_t own_count = 0, ref_count = 0;
                for (const Item* other : pit->second) {
                    if (other->net == job.net) ++own_count;
                    else if (board.references.count(other->net) != 0) ++ref_count;
                }
                if (own_count == 1 && ref_count == 1) is_shunt_cap[t] = 1;
            }
            const double reach = constants::power_cap_bridge_reach.value;
            const double cluster_span = constants::power_cap_cluster_span.value;
            const Nm drill = board.rules.vias[entry.via].drill;
            for (const std::size_t a : drop_order) {
                if (state.done[a] || (!state.taps.empty() && !state.taps[a].empty())) continue;
                const double seed_amps = part_amps_of(a);
                const std::size_t req_a = vias_for(seed_amps, drill);
                if (multi_via_only && req_a < 2) continue;
                if (seed_amps < constants::power_redundant_via_amps.value && !bulk_needs_heavy(a) && req_a <= 1) continue;
                const Item& pad_a = board.fixed[job.terminals[a].items.front()];
                if (pad_a.first != pad_a.last || board.rules.layers[pad_a.first].kind != LayerKind::signal) continue;
                const std::size_t face_a = pad_a.first;
                const std::string seed_part = part_prefix(pad_a.owner);
                std::vector<std::size_t> siblings;
                std::vector<std::size_t> members{a};
                std::set<std::size_t> in_cluster{a};
                if (!seed_part.empty()) {
                    for (std::size_t b = 0; b < job.terminals.size(); ++b) {
                        if (b == a || state.done[b] || is_shunt_cap[b] || (!state.taps.empty() && !state.taps[b].empty())) continue;
                        const Item& pad_b = board.fixed[job.terminals[b].items.front()];
                        if (pad_b.first != face_a || pad_b.last != face_a || part_prefix(pad_b.owner) != seed_part) continue;
                        if (length_of(job.terminals[a].centre, job.terminals[b].centre) > reach) continue;
                        siblings.push_back(b);
                        members.push_back(b);
                        in_cluster.insert(b);
                    }
                }
                std::vector<std::size_t> caps;
                bool grew = true;
                while (grew) {
                    grew = false;
                    for (std::size_t b = 0; b < job.terminals.size(); ++b) {
                        if (in_cluster.count(b) != 0 || !is_shunt_cap[b] || state.done[b]) continue;
                        const Item& pad_b = board.fixed[job.terminals[b].items.front()];
                        if (pad_b.first != face_a || pad_b.last != face_a) continue;
                        if (length_of(job.terminals[a].centre, job.terminals[b].centre) > cluster_span) continue;
                        bool near_member = false;
                        for (const std::size_t m : members)
                            if (length_of(job.terminals[m].centre, job.terminals[b].centre) <= reach) {
                                near_member = true;
                                break;
                            }
                        if (!near_member) continue;
                        in_cluster.insert(b);
                        members.push_back(b);
                        caps.push_back(b);
                        grew = true;
                    }
                }
                if (siblings.empty() && caps.empty()) continue;
                double est_amps = seed_amps;
                if (!state.amps.empty()) {
                    double sum_amps = 0;
                    for (const std::size_t m : members) sum_amps += state.amps[m];
                    est_amps = std::max(est_amps, sum_amps);
                }
                const SearchSetup base_drop = sized(a);
                const std::size_t cluster_mark = world.mark();
                std::vector<std::size_t> joined_terms{a};
                std::vector<std::size_t> bridge_ids;
                struct JoinedMember {
                    std::size_t term = 0;
                    std::vector<std::size_t> ids;
                    double length = 0;
                };
                std::vector<JoinedMember> joined_links;
                const auto items_one_component = [&](const std::vector<std::size_t>& required_ids) {
                    std::vector<std::size_t> seeds;
                    for (const std::size_t id : required_ids)
                        if (world.present(id)) seeds.push_back(id);
                    if (seeds.size() <= 1) return true;
                    std::vector<std::size_t> bfs{seeds.front()};
                    std::set<std::size_t> reached{seeds.front()};
                    for (std::size_t head = 0; head < bfs.size(); ++head) {
                        world.each_meeting(world.item(bfs[head]), [&](std::size_t oid) {
                            if (reached.count(oid) != 0) return;
                            const Item& other = world.item(oid);
                            if (other.net != job.net || other.kind == ItemKind::keepout || other.sense) return;
                            reached.insert(oid);
                            bfs.push_back(oid);
                        });
                    }
                    return std::all_of(seeds.begin(), seeds.end(), [&](std::size_t id) { return reached.count(id) != 0; });
                };
                const auto connect_pool = [&](std::vector<std::size_t> pool, bool is_sibling_pool) {
                    while (!pool.empty()) {
                        std::size_t best_idx = pool.size();
                        std::size_t best_v = a;
                        double best_d = std::numeric_limits<double>::max();
                        for (std::size_t idx = 0; idx < pool.size(); ++idx) {
                            const std::size_t u = pool[idx];
                            for (const std::size_t v : joined_terms) {
                                const double d = length_of(job.terminals[u].centre, job.terminals[v].centre);
                                if (d < best_d) {
                                    best_d = d;
                                    best_idx = idx;
                                    best_v = v;
                                }
                            }
                        }
                        if (best_idx == pool.size()) break;
                        const std::size_t u = pool[best_idx];
                        pool.erase(pool.begin() + static_cast<std::ptrdiff_t>(best_idx));
                        std::vector<std::size_t> targets = joined_terms;
                        std::stable_sort(targets.begin(), targets.end(), [&](std::size_t lhs, std::size_t rhs) {
                            return length_of(job.terminals[u].centre, job.terminals[lhs].centre) < length_of(job.terminals[u].centre, job.terminals[rhs].centre);
                        });
                        SearchSetup link_s = is_sibling_pool ? base_drop : setup.search;
                        const double amps_u = state.amps.empty() ? 0 : state.amps[u];
                        link_s.amps = is_sibling_pool ? est_amps : std::max(amps_u, std::min(est_amps, seed_amps));
                        if (bulk_needs_heavy(a)) link_s.min_track = std::max(link_s.min_track, bulk_min_w);
                        const std::size_t u_mark = world.mark();
                        std::vector<std::size_t> u_ids;
                        double u_len = 0;
                        bool linked = false;
                        for (const std::size_t v : targets) {
                            if (v != best_v && length_of(job.terminals[u].centre, job.terminals[v].centre) > reach) break;
                            const bool direct_ok = try_direct_link(u, v, face_a, link_s, u_ids, u_len);
                            const bool surface_ok = !direct_ok && route_surface_link(with_stubs(u), with_stubs(v), link_s, u_ids, u_len);
                            const double bridge_cap = std::min(
                                static_cast<double>(surface_bridge_max_len.value),
                                surface_bridge_detour_ratio.value * length_of(job.terminals[u].centre, job.terminals[v].centre) +
                                    static_cast<double>(surface_bridge_detour_slack.value));
                            if (direct_ok || (surface_ok && u_len <= bridge_cap)) {
                                std::vector<std::size_t> check_ids{job.terminals[a].items.front(), job.terminals[u].items.front()};
                                check_ids.insert(check_ids.end(), u_ids.begin(), u_ids.end());
                                if (items_one_component(check_ids)) {
                                    linked = true;
                                    break;
                                }
                            }
                            world.rollback(u_mark);
                            u_ids.clear();
                        }
                        if (!linked) {
                            world.rollback(u_mark);
                            continue;
                        }
                        joined_terms.push_back(u);
                        bridge_ids.insert(bridge_ids.end(), u_ids.begin(), u_ids.end());
                        joined_links.push_back({u, std::move(u_ids), u_len});
                    }
                };
                connect_pool(siblings, true);
                connect_pool(caps, false);
                if (joined_links.empty()) {
                    world.rollback(cluster_mark);
                    continue;
                }
                double joined_amps = 0;
                if (!state.amps.empty())
                    for (const std::size_t t : joined_terms) joined_amps += state.amps[t];
                const double effective_amps = std::max(joined_amps, seed_amps);
                const std::size_t req = vias_for(joined_amps, drill);
                const std::size_t min_v = is_bulk ? bulk_min_v : std::size_t{2};
                const std::size_t des = (effective_amps >= constants::power_redundant_via_amps.value || bulk_needs_heavy(a)) ? std::max(req, min_v) : req;
                std::vector<std::size_t> drop_sources;
                for (const std::size_t t : joined_terms) {
                    const std::vector<std::size_t> t_items = with_stubs(t);
                    drop_sources.insert(drop_sources.end(), t_items.begin(), t_items.end());
                }
                SearchSetup drop_setup = base_drop;
                if (joined_amps > drop_setup.amps) drop_setup.amps = joined_amps;
                DropAttempt drop_res = run_drops_from(drop_sources, job.terminals[a].centre, face_a, joined_amps, req, des, drop_setup, false, false);
                if (!drop_res.ok && !drop_setup.narrowest)
                    drop_res = run_drops_from(drop_sources, job.terminals[a].centre, face_a, joined_amps, req, des, drop_setup, true, false);
                std::vector<std::size_t> all_cluster = bridge_ids;
                all_cluster.insert(all_cluster.end(), drop_res.laid.begin(), drop_res.laid.end());
                std::vector<std::size_t> check_cluster = all_cluster;
                for (const std::size_t t : joined_terms)
                    if (!job.terminals[t].items.empty()) check_cluster.push_back(job.terminals[t].items.front());
                const bool sound = drop_res.ok && items_one_component(check_cluster) && world.pour_holds(job.net) &&
                                   load_of(world, all_cluster, BranchCluster::finished).sound &&
                                   plane_cluster_sound(world, job.net, check_cluster, total_stated);
                if (!sound) {
                    world.rollback(cluster_mark);
                    continue;
                }
                state.done[a] = 1;
                ++state.outcome.joined;
                state.outcome.length += drop_res.length;
                state.outcome.vias += drop_res.drilled;
                state.items.insert(state.items.end(), drop_res.laid.begin(), drop_res.laid.end());
                state.drops[a] = drop_res.laid;
                for (const JoinedMember& jm : joined_links) {
                    state.done[jm.term] = 1;
                    ++state.outcome.joined;
                    state.outcome.length += jm.length;
                    state.items.insert(state.items.end(), jm.ids.begin(), jm.ids.end());
                    state.drops[jm.term] = jm.ids;
                    state.leans[jm.term] = 1;
                }
            }
        };
        bridge_local_power_clusters();
        for (const std::size_t index : drop_order) {
            if (senses_only || state.done[index] || (!state.taps.empty() && !state.taps[index].empty())) continue;
            const double amps = state.amps.empty() ? 0 : state.amps[index];
            const std::size_t required = vias_for(amps, board.rules.vias[entry.via].drill);
            if (multi_via_only && required < 2) continue;
            const std::size_t min_v = is_bulk ? bulk_min_v : std::size_t{2};
            const std::size_t desired = (amps >= constants::power_redundant_via_amps.value || bulk_needs_heavy(index)) ? std::max(required, min_v) : required;
            const SearchSetup base_drop = sized(index);
            const std::vector<std::size_t> pad_sources = with_stubs(index);
            const std::size_t pad_layer = world.item(job.terminals[index].items.front()).first;
            const std::size_t pre_drop_mark = world.mark();
            DropAttempt attempt = run_drops_from(pad_sources, job.terminals[index].centre, pad_layer, amps, required, desired, base_drop, false, base_drop.narrowest);
            std::size_t best_drilled = attempt.drilled;
            if (!attempt.ok && !base_drop.narrowest) {
                attempt = run_drops_from(pad_sources, job.terminals[index].centre, pad_layer, amps, required, desired, base_drop, true, true);
                best_drilled = std::max(best_drilled, attempt.drilled);
            }
            if (!attempt.ok && is_bulk && amps < low_current_tap_amps.value && job.terminals[index].items.size() == 1 && base_drop.min_track > net_entry.min_track) {
                SearchSetup tap_drop = base_drop;
                tap_drop.min_track = net_entry.min_track;
                attempt = run_drops_from(pad_sources, job.terminals[index].centre, pad_layer, amps, required, required, tap_drop, true, true);
                best_drilled = std::max(best_drilled, attempt.drilled);
            }
            if (!attempt.ok) {
                if (required > 1 && best_drilled > 0)
                    state.outcome.failure += (state.outcome.failure.empty() ? "" : "; ") + world.item(job.terminals[index].items.front()).owner + " has room for " + std::to_string(best_drilled) + " of the " +
                                             std::to_string(required) + " vias its current needs";
                continue;
            }
            if (!over_plane[index] && !setup.drops_alone && attempt.length > constants::lean_detour_trigger.value) {
                bool has_spare = false;
                const std::vector<std::size_t> tree = build_lean_tree(index, &has_spare);
                if (!tree.empty() && (required == 1 || has_spare)) {
                    std::vector<Item> drop_copper;
                    drop_copper.reserve(attempt.laid.size());
                    for (const std::size_t id : attempt.laid) drop_copper.push_back(world.item(id));
                    const std::vector<std::size_t> saved_items = state.items;
                    const std::vector<std::vector<std::size_t>> saved_drops = state.drops;
                    world.rollback(pre_drop_mark);
                    std::vector<std::size_t> lean_added;
                    SearchResult lean_found;
                    if (run_lean(index, tree, base_drop, lean_added, lean_found) &&
                        lean_found.path->length + constants::lean_saving_floor.value < attempt.length) {
                        state.done[index] = 1;
                        ++state.outcome.joined;
                        state.outcome.length += lean_found.path->length;
                        state.outcome.vias += lean_found.path->vias;
                        state.items.insert(state.items.end(), lean_added.begin(), lean_added.end());
                        state.drops[index] = lean_added;
                        state.leans[index] = 1;
                        continue;
                    }
                    world.rollback(pre_drop_mark);
                    state.items = saved_items;
                    state.drops = saved_drops;
                    attempt.laid.clear();
                    for (const Item& item : drop_copper) attempt.laid.push_back(world.add(item));
                }
            }
            state.done[index] = 1;
            ++state.outcome.joined;
            state.outcome.length += attempt.length;
            state.outcome.vias += attempt.drilled;
            state.items.insert(state.items.end(), attempt.laid.begin(), attempt.laid.end());
            state.drops[index] = attempt.laid;
        }
        for (int pass = 0; pass < 2; ++pass) {
            for (const std::size_t index : drop_order) {
                if (setup.drops_alone || senses_only || multi_via_only || state.done[index] || (!state.taps.empty() && !state.taps[index].empty())) continue;
                const SearchSetup base_lean = sized(index);
                std::vector<std::size_t> added;
                SearchResult found;
                bool ok = false;
                bool had_tree = false;
                for (const bool allow_under : {false, true}) {
                    for (const bool relax : {false, true}) {
                        const std::vector<std::size_t> tree = build_lean_tree(index, nullptr, relax, allow_under);
                        if (tree.empty()) continue;
                        had_tree = true;
                        added.clear();
                        found = SearchResult{};
                        if (run_lean(index, tree, base_lean, added, found, relax)) {
                            ok = true;
                            break;
                        }
                    }
                    if (ok) break;
                }
                if (ok) {
                    state.done[index] = 1;
                    ++state.outcome.joined;
                    state.outcome.length += found.path->length;
                    state.outcome.vias += found.path->vias;
                    state.items.insert(state.items.end(), added.begin(), added.end());
                    state.drops[index] = added;
                    state.leans[index] = 1;
                    continue;
                }
                if (pass == 1) {
                    if (had_tree) {
                        note_walls(world, found.blockers, fixed, job.net, job.terminals[index].centre, tally, state.wall_items);
                        state.outcome.spent = state.outcome.spent || found.exhausted;
                    }
                    state.outcome.failure += (state.outcome.failure.empty() ? "no place for a via to its plane, nor a track to copper that has one: " : ", ") +
                                             world.item(job.terminals[index].items.front()).owner;
                }
            }
        }
        const auto bridge_hot_loop_power_caps = [&]() {
            if (setup.drops_alone || senses_only || multi_via_only || board.references.count(job.net) != 0) return;
            std::map<std::string, std::vector<const Item*>> comp_pads;
            for (const Item& item : board.fixed) {
                if (item.kind != ItemKind::pad || item.owner.empty()) continue;
                const std::size_t dot = item.owner.find('.');
                if (dot == std::string::npos || dot == 0) continue;
                comp_pads[item.owner.substr(0, dot)].push_back(&item);
            }
            const auto box_area = [](const Box& b) -> double {
                return static_cast<double>(b.x1 - b.x0) * static_cast<double>(b.y1 - b.y0);
            };
            const auto is_outer_signal_smd = [&](const Item& pad) {
                return pad.kind == ItemKind::pad && pad.first == pad.last &&
                       (pad.first == 0 || pad.first + 1 == board.rules.layers.size()) &&
                       board.rules.layers[pad.first].kind == LayerKind::signal &&
                       board.routable(job.net, pad.first);
            };
            const auto outer_smd_pad_id = [&](std::size_t t) -> std::optional<std::size_t> {
                std::optional<std::size_t> best_id;
                double best_area = 0.0;
                for (const std::size_t id : job.terminals[t].items) {
                    const Item& pad = board.fixed[id];
                    if (!is_outer_signal_smd(pad) || pad.owner.empty()) continue;
                    const double area = box_area(pad.shape.bound());
                    if (!best_id || area > best_area) {
                        best_id = id;
                        best_area = area;
                    }
                }
                return best_id;
            };
            const auto is_hot_seed_pad = [&](const Item& pad) -> bool {
                const std::size_t dot = pad.owner.find('.');
                if (dot == std::string::npos || dot == 0) return false;
                const auto pit = comp_pads.find(pad.owner.substr(0, dot));
                if (pit == comp_pads.end()) return false;
                if (pit->second.size() == 2) {
                    std::size_t own_count = 0, other_count = 0;
                    bool all_smd = true;
                    for (const Item* other : pit->second) {
                        if (other->first != other->last) all_smd = false;
                        if (other->net == job.net) ++own_count;
                        else if (board.references.count(other->net) == 0) ++other_count;
                    }
                    return all_smd && own_count == 1 && other_count == 1;
                }
                return pit->second.size() > 2;
            };
            std::vector<std::optional<std::size_t>> smd_pad(job.terminals.size());
            std::vector<char> is_shunt_cap(job.terminals.size(), 0);
            struct HotSeed {
                std::size_t pad_id = 0;
                Point centre{};
                std::vector<std::size_t> direct_items;
                std::vector<std::size_t> surface_items;
                double amps = 0.0;
            };
            std::vector<HotSeed> hot_seeds;
            for (std::size_t t = 0; t < job.terminals.size(); ++t) {
                if (!state.taps.empty() && !state.taps[t].empty()) continue;
                const bool t_done = state.done[t] != 0 || reaches_own_plane(world, job.net, job.terminals[t].items);
                if (!t_done) continue;
                smd_pad[t] = outer_smd_pad_id(t);
                if (!smd_pad[t]) continue;
                const Item& pad = board.fixed[*smd_pad[t]];
                const std::size_t dot = pad.owner.find('.');
                if (dot == std::string::npos || dot == 0) continue;
                const auto pit = comp_pads.find(pad.owner.substr(0, dot));
                if (pit == comp_pads.end()) continue;
                if (pit->second.size() == 2) {
                    std::size_t own_count = 0, ref_count = 0, other_count = 0;
                    bool all_smd = true;
                    for (const Item* other : pit->second) {
                        if (other->first != other->last) all_smd = false;
                        if (other->net == job.net) ++own_count;
                        else if (board.references.count(other->net) != 0) ++ref_count;
                        else ++other_count;
                    }
                    if (all_smd && own_count == 1 && ref_count == 1 && job.terminals[t].items.size() == 1) {
                        is_shunt_cap[t] = 1;
                    } else if (all_smd && own_count == 1 && other_count == 1) {
                        hot_seeds.push_back({*smd_pad[t], job.terminals[t].centre, job.terminals[t].items, with_stubs(t), part_amps_of(t)});
                    }
                } else if (pit->second.size() > 2) {
                    hot_seeds.push_back({*smd_pad[t], job.terminals[t].centre, job.terminals[t].items, with_stubs(t), part_amps_of(t)});
                }
            }
            if (!job.planted.empty()) {
                std::map<std::string, double> all_part_amps = part_total_amps;
                std::vector<std::string> planted_owners;
                std::map<std::string, std::size_t> planted_best_pad;
                std::map<std::string, double> planted_best_area;
                for (const std::size_t id : job.planted) {
                    const Item& pad = board.fixed[id];
                    if (pad.kind != ItemKind::pad || pad.owner.empty()) continue;
                    const BranchNode bn = branch_node(board, pad, pads_named(board, pad));
                    const double cur = bn.fed + bn.drawn;
                    if (cur > 0.0) {
                        const std::string ref = part_prefix(pad.owner);
                        if (!ref.empty()) all_part_amps[ref] += cur;
                    }
                    if (!is_outer_signal_smd(pad) || board.taps.count(pad.owner) != 0) continue;
                    const double area = box_area(pad.shape.bound());
                    const auto [it, inserted] = planted_best_pad.emplace(pad.owner, id);
                    if (inserted) {
                        planted_owners.push_back(pad.owner);
                        planted_best_area[pad.owner] = area;
                    } else if (area > planted_best_area[pad.owner]) {
                        it->second = id;
                        planted_best_area[pad.owner] = area;
                    }
                }
                for (const std::string& owner : planted_owners) {
                    const std::size_t seed_pad_id = planted_best_pad[owner];
                    const Item& pad = board.fixed[seed_pad_id];
                    if (!is_hot_seed_pad(pad)) continue;
                    double pin_cur = 0.0;
                    if (const auto pit = board.pin_current.find(pad.owner); pit != board.pin_current.end() && board.taps.count(pad.owner) == 0)
                        pin_cur = std::abs(pit->second);
                    const std::string ref = part_prefix(pad.owner);
                    const auto p_it = all_part_amps.find(ref);
                    const double seed_amps = p_it == all_part_amps.end() ? pin_cur : std::max(pin_cur, p_it->second);
                    hot_seeds.push_back({seed_pad_id, centre_of(pad), {seed_pad_id}, {seed_pad_id}, seed_amps});
                }
            }
            if (std::none_of(is_shunt_cap.begin(), is_shunt_cap.end(), [](char c) { return c != 0; }) || hot_seeds.empty()) {
                return;
            }
            const auto connected_pads_on_layer = [&](std::size_t src_id, std::size_t dst_id, std::size_t face) -> bool {
                if (src_id == dst_id) return true;
                std::vector<std::size_t> bfs{src_id};
                std::set<std::size_t> seen{src_id};
                for (std::size_t head = 0; head < bfs.size(); ++head) {
                    Item probe = world.item(bfs[head]);
                    probe.first = face;
                    probe.last = face;
                    world.each_meeting(probe, [&](std::size_t oid) {
                        if (seen.count(oid) != 0) return;
                        const Item& other = world.item(oid);
                        if (other.net != job.net || other.kind == ItemKind::keepout || other.sense) return;
                        if (other.first > face || face > other.last) return;
                        seen.insert(oid);
                        bfs.push_back(oid);
                    });
                    if (seen.count(dst_id) != 0) return true;
                }
                return false;
            };
            const double reach = constants::power_cap_bridge_reach.value;
            const double cluster_span = constants::power_cap_cluster_span.value;
            const Nm hot_floor = std::min(entry.track, static_cast<Nm>(hot_loop_bridge_min_track.value));
            struct JoinedAnchor {
                std::size_t pad_id = 0;
                Point centre{};
                std::vector<std::size_t> direct_items;
                std::vector<std::size_t> surface_items;
            };
            for (const HotSeed& seed : hot_seeds) {
                if (!world.present(seed.pad_id)) continue;
                const Item& pad_a = board.fixed[seed.pad_id];
                const std::size_t face_a = pad_a.first;
                const Box box_a = pad_a.shape.bound();
                std::vector<std::size_t> member_pads{seed.pad_id};
                std::set<std::size_t> in_cluster;
                std::vector<std::size_t> pool;
                bool grew = true;
                while (grew) {
                    grew = false;
                    for (std::size_t b = 0; b < job.terminals.size(); ++b) {
                        if (in_cluster.count(b) != 0 || !is_shunt_cap[b] || !smd_pad[b]) continue;
                        const Item& pad_b = board.fixed[*smd_pad[b]];
                        if (pad_b.first != face_a || pad_b.last != face_a) continue;
                        const Box box_b = pad_b.shape.bound();
                        if (box_gap(box_a, box_b) > cluster_span) continue;
                        bool near_member = false;
                        for (const std::size_t m_pad_id : member_pads) {
                            const Box box_m = board.fixed[m_pad_id].shape.bound();
                            if (box_gap(box_m, box_b) <= reach) {
                                near_member = true;
                                break;
                            }
                        }
                        if (!near_member) continue;
                        in_cluster.insert(b);
                        member_pads.push_back(*smd_pad[b]);
                        pool.push_back(b);
                        grew = true;
                    }
                }
                if (pool.empty()) continue;
                std::vector<JoinedAnchor> joined_anchors{{seed.pad_id, seed.centre, seed.direct_items, seed.surface_items}};
                for (std::size_t idx = pool.size(); idx > 0; --idx) {
                    const std::size_t t = pool[idx - 1];
                    if (connected_pads_on_layer(*smd_pad[t], seed.pad_id, face_a)) {
                        joined_anchors.push_back({*smd_pad[t], job.terminals[t].centre, job.terminals[t].items, with_stubs(t)});
                        pool.erase(pool.begin() + static_cast<std::ptrdiff_t>(idx - 1));
                    }
                }
                while (!pool.empty()) {
                    std::size_t best_idx = pool.size();
                    std::size_t best_j = 0;
                    double best_g = std::numeric_limits<double>::max();
                    for (std::size_t idx = 0; idx < pool.size(); ++idx) {
                        const std::size_t u = pool[idx];
                        const Box box_u = board.fixed[*smd_pad[u]].shape.bound();
                        for (std::size_t j = 0; j < joined_anchors.size(); ++j) {
                            const double g = box_gap(box_u, board.fixed[joined_anchors[j].pad_id].shape.bound());
                            if (g < best_g) {
                                best_g = g;
                                best_idx = idx;
                                best_j = j;
                            }
                        }
                    }
                    if (best_idx == pool.size()) break;
                    const std::size_t u = pool[best_idx];
                    pool.erase(pool.begin() + static_cast<std::ptrdiff_t>(best_idx));
                    const Box box_u = board.fixed[*smd_pad[u]].shape.bound();
                    std::vector<std::size_t> targets(joined_anchors.size());
                    std::iota(targets.begin(), targets.end(), std::size_t{0});
                    std::stable_sort(targets.begin(), targets.end(), [&](std::size_t lhs, std::size_t rhs) {
                        const double gl = box_gap(box_u, board.fixed[joined_anchors[lhs].pad_id].shape.bound());
                        const double gr = box_gap(box_u, board.fixed[joined_anchors[rhs].pad_id].shape.bound());
                        if (gl != gr) return gl < gr;
                        return length_of(job.terminals[u].centre, joined_anchors[lhs].centre) <
                               length_of(job.terminals[u].centre, joined_anchors[rhs].centre);
                    });
                    SearchSetup link_s = setup.search;
                    const double amps_u = state.amps.empty() ? 0.0 : state.amps[u];
                    link_s.amps = std::max(amps_u, seed.amps);
                    link_s.min_track = std::max(link_s.min_track, hot_floor);
                    if (is_bulk && seed.amps >= constants::power_redundant_via_amps.value)
                        link_s.min_track = std::max(link_s.min_track, bulk_min_w);
                    const std::size_t u_mark = world.mark();
                    std::vector<std::size_t> u_ids;
                    double u_len = 0.0;
                    bool linked = false;
                    for (const std::size_t j : targets) {
                        const JoinedAnchor& target = joined_anchors[j];
                        if (j != best_j && box_gap(box_u, board.fixed[target.pad_id].shape.bound()) > reach) break;
                        if (connected_pads_on_layer(*smd_pad[u], target.pad_id, face_a)) {
                            linked = true;
                            break;
                        }
                        const bool clamp_v = (target.pad_id == seed.pad_id);
                        const bool direct_ok = try_direct_link_items(job.terminals[u].items, target.direct_items, face_a, link_s, u_ids, u_len, clamp_v, hot_floor);
                        const bool surface_ok = !direct_ok && route_surface_link(with_stubs(u), target.surface_items, link_s, u_ids, u_len);
                        const double bridge_cap = std::min(
                            static_cast<double>(surface_bridge_max_len.value),
                            surface_bridge_detour_ratio.value * length_of(job.terminals[u].centre, target.centre) +
                                static_cast<double>(surface_bridge_detour_slack.value));
                        if (direct_ok || (surface_ok && u_len <= bridge_cap)) {
                            const std::vector<std::size_t> check_ids = copper_from(world, job.net, {target.pad_id});
                            if (connected_pads_on_layer(*smd_pad[u], target.pad_id, face_a) && world.pour_holds(job.net) &&
                                load_of(world, check_ids, BranchCluster::finished).sound &&
                                plane_cluster_sound(world, job.net, {target.pad_id}, total_stated)) {
                                linked = true;
                                break;
                            }
                        }
                        world.rollback(u_mark);
                        u_ids.clear();
                    }
                    if (!linked) {
                        world.rollback(u_mark);
                        continue;
                    }
                    joined_anchors.push_back({*smd_pad[u], job.terminals[u].centre, job.terminals[u].items, with_stubs(u)});
                    if (!u_ids.empty()) {
                        state.outcome.length += u_len;
                        state.items.insert(state.items.end(), u_ids.begin(), u_ids.end());
                        state.drops[u].insert(state.drops[u].end(), u_ids.begin(), u_ids.end());
                    }
                }
            }
        };
        bridge_hot_loop_power_caps();
    } else {
        state.outcome.links = job.terminals.size() - 1;
        state.outcome.least_width = 0;
        std::vector<char> joined(job.terminals.size(), 0);
        const std::vector<std::vector<std::size_t>>& stubbed = state.stubs;
        if (state.sensed.size() != job.terminals.size()) state.sensed.assign(job.terminals.size(), {});
        std::vector<double> fed_of;
        std::vector<double> drawn_of;
        std::vector<double> carried;
        const NetBalance bal = balance_of(world.board(), job, &fed_of, &drawn_of, &carried);
        const double fed = bal.fed;
        const double drawn = bal.drawn;
        const double whole = bal.whole;
        const bool balanced = bal.balanced;
        const double load_floor = bal.load_floor;
        std::size_t taken = 0, root = job.terminals.size();
        std::vector<std::size_t> sense_order;
        for (std::size_t index = 0; index < job.terminals.size(); ++index) {
            if (state.taps.empty() || state.taps[index].empty()) {
                if (root == job.terminals.size() || carried[index] > carried[root]) root = index;
                continue;
            }
            joined[index] = 1;
            if (!state.sensed[index].empty()) {
                ++taken;
                continue;
            }
            sense_order.push_back(index);
        }
        if (!sense_order.empty() && !setup.defer_senses) {
            const auto run_senses = [&](const std::vector<std::size_t>& order, std::vector<std::size_t>& missed) {
                std::size_t count = 0;
                for (const std::size_t index : order) {
                    SearchSetup own = setup.search;
                    own.off_plane = true;
                    own.sense = world.item(job.terminals[index].items.front()).owner;
                    std::vector<std::size_t> from = job.terminals[index].items;
                    from.insert(from.end(), stubbed[index].begin(), stubbed[index].end());
                    SearchResult found;
                    std::vector<std::size_t> added;
                    if (!lay_admitted(world, own, [&](const SearchSetup& wanted) {
                            SearchResult result = find_path(world, wanted, job.net, from, state.taps[index]);
                            opened += result.opened;
                            return result;
                        }, found, added)) {
                        missed.push_back(index);
                        note_walls(world, found.blockers, fixed, job.net, job.terminals[index].centre, tally, state.wall_items);
                        state.outcome.spent = state.outcome.spent || found.exhausted;
                        state.outcome.failure += (state.outcome.failure.empty() ? "" : "; ") + world.item(job.terminals[index].items.front()).owner + " could not be taken on its own track to " +
                                                 world.item(state.taps[index].front()).owner + ", where it must sense" + spurned_note(found.spurned);
                        continue;
                    }
                    ++count;
                    state.sensed[index] = added;
                    state.sensed_length += found.path->length;
                    state.sensed_vias += found.path->vias;
                    state.items.insert(state.items.end(), added.begin(), added.end());
                }
                return count;
            };
            const std::size_t sense_mark = world.mark();
            const std::vector<std::vector<std::size_t>> saved_sensed = state.sensed;
            const double saved_len = state.sensed_length;
            const std::size_t saved_vias = state.sensed_vias;
            const std::vector<std::size_t> saved_items = state.items;
            const NetOutcome saved_outcome = state.outcome;
            const std::vector<std::size_t> saved_walls = state.wall_items;
            std::vector<std::size_t> missed;
            std::size_t got = run_senses(sense_order, missed);
            if (!missed.empty() && missed.size() < sense_order.size()) {
                std::vector<std::size_t> retry = missed;
                for (const std::size_t index : sense_order)
                    if (std::find(missed.begin(), missed.end(), index) == missed.end()) retry.push_back(index);
                world.rollback(sense_mark);
                state.sensed = saved_sensed;
                state.sensed_length = saved_len;
                state.sensed_vias = saved_vias;
                state.items = saved_items;
                state.outcome = saved_outcome;
                state.wall_items = saved_walls;
                std::vector<std::size_t> retry_missed;
                const std::size_t retry_got = run_senses(retry, retry_missed);
                if (retry_got > got) {
                    got = retry_got;
                } else {
                    world.rollback(sense_mark);
                    state.sensed = saved_sensed;
                    state.sensed_length = saved_len;
                    state.sensed_vias = saved_vias;
                    state.items = saved_items;
                    state.outcome = saved_outcome;
                    state.wall_items = saved_walls;
                    std::vector<std::size_t> dummy;
                    got = run_senses(sense_order, dummy);
                }
            }
            taken += got;
        } else if (setup.defer_senses) {
            state.outcome.links -= std::min(state.outcome.links, sense_order.size());
        }
        state.outcome.joined = taken;
        state.outcome.length = state.sensed_length;
        state.outcome.vias = state.sensed_vias;
        std::vector<std::size_t> tree;
        std::vector<Point> reached;
        std::size_t plain = 0;
        for (std::size_t index = 0; index < job.terminals.size(); ++index) plain += joined[index] ? 0 : 1;
        const bool rejoining = !state.paths.empty();
        const auto held = [&](std::size_t index) {
            std::vector<std::size_t> from = job.terminals[index].items;
            from.insert(from.end(), stubbed[index].begin(), stubbed[index].end());
            return copper_from(world, job.net, std::move(from));
        };
        const auto take = [&](const std::vector<std::size_t>& group) {
            std::size_t members = 0;
            for (std::size_t index = 0; index < job.terminals.size(); ++index) {
                if (joined[index] || !std::binary_search(group.begin(), group.end(), job.terminals[index].items.front())) continue;
                joined[index] = 1;
                reached.push_back(job.terminals[index].centre);
                ++members;
            }
            return members;
        };
        if (root != job.terminals.size() && !senses_only) {
            tree = job.terminals[root].items;
            tree.insert(tree.end(), stubbed[root].begin(), stubbed[root].end());
            if (rejoining) {
                tree = held(root);
                take(tree);
                std::size_t groups = 1;
                std::vector<char> counted = joined;
                for (std::size_t index = 0; index < job.terminals.size(); ++index) {
                    if (counted[index]) continue;
                    const std::vector<std::size_t> group = held(index);
                    for (std::size_t other = index; other < job.terminals.size(); ++other)
                        if (!counted[other] && std::binary_search(group.begin(), group.end(), job.terminals[other].items.front())) counted[other] = 1;
                    ++groups;
                }
                state.outcome.joined = taken + plain - groups;
                for (const State::Laid& laid : state.paths) {
                    state.outcome.length += laid.length;
                    state.outcome.vias += laid.vias;
                }
            } else {
                reached.push_back(job.terminals[root].centre);
                joined[root] = 1;
            }
        }
        std::vector<char> connected = joined;
        const auto part_of_term = [&](std::size_t tidx) -> std::string {
            for (const std::size_t id : job.terminals[tidx].items) {
                const std::string& own = world.item(id).owner;
                const std::size_t dot = own.find('.');
                if (dot != std::string::npos && dot > 0) return own.substr(0, dot);
            }
            return {};
        };
        bool bridged_any = false;
        if (!senses_only && !rejoining && whole > 0.0) {
            struct StubEntry {
                std::size_t term = 0;
                std::size_t layer = 0;
                Point tip{};
                Nm row_coord = 0;
                Nm radius = 0;
            };
            using BankKey = std::tuple<std::string, std::size_t, bool, bool, Nm>;
            std::map<BankKey, std::vector<StubEntry>> bank_groups;
            for (std::size_t t = 0; t < job.terminals.size(); ++t) {
                if ((joined[t] && t != root) || job.terminals[t].items.empty() || stubbed[t].size() != 1 || !world.present(stubbed[t].front())) continue;
                const Item& sp = world.item(stubbed[t].front());
                if (sp.kind != ItemKind::track || sp.shape.count < 2 || sp.sense) continue;
                const Point p0 = sp.shape.core[0], p1 = sp.shape.core[1];
                const bool horiz = p0.y == p1.y && p0.x != p1.x;
                const bool vert = p0.x == p1.x && p0.y != p1.y;
                if (!horiz && !vert) continue;
                const Point p_tip = length_of(p1, job.terminals[t].centre) >= length_of(p0, job.terminals[t].centre) ? p1 : p0;
                const Point p_base = p_tip == p1 ? p0 : p1;
                const bool positive = horiz ? (p_tip.x > p_base.x) : (p_tip.y > p_base.y);
                const Nm tip_axis_coord = horiz ? p_tip.x : p_tip.y;
                const Nm row_coord = horiz ? p_tip.y : p_tip.x;
                const std::string part_name = part_of_term(t);
                if (part_name.empty()) continue;
                bank_groups[{part_name, sp.first, horiz, positive, tip_axis_coord}].push_back({t, sp.first, p_tip, row_coord, sp.shape.radius});
            }
            const Board& b_board = world.board();
            for (auto& [key, entries] : bank_groups) {
                if (entries.size() < 2) continue;
                std::sort(entries.begin(), entries.end(), [](const StubEntry& a, const StubEntry& b) {
                    return a.row_coord != b.row_coord ? a.row_coord < b.row_coord : a.term < b.term;
                });
                for (std::size_t idx = 0; idx + 1 < entries.size(); ++idx) {
                    const StubEntry& a = entries[idx];
                    const StubEntry& b = entries[idx + 1];
                    if (a.tip == b.tip) continue;
                    const double seg_len = length_of(a.tip, b.tip);
                    if (seg_len > static_cast<double>(2 * setup.search.neck)) continue;
                    const Nm rad = std::max(a.radius, b.radius);
                    const Item seg{ItemKind::track, job.net, a.layer, a.layer, capsule(a.tip, b.tip, rad), 0, {}, 0};
                    if (!within(seg.shape, b_board.outline, b_board.rules.edge_clearance) || !world.conflicts(seg).empty() ||
                        track_crosses_split(b_board, seg)) {
                        continue;
                    }
                    const std::size_t bmark = world.mark();
                    const std::size_t seg_id = world.add(seg);
                    if (!world.pour_holds(job.net) || !load_of(world, {seg_id}, BranchCluster::growing, load_floor).sound) {
                        world.rollback(bmark);
                        continue;
                    }
                    const Nm seg_w = 2 * rad;
                    state.items.push_back(seg_id);
                    state.paths.push_back({{seg_id}, seg_len, 0});
                    ++state.outcome.joined;
                    state.outcome.length += seg_len;
                    if (seg_w > 0) state.outcome.least_width = state.outcome.least_width == 0 ? seg_w : std::min(state.outcome.least_width, seg_w);
                    bridged_any = true;
                }
            }
            if (bridged_any && root != job.terminals.size()) {
                tree = held(root);
                take(tree);
                connected = joined;
            }
        }
        const bool expand_group = rejoining || bridged_any;
        struct DeferredPick {
            std::size_t pick = 0;
            std::vector<std::size_t> pick_members;
            std::vector<std::size_t> group;
            std::vector<std::size_t> ends;
            SearchSetup loaded;
            double pick_carried = 0.0;
            bool small_single_tap = false;
            std::string part;
        };
        std::vector<DeferredPick> deferred_retries;
        const Net& net_entry = world.board().nets[static_cast<std::size_t>(job.net)];
        const double low_tap_a = low_current_tap_amps.value;
        const auto try_connect_pick = [&](std::size_t pick, const std::vector<std::size_t>& pick_members,
                                          const std::vector<std::size_t>& group, const std::vector<std::size_t>& ends,
                                          SearchSetup loaded, double nearest, double pick_carried,
                                          bool small_single_tap, bool record_failure) -> bool {
            loaded.budget = std::max(static_cast<std::size_t>(constants::budget_floor.value), static_cast<std::size_t>(static_cast<double>(loaded.budget) * nearest / constants::budget_span.value));
            const bool both_sides = fed > 0.0 && drawn > 0.0;
            double pick_fed = 0.0, pick_drawn = 0.0;
            for (const std::size_t member : pick_members) {
                pick_fed += fed_of[member];
                pick_drawn += drawn_of[member];
            }
            const bool pick_needs_feed = both_sides && balanced && pick_drawn > 0.0 && pick_fed == 0.0;
            const bool pick_needs_draw = both_sides && balanced && pick_fed > 0.0 && pick_drawn == 0.0;
            const auto collect_anchors = [&](const std::unordered_set<std::size_t>& pool, std::size_t* term_count) {
                std::vector<std::size_t> anchors;
                if (term_count) *term_count = 0;
                for (std::size_t t = 0; t < job.terminals.size(); ++t) {
                    if (!connected[t]) continue;
                    const bool ok_term = pick_needs_feed ? (fed_of[t] > 0.0)
                                       : pick_needs_draw ? (drawn_of[t] > 0.0)
                                                         : (carried[t] > 0.0);
                    if (!ok_term) continue;
                    bool any_present = false;
                    for (const std::size_t id : job.terminals[t].items) {
                        if (pool.count(id) != 0) {
                            anchors.push_back(id);
                            any_present = true;
                        }
                    }
                    if (any_present && term_count) ++(*term_count);
                }
                if (anchors.empty() && root < job.terminals.size()) {
                    for (const std::size_t id : job.terminals[root].items) {
                        if (pool.count(id) != 0) anchors.push_back(id);
                    }
                }
                return anchors;
            };
            std::map<std::tuple<std::size_t, std::size_t, std::int64_t>, std::vector<std::size_t>> goals_cache;
            const auto goals_for = [&](double req_amps) -> std::vector<std::size_t> {
                if (req_amps <= 0.0) return tree;
                const auto cache_key = std::make_tuple(
                    world.changes(), tree.size(),
                    static_cast<std::int64_t>(std::llround(req_amps * constants::amps_cache_scale.value)));
                const auto cache_it = goals_cache.find(cache_key);
                if (cache_it != goals_cache.end()) return cache_it->second;
                const auto compute_goals = [&]() -> std::vector<std::size_t> {
                    std::unordered_set<std::size_t> tree_set;
                    tree_set.reserve(tree.size());
                    for (const std::size_t id : tree) {
                        if (world.present(id)) {
                            const Item& it = world.item(id);
                            if (it.net == job.net && it.kind != ItemKind::keepout && !it.sense) tree_set.insert(id);
                        }
                    }
                    if (tree_set.empty()) return tree;
                    const Board& gb = world.board();
                    const Nm default_drill = gb.rules.vias[gb.rules.classes[net_entry.net_class].via].drill;
                    std::size_t anchor_terms = 0;
                    const std::vector<std::size_t> anchors = collect_anchors(tree_set, &anchor_terms);
                    if (anchors.empty()) return tree;
                    const bool use_existing = (pick_needs_feed || pick_needs_draw) && anchor_terms == 1 && req_amps > 0.0;
                    std::unordered_map<std::size_t, double> existing_amps;
                    if (use_existing) {
                        std::vector<std::size_t> comp_ids(tree_set.begin(), tree_set.end());
                        std::sort(comp_ids.begin(), comp_ids.end());
                        std::unordered_map<std::size_t, std::size_t> comp_slot;
                        comp_slot.reserve(comp_ids.size());
                        for (std::size_t i = 0; i < comp_ids.size(); ++i) comp_slot.emplace(comp_ids[i], i);
                        std::vector<std::vector<std::size_t>> touching_tree(comp_ids.size());
                        std::vector<BranchNode> tree_nodes;
                        tree_nodes.reserve(comp_ids.size());
                        for (std::size_t i = 0; i < comp_ids.size(); ++i) {
                            const Item& item = world.item(comp_ids[i]);
                            tree_nodes.push_back(branch_node(gb, item, pads_named(gb, item)));
                            world.each_meeting(item, [&](std::size_t nb) {
                                if (nb == comp_ids[i]) return;
                                const auto sit = comp_slot.find(nb);
                                if (sit != comp_slot.end()) touching_tree[i].push_back(sit->second);
                            });
                        }
                        std::vector<char> seen_comp(comp_ids.size(), 0);
                        for (std::size_t seed = 0; seed < comp_ids.size(); ++seed) {
                            if (seen_comp[seed]) continue;
                            std::vector<std::size_t> comp{seed};
                            seen_comp[seed] = 1;
                            for (std::size_t head = 0; head < comp.size(); ++head) {
                                for (const std::size_t nb : touching_tree[comp[head]]) {
                                    if (!seen_comp[nb]) {
                                        seen_comp[nb] = 1;
                                        comp.push_back(nb);
                                    }
                                }
                            }
                            std::vector<BranchNode> sub_nodes;
                            sub_nodes.reserve(comp.size());
                            bool has_current = false;
                            for (const std::size_t idx : comp) {
                                sub_nodes.push_back(tree_nodes[idx]);
                                if (tree_nodes[idx].fed > 0.0 || tree_nodes[idx].drawn > 0.0) has_current = true;
                            }
                            if (!has_current) continue;
                            std::vector<std::size_t> local_of(comp_ids.size(), comp.size());
                            for (std::size_t i = 0; i < comp.size(); ++i) local_of[comp[i]] = i;
                            std::vector<std::vector<std::size_t>> sub_touching(comp.size());
                            for (std::size_t i = 0; i < comp.size(); ++i) {
                                for (const std::size_t nb : touching_tree[comp[i]]) {
                                    if (local_of[nb] < comp.size()) sub_touching[i].push_back(local_of[nb]);
                                }
                            }
                            std::vector<const Item*> sub_items;
                            sub_items.reserve(comp.size());
                            for (const std::size_t idx : comp) sub_items.push_back(&world.item(comp_ids[idx]));
                            assign_via_gangs(gb, sub_items, sub_touching, sub_nodes);
                            const std::vector<double> amps = branch_amps(sub_nodes, sub_touching, BranchCluster::growing);
                            for (std::size_t i = 0; i < comp.size(); ++i) {
                                existing_amps[comp_ids[comp[i]]] = amps[i];
                            }
                        }
                    }
                    const auto wire_req = [&](std::size_t id) -> double {
                        if (!use_existing) return req_amps;
                        const auto it = existing_amps.find(id);
                        const double cur_a = it != existing_amps.end() ? it->second : 0.0;
                        return std::min(whole, req_amps + cur_a);
                    };
                    const auto is_capable_nonvia = [&](std::size_t id, const Item& it) {
                        if (it.kind == ItemKind::pad) return true;
                        if (it.kind == ItemKind::track) return 2 * it.shape.radius >= carry_width(gb, it, wire_req(id));
                        return false;
                    };
                    std::vector<std::size_t> nonvia_ids;
                    std::unordered_map<std::size_t, std::size_t> nonvia_idx;
                    for (const std::size_t id : tree_set) {
                        const Item& it = world.item(id);
                        if (is_capable_nonvia(id, it)) {
                            nonvia_idx[id] = nonvia_ids.size();
                            nonvia_ids.push_back(id);
                        }
                    }
                    std::vector<std::size_t> piece(nonvia_ids.size());
                    std::iota(piece.begin(), piece.end(), std::size_t{0});
                    const auto find_piece = [&](std::size_t x) {
                        while (piece[x] != x) {
                            piece[x] = piece[piece[x]];
                            x = piece[x];
                        }
                        return x;
                    };
                    for (std::size_t i = 0; i < nonvia_ids.size(); ++i) {
                        world.each_meeting(world.item(nonvia_ids[i]), [&](std::size_t nb) {
                            const auto it = nonvia_idx.find(nb);
                            if (it != nonvia_idx.end() && it->second > i) {
                                piece[find_piece(i)] = find_piece(it->second);
                            }
                        });
                    }
                    for (std::size_t i = 0; i < nonvia_ids.size(); ++i) piece[i] = find_piece(i);
                    std::vector<std::size_t> capable;
                    std::vector<std::size_t> queue;
                    std::unordered_set<std::size_t> seen;
                    const auto admit = [&](std::size_t id) {
                        if (seen.insert(id).second) {
                            capable.push_back(id);
                            queue.push_back(id);
                        }
                    };
                    for (const std::size_t id : anchors) admit(id);
                    std::unordered_set<std::size_t> pending_vias;
                    while (!queue.empty()) {
                        for (std::size_t qhead = 0; qhead < queue.size(); ++qhead) {
                            const std::size_t u = queue[qhead];
                            const Item& u_it = world.item(u);
                            world.each_meeting(u_it, [&](std::size_t v) {
                                if (v == u || tree_set.count(v) == 0 || seen.count(v) != 0) return;
                                const Item& v_it = world.item(v);
                                if (v_it.kind == ItemKind::via) {
                                    pending_vias.insert(v);
                                } else if (is_capable_nonvia(v, v_it)) {
                                    admit(v);
                                }
                            });
                        }
                        queue.clear();
                        if (pending_vias.empty()) break;
                        std::vector<std::size_t> cand_vias;
                        for (const std::size_t vid : pending_vias) {
                            if (seen.count(vid) == 0) cand_vias.push_back(vid);
                        }
                        pending_vias.clear();
                        if (cand_vias.empty()) break;
                        struct ViaInfo {
                            std::size_t id = 0;
                            std::vector<std::size_t> capable_pieces;
                            std::vector<std::size_t> all_pieces;
                        };
                        std::vector<ViaInfo> infos;
                        infos.reserve(cand_vias.size());
                        for (const std::size_t vid : cand_vias) {
                            ViaInfo info{vid, {}, {}};
                            world.each_meeting(world.item(vid), [&](std::size_t nb) {
                                const auto pit = nonvia_idx.find(nb);
                                if (pit == nonvia_idx.end()) return;
                                const std::size_t p = piece[pit->second];
                                info.all_pieces.push_back(p);
                                if (seen.count(nb) != 0) info.capable_pieces.push_back(p);
                            });
                            std::sort(info.all_pieces.begin(), info.all_pieces.end());
                            info.all_pieces.erase(std::unique(info.all_pieces.begin(), info.all_pieces.end()), info.all_pieces.end());
                            std::sort(info.capable_pieces.begin(), info.capable_pieces.end());
                            info.capable_pieces.erase(std::unique(info.capable_pieces.begin(), info.capable_pieces.end()), info.capable_pieces.end());
                            infos.push_back(std::move(info));
                        }
                        std::map<std::pair<std::size_t, std::size_t>, std::vector<std::size_t>> pair_groups;
                        std::map<std::size_t, std::vector<std::size_t>> single_groups;
                        for (std::size_t idx = 0; idx < infos.size(); ++idx) {
                            const ViaInfo& info = infos[idx];
                            if (info.capable_pieces.empty()) continue;
                            if (info.all_pieces.size() >= 2) {
                                for (const std::size_t cp : info.capable_pieces) {
                                    for (const std::size_t ap : info.all_pieces) {
                                        if (ap == cp) continue;
                                        pair_groups[{std::min(cp, ap), std::max(cp, ap)}].push_back(idx);
                                    }
                                }
                            } else {
                                for (const std::size_t cp : info.capable_pieces) {
                                    single_groups[cp].push_back(idx);
                                }
                            }
                        }
                        const auto admit_group = [&](const std::vector<std::size_t>& idxs) {
                            if (idxs.empty()) return;
                            std::vector<std::size_t> uniq = idxs;
                            std::sort(uniq.begin(), uniq.end());
                            uniq.erase(std::unique(uniq.begin(), uniq.end()), uniq.end());
                            Nm min_drill = std::numeric_limits<Nm>::max();
                            for (const std::size_t idx : uniq) {
                                const Item& vit = world.item(infos[idx].id);
                                const Nm d = vit.drill > 0 ? vit.drill : default_drill;
                                min_drill = std::min(min_drill, d);
                            }
                            double group_req = req_amps;
                            for (const std::size_t idx : uniq) group_req = std::max(group_req, wire_req(infos[idx].id));
                            const std::size_t need = vias_for(group_req, min_drill);
                            if (uniq.size() >= need) {
                                for (const std::size_t idx : uniq) admit(infos[idx].id);
                            }
                        };
                        for (const auto& [key, idxs] : pair_groups) admit_group(idxs);
                        for (const auto& [key, idxs] : single_groups) admit_group(idxs);
                    }
                    return capable.empty() ? tree : capable;
                };
                return goals_cache.emplace(cache_key, compute_goals()).first->second;
            };
            std::vector<std::size_t> goals_now = goals_for(loaded.amps);
            bool walled = false, fenced = false;
            const auto seek = [&](SearchSetup wanted) {
                const std::size_t most = wanted.budget;
                bool back = true;
                for (std::size_t budget = static_cast<std::size_t>(constants::probe_budget.value);; budget *= static_cast<std::size_t>(constants::probe_growth.value), back = !back) {
                    wanted.budget = std::min(budget, most);
                    SearchResult result = back ? find_path(world, wanted, job.net, ends, goals_now) : find_path(world, wanted, job.net, goals_now, ends);
                    opened += result.opened;
                    walled = !result.path && !result.exhausted && back;
                    fenced = !result.path && !result.exhausted && !back;
                    if (result.path || !result.exhausted || wanted.budget == most) return result;
                }
            };
            const auto foreign = [&](const SearchResult& result) {
                std::vector<int> nets;
                if (!result.path) return nets;
                for (const std::size_t id : result.crossed)
                    if (world.present(id) && world.item(id).net != job.net && std::find(nets.begin(), nets.end(), world.item(id).net) == nets.end()) nets.push_back(world.item(id).net);
                return nets;
            };
            std::vector<std::size_t> added;
            bool bridged_orthogonal = false;
            bool bridged_already_joined = false;
            double ortho_len = 0.0;
            Nm ortho_width = 0;
            if (pick_members.size() == 1 && stubbed[pick].size() == 1 && world.present(stubbed[pick].front())) {
                const Item& sp = world.item(stubbed[pick].front());
                if (sp.kind == ItemKind::track && sp.shape.count >= 2 && !sp.sense) {
                    const Point p0 = sp.shape.core[0], p1 = sp.shape.core[1];
                    const bool p_horiz = p0.y == p1.y && p0.x != p1.x;
                    const bool p_vert = p0.x == p1.x && p0.y != p1.y;
                    if (p_horiz || p_vert) {
                        const Point p_tip = length_of(p1, job.terminals[pick].centre) >= length_of(p0, job.terminals[pick].centre) ? p1 : p0;
                        const Point p_base = p_tip == p1 ? p0 : p1;
                        const Item tip_touch_probe{ItemKind::track, job.net, sp.first, sp.first, disc(p_tip, 0), 0, {}, 0};
                        const std::vector<std::size_t> held_now = expand_group ? copper_from(world, job.net, tree) : std::vector<std::size_t>{};
                        for (const std::size_t tid : world.meeting(tip_touch_probe)) {
                            if (tid == stubbed[pick].front()) continue;
                            const Item& t_item = world.item(tid);
                            if (t_item.net != job.net || t_item.kind != ItemKind::track || t_item.first != sp.first || t_item.sense || t_item.shape.count < 2) continue;
                            const bool in_tree = expand_group
                                ? std::binary_search(held_now.begin(), held_now.end(), tid)
                                : std::find(tree.begin(), tree.end(), tid) != tree.end();
                            if (in_tree && touching(disc(p_tip, 0), capsule(t_item.shape.core[0], t_item.shape.core[1], 0))) {
                                bridged_orthogonal = true;
                                bridged_already_joined = true;
                                break;
                            }
                        }
                        if (!bridged_orthogonal) {
                            const std::string pick_part = part_of_term(pick);
                            std::optional<Point> best_t_tip;
                            std::optional<Point> best_t_base;
                            double best_d = 0.0;
                            Nm best_r = sp.shape.radius;
                            std::optional<Point> alt_t_tip;
                            std::optional<Point> alt_t_base;
                            double alt_d = 0.0;
                            Nm alt_r = sp.shape.radius;
                            for (std::size_t tidx = 0; tidx < job.terminals.size(); ++tidx) {
                                if (!connected[tidx] || stubbed[tidx].size() != 1 || !world.present(stubbed[tidx].front())) continue;
                                if (expand_group && std::find(tree.begin(), tree.end(), stubbed[tidx].front()) == tree.end()) continue;
                                const Item& st = world.item(stubbed[tidx].front());
                                if (st.kind != ItemKind::track || st.first != sp.first || st.shape.count < 2 || st.sense) continue;
                                const Point t0 = st.shape.core[0], t1 = st.shape.core[1];
                                const bool t_horiz = t0.y == t1.y && t0.x != t1.x;
                                const bool t_vert = t0.x == t1.x && t0.y != t1.y;
                                if (p_horiz != t_horiz || p_vert != t_vert) continue;
                                const Point t_tip = length_of(t1, job.terminals[tidx].centre) >= length_of(t0, job.terminals[tidx].centre) ? t1 : t0;
                                const Point t_base = t_tip == t1 ? t0 : t1;
                                if (p_horiz && (p_tip.x - p_base.x > 0) != (t_tip.x - t_base.x > 0)) continue;
                                if (p_vert && (p_tip.y - p_base.y > 0) != (t_tip.y - t_base.y > 0)) continue;
                                if (p_tip == t_tip) continue;
                                const double d = length_of(p_tip, t_tip);
                                if (d > static_cast<double>(2 * setup.search.neck)) continue;
                                const bool aligned = (p_horiz && p_tip.x == t_tip.x) || (p_vert && p_tip.y == t_tip.y);
                                if (aligned) {
                                    if (!best_t_tip || d < best_d) {
                                        best_t_tip = t_tip;
                                        best_t_base = t_base;
                                        best_d = d;
                                        best_r = std::max(sp.shape.radius, st.shape.radius);
                                    }
                                } else if (!pick_part.empty() && part_of_term(tidx) == pick_part && d <= constants::power_cap_bridge_reach.value) {
                                    if (!alt_t_tip || d < alt_d) {
                                        alt_t_tip = t_tip;
                                        alt_t_base = t_base;
                                        alt_d = d;
                                        alt_r = std::max(sp.shape.radius, st.shape.radius);
                                    }
                                }
                            }
                            const Board& b = world.board();
                            const NetClass& net_cls = b.rules.classes[net_entry.net_class];
                            const auto try_bridge_pts = [&](const std::vector<Point>& pts, Nm rad_floor, Nm use_w) {
                                if (pts.size() < 2) return false;
                                if (dot128(p_base, p_tip, p_tip, pts[1]) < 0) return false;
                                if (best_t_base && dot128(*best_t_base, *best_t_tip, *best_t_tip, pts[pts.size() - 2]) < 0) return false;
                                const std::size_t bmark = world.mark();
                                std::vector<std::size_t> laid_seg;
                                double len_sum = 0.0;
                                Nm lw = 0;
                                for (std::size_t k = 0; k + 1 < pts.size(); ++k) {
                                    if (pts[k] == pts[k + 1]) continue;
                                    const Item bridge{ItemKind::track, job.net, sp.first, sp.first, capsule(pts[k], pts[k + 1], (std::max(use_w, rad_floor) + 1) / 2), 0, {}, 0};
                                    if (!within(bridge.shape, b.outline, b.rules.edge_clearance) || world.conflict(bridge) || track_crosses_split(b, bridge)) {
                                        world.rollback(bmark);
                                        return false;
                                    }
                                    laid_seg.push_back(world.add(bridge));
                                    len_sum += length_of(pts[k], pts[k + 1]);
                                    lw = lw == 0 ? 2 * bridge.shape.radius : std::min(lw, 2 * bridge.shape.radius);
                                }
                                if (!laid_seg.empty() && load_of(world, laid_seg, BranchCluster::growing, load_floor).sound) {
                                    added = std::move(laid_seg);
                                    bridged_orthogonal = true;
                                    ortho_len = len_sum;
                                    ortho_width = lw;
                                    return true;
                                }
                                world.rollback(bmark);
                                return false;
                            };
                            const bool ortho_inner = sp.first > 0 && sp.first + 1 < b.rules.layers.size();
                            const Nm carry_w = loaded.amps > 0.0 && b.rules.layers[sp.first].copper > 0
                                                   ? width_for(loaded.amps, b.rules.layers[sp.first].copper, ortho_inner)
                                                   : Nm{0};
                            if (best_t_tip) {
                                const Nm want_w = std::max({2 * best_r, net_cls.track, net_entry.min_track, loaded.min_track, carry_w});
                                const Nm min_w = std::max(2 * best_r, net_entry.min_track);
                                std::vector<Nm> try_ws{want_w};
                                if (min_w < try_ws.back()) try_ws.push_back(min_w);
                                if (2 * best_r < try_ws.back()) try_ws.push_back(2 * best_r);
                                for (const Nm w : try_ws)
                                    if (try_bridge_pts({p_tip, *best_t_tip}, 2 * best_r, w)) break;
                            }
                            if (!bridged_orthogonal && alt_t_tip) {
                                best_t_tip = alt_t_tip;
                                best_t_base = alt_t_base;
                                const Nm want_w = std::max({2 * alt_r, net_cls.track, net_entry.min_track, loaded.min_track, carry_w});
                                const Nm min_w = std::max(2 * alt_r, net_entry.min_track);
                                std::vector<Nm> try_ws{want_w};
                                if (min_w < try_ws.back()) try_ws.push_back(min_w);
                                if (2 * alt_r < try_ws.back()) try_ws.push_back(2 * alt_r);
                                for (const Nm w : try_ws) {
                                    for (const std::vector<Point>& pts : octilinear_paths(p_tip, *alt_t_tip))
                                        if (try_bridge_pts(pts, 2 * alt_r, w)) break;
                                    if (bridged_orthogonal) break;
                                }
                            }
                        }
                    }
                }
            }
            if (bridged_orthogonal) {
                ++state.outcome.joined;
                state.outcome.length += ortho_len;
                if (!bridged_already_joined && ortho_width > 0) {
                    state.outcome.least_width = state.outcome.least_width == 0 ? ortho_width : std::min(state.outcome.least_width, ortho_width);
                    state.items.insert(state.items.end(), added.begin(), added.end());
                    state.paths.push_back({added, ortho_len, 0});
                }
                tree.insert(tree.end(), added.begin(), added.end());
                for (const std::size_t member : pick_members) {
                    tree.insert(tree.end(), job.terminals[member].items.begin(), job.terminals[member].items.end());
                    tree.insert(tree.end(), stubbed[member].begin(), stubbed[member].end());
                    connected[member] = 1;
                    reached.push_back(job.terminals[member].centre);
                }
                if (expand_group) {
                    tree.insert(tree.end(), group.begin(), group.end());
                }
                return true;
            }
            const auto settle = [&](SearchSetup& wanted, SearchResult& result) {
                goals_now = goals_for(wanted.amps);
                SearchSetup trying = wanted;
                for (std::size_t attempt = 0; attempt < static_cast<std::size_t>(constants::merge_tries.value); ++attempt) {
                    Load load;
                    if (lay_jointly(world, trying, seek, result, attempt == 0, added, [&](const SearchResult& laid) { return foreign(laid).empty(); }, true, &load, load_floor)) {
                        return true;
                    }
                    if (load.sound || !result.path || !foreign(result).empty()) return false;
                    if (load.narrow_new) {
                        trying.amps = std::max(trying.amps, load.amps);
                        std::vector<std::size_t> capable_goals = goals_for(trying.amps);
                        const std::unordered_set<std::size_t> keep(goals_now.begin(), goals_now.end());
                        capable_goals.erase(std::remove_if(capable_goals.begin(), capable_goals.end(), [&](std::size_t id) { return keep.count(id) == 0; }), capable_goals.end());
                        if (!capable_goals.empty()) goals_now = std::move(capable_goals);
                    }
                    if (load.narrow_old) {
                        const std::size_t before_goals = goals_now.size();
                        const std::size_t before_shun = trying.shun.size();
                        bool erased_non_pad = false;
                        const auto erase_goal_item = [&](std::size_t id) {
                            if (std::find(ends.begin(), ends.end(), id) != ends.end()) return;
                            if (world.item(id).kind != ItemKind::pad) {
                                const std::size_t n_before = goals_now.size();
                                goals_now.erase(std::remove(goals_now.begin(), goals_now.end(), id), goals_now.end());
                                if (goals_now.size() < n_before) erased_non_pad = true;
                            }
                        };
                        for (const std::size_t id : load.narrow_old_items) erase_goal_item(id);
                        for (const std::size_t id : load.touched) erase_goal_item(id);
                        if (!erased_non_pad) {
                            for (const std::size_t id : load.touched) {
                                if (std::find(ends.begin(), ends.end(), id) != ends.end()) continue;
                                if (goals_now.size() <= 1) break;
                                const Item& ti = world.item(id);
                                if (ti.kind == ItemKind::pad && root < job.terminals.size() &&
                                    std::find(job.terminals[root].items.begin(), job.terminals[root].items.end(), id) != job.terminals[root].items.end())
                                    continue;
                                goals_now.erase(std::remove(goals_now.begin(), goals_now.end(), id), goals_now.end());
                            }
                        }
                        if (!goals_now.empty()) {
                            const std::unordered_set<std::size_t> rem(goals_now.begin(), goals_now.end());
                            std::vector<std::size_t> bfs_q = collect_anchors(rem, nullptr);
                            std::unordered_set<std::size_t> kept(bfs_q.begin(), bfs_q.end());
                            for (std::size_t head = 0; head < bfs_q.size(); ++head) {
                                const std::size_t cur = bfs_q[head];
                                if (!world.present(cur)) continue;
                                world.each_meeting(world.item(cur), [&](std::size_t nb) {
                                    if (nb == cur || rem.count(nb) == 0 || kept.count(nb) != 0) return;
                                    const Item& nb_it = world.item(nb);
                                    if (nb_it.net != job.net || nb_it.sense) return;
                                    if (kept.insert(nb).second) bfs_q.push_back(nb);
                                });
                            }
                            if (!kept.empty()) {
                                goals_now.erase(
                                    std::remove_if(goals_now.begin(), goals_now.end(),
                                                   [&](std::size_t id) { return kept.count(id) == 0; }),
                                    goals_now.end());
                            }
                        }
                        const auto shun_item = [&](std::size_t id) {
                            if (std::find(ends.begin(), ends.end(), id) != ends.end()) return;
                            const Item& touched_item = world.item(id);
                            if (touched_item.kind == ItemKind::pad) return;
                            const bool hugs_goal_pad = std::any_of(goals_now.begin(), goals_now.end(), [&](std::size_t gid) {
                                const Item& g = world.item(gid);
                                return g.kind == ItemKind::pad && g.first <= touched_item.last && touched_item.first <= g.last &&
                                       touching(g.shape, touched_item.shape);
                            });
                            if (!hugs_goal_pad) trying.shun.push_back(id);
                        };
                        for (const std::size_t id : load.narrow_old_items) shun_item(id);
                        for (const std::size_t id : load.touched) shun_item(id);
                        std::sort(trying.shun.begin(), trying.shun.end());
                        trying.shun.erase(std::unique(trying.shun.begin(), trying.shun.end()), trying.shun.end());
                        if (goals_now.empty() || (!load.narrow_new && goals_now.size() == before_goals && trying.shun.size() == before_shun)) return false;
                    }
                    if (!load.narrow_new && !load.narrow_old) return false;
                }
                return false;
            };
            const Board& outer_board = world.board();
            const auto& layers = outer_board.rules.layers;
            const NetClass& net_cls = outer_board.rules.classes[net_entry.net_class];
            bool prefer_outer = false;
            if (net_entry.bulk && whole > 0.0 && !loaded.surface && loaded.sense.empty() && !layers.empty() &&
                layers.front().copper > 0) {
                const Nm outer_need = std::max(net_cls.track, width_for(whole, layers.front().copper, false));
                for (std::size_t l = 1; l + 1 < layers.size(); ++l) {
                    if (outer_board.routable(job.net, l) && layers[l].copper > 0 &&
                        width_for(whole, layers[l].copper, true) > outer_need) {
                        prefer_outer = true;
                        break;
                    }
                }
            }
            SearchSetup through = loaded;
            through.soft_from = fixed;
            SearchResult found;
            bool shut = false;
            std::vector<std::size_t> wall;
            bool laid = false;
            if (prefer_outer) {
                SearchSetup surf = setup.negotiate ? through : loaded;
                surf.surface = true;
                surf.budget = std::min(surf.budget, static_cast<std::size_t>(outer_surface_probe_budget.value));
                goals_now = goals_for(surf.amps);
                SearchResult surf_res = seek(surf);
                if (foreign(surf_res).empty() && settle(surf, surf_res)) {
                    found = std::move(surf_res);
                    laid = true;
                }
            }
            if (!laid) {
                goals_now = goals_for(loaded.amps);
                found = seek(setup.negotiate ? through : loaded);
                shut = walled;
                wall = found.blockers;
                laid = settle(setup.negotiate ? through : loaded, found);
                if (!laid && setup.negotiate && found.path) {
                    goals_now = goals_for(loaded.amps);
                    SearchResult clear = seek(loaded);
                    if (settle(loaded, clear)) {
                        found = std::move(clear);
                        laid = true;
                    }
                }
            }
            if (!laid) {
                through.narrowest = true;
                through.allow_single_bulk_via = false;
                through.min_track = std::min(through.min_track, setup.search.min_track);
                goals_now = goals_for(through.amps);
                SearchResult slim = seek(through);
                const bool spent = found.exhausted;
                const bool fewer = slim.path && (!found.path || (loaded.amps <= 0 && (!setup.negotiate || foreign(slim).size() < foreign(found).size())));
                const bool spurned = found.spurned;
                if (settle(through, slim)) {
                    found = std::move(slim);
                    laid = true;
                }
                if (!laid && balanced &&
                    ((pick_carried > 0.0 && through.amps > pick_carried) ||
                     (net_entry.bulk && small_single_tap && (through.amps >= low_tap_a || through.min_track > net_entry.min_track)))) {
                    SearchSetup tap_through = through;
                    tap_through.amps = pick_carried;
                    tap_through.min_track = (net_entry.bulk && pick_carried >= constants::power_redundant_via_amps.value)
                                                ? std::max(net_entry.min_track, static_cast<Nm>(constants::bulk_rail_min_track.value))
                                                : net_entry.min_track;
                    tap_through.narrowest = true;
                    goals_now = goals_for(tap_through.amps);
                    SearchResult tap_slim = seek(tap_through);
                    if (settle(tap_through, tap_slim)) {
                        found = std::move(tap_slim);
                        laid = true;
                    }
                }
                const Board& b = world.board();
                const NetClass& nc = b.rules.classes[net_entry.net_class];
                const ViaKind& vk = b.rules.vias[nc.via];
                const bool bulk_gang = !loaded.allow_single_bulk_via && net_entry.bulk && loaded.sense.empty() &&
                                       (loaded.amps >= constants::power_redundant_via_amps.value ||
                                        loaded.min_track >= static_cast<Nm>(constants::bulk_rail_min_track.value));
                const auto gang_need_for = [&](const SearchSetup& s) {
                    const bool s_bulk_gang = !s.allow_single_bulk_via && net_entry.bulk && s.sense.empty() &&
                                             (s.amps >= constants::power_redundant_via_amps.value ||
                                              s.min_track >= static_cast<Nm>(constants::bulk_rail_min_track.value));
                    return std::max(s.amps > 0.0 ? vias_for(s.amps, vk.drill) : std::size_t{1},
                                    s_bulk_gang ? static_cast<std::size_t>(constants::bulk_rail_min_vias.value) : std::size_t{1});
                };
                const auto try_small_pad_escape = [&](SearchSetup esc_loaded) {
                    const std::size_t gang_need = gang_need_for(esc_loaded);
                    if (gang_need < 2) return;
                    esc_loaded.min_track = std::min(esc_loaded.min_track, setup.search.min_track);
                    const Nm small_lim = static_cast<Nm>(small_pad_gang_span.value);
                    const auto find_outer_pad = [&](const std::vector<std::size_t>& group_ids, bool require_small, std::size_t& out_face, Point& out_pt) {
                        for (const std::size_t gid : group_ids) {
                            if (!world.present(gid)) continue;
                            const Item& it = world.item(gid);
                            if (it.kind != ItemKind::pad || it.first != it.last) continue;
                            if (it.first != 0 && it.first + 1 != b.rules.layers.size()) continue;
                            const Box pb = it.shape.bound();
                            if (!require_small || std::min(pb.x1 - pb.x0, pb.y1 - pb.y0) < small_lim) {
                                out_face = it.first;
                                out_pt = centre_of(it);
                                return true;
                            }
                        }
                        return false;
                    };
                    const std::vector<std::size_t> capable_tree = goals_for(esc_loaded.amps);
                    std::size_t ends_face = 0, tree_face = 0;
                    Point ends_pt{}, tree_pt{};
                    const bool small_ends = find_outer_pad(ends, true, ends_face, ends_pt);
                    const bool small_tree = find_outer_pad(capable_tree, true, tree_face, tree_pt);
                    const auto layer_mask_of = [&](const std::vector<std::size_t>& ids) {
                        std::vector<char> has(b.rules.layers.size(), 0);
                        for (const std::size_t id : ids) {
                            if (!world.present(id)) continue;
                            const Item& it = world.item(id);
                            if (it.kind == ItemKind::keepout || it.sense) continue;
                            for (std::size_t l = it.first; l <= it.last && l < has.size(); ++l)
                                if (b.rules.layers[l].kind == LayerKind::signal && b.routable(job.net, l)) has[l] = 1;
                        }
                        return has;
                    };
                    const std::vector<char> ends_layers = layer_mask_of(ends);
                    const std::vector<char> tree_layers = layer_mask_of(capable_tree);
                    bool shares_copper_layer = false;
                    for (std::size_t l = 0; l < b.rules.layers.size(); ++l) {
                        if (ends_layers[l] && tree_layers[l]) {
                            shares_copper_layer = true;
                            break;
                        }
                    }
                    const bool cross_layer_gang = !shares_copper_layer;
                    if (small_ends || small_tree) {
                        const bool prev_walled = walled;
                        const bool prev_fenced = fenced;
                        SearchSetup planar = esc_loaded;
                        planar.surface = true;
                        planar.narrowest = true;
                        goals_now = capable_tree;
                        SearchResult p_res = seek(planar);
                        if (settle(planar, p_res)) {
                            found = std::move(p_res);
                            laid = true;
                        } else {
                            walled = prev_walled;
                            fenced = prev_fenced;
                        }
                    }
                    const bool outer_ends = small_ends || (cross_layer_gang && find_outer_pad(ends, false, ends_face, ends_pt));
                    const bool outer_tree = small_tree || (cross_layer_gang && find_outer_pad(capable_tree, false, tree_face, tree_pt));
                    if (!laid && (outer_ends || outer_tree) && b.rules.layers.size() >= 2) {
                        std::vector<bool> sides;
                        if (outer_ends && outer_tree) {
                            sides = {true, false};
                        } else if (outer_ends) {
                            sides = {true};
                        } else {
                            sides = {false};
                        }
                        std::size_t total_hubs_tried = 0;
                        const std::size_t max_total_hubs = static_cast<std::size_t>(constants::escape_max_total_hubs.value);
                        for (const bool escape_ends : sides) {
                            if (laid || total_hubs_tried >= max_total_hubs) break;
                            const std::size_t pad_face = escape_ends ? ends_face : tree_face;
                            const Point pad_pt = escape_ends ? ends_pt : tree_pt;
                            const std::vector<std::size_t>& small_side = escape_ends ? ends : capable_tree;
                            const std::vector<std::size_t>& far_side = escape_ends ? capable_tree : ends;
                            Point far_pt = job.terminals[pick].centre;
                            for (const std::size_t fid : far_side)
                                if (world.present(fid)) {
                                    far_pt = centre_of(world.item(fid));
                                    break;
                                }
                            std::vector<std::size_t> target_layers;
                            const std::size_t opp_outer = pad_face == 0 ? b.rules.layers.size() - 1 : std::size_t{0};
                            if (opp_outer != pad_face && b.routable(job.net, opp_outer)) target_layers.push_back(opp_outer);
                            for (std::size_t l = 0; l < b.rules.layers.size(); ++l)
                                if (l != pad_face && l != opp_outer && b.rules.layers[l].kind == LayerKind::signal && b.routable(job.net, l))
                                    target_layers.push_back(l);
                            const std::size_t cols = static_cast<std::size_t>(std::ceil(std::sqrt(static_cast<double>(gang_need))));
                            const std::size_t rows = (gang_need + cols - 1) / cols;
                            std::vector<std::pair<std::size_t, std::size_t>> shapes;
                            const auto add_shape = [&](std::size_t c, std::size_t r) {
                                for (const auto& s : shapes)
                                    if (s.first == c && s.second == r) return;
                                shapes.emplace_back(c, r);
                            };
                            if (gang_need < static_cast<std::size_t>(small_pad_linear_gang_max.value)) {
                                add_shape(gang_need, 1);
                                add_shape(1, gang_need);
                                add_shape(cols, rows);
                            } else {
                                add_shape(cols, rows);
                                add_shape(rows, cols);
                                if (gang_need <= static_cast<std::size_t>(small_pad_linear_gang_max.value)) {
                                    add_shape(gang_need, 1);
                                    add_shape(1, gang_need);
                                }
                            }
                            const double v_pitch = static_cast<double>(vk.drill + b.rules.hole_spacing);
                            for (const std::size_t dst_layer : target_layers) {
                                if (laid || total_hubs_tried >= max_total_hubs) break;
                                std::size_t exhausted_hubs_on_layer = 0;
                                const Nm w_pad = std::max({nc.track, net_entry.min_track, esc_loaded.min_track,
                                                           b.rules.layers[pad_face].copper > 0 ? width_for(esc_loaded.amps, b.rules.layers[pad_face].copper, false) : Nm{0}});
                                const Nm w_dst = std::max({nc.track, net_entry.min_track, esc_loaded.min_track,
                                                           b.rules.layers[dst_layer].copper > 0 ? width_for(esc_loaded.amps, b.rules.layers[dst_layer].copper, dst_layer > 0 && dst_layer + 1 < b.rules.layers.size()) : Nm{0}});
                                const Nm r_dst = std::max((w_dst + 1) / 2, vk.pad / 2);
                                const auto sp1_radius = [&](Point hub, Point vp) {
                                    const Nm carry_w = carry_width(b, Item{ItemKind::track, job.net, pad_face, pad_face, capsule(hub, vp, (w_pad + 1) / 2), 0, {}, 0}, esc_loaded.amps);
                                    const Nm spoke_w = carry_w > 0 ? std::min(w_pad, carry_w) : w_pad;
                                    return std::max((spoke_w + 1) / 2, vk.pad / 2);
                                };
                                const Nm dam = static_cast<Nm>(constants::pad_mask_dam.value);
                                const Nm vip_in = esc_loaded.strict_dam ? static_cast<Nm>(constants::vip_edge_inset.value) : Nm{0};
                                const Nm scan_step = std::max(setup.search.pitch * 2, vk.pad);
                                const Nm max_esc = static_cast<Nm>(small_pad_escape_reach.value);
                                const Nm vr = vk.pad / 2;
                                const auto spoke_clear = [&](std::size_t layer, Point hub, Point vp, Nm rad) -> bool {
                                    const Item sp{ItemKind::track, job.net, layer, layer, capsule(hub, vp, rad), 0, {}, 0};
                                    return within(sp.shape, b.outline, b.rules.edge_clearance) && !world.conflict(sp) && !track_crosses_split(b, sp);
                                };
                                const auto layer_spokes_ok = [&](std::size_t layer, bool is_pad_face, Point hub, const std::vector<Point>& offsets) -> bool {
                                    const Nm r_hub = is_pad_face ? sp1_radius(hub, hub) : r_dst;
                                    const Item hub_disc{ItemKind::track, job.net, layer, layer, disc(hub, r_hub), 0, {}, 0};
                                    if (!within(hub_disc.shape, b.outline, b.rules.edge_clearance) || world.conflict(hub_disc)) return false;
                                    std::size_t uncovered = 0;
                                    double min_nz_dist = std::numeric_limits<double>::infinity();
                                    for (const Point& off : offsets) {
                                        if (off.x == 0 && off.y == 0) continue;
                                        const Point vp{hub.x + off.x, hub.y + off.y};
                                        const Nm r_spoke = is_pad_face ? sp1_radius(hub, vp) : r_dst;
                                        const Nm r_cov = std::min(r_hub, r_spoke);
                                        const double dist = length_of({0, 0}, off);
                                        if (dist < min_nz_dist) min_nz_dist = dist;
                                        if (dist + static_cast<double>(vr) > static_cast<double>(r_cov)) {
                                            ++uncovered;
                                            if (!spoke_clear(layer, hub, vp, r_spoke)) return false;
                                        }
                                    }
                                    if (uncovered == 0 && std::isfinite(min_nz_dist)) {
                                        bool any_anchor = false;
                                        for (const Point& off : offsets) {
                                            if (off.x == 0 && off.y == 0) continue;
                                            const double dist = length_of({0, 0}, off);
                                            if (dist > min_nz_dist + gang_anchor_tol.value) continue;
                                            const Point vp{hub.x + off.x, hub.y + off.y};
                                            const Nm r_spoke = is_pad_face ? sp1_radius(hub, vp) : r_dst;
                                            if (spoke_clear(layer, hub, vp, r_spoke)) {
                                                any_anchor = true;
                                                break;
                                            }
                                        }
                                        if (!any_anchor) return false;
                                    }
                                    return true;
                                };
                                struct BundleCand {
                                    double score = 0;
                                    Point hub{};
                                };
                                const auto try_ring = [&](Nm min_r, Nm max_r, Nm step_nm, bool exclusive_min, std::size_t site_cap,
                                                          const std::vector<Point>& offsets) {
                                    std::vector<BundleCand> cands;
                                    const std::int64_t span_n = max_r / std::max<Nm>(1, step_nm);
                                    for (std::int64_t gy = -span_n; gy <= span_n; ++gy)
                                        for (std::int64_t gx = -span_n; gx <= span_n; ++gx) {
                                            if (!b.rules.pad_vias && gx == 0 && gy == 0) continue;
                                            const Point hub{pad_pt.x + static_cast<Nm>(gx) * step_nm, pad_pt.y + static_cast<Nm>(gy) * step_nm};
                                            const double d_pad = length_of(pad_pt, hub);
                                            if ((exclusive_min ? d_pad <= static_cast<double>(min_r) : d_pad < static_cast<double>(min_r)) ||
                                                d_pad > static_cast<double>(max_r))
                                                continue;
                                            bool ok = true;
                                            for (const Point& off : offsets) {
                                                const Point vp{hub.x + off.x, hub.y + off.y};
                                                const Item v_it = via(b, job.net, vp);
                                                if (!within(v_it.shape, b.outline, b.rules.edge_clearance) || world.conflict(v_it) ||
                                                    !world.has_pad_mask_dam(v_it, dam, vip_in) || !via_vip_inset_ok(world, v_it)) {
                                                    ok = false;
                                                    break;
                                                }
                                            }
                                            if (ok && (!layer_spokes_ok(pad_face, true, hub, offsets) || !layer_spokes_ok(dst_layer, false, hub, offsets)))
                                                ok = false;
                                            if (ok) cands.push_back({d_pad + length_of(hub, far_pt) / 2.0, hub});
                                        }
                                    std::sort(cands.begin(), cands.end(), [](const BundleCand& a, const BundleCand& b_c) { return a.score < b_c.score; });
                                    std::vector<Point> picked_hubs;
                                    std::vector<Point> rejected_hubs;
                                    std::size_t pour_rejects = 0;
                                    const std::size_t max_pour_probes = static_cast<std::size_t>(constants::escape_max_pour_probes.value);
                                    for (const BundleCand& bc : cands) {
                                        if (picked_hubs.size() >= site_cap) break;
                                        if (std::any_of(picked_hubs.begin(), picked_hubs.end(), [&](Point h) { return length_of(h, bc.hub) < 2.0 * static_cast<double>(vk.pad); }))
                                            continue;
                                        if (std::any_of(rejected_hubs.begin(), rejected_hubs.end(), [&](Point h) { return length_of(h, bc.hub) <= static_cast<double>(vk.pad); }))
                                            continue;
                                        std::vector<Item> gang_vias;
                                        gang_vias.reserve(offsets.size());
                                        for (const Point& off : offsets) gang_vias.push_back(via(b, job.net, {bc.hub.x + off.x, bc.hub.y + off.y}));
                                        if (!world.pours_admit_group(gang_vias)) {
                                            rejected_hubs.push_back(bc.hub);
                                            if (++pour_rejects >= max_pour_probes) break;
                                            continue;
                                        }
                                        picked_hubs.push_back(bc.hub);
                                    }
                                    for (const Point hub : picked_hubs) {
                                        if (total_hubs_tried >= max_total_hubs || exhausted_hubs_on_layer >= 2) break;
                                        ++total_hubs_tried;
                                        const std::size_t esc_mark = world.mark();
                                        std::vector<std::size_t> bundle_ids;
                                        double bundle_len = 0.0;
                                        Nm bundle_least = 0;
                                        bool bundle_ok = true;
                                        std::vector<Item> bundle_vias;
                                        bundle_vias.reserve(offsets.size());
                                        const auto emit_layer_spokes = [&](std::size_t layer, bool is_pad_face, Point pref_dir) -> bool {
                                            const Nm r_hub = is_pad_face ? sp1_radius(hub, hub) : r_dst;
                                            std::size_t uncovered = 0;
                                            double min_nz_dist = std::numeric_limits<double>::infinity();
                                            for (const Point& off : offsets) {
                                                if (off.x == 0 && off.y == 0) continue;
                                                const Point vp{hub.x + off.x, hub.y + off.y};
                                                const Nm r_spoke = is_pad_face ? sp1_radius(hub, vp) : r_dst;
                                                const Nm r_cov = std::min(r_hub, r_spoke);
                                                const double dist = length_of({0, 0}, off);
                                                if (dist < min_nz_dist) min_nz_dist = dist;
                                                if (dist + static_cast<double>(vr) > static_cast<double>(r_cov)) {
                                                    ++uncovered;
                                                    const Item sp{ItemKind::track, job.net, layer, layer, capsule(hub, vp, r_spoke), 0, {}, 0};
                                                    if (!within(sp.shape, b.outline, b.rules.edge_clearance) || world.conflict(sp) || track_crosses_split(b, sp))
                                                        return false;
                                                    bundle_ids.push_back(world.add(sp));
                                                    bundle_len += length_of(hub, vp);
                                                    const Nm lw = 2 * r_spoke;
                                                    bundle_least = bundle_least == 0 ? lw : std::min(bundle_least, lw);
                                                }
                                            }
                                            if (uncovered == 0 && std::isfinite(min_nz_dist)) {
                                                std::optional<Point> best_vp;
                                                Nm best_r = 0;
                                                double best_score = -std::numeric_limits<double>::infinity();
                                                for (const Point& off : offsets) {
                                                    if (off.x == 0 && off.y == 0) continue;
                                                    const double dist = length_of({0, 0}, off);
                                                    if (dist > min_nz_dist + gang_anchor_tol.value) continue;
                                                    const Point vp{hub.x + off.x, hub.y + off.y};
                                                    const Nm r_spoke = is_pad_face ? sp1_radius(hub, vp) : r_dst;
                                                    if (!spoke_clear(layer, hub, vp, r_spoke)) continue;
                                                    const double score = (static_cast<double>(off.x) * static_cast<double>(pref_dir.x) +
                                                                          static_cast<double>(off.y) * static_cast<double>(pref_dir.y)) / dist;
                                                    if (!best_vp || score > best_score) {
                                                        best_vp = vp;
                                                        best_r = r_spoke;
                                                        best_score = score;
                                                    }
                                                }
                                                if (!best_vp) return false;
                                                const Item sp{ItemKind::track, job.net, layer, layer, capsule(hub, *best_vp, best_r), 0, {}, 0};
                                                bundle_ids.push_back(world.add(sp));
                                                bundle_len += length_of(hub, *best_vp);
                                                const Nm lw = 2 * best_r;
                                                bundle_least = bundle_least == 0 ? lw : std::min(bundle_least, lw);
                                            }
                                            return true;
                                        };
                                        const Point pad_pref{hub.x - pad_pt.x, hub.y - pad_pt.y};
                                        const Point far_pref{far_pt.x - hub.x, far_pt.y - hub.y};
                                        if (!emit_layer_spokes(pad_face, true, pad_pref) || !emit_layer_spokes(dst_layer, false, far_pref)) {
                                            bundle_ok = false;
                                        }
                                        if (bundle_ok) {
                                            for (const Point& off : offsets) {
                                                const Point vp{hub.x + off.x, hub.y + off.y};
                                                const Item v_it = via(b, job.net, vp);
                                                if (world.conflict(v_it) || !world.via_connects_plane(v_it)) {
                                                    bundle_ok = false;
                                                    break;
                                                }
                                                bundle_vias.push_back(v_it);
                                            }
                                        }
                                        if (bundle_ok && !world.pours_admit_group(bundle_vias)) bundle_ok = false;
                                        if (bundle_ok) {
                                            for (const Item& v_it : bundle_vias) {
                                                if (world.conflict(v_it)) {
                                                    bundle_ok = false;
                                                    break;
                                                }
                                                bundle_ids.push_back(world.add(v_it));
                                            }
                                        }
                                        if (!bundle_ok) {
                                            world.rollback(esc_mark);
                                            continue;
                                        }
                                        bool touches_small = false;
                                        for (const std::size_t sid : small_side) {
                                            if (!world.present(sid)) continue;
                                            const Item& si = world.item(sid);
                                            for (const std::size_t bid : bundle_ids) {
                                                if (!world.present(bid)) continue;
                                                const Item& bi = world.item(bid);
                                                if (bi.first <= pad_face && bi.last >= pad_face && si.first <= pad_face && si.last >= pad_face &&
                                                    touching(si.shape, bi.shape)) {
                                                    touches_small = true;
                                                    break;
                                                }
                                            }
                                            if (touches_small) break;
                                        }
                                        SearchResult leg1;
                                        std::vector<std::size_t> leg1_ids;
                                        if (!touches_small) {
                                            SearchSetup esc_s = esc_loaded;
                                            esc_s.surface = true;
                                            esc_s.narrowest = true;
                                            esc_s.need_blockers = false;
                                            esc_s.budget = std::min(esc_s.budget, static_cast<std::size_t>(constants::probe_budget.value));
                                            esc_s.margin = std::min(esc_s.margin, 2 * max_esc);
                                            leg1 = find_path(world, esc_s, job.net, small_side, bundle_ids);
                                            opened += leg1.opened;
                                            Refusal ref1;
                                            if (!leg1.path || !foreign(leg1).empty() || !commit(world, *leg1.path, leg1_ids, ref1)) {
                                                world.rollback(esc_mark);
                                                continue;
                                            }
                                        }
                                        SearchSetup far_planar = esc_loaded;
                                        far_planar.surface = true;
                                        far_planar.narrowest = true;
                                        far_planar.need_blockers = false;
                                        far_planar.budget = std::min(far_planar.budget, static_cast<std::size_t>(constants::escape_leg_budget.value));
                                        SearchResult leg2;
                                        std::vector<std::size_t> leg2_ids;
                                        bool leg2_ok = lay_jointly(world, far_planar, [&](const SearchSetup& wanted) {
                                            SearchResult r = find_path(world, wanted, job.net, bundle_ids, far_side);
                                            opened += r.opened;
                                            return r;
                                        }, leg2, false, leg2_ids, [&](const SearchResult& laid_res) { return foreign(laid_res).empty(); }, false, nullptr, load_floor, std::size_t{2});
                                        if (!leg2_ok && !leg2.spurned && (!leg2.path || !foreign(leg2).empty())) {
                                            leg2_ids.clear();
                                            SearchSetup far_multi = esc_loaded;
                                            far_multi.narrowest = true;
                                            far_multi.need_blockers = false;
                                            far_multi.budget = std::min(far_multi.budget, static_cast<std::size_t>(constants::escape_leg_budget.value));
                                            leg2_ok = lay_jointly(world, far_multi, [&](const SearchSetup& wanted) {
                                                SearchResult r = find_path(world, wanted, job.net, bundle_ids, far_side);
                                                opened += r.opened;
                                                return r;
                                            }, leg2, false, leg2_ids, [&](const SearchResult& laid_res) { return foreign(laid_res).empty(); }, false, nullptr, load_floor, std::size_t{2});
                                        }
                                        if (!leg2_ok || !leg2.path || !foreign(leg2).empty()) {
                                            const bool leg2_exhausted = leg2.exhausted;
                                            world.rollback(esc_mark);
                                            if (leg2_exhausted && ++exhausted_hubs_on_layer >= 2) break;
                                            continue;
                                        }
                                        std::vector<std::size_t> all_esc = bundle_ids;
                                        all_esc.insert(all_esc.end(), leg1_ids.begin(), leg1_ids.end());
                                        all_esc.insert(all_esc.end(), leg2_ids.begin(), leg2_ids.end());
                                        if (!load_of(world, all_esc, BranchCluster::growing, load_floor).sound) {
                                            world.rollback(esc_mark);
                                            continue;
                                        }
                                        Path merged_path;
                                        merged_path.length = bundle_len + (leg1.path ? leg1.path->length : 0.0) + leg2.path->length;
                                        merged_path.vias = gang_need + (leg1.path ? leg1.path->vias : std::size_t{0}) + leg2.path->vias;
                                        Nm lw = bundle_least;
                                        for (const Nm cand_w : {leg1.path ? leg1.path->least_width : Nm{0}, leg2.path->least_width})
                                            if (cand_w > 0) lw = lw == 0 ? cand_w : std::min(lw, cand_w);
                                        merged_path.least_width = lw;
                                        for (const std::size_t eid : all_esc) merged_path.items.push_back(world.item(eid));
                                        found.path = std::move(merged_path);
                                        added = std::move(all_esc);
                                        laid = true;
                                        return true;
                                    }
                                    return false;
                                };
                                const std::size_t max_sites = static_cast<std::size_t>(small_pad_escape_sites.value);
                                for (const bool outer_ring : {false, true}) {
                                    if (laid || total_hubs_tried >= max_total_hubs || exhausted_hubs_on_layer >= 2) break;
                                    const Nm ring_min = outer_ring ? max_esc : (b.rules.pad_vias ? Nm{0} : vk.pad);
                                    const Nm ring_max = outer_ring ? 2 * max_esc : max_esc;
                                    const Nm ring_step = outer_ring ? 2 * scan_step : scan_step;
                                    const std::size_t ring_cap = outer_ring ? std::max<std::size_t>(1, max_sites / 2) : max_sites;
                                    for (const auto& [scols, srows] : shapes) {
                                        if (laid || total_hubs_tried >= max_total_hubs || exhausted_hubs_on_layer >= 2) break;
                                        std::vector<Point> offsets;
                                        for (std::size_t vi = 0; vi < gang_need; ++vi) {
                                            const double ax = (static_cast<double>(vi % scols) - static_cast<double>(scols - 1) / 2.0) * v_pitch;
                                            const double ay = (static_cast<double>(vi / scols) - static_cast<double>(srows - 1) / 2.0) * v_pitch;
                                            offsets.push_back({static_cast<Nm>(std::llround(ax)), static_cast<Nm>(std::llround(ay))});
                                        }
                                        try_ring(ring_min, ring_max, ring_step, outer_ring, ring_cap, offsets);
                                    }
                                }
                            }
                        }
                    }
                };
                if (!laid) try_small_pad_escape(loaded);
                if (!laid && balanced && pick_carried > 0.0 && pick_carried < loaded.amps) {
                    SearchSetup esc_loaded = loaded;
                    esc_loaded.amps = pick_carried;
                    esc_loaded.min_track = (net_entry.bulk && pick_carried >= constants::power_redundant_via_amps.value)
                                               ? std::max(net_entry.min_track, static_cast<Nm>(constants::bulk_rail_min_track.value))
                                               : net_entry.min_track;
                    if (gang_need_for(esc_loaded) < gang_need_for(loaded)) try_small_pad_escape(esc_loaded);
                }
                if (!laid && bulk_gang) {
                    through.narrowest = true;
                    through.allow_single_bulk_via = true;
                    goals_now = goals_for(through.amps);
                    SearchResult single_slim = seek(through);
                    if (settle(through, single_slim)) {
                        found = std::move(single_slim);
                        laid = true;
                    }
                }
                if (!laid) {
                    if (record_failure) {
                        const SearchResult& probed = fewer ? slim : found;
                        const std::vector<int> through_nets = foreign(probed);
                        const std::string goal = world.item(job.terminals[pick].items.front()).owner;
                        std::string joined_at;
                        for (const std::size_t id : tree)
                            if (world.item(id).kind == ItemKind::pad && joined_at.empty()) joined_at = world.item(id).owner;
                        const std::string ends_named = joined_at.empty() ? goal : goal + " and " + joined_at;
                        state.outcome.failure += (state.outcome.failure.empty() ? "" : "; ") +
                                                 (spent ? "search budget spent between " + ends_named
                                                  : walled ? goal + " cannot leave, its search ending where it is enclosed"
                                                  : fenced && !joined_at.empty() ? "the copper already joined at " + joined_at + " cannot leave toward " + goal + ", its search ending where it is enclosed"
                                                           : "no path between " + ends_named) +
                                                 spurned_note(spurned || slim.spurned);
                        const std::size_t gang = loaded.amps > 0 ? vias_for(loaded.amps, world.board().rules.vias[world.board().rules.classes[world.board().nets[static_cast<std::size_t>(job.net)].net_class].via].drill) : 1;
                        if (gang > 1)
                            state.outcome.failure += ", where any layer change of its " + std::to_string(loaded.amps) + " A needs " + std::to_string(gang) + " vias side by side";
                        state.outcome.spent = state.outcome.spent || spent;
                        if (!through_nets.empty()) {
                            for (const std::size_t id : probed.crossed)
                                if (world.present(id) && world.item(id).net != job.net) state.wall_items.push_back(id);
                            for (const int net : through_nets)
                                if (std::find(crossers.begin(), crossers.end(), net) == crossers.end()) crossers.push_back(net);
                            state.through = probed.path;
                            state.outcome.failure += ", shut in by the copper of";
                            for (const int net : through_nets) state.outcome.failure += " " + world.board().nets[static_cast<std::size_t>(net)].name;
                        } else {
                            state.outcome.spent = state.outcome.spent || slim.exhausted;
                            state.outcome.failure += slim.exhausted ? ", and no way found even through routed copper before the budget was spent" : ", shut in by parts and fixed copper alone";
                            Point wall_focus = job.terminals[pick].centre;
                            if ((spent || slim.exhausted) && !reached.empty()) {
                                wall_focus = reached.front();
                                double best_d = length_of(wall_focus, job.terminals[pick].centre);
                                for (const Point& rp : reached) {
                                    const double d = length_of(rp, job.terminals[pick].centre);
                                    if (d < best_d) {
                                        best_d = d;
                                        wall_focus = rp;
                                    }
                                }
                            }
                            note_walls(world, shut ? wall : found.blockers, fixed, job.net, wall_focus, tally, state.wall_items);
                            if (!shut && !slim.blockers.empty())
                                note_walls(world, slim.blockers, fixed, job.net, wall_focus, tally, state.wall_items);
                        }
                    }
                    return false;
                }
            }
            ++state.outcome.joined;
            state.outcome.length += found.path->length;
            state.outcome.vias += found.path->vias;
            state.outcome.least_width = state.outcome.least_width == 0 ? found.path->least_width : std::min(state.outcome.least_width, found.path->least_width);
            state.items.insert(state.items.end(), added.begin(), added.end());
            state.paths.push_back({added, found.path->length, found.path->vias});
            tree.insert(tree.end(), added.begin(), added.end());
            for (const std::size_t member : pick_members) {
                tree.insert(tree.end(), job.terminals[member].items.begin(), job.terminals[member].items.end());
                tree.insert(tree.end(), stubbed[member].begin(), stubbed[member].end());
                connected[member] = 1;
                reached.push_back(job.terminals[member].centre);
            }
            tree.insert(tree.end(), group.begin(), group.end());
            if (rejoining) {
                for (std::size_t index = 0; index < job.terminals.size(); ++index) {
                    if (connected[index] || !std::binary_search(group.begin(), group.end(), job.terminals[index].items.front())) continue;
                    connected[index] = 1;
                    reached.push_back(job.terminals[index].centre);
                }
            }
            return true;
        };
        for (std::size_t link = 0; !senses_only && link + 1 < plain; ++link) {
            std::size_t pick = job.terminals.size();
            double nearest = 0;
            for (std::size_t index = 0; index < job.terminals.size(); ++index) {
                if (joined[index] || reached.empty()) continue;
                double distance = length_of(reached.front(), job.terminals[index].centre);
                for (const Point& from : reached) distance = std::min(distance, length_of(from, job.terminals[index].centre));
                if (pick == job.terminals.size() || carried[index] > carried[pick] || (carried[index] == carried[pick] && distance < nearest)) {
                    pick = index;
                    nearest = distance;
                }
            }
            if (pick == job.terminals.size()) break;
            std::vector<std::size_t> group;
            std::vector<std::size_t> pick_members{pick};
            if (expand_group) {
                group = held(pick);
                for (std::size_t index = 0; index < job.terminals.size(); ++index)
                    if (index != pick && !joined[index] && std::binary_search(group.begin(), group.end(), job.terminals[index].items.front()))
                        pick_members.push_back(index);
            }
            double tree_fed = 0, tree_drawn = 0;
            double rem_unjoined = 0, rem_fed = 0, rem_drawn = 0;
            for (std::size_t index = 0; index < job.terminals.size(); ++index) {
                if (connected[index]) {
                    tree_fed += fed_of[index];
                    tree_drawn += drawn_of[index];
                }
                if (!joined[index]) {
                    rem_unjoined += carried[index];
                    rem_fed += fed_of[index];
                    rem_drawn += drawn_of[index];
                }
            }
            double pick_fed = 0, pick_drawn = 0;
            for (const std::size_t member : pick_members) {
                pick_fed += fed_of[member];
                pick_drawn += drawn_of[member];
                joined[member] = 1;
            }
            const double pick_carried = std::max(pick_fed, pick_drawn);
            SearchSetup loaded = setup.search;
            const bool both_sides = fed > 0.0 && drawn > 0.0;
            const bool covers_pick = (pick_drawn > 0.0 && pick_fed == 0.0 && tree_fed >= pick_drawn && tree_drawn > 0.0) ||
                                     (pick_fed > 0.0 && pick_drawn == 0.0 && tree_drawn >= pick_fed && tree_fed > 0.0);
            if (whole <= 0.0) {
                loaded.amps = 0.0;
            } else if (!both_sides || !balanced) {
                loaded.amps = whole;
            } else if (pick_carried == 0.0) {
                loaded.amps = 0.0;
            } else if (covers_pick && pick_carried < whole) {
                loaded.amps = std::min(whole, pick_carried);
            } else if (rem_fed > 0.0 && rem_drawn > 0.0) {
                loaded.amps = whole;
            } else {
                loaded.amps = balanced ? std::min(whole, rem_unjoined) : std::min(whole, std::max(pick_carried, rem_unjoined));
            }
            const bool small_single_tap = !expand_group && pick_members.size() == 1 && job.terminals[pick].items.size() == 1 &&
                                          pick_carried < low_tap_a;
            if (net_entry.bulk && !(small_single_tap && loaded.amps < low_tap_a) &&
                (loaded.amps >= constants::power_redundant_via_amps.value || (link == 0 && (pick_carried > 0.0 || whole <= 0.0)))) {
                loaded.min_track = std::max(loaded.min_track, static_cast<Nm>(constants::bulk_rail_min_track.value));
            }
            if (!net_entry.layers.empty() && net_entry.min_track > 0 && pick_carried > 0.0 && (tree_fed > 0.0 || tree_drawn > 0.0)) {
                const auto term_pad_span = [&](std::size_t term_idx) -> Nm {
                    Nm best = 0;
                    for (const std::size_t id : job.terminals[term_idx].items) {
                        const Box bound = world.item(id).shape.bound();
                        best = std::max(best, std::min(bound.x1 - bound.x0, bound.y1 - bound.y0));
                    }
                    return best;
                };
                Nm tree_span = 0;
                for (std::size_t index = 0; index < job.terminals.size(); ++index)
                    if (connected[index] && carried[index] > 0.0) tree_span = std::max(tree_span, term_pad_span(index));
                Nm pick_span = 0;
                for (const std::size_t member : pick_members)
                    if (carried[member] > 0.0) pick_span = std::max(pick_span, term_pad_span(member));
                const Nm sw_cap = tree_span > 0 && pick_span > 0 ? std::min(tree_span, pick_span) : std::max(tree_span, pick_span);
                const Nm sw_target = sw_cap > 0 ? std::min(static_cast<Nm>(constants::sw_trunk_min_track.value), sw_cap)
                                                : static_cast<Nm>(constants::sw_trunk_min_track.value);
                loaded.min_track = std::max({loaded.min_track, net_entry.min_track, sw_target});
            }
            std::vector<std::size_t> ends = expand_group ? group : job.terminals[pick].items;
            if (!expand_group && !stubbed[pick].empty()) ends.insert(ends.end(), stubbed[pick].begin(), stubbed[pick].end());
            if (!try_connect_pick(pick, pick_members, group, ends, loaded, nearest, pick_carried, small_single_tap, true)) {
                if (setup.fail_fast_only && !setup.only.empty() && !setup.negotiate && crossers.empty() && !state.outcome.spent) {
                    deferred_retries.clear();
                    break;
                }
                if (balanced && loaded.amps > pick_carried && pick_carried > 0.0 && !part_of_term(pick).empty()) {
                    deferred_retries.push_back({pick, std::move(pick_members), std::move(group), std::move(ends), loaded, pick_carried, small_single_tap, part_of_term(pick)});
                }
            }
        }
        if (!senses_only && balanced && !deferred_retries.empty()) {
            for (const DeferredPick& dp : deferred_retries) {
                if (connected[dp.pick] || reached.empty()) continue;
                bool sibling_connected = false;
                for (std::size_t idx = 0; idx < job.terminals.size(); ++idx) {
                    if (connected[idx] && part_of_term(idx) == dp.part) {
                        sibling_connected = true;
                        break;
                    }
                }
                if (!sibling_connected) continue;
                double retry_nearest = length_of(reached.front(), job.terminals[dp.pick].centre);
                for (const Point& from : reached) retry_nearest = std::min(retry_nearest, length_of(from, job.terminals[dp.pick].centre));
                SearchSetup retry_loaded = setup.search;
                retry_loaded.amps = dp.pick_carried;
                if (net_entry.bulk && !(dp.small_single_tap && retry_loaded.amps < low_tap_a) &&
                    retry_loaded.amps >= constants::power_redundant_via_amps.value) {
                    retry_loaded.min_track = std::max(retry_loaded.min_track, static_cast<Nm>(constants::bulk_rail_min_track.value));
                }
                if (!net_entry.layers.empty() && net_entry.min_track > 0 && dp.pick_carried > 0.0) {
                    retry_loaded.min_track = std::max(retry_loaded.min_track, dp.loaded.min_track);
                }
                if (try_connect_pick(dp.pick, dp.pick_members, dp.group, dp.ends, retry_loaded, retry_nearest, dp.pick_carried, dp.small_single_tap, false)) {
                    if (state.outcome.joined >= state.outcome.links) state.outcome.failure.clear();
                }
            }
        }
    }
    std::vector<std::pair<double, int>> ranked;
    for (const auto& [net, away] : tally) ranked.emplace_back(away, net);
    std::sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) { return a.first != b.first ? a.first < b.first : a.second < b.second; });
    state.walls = crossers;
    state.crossing = crossers.size();
    for (const auto& entry : ranked)
        if (std::find(state.walls.begin(), state.walls.end(), entry.second) == state.walls.end()) state.walls.push_back(entry.second);
}

}

}
