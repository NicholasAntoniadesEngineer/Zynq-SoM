#include "schgen/board_pcb.hpp"
#include "schgen/board_power.hpp"
#include "schgen/board_schematic.hpp"
#include "schgen/rail_currents.hpp"
#include "schgen/repo_paths.hpp"
#include "schgen/route_bridge.hpp"
#include "schgen/run_config.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {
using namespace schgen;
namespace fs = std::filesystem;

constexpr double input_volts = 20.0, target_volts = 5.0, fixed_volts = 1.8, feedback_vref = 1.0, battery_volts = 16.8;
constexpr double top_ohms = 40200.0, bottom_ohms = 10000.0, mutated_top_ohms = 33000.0;
constexpr double esc_amps = 5.0, bias_amps = 0.01, chain_amps = esc_amps + bias_amps, pack_volts = 25.2, pack_min_volts = 9.0;
constexpr double logic_amps = 1.0, side_amps = 0.5, near_amps = 0.2, tie_amps = 0.3, usb_volts = 20.0, low_volts = 8.0;
constexpr double buck_amps = 1.0, buck_min_volts = 8.0;
constexpr std::int32_t battery_band = 3;
const char* const fet_symbol = "Transistor_FET:Q_NMOS_GSD";
const char* const pack_source = R"({"rail": "+BAT", "volts": 25.2, "volts_min": 9.0, "amps": 30, "basis": "6S pack, 3S floor"})";
std::size_t checks = 0;

void require(bool condition, const std::string& why) { ++checks; if (!condition) throw std::runtime_error(why); }

template <class F> std::string failure(F&& action) {
    try { action(); } catch (const std::exception& e) { return e.what(); }
    return {};
}

BoardPower power_of(const std::string& text) { return parse_board_power(parse_json_text(text, "fixture"), "fixture board"); }

CircuitPartIr part(const std::string& ref, const std::string& lib_id, const std::string& value) {
    CircuitPartIr p;
    p.ref = ref;
    p.lib_id = lib_id;
    p.value = value;
    return p;
}

CircuitNetIr net(const std::string& name, const std::string& klass, std::vector<CircuitPinRefIr> pins) {
    CircuitNetIr n;
    n.name = name;
    n.net_class = klass;
    n.pins = std::move(pins);
    return n;
}

CircuitSheetIr buck_sheet(const std::string& top) {
    CircuitSheetIr c;
    c.name = "buck";
    c.parts = {part("U1", "LM61460AANRJRR:LM61460AANRJRR", "LM61460AANRJRR"), part("L1", "Device:L", "2.2uH"),
               part("R1", "Device:R", top), part("R2", "Device:R", "10k")};
    c.nets = {net("+VIN_T", "power", {{"U1", "8"}}), net("SW_T", "signal", {{"U1", "10"}, {"L1", "1"}}),
              net("+VOUT_T", "power", {{"L1", "2"}, {"R1", "1"}}), net("FB_T", "signal", {{"U1", "4"}, {"R1", "2"}, {"R2", "1"}}),
              net("GND", "ground", {{"R2", "2"}})};
    return c;
}

CircuitSheetIr battery_sheet() {
    CircuitSheetIr c;
    c.name = "battery";
    c.parts = {part("J1", "XT60PW-M:XT60PW-M", "XT60"), part("F1", "Device:R", "fuse"), part("Q1", fet_symbol, "Q"),
               part("Q2", fet_symbol, "Q"), part("RS1", "Device:R", "5m"), part("U1", "INA237AIDGSR:INA237AIDGSR", "INA237"),
               part("D1", "Device:LED", "red"), part("J2", "XT60PW-M:XT60PW-M", "XT60")};
    c.nets = {net("+OUT", "power", {{"RS1", "2"}, {"U1", "1"}, {"D1", "1"}, {"J2", "1"}}),
              net("+PROT", "power", {{"Q2", "3"}, {"RS1", "1"}, {"U1", "2"}}),
              net("+MID", "power", {{"Q1", "3"}, {"Q2", "2"}}),
              net("+BAT_F", "power", {{"F1", "2"}, {"Q1", "2"}}),
              net("+BAT", "power", {{"J1", "1"}, {"F1", "1"}}),
              net("GATE1", "signal", {{"Q1", "1"}}), net("GATE2", "signal", {{"Q2", "1"}}),
              net("GND", "ground", {{"J1", "2"}, {"J2", "2"}, {"D1", "2"}, {"U1", "3"}})};
    c.loads = {{"+OUT", esc_amps, "ESC", std::string("J2")}, {"+OUT", bias_amps, "rail-live LED", std::nullopt}};
    return c;
}

CircuitSheetIr or_sheet() {
    CircuitSheetIr c;
    c.name = "logic";
    c.parts = {part("QA", fet_symbol, "Q"), part("QB", fet_symbol, "Q"), part("R9", "Device:R", "0R")};
    c.nets = {net("+VIN", "power", {{"QA", "3"}, {"QB", "3"}}), net("+VA", "power", {{"QA", "2"}, {"R9", "1"}}),
              net("+VB", "power", {{"QB", "2"}}), net("+DEAD", "power", {{"R9", "2"}}),
              net("GA", "signal", {{"QA", "1"}}), net("GB", "signal", {{"QB", "1"}})};
    c.loads = {{"+VIN", logic_amps, "logic", std::nullopt}, {"+VB", side_amps, "side", std::nullopt}, {"+VA", near_amps, "near", std::nullopt}};
    return c;
}

