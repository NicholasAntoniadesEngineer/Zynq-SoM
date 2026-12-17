#include "schgen/layout_problem.hpp"

#include "schgen/roles.hpp"
#include "schgen/pcb_emit.hpp"

#include <limits>
#include <map>
#include <cmath>
#include <algorithm>
#include <cctype>
#include <tuple>

namespace schgen::layout {

void index_names(Variant& variant) {
    variant.names.clear();
    variant.name_boxes.clear();
    for (const auto& pad : variant.pads) {
        std::size_t slot = 0;
        while (slot < variant.names.size() && variant.names[slot] != pad.name) ++slot;
        if (slot == variant.names.size()) {
            variant.names.push_back(pad.name);
            variant.name_boxes.push_back(pad.box);
        } else {
            variant.name_boxes[slot] = united(variant.name_boxes[slot], pad.box);
        }
    }
}

const char* tie_name(Tie tie) {
    switch (tie) {
    case Tie::contract: return "contract";
    case Tie::authored: return "authored";
    case Tie::released: return "released";
    case Tie::signal: return "signal";
    case Tie::rail: return "rail";
    case Tie::shared: return "shared";
    case Tie::bridge: return "bridge";
    case Tie::path: return "path";
    case Tie::unattached: return "unattached";
    case Tie::none: break;
    }
    return "none";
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
    const auto upper_of = [](const std::string& text) {
        std::string out;
        out.reserve(text.size());
        for (const char ch : text)
            out.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(ch))));
        return out;
    };
    std::vector<std::string> uppers(problem.nets.size());
    std::map<std::string, std::size_t> by_upper;
    for (std::size_t net = 0; net < problem.nets.size(); ++net) {
        if (problem.nets[net].category != Category::signal) continue;
        uppers[net] = upper_of(problem.nets[net].name);
        by_upper.emplace(uppers[net], net);
    }
    std::vector<char> paired(problem.nets.size(), 0);
    std::vector<std::pair<std::size_t, std::size_t>> pairs;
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
    return pairs;
}

