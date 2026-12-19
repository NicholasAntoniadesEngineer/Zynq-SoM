#include "../src/schematic/schematic_place_internal.hpp"
#include "schgen/atomic_file.hpp"
#include "schgen/board_schematic.hpp"
#include "schgen/gallery.hpp"
#include "schgen/json.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <set>
#include <unistd.h>

namespace {
using namespace schgen;
using namespace schgen::schematic_place;
namespace fs = std::filesystem;
using Pins = std::map<std::string, std::set<std::pair<std::string, std::string>>>;
constexpr std::int64_t source_band = 1, pager_band = 2;
constexpr std::size_t pager_parts = 6, board_children = 3, stale_files = 3;
constexpr int live_argc = 3;
std::size_t checks = 0;
void require(bool condition, const std::string& message) {
    ++checks;
    if (!condition) throw std::runtime_error(message);
}
template <typename F> void rejects(F action, const std::string& part) {
    bool rejected = false;
    try { action(); }
    catch (const std::exception& e) {
        rejected = true;
        require(std::string(e.what()).find(part) != std::string::npos, "wrong error: " + std::string(e.what()));
    }
    require(rejected, "expected rejection: " + part);
}
struct Scratch {
    fs::path path;
    Scratch() {
        auto value = (fs::temp_directory_path() / "schgen_board_pages_XXXXXX").string();
        require(::mkdtemp(value.data()) != nullptr, "mkdtemp");
        path = value;
    }
    ~Scratch() { std::error_code ignored; fs::remove_all(path, ignored); }
};
void touch(const fs::path& path) {
    fs::create_directories(path.parent_path());
    const std::string text = "x";
    write_atomic_file(path.string(), {text.begin(), text.end()});
}
const char* const pager_json = R"({"schema": "schgen.circuit/1", "name": "pager", "title": "Two gates on one rail",
 "parts": [
  {"ref": "U1", "lib_id": "74xGxx:74LVC1G08", "value": "74LVC1G08", "footprint": "Package_TO_SOT_SMD:SOT-353_SC-70-5", "fields": {}, "pin_names": {}, "pin_numbers": ["1", "2", "3", "4", "5"]},
  {"ref": "R1", "lib_id": "Device:R", "value": "10k", "footprint": "Resistor_SMD:R_0603_1608Metric", "fields": {}, "pin_names": {}, "pin_numbers": ["1", "2"]},
  {"ref": "C1", "lib_id": "Device:C", "value": "100n", "footprint": "Capacitor_SMD:C_0603_1608Metric", "fields": {}, "pin_names": {}, "pin_numbers": ["1", "2"]},
  {"ref": "U2", "lib_id": "74xGxx:74LVC1G08", "value": "74LVC1G08", "footprint": "Package_TO_SOT_SMD:SOT-353_SC-70-5", "fields": {}, "pin_names": {}, "pin_numbers": ["1", "2", "3", "4", "5"]},
  {"ref": "R2", "lib_id": "Device:R", "value": "10k", "footprint": "Resistor_SMD:R_0603_1608Metric", "fields": {}, "pin_names": {}, "pin_numbers": ["1", "2"]},
  {"ref": "C2", "lib_id": "Device:C", "value": "100n", "footprint": "Capacitor_SMD:C_0603_1608Metric", "fields": {}, "pin_names": {}, "pin_numbers": ["1", "2"]}],
 "nets": [
  {"name": "A1", "net_class": "signal", "pins": ["U1.1", "R1.1"]},
  {"name": "A2", "net_class": "signal", "pins": ["U2.1", "R2.1"]},
  {"name": "IN_B", "net_class": "port", "pins": ["U1.2", "U2.2"]},
  {"name": "OUT_A", "net_class": "port", "pins": ["U1.4"]},
  {"name": "OUT_B", "net_class": "port", "pins": ["U2.4"]},
  {"name": "+3V3", "net_class": "power", "pins": ["U1.5", "U2.5", "R1.2", "C1.1", "C2.1"]},
  {"name": "GND", "net_class": "ground", "pins": ["U1.3", "U2.3", "R2.2", "C1.2", "C2.2"]}],
 "nc": [], "port_types": {}, "hints": {}, "loads": {},
 "tp_waivers": {}, "decap_waivers": {}, "pull_waivers": {}, "reset_waivers": {}, "strap_waivers": {},
 "ep_waivers": {}, "thermal_waivers": {}, "part_rule_waivers": {}})";
