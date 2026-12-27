#include "floorplan_internal.hpp"
#include "schgen/perf_config.hpp"
#include "schgen/precision_ops.hpp"
#include "multiscale_outline_internal.hpp"

#include <algorithm>
#include <cmath>
#include <locale>
#include <string_view>

namespace schgen::floorplan_detail {
namespace {
// Each helper books only its immediately following real scalar call in the
// current plan invocation; candidate restore already preserves all accounting.
struct BuildPrecision {
    QuantizationCounts& counts;
    double area(double value) const {
        static const std::string name="floorplan_candidate_area_precision1dp";
        checked_quantization_add(counts,name);
        return floorplan_candidate_area_precision1dp(value);
    }
    double aspect(double value) const {
        static const std::string name="floorplan_seed_aspect_precision4dp";
        checked_quantization_add(counts,name);
        return floorplan_seed_aspect_precision4dp(value);
    }
    double value(double value) const {
        static const std::string name="floorplan_ledger_value_precision1dp";
        checked_quantization_add(counts,name);
        return floorplan_ledger_value_precision1dp(value);
    }
    double margin(double value) const {
        static const std::string name="floorplan_ledger_margin_precision3dp";
        checked_quantization_add(counts,name);
        return floorplan_ledger_margin_precision3dp(value);
    }
    double dimension(double value) const {
        static const std::string name="floorplan_ledger_dimension_precision4dp";
        checked_quantization_add(counts,name);
        return floorplan_ledger_dimension_precision4dp(value);
    }
};
using Inputs=std::vector<std::pair<std::string,JsonNode>>;
using Winner=OutlineCandidate;
Inputs winner_inputs(const Winner& w,QuantizationCounts& counts) {
    const BuildPrecision precision{counts};
    return {{"board_w",jvalue(std::get<1>(w))},{"board_h",jvalue(std::get<2>(w))},
        {"area",jvalue(std::get<0>(w))},{"est_cross",jvalue(precision.value(std::get<3>(w)))},
        {"budget",jvalue(precision.value(std::get<4>(w)))},{"headroom",jvalue(precision.value(std::get<4>(w)-std::get<3>(w)))}};
}
std::string outline_text(double w,double h) { return number(w)+"x"+number(h); }
void add_weight(std::vector<std::pair<std::string,double>>& rows,const std::string& key,double w) {
    for (auto& row:rows) if (row.first==key) { row.second+=w; return; }
    rows.emplace_back(key,w);
}

void merge_engine_branch(Engine& dst, Engine& src) {
    checked_quantization_merge(dst.plan.accounting.quantization_engagements,
                               src.plan.accounting.quantization_engagements);
    dst.plan.accounting.fallback_events.insert(dst.plan.accounting.fallback_events.end(),
        src.plan.accounting.fallback_events.begin(), src.plan.accounting.fallback_events.end());
    dst.plan.accounting.decisions.insert(dst.plan.accounting.decisions.end(),
        src.plan.accounting.decisions.begin(), src.plan.accounting.decisions.end());
    dst.rejected_subjects.insert(src.rejected_subjects.begin(), src.rejected_subjects.end());
    for (const auto& [reason, count] : src.rejection_reasons) {
        dst.rejection_reasons[reason] += count;
    }
}

template <class Result>
struct DualPolicyResult {
    std::optional<Result> conservative;
    std::optional<Result> free_result;
    std::optional<FloorplanPlan> conservative_plan;
    std::map<std::string, SideOffer> conservative_offers;
    std::optional<FloorplanPlan> free_plan;
    std::map<std::string, SideOffer> free_offers;
    bool parallel_ran = false;
};

template <class Result, class ResetFn, class RunFn>
void run_conservative_caught(Engine& eng, const FloorplanPlan& entry,
                             const std::map<std::string, SideOffer>& entry_offers,
                             const ResetFn& reset_on, const RunFn& run_on,
                             std::optional<Result>& out_res) {
    reset_on(eng);
    try { out_res = run_on(eng, false); }
    catch (const FloorplanPackingInfeasible& error) {
        eng.rejected_subjects.insert(error.rejected_subjects.begin(), error.rejected_subjects.end());
        auto accounting = std::move(eng.plan.accounting);
        eng.plan = entry;
        eng.plan.accounting = std::move(accounting);
        eng.side_offers = entry_offers;
    }
    catch (const FloorplanReservationExcluded&) {
        auto accounting = std::move(eng.plan.accounting);
        eng.plan = entry;
        eng.plan.accounting = std::move(accounting);
        eng.side_offers = entry_offers;
    }
}

template <class Result, class ResetFn, class RunFn>
DualPolicyResult<Result> run_dual_policy_parallel(
    Engine& eng, ScopedWorkerSlot free_slot, const FloorplanPlan& entry,
    const std::map<std::string, SideOffer>& entry_offers,
    const ResetFn& reset_on, const RunFn& run_on) {
    DualPolicyResult<Result> out;
    out.parallel_ran = true;
    Engine free_eng(eng);
    free_eng.plan.accounting = {};
    free_eng.rejected_subjects.clear();
    free_eng.rejection_reasons.clear();
    std::exception_ptr free_err;
    std::exception_ptr cons_err;
    detail::FutureJoiner joiner;
    joiner.futures.push_back(std::async(
        std::launch::async,
        [slot = std::move(free_slot), &free_eng, &reset_on, &run_on, &out, &free_err]() mutable {
            ScopedWorkerSlot owned = std::move(slot);
            reset_on(free_eng);
            try { out.free_result = run_on(free_eng, true); }
            catch (const FloorplanPackingInfeasible& error) {
                free_eng.rejected_subjects.insert(error.rejected_subjects.begin(), error.rejected_subjects.end());
            }
            catch (const FloorplanReservationExcluded&) {}
            catch (...) { free_err = std::current_exception(); }
        }));
    try { run_conservative_caught(eng, entry, entry_offers, reset_on, run_on, out.conservative); }
    catch (...) { cons_err = std::current_exception(); }
    joiner.futures.front().get();
    if (cons_err) std::rethrow_exception(cons_err);
    merge_engine_branch(eng, free_eng);
    if (free_err) std::rethrow_exception(free_err);
    out.free_plan = std::move(free_eng.plan);
    out.free_offers = std::move(free_eng.side_offers);
    return out;
}

template <class Result, class ResetFn, class RunFn>
DualPolicyResult<Result> run_dual_policy(
    Engine& eng, const ResetFn& reset_on, const RunFn& run_on) {
    const auto entry = eng.plan;
    const auto entry_offers = eng.side_offers;
    const bool allow_parallel =
        eng.in.worker_threads > 1 && !eng.in.experiment && !eng.shape_replay_trace;
    ScopedWorkerSlot free_slot = allow_parallel ? try_acquire_worker_slot() : ScopedWorkerSlot{};
    if (free_slot) {
        return run_dual_policy_parallel<Result>(eng, std::move(free_slot), entry, entry_offers, reset_on, run_on);
    }
    DualPolicyResult<Result> out;
    run_conservative_caught(eng, entry, entry_offers, reset_on, run_on, out.conservative);
    out.conservative_plan = eng.plan;
    out.conservative_offers = eng.side_offers;
    reset_on(eng);
    try { out.free_result = run_on(eng, true); }
    catch (const FloorplanPackingInfeasible& error) {
        eng.rejected_subjects.insert(error.rejected_subjects.begin(), error.rejected_subjects.end());
    }
    catch (const FloorplanReservationExcluded&) {}
    return out;
}

double run_fixed_branch(Engine& eng, bool free) {
    eng.plan.punch_free = free;
    if (!eng.attempt_pack(true)) {
        throw FloorplanPackingInfeasible(
            "floorplan: bounded placement search found no valid layout for the requested fixed outline "
            + outline_text(eng.plan.board_w, eng.plan.board_h)
            + "; this does not prove geometric infeasibility. Reconsider group shapes, poses or allocation; a larger outline is one option, not a demonstrated requirement.",
            eng.rejected_subjects);
    }
    eng.choose_connector_shapes();
    const double value = eng.estimate();
    if (!std::isfinite(value) || value < 0) {
        throw FloorplanError("floorplan: invalid fixed-outline estimate");
    }
    return value;
}

struct SearchBranchState {
    std::map<std::string, int> tally{
        {"generated", 0}, {"reject_aspect", 0}, {"reject_min_area", 0},
        {"reject_not_smaller", 0}, {"reject_pack", 0}, {"reject_law5_budget", 0}, {"accepted", 0}};
    std::optional<Winner> best;
    bool fit_seen = false;
    std::optional<FloorplanPlan> best_plan;
    std::map<std::string, SideOffer> best_offers;
    double min_area = 0.0;
};

std::optional<Winner> evaluate_search_outline(Engine& eng, SearchBranchState& st,
                                              const BuildPrecision& precision, double w, double h) {
    eng.board_size(w, h);
    if (!eng.attempt_pack(false)) { ++st.tally["reject_pack"]; return std::nullopt; }
    st.fit_seen = true;
    const double budget = cross_budget(w, h, eng.n_sub, eng.in.cross_budget_k);
    const double est = eng.estimate();
    if (!std::isfinite(est) || est < 0)
        throw FloorplanError("floorplan: invalid airwire estimate; cannot rank candidate");
    ++st.tally["accepted"];
    const Winner candidate{precision.area(w * h), w, h, est, budget};
    if (!st.best || prefer_outline(candidate, *st.best)) {
        st.best_plan = eng.plan;
        st.best_offers = eng.side_offers;
    }
    return candidate;
}

void search_coarse_and_fine(Engine& eng, SearchBranchState& st, const BuildPrecision& precision,
                            double sw, double sh, double seed_aspect, const std::set<double>& aspects) {
    const auto seed = eng.in.experiment ? eng.in.experiment->initial_outline : std::nullopt;
    if (seed) {
        const auto [w, h] = *seed;
        ++st.tally["generated"];
        if (w < h) ++st.tally["reject_aspect"];
        else if (w * h < st.min_area) ++st.tally["reject_min_area"];
        else st.best = evaluate_search_outline(eng, st, precision, w, h);
    }
    for (double aspect : aspects) for (int k = 0; k < 80; ++k) {
        checked_quantization_add(eng.plan.accounting.quantization_engagements, "outline_grow_step");
        const double grow = outline_grow(k);
        const double w = eng.quantize("outline_snap_up", sw + grow * (aspect / seed_aspect));
        const double h = eng.quantize("outline_snap_up", sh + grow);
        ++st.tally["generated"];
        if (st.best && precision.area(w * h) > std::get<0>(*st.best)) { ++st.tally["reject_not_smaller"]; break; }
        if (w < h) { ++st.tally["reject_aspect"]; continue; }
        if (w * h < st.min_area) { ++st.tally["reject_min_area"]; continue; }
        if (auto candidate = evaluate_search_outline(eng, st, precision, w, h)) {
            if (!st.best || prefer_outline(*candidate, *st.best)) st.best = candidate;
            break;
        }
    }
    if (!st.best) return;
    const double w0 = std::get<1>(*st.best), h0 = std::get<2>(*st.best);
    std::vector<double> ws, hs;
    for (int k = 0; k <= refine_span; ++k) {
        checked_quantization_add(eng.plan.accounting.quantization_engagements, "outline_fine_grid");
        ws.push_back(fine_shrink(w0, k));
        checked_quantization_add(eng.plan.accounting.quantization_engagements, "outline_fine_grid");
        hs.push_back(fine_shrink(h0, k));
    }
    auto visit = [&](int i, int j) {
        const double w = ws[static_cast<std::size_t>(i)], h = hs[static_cast<std::size_t>(j)];
        ++st.tally["generated"];
        if (w <= 0 || h <= 0 || w < h) { ++st.tally["reject_aspect"]; return false; }
        if (w * h >= std::get<1>(*st.best) * std::get<2>(*st.best) - 1e-6) { ++st.tally["reject_not_smaller"]; return false; }
        if (w * h < st.min_area) { ++st.tally["reject_min_area"]; return false; }
        if (auto candidate = evaluate_search_outline(eng, st, precision, w, h)) { st.best = candidate; return true; }
        return false;
    };
    if (eng.in.experiment && eng.in.experiment->multiscale_outline) multiscale_outline_indices(refine_span, visit);
    else for (int i = 0; i <= refine_span; ++i) for (int j = 0; j <= refine_span; ++j) visit(i, j);
}

Winner run_search_branch(Engine& eng, bool free, double sw, double sh,
                         double seed_aspect, const std::set<double>& aspects) {
    const BuildPrecision precision{eng.plan.accounting.quantization_engagements};
    eng.plan.punch_free = free;
    eng.ledger_pass(free);
    SearchBranchState st;
    st.min_area = eng.packing_area_bound(free);
    const auto record_tally = [&] {
        Inputs ti;
        for (const auto* key : {"generated", "reject_aspect", "reject_min_area",
                                "reject_not_smaller", "reject_pack", "reject_law5_budget", "accepted"})
            ti.emplace_back(key, jvalue(st.tally.at(key)));
        eng.calc("outline_candidates", jvalue(st.tally.at("generated")), std::move(ti), "sizing.pass");
    };
    search_coarse_and_fine(eng, st, precision, sw, sh, seed_aspect, aspects);
    if (!st.best) {
        record_tally();
        throw FloorplanPackingInfeasible(
            std::string("floorplan: no accepted candidate on searched outlines (blocks ")
            + (st.fit_seen ? "did" : "never") + " fit; aggregate airwire is advisory)",
            eng.rejected_subjects);
    }
    auto accounting = std::move(eng.plan.accounting);
    eng.plan = std::move(*st.best_plan);
    eng.plan.accounting = std::move(accounting);
    eng.side_offers = std::move(st.best_offers);
    std::get<3>(*st.best) = eng.refine_screened_incumbent(std::get<3>(*st.best));
    if (!std::isfinite(std::get<3>(*st.best)) || std::get<3>(*st.best) < 0)
        throw FloorplanError("floorplan: invalid final refined airwire estimate on "
            + outline_text(eng.plan.board_w, eng.plan.board_h) + " — refusing to emit a stale screening estimate");
    record_tally();
    eng.calc("law5_airwire_budget", jvalue(precision.value(std::get<4>(*st.best))), {{"cross_k", jvalue(eng.in.cross_budget_k)},
        {"board_w", jvalue(eng.plan.board_w)}, {"board_h", jvalue(eng.plan.board_h)}, {"n_subsystems", jvalue(eng.n_sub)}}, "sizing.pass");
    eng.calc("pass_winner", jvalue(outline_text(eng.plan.board_w, eng.plan.board_h)),
        winner_inputs(*st.best, eng.plan.accounting.quantization_engagements), "sizing.pass");
    return *st.best;
}
}  // namespace

std::string Engine::rejection_text() const {
    std::vector<std::pair<std::size_t,std::string>> rows;
    for (const auto& [reason,count]:rejection_reasons) rows.emplace_back(count,reason);
    std::stable_sort(rows.begin(),rows.end(),[](const auto& a,const auto& b){return a.first>b.first;});
    std::string text;
    std::map<std::string,std::vector<std::string>> by_edge;
    for (const auto& [sheet,edge]:edge_of) by_edge[edge].push_back(sheet);
    text+="\n  edge assignment:";
    for (const auto& [edge,names]:by_edge) {
        text+=" "+edge;
        for (const auto& name:names) text+=" "+name;
        text+=";";
    }
    for (const auto& [count,reason]:rows) text+="\n  rejected "+std::to_string(count)+"x at "+reason;
    return text;
}

std::set<std::string> deferred_connector_names(const std::string& expectation,const std::set<std::string>& reserving) {
    // These are literal identifiers, not a user-supplied pattern. Match the
    // previous ECMAScript word boundaries without instantiating a regex engine
    // in every compile/source audit of this translation unit. Retain the C++
    // locale's alphanumeric classification (including non-ASCII byte facets).
    const std::locale locale;
    const auto& characters=std::use_facet<std::ctype<char>>(locale);
    const auto word=[&](char c){return c=='_' || characters.is(std::ctype_base::alnum,c);};
    std::set<std::string> result;
    for(const std::string_view name:reserving) {
        for(auto at=expectation.find(name);at!=std::string::npos;at=expectation.find(name,at+name.size())) {
            const auto end=at+name.size();
            if((at==0 || !word(expectation[at-1])) &&
               (end==expectation.size() || !word(expectation[end]))) {
                result.emplace(name);break;
            }
        }
    }
    return result;
}

double Engine::packing_area_bound(bool free) {
    const int reserved=free ? occ_top:occ_punch;
    const auto& sets=shape_sets[free ? 1:0];
    std::vector<std::vector<PackingAreaOption>> bodies;
    if(!in.project.daughter_mode) bodies.push_back({{plan.som.w*plan.som.h,reserved}});
    for(const auto* b:blocks()) {
        const auto variants=sets.find(b->name);
        std::vector<PackingAreaOption> options;
        if(b->kind=="interior" && variants!=sets.end()) {
            for(std::size_t i=0;i<variants->second.size();++i) {
                const auto& s=variants->second[i];
                // An envelope is not solid area in component-only mode.
                // Zero is a sound loose bound, not a free-space estimate.
                options.push_back({component_shapes.count({b->name,static_cast<int>(i)})?0:s.w*s.h,side_mask(s.side)});
            }
        } else {
            const auto wh=zbox.at(b->name);
            options.push_back({component_shapes.count({b->name,0})?0:wh.first*wh.second,b->kind=="edge" ? reserved:occ_top});
        }
        bodies.push_back(std::move(options));
    }
    // Both normal and expanded shape selection can use opposite faces. Summing
    // all primary areas is not a necessary bound for either two-sided mode.
    // Child punches and clearances can only tighten feasibility; packing still
    // checks them independently after this conservative area filter.
    return packing_area_lower_bound(bodies,occ_top,occ_bottom);
}

void Engine::initialize() {
    std::vector<std::string> sheet_names;
    std::vector<std::tuple<std::string,bool,std::string,std::vector<std::string>>> bindings;
    for (const auto& sc:in.sheets) sheet_names.push_back(sc.name);
    for (const auto& b:in.link.bindings) {
        const bool deferred=b.status=="deferred" && !b.ptype.expect.empty();
        bindings.emplace_back(b.sheet,deferred,deferred ? b.ptype.expect : "",b.targets);
    }
    std::map<std::string,std::vector<std::pair<std::string,int>>> aff;
    for (const auto& row:j_affinity(sheet_names,bindings,in.roles)) aff.emplace(row);
    std::vector<std::tuple<std::string,double,double>> jack_rows;
    for (const auto& j:plan.som.js) jack_rows.emplace_back(j.ref,j.x,j.y);
    std::map<std::string,std::string> j_edges;
    for (const auto& row:j_edge_map(jack_rows,plan.som.w,plan.som.h)) j_edges.emplace(row);
    const FloorplanSpec spec=in.spec.value_or(FloorplanSpec{});
    const auto spec_order=spec.edge_order();
    std::set<std::string> regs;
    for (const auto& r:in.regulators) regs.insert(r.sheet);
    const std::set<std::string> reserving_sheets=sheets_reserving_edge(in.roles);
    std::map<std::string,std::set<std::string>> zone_refs;
    for (const auto& sc:in.sheets) for (const auto* p:zone_parts(sc)) {
        zone_refs[sc.name].insert(p->ref);
        const auto wh=part_dims(p->footprint); raw_area+=wh.first*wh.second;
    }
    const auto sheet_edges=floorplan_sheet_edges(in);
    for (const auto& [name,sc]:sheets) {
        auto parts=zone_parts(*sc);
        if ((module_connector_sheet(in.roles,name) || under_module_sheet(in.roles,name)) && parts.empty()) continue;
        FloorplanBlock b; b.name=name; b.n_parts=static_cast<int>(parts.size()); b.j_aff=aff[name];
        std::sort(parts.begin(),parts.end(),[](const auto* a,const auto* b){return a->ref<b->ref;});
        for (const auto* p:parts) if (const auto* fact=connector_fact(in.project.connectors,p->value); fact && fact->edge_pinned) {
            const auto wh=part_dims(p->footprint); b.conns.push_back({p->ref,p->value,wh.first,wh.second});
        }
        std::set<std::string> reserved;
        for (const auto& pt:sc->port_types) {
            const auto names=deferred_connector_names(pt.expect,reserving_sheets);
            reserved.insert(names.begin(),names.end());
        }
        b.reserved.assign(reserved.begin(),reserved.end());
        const auto assigned=sheet_edges.find(name);
        const bool is_edge=assigned!=sheet_edges.end();
        b.kind=is_edge ? "edge":"interior";
        if (is_edge) {
            edge_of[name]=assigned->second.edge;
            if (assigned->second.stated) {
                b.pinned=true;
                if (spec_order.count(name)) b.order_hint=spec_order.at(name);
            }
            plan.edge_blocks.push_back(std::move(b));
        } else plan.interior_blocks.push_back(std::move(b));
    }
    // Net order follows the original sheet/net insertion order. It controls
    // floating-point affinity accumulation and must not be replaced by sorting.
    std::vector<std::pair<std::string,std::set<std::string>>> net_sheets;
    std::map<std::string,std::size_t> net_index;
    std::map<std::string,std::set<std::string>> port_sheets;
    std::set<std::string> som_nets;
    for (const auto& sc:in.sheets) {
        for (const auto& n:sc.nets) {
            if (module_connector_sheet(in.roles,sc.name)) {
                som_nets.insert(n.name);
                bool auxiliary=false;
                for (const auto& p:n.pins) if (zone_refs[sc.name].count(p.ref)) auxiliary=true;
                if (!auxiliary) continue;
            }
            if (n.net_class=="port") port_sheets[n.name].insert(sc.name);
            const auto inserted=net_index.emplace(n.name,net_sheets.size());
            if (inserted.second) net_sheets.emplace_back(n.name,std::set<std::string>{});
            net_sheets[inserted.first->second].second.insert(sc.name);
        }
        if (!module_connector_sheet(in.roles,sc.name) && std::any_of(sc.parts.begin(),sc.parts.end(),[](const auto& p){return p.footprint.find("MountingHole")==std::string::npos;})) ++n_sub;
    }
    for (auto& b:plan.interior_blocks) {
        const auto explicit_anchor=spec.interior.find(b.name);
        if (explicit_anchor!=spec.interior.end()) {
            const auto& a=explicit_anchor->second; b.pinned=true; b.pull=a.pull;
            auto sv=a.side.value_or("E");
            if (sv=="top" || sv=="bottom" || sv=="either") { b.layer_pref=sv; sv="E"; }
            if (a.layer) b.layer_pref=*a.layer;
            b.zone=a.near ? "@"+*a.near:sv; continue;
        }
        std::optional<std::string> seat;
        for (const auto& t:in.compose.index.hard) {
            if (t.kind!="near_max" || !t.bound) continue;
            const std::string other=t.subject==b.name ? t.target() : t.target()==b.name ? t.subject : std::string{};
            if (other.empty() || !std::any_of(plan.edge_blocks.begin(),plan.edge_blocks.end(),[&](const auto& e){return e.name==other;})) continue;
            if (seat && *seat!=other) throw FloorplanError("floorplan: "+b.name+" is held within reach of two edge blocks, "+*seat+" and "+other+"; state its seat in floorplan.json");
            seat=other;
        }
        if (seat) {
            FloorplanPull pull; pull.to=*seat; pull.weight=edge_seat_pull_weight; pull.face="inboard"; pull.exclusive=true;
            pull.face_present=pull.exclusive_present=true;
            pull.basis="derived: hard near_max term between "+b.name+" and the edge block "+*seat;
            b.pull=pull; b.zone="@"+*seat; continue;
        }
        bool reg=regs.count(b.name)!=0;
        for (const auto& p:in.project.reg_band_prefixes) reg |= starts(b.name,p);
        if (reg) { b.zone="E"; continue; }
        const auto dominant=dominant_j(b.j_aff);
        if (dominant && !j_edges.count(*dominant)) throw FloorplanError("floorplan: affinity references missing SoM connector "+*dominant);
        b.zone=dominant ? j_edges.at(*dominant):"E";
        int best_n=0; const FloorplanBlock* best=nullptr;
        for (const auto& e:plan.edge_blocks) {
            int n=0;
            for (const auto& [net,members]:port_sheets) { (void)net; if (members==std::set<std::string>{b.name,e.name}) ++n; }
            if (n>best_n) { best_n=n; best=&e; }
        }
        if (best_n>=2) b.zone="@"+best->name;
    }
    for (const auto& [net,members]:net_sheets) {
        if (members.size()==2) ++channel_demand[{*members.begin(),*members.rbegin()}];
        if (members.size()<2 && !som_nets.count(net)) continue;
        const double w=1.0/std::max<std::size_t>(1,members.size()+(som_nets.count(net) ? 1:0));
        for (auto a=members.begin();a!=members.end();++a) {
            if (som_nets.count(net)) som_pull[*a]+=w;
            for (auto b=std::next(a);b!=members.end();++b) {
                add_weight(affinity[*a],*b,w); add_weight(affinity[*b],*a,w);
            }
        }
    }
}

void Engine::ledger_initial(double sw,double sh) {
    const BuildPrecision precision{plan.accounting.quantization_engagements};
    calc("overmold_side_gap",jvalue(overmold_gap),{{"plug_width",jvalue(overmold_plug_width)},{"copper_half_width",jvalue(overmold_copper_half_width)}});
    calc("edge_band",jvalue(edge_band),{{"edge_depth_cap",jvalue(edge_depth_cap)},{"edge_band_relief",jvalue(edge_band_relief)}});
    calc("occ_punch_mask",jvalue(occ_punch),{{"occ_top",jvalue(occ_top)},{"occ_bottom",jvalue(occ_bottom)}});
    static const std::string via_cost_name="est_via_cost";
    checked_quantization_add(plan.accounting.quantization_engagements,via_cost_name);
    const double ordinary=floorplan_experiment_via_cost(in.experiment.get(),false,est_via_cost(false));
    checked_quantization_add(plan.accounting.quantization_engagements,via_cost_name);
    const double impedance=floorplan_experiment_via_cost(in.experiment.get(),true,est_via_cost(true));
    calc("est_via_ordinary",jvalue(ordinary),{{"via_cost",jvalue(ordinary)}});
    calc("est_via_impedance",jvalue(impedance),{{"via_cost",jvalue(impedance)}});
    int nj=0;
    for (const auto& sc:in.sheets) if (module_connector_sheet(in.roles,sc.name)) ++nj;
    calc("subsystem_count",jvalue(n_sub),{{"n_sheets",jvalue(static_cast<int>(in.sheets.size()))},{"n_som_j",jvalue(nj)},
        {"n_mechanical_only",jvalue(static_cast<int>(in.sheets.size())-n_sub-nj)}});
    calc("seed_outline",jvalue(outline_text(sw,sh)),{{"som_w",jvalue(plan.som.w)},{"som_h",jvalue(plan.som.h)},
        {"som_halo",jvalue(som_halo)},{"edge_band",jvalue(edge_band)},{"component_area",jvalue(precision.value(raw_area))},
        {"pack_efficiency",jvalue(fill)},{"perimeter_keepout",jvalue(perimeter)},{"seed_w",jvalue(sw)},{"seed_h",jvalue(sh)}});
    int low=0,high=0;
    for (const auto& [sheet,wh]:in.geometry.zone_box) {
        (void)wh;
        for (const auto* offsets:{&in.geometry.top_off,&in.geometry.bot_off}) {
            const auto os=offsets->find(sheet);
            if (os==offsets->end()) continue;
            for (const auto& [ref,xy]:os->second) {
                (void)xy;
                if (!in.geometry.resolvable.count(ref)) continue;
                const int pins=footprint(in.geometry.resolvable.at(ref)).pins;
                if (pins>=min_subject_pins) { if (pins<=8) ++low; else ++high; }
            }
        }
    }
    calc("d13_tier_population",jvalue(low+high),{{"n_subjects",jvalue(low+high)},{"tier_le2_0p20",jvalue(0)},
        {"tier_le8_1p50",jvalue(low)},{"tier_ge9_2p00",jvalue(high)}});
    const auto [gw,gh,cols,rows]=under_module_grid(plan.som.w,plan.som.h,plan.dec_count,dec_inset,&plan.accounting.quantization_engagements);
    calc("decoupling_grid",jvalue(plan.dec_count),{{"n_caps",jvalue(plan.dec_count)},{"som_w",jvalue(plan.som.w)},
        {"som_h",jvalue(plan.som.h)},{"inset",jvalue(dec_inset)},{"grid_w",jvalue(precision.dimension(gw))},
        {"grid_h",jvalue(precision.dimension(gh))},{"cols",jvalue(cols)},{"rows",jvalue(rows)}});
}
void Engine::ledger_sides() {
    const BuildPrecision precision{plan.accounting.quantization_engagements};
    int two=0,bottom=0,single=0;
    for (const auto& [name,s]:side_offers) {
        if (!s.incumbent) {
            ++single; calc("side_fixed",jvalue(s.chosen),{{"label",jvalue(name)},{"offered",jvalue(s.offered)},{"shape_idx",jvalue(s.shape)}});
        } else {
            ++two; if (s.chosen=="bottom") ++bottom;
            calc("side_choice",jvalue(s.chosen),{{"label",jvalue(name)},{"offered",jvalue(s.offered)},
                {"est_incumbent",jvalue(precision.value(*s.incumbent))},{"est_challenger",jvalue(precision.value(*s.challenger))},
                {"margin",jvalue(precision.margin(*s.incumbent-*s.challenger))}});
        }
    }
    calc("side_census",jvalue(two+single),{{"n_blocks",jvalue(two+single)},{"n_two_face",jvalue(two)},
        {"n_chose_bottom",jvalue(bottom)},{"n_single_face",jvalue(single)}});
}

FloorplanPlan Engine::run() {
    const BuildPrecision precision{plan.accounting.quantization_engagements};
    ledger_open();
    initialize();
    const auto outline=derive_outline_wh(plan.som.w,plan.som.h,som_halo,edge_band,perimeter,fill,raw_area);
    const double sw=std::get<0>(outline),sh=std::get<1>(outline),bw=std::get<2>(outline),bh=std::get<3>(outline),
                 aw=std::get<4>(outline),ah=std::get<5>(outline);
    const std::string seed_note="SoM "+outline_text(plan.som.w,plan.som.h)+" + "+number(som_halo)+"mm halo + "+number(edge_band)+
        "mm connector band/edge -> core "+outline_text(bw,bh)+"; component area "+number(raw_area,0)+"mm2 / "+number(fill)+
        " fill -> area floor "+number(aw,0)+"x"+number(ah,0)+"; + "+number(perimeter)+"mm perimeter keepout -> "+
        outline_text(sw,sh)+" mm (rounded up to 5mm grid)";
    board_size(sw,sh); plan.outline_note=seed_note;
    prepare_geometry(); ledger_initial(sw,sh); prepare_cross();
    calc("est_via_class_split",jvalue(n_impedance),{{"n_cross_nets",jvalue(static_cast<int>(cross_nets.size()))},
        {"n_impedance",jvalue(n_impedance)},{"n_ordinary",jvalue(static_cast<int>(cross_nets.size())-n_impedance)},
        {"impedance_classes",jvalue(impedance_classes)}});
    std::map<std::string,std::tuple<int,Halo,Halo>> pristine;
    for (auto* b:blocks()) pristine[b->name]={b->shape_idx,b->fanout_reach,b->fanout_inset};
    auto reset_on=[&](Engine& e) {
        for (auto* b:e.blocks()) std::tie(b->shape_idx,b->fanout_reach,b->fanout_inset)=pristine.at(b->name);
    };
    auto restore=[&](const FloorplanPlan& saved) {
        auto accounting=std::move(plan.accounting); plan=saved; plan.accounting=std::move(accounting);
    };
    const bool fixed_daughter = in.project.daughter_mode;
    if (fixed_daughter && in.spec && in.spec->outline &&
        (in.spec->outline->first != plan.som.w || in.spec->outline->second != plan.som.h))
        throw FloorplanError("floorplan: daughter mode fixed outline disagrees with module dimensions");
    if (fixed_daughter || (in.spec && in.spec->outline)) {
        const double fw = fixed_daughter ? plan.som.w : in.spec->outline->first;
        const double fh = fixed_daughter ? plan.som.h : in.spec->outline->second;
        board_size(fw, fh);
        auto dual = run_dual_policy<double>(*this, reset_on, [&](Engine& e, bool free) {
            return run_fixed_branch(e, free);
        });
        const auto& conservative_estimate = dual.conservative;
        const auto& free_est = dual.free_result;
        if (!conservative_estimate && !free_est)
            throw FloorplanPackingInfeasible("floorplan: bounded placement search found no valid layout for the requested fixed outline "
                + outline_text(plan.board_w, plan.board_h)
                + " under either reservation policy; this does not prove geometric infeasibility." + rejection_text(), rejected_subjects);
        double estimate_real = free_est.value_or(0.0);
        if (conservative_estimate && (!free_est || *free_est >= *conservative_estimate - 1e-6)) {
            estimate_real = *conservative_estimate;
            if (!dual.parallel_ran) {
                restore(*dual.conservative_plan);
                side_offers = std::move(dual.conservative_offers);
            }
            fallback("punch_free_plan_rejected");
        } else if (dual.parallel_ran) {
            auto accounting = std::move(plan.accounting);
            plan = std::move(*dual.free_plan);
            plan.accounting = std::move(accounting);
            side_offers = std::move(dual.free_offers);
        }
        const double area=precision.area(plan.board_w*plan.board_h);
        const double budget=cross_budget(plan.board_w,plan.board_h,n_sub,in.cross_budget_k);
        calc("plan_choice",jvalue(conservative_estimate?"fixed":"fixed-free-recovery"),{{"conservative_area",conservative_estimate?jvalue(area):jvalue("unavailable")},{"conservative_est",conservative_estimate?jvalue(precision.value(*conservative_estimate)):jvalue("unavailable")},
            {"free_area",jvalue(area)},{"free_est",jvalue(free_est ? precision.value(*free_est):0.0)}});
        ledger_sides();
        auto inputs=winner_inputs({area,plan.board_w,plan.board_h,estimate_real,budget},plan.accounting.quantization_engagements); inputs.emplace_back("plan",jvalue("fixed"));
        calc("sizing_winner",jvalue(outline_text(plan.board_w,plan.board_h)),std::move(inputs));
        plan.outline_note="FIXED outline "+outline_text(plan.board_w,plan.board_h)+" mm declared in carrier/floorplan.json; estimated cross-subsystem airwire "+
            number(estimate_real,0)+" mm (advisory airwire reference "+number(budget,0)+" mm; not an acceptance constraint)";
        return std::move(plan);
    }
    const double seed_aspect=precision.aspect(sw/sh);
    const std::set<double> aspects{seed_aspect,1,1.1,1.2,1.3,1.4};
    auto dual = run_dual_policy<Winner>(*this, reset_on, [&](Engine& e, bool free) {
        return run_search_branch(e, free, sw, sh, seed_aspect, aspects);
    });
    const auto& conservative_best = dual.conservative;
    const auto& free_best = dual.free_result;
    if (!conservative_best && !free_best)
        throw FloorplanPackingInfeasible("floorplan: automatic sizing found no accepted layout under either reservation policy; bounded search exhaustion is not proof of geometric infeasibility" + rejection_text(), rejected_subjects);
    Winner best = conservative_best ? *conservative_best : *free_best;
    std::string choice = "conservative";
    if (free_best && (!conservative_best || prefer_outline(*free_best, best))) {
        best = *free_best;
        choice = "free";
        if (dual.parallel_ran) {
            auto accounting = std::move(plan.accounting);
            plan = std::move(*dual.free_plan);
            plan.accounting = std::move(accounting);
            side_offers = std::move(dual.free_offers);
        }
    } else {
        if (!dual.parallel_ran) {
            restore(*dual.conservative_plan);
            side_offers = std::move(dual.conservative_offers);
        }
        fallback("punch_free_plan_rejected");
    }
    calc("plan_choice",jvalue(choice),{{"conservative_area",conservative_best?jvalue(std::get<0>(*conservative_best)):jvalue("unavailable")},
        {"conservative_est",conservative_best?jvalue(precision.value(std::get<3>(*conservative_best))):jvalue("unavailable")},
        {"free_area",jvalue(free_best ? std::get<0>(*free_best):0.0)},{"free_est",jvalue(free_best ? precision.value(std::get<3>(*free_best)):0.0)}});
    ledger_sides();
    auto wi=winner_inputs(best,plan.accounting.quantization_engagements); wi.emplace_back("plan",jvalue(choice));
    calc("sizing_winner",jvalue(outline_text(plan.board_w,plan.board_h)),std::move(wi));
    std::string aspect_text;
    for (double a:aspects) { if (!aspect_text.empty()) aspect_text+=", "; aspect_text+=number(a); }
    plan.outline_note=seed_note+"; then bounded search over aspects "+aspect_text+" -> "+outline_text(plan.board_w,plan.board_h)+
        " mm (the smallest feasible board FOUND by this bounded aspect/grid search and greedy packing order, not a global minimum; holding the REAL 2-sided packed blocks with the estimated cross-subsystem airwire "+number(std::get<3>(best),0)+
        " mm; advisory airwire reference "+number(std::get<4>(best),0)+" mm, not an acceptance constraint), SoM "+
        outline_text(plan.som.w,plan.som.h)+" centered";
    if(in.experiment&&in.experiment->multiscale_outline)
        plan.outline_note+="; opt-in multiscale axis/diagonal refinement, not the complete fine-grid scan; may stop at a larger local solution";
    if(in.experiment&&in.experiment->initial_outline) {
        const auto [w,h]=*in.experiment->initial_outline;
        plan.outline_note+="; supplied initial candidate "+outline_text(w,h)+
            " mm was independently re-evaluated; bounded refinement coverage depends on the incumbent";
    }
    return std::move(plan);
}
}  // namespace schgen::floorplan_detail

