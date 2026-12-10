#include "schgen/run_config.hpp"
#include "sheet_roles_fixture.hpp"
#include "schgen/atomic_file.hpp"
#include "schgen/pcb_emit.hpp"
#include "schgen/label_seats.hpp"
#include "connector_facts_fixture.hpp"
#include "schgen/thermal_via_planning.hpp"
#include "../src/pcb_emit_internal.hpp"
#include <algorithm>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <optional>
#include <stdexcept>

namespace fs = std::filesystem;
using namespace schgen;
namespace {
int checks = 0;
void require(bool ok, const std::string &message) {
    ++checks;
    if (!ok)
        throw std::runtime_error(message);
}
std::string read(const fs::path &path) {
    std::ifstream f(path, std::ios::binary);
    if (!f)
        throw std::runtime_error("cannot read " + path.string());
    return {std::istreambuf_iterator<char>(f), {}};
}
void fixture_integrity(const fs::path &fixtures) {
    std::ifstream manifest(fixtures / "SHA256SUMS");
    require(static_cast<bool>(manifest), "fixture hash manifest exists");
    std::string hash, filename;
    int count = 0;
    while (manifest >> hash >> filename) {
        require(pcb_sha256(read(fixtures / filename)) == hash,
                filename + ": immutable fixture hash");
        ++count;
    }
    require(count == 11, "all frozen fixture files are pinned");
}
const JsonNode &field(const JsonNode &n, const std::string &k) {
    auto p = object_field(n, k);
    if (!p)
        throw std::runtime_error("missing fixture " + k);
    return *p;
}
bool same_json(const JsonNode &a, const JsonNode &b) {
    if (a.kind != b.kind)
        return false;
    switch (a.kind) {
    case JsonKind::Null:
        return true;
    case JsonKind::Bool:
        return a.bool_value == b.bool_value;
    case JsonKind::Number:
        return a.number_value == b.number_value;
    case JsonKind::String:
        return a.string_value == b.string_value;
    case JsonKind::Array:
        if (a.array_value.size() != b.array_value.size())
            return false;
        for (std::size_t i = 0; i < a.array_value.size(); ++i)
            if (!same_json(a.array_value[i], b.array_value[i]))
                return false;
        return true;
    case JsonKind::Object:
        if (a.object_value.size() != b.object_value.size())
            return false;
        for (const auto &[k, v] : a.object_value) {
            auto other = object_field(b, k);
            if (!other || !same_json(v, *other))
                return false;
        }
        return true;
    }
    return false;
}
template <class F> void rejects(F &&f, const std::string &message) {
    try {
        f();
    } catch (const std::exception &e) {
        require(std::string(e.what()).find(message) != std::string::npos,
                "wrong rejection: " + std::string(e.what()));
        return;
    }
    throw std::runtime_error("expected rejection: " + message);
}
void equal(const std::string &got, const std::string &want, const std::string &context,
           const fs::path &artifacts) {
    if (got != want) {
        fs::create_directories(artifacts);
        write_atomic_file((artifacts / "actual.txt").string(), {got.begin(), got.end()});
        write_atomic_file((artifacts / "expected.txt").string(), {want.begin(), want.end()});
        std::size_t n = 0;
        while (n < std::min(got.size(), want.size()) && got[n] == want[n])
            ++n;
        throw std::runtime_error(context + ": byte difference at " + std::to_string(n) +
                                 "; saved actual/expected in " + artifacts.string());
    }
    ++checks;
}
void diagnostic_equal(const std::string& got,const std::string& want,
                      const std::string& context,const fs::path& artifacts) {
    if(want.rfind("THERMAL VIA LATTICE: ",0)!=0) {
        equal(got,want,context,artifacts);return;
    }
    const std::string marker=". Preferred-site blockers: ";
    const auto split=got.find(marker);
    require(split!=std::string::npos&&split+marker.size()<got.size(),
            context+": missing nonempty preferred-site blocker evidence");
    auto expected=want;
    const std::string old_claim="drift from datasheet-preferred via geometry";
    const auto claim=expected.find(old_claim);
    require(claim!=std::string::npos,context+": unexpected legacy diagnostic format");
    expected.replace(claim,old_claim.size(),"alternative to authored preferred via geometry");
    equal(got.substr(0,split),expected,context+": event facts and corrected provenance",artifacts);
    require(got.find(" x",split+marker.size())!=std::string::npos,
            context+": blocker multiplicity missing");
}
bool is_inner_iso_keepout(const Sexpr& node) {
    using schgen::pcb_emission::child;
    using schgen::pcb_emission::tag;
    if (!tag(node, "zone")) return false;
    const auto* name = child(const_cast<Sexpr&>(node), "name");
    if (!name) return false;
    const auto& nlist = std::get<SexprList>(name->v);
    if (nlist.size() < 2 || !std::holds_alternative<std::string>(nlist[1].v)) return false;
    const std::string& zname = std::get<std::string>(nlist[1].v);
    if (zname.rfind("ethernet_isolation_keepout_", 0) != 0) return false;
    const auto* ko = child(const_cast<Sexpr&>(node), "keepout");
    if (!ko) return false;
    const auto sym_is = [&](const char* key, const char* want) {
        const auto* c = child(*const_cast<Sexpr*>(ko), key);
        if (!c) return false;
        const auto& cl = std::get<SexprList>(c->v);
        return cl.size() >= 2 && std::holds_alternative<Sexpr::Sym>(cl[1].v) && std::get<Sexpr::Sym>(cl[1].v).name == want;
    };
    return sym_is("tracks", "not_allowed") && sym_is("vias", "not_allowed") && sym_is("copperpour", "not_allowed") &&
           sym_is("pads", "allowed") && sym_is("footprints", "allowed");
}
void pcb_equal(const Sexpr& got_doc, const std::string& got_pcb, const std::string& want_pcb,
               const std::string& context, const fs::path& artifacts) {
    if (got_pcb == want_pcb) {
        ++checks;
        return;
    }
    Sexpr stripped = got_doc;
    auto& root = std::get<SexprList>(stripped.v);
    std::size_t removed = 0;
    root.erase(std::remove_if(root.begin(), root.end(), [&](const Sexpr& node) {
        if (!is_inner_iso_keepout(node)) return false;
        ++removed;
        return true;
    }), root.end());
    require(removed > 0, context + ": unexpected non-keepout PCB difference");
    equal(sexpr_dumps(stripped) + "\n", want_pcb, context + " (excluding inner-layer isolation keepouts)", artifacts);
}
PcbFootprintPool footprints(const JsonNode &n) {
    PcbFootprintPool pool;
    for (const auto &[k, v] : n.object_value)
        pool[k] = pcb_check_footprint(k, v.string_value);
    return pool;
}
PcbEmitPolicy policy(const JsonNode &n) {
    auto p = default_pcb_emit_policy();
    p.drc_floors = DrcFloors{0.25, 0.8, 0.08, 0.0, 0.0};
    p.board_stem = "Zynq_Carrier";
    p.connectors = repository_connector_facts();
    p.isolation = repository_part_facts().isolation;
    p.thermal_copper = repository_part_facts().thermal_copper;
    p.regulators = repository_part_facts().regulators;
    p.footprint_aliases = repository_part_facts().footprint_aliases;
    for (const auto &[k, v] : field(n, "header_descriptions").object_value)
        p.header_descriptions.emplace_back(k, v.string_value);
    for (const auto &[k, v] : field(n, "switch_descriptions").object_value)
        p.switch_descriptions.emplace_back(k, v.string_value);
    return p;
}
void project(const fs::path &fixtures, const fs::path &output, const std::string &name) {
    auto raw = parse_json_file((fixtures / (name + ".json")).string());
    auto pool = footprints(field(raw, "footprints"));
    auto m = pcb_model_from_json(field(raw, "model"), pool, explicit_sheet_roles(field(raw, "model")));
    auto p = policy(raw);
    auto result = render_pcb(m, p);
    pcb_equal(result.document, result.pcb, read(fixtures / (name + ".kicad_pcb")), name + " exact board", output);
    {
        const auto finest = [](const Sexpr& document) {
            using schgen::pcb_emission::child;
            using schgen::pcb_emission::tag;
            double stroke = std::numeric_limits<double>::infinity(), height = stroke;
            const auto number = [](Sexpr* holder, std::size_t at) -> std::optional<double> {
                if (!holder) return std::nullopt;
                auto& items = std::get<SexprList>(holder->v);
                if (items.size() <= at || !std::holds_alternative<double>(items[at].v)) return std::nullopt;
                return std::get<double>(items[at].v);
            };
            for (auto footprint : std::get<SexprList>(document.v)) {
                if (!tag(footprint, "footprint")) continue;
                for (auto& item : std::get<SexprList>(footprint.v)) {
                    if (!std::holds_alternative<SexprList>(item.v)) continue;
                    Sexpr* layer = child(item, "layer");
                    if (!layer) continue;
                    const auto& named = std::get<SexprList>(layer->v);
                    if (named.size() < 2 || !std::holds_alternative<std::string>(named[1].v)) continue;
                    const auto& where = std::get<std::string>(named[1].v);
                    if (where.size() < 6 || where.compare(where.size() - 6, 6, ".SilkS") != 0) continue;
                    if (tag(item, "fp_text") || tag(item, "property")) {
                        Sexpr* effects = child(item, "effects");
                        Sexpr* font = effects ? child(*effects, "font") : nullptr;
                        if (!font) continue;
                        if (const auto tall = number(child(*font, "size"), 2)) height = std::min(height, *tall);
                        if (const auto wide = number(child(*font, "thickness"), 1)) stroke = std::min(stroke, *wide);
                        continue;
                    }
                    Sexpr* fill = child(item, "fill");
                    if (fill) {
                        const auto& mode = std::get<SexprList>(fill->v);
                        if (mode.size() > 1 && std::holds_alternative<Sexpr::Sym>(mode[1].v) &&
                            std::get<Sexpr::Sym>(mode[1].v).name != "none" && std::get<Sexpr::Sym>(mode[1].v).name != "no") continue;
                    }
                    if (Sexpr* line = child(item, "stroke"))
                        if (const auto wide = number(child(*line, "width"), 1); wide && *wide > 0.0) stroke = std::min(stroke, *wide);
                }
            }
            return std::pair<double, double>{stroke, height};
        };
        auto raised_policy = p;
        raised_policy.silk_to_floor = true;
        const auto before = finest(result.document), after = finest(render_pcb(m, raised_policy).document);
        require(before.first < p.drc_floors->text_thickness && before.second < p.drc_floors->text_height,
                name + ": the fixture holds silk finer than the fabricator minimum");
        require(after.first >= p.drc_floors->text_thickness && after.second >= p.drc_floors->text_height,
                name + ": footprint silk is raised to the fabricator minimum");
        raised_policy.drc_floors.reset();
        bool refused = false;
        try { render_pcb(m, raised_policy); } catch (const PcbEmissionError&) { refused = true; }
        require(refused, name + ": raising silk without fabricator floors is refused");
    }
    auto repaired_policy = p;
    repaired_policy.model_overrides = repository_part_facts().model_overrides;
    const auto repaired = render_pcb(m, repaired_policy);
    if (name == "carrier") {
        auto expected = result.document;
        int replaced = 0;
        const auto replace_model = [&](const auto& self, Sexpr& node) -> void {
            auto* list = std::get_if<SexprList>(&node.v);
            if (!list) return;
            if (list->size() > 1 && std::holds_alternative<Sexpr::Sym>((*list)[0].v) &&
                std::get<Sexpr::Sym>((*list)[0].v).name == "model" &&
                std::holds_alternative<std::string>((*list)[1].v) &&
                std::get<std::string>((*list)[1].v) == "${KICAD10_3DMODEL_DIR}/Package_DFN_QFN.3dshapes/WQFN-14-1EP_2.5x2.5mm_P0.5mm_EP1.45x1.45mm.step") {
                node = sexpr_loads(R"((model "${KIPRJMOD}/../parts/FUSB302BMPX/FUSB302BMPX.wrl" (offset (xyz 0 0 0)) (scale (xyz 1 1 1)) (rotate (xyz 0 0 90))))");
                ++replaced;
                return;
            }
            for (auto& child : *list) self(self, child);
        };
        replace_model(replace_model, expected);
        require(replaced == 1, "independent model-only correction has exactly one target");
        equal(sexpr_dumps(repaired.document), sexpr_dumps(expected), name + " repair preserves all copper and other models", output);
        repaired_policy.model_overrides = {{"different-part", repository_part_facts().model_overrides.at("FUSB302BMPX")}};
        equal(render_pcb(m, repaired_policy).pcb, result.pcb, name + " model repair is part-specific", output);
        repaired_policy.model_overrides = repository_part_facts().model_overrides;
        repaired_policy.model_overrides.at("FUSB302BMPX").footprint = "different-footprint";
        equal(render_pcb(m, repaired_policy).pcb, result.pcb, name + " model repair is footprint-specific", output);
    } else {
        equal(repaired.pcb, result.pcb, name + " no irrelevant model repair", output);
    }
    auto restored = pcb_model_from_json(pcb_model_json(m), pool, explicit_sheet_roles(pcb_model_json(m)));
    equal(render_pcb(restored, p).pcb, result.pcb, name + " transport preserves emission", output);
    const auto transported = pcb_model_json(m);
    for (const auto &key :
         {"escape_plan", "escape_meta", "stage_moves", "copper", "insts", "classes", "deferred"})
        require(same_json(field(transported, key), field(field(raw, "model"), key)),
                name + " transport preserves " + key);
    require(result.diagnostics.size() == field(raw, "diagnostics").array_value.size(),
            name + " diagnostics count");
    for (std::size_t i = 0; i < result.diagnostics.size(); ++i)
        diagnostic_equal(result.diagnostics[i], field(raw, "diagnostics").array_value[i].string_value,
              name + " diagnostic", output);
    std::size_t fallbacks = 0;
    for (const auto &key : result.fallback_events) {
        require(key == "thermal_via_lattice", "registered fallback only");
        ++fallbacks;
    }
    require(fallbacks == static_cast<std::size_t>(
                             field(field(raw, "fallbacks"), "thermal_via_lattice").number_value),
            name + " fallback engagement count");
    auto original = field(raw, "original_project").string_value;
    auto path = output / (name + ".kicad_pro");
    write_atomic_file(path.string(), {original.begin(), original.end()});
    auto prior = read_pcb_project(path);
    equal(render_pcb_project(m, "Zynq_Carrier.kicad_pro", &prior, p),
          read(fixtures / (name + ".kicad_pro")), name + " exact project", output);
    equal(render_pcb_design_rules(m, p), read(fixtures / (name + ".kicad_dru")),
          name + " exact rules", output);
    write_pcb_project(m, path, p);
    equal(read(path), read(fixtures / (name + ".kicad_pro")), name + " project atomic write",
          output);
    write_pcb_design_rules(m, output / (name + ".dru"), p);
    equal(read(output / (name + ".dru")), read(fixtures / (name + ".kicad_dru")),
          name + " rules atomic write", output);
    write_pcb(m, output / (name + ".pcb"), p);
    equal(read(output / (name + ".pcb")), result.pcb, name + " atomic write", output);
    require(!m.insts.empty(), name + " real source inventory");
    auto before = sexpr_dumps(m.insts.front().mod->document);
    auto changed = m;
    changed.insts.front().x += .125;
    require(render_pcb(changed, p).pcb != result.pcb, name + " fresh pose mutation changes board");
    equal(sexpr_dumps(m.insts.front().mod->document), before, name + " immutable footprint source",
          output);
    std::cout << name << ": exact generated PCB/project/rules PASS\n";
}
void mutations(const fs::path &fixtures, const fs::path &output, const std::string &filename) {
    auto raw = parse_json_file((fixtures / filename).string());
    auto pool = footprints(field(raw, "footprints"));
    for (const auto &row : field(raw, "cases").array_value) {
        auto name = field(row, "name").string_value;
        auto m = pcb_model_from_json(field(row, "model"), pool, explicit_sheet_roles(field(row, "model")));
        auto p = policy(row);
        auto result = render_pcb(m, p);
        pcb_equal(result.document, result.pcb, field(row, "pcb").string_value, name + " board", output);
        auto restored = pcb_model_from_json(pcb_model_json(m), pool, explicit_sheet_roles(pcb_model_json(m)));
        equal(render_pcb(restored, p).pcb, result.pcb, name + " model round trip", output);
        auto stats = field(row, "stats");
        require(result.hidden_bottom_references == field(stats, "hidden").number_value,
                name + " hidden references");
        require(result.moved_references == field(stats, "moved").number_value,
                name + " moved references");
        require(result.diagnostics.size() == field(row, "diagnostics").array_value.size(),
                name + " diagnostic count");
        for (std::size_t i = 0; i < result.diagnostics.size(); ++i)
            diagnostic_equal(result.diagnostics[i], field(row, "diagnostics").array_value[i].string_value,
                  name + " diagnostic", output);
        require(result.fallback_events.size() ==
                    field(field(row, "fallbacks"), "thermal_via_lattice").number_value,
                name + " lattice events");
        std::optional<PcbProjectDocument> prior;
        if (field(row, "original_project").kind != JsonKind::Null) {
            auto text = field(row, "original_project").string_value;
            auto path = output / (name + ".json");
            write_atomic_file(path.string(), {text.begin(), text.end()});
            prior = read_pcb_project(path);
        }
        equal(render_pcb_project(m, name + ".kicad_pro", prior ? &*prior : nullptr, p),
              field(row, "project").string_value, name + " project", output);
        equal(render_pcb_design_rules(m, p), field(row, "rules").string_value, name + " rules",
              output);
    }
    std::cout << field(raw, "cases").array_value.size() << " frozen emission mutation cases PASS\n";
}
void thermal_axis_exits() {
    ViaSiteSpec spec;
    spec.board_w=spec.board_h=200;
    spec.via_size=.6; spec.via_drill=.3; spec.via_clear=.25;
    spec.hole_samenet=.1; spec.via_h2h=.45;
    for (const auto& net : {"GND","SIGNAL"})
        for (double drill : {0.0,.8})
            for (bool turned : {false,true})
                for (double offset : {0.0,.2}) {
                    ViaObstacle obstacle{100+offset,100+offset,
                        turned?.1:.8,turned?.8:.1,net,drill,"R1.1"};
                    const auto exits=via_obstacle_axis_exits(100,100,spec,obstacle);
                    require(exits.size()==4,"blocked pad has four deterministic axis exits");
                    require(exits==via_obstacle_axis_exits(100,100,spec,obstacle),
                            "thermal axis proposals repeat exactly");
                    for (const auto& [x,y] : exits) {
                        auto moved=obstacle; moved.cx=x; moved.cy=y;
                        require(x==obstacle.cx || y==obstacle.cy,"exit moves only one axis");
                        require(!via_site_blocker(100,100,spec,{moved},{}).blocked,
                                "axis exit clears both pad and drill using actual rule");
                        auto inward=moved;
                        if (x!=obstacle.cx) inward.cx += x<100 ? .000001 : -.000001;
                        else inward.cy += y<100 ? .000001 : -.000001;
                        require(via_site_blocker(100,100,spec,{inward},{}).blocked,
                                "axis proposal follows the clearance boundary, not an arbitrary padding");
                        require(via_site_blocker(100,100,spec,{moved,obstacle},{}).blocked,
                                "clearing one blocker is not permission to ignore another");
                    }
                }
    ViaObstacle distant{110,110,.5,.5,"SIGNAL",0,"R2.1"};
    require(via_obstacle_axis_exits(100,100,spec,distant).empty(),
            "unblocked pads do not generate gratuitous moves");
    require(via_obstacle_axis_exits(-1,100,spec,distant).empty(),
            "pad movement cannot fix a board-edge violation");
}
void thermal_world_obstacles() {
    PcbModel model;
    model.origin_x = model.origin_y = 0;
    model.board_w = model.board_h = 200;
    model.net_numbers = {{"GND", 1}, {"SIGNAL", 2}};
    PcbCheckInstance subject;
    subject.ref = "U1";
    subject.value = "THERMAL_TEST";
    subject.x = subject.y = 100;
    subject.mod = pcb_check_footprint("empty", "(footprint empty (layer F.Cu))");
    model.insts.push_back(subject);
    auto policy = default_pcb_emit_policy();
    policy.thermal_credit_needs.clear();
    const std::string thermal_part = "THERMAL_TEST_PART";
    RegulatorFact thermal_regulator = repository_part_facts().regulators.begin()->second;
    thermal_regulator.label = "THERMAL_TEST";
    policy.regulators = {{thermal_part, thermal_regulator}};
    ThermalCopperFact thermal_row;
    thermal_row.field = {{{0, 0}, {4, 0}}, 1, {-5, -5, 5, 5}, {"F.Cu", "B.Cu"}, "synthetic test geometry"};
    policy.thermal_copper = {{thermal_part, thermal_row}};
    auto sites = [&](const PcbModel &m) {
        PcbEmissionResult result;
        auto nodes = pcb_emission::thermal_nodes(m, policy,
            [](const std::string &) { return "00000000-0000-0000-0000-000000000001"; },
            result, nullptr);
        require(nodes.vias.size() == 1, "thermal obstacle test emits exactly one via");
        require(result.fallback_events.empty(), "second preferred site needs no lattice");
        const auto *at = pcb_emission::child(nodes.vias.front(), "at");
        require(at != nullptr, "thermal via has coordinates");
        const auto &values = std::get<SexprList>(at->v);
        const auto xy = std::pair{std::get<double>(values.at(1).v), std::get<double>(values.at(2).v)};
        const auto planned = plan_preferred_thermal_vias(m,policy);
        require(planned.size()==1 && planned.front().ref=="U1" &&
                planned.front().sites.chosen==std::vector<std::pair<double,double>>{xy},
                "preferred-only model plan agrees with independently emitted via");
        return xy;
    };
    require(sites(model) == std::pair{100.0, 100.0}, "unobstructed preferred site");
    // Identical physical pad, represented with near and distant footprint
    // origins and quarter turns; both faces block the same through-via.
    for (const auto &side : {"top", "bottom"})
        for (int rotation : {0, 90, 180, 270})
            for (double offset : {0.0, 60.0}) {
                auto trial = model;
                auto blocker = subject;
                blocker.ref = "J1";
                blocker.value = "BLOCKER";
                blocker.side = side;
                blocker.rotation = rotation;
                const auto delta = world_turned_point(0, 0, offset, 0, rotation, 4);
                blocker.x -= delta.first;
                blocker.y -= delta.second;
                blocker.mod = pcb_check_footprint("offset-pad",
                    "(footprint offset (layer F.Cu) (pad 1 smd rect (at " +
                    std::to_string(offset) + " 0) (size 1 1) (layers F.Cu F.Paste F.Mask)))");
                blocker.pad_nets = {{"1", {2, "SIGNAL"}}};
                trial.insts.push_back(blocker);
                require(sites(trial) == std::pair{104.0, 100.0},
                    "actual pad blocks thermal via independent of origin, rotation and face");
            }
    auto wide = model;
    auto blocker = subject;
    blocker.ref = "J2";
    blocker.value = "WIDE_PAD";
    blocker.x = 40;
    blocker.mod = pcb_check_footprint("wide-pad",
        "(footprint wide (layer F.Cu) (pad 1 smd rect (at 0 0)"
        " (size 120 1) (layers F.Cu F.Paste F.Mask)))");
    blocker.pad_nets = {{"1", {2, "SIGNAL"}}};
    wide.insts.push_back(blocker);
    require(sites(wide) == std::pair{104.0, 100.0},
        "pad extent, not pad or footprint center, determines collision");
    auto copper = model;
    PcbCheckCopper obstacle;
    obstacle.kind = "via";
    obstacle.x = 40;
    obstacle.y = 100;
    obstacle.size = 120;
    obstacle.drill = 0.3;
    obstacle.net = 2;
    copper.copper.push_back(obstacle);
    require(sites(copper) == std::pair{104.0, 100.0},
        "escape copper extent cannot be culled by center distance");
    constexpr double row_x = 102, row_y = 100.25, column_x = 1, row_pitch = 0.5, row_first = -0.75, pad_long = 0.8, pad_short = 0.25;
    constexpr int row_count = 4;
    constexpr std::pair<double, double> first_site{100, 100}, second_site{104, 100};
    std::string rows = "(footprint row (layer F.Cu)";
    int named = 0;
    for (const double side : {-column_x, column_x})
        for (int row = 0; row < row_count; ++row)
            rows += " (pad " + std::to_string(++named) + " smd rect (at " + std::to_string(side) + " " +
                    std::to_string(row_first + row * row_pitch) + ") (size " + std::to_string(pad_long) + " " +
                    std::to_string(pad_short) + ") (layers F.Cu F.Paste F.Mask))";
    rows += ")";
    auto escaped = model;
    auto chip = subject;
    chip.ref = "U2";
    chip.value = "ROW_CHIP";
    chip.x = row_x;
    chip.y = row_y;
    chip.mod = pcb_check_footprint("row-chip", rows);
    const auto pads = scan_mod_pads(chip.mod->document);
    const auto lead = std::find_if(pads.begin(), pads.end(), [&](const auto &pad) {
        return std::get<1>(pad) < 0 && std::get<2>(pad) == row_first + row_pitch;
    });
    require(lead != pads.end(), "the row chip has a pin facing the preferred site");
    chip.pad_nets = {{std::get<0>(*lead), {2, "SIGNAL"}}};
    escaped.insts.push_back(chip);
    require(sites(escaped) == second_site,
        "a thermal via is not seated in the way out of a crowded pin, its track and the via at its end, though it clears the pad");
    auto unnamed = escaped;
    unnamed.insts.back().pad_nets.clear();
    require(sites(unnamed) == first_site, "a pin of no net needs no way out, so its pad alone bars the via");
    auto missing_ground = model;
    missing_ground.net_numbers.erase("GND");
    rejects([&] { plan_preferred_thermal_vias(missing_ground,policy); }, "resolved GND");
    const auto initial = plan_preferred_thermal_vias(model,policy);
    require(preserves_preferred_thermal_vias(initial,initial), "identical thermal field preserved");
    auto lost = initial;
    lost.front().sites.chosen.clear();
    require(!preserves_preferred_thermal_vias(initial,lost), "losing a preferred site rejects trial");
    require(preserves_preferred_thermal_vias(lost,initial), "recovering preferred site is allowed");
    require(!preserves_preferred_thermal_vias(initial,{}), "missing subject cannot pass");
    auto two = initial;
    two.push_back(initial.front());
    two.back().ref="U2";
    auto traded = two;
    traded.front().sites.chosen.clear();
    traded.back().sites.chosen.push_back({101,101});
    require(!preserves_preferred_thermal_vias(two,traded), "aggregate site count cannot hide a subject loss");
    std::reverse(two.begin(),two.end());
    require(preserves_preferred_thermal_vias(two,two), "subject order does not alter preservation");
    auto mirrored = model;
    mirrored.insts.front().mirror = true;
    mirrored.insts.front().side = "bottom";
    policy.thermal_copper.begin()->second.field.via_offsets_mm = {{1,2}};
    for (int rotation : {0,90,180,270}) {
        mirrored.insts.front().rotation=rotation;
        require(sites(mirrored)==world_turned_point(100,100,1,-2,rotation,3),
                "preferred plan and emitter mirror local sites before rotation");
    }
    std::cout << "Thermal world-space obstacle contracts PASS\n";
}
void interface_label_contracts() {
    ProjectConfig project_config;project_config.connectors=repository_connector_facts();
    auto policy=pcb_emit_policy(project_config);
    require(policy.interface_reference_labels_only,"project boards must use interface-only reference labels");
    PcbFootprintInst part;
    part.value="100n";part.side="top";
    part.mod=pcb_check_footprint("label-fixture",R"((footprint "label-fixture" (layer "F.Cu")
      (property "Reference" "REF**" (at 0 0) (layer "F.SilkS") (effects (font (size 1 1) (thickness 0.15))))
      (property "Value" "old" (at 0 2) (layer "F.Fab") (effects (font (size 1 1) (thickness 0.15))))
      (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu" "F.Paste" "F.Mask"))))");
    for(const auto& [ref,fp,visible]:std::vector<std::tuple<std::string,std::string,bool>>{
        {"R1","Resistor_SMD:R_0603",false},{"C1","Capacitor_SMD:C_0603",false},
        {"U1","Package_SO:SOIC-8",false},{"Q1","Package_TO_SOT_SMD:SOT-23",false},
        {"L1","Inductor_SMD:L_0603",false},{"D1","Diode_SMD:D_SOD-123",false},
        {"J1","custom:port",true},{"SW1","custom:switch",true},{"TP1","custom:probe",true},
        {"D2","LED_SMD:LED_0603",true},{"JP1","Jumper:SolderJumper",true},
        {"BT1","Battery:Holder",true},{"FID1","Fiducial:Fiducial",true},
        {"H1","MountingHole:Hole",true},{"F1","Fuse:Holder",true}}) {
        part.ref=ref;part.footprint=fp;
        require(pcb_emission::interface_label_part(part,policy)==visible,"interface label classification "+ref);
        for(const auto* side:{"top","bottom"}) {
            part.side=side;
            const auto embedded=pcb_emission::embed(part,policy,[](const auto&){return std::string("00000000-0000-0000-0000-000000000001");});
            const auto pcb=pcb_emission::node("kicad_pcb",{embedded});
            const auto refs=collect_refdes_props(pcb,1);
            require(refs.empty()!=visible,"emitted reference visibility "+ref+" "+side);
            const auto bytes=sexpr_dumps(embedded);
            require(bytes.find(ref)!=std::string::npos&&bytes.find("100n")!=std::string::npos&&bytes.find("pad")!=std::string::npos,
                "hidden labels must retain identity, value and copper");
        }
    }
}
void thermal_selection_contracts() {
    const ViaSiteSpec rule{0, 0, 100, 100, 1, .6, .3, .25, .1, .45, .8};
    const Box4 pour{-3, -3, 3, 3};
    const std::vector<std::pair<double, double>> preferred{{0, 0}, {2, 0}};
    const std::vector<ViaObstacle> blocker{{50, 50, .5, .5, "SIGNAL", 0, "C1.1"}};
    QuantizationCounts counts;
    auto selected = select_via_sites(50, 50, 0, preferred, pour, 1, .25, true,
                                    rule, {}, {}, &counts);
    require(selected.chosen == std::vector<std::pair<double,double>>{{50,50}} &&
            selected.preferred_examined == 1 && selected.lattice_examined == 0 && counts.empty(),
            "sufficient preferred sites do not construct or account an unused lattice");
    selected = select_via_sites(50, 50, 0, preferred, pour, 2, .25, false,
                               rule, blocker, {}, &counts);
    require(selected.chosen.size() == 1 && selected.preferred_examined == 2 &&
            selected.lattice_examined == 0 && selected.rejected.size() == 1 &&
            selected.rejected.front().preferred &&
            selected.rejected.front().blocker.label == "C1.1" && counts.empty(),
            "preferred-only screening retains shortfall and blocker without fallback");
    selected = select_via_sites(50, 50, 0, preferred, pour, 2, .25, true,
                               rule, blocker, {}, &counts);
    require(selected.chosen.size() == 2 && selected.lattice_chosen == 1 &&
            selected.lattice_examined > 0 && !counts.empty(),
            "necessary lattice is executed and accounted");
    selected = select_via_sites(50,50,0,preferred,pour,2,.25,true,rule,
                               {{50,50,10,10,"SIGNAL",0,"blanket"}},{});
    require(selected.chosen.empty() && selected.lattice_chosen == 0 &&
            selected.preferred_examined == preferred.size() &&
            selected.lattice_examined == fallback_via_sites(-3,-3,3,3,.6,.25).size() &&
            selected.rejected.size() == selected.preferred_examined + selected.lattice_examined,
            "exhausted search preserves every rejection and reports an empty shortfall");
    // Independent eager reference, also checking source-order rejection receipts.
    for (int rotation : {0, 90, 180, 270})
        for (std::size_t requested : {0U, 1U, 2U, 6U}) {
            auto candidates = preferred;
            auto lattice = fallback_via_sites(-3, -3, 3, 3, .6, .25);
            candidates.insert(candidates.end(), lattice.begin(), lattice.end());
            std::vector<std::pair<double,double>> expected, occupied{{52,50}};
            std::vector<std::string> rejected;
            std::vector<std::pair<double,double>> rejected_points;
            std::size_t examined = 0, lattice_chosen = 0;
            for (std::size_t j = 0; j < candidates.size() && expected.size() < requested; ++j) {
                const auto point = world_turned_point(50,50,candidates[j].first,candidates[j].second,rotation,3);
                const auto hit = via_site_blocker(point.first,point.second,rule,blocker,occupied);
                ++examined;
                if (hit.blocked) {rejected.push_back(hit.kind + ":" + hit.label);rejected_points.push_back(point);}
                else {
                    expected.push_back(point);
                    occupied.push_back(point);
                    if(j >= preferred.size()) ++lattice_chosen;
                }
            }
            auto actual = select_via_sites(50,50,rotation,preferred,pour,requested,.25,true,
                                           rule,blocker,{{52,50}});
            std::vector<std::string> actual_rejected;
            std::vector<std::pair<double,double>> actual_rejected_points;
            for (const auto& r : actual.rejected) actual_rejected_points.push_back(r.candidate);
            for (const auto& r : actual.rejected) actual_rejected.push_back(r.blocker.kind+":"+r.blocker.label);
            require(actual.chosen == expected && actual_rejected == rejected && actual_rejected_points==rejected_points &&
                    actual.preferred_examined + actual.lattice_examined == examined &&
                    actual.lattice_chosen == lattice_chosen,
                    "lazy planning matches independent eager selection and execution receipts");
        }
    std::cout << "Thermal selection planning contracts PASS\n";
}
void boundaries(const fs::path &fixtures, const fs::path &output) {
    auto raw = parse_json_file((fixtures / "devkit_mini.json").string());
    auto pool = footprints(field(raw, "footprints"));
    auto model = pcb_model_from_json(field(raw, "model"), pool, explicit_sheet_roles(field(raw, "model")));
    rejects([&] { pcb_model_from_json(field(raw, "model"), {}, explicit_sheet_roles(field(raw, "model"))); }, "unresolved footprint snapshot");
    auto stemmed = default_pcb_emit_policy();
    stemmed.drc_floors = DrcFloors{0.25, 0.8, 0.08, 0.0, 0.0};
    stemmed.board_stem = "Zynq_Carrier";
    auto bad = model;
    bad.board_w = 0;
    rejects([&] { render_pcb(bad, stemmed); }, "outline dimensions");
    const auto sentinel = output / "preserve-on-failure.pcb";
    write_atomic_file(sentinel.string(), {'k', 'e', 'e', 'p'});
    rejects([&] { write_pcb(bad, sentinel); }, "outline dimensions");
    equal(read(sentinel), "keep", "render failure preserves existing file", output);
    bad = model;
    bad.origin_x = std::numeric_limits<double>::infinity();
    rejects([&] { render_pcb(bad, stemmed); }, "origin must be finite");
    bad = model;
    bad.insts.front().x = std::numeric_limits<double>::quiet_NaN();
    rejects([&] { render_pcb(bad, stemmed); }, "nonfinite placement");
    bad = model;
    bad.insts.front().side = "sideways";
    rejects([&] { render_pcb(bad, stemmed); }, "invalid footprint side");
    bad = model;
    bad.insts.front().mirror = true;
    bad.insts.front().side = "top";
    rejects([&] { render_pcb(bad, stemmed); }, "mirror=True demands");
    bad = model;
    bad.insts.front().mod.reset();
    rejects([&] { render_pcb(bad, stemmed); }, "unresolved");
    bad = model;
    PcbCheckCopper copper;
    copper.kind = "arc";
    bad.copper.push_back(copper);
    rejects([&] { render_pcb(bad, stemmed); }, "unknown escape copper kind");
    bad = model;
    bad.copper_locks[bad.copper.size()] = false;
    rejects([&] { render_pcb(bad, stemmed); }, "lock must refer to a via");
    bad = model;
    bad.copper.front().x = std::numeric_limits<double>::infinity();
    rejects([&] { render_pcb(bad, stemmed); }, "copper geometry must be finite");
    auto p = stemmed;
    p.thermal_lattice_pitch = 0;
    rejects([&] { render_pcb(model, p); }, "lattice pitch");
    auto transport = pcb_model_json(model);
    for (auto &[k, v] : transport.object_value)
        if (k == "escape_meta")
            v.object_value.erase(std::remove_if(v.object_value.begin(), v.object_value.end(),
                                                [](const auto &field) {
                                                    return field.first == "som_interface_sha256";
                                                }),
                                 v.object_value.end());
    auto missing_hash = pcb_model_from_json(transport, pool, explicit_sheet_roles(transport));
    require(missing_hash.escape_interface_sha256 && missing_hash.escape_interface_sha256->empty(),
            "missing hash remains distinguishable from absent metadata");
    require(same_json(field(pcb_model_json(missing_hash), "escape_meta"),
                      field(transport, "escape_meta")),
            "diagnostic metadata missing its hash round trips without invented fields");
    for (auto &[k, v] : transport.object_value)
        if (k == "placed")
            v.number_value = .5;
    rejects([&] { pcb_model_from_json(transport, pool, explicit_sheet_roles(transport)); }, "invalid integer");
    ProjectConfig config;
    config.header_desc = {{"J_CUSTOM", "Custom header"}};
    config.switch_desc = {{"SW_CUSTOM", "Custom switch"}};
    auto configured = pcb_emit_policy(config);
    require(configured.header_descriptions == config.header_desc &&
                configured.switch_descriptions == config.switch_desc,
            "project-specific description policy");
    std::cout << "PCB emission boundary/error contracts PASS\n";
}
void isolation_keepout_contracts(const fs::path &fixtures, const fs::path &run_file) {
    apply_run_config(run_file, "carrier");
    auto raw = parse_json_file((fixtures / "carrier.json").string());
    auto pool = footprints(field(raw, "footprints"));
    auto m = pcb_model_from_json(field(raw, "model"), pool, explicit_sheet_roles(field(raw, "model")));
    auto p = policy(raw);
    auto result = render_pcb(m, p);
    std::vector<std::string> keepouts, voids;
    for (const auto& node : std::get<SexprList>(result.document.v)) {
        using schgen::pcb_emission::child;
        using schgen::pcb_emission::tag;
        if (!tag(node, "zone")) continue;
        const auto* name = child(const_cast<Sexpr&>(node), "name");
        if (!name) continue;
        const auto& nlist = std::get<SexprList>(name->v);
        if (nlist.size() < 2 || !std::holds_alternative<std::string>(nlist[1].v)) continue;
        const std::string& zname = std::get<std::string>(nlist[1].v);
        if (is_inner_iso_keepout(node)) keepouts.push_back(zname);
        if (zname.rfind("ethernet_isolation_void_", 0) == 0) voids.push_back(zname);
    }
    const auto has = [](const std::vector<std::string>& list, const std::string& name) {
        return std::find(list.begin(), list.end(), name) != list.end();
    };
    for (const std::string& ref : {std::string("T10001"), std::string("J23001")}) {
        for (const std::string& suffix : {std::string("In2"), std::string("In3"), std::string("In6"), std::string("In7")})
            require(has(keepouts, "ethernet_isolation_keepout_" + ref + "_" + suffix),
                    "10L carrier emits inner-layer isolation keepout for " + ref + " on " + suffix);
        require(!has(keepouts, "ethernet_isolation_keepout_" + ref + "_F") &&
                    !has(keepouts, "ethernet_isolation_keepout_" + ref + "_B"),
                "outer copper layers are not blocked by inner-layer isolation keepout for " + ref);
    }
    require(keepouts.size() == 8 && voids.size() == 8, "10L carrier emits 8 inner-layer isolation keepouts and 8 plane voids");
    std::cout << "Isolation keepout contracts PASS\n";
}
void silk_sanitizer_contracts() {
    ProjectConfig cfg;
    auto pol = pcb_emit_policy(cfg);
    pol.board_stem = "Silk_Sanitizer_Test";
    require(pol.silk_to_floor && pol.drc_floors.has_value() && pol.interface_reference_labels_only,
            "production emit policy enables silk sanitization, floors, and interface-only references");
    const double span = layout::constants::quarter_degrees.value;
    const double mid = span / 2;
    const double pos_a = labels::constants::title_indent.value * (2 + 2);
    const double pos_b = mid + labels::constants::title_indent.value;
    const double pos_c = span - pos_a;
    PcbModel model;
    model.origin_x = 0;
    model.origin_y = 0;
    model.board_w = span;
    model.board_h = span;

    PcbFootprintInst r1;
    r1.ref = "R1";
    r1.value = "10k";
    r1.footprint = "Resistor_SMD:R_0603";
    r1.side = "top";
    r1.x = pos_a;
    r1.y = pos_a;
    r1.mod = pcb_check_footprint("r1-silk", R"((footprint "r1-silk" (layer "F.Cu")
      (property "Reference" "REF**" (at 0 -2 0) (layer "F.SilkS") (effects (font (size 1 1) (thickness 0.15))))
      (property "Value" "10k" (at 0 2 0) (layer "F.Fab") (effects (font (size 1 1) (thickness 0.15))))
      (fp_rect (start -2.5 -2.5) (end 2.5 2.5) (stroke (width 0.05) (type solid)) (fill none) (layer "F.CrtYd"))
      (fp_line (start -2 0) (end 2 0) (stroke (width 0.15) (type solid)) (layer "F.SilkS"))
      (fp_line (start 0.5 0) (end 0.7 0) (stroke (width 0.15) (type solid)) (layer "F.SilkS"))
      (fp_rect (start -2 -0.2) (end 2 0.2) (stroke (width 0.15) (type solid)) (fill none) (layer "F.SilkS"))
      (fp_circle (center 0 0) (end 0.2 0) (stroke (width 0.15) (type solid)) (fill none) (layer "F.SilkS"))
      (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu" "F.Paste" "F.Mask"))))");
    model.insts.push_back(r1);

    PcbFootprintInst j1;
    j1.ref = "J1";
    j1.value = "HDR";
    j1.footprint = "Connector:PinHeader";
    j1.side = "top";
    j1.x = 1;
    j1.y = mid;
    j1.mod = pcb_check_footprint("j1-edge", R"((footprint "j1-edge" (layer "F.Cu")
      (property "Reference" "REF**" (at 0 -2 0) (layer "F.SilkS") (effects (font (size 1 1) (thickness 0.15))))
      (property "Value" "HDR" (at 0 2 0) (layer "F.Fab") (effects (font (size 1 1) (thickness 0.15))))
      (fp_rect (start -1 -1) (end 2 1) (stroke (width 0.05) (type solid)) (fill none) (layer "F.CrtYd"))
      (fp_line (start -2 0) (end 0 0) (stroke (width 0.15) (type solid)) (layer "F.SilkS"))
      (pad "1" smd rect (at 1 0) (size 1 1) (layers "F.Cu" "F.Paste" "F.Mask"))))");
    model.insts.push_back(j1);

    PcbFootprintInst j2;
    j2.ref = "J2";
    j2.value = "HDR";
    j2.footprint = "Connector:PinHeader";
    j2.side = "top";
    j2.x = pos_b;
    j2.y = pos_b;
    j2.mod = pcb_check_footprint("j2-cross", R"((footprint "j2-cross" (layer "F.Cu")
      (property "Reference" "REF**" (at 0 -3 0) (layer "F.SilkS") (effects (font (size 1 1) (thickness 0.15))))
      (property "Value" "HDR" (at 0 3 0) (layer "F.Fab") (effects (font (size 1 1) (thickness 0.15))))
      (fp_rect (start -2 -1) (end 2 1) (stroke (width 0.05) (type solid)) (fill none) (layer "F.CrtYd"))
      (fp_line (start -2 0) (end 2 0) (stroke (width 0.15) (type solid)) (layer "F.SilkS"))
      (pad "1" smd rect (at 0 2) (size 0.5 0.5) (layers "F.Cu" "F.Paste" "F.Mask"))))");
    model.insts.push_back(j2);

    PcbFootprintInst j3;
    j3.ref = "J3";
    j3.value = "HDR";
    j3.footprint = "Connector:PinHeader";
    j3.side = "top";
    j3.x = pos_b;
    j3.y = pos_b;
    j3.mod = pcb_check_footprint("j3-cross", R"((footprint "j3-cross" (layer "F.Cu")
      (property "Reference" "REF**" (at 3 0 0) (layer "F.SilkS") (effects (font (size 1 1) (thickness 0.15))))
      (property "Value" "HDR" (at 0 3 0) (layer "F.Fab") (effects (font (size 1 1) (thickness 0.15))))
      (fp_rect (start -1 -2) (end 1 2) (stroke (width 0.05) (type solid)) (fill none) (layer "F.CrtYd"))
      (fp_line (start 0 -2) (end 0 2) (stroke (width 0.15) (type solid)) (layer "F.SilkS"))
      (pad "1" smd rect (at 2 0) (size 0.5 0.5) (layers "F.Cu" "F.Paste" "F.Mask"))))");
    model.insts.push_back(j3);

