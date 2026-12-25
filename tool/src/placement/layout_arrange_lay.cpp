#include "layout_arrange_internal.hpp"

namespace schgen::layout {
namespace arrange_detail {
namespace {

inline constexpr int untied_leader = -2;
inline constexpr int held_leader = -1;

struct LaySheet {
    std::string name;
    std::vector<std::size_t> clusters;
    double pull = 0;
};

struct LayTry {
    double away = 0;
    std::size_t option = 0;
    Point by;
};

struct TiePlan {
    std::vector<int> leader;
    std::vector<std::optional<std::size_t>> tied_to;
    std::vector<std::size_t> order;
    std::vector<std::size_t> sheet_of;
};

std::vector<Cluster> collect_lay_clusters(Kernel& kernel, LayReport& report) {
    const Problem& problem = kernel.problem();
    std::vector<char> tapped(problem.parts.size(), 0);
    for (const Tap& rule : problem.constraints.taps) tapped[rule.part] = 1;
    std::vector<Cluster> clusters;
    for (Cluster& cluster : clusters_of(kernel, false)) {
        if (!std::all_of(cluster.members.begin(), cluster.members.end(),
                         [&](std::size_t part) { return kernel.releasable(part); }))
            continue;
        if (std::all_of(cluster.members.begin(), cluster.members.end(),
                        [&](std::size_t part) { return tapped[part] != 0; })) {
            for (const std::size_t part : cluster.members) kernel.park(part);
            report.deferred += cluster.members.size();
            continue;
        }
        clusters.push_back(std::move(cluster));
    }
    for (bool changed = true; changed;) {
        changed = false;
        std::vector<int> home(problem.parts.size(), -1);
        for (std::size_t index = 0; index < clusters.size(); ++index)
            for (const std::size_t part : clusters[index].members) home[part] = static_cast<int>(index);
        std::vector<char> satellite(clusters.size(), 0);
        const auto bound_to = [&](std::size_t anchor, std::size_t member) {
            if (home[member] >= 0 && home[anchor] < 0 && !kernel.parked(anchor))
                satellite[static_cast<std::size_t>(home[member])] = 1;
        };
        for (const PadGap& rule : problem.constraints.pad_gaps) bound_to(rule.anchor, rule.member);
        for (const PadGap& rule : problem.constraints.soft_gaps) bound_to(rule.anchor, rule.member);
        for (const NearestGap& rule : problem.constraints.nearest_gaps)
            for (const std::size_t member : rule.members) bound_to(rule.anchor, member);
        for (const NetOrder& rule : problem.constraints.net_orders) bound_to(rule.anchor, rule.lead);
        std::vector<Cluster> kept;
        for (std::size_t index = 0; index < clusters.size(); ++index) {
            if (satellite[index]) changed = true;
            else kept.push_back(std::move(clusters[index]));
        }
        clusters = std::move(kept);
    }
    return clusters;
}

std::vector<LaySheet> build_lay_sheets(const Problem& problem, const std::vector<Cluster>& clusters,
                                       const std::vector<int>& cluster_of) {
    std::vector<LaySheet> sheets;
    std::map<std::string, std::size_t> sheet_index;
    for (std::size_t index = 0; index < clusters.size(); ++index) {
        const auto found = sheet_index.emplace(clusters[index].sheet, sheets.size());
        if (found.second) sheets.push_back({clusters[index].sheet, {}, 0});
        sheets[found.first->second].clusters.push_back(index);
    }
    for (std::size_t net_idx = 0; net_idx < problem.nets.size(); ++net_idx) {
        if (!pulls_net(problem, net_idx)) continue;
        const Net& net = problem.nets[net_idx];
        const bool anchored =
            std::any_of(net.pins.begin(), net.pins.end(), [&](const Pin& pin) { return cluster_of[pin.part] < 0; });
        if (!anchored) continue;
        std::vector<std::size_t> touched;
        for (const Pin& pin : net.pins)
            if (cluster_of[pin.part] >= 0)
                touched.push_back(sheet_index.at(clusters[static_cast<std::size_t>(cluster_of[pin.part])].sheet));
        std::sort(touched.begin(), touched.end());
        touched.erase(std::unique(touched.begin(), touched.end()), touched.end());
        for (const std::size_t sheet : touched) sheets[sheet].pull += net.pull;
    }
    std::stable_sort(sheets.begin(), sheets.end(),
                     [](const LaySheet& a, const LaySheet& b) { return a.pull != b.pull ? a.pull > b.pull : a.name < b.name; });
    return sheets;
}

void append_tie_dfs(std::size_t index, const std::vector<int>& leader, std::vector<char>& listed,
                    std::vector<std::size_t>& order) {
    if (listed[index]) return;
    listed[index] = 1;
    order.push_back(index);
    for (std::size_t follower = 0; follower < leader.size(); ++follower)
        if (leader[follower] == static_cast<int>(index)) append_tie_dfs(follower, leader, listed, order);
}

TiePlan build_cluster_ties(const Problem& problem, std::size_t cluster_count, const std::vector<int>& cluster_of,
                           const std::vector<LaySheet>& sheets) {
    TiePlan plan;
    plan.leader.assign(cluster_count, untied_leader);
    plan.tied_to.resize(cluster_count);
    plan.sheet_of.assign(cluster_count, 0);
    const auto tie = [&](std::size_t anchor, std::size_t member) {
        const int mine = cluster_of[member];
        if (mine < 0 || cluster_of[anchor] == mine || plan.leader[static_cast<std::size_t>(mine)] != untied_leader)
            return;
        plan.leader[static_cast<std::size_t>(mine)] = cluster_of[anchor] < 0 ? held_leader : cluster_of[anchor];
        plan.tied_to[static_cast<std::size_t>(mine)] = anchor;
    };
    for (const PadGap& rule : problem.constraints.pad_gaps) tie(rule.anchor, rule.member);
    for (const PadGap& rule : problem.constraints.soft_gaps) tie(rule.anchor, rule.member);
    for (const NearestGap& rule : problem.constraints.nearest_gaps)
        for (const std::size_t member : rule.members) tie(rule.anchor, member);
    for (const NetOrder& rule : problem.constraints.net_orders) tie(rule.anchor, rule.lead);
    for (std::size_t sheet = 0; sheet < sheets.size(); ++sheet)
        for (const std::size_t index : sheets[sheet].clusters) plan.sheet_of[index] = sheet;
    std::vector<char> listed(cluster_count, 0);
    for (const LaySheet& sheet : sheets)
        for (const std::size_t index : sheet.clusters)
            if (plan.leader[index] == held_leader) append_tie_dfs(index, plan.leader, listed, plan.order);
    for (const LaySheet& sheet : sheets)
        for (const std::size_t index : sheet.clusters) append_tie_dfs(index, plan.leader, listed, plan.order);
    return plan;
}

std::vector<LayTry> collect_lay_tries(const Kernel& kernel, const Block& block, const std::vector<Option>& options,
                                      const std::vector<Box>& rivals, Want want, Nm pitch, Nm reach, bool tied,
                                      bool anywhere) {
    const Box outline = kernel.board().outline();
    const std::optional<Box> body = kernel.board().module_body;
    std::vector<LayTry> tries;
    for (std::size_t choice = 0; choice < options.size(); ++choice) {
        const Option& option = options[choice];
        Nm first_x = (outline.x0 - option.swept.x0) / pitch, last_x = (outline.x1 - option.swept.x1) / pitch;
        Nm first_y = (outline.y0 - option.swept.y0) / pitch, last_y = (outline.y1 - option.swept.y1) / pitch;
        if (tied && !anywhere) {
            const double mid_x = static_cast<double>(option.swept.x0 + option.swept.x1) / 2;
            const double mid_y = static_cast<double>(option.swept.y0 + option.swept.y1) / 2;
            const double span = static_cast<double>(reach);
            first_x = std::max(first_x, static_cast<Nm>(std::floor((want.x - span - mid_x) / static_cast<double>(pitch))) - 1);
            last_x = std::min(last_x, static_cast<Nm>(std::ceil((want.x + span - mid_x) / static_cast<double>(pitch))) + 1);
            first_y = std::max(first_y, static_cast<Nm>(std::floor((want.y - span - mid_y) / static_cast<double>(pitch))) - 1);
            last_y = std::min(last_y, static_cast<Nm>(std::ceil((want.y + span - mid_y) / static_cast<double>(pitch))) + 1);
        }
        for (Nm column = first_x; column <= last_x; ++column)
            for (Nm row = first_y; row <= last_y; ++row) {
                const Point by{column * pitch, row * pitch};
                const Box swept = shifted(option.swept, by);
                if (!inside(swept, outline)) continue;
                const double dist = std::hypot(static_cast<double>(swept.x0 + swept.x1) / 2 - want.x,
                                               static_cast<double>(swept.y0 + swept.y1) / 2 - want.y);
                if (tied && !anywhere && dist > static_cast<double>(reach)) continue;
                if (body && std::any_of(option.top_boxes.begin(), option.top_boxes.end(),
                                        [&](const Box& box) { return overlaps(shifted(box, by), *body); }))
                    continue;
                tries.push_back({dist + repulsion_cost(swept, rivals), choice, by});
            }
    }
    (void)block;
    return tries;
}

class LayContext {
public:
    LayContext(Kernel& kernel, const std::vector<Cluster>& clusters, const std::vector<Block>& blocks,
               const std::vector<LaySheet>& sheets, const std::vector<int>& cluster_of,
               const std::vector<std::vector<std::size_t>>& cluster_nets,
               const std::map<std::string, std::vector<std::size_t>>& sheet_anchors, const TiePlan& ties)
        : kernel_(kernel), problem_(kernel.problem()), clusters_(clusters), blocks_(blocks), sheets_(sheets),
          cluster_of_(cluster_of), cluster_nets_(cluster_nets), sheet_anchors_(sheet_anchors), ties_(ties) {}

