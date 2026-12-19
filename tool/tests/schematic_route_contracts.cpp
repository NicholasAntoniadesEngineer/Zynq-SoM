// Native full-route differential contracts. Real fixtures capture all 37 carrier
// placements from schgen.layout.place.build + unchanged layout.route.route on
// 2026-09-18 (CPython 3.14, grid 1.27). Synthetic fixtures execute that same route.
// No Python/KiCad runtime is required. Run DATA_DIR [REPOSITORY_ROOT]; the optional
// repository argument also resolves every real fixture through SymbolLibrary.
#include "schgen/schematic_route.hpp"
#include "../src/schematic/schematic_place_internal.hpp"
#include "schgen/board_schematic.hpp"
#include "schgen/json.hpp"
#include "schgen/pack.hpp"
#include "schgen/schematic_place.hpp"
#include "schgen/sexpr.hpp"
#include "schgen/symbols.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <functional>
#include <iostream>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
namespace fs = std::filesystem;
using namespace schgen;

void require(bool value, const std::string& message) {
    if (!value) throw std::runtime_error(message);
}
const JsonNode& field(const JsonNode& n, const std::string& key) {
    const auto* value = object_field(n, key);
    require(value != nullptr, "fixture missing " + key);
    return *value;
}
std::string str(const JsonNode& n, const std::string& key) {
    const auto* value = object_field(n, key);
    return value ? value->string_value : "";
}
double num(const JsonNode& n, const std::string& key) {
    const auto* value = object_field(n, key);
    return value ? value->number_value : 0;
}
bool boolean(const JsonNode& n, const std::string& key) {
    const auto* value = object_field(n, key);
    return value && value->bool_value;
}
RoutePoint point(const JsonNode& n) {
    require(n.kind == JsonKind::Array && n.array_value.size() == 2, "invalid fixture point");
    return {n.array_value[0].number_value, n.array_value[1].number_value};
}

struct Fixture {
    std::string name;
    CircuitSheetIr circuit;
    SchematicRoutePlacement placement;
    std::map<std::string, SymbolDef> symbols;
    std::optional<std::string> error;
    SchematicRoutedSheet expected;
    bool synthetic = false;
};

Fixture fixture(const JsonNode& root) {
    Fixture f;
    f.name = str(root, "name"); f.synthetic = boolean(root,"synthetic");
    const auto& c = field(root,"circuit");
    f.circuit.name = str(c,"name");
    for (const auto& n : field(c,"nets").array_value) {
        CircuitNetIr net;
        net.name = str(n,"name"); net.net_class = str(n,"net_class");
        for (const auto& p : field(n,"pins").array_value) net.pins.push_back({str(p,"ref"),str(p,"pin")});
        f.circuit.nets.push_back(std::move(net));
    }
    const auto& p = field(root,"placement");
    for (const auto& row : field(p,"parts").array_value) {
        SchematicPlacedPart part;
        part.ref=str(row,"ref");part.lib_id=str(row,"lib_id");part.value=str(row,"value");
        part.x=num(row,"x");part.y=num(row,"y");part.rotation=static_cast<int>(num(row,"rotation"));
        part.footprint=str(row,"footprint");f.placement.parts.push_back(std::move(part));
    }
    for (const auto& row : field(p,"powers").array_value) {
        SchematicPlacedPower power;
        power.ref=str(row,"ref");power.lib_id=str(row,"lib_id");power.value=str(row,"value");power.net=str(row,"net");
        power.x=num(row,"x");power.y=num(row,"y");power.rotation=static_cast<int>(num(row,"rotation"));
        f.placement.powers.push_back(std::move(power));
    }
    for (const auto& row : field(p,"hlabels").array_value)
        f.placement.hlabels.push_back({str(row,"name"),num(row,"x"),num(row,"y"),static_cast<int>(num(row,"rotation")),str(row,"shape")});
    for (const auto& row : field(p,"llabels").array_value)
        f.placement.llabels.push_back({str(row,"name"),num(row,"x"),num(row,"y"),static_cast<int>(num(row,"rotation"))});
    for (const auto& row : field(p,"no_connects").array_value)
        f.placement.no_connects.push_back({num(row,"x"),num(row,"y")});
    for (const auto& [net, paths] : field(p,"plans").object_value) {
        std::vector<std::vector<RoutePoint>> polylines;
        for (const auto& path : paths.array_value) {
            std::vector<RoutePoint> points;
            for (const auto& pt : path.array_value) points.push_back(point(pt));
            polylines.push_back(std::move(points));
        }
        f.placement.plans.emplace_back(net,std::move(polylines));
    }
    for (const auto& row : field(p,"boxes").array_value)
        f.placement.boxes.push_back({num(row,"x0"),num(row,"y0"),num(row,"x1"),num(row,"y1"),str(row,"kind"),str(row,"owner")});
    for (const auto& net : field(p,"label_bridged").array_value) f.placement.label_bridged.insert(net.string_value);
    for (const auto& row : field(root,"symbols").array_value) {
        SymbolDef symbol;
        symbol.lib_id=str(row,"lib_id");
        for (const auto& pin : field(row,"pins").array_value)
            symbol.pins.push_back({str(pin,"number"),str(pin,"name"),str(pin,"etype"),num(pin,"x"),num(pin,"y"),
                static_cast<int>(num(pin,"rotation")),num(pin,"length"),boolean(pin,"hidden")});
        f.symbols.emplace(symbol.lib_id,std::move(symbol));
    }
    if(const auto* error=object_field(root,"error")) f.error=error->string_value;
    else {
        const auto& expected=field(root,"expected");
        for(const auto& row:field(expected,"segs").array_value)
            f.expected.segs.push_back({num(row,"x0"),num(row,"y0"),num(row,"x1"),num(row,"y1"),str(row,"net")});
        for(const auto& row:field(expected,"junctions").array_value) {
            const auto pnt=point(row);f.expected.junctions.push_back({pnt.first,pnt.second});
        }
    }
    return f;
}

