#include "schgen/board_pcb.hpp"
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
[[maybe_unused]] constexpr std::array board_pcb_registry{sw_min_current_a, surge_tvs_min_current_a,
                                                         surge_tvs_min_pad_area_mm2, esd_series_max_pins};

struct PairContinuation {
    std::string one, two, net_class, source_one, source_two;
};

std::vector<std::string> instance_pads_on(const PcbCheckInstance& part, const std::string& net_name) {
    std::vector<std::string> pads;
    for (const auto& [pad, net] : part.pad_nets)
        if (net.second == net_name) pads.push_back(pad);
    return pads;
}

std::vector<PairContinuation> series_pair_continuations(const std::vector<ProjectCircuit>& circuits,
                                                        const SheetIndex& index, const PcbModel& model) {
    const auto base_pairs = declared_pairs(circuits);
    std::set<std::string> already_paired;
    for (const auto& [a, b] : base_pairs) {
        already_paired.insert(a);
        already_paired.insert(b);
    }
    std::map<std::string, std::int64_t> band_of;
    for (const auto& [sheet, band] : index) band_of.emplace(sheet, band);
    std::map<std::string, const PcbCheckInstance*> by_ref;
    std::map<std::string, std::size_t> board_net_pads;
    for (const PcbCheckInstance& inst : model.insts) {
        by_ref.emplace(inst.ref, &inst);
        for (const auto& [pad, net] : inst.pad_nets) {
            (void)pad;
            if (!net.second.empty()) ++board_net_pads[net.second];
        }
    }
    std::vector<PairContinuation> out;
    for (const ProjectCircuit& source : circuits) {
        const auto band_it = band_of.find(source.name);
        const auto board_part = [&](const std::string& ref) -> const PcbCheckInstance* {
            const std::string renamed = band_it != band_of.end() ? board_renamed_ref(ref, band_it->second, source.name) : ref;
            const auto found = by_ref.find(renamed);
            return found == by_ref.end() ? nullptr : found->second;
        };
        const auto board_net = [&](const std::string& ref, const std::string& pad) -> std::string {
            const PcbCheckInstance* inst = board_part(ref);
            if (!inst) return {};
            const auto found = inst->pad_nets.find(pad);
            return found == inst->pad_nets.end() ? std::string() : found->second.second;
        };
        const auto is_connector = [&](const std::string& ref) {
            const PcbCheckInstance* inst = board_part(ref);
            if (!inst) return false;
            const PartClass kind = part_class_of(*inst);
            return kind == PartClass::connector || kind == PartClass::header;
        };
        std::map<std::string, const CircuitNetIr*> sheet_nets;
        std::map<std::string, std::vector<std::pair<std::string, std::string>>> part_pins;
        for (const CircuitNetIr& net : source.circuit.nets) {
            sheet_nets.emplace(net.name, &net);
            for (const CircuitPinRefIr& pin : net.pins) part_pins[pin.ref].emplace_back(pin.pin, net.name);
        }
        std::set<std::string> protected_parts;
        for (const CircuitServiceIr& service : source.circuit.layout.serves)
            if (service.role == "protect") protected_parts.insert(service.part);
        std::set<std::string> typed_single_ports;
        for (const CircuitPortIr& port : source.circuit.port_types)
            if (!port.has_pair_with) typed_single_ports.insert(port.net);
        const auto connector_of = [&](const CircuitNetIr& net) -> std::string {
            for (const CircuitPinRefIr& pin : net.pins)
                if (is_connector(pin.ref)) return pin.ref;
            return {};
        };
        const auto valid_continuation = [&](const CircuitNetIr& net, const std::string& bname) {
            if (bname.empty() || bname == pcb_ground_plane_net || bname.front() == '+') return false;
            if (net.net_class == "power" || net.net_class == "ground") return false;
            if (already_paired.count(bname) != 0 || typed_single_ports.count(net.name) != 0) return false;
            if (model.net_numbers.count(bname) == 0) return false;
            const auto count = board_net_pads.find(bname);
            return count != board_net_pads.end() && count->second >= 2;
        };
        for (const auto& [one, two] : base_pairs) {
            const auto it_one = sheet_nets.find(one);
            const auto it_two = sheet_nets.find(two);
            if (it_one == sheet_nets.end() || it_two == sheet_nets.end()) continue;
            const auto cls_one = model.netclass_of.find(one);
            const auto cls_two = model.netclass_of.find(two);
            if (cls_one == model.netclass_of.end() || cls_two == model.netclass_of.end() || cls_one->second != cls_two->second) continue;
            const auto geom = model.classes.find(cls_one->second);
            if (geom == model.classes.end() || !geom->second) continue;
            if (!connector_of(*it_one->second).empty() || !connector_of(*it_two->second).empty()) continue;
            std::set<std::string> parts_one, parts_two;
            for (const CircuitPinRefIr& pin : it_one->second->pins) parts_one.insert(pin.ref);
            for (const CircuitPinRefIr& pin : it_two->second->pins) parts_two.insert(pin.ref);
            bool matched = false;
            for (const std::string& shared : parts_one) {
                if (parts_two.count(shared) == 0 || is_connector(shared)) continue;
                const auto pins_it = part_pins.find(shared);
                if (pins_it == part_pins.end()) continue;
                if (protected_parts.count(shared) == 0 && pins_it->second.size() > static_cast<std::size_t>(esd_series_max_pins.value)) continue;
                std::map<std::string, std::string> candidate_conn;
                for (const auto& [pad, net_name] : pins_it->second) {
                    if (net_name == one || net_name == two) continue;
                    const auto nit = sheet_nets.find(net_name);
                    if (nit == sheet_nets.end()) continue;
                    const std::string conn = connector_of(*nit->second);
                    if (conn.empty()) continue;
                    const std::string bname = board_net(shared, pad);
                    if (!valid_continuation(*nit->second, bname)) continue;
                    candidate_conn.emplace(bname, conn);
                }
                if (candidate_conn.size() == 2) {
                    const auto first = candidate_conn.begin();
                    const auto second = std::next(first);
                    if (first->second == second->second) {
                        out.push_back({first->first, second->first, cls_one->second, one, two});
                        already_paired.insert(first->first);
                        already_paired.insert(second->first);
                        matched = true;
                        break;
                    }
                }
            }
            if (matched) continue;
            const auto passive_exit = [&](const std::string& part_ref, const std::string& entry_net) -> std::pair<std::string, std::string> {
                const PcbCheckInstance* inst = board_part(part_ref);
                if (!inst) return {};
                const PartClass kind = part_class_of(*inst);
                if (kind != PartClass::capacitor && kind != PartClass::resistor) return {};
                const auto pins_it = part_pins.find(part_ref);
                if (pins_it == part_pins.end() || pins_it->second.size() != 2) return {};
                for (const auto& [pad, net_name] : pins_it->second) {
                    if (net_name == entry_net) continue;
                    const auto nit = sheet_nets.find(net_name);
                    if (nit == sheet_nets.end()) return {};
                    const std::string conn = connector_of(*nit->second);
                    const std::string bname = board_net(part_ref, pad);
                    if (!conn.empty() && valid_continuation(*nit->second, bname)) return {bname, conn};
                }
                return {};
            };
            for (const std::string& pa : parts_one) {
                if (parts_two.count(pa) != 0) continue;
                const auto exit_a = passive_exit(pa, one);
                if (exit_a.first.empty()) continue;
                const PartClass kind_a = part_class_of(*board_part(pa));
                for (const std::string& pb : parts_two) {
                    if (pb == pa || parts_one.count(pb) != 0) continue;
                    const PcbCheckInstance* inst_b = board_part(pb);
                    if (!inst_b || part_class_of(*inst_b) != kind_a) continue;
                    const auto exit_b = passive_exit(pb, two);
                    if (exit_b.first.empty() || exit_b.first == exit_a.first || exit_b.second != exit_a.second) continue;
                    out.push_back({std::min(exit_a.first, exit_b.first), std::max(exit_a.first, exit_b.first), cls_one->second, one, two});
                    already_paired.insert(exit_a.first);
                    already_paired.insert(exit_b.first);
                    matched = true;
                    break;
                }
                if (matched) break;
            }
        }
    }
    return out;
}

