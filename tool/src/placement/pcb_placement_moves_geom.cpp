#include "pcb_placement_moves_internal.hpp"

namespace schgen::pcb_placement::moves_detail {
namespace {

double box_separation(Box4 a, Box4 b) {
    return std::max({a.x0 - b.x1, b.x0 - a.x1, a.y0 - b.y1, b.y0 - a.y1});
}

bool check_rigid_roundoff(const PcbCheckInstance& old_part, const PcbCheckInstance& old_other,
                          const PcbCheckInstance& part, const PcbCheckInstance& other,
                          double previous, double actual) {
    double scale = 1;
    for (const auto* pair : {&old_part, &old_other, &part, &other})
        scale = std::max({scale, std::abs(pair->x), std::abs(pair->y)});
    const double error = 8 * std::numeric_limits<double>::epsilon() * scale;
    return old_part.mod == part.mod && old_other.mod == other.mod &&
           old_part.side == part.side && old_other.side == other.side &&
           old_part.rotation == part.rotation && old_other.rotation == other.rotation &&
           std::abs((part.x - other.x) - (old_part.x - old_other.x)) <= error &&
           std::abs((part.y - other.y) - (old_part.y - old_other.y)) <= error &&
           previous - actual <= error;
}

bool evict_check_member_clearances(const Placer& p, const PcbCheckInput& before, const PcbCheckInput& after,
                                   const EvictIndex& prior, const EvictIndex& next,
                                   const std::set<std::string>& members, MovementFrame frame,
                                   const std::string& r, const PcbCheckInstance& part,
                                   Box4 b, bool tht, std::string& reject_reason) {
    for (const auto& [s, i] : next) {
        if (r == s) continue;
        const auto& other = after.model().insts[i];
        if (part.side != other.side && !tht && !has_thru_pads_from_text(other.mod->bytes))
            continue;
        const double previous = box_separation(evict_box(before, prior.at(r)), evict_box(before, prior.at(s)));
        const double required = frame == MovementFrame::FinalFrameNonregression
            ? std::min(p.ctx.clearance, previous) : p.ctx.clearance;
        const double actual = box_separation(b, evict_box(after, i));
        bool rigid_roundoff = false;
        if (members.count(s) && actual < required && previous >= required) {
            const auto& old_part = before.model().insts.at(prior.at(r));
            const auto& old_other = before.model().insts.at(prior.at(s));
            rigid_roundoff = check_rigid_roundoff(old_part, old_other, part, other, previous, actual);
        }
        if (actual < required && !rigid_roundoff) {
            std::ostringstream detail;
            detail << std::setprecision(17) << ":before=" << previous << ":after=" << actual
                   << ":required=" << required;
            reject_reason = "body_clearance:" + r + ":" + s +
                            (previous < p.ctx.clearance ? ":incumbent_below_clearance" : ":incumbent_clear") +
                            detail.str();
            return false;
        }
    }
    return true;
}

bool evict_check_member_rules(const Placer& p, const PcbCheckInput& before, const PcbCheckInput& after,
                              const EvictIndex& prior, const EvictIndex& next,
                              const std::set<std::string>& members, const std::vector<Box4>& corridors,
                              MovementFrame frame, bool checked_contract_group,
                              const std::string& r, std::string& reject_reason) {
    const bool d_uncontracted = p.ctx.in.floorplan.project.daughter_mode &&
                                !p.ctx.in.contracts.count(p.ctx.by_ref.at(r).sheet);
    if (!evict_movable(p, r, checked_contract_group, d_uncontracted)) {
        reject_reason = "immovable:" + r;
        return false;
    }
    const auto& part = after.model().insts.at(next.at(r));
    const auto b = evict_box(after, next.at(r));
    const bool tht = has_thru_pads_from_text(part.mod->bytes);
    if (b.x0 < .6 || b.y0 < .6 || b.x1 > p.width - .6 || b.y1 > p.height - .6) {
        reject_reason = "board_edge:" + r;
        return false;
    }
    if (frame == MovementFrame::CorridorAllocation && !evict_allocated(p, r, b)) {
        reject_reason = "allocated_block:" + r +
            (evict_allocated(p, r, evict_box(before, prior.at(r))) ? ":incumbent_inside" : ":incumbent_outside");
        return false;
    }
    const bool corridor_hit = p.ctx.in.floorplan.project.daughter_mode
        ? daughter_pad_hit_union(after, next.at(r), corridors).has_value()
        : ((part.side == "bottom" || tht) && hit(b, corridors));
    if (corridor_hit) {
        reject_reason = "corridor:" + r;
        return false;
    }
    if (!p.ctx.in.floorplan.project.daughter_mode && part.side == "top" && rects_intersect_open(b, p.keepout)) {
        reject_reason = "keepout:" + r;
        return false;
    }
    return evict_check_member_clearances(p, before, after, prior, next, members, frame, r, part, b, tht, reject_reason);
}

}

bool hit(Box4 b, const std::vector<Box4>& boxes) {
    return std::any_of(boxes.begin(), boxes.end(),
                       [&](Box4 other) { return rects_intersect_open(b, other); });
}

Box4 emitted_escape_corridor(const Placer& placer, const std::string& ref) {
    const auto& at = placer.pos.at(ref);
    return pcb_escape_corridor_board(*placer.mod(ref), at.first, at.second, placer.rot(ref), &placer.ctx.quantization);
}

Box4 daughter_stitch_channel(const Placer& placer, const std::string& ref) {
    const Box4 c = emitted_escape_corridor(placer, ref);
    const auto& at = placer.pos.at(ref);
    const double half = layout::constants::daughter_stitch_half_width.value;
    if ((c.x1 - c.x0) >= (c.y1 - c.y0))
        return {c.x0, at.second - half, c.x1, at.second + half};
    return {at.first - half, c.y0, at.first + half, c.y1};
}

std::optional<Box4> daughter_pad_hit_union(const PcbCheckInput& check, std::size_t idx,
                                           const std::vector<Box4>& channels) {
    std::optional<Box4> found;
    for (const auto& [name, pb] : check.geometry_at(idx).pad_boxes) {
        (void)name;
        const Box4 b{pb.x0 - kPageOriginMm, pb.y0 - kPageOriginMm,
                     pb.x1 - kPageOriginMm, pb.y1 - kPageOriginMm};
        if (!hit(b, channels)) continue;
        found = found ? Box4{std::min(found->x0, b.x0), std::min(found->y0, b.y0),
                             std::max(found->x1, b.x1), std::max(found->y1, b.y1)}
                      : b;
    }
    return found;
}

std::set<std::string> independently_locked_owned_members(const Placer& placer) {
    std::set<std::string> members, caps;
    if (!placer.ctx.in.floorplan.compact_search) return members;
    for (const auto& [sheet, evidence] : placer.ctx.in.owned_groups) {
        if (!evidence)
            throw std::runtime_error("placement moves: null trusted ownership for " + sheet);
        for (const auto& row : owned_group_placements(*evidence)) {
            if (!placer.pos.count(row.owner) && !placer.pos.count(row.cap)) continue;
            if (!placer.pos.count(row.owner) || !placer.pos.count(row.cap) ||
                placer.ctx.by_ref.at(row.owner).sheet != sheet ||
                placer.ctx.by_ref.at(row.cap).sheet != sheet ||
                row.owner == row.cap || !caps.insert(row.cap).second)
                throw std::runtime_error("placement moves: incomplete or inconsistent owned group in " + sheet);
            members.insert(row.owner);
            members.insert(row.cap);
        }
    }
    return members;
}

PcbCheckInput refit_fanout_geometry(const Placer& placer, const PcbStageRefitPoses* trial,
                                    bool count_quantization) {
    PcbCheckModel model;
    model.origin_x = model.origin_y = kPageOriginMm;
    model.board_w = placer.width;
    model.board_h = placer.height;
    model.net_numbers = placer.net_numbers;
    for (const auto& [ref, xy] : placer.pos) {
        if (!placer.geometry.resolvable.count(ref)) continue;
        const auto& source = placer.ctx.by_ref.at(ref);
        PcbCheckInstance part;
        part.ref = ref;
        part.sheet = source.sheet;
        part.footprint = source.footprint;
        part.value = source.value;
        part.side = (placer.fixed.count(ref) && !placer.som_refs.count(ref)) ? "top" : placer.side(ref);
        part.mod = placer.mod(ref);
        part.mirror = placer.geometry.mirror_refs.count(ref);
        part.x = xy.first;
        part.y = xy.second;
        part.rotation = placer.rot(ref);
        if (trial && trial->count(ref)) {
            const auto& pose = trial->at(ref);
            part.x = std::get<0>(pose);
            part.y = std::get<1>(pose);
            part.rotation = std::get<2>(pose);
        }
        for (const auto& pad : pad_names_from_text(part.mod->bytes)) {
            const auto net = placer.pin_net.find({ref, pad});
            part.pad_nets[pad] = net == placer.pin_net.end()
                ? std::pair<int, std::string>{0, ""} : net->second;
        }
        if (placer.grid_placed.count(ref) || placer.som_refs.count(ref)) {
            QuantizationCounts* sink = count_quantization ? &placer.ctx.quantization : nullptr;
            part.x = placement_emission_pose_precision4dp(kPageOriginMm + part.x, sink);
            part.y = placement_emission_pose_precision4dp(kPageOriginMm + part.y, sink);
        } else if (count_quantization) {
            part.x = placer.ctx.fixed_grid(kPageOriginMm + part.x);
            part.y = placer.ctx.fixed_grid(kPageOriginMm + part.y);
        } else {
            part.x = fixed_part_grid(kPageOriginMm + part.x);
            part.y = fixed_part_grid(kPageOriginMm + part.y);
        }
        model.insts.push_back(std::move(part));
    }
    return PcbCheckInput(std::move(model));
}

bool refit_preserves_fanout(const PcbCheckInput& incumbent, const PcbCheckInput& trial) {
    const auto before = check_fanout_strict(incumbent, 0);
    const auto after = check_fanout_strict(trial, 0);
    if (before.records.size() != after.records.size()) return false;
    std::map<std::string, PcbFanoutRecord> prior;
    for (const auto& record : before.records) prior.emplace(record.ref, record);
    for (const auto& record : after.records) {
        const auto found = prior.find(record.ref);
        if (found == prior.end()) return false;
        const auto& old = found->second;
        if (record.starved() && (!old.starved() || record.clearance < old.clearance))
            return false;
    }
    return true;
}

EvictIndex evict_index(const PcbCheckInput& input) {
    EvictIndex index;
    for (std::size_t i = 0; i < input.model().insts.size(); ++i)
        index.emplace(input.model().insts[i].ref, i);
    return index;
}

Box4 evict_box(const PcbCheckInput& input, std::size_t i) {
    const auto& part = input.model().insts.at(i);
    if (!part.mod || !part.mod->bbox)
        throw PcbZoneInfeasible("compact eviction: missing actual footprint bbox");
    const auto& g = input.geometry_at(i);
    if (!g.courtyard || !g.pad_bbox)
        throw PcbZoneInfeasible("compact eviction: missing actual courtyard/pads");
    const auto a = *g.courtyard, b = *g.pad_bbox;
    Box4 result{std::min(a.x0, b.x0), std::min(a.y0, b.y0),
                std::max(a.x1, b.x1), std::max(a.y1, b.y1)};
    const auto unite = [&](Box4 other) {
        result = {std::min(result.x0, other.x0), std::min(result.y0, other.y0),
                  std::max(result.x1, other.x1), std::max(result.y1, other.y1)};
    };
    unite(offset_turned_box(*part.mod->bbox, part.rotation, part.x, part.y));
    for (const auto& [name, pad] : g.pad_boxes) {
        (void)name;
        unite(pad);
    }
    return {result.x0 - kPageOriginMm, result.y0 - kPageOriginMm,
            result.x1 - kPageOriginMm, result.y1 - kPageOriginMm};
}

double evict_gap(const PcbCheckInput& input, const EvictIndex& index, const OwnedCapPlacement& row) {
    const auto a = input.geometry_at(index.at(row.owner)).pad_boxes.at(row.owner_pin);
    const auto b = input.geometry_at(index.at(row.cap)).pad_boxes.at(row.cap_pin);
    return std::hypot(std::max({0., a.x0 - b.x1, b.x0 - a.x1}),
                      std::max({0., a.y0 - b.y1, b.y0 - a.y1}));
}

bool refit_preserves_clearance(const PcbCheckInput& before, const PcbCheckInput& after,
                               double clearance) {
    const auto old_index = evict_index(before), new_index = evict_index(after);
    if (old_index.size() != new_index.size()) return false;
    struct Body { Box4 old_box, new_box; std::string side; bool through, moved; };
    std::vector<Body> bodies;
    for (const auto& [ref, i] : old_index) {
        const auto found = new_index.find(ref);
        if (found == new_index.end()) return false;
        const auto& a = before.model().insts[i];
        const auto& b = after.model().insts[found->second];
        if (a.side != b.side || a.mod != b.mod || a.mirror != b.mirror) return false;
        bodies.push_back({evict_box(before, i), evict_box(after, found->second), a.side,
            std::any_of(a.mod->pads.begin(), a.mod->pads.end(), [](const auto& pad) {
                return std::get<1>(pad) == "thru_hole" || std::get<1>(pad) == "np_thru_hole";
            }),
            a.x != b.x || a.y != b.y || a.rotation != b.rotation});
    }
    for (std::size_t i = 0; i < bodies.size(); ++i)
        for (std::size_t j = i + 1; j < bodies.size(); ++j) {
            const auto& a = bodies[i];
            const auto& b = bodies[j];
            if ((!a.moved && !b.moved) || (a.side != b.side && !a.through && !b.through)) continue;
            double scale = 1;
            for (const auto box : {a.old_box, a.new_box, b.old_box, b.new_box})
                scale = std::max({scale, std::abs(box.x0), std::abs(box.x1), std::abs(box.y0), std::abs(box.y1)});
            const double roundoff = 8 * std::numeric_limits<double>::epsilon() * scale;
            if (box_separation(a.new_box, b.new_box) + roundoff <
                std::min(clearance, box_separation(a.old_box, b.old_box)))
                return false;
        }
    return true;
}

bool evict_movable(const Placer& p, const std::string& r, bool checked_contract_group, bool daughter_uncontracted) {
    if (!p.grid_placed.count(r) || p.fixed.count(r) || p.som_refs.count(r) ||
        !p.geometry.resolvable.count(r) || !p.geometry.bbox_of.count(r) ||
        p.geometry.conn_edge.count(r) || (!checked_contract_group && p.contract_members.count(r)) ||
        std::find(p.geometry.mh_refs.begin(), p.geometry.mh_refs.end(), r) != p.geometry.mh_refs.end())
        return false;
    const auto& part = p.ctx.by_ref.at(r);
    const bool exempt_ok = checked_contract_group || daughter_uncontracted || !p.ctx.l4_exempt.count(part.sheet);
    return exempt_ok &&
        !module_connector_sheet(p.ctx.in.floorplan.roles, part.sheet) &&
        !under_module_sheet(p.ctx.in.floorplan.roles, part.sheet) &&
        part.footprint.find("Fiducial") == std::string::npos &&
        (checked_contract_group || !(p.ctx.wired.count(part.sheet) && p.ctx.in.contracts.count(part.sheet)));
}

bool evict_allocated(const Placer& p, const std::string& ref, Box4 b) {
    const auto& sheet = p.ctx.by_ref.at(ref).sheet;
    for (const auto* blocks : {&p.plan.edge_blocks, &p.plan.interior_blocks})
        for (const auto& block : *blocks)
            if (block.name == sheet)
                return b.x0 >= block.x && b.y0 >= block.y &&
                       b.x1 <= block.x + block.w && b.y1 <= block.y + block.h;
    return false;
}

bool evict_legal(const Placer& p, const PcbCheckInput& before, const PcbCheckInput& after,
                 const std::set<std::string>& members, const EvictRows& rows,
                 const std::vector<Box4>& corridors, bool rigid, std::string* reason,
                 MovementFrame frame, bool checked_contract_group) {
    if (reason) reason->clear();
    const auto reject = [&](const std::string& why) { if (reason) *reason = why; return false; };
    const auto prior = evict_index(before), next = evict_index(after);
    if (next.size() != p.pos.size()) return reject("unresolved_geometry");
    for (const auto& row : rows)
        if ((members.count(row.owner) || members.count(row.cap)) &&
            evict_gap(after, next, row) > evict_gap(before, prior, row))
            return reject("owned_gap:" + row.owner + ":" + row.cap);
    std::string reject_reason;
    for (const auto& r : members)
        if (!evict_check_member_rules(p, before, after, prior, next, members, corridors, frame,
                                      checked_contract_group, r, reject_reason))
            return reject(reject_reason);
    if (!refit_preserves_fanout(before, after)) return reject("fanout_regression");
    if (rigid)
        for (const auto& record : check_fanout_strict(after, 0).records)
            if (record.starved()) return reject("rigid_fanout:" + record.ref);
    const auto policy = pcb_emit_policy(p.ctx.in.floorplan.project);
    const auto thermal_before = plan_preferred_thermal_vias(before.model(), policy, &p.ctx.quantization);
    const auto thermal_after = plan_preferred_thermal_vias(after.model(), policy, &p.ctx.quantization);
    if (!preserves_preferred_thermal_vias(thermal_before, thermal_after)) return reject("thermal_regression");
    return true;
}

bool evict_bottom_shadow(const Placer& p, const std::string& ref) {
    return p.side(ref) == "bottom" ||
           (p.geometry.resolvable.count(ref) && has_thru_pads_from_text(p.mod(ref)->bytes));
}

}
