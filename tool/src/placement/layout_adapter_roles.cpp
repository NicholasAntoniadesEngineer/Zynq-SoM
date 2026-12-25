#include "layout_adapter_internal.hpp"

namespace schgen::layout::adapter_detail {

namespace {

void classify_capacitor_tier(const Problem& problem, const rules::RoleRule& role, const std::vector<char>& regulator,
                             const std::vector<char>& loop_inductor, Claim& claim) {
    const Part& part = problem.parts[claim.part];
    if (regulator[claim.owner] != 0 && part.part_class == PartClass::capacitor) {
        const bool two_nets = part.pad_nets.size() == 2 && part.pad_nets[0] != no_net && part.pad_nets[1] != no_net &&
                              part.pad_nets[0] != part.pad_nets[1];
        const Category cat0 =
            two_nets ? problem.nets[static_cast<std::size_t>(part.pad_nets[0])].category : Category::signal;
        const Category cat1 =
            two_nets ? problem.nets[static_cast<std::size_t>(part.pad_nets[1])].category : Category::signal;
        const auto has_owner_pin = [&](int net) {
            const auto& pins = problem.nets[static_cast<std::size_t>(net)].pins;
            return std::any_of(pins.begin(), pins.end(), [&](const Pin& pin) { return pin.part == claim.owner; });
        };
        const bool is_boot =
            two_nets && cat0 == Category::signal && cat1 == Category::signal &&
            has_owner_pin(part.pad_nets[0]) && has_owner_pin(part.pad_nets[1]);
        const bool bridges_power_plane =
            two_nets && ((cat0 == Category::power && cat1 == Category::plane) ||
                         (cat0 == Category::plane && cat1 == Category::power));
        if (is_boot || role.marks_regulator) {
            claim.hot_tier = LoopTier::boot_cap;
        } else if (role.loop_capacitor && bridges_power_plane) {
            if (claim.role == "bypass") claim.hot_tier = LoopTier::input_cap;
            else if (claim.role == "reservoir") claim.hot_tier = LoopTier::output_cap;
        } else if (role.loop_capacitor && claim.role == "bypass") {
            claim.hot_tier = LoopTier::local_bypass;
        }
    } else if (loop_inductor[claim.owner] != 0 && part.part_class == PartClass::capacitor && role.loop_capacitor) {
        claim.hot_tier = LoopTier::output_cap;
    }
}

}

std::vector<char> apply_claim_roles(Problem& problem, Intent& intent) {
    std::vector<char> regulator(problem.parts.size(), 0), loop_inductor(problem.parts.size(), 0);
    for (const Claim& claim : intent.claims) {
        if (!rules::role_rule(claim.role).marks_regulator) continue;
        regulator[claim.owner] = 1;
        if (problem.parts[claim.part].part_class == PartClass::inductor) loop_inductor[claim.part] = 1;
    }
    for (Claim& claim : intent.claims) {
        const rules::RoleRule& role = rules::role_rule(claim.role);
        const rules::FaceDemand demand =
            rules::face_demand(role, regulator[claim.owner] != 0, loop_inductor[claim.owner] != 0,
                               problem.parts[claim.owner].module);
        claim.same_face = demand.owner_face;
        claim.or_under = demand.or_under;
        claim.first = role.protects_connector;
        if (rules::corridor_guest(role, problem.parts[claim.owner].module))
            for (Reserve& reserve : problem.reserves)
                if (!reserve.pour && reserve.members == std::vector<std::size_t>{claim.owner})
                    reserve.guests.push_back(claim.part);
        for (Reserve& reserve : problem.reserves)
            if (reserve.pour && reserve.pour->owner == claim.owner) reserve.guests.push_back(claim.part);
        Part& part = problem.parts[claim.part];
        part.field_sensitive = part.field_sensitive || role.field_sensitive;
        part.field_source = part.field_source || loop_inductor[claim.part] != 0;
        if (loop_inductor[claim.part] != 0) claim.hot_tier = LoopTier::sw_inductor;
        else classify_capacitor_tier(problem, role, regulator, loop_inductor, claim);
    }
    return regulator;
}

void mark_crystal_passives(Problem& problem) {
    for (Part& part : problem.parts) {
        if ((part.part_class != PartClass::capacitor && part.part_class != PartClass::resistor) ||
            part.pad_nets.size() != 2)
            continue;
        const int n0 = part.pad_nets[0], n1 = part.pad_nets[1];
        if (n0 == no_net || n1 == no_net || n0 == n1) continue;
        const auto touches_crystal = [&](int net) {
            if (problem.nets[static_cast<std::size_t>(net)].category != Category::signal) return false;
            const auto& pins = problem.nets[static_cast<std::size_t>(net)].pins;
            return std::any_of(pins.begin(), pins.end(), [&](const Pin& pin) {
                return problem.parts[pin.part].part_class == PartClass::crystal;
            });
        };
        if (part.part_class == PartClass::resistor) {
            if (touches_crystal(n0) || touches_crystal(n1)) part.field_sensitive = true;
        } else {
            const Category c0 = problem.nets[static_cast<std::size_t>(n0)].category;
            const Category c1 = problem.nets[static_cast<std::size_t>(n1)].category;
            if ((c0 == Category::signal && c1 == Category::plane && touches_crystal(n0)) ||
                (c1 == Category::signal && c0 == Category::plane && touches_crystal(n1)))
                part.field_sensitive = true;
        }
    }
}

void mark_sense_passives(const AdapterOptions& options, Problem& problem) {
    if (options.sense_taps.empty()) return;
    std::map<std::string, std::size_t> by_ref;
    for (std::size_t idx = 0; idx < problem.parts.size(); ++idx) by_ref.emplace(problem.parts[idx].reference, idx);
    std::set<int> sense_nets;
    const auto mark_sense_pin = [&](const std::string& pin_text) {
        const std::size_t dot = pin_text.find('.');
        if (dot == std::string::npos) return;
        const auto found = by_ref.find(pin_text.substr(0, dot));
        if (found == by_ref.end()) return;
        Part& target = problem.parts[found->second];
        if (!target.field_source) target.field_sensitive = true;
        const std::string pad_name = pin_text.substr(dot + 1);
        const Variant& variant = problem.footprints[target.footprint].top;
        for (std::size_t pad = 0; pad < variant.pads.size(); ++pad) {
            if (variant.pads[pad].name != pad_name) continue;
            const int net = target.pad_nets[pad];
            if (net != no_net && problem.nets[static_cast<std::size_t>(net)].category == Category::signal)
                sense_nets.insert(net);
        }
    };
    for (const auto& [pin, tapped] : options.sense_taps) {
        mark_sense_pin(pin);
        mark_sense_pin(tapped);
    }
    if (sense_nets.empty()) return;
    for (Part& part : problem.parts) {
        if ((part.part_class != PartClass::resistor && part.part_class != PartClass::capacitor) ||
            part.pad_nets.size() != 2 || part.field_source)
            continue;
        for (const int net : part.pad_nets)
            if (sense_nets.count(net) != 0) {
                part.field_sensitive = true;
                break;
            }
    }
}

void mark_thermal_hot(const PcbEmitPolicy& policy, const Intent& intent, const std::vector<char>& regulator,
                      Problem& problem) {
    for (std::size_t index = 0; index < problem.parts.size(); ++index) {
        Part& part = problem.parts[index];
        if (part.fixed) continue;
        part.thermal_hot = !part.via_sites.empty() || regulator[index] != 0 ||
                           thermal_copper_spec(policy, part.value).has_value() ||
                           part_fact(policy.regulators, part.value) != nullptr;
    }
    for (const Claim& link : intent.paths)
        for (const std::size_t index : {link.part, link.owner}) {
            Part& part = problem.parts[index];
            if (!part.fixed && part.part_class == PartClass::transistor) part.thermal_hot = true;
        }
}

}
