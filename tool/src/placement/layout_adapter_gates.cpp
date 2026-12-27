#include "layout_adapter_internal.hpp"

namespace schgen::layout::adapter_detail {

namespace {

struct Translator {
    Problem& problem;
    std::string sheet;
    const std::map<std::string, std::string>& references;
    const std::map<std::string, std::size_t>& parts;
    const std::map<std::string, std::size_t>& all_parts;
    std::string source;

    std::size_t part(const std::string& name) const {
        const auto reference = references.find(name);
        if (reference == references.end())
            throw LayoutError("layout: contract " + source + " names an unplaced part " + name);
        const auto local = parts.find(reference->second);
        if (local != parts.end()) return local->second;
        const auto global = all_parts.find(reference->second);
        if (global != all_parts.end()) return global->second;
        throw LayoutError("layout: contract " + source + " names an unplaced part " + name);
    }
    std::vector<std::size_t> names(std::size_t index, const std::vector<std::string>& pins) const {
        const auto& known = problem.footprints[problem.parts[index].footprint].top.names;
        std::vector<std::size_t> out;
        for (const auto& pin : pins) {
            const auto found = std::find(known.begin(), known.end(), pin);
            if (found == known.end())
                throw LayoutError("layout: contract " + source + " names an unknown pin " + pin);
            out.push_back(static_cast<std::size_t>(found - known.begin()));
        }
        return out;
    }
    void gap(const std::string& anchor, const std::vector<std::string>& pins, const std::string& member,
             double limit, Sense sense) const {
        const std::size_t index = part(anchor);
        problem.constraints.pad_gaps.push_back({index, part(member), names(index, pins), to_nm(limit), sense, source});
    }
    void together(const std::string& first, const std::string& second) const {
        problem.constraints.face_pairs.push_back({part(first), part(second), source});
    }
};

void translate_fb_cluster(const Translator& to, const JsonNode& entry, const std::string& chip) {
    using namespace placement_gates;
    const std::string foreign = str(entry, "foreign_ic");
    const std::string foreign_coil = str(entry, "foreign_inductor");
    const std::string foreign_pin = str(entry, "foreign_sw_pin");
    for (const auto& member : strings(opt(entry, "members"))) {
        to.gap(chip, {str(entry, "fb_pin")}, member, num(entry, "max_to_fb_mm"), Sense::at_most);
        to.gap(chip, {str(entry, "own_sw_pin")}, member, num(entry, "min_to_own_sw_mm"), Sense::at_least);
        to.gap(str(entry, "own_inductor"), {}, member, num(entry, "min_to_own_sw_mm"), Sense::at_least);
        if (opt(entry, "foreign_ic").kind == JsonKind::Null) continue;
        if (!foreign.empty() && !foreign_pin.empty())
            to.gap(foreign, {foreign_pin}, member, num(entry, "min_to_foreign_sw_mm"), Sense::at_least);
        if (!foreign_coil.empty())
            to.gap(foreign_coil, {}, member, num(entry, "min_to_foreign_sw_mm"), Sense::at_least);
    }
}

void translate_proximity(const Translator& to, const JsonNode& entry, bool same_side) {
    using namespace placement_gates;
    const std::string anchor = str(entry, "anchor");
    for (const auto& member : strings(opt(entry, "members"))) {
        to.gap(anchor, strings(opt(entry, "anchor_pins")), member, num(entry, "max_mm"), Sense::at_most);
        if (same_side) to.together(member, anchor);
        for (const auto& apart : array(opt(entry, "min_from"))) {
            const std::string pin = str(apart, "pin");
            to.gap(str(apart, "part"), pin.empty() ? std::vector<std::string>{} : std::vector<std::string>{pin},
                   member, num(apart, "min_mm"), Sense::at_least);
        }
    }
}

void translate_same_side(const Translator& to, const JsonNode& contract, const JsonNode& entry) {
    using namespace placement_gates;
    for (const auto& lead : strings(opt(entry, "ics"))) {
        std::set<std::string> followers;
        for (const auto& other : array(opt(contract, "structures"))) {
            if (str(other, "type") == "same_side" || (str(other, "ic") != lead && str(other, "anchor") != lead))
                continue;
            for (const char* key : {"cap", "inductor", "resistor", "cin", "cout"})
                if (opt(other, key).kind != JsonKind::Null) followers.insert(str(other, key));
            for (const char* key : {"caps", "members"})
                for (const auto& name : strings(opt(other, key))) followers.insert(name);
        }
        for (const auto& follower : followers) to.together(follower, lead);
    }
}

void translate_structure(const Translator& to, const JsonNode& contract, const JsonNode& entry) {
    using namespace placement_gates;
    const std::string type = str(entry, "type"), chip = str(entry, "ic");
    const double limit = num(entry, "max_pad_to_pin_mm");
    const bool same_side = truth(opt(entry, "same_side"));
    if (type == "hot_loop") {
        const std::size_t anchor = to.part(chip);
        std::vector<std::size_t> members;
        for (const auto& cap : strings(opt(entry, "caps"))) members.push_back(to.part(cap));
        for (const auto& pair : array(opt(entry, "pin_pairs")))
            to.problem.constraints.nearest_gaps.push_back(
                {anchor, to.names(anchor, strings(pair)), members, to_nm(limit), same_side, to.source});
    } else if (type == "bulk_in") {
        for (const auto& cap : strings(opt(entry, "caps")))
            to.gap(chip, strings(opt(entry, "vin_pins")), cap, limit, Sense::at_most);
    } else if (type == "bulk_out") {
        for (const auto& cap : strings(opt(entry, "caps"))) {
            if (same_side) to.together(cap, chip);
            to.gap(str(entry, "inductor"), {str(entry, "inductor_out_pin")}, cap, limit, Sense::at_most);
        }
    } else if (type == "sw_node") {
        to.gap(chip, {str(entry, "sw_pin")}, str(entry, "inductor"), limit, Sense::at_most);
    } else if (type == "fb_cluster") {
        translate_fb_cluster(to, entry, chip);
    } else if (type == "boot") {
        to.gap(chip, strings(opt(entry, "pins")), str(entry, "cap"), limit, Sense::at_most);
    } else if (type == "vcc_cap" || type == "bias_cap") {
        to.gap(chip, {str(entry, "pin")}, str(entry, "cap"), limit, Sense::at_most);
    } else if (type == "rt_r") {
        to.gap(chip, {str(entry, "pin")}, str(entry, "resistor"), limit, Sense::at_most);
    } else if (type == "ldo_stage") {
        to.gap(chip, {str(entry, "cin_pin")}, str(entry, "cin"), limit, Sense::at_most);
        to.gap(chip, {str(entry, "cout_pin")}, str(entry, "cout"), limit, Sense::at_most);
    } else if (type == "proximity") {
        translate_proximity(to, entry, same_side);
    } else if (type == "same_side") {
        translate_same_side(to, contract, entry);
    } else {
        throw LayoutError("layout: contract " + to.source + " has an unknown structure type " + type);
    }
}

void reserve_thermal_pour(const PcbModel& model, const PcbEmitPolicy& policy, const Placement& placement,
                          Problem& problem, Reserve& reserve, const Box& box, const std::string& zone_name) {
    const std::string head = "thermal_pour_";
    if (!starts_with(zone_name, head)) return;
    const std::string owner_name = zone_name.substr(head.size(), zone_name.rfind('_') - head.size());
    const auto owner = std::find_if(model.insts.begin(), model.insts.end(),
                                    [&](const PcbCheckInstance& instance) { return instance.ref == owner_name; });
    if (owner == model.insts.end()) throw LayoutError("layout: thermal pour " + zone_name + " names no part");
    const auto spec = thermal_copper_spec(policy, owner->value);
    if (!spec)
        throw LayoutError("layout: thermal pour " + zone_name + " has no pour rule for " + owner->value);
    const std::size_t index = static_cast<std::size_t>(owner - model.insts.begin());
    const Box4& local = spec->pour;
    reserve.pour = PourRule{index, {local.x0, local.y0, local.x1, local.y1}, policy.gnd_plane_edge_back, owner->mirror};
    for (const std::size_t member : reserve.members) {
        if (member == index) continue;
        if (problem.parts[member].group == problem.parts[index].group &&
            std::find(reserve.guests.begin(), reserve.guests.end(), member) == reserve.guests.end())
            reserve.guests.push_back(member);
    }
    reserve.members = {index};
    if (owner->mirror != (placement[index].face == Face::bottom))
        throw LayoutError("layout: thermal pour " + zone_name + " is mirrored on a face its owner is not on");
    if (pour_box(*reserve.pour, placement[index], problem.board) != box)
        throw LayoutError("layout: thermal pour " + zone_name + " is not where its rule puts it");
}

void mark_edge_connectors(const PcbModel& model, const AdapterOptions& options, const Placement& placement,
                          Problem& problem) {
    std::map<std::string, PlacementMechRow> rows;
    for (const auto& row : check_placement_mech(PcbCheckInput(model)).connectors) rows[row.ref] = row;
    for (std::size_t index = 0; index < problem.parts.size(); ++index) {
        Part& part = problem.parts[index];
        const auto row = rows.find(part.reference);
        if (row == rows.end()) continue;
        if (!row->second.ok) throw LayoutError("layout: connector " + part.reference + " is not mounted at an edge");
        const auto back = static_cast<Turn>((turn_count - static_cast<int>(placement[index].turn)) % turn_count);
        part.connector = true;
        part.overmold = std::find(options.overmold_parts.begin(), options.overmold_parts.end(), row->second.mpn) !=
                        options.overmold_parts.end();
        const Point out{row->second.face_dir.first, row->second.face_dir.second};
        const Box outline = problem.board.outline();
        const Point at = placement[index].at;
        const Nm seat = out.y < 0 ? at.y - outline.y0 : out.y > 0 ? outline.y1 - at.y
                        : out.x < 0 ? at.x - outline.x0 : outline.x1 - at.x;
        const Point mouth = turned(out, back);
        const Footprint& footprint = problem.footprints[part.footprint];
        const auto across_x = footprint.flippable ? mirrors_across_x(footprint) : std::nullopt;
        part.top_only = !across_x.has_value();
        const Point rear = !across_x ? mouth : *across_x ? Point{-mouth.x, mouth.y} : Point{mouth.x, -mouth.y};
        part.edge = EdgeRule{mouth, rear, to_nm(constants::edge_reach.value), seat};
        part.top_only = part.top_only || placement[index].face == Face::top;
    }
}

void mark_connector_facts(const PcbModel& model, const Placement& placement, Problem& problem) {
    std::map<std::string, const PcbCheckInstance*> instances;
    for (const auto& instance : model.insts) instances[instance.ref] = &instance;
    for (Part& part : problem.parts) {
        const auto found = instances.find(part.reference);
        if (found == instances.end()) continue;
        const ConnectorFact* fact = connector_fact(model.connectors, found->second->value);
        if (!fact) continue;
        part.connector = true;
        if (fact->access) {
            part.access = to_nm(fact->access->side_mm);
            part.access_front = to_nm(fact->access->front_mm);
        }
        const auto face = mating_face_vector(*fact);
        if (face != std::pair<int, int>{0, 0}) {
            const PcbCheckInstance& instance = *found->second;
            const auto world = turn_point(face.first, instance.mirror ? -face.second : face.second, instance.rotation);
            const Point out{static_cast<Nm>(std::lround(world.first)), static_cast<Nm>(std::lround(world.second))};
            const std::size_t index = static_cast<std::size_t>(&part - problem.parts.data());
            const auto back = static_cast<Turn>((turn_count - static_cast<int>(placement[index].turn)) % turn_count);
            part.mouth = turned(out, back);
        }
        if (fact->mating && fact->mating->plug_width_mm) part.plug_width = to_nm(*fact->mating->plug_width_mm);
    }
}

}

void translate_gates(const PcbModel& model, const PcbPlacementGatePolicy& gates, Problem& problem) {
    using namespace placement_gates;
    std::map<std::string, std::map<std::string, std::size_t>> parts;
    std::map<std::string, std::size_t> all_parts;
    for (std::size_t index = 0; index < problem.parts.size(); ++index) {
        parts[problem.parts[index].group][problem.parts[index].reference] = index;
        all_parts.emplace(problem.parts[index].reference, index);
    }
    static const std::map<std::string, std::string> no_references;
    for (const auto& sheet : gates.wired_sheets) {
        const auto contract = gates.contracts.find(sheet);
        if (contract == gates.contracts.end()) continue;
        const auto references = gates.ref_maps.find(sheet);
        std::size_t position = 0;
        for (const auto& entry : array(opt(contract->second, "structures"))) {
            const Translator to{problem, sheet, references == gates.ref_maps.end() ? no_references : references->second,
                                parts[sheet], all_parts, sheet + "/" + str(entry, "type") + "#" + std::to_string(position++)};
            translate_structure(to, contract->second, entry);
        }
    }
    for (const auto& term : check_pcb_placement_flow(PcbCheckInput(model), gates).terms) {
        if (term.advisory || (term.kind != "far" && term.kind != "near_max")) continue;
        GroupGap rule;
        rule.first = term.subject;
        rule.limit = to_nm(term.bound);
        rule.source = term.kind + " " + term.subject + " -> " + term.target;
        if (term.kind == "far") {
            rule.second = root(term.target);
            rule.measure = GroupMeasure::centre_distance;
            rule.sense = Sense::at_least;
        } else {
            rule.second_is_core = term.target == "@som";
            rule.second = rule.second_is_core ? std::string() : term.target;
        }
        problem.constraints.group_gaps.push_back(std::move(rule));
    }
}

void reserve_thermal_fields(const PcbModel& model, const PcbEmitPolicy& policy, const Placement& placement,
                            Problem& problem) {
    const ThermalCopper copper = scan_thermal_copper(render_pcb(model, policy).document, "layout");
    std::set<std::string> outer;
    for (const char* layer : {"F.Cu", "B.Cu"}) outer.insert(layer);
    for (const auto& zone : copper.zones) {
        const bool pour = zone.filled && !zone.keepout && !zone.net_name.empty() && !zone.layers.empty() &&
                          std::all_of(zone.layers.begin(), zone.layers.end(),
                                      [&](const std::string& layer) { return outer.count(layer) != 0; });
        if (!pour) continue;
        const Box box{nearest_nm(zone.bbox[0]), nearest_nm(zone.bbox[1]), nearest_nm(zone.bbox[2]),
                      nearest_nm(zone.bbox.back())};
        if (std::any_of(problem.reserves.begin(), problem.reserves.end(),
                        [&](const Reserve& known) { return known.box == box; }))
            continue;
        problem.reserves.push_back({box, {}, zone.name});
        Reserve& reserve = problem.reserves.back();
        for (std::size_t index = 0; index < problem.parts.size(); ++index) {
            const Variant& variant = problem.footprints[problem.parts[index].footprint].on(placement[index].face);
            Box bound = placed(variant.gate_box, placement[index].at, placement[index].turn);
            if (variant.pad_hull) bound = united(bound, placed(*variant.pad_hull, placement[index].at, placement[index].turn));
            if (overlaps(bound, box)) reserve.members.push_back(index);
        }
        reserve_thermal_pour(model, policy, placement, problem, reserve, box, zone.name);
    }
}

void claim_via_fields(const PcbModel& model, const PcbEmitPolicy& policy, const Placement& placement, Problem& problem) {
    PcbEmitPolicy guarded = policy;
    const double eps_mm = to_mm(problem.rules.compare_guard) + via_claim_guard_mm.value;
    guarded.thermal_via_clear += eps_mm;
    guarded.hole_samenet_pad += eps_mm;
    guarded.thermal_via_h2h += eps_mm;
    guarded.thermal_via_edge += eps_mm;
    const auto fields = plan_preferred_thermal_vias(model, guarded, nullptr);
    if (fields.empty()) return;
    const Nm guard = problem.rules.compare_guard;
    problem.rules.via_pad = ceil_nm(policy.thermal_via_size / 2 + policy.thermal_via_clear) + guard;
    problem.rules.via_ground = ceil_nm(policy.thermal_via_drill / 2 + policy.hole_samenet_pad) + guard;
    problem.rules.via_hole = ceil_nm(policy.thermal_via_drill / 2 + policy.thermal_via_h2h) + guard;
    problem.rules.via_edge = ceil_nm(policy.thermal_via_edge) + guard;
    for (std::size_t net = 0; net < problem.nets.size(); ++net)
        if (problem.nets[net].name == thermal_ground_net()) problem.rules.via_net = static_cast<int>(net);
    for (const auto& field : fields) {
        const auto owner = std::find_if(problem.parts.begin(), problem.parts.end(),
                                        [&](const Part& part) { return part.reference == field.ref; });
        if (owner == problem.parts.end()) throw LayoutError("layout: thermal via field names no part: " + field.ref);
        const std::size_t index = static_cast<std::size_t>(owner - problem.parts.begin());
        const Pose& pose = placement[index];
        const Turn back = static_cast<Turn>((turn_count - static_cast<int>(pose.turn)) % turn_count);
        owner->via_face = pose.face;
        for (const auto& site : field.sites.chosen)
            owner->via_sites.push_back(
                turned(Point{nearest_nm(site.first) - pose.at.x, nearest_nm(site.second) - pose.at.y}, back));
    }
}

void mark_connectors(const PcbModel& model, const AdapterOptions& options, const Placement& placement,
                     Problem& problem) {
    mark_edge_connectors(model, options, placement, problem);
    mark_connector_facts(model, placement, problem);
    ConnectorRules& rules = problem.constraints.connectors;
    rules.overlap_slack = to_nm(constants::connector_overlap.value);
    rules.band_share = constants::band_share.value;
    rules.overmold_gap = to_nm(constants::overmold_gap.value);
    rules.boot_gap = to_nm(constants::boot_gap.value);
}

void mark_plug_paths(const PcbModel& model, const Placement& placement, Problem& problem) {
    for (std::size_t index = 0; index < problem.parts.size(); ++index) {
        const PcbCheckInstance& instance = model.insts[index];
        const PlugPathFact* fact = part_fact_for(model.plug_paths, instance.value, instance.footprint);
        if (!fact) continue;
        Part& part = problem.parts[index];
        const auto face = plug_path_vector(*fact);
        const auto world = turn_point(face.first, instance.mirror ? -face.second : face.second, instance.rotation);
        const Point out{static_cast<Nm>(std::lround(world.first)), static_cast<Nm>(std::lround(world.second))};
        const auto back = static_cast<Turn>((turn_count - static_cast<int>(placement[index].turn)) % turn_count);
        const Point here = turned(out, back);
        const Footprint& footprint = problem.footprints[part.footprint];
        const auto across_x = footprint.flippable ? mirrors_across_x(footprint) : std::nullopt;
        const Point there = !across_x ? here : *across_x ? Point{-here.x, here.y} : Point{here.x, -here.y};
        const bool top = placement[index].face == Face::top;
        part.plug = PlugRule{top ? here : there, top ? there : here, to_nm(fact->depth_mm),
                             fact->width_mm ? to_nm(*fact->width_mm) : Nm{0}, to_nm(fact->clear_height_mm)};
    }
}

}