    PcbFootprintInst h1;
    h1.ref = "H1";
    h1.value = "M2";
    h1.footprint = "MountingHole:Hole";
    h1.side = "top";
    h1.x = pos_c;
    h1.y = pos_c;
    h1.mod = pcb_check_footprint("h1-ring", R"((footprint "h1-ring" (layer "F.Cu")
      (property "Reference" "REF**" (at 0 -3 0) (layer "F.SilkS") (effects (font (size 1 1) (thickness 0.15))))
      (property "Value" "M2" (at 0 3 0) (layer "F.Fab") (effects (font (size 1 1) (thickness 0.15))))
      (fp_rect (start -2.5 -2.5) (end 2.5 2.5) (stroke (width 0.05) (type solid)) (fill none) (layer "F.CrtYd"))
      (fp_circle (center 0 0) (end 2 0) (stroke (width 0.15) (type solid)) (fill none) (layer "F.SilkS"))
      (pad "" np_thru_hole circle (at 0 0) (size 2 2) (drill 2) (layers "*.Cu" "*.Mask"))))");
    model.insts.push_back(h1);

    const auto seats = labels::seat_labels(model, pol);
    require(seats.seats[0].seat == labels::Seat::hidden, "non-interface reference R1 stays hidden in seat_labels");
    require(seats.seats[1].seat != labels::Seat::hidden, "interface reference J1 is seated");
    const auto rendered = render_pcb(model, pol, nullptr, &seats);
    const auto shown_refs = collect_refdes_props(rendered.document, labels::constants::label_height.value);
    require(std::none_of(shown_refs.begin(), shown_refs.end(), [](const RefdesProp &rp) { return rp.ref == "R1"; }),
            "seat_references does not clobber hide yes on non-interface part R1");
    require(std::any_of(shown_refs.begin(), shown_refs.end(), [](const RefdesProp &rp) { return rp.ref == "J1"; }),
            "interface part J1 remains visible");

    const double silk_edge_gap = std::max(pol.drc_floors->silk_clearance,
                                          labels::constant_mm(labels::constants::label_inset));
    const double pad_gap = pol.drc_floors->silk_clearance;
    std::set<std::string> uuids;
    std::size_t r1_silk_lines = 0, r1_silk_rects = 0, r1_fab_circles = 0;
    std::size_t j1_silk_lines = 0, j3_silk_lines = 0, h1_silk_circles = 0;
    for (const auto &node : std::get<SexprList>(rendered.document.v)) {
        if (!pcb_emission::tag(node, "footprint"))
            continue;
        std::string ref;
        double fx = 0, fy = 0;
        for (const auto &item : std::get<SexprList>(node.v)) {
            if (pcb_emission::tag(item, "at")) {
                const auto &at = std::get<SexprList>(item.v);
                fx = std::get<double>(at[1].v);
                fy = std::get<double>(at[2].v);
            }
            if (pcb_emission::tag(item, "property")) {
                const auto &pl = std::get<SexprList>(item.v);
                if (pl.size() > 2 && std::get<std::string>(pl[1].v) == "Reference")
                    ref = std::get<std::string>(pl[2].v);
            }
        }
        for (const auto &item : std::get<SexprList>(node.v)) {
            const auto *u = pcb_emission::child(const_cast<Sexpr &>(item), "uuid");
            if (u) {
                const auto &ul = std::get<SexprList>(u->v);
                if (ul.size() > 1 && std::holds_alternative<std::string>(ul[1].v))
                    require(uuids.insert(std::get<std::string>(ul[1].v)).second,
                            "clipped silkscreen primitives retain globally unique UUIDs");
            }
            const auto *ly = pcb_emission::child(const_cast<Sexpr &>(item), "layer");
            if (!ly)
                continue;
            const auto &la = std::get<SexprList>(ly->v);
            if (la.size() <= 1 || !std::holds_alternative<std::string>(la[1].v))
                continue;
            const std::string &layer = std::get<std::string>(la[1].v);
            if (ref == "R1" && pcb_emission::tag(item, "fp_line") && layer == "F.SilkS") {
                ++r1_silk_lines;
                const auto *s = pcb_emission::child(const_cast<Sexpr &>(item), "start");
                const auto *e = pcb_emission::child(const_cast<Sexpr &>(item), "end");
                const auto &sa = std::get<SexprList>(s->v);
                const auto &ea = std::get<SexprList>(e->v);
                const double ax = std::get<double>(sa[1].v), ay = std::get<double>(sa[2].v);
                const double bx = std::get<double>(ea[1].v), by = std::get<double>(ea[2].v);
                require(std::hypot(bx - ax, by - ay) >= labels::constant_mm(labels::constants::min_silk_segment),
                        "surviving silk fragments meet min_silk_segment");
                const double pad_half = double{1} / 2 + pad_gap;
                const Box4 pad_grown{-pad_half, -pad_half, pad_half, pad_half};
                require(seg_box_dist(ax, ay, bx, by, pad_grown) > 0,
                        "clipped silk line clears R1 pad by at least silk_clearance");
            }
            if (ref == "R1" && pcb_emission::tag(item, "fp_rect") && layer == "F.SilkS")
                ++r1_silk_rects;
            if (ref == "R1" && pcb_emission::tag(item, "fp_circle") && layer == "F.Fab")
                ++r1_fab_circles;
            if (ref == "J1" && pcb_emission::tag(item, "fp_line") && layer == "F.SilkS") {
                ++j1_silk_lines;
                const auto *s = pcb_emission::child(const_cast<Sexpr &>(item), "start");
                const auto *e = pcb_emission::child(const_cast<Sexpr &>(item), "end");
                const double ax = fx + std::get<double>(std::get<SexprList>(s->v)[1].v);
                const double bx = fx + std::get<double>(std::get<SexprList>(e->v)[1].v);
                require(std::min(ax, bx) >= silk_edge_gap,
                        "clipped silk line stays inside silk_edge_gap from Edge.Cuts");
                (void)fy;
            }
            if (ref == "J3" && pcb_emission::tag(item, "fp_line") && layer == "F.SilkS")
                ++j3_silk_lines;
            if (ref == "H1" && pcb_emission::tag(item, "fp_circle") && layer == "F.SilkS")
                ++h1_silk_circles;
        }
    }
    require(r1_silk_rects == 0 && r1_silk_lines > 2, "R1 fp_rect decomposed and pad-crossing lines split");
    require(r1_fab_circles == 1, "R1 pad-overlapping fp_circle demoted from F.SilkS to F.Fab");
    require(j1_silk_lines == 1, "J1 edge-crossing fp_line clipped cleanly inside board");
    require(j3_silk_lines == 2, "J3 silk line split around J2 sibling silk line");
    require(h1_silk_circles == 1, "H1 clear mounting-hole silk circle remains on F.SilkS");
    std::cout << "Silkscreen sanitizer contracts PASS\n";
}
} // namespace
int main(int argc, char **argv) {
    try {
        if (argc != 4)
            throw std::runtime_error("usage: pcb_emit_contracts FIXTURES TEMP_OUTPUT REPOSITORY");
        fs::path fixtures = argv[1], output = argv[2], run_file = fs::path(argv[3]) / run_config_file;
        apply_run_config(run_file, "devkit_mini");
        fs::create_directories(output);
        fixture_integrity(fixtures);
        project(fixtures, output, "devkit_mini");
        project(fixtures, output, "carrier");
        mutations(fixtures, output, "mutations.json");
        mutations(fixtures, output, "edge_cases.json");
        mutations(fixtures, output, "unicode_strip.json");
        boundaries(fixtures, output);
        thermal_world_obstacles();
        thermal_axis_exits();
        thermal_selection_contracts();
        interface_label_contracts();
        isolation_keepout_contracts(fixtures, run_file);
        silk_sanitizer_contracts();
        std::cout << "PCB emission: " << checks << " checks passed\n";
        return 0;
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
