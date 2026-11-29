#include "schgen/spice.hpp"
#include "schgen/process.hpp"
#include "spice_historical_precision.hpp"
#include "legacy_power_policy.hpp"
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <iomanip>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

namespace {
using namespace schgen;
std::size_t checks=0;
PowerPolicy legacy;
void require(bool v,const std::string& message){++checks;if(!v)throw std::runtime_error(message);}
const JsonNode& field(const JsonNode& n,const std::string& key){auto p=object_field(n,key);if(!p)throw std::runtime_error("missing "+key);return *p;}
void same(const JsonNode& a,const JsonNode& b,const std::string& path) {
    require(a.kind==b.kind,path+": type differs");
    switch(a.kind){
    case JsonKind::Null:break;
    case JsonKind::Bool:require(a.bool_value==b.bool_value,path+": boolean differs");break;
    case JsonKind::Number:require(a.number_value==b.number_value,path+": numeric value differs");break;
    case JsonKind::String:require(a.string_value==b.string_value,path+": "+a.string_value+" != "+b.string_value);break;
    case JsonKind::Array:require(a.array_value.size()==b.array_value.size(),path+": count differs");for(std::size_t i=0;i<a.array_value.size();++i)same(a.array_value[i],b.array_value[i],path+"["+std::to_string(i)+"]");break;
    case JsonKind::Object:require(a.object_value.size()==b.object_value.size(),path+": field count differs");for(const auto& [k,v]:a.object_value)same(v,field(b,k),path+"."+k);break;
    }
}
std::optional<double> number(const JsonNode& n,const std::string& key){const auto& v=field(n,key);return v.kind==JsonKind::Null?std::nullopt:std::optional<double>(v.number_value);}
std::vector<SubsystemDivider> reference_dividers(){
    return {
        {"CP2102N_VBUS_SNS","USB_UART_VBUS","CP2102N self-powered VBUS sense (DS 22k1/47k5 reference): must read VBUS-present yet never exceed the pin abs-max 5.8 V",
            {{5.25,{},5.8,"abs-max at 5.25 V VBUS"},{4.75,3.0,{},"detect at 4.75 V VBUS"}}},
        {"PG_1V8_G","+1V8","+1V8 PG sense: gate divider must exceed the AO3400A max Vgs(th)=1.45 V so the PG LED is guaranteed on",
            {{1.8,1.45,1.8,"FET on at nominal rail"}}},
        {"HDMI_RX_5V_DET","HDMI_RX_5V","cable-5V presence divider into an LVCMOS33 bank",
            {{5.25,{},3.465,"bank abs-max at 5.25 V cable"},{4.75,2.0,{},"VIH at 4.75 V cable"}}},
        {"PD_OVP_SET","+VBUS_IN","TPS26631 OVP set divider (pd_input): must NOT trip inside the valid 20 V +5% contract window yet MUST cut off before the SMBJ22A starts clamping (V_OVPR 1.2 V +/-2%, SLVSE94G)",
            {{21.0,{},1.176,"no false trip at 21 V (contract max)"},{24.4,1.224,{},"guaranteed cutoff below the TVS VBR min"}}}};
}
SheetRoles reference_roles(const std::vector<ProjectCircuit>& sheets,bool with_window=true){
    SheetRoles roles;
    for(const auto& sheet:sheets){
        SheetRole role;
        const bool has_resistor=std::any_of(sheet.circuit.parts.begin(),sheet.circuit.parts.end(),[](const auto& part){return part.lib_id=="Device:R";});
        for(const auto& divider:reference_dividers())
            if(has_resistor&&std::any_of(sheet.circuit.nets.begin(),sheet.circuit.nets.end(),[&](const auto& n){return n.name==divider.net;}))role.checks.dividers.push_back(divider);
        role.checks.divider_sources={"USB_UART_VBUS","HDMI_RX_5V"};
        if(with_window){role.checks.iset_window_ma=IsetWindow{125.0,150.0};role.checks.iset_basis="lcd_backlight.md";}
        roles.emplace(sheet.name,role);
    }
    return roles;
}
SpiceResult extract_stated(const std::vector<ProjectCircuit>& sheets,const PowerPolicy& policy){return extract_spice_checks(sheets,policy,reference_roles(sheets));}
SpiceResult runnable(){SpiceResult out;out.checks.push_back({"divider TEST","sheet","divider","+3V3 -[R1=10000R]- TEST -[R2=10000R]- GND @ 3.3 V",1.65,"V",0.0,3.3,"analytic",{},SpiceLadder{3.3,{10000},{10000}}});return out;}
SpiceResult runnable_ladder(){SpiceResult out;out.checks.push_back({"divider LADDER","sheet","divider","+3V3 -[R1=5000R]- U -[R2=5000R]- LADDER -[R3=10000R]- GND @ 3.3 V",1.65,"V",0.0,3.3,"analytic",{},SpiceLadder{3.3,{5000,5000},{10000}}});return out;}
const char* const ladder_deck="* schgen divider check: divider LADDER\nV1 in 0 3.3\nR1 in u1 5000.0\nR2 u1 mid 5000.0\nR3 mid 0 10000.0\n.op\n.print op v(mid)\n.end\n";
const std::string no_coverage="No supported analytic checks were extracted; electrical behavior is unverified.";
std::string coverage_report(std::string historical){
    for(const auto& replacement:std::vector<std::pair<std::string,std::string>>{
            {"errors: none","ERRORS (1):\n  ERROR: "+no_coverage},
            {"SPICE GATE: PASS (0 checks)","SPICE GATE: UNVERIFIED (0 checks)"}}){
        const auto at=historical.find(replacement.first);
        require(at!=std::string::npos&&historical.find(replacement.first,at+1)==std::string::npos,"unexpected historical empty-coverage report");
        historical.replace(at,replacement.first.size(),replacement.second);
    }
    return historical;
}
void empty_coverage(){
    auto empty=extract_stated({},legacy);
    require(empty.checks.empty()&&!empty.ok()&&empty.errors()==std::vector<std::string>{no_coverage},"empty extraction was accepted");
    empty.notes.push_back("informational note is not a check");
    require(!empty.ok(),"notes supplied nonexistent check coverage");
    for(bool installed:{false,true}){
        const auto report=spice_report(empty,installed);
        require(report.find("SPICE GATE: UNVERIFIED (0 checks)")!=std::string::npos&&report.find("SPICE GATE: PASS")==std::string::npos,
                "empty report claimed PASS");
    }
    const auto encoded=spice_result_json(empty);
    require(!field(encoded,"ok").bool_value&&field(encoded,"n_checks").number_value==0&&field(encoded,"errors").array_value.size()==1,
            "JSON concealed missing coverage");
    require(runnable().ok(),"valid positive coverage was rejected");
    auto partial=runnable();partial.unverified={"missing device-specific model"};
    require(!partial.ok()&&partial.errors()==partial.unverified,"partial model coverage was accepted");
    const auto partial_json=spice_result_json(partial);
    require(!field(partial_json,"ok").bool_value&&field(partial_json,"unverified").array_value.size()==1,"JSON hid unverified coverage");
    require(spice_report(partial,false).find("SPICE GATE: UNVERIFIED")!=std::string::npos,"partial report claimed PASS");
    partial.checks.front().value=10;
    require(partial.errors().size()==2&&spice_report(partial,false).find("SPICE GATE: FAIL")!=std::string::npos,"unverified coverage concealed a real failed calculation");
}
const std::string lm61460_unverified="SPICE unverified: sheet_power_som:U4 (LM61460AANRJRR) enable network needs a device-specific model; TPS54302 assumptions do not apply";
void correct_wrong_device_fixture(JsonNode& expected){
    JsonNode reasons;reasons.kind=JsonKind::Array;JsonNode reason;reason.kind=JsonKind::String;reason.string_value=lm61460_unverified;reasons.array_value.push_back(reason);
    for(auto& [key,value]:expected.object_value){
        if(key=="checks"){
            const auto before=value.array_value.size();
            value.array_value.erase(std::remove_if(value.array_value.begin(),value.array_value.end(),[](const auto& check){return field(check,"kind").string_value=="en_clamp";}),value.array_value.end());
            require(before-value.array_value.size()==2,"expected exactly two wrong-device checks in frozen fixture");
        }
        if(key=="n_checks")value.number_value-=2;
        if(key=="ok")value.bool_value=false;
        if(key=="errors")value=reasons;
    }
    expected.object_value.emplace_back("unverified",reasons);
}
std::vector<ProjectCircuit> fixture_sheets(const std::filesystem::path& path){
    const auto row=parse_json_file(path.string());std::vector<ProjectCircuit> sheets;
    for(const auto& sc:field(row,"sheets").array_value)
        sheets.push_back({field(sc,"name").string_value,{},decode_intermediate_circuit_ir(field(sc,"circuit"))});
    return sheets;
}
void rejects_divider(const std::vector<ProjectCircuit>& sheets,const std::string& expected){
    bool rejected=false;
    try{(void)extract_stated(sheets,legacy);}catch(const ModelCheckError& error){
        require(error.what()==expected,"extraction diagnostic mismatch: "+std::string(error.what()));rejected=true;
    }
    require(rejected,"extraction silently accepted unsupported topology/source/model");
}
void required_divider_coverage(const std::filesystem::path& dir){
    auto unrelated=fixture_sheets(dir/"015_INFORMATIONAL_10k_10k.json");
    require(extract_stated(unrelated,legacy).ok(),"unrelated coverage fixture must pass alone");
    for(auto& net:unrelated[0].circuit.nets)if(net.name=="INFORMATIONAL")net.name="HDMI_RX_5V_DET_suffix";
    require(extract_stated(unrelated,legacy).ok(),"prefix-lookalike generic divider must remain independently valid");
    auto broken=fixture_sheets(dir/"022_named_not_extracted.json");
    auto combined=broken;combined.insert(combined.end(),unrelated.begin(),unrelated.end());
    rejects_divider(combined,"required divider HDMI_RX_5V_DET: topology could not be extracted");
    std::reverse(combined.begin(),combined.end());
    rejects_divider(combined,"required divider HDMI_RX_5V_DET: topology could not be extracted");
    auto wrong=fixture_sheets(dir/"021_wrong_named_source.json");
    for(auto& net:wrong[0].circuit.nets)if(net.name=="+VIN")net.name="+3V3";
    // Half of 3.3 V lies below the old upper-only check, but the rail is wrong.
    rejects_divider(wrong,"required divider HDMI_RX_5V_DET: source +3V3, expected HDMI_RX_5V");
}
const std::vector<std::pair<std::string,std::string>> unsupported_models={
    {"038_sy7201_invalid.json","SPICE unverified: sheet_sy7201:U1 SY7201 ISET resistor not found on FB"},
    {"039_sy7201_no_fb_alias.json","SPICE unverified: sheet_sy7201:U1 SY7201 FB pin not netted"},
    {"046_buck_en_unknown_zener.json","SPICE unverified: sheet_buck:D1 zener UNKNOWN has no modelled Vz — EN clamp not checked"},
    {"049_buck_missing_fb.json","SPICE unverified: sheet_buck:U1 FB divider not found"}
};
void incomplete_model_coverage(const std::filesystem::path& dir){
    const auto unrelated=fixture_sheets(dir/"015_INFORMATIONAL_10k_10k.json");
    for(const auto& [file,message]:unsupported_models){
        const auto broken=fixture_sheets(dir/file);
        rejects_divider(broken,message);
        auto combined=broken;combined.insert(combined.end(),unrelated.begin(),unrelated.end());
        rejects_divider(combined,message);
        std::reverse(combined.begin(),combined.end());rejects_divider(combined,message);
    }
    // A custom detection policy does not supply a voltage-reference model.
    auto policy=legacy;
    const auto* known=part_fact(policy.regulators,"TPS54302DDCR");
    require(known&&known->kind=="buck","custom buck fixture needs the known buck pin mapping");
    auto spec=*known;spec.fb_vref.reset();
    policy.regulators.emplace("UNMODELLED_BUCK",spec);
    auto sheets=fixture_sheets(dir/"040_buck_45k3_10k.json");
    for(auto& part:sheets.front().circuit.parts)if(part.ref=="U1")part.value="UNMODELLED_BUCK";
    sheets.insert(sheets.end(),unrelated.begin(),unrelated.end());
    for(int order=0;order<2;++order){
        bool rejected=false;
        try{(void)extract_stated(sheets,policy);}catch(const ModelCheckError& error){
            require(std::string(error.what())=="SPICE unverified: sheet_buck:U1 (UNMODELLED_BUCK) has no FB_VREF entry — FB divider unchecked","unknown-reference diagnostic");rejected=true;
        }
        require(rejected,"positive checks hid an unknown regulator reference model");
        std::reverse(sheets.begin(),sheets.end());
    }
}
void divider_threshold_precision(const std::filesystem::path& dir){
    const auto decimal=[](double value){std::ostringstream out;out<<std::setprecision(17)<<value;return out.str();};
    for(bool upper:{false,true})for(double delta:{-4e-5,-1e-7,0.,1e-7,4e-5}){
        const double limit=upper?3.465:2.,source=upper?5.25:4.75,target=limit+delta;
        auto sheets=fixture_sheets(dir/"003_HDMI_RX_5V_DET_10k_10k.json");
        for(auto& part:sheets[0].circuit.parts)part.value=decimal((part.ref=="R1"?source-target:target)*10000);
        const auto result=extract_stated(sheets,legacy);
        const auto check=std::find_if(result.checks.begin(),result.checks.end(),[&](const auto& c){
            return upper?(c.hi&&*c.hi==limit):(c.lo&&*c.lo==limit);
        });
        require(check!=result.checks.end(),"threshold fixture lost required check");
        require(check->ok()==(upper?delta<=0:delta>=0),"pre-acceptance voltage rounding concealed a threshold violation");
        require(std::abs(check->value-target)<=8*std::numeric_limits<double>::epsilon()*target,"analytic voltage lost calculation precision");
        const auto encoded=spice_result_json(result);
        const auto index=static_cast<std::size_t>(check-result.checks.begin());
        require(field(field(encoded,"checks").array_value[index],"value").number_value==check->value,"JSON dropped acceptance precision");
        if(!check->ok()&&std::abs(delta)<1e-6)
            require(spice_report(result,false).find("= "+decimal(check->value)+" V")!=std::string::npos,
                    "report rounded a failed voltage to the displayed limit");
    }
}
void direct_enable_topology(const std::filesystem::path& dir){
    const auto board=fixture_sheets(dir/"001_carrier.json");
    const auto found=std::find_if(board.begin(),board.end(),[](const auto& s){return s.name=="sheet_power_som";});
    require(found!=board.end(),"missing always-on source fixture");
    auto candidate=*found;
    const auto removed=[](const std::string& ref){return ref=="R12"||ref=="D5"||ref=="C20";};
    candidate.circuit.parts.erase(std::remove_if(candidate.circuit.parts.begin(),candidate.circuit.parts.end(),[&](const auto& p){return removed(p.ref);}),candidate.circuit.parts.end());
    for(auto& net:candidate.circuit.nets){
        net.pins.erase(std::remove_if(net.pins.begin(),net.pins.end(),[&](const auto& p){return removed(p.ref)||(p.ref=="U4"&&p.pin=="7");}),net.pins.end());
        if(net.name=="+VIN_SYS")net.pins.push_back({"U4","7"});
    }
    candidate.circuit.nets.erase(std::remove_if(candidate.circuit.nets.begin(),candidate.circuit.nets.end(),[](const auto& net){return net.pins.empty();}),candidate.circuit.nets.end());
    const auto valid=extract_stated({candidate},legacy);
    require(valid.ok()&&valid.unverified.empty(),"documented direct VIN enable topology was not recognized");
    require(std::count_if(valid.checks.begin(),valid.checks.end(),[](const auto& c){return c.kind=="enable_topology"&&c.value==1&&c.unit=="match"&&c.engine=="netlist topology"&&c.detail.find("connectivity only")!=std::string::npos;})==1,"missing scoped topology evidence");
    const auto unrelated=fixture_sheets(dir/"015_INFORMATIONAL_10k_10k.json");
    for(int mutation=0;mutation<9;++mutation){
        auto broken=candidate;
        const std::string pin=mutation%3==0?"7":mutation%3==1?"8":"12";
        if(mutation<6)for(auto& net:broken.circuit.nets)
            net.pins.erase(std::remove_if(net.pins.begin(),net.pins.end(),[&](const auto& p){return p.ref=="U4"&&p.pin==pin;}),net.pins.end());
        if(mutation>=3)for(auto& net:broken.circuit.nets)if(net.net_class=="ground")net.pins.push_back({"U4",pin});
        for(bool reverse:{false,true}){
            auto combined=unrelated;combined.push_back(broken);if(reverse)std::reverse(combined.begin(),combined.end());
            const auto result=extract_stated(combined,legacy);
            require(!result.ok()&&!result.unverified.empty(),"positive checks hid missing/miswired/duplicate enable or VIN pin, mutation "+std::to_string(mutation));
            require(std::none_of(result.checks.begin(),result.checks.end(),[](const auto& c){return c.kind=="enable_topology";}),"invalid connectivity retained topology PASS");
        }
    }
    auto missing_resistor=*found;
    missing_resistor.circuit.parts.erase(std::remove_if(missing_resistor.circuit.parts.begin(),missing_resistor.circuit.parts.end(),[](const auto& p){return p.ref=="R12";}),missing_resistor.circuit.parts.end());
    auto combined=unrelated;combined.push_back(missing_resistor);
    require(!extract_stated(combined,legacy).ok(),"deleting the series resistor concealed the unsupported always-on enable network");
    auto reordered=candidate;std::reverse(reordered.circuit.nets.begin(),reordered.circuit.nets.end());
    require(extract_stated({reordered},legacy).ok(),"valid topology depends on net ordering");
    for(int mutation=0;mutation<3;++mutation){
        auto broken=candidate;
        if(mutation==0)for(auto& part:broken.circuit.parts)if(part.ref=="U4"){part.value="LM61460_UNREVIEWED_PACKAGE";part.lib_id=part.value+":"+part.value;}
        if(mutation==1)for(auto& net:broken.circuit.nets)if(net.name=="+VIN_SYS")net.net_class="signal";
        if(mutation==2){
            for(auto& net:broken.circuit.nets)net.pins.erase(std::remove_if(net.pins.begin(),net.pins.end(),[](const auto& p){return p.ref=="U4"&&p.pin=="7";}),net.pins.end());
            broken.circuit.nets.push_back({"+VIN_SYS","power",{{"U4","7"}}});
        }
        auto witness=unrelated;witness.push_back(broken);const auto result=extract_stated(witness,legacy);
        require(!result.ok()&&!result.unverified.empty(),"unreviewed package, non-power source or same-name distinct net supplied topology proof");
    }
}
SpiceResult historical_analytic_view(const SpiceResult& raw,const JsonNode& expected){
    auto view=raw;const auto& old=field(expected,"checks").array_value;
    require(old.size()==raw.checks.size(),"historical analytic check census changed");
    for(std::size_t i=0;i<old.size();++i){
        const auto& check=raw.checks[i];
        const auto scale=historical_spice_scale(check);
        const double rounded=field(old[i],"value").number_value;
        require(std::abs(std::round(check.value*scale)/scale-rounded)<1e-12,
                "raw result differs from historical rounded calculation");
        require(check.ok()==field(old[i],"ok").bool_value,"raw calculation changed a frozen fixture verdict");
        // Only this legacy comparison view is rounded. Actual gate values,
        // JSON and simulator comparisons retain full calculation precision.
        view.checks[i].value=rounded;
    }
    return view;
}
void remaining_threshold_precision(const std::filesystem::path& dir){
    struct Case {const char* file;const char* ref;const char* prefix;int formula;double limit,step;bool upper;};
    const std::vector<Case> cases{
        {"027_rc_False_100n.json","R1","RC ",0,.2,.001,false},
        {"027_rc_False_100n.json","R1","RC ",0,20,.001,true},
        {"035_sy7201_1.5R.json","R1","SY7201 ISET",1,125,.1,false},
        {"035_sy7201_1.5R.json","R1","SY7201 ISET",1,150,.1,true},
        {"040_buck_45k3_10k.json","R1","TPS54302DDCR FB",2,3.201,.0001,false},
        {"040_buck_45k3_10k.json","R1","TPS54302DDCR FB",2,3.399,.0001,true},
        {"043_buck_en_unclamped.json","R3","EN clamp ceiling",3,5.5,.001,true},
        {"045_buck_en_zener.json","R3","EN clamp turn-on",4,1.5,.001,false},
        {"045_buck_en_zener.json","R3","EN clamp ceiling",5,5.5,.001,true},
        {"032_boot0_100.json","R1","BOOT0 strap VIH",6,2.31,.001,false}
    };
    std::size_t hidden=0;
    for(const auto& test:cases)for(double delta:{-.4*test.step,-1e-7,0.,1e-7,.4*test.step}){
        const double target=test.limit+delta;
        double resistance=0;
        switch(test.formula){
        case 0: resistance=target*10000;break; // tau/ms, C=100nF
        case 1: resistance=200/target;break; // 0.2V / R in mA
        case 2: resistance=(target/.596-1)*10000;break; // feedback bottom 10k
        case 3: resistance=(21-target)/1.55e-6;break;
        case 4: resistance=(4.75-target)/1.55e-6;break; // below zener knee
        case 5: resistance=(21-target)/((target-(5.355-.02*17))/17+1.55e-6);break;
        case 6: resistance=1500*(3.3/target-1);break;
        default: throw std::runtime_error("unknown threshold fixture");
        }
        auto sheets=fixture_sheets(dir/test.file);std::ostringstream value;value<<std::setprecision(17)<<resistance;
        bool changed=false;for(auto& part:sheets[0].circuit.parts)if(part.ref==test.ref){part.value=value.str();changed=true;}
        require(changed,"threshold fixture resistor missing");
        const auto result=extract_stated(sheets,legacy);
        const auto found=std::find_if(result.checks.begin(),result.checks.end(),[&](const auto& c){return c.name.rfind(test.prefix,0)==0;});
        require(found!=result.checks.end(),"threshold extraction missing "+std::string(test.prefix));
        const bool inside=test.upper?delta<=0:delta>=0;
        require(found->ok()==inside,"rounded acceptance at "+std::string(test.prefix));
        require(std::abs(found->value-target)<=32*std::numeric_limits<double>::epsilon()*std::max(1.,target),
                "raw calculation precision lost at "+std::string(test.prefix));
        if(!inside){auto rounded=*found;rounded.value=std::round(rounded.value/test.step)*test.step;
            require(rounded.ok(),"negative control no longer demonstrates rounded false pass");++hidden;}
    }
    require(hidden==20,"all twenty near-boundary rounded false passes must be rejected");
}
void numeric_safety() {
    for (const auto bad : {std::numeric_limits<double>::quiet_NaN(),
                           std::numeric_limits<double>::infinity(),
                           -std::numeric_limits<double>::infinity()}) {
        for (int field = 0; field < 4; ++field) {
            auto check = runnable().checks.front();
            if (field == 0) check.value = bad;
            else if (field == 1) check.lo = bad;
            else if (field == 2) check.hi = bad;
            else check.spice_value = bad;
            require(!check.ok(), "non-finite calculation/limit/measurement accepted");
        }
    }
    SpiceCheck zero;
    zero.value = 0; zero.spice_value = 99;
    require(!zero.ok(), "zero analytic prediction accepted unrelated simulated voltage");
    zero.spice_value = std::numeric_limits<double>::denorm_min();
    require(!zero.ok(), "zero prediction silently acquired an absolute error tolerance");
    zero.spice_value = -0.; require(zero.ok(), "signed-zero agreement rejected");
    zero.spice_value.reset(); zero.value = 1; zero.lo = 1 + 1e-10; zero.hi = 1;
    require(!zero.ok(), "reversed limits hidden by comparison tolerance");
}
}
void stated_checks_come_from_data(const std::filesystem::path& dir){
    const auto sheets=fixture_sheets(dir/"003_HDMI_RX_5V_DET_10k_10k.json");
    auto roles=reference_roles(sheets);
    auto& stated=roles.begin()->second.checks;
    require(stated.dividers.size()==1,"fixture states its divider");
    stated.dividers.front().why="data-stated reason";stated.dividers.front().limits.front().tag="data-stated tag";
    const auto result=extract_spice_checks(sheets,legacy,roles);
    require(std::any_of(result.checks.begin(),result.checks.end(),[](const auto& c){return c.name=="divider HDMI_RX_5V_DET [data-stated tag]"&&c.detail.find(": data-stated reason")!=std::string::npos;}),"limits, tag and reason are read from the data row");
    auto silent=reference_roles(sheets);silent.begin()->second.checks.dividers.clear();
    const auto informational=extract_spice_checks(sheets,legacy,silent);
    require(std::any_of(informational.checks.begin(),informational.checks.end(),[](const auto& c){return c.detail.find("informational, no named threshold")!=std::string::npos;}),"a divider that no data row names is informational");
    auto wrong_source=reference_roles(sheets);wrong_source.begin()->second.checks.dividers.front().source="+3V3";
    bool thrown=false;
    try{(void)extract_spice_checks(sheets,legacy,wrong_source);}catch(const ModelCheckError& error){thrown=std::string(error.what())=="required divider HDMI_RX_5V_DET: source HDMI_RX_5V, expected +3V3";}
    require(thrown,"the source stated in the data row is enforced");
    auto absent=reference_roles(sheets);absent.begin()->second.checks.dividers.push_back({"NO_SUCH_NET","+3V3","why",{{1.0,0.5,{},"tag"}}});
    thrown=false;
    try{(void)extract_spice_checks(sheets,legacy,absent);}catch(const ModelCheckError& error){thrown=std::string(error.what())=="sheet "+sheets.front().name+": checks divider net NO_SUCH_NET is not a net of the sheet";}
    require(thrown,"a data row naming a net the sheet lacks is refused");
    auto broken=sheets;
    for(auto& net:broken.front().circuit.nets)if(net.name=="HDMI_RX_5V_DET")net.pins.erase(std::remove_if(net.pins.begin(),net.pins.end(),[](const auto& p){return p.ref=="R2";}),net.pins.end());
    thrown=false;
    try{(void)extract_spice_checks(broken,legacy,reference_roles(broken));}catch(const ModelCheckError& error){thrown=std::string(error.what())=="required divider HDMI_RX_5V_DET: topology could not be extracted";}
    require(thrown,"a data-stated divider whose net exists but whose topology is gone still throws");
    const auto board=fixture_sheets(dir/"001_carrier.json");
    thrown=false;
    try{(void)extract_spice_checks(board,legacy,reference_roles(board,false));}catch(const ModelCheckError& error){thrown=std::string(error.what()).find("has no checks.iset_window_ma in its subsystem file")!=std::string::npos;}
    require(thrown,"an LED boost regulator on a sheet that states no ISET window is refused");
}
void series_leg_dividers(const std::filesystem::path& dir){
    const auto base=fixture_sheets(dir/"003_HDMI_RX_5V_DET_10k_10k.json");
    auto legged=base;auto& circuit=legged.front().circuit;
    auto leg=circuit.parts.front();leg.ref="RLEG";circuit.parts.push_back(leg);
    for(auto& net:circuit.nets)if(net.name=="HDMI_RX_5V_DET")net.pins.push_back({"RLEG","1"});
    circuit.nets.push_back({"LEG_PIN","port",{{"RLEG","2"}}});
    const auto plain=extract_stated(base,legacy),stated=extract_stated(legged,legacy);
    const auto named=[](const SpiceResult& r,const std::string& name){return std::find_if(r.checks.begin(),r.checks.end(),[&](const auto& c){return c.name==name;});};
    const std::string check="divider HDMI_RX_5V_DET [bank abs-max at 5.25 V cable]";
    const auto with_leg=named(stated,check),without_leg=named(plain,check);
    require(with_leg!=stated.checks.end()&&without_leg!=plain.checks.end(),"a stated divider with an unloaded series leg is extracted");
    require(with_leg->value==without_leg->value&&with_leg->ok(),"the unloaded series leg does not change the divider ratio");
    require(with_leg->detail.find("RLEG=10000R to LEG_PIN, whose only resistor it is, carries no divider current")!=std::string::npos,"the report names the series leg it treated as unloaded");
    auto silent=reference_roles(legged);silent.begin()->second.checks.dividers.clear();
    const auto unstated=extract_spice_checks(legged,legacy,silent);
    require(std::none_of(unstated.checks.begin(),unstated.checks.end(),[](const auto& c){return c.name.rfind("divider HDMI_RX_5V_DET",0)==0;}),"a net with three resistors that no data row names is not read as a divider");
    auto loaded=legged;auto load=loaded.front().circuit.parts.front();load.ref="RLOAD";loaded.front().circuit.parts.push_back(load);
    for(auto& net:loaded.front().circuit.nets){if(net.name=="LEG_PIN")net.pins.push_back({"RLOAD","1"});if(net.name=="GND")net.pins.push_back({"RLOAD","2"});}
    rejects_divider(loaded,"required divider HDMI_RX_5V_DET: topology could not be extracted");
}
void ladder_dividers(const std::filesystem::path& dir){
    const auto base=fixture_sheets(dir/"003_HDMI_RX_5V_DET_10k_10k.json");
    auto ladder=base;auto& circuit=ladder.front().circuit;
    auto rung=circuit.parts.front();rung.ref="RL";circuit.parts.push_back(rung);
    for(auto& net:circuit.nets)if(net.name=="GND")net.pins={{"RL","2"}};
    circuit.nets.push_back({"LADDER_MID","signal",{{"R2","2"},{"RL","1"}}});
    const auto stated=extract_stated(ladder,legacy);
    const std::string check="divider HDMI_RX_5V_DET [bank abs-max at 5.25 V cable]";
    const auto found=std::find_if(stated.checks.begin(),stated.checks.end(),[&](const auto& c){return c.name==check;});
    require(found!=stated.checks.end(),"a stated divider whose lower leg is a series ladder is extracted");
    require(std::abs(found->value-5.25*2.0/3.0)<1e-12,"the ladder ratio sums the series rungs");
    require(!found->ok(),"the summed ladder ratio is judged against the stated limit");
    require(found->detail.find("HDMI_RX_5V -[R1=10000R]- HDMI_RX_5V_DET -[R2=10000R]- LADDER_MID -[RL=10000R]- GND")!=std::string::npos,"the report draws the whole ladder");
    auto silent=reference_roles(ladder);silent.begin()->second.checks.dividers.clear();
    const auto unstated=extract_spice_checks(ladder,legacy,silent);
    require(std::none_of(unstated.checks.begin(),unstated.checks.end(),[](const auto& c){return c.name.rfind("divider HDMI_RX_5V_DET",0)==0;}),"a ladder no data row names is not read as a divider");
    auto loaded=ladder;auto load=loaded.front().circuit.parts.front();load.ref="RLOAD";loaded.front().circuit.parts.push_back(load);
    for(auto& net:loaded.front().circuit.nets){if(net.name=="LADDER_MID")net.pins.push_back({"RLOAD","1"});if(net.name=="GND")net.pins.push_back({"RLOAD","2"});}
    rejects_divider(loaded,"required divider HDMI_RX_5V_DET: topology could not be extracted");
}
int main(int argc,char** argv) {
    if(argc==3&&std::string(argv[1])=="-b") {
        const auto* mode=std::getenv("SCHGEN_SELFTEST_PROCESS_MODE");const std::string test=mode?mode:"";
        if(test=="value"){std::cout<<"mid = 1.65\r\n";return 0;}
        if(test=="nonzero_value"){std::cout<<"mid = 1.65\n";std::cerr<<"warn\n";return 7;}
        if(test=="disagreement"){std::cout<<"mid = 1.8\n";return 0;}
        if(test=="invalid_utf8"){std::cout<<char(0xff)<<"mid = 1.65\n";return 0;}
        if(test=="unicode_measurement"){std::cout<<"mid\u00a0=\u2003١.٦٥\n";return 0;}
        if(test=="malformed_measurement"){std::cout<<"mid = 1-2\n";return 0;}
        if(test=="nan_measurement"){std::cout<<"mid = nan\n";return 0;}
        if(test=="overflow_measurement"){std::cout<<"mid = 1e999\n";return 0;}
        if(test=="duplicate_measurement"){std::cout<<"mid = 1.65\nmid = 1.65\n";return 0;}
        if(test=="substring_measurement"){std::cout<<"not_mid = 1.65\n";return 0;}
        if(test=="trailing_measurement"){std::cout<<"mid = 1.65\nmid = malformed value\n";return 0;}
        if(test=="missing_success"){std::cout<<"no measurement\n";return 0;}
        if(test=="precise_measurement"){std::cout<<"mid = 1.65004\n";return 0;}
        if(test=="small_measurement"){std::cout<<"mid = 0.00001\n";return 0;}
        if(test=="sleep"){std::this_thread::sleep_for(std::chrono::seconds(5));return 0;}
        if(test=="argv"){std::cout<<argv[2];return 0;}
        if(test=="ladder_deck"){std::ifstream deck(argv[2]);std::stringstream text;text<<deck.rdbuf();if(text.str()==ladder_deck){std::cout<<"mid = 1.65\n";return 0;}std::cout<<text.str();return 4;}
        std::cout<<"no measurement\n";return 3;
    }
    try {
        require(argc==2,"usage: spice_contracts <fixture-directory>");const std::filesystem::path dir(argv[1]);legacy=legacy_power_policy((dir/"../../../..").lexically_normal());
        numeric_safety();empty_coverage();required_divider_coverage(dir);stated_checks_come_from_data(dir);ladder_dividers(dir);incomplete_model_coverage(dir);divider_threshold_precision(dir);remaining_threshold_precision(dir);direct_enable_topology(dir);series_leg_dividers(dir);
        const auto manifest=parse_json_file((dir/"manifest.json").string());std::size_t passed=0,live=0;
        const auto ngspice=ngspice_available();std::size_t corrected_empty=0,corrected_required=0,corrected_models=0,corrected_device=0;
        for(const auto& file:field(manifest,"cases").array_value) {
            const auto row=parse_json_file((dir/file.string_value).string());std::vector<ProjectCircuit> sheets;
            for(const auto& sc:field(row,"sheets").array_value)sheets.push_back({field(sc,"name").string_value,{},decode_intermediate_circuit_ir(field(sc,"circuit"))});
            const auto unsupported=std::find_if(unsupported_models.begin(),unsupported_models.end(),[&](const auto& entry){return entry.first==file.string_value;});
            if(unsupported!=unsupported_models.end()){
                require(field(field(row,"expected"),"ok").bool_value,"historical unsupported model was not falsely green");
                rejects_divider(sheets,unsupported->second);++corrected_models;++passed;continue;
            }
            if(file.string_value=="021_wrong_named_source.json"||file.string_value=="022_named_not_extracted.json"){
                rejects_divider(sheets,file.string_value=="021_wrong_named_source.json"
                    ?"required divider HDMI_RX_5V_DET: source +VIN, expected HDMI_RX_5V"
                    :"required divider HDMI_RX_5V_DET: topology could not be extracted");
                ++corrected_required;++passed;continue;
            }
            const auto* error=object_field(row,"error");std::optional<SpiceResult> result;
            try{result=extract_stated(sheets,legacy);}
            catch(const ModelCheckError& e){require(error!=nullptr,file.string_value+": unexpected error "+e.what());require(field(*error,"message").string_value==e.what(),file.string_value+": diagnostic differs "+e.what());}
            require(bool(result)==!bool(error),file.string_value+": expected error presence differs");
            if(result){
                auto expected=field(row,"expected");
                auto absent=field(row,"report_absent").string_value,present=field(row,"report_present").string_value;
                const bool wrong_device=file.string_value=="001_carrier.json"||file.string_value=="002_devkit.json";
                if(wrong_device){
                    require(result->unverified==std::vector<std::string>{lm61460_unverified}&&!result->ok(),"live-family fixture failed to identify its missing model");
                    correct_wrong_device_fixture(expected);++corrected_device;
                }
                if(result->checks.empty()){
                    require(field(expected,"ok").bool_value&&field(expected,"n_checks").number_value==0&&field(expected,"errors").array_value.empty(),
                            "unexpected frozen empty-coverage correction");
                    for(auto& [key,value]:expected.object_value){
                        if(key=="ok")value.bool_value=false;
                        if(key=="errors"){JsonNode message;message.kind=JsonKind::String;message.string_value=no_coverage;value.array_value.push_back(message);}
                    }
                    absent=coverage_report(absent);present=coverage_report(present);++corrected_empty;
                }
                const auto analytic_view=historical_analytic_view(*result,expected);
                same(spice_result_json(analytic_view),expected,file.string_value);
                if(wrong_device){
                    for(bool installed:{false,true}){
                        const auto report=spice_report(*result,installed);
                        require(report.find("SPICE GATE: UNVERIFIED")!=std::string::npos&&report.find(lm61460_unverified)!=std::string::npos&&
                                report.find("SLVSDG6C")==std::string::npos,"report retained another device's model or hid missing qualification");
                    }
                }else{
                    require(spice_report(analytic_view,false)==absent,file.string_value+": absent report differs");
                    require(spice_report(analytic_view,true)==present,file.string_value+": present report differs");
                }
                if(const auto* frozen=object_field(row,"ngspice");frozen&&ngspice){
                    auto current_expected=*frozen;if(wrong_device)correct_wrong_device_fixture(current_expected);
                    const auto* expected=&current_expected;
                    SpiceRunOptions opts;opts.executable=ngspice;run_ngspice_crosschecks(*result,opts);
                    auto historical_view=historical_analytic_view(*result,*expected);
                    const auto& old_checks=field(*expected,"checks").array_value;
                    require(old_checks.size()==result->checks.size(),"historical simulation check count");
                    for(std::size_t i=0;i<old_checks.size();++i) {
                        require(result->checks[i].ok()==field(old_checks[i],"ok").bool_value,
                                "raw measurement changed historical check verdict");
                        const auto old=number(old_checks[i],"spice_value");
                        if(old) {
                            require(result->checks[i].spice_value &&
                                    std::abs(*result->checks[i].spice_value-*old)<=0.00005000001,
                                    "raw measurement differs beyond frozen four-decimal precision");
                            // Only the historical presentation lost this precision.
                            // Production values and verdicts remain unmodified.
                            historical_view.checks[i].spice_value=old;
                        }
                    }
                    same(spice_result_json(historical_view),*expected,file.string_value+".ngspice");
                    if(wrong_device){
                        require(!result->ok()&&result->unverified==std::vector<std::string>{lm61460_unverified}&&
                                spice_report(*result,true).find("SPICE GATE: UNVERIFIED")!=std::string::npos,
                                "ngspice cross-checks concealed missing device-specific qualification");
                    }else require(spice_report(historical_view,true)==field(row,"ngspice_report").string_value,file.string_value+": historical ngspice report differs");
                    ++live;
                }
            }
            ++passed;
        }
        require(corrected_empty==3&&corrected_required==2&&corrected_models==4&&corrected_device==2,"exact historical coverage and model corrections required");
        const auto boundaries=parse_json_file((dir/"boundaries.json").string());
        std::size_t corrected_zero_cases = 0;
        for(const auto& row:boundaries.array_value) {
            const auto& c=field(row,"check");SpiceCheck value;
            value.value=field(c,"value").number_value;value.lo=number(c,"lo");value.hi=number(c,"hi");value.spice_value=number(c,"spice_value");
            if(value.value==0 && value.spice_value && *value.spice_value!=0) {
                require(*value.spice_value==99 && !value.lo && !value.hi && field(row,"ok").bool_value,
                        "unexpected frozen zero-check correction");
                require(!value.ok(),"historical zero-vs-99V false pass retained");
                ++corrected_zero_cases;
            } else require(value.ok()==field(row,"ok").bool_value,"comparison tolerance boundary differs");
        }
        require(corrected_zero_cases==1,"exact historical zero-check correction required");
        const auto executable=std::filesystem::absolute(argv[0]);SpiceRunOptions opts;opts.executable=executable;
        for(const auto* mode:{"value","disagreement","unicode_measurement"}) {
            ::setenv("SCHGEN_SELFTEST_PROCESS_MODE",mode,1);auto result=runnable();run_ngspice_crosschecks(result,opts);
            require(result.checks[0].spice_value.has_value(),"executable output was ignored");require(result.ok()==(std::string(mode)!="disagreement"),"1% agreement gate altered");
        }
        for(const auto* mode:{"nonzero_value","no_measurement","missing_success","nan_measurement",
                              "overflow_measurement","duplicate_measurement","substring_measurement","trailing_measurement"}) {
            ::setenv("SCHGEN_SELFTEST_PROCESS_MODE",mode,1);
            bool rejected=false;
            try{auto result=runnable();run_ngspice_crosschecks(result,opts);}
            catch(const ModelCheckError&){rejected=true;}
            catch(const ProcessError&){rejected=true;}
            require(rejected,std::string("untrustworthy simulator result accepted: ")+mode);
        }
        ::setenv("SCHGEN_SELFTEST_PROCESS_MODE","ladder_deck",1);
        {auto ladder=runnable_ladder();run_ngspice_crosschecks(ladder,opts);require(ladder.checks.front().spice_value==1.65&&ladder.ok(),"a ladder divider is simulated as its whole resistor chain");}
        {auto bare=runnable();bare.checks.front().ladder.reset();run_ngspice_crosschecks(bare,opts);require(!bare.checks.front().spice_value,"a divider check without ladder data is not simulated from its text");}
        ::setenv("SCHGEN_SELFTEST_PROCESS_MODE","precise_measurement",1);
        auto precise=runnable();run_ngspice_crosschecks(precise,opts);
        require(precise.checks.front().spice_value==1.65004,"measurement precision discarded before validation");
        ::setenv("SCHGEN_SELFTEST_PROCESS_MODE","small_measurement",1);
        auto small=runnable();small.checks.front().value=0;run_ngspice_crosschecks(small,opts);
        require(small.checks.front().spice_value==0.00001&&!small.ok(),"rounded simulation falsely agrees with zero");
        ::setenv("SCHGEN_SELFTEST_PROCESS_MODE","argv",1);const auto command=run_process({executable.string(),"-b","literal ; $HOME $(false) `false`"});require(command.stdout_text=="literal ; $HOME $(false) `false`","process arguments passed through shell");
        ::setenv("SCHGEN_SELFTEST_PROCESS_MODE","sleep",1);opts.timeout=std::chrono::milliseconds(20);bool timed_out=false;
        try{auto result=runnable();run_ngspice_crosschecks(result,opts);}catch(const ProcessTimeout&){timed_out=true;}
        require(timed_out,"ngspice timeout was swallowed");::unsetenv("SCHGEN_SELFTEST_PROCESS_MODE");
        ::setenv("SCHGEN_SELFTEST_PROCESS_MODE","invalid_utf8",1);opts.timeout=std::chrono::milliseconds(30000);bool invalid_utf8=false;
        try{auto result=runnable();run_ngspice_crosschecks(result,opts);}catch(const ProcessError&){invalid_utf8=true;}
        require(invalid_utf8,"invalid process text was silently accepted");::unsetenv("SCHGEN_SELFTEST_PROCESS_MODE");
        ::setenv("SCHGEN_SELFTEST_PROCESS_MODE","malformed_measurement",1);bool malformed=false;
        try{auto result=runnable();run_ngspice_crosschecks(result,opts);}catch(const ModelCheckError&){malformed=true;}
        require(malformed,"malformed measurement was partially parsed as success");::unsetenv("SCHGEN_SELFTEST_PROCESS_MODE");
        opts.executable="/nonexistent/schgen-ngspice-test";opts.allow_ngspice=false;auto disabled=runnable();run_ngspice_crosschecks(disabled,opts);require(disabled.notes.empty()&&!disabled.checks[0].spice_value,"disabled ngspice still ran");
        opts.allow_ngspice=true;bool failed=false;try{run_ngspice_crosschecks(disabled,opts);}catch(const ProcessError&){failed=true;}require(failed,"spawn failure swallowed");
        failed=false;try{run_process({std::string("invalid\0command",15)});}catch(const ProcessError&){failed=true;}require(failed,"NUL argument accepted");
        std::cout<<passed<<" frozen spice cases + "<<boundaries.array_value.size()<<" tolerance vectors + "<<live<<" live ngspice cases; "<<checks<<" exact checks passed\n";
        if(!ngspice)std::cout<<"ngspice not installed: live cases skipped; process/failure contracts still executed\n";
    }catch(const std::exception& e){std::cerr<<"spice contracts failed: "<<e.what()<<'\n';return 1;}
}
