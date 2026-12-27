#include "route_run_driver_internal.hpp"

#include <algorithm>
#include <iomanip>
#include <set>
#include <sstream>
#include <tuple>

namespace schgen::route::run_detail {

struct TipCombo {
    std::optional<Point> nf_tip, ns_tip, ff_tip, fs_tip;
};

struct YieldStub {
    std::size_t state_idx = 0, term_idx = 0;
    double dist = 0;
    bool is_drop = false;
};

using OwnStubLift = std::tuple<std::size_t, std::size_t, std::vector<std::size_t>>;

struct PairSpanCtx {
    DriverContext& ctx;
    const std::vector<PairBridge>& bridges;
    const std::vector<std::vector<PairSpan>>& all_spans;
    std::size_t couple = 0;
    std::size_t slot = 0;
    std::size_t nf = 0, ns = 0, ff = 0, fs = 0;
    Point near_mid{};
    Point far_mid{};
    SearchSetup pair_setup;
    std::size_t spec_budget = 0;
    double cum_skew = 0.0;
    Nm skew_most = 0;
    std::vector<std::size_t> trunk_first;
    std::vector<std::size_t> trunk_second;
    std::set<std::size_t> trunk_first_terms;
    std::set<std::size_t> trunk_second_terms;
};

static std::optional<Point> exit_tip_of(const std::vector<PairBridge>& bridges, bool is_first, std::size_t couple_idx, std::size_t term) {
    const auto& tips = is_first ? bridges[couple_idx].first_exit_tip : bridges[couple_idx].second_exit_tip;
    const auto it = tips.find(term);
    return it == tips.end() ? std::nullopt : std::optional<Point>{it->second};
}

static std::vector<std::size_t> end_items_of(const std::vector<PairBridge>& bridges, const State& state, std::size_t terminal,
                                             bool is_first, std::size_t couple_idx) {
    const PairBridge& bridge = bridges[couple_idx];
    const auto& groups = is_first ? bridge.first_groups : bridge.second_groups;
    const auto& copper = is_first ? bridge.first_copper : bridge.second_copper;
    const auto git = groups.find(terminal);
    if (git == groups.end()) return with_stubs(state, terminal);
    std::vector<std::size_t> items;
    for (const std::size_t member : git->second) {
        items.insert(items.end(), state.job.terminals[member].items.begin(), state.job.terminals[member].items.end());
        items.insert(items.end(), state.stubs[member].begin(), state.stubs[member].end());
    }
    const auto cit = copper.find(terminal);
    if (cit != copper.end()) items.insert(items.end(), cit->second.begin(), cit->second.end());
    return items;
}

std::optional<GlobalPlan> build_pair_global(const DriverContext& ctx, const std::vector<PairBridge>& bridges,
                                            const std::vector<std::vector<PairSpan>>& couple_spans) {
    if (ctx.couples.empty() || ctx.setup.drops_alone) return std::nullopt;
    std::vector<GlobalNet> pair_nets;
    for (std::size_t couple = 0; couple < ctx.couples.size(); ++couple) {
        if (ctx.settled[couple]) continue;
        const State& one = ctx.states[ctx.couples[couple].first];
        const State& two = ctx.states[ctx.couples[couple].second];
        const Net& net_info = ctx.board.nets[static_cast<std::size_t>(one.job.net)];
        const NetClass& nc = ctx.board.rules.classes[net_info.net_class];
        const Nm pair_w = nc.pair_width > 0 ? 2 * nc.pair_width + nc.pair_gap : 2 * nc.track;
        GlobalNet entry{one.job.net, false, {}, pair_w, nc.clearance, 2, net_info.bound};
        for (const PairSpan& span : couple_spans[couple]) {
            auto push_mid = [&](std::size_t f_idx, std::size_t s_idx) {
                const Item& f_pad = ctx.world.item(one.job.terminals[f_idx].items.front());
                const Item& s_pad = ctx.world.item(two.job.terminals[s_idx].items.front());
                const std::optional<Point> f_tip = exit_tip_of(bridges, true, couple, f_idx);
                const std::optional<Point> s_tip = exit_tip_of(bridges, false, couple, s_idx);
                const Point fc = f_tip ? *f_tip : one.job.terminals[f_idx].centre;
                const Point sc = s_tip ? *s_tip : two.job.terminals[s_idx].centre;
                const Point mid{(fc.x + sc.x) / 2, (fc.y + sc.y) / 2};
                const std::size_t lo = std::max(f_pad.first, s_pad.first), hi = std::min(f_pad.last, s_pad.last);
                if (lo <= hi) entry.pins.push_back({mid, lo, hi});
            };
            push_mid(span.near_first, span.near_second);
            push_mid(span.far_first, span.far_second);
        }
        if (entry.pins.size() >= 2) pair_nets.push_back(std::move(entry));
    }
    if (pair_nets.empty()) return std::nullopt;
    return plan_global(ctx.world, pair_nets, ctx.setup.search.via);
}

static std::vector<TipCombo> build_tip_combos(const PairBridge& bridge, std::size_t nf, std::size_t ns, std::size_t ff, std::size_t fs,
                                              const std::optional<Point>& nf_tip, const std::optional<Point>& ns_tip,
                                              const std::optional<Point>& ff_tip, const std::optional<Point>& fs_tip) {
    std::vector<TipCombo> tip_combos{{nf_tip, ns_tip, ff_tip, fs_tip}};
    const auto& alts_map = bridge.alt_tips;
    std::vector<std::pair<std::optional<Point>, std::optional<Point>>> near_opts{{nf_tip, ns_tip}};
    if (const auto nit = alts_map.find({nf, ns}); nit != alts_map.end())
        for (const auto& [p1, p2] : nit->second)
            if (!nf_tip || !ns_tip || !(*nf_tip == p1 && *ns_tip == p2)) near_opts.emplace_back(p1, p2);
    std::vector<std::pair<std::optional<Point>, std::optional<Point>>> far_opts{{ff_tip, fs_tip}};
    if (const auto fit = alts_map.find({ff, fs}); fit != alts_map.end())
        for (const auto& [p1, p2] : fit->second)
            if (!ff_tip || !fs_tip || !(*ff_tip == p1 && *fs_tip == p2)) far_opts.emplace_back(p1, p2);
    const std::size_t max_alt_tips = static_cast<std::size_t>(constants::pair_alt_tip_cap.value);
    for (std::size_t ni = 0; ni < near_opts.size() && tip_combos.size() <= max_alt_tips; ++ni)
        for (std::size_t fi = 0; fi < far_opts.size() && tip_combos.size() <= max_alt_tips; ++fi) {
            if (ni == 0 && fi == 0) continue;
            tip_combos.push_back({near_opts[ni].first, near_opts[ni].second, far_opts[fi].first, far_opts[fi].second});
        }
    return tip_combos;
}

static PairEnds make_pair_ends(const PairSpanCtx& psc, const State& one, const State& two, const TipCombo& tc) {
    PairEnds pe;
    pe.near_first = end_items_of(psc.bridges, one, psc.nf, true, psc.couple);
    pe.near_second = end_items_of(psc.bridges, two, psc.ns, false, psc.couple);
    pe.far_first = end_items_of(psc.bridges, one, psc.ff, true, psc.couple);
    pe.far_second = end_items_of(psc.bridges, two, psc.fs, false, psc.couple);
    pe.near_first_tip = tc.nf_tip;
    pe.near_second_tip = tc.ns_tip;
    pe.far_first_tip = tc.ff_tip;
    pe.far_second_tip = tc.fs_tip;
    pe.prior_skew = psc.cum_skew;
    const std::size_t span_count = psc.all_spans[psc.couple].size();
    if (psc.skew_most > 0) pe.skew_limit = std::max<Nm>(1, psc.skew_most / static_cast<Nm>(span_count - psc.slot));
    pe.count_near_copper = (psc.trunk_first_terms.count(psc.nf) == 0 && psc.trunk_second_terms.count(psc.ns) == 0);
    return pe;
}

static PairResult lay_pair_via_keeper(DriverContext& ctx, const SearchSetup& s, int net1, int net2, const PairEnds& ends,
                                      std::optional<std::size_t> must_beat_vias = std::nullopt) {
    PairResult res;
    ctx.keeper_holder->lay(ctx.world, [&]() -> std::vector<std::size_t> {
        const std::size_t try_mark = ctx.world.mark();
        res = route_pair(ctx.world, s, net1, net2, ends);
        ctx.report.opened += res.opened;
        if (!res.coupled || (must_beat_vias && res.vias >= *must_beat_vias)) {
            ctx.world.rollback(try_mark);
            res.first_items.clear();
            res.second_items.clear();
            return {};
        }
        std::vector<std::size_t> laid = res.first_items;
        laid.insert(laid.end(), res.second_items.begin(), res.second_items.end());
        return laid;
    });
    return res;
}

static bool lay_tap_leg(World& world, const SearchSetup& tap_setup, int net, const std::vector<std::size_t>& src,
                        const std::vector<std::size_t>& dst, double max_len, std::vector<std::size_t>& out_items,
                        double& out_len, std::size_t& out_vias, std::size_t& opened) {
    SearchResult found = find_path(world, tap_setup, net, src, dst);
    opened += found.opened;
    if ((!found.path || found.path->length > max_len) && !tap_setup.narrowest) {
        SearchSetup narrow = tap_setup;
        narrow.narrowest = true;
        SearchResult retry = find_path(world, narrow, net, src, dst);
        opened += retry.opened;
        if (retry.path && (!found.path || retry.path->length < found.path->length)) found = std::move(retry);
    }
    if (!found.path || found.path->length > max_len) return false;
    for (const Item& item : found.path->items) {
        if (item.kind == ItemKind::via && !world.pours_admit(item)) return false;
        if (world.conflict(item)) return false;
        out_items.push_back(world.add(item));
    }
    out_len = found.path->length;
    out_vias = found.path->vias;
    return true;
}

static PairResult try_single_tap_order(DriverContext& ctx, const std::vector<PairBridge>& bridges, std::size_t couple,
                                       const SearchSetup& tap_setup, const State& one, const State& two,
                                       std::size_t tap_first_t, std::size_t tap_second_t,
                                       const std::vector<std::size_t>& goal_first, const std::vector<std::size_t>& goal_second,
                                       double max_len, bool swap) {
    PairResult res;
    const std::size_t tap_mark = ctx.world.mark();
    std::size_t v1 = 0, v2 = 0;
    const bool ok = swap
        ? (lay_tap_leg(ctx.world, tap_setup, two.job.net, end_items_of(bridges, two, tap_second_t, false, couple), goal_second, max_len, res.second_items, res.second_length, v2, res.opened) &&
           lay_tap_leg(ctx.world, tap_setup, one.job.net, end_items_of(bridges, one, tap_first_t, true, couple), goal_first, max_len, res.first_items, res.first_length, v1, res.opened))
        : (lay_tap_leg(ctx.world, tap_setup, one.job.net, end_items_of(bridges, one, tap_first_t, true, couple), goal_first, max_len, res.first_items, res.first_length, v1, res.opened) &&
           lay_tap_leg(ctx.world, tap_setup, two.job.net, end_items_of(bridges, two, tap_second_t, false, couple), goal_second, max_len, res.second_items, res.second_length, v2, res.opened));
    if (!ok) {
        ctx.world.rollback(tap_mark);
        res.first_items.clear();
        res.second_items.clear();
        return res;
    }
    res.coupled = true;
    res.loose_length = res.first_length + res.second_length;
    res.vias = std::max(v1, v2);
    return res;
}

static bool tap_span_within_reach(const PairSpan& span, const State& one, const State& two) {
    if (span.span <= constants::pair_tap_span.value) return true;
    const double d1 = length_of(one.job.terminals[span.near_first].centre, one.job.terminals[span.far_first].centre);
    const double d2 = length_of(two.job.terminals[span.near_second].centre, two.job.terminals[span.far_second].centre);
    return std::min(d1, d2) <= constants::pair_tap_span.value &&
           std::max(d1, d2) <= constants::breakout_reach.value + constants::pair_reach.value;
}

static PairResult try_pair_tap_fallback(PairSpanCtx& psc, const PairSpan& span, const State& one, const State& two) {
    const bool far_is_new = psc.trunk_first_terms.count(span.far_first) == 0 && psc.trunk_second_terms.count(span.far_second) == 0;
    const bool near_is_new = psc.trunk_first_terms.count(span.near_first) == 0 && psc.trunk_second_terms.count(span.near_second) == 0;
    if (far_is_new == near_is_new) return {};
    const std::size_t tap_first_t = far_is_new ? span.far_first : span.near_first;
    const std::size_t tap_second_t = far_is_new ? span.far_second : span.near_second;
    const std::size_t anchor_first_t = far_is_new ? span.near_first : span.far_first;
    const std::size_t anchor_second_t = far_is_new ? span.near_second : span.far_second;
    std::vector<std::size_t> goal_first = end_items_of(psc.bridges, one, anchor_first_t, true, psc.couple);
    goal_first.insert(goal_first.end(), psc.trunk_first.begin(), psc.trunk_first.end());
    std::vector<std::size_t> goal_second = end_items_of(psc.bridges, two, anchor_second_t, false, psc.couple);
    goal_second.insert(goal_second.end(), psc.trunk_second.begin(), psc.trunk_second.end());
    SearchSetup tap_setup = psc.ctx.setup.search;
    tap_setup.budget = std::min(tap_setup.budget, psc.spec_budget);
    tap_setup.margin = std::min(tap_setup.margin, static_cast<Nm>(constants::breakout_reach.value));
    tap_setup.margin_rounds = 1;
    tap_setup.lanes.erase(std::remove_if(tap_setup.lanes.begin(), tap_setup.lanes.end(),
                                         [&](const Lane& lane) { return lane.net == one.job.net || lane.net == two.job.net; }),
                          tap_setup.lanes.end());
    const double tap_leg_cap = constants::breakout_reach.value + constants::pair_reach.value;
    PairResult tap_res;
    psc.ctx.keeper_holder->lay(psc.ctx.world, [&]() -> std::vector<std::size_t> {
        tap_res = {};
        const std::size_t best_mark = psc.ctx.world.mark();
        const PairResult direct = try_single_tap_order(psc.ctx, psc.bridges, psc.couple, tap_setup, one, two, tap_first_t, tap_second_t, goal_first, goal_second, tap_leg_cap, false);
        std::vector<Item> direct_f, direct_s;
        if (direct.coupled) {
            for (const std::size_t id : direct.first_items) direct_f.push_back(psc.ctx.world.item(id));
            for (const std::size_t id : direct.second_items) direct_s.push_back(psc.ctx.world.item(id));
        }
        psc.ctx.world.rollback(best_mark);
        const PairResult swapped = try_single_tap_order(psc.ctx, psc.bridges, psc.couple, tap_setup, one, two, tap_first_t, tap_second_t, goal_first, goal_second, tap_leg_cap, true);
        std::vector<Item> swapped_f, swapped_s;
        if (swapped.coupled) {
            for (const std::size_t id : swapped.first_items) swapped_f.push_back(psc.ctx.world.item(id));
            for (const std::size_t id : swapped.second_items) swapped_s.push_back(psc.ctx.world.item(id));
        }
        psc.ctx.world.rollback(best_mark);
        psc.ctx.report.opened += direct.opened + swapped.opened;
        const bool pick_swapped = swapped.coupled && (!direct.coupled || std::abs(swapped.first_length - swapped.second_length) < std::abs(direct.first_length - direct.second_length));
        if (direct.coupled || swapped.coupled) {
            PairResult chosen = pick_swapped ? swapped : direct;
            const std::vector<Item>& f_src = pick_swapped ? swapped_f : direct_f;
            const std::vector<Item>& s_src = pick_swapped ? swapped_s : direct_s;
            chosen.first_items.clear();
            chosen.second_items.clear();
            for (const Item& item : f_src) chosen.first_items.push_back(psc.ctx.world.add(item));
            for (const Item& item : s_src) chosen.second_items.push_back(psc.ctx.world.add(item));
            tap_res = std::move(chosen);
        }
        std::vector<std::size_t> laid = tap_res.first_items;
        laid.insert(laid.end(), tap_res.second_items.begin(), tap_res.second_items.end());
        return laid;
    });
    return tap_res;
}

static std::vector<YieldStub> collect_non_pair_yields(const PairSpanCtx& psc, const std::vector<Point>& hop_vias) {
    std::optional<Box> corridor;
    for (const Point& c : hop_vias) {
        const Box b{c.x, c.y, c.x, c.y};
        corridor = corridor ? layout::united(*corridor, b) : b;
    }
    const Box direct_box{std::min(psc.near_mid.x, psc.far_mid.x), std::min(psc.near_mid.y, psc.far_mid.y),
                         std::max(psc.near_mid.x, psc.far_mid.x), std::max(psc.near_mid.y, psc.far_mid.y)};
    corridor = corridor ? layout::united(*corridor, direct_box) : direct_box;
    const Box search_box = layout::grown(*corridor, static_cast<Nm>(constants::pair_reach.value));
    std::vector<YieldStub> found;
    for (std::size_t s = 0; s < psc.ctx.states.size(); ++s) {
        if (psc.ctx.paired.count(psc.ctx.states[s].job.net) != 0) continue;
        const State& st = psc.ctx.states[s];
        for (std::size_t t = 0; t < st.job.terminals.size(); ++t) {
            if (t < st.taps.size() && !st.taps[t].empty()) continue;
            const bool plane_drop = st.job.plane && t < st.done.size() && st.done[t] != 0 &&
                                    t < st.drops.size() && !st.drops[t].empty() && (st.held.empty() || !st.held[t]);
            const bool has_stub = !plane_drop && t < st.stubs.size() && !st.stubs[t].empty() &&
                                  !(st.job.plane && t < st.done.size() && st.done[t] != 0);
            if (!plane_drop && !has_stub) continue;
            const std::vector<std::size_t>& yield_ids = plane_drop ? st.drops[t] : st.stubs[t];
            std::optional<Box> sbox;
            bool all_live = true;
            for (const std::size_t sid : yield_ids) {
                if (sid < psc.ctx.board.fixed.size() || !psc.ctx.world.present(sid)) {
                    all_live = false;
                    break;
                }
                const Box b = psc.ctx.world.item(sid).shape.bound();
                sbox = sbox ? layout::united(*sbox, b) : b;
            }
            if (!all_live || !sbox) continue;
            bool hits = layout::overlaps(*sbox, search_box);
            if (!hits && !plane_drop) {
                for (const Lane& lane : psc.ctx.setup.search.lanes)
                    if (std::find(yield_ids.begin(), yield_ids.end(), lane.stub) != yield_ids.end() && layout::overlaps(lane.box, search_box)) {
                        hits = true;
                        break;
                    }
            }
            if (!hits) continue;
            const Point sc{(sbox->x0 + sbox->x1) / 2, (sbox->y0 + sbox->y1) / 2};
            double dist = segment_distance(sc, psc.near_mid, psc.far_mid);
            if (!hop_vias.empty()) {
                dist = length_of(sc, hop_vias.front());
                for (const Point& vp : hop_vias) dist = std::min(dist, length_of(sc, vp));
            }
            found.push_back({s, t, dist, plane_drop});
        }
    }
    std::sort(found.begin(), found.end(), [](const YieldStub& a, const YieldStub& b) {
        return std::tie(a.dist, a.state_idx, a.term_idx) < std::tie(b.dist, b.state_idx, b.term_idx);
    });
    const std::size_t yield_cap = static_cast<std::size_t>(constants::pair_stub_yield_cap.value);
    if (found.size() > yield_cap) found.resize(yield_cap);
    return found;
}

static void lift_non_pair_yields(DriverContext& ctx, const std::vector<YieldStub>& cands,
                                 std::set<std::size_t>& lifted_ids, std::map<std::size_t, State>& saved_states) {
    for (const YieldStub& cand : cands) {
        saved_states.emplace(cand.state_idx, ctx.states[cand.state_idx]);
        State& st = ctx.states[cand.state_idx];
        if (cand.is_drop) {
            std::set<std::size_t> drop_set(st.drops[cand.term_idx].begin(), st.drops[cand.term_idx].end());
            std::size_t drop_vias = 0;
            for (const std::size_t sid : st.drops[cand.term_idx]) {
                lifted_ids.insert(sid);
                if (ctx.world.present(sid)) {
                    if (ctx.world.item(sid).kind == ItemKind::via) ++drop_vias;
                    ctx.world.remove(sid);
                }
            }
            st.items.erase(std::remove_if(st.items.begin(), st.items.end(), [&](std::size_t id) { return drop_set.count(id) != 0; }), st.items.end());
            st.drops[cand.term_idx].clear();
            st.done[cand.term_idx] = 0;
            if (cand.term_idx < st.leans.size()) st.leans[cand.term_idx] = 0;
            if (st.outcome.joined > 0) --st.outcome.joined;
            st.outcome.vias = st.outcome.vias >= drop_vias ? st.outcome.vias - drop_vias : 0;
        } else {
            for (const std::size_t sid : st.stubs[cand.term_idx]) {
                lifted_ids.insert(sid);
                if (ctx.world.present(sid)) ctx.world.remove(sid);
            }
            st.stubs[cand.term_idx].clear();
        }
        ctx.keeper_holder->invalidate(cand.state_idx, cand.term_idx);
    }
}

static std::vector<OwnStubLift> collect_own_stubs(const PairSpanCtx& psc, const PairSpan& span) {
    std::vector<OwnStubLift> own_lifted;
    std::set<std::pair<std::size_t, std::size_t>> seen_own;
    auto collect_own = [&](std::size_t st_idx, std::size_t term, bool is_first) {
        const std::set<std::size_t>& routed_terms = is_first ? psc.trunk_first_terms : psc.trunk_second_terms;
        if (routed_terms.count(term) != 0) return;
        const auto& groups = is_first ? psc.bridges[psc.couple].first_groups : psc.bridges[psc.couple].second_groups;
        const auto git = groups.find(term);
        const std::vector<std::size_t> members = git != groups.end() ? git->second : std::vector<std::size_t>{term};
        for (const std::size_t m : members)
            if (routed_terms.count(m) == 0 && m < psc.ctx.states[st_idx].stubs.size() &&
                !psc.ctx.states[st_idx].stubs[m].empty() && seen_own.insert({st_idx, m}).second)
                own_lifted.emplace_back(st_idx, m, psc.ctx.states[st_idx].stubs[m]);
    };
    const std::size_t one_idx = psc.ctx.couples[psc.couple].first, two_idx = psc.ctx.couples[psc.couple].second;
    collect_own(one_idx, span.near_first, true);
    collect_own(one_idx, span.far_first, true);
    collect_own(two_idx, span.near_second, false);
    collect_own(two_idx, span.far_second, false);
    return own_lifted;
}

static bool attempt_pair_yield_retry(PairSpanCtx& psc, const State& one, const State& two, PairResult& span_slot,
                                     std::size_t budget_cap, const std::vector<YieldStub>& non_pair_cands,
                                     const std::vector<OwnStubLift>& own_cands, const std::vector<TipCombo>& tip_combos,
                                     std::size_t tip_limit, bool* out_exhausted = nullptr) {
    const PairResult prev_best = span_slot;
    const std::size_t mark = psc.ctx.world.mark();
    for (const std::size_t id : prev_best.first_items)
        if (psc.ctx.world.present(id)) psc.ctx.world.remove(id);
    for (const std::size_t id : prev_best.second_items)
        if (psc.ctx.world.present(id)) psc.ctx.world.remove(id);
    std::set<std::size_t> lifted_ids;
    std::map<std::size_t, State> saved_states;
    lift_non_pair_yields(psc.ctx, non_pair_cands, lifted_ids, saved_states);
    for (const auto& [st_idx, term_idx, prev_stub] : own_cands) {
        for (const std::size_t sid : prev_stub) {
            lifted_ids.insert(sid);
            if (psc.ctx.world.present(sid)) psc.ctx.world.remove(sid);
        }
        psc.ctx.states[st_idx].stubs[term_idx].clear();
        psc.ctx.keeper_holder->invalidate(st_idx, term_idx);
    }
    SearchSetup retry_setup = psc.pair_setup;
    retry_setup.budget = std::min(retry_setup.budget, budget_cap);
    const bool strip_own = !own_cands.empty();
    retry_setup.lanes.erase(
        std::remove_if(retry_setup.lanes.begin(), retry_setup.lanes.end(), [&](const Lane& lane) {
            return (strip_own && (lane.net == one.job.net || lane.net == two.job.net)) || lifted_ids.count(lane.stub) != 0;
        }),
        retry_setup.lanes.end());
    const std::optional<std::size_t> must_beat_vias = prev_best.coupled ? std::optional<std::size_t>{prev_best.vias} : std::nullopt;
    for (std::size_t tc_idx = 0; tc_idx < tip_limit; ++tc_idx) {
        PairResult retry = lay_pair_via_keeper(psc.ctx, retry_setup, one.job.net, two.job.net,
                                               make_pair_ends(psc, one, two, tip_combos[tc_idx]), must_beat_vias);
        if (retry.coupled && (!prev_best.coupled || retry.vias < prev_best.vias)) {
            span_slot = std::move(retry);
            psc.ctx.setup.search.lanes.erase(
                std::remove_if(psc.ctx.setup.search.lanes.begin(), psc.ctx.setup.search.lanes.end(),
                               [&](const Lane& lane) { return lifted_ids.count(lane.stub) != 0; }),
                psc.ctx.setup.search.lanes.end());
            return true;
        }
        if (out_exhausted && tip_limit == 1 && !retry.coupled &&
            (retry.opened >= retry_setup.budget || retry.why.find("budget") != std::string::npos))
            *out_exhausted = true;
    }
    psc.ctx.world.rollback(mark);
    for (const auto& [st_idx, prev_st] : saved_states) psc.ctx.states[st_idx] = prev_st;
    for (const YieldStub& cand : non_pair_cands) psc.ctx.keeper_holder->invalidate(cand.state_idx, cand.term_idx);
    for (const auto& [st_idx, term_idx, prev_stub] : own_cands) {
        psc.ctx.states[st_idx].stubs[term_idx] = prev_stub;
        psc.ctx.keeper_holder->invalidate(st_idx, term_idx);
    }
    return false;
}

static bool span_has_shared_signal_layer(const DriverContext& ctx, const State& one, const State& two, const PairSpan& span) {
    const Item& n1 = ctx.world.item(one.job.terminals[span.near_first].items.front());
    const Item& n2 = ctx.world.item(two.job.terminals[span.near_second].items.front());
    const Item& f1 = ctx.world.item(one.job.terminals[span.far_first].items.front());
    const Item& f2 = ctx.world.item(two.job.terminals[span.far_second].items.front());
    for (std::size_t on = std::max({n1.first, n2.first, f1.first, f2.first});
         on <= std::min({n1.last, n2.last, f1.last, f2.last}); ++on) {
        if (ctx.board.rules.layers[on].kind == LayerKind::signal && ctx.board.routable(one.job.net, on)) return true;
    }
    return false;
}

static void run_pair_yield_retries(PairSpanCtx& slot_ctx, const PairSpan& span, const State& one, const State& two,
                                   const std::vector<TipCombo>& tip_combos, PairResult& span_slot, bool first_round) {
    const PairResult& orig = span_slot;
    const bool shared_layer = span_has_shared_signal_layer(slot_ctx.ctx, one, two, span);
    bool non_pair_yield_exhausted = false, own_yield_exhausted = false;
    const bool avoid_vias = orig.coupled && orig.vias >= 2;
    if ((first_round && shared_layer && avoid_vias) || !orig.coupled) {
        std::vector<Point> hop_vias;
        if (avoid_vias) {
            for (const std::vector<std::size_t>* group : {&orig.first_items, &orig.second_items})
                for (const std::size_t id : *group)
                    if (slot_ctx.ctx.world.present(id) && slot_ctx.ctx.world.item(id).kind == ItemKind::via)
                        hop_vias.push_back(slot_ctx.ctx.world.item(id).shape.core[0]);
        }
        const std::vector<YieldStub> candidates = collect_non_pair_yields(slot_ctx, hop_vias);
        if (!candidates.empty())
            attempt_pair_yield_retry(slot_ctx, one, two, span_slot, avoid_vias ? slot_ctx.spec_budget : slot_ctx.spec_budget * 2,
                                     candidates, {}, tip_combos, 1, &non_pair_yield_exhausted);
    }
    if (!orig.coupled && (!span_slot.coupled || (shared_layer && span_slot.vias >= 2))) {
        const std::vector<OwnStubLift> own_lifted = collect_own_stubs(slot_ctx, span);
        if (!own_lifted.empty())
            attempt_pair_yield_retry(slot_ctx, one, two, span_slot, span_slot.coupled ? slot_ctx.spec_budget : slot_ctx.spec_budget * 2,
                                     {}, own_lifted, tip_combos, 1, &own_yield_exhausted);
    }
    if ((!span_slot.coupled || (first_round && shared_layer && span_slot.vias >= 2)) &&
        !(non_pair_yield_exhausted && own_yield_exhausted)) {
        const std::vector<YieldStub> comb_non_pair = collect_non_pair_yields(slot_ctx, {});
        const std::vector<OwnStubLift> comb_own = collect_own_stubs(slot_ctx, span);
        const bool worth_combined = (!comb_non_pair.empty() && !comb_own.empty()) ||
                                    (!span_slot.coupled && tip_combos.size() > 1 && (!comb_non_pair.empty() || !comb_own.empty()));
        if (worth_combined) {
            const std::size_t comb_tip_limit = span_slot.coupled
                                                   ? std::size_t{1}
                                                   : std::min(tip_combos.size(), static_cast<std::size_t>(constants::pair_comb_tip_cap.value));
            attempt_pair_yield_retry(slot_ctx, one, two, span_slot, slot_ctx.spec_budget, comb_non_pair, comb_own, tip_combos, comb_tip_limit);
        }
    }
}

static void route_pair_span(PairSpanCtx& psc, const State& one, const State& two, CoupleMade& entry,
                            bool first_round, bool span_solo_failed) {
    const std::vector<PairSpan>& spans = psc.all_spans[psc.couple];
    const PairSpan& span = spans[psc.slot];
    const bool flip_span = psc.slot > 0 && psc.trunk_first_terms.count(span.far_first) != 0 && psc.trunk_first_terms.count(span.near_first) == 0;
    psc.nf = flip_span ? span.far_first : span.near_first;
    psc.ns = flip_span ? span.far_second : span.near_second;
    psc.ff = flip_span ? span.near_first : span.far_first;
    psc.fs = flip_span ? span.near_second : span.far_second;
    const std::optional<Point> nf_tip = exit_tip_of(psc.bridges, true, psc.couple, psc.nf);
    const std::optional<Point> ns_tip = exit_tip_of(psc.bridges, false, psc.couple, psc.ns);
    const std::optional<Point> ff_tip = exit_tip_of(psc.bridges, true, psc.couple, psc.ff);
    const std::optional<Point> fs_tip = exit_tip_of(psc.bridges, false, psc.couple, psc.fs);
    const Point nf_pt = nf_tip ? *nf_tip : one.job.terminals[psc.nf].centre;
    const Point ns_pt = ns_tip ? *ns_tip : two.job.terminals[psc.ns].centre;
    const Point ff_pt = ff_tip ? *ff_tip : one.job.terminals[psc.ff].centre;
    const Point fs_pt = fs_tip ? *fs_tip : two.job.terminals[psc.fs].centre;
    psc.near_mid = {(nf_pt.x + ns_pt.x) / 2, (nf_pt.y + ns_pt.y) / 2};
    psc.far_mid = {(ff_pt.x + fs_pt.x) / 2, (ff_pt.y + fs_pt.y) / 2};
    const std::vector<TipCombo> tip_combos = build_tip_combos(psc.bridges[psc.couple], psc.nf, psc.ns, psc.ff, psc.fs, nf_tip, ns_tip, ff_tip, fs_tip);
    SearchSetup slot_setup = psc.pair_setup;
    if (span_solo_failed) slot_setup.budget = std::min(slot_setup.budget, psc.spec_budget);
    PairSpanCtx slot_ctx = psc;
    slot_ctx.pair_setup = slot_setup;
    entry.spans[psc.slot] = lay_pair_via_keeper(psc.ctx, slot_setup, one.job.net, two.job.net, make_pair_ends(slot_ctx, one, two, tip_combos.front()));
    if (!entry.spans[psc.slot].coupled && spans.size() > 1 && entry.coupled_spans > 0 && tap_span_within_reach(span, one, two)) {
        PairResult tap_res = try_pair_tap_fallback(slot_ctx, span, one, two);
        if (tap_res.coupled) entry.spans[psc.slot] = std::move(tap_res);
    }
    if (!entry.spans[psc.slot].coupled && !span_solo_failed && tip_combos.size() > 1) {
        SearchSetup alt_setup = slot_setup;
        alt_setup.budget = std::min(alt_setup.budget, psc.spec_budget);
        for (std::size_t tc_idx = 1; tc_idx < tip_combos.size() && !entry.spans[psc.slot].coupled; ++tc_idx) {
            PairResult alt_res = lay_pair_via_keeper(psc.ctx, alt_setup, one.job.net, two.job.net, make_pair_ends(slot_ctx, one, two, tip_combos[tc_idx]));
            if (alt_res.coupled) entry.spans[psc.slot] = std::move(alt_res);
        }
    }
    if (!span_solo_failed) run_pair_yield_retries(slot_ctx, span, one, two, tip_combos, entry.spans[psc.slot], first_round);
    if (entry.spans[psc.slot].coupled) {
        ++entry.coupled_spans;
        psc.cum_skew += entry.spans[psc.slot].first_length - entry.spans[psc.slot].second_length;
        psc.trunk_first.insert(psc.trunk_first.end(), entry.spans[psc.slot].first_items.begin(), entry.spans[psc.slot].first_items.end());
        psc.trunk_second.insert(psc.trunk_second.end(), entry.spans[psc.slot].second_items.begin(), entry.spans[psc.slot].second_items.end());
        psc.trunk_first_terms.insert(span.near_first);
        psc.trunk_first_terms.insert(span.far_first);
        psc.trunk_second_terms.insert(span.near_second);
        psc.trunk_second_terms.insert(span.far_second);
    }
}

CoupleMade lay_single_couple_spans(DriverContext& ctx, const std::vector<PairBridge>& bridges,
                                   const std::vector<std::vector<PairSpan>>& couple_spans,
                                   const std::optional<GlobalPlan>& pair_global, std::size_t spec_budget,
                                   std::size_t couple, std::size_t order_index, bool first_round,
                                   std::vector<char>& solo_failed,
                                   std::set<std::pair<std::size_t, std::size_t>>& solo_span_failed) {
    const auto pair_started = std::chrono::steady_clock::now();
    const State& one = ctx.states[ctx.couples[couple].first];
    const State& two = ctx.states[ctx.couples[couple].second];
    const std::vector<PairSpan>& spans = couple_spans[couple];
    CoupleMade entry;
    entry.spans.resize(spans.size());
    SearchSetup pair_setup = ctx.setup.search;
    if (pair_global) pair_setup.guide = &pair_global->guide;
    PairSpanCtx psc{ctx, bridges, couple_spans, couple, 0, 0, 0, 0, 0, {}, {}, pair_setup, spec_budget, 0.0, ctx.board.skew_of(one.job.net, two.job.net), {}, {}, {}, {}};
    for (std::size_t slot = 0; slot < spans.size(); ++slot) {
        psc.slot = slot;
        const bool span_solo_failed = solo_failed[couple] != 0 || solo_span_failed.count({couple, slot}) != 0;
        route_pair_span(psc, one, two, entry, first_round, span_solo_failed);
    }
    if (spans.size() > 1 && entry.coupled_spans > 0 && entry.coupled_spans < spans.size()) {
        for (std::size_t slot = 0; slot < spans.size(); ++slot) {
            if (entry.spans[slot].coupled || !tap_span_within_reach(spans[slot], one, two)) continue;
            PairResult tap_res = try_pair_tap_fallback(psc, spans[slot], one, two);
            if (!tap_res.coupled) continue;
            entry.spans[slot] = std::move(tap_res);
            ++entry.coupled_spans;
            psc.cum_skew += entry.spans[slot].first_length - entry.spans[slot].second_length;
            psc.trunk_first.insert(psc.trunk_first.end(), entry.spans[slot].first_items.begin(), entry.spans[slot].first_items.end());
            psc.trunk_second.insert(psc.trunk_second.end(), entry.spans[slot].second_items.begin(), entry.spans[slot].second_items.end());
            psc.trunk_first_terms.insert(spans[slot].near_first);
            psc.trunk_first_terms.insert(spans[slot].far_first);
            psc.trunk_second_terms.insert(spans[slot].near_second);
            psc.trunk_second_terms.insert(spans[slot].far_second);
        }
    }
    entry.all_coupled = !spans.empty() && entry.coupled_spans == spans.size();
    if (order_index == 0) {
        if (!spans.empty() && entry.coupled_spans == 0) solo_failed[couple] = 1;
        for (std::size_t slot = 0; slot < spans.size(); ++slot)
            if (!entry.spans[slot].coupled) solo_span_failed.insert({couple, slot});
    }
    const double pair_dt = std::chrono::duration<double>(std::chrono::steady_clock::now() - pair_started).count();
    if (ctx.setup.progress && pair_dt >= 2.0) {
        std::ostringstream line;
        line << std::fixed << std::setprecision(1) << "pair[" << order_index << "] "
             << net_name(ctx, ctx.couples[couple].first) << " coupled=" << entry.coupled_spans
             << "/" << spans.size() << " (" << pair_dt << "s, opened=" << ctx.report.opened << ")";
        tell(ctx, line.str());
    }
    return entry;
}

}