const PowerBridge* bridge_of(const PowerCheckResult& power, const std::string& ref) {
    const auto found = std::find_if(power.bridges.begin(), power.bridges.end(), [&](const PowerBridge& b) { return b.ref == ref; });
    return found == power.bridges.end() ? nullptr : &*found;
}

double total_of(const PowerCheckResult& power, const std::string& rail) {
    const auto found = std::find_if(power.rails.begin(), power.rails.end(), [&](const auto& entry) { return entry.first == rail; });
    if (found == power.rails.end()) throw std::runtime_error("no total for " + rail);
    return found->second;
}

bool flows(const PowerCheckResult& power, const std::string& ref, const std::string& from, const std::string& to) {
    const PowerBridge* b = bridge_of(power, ref);
    return b && b->from == from && b->to == to;
}

bool has_text(const std::vector<std::string>& lines, const std::string& text) {
    return std::any_of(lines.begin(), lines.end(), [&](const std::string& line) { return line.find(text) != std::string::npos; });
}

void series_transistors() {
    const ModuleDefinition module;
    const std::vector<ProjectCircuit> sheets{{"battery", {}, battery_sheet()}};
    const auto policy = explicit_power_policy(power_of(std::string(R"({"sources": [)") + pack_source + R"(], "rails": [], "inlet": null})"), module);
    const auto detected = detect_power_regulators(sheets, policy);
    require(detected.bridges.size() == 4 && bridge_of(detected, "Q1") && bridge_of(detected, "Q2") && !bridge_of(detected, "U1"),
            "a transistor on two rails is a series bridge; an IC on two rails is not");
    require(bridge_of(detected, "Q1")->from == "+MID" && bridge_of(detected, "F1")->from == "+BAT_F", "detection keeps the net order");
    CircuitSheetIr odd;
    odd.name = "odd";
    odd.parts = {part("Q3", fet_symbol, "Q"), part("Q4", fet_symbol, "Q")};
    odd.nets = {net("+X3", "power", {{"Q3", "1"}}), net("+Y3", "power", {{"Q3", "2"}}), net("+Z3", "power", {{"Q3", "3"}}),
                net("+Z4", "power", {{"Q4", "3"}}), net("GATE4", "signal", {{"Q4", "1"}}), net("GND", "ground", {{"Q4", "2"}})};
    require(detect_power_regulators({{"odd", {}, odd}}, policy).bridges.empty(), "a transistor on three rails or on one rail is no bridge");
    CircuitSheetIr unknown;
    unknown.name = "unknown";
    unknown.parts = {part("Q5", "Nowhere:FET", "Q")};
    unknown.nets = {net("+U1", "power", {{"Q5", "2"}}), net("+U2", "power", {{"Q5", "3"}}), net("GU", "signal", {{"Q5", "1"}})};
    const auto classless = failure([&] { detect_power_regulators({{"unknown", {}, unknown}}, policy); });
    require(classless.find("Nowhere:FET") != std::string::npos && classless.find("no class") != std::string::npos,
            "a part on two rails whose symbol has no class refuses: " + classless);

    const auto& facts = default_part_facts();
    const auto bare = failure([&] { board_power_policy(power_of(std::string(R"({"sources": [)") + pack_source + R"(], "rails": [], "inlet": null})"), module, {}, {}, sheets, facts); });
    require(bare.find("+MID") != std::string::npos && bare.find("+PROT") != std::string::npos && bare.find("+BAT_F") == std::string::npos,
            "a transistor passes no voltage, a fuse resistor does: " + bare);
    CircuitSheetIr ored = or_sheet();
    const auto or_power = power_of(R"({"sources": [{"rail": "+VA", "volts": 20, "amps": 3, "basis": "PD"}, {"rail": "+VB", "volts": 8, "amps": 3, "basis": "pre-regulator"}],
        "rails": [{"rail": "+VIN", "volts": 20, "basis": "OR output, worst case"}], "inlet": null})");
    const auto or_policy = board_power_policy(or_power, module, {}, {}, {{"logic", {}, ored}}, facts);
    require(rail_volts("+VIN", or_policy) == usb_volts && rail_volts("+DEAD", or_policy) == usb_volts && rail_volts("+VB", or_policy) == low_volts,
            "an OR of 20 V and 8 V into one stated rail is not two voltages");
}

