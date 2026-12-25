#include "layout_problem_internal.hpp"

#include <algorithm>
#include <optional>
#include <tuple>
#include <utility>
#include <vector>

namespace schgen::layout::problem_detail {
namespace {

void mark_regulator_field_sensitive(OwnershipContext& ctx) {
    std::vector<char> regulator_ic(ctx.count, 0);
    for (const Claim& claim : ctx.intent.claims)
        if (claim.owner < ctx.count && (ctx.problem.parts[claim.part].field_source || claim.role == "switching"))
            regulator_ic[claim.owner] = 1;
    for (const PadGap& rule : ctx.problem.constraints.pad_gaps)
        if (rule.anchor < ctx.count && rule.member < ctx.count && ctx.problem.parts[rule.member].field_source)
            regulator_ic[rule.anchor] = 1;
    for (const Net& net : ctx.problem.nets) {
        if (net.category == Category::plane) continue;
        std::vector<std::size_t> sources;
        for (const Pin& pin : net.pins)
            if (ctx.problem.parts[pin.part].field_source &&
                std::find(sources.begin(), sources.end(), pin.part) == sources.end())
                sources.push_back(pin.part);
        if (sources.empty()) continue;
        for (const Pin& pin : net.pins) {
            const Part& item = ctx.problem.parts[pin.part];
            if (item.part_class != PartClass::integrated_circuit || item.fanout_pins <= 2) continue;
            if (std::any_of(sources.begin(), sources.end(), [&](std::size_t src) {
                    return ctx.problem.parts[src].group == item.group;
                }))
                regulator_ic[pin.part] = 1;
        }
    }
    for (const DividerNode& div : ctx.divider_nodes) {
        if (!regulator_ic[div.ic]) continue;
        for (const std::size_t member : div.members)
            if (!ctx.problem.parts[member].field_source) ctx.problem.parts[member].field_sensitive = true;
    }
}

std::tuple<bool, std::vector<std::size_t>, std::vector<std::size_t>>
scan_gate_endpoint(const OwnershipContext& ctx, int net, std::size_t max_div_degree) {
    if (net == no_net || ctx.problem.nets[static_cast<std::size_t>(net)].category != Category::signal ||
        ctx.diff_net[static_cast<std::size_t>(net)])
        return {false, {}, {}};
    const auto unique = unique_non_tp_parts(ctx.problem, static_cast<std::size_t>(net));
    if (unique.size() < 2 || unique.size() > max_div_degree) return {false, {}, {}};
    std::vector<std::size_t> ics, fets;
    for (const std::size_t p : unique) {
        const Part& item = ctx.problem.parts[p];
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
}

void build_same_net_gate_drive_nodes(OwnershipContext& ctx, std::size_t max_div_degree) {
    for (std::size_t net = 0; net < ctx.problem.nets.size(); ++net) {
        if (ctx.problem.nets[net].category != Category::signal || ctx.diff_net[net]) continue;
        const auto unique = unique_non_tp_parts(ctx.problem, net);
        if (unique.size() <= 2 || unique.size() > max_div_degree) continue;
        bool valid = true;
        std::vector<std::size_t> ics, fets, members;
        for (const std::size_t p : unique) {
            const Part& item = ctx.problem.parts[p];
            if (gate_disqualifies(item)) { valid = false; break; }
            if (item.part_class == PartClass::integrated_circuit && item.fanout_pins > 2) ics.push_back(p);
            else if (item.part_class == PartClass::transistor) fets.push_back(p);
            else if ((item.part_class == PartClass::resistor || item.part_class == PartClass::diode) &&
                     item.pad_nets.size() == 2 && !ctx.on_path[p] && !item.fixed && !ctx.released[p])
                members.push_back(p);
            else { valid = false; break; }
        }
        if (!valid || ics.size() != 1 || fets.size() != 1 || members.empty()) continue;
        const std::size_t ic = ics.front(), fet = fets.front();
        if (shared_names(ctx.problem, ic, static_cast<int>(net)).empty() ||
            shared_names(ctx.problem, fet, static_cast<int>(net)).empty())
            continue;
        std::vector<std::size_t> eligible;
        for (const std::size_t member : members)
            if (!ctx.divider_of[member] && !ctx.gate_drive_of[member]) eligible.push_back(member);
        if (eligible.empty()) continue;
        std::sort(eligible.begin(), eligible.end());
        const std::size_t node_id = ctx.gate_drive_nodes.size();
        for (const std::size_t member : eligible) ctx.gate_drive_of[member] = node_id;
        ctx.gate_drive_nodes.push_back({ic, fet, static_cast<int>(net), static_cast<int>(net), std::move(eligible)});
    }
}

void build_cross_net_gate_drive_nodes(OwnershipContext& ctx, std::size_t max_div_degree) {
    for (std::size_t part = 0; part < ctx.count; ++part) {
        const Part& item = ctx.problem.parts[part];
        if ((item.part_class != PartClass::resistor && item.part_class != PartClass::diode) ||
            item.pad_nets.size() != 2 || ctx.on_path[part] || item.fixed || ctx.released[part] ||
            ctx.divider_of[part] || ctx.gate_drive_of[part])
            continue;
        const int n0 = item.pad_nets[0], n1 = item.pad_nets[1];
        if (n0 == no_net || n1 == no_net || n0 == n1) continue;
        const auto [ok0, ics0, fets0] = scan_gate_endpoint(ctx, n0, max_div_degree);
        const auto [ok1, ics1, fets1] = scan_gate_endpoint(ctx, n1, max_div_degree);
        if (!ok0 || !ok1) continue;
        std::size_t ic = ctx.count, fet = ctx.count;
        int ic_net = no_net, fet_net = no_net;
        if (ics0.size() == 1 && fets0.empty() && fets1.size() == 1 && ics1.empty()) {
            ic = ics0.front(); fet = fets1.front(); ic_net = n0; fet_net = n1;
        } else if (ics1.size() == 1 && fets1.empty() && fets0.size() == 1 && ics0.empty()) {
            ic = ics1.front(); fet = fets0.front(); ic_net = n1; fet_net = n0;
        } else {
            continue;
        }
        if (shared_names(ctx.problem, ic, ic_net).empty() ||
            shared_names(ctx.problem, fet, fet_net).empty())
            continue;
        const std::size_t node_id = ctx.gate_drive_nodes.size();
        ctx.gate_drive_of[part] = node_id;
        ctx.gate_drive_nodes.push_back({ic, fet, ic_net, fet_net, {part}});
    }
}

}

void build_crystal_signal_nets(OwnershipContext& ctx) {
    for (std::size_t part = 0; part < ctx.count; ++part) {
        if (ctx.problem.parts[part].part_class != PartClass::crystal) continue;
        if (const auto loop = local_ic_loop(ctx, part)) {
            const auto [ic, net_a, net_b] = *loop;
            ctx.crystal_signal_nets.emplace(net_a, std::make_pair(part, ic));
            ctx.crystal_signal_nets.emplace(net_b, std::make_pair(part, ic));
        }
    }
}

void build_divider_nodes(OwnershipContext& ctx) {
    ctx.diff_net.assign(ctx.problem.nets.size(), 0);
    for (const auto& [net_p, net_n] : diff_pair_nets(ctx.problem)) {
        ctx.diff_net[net_p] = 1;
        ctx.diff_net[net_n] = 1;
    }
    ctx.divider_of.assign(ctx.count, std::nullopt);
    const std::size_t max_div_degree = static_cast<std::size_t>(constants::divider_max_degree.value);
    for (std::size_t net = 0; net < ctx.problem.nets.size(); ++net) {
        if (ctx.problem.nets[net].category != Category::signal || ctx.diff_net[net]) continue;
        const auto unique = unique_non_tp_parts(ctx.problem, net);
        if (unique.size() <= 2 || unique.size() > max_div_degree) continue;
        bool valid = true;
        std::vector<std::size_t> ics, members;
        for (const std::size_t p : unique) {
            const Part& item = ctx.problem.parts[p];
            if (gate_disqualifies(item)) { valid = false; break; }
            if (item.part_class == PartClass::integrated_circuit && item.fanout_pins > 2) {
                ics.push_back(p);
            } else if ((item.part_class == PartClass::resistor || item.part_class == PartClass::capacitor) &&
                       item.pad_nets.size() == 2 && !ctx.on_path[p] && !item.fixed && !ctx.released[p]) {
                members.push_back(p);
            } else {
                valid = false;
                break;
            }
        }
        if (!valid || ics.size() != 1 || members.size() < 2) continue;
        const std::size_t ic = ics.front();
        if (shared_names(ctx.problem, ic, static_cast<int>(net)).size() != 1) continue;
        for (const std::size_t member : members) {
            if ((ctx.claimed[member] && ctx.claimed[member]->owner != ic) ||
                (ctx.contracted[member] && *ctx.contracted[member] != ic) || ctx.divider_of[member]) {
                valid = false;
                break;
            }
        }
        if (!valid) continue;
        std::sort(members.begin(), members.end());
        const std::size_t node_id = ctx.divider_nodes.size();
        for (const std::size_t member : members) ctx.divider_of[member] = node_id;
        ctx.divider_nodes.push_back({ic, static_cast<int>(net), std::move(members)});
    }
    mark_regulator_field_sensitive(ctx);
}

void build_gate_drive_nodes(OwnershipContext& ctx) {
    ctx.gate_drive_of.assign(ctx.count, std::nullopt);
    const std::size_t max_div_degree = static_cast<std::size_t>(constants::divider_max_degree.value);
    build_same_net_gate_drive_nodes(ctx, max_div_degree);
    build_cross_net_gate_drive_nodes(ctx, max_div_degree);
}

}
