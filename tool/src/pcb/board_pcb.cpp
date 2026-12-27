#include "schgen/board_pcb.hpp"
#include "pcb_emit_internal.hpp"
#include "schgen/constraints.hpp"
#include "schgen/module_symbols.hpp"
#include "schgen/land_spacing.hpp"
#include "schgen/board_files.hpp"
#include "schgen/board_schematic.hpp"
#include "schgen/atomic_file.hpp"
#include "schgen/validation.hpp"
#include "schgen/label_seats.hpp"
#include "schgen/layout_adapter.hpp"
#include "schgen/named_constant.hpp"
#include "schgen/rail_currents.hpp"
#include "schgen/route_bridge.hpp"
#include "schgen/route_ready.hpp"
#include "schgen/stackup.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>
#include <list>
#include <mutex>
#include <optional>

namespace schgen {
namespace {
constexpr NamedConstant sw_min_current_a{"sw_min_current_a", 1.5, "A", "policy",
    "minimum routing current floor on switching-node pins so switch nodes meet IPC-2221 ampacity and crosstalk aggressor guarding"};
constexpr NamedConstant surge_tvs_min_current_a{"surge_tvs_min_current_a", 1.5, "A", "policy",
    "minimum routing current floor on high-power surge TVS ground pads to enforce multi-via low-inductance return paths"};
constexpr NamedConstant surge_tvs_min_pad_area_mm2{"surge_tvs_min_pad_area_mm2", 4.0, "mm2", "policy",
    "minimum copper pad area identifying a high-power surge TVS package such as SMA, SMB, or SMC"};
constexpr NamedConstant esd_series_max_pins{"esd_series_max_pins", 8, "pins", "policy",
    "maximum pin count of a shared series ESD protection device carrying a differential pair continuation"};
constexpr NamedConstant series_pair_max_hops{"series_pair_max_hops", 4, "hops", "policy",
    "maximum number of series component hops followed when propagating differential pair continuations"};
constexpr NamedConstant two_pin_passive_pads{"two_pin_passive_pads", 2, "pads", "definition",
    "exact pad count of a two-terminal series passive component"};
constexpr NamedConstant sd_bus_match_tol_nm{"sd_bus_match_tol_nm", 2500000, "nm", "source",
    "inter-signal length matching tolerance for single-ended clocked SD/SDIO buses (2.5 mm from SD physical layer timing budget)"};
constexpr NamedConstant high_freq_bus_hz{"high_freq_bus_hz", 100e6, "Hz", "policy",
    "clock frequency threshold at or above which single-ended clocked buses use tighter length matching tolerance"};
constexpr NamedConstant high_freq_bus_tol_nm{"high_freq_bus_tol_nm", 1270000, "nm", "policy",
    "inter-signal length matching tolerance for single-ended clocked buses at or above 100 MHz (50 mil)"};
constexpr NamedConstant inlet_source_min_amps{"inlet_source_min_amps", 1.0, "A", "policy",
    "minimum source rating in amperes marking a non-module power source rail as a bulk power rail"};
constexpr NamedConstant sw_cboot_min_width_nm{"sw_cboot_min_width_nm", 250000, "nm", "policy",
    "minimum track width for buck switching nodes and bootstrap capacitor nets to prevent high-di/dt hairlines"};
constexpr NamedConstant bulk_rail_amps_floor{"bulk_rail_amps_floor", 0.5, "A", "policy",
    "minimum steady-state power rail current in amperes marking a power rail as a bulk rail"};
[[maybe_unused]] constexpr std::array board_pcb_registry{sw_min_current_a, surge_tvs_min_current_a,
                                                         surge_tvs_min_pad_area_mm2, esd_series_max_pins,
                                                         series_pair_max_hops, two_pin_passive_pads,
                                                         sd_bus_match_tol_nm, high_freq_bus_hz,
                                                         high_freq_bus_tol_nm, inlet_source_min_amps,
                                                         sw_cboot_min_width_nm, bulk_rail_amps_floor};

std::vector<std::string> instance_pads_on(const PcbCheckInstance& part, const std::string& net_name) {
    std::vector<std::string> pads;
    for (const auto& [pad, net] : part.pad_nets)
        if (net.second == net_name) pads.push_back(pad);
    return pads;
}

std::vector<CircuitSheetIr> sheets_from_circuits(const std::vector<ProjectCircuit>& circuits) {
    std::vector<CircuitSheetIr> out;
    out.reserve(circuits.size());
    for (const ProjectCircuit& source : circuits) out.push_back(source.circuit);
    return out;
}

void apply_switching_and_surge_floors(const BoardPcbStage& stage, const PcbEmitPolicy& policy, route::RunSetup& setup) {
    std::set<std::string> power_rails;
    for (const auto& [net, klass] : stage.placement.model.netclass_of)
        if (klass == policy.power_class) power_rails.insert(net);
    for (const auto& [net, number] : stage.placement.model.net_numbers) {
        (void)number;
        if (!net.empty() && net.front() == '+') power_rails.insert(net);
    }
    for (const auto& rail : stage.inputs.floorplan.power.rails) power_rails.insert(rail.first);
    for (const auto& source : stage.inputs.floorplan.power.sources) power_rails.insert(source.first);
    power_rails.erase(pcb_ground_plane_net);
    const bool has_copper = !board_stackup().copper.empty();
    const std::string front_layer = has_copper ? board_stackup().copper.front().name : std::string();
    const std::string back_layer = has_copper ? board_stackup().copper.back().name : std::string();
    const auto collect_outer_faces = [&](const std::string& net_name) {
        std::vector<std::string> layers;
        if (!has_copper) return layers;
        bool has_front = false;
        bool has_back = false;
        for (const PcbCheckInstance& part : stage.placement.model.insts) {
            if (part_class_of(part) == PartClass::test_point) continue;
            const std::vector<std::string> pads = instance_pads_on(part, net_name);
            if (pads.empty()) continue;
            bool saw_pad_side = false;
            if (part.mod) {
                for (const std::string& pad_name : pads) {
                    for (const auto& [pname, ptype, px, py, rot, pw, ph] : part.mod->pads) {
                        (void)px;
                        (void)py;
                        (void)rot;
                        (void)pw;
                        (void)ph;
                        if (pname != pad_name) continue;
                        saw_pad_side = true;
                        if (ptype == "thru_hole") {
                            has_front = true;
                            has_back = true;
                        } else if (part.side == "bottom") {
                            has_back = true;
                        } else {
                            has_front = true;
                        }
                    }
                }
            }
            if (!saw_pad_side) {
                if (part.side == "bottom") has_back = true;
                else has_front = true;
            }
        }
        if (has_front) layers.push_back(front_layer);
        if (has_back && back_layer != front_layer) layers.push_back(back_layer);
        return layers;
    };
    const route::Nm sw_min_width = static_cast<route::Nm>(sw_cboot_min_width_nm.value);
    for (const PcbCheckInstance& coil : stage.placement.model.insts) {
        if (part_class_of(coil) != PartClass::inductor) continue;
        bool touches_rail = false;
        std::set<std::string> sw_nets;
        for (const auto& [pad, net] : coil.pad_nets) {
            (void)pad;
            if (net.second.empty() || net.second == pcb_ground_plane_net) continue;
            if (power_rails.count(net.second) != 0) touches_rail = true;
            else sw_nets.insert(net.second);
        }
        for (const std::string& sw_net : sw_nets) {
            const bool sw_named = sw_net.find("-SW)") != std::string::npos || sw_net.find("-PH)") != std::string::npos ||
                                  sw_net.find("-LX)") != std::string::npos;
            if (!touches_rail && !sw_named) continue;
            std::vector<const PcbCheckInstance*> ics;
            for (const PcbCheckInstance& candidate : stage.placement.model.insts) {
                if (&candidate == &coil || candidate.sheet != coil.sheet || part_class_of(candidate) != PartClass::integrated_circuit) continue;
                if (!instance_pads_on(candidate, sw_net).empty()) ics.push_back(&candidate);
            }
            if (ics.size() != 1) continue;
            const PcbCheckInstance& ic = *ics.front();
            const std::vector<std::string> reg_pads = instance_pads_on(ic, sw_net);
            const std::vector<std::string> coil_pads = instance_pads_on(coil, sw_net);
            if (reg_pads.empty() || coil_pads.empty()) continue;
            std::vector<std::string> out_pads;
            bool is_boost = false;
            for (const auto& [pad, net] : coil.pad_nets) {
                if (!net.second.empty() && net.second != sw_net && net.second != pcb_ground_plane_net && power_rails.count(net.second) != 0) {
                    out_pads.push_back(pad);
                    const auto found = setup.pin_current.find(coil.ref + "." + pad);
                    if (found != setup.pin_current.end() && found->second < 0.0) is_boost = true;
                }
            }
            double fed = 0, drawn = 0;
            for (const std::string& pad : reg_pads) {
                const auto found = setup.pin_current.find(ic.ref + "." + pad);
                if (found != setup.pin_current.end()) fed += std::abs(found->second);
            }
            for (const std::string& pad : coil_pads) {
                const auto found = setup.pin_current.find(coil.ref + "." + pad);
                if (found != setup.pin_current.end()) drawn += std::abs(found->second);
            }
            const double target = std::max({fed, drawn, sw_min_current_a.value});
            if (fed < target || drawn < target) {
                for (const std::string& pad : reg_pads)
                    setup.pin_current[ic.ref + "." + pad] = (is_boost ? -target : target) / static_cast<double>(reg_pads.size());
                for (const std::string& pad : coil_pads)
                    setup.pin_current[coil.ref + "." + pad] = (is_boost ? target : -target) / static_cast<double>(coil_pads.size());
            }
            if (!out_pads.empty()) {
                const double per_out = target / static_cast<double>(out_pads.size());
                for (const std::string& out_pad : out_pads) {
                    double& cur = setup.pin_current[coil.ref + "." + out_pad];
                    if (cur >= 0.0 && cur < per_out) cur = per_out;
                }
            }
            if (stage.placement.model.net_numbers.count(sw_net) != 0) {
                const std::vector<std::string> sw_faces = collect_outer_faces(sw_net);
                if (!sw_faces.empty()) setup.net_layers[sw_net] = sw_faces;
                setup.net_min_track[sw_net] = std::max(setup.net_min_track[sw_net], sw_min_width);
            }
            for (const PcbCheckInstance& cap : stage.placement.model.insts) {
                if (part_class_of(cap) != PartClass::capacitor ||
                    cap.pad_nets.size() != static_cast<std::size_t>(two_pin_passive_pads.value))
                    continue;
                const auto first = cap.pad_nets.begin();
                const auto second = std::next(first);
                const std::string& n0 = first->second.second;
                const std::string& n1 = second->second.second;
                std::string boot_net;
                if (n0 == sw_net && n1 != sw_net) boot_net = n1;
                else if (n1 == sw_net && n0 != sw_net) boot_net = n0;
                if (boot_net.empty() || boot_net == pcb_ground_plane_net || power_rails.count(boot_net) != 0) continue;
                if (instance_pads_on(ic, boot_net).empty()) continue;
                if (stage.placement.model.net_numbers.count(boot_net) == 0) continue;
                const std::vector<std::string> boot_faces = collect_outer_faces(boot_net);
                if (!boot_faces.empty()) setup.net_layers[boot_net] = boot_faces;
                setup.net_min_track[boot_net] = std::max(setup.net_min_track[boot_net], sw_min_width);
            }
        }
    }
    for (const PcbCheckInstance& xtal : stage.placement.model.insts) {
        if (part_class_of(xtal) != PartClass::crystal) continue;
        for (const auto& [pad, net] : xtal.pad_nets) {
            (void)pad;
            if (net.second.empty() || net.second == pcb_ground_plane_net || power_rails.count(net.second) != 0) continue;
            if (stage.placement.model.net_numbers.count(net.second) == 0) continue;
            const std::vector<std::string> xtal_faces = collect_outer_faces(net.second);
            if (!xtal_faces.empty()) setup.net_layers[net.second] = xtal_faces;
        }
    }
    for (const PcbCheckInstance& part : stage.placement.model.insts) {
        if (part_class_of(part) != PartClass::diode || !part.mod) continue;
        const std::vector<std::string> gnd_pads = instance_pads_on(part, pcb_ground_plane_net);
        if (gnd_pads.empty()) continue;
        std::vector<std::string> power_pads;
        for (const auto& [pad, net] : part.pad_nets) {
            if (power_rails.count(net.second) != 0) power_pads.push_back(pad);
        }
        if (power_pads.empty()) continue;
        double max_area = 0;
        for (const auto& [name, type, px, py, rot, width, height] : part.mod->pads) {
            (void)name;
            (void)type;
            (void)px;
            (void)py;
            (void)rot;
            max_area = std::max(max_area, width * height);
        }
        if (max_area < surge_tvs_min_pad_area_mm2.value) continue;
        for (const std::string& pad : gnd_pads) {
            double& cur = setup.pin_current[part.ref + "." + pad];
            if (std::abs(cur) < surge_tvs_min_current_a.value) cur = surge_tvs_min_current_a.value;
        }
        const double per_power = surge_tvs_min_current_a.value / static_cast<double>(power_pads.size());
        for (const std::string& pad : power_pads) {
            double& cur = setup.pin_current[part.ref + "." + pad];
            if (std::abs(cur) < per_power) cur = -per_power;
        }
    }
}
}
void validate_board_input_connectivity(const std::vector<ProjectCircuit>& circuits,
        const SheetIndex& index, const KicadNetlist& extracted) {
    using Pin=std::pair<std::string,std::string>;
    using Net=std::pair<std::string,std::string>;
    const auto fail=[](const std::string& why) {
        throw ProjectError("PCB input connectivity: "+why);
    };
    std::map<std::string,int> bands;
    std::set<int> used_bands;
    for(const auto& [sheet,band]:index)
        if(!bands.emplace(sheet,band).second||!used_bands.insert(band).second)
            fail("duplicate sheet/index band");
    std::map<Pin,Net> expected;
    std::set<std::string> sheets;
    for(const auto& sheet:circuits) {
        if(!sheets.insert(sheet.name).second||!bands.count(sheet.name))
            fail("duplicate or unindexed sheet "+sheet.name);
        for(const auto& net:sheet.circuit.nets) {
            const bool shared=board_shared_net(net);
            const Net key{shared?"":sheet.name,net.name};
            for(const auto& pin:net.pins) {
                const Pin renamed{board_renamed_ref(pin.ref,bands.at(sheet.name),sheet.name),pin.pin};
                if(!expected.emplace(renamed,key).second)fail("duplicate authored pin "+renamed.first+"."+renamed.second);
            }
        }
    }
    std::map<Pin,std::string> actual;
    std::set<std::string> names;
    for(const auto& [name,pins]:extracted) {
        if(!names.insert(name).second)fail("duplicate extracted net "+name);
        if(name.empty()||name.rfind("unconnected-",0)==0)continue;
        for(const auto& pin:pins) {
            if(pin.ref.rfind("#",0)==0)continue; // KiCad-only power symbols/flags.
            const Pin key{pin.ref,pin.pin};
            if(!actual.emplace(key,name).second)fail("multiply-netted extracted pin "+pin.ref+"."+pin.pin);
            if(!expected.count(key))fail("unexpected connected pin "+pin.ref+"."+pin.pin);
        }
    }
    std::map<Net,std::string> forward;
    std::map<std::string,Net> reverse;
    for(const auto& [pin,key]:expected) {
        const auto found=actual.find(pin);
        if(found==actual.end())fail("missing connected pin "+pin.first+"."+pin.second);
        const auto& name=found->second;
        const auto [f,inserted]=forward.emplace(key,name);
        if(!inserted&&f->second!=name)fail("split authored net "+key.first+":"+key.second);
        const auto [r,new_net]=reverse.emplace(name,key);
        if(!new_net&&r->second!=key)fail("shorted authored nets on "+name);
        if(key.first.empty()&&normalize_netlist_name(name)!=key.second)
            fail("public net identity changed: "+key.second+" -> "+name);
    }
}
KicadNetlist board_circuit_netlist(const KicadNetlist& extracted, const std::vector<ProjectCircuit>& circuits) {
    std::set<std::string> sheets;
    for (const auto& circuit : circuits) sheets.insert(circuit.name);
    return board_sheet_netlist(extracted, sheets);
}
BoardPcbStage prepare_board_pcb(const ProjectPaths& paths,
        const NetlistExtractOptions& extraction, const BoardInputOptions& options,
        const std::filesystem::path& schematic) {
    const auto circuits = load_project_circuits(paths);
    SymbolLibrary library = project_symbol_library(paths);
    std::vector<CircuitSheetIr> sheets;
    for (const auto& source : circuits) {
        validate_circuit(source.circuit, library);
        sheets.push_back(source.circuit);
    }
    const auto roles = load_sheet_roles(paths, circuits);
    const auto link = link_sheets(sheets, sheet_module_connectors(roles), parse_json_file(paths.som_interface_file.string()),
        parse_json_file((paths.project_root / "som_mapping.json").string()), paths.module.do_not_load_straps);
    if (!link.ok()) throw ProjectError(link.report());
    const auto nets = board_circuit_netlist(extract_netlist(schematic.empty()?paths.project_root / board_file_name(paths.file_stem, BoardFileKind::Schematic):schematic, extraction), circuits);
    validate_board_input_connectivity(circuits,load_sheet_index(paths),nets);
    BoardPcbStage out;
    out.circuits = circuits;
    out.inputs = load_board_inputs(paths, circuits, roles, link, nets, options);
    out.placement = build_pcb_model(out.inputs);
    propagate_series_pair_classes(out.inputs.floorplan.sheets, out.inputs.floorplan.sheet_index, out.placement.model);
    const auto policy = pcb_emit_policy(out.inputs.floorplan.project);
    std::optional<labels::LabelSeating> seats;
    if (policy.labels) seats = labels::seat_labels(out.placement.model, policy);
    out.emission = render_pcb(out.placement.model, policy, nullptr, seats ? &*seats : nullptr);
    return out;
}
RailPinCurrents board_pin_currents(const BoardPcbStage& stage) {
    return model_pin_currents(stage.circuits, stage.inputs, stage.placement.model);
}
RailPinCurrents model_pin_currents(const std::vector<ProjectCircuit>& circuits, const PcbPlacementInput& inputs, const PcbModel& model) {
    PinNameMap pin_names;
    std::map<std::string, std::int64_t> band_of;
    for (const auto& [sheet, band] : inputs.floorplan.sheet_index) band_of.emplace(sheet, band);
    const std::vector<CircuitSheetIr> fallback_sheets =
        inputs.floorplan.sheets.empty() ? sheets_from_circuits(circuits) : std::vector<CircuitSheetIr>{};
    const std::vector<CircuitSheetIr>& active_sheets =
        inputs.floorplan.sheets.empty() ? fallback_sheets : inputs.floorplan.sheets;
    const BoardPhysicalPackages packages = board_physical_packages(active_sheets, band_of);
    for (const auto& circuit : circuits) {
        const auto band_it = band_of.find(circuit.name);
        const std::int64_t band = band_it != band_of.end() ? band_it->second : 0;
        for (const auto& part : circuit.circuit.parts) {
            const std::string fallback = band_it != band_of.end() ? board_renamed_ref(part.ref, band, circuit.name) : part.ref;
            const std::string ref = packages.ref_of(circuit.name, part.ref, fallback);
            for (const auto& alias : part.pin_names)
                for (const auto& number : alias.numbers) pin_names[ref][number] = alias.name;
        }
    }
    return rail_pin_currents(model.insts, analyze_power(circuits, inputs.floorplan.power), inputs.floorplan.sheet_index, pcb_ground_plane_net, &pin_names, &packages);
}
std::vector<SeriesPairContinuation> series_pair_continuations(
    const std::vector<CircuitSheetIr>& sheets, const SheetIndex& index, const PcbModel& model) {
    std::map<std::string, std::int64_t> band_of;
    for (const auto& [sheet, band] : index) band_of.emplace(sheet, band);
    const BoardPhysicalPackages packages = board_physical_packages(sheets, band_of);
    const auto renamed_ref = [&](const std::string& sheet_name, const std::string& ref) -> std::string {
        const auto band_it = band_of.find(sheet_name);
        const std::string fallback = band_it != band_of.end() ? board_renamed_ref(ref, band_it->second, sheet_name) : ref;
        return packages.ref_of(sheet_name, ref, fallback);
    };
    const auto ref_less = [](const PcbCheckInstance* a, const PcbCheckInstance* b) { return a->ref < b->ref; };
    std::map<std::string, const PcbCheckInstance*> by_ref;
    std::map<std::string, std::size_t> board_net_pads;
    std::map<std::string, std::vector<const PcbCheckInstance*>> net_parts;
    std::map<const PcbCheckInstance*, std::set<std::string>> part_nets;
    for (const PcbCheckInstance& inst : model.insts) {
        by_ref.emplace(inst.ref, &inst);
        const bool skip_tp = part_class_of(inst) == PartClass::test_point;
        for (const auto& [pad, net] : inst.pad_nets) {
            (void)pad;
            if (net.second.empty()) continue;
            ++board_net_pads[net.second];
            part_nets[&inst].insert(net.second);
            if (!skip_tp) net_parts[net.second].push_back(&inst);
        }
    }
    for (auto& [bname, parts] : net_parts) {
        (void)bname;
        std::sort(parts.begin(), parts.end(), ref_less);
        parts.erase(std::unique(parts.begin(), parts.end()), parts.end());
    }
    const std::vector<const PcbCheckInstance*> empty_parts;
    const auto parts_of = [&](const std::string& bname) -> const std::vector<const PcbCheckInstance*>& {
        const auto found = net_parts.find(bname);
        return found == net_parts.end() ? empty_parts : found->second;
    };
    const auto is_connector = [](const PcbCheckInstance& inst) {
        const PartClass kind = part_class_of(inst);
        return kind == PartClass::connector || kind == PartClass::header || kind == PartClass::module_connector;
    };
    const auto is_series_passive = [](const PcbCheckInstance& inst) {
        if (inst.pad_nets.size() != static_cast<std::size_t>(two_pin_passive_pads.value)) return false;
        const PartClass kind = part_class_of(inst);
        return kind == PartClass::capacitor || kind == PartClass::resistor ||
               kind == PartClass::ferrite || kind == PartClass::inductor;
    };
    const auto resolve_sheet_net = [&](const CircuitSheetIr& sheet, const CircuitNetIr& net) -> std::string {
        for (const CircuitPinRefIr& pin : net.pins) {
            const auto inst_it = by_ref.find(renamed_ref(sheet.name, pin.ref));
            if (inst_it == by_ref.end()) continue;
            const auto pad_it = inst_it->second->pad_nets.find(pin.pin);
            if (pad_it != inst_it->second->pad_nets.end() && !pad_it->second.second.empty())
                return pad_it->second.second;
        }
        return model.net_numbers.count(net.name) != 0 ? net.name : std::string();
    };
    const auto resolve_port_net = [&](const CircuitSheetIr& sheet, const std::string& net_name) -> std::string {
        for (const CircuitNetIr& net : sheet.nets)
            if (net.name == net_name) {
                const std::string resolved = resolve_sheet_net(sheet, net);
                if (!resolved.empty()) return resolved;
            }
        if (model.net_numbers.count(net_name) != 0) return net_name;
        for (const CircuitSheetIr& other : sheets)
            for (const CircuitNetIr& net : other.nets)
                if (net.name == net_name) {
                    const std::string resolved = resolve_sheet_net(other, net);
                    if (!resolved.empty()) return resolved;
                }
        return {};
    };
    std::set<std::string> declared_pair_sheet_nets;
    std::set<std::string> protected_refs;
    for (const CircuitSheetIr& sheet : sheets) {
        for (const CircuitPortIr& port : sheet.port_types)
            if (port.has_pair_with) {
                declared_pair_sheet_nets.insert(port.net);
                declared_pair_sheet_nets.insert(port.pair_with);
            }
        for (const CircuitServiceIr& service : sheet.layout.serves)
            if (service.role == "protect") protected_refs.insert(renamed_ref(sheet.name, service.part));
    }
    std::set<std::string> excluded_nets{pcb_ground_plane_net};
    for (const auto& [bname, num] : model.net_numbers) {
        (void)num;
        if (!bname.empty() && bname.front() == '+') excluded_nets.insert(bname);
    }
    for (const auto& [bname, cls] : model.netclass_of)
        if (cls == "POWER" || (!bname.empty() && bname.front() == '+')) excluded_nets.insert(bname);
    for (const CircuitSheetIr& sheet : sheets)
        for (const CircuitNetIr& net : sheet.nets) {
            const bool is_power_or_gnd = net.net_class == "power" || net.net_class == "ground";
            const bool is_unpaired_port = net.net_class == "port" && declared_pair_sheet_nets.count(net.name) == 0;
            if (!is_power_or_gnd && !is_unpaired_port) continue;
            const std::string bname = resolve_sheet_net(sheet, net);
            if (!bname.empty()) excluded_nets.insert(bname);
        }
    for (const PcbCheckInstance& inst : model.insts) {
        if (part_class_of(inst) != PartClass::capacitor ||
            inst.pad_nets.size() != static_cast<std::size_t>(two_pin_passive_pads.value))
            continue;
        const auto first = inst.pad_nets.begin();
        const auto second = std::next(first);
        const std::string& n0 = first->second.second;
        const std::string& n1 = second->second.second;
        if (n0 == pcb_ground_plane_net && !n1.empty() && n1 != pcb_ground_plane_net)
            excluded_nets.insert(n1);
        else if (n1 == pcb_ground_plane_net && !n0.empty() && n0 != pcb_ground_plane_net)
            excluded_nets.insert(n0);
    }
    std::set<std::string> already_paired;
    std::set<std::pair<std::string, std::string>> seen_seeds;
    std::vector<SeriesPairContinuation> frontier;
    for (const CircuitSheetIr& sheet : sheets)
        for (const CircuitPortIr& port : sheet.port_types) {
            if (!port.has_pair_with) continue;
            const std::string b1 = resolve_port_net(sheet, port.net);
            const std::string b2 = resolve_port_net(sheet, port.pair_with);
            if (b1.empty() || b2.empty() || b1 == b2) continue;
            const std::string lo = std::min(b1, b2);
            const std::string hi = std::max(b1, b2);
            already_paired.insert(lo);
            already_paired.insert(hi);
            const auto cls1 = model.netclass_of.find(lo);
            const auto cls2 = model.netclass_of.find(hi);
            if (cls1 == model.netclass_of.end() || cls2 == model.netclass_of.end() || cls1->second != cls2->second)
                continue;
            const auto geom = model.classes.find(cls1->second);
            if (geom == model.classes.end() || !geom->second) continue;
            if (seen_seeds.emplace(lo, hi).second)
                frontier.push_back({lo, hi, cls1->second, lo, hi});
        }
    const auto valid_cont = [&](const std::string& bname) {
        if (bname.empty() || bname.front() == '+') return false;
        if (model.net_numbers.count(bname) == 0) return false;
        if (already_paired.count(bname) != 0 || excluded_nets.count(bname) != 0) return false;
        const auto pads_it = board_net_pads.find(bname);
        if (pads_it == board_net_pads.end() || pads_it->second < 2) return false;
        return parts_of(bname).size() >= 2;
    };
    const auto passive_exit = [&](const PcbCheckInstance* inst, const std::string& entry_net) -> std::string {
        if (!is_series_passive(*inst)) return {};
        const auto first = inst->pad_nets.begin();
        const auto second = std::next(first);
        const std::string& n0 = first->second.second;
        const std::string& n1 = second->second.second;
        if (n0 == entry_net && n1 != entry_net && valid_cont(n1)) return n1;
        if (n1 == entry_net && n0 != entry_net && valid_cont(n0)) return n0;
        return {};
    };
    std::vector<SeriesPairContinuation> out;
    const std::size_t max_hops = static_cast<std::size_t>(series_pair_max_hops.value);
    for (std::size_t hop = 0; hop < max_hops && !frontier.empty(); ++hop) {
        std::vector<SeriesPairContinuation> next_frontier;
        for (const SeriesPairContinuation& item : frontier) {
            const auto& parts_one = parts_of(item.one);
            const auto& parts_two = parts_of(item.two);
            std::vector<const PcbCheckInstance*> shared_parts;
            std::set_intersection(parts_one.begin(), parts_one.end(), parts_two.begin(), parts_two.end(),
                                  std::back_inserter(shared_parts), ref_less);
            for (const PcbCheckInstance* shared : shared_parts) {
                if (is_connector(*shared)) continue;
                const PartClass kind = part_class_of(*shared);
                const bool allowed_series = protected_refs.count(shared->ref) != 0 ||
                                            shared->pad_nets.size() <= static_cast<std::size_t>(esd_series_max_pins.value) ||
                                            kind == PartClass::transformer ||
                                            kind == PartClass::ferrite ||
                                            kind == PartClass::inductor;
                if (!allowed_series) continue;
                const auto nets_it = part_nets.find(shared);
                if (nets_it == part_nets.end()) continue;
                std::map<const PcbCheckInstance*, std::vector<std::string>, decltype(ref_less)> by_dest(ref_less);
                for (const std::string& cand : nets_it->second) {
                    if (cand == item.one || cand == item.two || !valid_cont(cand)) continue;
                    std::vector<const PcbCheckInstance*> peers;
                    for (const PcbCheckInstance* p : parts_of(cand))
                        if (p != shared) peers.push_back(p);
                    if (peers.size() != 1) continue;
                    const PcbCheckInstance* dest = peers.front();
                    if (std::binary_search(parts_one.begin(), parts_one.end(), dest, ref_less) ||
                        std::binary_search(parts_two.begin(), parts_two.end(), dest, ref_less))
                        continue;
                    by_dest[dest].push_back(cand);
                }
                for (const auto& [dest, cands] : by_dest) {
                    (void)dest;
                    if (cands.size() != 2) continue;
                    if (already_paired.count(cands[0]) != 0 || already_paired.count(cands[1]) != 0) continue;
                    const std::string lo = std::min(cands[0], cands[1]);
                    const std::string hi = std::max(cands[0], cands[1]);
                    SeriesPairContinuation cont{lo, hi, item.net_class, item.source_one, item.source_two};
                    already_paired.insert(lo);
                    already_paired.insert(hi);
                    out.push_back(cont);
                    next_frontier.push_back(std::move(cont));
                }
            }
            std::vector<const PcbCheckInstance*> only_one, only_two;
            std::set_difference(parts_one.begin(), parts_one.end(), parts_two.begin(), parts_two.end(),
                                std::back_inserter(only_one), ref_less);
            std::set_difference(parts_two.begin(), parts_two.end(), parts_one.begin(), parts_one.end(),
                                std::back_inserter(only_two), ref_less);
            for (const PcbCheckInstance* pa : only_one) {
                const std::string exit_a = passive_exit(pa, item.one);
                if (exit_a.empty()) continue;
                const PartClass kind_a = part_class_of(*pa);
                std::vector<const PcbCheckInstance*> peers_a;
                for (const PcbCheckInstance* p : parts_of(exit_a))
                    if (p != pa) peers_a.push_back(p);
                for (const PcbCheckInstance* pb : only_two) {
                    if (pb == pa || part_class_of(*pb) != kind_a) continue;
                    const std::string exit_b = passive_exit(pb, item.two);
                    if (exit_b.empty() || exit_b == exit_a) continue;
                    std::vector<const PcbCheckInstance*> peers_b;
                    for (const PcbCheckInstance* p : parts_of(exit_b))
                        if (p != pb) peers_b.push_back(p);
                    std::vector<const PcbCheckInstance*> common;
                    std::set_intersection(peers_a.begin(), peers_a.end(), peers_b.begin(), peers_b.end(),
                                          std::back_inserter(common), ref_less);
                    if (common.empty()) continue;
                    const bool hits_shared = std::any_of(common.begin(), common.end(), [&](const PcbCheckInstance* p) {
                        return std::binary_search(shared_parts.begin(), shared_parts.end(), p, ref_less);
                    });
                    if (hits_shared) continue;
                    const std::string lo = std::min(exit_a, exit_b);
                    const std::string hi = std::max(exit_a, exit_b);
                    SeriesPairContinuation cont{lo, hi, item.net_class, item.source_one, item.source_two};
                    already_paired.insert(lo);
                    already_paired.insert(hi);
                    out.push_back(cont);
                    next_frontier.push_back(std::move(cont));
                    break;
                }
            }
        }
        frontier = std::move(next_frontier);
    }
    return out;
}
void propagate_series_pair_classes(const std::vector<CircuitSheetIr>& sheets, const SheetIndex& index, PcbModel& model) {
    for (const SeriesPairContinuation& cont : series_pair_continuations(sheets, index, model)) {
        model.netclass_of[cont.one] = cont.net_class;
        model.netclass_of[cont.two] = cont.net_class;
    }
}
std::vector<std::pair<std::string, std::string>> declared_pairs(const std::vector<ProjectCircuit>& circuits) {
    std::map<std::string, std::pair<std::string, std::string>> partner;
    for (const ProjectCircuit& source : circuits)
        for (const CircuitPortIr& port : source.circuit.port_types) {
            if (!port.has_pair_with) continue;
            for (const auto& [net, other] : {std::make_pair(port.net, port.pair_with), std::make_pair(port.pair_with, port.net)}) {
                const auto [found, fresh] = partner.emplace(net, std::make_pair(other, source.name));
                if (!fresh && found->second.first != other)
                    throw ProjectError("the circuits pair " + net + " with " + found->second.first + " on sheet " + found->second.second + " and with " + other + " on sheet " + source.name);
            }
        }
    std::vector<std::pair<std::string, std::string>> pairs;
    for (const auto& [net, other] : partner)
        if (net < other.first) pairs.emplace_back(net, other.first);
    return pairs;
}
namespace {
route::RunSetup route_setup_of(const BoardPcbStage& stage) {
    route::RunSetup setup;
    setup.orders = stage.inputs.floorplan.project.route_seeds;
    for (const auto& [name, geometry] : stage.placement.model.classes) {
        if (!geometry) continue;
        const std::vector<std::string> layers = board_stackup().pair_layers(*geometry);
        if (layers.empty()) throw ProjectError("net class " + name + " has a pair geometry solved for a ground-referenced layer, and the stack-up has no such layer to route it on");
        setup.class_layers[name] = layers;
    }
    const auto& fabricator = board_fabrication().profile;
    const PcbEmitPolicy policy = pcb_emit_policy(stage.inputs.floorplan.project);
    setup.pad_vias = static_cast<double>(board_stackup().copper.size()) >= fabricator.number(fabricator_key::via_capped_layers) &&
                     std::max(policy.signal_via_drill, policy.thermal_via_drill) <= fabricator.number(fabricator_key::via_capped_diameter);
    const RailPinCurrents currents = board_pin_currents(stage);
    setup.pin_current = currents.pins;
    setup.taps = currents.taps;
    setup.references = {pcb_ground_plane_net};
    {
        const PowerPolicy& power = stage.inputs.floorplan.power;
        std::set<std::string> power_rails;
        for (const auto& [net, klass] : stage.placement.model.netclass_of)
            if (klass == policy.power_class) power_rails.insert(net);
        for (const auto& [net, number] : stage.placement.model.net_numbers) {
            (void)number;
            if (!net.empty() && net.front() == '+') power_rails.insert(net);
        }
        for (const auto& rail : power.rails) power_rails.insert(rail.first);
        for (const auto& source : power.sources) power_rails.insert(source.first);
        power_rails.erase(pcb_ground_plane_net);
        const std::set<std::string> module_rails(power.module_rails.begin(), power.module_rails.end());
        const auto mark_bulk = [&](const std::string& rail) {
            if (!rail.empty() && rail != pcb_ground_plane_net && stage.placement.model.net_numbers.count(rail) != 0)
                setup.bulk_rails.insert(rail);
        };
        if (power.inlet) {
            mark_bulk(power.inlet->rail);
            mark_bulk(power.inlet->bulk);
        }
        for (const auto& [rail, source] : power.sources)
            if (module_rails.count(rail) == 0 && source.amps >= inlet_source_min_amps.value)
                mark_bulk(rail);
        std::map<std::string, std::pair<double, double>> rail_flow;
        for (const PcbCheckInstance& inst : stage.placement.model.insts) {
            for (const auto& [pad, net] : inst.pad_nets) {
                if (net.second.empty() || power_rails.count(net.second) == 0) continue;
                const auto found = currents.pins.find(inst.ref + "." + pad);
                if (found == currents.pins.end()) continue;
                if (found->second > 0) rail_flow[net.second].first += found->second;
                else rail_flow[net.second].second += std::abs(found->second);
            }
        }
        for (const auto& [rail, flow] : rail_flow)
            if (std::max(flow.first, flow.second) >= bulk_rail_amps_floor.value)
                mark_bulk(rail);
    }
    apply_switching_and_surge_floors(stage, policy, setup);
    {
        const std::string front = board_stackup().copper.front().name;
        const std::string back = board_stackup().copper.back().name;
        std::vector<const PcbCheckInstance*> iso_insts;
        for (const PcbCheckInstance& inst : stage.placement.model.insts) {
            if (!part_fact_for(policy.isolation, inst.value, inst.footprint)) continue;
            iso_insts.push_back(&inst);
        }
        std::set<std::string> iso_line_nets;
        std::set<std::string> iso_sheets;
        for (std::size_t a = 0; a < iso_insts.size(); ++a) {
            for (std::size_t b = a + 1; b < iso_insts.size(); ++b) {
                for (const auto& [pa, na] : iso_insts[a]->pad_nets) {
                    (void)pa;
                    if (na.second.empty() || na.second == pcb_ground_plane_net) continue;
                    for (const auto& [pb, nb] : iso_insts[b]->pad_nets) {
                        (void)pb;
                        if (nb.second == na.second) {
                            iso_line_nets.insert(na.second);
                            iso_sheets.insert(iso_insts[a]->sheet);
                            iso_sheets.insert(iso_insts[b]->sheet);
                        }
                    }
                }
            }
        }
        for (const PcbCheckInstance* inst : iso_insts) {
            if (!inst->mod) continue;
            double sx = 0.0;
            double sy = 0.0;
            std::size_t count = 0;
            for (const auto& [pname, ptype, px, py, rot, pw, ph] : inst->mod->pads) {
                (void)ptype;
                (void)rot;
                (void)pw;
                (void)ph;
                const auto it = inst->pad_nets.find(pname);
                if (it != inst->pad_nets.end() && iso_line_nets.count(it->second.second) != 0) {
                    sx += px;
                    sy += py;
                    ++count;
                }
            }
            if (count == 0) continue;
            const double mx = sx / static_cast<double>(count);
            const double my = sy / static_cast<double>(count);
            const bool use_x = std::abs(mx) >= std::abs(my);
            const double sign = use_x ? mx : my;
            if (sign == 0.0) continue;
            for (const auto& [pname, ptype, px, py, rot, pw, ph] : inst->mod->pads) {
                (void)ptype;
                (void)rot;
                (void)pw;
                (void)ph;
                const double coord = use_x ? px : py;
                if ((sign > 0.0 && coord <= 0.0) || (sign < 0.0 && coord >= 0.0)) continue;
                const auto it = inst->pad_nets.find(pname);
                if (it == inst->pad_nets.end() || it->second.second.empty() || it->second.second == pcb_ground_plane_net) continue;
                iso_line_nets.insert(it->second.second);
            }
        }
        for (double pass = 0; pass < series_pair_max_hops.value; ++pass) {
            bool changed = false;
            for (const PcbCheckInstance& inst : stage.placement.model.insts) {
                if (iso_sheets.count(inst.sheet) == 0) continue;
                const PartClass cls = part_class_of(inst);
                if (cls != PartClass::resistor && cls != PartClass::capacitor) continue;
                if (inst.pad_nets.size() != static_cast<std::size_t>(two_pin_passive_pads.value)) continue;
                const auto first = inst.pad_nets.begin();
                const auto second = std::next(first);
                const std::string& n0 = first->second.second;
                const std::string& n1 = second->second.second;
                if (n0 == pcb_ground_plane_net || n1 == pcb_ground_plane_net) continue;
                if (iso_line_nets.count(n0) != 0 && !n1.empty() && iso_line_nets.insert(n1).second) changed = true;
                if (iso_line_nets.count(n1) != 0 && !n0.empty() && iso_line_nets.insert(n0).second) changed = true;
            }
            if (!changed) break;
        }
        for (const std::string& net : iso_line_nets) {
            setup.net_layers[net] = {front, back};
        }
    }
    const std::vector<CircuitSheetIr> fallback_sheets =
        stage.inputs.floorplan.sheets.empty() ? sheets_from_circuits(stage.circuits) : std::vector<CircuitSheetIr>{};
    const std::vector<CircuitSheetIr>& active_sheets =
        stage.inputs.floorplan.sheets.empty() ? fallback_sheets : stage.inputs.floorplan.sheets;
    const auto continuations = series_pair_continuations(active_sheets, stage.inputs.floorplan.sheet_index, stage.placement.model);
    std::set<std::string> bound = layout::authored_intent(stage.inputs).fast_nets;
    for (const auto& [net, name] : stage.placement.model.netclass_of)
        if (setup.class_layers.count(name) != 0) bound.insert(net);
    for (const SeriesPairContinuation& cont : continuations)
        if (setup.class_layers.count(cont.net_class) != 0) {
            bound.insert(cont.one);
            bound.insert(cont.two);
        }
    for (const std::string& net : bound)
        if (stage.placement.model.net_numbers.count(net) != 0) setup.bound.push_back(net);
    std::set<std::string> paired_nets;
    for (const auto& [one, two] : declared_pairs(stage.circuits)) {
        for (const std::string& net : {one, two})
            if (stage.placement.model.net_numbers.count(net) == 0) throw ProjectError("the circuits declare the pair " + one + " / " + two + ", and the board has no net " + net);
        setup.pairs.emplace_back(one, two);
        paired_nets.insert(one);
        paired_nets.insert(two);
    }
    for (const PairSignalSpec& pair : stage.inputs.floorplan.si_pairs) {
        const auto found = stage.placement.model.netclass_of.find(pair.net_p);
        if (found == stage.placement.model.netclass_of.end() || setup.class_layers.count(found->second) == 0 || pair.intra_pair_skew_mil <= 0) continue;
        setup.pair_skew[pair.net_p] = layout::to_nm(pair.intra_pair_skew_mm());
    }
    for (const SeriesPairContinuation& cont : continuations) {
        if (paired_nets.count(cont.one) != 0 || paired_nets.count(cont.two) != 0) continue;
        const auto c1 = stage.placement.model.netclass_of.find(cont.one);
        const auto c2 = stage.placement.model.netclass_of.find(cont.two);
        if (c1 == stage.placement.model.netclass_of.end() || c2 == stage.placement.model.netclass_of.end() ||
            c1->second != cont.net_class || c2->second != cont.net_class || setup.class_layers.count(cont.net_class) == 0)
            continue;
        setup.pairs.emplace_back(cont.one, cont.two);
        paired_nets.insert(cont.one);
        paired_nets.insert(cont.two);
        const auto skew_one = setup.pair_skew.find(cont.source_one);
        const auto skew_two = setup.pair_skew.find(cont.source_two);
        if (skew_one != setup.pair_skew.end()) setup.pair_skew.emplace(cont.one, skew_one->second);
        else if (skew_two != setup.pair_skew.end()) setup.pair_skew.emplace(cont.one, skew_two->second);
    }
    std::map<std::string, std::size_t> real_pad_count;
    for (const PcbCheckInstance& inst : stage.placement.model.insts) {
        if (inst.part_class.has_value() && *inst.part_class == PartClass::test_point) continue;
        for (const auto& [pad, net] : inst.pad_nets) {
            (void)pad;
            if (!net.second.empty()) ++real_pad_count[net.second];
        }
    }
    const auto is_routed_signal = [&](const std::string& net_name) {
        const auto found = real_pad_count.find(net_name);
        return found != real_pad_count.end() && found->second >= 2;
    };
    std::map<std::string, std::string> se_bus_name;
    std::map<std::string, double> se_bus_hz;
    std::set<std::string> se_sd_nets;
    std::set<std::string> se_candidates;
    for (const CircuitSheetIr& sheet : active_sheets)
        for (const CircuitNetIr& net : sheet.nets) {
            if (net.net_class != "port") continue;
            const CircuitPortIr p = circuit_port_type(sheet, net.name);
            if (!port_fast(p) || !p.pair_with.empty()) continue;
            if (stage.placement.model.net_numbers.count(net.name) == 0 || paired_nets.count(net.name) != 0) continue;
            if (!is_routed_signal(net.name)) continue;
            se_candidates.insert(net.name);
            if (!p.bus.empty()) se_bus_name.emplace(net.name, p.bus);
            if (p.kind == "sd_bus") se_sd_nets.insert(net.name);
            if (p.has_speed_hz && p.speed_hz > 0)
                se_bus_hz[net.name] = std::max(se_bus_hz[net.name], static_cast<double>(p.speed_hz));
        }
    std::map<std::string, std::set<std::string>> se_groups;
    std::map<std::string, double> se_group_hz;
    for (const std::string& net_name : se_candidates) {
        const auto bus_it = se_bus_name.find(net_name);
        const std::string bus = bus_it != se_bus_name.end() ? bus_it->second : std::string();
        if (bus.empty() && se_sd_nets.count(net_name) == 0) continue;
        const std::string group_name = "BUS:" + (bus.empty() ? std::string("SD") : bus);
        se_groups[group_name].insert(net_name);
        const auto hz_it = se_bus_hz.find(net_name);
        if (hz_it != se_bus_hz.end()) se_group_hz[group_name] = std::max(se_group_hz[group_name], hz_it->second);
    }
    for (const auto& [group_name, nets] : se_groups) {
        if (nets.size() < 2) continue;
        const double max_hz = se_group_hz[group_name];
        const layout::Nm tol = static_cast<layout::Nm>(max_hz >= high_freq_bus_hz.value ? high_freq_bus_tol_nm.value : sd_bus_match_tol_nm.value);
        route::BusMatchRule rule{group_name, tol, {}};
        for (const std::string& net_name : nets) rule.members.push_back({net_name});
        setup.bus_match.push_back(std::move(rule));
    }
    std::set<std::pair<std::string, std::string>> active_pairs;
    for (const auto& [one, two] : setup.pairs)
        active_pairs.emplace(std::min(one, two), std::max(one, two));
    std::map<std::string, std::set<std::pair<std::string, std::string>>> iface_pairs;
    std::map<std::string, layout::Nm> iface_tol;
    std::map<std::pair<std::string, std::string>, std::pair<std::string, layout::Nm>> source_iface;
    for (const PairSignalSpec& pair : stage.inputs.floorplan.si_pairs) {
        if (pair.interface.empty() || pair.match_tol_mil <= 0) continue;
        if (paired_nets.count(pair.net_p) == 0 || paired_nets.count(pair.net_n) == 0) continue;
        const std::pair<std::string, std::string> canon{std::min(pair.net_p, pair.net_n), std::max(pair.net_p, pair.net_n)};
        if (active_pairs.count(canon) == 0) continue;
        if (!is_routed_signal(canon.first) || !is_routed_signal(canon.second)) continue;
        const auto cp = stage.placement.model.netclass_of.find(canon.first);
        const auto cn = stage.placement.model.netclass_of.find(canon.second);
        if (cp == stage.placement.model.netclass_of.end() || cn == stage.placement.model.netclass_of.end() ||
            setup.class_layers.count(cp->second) == 0 || setup.class_layers.count(cn->second) == 0)
            continue;
        const layout::Nm tol_nm = layout::to_nm(pair.match_tol_mm());
        if (tol_nm <= 0) continue;
        iface_pairs[pair.interface].insert(canon);
        const auto [it, fresh] = iface_tol.emplace(pair.interface, tol_nm);
        if (!fresh) it->second = std::min(it->second, tol_nm);
        source_iface.emplace(canon, std::make_pair(pair.interface, tol_nm));
    }
    for (const auto& [iface, members] : iface_pairs) {
        if (members.size() < 2) continue;
        route::BusMatchRule rule{"PAIR_BUS:" + iface, iface_tol.at(iface), {}};
        for (const auto& [lo, hi] : members) rule.members.push_back({lo, hi});
        setup.bus_match.push_back(std::move(rule));
    }
    std::map<std::pair<std::string, std::string>, std::size_t> cont_hop_of;
    std::map<std::pair<std::string, std::size_t>, std::set<std::pair<std::string, std::string>>> cont_groups;
    std::map<std::pair<std::string, std::size_t>, layout::Nm> cont_tols;
    for (const SeriesPairContinuation& cont : continuations) {
        const std::pair<std::string, std::string> canon{std::min(cont.one, cont.two), std::max(cont.one, cont.two)};
        if (active_pairs.count(canon) == 0) continue;
        if (!is_routed_signal(canon.first) || !is_routed_signal(canon.second)) continue;
        const std::pair<std::string, std::string> src{std::min(cont.source_one, cont.source_two), std::max(cont.source_one, cont.source_two)};
        const auto found = source_iface.find(src);
        if (found == source_iface.end()) continue;
        const std::size_t hop = cont_hop_of[src]++;
        const std::pair<std::string, std::size_t> key{found->second.first, hop};
        cont_groups[key].insert(canon);
        const auto [it, fresh] = cont_tols.emplace(key, found->second.second);
        if (!fresh) it->second = std::min(it->second, found->second.second);
    }
    for (const auto& [key, members] : cont_groups) {
        if (members.size() < 2) continue;
        const std::string suffix = key.second == 0 ? std::string("_CONT") : ("_CONT" + std::to_string(key.second + 1));
        route::BusMatchRule rule{"PAIR_BUS:" + key.first + suffix, cont_tols.at(key), {}};
        for (const auto& [lo, hi] : members) rule.members.push_back({lo, hi});
        setup.bus_match.push_back(std::move(rule));
    }
    return setup;
}
}
std::string board_route_setup(const BoardPcbStage& stage) { return route::setup_text(route_setup_of(stage)); }
namespace {
struct PlannedVerdict {
    std::string board, project, setup;
    route::Readiness ready;
};
std::mutex planned_mutex;
std::list<PlannedVerdict> planned_verdicts;
struct PublishedBoardDir {
    std::string board;
    std::filesystem::path directory;
};
std::list<PublishedBoardDir> published_dirs;
void keep_published_dir(const std::string& board, const std::filesystem::path& directory) {
    const std::lock_guard<std::mutex> lock(planned_mutex);
    for (PublishedBoardDir& row : published_dirs) {
        if (row.board == board) {
            row.directory = directory;
            return;
        }
    }
    published_dirs.push_back({board, directory});
}
std::optional<std::filesystem::path> find_published_dir(const std::string& board) {
    const std::lock_guard<std::mutex> lock(planned_mutex);
    for (const PublishedBoardDir& row : published_dirs)
        if (row.board == board) return row.directory;
    return std::nullopt;
}
void keep_verdict(const std::string& board, const std::string& project, const std::string& setup, const route::Readiness& ready) {
    const std::lock_guard<std::mutex> lock(planned_mutex);
    for (const PlannedVerdict& known : planned_verdicts)
        if (known.board == board && known.project == project && known.setup == setup) return;
    planned_verdicts.push_back({board, project, setup, ready});
}
std::optional<route::Readiness> planned_verdict(const std::string& board, const std::string& project, const std::string& setup) {
    const std::lock_guard<std::mutex> lock(planned_mutex);
    for (const PlannedVerdict& known : planned_verdicts)
        if (known.board == board && known.project == project && known.setup == setup) return known.ready;
    return std::nullopt;
}
}
RoutedBoardFiles route_board_files(const BoardPcbStage& stage, const std::string& board_text, const std::string& project_text) {
    const route::RunSetup setup = route_setup_of(stage);
    const JsonNode project = parse_json_text(project_text);
    const std::optional<route::Readiness> planned = planned_verdict(board_text, project_text, route::setup_text(setup));
    route::Readiness ready = planned ? *planned : route::route_ready(board_text, project, setup);
    if (planned) ready.report = "ROUTE READY verdict reached when the power plan accepted this exact board text, with this project and route setup; the board was not judged again\n" + ready.report;
    if (!ready.ready())
        return {board_text, ready.report, route::setup_text(setup), "not route ready, " + std::to_string(ready.findings()) + " findings (reports/route_ready.txt)", false, false, ready.report, true, {}};
    route::RunSetup route_setup = setup;
    if (!ready.pairs_checkpoint_path.empty() && route_setup.checkpoint_in.empty())
        route_setup.checkpoint_in = ready.pairs_checkpoint_path;
    route::RoutedBoard routed = route::route_board(board_text, project, route_setup);
    bool dfm_ok = true;
    std::string dfm_report;
    if (!routed.board_text.empty()) {
        const PcbEmitPolicy policy = pcb_emit_policy(stage.inputs.floorplan.project);
        routed.board_text =
            pcb_emission::refresh_routed_silkscreen(stage.placement.model, policy, routed.board_text);
        try {
            PcbDfmPolicy dfm_policy;
            if (policy.drc_floors) {
                dfm_policy.silk_clearance_mm = policy.drc_floors->silk_clearance;
            }
            const PcbDfmAuditResult dfm = check_pcb_dfm(sexpr_loads(routed.board_text), dfm_policy);
            dfm_ok = dfm.ok;
            dfm_report = format_pcb_dfm_report(dfm);
        } catch (const std::bad_alloc&) {
            throw;
        } catch (const std::exception& error) {
            dfm_ok = false;
            dfm_report = std::string("MICROSCOPIC DFM AUDIT: FAIL\n  ERROR: ") + error.what() + "\n";
        }
        routed.report += "\n" + dfm_report;
        if (const auto dir = find_published_dir(board_text)) {
            const auto reports_dir = *dir / "reports";
            std::filesystem::create_directories(reports_dir);
            write_atomic_file((reports_dir / "dfm_audit.txt").string(),
                              {dfm_report.begin(), dfm_report.end()});
        }
    }
    return {std::move(routed.board_text), std::move(routed.report), route::setup_text(setup), std::move(routed.left), routed.complete, true, ready.report, dfm_ok, std::move(dfm_report)};
}
PouredBoard pour_power_layers(const BoardPcbStage& stage, const std::string& project_text, const PcbEmitPolicy& policy, std::size_t power_seeds, std::size_t threads) {
    if (power_seeds == 0) throw ProjectError("power layer: at least one power seed must be planned");
    PouredBoard out{stage.emission.pcb, {}, {}};
    out.plane.asked = power_seeds;
    if (std::none_of(board_stackup().copper.begin(), board_stackup().copper.end(), [](const CopperLayer& layer) { return layer.role == CopperRole::power; })) {
        out.plane.outcome = "the stack-up has no power layer";
        return out;
    }
    const RailPinCurrents currents = board_pin_currents(stage);
    std::vector<std::string> layers;
    for (const CopperLayer& layer : board_stackup().copper)
        if (layer.role == CopperRole::power) layers.push_back(layer.name);
    route::RailPours pours = route::pour_rails(out.board_text, parse_json_text(project_text), layers, policy.power_class, route_setup_of(stage), power_seeds, threads);
    if (pours.ready) keep_verdict(pours.board_text, project_text, route::setup_text(route_setup_of(stage)), *pours.ready);
    out.board_text = std::move(pours.board_text);
    out.report += pours.report;
    out.plane = {true, pours.ample, pours.power_seed, pours.tried, pours.asked, layout::to_mm(pours.missing), pours.outcome};
    out.report += currents.report;
    return out;
}
PourMemo::PourMemo(std::size_t power_seeds, std::size_t threads) : seeds_(power_seeds), threads_(threads) {
    if (threads == 0) throw ProjectError("power layer: at least one thread must plan the power seeds");
    if (power_seeds == 0) throw ProjectError("power layer: at least one power seed must be planned");
}
const PouredBoard& PourMemo::pour(const BoardPcbStage& stage, const std::string& project_text, const PcbEmitPolicy& policy) {
    for (const Row& row : rows_)
        if (row.board == stage.emission.pcb && row.project == project_text) return row.poured;
    rows_.push_back({stage.emission.pcb, project_text, pour_power_layers(stage, project_text, policy, seeds_, threads_)});
    return rows_.back().poured;
}
LayoutSeedChoice choose_layout_seed(const std::vector<std::size_t>& order, const std::function<PlaneChoice(std::size_t)>& plan) {
    if (order.empty()) throw ProjectError("power layer: no layout seed passed layout, so none has a power plane to judge");
    LayoutSeedChoice out;
    out.chosen = order.front();
    for (const std::size_t seed : order) {
        out.planned.push_back(seed);
        if (!plan(seed).ample) continue;
        out.chosen = seed;
        out.ample = true;
        break;
    }
    return out;
}
std::string board_project_text(const BoardPcbStage& stage, const std::filesystem::path& directory, QuantizationCounts* counts) {
    if (directory.empty()) throw ProjectError("PCB stage requires an output directory");
    const auto project_path = directory / board_file_name(stage.inputs.floorplan.project.file_stem, BoardFileKind::Project);
    std::optional<PcbProjectDocument> existing;
    if (std::filesystem::exists(project_path)) existing = read_pcb_project(project_path);
    return render_pcb_project(stage.placement.model, project_path.filename().string(), existing ? &*existing : nullptr, pcb_emit_policy(stage.inputs.floorplan.project), counts);
}
PouredBoard publish_board_pcb(const BoardPcbStage& stage, const std::filesystem::path& directory, PourMemo& pours,
                              QuantizationCounts* counts) {
    if (directory.empty()) throw ProjectError("PCB stage requires an output directory");
    const auto policy = pcb_emit_policy(stage.inputs.floorplan.project);
    const auto& stem = stage.inputs.floorplan.project.file_stem;
    const auto project = board_project_text(stage, directory, counts);
    const auto rules = render_pcb_design_rules(stage.placement.model, policy);
    const auto publish = [&](const std::string& name, const std::string& text) {
        write_atomic_file((directory / name).string(), {text.begin(), text.end()});
    };
    const PouredBoard poured = pours.pour(stage, project, policy);
    keep_published_dir(poured.board_text, directory);
    publish(board_file_name(stem, BoardFileKind::Pcb), poured.board_text);
    if (!poured.report.empty()) publish("reports/power_layer.txt", poured.report);
    publish(board_file_name(stem, BoardFileKind::Project), project);
    publish(board_file_name(stem, BoardFileKind::ProjectRules),
            land_spacing_kicad_rules(judge_land_spacing(PcbCheckInput(stage.placement.model))));
    publish("manufacturing/" + board_file_name(stem, BoardFileKind::DesignRules), rules);
    // Preserve the emitter's evidence in both pcb-stage and full board builds.
    // A fallback count alone does not identify the affected thermal geometry.
    std::string diagnostics = "PCB emission diagnostics (not a qualification verdict)\n";
    for (const auto& message : stage.emission.diagnostics) diagnostics += message + '\n';
    publish("reports/pcb_emission.txt", diagnostics);
    write_floorplan_documents(stage.placement.floorplan.documents, directory / "docs");
    return poured;
}
}
