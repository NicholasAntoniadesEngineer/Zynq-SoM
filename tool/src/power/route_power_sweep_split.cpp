#include "route_power_sweep_internal.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace schgen::route::power_sweep_detail {
namespace {

std::size_t primary_share_of(const std::vector<std::size_t>& layers, int net,
                             const std::map<int, std::vector<std::size_t>>& mapping,
                             const std::map<std::pair<int, std::size_t>, double>& share_table) {
    const std::vector<std::size_t>& list = mapping.at(net);
    std::size_t best_share = list.front();
    double best_ratio = 0.0;
    bool has_best = false;
    for (const std::size_t share : list) {
        const auto found = share_table.find({net, layers[share]});
        const double ratio = found != share_table.end() ? found->second : 1.0 / static_cast<double>(list.size());
        if (!has_best || ratio > best_ratio) {
            best_ratio = ratio;
            best_share = share;
            has_best = true;
        }
    }
    return best_share;
}

void replan_shares(const LayContext& ctx, std::vector<PowerPlan>& target_plans, const std::vector<std::size_t>& affected,
                   const std::map<int, std::vector<std::size_t>>& mapping,
                   const std::map<std::pair<int, std::size_t>, double>& share_table, int focus_net, bool with_relief) {
    std::vector<std::size_t> ordered = affected;
    std::stable_sort(ordered.begin(), ordered.end(), [&](std::size_t a, std::size_t b) {
        const auto fa = share_table.find({focus_net, ctx.layers[a]});
        const auto fb = share_table.find({focus_net, ctx.layers[b]});
        const double ra = fa != share_table.end() ? fa->second : 0.0;
        const double rb = fb != share_table.end() ? fb->second : 0.0;
        return ra > rb;
    });
    for (const std::size_t share : ordered)
        target_plans[share] = planned_multi(ctx, mapping, share, target_plans, with_relief, share_table);
}

void rebalance_split_shares(const LayContext& ctx, int tight, const std::map<int, std::vector<std::size_t>>& trial_assigned,
                            const std::map<int, std::vector<std::size_t>>& trial_splits, std::vector<PowerPlan>& trial,
                            std::map<std::pair<int, std::size_t>, double>& trial_shares, SplitStitch& stitch) {
    const std::size_t rebalance_limit = static_cast<std::size_t>(constants::split_rounds.value);
    for (std::size_t round = 0; round < rebalance_limit; ++round) {
        Nm tight_gap = 0;
        for (const PowerPlan& plan : trial)
            for (const RailReport& report : plan.rails)
                if (report.net == tight) tight_gap += std::max<Nm>(0, report.needed - report.corridor);
        if (tight_gap == 0) break;
        std::vector<std::size_t> capped, roomy;
        for (const std::size_t share : trial_assigned.at(tight)) {
            const double target_share = trial_shares.at({tight, ctx.layers[share]});
            const auto got = stitch.achieved_ratios.find({tight, ctx.layers[share]});
            const double achieved = got != stitch.achieved_ratios.end() ? got->second : 0.0;
            if (achieved < target_share) capped.push_back(share);
            else roomy.push_back(share);
        }
        if (capped.empty() || roomy.empty()) break;
        std::map<std::pair<int, std::size_t>, double> next_shares = trial_shares;
        double fixed_sum = 0.0;
        for (const std::size_t share : capped) {
            const auto got = stitch.achieved_ratios.find({tight, ctx.layers[share]});
            const double achieved = got != stitch.achieved_ratios.end() ? got->second : 0.0;
            const double clamped = std::max(constants::split_min_share.value, achieved);
            next_shares[{tight, ctx.layers[share]}] = clamped;
            fixed_sum += clamped;
        }
        if (fixed_sum + constants::split_min_share.value * static_cast<double>(roomy.size()) >= 1.0) break;
        const double remainder = 1.0 - fixed_sum;
        double roomy_copper = 0.0;
        for (const std::size_t share : roomy) roomy_copper += static_cast<double>(ctx.board.rules.layers[ctx.layers[share]].copper);
        for (const std::size_t share : roomy) {
            const double weight = roomy_copper > 0.0 ? static_cast<double>(ctx.board.rules.layers[ctx.layers[share]].copper) / roomy_copper
                                                     : 1.0 / static_cast<double>(roomy.size());
            next_shares[{tight, ctx.layers[share]}] = remainder * weight;
        }
        bool changed = false;
        for (const std::size_t share : trial_assigned.at(tight))
            if (std::abs(next_shares[{tight, ctx.layers[share]}] - trial_shares[{tight, ctx.layers[share]}]) > std::numeric_limits<double>::epsilon())
                changed = true;
        if (!changed) break;
        std::vector<PowerPlan> re_trial = trial;
        replan_shares(ctx, re_trial, trial_assigned.at(tight), trial_assigned, next_shares, tight, ctx.trial_relief);
        SplitStitch re_stitch = stitch_split_rails(ctx.board, re_trial, trial_splits, next_shares, ctx.rules);
        apply_stack_findings(ctx.board, ctx.layers, re_trial, trial_assigned, next_shares, trial_splits, re_stitch);
        if (seated_nets(re_trial) < seated_nets(trial) || lacking_plans(re_trial) >= lacking_plans(trial)) break;
        trial = std::move(re_trial);
        trial_shares = std::move(next_shares);
        stitch = std::move(re_stitch);
    }
}

bool try_split_tight_rail(const LayContext& ctx, SplitState& st, int tight) {
    const std::size_t shares = ctx.layers.size();
    const Nm before = lacking_plans(st.plans);
    const std::size_t held_before = seated_nets(st.plans);
    std::optional<std::size_t> pick_to;
    std::vector<PowerPlan> best_plans;
    std::map<int, std::vector<std::size_t>> best_assigned;
    std::map<std::pair<int, std::size_t>, double> best_shares;
    SplitStitch best_stitch;
    for (std::size_t to = 0; to < shares; ++to) {
        if (std::find(st.assigned[tight].begin(), st.assigned[tight].end(), to) != st.assigned[tight].end()) continue;
        std::map<int, std::vector<std::size_t>> trial_assigned = st.assigned;
        trial_assigned[tight].push_back(to);
        std::map<std::pair<int, std::size_t>, double> trial_shares = st.rail_shares;
        double total_copper = 0.0;
        for (const std::size_t share : trial_assigned[tight]) total_copper += static_cast<double>(ctx.board.rules.layers[ctx.layers[share]].copper);
        for (const std::size_t share : trial_assigned[tight]) {
            const double ratio = total_copper > 0.0 ? static_cast<double>(ctx.board.rules.layers[ctx.layers[share]].copper) / total_copper
                                                    : 1.0 / static_cast<double>(trial_assigned[tight].size());
            trial_shares[{tight, ctx.layers[share]}] = ratio;
        }
        std::vector<PowerPlan> trial = st.plans;
        replan_shares(ctx, trial, trial_assigned[tight], trial_assigned, trial_shares, tight, ctx.trial_relief);
        const std::map<int, std::vector<std::size_t>> trial_splits = split_layers_of(ctx.layers, trial_assigned);
        SplitStitch stitch = stitch_split_rails(ctx.board, trial, trial_splits, trial_shares, ctx.rules);
        apply_stack_findings(ctx.board, ctx.layers, trial, trial_assigned, trial_shares, trial_splits, stitch);
        rebalance_split_shares(ctx, tight, trial_assigned, trial_splits, trial, trial_shares, stitch);
        if (seated_nets(trial) < held_before || lacking_plans(trial) >= (pick_to ? lacking_plans(best_plans) : before)) continue;
        pick_to = to;
        best_plans = std::move(trial);
        best_assigned = std::move(trial_assigned);
        best_shares = std::move(trial_shares);
        best_stitch = std::move(stitch);
    }
    if (!pick_to) return false;
    std::string share_desc;
    for (std::size_t idx = 0; idx < best_assigned[tight].size(); ++idx) {
        const std::size_t sh = best_assigned[tight][idx];
        share_desc += (idx == 0 ? "" : " + ") + ctx.layer_names[sh] + " (" + std::to_string(best_shares[{tight, ctx.layers[sh]}]) + ")";
    }
    st.splits += "  " + ctx.board.nets[static_cast<std::size_t>(tight)].name + " split across " + share_desc + ": copper short by " +
                 std::to_string(layout::to_mm(before)) + " mm in all before, " + std::to_string(layout::to_mm(lacking_plans(best_plans))) +
                 " mm after, with " + std::to_string(best_stitch.stitches.size()) + " stitching vias\n";
    st.assigned = std::move(best_assigned);
    st.rail_shares = std::move(best_shares);
    st.plans = std::move(best_plans);
    st.stitches = std::move(best_stitch.stitches);
    st.extra_drops = std::move(best_stitch.extra_drops);
    st.stitch_fresh = true;
    return true;
}

}

