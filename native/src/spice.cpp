#include "schgen/spice.hpp"
#include "verification_internal.hpp"

#if defined(__clang__)
#pragma clang fp contract(off)
#endif

namespace schgen {
using namespace verification;
namespace {
constexpr double stm32_vdd=3.3,stm32_vih=0.7*stm32_vdd;
const char* const led_boost_kind="led_boost";
const SubsystemDivider* stated_divider(const SubsystemChecks& checks,const std::string& net){for(const auto& divider:checks.dividers)if(divider.net==net)return &divider;return nullptr;}
void require_stated_nets(const ProjectCircuit& sheet,const SubsystemChecks& stated) {
    for(const auto& divider:stated.dividers)
        if(std::none_of(sheet.circuit.nets.begin(),sheet.circuit.nets.end(),[&](const CircuitNetIr& net){return net.name==divider.net;}))
            throw ModelCheckError("sheet "+sheet.name+": checks divider net "+divider.net+" is not a net of the sheet");
}
bool source_override(const SubsystemChecks& checks,const std::string& name){return std::find(checks.divider_sources.begin(),checks.divider_sources.end(),name)!=checks.divider_sources.end();}
double volts(const std::string& name,const PowerPolicy& p){return rail_volts(name,p).value_or(0);}
double divide(double a,double b){if(b==0)throw ModelCheckError("division by zero");return a/b;}
struct Passive {std::string ref;double value;const CircuitNetIr* other;};
struct SpiceIndex {
    const CircuitSheetIr& c;
    std::map<std::string,const CircuitPartIr*> parts;
    std::map<std::pair<std::string,std::string>,const CircuitNetIr*> pins;
    mutable std::map<std::string,std::vector<Passive>> resistors,capacitors;
    mutable bool resistors_ready=false,capacitors_ready=false;
    explicit SpiceIndex(const CircuitSheetIr& circuit):c(circuit) {
        for(const auto& p:c.parts)parts[p.ref]=&p;
        for(const auto& n:c.nets)for(const auto& p:n.pins)pins.emplace(std::make_pair(p.ref,p.pin),&n);
    }
    void index_passives(bool cap) const {
        auto& ready=cap?capacitors_ready:resistors_ready;if(ready)return;
        for(const auto& [ref,p]:parts) {
            if(!ends(p->lib_id,cap?":C":":R"))continue;
            const auto a=net(ref,"1"),b=net(ref,"2");if(!a||!b)continue;
            const auto value=parse_si_value(p->value);if(!value)continue;
            auto& index=cap?capacitors:resistors;
            index[a->name].push_back({ref,*value,b});
            if(a->name!=b->name)index[b->name].push_back({ref,*value,a});
        }
        ready=true;
    }
    const CircuitNetIr* net(const std::string& ref,const std::string& pin)const{auto it=pins.find({ref,pin});return it==pins.end()?nullptr:it->second;}
    const std::vector<Passive>& on(const std::string& name,bool cap=false)const {
        index_passives(cap);static const std::vector<Passive> empty;const auto& index=cap?capacitors:resistors;auto it=index.find(name);return it==index.end()?empty:it->second;
    }
};
template<class Pred> std::vector<Passive> select(const std::vector<Passive>& values,Pred predicate){std::vector<Passive> out;for(const auto& v:values)if(predicate(*v.other))out.push_back(v);return out;}
bool ground(const CircuitNetIr& n){return n.net_class=="ground";}
bool power(const CircuitNetIr& n){return n.net_class=="power";}
bool signal(const CircuitNetIr& n){return n.net_class=="signal"||n.net_class=="port";}
std::string resistor_description(const Passive& p){return p.ref+"="+g(p.value)+"R";}
struct Ladder {double ohms=0;const CircuitNetIr* end=nullptr;std::vector<std::pair<Passive,const CircuitNetIr*>> steps;};
std::optional<Ladder> ladder_from(const SpiceIndex& idx,const SubsystemChecks& stated,const CircuitNetIr& start,const Passive& first,bool upward) {
    Ladder out;Passive leg=first;std::set<std::string> seen{start.name};
    for(;;) {
        out.ohms+=leg.value;out.steps.emplace_back(leg,leg.other);
        const CircuitNetIr& next=*leg.other;
        if(upward&&(power(next)||source_override(stated,next.name))){out.end=&next;return out;}
        if(!upward&&ground(next)){out.end=&next;return out;}
        if(!signal(next)||!seen.insert(next.name).second)return std::nullopt;
        const auto& rs=idx.on(next.name);
        if(rs.size()!=2)return std::nullopt;
        const auto& onward=rs[0].ref==leg.ref?rs[1]:rs[0];
        if(onward.ref==leg.ref)return std::nullopt;
        leg=onward;
    }
}
void ladder_divider(const std::string& sheet,const SpiceIndex& idx,SpiceResult& out,const SubsystemChecks& stated,
                    const CircuitNetIr& net,const SubsystemDivider& named,std::set<std::string>& extracted_named) {
    const auto& rs=idx.on(net.name);
    if(rs.size()!=2)return;
    for(const auto& [up,down]:{std::make_pair(rs[0],rs[1]),std::make_pair(rs[1],rs[0])}) {
        const auto above=ladder_from(idx,stated,net,up,true);const auto below=ladder_from(idx,stated,net,down,false);
        if(!above||!below)continue;
        const auto& src=*above->end;
        if(src.name!=named.source)throw ModelCheckError("required divider "+net.name+": source "+src.name+", expected "+named.source);
        std::string path=src.name;
        for(auto step=above->steps.rbegin();step!=above->steps.rend();++step) {
            const auto next=std::next(step);
            path+=" -["+resistor_description(step->first)+"]- "+(next==above->steps.rend()?net.name:next->second->name);
        }
        for(const auto& [leg,reached]:below->steps)path+=" -["+resistor_description(leg)+"]- "+(ground(*reached)?std::string("GND"):reached->name);
        const double ratio=divide(below->ohms,above->ohms+below->ohms);
        extracted_named.insert(net.name);
        std::vector<double> upper,lower;
        for(auto step=above->steps.rbegin();step!=above->steps.rend();++step)upper.push_back(step->first.value);
        for(const auto& [leg,reached]:below->steps)lower.push_back(leg.value);
        for(const auto& sub:named.limits)
            out.checks.push_back({"divider "+net.name+" ["+sub.tag+"]",sheet,"divider",path+" @ "+g(sub.volts)+" V: "+named.why,sub.volts*ratio,"V",sub.lo,sub.hi,"analytic",{},SpiceLadder{sub.volts,upper,lower}});
        return;
    }
}
void auto_dividers(const std::string& sheet,const SpiceIndex& idx,SpiceResult& out,const PowerPolicy& policy,
                   const SubsystemChecks& stated,std::set<std::string>& extracted_named) {
    for(const auto& net:idx.c.nets) {
        if(!signal(net))continue;const auto& rs=idx.on(net.name);
        const auto tops=select(rs,[&](const auto& n){return power(n)||source_override(stated,n.name);});const auto bots=select(rs,ground);
        if(tops.size()!=1||bots.size()!=1) {
            if(const auto* named=stated_divider(stated,net.name))ladder_divider(sheet,idx,out,stated,net,*named,extracted_named);
            continue;
        }
        const auto* named=stated_divider(stated,net.name);
        const auto legs=select(rs,[&](const auto& n){return signal(n)&&!source_override(stated,n.name)&&n.name!=net.name&&idx.on(n.name).size()==1;});
        if(rs.size()!=2&&(!named||legs.size()+2!=rs.size()))continue;
        const auto& top=tops[0];const auto& bot=bots[0];const auto& src=*top.other;
        const double ratio=divide(bot.value,top.value+bot.value);
        std::string unloaded;for(const auto& leg:legs)unloaded+=" ("+resistor_description(leg)+" to "+leg.other->name+", whose only resistor it is, carries no divider current)";
        const auto prefix=src.name+" -["+resistor_description(top)+"]- "+net.name+" -["+resistor_description(bot)+"]- GND"+unloaded+" @ ";
        if(!named) {
            const double v=volts(src.name,policy);if(v==0)continue;
            out.checks.push_back({"divider "+net.name,sheet,"divider",prefix+g(v)+" V (informational, no named threshold)",v*ratio,"V",{}, {},"analytic",{},SpiceLadder{v,{top.value},{bot.value}}});continue;
        }
        const bool source_ok=src.name==named->source;
        if(!source_ok)throw ModelCheckError("required divider "+net.name+": source "+src.name+", expected "+named->source);
        extracted_named.insert(net.name);
        for(const auto& sub:named->limits) {
            auto v=sub.volts;auto tag=sub.tag;
            out.checks.push_back({"divider "+net.name+" ["+tag+"]",sheet,"divider",prefix+g(v)+" V: "+named->why,v*ratio,"V",sub.lo,sub.hi,"analytic",{},SpiceLadder{v,{top.value},{bot.value}}});
        }
    }
}
void rc_networks(const std::string& sheet,const SpiceIndex& idx,SpiceResult& out) {
    for(const auto& net:idx.c.nets) {
        if(!signal(net))continue;bool has_switch=false;
        for(const auto& pin:net.pins) {
            const auto found=idx.parts.find(pin.ref);if(found==idx.parts.end())continue;const auto& p=*found->second;
            auto id=p.lib_id;for(char& c:id)if(c>='A'&&c<='Z')c=char(c-'A'+'a');
            if(id.find("sw")!=std::string::npos||p.value=="RESET"||p.value=="USER"||starts(p.ref,"SW")){has_switch=true;break;}
        }
        if(!has_switch)continue;const auto caps=select(idx.on(net.name,true),ground);if(caps.empty())continue;
        const auto pulls=select(idx.on(net.name),power);double ohms;std::string src;
        if(!pulls.empty()){ohms=pulls[0].value;src=resistor_description(pulls[0]);}
        else if(net.name=="STM32_NRST"){ohms=40000;src="STM32 internal ~40k NRST pull-up (contract)";}
        else continue;
        double farads=0;std::vector<std::string> refs;for(const auto& cap:caps){farads+=cap.value;refs.push_back(cap.ref);}
        out.checks.push_back({"RC "+net.name,sheet,"rc","debounce/reset ramp: "+src+" with "+join(refs,"+")+"="+g(farads*1e9)+"n -> tau must mask >=0.2 ms bounce, release <20 ms",
            ohms*farads*1e3,"ms",0.2,20.0,"analytic",{},{}});
    }
}
const RegulatorFact* regulator_fact(const SpiceIndex& idx,const std::string& ref,const PowerPolicy& policy) {
    const auto found=idx.parts.find(ref);return found==idx.parts.end()?nullptr:part_fact(policy.regulators,catalogue_part_number(*found->second));
}
void led_boost_iset(const std::string& sheet,const SpiceIndex& idx,SpiceResult& out,const PowerPolicy& policy,const SubsystemChecks& stated) {
    for(const auto& [ref,p]:idx.parts) {
        const auto* fact=regulator_fact(idx,ref,policy);
        if(!fact||fact->kind!=led_boost_kind)continue;std::vector<std::string> pins{"?"};
        for(const auto& alias:p->pin_names)if(alias.name=="FB"){pins=alias.numbers;break;}
        const CircuitNetIr* fb=nullptr;for(const auto& pin:pins){fb=idx.net(ref,pin);if(fb)break;}
        if(!fb)throw ModelCheckError("SPICE unverified: "+sheet+":"+ref+" "+fact->label+" FB pin not netted");
        const auto rs=select(idx.on(fb->name),ground);
        if(rs.empty())throw ModelCheckError("SPICE unverified: "+sheet+":"+ref+" "+fact->label+" ISET resistor not found on "+fb->name);
        if(!stated.iset_window_ma||!stated.iset_basis)throw ModelCheckError("SPICE unverified: "+sheet+":"+ref+" "+fact->label+" has no checks.iset_window_ma in its subsystem file");
        const auto& window=*stated.iset_window_ma;
        const auto& r=rs[0];out.checks.push_back({fact->label+" ISET ("+r.ref+")",sheet,"iset","I_LED = "+g(*fact->iset_v)+" V / "+g(r.value)+"R; panel-class window "+g(window.low_ma)+"-"+g(window.high_ma)+" mA ("+*stated.iset_basis+")",divide(*fact->iset_v,r.value)*1e3,"mA",window.low_ma,window.high_ma,"analytic",{},{}});
    }
}
void buck_fb(const std::string& sheet,const SpiceIndex& idx,const std::vector<PowerReg>& regs,SpiceResult& out,const PowerPolicy& policy) {
    for(const auto& reg:regs) {
        if(reg.kind!="buck")continue;
        const auto* fact=regulator_fact(idx,reg.ref,policy);const auto vref=fact?fact->fb_vref:std::nullopt;
        if(!vref)throw ModelCheckError("SPICE unverified: "+sheet+":"+reg.ref+" ("+reg.value+") has no FB_VREF entry — FB divider unchecked");
        const auto divider=feedback_divider(idx.c,reg.ref,reg.vout,*vref);
        if(!divider)throw ModelCheckError("SPICE unverified: "+sheet+":"+reg.ref+" FB divider not found");
        const double value=divider->volts,nominal=rail_volts(reg.vout,policy).value_or(0);
        out.checks.push_back({reg.value+" FB ("+reg.vout+")",sheet,"fb_divider","Vout = "+(*vref==1?"1.0":g(*vref))+" * (1 + "+divider->top_ref+"/"+divider->bottom_ref+" = "+g(divider->top_ohms)+"/"+g(divider->bottom_ohms)+") vs nominal "+g(nominal)+" V +/-3%",
            value,"V",nominal*0.97,nominal*1.03,"analytic",{},{}});
    }
}
std::string modelled_enable_label(const PowerPolicy& policy) {
    for(const auto& entry:policy.regulators)if(entry.second.enable&&entry.second.enable->network)return entry.second.label;
    throw ModelCheckError("SPICE policy: no regulator carries an enable network model");
}
std::string en_pin(const CircuitPartIr& part) {
    for(const auto& alias:part.pin_names)if(starts(upper(alias.name),"EN")&&!alias.numbers.empty())return alias.numbers.front();return "5";
}
void en_clamp(const std::string& sheet,const SpiceIndex& idx,const std::vector<PowerReg>& regs,SpiceResult& out,const PowerPolicy& policy) {
    for(const auto& reg:regs) {
        if(reg.kind!="buck")continue;
        const auto* fact=regulator_fact(idx,reg.ref,policy);
        if(fact&&fact->enable&&fact->enable->direct){
            const auto& direct=*fact->enable->direct;
            const auto* en=idx.net(reg.ref,direct.en_pin);
            const auto unique=[&](const std::string& number){
                std::size_t count=0;
                for(const auto& net:idx.c.nets)for(const auto& pin:net.pins)if(pin.ref==reg.ref&&pin.pin==number)++count;
                return count==1;
            };
            bool joined=en&&power(*en)&&unique(direct.en_pin);
            for(const auto& pin:direct.vin_pins)joined=joined&&idx.net(reg.ref,pin)==en&&unique(pin);
            if(joined){
                out.engine="analytic spot checks + netlist topology";
                out.checks.push_back({fact->label+" direct VIN enable ("+reg.ref+")",sheet,"enable_topology",
                    direct.cite+" self-start topology: EN/SYNC pin "+direct.en_pin+" and VIN pins "+join(direct.vin_pins,"/")+" share one power net; connectivity only, not input-envelope or transient qualification",
                    1,"match",1.0,1.0,"netlist topology",{},{}});
                continue;
            }
            // This named always-on rail must not lose the missing-model
            // receipt merely because its series resistor or EN wire disappears.
            if(reg.vout=="+5V_SOM"){
                out.unverified.push_back("SPICE unverified: "+sheet+":"+reg.ref+" ("+reg.value+") enable network needs a device-specific model; TPS54302 assumptions do not apply");
                continue;
            }
        }
        const auto* en=idx.net(reg.ref,en_pin(*idx.parts.at(reg.ref)));
        if(!en||en->net_class!="signal")continue;const auto series=select(idx.on(en->name),power);
        std::vector<std::pair<std::string,std::string>> zeners;
        for(const auto& [ref,p]:idx.parts)if(ends(p->lib_id,":D_Zener")) {
            const auto a=idx.net(ref,"1"),b=idx.net(ref,"2");if(!a||!b)continue;
            if((a->name==en->name||b->name==en->name)&&(ground(*a)||ground(*b)))zeners.emplace_back(ref,p->value);
        }
        if(series.empty())continue;
        if(!fact||!fact->enable||!fact->enable->network){
            out.unverified.push_back("SPICE unverified: "+sheet+":"+reg.ref+" ("+reg.value+") enable network needs a device-specific model; "+modelled_enable_label(policy)+" assumptions do not apply");
            continue;
        }
        const auto& network=*fact->enable->network;
        const auto& r=series[0];const auto& rail=*r.other;const double v=rail_volts(rail.name,policy).value_or(0);
        if(zeners.empty()) {
            const auto bots=select(idx.on(en->name),ground);double ceiling;std::string topo;
            if(!bots.empty()){const auto& b=bots[0];ceiling=divide(21.0*b.value,r.value+b.value);topo="divider "+resistor_description(r)+"/"+resistor_description(b);}
            else{ceiling=21.0-network.ihys_a*r.value;topo="series "+resistor_description(r)+" only (no shunt)";}
            out.checks.push_back({"EN clamp ceiling ("+reg.ref+")",sheet,"en_clamp",rail.name+"="+g(v)+"V EN strap "+topo+", NO clamp zener: EN at VIN=21.0V must stay <= the EN recommended-max "+g(network.recommended_max_v)+"V ("+fact->label+" has NO internal EN clamp — "+network.cite+"; PWR-1)",ceiling,"V",{},network.recommended_max_v,"analytic",{},{}});continue;
        }
        const auto& [zref,zval]=zeners[0];
        const auto* zener=part_fact(policy.zeners,zval);
        if(!zener)throw ModelCheckError("SPICE unverified: "+sheet+":"+zref+" zener "+zval+" has no modelled Vz — EN clamp not checked");
        auto en_at=[&](double vin,double test){const double knee=test-zener->izt_a*zener->zzt_ohm,open=vin-network.ihys_a*r.value;if(open<=knee)return open;
            const double iz=divide(vin-test+zener->izt_a*zener->zzt_ohm-r.value*network.ihys_a,r.value+zener->zzt_ohm);return test+(iz-zener->izt_a)*zener->zzt_ohm;};
        const double turnon=std::min(en_at(4.75,zener->vz_min_v),en_at(4.75,zener->vz_max_v)),ceiling=en_at(21.0,zener->vz_max_v);
        const auto pre=rail.name+"="+g(v)+"V -["+resistor_description(r)+"]- EN, "+zref+"="+zval+" zener->GND: EN at VIN=";
        out.checks.push_back({"EN clamp turn-on ("+reg.ref+")",sheet,"en_clamp",pre+"4.75V (5V contract low) must exceed enable+margin 1.5V (threshold 1.21V typ, "+network.cite+") so the always-on buck is sure to start",turnon,"V",network.threshold_v,{},"analytic",{},{}});
        out.checks.push_back({"EN clamp ceiling ("+reg.ref+")",sheet,"en_clamp",pre+"21.0V (20V+5%) worst-case (Vz 5.355V) must stay <= the EN recommended-max 5.5V (no internal clamp, I_hys 1.55uA only — "+network.cite+")",ceiling,"V",{},network.recommended_max_v,"analytic",{},{}});
    }
}
void boot0(const std::string& sheet,const SpiceIndex& idx,SpiceResult& out) {
    if(std::none_of(idx.c.nets.begin(),idx.c.nets.end(),[](const auto& n){return n.name=="BOOT0_SET";}))return;
    const auto rs=select(idx.on("BOOT0_SET"),power);if(rs.empty())return;const auto& r=rs[0];
    out.checks.push_back({"BOOT0 strap VIH",sheet,"divider","DIP closed: 3.3 V through "+resistor_description(r)+" vs the SoM 1k5 pull-down (contract) -> must exceed STM32 VIH = 0.7*VDD = "+f(stm32_vih,2)+" V",
        divide(stm32_vdd*1500,1500+r.value),"V",stm32_vih,stm32_vdd,"analytic",{},{}});
}
std::string reported_value(const SpiceCheck& check){
    const auto compact=g(check.value);
    // Do not print a rejected voltage as exactly equal to its stated limit.
    if((check.lo&&check.value<*check.lo&&compact==g(*check.lo))||
       (check.hi&&check.value>*check.hi&&compact==g(*check.hi)))return fmt(check.value,17);
    return compact;
}
}  // namespace

bool SpiceCheck::ok() const {
    if(!std::isfinite(value)||(lo&&!std::isfinite(*lo))||(hi&&!std::isfinite(*hi))||
       (spice_value&&!std::isfinite(*spice_value))||(lo&&hi&&*lo>*hi))return false;
    if(lo&&value<*lo-1e-9)return false;if(hi&&value>*hi+1e-9)return false;
    if(spice_value&&std::abs(*spice_value-value)>0.01*std::abs(value))return false;return true;
}
std::vector<std::string> SpiceResult::errors() const {
    auto out=unverified;
    if(checks.empty())out.push_back("No supported analytic checks were extracted; electrical behavior is unverified.");
    for(const auto& c:checks)if(!c.ok())out.push_back(c.sheet+":"+c.name+" = "+reported_value(c)+" "+c.unit+" outside ["+(c.lo?g(*c.lo):"")+" .. "+(c.hi?g(*c.hi):"")+"] "+c.unit+" — "+c.detail+(c.spice_value?"; ngspice="+g(*c.spice_value):""));return out;
}
bool SpiceResult::ok() const{return unverified.empty()&&!checks.empty()&&std::all_of(checks.begin(),checks.end(),[](const auto& c){return c.ok();});}
SpiceResult extract_spice_checks(const std::vector<ProjectCircuit>& sheets,const PowerPolicy& policy,const SheetRoles& roles) {
    SpiceResult out;std::map<std::string,std::set<std::string>> extracted_named;
    for(const auto& sheet:sheets) {
        const SpiceIndex index(sheet.circuit);const SubsystemChecks& stated=sheet_role(roles,sheet.name).checks;
        require_stated_nets(sheet,stated);
        // The shared pure detection stage does not run unrelated load/thermal
        // analysis or alter the original spice extraction's failure boundary.
        auto_dividers(sheet.name,index,out,policy,stated,extracted_named[sheet.name]);rc_networks(sheet.name,index,out);led_boost_iset(sheet.name,index,out,policy,stated);
        const auto detected=detect_power_regulators({sheet},policy);
        for(const auto& error:detected.errors)out.unverified.push_back("SPICE unverified: regulator detection: "+error);
        buck_fb(sheet.name,index,detected.regs,out,policy);en_clamp(sheet.name,index,detected.regs,out,policy);boot0(sheet.name,index,out);
    }
    for(const auto& sheet:sheets) {
        std::set<std::string> nets;for(const auto& n:sheet.circuit.nets)nets.insert(n.name);
        for(const auto& stated:sheet_role(roles,sheet.name).checks.dividers)
            if(!extracted_named[sheet.name].count(stated.net)&&nets.count(stated.net))
                throw ModelCheckError("required divider "+stated.net+": topology could not be extracted");
    }return out;
}
std::string spice_report(const SpiceResult& r,bool present) {
    std::vector<std::string> lines{"schgen spice / analytic spot-check gate",std::string(64,'='),"","engine: "+r.engine};
    if(!present)lines.push_back("ngspice: NOT INSTALLED (brew install ngspice) — the closed-form analytic layer IS the gate; every check below is an exact linear-network solution, not an approximation. ngspice adds an independent recompute when present.");
    lines.push_back("");lines.push_back("checks ("+std::to_string(r.checks.size())+"):");
    for(const auto& c:r.checks){lines.push_back("  ["+std::string(c.ok()?"PASS":"FAIL")+"] "+c.sheet+": "+c.name+" = "+reported_value(c)+" "+c.unit+" (limits "+(c.lo?g(*c.lo):"")+" .. "+(c.hi?g(*c.hi):"")+" "+c.unit+"; "+c.engine+")"+(c.spice_value?"  ngspice="+g(*c.spice_value):""));lines.push_back("         "+c.detail);}
    if(!r.notes.empty()){lines.push_back("");for(const auto& n:r.notes)lines.push_back("  "+n);}
    lines.push_back("");const auto errors=r.errors();
    if(errors.empty())lines.push_back("errors: none");else{lines.push_back("ERRORS ("+std::to_string(errors.size())+"):");for(const auto& e:errors)lines.push_back("  ERROR: "+e);}
    const bool failed=std::any_of(r.checks.begin(),r.checks.end(),[](const auto& c){return !c.ok();});
    lines.push_back("");lines.push_back("SPICE GATE: "+std::string(failed?"FAIL":r.checks.empty()||!r.unverified.empty()?"UNVERIFIED":"PASS")+" ("+std::to_string(r.checks.size())+" checks)");return join(lines);
}
JsonNode spice_result_json(const SpiceResult& r) {
    auto checks=arr();for(const auto& c:r.checks)checks.array_value.push_back(obj({{"name",j(c.name)},{"sheet",j(c.sheet)},{"kind",j(c.kind)},{"detail",j(c.detail)},{"value",j(c.value)},{"unit",j(c.unit)},{"lo",opt(c.lo)},{"hi",opt(c.hi)},{"engine",j(c.engine)},{"spice_value",opt(c.spice_value)},{"ok",j(c.ok())}}));
    auto out=obj({{"checks",checks},{"notes",strings(r.notes)},{"engine",j(r.engine)},{"errors",strings(r.errors())},{"ok",j(r.ok())},{"n_checks",j(double(r.checks.size()))}});
    if(!r.unverified.empty())out.object_value.emplace_back("unverified",strings(r.unverified));
    return out;
}
}  // namespace schgen
