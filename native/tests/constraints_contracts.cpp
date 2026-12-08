#include <algorithm>
#include "schgen/run_config.hpp"
#include "schgen/stackup.hpp"
#include "schgen/constraints.hpp"
#include <iostream>

namespace {
std::size_t checks = 0;
void require(bool condition, const std::string& detail) {
    ++checks; if (!condition) throw std::runtime_error(detail);
}
const schgen::JsonNode& field(const schgen::JsonNode& n, const std::string& key) {
    const auto* p = schgen::object_field(n,key);
    require(p != nullptr,"missing " + key); return *p;
}
template <class Call> void rejects(Call call, const std::string& needle) {
    bool thrown = false;
    try { call(); } catch (const std::runtime_error& error) {
        thrown = std::string(error.what()).find(needle) != std::string::npos;
        if (!thrown) throw std::runtime_error("expected '" + needle + "', got: " + error.what());
    }
    require(thrown,"accepted: expected '" + needle + "'");
}
std::string replaced(std::string text, const std::string& before, const std::string& after) {
    const auto at = text.find(before);
    require(at != std::string::npos,"missing mutation " + before);
    return text.replace(at,before.size(),after);
}
}
int main(int argc,char** argv) {
    using namespace schgen;
    try {
        require(argc == 3,"usage: constraints_contracts REPOSITORY FIXTURES");
        const std::filesystem::path run_file=std::filesystem::path(argv[1])/run_config_file;
        rejects([]{board_stackup();},"no stack-up is selected");
        rejects([&]{load_run_config(run_file.parent_path()/"absent"/run_config_file);},"not found");
        rejects([&]{apply_run_config(run_file,"absent");},"'stackup' names no stack-up for board 'absent'");
        const std::string run_text="{\"schema\":\"schgen.run/1\",\"boards\":[\"carrier\"],\"output\":\"out\",\"squeeze\":false,\"arrange\":false,\"construct\":false,\"plan\":false,\"route\":false,\"seed_boards\":false,\"renders\":false,\"labels\":false,\"timing\":false,\"plane_net\":\"GND\",\"audit_projections\":0,\"stackup\":{\"carrier\":\"JLC06161H-3313\"},\"density\":{\"carrier\":10},\"fabrication\":{\"carrier\":{\"fabricator\":\"jlcpcb\",\"copper\":{\"outer_oz\":1,\"inner_oz\":0.5},\"finish\":\"ENIG\",\"assembly_service\":\"standard\",\"build_count\":5}},\"search\":{\"mode\":\"quick\",\"layout_seeds\":8,\"power_seeds\":4,\"route_seeds\":3,\"promote\":3,\"threads\":4,\"objective\":[\"area\",\"airwire\"],\"max_minutes\":null,\"max_outline_mm\":null,\"reliability\":{\"pass_rate\":0.8,\"area_spread\":0.05,\"basis\":\"integrator's decision 2026-11-21; revisit after the first sweeps on three boards\"}},\"overmold_parts\":{}}";
        require(parse_run_config(parse_json_text(run_text)).stackup_of("carrier")=="JLC06161H-3313","complete run configuration rejected");
        rejects([&]{parse_run_config(parse_json_text(replaced(run_text,"{\"carrier\":\"JLC06161H-3313\"}","{}")));},"'stackup' names no stack-up for board 'carrier'");
        rejects([&]{parse_run_config(parse_json_text(replaced(run_text,"\"output\"","\"surprise\":true,\"output\"")));},"surprise");
        const auto parsed_search=parse_run_config(parse_json_text(run_text)).search;
        require(parsed_search.layout_seeds==8&&parsed_search.power_seeds==4,"the run configuration states the number of layout seeds and of power seeds");
        require(parsed_search.route_seeds==3,"the run configuration states the number of orders a board that does not route clean is routed in");
        rejects([&]{parse_run_config(parse_json_text(replaced(run_text,"\"route_seeds\":3,","")));},"'search.route_seeds' is missing or not a number");
        rejects([&]{parse_run_config(parse_json_text(replaced(run_text,"\"route_seeds\":3,","\"route_seeds\":0,")));},"'search.route_seeds' must be a whole number of at least one");
        const std::string counts="\"layout_seeds\":8,\"power_seeds\":4";
        rejects([&]{parse_run_config(parse_json_text(replaced(run_text,counts,"\"seeds\":[0,1],\"layout_seeds\":8,\"power_seeds\":4")));},"'search.seeds' is gone");
        rejects([&]{parse_run_config(parse_json_text(replaced(run_text,counts,"\"seeds\":[0,1]")));},"'search.seeds' is gone");
        rejects([&]{parse_run_config(parse_json_text(replaced(run_text,counts,"\"power_seeds\":4")));},"'search.layout_seeds' is missing or not a number");
        rejects([&]{parse_run_config(parse_json_text(replaced(run_text,counts,"\"layout_seeds\":8")));},"'search.power_seeds' is missing or not a number");
        rejects([&]{parse_run_config(parse_json_text(replaced(run_text,counts,"\"layout_seeds\":[0,1],\"power_seeds\":4")));},"'search.layout_seeds' is missing or not a number");
        rejects([&]{parse_run_config(parse_json_text(replaced(run_text,counts,"\"layout_seeds\":0,\"power_seeds\":4")));},"'search.layout_seeds' must be a whole number of at least one");
        rejects([&]{parse_run_config(parse_json_text(replaced(run_text,counts,"\"layout_seeds\":8,\"power_seeds\":0")));},"'search.power_seeds' must be a whole number of at least one");
        rejects([&]{parse_run_config(parse_json_text(replaced(run_text,counts,"\"layout_seeds\":8,\"power_seeds\":2.5")));},"'search.power_seeds' must be a whole number of at least one");
        rejects([&]{parse_run_config(parse_json_text(replaced(run_text,counts,"\"layout_seeds\":8,\"power_seeds\":-3")));},"'search.power_seeds' must be a whole number of at least one");
        rejects([&]{parse_run_config(parse_json_text(replaced(run_text,counts,"\"layout_seeds\":8,\"power_seeds\":1e12")));},"'search.power_seeds' must be a whole number of at least one");
        rejects([&]{parse_run_config(parse_json_text(replaced(run_text,counts,"\"layout_seeds\":8,\"power_seeds\":\"4\"")));},"'search.power_seeds' is missing or not a number");
        rejects([&]{parse_run_config(parse_json_text(replaced(run_text,counts,"\"layout_seeds\":2,\"power_seeds\":4")));},"'search.promote' exceeds 'search.layout_seeds'");
        const auto single=parse_run_config(parse_json_text(replaced(replaced(run_text,counts,"\"layout_seeds\":1,\"power_seeds\":1"),"\"promote\":3","\"promote\":1"))).search;
        require(single.layout_seeds==1&&single.power_seeds==1,"one layout seed and one power seed, the reference alone, are accepted");
        const std::string warm_board="\"search\":{",warm_named="\"warm_start\":{\"carrier\":\""+run_file.string()+"\"},\"search\":{";
        rejects([&]{parse_run_config(parse_json_text(replaced(run_text,warm_board,"\"warm_start\":{\"devkit_mini\":\""+run_file.string()+"\"},\"search\":{")));},"which is not among 'boards'");
        rejects([&]{parse_run_config(parse_json_text(replaced(run_text,warm_board,"\"warm_start\":{\"carrier\":\"absent.json\"},\"search\":{")));},"which does not exist");
        rejects([&]{parse_run_config(parse_json_text(replaced(run_text,warm_board,warm_named)));},"'warm_start' needs 'squeeze'");
        rejects([&]{parse_run_config(parse_json_text(replaced(replaced(run_text,warm_board,warm_named),"\"squeeze\":false","\"squeeze\":true")));},"needs 'search.layout_seeds' 1");
        const auto warmed=parse_run_config(parse_json_text(replaced(replaced(replaced(replaced(run_text,warm_board,warm_named),"\"squeeze\":false","\"squeeze\":true"),counts,"\"layout_seeds\":1,\"power_seeds\":1"),"\"promote\":3","\"promote\":1")));
        require(warmed.warm_start.at("carrier")==run_file,"a board may start the layout stage from a saved placement with one layout seed");
        rejects([]{board_stackup();},"no stack-up is selected");
        apply_run_config(run_file,"devkit_mini");
        const auto catalogue=load_stackups(stackup_catalogue_file());
        for(const auto& entry:catalogue.entries)require(entry.copper.size()>=4&&entry.signal_layers()>=2,"catalogue entry is not a multilayer board");
        for(const auto& entry:catalogue.entries)for(std::size_t gap=0;gap+1<entry.copper.size();++gap)
            require(std::any_of(entry.dielectric.begin(),entry.dielectric.end(),[&](const DielectricLayer& sheet){return sheet.above==gap;}),"stack-up dielectrics do not separate its copper");
        bool unknown_stackup=false;try{catalogue.named("no such stack-up");}catch(const std::exception&){unknown_stackup=true;}
        require(unknown_stackup,"a stack-up name outside the catalogue was accepted");
        const auto fixtures = parse_json_file((std::filesystem::path(argv[2])/"projects.json").string());
        for (const auto& name : {"carrier","devkit_mini"}) {
            const auto paths = resolve_project_paths(argv[1],std::filesystem::path(name));
            auto circuits = load_project_circuits(paths);
            const auto spec_path = paths.project_root/"research/si_spec.json";
            const auto specs = needs_signal_specs(circuits) ? load_signal_specs(spec_path) : std::vector<PairSignalSpec>{};
            const auto result = generate_layout_constraints(circuits,specs,spec_path.string());
            require(result.csv == field(field(fixtures,name),"csv").string_value,std::string(name)+" CSV bytes differ");
            require(result.dru == field(field(fixtures,name),"dru").string_value,std::string(name)+" rule bytes differ");
            if (needs_signal_specs(circuits)) {
                bool failed = false;
                try { generate_layout_constraints(circuits,{},"missing targets"); }
                catch (const ProjectError& error) { failed = std::string(error.what()).find("no per-kind default") != std::string::npos; }
                require(failed,"missing researched target silently accepted");
            }
        }
        CircuitSheetIr c; c.name="x"; c.title="CSV quoting";
        c.nets.push_back({"BUS,\"A\"","port",{}});
        CircuitPortIr p; p.net=c.nets.front().name; p.kind="sd_bus"; p.has_level_v=true; p.level_v=1.8;
        p.has_bus=true; p.bus="sd\nline"; p.has_speed_hz=true; p.speed_hz=50000000;
        c.port_types.push_back(p);
        auto out=generate_layout_constraints({{"sheet",{},c}},{},"unused");
        require(out.port_count==1,"port count differs");
        require(out.csv.find("\"BUS,\"\"A\"\"\"")!=std::string::npos,"CSV quoting lost punctuation");
        require(out.csv.find("SD_1V8")!=std::string::npos,"SD voltage class differs");
        require(out.csv.find("2.5")!=std::string::npos,"SD explicit uncited policy changed");
        require(out.csv.find("speed=50000000Hz; level=1.8V")!=std::string::npos,"port metadata lost");
        c.port_types.front().has_level_v=false;
        bool rejected=false;try{generate_layout_constraints({{"sheet",{},c}},{},"");}catch(const ProjectError&){rejected=true;}
        require(rejected,"missing SD voltage accepted");
        PairSignalSpec pair;pair.match_tol_mil=20;pair.intra_pair_skew_mil=5;
        require(pair.match_tol_mm()==0.508&&pair.intra_pair_skew_mm()==0.127,"SI unit conversion differs");
        require(differential_geometry(90)->width_mm==0.1455,"90-ohm width differs");
        require(differential_geometry(100)->width_mm==0.1148,"100-ohm width differs");
        require(board_stackup().ground_layers().size()==2&&board_stackup().ground_referenced(true),"rear copper lost its ground plane");
        require(differential_geometry(100)->gap_mm==0.2032,"100-ohm gap differs");
        require(!differential_geometry(85),"uncited impedance fabricated geometry");
        const Stackup& stackup=board_stackup();
        require(stackup.ground_referenced(false),"top copper lost its ground reference");
        require(stackup.ground_referenced(true)==(stackup.reference_of(true).role==CopperRole::ground),"rear reference role misread");
        require(stackup.reference_of(false).name!=stackup.reference_of(true).name,"both faces share one reference layer");
        std::cout<<"layout constraints: "<<checks<<" checks passed\n";return 0;
    }catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}
}
