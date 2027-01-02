#include "route_run_driver_internal.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <tuple>
#include <unordered_set>

namespace schgen::route::run_detail {

constexpr NamedConstant negotiate_busbar_radius_mult{"negotiate_busbar_radius_mult", 2, "pitches", "policy",
    "maximum octilinear via-pitch radius multiplier searched when reinforcing a committed plane drop via during negotiation"};
[[maybe_unused]] constexpr std::array route_run_driver_negotiate_probe_local_registry{negotiate_busbar_radius_mult};

Nm own_width_of(const Board& board, const State& state, std::size_t pin) {
    const NetClass& entry = board.rules.classes[board.nets[static_cast<std::size_t>(state.job.net)].net_class];
    double amps = 0;
    if (state.job.plane) {
        amps = pin < state.amps.size() ? state.amps[pin] : 0;
    } else {
        for (const Terminal& terminal : state.job.terminals)
            for (const std::size_t id : terminal.items) {
                const auto stated = board.pin_current.find(board.fixed[id].owner);
                if (stated != board.pin_current.end()) amps = std::max(amps, std::abs(stated->second));
            }
    }
    const Nm skin = board.rules.layers.front().copper;
    return std::max(entry.track, amps > 0 && skin > 0 ? width_for(amps, skin, false) : 0);
}

std::vector<std::size_t> firm_by_rule(const DriverContext& ctx, std::size_t mover, Nm width,
                                      const std::vector<std::size_t>& requeues, std::size_t requeue_cap, bool relax_width) {
    std::vector<std::size_t> out;
    for (std::size_t index = 0; index < ctx.states.size(); ++index) {
        if (index == mover) continue;
        const State& other = ctx.states[index];
        const bool rail_locked = other.planned_rail &&
                                 (!relax_width || other.job.terminals.size() > static_cast<std::size_t>(planned_rail_nudge_max_pins.value));
        if (other.coupled || rail_locked || requeues[index] >= requeue_cap) {
            out.insert(out.end(), other.items.begin(), other.items.end());
            continue;
        }
        if (other.job.plane) {
            const NetClass& entry = ctx.board.rules.classes[ctx.board.nets[static_cast<std::size_t>(other.job.net)].net_class];
            for (std::size_t terminal = 0; terminal < other.drops.size(); ++terminal)
                if (other.done[terminal] && terminal < other.amps.size() && vias_for(other.amps[terminal], ctx.board.rules.vias[entry.via].drill) > 1)
                    out.insert(out.end(), other.drops[terminal].begin(), other.drops[terminal].end());
            continue;
        }
        for (const State::Laid& laid : other.paths) {
            const bool thick = (!relax_width || (other.resumed && !other.planned_rail)) &&
                               std::any_of(laid.items.begin(), laid.items.end(), [&](std::size_t id) {
                                   return ctx.world.present(id) && ctx.world.item(id).kind == ItemKind::track && 2 * ctx.world.item(id).shape.radius > width;
                               });
            if (laid.coupled || thick) out.insert(out.end(), laid.items.begin(), laid.items.end());
        }
    }
    return out;
}

void apply_pin_amps(const DriverContext& ctx, const State& open, SearchSetup& target, std::size_t terminal) {
    if (terminal >= open.amps.size() || open.amps[terminal] <= 0) return;
    target.amps = open.amps[terminal];
    const std::size_t layer = ctx.world.item(open.job.terminals[terminal].items.front()).first;
    if (pin_requires_surface_layer(ctx.board, open.job.net, layer, target.amps)) target.surface = true;
}

static std::vector<std::size_t> collect_self_pierce_vias(const DriverContext& ctx, const State& open, std::size_t pin,
                                                         const std::vector<std::size_t>& firm, const std::vector<std::size_t>& src, std::size_t cap) {
    struct SelfPierceCand {
        double alt_dist = std::numeric_limits<double>::infinity();
        std::size_t rank = 0;
        std::size_t id = 0;
    };
    std::vector<SelfPierceCand> cands;
    std::vector<std::size_t> seen_ids;
    std::vector<std::pair<std::size_t, Point>> alt_vias;
    bool alt_vias_ready = false;
    auto ensure_alt_vias = [&]() {
        if (alt_vias_ready) return;
        alt_vias_ready = true;
        for (const std::size_t ov : open.items)
            if (ctx.world.present(ov) && ctx.world.item(ov).kind == ItemKind::via)
                alt_vias.emplace_back(ov, drill_center(ctx.world.item(ov)));
        for (std::size_t ov = 0; ov < ctx.fixed; ++ov) {
            if (!ctx.world.present(ov)) continue;
            const Item& oit = ctx.world.item(ov);
            if (oit.net == open.job.net && (oit.kind == ItemKind::via || oit.drill > 0))
                alt_vias.emplace_back(ov, drill_center(oit));
        }
    };
    const NetClass& open_nc = ctx.board.rules.classes[ctx.board.nets[static_cast<std::size_t>(open.job.net)].net_class];
    const Nm open_drill = ctx.board.rules.vias[open_nc.via].drill;
    for (std::size_t src_idx = 0; src_idx < src.size(); ++src_idx) {
        const std::size_t id = src[src_idx];
        if (id < ctx.fixed || !ctx.world.present(id)) continue;
        const Item& item = ctx.world.item(id);
        if (item.net != open.job.net || item.kind != ItemKind::via) continue;
        if (std::binary_search(firm.begin(), firm.end(), id)) continue;
        if (std::find(seen_ids.begin(), seen_ids.end(), id) != seen_ids.end()) continue;
        std::vector<std::size_t> owners;
        if (!is_movable_own_drop_via(open, pin, open_drill, id, &owners)) continue;
        seen_ids.push_back(id);
        ensure_alt_vias();
        double worst_alt = 0.0;
        for (const std::size_t t : owners) {
            double best_t = std::numeric_limits<double>::infinity();
            const Point t_ctr = open.job.terminals[t].centre;
            for (const auto& [ov, o_pos] : alt_vias) {
                if (ov == id || std::find(open.drops[t].begin(), open.drops[t].end(), ov) != open.drops[t].end()) continue;
                best_t = std::min(best_t, length_of(t_ctr, o_pos));
            }
            worst_alt = std::max(worst_alt, best_t);
        }
        cands.push_back({worst_alt, src_idx, id});
    }
    std::sort(cands.begin(), cands.end(), [](const SelfPierceCand& a, const SelfPierceCand& b) {
        return std::tie(a.alt_dist, a.rank, a.id) < std::tie(b.alt_dist, b.rank, b.id);
    });
    std::vector<std::size_t> vias;
    const std::size_t take_count = std::min(cap, cands.size());
    for (std::size_t i = 0; i < take_count; ++i) vias.push_back(cands[i].id);
    return vias;
}

static bool is_movable_foreign_item(const DriverContext& ctx, std::size_t failed, int open_net,
                                    const std::vector<std::size_t>& firm, std::size_t id) {
    if (id < ctx.fixed || !ctx.world.present(id)) return false;
    const Item& it = ctx.world.item(id);
    if (it.net == no_net || it.net == open_net) return false;
    if (std::binary_search(firm.begin(), firm.end(), id)) return false;
    const auto fit = ctx.index_of.find(it.net);
    return fit != ctx.index_of.end() && fit->second != failed && !ctx.states[fit->second].coupled;
}

void take_crossing_net(const DriverContext& ctx, std::size_t failed, const std::vector<std::size_t>& in_way,
                       const std::vector<std::size_t>& firm, int net, std::vector<std::size_t>& crossing) {
    const auto found = ctx.index_of.find(net);
    if (found == ctx.index_of.end() || found->second == failed || ctx.states[found->second].coupled ||
        std::find(crossing.begin(), crossing.end(), found->second) != crossing.end() ||
        std::none_of(in_way.begin(), in_way.end(), [&](std::size_t id) {
            return ctx.world.present(id) && ctx.world.item(id).net == net && !std::binary_search(firm.begin(), firm.end(), id);
        }))
        return;
    crossing.push_back(found->second);
}

static void try_plane_lean_path(AttemptCtx& ac, const State& open, const SearchSetup& soft, std::size_t pin,
                                const std::vector<std::size_t>& from, SearchResult& through,
                                std::vector<std::size_t>& pour_hits, std::vector<std::size_t>& tree, bool& leaning) {
    tree = build_plane_lean_tree(ac.ctx.world, open, pin);
    if (tree.empty()) return;
    SearchResult lean = find_path(ac.ctx.world, soft, open.job.net, from, tree);
    ac.ctx.report.opened += lean.opened;
    if (!lean.path && !soft.narrowest && !lean.exhausted) {
        SearchSetup narrow_soft = soft;
        narrow_soft.narrowest = true;
        SearchResult narrow_lean = find_path(ac.ctx.world, narrow_soft, open.job.net, from, tree);
        ac.ctx.report.opened += narrow_lean.opened;
        if (narrow_lean.path) {
            lean = std::move(narrow_lean);
        } else {
            lean.blockers.insert(lean.blockers.end(), narrow_lean.blockers.begin(), narrow_lean.blockers.end());
            for (const std::size_t id : narrow_lean.pour_blockers)
                if (std::find(lean.pour_blockers.begin(), lean.pour_blockers.end(), id) == lean.pour_blockers.end())
                    lean.pour_blockers.push_back(id);
        }
    }
    if (lean.path) {
        through = std::move(lean);
        leaning = true;
    } else {
        through.blockers.insert(through.blockers.end(), lean.blockers.begin(), lean.blockers.end());
        for (const std::size_t id : lean.pour_blockers)
            if (std::find(pour_hits.begin(), pour_hits.end(), id) == pour_hits.end()) pour_hits.push_back(id);
    }
}

static void collect_plane_wall_blockers(AttemptCtx& ac, State& open, const RunSetup& held, std::size_t pin,
                                        const std::vector<std::size_t>& from, const std::vector<std::size_t>& tree,
                                        const std::vector<std::size_t>& hard_walls, const SearchResult& through,
                                        const std::vector<std::size_t>& pour_hits, std::vector<std::size_t>& in_way,
                                        std::vector<std::size_t>& crossing, std::vector<std::size_t>& self_pierce_vias) {
    const std::size_t rip_net_cap = std::max(ac.rip_cap, static_cast<std::size_t>(constants::rip_nets.value));
    std::unordered_set<int> selected_pour_nets;
    for (const std::size_t id : pour_hits) {
        if (!is_movable_foreign_item(ac.ctx, ac.failed, open.job.net, held.search.firm, id)) continue;
        const int fnet = ac.ctx.world.item(id).net;
        if (selected_pour_nets.count(fnet) == 0) {
            if (crossing.size() >= rip_net_cap) continue;
            crossing.push_back(ac.ctx.index_of.at(fnet));
            selected_pour_nets.insert(fnet);
        }
        in_way.push_back(id);
    }
    if (crossing.empty() && ac.term_self_pierce[pin] < static_cast<std::size_t>(constants::self_pierce_term_cap.value)) {
        const std::size_t cap = ac.term_self_pierce[pin] == 0 ? std::size_t{1} : std::size_t{2};
        self_pierce_vias = collect_self_pierce_vias(ac.ctx, open, pin, held.search.firm, pour_hits, cap);
        if (!self_pierce_vias.empty()) ++ac.term_self_pierce[pin];
    }
    if (!crossing.empty() || !self_pierce_vias.empty()) return;
    std::map<int, double> nearest;
    note_walls(ac.ctx.world, through.blockers, ac.ctx.fixed, open.job.net, open.job.terminals[pin].centre, nearest, in_way);
    note_walls(ac.ctx.world, hard_walls, ac.ctx.fixed, open.job.net, open.job.terminals[pin].centre, nearest, in_way);
    in_way.erase(std::remove_if(in_way.begin(), in_way.end(), [&](std::size_t id) {
        return std::binary_search(held.search.firm.begin(), held.search.firm.end(), id);
    }), in_way.end());
    if (nearest.empty()) {
        const SearchResult blocked = find_plane_drop(ac.ctx.world, held.search, open.job.net, from);
        ac.ctx.report.opened += blocked.opened;
        note_walls(ac.ctx.world, blocked.blockers, ac.ctx.fixed, open.job.net, open.job.terminals[pin].centre, nearest, in_way);
        if (nearest.empty() && !tree.empty()) {
            const SearchResult blocked_lean = find_path(ac.ctx.world, held.search, open.job.net, from, tree);
            ac.ctx.report.opened += blocked_lean.opened;
            note_walls(ac.ctx.world, blocked_lean.blockers, ac.ctx.fixed, open.job.net, open.job.terminals[pin].centre, nearest, in_way);
        }
    }
    std::vector<std::pair<double, int>> ranked;
    for (const auto& [net, away] : nearest) ranked.emplace_back(away, net);
    std::sort(ranked.begin(), ranked.end());
    for (std::size_t slot = 0; slot < ranked.size() && crossing.size() < rip_net_cap; ++slot)
        take_crossing_net(ac.ctx, ac.failed, in_way, held.search.firm, ranked[slot].second, crossing);
    if (crossing.empty() && ac.term_self_pierce[pin] < static_cast<std::size_t>(constants::self_pierce_term_cap.value)) {
        const std::size_t cap = ac.term_self_pierce[pin] == 0 ? std::size_t{1} : std::size_t{2};
        self_pierce_vias = collect_self_pierce_vias(ac.ctx, open, pin, held.search.firm, through.blockers, cap);
        if (!self_pierce_vias.empty()) ++ac.term_self_pierce[pin];
    }
}

void probe_plane_way(AttemptCtx& ac, State& open, const RunSetup& held, std::size_t pin,
                     std::optional<Path>& way, std::size_t& way_terminal, bool& leaning,
                     std::vector<std::size_t>& in_way, std::vector<std::size_t>& crossing,
                     std::vector<std::size_t>& self_pierce_vias) {
    const std::vector<std::size_t> hard_walls = open.wall_items;
    std::vector<std::size_t> from = with_stubs(open, pin);
    from.insert(from.end(), open.drops[pin].begin(), open.drops[pin].end());
    SearchSetup soft = held.search;
    apply_pin_amps(ac.ctx, open, soft, pin);
    soft.soft_from = ac.ctx.fixed;
    SearchResult through = find_plane_drop(ac.ctx.world, soft, open.job.net, from);
    ac.ctx.report.opened += through.opened;
    const std::vector<std::size_t> drop_blockers = through.blockers;
    std::vector<std::size_t> pour_hits = through.pour_blockers;
    leaning = false;
    std::vector<std::size_t> tree;
    const bool has_foreign_pour = std::any_of(pour_hits.begin(), pour_hits.end(), [&](std::size_t id) {
        return is_movable_foreign_item(ac.ctx, ac.failed, open.job.net, held.search.firm, id);
    });
    const std::size_t pre_lean_cap = has_foreign_pour
        ? static_cast<std::size_t>(self_pierce_pre_lean_foreign_cap.value)
        : static_cast<std::size_t>(constants::self_pierce_term_cap.value);
    if (!through.path) {
        if (ac.term_self_pierce[pin] < pre_lean_cap) {
            const std::size_t cap = ac.term_self_pierce[pin] == 0 ? std::size_t{1} : std::size_t{2};
            self_pierce_vias = collect_self_pierce_vias(ac.ctx, open, pin, held.search.firm, !pour_hits.empty() ? pour_hits : drop_blockers, cap);
            if (!self_pierce_vias.empty()) ++ac.term_self_pierce[pin];
        }
        if (self_pierce_vias.empty()) try_plane_lean_path(ac, open, soft, pin, from, through, pour_hits, tree, leaning);
    }
    in_way.clear();
    way.reset();
    if (through.path) {
        way = through.path;
        way_terminal = pin;
        open.through = through.path;
        open.through_terminal = pin;
        open.wall_items.clear();
        for (const std::size_t id : through.crossed)
            if (ac.ctx.world.present(id) && ac.ctx.world.item(id).net != open.job.net) {
                open.wall_items.push_back(id);
                in_way.push_back(id);
                take_crossing_net(ac.ctx, ac.failed, in_way, held.search.firm, ac.ctx.world.item(id).net, crossing);
            }
        return;
    }
    open.through.reset();
    if (self_pierce_vias.empty())
        collect_plane_wall_blockers(ac, open, held, pin, from, tree, hard_walls, through, pour_hits, in_way, crossing, self_pierce_vias);
}

static bool reinforce_committed_plane_way(DriverContext& ctx, const RunSetup& held, State& open, std::size_t way_terminal,
                                        bool pour_held_before, double way_floor, std::vector<std::size_t>& added,
                                        double& extra_len, std::size_t& extra_vias) {
    const std::size_t total_stated = total_stated_pads_on_net(ctx.board, open.job.net);
    const std::vector<std::size_t> way_seeds = with_stubs(open, way_terminal);
    bool way_ok = load_of(ctx.world, added, BranchCluster::growing, way_floor).sound;
    if (way_ok && (!plane_cluster_sound(ctx.world, open.job.net, way_seeds, total_stated) ||
                   (pour_held_before && !ctx.world.pour_holds(open.job.net)))) {
        const PlaneClusterStatus st = plane_cluster_status(ctx.world, open.job.net, way_seeds);
        const std::size_t extra_tries = (st.needed() > st.plane_vias ? st.needed() - st.plane_vias : std::size_t{0}) + 1;
        SearchSetup extra_s = held.search;
        extra_s.lanes = ctx.active_lanes;
        const double pin_amps = way_terminal < open.amps.size() ? open.amps[way_terminal] : 0.0;
        extra_s.amps = std::max(pin_amps, st.carried());
        const std::size_t pad_layer = ctx.world.item(open.job.terminals[way_terminal].items.front()).first;
        if (pin_requires_surface_layer(ctx.board, open.job.net, pad_layer, extra_s.amps)) extra_s.surface = true;
        for (const std::size_t id : added)
            if (ctx.world.item(id).kind == ItemKind::via) extra_s.spurned.push_back(ctx.world.item(id).shape.core[0]);
        for (std::size_t t = 0; t < extra_tries && (!plane_cluster_sound(ctx.world, open.job.net, way_seeds, total_stated) ||
                                                    (pour_held_before && !ctx.world.pour_holds(open.job.net))); ++t) {
            const std::vector<std::size_t> comp = copper_from(ctx.world, open.job.net, way_seeds);
            double bus_len = 0.0;
            bool bus_added = false;
            const Nm max_mult = static_cast<Nm>(negotiate_busbar_radius_mult.value);
            for (Nm mult = 1; mult <= max_mult && !bus_added; ++mult) {
                bus_added = try_compact_busbar_around(ctx.world, open.job.net, extra_s, extra_s.amps,
                                                      open.job.terminals[way_terminal].centre, comp, pad_layer, mult, added, bus_len, extra_s.spurned);
            }
            if (bus_added) {
                extra_len += bus_len;
                ++extra_vias;
                continue;
            }
            if (!try_lay_loaded_with_narrowest(ctx.world, extra_s, open.job.net, comp, added, extra_len, extra_vias, ctx.report.opened))
                break;
        }
    }
    return way_ok && load_of(ctx.world, added, BranchCluster::growing, way_floor).sound &&
           plane_cluster_sound(ctx.world, open.job.net, way_seeds, total_stated) &&
           (!pour_held_before || ctx.world.pour_holds(open.job.net));
}

void commit_negotiation_way(DriverContext& ctx, const RunSetup& held, State& open, const Path& way,
                            std::size_t way_terminal, bool leaning) {
    const std::size_t way_mark = ctx.world.mark();
    const bool pour_held_before = open.job.plane ? ctx.world.pour_holds(open.job.net) : true;
    std::vector<std::size_t> added;
    Refusal refusal;
    if (!commit(ctx.world, way, added, refusal)) return;
    const double way_floor = open.job.plane ? 0.0 : balance_of(ctx.board, open.job).load_floor;
    bool way_ok = false;
    if (open.job.plane) {
        double extra_len = 0.0;
        std::size_t extra_vias = 0;
        way_ok = reinforce_committed_plane_way(ctx, held, open, way_terminal, pour_held_before, way_floor, added, extra_len, extra_vias);
        if (way_ok) {
            open.outcome.length += extra_len;
            open.outcome.vias += extra_vias;
        }
    } else {
        way_ok = load_of(ctx.world, added, BranchCluster::growing, way_floor).sound;
    }
    if (!way_ok) {
        ctx.world.rollback(way_mark);
        return;
    }
    open.items.insert(open.items.end(), added.begin(), added.end());
    if (open.job.plane) {
        open.done[way_terminal] = 1;
        open.drops[way_terminal] = added;
        open.leans[way_terminal] = leaning ? 1 : 0;
        ++open.outcome.joined;
    } else {
        open.paths.push_back({added, way.length, way.vias});
    }
}

}
