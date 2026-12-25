#include "layout_problem_internal.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <limits>
#include <map>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace schgen::layout {
namespace {

struct DiffCand {
    std::size_t part = 0;
    std::size_t pad = 0;
    std::size_t other_net = 0;
};

struct DiffBucket {
    std::vector<DiffCand> p_cands, n_cands;
};

using DiffGroupKey = std::tuple<PartClass, std::string, std::size_t>;

std::string upper_of(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    for (const char ch : text)
        out.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(ch))));
    return out;
}

void match_diff_suffixes(const Problem& problem, const std::vector<std::string>& uppers,
                         const std::map<std::string, std::size_t>& by_upper,
                         std::vector<char>& paired,
                         std::vector<std::pair<std::size_t, std::size_t>>& pairs) {
    const std::vector<std::pair<std::string, std::string>> suffixes{
        {"_DP", "_DN"}, {"_DP", "_DM"}, {"_P", "_N"}, {"+", "-"}};
    for (std::size_t net = 0; net < problem.nets.size(); ++net) {
        if (problem.nets[net].category != Category::signal || paired[net]) continue;
        const std::string& name = uppers[net];
        for (const auto& [pos, neg] : suffixes) {
            if (name.size() <= pos.size() || name.compare(name.size() - pos.size(), pos.size(), pos) != 0) continue;
            const auto mate = by_upper.find(name.substr(0, name.size() - pos.size()) + neg);
            if (mate != by_upper.end() && mate->second != net && !paired[mate->second]) {
                paired[net] = paired[mate->second] = 1;
                pairs.emplace_back(net, mate->second);
                break;
            }
        }
    }
}

void match_diff_infixes(const Problem& problem, const std::vector<std::string>& uppers,
                        const std::map<std::string, std::size_t>& by_upper,
                        std::vector<char>& paired,
                        std::vector<std::pair<std::size_t, std::size_t>>& pairs) {
    const std::vector<std::pair<std::string, std::string>> infixes{
        {"_DP_", "_DN_"}, {"_DP_", "_DM_"}, {"_P_", "_N_"}};
    for (std::size_t net = 0; net < problem.nets.size(); ++net) {
        if (problem.nets[net].category != Category::signal || paired[net]) continue;
        const std::string& name = uppers[net];
        bool matched = false;
        for (const auto& [pos, neg] : infixes) {
            for (std::size_t at = name.find(pos); at != std::string::npos; at = name.find(pos, at + 1)) {
                if (at == 0 || at + pos.size() >= name.size()) continue;
                const std::string target = name.substr(0, at) + neg + name.substr(at + pos.size());
                const auto mate = by_upper.find(target);
                if (mate != by_upper.end() && mate->second != net && !paired[mate->second]) {
                    paired[net] = paired[mate->second] = 1;
                    pairs.emplace_back(net, mate->second);
                    matched = true;
                    break;
                }
            }
            if (matched) break;
        }
    }
}

void collect_diff_candidates(const Problem& problem, const std::map<std::size_t, std::size_t>& mate_of,
                             std::size_t sig_net, std::size_t mate_net, bool is_p,
                             std::map<DiffGroupKey, DiffBucket>& grouped) {
    std::vector<char> seen_part(problem.parts.size(), 0);
    for (const Pin& pin : problem.nets[sig_net].pins) {
        const std::size_t p = pin.part;
        if (seen_part[p]) continue;
        seen_part[p] = 1;
        const Part& item = problem.parts[p];
        if (item.fixed || item.pad_nets.size() != 2) continue;
        if (item.part_class != PartClass::resistor && item.part_class != PartClass::capacitor &&
            item.part_class != PartClass::inductor)
            continue;
        const int n0 = item.pad_nets[0], n1 = item.pad_nets[1];
        std::size_t pad = 0;
        int other = no_net;
        if (n0 == static_cast<int>(sig_net) && n1 != no_net && n1 != static_cast<int>(sig_net) &&
            n1 != static_cast<int>(mate_net)) {
            pad = 0;
            other = n1;
        } else if (n1 == static_cast<int>(sig_net) && n0 != no_net && n0 != static_cast<int>(sig_net) &&
                   n0 != static_cast<int>(mate_net)) {
            pad = 1;
            other = n0;
        } else {
            continue;
        }
        const std::size_t other_net = static_cast<std::size_t>(other);
        const auto mate_it = mate_of.find(other_net);
        const std::size_t other_key = mate_it == mate_of.end() ? other_net : std::min(other_net, mate_it->second);
        DiffBucket& bucket = grouped[{*item.part_class, item.group, other_key}];
        (is_p ? bucket.p_cands : bucket.n_cands).push_back({p, pad, other_net});
    }
}

