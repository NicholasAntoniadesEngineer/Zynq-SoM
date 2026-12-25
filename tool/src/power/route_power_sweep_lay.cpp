#include "route_power_sweep_internal.hpp"

#include <algorithm>
#include <array>
#include <future>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

namespace schgen::route::power_sweep_detail {

bool DropKey::operator<(const DropKey& other) const {
    return std::tie(net, pin, face, pad_face, from_x, from_y, width, pad_stub_width, vias, path, widths, pad_stubs) <
           std::tie(other.net, other.pin, other.face, other.pad_face, other.from_x, other.from_y, other.width, other.pad_stub_width, other.vias, other.path, other.widths, other.pad_stubs);
}

bool PlanMemoKey::operator<(const PlanMemoKey& other) const {
    return std::tie(seed, press, pinch, settle_laid, layer, rails, shares, relief, beside_drops) <
           std::tie(other.seed, other.press, other.pinch, other.settle_laid, other.layer, other.rails, other.shares, other.relief, other.beside_drops);
}

Nm lacking_plans(const std::vector<PowerPlan>& plans) {
    Nm sum = 0;
    for (const PowerPlan& plan : plans) sum += missing_copper(plan);
    return sum;
}

std::size_t seated_nets(const std::vector<PowerPlan>& current_plans) {
    std::map<int, std::size_t> best_joined;
    for (const PowerPlan& plan : current_plans)
        for (const RailReport& rail : plan.rails) best_joined[rail.net] = std::max(best_joined[rail.net], rail.joined);
    std::size_t sum = 0;
    for (const auto& [net, count] : best_joined) {
        (void)net;
        sum += count;
    }
    return sum;
}

namespace {

constexpr NamedConstant memo_beside_drop_margin{"memo_beside_drop_margin", 16000000, "nm", "policy",
    "bounding-box margin around a power layer's current-carrying rail pads within which beside-layer planned drops can interact with drop placement"};
constexpr NamedConstant split_fallback_skip_ratio{"split_fallback_skip_ratio", 0.75, "ratio", "policy",
    "ratio of post-move missing copper to initial missing copper at or below which layer moves already improved the plan enough to skip pre-move split fallback"};
[[maybe_unused]] constexpr std::array route_power_sweep_lay_local_registry{memo_beside_drop_margin, split_fallback_skip_ratio};

Box drop_bound_of(const PinDrop& drop) {
    const Nm half = (std::max(drop.width, drop.pad_stub_width) + 1) / 2;
    Box b{drop.from.x - half, drop.from.y - half, drop.from.x + half, drop.from.y + half};
    const auto grow_pt = [&](Point pt) {
        b = layout::united(b, Box{pt.x - half, pt.y - half, pt.x + half, pt.y + half});
    };
    for (const Point pt : drop.vias) grow_pt(pt);
    for (const Point pt : drop.path) grow_pt(pt);
    for (const auto& [pa, pb] : drop.pad_stubs) {
        grow_pt(pa);
        grow_pt(pb);
    }
    return b;
}

std::optional<Box> layer_drop_reach_box(const LayContext& ctx, const std::vector<int>& rails) {
    std::optional<Box> box;
    for (const PourLoad& load : ctx.site.loads) {
        if (load.amps == 0.0 || std::find(rails.begin(), rails.end(), load.net) == rails.end()) continue;
        for (const Item* pad : load.pads) {
            const Box pb = pad->shape.bound();
            box = box ? layout::united(*box, pb) : pb;
        }
    }
    if (!box) return std::nullopt;
    return layout::grown(*box, static_cast<Nm>(memo_beside_drop_margin.value));
}

bool drop_relevant_to_layer(const PinDrop& drop, const std::vector<int>& rails, const std::optional<Box>& reach_box) {
    if (std::find(rails.begin(), rails.end(), drop.net) != rails.end()) return true;
    return reach_box && layout::overlaps(drop_bound_of(drop), *reach_box);
}

Nm span_of(const std::map<int, Box>& pins, int rail) {
    const Box& b = pins.at(rail);
    return (b.x1 - b.x0) + (b.y1 - b.y0);
}

double overlap_of(const std::map<int, Box>& pins, int first, int second) {
    const Box& own = pins.at(first);
    const Box& box = pins.at(second);
    const Nm wide = std::min(own.x1, box.x1) - std::max(own.x0, box.x0);
    const Nm tall = std::min(own.y1, box.y1) - std::max(own.y0, box.y0);
    return wide > 0 && tall > 0 ? static_cast<double>(wide) * static_cast<double>(tall) : 0.0;
}

std::size_t seated_plans(const std::vector<PowerPlan>& plans) {
    std::size_t sum = 0;
    for (const PowerPlan& plan : plans)
        for (const RailReport& rail : plan.rails) sum += rail.joined;
    return sum;
}

std::map<int, std::size_t> assign_initial_shares(const LayContext& ctx) {
    const std::size_t shares = ctx.layers.size();
    std::vector<int> widest;
    for (const auto& entry : ctx.pins) widest.push_back(entry.first);
    std::stable_sort(widest.begin(), widest.end(), [&](int a, int b) { return span_of(ctx.pins, a) > span_of(ctx.pins, b); });
    seed_shuffle(widest, ctx.variant.seed, constants::axis_offer.value, 0);
    std::map<int, std::size_t> given;
    std::vector<double> held(shares, 0);
    for (const int rail : widest) {
        const Box& own = ctx.pins.at(rail);
        std::vector<double> shared(shares, 0);
        for (const auto& other : given) shared[other.second] += overlap_of(ctx.pins, rail, other.first);
        std::size_t best = 0;
        for (std::size_t other = 1; other < shares; ++other)
            if (shared[other] < shared[best] || (shared[other] == shared[best] && held[other] < held[best])) best = other;
        given[rail] = best;
        held[best] += static_cast<double>(own.x1 - own.x0) * static_cast<double>(own.y1 - own.y0);
    }
    return given;
}

PowerPlan plan_sorted_share_rails(const LayContext& ctx, std::vector<int>& rails, std::size_t share,
                                  const std::vector<PowerPlan>& beside, bool with_relief,
                                  const std::map<int, double>& layer_shares) {
    std::stable_sort(rails.begin(), rails.end(), [&](int a, int b) { return span_of(ctx.pins, a) < span_of(ctx.pins, b); });
    std::vector<const PowerPlan*> beside_plans;
    for (std::size_t other = 0; other < beside.size(); ++other)
        if (other != share) beside_plans.push_back(&beside[other]);
    return memo_plan_power(ctx, ctx.layers[share], rails, layer_shares, with_relief, beside_plans);
}

PowerPlan planned_single(const LayContext& ctx, const std::map<int, std::size_t>& shared, std::size_t share,
                         const std::vector<PowerPlan>& beside, bool with_relief) {
    std::vector<int> rails;
    for (const auto& entry : shared)
        if (entry.second == share) rails.push_back(entry.first);
    return plan_sorted_share_rails(ctx, rails, share, beside, with_relief, {});
}

bool evaluate_layer_move_pairs(const LayContext& ctx, const std::map<int, std::size_t>& given,
                               const std::vector<PowerPlan>& plans, std::size_t from,
                               const std::vector<std::pair<int, std::size_t>>& pairs,
                               std::optional<std::pair<int, std::size_t>>& pick, std::vector<PowerPlan>& best) {
    const Nm before = lacking_plans(plans);
    const std::size_t held_before = seated_plans(plans);
    const std::size_t batch = std::max<std::size_t>(1, ctx.workers);
    for (std::size_t offset = 0; offset < pairs.size(); offset += batch) {
        const std::size_t end = std::min(pairs.size(), offset + batch);
        const auto run_pair = [&](std::size_t index) {
            std::map<int, std::size_t> tried = given;
            tried[pairs[index].first] = pairs[index].second;
            std::vector<PowerPlan> trial = plans;
            trial[from] = planned_single(ctx, tried, from, trial, ctx.trial_relief);
            trial[pairs[index].second] = planned_single(ctx, tried, pairs[index].second, trial, ctx.trial_relief);
            return trial;
        };
        std::vector<std::vector<PowerPlan>> trials;
        if (end - offset <= 1) {
            trials.push_back(run_pair(offset));
        } else {
            std::vector<std::future<std::vector<PowerPlan>>> running;
            running.reserve(end - offset);
            for (std::size_t index = offset; index < end; ++index) running.push_back(std::async(std::launch::async, run_pair, index));
            for (auto& task : running) trials.push_back(task.get());
        }
        for (std::size_t index = offset; index < end; ++index) {
            std::vector<PowerPlan>& trial = trials[index - offset];
            if (seated_plans(trial) < held_before || lacking_plans(trial) >= (pick ? lacking_plans(best) : before)) continue;
            pick = pairs[index];
            best = std::move(trial);
        }
    }
    return pick.has_value();
}

void run_layer_move_rounds(const LayContext& ctx, std::map<int, std::size_t>& given,
                           std::vector<PowerPlan>& plans, std::string& moves_out) {
    const std::size_t shares = ctx.layers.size();
    for (std::size_t round = 0; shares > 1 && round < static_cast<std::size_t>(constants::share_rounds.value); ++round) {
        int tight = no_net;
        Nm worst = 0;
        std::size_t from = 0;
        for (std::size_t share = 0; share < shares; ++share)
            for (const RailReport& rail : plans[share].rails)
                if (rail.needed - rail.corridor > worst) {
                    worst = rail.needed - rail.corridor;
                    tight = rail.net;
                    from = share;
                }
        if (tight == no_net) break;
        std::vector<int> movers{tight};
        for (const auto& entry : given)
            if (entry.first != tight && entry.second == from && overlap_of(ctx.pins, tight, entry.first) > 0) movers.push_back(entry.first);
        seed_shuffle(movers, ctx.variant.seed, constants::axis_offer.value, 2 * round + 1);
        std::vector<std::size_t> targets;
        for (std::size_t to = 0; to < shares; ++to)
            if (to != from) targets.push_back(to);
        seed_shuffle(targets, ctx.variant.seed, constants::axis_offer.value, 2 * round + 2);
        std::vector<std::pair<int, std::size_t>> pairs;
        for (const int mover : movers)
            for (const std::size_t to : targets) pairs.emplace_back(mover, to);
        const Nm before = lacking_plans(plans);
        std::optional<std::pair<int, std::size_t>> pick;
        std::vector<PowerPlan> best;
        if (!evaluate_layer_move_pairs(ctx, given, plans, from, pairs, pick, best)) break;
        moves_out += "  " + ctx.board.nets[static_cast<std::size_t>(pick->first)].name + " moved from " + ctx.layer_names[from] +
                     " to " + ctx.layer_names[pick->second] + " because " + ctx.board.nets[static_cast<std::size_t>(tight)].name +
                     " was too narrow on " + ctx.layer_names[from] + ": copper short by " + std::to_string(layout::to_mm(before)) +
                     " mm in all before, " + std::to_string(layout::to_mm(lacking_plans(best))) + " mm after, with no fewer pins over their copper\n";
        given[pick->first] = pick->second;
        plans = std::move(best);
    }
}

}

PowerPlan memo_plan_power(const LayContext& ctx, std::size_t share_layer, const std::vector<int>& rails,
                          const std::map<int, double>& layer_shares, bool with_relief,
                          const std::vector<const PowerPlan*>& beside_plans) {
    const bool single_rail = rails.size() <= 1;
    const std::optional<Box> reach_box = layer_drop_reach_box(ctx, rails);
    PlanMemoKey key{single_rail ? std::uint64_t{0} : ctx.variant.seed,
                    single_rail ? 0.0 : ctx.variant.press,
                    single_rail ? 0.0 : ctx.variant.pinch,
                    single_rail ? false : ctx.variant.settle_laid,
                    share_layer, rails, layer_shares, with_relief, {}};
    std::vector<PinDrop> relevant_drops;
    for (const PowerPlan* other_plan : beside_plans) {
        for (const PinDrop& drop : other_plan->drops) {
            if (!drop_relevant_to_layer(drop, rails, reach_box)) continue;
            relevant_drops.push_back(drop);
            DropKey dk{drop.net, drop.pin, drop.face, drop.pad_face, drop.from.x, drop.from.y,
                       drop.width, drop.pad_stub_width, {}, {}, drop.widths, {}};
            dk.vias.reserve(drop.vias.size());
            for (const Point pt : drop.vias) dk.vias.emplace_back(pt.x, pt.y);
            dk.path.reserve(drop.path.size());
            for (const Point pt : drop.path) dk.path.emplace_back(pt.x, pt.y);
            dk.pad_stubs.reserve(drop.pad_stubs.size());
            for (const auto& stub : drop.pad_stubs) dk.pad_stubs.push_back({{stub.first.x, stub.first.y}, {stub.second.x, stub.second.y}});
            key.beside_drops.push_back(std::move(dk));
        }
    }
    std::sort(key.beside_drops.begin(), key.beside_drops.end());
    {
        std::unique_lock<std::mutex> lock(ctx.memo.mutex, std::defer_lock);
        if (ctx.lock_memo) lock.lock();
        if (const auto cached = ctx.memo.entries.find(key); cached != ctx.memo.entries.end()) return cached->second;
    }
    PowerSite own_site = ctx.site;
    if (!relevant_drops.empty()) {
        for (const PinDrop& drop : relevant_drops) own_site.dropped_pins[drop.pin] = drop.vias;
        for (Item& item : drop_items(ctx.board, relevant_drops)) own_site.held.push_back(std::move(item));
    }
    PowerVariant tuned = single_rail ? PowerVariant{} : ctx.variant;
    tuned.relief = with_relief;
    PowerPlan computed = plan_power(ctx.world, own_site, share_layer, rails, static_cast<Nm>(constants::power_cell.value),
                                    tuned, ctx.rules, layer_shares);
    std::unique_lock<std::mutex> lock(ctx.memo.mutex, std::defer_lock);
    if (ctx.lock_memo) lock.lock();
    return ctx.memo.entries.emplace(std::move(key), std::move(computed)).first->second;
}

PowerPlan planned_multi(const LayContext& ctx, const std::map<int, std::vector<std::size_t>>& mapping, std::size_t share,
                        const std::vector<PowerPlan>& beside, bool with_relief,
                        const std::map<std::pair<int, std::size_t>, double>& share_table) {
    std::vector<int> rails;
    for (const auto& [net, assigned_shares] : mapping)
        if (std::find(assigned_shares.begin(), assigned_shares.end(), share) != assigned_shares.end()) rails.push_back(net);
    std::map<int, double> layer_shares;
    for (const int net : rails)
        if (const auto found = share_table.find({net, ctx.layers[share]}); found != share_table.end())
            layer_shares[net] = found->second;
    return plan_sorted_share_rails(ctx, rails, share, beside, with_relief, layer_shares);
}

LaidPower lay_power(const Board& board, const World& world, const PowerSite& site, const std::vector<std::size_t>& layers,
                    const std::vector<std::string>& layer_names, const std::string& rail_class, const PowerVariant& variant,
                    const PlanRules& rules, const std::map<int, TrackedRail>& tracked, std::size_t workers,
                    SharedPlanMemo* shared_memo) {
    const std::size_t shares = layers.size();
    const std::map<int, Box> pins = rail_pins(board, rail_class, tracked);
    SharedPlanMemo local_memo;
    SharedPlanMemo& memo = shared_memo != nullptr ? *shared_memo : local_memo;
    const bool lock_memo = shared_memo != nullptr || workers > 1;
    const bool trial_relief = variant.relief && (shares == 1 || pins.size() <= static_cast<std::size_t>(constants::plane_rail_cap.value));
    const LayContext ctx{board, world, site, layers, layer_names, variant, rules, pins, memo, lock_memo, trial_relief, workers};
    std::map<int, std::size_t> given = assign_initial_shares(ctx);
    LaidPower out;
    std::vector<PowerPlan>& plans = out.plans;
    for (std::size_t share = 0; share < shares; ++share) plans.push_back(planned_single(ctx, given, share, plans, trial_relief));
    const std::map<int, std::size_t> initial_given = given;
    const std::vector<PowerPlan> initial_plans = plans;
    const Nm initial_lack = lacking_plans(initial_plans);
    run_layer_move_rounds(ctx, given, plans, out.moves);
    const Nm post_move_lack = lacking_plans(plans);
    SplitState split_state = run_splits(ctx, given, std::move(plans));
    const Nm cur_lack = lacking_plans(split_state.plans);
    const bool moves_helped_much = initial_lack > 0 &&
        static_cast<double>(post_move_lack) <= static_cast<double>(initial_lack) * split_fallback_skip_ratio.value;
    if (!out.moves.empty() && cur_lack > 0 && !moves_helped_much) {
        SplitState fallback = run_splits(ctx, initial_given, initial_plans);
        const Nm fb_lack = lacking_plans(fallback.plans);
        if (fb_lack < cur_lack || (fb_lack == cur_lack && seated_nets(fallback.plans) > seated_nets(split_state.plans))) {
            split_state = std::move(fallback);
            out.moves.clear();
        }
    }
    plans = std::move(split_state.plans);
    out.stitches = std::move(split_state.stitches);
    out.extra_drops = std::move(split_state.extra_drops);
    out.splits = std::move(split_state.splits);
    bool stitch_fresh = split_state.stitch_fresh;
    if (shares > 1 && variant.relief && !trial_relief) {
        for (std::size_t share = 0; share < shares; ++share)
            plans[share] = planned_multi(ctx, split_state.assigned, share, plans, true, split_state.rail_shares);
        stitch_fresh = false;
    }
    const std::map<int, std::vector<std::size_t>> final_splits = split_layers_of(layers, split_state.assigned);
    if (!final_splits.empty() && !stitch_fresh) {
        SplitStitch final_stitch = stitch_split_rails(board, plans, final_splits, split_state.rail_shares, rules);
        apply_stack_findings(board, layers, plans, split_state.assigned, split_state.rail_shares, final_splits, final_stitch);
        out.stitches = std::move(final_stitch.stitches);
        out.extra_drops = std::move(final_stitch.extra_drops);
    }
    return out;
}

}
