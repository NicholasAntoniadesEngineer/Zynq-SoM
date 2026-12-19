#include "schgen/layout_kernel.hpp"
#include "schgen/rules.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace schgen::layout {
namespace {

constexpr NamedConstant pad_mask_dam_nm{"pad_mask_dam_nm", 120000, "nm", "policy",
    "minimum solder-mask dam standoff preserved between a flanked SMD pad and its inward fanout via seat"};
constexpr NamedConstant layout_iso_bridge_max_span{"layout_iso_bridge_max_span", 15000000, "nm", "policy",
    "maximum edge-to-edge gap between two isolated parts sharing signal nets over which placement reserves a clear isolation bridge corridor"};
constexpr NamedConstant layout_iso_bridge_small_pins{"layout_iso_bridge_small_pins", 2, "pins", "policy",
    "maximum pad count for passive components permitted inside an isolation bridge corridor when electrically tied to bridge nets"};
constexpr NamedConstant layout_iso_bridge_passes{"layout_iso_bridge_passes", 2, "passes", "policy",
    "propagation passes identifying passive bridge components chained between two isolated parts"};
[[maybe_unused]] constexpr std::array layout_kernel_local_registry{
    pad_mask_dam_nm, layout_iso_bridge_max_span, layout_iso_bridge_small_pins, layout_iso_bridge_passes};

Nm cell_of(Nm coordinate) {
    const Nm cell = static_cast<Nm>(constants::hash_cell.value);
    const Nm quotient = coordinate / cell;
    return coordinate % cell < 0 ? quotient - 1 : quotient;
}

std::uint64_t key_of(Nm column, Nm row) {
    const auto shift = static_cast<unsigned>(constants::key_shift.value);
    return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(column)) << shift) |
           static_cast<std::uint64_t>(static_cast<std::uint32_t>(row));
}

bool same_disc(const Disc& a, const Disc& b) { return a.centre == b.centre && a.radius == b.radius; }

}

bool Kernel::same_shape(const Shape& a, const Shape& b) {
    const auto same_lands = [](const std::vector<Land>& x, const std::vector<Land>& y) {
        if (x.size() != y.size()) return false;
        for (std::size_t index = 0; index < x.size(); ++index)
            if (x[index].box != y[index].box || x[index].net != y[index].net || x[index].through != y[index].through ||
                !same_disc(x[index].disc, y[index].disc) || x[index].drill != y[index].drill)
                return false;
        return true;
    };
    const auto same_exits = [](const std::vector<Exit>& x, const std::vector<Exit>& y) {
        if (x.size() != y.size()) return false;
        for (std::size_t index = 0; index < x.size(); ++index)
            if (x[index].box != y[index].box || x[index].hull != y[index].hull || x[index].net != y[index].net ||
                !same_disc(x[index].seat, y[index].seat) || x[index].inward != y[index].inward)
                return false;
        return true;
    };
    const auto same_discs = [](const std::vector<Disc>& x, const std::vector<Disc>& y) {
        if (x.size() != y.size()) return false;
        for (std::size_t index = 0; index < x.size(); ++index)
            if (!same_disc(x[index], y[index])) return false;
        return true;
    };
    return a.gate == b.gate && a.body == b.body && a.bound == b.bound && a.court_bound == b.court_bound && same_exits(a.exits, b.exits) && a.lane == b.lane && a.escape == b.escape &&
           same_lands(a.lands, b.lands) && a.named == b.named && a.courts == b.courts && a.holes == b.holes && a.ep_pads == b.ep_pads && a.hot_power_pads == b.hot_power_pads && same_discs(a.discs, b.discs) &&
           a.pads == b.pads && a.plug == b.plug && a.via_sites == b.via_sites && (a.via_sites.empty() || a.via_field == b.via_field);
}

bool Kernel::court_bounds_overlap(const Shape& a, const Shape& b) {
    if ((a.courts.empty() && a.discs.empty()) || (b.courts.empty() && b.discs.empty())) return false;
    return a.court_bound.x0 < b.court_bound.x1 && b.court_bound.x0 < a.court_bound.x1 &&
           a.court_bound.y0 < b.court_bound.y1 && b.court_bound.y0 < a.court_bound.y1;
}

namespace {

bool courts_overlap(const std::vector<Box>& boxes, const std::vector<Disc>& discs,
                    const std::vector<Box>& other_boxes, const std::vector<Disc>& other_discs) {
    for (const auto& box : boxes) {
        for (const auto& other : other_boxes)
            if (overlaps(box, other)) return true;
        for (const auto& other : other_discs)
            if (overlaps(box, other)) return true;
    }
    for (const auto& disc : discs) {
        for (const auto& other : other_boxes)
            if (overlaps(other, disc)) return true;
        for (const auto& other : other_discs)
            if (overlaps(disc, other)) return true;
    }
    return false;
}

enum Slot : std::size_t { north_slot, south_slot, west_slot, east_slot };

bool beside_escape(const std::array<bool, edge_count>& escape, Box subject, Box crowder, Nm guard) {
    const bool beside = std::min(subject.x1, crowder.x1) - std::max(subject.x0, crowder.x0) <= guard;
    const bool above = std::min(subject.y1, crowder.y1) - std::max(subject.y0, crowder.y0) <= guard;
    if (!beside && !above) return true;
    return (beside && escape[crowder.x0 + crowder.x1 >= subject.x0 + subject.x1 ? east_slot : west_slot]) ||
           (above && escape[crowder.y0 + crowder.y1 >= subject.y0 + subject.y1 ? south_slot : north_slot]);
}

bool courts_apart(const std::vector<Box>& boxes, const std::vector<Disc>& discs, const std::vector<Box>& other_boxes,
                  const std::vector<Disc>& other_discs, Nm need) {
    for (const auto& box : boxes) {
        for (const auto& other : other_boxes)
            if (!gap_at_least(box, other, need)) return false;
        for (const auto& other : other_discs)
            if (!gap_at_least(box, other, need)) return false;
    }
    for (const auto& disc : discs) {
        for (const auto& other : other_boxes)
            if (!gap_at_least(other, disc, need)) return false;
        for (const auto& other : other_discs)
            if (!gap_at_least(disc, other, need)) return false;
    }
    return true;
}

Box seat_box(const Disc& seat) { return grown(Box{seat.centre.x, seat.centre.y, seat.centre.x, seat.centre.y}, seat.radius); }

double area_of(Box box) {
    return static_cast<double>(box.width()) * static_cast<double>(box.height());
}

bool mating_flex_source(const Part& part) {
    return part.part_class == PartClass::connector || part.part_class == PartClass::header ||
           part.part_class == PartClass::control_switch;
}

bool flex_sensitive_mlcc(const Part& part, const Box& body) {
    if (part.part_class != PartClass::capacitor || part.fanout_pins != 2) return false;
    const Nm wide = body.width(), tall = body.height();
    return std::max(wide, tall) >= static_cast<Nm>(constants::mlcc_flex_min_span.value) &&
           std::min(wide, tall) >= static_cast<Nm>(constants::mlcc_flex_min_width.value);
}

bool test_point_opposite_forbidden(const Part& other) {
    return (other.part_class == PartClass::capacitor && other.fanout_pins == 2) ||
           other.thermal_hot || other.field_source;
}

bool is_mounting_hole(const Part& part) { return part.part_class == PartClass::mounting_hole; }

bool emi_sensitive_connector(const Part& part) { return part.module || (part.connector && part.fanout_subject); }

bool ep_candidate(const Part& part) {
    return !part.fixed && part.part_class == PartClass::integrated_circuit && part.fanout_pins > 2;
}

bool is_smd_mlcc(const Part& item, bool has_holes) {
    return !item.fixed && !item.edge && item.part_class == PartClass::capacitor && !has_holes;
}

bool land_gap_at_least(const Box& box, const Disc& disc, const Box& other_box, const Disc& other_disc, Nm need) {
    if (disc.radius > 0 && other_disc.radius > 0) return gap_at_least(disc, other_disc, need);
    if (disc.radius > 0) return gap_at_least(other_box, disc, need);
    if (other_disc.radius > 0) return gap_at_least(box, other_disc, need);
    return gap_at_least(box, other_box, need);
}

std::optional<Box> iso_bridge_corridor(const Box& ha, const Box& hb) {
    const Nm max_span = static_cast<Nm>(layout_iso_bridge_max_span.value);
    if (std::min(ha.y1, hb.y1) > std::max(ha.y0, hb.y0)) {
        if (ha.x1 < hb.x0 && hb.x0 - ha.x1 <= max_span)
            return Box{ha.x1, std::min(ha.y0, hb.y0), hb.x0, std::max(ha.y1, hb.y1)};
        if (hb.x1 < ha.x0 && ha.x0 - hb.x1 <= max_span)
            return Box{hb.x1, std::min(ha.y0, hb.y0), ha.x0, std::max(ha.y1, hb.y1)};
    }
    if (std::min(ha.x1, hb.x1) > std::max(ha.x0, hb.x0)) {
        if (ha.y1 < hb.y0 && hb.y0 - ha.y1 <= max_span)
            return Box{std::min(ha.x0, hb.x0), ha.y1, std::max(ha.x1, hb.x1), hb.y0};
        if (hb.y1 < ha.y0 && ha.y0 - hb.y1 <= max_span)
            return Box{std::min(ha.x0, hb.x0), hb.y1, std::max(ha.x1, hb.x1), ha.y0};
    }
    return std::nullopt;
}

}

const char* breach_name(Breach breach) {
    switch (breach) {
    case Breach::overlap: return "overlap";
    case Breach::off_board: return "off_board";
    case Breach::fanout: return "fanout";
    case Breach::module_core: return "module_core";
    case Breach::bottom_face: return "bottom_face";
    case Breach::dispersion: return "dispersion";
    case Breach::copper: return "copper";
    case Breach::contract: return "contract";
    case Breach::group_bound: return "group_bound";
    case Breach::edge_mount: return "edge_mount";
    case Breach::connector_gap: return "connector_gap";
    case Breach::reserved: return "reserved";
    case Breach::locked: return "locked";
    case Breach::corner: return "corner";
    case Breach::under_inductor: return "under_inductor";
    case Breach::via_field: return "via_field";
    case Breach::spacing: return "spacing";
    case Breach::plug_path: return "plug_path";
    case Breach::stub: return "stub";
    case Breach::exit: return "exit";
    }
    return "unknown";
}

Kernel::Kernel(const Problem& problem, Placement placement)
    : problem_(problem), board_(problem.board), placement_(std::move(placement)) {
    validate(problem_, placement_);
    auto built = std::make_shared<StaticIndex>();
    StaticIndex& table = *built;
    Nm max_clearance = std::max(Nm{0}, problem_.rules.copper_clearance);
    for (const auto& net : problem_.nets) max_clearance = std::max(max_clearance, net.clearance);
    Nm base = max_clearance;
    for (const auto& part : problem_.parts) base = std::max(base, part.spacing);
    if (problem_.rules.exit_reach > 0)
        base = std::max(base, problem_.rules.exit_reach + std::max(problem_.rules.exit_width, problem_.rules.exit_via) + max_clearance);
    for (const Footprint& footprint : problem_.footprints) {
        table.exit_pads.push_back({exit_pads_of(footprint.top), exit_pads_of(footprint.bottom)});
        table.footprint_mirrors.push_back(mirrors_across_x(footprint));
    }
    for (std::size_t part = 0; part < problem_.parts.size(); ++part) {
        const Part& item = problem_.parts[part];
        if (is_mounting_hole(item) || item.module) continue;
        const Footprint& footprint = problem_.footprints[item.footprint];
        for (const Face face : {Face::top, Face::bottom}) {
            if (face != placement_[part].face && !footprint.flippable) continue;
            const Variant& variant = footprint.on(face);
            if (std::any_of(variant.pads.begin(), variant.pads.end(), [](const PadShape& pad) { return pad.through && pad.drill > 0; }))
                base = std::max(base, static_cast<Nm>(constants::tht_solder_clearance.value));
        }
    }
    for (const SpacingLimit& limit : problem_.constraints.spacing_limits) {
        if (limit.first >= placement_.size() || limit.second >= placement_.size() || limit.first == limit.second || limit.limit < 0)
            throw LayoutError("layout: a spacing limit names an unknown pair or a negative gap: " + limit.source);
        const Key key = key_of(static_cast<Nm>(std::min(limit.first, limit.second)), static_cast<Nm>(std::max(limit.first, limit.second)));
        const auto found = table.spacing_limits.find(key);
        if (found == table.spacing_limits.end() || limit.limit < found->second) table.spacing_limits[key] = limit.limit;
    }
    auto initial_fields = std::make_shared<FieldState>();
    initial_fields->fields.resize(placement_.size());
    initial_fields->freed.resize(placement_.size());
    absent_.assign(placement_.size(), 0);
    for (std::size_t reserve = 0; reserve < problem_.reserves.size(); ++reserve) {
        reserve_boxes_.push_back(problem_.reserves[reserve].box);
        for (const std::size_t member : problem_.reserves[reserve].members) initial_fields->fields.at(member).push_back(reserve);
    }
    field_state_ = std::move(initial_fields);
    proto_shapes_.resize(placement_.size());
    table.part_routed_nets.resize(placement_.size());
    seen_neighbour_.assign(placement_.size(), 0);
    scratch_moved_.assign(placement_.size(), 0);
    table.part_group.resize(placement_.size(), 0);
    std::map<std::string, std::size_t> group_ids;
    for (std::size_t part = 0; part < placement_.size(); ++part) {
        const auto placed_group = group_ids.emplace(problem_.parts[part].group, table.group_members.size());
        if (placed_group.second) {
            table.group_members.emplace_back();
            table.group_cohesion.emplace_back();
            table.group_rules.emplace_back();
        }
        const std::size_t gid = placed_group.first->second;
        table.part_group[part] = gid;
        if (problem_.parts[part].cohesion_member) table.group_cohesion[gid].push_back(part);
        table.group_members[gid].push_back(part);
        if (problem_.parts[part].connector) table.connectors.push_back(part);
        if (problem_.parts[part].fanout_subject) table.fanout_subjects.push_back(part);
        if (!problem_.parts[part].via_sites.empty()) table.via_owners.push_back(part);
        std::vector<std::size_t>& nets = table.part_routed_nets[part];
        for (const int net : problem_.parts[part].pad_nets)
            if (net != no_net && problem_.nets[static_cast<std::size_t>(net)].category != Category::plane)
                nets.push_back(static_cast<std::size_t>(net));
        if (const auto& plug = problem_.parts[part].plug) {
            if (plug->depth <= 0 || plug->width < 0 || plug->clear_height < 0)
                throw LayoutError("layout: " + problem_.parts[part].reference + " states a plug path without a depth, or with a negative width or height");
            for (const Point mouth : {plug->mouth, plug->rear_mouth})
                if ((mouth.x == 0) == (mouth.y == 0) || mouth.x * mouth.x + mouth.y * mouth.y != 1)
                    throw LayoutError("layout: " + problem_.parts[part].reference + " states a plug path that does not enter along one axis");
            table.plug_owners.push_back(part);
        }
    }
    for (std::size_t net = 0; net < problem_.nets.size(); ++net) {
        if (problem_.nets[net].category == Category::plane) continue;
        for (const Pin& pin : problem_.nets[net].pins)
            table.part_routed_nets[pin.part].push_back(net);
    }
    for (std::vector<std::size_t>& nets : table.part_routed_nets) {
        std::sort(nets.begin(), nets.end());
        nets.erase(std::unique(nets.begin(), nets.end()), nets.end());
    }
    const Constraints& rules = problem_.constraints;
    table.pad_rules.resize(placement_.size());
    table.nearest_rules.resize(placement_.size());
    table.face_rules.resize(placement_.size());
    table.order_rules.resize(placement_.size());
    for (std::size_t rule = 0; rule < rules.pad_gaps.size(); ++rule) {
        table.pad_rules[rules.pad_gaps[rule].anchor].push_back(rule);
        if (rules.pad_gaps[rule].member != rules.pad_gaps[rule].anchor)
            table.pad_rules[rules.pad_gaps[rule].member].push_back(rule);
    }
    table.tap_rules.resize(placement_.size());
    taps_met_before_.assign(rules.taps.size(), 0);
    tap_epochs_.assign(rules.taps.size(), 0);
    for (std::size_t rule = 0; rule < rules.taps.size(); ++rule) {
        const Tap& tap = rules.taps[rule];
        if (tap.net == no_net || tap.pad >= problem_.parts[tap.part].pad_nets.size())
            throw LayoutError("layout: " + problem_.parts[tap.part].reference + " states a test point rule on a pad with no net");
        table.tap_rules[tap.part].push_back(rule);
        for (const Pin& pin : problem_.nets[static_cast<std::size_t>(tap.net)].pins)
            if (pin.part != tap.part && problem_.parts[pin.part].part_class != PartClass::test_point &&
                std::find(table.tap_rules[pin.part].begin(), table.tap_rules[pin.part].end(), rule) == table.tap_rules[pin.part].end())
                table.tap_rules[pin.part].push_back(rule);
    }
    for (std::size_t rule = 0; rule < rules.nearest_gaps.size(); ++rule) {
        std::vector<std::size_t> touched = rules.nearest_gaps[rule].members;
        touched.push_back(rules.nearest_gaps[rule].anchor);
        std::sort(touched.begin(), touched.end());
        touched.erase(std::unique(touched.begin(), touched.end()), touched.end());
        for (const std::size_t part : touched) table.nearest_rules[part].push_back(rule);
    }
    for (std::size_t rule = 0; rule < rules.face_pairs.size(); ++rule) {
        table.face_rules[rules.face_pairs[rule].first].push_back(rule);
        table.face_rules[rules.face_pairs[rule].second].push_back(rule);
    }
    for (std::size_t rule = 0; rule < rules.net_orders.size(); ++rule) {
        table.order_rules[rules.net_orders[rule].anchor].push_back(rule);
        table.order_rules[rules.net_orders[rule].lead].push_back(rule);
        for (const std::size_t rival : rules.net_orders[rule].rivals) table.order_rules[rival].push_back(rule);
    }
    table.group_gap_ids.resize(rules.group_gaps.size());
    for (std::size_t rule = 0; rule < rules.group_gaps.size(); ++rule) {
        const auto first_it = group_ids.find(rules.group_gaps[rule].first);
        if (first_it == group_ids.end())
            throw LayoutError("layout: a group rule names " + rules.group_gaps[rule].first + ", which has no parts");
        const std::size_t first_gid = first_it->second;
        table.group_gap_ids[rule].first = first_gid;
        table.group_rules[first_gid].push_back(rule);
        if (!rules.group_gaps[rule].second_is_core) {
            const auto second_it = group_ids.find(rules.group_gaps[rule].second);
            if (second_it != group_ids.end()) {
                table.group_gap_ids[rule].second = second_it->second;
                table.group_gap_ids[rule].has_second = true;
                if (second_it->second != first_gid) table.group_rules[second_it->second].push_back(rule);
            }
        }
    }
    table.has_diff_peer.assign(placement_.size(), 0);
    table.diff_peers.resize(placement_.size());
    bool any_diff_peer = false;
    for (const auto& [net_p, net_n] : diff_pair_nets(problem_)) {
        std::vector<std::size_t> members;
        for (const Pin& pin : problem_.nets[net_p].pins) {
            const std::size_t part = pin.part;
            if (problem_.parts[part].fanout_pins <= 2) continue;
            if (std::find(members.begin(), members.end(), part) != members.end()) continue;
            const auto& pnets = problem_.parts[part].pad_nets;
            if (std::find(pnets.begin(), pnets.end(), static_cast<int>(net_n)) != pnets.end())
                members.push_back(part);
        }
        for (std::size_t i = 0; i < members.size(); ++i) {
            for (std::size_t j = i + 1; j < members.size(); ++j) {
                const std::size_t a = members[i], b = members[j];
                if (problem_.parts[a].fixed && problem_.parts[b].fixed) continue;
                table.diff_peers[a].push_back(b);
                table.diff_peers[b].push_back(a);
                table.has_diff_peer[a] = 1;
                table.has_diff_peer[b] = 1;
                any_diff_peer = true;
            }
        }
    }
    for (auto& peers : table.diff_peers) {
        std::sort(peers.begin(), peers.end());
        peers.erase(std::unique(peers.begin(), peers.end()), peers.end());
    }
    const auto any_part = [&](auto&& test) { return std::any_of(problem_.parts.begin(), problem_.parts.end(), test); };
    const bool any_source = any_part([](const Part& part) { return part.field_source; });
    const bool any_sensitive = any_part([](const Part& part) { return part.field_sensitive; });
    const bool any_emi_connector = any_part([](const Part& part) { return emi_sensitive_connector(part); });
    table.base_reach = base;
    table.part_reach.assign(placement_.size(), base);
    reach_ = base;
    if (any_source) reach_ = std::max(reach_, static_cast<Nm>(constants::inductor_emi_fringe.value));
    if (any_diff_peer) reach_ = std::max(reach_, static_cast<Nm>(constants::diff_opposite_face_gap.value));
    for (std::size_t part = 0; part < placement_.size(); ++part) {
        const Part& item = problem_.parts[part];
        Nm reach = base;
        if ((item.field_source && any_sensitive) || (item.field_sensitive && any_source))
            reach = std::max(reach, static_cast<Nm>(constants::inductor_emi_fringe.value));
        if ((item.field_source && any_emi_connector) || (emi_sensitive_connector(item) && any_source))
            reach = std::max(reach, static_cast<Nm>(constants::inductor_connector_emi_fringe.value));
        if (table.has_diff_peer[part]) reach = std::max(reach, static_cast<Nm>(constants::diff_opposite_face_gap.value));
        if (is_mounting_hole(item)) {
            reach = std::max(reach, static_cast<Nm>(constants::mounting_hole_standoff.value));
            table.mounting_holes.push_back(part);
        }
        table.part_reach[part] = reach;
        reach_ = std::max(reach_, reach);
    }
    std::vector<std::size_t> iso_parts;
    for (std::size_t part = 0; part < problem_.parts.size(); ++part)
        if (problem_.parts[part].isolated) iso_parts.push_back(part);
    if (!iso_parts.empty()) {
        std::vector<std::vector<std::size_t>> net_parts(problem_.nets.size());
        for (std::size_t part = 0; part < problem_.parts.size(); ++part)
            for (const int net_id : problem_.parts[part].pad_nets)
                if (net_id != no_net) net_parts[static_cast<std::size_t>(net_id)].push_back(part);
        for (std::size_t net = 0; net < problem_.nets.size(); ++net)
            for (const Pin& pin : problem_.nets[net].pins)
                net_parts[net].push_back(pin.part);
        for (auto& parts_on_net : net_parts) {
            std::sort(parts_on_net.begin(), parts_on_net.end());
            parts_on_net.erase(std::unique(parts_on_net.begin(), parts_on_net.end()), parts_on_net.end());
        }
        const auto small_pins = static_cast<std::size_t>(layout_iso_bridge_small_pins.value);
        const int passes = static_cast<int>(layout_iso_bridge_passes.value);
        for (std::size_t i = 0; i < iso_parts.size(); ++i) {
            for (std::size_t j = i + 1; j < iso_parts.size(); ++j) {
                const std::size_t a = iso_parts[i];
                const std::size_t b = iso_parts[j];
                std::vector<std::size_t> shared_nets;
                for (const std::size_t net : table.part_routed_nets[a]) {
                    if (problem_.nets[net].category != Category::signal) continue;
                    if (std::binary_search(table.part_routed_nets[b].begin(), table.part_routed_nets[b].end(), net))
                        shared_nets.push_back(net);
                }
                if (shared_nets.empty()) continue;
                std::unordered_set<std::size_t> bridge_nets(shared_nets.begin(), shared_nets.end());
                for (const std::size_t owner : {a, b}) {
                    for (const std::size_t net : table.part_routed_nets[owner]) {
                        if (problem_.nets[net].category != Category::signal) continue;
                        bool has_passive = false;
                        bool only_small_passives = true;
                        for (const std::size_t conn : net_parts[net]) {
                            if (conn == a || conn == b) continue;
                            const Part& cp = problem_.parts[conn];
                            if (cp.isolated || cp.pad_nets.empty() || cp.pad_nets.size() > small_pins) {
                                only_small_passives = false;
                                break;
                            }
                            has_passive = true;
                        }
                        if (has_passive && only_small_passives) bridge_nets.insert(net);
                    }
                }
                std::unordered_set<std::size_t> allowed{a, b};
                for (int pass = 0; pass < passes; ++pass) {
                    for (std::size_t p = 0; p < problem_.parts.size(); ++p) {
                        const Part& candidate = problem_.parts[p];
                        if (candidate.isolated || candidate.pad_nets.empty() || candidate.pad_nets.size() > small_pins)
                            continue;
                        bool touches_bridge = false;
                        bool valid_categories = true;
                        for (const int net_id : candidate.pad_nets) {
                            if (net_id == no_net) continue;
                            const std::size_t unet = static_cast<std::size_t>(net_id);
                            if (bridge_nets.count(unet) != 0) touches_bridge = true;
                            const Category cat = problem_.nets[unet].category;
                            if (cat != Category::signal && cat != Category::plane) {
                                valid_categories = false;
                                break;
                            }
                        }
                        if (!touches_bridge || !valid_categories) continue;
                        allowed.insert(p);
                        for (const int net_id : candidate.pad_nets) {
                            if (net_id == no_net) continue;
                            const std::size_t unet = static_cast<std::size_t>(net_id);
                            if (problem_.nets[unet].category == Category::signal) bridge_nets.insert(unet);
                        }
                    }
                }
                table.iso_bridges.push_back({a, b, std::move(allowed)});
            }
        }
    }
    index_ = std::move(built);
    rebuild();
}