void chain_direction() {
    const ModuleDefinition module;
    const std::vector<ProjectCircuit> sheets{{"battery", {}, battery_sheet()}};
    const auto policy = explicit_power_policy(power_of(std::string(R"({"sources": [)") + pack_source + R"(], "rails": [], "inlet": null})"), module);
    const auto power = analyze_power(sheets, policy);
    require(power.ok() && power.findings.empty() && power.warnings.empty(), "the battery chain resolves with no finding");
    require(flows(power, "F1", "+BAT", "+BAT_F") && flows(power, "Q1", "+BAT_F", "+MID") && flows(power, "Q2", "+MID", "+PROT") &&
                flows(power, "RS1", "+PROT", "+OUT"),
            "every bridge of the chain is rewritten upstream to downstream");
    for (const auto* rail : {"+OUT", "+PROT", "+MID", "+BAT_F", "+BAT"})
        require(total_of(power, rail) == chain_amps, std::string("the whole draw reaches ") + rail);
    require(power.source_load.size() == 1 && power.source_load.front().second == chain_amps, "the source sees the chain draw");

    const auto or_policy = explicit_power_policy(power_of(R"({"sources": [{"rail": "+VA", "volts": 20, "amps": 3, "basis": "PD"}, {"rail": "+VB", "volts": 8, "amps": 3, "basis": "pre-regulator"}],
        "rails": [{"rail": "+VIN", "volts": 20, "basis": "OR output"}], "inlet": null})"), module);
    const auto ored = analyze_power({{"logic", {}, or_sheet()}}, or_policy);
    require(flows(ored, "QA", "+VA", "+VIN") && flows(ored, "QB", "+VB", "+VIN"), "each OR transistor flows from its own input into the shared rail");
    require(flows(ored, "R9", "+VA", "+DEAD") && total_of(ored, "+DEAD") == 0, "a dead-end rail hangs below its fed rail and carries nothing");
    require(total_of(ored, "+VIN") == logic_amps && total_of(ored, "+VA") == near_amps + logic_amps && total_of(ored, "+VB") == side_amps + logic_amps,
            "each OR input carries the whole OR rail, worst case for that source alone");
    require(ored.findings.empty(), "the OR resolves with no finding");

    CircuitSheetIr tie;
    tie.name = "tie";
    tie.parts = {part("R5", "Device:R", "0R")};
    tie.nets = {net("+P1", "power", {{"R5", "1"}}), net("+P2", "power", {{"R5", "2"}})};
    tie.loads = {{"+P1", near_amps, "a", std::nullopt}, {"+P2", tie_amps, "b", std::nullopt}};
    const auto open = analyze_power({{"tie", {}, tie}}, explicit_power_policy(power_of(R"({"sources": [], "rails": [], "inlet": null})"), module));
    require(open.bridges.empty() && total_of(open, "+P1") == near_amps && total_of(open, "+P2") == tie_amps, "an unresolved bridge carries no booked current");
    require(has_text(open.findings, "BRIDGE DIRECTION UNRESOLVED: tie:R5 joins +P1 and +P2: both rails carry load and neither is fed"),
            "an unresolved bridge is a finding naming the part and its rails");
    const auto both = analyze_power({{"tie", {}, tie}}, explicit_power_policy(power_of(R"({"sources": [{"rail": "+P1", "volts": 5, "amps": 1, "basis": "a"}, {"rail": "+P2", "volts": 5, "amps": 1, "basis": "b"}], "rails": [], "inlet": null})"), module));
    require(both.bridges.empty() && has_text(both.findings, "both rails carry load and both are fed"), "two fed, loaded rails tied together are never guessed");
    const auto restored = power_result_from_json(power_result_json(power));
    require(restored.bridges.size() == power.bridges.size() && restored.bridges.front().from == power.bridges.front().from, "directed bridges survive transport");
}

void draw_at_part() {
    const ModuleDefinition module;
    const CircuitSheetIr battery = battery_sheet();
    const auto policy = explicit_power_policy(power_of(std::string(R"({"sources": [)") + pack_source + R"(], "rails": [], "inlet": null})"), module);
    const auto power = analyze_power({{"battery", {}, battery}}, policy);
    const auto* draws = &power.draws.front().second;
    require(power.draws.size() == 1 && draws->size() == 2 && draws->front().at == std::optional<std::string>("J2") && !draws->back().at,
            "a draw keeps the part it stands at");
    const auto restored = power_result_from_json(power_result_json(power));
    require(restored.draws.front().second.front().at == std::optional<std::string>("J2") && !restored.draws.front().second.back().at, "the part survives transport");
    require(power_report(power, "fixture", policy).find("ESC [at J2]") != std::string::npos, "the report names the part a draw stands at");
    const auto name = [](const std::string& ref) { return board_renamed_ref(ref, battery_band, "battery"); };
    std::vector<PcbCheckInstance> parts;
    const auto add = [&](const std::string& ref, PartClass klass, const std::vector<std::pair<std::string, std::string>>& pads) {
        PcbCheckInstance p;
        p.ref = name(ref);
        p.sheet = "battery";
        p.part_class = klass;
        for (const auto& [pad, rail] : pads) p.pad_nets[pad] = {1, rail};
        parts.push_back(p);
    };
    add("J1", PartClass::connector, {{"1", "+BAT"}, {"2", "GND"}});
    add("F1", PartClass::resistor, {{"1", "+BAT"}, {"2", "+BAT_F"}});
    add("Q1", PartClass::transistor, {{"1", "GATE1"}, {"2", "+BAT_F"}, {"3", "+MID"}});
    add("Q2", PartClass::transistor, {{"1", "GATE2"}, {"2", "+MID"}, {"3", "+PROT"}});
    add("RS1", PartClass::resistor, {{"1", "+PROT"}, {"2", "+OUT"}});
    add("U1", PartClass::integrated_circuit, {{"1", "+OUT"}, {"2", "+PROT"}, {"3", "GND"}});
    add("D1", PartClass::led, {{"1", "+OUT"}, {"2", "GND"}});
    add("J2", PartClass::connector, {{"1", "+OUT"}, {"2", "GND"}});
    const SheetIndex index{{"battery", battery_band}};
    const auto currents = rail_pin_currents(parts, power, index, "GND");
    const auto pin = [&](const std::string& ref, const std::string& pad) {
        const auto found = currents.pins.find(name(ref) + "." + pad);
        return found == currents.pins.end() ? 0.0 : found->second;
    };
    require(pin("J2", "1") == -esc_amps, "the whole ESC draw stands at J2");
    require(pin("U1", "1") == -bias_amps / 2 && pin("D1", "1") == -bias_amps / 2, "a draw with no part is shared by the other parts on the rail");
    require(currents.report.find(name("J2") + ", the part the draw on sheet battery names") != std::string::npos, "the report says where the draw stands");
    require(pin("Q1", "3") == chain_amps && pin("Q1", "2") == -chain_amps && pin("RS1", "2") == chain_amps && pin("RS1", "1") == -chain_amps,
            "series elements feed their downstream rail and draw from their upstream rail");
    require(pin("J1", "1") == chain_amps, "the inlet connector feeds the whole chain");
    require(currents.taps.at(name("U1") + ".1") == name("RS1") + ".2" && currents.taps.at(name("U1") + ".2") == name("RS1") + ".1", "the monitor senses across the shunt");
    auto missing = parts;
    missing.pop_back();
    const auto lost = failure([&] { rail_pin_currents(missing, power, index, "GND"); });
    require(lost.find("J2") != std::string::npos && lost.find("does not place") != std::string::npos, "a draw at a part the board does not place refuses: " + lost);
}

