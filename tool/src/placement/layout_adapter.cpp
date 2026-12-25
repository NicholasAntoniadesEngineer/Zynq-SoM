#include "layout_adapter_internal.hpp"

namespace schgen::layout {
namespace adapter_detail {
namespace {

void init_board_and_rules(const PcbModel& model, const PcbEmitPolicy& policy, const AdapterOptions& options,
                          Problem& problem) {
    problem.board.origin = {to_nm(model.origin_x), to_nm(model.origin_y)};
    problem.board.width = to_nm(model.board_w);
    problem.board.height = to_nm(model.board_h);
    problem.board.fixed_outline = model.daughter_mode;
    if (model.som_core)
        problem.board.module_core = box_nm(model.som_core->x0, model.som_core->y0,
                                           model.som_core->x1, model.som_core->y1);
    if (model.som_keepout)
        problem.board.module_body = box_nm(model.som_keepout->x0, model.som_keepout->y0,
                                           model.som_keepout->x1, model.som_keepout->y1);
    problem.rules.edge_setback = to_nm(options.edge_setback);
    problem.rules.module_clearance = to_nm(constants::module_clearance.value);
    problem.rules.module_stack_height = to_nm(constants::module_stack_height.value);
    problem.rules.tall_module_clearance = problem.rules.module_clearance;
    problem.rules.dispersion_limit = ratsnest_dispersion_max;
    problem.rules.dispersion_floor = static_cast<std::size_t>(ratsnest_small_n);
    problem.rules.copper_clearance = to_nm(std::max(policy.default_clearance, policy.power_clearance));
    problem.rules.exit_width = ceil_nm(policy.default_track);
    problem.rules.exit_reach = ceil_nm(policy.signal_via_size + policy.default_clearance);
    problem.rules.exit_crowd = ceil_nm(policy.default_track + 2 * policy.default_clearance);
    problem.rules.exit_via = ceil_nm(policy.signal_via_size);
    problem.rules.exit_drill = ceil_nm(policy.signal_via_drill);
    problem.rules.exit_pins = static_cast<std::size_t>(route::constants::dense_pins.value);
    problem.rules.edge_clearance = to_nm(options.edge_clearance);
    problem.rules.plane_margin = to_nm(policy.gnd_plane_edge_back + constants::relief_reach.value);
}

std::map<std::string, std::size_t> bind_nets(const PcbModel& model, const PcbEmitPolicy& policy,
                                             const AdapterOptions& options, Problem& problem) {
    std::map<std::string, std::size_t> net_index;
    std::map<std::string, std::set<std::string>> net_sheets;
    std::map<std::string, std::set<std::size_t>> net_parts;
    for (std::size_t part_idx = 0; part_idx < model.insts.size(); ++part_idx) {
        const auto& instance = model.insts[part_idx];
        for (const auto& [pad, net] : instance.pad_nets) {
            (void)pad;
            if (!net.second.empty()) {
                net_index.emplace(net.second, 0);
                net_sheets[net.second].insert(instance.sheet);
                net_parts[net.second].insert(part_idx);
            }
        }
    }
    const bool power_layer = std::any_of(board_stackup().copper.begin(), board_stackup().copper.end(),
                                         [](const CopperLayer& layer) { return layer.role == CopperRole::power; });
    for (auto& [name, index] : net_index) {
        index = problem.nets.size();
        const Category category = category_of(model, policy, options, name);
        const double clearance = category == Category::power ? policy.power_clearance : policy.default_clearance;
        const bool is_ground = name == options.plane_net;
        const bool local_rail = !is_ground && (category == Category::power || category == Category::plane) &&
                                net_parts[name].size() <= static_cast<std::size_t>(local_rail_max_parts.value) &&
                                net_sheets[name].size() <= static_cast<std::size_t>(local_rail_max_sheets.value);
        const bool poured = !local_rail && category == Category::power && power_layer &&
                            net_sheets[name].size() >= static_cast<std::size_t>(constants::rail_spread.value);
        const auto net_class = model.netclass_of.find(name);
        const auto class_geom =
            net_class != model.netclass_of.end() ? model.classes.find(net_class->second) : model.classes.end();
        const bool fast = options.intent.fast_nets.count(name) != 0 ||
                          (class_geom != model.classes.end() && class_geom->second.has_value());
        const int pull = is_ground ? 0
                         : fast ? static_cast<int>(constants::fast_pull.value)
                         : local_rail ? (category == Category::power ? static_cast<int>(constants::power_pull.value) : 1)
                         : poured ? 0
                         : category == Category::power ? static_cast<int>(constants::power_pull.value) : 1;
        problem.nets.push_back({name, category, to_nm(clearance), {}, pull});
    }
    return net_index;
}

void bind_fixed_copper(const PcbModel& model, const std::map<std::string, std::size_t>& net_index, Problem& problem) {
    for (const auto& copper : model.copper) {
        Obstacle obstacle;
        const auto net = net_index.find(copper.net_name);
        obstacle.net = net == net_index.end() ? no_net : static_cast<int>(net->second);
        if (copper.kind == "via") {
            const Disc disc{{nearest_nm(copper.x), nearest_nm(copper.y)}, ceil_nm(copper.size / 2)};
            obstacle.disc = disc;
            obstacle.box = grown({disc.centre.x, disc.centre.y, disc.centre.x, disc.centre.y}, disc.radius);
            obstacle.top = obstacle.bottom = true;
        } else if (copper.kind == "segment") {
            const Point first{nearest_nm(copper.x1), nearest_nm(copper.y1)};
            const Point second{nearest_nm(copper.x2), nearest_nm(copper.y2)};
            obstacle.box = grown(spanning(first, second), ceil_nm(copper.width / 2));
            obstacle.top = copper.layer == "F.Cu";
            obstacle.bottom = copper.layer == "B.Cu";
        } else {
            throw LayoutError("layout: unknown fixed copper kind " + copper.kind);
        }
        problem.obstacles.push_back(obstacle);
    }
}

using FootprintKey = std::tuple<const PcbCheckFootprint*, Face, bool, bool, bool>;

std::size_t bind_footprint_variant(const PcbCheckInstance& instance, const PcbEmitPolicy& policy,
                                   const std::map<std::string, Twins>& twins, Face face, bool is_tp,
                                   std::map<FootprintKey, std::size_t>& footprint_index, ModelBinding& binding) {
    const bool overridden = model_overridden(instance, policy);
    const FootprintKey key = std::make_tuple(instance.mod.get(), face, instance.mirror, overridden, is_tp);
    auto found = footprint_index.find(key);
    if (found != footprint_index.end()) return found->second;
    Footprint footprint;
    footprint.key = instance.footprint + "@" + side_name(face) + (instance.mirror ? "/mirrored" : "");
    std::array<PcbCheckFootprintPtr, 2> documents;
    documents[face_slot(face)] = instance.mod;
    if (!overridden) documents[face_slot(opposite(face))] = opposite_document(instance, twins.at(instance.footprint));
    const auto& other_document = documents[face_slot(opposite(face))];
    Variant own = read_variant(*instance.mod);
    Variant other = other_document ? read_variant(*other_document) : own;
    if (is_tp) {
        if (own.court_boxes.empty()) own.court_boxes.push_back(own.gate_box);
        if (other.court_boxes.empty()) other.court_boxes.push_back(other.gate_box);
    }
    footprint.flippable = other_document != nullptr;
    footprint.top = face == Face::top ? own : other;
    footprint.bottom = face == Face::top ? other : own;
    const std::size_t id = binding.problem.footprints.size();
    footprint_index.emplace(key, id);
    binding.problem.footprints.push_back(std::move(footprint));
    binding.documents.push_back(std::move(documents));
    binding.mirrors_bottom.push_back(face == Face::top || instance.mirror);
    return id;
}

void bind_one_part(const PcbModel& model, const PcbCheckInstance& instance, std::size_t fp_id, Face face,
                   const std::map<std::string, std::size_t>& net_index, ModelBinding& binding) {
    Problem& problem = binding.problem;
    const Variant& variant = problem.footprints[fp_id].on(face);
    const PartClass part_class = part_class_of(instance);
    const int pins = static_cast<int>(instance.pad_nets.size());
    const bool mezzanine = part_class == PartClass::module_connector;
    const bool foreign = pcb_counts_as_crowder(instance.ref, instance.sheet, instance.module_connector, pins,
                                               instance.footprint, foreign_group);
    const bool own = pcb_counts_as_crowder(instance.ref, instance.sheet, instance.module_connector, pins,
                                           instance.footprint, instance.sheet);
    Part part;
    part.reference = instance.ref;
    part.group = instance.sheet;
    part.value = instance.value;
    part.footprint_name = instance.footprint;
    part.part_class = part_class;
    part.height = to_nm(part_height_of(instance).mm);
    part.footprint = fp_id;
    part.fanout_pins = pins;
    const int escape_nets = pcb_escape_nets(instance);
    part.fanout_need = to_nm(pcb_escape_need(escape_nets).first);
    part.fanout_subject = !mezzanine && escape_nets >= static_cast<int>(constants::fanout_floor.value);
    part.never_crowds = !foreign;
    part.cluster_passive = foreign && !own;
    const bool controlled = !controlled_net(instance, model).empty();
    const bool drilled = drilled_part(instance);
    part.top_only = (controlled && !board_stackup().ground_referenced(true)) ||
                    (presents_on_top(part_class) && !(model.daughter_mode && mezzanine)) ||
                    (face == Face::top && drilled);
    part.core_exempt = module_clearance_exempt(instance);
    part.cohesion_member = !part.core_exempt && !instance.at_module && part_class != PartClass::test_point;
    part.fixed = part.core_exempt || mezzanine;
    part.module = mezzanine;
    part.isolated = part_fact_for(model.isolation, instance.value, instance.footprint) != nullptr;
    part.field_sensitive = part_class == PartClass::crystal;
    const bool daughter_rear_passive =
        (part_class == PartClass::resistor || part_class == PartClass::capacitor) && part.height &&
        *part.height <= to_nm(constants::daughter_rear_height_limit.value);
    part.top_only = part.top_only || part.isolated ||
                    (model.daughter_mode && !mezzanine && !daughter_rear_passive) ||
                    (face == Face::top && part.height && *part.height > to_nm(constants::rear_height_limit.value));
    if (corner_mark(part_class))
        part.corner = corner_rule(problem.board, {to_nm(instance.x), to_nm(instance.y)});
    const std::size_t part_index = problem.parts.size();
    for (std::size_t pad = 0; pad < variant.pads.size(); ++pad) {
        const auto net = instance.pad_nets.find(variant.pads[pad].name);
        if (net == instance.pad_nets.end() || net->second.second.empty()) {
            part.pad_nets.push_back(no_net);
            continue;
        }
        const std::size_t index = net_index.at(net->second.second);
        part.pad_nets.push_back(static_cast<int>(index));
        problem.nets[index].pins.push_back({part_index, pad});
    }
    part.escape_top = escape_flags(problem.footprints[fp_id].top, part, problem);
    part.escape_bottom = escape_flags(problem.footprints[fp_id].bottom, part, problem);
    problem.parts.push_back(std::move(part));
    binding.placement.push_back({{to_nm(instance.x), to_nm(instance.y)}, turn_of(instance.rotation), face});
}

void bind_parts_and_footprints(const PcbModel& model, const PcbEmitPolicy& policy,
                               const std::map<std::string, std::size_t>& net_index, ModelBinding& binding) {
    const auto twins = twins_by_name(model);
    std::map<FootprintKey, std::size_t> footprint_index;
    for (const auto& instance : model.insts) {
        const Face face = face_named(instance.side);
        const PartClass part_class = part_class_of(instance);
        const std::size_t fp_id = bind_footprint_variant(instance, policy, twins, face,
                                                         part_class == PartClass::test_point, footprint_index, binding);
        bind_one_part(model, instance, fp_id, face, net_index, binding);
    }
}

void bind_test_point_taps(const AdapterOptions& options, Problem& problem) {
    for (std::size_t part = 0; part < problem.parts.size(); ++part) {
        if (problem.parts[part].part_class != PartClass::test_point) continue;
        for (std::size_t pad = 0; pad < problem.parts[part].pad_nets.size(); ++pad) {
            const int net = problem.parts[part].pad_nets[pad];
            if (net == no_net || problem.nets[static_cast<std::size_t>(net)].category == Category::plane) continue;
            problem.parts[part].field_sensitive = true;
            const std::string& name = problem.nets[static_cast<std::size_t>(net)].name;
            const bool fast = options.intent.fast_nets.count(name) != 0;
            problem.constraints.taps.push_back(
                {part, pad, net, to_nm(fast ? constants::fast_tap_reach.value : constants::tap_reach.value),
                 (fast ? "test point on fast net " : "test point on ") + name});
        }
    }
}

void bind_module_corridors(const PcbModel& model, Problem& problem) {
    for (std::size_t index = 0; index < model.insts.size(); ++index) {
        const auto& instance = model.insts[index];
        if (part_class_of(instance) != PartClass::module_connector) continue;
        const Box4 corridor = pcb_escape_corridor_board(*instance.mod, instance.x, instance.y, instance.rotation);
        const bool on_back = instance.side == "bottom" || instance.side == "B.Cu";
        problem.reserves.push_back({Box{nearest_nm(corridor.x0), nearest_nm(corridor.y0), nearest_nm(corridor.x1),
                                        nearest_nm(corridor.y1)},
                                    {index}, "escape corridor of " + instance.ref, false, !on_back});
    }
}

}
}

ModelBinding bind_model(const PcbModel& model, const PcbEmitPolicy& policy, const PcbPlacementGatePolicy* gates,
                        const AdapterOptions& options) {
    ModelBinding binding;
    Problem& problem = binding.problem;
    adapter_detail::init_board_and_rules(model, policy, options, problem);
    const std::map<std::string, std::size_t> net_index = adapter_detail::bind_nets(model, policy, options, problem);
    adapter_detail::bind_fixed_copper(model, net_index, problem);
    adapter_detail::bind_parts_and_footprints(model, policy, net_index, binding);
    problem.rules.compare_guard = static_cast<Nm>(constants::compare_guard.value);
    problem.rules.group_guard = static_cast<Nm>(constants::group_guard.value);
    adapter_detail::mark_connectors(model, options, binding.placement, problem);
    adapter_detail::mark_plug_paths(model, binding.placement, problem);
    adapter_detail::bind_test_point_taps(options, problem);
    adapter_detail::reserve_thermal_fields(model, policy, binding.placement, problem);
    adapter_detail::claim_via_fields(model, policy, binding.placement, problem);
    if (gates) adapter_detail::translate_gates(model, *gates, problem);
    adapter_detail::bind_module_corridors(model, problem);
    Intent intent = adapter_detail::resolved_intent(problem, binding.placement, options.intent, binding.unresolved);
    const std::vector<char> regulator = adapter_detail::apply_claim_roles(problem, intent);
    adapter_detail::mark_crystal_passives(problem);
    adapter_detail::mark_sense_passives(options, problem);
    std::vector<char> bound(problem.parts.size(), 0);
    for (const PadGap& rule : problem.constraints.pad_gaps) bound[rule.anchor] = bound[rule.member] = 1;
    for (const NearestGap& rule : problem.constraints.nearest_gaps) {
        bound[rule.anchor] = 1;
        for (const std::size_t member : rule.members) bound[member] = 1;
    }
    intent.paths = heavy_paths(problem, intent,
                               {options.pin_amps, options.sense_taps, ceil_nm(policy.power_track),
                                to_nm(board_stackup().copper.front().thickness_mm), hold_policy().owner_reach,
                                to_nm(constants::sense_reach.value)},
                               bound);
    adapter_detail::mark_thermal_hot(policy, intent, regulator, problem);
    derive_ownership(problem, binding.placement, hold_policy(), intent);
    apply_density(problem, options.density);
    validate(problem, binding.placement);
    return binding;
}

std::string GateVerdict::text() const {
    const auto word = [](bool pass) { return pass ? "pass" : "FAIL"; };
    return std::string("fanout=") + word(fanout) + " mechanical=" + word(mechanical) + " on_board=" +
           word(on_board) + " grouped=" + word(grouped) + " contracts=" + word(contracts) + " spacing=" +
           word(spacing) + " integrity=" + word(integrity) + " plug_paths=" + word(plug_paths);
}

GateVerdict judge_model(const PcbPlacementInput& inputs, const PcbModel& model) {
    const PcbCheckInput input(model);
    const auto ratsnest = check_ratsnest(input);
    const PlacementIntegrityResult integrity = check_placement_integrity(input, model, authored_intent(inputs));
    const ConnectorSpacingResult spacing = check_connector_spacing(input);
    const bool placed_spacing = spacing.ok_as_placed();
    return {check_fanout(input, 0).ok, check_placement_mech(input).ok, ratsnest.off_board.empty(),
            ratsnest.dispersed.empty(), check_pcb_placement_gates(inputs, model).ok(),
            spacing.ok, integrity.ok, integrity.placement_ok, placed_spacing, check_plug_paths(input, model.som_keepout).ok};
}

PlanFigures plan_of(const PcbPlacementInput& inputs, const PcbModel& model, const PcbEmitPolicy& policy,
                    const AdapterOptions& options) {
    const PcbPlacementGatePolicy gates = pcb_placement_gate_policy(inputs);
    const ModelBinding binding = bind_model(model, policy, &gates, options);
    return plan_figures(binding.problem, binding.placement);
}

TestPointResult check_test_points(const PcbPlacementInput& inputs, const PcbModel& model, const PcbEmitPolicy& policy,
                                  const AdapterOptions& options) {
    const PcbPlacementGatePolicy gates = pcb_placement_gate_policy(inputs);
    const ModelBinding binding = bind_model(model, policy, &gates, options);
    const Kernel kernel(binding.problem, binding.placement);
    TestPointResult result;
    for (const Tap& rule : binding.problem.constraints.taps) {
        const TapFigure figure = kernel.tap_figure(rule);
        TestPointRow row;
        row.reference = binding.problem.parts[rule.part].reference;
        row.net = binding.problem.nets[static_cast<std::size_t>(rule.net)].name;
        row.limit = to_mm(rule.limit);
        row.rear = binding.placement[rule.part].face == Face::bottom;
        row.allowance = to_mm(figure.allowance);
        row.met = figure.met;
        if (figure.stub) {
            row.stub = *figure.stub / constants::nano_scale.value;
            row.nearest = binding.problem.parts[figure.nearest].reference;
        }
        if (figure.detour) row.detour = *figure.detour / constants::nano_scale.value;
        result.ok = result.ok && row.met;
        result.rows.push_back(std::move(row));
    }
    std::stable_sort(result.rows.begin(), result.rows.end(), [](const TestPointRow& a, const TestPointRow& b) {
        if (a.met != b.met) return !a.met;
        return a.reference < b.reference;
    });
    return result;
}

std::string TestPointResult::summary() const {
    std::ostringstream text;
    const auto over = static_cast<std::size_t>(
        std::count_if(rows.begin(), rows.end(), [](const TestPointRow& row) { return !row.met; }));
    const auto rear = static_cast<std::size_t>(
        std::count_if(rows.begin(), rows.end(), [](const TestPointRow& row) { return row.rear; }));
    text << "TEST POINT GATE: " << (ok ? "PASS" : "FAIL") << "\n"
         << "  a test point sits within its limit of another pad of its net, or adds no more than its limit to the path between two of them, on either face;\n"
         << "  beside a module connector pin the limit counts from the edge of the area kept clear for that connector (the module on top, its escape corridor on the rear)\n"
         << "  test points on routed nets: " << rows.size() << " (" << over << " over their limit, " << rear << " on the rear face); test points on plane nets connect by a via and are not listed\n";
    for (const TestPointRow& row : rows) {
        text << "    " << (row.met ? "OK   " : "OVER ") << row.reference << " (" << (row.rear ? "rear" : "top") << ") on " << row.net << ": ";
        if (row.stub) text << "stub " << *row.stub << " mm to " << row.nearest;
        else text << "no other pad on its net";
        if (row.detour) text << ", detour " << *row.detour << " mm";
        text << ", limit " << row.limit << " mm";
        if (row.allowance > 0) text << " plus " << row.allowance << " mm to leave the module connector's keep-out";
        text << "\n";
    }
    return text.str();
}

PcbModel model_with(const PcbModel& base, const ModelBinding& binding, const Placement& placement) {
    return model_with(base, binding, placement, binding.problem.board);
}

PcbModel model_with(const PcbModel& base, const ModelBinding& binding, const Placement& placement,
                    const Board& board) {
    validate(binding.problem, placement);
    if (base.insts.size() != placement.size())
        throw LayoutError("layout: placement does not match the base model");
    PcbModel model = base;
    if (board.outline() != binding.problem.board.outline()) {
        model.origin_x = to_mm(board.origin.x);
        model.origin_y = to_mm(board.origin.y);
        model.board_w = to_mm(board.width);
        model.board_h = to_mm(board.height);
    }
    model.n_top = model.n_bottom = 0;
    for (std::size_t index = 0; index < placement.size(); ++index) {
        const Pose& pose = placement[index];
        auto& instance = model.insts[index];
        if (pose != binding.placement[index]) {
            const std::size_t footprint = binding.problem.parts[index].footprint;
            const auto& document = binding.documents[footprint][adapter_detail::face_slot(pose.face)];
            if (!document) throw LayoutError("layout: no footprint variant for " + instance.ref);
            instance.x = to_mm(pose.at.x);
            instance.y = to_mm(pose.at.y);
            instance.rotation = degrees_of(pose.turn);
            if (pose.face != binding.placement[index].face) {
                instance.side = adapter_detail::side_name(pose.face);
                instance.mod = document;
                instance.mirror = pose.face == Face::bottom && binding.mirrors_bottom[footprint];
            }
        }
        if (instance.side == "bottom") ++model.n_bottom;
        else ++model.n_top;
    }
    return model;
}

}