Kernel::Kernel(const Kernel& other)
    : problem_(other.problem_),
      board_(other.board_),
      reserve_boxes_(other.reserve_boxes_),
      field_state_(other.field_state_),
      pad_limits_(other.pad_limits_),
      absent_(other.absent_),
      taps_met_before_(other.taps_met_before_),
      placement_(other.placement_),
      index_(other.index_),
      proto_shapes_(other.proto_shapes_),
      shapes_(other.shapes_),
      cells_(other.cells_),
      flat_cells_(other.flat_cells_),
      flat_col0_(other.flat_col0_),
      flat_row0_(other.flat_row0_),
      flat_cols_(other.flat_cols_),
      flat_rows_(other.flat_rows_),
      has_obstacles_(other.has_obstacles_),
      obstacle_grid_ready_(other.obstacle_grid_ready_),
      obstacle_col0_(other.obstacle_col0_),
      obstacle_row0_(other.obstacle_row0_),
      obstacle_cols_(other.obstacle_cols_),
      obstacle_rows_(other.obstacle_rows_),
      obstacles_bound_(other.obstacles_bound_),
      obstacle_cells_(other.obstacle_cells_),
      obstacle_flat_cells_(other.obstacle_flat_cells_),
      seen_obstacle_(other.seen_obstacle_),
      obstacle_epoch_(other.obstacle_epoch_),
      net_lengths_(other.net_lengths_),
      net_dirty_(other.net_dirty_),
      dirty_net_list_(other.dirty_net_list_),
      routed_(other.routed_),
      pulled_(other.pulled_),
      reach_(other.reach_),
      tap_epochs_(other.tap_epochs_),
      where_(other.where_.size()),
      where_range_(other.where_range_),
      spares_(other.spares_),
      scratch_used_(other.scratch_used_),
      scratch_moved_(other.scratch_moved_),
      seen_neighbour_(other.seen_neighbour_),
      neighbour_epoch_(other.neighbour_epoch_),
      epoch_(other.epoch_),
      field_version_(other.field_version_),
      next_field_version_(other.next_field_version_),
      pad_limit_version_(other.pad_limit_version_),
      next_pad_limit_version_(other.next_pad_limit_version_),
      checking_(other.checking_) {
    rebind_where();
}

void Kernel::rebind_where() {
    for (std::size_t part = 0; part < placement_.size(); ++part) {
        where_[part].clear();
        if (absent_[part]) continue;
        const auto& range = where_range_[part];
        for (Nm column = range[0]; column <= range[1]; ++column)
            for (Nm row = range[2]; row <= range.back(); ++row) where_[part].push_back(cell_bucket(column, row));
    }
}

void Kernel::rebuild() {
    ++epoch_;
    shapes_.clear();
    cells_.clear();
    const Box outline = board_.outline();
    const Nm pad_x = std::max(board_.width, reach_), pad_y = std::max(board_.height, reach_);
    flat_col0_ = cell_of(outline.x0 - pad_x);
    flat_row0_ = cell_of(outline.y0 - pad_y);
    flat_cols_ = std::max<Nm>(1, cell_of(outline.x1 + pad_x) - flat_col0_ + 1);
    flat_rows_ = std::max<Nm>(1, cell_of(outline.y1 + pad_y) - flat_row0_ + 1);
    flat_cells_.assign(static_cast<std::size_t>(flat_cols_ * flat_rows_), {});
    has_obstacles_ = !problem_.obstacles.empty();
    if (has_obstacles_) {
        const bool same_obstacle_grid = obstacle_grid_ready_ && obstacle_col0_ == flat_col0_ &&
                                        obstacle_row0_ == flat_row0_ && obstacle_cols_ == flat_cols_ &&
                                        obstacle_rows_ == flat_rows_;
        if (!same_obstacle_grid) {
            obstacle_cells_.clear();
            obstacle_flat_cells_.assign(static_cast<std::size_t>(flat_cols_ * flat_rows_), {});
            seen_obstacle_.assign(problem_.obstacles.size(), 0);
            obstacle_epoch_ = 0;
            obstacles_bound_ = problem_.obstacles.front().box;
            for (std::size_t index = 0; index < problem_.obstacles.size(); ++index) {
                const Box& box = problem_.obstacles[index].box;
                obstacles_bound_ = united(obstacles_bound_, box);
                for (Nm column = cell_of(box.x0); column <= cell_of(box.x1); ++column)
                    for (Nm row = cell_of(box.y0); row <= cell_of(box.y1); ++row)
                        obstacle_cell_bucket(column, row)->push_back(index);
            }
            obstacle_col0_ = flat_col0_;
            obstacle_row0_ = flat_row0_;
            obstacle_cols_ = flat_cols_;
            obstacle_rows_ = flat_rows_;
            obstacle_grid_ready_ = true;
        }
    } else {
        obstacle_cells_.clear();
        obstacle_flat_cells_.clear();
        seen_obstacle_.clear();
        obstacle_epoch_ = 0;
        obstacles_bound_ = {};
        obstacle_grid_ready_ = false;
    }
    where_.assign(placement_.size(), {});
    spares_.assign(placement_.size(), {});
    where_range_.assign(placement_.size(), {});
    shapes_.reserve(placement_.size());
    for (std::size_t part = 0; part < placement_.size(); ++part) {
        shapes_.push_back(shape_of(part, placement_[part]));
        if (!absent_[part]) insert(part);
    }
    routed_ = 0;
    pulled_ = 0;
    net_lengths_.assign(problem_.nets.size(), 0);
    net_dirty_.assign(problem_.nets.size(), 0);
    dirty_net_list_.clear();
    for (std::size_t net = 0; net < problem_.nets.size(); ++net) {
        if (problem_.nets[net].category == Category::plane) continue;
        net_lengths_[net] = net_length(net, placement_.size(), nullptr);
        routed_ += net_lengths_[net];
        pulled_ += net_lengths_[net] * problem_.nets[net].pull;
    }
}

void Kernel::restore(const Snapshot& snapshot) {
    ++epoch_;
    const bool same_outline = board_.outline() == snapshot.board.outline();
    board_ = snapshot.board;
    if (reserve_boxes_ != snapshot.reserves) reserve_boxes_ = snapshot.reserves;
    if (snapshot.field_epoch != field_version_) {
        if (snapshot.field_state) {
            field_state_ = snapshot.field_state;
        } else {
            auto empty_state = std::make_shared<FieldState>();
            empty_state->fields.resize(placement_.size());
            empty_state->freed.resize(placement_.size());
            field_state_ = std::move(empty_state);
        }
        field_version_ = snapshot.field_epoch != 0 ? snapshot.field_epoch : next_field_version_++;
    }
    if (snapshot.pad_limit_epoch != pad_limit_version_) {
        pad_limits_ = snapshot.pad_limits;
        pad_limit_version_ = snapshot.pad_limit_epoch != 0 ? snapshot.pad_limit_epoch : next_pad_limit_version_++;
    }
    const bool has_absent_delta = !snapshot.absent.empty() && snapshot.absent != absent_;
    if (has_absent_delta && !same_outline) {
        placement_ = snapshot.placement;
        absent_ = snapshot.absent;
        rebuild();
        if (checking_) verify();
        return;
    }
    for (std::size_t part = 0; part < placement_.size(); ++part) {
        const bool was_absent = absent_[part] != 0;
        const bool now_absent = !snapshot.absent.empty() ? (snapshot.absent[part] != 0) : was_absent;
        const bool pose_changed = placement_[part] != snapshot.placement[part];
        if (!was_absent && now_absent) {
            remove(part);
            absent_[part] = 1;
            if (pose_changed) {
                placement_[part] = snapshot.placement[part];
                fill_shape(part, placement_[part], shapes_[part]);
            }
            mark_nets_dirty_part(part);
        } else if (was_absent && !now_absent) {
            if (pose_changed) {
                placement_[part] = snapshot.placement[part];
                fill_shape(part, placement_[part], shapes_[part]);
            }
            absent_[part] = 0;
            insert(part);
            mark_nets_dirty_part(part);
        } else if (!was_absent && !now_absent) {
            if (pose_changed) {
                place(part, snapshot.placement[part]);
                mark_nets_dirty_part(part);
            }
        } else if (pose_changed) {
            placement_[part] = snapshot.placement[part];
            fill_shape(part, placement_[part], shapes_[part]);
        }
    }
    ++epoch_;
    if (checking_) verify();
}

bool Kernel::set_derived_hold(std::size_t index, Nm limit) {
    if (index >= problem_.constraints.pad_gaps.size()) return false;
    const PadGap& rule = problem_.constraints.pad_gaps[index];
    if (!rule.derived || !rule.rigid || rule.sense != Sense::at_most || limit < rule.limit) return false;
    if (pad_gap_limit(index) == limit) return true;
    std::shared_ptr<std::vector<Nm>> next;
    if (pad_limits_) {
        next = std::make_shared<std::vector<Nm>>(*pad_limits_);
    } else {
        next = std::make_shared<std::vector<Nm>>();
        next->reserve(problem_.constraints.pad_gaps.size());
        for (const PadGap& item : problem_.constraints.pad_gaps) next->push_back(item.limit);
    }
    (*next)[index] = limit;
    pad_limits_ = std::move(next);
    pad_limit_version_ = next_pad_limit_version_++;
    ++epoch_;
    return true;
}

void Kernel::park(std::size_t part) {
    ++epoch_;
    const Part& item = problem_.parts.at(part);
    if (item.fixed || !field_state_->fields[part].empty())
        throw LayoutError("layout: " + item.reference + " is fixed or field-bound and cannot be taken off the board");
    if (absent_[part]) return;
    remove(part);
    absent_[part] = 1;
    mark_nets_dirty_part(part);
    ++epoch_;
    if (checking_) verify();
}

std::size_t Kernel::parked_count() const {
    return static_cast<std::size_t>(std::count_if(absent_.begin(), absent_.end(), [](char flag) { return flag != 0; }));
}

std::optional<Violation> Kernel::seat_rejection(std::size_t part, const Pose& pose) const {
    const Part& item = problem_.parts.at(part);
    if (!absent_[part]) throw LayoutError("layout: " + item.reference + " is already on the board");
    if (pose.face != placement_[part].face && !problem_.footprints[item.footprint].flippable)
        return Violation{Breach::locked, part, part};
    fill_shape(part, pose, scratch_shape_);
    return first_breach(part, scratch_shape_, pose, problem_.rules.compare_guard, nullptr);
}

