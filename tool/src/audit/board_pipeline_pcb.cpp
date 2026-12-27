#include "board_pipeline_internal.hpp"
#include "schgen/board_files.hpp"
#include "precision_receipt.hpp"
#include "schgen/board_policy.hpp"
#include "schgen/pcb_drc.hpp"
#include "schgen/assembly_documents.hpp"
#include "schgen/ratsnest_documents.hpp"
#include "schgen/thermal_checks.hpp"
#include "schgen/copper_debt.hpp"
#include "schgen/manufacturing_checks.hpp"
#include "schgen/process.hpp"
#include "schgen/placement_requirements.hpp"
#include "schgen/label_seats.hpp"
#include "schgen/decoupling_report.hpp"
#include "schgen/testpoint_map.hpp"
#include "schgen/order_files.hpp"
#include "schgen/assembly_parts.hpp"
#include "schgen/stackup.hpp"
#include "schgen/land_spacing.hpp"
#include "schgen/run_config.hpp"
#include "schgen/perf_config.hpp"
#include "schgen/layout_json.hpp"
#include "schgen/seed_draw.hpp"
#include "schgen/conflict_suite.hpp"
#include "schgen/json_text.hpp"
#include "schgen/route_bridge.hpp"
#include <chrono>
#include <cmath>
#include <climits>
#include <cstdlib>
#include <future>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <sstream>
#include <unistd.h>

namespace schgen {
namespace {
std::mutex board_cli_overrides_mutex;
BoardPipelineCliOverrides board_cli_overrides_state;
}
void set_board_pipeline_cli_overrides(const BoardPipelineCliOverrides& overrides) {
    std::lock_guard<std::mutex> lock(board_cli_overrides_mutex);
    board_cli_overrides_state = overrides;
}
BoardPipelineCliOverrides board_pipeline_cli_overrides() {
    std::lock_guard<std::mutex> lock(board_cli_overrides_mutex);
    return board_cli_overrides_state;
}
}

