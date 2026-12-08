#include "schgen/power_checks.hpp"
#include "schgen/thermal_checks.hpp"
#include "schgen/part_checks.hpp"
#include "legacy_power_policy.hpp"

#include <cmath>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <limits>
#include <sstream>

namespace {
using namespace schgen;
namespace fs=std::filesystem;
std::size_t checks=0;
const char* const drawing_board="carrier";
const std::size_t appended_rating_rows=30;
const std::string frozen_rules_tail="advisory: RES_POWER (2x).\n";
const std::string fuse_rules_line="enforced: FUSE_CURRENT (power-tree current into its downstream rail <= i_max x continuous x re-rating at 50 C ambient), FUSE_VOLTAGE (rating >= highest rail on its pins).\n";
void require(bool cond,const std::string& why){++checks;if(!cond)throw std::runtime_error(why);}
const JsonNode& at(const JsonNode& n,const std::string& key){auto p=object_field(n,key);require(p!=nullptr,"missing fixture key "+key);return *p;}
JsonNode& mut(JsonNode& n,const std::string& key){for(auto& [k,v]:n.object_value)if(k==key)return v;throw std::runtime_error("missing mutation field "+key);}
std::string str(const JsonNode& n){require(n.kind==JsonKind::String,"expected fixture string");return n.string_value;}
double num(const JsonNode& n){require(n.kind==JsonKind::Number,"expected fixture number");return n.number_value;}
std::string precise(double v){std::ostringstream s;s<<std::setprecision(17)<<v;return s.str();}
bool identical(const JsonNode& a,const JsonNode& b) {
    if(a.kind!=b.kind)return false;
    switch(a.kind){
    case JsonKind::Null:return true;
    case JsonKind::Bool:return a.bool_value==b.bool_value;
    case JsonKind::Number:return a.number_value==b.number_value;
    case JsonKind::String:return a.string_value==b.string_value;
    case JsonKind::Array:return a.array_value.size()==b.array_value.size()&&std::equal(a.array_value.begin(),a.array_value.end(),b.array_value.begin(),identical);
    case JsonKind::Object:return a.object_value.size()==b.object_value.size()&&std::equal(a.object_value.begin(),a.object_value.end(),b.object_value.begin(),[](const auto& x,const auto& y){return x.first==y.first&&identical(x.second,y.second);});
    }
    return false;
}
void eq(const JsonNode& a,const JsonNode& b,const std::string& where) {
    require(a.kind==b.kind,where+": kind mismatch");
    switch(b.kind) {
        case JsonKind::Null:break;
        case JsonKind::Bool:require(a.bool_value==b.bool_value,where+": bool mismatch");break;
        case JsonKind::Number:require(a.number_value==b.number_value,where+": "+precise(a.number_value)+" != "+precise(b.number_value));break;
        case JsonKind::String:require(a.string_value==b.string_value,where+": string mismatch\ngot: "+a.string_value+"\nexpected: "+b.string_value);break;
        case JsonKind::Array:
            require(a.array_value.size()==b.array_value.size(),where+": array count mismatch");
            for(std::size_t i=0;i<b.array_value.size();++i)eq(a.array_value[i],b.array_value[i],where+"["+std::to_string(i)+"]");break;
        case JsonKind::Object:
            require(a.object_value.size()==b.object_value.size(),where+": object count mismatch");
            for(std::size_t i=0;i<b.object_value.size();++i){require(a.object_value[i].first==b.object_value[i].first,where+": field order mismatch");eq(a.object_value[i].second,b.object_value[i].second,where+"."+b.object_value[i].first);}break;
    }
}
void text_eq(const std::string& a,const std::string& b,const std::string& where) {
    if(a!=b){auto pos=std::mismatch(a.begin(),a.end(),b.begin(),b.end()).first-a.begin();require(false,where+": text mismatch byte "+std::to_string(pos)+"\ngot: "+a.substr(pos,150)+"\nexpected: "+b.substr(pos,150));}
    ++checks;
}
template<class F> void fails(F&& f,const std::string& why){bool failed=false;try{f();}catch(const std::exception&){failed=true;}require(failed,why);}
std::string read(const fs::path& path){std::ifstream in(path,std::ios::binary);require(bool(in),"read "+path.string());return {(std::istreambuf_iterator<char>(in)),{}};}
void write(const fs::path& path,const std::string& s){std::ofstream out(path,std::ios::binary);out<<s;require(bool(out),"write "+path.string());}

struct FixtureAlias {std::string value,footprint_contains,mpn;};
std::vector<FixtureAlias> fixture_aliases;
PartFacts fixture_facts;
PowerPolicy legacy;
void load_fixtures(const fs::path& dir) {
    const auto aliases=parse_json_file((dir/"fixture_aliases.json").string());
    for(const auto& row:at(aliases,"aliases").array_value){
        const auto* footprint=object_field(row,"footprint_contains");
        fixture_aliases.push_back({str(at(row,"value")),footprint?str(*footprint):"",str(at(row,"mpn"))});
    }
    const auto scratch=fs::temp_directory_path()/("schgen-model-fixture-parts-"+std::to_string(std::chrono::high_resolution_clock::now().time_since_epoch().count()));
    fs::create_directories(scratch);
    const auto facts=parse_json_file((dir/"fixture_part_facts.json").string());
    for(const auto* section:{"regulators","thermal"})for(const auto& [part,row]:at(facts,section).object_value){(void)row;fs::create_directories(scratch/part);}
    fs::copy_file(dir/"fixture_part_facts.json",scratch/"part_facts.json");
    fixture_facts=load_part_facts(scratch/"part_facts.json");
    fs::remove_all(scratch);
}
PowerPolicy fixture_power_policy() {
    PowerPolicy policy=legacy;
    for(const auto& [part,fact]:fixture_facts.regulators)policy.regulators.emplace(part,fact);
    for(const auto& [symbol,part_class]:fixture_facts.classes)policy.classes.emplace(symbol,part_class);
    return policy;
}
ThermalPolicy fixture_thermal_policy() {
    ThermalPolicy policy=default_thermal_policy();
    for(const auto& [part,spec]:thermal_policy_from(fixture_facts).specs)policy.specs.emplace(part,spec);
    return policy;
}
void identify_fixture_parts(std::vector<ProjectCircuit>& sheets) {
    for(auto& sheet:sheets)for(auto& part:sheet.circuit.parts){
        if(std::any_of(part.fields.begin(),part.fields.end(),[](const auto& field){return field.key=="MPN";}))continue;
        for(const auto& alias:fixture_aliases)
            if(part.value==alias.value&&part.footprint.find(alias.footprint_contains)!=std::string::npos){part.fields.push_back({"MPN",alias.mpn});break;}
    }
}
std::vector<ProjectCircuit> selected(const JsonNode& entry,const JsonNode& corpus) {
    std::vector<ProjectCircuit> sheets;
    if(auto idx=object_field(entry,"indices"))for(const auto& x:idx->array_value){const auto& rec=corpus.array_value.at(std::size_t(num(x)));auto path=fs::path(str(at(rec,"source")));auto c=decode_intermediate_circuit_ir(at(rec,"circuit"));sheets.push_back({path.parent_path().filename().string(),path,std::move(c)});}
    if(auto cs=object_field(entry,"circuits"))for(const auto& ir:cs->array_value){auto c=decode_intermediate_circuit_ir(ir);sheets.push_back({c.name,{},std::move(c)});}
    identify_fixture_parts(sheets);
    return sheets;
}
std::string with_fuse_rules(std::string frozen) {
    const auto tail=frozen.find(frozen_rules_tail);
    require(tail!=std::string::npos&&frozen.find(frozen_rules_tail,tail+1)==std::string::npos,"the frozen report states its enforced rules once");
    frozen.insert(tail+frozen_rules_tail.size(),fuse_rules_line);
    return frozen;
}
PartCheckResult current_part_expectation(const JsonNode& expected,const std::string& name) {
    auto result=part_result_from_json(at(expected,"parts"));
    text_eq(part_rules_report(result),with_fuse_rules(str(at(expected,"parts_report"))),name+" legacy report");
    const bool carrier=name=="carrier bare"||name=="carrier emitted"||name=="carrier published";
    if(carrier||name=="carrier/subsystems/board_aux/circuit.json") {
        require(result.findings.empty()&&result.checked==(carrier?165:6),"original auxiliary ratings evidence");
        ++result.checked;
        result.findings.push_back("PCA9306_REFERENCE board_aux:U2: VREF2 directly on +3V3_AUX with VREF1 on +3V3_SC; missing reference current limiting (TI SCPS113O 8.1.2/10). EN resistance does not limit this path; power sequencing remains unqualified.");
    }
    return result;
}
const std::string idle_bridge="neither rail carries load and neither is fed",loaded_bridge="both rails carry load and neither is fed";
const std::string unloaded_child="shunt-bridge rail DOWN feeds nothing — unloaded bridge";
std::string unresolved_bridge(const PowerBridge& b,const std::string& state) {
    return "BRIDGE DIRECTION UNRESOLVED: "+b.sheet+":"+b.ref+" joins "+b.from+" and "+b.to+": "+state+", so the tool cannot tell which side supplies the other; no current is booked through it — state the supply side (a source, or a regulator output) before layout";
}
PowerCheckResult current_power_expectation(const JsonNode& expected,const std::string& name,const PowerPolicy& policy) {
    auto result=power_result_from_json(at(expected,"power"));
    text_eq(power_report(result,drawing_board,policy),str(at(expected,"power_report")),name+" legacy power report");
    if(auto svg=object_field(expected,"svg"))text_eq(power_svg(result,drawing_board,policy),str(*svg),name+" legacy SVG");
    const auto drop=[&](const std::string& warning) {
        const auto found=std::find(result.warnings.begin(),result.warnings.end(),warning);
        require(found!=result.warnings.end(),name+" frozen warning to retire: "+warning);
        result.warnings.erase(found);
    };
    const auto open=[&](const std::string& state) {
        for(const auto& b:result.bridges)result.findings.push_back(unresolved_bridge(b,state));
        result.bridges.clear();
    };
    if(name=="carrier/subsystems/power_mon/circuit.json"||name=="devkit_mini/subsystems/power_mon/circuit.json")open(idle_bridge);
    if(name=="bridge_reverse") {
        require(result.bridges.size()==1,"bridge_reverse holds one bridge");
        std::swap(result.bridges.front().from,result.bridges.front().to);
        drop(unloaded_child);
    }
    if(name=="bridge_ambiguous")open(loaded_bridge);
    if(name=="bridge_idle"){open(idle_bridge);drop(unloaded_child);}
    return result;
}
void family(const std::vector<ProjectCircuit>& sheets,const JsonNode& expected,const std::string& name,const ThermalCopper* copper=nullptr,const std::string& source="",const PowerPolicy& policy=legacy,const ThermalPolicy& thermal_policy=default_thermal_policy()) {
    eq(power_result_json(detect_power_regulators(sheets,policy)),at(expected,"detection"),name+" detector");
    auto power=analyze_power(sheets,policy);auto pj=power_result_json(power);
    const auto current=current_power_expectation(expected,name,policy);
    eq(pj,power_result_json(current),name+" power");
    text_eq(power_report(power,drawing_board,policy),power_report(current,drawing_board,policy),name+" power report");
    if(object_field(expected,"svg"))text_eq(power_svg(power,drawing_board,policy),power_svg(current,drawing_board,policy),name+" SVG");
    else fails([&]{(void)power_svg(power,drawing_board,policy);},name+" reachable cycle must not hang SVG");
    auto power_copy=power_result_from_json(pj);eq(power_result_json(power_copy),pj,name+" power inverse");
    auto thermal=analyze_thermal(sheets,power_copy,policy,copper,source,thermal_policy);
    auto tj=thermal_result_json(thermal);eq(tj,at(expected,"thermal"),name+" thermal");
    text_eq(thermal_report(thermal),str(at(expected,"thermal_report")),name+" thermal report");
    eq(thermal_result_json(thermal_result_from_json(tj)),tj,name+" thermal inverse");
    auto parts=analyze_part_rules(sheets,power_copy,policy);
    const auto wanted=current_part_expectation(expected,name);
    auto rj=part_result_json(parts);eq(rj,part_result_json(wanted),name+" parts");
    text_eq(part_rules_report(parts),part_rules_report(wanted),name+" part report");
    eq(part_result_json(part_result_from_json(rj)),rj,name+" part inverse");
    require(power.ok()==power.errors.empty()&&thermal.ok()==thermal.errors.empty()&&parts.ok()==parts.findings.empty(),name+" verdict definitions");
}
void parsers(const JsonNode& fixtures) {
    for(const auto& rec:at(fixtures,"parsers").array_value) {
        auto value=str(at(rec,"value"));
        for(const auto& [name,fn]:std::vector<std::pair<std::string,std::function<std::optional<double>(const std::string&)>>>{{"si",parse_si_value},{"ohms",parse_resistor_ohms}}) {
            const auto& expected=at(rec,name);
            if(expected.kind==JsonKind::Object){auto parse=fn;fails([&]{parse(value);},"parser expected error "+value);continue;}
            auto v=fn(value);
            if(expected.kind==JsonKind::Null)require(!v,"parser expected null "+name+" "+value);
            else if(expected.kind==JsonKind::String){require(v.has_value(),"special value missing");auto s=str(expected);require(s=="nan"?std::isnan(*v):std::isinf(*v),"parser special "+value);}
            else require(v&&*v==num(expected),name+" "+value+" parsed differently");
        }
    }
    for(const auto& [s,v]:at(fixtures,"rail_volts").object_value) {auto got=rail_volts(s,legacy);if(v.kind==JsonKind::Null)require(!got,"rail unknown "+s);else require(got&&*got==num(v),"rail voltage "+s);}
    auto& expected=at(fixtures,"ratings");const auto& table=default_part_ratings();const std::size_t historical=expected.object_value.size()+1;
    require(table.size()==historical+appended_rating_rows,"historical ratings table plus reviewed reference filter, then exactly the appended rows");
    for(std::size_t i=0;i<expected.object_value.size();++i){auto& r=table[i];auto& e=expected.object_value[i];require(r.first==e.first,"rating insertion order");eq(part_ratings_json(r.second),e.second,"rating "+r.first);require(identical(part_ratings_json(r.second),e.second),"historical rating row changed (value, key or key order): "+r.first);auto parsed=part_ratings_from_json(e.second);require(bool(parsed),"rating decode");eq(part_ratings_json(*parsed),e.second,"rating inverse "+r.first);}
    const auto& added=table[historical-1];
    require(added.first=="C14858"&&added.second.kind=="mlcc"&&added.second.v_max==50.0&&
        added.second.tol=="±5%"&&added.second.dielectric=="C0G"&&added.second.temp_max==125.0,
        "independent Samsung reference-filter ratings");
}
void mutation_contracts() {
    PowerCheckResult power;power.regs.push_back({77,"caller","U7","AP2112K","ldo","+5V","+1V8",.6,1,"edited",.5,9});
    ProjectCircuit sheet;sheet.name="caller";sheet.circuit.name="different circuit name";
    CircuitPartIr part;part.ref="U7";part.value="not a regulator";part.fields={{"LCSC","C176944"},{"MPN","AP2112K-3.3TRG1"}};sheet.circuit.parts={part};
    auto restored=power_result_from_json(power_result_json(power));auto thermal=analyze_thermal({sheet},restored,legacy);
    require(thermal.devices.size()==1&&thermal.devices[0].i_out==.5&&thermal.devices[0].pd==(5.-1.8)*.5,"supplied result not recomputed");
    require(thermal.devices[0].sheet=="caller"&&thermal.devices[0].ref=="U7","explicit sheet identity");
    require(analyze_part_rules({sheet},restored,legacy).checked==1,"parts consume supplied regulator");
    restored.regs[0].vin="+VIN";require(analyze_part_rules({sheet},restored,legacy).findings.size()==1,"mutable input power vin honored");
    sheet.circuit.waivers={{"thermal_waivers","U7","first"},{"thermal_waivers","U7","last"},{"part_rule_waivers","U7","part reason"}};
    auto wt=analyze_thermal({sheet},restored,legacy);require(wt.errors.empty()&&wt.waived.size()==1&&wt.waived.front().second.second=="last","last waiver wins");
    require(analyze_part_rules({sheet},restored,legacy).findings.empty(),"part waiver honored");
    auto before=power_result_json(restored);(void)analyze_thermal({sheet},restored,legacy);eq(power_result_json(restored),before,"immutable supplied result");
    PowerPolicy custom=default_power_policy();custom.rails={{"XYZ",{0.0,"zero entry",std::nullopt}},{"XY",{99.0,"other entry",std::nullopt}}};require(rail_volts("XYZ",custom)==0,"explicit zero voltage entry is a voltage");
    require(!rail_volts("XYZW",custom),"an entry names one net exactly, never a prefix");
    PowerPolicy copied=legacy;
    require(rail_volts("+5V_SOM\n",copied)==4.65,"copied policy terminal-newline entry");
    const auto som=std::find_if(copied.rails.begin(),copied.rails.end(),[](const auto& r){return r.first=="+5V_SOM";});require(som!=copied.rails.end(),"legacy +5V_SOM entry");
    som->second.volts=4.7;
    require(rail_volts("+5V_SOM",copied)==4.7,"copied entry voltage value honored");
    std::swap(*som,copied.rails.front());
    require(rail_volts("+5V_SOM",copied)==4.7,"reordered entries keep exact-name lookup");
    sheet.circuit.loads.push_back({"+5V",std::numeric_limits<double>::quiet_NaN(),"detection must not visit",std::nullopt});
    auto plain=sheet;plain.circuit.parts[0].fields={{"LCSC","C176944"}};auto det=detect_power_regulators({plain});require(det.regs.empty()&&det.errors.empty()&&det.draws.empty()&&det.rails.empty()&&det.findings.empty()&&det.notes.empty()&&det.source_load.empty(),"detector independent of loads/audits");
    {
        auto variant=sheet;variant.name="variant";variant.circuit.parts[0].value="LM61460_UNREVIEWED_PACKAGE";variant.circuit.parts[0].lib_id="V:V";variant.circuit.parts[0].fields={{"LCSC","C2864505"}};
        const auto found=detect_power_regulators({variant});
        require(found.regs.empty()&&found.errors.size()==1&&found.errors[0].find("variant:U7")!=std::string::npos&&found.errors[0].find("LM61460_UNREVIEWED_PACKAGE")!=std::string::npos&&found.errors[0].find("unreviewed variant of LM61460")!=std::string::npos,"an unreviewed variant of a reviewed regulator is an error naming sheet, ref, value and label");
        variant.circuit.parts[0].value="CAP_X";require(detect_power_regulators({variant}).errors.empty(),"an unrelated part is not a variant");
    }
    ThermalSpec ts;ts.rth_ja=100;ts.tj_max=125;ts.eff=.85;ts.rds_on=.1;
    require(thermal_dissipation("ldo",1,2,.4,ts)==0,"no negative LDO drop");
    require(thermal_dissipation("unknown",5,3,.4,ts)==0,"unknown dissipation kind");
    require(thermal_dissipation("efuse",5,3,.4,ts)==.4*.4*.1,"switch grouping");
    ts.eff=0;fails([&]{thermal_dissipation("buck",5,3,.4,ts);},"zero efficiency explicit failure");
    PartRatings cap;cap.kind="tant";cap.dielectric="np0";require(capacitor_derating(cap)==1.5,"dielectric precedence");
    PartRulePolicy rp{2,1.25,1.75,2};require(capacitor_derating(cap,rp)==1.25,"explicit derating policy");
    cap.dielectric={};require(capacitor_derating(cap,rp)==1.75,"tantalum policy");cap.kind="film";require(capacitor_derating(cap,rp)==2,"film baseline MLCC margin");
    auto invalid=power_result_json(restored);mut(invalid,"regs").array_value.front().object_value.pop_back();fails([&]{power_result_from_json(invalid);},"missing nested input");
    invalid=power_result_json(restored);mut(mut(invalid,"regs").array_value[0],"n").number_value=.5;fails([&]{power_result_from_json(invalid);},"fractional regulator index");
    invalid=power_result_json(restored);mut(mut(invalid,"regs").array_value[0],"i_out").number_value=std::numeric_limits<double>::infinity();fails([&]{power_result_from_json(invalid);},"nonfinite transport");
    invalid=power_result_json(restored);invalid.object_value.push_back(invalid.object_value.front());fails([&]{power_result_from_json(invalid);},"duplicate key transport");
    auto tj=thermal_result_json(wt);mut(tj,"devices").array_value.front().object_value.push_back({"extra",JsonNode{}});fails([&]{thermal_result_from_json(tj);},"unknown thermal field");
    auto pj=part_result_json(PartCheckResult{});mut(pj,"checked").number_value=-1;fails([&]{part_result_from_json(pj);},"negative checked count");
    pj=part_result_json(PartCheckResult{});mut(pj,"checked").kind=JsonKind::Bool;fails([&]{part_result_from_json(pj);},"bool not numeric count");
    require(!part_ratings_from_json(JsonNode{}),"absent RATINGS");
    auto jr=part_ratings_json(cap);mut(jr,"v_max").kind=JsonKind::String;fails([&]{part_ratings_from_json(jr);},"invalid RATINGS type");
    require(!thermal_pour_evidence(nullptr,default_thermal_policy().pour_needs[0].second).first,"no scan fail closed");
    ThermalCopper copper;copper.vias={{3,4,"GND"},{3,4.000000001,"GND"},{0,0,"OTHER"}};
    require(copper.gnd_vias_within(0,0,5)==1,"inclusive Euclidean via radius");
    copper.zones.push_back({"edge","GND",{"F.Cu"},false,true,{0,0,2,2}});
    require(copper.pour_at(2,2,"F.Cu")&&!copper.pour_at(2.000000001,2,"F.Cu"),"inclusive zone bounding box");
    copper.zones[0].keepout=true;require(!copper.pour_at(1,1,"F.Cu"),"keepout not pour");
    ThermalPourNeed need{"test",1,3,{"F.Cu","B.Cu","In1.Cu"}};
    require(thermal_pour_layers(need,"B.Cu")==std::vector<std::string>({"B.Cu","F.Cu","In1.Cu"}),"layer swap preserves inner");
    fails([&]{scan_thermal_copper(sexpr_loads("(kicad_pcb (via (net 1)))"));},"malformed via explicit error");
}
}

