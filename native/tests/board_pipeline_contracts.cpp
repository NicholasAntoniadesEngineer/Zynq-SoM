#include "board_pipeline_internal.hpp"
#include "legacy_power_policy.hpp"
#include "sheet_roles_fixture.hpp"
#include "execution_timing_contracts.hpp"
#include "precision_receipt_contracts.hpp"
#include "schgen/selftest_full.hpp"
#include "schgen/subsystem_build.hpp"
#include "schgen/process.hpp"
#include <iostream>
#include <png.h>
#include <unistd.h>

namespace {
using namespace schgen;
using namespace schgen::board_pipeline_detail;
std::size_t checks=0;
void require(bool ok,const std::string& message){++checks;if(!ok)throw std::runtime_error(message);}
template<class F>void rejects(F f,const std::string& message){bool caught=false;try{f();}catch(const std::exception&){caught=true;}require(caught,message);}
const JsonNode& field(const JsonNode& n,const std::string& name){const auto* p=object_field(n,name);if(!p)throw std::runtime_error("missing fixture field "+name);return *p;}
void cc(const JsonNode& expected){
    CircuitSheetIr circuit;circuit.name="fixture";circuit.nets={{"A","signal",{{"P1","1"},{"P2","1"}}},{"B","signal",{{"P3","1"}}}};
    SymbolDef symbol;symbol.pins.push_back({"1","P","passive",0,0,0,2.54,false});
    const auto resolver=[&](const std::string&)->const SymbolDef&{return symbol;};
    for(const auto& name:{"good","open","short","labels","missing"}){
        SchematicRoutePlacement p;
        for(int i=0;i<3;++i){if(std::string(name)=="missing"&&i==1)continue;SchematicPlacedPart part;part.ref="P"+std::to_string(i+1);part.lib_id="test:P";part.x=i*10;p.parts.push_back(part);}
        SchematicRoutedSheet routed;
        if(std::string(name)=="good")routed.segs.push_back({0,0,10,0,"deliberately wrong net"});
        if(std::string(name)=="short")routed.segs.push_back({0,0,20,0,"declared net must NOT seed union"});
        if(std::string(name)=="labels"){p.hlabels.push_back({"A",0,0});p.llabels.push_back({"A",10,0});}
        const auto result=check_board_sheet_cc(circuit,p,routed,resolver);const auto& e=field(expected,name);
        require(result.ok()==field(e,"ok").bool_value,std::string(name)+" independent CC verdict");
        require(result.n_components==field(e,"n_components").number_value,"independent geometry components");
        require(result.n_declared==field(e,"n_declared").number_value,"independent declared census");
        for(const auto& pair:std::vector<std::pair<std::string,std::vector<std::string>>>{{"shorts",result.shorts},{"opens",result.opens}}){
            const auto& values=field(e,pair.first).array_value;require(values.size()==pair.second.size(),"independent finding count");
            for(std::size_t k=0;k<values.size();++k)require(values[k].string_value==pair.second[k],"independent exact CC finding");}
    }
    SchematicRoutePlacement p;SchematicPlacedPart a;a.ref="P1";a.lib_id="test:P";p.parts.push_back(a);
    rejects([&]{check_board_sheet_cc(circuit,p,{},[](const std::string&)->const SymbolDef&{throw SymbolError("unavailable");});},"missing symbol cannot pass CC");
}
void ledger(){
    NativeLedgerDeclaration a;a.name="caller_override";a.kind="ASSUME";a.step="floorplan.sizing";a.source="policy";a.covers={"actual.cpp::caller_override"};a.basis="Explicit caller input";a.resolve=[] {return number(0.7);};
    NativeLedgerDeclaration d;d.name="area";d.kind="CALC";d.step="sizing.pass";d.inputs={"w","h"};d.expression="w*h";d.basis="Actual producer observation";d.repeated=true;
    const std::vector<NativeLedgerDeclaration> declarations{a,d};
    FloorplanAccounting result;result.decisions={
        {"floorplan.sizing","STEP","floorplan.sizing",text(""),{},0,""},
        {"floorplan.sizing","ASSUME","caller_override",number(.7),{},1,""},
        {"floorplan.sizing","STEP","sizing.pass",text("trial"),{},1,""},
        {"sizing.pass","CALC","area",number(999),{{"w",number(3)},{"h",number(4)}},2,""}};
    NativeLedger l;for(const auto& x:declarations)l.declare(x);import_board_floorplan_ledger(l,result,declarations);
    require(l.audit_state().recorded==std::set<std::string>{"caller_override","area"},"actual decisions recorded");
    require(l.render().find("999")!=std::string::npos,"ledger imports actual result; never recomputes formula to 12");
    require(l.audit_state().problems.empty(),"steps close without missing nesting");
    auto wrong=result;wrong.decisions[1].value=number(.5);NativeLedger fresh;for(const auto& x:declarations)fresh.declare(x);
    rejects([&]{import_board_floorplan_ledger(fresh,wrong,declarations);},"overridden assumption mismatch rejected");require(fresh.entries().empty(),"invalid stream preflight atomic");
    wrong=result;wrong.decisions.back().inputs[0].first="foreign";
    rejects([&]{import_board_floorplan_ledger(fresh,wrong,declarations);},"input drift rejects before import");
    rejects([&]{import_board_floorplan_ledger(fresh,result,{});},"unknown decision never auto-declared");
    rejects([&]{import_board_floorplan_ledger(fresh,{},declarations);},"missing decisions never pass");
    wrong=result;wrong.decisions.back().depth=4;rejects([&]{import_board_floorplan_ledger(fresh,wrong,declarations);},"invalid nesting rejects");
    wrong=result;wrong.decisions.erase(wrong.decisions.begin()+1);rejects([&]{import_board_floorplan_ledger(fresh,wrong,declarations);},"missing measured assumption cannot be blessed by step entry");
    wrong=result;wrong.decisions.insert(wrong.decisions.begin()+1,wrong.decisions[1]);rejects([&]{import_board_floorplan_ledger(fresh,wrong,declarations);},"duplicate assumption rejects");
    NativeQuantizations q;NativeFallbacks f;register_native_quantizations(q);register_native_fallbacks(f);NativeAccountingInbox inbox(q,f);
    PcbPlacementResult p;p.zone_accounting_ownership=PcbZoneAccountingOwnership::IncludedInFloorplan;p.floorplan.plan.accounting.quantization_engagements={{"quant_credit",7}};p.zone_accounting.quantization_engagements={{"quant_credit",3}};p.placement_accounting.quantization_engagements={{"quant_credit",2}};
    require(inbox.merge_once("pcb/placement",pcb_placement_accounting(p)),"actual aggregate imported");require(!inbox.merge_once("pcb/placement",pcb_placement_accounting(p)),"same import idempotent");require(q.engagements().at("quant_credit")==AuditInteger(9),"no parent-child double count");
}
void policy(const JsonNode& reference){
    BoardPipelineResult empty;require(!empty.ok()&&!empty.complete(),"empty pipeline cannot pass");
    for(const auto& name:field(reference,"advisory").array_value)require(!board_pipeline_gate_mandatory(name.string_value),"independently captured advisory policy");
    for(const auto* name:{"cc","sheet_gates","pcb_drc","assembly","fanout","return_stitch","escape_lanes","quantize_census","fallbacks","stage_movement","ledger","manifest","si"})require(board_pipeline_gate_mandatory(name),"mandatory policy "+std::string(name));
    empty.quantization["large"]=AuditInteger::decimal("18446744073709551615");
    const auto rendered=board_pipeline_verdict_json(empty);require(rendered.find("18446744073709551615")!=std::string::npos,"machine report retains exact uint64 decimal");require(rendered.find("\"board_ok\": false")!=std::string::npos,"machine report derives final verdict");
    require(!object_field(parse_json_text(board_pipeline_experiment_json(empty)),"board_w"),"missing measurements never synthesized");
    empty.measurements=BoardPipelineResult::Measurements{160,140,123.125,42,9};
    empty.gates.push_back({"ratsnest",true,BoardGateStatus::failed,"do not parse this report"});
    const auto measurement=parse_json_text(board_pipeline_experiment_json(empty));
    require(field(measurement,"board_w").number_value==160&&field(measurement,"board_h").number_value==140,"typed board dimensions retained");
    const auto& ratsnest=field(measurement,"ratsnest");
    require(!field(field(measurement,"ratsnest_gate"),"ok").bool_value&&field(ratsnest,"cross_mm").number_value==123.125,"measured failed gate never waived");
    require(!object_field(ratsnest,"ok"),"measurement document does not invent a gate");
    require(field(ratsnest,"n_top").number_value==42&&field(ratsnest,"n_bottom").number_value==9,"typed placement counts retained");
}
void coverage(){
    CircuitSheetIr sheet;sheet.name="coverage";
    for(const auto* ref:{"U1","C1","R1"}){CircuitPartIr part;part.ref=ref;part.value="test";sheet.parts.push_back(part);}
    const auto contract=parse_json_text(R"({"structures":[{"ic":"U1","caps":["C1"]}],"free":[{"ref":"R1","why":"reviewed mechanical strap"}]})");
    const auto covered=check_board_contract_coverage({sheet},{{sheet.name,contract}},{});
    require(covered.ok()&&covered.parts==3&&covered.structured==2&&covered.free==1,
            "coverage counts structured and explicit free parts once");
    const auto missing=check_board_contract_coverage({sheet},{},{},true);
    require(!missing.ok()&&missing.ungated==3&&missing.report.find("(HARD)")!=std::string::npos,
            "unplaced wired parts remain visible when contracts are missing");
    const auto partial=parse_json_text(R"({"roles":{"U1":"controller"},"free":[{"ref":"U1","why":"redundant"},{"ref":"R1","why":"strap"}]})");
    const auto uncovered=check_board_contract_coverage({sheet},{{sheet.name,partial}},{{sheet.name,{{"C1","C42"}}}});
    require(!uncovered.ok()&&uncovered.structured==1&&uncovered.free==1&&uncovered.ungated==1,
            "redundant free entry cannot cover another part");
    require(uncovered.report.find("C42")!=std::string::npos&&uncovered.report.find("redundant")!=std::string::npos,
            "coverage preserves board references and redundant-entry diagnostics");
    rejects([&]{check_board_contract_coverage({sheet,sheet},{},{});},"duplicate sheets cannot hide coverage");
    for(const auto* why:{"null","42","true","[]","{}","\"   \""}) {
        const auto invalid=parse_json_text(std::string(R"({"roles":{"U1":"owner","C1":"cap"},"free":[{"ref":"R1","why":)")+why+"}]}");
        const auto checked=check_board_contract_coverage({sheet},{{sheet.name,invalid}},{});
        require(!checked.ok()&&checked.free==0&&checked.ungated==1&&checked.invalid_entries==1,
                "invalid exemption reason hid an uncovered part");
    }
    for(const auto* entries:{R"([{"ref":"missing","why":"not a real part"}])",
                            R"([{"ref":"U1","why":"already structured"}])",R"([{}])"}) {
        const auto invalid=parse_json_text(std::string(R"({"roles":{"U1":"owner","C1":"cap","R1":"resistor"},"free":)")+entries+"}");
        const auto checked=check_board_contract_coverage({sheet},{{sheet.name,invalid}},{});
        require(!checked.ok()&&checked.ungated==0&&checked.invalid_entries==1,
                "complete structural coverage masked invalid exemption entries");
    }
    const auto duplicate=parse_json_text(R"({"roles":{"U1":"owner","C1":"cap"},"free":[{"ref":"R1","why":"one"},{"ref":"R1","why":"two"}]})");
    const auto duplicate_result=check_board_contract_coverage({sheet},{{sheet.name,duplicate}},{});
    require(!duplicate_result.ok()&&duplicate_result.free==1&&duplicate_result.invalid_entries==1,
            "duplicate exemptions silently replaced their rationale");
}
struct Temp{fs::path path;Temp(){auto s=(fs::temp_directory_path()/"schgen_pipeline_contract_XXXXXX").string();if(!::mkdtemp(s.data()))throw std::runtime_error("temp");path=s;}~Temp(){std::error_code e;fs::remove_all(path,e);}};
void golden(const fs::path& root){
    {
        Temp empty;publish_text(empty.path/"golden.json","{}\n");
        const auto result=check_board_golden(empty.path);
        require(!result.match&&!result.blessed&&!result.drift.empty(),"empty images and empty baseline cannot pass");
        require(result.summary().find("UNAVAILABLE")!=std::string::npos,"empty comparison explains missing evidence rather than suggesting blessing");
        rejects([&]{check_board_golden(empty.path,true);},"empty images cannot be blessed");
        require(read(empty.path/"golden.json")=="{}\n","empty blessing preserves baseline");
        ProjectPaths paths;paths.repository_root=root;paths.project_root=empty.path/"source";
        BoardPipelineOptions options;options.output_root=empty.path/"output";options.no_render=true;options.bless=true;
        Context c(paths,options);
        publish_text(c.renders/"stale.png","not a current render");
        publish_text(c.renders/"golden.json","existing baseline");
        golden_stage(c);
        require(c.result.gates.size()==1&&c.result.gates.front().name=="golden"&&
                c.result.gates.front().status==BoardGateStatus::skipped,"no-render reports explicit skip even with stale files and bless");
        require(read(c.renders/"golden.json")=="existing baseline"&&read(c.renders/"stale.png")=="not a current render",
                "no-render never blesses or alters old imagery");
        require(read(c.reports/"golden.txt").find("SKIP:")==0,"golden report discloses missing current evidence");
    }
    Temp tmp;const auto reference=parse_json_file((root/"native/tests/data/board_pipeline/golden_reference.json").string());
    for(const auto& sample:field(reference,"cases").array_value){
        const auto w=static_cast<unsigned>(field(sample,"w").number_value),h=static_cast<unsigned>(field(sample,"h").number_value);
        std::vector<unsigned char> pixels(static_cast<std::size_t>(w)*h*4);
        for(unsigned y=0;y<h;++y)for(unsigned x=0;x<w;++x){const auto i=(static_cast<std::size_t>(y)*w+x)*4;pixels[i]=(x*31+y*17)%256;pixels[i+1]=(x*7+y*47)%256;pixels[i+2]=(x*x+y*13)%256;pixels[i+3]=(x+y)%256;}
        png_image image{};image.version=PNG_IMAGE_VERSION;image.width=w;image.height=h;image.format=PNG_FORMAT_RGBA;
        const auto path=tmp.path/"sheet.png";
        require(png_image_write_to_file(&image,path.c_str(),0,pixels.data(),0,nullptr)!=0,"test PNG written");png_image_free(&image);
        require(board_png_average_hash(path)==field(sample,"hash").string_value,"independent Pillow hash "+std::to_string(w)+"x"+std::to_string(h));
    }
    // Invalid excluded PNGs prove that duplicate/ratsnest names are not decoded.
    for(const auto* name:{"sheet 2.png","sheet ٢.png","ratsnest_top.png","ignored.PNG"})publish_text(tmp.path/name,"not PNG");
    auto result=check_board_golden(tmp.path);require(!result.match&&!result.have_baseline&&!result.blessed,"missing golden is explicit drift");
    require(result.current.size()==1&&!fs::exists(tmp.path/"golden.json"),"no implicit golden blessing");
    result=check_board_golden(tmp.path,true);require(result.match&&result.blessed&&result.current.size()==1,"explicit bless writes only real sheets");
    const auto pinned=read(tmp.path/"golden.json");require(check_board_golden(tmp.path).match,"native golden comparison matches");
    const auto external=tmp.path/"committed-golden.json";
    fs::rename(tmp.path/"golden.json",external);
    require(check_board_golden(tmp.path,false,external).match,"isolated render checks committed baseline");
    require(!fs::exists(tmp.path/"golden.json")&&read(external)==pinned,"comparison never republishes or alters baseline");
    require(check_board_golden(tmp.path,true,external).blessed,"explicit isolated blessing writes output baseline");
    require(read(external)==pinned&&read(tmp.path/"golden.json")==pinned,"isolated blessing never changes committed baseline");
    auto hash=result.current.at("sheet");for(std::size_t i=0;i<12;++i)hash[i]=hash[i]=='0'?'1':'0';
    publish_text(tmp.path/"golden.json","{\"sheet\":\""+hash+"\"}\n");require(check_board_golden(tmp.path).match,"exactly twelve bits tolerated");
    hash[12]=hash[12]=='0'?'1':'0';const auto drift="{\"sheet\":\""+hash+"\"}\n";
    publish_text(tmp.path/"golden.json",drift);require(!check_board_golden(tmp.path).match,"thirteen bits reports drift");require(read(tmp.path/"golden.json")==drift,"drift never waived by replacing baseline");
    publish_text(tmp.path/"golden.json",pinned);fs::rename(tmp.path/"sheet.png",tmp.path/"new.png");
    result=check_board_golden(tmp.path);require(!result.match&&result.drift.size()==2,"new/missing sheets both reported");
    publish_text(tmp.path/"golden.json","{\"bad\":\"1\"}");rejects([&]{check_board_golden(tmp.path);},"invalid baseline rejected");
    require(check_board_golden(tmp.path,true).blessed,"explicit bless may replace invalid baseline");
    publish_text(tmp.path/"broken.png","not PNG");rejects([&]{check_board_golden(tmp.path,true);},"corrupt current render cannot be blessed");
}
void isolated_ratchet(){
    Temp tmp;const auto source=tmp.path/"committed.json",output=tmp.path/"isolated.json";
    const AuditCounts committed{{"fallback",AuditInteger(3)}};
    publish_text(source,fallback_baseline_text(committed));
    const auto original=read(source);
    auto result=check_fallback_ratchet({{"fallback",AuditInteger(4)}},source,output);
    require(!result.ok&&!result.pinned&&!fs::exists(output),"isolated build cannot pin over committed failure");
    require(read(source)==original,"failed isolated check modified authoritative ceiling");
    result=check_fallback_ratchet({{"fallback",AuditInteger(2)}},source,output);
    require(result.ok&&!result.pinned,"isolated ratchet lowered existing ceiling");
    require(load_fallback_baseline(output)->at("fallback")==AuditInteger(2),"isolated result retains lower ceiling");
    require(read(source)==original,"successful isolated check modified source ceiling");
    const auto published=read(output);
    result=check_fallback_ratchet({{"fallback",AuditInteger(4)}},source,output);
    require(!result.ok&&read(output)==published,"failed isolated rerun rewrote previous evidence");
}
void board_search_accounting(){
    Temp tmp;const auto source=tmp.path/"committed.json",output=tmp.path/"isolated.json";
    publish_text(source,fallback_baseline_text({{"interior_reseat_retry",18},{"thermal_via_lattice",0}}));
    const auto original=read(source);
    AuditCounts census{{"interior_reseat_retry",200},{"legalize_joint_state",1000000},
                       {"legalize_joint_budget",7},{"thermal_via_lattice",0}};
    auto result=check_board_fallbacks(census,source,output);
    require(result.ok&&result.n_names==1&&result.search_effort.size()==3,
            "search growth does not reject a board or contaminate mandatory counts");
    require(result.search_effort.at("legalize_joint_state")==AuditInteger(1000000)&&
            result.summary().find("legalize_joint_budget: 7")!=std::string::npos,
            "actual work and exhausted searches remain visible without ceilings");
    require(read(source)==original,"search classification never rewrites committed baseline");
    require(!load_fallback_baseline(output)->count("interior_reseat_retry"),
            "output baseline does not publish obsolete search ceilings");
    const std::vector<std::string> pair_pose_events{
        "interior_reseat_pair_pose_search","interior_reseat_pair_pose_trial",
        "interior_reseat_pair_pose_budget","interior_reseat_pair_pose_cap",
        "interior_reseat_pair_pose_recovered"};
    for(const auto& name:pair_pose_events)census[name]=210;
    result=check_board_fallbacks(census,source,output);
    require(result.ok&&result.n_names==1&&result.search_effort.size()==8,
            "bounded paired-pose exploration remains observational, including exhausted searches");
    for(const auto& name:pair_pose_events){
        require(result.search_effort.at(name)==AuditInteger(210)&&
                result.summary().find(name+": 210")!=std::string::npos,
                "every paired-pose event remains reported without loss");
        require(!load_fallback_baseline(output)->count(name),"search events never become acceptance ceilings");
    }
    census["thermal_via_lattice"]=1;
    require(!check_board_fallbacks(census,source,output).ok,
            "paired-pose exploration cannot mask a genuine degraded-path regression");
    for(const auto& name:pair_pose_events)census.erase(name);
    require(read(source)==original,"paired-pose classification preserves committed ceilings");
    census["thermal_via_lattice"]=1;
    result=check_board_fallbacks(census,source,output);
    require(!result.ok&&result.search_effort.size()==3,"search observations cannot mask non-search regression");
    census["thermal_via_lattice"]=0;census["legalize_unreviewed_path"]=1;
    require(!check_board_fallbacks(census,source,output).ok,"new legalize names fail closed, not prefix-exempted");
    census.erase("legalize_unreviewed_path");census["assembly_generation_failed"]=1;
    require(!check_board_fallbacks(census,source,output).ok,"assembly failure remains mandatory");
    census.erase("assembly_generation_failed");census["corridor_stray_unmovable"]=1;
    require(!check_board_fallbacks(census,source,output).ok,"unresolved corridor obstruction remains mandatory");
    census.erase("corridor_stray_unmovable");census["legalize_joint_state"]=-1;
    rejects([&]{check_board_fallbacks(census,source,output);},"negative search accounting rejected");
    const auto first=tmp.path/"first.json";
    result=check_board_fallbacks({{"thermal_via_lattice",0},{"interior_reseat_retry",9}},tmp.path/"missing",first);
    require(result.ok&&result.unstored&&!result.pinned&&result.summary().find("no stored baseline")!=std::string::npos,
            "a first build without a stored baseline is reported and holds every non-search path to zero");
    require(load_fallback_baseline(first)&&load_fallback_baseline(first)->empty(),"no census is pinned as a ceiling on a first build");
    require(!check_board_fallbacks({{"thermal_via_lattice",1}},tmp.path/"missing",first).ok,
            "a missing baseline cannot accept a firing non-search path");
    publish_text(tmp.path/"corrupt.json","{\"counts\": 3}");
    rejects([&]{check_board_fallbacks({},tmp.path/"corrupt.json",output);},"an invalid stored baseline fails loudly");
}
void final_manifest(const fs::path& root){
    Temp tmp;ProjectPaths p;p.repository_root=root;p.project_root=tmp.path/"source";
    BoardPipelineOptions o;o.output_root=tmp.path/"out";
    Context c(p,o);c.manifest_input=ManufacturingManifestInput{};c.manifest_input->file_stem="Fixture_Board";c.power_policy=legacy_power_policy(root);
    c.gate("manifest",true,"prepared");
    publish_text(c.reports/"gates.txt","old run");
    run_manufacturing_manifest(*c.manifest_input,c.out,c.out/"manifest.json",c.require_power_policy());
    c.report("late_audit.txt","new evidence");c.result.timing_seconds={{"fixture",1.25}};
    publish_final_reports(c);
    const auto check=[&]{
        const auto doc=parse_json_file((c.out/"manifest.json").string());bool gates=false,late=false;
        for(const auto& a:field(doc,"artifacts").array_value){
            const auto name=field(a,"path").string_value;
            require(field(a,"sha256").string_value==pcb_sha256(read(c.out/name)),"final manifest hashes current artifact "+name);
            gates|=name=="reports/gates.txt";late|=name=="reports/late_audit.txt";
        }
        require(gates&&late,"final manifest includes summary and late audit");
    };
    check();const auto first=read(c.out/"manifest.json");
    publish_final_reports(c);require(read(c.out/"manifest.json")==first,"unchanged final publication is deterministic");
    c.result.timing_seconds={{"fixture",2.5}};publish_final_reports(c);check();
    require(read(c.out/"manifest.json")!=first,"changed final summary rehashed");
    o.output_root=tmp.path/"failed";Context failed(p,o);
    failed.manifest_input=ManufacturingManifestInput{};failed.manifest_input->file_stem="Fixture_Board";failed.power_policy=c.power_policy;failed.gate("manifest",true,"prepared");
    fs::create_directory(failed.out/"manifest.json");
    publish_final_reports(failed);
    const auto& last=failed.result.gates.back();
    require(last.name=="manifest.completion"&&last.mandatory&&last.status==BoardGateStatus::failed,
            "final manifest publication failure is mandatory");
    require(read(failed.reports/"gates.txt").find("manifest.completion: FAIL")!=std::string::npos,
            "final report discloses manifest publication failure");
    require(!field(parse_json_file((failed.reports/"board_verdicts.json").string()),"board_ok").bool_value,
            "manifest publication failure cannot publish a passing verdict");
}
void failed_inputs(const fs::path& root){
    Temp tmp;ProjectPaths p;p.repository_root=root;p.project_root=tmp.path/"source";p.subsystems_dir=p.project_root/"subsystems";p.sheet_index_file=p.project_root/"sheet_index.json";
    SymbolLibrary library(root);auto broken=selftest_rc_fixture();broken.nets.clear();
    const auto single=build_subsystem_sheet(broken,library,tmp.path/"invalid-sheet");
    require(!single.ok()&&!single.electrical_ok&&!fs::exists(tmp.path/"invalid-sheet"),
            "electrically incomplete single-sheet build must fail before publication");
    broken.name="../outside";
    rejects([&]{build_subsystem_sheet(broken,library,tmp.path/"invalid-sheet");},"unsafe single-sheet path rejected");
    BoardPipelineOptions o;o.output_root=tmp.path/"out";o.no_render=true;
    o.authoring_purity_configuration=tmp.path/"missing-toolchain.json";
    const auto r=run_board_pipeline(p,o);require(!r.ok(),"missing project cannot claim board success");require(r.gates.size()>=40,"all mandatory downstream stages explicitly fail");
    o.timing=true;
    const auto timed=run_board_pipeline(p,o);
    require(board_pipeline_verdict_json(timed)==board_pipeline_verdict_json(r),"timing never changes gates, counters or failure semantics");
    require(r.timing_seconds.empty()&&!timed.timing_seconds.empty(),"timing flag controls observations only");
    std::set<std::string> labels;
    for(const auto& [name,seconds]:timed.timing_seconds){require(seconds>=0&&labels.insert(name).second,"exclusive rows aggregate once without negative residuals");}
    require(labels.count("authoring_audit")&&labels.count("inputs")&&!labels.count("source_audit"),"failed authoring audit measured separately; unexecuted source audit never invented");
    const auto report=parse_json_file((o.output_root/"reports/board_verdicts.json").string());require(!field(report,"board_ok").bool_value,"published verdict includes final failure");
    for(const auto& g:r.gates)require(g.status==BoardGateStatus::failed,"missing prerequisite never implicit skip");
    Context child_failure(p,o);
    child_failure.attempt("inputs",[&]{child_failure.gate("authoring_purity",false,"rejected before construction");throw ProjectError("source precondition failed");});
    require(child_failure.result.gates.size()==2&&child_failure.result.gates.back().name=="inputs"&&child_failure.result.gates.back().status==BoardGateStatus::failed,
            "child verdict is not a completed parent stage");
    Context late_failure(p,o);
    late_failure.attempt("inputs",[&]{late_failure.gate("inputs",true,"constructed");throw ProjectError("publication failed");});
    require(late_failure.result.gates.size()==2&&late_failure.result.gates.front().status==BoardGateStatus::passed&&late_failure.result.gates.back().name=="inputs.completion"&&late_failure.result.gates.back().status==BoardGateStatus::failed,
            "late publication failure retains prior result and a fatal completion verdict");
    // Test aggregation policy explicitly, not a simulated production build.
    auto policy_result=r;policy_result.sheets=1;for(auto& g:policy_result.gates)g.status=BoardGateStatus::passed;
    require(policy_result.ok(),"all required passed policy rows aggregate");
    for(std::size_t i=0;i<policy_result.gates.size();++i){auto mutation=policy_result;mutation.gates[i].status=BoardGateStatus::failed;mutation.gates[i].mandatory=false;
        require(!mutation.ok(),"mandatory status cannot be downgraded by caller bool: "+mutation.gates[i].name);
        mutation=policy_result;mutation.gates.erase(mutation.gates.begin()+static_cast<std::ptrdiff_t>(i));require(!mutation.ok(),"missing mandatory stage fails");}
    auto advisory=policy_result;advisory.gates.push_back({"return_path",false,BoardGateStatus::failed,"fixed SoM interface"});require(advisory.ok(),"legacy v1 return-path remains advisory");
    advisory.gates.push_back({"golden",false,BoardGateStatus::unavailable,"native capability missing"});require(advisory.ok()&&!advisory.complete(),"missing advisory remains explicit, not a fake PASS");
    advisory.gates.push_back(advisory.gates.front());require(!advisory.ok(),"duplicate result cannot mask gate");
    for(const auto& file:board_pipeline_audit_sources())require(fs::is_regular_file(root/file.path),"required native audit file exists: "+file.path);
}
void live_schematic(const fs::path& root){
    Temp tmp;auto paths=resolve_project_paths(root,fs::path("devkit_mini"));paths.project_root=tmp.path/"synthetic";paths.subsystems_dir=paths.project_root/"subsystems";
    BoardPipelineOptions o;o.output_root=tmp.path/"out";o.no_render=true;o.spice.allow_ngspice=false;
    // Real KiCad, never a success script. The contract is explicit opt-in below.
    o.netlist_workers=1;
    Context c(paths,o);auto circuit=selftest_rc_fixture();auto second=circuit;second.name="parallel_rc";
    c.circuits={{circuit.name,tmp.path/"circuit.json",circuit},{second.name,tmp.path/"second.json",second}};
    c.sheets={circuit,second};c.index={{circuit.name,1},{second.name,2}};c.roles=explicit_sheet_roles(c.sheets);
    schematic_stage(c);
    for(const auto* name:{"sheet_gates","cc","board_schematic"}){const auto p=std::find_if(c.result.gates.begin(),c.result.gates.end(),[&](const auto& g){return g.name==name;});require(p!=c.result.gates.end()&&p->status==BoardGateStatus::passed,"live native stage "+std::string(name)+(p==c.result.gates.end()?" missing":": "+p->report));}
    require(fs::is_regular_file(o.output_root/"Zynq_Carrier.kicad_sch"),"actual hierarchy emitted in temporary tree");
    require(fs::is_regular_file(o.output_root/"reports/board.erc.rpt"),"actual root ERC report");
    SubsystemBuildOptions single_options;single_options.no_render=true;
    const auto single=build_subsystem_sheet(circuit,c.library,tmp.path/"single",single_options);
    require(single.ok()&&!single.rendered,"native single-sheet build executes all five mandatory checks");
    require(fs::is_regular_file(single.schematic)&&fs::is_regular_file(tmp.path/"single"/(circuit.name+".gates.txt")),
            "single-sheet build publishes independently checked artifacts");
    auto parallel_options=o;parallel_options.output_root=tmp.path/"parallel";parallel_options.netlist_workers=4;
    Context parallel(paths,parallel_options);parallel.circuits=c.circuits;parallel.sheets=c.sheets;parallel.index=c.index;parallel.roles=c.roles;
    schematic_stage(parallel);
    for(const auto* name:{"sheet_gates","cc"}){
        const auto gate=[&](const Context& context)->const BoardPipelineGate&{
            const auto found=std::find_if(context.result.gates.begin(),context.result.gates.end(),
                [&](const auto& g){return g.name==name;});
            require(found!=context.result.gates.end(),"missing deterministic sheet gate");return *found;
        };
        require(gate(c).status==gate(parallel).status&&gate(c).report==gate(parallel).report,
                "parallel sheet checks changed verdicts or ordered reports");
    }
}
void live_electrical(const fs::path& root){
    Temp tmp;const auto paths=resolve_project_paths(root,fs::path("devkit_mini"));
    BoardPipelineOptions o;o.output_root=tmp.path/"out";o.no_render=true;o.spice.allow_ngspice=false;
    Context c(paths,o);c.circuits=load_project_circuits(paths);for(const auto& s:c.circuits)c.sheets.push_back(s.circuit);
    c.roles=load_sheet_roles(paths,c.circuits);c.som=load_som_interface(paths.som_interface_file);c.link=link_sheets(c.sheets,sheet_module_connectors(*c.roles),parse_json_file(paths.som_interface_file.string()),parse_json_file((paths.project_root/"som_mapping.json").string()), paths.module.do_not_load_straps);
    c.power_policy=load_board_power_policy(paths,c.circuits,*c.roles);
    electrical_stages(c);
    require(c.result.gates.size()==10,"composed electrical family executes every report");
    for(const auto& g:c.result.gates)if(g.mandatory)require(g.status==BoardGateStatus::passed,"live devkit electrical gate "+g.name+": "+g.report);
    require(c.power&&c.testpoints&&c.spice,"computed results retained for dependent docs; no recomputation required");
    Context no_checks(paths,o);no_checks.power_policy=c.power_policy;no_checks.roles=c.roles;electrical_stages(no_checks);
    const auto uncovered=std::find_if(no_checks.result.gates.begin(),no_checks.result.gates.end(),[](const auto& g){return g.name=="spice";});
    require(uncovered!=no_checks.result.gates.end()&&uncovered->mandatory&&uncovered->status==BoardGateStatus::failed&&
            uncovered->report.find("SPICE GATE: UNVERIFIED (0 checks)")!=std::string::npos,
            "board pipeline accepted missing SPICE coverage or concealed its reason");
    // Passing live-board checks must not mask one detected, unmodelled clamp.
    auto unsupported_options=o;unsupported_options.output_root=tmp.path/"unsupported-model";
    Context unsupported(paths,unsupported_options);unsupported.circuits=c.circuits;unsupported.power_policy=legacy_power_policy(root);
    const auto fixture=parse_json_file((root/"native/tests/data/spice/046_buck_en_unknown_zener.json").string());
    unsupported.roles=c.roles;
    for(const auto& sheet:field(fixture,"sheets").array_value){
        unsupported.circuits.push_back({field(sheet,"name").string_value,{},decode_intermediate_circuit_ir(field(sheet,"circuit"))});
        unsupported.roles->emplace(field(sheet,"name").string_value,SheetRole{});
    }
    electrical_stages(unsupported);
    const auto missing_model=std::find_if(unsupported.result.gates.begin(),unsupported.result.gates.end(),[](const auto& g){return g.name=="spice";});
    require(missing_model!=unsupported.result.gates.end()&&missing_model->mandatory&&missing_model->status==BoardGateStatus::failed&&
            missing_model->report.find("SPICE unverified: sheet_buck:D1 zener UNKNOWN")!=std::string::npos&&!unsupported.spice,
            "board pipeline published partial SPICE success despite an unmodelled clamp");
}
void authored_inputs(const fs::path& root){
    require(open_part_catalog((root/"native/catalog.bin").string()),"open repository part catalog");
    for(const auto* project:{"carrier","devkit_mini"}){
        const auto paths=resolve_project_paths(root,fs::path(project));
        auto authored=author_board_pipeline_inputs(paths);
        const auto power_som=std::find_if(authored.circuits.begin(),authored.circuits.end(),[](const auto& s){return s.name=="power_som";});
        require(power_som!=authored.circuits.end(),"missing always-on buck");
        for(const auto* ref:{"R12","D5","C20"}){
            require(std::none_of(power_som->circuit.parts.begin(),power_som->circuit.parts.end(),[&](const auto& p){return p.ref==ref;}),"obsolete enable component reintroduced");
            for(const auto& net:power_som->circuit.nets)require(std::none_of(net.pins.begin(),net.pins.end(),[&](const auto& p){return p.ref==ref;}),"obsolete enable component has dangling pins");
        }
        for(const auto* number:{"7","8","12"}){
            std::size_t count=0;
            for(const auto& net:power_som->circuit.nets)for(const auto& pin:net.pins)if(pin.ref=="U4"&&pin.pin==number){
                require(net.name=="+VIN_SYS"&&net.net_class=="power","always-on EN/VIN not on the post-shunt input rail");++count;
            }
            require(count==1,"always-on pin ownership is not unique");
        }
        const auto reference=load_project_circuits(paths);
        require(authored.circuits.size()==reference.size(),"live native authoring sheet census");
        for(const auto& expected:reference){
            const auto found=std::find_if(authored.circuits.begin(),authored.circuits.end(),
                [&](const auto& actual){return actual.name==expected.name;});
            require(found!=authored.circuits.end(),"live native factory missing "+expected.name);
            require(json(authored_circuit_json(found->circuit))==json(authored_circuit_json(expected.circuit)),
                    "native factory differs from canonical hardware IR: "+expected.name);
        }
        Temp tmp;
        publish_board_pipeline_inputs(authored,tmp.path);
        for(const auto& actual:authored.circuits){
            require(actual.path==tmp.path/"subsystems"/actual.name/"circuit.json","isolated authoring output path");
            require(json(authored_circuit_json(load_circuit_json(actual.path)))==json(authored_circuit_json(actual.circuit)),
                    "published snapshot differs from retained live IR");
        }
    }
}
void purity_precondition(const fs::path& root){
    Temp tmp;
    const auto paths=resolve_project_paths(root,fs::path("devkit_mini"));
    for(bool native_policy:{false,true}){
        BoardPipelineOptions options;options.output_root=tmp.path/(native_policy?"native-policy":"explicit-policy");
        options.authoring_purity_configuration=tmp.path/"missing-toolchain.json";
        options.native_policy=native_policy;
        const auto result=run_board_pipeline(paths,options);
        require(!result.ok()&&result.sheets==0,"missing compiler evidence rejects before any circuit is authored");
        const auto gate=std::find_if(result.gates.begin(),result.gates.end(),[](const auto& g){return g.name=="authoring_purity";});
        require(gate!=result.gates.end()&&gate->mandatory&&gate->status==BoardGateStatus::failed,"native policy switch cannot bypass mandatory authoring purity");
        require(fs::is_regular_file(options.output_root/"reports/authoring_purity.txt"),"failed purity report is published");
        require(!fs::exists(options.output_root/"subsystems"),"source failure publishes no canonical circuit snapshots");
        for(const auto& [name,count]:result.quantization){(void)name;require(!count.nonzero(),"source rejection performs no placement work");}
    }
}
}
void seed_choice_without_routing(){
    const auto plane=[](bool ample,std::uint64_t power_seed){PlaneChoice out;out.planned=true;out.ample=ample;out.power_seed=power_seed;out.tried=power_seed+1;out.asked=4;out.missing_mm=ample?0:1;return out;};
    const std::map<std::size_t,PlaneChoice> planes{{3,plane(false,3)},{1,plane(true,2)},{2,plane(true,0)}};
    std::vector<std::size_t> asked;
    const auto planner=[&](std::size_t seed){asked.push_back(seed);return planes.at(seed);};
    const LayoutSeedChoice first=choose_layout_seed({3,1,2},planner);
    require(first.chosen==1&&first.ample&&first.planned==std::vector<std::size_t>{3,1}&&asked==std::vector<std::size_t>{3,1},
            "with routing off the best layout seed by objective among those whose kept plane is wide enough is published, and no seed after it is planned");
    asked.clear();
    const LayoutSeedChoice best=choose_layout_seed({2,3},planner);
    require(best.chosen==2&&best.ample&&asked==std::vector<std::size_t>{2},"the best layout seed by objective is published at once when its plane is wide enough");
    asked.clear();
    const std::map<std::size_t,PlaneChoice> narrow{{0,plane(false,3)},{4,plane(false,1)}};
    const LayoutSeedChoice none=choose_layout_seed({4,0},[&](std::size_t seed){asked.push_back(seed);return narrow.at(seed);});
    require(none.chosen==4&&!none.ample&&none.planned==std::vector<std::size_t>{4,0}&&asked==none.planned,
            "with no layout seed wide enough every seed is planned and the best by objective is published, for the power_layer gate to fail");
    rejects([&]{choose_layout_seed({},planner);},"a choice among no layout seeds is refused");
    rejects([&]{PourMemo pours(0,1);},"a pour with no power seed is refused");
    rejects([&]{PourMemo pours(1,0);},"a pour with no thread to plan it is refused");
}
int main(int argc,char** argv){
    try{
        execution_timing_contracts::run();
        precision_receipt_contracts::run();
        if(argc<2||argc>3)throw std::runtime_error("usage: board_pipeline_contracts REPOSITORY [--live-kicad]");
        const fs::path root=argv[1];
        const auto reference=parse_json_file((root/"native/tests/data/board_pipeline/python_reference.json").string());
        cc(field(reference,"cc"));ledger();policy(reference);coverage();golden(root);isolated_ratchet();board_search_accounting();
        final_manifest(root);failed_inputs(root);seed_choice_without_routing();purity_precondition(root);live_electrical(root);authored_inputs(root);
        if(argc==3){
            if(std::string(argv[2])!="--live-kicad")throw std::runtime_error("unknown mode");
            live_schematic(root);
        }
        std::cout<<"Board pipeline: "<<checks<<" contracts passed\n";return 0;
    }catch(const std::exception& e){std::cerr<<"Board pipeline: "<<e.what()<<'\n';return 1;}
}
