#include "layout_kernel_internal.hpp"

namespace schgen::layout {
namespace {

constexpr NamedConstant layout_iso_bridge_small_pins{"layout_iso_bridge_small_pins", 2, "pins", "policy",
    "maximum pad count for passive components permitted inside an isolation bridge corridor when electrically tied to bridge nets"};
constexpr NamedConstant layout_iso_bridge_passes{"layout_iso_bridge_passes", 3, "passes", "policy",
    "propagation passes identifying passive bridge components chained between two isolated parts"};
[[maybe_unused]] constexpr std::array layout_kernel_index_registry{
    layout_iso_bridge_small_pins, layout_iso_bridge_passes};

Nm compute_base_reach(const Problem& problem, const Placement& placement) {
    Nm max_clearance = std::max(Nm{0}, problem.rules.copper_clearance);
    for (const auto& net : problem.nets) max_clearance = std::max(max_clearance, net.clearance);
    Nm base = max_clearance;
    for (const auto& part : problem.parts) base = std::max(base, part.spacing);
    if (problem.rules.exit_reach > 0)
        base = std::max(base, problem.rules.exit_reach +
                                  std::max(problem.rules.exit_width, problem.rules.exit_via) + max_clearance);
    for (std::size_t part = 0; part < problem.parts.size(); ++part) {
        const Part& item = problem.parts[part];
        if (detail::is_mounting_hole(item) || item.module) continue;
        const Footprint& footprint = problem.footprints[item.footprint];
        for (const Face face : {Face::top, Face::bottom}) {
            if (face != placement[part].face && !footprint.flippable) continue;
            const Variant& variant = footprint.on(face);
            if (std::any_of(variant.pads.begin(), variant.pads.end(),
                            [](const PadShape& pad) { return pad.through && pad.drill > 0; }))
                base = std::max(base, static_cast<Nm>(constants::tht_solder_clearance.value));
        }
    }
    return base;
}

void build_spacing_limits(const Problem& problem, std::size_t part_count, KernelDetail::StaticIndex& table) {
    for (const SpacingLimit& limit : problem.constraints.spacing_limits) {
        if (limit.first >= part_count || limit.second >= part_count || limit.first == limit.second || limit.limit < 0)
            throw LayoutError("layout: a spacing limit names an unknown pair or a negative gap: " + limit.source);
        const KernelDetail::Key key = detail::key_of(
            static_cast<Nm>(std::min(limit.first, limit.second)),
            static_cast<Nm>(std::max(limit.first, limit.second)));
        const auto found = table.spacing_limits.find(key);
        if (found == table.spacing_limits.end() || limit.limit < found->second) table.spacing_limits[key] = limit.limit;
    }
}

void validate_and_register_plug(const Part& item, std::size_t part, std::vector<std::size_t>& plug_owners) {
    if (!item.plug) return;
    if (item.plug->depth <= 0 || item.plug->width < 0 || item.plug->clear_height < 0)
        throw LayoutError("layout: " + item.reference +
                          " states a plug path without a depth, or with a negative width or height");
    for (const Point mouth : {item.plug->mouth, item.plug->rear_mouth})
        if ((mouth.x == 0) == (mouth.y == 0) || mouth.x * mouth.x + mouth.y * mouth.y != 1)
            throw LayoutError("layout: " + item.reference + " states a plug path that does not enter along one axis");
    plug_owners.push_back(part);
}

void build_part_groups_and_nets(const Problem& problem, std::size_t part_count, KernelDetail::StaticIndex& table,
                                std::map<std::string, std::size_t>& group_ids) {
    table.part_routed_nets.resize(part_count);
    table.part_group.resize(part_count, 0);
    for (std::size_t part = 0; part < part_count; ++part) {
        const Part& item = problem.parts[part];
        const auto placed_group = group_ids.emplace(item.group, table.group_members.size());
        if (placed_group.second) {
            table.group_members.emplace_back();
            table.group_cohesion.emplace_back();
            table.group_rules.emplace_back();
        }
        const std::size_t gid = placed_group.first->second;
        table.part_group[part] = gid;
        if (item.cohesion_member) table.group_cohesion[gid].push_back(part);
        table.group_members[gid].push_back(part);
        if (item.connector) table.connectors.push_back(part);
        if (item.fanout_subject) table.fanout_subjects.push_back(part);
        if (!item.via_sites.empty()) table.via_owners.push_back(part);
        std::vector<std::size_t>& nets = table.part_routed_nets[part];
        for (const int net : item.pad_nets)
            if (net != no_net && problem.nets[static_cast<std::size_t>(net)].category != Category::plane)
                nets.push_back(static_cast<std::size_t>(net));
        validate_and_register_plug(item, part, table.plug_owners);
    }
    for (std::size_t net = 0; net < problem.nets.size(); ++net) {
        if (problem.nets[net].category == Category::plane) continue;
        for (const Pin& pin : problem.nets[net].pins) table.part_routed_nets[pin.part].push_back(net);
    }
    for (std::vector<std::size_t>& nets : table.part_routed_nets) {
        std::sort(nets.begin(), nets.end());
        nets.erase(std::unique(nets.begin(), nets.end()), nets.end());
    }
}

void build_tap_and_nearest_indices(const Problem& problem, KernelDetail::StaticIndex& table) {
    const Constraints& rules = problem.constraints;
    for (std::size_t rule = 0; rule < rules.taps.size(); ++rule) {
        const Tap& tap = rules.taps[rule];
        if (tap.net == no_net || tap.pad >= problem.parts[tap.part].pad_nets.size())
            throw LayoutError("layout: " + problem.parts[tap.part].reference +
                              " states a test point rule on a pad with no net");
        table.tap_rules[tap.part].push_back(rule);
        for (const Pin& pin : problem.nets[static_cast<std::size_t>(tap.net)].pins)
            if (pin.part != tap.part && problem.parts[pin.part].part_class != PartClass::test_point &&
                std::find(table.tap_rules[pin.part].begin(), table.tap_rules[pin.part].end(), rule) ==
                    table.tap_rules[pin.part].end())
                table.tap_rules[pin.part].push_back(rule);
    }
    for (std::size_t rule = 0; rule < rules.nearest_gaps.size(); ++rule) {
        std::vector<std::size_t> touched = rules.nearest_gaps[rule].members;
        touched.push_back(rules.nearest_gaps[rule].anchor);
        std::sort(touched.begin(), touched.end());
        touched.erase(std::unique(touched.begin(), touched.end()), touched.end());
        for (const std::size_t part : touched) table.nearest_rules[part].push_back(rule);
    }
}

void build_rule_indices(const Problem& problem, std::size_t part_count,
                        const std::map<std::string, std::size_t>& group_ids, KernelDetail::StaticIndex& table) {
    const Constraints& rules = problem.constraints;
    table.pad_rules.resize(part_count);
    table.nearest_rules.resize(part_count);
    table.face_rules.resize(part_count);
    table.order_rules.resize(part_count);
    table.tap_rules.resize(part_count);
    for (std::size_t rule = 0; rule < rules.pad_gaps.size(); ++rule) {
        table.pad_rules[rules.pad_gaps[rule].anchor].push_back(rule);
        if (rules.pad_gaps[rule].member != rules.pad_gaps[rule].anchor)
            table.pad_rules[rules.pad_gaps[rule].member].push_back(rule);
    }
    build_tap_and_nearest_indices(problem, table);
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
}

bool build_diff_peers(const Problem& problem, std::size_t part_count, KernelDetail::StaticIndex& table) {
    table.has_diff_peer.assign(part_count, 0);
    table.diff_peers.resize(part_count);
    bool any_diff_peer = false;
    for (const auto& [net_p, net_n] : diff_pair_nets(problem)) {
        std::vector<std::size_t> members;
        for (const Pin& pin : problem.nets[net_p].pins) {
            const std::size_t part = pin.part;
            if (problem.parts[part].fanout_pins <= 2) continue;
            if (std::find(members.begin(), members.end(), part) != members.end()) continue;
            const auto& pnets = problem.parts[part].pad_nets;
            if (std::find(pnets.begin(), pnets.end(), static_cast<int>(net_n)) != pnets.end()) members.push_back(part);
        }
        for (std::size_t i = 0; i < members.size(); ++i) {
            for (std::size_t j = i + 1; j < members.size(); ++j) {
                const std::size_t a = members[i], b = members[j];
                if (problem.parts[a].fixed && problem.parts[b].fixed) continue;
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
    return any_diff_peer;
}

Nm compute_part_reaches(const Problem& problem, std::size_t part_count, Nm base, bool any_diff_peer,
                        KernelDetail::StaticIndex& table) {
    const auto any_part = [&](auto&& test) { return std::any_of(problem.parts.begin(), problem.parts.end(), test); };
    const bool any_source = any_part([](const Part& part) { return part.field_source; });
    const bool any_sensitive = any_part([](const Part& part) { return part.field_sensitive; });
    const bool any_emi_connector = any_part([](const Part& part) { return detail::emi_sensitive_connector(part); });
    table.base_reach = base;
    table.part_reach.assign(part_count, base);
    Nm max_reach = base;
    if (any_source) max_reach = std::max(max_reach, static_cast<Nm>(constants::inductor_emi_fringe.value));
    if (any_diff_peer) max_reach = std::max(max_reach, static_cast<Nm>(constants::diff_opposite_face_gap.value));
    for (std::size_t part = 0; part < part_count; ++part) {
        const Part& item = problem.parts[part];
        Nm reach = base;
        if ((item.field_source && any_sensitive) || (item.field_sensitive && any_source))
            reach = std::max(reach, static_cast<Nm>(constants::inductor_emi_fringe.value));
        if ((item.field_source && any_emi_connector) || (detail::emi_sensitive_connector(item) && any_source))
            reach = std::max(reach, static_cast<Nm>(constants::inductor_connector_emi_fringe.value));
        if (table.has_diff_peer[part]) reach = std::max(reach, static_cast<Nm>(constants::diff_opposite_face_gap.value));
        if (detail::is_mounting_hole(item)) {
            reach = std::max(reach, static_cast<Nm>(constants::mounting_hole_standoff.value));
            table.mounting_holes.push_back(part);
        }
        table.part_reach[part] = reach;
        max_reach = std::max(max_reach, reach);
    }
    return max_reach;
}

std::unordered_set<std::size_t> collect_bridge_nets(const Problem& problem,
                                                    const std::vector<std::vector<std::size_t>>& part_routed_nets,
                                                    const std::vector<std::vector<std::size_t>>& net_parts,
                                                    std::size_t a, std::size_t b) {
    const auto small_pins = static_cast<std::size_t>(layout_iso_bridge_small_pins.value);
    std::unordered_set<std::size_t> bridge_nets;
    for (const std::size_t net : part_routed_nets[a]) {
        if (problem.nets[net].category == Category::signal &&
            std::binary_search(part_routed_nets[b].begin(), part_routed_nets[b].end(), net))
            bridge_nets.insert(net);
    }
    if (bridge_nets.empty()) return bridge_nets;
    for (const std::size_t owner : {a, b}) {
        for (const std::size_t net : part_routed_nets[owner]) {
            if (problem.nets[net].category != Category::signal) continue;
            bool has_passive = false;
            bool only_small_passives = true;
            for (const std::size_t conn : net_parts[net]) {
                if (conn == a || conn == b) continue;
                const Part& cp = problem.parts[conn];
                if (cp.isolated || cp.pad_nets.empty() || cp.pad_nets.size() > small_pins) {
                    only_small_passives = false;
                    break;
                }
                has_passive = true;
            }
            if (has_passive && only_small_passives) bridge_nets.insert(net);
        }
    }
    return bridge_nets;
}

std::vector<char> expand_iso_bridge_allowed(const Problem& problem, std::size_t a, std::size_t b,
                                            std::unordered_set<std::size_t>& bridge_nets) {
    const auto small_pins = static_cast<std::size_t>(layout_iso_bridge_small_pins.value);
    const int passes = static_cast<int>(layout_iso_bridge_passes.value);
    std::vector<char> allowed(problem.parts.size(), 0);
    allowed[a] = 1;
    allowed[b] = 1;
    for (int pass = 0; pass < passes; ++pass) {
        for (std::size_t p = 0; p < problem.parts.size(); ++p) {
            const Part& candidate = problem.parts[p];
            if (candidate.isolated || candidate.pad_nets.empty() || candidate.pad_nets.size() > small_pins) continue;
            bool touches_bridge = false;
            bool valid_categories = true;
            for (const int net_id : candidate.pad_nets) {
                if (net_id == no_net) continue;
                const std::size_t unet = static_cast<std::size_t>(net_id);
                if (bridge_nets.count(unet) != 0) touches_bridge = true;
                const Category cat = problem.nets[unet].category;
                if (cat != Category::signal && cat != Category::plane) {
                    valid_categories = false;
                    break;
                }
            }
            if (!touches_bridge || !valid_categories) continue;
            allowed[p] = 1;
            for (const int net_id : candidate.pad_nets) {
                if (net_id == no_net) continue;
                const std::size_t unet = static_cast<std::size_t>(net_id);
                if (problem.nets[unet].category == Category::signal) bridge_nets.insert(unet);
            }
        }
    }
    return allowed;
}

Nm compute_max_court_overhang(const Problem& problem) {
    Nm overhang = 0;
    for (const Footprint& footprint : problem.footprints) {
        for (const Variant* variant : {&footprint.top, &footprint.bottom}) {
            if (variant->court_boxes.empty() && variant->court_discs.empty()) continue;
            const Box bound = variant->pad_hull ? united(variant->gate_box, *variant->pad_hull) : variant->gate_box;
            Box court_bound{};
            bool has_court = false;
            for (const Box& box : variant->court_boxes) {
                court_bound = has_court ? united(court_bound, box) : box;
                has_court = true;
            }
            for (const Disc& disc : variant->court_discs) {
                const Box dbox = detail::seat_box(disc);
                court_bound = has_court ? united(court_bound, dbox) : dbox;
                has_court = true;
            }
            overhang = std::max({overhang, bound.x0 - court_bound.x0, court_bound.x1 - bound.x1,
                                 bound.y0 - court_bound.y0, court_bound.y1 - bound.y1});
        }
    }
    return overhang;
}

void build_reserve_guests(const Problem& problem, std::size_t part_count, KernelDetail::StaticIndex& table) {
    table.reserve_guest.assign(problem.reserves.size() * part_count, 0);
    for (std::size_t reserve = 0; reserve < problem.reserves.size(); ++reserve) {
        const Reserve& spec = problem.reserves[reserve];
        const std::size_t row = reserve * part_count;
        for (const std::size_t guest : spec.guests)
            if (guest < part_count) table.reserve_guest[row + guest] = 1;
        for (std::size_t part = 0; part < part_count; ++part)
            if (!table.reserve_guest[row + part] &&
                detail::part_taps_member(problem, table.tap_rules[part], part, spec))
                table.reserve_guest[row + part] = 1;
    }
}

void build_iso_bridges(const Problem& problem, KernelDetail::StaticIndex& table) {
    std::vector<std::size_t> iso_parts;
    for (std::size_t part = 0; part < problem.parts.size(); ++part)
        if (problem.parts[part].isolated) iso_parts.push_back(part);
    if (iso_parts.empty()) return;
    std::vector<std::vector<std::size_t>> net_parts(problem.nets.size());
    for (std::size_t part = 0; part < problem.parts.size(); ++part)
        for (const int net_id : problem.parts[part].pad_nets)
            if (net_id != no_net) net_parts[static_cast<std::size_t>(net_id)].push_back(part);
    for (std::size_t net = 0; net < problem.nets.size(); ++net)
        for (const Pin& pin : problem.nets[net].pins) net_parts[net].push_back(pin.part);
    for (auto& parts_on_net : net_parts) {
        std::sort(parts_on_net.begin(), parts_on_net.end());
        parts_on_net.erase(std::unique(parts_on_net.begin(), parts_on_net.end()), parts_on_net.end());
    }
    for (std::size_t i = 0; i < iso_parts.size(); ++i) {
        for (std::size_t j = i + 1; j < iso_parts.size(); ++j) {
            const std::size_t a = iso_parts[i], b = iso_parts[j];
            std::unordered_set<std::size_t> bridge_nets =
                collect_bridge_nets(problem, table.part_routed_nets, net_parts, a, b);
            if (bridge_nets.empty()) continue;
            table.iso_bridges.push_back({a, b, expand_iso_bridge_allowed(problem, a, b, bridge_nets)});
        }
    }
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
    const Nm base = compute_base_reach(problem_, placement_);
    for (const Footprint& footprint : problem_.footprints) {
        table.exit_pads.push_back({exit_pads_of(footprint.top), exit_pads_of(footprint.bottom)});
        table.footprint_mirrors.push_back(mirrors_across_x(footprint));
    }
    build_spacing_limits(problem_, placement_.size(), table);
    auto initial_fields = std::make_shared<FieldState>();
    initial_fields->fields.resize(placement_.size());
    initial_fields->freed.resize(placement_.size());
    absent_.assign(placement_.size(), 0);
    for (std::size_t reserve = 0; reserve < problem_.reserves.size(); ++reserve) {
        reserve_boxes_.push_back(problem_.reserves[reserve].box);
        for (const std::size_t member : problem_.reserves[reserve].members)
            initial_fields->fields.at(member).push_back(reserve);
    }
    field_state_ = std::move(initial_fields);
    proto_cache_ = std::make_shared<ProtoCache>(placement_.size() * 2 * static_cast<std::size_t>(turn_count));
    seen_obstacle_.assign(problem_.obstacles.size(), 0);
    obstacle_epoch_ = 0;
    seen_neighbour_.assign(placement_.size(), 0);
    scratch_moved_.assign(placement_.size(), 0);
    taps_met_before_.assign(problem_.constraints.taps.size(), 0);
    tap_epochs_.assign(problem_.constraints.taps.size(), 0);
    std::map<std::string, std::size_t> group_ids;
    build_part_groups_and_nets(problem_, placement_.size(), table, group_ids);
    build_rule_indices(problem_, placement_.size(), group_ids, table);
    build_reserve_guests(problem_, placement_.size(), table);
    table.has_spacing = std::any_of(problem_.parts.begin(), problem_.parts.end(),
                                    [](const Part& part) { return part.spacing > 0; });
    table.max_court_overhang = compute_max_court_overhang(problem_);
    KernelDetail::build_obstacle_grid(problem_, table);
    const bool any_diff_peer = build_diff_peers(problem_, placement_.size(), table);
    reach_ = compute_part_reaches(problem_, placement_.size(), base, any_diff_peer, table);
    build_iso_bridges(problem_, table);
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
      proto_cache_(other.proto_cache_),
      shapes_(other.shapes_),
      cells_(other.cells_),
      flat_cells_(other.flat_cells_),
      flat_col0_(other.flat_col0_),
      flat_row0_(other.flat_row0_),
      flat_cols_(other.flat_cols_),
      flat_rows_(other.flat_rows_),
      seen_obstacle_(other.seen_obstacle_.size(), 0),
      obstacle_epoch_(0),
      net_lengths_(other.net_lengths_),
      net_dirty_(other.net_dirty_),
      dirty_net_list_(other.dirty_net_list_),
      routed_(other.routed_),
      pulled_(other.pulled_),
      reach_(other.reach_),
      tap_epochs_(other.tap_epochs_),
      where_(other.where_.size()),
      where_range_(other.where_range_),
      spares_(other.spares_.size()),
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

}
