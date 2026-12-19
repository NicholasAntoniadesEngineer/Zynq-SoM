#include "board_pipeline_internal.hpp"
#include "board_build_metrics_internal.hpp"
#include "schgen/board_check.hpp"
#include "schgen/board_entry.hpp"
#include "schgen/run_config.hpp"
#include "schgen/module_symbols.hpp"
#include <cmath>
#include <iomanip>
#include <set>

namespace schgen::board_pipeline_detail {
std::string read(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    if(!f) throw ProjectError("cannot read " + p.string());
    std::string s{std::istreambuf_iterator<char>(f),{}};
    if(f.bad()) throw ProjectError("cannot finish reading " + p.string());
    return s;
}
std::string quote(const std::string& s) {
    std::string out="\""; const char* hex="0123456789abcdef";
    for(unsigned char c:s) {
        if(c=='"'||c=='\\'){out+='\\';out+=static_cast<char>(c);}
        else if(c<32){out+="\\u00";out+=hex[c>>4];out+=hex[c&15];}
        else out+=static_cast<char>(c);
    }
    return out+'"';
}
std::string json(const JsonNode& n) {
    switch(n.kind) {
    case JsonKind::Null:return "null";
    case JsonKind::String:return quote(n.string_value);
    case JsonKind::Bool:return n.bool_value?"true":"false";
    case JsonKind::Number:{if(!std::isfinite(n.number_value))throw ProjectError("nonfinite JSON number");
        std::ostringstream o;o.imbue(std::locale::classic());o<<std::setprecision(17)<<n.number_value;return o.str();}
    case JsonKind::Array:{std::string s="[";for(const auto& v:n.array_value){if(s.size()>1)s+=',';s+=json(v);}return s+']';}
    case JsonKind::Object:{std::string s="{";for(const auto& [k,v]:n.object_value){if(s.size()>1)s+=',';s+=quote(k)+':'+json(v);}return s+'}';}
    }
    throw ProjectError("invalid JSON kind");
}
JsonNode number(double v){JsonNode n;n.kind=JsonKind::Number;n.number_value=v;return n;}
JsonNode text(std::string v){JsonNode n;n.kind=JsonKind::String;n.string_value=std::move(v);return n;}
std::string join(const std::vector<std::string>& values,const std::string& separator){
    std::string out;for(const auto& v:values){if(!out.empty())out+=separator;out+=v;}return out;
}
Context::Context(const ProjectPaths& p,const BoardPipelineOptions& o):paths(p),options(o),
    out(o.output_root.empty()?(p.output_root.empty()?p.project_root:p.output_root):fs::absolute(o.output_root)),reports(out/"reports"),docs(out/"docs"),
    renders(out/"renders"),manufacturing(out/"manufacturing"),library(project_symbol_library(p)),inbox(quantizations,fallbacks) {
    result.output_root=out;
    for(const auto& d:{out,reports,docs,renders,manufacturing,out/"fpga"})fs::create_directories(d);
    register_native_quantizations(quantizations);register_native_fallbacks(fallbacks);
}
void Context::status(const std::string& name,BoardGateStatus s,const std::string& value){
    if(std::any_of(result.gates.begin(),result.gates.end(),[&](const auto& g){return g.name==name;}))
        throw ProjectError("duplicate board gate: "+name);
    const bool hard=name=="contract_coverage_lint"?options.enforce_coverage_lint:board_pipeline_gate_mandatory(name);
    result.gates.push_back({name,hard,s,value});
    if(options.progress)options.progress(name+": "+value);
}
void Context::gate(const std::string& name,bool ok,const std::string& value){status(name,ok?BoardGateStatus::passed:BoardGateStatus::failed,value);}
void Context::report(const std::string& name,const std::string& value){publish_text(reports/name,value+"\n");}
void publish_final_reports(Context& c) {
    const auto reports=[&] {
        publish_text(c.reports/"gates.txt",c.result.report());
        publish_text(c.reports/"board_verdicts.json",board_pipeline_verdict_json(c.result));
        publish_text(c.reports/"experiment_verdicts.json",board_pipeline_experiment_json(c.result));
    };
    reports();
    // Report publication is outside the measured pipeline scope. Hash the
    // final bytes, including late audits/ledger/timings, not the previous run.
    // The manifest excludes itself, so no self-hash or timing cycle is needed.
    if(c.manifest_input) {
        try { run_manufacturing_manifest(*c.manifest_input,c.out,c.out/"manifest.json",c.require_power_policy()); }
        catch(const std::bad_alloc&) { throw; }
        catch(const std::exception& e) {
            c.report("manifest.completion.txt",std::string("FAIL: ")+e.what());
            c.gate("manifest.completion",false,e.what());
            reports();
        }
    }
}
}
namespace schgen {
namespace {
const char* status_name(BoardGateStatus s){switch(s){case BoardGateStatus::passed:return "PASS";case BoardGateStatus::failed:return "FAIL";case BoardGateStatus::skipped:return "SKIP";case BoardGateStatus::unavailable:return "UNAVAILABLE";}throw ProjectError("invalid board gate status");}
const std::vector<std::string> required={"inputs","board_definition","authoring_purity","subsystem_structure","carrier_structure","sheet_gates","cc","symbol_law","link","board_schematic","constraints","diagram","bom_footprints","order_files","assembly_parts","power_tree","rail_ampacity","testpoints","design_rules","part_rules","bom_values","footprint_pads","spice","pcb","pcb_drc","pcb_geometry","testpoint_map","decoupling_report","assembly","thermal","copper_debt","fab_profile","xdc","gallery","power_sequence","floorplan","quantize_census","fallbacks","stage_movement","pipeline_doc","model3d","si","i2c_bus_map","module_pin_map","connector_pinout","bom_ratings","manifest","ledger","placement_requirements"};
}
bool board_pipeline_gate_mandatory(const std::string& name){
    static const std::set<std::string> advisory={"pin_completeness","contract_coverage","contract_coverage_lint","floorplan_composition","return_path","cpl","render3d","render_layers","golden","sheet_render","root_erc","ratsnest_images"};
    return !advisory.count(name);
}
bool BoardPipelineResult::complete() const {
    for(const auto& name:required)if(std::none_of(gates.begin(),gates.end(),[&](const auto& g){return g.name==name;}))return false;
    return !gates.empty()&&std::none_of(gates.begin(),gates.end(),[](const auto& g){return g.status==BoardGateStatus::unavailable;});
}
bool BoardPipelineResult::ok() const {
    std::set<std::string> seen;
    for(const auto& g:gates){if(!seen.insert(g.name).second)return false;
        if((g.mandatory||board_pipeline_gate_mandatory(g.name)) && g.status!=BoardGateStatus::passed)return false;}
    if(!precheck)for(const auto& name:required)if(!seen.count(name))return false;
    return sheets>0;
}
std::string BoardPipelineResult::report() const {
    std::string s;for(const auto& g:gates)s+=g.name+": "+status_name(g.status)+(g.mandatory?"":" (advisory)")+" — "+g.report+"\n";
    if(!timing_seconds.empty()){
        s+="\n=== board native exclusive timing (wall s; audits included) ===\n";
        s+="Nested scopes pause parents; parallel batches use launch/join wall time, never summed worker spans.\n";
        s+="Scope: pipeline entry through build-ledger publication; excludes final summary publications and caller/process setup. Mixed stages remain mixed; not a generation-only total.\n";
        double measured=0;for(const auto& [name,seconds]:timing_seconds){s+=name+": "+std::to_string(seconds)+"\n";measured+=seconds;}
        s+="MEASURED SCOPE TOTAL (not process wall): "+std::to_string(measured)+"\n";
    }
    return s+(precheck?"PRECHECK: ":"BOARD: ")+(ok()?"PASS":"FAIL")+" ("+std::to_string(sheets)+" sheets)\n";
}
std::string board_pipeline_verdict_json(const BoardPipelineResult& r){
    using board_pipeline_detail::quote;
    std::string s="{\n \"board_ok\": "+std::string(r.ok()?"true":"false")+",\n \"complete\": "+(r.complete()?"true":"false")+",\n \"gates\": {";
    bool first=true;for(const auto& g:r.gates){s+=first?"\n":",\n";first=false;s+="  "+quote(g.name)+": {\"status\": "+quote(status_name(g.status))+", \"mandatory\": "+(g.mandatory?"true":"false")+", \"report\": "+quote(g.report)+"}";}
    s+="\n },\n \"quantization\": {";first=true;for(const auto& [k,v]:r.quantization){if(!first)s+=',';first=false;s+=quote(k)+':'+v.str();}
    s+="},\n \"fallbacks\": {";first=true;for(const auto& [k,v]:r.fallbacks){if(!first)s+=',';first=false;s+=quote(k)+':'+v.str();}
    return s+"}\n}\n";
}
std::string board_pipeline_experiment_json(const BoardPipelineResult& r){
    using namespace board_pipeline_detail;
    std::map<std::string,std::string> fields;
    const auto floating=[](double value){auto text=json(number(value));
        if(text.find_first_of(".eE")==std::string::npos)text+=".0";return text;};
    if(r.measurements){
        const auto& m=*r.measurements;
        fields.emplace("board_w",floating(m.board_w));fields.emplace("board_h",floating(m.board_h));
        fields.emplace("ratsnest","{\"cross_mm\":"+floating(m.cross_mm)+",\"n_bottom\":"+
            std::to_string(m.n_bottom)+",\"n_top\":"+std::to_string(m.n_top)+"}");
    }
    std::string fallbacks="{";
    for(const auto& [name,count]:r.fallbacks){if(fallbacks.size()>1)fallbacks+=',';fallbacks+=quote(name)+':'+count.str();}
    fields.emplace("fallbacks",fallbacks+'}');
    // Historical diagnostic scope; the complete native gate map remains in
    // board_verdicts.json. Do not turn optional render skips into new reds.
    const std::set<std::string> diagnostic_gates={"assembly","connector_model","connector_spacing",
        "escape_lanes","fallbacks","fanout","placement_contract","placement_flow","placement_mech",
        "quantize_census","ratsnest","refdes_silk","return_path","return_stitch"};
    for(const auto& gate:r.gates){
        if(!diagnostic_gates.count(gate.name))continue;
        const auto name=gate.name=="ratsnest"?"ratsnest_gate":gate.name=="fallbacks"?"fallback_gate":gate.name;
        if(!fields.emplace(name,std::string("{\"ok\":")+(gate.status==BoardGateStatus::passed?"true}":"false}")).second)
            throw ProjectError("duplicate experiment measurement key "+name);
    }
    std::string document="{";
    for(const auto& [name,value]:fields){if(document.size()>1)document+=',';document+=quote(name)+':'+value;}
    return document+"}\n";
}
BoardPipelineResult run_board_pipeline(const ProjectPaths& p,const BoardPipelineOptions& o){
    using namespace board_pipeline_detail;
    ExecutionTimings::Rows timing_rows;
    ExecutionTimings timing(o.timing,timing_rows);
    ExecutionTimings::Scope pipeline(&timing,"pipeline_setup_and_other");
    Context c(p,o);
    c.timing=&timing;
    c.attempt("inputs",[&]{c.authored=author_board_pipeline_inputs(p,o.authoring_purity_configuration,[&](const AuthoringPurityResult& purity){
            c.report("authoring_purity.txt",purity.report());c.gate("authoring_purity",purity.ok(),purity.report());
        },c.timing);c.measure("input_publication",[&]{publish_board_pipeline_inputs(*c.authored,c.out);});c.circuits=c.authored->circuits;c.roles=load_sheet_roles(p,c.circuits);{const auto missing=uncurated_module_signals(p,c.circuits,*c.roles);if(!missing.empty())throw ProjectError(uncurated_module_signal_report(missing));}c.power_policy=load_board_power_policy(p,c.circuits,*c.roles);
        std::vector<std::string> names;for(const auto& sc:c.circuits){c.sheets.push_back(sc.circuit);names.push_back(sc.name);}
        c.index=extend_sheet_index(load_sheet_index(p),names).index;c.result.sheets=c.sheets.size();c.loaded=true;c.gate("inputs",true,"live C++ factories authored once; canonical snapshots published; actual IR retained");
        const auto intent=check_layout_intent(c.sheets);c.report("layout_intent.txt",intent.summary());c.gate("layout_intent",intent.ok,intent.summary());});
    c.attempt("board_definition",[&]{const auto r=check_board_definition(p.repository_root,p.project_root,p.run_config?*p.run_config:p.repository_root/run_config_file);
        const auto text=r.text();c.report("board_definition.txt",text);c.gate("board_definition",r.ok(),text.substr(0,text.find('\n')));});
    bool stopped=false;
    c.result.precheck=o.stop_before_layout||o.stop_after_placement;
    if(c.loaded){schematic_stage(c);electrical_stages(c);early_document_stages(c);
        std::vector<std::string> failed;
        for(const auto& g:c.result.gates)if((g.mandatory||board_pipeline_gate_mandatory(g.name))&&g.status!=BoardGateStatus::passed)failed.push_back(g.name);
        if(!failed.empty()){stopped=true;c.gate("before_layout",false,"stopped before layout and routing, which cannot make the board pass: "+join(failed,", ")+" failed");}
        else if(o.stop_before_layout){stopped=true;c.gate("before_layout",true,"every gate that needs no layout passed; the precheck stops here");}
        else if(o.stop_after_placement){pcb_stages(c);stopped=true;c.gate("after_placement",true,"stopped after placement; bare placed seeds exported under placed/");}
        else{pcb_stages(c);document_stages(c);audit_stages(c);}}
    if(!c.result.precheck||!stopped)for(const auto& name:required)if(std::none_of(c.result.gates.begin(),c.result.gates.end(),[&](const auto& g){return g.name==name;}))c.gate(name,false,stopped?"not run: the board stopped before layout":"stage did not run; prerequisite unavailable");
    c.result.quantization=c.quantizations.engagements();c.result.fallbacks=c.fallbacks.census();c.result.ledger=c.ledger.render();
    if(c.pcb&&c.geometry){const auto& model=c.pcb->placement.model;
        c.result.measurements=BoardPipelineResult::Measurements{model.board_w,model.board_h,
            c.geometry->ratsnest.cross_mm,model.n_top,model.n_bottom};}
    c.report("build_ledger.txt",c.result.ledger);
    pipeline.finish();c.result.timing_seconds=std::move(timing_rows);
    publish_final_reports(c);
    write_build_metrics(c);
    return std::move(c.result);
}
}
