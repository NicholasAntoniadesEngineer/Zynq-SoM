#include "schgen/board_pipeline.hpp"
#include "schgen/process.hpp"
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <set>
#include <unistd.h>

namespace {
using namespace schgen;
namespace fs=std::filesystem;
std::size_t checks=0;
void require(bool ok,const std::string& why){++checks;if(!ok)throw std::runtime_error(why);}
struct Scratch {
    fs::path path;
    Scratch(){auto pattern=(fs::temp_directory_path()/"schgen-render-baseline-XXXXXX").string();require(::mkdtemp(pattern.data())!=nullptr,"create private baseline scratch");path=pattern;}
    ~Scratch(){std::error_code ec;fs::remove_all(path,ec);}
};
void write(const fs::path& path,const std::string& bytes){
    std::ofstream out(path,std::ios::binary);out.write(bytes.data(),static_cast<std::streamsize>(bytes.size()));out.close();
    require(bool(out),"write private historical image");
}
std::string read(const fs::path& path){
    std::ifstream in(path,std::ios::binary);if(!in)throw std::runtime_error("missing baseline artifact: "+path.string());
    std::string out{std::istreambuf_iterator<char>(in),{}};
    if(in.bad())throw std::runtime_error("incomplete baseline artifact: "+path.string());return out;
}
std::string git(const fs::path& root,std::vector<std::string> args){
    args.insert(args.begin(),{"git","-C",root.string()});
    const auto result=run_process_bytes(args);
    if(result.exit_code)throw std::runtime_error("baseline Git evidence unavailable: "+result.stderr_text);
    return result.stdout_text;
}
const std::string old_model="(model\n\t\t\t\"${KICAD10_3DMODEL_DIR}/Package_DFN_QFN.3dshapes/WQFN-14-1EP_2.5x2.5mm_P0.5mm_EP1.45x1.45mm.step\"\n\t\t\t(offset\n\t\t\t\t(xyz 0 0 0)\n\t\t\t)\n\t\t\t(scale\n\t\t\t\t(xyz 1 1 1)\n\t\t\t)\n\t\t\t(rotate\n\t\t\t\t(xyz 0 0 0)\n\t\t\t)\n\t\t)";
const std::string repaired_model="(model\n\t\t\t\"${KIPRJMOD}/../parts/FUSB302BMPX/FUSB302BMPX.wrl\"\n\t\t\t(offset\n\t\t\t\t(xyz 0 0 0)\n\t\t\t)\n\t\t\t(scale\n\t\t\t\t(xyz 1 1 1)\n\t\t\t)\n\t\t\t(rotate\n\t\t\t\t(xyz 0 0 90)\n\t\t\t)\n\t\t)";
std::string before_repair(std::string bytes){
    const auto pos=bytes.find(repaired_model);
    require(pos!=bytes.npos&&bytes.find(repaired_model,pos+repaired_model.size())==bytes.npos,"exactly one approved physical-model repair required");
    require(bytes.find(old_model)==bytes.npos,"obsolete missing model must not remain");
    bytes.replace(pos,repaired_model.size(),old_model);return bytes;
}
bool drift_names(const BoardGoldenResult& result,const std::string& text){
    for(const auto& line:result.drift)if(line.find(text)!=line.npos)return true;
    return false;
}
void run(const fs::path& root){
    const std::string pcb="carrier/Zynq_Carrier.kicad_pcb";
    const auto current=read(root/pcb);
    before_repair(current);
    bool rejected=false;try{before_repair(current+repaired_model);}catch(const std::exception&){rejected=true;}
    require(rejected,"duplicate repair must not be normalized away");
    rejected=false;try{before_repair(current+old_model);}catch(const std::exception&){rejected=true;}
    require(rejected,"old model must not be normalized away");
    const std::string renders="carrier/renders";
    std::set<std::string> stems;
    const auto inventory=git(root,{"ls-tree","-r","--name-only","-z","HEAD","--",renders});
    for(std::size_t start=0;start<inventory.size();){
        const auto end=inventory.find('\0',start);require(end!=inventory.npos,"Git inventory must be NUL terminated");
        const fs::path path=inventory.substr(start,end-start);start=end+1;
        if(path.extension()==".png"&&path.parent_path().generic_string()==renders&&path.stem().string().rfind("ratsnest",0)!=0)
            stems.insert(path.stem().string());
    }
    require(!stems.empty(),"committed sheet renders exist");
    const auto golden_path=root/renders/"golden.json";
    require(read(golden_path)==git(root,{"show","HEAD:"+renders+"/golden.json"}),"golden must be committed, not silently blessed");
    const auto golden=parse_json_file(golden_path.string());
    require(golden.kind==JsonKind::Object&&golden.object_value.size()==stems.size(),"golden covers every committed sheet render");
    Scratch scratch;
    const auto committed_image=scratch.path/"committed.png";
    for(const auto& [name,expected]:golden.object_value){
        require(!name.empty()&&fs::path(name).filename()==name&&name!="."&&name!="..","safe golden image name");
        require(expected.kind==JsonKind::String&&expected.string_value.size()==256&&expected.string_value.find_first_not_of("01")==std::string::npos,"valid exact golden hash");
        require(stems.count(name)==1,"golden image belongs to the committed render inventory: "+name);
        write(committed_image,git(root,{"show","HEAD:"+renders+"/"+name+".png"}));
        const auto hash=board_png_average_hash(committed_image);
        require(hash.find('0')!=hash.npos&&hash.find('1')!=hash.npos,"committed image is nonuniform: "+name);
        require(hash==expected.string_value,"zero-distance committed golden hash drift: "+name);
    }
    const auto verdict=check_board_golden(root/renders);
    require(verdict.match&&verdict.current.size()==stems.size(),"current renders match the committed golden: "+verdict.summary());
    const auto variant=[&](const std::function<void(JsonNode&)>& edit){
        auto changed=golden;edit(changed);
        const auto path=scratch.path/"golden.json";
        std::string text="{";
        for(std::size_t i=0;i<changed.object_value.size();++i)
            text+=(i?",":"")+std::string("\"")+changed.object_value[i].first+"\":\""+changed.object_value[i].second.string_value+"\"";
        write(path,text+"}");
        return check_board_golden(root/renders,false,path);
    };
    const auto first=golden.object_value.front().first;
    auto result=variant([](JsonNode& g){for(auto& bit:g.object_value.front().second.string_value)bit=bit=='0'?'1':'0';});
    require(!result.match&&drift_names(result,first+": drift"),"inverted golden hash must drift");
    result=variant([](JsonNode& g){g.object_value.erase(g.object_value.begin());});
    require(!result.match&&drift_names(result,first+": NEW sheet"),"a render without a golden must be reported");
    result=variant([](JsonNode& g){g.object_value.emplace_back("retired_sheet",g.object_value.front().second);});
    require(!result.match&&drift_names(result,"retired_sheet: golden exists but no render"),"a golden without a render must be reported");
    write(committed_image,"not a PNG");
    rejected=false;try{board_png_average_hash(committed_image);}catch(const std::exception&){rejected=true;}
    require(rejected,"corrupt image must not pass current-image decode checks");
}
}
int main(int argc,char** argv){try{if(argc!=2)throw std::runtime_error("usage: render_baseline_contracts REPOSITORY");run(fs::canonical(argv[1]));std::cout<<checks<<" exact committed render-baseline contracts passed\n";return 0;}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
