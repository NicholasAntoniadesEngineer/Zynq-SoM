#include "pcb_placement_moves_internal.hpp"

namespace schgen::pcb_placement::moves_detail {
namespace {

std::vector<std::set<std::string>> thermal_group_options(
    const Placer& p, const PcbCheckInput& before, const std::set<std::string>& locked,
    const std::string& ref, double dx, double dy) {
    std::vector<std::set<std::string>> options;
    if (!locked.count(ref) && evict_movable(p, ref)) options.push_back({ref});
    const auto contact = thermal_contact_group(p, before, ref, dx, dy, locked);
    if (contact.size() > 1) options.push_back(contact);
    const auto& sheet = p.ctx.by_ref.at(ref).sheet;
    const auto contract = p.ctx.in.contracts.find(sheet);
    const auto refs = p.ctx.board_refs.find(sheet);
    if (contract == p.ctx.in.contracts.end() || refs == p.ctx.board_refs.end()) return options;
    const auto* external = object_field(contract->second, "external");
    if (external && external->kind == JsonKind::Object && !external->object_value.empty() &&
        !p.ctx.wired.count(sheet))
        return options;
    PcbPadNets pad_nets;
    for (const auto& [pad, net] : p.pin_net) pad_nets.emplace(pad, net.second);
    const auto groups = contract_rigid_groups(contract->second, refs->second, {}, true, &pad_nets);
    if (!groups) return options;
    const auto offer = [&](std::set<std::string> group) {
        if (group.empty() || std::find(options.begin(), options.end(), group) != options.end()) return;
        if (std::all_of(group.begin(), group.end(), [&](const auto& r) {
                return p.pos.count(r) && evict_movable(p, r, true);
            }))
            options.push_back(std::move(group));
    };
    std::set<std::string> whole;
    for (const auto& group : *groups) {
        whole.insert(group.refs.begin(), group.refs.end());
        if (std::find(group.refs.begin(), group.refs.end(), ref) != group.refs.end())
            offer({group.refs.begin(), group.refs.end()});
    }
    offer(std::move(whole));
    if (!locked.count(ref)) offer({ref});
    return options;
}

std::size_t preferred_thermal_capacity(const std::vector<PreferredThermalField>& fields) {
    std::size_t total = 0;
    for (const auto& field : fields) total += field.sites.chosen.size();
    return total;
}

void emit_move_event(Placer& p, const std::string& name) {
    p.out.fallback_events.push_back(name);
    p.out.placement_accounting.fallback_events.push_back(name);
}

bool evaluate_thermal_contracts(const Placer& p, const PcbCheckInput& after,
                                const PcbPlacementGatePolicy& contracts,
                                std::string& reason) {
    auto model = after.model();
    if (!p.ctx.in.floorplan.project.daughter_mode)
        model.som_core = som_core_rect(p.plan.som_x, p.plan.som_y, p.plan.som.w, p.plan.som.h,
                                       kPageOriginMm, kPageOriginMm, .03);
    const PcbCheckInput checked(std::move(model));
    for (const auto& [sheet, result] : check_all_pcb_placement_contracts(checked, contracts))
        if (!result.ok) {
            reason = "contract:" + sheet;
            return false;
        }
    if (!check_pcb_placement_flow(checked, contracts, nullptr, &p.ctx.quantization).ok) {
        reason = "external_contract_flow";
        return false;
    }
    return true;
}

bool try_thermal_candidate_tick(
    Placer& p, const PcbCheckInput& before, const PcbEmitPolicy& policy,
    const std::vector<PreferredThermalField>& fields,
    const PcbPlacementGatePolicy& contracts, const EvictRows& owned_rows,
    const std::vector<Box4>& corridors, const std::string& move_ref,
    double move_dx, double move_dy, const std::set<std::string>& members,
    bool grouped, int tick) {
    const double dx = move_dx + (move_dx == 0 ? 0 : std::copysign(tick * .0001, move_dx));
    const double dy = move_dy + (move_dy == 0 ? 0 : std::copysign(tick * .0001, move_dy));
    PcbStageRefitPoses trial;
    for (const auto& ref : members) {
        const auto old = p.pos.at(ref);
        trial[ref] = {
            placement_evict_trial_precision4dp(old.first + dx, &p.ctx.quantization),
            placement_evict_trial_precision4dp(old.second + dy, &p.ctx.quantization),
            p.rot(ref)};
    }
    emit_move_event(p, "thermal_repair_trial");
    const auto after = refit_fanout_geometry(p, &trial);
    std::string reason;
    const auto report = [&](const std::string& outcome) {
        if (p.ctx.in.experiment && p.ctx.in.experiment->thermal_trial) {
            const auto& pose = trial.at(move_ref);
            p.ctx.in.experiment->thermal_trial(move_ref, std::get<0>(pose), std::get<1>(pose), outcome);
        }
    };
    bool legal = evict_legal(p, before, after, members, owned_rows, corridors, false, &reason,
                             MovementFrame::FinalFrameNonregression, grouped);
    if (legal && grouped) legal = evaluate_thermal_contracts(p, after, contracts, reason);
    if (legal) {
        const auto next = plan_preferred_thermal_vias(after.model(), policy, &p.ctx.quantization);
        if (preferred_thermal_capacity(next) > preferred_thermal_capacity(fields)) {
            for (const auto& [ref, pose] : trial)
                p.pos[ref] = {std::get<0>(pose), std::get<1>(pose)};
            emit_move_event(p, "thermal_repair_moved");
            report("accepted");
            return true;
        }
        reason = "no_capacity_improvement";
    }
    emit_move_event(p, "thermal_repair_rejected");
    report(reason);
    return false;
}

}

std::set<std::string> thermal_contact_group(const Placer& p, const PcbCheckInput& before,
                                            const std::string& ref, double dx, double dy,
                                            const std::set<std::string>& locked) {
    const auto index = evict_index(before);
    const bool daughter = p.ctx.in.floorplan.project.daughter_mode;
    const auto sheet = p.ctx.by_ref.count(ref) ? p.ctx.by_ref.at(ref).sheet : std::string{};
    const bool d_uncontracted = daughter && !sheet.empty() && !p.ctx.in.contracts.count(sheet);
    if (!index.count(ref) || locked.count(ref) || !evict_movable(p, ref, false, d_uncontracted)) return {};
    std::set<std::string> members{ref};
    const auto separation = [](Box4 a, Box4 b) {
        return std::max({a.x0 - b.x1, b.x0 - a.x1, a.y0 - b.y1, b.y0 - a.y1});
    };
    for (bool changed = true; changed;) {
        changed = false;
        const auto current = members;
        for (const auto& moving : current) {
            const auto i = index.at(moving);
            const auto& part = before.model().insts.at(i);
            const auto old = evict_box(before, i);
            const Box4 moved{old.x0 + dx, old.y0 + dy, old.x1 + dx, old.y1 + dy};
            for (const auto& [other, j] : index) {
                if (members.count(other)) continue;
                const auto& obstacle = before.model().insts.at(j);
                if (part.side != obstacle.side && !has_thru_pads_from_text(part.mod->bytes) &&
                    !has_thru_pads_from_text(obstacle.mod->bytes))
                    continue;
                const auto box = evict_box(before, j);
                if (separation(moved, box) >= std::min(p.ctx.clearance, separation(old, box))) continue;
                if (p.ctx.by_ref.at(other).sheet != sheet || locked.count(other) ||
                    !evict_movable(p, other, false, d_uncontracted))
                    return {};
                members.insert(other);
                changed = true;
            }
        }
    }
    return members;
}

void compact_recover_thermal(Placer& p) {
    const auto locked = independently_locked_owned_members(p);
    std::vector<Box4> corridors;
    for (const auto& [ref, connector] : p.som_refs) {
        (void)connector;
        if (p.pos.count(ref) && p.geometry.resolvable.count(ref))
            corridors.push_back(emitted_escape_corridor(p, ref));
    }
    const auto policy = pcb_emit_policy(p.ctx.in.floorplan.project);
    PcbPlacementGatePolicy contracts;
    contracts.contracts = p.ctx.in.contracts;
    contracts.ref_maps = p.ctx.board_refs;
    contracts.wired_sheets = p.ctx.wired;
    EvictRows owned_rows;
    for (const auto& [sheet, refs] : p.ctx.board_refs) {
        (void)refs;
        contracts.project_zones.insert(sheet);
    }
    for (const auto& [sheet, evidence] : p.ctx.in.owned_groups) {
        (void)sheet;
        for (const auto& row : owned_group_placements(*evidence))
            if (p.pos.count(row.owner)) owned_rows.push_back(row);
    }
    const auto entry = p.pos;
    try {
        for (;;) {
            const auto before = refit_fanout_geometry(p, nullptr);
            const auto fields = plan_preferred_thermal_vias(before.model(), policy, &p.ctx.quantization);
            bool accepted = false;
            for (const auto& move : thermal_pad_move_candidates(before.model(), policy, fields, &p.ctx.quantization)) {
                for (const auto& members : thermal_group_options(p, before, locked, move.ref, move.dx, move.dy)) {
                    const bool grouped = members.size() > 1 || !evict_movable(p, move.ref);
                    for (int tick : {0, 1}) {
                        if (try_thermal_candidate_tick(p, before, policy, fields, contracts, owned_rows,
                                                       corridors, move.ref, move.dx, move.dy, members, grouped, tick)) {
                            accepted = true;
                            break;
                        }
                    }
                    if (accepted) break;
                }
                if (accepted) break;
            }
            if (!accepted) break;
        }
    } catch (...) {
        p.pos = entry;
        throw;
    }
}

}
