#include "../src/schematic/schematic_place_internal.hpp"

#include "schgen/atomic_file.hpp"
#include "schgen/authoring.hpp"
#include "schgen/board_pipeline.hpp"
#include "schgen/board_schematic.hpp"
#include "schgen/json.hpp"
#include "schgen/netlist_gate.hpp"
#include "schgen/schematic_route.hpp"
#include "schgen/validation.hpp"

#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <unistd.h>

namespace {
using namespace schgen;
using namespace schgen::schematic_place;
namespace fs = std::filesystem;
using Pins = std::vector<CircuitPinRefIr>;
constexpr int live_argc = 3;
std::size_t checks = 0;

void require(bool value, const std::string& message) {
    ++checks;
    if (!value) throw std::runtime_error(message);
}
template <typename Error = std::exception, typename F> void rejects(F action, const std::string& part) {
    bool rejected = false;
    try { action(); }
    catch (const Error& e) {
        rejected = true;
        require(std::string(e.what()).find(part) != std::string::npos, "wrong error: " + std::string(e.what()));
    }
    require(rejected, "expected rejection: " + part);
}
struct Scratch {
    fs::path path;
    Scratch() {
        auto value = (fs::temp_directory_path() / "schgen_place_labels_XXXXXX").string();
        require(::mkdtemp(value.data()) != nullptr, "mkdtemp");
        path = value;
    }
    ~Scratch() { std::error_code ignored; fs::remove_all(path, ignored); }
};
CircuitPartIr part(const std::string& ref, const std::string& lib_id, const std::string& value) {
    return {ref, lib_id, value, "", {}, {}, {}};
}
CircuitSheetIr sheet(const std::string& name, std::vector<CircuitPartIr> parts, std::vector<CircuitNetIr> nets) {
    CircuitSheetIr out;
    out.schema = "schgen.circuit/1"; out.name = name; out.title = name;
    out.parts = std::move(parts); out.nets = std::move(nets);
    return out;
}
SchematicPlacedPage stub(const CircuitSheetIr& c) { return {c, {}, {}, {}, {}}; }
bool hinted(const CircuitSheetIr& c, const std::string& net, const std::string& style) {
    return std::any_of(c.hints.begin(), c.hints.end(), [&](const auto& h) { return h.net == net && h.style == style; });
}
SchematicSymbolResolver resolver(SymbolLibrary& lib) {
    return [&lib](const std::string& id) -> const SymbolDef& { return lib.get(id); };
}

CircuitSheetIr latch() {
    const std::string pnp = "Transistor_BJT:MMBT3906", npn = "Transistor_BJT:MMBT3904", r = "Device:R", c = "Device:C";
    return sheet("latch",
        {part("R12", r, "470k"), part("R13", r, "100k"), part("C19", c, "10n"), part("D3", "Device:D_Zener", "BZT52C12"),
         part("Q3", pnp, "MMBT3906"), part("Q4", npn, "MMBT3904"), part("R14", r, "22k"), part("R15", r, "100k"),
         part("C20", c, "100n"), part("Q5", npn, "MMBT3904"), part("R16", r, "100k"), part("R17", r, "1M"),
         part("R18", r, "10k"), part("D4", "Device:D", "1N4148WS"), part("R19", r, "100k")},
        {{"+VBAT_D", "power", Pins{{"R12", "1"}}},
         {"GND", "ground", Pins{{"D3", "2"}, {"Q4", "2"}, {"Q5", "2"}, {"R15", "2"}, {"C20", "2"}, {"R17", "2"}, {"R19", "2"}}},
         {"LATCH_E", "signal", Pins{{"R12", "2"}, {"Q3", "2"}, {"D3", "1"}, {"R13", "1"}, {"C19", "1"}}},
         {"LATCH_B", "signal", Pins{{"Q3", "1"}, {"R13", "2"}, {"C19", "2"}, {"Q4", "3"}}},
         {"LATCH_L", "signal", Pins{{"Q3", "3"}, {"R14", "1"}, {"R16", "1"}, {"D4", "1"}}},
         {"LATCH_N", "signal", Pins{{"R14", "2"}, {"Q4", "1"}, {"R15", "1"}, {"C20", "1"}}},
         {"LATCH_O", "signal", Pins{{"R16", "2"}, {"Q5", "1"}, {"R17", "1"}}},
         {"VBAT_SHDN", "port", Pins{{"Q5", "3"}}},
         {"KILL_T", "signal", Pins{{"R18", "2"}, {"D4", "2"}}},
         {"VBAT_KILL", "port", Pins{{"R18", "1"}, {"R19", "1"}}}});
}

CircuitSheetIr gate_node() {
    const std::string r = "Device:R", c = "Device:C";
    return sheet("gate_node", {part("U1", "74xGxx:74LVC1G08", "AND"), part("R1", r, "10k"), part("C1", c, "100n"), part("R2", r, "1k")},
        {{"IN_A", "port", Pins{{"U1", "1"}}}, {"IN_B", "port", Pins{{"U1", "2"}}},
         {"+3V3", "power", Pins{{"U1", "5"}}}, {"GND", "ground", Pins{{"U1", "3"}, {"R1", "2"}, {"C1", "2"}}},
         {"NODE", "signal", Pins{{"U1", "4"}, {"R1", "1"}, {"C1", "1"}, {"R2", "1"}}},
         {"SENSE", "port", Pins{{"R2", "2"}}}});
}

struct Islets { std::size_t count = 0, labelled = 0; };
Islets islets(const CircuitSheetIr& c, const SchematicPlacedPage& page, SymbolLibrary& lib, const std::string& name) {
    std::vector<std::pair<RoutePoint, RoutePoint>> legs;
    for (const auto& s : page.routed.segs) if (s.net == name) legs.push_back({{s.x0, s.y0}, {s.x1, s.y1}});
    std::vector<RoutePoint> pins, labels;
    const auto& net = *std::find_if(c.nets.begin(), c.nets.end(), [&](const auto& n) { return n.name == name; });
    for (const auto& placed : page.placement.parts) for (const auto& pin : lib.get(placed.lib_id).pins)
        if (std::any_of(net.pins.begin(), net.pins.end(), [&](const auto& p) { return p.ref == placed.ref && p.pin == pin.number; }))
            pins.push_back(pin_page_position(pin, placed.x, placed.y, placed.rotation));
    for (const auto& l : page.placement.llabels) if (l.name == name) labels.push_back({l.x, l.y});
    Islets out;
    for (const auto& component : schematic_route_components(legs, pins, {}, labels, {})) {
        ++out.count;
        if (std::any_of(component.begin(), component.end(),
                [&](const RoutePoint& p) { return std::find(labels.begin(), labels.end(), p) != labels.end(); })) ++out.labelled;
    }
    return out;
}

void require_drawn_by_labels(const CircuitSheetIr& c, const SchematicPlacedPage& page, SymbolLibrary& lib, const std::string& name) {
    const auto& net = *std::find_if(c.nets.begin(), c.nets.end(), [&](const auto& n) { return n.name == name; });
    require(page.placement.label_bridged.count(name) == 1, name + " is not drawn by labels");
    const auto found = islets(c, page, lib, name);
    require(found.count == net.pins.size(), name + ": a wire still joins two of its pins");
    require(found.labelled == found.count, name + ": an islet of a label-drawn net carries no label");
    require(std::none_of(page.placement.hlabels.begin(), page.placement.hlabels.end(), [&](const auto& h) { return h.name == name; }),
        name + " was given a sheet label");
    for (const auto& l : page.placement.llabels)
        require(l.name.find(PIN_NET_MARK) == std::string::npos, "a pin net name leaked into the drawing: " + l.name);
    for (const auto& [planned, paths] : page.placement.plans)
        require(planned.find(PIN_NET_MARK) == std::string::npos, "a pin net name leaked into the plans: " + planned);
}

void require_gates(const CircuitSheetIr& c, const SchematicPlacedPage& page, SymbolLibrary& lib) {
    const auto visual = check_visual_geometry(page.geometry);
    require(visual.ok, c.name + ": " + visual.summary());
    const auto cc = check_board_sheet_cc(c, page.placement, page.routed, resolver(lib));
    require(cc.ok(), c.name + ": " + cc.summary());
    for (const auto& p : c.parts)
        require(std::any_of(page.placement.parts.begin(), page.placement.parts.end(), [&](const auto& q) { return q.ref == p.ref; }),
            c.name + ": " + p.ref + " was not placed");
}

void live_round_trip(const CircuitSheetIr& c, const SchematicPlacedPage& page, SymbolLibrary& lib) {
    Scratch scratch;
    SchematicDesign d; d.circuit = c; const auto& p = page.placement;
    d.parts = p.parts; d.powers = p.powers; d.hlabels = p.hlabels; d.llabels = p.llabels;
    d.no_connects = p.no_connects; d.paper = p.paper; apply_schematic_route(d, page.routed);
    const auto path = scratch.path / (c.name + ".kicad_sch");
    const auto text = emit_schematic(d, resolver(lib)).text;
    write_atomic_file(path.string(), {text.begin(), text.end()});
    const auto project = board_project_json(parse_json_text("{}"), c.name);
    write_atomic_file((scratch.path / (c.name + ".kicad_pro")).string(), {project.begin(), project.end()});
    const auto net = check_netlist(c, path);
    require(net.ok, c.name + ": " + net.summary());
    const auto erc = run_kicad_erc(path);
    require(erc.exit_code == 0, c.name + ": ERC\n" + erc.report + erc.stderr_text);
}

void split_contracts() {
    auto c = sheet("split", {part("R1", "Device:R", "1k"), part("R2", "Device:R", "1k"), part("R3", "Device:R", "1k")},
        {{"N", "signal", Pins{{"R1", "1"}, {"R2", "1"}, {"R3", "1"}}}, {"M", "signal", Pins{{"R1", "2"}, {"R2", "2"}}},
         {"GND", "ground", Pins{{"R3", "2"}}}});
    c.hints = {{"N", std::string(LABEL_STYLE)}, {"M", "trunk"}};
    const auto split = split_label_nets(c);
    require(split.nets.size() == 5, "a label-drawn net of three pins becomes three pin nets");
    for (std::size_t k = 0; k < 3; ++k) {
        const auto& n = split.nets[k];
        require(n.name == "N" + std::string(PIN_NET_MARK) + std::to_string(k + 1) && n.net_class == "signal" && n.pins.size() == 1
            && n.pins.front().ref == c.nets[0].pins[k].ref, "pin net " + std::to_string(k + 1) + " is not one pin of N");
    }
    require(split.nets[3].name == "M" && split.nets[3].pins.size() == 2, "a wired net was changed");
    require(!hinted(split, "N", std::string(LABEL_STYLE)) && hinted(split, "M", "trunk"), "the engine circuit kept the label hint or lost another");
    const auto names = label_pin_nets(c);
    require(names.size() == 3 && names.at("N~2") == "N", "pin nets do not map back to their net");
    auto taken = c; taken.nets.push_back({"N~2", "signal", Pins{}});
    rejects<std::invalid_argument>([&] { split_label_nets(taken); }, "which is already a net of the sheet");
    auto power = c; power.hints = {{"GND", std::string(LABEL_STYLE)}};
    rejects<std::invalid_argument>([&] { split_label_nets(power); }, "only a signal net is drawn by labels, and it is a ground net");
    auto missing = c; missing.hints = {{"GONE", std::string(LABEL_STYLE)}};
    rejects<std::invalid_argument>([&] { split_label_nets(missing); }, "label hint on 'GONE', which is not a net of the sheet");
}

void named_net_contracts() {
    auto c = sheet("named", {}, {{"A", "signal", Pins{{"R1", "1"}, {"R2", "1"}}}, {"A_B", "signal", Pins{{"R1", "2"}, {"R3", "1"}}},
        {"USB_D", "signal", Pins{{"R4", "1"}, {"R5", "1"}}}, {"USB_D+", "signal", Pins{{"R4", "2"}, {"R5", "2"}}},
        {"P", "power", Pins{{"R6", "1"}, {"R7", "1"}}}, {"X", "port", Pins{{"R6", "2"}, {"R7", "2"}}},
        {"S1", "signal", Pins{{"R8", "1"}}}, {"L", "signal", Pins{{"R8", "2"}, {"R9", "1"}}}});
    c.hints = {{"L", std::string(LABEL_STYLE)}};
    const auto named = named_signal_nets(c,
        "route: X: no lane; cell contested: A_B vs A; wire(USB_D+) at (1, 2); P covered; L~1 lands on S1 near XA and AA; A again");
    require(named == std::vector<std::string>{"A_B", "A", "USB_D+"},
        "named signal nets are the eligible whole names in order of first mention");
    require(named_signal_nets(c, "sheet 290x200 mm exceeds even A3").empty(), "a failure that names no net named one");
}

void rescue_contracts() {
    auto c = sheet("rescue", {}, {{"A", "signal", Pins{{"R1", "1"}, {"R2", "1"}}}, {"B", "signal", Pins{{"R1", "2"}, {"R2", "2"}}},
        {"X", "port", Pins{{"R3", "1"}}}, {"P", "power", Pins{{"R3", "2"}}}});
    c.hints = {{"A", "trunk"}};
    const std::string first = "placement infeasible after 8 expansions; last failure:\nroute: cell contested: X vs A";
    std::vector<CircuitSheetIr> seen;
    const auto once = rescue_with_labels(c, first, [&](const CircuitSheetIr& candidate) {
        seen.push_back(candidate);
        return stub(candidate);
    });
    require(seen.size() == 1 && hinted(seen[0], "A", std::string(LABEL_STYLE)) && !hinted(seen[0], "A", "trunk"),
        "the fallback did not draw the named signal net by labels in place of its trunk hint");
    require(once.rescue.nets == std::vector<std::string>{"A"} && once.rescue.failure == first, "the fallback did not report its net");
    require(once.circuit.hints.size() == 1 && hinted(once.circuit, "A", "trunk"), "the placed page does not carry the caller's circuit");
    require(once.rescue.summary("rescue").find("rescue: drawn with A joined by local labels instead of wires") == 0,
        "the fallback report does not name the page and its nets");

    seen.clear();
    const auto twice = rescue_with_labels(c, first, [&](const CircuitSheetIr& candidate) {
        seen.push_back(candidate);
        if (!hinted(candidate, "B", std::string(LABEL_STYLE))) throw SchematicPlaceError("route: B: no free escape lane from (0, 0)");
        return stub(candidate);
    });
    require(seen.size() == 2 && twice.rescue.nets == std::vector<std::string>{"A", "B"}, "the fallback did not follow the next named net");

    std::size_t calls = 0;
    rejects<SchematicPlaceError>([&] {
        rescue_with_labels(c, "route: P: cell contested: X vs P", [&](const CircuitSheetIr& candidate) { ++calls; return stub(candidate); });
    }, "route: P: cell contested: X vs P");
    require(calls == 0, "the fallback drew a power or port net by labels");
    bool exact = false;
    try { rescue_with_labels(c, "sheet 290x200 mm exceeds even A3", [&](const CircuitSheetIr& candidate) { return stub(candidate); }); }
    catch (const SchematicPlaceError& e) { exact = std::string(e.what()) == "sheet 290x200 mm exceeds even A3"; }
    require(exact, "a failure that names no signal net was not passed on unchanged");
}

void refusal_contracts() {
    std::vector<CircuitNetIr> nets;
    const auto rounds = static_cast<std::size_t>(LABEL_ROUNDS.value);
    for (std::size_t k = 0; k <= rounds + 1; ++k)
        nets.push_back({"N" + std::to_string(k), "signal", Pins{{"R" + std::to_string(k), "1"}, {"R" + std::to_string(k), "2"}}});
    const auto c = sheet("refusal", {}, nets);
    std::size_t calls = 0;
    std::string message;
    try {
        rescue_with_labels(c, "route: N0: no free escape lane", [&](const CircuitSheetIr&) -> SchematicPlacedPage {
            ++calls;
            throw SchematicPlaceError("route: N" + std::to_string(calls) + ": no free escape lane");
        });
    } catch (const SchematicPlaceError& e) { message = e.what(); }
    require(calls == rounds, "the fallback did not stop at its bound");
    std::string tried = "[";
    for (std::size_t k = 0; k < rounds; ++k) tried += (k ? ", '" : "'") + std::string("N") + std::to_string(k) + "'";
    tried += "]";
    require(message.find("sheet 'refusal' cannot be placed even with signal nets drawn by labels: the label fallback drew " + tried) == 0,
        "the refusal does not list every net tried: " + message);
    require(message.find("route: N" + std::to_string(rounds) + ": no free escape lane") != std::string::npos
        && message.find("first failure, before any net was drawn by labels:\nroute: N0: no free escape lane") != std::string::npos,
        "the refusal does not carry the last and the first failure: " + message);

    calls = 0;
    rejects<SchematicPlaceError>([&] {
        rescue_with_labels(c, "route: N0: blocked", [&](const CircuitSheetIr&) -> SchematicPlacedPage {
            ++calls;
            throw SchematicPlaceError("route: cell contested: N0 vs #blocked");
        });
    }, "the label fallback drew ['N0'] by labels in turn");
    require(calls == 1, "the fallback retried a net it had already drawn by labels");
}

void paging_contracts(SymbolLibrary& lib) {
    const auto c = sheet("paged", {part("R1", "Device:R", "1k"), part("R2", "Device:R", "1k")},
        {{"A", "signal", Pins{{"R1", "1"}, {"R2", "1"}}}, {"GND", "ground", Pins{{"R1", "2"}, {"R2", "2"}}}});
    std::vector<std::string> rescued;
    const auto plain = [&](const CircuitSheetIr&, int) -> SchematicPlacedPage { throw SchematicPlaceError("route: A: no engine pattern applies"); };
    const auto rescue = [&](const CircuitSheetIr& page, const std::string& failure) {
        rescued.push_back(failure);
        auto out = stub(page); out.rescue = {{"A"}, failure};
        return out;
    };
    const auto pages = paginate_with(c, lib, placement_attempts, plain, rescue);
    require(pages.pages.size() == 1 && rescued == std::vector<std::string>{"route: A: no engine pattern applies"}
        && pages.pages.front().rescue.used(), "a sheet the patterns cannot draw did not reach the label fallback");
    rejects<SchematicPlaceError>([&] { paginate_with(c, lib, placement_attempts, plain); }, "no engine pattern applies");
}

void hint_contracts(SymbolLibrary& lib) {
    CircuitAuthor author("hints");
    author.part("R1", "Device:R", "1k"); author.part("R2", "Device:R", "1k");
    author.net("+VIN", {"R1.1"}); author.net("MID", {"R1.2", "R2.1"}); author.port("OUT", {"R2.2"});
    author.hint("MID", std::string(LABEL_STYLE));
    require(hinted(author.view(), "MID", std::string(LABEL_STYLE)), "a label hint on a signal net was not kept");
    rejects([&] { author.hint("+VIN", std::string(LABEL_STYLE)); }, "hint('+VIN'): style 'label' draws a signal net by its labels, and '+VIN' is a power net");
    rejects([&] { author.hint("OUT", std::string(LABEL_STYLE)); }, "and 'OUT' is a port net");
    rejects([&] { author.hint("MID", "dotted"); }, "unknown style 'dotted' (known: ['trunk', 'path', 'label'])");
    auto power = gate_node(); power.hints = {{"+3V3", std::string(LABEL_STYLE)}};
    rejects<std::invalid_argument>([&] { place_and_route_schematic(power, lib); }, "only a signal net is drawn by labels, and it is a power net");
}

SchematicPlacedPage hinted_node(SymbolLibrary& lib) {
    auto c = gate_node();
    c.hints = {{"NODE", std::string(LABEL_STYLE)}};
    const auto page = place_and_route_schematic(c, lib);
    require(!page.rescue.used(), "a hinted net was reported as a fallback");
    require_gates(c, page, lib);
    require_drawn_by_labels(c, page, lib, "NODE");
    const auto wired = place_and_route_schematic(gate_node(), lib);
    require(islets(c, wired, lib, "NODE").count < c.nets[4].pins.size(), "without its hint the node is still drawn pin by pin");
    return page;
}

SchematicPlacedPage latch_fallback(SymbolLibrary& lib) {
    const auto c = latch();
    PageOperations ops{[](const CircuitSheetIr& s, SymbolLibrary& l, const SchematicSpacing& sp) { return build_schematic_placement(s, l, sp); },
        [](const CircuitSheetIr& s, const SchematicPlacement& pl, SymbolLibrary& l) { return route_schematic(s, pl, l); },
        [](const SheetGeometry& g) { return check_visual_geometry(g); }};
    std::string wired;
    try { place_and_route_with(c, lib, {}, placement_attempts, ops); }
    catch (const SchematicPlaceError& e) { wired = e.what(); }
    require(wired.find("LATCH_N") != std::string::npos, "the wired latch no longer fails on its feedback net: " + wired);
    const auto page = place_and_route_schematic(c, lib);
    require(page.rescue.used() && page.rescue.nets.front() == "LATCH_N", "the fallback did not draw the net its failure named");
    require(page.rescue.failure.find("LATCH_N") != std::string::npos, "the fallback report lost the failure that named its net");
    require(page.rescue.nets.size() <= static_cast<std::size_t>(LABEL_ROUNDS.value), "the fallback exceeded its bound");
    require_gates(c, page, lib);
    for (const auto& name : page.rescue.nets) require_drawn_by_labels(c, page, lib, name);
    for (const auto& power : page.placement.powers) {
        if (power.lib_id == "power:PWR_FLAG") continue;
        const auto net = std::find_if(c.nets.begin(), c.nets.end(), [&](const auto& n) { return n.name == power.net_name(); });
        require(net != c.nets.end(), "a power symbol on the latch page names no net: " + power.net_name());
        require(power.rotation == 0, power.ref + " on " + power.net_name() + " is drawn turned " + std::to_string(power.rotation) +
                                         ": ground symbols point down and supply symbols up");
    }
    return page;
}
}

int main(int argc, char** argv) {
    try {
        require(argc == 2 || (argc == live_argc && std::string(argv[2]) == "--live"), "usage: schematic_place_labels_contracts <repository> [--live]");
        const fs::path root(argv[1]);
        SymbolLibrary lib(std::vector<fs::path>{root / "native/tests/data/schematic_place_labels/symbols", root / "schgen/lib",
                                                root / "native/tests/data/schematic_place_chain/symbols"});
        split_contracts();
        named_net_contracts();
        rescue_contracts();
        refusal_contracts();
        paging_contracts(lib);
        hint_contracts(lib);
        const auto node = hinted_node(lib);
        const auto loop = latch_fallback(lib);
        if (argc == live_argc) {
            auto hinted_circuit = gate_node(); hinted_circuit.hints = {{"NODE", std::string(LABEL_STYLE)}};
            live_round_trip(hinted_circuit, node, lib);
            live_round_trip(latch(), loop, lib);
        }
        std::cout << checks << " schematic label checks passed\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "schematic label contract failure: " << e.what() << '\n';
        return 1;
    }
}
