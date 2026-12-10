#include "board_pipeline_internal.hpp"
#include "precision_receipt.hpp"
#include "schgen/native_render.hpp"
#include "schgen/symbol_law.hpp"
#include "schgen/diagram.hpp"
#include "schgen/constraints.hpp"
#include "schgen/authoring_gates.hpp"
#include "schgen/named_constant.hpp"
#include "schgen/project_authoring.hpp"
#include <array>
#include <cstdlib>
#include <atomic>
#include <exception>
#include <future>
#include <thread>
#include <unistd.h>

namespace schgen::board_pipeline_detail {
namespace {
constexpr NamedConstant schematic_build_workers{
    "schematic_build_workers", 8, "threads", "policy",
    "maximum worker threads executing parallel per-sheet schematic placement, routing, and emission"};
[[maybe_unused]] constexpr std::array board_pipeline_schematic_registry{schematic_build_workers};
struct Scratch {
    fs::path path;
    Scratch(){auto name=(fs::temp_directory_path()/"schgen_board_pipeline_XXXXXX").string();if(!::mkdtemp(name.data()))throw ProjectError("cannot create board pipeline scratch");path=name;}
    ~Scratch(){std::error_code e;fs::remove_all(path,e);}
};
std::string sheet_pages_report(const CircuitSheetIr& sheet,const SchematicPages& split){
    std::vector<std::string> sizes;for(const auto& blob:split.blobs)sizes.push_back(std::to_string(blob.size()));
    std::string out=sheet.name+": congested on one page; "+std::to_string(split.blobs.size())+" signal blobs of "+join(sizes)+" parts drawn on "+
        std::to_string(split.pages.size())+(split.paged()?" pages":" page")+", cut only along power, ground and port nets";
    std::map<std::string,std::set<std::string>> net_pages;
    for(std::size_t k=0;k<split.pages.size();++k){
        const auto& page=split.pages[k].circuit;
        std::vector<std::string> refs;for(const auto& part:page.parts)refs.push_back(part.ref);
        const auto blobs=split.page_blobs.at(k).size();
        out+="\n  "+page.name+": "+std::to_string(refs.size())+" parts in "+std::to_string(blobs)+(blobs==1?" blob [":" blobs [")+join(refs)+"]";
        for(const auto& net:page.nets)net_pages[net.name].insert(page.name);
    }
    std::vector<std::string> shared;for(const auto& [net,pages]:net_pages)if(pages.size()>1)shared.push_back(net);
    if(!shared.empty())out+="\n  nets across pages: "+join(shared);
    return out;
}
}
void schematic_stage(Context& c){
    c.attempt("subsystem_structure",[&]{const auto r=check_subsystem_structure(c.paths.repository_root/"subsystems",native_subsystem_factories(make_authoring_context(c.paths.repository_root)),AuthoringPackageMode::native_assets);
        c.report("subsystem_structure.txt",r.summary());c.gate("subsystem_structure",r.ok(),r.summary());});
    c.attempt("carrier_structure",[&]{if(!c.authored)throw ProjectError("actual native authoring snapshot unavailable");
        const auto r=check_carrier_structure(c.out/"subsystems",c.paths.repository_root/"subsystems",c.authored->factories,AuthoringPackageMode::native_assets);
        c.report("carrier_structure.txt",r.summary());c.gate("carrier_structure",r.ok(),r.summary());});
    const auto project_name=load_project_config(c.paths).name;
    std::vector<BoardSheetInput> inputs;std::vector<std::string> cc_reports,sheet_reports;
    bool cc_ok=true,sheet_ok=true,render_ok=true;
    Scratch scratch;
    struct SheetCheck {
        CircuitSheetIr circuit;
        fs::path schematic;
        std::string paper,visual;
        std::size_t report_index=0;
        bool visual_ok=false,ok=false,render_ok=true;
    };
    std::vector<SheetCheck> checks;
    std::size_t placed=0;
    auto sheets_timing=c.timed("sheet_prepare_other");
    for(const auto& sc:c.circuits){
        for(const auto& part:sc.circuit.parts){
            try{(void)c.library.get(part.lib_id);}
            catch(const std::bad_alloc&){throw;}
            catch(const std::exception&){}
        }
    }
    struct SheetBuildResult {
        bool placed=false;
        bool electrical_ok=true;
        bool cc_ok=true;
        bool failed=false;
        bool has_counts=false;
        QuantizationCounts counts;
        std::string electrical_report,error_text,pages_report;
        std::vector<std::string> cc_reports,rescued,drawn;
        std::vector<SheetCheck> checks;
        std::vector<BoardSheetInput> inputs;
    };
    std::vector<SheetBuildResult> build_results(c.circuits.size());
    {
        auto build_timing=c.timed("sheet_place_route_with_internal_checks");
        std::atomic<std::size_t> build_next{0};
        const std::size_t hw=std::max<std::size_t>(1,std::thread::hardware_concurrency());
        const std::size_t cap=static_cast<std::size_t>(schematic_build_workers.value);
        const std::size_t worker_limit=c.options.netlist_workers
            ? std::min(c.options.netlist_workers,cap)
            : std::min(hw,cap);
        const std::size_t worker_count=std::min(c.circuits.size(),std::max<std::size_t>(1,worker_limit));
        std::vector<std::future<void>> build_workers;
        build_workers.reserve(worker_count);
        for(std::size_t w=0;w<worker_count;++w){
            build_workers.push_back(std::async(std::launch::async,[&]{
                SymbolLibrary local_lib=c.library;
                const auto local_resolve=[&](const std::string& id)->const SymbolDef&{return local_lib.get(id);};
                for(;;){
                    const auto idx=build_next.fetch_add(1);
                    if(idx>=c.circuits.size())return;
                    const auto& sc=c.circuits[idx];
                    auto& res=build_results[idx];
                    try{
                        const auto electrical=check_circuit_electrical(sc.circuit,local_lib);
                        if(!electrical.ok()){
                            res.electrical_ok=false;
                            res.electrical_report=sc.name+": "+electrical.summary();
                            continue;
                        }
                        auto split=with_precision_receipt([&](QuantizationCounts& counts){
                            SchematicSpacing refined_spacing;
                            refined_spacing.refine=true;
                            try{return place_schematic_pages(sc.circuit,local_lib,refined_spacing,placement_attempts,&counts);}
                            catch(const SchematicPlaceError&){return place_schematic_pages(sc.circuit,local_lib,{},placement_attempts,&counts);}
                        },[&](const QuantizationCounts& counts){
                            res.has_counts=true;
                            res.counts=counts;
                        });
                        const auto band=std::find_if(c.index.begin(),c.index.end(),[&](const auto& x){return x.first==sc.name;});
                        if(band==c.index.end())throw ProjectError("missing stable reference band "+sc.name);
                        const auto page_of=split.paged()?std::optional<std::string>(sc.name):std::nullopt;
                        for(auto& page:split.pages){
                            const auto& name=page.circuit.name;
                            if(page.rescue.used())res.rescued.push_back(page.rescue.summary(name));
                            const auto cc=check_board_sheet_cc(page.circuit,page.placement,page.routed,local_resolve);
                            res.cc_ok=res.cc_ok&&cc.ok();
                            res.cc_reports.push_back(cc.summary());
                            SchematicDesign d;d.circuit=page.circuit;const auto& p=page.placement;
                            d.parts=p.parts;d.powers=p.powers;d.hlabels=p.hlabels;d.llabels=p.llabels;d.no_connects=p.no_connects;d.paper=p.paper;
                            apply_schematic_route(d,page.routed);
                            const auto sch=scratch.path/(name+".kicad_sch");
                            publish_text(sch,emit_schematic(d,local_resolve,{"","","",project_name}).text);
                            publish_text(sch.parent_path()/(name+".kicad_pro"),board_project_json(parse_json_text("{}"),name));
                            const auto vis=check_visual_geometry(page.geometry);
                            res.checks.push_back({page.circuit,sch,p.paper,vis.summary(),0,vis.ok});
                            res.drawn.push_back(name);
                            res.inputs.push_back({page.circuit,band->second,BoardPreparedSheet{std::move(page.placement),std::move(page.routed)},page_of});
                        }
                        if(!split.blobs.empty())res.pages_report=sheet_pages_report(sc.circuit,split);
                        res.placed=true;
                    }catch(const std::bad_alloc&){
                        throw;
                    }catch(const std::exception& e){
                        res.failed=true;
                        res.error_text=sc.name+": place/route/gate FAIL: "+e.what();
                    }
                }
            }));
        }
        std::exception_ptr fatal;
        for(auto& worker:build_workers){
            try{worker.get();}
            catch(...){if(!fatal)fatal=std::current_exception();}
        }
        build_timing.finish();
        if(fatal)std::rethrow_exception(fatal);
    }
    for(std::size_t idx=0;idx<c.circuits.size();++idx){
        const auto& sc=c.circuits[idx];
        auto& res=build_results[idx];
        if(res.has_counts){
            c.inbox.merge_once("schematic/"+sc.name+"/grid",NativeAccountingBatch{native_counter_batch(res.counts),{}});
        }
        if(!res.electrical_ok){
            sheet_ok=false;
            sheet_reports.push_back(std::move(res.electrical_report));
            continue;
        }
        if(res.failed){
            sheet_ok=false;
            cc_ok=false;
            sheet_reports.push_back(std::move(res.error_text));
            continue;
        }
        cc_ok=cc_ok&&res.cc_ok;
        cc_reports.insert(cc_reports.end(),
                          std::make_move_iterator(res.cc_reports.begin()),
                          std::make_move_iterator(res.cc_reports.end()));
        if(!res.pages_report.empty())sheet_reports.push_back(std::move(res.pages_report));
        sheet_reports.insert(sheet_reports.end(),
                             std::make_move_iterator(res.rescued.begin()),
                             std::make_move_iterator(res.rescued.end()));
        for(auto& check:res.checks){
            check.report_index=sheet_reports.size();
            sheet_reports.emplace_back();
            checks.push_back(std::move(check));
        }
        for(auto& in:res.inputs)inputs.push_back(std::move(in));
        c.pages[sc.name]=std::move(res.drawn);
        if(res.placed)++placed;
    }
    // Only external checks/rasterization run concurrently. Authoring, mutable
    // symbol caches, placement and emission above retain their ordered owner.
    // Each job owns its report slot and unique files; reductions remain ordered.
    auto external_timing=c.timed("sheet_parallel_checks_and_render_wall");
    std::atomic<std::size_t> next{0};
    const auto requested=c.options.netlist_workers?c.options.netlist_workers:
        std::min<std::size_t>(static_cast<std::size_t>(schematic_build_workers.value),
                              std::max<std::size_t>(1,std::thread::hardware_concurrency()));
    std::vector<std::future<void>> workers;
    for(std::size_t worker=0;worker<std::min(requested,checks.size());++worker)
        workers.push_back(std::async(std::launch::async,[&]{
            for(;;){
                const auto index=next.fetch_add(1);if(index>=checks.size())return;
                auto& job=checks[index];const auto& name=job.circuit.name;
                auto& report=sheet_reports[job.report_index];
                try{
                    const auto net=check_netlist(job.circuit,job.schematic,c.options.extraction);
                    const auto erc=run_kicad_erc(job.schematic,c.options.extraction);
                    c.report(name+".erc.rpt",strip_board_report_timestamp(erc.report.empty()?erc.stderr_text:erc.report));
                    job.ok=net.ok&&erc.exit_code==0&&job.visual_ok;
                    report=name+": netlist="+(net.ok?"PASS":"FAIL")+" erc="+(erc.exit_code==0?"PASS":"FAIL")+
                        " visual="+(job.visual_ok?"PASS":"FAIL")+" paper="+job.paper+"\n"+net.summary()+"\n"+job.visual;
                    if(!c.options.no_render)try{
                        NativeRenderOptions ro;ro.kicad_cli=c.options.extraction.kicad_cli;
                        render_sheet_to_png(job.schematic,c.renders/(name+".png"),300,ro);
                    }catch(const std::bad_alloc&){throw;}catch(const std::exception& e){
                        job.render_ok=false;report+="\n"+name+": render FAILED: "+e.what();
                    }
                }catch(const std::bad_alloc&){throw;}catch(const std::exception& e){
                    job.ok=false;report=name+": emitted sheet checks FAIL: "+e.what();
                }
            }
        }));
    for(auto& worker:workers)worker.get();
    external_timing.finish();
    if(!c.options.no_render)remove_stale_sheet_pages(c.renders,".png",c.pages);
    remove_stale_sheet_pages(c.reports,".erc.rpt",c.pages);
    for(const auto& job:checks){sheet_ok=sheet_ok&&job.ok;render_ok=render_ok&&job.render_ok;}
    sheets_timing.finish();
    c.gate("sheet_gates",sheet_ok&&placed==c.circuits.size(),join(sheet_reports,"\n"));
    c.status("sheet_render",c.options.no_render?BoardGateStatus::skipped:render_ok?BoardGateStatus::passed:BoardGateStatus::failed,c.options.no_render?"--no-render":"per-sheet native PDF rasterization");
    c.report("cc_gate.txt",join(cc_reports,"\n"));c.gate("cc",cc_ok&&placed==c.circuits.size(),join(cc_reports,"\n"));
    c.attempt("symbol_law",[&]{const auto r=check_symbol_law(c.sheets,c.library);c.report("symbol_law.txt",r.summary());c.gate("symbol_law",r.ok(),r.summary());});
    c.attempt("link",[&]{c.som=load_som_interface(c.paths.som_interface_file);c.link=link_sheets(c.sheets,sheet_module_connectors(c.require_roles()),parse_json_file(c.paths.som_interface_file.string()),parse_json_file((c.paths.project_root/"som_mapping.json").string()), c.paths.module.do_not_load_straps);
        c.report("link_report.txt",c.link->report());c.gate("link",c.link->ok(),c.link->report());});
    c.attempt("constraints",[&]{write_layout_constraints(c.circuits,c.paths.project_root/"research/si_spec.json",c.manufacturing);c.gate("constraints",true,"layout rules and net-class CSV published");});
    c.attempt("diagram",[&]{if(!c.link)throw ProjectError("link result unavailable");write_block_diagram(*c.link,link_som_nets_from_json(parse_json_file(c.paths.som_interface_file.string())),c.docs/"block_diagram.svg");c.gate("diagram",true,"block diagram published");});
    c.attempt("board_schematic",[&]{if(inputs.empty())throw ProjectError("no prepared sheets");
        BoardSchematicOptions o;o.project_name=project_name;o.root_name=c.paths.file_stem;o.sheet_subdir="schematic";o.reports_dir=c.reports;o.extraction=c.options.extraction;o.netlist_workers=c.options.netlist_workers;
        c.schematic=with_precision_receipt([&](QuantizationCounts& counts){
            o.counts=&counts;
            return build_board_schematic(inputs,c.library,c.out,o);
        },[&](const QuantizationCounts& counts){
            c.inbox.merge_once("schematic/hierarchy/grid",NativeAccountingBatch{native_counter_batch(counts),{}});
        });
        c.gate("board_schematic",c.schematic->ok()&&placed==c.circuits.size(),c.schematic->report);
        c.gate("root_erc",c.schematic->board.erc_ran&&c.schematic->board.erc_exit_code==0,"root ERC informational; see board.erc.rpt");
        JsonNode bands;bands.kind=JsonKind::Object;for(const auto& [name,band]:c.index)bands.object_value.emplace_back(name,number(band));
        publish_text(c.out/"sheet_index.json",json(bands)+"\n");});
}
}