bool Kernel::seat(std::size_t part, const Pose& pose) {
    const Part& item = problem_.parts.at(part);
    if (!absent_[part]) throw LayoutError("layout: " + item.reference + " is already on the board");
    if (pose.face != placement_[part].face && !problem_.footprints[item.footprint].flippable) return false;
    const ProtoShape& proto = proto_of(part, pose.face, pose.turn);
    if (fast_self_reject(part, proto, pose) || fast_rule_reject(part, proto, pose, nullptr) ||
        same_face_courts_clash(part, proto, pose))
        return false;
    fill_shape(part, pose, scratch_shape_);
    const Nm guard = problem_.rules.compare_guard;
    const auto reject = [](const Violation&) { return true; };
    if (geometry_breaches(part, scratch_shape_, pose, guard, false, reject, false)) return false;
    if (rule_breaches(part, scratch_shape_, pose, guard, nullptr, false, reject, false)) return false;
    placement_[part] = pose;
    std::swap(shapes_[part], scratch_shape_);
    insert(part);
    absent_[part] = 0;
    mark_nets_dirty_part(part);
    ++epoch_;
    if (checking_) verify();
    return true;
}

bool Kernel::seat_together(const std::vector<Move>& moves) {
    ++epoch_;
    std::vector<char> moved(placement_.size(), 0);
    for (const auto& move : moves) {
        const Part& item = problem_.parts.at(move.part);
        if (!absent_[move.part]) throw LayoutError("layout: " + item.reference + " is already on the board");
        if (moved[move.part]) return false;
        if (move.pose.face != placement_[move.part].face && !problem_.footprints[item.footprint].flippable) return false;
        moved[move.part] = 1;
    }
    note_taps(moves);
    std::vector<Pose> before;
    for (const auto& move : moves) {
        before.push_back(placement_[move.part]);
        placement_[move.part] = move.pose;
        fill_shape(move.part, move.pose, shapes_[move.part]);
        insert(move.part);
        absent_[move.part] = 0;
    }
    bool sound = true;
    for (std::size_t index = 0; sound && index < moves.size(); ++index) {
        const std::size_t part = moves[index].part;
        const Nm guard = problem_.rules.compare_guard;
        geometry_breaches(part, shapes_[part], placement_[part], guard, false, [&](const Violation&) {
            sound = false;
            return true;
        }, false);
        if (sound && rule_breaches(part, shapes_[part], placement_[part], guard, &moved, false, [](const Violation&) { return true; }, false)) sound = false;
    }
    if (sound) {
        mark_nets_dirty(moves);
        ++epoch_;
        if (checking_) verify();
        return true;
    }
    for (std::size_t index = 0; index < moves.size(); ++index) {
        const std::size_t part = moves[index].part;
        remove(part);
        absent_[part] = 1;
        placement_[part] = before[index];
        fill_shape(part, before[index], shapes_[part]);
    }
    return false;
}

bool Kernel::covers_via_sites(std::size_t part) const {
    if (absent_[part]) return false;
    for (const std::size_t owner : index_->via_owners)
        if (owner != part && !absent_[owner] && via_blocked(shapes_[owner], shapes_[part])) return true;
    return false;
}

void Kernel::place(std::size_t part, const Pose& pose) {
    ++epoch_;
    remove(part);
    placement_[part] = pose;
    fill_shape(part, pose, shapes_[part]);
    insert(part);
    ++epoch_;
}

void Kernel::mark_nets_dirty(const std::vector<Move>& moves) {
    for (const auto& move : moves) mark_nets_dirty_part(move.part);
}

void Kernel::mark_nets_dirty_part(std::size_t part) {
    for (const std::size_t net : routed_nets(part)) {
        if (!net_dirty_[net]) {
            net_dirty_[net] = 1;
            dirty_net_list_.push_back(net);
        }
    }
}

void Kernel::flush_nets() const {
    if (dirty_net_list_.empty()) return;
    for (const std::size_t net : dirty_net_list_) {
        routed_ -= net_lengths_[net];
        pulled_ -= net_lengths_[net] * problem_.nets[net].pull;
        net_lengths_[net] = net_length(net, placement_.size(), nullptr);
        routed_ += net_lengths_[net];
        pulled_ += net_lengths_[net] * problem_.nets[net].pull;
        net_dirty_[net] = 0;
    }
    dirty_net_list_.clear();
}

bool Kernel::release(std::size_t part) {
    for (const std::size_t reserve : field_state_->fields[part]) {
        const std::optional<PourRule>& pour = problem_.reserves[reserve].pour;
        if (pour && pour->owner == part) return false;
    }
    if (!field_state_->fields[part].empty()) {
        auto next = std::make_shared<FieldState>(*field_state_);
        next->freed[part].insert(next->freed[part].end(), next->fields[part].begin(), next->fields[part].end());
        next->fields[part].clear();
        field_state_ = std::move(next);
        field_version_ = next_field_version_++;
    }
    return true;
}

bool Kernel::free_field(std::size_t owner) {
    std::vector<std::pair<std::size_t, std::size_t>> holders;
    for (std::size_t reserve = 0; reserve < problem_.reserves.size(); ++reserve) {
        const std::optional<PourRule>& pour = problem_.reserves[reserve].pour;
        if (!pour || pour->owner != owner) continue;
        for (const std::size_t member : problem_.reserves[reserve].members) {
            if (member == owner || !owns(reserve, member)) continue;
            if (!releasable(member)) return false;
            holders.emplace_back(member, reserve);
        }
    }
    if (!holders.empty()) {
        auto next = std::make_shared<FieldState>(*field_state_);
        for (const auto& [member, reserve] : holders) {
            auto& fields = next->fields[member];
            fields.erase(std::find(fields.begin(), fields.end(), reserve));
            next->freed[member].push_back(reserve);
        }
        field_state_ = std::move(next);
        field_version_ = next_field_version_++;
    }
    return true;
}

bool Kernel::releasable(std::size_t part) const {
    if (problem_.parts[part].fixed) return false;
    for (const std::size_t reserve : field_state_->fields[part]) {
        const std::optional<PourRule>& pour = problem_.reserves[reserve].pour;
        if (pour && pour->owner == part) return false;
    }
    return true;
}

bool Kernel::owns(std::size_t reserve, std::size_t part) const {
    const auto& fields = field_state_->fields[part];
    return std::find(fields.begin(), fields.end(), reserve) != fields.end();
}

void Kernel::set_board(const Board& board) {
    board_ = board;
    for (std::size_t reserve = 0; reserve < problem_.reserves.size(); ++reserve) {
        const std::optional<PourRule>& pour = problem_.reserves[reserve].pour;
        if (pour) reserve_boxes_[reserve] = pour_box(*pour, placement_[pour->owner], board_);
    }
}

bool Kernel::reserves_follow(const std::vector<Move>& moves, const std::vector<char>& moved,
                             std::vector<Box>& boxes, std::vector<std::size_t>& carried) const {
    for (std::size_t reserve = 0; reserve < problem_.reserves.size(); ++reserve) {
        const auto& members = problem_.reserves[reserve].members;
        const auto count = static_cast<std::size_t>(std::count_if(members.begin(), members.end(),
            [&](std::size_t member) { return moved[member] != 0 && owns(reserve, member); }));
        const auto held = static_cast<std::size_t>(std::count_if(members.begin(), members.end(),
            [&](std::size_t member) { return owns(reserve, member); }));
        if (count == 0) continue;
        if (count != held) return false;
        const std::optional<PourRule>& pour = problem_.reserves[reserve].pour;
        std::optional<Turn> swing;
        std::optional<Pose> owner;
        Point from{}, to{};
        bool flips = false;
        for (const auto& move : moves) {
            if (!owns(reserve, move.part)) continue;
            const Pose& before = placement_[move.part];
            if (move.pose.face != before.face) {
                if (!pour) return false;
                if (pour->owner == move.part) owner = move.pose;
                flips = true;
                continue;
            }
            if (flips) return false;
            const Turn turn = static_cast<Turn>(
                (static_cast<int>(move.pose.turn) + turn_count - static_cast<int>(before.turn)) % turn_count);
            if (pour && pour->owner == move.part) owner = move.pose;
            if (!swing) {
                swing = turn;
                from = before.at;
                to = move.pose.at;
                continue;
            }
            const Point arm{before.at.x - from.x, before.at.y - from.y};
            if (turn != *swing || shifted(to, turned(arm, *swing)) != move.pose.at) return false;
        }
        if (pour) {
            if (!owner || (flips && swing)) return false;
            boxes[reserve] = pour_box(*pour, *owner, board_);
        } else {
            if (*swing != Turn::none) return false;
            boxes[reserve] = shifted(boxes[reserve], Point{to.x - from.x, to.y - from.y});
        }
        carried.push_back(reserve);
    }
    return true;
}

std::vector<Move> Kernel::waiting_moves(const std::vector<Move>& moves, std::vector<Move>& on_board) const {
    std::vector<Move> waiting;
    for (const auto& move : moves) (absent_.at(move.part) ? waiting : on_board).push_back(move);
    return waiting;
}

void Kernel::carry_waiting(const std::vector<Move>& waiting) {
    ++epoch_;
    for (const auto& move : waiting) {
        placement_[move.part] = move.pose;
        fill_shape(move.part, move.pose, shapes_[move.part]);
    }
    ++epoch_;
}

bool Kernel::force(const std::vector<Move>& all) {
    std::vector<Move> moves;
    const std::vector<Move> waiting = waiting_moves(all, moves);
    bool has_reserve = false;
    for (const auto& move : moves)
        if (!field_state_->fields.at(move.part).empty()) has_reserve = true;
    std::vector<Box> boxes;
    if (has_reserve) {
        std::vector<char> moved(placement_.size(), 0);
        for (const auto& move : moves) moved[move.part] = 1;
        boxes = reserve_boxes_;
        std::vector<std::size_t> carried;
        if (!reserves_follow(moves, moved, boxes, carried)) return false;
    }
    for (const auto& move : moves) place(move.part, move.pose);
    if (has_reserve) reserve_boxes_ = std::move(boxes);
    if (moves.size() == 1) mark_nets_dirty_part(moves.front().part);
    else if (!moves.empty()) mark_nets_dirty(moves);
    carry_waiting(waiting);
    ++epoch_;
    if (checking_) verify();
    return true;
}

std::optional<Violation> Kernel::breach_at(std::size_t part, Nm guard, const std::vector<char>* moved) const {
    return first_breach(part, shapes_[part], placement_[part], guard, moved);
}

void Kernel::note_taps_part(std::size_t part) {
    for (const std::size_t index : index_->tap_rules[part]) {
        if (tap_epochs_[index] == epoch_) {
            if (checking_ && taps_met_before_[index] != static_cast<char>(tap_met(problem_.constraints.taps[index], placement_.size(), nullptr, nullptr)))
                throw LayoutError("layout: a remembered test point stub differs from a full recompute");
            continue;
        }
        taps_met_before_[index] = tap_met(problem_.constraints.taps[index], placement_.size(), nullptr, nullptr);
        tap_epochs_[index] = epoch_;
    }
}

void Kernel::note_taps(const std::vector<Move>& moves) {
    for (const Move& move : moves) note_taps_part(move.part);
}

bool Kernel::attempt(const std::vector<Move>& all, std::vector<std::size_t>* blockers, bool keep) {
    std::vector<Move>& moves = scratch_moves_;
    std::vector<Move>& waiting = scratch_waiting_;
    moves.clear();
    waiting.clear();
    for (const auto& move : all) (absent_.at(move.part) ? waiting : moves).push_back(move);
    std::vector<char>& moved = scratch_moved_;
    struct MovedScope {
        std::vector<char>& flags;
        const std::vector<Move>& list;
        std::size_t count = 0;
        ~MovedScope() {
            for (std::size_t index = 0; index < count; ++index) flags[list[index].part] = 0;
        }
    } moved_scope{moved, moves, 0};
    bool has_reserve = false;
    for (const auto& move : moves) {
        const Part& item = problem_.parts.at(move.part);
        if (item.fixed || moved[move.part]) return false;
        if (move.pose.face != placement_[move.part].face && !problem_.footprints[item.footprint].flippable)
            return false;
        if (fast_self_reject(move.part, proto_of(move.part, move.pose.face, move.pose.turn), move.pose))
            return false;
        moved[move.part] = 1;
        ++moved_scope.count;
        if (!field_state_->fields[move.part].empty()) has_reserve = true;
    }
    for (const auto& move : moves) {
        if (fast_rule_reject(move.part, proto_of(move.part, move.pose.face, move.pose.turn), move.pose, &moved))
            return false;
    }
    const Nm guard = problem_.rules.compare_guard;
    if (moves.size() == 1 && !has_reserve) {
        const std::size_t part = moves.front().part;
        const Pose& pose = moves.front().pose;
        if (!blockers && same_face_courts_clash(part, proto_of(part, pose.face, pose.turn), pose)) return false;
        fill_shape(part, pose, scratch_shape_);
        bool sound = true;
        geometry_breaches(part, scratch_shape_, pose, guard, false, [&](const Violation& found) {
            if (found.other != part && blockers && !moved[found.other] && !problem_.parts[found.other].fixed) {
                blockers->push_back(found.other);
                return false;
            }
            sound = false;
            return true;
        }, false);
        if (!sound) return false;
        note_taps_part(part);
        if (rule_breaches(part, scratch_shape_, pose, guard, &moved, false, [](const Violation&) { return true; }, false))
            return false;
        if (keep && (!blockers || blockers->empty())) {
            remove(part);
            placement_[part] = pose;
            std::swap(shapes_[part], scratch_shape_);
            insert(part);
            ++epoch_;
            mark_nets_dirty_part(part);
            carry_waiting(waiting);
            if (checking_) verify();
        }
        return true;
    }
    std::vector<Box>& boxes = scratch_boxes_;
    std::vector<std::size_t>& carried = scratch_carried_;
    carried.clear();
    if (has_reserve) {
        boxes = reserve_boxes_;
        if (!reserves_follow(moves, moved, boxes, carried)) return false;
    }
    bool prefilled = false;
    if (moves.size() > 1 && !has_reserve) {
        for (const auto& move : moves) {
            fill_shape(move.part, move.pose, spares_[move.part]);
            if (self_breach(move.part, spares_[move.part], move.pose)) return false;
        }
        for (const auto& move : moves) {
            const Shape& cand = spares_[move.part];
            const Nm bx0 = cell_of(cand.bound.x0), bx1 = cell_of(cand.bound.x1);
            const Nm by0 = cell_of(cand.bound.y0), by1 = cell_of(cand.bound.y1);
            for (Nm column = bx0; column <= bx1; ++column)
                for (Nm row = by0; row <= by1; ++row) {
                    const std::vector<std::size_t>* bucket = find_bucket(column, row);
                    if (!bucket) continue;
                    for (const std::size_t other : *bucket) {
                        if (moved[other] || placement_[other].face != move.pose.face) continue;
                        if (blockers && !problem_.parts[other].fixed) continue;
                        if (court_bounds_overlap(cand, shapes_[other]) &&
                            courts_overlap(cand.courts, cand.discs, shapes_[other].courts, shapes_[other].discs))
                            return false;
                    }
                }
        }
        prefilled = true;
    }
    note_taps(moves);
    std::vector<Pose>& before = scratch_before_;
    before.clear();
    before.reserve(moves.size());
    for (const auto& move : moves) {
        before.push_back(placement_[move.part]);
        remove(move.part);
        placement_[move.part] = move.pose;
        if (!prefilled) fill_shape(move.part, move.pose, spares_[move.part]);
        std::swap(shapes_[move.part], spares_[move.part]);
        insert(move.part);
    }
    if (has_reserve) std::swap(reserve_boxes_, boxes);
    bool sound = true;
    for (std::size_t index = 0; sound && index < moves.size(); ++index) {
        const std::size_t part = moves[index].part;
        const Shape& shape = shapes_[part];
        const Pose& pose = placement_[part];
        geometry_breaches(part, shape, pose, guard, false, [&](const Violation& found) {
            if (found.other != part && blockers && !moved[found.other] && !problem_.parts[found.other].fixed) {
                blockers->push_back(found.other);
                return false;
            }
            sound = false;
            return true;
        }, false);
        if (sound && rule_breaches(part, shape, pose, guard, &moved, false, [](const Violation&) { return true; }, false))
            sound = false;
    }
    for (std::size_t index = 0; sound && index < carried.size(); ++index) {
        const Box field = reserve_boxes_[carried[index]];
        neighbours_into(field, placement_.size(), scratch_aux_peers_, 0, false);
        for (const std::size_t other : scratch_aux_peers_) {
            if (moved[other] || owns(carried[index], other) || !overlaps(shapes_[other].bound, field)) continue;
            if (!blockers || problem_.parts[other].fixed) {
                sound = false;
                break;
            }
            blockers->push_back(other);
        }
    }
    if (sound && keep && (!blockers || blockers->empty())) {
        ++epoch_;
        mark_nets_dirty(moves);
        carry_waiting(waiting);
        if (checking_) verify();
        return true;
    }
    for (std::size_t index = 0; index < moves.size(); ++index) {
        const std::size_t part = moves[index].part;
        remove(part);
        placement_[part] = before[index];
        std::swap(shapes_[part], spares_[part]);
        insert(part);
    }
    if (has_reserve) std::swap(reserve_boxes_, boxes);
    if (checking_) verify();
    return sound;
}

Probe Kernel::probe(const std::vector<Move>& moves) {
    Probe result;
    result.placeable = attempt(moves, &result.blockers, false);
    if (!result.placeable) result.blockers.clear();
    std::sort(result.blockers.begin(), result.blockers.end());
    result.blockers.erase(std::unique(result.blockers.begin(), result.blockers.end()), result.blockers.end());
    return result;
}

bool Kernel::move_or_probe(const std::vector<Move>& moves, std::vector<std::size_t>& blockers) {
    blockers.clear();
    const bool ok = attempt(moves, &blockers, true);
    if (!ok) {
        blockers.clear();
        return false;
    }
    if (!blockers.empty()) {
        std::sort(blockers.begin(), blockers.end());
        blockers.erase(std::unique(blockers.begin(), blockers.end()), blockers.end());
    }
    return true;
}

bool Kernel::outline_holds() const {
    const Box outline = board_.outline();
    if (board_.module_core && !inside(*board_.module_core, outline)) return false;
    if (board_.module_body && !inside(*board_.module_body, outline)) return false;
    const Box copper = grown(outline, -problem_.rules.edge_clearance);
    return std::all_of(problem_.obstacles.begin(), problem_.obstacles.end(),
                       [&](const Obstacle& obstacle) { return inside(obstacle.box, copper); });
}