const char* const source_json = R"({"schema": "schgen.circuit/1", "name": "source", "title": "Pull-up driver",
 "parts": [
  {"ref": "R1", "lib_id": "Device:R", "value": "4k7", "footprint": "Resistor_SMD:R_0603_1608Metric", "fields": {}, "pin_names": {}, "pin_numbers": ["1", "2"]}],
 "nets": [
  {"name": "IN_B", "net_class": "port", "pins": ["R1.1"]},
  {"name": "+3V3", "net_class": "power", "pins": ["R1.2"]}],
 "nc": [], "port_types": {}, "hints": {}, "loads": {},
 "tp_waivers": {}, "decap_waivers": {}, "pull_waivers": {}, "reset_waivers": {}, "strap_waivers": {},
 "ep_waivers": {}, "thermal_waivers": {}, "part_rule_waivers": {}})";
const char* const path_json = R"({"schema": "schgen.circuit/1", "name": "pathy", "title": "A fused power path",
 "parts": [
  {"ref": "F1", "lib_id": "Device:R", "value": "0R", "footprint": "Resistor_SMD:R_0603_1608Metric", "fields": {}, "pin_names": {}, "pin_numbers": ["1", "2"]},
  {"ref": "U1", "lib_id": "74xGxx:74LVC1G08", "value": "74LVC1G08", "footprint": "Package_TO_SOT_SMD:SOT-353_SC-70-5", "fields": {}, "pin_names": {}, "pin_numbers": ["1", "2", "3", "4", "5"]},
  {"ref": "U2", "lib_id": "74xGxx:74LVC1G08", "value": "74LVC1G08", "footprint": "Package_TO_SOT_SMD:SOT-353_SC-70-5", "fields": {}, "pin_names": {}, "pin_numbers": ["1", "2", "3", "4", "5"]}],
 "nets": [
  {"name": "+VIN", "net_class": "power", "pins": ["F1.1", "U2.5"]},
  {"name": "+VOUT", "net_class": "power", "pins": ["F1.2", "U1.5"]},
  {"name": "GND", "net_class": "ground", "pins": ["U1.3", "U2.3"]},
  {"name": "A", "net_class": "port", "pins": ["U1.1", "U1.2", "U2.1", "U2.2"]},
  {"name": "Y1", "net_class": "port", "pins": ["U1.4"]},
  {"name": "Y2", "net_class": "port", "pins": ["U2.4"]}],
 "nc": [], "port_types": {}, "hints": {"+VIN": "path", "+VOUT": "path", "A": "trunk"}, "loads": {},
 "tp_waivers": {}, "decap_waivers": {}, "pull_waivers": {}, "reset_waivers": {}, "strap_waivers": {},
 "ep_waivers": {}, "thermal_waivers": {}, "part_rule_waivers": {}})";
