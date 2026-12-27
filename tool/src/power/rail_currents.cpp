#include "schgen/rail_currents.hpp"

#include "schgen/board_schematic.hpp"
#include "schgen/named_constant.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <iomanip>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string_view>

namespace schgen {
namespace {

constexpr NamedConstant kcl_round_drift_limit{"kcl_round_drift_limit", 1e-4, "A", "policy",
    "maximum 4-decimal rail-rounding quantization drift reconciled back to exact KCL feeder balance"};
[[maybe_unused]] constexpr std::array rail_currents_local_registry{kcl_round_drift_limit};

std::vector<std::string> pads_on(const PcbCheckInstance& part, const std::string& rail) {
    std::vector<std::string> pads;
    for (const auto& [pad, net] : part.pad_nets)
        if (net.second == rail) pads.push_back(pad);
    return pads;
}

double pad_copper_area(const PcbCheckInstance& part, const std::string& pad_name) {
    if (!part.mod) return 0.0;
    double best = 0.0;
    for (const auto& [name, type, px, py, rot, width, height] : part.mod->pads) {
        (void)type;
        (void)px;
        (void)py;
        (void)rot;
        if (name == pad_name) best = std::max(best, std::abs(width * height));
    }
    return best;
}

std::vector<double> pad_weights(const PcbCheckInstance& part, const std::vector<std::string>& pads) {
    std::vector<double> weights(pads.size(), 0.0);
    if (pads.empty()) return weights;
    double total = 0.0;
    for (std::size_t idx = 0; idx < pads.size(); ++idx) {
        weights[idx] = pad_copper_area(part, pads[idx]);
        total += weights[idx];
    }
    if (total > 0.0) {
        for (double& w : weights) w /= total;
    } else {
        const double uniform = 1.0 / static_cast<double>(pads.size());
        for (double& w : weights) w = uniform;
    }
    return weights;
}

bool is_non_sense_control_pin(std::string_view raw) {
    while (!raw.empty() && std::isspace(static_cast<unsigned char>(raw.front()))) raw.remove_prefix(1);
    while (!raw.empty() && std::isspace(static_cast<unsigned char>(raw.back()))) raw.remove_suffix(1);
    while (!raw.empty() && (raw.front() == '~' || raw.front() == '/' || raw.front() == '!')) raw.remove_prefix(1);
    std::string upper;
    upper.reserve(raw.size());
    for (const char ch : raw) upper.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(ch))));
    static constexpr std::array<std::string_view, 16> control_names{
        "EN", "ENABLE", "SHDN", "NSHDN", "SHUTDOWN", "RUN", "UVLO", "OVLO",
        "CE", "INH", "DIS", "DISABLE", "ON", "ON_OFF", "STBY", "STANDBY"
    };
    return std::find(control_names.begin(), control_names.end(), std::string_view{upper}) != control_names.end();
}

std::vector<std::string> sense_pads_on(const PcbCheckInstance& part, const std::string& rail, const PinNameMap* pin_names) {
    std::vector<std::string> pads = pads_on(part, rail);
    if (!pin_names || pads.empty()) return pads;
    const auto part_it = pin_names->find(part.ref);
    if (part_it == pin_names->end()) return pads;
    pads.erase(std::remove_if(pads.begin(), pads.end(), [&](const std::string& pad) {
        const auto pin_it = part_it->second.find(pad);
        return pin_it != part_it->second.end() && is_non_sense_control_pin(pin_it->second);
    }), pads.end());
    return pads;
}

bool shares_a_net(const PcbCheckInstance& first, const PcbCheckInstance& second, const std::string& other_than) {
    for (const auto& [pad, net] : first.pad_nets) {
        if (net.second.empty() || net.second == other_than) continue;
        for (const auto& [far_pad, far_net] : second.pad_nets)
            if (far_net.second == net.second) return true;
    }
    return false;
}

}

