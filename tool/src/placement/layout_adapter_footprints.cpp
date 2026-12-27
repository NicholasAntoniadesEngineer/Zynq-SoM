#include "layout_adapter_internal.hpp"

namespace schgen::layout::adapter_detail {

namespace {

const SexprList* as_list(const Sexpr& node) { return std::get_if<SexprList>(&node.v); }

std::string as_text(const Sexpr& node) {
    if (const auto* text = std::get_if<std::string>(&node.v)) return *text;
    if (const auto* symbol = std::get_if<Sexpr::Sym>(&node.v)) return symbol->name;
    return {};
}

const SexprList* child(const SexprList& items, std::string_view name) {
    for (const auto& item : items) {
        const auto* list = as_list(item);
        if (list && !list->empty() && as_text(list->front()) == name) return list;
    }
    return nullptr;
}

double number_at(const SexprList& items, std::size_t index, const std::string& what) {
    if (items.size() <= index || !std::holds_alternative<double>(items[index].v))
        throw LayoutError("layout: number required for " + what);
    return std::get<double>(items[index].v);
}

void read_courtyard(const PcbCheckFootprint& footprint, Variant& variant) {
    const auto* root = as_list(footprint.document);
    if (!root) throw LayoutError("layout: footprint document is not a list: " + footprint.source);
    bool other_shapes = false;
    for (const auto& node : *root) {
        const auto* item = as_list(node);
        if (!item || item->empty()) continue;
        const std::string kind = as_text(item->front());
        if (!starts_with(kind, "fp_")) continue;
        const auto* layer = child(*item, "layer");
        if (!layer || layer->size() <= first_field ||
            as_text((*layer)[first_field]).find("CrtYd") == std::string::npos)
            continue;
        const auto* centre = child(*item, "center");
        const auto* rim = child(*item, "end");
        if (kind != "fp_circle" || !centre || !rim) {
            other_shapes = true;
            continue;
        }
        const double x = number_at(*centre, first_field, "circle centre");
        const double y = number_at(*centre, second_field, "circle centre");
        double radius = std::hypot(number_at(*rim, first_field, "circle end") - x,
                                   number_at(*rim, second_field, "circle end") - y);
        const SexprList* width = nullptr;
        if (const auto* stroke = child(*item, "stroke")) width = child(*stroke, "width");
        if (!width) width = child(*item, "width");
        if (width && width->size() > first_field && std::holds_alternative<double>((*width)[first_field].v))
            radius += std::max(0.0, std::get<double>((*width)[first_field].v)) / 2.0;
        variant.court_discs.push_back({{nearest_nm(x), nearest_nm(y)}, ceil_nm(radius)});
    }
    if (other_shapes || variant.court_discs.empty()) variant.court_boxes.push_back(variant.gate_box);
}

std::vector<std::string> pad_forms(const PcbCheckFootprint& footprint) {
    std::vector<std::string> forms;
    for (const auto& node : *as_list(footprint.document)) {
        const auto* item = as_list(node);
        if (item && item->size() > form_field && as_text(item->front()) == "pad")
            forms.push_back(as_text((*item)[form_field]));
    }
    if (forms.size() != footprint.pads.size())
        throw LayoutError("layout: pad list of " + footprint.source + " disagrees with its document");
    return forms;
}

void primitive_extent(const SexprList& node, double& reach_x, double& reach_y, double& low_x, double& low_y,
                      bool& found) {
    if (node.size() > second_field && as_text(node.front()) == "xy") {
        const double x = number_at(node, first_field, "primitive point");
        const double y = number_at(node, second_field, "primitive point");
        reach_x = found ? std::max(reach_x, x) : x;
        reach_y = found ? std::max(reach_y, y) : y;
        low_x = found ? std::min(low_x, x) : x;
        low_y = found ? std::min(low_y, y) : y;
        found = true;
        return;
    }
    for (const auto& item : node)
        if (const auto* list = as_list(item)) primitive_extent(*list, reach_x, reach_y, low_x, low_y, found);
}

std::vector<std::optional<Box>> pad_lands(const PcbCheckFootprint& footprint) {
    std::vector<std::optional<Box>> lands;
    for (const auto& node : *as_list(footprint.document)) {
        const auto* item = as_list(node);
        if (!item || item->empty() || as_text(item->front()) != "pad") continue;
        lands.emplace_back();
        const auto* primitives = child(*item, "primitives");
        const auto* at = child(*item, "at");
        if (!primitives || !at) continue;
        double high_x = 0, high_y = 0, low_x = 0, low_y = 0, stroke = 0;
        bool found = false;
        primitive_extent(*primitives, high_x, high_y, low_x, low_y, found);
        if (!found) continue;
        for (const auto& shape : *primitives)
            if (const auto* list = as_list(shape))
                if (const auto* width = child(*list, "width"))
                    stroke = std::max(stroke, number_at(*width, first_field, "primitive width"));
        const double x = number_at(*at, first_field, "pad position");
        const double y = number_at(*at, second_field, "pad position");
        const bool turned_pad = at->size() > turn_field && number_at(*at, turn_field, "pad rotation") != 0.0;
        if (turned_pad) {
            const double reach = std::max(std::hypot(low_x, low_y),
                                          std::max(std::hypot(low_x, high_y),
                                                   std::max(std::hypot(high_x, low_y), std::hypot(high_x, high_y))));
            low_x = low_y = -reach;
            high_x = high_y = reach;
        }
        const double margin = stroke / 2;
        lands.back() = Box{-ceil_nm(-(x + low_x - margin)), -ceil_nm(-(y + low_y - margin)),
                           ceil_nm(x + high_x + margin), ceil_nm(y + high_y + margin)};
    }
    if (lands.size() != footprint.pads.size())
        throw LayoutError("layout: pad list of " + footprint.source + " disagrees with its document");
    return lands;
}

PcbCheckFootprintPtr flipped_document(const PcbCheckFootprintPtr& source, bool to_mirror) {
    Sexpr flipped = mirrored_footprint(source->document);
    const std::filesystem::path origin(source->source);
    std::string library = origin.parent_path().filename().string();
    const std::string suffix = ".pretty";
    if (library.size() >= suffix.size() &&
        library.compare(library.size() - suffix.size(), suffix.size(), suffix) == 0)
        library.resize(library.size() - suffix.size());
    const std::string stem = to_mirror ? (library + "__" + origin.stem().string() + ".kicad_mod")
                                       : origin.filename().string();
    const std::string path =
        (std::filesystem::path(to_mirror ? ".mirrored_fp" : ".unmirrored_fp") / stem).string();
    return pcb_check_footprint(path, sexpr_dumps(flipped) + "\n", std::move(flipped));
}

}

std::size_t face_slot(Face face) { return face == Face::top ? 0 : 1; }

bool starts_with(const std::string& text, std::string_view head) {
    return text.size() >= head.size() && text.compare(0, head.size(), head) == 0;
}

Face face_named(const std::string& side) {
    if (side == "top") return Face::top;
    if (side == "bottom") return Face::bottom;
    throw LayoutError("layout: unknown side " + side);
}

std::string side_name(Face face) { return face == Face::top ? "top" : "bottom"; }

Variant read_variant(const PcbCheckFootprint& footprint) {
    if (!footprint.bbox) throw LayoutError("layout: footprint has no courtyard extent: " + footprint.source);
    Variant variant;
    variant.gate_box = box_nm(footprint.bbox->x0, footprint.bbox->y0, footprint.bbox->x1, footprint.bbox->y1);
    if (!footprint.body) throw LayoutError("layout: footprint has no body or pad extent: " + footprint.source);
    variant.body_box = box_nm(footprint.body->x0, footprint.body->y0, footprint.body->x1, footprint.body->y1);
    read_courtyard(footprint, variant);
    const auto forms = pad_forms(footprint);
    const auto lands = pad_lands(footprint);
    const auto drilled = scan_mod_pads(footprint.document);
    if (drilled.size() != footprint.pads.size())
        throw LayoutError("layout: drill list of " + footprint.source + " disagrees with its pad list");
    for (const auto& [name, type, x, y, rotation, width, height] : footprint.pads) {
        const auto half = pad_half_extent(width, height, rotation);
        const Point centre{nearest_nm(x), nearest_nm(y)};
        const Nm reach_x = ceil_nm(half.first), reach_y = ceil_nm(half.second);
        PadShape pad;
        pad.name = name;
        pad.centre = centre;
        pad.box = {centre.x - reach_x, centre.y - reach_y, centre.x + reach_x, centre.y + reach_y};
        pad.through = type == "thru_hole" || type == "np_thru_hole";
        pad.drill = ceil_nm(std::get<6>(drilled[variant.pads.size()]));
        if (forms[variant.pads.size()] == "circle") pad.radius = ceil_nm(std::max(width, height) / 2);
        if (const auto& land = lands[variant.pads.size()]) pad.land = united(pad.box, *land);
        variant.pad_hull = variant.pad_hull ? united(*variant.pad_hull, pad.copper()) : pad.copper();
        variant.pads.push_back(std::move(pad));
    }
    index_names(variant);
    return variant;
}

bool corner_mark(PartClass part_class) {
    return part_class == PartClass::mounting_hole || part_class == PartClass::fiducial;
}

Category category_of(const PcbModel& model, const PcbEmitPolicy& policy, const AdapterOptions& options,
                     const std::string& net) {
    if (net == options.plane_net) return Category::plane;
    const auto found = model.netclass_of.find(net);
    if (found != model.netclass_of.end() && found->second == policy.power_class) return Category::power;
    return Category::signal;
}

bool model_overridden(const PcbCheckInstance& instance, const PcbEmitPolicy& policy) {
    const ModelOverrideFact* found = part_fact_for(policy.model_overrides, instance.value, instance.footprint);
    return found && found->footprint == instance.footprint;
}

std::map<std::string, Twins> twins_by_name(const PcbModel& model) {
    std::map<std::string, Twins> twins;
    for (const auto& instance : model.insts) {
        if (!instance.mod) throw LayoutError("layout: unresolved footprint for " + instance.ref);
        Twins& entry = twins[instance.footprint];
        if (instance.mirror) {
            if (!entry.mirrored) entry.mirrored = instance.mod;
        } else if (!entry.plain) {
            entry.plain = instance.mod;
        }
    }
    return twins;
}

PcbCheckFootprintPtr opposite_document(const PcbCheckInstance& instance, const Twins& twins) {
    if (instance.side == "bottom") {
        if (!instance.mirror) return instance.mod;
        if (twins.plain) return twins.plain;
        try {
            return flipped_document(instance.mod, false);
        } catch (const MirrorUnsupported&) {
            return nullptr;
        }
    }
    if (twins.mirrored) return twins.mirrored;
    try {
        return flipped_document(instance.mod, true);
    } catch (const MirrorUnsupported&) {
        return nullptr;
    }
}

std::array<bool, edge_count> escape_flags(const Variant& variant, const Part& part, const Problem& problem) {
    std::vector<PcbEscapePad> pads;
    for (std::size_t name = 0; name < variant.names.size(); ++name) {
        bool connected = false, through = false, plane = false;
        for (std::size_t pad = 0; pad < variant.pads.size(); ++pad) {
            if (variant.pads[pad].name != variant.names[name]) continue;
            through = through || variant.pads[pad].through;
            if (part.pad_nets[pad] == no_net) continue;
            connected = true;
            plane = plane || problem.nets[static_cast<std::size_t>(part.pad_nets[pad])].name == pcb_ground_plane_net;
        }
        const Box& box = variant.name_boxes[name];
        pads.push_back({Box4{to_mm(box.x0), to_mm(box.y0), to_mm(box.x1), to_mm(box.y1)},
                        connected && !(through && plane)});
    }
    const Box& gate = variant.body_box;
    const PcbEscapeSides sides = pcb_escape_sides(
        Box4{to_mm(gate.x0), to_mm(gate.y0), to_mm(gate.x1), to_mm(gate.y1)}, pads, constants::escape_tie.value);
    return {sides.north, sides.south, sides.west, sides.east};
}

std::optional<CornerRule> corner_rule(const Board& board, Point at) {
    CornerRule rule;
    rule.east = 2 * (at.x - board.origin.x) > board.width;
    rule.south = 2 * (at.y - board.origin.y) > board.height;
    const std::array<std::pair<Nm, Nm>, 2> choices{
        std::make_pair(to_nm(constants::hole_inset.value), to_nm(quantization_policy::kGridMm)),
        std::make_pair(to_nm(constants::mark_inset.value), Nm{0})};
    for (const auto& [inset, grid] : choices) {
        rule.inset = {rule.east ? -inset : inset, rule.south ? -inset : inset};
        rule.grid = grid;
        if (corner_site(board, rule) == at) return rule;
    }
    return std::nullopt;
}

}