int main(int argc,char** argv) {
    try {
        fs::path root=argc>1?argv[1]:".";auto dir=root/"native/tests/data/model_checks";
        auto corpus=parse_json_file((dir/"circuits.json").string());
        auto projects=parse_json_file((dir/"projects.json").string());
        auto cases=parse_json_file((dir/"cases.json").string());
        load_fixtures(dir);legacy=legacy_power_policy(root);
        parsers(parse_json_file((dir/"policies.json").string()));
        for(const auto& entry:projects.array_value) {
            auto name=str(at(entry,"name"));auto sheets=selected(entry,corpus);auto copper=thermal_copper_from_json(at(entry,"copper"));
            eq(thermal_copper_json(copper),at(entry,"copper"),name+" copper inverse");
            family(sheets,at(entry,"expected_bare"),name+" bare");family(sheets,at(entry,"expected_copper"),name+" emitted",&copper,copper.path);
        }
        for(const auto& entry:cases.array_value) {
            auto name=str(at(entry,"name"));auto sheets=selected(entry,corpus);PowerPolicy policy=fixture_power_policy();
            for(const auto& [k,v]:at(entry,"deferred").object_value)policy.known_deferred.emplace_back(k,str(v));
            std::optional<ThermalCopper> copper;if(auto c=object_field(entry,"copper"))copper=thermal_copper_from_json(*c);
            family(sheets,at(entry,"expected"),name,copper?&*copper:nullptr,copper?"frozen.kicad_pcb":"",policy,fixture_thermal_policy());
        }
        auto scans=parse_json_file((dir/"copper_cases.json").string());
        for(const auto& entry:scans.array_value) {
            auto name=str(at(entry,"name"));auto copper=scan_thermal_copper(sexpr_loads(str(at(entry,"sexpr"))),"frozen.kicad_pcb");
            eq(thermal_copper_json(copper),at(entry,"expected"),name+" scanner");
            for(const auto& [key,need]:default_thermal_policy().pour_needs){auto ev=thermal_pour_evidence(&copper,need);auto& expected=at(at(entry,"evidence"),key).array_value;require(ev.first==expected[0].bool_value,"evidence verdict "+name);text_eq(ev.second,str(expected[1]),"evidence "+name);}
        }
        mutation_contracts();
        fs::path temp;
        for(unsigned i=0;i<100;++i) {
            auto tick=std::chrono::high_resolution_clock::now().time_since_epoch().count();
            auto candidate=fs::temp_directory_path()/("schgen-model-contracts-"+std::to_string(tick)+"-"+std::to_string(i));
            if(fs::create_directory(candidate)){temp=std::move(candidate);break;}
        }
        require(!temp.empty(),"create isolated test directory");
        auto sheets=selected(projects.array_value.front(),corpus);const auto& expected=at(projects.array_value.front(),"expected_bare");
        auto power=run_power_checks(sheets,drawing_board,temp/"reports",temp/"docs",legacy);
        text_eq(read(temp/"reports/power_tree.txt"),str(at(expected,"power_report"))+"\n","published power");
        text_eq(read(temp/"docs/power_tree.svg"),str(at(expected,"svg")),"published svg");
        (void)run_thermal_checks(sheets,temp/"reports",legacy,&power,temp/"missing.kicad_pcb",temp);
        text_eq(read(temp/"reports/thermal.txt"),str(at(expected,"thermal_report"))+"\n","published missing-copper thermal");
        (void)run_part_checks(sheets,temp/"reports",legacy,&power);
        text_eq(read(temp/"reports/part_rules.txt"),part_rules_report(current_part_expectation(expected,"carrier published"))+"\n","published parts");
        write(temp/"scan.kicad_pcb",str(at(scans.array_value.front(),"sexpr")));
        auto scanned=scan_thermal_copper(temp/"scan.kicad_pcb");scanned.path="frozen.kicad_pcb";eq(thermal_copper_json(scanned),at(scans.array_value.front(),"expected"),"file scanner");
        auto rt=run_thermal_checks(sheets,temp/"reports",legacy,&power,temp/"scan.kicad_pcb",temp);require(rt.copper_src=="scan.kicad_pcb","explicit repository root relative evidence");
        fs::remove_all(temp);
        std::cout<<"model_checks_contracts: "<<checks<<" checks passed\n";return 0;
    }catch(const std::exception& e){std::cerr<<"model_checks_contracts FAILED after "<<checks<<": "<<e.what()<<"\n";return 1;}
}