namespace schgen::board_pipeline_detail {
namespace {
inline constexpr SearchConstant axis_edges{"axis_edges",1,"search axis A1, the edge assignment of derived edge sheets"};
inline constexpr std::array layout_registry{axis_edges,layout::axis_plans,layout::axis_orders,layout::plan_skips};
inline constexpr double seconds_per_minute=60;
inline constexpr double median_half=0.5;
std::map<std::string,std::size_t> edge_choice_of(const FloorplanInput& in,std::uint64_t seed){
    std::map<std::string,std::size_t> out;
    if(!seed)return out;
    std::uint64_t index=0;
    for(const auto& [sheet,row]:floorplan_sheet_edges(in)){
        if(row.stated||row.candidates.size()<2)continue;
        const auto pick=static_cast<std::size_t>(seed_draw(seed,axis_edges.value,index++)%row.candidates.size());
        if(pick)out[sheet]=pick;
    }
    return out;
}
struct SearchAttempt {
    std::uint64_t seed=0;std::size_t order=0;std::map<std::string,std::size_t> choice;std::size_t daughter_seed=0,daughter_stride=1;layout::SearchChoice tuning;std::size_t permutation=0;std::optional<std::size_t> same_as,placed_by;
    std::string reached="-",first_finding,detail,handed;bool correct=false,promoted=false;
    std::optional<PcbPlacementResult> placement;std::optional<layout::StageResult> layout;ExecutionFailureReceipt receipt;
    double screen_area=0,area=0,long_side=0,airwire=0;std::size_t rear=0;
    std::optional<PlaneChoice> plane;
    std::string plane_failure;
};
std::string first_line(const std::string& text){const auto end=text.find('\n');return end==std::string::npos?text:text.substr(0,end);}
std::string plane_text(const PlaneChoice& plane){
    if(!plane.planned)return plane.outcome;
    std::ostringstream text;
    if(plane.ample)text<<"power seed "<<plane.power_seed<<": wide enough everywhere";
    else text<<"TOO NARROW with every power seed ("<<plane.tried<<" tried); power seed "<<plane.power_seed<<" kept, "<<plane.missing_mm<<" mm missing in all";
    return text.str();
}
bool conflict_capture_enabled(){
    const char* flag=std::getenv("SCHGEN_NO_CONFLICT_CAPTURE");
    return !flag||flag[0]=='\0'||std::string(flag)=="0";
}
std::vector<std::string> stackup_power_layer_names(){
    std::vector<std::string> out;
    for(const CopperLayer& layer:board_stackup().copper)if(layer.role==CopperRole::power)out.push_back(layer.name);
    return out;
}
void capture_layout_failure(const Context& c,std::uint64_t seed,const std::string& layout_doc,
                            const std::string& finding,const std::string& detail,
                            bool construct,bool plan,bool arrange){
    if(!conflict_capture_enabled()||layout_doc.empty())return;
    try{
        const std::string slug=repo_board_name(c.paths.project_root);
        const std::string meta=json_text::pretty(json_text::object({
            {"kind",json_text::text_value(conflict_kind_name(ConflictKind::layout))},
            {"board",json_text::text_value(slug)},
            {"layout_seed",json_text::integer(static_cast<long long>(seed))},
            {"construct",json_text::boolean(construct)},
            {"plan",json_text::boolean(plan)},
            {"arrange",json_text::boolean(arrange)},
            {"finding",json_text::text_value(finding)},
        }));
        std::map<std::string,std::string> files{{"layout.json",layout_doc}};
        if(!detail.empty())files.emplace("finding.txt",detail);
        capture_conflict_bundle(c.paths.repository_root/".conflict_captures",slug,
                                "layout_seed_"+std::to_string(seed),files,meta);
    }catch(...){}
}
void capture_power_failure(const Context& c,const BoardPcbStage& trial,const fs::path& folder,
                           std::uint64_t seed,const PlaneChoice& plane,const std::string& ready_report){
    if(!conflict_capture_enabled())return;
    try{
        const std::string slug=repo_board_name(c.paths.project_root);
        const auto& stem=trial.inputs.floorplan.project.file_stem;
        const auto policy=pcb_emit_policy(trial.inputs.floorplan.project);
        std::map<std::string,std::string> files;
        const fs::path pcb_file=folder/board_file_name(stem,BoardFileKind::Pcb);
        const fs::path pro_file=folder/board_file_name(stem,BoardFileKind::Project);
        const fs::path power_rep=folder/"reports"/"power_layer.txt";
        if(fs::is_regular_file(pcb_file))files.emplace("board.kicad_pcb",read(pcb_file));
        if(fs::is_regular_file(pro_file))files.emplace("board.kicad_pro",read(pro_file));
        files.emplace("route_setup.json",board_route_setup(trial));
        if(fs::is_regular_file(power_rep))files.emplace("power_layer.txt",read(power_rep));
        if(!ready_report.empty())files.emplace("route_ready.txt",ready_report);
        const std::string meta=json_text::pretty(json_text::object({
            {"kind",json_text::text_value(conflict_kind_name(ConflictKind::power))},
            {"board",json_text::text_value(slug)},
            {"layout_seed",json_text::integer(static_cast<long long>(seed))},
            {"power_seed",json_text::integer(static_cast<long long>(plane.power_seed))},
            {"power_layers",json_text::names(stackup_power_layer_names())},
            {"power_class",json_text::text_value(policy.power_class)},
            {"ample",json_text::boolean(plane.ample)},
            {"missing_mm",json_text::number(plane.missing_mm)},
            {"outcome",json_text::text_value(plane.outcome)},
        }));
        capture_conflict_bundle(c.paths.repository_root/".conflict_captures",slug,
                                "power_seed_"+std::to_string(seed),files,meta);
    }catch(...){}
}
void capture_routed_failures(const Context& c,const BoardPcbStage& trial,const fs::path& folder,
                             std::uint64_t seed,const Context::RoutedTrial& judged,
                             const std::optional<PlaneChoice>& plane){
    if(!conflict_capture_enabled())return;
    try{
        const std::string slug=repo_board_name(c.paths.project_root);
        const fs::path root=c.paths.repository_root/".conflict_captures";
        if(!judged.routed.ready){
            const PlaneChoice info=plane?*plane:PlaneChoice{};
            capture_power_failure(c,trial,folder,seed,info,judged.routed.ready_report);
            return;
        }
        if(!judged.routed.complete||judged.errors!=0||judged.unconnected!=0){
            std::map<std::string,std::string> files{
                {"planned.kicad_pcb",judged.board},
                {"routed.kicad_pcb",judged.routed.board_text},
                {"board.kicad_pro",judged.project},
                {"route_setup.json",judged.routed.setup_text},
                {"routing.txt",judged.routed.report},
            };
            const std::string meta=json_text::pretty(json_text::object({
                {"kind",json_text::text_value(conflict_kind_name(ConflictKind::negotiate))},
                {"board",json_text::text_value(slug)},
                {"layout_seed",json_text::integer(static_cast<long long>(seed))},
                {"complete",json_text::boolean(judged.routed.complete)},
                {"drc_errors",json_text::integer(static_cast<long long>(judged.errors))},
                {"drc_unconnected",json_text::integer(static_cast<long long>(judged.unconnected))},
                {"left",json_text::text_value(judged.routed.left)},
            }));
            capture_conflict_bundle(root,slug,"route_seed_"+std::to_string(seed),files,meta);
        }
        if(!judged.routed.dfm_ok&&!judged.routed.board_text.empty()){
            std::map<std::string,std::string> files{
                {"routed.kicad_pcb",judged.routed.board_text},
                {"board.kicad_pro",judged.project},
                {"dfm_audit.txt",judged.routed.dfm_report},
            };
            const std::string meta=json_text::pretty(json_text::object({
                {"kind",json_text::text_value(conflict_kind_name(ConflictKind::dfm))},
                {"board",json_text::text_value(slug)},
                {"layout_seed",json_text::integer(static_cast<long long>(seed))},
            }));
            capture_conflict_bundle(root,slug,"dfm_seed_"+std::to_string(seed),files,meta);
        }
    }catch(...){}
}
// Import only observations produced by this invocation, even if rendering or
// checking throws. This helper never evaluates a registered operation itself.
template<class F> auto precision_receipt(Context& c,const std::string& id,F&& run) {
    return with_precision_receipt(std::forward<F>(run),[&](const QuantizationCounts& counts){
        c.inbox.merge_once(id,NativeAccountingBatch{native_counter_batch(counts),{}});
    });
}
struct FanoutCeiling{int ceiling=0;bool stored=false;};
FanoutCeiling fanout_ceiling(const fs::path& p){if(!fs::exists(p))return {};const auto j=parse_json_file(p.string());const auto* n=object_field(j,"starved_baseline");
    if(!n||n->kind!=JsonKind::Number||!std::isfinite(n->number_value)||n->number_value<0||n->number_value>INT_MAX||std::floor(n->number_value)!=n->number_value)
        throw ProjectError(p.string()+": 'starved_baseline' is missing or is not a whole number of at least zero");
    return {static_cast<int>(n->number_value),true};}
PcbDrcResult drc(const fs::path& pcb,const std::string& executable,bool warnings,bool save_board=false){
    auto pattern=(fs::temp_directory_path()/"schgen_pipeline_drc_XXXXXX").string();if(!::mkdtemp(pattern.data()))throw ProjectError("cannot create DRC scratch");
    struct Cleanup{fs::path p;~Cleanup(){std::error_code e;fs::remove_all(p,e);}}cleanup{pattern};
    const auto report=cleanup.p/"drc.json";auto args=pcb_drc_arguments(pcb,report,warnings,save_board);args[0]=executable;
    const auto process=run_process(args,std::chrono::minutes{5});return read_pcb_drc_report(report,process);
}
}
// Internal stage entry is shared by production orchestration and its focused
// integration contract. No caller-supplied verdict or candidate-derived mapping.
void carrier_surface_requirements_stage(Context& c) {
    const std::string gate_name="placement_requirements";
    c.attempt(gate_name,[&]{
        c.report("placement_requirements_unverified.txt","UNVERIFIED: current invocation requirement checks have not completed; no prior measurements may be reused.");
        const auto scope=placement_requirements_scope(load_project_config(c.paths).raw,c.paths.project_file.string());
        if(!scope.applicable) {
            const std::string& applicability=scope.statement;
            c.report("placement_requirements_unverified.txt",applicability);
            c.report(gate_name+".txt",applicability);c.gate(gate_name,true,applicability);return;
        }
        if(!c.pcb||!c.pcb_published||!c.schematic||!c.schematic->ok())
            throw ProjectError("current PCB and successfully gated hierarchy required");
        if(c.index!=c.pcb->inputs.floorplan.sheet_index)
            throw ProjectError("placement/hierarchy reference-band drift");
        std::map<std::string,int> bands;
        for(const auto& band:c.index)
            if(!bands.emplace(band).second)throw ProjectError("duplicate hierarchy sheet band");
        // This is the independently extracted schematic netlist used to build
        // board inputs, NOT the placed model's pin map or footprint geometry.
        std::map<std::pair<std::string,std::string>,std::string> extracted;
        for(const auto& net:c.pcb->inputs.netlist)for(const auto& pin:net.second)
            if(!extracted.emplace(std::make_pair(pin.ref,pin.pin),net.first).second)
                throw ProjectError("duplicate pin in independent hierarchy extraction");
        const PcbCheckInput model(c.pcb->placement.model);
        bool hard_ok=true;std::string reports,hard_report;
        std::map<std::string,std::int64_t> bands64(bands.begin(),bands.end());
        const BoardPhysicalPackages packages=board_physical_packages(c.pcb->inputs.floorplan.sheets,bands64);
        if(c.paths.owned_groups.empty())throw ProjectError("placement requirements are applicable but the board file lists no owned_groups sheet");
        for(const auto& sheet_name:c.paths.owned_groups) {
            const auto live=std::find_if(c.circuits.begin(),c.circuits.end(),[&](const auto& s){return s.name==sheet_name;});
            if(live==c.circuits.end()||std::count_if(c.circuits.begin(),c.circuits.end(),[&](const auto& s){return s.name==sheet_name;})!=1)
                throw ProjectError("required live carrier sheet missing/duplicated: "+sheet_name);
            const auto band=bands.find(sheet_name);
            if(band==bands.end())throw ProjectError("required hierarchy band missing: "+sheet_name);
            const auto requirements=parse_placement_requirements(parse_json_file(
                (c.paths.subsystems_dir/sheet_name/"placement_requirements.json").string()));
            std::map<std::string,CatalogPart> catalog;
            // The caller holds the same native catalog open for the complete
            // board invocation, as required by author_board_pipeline_inputs.
            for(const auto& owner:requirements.owners)
                catalog.emplace(owner.second,lookup_part_catalog(owner.second));
            std::map<std::string,std::string> refs,nets;
            for(const auto& part:live->circuit.parts)
                if(!refs.emplace(part.ref,packages.ref_of(sheet_name,part.ref,board_renamed_ref(part.ref,band->second,sheet_name))).second)
                    throw ProjectError("duplicate live part: "+sheet_name+":"+part.ref);
            for(const auto& net:live->circuit.nets) {
                std::optional<std::string> name;
                for(const auto& pin:net.pins) {
                    const auto found=extracted.find({refs.at(pin.ref),pin.pin});
                    if(found==extracted.end())throw ProjectError("required pin missing from hierarchy extraction: "+sheet_name+":"+pin.ref+"."+pin.pin);
                    if(name&&*name!=found->second)throw ProjectError("live net split in hierarchy extraction: "+sheet_name+":"+net.name);
                    name=found->second;
                }
                if(!name||!nets.emplace(net.name,*name).second)throw ProjectError("empty/duplicate live net: "+sheet_name+":"+net.name);
            }
            const auto checked=check_placement_requirements(requirements,live->circuit,catalog,model,refs,nets);
            hard_ok=hard_ok&&checked.hard_requirements_met();reports+=checked.summary();
            hard_report+=sheet_name+(checked.hard_requirements_met()?": hard ownership/identity/top-switch requirements met\n":": hard requirement FAIL\n");
            for(const auto& violation:checked.violations)hard_report+="FAIL "+violation+"\n";
        }
        c.report("placement_requirements_unverified.txt",reports);
        // Only hard ownership/identity/top-face facts receive a Boolean gate.
        // Qualitative requirements are explicitly UNVERIFIED in a separate
        // report, never a PASS gate or permission to move components farther.
        hard_report+="Scope: hard ownership/pin-net/top-switch checks only. Qualitative evidence is separately UNVERIFIED in placement_requirements_unverified.txt; no movement permission added.";
        c.report(gate_name+".txt",hard_report);
        c.gate(gate_name,hard_ok,hard_report);
    });
}
void log_route_stderr(const std::string& line){
    static std::mutex route_stderr_mu;
    std::lock_guard<std::mutex> lock(route_stderr_mu);
    std::cerr<<line<<"\n"<<std::flush;
}
void publish_seed_route_setup(const fs::path& folder,const std::string& setup_text){
    if(setup_text.empty())return;
    publish_text(folder/"reports"/"route_setup.json",setup_text);
}
void save_seed_route_checkpoint(const Context::RoutedTrial& judged,const fs::path& folder,std::uint64_t seed,const std::string& pairs_ckpt={}){
    if((judged.routed.complete&&judged.errors==0&&judged.unconnected==0)||!judged.routed.ready||judged.routed.setup_text.empty()||judged.board.empty()||judged.project.empty())return;
    try{
        const fs::path ckpt_dir=folder/"routed";
        const fs::path ckpt_path=ckpt_dir/"post_first_pass.bin";
        if(fs::is_regular_file(ckpt_path))return;
        route::RunSetup setup=route::read_setup(parse_json_text(judged.routed.setup_text));
        if(setup.pairs_only)return;
        fs::create_directories(ckpt_dir);
        setup.orders=1;
        setup.order=0;
        if(!pairs_ckpt.empty())setup.checkpoint_in=pairs_ckpt;
        setup.stop_after=route::RouteStage::first_pass;
        setup.checkpoint_out=ckpt_path.string();
        ScopedRouteSeed seed_scope(seed);
        (void)route::route_board(judged.board,parse_json_text(judged.project),setup);
        log_route_stderr("[route seed="+std::to_string(seed)+"] saved checkpoint "+ckpt_path.string());
    }catch(...){}
}
std::vector<SearchAttempt> build_search_attempts(const FloorplanInput& floorplan,bool use_layout,bool arrange,std::size_t layout_seeds,std::optional<std::uint64_t> only_seed){
    std::vector<SearchAttempt> attempts;
    if(only_seed){
        SearchAttempt a;
        a.seed=*only_seed;
        a.order=0;
        a.choice=edge_choice_of(floorplan,a.seed);
        if(floorplan.project.daughter_mode&&a.choice.empty()&&use_layout&&layout_seeds>1){
            a.daughter_stride=layout_seeds;
            a.daughter_seed=static_cast<std::size_t>(a.seed%layout_seeds);
        }
        std::tie(a.tuning,a.permutation)=layout::search_choice_of(a.seed);
        if(!use_layout||!arrange)a.tuning.plan_skip=0;
        attempts.push_back(std::move(a));
        return attempts;
    }
    const std::size_t seeds=use_layout?layout_seeds:1;
    const bool daughter_diversify=floorplan.project.daughter_mode&&use_layout&&seeds>1;
    for(std::size_t k=0;k<seeds;++k){
        SearchAttempt a;a.seed=k;a.order=k;a.choice=edge_choice_of(floorplan,a.seed);
        if(daughter_diversify&&a.choice.empty()){a.daughter_stride=seeds;a.daughter_seed=k;}
        std::tie(a.tuning,a.permutation)=layout::search_choice_of(a.seed);
        if(!use_layout||!arrange)a.tuning.plan_skip=0;
        for(std::size_t j=0;j<k;++j)if(attempts[j].choice==a.choice&&attempts[j].daughter_seed==a.daughter_seed&&!attempts[j].placed_by){a.placed_by=j;break;}
        for(std::size_t j=0;j<k;++j)if(attempts[j].choice==a.choice&&attempts[j].daughter_seed==a.daughter_seed&&attempts[j].tuning.order==a.tuning.order&&
                                       attempts[j].tuning.plan_skip==a.tuning.plan_skip&&!attempts[j].same_as){a.same_as=j;break;}
        attempts.push_back(std::move(a));
    }
    return attempts;
}
const Context::RoutedTrial& route_judged(Context& c,const BoardPcbStage& stage,const fs::path& from,const fs::path& folder,std::uint64_t seed=0){
    const auto& stem=stage.inputs.floorplan.project.file_stem;
    std::string board=read(from/board_file_name(stem,BoardFileKind::Pcb)),project=read(from/board_file_name(stem,BoardFileKind::Project));
    const auto path=folder/board_file_name(stem,BoardFileKind::Pcb);
    fs::create_directories(folder);
    auto known=std::find_if(c.routed_trials.begin(),c.routed_trials.end(),[&](const Context::RoutedTrial& trial){return trial.board==board&&trial.project==project;});
    const bool fresh=known==c.routed_trials.end();
    if(fresh){
        publish_text(folder/"route_setup.json",board_route_setup(stage));
        try{
            log_route_stderr("[route seed="+std::to_string(seed)+"] start");
            ScopedRouteSeed seed_scope(seed);
            RoutedBoardFiles routed=route_board_files(stage,board,project);
            c.routed_trials.push_back({std::move(board),std::move(project),std::move(routed),0,0,false});
            known=std::prev(c.routed_trials.end());
        }catch(const std::bad_alloc&){
            throw;
        }catch(const std::exception& error){
            c.routed_trials.push_back({std::move(board),std::move(project),RoutedBoardFiles{{},error.what(),{},{},false,false,{},false,{}},0,0,true});
            throw;
        }
    }
    if(known->judged&&!known->routed.ready&&known->routed.setup_text.empty()){
        publish_text(folder/"route_setup.json",board_route_setup(stage));
        throw ProjectError(known->routed.report);
    }
    if(known->routed.ready)publish_text(path,known->routed.board_text);
    publish_text(folder/"route_setup.json",known->routed.setup_text);publish_text(folder/board_file_name(stem,BoardFileKind::Project),known->project);
    publish_text(folder/board_file_name(stem,BoardFileKind::ProjectRules),read(from/board_file_name(stem,BoardFileKind::ProjectRules)));
    if(!known->judged&&known->routed.ready){
        const auto judged=drc(path,c.options.extraction.kicad_cli,true,true);
        known->routed.board_text=read(path);
        known->errors=judged.n_errors?*judged.n_errors:judged.n_violations;known->unconnected=judged.n_unconnected;known->judged=true;
        log_route_stderr("[route seed="+std::to_string(seed)+"] KiCad DRC done ("+std::to_string(known->errors)+" errors, "+std::to_string(known->unconnected)+" unconnected)");
    }
    return *known;
}
std::string routed_cells(const Context::RoutedTrial& judged){
    if(!judged.routed.ready)return "NOT ROUTED: "+judged.routed.left+" | -";
    return (judged.routed.complete?std::string("complete"):"INCOMPLETE: "+judged.routed.left)+" | "+std::to_string(judged.errors)+" errors, "+std::to_string(judged.unconnected)+" unconnected";
}
struct RouteJob{const BoardPcbStage* stage;fs::path from;std::uint64_t seed=0;};
void route_ahead(Context& c,const std::vector<RouteJob>& jobs){
    struct Pending{const BoardPcbStage* stage;std::uint64_t seed;std::string board,project;std::optional<RoutedBoardFiles> routed;bool failed=false;std::string error;};
    std::vector<Pending> pending;
    std::size_t max_orders=1;
    for(const auto& job:jobs){
        const auto& stem=job.stage->inputs.floorplan.project.file_stem;
        Pending next{job.stage,job.seed,read(job.from/board_file_name(stem,BoardFileKind::Pcb)),read(job.from/board_file_name(stem,BoardFileKind::Project)),std::nullopt,false,{}};
        const auto same=[&](const auto& known){return known.board==next.board&&known.project==next.project;};
        if(std::any_of(c.routed_trials.begin(),c.routed_trials.end(),same)||std::any_of(pending.begin(),pending.end(),same))continue;
        max_orders=std::max<std::size_t>(max_orders,job.stage->inputs.floorplan.project.route_seeds);
        pending.push_back(std::move(next));
    }
    const std::size_t board_workers=active_perf_config().route_batch_workers_for(c.route_threads,max_orders);
    const auto run_one=[&](Pending& item){
        try{
            log_route_stderr("[route seed="+std::to_string(item.seed)+"] start");
            ScopedRouteSeed seed_scope(item.seed);
            item.routed=route_board_files(*item.stage,item.board,item.project);
        }catch(const std::bad_alloc&){throw;}
        catch(const std::exception& error){item.failed=true;item.error=error.what();}
    };
    for(std::size_t at=0;at<pending.size();at+=board_workers){
        const std::size_t end=std::min(pending.size(),at+board_workers);
        if(end-at<=1){
            run_one(pending[at]);
            continue;
        }
        std::vector<std::future<void>> running;
        for(std::size_t k=at;k<end;++k)running.push_back(std::async(std::launch::async,[&,k]{run_one(pending[k]);}));
        for(auto& run:running)run.get();
    }
    for(auto& done:pending){
        if(done.routed)c.routed_trials.push_back({std::move(done.board),std::move(done.project),std::move(*done.routed),0,0,false});
        else if(done.failed)c.routed_trials.push_back({std::move(done.board),std::move(done.project),RoutedBoardFiles{{},std::move(done.error),{},{},false,false,{},false,{}},0,0,true});
    }
}
void pcb_stages(Context& c){
    const auto pcb_path=c.out/board_file_name(c.paths.file_stem,BoardFileKind::Pcb);
    const auto report_root=c.out==c.paths.project_root?c.paths.repository_root:c.out;
    c.attempt("pcb",[&]{if(!c.schematic||!c.schematic->ok()||!c.link||!c.link->ok())throw ProjectError("current qualified schematic/valid link required; refusing incomplete or stale board inputs");
        BoardPcbStage stage;stage.circuits=c.circuits;
        stage.inputs=c.measure("pcb_input_loading_and_netlist_validation",[&]{
            const auto nets=board_circuit_netlist(extract_netlist(c.schematic->root_path,c.options.extraction),c.circuits);
            validate_board_input_connectivity(c.circuits,c.index,nets);
            return load_board_inputs(c.paths,c.circuits,c.require_roles(),*c.link,nets,c.options.pcb);});
        stage.inputs.floorplan.sheet_index=c.index;
        if(c.options.native_policy){
            const auto policy=configure_native_board_policy(c.options,c.paths,stage.inputs.floorplan);
            c.report("native_policy.txt",policy.report());
            c.gate("native_policy",policy.providers_complete(),policy.report());
        }
        const layout::DensityChoice density{stage.inputs.floorplan.project.density,sheet_densities(load_board(c.paths.project_root,c.paths.module))};
        if(!c.options.layout&&density.spaced())throw ProjectError("a density below the densest level needs the layout squeeze; set 'squeeze' in the run configuration");
        const auto run_file=c.paths.run_config?*c.paths.run_config:c.paths.repository_root/run_config_file;
        const SearchConfig search=load_run_config(run_file).search;
        const PerfConfig& perf=active_perf_config();
        const std::size_t layout_threads=perf.layout_threads_for(search.threads);
        const std::size_t total_layout_budget=perf.source_file.empty()?perf.clamp_threads(search.threads):perf.clamp_threads(perf.runtime.max_threads);
        const std::size_t power_threads=perf.power_workers_for(search.threads);
        c.route_threads=perf.route_workers_for(search.threads);
        std::mutex log_mu;
        const auto log_live=[&](const std::string& line){
            std::lock_guard<std::mutex> lock(log_mu);
            std::cout<<line<<"\n"<<std::flush;
        };
        const auto started=std::chrono::steady_clock::now();
        const auto out_of_time=[&]{return search.max_minutes&&std::chrono::duration<double>(std::chrono::steady_clock::now()-started).count()>*search.max_minutes*seconds_per_minute;};
        const auto cli_overrides=board_pipeline_cli_overrides();
        const std::optional<std::uint64_t> only_seed=c.options.only_seed?c.options.only_seed:cli_overrides.only_seed;
        const bool fast_pass=c.options.fast_pass||cli_overrides.fast_pass;
        std::vector<SearchAttempt> attempts=build_search_attempts(stage.inputs.floorplan,c.options.layout.has_value(),stage.inputs.floorplan.project.arrange,search.layout_seeds,only_seed);
        const auto batch=[&](const std::vector<std::size_t>& work,auto&& job){
            ScopedThreadBudget budget(total_layout_budget);
            int caller_ctx=0;
            run_parallel_indexed(work.size(),layout_threads,caller_ctx,[]{return 0;},[&](std::size_t idx,int&){
                job(attempts[work[idx]]);
            });
        };
        std::vector<std::size_t> unique,placers;
        for(std::size_t k=0;k<attempts.size();++k){if(!attempts[k].same_as)unique.push_back(k);if(!attempts[k].placed_by)placers.push_back(k);}
        c.measure("pcb_build_model_with_internal_checks",[&]{
            auto zone_cache=make_pcb_zone_cache();
            batch(placers,[&](SearchAttempt& a){
                auto input=stage.inputs;input.floorplan.edge_choice=a.choice;
                input.floorplan.daughter_seed=a.daughter_seed;
                input.floorplan.daughter_stride=a.daughter_stride;
                input.floorplan.worker_threads=total_layout_budget;
                try{a.placement=build_pcb_model_cached(input,&a.receipt,zone_cache.get());a.reached="S2";a.screen_area=a.placement->model.board_w*a.placement->model.board_h;}
                catch(const std::exception& error){a.reached="S1";a.first_finding=first_line(error.what());a.detail=error.what();}
            });
            for(auto& a:attempts)if(a.placed_by&&!a.same_as){const auto& b=attempts[*a.placed_by];
                a.placement=b.placement;a.reached=b.reached;a.screen_area=b.screen_area;a.first_finding=b.first_finding;a.detail=b.detail;}
            return true;});
        std::vector<std::size_t> screened;
        for(const std::size_t k:unique)if(attempts[k].placement)screened.push_back(k);
        std::stable_sort(screened.begin(),screened.end(),[&](std::size_t a,std::size_t b){
            return fast_pass?attempts[a].screen_area>attempts[b].screen_area:attempts[a].screen_area<attempts[b].screen_area;
        });
        std::optional<std::size_t> chosen;
        const auto better=[&](const SearchAttempt& a,const SearchAttempt& b){
            if(fast_pass){
                if(a.area!=b.area)return a.area>b.area;
                return a.order<b.order;
            }
            for(const auto& key:search.objective){
                const double x=key=="area"?a.area:key=="long_side"?a.long_side:key=="airwire"?a.airwire:static_cast<double>(a.rear);
                const double y=key=="area"?b.area:key=="long_side"?b.long_side:key=="airwire"?b.airwire:static_cast<double>(b.rear);
                if(x!=y)return x<y;
            }
            return a.order<b.order;
        };
        bool incomplete=false;
        std::string search_text;
        if(!c.options.layout){
            if(!screened.empty())chosen=screened.front();
        } else {
            const auto layout_options=[&](const PcbModel& model){const RailPinCurrents currents=model_pin_currents(stage.circuits,stage.inputs,model);return layout::AdapterOptions{c.options.layout->plane_net,
                layout::project_edge_clearance(pcb_project_board_settings(pcb_emit_policy(stage.inputs.floorplan.project))),
                c.options.layout->overmold_parts,stage.inputs.floorplan.place_clear,layout::authored_intent(stage.inputs),density,currents.pins,currents.taps};};
            const auto lay=[&](SearchAttempt& a){
                a.promoted=true;
                const auto t0=std::chrono::steady_clock::now();
                log_live("[place seed "+std::to_string(a.seed)+"] start (workers="+std::to_string(a.tuning.workers)+")");
                try{
                    a.layout=layout::squeeze_stage(stage.inputs,a.placement->model,pcb_emit_policy(stage.inputs.floorplan.project),layout_options(a.placement->model),a.tuning);
                    const auto& m=a.layout->model;a.reached="S3";a.area=m.board_w*m.board_h;a.long_side=std::max(m.board_w,m.board_h);
                    a.airwire=layout::to_mm(a.layout->squeeze.routed_after);a.rear=a.layout->rear_after;
                    a.correct=!search.max_outline_mm||(std::max(m.board_w,m.board_h)<=std::max(search.max_outline_mm->first,search.max_outline_mm->second)&&
                                                     std::min(m.board_w,m.board_h)<=std::min(search.max_outline_mm->first,search.max_outline_mm->second));
                    if(!a.correct)a.first_finding="outline above search.max_outline_mm";
                    const double secs=std::chrono::duration<double>(std::chrono::steady_clock::now()-t0).count();
                    std::ostringstream oss;
                    oss<<std::fixed<<std::setprecision(1)<<"[place seed "<<a.seed<<"] done ("<<m.board_w<<" x "<<m.board_h<<" mm = "<<a.area<<" mm2, airwire "<<a.airwire<<" mm, "<<secs<<"s)";
                    log_live(oss.str());
                }catch(const std::exception& error){
                    a.reached="S3";a.first_finding=first_line(error.what());a.detail=error.what();
                    const PcbPlacementGatePolicy gates=pcb_placement_gate_policy(stage.inputs);
                    const layout::ModelBinding handed=layout::bind_model(a.placement->model,pcb_emit_policy(stage.inputs.floorplan.project),&gates,layout_options(a.placement->model));
                    a.handed=layout::document_json(handed.problem,handed.placement);
                    const double secs=std::chrono::duration<double>(std::chrono::steady_clock::now()-t0).count();
                    std::ostringstream oss;
                    oss<<std::fixed<<std::setprecision(1)<<"[place seed "<<a.seed<<"] FAIL ("<<secs<<"s): "<<a.first_finding;
                    log_live(oss.str());
                }
            };
            c.measure("pcb_layout_squeeze",[&]{
                const std::size_t first=search.mode=="release"?std::min(search.promote,screened.size()):std::min(layout_threads,screened.size());
                std::size_t done=0;
                for(std::size_t take=first;done<screened.size();take=std::min(screened.size(),done+layout_threads)){
                    if(out_of_time()){incomplete=true;break;}
                    for(std::size_t k=done;k<take;++k)attempts[screened[k]].tuning.workers=total_layout_budget;
                    batch(std::vector<std::size_t>(screened.begin()+static_cast<std::ptrdiff_t>(done),screened.begin()+static_cast<std::ptrdiff_t>(take)),lay);
                    done=take;
                    for(std::size_t k=0;k<done;++k){const auto& a=attempts[screened[k]];
                        if(a.correct&&(!chosen||better(a,attempts[*chosen])))chosen=screened[k];}
                    if(chosen)break;
                }
                return true;});
        }
        for(auto& a:attempts)if(a.same_as){const auto& b=attempts[*a.same_as];a.reached=b.reached;a.first_finding=b.first_finding;a.correct=b.correct;a.area=b.area;a.airwire=b.airwire;a.promoted=b.promoted;}
        {
            std::ostringstream text;
            std::size_t ran=0,passed=0;std::vector<double> areas;
            for(const auto& a:attempts)if(a.promoted){++ran;if(a.correct){++passed;areas.push_back(a.area);}}
            std::sort(areas.begin(),areas.end());
            text<<"SEARCH "<<repo_board_name(c.paths.project_root)<<": "<<(incomplete?"INCOMPLETE":chosen?"PASS":"FAIL")<<"; mode "<<search.mode<<(fast_pass?"; fast-pass (largest-area-first)":"")<<"; seeds";
            for(const auto& a:attempts)text<<" "<<a.seed;
            text<<"; screened "<<unique.size()<<" distinct ("<<screened.size()<<" passed S1-S2); laid out "<<ran<<"; correct "<<passed<<"; threads "<<search.threads<<"\n";
            text<<"axes searched: A1 edge assignment of derived edge sheets, A7 arrangement finalists skipped, A8 base squeeze edge order; seed 0 takes every first candidate; a seed whose edge assignment repeats an earlier one reuses that placement\n";
            for(const auto& constant:splitmix_registry)text<<"  constant "<<constant.name<<" = "<<constant.value<<": "<<constant.basis<<"\n";
            for(const auto& constant:layout_registry)text<<"  constant "<<constant.name<<" = "<<constant.value<<": "<<constant.basis<<"\n";
            text<<"seed | reuses | edge choices | plan skip | order | reached | outline mm | correct | airwire mm | first finding\n";
            for(const auto& a:attempts){
                text<<a.seed<<" | "<<(a.same_as?std::to_string(attempts[*a.same_as].seed):"-")<<" | ";
                if(a.choice.empty())text<<"first";else{bool lead=true;for(const auto& [sheet,pick]:a.choice){text<<(lead?"":",")<<sheet<<"#"<<pick;lead=false;}}
                text<<" | "<<a.tuning.plan_skip<<" | "<<a.permutation<<" | "<<a.reached<<" | ";
                const auto* src=a.same_as?&attempts[*a.same_as]:&a;
                if(src->layout)text<<src->layout->model.board_w<<" x "<<src->layout->model.board_h;else text<<"-";
                text<<" | "<<(a.correct?"yes":"no")<<" | "<<(src->layout?std::to_string(a.airwire):"-")<<" | "<<(a.first_finding.empty()?"-":a.first_finding)<<"\n";
            }
            for(const auto& a:attempts)if(!a.same_as&&!a.detail.empty())text<<"DETAIL seed "<<a.seed<<":\n"<<a.detail<<"\n";
            if(std::filesystem::exists(c.reports))
                for(const auto& entry:std::filesystem::directory_iterator(c.reports))
                    if(entry.path().filename().string().rfind("failed_seed_",0)==0)std::filesystem::remove(entry.path());
            for(const auto& a:attempts)if(!a.same_as&&!a.handed.empty()){
                const std::string name="failed_seed_"+std::to_string(a.seed)+".layout.json";
                c.report(name,a.handed);
                const auto& project=stage.inputs.floorplan.project;
                capture_layout_failure(c,a.seed,a.handed,a.first_finding,a.detail,project.construct,project.plan,project.arrange);
                text<<"REPLAY seed "<<a.seed<<": schgen layout-stage reports/"<<name<<" --seed "<<a.seed<<(project.construct?" --construct":"")
                    <<(project.plan?" --plan":"")<<(project.arrange?" --arrange":"")<<"\n";
            }
            for(const auto& a:attempts)if(!a.same_as&&a.promoted&&!a.correct&&a.handed.empty()&&a.layout){
                const auto& project=stage.inputs.floorplan.project;
                capture_layout_failure(c,a.seed,a.layout->document,a.first_finding,a.detail,project.construct,project.plan,project.arrange);
            }
            if(chosen)text<<"CHOSEN seed "<<attempts[*chosen].seed<<" by "<<(search.mode=="quick"?"objective among the first batch laid out":"objective")<<"\n";
            if(!areas.empty()&&ran){
                const double rate=static_cast<double>(passed)/static_cast<double>(ran);
                const double median=areas[static_cast<std::size_t>(median_half*static_cast<double>(areas.size()-1))];
                const double spread=(median-areas.front())/areas.front();
                text<<"SWEEP: pass rate "<<passed<<"/"<<ran<<"; area best "<<areas.front()<<" median "<<median<<" worst "<<areas.back()<<" mm2; spread "<<spread
                    <<"; "<<(rate>=search.reliability.pass_rate&&spread<=search.reliability.area_spread?"HANDLED":"FRAGILE")<<" against pass rate "
                    <<search.reliability.pass_rate<<" and spread "<<search.reliability.area_spread<<" ("<<search.reliability.basis<<")\n";
            }
            search_text=text.str();
            c.report("search.txt",search_text);
        }
        if(incomplete)throw ProjectError("search: INCOMPLETE; search.max_minutes passed before the procedure ended; nothing is published");
        if(!chosen){
            const auto& seed0=attempts.front();
            if(!seed0.placement&&seed0.receipt.captured)c.inbox.merge_once("pcb/placement",seed0.receipt.accounting);
            std::string why="search: no correct attempt in the stated budget";
            const SearchAttempt* closest=&seed0;
            for(const auto& a:attempts)if(!a.same_as){
                why+="\n  seed "+std::to_string(a.seed)+" ("+a.reached+"): "+(a.first_finding.empty()?"not laid out":a.first_finding);
                if(a.reached>closest->reached)closest=&a;
            }
            throw ProjectError(why+"\nCLOSEST seed "+std::to_string(closest->seed)+":\n"+closest->detail);
        }
        const auto policy=pcb_emit_policy(stage.inputs.floorplan.project);
        PourMemo pours(search.power_seeds,power_threads);
        std::vector<std::size_t> order;
        for(std::size_t k=0;k<attempts.size();++k){const auto& a=attempts[k];if(!a.same_as&&a.correct&&a.placement&&a.layout)order.push_back(k);}
        std::stable_sort(order.begin(),order.end(),[&](std::size_t a,std::size_t b){return better(attempts[a],attempts[b]);});
        const auto trial_of=[&](const SearchAttempt& a){
            BoardPcbStage trial;trial.circuits=stage.circuits;trial.inputs=stage.inputs;trial.placement=*a.placement;
            if(a.layout){trial.placement.model=a.layout->model;trial.reached=rules::Stage::layout;}
            std::optional<labels::LabelSeating> own;
            if(policy.labels)own=labels::seat_labels(trial.placement.model,policy);
            trial.emission=render_pcb(trial.placement.model,policy,nullptr,own?&*own:nullptr);
            return trial;
        };
        if(c.options.stop_after_placement){
            std::vector<std::size_t> seed_indices=order;
            if(seed_indices.empty()&&chosen)seed_indices.push_back(*chosen);
            JsonNode layers_json;layers_json.kind=JsonKind::Array;
            for(const CopperLayer& layer:board_stackup().copper)if(layer.role==CopperRole::power)layers_json.array_value.push_back(text(layer.name));
            const std::string& stem=stage.inputs.floorplan.project.file_stem;
            std::size_t seeds_written=0;
            for(const std::size_t k:seed_indices){
                const BoardPcbStage trial=trial_of(attempts[k]);
                const fs::path dir=c.out/"placed"/("seed_"+std::to_string(attempts[k].seed));
                fs::create_directories(dir);
                publish_text(dir/board_file_name(stem,BoardFileKind::Pcb),trial.emission.pcb);
                publish_text(dir/board_file_name(stem,BoardFileKind::Project),board_project_text(trial,dir));
                publish_text(dir/board_file_name(stem,BoardFileKind::ProjectRules),land_spacing_kicad_rules(judge_land_spacing(PcbCheckInput(trial.placement.model))));
                publish_text(dir/"route_setup.json",board_route_setup(trial));
                JsonNode power_info;power_info.kind=JsonKind::Object;
                power_info.object_value.emplace_back("layers",layers_json);
                power_info.object_value.emplace_back("rail_class",text(policy.power_class));
                power_info.object_value.emplace_back("power_seeds",number(static_cast<double>(search.power_seeds)));
                power_info.object_value.emplace_back("threads",number(static_cast<double>(search.threads)));
                publish_text(dir/"power_layers.json",json(power_info)+"\n");
                if(attempts[k].layout)publish_text(dir/"reports"/"layout_placement.json",attempts[k].layout->document);
                ++seeds_written;
            }
            c.gate("pcb",true,"exported "+std::to_string(seeds_written)+" bare placed seed(s) under placed/");
            return;
        }
        const auto folder_of=[&](const SearchAttempt& a){return c.out/"seeds"/("seed_"+std::to_string(a.seed));};
        const auto power_block=[&](const std::string& published){
            std::ostringstream text;
            text<<"POWER SEEDS: each layout seed tried, in the order of the objective, has its power plane planned with power seeds 0 to "<<search.power_seeds-1<<" in turn (search.power_seeds "<<search.power_seeds
                <<"); the first plane wide enough everywhere is kept, else the one with the least copper missing; seeds/seed_N/reports/power_layer.txt lists every variant of a layout seed passed over\n";
            text<<"layout seed | power seeds tried | plane\n";
            for(const std::size_t k:order){
                const auto& a=attempts[k];
                if(a.plane)text<<a.seed<<" | "<<a.plane->tried<<" | "<<plane_text(*a.plane)<<"\n";
                else if(!a.plane_failure.empty())text<<a.seed<<" | 0 | NOT PLANNED: "<<a.plane_failure<<"\n";
                else text<<a.seed<<" | 0 | not planned: a layout seed before it in the order of the objective was taken\n";
            }
            return text.str()+published;
        };
        std::string power_note;
        if(c.options.layout&&!stage.inputs.floorplan.project.route)c.measure("pcb_power_seeds",[&]{
            const LayoutSeedChoice picked=choose_layout_seed(order,[&](std::size_t k){
                auto& a=attempts[k];
                const BoardPcbStage trial=trial_of(a);
                fs::create_directories(folder_of(a));
                a.plane=publish_board_pcb(trial,folder_of(a),pours).plane;
                publish_seed_route_setup(folder_of(a),board_route_setup(trial));
                if(!a.plane->ample)capture_power_failure(c,trial,folder_of(a),a.seed,*a.plane,{});
                return *a.plane;
            });
            chosen=picked.chosen;
            fs::remove_all(folder_of(attempts[*chosen]));
            const auto& kept=attempts[*chosen];
            const std::string published=picked.ample?"PUBLISHED layout seed "+std::to_string(kept.seed)+" with power seed "+std::to_string(kept.plane->power_seed)+": the best by objective whose plane is wide enough everywhere\n":
                "NO layout seed tried has a plane wide enough everywhere with any power seed; layout seed "+std::to_string(kept.seed)+", the best by objective, is published with power seed "+
                std::to_string(kept.plane->power_seed)+", the one with the least copper missing, and the power_layer gate fails\n";
            power_note=power_block(published);
            c.report("search.txt",search_text+power_note);
            return true;});
        if(c.options.layout&&stage.inputs.floorplan.project.route)c.measure("pcb_seed_routing",[&]{
            std::ostringstream text;
            text<<"SEED ROUTING: the layout seeds whose layout passed are routed in the order of the objective; the first whose rail copper is wide enough with one of its power seeds and whose routed board is complete and clean in KiCad is published\n"
                  "layout seed | power plane | routed | KiCad on the routed board\n";
            std::optional<std::size_t> clean;
            std::vector<std::optional<BoardPcbStage>> trials(attempts.size());
            const auto plan_seed_power=[&](std::size_t k){
                auto& a=attempts[k];
                if(a.plane||!a.plane_failure.empty())return;
                try{
                    log_live("[power seed_layout="+std::to_string(a.seed)+"] start (threads="+std::to_string(power_threads)+")");
                    trials[k]=trial_of(a);
                    fs::create_directories(folder_of(a));
                    a.plane=publish_board_pcb(*trials[k],folder_of(a),pours).plane;
                    publish_seed_route_setup(folder_of(a),board_route_setup(*trials[k]));
                    if(!a.plane->ample)capture_power_failure(c,*trials[k],folder_of(a),a.seed,*a.plane,{});
                    log_live("[power seed_layout="+std::to_string(a.seed)+"] done ("+plane_text(*a.plane)+")");
                }catch(const std::exception& error){
                    a.plane_failure=first_line(error.what());
                    log_live("[power seed_layout="+std::to_string(a.seed)+"] FAIL: "+a.plane_failure);
                }
            };
            if(!perf.runtime.short_circuit_seed_power){
                for(const std::size_t k:order)plan_seed_power(k);
            }
            for(std::size_t at=0;at<order.size()&&!clean;){
                std::vector<RouteJob> batch;
                std::size_t next=at;
                const std::size_t batch_cap=perf.runtime.short_circuit_seed_power?std::size_t{1}:perf.route_batch_workers_for(c.route_threads,std::max<std::size_t>(1,stage.inputs.floorplan.project.route_seeds));
                for(;next<order.size()&&batch.size()<batch_cap;++next){
                    const std::size_t k=order[next];
                    if(perf.runtime.short_circuit_seed_power)plan_seed_power(k);
                    const auto& a=attempts[k];
                    if(a.plane&&a.plane->ample)batch.push_back({&*trials[k],folder_of(a),a.seed});
                }
                route_ahead(c,batch);
                for(std::size_t i=at;i<next&&!clean;++i){
                    const std::size_t k=order[i];
                    auto& a=attempts[k];
                    const auto folder=folder_of(a);
                    if(!a.plane){text<<a.seed<<" | - | NOT ROUTED: "<<a.plane_failure<<" | -\n";continue;}
                    if(!a.plane->ample){
                        text<<a.seed<<" | "<<plane_text(*a.plane)<<" (seeds/seed_"<<a.seed<<"/reports/power_layer.txt) | not routed | -\n";
                        continue;
                    }
                    try{
                        const auto& judged=route_judged(c,*trials[k],folder,folder/"routed",a.seed);
                        const std::string setup_doc=judged.routed.setup_text.empty()?board_route_setup(*trials[k]):judged.routed.setup_text;
                        publish_seed_route_setup(folder,setup_doc);
                        publish_text(folder/"reports"/"route_ready.txt",judged.routed.ready_report);
                        publish_text(folder/"reports"/"routing.txt",judged.routed.report);
                        if(!judged.routed.dfm_report.empty())publish_text(folder/"reports"/"dfm_audit.txt",judged.routed.dfm_report);
                        capture_routed_failures(c,*trials[k],folder,a.seed,judged,a.plane);
                        text<<a.seed<<" | "<<plane_text(*a.plane)<<" | "<<routed_cells(judged)<<"\n";
                        if(!judged.routed.ready||!judged.routed.complete||judged.errors!=0||judged.unconnected!=0){
                            save_seed_route_checkpoint(judged,folder,a.seed);
                            continue;
                        }
                        clean=k;fs::remove_all(folder);
                        publish_seed_route_setup(folder,setup_doc);
                    }catch(const std::exception& error){
                        text<<a.seed<<" | "<<plane_text(*a.plane)<<" | NOT ROUTED: "<<first_line(error.what())<<" | -\n";
                        continue;
                    }
                }
                at=next;
            }
            std::string published;
            if(clean){chosen=clean;const auto& kept=attempts[*clean];
                published="PUBLISHED layout seed "+std::to_string(kept.seed)+" with power seed "+std::to_string(kept.plane->power_seed)+": the first in the order of the objective whose routed board is complete and clean in KiCad (reports/seed_routing.txt)\n";}
            else published="NO layout seed has rail copper wide enough with any of its power seeds and routes complete and clean; layout seed "+std::to_string(attempts[*chosen].seed)+", the best by layout, is published as it is and the routing gate fails\n";
            text<<published;
            power_note=power_block(published);
            c.report("search.txt",search_text+power_note);
            c.report("seed_routing.txt",text.str());
            return true;});
        auto& best=attempts[*chosen];
        stage.placement=std::move(*best.placement);
        // One receipt owns all actual plan/zone/placement work, not the legacy
        // fallback prefix. Import before emission so failures retain work done.
        c.inbox.merge_once("pcb/placement",pcb_placement_accounting(stage.placement));
        if(c.options.layout){
            auto& squeezed=*best.layout;
            c.report("layout_squeeze.txt",squeezed.report);
            c.report("convergence.txt",squeezed.convergence);
            c.report("layout_density.txt",squeezed.density);
            c.report("layout_placement.json",squeezed.document);
            stage.placement.model=std::move(squeezed.model);
            stage.reached=rules::Stage::layout;
        } else c.report("layout_density.txt",layout::density_statement(density));
        const auto emit_policy=pcb_emit_policy(stage.inputs.floorplan.project);
        std::optional<labels::LabelSeating> seats;
        if(emit_policy.labels){
            seats=c.measure("pcb_label_seats",[&]{return labels::seat_labels(stage.placement.model,emit_policy);});
            c.report("label_seats.txt",seats->report);
        }
        stage.emission=precision_receipt(c,"pcb/emission/precision",[&](auto& counts){
            return c.measure("pcb_render",[&]{return render_pcb(stage.placement.model,emit_policy,&counts,seats?&*seats:nullptr);});});
        c.inbox.merge_once("pcb/emission",NativeAccountingBatch{{},stage.emission.fallback_events});
        c.pcb=std::move(stage);
        PouredBoard poured;
        precision_receipt(c,"pcb/publication/precision",[&](auto& counts){poured=publish_board_pcb(*c.pcb,c.out,pours,&counts);return true;});
        c.pcb_published=true;
        const auto& planned=attempts[*chosen].plane;
        if(planned&&(planned->ample!=poured.plane.ample||planned->power_seed!=poured.plane.power_seed||planned->tried!=poured.plane.tried))
            throw ProjectError("power layer: the published board of layout seed "+std::to_string(attempts[*chosen].seed)+" has "+plane_text(poured.plane)+", but the seed was chosen with "+plane_text(*planned));
        std::string verdict=poured.report.empty()?poured.plane.outcome:poured.report;
        if(!poured.plane.ample&&!power_note.empty())verdict="POWER LAYER: layout seed "+std::to_string(attempts[*chosen].seed)+" is published with "+plane_text(poured.plane)+"\n"+power_note+verdict;
        c.gate("power_layer",poured.plane.ample,verdict);
        if(c.pcb->inputs.floorplan.project.seed_boards&&chosen){
            c.seed_boards.push_back({attempts[*chosen].seed,true,{},c.out,{},poured.plane});
            for(auto& a:attempts){
                if(&a==&attempts[*chosen]||a.same_as||!a.correct||!a.placement||!a.layout)continue;
                Context::SeedBoard kept{a.seed,false,{},folder_of(a),{},{}};
                kept.stage.circuits=c.pcb->circuits;kept.stage.inputs=c.pcb->inputs;kept.stage.placement=std::move(*a.placement);
                kept.stage.placement.model=std::move(a.layout->model);kept.stage.reached=rules::Stage::layout;
                std::optional<labels::LabelSeating> own;
                if(emit_policy.labels)own=labels::seat_labels(kept.stage.placement.model,emit_policy);
                kept.stage.emission=render_pcb(kept.stage.placement.model,emit_policy,nullptr,own?&*own:nullptr);
                fs::create_directories(kept.folder);
                kept.plane=publish_board_pcb(kept.stage,kept.folder,pours).plane;
                publish_seed_route_setup(kept.folder,board_route_setup(kept.stage));
                c.seed_boards.push_back(std::move(kept));
            }
        }
        if(c.pcb->placement.model.escape_plan_record){auto sidecar=*c.pcb->placement.model.escape_plan_record;
            JsonNode meta;meta.kind=JsonKind::Object;for(const auto* key:{"worst_cover_mm","vias","coverage_mm","escape_region","plane","coexistence","som_interface_sha256","constants"})if(const auto* value=object_field(c.pcb->placement.model.escape_meta,key))meta.object_value.emplace_back(key,*value);
            sidecar.object_value.emplace_back("escape_meta",meta);publish_text(c.out/"escape_block.json",json(sidecar)+"\n");}
        c.gate("pcb",true,std::to_string(c.pcb->placement.model.placed)+" footprints; deferred: "+join(c.pcb->placement.model.deferred));});
    if(c.options.stop_after_placement)return;
    carrier_surface_requirements_stage(c);
    c.attempt("pcb_drc",[&]{if(!c.pcb_published)throw ProjectError("no board emitted this invocation");
        auto r=drc(pcb_path,c.options.extraction.kicad_cli,true);const auto errors=r.n_errors?*r.n_errors:drc(pcb_path,c.options.extraction.kicad_cli,false).n_violations;
        const auto report=std::to_string(errors)+" non-unrouted errors; "+std::to_string(r.n_unconnected)+" unrouted (expected); "+r.stderr_tail;
        c.report("pcb_drc.txt",report);c.gate("pcb_drc",errors==0,report);});
    c.attempt("routing",[&]{if(!c.pcb_published)throw ProjectError("no board emitted this invocation");
        const auto& stem=c.pcb->inputs.floorplan.project.file_stem;
        const bool asked=c.pcb->inputs.floorplan.project.route;
        std::string table="SEED BOARDS: every seed whose layout passed, as an unrouted board"+std::string(asked?" and a routed one":"")+
            "\nlayout seed | folder | outline mm | power plane | routed | KiCad on the routed board\n";
        if(asked){
            std::vector<RouteJob> boards;
            for(const auto& kept:c.seed_boards)if(!kept.published)boards.push_back({&kept.stage,kept.folder,kept.seed});
            route_ahead(c,boards);
        }
        for(auto& kept:c.seed_boards){
            const PcbModel& model=kept.published?c.pcb->placement.model:kept.stage.placement.model;
            std::ostringstream row;
            row<<kept.seed<<" | "<<(kept.published?std::string(". (the published board)"):"seeds/seed_"+std::to_string(kept.seed))<<" | "<<model.board_w<<" x "<<model.board_h<<" | "<<plane_text(kept.plane);
            if(asked&&!kept.published){
                const auto& judged=route_judged(c,kept.stage,kept.folder,kept.folder/"routed",kept.seed);
                publish_seed_route_setup(kept.folder,judged.routed.setup_text.empty()?board_route_setup(kept.stage):judged.routed.setup_text);
                publish_text(kept.folder/"reports"/"route_ready.txt",judged.routed.ready_report);
                publish_text(kept.folder/"reports"/"routing.txt",judged.routed.report);
                if(!judged.routed.dfm_report.empty())publish_text(kept.folder/"reports"/"dfm_audit.txt",judged.routed.dfm_report);
                row<<" | "<<routed_cells(judged);
            }
            kept.power=row.str();
        }
        const auto seeds_table=[&](const std::string& published){
            if(c.seed_boards.empty())return;
            std::string text=table;
            for(const auto& kept:c.seed_boards)text+=kept.power+(kept.published?published:std::string())+"\n";
            c.report("seeds.txt",text);
        };
        c.report("route_setup.json",board_route_setup(*c.pcb));
        if(!asked){c.report("routing.txt","ROUTING: not asked for (run setting 'route' is false); the board is published unrouted");
            seeds_table({});c.gate("routing",true,"not asked for in this run");return;}
        std::uint64_t published_seed=0;
        for(const auto& kept:c.seed_boards)if(kept.published){published_seed=kept.seed;break;}
        const Context::RoutedTrial* judged=c.measure("pcb_routing",[&]{return &route_judged(c,*c.pcb,c.out,c.out/"routed",published_seed);});
        const fs::path published_seed_folder=c.out/"seeds"/("seed_"+std::to_string(published_seed));
        publish_seed_route_setup(published_seed_folder,judged->routed.setup_text.empty()?board_route_setup(*c.pcb):judged->routed.setup_text);
        save_seed_route_checkpoint(*judged,published_seed_folder,published_seed);
        const RoutedBoardFiles& routed=judged->routed;
        const std::size_t errors=judged->errors;
        std::optional<PlaneChoice> published_plane;
        for(const auto& kept:c.seed_boards)if(kept.published){published_plane=kept.plane;break;}
        capture_routed_failures(c,*c.pcb,c.out,published_seed,*judged,published_plane);
        c.report("route_ready.txt",routed.ready_report);c.gate("route_ready",routed.ready,routed.ready_report);
        seeds_table(" | "+routed_cells(*judged));
        if(!routed.ready){
            const std::string verdict="ROUTING: NOT ROUTED ("+routed.left+")\n"+routed.ready_report;
            c.report("routing.txt",verdict);c.gate("routing",false,verdict);return;}
        c.routed_board=c.out/"routed"/board_file_name(stem,BoardFileKind::Pcb);
        const std::string dfm_text=routed.dfm_report.empty()?"MICROSCOPIC DFM AUDIT: FAIL\n  ERROR: no routed board text produced for DFM audit\n":routed.dfm_report;
        publish_text(c.reports/"dfm_audit.txt",dfm_text);
        c.gate("dfm_audit",!routed.dfm_report.empty()&&routed.dfm_ok,dfm_text);
        const std::string verdict="ROUTING: "+std::string(routed.complete&&errors==0&&judged->unconnected==0?"COMPLETE":routed.left.empty()?"INCOMPLETE":"INCOMPLETE ("+routed.left+")")+"; KiCad on the routed board with its pours filled: "+
            std::to_string(errors)+" errors, "+std::to_string(judged->unconnected)+" unconnected\n"+routed.report;
        c.report("routing.txt",verdict);c.gate("routing",routed.complete&&errors==0&&judged->unconnected==0,verdict);});
    c.attempt("pcb_geometry",[&]{if(!c.pcb_published)throw ProjectError("no board emitted this invocation");
        const auto bp=c.options.fanout_baseline.empty()?c.paths.reports_dir/"fanout_baseline.json":c.options.fanout_baseline;
        const auto ceiling=fanout_ceiling(bp);
        PcbEmittedBoard emitted{pcb_path.string(),sexpr_loads(read(pcb_path)),true};
        c.geometry=precision_receipt(c,"pcb/geometry/ratsnest_precision",[&](auto& counts){
            return verify_pcb_geometry(*c.pcb,emitted,ceiling.ceiling,&counts);});const auto& r=*c.geometry;
        NativeAccountingBatch mechanical;
        mechanical.quantization_engagements.insert(r.mechanical.quantization_engagements.begin(),r.mechanical.quantization_engagements.end());
        c.inbox.merge_once("pcb/geometry/mechanical",mechanical);
        const auto gate=[&](const std::string& name,bool ok,const std::string& report){c.report(name+".txt",report);c.gate(name,ok,report);};
        gate("ratsnest",r.ratsnest.ok,r.ratsnest.summary());gate("placement_mech",r.mechanical.ok,r.mechanical.summary());
        gate("connector_model",r.connector_models.ok,r.connector_models.summary());gate("connector_spacing",r.connector_spacing.ok,r.connector_spacing.summary());
        gate("plug_path",r.plug_paths.ok,r.plug_paths.summary());
        if(c.options.layout){
            const auto& placed=*c.pcb;
            const layout::DensityChoice spacing{placed.inputs.floorplan.project.density,sheet_densities(load_board(c.paths.project_root,c.paths.module))};
            const RailPinCurrents judged_currents=model_pin_currents(placed.circuits,placed.inputs,placed.placement.model);
            const layout::AdapterOptions judged{c.options.layout->plane_net,layout::project_edge_clearance(pcb_project_board_settings(pcb_emit_policy(placed.inputs.floorplan.project))),
                    c.options.layout->overmold_parts,placed.inputs.floorplan.place_clear,layout::authored_intent(placed.inputs),spacing,judged_currents.pins,judged_currents.taps};
            const auto points=layout::check_test_points(placed.inputs,placed.placement.model,pcb_emit_policy(placed.inputs.floorplan.project),judged);
            gate("test_point_stubs",points.ok,points.summary());
            c.report("board_plan.txt",layout::plan_of(placed.inputs,placed.placement.model,pcb_emit_policy(placed.inputs.floorplan.project),judged).summary());
        }
        std::string silk_report="emitted-board refdes overlaps checked: top="+
            std::to_string(r.refdes.top_pairs.size())+" bottom="+std::to_string(r.refdes.bottom_pairs);
        for(const auto& pair:r.refdes.top_pairs)
            silk_report+="\nF.SilkS: "+pair.first+" overlaps "+pair.second;
        gate("refdes_silk",r.refdes.ok,silk_report);
        gate("placement_contract",r.placement.placement_contract.ok,r.placement.placement_contract.summary());
        gate("placement_flow",r.placement.placement_flow.ok,r.placement.placement_flow.summary());
        gate("contract_coverage",r.placement.coverage_report.violated==0,r.placement.coverage_report.text);
        gate("floorplan_composition",r.placement.composition.hard_red==0&&r.placement.composition.soft_red==0,r.placement.composition.text());
        gate("return_stitch",r.return_stitch.ok,r.return_stitch.summary());gate("escape_lanes",r.escape_lanes.ok,r.escape_lanes.summary());
        gate("placement_integrity",r.integrity.ok_at(r.reached),r.integrity.summary(r.reached));
        gate("return_path",r.return_path.ok,"REPORT-ONLY: fixed SoM interface; remediation judged by return_stitch.\n"+r.return_path.summary());
        gate("fanout",r.fanout.ok,r.fanout.summary()+(ceiling.stored?"":"\n  no stored baseline at "+(c.options.fanout_baseline.empty()?std::string("reports/fanout_baseline.json in the board folder"):bp.string())+": held to 0, the strictest ceiling"));
        if(r.fanout.ok){const auto n=std::min(ceiling.ceiling,r.fanout.n_starved);
            const auto destination=(c.out==c.paths.project_root||c.out==c.paths.output_root)?bp:c.reports/"fanout_baseline.json";
            publish_text(destination,"{\n \"starved_baseline\": "+std::to_string(n)+",\n \"note\": \"fan-out ratchet ceiling — may only DECREASE; a build whose starved count exceeds this FAILS. Reach 0 to promote the gate to HARD.\"\n}\n");}
        c.gate("pcb_geometry",r.ok(),"independent final-board gates complete");});
    c.attempt("testpoint_map",[&]{if(!c.pcb||!c.testpoints)throw ProjectError("PCB or test-point coverage unavailable");
        const auto& model=c.pcb->placement.model;const auto map=build_testpoint_map(model,*c.testpoints);
        publish_text(c.reports/"test_points.txt",map.text());
        const auto errors=verify_testpoint_map(map,c.sheets,c.index,model,*c.testpoints);
        c.gate("testpoint_map",errors.empty(),std::to_string(map.rows.size())+" test points; "+std::to_string(map.waivers.size())+" waived nets"+(errors.empty()?"":"; "+join(errors,"; ")));});
    c.attempt("decoupling_report",[&]{if(!c.pcb||!c.geometry)throw ProjectError("PCB or placement integrity unavailable");
        const auto& model=c.pcb->placement.model;const PcbCheckInput input(model);const auto intent=layout::authored_intent(c.pcb->inputs);
        const rules::RuleContext context(input,model,board_stackup(),intent);
        const auto report=build_decoupling_report(context);publish_text(c.reports/"decoupling.txt",report.text());
        const auto errors=verify_decoupling_report(report,context,intent,c.geometry->integrity.of(rules::bypass_rule_id));
        c.gate("decoupling_report",errors.empty(),std::to_string(report.rows.size())+" rows; "+std::to_string(report.failures())+" failing"+(errors.empty()?"":"; "+join(errors,"; ")));});
    c.attempt("assembly",[&]{if(!c.pcb||!c.power)throw ProjectError("PCB/power result unavailable");
        JsonNode result;try{result=run_assembly_documents(c.pcb->placement.model,*c.power,load_project_config(c.paths).name,c.manufacturing/"ASSEMBLY.md",c.renders/"assembly",pcb_emit_policy(c.pcb->inputs.floorplan.project));}
        catch(...){c.fallbacks.record("assembly_generation_failed");throw;}
        const auto v=assembly_verdict(result,report_root);c.gate("assembly",v.first,v.second);});
    c.attempt("ratsnest_images",[&]{if(!c.pcb||!c.geometry)throw ProjectError("PCB/geometry unavailable");const auto r=run_ratsnest_documents(c.pcb->placement.model,c.out,&c.geometry->nets,&c.geometry->edges);c.gate("ratsnest_images",true,ratsnest_document_summary(r,report_root));});
    c.attempt("thermal",[&]{if(!c.power)throw ProjectError("power result unavailable");const auto r=run_thermal_checks(c.circuits,c.reports,c.require_power_policy(),&*c.power,c.pcb_published?std::optional<fs::path>{pcb_path}:std::nullopt,c.paths.repository_root);c.gate("thermal",r.ok(),thermal_report(r));});
    c.attempt("copper_debt",[&]{auto sources=author_copper_debt_sources(c.paths.repository_root,single_basis_board(c.paths.project_root));
        const auto scope=repo_board_name(c.paths.project_root);for(auto& x:sources.circuits)if(x.scope==scope){const auto it=std::find_if(c.circuits.begin(),c.circuits.end(),[&](const auto& s){return s.name==x.sheet;});if(it!=c.circuits.end())x.circuit=it->circuit;}
        if(c.pcb)sources.emission=pcb_emit_policy(c.pcb->inputs.floorplan.project);
        std::optional<ThermalCopper> copper;if(c.pcb_published)copper=scan_thermal_copper(pcb_path);
        const auto r=analyze_copper_debt(copper?&*copper:nullptr,sources);c.report("copper_debt.txt",copper_debt_report(r));c.gate("copper_debt",true,copper_debt_report(r));});
    c.attempt("order_files",[&]{if(!c.pcb||!c.pcb_published)throw ProjectError("PCB unavailable");
        const auto& selection=board_fabrication();const auto facts=load_assembly_facts_in(c.paths.parts_dir);
        const auto files=build_order_files(c.sheets,c.index,c.pcb->placement.model,selection.profile,facts);
        publish_text(c.manufacturing/board_file_name(c.paths.file_stem,BoardFileKind::OrderBom),files.bom);publish_text(c.manufacturing/board_file_name(c.paths.file_stem,BoardFileKind::Placements),files.cpl);
        const auto verdict=check_order_files(files.bom,files.cpl,files.unplaced,selection.profile);c.report("order_files.txt",verdict.report());c.gate("order_files",verdict.ok(),verdict.summary());
        const auto parts=check_assembly_parts(c.sheets,files,facts,default_part_facts(),selection.config.build_count);
        c.report("assembly_parts.txt",parts.report());c.gate("assembly_parts",parts.ok(),parts.summary());});
    c.attempt("fab_profile",[&]{if(!c.pcb_published)throw ProjectError("PCB unavailable");const auto r=run_manufacturing_fab(c.reports,c.routed_board?*c.routed_board:pcb_path,c.manufacturing/board_file_name(c.paths.file_stem,BoardFileKind::DesignRules),c.out/board_file_name(c.paths.file_stem,BoardFileKind::Project));c.gate("fab_profile",r.ok,r.report());});
    c.attempt("stage_movement",[&]{if(!c.pcb)throw ProjectError("tracker did not run");const auto& moves=c.pcb->placement.model.stage_moves;
        for(const auto* name:{"l4_pull","edge_seat","breathe","refit_facing","reorder","corridor_eviction","instantiate","escape_copper"})if(!moves.count(name))throw ProjectError(std::string("tracker missing stage ")+name);
        if(moves.at("instantiate")!=0||moves.at("escape_copper")!=0)throw ProjectError("frozen stage moved a part");
        c.gate("stage_movement",true,"complete native movement tracker; frozen stages unchanged");});
}
}
