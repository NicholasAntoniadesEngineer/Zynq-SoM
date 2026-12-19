#include "board_pipeline_internal.hpp"
#include "schgen/bom.hpp"
#include "schgen/part_checks.hpp"
#include "schgen/bom_values.hpp"
#include "schgen/pin_completeness.hpp"
#include "schgen/footprint_pads.hpp"
#include "schgen/repo_paths.hpp"

namespace schgen::board_pipeline_detail {
void electrical_stages(Context& c){
    c.attempt("bom_footprints",[&]{const auto r=generate_bom(c.sheets,true);publish_text(c.manufacturing/"bom_jlc.csv",r.csv);
        c.gate("bom_footprints",r.missing_footprints.empty(),std::to_string(r.rows.size())+" line items; missing footprints: "+join(r.missing_footprints)+"; missing LCSC (advisory): "+join(r.missing_lcsc));});
    c.attempt("power_tree",[&]{const auto board=load_project_config(c.paths).name;c.power=run_power_checks(c.circuits,board,c.reports,c.docs,c.require_power_policy());c.gate("power_tree",c.power->ok(),power_report(*c.power,board,c.require_power_policy()));});
    c.attempt("rail_ampacity",[&]{if(!c.som||!c.link)throw ProjectError("SoM/link inputs unavailable");
        const auto r=analyze_rail_ampacity(c.circuits,c.require_roles(),*c.som,c.link->mapping,c.require_power_policy());c.report("rail_ampacity.txt",r.report());c.gate("rail_ampacity",r.ok(),r.report());});
    c.attempt("testpoints",[&]{c.testpoints=check_testpoint_coverage(c.sheets);c.report("testpoints.txt",c.testpoints->report());c.gate("testpoints",c.testpoints->ok(),c.testpoints->report());});
    c.attempt("design_rules",[&]{const auto r=check_design_rules(c.sheets,[&](const std::string& id)->const SymbolDef&{return c.library.get(id);});c.report("design_rules.txt",r.report());c.gate("design_rules",r.ok(),r.report());});
    c.attempt("part_rules",[&]{if(!c.power)throw ProjectError("power result unavailable");c.parts=run_part_checks(c.circuits,c.reports,c.require_power_policy(),&*c.power);const auto& r=*c.parts;c.gate("part_rules",r.ok(),part_rules_report(r));});
    c.attempt("bom_values",[&]{const auto r=run_bom_values(c.circuits,load_bom_value_catalog(repo_verify_data_dir(c.paths.repository_root)/"lcsc_values.json"),c.reports);c.gate("bom_values",r.ok,r.report());});
    c.attempt("footprint_pads",[&]{auto o=c.options.pcb.footprints;if(o.parts_dir.empty())o.parts_dir=c.paths.parts_dir;
        if(o.library_tables.empty())o.library_tables.push_back(repo_som_dir(c.paths.repository_root)/"fp-lib-table");
        if(o.kicad_footprint_root.empty())for(const auto* root:{"/Applications/KiCad/KiCad.app/Contents/SharedSupport/footprints","/usr/share/kicad/footprints","/usr/local/share/kicad/footprints"})if(fs::is_directory(root)){o.kicad_footprint_root=root;break;}
        for(const auto& [from,alias]:load_part_facts_in(o.parts_dir).footprint_aliases)o.aliases.emplace(from,alias.footprint);
        const auto r=run_footprint_pads(c.circuits,c.library,o,c.reports);c.gate("footprint_pads",r.ok,r.report());});
    c.attempt("pin_completeness",[&]{const auto r=run_pin_completeness(c.circuits,c.library,load_nc_allowlist(repo_verify_data_dir(c.paths.repository_root)/"nc_allowlist.json"),c.reports);c.gate("pin_completeness",r.ok,r.report());});
    c.attempt("spice",[&]{c.spice=run_spice_checks(c.circuits,c.reports,c.require_power_policy(),c.require_roles(),c.options.spice);c.gate("spice",c.spice->ok(),spice_report(*c.spice,ngspice_available().has_value()));});
}
}
