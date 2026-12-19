#include "pcb_placement_internal.hpp"
#include "floorplan_internal.hpp"
#include "schgen/board_pcb.hpp"
#include "schgen/layout_adapter.hpp"

namespace schgen::pcb_placement {
using quantization_policy::kPageOriginMm;
Placer::Placer(const PcbPlacementInput &in, const PcbZoneResult &zones, const FloorplanStage &stage)
    : ctx(in), geometry(zones.geometry), plan(stage.plan), width(plan.board_w),
      height(plan.board_h) {
    ctx.pool = zones.footprints;
    out.floorplan = stage;
    out.fallback_events = zones.fallback_events;
    out.zone_accounting = {zones.quantization_engagements, zones.fallback_events};
    if (!std::isfinite(width) || !std::isfinite(height) || width <= 0 || height <= 0)
        throw PcbZoneInfeasible("invalid board dimensions");
    for (const auto &p : ctx.parts)
        if (!geometry.resolvable.count(p.ref) &&
            (std::find(geometry.mh_refs.begin(), geometry.mh_refs.end(), p.ref) !=
                 geometry.mh_refs.end() ||
             module_connector_sheet(ctx.in.floorplan.roles, p.sheet) || under_module_sheet(ctx.in.floorplan.roles, p.sheet))) {
            auto fp = ctx.resolve(p.footprint);
            if (!fp) {
                geometry.deferred.push_back(p.ref + " (" + p.sheet + "): footprint '" +
                                            p.footprint +
                                            "' not found in parts/ or the KiCad std libs");
                continue;
            }
            if (ctx.in.floorplan.project.daughter_mode && module_connector_sheet(ctx.in.floorplan.roles, p.sheet)) {
                auto key = ctx.key(p.footprint), mk = "@mirror/" + key;
                auto doc = mirrored_footprint(fp->document);
                auto parent = std::filesystem::path(fp->source).parent_path().filename().string();
                if (parent.size() >= 7 && parent.compare(parent.size() - 7, 7, ".pretty") == 0)
                    parent.resize(parent.size() - 7);
                auto path =
                    (std::filesystem::path(".mirrored_fp") /
                     (parent + "__" + std::filesystem::path(fp->source).stem().string() + ".kicad_mod"))
                        .string();
                auto mfp = pcb_check_footprint(path, sexpr_dumps(doc) + "\n", doc);
                ctx.pool[mk] = mfp;
                geometry.resolvable[p.ref] = mk;
                geometry.bbox_of[p.ref] = footprint_bbox(mfp->document, 3);
                geometry.side_of[p.ref] = "bottom";
                geometry.mirror_refs.insert(p.ref);
            } else {
                geometry.resolvable[p.ref] = ctx.key(p.footprint);
                geometry.bbox_of[p.ref] = footprint_bbox(fp->document, 3);
                geometry.side_of[p.ref] = "top";
            }
        }
    auto augmented = zones;
    augmented.geometry = geometry;
    std::map<std::string, int> selected;
    for (const auto *blocks : {&plan.edge_blocks, &plan.interior_blocks})
        for (const auto &b : *blocks)
            selected[b.name] = b.shape_idx;
    geometry = bind_pcb_zone_shapes(augmented, selected);
    observe_checkpoint("shape_bind");
    std::set<std::string> names;
    for (const auto &[name, pins] : ctx.in.netlist) {
        (void)pins;
        if (!name.empty() && name.rfind("unconnected-", 0) != 0)
            names.insert(name);
    }
    net_numbers[""] = 0;
    int index = 1;
    for (const auto &name : names)
        net_numbers[name] = index++;
    for (const auto &[name, pins] : ctx.in.netlist)
        if (name.rfind("unconnected-", 0) != 0)
            for (const auto &pin : pins)
                if (!pin.ref.empty() && pin.ref[0] != '#')
                    pin_net[{pin.ref, pin.pin}] = {
                        net_numbers.count(name) ? net_numbers.at(name) : 0, name};
    keepout = {plan.som_x - 1, plan.som_y - 1, plan.som_x + plan.som.w + 1,
               plan.som_y + plan.som.h + 1};
    for (const auto &[sheet, c] : in.contracts) {
        (void)c;
        auto members = pcb_contract_members(ctx.stage_input(sheet, geometry));
        contract_members.insert(members.begin(), members.end());
    }
}
double Placer::rot(const std::string &r) const {
    auto p = rotations.find(r);
    return p == rotations.end() ? 0 : p->second;
}
std::string Placer::side(const std::string &r) const {
    auto p = geometry.side_of.find(r);
    return p == geometry.side_of.end() ? "top" : p->second;
}
PcbCheckFootprintPtr Placer::mod(const std::string &r) const {
    return ctx.pool.at(geometry.resolvable.at(r));
}
Box4 Placer::box(const std::string &r, FloorplanPoint p) const {
    return offset_turned_box(geometry.bbox_of.at(r), rot(r), p.first, p.second);
}
bool field_clash_at(const Context &ctx, const Geometry &g, const Offsets &pos, const Rotations &rotations,
                    const std::string &r, FloorplanPoint at, const Offsets &moved, const Rotations &turned) {
    const rules::FieldExposure field = ctx.field(r);
    if (!field.source && !field.sensitive)
        return false;
    const auto face = [&](const std::string &ref) {
        const auto found = g.side_of.find(ref);
        return found == g.side_of.end() ? std::string("top") : found->second;
    };
    const auto turn = [&](const std::string &ref) {
        const auto changed = turned.find(ref);
        if (changed != turned.end())
            return changed->second;
        const auto held = rotations.find(ref);
        return held == rotations.end() ? 0. : held->second;
    };
    const Box4 reach = grow_rect(offset_turned_box(g.bbox_of.at(r), turn(r), at.first, at.second), ctx.clearance / 2);
    for (const auto &[s, p] : pos) {
        if (s == r || face(s) == face(r) || !g.bbox_of.count(s) || !rules::fields_couple(field, ctx.field(s)))
            continue;
        const auto shifted = moved.find(s);
        const FloorplanPoint other = shifted == moved.end() ? p : shifted->second;
        if (rects_intersect_open(reach, grow_rect(offset_turned_box(g.bbox_of.at(s), turn(s), other.first, other.second),
                                                  ctx.clearance / 2)))
            return true;
    }
    return false;
}
bool refit_keeps_fields(const Context &ctx, const Geometry &g, const Offsets &pos, const Rotations &rotations,
                        const PcbStageRefitPoses &trial) {
    Offsets moved;
    Rotations turned;
    for (const auto &[r, pose] : trial) {
        moved[r] = {std::get<0>(pose), std::get<1>(pose)};
        turned[r] = std::get<2>(pose);
    }
    return std::none_of(moved.begin(), moved.end(), [&](const auto &entry) {
        return field_clash_at(ctx, g, pos, rotations, entry.first, entry.second, moved, turned);
    });
}
bool Placer::field_clash(const std::string &r, FloorplanPoint at, const Offsets &moved) const {
    return field_clash_at(ctx, geometry, pos, rotations, r, at, moved, {});
}
int Placer::pins(const std::string &r) const {
    return static_cast<int>(pad_names_from_text(mod(r)->bytes).size());
}
void Placer::checkpoint(const std::string &name, bool page) {
    std::map<std::string, PcbPlacementPose> snap;
    if (page) {
        for (const auto &i : out.model.insts)
            snap[i.ref] = {i.x, i.y, i.rotation, i.side};
    } else
        for (const auto &[r, p] : pos)
            snap[r] = {p.first, p.second, rot(r), ""};
    out.stages[name] = snap;
    const std::string domain = page ? "page" : "board";
    if (!previous_domain.empty() && domain == previous_domain) {
        int moved = 0;
        for (const auto &[r, p] : snap) {
            auto i = previous.find(r);
            if (i != previous.end() && i->second != p)
                ++moved;
        }
        out.model.stage_moves[name] = moved;
        if (moved && (name == "instantiate" || name == "escape_copper"))
            throw PcbZoneInfeasible("STAGE MOVEMENT: frozen placement changed at " + name);
    }
    previous = std::move(snap);
    previous_domain = domain;
    observe_checkpoint(name);
}
void Placer::seed() {
    // Edge-conditioned zones include connector orientation and companion
    // offsets. A packer's spill is not a geometry transform: seating only the
    // connector on its authored edge would tear the group apart. Require the
    // caller to regenerate and repack the whole group for the selected edge.
    // Run within the accounted placement stage so rejection has a receipt.
    for (const auto& block : plan.edge_blocks)
        for (const auto& [ref, edge] : geometry.conn_edge)
            if (ctx.by_ref.at(ref).sheet == block.name && edge != block.edge)
                throw PcbEdgeGeometryMismatch("edge geometry mismatch: " + block.name + " " + ref +
                    " prepared=" + edge + " packed=" + block.edge +
                    "; regenerate edge-conditioned zones and repack before placement",
                    pcb_edge_replan_spec(ctx.in.floorplan.spec.value_or(FloorplanSpec{}),plan));
    out.stages["zone_pack"] = {};
    out.stages["plan_lattice"] = {};
    out.stages["shape_bind"] = {};
    std::map<std::string, FloorplanPoint> som_rel;
    std::map<std::string, double> som_rot;
    for (const auto &j : plan.som.js) {
        som_rel[j.ref] = {j.x, j.y};
        som_rot[j.ref] = j.turn;
    }
    for (const auto &p : ctx.parts) {
        const std::string &j = sheet_role(ctx.in.floorplan.roles, p.sheet).module_connector;
        if (geometry.resolvable.count(p.ref) && p.lib_ref == j && som_rel.count(j)) {
            som_refs[p.ref] = j;
            rotations[p.ref] = som_rot.at(j);
        }
    }
    for (const auto &[r, v] : geometry.conn_rot)
        if (geometry.resolvable.count(r))
            rotations[r] = v;
    for (const auto &[r, v] : geometry.zone_extra_rot)
        if (geometry.resolvable.count(r))
            rotations[r] = normalize(rot(r) + v);
    for (const auto *blocks : {&plan.edge_blocks, &plan.interior_blocks})
        for (const auto &b : *blocks)
            if (geometry.zone_box.count(b.name))
                origins[b.name] = {b.x, b.y};
    const std::vector<FloorplanPoint> corners{
        {5, 5}, {width - 5, 5}, {width - 5, height - 5}, {5, height - 5}};
    for (std::size_t i = 0; i < geometry.mh_refs.size(); ++i) {
        auto r = geometry.mh_refs[i];
        pos[r] = corners[i % 4];
        fixed.insert(r);
    }
    for (const auto &[r, j] : som_refs) {
        pos[r] = {plan.som_x + som_rel.at(j).first, plan.som_y + som_rel.at(j).second};
        fixed.insert(r);
    }
    for (const auto &[sheet, xy] : origins)
        for (const auto *all : {&geometry.top_off, &geometry.bot_off}) {
            auto found = all->find(sheet);
            if (found != all->end())
                for (const auto &[r, p] : found->second) {
                    pos[r] = {xy.first + p.first, xy.second + p.second};
                    grid_placed.insert(r);
                }
        }
    std::vector<std::string> dec;
    for (const auto &[r, p] : ctx.by_ref)
        if (under_module_sheet(ctx.in.floorplan.roles, p.sheet) && geometry.resolvable.count(r))
            dec.push_back(r);
    auto cells =
        under_module_cells(plan.som_x, plan.som_y, plan.som.w, plan.som.h, plan.dec_count, floorplan_detail::dec_inset, &ctx.quantization);
    if (dec.size() != cells.size())
        throw PcbZoneInfeasible("decoupling bank count disagrees with resolved parts");
    for (std::size_t i = 0; i < dec.size(); ++i) {
        pos[dec[i]] = cells[i];
        geometry.side_of[dec[i]] = "bottom";
        grid_placed.insert(dec[i]);
    }
    checkpoint("step3_emission");
}
void Placer::instantiate() {
    const bool daughter = ctx.in.floorplan.project.daughter_mode;
    auto &m = out.model;
    m.board_w = width;
    m.board_h = height;
    m.two_side = ctx.in.two_side;
    m.daughter_mode = daughter;
    m.connectors = ctx.in.floorplan.project.connectors;
    m.plug_paths = ctx.in.floorplan.project.plug_paths;
    m.isolation = ctx.in.floorplan.project.isolation;
    for (const auto &[sheet, row] : floorplan_sheet_edges(ctx.in.floorplan)) {
        (void)row;
        m.edge_sheets.insert(sheet);
    }
    for (const auto &entry : ctx.in.som_interface.connectors)
        m.module_connectors.insert(entry.first);
    m.net_numbers = net_numbers;
    m.netclass_of = ctx.netclass_of;
    m.classes = ctx.classes;
    m.deferred = geometry.deferred;
    const std::set<std::string> at_module = layout::module_served(ctx.in);
    for (const auto &[r, key] : geometry.resolvable) {
        (void)key;
        const auto &p = ctx.by_ref.at(r);
        auto xy = pos.find(r);
        if (xy == pos.end())
            throw PcbZoneInfeasible("resolved part has no board pose: " + r);
        std::string face = (fixed.count(r) && !som_refs.count(r)) ? "top" : side(r);
        if (face == "bottom" && face_top(p))
            throw PcbZoneInfeasible("EMISSION: user-facing part " + r +
                                    " is about to emit on B.Cu");
        PcbFootprintInst inst;
        inst.ref = r;
        inst.value = p.value;
        inst.footprint = p.footprint;
        inst.sheet = p.sheet;
        inst.side = face;
        inst.mod = mod(r);
        inst.rotation = rot(r);
        inst.mirror = geometry.mirror_refs.count(r);
        inst.at_module = at_module.count(r) != 0;
        const SheetRole &role = sheet_role(ctx.in.floorplan.roles, p.sheet);
        inst.module_connector = role.module_connector;
        inst.under_module = role.region == SheetRegion::under_module;
        inst.silk_label = role.silk_label;
        inst.escape_basis = role.escape_basis;
        inst.escape_escalates = role.escape_escalates;
        if (p.fact) {
            inst.part_class = p.fact->part_class;
            inst.height = p.fact->height;
        }
        for (const auto &pad : pad_names_from_text(inst.mod->bytes)) {
            auto n = pin_net.find({r, pad});
            inst.pad_nets[pad] =
                n == pin_net.end() ? std::pair<int, std::string>{0, ""} : n->second;
        }
        const bool exact = grid_placed.count(r) || som_refs.count(r);
        inst.x = exact ? placement_emission_pose_precision4dp(kPageOriginMm + xy->second.first, &ctx.quantization)
                       : ctx.fixed_grid(kPageOriginMm + xy->second.first);
        inst.y = exact ? placement_emission_pose_precision4dp(kPageOriginMm + xy->second.second, &ctx.quantization)
                       : ctx.fixed_grid(kPageOriginMm + xy->second.second);
        m.insts.push_back(inst);
        ++m.placed;
        if (face == "bottom")
            ++m.n_bottom;
        else
            ++m.n_top;
    }
    auto fid = ctx.resolve("Fiducial:Fiducial_1mm_Mask2mm");
    if (fid) {
        const double fid_inset = daughter ? 4.5 : 9.0;
        std::vector<FloorplanPoint> positions{{kPageOriginMm + fid_inset, kPageOriginMm + fid_inset},
                                              {kPageOriginMm + width - fid_inset, daughter ? kPageOriginMm + height - fid_inset : kPageOriginMm + fid_inset},
                                              {kPageOriginMm + fid_inset, kPageOriginMm + height - fid_inset}};
        if (!daughter) {
            positions.push_back({kPageOriginMm + keepout.x0 + 3, kPageOriginMm + keepout.y0 + 3});
            positions.push_back({kPageOriginMm + keepout.x1 - 3, kPageOriginMm + keepout.y1 - 3});
        }
        int index = 1;
        for (auto xy : positions) {
            PcbFootprintInst i;
            i.ref = "FID" + std::to_string(index++);
            i.value = "Fiducial";
            i.footprint = "Fiducial:Fiducial_1mm_Mask2mm";
            i.x = placement_fiducial_precision4dp(xy.first, &ctx.quantization);
            i.y = placement_fiducial_precision4dp(xy.second, &ctx.quantization);
            i.mod = fid;
            i.sheet = "mechanical";
            i.part_class = PartClass::fiducial;
            i.height = ctx.in.fiducial_height;
            m.insts.push_back(i);
            ++m.placed;
            ++m.n_top;
        }
    }
    m.som_keepout = daughter ? std::nullopt : std::optional<Box4>(offset_rect(keepout, kPageOriginMm, kPageOriginMm));
    m.module_origin = std::make_pair(kPageOriginMm + plan.som_x, kPageOriginMm + plan.som_y);
    m.land_spacing = ctx.in.land_spacing;
    for (const auto &entry : som_refs) {
        const std::string &r = entry.first, &connector = entry.second;
        const auto jack = std::find_if(plan.som.js.begin(), plan.som.js.end(), [&](const auto &j) { return j.ref == connector; });
        if (jack == plan.som.js.end() || jack->mate.empty()) continue;
        ModuleMate mate;
        mate.connector = connector;
        mate.ref = r;
        mate.turn = jack->turn;
        mate.mate = jack->mate;
        std::set<std::string> pins;
        for (const auto &pad : jack->mate) pins.insert(pad.pin);
        for (const auto &pad : jack->pads)
            if (pins.count(pad.pin)) mate.receptacle.push_back(pad);
        m.module_mates.push_back(std::move(mate));
    }
    m.som_core = daughter ? std::nullopt : std::optional<Box4>(som_core_rect(plan.som_x, plan.som_y, plan.som.w, plan.som.h, kPageOriginMm, kPageOriginMm, .03));
    propagate_series_pair_classes(ctx.in.floorplan.sheets, ctx.in.floorplan.sheet_index, m);
    checkpoint("instantiate");
    checkpoint("emission_frame", true);
}
void Placer::escape() {
    auto v1 = check_return_path(ctx.in.som_interface, ctx.in.return_path_footprints);
    std::map<std::string, PcbEscapeSignalClass> triage;
    for (const auto &i : out.model.insts)
        if (som_refs.count(i.ref))
            for (const auto &[pad, n] : i.pad_nets) {
                (void)pad;
                if (!n.second.empty() && pcb_classify_net(n.second) == "SIGNAL")
                    triage[n.second] = classify_pcb_escape_signal(n.second, ctx.in.function_map,
                                                                    ctx.in.escape_triage);
            }
    for (const auto &v : v1.violations)
        triage[v.net] = classify_pcb_escape_signal(v.net, ctx.in.function_map,
                                                  ctx.in.escape_triage);
    PcbEscapeInput input(out.model, v1, triage, ctx.in.interface_bytes);
    auto copper = build_pcb_escape_copper(input, &ctx.quantization);
    auto lanes = build_pcb_escape_plan(input, &ctx.quantization);
    out.model.copper = std::move(copper.copper);
    out.model.escape_meta = copper.meta.json();
    out.model.escape_interface_sha256 = copper.meta.som_interface_sha256;
    out.model.escape_plan = lanes.for_checks();
    out.model.escape_plan_record = lanes.json();
    checkpoint("escape_copper", true);
}
} // namespace schgen::pcb_placement

