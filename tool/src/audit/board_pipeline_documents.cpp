#include "board_pipeline_internal.hpp"
#include "schgen/board_files.hpp"
#include "schgen/gallery.hpp"
#include "schgen/i2c_inventory.hpp"
#include "schgen/connector_pinout.hpp"
#include "schgen/rated_bom.hpp"
#include "schgen/native_render.hpp"
#include "schgen/model3d.hpp"
#include "schgen/sheet_roles.hpp"
#include "schgen/assembly_facts.hpp"
#include "schgen/assembly_parts.hpp"
#include "schgen/fabricator.hpp"
#include "schgen/order_files.hpp"
#include <mutex>
#include <sys/stat.h>

namespace schgen::board_pipeline_detail {
namespace {
fs::path resolved_render_pcb(const Context& c) {
    const auto filename = board_file_name(c.paths.file_stem, BoardFileKind::Pcb);
    const auto routed = c.out / "routed" / filename;
    return fs::is_regular_file(routed) ? routed : (c.out / filename);
}
std::string file_stat_stamp(const fs::path& path) {
    struct stat st{};
    if (::stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) return {};
#ifdef __APPLE__
    const auto sec = static_cast<std::int64_t>(st.st_mtimespec.tv_sec);
    const auto nsec = static_cast<std::int64_t>(st.st_mtimespec.tv_nsec);
#else
    const auto sec = static_cast<std::int64_t>(st.st_mtim.tv_sec);
    const auto nsec = static_cast<std::int64_t>(st.st_mtim.tv_nsec);
#endif
    return std::to_string(static_cast<std::int64_t>(st.st_size)) + ":" + std::to_string(sec) + ":" + std::to_string(nsec);
}
std::string som_xml_cache_key(const fs::path& som_schematic, const SomExtractOptions& options) {
    const std::string root_stamp = file_stat_stamp(som_schematic);
    if (root_stamp.empty()) return {};
    std::error_code ec;
    const fs::path canonical = fs::weakly_canonical(som_schematic, ec);
    const fs::path base = ec ? som_schematic : canonical;
    std::string key = options.kicad_cli + "\n" + base.string() + "\n" + root_stamp;
    const fs::path parent = base.parent_path();
    if (!parent.empty() && fs::is_directory(parent, ec) && !ec) {
        std::vector<std::string> entries;
        for (const auto& entry : fs::directory_iterator(parent, ec)) {
            if (ec) break;
            if (entry.path().extension() == ".kicad_sch") {
                entries.push_back(entry.path().filename().string() + "=" + file_stat_stamp(entry.path()));
            }
        }
        std::sort(entries.begin(), entries.end());
        for (const auto& item : entries) {
            key += "\n";
            key += item;
        }
    }
    return key;
}
std::string cached_som_netlist_xml(const fs::path& som_schematic, const SomExtractOptions& options) {
    struct SomXmlCache {
        std::mutex mu;
        std::string key;
        std::string xml;
    };
    static SomXmlCache cache;
    const std::string key = som_xml_cache_key(som_schematic, options);
    if (!key.empty()) {
        std::lock_guard<std::mutex> lock(cache.mu);
        if (cache.key == key && !cache.xml.empty()) return cache.xml;
    }
    std::string xml = export_kicad_netlist_xml(som_schematic, options);
    if (!key.empty()) {
        std::lock_guard<std::mutex> lock(cache.mu);
        cache.key = key;
        cache.xml = xml;
    }
    return xml;
}
}
void golden_stage(Context& c){
    c.attempt("golden",[&]{
        if(c.options.no_render){
            const std::string reason="--no-render: no current-run visual comparison; existing images and baseline left unchanged";
            c.report("golden.txt","SKIP: "+reason);
            c.status("golden",BoardGateStatus::skipped,reason);return;
        }
        const auto r=check_board_golden(c.renders,c.options.bless,(c.paths.output_root.empty()?c.paths.project_root:c.paths.output_root)/"renders/golden.json");
        c.report("golden.txt",r.summary());c.gate("golden",r.match,r.summary());
    });
}
void manifest_stage(Context& c){
    c.attempt("manifest",[&]{if(!c.power||!c.testpoints)throw ProjectError("power/coverage facts unavailable");
        check_i2c_address_collisions(c.circuits);
        ManufacturingManifestInput in;in.file_stem=c.paths.file_stem;in.sheets=c.circuits;in.power=*c.power;
        if(!c.controller)throw ProjectError("controller pin map unavailable; the module_pin_map stage did not complete");in.stm32=*c.controller;in.xdc=c.xdc;
        in.coverage={c.testpoints->covered(),c.testpoints->required.size(),c.testpoints->waived.size()};
        if(c.xdc)in.device=c.xdc->device;run_manufacturing_manifest(in,c.out,c.out/"manifest.json",c.require_power_policy());
        c.manifest_input=std::move(in);
        c.gate("manifest",true,"artifacts hashed after SI; final reports rehashed at publication");});
}
void early_document_stages(Context& c){
    c.attempt("xdc",[&]{if(!c.som)throw ProjectError("module interface unavailable; the link stage did not run");
        const auto refs=som_interface_refs(*c.som);
        const auto xml=cached_som_netlist_xml(c.paths.som_schematic,c.options.extraction);
        const auto live=parse_som_zynq_xml(xml,c.paths.som_schematic.string(),c.paths.module.fpga_ref,refs);c.fpga_live=live;
        XdcInput raw;raw.refs=refs;raw.pins_file=board_file_name(c.paths.file_stem,BoardFileKind::PinConstraints);apply_som_to_xdc(raw,live);
        const auto xi=load_project_xdc_input(c.paths.repository_root,c.paths.project_root,c.sheets,raw,c.paths.som_schematic,c.paths.som_interface_file);
        const auto xo=generate_xdc(xi);publish_text(c.out/"fpga"/xi.pins_file,xo.text);c.xdc_pins=xo.entries;
        ManufacturingXdc manifest;manifest.count=xo.entries.size();manifest.device=xi.device;
        std::set<int> banks;for(const auto& pin:xo.entries)banks.insert(std::stoi(pin.bank));manifest.banks.assign(banks.begin(),banks.end());c.xdc=manifest;
        c.gate("xdc",true,join(xo.checks,"\n"));});
    c.attempt("power_sequence",[&]{if(!c.power||!c.link)throw ProjectError("power or link result unavailable");const auto rail=module_supply_rail(c.paths.module.draw,c.link->mapping);publish_text(c.docs/"power_sequence.svg",render_power_sequence_svg(build_power_sequence(c.circuits,*c.power,rail,c.require_power_policy()),load_project_config(c.paths).name,c.power->ok(),c.require_power_policy()));c.gate("power_sequence",true,"power sequence published");});
    c.attempt("model3d",[&]{const auto r=run_model3d(c.paths.parts_dir,c.paths.project_root,c.reports,c.options.model_directory.empty()?default_model3d_directory():c.options.model_directory);c.gate("model3d",r.ok,r.report());});
    c.attempt("i2c_bus_map",[&]{const PartFacts& facts=default_part_facts();const auto inventory=build_i2c_inventory(c.circuits,facts);
        publish_text(c.reports/"i2c_bus_map.txt",inventory.text());
        auto errors=verify_i2c_inventory(inventory,c.circuits,facts);for(const auto& collision:i2c_address_collisions(inventory))errors.push_back(collision);
        c.gate("i2c_bus_map",errors.empty(),std::to_string(inventory.devices.size())+" devices on "+std::to_string(inventory.buses.size())+" buses; "+std::to_string(inventory.bridges.size())+" bridged lines; "+std::to_string(inventory.pullups.size())+" pull-ups"+(errors.empty()?"":"; "+join(errors,"; ")));});
    c.attempt("module_pin_map",[&]{if(!c.som||!c.link||!c.fpga_live||!c.xdc)throw ProjectError("module interface, link or constraints result unavailable");
        const auto xml=cached_som_netlist_xml(c.paths.som_schematic,c.options.extraction);
        c.controller=stm32_pin_map(parse_som_zynq_xml(xml,c.paths.som_schematic.string(),c.paths.module.controller_ref,som_interface_refs(*c.som)),*c.som);
        const auto module_sheets=sheet_module_connectors(c.require_roles());
        const ModulePinInputs inputs{*c.som,c.link->mapping,c.sheets,module_sheets,*c.fpga_live,*c.controller};
        const auto map=build_module_pin_map(inputs);publish_text(c.reports/"module_pin_map.txt",map.text());
        const auto errors=verify_module_pin_map(map,inputs,c.xdc_pins);
        const auto open=std::count_if(map.rows.begin(),map.rows.end(),[](const ModulePinRow& row){return row.board_net==module_pin_map_empty_cell;});
        c.gate("module_pin_map",errors.empty(),std::to_string(map.rows.size())+" pins on "+std::to_string(c.som->connectors.size())+" connectors; "+std::to_string(open)+" without a board net"+(errors.empty()?"":"; "+join(errors,"; ")));});
    c.attempt("connector_pinout",[&]{const PartFacts& facts=default_part_facts();const auto pinout=build_connector_pinout(c.sheets,c.index,facts);
        publish_text(c.reports/"connector_pinout.txt",pinout.text());
        const auto errors=verify_connector_pinout(pinout,c.sheets,c.index,facts);
        std::set<std::string> connectors,guards;size_t open=0;
        for(const auto& row:pinout.rows){connectors.insert(row.sheet+"\t"+row.ref);open+=row.net==connector_pinout_empty_cell;for(const auto& guard:row.protectors)guards.insert(guard.board_ref);}
        c.gate("connector_pinout",errors.empty(),std::to_string(pinout.rows.size())+" pins on "+std::to_string(connectors.size())+" connectors; "+std::to_string(open)+" unconnected; "+std::to_string(guards.size())+" protecting parts shown"+(errors.empty()?"":"; "+join(errors,"; ")));});
    c.attempt("assembly_codes",[&]{const auto& selection=board_fabrication();const auto facts=load_assembly_facts_in(c.paths.parts_dir);
        OrderFiles listed;listed.lines=order_lines(c.sheets,c.index);for(const auto& line:listed.lines)listed.placed.insert(line.refs.begin(),line.refs.end());
        const auto parts=check_assembly_parts(c.sheets,listed,facts,default_part_facts(),selection.config.build_count);
        c.report("assembly_codes.txt",parts.report());c.gate("assembly_codes",parts.ok(),parts.summary());});
    c.attempt("bom_ratings",[&]{if(!c.parts)throw ProjectError("part rule result unavailable; the part_rules stage did not complete");
        const auto bom=generate_bom(c.sheets,true);const PartRatingsTable& ratings=default_part_ratings();
        const auto report=build_rated_bom(bom,ratings,*c.parts);publish_text(c.reports/"bom_ratings.txt",report.text());
        const auto errors=verify_rated_bom(report,bom,ratings,*c.parts);
        c.gate("bom_ratings",errors.empty(),std::to_string(report.lines.size())+" lines; "+std::to_string(report.checks())+" checks of "+std::to_string(c.parts->checked)+" evaluated; "+std::to_string(report.fails())+" failing of "+std::to_string(c.parts->findings.size())+" findings; "+std::to_string(report.unrated())+" unrated"+(errors.empty()?"":"; "+join(errors,"; ")));});
}
void document_stages(Context& c){
    c.attempt("floorplan",[&]{if(!c.pcb)throw ProjectError("no solved floorplan available; refusing a second geometry solve");
        write_floorplan_documents(c.pcb->placement.floorplan.documents,c.docs);c.gate("floorplan",true,"existing solved plan documents published; no additional counts");});
    c.attempt("render3d",[&]{if(c.options.no_render){c.status("render3d",BoardGateStatus::skipped,"--no-render");return;}if(!c.pcb_published)throw ProjectError("PCB unavailable");
        Render3dOptions ro;ro.kicad_cli=c.options.extraction.kicad_cli;if(!c.options.model_directory.empty())ro.model_directory=c.options.model_directory;
        ro.source_project_directory=c.paths.project_root;
        const auto r=render_board_3d(resolved_render_pcb(c),c.renders,ro);c.gate("render3d",r.ok(),r.summary());});
    c.attempt("render_layers",[&]{if(c.options.no_render){c.status("render_layers",BoardGateStatus::skipped,"--no-render");return;}if(!c.pcb_published)throw ProjectError("PCB unavailable");
        LayerRenderOptions lo;lo.kicad_cli=c.options.extraction.kicad_cli;
        const auto r=render_board_layers(resolved_render_pcb(c),c.renders/"layers",lo);c.gate("render_layers",r.ok(),r.summary());});
    c.attempt("gallery",[&]{auto paths=c.paths;const fs::path default_out=c.paths.output_root.empty()?c.paths.project_root:c.paths.output_root;paths.output_root=c.out;if(c.out!=default_out&&c.out!=c.paths.project_root){paths.root_readme=false;paths.repository_root=c.out.parent_path();}
        const auto input=load_gallery_input(paths,c.circuits,c.pages);const auto changed=write_gallery(input);c.gate("gallery",true,gallery_summary(input,changed));});
    c.attempt("si",[&]{if(!c.pcb_published)throw ProjectError("PCB emission must precede SI extension");const auto r=run_si_constraints(c.circuits,c.paths.project_root/"research/si_spec.json",c.manufacturing/board_file_name(c.paths.file_stem,BoardFileKind::DesignRules),c.manufacturing/"SI_CONSTRAINTS.md");c.report("si.txt",r.verdict.summary());c.gate("si",r.verdict.ok,r.verdict.summary());});
    manifest_stage(c);
    golden_stage(c);
    c.attempt("contract_coverage_lint",[&]{
        if(!c.pcb)throw ProjectError("authored PCB contracts unavailable for coverage lint");
        const auto policy=pcb_placement_gate_policy(c.pcb->inputs);
        const auto lint=check_board_contract_coverage(c.sheets,policy.contracts,policy.ref_maps,
                                                    c.options.enforce_coverage_lint);
        c.report("contract_coverage_lint.txt",lint.report);
        c.gate("contract_coverage_lint",lint.ok(),lint.report);
    });
}
}
