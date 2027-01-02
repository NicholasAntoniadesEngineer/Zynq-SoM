#include "schgen/layout_geometry.hpp"
#include "schgen/pack.hpp"
#include "schgen/turn.hpp"
#include "schgen/stackup.hpp"
#include "pcb_emit_internal.hpp"
#include "schgen/label_seats.hpp"
#include "schgen/named_constant.hpp"
#include "schgen/route_search.hpp"
#include "schgen/schematic.hpp"
#include <array>
#include <set>

namespace schgen {
using namespace pcb_emission;
namespace {
constexpr NamedConstant iso_bridge_max_span_mm{"iso_bridge_max_span_mm", 15.0, "mm", "policy",
    "maximum facing corridor gap between two isolated components to emit Ethernet isolation bridge voids and inner keepouts"};
constexpr NamedConstant iso_bridge_pad_reach_mm{"iso_bridge_pad_reach_mm", 1.0, "mm", "policy",
    "corridor expansion margin when scanning small termination parts inside an Ethernet isolation bridge"};
constexpr NamedConstant iso_bridge_face_depth_mm{"iso_bridge_face_depth_mm", 4.0, "mm", "policy",
    "inward depth from the corridor-facing edge of an isolated component body within which attached line-side nets are permitted inside the bridge"};
constexpr NamedConstant iso_bridge_non_iso_clear_mm{"iso_bridge_non_iso_clear_mm", 0.5, "mm", "policy",
    "minimum clearance margin kept when trimming an isolation bridge corridor box away from nearby non-isolated pads"};
constexpr NamedConstant iso_bridge_small_part_pins{"iso_bridge_small_part_pins", 2, "pins", "policy",
    "maximum pad count of a discrete termination component whose corridor-contained pads propagate allowed nets across the isolation bridge"};
constexpr NamedConstant iso_bridge_passes{"iso_bridge_passes", 3, "passes", "policy",
    "fixed-point propagation passes over small corridor components for isolation bridge net collection"};
constexpr NamedConstant iso_bridge_max_net_pins{"iso_bridge_max_net_pins", 12, "pins", "policy",
    "maximum pin degree of a private secondary-side termination net eligible for Ethernet isolation bridge propagation"};
constexpr NamedConstant fine_pitch_via_max_mm{"fine_pitch_via_max_mm", 0.35, "mm", "policy",
    "maximum signal via diameter for fine-pitch high-density multilayer plane web and anti-pad geometry"};
constexpr NamedConstant fine_pitch_pour_clearance_mm{"fine_pitch_pour_clearance_mm", 0.125, "mm", "policy",
    "minimum inner-plane anti-pad clearance for fine-pitch vias preserving standard hole-to-copper spacing"};
constexpr NamedConstant fine_pitch_zone_min_thickness_mm{"fine_pitch_zone_min_thickness_mm", 0.10, "mm", "policy",
    "minimum inner-plane zone copper web thickness for fine-pitch via arrays exceeding fabricator minimum feature width"};
[[maybe_unused]] constexpr std::array pcb_emit_local_registry{
    iso_bridge_max_span_mm, iso_bridge_pad_reach_mm, iso_bridge_face_depth_mm,
    iso_bridge_non_iso_clear_mm, iso_bridge_small_part_pins, iso_bridge_passes, iso_bridge_max_net_pins,
    fine_pitch_via_max_mm, fine_pitch_pour_clearance_mm, fine_pitch_zone_min_thickness_mm};
bool box_inside_any(const Box4& pb, const std::array<Box4, 3>& regions) {
    return std::any_of(regions.begin(), regions.end(), [&](const Box4& v) {
        return pb.x0 >= v.x0 && pb.x1 <= v.x1 && pb.y0 >= v.y0 && pb.y1 <= v.y1;
    });
}
void trim_sec_box_against_pad(Box4& box, const Box4& keep, const Box4& pb, const Box4& inflated) {
    const auto area = [](const Box4& b) {
        return (b.x1 > b.x0 && b.y1 > b.y0) ? (b.x1 - b.x0) * (b.y1 - b.y0) : 0.0;
    };
    const auto try_cut = [&](const Box4& cut, bool require_keep) -> bool {
        std::array<Box4, 4> cands{
            Box4{std::max(box.x0, cut.x1), box.y0, box.x1, box.y1},
            Box4{box.x0, box.y0, std::min(box.x1, cut.x0), box.y1},
            Box4{box.x0, std::max(box.y0, cut.y1), box.x1, box.y1},
            Box4{box.x0, box.y0, box.x1, std::min(box.y1, cut.y0)}};
        double best_area = 0.0;
        Box4 best{};
        bool found = false;
        for (const Box4& c : cands) {
            const double a = area(c);
            if (a <= best_area) continue;
            if (require_keep && (c.x0 > keep.x0 || c.x1 < keep.x1 || c.y0 > keep.y0 || c.y1 < keep.y1)) continue;
            best_area = a;
            best = c;
            found = true;
        }
        if (found) box = best;
        return found;
    };
    if (!try_cut(inflated, true) && !try_cut(pb, true) && !try_cut(inflated, false))
        try_cut(pb, false);
}
Sexpr emit_setup_node(const PcbModel &m, const PcbEmitPolicy &p) {
    SexprList items{sym("setup"), emit_stackup_node(), node("pad_to_mask_clearance", {num(0)}),
                    node("allow_soldermask_bridges_in_footprints", {sym("yes")})};
    if (p.capped_vias) {
        items.push_back(node("capping", {sym("yes")}));
        items.push_back(node("filling", {sym("yes")}));
    }
    items.push_back(node("aux_axis_origin", {num(m.origin_x), num(m.origin_y)}));
    return Sexpr{std::move(items)};
}
}
const PcbEmitPolicy &default_pcb_emit_policy() {
    static const PcbEmitPolicy policy = [] {
        PcbEmitPolicy p;
        for (const auto &[_, need] : default_thermal_policy().pour_needs)
            p.thermal_credit_needs.push_back(need);
        return p;
    }();
    return policy;
}
Box4 ground_plane_box(double origin_x, double origin_y, double width, double height, double edge_back) {
    return {origin_x + edge_back, origin_y + edge_back, origin_x + width - edge_back, origin_y + height - edge_back};
}
Box4 thermal_pour_local(const Box4& pour, bool mirror) {
    return mirror ? Box4{pour.x0, 0.0 - pour.y1, pour.x1, 0.0 - pour.y0} : pour;
}
std::vector<std::pair<double, double>> thermal_pour_corners(const Box4& local, double rotation, double x, double y,
                                                            const Box4& plane) {
    return corners_rot(local, rotation, x, y, plane.x0, plane.y0, plane.x1, plane.y1, 3);
}
Box4 thermal_pour_extent(const Box4& pour, bool mirror, double rotation, double x, double y, const Box4& plane) {
    const auto corners = thermal_pour_corners(thermal_pour_local(pour, mirror), rotation, x, y, plane);
    Box4 extent{corners.front().first, corners.front().second, corners.front().first, corners.front().second};
    for (const auto& [cx, cy] : corners) {
        extent.x0 = std::min(extent.x0, cx);
        extent.y0 = std::min(extent.y0, cy);
        extent.x1 = std::max(extent.x1, cx);
        extent.y1 = std::max(extent.y1, cy);
    }
    return extent;
}
DrcFloors drc_floors_of(const FabricationSelection &selection) {
    const auto &profile = selection.profile;
    return {profile.number(fabricator_key::hole_pad), profile.number(fabricator_key::silk_height),
            profile.number(fabricator_key::silk_line), selection.outer_value(fabricator_key::mask_bridge),
            profile.number(fabricator_key::silk_pad)};
}
PcbEmitPolicy pcb_emit_policy(const ProjectConfig &c) {
    auto p = default_pcb_emit_policy();
    const auto &fabrication = board_fabrication();
    p.drc_floors = drc_floors_of(fabrication);
    p.capped_vias = static_cast<double>(board_stackup().copper.size()) >=
        fabrication.profile.number(fabricator_key::via_capped_layers);
    if (c.signal_via_drill_mm)
        p.signal_via_drill = std::max(*c.signal_via_drill_mm, fabrication.profile.number(fabricator_key::via_hole_min));
    p.signal_via_size = layout::to_mm(layout::to_nm(p.signal_via_drill) + layout::to_nm(fabrication.profile.number(fabricator_key::via_over_hole_preferred)));
    const double mask_dam = route::constants::pad_mask_dam.value / layout::constants::nano_scale.value;
    p.hole_samenet_pad = std::max(p.hole_samenet_pad, (p.thermal_via_size - p.thermal_via_drill) / 2.0 + mask_dam);
    const double fab_trace = fabrication.outer_value(fabricator_key::trace);
    const double fab_space = fabrication.outer_value(fabricator_key::space);
    p.default_track = c.default_track_mm ? std::max(*c.default_track_mm, fab_trace) : std::max(0.10, fab_trace);
    p.default_clearance = c.default_clearance_mm ? std::max(*c.default_clearance_mm, fab_space) : std::max(0.10, fab_space);
    p.power_clearance = c.power_clearance_mm ? std::max(*c.power_clearance_mm, fab_space) : std::max(0.15, fab_space);
    if (c.power_track_mm)
        p.power_track = std::max(*c.power_track_mm, fab_trace);
    if (p.signal_via_size <= fine_pitch_via_max_mm.value) {
        p.pour_clearance = std::max(fine_pitch_pour_clearance_mm.value, fab_space);
        p.gnd_plane_clearance = p.pour_clearance;
        p.zone_min_thickness = std::max(fine_pitch_zone_min_thickness_mm.value, fab_trace);
    } else {
        p.pour_clearance = std::max(0.15, fab_space);
        p.gnd_plane_clearance = p.pour_clearance;
    }
    p.silk_to_floor = true;
    p.title_inside = true;
    p.interface_reference_labels_only = true;
    p.labels = c.labels;
    p.board_stem = c.file_stem;
    p.connectors = c.connectors;
    p.header_descriptions = c.header_desc;
    p.switch_descriptions = c.switch_desc;
    p.isolation = c.isolation;
    p.thermal_copper = c.thermal_copper;
    p.regulators = c.regulators;
    p.model_overrides = c.model_overrides;
    p.footprint_aliases = c.footprint_aliases;
    return p;
}
std::optional<PcbThermalCopperSpec> thermal_copper_spec(const PcbEmitPolicy &p, const std::string &value) {
    const ThermalFieldFact *field = thermal_field_for(p.thermal_copper, p.regulators, value);
    if (!field)
        return std::nullopt;
    return PcbThermalCopperSpec{field->via_offsets_mm, static_cast<std::size_t>(field->max_vias),
                                {field->pour_box_mm[0], field->pour_box_mm[1], field->pour_box_mm[2], field->pour_box_mm[3]},
                                field->pour_layers, field->cite};
}
PcbEmissionResult render_pcb(const PcbModel &m, const PcbEmitPolicy &p, QuantizationCounts* counts,
                            const labels::LabelSeating* seats) {
    if (seats && !p.labels)
        throw PcbEmissionError("label seats were supplied while labels are off");
    if (!std::isfinite(m.board_w) || !std::isfinite(m.board_h) || m.board_w <= 0 || m.board_h <= 0)
        throw PcbEmissionError("PCB outline dimensions must be finite and positive");
    auto finite = [](std::initializer_list<double> values) {
        return std::all_of(values.begin(), values.end(), [](double v) { return std::isfinite(v); });
    };
    if (!finite({m.origin_x, m.origin_y}))
        throw PcbEmissionError("PCB origin must be finite");
    for (const auto &i : m.insts) {
        if (!finite({i.x, i.y, i.rotation}))
            throw PcbEmissionError(i.ref + ": nonfinite placement");
        if (i.side != "top" && i.side != "bottom")
            throw PcbEmissionError(i.ref + ": invalid footprint side " + i.side);
    }
    for (const auto &b : {m.som_keepout, m.som_core})
        if (b && !finite({b->x0, b->y0, b->x1, b->y1}))
            throw PcbEmissionError("PCB SoM box must be finite");
    for (const auto &c : m.copper) {
        if (c.kind != "via" && c.kind != "segment")
            throw PcbEmissionError("unknown escape copper kind '" + c.kind + "'");
        if (!finite({c.x, c.y, c.x1, c.y1, c.x2, c.y2, c.size, c.drill, c.width}))
            throw PcbEmissionError("PCB copper geometry must be finite");
    }
    for (const auto &[index, locked] : m.copper_locks) {
        (void)locked;
        if (index >= m.copper.size() || m.copper[index].kind != "via")
            throw PcbEmissionError("PCB copper lock must refer to a via index");
    }
    if (!std::isfinite(p.thermal_lattice_pitch) || p.thermal_lattice_pitch <= 0)
        throw PcbEmissionError("PCB thermal lattice pitch must be finite and positive");
    PcbEmissionResult result;
    if (!counts) counts = &result.quantization_engagements;
    std::map<std::string, std::size_t> seqs;
    if (p.board_stem.empty())
        throw PcbEmissionError("PCB emission needs the board file stem in its policy");
    const auto board = schematic_stable_uuid({p.board_stem, "pcb"});
    Uid uid = [&](const std::string &key) {
        return schematic_stable_uuid({board, "pcb-id", key, std::to_string(seqs[key]++)});
    };
    auto &doc = result.document;
    doc = node(
        "kicad_pcb",
        {node("version", {num(20260206)}), node("generator", {str("schgen")}),
         node("generator_version", {str("1.0")}),
         node("general",
              {node("thickness", {num(p.stack_thickness)}), node("legacy_teardrops", {sym("no")})}),
         node("paper", {str("A3")}),
         node("title_block",
              {node("title", {str(m.daughter_mode ? "Daughter Board — PCB foundation (schgen)" : "Zynq Carrier — PCB foundation (schgen)")}),
               node("company", {str(m.daughter_mode ? "Zynq SoM Daughter" : "Zynq SoM Carrier")}),
               node("comment",
                    {num(1),
                     str(std::string(m.daughter_mode ? "FOUNDATION: module outline + " : "FOUNDATION: derived outline + SoM-body keep-out + ") +
                         std::to_string(board_stackup().copper.size()) + "L stackup + net "
                         "classes + " + (m.daughter_mode ? "daughter placement (B.Cu receptacles, F.Cu active circuitry). " : "2-side placement (SoM-mirror mezzanine, per-subsystem ratsnest bundles). ") +
                         "NOT routed — schgen-generated (do not hand-edit).")})}),
         emit_layers_node()});
    auto &root = std::get<SexprList>(doc.v);
    root.push_back(emit_setup_node(m, p));
    std::vector<std::pair<std::string, int>> nets(m.net_numbers.begin(), m.net_numbers.end());
    std::stable_sort(nets.begin(), nets.end(),
                     [](const auto &a, const auto &b) { return a.second < b.second; });
    for (const auto &[name, n] : nets)
        root.push_back(node("net", {num(n), str(name)}));
    Points edges{{m.origin_x, m.origin_y},
                 {m.origin_x + m.board_w, m.origin_y},
                 {m.origin_x + m.board_w, m.origin_y + m.board_h},
                 {m.origin_x, m.origin_y + m.board_h},
                 {m.origin_x, m.origin_y}};
    for (std::size_t n = 0; n < 4; ++n)
        root.push_back(emit_edge_line(edges[n].first, edges[n].second, edges[n + 1].first,
                                      edges[n + 1].second, uid("edge:" + std::to_string(n))));
    if (m.som_keepout) {
        auto pts = closed_rect_pts(*m.som_keepout, 3, counts);
        pts.pop_back();
        root.push_back(emit_keepout_zone(pts, uid("som-keepout"), "SoM_body_keepout"));
    }
    auto g = m.net_numbers.find("GND");
    if (g != m.net_numbers.end() && g->second) {
        auto box = round_box(ground_plane_box(m.origin_x, m.origin_y, m.board_w, m.board_h, p.gnd_plane_edge_back),
                             3, counts);
        for (const std::string& layer : board_stackup().ground_layers()) {
            const std::string inner = layer.substr(0, layer.find('.'));
            root.push_back(emit_fill_zone(g->second, "GND", "GND_plane_" + inner, layer, rect_corners_ccw(box),
                                          uid(layer == p.ground_layer ? "gnd-plane" : "gnd-plane:" + layer),
                                          p.gnd_plane_clearance, false, p.zone_min_thickness));
        }
    }
    struct IsoPart {
        std::string ref;
        Box4 body;
        Box4 void_box;
        std::set<std::string> sig_nets;
        bool back = false;
    };
    std::vector<IsoPart> iso_parts;
    for (const auto &i : m.insts)
        if (const IsolationFact *isolation = part_fact_for(p.isolation, i.value, i.footprint)) {
            const Box4 body = body_box(i);
            const Box4 vbox = isolation_void_rect(body, isolation->margin_mm, counts);
            std::set<std::string> sig_nets;
            for (const auto &[pad_name, net_pair] : i.pad_nets) {
                (void)pad_name;
                if (!net_pair.second.empty() && net_pair.second != "GND")
                    sig_nets.insert(net_pair.second);
            }
            iso_parts.push_back({i.ref, body, vbox, std::move(sig_nets), i.side == "bottom"});
            const auto corners = rect_corners_ccw(vbox);
            const std::string front = board_stackup().copper.front().name;
            const std::string back = board_stackup().copper.back().name;
            bool emitted_iso = false;
            for (const CopperLayer& layer : board_stackup().copper) {
                if (layer.role != CopperRole::signal) {
                    root.push_back(emit_iso_void_zone(
                        corners,
                        uid(layer.name == p.ground_layer ? "iso-void:" + i.ref : "iso-void:" + i.ref + ":" + layer.name),
                        "ethernet_isolation_void_" + i.ref + (layer.name == p.ground_layer ? "" : "_" + layer.name.substr(0, layer.name.find('.'))),
                        layer.name, p.zone_min_thickness));
                    emitted_iso = true;
                } else if (layer.name != front && layer.name != back) {
                    root.push_back(emit_iso_keepout_zone(
                        corners,
                        uid("iso-keepout:" + i.ref + ":" + layer.name),
                        "ethernet_isolation_keepout_" + i.ref + "_" + layer.name.substr(0, layer.name.find('.')),
                        layer.name, p.zone_min_thickness));
                    emitted_iso = true;
                }
            }
            if (!emitted_iso) {
                const std::vector<std::string> outer_names = front == back ? std::vector<std::string>{front} : std::vector<std::string>{front, back};
                for (const std::string& layer_name : outer_names)
                    root.push_back(emit_iso_void_zone(
                        corners,
                        uid("iso-void:" + i.ref + ":" + layer_name),
                        "ethernet_isolation_void_" + i.ref + "_" + layer_name.substr(0, layer_name.find('.')),
                        layer_name, p.zone_min_thickness));
            }
        }
    if (iso_parts.size() >= 2) {
        std::sort(iso_parts.begin(), iso_parts.end(),
                  [](const IsoPart& a, const IsoPart& b) { return a.ref < b.ref; });
        struct InstPadBox {
            std::string ref;
            std::string net;
            Box4 box;
            bool back = false;
            bool thru = false;
        };
        bool pads_loaded = false;
        std::set<std::string> iso_refs;
        for (const IsoPart& part : iso_parts) iso_refs.insert(part.ref);
        std::vector<InstPadBox> all_pads;
        std::map<std::string, std::vector<InstPadBox>> non_iso_pads;
        std::map<std::string, std::size_t> net_pin_count;
        const auto ensure_pads = [&] {
            if (pads_loaded) return;
            pads_loaded = true;
            for (const auto& inst : m.insts) {
                if (!inst.mod) continue;
                std::vector<std::tuple<std::string, double, double, double, double, double>> named;
                named.reserve(inst.mod->pads.size());
                std::set<std::string> thru_names;
                for (const auto& [name, type, x, y, r, w, h] : inst.mod->pads) {
                    named.emplace_back(name, x, y, r, w, h);
                    if (type == "thru_hole" || type == "np_thru_hole") thru_names.insert(name);
                }
                const bool is_iso = iso_refs.count(inst.ref) != 0;
                const bool inst_back = inst.side == "bottom";
                for (const auto& [name, x0, y0, x1, y1] : pad_boxes_named(named, inst.rotation)) {
                    const auto found = inst.pad_nets.find(name);
                    if (found == inst.pad_nets.end() || found->second.second.empty()) continue;
                    const InstPadBox entry{inst.ref, found->second.second,
                                           Box4{x0 + inst.x, y0 + inst.y, x1 + inst.x, y1 + inst.y},
                                           inst_back, thru_names.count(name) != 0};
                    all_pads.push_back(entry);
                    ++net_pin_count[entry.net];
                    if (!is_iso) non_iso_pads[inst.ref].push_back(entry);
                }
            }
        };
        const auto is_non_iso_rail = [&](const std::string& net) {
            if (net.empty() || net == "GND" || net.rfind("GND", 0) == 0 || net[0] == '+') return true;
            if (net.find("LED") != std::string::npos) return true;
            const auto it = net_pin_count.find(net);
            return it != net_pin_count.end() && static_cast<double>(it->second) > iso_bridge_max_net_pins.value;
        };
        const auto boxes_overlap = [](const Box4& a, const Box4& b) {
            return a.x1 > b.x0 && a.x0 < b.x1 && a.y1 > b.y0 && a.y0 < b.y1;
        };
        for (std::size_t ia = 0; ia < iso_parts.size(); ++ia) {
            for (std::size_t ib = ia + 1; ib < iso_parts.size(); ++ib) {
                const IsoPart& part_a = iso_parts[ia];
                const IsoPart& part_b = iso_parts[ib];
                std::set<std::string> shared_nets;
                for (const std::string& net : part_a.sig_nets)
                    if (part_b.sig_nets.count(net) != 0) shared_nets.insert(net);
                if (shared_nets.empty()) continue;
                const Box4& ha = part_a.void_box;
                const Box4& hb = part_b.void_box;
                const double lap = iso_bridge_non_iso_clear_mm.value;
                const bool horiz_ab = ha.x1 < hb.x0;
                const bool horiz_ba = hb.x1 < ha.x0;
                const double overlap_y0 = std::max(ha.y0, hb.y0);
                const double overlap_y1 = std::min(ha.y1, hb.y1);
                const bool vert_ab = ha.y1 < hb.y0;
                const bool vert_ba = hb.y1 < ha.y0;
                const double overlap_x0 = std::max(ha.x0, hb.x0);
                const double overlap_x1 = std::min(ha.x1, hb.x1);
                bool is_horiz = false;
                Box4 corridor{};
                if ((horiz_ab || horiz_ba) && overlap_y1 > overlap_y0) {
                    const double gap_x0 = (horiz_ab ? ha.x1 : hb.x1) - lap;
                    const double gap_x1 = (horiz_ab ? hb.x0 : ha.x0) + lap;
                    if ((horiz_ab ? hb.x0 - ha.x1 : ha.x0 - hb.x1) > iso_bridge_max_span_mm.value) continue;
                    is_horiz = true;
                    corridor = Box4{gap_x0, std::min(ha.y0, hb.y0), gap_x1, std::max(ha.y1, hb.y1)};
                } else if ((vert_ab || vert_ba) && overlap_x1 > overlap_x0) {
                    const double gap_y0 = (vert_ab ? ha.y1 : hb.y1) - lap;
                    const double gap_y1 = (vert_ab ? hb.y0 : ha.y0) + lap;
                    if ((vert_ab ? hb.y0 - ha.y1 : ha.y0 - hb.y1) > iso_bridge_max_span_mm.value) continue;
                    corridor = Box4{std::min(ha.x0, hb.x0), gap_y0, std::max(ha.x1, hb.x1), gap_y1};
                } else if ((horiz_ab || horiz_ba) && (vert_ab || vert_ba)) {
                    const double raw_x0 = horiz_ab ? ha.x1 : hb.x1;
                    const double raw_x1 = horiz_ab ? hb.x0 : ha.x0;
                    const double raw_y0 = vert_ab ? ha.y1 : hb.y1;
                    const double raw_y1 = vert_ab ? hb.y0 : ha.y0;
                    const double dx = raw_x1 - raw_x0;
                    const double dy = raw_y1 - raw_y0;
                    if (std::hypot(dx, dy) > iso_bridge_max_span_mm.value) continue;
                    is_horiz = dx >= dy;
                    corridor = is_horiz
                        ? Box4{raw_x0 - lap, std::min(ha.y0, hb.y0), raw_x1 + lap, std::max(ha.y1, hb.y1)}
                        : Box4{std::min(ha.x0, hb.x0), raw_y0 - lap, std::max(ha.x1, hb.x1), raw_y1 + lap};
                } else {
                    continue;
                }
                ensure_pads();
                std::set<std::string> bridge_nets = shared_nets;
                const auto collect_secondary_side_nets = [&](const IsoPart& part) {
                    double sx = 0.0, sy = 0.0;
                    int scount = 0;
                    for (const InstPadBox& pad : all_pads) {
                        if (pad.ref != part.ref || shared_nets.count(pad.net) == 0) continue;
                        sx += (pad.box.x0 + pad.box.x1) / 2.0;
                        sy += (pad.box.y0 + pad.box.y1) / 2.0;
                        ++scount;
                    }
                    if (scount == 0) return;
                    const double bcx = (part.body.x0 + part.body.x1) / 2.0;
                    const double bcy = (part.body.y0 + part.body.y1) / 2.0;
                    const double dx = sx / scount - bcx;
                    const double dy = sy / scount - bcy;
                    const bool by_y = std::abs(dy) >= std::abs(dx);
                    for (const InstPadBox& pad : all_pads) {
                        if (pad.ref != part.ref || is_non_iso_rail(pad.net)) continue;
                        const double pcx = (pad.box.x0 + pad.box.x1) / 2.0;
                        const double pcy = (pad.box.y0 + pad.box.y1) / 2.0;
                        const bool same_half = by_y ? ((dy >= 0.0) ? (pcy >= bcy) : (pcy <= bcy))
                                                    : ((dx >= 0.0) ? (pcx >= bcx) : (pcx <= bcx));
                        if (same_half) bridge_nets.insert(pad.net);
                    }
                };
                collect_secondary_side_nets(part_a);
                collect_secondary_side_nets(part_b);
                const auto pad_faces_gap = [&](const Box4& pb, const std::string& ref) {
                    if (ref == part_a.ref) {
                        if (is_horiz) return horiz_ab ? (pb.x1 >= part_a.body.x1 - iso_bridge_face_depth_mm.value) : (pb.x0 <= part_a.body.x0 + iso_bridge_face_depth_mm.value);
                        return vert_ab ? (pb.y1 >= part_a.body.y1 - iso_bridge_face_depth_mm.value) : (pb.y0 <= part_a.body.y0 + iso_bridge_face_depth_mm.value);
                    }
                    if (ref == part_b.ref) {
                        if (is_horiz) return horiz_ab ? (pb.x0 <= part_b.body.x0 + iso_bridge_face_depth_mm.value) : (pb.x1 >= part_b.body.x1 - iso_bridge_face_depth_mm.value);
                        return vert_ab ? (pb.y0 <= part_b.body.y0 + iso_bridge_face_depth_mm.value) : (pb.y1 >= part_b.body.y1 - iso_bridge_face_depth_mm.value);
                    }
                    return false;
                };
                for (const InstPadBox& pad : all_pads) {
                    if (is_non_iso_rail(pad.net)) continue;
                    if (pad_faces_gap(pad.box, pad.ref)) bridge_nets.insert(pad.net);
                }
                const Box4 expanded{corridor.x0 - iso_bridge_pad_reach_mm.value, corridor.y0 - iso_bridge_pad_reach_mm.value,
                                    corridor.x1 + iso_bridge_pad_reach_mm.value, corridor.y1 + iso_bridge_pad_reach_mm.value};
                const auto inside_expanded = [&](const Box4& pb) {
                    const double cx = (pb.x0 + pb.x1) / 2.0;
                    const double cy = (pb.y0 + pb.y1) / 2.0;
                    return cx >= expanded.x0 && cx <= expanded.x1 && cy >= expanded.y0 && cy <= expanded.y1;
                };
                std::set<std::string> bridge_comps;
                std::set<std::string> pure_sec_comps;
                for (double pass = 0; pass < iso_bridge_passes.value; ++pass) {
                    bool changed = false;
                    for (const auto& [comp, pads] : non_iso_pads) {
                        if (pads.empty() || static_cast<double>(pads.size()) > iso_bridge_small_part_pins.value) continue;
                        bool any_in = false;
                        bool has_bridge = false;
                        bool has_rail = false;
                        for (const InstPadBox& pad : pads) {
                            if (inside_expanded(pad.box)) any_in = true;
                            if (bridge_nets.count(pad.net) != 0) has_bridge = true;
                            if (is_non_iso_rail(pad.net)) has_rail = true;
                        }
                        if (!any_in || !has_bridge) continue;
                        bridge_comps.insert(comp);
                        if (!has_rail) pure_sec_comps.insert(comp);
                        for (const InstPadBox& pad : pads)
                            if (!is_non_iso_rail(pad.net) && bridge_nets.insert(pad.net).second) changed = true;
                    }
                    if (!changed) break;
                }
                bool have_keep = false;
                double keep_lo = 0.0;
                double keep_hi = 0.0;
                const auto widen_keep = [&](const Box4& pb) {
                    const double lo = is_horiz ? pb.y0 : pb.x0;
                    const double hi = is_horiz ? pb.y1 : pb.x1;
                    if (!have_keep) {
                        keep_lo = lo;
                        keep_hi = hi;
                        have_keep = true;
                    } else {
                        keep_lo = std::min(keep_lo, lo);
                        keep_hi = std::max(keep_hi, hi);
                    }
                };
                for (const InstPadBox& pad : all_pads) {
                    if (bridge_nets.count(pad.net) == 0) continue;
                    if (inside_expanded(pad.box) || pad_faces_gap(pad.box, pad.ref)) widen_keep(pad.box);
                }
                if (!have_keep) {
                    for (const InstPadBox& pad : all_pads) {
                        if (bridge_nets.count(pad.net) == 0) continue;
                        if (pad.ref == part_a.ref || pad.ref == part_b.ref) widen_keep(pad.box);
                    }
                }
                if (!have_keep) {
                    keep_lo = is_horiz ? overlap_y0 : overlap_x0;
                    keep_hi = is_horiz ? overlap_y1 : overlap_x1;
                }
                const auto is_blocking_pad = [&](const InstPadBox& pad) {
                    return bridge_nets.count(pad.net) == 0 && pad.ref != part_a.ref && pad.ref != part_b.ref &&
                           !(pad.net == "GND" && bridge_comps.count(pad.ref) != 0);
                };
                const auto trim_bridge_box = [&](Box4& box, const Box4& pb, const Box4& inflated, bool opp_side) {
                    double& t0 = is_horiz ? box.y0 : box.x0;
                    double& t1 = is_horiz ? box.y1 : box.x1;
                    const double pt0 = is_horiz ? pb.y0 : pb.x0;
                    const double pt1 = is_horiz ? pb.y1 : pb.x1;
                    const double it0 = is_horiz ? inflated.y0 : inflated.x0;
                    const double it1 = is_horiz ? inflated.y1 : inflated.x1;
                    if (!opp_side) {
                        if (it1 <= keep_lo) t0 = std::max(t0, it1);
                        else if (it0 >= keep_hi) t1 = std::min(t1, it0);
                        else if (pt1 <= keep_lo) t0 = std::max(t0, pt1);
                        else if (pt0 >= keep_hi) t1 = std::min(t1, pt0);
                        return;
                    }
                    const double mid_t = is_horiz ? (corridor.y0 + corridor.y1) / 2.0 : (corridor.x0 + corridor.x1) / 2.0;
                    const double ct = (pt0 + pt1) / 2.0;
                    if (ct < mid_t) {
                        const double cand = std::max(t0, it1 < keep_lo ? it1 : pt1);
                        if (cand <= keep_lo && cand < t1) t0 = cand;
                    } else {
                        const double cand = std::min(t1, it0 > keep_hi ? it0 : pt0);
                        if (cand >= keep_hi && cand > t0) t1 = cand;
                    }
                };
                Box4 bridge_box = corridor;
                const double clear_mm = iso_bridge_non_iso_clear_mm.value;
                for (const InstPadBox& pad : all_pads) {
                    if (!is_blocking_pad(pad)) continue;
                    const Box4& pb = pad.box;
                    const Box4 inflated{pb.x0 - clear_mm, pb.y0 - clear_mm, pb.x1 + clear_mm, pb.y1 + clear_mm};
                    if (!boxes_overlap(inflated, bridge_box)) continue;
                    const bool opp_side = (part_a.back == part_b.back) && (pad.back != part_a.back) && !pad.thru;
                    trim_bridge_box(bridge_box, pb, inflated, opp_side);
                }
                if (bridge_box.x1 <= bridge_box.x0 || bridge_box.y1 <= bridge_box.y0) continue;
                bool safe = true;
                for (const InstPadBox& pad : all_pads) {
                    if (!is_blocking_pad(pad)) continue;
                    const bool opp_side = (part_a.back == part_b.back) && (pad.back != part_a.back) && !pad.thru;
                    if (opp_side) continue;
                    if (boxes_overlap(pad.box, bridge_box)) {
                        safe = false;
                        break;
                    }
                }
                if (!safe) continue;
                const Box4 rounded_box = round_box(bridge_box, 3, counts);
                if (rounded_box.x1 <= rounded_box.x0 || rounded_box.y1 <= rounded_box.y0) continue;
                const auto emit_region_zones = [&](const Box4& region_box, const std::string& tag, const std::string& uid_prefix) {
                    const auto corners = rect_corners_ccw(region_box);
                    const std::string front = board_stackup().copper.front().name;
                    const std::string back = board_stackup().copper.back().name;
                    bool emitted = false;
                    for (const CopperLayer& layer : board_stackup().copper) {
                        if (layer.role != CopperRole::signal) {
                            root.push_back(emit_iso_void_zone(
                                corners,
                                uid(layer.name == p.ground_layer ? uid_prefix : uid_prefix + ":" + layer.name),
                                "ethernet_isolation_void_" + tag + (layer.name == p.ground_layer ? "" : "_" + layer.name.substr(0, layer.name.find('.'))),
                                layer.name, p.zone_min_thickness));
                            emitted = true;
                        }
                    }
                    if (!emitted) {
                        const std::vector<std::string> outer_names = front == back ? std::vector<std::string>{front} : std::vector<std::string>{front, back};
                        for (const std::string& layer_name : outer_names)
                            root.push_back(emit_iso_void_zone(
                                corners,
                                uid(uid_prefix + ":" + layer_name),
                                "ethernet_isolation_void_" + tag + "_" + layer_name.substr(0, layer_name.find('.')),
                                layer_name, p.zone_min_thickness));
                    }
                };
                const std::string pair_key = part_a.ref + ":" + part_b.ref;
                const std::string pair_name = part_a.ref + "_" + part_b.ref;
                emit_region_zones(rounded_box, "bridge_" + pair_name, "iso-void-bridge:" + pair_key);
                if (!pure_sec_comps.empty()) {
                    const std::array<Box4, 3> covered_regions{ha, hb, rounded_box};
                    const auto near_iso = [&](const Box4& pb) {
                        const double reach = iso_bridge_face_depth_mm.value;
                        for (const Box4& v : covered_regions) {
                            const double gx = std::max(0.0, std::max(pb.x0 - v.x1, v.x0 - pb.x1));
                            const double gy = std::max(0.0, std::max(pb.y0 - v.y1, v.y0 - pb.y1));
                            if (std::hypot(gx, gy) <= reach) return true;
                        }
                        return false;
                    };
                    bool have_sec_box = false;
                    Box4 sec_keep{};
                    for (const std::string& comp : pure_sec_comps) {
                        const auto it = non_iso_pads.find(comp);
                        if (it == non_iso_pads.end()) continue;
                        const bool close = std::any_of(it->second.begin(), it->second.end(),
                                                       [&](const InstPadBox& pad) { return near_iso(pad.box); });
                        const bool all_covered = std::all_of(it->second.begin(), it->second.end(),
                                                             [&](const InstPadBox& pad) { return box_inside_any(pad.box, covered_regions); });
                        if (!close || all_covered) continue;
                        for (const InstPadBox& pad : it->second) {
                            if (!have_sec_box) {
                                sec_keep = pad.box;
                                have_sec_box = true;
                            } else {
                                sec_keep.x0 = std::min(sec_keep.x0, pad.box.x0);
                                sec_keep.y0 = std::min(sec_keep.y0, pad.box.y0);
                                sec_keep.x1 = std::max(sec_keep.x1, pad.box.x1);
                                sec_keep.y1 = std::max(sec_keep.y1, pad.box.y1);
                            }
                        }
                    }
                    if (have_sec_box) {
                        Box4 sec_box{sec_keep.x0 - clear_mm, sec_keep.y0 - clear_mm,
                                     sec_keep.x1 + clear_mm, sec_keep.y1 + clear_mm};
                        for (const Box4& v : covered_regions) {
                            const double gap_x = std::max(0.0, std::max(sec_box.x0 - v.x1, v.x0 - sec_box.x1));
                            const double gap_y = std::max(0.0, std::max(sec_box.y0 - v.y1, v.y0 - sec_box.y1));
                            if (gap_x == 0.0 && gap_y > 0.0 && gap_y <= iso_bridge_pad_reach_mm.value) {
                                if (sec_box.y0 > v.y1) sec_box.y0 = std::min(sec_box.y0, v.y1 - lap);
                                else if (sec_box.y1 < v.y0) sec_box.y1 = std::max(sec_box.y1, v.y0 + lap);
                            } else if (gap_y == 0.0 && gap_x > 0.0 && gap_x <= iso_bridge_pad_reach_mm.value) {
                                if (sec_box.x0 > v.x1) sec_box.x0 = std::min(sec_box.x0, v.x1 - lap);
                                else if (sec_box.x1 < v.x0) sec_box.x1 = std::max(sec_box.x1, v.x0 + lap);
                            }
                        }
                        for (const InstPadBox& pad : all_pads) {
                            if (!is_blocking_pad(pad)) continue;
                            const Box4& pb = pad.box;
                            const Box4 inflated{pb.x0 - clear_mm, pb.y0 - clear_mm, pb.x1 + clear_mm, pb.y1 + clear_mm};
                            if (boxes_overlap(inflated, sec_box))
                                trim_sec_box_against_pad(sec_box, sec_keep, pb, inflated);
                        }
                        bool sec_safe = sec_box.x1 > sec_box.x0 && sec_box.y1 > sec_box.y0;
                        for (const InstPadBox& pad : all_pads) {
                            if (!sec_safe) break;
                            if (is_blocking_pad(pad) && boxes_overlap(pad.box, sec_box)) sec_safe = false;
                        }
                        if (sec_safe) {
                            const Box4 sec_rounded = round_box(sec_box, 3, counts);
                            if (sec_rounded.x1 > sec_rounded.x0 && sec_rounded.y1 > sec_rounded.y0)
                                emit_region_zones(sec_rounded, "bridge_secondary_" + pair_name, "iso-void-secondary:" + pair_key);
                        }
                    }
                }
            }
        }
    }
    auto thermal = thermal_nodes(m, p, uid, result, counts);
    root.insert(root.end(), thermal.zones.begin(), thermal.zones.end());
    if (m.som_core) {
        auto b = *m.som_core;
        auto pts = closed_rect_pts(b, 3, counts);
        for (std::size_t n = 0; n < 4; ++n)
            root.push_back(emit_gr_line(pts[n].first, pts[n].second, pts[n + 1].first,
                                        pts[n + 1].second, .15, "F.SilkS",
                                        uid("som-silk:" + std::to_string(n))));
        auto [ax, ay] = round_xy(b.x0, b.y0 + 3, 3, counts);
        auto [bx, by] = round_xy(b.x0 + 3, b.y0, 3, counts);
        root.push_back(emit_gr_line(ax, ay, bx, by, .15, "F.SilkS", uid("som-silk:ch")));
        const double margin = labels::constants::label_margin.value;
        const auto seat = p.title_inside ? std::optional<layout::Box>(labels::title_box(m)) : std::nullopt;
        auto [x, y] = seat
            ? round_xy(layout::to_mm(seat->x0) + margin, layout::to_mm(seat->y0) + margin, 3, counts)
            : round_xy(b.x0 + labels::constants::recorded_indent.value, b.y0 - labels::constants::recorded_rise.value, 3, counts);
        root.push_back(emit_gr_text(labels::module_title, x, y, 0, "F.SilkS", uid("som-silk:label"),
                                    labels::constants::title_height.value, .25,
                                    p.title_inside ? "left top" : "left bottom"));
    }
    for (const auto &i : m.insts)
        root.push_back(embed(i, p, uid));
    if (seats) {
        seat_references(m, p, doc, *seats);
    } else if (m.som_keepout) {
        auto b = *m.som_keepout;
        auto hidden = hide_undersom_bottom_refs(std::move(doc), b.x0, b.y0, b.x1, b.y1);
        doc = std::move(hidden.first);
        result.hidden_bottom_references = hidden.second;
    }
    const bool emit_descriptors = p.labels || !p.switch_descriptions.empty() || !p.header_descriptions.empty();
    auto labels = emit_descriptors ? descriptors(m, p, uid, doc, counts, seats) : std::vector<Sexpr>{};
    auto &final = std::get<SexprList>(doc.v);
    final.insert(final.end(), labels.begin(), labels.end());
    if (!seats)
        result.moved_references = declutter(m, doc, counts);
    final.insert(final.end(), thermal.vias.begin(), thermal.vias.end());
    for (std::size_t index = 0; index < m.copper.size(); ++index) {
        const auto &c = m.copper[index];
        if (c.kind == "via") {
            auto lock = m.copper_locks.find(index);
            final.push_back(emit_via(c.x, c.y, c.size, c.drill, c.net, uid("stitch-via"),
                                     lock == m.copper_locks.end() || lock->second));
        } else if (c.kind == "segment")
            final.push_back(
                emit_segment(c.x1, c.y1, c.x2, c.y2, c.width, c.layer, c.net, uid("stitch-seg")));
        else
            throw PcbEmissionError("unknown escape copper kind '" + c.kind + "'");
    }
    if (p.silk_to_floor)
        sanitize_silk_graphics(m, p, doc);
    result.pcb = sexpr_dumps(doc) + "\n";
    return result;
}
PcbEmissionResult write_pcb(const PcbModel &m, const std::filesystem::path &path,
                            const PcbEmitPolicy &p, QuantizationCounts* counts) {
    auto r = render_pcb(m, p, counts);
    publish(path, r.pcb);
    return r;
}
}
