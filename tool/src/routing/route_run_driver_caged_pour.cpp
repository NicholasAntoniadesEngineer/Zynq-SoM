#include "route_run_driver_internal.hpp"

#include <algorithm>

namespace schgen::route::run_detail {

static void ensure_caged_pour_probes(DriverContext& ctx, const RunSetup& talks, std::size_t failed,
                                     std::optional<std::size_t> target_term, const std::vector<std::size_t>& hard_firm,
                                     std::vector<Item>& collected_pour_probes) {
    if (!collected_pour_probes.empty()) return;
    const State& open_st = ctx.states[failed];
    SearchSetup probe_s = talks.search;
    probe_s.soft_from = ctx.board.fixed.size();
    probe_s.firm = hard_firm;
    probe_s.lanes.clear();
    probe_s.narrowest = true;
    probe_s.strict_dam = false;
    probe_s.need_blockers = true;
    probe_s.collect_pour_blockers_on_soft = true;
    if (target_term) {
        const std::size_t t_i = *target_term;
        const std::vector<std::size_t> t_sources = with_stubs(open_st, t_i);
        const SearchResult pr = find_plane_drop(ctx.world, probe_s, open_st.job.net, t_sources);
        ctx.report.opened += pr.opened;
        collect_caged_probes(pr, collected_pour_probes);
        if (collected_pour_probes.empty()) {
            const std::vector<std::size_t> lean_tree = build_plane_lean_tree(ctx.world, open_st, t_i);
            if (!lean_tree.empty()) {
                const SearchResult lpr = find_path(ctx.world, probe_s, open_st.job.net, t_sources, lean_tree);
                ctx.report.opened += lpr.opened;
                collect_caged_probes(lpr, collected_pour_probes);
            }
        }
        return;
    }
    std::vector<std::size_t> joined_tree, unjoined_terms;
    collect_non_plane_probe_targets(ctx.world, open_st, joined_tree, unjoined_terms);
    for (const std::size_t ut : unjoined_terms) {
        if (joined_tree.empty()) break;
        const SearchResult pr = find_path(ctx.world, probe_s, open_st.job.net, with_stubs(open_st, ut), joined_tree);
        ctx.report.opened += pr.opened;
        collect_caged_probes(pr, collected_pour_probes);
    }
}

static std::vector<SaturatedPourPin> collect_saturated_pour_pins(const World& world, const std::vector<Item>& collected_pour_probes) {
    std::vector<SaturatedPourPin> sat_pins;
    const std::size_t sat_pin_cap = static_cast<std::size_t>(caged_sat_pin_cap.value);
    for (const Item& probe : collected_pour_probes) {
        if (sat_pins.size() >= sat_pin_cap) break;
        for (const SaturatedPourPin& sp : world.saturated_pour_pins(probe)) {
            if (sp.pads.empty() || sp.net == no_net) continue;
            const bool dup = std::any_of(sat_pins.begin(), sat_pins.end(), [&](const SaturatedPourPin& prev) {
                return prev.net == sp.net && prev.layer == sp.layer && prev.pads.front() == sp.pads.front();
            });
            if (!dup) {
                sat_pins.push_back(sp);
                if (sat_pins.size() >= sat_pin_cap) break;
            }
        }
    }
    return sat_pins;
}

static SearchSetup build_sat_reinforce_setup(DriverContext& ctx, const RunSetup& talks, const SaturatedPourPin& sp,
                                             std::size_t failed, std::optional<std::size_t> target_term,
                                             const std::vector<Item>& collected_pour_probes) {
    SearchSetup reinforce_s = talks.search;
    reinforce_s.lanes = ctx.active_lanes;
    reinforce_s.firm.clear();
    reinforce_s.soft_from = 0;
    reinforce_s.amps = 0.0;
    reinforce_s.narrowest = true;
    reinforce_s.allow_single_bulk_via = true;
    reinforce_s.strict_dam = true;
    bool outer_thicker = false;
    if (sp.amps > 0.0) {
        const std::size_t pad_layer = ctx.world.item(sp.pads.front()).first;
        const NetClass& nc = ctx.board.rules.classes[ctx.board.nets[static_cast<std::size_t>(sp.net)].net_class];
        const Nm here = width_for(sp.amps, ctx.board.rules.layers[pad_layer].copper, pad_layer > 0 && pad_layer + 1 < ctx.board.rules.layers.size());
        reinforce_s.min_track = std::max(nc.track, here);
        outer_thicker = pin_requires_surface_layer(ctx.board, sp.net, pad_layer, sp.amps);
    }
    reinforce_s.surface = outer_thicker;
    for (const std::size_t cid : copper_from(ctx.world, sp.net, sp.pads)) {
        if (ctx.world.present(cid) && ctx.world.item(cid).kind == ItemKind::via)
            reinforce_s.spurned.push_back(ctx.world.item(cid).shape.core[0]);
    }
    if (target_term) {
        const Point term_ctr = ctx.states[failed].job.terminals[*target_term].centre;
        const double spurn_r = static_cast<double>(caged_sat_pocket_spurn.value);
        for (const Item& p : collected_pour_probes)
            if (length_of(p.shape.core[0], term_ctr) <= spurn_r) reinforce_s.spurned.push_back(p.shape.core[0]);
    }
    return reinforce_s;
}

static bool validate_sat_stitch_via(DriverContext& ctx, const SaturatedPourPin& sp, std::size_t step,
                                    const std::vector<std::size_t>& extra_added, SearchSetup& reinforce_s, Point& via_pt) {
    bool lands_on_layer = false;
    for (const std::size_t aid : extra_added) {
        const Item& it = ctx.world.item(aid);
        if (it.kind != ItemKind::via) continue;
        via_pt = it.shape.core[0];
        if (it.first <= sp.layer && sp.layer <= it.last && sp.layer < ctx.board.rules.layers.size() &&
            ctx.board.rules.layers[sp.layer].kind == LayerKind::plane &&
            ctx.board.rules.layers[sp.layer].holds(sp.net, it.shape.core[0], it.shape.radius, ctx.world.plane(sp.layer))) {
            lands_on_layer = true;
            break;
        }
    }
    const bool pour_ok = lands_on_layer && ctx.world.pour_holds(sp.net);
    const bool load_ok = pour_ok && load_of(ctx.world, extra_added, BranchCluster::finished).sound;
    if (load_ok) return true;
    tell(ctx, "caged recovery sat stitch step " + std::to_string(step) + " on " +
              ctx.board.nets[static_cast<std::size_t>(sp.net)].name + " @" +
              std::to_string(layout::to_mm(via_pt.x)) + "," + std::to_string(layout::to_mm(via_pt.y)) +
              " rejected: lands=" + std::to_string(lands_on_layer) +
              " pour=" + std::to_string(pour_ok) + " load=" + std::to_string(load_ok));
    for (const std::size_t aid : extra_added)
        if (ctx.world.item(aid).kind == ItemKind::via) reinforce_s.spurned.push_back(ctx.world.item(aid).shape.core[0]);
    return false;
}

static bool place_sat_stitch_via(DriverContext& ctx, const SaturatedPourPin& sp, std::size_t step,
                                 SearchSetup& reinforce_s, std::vector<std::size_t>& added_all,
                                 double& added_len, std::size_t& added_vias, Point& via_pt) {
    const std::size_t step_mark = ctx.world.mark();
    SearchResult extra_found;
    std::vector<std::size_t> extra_added;
    auto try_stitch = [&]() {
        extra_added.clear();
        return lay_loaded(ctx.world, reinforce_s, sp.net, sp.pads, {}, true, false, extra_added, extra_found, ctx.report.opened) &&
               !extra_added.empty();
    };
    bool laid_stitch = try_stitch();
    if (!laid_stitch && reinforce_s.strict_dam) {
        reinforce_s.strict_dam = false;
        laid_stitch = try_stitch();
    }
    if (!laid_stitch && !reinforce_s.lanes.empty()) {
        reinforce_s.lanes.clear();
        laid_stitch = try_stitch();
    }
    if (!laid_stitch && reinforce_s.pitch > ctx.board.rules.least_track / 2) {
        reinforce_s.pitch = std::max<Nm>(ctx.board.rules.least_track / 2, reinforce_s.pitch / 2);
        laid_stitch = try_stitch();
    }
    if (!laid_stitch) {
        tell(ctx, "caged recovery sat stitch step " + std::to_string(step) + " on " +
                  ctx.board.nets[static_cast<std::size_t>(sp.net)].name + ": no stitch site (" + extra_found.note + ")");
        return false;
    }
    if (!validate_sat_stitch_via(ctx, sp, step, extra_added, reinforce_s, via_pt)) {
        ctx.world.rollback(step_mark);
        return true;
    }
    added_all.insert(added_all.end(), extra_added.begin(), extra_added.end());
    if (extra_found.path) added_len += extra_found.path->length;
    for (const std::size_t aid : extra_added) {
        if (ctx.world.item(aid).kind == ItemKind::via) {
            reinforce_s.spurned.push_back(ctx.world.item(aid).shape.core[0]);
            ++added_vias;
        }
    }
    return true;
}

static void route_failed_after_stitch(DriverContext& ctx, const RunSetup& talks, std::size_t failed) {
    RunSetup prio = talks;
    prio.negotiate = false;
    prio.search.firm.clear();
    prio.search.soft_from = 0;
    route_with_dam_fallback(ctx, prio, ctx.states[failed]);
    if (open_state(ctx.states[failed]) && prio.search.pitch > ctx.board.rules.least_track / 2) {
        RunSetup fine_prio = prio;
        fine_prio.search.strict_dam = false;
        fine_prio.search.narrowest = true;
        fine_prio.search.pitch = std::max<Nm>(ctx.board.rules.least_track / 2, prio.search.pitch / 2);
        route_with_lanes(ctx, fine_prio, ctx.states[failed], false);
    }
}

static void record_sat_stitch_to_pin_state(DriverContext& ctx, const SaturatedPourPin& sp,
                                           const std::vector<std::size_t>& added_all, double added_len, std::size_t added_vias) {
    const auto sp_it = ctx.index_of.find(sp.net);
    if (sp_it == ctx.index_of.end()) return;
    State& sp_st = ctx.states[sp_it->second];
    sp_st.items.insert(sp_st.items.end(), added_all.begin(), added_all.end());
    sp_st.outcome.length += added_len;
    sp_st.outcome.vias += added_vias;
    if (!sp_st.job.plane) return;
    const std::vector<std::size_t> sp_comp = copper_from(ctx.world, sp.net, sp.pads);
    for (std::size_t t = 0; t < sp_st.job.terminals.size(); ++t) {
        if (t < sp_st.done.size() && sp_st.done[t] && !sp_st.job.terminals[t].items.empty() &&
            std::binary_search(sp_comp.begin(), sp_comp.end(), sp_st.job.terminals[t].items.front())) {
            sp_st.drops[t].insert(sp_st.drops[t].end(), added_all.begin(), added_all.end());
            break;
        }
    }
}

bool try_saturated_pour_reinforcement(DriverContext& ctx, const RunSetup& talks, std::size_t caged_round, std::size_t failed,
                                      std::optional<std::size_t> target_term, const std::vector<std::size_t>& hard_firm,
                                      std::vector<Item>& collected_pour_probes, std::size_t& round_recovered) {
    ensure_caged_pour_probes(ctx, talks, failed, target_term, hard_firm, collected_pour_probes);
    const std::vector<SaturatedPourPin> sat_pins = collect_saturated_pour_pins(ctx.world, collected_pour_probes);
    tell(ctx, "caged recovery round " + std::to_string(caged_round + 1) + " saturated pour check for " + net_name(ctx, failed) +
              ": probes=" + std::to_string(collected_pour_probes.size()) + " sat_pins=" + std::to_string(sat_pins.size()));
    const std::size_t total_links = links_now(ctx);
    const std::size_t stitch_cap = static_cast<std::size_t>(caged_sat_stitch_cap.value);
    for (const SaturatedPourPin& sp : sat_pins) {
        if (ctx.lanes_dirty) rebuild_active_lanes(ctx);
        const DriverSnapshot snap = DriverSnapshot::capture(ctx, true);
        SearchSetup reinforce_s = build_sat_reinforce_setup(ctx, talks, sp, failed, target_term, collected_pour_probes);
        std::vector<std::size_t> added_all;
        double added_len = 0.0;
        std::size_t added_vias = 0;
        bool improved = false;
        for (std::size_t step = 0; step < stitch_cap; ++step) {
            Point via_pt{};
            const std::size_t prev_count = added_all.size();
            if (!place_sat_stitch_via(ctx, sp, step, reinforce_s, added_all, added_len, added_vias, via_pt)) break;
            if (added_all.size() == prev_count) continue;
            const std::size_t after_stitch_mark = ctx.world.mark();
            const State saved_failed_state = ctx.states[failed];
            route_failed_after_stitch(ctx, talks, failed);
            const std::size_t now = joined_now(ctx);
            tell(ctx, "caged recovery sat stitch step " + std::to_string(step) + " on " +
                      ctx.board.nets[static_cast<std::size_t>(sp.net)].name + " @" +
                      std::to_string(layout::to_mm(via_pt.x)) + "," + std::to_string(layout::to_mm(via_pt.y)) +
                      ": joined=" + std::to_string(now) + "/" + std::to_string(snap.had));
            if (now > snap.had) {
                record_sat_stitch_to_pin_state(ctx, sp, added_all, added_len, added_vias);
                const std::pair<std::size_t, std::size_t> found_faults = faults_now(ctx);
                if (found_faults.first <= snap.faults.first && (now < total_links || found_faults.second <= snap.faults.second)) {
                    ctx.known_faults = found_faults;
                    ctx.lanes_dirty = true;
                    ++round_recovered;
                    improved = true;
                    tell(ctx, "caged recovery round " + std::to_string(caged_round + 1) + " reinforced saturated pour pin on " +
                              ctx.board.nets[static_cast<std::size_t>(sp.net)].name + " to close " + net_name(ctx, failed) + ": joined " +
                              std::to_string(now) + " against " + std::to_string(snap.had) + ", faults " + std::to_string(found_faults.second));
                }
                break;
            }
            ctx.world.rollback(after_stitch_mark);
            ctx.states[failed] = saved_failed_state;
            ctx.lanes_dirty = true;
        }
        if (improved) return true;
        snap.restore(ctx, true);
    }
    return false;
}

}
