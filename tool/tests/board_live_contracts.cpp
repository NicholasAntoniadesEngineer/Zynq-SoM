#include "schgen/label_seats.hpp"
#include "schgen/board_pcb.hpp"
#include "schgen/run_config.hpp"
#include "schgen/pcb_verification.hpp"
#include "schgen/route_bridge.hpp"
#include "schgen/json.hpp"
#include "fresh_project_schematic.hpp"
#include "../src/audit/board_pipeline_internal.hpp"
#include <fstream>
#include <iostream>
#include <iterator>

namespace {
std::string read(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("cannot read " + path.string());
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}
}

int main(int argc, char** argv) {
    using namespace schgen;
    try {
        if (argc != 3) throw std::runtime_error("usage: board_live_contracts REPOSITORY SCRATCH");
        const auto root = std::filesystem::absolute(argv[1]);
        if (PcbVerificationResult{}.ok()) throw std::runtime_error("unexecuted aggregate cannot pass");
        for (const auto* project : {"carrier", "devkit_mini"}) {
            const auto paths = resolve_project_paths(root, std::filesystem::path(project));
            // Even a root hierarchy that passes its surviving-sheet checks
            // must not authorize PCB construction when a sheet was omitted.
            BoardSchematicResult partial;
            partial.per_sheet_failures.push_back("power_som: placement failed");
            if(partial.ok())throw std::runtime_error("omitted schematic sheet accepted");
            BoardPipelineOptions rejected_options;
            rejected_options.output_root=std::filesystem::path(argv[2])/project/"rejected-partial";
            board_pipeline_detail::Context partial_context(paths,rejected_options);
            partial_context.schematic=partial;partial_context.link=LinkResult{};
            board_pipeline_detail::pcb_stages(partial_context);
            const auto failed=std::find_if(partial_context.result.gates.begin(),partial_context.result.gates.end(),
                [](const auto& gate){return gate.name=="pcb";});
            if(failed==partial_context.result.gates.end()||failed->status!=BoardGateStatus::failed||
               failed->report.find("refusing incomplete or stale board inputs")==std::string::npos||
               partial_context.pcb_published||partial_context.pcb)
                throw std::runtime_error("partial schematic reached PCB construction");
            const auto schematic=test::fresh_project_schematic(paths,load_project_circuits(paths));
            const auto missing=schematic.parent_path()/"missing-explicit-input.kicad_sch";
            bool missing_rejected=false;
            try{(void)prepare_board_pcb(paths,{},{},missing);}
            catch(const std::exception& error){missing_rejected=std::string(error.what()).find(missing.filename().string())!=std::string::npos;}
            if(!missing_rejected)throw std::runtime_error("missing explicit schematic silently fell back or lost its diagnostic");
            const auto stage = prepare_board_pcb(paths,{},{},schematic);
            const route::RunSetup routed_setup=route::read_setup(parse_json_text(board_route_setup(stage)));
            std::set<std::pair<std::string,std::string>> told(routed_setup.pairs.begin(),routed_setup.pairs.end()),declared;
            for(const auto& sheet:stage.circuits)for(const auto& port:sheet.circuit.port_types)
                if(port.has_pair_with)declared.insert({std::min(port.net,port.pair_with),std::max(port.net,port.pair_with)});
            if(told.size()<2)
                throw std::runtime_error(std::string(project)+": the route setup must pair declared differential nets");
            for(const auto& pair:declared)
                if(!told.count(pair))
                    throw std::runtime_error(std::string(project)+": missing declared differential pair "+pair.first+"/"+pair.second);
            for(const auto& pair:told){
                if(declared.count(pair))continue;
                const auto c1=stage.placement.model.netclass_of.find(pair.first);
                const auto c2=stage.placement.model.netclass_of.find(pair.second);
                if(c1==stage.placement.model.netclass_of.end()||c2==stage.placement.model.netclass_of.end()||
                   c1->second!=c2->second||!routed_setup.class_layers.count(c1->second))
                    throw std::runtime_error(std::string(project)+": unexpected undeclared pair "+pair.first+"/"+pair.second);
            }
            if(told.count({"IO_L24_N_13","IO_L24_P_13"}))
                throw std::runtime_error(std::string(project)+": IO_L24_P_13 and IO_L24_N_13 are declared single and must not be routed as a pair");
            if(std::string(project)=="carrier"&&!told.count({"FMC_LA08_N","FMC_LA08_P"}))
                throw std::runtime_error("carrier: FMC_LA08 is declared a pair and must be routed as one");
            auto clash=stage.circuits;
            CircuitPortIr crossed;
            crossed.net=declared.begin()->first;crossed.kind="diff_pair";crossed.pair_with=std::next(declared.begin())->second;crossed.has_pair_with=true;
            clash.front().circuit.port_types.push_back(crossed);
            bool clash_refused=false;
            try{(void)declared_pairs(clash);}
            catch(const ProjectError& error){clash_refused=std::string(error.what()).find(crossed.net)!=std::string::npos;}
            if(!clash_refused)throw std::runtime_error("a net the circuits pair with two different nets was accepted");
            const auto bands=load_sheet_index(paths);
            const auto reject_connectivity=[&](const KicadNetlist& nets) {
                bool caught=false;
                try { validate_board_input_connectivity(stage.circuits,bands,nets); }
                catch(const ProjectError& e) { caught=std::string(e.what()).find("PCB input connectivity:")==0; }
                if(!caught)throw std::runtime_error("corrupted board connectivity accepted");
            };
            reject_connectivity({});
            auto corrupt=stage.inputs.netlist;
            const auto connected=std::find_if(corrupt.begin(),corrupt.end(),[](const auto& net){
                return !net.first.empty()&&net.first.rfind("unconnected-",0)!=0&&
                    std::any_of(net.second.begin(),net.second.end(),[](const auto& p){return p.ref.rfind("#",0)!=0;});
            });
            if(connected==corrupt.end())throw std::runtime_error("no live connected net for mutation");
            const auto net_index=static_cast<std::size_t>(connected-corrupt.begin());
            const auto pin=std::find_if(connected->second.begin(),connected->second.end(),[](const auto& p){return p.ref.rfind("#",0)!=0;});
            const auto removed=*pin;
            connected->second.erase(pin);reject_connectivity(corrupt);
            corrupt=stage.inputs.netlist;corrupt.push_back({"unexpected-duplicate-membership",{removed}});reject_connectivity(corrupt);
            corrupt=stage.inputs.netlist;corrupt.push_back(corrupt.at(net_index));reject_connectivity(corrupt);
            corrupt=stage.inputs.netlist;corrupt.at(net_index).second.push_back({"UNAUTHORED999","1"});reject_connectivity(corrupt);
            corrupt=stage.inputs.netlist;
            auto& split=corrupt.at(net_index).second;
            split.erase(std::remove_if(split.begin(),split.end(),[&](const auto& p){return p.ref==removed.ref&&p.pin==removed.pin;}),split.end());
            corrupt.push_back({"renamed-or-split-net",{removed}});reject_connectivity(corrupt);
            corrupt=stage.inputs.netlist;
            const auto other=std::find_if(corrupt.begin(),corrupt.end(),[&](const auto& n){return n.first!=corrupt.at(net_index).first&&n.first.rfind("unconnected-",0)!=0&&!n.second.empty();});
            if(other==corrupt.end())throw std::runtime_error("no second net for short mutation");
            corrupt.at(net_index).second.insert(corrupt.at(net_index).second.end(),other->second.begin(),other->second.end());
            corrupt.erase(other);reject_connectivity(corrupt);
            corrupt=stage.inputs.netlist;std::reverse(corrupt.begin(),corrupt.end());
            for(auto& net:corrupt)std::reverse(net.second.begin(),net.second.end());
            validate_board_input_connectivity(stage.circuits,bands,corrupt);
            std::set<std::string> public_names;
            for(const auto& s:stage.circuits)for(const auto& n:s.circuit.nets)
                if(n.net_class=="power"||n.net_class=="ground"||n.net_class=="port")public_names.insert(n.name);
            corrupt=stage.inputs.netlist;
            const auto internal=std::find_if(corrupt.begin(),corrupt.end(),[&](const auto& n){
                return !n.first.empty()&&n.first.rfind("unconnected-",0)!=0&&!public_names.count(normalize_netlist_name(n.first));});
            if(internal==corrupt.end())throw std::runtime_error("missing internal-net rename fixture");
            internal->first="renamed-private-net";
            validate_board_input_connectivity(stage.circuits,bands,corrupt);
            const auto repeated = prepare_board_pcb(paths,{},{},schematic);
            if(stage.placement.model.board_w!=repeated.placement.model.board_w ||
               stage.placement.model.board_h!=repeated.placement.model.board_h ||
               stage.emission.pcb!=repeated.emission.pcb)
                throw std::runtime_error(std::string(project)+": two fresh in-process builds differ");
            if(std::string(project)=="carrier"){
                auto strict=pcb_emit_policy(stage.inputs.floorplan.project);
                strict.thermal_credit_needs={{"LM61460",1000,10.0,{"F.Cu","B.Cu"}}};
                std::optional<labels::LabelSeating> seats;
                if(strict.labels)seats=labels::seat_labels(stage.placement.model,strict);
                const auto changed=render_pcb(stage.placement.model,strict,nullptr,seats?&*seats:nullptr);
                if(changed.pcb!=stage.emission.pcb)
                    throw std::runtime_error("thermal evidence reporting must not change emitted copper");
                bool warning=false;
                for(const auto& message:changed.diagnostics)
                    if(message.find("THERMAL VIA SHORTFALL")!=std::string::npos && message.find("/1000 GND vias")!=std::string::npos)warning=true;
                if(!warning)throw std::runtime_error("stricter thermal evidence must report its actual via shortfall");
            }
            const double reference_area=std::string(project)=="carrier"?182.*169.:105.*98.;
            if(stage.placement.model.board_w*stage.placement.model.board_h>reference_area)
                throw std::runtime_error(std::string(project)+": qualified reference area regressed: "+std::to_string(stage.placement.model.board_w)+" x "+std::to_string(stage.placement.model.board_h)+" mm");
            const auto output = std::filesystem::path(argv[2]) / project;
            std::filesystem::create_directories(output);
            std::filesystem::copy_file(paths.project_root / "Zynq_Carrier.kicad_pro",
                output / "Zynq_Carrier.kicad_pro", std::filesystem::copy_options::overwrite_existing);
            const auto run_search = load_run_config(root / run_config_file).search;
            const std::size_t power_seeds = run_search.power_seeds;
            PourMemo pours(power_seeds, run_search.threads);
            publish_board_pcb(stage, output, pours);
            std::string diagnostics="PCB emission diagnostics (not a qualification verdict)\n";
            for(const auto& message:stage.emission.diagnostics)diagnostics+=message+'\n';
            if(read(output/"reports/pcb_emission.txt")!=diagnostics)
                throw std::runtime_error("PCB publication lost emission diagnostics");
            const auto existing=read_pcb_project(paths.project_root/"Zynq_Carrier.kicad_pro");
            const auto policy=pcb_emit_policy(stage.inputs.floorplan.project);
            const std::string project_text=render_pcb_project(stage.placement.model,"Zynq_Carrier.kicad_pro",&existing,policy);
            const PouredBoard poured=pour_power_layers(stage,project_text,policy,power_seeds,run_search.threads);
            if(poured.report.find("POWER SEEDS")==std::string::npos||!poured.plane.planned||poured.plane.asked!=power_seeds||poured.report.find("POWER LAYER")==std::string::npos||poured.report.find("RAIL PIN CURRENTS")==std::string::npos||poured.report.find("the return of every part")==std::string::npos||poured.board_text.size()<=stage.emission.pcb.size()||read(output/"reports/power_layer.txt")!=poured.report)
                throw std::runtime_error("a board with a power layer must be published with its rail pours and their report");
            if(read(output/"Zynq_Carrier.kicad_pcb")!=poured.board_text||
               read(output/"Zynq_Carrier.kicad_pro")!=project_text||
               read(output/"docs/FLOORPLAN.md")!=stage.placement.floorplan.documents.markdown||
               read(output/"docs/FLOORPLAN.svg")!=stage.placement.floorplan.documents.svg)
                throw std::runtime_error("publication differs from current generated artifacts");
            if(read(output / "manufacturing/Zynq_Carrier_pcb.kicad_dru")!=render_pcb_design_rules(stage.placement.model,policy))
                throw std::runtime_error("published design rules differ from generated rules");
            PcbEmittedBoard emitted{(output / "Zynq_Carrier.kicad_pcb").string(),
                sexpr_loads(read(output / "Zynq_Carrier.kicad_pcb")), true};
            const auto checks = verify_pcb_geometry(stage, emitted, 0);
            if (!(checks.complete&&checks.ratsnest.ok&&checks.mechanical.ok&&checks.connector_models.ok&&checks.connector_spacing.ok&&
                  checks.refdes.ok&&checks.return_stitch.ok&&checks.escape_lanes.ok))
                throw std::runtime_error(std::string(project) + ": independent PCB aggregate failed on a gate the first stage owns");
            if (!checks.ok())
                std::cout << project << ": first-stage board awaits the layout stage for"
                          << (checks.plug_paths.ok ? "" : " plug paths") << (checks.placement.ok() ? "" : " placement contracts")
                          << (checks.integrity.ok ? "" : " placement integrity") << (checks.fanout.ok ? "" : " fan-out room") << "\n";
            const auto repeated_checks=verify_pcb_geometry(repeated,emitted,0);
            const auto report = [&](const std::string& text, const std::string& again) {
                if(text!=again)throw std::runtime_error("current independent reports are not reproducible");
            };
            report(checks.ratsnest.summary(),repeated_checks.ratsnest.summary());
            report(checks.placement.placement_contract.summary(),repeated_checks.placement.placement_contract.summary());
            report(checks.placement.placement_flow.summary(),repeated_checks.placement.placement_flow.summary());
            report(checks.placement.coverage_report.text,repeated_checks.placement.coverage_report.text);
            report(checks.placement.composition.text(),repeated_checks.placement.composition.text());
            report(checks.return_stitch.summary(),repeated_checks.return_stitch.summary());
            report(checks.escape_lanes.summary(),repeated_checks.escape_lanes.summary());
            report(checks.fanout.summary(),repeated_checks.fanout.summary());
            auto invalid=stage;
            invalid.placement.model.insts.at(0).x=-1000.;
            if(verify_pcb_geometry(invalid,emitted,0).ok())throw std::runtime_error("off-board mutation passed independent geometry aggregate");
            if (checks.return_path.ok || checks.return_path.n_fail() != 29)
                throw std::runtime_error("fixed SoM return-path debt must remain visible");
            emitted.exists = false;
            bool rejected = false;
            try { verify_pcb_geometry(stage, emitted, 0); }
            catch (const ProjectError&) { rejected = true; }
            if (!rejected) throw std::runtime_error("missing emitted board must fail");
            std::cout << project << ": fresh extraction, reproducible placement/publication, area non-regression and independent geometry PASS\n";
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