void append_diff_couples_for_pair(const std::map<std::size_t, std::size_t>& mate_of,
                                  const std::map<DiffGroupKey, DiffBucket>& grouped,
                                  std::size_t net_p, std::size_t net_n,
                                  std::vector<std::pair<std::size_t, std::size_t>>& seen_couples,
                                  std::vector<DiffPassiveCouple>& couples) {
    for (const auto& [key, bucket] : grouped) {
        (void)key;
        if (bucket.p_cands.size() != 1 || bucket.n_cands.size() != 1) continue;
        const DiffCand& cp = bucket.p_cands.front();
        const DiffCand& cn = bucket.n_cands.front();
        if (cp.part == cn.part) continue;
        const auto mate_it = mate_of.find(cp.other_net);
        const bool same_other = cp.other_net == cn.other_net;
        const bool mated_other = mate_it != mate_of.end() && mate_it->second == cn.other_net;
        if (!same_other && !mated_other) continue;
        const bool p_first = cp.part < cn.part;
        const std::size_t first = p_first ? cp.part : cn.part;
        const std::size_t second = p_first ? cn.part : cp.part;
        const std::pair<std::size_t, std::size_t> id{first, second};
        if (std::find(seen_couples.begin(), seen_couples.end(), id) != seen_couples.end()) continue;
        seen_couples.push_back(id);
        DiffPassiveCouple couple;
        couple.first = first;
        couple.second = second;
        couple.first_pad = p_first ? cp.pad : cn.pad;
        couple.second_pad = p_first ? cn.pad : cp.pad;
        couple.first_net = p_first ? net_p : net_n;
        couple.second_net = p_first ? net_n : net_p;
        if (cp.other_net != cn.other_net) {
            couple.other_nets =
                p_first ? std::make_pair(cp.other_net, cn.other_net) : std::make_pair(cn.other_net, cp.other_net);
        }
        couples.push_back(std::move(couple));
    }
}

}

Nm squared_pad_gap(const Problem& problem, const PadGap& rule, const Pose& anchor, const Pose& member) {
    const Variant& first_var = problem.footprints[problem.parts[rule.anchor].footprint].on(anchor.face);
    const Variant& second_var = problem.footprints[problem.parts[rule.member].footprint].on(member.face);
    const std::size_t first_count = rule.anchor_names.empty() ? first_var.name_boxes.size() : rule.anchor_names.size();
    const std::size_t second_count = rule.member_names.empty() ? second_var.name_boxes.size() : rule.member_names.size();
    Nm best = std::numeric_limits<Nm>::max();
    for (std::size_t a = 0; a < first_count; ++a) {
        const std::size_t ai = rule.anchor_names.empty() ? a : rule.anchor_names[a];
        const Box first = placed(first_var.name_boxes[ai], anchor.at, anchor.turn);
        for (std::size_t b = 0; b < second_count; ++b) {
            const std::size_t bi = rule.member_names.empty() ? b : rule.member_names[b];
            best = std::min(best, squared_gap(first, placed(second_var.name_boxes[bi], member.at, member.turn)));
        }
    }
    return best;
}

Nm pad_gap_length(const Problem& problem, const PadGap& rule, const Placement& placement) {
    const Nm squared_length = squared_pad_gap(problem, rule, placement[rule.anchor], placement[rule.member]);
    if (squared_length == std::numeric_limits<Nm>::max()) return squared_length;
    return static_cast<Nm>(std::ceil(std::sqrt(static_cast<double>(squared_length)))) + 1;
}

Nm squared_net_gap(const Problem& problem, std::size_t anchor, const Pose& anchor_pose,
                   const std::vector<std::size_t>& names, std::size_t member, const Pose& member_pose, int net) {
    const Variant& held = problem.footprints[problem.parts[anchor].footprint].on(anchor_pose.face);
    const Variant& variant = problem.footprints[problem.parts[member].footprint].on(member_pose.face);
    const auto& nets = problem.parts[member].pad_nets;
    Nm best = std::numeric_limits<Nm>::max();
    for (const std::size_t name : names) {
        const Box pin = placed(held.name_boxes[name], anchor_pose.at, anchor_pose.turn);
        for (std::size_t pad = 0; pad < variant.pads.size(); ++pad)
            if (nets[pad] == net)
                best = std::min(best, squared_gap(pin, placed(variant.pads[pad].box, member_pose.at, member_pose.turn)));
    }
    return best;
}