Kernel::Shape Kernel::shape_of(std::size_t part, const Pose& pose) const {
    Shape shape;
    fill_shape(part, pose, shape);
    return shape;
}

const Kernel::ProtoShape& Kernel::proto_of(std::size_t part, Face face, Turn turn) const {
    ProtoShape& proto = proto_shapes_[part][face == Face::top ? 0 : 1][static_cast<std::size_t>(turn)];
    if (!proto.ready) {
        const Pose origin{Point{0, 0}, turn, face};
        fill_shape_exact(part, origin, proto.shape);
        const auto& nets = problem_.parts[part].pad_nets;
        for (const ExitPad& exit : index_->exit_pads[problem_.parts[part].footprint][face == Face::top ? 0 : 1]) {
            if (nets[exit.pad] == no_net ||
                std::all_of(exit.crowders.begin(), exit.crowders.end(), [&](std::size_t other) { return nets[other] == nets[exit.pad]; }))
                continue;
            const Box& land = proto.shape.lands[exit.pad].box;
            if ((land.x0 + land.x1) % 2 != 0 || (land.y0 + land.y1) % 2 != 0) {
                proto.has_odd_exit = true;
                break;
            }
        }
        if (const auto& plug = problem_.parts[part].plug) {
            if (plug->width > 0) {
                const Point out = turned(plug->mouth_on(face), turn);
                const Nm sum = out.x != 0 ? proto.shape.gate.y0 + proto.shape.gate.y1 - plug->width
                                          : proto.shape.gate.x0 + proto.shape.gate.x1 - plug->width;
                proto.has_odd_plug = sum % 2 != 0;
            }
        }
        if (!proto.shape.via_sites.empty()) {
            const Point first = proto.shape.via_sites.front();
            Box vbound{first.x, first.y, first.x, first.y};
            for (const Point& at : proto.shape.via_sites) vbound = united(vbound, Box{at.x, at.y, at.x, at.y});
            proto.via_sites_bound = vbound;
        }
        if (!proto.shape.exits.empty()) {
            Box ebound = proto.shape.exits.front().hull;
            for (const Exit& exit : proto.shape.exits) ebound = united(ebound, exit.hull);
            proto.exits_bound = ebound;
        }
        proto.ready = true;
    }
    return proto;
}

void Kernel::fill_shape_exact(std::size_t part, const Pose& pose, Shape& shape) const {
    const Variant& variant = problem_.footprints[problem_.parts[part].footprint].on(pose.face);
    shape.exits.clear();
    shape.escape = {};
    shape.lands.clear();
    shape.named.clear();
    shape.courts.clear();
    shape.holes.clear();
    shape.ep_pads.clear();
    shape.hot_power_pads.clear();
    shape.discs.clear();
    shape.pads.reset();
    shape.plug.reset();
    shape.gate = placed(variant.gate_box, pose.at, pose.turn);
    shape.body = placed(variant.body_box, pose.at, pose.turn);
    shape.bound = shape.gate;
    shape.court_bound = {};
    const std::array<Point, edge_count> sides{Point{0, -1}, Point{0, 1}, Point{-1, 0}, Point{1, 0}};
    const auto& escape = problem_.parts[part].escape_on(pose.face);
    for (std::size_t side = 0; side < edge_count; ++side) {
        if (!escape[side]) continue;
        const Point out = turned(sides[side], pose.turn);
        shape.escape[out.y < 0 ? north_slot : out.y > 0 ? south_slot : out.x < 0 ? west_slot : east_slot] = true;
    }
    bool has_court = false;
    for (const auto& box : variant.court_boxes) {
        const Box placed_box = placed(box, pose.at, pose.turn);
        shape.courts.push_back(placed_box);
        shape.court_bound = has_court ? united(shape.court_bound, placed_box) : placed_box;
        has_court = true;
    }
    for (const auto& disc : variant.court_discs) {
        const Disc placed_disc = placed(disc, pose.at, pose.turn);
        shape.discs.push_back(placed_disc);
        const Box disc_box = seat_box(placed_disc);
        shape.court_bound = has_court ? united(shape.court_bound, disc_box) : disc_box;
        has_court = true;
    }
    const auto& nets = problem_.parts[part].pad_nets;
    for (std::size_t pad = 0; pad < variant.pads.size(); ++pad) {
        const Box box = placed(variant.pads[pad].copper(), pose.at, pose.turn);
        shape.lands.push_back({box, nets[pad], variant.pads[pad].through,
                               {placed(variant.pads[pad].centre, pose.at, pose.turn), variant.pads[pad].radius},
                               variant.pads[pad].drill});
        if (variant.pads[pad].through) shape.holes.push_back(box);
    }
    if (ep_candidate(problem_.parts[part])) {
        const Nm span = static_cast<Nm>(constants::ep_vip_min_span.value);
        for (const Land& land : shape.lands)
            if (!land.through && land.net != no_net &&
                problem_.nets[static_cast<std::size_t>(land.net)].category == Category::plane &&
                land.box.width() >= span && land.box.height() >= span)
                shape.ep_pads.push_back(land.box);
    }
    if (!problem_.parts[part].fixed && problem_.parts[part].thermal_hot) {
        const Nm span = static_cast<Nm>(constants::hot_power_pad_min_span.value);
        for (const Land& land : shape.lands)
            if (!land.through && land.box.width() >= span && land.box.height() >= span)
                shape.hot_power_pads.push_back(land.box);
    }
    shape.via_sites.clear();
    shape.via_field = {};
    const Part& item = problem_.parts[part];
    if (!item.via_sites.empty() && (pose.face == item.via_face || index_->footprint_mirrors[item.footprint].has_value())) {
        const bool flipped = pose.face != item.via_face;
        const bool across_x = flipped && *index_->footprint_mirrors[item.footprint];
        for (const Point& site : item.via_sites) {
            const Point local = !flipped ? site : across_x ? Point{-site.x, site.y} : Point{site.x, -site.y};
            shape.via_sites.push_back(placed(local, pose.at, pose.turn));
        }
        Box field{pose.at.x, pose.at.y, pose.at.x, pose.at.y};
        for (const Point& at : shape.via_sites) field = united(field, Box{at.x, at.y, at.x, at.y});
        shape.via_field = field;
    }
    if (!(item.module && !board_.module_body))
    for (const ExitPad& exit : index_->exit_pads[problem_.parts[part].footprint][pose.face == Face::top ? 0 : 1]) {
        if (nets[exit.pad] == no_net ||
            std::all_of(exit.crowders.begin(), exit.crowders.end(), [&](std::size_t other) { return nets[other] == nets[exit.pad]; }))
            continue;
        const Box land = shape.lands[exit.pad].box;
        const Point out = turned(exit.out, pose.turn);
        const Nm half = exit.shut ? std::max(problem_.rules.exit_width, problem_.rules.exit_via) / 2 : problem_.rules.exit_width / 2;
        const Point centre{(land.x0 + land.x1) / 2, (land.y0 + land.y1) / 2};
        const Nm length = std::max(land.x1 - land.x0, land.y1 - land.y0) / 2 + (exit.shut && exit.pitch > 0 ? fan_depth(exit.pitch) : problem_.rules.exit_reach + half);
        const Point end{centre.x + out.x * length, centre.y + out.y * length};
        const Nm across_x = out.x == 0 ? half : 0, across_y = out.y == 0 ? half : 0;
        const Nm seated = length - half;
        const Disc seat{{centre.x + out.x * seated, centre.y + out.y * seated}, problem_.rules.exit_via / 2};
        const Box exit_box{std::min(centre.x, end.x) - across_x, std::min(centre.y, end.y) - across_y,
                           std::max(centre.x, end.x) + across_x, std::max(centre.y, end.y) + across_y};
        shape.exits.push_back({exit_box, united(exit_box, seat_box(seat)), nets[exit.pad], seat, false});
        if (exit.flanked && !exit.shut && problem_.rules.exit_via > 0) {
            const Nm pad_half_along = (out.x != 0 ? land.width() : land.height()) / 2;
            const Nm in_radius = problem_.rules.exit_via / 2;
            const Nm in_dist = pad_half_along + in_radius +
                               std::max(problem_.rules.copper_clearance, static_cast<Nm>(pad_mask_dam_nm.value));
            const Point in_centre{centre.x - out.x * in_dist, centre.y - out.y * in_dist};
            const Disc in_seat{in_centre, in_radius};
            const Box in_box = seat_box(in_seat);
            bool clear = layout::inside(in_box, shape.body);
            for (std::size_t other_pad = 0; clear && other_pad < shape.lands.size(); ++other_pad) {
                if (other_pad == exit.pad) continue;
                const Land& other_land = shape.lands[other_pad];
                clear = other_land.disc.radius > 0
                            ? gap_at_least(in_seat, other_land.disc, problem_.rules.copper_clearance)
                            : gap_at_least(other_land.box, in_seat, problem_.rules.copper_clearance);
            }
            if (clear && nets[exit.pad] != problem_.rules.via_net) {
                const Nm site_clear = std::max(problem_.rules.copper_clearance, problem_.rules.via_pad);
                const Nm hole_clear = problem_.rules.exit_drill > 0
                                          ? problem_.rules.via_hole + (problem_.rules.exit_drill + 1) / 2
                                          : Nm{0};
                for (const Point& site : shape.via_sites) {
                    const Box site_box{site.x, site.y, site.x, site.y};
                    if (!gap_at_least(site_box, in_seat, site_clear) ||
                        (hole_clear > 0 && !gap_at_least(site_box, Box{in_centre.x, in_centre.y, in_centre.x, in_centre.y}, hole_clear))) {
                        clear = false;
                        break;
                    }
                }
            }
            if (clear) shape.exits.push_back({in_box, in_box, nets[exit.pad], in_seat, true});
        }
    }
    for (const auto& box : variant.name_boxes) shape.named.push_back(placed(box, pose.at, pose.turn));
    if (variant.pad_hull) {
        shape.pads = placed(*variant.pad_hull, pose.at, pose.turn);
        shape.bound = united(shape.bound, *shape.pads);
    }
    shape.lane = shape.bound;
    for (const Exit& exit : shape.exits) shape.lane = united(shape.lane, exit.hull);
    if (const auto& plug = problem_.parts[part].plug) {
        const Point out = turned(plug->mouth_on(pose.face), pose.turn);
        shape.plug = path_ahead(shape.gate, static_cast<int>(out.x), static_cast<int>(out.y), plug->depth, plug->width);
    }
}

void Kernel::fill_shape(std::size_t part, const Pose& pose, Shape& shape) const {
    const ProtoShape& proto = proto_of(part, pose.face, pose.turn);
    const Point at = pose.at;
    if (proto.has_odd_exit && (at.x != 0 || at.y != 0)) {
        fill_shape_exact(part, pose, shape);
        return;
    }
    const Shape& base = proto.shape;
    shape.gate = shifted(base.gate, at);
    shape.body = shifted(base.body, at);
    shape.bound = shifted(base.bound, at);
    shape.court_bound = shifted(base.court_bound, at);
    shape.lane = shifted(base.lane, at);
    shape.escape = base.escape;
    shape.courts.resize(base.courts.size());
    for (std::size_t index = 0; index < base.courts.size(); ++index) shape.courts[index] = shifted(base.courts[index], at);
    shape.discs.resize(base.discs.size());
    for (std::size_t index = 0; index < base.discs.size(); ++index)
        shape.discs[index] = {shifted(base.discs[index].centre, at), base.discs[index].radius};
    shape.lands.resize(base.lands.size());
    for (std::size_t index = 0; index < base.lands.size(); ++index) {
        const Land& src = base.lands[index];
        shape.lands[index] = {shifted(src.box, at), src.net, src.through, {shifted(src.disc.centre, at), src.disc.radius}, src.drill};
    }
    shape.holes.resize(base.holes.size());
    for (std::size_t index = 0; index < base.holes.size(); ++index) shape.holes[index] = shifted(base.holes[index], at);
    shape.ep_pads.resize(base.ep_pads.size());
    for (std::size_t index = 0; index < base.ep_pads.size(); ++index) shape.ep_pads[index] = shifted(base.ep_pads[index], at);
    shape.hot_power_pads.resize(base.hot_power_pads.size());
    for (std::size_t index = 0; index < base.hot_power_pads.size(); ++index)
        shape.hot_power_pads[index] = shifted(base.hot_power_pads[index], at);
    shape.via_sites.resize(base.via_sites.size());
    for (std::size_t index = 0; index < base.via_sites.size(); ++index)
        shape.via_sites[index] = shifted(base.via_sites[index], at);
    shape.via_field = shifted(base.via_field, at);
    shape.exits.resize(base.exits.size());
    for (std::size_t index = 0; index < base.exits.size(); ++index) {
        const Exit& src = base.exits[index];
        shape.exits[index] = {shifted(src.box, at), shifted(src.hull, at), src.net,
                              {shifted(src.seat.centre, at), src.seat.radius}, src.inward};
    }
    shape.named.resize(base.named.size());
    for (std::size_t index = 0; index < base.named.size(); ++index) shape.named[index] = shifted(base.named[index], at);
    if (base.pads) shape.pads = shifted(*base.pads, at);
    else shape.pads.reset();
    if (base.plug) {
        if (proto.has_odd_plug && (at.x != 0 || at.y != 0)) {
            const auto& plug = problem_.parts[part].plug;
            const Point out = turned(plug->mouth_on(pose.face), pose.turn);
            shape.plug = path_ahead(shape.gate, static_cast<int>(out.x), static_cast<int>(out.y), plug->depth, plug->width);
        } else {
            shape.plug = shifted(*base.plug, at);
        }
    } else {
        shape.plug.reset();
    }
}

bool Kernel::fast_self_reject(std::size_t part, const ProtoShape& proto, const Pose& pose) const {
    const Part& item = problem_.parts[part];
    if (pose.face == Face::bottom && item.top_only) return true;
    if (item.corner && pose.at != corner_site(board_, *item.corner)) return true;
    const Box outline = board_.outline();
    const bool mlcc = problem_.rules.edge_clearance > 0 && is_smd_mlcc(item, !proto.shape.holes.empty());
    const Nm edge = mlcc ? std::max(problem_.rules.edge_clearance, static_cast<Nm>(constants::mlcc_edge_clearance.value))
                         : problem_.rules.edge_clearance;
    if (proto.shape.pads && !inside(shifted(*proto.shape.pads, pose.at), grown(outline, -edge)))
        return true;
    if (mlcc && !inside(shifted(proto.shape.body, pose.at), grown(outline, -edge)))
        return true;
    const Box gate = shifted(proto.shape.gate, pose.at);
    if (!item.edge && problem_.rules.edge_setback > 0 &&
        !inside(gate, grown(outline, -problem_.rules.edge_setback)))
        return true;
    if (problem_.rules.via_edge > 0 && !proto.shape.via_sites.empty() &&
        !inside(shifted(proto.via_sites_bound, pose.at), grown(outline, -problem_.rules.via_edge)))
        return true;
    if (!item.fixed && !item.edge && !proto.has_odd_exit && !proto.shape.exits.empty() &&
        !inside(shifted(proto.exits_bound, pose.at), grown(outline, -problem_.rules.edge_clearance)))
        return true;
    if (board_.module_body && pose.face == Face::top && !item.core_exempt &&
        !gap_at_least(shifted(proto.shape.bound, pose.at), *board_.module_body,
                      module_gap_needed(item.height ? *item.height : Nm{0}, problem_.rules.module_stack_height,
                                        problem_.rules.module_clearance,
                                        problem_.rules.tall_module_clearance)))
        return true;
    if (item.edge && !edge_met_gate(item, gate, pose)) return true;
    return false;
}

bool Kernel::fast_rule_reject(std::size_t part, const ProtoShape& proto, const Pose& pose,
                              const std::vector<char>* moved) const {
    const Nm guard = problem_.rules.compare_guard;
    const Constraints& rules = problem_.constraints;
    if (!index_->face_rules[part].empty()) {
        const Nm under_margin = 2 * to_nm(rules::constants::judging_resolution.value) + guard;
        const Box gate = shifted(proto.shape.gate, pose.at);
        for (const std::size_t index : index_->face_rules[part]) {
            const FacePair& rule = rules.face_pairs[index];
            const bool first = rule.first == part;
            const std::size_t peer = first ? rule.second : rule.first;
            if (peer == part || absent_[peer] || (moved && (*moved)[peer])) continue;
            const Face owner_face = first ? pose.face : placement_[peer].face;
            const Face member_face = first ? placement_[peer].face : pose.face;
            if (owner_face == member_face) continue;
            if (!rule.or_under) return true;
            const bool body = rules::under_region(problem_.parts[rule.first].module) == rules::UnderRegion::module_body &&
                              board_.module_body.has_value();
            const Box region = body ? *board_.module_body : (first ? gate : shapes_[peer].gate);
            const Box cap = first ? shapes_[peer].gate : gate;
            if (!(std::min(cap.x1, region.x1) - std::max(cap.x0, region.x0) > under_margin &&
                  std::min(cap.y1, region.y1) - std::max(cap.y0, region.y0) > under_margin))
                return true;
        }
    }
    for (const std::size_t index : index_->pad_rules[part]) {
        const PadGap& rule = rules.pad_gaps[index];
        const std::size_t peer = rule.anchor == part ? rule.member : rule.anchor;
        if (peer == part || absent_[peer] || (moved && (*moved)[peer])) continue;
        const Nm limit = pad_gap_limit(index);
        const bool part_is_anchor = rule.anchor == part;
        const std::vector<std::size_t>& part_names = part_is_anchor ? rule.anchor_names : rule.member_names;
        const std::vector<std::size_t>& peer_names = part_is_anchor ? rule.member_names : rule.anchor_names;
        const Shape& peer_shape = shapes_[peer];
        Nm best = std::numeric_limits<Nm>::max();
        const auto scan = [&](const Box& pbox) {
            if (peer_names.empty())
                for (const Box& obox : peer_shape.named) best = std::min(best, squared_gap(pbox, obox));
            else
                for (const std::size_t name : peer_names) best = std::min(best, squared_gap(pbox, peer_shape.named[name]));
        };
        if (part_names.empty())
            for (const Box& lbox : proto.shape.named) scan(shifted(lbox, pose.at));
        else
            for (const std::size_t name : part_names) scan(shifted(proto.shape.named[name], pose.at));
        const bool ok = rule.sense == Sense::at_least
                            ? best >= squared(limit + guard)
                            : (limit >= guard && best <= squared(limit - guard));
        if (!ok) return true;
    }
    return false;
}