RailPinCurrents rail_pin_currents(const std::vector<PcbCheckInstance>& parts, const PowerCheckResult& power, const SheetIndex& index, const std::string& ground, const PinNameMap* pin_names, const BoardPhysicalPackages* packages) {
    RailPinCurrents out;
    std::map<const PcbCheckInstance*, double> balance;
    std::ostringstream text;
    text << std::fixed << std::setprecision(3);
    std::map<std::string, std::int64_t> band;
    for (const auto& [sheet, number] : index) band.emplace(sheet, number);
    const auto placed = [&](const std::string& sheet, const std::string& reference) -> const PcbCheckInstance* {
        const auto found = band.find(sheet);
        if (found == band.end()) return nullptr;
        const std::string raw = board_renamed_ref(reference, found->second, sheet);
        const std::string name = packages ? packages->ref_of(sheet, reference, raw) : raw;
        const auto part = std::find_if(parts.begin(), parts.end(), [&](const PcbCheckInstance& candidate) { return candidate.ref == name; });
        return part == parts.end() ? nullptr : &*part;
    };
    const auto total_of = [&](const std::string& rail) {
        const auto found = std::find_if(power.rails.begin(), power.rails.end(), [&](const auto& entry) { return entry.first == rail; });
        return found == power.rails.end() ? 0.0 : found->second;
    };
    for (const auto& entry : power.rails) {
        const std::string& rail = entry.first;
        const double total = entry.second;
        std::set<const PcbCheckInstance*> taken;
        std::vector<std::string> unplaced;
        struct FeedEntry {
            const PcbCheckInstance* part = nullptr;
            std::string pin;
            double share = 0.0;
        };
        std::vector<FeedEntry> feed_entries;
        double rail_fed = 0.0;
        double rail_drawn = 0.0;
        const auto share = [&](const PcbCheckInstance& part, double amps, const std::string& role) {
            const std::vector<std::string> pads = pads_on(part, rail);
            if (pads.empty() || amps == 0) return false;
            const std::vector<double> weights = pad_weights(part, pads);
            if (amps > 0.0) {
                rail_fed += amps;
                for (std::size_t idx = 0; idx < pads.size(); ++idx) {
                    const double pad_share = amps * weights[idx];
                    const std::string pin_name = part.ref + "." + pads[idx];
                    out.pins[pin_name] += pad_share;
                    feed_entries.push_back({&part, pin_name, pad_share});
                }
            } else {
                rail_drawn += -amps;
                for (std::size_t idx = 0; idx < pads.size(); ++idx) out.pins[part.ref + "." + pads[idx]] += amps * weights[idx];
            }
            balance[&part] += amps;
            taken.insert(&part);
            text << "    " << (amps > 0 ? "feeds " : "draws ") << std::abs(amps) << " A: " << part.ref << " (" << role << "), over " << pads.size() << " pads\n";
            return true;
        };
        text << "  " << rail << ", " << total << " A in all\n";
        bool fed = false;
        for (const PowerReg& regulator : power.regs) {
            const PcbCheckInstance* part = placed(regulator.sheet, regulator.ref);
            if (!part) continue;
            if (regulator.vout == rail && regulator.i_out > 0) {
                const PcbCheckInstance* coil = nullptr;
                for (const PcbCheckInstance& candidate : parts)
                    if (candidate.sheet == regulator.sheet && part_class_of(candidate) == PartClass::inductor && !pads_on(candidate, rail).empty() && shares_a_net(candidate, *part, rail))
                        coil = &candidate;
                const std::size_t feed_before = feed_entries.size();
                fed = share(coil ? *coil : *part, regulator.i_out, coil ? "inductor of a regulator" : "regulator output") || fed;
                if (coil && !pads_on(*coil, rail).empty()) {
                    for (std::size_t fi = feed_before; fi < feed_entries.size(); ++fi) feed_entries[fi].part = part;
                    balance[coil] -= regulator.i_out;
                    balance[part] += regulator.i_out;
                    std::set<std::string> sw_nets;
                    for (const auto& [pad, net] : coil->pad_nets) {
                        if (net.second.empty() || net.second == rail || net.second == ground) continue;
                        if (!pads_on(*part, net.second).empty()) sw_nets.insert(net.second);
                    }
                    for (const std::string& sw_net : sw_nets) {
                        const std::vector<std::string> reg_pads = pads_on(*part, sw_net);
                        const std::vector<std::string> coil_pads = pads_on(*coil, sw_net);
                        if (reg_pads.empty() || coil_pads.empty()) continue;
                        for (const std::string& pad : reg_pads) out.pins[part->ref + "." + pad] += regulator.i_out / static_cast<double>(reg_pads.size());
                        for (const std::string& pad : coil_pads) out.pins[coil->ref + "." + pad] -= regulator.i_out / static_cast<double>(coil_pads.size());
                        text << "    switching node " << sw_net << ": " << regulator.i_out << " A from " << part->ref << " (" << reg_pads.size() << " pads) to " << coil->ref << " (" << coil_pads.size() << " pads)\n";
                    }
                }
            }
            if (regulator.vin == rail && regulator.i_in > 0) share(*part, -regulator.i_in, "regulator input");
        }
        for (const PowerBridge& bridge : power.bridges) {
            const PcbCheckInstance* part = placed(bridge.sheet, bridge.ref);
            if (!part) continue;
            if (bridge.to == rail) fed = share(*part, total, "series element from " + bridge.from) || fed;
            if (bridge.from == rail) share(*part, -total_of(bridge.to), "series element to " + bridge.to);
        }
        const auto draws = std::find_if(power.draws.begin(), power.draws.end(), [&](const auto& stated) { return stated.first == rail; });
        if (draws != power.draws.end())
            for (const PowerDraw& draw : draws->second) {
                if (!draw.at) continue;
                const PcbCheckInstance* load = placed(draw.sheet, *draw.at);
                if (!load) throw std::runtime_error("rail currents: the draw on " + rail + " stands at " + *draw.at + " of sheet " + draw.sheet + ", which the board does not place");
                const std::vector<std::string> pads = pads_on(*load, rail);
                if (pads.empty()) throw std::runtime_error("rail currents: the draw on " + rail + " stands at " + load->ref + ", which has no pad on " + rail);
                const std::vector<double> weights = pad_weights(*load, pads);
                for (std::size_t idx = 0; idx < pads.size(); ++idx) out.pins[load->ref + "." + pads[idx]] -= draw.amps * weights[idx];
                balance[load] -= draw.amps;
                rail_drawn += draw.amps;
                taken.insert(load);
                text << "    draws " << draw.amps << " A: " << load->ref << ", the part the draw on sheet " << draw.sheet << " names, over " << pads.size() << " pads\n";
            }
        if (draws != power.draws.end())
            for (const PowerDraw& draw : draws->second) {
                if (draw.at) continue;
                std::vector<const PcbCheckInstance*> loads;
                std::size_t pads = 0;
                for (const PcbCheckInstance& candidate : parts) {
                    const bool on_sheet = candidate.sheet == draw.sheet ||
                                          (packages && packages->owns_or_merges_sheet(candidate.ref, draw.sheet));
                    if (!on_sheet || taken.count(&candidate) != 0) continue;
                    const PartClass kind = part_class_of(candidate);
                    if (kind == PartClass::capacitor || kind == PartClass::test_point) continue;
                    const std::size_t here = pads_on(candidate, rail).size();
                    if (here == 0) continue;
                    loads.push_back(&candidate);
                    pads += here;
                }
                if (loads.empty()) {
                    unplaced.push_back(draw.sheet);
                    continue;
                }
                const double per_pad = draw.amps / static_cast<double>(pads);
                for (const PcbCheckInstance* load : loads)
                    for (const std::string& pad : pads_on(*load, rail)) {
                        out.pins[load->ref + "." + pad] -= per_pad;
                        balance[load] -= per_pad;
                        rail_drawn += per_pad;
                    }
                text << "    draws " << draw.amps << " A: sheet " << draw.sheet << ", shared equally by " << pads << " pads of " << loads.size() << " parts\n";
            }
        if (!fed) {
            std::vector<const PcbCheckInstance*> inlets;
            for (const PcbCheckInstance& candidate : parts) {
                const PartClass kind = part_class_of(candidate);
                if ((kind == PartClass::connector || kind == PartClass::header || kind == PartClass::module_connector) && taken.count(&candidate) == 0 && !pads_on(candidate, rail).empty())
                    inlets.push_back(&candidate);
            }
            std::vector<const PcbCheckInstance*> modules;
            for (const PcbCheckInstance* inlet : inlets)
                if (part_class_of(*inlet) == PartClass::module_connector) modules.push_back(inlet);
            if (inlets.size() == 1) share(*inlets.front(), total, "the one connector on a rail no regulator feeds");
            else if (modules.size() == 1) share(*modules.front(), total, "the one module connector on a rail no regulator feeds");
            else text << "    no pin is known to feed this rail (" << inlets.size() << " connectors on it); its copper is sized from the pins that draw\n";
        }
        for (const std::string& sheet : unplaced) text << "    the draw declared on sheet " << sheet << " has no pin to stand at\n";
        if (unplaced.empty() && rail_fed > 0.0 && rail_drawn > 0.0) {
            const double copies = std::max(1.0, std::round(rail_fed / rail_drawn));
            const double target_feed = copies * rail_drawn;
            const double drift = std::abs(rail_fed - target_feed);
            if (drift > 0.0 && drift <= kcl_round_drift_limit.value * copies) {
                const double scale = target_feed / rail_fed;
                for (const FeedEntry& fe : feed_entries) {
                    const double old_val = fe.share;
                    const double new_val = old_val * scale;
                    const double delta = new_val - old_val;
                    out.pins[fe.pin] += delta;
                    balance[fe.part] += delta;
                }
                text << "    reconciled feeder quantization drift: " << rail_fed << " A -> " << target_feed << " A\n";
            }
        }
    }
    for (const PcbCheckInstance& part : parts) {
        const auto owed = balance.find(&part);
        if (owed == balance.end() || owed->second == 0 || !pads_on(part, ground).empty()) continue;
        const PartClass kind = part_class_of(part);
        if (kind != PartClass::resistor && kind != PartClass::inductor && kind != PartClass::diode && kind != PartClass::fuse) continue;
        std::string exit_pad, exit_net;
        std::size_t exit_count = 0;
        for (const auto& [pad, net] : part.pad_nets) {
            if (net.second.empty() || out.pins.count(part.ref + "." + pad) != 0) continue;
            exit_pad = pad;
            exit_net = net.second;
            ++exit_count;
        }
        if (exit_count != 1 || exit_net.empty()) continue;
        const double carry = -owed->second;
        out.pins[part.ref + "." + exit_pad] += carry;
        owed->second = 0.0;
        std::vector<const PcbCheckInstance*> peers;
        for (const PcbCheckInstance& other : parts) {
            if (&other == &part) continue;
            const PartClass okind = part_class_of(other);
            if (okind == PartClass::capacitor || okind == PartClass::test_point) continue;
            if (!pads_on(other, exit_net).empty()) peers.push_back(&other);
        }
        if (peers.size() == 1) {
            const PcbCheckInstance* peer = peers.front();
            const std::vector<std::string> ppads = pads_on(*peer, exit_net);
            const std::vector<double> weights = pad_weights(*peer, ppads);
            for (std::size_t idx = 0; idx < ppads.size(); ++idx)
                out.pins[peer->ref + "." + ppads[idx]] -= carry * weights[idx];
            balance[peer] -= carry;
        }
        text << "  series leg " << exit_net << ": " << std::abs(carry) << " A from " << part.ref << "." << exit_pad << "\n";
    }
    std::map<std::string, double> alt_ground_net_sum;
    for (const PcbCheckInstance& part : parts) {
        const auto owed = balance.find(&part);
        if (owed == balance.end() || owed->second == 0 || !pads_on(part, ground).empty()) continue;
        std::string alt_net;
        for (const auto& [pad, net] : part.pad_nets) {
            (void)pad;
            if (net.second.size() > 4 && net.second.rfind("GND_", 0) == 0 && net.second != "CHASSIS_GND") {
                alt_net = net.second;
                break;
            }
        }
        if (alt_net.empty()) continue;
        const std::vector<std::string> pads = pads_on(part, alt_net);
        const std::vector<double> weights = pad_weights(part, pads);
        const double ret = -owed->second;
        for (std::size_t idx = 0; idx < pads.size(); ++idx)
            out.pins[part.ref + "." + pads[idx]] += ret * weights[idx];
        alt_ground_net_sum[alt_net] += ret;
        owed->second = 0.0;
        text << "  " << alt_net << " return " << ret << " A: " << part.ref << ", over " << pads.size() << " pads\n";
    }
    for (const auto& [alt_net, residual] : alt_ground_net_sum) {
        if (std::abs(residual) <= kcl_round_drift_limit.value) continue;
        for (const PcbCheckInstance& tie : parts) {
            const std::vector<std::string> a_pads = pads_on(tie, alt_net);
            const std::vector<std::string> g_pads = pads_on(tie, ground);
            if (a_pads.empty() || g_pads.empty()) continue;
            const PartClass kind = part_class_of(tie);
            if (kind != PartClass::resistor && kind != PartClass::inductor && kind != PartClass::fuse) continue;
            const std::vector<double> aw = pad_weights(tie, a_pads);
            const std::vector<double> gw = pad_weights(tie, g_pads);
            for (std::size_t idx = 0; idx < a_pads.size(); ++idx)
                out.pins[tie.ref + "." + a_pads[idx]] -= residual * aw[idx];
            for (std::size_t idx = 0; idx < g_pads.size(); ++idx)
                out.pins[tie.ref + "." + g_pads[idx]] += std::abs(residual) * gw[idx];
            text << "  " << alt_net << " star-tie " << tie.ref << ": " << std::abs(residual) << " A to " << ground << "\n";
            break;
        }
    }
    text << "  " << ground << ", the return of every part: what a part draws from its rails, less what it feeds, comes back through its pads on " << ground << "\n";
    for (const PcbCheckInstance& part : parts) {
        const auto owed = balance.find(&part);
        const std::vector<std::string> pads = pads_on(part, ground);
        if (owed == balance.end() || owed->second == 0 || pads.empty()) continue;
        const std::vector<double> weights = pad_weights(part, pads);
        for (std::size_t idx = 0; idx < pads.size(); ++idx) out.pins[part.ref + "." + pads[idx]] += std::abs(owed->second) * weights[idx];
        text << "    returns " << std::abs(owed->second) << " A: " << part.ref << ", over " << pads.size() << " pads\n";
    }
    std::set<const PcbCheckInstance*> regulators;
    for (const PowerReg& regulator : power.regs)
        if (const PcbCheckInstance* part = placed(regulator.sheet, regulator.ref)) regulators.insert(part);
    text << "  sense pins: a part with a pin on each side of a series element measures across it, and each such pin is taken to the element's own pad\n";
    for (const PowerBridge& bridge : power.bridges) {
        const PcbCheckInstance* element = placed(bridge.sheet, bridge.ref);
        if (!element) continue;
        for (const PcbCheckInstance& part : parts) {
            if (&part == element || regulators.count(&part) != 0 || part_class_of(part) != PartClass::integrated_circuit) continue;
            const std::vector<std::string> from_pads = sense_pads_on(part, bridge.from, pin_names);
            const std::vector<std::string> to_pads = sense_pads_on(part, bridge.to, pin_names);
            if (from_pads.empty() || to_pads.empty()) continue;
            for (const auto& [rail, part_pads] : std::array<std::pair<const std::string*, const std::vector<std::string>*>, 2>{{{&bridge.from, &from_pads}, {&bridge.to, &to_pads}}}) {
                const std::vector<std::string> ends = pads_on(*element, *rail);
                if (ends.empty()) continue;
                for (const std::string& pad : *part_pads) {
                    out.taps[part.ref + "." + pad] = element->ref + "." + ends.front();
                    text << "    " << part.ref << "." << pad << " senses " << *rail << " at " << element->ref << "." << ends.front() << "\n";
                }
            }
        }
    }
    for (auto pin = out.pins.begin(); pin != out.pins.end();) pin = pin->second == 0 ? out.pins.erase(pin) : std::next(pin);
    out.report = "RAIL PIN CURRENTS, from the power tree (" + std::to_string(out.pins.size()) + " pins)\n" + text.str();
    return out;
}

}