void same(const SchematicRoutedSheet& actual,const SchematicRoutedSheet& expected) {
    require(actual.segs.size()==expected.segs.size(),"wire count: "+std::to_string(actual.segs.size())+
        " vs "+std::to_string(expected.segs.size()));
    for(std::size_t i=0;i<actual.segs.size();++i) {
        const auto& a=actual.segs[i];const auto& e=expected.segs[i];
        require(a.net==e.net && a.x0==e.x0 && a.y0==e.y0 && a.x1==e.x1 && a.y1==e.y1,
            "wire "+std::to_string(i)+" differs: "+a.net+" ("+std::to_string(a.x0)+","+std::to_string(a.y0)+
            ")->("+std::to_string(a.x1)+","+std::to_string(a.y1)+") expected "+e.net+" ("+
            std::to_string(e.x0)+","+std::to_string(e.y0)+")->("+std::to_string(e.x1)+","+std::to_string(e.y1)+")");
    }
    require(actual.junctions.size()==expected.junctions.size(),"junction count differs");
    for(std::size_t i=0;i<actual.junctions.size();++i)
        require(actual.junctions[i].x==expected.junctions[i].x && actual.junctions[i].y==expected.junctions[i].y,
                "junction order/position differs at "+std::to_string(i));
}

struct Suite {
    int count=0;
    void run(const std::string& name,const std::function<void()>& fn) {
        try{fn();++count;}catch(const std::exception& e){throw std::runtime_error(name+": "+e.what());}
    }
};

void compare(const Fixture& f,const SchematicSymbolResolver& symbols) {
    try {
        const auto actual=route_schematic(f.circuit,f.placement,symbols);
        require(!f.error,"expected rejection was accepted: "+f.error.value_or(""));
        same(actual,f.expected);
        const auto geometry=schematic_route_geometry(f.placement,actual);
        same({geometry.wires,geometry.junctions},actual);
        require(geometry.boxes.size()==f.placement.boxes.size(),"geometry adapter lost boxes");
        for(std::size_t i=0;i<geometry.boxes.size();++i) {
            const auto& a=geometry.boxes[i];const auto& b=f.placement.boxes[i];
            require(a.x0==b.x0 && a.y0==b.y0 && a.x1==b.x1 && a.y1==b.y1 && a.kind==b.kind && a.owner==b.owner,
                    "geometry adapter changed boxes");
        }
        SchematicDesign design;
        design.circuit=f.circuit;design.parts=f.placement.parts;design.no_connects=f.placement.no_connects;
        design.paper="A3";design.wires.push_back({-1,-1,-1,-1});design.junctions.push_back({-1,-1});
        apply_schematic_route(design,actual);apply_schematic_route(design,actual);
        require(design.wires.size()==actual.segs.size() && design.junctions.size()==actual.junctions.size(),
                "emitter adapter appended stale geometry");
        require(design.paper=="A3" && design.parts.size()==f.placement.parts.size() &&
                design.circuit.name==f.circuit.name && design.no_connects.size()==f.placement.no_connects.size(),
                "emitter adapter changed placement/circuit");
    }catch(const SchematicRouteError& e){
        require(f.error && *f.error==e.what(),"wrong routing failure: "+std::string(e.what())+
            "; expected "+f.error.value_or("success"));
    }
}