std::optional<NetOrder> net_order_of(const Problem& problem, const PadGap& claim) {
    const Part& owner = problem.parts[claim.anchor];
    const bool plugs = owner.part_class == PartClass::connector || owner.part_class == PartClass::header;
    if (!claim.first || !plugs || claim.anchor_names.empty()) return std::nullopt;
    const Variant& variant = problem.footprints[owner.footprint].top;
    int net = no_net;
    for (std::size_t pad = 0; pad < variant.pads.size() && net == no_net; ++pad)
        if (variant.pads[pad].name == variant.names[claim.anchor_names.front()]) net = owner.pad_nets[pad];
    if (net == no_net) return std::nullopt;
    const auto& served = problem.parts[claim.member].pad_nets;
    if (std::find(served.begin(), served.end(), net) == served.end()) return std::nullopt;
    NetOrder order{claim.anchor, claim.member, claim.anchor_names, net, {}, "first on its net after " + claim.source};
    for (const auto& pin : problem.nets[static_cast<std::size_t>(net)].pins) {
        const bool guards = std::any_of(problem.constraints.soft_gaps.begin(), problem.constraints.soft_gaps.end(),
                                        [&](const PadGap& other) { return other.first && other.member == pin.part; });
        if (pin.part == claim.anchor || guards ||
            std::find(order.rivals.begin(), order.rivals.end(), pin.part) != order.rivals.end())
            continue;
        order.rivals.push_back(pin.part);
    }
    return order;
}

std::vector<NetOrder> net_orders_of(const Problem& problem) {
    std::vector<NetOrder> orders;
    for (const PadGap& claim : problem.constraints.soft_gaps)
        if (auto order = net_order_of(problem, claim)) orders.push_back(std::move(*order));
    return orders;
}

std::vector<std::pair<std::size_t, std::size_t>> diff_pair_nets(const Problem& problem) {
    std::vector<std::string> uppers(problem.nets.size());
    std::map<std::string, std::size_t> by_upper;
    for (std::size_t net = 0; net < problem.nets.size(); ++net) {
        if (problem.nets[net].category != Category::signal) continue;
        uppers[net] = upper_of(problem.nets[net].name);
        by_upper.emplace(uppers[net], net);
    }
    std::vector<char> paired(problem.nets.size(), 0);
    std::vector<std::pair<std::size_t, std::size_t>> pairs;
    match_diff_suffixes(problem, uppers, by_upper, paired, pairs);
    match_diff_infixes(problem, uppers, by_upper, paired, pairs);
    return pairs;
}

std::vector<DiffPassiveCouple> diff_pair_passive_couples(const Problem& problem) {
    const auto pairs = diff_pair_nets(problem);
    std::map<std::size_t, std::size_t> mate_of;
    for (const auto& [net_p, net_n] : pairs) {
        mate_of[net_p] = net_n;
        mate_of[net_n] = net_p;
    }
    std::vector<DiffPassiveCouple> couples;
    std::vector<std::pair<std::size_t, std::size_t>> seen_couples;
    for (const auto& [net_p, net_n] : pairs) {
        std::map<DiffGroupKey, DiffBucket> grouped;
        collect_diff_candidates(problem, mate_of, net_p, net_n, true, grouped);
        collect_diff_candidates(problem, mate_of, net_n, net_p, false, grouped);
        append_diff_couples_for_pair(mate_of, grouped, net_p, net_n, seen_couples, couples);
    }
    return couples;
}

Nm rival_bound(const Problem& problem, const NetOrder& rule, const Placement& placement) {
    Nm bound = std::numeric_limits<Nm>::max();
    for (const std::size_t rival : rule.rivals)
        bound = std::min(bound, squared_net_gap(problem, rule.anchor, placement[rule.anchor], rule.anchor_names, rival,
                                                placement[rival], rule.net));
    return bound;
}

bool net_order_met(const Problem& problem, const NetOrder& rule, const Placement& placement, std::size_t moved,
                   const Pose* pose, const std::vector<char>* absent) {
    const auto at = [&](std::size_t part) -> const Pose& { return pose && part == moved ? *pose : placement[part]; };
    const auto gap = [&](std::size_t part) {
        return squared_net_gap(problem, rule.anchor, at(rule.anchor), rule.anchor_names, part, at(part), rule.net);
    };
    const Nm lead = gap(rule.lead);
    if (pose && moved != rule.anchor && moved != rule.lead) return gap(moved) >= lead;
    return std::all_of(rule.rivals.begin(), rule.rivals.end(), [&](std::size_t rival) {
        return (absent && (*absent)[rival] && rival != moved) || gap(rival) >= lead;
    });
}

}