void minimum_volts() {
    const auto source = power_of(std::string(R"({"sources": [)") + pack_source + R"(], "rails": [{"rail": "+R", "volts": 12, "volts_min": 12, "basis": "x"}], "inlet": null})");
    require(source.sources.front().volts_min == pack_min_volts && source.rails.front().volts_min && !power_of(R"({"sources": [], "rails": [], "inlet": null})").inlet,
            "volts_min is read on sources and rails");
    const auto bad = [](const std::string& row) { return failure([&] { power_of(R"({"sources": [], "rails": [)" + row + R"(], "inlet": null})"); }); };
    require(bad(R"({"rail": "+A", "volts": 5, "volts_min": 6, "basis": "x"})").find("volts_min") != std::string::npos, "a minimum above volts refuses");
    require(bad(R"({"rail": "+A", "volts": 5, "volts_min": 0, "basis": "x"})").find("volts_min") != std::string::npos, "a zero minimum refuses");
    require(bad(R"({"rail": "+A", "volts": 5, "volts_min": "4", "basis": "x"})").find("volts_min") != std::string::npos, "a minimum that is not a number refuses");
    require(bad(R"({"rail": "+A", "volts": null, "volts_min": 4, "basis": "x"})").find("volts_min") != std::string::npos, "a minimum with no voltage refuses");
    require(failure([] { power_of(R"({"sources": [{"rail": "+A", "volts": 5, "volts_min": 6, "amps": 1, "basis": "x"}], "rails": [], "inlet": null})"); }).find("volts_min") != std::string::npos,
            "a source minimum above volts refuses");
    require(failure([] { power_of(R"({"sources": [{"rail": "+A", "supplier": "module", "volts_min": 3}], "rails": [], "inlet": null})"); }).find("volts_min") != std::string::npos,
            "a module-supplied source states no minimum");

    const ModuleDefinition module;
    const auto& facts = default_part_facts();
    const std::vector<ProjectCircuit> battery{{"battery", {}, battery_sheet()}};
    const auto chain = board_power_policy(power_of(std::string(R"({"sources": [)") + pack_source + R"(], "rails": [{"rail": "+MID", "volts": 25.2, "volts_min": 9.0, "basis": "FET node"}, {"rail": "+PROT", "volts": 25.2, "volts_min": 9.0, "basis": "FET output"}], "inlet": null})"),
                                          module, {}, {}, battery, facts);
    require(rail_volts_min("+BAT_F", chain) == pack_min_volts && rail_volts_min("+OUT", chain) == pack_min_volts && rail_volts("+OUT", chain) == pack_volts,
            "a pass-through carries the minimum with the voltage");
    const auto two = failure([&] { board_power_policy(power_of(std::string(R"({"sources": [)") + pack_source + R"(], "rails": [{"rail": "+MID", "volts": 25.2, "basis": "FET node"}, {"rail": "+PROT", "volts": 25.2, "volts_min": 9.0, "basis": "FET output"}, {"rail": "+OUT", "volts": 25.2, "volts_min": 10.0, "basis": "stated"}], "inlet": null})"),
                                                         module, {}, {}, battery, facts); });
    require(two.find("+OUT") != std::string::npos && two.find("minimum") != std::string::npos, "a rail reached with two minimum voltages refuses: " + two);
    const auto report = power_report(analyze_power(battery, chain), "fixture", chain);
    require(report.find("25.2 V (min 9.0 V)  limit") != std::string::npos && report.find("@ 25.2 V (min 9.0 V)") != std::string::npos, "the report shows the minimum");

    CircuitSheetIr buck = buck_sheet("40k2");
    buck.loads = {{"+VOUT_T", buck_amps, "load", std::nullopt}};
    const std::vector<ProjectCircuit> buck_sheets{{"buck", {}, buck}};
    const auto rails = std::string(R"("rails": [{"rail": "+VOUT_T", "volts": 5, "basis": "target"}], "inlet": null})");
    const auto low = board_power_policy(power_of(R"({"sources": [{"rail": "+VIN_T", "volts": 20, "volts_min": 8, "amps": 3, "basis": "bench"}], )" + rails), module, {}, {}, buck_sheets, facts);
    const auto high = board_power_policy(power_of(R"({"sources": [{"rail": "+VIN_T", "volts": 20, "amps": 3, "basis": "bench"}], )" + rails), module, {}, {}, buck_sheets, facts);
    const auto at_low = analyze_power(buck_sheets, low), at_high = analyze_power(buck_sheets, high);
    require(at_low.regs.size() == 1 && at_low.regs.front().i_in == target_volts * buck_amps / (buck_min_volts * at_low.regs.front().eff),
            "a buck draws its input current at the lowest input voltage");
    require(at_high.regs.front().i_in == target_volts * buck_amps / (input_volts * at_high.regs.front().eff), "with no minimum the stated voltage is used");
    require(at_low.regs.front().i_in > at_high.regs.front().i_in, "the minimum is the worst case");

    const SheetIndex sw_index{{"buck", battery_band}};
    const auto sw_ref = [](const std::string& ref) { return board_renamed_ref(ref, battery_band, "buck"); };
    std::vector<PcbCheckInstance> sw_parts;
    const auto add_sw = [&](const std::string& ref, PartClass klass, const std::vector<std::pair<std::string, std::string>>& pads) {
        PcbCheckInstance p;
        p.ref = sw_ref(ref);
        p.sheet = "buck";
        p.part_class = klass;
        for (const auto& [pad, net_name] : pads) p.pad_nets[pad] = {1, net_name};
        sw_parts.push_back(p);
    };
    add_sw("U1", PartClass::integrated_circuit, {{"8", "+VIN_T"}, {"10", "SW_T"}});
    add_sw("L1", PartClass::inductor, {{"1", "SW_T"}, {"2", "+VOUT_T"}});
    add_sw("R1", PartClass::resistor, {{"1", "+VOUT_T"}, {"2", "FB_T"}});
    add_sw("R2", PartClass::resistor, {{"1", "FB_T"}, {"2", "GND"}});
    const auto sw_currents = rail_pin_currents(sw_parts, at_high, sw_index, "GND");
    require(std::abs(sw_currents.pins.at(sw_ref("U1") + ".10") - buck_amps) < 1e-9 &&
                std::abs(sw_currents.pins.at(sw_ref("L1") + ".1") + buck_amps) < 1e-9,
            "buck switching node carries regulator output current from IC SW pin to inductor SW pin");
    require(sw_currents.report.find("switching node SW_T") != std::string::npos,
            "rail pin current report documents switching node ampacity");
}