void contracts(const fs::path& dir,const std::optional<fs::path>& repo) {
    Suite suite;
    std::vector<fs::path> files;
    for(const auto& file:fs::directory_iterator(dir))if(file.path().extension()==".json")files.push_back(file.path());
    std::sort(files.begin(),files.end());
    require(!files.empty(),"no routing fixtures");
    std::optional<SymbolLibrary> library;
    if(repo)library.emplace(*repo);
    std::size_t successes=0,failures=0,real=0,wires=0,junctions=0;
    const auto exercise=[&](const JsonNode& node) {
        const auto f=fixture(node);
        suite.run(f.name,[&]{compare(f,[&](const std::string& id)->const SymbolDef&{return f.symbols.at(id);});});
        if(f.error)++failures;else{++successes;wires+=f.expected.segs.size();junctions+=f.expected.junctions.size();}
        if(!f.synthetic) {
            ++real;
            if(library)suite.run(f.name+" live symbol library",[&] {
                compare(f,[&](const std::string& id)->const SymbolDef&{return library->get(id);});
            });
        }
    };
    for(const auto& file:files) {
        const auto root=parse_json_file(file.string());
        if(root.kind==JsonKind::Array)for(const auto& node:root.array_value)exercise(node);
        else exercise(root);
    }
    suite.run("nonfinite/overflow geometry fails before kernel integer casts",[&] {
        CircuitSheetIr c;c.nets.push_back({"N","signal",{}});
        for(const auto bad:{std::numeric_limits<double>::infinity(),std::numeric_limits<double>::quiet_NaN(),1e100}) {
            SchematicRoutePlacement p;p.plans={{"N",{{{bad,0},{0,0}}}}};
            bool rejected=false;
            try{route_schematic(c,p,SchematicSymbolResolver{});}catch(const SchematicRouteError&){rejected=true;}
            require(rejected,"invalid coordinate accepted");
        }
    });
    suite.run("near-grid aliases fail instead of repeating an unproductive join",[&] {
        CircuitSheetIr c;c.nets.push_back({"N","signal",{}});
        SchematicRoutePlacement p;
        p.hlabels={{"N",0,0,0,"bidirectional"},{"N",0.001,0,0,"bidirectional"}};
        try{route_schematic(c,p,SchematicSymbolResolver{});}
        catch(const SchematicRouteError& e){
            require(std::string(e.what())=="net N: grid join made no connectivity progress","wrong alias diagnostic");
            return;
        }
        throw std::runtime_error("near-grid aliases caused a false successful join");
    });
    suite.run("opposite-sign endpoints cannot overflow a kernel span",[&] {
        CircuitSheetIr c;c.nets.push_back({"N","signal",{}});
        SchematicRoutePlacement p;p.plans={{"N",{{{-2540000000.0,0},{2540000000.0,0}}}}};
        try{route_schematic(c,p,SchematicSymbolResolver{});}
        catch(const SchematicRouteError& e){
            require(std::string(e.what())=="route: segment exceeds the native schematic cell span","wrong span diagnostic");
            return;
        }
        throw std::runtime_error("overflowing cell span accepted");
    });
    suite.run("diagnostic components retain bonds, anchors, and disconnected islets",[&] {
        const RoutePoint a{0,0}, b{1.27,0}, c{2.54,0}, d{5.08,0}, isolated{9.01,7.03};
        const auto comps=schematic_route_components({{a,b}}, {a,d}, {isolated}, {c}, {{b,c},{c,d}});
        require(comps.size()==2,"bonded component or isolated power anchor lost");
        std::set<std::set<RoutePoint>> sets;
        for(const auto& comp:comps)sets.emplace(comp.begin(),comp.end());
        require(sets==std::set<std::set<RoutePoint>>{{a,b,c,d},{isolated}},"wrong component membership");
        require(schematic_route_components({}, {}, {}, {}, {}).empty(),"empty graph has a component");
    });
    suite.run("diagnostic components do not invent interior taps or orthogonal restrictions",[&] {
        const RoutePoint a{0.1,0.2}, b{2.1,2.2}, mid{1.1,1.2};
        const auto comps=schematic_route_components({{a,b}}, {mid}, {}, {}, {});
        require(comps.size()==2,"unsplit interior pin was joined by diagnostic topology");
    });
    suite.run("diagnostic components reject nonfinite topology keys",[&] {
        try{schematic_route_components({}, {}, {{std::numeric_limits<double>::quiet_NaN(),0}}, {}, {});}
        catch(const SchematicRouteError& e){
            require(std::string(e.what())=="route components: points must be finite","wrong component diagnostic");
            return;
        }
        throw std::runtime_error("NaN component key accepted");
    });
    suite.run("compatibility join normalizes duplicate grid starts and compresses its path",[&] {
        RouteGrid grid;
        const auto path=schematic_route_join(grid,"N",{{0,0},{0.001,0},{0,0}},{{2.54,2.54}});
        require(path==std::vector<RoutePoint>{{0,0},{2.54,0},{2.54,2.54}},"join tie/compression changed");
        require(grid.owners().empty(),"path search changed ownership");
    });
    suite.run("compatibility join preserves blocked-corridor diagnostic",[&] {
        RouteGrid grid;
        grid.claim("OTHER",{{1,0},{-1,0},{0,1},{0,-1}},"cage");
        try{schematic_route_join(grid,"N",{{0,0}},{{2.54,0}});}
        catch(const SchematicRouteError& e){
            require(std::string(e.what())=="net N: no free corridor joins its parts — placement must expand", "wrong join error");
            return;
        }
        throw std::runtime_error("blocked join accepted");
    });
    suite.run("dijkstra join avoids clear text/rail walls and minimizes bends over zig-zag",[&] {
        constexpr double g = 1.27;
        constexpr double clr = route_grid_constants::schematic_wire_clearance.value;
        RouteGrid clear_grid;
        clear_grid.block_box(g, 0.0, 3.0 * g, g, g);
        clear_grid.block_box_clear(g, 0.0, 3.0 * g, g, g, clr);
        clear_grid.block_box_clear(4.0 * g, 0.0, 5.0 * g, g, g, clr, "VCC");
        const auto bfs_grazing = route_bfs_join(clear_grid, "SIG", {{0.0, 0.0}}, {{6.0 * g, 0.0}}, g);
        require(bfs_grazing == std::vector<RoutePoint>{{0.0, 0.0}, {6.0 * g, 0.0}}, "baseline bfs should graze unpadded edge");
        const auto clean_path = route_dijkstra_join(clear_grid, "SIG", {{0.0, 0.0}}, {{6.0 * g, 0.0}}, g);
        require(clean_path.size() >= 4 && clean_path.front() == RoutePoint{0.0, 0.0} && clean_path.back() == RoutePoint{6.0 * g, 0.0},
                "dijkstra join must detour around clear walls");
        const std::vector<std::array<double, 4>> walls{{g, 0.0, 3.0 * g, g}, {4.0 * g, 0.0, 5.0 * g, g}};
        for (std::size_t i = 0; i + 1 < clean_path.size(); ++i) {
            const double lo_x = std::min(clean_path[i].first, clean_path[i + 1].first);
            const double hi_x = std::max(clean_path[i].first, clean_path[i + 1].first);
            const double lo_y = std::min(clean_path[i].second, clean_path[i + 1].second);
            const double hi_y = std::max(clean_path[i].second, clean_path[i + 1].second);
            for (const auto& w : walls) {
                const bool hits = lo_x - clr < w[2] && hi_x + clr > w[0] && lo_y - clr < w[3] && hi_y + clr > w[1];
                require(!hits, "dijkstra path violated 0.127 mm clearance against text/rail wall");
            }
        }
        RouteGrid bend_grid;
        bend_grid.claim("WALL", {{1, 0}, {3, 0}, {2, 1}, {0, 2}, {4, 2}, {1, -1}, {2, -1}, {3, -1}, {1, -2}, {2, -2}, {3, -2}}, "chicane");
        const auto zigzag = route_bfs_join(bend_grid, "SIG", {{0.0, 0.0}}, {{4.0 * g, 0.0}}, g);
        const auto smooth = route_dijkstra_join(bend_grid, "SIG", {{0.0, 0.0}}, {{4.0 * g, 0.0}}, g);
        require(zigzag.size() >= 2 && smooth.size() >= 2, "both paths must connect");
        const std::size_t zigzag_bends = zigzag.size() - 2;
        const std::size_t smooth_bends = smooth.size() - 2;
        require(smooth_bends < zigzag_bends && smooth_bends == 2,
                "dijkstra join must minimize bends compared to zig-zag path (" + std::to_string(smooth_bends) + " vs " + std::to_string(zigzag_bends) + ")");
    });
    suite.run("clean schematic routing reduces bends with zero clearance violations while 3-arg remains untouched",[&] {
        constexpr double g = 1.27;
        CircuitSheetIr circuit;
        circuit.name = "clean_route_test";
        circuit.nets.push_back({"SIG", "signal", {{"U1", "1"}, {"U2", "1"}, {"U3", "1"}}});
        SymbolDef sym;
        sym.lib_id = "Test:Pin";
        sym.pins.push_back({"1", "P1", "passive", 0.0, 0.0, 0, 0.0, false});
        SchematicRoutePlacement placement;
        const auto add_part = [&](const std::string& ref, double x, double y) {
            SchematicPlacedPart part;
            part.ref = ref;
            part.lib_id = "Test:Pin";
            part.value = "P";
            part.x = x;
            part.y = y;
            part.rotation = 0;
            part.footprint = "Test:FP";
            placement.parts.push_back(std::move(part));
        };
        add_part("U1", 0.0, 0.0);
        add_part("U2", 6.0 * g, 0.0);
        add_part("U3", 6.0 * g, 1.0 * g);
        placement.boxes.push_back({1.5 * g, -1.0 * g, 4.5 * g, 1.0 * g, "value", "R99"});
        const SchematicSymbolResolver resolver = [&](const std::string& id) -> const SymbolDef& {
            require(id == sym.lib_id, "unexpected symbol id");
            return sym;
        };
        const auto legacy = route_schematic(circuit, placement, resolver);
        const auto legacy_again = route_schematic(circuit, placement, resolver);
        same(legacy, legacy_again);
        const auto clean = route_schematic(circuit, placement, resolver, SchematicRouteOptions::clean());
        require(!clean.segs.empty(), "clean schematic route must emit wires");
        const auto legacy_vis = check_visual_geometry(schematic_route_geometry(placement, legacy));
        require(!legacy_vis.ok, "3-arg route_schematic must retain legacy grazing behavior untouched");
        const auto clean_vis = check_visual_geometry(schematic_route_geometry(placement, clean));
        require(clean_vis.ok, "SchematicRouteOptions::clean() must produce zero box/wire clearance violations: " + clean_vis.summary());
        const auto count_bends = [](const std::vector<VisualSegment>& segs) -> std::size_t {
            std::map<RoutePoint, std::pair<bool, bool>> dirs;
            for (const auto& s : segs) {
                const bool horiz = s.y0 == s.y1;
                const bool vert = s.x0 == s.x1;
                for (const RoutePoint p : {RoutePoint{s.x0, s.y0}, RoutePoint{s.x1, s.y1}}) {
                    auto& d = dirs[p];
                    d.first = d.first || horiz;
                    d.second = d.second || vert;
                }
            }
            std::size_t bends = 0;
            for (const auto& [pt, d] : dirs) {
                if (d.first && d.second) ++bends;
            }
            return bends;
        };
        const std::size_t legacy_bends = count_bends(legacy.segs);
        const std::size_t clean_bends = count_bends(clean.segs);
        require(clean_bends <= legacy_bends,
                "SchematicRouteOptions::clean() must produce fewer or equal bends (" + std::to_string(clean_bends) + " vs " + std::to_string(legacy_bends) + ")");
    });
    suite.run("passive_90deg_text_no_overlap",[&] {
        const std::string sym_raw =
            "(symbol \"Device:R\""
            " (symbol \"R_0_1\" (rectangle (start -1.016 -2.54) (end 1.016 2.54)))"
            " (symbol \"R_1_1\""
            "  (pin passive line (at 0 3.81 270) (length 1.27) (name \"~\" (effects (font (size 1.27 1.27)))) (number \"1\" (effects (font (size 1.27 1.27)))))"
            "  (pin passive line (at 0 -3.81 90) (length 1.27) (name \"~\" (effects (font (size 1.27 1.27)))) (number \"2\" (effects (font (size 1.27 1.27)))))))";
        SymbolLibrary base_lib(std::vector<fs::path>{});
        auto lib = base_lib.with_definitions({parse_symbol("Device:R", sexpr_loads(sym_raw))});
        CircuitSheetIr circuit;
        circuit.name = "passive_90deg";
        CircuitPartIr r1;
        r1.ref = "R1";
        r1.lib_id = "Device:R";
        r1.value = "100k_1pct";
        r1.footprint = "R_0603";
        CircuitPartIr r2;
        r2.ref = "R2";
        r2.lib_id = "Device:R";
        r2.value = "4k7_0.1pct";
        r2.footprint = "R_0603";
        circuit.parts.push_back(std::move(r1));
        circuit.parts.push_back(std::move(r2));
        circuit.nets.push_back({"+3V3", "power", {{"R1", "1"}, {"R2", "1"}}});
        circuit.nets.push_back({"GND", "ground", {{"R1", "2"}, {"R2", "2"}}});
        SchematicSpacing sp;
        sp.refine = true;
        schematic_place::Engine eng(circuit, lib, sp);
        eng.passive("R1", 50.8, 50.8, 90, "right");
        eng.passive("R2", 80.01, 50.8, 270, "left");
        require(eng.pl.parts.size() == 2, "expected both horizontal passives placed");
        for (std::size_t idx = 0; idx < eng.pl.parts.size(); ++idx) {
            const auto& part = eng.pl.parts[idx];
            require(part.ref_pos.has_value() && part.val_pos.has_value(), "passive text positions missing");
            require(part.ref_pos->rotation == 0 && part.val_pos->rotation == 0,
                    "90-deg rotated passive must emit horizontal readable text");
            require(std::fabs(part.ref_pos->x - part.x) < 1e-6 && std::fabs(part.val_pos->x - part.x) < 1e-6,
                    "horizontal passive text must center on part x");
            const auto body = schematic_place::body_box_page(lib.get("Device:R"), part.x, part.y, part.rotation, "body", part.ref);
            require(part.ref_pos->y < body.y0 && part.val_pos->y > body.y1,
                    "horizontal passive reference and value must sit above and below body");
        }
        const auto vis = check_visual_geometry({eng.pl.boxes, {}, {}});
        require(vis.ok, "90-deg passive text boxes must pass visual gate with zero overlap: " + vis.summary());
    });
    suite.run("refine_passive_text_follows_pin_axis_not_rotation",[&] {
        const std::string sym_raw =
            "(symbol \"Test:CELL\""
            " (symbol \"CELL_0_1\" (rectangle (start -2.54 2.54) (end 2.54 -2.54)))"
            " (symbol \"CELL_1_1\""
            "  (pin passive line (at -5.08 0 0) (length 2.54) (name \"1\" (effects (font (size 1.27 1.27)))) (number \"1\" (effects (font (size 1.27 1.27)))))"
            "  (pin passive line (at 5.08 0 180) (length 2.54) (name \"2\" (effects (font (size 1.27 1.27)))) (number \"2\" (effects (font (size 1.27 1.27)))))))";
        SymbolLibrary base_lib(std::vector<fs::path>{});
        auto lib = base_lib.with_definitions({parse_symbol("Test:CELL", sexpr_loads(sym_raw))});
        const std::vector<int> rotations{0, 90, 180, 270};
        CircuitSheetIr circuit;
        circuit.name = "horizontal_pin_cell";
        for (std::size_t k = 0; k < rotations.size(); ++k) {
            CircuitPartIr cell;
            cell.ref = "B" + std::to_string(k + 1);
            cell.lib_id = "Test:CELL";
            cell.value = "COIN_CELL_HOLDER_12MM";
            cell.footprint = "CELL_SMD";
            circuit.parts.push_back(cell);
            circuit.nets.push_back({"CELL_" + std::to_string(k + 1), "port", {{cell.ref, "1"}}});
        }
        circuit.nets.push_back({"GND", "ground", {{"B1", "2"}, {"B2", "2"}, {"B3", "2"}, {"B4", "2"}}});
        SchematicSpacing sp;
        sp.refine = true;
        schematic_place::Engine eng(circuit, lib, sp);
        constexpr double pitch = 50.8;
        constexpr double stem = 5.08;
        for (std::size_t k = 0; k < rotations.size(); ++k) {
            eng.passive(circuit.parts[k].ref, pitch * static_cast<double>(k + 1), pitch, rotations[k], k % 2 ? "left" : "right");
        }
        require(eng.pl.parts.size() == rotations.size(), "expected every cell placed");
        const auto& symbol = lib.get("Test:CELL");
        SheetGeometry geo{eng.pl.boxes, {}, {}};
        std::size_t upright = 0;
        for (const auto& part : eng.pl.parts) {
            require(part.ref_pos.has_value() && part.val_pos.has_value(), "cell text positions missing");
            require(part.ref_pos->rotation == 0 && part.val_pos->rotation == 0,
                    part.ref + " refine text must stay horizontal at rotation " + std::to_string(part.rotation));
            const auto body = schematic_place::body_box_page(symbol, part.x, part.y, part.rotation, "body", part.ref);
            const auto a = pin_page_position(symbol.pins[0], part.x, part.y, part.rotation);
            const auto b = pin_page_position(symbol.pins[1], part.x, part.y, part.rotation);
            const bool vertical_pins = std::fabs(a.second - b.second) > std::fabs(a.first - b.first);
            if (vertical_pins) {
                ++upright;
                const bool ref_beside = part.ref_pos->x > body.x1 || part.ref_pos->x < body.x0;
                const bool val_beside = part.val_pos->x > body.x1 || part.val_pos->x < body.x0;
                require(ref_beside && val_beside,
                        part.ref + " has vertical pins at rotation " + std::to_string(part.rotation) +
                        " so refine text must sit beside the body, not on its pin stems");
            } else {
                require(part.ref_pos->y < body.y0 && part.val_pos->y > body.y1,
                        part.ref + " has horizontal pins so refine text must sit above and below the body");
            }
            const std::pair<double, double> tips[2] = {a, b};
            for (std::size_t pin_index = 0; pin_index < 2; ++pin_index) {
                const auto& tip = tips[pin_index];
                const double ux = tip.first - part.x, uy = tip.second - part.y;
                const double len = std::hypot(ux, uy);
                require(len > 0.0, "cell pin tip must leave the symbol origin");
                const std::string net = pin_index == 0 ? "CELL_" + part.ref : "GND";
                geo.wires.push_back({tip.first, tip.second, tip.first + ux / len * stem, tip.second + uy / len * stem, net});
            }
        }
        require(upright == 2, "rotations 90 and 270 must turn the horizontal-pin cell upright");
        const auto vis = check_visual_geometry(geo);
        require(vis.ok, "pin stems of a horizontal-pin two-terminal part must clear its refine text: " + vis.summary());
    });
    if (library) suite.run("refine_grafts_horizontal_pin_cell_off_connector_live_library",[&] {
        CircuitSheetIr circuit;
        circuit.name = "horizontal_pin_cell_graft";
        const auto add_part = [&](const std::string& ref, const std::string& lib_id, const std::string& value) {
            CircuitPartIr part;
            part.ref = ref;
            part.lib_id = lib_id;
            part.value = value;
            part.footprint = lib_id;
            circuit.parts.push_back(std::move(part));
        };
        add_part("U1", "RV-3028-C7-32.768kHz-1ppm-TA-QC:RV-3028-C7-32.768kHz-1ppm-TA-QC", "RV-3028-C7-32.768kHz-1ppm-TA-QC");
        add_part("R1", "Device:R", "10k");
        add_part("C1", "Device:C", "100n");
        add_part("B1", "KH-CR1220-2:KH-CR1220-2", "KH-CR1220-2");
        add_part("J1", "Connector_Generic:Conn_01x03", "Header_1x03_2.54mm");
        add_part("R2", "Device:R", "10k");
        circuit.nets.push_back({"+3V3", "power", {{"U1", "7"}, {"R1", "1"}, {"C1", "1"}}});
        circuit.nets.push_back({"GND", "ground", {{"U1", "5"}, {"U1", "8"}, {"C1", "2"}, {"B1", "2"}, {"R2", "2"}}});
        circuit.nets.push_back({"I2C_SCL", "port", {{"U1", "3"}}});
        circuit.nets.push_back({"I2C_SDA", "port", {{"U1", "4"}}});
        circuit.nets.push_back({"INT_N", "signal", {{"U1", "2"}, {"R1", "2"}}});
        circuit.nets.push_back({"CELL_PULLDOWN", "signal", {{"J1", "1"}, {"R2", "1"}}});
        circuit.nets.push_back({"CELL_RAW", "signal", {{"B1", "1"}, {"J1", "3"}}});
        circuit.nets.push_back({"CELL_BACKUP", "signal", {{"U1", "6"}, {"J1", "2"}}});
        circuit.nc.push_back({"U1", "1"});
        SchematicSpacing refined;
        refined.refine = true;
        const auto pages = place_schematic_pages(circuit, *library, refined);
        std::set<std::string> placed;
        for (const auto& page : pages.pages)
            for (const auto& part : page.placement.parts) placed.insert(part.ref);
        for (const auto& part : circuit.parts)
            require(placed.count(part.ref) != 0, "refine placement must seat " + part.ref + " beside the nets it hangs from");
    });
    suite.run("refine_horizontal_passive_clears_adjacent_ic_pin_row",[&] {
        const std::string ic_raw =
            "(symbol \"Test:IC3\""
            " (symbol \"IC3_0_1\" (rectangle (start -5.08 -5.08) (end 5.08 5.08)))"
            " (symbol \"IC3_1_1\""
            "  (pin input line (at -7.62 2.54 0) (length 2.54) (name \"A\" (effects (font (size 1.27 1.27)))) (number \"1\" (effects (font (size 1.27 1.27)))))"
            "  (pin input line (at -7.62 0 0) (length 2.54) (name \"B\" (effects (font (size 1.27 1.27)))) (number \"2\" (effects (font (size 1.27 1.27)))))"
            "  (pin power_in line (at 7.62 0 180) (length 2.54) (name \"GND\" (effects (font (size 1.27 1.27)))) (number \"3\" (effects (font (size 1.27 1.27)))))))";
        const std::string res_raw =
            "(symbol \"Device:R\""
            " (symbol \"R_0_1\" (rectangle (start -1.016 -2.54) (end 1.016 2.54)))"
            " (symbol \"R_1_1\""
            "  (pin passive line (at 0 3.81 270) (length 1.27) (name \"~\" (effects (font (size 1.27 1.27)))) (number \"1\" (effects (font (size 1.27 1.27)))))"
            "  (pin passive line (at 0 -3.81 90) (length 1.27) (name \"~\" (effects (font (size 1.27 1.27)))) (number \"2\" (effects (font (size 1.27 1.27)))))))";
        SymbolLibrary base_lib(std::vector<fs::path>{});
        auto lib = base_lib.with_definitions({
            parse_symbol("Test:IC3", sexpr_loads(ic_raw)),
            parse_symbol("Device:R", sexpr_loads(res_raw))});
        CircuitSheetIr circuit;
        circuit.name = "inline_passive_ic_corridor";
        CircuitPartIr ic{"U1", "Test:IC3", "IC3", "IC3", {}, {}, {}};
        CircuitPartIr r1{"R1", "Device:R", "10k", "R_0603", {}, {}, {}};
        circuit.parts.push_back(std::move(ic));
        circuit.parts.push_back(std::move(r1));
        circuit.nets.push_back({"SIG_A", "port", {{"U1", "1"}}});
        circuit.nets.push_back({"SIG_B", "signal", {{"U1", "2"}, {"R1", "1"}}});
        circuit.nets.push_back({"SIG_B_OUT", "port", {{"R1", "2"}}});
        circuit.nets.push_back({"GND", "ground", {{"U1", "3"}}});
        SchematicSpacing sp;
        sp.refine = true;
        schematic_place::Engine eng(circuit, lib, sp);
        eng._place_body("U1", 101.6, 50.8);
        eng.passive("R1", 76.2, 50.8, 270, "right");
        require(eng.pl.parts.size() == 2, "expected IC and inline horizontal passive placed");
        const auto& rpart = eng.pl.parts.back();
        require(rpart.ref_pos.has_value() && rpart.val_pos.has_value(), "inline passive text positions missing");
        require(rpart.ref_pos->rotation == 0 && rpart.val_pos->rotation == 0,
                "inline horizontal passive must emit readable horizontal text");
        SheetGeometry geo{eng.pl.boxes, {}, {}};
        geo.wires.push_back({93.98, 48.26, 63.5, 48.26, "SIG_A"});
        geo.wires.push_back({93.98, 50.8, 80.01, 50.8, "SIG_B"});
        geo.wires.push_back({72.39, 50.8, 63.5, 50.8, "SIG_B_OUT"});
        const auto vis = check_visual_geometry(geo);
        require(vis.ok, "horizontal passive beside an IC side-pin corridor must not block the adjacent pin row: " + vis.summary());
    });
    suite.run("dijkstra_preraster_equivalence_and_nearest_comp",[&] {
        constexpr double g = 1.27;
        constexpr double clr = route_grid_constants::schematic_wire_clearance.value;
        RouteGrid stem_grid;
        stem_grid.claim("SIG", {{-1, 0}, {0, 0}}, "stem");
        const auto stem_path = route_dijkstra_join(stem_grid, "SIG", {{0.0, 0.0}}, {{3.0 * g, 2.0 * g}}, g);
        require(stem_path.size() == 3 && stem_path[0] == RoutePoint{0.0, 0.0} &&
                stem_path[1] == RoutePoint{3.0 * g, 0.0} && stem_path[2] == RoutePoint{3.0 * g, 2.0 * g},
                "pin-exit stem bias must exit straight out of the pin tip before turning");

        RouteGrid soft_grid;
        soft_grid.block_box(g, -0.5 * g, 5.0 * g, 0.5 * g, g);
        soft_grid.block_box_clear(2.5 * g, -4.0 * g, 3.5 * g, -0.5 * g, g, clr);
        soft_grid.block_box_clear(1.0 * g, 0.5 * g, 5.0 * g, 4.0 * g, g, clr);
        soft_grid.claim("WALL", {{3, -5}, {3, -6}, {3, -7}, {3, -8}, {3, -9}, {3, -10}, {3, -11}, {3, -12},
                                 {3, -13}, {3, -14}, {3, -15}, {3, -16}, {3, -17}, {3, 5}, {3, 6}, {3, 7},
                                 {3, 8}, {3, 9}, {3, 10}, {3, 11}, {3, 12}, {3, 13}, {3, 14}, {3, 15}, {3, 16}, {3, 17}},
                        "corridor_fence");
        const auto soft_path = route_dijkstra_join(soft_grid, "SIG", {{0.0, 0.0}}, {{6.0 * g, 0.0}}, g);
        require(soft_path.size() >= 4 && soft_path.front() == RoutePoint{0.0, 0.0} &&
                soft_path.back() == RoutePoint{6.0 * g, 0.0},
                "soft-clearance tier must connect when strict clear corridors are blocked");
        const bool took_shorter_clear_crossing = std::all_of(soft_path.begin(), soft_path.end(),
                                                             [](const RoutePoint& pt) { return pt.second <= 0.0; });
        require(took_shorter_clear_crossing,
                "soft-clearance tier must prefer fewer penalized clear-wall crossings over longer text slicing");

        CircuitSheetIr circuit;
        circuit.name = "nearest_comp_mst";
        circuit.nets.push_back({"MST", "signal", {{"U1", "1"}, {"U2", "1"}, {"U3", "1"}}});
        SymbolDef sym;
        sym.lib_id = "Test:Pin";
        sym.pins.push_back({"1", "P1", "passive", 0.0, 0.0, 0, 0.0, false});
        SchematicRoutePlacement placement;
        const auto add_pin = [&](const std::string& ref, double x, double y) {
            SchematicPlacedPart part;
            part.ref = ref;
            part.lib_id = "Test:Pin";
            part.value = "P";
            part.x = x;
            part.y = y;
            part.rotation = 0;
            part.footprint = "Test:FP";
            placement.parts.push_back(std::move(part));
        };
        add_pin("U1", 0.0, 0.0);
        add_pin("U2", 10.0 * g, 0.0);
        add_pin("U3", 2.0 * g, 0.0);
        placement.boxes.push_back({5.0 * g, -2.0 * g, 7.0 * g, 2.0 * g, "body", "BLK"});
        const SchematicSymbolResolver resolver = [&](const std::string&) -> const SymbolDef& { return sym; };
        const auto routed = route_schematic(circuit, placement, resolver, SchematicRouteOptions::clean());
        const auto vis = check_visual_geometry(schematic_route_geometry(placement, routed));
        require(vis.ok, "nearest-component MST route must pass visual check: " + vis.summary());
        double total_len = 0.0;
        for (const auto& s : routed.segs) {
            total_len += std::fabs(s.x1 - s.x0) + std::fabs(s.y1 - s.y0);
        }
        require(total_len <= 16.5 * g,
                "nearest-component join must connect nearby U1-U3 directly before detouring to U2 (len=" + std::to_string(total_len) + ")");
    });
    suite.run("root_hierarchy_visual_gate",[&] {
        SymbolLibrary lib(std::vector<fs::path>{});
        auto make_sheet = [](const std::string& name, int n_ports, std::int64_t band, const std::string& prefix = "P") {
            SchematicDesign d;
            d.circuit.schema = "schgen.circuit/1";
            d.circuit.name = name;
            d.circuit.title = name;
            for (int k = 0; k < n_ports; ++k) {
                const std::string pname = prefix + std::to_string(k);
                d.circuit.nets.push_back({pname, "port", {}});
                d.hlabels.push_back({pname, 0.0, 0.0, 0, "bidirectional"});
            }
            return BoardSheetDesign{std::move(d), band, std::nullopt};
        };
        const auto clean = make_board_hierarchy({make_sheet("alpha", 2, 1), make_sheet("beta", 2, 2)}, lib, "root_ok", "schematic");
        require(clean.root.sheets.size() == 2, "clean root hierarchy must succeed");

        std::vector<BoardSheetDesign> long_filenames{
            make_sheet("very_long_sheet_name_causing_root_filename_overlap_regression_00", 0, 1),
            make_sheet("tall_filler", 80, 2),
            make_sheet("col1_sheet", 20, 3, "LONG_NEXT_COLUMN_PORT_")};
        const auto widened = make_board_hierarchy(long_filenames, lib, "root_widened", "schematic");
        require(widened.root.sheets.size() == 3, "widened root hierarchy must include all sheets");
        const auto& long_sym = widened.root.sheets[0];
        const auto& next_col = widened.root.sheets[2];
        const double file_right = long_sym.x + text_wh(long_sym.file, 1.27, default_engine_config.char_w, 1.6).first;
        double min_next_label_x = std::numeric_limits<double>::infinity();
        for (const auto& h : widened.root.hlabels) {
            if (std::fabs(h.x - (next_col.x - 12.7)) > 1e-3) continue;
            const Box4 lb = glabel_box(h.name, h.x, h.y, h.rotation, 1.27,
                                       default_engine_config.char_w, 1.6, 2.0, 1.6, 0.254);
            min_next_label_x = std::min(min_next_label_x, lb.x0);
        }
        require(std::isfinite(min_next_label_x) && min_next_label_x > file_right,
                "next-column hierarchical labels must clear long sheet filename text");
    });
    std::cout<<suite.count<<" schematic routing contracts passed ("<<real<<" real carrier sheets, "
        <<successes<<" successful baselines, "<<failures<<" rejection baselines, "
        <<wires<<" ordered wires, "<<junctions<<" ordered junctions)\n";
}
}  // namespace

int main(int argc,char** argv) {
    try {
        require(argc==2 || argc==3,"usage: schematic_route_contracts FIXTURE_DIR [REPOSITORY_ROOT]");
        contracts(argv[1],argc==3 ? std::optional<fs::path>{argv[2]} : std::nullopt);
        return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