std::map<int, std::vector<std::size_t>> split_layers_of(const std::vector<std::size_t>& layers,
                                                        const std::map<int, std::vector<std::size_t>>& mapping) {
    std::map<int, std::vector<std::size_t>> result;
    for (const auto& [net, assigned_shares] : mapping)
        if (assigned_shares.size() >= 2) {
            std::vector<std::size_t> board_layers;
            board_layers.reserve(assigned_shares.size());
            for (const std::size_t share : assigned_shares) board_layers.push_back(layers[share]);
            result.emplace(net, std::move(board_layers));
        }
    return result;
}

void apply_stack_findings(const Board& board, const std::vector<std::size_t>& layers,
                          std::vector<PowerPlan>& target_plans, const std::map<int, std::vector<std::size_t>>& mapping,
                          const std::map<std::pair<int, std::size_t>, double>& share_table,
                          const std::map<int, std::vector<std::size_t>>& splits, const SplitStitch& stitch) {
    for (const auto& [net, board_layers] : splits) {
        (void)board_layers;
        for (PowerPlan& plan : target_plans)
            for (RailReport& report : plan.rails)
                if (report.net == net) {
                    report.needed = 0;
                    report.corridor = 0;
                    report.findings.clear();
                }
    }
    for (const PourFinding& finding : stitch.findings) {
        if (splits.count(finding.net) == 0) continue;
        const std::size_t primary_share = primary_share_of(layers, finding.net, mapping, share_table);
        const std::size_t primary_layer = layers[primary_share];
        for (RailReport& report : target_plans[primary_share].rails) {
            if (report.net != finding.net) continue;
            report.findings.push_back(finding.text);
            const bool is_inner = primary_layer > 0 && primary_layer + 1 < board.rules.layers.size();
            const Nm full_needs = board.rules.layers[primary_layer].copper > 0
                ? width_for(finding.amps, board.rules.layers[primary_layer].copper, is_inner) : 0;
            const Nm needs = finding.measured ? finding.needs : std::max<Nm>(1, full_needs);
            const Nm has = finding.measured ? finding.has : 0;
            if (needs - has > report.needed - report.corridor) {
                report.needed = needs;
                report.corridor = has;
                if (!finding.neck.empty()) {
                    Nm sum_x = 0, sum_y = 0;
                    for (const Point pt : finding.neck) {
                        sum_x += pt.x;
                        sum_y += pt.y;
                    }
                    report.weakest = {sum_x / static_cast<Nm>(finding.neck.size()), sum_y / static_cast<Nm>(finding.neck.size())};
                }
            }
            break;
        }
    }
}