void loader() {
    const std::string good = R"({"sources": [{"rail": "+VIN_T", "volts": 20, "amps": 3, "basis": "bench supply"}],
        "rails": [{"rail": "+VOUT_T", "volts": 5, "basis": "target"}, {"rail": "+DARK", "volts": null, "basis": "unpowered by design"}],
        "inlet": null})";
    const auto power = power_of(good);
    require(power.sources.size() == 1 && power.rails.size() == 2 && !power.inlet && !power.rails[1].volts, "power section parses");
    require(failure([] { power_of(R"({"sources": [], "rails": [], "inlet": null, "extra": 1})"); }).find("extra") != std::string::npos, "unknown power key rejected");
    require(failure([] { power_of(R"({"sources": [{"rail": "+A", "volts": 5, "amps": 1}], "rails": [], "inlet": null})"); }).find("basis") != std::string::npos, "source without basis rejected");
    require(failure([] { power_of(R"({"sources": [], "rails": [{"rail": "+A", "volts": 5}], "inlet": null})"); }).find("basis") != std::string::npos, "rail without basis rejected");
    require(failure([] { power_of(R"({"sources": [], "rails": [{"rail": "+A", "basis": "x"}], "inlet": null})"); }).find("volts") != std::string::npos, "rail without volts rejected");
    require(failure([] { power_of(R"({"sources": [], "rails": []})"); }).find("inlet") != std::string::npos, "missing inlet rejected");
    require(failure([] { power_of(R"({"sources": [{"rail": "+A", "supplier": "module", "volts": 3}], "rails": [], "inlet": null})"); }).find("volts") != std::string::npos, "module-supplied source states no values");
    require(failure([] { power_of(R"({"sources": [], "rails": [{"rail": "+A", "volts": 1, "basis": "x"}, {"rail": "+A", "volts": 1, "basis": "y"}], "inlet": null})"); }).find("twice") != std::string::npos, "rail listed twice rejected");
}

void module_keys(const fs::path& root) {
    auto document = parse_json_file((repo_som_dir(root) / "module.json").string());
    const auto module = parse_module(document, "module");
    require(module.supplies.size() == 1 && !module.regulated_rails.empty() && !module.regulated_rails_basis.empty(), "module power keys parse");
    auto without_basis = document;
    for (auto& [key, value] : without_basis.object_value)
        if (key == "supplies") value.array_value.front().object_value.pop_back();
    require(failure([&] { parse_module(without_basis, "module"); }).find("basis") != std::string::npos, "module supply without basis rejected");
    auto unknown = document;
    for (auto& [key, value] : unknown.object_value)
        if (key == "supplies") value.array_value.front().object_value.emplace_back("connector", parse_json_text("\"J1\""));
    require(failure([&] { parse_module(unknown, "module"); }).find("connector") != std::string::npos, "unknown module supply key rejected");
    auto board = parse_json_file((repo_board_dir(root, "carrier") / "board.json").string());
    auto no_power = board;
    no_power.object_value.erase(std::remove_if(no_power.object_value.begin(), no_power.object_value.end(), [](const auto& kv) { return kv.first == "power"; }), no_power.object_value.end());
    require(failure([&] { parse_board(no_power, "board", module); }).find("power") != std::string::npos, "board without power rejected");
}

