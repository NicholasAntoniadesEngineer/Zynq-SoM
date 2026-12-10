#include "schgen/native_audit_state.hpp"
#include "schgen/process.hpp"
#include "schgen/audit_ast_projection.hpp"
#include "schgen/audit_ast_process.hpp"
#include "verification_internal.hpp"
#include "verification_audits_unicode.hpp"
#include "audit_dependencies_internal.hpp"
#include "audit_parallel_internal.hpp"
#include <cctype>
#include <cstring>
#include <deque>
#include <fstream>
#include <memory>
#include <mutex>
#include <map>
#include <optional>
#include <string_view>
#include <array>
#include <sys/stat.h>
#include <unistd.h>

namespace schgen {
namespace {
const JsonNode empty;
struct DependencyScratch {
    std::filesystem::path path;
    DependencyScratch(){auto p=(std::filesystem::temp_directory_path()/"schgen_audit_deps_XXXXXX").string();
        if(!::mkdtemp(p.data()))throw AuditSyntaxError("native audit: cannot create dependency scratch");path=p;}
    ~DependencyScratch(){std::error_code ignored;std::filesystem::remove_all(path,ignored);}
    DependencyScratch(const DependencyScratch&)=delete;
    DependencyScratch& operator=(const DependencyScratch&)=delete;
};
const JsonNode& get(const JsonNode& n,const std::string& key){if(n.kind!=JsonKind::Object)return empty;const auto* p=object_field(n,key);return p?*p:empty;}
std::string text(const JsonNode& n,const std::string& key){return get(n,key).string_value;}
const std::vector<JsonNode>& children(const JsonNode& n){return get(n,"inner").array_value;}
const JsonNode& location(const JsonNode& n){const auto& expansion=get(n,"expansionLoc");return expansion.kind==JsonKind::Object?expansion:n;}
std::string type_name(const JsonNode& n){const auto& t=get(n,"type");auto name=text(t,"desugaredQualType");return name.empty()?text(t,"qualType"):name;}
bool numeric_type(const JsonNode& n){
    auto type=type_name(n);
    for(const auto* qualifier:{"const ","volatile "})for(auto i=type.find(qualifier);i!=type.npos;i=type.find(qualifier))type.erase(i,std::strlen(qualifier));
    static const std::set<std::string> types={"char","signed char","unsigned char","short","unsigned short","int","unsigned int","long","unsigned long","long long","unsigned long long","float","double","long double","__int128","unsigned __int128"};
    return types.count(type);
}
bool upper_policy_name(const std::string& name){
    bool upper=false;for(const auto& [cp,bytes]:verification::utf8(name)){(void)bytes;const auto f=audit_detail::unicode_flags(cp);if(f&2)return false;upper|=bool(f&1);}return upper;
}
bool geometry(const JsonNode& n){
    auto name=text(n,"name");if(name.empty())name=text(get(n,"referencedDecl"),"name");
    for(char& c:name)c=char(std::tolower(static_cast<unsigned char>(c)));
    for(const auto* token:{"need","reach","clr","clear","bound","lim","gap","margin"})if(name.find(token)!=name.npos)return true;
    for(const auto& c:children(n))if(geometry(c))return true;return false;
}
bool credit(const JsonNode& n){
    if(text(n,"kind")=="FloatingLiteral"){char* end=nullptr;const auto value=text(n,"value");const double d=std::strtod(value.c_str(),&end);return end==value.c_str()+value.size()&&d==0.05;}
    const auto kind=text(n,"kind");return (kind=="ParenExpr"||kind=="ImplicitCastExpr"||kind=="ConstantExpr")&&children(n).size()==1&&credit(children(n).front());
}
bool static_number(const JsonNode& n,const std::set<std::string>& known){
    const auto kind=text(n,"kind");
    if(kind=="IntegerLiteral"||kind=="FloatingLiteral"||kind=="CharacterLiteral")return true;
    if(kind=="DeclRefExpr")return known.count(text(get(n,"referencedDecl"),"id"));
    static const std::set<std::string> operators={"BinaryOperator","UnaryOperator","ParenExpr","ImplicitCastExpr","CXXStaticCastExpr","CStyleCastExpr","ConstantExpr","InitListExpr"};
    if(!operators.count(kind)||children(n).empty())return false;
    return std::all_of(children(n).begin(),children(n).end(),[&](const auto& c){return static_number(c,known);});
}
bool zero_initialization(const JsonNode& n){
    const auto kind=text(n,"kind");
    if(kind=="ImplicitValueInitExpr")return true;
    if(kind=="IntegerLiteral"||kind=="FloatingLiteral"||kind=="CharacterLiteral"){
        // Clang emits character values as JSON numbers, whereas ordinary
        // integer/floating literals use strings. Both represent zero state.
        const auto& literal=get(n,"value");
        if(literal.kind==JsonKind::Number)return literal.number_value==0;
        const auto value=text(n,"value");char* end=nullptr;const auto number=std::strtod(value.c_str(),&end);
        return !value.empty()&&end==value.c_str()+value.size()&&number==0;
    }
    if(kind=="UnaryOperator"&&text(n,"opcode")!="+"&&text(n,"opcode")!="-")return false;
    static const std::set<std::string> wrappers={"UnaryOperator","ParenExpr","ImplicitCastExpr","ConstantExpr","InitListExpr"};
    if(!wrappers.count(kind))return false;
    return std::all_of(children(n).begin(),children(n).end(),zero_initialization);
}
bool function_kind(const std::string& kind){return kind=="FunctionDecl"||kind=="CXXMethodDecl"||kind=="CXXConstructorDecl"||kind=="CXXConversionDecl"||kind=="CXXDestructorDecl";}
bool record_kind(const std::string& kind){return kind=="CXXRecordDecl"||kind=="RecordDecl"||kind=="ClassTemplateSpecializationDecl"||kind=="ClassTemplatePartialSpecializationDecl";}
std::string identity(const JsonNode& n){auto key=text(n,"mangledName");return key.empty()?type_name(n):key;}
std::string callee(const JsonNode& n){
    const auto& ref=get(n,"referencedDecl");if(text(ref,"kind")=="FunctionDecl")return text(ref,"name");
    if(text(n,"kind")=="MemberExpr")return text(n,"name");
    for(const auto& c:children(n)){auto name=callee(c);if(!name.empty())return name;}return {};
}
bool raw_round(std::string target){
    if(target.compare(0,10,"__builtin_")==0)target.erase(0,10);
    static const std::set<std::string> raw={"round","roundf","roundl","lround","llround","floor","floorf","floorl","ceil","ceilf","ceill","trunc","nearbyint","rint","py_round"};
    return raw.count(target);
}
bool numeric_macro(const std::string& expression,const std::set<std::string>& known){
    bool value=false;
    for(std::size_t i=0;i<expression.size();){const auto c=static_cast<unsigned char>(expression[i]);
        if(std::isspace(c)||std::strchr("()+-*/%&|^~<>!?:",c)){++i;continue;}
        if(std::isdigit(c)||(c=='.'&&i+1<expression.size()&&std::isdigit(static_cast<unsigned char>(expression[i+1])))){
            value=true;++i;while(i<expression.size()&&(std::isalnum(static_cast<unsigned char>(expression[i]))||expression[i]=='.'||expression[i]=='\''))++i;continue;
        }
        if(std::isalpha(c)||c=='_'){const auto start=i++;while(i<expression.size()&&(std::isalnum(static_cast<unsigned char>(expression[i]))||expression[i]=='_'))++i;
            if(!known.count(expression.substr(start,i-start)))return false;value=true;continue;}
        return false;
    }
    return value;
}
void macros(const std::string& preprocessed,const std::filesystem::path& absolute,const std::string& path,CppSourceCensus& out){
    const std::string_view marker_prefix("# "),define_prefix("#define "),undef_prefix("#undef ");
    std::string current;std::size_t line=0;std::set<std::string> numbers;
    bool in_main_file=false;
    std::size_t pos=0;
    while(pos<preprocessed.size()){
        const auto nl=preprocessed.find('\n',pos);
        const auto end=nl==std::string::npos?preprocessed.size():nl;
        const auto len=end-pos;
        if(len>0&&preprocessed[pos]=='#'){
            const std::string_view view(preprocessed.data()+pos,len);
            if(view.size()>=marker_prefix.size()&&view.compare(0,marker_prefix.size(),marker_prefix)==0){
                std::istringstream marker(std::string(view.substr(marker_prefix.size())));
                std::string next_file;
                if(marker>>line>>std::quoted(next_file)){
                    if(next_file!=current){
                        current=std::move(next_file);
                        in_main_file=std::filesystem::path(current).lexically_normal()==absolute;
                    }
                }
                pos=nl==std::string::npos?preprocessed.size():nl+1;
                continue;
            }
            if(view.size()>=define_prefix.size()&&view.compare(0,define_prefix.size(),define_prefix)==0){
                const auto start=define_prefix.size();auto stop=start;
                while(stop<view.size()&&(std::isalnum(static_cast<unsigned char>(view[stop]))||view[stop]=='_'))++stop;
                const std::string name(view.substr(start,stop-start));
                if(stop<view.size()&&view[stop]!='('&&numeric_macro(std::string(view.substr(stop)),numbers)){
                    numbers.insert(name);
                    if(in_main_file)out.constants.push_back({path+"::macro::"+name,path+":"+std::to_string(line),false});
                }
            }else if(view.size()>=undef_prefix.size()&&view.compare(0,undef_prefix.size(),undef_prefix)==0){
                numbers.erase(verification::strip(std::string(view.substr(undef_prefix.size()))));
            }
        }
        ++line;
        pos=nl==std::string::npos?preprocessed.size():nl+1;
    }
}
struct Visitor {
    std::string path,absolute,source;
    CppSourceCensus& out;
    // Provisional keys retain the compiler's entity identity. A second pass
    // preserves old short names only for genuinely unambiguous implementations.
    std::map<std::string,std::map<std::string,std::string>> definitions;
    std::map<std::string,std::string> contexts;
    std::set<std::string> constant_ids;
    std::map<std::string,std::map<std::string,std::pair<std::size_t,std::size_t>>> constant_entities;
    std::vector<std::size_t> newline_offsets;
    void index_lines(){
        for(std::size_t i=0;i<source.size();++i)if(source[i]=='\n')newline_offsets.push_back(i);
    }
    void index(const JsonNode& n,std::string scope={}){
        const auto kind=text(n,"kind"),name=text(n,"name");
        if(get(n,"isImplicit").bool_value)return;
        const auto parent=text(n,"parentDeclContextId");
        if(!parent.empty()&&contexts.count(parent))scope=contexts.at(parent);
        if(kind=="NamespaceDecl"&&!name.empty())scope+=name+"::";
        if(record_kind(kind))scope+=(name.empty()?"<anonymous@"+text(location(get(n,"loc")),"file")+":"+std::to_string(get(location(get(n,"loc")),"offset").number_value)+">":name)+"::";
        if(function_kind(kind))scope+=name+"{"+identity(n)+"}::";
        if(kind=="NamespaceDecl"||record_kind(kind)||function_kind(kind)||kind=="TranslationUnitDecl")contexts[text(n,"id")]=scope;
        for(const auto& c:children(n))index(c,scope);
    }
    void finish(){
        // Block-local declarations can have the same spelling and function.
        // Keep their exact covers distinct rather than letting one cover bless
        // an unrelated shadow. Compiler IDs are process-local, so use source
        // offsets in the public spelling, never the AST pointer-like IDs.
        for(const auto& [symbol,entities]:constant_entities)if(entities.size()>1)
            for(const auto& [id,entry]:entities){(void)id;out.constants.at(entry.first).symbol=symbol+" [at "+std::to_string(entry.second)+"]";}
        std::vector<std::pair<std::string,std::string>> names;
        for(const auto& [base,overloads]:definitions){
            std::map<std::string,std::size_t> types;for(const auto& [key,type]:overloads){(void)key;++types[type];}
            for(const auto& [key,type]:overloads){
                auto shown=base;
                if(overloads.size()>1){shown+=" ["+type+"]";if(types[type]>1)shown+=key.substr(base.size());}
                names.emplace_back(key,shown);
            }
        }
        std::sort(names.begin(),names.end(),[](const auto& a,const auto& b){return a.first.size()>b.first.size();});
        const auto normalize=[&](std::string value){for(const auto& [key,shown]:names)if(value==key||value.compare(0,key.size()+2,key+"::")==0)value.replace(0,key.size(),shown);return value;};
        std::set<std::string> functions;for(const auto& f:out.functions)functions.insert(normalize(f));out.functions=std::move(functions);
        for(auto& c:out.constants)c.symbol=normalize(c.symbol);
        for(auto& q:out.quantization)q.function=normalize(q.function);
    }
    std::size_t line(const JsonNode& n)const{
        const auto& loc=location(get(n,"loc"));const auto& begin=location(get(get(n,"range"),"begin"));
        const auto& chosen=get(loc,"offset").kind==JsonKind::Number?loc:begin;
        const auto& off=get(chosen,"offset");if(off.kind!=JsonKind::Number)throw AuditSyntaxError(path+": compiler omitted source location");
        const auto offset=std::size_t(off.number_value);if(offset>source.size())throw AuditSyntaxError(path+": invalid compiler source offset");
        // Match the original half-open prefix [0, offset): a newline AT the
        // offset still belongs to the preceding line, including EOF boundaries.
        return std::size_t(std::lower_bound(newline_offsets.begin(),newline_offsets.end(),offset)-newline_offsets.begin())+1;
    }
    void visit(const JsonNode& n,std::string scope={},std::string function={},bool in_main=false,bool in_class=false,bool ordinal_enum=false){
        const auto kind=text(n,"kind"),name=text(n,"name");
        if(get(n,"isImplicit").bool_value&&kind!="ImplicitCastExpr")return;
        const auto& loc=location(get(n,"loc"));
        if(get(loc,"offset").kind==JsonKind::Number){const auto file=text(loc,"file");in_main=get(loc,"includedFrom").kind==JsonKind::Null&&(file.empty()||std::filesystem::path(file).lexically_normal()==absolute);}
        const auto parent=text(n,"parentDeclContextId");
        if(!parent.empty()){
            const auto found=contexts.find(parent);
            if(found==contexts.end())throw AuditSyntaxError(path+": compiler omitted semantic declaration context");
            scope=found->second;
        }
        if(kind=="NamespaceDecl"&&!name.empty())scope+=name+"::";
        if(kind=="EnumDecl"){
            if(!text(n,"scopedEnumTag").empty())scope+=name+"::";
            // An entirely unseeded enum supplies language identity ordinals.
            // Any authored initializer makes the whole enum numeric policy,
            // including members whose values follow that initializer implicitly.
            ordinal_enum=std::none_of(children(n).begin(),children(n).end(),[](const auto& member){
                if(text(member,"kind")!="EnumConstantDecl")return false;
                return std::any_of(children(member).begin(),children(member).end(),[](const auto& value){
                    const auto k=text(value,"kind");return k.size()<4||k.compare(k.size()-4,4,"Attr")!=0;
                });
            });
        }
        if(record_kind(kind)){scope=contexts.at(text(n,"id"));in_class=true;}
        if(kind=="LambdaExpr"){
            // Captures execute in the enclosing body; the lambda's implementation
            // is a distinct operation and must not inherit a scalar registration.
            const auto offset=get(location(get(get(n,"range"),"begin")),"offset").number_value;
            const auto lambda=(function.empty()?path:function)+"::<lambda@"+std::to_string(std::size_t(offset))+">";
            if(in_main)out.functions.insert(lambda);
            for(const auto& c:children(n))if(text(c,"kind")!="CXXRecordDecl"){
                const bool body=text(c,"kind")=="CompoundStmt";
                visit(c,body?lambda.substr(path.size()+2)+"::":scope,body?lambda:function,in_main,in_class);
            }
            return;
        }
        const bool fn=function_kind(kind);
        if(fn){
            const auto base=path+"::"+scope+name;function=base+"{"+identity(n)+"}";
            bool body=false;for(const auto& c:children(n))body|=text(c,"kind")=="CompoundStmt"||text(c,"kind")=="CXXTryStmt";
            if(in_main)definitions[base][function]=type_name(n);
            if(in_main&&body){
                out.functions.insert(function);
            }
            scope=function.substr(path.size()+2)+"::";
        }
        if(in_main){
            const bool enumeration=kind=="EnumConstantDecl";
            const bool variable=kind=="VarDecl"||kind=="FieldDecl";
            const bool local=!function.empty()||in_class;
            const auto typ=type_name(n);const bool immutable=typ.find("const")!=typ.npos||get(n,"constexpr").bool_value;
            const bool initialized=get(n,"init").kind!=JsonKind::Null||get(n,"hasInClassInitializer").bool_value;
            const bool literal_init=std::any_of(children(n).begin(),children(n).end(),[&](const auto& c){return static_number(c,constant_ids);});
            const bool state_field=kind=="FieldDecl"&&!immutable&&!upper_policy_name(name)&&
                std::all_of(children(n).begin(),children(n).end(),zero_initialization);
            const bool policy_storage=immutable||upper_policy_name(name)||text(n,"storageClass")=="static"||(kind=="FieldDecl"&&!state_field);
            // Ordinals remain compile-time values for detecting independently
            // authored engineering arithmetic derived from a category label.
            if(enumeration)constant_ids.insert(text(n,"id"));
            if((enumeration&&!ordinal_enum)||(variable&&initialized&&numeric_type(n)&&(!local||(policy_storage&&literal_init)))){
                if(enumeration||immutable)constant_ids.insert(text(n,"id"));
                const auto site=path+":"+std::to_string(line(n));const auto symbol=path+"::"+scope+name;
                const auto id=text(n,"id");auto& entities=constant_entities[symbol];
                if(!entities.count(id)){
                    entities[id]={out.constants.size(),std::size_t(get(loc,"offset").number_value)};
                    out.constants.push_back({symbol,site,local});
                }
                static const std::set<std::string> banned={"_SNAP_EROSION","_SEAT_SLIDE","OUTLINE_SNAP","OUTLINE_SNAP_PCB","FINE_SNAP","REFINE_SPAN","GRID"};
                if(banned.count(name))out.quantization.push_back({site,function,"banned-constant"});
            }
            auto hit=[&](const std::string& detector){out.quantization.push_back({path+":"+std::to_string(line(n)),function,detector});};
            if(kind=="CallExpr"||kind=="CXXMemberCallExpr"){
                const auto& cs=children(n);auto target=cs.empty()?std::string{}:callee(cs.front());if(target.compare(0,10,"__builtin_")==0)target.erase(0,10);
                static const std::set<std::string> banned={"_gridify","_r5","_snap_up","_snap_up_fp"};
                if(raw_round(target))hit("raw-round");if(banned.count(target))hit("banned-call");
            }
            // Taking a raw-round function's address must not hide it behind an
            // innocently named function pointer at the eventual call site.
            if(kind=="DeclRefExpr"&&raw_round(callee(n)))hit("raw-round");
            if(text(n,"castKind")=="FloatingToIntegral")hit("float-to-integer");
            if(kind=="BinaryOperator"&&(text(n,"opcode")=="+"||text(n,"opcode")=="-")&&children(n).size()==2){const auto& cs=children(n);
                if((credit(cs[0])&&geometry(cs[1]))||(credit(cs[1])&&geometry(cs[0])))hit("credit-0.05");}
        }
        for(const auto& c:children(n))visit(c,scope,function,in_main,in_class,ordinal_enum);
    }
};
struct SdkStat {
    dev_t dev;
    ino_t ino;
    off_t size;
    std::int64_t mtime_sec;
    std::int64_t mtime_nsec;
    bool operator==(const SdkStat& other) const {
        return dev==other.dev&&ino==other.ino&&size==other.size&&
               mtime_sec==other.mtime_sec&&mtime_nsec==other.mtime_nsec;
    }
    bool operator!=(const SdkStat& other) const { return !(*this==other); }
};
std::optional<SdkStat> stat_regular(const std::filesystem::path& path){
    struct stat st{};
    if(::stat(path.c_str(),&st)!=0||!S_ISREG(st.st_mode))return std::nullopt;
#ifdef __APPLE__
    const auto sec=static_cast<std::int64_t>(st.st_mtimespec.tv_sec);
    const auto nsec=static_cast<std::int64_t>(st.st_mtimespec.tv_nsec);
#else
    const auto sec=static_cast<std::int64_t>(st.st_mtim.tv_sec);
    const auto nsec=static_cast<std::int64_t>(st.st_mtim.tv_nsec);
#endif
    return SdkStat{st.st_dev,st.st_ino,st.st_size,sec,nsec};
}
std::string directory_prefix(const std::filesystem::path& base){
    auto s=base.lexically_normal().generic_string();
    if(!s.empty()&&s.back()!='/')s+='/';
    return s;
}
std::string canonical_directory_prefix(const std::filesystem::path& base){
    std::error_code ec;
    const auto resolved=std::filesystem::weakly_canonical(base,ec);
    return ec?directory_prefix(base):directory_prefix(resolved);
}
bool starts_with_prefix(const std::string& value,const std::string& prefix){
    return !prefix.empty()&&value.size()>=prefix.size()&&value.compare(0,prefix.size(),prefix)==0;
}
bool immutable_sdk_header(const std::filesystem::path& path,const std::string& repo_prefix,const std::string& repo_canonical_prefix,
                          const std::string& temp_prefix,const std::string& temp_canonical_prefix){
    const auto value=path.generic_string();
    if(starts_with_prefix(value,repo_prefix)||starts_with_prefix(value,repo_canonical_prefix)||
       starts_with_prefix(value,temp_prefix)||starts_with_prefix(value,temp_canonical_prefix))return false;
    for(const char* prefix:{"/Library/Developer/","/Applications/Xcode.app/","/System/Library/","/usr/include/","/usr/lib/clang/"}){
        const std::string_view p(prefix);
        if(value.size()>=p.size()&&value.compare(0,p.size(),p.data(),p.size())==0)return true;
    }
    return false;
}
bool is_stdlib_pch_header(const std::string& name){
    static const std::set<std::string> headers{
        "algorithm","array","atomic","bitset","cctype","cerrno","charconv",
        "chrono","climits","cmath","complex","condition_variable","cstddef",
        "cstdint","cstdio","cstdlib","cstring","ctime","deque","exception",
        "filesystem","fstream","functional","future","initializer_list",
        "iomanip","ios","iosfwd","iostream","istream","iterator","limits",
        "list","locale","map","memory","mutex","new","numeric","optional",
        "ostream","queue","random","ratio","regex","set","shared_mutex",
        "sstream","stack","stdexcept","streambuf","string","string_view",
        "system_error","thread","tuple","type_traits","unordered_map",
        "unordered_set","utility","valarray","variant","vector"};
    return headers.count(name)!=0;
}
std::vector<std::filesystem::path> extract_include_dirs(const std::vector<std::string>& flags){
    std::vector<std::filesystem::path> dirs;
    const std::string_view flag_i("-I"),flag_iquote("-iquote"),flag_isystem("-isystem");
    const auto push=[&](const std::string& raw){
        if(!raw.empty())dirs.push_back(std::filesystem::absolute(raw).lexically_normal());
    };
    for(std::size_t i=0;i<flags.size();++i){
        const auto& f=flags[i];
        if(f==flag_i||f==flag_iquote||f==flag_isystem){if(i+1<flags.size())push(flags[++i]);}
        else if(f.size()>flag_i.size()&&f.compare(0,flag_i.size(),flag_i.data(),flag_i.size())==0)push(f.substr(flag_i.size()));
        else if(f.size()>flag_iquote.size()&&f.compare(0,flag_iquote.size(),flag_iquote.data(),flag_iquote.size())==0)push(f.substr(flag_iquote.size()));
        else if(f.size()>flag_isystem.size()&&f.compare(0,flag_isystem.size(),flag_isystem.data(),flag_isystem.size())==0)push(f.substr(flag_isystem.size()));
    }
    return dirs;
}
struct SourceDirectives {
    std::vector<std::string> quoted_includes;
    std::vector<std::string> angle_includes;
    std::vector<std::string> quoted_probes;
};
SourceDirectives scan_include_directives(const std::string& content){
    SourceDirectives out;
    const std::string_view kw_include("include");
    const std::string_view kw_has_include("__has_include");
    bool in_block=false;
    std::size_t pos=0;
    while(pos<content.size()){
        const auto nl=content.find('\n',pos);
        const auto end=nl==std::string::npos?content.size():nl;
        std::string line;
        line.reserve(end-pos);
        bool in_string=false;
        for(std::size_t i=pos;i<end;++i){
            const char c=content[i];
            const char next=i+1<end?content[i+1]:'\0';
            if(in_block){
                if(c=='*'&&next=='/'){in_block=false;++i;}
                continue;
            }
            if(!in_string&&c=='/'&&next=='/')break;
            if(!in_string&&c=='/'&&next=='*'){in_block=true;++i;continue;}
            if(c=='"'&&(i==pos||content[i-1]!='\\'))in_string=!in_string;
            line.push_back(c);
        }
        pos=nl==std::string::npos?content.size():nl+1;
        std::size_t i=0;
        while(i<line.size()&&std::isspace(static_cast<unsigned char>(line[i])))++i;
        if(i>=line.size()||line[i]!='#')continue;
        ++i;
        while(i<line.size()&&std::isspace(static_cast<unsigned char>(line[i])))++i;
        if(line.size()-i>=kw_include.size()&&line.compare(i,kw_include.size(),kw_include.data(),kw_include.size())==0){
            std::size_t j=i+kw_include.size();
            if(j<line.size()&&(std::isspace(static_cast<unsigned char>(line[j]))||line[j]=='"'||line[j]=='<')){
                while(j<line.size()&&std::isspace(static_cast<unsigned char>(line[j])))++j;
                if(j<line.size()&&(line[j]=='"'||line[j]=='<')){
                    const char close=line[j]=='"'?'"':'>';
                    const auto start=j+1;
                    const auto stop=line.find(close,start);
                    if(stop!=std::string::npos&&stop>start){
                        const auto target=line.substr(start,stop-start);
                        if(close=='"')out.quoted_includes.push_back(target);
                        else out.angle_includes.push_back(target);
                    }
                }
            }
        }
        std::size_t search=i;
        while((search=line.find(kw_has_include.data(),search,kw_has_include.size()))!=std::string::npos){
            std::size_t j=search+kw_has_include.size();
            while(j<line.size()&&std::isspace(static_cast<unsigned char>(line[j])))++j;
            if(j<line.size()&&line[j]=='('){
                ++j;
                while(j<line.size()&&std::isspace(static_cast<unsigned char>(line[j])))++j;
                if(j<line.size()&&line[j]=='"'){
                    const auto start=j+1;
                    const auto stop=line.find('"',start);
                    if(stop!=std::string::npos&&stop>start)out.quoted_probes.push_back(line.substr(start,stop-start));
                }
            }
            search+=kw_has_include.size();
        }
    }
    return out;
}
bool graphs_equal_modulo_pch(const std::set<std::filesystem::path>& ast_graph,
                             const std::set<std::filesystem::path>& pre_graph,
                             const std::set<std::filesystem::path>& pch_deps){
    for(const auto& p:ast_graph)if(!pch_deps.count(p)&&!pre_graph.count(p))return false;
    for(const auto& p:pre_graph)if(!pch_deps.count(p)&&!ast_graph.count(p))return false;
    return true;
}
}
CppSourceCensus scan_cpp_audit_sources(const std::filesystem::path& root,const std::vector<CppAuditSource>& files,const CppAuditOptions& options){
    const auto min_workers=static_cast<std::size_t>(kAuditMinWorkers.value);
    const auto max_workers=static_cast<std::size_t>(kAuditMaxWorkers.value);
    if(files.empty())throw std::invalid_argument("native source audit requires a nonempty decision-file manifest");
    if(options.compiler.empty())throw std::invalid_argument("native source audit requires a compiler");
    if(options.workers<min_workers||options.workers>max_workers)throw std::invalid_argument("native source audit workers must be between 1 and 16");
    if(options.projection_slots<min_workers||options.projection_slots>max_workers||options.projection_slots>options.workers)
        throw std::invalid_argument("native source audit projection slots must be between 1 and workers");
    CppSourceCensus result;std::set<std::string> unique;
    std::vector<std::filesystem::path> relative_paths;
    std::vector<std::string> source_snapshots;
    for(const auto& file:files){
        const auto relative=std::filesystem::path(file.path).lexically_normal();
        if(relative.is_absolute()||relative.empty()||*relative.begin()=="..")throw std::invalid_argument("native audit manifest paths must be root-relative");
        if(!unique.insert(relative.generic_string()).second)throw std::invalid_argument("duplicate native audit manifest file: "+file.path);
        const auto path=std::filesystem::absolute(root/relative).lexically_normal();
        if(!std::filesystem::is_regular_file(path))throw std::runtime_error("native audit source is missing/not a file: "+path.string());
        relative_paths.push_back(relative);
        source_snapshots.push_back(model_checks::read(path));
    }
    const auto unchanged=[&](std::size_t index){
        const auto path=std::filesystem::absolute(root/relative_paths[index]).lexically_normal();
        if(model_checks::read(path)!=source_snapshots[index])
            throw AuditSyntaxError(path.string()+": source changed during audit");
    };
    const auto repo_abs=std::filesystem::absolute(root).lexically_normal();
    const auto repo_prefix=directory_prefix(repo_abs);
    const auto repo_canonical_prefix=canonical_directory_prefix(repo_abs);
    const auto temp_dir=std::filesystem::temp_directory_path();
    const auto temp_prefix=directory_prefix(temp_dir);
    const auto temp_canonical_prefix=canonical_directory_prefix(temp_dir);
    std::mutex dependencies_mutex;
    std::map<std::filesystem::path,std::shared_ptr<const std::string>> dependencies;
    std::map<std::filesystem::path,SdkStat> sdk_dependencies;
    std::vector<std::set<std::filesystem::path>> dependency_graphs(files.size());
    using Dependency=std::pair<std::filesystem::path,std::shared_ptr<const std::string>>;
    const auto unchanged_dependencies=[](const auto& watched) {
        for(const auto& [path,bytes]:watched)
            if(!std::filesystem::is_regular_file(path)||model_checks::read(path)!=*bytes)
                throw AuditSyntaxError(path.string()+": dependency changed during audit");
    };
    const auto unchanged_sdk_dependencies=[](const auto& watched) {
        for(const auto& [path,expected]:watched){
            const auto current=stat_regular(path);
            if(!current||*current!=expected)
                throw AuditSyntaxError(path.string()+": dependency changed during audit");
        }
    };
    const auto include_dirs=extract_include_dirs(options.flags);
    std::set<std::string> used_std_headers;
    std::vector<std::vector<Dependency>> pre_watched(files.size());
    std::vector<std::set<std::filesystem::path>> absent_probes(files.size());
    std::map<std::filesystem::path,SourceDirectives> parsed_directives;
    const auto resolve_local=[&](const std::filesystem::path& from_dir,const std::string& target,bool quoted)->std::optional<std::filesystem::path>{
        const auto try_dir=[&](const std::filesystem::path& dir)->std::optional<std::filesystem::path>{
            const auto candidate=(dir/target).lexically_normal();
            if(std::filesystem::is_regular_file(candidate))return candidate;
            return std::nullopt;
        };
        if(quoted){if(const auto hit=try_dir(from_dir))return hit;}
        for(const auto& dir:include_dirs)if(const auto hit=try_dir(dir))return hit;
        return std::nullopt;
    };
    for(std::size_t i=0;i<files.size();++i){
        const auto source_path=std::filesystem::absolute(root/relative_paths[i]).lexically_normal();
        std::set<std::filesystem::path> visited_local{source_path};
        std::vector<std::pair<std::filesystem::path,const std::string*>> queue{{source_path,&source_snapshots[i]}};
        for(std::size_t q=0;q<queue.size();++q){
            const auto cur_path=queue[q].first;
            const auto* cur_bytes=queue[q].second;
            auto dir_it=parsed_directives.find(cur_path);
            if(dir_it==parsed_directives.end())dir_it=parsed_directives.emplace(cur_path,scan_include_directives(*cur_bytes)).first;
            const auto& dirs=dir_it->second;
            const auto parent_dir=cur_path.parent_path();
            const auto track_header=[&](const std::filesystem::path& header){
                if(immutable_sdk_header(header,repo_prefix,repo_canonical_prefix,temp_prefix,temp_canonical_prefix))return;
                auto it=dependencies.find(header);
                if(it==dependencies.end()){
                    auto bytes=std::make_shared<const std::string>(model_checks::read(header));
                    it=dependencies.emplace(header,std::move(bytes)).first;
                }
                if(visited_local.insert(header).second){
                    pre_watched[i].push_back(*it);
                    queue.push_back({header,it->second.get()});
                }
            };
            for(const auto& inc:dirs.quoted_includes){
                if(const auto hit=resolve_local(parent_dir,inc,true))track_header(*hit);
            }
            for(const auto& inc:dirs.angle_includes){
                if(is_stdlib_pch_header(inc))used_std_headers.insert(inc);
                else if(const auto hit=resolve_local(parent_dir,inc,false))track_header(*hit);
            }
            for(const auto& probe:dirs.quoted_probes){
                if(const auto hit=resolve_local(parent_dir,probe,true))track_header(*hit);
                else{
                    absent_probes[i].insert((parent_dir/probe).lexically_normal());
                    for(const auto& dir:include_dirs)absent_probes[i].insert((dir/probe).lexically_normal());
                }
            }
        }
    }
    DependencyScratch pch_scratch;
    std::filesystem::path active_pch;
    std::set<std::filesystem::path> pch_deps;
    if(options.use_pch&&!used_std_headers.empty()){
        const auto pch_header=pch_scratch.path/"stdlib_pch.hpp";
        const auto pch_output=pch_scratch.path/"stdlib.pch";
        const auto pch_dep_file=pch_scratch.path/"pch.d";
        try{
            {
                std::ofstream out(pch_header,std::ios::binary);
                for(const auto& hdr:used_std_headers)out<<"#include <"<<hdr<<">\n";
                out.close();
            }
            if(std::filesystem::is_regular_file(pch_header)){
                std::vector<std::string> pch_cmd{options.compiler};
                pch_cmd.insert(pch_cmd.end(),options.flags.begin(),options.flags.end());
                pch_cmd.insert(pch_cmd.end(),{"-std=c++17","-ffp-contract=off","-x","c++-header","-MD","-MF",pch_dep_file.string(),"-MT","schgen_audit_deps",pch_header.string(),"-o",pch_output.string()});
                const auto built=run_process(pch_cmd,options.timeout);
                if(built.exit_code==0&&std::filesystem::is_regular_file(pch_output)&&std::filesystem::is_regular_file(pch_dep_file)){
                    auto parsed=audit_detail::dependency_paths(model_checks::read(pch_dep_file));
                    bool clean_pch=true;
                    for(const auto& dep:parsed){
                        const auto dep_str=dep.generic_string();
                        if(starts_with_prefix(dep_str,repo_prefix)||starts_with_prefix(dep_str,repo_canonical_prefix)){clean_pch=false;break;}
                    }
                    std::map<std::filesystem::path,SdkStat> new_sdk;
                    std::map<std::filesystem::path,std::shared_ptr<const std::string>> new_files;
                    if(clean_pch){
                        for(const auto& dep:parsed){
                            if(immutable_sdk_header(dep,repo_prefix,repo_canonical_prefix,temp_prefix,temp_canonical_prefix)){
                                const auto st=stat_regular(dep);
                                if(!st){clean_pch=false;break;}
                                new_sdk.emplace(dep,*st);
                            }else if(std::filesystem::is_regular_file(dep)){
                                new_files.emplace(dep,std::make_shared<const std::string>(model_checks::read(dep)));
                            }else{clean_pch=false;break;}
                        }
                    }
                    if(clean_pch){
                        for(auto& [dep,st]:new_sdk)sdk_dependencies.emplace(dep,st);
                        for(auto& [dep,bytes]:new_files)dependencies.emplace(dep,std::move(bytes));
                        active_pch=pch_output;
                        pch_deps=std::move(parsed);
                    }
                }
            }
        }catch(...){
            active_pch.clear();
            pch_deps.clear();
        }
    }
    const auto discover_dependencies=[&](const std::filesystem::path& path) {
        std::vector<std::string> command{options.compiler};command.insert(command.end(),options.flags.begin(),options.flags.end());
        command.insert(command.end(),{"-std=c++17","-ffp-contract=off","-x","c++","-M","-MT","schgen_audit_deps",path.string()});
        const auto discovered=run_process(command,options.timeout);
        if(discovered.exit_code!=0)throw AuditSyntaxError(path.string()+": C++ dependency discovery failed\n"+discovered.stderr_text);
        auto graph=audit_detail::dependency_paths(discovered.stdout_text);
        if(!graph.count(path))throw AuditSyntaxError(path.string()+": compiler dependency graph omitted source");
        return graph;
    };
    const auto record_graph_dependencies=[&](const std::set<std::filesystem::path>& graph,std::vector<Dependency>& watched,std::set<std::filesystem::path>& watched_paths){
        for(const auto& dependency:graph){
            if(!pch_deps.empty()&&pch_deps.count(dependency))continue;
            if(immutable_sdk_header(dependency,repo_prefix,repo_canonical_prefix,temp_prefix,temp_canonical_prefix)){
                {
                    std::lock_guard<std::mutex> guard(dependencies_mutex);
                    if(sdk_dependencies.count(dependency))continue;
                }
                const auto st=stat_regular(dependency);
                if(!st)throw AuditSyntaxError("native audit dependency is missing/not a file: "+dependency.string());
                std::lock_guard<std::mutex> guard(dependencies_mutex);
                const auto [it,added]=sdk_dependencies.emplace(dependency,*st);
                if(!added&&it->second!=*st)throw AuditSyntaxError(dependency.string()+": dependency changed during audit");
                continue;
            }
            if(watched_paths.count(dependency))continue;
            if(!std::filesystem::is_regular_file(dependency))throw AuditSyntaxError("native audit dependency is missing/not a file: "+dependency.string());
            auto bytes=std::make_shared<const std::string>(model_checks::read(dependency));
            std::lock_guard<std::mutex> guard(dependencies_mutex);
            const auto [it,added]=dependencies.emplace(dependency,bytes);
            if(!added&&*it->second!=*bytes)throw AuditSyntaxError(dependency.string()+": dependency changed during audit");
            watched.push_back(*it);
            watched_paths.insert(dependency);
        }
    };
    std::deque<std::mutex> projection_slots;
    for(std::size_t i=0;i<options.projection_slots;++i)projection_slots.emplace_back();
    std::vector<CppAuditTiming> timings(files.size());
    using Clock=std::chrono::steady_clock;
    const auto elapsed=[](Clock::time_point start){return std::chrono::duration<double>(Clock::now()-start).count();};
    const auto scan_one=[&](std::size_t index){
        const auto& relative=relative_paths[index];
        const auto path=std::filesystem::absolute(root/relative).lexically_normal();
        unchanged(index);
        std::vector<Dependency> watched=pre_watched[index];
        std::set<std::filesystem::path> watched_paths;
        for(const auto& item:watched)watched_paths.insert(item.first);
        unchanged_dependencies(watched);
        auto& timing=timings[index];timing.source=relative.generic_string();
        DependencyScratch tu_scratch;
        const auto ast_dependency_file=tu_scratch.path/"ast_dependencies.d";
        const auto pre_dependency_file=tu_scratch.path/"pre_dependencies.d";
        auto start=Clock::now();
        std::vector<std::string> command{options.compiler};command.insert(command.end(),options.flags.begin(),options.flags.end());
        command.insert(command.end(),{"-std=c++17","-ffp-contract=off"});
        if(!active_pch.empty())command.insert(command.end(),{"-include-pch",active_pch.string()});
        command.insert(command.end(),{"-x","c++","-fsyntax-only","-Xclang","-ast-dump=json","-MD","-MF",ast_dependency_file.string(),"-MT","schgen_audit_deps",path.string()});
        std::unique_lock<std::mutex> projection_lock(projection_slots[index%options.projection_slots],std::defer_lock);
        AuditAstProcessTiming ast_timing;
        auto compiled=run_audit_ast_process(command,path.string()+" compiler AST",options.timeout,projection_lock,&ast_timing);
        timing.first_byte_seconds=ast_timing.first_byte_seconds;
        timing.projection_wait_seconds=ast_timing.projection_wait_seconds;
        timing.parsing_seconds=ast_timing.parsing_seconds;
        timing.ast_seconds=elapsed(start);start=Clock::now();
        if(compiled.process.exit_code!=0)throw AuditSyntaxError(path.string()+": C++ compiler failed ("+std::to_string(compiled.process.exit_code)+")\n"+compiled.process.stderr_text);
        unchanged(index);unchanged_dependencies(watched);
        JsonNode ast=std::move(*compiled.ast);
        if(text(ast,"kind")!="TranslationUnitDecl")throw AuditSyntaxError(path.string()+": compiler did not return a translation-unit AST");
        CppSourceCensus local;
        Visitor visitor{relative.generic_string(),path.string(),source_snapshots[index],local,{},{},{},{},{}};
        visitor.index_lines();visitor.index(ast);visitor.visit(ast);visitor.finish();
        ast=JsonNode{};projection_lock.unlock();
        timing.visitor_seconds=elapsed(start);start=Clock::now();
        std::set<std::filesystem::path> ast_graph;
        if(std::filesystem::is_regular_file(ast_dependency_file)){
            ast_graph=audit_detail::dependency_paths(model_checks::read(ast_dependency_file));
            if(!ast_graph.count(path))throw AuditSyntaxError(path.string()+": compiler dependency graph omitted source");
            timing.dependency_seconds=0;
        }else{
            ast_graph=discover_dependencies(path);
            timing.dependency_seconds=elapsed(start);
        }
        start=Clock::now();
        for(const auto& probe:absent_probes[index])
            if(ast_graph.count(probe)||std::filesystem::exists(probe))
                throw AuditSyntaxError(path.string()+": dependency graph changed during audit");
        record_graph_dependencies(ast_graph,watched,watched_paths);
        unchanged(index);unchanged_dependencies(watched);
        timing.snapshot_seconds=elapsed(start);start=Clock::now();
        command={options.compiler};command.insert(command.end(),options.flags.begin(),options.flags.end());
        command.insert(command.end(),{"-std=c++17","-ffp-contract=off","-x","c++","-E","-dD","-MD","-MF",pre_dependency_file.string(),"-MT","schgen_audit_deps",path.string()});
        const auto expanded=run_process(command,options.timeout);
        if(expanded.exit_code!=0)throw AuditSyntaxError(path.string()+": C++ preprocessing failed\n"+expanded.stderr_text);
        unchanged(index);unchanged_dependencies(watched);
        const auto pre_graph=audit_detail::dependency_paths(model_checks::read(pre_dependency_file));
        if(active_pch.empty()){
            if(pre_graph!=ast_graph)throw AuditSyntaxError(path.string()+": dependency graph changed during audit");
        }else{
            if(!graphs_equal_modulo_pch(ast_graph,pre_graph,pch_deps))
                throw AuditSyntaxError(path.string()+": dependency graph changed during audit");
            record_graph_dependencies(pre_graph,watched,watched_paths);
            unchanged_dependencies(watched);
        }
        macros(expanded.stdout_text,path,relative.generic_string(),local);
        timing.preprocessing_seconds=elapsed(start);
        dependency_graphs[index]=pre_graph;
        local.n_files=1;
        return local;
    };
    const auto merge=[&](CppSourceCensus local){
        result.constants.insert(result.constants.end(),local.constants.begin(),local.constants.end());
        result.functions.insert(local.functions.begin(),local.functions.end());
        result.quantization.insert(result.quantization.end(),local.quantization.begin(),local.quantization.end());
        result.n_files+=local.n_files;
    };
    std::vector<CppSourceCensus> completed(files.size());
    audit_detail::for_each_input(files.size(),options.workers,[&](std::size_t i){completed[i]=scan_one(i);});
    for(auto& census:completed)merge(std::move(census));
    for(std::size_t i=0;i<files.size();++i)unchanged(i);
    unchanged_dependencies(dependencies);
    unchanged_sdk_dependencies(sdk_dependencies);
    audit_detail::for_each_input(files.size(),options.workers,[&](std::size_t i) {
        const auto path=std::filesystem::absolute(root/relative_paths[i]).lexically_normal();
        const auto start=Clock::now();
        if(discover_dependencies(path)!=dependency_graphs[i])
            throw AuditSyntaxError(path.string()+": dependency graph changed during audit");
        timings[i].final_dependency_seconds=elapsed(start);
    });
    for(std::size_t i=0;i<files.size();++i)unchanged(i);
    unchanged_dependencies(dependencies);
    unchanged_sdk_dependencies(sdk_dependencies);
    if(options.timings)*options.timings=std::move(timings);
    return result;
}
NativeAuditResult check_native_audits(const CppSourceCensus& census,const NativeLedger& ledger,const NativeQuantizations& quantize){
    if(!census.n_files||(census.constants.empty()&&census.functions.empty()))throw std::invalid_argument("native audit cannot pass an empty source census");
    NativeAuditResult r;r.n_files=census.n_files;r.n_constants=census.constants.size();const auto state=ledger.audit_state();r.problems=state.problems;
    std::set<std::string> covered,constants,transforms;std::map<std::string,std::size_t> constant_counts;
    for(const auto& d:state.declarations){covered.insert(d.covers.begin(),d.covers.end());if(!d.repeated&&!state.recorded.count(d.name))r.absent.push_back(d.name);}
    for(const auto& c:census.constants){constants.insert(c.symbol);++constant_counts[c.symbol];if(!covered.count(c.symbol)){if(c.buried)r.buried.push_back(c.site+" "+c.symbol);else r.undeclared.push_back(c.symbol);}}
    for(const auto& [symbol,count]:constant_counts)if(count>1&&covered.count(symbol))r.problems.push_back("ambiguous constant cover "+symbol);
    for(const auto& cover:covered)if(!constants.count(cover))r.stale.push_back("constant "+cover);
    for(const auto& d:quantize.declarations()){++r.n_transforms;transforms.insert(d.symbol);if(!census.functions.count(d.symbol))r.stale.push_back("transform "+d.symbol);}
    for(const auto& site:census.quantization)if(!transforms.count(site.function)||site.detector=="banned-constant"||site.detector=="banned-call")r.unregistered_quantization.push_back(site.site+" ["+site.detector+"] "+site.function);
    for(auto* rows:{&r.absent,&r.undeclared,&r.buried,&r.stale,&r.unregistered_quantization}){std::sort(rows->begin(),rows->end());rows->erase(std::unique(rows->begin(),rows->end()),rows->end());}
    r.ok=r.absent.empty()&&r.undeclared.empty()&&r.buried.empty()&&r.stale.empty()&&r.problems.empty()&&r.unregistered_quantization.empty();return r;
}
NativeAuditResult check_native_audits(const std::filesystem::path& root,const std::vector<CppAuditSource>& files,const NativeLedger& ledger,const NativeQuantizations& quantize,const CppAuditOptions& options){
    if(options.timings)return check_native_audits(scan_cpp_audit_sources(root,files,options),ledger,quantize);
    static std::mutex guard;
    static std::map<std::string,std::shared_ptr<const CppSourceCensus>> scanned;
    std::string key=std::filesystem::absolute(root).lexically_normal().string()+'\n'+options.compiler+'\n';
    for(const auto& flag:options.flags)key+=flag+'\n';
    for(const auto& file:files){
        const auto path=std::filesystem::absolute(root/std::filesystem::path(file.path)).lexically_normal();
        if(!std::filesystem::is_regular_file(path))throw std::runtime_error("native audit source is missing/not a file: "+path.string());
        const auto bytes=model_checks::read(path);
        key+=file.path+'\n'+std::to_string(bytes.size())+'\n'+bytes;
    }
    const std::lock_guard<std::mutex> lock(guard);
    auto found=scanned.find(key);
    if(found==scanned.end())found=scanned.emplace(key,std::make_shared<const CppSourceCensus>(scan_cpp_audit_sources(root,files,options))).first;
    return check_native_audits(*found->second,ledger,quantize);
}
std::string NativeAuditResult::summary()const{
    std::vector<std::string> lines={"NATIVE POLICY AUDIT: "+std::string(ok?"PASS":"FAIL")+" — "+std::to_string(n_files)+" C++ files, "+std::to_string(n_constants)+" constants, "+std::to_string(n_transforms)+" registered transforms"};
    const auto rows=[&](const char* kind,const auto& values){for(const auto& value:values)lines.push_back(std::string("  ")+kind+": "+value);};
    rows("DECLARED BUT ABSENT",absent);rows("UNREGISTERED CONSTANT",undeclared);rows("BURIED CONSTANT",buried);rows("STALE COVER",stale);rows("LEDGER PROBLEM",problems);rows("UNREGISTERED QUANTIZATION",unregistered_quantization);return model_checks::join(lines);
}
} // namespace schgen