Nm Kernel::net_length(std::size_t net, std::size_t moved, const Pose* pose) const {
    const auto& pins = problem_.nets[net].pins;
    const std::size_t count = pins.size();
    if (count < 2) return 0;
    std::vector<Point>& points = scratch_points_;
    points.clear();
    for (const auto& pin : pins) {
        if (absent_[pin.part] && !(pose && pin.part == moved)) continue;
        if (pose && pin.part == moved) {
            const Variant& variant = problem_.footprints[problem_.parts[pin.part].footprint].on(pose->face);
            points.push_back(placed(variant.pads[pin.pad].centre, pose->at, pose->turn));
        } else {
            points.push_back(shapes_[pin.part].lands[pin.pad].disc.centre);
        }
    }
    const std::size_t present = points.size();
    if (present < 2) return 0;
    if (present == 2) {
        const Nm dx = points[0].x - points[1].x, dy = points[0].y - points[1].y;
        return (dx < 0 ? -dx : dx) + (dy < 0 ? -dy : dy);
    }
    std::vector<Nm>& best = scratch_best_;
    std::vector<char>& used = scratch_used_;
    best.assign(present, std::numeric_limits<Nm>::max());
    used.assign(present, 0);
    best.front() = 0;
    Nm total = 0;
    for (std::size_t step = 0; step < present; ++step) {
        std::size_t pick = present;
        for (std::size_t index = 0; index < present; ++index)
            if (!used[index] && (pick == present || best[index] < best[pick])) pick = index;
        used[pick] = 1;
        total += best[pick];
        for (std::size_t index = 0; index < present; ++index) {
            if (used[index]) continue;
            const Nm dx = points[pick].x - points[index].x, dy = points[pick].y - points[index].y;
            const Nm length = (dx < 0 ? -dx : dx) + (dy < 0 ? -dy : dy);
            best[index] = std::min(best[index], length);
        }
    }
    return total;
}

const std::vector<std::size_t>& Kernel::routed_nets(std::size_t part) const {
    return index_->part_routed_nets[part];
}

std::vector<std::size_t>* Kernel::cell_bucket(Nm column, Nm row) {
    if (column >= flat_col0_ && column < flat_col0_ + flat_cols_ && row >= flat_row0_ && row < flat_row0_ + flat_rows_)
        return &flat_cells_[static_cast<std::size_t>((column - flat_col0_) * flat_rows_ + (row - flat_row0_))];
    return &cells_[key_of(column, row)];
}

const std::vector<std::size_t>* Kernel::find_bucket(Nm column, Nm row) const {
    if (column >= flat_col0_ && column < flat_col0_ + flat_cols_ && row >= flat_row0_ && row < flat_row0_ + flat_rows_)
        return &flat_cells_[static_cast<std::size_t>((column - flat_col0_) * flat_rows_ + (row - flat_row0_))];
    const auto cell = cells_.find(key_of(column, row));
    return cell == cells_.end() ? nullptr : &cell->second;
}

std::vector<std::size_t>* Kernel::obstacle_cell_bucket(Nm column, Nm row) {
    if (column >= flat_col0_ && column < flat_col0_ + flat_cols_ && row >= flat_row0_ && row < flat_row0_ + flat_rows_)
        return &obstacle_flat_cells_[static_cast<std::size_t>((column - flat_col0_) * flat_rows_ + (row - flat_row0_))];
    return &obstacle_cells_[key_of(column, row)];
}

const std::vector<std::size_t>* Kernel::find_obstacle_bucket(Nm column, Nm row) const {
    if (column >= flat_col0_ && column < flat_col0_ + flat_cols_ && row >= flat_row0_ && row < flat_row0_ + flat_rows_)
        return &obstacle_flat_cells_[static_cast<std::size_t>((column - flat_col0_) * flat_rows_ + (row - flat_row0_))];
    const auto cell = obstacle_cells_.find(key_of(column, row));
    return cell == obstacle_cells_.end() ? nullptr : &cell->second;
}

std::vector<Kernel::Key> Kernel::keys_of(Box box) const {
    std::vector<Key> keys;
    for (Nm column = cell_of(box.x0); column <= cell_of(box.x1); ++column)
        for (Nm row = cell_of(box.y0); row <= cell_of(box.y1); ++row) keys.push_back(key_of(column, row));
    return keys;
}

void Kernel::insert(std::size_t part) {
    const Box box = shapes_[part].bound;
    const std::array<Nm, 4> range{cell_of(box.x0), cell_of(box.x1), cell_of(box.y0), cell_of(box.y1)};
    std::vector<std::vector<std::size_t>*>& cells = where_[part];
    if (where_range_[part] != range || cells.empty()) {
        cells.clear();
        for (Nm column = range[0]; column <= range[1]; ++column)
            for (Nm row = range[2]; row <= range[3]; ++row) cells.push_back(cell_bucket(column, row));
        where_range_[part] = range;
    }
    for (std::vector<std::size_t>* members : cells) members->push_back(part);
}

void Kernel::remove(std::size_t part) {
    const Box box = shapes_[part].bound;
    const std::array<Nm, 4> range{cell_of(box.x0), cell_of(box.x1), cell_of(box.y0), cell_of(box.y1)};
    if (where_range_[part] != range || where_[part].empty())
        throw LayoutError("layout: " + problem_.parts[part].reference + " is taken out of cells it was not put in");
    for (std::vector<std::size_t>* members : where_[part]) {
        const auto found = std::find(members->begin(), members->end(), part);
        if (found == members->end()) continue;
        *found = members->back();
        members->pop_back();
    }
}

void Kernel::neighbours_into(Box box, std::size_t self, std::vector<std::size_t>& found, Nm margin, bool sorted) const {
    found.clear();
    if (++neighbour_epoch_ == 0) {
        std::fill(seen_neighbour_.begin(), seen_neighbour_.end(), 0);
        neighbour_epoch_ = 1;
    }
    const std::uint32_t mark = neighbour_epoch_;
    const Box reach = grown(box, margin);
    for (Nm column = cell_of(reach.x0); column <= cell_of(reach.x1); ++column)
        for (Nm row = cell_of(reach.y0); row <= cell_of(reach.y1); ++row) {
            const std::vector<std::size_t>* bucket = find_bucket(column, row);
            if (!bucket) continue;
            for (const std::size_t part : *bucket)
                if (part != self && seen_neighbour_[part] != mark) {
                    seen_neighbour_[part] = mark;
                    found.push_back(part);
                }
        }
    if (sorted) std::sort(found.begin(), found.end());
}

std::vector<std::size_t> Kernel::neighbours(Box box, std::size_t self, Nm extra) const {
    std::vector<std::size_t> found;
    neighbours_into(box, self, found, reach_ + extra);
    return found;
}

bool Kernel::same_face_courts_clash(std::size_t part, const ProtoShape& proto, const Pose& pose) const {
    const Shape& base = proto.shape;
    if (base.courts.empty() && base.discs.empty()) return false;
    const Point at = pose.at;
    const Box court_bound = shifted(base.court_bound, at);
    const Nm cx0 = cell_of(court_bound.x0), cx1 = cell_of(court_bound.x1);
    const Nm cy0 = cell_of(court_bound.y0), cy1 = cell_of(court_bound.y1);
    for (Nm column = cx0; column <= cx1; ++column) {
        for (Nm row = cy0; row <= cy1; ++row) {
            const std::vector<std::size_t>* bucket = find_bucket(column, row);
            if (!bucket) continue;
            for (const std::size_t other : *bucket) {
                if (other == part || placement_[other].face != pose.face) continue;
                const Shape& other_shape = shapes_[other];
                if (other_shape.courts.empty() && other_shape.discs.empty()) continue;
                const Box& ob = other_shape.court_bound;
                if (!(court_bound.x0 < ob.x1 && ob.x0 < court_bound.x1 &&
                      court_bound.y0 < ob.y1 && ob.y0 < court_bound.y1))
                    continue;
                for (const Box& box : base.courts) {
                    const Box shifted_box = shifted(box, at);
                    for (const Box& other_box : other_shape.courts)
                        if (overlaps(shifted_box, other_box)) return true;
                    for (const Disc& other_disc : other_shape.discs)
                        if (overlaps(shifted_box, other_disc)) return true;
                }
                for (const Disc& disc : base.discs) {
                    const Disc shifted_disc{shifted(disc.centre, at), disc.radius};
                    for (const Box& other_box : other_shape.courts)
                        if (overlaps(other_box, shifted_disc)) return true;
                    for (const Disc& other_disc : other_shape.discs)
                        if (overlaps(shifted_disc, other_disc)) return true;
                }
            }
        }
    }
    return false;
}

bool Kernel::crowds_escape(std::size_t part, const Pose& pose) const {
    if (index_->fanout_subjects.empty() || problem_.parts[part].never_crowds) return false;
    const Box gate = body_at(problem_, part, pose);
    for (const std::size_t other : index_->fanout_subjects) {
        if (other == part || absent_[other] || placement_[other].face == pose.face) continue;
        const Part& subject = problem_.parts[other];
        if (!counts_as_crowder(problem_.parts[part], subject)) continue;
        const Box& body = shapes_[other].body;
        if (!inside(gate, body) && !gap_at_least(gate, body, subject.fanout_need)) return true;
    }
    return false;
}

bool Kernel::crowds(const Part& crowder, const Part& subject) const {
    return counts_as_crowder(crowder, subject);
}

bool Kernel::copper_clear(const Shape& shape, Face face) const {
    if (!has_obstacles_) return true;
    const Nm need = problem_.rules.copper_clearance;
    if (gap_at_least(shape.lane, obstacles_bound_, need + 1)) return true;
    if (++obstacle_epoch_ == 0) {
        std::fill(seen_obstacle_.begin(), seen_obstacle_.end(), 0);
        obstacle_epoch_ = 1;
    }
    const std::uint32_t mark = obstacle_epoch_;
    const Box reach = grown(shape.lane, std::max<Nm>(0, need));
    for (Nm column = cell_of(reach.x0); column <= cell_of(reach.x1); ++column)
        for (Nm row = cell_of(reach.y0); row <= cell_of(reach.y1); ++row) {
            const std::vector<std::size_t>* bucket = find_obstacle_bucket(column, row);
            if (!bucket) continue;
            for (const std::size_t index : *bucket) {
                if (seen_obstacle_[index] == mark) continue;
                seen_obstacle_[index] = mark;
                const Obstacle& obstacle = problem_.obstacles[index];
                if (gap_at_least(shape.lane, obstacle.box, need + 1)) continue;
                const bool faced = face == Face::top ? obstacle.top : obstacle.bottom;
                for (const auto& land : shape.lands) {
                    const bool shares = land.through || faced;
                    if (!shares || (land.net != no_net && land.net == obstacle.net)) continue;
                    const bool clear = obstacle.disc ? gap_at_least(land.box, *obstacle.disc, need)
                                                     : gap_at_least(land.box, obstacle.box, need);
                    if (!clear) return false;
                }
                for (const Exit& exit : shape.exits) {
                    if (exit.net != no_net && exit.net == obstacle.net) continue;
                    if (!exit.inward && faced && !(obstacle.disc ? gap_at_least(exit.box, *obstacle.disc, need) : gap_at_least(exit.box, obstacle.box, need))) return false;
                    if (!(obstacle.disc ? gap_at_least(exit.seat, *obstacle.disc, need) : gap_at_least(obstacle.box, exit.seat, need))) return false;
                }
            }
        }
    return true;
}

Nm Kernel::rules_reach() const {
    return std::max({problem_.rules.via_pad, problem_.rules.via_ground, problem_.rules.via_hole});
}

std::vector<Point> Kernel::via_sites_at(std::size_t owner, const Pose& pose) const {
    const Part& item = problem_.parts[owner];
    std::vector<Point> out;
    out.reserve(item.via_sites.size());
    const bool flipped = pose.face != item.via_face;
    const bool across_x = flipped && *mirrors_across_x(problem_.footprints[item.footprint]);
    for (const Point& site : item.via_sites) {
        const Point local = !flipped ? site : across_x ? Point{-site.x, site.y} : Point{site.x, -site.y};
        out.push_back(placed(local, pose.at, pose.turn));
    }
    return out;
}

bool Kernel::via_closes_exit(const std::vector<Point>& sites, const Shape& guest) const {
    const Rules& rules = problem_.rules;
    for (const Point& at : sites) {
        const Box point{at.x, at.y, at.x, at.y};
        if (gap_at_least(point, guest.lane, rules_reach() + rules.exit_drill)) continue;
        for (const Exit& exit : guest.exits) {
            if (exit.net != no_net && exit.net == rules.via_net) continue;
            if (!exit.inward && !gap_at_least(point, exit.box, rules.via_pad)) return true;
            if (!gap_at_least(point, exit.seat, rules.via_pad)) return true;
            if (rules.exit_drill > 0 && !gap_at_least(point, Box{exit.seat.centre.x, exit.seat.centre.y, exit.seat.centre.x, exit.seat.centre.y},
                                                      rules.via_hole + (rules.exit_drill + 1) / 2))
                return true;
        }
    }
    return false;
}

bool Kernel::via_blocked(const Shape& owner_shape, const Shape& guest) const {
    if (owner_shape.via_sites.empty()) return false;
    const Rules& rules = problem_.rules;
    const Nm reach = rules_reach();
    const bool near_exits = !guest.exits.empty() && !gap_at_least(owner_shape.via_field, guest.lane, reach + rules.exit_drill);
    const bool near_lands = !gap_at_least(owner_shape.via_field, guest.bound, reach);
    if (!near_exits && !near_lands) return false;
    if (near_exits && via_closes_exit(owner_shape.via_sites, guest)) return true;
    if (!near_lands) return false;
    for (const Point& at : owner_shape.via_sites) {
        const Box point{at.x, at.y, at.x, at.y};
        for (const Land& land : guest.lands) {
            const Nm need = land.net != no_net && land.net == rules.via_net ? rules.via_ground : rules.via_pad;
            if (!gap_at_least(point, land.box, need)) return true;
            if (land.drill > 0 && !gap_at_least(point, Box{land.disc.centre.x, land.disc.centre.y, land.disc.centre.x, land.disc.centre.y},
                                                rules.via_hole + (land.drill + 1) / 2))
                return true;
        }
    }
    return false;
}

Nm Kernel::fan_depth(Nm pitch) const {
    const Rules& rules = problem_.rules;
    const double via = static_cast<double>(rules.exit_via), gap = static_cast<double>((rules.exit_crowd - rules.exit_width) / 2),
                 track = static_cast<double>(rules.exit_width), step = static_cast<double>(pitch);
    if (step <= 0) throw LayoutError("layout: a row of crowded pins has no pitch to fan its vias out over");
    if (step <= track + gap)
        throw LayoutError("layout: no number of via rows fans out pins at a " + std::to_string(to_mm(pitch)) + " mm pitch, as each row adds a track and its gap between two vias of a row");
    std::size_t rows = 1;
    while (static_cast<double>(rows) * step < via + gap + static_cast<double>(rows - 1) * (track + gap)) ++rows;
    if (rows > 1 && step < via / 2 + gap + track / 2)
        throw LayoutError("layout: a track cannot pass a via of the neighbouring pin at a " + std::to_string(to_mm(pitch)) + " mm pitch");
    const double first = gap + via / 2;
    const double offset = rows > 1 ? std::sqrt(std::max(0.0, (via + gap) * (via + gap) - step * step)) : 0.0;
    return static_cast<Nm>(std::ceil(first + static_cast<double>(rows - 1) * offset + via / 2));
}

std::vector<Kernel::ExitPad> Kernel::exit_pads_of(const Variant& variant) const {
    std::vector<ExitPad> found;
    const Rules& rules = problem_.rules;
    if (rules.exit_reach <= 0) return found;
    std::vector<std::size_t> flat;
    Nm across = 0, down = 0;
    for (std::size_t pad = 0; pad < variant.pads.size(); ++pad) {
        const Box box = variant.pads[pad].copper();
        across += box.x0 + box.x1;
        down += box.y0 + box.y1;
        if (!variant.pads[pad].through) flat.push_back(pad);
    }
    if (flat.size() < rules.exit_pins) return found;
    const Nm count = static_cast<Nm>(variant.pads.size());
    for (const std::size_t pad : flat) {
        const Box box = variant.pads[pad].copper();
        const Nm wide = box.x1 - box.x0, tall = box.y1 - box.y0;
        if (wide == tall) continue;
        std::vector<std::size_t> crowders;
        for (const std::size_t other : flat)
            if (other != pad && !gap_at_least(box, variant.pads[other].copper(), rules.exit_crowd)) crowders.push_back(other);
        if (crowders.empty()) continue;
        const Nm sign = (wide > tall ? (box.x0 + box.x1) * count >= across : (box.y0 + box.y1) * count >= down) ? 1 : -1;
        const Point out = wide > tall ? Point{sign, 0} : Point{0, sign};
        Nm pitch = std::numeric_limits<Nm>::max();
        bool has_pos_crowder = false, has_neg_crowder = false;
        const Point perp{-out.y, out.x};
        for (const std::size_t other : crowders) {
            const Box near = variant.pads[other].copper();
            const Nm along = out.x != 0 ? std::abs((near.x0 + near.x1) - (box.x0 + box.x1)) / 2 : std::abs((near.y0 + near.y1) - (box.y0 + box.y1)) / 2;
            const Nm across_row = out.x != 0 ? std::abs((near.y0 + near.y1) - (box.y0 + box.y1)) / 2 : std::abs((near.x0 + near.x1) - (box.x0 + box.x1)) / 2;
            if (along * 2 < (out.x != 0 ? wide : tall) && across_row > 0) pitch = std::min(pitch, across_row);
            const Nm dx = (near.x0 + near.x1) - (box.x0 + box.x1);
            const Nm dy = (near.y0 + near.y1) - (box.y0 + box.y1);
            const Nm offset = dx * perp.x + dy * perp.y;
            if (offset > 0) has_pos_crowder = true;
            if (offset < 0) has_neg_crowder = true;
        }
        const bool flanked = has_pos_crowder && has_neg_crowder;
        const Box behind = out.x > 0   ? Box{box.x0 - rules.exit_reach, box.y0, box.x0, box.y1}
                           : out.x < 0 ? Box{box.x1, box.y0, box.x1 + rules.exit_reach, box.y1}
                           : out.y > 0 ? Box{box.x0, box.y0 - rules.exit_reach, box.x1, box.y0}
                                       : Box{box.x0, box.y1, box.x1, box.y1 + rules.exit_reach};
        bool shut = false;
        for (std::size_t other = 0; other < variant.pads.size() && !shut; ++other)
            shut = other != pad && overlaps(variant.pads[other].copper(), behind);
        found.push_back({pad, out, std::move(crowders), shut, pitch == std::numeric_limits<Nm>::max() ? 0 : pitch, flanked});
    }
    return found;
}