void derivation() {
    const auto& facts = default_part_facts();
    const ModuleDefinition module;
    const std::vector<ProjectCircuit> buck{{"buck", {}, buck_sheet("40k2")}};
    const auto source = power_of(R"({"sources": [{"rail": "+VIN_T", "volts": 20, "amps": 3, "basis": "bench"}], "rails": [], "inlet": null})");
    const auto missing = failure([&] { board_power_policy(source, module, {}, {}, buck, facts); });
    require(missing.find("+VOUT_T") != std::string::npos && missing.find("5.02") != std::string::npos, "adjustable output without a target fails naming the rail and its divider value: " + missing);
    const auto stated = power_of(R"({"sources": [{"rail": "+VIN_T", "volts": 20, "amps": 3, "basis": "bench"}], "rails": [{"rail": "+VOUT_T", "volts": 5, "basis": "target"}], "inlet": null})");
    const auto policy = board_power_policy(stated, module, {}, {}, buck, facts);
    require(rail_volts("+VOUT_T", policy) == target_volts && rail_volts("+VIN_T", policy) == input_volts, "target and source voltages");

    const auto base = feedback_divider(buck.front().circuit, "U1", "+VOUT_T", feedback_vref);
    require(base && base->volts == feedback_vref * (1 + top_ohms / bottom_ohms) && base->top_ref == "R1" && base->bottom_ref == "R2", "divider follows its resistors");
    const auto mutated = feedback_divider(buck_sheet("33k"), "U1", "+VOUT_T", feedback_vref);
    require(mutated && mutated->volts == feedback_vref * (1 + mutated_top_ohms / bottom_ohms) && mutated->volts < base->volts, "mutated top resistor moves the set point by the formula");

    CircuitSheetIr lonely;
    lonely.name = "lonely";
    lonely.parts = {part("R1", "Device:R", "1k")};
    lonely.nets = {net("+ORPHAN_T", "power", {{"R1", "1"}}), net("GND", "ground", {{"R1", "2"}})};
    const auto empty = power_of(R"({"sources": [], "rails": [], "inlet": null})");
    const auto orphan = failure([&] { board_power_policy(empty, module, {}, {}, {{"lonely", {}, lonely}}, facts); });
    require(orphan.find("+ORPHAN_T") != std::string::npos, "power-class net with no home fails naming the net: " + orphan);
    const auto dark = board_power_policy(power_of(R"({"sources": [], "rails": [{"rail": "+ORPHAN_T", "volts": null, "basis": "unpowered"}], "inlet": null})"), module, {}, {}, {{"lonely", {}, lonely}}, facts);
    require(!rail_volts("+ORPHAN_T", dark) && dark.rails.size() == 1, "explicit null is a stated home");
    require(failure([&] { board_power_policy(power_of(R"({"sources": [], "rails": [{"rail": "+NOT_ON_BOARD", "volts": 1, "basis": "x"}], "inlet": null})"), module, {}, {}, {{"lonely", {}, lonely}}, facts); }).find("+NOT_ON_BOARD") != std::string::npos, "stale entry fails");

    CircuitSheetIr ldo;
    ldo.name = "ldo";
    ldo.parts = {part("U1", "AP2112K-1.8TRG1:AP2112K-1.8TRG1", "AP2112K-1.8"), part("R9", "Device:R", "0R")};
    ldo.nets = {net("+IN_T", "power", {{"U1", "1"}}), net("+OUT_T", "power", {{"U1", "5"}, {"R9", "1"}}), net("+LINK_T", "power", {{"R9", "2"}}), net("GND", "ground", {{"U1", "2"}})};
    const std::vector<ProjectCircuit> ldo_sheets{{"ldo", {}, ldo}};
    const auto fed = power_of(R"({"sources": [{"rail": "+IN_T", "volts": 3.3, "amps": 1, "basis": "bench"}], "rails": [], "inlet": null})");
    const auto fixed = board_power_policy(fed, module, {}, {}, ldo_sheets, facts);
    require(rail_volts("+OUT_T", fixed) == fixed_volts && rail_volts("+LINK_T", fixed) == fixed_volts, "fixed output and its 0R bridge carry the part's out_v");
    const auto twice = failure([&] { board_power_policy(power_of(R"({"sources": [{"rail": "+IN_T", "volts": 3.3, "amps": 1, "basis": "bench"}], "rails": [{"rail": "+OUT_T", "volts": 1.8, "basis": "dup"}], "inlet": null})"), module, {}, {}, ldo_sheets, facts); });
    require(twice.find("+OUT_T") != std::string::npos && twice.find("two homes") != std::string::npos, "an entry for a derivable rail is a second home: " + twice);
    const auto clash = failure([&] { board_power_policy(power_of(R"({"sources": [{"rail": "+IN_T", "volts": 3.3, "amps": 1, "basis": "bench"}], "rails": [{"rail": "+LINK_T", "volts": 2.5, "basis": "wrong"}], "inlet": null})"), module, {}, {}, ldo_sheets, facts); });
    require(clash.find("+LINK_T") != std::string::npos, "a bridge between two different voltages fails: " + clash);

    CircuitSheetIr fused;
    fused.name = "fused";
    fused.parts = {part("F1", "0458010.DR:0458010.DR", "10A")};
    fused.nets = {net("+BATT_T", "power", {{"F1", "1"}}), net("+FUSED_T", "power", {{"F1", "2"}})};
    const auto battery = power_of(R"({"sources": [{"rail": "+BATT_T", "volts": 16.8, "amps": 10, "basis": "bench"}], "rails": [], "inlet": null})");
    const auto through = board_power_policy(battery, module, {}, {}, {{"fused", {}, fused}}, facts);
    require(rail_volts("+FUSED_T", through) == battery_volts, "a fuse passes its input voltage to the rail behind it");
    const auto behind = std::find_if(through.rails.begin(), through.rails.end(), [](const auto& rail) { return rail.first == "+FUSED_T"; });
    require(behind != through.rails.end() && behind->second.basis.find("fused:F1 (fuse)") != std::string::npos,
            "the rail behind a fuse names the fuse as its pass-through: " + (behind == through.rails.end() ? std::string("none") : behind->second.basis));
}

