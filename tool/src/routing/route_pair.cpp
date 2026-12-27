#include "route_pair_internal.hpp"

namespace schgen::route {
using namespace pair_detail;
namespace {

struct PairRetryState {
    SearchSetup spine_setup;
    PairGate near_gate;
    PairGate far_gate;
    std::vector<Point> hard_spurned;
    std::vector<Point> soft_spurned;
    std::vector<Point> detour_spurned;
    bool saw_detour_exceeded = false;
    bool unguided_after_exhaust = false;
    bool high_greed_retried = false;
    bool allow_asym_vias = false;
    bool saw_asym_rejected = false;
    std::string last_why;
    std::size_t total_opened = 0;
};

void prepare_spine_attempt(const SearchSetup& setup, std::size_t max_tries, std::size_t endpoint_try,
                           bool extra_detour_try, PairRetryState& rs) {
    const bool final_try = !extra_detour_try && (endpoint_try + 1 >= max_tries);
    rs.spine_setup.spurned = rs.hard_spurned;
    if (!extra_detour_try) {
        if (!final_try) rs.spine_setup.spurned.insert(rs.spine_setup.spurned.end(), rs.soft_spurned.begin(), rs.soft_spurned.end());
        rs.spine_setup.spurned.insert(rs.spine_setup.spurned.end(), rs.detour_spurned.begin(), rs.detour_spurned.end());
    } else {
        rs.spine_setup.guide = nullptr;
    }
    const std::size_t default_budget = static_cast<std::size_t>(constants::search_budget.value);
    if (rs.spine_setup.guide != nullptr)
        rs.spine_setup.budget = std::min(setup.budget, static_cast<std::size_t>(guided_spine_budget_cap.value));
    else if (rs.unguided_after_exhaust) {
        const std::size_t unguided_cap = static_cast<std::size_t>(unguided_spine_budget_cap.value);
        rs.spine_setup.budget = setup.budget >= default_budget ? unguided_cap : std::min(setup.budget, unguided_cap);
    } else
        rs.spine_setup.budget = setup.budget;
}

bool handle_empty_spine(const SearchResult& spine, bool extra_detour_try, bool& relaxed_only, bool& jump_extra_detour,
                        PairRetryState& rs, PairResult& result) {
    relaxed_only = false;
    jump_extra_detour = false;
    if (rs.spine_setup.guide != nullptr && spine.exhausted && !extra_detour_try) {
        rs.spine_setup.guide = nullptr;
        rs.unguided_after_exhaust = true;
        rs.spine_setup.greed = std::max(rs.spine_setup.greed, unguided_spine_greed.value);
        relaxed_only = true;
        return true;
    }
    if (spine.exhausted && !rs.high_greed_retried && rs.spine_setup.greed < unguided_spine_greed.value && !extra_detour_try) {
        rs.high_greed_retried = true;
        rs.unguided_after_exhaust = true;
        rs.spine_setup.greed = unguided_spine_greed.value;
        relaxed_only = true;
        return true;
    }
    if ((rs.near_gate.held || rs.far_gate.held) && !extra_detour_try) {
        if (!spine.exhausted && rs.near_gate.held && spine.note.find("first") != std::string::npos) rs.near_gate.held = false;
        else if (!spine.exhausted && rs.far_gate.held && spine.note.find("far") != std::string::npos) rs.far_gate.held = false;
        else {
            rs.near_gate.held = false;
            rs.far_gate.held = false;
        }
        relaxed_only = true;
        return true;
    }
    if (!rs.soft_spurned.empty() && !extra_detour_try) {
        rs.soft_spurned.clear();
        return true;
    }
    if (rs.saw_detour_exceeded && !extra_detour_try) {
        jump_extra_detour = true;
        return true;
    }
    result.why = rs.last_why.empty()
                     ? (spine.exhausted ? "search budget spent on the coupled run" : "no room for the coupled run" + (spine.note.empty() ? std::string() : " (" + spine.note + ")"))
                     : rs.last_why;
    return false;
}

void finalize_pair_result(World& world, const NetClass& entry, const PairEnds& ends, const std::vector<PairLeg>& legs,
                          double spine_length, Nm skew_most, double near_stub_diff,
                          const std::vector<double>& joined, PairResult& result) {
    const auto copper_length = [&](const std::vector<std::size_t>& laid, const std::vector<std::size_t>& near_end, const std::vector<std::size_t>& far_end) {
        double total = group_copper_length(world, laid) + group_copper_length(world, far_end);
        if (ends.count_near_copper) total += group_copper_length(world, near_end);
        return total;
    };
    double min_hop = 0;
    if (legs.size() > 2) {
        for (std::size_t index = 1; index + 1 < legs.size(); ++index) {
            double leg_len = 0;
            const std::vector<Point>& pts = legs[index].points;
            for (std::size_t p = 0; p + 1 < pts.size(); ++p) leg_len += length_of(pts[p], pts[p + 1]);
            if (index == 1 || leg_len < min_hop) min_hop = leg_len;
        }
    }
    result.first_length = copper_length(result.first_items, ends.near_first, ends.far_first);
    result.second_length = copper_length(result.second_items, ends.near_second, ends.far_second);
    result.min_hop_length = min_hop;
    result.coupled = true;
    result.coupled_length = spine_length;
    result.skew_before = std::abs(ends.prior_skew + result.first_length - result.second_length);
    const double near_skew = ends.prior_skew + near_stub_diff + (joined[0] - joined[1]);
    even_out(world, entry, skew_most, result, joined[0] - joined[1] <= joined[joined.size() - 2] - joined.back(), ends.prior_skew, near_skew);
}

enum class AttemptStatus { done, retry, failed };

AttemptStatus attempt_breakouts(World& world, const SearchSetup& setup, int first, int second,
                                const NetClass& entry, const PairEnds& ends, const std::vector<PairLeg>& legs,
                                const SpineEnds& se, double spine_length, std::size_t mark,
                                double breakout_cap, double max_detour_cap, bool extra_detour_try,
                                PairRetryState& rs, PairResult& result) {
    result.first_trunk = result.first_items;
    result.second_trunk = result.second_items;
    SearchSetup own = setup;
    own.guide = nullptr;
    own.need_blockers = false;
    own.lanes.erase(std::remove_if(own.lanes.begin(), own.lanes.end(), [&](const Lane& lane) { return lane.net == first || lane.net == second; }), own.lanes.end());
    BreakoutState bstate;
    bstate.total_opened = rs.total_opened;
    const Nm skew_most = ends.skew_limit ? *ends.skew_limit : world.board().skew_of(first, second);
    const double end_skew_tol = (skew_most > 0 ? std::min(static_cast<double>(skew_most), constants::pair_target_skew.value) : constants::pair_target_skew.value) / 2.0;
    const double near_stub_diff = ends.count_near_copper ? (group_copper_length(world, ends.near_first) - group_copper_length(world, ends.near_second)) : 0.0;
    const bool allow_asym_vias = rs.allow_asym_vias;
    bool end_tight = false, end_headroom = false;
    const auto fail_end = [&](Point spurn_pt) {
        rs.total_opened = bstate.total_opened;
        world.rollback(mark);
        if (bstate.stuck.find("asymmetric breakout vias") != std::string::npos)
            rs.saw_asym_rejected = true;
        rs.last_why = "no way from " + bstate.stuck + ", its end of the coupled run";
        if (end_tight) rs.soft_spurned.push_back(spurn_pt);
        else if (end_headroom && !extra_detour_try) {
            rs.saw_detour_exceeded = true;
            rs.detour_spurned.push_back(spurn_pt);
        } else rs.hard_spurned.push_back(spurn_pt);
        return AttemptStatus::retry;
    };
    if (!join_pair_end(world, own, first, second, ends.near_first, se.first_start, se.first_start_next,
                       ends.near_second, se.second_start, se.second_start_next, legs.front().layer, true,
                       skew_most, ends.prior_skew, near_stub_diff, end_skew_tol, breakout_cap, max_detour_cap,
                       allow_asym_vias, result, bstate, end_tight, end_headroom))
        return fail_end(legs.front().points.front());
    if (!join_pair_end(world, own, first, second, ends.far_first, se.first_end, se.first_end_prev,
                       ends.far_second, se.second_end, se.second_end_prev, legs.back().layer, false,
                       skew_most, ends.prior_skew, near_stub_diff, end_skew_tol, breakout_cap, max_detour_cap,
                       allow_asym_vias, result, bstate, end_tight, end_headroom))
        return fail_end(legs.back().points.back());
    rs.total_opened = bstate.total_opened;
    finalize_pair_result(world, entry, ends, legs, spine_length, skew_most, near_stub_diff, bstate.joined, result);
    return AttemptStatus::done;
}

AttemptStatus try_route_pair_attempt(World& world, const SearchSetup& setup, int first, int second,
                                     const NetClass& entry, const PairEnds& ends, const PairShape& shape,
                                     const std::vector<std::size_t>& near_layers, const std::vector<std::size_t>& far_layers,
                                     const PairTips& tips, Nm reach, std::size_t max_tries, std::size_t endpoint_try,
                                     bool extra_detour_try, bool& relaxed_only, bool& jump_extra_detour,
                                     PairRetryState& rs, PairResult& result) {
    relaxed_only = false;
    jump_extra_detour = false;
    const bool final_try = !extra_detour_try && (endpoint_try + 1 >= max_tries);
    const double max_detour_cap = 2.0 * constants::breakout_reach.value * pair_breakout_detour_headroom.value;
    const double breakout_cap = extra_detour_try ? max_detour_cap : (final_try ? 2.0 * constants::breakout_reach.value : constants::breakout_reach.value);
    prepare_spine_attempt(setup, max_tries, endpoint_try, extra_detour_try, rs);
    result = {};
    const SearchResult spine = find_spine(world, rs.spine_setup, first, shape, near_layers, far_layers, tips, rs.near_gate, rs.far_gate, reach);
    rs.total_opened += spine.opened;
    result.opened = rs.total_opened;
    if (!spine.path || spine.path->items.empty())
        return handle_empty_spine(spine, extra_detour_try, relaxed_only, jump_extra_detour, rs, result) ? AttemptStatus::retry : AttemptStatus::failed;
    std::vector<PairLeg> legs;
    if (!extract_pair_legs(*spine.path, true, legs)) {
        result.why = "a stretch of the coupled run between two layer changes is too short to lay";
        return AttemptStatus::failed;
    }
    const std::vector<double> signs = compute_pair_leg_signs(legs, tips, true);
    const std::vector<Point>& opening = legs.front().points;
    const std::vector<Point>& closing = legs.back().points;
    const double start_side = side_of(unit(opening[0], opening[1]), tips.near_first, tips.near_second);
    const double end_side = side_of(unit(closing[closing.size() - 2], closing.back()), tips.far_first, tips.far_second);
    if (start_side == 0 || end_side == 0 || (signs.back() > 0) != (end_side > 0)) {
        rs.last_why = "the pair would have to cross itself to reach its far pads";
        rs.hard_spurned.push_back(closing.back());
        return AttemptStatus::retry;
    }
    const std::size_t mark = world.mark();
    SpineEnds se;
    std::optional<Point> failed_hub;
    std::string spine_why;
    if (!lay_pair_spine(world, rs.spine_setup, first, second, entry, shape, ends, legs, signs, result, se, failed_hub, spine_why)) {
        world.rollback(mark);
        rs.last_why = spine_why;
        if ((!final_try && !extra_detour_try) || (rs.saw_detour_exceeded && !extra_detour_try)) {
            rs.hard_spurned.push_back(failed_hub ? *failed_hub : (legs.size() > 1 ? legs.front().points.back() : opening.front()));
            return AttemptStatus::retry;
        }
        result = {};
        result.opened = rs.total_opened;
        result.why = spine_why;
        return AttemptStatus::failed;
    }
    return attempt_breakouts(world, setup, first, second, entry, ends, legs, se, spine.path->length, mark,
                             breakout_cap, max_detour_cap, extra_detour_try, rs, result);
}

PairResult route_pair_on_layers(World& world, const SearchSetup& setup, int first, int second, const NetClass& entry,
                                const PairEnds& ends, const PairShape& shape, const PairTips& tips,
                                const std::vector<std::size_t>& near_layers, const std::vector<std::size_t>& far_layers,
                                const PairGate& near_gate, const PairGate& far_gate, Nm reach,
                                bool allow_asym_vias, bool& saw_asym_rejected) {
    PairResult result;
    PairRetryState rs{setup, near_gate, far_gate, setup.spurned, {}, {}, false, false, false, allow_asym_vias, false, {}, 0};
    const std::size_t max_tries = static_cast<std::size_t>(constants::spine_retries.value);
    const std::size_t max_relax = max_tries + max_tries;
    std::size_t endpoint_try = 0;
    std::size_t relax_try = 0;
    while (endpoint_try < max_tries + (rs.saw_detour_exceeded ? std::size_t{1} : std::size_t{0})) {
        const bool extra_detour_try = endpoint_try >= max_tries;
        bool relaxed_only = false;
        bool jump_extra_detour = false;
        const AttemptStatus status = try_route_pair_attempt(world, setup, first, second, entry, ends, shape, near_layers, far_layers, tips,
                                                            reach, max_tries, endpoint_try, extra_detour_try, relaxed_only, jump_extra_detour, rs, result);
        if (status == AttemptStatus::done || status == AttemptStatus::failed) {
            saw_asym_rejected = rs.saw_asym_rejected;
            return result;
        }
        if (jump_extra_detour) {
            endpoint_try = max_tries;
        } else if (relaxed_only && relax_try < max_relax) {
            ++relax_try;
        } else {
            ++endpoint_try;
        }
    }
    saw_asym_rejected = rs.saw_asym_rejected;
    result = {};
    result.opened = rs.total_opened;
    result.why = rs.last_why;
    return result;
}

PairResult route_pair_layered(World& world, const SearchSetup& setup, int first, int second, const NetClass& entry,
                              const PairEnds& ends, const PairShape& shape, const PairTips& tips,
                              const std::vector<std::size_t>& near_layers, const std::vector<std::size_t>& far_layers,
                              const PairGate& near_gate, const PairGate& far_gate, Nm reach) {
    bool primary_asym = false;
    PairResult result = route_pair_on_layers(world, setup, first, second, entry, ends, shape, tips, near_layers, far_layers, near_gate, far_gate, reach, false, primary_asym);
    if (result.coupled || setup.surface) return result;
    const Board& board = world.board();
    std::vector<std::size_t> all_sig;
    for (std::size_t layer = 0; layer < board.rules.layers.size(); ++layer) {
        if (board.rules.layers[layer].kind == LayerKind::signal && board.routable(first, layer) && board.routable(second, layer))
            all_sig.push_back(layer);
    }
    const bool expands_ends = all_sig.size() > near_layers.size() || all_sig.size() > far_layers.size();
    SearchSetup inner_setup = setup;
    inner_setup.guide = nullptr;
    inner_setup.greed = std::max(inner_setup.greed, unguided_spine_greed.value);
    std::size_t total_opened = result.opened;
    std::string last_why = result.why;
    bool inner_asym = false;
    if (expands_ends) {
        PairResult inner_res = route_pair_on_layers(world, inner_setup, first, second, entry, ends, shape, tips, all_sig, all_sig, PairGate{}, PairGate{}, reach, false, inner_asym);
        total_opened += inner_res.opened;
        if (inner_res.coupled) {
            inner_res.opened = total_opened;
            return inner_res;
        }
        if (!inner_res.why.empty()) last_why = inner_res.why;
    }
    if (primary_asym) {
        bool ignored = false;
        PairResult asym_res = route_pair_on_layers(world, setup, first, second, entry, ends, shape, tips, near_layers, far_layers, near_gate, far_gate, reach, true, ignored);
        total_opened += asym_res.opened;
        if (asym_res.coupled) {
            asym_res.opened = total_opened;
            return asym_res;
        }
        if (!asym_res.why.empty()) last_why = asym_res.why;
    }
    if (expands_ends && inner_asym) {
        bool ignored = false;
        PairResult asym_inner = route_pair_on_layers(world, inner_setup, first, second, entry, ends, shape, tips, all_sig, all_sig, PairGate{}, PairGate{}, reach, true, ignored);
        total_opened += asym_inner.opened;
        if (asym_inner.coupled) {
            asym_inner.opened = total_opened;
            return asym_inner;
        }
        if (!asym_inner.why.empty()) last_why = asym_inner.why;
    }
    result = {};
    result.opened = total_opened;
    result.why = last_why;
    return result;
}

}

PairResult route_pair(World& world, const SearchSetup& setup, int first, int second, const PairEnds& ends) {
    PairResult result;
    const Board& board = world.board();
    const NetClass& entry = board.rules.classes[board.nets[static_cast<std::size_t>(first)].net_class];
    if (entry.pair_width <= 0 || entry.pair_gap <= 0) {
        result.why = "its class states no pair width and gap";
        return result;
    }
    const std::vector<std::size_t> near_layers = reached_layers(board, first, second, false, world.item(ends.near_first.front()), world.item(ends.near_second.front()));
    const std::vector<std::size_t> far_layers = reached_layers(board, first, second, false, world.item(ends.far_first.front()), world.item(ends.far_second.front()));
    if (near_layers.empty() || far_layers.empty()) {
        result.why = "the two pads at one end share no signal layer";
        return result;
    }
    const PairTips tips{
        ends.near_first_tip ? *ends.near_first_tip : tip_of(world, ends.near_first),
        ends.near_second_tip ? *ends.near_second_tip : tip_of(world, ends.near_second),
        ends.far_first_tip ? *ends.far_first_tip : tip_of(world, ends.far_first),
        ends.far_second_tip ? *ends.far_second_tip : tip_of(world, ends.far_second)};
    const auto mid_of = [&](const std::vector<std::size_t>& a, const std::vector<std::size_t>& b) {
        const Point pa = centre_of(world.item(a.front())), pb = centre_of(world.item(b.front()));
        return Point{(pa.x + pb.x) / 2, (pa.y + pb.y) / 2};
    };
    const Point near_mid = mid_of(ends.near_first, ends.near_second), far_mid = mid_of(ends.far_first, ends.far_second);
    const PairShape shape = build_pair_shape(board, second, entry);
    const Nm reach = static_cast<Nm>(constants::pair_reach.value);
    const PairGate near_gate = compute_pair_gate(world, setup, first, second, ends.near_first, ends.near_second, far_mid);
    const PairGate far_gate = compute_pair_gate(world, setup, first, second, ends.far_first, ends.far_second, near_mid);
    return route_pair_layered(world, setup, first, second, entry, ends, shape, tips, near_layers, far_layers, near_gate, far_gate, reach);
}

PairResult route_sense_pair(World& world, const SearchSetup& setup, int first, int second, const KelvinEnds& ends) {
    PairResult result;
    if (ends.near_first.empty() || ends.near_second.empty() || ends.far_first.empty() || ends.far_second.empty()) {
        result.why = "missing Kelvin sense pair endpoint pads";
        return result;
    }
    const Board& board = world.board();
    const std::size_t nc1_idx = board.nets[static_cast<std::size_t>(first)].net_class;
    const std::size_t nc2_idx = board.nets[static_cast<std::size_t>(second)].net_class;
    const NetClass& nc1 = board.rules.classes[nc1_idx];
    const NetClass& nc2 = board.rules.classes[nc2_idx];
    const Nm track_w = std::min({nc1.track, nc2.track, board.rules.classes.front().track});
    const Nm gap = std::max({nc1.clearance, nc2.clearance, board.rules.clearance(nc1_idx, nc2_idx)});
    if (track_w <= 0) {
        result.why = "invalid Kelvin sense track width";
        return result;
    }
    const Nm track_r = (track_w + 1) / 2;
    const ViaKind& d1 = board.rules.vias[nc1.via];
    const ViaKind& d2 = board.rules.vias[nc2.via];
    const Nm via_pad = std::max(d1.pad, d2.pad), via_drill = std::max(d1.drill, d2.drill);
    const Nm apart_by = std::max({via_pad + gap, via_drill + board.rules.hole_spacing, (via_drill + via_pad) / 2 + board.rules.hole_clearance}) +
                        static_cast<Nm>(constants::pair_via_margin.value);
    PairShape shape;
    shape.partner = second;
    shape.half = track_w + gap / 2;
    shape.track_half = track_w / 2;
    shape.offset = (track_w + gap) / 2;
    shape.via_half = (apart_by + via_pad) / 2;
    shape.via_drill = via_drill + apart_by;
    shape.via_apart = apart_by;
    shape.via_run = via_pad + gap;
    const std::vector<std::size_t> near_layers = reached_layers(board, first, second, true, world.item(ends.near_first.front()), world.item(ends.near_second.front()));
    const std::vector<std::size_t> far_layers = reached_layers(board, first, second, true, world.item(ends.far_first.front()), world.item(ends.far_second.front()));
    std::vector<std::size_t> shared_outer;
    const std::size_t last_layer = board.rules.layers.empty() ? 0 : board.rules.layers.size() - 1;
    for (const std::size_t on : near_layers)
        if ((on == 0 || on == last_layer) && std::find(far_layers.begin(), far_layers.end(), on) != far_layers.end())
            shared_outer.push_back(on);
    const PairTips tips{tip_of(world, ends.near_first), tip_of(world, ends.near_second), tip_of(world, ends.far_first), tip_of(world, ends.far_second)};
    const Point near_mid{(tips.near_first.x + tips.near_second.x) / 2, (tips.near_first.y + tips.near_second.y) / 2};
    const Point far_mid{(tips.far_first.x + tips.far_second.x) / 2, (tips.far_first.y + tips.far_second.y) / 2};
    const Nm reach = std::min(static_cast<Nm>(constants::pair_reach.value),
                              std::max(static_cast<Nm>(constants::kelvin_min_reach.value), static_cast<Nm>(std::llround(length_of(near_mid, far_mid) / 2.0))));
    std::size_t total_opened = 0;
    std::string last_why;
    if (!shared_outer.empty() && run_kelvin_tier1(world, setup, first, second, ends, shape, tips, track_w, track_r, gap, apart_by, reach, true, shared_outer, shared_outer, result, total_opened, last_why))
        return result;
    if (run_kelvin_tier1(world, setup, first, second, ends, shape, tips, track_w, track_r, gap, apart_by, reach, false, near_layers, far_layers, result, total_opened, last_why))
        return result;
    run_kelvin_tier2(world, setup, first, second, ends, tips, track_w, track_r, gap, shared_outer, result, total_opened, last_why);
    return result;
}

}
