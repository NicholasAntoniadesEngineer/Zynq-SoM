#include "route_run_state_internal.hpp"

#include <algorithm>
#include <cctype>
#include <numeric>

namespace schgen::route::run_detail {

namespace {

inline constexpr NamedConstant decap_gnd_local_drop_cap{"decap_gnd_local_drop_cap", 2000000, "nm", "policy",
    "maximum distance from a decoupling capacitor ground pad to its own plane-drop via below which the local ground via is retained rather than replaced by a surface lean"};
inline constexpr NamedConstant local_via_share_reach{"local_via_share_reach", 1800000, "nm", "policy",
    "maximum pad-to-via radius within which a low-current non-VIPPO plane pad may share an existing same-net plane via on its own surface layer"};
inline constexpr NamedConstant local_via_share_max_len{"local_via_share_max_len", 2200000, "nm", "policy",
    "maximum zero-via surface track length allowed when sharing an existing same-net plane via for a low-current non-VIPPO plane pad"};
inline constexpr NamedConstant local_via_share_decap_reach{"local_via_share_decap_reach", 1200000, "nm", "policy",
    "maximum pad-to-via radius within which a decoupling capacitor ground pad may share an adjacent ground via while remaining well below the return-via trigger"};
inline constexpr NamedConstant local_via_share_max_pads{"local_via_share_max_pads", 4, "pads", "policy",
    "maximum number of surface pads sharing one local low-current plane-drop via before drilling a fresh via"};
inline constexpr NamedConstant local_via_share_decap_max_pads{"local_via_share_decap_max_pads", 2, "pads", "policy",
    "maximum number of pads sharing a ground via when attaching a decoupling capacitor ground pad locally"};
inline constexpr NamedConstant local_via_share_try_cap{"local_via_share_try_cap", 3, "vias", "policy",
    "maximum number of nearest existing same-net plane vias tried for zero-via local sharing before drilling a fresh via"};
inline constexpr NamedConstant low_power_narrow_amps{"low_power_narrow_amps", 0.20, "A", "policy",
    "maximum branch current below which non-bulk low-current power drops use the narrower power neck floor rather than full class trunk width"};
inline constexpr NamedConstant bga_vip_min_pads{"bga_vip_min_pads", 16, "pads", "physical",
    "minimum single-layer small surface-mount pad count identifying a fine-pitch BGA array whose own balls claim direct on-grid VIPPOs before nearby passive pads share vias"};
inline constexpr NamedConstant bga_vip_max_pad_nm{"bga_vip_max_pad_nm", 600000, "nm", "physical",
    "maximum pad span for an array ball pad distinguished from larger discrete passive or thermal pads when prioritizing direct VIPPOs"};
inline constexpr NamedConstant bulk_single_pin_amps{"bulk_single_pin_amps", 0.15, "A", "policy",
    "minimum per-terminal current on a bulk rail required to mandate redundant multi-via drops and full bulk trunk width rather than relying on parallel array pins"};
inline constexpr NamedConstant multi_via_busbar_radius_mult{"multi_via_busbar_radius_mult", 2, "pitches", "policy",
    "maximum octilinear via-pitch radius multiplier searched when branching a companion plane via off an existing drop via for multi-via terminals"};
[[maybe_unused]] inline constexpr std::array route_run_plane_drops_local_registry{
    decap_gnd_local_drop_cap, local_via_share_reach, local_via_share_max_len,
    local_via_share_decap_reach, local_via_share_max_pads, local_via_share_decap_max_pads,
    local_via_share_try_cap, low_power_narrow_amps, bga_vip_min_pads,
    bga_vip_max_pad_nm, bulk_single_pin_amps, multi_via_busbar_radius_mult};

std::set<std::string> collect_bga_vip_parts(const PlaneCtx& ctx) {
    std::set<std::string> out;
    if (!ctx.board.rules.pad_vias) return out;
    const ViaKind& vk = ctx.board.rules.vias[ctx.entry.via];
    const Nm vip_r = vk.pad / 2 + static_cast<Nm>(constants::vip_edge_inset.value);
    const Nm max_span = static_cast<Nm>(bga_vip_max_pad_nm.value);
    std::map<std::string, std::size_t> counts;
    for (const Item& it : ctx.board.fixed) {
        if (it.kind != ItemKind::pad || it.first != it.last) continue;
        const Box b = it.shape.bound();
        if (b.x1 - b.x0 > max_span || b.y1 - b.y0 > max_span) continue;
        if (!contains_disc(it.shape, centre_of(it), vip_r)) continue;
        const std::string ref = part_prefix(it.owner);
        if (!ref.empty()) ++counts[ref];
    }
    for (const auto& [ref, cnt] : counts) {
        if (static_cast<double>(cnt) >= bga_vip_min_pads.value) out.insert(ref);
    }
    return out;
}

bool can_drop_direct_vippo(const PlaneCtx& ctx, const Item& pad) {
    if (!ctx.board.rules.pad_vias) return false;
    const Point centre = centre_of(pad);
    const ViaKind& vk = ctx.board.rules.vias[ctx.entry.via];
    const Nm vip_r = vk.pad / 2 + static_cast<Nm>(constants::vip_edge_inset.value);
    if (!contains_disc(pad.shape, centre, vip_r)) return false;
    const Item probe = via(ctx.board, ctx.job.net, centre);
    if (!within(probe.shape, ctx.board.outline, ctx.board.rules.edge_clearance)) return false;
    bool hits_plane = false;
    for (std::size_t layer = probe.first; layer <= probe.last && !hits_plane; ++layer) {
        if (ctx.board.rules.layers[layer].kind == LayerKind::plane &&
            ctx.board.rules.layers[layer].holds(ctx.job.net, centre, probe.shape.radius + ctx.entry.clearance, ctx.world.plane(layer))) {
            hits_plane = true;
        }
    }
    return hits_plane && !ctx.world.conflict(probe) && ctx.world.pierces_safely(probe);
}

bool is_decap_gnd_terminal(const PlaneCtx& ctx, std::size_t index) {
    if (ctx.board.references.count(ctx.job.net) == 0 || ctx.job.terminals[index].items.empty()) return false;
    const Item& pad = ctx.world.item(ctx.job.terminals[index].items.front());
    if (pad.kind != ItemKind::pad || pad.first != pad.last) return false;
    const std::string ref = part_prefix(pad.owner);
    return ref.size() >= 2 && ref[0] == 'C' && std::isdigit(static_cast<unsigned char>(ref[1])) != 0;
}

std::map<std::string, double> build_part_total_amps(const World& world, const State& state) {
    std::map<std::string, double> totals;
    const Job& job = state.job;
    for (std::size_t t = 0; t < job.terminals.size(); ++t) {
        if (state.amps.empty() || job.terminals[t].items.empty()) continue;
        const std::string ref = part_prefix(terminal_owner(world, job, t));
        if (!ref.empty()) totals[ref] += state.amps[t];
    }
    return totals;
}

void init_plane_drop_order(PlaneCtx& ctx) {
    const std::size_t n = ctx.job.terminals.size();
    ctx.over_plane.assign(n, 0);
    ctx.drop_order.resize(n);
    std::iota(ctx.drop_order.begin(), ctx.drop_order.end(), std::size_t{0});
    for (std::size_t index = 0; index < n; ++index) {
        for (const std::size_t id : ctx.job.terminals[index].items) {
            const Point c = centre_of(ctx.world.item(id));
            for (std::size_t layer = 0; layer < ctx.board.rules.layers.size(); ++layer) {
                const Layer& on = ctx.board.rules.layers[layer];
                if (on.kind == LayerKind::plane && on.carries(ctx.job.net) &&
                    on.net_at(c, ctx.world.plane(layer)) == ctx.job.net) {
                    ctx.over_plane[index] = 1;
                    break;
                }
            }
            if (ctx.over_plane[index]) break;
        }
    }
    const std::set<std::string> bga_parts = collect_bga_vip_parts(ctx);
    std::vector<char> is_bga(n, 0);
    std::vector<char> is_decap_gnd(n, 0);
    for (std::size_t index = 0; index < n; ++index) {
        if (!ctx.job.terminals[index].items.empty() &&
            bga_parts.count(part_prefix(ctx.world.item(ctx.job.terminals[index].items.front()).owner)) != 0) {
            is_bga[index] = 1;
        }
        if (is_decap_gnd_terminal(ctx, index)) is_decap_gnd[index] = 1;
    }
    std::stable_sort(ctx.drop_order.begin(), ctx.drop_order.end(), [&](std::size_t a, std::size_t b) {
        if (ctx.over_plane[a] != ctx.over_plane[b]) return ctx.over_plane[a] > ctx.over_plane[b];
        if (is_bga[a] != is_bga[b]) return is_bga[a] > is_bga[b];
        return is_decap_gnd[a] > is_decap_gnd[b];
    });
}

void route_plane_taps(PlaneCtx& ctx) {
    std::vector<std::size_t> tap_order;
    for (std::size_t index = 0; index < ctx.job.terminals.size(); ++index) {
        if (!ctx.setup.drops_alone && !ctx.setup.defer_senses && !ctx.multi_via_only &&
            !ctx.state.done[index] && !ctx.state.taps.empty() && !ctx.state.taps[index].empty()) {
            tap_order.push_back(index);
        }
    }
    if (ctx.setup.defer_senses && !ctx.setup.drops_alone && !ctx.multi_via_only) {
        std::size_t deferred_taps = 0;
        for (std::size_t index = 0; index < ctx.job.terminals.size(); ++index) {
            if (!ctx.state.done[index] && !ctx.state.taps.empty() && !ctx.state.taps[index].empty()) ++deferred_taps;
        }
        ctx.state.outcome.links -= std::min(ctx.state.outcome.links, deferred_taps);
    }
    if (!tap_order.empty()) {
        run_sense_taps_with_retry(ctx.world, ctx.setup, ctx.state, ctx.fixed, ctx.opened, ctx.tally, tap_order, true);
    }
}

bool add_single_plane_drop(PlaneCtx& ctx, const std::vector<std::size_t>& base_sources, Point focus_pt,
                           SearchSetup& drop, DropAttempt& res, bool note_failure) {
    std::vector<std::size_t> from = base_sources;
    from.insert(from.end(), res.laid.begin(), res.laid.end());
    SearchResult found;
    std::vector<std::size_t> added;
    if (!lay_loaded(ctx.world, drop, ctx.job.net, from, {}, true, false, added, found, ctx.opened)) {
        if (note_failure) {
            note_walls(ctx.world, found.blockers, ctx.fixed, ctx.job.net, focus_pt, ctx.tally, ctx.state.wall_items);
            ctx.state.outcome.spent = ctx.state.outcome.spent || found.exhausted;
        }
        return false;
    }
    std::size_t fresh_vias = 0;
    for (const std::size_t id : added) {
        if (ctx.world.item(id).kind == ItemKind::via) {
            ++fresh_vias;
            drop.spurned.push_back(ctx.world.item(id).shape.core[0]);
        }
    }
    if (fresh_vias == 0) return false;
    res.laid.insert(res.laid.end(), added.begin(), added.end());
    res.length += found.path->length;
    res.drilled += fresh_vias;
    return true;
}

bool try_lean_replacement_for_drop(PlaneCtx& ctx, std::size_t index, std::size_t pre_drop_mark,
                                   const SearchSetup& base_drop, DropAttempt& attempt) {
    if (ctx.setup.drops_alone ||
        attempt.length <= constants::lean_detour_trigger.value) {
        return false;
    }
    if (is_decap_gnd_terminal(ctx, index)) {
        const Point c = ctx.job.terminals[index].centre;
        for (const std::size_t id : attempt.laid) {
            const Item& it = ctx.world.item(id);
            if (it.kind == ItemKind::via && length_of(c, it.shape.core[0]) <= decap_gnd_local_drop_cap.value) {
                return false;
            }
        }
    }
    bool has_spare = false;
    const std::vector<std::size_t> tree = build_plane_lean_tree(ctx, index, &has_spare);
    if (tree.empty() || (!has_spare && vias_for(ctx.state.amps.empty() ? 0 : ctx.state.amps[index],
                                                ctx.board.rules.vias[ctx.entry.via].drill) != 1)) {
        return false;
    }
    std::vector<Item> drop_copper;
    drop_copper.reserve(attempt.laid.size());
    for (const std::size_t id : attempt.laid) drop_copper.push_back(ctx.world.item(id));
    const std::vector<std::size_t> saved_items = ctx.state.items;
    const std::vector<std::vector<std::size_t>> saved_drops = ctx.state.drops;
    ctx.world.rollback(pre_drop_mark);
    std::vector<std::size_t> lean_added;
    SearchResult lean_found;
    if (run_plane_lean(ctx, index, tree, base_drop, lean_added, lean_found) &&
        lean_found.path->length + constants::lean_saving_floor.value < attempt.length) {
        record_plane_terminal_done(ctx.state, index, lean_added, lean_found.path->length, lean_found.path->vias, true);
        return true;
    }
    ctx.world.rollback(pre_drop_mark);
    ctx.state.items = saved_items;
    ctx.state.drops = saved_drops;
    attempt.laid.clear();
    for (const Item& item : drop_copper) attempt.laid.push_back(ctx.world.add(item));
    return false;
}

std::vector<std::pair<double, std::size_t>> collect_local_share_vias(const PlaneCtx& ctx, Point pad_centre,
                                                                     std::size_t face, double reach) {
    std::vector<std::pair<double, std::size_t>> cands;
    std::set<std::size_t> seen;
    const auto consider_id = [&](std::size_t id) {
        if (!ctx.world.present(id) || !seen.insert(id).second) return;
        const Item& it = ctx.world.item(id);
        if (it.net != ctx.job.net || it.sense || it.first > face || face > it.last) return;
        if (it.kind != ItemKind::via && !(it.kind == ItemKind::pad && it.first != it.last)) return;
        if (!stands_in_own_plane(ctx.board, it)) return;
        const double d = length_of(pad_centre, centre_of(it));
        if (d <= reach) cands.emplace_back(d, id);
    };
    for (const std::size_t id : ctx.job.planted) consider_id(id);
    for (std::size_t other = 0; other < ctx.state.drops.size(); ++other) {
        if (!ctx.state.done[other] || (!ctx.state.taps.empty() && !ctx.state.taps[other].empty())) continue;
        for (const std::size_t id : ctx.state.drops[other]) consider_id(id);
    }
    std::sort(cands.begin(), cands.end(), [](const auto& a, const auto& b) {
        return a.first != b.first ? a.first < b.first : a.second < b.second;
    });
    return cands;
}

bool try_share_local_plane_via(PlaneCtx& ctx, std::size_t index, double amps,
                               const SearchSetup& base_drop, const std::vector<std::size_t>& pad_sources,
                               const std::set<std::string>& bga_parts) {
    if (ctx.setup.drops_alone || ctx.multi_via_only || ctx.job.terminals[index].items.empty()) return false;
    const Item& pad = ctx.world.item(ctx.job.terminals[index].items.front());
    if (pad.kind != ItemKind::pad || pad.first != pad.last ||
        ctx.board.rules.layers[pad.first].kind != LayerKind::signal) return false;
    const Point pad_centre = ctx.job.terminals[index].centre;
    if (bga_parts.count(part_prefix(pad.owner)) != 0 && can_drop_direct_vippo(ctx, pad)) return false;
    const bool is_decap = is_decap_gnd_terminal(ctx, index);
    const double reach = is_decap ? local_via_share_decap_reach.value : local_via_share_reach.value;
    const double max_len = is_decap ? local_via_share_decap_reach.value : local_via_share_max_len.value;
    const double max_pads = is_decap ? local_via_share_decap_max_pads.value : local_via_share_max_pads.value;
    const std::vector<std::pair<double, std::size_t>> cands = collect_local_share_vias(ctx, pad_centre, pad.first, reach);
    if (cands.empty()) return false;
    const double my_signed = plane_terminal_signed_amps(ctx, index);
    const Nm default_drill = ctx.board.rules.vias[ctx.entry.via].drill;
    SearchSetup link_s = base_drop;
    link_s.narrowest = true;
    link_s.surface = true;
    link_s.off_plane = true;
    std::size_t tried = 0;
    for (const auto& [dist, vid] : cands) {
        (void)dist;
        if (static_cast<double>(tried) >= local_via_share_try_cap.value) break;
        const std::vector<std::size_t> comp = copper_from(ctx.world, ctx.job.net, {vid});
        std::size_t pad_cnt = 0;
        for (const std::size_t cid : comp)
            if (ctx.world.present(cid) && ctx.world.item(cid).kind == ItemKind::pad) ++pad_cnt;
        if (static_cast<double>(pad_cnt) >= max_pads) continue;
        if (my_signed != 0.0) {
            const PlaneClusterStatus st = plane_cluster_status(ctx.world, ctx.job.net, {vid});
            const Nm drill = st.min_drill > 0 ? st.min_drill : default_drill;
            if (!st.planted && vias_for(std::abs(my_signed + st.signed_amps), drill) > st.plane_vias) continue;
        }
        ++tried;
        const std::size_t mark = ctx.world.mark();
        std::vector<std::size_t> added;
        double len = 0.0;
        const std::vector<std::size_t> dst{vid};
        const bool linked = try_bridge_surface_or_direct(ctx.world, ctx.job.net, ctx.opened,
                                                         pad_sources, dst, pad_sources, dst,
                                                         pad_centre, centre_of(ctx.world.item(vid)),
                                                         pad.first, link_s, false, Nm{0}, added, len);
        bool crosses_lane = false;
        if (linked && !base_drop.lanes.empty()) {
            for (const std::size_t aid : added) {
                const Item& ai = ctx.world.item(aid);
                if (ai.kind != ItemKind::track) continue;
                const Box ab = ai.shape.bound();
                for (const Lane& lane : base_drop.lanes) {
                    if (lane.layer == ai.first && lane.net != ctx.job.net && layout::overlaps(ab, lane.box)) {
                        crosses_lane = true;
                        break;
                    }
                }
                if (crosses_lane) break;
            }
        }
        if (linked && !crosses_lane && len <= max_len && load_of(ctx.world, added).sound &&
            plane_cluster_sound(ctx.world, ctx.job.net, pad_sources, ctx.total_stated) &&
            (amps <= 0.0 || ctx.world.pour_holds(ctx.job.net))) {
            record_plane_terminal_done(ctx.state, index, added, len, 0, true);
            return true;
        }
        ctx.world.rollback(mark);
    }
    return false;
}

void route_plane_drops_pass(PlaneCtx& ctx) {
    if (ctx.senses_only) return;
    const std::set<std::string> bga_parts = collect_bga_vip_parts(ctx);
    for (const std::size_t index : ctx.drop_order) {
        if (ctx.state.done[index] || (!ctx.state.taps.empty() && !ctx.state.taps[index].empty())) continue;
        const double amps = ctx.state.amps.empty() ? 0.0 : ctx.state.amps[index];
        const std::size_t required = vias_for(amps, ctx.board.rules.vias[ctx.entry.via].drill);
        if (ctx.multi_via_only && required < 2) continue;
        const std::size_t min_v = ctx.is_bulk ? ctx.bulk_min_v : std::size_t{2};
        const std::size_t desired = (amps >= constants::power_redundant_via_amps.value || plane_bulk_needs_heavy(ctx, index))
                                        ? std::max(required, min_v)
                                        : required;
        const SearchSetup base_drop = sized_plane_drop(ctx, index);
        const std::vector<std::size_t> pad_sources = terminal_with_stubs(ctx.state, index);
        if (required == 1 && desired == 1 && !plane_bulk_needs_heavy(ctx, index) &&
            try_share_local_plane_via(ctx, index, amps, base_drop, pad_sources, bga_parts)) {
            continue;
        }
        const std::size_t pad_layer = ctx.world.item(ctx.job.terminals[index].items.front()).first;
        const std::size_t pre_drop_mark = ctx.world.mark();
        DropAttempt attempt = run_plane_drops_from(ctx, pad_sources, ctx.job.terminals[index].centre, pad_layer,
                                                   amps, required, desired, base_drop, false, base_drop.narrowest);
        std::size_t best_drilled = attempt.drilled;
        if (!attempt.ok && !base_drop.narrowest) {
            attempt = run_plane_drops_from(ctx, pad_sources, ctx.job.terminals[index].centre, pad_layer,
                                           amps, required, desired, base_drop, true, true);
            best_drilled = std::max(best_drilled, attempt.drilled);
        }
        if (!attempt.ok && ctx.is_bulk && amps < low_current_tap_amps.value &&
            ctx.job.terminals[index].items.size() == 1 && base_drop.min_track > ctx.net_entry.min_track) {
            SearchSetup tap_drop = base_drop;
            tap_drop.min_track = ctx.net_entry.min_track;
            attempt = run_plane_drops_from(ctx, pad_sources, ctx.job.terminals[index].centre, pad_layer,
                                           amps, required, required, tap_drop, true, true);
            best_drilled = std::max(best_drilled, attempt.drilled);
        }
        if (!attempt.ok && !base_drop.lanes.empty()) {
            const std::vector<Lane> vippo_lanes = vippo_guard_lanes_only(ctx.board, base_drop.lanes);
            if (vippo_lanes.size() < base_drop.lanes.size()) {
                SearchSetup guarded_drop = base_drop;
                guarded_drop.lanes = vippo_lanes;
                attempt = run_plane_drops_from(ctx, pad_sources, ctx.job.terminals[index].centre, pad_layer,
                                               amps, required, desired, guarded_drop, true, true);
                best_drilled = std::max(best_drilled, attempt.drilled);
            }
            if (!attempt.ok) {
                SearchSetup open_drop = base_drop;
                open_drop.lanes.clear();
                attempt = run_plane_drops_from(ctx, pad_sources, ctx.job.terminals[index].centre, pad_layer,
                                               amps, required, desired, open_drop, true, true);
                best_drilled = std::max(best_drilled, attempt.drilled);
            }
        }
        if (!attempt.ok) {
            if (required > 1 && best_drilled > 0) {
                ctx.state.outcome.failure += (ctx.state.outcome.failure.empty() ? "" : "; ") +
                                             ctx.world.item(ctx.job.terminals[index].items.front()).owner +
                                             " has room for " + std::to_string(best_drilled) + " of the " +
                                             std::to_string(required) + " vias its current needs";
            }
            continue;
        }
        if (try_lean_replacement_for_drop(ctx, index, pre_drop_mark, base_drop, attempt)) continue;
        record_plane_terminal_done(ctx.state, index, attempt.laid, attempt.length, attempt.drilled, false);
    }
}

void route_plane_lean_fallback_passes(PlaneCtx& ctx) {
    if (ctx.setup.drops_alone || ctx.senses_only || ctx.multi_via_only) return;
    for (int pass = 0; pass < 2; ++pass) {
        for (const std::size_t index : ctx.drop_order) {
            if (ctx.state.done[index] || (!ctx.state.taps.empty() && !ctx.state.taps[index].empty())) continue;
            const SearchSetup base_lean = sized_plane_drop(ctx, index);
            std::vector<std::size_t> added;
            SearchResult found;
            bool ok = false;
            bool had_tree = false;
            for (const bool allow_under : {false, true}) {
                for (const bool relax : {false, true}) {
                    const std::vector<std::size_t> tree = build_plane_lean_tree(ctx, index, nullptr, relax, allow_under);
                    if (tree.empty()) continue;
                    had_tree = true;
                    added.clear();
                    found = SearchResult{};
                    if (run_plane_lean(ctx, index, tree, base_lean, added, found, relax)) {
                        ok = true;
                        break;
                    }
                }
                if (ok) break;
            }
            if (ok) {
                record_plane_terminal_done(ctx.state, index, added, found.path->length, found.path->vias, true);
                continue;
            }
            if (pass == 1) {
                if (had_tree) {
                    note_walls(ctx.world, found.blockers, ctx.fixed, ctx.job.net, ctx.job.terminals[index].centre,
                               ctx.tally, ctx.state.wall_items);
                    ctx.state.outcome.spent = ctx.state.outcome.spent || found.exhausted;
                }
                ctx.state.outcome.failure += (ctx.state.outcome.failure.empty()
                                                  ? "no place for a via to its plane, nor a track to copper that has one: "
                                                  : ", ") +
                                             ctx.world.item(ctx.job.terminals[index].items.front()).owner;
            }
        }
    }
}

}

double plane_part_amps(const PlaneCtx& ctx, std::size_t terminal) {
    const double own = ctx.state.amps.empty() ? 0.0 : ctx.state.amps[terminal];
    if (ctx.job.terminals[terminal].items.empty()) return own;
    const std::string ref = part_prefix(terminal_owner(ctx.world, ctx.job, terminal));
    const auto found = ctx.part_total_amps.find(ref);
    return found == ctx.part_total_amps.end() ? own : std::max(own, found->second);
}

bool plane_bulk_needs_heavy(const PlaneCtx& ctx, std::size_t terminal) {
    const double own = ctx.state.amps.empty() ? 0.0 : ctx.state.amps[terminal];
    return ctx.is_bulk && own >= bulk_single_pin_amps.value &&
           plane_part_amps(ctx, terminal) >= constants::power_redundant_via_amps.value;
}

SearchSetup sized_plane_drop(const PlaneCtx& ctx, std::size_t terminal) {
    SearchSetup drop = ctx.setup.search;
    const double amps = ctx.state.amps.empty() ? 0.0 : ctx.state.amps[terminal];
    if (plane_bulk_needs_heavy(ctx, terminal)) drop.min_track = std::max(drop.min_track, ctx.bulk_min_w);
    if (amps < low_power_narrow_amps.value && !plane_bulk_needs_heavy(ctx, terminal) &&
        ctx.net_entry.min_track <= static_cast<Nm>(constants::min_power_neck.value)) {
        drop.narrowest = true;
    }
    if (amps > 0.0) {
        const std::size_t layer = ctx.world.item(ctx.job.terminals[terminal].items.front()).first;
        drop.amps = amps;
        const Nm here = width_for(amps, ctx.board.rules.layers[layer].copper,
                                  layer > 0 && layer + 1 < ctx.board.rules.layers.size());
        for (std::size_t other = 0; other < ctx.board.rules.layers.size(); ++other) {
            if (other != layer && ctx.board.routable(ctx.job.net, other) &&
                width_for(amps, ctx.board.rules.layers[other].copper,
                          other > 0 && other + 1 < ctx.board.rules.layers.size()) > std::max(here, ctx.entry.track)) {
                drop.surface = true;
            }
        }
    }
    return drop;
}

double plane_terminal_signed_amps(const PlaneCtx& ctx, std::size_t terminal) {
    double s = 0.0;
    for (const std::size_t id : ctx.job.terminals[terminal].items) {
        const Item& pad = ctx.world.item(id);
        if (pad.kind != ItemKind::pad || ctx.board.taps.count(pad.owner) != 0) continue;
        const auto it = ctx.board.pin_current.find(pad.owner);
        if (it == ctx.board.pin_current.end()) continue;
        const std::size_t n = std::max<std::size_t>(1, pads_named(ctx.board, pad));
        s += it->second / static_cast<double>(n);
    }
    return s;
}

std::size_t plane_cluster_vias(const PlaneCtx& ctx, const std::vector<std::size_t>& seeds) {
    std::size_t count = 0;
    for (const std::size_t id : copper_from(ctx.world, ctx.job.net, seeds)) {
        const Item& it = ctx.world.item(id);
        if ((it.kind == ItemKind::via || (it.kind == ItemKind::pad && it.first != it.last)) &&
            stands_in_own_plane(ctx.board, it)) {
            ++count;
        }
    }
    return count;
}

DropAttempt run_plane_drops_from(PlaneCtx& ctx, const std::vector<std::size_t>& base_sources, Point focus_pt,
                                 std::size_t pad_layer, double amps, std::size_t required, std::size_t desired,
                                 const SearchSetup& base_drop, bool use_narrowest, bool record_failure) {
    SearchSetup drop = base_drop;
    if (use_narrowest) drop.narrowest = true;
    const bool pour_held_before = amps > 0.0 ? ctx.world.pour_holds(ctx.job.net) : true;
    const std::size_t mark = ctx.world.mark();
    DropAttempt res;
    const Nm max_mult = static_cast<Nm>(multi_via_busbar_radius_mult.value);
    const auto try_busbar_fallback = [&]() {
        if (res.drilled == 0) return false;
        for (Nm mult = 1; mult <= max_mult; ++mult) {
            if (try_compact_busbar_around(ctx.world, ctx.job.net, drop, amps, focus_pt, res.laid, pad_layer,
                                          mult, res.laid, res.length, drop.spurned)) {
                ++res.drilled;
                return true;
            }
        }
        return false;
    };
    for (std::size_t count = 0; count < desired; ++count) {
        if (count == 1 && desired >= 2 && required == 1 && res.drilled == 1 &&
            try_compact_busbar_around(ctx.world, ctx.job.net, drop, amps, focus_pt, res.laid, pad_layer,
                                      Nm{1}, res.laid, res.length, drop.spurned)) {
            ++res.drilled;
            continue;
        }
        if (!add_single_plane_drop(ctx, base_sources, focus_pt, drop, res, record_failure && count < required) &&
            !try_busbar_fallback()) {
            break;
        }
    }
    if (res.drilled < required) {
        ctx.world.rollback(mark);
        res.laid.clear();
        return res;
    }
    if (amps > 0.0 && !ctx.world.pour_holds(ctx.job.net)) {
        const std::size_t extra = 2 * required;
        while (res.drilled < extra && !ctx.world.pour_holds(ctx.job.net)) {
            if (!add_single_plane_drop(ctx, base_sources, focus_pt, drop, res, false) && !try_busbar_fallback()) break;
        }
    }
    if (amps > 0.0 && pour_held_before && !ctx.world.pour_holds(ctx.job.net)) {
        ctx.world.rollback(mark);
        res.laid.clear();
        res.drilled = 0;
        res.length = 0.0;
        res.ok = false;
        return res;
    }
    res.ok = true;
    return res;
}

void route_plane_state(World& world, const RunSetup& setup, State& state, std::size_t fixed,
                       std::size_t& opened, std::map<int, double>& tally, bool senses_only, bool multi_via_only) {
    const Job& job = state.job;
    state.outcome.links = job.terminals.size();
    if (state.done.empty()) {
        state.done.assign(job.terminals.size(), 0);
        state.drops.assign(job.terminals.size(), {});
        state.leans.assign(job.terminals.size(), 0);
    }
    const Board& board = world.board();
    const Net& net_entry = board.nets[static_cast<std::size_t>(job.net)];
    const NetClass& entry = board.rules.classes[net_entry.net_class];
    PlaneCtx ctx{
        world, setup, state, job, fixed, opened, tally, board, net_entry, entry,
        net_entry.bulk,
        static_cast<Nm>(constants::bulk_rail_min_track.value),
        static_cast<std::size_t>(constants::bulk_rail_min_vias.value),
        total_stated_pads_on_net(board, job.net),
        senses_only,
        multi_via_only,
        build_part_total_amps(world, state),
        {},
        {}
    };
    route_plane_taps(ctx);
    init_plane_drop_order(ctx);
    bridge_local_power_clusters(ctx);
    route_plane_drops_pass(ctx);
    route_plane_lean_fallback_passes(ctx);
    bridge_hot_loop_power_caps(ctx);
}

}