void boost_inductor_negative_input_current_preserved(const fs::path& root) {
    apply_run_config(root / run_config_file, "carrier");
    const double boost_in_draw = 0.225;
    const double boost_in_volts = 5.0;
    const double boost_in_supply = 3.0;
    const double sw_floor = 1.5;
    const double tol = 1e-9;

    CircuitSheetIr inlet;
    inlet.name = "inlet";
    inlet.parts = {part("J1", "Connector:Conn_01x02", "Conn")};
    inlet.nets = {net("+5V_BOOST_IN", "power", {{"J1", "1"}}), net("GND", "ground", {{"J1", "2"}})};

    CircuitSheetIr boost;
    boost.name = "boost";
    boost.parts = {part("L1", "Device:L", "10uH"), part("U1", "Device:R_Small", "BOOST_IC")};
    boost.parts[1].lib_id = "Regulator_Switching:TPS61040";
    boost.nets = {net("+5V_BOOST_IN", "power", {{"L1", "1"}}),
                  net("SW_BOOST", "signal", {{"L1", "2"}, {"U1", "1"}}),
                  net("GND", "ground", {{"U1", "2"}})};
    boost.loads = {{"+5V_BOOST_IN", boost_in_draw, "boost input draw", std::nullopt}};

    BoardPcbStage stage;
    stage.circuits = {{"inlet", {}, inlet}, {"boost", {}, boost}};
    const ModuleDefinition module;
    stage.inputs.floorplan.power = explicit_power_policy(
        power_of(R"({"sources": [{"rail": "+5V_BOOST_IN", "volts": 5.0, "amps": 3.0, "basis": "boost input"}], "rails": [], "inlet": null})"),
        module);
    (void)boost_in_volts;
    (void)boost_in_supply;
    stage.inputs.floorplan.sheet_index = {{"inlet", 1}, {"boost", 2}};
    stage.inputs.floorplan.project.route_seeds = 1;

    const std::string j_ref = board_renamed_ref("J1", 1, "inlet");
    const std::string l_ref = board_renamed_ref("L1", 2, "boost");
    const std::string u_ref = board_renamed_ref("U1", 2, "boost");

    PcbModel& m = stage.placement.model;
    m.net_numbers = {{"GND", 1}, {"+5V_BOOST_IN", 2}, {"SW_BOOST", 3}};
    m.netclass_of = {{"+5V_BOOST_IN", "POWER"}, {"SW_BOOST", "Default"}};

    PcbCheckInstance p_j;
    p_j.ref = j_ref;
    p_j.sheet = "inlet";
    p_j.part_class = PartClass::connector;
    p_j.pad_nets = {{"1", {2, "+5V_BOOST_IN"}}, {"2", {1, "GND"}}};

    PcbCheckInstance p_l;
    p_l.ref = l_ref;
    p_l.sheet = "boost";
    p_l.part_class = PartClass::inductor;
    p_l.pad_nets = {{"1", {2, "+5V_BOOST_IN"}}, {"2", {3, "SW_BOOST"}}};

    PcbCheckInstance p_u;
    p_u.ref = u_ref;
    p_u.sheet = "boost";
    p_u.part_class = PartClass::integrated_circuit;
    p_u.pad_nets = {{"1", {3, "SW_BOOST"}}, {"2", {1, "GND"}}};

    m.insts = {p_j, p_l, p_u};

    const route::RunSetup setup = route::read_setup(parse_json_text(board_route_setup(stage), "boost route setup"));
    const auto pin_val = [&](const std::string& key) {
        const auto found = setup.pin_current.find(key);
        require(found != setup.pin_current.end(), "missing pin_current for " + key);
        return found->second;
    };
    require(std::abs(pin_val(l_ref + ".1") + boost_in_draw) < tol,
            "boost inductor input out_pad retains negative draw current without flipping to positive");
    require(std::abs(pin_val(l_ref + ".2") - sw_floor) < tol,
            "boost inductor SW pin feeds positive switching current into IC");
    require(std::abs(pin_val(u_ref + ".1") + sw_floor) < tol,
            "boost IC SW pin draws negative switching current from inductor");
}

