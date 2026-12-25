#include "route_pcb_internal.hpp"

#include <algorithm>

namespace schgen::route::pcb_detail {

namespace {

void parse_keepout_zone(const Sexpr& zone, const Sexpr& keepout, const Sexpr* points, const Box& hull,
                        const std::vector<std::size_t>& on, const std::set<std::string>& layer_prefixes,
                        std::map<std::string, Box>& iso_void_boxes, Board& board, ReadNotes& read) {
    const std::string iso_void_prefix = "ethernet_isolation_void_";
    const std::string iso_void_bridge_prefix = "ethernet_isolation_void_bridge_";
    const Sexpr* pour = child(keepout, "copperpour");
    if (pour && text_at(*pour, 1) == "not_allowed") {
        for (const std::size_t layer : on) board.rules.layers[layer].voids.push_back(hull);
        if (const Sexpr* name = child(zone, "name")) {
            const std::string zname = text_at(*name, 1);
            if (zname.rfind(iso_void_prefix, 0) == 0 && zname.rfind(iso_void_bridge_prefix, 0) != 0) {
                std::string ref = zname.substr(iso_void_prefix.size());
                const std::size_t sep = ref.rfind('_');
                if (sep != std::string::npos && layer_prefixes.count(ref.substr(sep + 1)) != 0)
                    ref = ref.substr(0, sep);
                if (!ref.empty()) iso_void_boxes.emplace(ref, hull);
            }
        }
    }
    const Sexpr* tracks = child(keepout, "tracks");
    if (!tracks || text_at(*tracks, 1) != "not_allowed") return;
    const Sexpr* name = child(zone, "name");
    for (const std::size_t layer : on) {
        ++read.keepouts;
        board.fixed.push_back({ItemKind::keepout, no_net, layer, layer, rectangle(hull), 0,
                               name ? text_at(*name, 1) : std::string("rule area"), 0});
    }
    if (points && children(*points, "xy").size() != core_limit)
        read.approximated.push_back("a rule area with a polygon outline is taken as its bounding rectangle");
}

void parse_plane_zone(const Sexpr& zone, const Sexpr* points, const std::vector<std::size_t>& on,
                      const std::map<int, int>& net_of, Board& board, ReadNotes& read) {
    const std::size_t rear = board.rules.layers.size() - 1;
    const int net = net_index(zone, net_of);
    if (net == no_net) return;
    const Sexpr* priority = child(zone, "priority");
    for (const std::size_t layer : on) {
        if (layer == 0 || layer == rear) continue;
        const Sexpr* joins = child(zone, "connect_pads");
        const Sexpr* spacing = joins ? child(*joins, "clearance") : nullptr;
        const Sexpr* thinnest = child(zone, "min_thickness");
        Region region{net, {}, priority ? static_cast<int>(need(*priority, 1, "zone priority")) : 0,
                      spacing ? nm(need(*spacing, 1, "zone clearance")) : 0,
                      thinnest ? nm(need(*thinnest, 1, "zone thickness")) : 0, 0};
        bool spoked = true;
        if (const SexprList* stated = joins ? std::get_if<SexprList>(&joins->v) : nullptr; stated && stated->size() > 1) {
            const Sexpr& mode = (*stated)[1];
            if (const auto* word = std::get_if<Sexpr::Sym>(&mode.v)) spoked = word->name == "thru_hole_only";
            else if (!std::holds_alternative<SexprList>(mode.v)) spoked = false;
        }
        if (spoked) {
            const Sexpr* fill = child(zone, "fill");
            const Sexpr* gap = fill ? child(*fill, "thermal_gap") : nullptr;
            if (!gap)
                throw RouteError("route: a zone on " + board.rules.layers[layer].name +
                                 " joins pads by spokes and states no thermal gap");
            region.relief = nm(need(*gap, 1, "zone thermal gap"));
        }
        for (const Sexpr* at : children(*points, "xy"))
            region.outline.push_back({nm(need(*at, 1, "zone corner")), nm(need(*at, 2, "zone corner"))});
        Layer& plane = board.rules.layers[layer];
        if (plane.kind != LayerKind::plane) ++read.planes;
        plane.kind = LayerKind::plane;
        if (plane.plane_net == no_net) plane.plane_net = net;
        plane.regions.push_back(std::move(region));
    }
}

}

std::map<std::string, std::size_t> parse_layers_and_stackup(const Sexpr& pcb, Board& board) {
    std::map<std::string, std::size_t> layer_of;
    const Sexpr* layers = child(pcb, "layers");
    if (!layers) throw RouteError("route: the board file states no layers");
    for (const Sexpr& entry : *list_of(*layers)) {
        const std::string name = text_at(entry, 1);
        if (name.size() <= std::string(copper_suffix).size() ||
            name.compare(name.size() - std::string(copper_suffix).size(), std::string::npos, copper_suffix) != 0)
            continue;
        layer_of.emplace(name, board.rules.layers.size());
        board.rules.layers.push_back({name, LayerKind::signal, no_net});
    }
    if (const Sexpr* setup = child(pcb, "setup")) {
        if (const Sexpr* stack = child(*setup, "stackup")) {
            for (const Sexpr* entry : children(*stack, "layer")) {
                const auto found = layer_of.find(text_at(*entry, 1));
                const Sexpr* thick = child(*entry, "thickness");
                if (found != layer_of.end() && thick)
                    board.rules.layers[found->second].copper = nm(need(*thick, 1, "copper thickness"));
            }
            std::optional<std::size_t> above;
            for (const Sexpr* entry : children(*stack, "layer")) {
                const auto found = layer_of.find(text_at(*entry, 1));
                const Sexpr* thick = child(*entry, "thickness");
                if (found != layer_of.end())
                    above = found->second;
                else if (above && thick && *above + 1 < board.rules.layers.size())
                    board.rules.layers[*above].below += nm(need(*thick, 1, "dielectric thickness"));
            }
        }
    }
    return layer_of;
}

std::map<int, int> parse_nets_and_rules(const Sexpr& pcb, const JsonNode& project, Board& board) {
    std::map<int, int> net_of;
    std::map<std::string, int> named;
    for (const Sexpr* entry : children(pcb, "net")) {
        const int number = static_cast<int>(need(*entry, 1, "net"));
        const std::string name = text_at(*entry, 2);
        if (number == 0 || name.empty()) continue;
        net_of.emplace(number, static_cast<int>(board.nets.size()));
        named.emplace(name, static_cast<int>(board.nets.size()));
        board.nets.push_back({name, 0});
    }
    const JsonNode& settings = member(project, "net_settings", "the file");
    std::map<std::string, std::size_t> class_of;
    const std::vector<JsonNode>& stated = member(settings, "classes", "net_settings").array_value;
    for (const bool wanted_default : {true, false})
        for (const JsonNode& entry : stated) {
            const std::string name = member(entry, "name", "a net class").string_value;
            if ((name == default_class) != wanted_default) continue;
            const ViaKind kind{name, length(entry, "via_diameter", "net class " + name),
                               length(entry, "via_drill", "net class " + name), 0, board.rules.layers.size() - 1};
            std::size_t via_index = 0;
            for (; via_index < board.rules.vias.size(); ++via_index)
                if (board.rules.vias[via_index].pad == kind.pad && board.rules.vias[via_index].drill == kind.drill) break;
            if (via_index == board.rules.vias.size()) board.rules.vias.push_back(kind);
            class_of.emplace(name, board.rules.classes.size());
            board.rules.classes.push_back({name, length(entry, "track_width", "net class " + name),
                                           length(entry, "clearance", "net class " + name), via_index, 0, 0});
            if (object_field(entry, "diff_pair_width") && object_field(entry, "diff_pair_gap")) {
                board.rules.classes.back().pair_width = length(entry, "diff_pair_width", "net class " + name);
                board.rules.classes.back().pair_gap = length(entry, "diff_pair_gap", "net class " + name);
            }
        }
    if (!class_of.count(default_class)) throw RouteError("route: the project file has no Default net class");
    if (const JsonNode* patterns = object_field(settings, "netclass_patterns"))
        for (const JsonNode& entry : patterns->array_value) {
            const auto net = named.find(member(entry, "pattern", "a net class pattern").string_value);
            const auto found = class_of.find(member(entry, "netclass", "a net class pattern").string_value);
            if (net != named.end() && found != class_of.end())
                board.nets[static_cast<std::size_t>(net->second)].net_class = found->second;
        }
    const JsonNode& rules =
        member(member(member(project, "board", "the file"), "design_settings", "board"), "rules", "design_settings");
    board.rules.edge_clearance = length(rules, "min_copper_edge_clearance", "rules");
    board.rules.hole_clearance = length(rules, "min_hole_clearance", "rules");
    board.rules.hole_spacing = length(rules, "min_hole_to_hole", "rules");
    board.rules.least_track = length(rules, "min_track_width", "rules");
    return net_of;
}

void parse_board_outline(const Sexpr& pcb, Board& board) {
    std::optional<Box> outline;
    for (const char* kind : {"gr_rect", "gr_line", "gr_poly", "gr_arc"})
        for (const Sexpr* entry : children(pcb, kind)) {
            const Sexpr* layer = child(*entry, "layer");
            if (!layer || text_at(*layer, 1) != "Edge.Cuts") continue;
            for (const char* point : {"start", "end", "mid"})
                if (const Sexpr* at = child(*entry, point))
                    widen_box_point(outline, {nm(need(*at, 1, "outline point")), nm(need(*at, 2, "outline point"))});
            if (const Sexpr* points = child(*entry, "pts"))
                for (const Sexpr* at : children(*points, "xy"))
                    widen_box_point(outline, {nm(need(*at, 1, "outline point")), nm(need(*at, 2, "outline point"))});
        }
    if (!outline) throw RouteError("route: the board file has no outline on Edge.Cuts");
    board.outline = *outline;
}

void parse_fixed_tracks(const Sexpr& pcb, const std::map<std::string, std::size_t>& layer_of,
                        const std::map<int, int>& net_of, Board& board, ReadNotes& read) {
    for (const Sexpr* entry : children(pcb, "segment")) {
        const Sexpr* start = child(*entry, "start");
        const Sexpr* end = child(*entry, "end");
        const Sexpr* width = child(*entry, "width");
        const Sexpr* layer = child(*entry, "layer");
        const auto found = layer ? layer_of.find(text_at(*layer, 1)) : layer_of.end();
        if (!start || !end || !width || found == layer_of.end())
            throw RouteError("route: a track in the board file is incomplete");
        ++read.tracks;
        board.fixed.push_back({ItemKind::track, net_index(*entry, net_of), found->second, found->second,
                               capsule({nm(need(*start, 1, "track")), nm(need(*start, 2, "track"))},
                                       {nm(need(*end, 1, "track")), nm(need(*end, 2, "track"))},
                                       nm(need(*width, 1, "track")) / 2),
                               0, copper_owner(*entry, "track"), 0});
    }
}

void parse_fixed_vias(const Sexpr& pcb, const std::map<std::string, std::size_t>& layer_of,
                      const std::map<int, int>& net_of, Board& board, ReadNotes& read) {
    for (const Sexpr* entry : children(pcb, "via")) {
        const Sexpr* at = child(*entry, "at");
        const Sexpr* size = child(*entry, "size");
        const Sexpr* drill = child(*entry, "drill");
        const Sexpr* span = child(*entry, "layers");
        if (!at || !size || !drill || !span) throw RouteError("route: a via in the board file is incomplete");
        const auto first = layer_of.find(text_at(*span, 1)), last = layer_of.find(text_at(*span, 2));
        if (first == layer_of.end() || last == layer_of.end())
            throw RouteError("route: a via names a layer the board does not have");
        ++read.vias;
        Item drilled_item{ItemKind::via, net_index(*entry, net_of), std::min(first->second, last->second),
                          std::max(first->second, last->second),
                          disc({nm(need(*at, 1, "via")), nm(need(*at, 2, "via"))}, nm(need(*size, 1, "via")) / 2),
                          nm(need(*drill, 1, "via")), copper_owner(*entry, "via"), 0};
        if (drilled_item.owner == "via") {
            const Sexpr* uuid = child(*entry, "uuid");
            const std::string id = uuid ? text_at(*uuid, 1) : std::string();
            const std::string routed_prefix = std::string(copper_identity) + routed_family + "-";
            if (!id.empty() && id.rfind(routed_prefix, 0) != 0) {
                bool thermal = false;
                if (drilled_item.net != no_net && static_cast<std::size_t>(drilled_item.net) < board.nets.size()) {
                    const NetClass& cls = board.rules.classes[board.nets[static_cast<std::size_t>(drilled_item.net)].net_class];
                    if (drilled_item.shape.radius > board.rules.vias[cls.via].pad / 2) thermal = true;
                }
                if (!thermal)
                    for (const Item& pad : board.fixed)
                        if (pad.kind == ItemKind::pad && in_own_pad(drilled_item, pad)) {
                            thermal = true;
                            break;
                        }
                if (thermal) drilled_item.owner = "thermal_via:" + id;
            }
        }
        board.fixed.push_back(std::move(drilled_item));
    }
}

std::map<std::string, Box> parse_zones(const Sexpr& pcb, const std::map<std::string, std::size_t>& layer_of,
                                       const std::map<int, int>& net_of, Board& board, ReadNotes& read) {
    std::set<std::string> layer_prefixes;
    for (const Layer& layer : board.rules.layers) layer_prefixes.insert(layer.name.substr(0, layer.name.find('.')));
    std::map<std::string, Box> iso_void_boxes;
    for (const Sexpr* zone : children(pcb, "zone")) {
        std::vector<std::size_t> on;
        for (const char* key : {"layer", "layers"})
            if (const Sexpr* listed = child(*zone, key))
                for (std::size_t index = 1; index < list_of(*listed)->size(); ++index) {
                    const auto found = layer_of.find(text_at(*listed, index));
                    if (found != layer_of.end()) on.push_back(found->second);
                }
        const Sexpr* polygon = child(*zone, "polygon");
        const Sexpr* points = polygon ? child(*polygon, "pts") : nullptr;
        std::optional<Box> hull;
        if (points)
            for (const Sexpr* at : children(*points, "xy"))
                widen_box_point(hull, {nm(need(*at, 1, "zone corner")), nm(need(*at, 2, "zone corner"))});
        if (!hull) continue;
        if (const Sexpr* keepout = child(*zone, "keepout"))
            parse_keepout_zone(*zone, *keepout, points, *hull, on, layer_prefixes, iso_void_boxes, board, read);
        else
            parse_plane_zone(*zone, points, on, net_of, board, read);
    }
    return iso_void_boxes;
}

}