CircuitSheetIr circuit(const char* text) { return parse_circuit_ir(parse_json_text(text)); }
std::set<std::string> hint_styles(const CircuitSheetIr& page) {
    std::set<std::string> out;
    for (const auto& h : page.hints) out.insert(h.net + ":" + h.style);
    return out;
}
void anchor_contracts(SymbolLibrary& lib) {
    auto served = circuit(pager_json);
    served.layout.serves.push_back({"C2", "bypass", {"U2", "5"}, "+3V3", ""});
    const auto blobs = signal_blobs(served, lib);
    require(blobs.size() == 2 && blobs[0] == std::set<std::string>{"C1", "R1", "U1"} && blobs[1] == std::set<std::string>{"C2", "R2", "U2"},
        "a lone part joins the blob of the part it serves before any blob that merely shares its rail");
    const auto page = subset_page(served, blobs[1], 2);
    require(page.layout.serves.size() == 1 && page.layout.serves.front().part == "C2", "a page keeps the purpose rows of its parts");
    require(subset_page(served, blobs[0], 1).layout.serves.empty(), "a page drops purpose rows of parts it does not hold");
    auto chained = circuit(path_json);
    chained.parts.push_back(chained.parts.front()); chained.parts.back().ref = "F2";
    for (auto& n : chained.nets) {
        if (n.name == "+VOUT") n.pins.front() = {"F2", "2"};
    }
    chained.nets.push_back({"+VMID", "power", {{"F1", "2"}, {"F2", "1"}}});
    chained.hints.push_back({"+VMID", "path"});
    const auto chain = signal_blobs(chained, lib);
    require(std::any_of(chain.begin(), chain.end(), [](const auto& blob) { return blob.count("F1") && blob.count("F2"); }),
        "the series elements of one power path form one blob, so one page draws the whole path");
}
void path_hint_contracts() {
    const auto c = circuit(path_json);
    require(hint_styles(subset_page(c, {"F1", "U1"}, 1)) == std::set<std::string>{"+VIN:path", "+VOUT:path", "A:trunk"},
        "a page holding every series element of a power path keeps the path");
    require(hint_styles(subset_page(c, {"U2"}, 2)) == std::set<std::string>{"A:trunk"},
        "a page without the series elements of a power path draws its rails plainly, not as a broken path");
    require(hint_styles(subset_page(c, {"F1", "U1", "U2"}, 1)) == hint_styles(c), "the whole sheet keeps every hint");
}
std::multiset<std::string> parts_of(const std::vector<CircuitSheetIr>& pages) {
    std::multiset<std::string> out;
    for (const auto& page : pages) for (const auto& p : page.parts) out.insert(p.ref);
    return out;
}
std::multiset<std::string> pins_of(const std::vector<CircuitSheetIr>& pages) {
    std::multiset<std::string> out;
    for (const auto& page : pages) for (const auto& n : page.nets) for (const auto& p : n.pins)
        out.insert(n.name + "|" + n.net_class + "|" + p.ref + "." + p.pin);
    return out;
}
std::vector<CircuitSheetIr> circuits(const std::vector<SchematicPlacedPage>& pages) {
    std::vector<CircuitSheetIr> out;
    for (const auto& page : pages) out.push_back(page.circuit);
    return out;
}
void require_cover(const CircuitSheetIr& sheet, const std::vector<CircuitSheetIr>& pages, const std::string& where) {
    require(parts_of(pages) == parts_of({sheet}), where + ": pages must hold every part exactly once");
    require(pins_of(pages) == pins_of({sheet}), where + ": union of page netlists must equal the sheet netlist");
    std::map<std::string, std::set<std::string>> net_pages;
    for (const auto& page : pages) for (const auto& n : page.nets) net_pages[n.name].insert(page.name);
    for (const auto& n : sheet.nets)
        if (net_pages[n.name].size() > 1)
            require(n.net_class != "signal", where + ": signal net " + n.name + " cut across pages");
}
SchematicPlacedPage stub(const CircuitSheetIr& c) { return {c, {}, {}, {}, {}}; }
SchematicPlaceError congested() { return SchematicPlaceError("placement infeasible after 8 expansions; last failure:\nroute: congested"); }
void policy_contracts(SymbolLibrary& lib) {
    const auto pager = circuit(pager_json);
    const auto blobs = signal_blobs(pager, lib);
    require(blobs.size() == 2 && blobs[0] == std::set<std::string>{"C1", "C2", "R1", "U1"} && blobs[1] == std::set<std::string>{"R2", "U2"},
        "pager signal blobs");

    std::vector<std::string> calls;
    const auto fits = paginate_with(pager, lib, placement_attempts, [&](const CircuitSheetIr& sheet, int budget) {
        calls.push_back(sheet.name + "/" + std::to_string(budget)); return stub(sheet);
    });
    require(fits.pages.size() == 1 && !fits.paged() && fits.blobs.empty() && calls == std::vector<std::string>{"pager/8"},
        "a sheet that fits is placed once and never partitioned");
    require(fits.pages.front().circuit.name == pager.name && pins_of({fits.pages.front().circuit}) == pins_of({pager}),
        "a fitting sheet keeps its circuit untouched");

    const auto split = paginate_with(pager, lib, placement_attempts, [&](const CircuitSheetIr& sheet, int) {
        if (sheet.parts.size() > blobs[0].size()) throw congested();
        return stub(sheet);
    });
    require(split.paged() && split.pages.size() == 2, "congested sheet is paged");
    require(split.pages[0].circuit.name == schematic_page_name(pager.name, 1) && split.pages[1].circuit.name == schematic_page_name(pager.name, 2),
        "pages are named <sheet>.<page>");
    require(split.blobs == blobs && split.page_blobs == std::vector<std::vector<std::size_t>>{{0}, {1}}, "page blob membership reported");
    require_cover(pager, circuits(split.pages), "paged sheet");
    for (const auto& page : split.pages) {
        require(schematic_page_owner(page.circuit.name) == pager.name, "page owner parses back");
        for (const auto& part : page.circuit.parts) {
            const auto original = std::find_if(pager.parts.begin(), pager.parts.end(), [&](const auto& p) { return p.ref == part.ref; });
            require(original != pager.parts.end() && original->lib_id == part.lib_id && original->value == part.value,
                "page parts keep their references and data");
        }
    }

    const auto original_order = [&](const CircuitSheetIr& sheet) {
        if (sheet.parts.size() != pager.parts.size()) return false;
        for (std::size_t i = 0; i < sheet.parts.size(); ++i) if (sheet.parts[i].ref != pager.parts[i].ref) return false;
        return true;
    };
    const auto regrouped = paginate_with(pager, lib, placement_attempts, [&](const CircuitSheetIr& sheet, int) {
        if (original_order(sheet)) throw congested();
        return stub(sheet);
    });
    require(regrouped.pages.size() == 1 && !regrouped.paged() && regrouped.blobs.size() == 2,
        "one bin that passed the fit test is used, not rejected");
    require(regrouped.pages.front().circuit.name == pager.name && !original_order(regrouped.pages.front().circuit),
        "the regrouped single page keeps the sheet name and its tested part order");
    require_cover(pager, circuits(regrouped.pages), "regrouped sheet");

    rejects([&] { paginate_with(pager, lib, placement_attempts, [&](const CircuitSheetIr& sheet, int) {
        if (sheet.parts.size() > blobs[1].size()) throw congested();
        return stub(sheet);
    }); }, "sheet 'pager' page 1 of 2 cannot be placed: signal blob of 4 parts ['C1', 'C2', 'R1', 'U1'] cannot be drawn on one page on its own (the sheet's 2 signal blobs hold 4, 2 parts); last failure:\nplacement infeasible");

    auto joined = pager;
    for (auto& n : joined.nets) if (n.name == "IN_B") n.net_class = "signal";
    rejects([&] { paginate_with(joined, lib, placement_attempts, [&](const CircuitSheetIr&, int) -> SchematicPlacedPage { throw congested(); }); },
        "sheet 'pager' cannot be paged: one signal blob of 6 parts ['C1', 'C2', 'R1', 'R2', 'U1', 'U2'] holds the whole sheet, and a page is cut only along power, ground and port nets; single-page failure:\nplacement infeasible");

    std::size_t structural = 0;
    rejects([&] { paginate_with(pager, lib, placement_attempts, [&](const CircuitSheetIr&, int) -> SchematicPlacedPage {
        ++structural; throw SchematicPlaceError("placement infeasible after 8 expansions; last failure:\nno power symbol mapped for rail 'X'");
    }); }, "no power symbol mapped");
    require(structural == 1, "structural failures never paginate");

    for (const std::string page : {"pager.1", "pager.12", "a.b.3"}) require(schematic_page_owner(page).has_value(), "page form " + page);
    for (const std::string name : {"pager", "pager.0", "pager.01", "pager.", ".1", "pager.1a"}) require(!schematic_page_owner(name), "not a page " + name);
    require(*schematic_page_owner("a.b.3") == "a.b", "owner splits at the last dot");
}
SchematicDesign drawn(const SchematicPlacedPage& page) {
    SchematicDesign d; d.circuit = page.circuit; const auto& p = page.placement;
    d.parts = p.parts; d.powers = p.powers; d.hlabels = p.hlabels; d.llabels = p.llabels;
    d.no_connects = p.no_connects; d.paper = p.paper; apply_schematic_route(d, page.routed);
    return d;
}
std::vector<SchematicPlacedPage> real_pages(const CircuitSheetIr& sheet, SymbolLibrary& lib) {
    const auto plan = plan_pages_with_fit(sheet, lib, [](const CircuitSheetIr&) { return false; });
    std::vector<SchematicPlacedPage> out;
    for (std::size_t i = 0; i < plan.bins.size(); ++i)
        out.push_back(place_and_route_schematic(subset_page(sheet, plan.bins[i], static_cast<int>(i + 1)), lib));
    return out;
}
SchematicSymbolResolver resolver(SymbolLibrary& lib) { return [&lib](const std::string& id) -> const SymbolDef& { return lib.get(id); }; }
void hierarchy_contracts(SymbolLibrary& lib) {
    const auto pager = circuit(pager_json), source = circuit(source_json);
    const auto whole = place_and_route_schematic(pager, lib);
    const auto same = place_schematic_pages(pager, lib);
    require(same.pages.size() == 1 && same.blobs.empty(), "real fitting sheet is one page");
    require(emit_schematic(drawn(same.pages.front()), resolver(lib)).text == emit_schematic(drawn(whole), resolver(lib)).text,
        "a fitting sheet is drawn byte-identically to the single-page placer");
    const auto pages = real_pages(pager, lib);
    require(pages.size() == 2, "two real pages");
    require_cover(pager, circuits(pages), "real pages");
    const auto driver = place_and_route_schematic(source, lib);

    std::vector<BoardSheetDesign> unpaged{{drawn(driver), source_band}, {drawn(whole), pager_band}};
    std::vector<BoardSheetDesign> paged{{drawn(driver), source_band}};
    for (const auto& page : pages) paged.push_back({drawn(page), pager_band, pager.name});
    const auto flat = make_board_hierarchy(unpaged, lib);
    const auto split = make_board_hierarchy(paged, lib);
    require(split.sheets.size() == board_children && split.sheets[1].name == "pager.1" && split.sheets[2].name == "pager.2", "pages are child sheets");
    require(split.sheets[0].sheet() == "source" && split.sheets[1].sheet() == "pager" && split.sheets[2].sheet() == "pager",
        "pages know their sheet");
    std::set<std::string> flat_refs, page_refs, powers;
    for (const auto& p : flat.sheets[1].design.circuit.parts) flat_refs.insert(p.ref);
    for (std::size_t k = 1; k < split.sheets.size(); ++k)
        for (const auto& p : split.sheets[k].design.circuit.parts) {
            page_refs.insert(p.ref);
            const auto local = std::find_if(pages[k - 1].circuit.parts.begin(), pages[k - 1].circuit.parts.end(),
                [&](const auto& q) { return board_renamed_ref(q.ref, pager_band) == p.ref; });
            require(local != pages[k - 1].circuit.parts.end(), "page reference uses the sheet band");
        }
    require(flat_refs == page_refs && flat_refs.size() == pager_parts, "page references equal the unpaginated references");
    for (const auto& sheet : split.sheets) for (const auto& p : sheet.design.powers)
        require(powers.insert(p.ref).second, "duplicate power reference across pages " + p.ref);

    auto wrong = paged; wrong[1].page_of = "source";
    rejects([&] { make_board_hierarchy(wrong, lib); }, "is not named as a page of sheet 'source'");
    wrong = paged; wrong[0].reference_band = pager_band;
    rejects([&] { make_board_hierarchy(wrong, lib); }, "duplicate board reference band 2");
    wrong = paged; wrong[2].reference_band = source_band + pager_band;
    rejects([&] { make_board_hierarchy(wrong, lib); }, "pages of board sheet 'pager' carry different reference bands");
    wrong = paged; wrong.push_back({drawn(whole), pager_band});
    rejects([&] { make_board_hierarchy(wrong, lib); }, "is drawn both whole and as pages");

    ExtractedNetlist nets{{"/IN_B", {{"U2001", "2"}, {"U2002", "2"}}}, {"+3V3", {}}, {"GND", {}}};
    std::vector<BoardPlacedSheet> lone{split.sheets[1], split.sheets[2]};
    const auto gate = check_board_netlist(lone, nets, lib);
    require(gate.summary().find("FAIL port 'IN_B': undriven input — carries an input pin but resolves to a single sheet ['pager']") != std::string::npos,
        "two pages of one sheet are still a single sheet for the undriven-input check");
}
void netlist_contracts() {
    const std::set<std::string> sheets{"pager", "source", "odd.1"};
    const KicadNetlist extracted{{"/pager.2/A2", {{"R2002", "1"}}}, {"/pager.1/A1", {{"R2001", "1"}}}, {"/IN_B", {{"U2001", "2"}}},
        {"/source/X", {{"R1001", "2"}}}, {"/odd.1/Y", {{"R3001", "1"}}}, {"/other.1/Z", {{"R4001", "1"}}}, {"GND", {}}};
    const auto renamed = board_sheet_netlist(extracted, sheets);
    require(renamed.size() == extracted.size(), "rename keeps every net");
    const std::vector<std::string> expected{"/pager/A2", "/pager/A1", "/IN_B", "/source/X", "/odd.1/Y", "/other.1/Z", "GND"};
    for (std::size_t i = 0; i < expected.size(); ++i) {
        require(renamed[i].first == expected[i], "renamed net " + renamed[i].first + " != " + expected[i]);
        require(renamed[i].second.size() == extracted[i].second.size(), "rename keeps pins");
    }
    const KicadNetlist unpaged{{"/pager/A1", {}}, {"/source/X", {}}};
    require(board_sheet_netlist(unpaged, sheets).front().first == "/pager/A1", "unpaged names unchanged");
    rejects([&] { board_sheet_netlist({{"/pager.1/A1", {}}, {"/pager/A1", {}}}, sheets); }, "collides with '/pager/A1'");
    rejects([&] { board_sheet_netlist({{"/pager.1/A1", {}}, {"/pager.2/A1", {}}}, sheets); }, "collides with '/pager/A1'");
}
void cleanup_contracts() {
    Scratch scratch;
    for (const auto* name : {"S.kicad_sch", "S.1.kicad_sch", "S.2.kicad_sch", "S.3.kicad_sch", "T.kicad_sch", "T.1.kicad_sch",
            "U.1.kicad_sch", "S.0.kicad_sch", "notes.txt", "board.kicad_sch"})
        touch(scratch.path / name);
    const BoardSheetPages drawn{{"S", {"S.1", "S.2"}}, {"T", {"T"}}};
    require(remove_stale_sheet_pages(scratch.path, ".kicad_sch", drawn) == stale_files, "three stale sheet files");
    for (const auto* gone : {"S.kicad_sch", "S.3.kicad_sch", "T.1.kicad_sch"}) require(!fs::exists(scratch.path / gone), std::string("stale kept ") + gone);
    for (const auto* kept : {"S.1.kicad_sch", "S.2.kicad_sch", "T.kicad_sch", "U.1.kicad_sch", "S.0.kicad_sch", "notes.txt", "board.kicad_sch"})
        require(fs::exists(scratch.path / kept), std::string("current or foreign file removed ") + kept);
    require(remove_stale_sheet_pages(scratch.path / "absent", ".png", drawn) == 0, "absent directory is empty");
}
void gallery_contracts() {
    Scratch scratch;
    GalleryInput in;
    in.repository_root = scratch.path; in.project_root = scratch.path / "board";
    in.sheets = {{"alpha", "Alpha"}, {"pager", "Two gates"}};
    in.render_files = {"alpha.png", "pager.1.png", "pager.2.png"};
    const auto unpaged = render_gallery_full(in, in.project_root);
    require(unpaged.find("**pager**<br>*(render pending)*") != std::string::npos, "unpaged gallery looks for the whole-sheet render");
    in.sheets[1].pages = {"pager.1", "pager.2"};
    const auto paged = render_gallery_full(in, in.project_root);
    require(paged.find("alt=\"pager.1\"") != std::string::npos && paged.find("alt=\"pager.2\"") != std::string::npos, "every page is shown");
    require(paged.find("| pager ([pager.1](renders/pager.1.png), [pager.2](renders/pager.2.png)) | Two gates |") != std::string::npos,
        "the sheet row links every page");
    require(paged.find("| [alpha](renders/alpha.png) | Alpha |") != std::string::npos, "an unpaged row is unchanged");
    ProjectPaths paths; paths.repository_root = scratch.path; paths.project_root = scratch.path / "board";
    for (const auto* name : {"alpha.png", "pager.1.png", "pager.2.png"}) touch(paths.project_root / "renders" / name);
    ProjectCircuit alpha{"alpha", {}, {}}, pager{"pager", {}, {}};
    alpha.circuit.name = "alpha"; alpha.circuit.title = "Alpha"; pager.circuit.name = "pager"; pager.circuit.title = "Two gates";
    const auto found = load_gallery_input(paths, {alpha, pager});
    require(found.sheets[0].pages.empty() && found.sheets[1].pages == std::vector<std::string>{"pager.1", "pager.2"},
        "rendered pages are found by page name");
    const auto given = load_gallery_input(paths, {alpha, pager}, {{"alpha", {"alpha"}}, {"pager", {"pager.1", "pager.2"}}});
    require(given.sheets[0].pages.empty() && given.sheets[1].pages == found.sheets[1].pages, "explicit pages");
    touch(paths.project_root / "renders" / "pager.png");
    rejects([&] { load_gallery_input(paths, {alpha, pager}); }, "has both a whole-sheet render and page renders");
}
Pins normalized(const ExtractedNetlist& nets) {
    Pins out;
    for (const auto& [name, pins] : nets) for (const auto& p : pins) if (p.ref.rfind("#", 0) != 0) out[name].emplace(p.ref, p.pin);
    return out;
}
void live_contracts(SymbolLibrary& lib) {
    const auto pager = circuit(pager_json), source = circuit(source_json);
    const auto pages = real_pages(pager, lib);
    Scratch scratch;
    BoardSchematicOptions options; options.root_name = "pages"; options.sheet_subdir = "sheets";
    const std::vector<BoardSheetInput> whole{{source, source_band, std::nullopt}, {pager, pager_band, std::nullopt}};
    std::vector<BoardSheetInput> paged{{source, source_band, std::nullopt}};
    for (const auto& page : pages) paged.push_back({page.circuit, pager_band, BoardPreparedSheet{page.placement, page.routed}, pager.name});
    const auto flat_dir = scratch.path / "flat", paged_dir = scratch.path / "paged";
    const auto flat = build_board_schematic(whole, lib, flat_dir, options);
    require(flat.ok(), "unpaged board schematic: " + flat.report);
    touch(paged_dir / "sheets" / "pager.kicad_sch");
    const auto split = build_board_schematic(paged, lib, paged_dir, options);
    require(split.ok(), "paged board schematic: " + split.report);
    require(split.per_sheet.size() == board_children && split.per_sheet[1].name == "pager.1" && split.per_sheet[2].name == "pager.2", "per-page gates");
    require(!fs::exists(paged_dir / "sheets" / "pager.kicad_sch") && fs::exists(paged_dir / "sheets" / "pager.1.kicad_sch")
        && fs::exists(paged_dir / "sheets" / "pager.2.kicad_sch"), "stale whole-sheet file replaced by pages");
    const auto flat_nets = normalized(extract_netlist(flat.root_path, options.extraction));
    const auto raw = extract_netlist(split.root_path, options.extraction);
    const auto paged_nets = normalized(board_sheet_netlist(raw, {"source", "pager"}));
    require(flat_nets == paged_nets, "the paged hierarchy extracts exactly the unpaginated board netlist");
    const auto again = build_board_schematic(whole, lib, paged_dir, options);
    require(again.ok() && fs::exists(paged_dir / "sheets" / "pager.kicad_sch") && !fs::exists(paged_dir / "sheets" / "pager.1.kicad_sch")
        && !fs::exists(paged_dir / "sheets" / "pager.2.kicad_sch"), "stale pages removed when the sheet fits again");
}
}

int main(int argc, char** argv) {
    try {
        require(argc == 2 || (argc == live_argc && std::string(argv[2]) == "--live"), "usage: board_pages_contracts <repository> [--live]");
        const auto repo = fs::canonical(argv[1]);
        SymbolLibrary lib(std::vector<fs::path>{repo / "native/tests/data/symbols/kicad", repo / "schgen/lib", repo / "parts"});
        policy_contracts(lib);
        path_hint_contracts();
        anchor_contracts(lib);
        hierarchy_contracts(lib);
        netlist_contracts();
        cleanup_contracts();
        gallery_contracts();
        if (argc == live_argc) live_contracts(lib);
        std::cout << checks << " board page checks passed\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "board page contract failure: " << e.what() << '\n';
        return 1;
    }
}