std::vector<DiffPassiveCouple> diff_pair_passive_couples(const Problem& problem) {
    const auto pairs = diff_pair_nets(problem);
    std::map<std::size_t, std::size_t> mate_of;
    for (const auto& [net_p, net_n] : pairs) {
        mate_of[net_p] = net_n;
        mate_of[net_n] = net_p;
    }
    struct Cand {
        std::size_t part = 0;
        std::size_t pad = 0;
        std::size_t other_net = 0;
    };
    struct Bucket {
        std::vector<Cand> p_cands, n_cands;
    };
    std::vector<DiffPassiveCouple> couples;
    std::vector<std::pair<std::size_t, std::size_t>> seen_couples;
    for (const auto& [net_p, net_n] : pairs) {
        std::map<std::tuple<PartClass, std::string, std::size_t>, Bucket> grouped;
        const auto collect = [&](std::size_t sig_net, std::size_t mate_net, bool is_p) {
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
                Bucket& bucket = grouped[{*item.part_class, item.group, other_key}];
                (is_p ? bucket.p_cands : bucket.n_cands).push_back({p, pad, other_net});
            }
        };
        collect(net_p, net_n, true);
        collect(net_n, net_p, false);
        for (const auto& [key, bucket] : grouped) {
            if (bucket.p_cands.size() != 1 || bucket.n_cands.size() != 1) continue;
            const Cand& cp = bucket.p_cands.front();
            const Cand& cn = bucket.n_cands.front();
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

void derive_ownership(Problem& problem, const Placement& placement, const HoldPolicy& policy, const Intent& intent) {
    const std::size_t count = problem.parts.size();
    problem.ownership.assign(count, {});
    problem.constraints.soft_gaps.clear();
    auto& gaps = problem.constraints.pad_gaps;
    gaps.erase(std::remove_if(gaps.begin(), gaps.end(), [](const PadGap& rule) { return rule.derived; }), gaps.end());
    std::vector<std::optional<std::size_t>> contracted(count);
    for (const auto& rule : gaps)
        if (rule.sense == Sense::at_most && !contracted[rule.member]) contracted[rule.member] = rule.anchor;
    for (const auto& rule : problem.constraints.nearest_gaps)
        for (const std::size_t member : rule.members)
            if (!contracted[member]) contracted[member] = rule.anchor;
    std::vector<const Claim*> claimed(count, nullptr);
    for (const auto& claim : intent.claims) {
        if (claim.part >= count || claim.owner >= count) throw LayoutError("layout: an ownership claim names a part outside the problem");
        if (claimed[claim.part]) throw LayoutError("layout: " + problem.parts[claim.part].reference + " is claimed twice");
        claimed[claim.part] = &claim;
    }
    std::vector<bool> released(count, false);
    for (const std::size_t part : intent.released) {
        if (part >= count) throw LayoutError("layout: a released part lies outside the problem");
        released[part] = true;
    }
    const auto small = [&](std::size_t part) { return problem.parts[part].fanout_pins <= 2; };
    const auto peers = [&](std::size_t part, Category category, bool same_group) {
        std::vector<std::pair<std::size_t, int>> found;
        for (const int net : problem.parts[part].pad_nets) {
            if (net == no_net || problem.nets[static_cast<std::size_t>(net)].category != category) continue;
            for (const auto& pin : problem.nets[static_cast<std::size_t>(net)].pins) {
                if (pin.part == part || small(pin.part)) continue;
                if (same_group && problem.parts[pin.part].group != problem.parts[part].group) continue;
                if (std::none_of(found.begin(), found.end(), [&](const auto& item) { return item.first == pin.part; }))
                    found.emplace_back(pin.part, net);
            }
        }
        return found;
    };
    const auto shared_names = [&](std::size_t owner, int net) {
        const Footprint& footprint = problem.footprints[problem.parts[owner].footprint];
        std::vector<std::size_t> names;
        for (std::size_t pad = 0; pad < footprint.top.pads.size(); ++pad) {
            if (problem.parts[owner].pad_nets[pad] != net) continue;
            const auto name = std::find(footprint.top.names.begin(), footprint.top.names.end(), footprint.top.pads[pad].name);
            const auto slot = static_cast<std::size_t>(name - footprint.top.names.begin());
            if (std::find(names.begin(), names.end(), slot) == names.end()) names.push_back(slot);
        }
        return names;
    };
    const auto member_slots_for = [&](std::size_t member, std::size_t owner, const std::vector<std::size_t>& anchor_names) {
        const Variant& owner_var = problem.footprints[problem.parts[owner].footprint].top;
        const Variant& member_var = problem.footprints[problem.parts[member].footprint].top;
        std::vector<int> anchor_nets;
        for (std::size_t pad = 0; pad < owner_var.pads.size(); ++pad) {
            const int net = problem.parts[owner].pad_nets[pad];
            if (net == no_net) continue;
            if (!anchor_names.empty()) {
                const auto name = std::find(owner_var.names.begin(), owner_var.names.end(), owner_var.pads[pad].name);
                const auto slot = static_cast<std::size_t>(name - owner_var.names.begin());
                if (std::find(anchor_names.begin(), anchor_names.end(), slot) == anchor_names.end()) continue;
            }
            if (std::find(anchor_nets.begin(), anchor_nets.end(), net) == anchor_nets.end()) anchor_nets.push_back(net);
        }
        std::vector<std::size_t> slots;
        for (std::size_t pad = 0; pad < member_var.pads.size(); ++pad) {
            const int net = problem.parts[member].pad_nets[pad];
            if (net == no_net || std::find(anchor_nets.begin(), anchor_nets.end(), net) == anchor_nets.end()) continue;
            const auto name = std::find(member_var.names.begin(), member_var.names.end(), member_var.pads[pad].name);
            const auto slot = static_cast<std::size_t>(name - member_var.names.begin());
            if (std::find(slots.begin(), slots.end(), slot) == slots.end()) slots.push_back(slot);
        }
        return slots;
    };
    std::vector<PadGap> holds;
    const auto own = [&](std::size_t part, std::size_t owner, std::vector<std::size_t> names, Nm reach,
                         bool same_face = false, bool or_under = false, bool first = false,
                         LoopTier hot_tier = LoopTier::standard) {
        PadGap rule{owner, part, std::move(names), reach, Sense::at_most, "owner of " + problem.parts[part].reference,
                    true, false, reach, same_face, or_under, first};
        rule.member_names = member_slots_for(part, owner, rule.anchor_names);
        rule.hot_tier = hot_tier;
        problem.constraints.soft_gaps.push_back(rule);
        rule.source = "hold of " + problem.parts[part].reference;
        rule.derived = true;
        rule.limit = std::max(reach, pad_gap_length(problem, rule, placement)) + policy.hold_slack;
        holds.push_back(std::move(rule));
    };
    std::vector<char> on_path(count, 0);
    const Nm span = static_cast<Nm>(std::hypot(static_cast<double>(problem.board.width), static_cast<double>(problem.board.height)));
    for (const Claim& link : intent.paths) {
        if (link.part >= count || link.owner >= count || link.part == link.owner)
            throw LayoutError("layout: a heavy-current path link names a part outside the problem or ties a part to itself");
        const Part& member = problem.parts[link.part];
        if (member.fixed || member.connector || member.module)
            throw LayoutError("layout: the heavy-current path would move " + member.reference + ", which is fixed, a connector or the module");
        if (!on_path[link.part]) problem.ownership[link.part] = {Tie::path, link.owner};
        on_path[link.part] = 1;
        PadGap rule{link.owner, link.part, link.names, link.reach, Sense::at_most,
                    link.role + " from " + problem.parts[link.owner].reference + " to " + member.reference, true, false, link.reach,
                    link.same_face};
        rule.path = true;
        rule.member_names = link.part_names;
        rule.track = link.track;
        rule.hot_tier = link.hot_tier;
        problem.constraints.soft_gaps.push_back(rule);
        rule.source = "hold of " + rule.source;
        rule.derived = true;
        rule.limit = span;
        holds.push_back(std::move(rule));
    }
    const auto allows_face = [&](std::size_t part, Face face) {
        const Part& item = problem.parts[part];
        if (placement[part].face == face) return true;
        if (item.fixed || !problem.footprints[item.footprint].flippable) return false;
        if (face == Face::bottom && item.top_only) return false;
        return true;
    };
    const auto can_match_face = [&](std::size_t first, std::size_t second) {
        return (allows_face(first, Face::top) && allows_face(second, Face::top)) ||
               (allows_face(first, Face::bottom) && allows_face(second, Face::bottom));
    };
    const auto soft_tie = [&](std::size_t part, std::size_t anchor, std::vector<std::size_t> names, Nm reach,
                              bool same_face) {
        if (names.empty()) return;
        PadGap rule{anchor, part, std::move(names), reach, Sense::at_most, "loop of " + problem.parts[part].reference,
                    true, false, reach, same_face, false, false};
        rule.member_names = member_slots_for(part, anchor, rule.anchor_names);
        problem.constraints.soft_gaps.push_back(std::move(rule));
    };
    const auto local_ic_loop = [&](std::size_t part) -> std::optional<std::tuple<std::size_t, int, int>> {
        const Part& item = problem.parts[part];
        int net_a = no_net, net_b = no_net;
        if (item.part_class == PartClass::crystal) {
            std::vector<int> sig_nets;
            for (const int net : item.pad_nets) {
                if (net == no_net || problem.nets[static_cast<std::size_t>(net)].category != Category::signal) continue;
                if (std::find(sig_nets.begin(), sig_nets.end(), net) == sig_nets.end()) sig_nets.push_back(net);
            }
            if (sig_nets.size() != 2) return std::nullopt;
            net_a = sig_nets[0];
            net_b = sig_nets[1];
        } else if (item.part_class == PartClass::capacitor || item.part_class == PartClass::resistor) {
            if (item.pad_nets.size() != 2) return std::nullopt;
            net_a = item.pad_nets[0];
            net_b = item.pad_nets[1];
            if (net_a == no_net || net_b == no_net || net_a == net_b) return std::nullopt;
            if (problem.nets[static_cast<std::size_t>(net_a)].category != Category::signal ||
                problem.nets[static_cast<std::size_t>(net_b)].category != Category::signal)
                return std::nullopt;
        } else {
            return std::nullopt;
        }
        const Net& first_net = problem.nets[static_cast<std::size_t>(net_a)];
        const Net& second_net = problem.nets[static_cast<std::size_t>(net_b)];
        std::vector<std::size_t> shared_ics;
        for (const Pin& pin_a : first_net.pins) {
            const std::size_t ic = pin_a.part;
            if (ic == part || problem.parts[ic].part_class != PartClass::integrated_circuit ||
                problem.parts[ic].fanout_pins <= 2)
                continue;
            if (std::find(shared_ics.begin(), shared_ics.end(), ic) != shared_ics.end()) continue;
            const bool on_b = std::any_of(second_net.pins.begin(), second_net.pins.end(),
                                          [&](const Pin& pin_b) { return pin_b.part == ic; });
            if (on_b) shared_ics.push_back(ic);
        }
        if (claimed[part] && std::find(shared_ics.begin(), shared_ics.end(), claimed[part]->owner) != shared_ics.end())
            return std::make_tuple(claimed[part]->owner, net_a, net_b);
        if (contracted[part] && std::find(shared_ics.begin(), shared_ics.end(), *contracted[part]) != shared_ics.end())
            return std::make_tuple(*contracted[part], net_a, net_b);
        if (shared_ics.size() == 1) return std::make_tuple(shared_ics.front(), net_a, net_b);
        return std::nullopt;
    };
    std::map<int, std::pair<std::size_t, std::size_t>> crystal_signal_nets;
    for (std::size_t part = 0; part < count; ++part) {
        if (problem.parts[part].part_class != PartClass::crystal) continue;
        if (const auto loop = local_ic_loop(part)) {
            const auto [ic, net_a, net_b] = *loop;
            crystal_signal_nets.emplace(net_a, std::make_pair(part, ic));
            crystal_signal_nets.emplace(net_b, std::make_pair(part, ic));
        }
    }
    const auto crystal_load_cap = [&](std::size_t part) -> std::optional<std::tuple<std::size_t, std::size_t, int>> {
        const Part& item = problem.parts[part];
        if (item.part_class != PartClass::capacitor || item.pad_nets.size() != 2) return std::nullopt;
        const int n0 = item.pad_nets[0], n1 = item.pad_nets[1];
        if (n0 == no_net || n1 == no_net || n0 == n1) return std::nullopt;
        const bool p0 = problem.nets[static_cast<std::size_t>(n0)].category == Category::plane;
        const bool p1 = problem.nets[static_cast<std::size_t>(n1)].category == Category::plane;
        if (p0 == p1) return std::nullopt;
        const int sig_net = p0 ? n1 : n0;
        const auto found = crystal_signal_nets.find(sig_net);
        if (found == crystal_signal_nets.end()) return std::nullopt;
        return std::make_tuple(found->second.first, found->second.second, sig_net);
    };
    const auto is_multi_pin_anchor = [&](std::size_t candidate) {
        const Part& item = problem.parts[candidate];
        return item.fanout_pins > 2 || item.part_class == PartClass::integrated_circuit ||
               item.part_class == PartClass::transistor || item.part_class == PartClass::inductor;
    };
    const auto series_rc_partner =
        [&](std::size_t part) -> std::optional<std::tuple<std::size_t, int, Category, Category>> {
        const Part& item = problem.parts[part];
        if ((item.part_class != PartClass::capacitor && item.part_class != PartClass::resistor) ||
            item.pad_nets.size() != 2 || on_path[part])
            return std::nullopt;
        const int n0 = item.pad_nets[0], n1 = item.pad_nets[1];
        if (n0 == no_net || n1 == no_net || n0 == n1) return std::nullopt;
        const PartClass want_class =
            item.part_class == PartClass::capacitor ? PartClass::resistor : PartClass::capacitor;
        const std::array<std::pair<int, int>, 2> trials{std::make_pair(n0, n1), std::make_pair(n1, n0)};
        for (const auto& [mid_net, other_net] : trials) {
            const Net& mid = problem.nets[static_cast<std::size_t>(mid_net)];
            if (mid.category != Category::signal) continue;
            std::vector<std::size_t> nodes;
            for (const Pin& pin : mid.pins) {
                if (problem.parts[pin.part].part_class == PartClass::test_point) continue;
                if (std::find(nodes.begin(), nodes.end(), pin.part) == nodes.end()) nodes.push_back(pin.part);
            }
            if (nodes.size() != 2) continue;
            const std::size_t partner = nodes[0] == part ? nodes[1] : nodes[0];
            if (partner == part || on_path[partner]) continue;
            const Part& mate = problem.parts[partner];
            if (mate.part_class != want_class || mate.pad_nets.size() != 2) continue;
            const int a_other = mate.pad_nets[0] == mid_net ? mate.pad_nets[1] : mate.pad_nets[0];
            if (a_other == no_net || a_other == mid_net) continue;
            const Net& a_net = problem.nets[static_cast<std::size_t>(a_other)];
            if (a_net.category == Category::plane) continue;
            const bool reaches_anchor = std::any_of(a_net.pins.begin(), a_net.pins.end(), [&](const Pin& pin) {
                return pin.part != partner && pin.part != part && is_multi_pin_anchor(pin.part);
            });
            if (!reaches_anchor) continue;
            const Net& b_net = problem.nets[static_cast<std::size_t>(other_net)];
            const Category other_cat = b_net.category;
            bool valid_other = other_cat == Category::plane || other_cat == Category::power;
            if (!valid_other && other_cat == Category::signal) {
                std::optional<std::size_t> a_owner;
                if (claimed[partner]) {
                    a_owner = claimed[partner]->owner;
                } else if (contracted[partner]) {
                    a_owner = *contracted[partner];
                } else {
                    std::vector<std::size_t> ics;
                    for (const Pin& pin : a_net.pins) {
                        if (pin.part == partner || pin.part == part) continue;
                        if (problem.parts[pin.part].part_class == PartClass::integrated_circuit &&
                            problem.parts[pin.part].fanout_pins > 2 &&
                            std::find(ics.begin(), ics.end(), pin.part) == ics.end())
                            ics.push_back(pin.part);
                    }
                    if (ics.size() == 1) a_owner = ics.front();
                }
                if (a_owner) {
                    valid_other = std::any_of(b_net.pins.begin(), b_net.pins.end(),
                                              [&](const Pin& pin) { return pin.part == *a_owner; });
                }
            }
            if (!valid_other) continue;
            return std::make_tuple(partner, mid_net, other_cat, a_net.category);
        }
        return std::nullopt;
    };
    const Nm default_loop_reach = policy.local_loop_reach > 0
                                      ? (policy.owner_reach > 0 ? std::min(policy.owner_reach, policy.local_loop_reach)
                                                                : policy.local_loop_reach)
                                      : policy.owner_reach;
    std::vector<char> diff_net(problem.nets.size(), 0);
    for (const auto& [net_p, net_n] : diff_pair_nets(problem)) {
        diff_net[net_p] = 1;
        diff_net[net_n] = 1;
    }
    struct DividerNode {
        std::size_t ic = 0;
        int net = no_net;
        std::vector<std::size_t> members;
    };
    std::vector<DividerNode> divider_nodes;
    std::vector<std::optional<std::size_t>> divider_of(count);
    const std::size_t max_div_degree = static_cast<std::size_t>(constants::divider_max_degree.value);
    for (std::size_t net = 0; net < problem.nets.size(); ++net) {
        if (problem.nets[net].category != Category::signal || diff_net[net]) continue;
        std::vector<std::size_t> unique;
        for (const Pin& pin : problem.nets[net].pins) {
            if (problem.parts[pin.part].part_class == PartClass::test_point) continue;
            if (std::find(unique.begin(), unique.end(), pin.part) == unique.end()) unique.push_back(pin.part);
        }
        if (unique.size() <= 2 || unique.size() > max_div_degree) continue;
        bool valid = true;
        std::vector<std::size_t> ics;
        std::vector<std::size_t> members;
        for (const std::size_t p : unique) {
            const Part& item = problem.parts[p];
            if (item.connector || item.module || item.part_class == PartClass::connector ||
                item.part_class == PartClass::header || item.part_class == PartClass::module_connector ||
                item.part_class == PartClass::control_switch || item.part_class == PartClass::crystal ||
                item.part_class == PartClass::led) {
                valid = false;
                break;
            }
            if (item.part_class == PartClass::integrated_circuit && item.fanout_pins > 2) {
                ics.push_back(p);
            } else if ((item.part_class == PartClass::resistor || item.part_class == PartClass::capacitor) &&
                       item.pad_nets.size() == 2 && !on_path[p] && !item.fixed && !released[p]) {
                members.push_back(p);
            } else {
                valid = false;
                break;
            }
        }
        if (!valid || ics.size() != 1 || members.size() < 2) continue;
        const std::size_t ic = ics.front();
        if (shared_names(ic, static_cast<int>(net)).size() != 1) continue;
        for (const std::size_t member : members) {
            if ((claimed[member] && claimed[member]->owner != ic) ||
                (contracted[member] && *contracted[member] != ic) || divider_of[member]) {
                valid = false;
                break;
            }
        }
        if (!valid) continue;
        std::sort(members.begin(), members.end());
        const std::size_t node_id = divider_nodes.size();
        for (const std::size_t member : members) divider_of[member] = node_id;
        divider_nodes.push_back({ic, static_cast<int>(net), std::move(members)});
    }
    std::vector<char> regulator_ic(count, 0);
    for (const Claim& claim : intent.claims)
        if (claim.owner < count && (problem.parts[claim.part].field_source || claim.role == "switching"))
            regulator_ic[claim.owner] = 1;
    for (const PadGap& rule : gaps)
        if (rule.anchor < count && rule.member < count && problem.parts[rule.member].field_source)
            regulator_ic[rule.anchor] = 1;
    for (const Net& net : problem.nets) {
        if (net.category == Category::plane) continue;
        std::vector<std::size_t> sources;
        for (const Pin& pin : net.pins)
            if (problem.parts[pin.part].field_source &&
                std::find(sources.begin(), sources.end(), pin.part) == sources.end())
                sources.push_back(pin.part);
        if (sources.empty()) continue;
        for (const Pin& pin : net.pins) {
            const Part& item = problem.parts[pin.part];
            if (item.part_class != PartClass::integrated_circuit || item.fanout_pins <= 2) continue;
            if (std::any_of(sources.begin(), sources.end(), [&](std::size_t src) {
                    return problem.parts[src].group == item.group;
                }))
                regulator_ic[pin.part] = 1;
        }
    }
    for (const DividerNode& div : divider_nodes) {
        if (!regulator_ic[div.ic]) continue;
        for (const std::size_t member : div.members)
            if (!problem.parts[member].field_source) problem.parts[member].field_sensitive = true;
    }
    struct GateDriveNode {
        std::size_t ic = 0, fet = 0;
        int ic_net = no_net, fet_net = no_net;
        std::vector<std::size_t> members;
    };
    std::vector<GateDriveNode> gate_drive_nodes;
    std::vector<std::optional<std::size_t>> gate_drive_of(count);
    const auto gate_disqualifies = [&](const Part& item) {
        return item.connector || item.module || item.part_class == PartClass::connector ||
               item.part_class == PartClass::header || item.part_class == PartClass::module_connector ||
               item.part_class == PartClass::control_switch || item.part_class == PartClass::crystal ||
               item.part_class == PartClass::led;
    };
    for (std::size_t net = 0; net < problem.nets.size(); ++net) {
        if (problem.nets[net].category != Category::signal || diff_net[net]) continue;
        std::vector<std::size_t> unique;
        for (const Pin& pin : problem.nets[net].pins) {
            if (problem.parts[pin.part].part_class == PartClass::test_point) continue;
            if (std::find(unique.begin(), unique.end(), pin.part) == unique.end()) unique.push_back(pin.part);
        }
        if (unique.size() <= 2 || unique.size() > max_div_degree) continue;
        bool valid = true;
        std::vector<std::size_t> ics, fets, members;
        for (const std::size_t p : unique) {
            const Part& item = problem.parts[p];
            if (gate_disqualifies(item)) {
                valid = false;
                break;
            }
            if (item.part_class == PartClass::integrated_circuit && item.fanout_pins > 2) {
                ics.push_back(p);
            } else if (item.part_class == PartClass::transistor) {
                fets.push_back(p);
            } else if ((item.part_class == PartClass::resistor || item.part_class == PartClass::diode) &&
                       item.pad_nets.size() == 2 && !on_path[p] && !item.fixed && !released[p]) {
                members.push_back(p);
            } else {
                valid = false;
                break;
            }
        }
        if (!valid || ics.size() != 1 || fets.size() != 1 || members.empty()) continue;
        const std::size_t ic = ics.front(), fet = fets.front();
        if (shared_names(ic, static_cast<int>(net)).empty() || shared_names(fet, static_cast<int>(net)).empty())
            continue;
        std::vector<std::size_t> eligible;
        for (const std::size_t member : members)
            if (!divider_of[member] && !gate_drive_of[member]) eligible.push_back(member);
        if (eligible.empty()) continue;
        std::sort(eligible.begin(), eligible.end());
        const std::size_t node_id = gate_drive_nodes.size();
        for (const std::size_t member : eligible) gate_drive_of[member] = node_id;
        gate_drive_nodes.push_back({ic, fet, static_cast<int>(net), static_cast<int>(net), std::move(eligible)});
    }
    const auto scan_gate_endpoint = [&](int net) -> std::tuple<bool, std::vector<std::size_t>, std::vector<std::size_t>> {
        if (net == no_net || problem.nets[static_cast<std::size_t>(net)].category != Category::signal ||
            diff_net[static_cast<std::size_t>(net)])
            return {false, {}, {}};
        std::vector<std::size_t> unique;
        for (const Pin& pin : problem.nets[static_cast<std::size_t>(net)].pins) {
            if (problem.parts[pin.part].part_class == PartClass::test_point) continue;
            if (std::find(unique.begin(), unique.end(), pin.part) == unique.end()) unique.push_back(pin.part);
        }
        if (unique.size() < 2 || unique.size() > max_div_degree) return {false, {}, {}};
        std::vector<std::size_t> ics, fets;
        for (const std::size_t p : unique) {
            const Part& item = problem.parts[p];
            if (gate_disqualifies(item)) return {false, {}, {}};
            if (item.part_class == PartClass::integrated_circuit && item.fanout_pins > 2) {
                ics.push_back(p);
            } else if (item.part_class == PartClass::transistor) {
                fets.push_back(p);
            } else if ((item.part_class == PartClass::resistor || item.part_class == PartClass::diode ||
                        item.part_class == PartClass::capacitor) &&
                       item.pad_nets.size() == 2) {
            } else {
                return {false, {}, {}};
            }
        }
        return {true, std::move(ics), std::move(fets)};
    };
    for (std::size_t part = 0; part < count; ++part) {
        const Part& item = problem.parts[part];
        if ((item.part_class != PartClass::resistor && item.part_class != PartClass::diode) ||
            item.pad_nets.size() != 2 || on_path[part] || item.fixed || released[part] || divider_of[part] ||
            gate_drive_of[part])
            continue;
        const int n0 = item.pad_nets[0], n1 = item.pad_nets[1];
        if (n0 == no_net || n1 == no_net || n0 == n1) continue;
        const auto [ok0, ics0, fets0] = scan_gate_endpoint(n0);
        const auto [ok1, ics1, fets1] = scan_gate_endpoint(n1);
        if (!ok0 || !ok1) continue;
        std::size_t ic = count, fet = count;
        int ic_net = no_net, fet_net = no_net;
        if (ics0.size() == 1 && fets0.empty() && fets1.size() == 1 && ics1.empty()) {
            ic = ics0.front();
            fet = fets1.front();
            ic_net = n0;
            fet_net = n1;
        } else if (ics1.size() == 1 && fets1.empty() && fets0.size() == 1 && ics0.empty()) {
            ic = ics1.front();
            fet = fets0.front();
            ic_net = n1;
            fet_net = n0;
        } else {
            continue;
        }
        if (shared_names(ic, ic_net).empty() || shared_names(fet, fet_net).empty()) continue;
        const std::size_t node_id = gate_drive_nodes.size();
        gate_drive_of[part] = node_id;
        gate_drive_nodes.push_back({ic, fet, ic_net, fet_net, {part}});
    }
    const auto field_source_on = [&](int net, std::size_t part) -> std::optional<std::size_t> {
        if (net == no_net || problem.parts[part].part_class != PartClass::capacitor) return std::nullopt;
        std::optional<std::size_t> found;
        const std::string& group = problem.parts[part].group;
        for (const Pin& pin : problem.nets[static_cast<std::size_t>(net)].pins) {
            if (pin.part == part) continue;
            const Part& candidate = problem.parts[pin.part];
            if (!candidate.field_source || candidate.group != group) continue;
            if (!found) found = pin.part;
            else if (*found != pin.part) return std::nullopt;
        }
        return found;
    };
    const auto emit_local_ic_loop = [&](std::size_t part, std::size_t ic, int net_a, int net_b, Nm loop_reach,
                                        bool match_face, bool first, LoopTier hot_tier) {
        const auto src_a = field_source_on(net_a, part);
        const auto src_b = field_source_on(net_b, part);
        if (src_a.has_value() != src_b.has_value()) {
            const int boot_net = src_a ? net_b : net_a;
            const int sw_net = src_a ? net_a : net_b;
            const std::size_t ind = src_a ? *src_a : *src_b;
            const Nm sw_reach = claimed[part] ? std::max(loop_reach, claimed[part]->reach)
                                              : std::max(loop_reach, policy.owner_reach);
            own(part, ic, shared_names(ic, boot_net), loop_reach, match_face, false, first, hot_tier);
            own(part, ic, shared_names(ic, sw_net), sw_reach, match_face, false, false, hot_tier);
            soft_tie(part, ind, shared_names(ind, sw_net), sw_reach, can_match_face(part, ind));
            return;
        }
        own(part, ic, shared_names(ic, net_a), loop_reach, match_face, false, first, hot_tier);
        own(part, ic, shared_names(ic, net_b), loop_reach, match_face, false, false, hot_tier);
    };
    for (std::size_t part = 0; part < count; ++part) {
        if (problem.parts[part].fixed || problem.parts[part].connector) continue;
        Ownership& entry = problem.ownership[part];
        if (on_path[part]) continue;
        if (claimed[part]) {
            entry = {Tie::authored, claimed[part]->owner};
            if (const auto loop = local_ic_loop(part); loop && std::get<0>(*loop) == claimed[part]->owner) {
                const auto [ic, net_a, net_b] = *loop;
                const Nm loop_reach = policy.local_loop_reach > 0
                                          ? std::min(claimed[part]->reach, policy.local_loop_reach)
                                          : claimed[part]->reach;
                const bool match_face = claimed[part]->same_face || can_match_face(part, ic);
                emit_local_ic_loop(part, ic, net_a, net_b, loop_reach, match_face, claimed[part]->first,
                                   claimed[part]->hot_tier);
                continue;
            }
            if (const auto load = crystal_load_cap(part)) {
                const auto [y, ic, xtal_net] = *load;
                own(part, claimed[part]->owner, claimed[part]->names, claimed[part]->reach, claimed[part]->same_face,
                    claimed[part]->or_under, claimed[part]->first, claimed[part]->hot_tier);
                if (claimed[part]->owner == ic || claimed[part]->owner == y) {
                    const std::size_t other = claimed[part]->owner == ic ? y : ic;
                    const Nm loop_reach = policy.local_loop_reach > 0
                                              ? std::min(claimed[part]->reach, policy.local_loop_reach)
                                              : claimed[part]->reach;
                    soft_tie(part, other, shared_names(other, xtal_net), loop_reach, can_match_face(part, other));
                }
                continue;
            }
            if (divider_of[part] && divider_nodes[*divider_of[part]].ic == claimed[part]->owner) {
                const DividerNode& div = divider_nodes[*divider_of[part]];
                const Nm div_reach = default_loop_reach > 0
                                         ? std::min(claimed[part]->reach, default_loop_reach)
                                         : claimed[part]->reach;
                const bool match_face = claimed[part]->same_face || can_match_face(part, div.ic);
                own(part, div.ic, shared_names(div.ic, div.net), div_reach, match_face, false, claimed[part]->first,
                    claimed[part]->hot_tier);
                continue;
            }
            if (gate_drive_of[part]) {
                const GateDriveNode& gate = gate_drive_nodes[*gate_drive_of[part]];
                if (claimed[part]->owner == gate.ic || claimed[part]->owner == gate.fet) {
                    const Nm gate_reach = default_loop_reach > 0
                                              ? std::min(claimed[part]->reach, default_loop_reach)
                                              : claimed[part]->reach;
                    const int owner_net = claimed[part]->owner == gate.ic ? gate.ic_net : gate.fet_net;
                    const bool match_face = claimed[part]->same_face || can_match_face(part, claimed[part]->owner);
                    own(part, claimed[part]->owner, shared_names(claimed[part]->owner, owner_net), gate_reach,
                        match_face, false, claimed[part]->first, claimed[part]->hot_tier);
                    continue;
                }
            }
            if (const auto rc = series_rc_partner(part)) {
                const auto [partner, mid_net, other_cat, a_other_cat] = *rc;
                if (claimed[part]->owner == partner) {
                    const Nm rc_reach = policy.local_loop_reach > 0
                                            ? std::min(claimed[part]->reach, policy.local_loop_reach)
                                            : claimed[part]->reach;
                    own(part, claimed[part]->owner, claimed[part]->names, rc_reach,
                        claimed[part]->same_face || can_match_face(part, partner), claimed[part]->or_under,
                        claimed[part]->first, claimed[part]->hot_tier);
                    continue;
                }
                own(part, claimed[part]->owner, claimed[part]->names, claimed[part]->reach, claimed[part]->same_face,
                    claimed[part]->or_under, claimed[part]->first, claimed[part]->hot_tier);
                if (claimed[partner] && claimed[partner]->owner == claimed[part]->owner) {
                    const bool directed = (other_cat == Category::plane && a_other_cat != Category::plane) ||
                                          (other_cat == Category::power && a_other_cat == Category::signal) ||
                                          (other_cat == a_other_cat &&
                                           problem.parts[part].part_class == PartClass::capacitor);
                    if (directed)
                        soft_tie(part, partner, shared_names(partner, mid_net), default_loop_reach,
                                 can_match_face(part, partner));
                }
                continue;
            }
            own(part, claimed[part]->owner, claimed[part]->names, claimed[part]->reach, claimed[part]->same_face,
                claimed[part]->or_under, claimed[part]->first, claimed[part]->hot_tier);
            continue;
        }
        const auto crystal_loop = problem.parts[part].part_class == PartClass::crystal ? local_ic_loop(part) : std::nullopt;
        if (!small(part) && !crystal_loop) continue;
        if (contracted[part]) {
            entry = {Tie::contract, contracted[part]};
            if (const auto loop = local_ic_loop(part); loop && std::get<0>(*loop) == *contracted[part]) {
                const auto [ic, net_a, net_b] = *loop;
                const bool match_face = can_match_face(part, ic);
                emit_local_ic_loop(part, ic, net_a, net_b, default_loop_reach, match_face, false, LoopTier::standard);
            } else if (divider_of[part] && divider_nodes[*divider_of[part]].ic == *contracted[part]) {
                const DividerNode& div = divider_nodes[*divider_of[part]];
                own(part, div.ic, shared_names(div.ic, div.net), default_loop_reach, can_match_face(part, div.ic),
                    false, false);
            }
            continue;
        }
        if (released[part]) {
            entry.tie = Tie::released;
            continue;
        }
        if (const auto loop = local_ic_loop(part)) {
            const auto [ic, net_a, net_b] = *loop;
            entry = {Tie::signal, ic};
            const bool match_face = can_match_face(part, ic);
            emit_local_ic_loop(part, ic, net_a, net_b, default_loop_reach, match_face, false, LoopTier::standard);
            continue;
        }
        if (const auto load = crystal_load_cap(part)) {
            const auto [y, ic, xtal_net] = *load;
            entry = {Tie::signal, y};
            own(part, y, shared_names(y, xtal_net), default_loop_reach, can_match_face(part, y));
            soft_tie(part, ic, shared_names(ic, xtal_net), default_loop_reach, can_match_face(part, ic));
            continue;
        }
        if (divider_of[part]) {
            const DividerNode& div = divider_nodes[*divider_of[part]];
            entry = {Tie::signal, div.ic};
            own(part, div.ic, shared_names(div.ic, div.net), default_loop_reach, can_match_face(part, div.ic),
                false, false);
            continue;
        }
        if (gate_drive_of[part]) {
            const GateDriveNode& gate = gate_drive_nodes[*gate_drive_of[part]];
            entry = {Tie::signal, gate.ic};
            own(part, gate.ic, shared_names(gate.ic, gate.ic_net), default_loop_reach, can_match_face(part, gate.ic),
                false, false);
            continue;
        }
        const auto signal = peers(part, Category::signal, false);
        if (signal.size() == 1) {
            entry = {Tie::signal, signal.front().first};
            own(part, signal.front().first, shared_names(signal.front().first, signal.front().second), policy.owner_reach);
            continue;
        }
        if (signal.size() > 1) {
            entry.tie = Tie::bridge;
            for (const auto& [peer, net] : signal) {
                PadGap rule{peer, part, shared_names(peer, net), policy.owner_reach, Sense::at_most,
                            "tether of " + problem.parts[part].reference, false, true, policy.owner_reach};
                rule.member_names = shared_names(part, net);
                rule.limit = std::max(policy.owner_reach, pad_gap_length(problem, rule, placement)) + policy.tether_slack;
                holds.push_back(std::move(rule));
            }
            continue;
        }
        if (const auto rc = series_rc_partner(part)) {
            const auto [partner, mid_net, other_cat, a_other_cat] = *rc;
            if (other_cat == Category::plane || (other_cat == Category::power && a_other_cat == Category::signal)) {
                entry = {Tie::signal, partner};
                own(part, partner, shared_names(partner, mid_net), default_loop_reach, can_match_face(part, partner));
                continue;
            }
        }
        const auto rail = peers(part, Category::power, true);
        if (rail.empty()) {
            entry.tie = Tie::unattached;
            continue;
        }
        std::size_t nearest = 0;
        Nm best = std::numeric_limits<Nm>::max();
        for (std::size_t index = 0; index < rail.size(); ++index) {
            PadGap probe{rail[index].first, part, shared_names(rail[index].first, rail[index].second),
                         policy.owner_reach, Sense::at_most, {}, true, true, policy.owner_reach};
            probe.member_names = shared_names(part, rail[index].second);
            const Nm gap = pad_gap_length(problem, probe, placement);
            if (gap < best) {
                best = gap;
                nearest = index;
            }
        }
        entry = {rail.size() == 1 ? Tie::rail : Tie::shared, rail[nearest].first};
        own(part, rail[nearest].first, shared_names(rail[nearest].first, rail[nearest].second), policy.owner_reach);
    }
    for (const DividerNode& div : divider_nodes) {
        if (div.members.size() < 2) continue;
        const std::size_t lead = div.members.front();
        if (problem.ownership[lead].owner != div.ic) continue;
        const auto reach_of = [&](std::size_t member) {
            if (claimed[member])
                return default_loop_reach > 0 ? std::min(claimed[member]->reach, default_loop_reach)
                                              : claimed[member]->reach;
            return default_loop_reach;
        };
        const std::vector<std::size_t> lead_names = shared_names(lead, div.net);
        for (std::size_t index = 1; index < div.members.size(); ++index) {
            const std::size_t follower = div.members[index];
            if (problem.ownership[follower].owner != div.ic) continue;
            const Nm div_reach = std::min(reach_of(follower), reach_of(lead));
            soft_tie(follower, lead, lead_names, div_reach, can_match_face(follower, lead));
        }
    }
    const auto has_soft_tie = [&](std::size_t member, std::size_t anchor) {
        return std::any_of(problem.constraints.soft_gaps.begin(), problem.constraints.soft_gaps.end(),
                           [&](const PadGap& r) { return r.member == member && r.anchor == anchor && !r.path; });
    };
    for (const GateDriveNode& gate : gate_drive_nodes) {
        for (const std::size_t member : gate.members) {
            const Nm gate_reach = claimed[member]
                                      ? (default_loop_reach > 0 ? std::min(claimed[member]->reach, default_loop_reach)
                                                                : claimed[member]->reach)
                                      : default_loop_reach;
            if (!has_soft_tie(member, gate.ic))
                soft_tie(member, gate.ic, shared_names(gate.ic, gate.ic_net), gate_reach,
                         can_match_face(member, gate.ic));
            if (!has_soft_tie(member, gate.fet))
                soft_tie(member, gate.fet, shared_names(gate.fet, gate.fet_net), gate_reach,
                         can_match_face(member, gate.fet));
        }
    }
    const auto pad_name_slot = [&](std::size_t part, std::size_t pad) -> std::optional<std::size_t> {
        const Variant& var = problem.footprints[problem.parts[part].footprint].top;
        if (pad >= var.pads.size()) return std::nullopt;
        const auto name = std::find(var.names.begin(), var.names.end(), var.pads[pad].name);
        if (name == var.names.end()) return std::nullopt;
        return static_cast<std::size_t>(name - var.names.begin());
    };
    for (const DiffPassiveCouple& couple : diff_pair_passive_couples(problem)) {
        if (on_path[couple.first] || on_path[couple.second] || released[couple.first] || released[couple.second] ||
            divider_of[couple.first] || divider_of[couple.second] || gate_drive_of[couple.first] ||
            gate_drive_of[couple.second])
            continue;
        const Ownership& own_first = problem.ownership[couple.first];
        const Ownership& own_second = problem.ownership[couple.second];
        const bool same_owner = own_first.owner.has_value() && own_first.owner == own_second.owner;
        const bool both_bridge = own_first.tie == Tie::bridge && own_second.tie == Tie::bridge;
        if (!same_owner && !both_bridge) continue;
        if (has_soft_tie(couple.second, couple.first) || has_soft_tie(couple.first, couple.second)) continue;
        const auto lead_slot = pad_name_slot(couple.first, couple.first_pad);
        const auto foll_slot = pad_name_slot(couple.second, couple.second_pad);
        if (!lead_slot || !foll_slot) continue;
        Nm pair_reach = static_cast<Nm>(constants::diff_pair_passive_reach.value);
        if (claimed[couple.first] && claimed[couple.first]->reach > 0)
            pair_reach = std::min(pair_reach, claimed[couple.first]->reach);
        if (claimed[couple.second] && claimed[couple.second]->reach > 0)
            pair_reach = std::min(pair_reach, claimed[couple.second]->reach);
        const bool match_face = own_first.owner.has_value()
                                    ? can_match_face(couple.second, couple.first)
                                    : (placement[couple.first].face == placement[couple.second].face &&
                                       can_match_face(couple.second, couple.first));
        PadGap rule{couple.first, couple.second, {*lead_slot}, pair_reach, Sense::at_most,
                    "diff pair of " + problem.parts[couple.second].reference, true, false, pair_reach, match_face,
                    false, false};
        rule.member_names = {*foll_slot};
        problem.constraints.soft_gaps.push_back(std::move(rule));
    }
    gaps.insert(gaps.end(), holds.begin(), holds.end());
}
void tighten_holds(Problem& problem, const Placement& placement, const HoldPolicy& policy) {
    for (auto& rule : problem.constraints.pad_gaps) {
        if (!rule.derived || !rule.rigid) continue;
        rule.limit = std::min(rule.limit, std::max(rule.reach, pad_gap_length(problem, rule, placement)) + policy.hold_slack);
    }
}

std::optional<bool> mirrors_across_x(const Footprint& footprint) {
    const auto mirrored = [](Box box, bool across_x) {
        return across_x ? Box{-box.x1, box.y0, -box.x0, box.y1} : Box{box.x0, -box.y1, box.x1, -box.y0};
    };
    for (const bool across_x : {true, false}) {
        bool same = mirrored(footprint.top.gate_box, across_x) == footprint.bottom.gate_box &&
                    footprint.top.pads.size() == footprint.bottom.pads.size();
        for (std::size_t pad = 0; same && pad < footprint.top.pads.size(); ++pad)
            same = mirrored(footprint.top.pads[pad].box, across_x) == footprint.bottom.pads[pad].box;
        if (same) return across_x;
    }
    return std::nullopt;
}

bool pair_faced(const Problem& problem, const Board& board, std::size_t owner, const Pose& owner_pose,
                std::size_t member, const Pose& member_pose, bool or_under) {
    if (owner_pose.face == member_pose.face) return true;
    if (!or_under) return false;
    const bool body = rules::under_region(problem.parts[owner].module) == rules::UnderRegion::module_body &&
                      board.module_body.has_value();
    const Box region = body ? *board.module_body : gate_at(problem, owner, owner_pose);
    return overlaps(gate_at(problem, member, member_pose), region);
}

bool face_neutral(const Problem& problem, std::size_t part) {
    const std::vector<PadShape>& pads = problem.footprints[problem.parts[part].footprint].top.pads;
    return !pads.empty() && std::all_of(pads.begin(), pads.end(), [](const PadShape& pad) { return pad.through; });
}

std::vector<std::vector<std::size_t>> path_groups(const Problem& problem) {
    const std::size_t count = problem.parts.size();
    std::vector<std::size_t> root(count);
    for (std::size_t part = 0; part < count; ++part) root[part] = part;
    const auto find = [&](std::size_t part) {
        while (root[part] != part) part = root[part] = root[root[part]];
        return part;
    };
    std::vector<char> linked(count, 0);
    for (const PadGap& rule : problem.constraints.soft_gaps) {
        if (!rule.path) continue;
        linked[rule.anchor] = linked[rule.member] = 1;
        const std::size_t first = find(rule.anchor), second = find(rule.member);
        root[std::max(first, second)] = std::min(first, second);
    }
    std::map<std::size_t, std::vector<std::size_t>> groups;
    for (std::size_t part = 0; part < count; ++part)
        if (linked[part]) groups[find(part)].push_back(part);
    std::vector<std::vector<std::size_t>> out;
    for (auto& entry : groups) out.push_back(std::move(entry.second));
    return out;
}

Face path_face(const Problem& problem, const Placement& placement, const std::vector<std::size_t>& group) {
    std::map<Face, std::vector<std::string>> held;
    double top = 0, rear = 0;
    for (const std::size_t part : group) {
        if (face_neutral(problem, part)) continue;
        const Part& item = problem.parts[part];
        const Face face = placement[part].face;
        if (item.fixed || item.connector || item.module) held[face].push_back(item.reference + " (fixed in place)");
        else if (item.top_only) held[Face::top].push_back(item.reference + " (top only)");
        else if (!problem.footprints[item.footprint].flippable) held[face].push_back(item.reference + " (no footprint for the other face)");
        const Box gate = gate_at(problem, part, placement[part]);
        (face == Face::top ? top : rear) += static_cast<double>(gate.width()) * static_cast<double>(gate.height());
    }
    if (held.size() > 1) {
        std::string named;
        for (const auto& [face, parts] : held)
            for (const std::string& part : parts) named += (named.empty() ? "" : ", ") + part + (face == Face::top ? " on top" : " on the rear");
        throw LayoutError("layout: a heavy-current path has surface-mount parts held to both faces, so it cannot lie on one: " + named);
    }
    if (!held.empty()) return held.begin()->first;
    return rear > top ? Face::bottom : Face::top;
}

Box hull_at(const Problem& problem, const Placement& placement, const std::vector<std::size_t>& parts) {
    Box hull = gate_at(problem, parts.front(), placement[parts.front()]);
    for (const std::size_t part : parts) hull = united(hull, gate_at(problem, part, placement[part]));
    return hull;
}

Box pour_box(const PourRule& rule, const Pose& owner, const Board& board) {
    const Box4 plane = ground_plane_box(to_mm(board.origin.x), to_mm(board.origin.y), to_mm(board.width),
                                        to_mm(board.height), rule.edge_back);
    const Box4 extent = thermal_pour_extent({rule.local[0], rule.local[1], rule.local[2], rule.local[3]}, owner.face == Face::bottom,
                                            degrees_of(owner.turn), to_mm(owner.at.x), to_mm(owner.at.y), plane);
    return {nearest_nm(extent.x0), nearest_nm(extent.y0), nearest_nm(extent.x1), nearest_nm(extent.y1)};
}

Box gate_at(const Problem& problem, std::size_t part, const Pose& pose) {
    return placed(problem.footprints[problem.parts[part].footprint].on(pose.face).gate_box, pose.at, pose.turn);
}

Box body_at(const Problem& problem, std::size_t part, const Pose& pose) {
    return placed(problem.footprints[problem.parts[part].footprint].on(pose.face).body_box, pose.at, pose.turn);
}

Point corner_site(const Board& board, const CornerRule& rule) {
    const auto snapped = [&](Nm value) {
        if (rule.grid <= 0) return value;
        const Nm below = value / rule.grid - (value % rule.grid < 0 ? 1 : 0);
        const Nm rest = value - below * rule.grid;
        const bool up = 2 * rest > rule.grid || (2 * rest == rule.grid && below % 2 != 0);
        return (below + (up ? 1 : 0)) * rule.grid;
    };
    return {snapped((rule.east ? board.origin.x + board.width : board.origin.x) + rule.inset.x),
            snapped((rule.south ? board.origin.y + board.height : board.origin.y) + rule.inset.y)};
}

void validate(const Problem& problem, const Placement& placement) {
    if (placement.size() != problem.parts.size())
        throw LayoutError("layout: placement size differs from the part count");
    if (problem.board.width <= 0 || problem.board.height <= 0)
        throw LayoutError("layout: board has no area");
    for (const auto& part : problem.parts) {
        if (part.footprint >= problem.footprints.size())
            throw LayoutError("layout: part " + part.reference + " names no footprint");
        const Footprint& footprint = problem.footprints[part.footprint];
        if (part.pad_nets.size() != footprint.top.pads.size() ||
            part.pad_nets.size() != footprint.bottom.pads.size())
            throw LayoutError("layout: pad count of " + part.reference + " differs between variants");
        for (const int net : part.pad_nets)
            if (net != no_net && (net < 0 || static_cast<std::size_t>(net) >= problem.nets.size()))
                throw LayoutError("layout: part " + part.reference + " names no net");
        if (part.corner && !part.fixed)
            throw LayoutError("layout: corner part " + part.reference + " is not fixed");
    }
    for (const auto& reserve : problem.reserves)
        for (const std::size_t member : reserve.members)
            if (member >= problem.parts.size())
                throw LayoutError("layout: reserved field names an unknown part: " + reserve.source);
    const auto part_known = [&](std::size_t part) { return part < problem.parts.size(); };
    const auto names_known = [&](std::size_t part, const std::vector<std::size_t>& names) {
        const auto& known = problem.footprints[problem.parts[part].footprint].top.names;
        for (const std::size_t name : names)
            if (name >= known.size()) return false;
        return true;
    };
    for (const auto& footprint : problem.footprints)
        if (footprint.top.names != footprint.bottom.names)
            throw LayoutError("layout: pad names of " + footprint.key + " differ between variants");
    for (const auto& footprint : problem.footprints)
        for (const Variant* variant : {&footprint.top, &footprint.bottom})
            for (const auto& pad : variant->pads)
                if (pad.land && (!inside(pad.box, *pad.land) || !variant->pad_hull || !inside(*pad.land, *variant->pad_hull)))
                    throw LayoutError("layout: the drawn land of pad " + pad.name + " of " + footprint.key +
                                      " does not cover its pad or lies outside the pad extent of its footprint");
    for (const auto* rules : {&problem.constraints.pad_gaps, &problem.constraints.soft_gaps})
        for (const auto& rule : *rules)
            if (!part_known(rule.anchor) || !part_known(rule.member) || !names_known(rule.anchor, rule.anchor_names) ||
                !names_known(rule.member, rule.member_names))
                throw LayoutError("layout: pad-gap rule names an unknown part or pad: " + rule.source);
    for (const auto& rule : problem.constraints.nearest_gaps) {
        if (!part_known(rule.anchor) || rule.members.empty() || !names_known(rule.anchor, rule.anchor_names))
            throw LayoutError("layout: nearest-gap rule names an unknown part or pad: " + rule.source);
        for (const std::size_t member : rule.members)
            if (!part_known(member)) throw LayoutError("layout: nearest-gap rule names an unknown member: " + rule.source);
    }
    for (const auto& rule : problem.constraints.face_pairs)
        if (!part_known(rule.first) || !part_known(rule.second))
            throw LayoutError("layout: face rule names an unknown part: " + rule.source);
    for (const auto& rule : problem.constraints.net_orders) {
        const bool known = part_known(rule.anchor) && part_known(rule.lead) && rule.net != no_net &&
                           static_cast<std::size_t>(rule.net) < problem.nets.size() &&
                           std::all_of(rule.rivals.begin(), rule.rivals.end(), part_known);
        if (!known) throw LayoutError("layout: net order names an unknown part or net: " + rule.source);
    }
    for (const auto& net : problem.nets)
        for (const auto& pin : net.pins)
            if (pin.part >= problem.parts.size() ||
                pin.pad >= problem.parts[pin.part].pad_nets.size())
                throw LayoutError("layout: net " + net.name + " names no pad");
}

}