void zero_corridor_low_current_rail_moves_to_tracks() {
    const double feed_amps = 0.254;
    const double draw_amps = -0.127;
    const double main_feed_amps = 1.0;
    const double main_draw_amps = -0.5;
    const std::string board_text = R"pcb((kicad_pcb
	(version 20241229)
	(layers
		(0 "F.Cu" signal)
		(1 "In1.Cu" signal)
		(2 "In2.Cu" signal)
		(31 "B.Cu" signal)
		(25 "Edge.Cuts" user)
	)
	(setup
		(stackup
			(layer "F.Cu" (type "copper") (thickness 0.035))
			(layer "dielectric 1" (type "core") (thickness 0.2))
			(layer "In1.Cu" (type "copper") (thickness 0.0152))
			(layer "dielectric 2" (type "core") (thickness 0.2))
			(layer "In2.Cu" (type "copper") (thickness 0.0152))
			(layer "dielectric 3" (type "core") (thickness 0.2))
			(layer "B.Cu" (type "copper") (thickness 0.035))
		)
	)
	(net 0 "")
	(net 1 "GND")
	(net 2 "+3V3_IO")
	(net 3 "+5V_MAIN")
	(gr_rect (start 0 0) (end 30 20) (layer "Edge.Cuts"))
	(footprint "sample:pin" (layer "F.Cu") (at 4 10) (property "Reference" "U1")
		(pad "1" smd rect (at 0 0) (size 0.8 0.8) (layers "F.Cu") (net 2 "+3V3_IO")))
	(footprint "sample:pin" (layer "F.Cu") (at 24 6) (property "Reference" "U2")
		(pad "1" smd rect (at 0 0) (size 0.8 0.8) (layers "F.Cu") (net 2 "+3V3_IO")))
	(footprint "sample:pin" (layer "F.Cu") (at 24 14) (property "Reference" "U3")
		(pad "1" smd rect (at 0 0) (size 0.8 0.8) (layers "F.Cu") (net 2 "+3V3_IO")))
	(footprint "sample:pin" (layer "F.Cu") (at 20 4) (property "Reference" "U4")
		(pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu") (net 3 "+5V_MAIN")))
	(footprint "sample:pin" (layer "F.Cu") (at 20 16) (property "Reference" "U5")
		(pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu") (net 3 "+5V_MAIN")))
	(footprint "sample:pin" (layer "F.Cu") (at 26 10) (property "Reference" "U6")
		(pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu") (net 3 "+5V_MAIN")))
	(footprint "sample:pin" (layer "F.Cu") (at 10 18) (property "Reference" "U7")
		(pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu") (net 1 "GND")))
	(zone
		(net 1)
		(net_name "GND")
		(layer "In1.Cu")
		(connect_pads
			(clearance 0.25)
		)
		(fill yes (thermal_gap 0.3) (thermal_bridge_width 0.3))
		(polygon
			(pts (xy 0 0) (xy 30 0) (xy 30 20) (xy 0 20))
		)
	)
	(zone
		(net 0)
		(net_name "")
		(layer "In2.Cu")
		(keepout (tracks allowed) (vias allowed) (pads allowed) (copperpour not_allowed) (footprints allowed))
		(polygon
			(pts (xy 1 1) (xy 16 1) (xy 16 19) (xy 1 19))
		)
	)
)
)pcb";
    const JsonNode project = parse_json_text(R"project({
 "board": {"design_settings": {"rules": {"min_copper_edge_clearance": 0.3, "min_hole_clearance": 0.2, "min_hole_to_hole": 0.45, "min_track_width": 0.09}}},
 "net_settings": {
  "classes": [
   {"name": "POWER", "clearance": 0.2, "track_width": 0.4, "via_diameter": 0.6, "via_drill": 0.3},
   {"name": "Default", "clearance": 0.15, "track_width": 0.2, "via_diameter": 0.6, "via_drill": 0.3}
  ],
  "netclass_patterns": [{"netclass": "POWER", "pattern": "+3V3_IO"}, {"netclass": "POWER", "pattern": "+5V_MAIN"}]
 }
})project");
    route::RunSetup setup;
    setup.pad_vias = false;
    setup.pin_current = {
        {"U1.1", feed_amps},
        {"U2.1", draw_amps},
        {"U3.1", draw_amps},
        {"U4.1", main_feed_amps},
        {"U5.1", main_draw_amps},
        {"U6.1", main_draw_amps},
    };
    const route::RailPours poured = route::pour_rails(board_text, project, {"In2.Cu"}, "POWER", setup, 1, 1);
    require(poured.ample && poured.missing == 0, "unanchored low-current rail moves to outer tracks so pour_rails succeeds: " + poured.report);
    require(poured.board_text.find("(net_name \"+3V3_IO\")\n\t\t(layer \"In2.Cu\")") == std::string::npos,
            "unanchored low-current rail has no zone on In2.Cu: " + poured.report);
    require(poured.board_text.find("(net_name \"+5V_MAIN\")\n\t\t(layer \"In2.Cu\")") != std::string::npos,
            "anchored rail keeps its pour on In2.Cu: " + poured.report);
    require(poured.report.find("RAILS MOVED TO OUTER COPPER") != std::string::npos &&
                poured.report.find("+3V3_IO (sweep 0): 0.000 mm on In2.Cu") != std::string::npos,
            "report records the zero-corridor rail move to outer copper: " + poured.report);
}
}

int main(int argc, char** argv) {
    try {
        const fs::path root = argc > 1 ? argv[1] : fs::current_path();
        loader();
        module_keys(root);
        derivation();
        series_transistors();
        chain_direction();
        draw_at_part();
        minimum_volts();
        boost_inductor_negative_input_current_preserved(root);
        zero_corridor_low_current_rail_moves_to_tracks();
        std::cout << checks << " board power contracts passed\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "board_power_contracts FAILED after " << checks << ": " << e.what() << '\n';
        return 1;
    }
}