bool Kernel::fixed_together(std::size_t first, std::size_t second) const {
    return problem_.parts[first].fixed && problem_.parts[second].fixed;
}

bool Kernel::shares_diff_pair(std::size_t first, std::size_t second) const {
    if (!index_->has_diff_peer[first] || !index_->has_diff_peer[second]) return false;
    const auto& peers = index_->diff_peers[first];
    return std::binary_search(peers.begin(), peers.end(), second);
}

bool Kernel::held_together(std::size_t first, std::size_t second) const {
    if (problem_.parts[first].fixed && problem_.parts[second].fixed) return true;
    const auto& first_fields = field_state_->fields[first];
    const auto& second_fields = field_state_->fields[second];
    return std::any_of(first_fields.begin(), first_fields.end(), [&](std::size_t field) {
        return std::find(second_fields.begin(), second_fields.end(), field) != second_fields.end();
    });
}

bool Kernel::exits_clear(const Shape& subject, const Shape& other, bool same_face, bool tracks) const {
    if (subject.exits.empty() || other.lands.empty() ||
        gap_at_least(subject.lane, other.bound, problem_.rules.copper_clearance))
        return true;
    for (const Exit& exit : subject.exits) {
        if (gap_at_least(exit.hull, other.bound, problem_.rules.copper_clearance)) continue;
        for (const Land& land : other.lands) {
            if (land.net != no_net && land.net == exit.net) continue;
            const Nm need = std::max(land_clearance(exit.net), land_clearance(land.net));
            if (!exit.inward && tracks && (same_face || land.through) &&
                !(land.disc.radius > 0 ? gap_at_least(exit.box, land.disc, need) : gap_at_least(exit.box, land.box, need)))
                return false;
            if (!(land.disc.radius > 0 ? gap_at_least(exit.seat, land.disc, need) : gap_at_least(land.box, exit.seat, need))) return false;
        }
    }
    return true;
}

Nm Kernel::land_clearance(int net) const {
    return net == no_net ? problem_.rules.copper_clearance : problem_.nets[static_cast<std::size_t>(net)].clearance;
}

Nm Kernel::spacing_needed(std::size_t first, std::size_t second) const {
    const Part& a = problem_.parts[first];
    const Part& b = problem_.parts[second];
    const Nm wanted = std::max(a.spacing, b.spacing);
    if (wanted <= 0 || (a.fixed && b.fixed)) return 0;
    const auto found = index_->spacing_limits.find(
        key_of(static_cast<Nm>(std::min(first, second)), static_cast<Nm>(std::max(first, second))));
    return found == index_->spacing_limits.end() ? wanted : std::min(wanted, found->second);
}

bool Kernel::lands_clear(const Shape& first, Face first_face, const Shape& second, Face second_face) const {
    if (first.lands.empty() || second.lands.empty()) return true;
    if (first_face != second_face && first.holes.empty() && second.holes.empty()) return true;
    if (gap_at_least(first.bound, second.bound, problem_.rules.copper_clearance)) return true;
    for (const auto& a : first.lands)
        for (const auto& b : second.lands) {
            if (first_face != second_face && !a.through && !b.through) continue;
            if (a.net != no_net && a.net == b.net) continue;
            const Nm need = std::max(land_clearance(a.net), land_clearance(b.net));
            const bool apart = a.disc.radius > 0 && b.disc.radius > 0 ? gap_at_least(a.disc, b.disc, need)
                               : a.disc.radius > 0                    ? gap_at_least(b.box, a.disc, need)
                               : b.disc.radius > 0                    ? gap_at_least(a.box, b.disc, need)
                                                                      : gap_at_least(a.box, b.box, need);
            if (!apart) return false;
        }
    return true;
}

std::optional<Breach> Kernel::self_breach(std::size_t part, const Shape& shape, const Pose& pose) const {
    const Part& item = problem_.parts[part];
    const Box outline = board_.outline();
    const bool mlcc = problem_.rules.edge_clearance > 0 && is_smd_mlcc(item, !shape.holes.empty());
    const Nm edge = mlcc ? std::max(problem_.rules.edge_clearance, static_cast<Nm>(constants::mlcc_edge_clearance.value))
                         : problem_.rules.edge_clearance;
    if (shape.pads && !inside(*shape.pads, grown(outline, -edge)))
        return Breach::off_board;
    if (mlcc && !inside(shape.body, grown(outline, -edge)))
        return Breach::off_board;
    if (problem_.rules.via_edge > 0 && !shape.via_sites.empty()) {
        const Box inner = grown(board_.outline(), -problem_.rules.via_edge);
        for (const Point& at : shape.via_sites)
            if (!inside(Box{at.x, at.y, at.x, at.y}, inner)) return Breach::via_field;
    }
    if (!item.edge && problem_.rules.edge_setback > 0 &&
        !inside(shape.gate, grown(board_.outline(), -problem_.rules.edge_setback)))
        return Breach::off_board;
    if (!item.fixed && !item.edge) {
        const Box legal = grown(board_.outline(), -problem_.rules.edge_clearance);
        if (std::any_of(shape.exits.begin(), shape.exits.end(), [&](const Exit& exit) { return !inside(exit.hull, legal); }))
            return Breach::exit;
    }
    if (item.corner && pose.at != corner_site(board_, *item.corner)) return Breach::corner;
    if (!item.fixed && !copper_clear(shape, pose.face)) return Breach::copper;
    for (std::size_t reserve = 0; reserve < reserve_boxes_.size(); ++reserve) {
        const Reserve& field = problem_.reserves[reserve];
        const bool faced = pose.face == Face::top ? field.top : field.bottom;
        const bool guest = std::find(field.guests.begin(), field.guests.end(), part) != field.guests.end() || taps_member(part, field);
        const auto& part_freed = field_state_->freed[part];
        const bool freed = std::find(part_freed.begin(), part_freed.end(), reserve) != part_freed.end();
        if ((!faced && shape.holes.empty()) || owns(reserve, part) || freed || (guest && shape.holes.empty())) continue;
        if (overlaps(shape.bound, reserve_boxes_[reserve])) return Breach::reserved;
    }
    if (!item.fixed && problem_.rules.plane_margin > 0) {
        const Box outline = board_.outline();
        Box relief = grown(outline, -problem_.rules.plane_margin);
        if (item.edge)
            relief = turned(item.edge->mouth_on(pose.face), pose.turn).y != 0 ? Box{relief.x0, outline.y0, relief.x1, outline.y1}
                                                               : Box{outline.x0, relief.y0, outline.x1, relief.y1};
        for (const auto& land : shape.lands)
            if (land.through && land.net != no_net &&
                problem_.nets[static_cast<std::size_t>(land.net)].category == Category::plane &&
                !inside(land.box, relief))
                return Breach::off_board;
    }
    if (pose.face == Face::bottom && item.top_only) return Breach::bottom_face;
    if (board_.module_body && pose.face == Face::top && !item.core_exempt &&
        !gap_at_least(shape.bound, *board_.module_body,
                      module_gap_needed(item.height ? *item.height : Nm{0}, problem_.rules.module_stack_height,
                                                   problem_.rules.module_clearance,
                                                   problem_.rules.tall_module_clearance)))
        return Breach::module_core;
    return std::nullopt;
}

std::optional<Breach> Kernel::pair_breach(std::size_t first, const Shape& first_shape, Face first_face,
                                          std::size_t second, const Shape& second_shape,
                                          Face second_face, Nm guard) const {
    const auto tht_solder_clear = [](const Part& tht_part, const Shape& tht_shape, const Shape& smd_shape) {
        if (is_mounting_hole(tht_part) || tht_shape.holes.empty() || smd_shape.lands.empty()) return true;
        const Nm need = static_cast<Nm>(constants::tht_solder_clearance.value);
        if (gap_at_least(tht_shape.bound, smd_shape.bound, need)) return true;
        for (const auto& hole : tht_shape.lands) {
            if (!hole.through || hole.drill <= 0) continue;
            for (const auto& pad : smd_shape.lands) {
                if (pad.through) continue;
                if (!land_gap_at_least(hole.box, hole.disc, pad.box, pad.disc, need)) return false;
            }
        }
        return true;
    };
    if (first_face != second_face) {
        const Part& above = problem_.parts[first];
        const Part& below = problem_.parts[second];
        if ((above.isolated || below.isolated) && court_bounds_overlap(first_shape, second_shape) &&
            courts_overlap(first_shape.courts, first_shape.discs, second_shape.courts, second_shape.discs))
            return Breach::overlap;
        if (!(above.fixed && below.fixed) && is_mounting_hole(above) != is_mounting_hole(below) &&
            above.part_class != PartClass::fiducial && below.part_class != PartClass::fiducial &&
            !courts_apart(first_shape.courts, first_shape.discs, second_shape.courts, second_shape.discs,
                          static_cast<Nm>(constants::mounting_hole_standoff.value)))
            return Breach::overlap;
        if (((above.field_source && below.field_sensitive) || (below.field_source && above.field_sensitive)) &&
            !courts_apart(first_shape.courts, first_shape.discs, second_shape.courts, second_shape.discs,
                          static_cast<Nm>(constants::inductor_emi_fringe.value)))
            return Breach::under_inductor;
        if (!(above.fixed && below.fixed) &&
            ((above.field_source && emi_sensitive_connector(below)) || (below.field_source && emi_sensitive_connector(above))) &&
            !courts_apart(first_shape.courts, first_shape.discs, second_shape.courts, second_shape.discs,
                          static_cast<Nm>(constants::inductor_connector_emi_fringe.value)))
            return Breach::under_inductor;
        if (!(above.fixed && below.fixed) &&
            ((above.field_source && below.part_class == PartClass::integrated_circuit) ||
             (below.field_source && above.part_class == PartClass::integrated_circuit)) &&
            court_bounds_overlap(first_shape, second_shape) &&
            courts_overlap(first_shape.courts, first_shape.discs, second_shape.courts, second_shape.discs))
            return Breach::under_inductor;
        if (!(above.fixed && below.fixed) &&
            ((above.part_class == PartClass::crystal && below.part_class == PartClass::integrated_circuit) ||
             (below.part_class == PartClass::crystal && above.part_class == PartClass::integrated_circuit)) &&
            court_bounds_overlap(first_shape, second_shape) &&
            courts_overlap(first_shape.courts, first_shape.discs, second_shape.courts, second_shape.discs))
            return Breach::overlap;
        if (!(above.fixed && below.fixed) &&
            ((above.thermal_hot && below.thermal_hot) ||
             (index_->part_group[first] != index_->part_group[second] &&
              ((above.thermal_hot && below.field_sensitive) || (below.thermal_hot && above.field_sensitive)))) &&
            court_bounds_overlap(first_shape, second_shape) &&
            courts_overlap(first_shape.courts, first_shape.discs, second_shape.courts, second_shape.discs))
            return Breach::overlap;
        if (!(above.fixed && below.fixed) &&
            ((above.part_class == PartClass::control_switch && below.part_class == PartClass::integrated_circuit) ||
             (below.part_class == PartClass::control_switch && above.part_class == PartClass::integrated_circuit)) &&
            court_bounds_overlap(first_shape, second_shape) &&
            courts_overlap(first_shape.courts, first_shape.discs, second_shape.courts, second_shape.discs))
            return Breach::overlap;
        if (!(above.fixed && below.fixed) &&
            ((mating_flex_source(above) && flex_sensitive_mlcc(below, second_shape.body)) ||
             (mating_flex_source(below) && flex_sensitive_mlcc(above, first_shape.body))) &&
            court_bounds_overlap(first_shape, second_shape) &&
            courts_overlap(first_shape.courts, first_shape.discs, second_shape.courts, second_shape.discs))
            return Breach::overlap;
        if (!(above.fixed && below.fixed) &&
            ((above.part_class == PartClass::test_point && test_point_opposite_forbidden(below)) ||
             (below.part_class == PartClass::test_point && test_point_opposite_forbidden(above))) &&
            court_bounds_overlap(first_shape, second_shape) &&
            courts_overlap(first_shape.courts, first_shape.discs, second_shape.courts, second_shape.discs))
            return Breach::overlap;
        if (!(above.fixed && below.fixed) && shares_diff_pair(first, second) &&
            !courts_apart(first_shape.courts, first_shape.discs, second_shape.courts, second_shape.discs,
                          static_cast<Nm>(constants::diff_opposite_face_gap.value)))
            return Breach::overlap;
        if (!(above.fixed && below.fixed) &&
            ((!first_shape.ep_pads.empty() && courts_overlap(first_shape.ep_pads, {}, second_shape.courts, second_shape.discs)) ||
             (!second_shape.ep_pads.empty() && courts_overlap(second_shape.ep_pads, {}, first_shape.courts, first_shape.discs))))
            return Breach::overlap;
        if (!(above.fixed && below.fixed) &&
            ((below.part_class == PartClass::capacitor && !first_shape.hot_power_pads.empty() &&
              courts_overlap(first_shape.hot_power_pads, {}, second_shape.courts, second_shape.discs)) ||
             (above.part_class == PartClass::capacitor && !second_shape.hot_power_pads.empty() &&
              courts_overlap(second_shape.hot_power_pads, {}, first_shape.courts, first_shape.discs))))
            return Breach::overlap;
        if (courts_overlap(first_shape.holes, {}, second_shape.courts, second_shape.discs) ||
            courts_overlap(second_shape.holes, {}, first_shape.courts, first_shape.discs))
            return Breach::overlap;
        if (!(above.fixed && below.fixed) && !above.module && !below.module &&
            (!tht_solder_clear(above, first_shape, second_shape) ||
             !tht_solder_clear(below, second_shape, first_shape)))
            return Breach::overlap;
        if (!lands_clear(first_shape, first_face, second_shape, second_face)) return Breach::copper;
        if (!fixed_together(first, second)) {
            const bool tracks = !fixed_together(first, second);
            if (!exits_clear(first_shape, second_shape, false, tracks) || !exits_clear(second_shape, first_shape, false, tracks)) return Breach::exit;
        }
        return std::nullopt;
    }
    const Part& a = problem_.parts[first];
    const Part& b = problem_.parts[second];
    if (court_bounds_overlap(first_shape, second_shape) &&
        courts_overlap(first_shape.courts, first_shape.discs, second_shape.courts, second_shape.discs))
        return Breach::overlap;
    if (!(a.fixed && b.fixed) && is_mounting_hole(a) != is_mounting_hole(b) &&
        a.part_class != PartClass::fiducial && b.part_class != PartClass::fiducial &&
        !courts_apart(first_shape.courts, first_shape.discs, second_shape.courts, second_shape.discs,
                      static_cast<Nm>(constants::mounting_hole_standoff.value)))
        return Breach::overlap;
    if (!lands_clear(first_shape, first_face, second_shape, second_face)) return Breach::copper;
    if (!fixed_together(first, second)) {
        const bool tracks = !fixed_together(first, second);
        if (!exits_clear(first_shape, second_shape, true, tracks) || !exits_clear(second_shape, first_shape, true, tracks)) return Breach::exit;
    }
    const Nm spacing = spacing_needed(first, second);
    if (spacing > 0 && !courts_apart(first_shape.courts, first_shape.discs, second_shape.courts, second_shape.discs, spacing))
        return Breach::spacing;
    if (index_->part_group[first] != index_->part_group[second] && !(a.fixed && b.fixed) &&
        ((a.field_source && b.field_sensitive) || (b.field_source && a.field_sensitive)) &&
        !courts_apart(first_shape.courts, first_shape.discs, second_shape.courts, second_shape.discs,
                      static_cast<Nm>(constants::inductor_emi_fringe.value)))
        return Breach::under_inductor;
    if (!(a.fixed && b.fixed) &&
        ((a.field_source && emi_sensitive_connector(b)) || (b.field_source && emi_sensitive_connector(a))) &&
        !courts_apart(first_shape.courts, first_shape.discs, second_shape.courts, second_shape.discs,
                      static_cast<Nm>(constants::inductor_connector_emi_fringe.value)))
        return Breach::under_inductor;
    if (a.fanout_subject && crowds(b, a) && !gap_at_least(first_shape.body, second_shape.body, a.fanout_need) &&
        beside_escape(first_shape.escape, first_shape.body, second_shape.body, guard))
        return Breach::fanout;
    if (b.fanout_subject && crowds(a, b) && !gap_at_least(first_shape.body, second_shape.body, b.fanout_need) &&
        beside_escape(second_shape.escape, second_shape.body, first_shape.body, guard))
        return Breach::fanout;
    return std::nullopt;
}

Nm Kernel::named_gap(const Shape& anchor, const std::vector<std::size_t>& names, const Shape& member,
                     const std::vector<std::size_t>& member_names) const {
    Nm best = std::numeric_limits<Nm>::max();
    const auto scan = [&](const Box& box) {
        if (member_names.empty())
            for (const auto& other : member.named) best = std::min(best, squared_gap(box, other));
        else
            for (const std::size_t name : member_names) best = std::min(best, squared_gap(box, member.named[name]));
    };
    if (names.empty())
        for (const auto& box : anchor.named) scan(box);
    else
        for (const std::size_t name : names) scan(anchor.named[name]);
    return best;
}

