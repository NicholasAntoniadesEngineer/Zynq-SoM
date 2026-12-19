#include "schgen/run_config.hpp"
#include "sheet_roles_fixture.hpp"
#include "schgen/atomic_file.hpp"
#include "schgen/board_pcb.hpp"
#include "schgen/constraints.hpp"
#include "schgen/pcb_emit.hpp"
#include "schgen/label_seats.hpp"
#include "schgen/route_bridge.hpp"
#include "schgen/route_check.hpp"
#include "schgen/stackup.hpp"
#include "connector_facts_fixture.hpp"
#include "schgen/thermal_via_planning.hpp"
#include "../src/pcb/pcb_emit_internal.hpp"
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
void inductor_and_fiducial_keepout_contracts() {
    constexpr NamedConstant fid_x{"fid_x", 30.0, "mm", "test", "fiducial centre x"};
    constexpr NamedConstant fid_y{"fid_y", 30.0, "mm", "test", "fiducial centre y"};
    constexpr NamedConstant fid_intrude{"fid_intrude", 1.1, "mm", "test", "offset inside fiducial optical guard"};
    constexpr NamedConstant fid_clear{"fid_clear", 2.2, "mm", "test", "offset outside fiducial optical guard"};
    constexpr NamedConstant ind_x{"ind_x", 15.0, "mm", "test", "inductor centre x"};
    constexpr NamedConstant ind_y{"ind_y", 15.0, "mm", "test", "inductor centre y"};
    constexpr NamedConstant ind_span{"ind_span", 6.0, "mm", "test", "test track half-span across inductor core"};
    [[maybe_unused]] constexpr std::array fixture_registry{fid_x, fid_y, fid_intrude, fid_clear, ind_x, ind_y, ind_span};
    const std::string pcb_text = R"((kicad_pcb
      (layers (0 "F.Cu" signal) (31 "B.Cu" signal) (44 "Edge.Cuts" user))
      (setup (stackup (layer "F.Cu" (thickness 0.035)) (layer "dielectric 1" (thickness 1.5)) (layer "B.Cu" (thickness 0.035))))
      (net 0 "") (net 1 "SW") (net 2 "+5V") (net 3 "STM32_NRST")
      (gr_rect (start 0 0) (end 50 50) (layer "Edge.Cuts"))
      (footprint "L_PWR" (layer "B.Cu") (at 15 15 90)
        (property "Reference" "L4001")
        (pad "1" smd rect (at -3.3 0 90) (size 3.0 6.7) (layers "B.Cu" "B.Mask") (net 1 "SW"))
        (pad "2" smd rect (at 3.3 0 90) (size 3.0 6.7) (layers "B.Cu" "B.Mask") (net 2 "+5V")))
      (footprint "L_0603" (layer "F.Cu") (at 40 15 0)
        (property "Reference" "L2")
        (pad "1" smd rect (at -0.8 0) (size 0.8 0.9) (layers "F.Cu" "F.Mask") (net 1 "SW"))
        (pad "2" smd rect (at 0.8 0) (size 0.8 0.9) (layers "F.Cu" "F.Mask") (net 2 "+5V")))
      (footprint "Fiducial_1mm" (layer "F.Cu") (at 30 30)
        (property "Reference" "FID4")
        (pad "" smd circle (at 0 0) (size 1 1) (layers "F.Cu" "F.Mask") (solder_mask_margin 0.5) (clearance 0.6)))
    ))";
    const std::string pro_text = R"({
      "board": {"design_settings": {"rules": {"min_copper_edge_clearance": 0.3, "min_hole_clearance": 0.2, "min_hole_to_hole": 0.4, "min_track_width": 0.1}}},
      "net_settings": {"classes": [{"name": "Default", "track_width": 0.15, "clearance": 0.15, "via_diameter": 0.45, "via_drill": 0.3}]}
    })";
    const route::Board board = route::board_from_pcb(sexpr_loads(pcb_text), parse_json_text(pro_text));
    const route::World world(board);
    const auto has_ko = [&](const std::string &owner) {
        return std::any_of(board.fixed.begin(), board.fixed.end(),
                           [&](const route::Item &it) { return it.kind == route::ItemKind::keepout && it.owner == owner; });
    };
    require(has_ko("inductor_core_keepout_L4001"), "2-pad power inductor L4001 emits same-face ferrite core keepout");
    require(!has_ko("inductor_core_keepout_L2"), "small 0603 inductor below min span emits no core keepout");
    require(board.iso_allows("inductor_core_keepout_L4001", 0) && board.iso_allows("inductor_core_keepout_L4001", 1),
            "inductor core keepout allows the inductor's own two nets");
    require(!board.iso_allows("inductor_core_keepout_L4001", 2),
            "inductor core keepout blocks foreign signal STM32_NRST");
    const route::Point core_a{layout::to_nm(ind_x.value - ind_span.value), layout::to_nm(ind_y.value)};
    const route::Point core_b{layout::to_nm(ind_x.value + ind_span.value), layout::to_nm(ind_y.value)};
    require(world.conflict(route::track(board, 2, 1, core_a, core_b)).has_value(),
            "foreign signal STM32_NRST on B.Cu is blocked under L4001 ferrite core");
    require(world.conflict(route::track(board, 2, 0, core_a, core_b)).has_value(),
            "inductor ferrite core keepout on B.Cu also blocks foreign signal STM32_NRST on opposite face F.Cu");
    route::Item sense_track = route::track(board, 0, 0, core_a, core_b);
    sense_track.sense = true;
    require(world.conflict(sense_track).has_value(),
            "inductor ferrite core keepout blocks Kelvin sense track even on inductor's own net");
    const route::Point fid_bad_a{layout::to_nm(fid_x.value - ind_span.value), layout::to_nm(fid_y.value + fid_intrude.value)};
    const route::Point fid_bad_b{layout::to_nm(fid_x.value + ind_span.value), layout::to_nm(fid_y.value + fid_intrude.value)};
    require(world.conflict(route::track(board, 2, 0, fid_bad_a, fid_bad_b)).has_value(),
            "trace intruding into fiducial optical vision mask margin is blocked");
    require(world.conflict(route::via(board, 2, {layout::to_nm(fid_x.value + fid_intrude.value), layout::to_nm(fid_y.value)})).has_value(),
            "via intruding into fiducial optical vision mask margin is blocked");
    const route::Point fid_ok_a{layout::to_nm(fid_x.value - ind_span.value), layout::to_nm(fid_y.value + fid_clear.value)};
    const route::Point fid_ok_b{layout::to_nm(fid_x.value + ind_span.value), layout::to_nm(fid_y.value + fid_clear.value)};
    require(!world.conflict(route::track(board, 2, 0, fid_ok_a, fid_ok_b)).has_value(),
            "trace outside fiducial optical vision clearance zone is allowed");
    std::cout << "Inductor and fiducial keepout contracts PASS\n";
}
void stackup_2l_4l_isolation_contracts() {
    constexpr NamedConstant board_span{"board_span", 60.0, "mm", "test", "square test board size"};
    constexpr NamedConstant part_xy{"part_xy", 30.0, "mm", "test", "isolated part placement centre"};
    constexpr NamedConstant copper_mm{"copper_mm", 0.035, "mm", "test", "standard 1 oz copper thickness"};
    constexpr NamedConstant dielec_mm{"dielec_mm", 0.2, "mm", "test", "dielectric thickness"};
    constexpr NamedConstant core_mm{"core_mm", 1.2, "mm", "test", "core thickness"};
    constexpr NamedConstant er_val{"er_val", 4.2, "ratio", "test", "FR4 relative permittivity"};
    constexpr NamedConstant thick_mm{"thick_mm", 1.6, "mm", "test", "overall board thickness"};
    constexpr NamedConstant cross_half{"cross_half", 8.0, "mm", "test", "half-length of foreign track crossing barrier"};
    [[maybe_unused]] constexpr std::array stack_registry{board_span, part_xy, copper_mm, dielec_mm, core_mm, er_val, thick_mm, cross_half};
    const Stackup saved = board_stackup();
    struct Restore {
        Stackup prior;
        ~Restore() { select_stackup(std::move(prior)); }
    } restore{saved};
    const auto part_facts = repository_part_facts();
    const auto iso_entry = part_facts.isolation.begin();
    require(iso_entry != part_facts.isolation.end(), "repository defines at least one isolation part fact");
    PcbModel model;
    model.origin_x = 0;
    model.origin_y = 0;
    model.board_w = board_span.value;
    model.board_h = board_span.value;
    model.net_numbers = {{"GND", 1}, {"MDI0_P", 2}, {"FOREIGN", 2 + 1}};
    PcbFootprintInst magnetics;
    magnetics.ref = "T10001";
    magnetics.value = iso_entry->first;
    magnetics.footprint = "Transformer:Iso";
    magnetics.side = "top";
    magnetics.x = part_xy.value;
    magnetics.y = part_xy.value;
    magnetics.mod = pcb_check_footprint("iso-test", R"((footprint "iso-test" (layer "F.Cu")
      (property "Reference" "REF**" (at 0 -4 0) (layer "F.SilkS") (effects (font (size 1 1) (thickness 0.15))))
      (property "Value" "ISO" (at 0 4 0) (layer "F.Fab") (effects (font (size 1 1) (thickness 0.15))))
      (fp_rect (start -4 -3) (end 4 3) (stroke (width 0.1) (type solid)) (fill none) (layer "F.Fab"))
      (fp_rect (start -4.5 -3.5) (end 4.5 3.5) (stroke (width 0.05) (type solid)) (fill none) (layer "F.CrtYd"))
      (pad "1" smd rect (at -3 0) (size 1 1) (layers "F.Cu" "F.Paste" "F.Mask"))
      (pad "2" smd rect (at 3 0) (size 1 1) (layers "F.Cu" "F.Paste" "F.Mask"))))");
    magnetics.pad_nets = {{"1", {2, "MDI0_P"}}, {"2", {2, "MDI0_P"}}};
    model.insts.push_back(magnetics);
    ProjectConfig cfg;
    auto pol = pcb_emit_policy(cfg);
    pol.board_stem = "Iso_2L_4L_Test";
    pol.isolation = repository_part_facts().isolation;

    Stackup two_l = saved;
    two_l.thickness_mm = thick_mm.value;
    two_l.copper = {{0, "F.Cu", CopperRole::signal, copper_mm.value, "F"},
                    {1, "B.Cu", CopperRole::signal, copper_mm.value, "B"}};
    two_l.dielectric = {{"dielectric 1", "core", "FR4", core_mm.value, er_val.value, 0}};

    Stackup four_l = saved;
    four_l.thickness_mm = thick_mm.value;
    four_l.copper = {{0, "F.Cu", CopperRole::signal, copper_mm.value, "F"},
                     {1, "In1.Cu", CopperRole::ground, copper_mm.value, "In1"},
                     {2, "In2.Cu", CopperRole::power, copper_mm.value, "In2"},
                     {2 + 1, "B.Cu", CopperRole::signal, copper_mm.value, "B"}};
    four_l.dielectric = {{"dielectric 1", "prepreg", "FR4", dielec_mm.value, er_val.value, 0},
                         {"dielectric 2", "core", "FR4", core_mm.value, er_val.value, 1},
                         {"dielectric 3", "prepreg", "FR4", dielec_mm.value, er_val.value, 2}};

    for (const auto &[label, stack] : std::vector<std::pair<std::string, Stackup>>{{"2L", two_l}, {"4L", four_l}}) {
        select_stackup(stack);
        const auto emitted = render_pcb(model, pol);
        const std::string pro = render_pcb_project(model, "iso.kicad_pro", nullptr, pol);
        const route::Board board = route::board_from_pcb(sexpr_loads(emitted.pcb), parse_json_text(pro));
        const route::World world(board);
        const auto has_ko = [&](const std::string &owner) {
            return std::any_of(board.fixed.begin(), board.fixed.end(),
                               [&](const route::Item &it) { return it.kind == route::ItemKind::keepout && it.owner == owner; });
        };
        require(has_ko("ethernet_isolation_outer_T10001_F.Cu") && has_ko("ethernet_isolation_outer_T10001_B.Cu"),
                label + " stackup creates outer-layer isolation keepouts on F.Cu and B.Cu");
        const int foreign_idx = 2;
        const int own_idx = 1;
        require(board.iso_allows("ethernet_isolation_outer_T10001_F.Cu", own_idx),
                label + " outer isolation keepout allows isolated component's own net");
        require(!board.iso_allows("ethernet_isolation_outer_T10001_F.Cu", foreign_idx),
                label + " outer isolation keepout blocks foreign nets");
        const route::Point pa{layout::to_nm(part_xy.value - cross_half.value), layout::to_nm(part_xy.value)};
        const route::Point pb{layout::to_nm(part_xy.value + cross_half.value), layout::to_nm(part_xy.value)};
        require(world.conflict(route::track(board, foreign_idx, 0, pa, pb)).has_value() &&
                    world.conflict(route::track(board, foreign_idx, board.rules.layers.size() - 1, pa, pb)).has_value(),
                label + " foreign copper crossing isolation barrier on F.Cu or B.Cu is blocked");
    }
    std::cout << "2L and 4L isolation barrier contracts PASS\n";
}
void descriptor_near_and_outside_som_contracts() {
    constexpr NamedConstant board_w{"board_w", 80.0, "mm", "test", "descriptor test board width"};
    constexpr NamedConstant board_h{"board_h", 80.0, "mm", "test", "descriptor test board height"};
    constexpr NamedConstant som_x0{"som_x0", 20.0, "mm", "test", "SoM keepout left edge"};
    constexpr NamedConstant som_y0{"som_y0", 20.0, "mm", "test", "SoM keepout top edge"};
    constexpr NamedConstant som_x1{"som_x1", 60.0, "mm", "test", "SoM keepout right edge"};
    constexpr NamedConstant som_y1{"som_y1", 60.0, "mm", "test", "SoM keepout bottom edge"};
    constexpr NamedConstant sw_x{"sw_x", 15.0, "mm", "test", "switch centre x beside SoM"};
    constexpr NamedConstant sw_y{"sw_y", 40.0, "mm", "test", "switch centre y beside SoM"};
    constexpr NamedConstant hdr_x{"hdr_x", 65.0, "mm", "test", "header centre x beside SoM"};
    constexpr NamedConstant hdr_y{"hdr_y", 40.0, "mm", "test", "header centre y beside SoM"};
    [[maybe_unused]] constexpr std::array desc_registry{board_w, board_h, som_x0, som_y0, som_x1, som_y1, sw_x, sw_y, hdr_x, hdr_y};
    ProjectConfig cfg;
    cfg.header_desc = {{"J1", "JTAG: Zynq PS"}};
    cfg.switch_desc = {{"SW1", "RST"}};
    auto pol = pcb_emit_policy(cfg);
    pol.board_stem = "Descriptor_Proximity_Test";
    PcbModel model;
    model.origin_x = 0;
    model.origin_y = 0;
    model.board_w = board_w.value;
    model.board_h = board_h.value;
    model.som_keepout = Box4{som_x0.value, som_y0.value, som_x1.value, som_y1.value};
    model.som_core = model.som_keepout;

    PcbFootprintInst sw;
    sw.ref = "SW1";
    sw.value = "SW_Push";
    sw.footprint = "Button_Switch:SW";
    sw.side = "top";
    sw.x = sw_x.value;
    sw.y = sw_y.value;
    sw.mod = pcb_check_footprint("sw-near", R"((footprint "sw-near" (layer "F.Cu")
      (property "Reference" "REF**" (at 0 -2 0) (layer "F.SilkS") (effects (font (size 1 1) (thickness 0.15))))
      (property "Value" "SW" (at 0 2 0) (layer "F.Fab") (effects (font (size 1 1) (thickness 0.15))))
      (fp_rect (start -2 -2) (end 2 2) (stroke (width 0.05) (type solid)) (fill none) (layer "F.CrtYd"))
      (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu" "F.Paste" "F.Mask"))))");
    model.insts.push_back(sw);

    PcbFootprintInst hdr;
    hdr.ref = "J1";
    hdr.value = "Conn_01x04";
    hdr.footprint = "Connector:PinHeader";
    hdr.side = "top";
    hdr.x = hdr_x.value;
    hdr.y = hdr_y.value;
    hdr.mod = sw.mod;
    model.insts.push_back(hdr);

    const auto rendered = render_pcb(model, pol);
    std::size_t found_desc = 0;
    for (const auto &node : std::get<SexprList>(rendered.document.v)) {
        if (!pcb_emission::tag(node, "gr_text")) continue;
        const auto &items = std::get<SexprList>(node.v);
        if (items.size() <= 1 || !std::holds_alternative<std::string>(items[1].v)) continue;
        const std::string &txt = std::get<std::string>(items[1].v);
        if (txt == labels::module_title) continue;
        const auto *at = pcb_emission::child(const_cast<Sexpr &>(node), "at");
        require(at != nullptr, "descriptor gr_text has coordinates");
        const auto &at_list = std::get<SexprList>(at->v);
        const double tx = std::get<double>(at_list[1].v), ty = std::get<double>(at_list[2].v);
        const Box4 tbox = text_box(txt, tx, ty, labels::constants::label_height.value, 0);
        require(!rects_intersect_open(tbox, *model.som_keepout),
                "functional silkscreen descriptor " + txt + " must not sit inside SoM mating keepout");
        const double target_x = txt == "RST" ? sw_x.value : hdr_x.value;
        const double target_y = txt == "RST" ? sw_y.value : hdr_y.value;
        const double dist = std::hypot(tx - target_x, ty - target_y);
        require(dist <= labels::constants::descriptor_max_reach.value + labels::constants::title_indent.value,
                "functional silkscreen descriptor " + txt + " sits near its target part");
        ++found_desc;
    }
    require(found_desc == 2, "both functional descriptors emitted cleanly outside SoM");
    std::cout << "Functional silkscreen descriptor proximity contracts PASS\n";
}
void fast_speed_and_route_setup_contracts() {
    constexpr NamedConstant i2c_hz{"i2c_hz", 400e3, "Hz", "test", "I2C fast mode frequency"};
    constexpr NamedConstant slow_hz{"slow_hz", 9.99e6, "Hz", "test", "just below 10 MHz fast threshold"};
    constexpr NamedConstant edge_hz{"edge_hz", 10e6, "Hz", "test", "exact 10 MHz fast threshold"};
    constexpr NamedConstant spi_hz{"spi_hz", 50e6, "Hz", "test", "50 MHz high-speed SPI clock"};
    constexpr NamedConstant sw_floor{"sw_floor", 1.5, "A", "test", "switching-node and surge-TVS minimum current floor"};
    constexpr NamedConstant eps{"eps", 1e-9, "A", "test", "floating-point current equality tolerance"};
    constexpr NamedConstant usb_z{"usb_z", 90.0, "ohm", "test", "USB differential impedance"};
    constexpr NamedConstant usb_w{"usb_w", 0.15, "mm", "test", "USB differential trace width"};
    [[maybe_unused]] constexpr std::array speed_registry{i2c_hz, slow_hz, edge_hz, spi_hz, sw_floor, eps, usb_z, usb_w};
    CircuitPortIr port;
    port.kind = "i2c";
    port.has_speed_hz = true;
    port.speed_hz = static_cast<std::int32_t>(i2c_hz.value);
    require(!port_fast(port), "400 kHz I2C port is not marked fast");
    port.kind = "single";
    port.speed_hz = static_cast<std::int32_t>(slow_hz.value);
    require(!port_fast(port), "9.99 MHz single-ended port is below fast speed floor");
    port.speed_hz = static_cast<std::int32_t>(edge_hz.value);
    require(port_fast(port), "10 MHz single-ended port is marked fast");
    port.speed_hz = static_cast<std::int32_t>(spi_hz.value);
    require(port_fast(port), "50 MHz single-ended port is marked fast");

    BoardPcbStage stage;
    CircuitSheetIr sheet;
    sheet.name = "power_usb";
    CircuitPartIr p_reg;
    p_reg.ref = "U4001";
    CircuitPartIr p_ind;
    p_ind.ref = "L4001";
    CircuitPartIr p_tvs;
    p_tvs.ref = "D3001";
    CircuitPartIr p_esd;
    p_esd.ref = "U1";
    CircuitPartIr p_conn;
    p_conn.ref = "J1";
    sheet.parts = {p_reg, p_ind, p_tvs, p_esd, p_conn};
    CircuitNetIr n_dp{"USB_DP", "port", {{"U1", "6"}}};
    CircuitNetIr n_dm{"USB_DM", "port", {{"U1", "4"}}};
    CircuitNetIr n_dp_c{"USB_DP_CONN", "signal", {{"J1", "A6"}, {"U1", "1"}}};
    CircuitNetIr n_dm_c{"USB_DM_CONN", "signal", {{"J1", "A7"}, {"U1", "3"}}};
    CircuitNetIr n_gnd{"GND", "ground", {{"U1", "2"}, {"D3001", "2"}}};
    CircuitNetIr n_vbus{"+VBUS_IN", "power", {{"D3001", "1"}}};
    sheet.nets = {n_dp, n_dm, n_dp_c, n_dm_c, n_gnd, n_vbus};
    CircuitPortIr usb_p;
    usb_p.net = "USB_DP";
    usb_p.kind = "usb_hs_pair";
    usb_p.pair_with = "USB_DM";
    usb_p.has_pair_with = true;
    sheet.port_types = {usb_p};
    CircuitServiceIr protect;
    protect.part = "U1";
    protect.role = "protect";
    sheet.layout.serves = {protect};
    stage.circuits = {{"power_usb", {}, sheet}};
    stage.inputs.floorplan.project.route_seeds = 1;

    PcbModel &m = stage.placement.model;
    m.net_numbers = {{"GND", 1}, {"+5V_REG", 2}, {"+VBUS_IN", 2 + 1}, {"Net-(U4001-SW)", 2 + 2},
                     {"USB_DP", 2 + 2 + 1}, {"USB_DM", 2 + 2 + 2},
                     {"/power_usb/USB_DP_CONN", 2 + 2 + 2 + 1}, {"/power_usb/USB_DM_CONN", 2 + 2 + 2 + 2}};
    m.netclass_of = {{"+5V_REG", "POWER"}, {"+VBUS_IN", "POWER"},
                     {"USB_DP", "DP90_USB"}, {"USB_DM", "DP90_USB"},
                     {"/power_usb/USB_DP_CONN", "DP90_USB"}, {"/power_usb/USB_DM_CONN", "DP90_USB"}};
    m.classes["DP90_USB"] = DifferentialGeometry{static_cast<int>(usb_z.value), usb_w.value, usb_w.value, "test"};

    PcbCheckInstance reg;
    reg.ref = "U4001";
    reg.sheet = "power_usb";
    reg.part_class = PartClass::integrated_circuit;
    reg.pad_nets = {{"10", {2 + 2, "Net-(U4001-SW)"}}};
    PcbCheckInstance ind;
    ind.ref = "L4001";
    ind.sheet = "power_usb";
    ind.part_class = PartClass::inductor;
    ind.pad_nets = {{"1", {2 + 2, "Net-(U4001-SW)"}}, {"2", {2, "+5V_REG"}}};
    PcbCheckInstance tvs;
    tvs.ref = "D3001";
    tvs.sheet = "power_usb";
    tvs.part_class = PartClass::diode;
    tvs.mod = pcb_check_footprint("smb-tvs", R"((footprint "smb-tvs" (layer "F.Cu")
      (pad "1" smd roundrect (at -2.15 0) (size 2.5 2.3) (layers "F.Cu" "F.Mask" "F.Paste"))
      (pad "2" smd roundrect (at 2.15 0) (size 2.5 2.3) (layers "F.Cu" "F.Mask" "F.Paste"))))");
    tvs.pad_nets = {{"1", {2 + 1, "+VBUS_IN"}}, {"2", {1, "GND"}}};
    PcbCheckInstance esd;
    esd.ref = "U1";
    esd.sheet = "power_usb";
    esd.part_class = PartClass::integrated_circuit;
    esd.pad_nets = {{"6", {2 + 2 + 1, "USB_DP"}}, {"4", {2 + 2 + 2, "USB_DM"}},
                    {"1", {2 + 2 + 2 + 1, "/power_usb/USB_DP_CONN"}},
                    {"3", {2 + 2 + 2 + 2, "/power_usb/USB_DM_CONN"}}, {"2", {1, "GND"}}};
    PcbCheckInstance conn;
    conn.ref = "J1";
    conn.sheet = "power_usb";
    conn.part_class = PartClass::connector;
    conn.pad_nets = {{"A6", {2 + 2 + 2 + 1, "/power_usb/USB_DP_CONN"}},
                     {"A7", {2 + 2 + 2 + 2, "/power_usb/USB_DM_CONN"}}};
    m.insts = {reg, ind, tvs, esd, conn};

    const route::RunSetup setup = route::read_setup(parse_json_text(board_route_setup(stage)));
    require(std::abs(setup.pin_current.at("U4001.10") - sw_floor.value) < eps.value &&
                std::abs(setup.pin_current.at("L4001.1") + sw_floor.value) < eps.value,
            "buck switching node carries balanced 1.5 A minimum current floor");
    require(setup.pin_current.at("D3001.2") >= sw_floor.value - eps.value,
            "high-power SMB surge TVS GND pad carries >= 1.5 A multi-via surge floor");
    const std::pair<std::string, std::string> conn_pair{"/power_usb/USB_DM_CONN", "/power_usb/USB_DP_CONN"};
    require(std::find(setup.pairs.begin(), setup.pairs.end(), conn_pair) != setup.pairs.end(),
            "series ESD continuation adds connector-side USB differential pair to setup.pairs");
    require(std::find(setup.bound.begin(), setup.bound.end(), "/power_usb/USB_DP_CONN") != setup.bound.end() &&
                std::find(setup.bound.begin(), setup.bound.end(), "/power_usb/USB_DM_CONN") != setup.bound.end(),
            "series ESD continuation marks connector-side USB pair nets as bound");
    std::cout << "Fast speed and route setup contracts PASS\n";
}
void series_pair_hierarchical_and_multihop_contracts() {
    constexpr NamedConstant usb_z{"usb_z", 90.0, "ohm", "test", "USB differential impedance"};
    constexpr NamedConstant pcie_z{"pcie_z", 100.0, "ohm", "test", "PCIe differential impedance"};
    constexpr NamedConstant diff_w{"diff_w", 0.15, "mm", "test", "differential trace width"};
    constexpr NamedConstant expected_pairs{"expected_pairs", 3, "pairs", "test", "expected total continuations across USB-C and two-hop PCIe"};
    [[maybe_unused]] constexpr std::array cont_registry{usb_z, pcie_z, diff_w, expected_pairs};

    CircuitSheetIr usb_sheet;
    usb_sheet.name = "usb";
    usb_sheet.nets = {
        {"USB_DP", "port", {{"U1", "6"}}},
        {"USB_DM", "port", {{"U1", "4"}}},
        {"USB_DP_CONN", "signal", {{"U1", "1"}, {"J1", "A6"}, {"J1", "B6"}}},
        {"USB_DM_CONN", "signal", {{"U1", "3"}, {"J1", "A7"}, {"J1", "B7"}}},
        {"USB_UART_VBUS", "port", {{"U1", "5"}, {"J1", "A4"}, {"C1", "1"}}},
        {"VBUS_FILT", "signal", {{"U1", "7"}, {"J1", "B4"}, {"C2", "1"}}},
        {"GND", "ground", {{"U1", "2"}, {"J1", "A1"}, {"C1", "2"}, {"C2", "2"}}},
    };
    CircuitPortIr usb_pair;
    usb_pair.net = "USB_DP";
    usb_pair.kind = "usb_hs_pair";
    usb_pair.pair_with = "USB_DM";
    usb_pair.has_pair_with = true;
    usb_sheet.port_types = {usb_pair};
    CircuitServiceIr usb_protect;
    usb_protect.part = "U1";
    usb_protect.role = "protect";
    usb_sheet.layout.serves = {usb_protect};

    CircuitSheetIr pcie_sheet;
    pcie_sheet.name = "pcie";
    pcie_sheet.nets = {
        {"PCIE_TXP", "port", {{"U10", "1"}, {"C10", "1"}}},
        {"PCIE_TXN", "port", {{"U10", "2"}, {"C11", "1"}}},
        {"TXP_AC", "signal", {{"C10", "2"}, {"U20", "1"}}},
        {"TXN_AC", "signal", {{"C11", "2"}, {"U20", "2"}}},
        {"TXP_CONN", "signal", {{"U20", "4"}, {"J20", "1"}}},
        {"TXN_CONN", "signal", {{"U20", "5"}, {"J20", "2"}}},
        {"GND", "ground", {{"U20", "3"}}},
    };
    CircuitPortIr pcie_pair;
    pcie_pair.net = "PCIE_TXP";
    pcie_pair.kind = "diff_pair";
    pcie_pair.pair_with = "PCIE_TXN";
    pcie_pair.has_pair_with = true;
    pcie_sheet.port_types = {pcie_pair};
    CircuitServiceIr pcie_protect;
    pcie_protect.part = "U20";
    pcie_protect.role = "protect";
    pcie_sheet.layout.serves = {pcie_protect};

    PcbModel model;
    int next_net = 1;
    const auto add_net = [&](const std::string &name) {
        const int id = next_net++;
        model.net_numbers.emplace(name, id);
        return std::make_pair(id, name);
    };
    const auto n_gnd = add_net("GND");
    const auto n_usb_dp = add_net("USB_DP");
    const auto n_usb_dm = add_net("USB_DM");
    const auto n_usb_dp_c = add_net("/usb/USB_DP_CONN");
    const auto n_usb_dm_c = add_net("/usb/USB_DM_CONN");
    const auto n_vbus = add_net("USB_UART_VBUS");
    const auto n_vbus_filt = add_net("/usb/VBUS_FILT");
    const auto n_pcie_p = add_net("PCIE_TXP");
    const auto n_pcie_n = add_net("PCIE_TXN");
    const auto n_txp_ac = add_net("/pcie/TXP_AC");
    const auto n_txn_ac = add_net("/pcie/TXN_AC");
    const auto n_txp_c = add_net("/pcie/TXP_CONN");
    const auto n_txn_c = add_net("/pcie/TXN_CONN");

    model.netclass_of = {{"USB_DP", "DP90_USB"}, {"USB_DM", "DP90_USB"},
                         {"PCIE_TXP", "DP100_DIFF"}, {"PCIE_TXN", "DP100_DIFF"}};
    model.classes["DP90_USB"] = DifferentialGeometry{static_cast<int>(usb_z.value), diff_w.value, diff_w.value, "test"};
    model.classes["DP100_DIFF"] = DifferentialGeometry{static_cast<int>(pcie_z.value), diff_w.value, diff_w.value, "test"};

    PcbCheckInstance u_esd;
    u_esd.ref = "U1";
    u_esd.sheet = "usb";
    u_esd.part_class = PartClass::integrated_circuit;
    u_esd.pad_nets = {{"1", n_usb_dp_c}, {"2", n_gnd}, {"3", n_usb_dm_c}, {"4", n_usb_dm},
                      {"5", n_vbus}, {"6", n_usb_dp}, {"7", n_vbus_filt}};
    PcbCheckInstance j_usbc;
    j_usbc.ref = "J1";
    j_usbc.sheet = "usb";
    j_usbc.part_class = PartClass::connector;
    j_usbc.pad_nets = {{"A6", n_usb_dp_c}, {"B6", n_usb_dp_c}, {"A7", n_usb_dm_c}, {"B7", n_usb_dm_c},
                       {"A4", n_vbus}, {"B4", n_vbus_filt}, {"A1", n_gnd}};
    PcbCheckInstance c_vbus;
    c_vbus.ref = "C1";
    c_vbus.sheet = "usb";
    c_vbus.part_class = PartClass::capacitor;
    c_vbus.pad_nets = {{"1", n_vbus}, {"2", n_gnd}};
    PcbCheckInstance c_filt;
    c_filt.ref = "C2";
    c_filt.sheet = "usb";
    c_filt.part_class = PartClass::capacitor;
    c_filt.pad_nets = {{"1", n_vbus_filt}, {"2", n_gnd}};

    PcbCheckInstance u_soc;
    u_soc.ref = "U10";
    u_soc.sheet = "pcie";
    u_soc.part_class = PartClass::integrated_circuit;
    u_soc.pad_nets = {{"1", n_pcie_p}, {"2", n_pcie_n}};
    PcbCheckInstance c_ac_p;
    c_ac_p.ref = "C10";
    c_ac_p.sheet = "pcie";
    c_ac_p.part_class = PartClass::capacitor;
    c_ac_p.pad_nets = {{"1", n_pcie_p}, {"2", n_txp_ac}};
    PcbCheckInstance c_ac_n;
    c_ac_n.ref = "C11";
    c_ac_n.sheet = "pcie";
    c_ac_n.part_class = PartClass::capacitor;
    c_ac_n.pad_nets = {{"1", n_pcie_n}, {"2", n_txn_ac}};
    PcbCheckInstance u_pcie_esd;
    u_pcie_esd.ref = "U20";
    u_pcie_esd.sheet = "pcie";
    u_pcie_esd.part_class = PartClass::integrated_circuit;
    u_pcie_esd.pad_nets = {{"1", n_txp_ac}, {"2", n_txn_ac}, {"3", n_gnd}, {"4", n_txp_c}, {"5", n_txn_c}};
    PcbCheckInstance j_pcie;
    j_pcie.ref = "J20";
    j_pcie.sheet = "pcie";
    j_pcie.part_class = PartClass::connector;
    j_pcie.pad_nets = {{"1", n_txp_c}, {"2", n_txn_c}};
    model.insts = {u_esd, j_usbc, c_vbus, c_filt, u_soc, c_ac_p, c_ac_n, u_pcie_esd, j_pcie};

    const std::vector<CircuitSheetIr> sheets{usb_sheet, pcie_sheet};
    const SheetIndex index{};
    const auto conts = series_pair_continuations(sheets, index, model);
    require(conts.size() == static_cast<std::size_t>(expected_pairs.value),
            "hierarchical search finds USB-C shorted-pin continuation plus two-hop AC-cap to ESD to connector");
    const auto has_cont = [&](const std::string &a, const std::string &b, const std::string &cls) {
        return std::any_of(conts.begin(), conts.end(), [&](const SeriesPairContinuation &c) {
            return c.one == a && c.two == b && c.net_class == cls;
        });
    };
    require(has_cont("/usb/USB_DM_CONN", "/usb/USB_DP_CONN", "DP90_USB"),
            "USB-C shorted A6/B6 and A7/B7 continuation matches DP90_USB despite VBUS and decoupled rail on ESD");
    require(has_cont("/pcie/TXN_AC", "/pcie/TXP_AC", "DP100_DIFF"),
            "hop 1 through matched AC coupling capacitors propagates DP100_DIFF");
    require(has_cont("/pcie/TXN_CONN", "/pcie/TXP_CONN", "DP100_DIFF"),
            "hop 2 through ESD to connector propagates DP100_DIFF");
    propagate_series_pair_classes(sheets, index, model);
    require(model.netclass_of.at("/usb/USB_DP_CONN") == "DP90_USB" &&
                model.netclass_of.at("/usb/USB_DM_CONN") == "DP90_USB",
            "propagate_series_pair_classes updates USB-C connector netclasses");
    require(model.netclass_of.at("/pcie/TXP_AC") == "DP100_DIFF" &&
                model.netclass_of.at("/pcie/TXN_AC") == "DP100_DIFF" &&
                model.netclass_of.at("/pcie/TXP_CONN") == "DP100_DIFF" &&
                model.netclass_of.at("/pcie/TXN_CONN") == "DP100_DIFF",
            "propagate_series_pair_classes updates all multi-hop PCIe netclasses");
    require(model.netclass_of.count("USB_UART_VBUS") == 0 && model.netclass_of.count("/usb/VBUS_FILT") == 0,
            "excluded VBUS port and capacitor-decoupled rail never receive differential netclasses");
    std::cout << "Hierarchical multi-hop series pair continuation contracts PASS\n";
}
void inductor_fab_body_keepout_contracts() {
    constexpr NamedConstant ind_x{"ind_x", 20.0, "mm", "test", "inductor centre x"};
    constexpr NamedConstant ind_y{"ind_y", 20.0, "mm", "test", "inductor centre y"};
    constexpr NamedConstant perim_y{"perim_y", 23.5, "mm", "test", "perimeter track y inside 8x8 Fab body but outside pads"};
    constexpr NamedConstant track_half{"track_half", 6.0, "mm", "test", "foreign track half-length"};
    constexpr NamedConstant pad_x{"pad_x", 17.0, "mm", "test", "pad 1 centre x"};
    constexpr NamedConstant exit_y0{"exit_y0", 22.0, "mm", "test", "own-net exit start y at pad edge"};
    constexpr NamedConstant exit_y1{"exit_y1", 26.0, "mm", "test", "own-net exit end y outside Fab body"};
    [[maybe_unused]] constexpr std::array fab_registry{ind_x, ind_y, perim_y, track_half, pad_x, exit_y0, exit_y1};
    const std::string pcb_text = R"((kicad_pcb
      (layers (0 "F.Cu" signal) (31 "B.Cu" signal) (44 "Edge.Cuts" user))
      (setup (stackup (layer "F.Cu" (thickness 0.035)) (layer "dielectric 1" (thickness 1.5)) (layer "B.Cu" (thickness 0.035))))
      (net 0 "") (net 1 "SW") (net 2 "+5V") (net 3 "FOREIGN_SIG")
      (gr_rect (start 0 0) (end 50 50) (layer "Edge.Cuts"))
      (footprint "L_8x8" (layer "F.Cu") (at 20 20 0)
        (property "Reference" "L4002")
        (fp_rect (start -4 -4) (end 4 4) (stroke (width 0.1) (type solid)) (fill none) (layer "F.Fab"))
        (pad "1" smd rect (at -3.0 0) (size 2.0 4.0) (layers "F.Cu" "F.Mask") (net 1 "SW"))
        (pad "2" smd rect (at 3.0 0) (size 2.0 4.0) (layers "F.Cu" "F.Mask") (net 2 "+5V")))
    ))";
    const std::string pro_text = R"({
      "board": {"design_settings": {"rules": {"min_copper_edge_clearance": 0.3, "min_hole_clearance": 0.2, "min_hole_to_hole": 0.4, "min_track_width": 0.1}}},
      "net_settings": {"classes": [{"name": "Default", "track_width": 0.15, "clearance": 0.15, "via_diameter": 0.45, "via_drill": 0.3}]}
    })";
    const route::Board board = route::board_from_pcb(sexpr_loads(pcb_text), parse_json_text(pro_text));
    const route::World world(board);
    const route::Point pa{layout::to_nm(ind_x.value - track_half.value), layout::to_nm(perim_y.value)};
    const route::Point pb{layout::to_nm(ind_x.value + track_half.value), layout::to_nm(perim_y.value)};
    require(world.conflict(route::track(board, 2, 0, pa, pb)).has_value(),
            "foreign track clipping outer perimeter of 8x8 inductor Fab body on F.Cu is blocked");
    require(world.conflict(route::track(board, 2, 1, pa, pb)).has_value(),
            "full-body inductor keepout on F.Cu also blocks foreign transit track on opposite face B.Cu");
    const route::Point own_a{layout::to_nm(pad_x.value), layout::to_nm(exit_y0.value)};
    const route::Point own_b{layout::to_nm(pad_x.value), layout::to_nm(exit_y1.value)};
    require(!world.conflict(route::track(board, 0, 0, own_a, own_b)).has_value(),
            "inductor own net exits freely across full-body Fab keepout");
    std::cout << "Full-body inductor Fab keepout contracts PASS\n";
}
void descriptor_shortening_and_tight_anchor_contracts() {
    constexpr NamedConstant board_w{"board_w", 60.0, "mm", "test", "descriptor test board width"};
    constexpr NamedConstant board_h{"board_h", 60.0, "mm", "test", "descriptor test board height"};
    constexpr NamedConstant sw_x{"sw_x", 20.0, "mm", "test", "boot switch centre x"};
    constexpr NamedConstant sw_y{"sw_y", 20.0, "mm", "test", "boot switch centre y"};
    constexpr NamedConstant wall_dx{"wall_dx", 6.0, "mm", "test", "horizontal wall offset around boot switch"};
    constexpr NamedConstant wall_dy{"wall_dy", 5.0, "mm", "test", "vertical wall offset above boot switch"};
    constexpr NamedConstant locked_x{"locked_x", 45.0, "mm", "test", "hemmed-in switch centre x"};
    constexpr NamedConstant locked_y{"locked_y", 45.0, "mm", "test", "hemmed-in switch centre y"};
    constexpr NamedConstant cage_off{"cage_off", 4.5, "mm", "test", "blocking wall offset around hemmed-in switch"};
    [[maybe_unused]] constexpr std::array anchor_registry{
        board_w, board_h, sw_x, sw_y, wall_dx, wall_dy, locked_x, locked_y, cage_off};
    ProjectConfig cfg;
    cfg.switch_desc = {{"SW1", "BOOT: 1=QSPI 0=JTAG 2=SD"}, {"SW2", "LOCKED"}};
    auto pol = pcb_emit_policy(cfg);
    pol.board_stem = "Descriptor_Shorten_Test";
    PcbModel model;
    model.origin_x = 0;
    model.origin_y = 0;
    model.board_w = board_w.value;
    model.board_h = board_h.value;
    const auto sw_fp = pcb_check_footprint("sw-anchor", R"((footprint "sw-anchor" (layer "F.Cu")
      (property "Reference" "REF**" (at 0 -2 0) (layer "F.SilkS") (effects (font (size 1 1) (thickness 0.15))))
      (property "Value" "SW" (at 0 2 0) (layer "F.Fab") (effects (font (size 1 1) (thickness 0.15))))
      (fp_rect (start -2 -2) (end 2 2) (stroke (width 0.05) (type solid)) (fill none) (layer "F.CrtYd"))
      (fp_rect (start -2 -2) (end 2 2) (stroke (width 0.1) (type solid)) (fill none) (layer "F.Fab"))
      (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu" "F.Paste" "F.Mask"))))");
    const auto wall_fp = pcb_check_footprint("ic-wall", R"((footprint "ic-wall" (layer "F.Cu")
      (property "Reference" "REF**" (at 0 -3 0) (layer "F.SilkS") (effects (font (size 1 1) (thickness 0.15))))
      (property "Value" "IC" (at 0 3 0) (layer "F.Fab") (effects (font (size 1 1) (thickness 0.15))))
      (fp_rect (start -3 -3) (end 3 3) (stroke (width 0.05) (type solid)) (fill none) (layer "F.CrtYd"))
      (fp_rect (start -3 -3) (end 3 3) (stroke (width 0.1) (type solid)) (fill none) (layer "F.Fab"))
      (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu" "F.Paste" "F.Mask"))))");
    const auto add_part = [&](const std::string &ref, PartClass kind, double x, double y, const PcbCheckFootprintPtr &fp) {
        PcbFootprintInst inst;
        inst.ref = ref;
        inst.value = ref;
        inst.footprint = "Test:" + ref;
        inst.side = "top";
        inst.part_class = kind;
        inst.x = x;
        inst.y = y;
        inst.mod = fp;
        model.insts.push_back(std::move(inst));
    };
    add_part("SW1", PartClass::control_switch, sw_x.value, sw_y.value, sw_fp);
    add_part("U1", PartClass::integrated_circuit, sw_x.value - wall_dx.value, sw_y.value, wall_fp);
    add_part("U2", PartClass::integrated_circuit, sw_x.value + wall_dx.value, sw_y.value, wall_fp);
    add_part("U3", PartClass::integrated_circuit, sw_x.value, sw_y.value - wall_dy.value, wall_fp);
    add_part("U4", PartClass::integrated_circuit, sw_x.value - wall_dx.value, sw_y.value + wall_dy.value, wall_fp);
    add_part("U5", PartClass::integrated_circuit, sw_x.value + wall_dx.value, sw_y.value + wall_dy.value, wall_fp);

    add_part("SW2", PartClass::control_switch, locked_x.value, locked_y.value, sw_fp);
    add_part("U6", PartClass::integrated_circuit, locked_x.value - cage_off.value, locked_y.value, wall_fp);
    add_part("U7", PartClass::integrated_circuit, locked_x.value + cage_off.value, locked_y.value, wall_fp);
    add_part("U8", PartClass::integrated_circuit, locked_x.value, locked_y.value - cage_off.value, wall_fp);
    add_part("U9", PartClass::integrated_circuit, locked_x.value, locked_y.value + cage_off.value, wall_fp);
    add_part("U10", PartClass::integrated_circuit, locked_x.value - cage_off.value, locked_y.value - cage_off.value, wall_fp);
    add_part("U11", PartClass::integrated_circuit, locked_x.value + cage_off.value, locked_y.value - cage_off.value, wall_fp);
    add_part("U12", PartClass::integrated_circuit, locked_x.value - cage_off.value, locked_y.value + cage_off.value, wall_fp);
    add_part("U13", PartClass::integrated_circuit, locked_x.value + cage_off.value, locked_y.value + cage_off.value, wall_fp);

    const auto rendered = render_pcb(model, pol);
    bool saw_boot_short = false;
    bool saw_boot_long = false;
    bool saw_locked = false;
    const Box4 sw1_court = pcb_emission::courtyard(model.insts.front());
    const double body_guard = labels::constant_mm(labels::constants::part_body_guard);
    for (const auto &node : std::get<SexprList>(rendered.document.v)) {
        if (!pcb_emission::tag(node, "gr_text")) continue;
        const auto &items = std::get<SexprList>(node.v);
        if (items.size() <= 1 || !std::holds_alternative<std::string>(items[1].v)) continue;
        const std::string &txt = std::get<std::string>(items[1].v);
        if (txt == "BOOT") {
            saw_boot_short = true;
            const auto *at = pcb_emission::child(const_cast<Sexpr &>(node), "at");
            require(at != nullptr, "shortened BOOT descriptor has placement");
            const auto &at_list = std::get<SexprList>(at->v);
            const double tx = std::get<double>(at_list[1].v), ty = std::get<double>(at_list[2].v);
            const double dx = std::max({tx - sw1_court.x1, sw1_court.x0 - tx, double{0}});
            const double dy = std::max({ty - sw1_court.y1, sw1_court.y0 - ty, double{0}});
            require(std::hypot(dx, dy) <= labels::constants::descriptor_tight_reach.value,
                    "shortened BOOT descriptor stays tightly anchored within descriptor_tight_reach");
            const Box4 tbox = text_box(txt, tx, ty, pol.drc_floors->text_height, labels::constants::label_margin.value);
            for (std::size_t idx = 1; idx < model.insts.size(); ++idx)
                require(!rects_intersect_open(tbox, grow_rect(pcb_emission::body_box(model.insts[idx]), body_guard)),
                        "shortened BOOT descriptor clears neighbor bodies by part_body_guard");
        } else if (txt.rfind("BOOT:", 0) == 0) {
            saw_boot_long = true;
        } else if (txt == "LOCKED") {
            saw_locked = true;
        }
    }
    require(saw_boot_short && !saw_boot_long,
            "colon-qualified descriptor shortens to BOOT to stay tightly anchored beside SW1");
    require(!saw_locked,
            "hemmed-in descriptor omits instead of falling back outside descriptor_tight_reach");
    std::cout << "Descriptor shortening and tight anchor contracts PASS\n";
}
void bus_match_setup_and_verify_contracts() {
    route::RunSetup setup;
    setup.search.pitch = layout::to_nm(0.1);
    setup.search.budget = 250000;
    setup.passes = 4;
    setup.orders = 1;
    setup.references = {"GND"};
    setup.bus_match = {
        {"BUS:SDIO", layout::to_nm(2.5), {{"SD_CLK"}, {"SD_CMD"}, {"SD_D0"}, {"SD_D1"}}},
        {"PAIR_BUS:LVDS", layout::to_nm(1.5), {{"LVDS0_P", "LVDS0_N"}, {"LVDS1_P", "LVDS1_N"}}},
    };
    const std::string encoded = route::setup_text(setup);
    require(encoded.find("\"bus_match\"") != std::string::npos,
            "setup_text must serialize non-empty RunSetup::bus_match");
    const route::RunSetup restored = route::read_setup(parse_json_text(encoded));
    require(restored.bus_match == setup.bus_match,
            "read_setup must round-trip both single-ended and differential RunSetup::bus_match entries identically");

    const std::string legacy_json = R"({
      "schema": "schgen.route.setup/1",
      "pitch_mm": 0.1,
      "passes": 4,
      "search_budget": 250000,
      "route_seeds": 1,
      "pairs_only": false,
      "via_in_pad": true,
      "reference_nets": ["GND"],
      "class_layers": {},
      "pin_current_a": {},
      "pair_skew_mm": {},
      "pairs": [],
      "continuous_reference": [],
      "taps": {}
    })";
    const route::RunSetup legacy = route::read_setup(parse_json_text(legacy_json));
    require(legacy.bus_match.empty(),
            "legacy route_setup.json without bus_match key must parse cleanly with empty bus_match");

    route::Board board;
    board.outline = {0, 0, layout::to_nm(36.0), layout::to_nm(18.0)};
    board.rules.layers = {
        {"F.Cu", route::LayerKind::signal, route::no_net, {}, {}, layout::to_nm(0.035), layout::to_nm(0.1)},
        {"B.Cu", route::LayerKind::signal, route::no_net, {}, {}, layout::to_nm(0.035), 0},
    };
    board.rules.classes = {{"Default", layout::to_nm(0.15), layout::to_nm(0.15), 0}};
    board.rules.vias = {{"through", layout::to_nm(0.45), layout::to_nm(0.3), 0, 1}};
    board.rules.edge_clearance = layout::to_nm(0.3);
    board.rules.hole_clearance = layout::to_nm(0.2);
    board.rules.hole_spacing = layout::to_nm(0.2);
    board.rules.least_track = layout::to_nm(0.1);
    board.rules.pad_vias = true;
    board.nets = {{"D0", 0}, {"D1", 0}};
    const auto make_pad = [](int net, double x, double y, const std::string &owner) {
        const route::Nm cx = layout::to_nm(x), cy = layout::to_nm(y), half = layout::to_nm(0.25);
        return route::Item{route::ItemKind::pad, net, 0, 0, route::rectangle({cx - half, cy - half, cx + half, cy + half}), 0, owner};
    };
    board.fixed.push_back(make_pad(0, 4.0, 6.0, "U1.1"));
    board.fixed.push_back(make_pad(0, 14.0, 6.0, "U2.1"));
    board.fixed.push_back(make_pad(1, 4.0, 12.0, "U1.2"));
    board.fixed.push_back(make_pad(1, 24.0, 12.0, "U2.2"));
    board.bus_matches = {{"BUS:VERIFY", layout::to_nm(2.0), {{0}, {1}}}};
    board.validate();

    const std::vector<route::Item> skewed_copper{
        route::track(board, 0, 0, {layout::to_nm(4.0), layout::to_nm(6.0)}, {layout::to_nm(14.0), layout::to_nm(6.0)}),
        route::track(board, 1, 0, {layout::to_nm(4.0), layout::to_nm(12.0)}, {layout::to_nm(24.0), layout::to_nm(12.0)}),
    };
    const route::CheckReport skewed = route::verify(board, skewed_copper);
    require(skewed.ok() && skewed.bus_skews.size() == 1,
            "verify must populate CheckReport::bus_skews when a BusMatchGroup exceeds tolerance");
    require(skewed.bus_skews.front().find("BUS:VERIFY") != std::string::npos,
            "CheckReport::bus_skews entry must identify the violating bus match group");

    route::Board matched_board = board;
    matched_board.fixed.back() = make_pad(1, 15.0, 12.0, "U2.2");
    matched_board.validate();
    const std::vector<route::Item> matched_copper{
        route::track(matched_board, 0, 0, {layout::to_nm(4.0), layout::to_nm(6.0)}, {layout::to_nm(14.0), layout::to_nm(6.0)}),
        route::track(matched_board, 1, 0, {layout::to_nm(4.0), layout::to_nm(12.0)}, {layout::to_nm(15.0), layout::to_nm(12.0)}),
    };
    const route::CheckReport matched = route::verify(matched_board, matched_copper);
    require(matched.ok() && matched.bus_skews.empty(),
            "verify must leave CheckReport::bus_skews empty when BusMatchGroup is within tolerance");
    std::cout << "Bus match setup and verify contracts PASS\n";
}
void fptext_overlap_demotion_contracts() {
    constexpr NamedConstant board_span{"board_span", 40.0, "mm", "test", "square test board span"};
    constexpr NamedConstant sw_xy{"sw_xy", 20.0, "mm", "test", "switch footprint centre coordinate"};
    [[maybe_unused]] constexpr std::array fptext_registry{board_span, sw_xy};
    ProjectConfig cfg;
    auto pol = pcb_emit_policy(cfg);
    pol.board_stem = "Fptext_Overlap_Test";
    PcbModel model;
    model.origin_x = 0;
    model.origin_y = 0;
    model.board_w = board_span.value;
    model.board_h = board_span.value;
    PcbFootprintInst sw;
    sw.ref = "SW1";
    sw.value = "SW_DIP";
    sw.footprint = "Button_Switch:SW_DIP";
    sw.side = "top";
    sw.x = sw_xy.value;
    sw.y = sw_xy.value;
    sw.mod = pcb_check_footprint("sw-fptext", R"((footprint "sw-fptext" (layer "F.Cu")
      (property "Reference" "REF**" (at 0 -6 0) (layer "F.SilkS") (effects (font (size 1 1) (thickness 0.15))))
      (property "Value" "SW_DIP" (at 0 6 0) (layer "F.Fab") (effects (font (size 1 1) (thickness 0.15))))
      (fp_rect (start -6 -5) (end 6 5) (stroke (width 0.05) (type solid)) (fill none) (layer "F.CrtYd"))
      (fp_text user "ON" (at 0 0 0) (layer "F.SilkS") (effects (font (size 0.8 0.8) (thickness 0.15))))
      (fp_text user "ON" (at 0 1.0 0) (layer "F.SilkS") (effects (font (size 0.8 0.8) (thickness 0.15))))
      (fp_text user "1" (at 0 4.0 0) (layer "F.SilkS") (effects (font (size 0.8 0.8) (thickness 0.15))))
      (pad "1" smd rect (at -5 0) (size 1 1) (layers "F.Cu" "F.Paste" "F.Mask"))))");
    model.insts.push_back(std::move(sw));

    const auto rendered = render_pcb(model, pol);
    std::size_t on_silk = 0, on_fab = 0, clear_silk = 0;
    for (const auto &node : std::get<SexprList>(rendered.document.v)) {
        if (!pcb_emission::tag(node, "footprint"))
            continue;
        for (const auto &item : std::get<SexprList>(node.v)) {
            if (!pcb_emission::tag(item, "fp_text"))
                continue;
            const auto &tl = std::get<SexprList>(item.v);
            if (tl.size() <= 2 || !std::holds_alternative<std::string>(tl[2].v))
                continue;
            const std::string &text = std::get<std::string>(tl[2].v);
            const auto *ly = pcb_emission::child(const_cast<Sexpr &>(item), "layer");
            if (!ly)
                continue;
            const auto &la = std::get<SexprList>(ly->v);
            if (la.size() <= 1 || !std::holds_alternative<std::string>(la[1].v))
                continue;
            const std::string &layer = std::get<std::string>(la[1].v);
            if (text == "ON" && layer == "F.SilkS")
                ++on_silk;
            else if (text == "ON" && layer == "F.Fab")
                ++on_fab;
            else if (text == "1" && layer == "F.SilkS")
                ++clear_silk;
        }
    }
    require(on_silk == 1 && on_fab == 1,
            "colliding fp_text within silk_clearance is demoted to F.Fab while first remains on F.SilkS");
    require(clear_silk == 1, "well-separated fp_text remains on F.SilkS");
    std::cout << "fp_text silk_overlap demotion contracts PASS\n";
}
void edge_adjacent_wide_descriptor_slides_inward_intact_contracts() {
    constexpr NamedConstant board_span{"board_span", 60.0, "mm", "test", "square test board span"};
    constexpr NamedConstant sw_x{"sw_x", 5.5, "mm", "test", "edge-adjacent switch centre x near left board edge"};
    constexpr NamedConstant sw_y{"sw_y", 6.0, "mm", "test", "edge-adjacent switch centre y near top board edge"};
    constexpr NamedConstant sw_half_w{"sw_half_w", 3.0, "mm", "test", "switch courtyard half width"};
    [[maybe_unused]] constexpr std::array edge_slide_registry{board_span, sw_x, sw_y, sw_half_w};
    ProjectConfig cfg;
    cfg.switch_desc = {{"SW1", "BOOT: DFU BSEL0 BSEL1"}};
    auto pol = pcb_emit_policy(cfg);
    pol.board_stem = "Descriptor_Edge_Slide_Test";
    PcbModel model;
    model.origin_x = 0;
    model.origin_y = 0;
    model.board_w = board_span.value;
    model.board_h = board_span.value;
    PcbFootprintInst sw;
    sw.ref = "SW1";
    sw.value = "SW_DIP";
    sw.footprint = "Button_Switch:SW_DIP";
    sw.side = "top";
    sw.part_class = PartClass::control_switch;
    sw.x = sw_x.value;
    sw.y = sw_y.value;
    sw.mod = pcb_check_footprint("sw-edge-wide", R"((footprint "sw-edge-wide" (layer "F.Cu")
      (property "Reference" "REF**" (at 0 -2 0) (layer "F.SilkS") (effects (font (size 1 1) (thickness 0.15))))
      (property "Value" "SW_DIP" (at 0 2 0) (layer "F.Fab") (effects (font (size 1 1) (thickness 0.15))))
      (fp_rect (start -3 -2) (end 3 2) (stroke (width 0.05) (type solid)) (fill none) (layer "F.CrtYd"))
      (fp_rect (start -3 -2) (end 3 2) (stroke (width 0.1) (type solid)) (fill none) (layer "F.Fab"))
      (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu" "F.Paste" "F.Mask"))))");
    model.insts.push_back(std::move(sw));

    const auto rendered = render_pcb(model, pol);
    bool saw_full = false;
    bool saw_truncated = false;
    const Box4 sw_court = pcb_emission::courtyard(model.insts.front());
    const double edge_gap = std::max(pol.drc_floors->silk_clearance,
                                     labels::constant_mm(labels::constants::label_inset));
    for (const auto &node : std::get<SexprList>(rendered.document.v)) {
        if (!pcb_emission::tag(node, "gr_text"))
            continue;
        const auto &items = std::get<SexprList>(node.v);
        if (items.size() <= 1 || !std::holds_alternative<std::string>(items[1].v))
            continue;
        const std::string &txt = std::get<std::string>(items[1].v);
        if (txt == "BOOT: DFU BSEL0 BSEL1") {
            saw_full = true;
            const auto *at = pcb_emission::child(const_cast<Sexpr &>(node), "at");
            require(at != nullptr, "intact edge-adjacent BOOT descriptor has placement");
            const auto &at_list = std::get<SexprList>(at->v);
            const double tx = std::get<double>(at_list[1].v);
            const double ty = std::get<double>(at_list[2].v);
            require(tx > sw_x.value + sw_half_w.value,
                    "wide edge-adjacent BOOT descriptor slides inward beyond switch half-width");
            const double dx = std::max({tx - sw_court.x1, sw_court.x0 - tx, double{0}});
            const double dy = std::max({ty - sw_court.y1, sw_court.y0 - ty, double{0}});
            require(std::hypot(dx, dy) <= labels::constants::descriptor_tight_reach.value,
                    "inward-slid BOOT descriptor stays within descriptor_tight_reach");
            const Box4 tbox = text_box(txt, tx, ty, pol.drc_floors->text_height, labels::constants::label_margin.value);
            require(tbox.x0 >= edge_gap && tbox.y0 >= edge_gap &&
                        tbox.x1 <= board_span.value - edge_gap && tbox.y1 <= board_span.value - edge_gap,
                    "inward-slid BOOT descriptor remains inside silk edge clearance");
        } else if (txt == "BOOT") {
            saw_truncated = true;
        }
    }
    require(saw_full && !saw_truncated,
            "edge-adjacent wide switch legend seats intact as BOOT: DFU BSEL0 BSEL1 without truncating to BOOT");
    std::cout << "Edge-adjacent wide descriptor inward-slide contracts PASS\n";
}
void balanced_two_line_descriptor_avoids_truncation_contracts() {
    constexpr NamedConstant board_span{"board_span", 60.0, "mm", "test", "square test board span"};
    constexpr NamedConstant sw_x{"sw_x", 20.0, "mm", "test", "boot switch centre x"};
    constexpr NamedConstant sw_y{"sw_y", 20.0, "mm", "test", "boot switch centre y"};
    constexpr NamedConstant side_dx{"side_dx", 10.0, "mm", "test", "flanking wall horizontal offset creating two-line pocket"};
    constexpr NamedConstant low_dy{"low_dy", 6.0, "mm", "test", "lower flanking wall vertical offset"};
    constexpr NamedConstant top_dy{"top_dy", 5.0, "mm", "test", "upper blocking wall vertical offset"};
    constexpr NamedConstant top_dx{"top_dx", 6.0, "mm", "test", "upper flanking wall horizontal offset"};
    constexpr NamedConstant two_line_pitch{"two_line_pitch", 1.35, "ratio", "test", "multiline line pitch ratio"};
    constexpr NamedConstant stroke_ratio{"stroke_ratio", 0.15, "ratio", "test", "text stroke ratio"};
    constexpr NamedConstant line_chars{"line_chars", 11.0, "chars", "test", "longest line width in balanced two-line boot descriptor"};
    [[maybe_unused]] constexpr std::array two_line_registry{
        board_span, sw_x, sw_y, side_dx, low_dy, top_dy, top_dx, two_line_pitch, stroke_ratio, line_chars};
    ProjectConfig cfg;
    cfg.switch_desc = {{"SW1", "BOOT: DFU BSEL0 BSEL1"}};
    auto pol = pcb_emit_policy(cfg);
    pol.board_stem = "Descriptor_Two_Line_Test";
    PcbModel model;
    model.origin_x = 0;
    model.origin_y = 0;
    model.board_w = board_span.value;
    model.board_h = board_span.value;
    const auto sw_fp = pcb_check_footprint("sw-two-line", R"((footprint "sw-two-line" (layer "F.Cu")
      (property "Reference" "REF**" (at 0 -2 0) (layer "F.SilkS") (effects (font (size 1 1) (thickness 0.15))))
      (property "Value" "SW" (at 0 2 0) (layer "F.Fab") (effects (font (size 1 1) (thickness 0.15))))
      (fp_rect (start -2 -2) (end 2 2) (stroke (width 0.05) (type solid)) (fill none) (layer "F.CrtYd"))
      (fp_rect (start -2 -2) (end 2 2) (stroke (width 0.1) (type solid)) (fill none) (layer "F.Fab"))
      (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu" "F.Paste" "F.Mask"))))");
    const auto wall_fp = pcb_check_footprint("ic-two-line-wall", R"((footprint "ic-two-line-wall" (layer "F.Cu")
      (property "Reference" "REF**" (at 0 -3 0) (layer "F.SilkS") (effects (font (size 1 1) (thickness 0.15))))
      (property "Value" "IC" (at 0 3 0) (layer "F.Fab") (effects (font (size 1 1) (thickness 0.15))))
      (fp_rect (start -3 -3) (end 3 3) (stroke (width 0.05) (type solid)) (fill none) (layer "F.CrtYd"))
      (fp_rect (start -3 -3) (end 3 3) (stroke (width 0.1) (type solid)) (fill none) (layer "F.Fab"))
      (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu" "F.Paste" "F.Mask"))))");
    const auto add_part = [&](const std::string &ref, PartClass kind, double x, double y, const PcbCheckFootprintPtr &fp) {
        PcbFootprintInst inst;
        inst.ref = ref;
        inst.value = ref;
        inst.footprint = "Test:" + ref;
        inst.side = "top";
        inst.part_class = kind;
        inst.x = x;
        inst.y = y;
        inst.mod = fp;
        model.insts.push_back(std::move(inst));
    };
    add_part("SW1", PartClass::control_switch, sw_x.value, sw_y.value, sw_fp);
    add_part("U1", PartClass::integrated_circuit, sw_x.value - side_dx.value, sw_y.value, wall_fp);
    add_part("U2", PartClass::integrated_circuit, sw_x.value - side_dx.value, sw_y.value + low_dy.value, wall_fp);
    add_part("U3", PartClass::integrated_circuit, sw_x.value + side_dx.value, sw_y.value, wall_fp);
    add_part("U4", PartClass::integrated_circuit, sw_x.value + side_dx.value, sw_y.value + low_dy.value, wall_fp);
    add_part("U5", PartClass::integrated_circuit, sw_x.value - top_dx.value, sw_y.value - top_dy.value, wall_fp);
    add_part("U6", PartClass::integrated_circuit, sw_x.value, sw_y.value - top_dy.value, wall_fp);
    add_part("U7", PartClass::integrated_circuit, sw_x.value + top_dx.value, sw_y.value - top_dy.value, wall_fp);

    const auto rendered = render_pcb(model, pol);
    bool saw_wrapped = false;
    bool saw_single_line = false;
    bool saw_truncated = false;
    const Box4 sw_court = pcb_emission::courtyard(model.insts.front());
    const double body_guard = labels::constant_mm(labels::constants::part_body_guard);
    const double size = pol.drc_floors->text_height;
    const double thick = std::max(labels::constants::silk_default_stroke.value, size * stroke_ratio.value);
    const double margin = labels::constants::label_margin.value;
    const double half_w = (line_chars.value * size + thick + 2.0 * margin) / 2.0;
    const double half_h =
        ((2.0 * two_line_pitch.value - (two_line_pitch.value - 1.0)) * size + thick + 2.0 * margin) / 2.0;
    for (const auto &node : std::get<SexprList>(rendered.document.v)) {
        if (!pcb_emission::tag(node, "gr_text"))
            continue;
        const auto &items = std::get<SexprList>(node.v);
        if (items.size() <= 1 || !std::holds_alternative<std::string>(items[1].v))
            continue;
        const std::string &txt = std::get<std::string>(items[1].v);
        if (txt == "BOOT: DFU\nBSEL0 BSEL1") {
            saw_wrapped = true;
            const auto *at = pcb_emission::child(const_cast<Sexpr &>(node), "at");
            require(at != nullptr, "wrapped BOOT descriptor has coordinates");
            const auto &at_list = std::get<SexprList>(at->v);
            const double tx = std::get<double>(at_list[1].v);
            const double ty = std::get<double>(at_list[2].v);
            const double dx = std::max({tx - sw_court.x1, sw_court.x0 - tx, double{0}});
            const double dy = std::max({ty - sw_court.y1, sw_court.y0 - ty, double{0}});
            require(std::hypot(dx, dy) <= labels::constants::descriptor_tight_reach.value,
                    "balanced two-line BOOT descriptor stays within descriptor_tight_reach");
            const Box4 tbox{tx - half_w, ty - half_h, tx + half_w, ty + half_h};
            for (std::size_t idx = 1; idx < model.insts.size(); ++idx)
                require(!rects_intersect_open(tbox, grow_rect(pcb_emission::body_box(model.insts[idx]), body_guard)),
                        "balanced two-line BOOT descriptor clears neighbor bodies by part_body_guard");
        } else if (txt == "BOOT: DFU BSEL0 BSEL1") {
            saw_single_line = true;
        } else if (txt == "BOOT") {
            saw_truncated = true;
        }
    }
    require(saw_wrapped && !saw_single_line && !saw_truncated,
            "wide switch descriptor wraps into balanced two lines BOOT: DFU\\nBSEL0 BSEL1 instead of truncating");
    std::cout << "Balanced two-line descriptor contracts PASS\n";
}
void post_route_silkscreen_refresh_clears_routed_vias_contracts() {
    constexpr NamedConstant board_span{"board_span", 60.0, "mm", "test", "square test board span"};
    constexpr NamedConstant sw_x{"sw_x", 18.0, "mm", "test", "switch centre x"};
    constexpr NamedConstant sw_y{"sw_y", 25.0, "mm", "test", "switch centre y"};
    constexpr NamedConstant som_x0{"som_x0", 35.0, "mm", "test", "module outline left edge"};
    constexpr NamedConstant som_y0{"som_y0", 10.0, "mm", "test", "module outline top edge"};
    constexpr NamedConstant som_x1{"som_x1", 55.0, "mm", "test", "module outline right edge"};
    constexpr NamedConstant som_y1{"som_y1", 30.0, "mm", "test", "module outline bottom edge"};
    constexpr NamedConstant via_size{"via_size", 0.6, "mm", "test", "injected routed via pad diameter"};
    constexpr NamedConstant via_drill{"via_drill", 0.3, "mm", "test", "injected routed via drill diameter"};
    constexpr NamedConstant title_via_dx{"title_via_dx", 2.0, "mm", "test", "offset into left-top title text x"};
    constexpr NamedConstant title_via_dy{"title_via_dy", 0.5, "mm", "test", "offset into left-top title text y"};
    constexpr NamedConstant move_eps{"move_eps", 1e-3, "mm", "test", "minimum displacement confirming silkscreen moved"};
    [[maybe_unused]] constexpr std::array refresh_registry{
        board_span, sw_x, sw_y, som_x0, som_y0, som_x1, som_y1,
        via_size, via_drill, title_via_dx, title_via_dy, move_eps};
    ProjectConfig cfg;
    cfg.switch_desc = {{"SW1", "BOOT"}};
    auto pol = pcb_emit_policy(cfg);
    pol.board_stem = "Post_Route_Silk_Refresh_Test";
    PcbModel model;
    model.origin_x = 0;
    model.origin_y = 0;
    model.board_w = board_span.value;
    model.board_h = board_span.value;
    model.som_core = Box4{som_x0.value, som_y0.value, som_x1.value, som_y1.value};
    model.som_keepout = model.som_core;
    PcbFootprintInst sw;
    sw.ref = "SW1";
    sw.value = "SW_DIP";
    sw.footprint = "Button_Switch:SW_DIP";
    sw.side = "top";
    sw.part_class = PartClass::control_switch;
    sw.x = sw_x.value;
    sw.y = sw_y.value;
    sw.mod = pcb_check_footprint("sw-refresh", R"((footprint "sw-refresh" (layer "F.Cu")
      (property "Reference" "REF**" (at 0 -2 0) (layer "F.SilkS") (effects (font (size 1 1) (thickness 0.15))))
      (property "Value" "SW_DIP" (at 0 2 0) (layer "F.Fab") (effects (font (size 1 1) (thickness 0.15))))
      (fp_rect (start -2 -2) (end 2 2) (stroke (width 0.05) (type solid)) (fill none) (layer "F.CrtYd"))
      (fp_rect (start -2 -2) (end 2 2) (stroke (width 0.1) (type solid)) (fill none) (layer "F.Fab"))
      (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu" "F.Paste" "F.Mask"))))");
    model.insts.push_back(std::move(sw));

    const auto initial_seats = labels::seat_labels(model, pol);
    const auto rendered = render_pcb(model, pol, nullptr, &initial_seats);
    Sexpr routed_doc = rendered.document;
    auto find_sw_ref = [&](Sexpr &doc, double &wx, double &wy, double &rot) -> bool {
        for (auto &node : std::get<SexprList>(doc.v)) {
            if (!pcb_emission::tag(node, "footprint"))
                continue;
            for (auto &prop : std::get<SexprList>(node.v)) {
                if (!pcb_emission::tag(prop, "property"))
                    continue;
                const auto &fl = std::get<SexprList>(prop.v);
                if (fl.size() <= 2 || !std::holds_alternative<std::string>(fl[1].v) ||
                    std::get<std::string>(fl[1].v) != "Reference" ||
                    !std::holds_alternative<std::string>(fl[2].v) ||
                    std::get<std::string>(fl[2].v) != "SW1")
                    continue;
                auto *at = pcb_emission::child(prop, "at");
                if (!at)
                    return false;
                const auto &al = std::get<SexprList>(at->v);
                wx = sw_x.value + std::get<double>(al[1].v);
                wy = sw_y.value + std::get<double>(al[2].v);
                rot = al.size() > 2 + 1 ? std::get<double>(al[2 + 1].v) : 0.0;
                return true;
            }
        }
        return false;
    };
    auto find_gr_text = [&](Sexpr &doc, const std::string &target, double &tx, double &ty,
                            double &rot, std::size_t &count) -> bool {
        count = 0;
        bool found = false;
        for (auto &node : std::get<SexprList>(doc.v)) {
            if (!pcb_emission::tag(node, "gr_text"))
                continue;
            const auto &fl = std::get<SexprList>(node.v);
            if (fl.size() <= 1 || !std::holds_alternative<std::string>(fl[1].v) ||
                std::get<std::string>(fl[1].v) != target)
                continue;
            ++count;
            auto *at = pcb_emission::child(node, "at");
            if (at && !found) {
                const auto &al = std::get<SexprList>(at->v);
                tx = std::get<double>(al[1].v);
                ty = std::get<double>(al[2].v);
                rot = al.size() > 2 + 1 ? std::get<double>(al[2 + 1].v) : 0.0;
                found = true;
            }
        }
        return found;
    };
    double ref_x0 = 0.0, ref_y0 = 0.0, ref_r0 = 0.0;
    double desc_x0 = 0.0, desc_y0 = 0.0, desc_r0 = 0.0;
    double title_x0 = 0.0, title_y0 = 0.0, title_r0 = 0.0;
    std::size_t desc_cnt0 = 0, title_cnt0 = 0;
    require(find_sw_ref(routed_doc, ref_x0, ref_y0, ref_r0), "initial SW1 reference seated");
    require(find_gr_text(routed_doc, "BOOT", desc_x0, desc_y0, desc_r0, desc_cnt0) && desc_cnt0 == 1,
            "initial BOOT descriptor emitted");
    require(find_gr_text(routed_doc, labels::module_title, title_x0, title_y0, title_r0, title_cnt0) &&
                title_cnt0 == 1,
            "initial board title emitted");

    const std::vector<std::pair<double, double>> injected_vias{
        {ref_x0, ref_y0},
        {desc_x0, desc_y0},
        {title_x0 + title_via_dx.value, title_y0 + title_via_dy.value},
    };
    auto &routed_root = std::get<SexprList>(routed_doc.v);
    for (std::size_t k = 0; k < injected_vias.size(); ++k) {
        routed_root.push_back(emit_via(injected_vias[k].first, injected_vias[k].second,
                                       via_size.value, via_drill.value, 0,
                                       "routed-via-" + std::to_string(k), false));
    }
    const std::string routed_text = sexpr_dumps(routed_doc) + "\n";
    const std::string refreshed_text = pcb_emission::refresh_routed_silkscreen(model, pol, routed_text);
    Sexpr refreshed_doc = sexpr_loads(refreshed_text);

    std::size_t via_count = 0;
    std::set<std::string> seen_uuids;
    for (const auto &node : std::get<SexprList>(refreshed_doc.v)) {
        if (pcb_emission::tag(node, "via"))
            ++via_count;
        if (auto *u = pcb_emission::child(const_cast<Sexpr &>(node), "uuid")) {
            const auto &ul = std::get<SexprList>(u->v);
            if (ul.size() > 1 && std::holds_alternative<std::string>(ul[1].v))
                require(seen_uuids.insert(std::get<std::string>(ul[1].v)).second,
                        "refreshed routed PCB must not contain duplicate top-level UUIDs");
        }
    }
    require(via_count == injected_vias.size(), "post-route silkscreen refresh preserves all routed vias");

    double ref_x1 = 0.0, ref_y1 = 0.0, ref_r1 = 0.0;
    double desc_x1 = 0.0, desc_y1 = 0.0, desc_r1 = 0.0;
    double title_x1 = 0.0, title_y1 = 0.0, title_r1 = 0.0;
    std::size_t desc_cnt1 = 0, title_cnt1 = 0;
    require(find_sw_ref(refreshed_doc, ref_x1, ref_y1, ref_r1), "refreshed SW1 reference present");
    require(find_gr_text(refreshed_doc, "BOOT", desc_x1, desc_y1, desc_r1, desc_cnt1) && desc_cnt1 == 1,
            "refreshed BOOT descriptor emitted once without stale duplicate");
    require(find_gr_text(refreshed_doc, labels::module_title, title_x1, title_y1, title_r1, title_cnt1) &&
                title_cnt1 == 1,
            "refreshed board title present");

    require(std::hypot(ref_x1 - ref_x0, ref_y1 - ref_y0) > move_eps.value,
            "SW1 reference label relocates away from injected routed via");
    require(std::hypot(desc_x1 - desc_x0, desc_y1 - desc_y0) > move_eps.value,
            "BOOT descriptor relocates away from injected routed via");
    require(std::hypot(title_x1 - title_x0, title_y1 - title_y0) > move_eps.value,
            "board title nudges away from injected routed via");

    const double clearance = via_size.value / 2.0 + pol.drc_floors->silk_clearance;
    const auto clears_all_vias = [&](const Box4 &box) {
        for (const auto &[vx, vy] : injected_vias) {
            const Box4 vbox{vx - clearance, vy - clearance, vx + clearance, vy + clearance};
            if (rects_intersect_open(box, vbox))
                return false;
        }
        return true;
    };
    const Box4 ref_local = turn_box(text_box("SW1", 0.0, 0.0, pol.drc_floors->text_height, 0.0), ref_r1);
    const Box4 ref_box{ref_x1 + ref_local.x0, ref_y1 + ref_local.y0, ref_x1 + ref_local.x1, ref_y1 + ref_local.y1};
    const Box4 desc_local = turn_box(text_box("BOOT", 0.0, 0.0, pol.drc_floors->text_height, 0.0), desc_r1);
    const Box4 desc_box{desc_x1 + desc_local.x0, desc_y1 + desc_local.y0, desc_x1 + desc_local.x1, desc_y1 + desc_local.y1};
    const Box4 title_base = text_box(labels::module_title, 0.0, 0.0, labels::constants::title_height.value, 0.0);
    const Box4 title_box{title_x1, title_y1, title_x1 + 2.0 * title_base.x1, title_y1 + 2.0 * title_base.y1};
    require(clears_all_vias(ref_box), "refreshed SW1 reference clears all routed vias");
    require(clears_all_vias(desc_box), "refreshed BOOT descriptor clears all routed vias");
    require(clears_all_vias(title_box), "nudged board title clears all routed vias");
    require(rect_covers(*model.som_core, title_box), "nudged board title stays inside module outline");
    std::cout << "Post-route silkscreen via-avoidance refresh contracts PASS\n";
}
void boot_legend_preserves_full_text_among_small_passives_and_wraps_three_lines_contracts() {
    constexpr NamedConstant board_span{"board_span", 80.0, "mm", "test", "square test board span"};
    constexpr NamedConstant sw1_x{"sw1_x", 20.0, "mm", "test", "passive-surrounded boot switch centre x"};
    constexpr NamedConstant sw1_y{"sw1_y", 20.0, "mm", "test", "passive-surrounded boot switch centre y"};
    constexpr NamedConstant r_dx{"r_dx", 1.5, "mm", "test", "0603 pull-up horizontal offset beside SW1"};
    constexpr NamedConstant r_dy{"r_dy", 3.0, "mm", "test", "0603 pull-up vertical offset from SW1 centre"};
    constexpr NamedConstant r_side_dx{"r_side_dx", 3.3, "mm", "test", "side 0603 pull-up horizontal offset from SW1 centre"};
    constexpr NamedConstant sw2_x{"sw2_x", 55.0, "mm", "test", "three-line pocket boot switch centre x"};
    constexpr NamedConstant sw2_y{"sw2_y", 20.0, "mm", "test", "three-line pocket boot switch centre y"};
    constexpr NamedConstant p3_side_dx{"p3_side_dx", 8.5, "mm", "test", "flanking IC horizontal offset creating 11 mm pocket for three-line wrap"};
    constexpr NamedConstant p3_low_dy{"p3_low_dy", 6.0, "mm", "test", "lower flanking IC vertical offset"};
    constexpr NamedConstant p3_top_dy{"p3_top_dy", 5.0, "mm", "test", "upper blocking IC vertical offset"};
    constexpr NamedConstant p3_top_dx{"p3_top_dx", 5.0, "mm", "test", "upper flanking IC horizontal offset"};
    constexpr NamedConstant sw3_x{"sw3_x", 20.0, "mm", "test", "tight major-IC boxed switch centre x"};
    constexpr NamedConstant sw3_y{"sw3_y", 55.0, "mm", "test", "tight major-IC boxed switch centre y"};
    constexpr NamedConstant tight_dx{"tight_dx", 6.0, "mm", "test", "tight major-IC horizontal offset forcing truncation"};
    constexpr NamedConstant tight_dy{"tight_dy", 5.0, "mm", "test", "tight major-IC vertical offset forcing truncation"};
    constexpr NamedConstant match_span{"match_span", 12.0, "mm", "test", "radius attributing emitted gr_text to its test switch"};
    [[maybe_unused]] constexpr std::array boot_registry{
        board_span, sw1_x, sw1_y, r_dx, r_dy, r_side_dx, sw2_x, sw2_y,
        p3_side_dx, p3_low_dy, p3_top_dy, p3_top_dx, sw3_x, sw3_y, tight_dx, tight_dy, match_span};

    ProjectConfig cfg;
    cfg.switch_desc = {
        {"SW1", "BOOT: DFU BSEL0 BSEL1"},
        {"SW2", "BOOT: DFU BSEL0 BSEL1"},
        {"SW3", "BOOT: DFU BSEL0 BSEL1"},
    };
    auto pol = pcb_emit_policy(cfg);
    pol.board_stem = "Boot_Legend_Small_Passive_And_Three_Line_Test";
    PcbModel model;
    model.origin_x = 0;
    model.origin_y = 0;
    model.board_w = board_span.value;
    model.board_h = board_span.value;
    const auto sw_fp = pcb_check_footprint("sw-boot-legend", R"((footprint "sw-boot-legend" (layer "F.Cu")
      (property "Reference" "REF**" (at 0 -2 0) (layer "F.SilkS") (effects (font (size 1 1) (thickness 0.15))))
      (property "Value" "SW" (at 0 2 0) (layer "F.Fab") (effects (font (size 1 1) (thickness 0.15))))
      (fp_rect (start -2 -2) (end 2 2) (stroke (width 0.05) (type solid)) (fill none) (layer "F.CrtYd"))
      (fp_rect (start -2 -2) (end 2 2) (stroke (width 0.1) (type solid)) (fill none) (layer "F.Fab"))
      (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu" "F.Paste" "F.Mask"))))");
    const auto r0603_fp = pcb_check_footprint("r-0603-pullup", R"((footprint "r-0603-pullup" (layer "F.Cu")
      (property "Reference" "REF**" (at 0 -0.8 0) (layer "F.SilkS") (effects (font (size 1 1) (thickness 0.15))))
      (property "Value" "10k" (at 0 0.8 0) (layer "F.Fab") (effects (font (size 1 1) (thickness 0.15))))
      (fp_rect (start -0.8 -0.5) (end 0.8 0.5) (stroke (width 0.05) (type solid)) (fill none) (layer "F.CrtYd"))
      (fp_rect (start -0.8 -0.5) (end 0.8 0.5) (stroke (width 0.1) (type solid)) (fill none) (layer "F.Fab"))
      (pad "1" smd rect (at -0.5 0) (size 0.5 0.6) (layers "F.Cu" "F.Paste" "F.Mask"))
      (pad "2" smd rect (at 0.5 0) (size 0.5 0.6) (layers "F.Cu" "F.Paste" "F.Mask"))))");
    const auto ic_fp = pcb_check_footprint("ic-boot-wall", R"((footprint "ic-boot-wall" (layer "F.Cu")
      (property "Reference" "REF**" (at 0 -3 0) (layer "F.SilkS") (effects (font (size 1 1) (thickness 0.15))))
      (property "Value" "IC" (at 0 3 0) (layer "F.Fab") (effects (font (size 1 1) (thickness 0.15))))
      (fp_rect (start -3 -3) (end 3 3) (stroke (width 0.05) (type solid)) (fill none) (layer "F.CrtYd"))
      (fp_rect (start -3 -3) (end 3 3) (stroke (width 0.1) (type solid)) (fill none) (layer "F.Fab"))
      (pad "1" smd rect (at 0 0) (size 1 1) (layers "F.Cu" "F.Paste" "F.Mask"))))");
    const auto add_part = [&](const std::string &ref, PartClass kind, double x, double y, const PcbCheckFootprintPtr &fp) {
        PcbFootprintInst inst;
        inst.ref = ref;
        inst.value = ref;
        inst.footprint = "Test:" + ref;
        inst.side = "top";
        inst.part_class = kind;
        inst.x = x;
        inst.y = y;
        inst.mod = fp;
        model.insts.push_back(std::move(inst));
    };

    add_part("SW1", PartClass::control_switch, sw1_x.value, sw1_y.value, sw_fp);
    add_part("R1", PartClass::resistor, sw1_x.value - r_dx.value, sw1_y.value + r_dy.value, r0603_fp);
    add_part("R2", PartClass::resistor, sw1_x.value + r_dx.value, sw1_y.value + r_dy.value, r0603_fp);
    add_part("R3", PartClass::resistor, sw1_x.value, sw1_y.value - r_dy.value, r0603_fp);
    add_part("R4", PartClass::resistor, sw1_x.value - r_side_dx.value, sw1_y.value, r0603_fp);
    add_part("R5", PartClass::resistor, sw1_x.value + r_side_dx.value, sw1_y.value, r0603_fp);

    add_part("SW2", PartClass::control_switch, sw2_x.value, sw2_y.value, sw_fp);
    add_part("U21", PartClass::integrated_circuit, sw2_x.value - p3_side_dx.value, sw2_y.value, ic_fp);
    add_part("U22", PartClass::integrated_circuit, sw2_x.value - p3_side_dx.value, sw2_y.value + p3_low_dy.value, ic_fp);
    add_part("U23", PartClass::integrated_circuit, sw2_x.value + p3_side_dx.value, sw2_y.value, ic_fp);
    add_part("U24", PartClass::integrated_circuit, sw2_x.value + p3_side_dx.value, sw2_y.value + p3_low_dy.value, ic_fp);
    add_part("U25", PartClass::integrated_circuit, sw2_x.value - p3_top_dx.value, sw2_y.value - p3_top_dy.value, ic_fp);
    add_part("U26", PartClass::integrated_circuit, sw2_x.value, sw2_y.value - p3_top_dy.value, ic_fp);
    add_part("U27", PartClass::integrated_circuit, sw2_x.value + p3_top_dx.value, sw2_y.value - p3_top_dy.value, ic_fp);

    add_part("SW3", PartClass::control_switch, sw3_x.value, sw3_y.value, sw_fp);
    add_part("U31", PartClass::integrated_circuit, sw3_x.value - tight_dx.value, sw3_y.value, ic_fp);
    add_part("U32", PartClass::integrated_circuit, sw3_x.value + tight_dx.value, sw3_y.value, ic_fp);
    add_part("U33", PartClass::integrated_circuit, sw3_x.value, sw3_y.value - tight_dy.value, ic_fp);
    add_part("U34", PartClass::integrated_circuit, sw3_x.value - tight_dx.value, sw3_y.value + tight_dy.value, ic_fp);
    add_part("U35", PartClass::integrated_circuit, sw3_x.value + tight_dx.value, sw3_y.value + tight_dy.value, ic_fp);

    const auto rendered = render_pcb(model, pol);
    std::string sw1_txt, sw2_txt, sw3_txt;
    for (const auto &node : std::get<SexprList>(rendered.document.v)) {
        if (!pcb_emission::tag(node, "gr_text"))
            continue;
        const auto &items = std::get<SexprList>(node.v);
        if (items.size() <= 1 || !std::holds_alternative<std::string>(items[1].v))
            continue;
        const auto *at = pcb_emission::child(const_cast<Sexpr &>(node), "at");
        if (!at)
            continue;
        const auto &al = std::get<SexprList>(at->v);
        const double tx = std::get<double>(al[1].v);
        const double ty = std::get<double>(al[2].v);
        const std::string &txt = std::get<std::string>(items[1].v);
        if (std::hypot(tx - sw1_x.value, ty - sw1_y.value) < match_span.value)
            sw1_txt = txt;
        else if (std::hypot(tx - sw2_x.value, ty - sw2_y.value) < match_span.value)
            sw2_txt = txt;
        else if (std::hypot(tx - sw3_x.value, ty - sw3_y.value) < match_span.value)
            sw3_txt = txt;
    }
    require(!sw1_txt.empty() && sw1_txt != "BOOT" &&
                sw1_txt.find("DFU") != std::string::npos &&
                sw1_txt.find("BSEL0") != std::string::npos &&
                sw1_txt.find("BSEL1") != std::string::npos,
            "SW1 surrounded by 0603 pull-ups preserves full BOOT: DFU BSEL0 BSEL1 legend instead of truncating");
    require(sw2_txt == "BOOT: DFU\nBSEL0\nBSEL1",
            "SW2 flanked by major ICs into narrow pocket wraps cleanly into compact three-line legend");
    require(sw3_txt == "BOOT",
            "SW3 tightly boxed by major ICs still truncates cleanly to BOOT when 1-, 2-, and 3-line all fail");
    std::cout << "BOOT legend small-passive and three-line wrap contracts PASS\n";
}
void sw_cboot_and_bulk_rails_route_setup_contracts() {
    constexpr NamedConstant expected_min_w{"expected_min_w", 250000.0, "nm", "test", "expected SW and BOOT minimum track width"};
    constexpr NamedConstant inlet_amps{"inlet_amps", 3.0, "A", "test", "inlet source current rating"};
    constexpr NamedConstant mod_amps{"mod_amps", 2.0, "A", "test", "module source current rating"};
    constexpr NamedConstant small_amps{"small_amps", 0.2, "A", "test", "low-current rail below bulk threshold"};
    constexpr NamedConstant steady_amps{"steady_amps", 0.8, "A", "test", "steady-state rail current above bulk threshold"};
    constexpr NamedConstant mini_span{"mini_span", 20.0, "mm", "test", "mini test board span"};
    constexpr NamedConstant cu_oz{"cu_oz", 0.035, "mm", "test", "1 oz copper thickness"};
    constexpr NamedConstant prepreg{"prepreg", 0.1, "mm", "test", "dielectric layer spacing"};
    constexpr NamedConstant track_w{"track_w", 0.15, "mm", "test", "default track width and clearance"};
    constexpr NamedConstant via_pad{"via_pad", 0.45, "mm", "test", "through via pad diameter"};
    constexpr NamedConstant via_drill{"via_drill", 0.3, "mm", "test", "through via drill diameter"};
    [[maybe_unused]] constexpr std::array sw_setup_registry{
        expected_min_w, inlet_amps, mod_amps, small_amps, steady_amps,
        mini_span, cu_oz, prepreg, track_w, via_pad, via_drill};

    BoardPcbStage stage;
    CircuitSheetIr sheet;
    sheet.name = "power";
    CircuitPartIr p_u1, p_l1, p_cboot, p_u2, p_l2, p_load;
    p_u1.ref = "U4001";
    p_u1.lib_id = "Regulator_Switching:TPS54302";
    p_l1.ref = "L4001";
    p_l1.lib_id = "Device:L";
    p_cboot.ref = "C4001";
    p_cboot.lib_id = "Device:C";
    p_u2.ref = "U4002";
    p_u2.lib_id = "Regulator_Switching:TPS54302";
    p_l2.ref = "L4002";
    p_l2.lib_id = "Device:L";
    p_load.ref = "U5001";
    p_load.lib_id = "74xGxx:74LVC1G08";
    sheet.parts = {p_u1, p_l1, p_cboot, p_u2, p_l2, p_load};
    sheet.nets = {
        {"GND", "ground", {{"U4001", "2"}, {"U5001", "2"}}},
        {"+VIN", "power", {{"U4001", "1"}}},
        {"+5V_BULK", "power", {{"L4001", "2"}}},
        {"+3V3", "power", {{"L4002", "2"}, {"U5001", "1"}}},
        {"+1V8_AUX", "power", {{"U5001", "3"}}},
    };
    stage.circuits = {{"power", {}, sheet}};
    stage.inputs.floorplan.project.route_seeds = 1;
    stage.inputs.floorplan.power = default_power_policy();
    stage.inputs.floorplan.power.inlet = PowerInlet{"+VIN", "+5V_BULK"};
    stage.inputs.floorplan.power.sources = {
        {"+VEXT_SRC", PowerSource{steady_amps.value, inlet_amps.value, "ext", std::nullopt}},
        {"+VMOD_SRC", PowerSource{steady_amps.value, mod_amps.value, "mod", std::nullopt}},
        {"+1V8_AUX", PowerSource{steady_amps.value, small_amps.value, "aux", std::nullopt}},
    };
    stage.inputs.floorplan.power.module_rails = {"+VMOD_SRC"};

    PcbModel &m = stage.placement.model;
    m.net_numbers = {
        {"GND", 1}, {"+VIN", 2}, {"+5V_BULK", 2 + 1}, {"+VEXT_SRC", 2 + 2},
        {"+VMOD_SRC", 2 + 2 + 1}, {"+3V3", 2 + 2 + 2}, {"+1V8_AUX", 2 + 2 + 2 + 1},
        {"Net-(U4001-SW)", 2 + 2 + 2 + 2}, {"Net-(U4001-BOOT)", 2 + 2 + 2 + 2 + 1},
        {"Net-(U4002-SW)", 2 + 2 + 2 + 2 + 2},
    };
    m.netclass_of = {
        {"+VIN", "POWER"}, {"+5V_BULK", "POWER"}, {"+VEXT_SRC", "POWER"},
        {"+VMOD_SRC", "POWER"}, {"+3V3", "POWER"}, {"+1V8_AUX", "POWER"},
    };
    PcbCheckInstance u1, l1, cboot, u2, l2, tp_sw;
    u1.ref = "U4001";
    u1.sheet = "power";
    u1.side = "bottom";
    u1.part_class = PartClass::integrated_circuit;
    u1.pad_nets = {{"1", {2, "+VIN"}}, {"2", {1, "GND"}}, {"3", {2 + 2 + 2 + 2, "Net-(U4001-SW)"}},
                   {"4", {2 + 2 + 2 + 2 + 1, "Net-(U4001-BOOT)"}}};
    l1.ref = "L4001";
    l1.sheet = "power";
    l1.side = "bottom";
    l1.part_class = PartClass::inductor;
    l1.pad_nets = {{"1", {2 + 2 + 2 + 2, "Net-(U4001-SW)"}}, {"2", {2 + 1, "+5V_BULK"}}};
    cboot.ref = "C4001";
    cboot.sheet = "power";
    cboot.side = "bottom";
    cboot.part_class = PartClass::capacitor;
    cboot.pad_nets = {{"1", {2 + 2 + 2 + 2, "Net-(U4001-SW)"}}, {"2", {2 + 2 + 2 + 2 + 1, "Net-(U4001-BOOT)"}}};
    tp_sw.ref = "TP4001";
    tp_sw.sheet = "power";
    tp_sw.side = "top";
    tp_sw.part_class = PartClass::test_point;
    tp_sw.pad_nets = {{"1", {2 + 2 + 2 + 2, "Net-(U4001-SW)"}}};
    u2.ref = "U4002";
    u2.sheet = "power";
    u2.side = "top";
    u2.part_class = PartClass::integrated_circuit;
    u2.pad_nets = {{"1", {2 + 2 + 2 + 2 + 2, "Net-(U4002-SW)"}}};
    l2.ref = "L4002";
    l2.sheet = "power";
    l2.side = "bottom";
    l2.part_class = PartClass::inductor;
    l2.pad_nets = {{"1", {2 + 2 + 2 + 2 + 2, "Net-(U4002-SW)"}}, {"2", {2 + 2 + 2, "+3V3"}}};
    m.insts = {u1, l1, cboot, tp_sw, u2, l2};

    const std::string encoded = board_route_setup(stage);
    const route::RunSetup setup = route::read_setup(parse_json_text(encoded));
    const std::string front_name = board_stackup().copper.front().name;
    const std::string back_name = board_stackup().copper.back().name;
    require(setup.net_layers.at("Net-(U4001-SW)") == std::vector<std::string>{back_name},
            "same-face buck SW node restricts to its single outer copper face ignoring opposite-face test points");
    require(setup.net_layers.at("Net-(U4001-BOOT)") == std::vector<std::string>{back_name},
            "bootstrap capacitor net restricts to its single outer copper face");
    require(setup.net_layers.at("Net-(U4002-SW)") == std::vector<std::string>{front_name, back_name},
            "split-face buck SW node restricts to both outer faces with zero inner layers");
    const route::Nm min_w = static_cast<route::Nm>(expected_min_w.value);
    require(setup.net_min_track.at("Net-(U4001-SW)") == min_w &&
                setup.net_min_track.at("Net-(U4001-BOOT)") == min_w &&
                setup.net_min_track.at("Net-(U4002-SW)") == min_w,
            "SW and BOOT nets carry 0.25 mm minimum track width through setup JSON round-trip");
    require(setup.bulk_rails.count("+VIN") == 1 && setup.bulk_rails.count("+5V_BULK") == 1 &&
                setup.bulk_rails.count("+VEXT_SRC") == 1,
            "bulk_rails marks inlet rail, inlet bulk, and non-module sources >= 1 A");
    require(setup.bulk_rails.count("GND") == 0 && setup.bulk_rails.count("+VMOD_SRC") == 0 &&
                setup.bulk_rails.count("+1V8_AUX") == 0,
            "bulk_rails excludes GND, module rails, and low-current auxiliary rails");

    route::Board board;
    board.outline = {0, 0, layout::to_nm(mini_span.value), layout::to_nm(mini_span.value)};
    board.rules.layers = {
        {front_name, route::LayerKind::signal, route::no_net, {}, {}, layout::to_nm(cu_oz.value), layout::to_nm(prepreg.value)},
        {"In1.Cu", route::LayerKind::signal, route::no_net, {}, {}, layout::to_nm(cu_oz.value), layout::to_nm(prepreg.value)},
        {back_name, route::LayerKind::signal, route::no_net, {}, {}, layout::to_nm(cu_oz.value), 0},
    };
    board.rules.classes = {{"Default", layout::to_nm(track_w.value), layout::to_nm(track_w.value), 0}};
    board.rules.vias = {{"through", layout::to_nm(via_pad.value), layout::to_nm(via_drill.value), 0, 2}};
    board.nets = {{"GND", 0}, {"+VIN", 0}, {"Net-(U4001-SW)", 0}, {"Net-(U4001-BOOT)", 0}};
    route::RunSetup sub;
    sub.net_layers["Net-(U4001-SW)"] = {back_name};
    sub.net_min_track["Net-(U4001-SW)"] = min_w;
    sub.net_min_track["Net-(U4001-BOOT)"] = min_w;
    sub.bulk_rails.insert("+VIN");
    route::keep_to_layers(board, sub);
    require(board.nets[1].bulk && !board.nets[0].bulk, "keep_to_layers applies setup.bulk_rails to Board::nets");
    require(board.nets[2].layers == std::vector<char>{0, 0, 1} && board.nets[2].min_track == min_w,
            "keep_to_layers applies setup.net_layers and setup.net_min_track to Board::nets");
    require(board.nets[2 + 1].min_track == min_w && board.nets[2 + 1].layers.empty(),
            "keep_to_layers preserves unconstrained layers while applying net_min_track");
    std::cout << "SW/CBOOT and bulk_rails route setup contracts PASS\n";
}
void thermal_fiducial_and_inductor_keepout_contracts() {
    constexpr NamedConstant board_span{"board_span", 200.0, "mm", "test", "synthetic board dimension"};
    constexpr NamedConstant origin_xy{"origin_xy", 100.0, "mm", "test", "thermal subject centre coordinate"};
    constexpr NamedConstant pour_half{"pour_half", 6.0, "mm", "test", "thermal pour half extent"};
    constexpr NamedConstant fid_dx{"fid_dx", 0.415, "mm", "test", "fiducial x offset from blocked thermal site"};
    constexpr NamedConstant fid_dy{"fid_dy", 1.82, "mm", "test", "fiducial y offset from blocked thermal site"};
    constexpr NamedConstant fid_min_cc{"fid_min_cc", 1.9, "mm", "test", "minimum fiducial centre-to-via distance"};
    constexpr NamedConstant ind_half{"ind_half", 4.0, "mm", "test", "inductor fab body keepout half extent"};
    constexpr NamedConstant via_radius{"via_radius", 0.3, "mm", "test", "thermal via copper pad radius"};
    constexpr NamedConstant geom_eps{"geom_eps", 1e-6, "mm", "test", "geometric comparison epsilon"};
    [[maybe_unused]] constexpr std::array thermal_ko_test_registry{
        board_span, origin_xy, pour_half, fid_dx, fid_dy, fid_min_cc, ind_half, via_radius, geom_eps};

    auto base_model = [&]() {
        PcbModel m;
        m.origin_x = m.origin_y = 0.0;
        m.board_w = m.board_h = board_span.value;
        m.net_numbers = {{"GND", 1}, {"SW", 2}, {"VIN", 2 + 1}};
        PcbCheckInstance subject;
        subject.ref = "U1";
        subject.value = "THERMAL_TEST";
        subject.x = subject.y = origin_xy.value;
        subject.mod = pcb_check_footprint("empty", "(footprint empty (layer F.Cu))");
        m.insts.push_back(subject);
        return m;
    };

    auto policy = default_pcb_emit_policy();
    policy.thermal_credit_needs.clear();
    const std::string thermal_part = "THERMAL_TEST_PART";
    RegulatorFact thermal_regulator = repository_part_facts().regulators.begin()->second;
    thermal_regulator.label = "THERMAL_TEST";
    policy.regulators = {{thermal_part, thermal_regulator}};
    ThermalCopperFact thermal_row;
    thermal_row.field = {{{0.0, 0.0}}, 2, {-pour_half.value, -pour_half.value, pour_half.value, pour_half.value},
                         {"F.Cu", "B.Cu"}, "synthetic test geometry"};
    policy.thermal_copper = {{thermal_part, thermal_row}};

    const auto extract_vias = [&](const PcbModel &m) {
        PcbEmissionResult result;
        auto nodes = pcb_emission::thermal_nodes(
            m, policy, [](const std::string &) { return "00000000-0000-0000-0000-000000000001"; }, result, nullptr);
        std::vector<std::pair<double, double>> pts;
        for (Sexpr &v : nodes.vias) {
            const auto *at = pcb_emission::child(v, "at");
            require(at != nullptr, "emitted thermal via must have coordinates");
            const auto &vals = std::get<SexprList>(at->v);
            pts.emplace_back(std::get<double>(vals.at(1).v), std::get<double>(vals.at(2).v));
        }
        return pts;
    };

    {
        PcbModel m = base_model();
        PcbCheckInstance fid;
        fid.ref = "M1";
        fid.value = "Fiducial";
        fid.part_class = PartClass::fiducial;
        fid.x = origin_xy.value - fid_dx.value;
        fid.y = origin_xy.value + fid_dy.value;
        fid.mod = pcb_check_footprint(
            "fid",
            "(footprint \"Fiducial:Fiducial_1mm_Mask2mm\" (layer \"F.Cu\") "
            "(pad \"\" smd circle (at 0 0) (size 1 1) (layers \"F.Cu\" \"F.Mask\") "
            "(solder_mask_margin 0.5) (clearance 0.6)))");
        m.insts.push_back(fid);
        const auto vias = extract_vias(m);
        require(vias.size() == 2, "fiducial clearance test must seat 2 lattice thermal vias");
        for (const auto &[vx, vy] : vias) {
            const double dist = std::hypot(vx - fid.x, vy - fid.y);
            require(dist >= fid_min_cc.value - geom_eps.value,
                    "thermal via lattice must clear fiducial pad radius + clearance + optical mask margin");
        }
    }

    {
        PcbModel m = base_model();
        PcbCheckInstance ind;
        ind.ref = "L1";
        ind.value = "4.7uH";
        ind.part_class = PartClass::inductor;
        ind.x = origin_xy.value;
        ind.y = origin_xy.value;
        ind.mod = pcb_check_footprint(
            "ind",
            "(footprint \"Inductor_SMD:L_8x8\" (layer \"F.Cu\") "
            "(fp_line (start -4 -4) (end 4 -4) (stroke (width 0.1)) (layer \"F.Fab\")) "
            "(fp_line (start 4 -4) (end 4 4) (stroke (width 0.1)) (layer \"F.Fab\")) "
            "(fp_line (start 4 4) (end -4 4) (stroke (width 0.1)) (layer \"F.Fab\")) "
            "(fp_line (start -4 4) (end -4 -4) (stroke (width 0.1)) (layer \"F.Fab\")) "
            "(pad \"1\" smd rect (at -3.3 0) (size 3.0 6.7) (layers \"F.Cu\" \"F.Mask\")) "
            "(pad \"1\" smd rect (at -3.3 0) (size 1.0 1.0) (layers \"F.Paste\")) "
            "(pad \"2\" smd rect (at 3.3 0) (size 3.0 6.7) (layers \"F.Cu\" \"F.Mask\")) "
            "(pad \"2\" smd rect (at 3.3 0) (size 1.0 1.0) (layers \"F.Paste\")))");
        ind.pad_nets = {{"1", {2, "SW"}}, {"2", {2 + 1, "VIN"}}};
        m.insts.push_back(ind);
        const auto vias = extract_vias(m);
        require(vias.size() == 2, "inductor core keepout test must seat 2 lattice thermal vias outside core");
        for (const auto &[vx, vy] : vias) {
            const double dx = std::max(0.0, std::fabs(vx - ind.x) - ind_half.value);
            const double dy = std::max(0.0, std::fabs(vy - ind.y) - ind_half.value);
            require(std::hypot(dx, dy) >= via_radius.value - geom_eps.value,
                    "thermal via lattice must stay outside 2-pad SMD inductor ferrite-core keepout box");
        }
    }

    std::cout << "Thermal fiducial and inductor keepout contracts PASS\n";
}
void sexpr_multiline_escape_roundtrip_contracts() {
    constexpr NamedConstant tx{"tx", 42.5, "mm", "test", "synthetic multiline gr_text anchor x"};
    constexpr NamedConstant ty{"ty", 18.25, "mm", "test", "synthetic multiline gr_text anchor y"};
    constexpr NamedConstant tsz{"tsz", 1.0, "mm", "test", "synthetic multiline gr_text height"};
    constexpr NamedConstant tth{"tth", 0.15, "mm", "test", "synthetic multiline gr_text stroke"};
    [[maybe_unused]] constexpr std::array sexpr_escape_registry{tx, ty, tsz, tth};

    const std::string wrapped = "BOOT: DFU\nBSEL0 BSEL1";
    const Sexpr gr = emit_gr_text(wrapped, tx.value, ty.value, 0.0, "F.SilkS",
                                  "00000000-0000-0000-0000-0000000000aa",
                                  tsz.value, tth.value, "");
    const std::string dumped = sexpr_dumps(gr);
    bool in_quotes = false;
    bool escaped = false;
    for (const char ch : dumped) {
        if (in_quotes) {
            if (escaped) {
                escaped = false;
                continue;
            }
            if (ch == '\\') {
                escaped = true;
                continue;
            }
            if (ch == '"') {
                in_quotes = false;
                continue;
            }
            require(ch != '\n' && ch != '\r' && ch != '\t',
                    "sexpr_dumps must never emit raw newline, carriage return, or tab inside quoted strings");
        } else if (ch == '"') {
            in_quotes = true;
        }
    }
    require(!in_quotes, "dumped S-expr quoted strings must be balanced");
    require(dumped.find("\"BOOT: DFU\\nBSEL0 BSEL1\"") != std::string::npos,
            "sexpr_dumps must escape newline as \\n inside quoted gr_text token");
    const Sexpr parsed = sexpr_loads(dumped);
    const auto &items = std::get<SexprList>(parsed.v);
    require(items.size() > 1 && std::holds_alternative<std::string>(items[1].v) &&
                std::get<std::string>(items[1].v) == wrapped,
            "sexpr_loads must decode \\n back to newline preserving wrapped gr_text string");
    require(sexpr_dumps(parsed) == dumped,
            "multiline gr_text S-expr dump/load round-trip must be idempotent");

    const std::string tricky = "line1\nline2\r\ttab\"quote\\slash\\nliteral";
    const Sexpr tricky_node = Sexpr{SexprList{Sexpr{Sexpr::Sym{"gr_text"}}, Sexpr{tricky}}};
    const std::string tricky_dumped = sexpr_dumps(tricky_node);
    require(tricky_dumped.find('\n') == std::string::npos &&
                tricky_dumped.find('\r') == std::string::npos &&
                tricky_dumped.find('\t') == std::string::npos,
            "flat quoted S-expr with control characters must emit zero literal control bytes");
    const Sexpr tricky_parsed = sexpr_loads(tricky_dumped);
    const auto &tricky_items = std::get<SexprList>(tricky_parsed.v);
    require(tricky_items.size() == 2 && std::holds_alternative<std::string>(tricky_items[1].v) &&
                std::get<std::string>(tricky_items[1].v) == tricky,
            "sexpr_loads must round-trip newline, CR, tab, quote, backslash, and literal \\n");
    require(sexpr_dumps(tricky_parsed) == tricky_dumped,
            "tricky escape sequence S-expr round-trip must be idempotent");
    std::cout << "S-expr multiline escape round-trip contracts PASS\n";
}
void thermal_secondary_preferred_ring_contracts() {
    constexpr NamedConstant board_span{"board_span", 200.0, "mm", "test", "synthetic board dimension"};
    constexpr NamedConstant origin_xy{"origin_xy", 100.0, "mm", "test", "thermal subject centre coordinate"};
    constexpr NamedConstant pour_half_x{"pour_half_x", 3.8, "mm", "test", "thermal pour x half extent"};
    constexpr NamedConstant pour_half_y{"pour_half_y", 4.8, "mm", "test", "thermal pour y half extent"};
    constexpr NamedConstant row_inner_x{"row_inner_x", 1.9, "mm", "test", "inner preferred thermal via x offset"};
    constexpr NamedConstant row_outer_x{"row_outer_x", 2.8, "mm", "test", "outer preferred thermal via x offset"};
    constexpr NamedConstant wing_inner_y{"wing_inner_y", 2.5, "mm", "test", "inner preferred thermal via y offset"};
    constexpr NamedConstant wing_outer_y{"wing_outer_y", 4.3, "mm", "test", "outer preferred thermal via y offset"};
    constexpr NamedConstant target_vias{"target_vias", 8.0, "count", "test", "requested thermal via count"};
    constexpr NamedConstant ind_dx{"ind_dx", 6.2, "mm", "test", "inductor centre x offset blocking primary +x sites"};
    constexpr NamedConstant ind_half{"ind_half", 4.0, "mm", "test", "inductor fab body keepout half extent"};
    constexpr NamedConstant cavity_half{"cavity_half", 1.4, "mm", "test", "non-GND package pin cavity half extent"};
    constexpr NamedConstant geom_eps{"geom_eps", 1e-6, "mm", "test", "geometric comparison epsilon"};
    [[maybe_unused]] constexpr std::array secondary_ring_test_registry{
        board_span, origin_xy, pour_half_x, pour_half_y, row_inner_x, row_outer_x,
        wing_inner_y, wing_outer_y, target_vias, ind_dx, ind_half, cavity_half, geom_eps};

    PcbModel m;
    m.origin_x = m.origin_y = 0.0;
    m.board_w = m.board_h = board_span.value;
    m.net_numbers = {{"GND", 1}, {"SW", 2}, {"VIN", 2 + 1}};

    PcbCheckInstance subject;
    subject.ref = "U1";
    subject.value = "THERMAL_TEST";
    subject.x = subject.y = origin_xy.value;
    subject.mod = pcb_check_footprint(
        "qfn-no-ep",
        "(footprint \"Test:QFN_NoEP\" (layer \"F.Cu\") "
        "(pad \"1\" smd rect (at -1.4 -1.2) (size 0.6 0.3) (layers \"F.Cu\" \"F.Mask\")) "
        "(pad \"2\" smd rect (at -1.4 1.2) (size 0.6 0.3) (layers \"F.Cu\" \"F.Mask\")) "
        "(pad \"3\" smd rect (at 1.4 -1.2) (size 0.6 0.3) (layers \"F.Cu\" \"F.Mask\")) "
        "(pad \"4\" smd rect (at 1.4 1.2) (size 0.6 0.3) (layers \"F.Cu\" \"F.Mask\")) "
        "(pad \"5\" smd rect (at -1.4 0.0) (size 0.6 0.4) (layers \"F.Cu\" \"F.Mask\")) "
        "(pad \"6\" smd rect (at 1.4 0.0) (size 0.6 0.4) (layers \"F.Cu\" \"F.Mask\")))");
    subject.pad_nets = {{"1", {2 + 1, "VIN"}}, {"2", {2 + 1, "VIN"}},
                        {"3", {2, "SW"}},      {"4", {2, "SW"}},
                        {"5", {1, "GND"}},     {"6", {2, "SW"}}};
    m.insts.push_back(subject);

    auto pol = default_pcb_emit_policy();
    pol.thermal_credit_needs.clear();
    const std::string thermal_part = "THERMAL_TEST_PART";
    RegulatorFact reg = repository_part_facts().regulators.begin()->second;
    reg.label = "THERMAL_TEST";
    pol.regulators = {{thermal_part, reg}};
    const std::size_t req_vias = static_cast<std::size_t>(layout::nearest_nm(target_vias.value) / layout::nearest_nm(1.0));
    ThermalCopperFact row;
    row.field = {
        {{row_inner_x.value, -wing_inner_y.value}, {row_inner_x.value, wing_inner_y.value},
         {row_outer_x.value, -wing_inner_y.value}, {row_outer_x.value, wing_inner_y.value},
         {row_inner_x.value, -wing_outer_y.value}, {row_inner_x.value, wing_outer_y.value},
         {row_outer_x.value, -wing_outer_y.value}, {row_outer_x.value, wing_outer_y.value}},
        static_cast<int>(req_vias),
        {-pour_half_x.value, -pour_half_y.value, pour_half_x.value, pour_half_y.value},
        {"F.Cu", "B.Cu"},
        "synthetic 8-via regulator geometry"};
    pol.thermal_copper = {{thermal_part, row}};

    auto collect = [&](const PcbModel &board, PcbEmissionResult &res) {
        auto nodes = pcb_emission::thermal_nodes(
            board, pol, [](const std::string &) { return "00000000-0000-0000-0000-000000000001"; }, res, nullptr);
        std::vector<std::pair<double, double>> pts;
        for (Sexpr &v : nodes.vias) {
            const auto *at = pcb_emission::child(v, "at");
            require(at != nullptr, "emitted thermal via must have coordinates");
            const auto &vals = std::get<SexprList>(at->v);
            pts.emplace_back(std::get<double>(vals.at(1).v), std::get<double>(vals.at(2).v));
        }
        return pts;
    };

    {
        PcbEmissionResult clear_res;
        const auto clear_vias = collect(m, clear_res);
        require(clear_vias.size() == req_vias && clear_res.fallback_events.empty(),
                "unobstructed 8-via thermal IC seats all 8 primary preferred sites with 0 lattice events");
    }

    PcbCheckInstance ind;
    ind.ref = "L1";
    ind.value = "4.7uH";
    ind.part_class = PartClass::inductor;
    ind.x = origin_xy.value + ind_dx.value;
    ind.y = origin_xy.value;
    ind.mod = pcb_check_footprint(
        "ind-side",
        "(footprint \"Inductor_SMD:L_8x8\" (layer \"F.Cu\") "
        "(fp_line (start -4 -4) (end 4 -4) (stroke (width 0.1)) (layer \"F.Fab\")) "
        "(fp_line (start 4 -4) (end 4 4) (stroke (width 0.1)) (layer \"F.Fab\")) "
        "(fp_line (start 4 4) (end -4 4) (stroke (width 0.1)) (layer \"F.Fab\")) "
        "(fp_line (start -4 4) (end -4 -4) (stroke (width 0.1)) (layer \"F.Fab\")) "
        "(pad \"1\" smd rect (at -3.3 0) (size 3.0 6.7) (layers \"F.Cu\" \"F.Mask\")) "
        "(pad \"2\" smd rect (at 3.3 0) (size 3.0 6.7) (layers \"F.Cu\" \"F.Mask\")))");
    ind.pad_nets = {{"1", {2, "SW"}}, {"2", {2 + 1, "VIN"}}};
    m.insts.push_back(ind);

    PcbEmissionResult blocked_res;
    const auto vias = collect(m, blocked_res);
    require(vias.size() == req_vias,
            "8-via thermal IC next to inductor_core_keepout must seat all 8/8 thermal vias");
    require(blocked_res.fallback_events.empty() && blocked_res.diagnostics.empty(),
            "secondary preferred-site ring must seat 8/8 vias with 0 thermal_via_lattice fallback fires");
    const double min_ko_gap = pol.thermal_via_size / 2.0 + pol.thermal_via_clear - geom_eps.value;
    for (std::size_t a = 0; a < vias.size(); ++a) {
        const auto &[vx, vy] = vias[a];
        const double dx = std::max(0.0, std::fabs(vx - ind.x) - ind_half.value);
        const double dy = std::max(0.0, std::fabs(vy - ind.y) - ind_half.value);
        require(std::hypot(dx, dy) >= min_ko_gap,
                "secondary preferred thermal via must clear inductor_core_keepout by thermal_via_clear");
        const bool under_cavity = std::fabs(vx - subject.x) < cavity_half.value &&
                                  std::fabs(vy - subject.y) < cavity_half.value;
        require(!under_cavity,
                "secondary preferred thermal via ring must not stuff vias under non-EP IC package cavity");
        for (std::size_t b = a + 1; b < vias.size(); ++b) {
            require(std::hypot(vx - vias[b].first, vy - vias[b].second) >= pol.thermal_via_spacing - geom_eps.value,
                    "secondary preferred thermal vias must respect thermal_via_spacing");
        }
    }
    std::cout << "Thermal secondary preferred-site ring contracts PASS\n";
}
void thermal_ic_perimeter_exit_corridor_contracts() {
    constexpr NamedConstant board_span{"board_span", 200.0, "mm", "test", "synthetic board dimension"};
    constexpr NamedConstant origin_xy{"origin_xy", 100.0, "mm", "test", "regulator centre coordinate"};
    constexpr NamedConstant sw_exit_via_x{"sw_exit_via_x", 2.3, "mm", "test", "thermal via candidate directly ahead of SW perimeter pad exit"};
    constexpr NamedConstant clear_via_x{"clear_via_x", -2.3, "mm", "test", "thermal via candidate ahead of GND perimeter pad"};
    constexpr NamedConstant side_via_y{"side_via_y", 2.8, "mm", "test", "thermal via candidate clear of all perimeter exits"};
    constexpr NamedConstant pour_half{"pour_half", 4.0, "mm", "test", "thermal pour half extent"};
    constexpr NamedConstant peer_dx{"peer_dx", 8.0, "mm", "test", "peer footprint x offset on SW net"};
    constexpr NamedConstant geom_eps{"geom_eps", 1e-6, "mm", "test", "coordinate match tolerance"};
    [[maybe_unused]] constexpr std::array exit_corridor_test_registry{
        board_span, origin_xy, sw_exit_via_x, clear_via_x, side_via_y, pour_half, peer_dx, geom_eps};

    PcbModel m;
    m.origin_x = m.origin_y = 0.0;
    m.board_w = m.board_h = board_span.value;
    m.net_numbers = {{"GND", 1}, {"SW", 2}, {"VIN", 2 + 1}};

    PcbCheckInstance reg_ic;
    reg_ic.ref = "U1";
    reg_ic.value = "THERMAL_TEST";
    reg_ic.x = reg_ic.y = origin_xy.value;
    reg_ic.mod = pcb_check_footprint(
        "vqfn-wide-sw",
        "(footprint \"Test:VQFN_WideSW\" (layer \"F.Cu\") "
        "(pad \"1\" smd rect (at -1.3 -1.2) (size 0.6 0.4) (layers \"F.Cu\" \"F.Mask\")) "
        "(pad \"2\" smd rect (at -1.3 0.0) (size 0.6 0.6) (layers \"F.Cu\" \"F.Mask\")) "
        "(pad \"3\" smd rect (at -1.3 1.2) (size 0.6 0.4) (layers \"F.Cu\" \"F.Mask\")) "
        "(pad \"4\" smd rect (at 1.3 -1.2) (size 0.6 0.4) (layers \"F.Cu\" \"F.Mask\")) "
        "(pad \"5\" smd rect (at 1.3 0.0) (size 0.6 0.6) (layers \"F.Cu\" \"F.Mask\")) "
        "(pad \"6\" smd rect (at 1.3 1.2) (size 0.6 0.4) (layers \"F.Cu\" \"F.Mask\")))");
    reg_ic.pad_nets = {{"1", {2 + 1, "VIN"}}, {"2", {1, "GND"}}, {"3", {2 + 1, "VIN"}},
                       {"4", {2, "SW"}},      {"5", {2, "SW"}},  {"6", {2, "SW"}}};
    m.insts.push_back(reg_ic);

    PcbCheckInstance peer;
    peer.ref = "R1";
    peer.value = "0R";
    peer.x = origin_xy.value + peer_dx.value;
    peer.y = origin_xy.value;
    peer.mod = pcb_check_footprint(
        "peer-res",
        "(footprint \"Resistor_SMD:R_0603\" (layer \"F.Cu\") "
        "(pad \"1\" smd rect (at -0.8 0.0) (size 0.8 0.8) (layers \"F.Cu\" \"F.Mask\")) "
        "(pad \"2\" smd rect (at 0.8 0.0) (size 0.8 0.8) (layers \"F.Cu\" \"F.Mask\")))");
    peer.pad_nets = {{"1", {2, "SW"}}, {"2", {2 + 1, "VIN"}}};
    m.insts.push_back(peer);

    auto pol = default_pcb_emit_policy();
    pol.thermal_credit_needs.clear();
    const std::string thermal_part = "THERMAL_TEST_PART";
    RegulatorFact reg = repository_part_facts().regulators.begin()->second;
    reg.label = "THERMAL_TEST";
    pol.regulators = {{thermal_part, reg}};
    ThermalCopperFact row;
    row.field = {
        {{sw_exit_via_x.value, 0.0}, {clear_via_x.value, 0.0}, {0.0, side_via_y.value}},
        2,
        {-pour_half.value, -pour_half.value, pour_half.value, pour_half.value},
        {"F.Cu", "B.Cu"},
        "synthetic perimeter exit corridor test"};
    pol.thermal_copper = {{thermal_part, row}};

    const auto planned = plan_preferred_thermal_vias(m, pol);
    require(planned.size() == 1 && planned.front().sites.chosen.size() == 2,
            "expected GND-side and clear preferred thermal vias to be seated");
    for (const auto &[vx, vy] : planned.front().sites.chosen) {
        const bool in_sw_corridor = std::fabs(vx - (origin_xy.value + sw_exit_via_x.value)) < geom_eps.value &&
                                    std::fabs(vy - origin_xy.value) < geom_eps.value;
        require(!in_sw_corridor,
                "GND thermal via must not cage wide non-crowded SW perimeter pad exit");
    }
    require(planned.front().sites.rejected.size() == 1 &&
                planned.front().sites.rejected.front().blocker.label == "escape of U1.5",
            "expected SW exit corridor obstacle escape of U1.5 to reject caging GND thermal via");

    PcbModel solo = m;
    solo.insts.pop_back();
    const auto solo_planned = plan_preferred_thermal_vias(solo, pol);
    require(solo_planned.size() == 1 && solo_planned.front().sites.rejected.empty(),
            "single-part synthetic board without external peer on SW must not emit exit-ray blocker");
    std::cout << "Thermal IC perimeter exit corridor contracts PASS\n";
}
}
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
        inductor_and_fiducial_keepout_contracts();
        stackup_2l_4l_isolation_contracts();
        descriptor_near_and_outside_som_contracts();
        fast_speed_and_route_setup_contracts();
        series_pair_hierarchical_and_multihop_contracts();
        inductor_fab_body_keepout_contracts();
        descriptor_shortening_and_tight_anchor_contracts();
        bus_match_setup_and_verify_contracts();
        fptext_overlap_demotion_contracts();
        edge_adjacent_wide_descriptor_slides_inward_intact_contracts();
        balanced_two_line_descriptor_avoids_truncation_contracts();
        post_route_silkscreen_refresh_clears_routed_vias_contracts();
        boot_legend_preserves_full_text_among_small_passives_and_wraps_three_lines_contracts();
        sw_cboot_and_bulk_rails_route_setup_contracts();
        thermal_fiducial_and_inductor_keepout_contracts();
        sexpr_multiline_escape_roundtrip_contracts();
        thermal_secondary_preferred_ring_contracts();
        thermal_ic_perimeter_exit_corridor_contracts();
        std::cout << "PCB emission: " << checks << " checks passed\n";
        return 0;
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