    bool waits(std::size_t index) const { return kernel_.parked(clusters_[index].members.front()); }

    void run_rounds(const Snapshot& lifted, LayReport& report) {
        std::vector<std::size_t> turn(sheets_.size());
        std::iota(turn.begin(), turn.end(), std::size_t{0});
        for (std::size_t round = 0; round < static_cast<std::size_t>(constants::lay_rounds.value); ++round) {
            kernel_.restore(lifted);
            report.unseated.clear();
            std::vector<std::size_t> failed;
            for (const std::size_t sheet : turn)
                if (!run_sheet(sheet, report)) failed.push_back(sheet);
            report.rounds = round + 1;
            if (failed.empty()) break;
            std::vector<std::size_t> next = failed;
            for (const std::size_t sheet : turn)
                if (std::find(failed.begin(), failed.end(), sheet) == failed.end()) next.push_back(sheet);
            if (next == turn) break;
            turn = std::move(next);
        }
    }

private:
    Want want_of(std::size_t index) const {
        return cluster_want(kernel_, clusters_, cluster_of_, cluster_nets_, sheet_anchors_, index);
    }

    Want fallback_of(const LaySheet& sheet, std::size_t index) const {
        const Box outline = kernel_.board().outline();
        const std::optional<Box> body = kernel_.board().module_body;
        const Box home = body ? *body : outline;
        Want want{static_cast<double>(home.x0 + home.x1) / 2, static_cast<double>(home.y0 + home.y1) / 2, 0};
        for (const std::size_t mate : sheet.clusters)
            if (mate != index && !kernel_.parked(clusters_[mate].members.front())) {
                const Box hull = hull_of(kernel_, clusters_[mate].members);
                return Want{static_cast<double>(hull.x0 + hull.x1) / 2, static_cast<double>(hull.y0 + hull.y1) / 2, 0};
            }
        return want;
    }