bool Kernel::pad_gap_met(const PadGap& rule, Nm limit, const Shape& anchor, const Shape& member, Nm guard) const {
    const Nm gap = named_gap(anchor, rule.anchor_names, member, rule.member_names);
    if (rule.sense == Sense::at_least) return gap >= squared(limit + guard);
    return limit >= guard && gap <= squared(limit - guard);
}

bool Kernel::nearest_met(const NearestGap& rule, std::size_t moved, const Shape* shape, const Pose* pose,
                         Nm guard) const {
    const auto shape_of_part = [&](std::size_t part) -> const Shape& {
        return shape && part == moved ? *shape : shapes_[part];
    };
    const auto face_of_part = [&](std::size_t part) {
        return pose && part == moved ? pose->face : placement_[part].face;
    };
    Nm best = std::numeric_limits<Nm>::max();
    bool pending = false;
    for (const std::size_t member : rule.members) {
        if (absent_[member] && !(shape && member == moved)) {
            pending = true;
            continue;
        }
        if (rule.same_face && face_of_part(member) != face_of_part(rule.anchor)) continue;
        best = std::min(best, named_gap(shape_of_part(rule.anchor), rule.anchor_names, shape_of_part(member), {}));
    }
    if (pending && best == std::numeric_limits<Nm>::max()) return true;
    return rule.limit >= guard && best <= squared(rule.limit - guard);
}

bool Kernel::taps_member(std::size_t part, const Reserve& field) const {
    for (const std::size_t index : index_->tap_rules[part]) {
        const Tap& rule = problem_.constraints.taps[index];
        if (rule.part != part) continue;
        for (const Pin& pin : problem_.nets[static_cast<std::size_t>(rule.net)].pins)
            if (!problem_.parts[pin.part].module && std::find(field.members.begin(), field.members.end(), pin.part) != field.members.end())
                return true;
    }
    return false;
}

Nm Kernel::tap_allowance(std::size_t mate, const Box& land, const Shape& tap, Face face) const {
    if (!problem_.parts[mate].module) return 0;
    const Point at{(land.x0 + land.x1) / 2, (land.y0 + land.y1) / 2};
    const Nm body = std::max(tap.bound.width(), tap.bound.height());
    Nm allowance = 0;
    const Box safe = grown(board_.outline(), -(problem_.rules.edge_clearance + body));
    const auto out_of = [&](const Box& box) {
        if (at.x <= box.x0 || at.x >= box.x1 || at.y <= box.y0 || at.y >= box.y1) return;
        std::optional<Nm> best;
        const auto offer = [&](bool valid, Nm dist) {
            if (valid) best = best ? std::min(*best, dist) : dist;
        };
        offer(box.x0 >= safe.x0, at.x - box.x0);
        offer(box.x1 <= safe.x1, box.x1 - at.x);
        offer(box.y0 >= safe.y0, at.y - box.y0);
        offer(box.y1 <= safe.y1, box.y1 - at.y);
        const Nm span = best.value_or(std::min(std::min(at.x - box.x0, box.x1 - at.x), std::min(at.y - box.y0, box.y1 - at.y)));
        allowance = std::max(allowance, span + body);
    };
    if (face == Face::top && board_.module_body)
        out_of(grown(*board_.module_body, module_gap_needed(Nm{0}, problem_.rules.module_stack_height, problem_.rules.module_clearance,
                                                              problem_.rules.tall_module_clearance)));
    const bool mate_field = !board_.module_body && face == Face::top && placement_[mate].face == Face::bottom;
    for (std::size_t reserve = 0; reserve < reserve_boxes_.size(); ++reserve) {
        const Reserve& field = problem_.reserves[reserve];
        if ((mate_field || (face == Face::top ? field.top : field.bottom)) &&
            std::find(field.members.begin(), field.members.end(), mate) != field.members.end())
            out_of(reserve_boxes_[reserve]);
    }
    if (mate_field && !shapes_[mate].exits.empty()) {
        Box exits_hull = shapes_[mate].exits.front().hull;
        for (const Exit& exit : shapes_[mate].exits) exits_hull = united(exits_hull, exit.hull);
        out_of(grown(exits_hull, problem_.rules.copper_clearance));
    }
    return allowance;
}

bool Kernel::tap_met(const Tap& rule, std::size_t moved, const Shape* shape, const Pose* pose) const {
    const auto shape_of_part = [&](std::size_t part) -> const Shape& {
        return shape && part == moved ? *shape : shapes_[part];
    };
    const auto present = [&](std::size_t part) { return !absent_[part] || (shape && part == moved); };
    if (!present(rule.part)) return true;
    const auto middle = [](const Box& box) {
        return std::pair<double, double>{(static_cast<double>(box.x0) + static_cast<double>(box.x1)) / 2,
                                         (static_cast<double>(box.y0) + static_cast<double>(box.y1)) / 2};
    };
    const Box tap = shape_of_part(rule.part).lands[rule.pad].box;
    const Face face = pose && rule.part == moved ? pose->face : placement_[rule.part].face;
    const auto at = middle(tap);
    std::vector<std::pair<double, double>>& points = scratch_middles_;
    std::vector<double>& reach = scratch_reach_;
    points.clear();
    reach.clear();
    for (const Pin& pin : problem_.nets[static_cast<std::size_t>(rule.net)].pins) {
        if (pin.part == rule.part || problem_.parts[pin.part].part_class == PartClass::test_point || !present(pin.part)) continue;
        const Box land = shape_of_part(pin.part).lands[pin.pad].box;
        if (squared_gap(tap, land) <= squared(rule.limit + tap_allowance(pin.part, land, shape_of_part(rule.part), face))) return true;
        points.push_back(middle(land));
        reach.push_back(std::hypot(points.back().first - at.first, points.back().second - at.second));
    }
    if (points.empty()) return true;
    for (std::size_t first = 0; first < points.size(); ++first)
        for (std::size_t second = first + 1; second < points.size(); ++second)
            if (reach[first] + reach[second] -
                    std::hypot(points[first].first - points[second].first, points[first].second - points[second].second) <=
                static_cast<double>(rule.limit))
                return true;
    return false;
}

Nm Kernel::tap_room(const Tap& rule) const {
    Nm room = 0;
    for (const Pin& pin : problem_.nets[static_cast<std::size_t>(rule.net)].pins) {
        if (pin.part == rule.part || absent_[pin.part]) continue;
        for (const Face face : {Face::top, Face::bottom})
            room = std::max(room, tap_allowance(pin.part, shapes_[pin.part].lands[pin.pad].box, shapes_[rule.part], face));
    }
    return room;
}

TapFigure Kernel::tap_figure(const Tap& rule) const {
    TapFigure figure;
    figure.met = tap_met(rule, placement_.size(), nullptr, nullptr);
    if (absent_[rule.part]) return figure;
    const Box tap = shapes_[rule.part].lands[rule.pad].box;
    const double x = (static_cast<double>(tap.x0) + static_cast<double>(tap.x1)) / 2, y = (static_cast<double>(tap.y0) + static_cast<double>(tap.y1)) / 2;
    std::vector<std::pair<double, double>> points;
    for (const Pin& pin : problem_.nets[static_cast<std::size_t>(rule.net)].pins) {
        if (pin.part == rule.part || problem_.parts[pin.part].part_class == PartClass::test_point || absent_[pin.part]) continue;
        const Box land = shapes_[pin.part].lands[pin.pad].box;
        const double gap = std::sqrt(static_cast<double>(squared_gap(tap, land)));
        if (!figure.stub || gap < *figure.stub) {
            figure.stub = gap;
            figure.allowance = tap_allowance(pin.part, land, shapes_[rule.part], placement_[rule.part].face);
            figure.nearest = pin.part;
        }
        points.push_back({(static_cast<double>(land.x0) + static_cast<double>(land.x1)) / 2, (static_cast<double>(land.y0) + static_cast<double>(land.y1)) / 2});
    }
    for (std::size_t first = 0; first < points.size(); ++first)
        for (std::size_t second = first + 1; second < points.size(); ++second) {
            const double detour = std::hypot(points[first].first - x, points[first].second - y) + std::hypot(points[second].first - x, points[second].second - y) -
                                  std::hypot(points[first].first - points[second].first, points[first].second - points[second].second);
            if (!figure.detour || detour < *figure.detour) figure.detour = detour;
        }
    return figure;
}

Kernel::GroupSummary Kernel::summarise(std::size_t rule_index, bool second, std::size_t moved, const Shape* shape,
                                       const Pose* pose) const {
    const GroupGap& rule = problem_.constraints.group_gaps[rule_index];
    const GroupGapIds& ids = index_->group_gap_ids[rule_index];
    GroupSummary summary;
    if (second && rule.second_is_core) {
        if (!board_.module_core) return summary;
        summary.hull = board_.module_core;
        summary.x = static_cast<double>(summary.hull->x0 + summary.hull->x1) / 2;
        summary.y = static_cast<double>(summary.hull->y0 + summary.hull->y1) / 2;
        summary.count = 1;
        return summary;
    }
    if (second && !ids.has_second) return summary;
    const std::size_t gid = second ? ids.second : ids.first;
    for (const std::size_t part : index_->group_members[gid]) {
        if (absent_[part] && !(shape && part == moved)) continue;
        const Shape& item = shape && part == moved ? *shape : shapes_[part];
        const Point at = pose && part == moved ? pose->at : placement_[part].at;
        if (item.pads) summary.hull = summary.hull ? united(*summary.hull, *item.pads) : *item.pads;
        summary.x += static_cast<double>(at.x);
        summary.y += static_cast<double>(at.y);
        summary.count += 1;
    }
    if (summary.count == 0) return summary;
    summary.x /= summary.count;
    summary.y /= summary.count;
    return summary;
}

std::optional<double> Kernel::group_distance(std::size_t rule_index, std::size_t moved, const Shape* shape,
                                             const Pose* pose) const {
    const GroupGap& rule = problem_.constraints.group_gaps[rule_index];
    const GroupSummary first = summarise(rule_index, false, moved, shape, pose);
    const GroupSummary second = summarise(rule_index, true, moved, shape, pose);
    if (rule.measure == GroupMeasure::hull_gap) {
        if (!first.hull || !second.hull) return std::nullopt;
        return std::sqrt(static_cast<double>(squared_gap(*first.hull, *second.hull)));
    }
    if (first.count == 0 || second.count == 0) return std::nullopt;
    return std::hypot(first.x - second.x, first.y - second.y);
}

bool Kernel::group_gap_met(std::size_t rule_index, std::size_t moved, const Shape* shape, const Pose* pose,
                           Nm guard) const {
    const GroupGap& rule = problem_.constraints.group_gaps[rule_index];
    const GroupSummary first = summarise(rule_index, false, moved, shape, pose);
    const GroupSummary second = summarise(rule_index, true, moved, shape, pose);
    if (rule.measure == GroupMeasure::hull_gap) {
        if (!first.hull || !second.hull) return false;
        const Nm gap = squared_gap(*first.hull, *second.hull);
        if (rule.sense == Sense::at_least) return gap >= squared(rule.limit + guard);
        return rule.limit >= guard && gap <= squared(rule.limit - guard);
    }
    if (first.count == 0 || second.count == 0) return false;
    const double distance = std::hypot(first.x - second.x, first.y - second.y);
    if (rule.sense == Sense::at_least) return distance >= static_cast<double>(rule.limit + guard);
    return distance <= static_cast<double>(rule.limit - guard);
}

std::vector<Margin> Kernel::margins() const {
    std::vector<Margin> out;
    const Constraints& rules = problem_.constraints;
    const auto signed_margin = [](Sense sense, Nm limit, double measured) {
        return sense == Sense::at_most ? static_cast<double>(limit) - measured : measured - static_cast<double>(limit);
    };
    const auto length = [](Nm squared_length) {
        return squared_length == std::numeric_limits<Nm>::max() ? std::numeric_limits<double>::infinity()
                                                                 : std::sqrt(static_cast<double>(squared_length));
    };
    for (std::size_t index = 0; index < rules.pad_gaps.size(); ++index) {
        const auto& rule = rules.pad_gaps[index];
        out.push_back({"pad_gap", rule.source, signed_margin(rule.sense, pad_gap_limit(index),
            length(named_gap(shapes_[rule.anchor], rule.anchor_names, shapes_[rule.member], rule.member_names)))});
    }
    for (const auto& rule : rules.soft_gaps)
        out.push_back({"soft_gap", rule.source, signed_margin(rule.sense, rule.limit,
            length(named_gap(shapes_[rule.anchor], rule.anchor_names, shapes_[rule.member], rule.member_names)))});
    for (const auto& rule : rules.nearest_gaps) {
        Nm best = std::numeric_limits<Nm>::max();
        for (const std::size_t member : rule.members)
            if (!rule.same_face || placement_[member].face == placement_[rule.anchor].face)
                best = std::min(best, named_gap(shapes_[rule.anchor], rule.anchor_names, shapes_[member], {}));
        out.push_back({"nearest_gap", rule.source, signed_margin(Sense::at_most, rule.limit, length(best))});
    }
    for (std::size_t index = 0; index < rules.group_gaps.size(); ++index) {
        const auto& rule = rules.group_gaps[index];
        const auto distance = group_distance(index, placement_.size(), nullptr, nullptr);
        out.push_back({"group_gap", rule.source,
                       distance ? signed_margin(rule.sense, rule.limit, *distance)
                                : -std::numeric_limits<double>::infinity()});
    }
    return out;
}

bool Kernel::edge_met_gate(const Part& item, const Box& gate, const Pose& pose) const {
    const Box outline = board_.outline();
    const std::array<Nm, edge_count> distance{gate.y0 - outline.y0, outline.y1 - gate.y1,
                                              gate.x0 - outline.x0, outline.x1 - gate.x1};
    const std::array<Point, edge_count> outward{Point{0, -1}, Point{0, 1}, Point{-1, 0}, Point{1, 0}};
    const std::array<Nm, edge_count> seat{pose.at.y - outline.y0, outline.y1 - pose.at.y,
                                          pose.at.x - outline.x0, outline.x1 - pose.at.x};
    const auto nearest = static_cast<std::size_t>(std::min_element(distance.begin(), distance.end()) - distance.begin());
    return distance[nearest] <= item.edge->reach &&
           turned(item.edge->mouth_on(pose.face), pose.turn) == outward[nearest] &&
           seat[nearest] == item.edge->seat;
}

bool Kernel::edge_met(const Part& item, const Shape& shape, const Pose& pose) const {
    return edge_met_gate(item, shape.gate, pose);
}

bool Kernel::connectors_met(std::size_t part, const Shape& shape, const Pose& pose, std::size_t other,
                            const Shape& other_shape, Nm guard) const {
    if (!shape.pads || !other_shape.pads) return true;
    const ConnectorRules& rules = problem_.constraints.connectors;
    const Box& a = *shape.pads;
    const Box& b = *other_shape.pads;
    const Nm cross_x = std::min(a.x1, b.x1) - std::max(a.x0, b.x0);
    const Nm cross_y = std::min(a.y1, b.y1) - std::max(a.y0, b.y0);
    if (cross_x > rules.overlap_slack && cross_y > rules.overlap_slack) return false;
    const Part& first = problem_.parts[part];
    const Part& second = problem_.parts[other];
    if (first.access || second.access || first.plug_width || second.plug_width) {
        const auto direction = [](const Part& item, const Pose& at) -> std::optional<Point> {
            if (!item.mouth) return std::nullopt;
            return turned(*item.mouth, at.turn);
        };
        const auto envelope = [](const Part& item, const Box& gate, const std::optional<Point>& mouth) {
            Box box = gate;
            if (!item.plug_width) return box;
            const bool across_x = !mouth || mouth->y != 0;
            const bool across_y = !mouth || mouth->x != 0;
            if (across_x && *item.plug_width > box.width()) {
                const Nm grow = (*item.plug_width - box.width() + 1) / 2;
                box.x0 -= grow;
                box.x1 += grow;
            }
            if (across_y && *item.plug_width > box.height()) {
                const Nm grow = (*item.plug_width - box.height() + 1) / 2;
                box.y0 -= grow;
                box.y1 += grow;
            }
            return box;
        };
        const auto room = [&](const Part& item, Box box, const std::optional<Point>& mouth) {
            if (!item.access) return box;
            const Nm side = *item.access + guard, front = item.access_front.value_or(0) + guard;
            if (!mouth || mouth->y != 0) {
                box.x0 -= side;
                box.x1 += side;
            }
            if (!mouth || mouth->x != 0) {
                box.y0 -= side;
                box.y1 += side;
            }
            if (mouth) {
                if (mouth->x > 0) box.x1 += front;
                if (mouth->x < 0) box.x0 -= front;
                if (mouth->y > 0) box.y1 += front;
                if (mouth->y < 0) box.y0 -= front;
            }
            return box;
        };
        const auto first_mouth = direction(first, pose), second_mouth = direction(second, placement_[other]);
        const Box first_box = envelope(first, shape.gate, first_mouth);
        const Box second_box = envelope(second, other_shape.gate, second_mouth);
        const auto collides = [](const Box& a, const Box& b) {
            return std::min(a.x1, b.x1) > std::max(a.x0, b.x0) && std::min(a.y1, b.y1) > std::max(a.y0, b.y0);
        };
        if (collides(first_box, second_box) || collides(room(first, first_box, first_mouth), second_box) ||
            collides(room(second, second_box, second_mouth), first_box))
            return false;
    }
    const bool first_boot = problem_.parts[part].overmold, second_boot = problem_.parts[other].overmold;
    if (!first_boot && !second_boot) return true;
    const Nm width = std::min(a.width(), b.width()), height = std::min(a.height(), b.height());
    const bool same_x = width > 0 && static_cast<double>(cross_x) >= rules.band_share * static_cast<double>(width);
    const bool same_y = height > 0 && static_cast<double>(cross_y) >= rules.band_share * static_cast<double>(height);
    if (same_x == same_y) return true;
    const Nm gap = same_y ? std::max(a.x0, b.x0) - std::min(a.x1, b.x1) : std::max(a.y0, b.y0) - std::min(a.y1, b.y1);
    return gap >= (first_boot && second_boot ? rules.overmold_gap : rules.boot_gap) + guard;
}