namespace schgen {
std::map<std::string, FloorplanSheetEdge> floorplan_sheet_edges(const FloorplanInput& in) {
    static const std::vector<std::string> board_edges{"N","E","S","W"};
    const FloorplanSpec spec=in.spec.value_or(FloorplanSpec{});
    const auto stated=spec.edge_of();
    std::vector<std::string> names;
    std::vector<std::tuple<std::string,bool,std::string,std::vector<std::string>>> bindings;
    for (const auto& sc:in.sheets) names.push_back(sc.name);
    for (const auto& b:in.link.bindings) {
        const bool deferred=b.status=="deferred" && !b.ptype.expect.empty();
        bindings.emplace_back(b.sheet,deferred,deferred ? b.ptype.expect : "",b.targets);
    }
    std::map<std::string,std::vector<std::pair<std::string,int>>> aff;
    for (const auto& row:j_affinity(names,bindings,in.roles)) aff.emplace(row);
    std::vector<std::tuple<std::string,double,double>> jack_rows;
    for (const auto& j:in.som.js) jack_rows.emplace_back(j.ref,j.x,j.y);
    std::map<std::string,std::string> j_edges;
    for (const auto& row:j_edge_map(jack_rows,in.som.w,in.som.h)) j_edges.emplace(row);
    const std::set<std::string> reserving=sheets_reserving_edge(in.roles);
    std::map<std::string,FloorplanSheetEdge> out;
    for (const auto& sc:in.sheets) {
        const auto& role=sheet_role(in.roles,sc.name);
        bool parts=false,connector=false;
        if (role.region!=SheetRegion::under_module)
            for (const auto& p:sc.parts) if (p.ref!=role.module_connector) {
                parts=true;
                const auto* fact=connector_fact(in.project.connectors,p.value);
                connector|=fact && fact->edge_pinned;
            }
        if ((module_connector_sheet(in.roles,sc.name) || under_module_sheet(in.roles,sc.name)) && !parts) continue;
        const bool reserved=reserving.count(sc.name)!=0;
        FloorplanSheetEdge row;
        if (stated.count(sc.name)) {
            row.edge=stated.at(sc.name); row.stated=true; row.candidates={row.edge};
            out.emplace(sc.name,std::move(row)); continue;
        }
        if (!(connector || reserved) || spec.interior.count(sc.name)) continue;
        if (in.project.daughter_mode) {
            std::set<std::string> occupied;
            for (const auto& [jack, edge] : j_edges) {
                (void)jack;
                occupied.insert(edge);
            }
            for (const auto& e : board_edges)
                if (!occupied.count(e)) row.candidates.push_back(e);
            if (!row.candidates.empty()) {
                const auto choice=in.edge_choice.find(sc.name);
                const std::size_t pick=choice==in.edge_choice.end() ? 0 : choice->second%row.candidates.size();
                row.edge=row.candidates[pick];
                out.emplace(sc.name,std::move(row));
                continue;
            }
        }
        auto ranked=aff[sc.name];
        std::stable_sort(ranked.begin(),ranked.end(),[](const auto& a,const auto& b){
            return a.second!=b.second ? a.second>b.second : a.first<b.first;});
        for (const auto& [jack,count]:ranked) {
            (void)count;
            const auto found=j_edges.find(jack);
            if (found==j_edges.end()) throw FloorplanError("floorplan: affinity references missing SoM connector "+jack);
            if (std::find(row.candidates.begin(),row.candidates.end(),found->second)==row.candidates.end()) row.candidates.push_back(found->second);
        }
        for (const auto& e:board_edges)
            if (std::find(row.candidates.begin(),row.candidates.end(),e)==row.candidates.end()) row.candidates.push_back(e);
        const auto choice=in.edge_choice.find(sc.name);
        const std::size_t pick=choice==in.edge_choice.end() ? 0 : choice->second%row.candidates.size();
        row.edge=row.candidates[pick];
        out.emplace(sc.name,std::move(row));
    }
    return out;
}

FloorplanPlan build_floorplan(const FloorplanInput& input, ExecutionFailureReceipt* failure) {
    std::optional<floorplan_detail::Engine> engine;
    try { engine.emplace(input);return engine->run(); }
    catch (...) {
        const auto& prefix=engine ? engine->plan.accounting : input.accounting;
        capture_execution_failure(failure,{prefix.quantization_engagements,prefix.fallback_events});
        throw;
    }
}
}  // namespace schgen