    Want gathered(std::size_t index, Want want) const {
        std::vector<std::size_t> mates;
        for (const std::size_t mate : sheets_[ties_.sheet_of[index]].clusters)
            if (mate != index && !kernel_.parked(clusters_[mate].members.front()))
                mates.insert(mates.end(), clusters_[mate].members.begin(), clusters_[mate].members.end());
        if (mates.empty()) return want;
        const Box hull = hull_of(kernel_, mates);
        const double share = constants::lay_gather.value;
        want.x = want.x * (1 - share) + share * static_cast<double>(hull.x0 + hull.x1) / 2;
        want.y = want.y * (1 - share) + share * static_cast<double>(hull.y0 + hull.y1) / 2;
        return want;
    }

    bool put_back(std::size_t index) {
        const Block& block = blocks_[index];
        std::vector<Move> moves;
        for (std::size_t member = 0; member < block.members.size(); ++member)
            moves.push_back({block.members[member], block.base[member]});
        return kernel_.seat_together(moves);
    }

    bool seat_near(std::size_t index, Want want, bool anywhere, const std::function<bool()>& accept = {}) {
        const Block& block = blocks_[index];
        const bool tied = ties_.tied_to[index] && !kernel_.parked(*ties_.tied_to[index]);
        const Nm pitch = tied ? static_cast<Nm>(constants::search_pitch.value)
                              : static_cast<Nm>(constants::arrange_pitch.value);
        const Nm reach = static_cast<Nm>(constants::construct_reach.value);
        if (tied) {
            const Point at = kernel_.placement()[*ties_.tied_to[index]].at;
            want = {static_cast<double>(at.x), static_cast<double>(at.y), want.pull};
        }
        std::vector<Option> options = options_of(kernel_, block, pitch);
        if (std::any_of(block.members.begin(), block.members.end(),
                        [&](std::size_t part) { return !problem_.parts[part].via_sites.empty(); }))
            options.resize(1);
        const std::vector<Box> rivals = repulsion_rivals(kernel_, block.members, clusters_[index].sheet);
        std::vector<LayTry> tries = collect_lay_tries(kernel_, block, options, rivals, want, pitch, reach, tied, anywhere);
        const auto try_less = [](const LayTry& a, const LayTry& b) {
            if (a.away != b.away) return a.away < b.away;
            if (a.option != b.option) return a.option < b.option;
            return a.by.x != b.by.x ? a.by.x < b.by.x : a.by.y < b.by.y;
        };
        const std::size_t limit =
            anywhere || tied ? tries.size() : std::min(tries.size(), static_cast<std::size_t>(constants::lay_tries.value));
        if (limit < tries.size())
            std::partial_sort(tries.begin(), tries.begin() + static_cast<std::ptrdiff_t>(limit), tries.end(), try_less);
        else
            std::sort(tries.begin(), tries.end(), try_less);
        std::size_t refused = 0;
        for (std::size_t attempt = 0;
             attempt < limit && refused < static_cast<std::size_t>(constants::lay_follow.value); ++attempt) {
            const std::vector<Move> moves = moves_of(block, options[tries[attempt].option], tries[attempt].by);
            if (!kernel_.seat_together(moves)) continue;
            const bool clear = std::none_of(moves.begin(), moves.end(),
                                            [&](const Move& move) { return kernel_.covers_via_sites(move.part); });
            if (clear && (!accept || accept())) return true;
            if (clear) ++refused;
            for (const Move& move : moves) kernel_.park(move.part);
        }
        return false;
    }

