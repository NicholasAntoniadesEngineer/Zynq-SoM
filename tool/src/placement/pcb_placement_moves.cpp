#include "pcb_placement_moves_internal.hpp"

namespace schgen::pcb_placement {
namespace {

struct L4Obstacles {
    std::vector<Box4> through;
    std::vector<Box4> corridors;
    std::map<std::string, Box4> bottom;
    moves_detail::SubjectMap subjects;
};

L4Obstacles collect_l4_obstacles(const Placer& p) {
    L4Obstacles obs;
    const double pc = p.ctx.clearance;
    for (const auto& [r, pt] : p.pos) {
        if (p.side(r) == "top" && p.geometry.resolvable.count(r) &&
            has_thru_pads_from_text(p.mod(r)->bytes))
            obs.through.push_back(grow_rect(p.box(r, pt), pc));
        if (p.side(r) == "bottom" && p.geometry.bbox_of.count(r)) {
            obs.bottom[r] = grow_rect(p.box(r, pt), pc / 2);
            if (p.geometry.resolvable.count(r) && p.ctx.by_ref.count(r) && p.pins(r) >= 3)
                obs.subjects[r] = {
                    p.ctx.by_ref.at(r).sheet,
                    grow_rect(p.box(r, pt), std::max(0., p.ctx.credit(need(p.pins(r))) - pc / 2))};
        }
    }
    auto offset = p.ctx.in.floorplan.module_offset.value_or(FloorplanPoint{
        p.ctx.in.floorplan.project.module_offset[0], p.ctx.in.floorplan.project.module_offset[1]});
    if (p.ctx.in.floorplan.compact_search || pc > .5 || offset.first || offset.second)
        for (const auto& [r, j] : p.som_refs) {
            (void)j;
            if (p.geometry.resolvable.count(r) && p.pos.count(r))
                obs.corridors.push_back(moves_detail::emitted_escape_corridor(p, r));
        }
    return obs;
}

double find_l4_shift(const Placer& p, const std::vector<std::string>& movers,
                     const std::vector<std::string>& all, const std::vector<Box4>& others,
                     const std::vector<Box4>& through, double ux, double uy,
                     double dist, double area) {
    const double pc = p.ctx.clearance;
    const auto thermal_policy = pcb_emit_policy(p.ctx.in.floorplan.project);
    const auto thermal_before = plan_preferred_thermal_vias(
        moves_detail::refit_fanout_geometry(p, nullptr).model(), thermal_policy, &p.ctx.quantization);
    for (int k = placement_l4_distance_trunc(std::min(dist, 40.), &p.ctx.quantization); k > 0; --k) {
        double shift = k;
        Offsets shifted;
        bool okay = true;
        for (const auto& r : movers) {
            auto old = p.pos.at(r);
            FloorplanPoint pt{old.first + ux * shift, old.second + uy * shift};
            auto b = p.box(r, pt);
            if (b.x0 < .6 || b.y0 < .6 || b.x1 > p.width - .6 || b.y1 > p.height - .6 ||
                moves_detail::hit(grow_rect(b, pc / 2), others) ||
                moves_detail::hit(grow_rect(b, pc / 2), through) ||
                p.field_clash(r, pt)) {
                okay = false;
                break;
            }
            shifted[r] = pt;
        }
        if (!okay) continue;
        std::vector<Box4> boxes;
        for (const auto& r : all)
            boxes.push_back(p.box(r, shifted.count(r) ? shifted.at(r) : p.pos.at(r)));
        auto b = boxes_union(boxes);
        if (!b) continue;
        if ((b->x1 - b->x0) * (b->y1 - b->y0) / area > 5) continue;
        if (!thermal_before.empty()) {
            PcbStageRefitPoses trial;
            for (const auto& [ref, xy] : shifted)
                trial[ref] = {placement_l4_pose_precision4dp(xy.first, &p.ctx.quantization),
                              placement_l4_pose_precision4dp(xy.second, &p.ctx.quantization), p.rot(ref)};
            const auto thermal_after = plan_preferred_thermal_vias(
                moves_detail::refit_fanout_geometry(p, &trial).model(), thermal_policy, &p.ctx.quantization);
            if (!preserves_preferred_thermal_vias(thermal_before, thermal_after)) continue;
        }
        return shift;
    }
    return 0;
}

std::optional<Box4> rotated_body_box(const Placer& p, const std::string& r) {
    if (!p.ctx.in.floorplan.project.daughter_mode || !p.mod(r)->body) return std::nullopt;
    const Box4& raw = *p.mod(r)->body;
    const double ang = p.rot(r);
    const std::array<std::pair<double, double>, 4> corners{
        turn_point(raw.x0, raw.y0, ang), turn_point(raw.x1, raw.y0, ang),
        turn_point(raw.x1, raw.y1, ang), turn_point(raw.x0, raw.y1, ang)};
    Box4 rotated{corners[0].first, corners[0].second, corners[0].first, corners[0].second};
    for (const auto& [cx, cy] : corners) {
        rotated.x0 = std::min(rotated.x0, cx);
        rotated.y0 = std::min(rotated.y0, cy);
        rotated.x1 = std::max(rotated.x1, cx);
        rotated.y1 = std::max(rotated.y1, cy);
    }
    return rotated;
}

std::vector<std::tuple<std::string, double, double>> build_reorder_local_pads(
    const Placer& p, const std::string& r) {
    std::vector<std::tuple<std::string, double, double>> pads;
    for (const auto& [name, type, x, y, angle, w, h] : p.mod(r)->pads) {
        (void)type;
        (void)angle;
        (void)w;
        (void)h;
        pads.emplace_back(name, x, y);
    }
    auto xy = inst_pad_xy(pads, 0, 0, p.rot(r), 3);
    std::vector<std::tuple<std::string, double, double>> unique;
    for (const auto& pt : xy) {
        auto found = std::find_if(unique.begin(), unique.end(),
                                  [&](const auto& q) { return std::get<0>(q) == std::get<0>(pt); });
        if (found == unique.end()) unique.push_back(pt);
        else *found = pt;
    }
    return unique;
}

}

void Placer::l4_pull() {
    const auto owned = moves_detail::independently_locked_owned_members(*this);
    const double pc = ctx.clearance;
    const auto center = FloorplanPoint{plan.som_x + plan.som.w / 2, plan.som_y + plan.som.h / 2};
    auto obs = collect_l4_obstacles(*this);
    for (const auto& [sheet, origin] : origins) {
        (void)origin;
        if (ctx.l4_exempt.count(sheet)) continue;
        std::vector<std::string> movers;
        for (const auto& [r, p] : geometry.bot_off[sheet]) {
            (void)p;
            if (!owned.count(r) && side(r) == "bottom" && pos.count(r) && !r.empty() &&
                (r[0] == 'R' || r[0] == 'C' || r[0] == 'L') && r.rfind("RJ", 0) != 0 &&
                r.rfind("LED", 0) != 0)
                movers.push_back(r);
        }
        if (movers.size() < 2) continue;
        std::vector<FloorplanPoint> points;
        for (const auto& r : movers) points.push_back(pos.at(r));
        auto c = points_centroid(points);
        double vx = center.first - c.first, vy = center.second - c.second,
               dist = hypot_xy(0, 0, vx, vy);
        if (dist < 1) continue;
        double ux = vx / dist, uy = vy / dist;
        std::set<std::string> moving(movers.begin(), movers.end());
        std::vector<Box4> others;
        for (const auto& [r, b] : obs.bottom) if (!moving.count(r)) others.push_back(b);
        others.insert(others.end(), obs.corridors.begin(), obs.corridors.end());
        for (const auto& [r, s] : obs.subjects)
            if (s.first != sheet && !moving.count(r)) others.push_back(s.second);
        std::vector<std::string> all;
        double area = 0;
        for (const auto* offsets : {&geometry.top_off[sheet], &geometry.bot_off[sheet]})
            for (const auto& [r, p] : *offsets) {
                (void)p;
                if (pos.count(r) && geometry.bbox_of.count(r)) {
                    all.push_back(r);
                    auto b = box(r, {0, 0});
                    area += (b.x1 - b.x0) * (b.y1 - b.y0);
                }
            }
        if (!area) area = 1;
        const double chosen = find_l4_shift(*this, movers, all, others, obs.through, ux, uy, dist, area);
        if (chosen > 0)
            for (const auto& r : movers) {
                auto p = pos.at(r);
                p = {placement_l4_pose_precision4dp(p.first + ux * chosen, &ctx.quantization),
                     placement_l4_pose_precision4dp(p.second + uy * chosen, &ctx.quantization)};
                pos[r] = p;
                obs.bottom[r] = grow_rect(box(r, p), pc / 2);
                auto s = obs.subjects.find(r);
                if (s != obs.subjects.end()) {
                    auto z = box(r, {0, 0});
                    double grow = (s->second.second.x1 - s->second.second.x0 - (z.x1 - z.x0)) / 2;
                    s->second.second = grow_rect(box(r, p), grow);
                }
            }
    }
}

void Placer::edge_seat() {
    for (const auto& [r, edge] : geometry.conn_edge) {
        if (!geometry.resolvable.count(r) || !pos.count(r)) continue;
        std::vector<std::tuple<std::string, double, double, double, double, double>> rows;
        for (const auto& [name, type, x, y, rotation, w, h] : mod(r)->pads) {
            (void)name;
            rows.emplace_back(type, x, y, rotation, w, h);
        }
        std::vector<Box4> boxes;
        for (const auto& [type, x0, y0, x1, y1] : pad_boxes_local(rows, rot(r))) {
            (void)type;
            boxes.push_back({x0, y0, x1, y1});
        }
        auto b = boxes_union(boxes);
        if (!b) continue;
        auto p = pos.at(r);
        const auto body = rotated_body_box(*this, r);
        if (edge == "N") {
            p.second = .4 - b->y0;
            if (body) p.second = std::max(p.second, -body->y0);
        } else if (edge == "S") {
            p.second = height - .4 - b->y1;
            if (body) p.second = std::min(p.second, height - body->y1);
        } else if (edge == "W") {
            p.first = .4 - b->x0;
            if (body) p.first = std::max(p.first, -body->x0);
        } else if (edge == "E") {
            p.first = width - .4 - b->x1;
            if (body) p.first = std::min(p.first, width - body->x1);
        }
        pos[r] = {placement_edge_seat_precision4dp(p.first, &ctx.quantization),
                  placement_edge_seat_precision4dp(p.second, &ctx.quantization)};
        grid_placed.insert(r);
    }
}

void Placer::refit(ExecutionFailureReceipt* failure) {
    moves_detail::run_refit(*this, failure);
}

void Placer::reorder() {
    const auto owned = moves_detail::independently_locked_owned_members(*this);
    std::vector<ReorderPos> poses;
    std::vector<std::tuple<std::string, std::vector<std::string>>> sheets, pad_names;
    std::vector<std::tuple<std::string, std::vector<std::tuple<std::string, double, double>>>> local;
    std::vector<ReorderMember> members;
    std::vector<std::tuple<std::string, double, double, double, double>> boxes;
    std::vector<std::tuple<std::string, std::string, std::string>> pn;
    std::vector<std::tuple<std::string, std::vector<std::pair<std::string, std::string>>>> nets;
    std::vector<std::string> resolved, skip, conn;
    for (const auto& [r, p] : pos) {
        poses.emplace_back(r, p.first, p.second);
        if (!geometry.resolvable.count(r)) continue;
        pad_names.emplace_back(r, pad_names_from_text(mod(r)->bytes));
        local.emplace_back(r, build_reorder_local_pads(*this, r));
    }
    for (const auto& [sheet, refs] : geometry.refs_by_sheet) {
        sheets.emplace_back(sheet, refs);
        for (const auto& r : refs)
            if (!owned.count(r) && pos.count(r) && geometry.resolvable.count(r))
                members.emplace_back(
                    r, side(r), mod(r)->source, rot(r),
                    is_cluster_passive(r, pins(r), {"RS", "RJ", "RN", "LED"}, {"R", "C", "L"}), ctx.field(r));
    }
    for (const auto& [r, b] : geometry.bbox_of) boxes.emplace_back(r, b.x0, b.y0, b.x1, b.y1);
    for (const auto& [k, n] : pin_net) pn.emplace_back(k.first, k.second, n.second);
    for (const auto& [name, pins] : ctx.in.netlist) {
        std::vector<std::pair<std::string, std::string>> rows;
        for (const auto& p : pins) rows.emplace_back(p.ref, p.pin);
        nets.emplace_back(name, rows);
    }
    for (const auto& [r, k] : geometry.resolvable) { (void)k; resolved.push_back(r); }
    for (const auto& [r, v] : geometry.conn_rot) { (void)v; conn.push_back(r); }
    for (const auto& [s, p] : origins) { (void)p; if (ctx.wired.count(s) && ctx.in.contracts.count(s)) skip.push_back(s); }
    auto result = reorder_interchangeable(poses, sheets, skip, conn, members, boxes, pad_names,
                                          local, pn, nets, resolved);
    for (const auto& [r, x, y] : std::get<0>(result)) pos[r] = {x, y};
}

void Placer::evict() {
    if (ctx.in.floorplan.compact_search || ctx.in.floorplan.project.daughter_mode) {
        moves_detail::compact_evict(*this);
        if (ctx.in.floorplan.compact_search)
            moves_detail::compact_recover_thermal(*this);
        return;
    }
    moves_detail::legacy_evict(*this);
}

}