void propagate_series_pair_classes(const std::vector<ProjectCircuit>& circuits, const SheetIndex& index, PcbModel& model) {
    for (const PairContinuation& cont : series_pair_continuations(circuits, index, model)) {
        model.netclass_of[cont.one] = cont.net_class;
        model.netclass_of[cont.two] = cont.net_class;
    }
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
                    setup.pin_current[ic.ref + "." + pad] = target / static_cast<double>(reg_pads.size());
                for (const std::string& pad : coil_pads)
                    setup.pin_current[coil.ref + "." + pad] = -target / static_cast<double>(coil_pads.size());
            }
        }
    }
    for (const PcbCheckInstance& part : stage.placement.model.insts) {
        if (part_class_of(part) != PartClass::diode || !part.mod) continue;
        const std::vector<std::string> gnd_pads = instance_pads_on(part, pcb_ground_plane_net);
        if (gnd_pads.empty()) continue;
        bool has_power = false;
        for (const auto& [pad, net] : part.pad_nets) {
            (void)pad;
            if (power_rails.count(net.second) != 0) has_power = true;
        }
        if (!has_power) continue;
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
    propagate_series_pair_classes(out.circuits, out.inputs.floorplan.sheet_index, out.placement.model);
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
    return rail_pin_currents(model.insts, analyze_power(circuits, inputs.floorplan.power), inputs.floorplan.sheet_index, pcb_ground_plane_net);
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
    std::vector<std::string> faces;
    for (const bool rear : {false, true})
        if (board_stackup().ground_referenced(rear)) faces.push_back(rear ? board_stackup().copper.back().name : board_stackup().copper.front().name);
    for (const auto& [name, geometry] : stage.placement.model.classes) {
        if (!geometry) continue;
        if (faces.empty()) throw ProjectError("net class " + name + " has a pair geometry solved for an outer layer over ground, and the stack-up has no such layer to route it on");
        setup.class_layers[name] = faces;
    }
    const auto& fabricator = board_fabrication().profile;
    const PcbEmitPolicy policy = pcb_emit_policy(stage.inputs.floorplan.project);
    setup.pad_vias = static_cast<double>(board_stackup().copper.size()) >= fabricator.number(fabricator_key::via_capped_layers) &&
                     std::max(policy.signal_via_drill, policy.thermal_via_drill) <= fabricator.number(fabricator_key::via_capped_diameter);
    const RailPinCurrents currents = board_pin_currents(stage);
    setup.pin_current = currents.pins;
    setup.taps = currents.taps;
    setup.references = {pcb_ground_plane_net};
    apply_switching_and_surge_floors(stage, policy, setup);
    const auto continuations = series_pair_continuations(stage.circuits, stage.inputs.floorplan.sheet_index, stage.placement.model);
    std::set<std::string> bound = layout::authored_intent(stage.inputs).fast_nets;
    for (const auto& [net, name] : stage.placement.model.netclass_of)
        if (setup.class_layers.count(name) != 0) bound.insert(net);
    for (const PairContinuation& cont : continuations)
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
    for (const PairContinuation& cont : continuations) {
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
        return {board_text, ready.report, route::setup_text(setup), "not route ready, " + std::to_string(ready.findings()) + " findings (reports/route_ready.txt)", false, false, ready.report};
    route::RoutedBoard routed = route::route_board(board_text, project, setup);
    return {std::move(routed.board_text), std::move(routed.report), route::setup_text(setup), std::move(routed.left), routed.complete, true, ready.report};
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