    bool followed(std::size_t index) {
        std::vector<std::size_t> placed_now;
        for (std::size_t follower = 0; follower < clusters_.size(); ++follower) {
            if (ties_.leader[follower] != static_cast<int>(index) || ties_.sheet_of[follower] != ties_.sheet_of[index] ||
                !waits(follower))
                continue;
            if (seat_near(follower, want_of(follower), false, [&] { return followed(follower); })) {
                placed_now.push_back(follower);
                continue;
            }
            for (const std::size_t undo : placed_now)
                for (const std::size_t part : clusters_[undo].members)
                    if (!kernel_.parked(part)) kernel_.park(part);
            return false;
        }
        return true;
    }

    bool seat_by_plan(std::size_t index) {
        Want want = want_of(index);
        if (want.pull == 0) want = fallback_of(sheets_[ties_.sheet_of[index]], index);
        else want = gathered(index, want);
        if (seat_near(index, want, false, [&] { return followed(index); })) return true;
        return seat_near(index, want, true, [&] { return followed(index); });
    }

    bool run_sheet(std::size_t sheet, LayReport& report) {
        const Snapshot before = kernel_.snapshot();
        bool whole = true;
        for (const bool tied_first : {true, false})
            for (const std::size_t index : ties_.order) {
                if (!whole || ties_.sheet_of[index] != sheet || !waits(index) ||
                    (ties_.leader[index] == held_leader) != tied_first)
                    continue;
                if (!seat_by_plan(index)) whole = false;
            }
        if (whole) return true;
        kernel_.restore(before);
        bool back = true;
        for (const std::size_t index : sheets_[sheet].clusters)
            if (waits(index) && !put_back(index)) back = false;
        if (back) return true;
        kernel_.restore(before);
        report.unseated.push_back(sheets_[sheet].name + " (no place by plan and its own place is taken)");
        return false;
    }

