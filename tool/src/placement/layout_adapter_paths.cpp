#include "layout_adapter_internal.hpp"

namespace schgen::layout {
namespace adapter_detail {

namespace {

std::size_t slot_of_name(const Problem& problem, std::size_t part, const std::string& name) {
    const auto& names = problem.footprints[problem.parts[part].footprint].top.names;
    const auto found = std::find(names.begin(), names.end(), name);
    if (found == names.end())
        throw LayoutError("layout: " + problem.parts[part].reference + " has no pad named " + name);
    return static_cast<std::size_t>(found - names.begin());
}

std::vector<std::size_t> names_on_net(const Problem& problem, std::size_t part, int net) {
    const Footprint& footprint = problem.footprints[problem.parts[part].footprint];
    std::vector<std::size_t> names;
    for (std::size_t pad = 0; pad < footprint.top.pads.size(); ++pad) {
        if (problem.parts[part].pad_nets[pad] != net) continue;
        const std::size_t slot = slot_of_name(problem, part, footprint.top.pads[pad].name);
        if (std::find(names.begin(), names.end(), slot) == names.end()) names.push_back(slot);
    }
    return names;
}

void resolve_service_claim(const Problem& problem, const Placement& placement,
                           const std::map<std::string, std::size_t>& index, const ServiceInput& service,
                           Intent& intent, std::vector<std::string>& unresolved) {
    const auto located = [&](const std::string& reference) {
        const auto found = index.find(reference);
        if (found == index.end()) throw LayoutError("layout: " + reference + " has layout intent but is not on the board");
        return found->second;
    };
    const std::size_t part = located(service.part);
    Claim claim{part, 0, {}, to_nm(role_reach(service.role)), service.role};
    if (!service.owner.empty()) {
        claim.owner = located(service.owner);
        claim.names = {slot_of_name(problem, claim.owner, service.pin)};
        intent.claims.push_back(std::move(claim));
        return;
    }
    const auto& pads = problem.footprints[problem.parts[part].footprint].top.pads;
    std::vector<std::size_t> named_pads;
    for (std::size_t pad = 0; pad < pads.size(); ++pad)
        if (pads[pad].name == service.via) named_pads.push_back(pad);
    if (named_pads.empty()) throw LayoutError("layout: " + service.part + " has no pad named " + service.via);
    const int net = problem.parts[part].pad_nets[named_pads.front()];
    std::vector<std::size_t> candidates;
    if (net != no_net)
        for (const auto& pin : problem.nets[static_cast<std::size_t>(net)].pins) {
            const Part& other = problem.parts[pin.part];
            const bool eligible = service.to_module
                                      ? other.module
                                      : other.group != problem.parts[part].group && other.fanout_pins > 2;
            if (pin.part != part && eligible &&
                std::find(candidates.begin(), candidates.end(), pin.part) == candidates.end())
                candidates.push_back(pin.part);
        }
    if (candidates.empty()) {
        unresolved.push_back(service.part);
        return;
    }
    if (!service.to_module && candidates.size() > 1) {
        std::string names;
        for (const std::size_t candidate : candidates) names += " " + problem.parts[candidate].reference;
        throw LayoutError("layout: " + service.part + " (" + service.sheet + ") serves a net that reaches several parts on other sheets:" +
                          names + "; name the owner");
    }
    std::optional<Claim> nearest;
    Nm best = std::numeric_limits<Nm>::max();
    for (const std::size_t candidate : candidates) {
        Claim offer{part, candidate, names_on_net(problem, candidate, net), claim.reach, service.role};
        const PadGap probe{offer.owner, part, offer.names, claim.reach, Sense::at_most, {}, true, true, claim.reach};
        const Nm gap = pad_gap_length(problem, probe, placement);
        if (gap < best) {
            best = gap;
            nearest = std::move(offer);
        }
    }
    intent.claims.push_back(std::move(*nearest));
}

}

Intent resolved_intent(const Problem& problem, const Placement& placement, const AuthoredIntent& authored,
                       std::vector<std::string>& unresolved) {
    std::map<std::string, std::size_t> index;
    for (std::size_t part = 0; part < problem.parts.size(); ++part) index.emplace(problem.parts[part].reference, part);
    Intent intent;
    for (const auto& service : authored.services)
        resolve_service_claim(problem, placement, index, service, intent, unresolved);
    for (const auto& reference : authored.released) {
        const auto found = index.find(reference);
        if (found == index.end()) throw LayoutError("layout: " + reference + " has layout intent but is not on the board");
        intent.released.push_back(found->second);
    }
    return intent;
}

}

namespace {

std::size_t heavy_slot_named(const Problem& problem, std::size_t part, const std::string& name) {
    const Variant& variant = problem.footprints[problem.parts[part].footprint].top;
    const auto found = std::find(variant.names.begin(), variant.names.end(), name);
    if (found == variant.names.end())
        throw LayoutError("layout: " + problem.parts[part].reference + " has no pad " + name + " for its stated current or sense pin");
    return static_cast<std::size_t>(found - variant.names.begin());
}

std::size_t heavy_slot_of(const Problem& problem, std::size_t part, std::size_t pad) {
    return heavy_slot_named(problem, part, problem.footprints[problem.parts[part].footprint].top.pads[pad].name);
}

void add_slot(std::vector<std::size_t>& slots, std::size_t slot) {
    if (std::find(slots.begin(), slots.end(), slot) == slots.end()) slots.push_back(slot);
}

bool heavy_unmovable(const Problem& problem, std::size_t part) {
    const Part& item = problem.parts[part];
    return item.fixed || item.connector || item.module;
}

struct HeavyEdge {
    std::size_t first = 0, second = 0;
    int net = no_net;
};

struct HeavyGraph {
    std::vector<std::map<int, std::vector<std::size_t>>> heavy;
    std::vector<std::map<int, double>> carried;
    std::vector<HeavyEdge> edges;
    std::vector<std::vector<std::size_t>> next;
};

HeavyGraph build_heavy_graph(const Problem& problem, const PathCurrents& currents, const std::vector<char>& bound) {
    const std::size_t count = problem.parts.size();
    HeavyGraph graph;
    graph.heavy.resize(count);
    graph.carried.resize(count);
    graph.next.resize(count);
    for (std::size_t part = 0; part < count; ++part) {
        if (problem.parts[part].part_class == PartClass::test_point || bound[part]) continue;
        const Variant& variant = problem.footprints[problem.parts[part].footprint].top;
        for (std::size_t pad = 0; pad < variant.pads.size(); ++pad) {
            const int net = problem.parts[part].pad_nets[pad];
            if (net == no_net || problem.nets[static_cast<std::size_t>(net)].category == Category::plane) continue;
            const auto stated = currents.pin_amps.find(problem.parts[part].reference + "." + variant.pads[pad].name);
            if (stated == currents.pin_amps.end() ||
                route::width_for(std::abs(stated->second), currents.copper, false) <= currents.track)
                continue;
            add_slot(graph.heavy[part][net], heavy_slot_of(problem, part, pad));
            graph.carried[part][net] += std::abs(stated->second);
        }
    }
    for (std::size_t first = 0; first < count; ++first)
        for (const auto& [net, slots] : graph.heavy[first]) {
            (void)slots;
            for (std::size_t second = first + 1; second < count; ++second) {
                if (graph.heavy[second].count(net) == 0) continue;
                if (graph.heavy[first].size() < 2 && graph.heavy[second].size() < 2) continue;
                if (heavy_unmovable(problem, first) && heavy_unmovable(problem, second)) continue;
                graph.edges.push_back({first, second, net});
                graph.next[first].push_back(second);
                graph.next[second].push_back(first);
            }
        }
    return graph;
}

std::vector<std::size_t> compute_heavy_hops(const Problem& problem, const HeavyGraph& graph,
                                            const std::vector<char>& owns_pour,
                                            const std::vector<std::size_t>& authored_child_count) {
    const std::size_t count = problem.parts.size();
    constexpr std::size_t unreached = std::numeric_limits<std::size_t>::max();
    std::vector<std::size_t> hops(count, unreached);
    std::deque<std::size_t> queue;
    const auto spread = [&] {
        while (!queue.empty()) {
            const std::size_t at = queue.front();
            queue.pop_front();
            for (const std::size_t to : graph.next[at])
                if (hops[to] == unreached) {
                    hops[to] = hops[at] + 1;
                    queue.push_back(to);
                }
        }
    };
    for (std::size_t part = 0; part < count; ++part)
        if (!graph.next[part].empty() && heavy_unmovable(problem, part)) {
            hops[part] = 0;
            queue.push_back(part);
        }
    spread();
    const auto root_key = [&](std::size_t part) {
        return std::make_tuple(static_cast<int>(owns_pour[part]), authored_child_count[part], graph.heavy[part].size(),
                               problem.parts[part].fanout_pins);
    };
    for (;;) {
        std::optional<std::size_t> root;
        for (std::size_t part = 0; part < count; ++part)
            if (!graph.next[part].empty() && hops[part] == unreached && (!root || root_key(part) > root_key(*root)))
                root = part;
        if (!root) break;
        hops[*root] = 0;
        queue.push_back(*root);
        spread();
    }
    return hops;
}

void collect_sense_and_owner_links(const Problem& problem, const Intent& intent, const PathCurrents& currents,
                                   const std::vector<char>& bound, const HeavyGraph& graph,
                                   const std::vector<char>& member, std::vector<Claim>& links) {
    const std::size_t count = problem.parts.size();
    std::map<std::string, std::size_t> by_reference;
    for (std::size_t part = 0; part < count; ++part) by_reference.emplace(problem.parts[part].reference, part);
    const auto pin_of = [&](const std::string& pin) {
        const std::size_t dot = pin.find('.');
        const auto found = dot == std::string::npos ? by_reference.end() : by_reference.find(pin.substr(0, dot));
        if (found == by_reference.end()) throw LayoutError("layout: the sense pin " + pin + " names no part of the board");
        return std::make_pair(found->second, heavy_slot_named(problem, found->second, pin.substr(dot + 1)));
    };
    std::map<std::pair<std::size_t, std::size_t>, std::pair<std::vector<std::size_t>, std::vector<std::size_t>>> sensed;
    for (const auto& [pin, tapped] : currents.sense_taps) {
        const auto [sensor, sense_slot] = pin_of(pin);
        const auto [element, element_slot] = pin_of(tapped);
        if (graph.next[element].empty() || !graph.next[sensor].empty() || sensor == element || bound[sensor] ||
            heavy_unmovable(problem, sensor) || problem.parts[sensor].part_class == PartClass::test_point)
            continue;
        auto& names = sensed[{sensor, element}];
        add_slot(names.first, element_slot);
        add_slot(names.second, sense_slot);
    }
    for (const auto& [pair, names] : sensed) {
        Claim link{pair.first, pair.second, names.first, currents.sense_reach, "Kelvin sense at the heavy-current path"};
        link.same_face = !face_neutral(problem, pair.second);
        link.part_names = names.second;
        links.push_back(std::move(link));
    }
    for (const Claim& claim : intent.claims) {
        if (!member[claim.part] || member[claim.owner] || !graph.next[claim.owner].empty() ||
            heavy_unmovable(problem, claim.owner) || sensed.count({claim.owner, claim.part}) != 0)
            continue;
        std::set<int> shared;
        const Variant& owner = problem.footprints[problem.parts[claim.owner].footprint].top;
        for (std::size_t pad = 0; pad < owner.pads.size(); ++pad)
            if (std::find(claim.names.begin(), claim.names.end(), heavy_slot_of(problem, claim.owner, pad)) !=
                claim.names.end())
                shared.insert(problem.parts[claim.owner].pad_nets[pad]);
        std::vector<std::size_t> names;
        const Variant& variant = problem.footprints[problem.parts[claim.part].footprint].top;
        for (std::size_t pad = 0; pad < variant.pads.size(); ++pad)
            if (shared.count(problem.parts[claim.part].pad_nets[pad]) != 0)
                add_slot(names, heavy_slot_of(problem, claim.part, pad));
        if (names.empty())
            throw LayoutError("layout: " + problem.parts[claim.owner].reference + " serves " +
                              problem.parts[claim.part].reference + " on the heavy-current path but shares no net with it");
        links.push_back({claim.owner, claim.part, names, claim.reach, "heavy-current path"});
    }
}

}

std::vector<Claim> heavy_paths(const Problem& problem, const Intent& intent, const PathCurrents& currents,
                               const std::vector<char>& bound) {
    const std::size_t count = problem.parts.size();
    const HeavyGraph graph = build_heavy_graph(problem, currents, bound);
    if (graph.edges.empty()) return {};
    std::vector<char> owns_pour(count, 0);
    for (const Reserve& reserve : problem.reserves)
        if (reserve.pour && reserve.pour->owner < count) owns_pour[reserve.pour->owner] = 1;
    std::vector<std::size_t> authored_child_count(count, 0);
    std::set<std::pair<std::size_t, std::size_t>> authored_edges;
    for (const Claim& claim : intent.claims)
        if (claim.owner < count && claim.part < count && claim.owner != claim.part) {
            ++authored_child_count[claim.owner];
            authored_edges.emplace(claim.owner, claim.part);
        }
    const auto authored_owns = [&](std::size_t owner, std::size_t child) {
        return authored_edges.count({owner, child}) != 0;
    };
    const std::vector<std::size_t> hops = compute_heavy_hops(problem, graph, owns_pour, authored_child_count);
    std::vector<Claim> links;
    std::vector<char> member(count, 0);
    for (const HeavyEdge& edge : graph.edges) {
        std::size_t anchor = edge.first, held = edge.second;
        if (hops[held] < hops[anchor]) std::swap(anchor, held);
        if (heavy_unmovable(problem, held)) std::swap(anchor, held);
        if (!heavy_unmovable(problem, anchor) && authored_owns(held, anchor) && !authored_owns(anchor, held))
            std::swap(anchor, held);
        if (!heavy_unmovable(problem, anchor) && owns_pour[held] && !owns_pour[anchor] && !authored_owns(anchor, held))
            std::swap(anchor, held);
        Claim link{held, anchor, graph.heavy[anchor].at(edge.net), currents.reach, "heavy-current path"};
        link.same_face = !face_neutral(problem, held) && !face_neutral(problem, anchor);
        link.part_names = graph.heavy[held].at(edge.net);
        link.track = route::width_for(std::min(graph.carried[held].at(edge.net), graph.carried[anchor].at(edge.net)),
                                      currents.copper, false);
        links.push_back(std::move(link));
        member[held] = 1;
    }
    collect_sense_and_owner_links(problem, intent, currents, bound, graph, member, links);
    return links;
}

double role_reach(const std::string& role) { return rules::role_rule(role).reach->value; }

AuthoredIntent authored_intent(const PcbPlacementInput& inputs) {
    std::map<std::string, std::int64_t> bands;
    for (const auto& [sheet, band] : inputs.floorplan.sheet_index) bands.emplace(sheet, band);
    const BoardPhysicalPackages packages = board_physical_packages(inputs.floorplan.sheets, bands);
    AuthoredIntent intent;
    for (const auto& sheet : inputs.floorplan.sheets)
        for (const auto& net : sheet.nets)
            if (net.net_class == "port" && port_fast(circuit_port_type(sheet, net.name))) intent.fast_nets.insert(net.name);
    for (const auto& sheet : inputs.floorplan.sheets) {
        if (sheet.layout.serves.empty() && sheet.layout.free.empty()) continue;
        const auto band = bands.find(sheet.name);
        if (band == bands.end()) throw LayoutError("layout: sheet " + sheet.name + " has layout intent but no band");
        const auto renamed = [&](const std::string& reference) {
            return packages.ref_of(sheet.name, reference, board_renamed_ref(reference, band->second, sheet.name));
        };
        for (const auto& service : sheet.layout.serves) {
            ServiceInput entry{renamed(service.part), service.role, {}, {}, {}, sheet.name, service.target == "module"};
            if (!service.owner.ref.empty()) {
                entry.owner = renamed(service.owner.ref);
                entry.pin = service.owner.pin;
            } else {
                for (const auto& net : sheet.nets)
                    if (net.name == service.net)
                        for (const auto& pin : net.pins)
                            if (pin.ref == service.part && entry.via.empty()) entry.via = pin.pin;
                if (entry.via.empty())
                    throw LayoutError("layout: " + sheet.name + " " + service.part + " has no pin on net " + service.net);
            }
            intent.services.push_back(std::move(entry));
        }
        for (const auto& entry : sheet.layout.free) intent.released.push_back(renamed(entry.part));
        for (const auto& part : sheet.parts)
            for (const auto& name : part.pin_names)
                for (const auto& number : name.numbers) intent.pin_names[renamed(part.ref)][number] = name.name;
    }
    return intent;
}

std::set<std::string> module_served(const PcbPlacementInput& inputs) {
    std::set<std::string> references;
    for (const auto& service : authored_intent(inputs).services)
        if (service.to_module) references.insert(service.part);
    return references;
}

HoldPolicy hold_policy() {
    return {to_nm(constants::owner_reach.value), to_nm(constants::hold_slack.value),
            to_nm(constants::tether_slack.value), to_nm(constants::local_loop_reach.value)};
}

double project_edge_clearance(const JsonNode& project_file) {
    const JsonNode* node = &project_file;
    for (const char* key : {"board", "design_settings", "rules", "min_copper_edge_clearance"}) {
        node = object_field(*node, key);
        if (!node) throw LayoutError(std::string("layout: project file lacks ") + key);
    }
    if (node->kind != JsonKind::Number) throw LayoutError("layout: copper edge clearance is not a number");
    return node->number_value;
}

}