namespace schgen {
PcbPlacementResult place_pcb_model(const PcbPlacementInput &in, const PcbZoneResult &zones,
                                   const FloorplanStage &stage) {
    return place_pcb_model_accounted(in, zones, stage, PcbZoneAccountingOwnership::Unspecified);
}
PcbPlacementResult place_pcb_model_accounted(const PcbPlacementInput &in, const PcbZoneResult &zones,
    const FloorplanStage &stage, PcbZoneAccountingOwnership ownership, ExecutionFailureReceipt* failure) {
    pcb_placement::Placer p(in, zones, stage);
    ExecutionFailureReceipt child;
    try {
    p.out.zone_accounting_ownership = ownership;
    p.seed();
    if (in.two_side)
        p.l4_pull();
    p.checkpoint("l4_pull");
    p.edge_seat();
    p.checkpoint("edge_seat");
    if (in.two_side) {
        p.breathe("A");
        p.breathe("B");
    }
    p.checkpoint("breathe");
    p.refit(&child);
    p.checkpoint("refit_facing");
    p.reorder();
    p.checkpoint("reorder");
    if (in.two_side)
        p.evict();
    p.checkpoint("corridor_eviction");
    p.instantiate();
    p.escape();
    p.out.placement_accounting.quantization_engagements = std::move(p.ctx.quantization);
    return std::move(p.out);
    } catch (...) {
        capture_execution_failure(failure,{p.ctx.quantization,p.out.placement_accounting.fallback_events},&child);
        throw;
    }
}
ExecutionAccounting pcb_placement_accounting(const PcbPlacementResult &result) {
    const auto ownership = result.zone_accounting_ownership;
    if (ownership != PcbZoneAccountingOwnership::IncludedInFloorplan &&
        ownership != PcbZoneAccountingOwnership::SeparateFromFloorplan)
        throw std::logic_error("PCB accounting: supplied floorplan/zone ownership is unspecified");
    const auto &plan = result.floorplan.plan.accounting;
    ExecutionAccounting total;
    auto append = [&](const auto &delta) {
        checked_quantization_merge(total.quantization_engagements, delta.quantization_engagements);
        total.fallback_events.insert(total.fallback_events.end(), delta.fallback_events.begin(), delta.fallback_events.end());
    };
    // A distinct placement-zone solve ran before the planning-zone/floorplan solve.
    if (ownership == PcbZoneAccountingOwnership::SeparateFromFloorplan) append(result.zone_accounting);
    append(plan);
    append(result.floorplan.documents.accounting);
    append(result.placement_accounting);
    return total;
}
} // namespace schgen