bool Kernel::plug_blocked(std::size_t owner, const Box& path, Face face, std::size_t other, const Shape& other_shape,
                          Face other_face, Nm guard) const {
    if (face != other_face) return false;
    const std::optional<Nm>& height = problem_.parts[other].height;
    if (height && *height <= problem_.parts[owner].plug->clear_height) return false;
    return overlaps(grown(path, guard), other_shape.gate);
}

template <typename Sink>
bool Kernel::geometry_breaches(std::size_t part, const Shape& shape, const Pose& pose, Nm guard, bool owned,
                               Sink&& sink, bool sorted) const {
    if (const auto breach = self_breach(part, shape, pose)) {
        if (sink(Violation{*breach, part, part})) return true;
    }
    const Part& subject = problem_.parts[part];
    const Nm extra = subject.fanout_subject ? subject.fanout_need : 0;
    const Box query = (shape.courts.empty() && shape.discs.empty()) ? shape.bound : united(shape.bound, shape.court_bound);
    std::vector<std::size_t>& peers = scratch_peers_;
    neighbours_into(query, part, peers, std::max(index_->part_reach[part], extra), sorted);
    bool appended = false;
    if (!index_->fanout_subjects.empty()) {
        const std::uint32_t mark = neighbour_epoch_;
        for (const std::size_t other : index_->fanout_subjects) {
            if (other == part || absent_[other] || seen_neighbour_[other] == mark) continue;
            if (gap_at_least(shape.body, shapes_[other].body, problem_.parts[other].fanout_need)) continue;
            seen_neighbour_[other] = mark;
            peers.push_back(other);
            appended = true;
        }
    }
    if (!index_->mounting_holes.empty() && !is_mounting_hole(subject) && subject.part_class != PartClass::fiducial &&
        (!shape.courts.empty() || !shape.discs.empty())) {
        const Nm standoff = static_cast<Nm>(constants::mounting_hole_standoff.value);
        const std::uint32_t mark = neighbour_epoch_;
        for (const std::size_t other : index_->mounting_holes) {
            if (other == part || absent_[other] || seen_neighbour_[other] == mark) continue;
            const Shape& other_shape = shapes_[other];
            if ((other_shape.courts.empty() && other_shape.discs.empty()) ||
                gap_at_least(shape.court_bound, other_shape.court_bound, standoff))
                continue;
            seen_neighbour_[other] = mark;
            peers.push_back(other);
            appended = true;
        }
    }
    if (appended && sorted) std::sort(peers.begin(), peers.end());
    for (const std::size_t other : peers) {
        if (owned && other < part) continue;
        if (const auto breach = pair_breach(part, shape, pose.face, other, shapes_[other], placement_[other].face,
                                            guard)) {
            if (sink(Violation{*breach, part, other})) return true;
        }
    }
    return false;
}

template <typename Sink>
bool Kernel::rule_breaches(std::size_t part, const Shape& shape, const Pose& pose, Nm guard,
                           const std::vector<char>* moved, bool owned, Sink&& sink, bool sorted) const {
    const auto guard_for = [&](std::size_t peer) { return moved && (*moved)[peer] ? Nm{0} : guard; };
    const Part& item = problem_.parts[part];
    const Constraints& rules = problem_.constraints;
    const std::size_t gid = index_->part_group[part];
    if (item.cohesion_member && (!owned || index_->group_cohesion[gid].front() == part) &&
        group_dispersed(gid, part, &shape) && sink(Violation{Breach::dispersion, part, part}))
        return true;
    if (item.edge && !edge_met(item, shape, pose) && sink(Violation{Breach::edge_mount, part, part})) return true;
    if (pose.face != item.via_face && !item.via_sites.empty() && !index_->footprint_mirrors[item.footprint].has_value() &&
        sink(Violation{Breach::locked, part, part}))
        return true;
    if (!shape.via_sites.empty()) {
        const std::vector<Point>& sites = shape.via_sites;
        const Box& field = shape.via_field;
        if (has_obstacles_ && !gap_at_least(field, obstacles_bound_, problem_.rules.via_pad)) {
            for (const auto& obstacle : problem_.obstacles)
                if (obstacle.disc && !gap_at_least(field, obstacle.box, problem_.rules.via_pad))
                    for (const Point& at : sites) {
                        if (!gap_at_least(Box{at.x, at.y, at.x, at.y}, *obstacle.disc, problem_.rules.via_pad) &&
                            sink(Violation{Breach::via_field, part, part}))
                            return true;
                    }
        }
        if (via_closes_exit(sites, shape) && sink(Violation{Breach::via_field, part, part})) return true;
        neighbours_into(grown(field, rules_reach()), part, scratch_peers_, index_->base_reach + problem_.rules.exit_drill, sorted);
        for (const std::size_t peer : scratch_peers_)
            if (via_blocked(shape, shapes_[peer]) && sink(Violation{Breach::via_field, part, peer})) return true;
    }
    if (!owned)
        for (const std::size_t owner : index_->via_owners)
            if (owner != part && !absent_[owner] && via_blocked(shapes_[owner], shape) &&
                sink(Violation{Breach::via_field, part, owner}))
                return true;
    if (shape.plug) {
        const bool leaves = item.edge && item.edge->mouth_on(pose.face) == item.plug->mouth_on(pose.face);
        if (!leaves && !inside(*shape.plug, board_.outline()) && sink(Violation{Breach::plug_path, part, part})) return true;
        if (board_.module_body && pose.face == Face::top && overlaps(grown(*shape.plug, guard), *board_.module_body) &&
            sink(Violation{Breach::plug_path, part, part}))
            return true;
        neighbours_into(*shape.plug, part, scratch_peers_, guard, sorted);
        for (const std::size_t peer : scratch_peers_)
            if (plug_blocked(part, *shape.plug, pose.face, peer, shapes_[peer], placement_[peer].face, guard) &&
                sink(Violation{Breach::plug_path, part, peer}))
                return true;
    }
    if (!owned)
        for (const std::size_t owner : index_->plug_owners)
            if (owner != part && !absent_[owner] &&
                plug_blocked(owner, *shapes_[owner].plug, placement_[owner].face, part, shape, pose.face, guard) &&
                sink(Violation{Breach::plug_path, part, owner}))
                return true;
    if (item.connector)
        for (const std::size_t peer : index_->connectors) {
            if (peer == part || absent_[peer] || (owned && peer < part)) continue;
            if (!connectors_met(part, shape, pose, peer, shapes_[peer], guard) &&
                sink(Violation{Breach::connector_gap, part, peer}))
                return true;
        }
    for (const std::size_t index : index_->pad_rules[part]) {
        const PadGap& rule = rules.pad_gaps[index];
        if (owned && rule.anchor != part) continue;
        const std::size_t peer = rule.anchor == part ? rule.member : rule.anchor;
        if (peer != part && absent_[peer]) continue;
        const Shape& anchor = rule.anchor == part ? shape : shapes_[rule.anchor];
        const Shape& member = rule.member == part ? shape : shapes_[rule.member];
        if (!pad_gap_met(rule, pad_gap_limit(index), anchor, member, guard_for(peer)) && sink(Violation{Breach::contract, part, peer}))
            return true;
    }
    for (const std::size_t index : index_->nearest_rules[part]) {
        const NearestGap& rule = rules.nearest_gaps[index];
        if (owned && rule.anchor != part) continue;
        if (rule.anchor != part && absent_[rule.anchor]) continue;
        if (!nearest_met(rule, part, &shape, &pose, guard) && sink(Violation{Breach::contract, part, rule.anchor}))
            return true;
    }
    for (const std::size_t index : index_->tap_rules[part]) {
        const Tap& rule = rules.taps[index];
        if (moved) {
            if (!taps_met_before_[index] || tap_met(rule, part, &shape, &pose)) continue;
            if (sink(Violation{Breach::stub, part, rule.part})) return true;
            continue;
        }
        if (rule.part != part && (owned || absent_[rule.part] || !tap_met(rule, placement_.size(), nullptr, nullptr)))
            continue;
        if (!tap_met(rule, part, &shape, &pose) && sink(Violation{Breach::stub, part, rule.part})) return true;
    }
    const Nm under_margin = 2 * to_nm(rules::constants::judging_resolution.value) + guard;
    for (const std::size_t index : index_->face_rules[part]) {
        const FacePair& rule = rules.face_pairs[index];
        const bool first = rule.first == part;
        const std::size_t peer = first ? rule.second : rule.first;
        if (peer == part || absent_[peer] || (owned && !first)) continue;
        const Pose& owner_pose = first ? pose : placement_[peer];
        const Pose& member_pose = first ? placement_[peer] : pose;
        bool faced = owner_pose.face == member_pose.face;
        if (!faced && rule.or_under) {
            const bool body = rules::under_region(problem_.parts[rule.first].module) == rules::UnderRegion::module_body &&
                              board_.module_body.has_value();
            const Box region = body ? *board_.module_body : (first ? shape.gate : shapes_[peer].gate);
            const Box cap = first ? shapes_[peer].gate : shape.gate;
            faced = std::min(cap.x1, region.x1) - std::max(cap.x0, region.x0) > under_margin &&
                    std::min(cap.y1, region.y1) - std::max(cap.y0, region.y0) > under_margin;
        }
        if (!faced && sink(Violation{Breach::contract, part, peer}))
            return true;
    }
    for (const std::size_t index : index_->order_rules[part]) {
        const NetOrder& rule = rules.net_orders[index];
        if (owned && rule.lead != part) continue;
        if ((rule.anchor != part && absent_[rule.anchor]) || (rule.lead != part && absent_[rule.lead])) continue;
        if (!net_order_met(problem_, rule, placement_, part, &pose, &absent_) &&
            sink(Violation{Breach::contract, part, rule.lead == part ? rule.anchor : rule.lead}))
            return true;
    }
    for (const std::size_t index : index_->group_rules[gid]) {
        const GroupGapIds& ids = index_->group_gap_ids[index];
        if (owned && (ids.first != gid || index_->group_members[ids.first].front() != part)) continue;
        const auto waiting = [&](std::size_t group_id) {
            const auto& listed = index_->group_members[group_id];
            return std::all_of(listed.begin(), listed.end(),
                               [&](std::size_t member) { return member != part && absent_[member]; });
        };
        if (waiting(ids.first) || (ids.has_second && waiting(ids.second))) continue;
        if (!group_gap_met(index, part, &shape, &pose, guard > 0 ? problem_.rules.group_guard : 0) &&
            sink(Violation{Breach::group_bound, part, part}))
            return true;
    }
    if (!index_->iso_bridges.empty()) {
        for (const auto& br : index_->iso_bridges) {
            if ((absent_[br.a] && br.a != part) || (absent_[br.b] && br.b != part)) continue;
            const Box& ba = (part == br.a) ? shape.body : shapes_[br.a].body;
            const Box& bb = (part == br.b) ? shape.body : shapes_[br.b].body;
            const std::optional<Box> corr = iso_bridge_corridor(ba, bb);
            if (!corr) continue;
            if (part != br.a && part != br.b) {
                if (!owned && br.allowed.count(part) == 0 && !item.fixed && !item.isolated &&
                    (!shape.courts.empty() || !shape.discs.empty()) &&
                    overlaps(shape.court_bound, *corr) && sink(Violation{Breach::overlap, part, br.a}))
                    return true;
            } else if (!owned || part == br.a) {
                for (std::size_t other = 0; other < placement_.size(); ++other) {
                    if (absent_[other] || br.allowed.count(other) != 0) continue;
                    const Part& peer = problem_.parts[other];
                    if (peer.fixed || peer.isolated) continue;
                    if ((!shapes_[other].courts.empty() || !shapes_[other].discs.empty()) &&
                        overlaps(shapes_[other].court_bound, *corr) &&
                        sink(Violation{Breach::overlap, part, other}))
                        return true;
                }
            }
        }
    }
    return false;
}

std::optional<Violation> Kernel::first_breach(std::size_t part, const Shape& shape, const Pose& pose, Nm guard,
                                              const std::vector<char>* moved) const {
    std::optional<Violation> found;
    const auto take = [&](const Violation& violation) {
        found = violation;
        return true;
    };
    if (!geometry_breaches(part, shape, pose, guard, false, take))
        rule_breaches(part, shape, pose, guard, moved, false, take);
    return found;
}

bool Kernel::group_dispersed(std::size_t group_id, std::size_t moved, const Shape* shape) const {
    const auto& members = index_->group_cohesion[group_id];
    if (members.size() <= problem_.rules.dispersion_floor) return false;
    const auto gate_of = [&](std::size_t part) { return shape && part == moved ? shape->gate : shapes_[part].gate; };
    std::optional<Box> hull;
    double total = 0;
    for (const std::size_t part : members) {
        if (absent_[part] && !(shape && part == moved)) continue;
        hull = hull ? united(*hull, gate_of(part)) : gate_of(part);
        total += area_of(gate_of(part));
    }
    return hull && area_of(*hull) > problem_.rules.dispersion_limit * total;
}

std::vector<Violation> Kernel::violations() const {
    std::vector<Violation> found;
    const auto keep = [&](const Violation& violation) {
        found.push_back(violation);
        return false;
    };
    for (std::size_t part = 0; part < placement_.size(); ++part)
        if (!absent_[part]) geometry_breaches(part, shapes_[part], placement_[part], 0, true, keep);
    for (std::size_t part = 0; part < placement_.size(); ++part)
        if (!absent_[part]) rule_breaches(part, shapes_[part], placement_[part], 0, nullptr, true, keep);
    return found;
}

std::vector<Violation> Kernel::breaches(std::size_t part) const {
    std::vector<Violation> found;
    if (absent_.at(part)) return found;
    const auto keep = [&](const Violation& violation) {
        found.push_back(violation);
        return false;
    };
    geometry_breaches(part, shapes_[part], placement_[part], 0, false, keep);
    rule_breaches(part, shapes_[part], placement_[part], 0, nullptr, false, keep);
    return found;
}

std::optional<Violation> Kernel::rejection(std::size_t part, const Pose& pose) const {
    const Part& item = problem_.parts.at(part);
    if (item.fixed || !field_state_->fields[part].empty()) return Violation{Breach::locked, part, part};
    if (pose.face != placement_[part].face && !problem_.footprints[item.footprint].flippable)
        return Violation{Breach::locked, part, part};
    fill_shape(part, pose, scratch_shape_);
    return first_breach(part, scratch_shape_, pose, problem_.rules.compare_guard, nullptr);
}

bool Kernel::move(std::size_t part, const Pose& pose) {
    const Part& item = problem_.parts.at(part);
    if (absent_[part] || !field_state_->fields[part].empty()) return attempt({{part, pose}}, nullptr, true);
    if (item.fixed) return false;
    if (pose.face != placement_[part].face && !problem_.footprints[item.footprint].flippable) return false;
    const ProtoShape& proto = proto_of(part, pose.face, pose.turn);
    if (fast_self_reject(part, proto, pose) || fast_rule_reject(part, proto, pose, nullptr) ||
        same_face_courts_clash(part, proto, pose))
        return false;
    fill_shape(part, pose, scratch_shape_);
    const Nm guard = problem_.rules.compare_guard;
    const auto reject = [](const Violation&) { return true; };
    if (geometry_breaches(part, scratch_shape_, pose, guard, false, reject, false)) return false;
    note_taps_part(part);
    scratch_moved_[part] = 1;
    const bool broken = rule_breaches(part, scratch_shape_, pose, guard, &scratch_moved_, false, reject, false);
    scratch_moved_[part] = 0;
    if (broken) return false;
    remove(part);
    placement_[part] = pose;
    std::swap(shapes_[part], scratch_shape_);
    insert(part);
    ++epoch_;
    mark_nets_dirty_part(part);
    if (checking_) verify();
    return true;
}

Wirelength Kernel::measured_wirelength() const {
    Wirelength total;
    for (std::size_t net = 0; net < problem_.nets.size(); ++net) {
        const Nm length = net_length(net, placement_.size(), nullptr);
        switch (problem_.nets[net].category) {
        case Category::plane: total.plane += length; break;
        case Category::power: total.power += length; break;
        case Category::signal: total.signal += length; break;
        }
    }
    return total;
}

void Kernel::verify() const {
    flush_nets();
    const Wirelength measured = measured_wirelength();
    if (measured.power + measured.signal != routed_)
        throw LayoutError("layout: incremental airwire differs from a full recompute");
    std::unordered_map<Key, std::vector<std::size_t>> cells;
    std::unordered_map<Key, std::pair<Nm, Nm>> coords;
    for (std::size_t part = 0; part < placement_.size(); ++part) {
        Shape shape;
        fill_shape_exact(part, placement_[part], shape);
        if (!same_shape(shape, shapes_[part])) throw LayoutError("layout: stored shape of " + problem_.parts[part].reference + " differs from a full recompute");
        if (!absent_[part])
            for (Nm column = cell_of(shape.bound.x0); column <= cell_of(shape.bound.x1); ++column)
                for (Nm row = cell_of(shape.bound.y0); row <= cell_of(shape.bound.y1); ++row) {
                    const Key key = key_of(column, row);
                    cells[key].push_back(part);
                    coords[key] = {column, row};
                }
    }
    const auto occupied = static_cast<std::size_t>(std::count_if(cells_.begin(), cells_.end(), [](const auto& cell) {
        return !cell.second.empty();
    })) + static_cast<std::size_t>(std::count_if(flat_cells_.begin(), flat_cells_.end(), [](const auto& cell) {
        return !cell.empty();
    }));
    if (cells.size() != occupied) throw LayoutError("layout: spatial hash differs from a full recompute");
    for (std::size_t index = 0; index < tap_epochs_.size(); ++index)
        if (tap_epochs_[index] == epoch_ &&
            taps_met_before_[index] != static_cast<char>(tap_met(problem_.constraints.taps[index], placement_.size(), nullptr, nullptr)))
            throw LayoutError("layout: a remembered test point stub differs from a full recompute");
    for (auto& [key, members] : cells) {
        const auto [column, row] = coords.at(key);
        const std::vector<std::size_t>* bucket = find_bucket(column, row);
        if (!bucket) throw LayoutError("layout: spatial hash cell differs from a full recompute");
        auto stored = *bucket;
        std::sort(stored.begin(), stored.end());
        std::sort(members.begin(), members.end());
        if (stored != members) throw LayoutError("layout: spatial hash cell differs from a full recompute");
    }
}

}