    Kernel& kernel_;
    const Problem& problem_;
    const std::vector<Cluster>& clusters_;
    const std::vector<Block>& blocks_;
    const std::vector<LaySheet>& sheets_;
    const std::vector<int>& cluster_of_;
    const std::vector<std::vector<std::size_t>>& cluster_nets_;
    const std::map<std::string, std::vector<std::size_t>>& sheet_anchors_;
    const TiePlan& ties_;
};

bool draw_cluster_step(Kernel& kernel, const Cluster& cluster, Want want,
                       const std::map<std::string, std::vector<std::size_t>>& sheet_members) {
    const auto away = [](const Box& box, const Want& target) {
        return std::hypot(static_cast<double>(box.x0 + box.x1) / 2 - target.x,
                          static_cast<double>(box.y0 + box.y1) / 2 - target.y);
    };
    const std::vector<Box> rivals = repulsion_rivals(kernel, cluster.members, cluster.sheet);
    const Box current_hull = hull_of(kernel, cluster.members);
    const double now = away(current_hull, want) + repulsion_cost(current_hull, rivals);
    if (now < constants::draw_slack.value) return false;
    const Nm before = kernel.pulled_length();
    const Snapshot kept = kernel.snapshot();
    const auto found_sheet = sheet_members.find(cluster.sheet);
    const auto extent = [&] {
        if (found_sheet == sheet_members.end() || found_sheet->second.empty()) return 0.0;
        const Box hull = hull_of(kernel, found_sheet->second);
        return static_cast<double>(hull.x1 - hull.x0) * static_cast<double>(hull.y1 - hull.y0);
    };
    const double held = extent();
    const auto rank = [&](const Box& swept) -> std::optional<double> {
        const double then = away(swept, want) + repulsion_cost(swept, rivals);
        return then < now ? std::optional<double>(then) : std::nullopt;
    };
    const auto via_count = [&] {
        return static_cast<std::size_t>(std::count_if(cluster.members.begin(), cluster.members.end(),
                                                      [&](std::size_t part) { return kernel.covers_via_sites(part); }));
    };
    const std::size_t covering = via_count();
    if (seat_block(kernel, {as_placed(kernel, cluster.members)}, kernel.board().outline(), rank, true,
                   static_cast<std::size_t>(constants::draw_tries.value), nullptr) &&
        kernel.pulled_length() < before && extent() <= held && via_count() <= covering)
        return true;
    kernel.restore(kept);
    return false;
}

}
}

LayReport lay_out(Kernel& kernel) {
    LayReport report;
    const Problem& problem = kernel.problem();
    const Snapshot start = kernel.snapshot();
    const std::vector<arrange_detail::Cluster> clusters = arrange_detail::collect_lay_clusters(kernel, report);
    report.routed_before = kernel.routed_length();
    report.pulled_before = kernel.pulled_length();
    report.clusters = clusters.size();
    if (clusters.empty()) {
        kernel.restore(start);
        return report;
    }
    std::vector<arrange_detail::Block> blocks;
    std::vector<int> cluster_of(problem.parts.size(), -1);
    for (std::size_t index = 0; index < clusters.size(); ++index) {
        blocks.push_back(arrange_detail::as_placed(kernel, clusters[index].members));
        for (const std::size_t part : clusters[index].members) cluster_of[part] = static_cast<int>(index);
    }
    const std::vector<arrange_detail::LaySheet> sheets =
        arrange_detail::build_lay_sheets(problem, clusters, cluster_of);
    const auto sheet_anchors = arrange_detail::sheet_anchors_of(kernel);
    for (const arrange_detail::Cluster& cluster : clusters)
        for (const std::size_t part : cluster.members) kernel.park(part);
    const std::vector<std::vector<std::size_t>> cluster_nets =
        arrange_detail::build_cluster_nets(problem, cluster_of, clusters.size());
    const arrange_detail::TiePlan ties =
        arrange_detail::build_cluster_ties(problem, clusters.size(), cluster_of, sheets);
    arrange_detail::LayContext ctx(kernel, clusters, blocks, sheets, cluster_of, cluster_nets, sheet_anchors, ties);
    ctx.run_rounds(kernel.snapshot(), report);
    for (std::size_t index = 0; index < clusters.size(); ++index) {
        if (ctx.waits(index)) continue;
        const Pose& now = kernel.placement()[clusters[index].members.front()];
        const Pose& was = blocks[index].base.front();
        if (now.at == was.at && now.turn == was.turn && now.face == was.face) ++report.returned;
        else ++report.seated;
    }
    report.routed_after = kernel.routed_length();
    report.pulled_after = kernel.pulled_length();
    report.taken = report.unseated.empty() && report.pulled_after < report.pulled_before;
    if (!report.taken) kernel.restore(start);
    return report;
}

DrawReport draw_in(Kernel& kernel) {
    DrawReport report;
    report.routed_before = kernel.routed_length();
    report.pulled_before = kernel.pulled_length();
    const Problem& problem = kernel.problem();
    const std::vector<arrange_detail::Cluster> clusters = arrange_detail::clusters_of(kernel, true);
    report.clusters = clusters.size();
    std::vector<int> cluster_of(problem.parts.size(), -1);
    for (std::size_t index = 0; index < clusters.size(); ++index)
        for (const std::size_t part : clusters[index].members) cluster_of[part] = static_cast<int>(index);
    const std::vector<std::vector<std::size_t>> cluster_nets =
        arrange_detail::build_cluster_nets(problem, cluster_of, clusters.size());
    const auto sheet_anchors = arrange_detail::sheet_anchors_of(kernel);
    std::map<std::string, std::vector<std::size_t>> sheet_members;
    for (std::size_t part = 0; part < problem.parts.size(); ++part)
        if (!arrange_detail::rides_the_outline(problem.parts[part]) && !problem.parts[part].fixed &&
            problem.parts[part].cohesion_member)
            sheet_members[problem.parts[part].group].push_back(part);
    for (std::size_t round = 0; round < static_cast<std::size_t>(constants::draw_rounds.value); ++round) {
        std::vector<std::pair<arrange_detail::Want, std::size_t>> order;
        for (std::size_t index = 0; index < clusters.size(); ++index) {
            const arrange_detail::Want want =
                arrange_detail::cluster_want(kernel, clusters, cluster_of, cluster_nets, sheet_anchors, index);
            if (want.pull > 0) order.emplace_back(want, index);
        }
        std::stable_sort(order.begin(), order.end(),
                         [](const auto& a, const auto& b) { return a.first.pull > b.first.pull; });
        std::size_t moved = 0;
        for (const auto& [stale, index] : order) {
            (void)stale;
            const arrange_detail::Want want =
                arrange_detail::cluster_want(kernel, clusters, cluster_of, cluster_nets, sheet_anchors, index);
            if (arrange_detail::draw_cluster_step(kernel, clusters[index], want, sheet_members)) ++moved;
        }
        report.moved += moved;
        ++report.rounds;
        if (moved == 0) break;
    }
    report.routed_after = kernel.routed_length();
    report.pulled_after = kernel.pulled_length();
    return report;
}

}