SplitState run_splits(const LayContext& ctx, const std::map<int, std::size_t>& start_given, std::vector<PowerPlan> start_plans) {
    const std::size_t shares = ctx.layers.size();
    SplitState st;
    st.plans = std::move(start_plans);
    for (const auto& [net, share] : start_given) st.assigned[net] = {share};
    if (shares < 2 || lacking_plans(st.plans) == 0) return st;
    std::set<int> tried_split;
    for (;;) {
        int tight = no_net;
        Nm worst_gap = 0, worst_needed = 0;
        std::size_t from_share = 0;
        for (std::size_t share = 0; share < shares; ++share)
            for (const RailReport& rail : st.plans[share].rails) {
                if (tried_split.count(rail.net) != 0 || st.assigned[rail.net].size() >= shares) continue;
                const Nm gap = rail.needed - rail.corridor;
                if (gap > worst_gap) {
                    worst_gap = gap;
                    worst_needed = rail.needed;
                    tight = rail.net;
                    from_share = share;
                }
            }
        if (tight == no_net) break;
        tried_split.insert(tight);
        bool solo_impossible = st.plans[from_share].rails.size() <= 1;
        if (!solo_impossible && worst_needed < static_cast<Nm>(constants::split_min_width.value)) {
            const PowerPlan solo = memo_plan_power(ctx, ctx.layers[from_share], {tight}, {}, false, {});
            solo_impossible = !solo.ample();
        }
        if (!solo_impossible && worst_needed < static_cast<Nm>(constants::split_min_width.value)) continue;
        if (!try_split_tight_rail(ctx, st, tight)) continue;
        if (lacking_plans(st.plans) == 0) break;
        if (st.assigned[tight].size() < shares) tried_split.erase(tight);
    }
    return st;
}

}
