#include "pcb_placement_moves_internal.hpp"

namespace schgen::pcb_placement::moves_detail {
namespace {

using PinList = std::vector<std::pair<std::string, std::string>>;

std::map<std::string, PinList> build_net_pins(const Placer& p) {
    std::map<std::string, PinList> net_pins;
    for (const auto& [key, n] : p.pin_net)
        if (!n.second.empty() && n.second.rfind("unconnected-", 0) != 0)
            net_pins[n.second].push_back(key);
    for (auto& [n, pins] : net_pins) {
        (void)n;
        std::sort(pins.begin(), pins.end());
    }
    return net_pins;
}

void collect_refit_nets(
    const Placer& p, const std::map<std::string, PinList>& net_pins,
    const std::set<std::string>& own, Engine& geometry_engine,
    std::map<std::string, PinList>& own_pins,
    std::map<std::string, std::vector<std::tuple<double, double, std::string>>>& foreign) {
    for (const auto& [net, pins] : net_pins) {
        PinList own_net;
        for (const auto& pr : pins)
            if (own.count(pr.first)) own_net.push_back(pr);
        if (own_net.empty()) continue;
        own_pins[net] = own_net;
        auto& ext = foreign[net];
        for (const auto& [r, pin] : pins) {
            if (own.count(r) || !p.pos.count(r) || !p.geometry.resolvable.count(r)) continue;
            const auto& pb = geometry_engine.pads(p.mod(r), normalize(p.rot(r)));
            auto b = std::find_if(pb.begin(), pb.end(),
                                  [name = pin](const auto& pad) { return pad.first == name; });
            if (b == pb.end()) continue;
            auto pt = p.pos.at(r);
            ext.emplace_back(
                placement_foreign_pad_precision3dp(pt.first + (b->second.x0 + b->second.x1) / 2, &p.ctx.quantization),
                placement_foreign_pad_precision3dp(pt.second + (b->second.y0 + b->second.y1) / 2, &p.ctx.quantization),
                p.ctx.by_ref.at(r).sheet);
        }
    }
}

bool recenter_and_check_som_target(const Placer& p, const std::string& sheet,
                                   const std::vector<std::string>& refs,
                                   FloorplanPoint centroid, PcbStageRefitPoses& poses) {
    auto courtyard_center = [&](bool trial) {
        PcbCheckModel model;
        model.origin_x = 0;
        model.origin_y = 0;
        for (const auto& r : refs) {
            PcbCheckInstance part;
            part.ref = r;
            part.mod = p.mod(r);
            part.side = p.side(r);
            const auto pose = trial ? poses.at(r)
                                    : std::make_tuple(p.pos.at(r).first, p.pos.at(r).second, p.rot(r));
            part.x = std::get<0>(pose);
            part.y = std::get<1>(pose);
            part.rotation = std::get<2>(pose);
            model.insts.push_back(std::move(part));
        }
        PcbCheckInput checked(std::move(model));
        std::vector<Box4> boxes;
        for (std::size_t k = 0; k < refs.size(); ++k)
            boxes.push_back(checked.courtyard_at(k));
        return boxes_span_center(boxes);
    };
    const auto before = courtyard_center(false), after = courtyard_center(true);
    for (auto& [r, pose] : poses) {
        (void)r;
        std::get<0>(pose) += before.first - after.first;
        std::get<1>(pose) += before.second - after.second;
    }
    const auto input = p.ctx.stage_input(sheet, p.geometry);
    const Engine engine(input);
    const auto outputs = engine.output_refs();
    std::vector<FloorplanPoint> all_points, output_points;
    for (const auto& [r, pose] : poses) {
        const FloorplanPoint point{std::get<0>(pose), std::get<1>(pose)};
        all_points.push_back(point);
        if (outputs.count(r)) output_points.push_back(point);
    }
    if (output_points.empty()) return false;
    const auto zone = points_centroid(all_points), output = points_centroid(output_points);
    return facing_align_dot(zone.first, zone.second, output.first, output.second,
                            centroid.first - zone.first, centroid.second - zone.second) > 0;
}

bool refit_passes_nonregression(const Placer& p, const PcbStageRefitPoses& poses) {
    const auto before = refit_fanout_geometry(p, nullptr);
    const auto after = refit_fanout_geometry(p, &poses);
    if (!refit_preserves_clearance(before, after, p.ctx.clearance)) return false;
    if (!refit_keeps_fields(p.ctx, p.geometry, p.pos, p.rotations, poses)) return false;
    if (!refit_preserves_fanout(before, after)) return false;
    const auto policy = pcb_emit_policy(p.ctx.in.floorplan.project);
    const auto thermal_before = plan_preferred_thermal_vias(before.model(), policy, &p.ctx.quantization);
    const auto thermal_after = plan_preferred_thermal_vias(after.model(), policy, &p.ctx.quantization);
    return preserves_preferred_thermal_vias(thermal_before, thermal_after);
}

}

void run_refit(Placer& p, ExecutionFailureReceipt* failure) {
    const auto net_pins = build_net_pins(p);
    PcbStageInput all;
    for (const auto& [r, key] : p.geometry.resolvable)
        all.footprints[r] = p.ctx.pool.at(key);
    Engine geometry_engine(all);
    for (const auto& [sheet, origin] : p.origins) {
        (void)origin;
        if (!p.ctx.wired.count(sheet) || !p.ctx.in.contracts.count(sheet)) continue;
        const auto& contract = p.ctx.in.contracts.at(sheet);
        auto downstream = text(optional(contract, "external"), "downstream");
        if (downstream.empty()) continue;
        std::vector<std::string> refs, down;
        for (const auto& r : p.geometry.refs_by_sheet[sheet])
            if (p.pos.count(r)) refs.push_back(r);
        std::sort(refs.begin(), refs.end());
        for (const auto& r : p.geometry.refs_by_sheet[downstream])
            if (p.pos.count(r)) down.push_back(r);
        const bool som_target = p.ctx.in.floorplan.compact_search && downstream == "@som";
        if (refs.empty() || (!som_target && down.empty()) ||
            std::any_of(refs.begin(), refs.end(),
                        [&](const auto& r) { return p.geometry.conn_rot.count(r); }))
            continue;
        std::vector<FloorplanPoint> dp;
        for (const auto& r : down) dp.push_back(p.pos.at(r));
        auto centroid = som_target
            ? FloorplanPoint{p.plan.som_x + p.plan.som.w / 2, p.plan.som_y + p.plan.som.h / 2}
            : points_centroid(dp);
        std::set<std::string> own(refs.begin(), refs.end());
        std::map<std::string, PinList> own_pins;
        std::map<std::string, std::vector<std::tuple<double, double, std::string>>> foreign;
        collect_refit_nets(p, net_pins, own, geometry_engine, own_pins, foreign);
        Offsets xy;
        for (const auto& r : refs) xy[r] = p.pos.at(r);
        auto result = refit_pcb_stage_facing_accounted(p.ctx.stage_input(sheet, p.geometry), xy,
                                                        p.rotations, centroid, own_pins, foreign, failure);
        merge_execution_counts(p.ctx.quantization, result.quantization_engagements, failure);
        p.out.placement_accounting.fallback_events.insert(
            p.out.placement_accounting.fallback_events.end(),
            result.fallback_events.begin(), result.fallback_events.end());
        p.out.fallback_events.insert(p.out.fallback_events.end(),
                                     result.fallback_events.begin(), result.fallback_events.end());
        if (som_target && result.poses &&
            !recenter_and_check_som_target(p, sheet, refs, centroid, *result.poses))
            continue;
        if (result.poses && !refit_passes_nonregression(p, *result.poses)) continue;
        if (result.poses)
            for (const auto& [r, pose] : *result.poses) {
                p.pos[r] = {std::get<0>(pose), std::get<1>(pose)};
                p.rotations[r] = std::get<2>(pose);
            }
    }
}

}
