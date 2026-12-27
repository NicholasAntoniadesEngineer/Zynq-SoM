#include "schgen/model3d.hpp"
#include "render_models_internal.hpp"
#include "audit_parallel_internal.hpp"
#include <cstdlib>
#include <limits>
#include <regex>
#include <string_view>

namespace schgen {
namespace fs=std::filesystem;
namespace {
using namespace render_models_detail;
using Pair=std::pair<double,double>;
std::optional<Model3dBox> bounds(const std::vector<Pair>& pts) {
    if (pts.empty()) return std::nullopt;
    Model3dBox b{pts.front().first,pts.front().second,pts.front().first,pts.front().second};
    for (const auto& [x,y]:pts) { if (!std::isfinite(x)||!std::isfinite(y)) throw std::runtime_error("non-finite model3d bounds"); b[0]=std::min(b[0],x); b[1]=std::min(b[1],y); b[2]=std::max(b[2],x); b[3]=std::max(b[3],y); }
    return b;
}
constexpr double pin_depth=0.2,hole_slack=0.3;
struct PinTransform {
    bool collect = false;
    double unit = 1, sx = 1, sy = 1, sz = 1;
    double ox = 0, oy = 0, oz = 0;
    double cos_th = 1, sin_th = 0;
};
struct ModelScan {
    bool has_point = false;
    Model3dBox box{};
    std::vector<Pair> pins;
};
bool is_ascii_digit(char c) { return c >= '0' && c <= '9'; }
bool is_ascii_space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f'; }
bool is_step_num_char(char c) { return is_ascii_digit(c) || c == '-' || c == '+' || c == '.' || c == 'E'; }
double parse_token_double(std::string_view sv, std::size_t start, std::size_t stop) {
    double v = 0;
    const auto res = std::from_chars(sv.data() + start, sv.data() + stop, v);
    if (res.ec == std::errc{} && res.ptr == sv.data() + stop && std::isfinite(v)) return v;
    char* ep = nullptr;
    v = std::strtod(sv.data() + start, &ep);
    if (ep == sv.data() + stop && std::isfinite(v)) return v;
    return number(std::string(sv.substr(start, stop - start)));
}
void record_point(ModelScan& out, const PinTransform& pin, double x, double y, double z) {
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) throw std::runtime_error("non-finite model3d bounds");
    if (!out.has_point) {
        out.box = {x, y, x, y};
        out.has_point = true;
    } else {
        out.box[0] = std::min(out.box[0], x);
        out.box[1] = std::min(out.box[1], y);
        out.box[2] = std::max(out.box[2], x);
        out.box[3] = std::max(out.box[3], y);
    }
    if (pin.collect && !(z * pin.unit * pin.sz + pin.oz >= -pin_depth)) {
        const double px = x * pin.unit * pin.sx;
        const double py = y * pin.unit * pin.sy;
        out.pins.emplace_back(pin.ox + px * pin.cos_th + py * pin.sin_th,
                              -(pin.oy - px * pin.sin_th + py * pin.cos_th));
    }
}
void scan_wrl_block(std::string_view sv, std::size_t start, std::size_t end, const PinTransform& pin, ModelScan& out) {
    double triple[3]{};
    std::size_t count = 0;
    for (std::size_t q = start; q < end;) {
        const bool neg = sv[q] == '-' && q + 1 < end && is_ascii_digit(sv[q + 1]);
        if (!neg && !is_ascii_digit(sv[q])) { ++q; continue; }
        const std::size_t token_start = q;
        if (neg) ++q;
        while (q < end && is_ascii_digit(sv[q])) ++q;
        if (q < end && sv[q] == '.') {
            ++q;
            while (q < end && is_ascii_digit(sv[q])) ++q;
        }
        if (q < end && sv[q] == 'e') {
            std::size_t exp = q + 1;
            if (exp < end && sv[exp] == '-') ++exp;
            if (exp < end && is_ascii_digit(sv[exp])) {
                q = exp + 1;
                while (q < end && is_ascii_digit(sv[q])) ++q;
            }
        }
        triple[count++] = parse_token_double(sv, token_start, q);
        if (count == 3) {
            record_point(out, pin, triple[0], triple[1], triple[2]);
            count = 0;
        }
    }
}
void scan_wrl(std::string_view sv, const PinTransform& pin, ModelScan& out) {
    const std::string_view keyword = "point";
    for (std::size_t pos = 0; pos < sv.size();) {
        const std::size_t found = sv.find(keyword, pos);
        if (found == std::string_view::npos) break;
        std::size_t p = found + keyword.size();
        while (p < sv.size() && is_ascii_space(sv[p])) ++p;
        if (p >= sv.size() || sv[p] != '[') { pos = found + keyword.size(); continue; }
        const std::size_t start = p + 1;
        const std::size_t end = sv.find(']', start);
        if (end == std::string_view::npos) break;
        scan_wrl_block(sv, start, end, pin, out);
        pos = end + 1;
    }
}
bool match_step_span(std::string_view sv, std::size_t& p, char delim, std::size_t& s, std::size_t& e) {
    s = p;
    while (p < sv.size() && is_step_num_char(sv[p])) ++p;
    e = p;
    if (e == s || p >= sv.size() || sv[p] != delim) return false;
    ++p;
    return true;
}
void scan_step(std::string_view sv, const PinTransform& pin, ModelScan& out) {
    const std::string_view tag = "CARTESIAN_POINT(";
    for (std::size_t pos = 0; pos < sv.size();) {
        const std::size_t found = sv.find(tag, pos);
        if (found == std::string_view::npos) break;
        std::size_t p = found + tag.size();
        pos = p;
        if (p >= sv.size() || sv[p] != '\'') continue;
        const std::size_t quote_end = sv.find('\'', p + 1);
        if (quote_end == std::string_view::npos) break;
        p = quote_end + 1;
        if (p + 1 >= sv.size() || sv[p] != ',' || sv[p + 1] != '(') continue;
        p += 2;
        std::size_t s0 = 0, e0 = 0, s1 = 0, e1 = 0, s2 = 0, e2 = 0;
        if (!match_step_span(sv, p, ',', s0, e0) ||
            !match_step_span(sv, p, ',', s1, e1) ||
            !match_step_span(sv, p, ')', s2, e2) ||
            p >= sv.size() || sv[p] != ')') continue;
        record_point(out, pin,
                     parse_token_double(sv, s0, e0),
                     parse_token_double(sv, s1, e1),
                     parse_token_double(sv, s2, e2));
        pos = p + 1;
    }
}
ModelScan scan_model(const std::string& text, bool wrl, const PinTransform& pin) {
    ModelScan out;
    const std::string_view sv(text);
    if (wrl) scan_wrl(sv, pin, out);
    else scan_step(sv, pin, out);
    return out;
}
struct Hole { std::string name; double x,y,drill; };
std::vector<Hole> holes(const std::string& text) {
    std::vector<Hole> out;
    if (text.find("thru_hole")==text.npos) return out;
    static const std::regex pad(R"rx(\(pad\s+"([^"]*)"\s+thru_hole\s+\S+\s+\(at\s+(-?[\d.]+)\s+(-?[\d.]+)(?:\s+[-\d.]+)?\)\s+\(size\s+[-\d.]+\s+[-\d.]+\)\s+\(drill\s+(?:oval\s+)?([\d.]+)(?:\s+([\d.]+))?)rx");
    for (std::sregex_iterator i(text.begin(),text.end(),pad),last;i!=last;++i)
        out.push_back({(*i)[1].str(),number((*i)[2]),number((*i)[3]),std::max(number((*i)[4]),(*i)[5].matched?number((*i)[5]):0.0)});
    return out;
}
std::optional<Pair> fab_xy(const std::string& text) {
    static const std::regex element(R"(\(fp_(?:line|rect|poly|circle)\b)"), xy(R"(\((?:start|end|center|mid|xy)\s+(-?[\d.]+)\s+(-?[\d.]+)\))");
    std::vector<Pair> pts; std::size_t start=0; std::smatch m;
    while (start<text.size() && std::regex_search(text.begin()+static_cast<std::ptrdiff_t>(start),text.end(),m,element)) {
        start+=static_cast<std::size_t>(m.position()); auto end=start; int depth=0;
        for (;end<text.size();++end) { if (text[end]=='(') ++depth; else if (text[end]==')' && --depth==0) break; }
        const auto block=text.substr(start,end-start+1); start=std::min(end+1,text.size());
        if (block.find("\"F.Fab\"")==block.npos) continue;
        for (std::sregex_iterator i(block.begin(),block.end(),xy),last;i!=last;++i) pts.emplace_back(number((*i)[1]),number((*i)[2]));
    }
    const auto b=bounds(pts); if (!b) return std::nullopt;
    return Pair{(*b)[2]-(*b)[0],(*b)[3]-(*b)[1]};
}
std::optional<Model3dBox> pads(const std::string& text) {
    static const std::regex pad(R"rx(\(pad\s+"[^"]*"\s+\S+\s+\S+\s+\(at\s+(-?[\d.]+)\s+(-?[\d.]+)(?:\s+[-\d.]+)?\)\s+\(size\s+(-?[\d.]+)\s+(-?[\d.]+)\))rx");
    std::vector<Pair> pts;
    for (std::sregex_iterator i(text.begin(),text.end(),pad),last;i!=last;++i) {
        const double x=number((*i)[1]),y=number((*i)[2]),w=number((*i)[3]),h=number((*i)[4]);
        pts.emplace_back(x-w/2,y-h/2); pts.emplace_back(x+w/2,y+h/2);
    }
    return bounds(pts);
}
std::array<double,3> xyz(const std::string& text,const std::string& tag,std::array<double,3> fallback) {
    const std::regex re("\\("+tag+R"(\s*\(xyz\s+(-?[\d.]+)\s+(-?[\d.]+)\s+(-?[\d.]+)\))"); std::smatch m;
    return std::regex_search(text,m,re)?std::array<double,3>{number(m[1]),number(m[2]),number(m[3])}:fallback;
}
std::string keys(const std::map<std::string,std::string>& m) {
    std::vector<std::string> v; for (const auto& kv:m) v.push_back(kv.first); return join(v,", ");
}
void judge(Model3dGeometry& g,const std::vector<Hole>& drilled,const std::array<double,3>& off) {
    using namespace render_models_detail;
    if (!g.model_box) return;
    const double w=(*g.model_box)[2]-(*g.model_box)[0],h=(*g.model_box)[3]-(*g.model_box)[1];
    if (g.fab_xy && g.fab_xy->first>0 && g.fab_xy->second>0) {
        const double rw=w/g.fab_xy->first,rh=h/g.fab_xy->second;
        if (!(rw>=0.5&&rw<=2&&rh>=0.5&&rh<=2)) g.misfit="model "+fixed(w,1)+"x"+fixed(h,1)+" mm vs footprint body "+fixed(g.fab_xy->first,1)+"x"+fixed(g.fab_xy->second,1)+" mm (ratio "+fixed(rw,2)+","+fixed(rh,2)+" outside [0.5,2.0])";
    }
    if (g.pad_box) {
        const auto& p=*g.pad_box; const auto& m=*g.model_box;
        const double pa=(p[2]-p[0])*(p[3]-p[1]);
        if (pa>0) {
            const double frac=std::max(0.0,std::min(m[2],p[2])-std::max(m[0],p[0]))*std::max(0.0,std::min(m[3],p[3])-std::max(m[1],p[1]))/pa;
            if (frac<0.2) g.misplaced="body ("+fixed(m[0],1)+","+fixed(m[1],1)+")..("+fixed(m[2],1)+","+fixed(m[3],1)+") mm overlaps the pad area only "+fixed(frac*100,0)+"% (needs >=20%); model offset ("+fixed(off[0],2)+","+fixed(off[1],2)+") plants the body off its pads";
        }
    }
    if (drilled.empty()||g.tilted||g.pins.empty()) return;
    std::vector<std::string> empty;
    for (const auto& hole:drilled) {
        double nearest=std::numeric_limits<double>::infinity();
        for (const auto& [x,y]:g.pins) nearest=std::min(nearest,std::hypot(hole.x-x,hole.y-y));
        if (nearest>hole.drill/2+hole_slack) empty.push_back(hole.name+" ("+fixed(nearest,2)+" mm from the nearest pin)");
    }
    if (!empty.empty()) g.unseated=std::to_string(empty.size())+" of "+std::to_string(drilled.size())+" drilled pads have no model pin through them: "+join(empty,", ")+"; the model is turned or offset against its footprint";
}
Model3dGeometry place(const std::string& clause,const std::string& model_text,const std::string& extension,std::array<double,3>& off,bool collect_pins) {
    using namespace render_models_detail;
    Model3dGeometry g;
    std::string ext=extension; std::transform(ext.begin(),ext.end(),ext.begin(),[](unsigned char c){return static_cast<char>(std::tolower(c));});
    const bool wrl=ext==".wrl";
    auto scale=xyz(clause,"scale",{1,1,1}); for (auto& s:scale) if (s==0) s=1;
    const auto turn=xyz(clause,"rotate",{0,0,0});
    auto rz=std::fmod(turn[2],360); if (rz<0) rz+=360;
    off=xyz(clause,"offset",{0,0,0}); const double unit=wrl?2.54:1;
    const double th=rz*(std::acos(-1.0)/180),cos_th=std::cos(th),sin_th=std::sin(th);
    const bool is_tilted=turn[0]!=0||turn[1]!=0;
    const PinTransform pin{collect_pins&&!is_tilted,unit,scale[0],scale[1],scale[2],off[0],off[1],off[2],cos_th,sin_th};
    auto scan=scan_model(model_text,wrl,pin);
    if (!scan.has_point) return g;
    const auto& b=scan.box;
    double w=(b[2]-b[0])*unit*std::abs(scale[0]),h=(b[3]-b[1])*unit*std::abs(scale[1]);
    const double cx=(b[0]+b[2])/2*unit*scale[0],cy=(b[1]+b[3])/2*unit*scale[1];
    const double rcx=cx*cos_th+cy*sin_th,rcy=-cx*sin_th+cy*cos_th;
    if (std::fmod(rz,180)==90) std::swap(w,h);
    else if(std::fmod(rz,90)!=0) {
        const double cosine=std::abs(cos_th),sine=std::abs(sin_th);
        const double rotated_w=w*cosine+h*sine;
        h=w*sine+h*cosine;w=rotated_w;
    }
    g.model_xy=Pair{w,h}; g.model_box=Model3dBox{off[0]+rcx-w/2,off[1]+rcy-h/2,off[0]+rcx+w/2,off[1]+rcy+h/2};
    for (const auto v:*g.model_box) if (!std::isfinite(v)) throw std::runtime_error("non-finite transformed model geometry");
    g.tilted=is_tilted;
    g.pins=std::move(scan.pins);
    return g;
}
std::string read_file_fast(const fs::path& p) {
    std::ifstream f(p, std::ios::binary | std::ios::ate);
    if (!f) throw std::runtime_error("cannot read " + p.string());
    const auto sz = f.tellg();
    if (sz < 0) return render_models_detail::read(p);
    std::string s(static_cast<std::size_t>(sz), '\0');
    f.seekg(0);
    if (sz > 0 && !f.read(s.data(), sz)) throw std::runtime_error("cannot read " + p.string());
    return s;
}
struct FootprintCheck {
    std::string mpn;
    bool covered = false, missing = false, tilted = false;
    std::optional<std::string> unmatched, broken, misfit, misplaced, unseated, invalid;
};
FootprintCheck check_one_footprint(const fs::path& mod,const fs::path& root,const fs::path& md) {
    static const std::regex model(R"rx(\(model\s+"([^"]*)")rx");
    FootprintCheck out; out.mpn=mod.parent_path().filename().string();
    const auto text=read_file_fast(mod); std::smatch m;
    if (!std::regex_search(text,m,model)) { out.missing=true; out.unmatched="no (model ...) clause"; return out; }
    const auto raw=m[1].str(); const auto path=resolve_model3d_path(raw,md,root);
    if (!path || !fs::is_regular_file(*path)) { out.broken=raw; out.unmatched="model path does not resolve: "+raw; return out; }
    out.covered=true;
    std::vector<Model3dSource> sources{{text.substr(static_cast<std::size_t>(m.position()+m.length()),500),{},{}}};
    std::vector<fs::path> files{*path};
    for (auto rest=m.suffix().first;std::regex_search(rest,text.cend(),m,model);rest=m.suffix().first) {
        const auto more=resolve_model3d_path(m[1].str(),md,root);
        if (!more || !fs::is_regular_file(*more)) { out.broken=m[1].str(); continue; }
        sources.push_back({std::string(m.suffix().first,std::min(m.suffix().first+500,text.cend())),{},{}});
        files.push_back(*more);
    }
    try {
        for (std::size_t i=0;i<sources.size();++i) { sources[i].text=read_file_fast(files[i]); sources[i].extension=files[i].extension().string(); }
        const auto g=measure_models3d(text,sources);
        if (!g.model_xy) out.invalid="no finite STEP/WRL coordinate envelope";
        if (g.misfit) out.misfit=*g.misfit;
        if (g.misplaced) out.misplaced=*g.misplaced;
        if (g.unseated) out.unseated=*g.unseated;
        if (g.tilted) out.tilted=true;
    } catch (const std::exception& e) { out.invalid=e.what(); }
    return out;
}
Model3dResult merge_model3d_results(const std::vector<FootprintCheck>& slots) {
    Model3dResult r; r.total=slots.size();
    for (const auto& s:slots) {
        if (s.covered) ++r.covered;
        if (s.missing) r.missing.push_back(s.mpn);
        if (s.tilted) r.tilted.push_back(s.mpn);
        if (s.unmatched) r.unmatched[s.mpn]=*s.unmatched;
        if (s.broken) r.broken[s.mpn]=*s.broken;
        if (s.misfit) r.misfit[s.mpn]=*s.misfit;
        if (s.misplaced) r.misplaced[s.mpn]=*s.misplaced;
        if (s.unseated) r.unseated[s.mpn]=*s.unseated;
        if (s.invalid) r.invalid[s.mpn]=*s.invalid;
    }
    r.ok=r.broken.empty()&&r.missing.empty()&&r.misplaced.empty()&&r.unseated.empty()&&r.invalid.empty();
    return r;
}
}
Model3dGeometry measure_model3d(const std::string& footprint,const std::string& clause,const std::string& model_text,const std::string& extension) {
    const auto fab=fab_xy(footprint); const auto pad_box=pads(footprint);
    const auto drilled=holes(footprint);
    std::array<double,3> off{};
    Model3dGeometry g=place(clause,model_text,extension,off,!drilled.empty());
    g.fab_xy=fab; g.pad_box=pad_box;
    judge(g,drilled,off);
    return g;
}
Model3dGeometry measure_models3d(const std::string& footprint,const std::vector<Model3dSource>& models) {
    if (models.empty()) throw std::invalid_argument("model3d: no model to measure");
    const auto fab=fab_xy(footprint); const auto pad_box=pads(footprint);
    const auto drilled=holes(footprint);
    const bool collect_pins=!drilled.empty();
    std::array<double,3> first{};
    Model3dGeometry g=place(models.front().clause,models.front().text,models.front().extension,first,collect_pins);
    g.fab_xy=fab; g.pad_box=pad_box;
    for (std::size_t i=1;i<models.size();++i) {
        std::array<double,3> off{};
        const Model3dGeometry next=place(models[i].clause,models[i].text,models[i].extension,off,collect_pins);
        if (!next.model_box) { g.model_xy.reset(); g.model_box.reset(); break; }
        if (!g.model_box) break;
        auto& box=*g.model_box; const auto& more=*next.model_box;
        box={std::min(box[0],more[0]),std::min(box[1],more[1]),std::max(box[2],more[2]),std::max(box[3],more[3])};
        g.model_xy=Pair{box[2]-box[0],box[3]-box[1]};
        g.tilted=g.tilted||next.tilted;
        g.pins.insert(g.pins.end(),next.pins.begin(),next.pins.end());
    }
    judge(g,drilled,first);
    return g;
}
std::string Model3dResult::line() const {
    std::string s="3D MODELS: "+std::to_string(covered)+"/"+std::to_string(total)+" footprints";
    if (!unmatched.empty()) s+="; "+std::to_string(unmatched.size())+" unmatched: ["+keys(unmatched)+"]";
    for (const auto& entry:std::vector<std::pair<std::string,const std::map<std::string,std::string>*>>{{"MISFIT",&misfit},{"MISPLACED",&misplaced},{"UNSEATED",&unseated},{"INVALID",&invalid}})
        if (!entry.second->empty()) s+="; "+std::to_string(entry.second->size())+" "+entry.first+": ["+keys(*entry.second)+"]";
    return s;
}
std::string Model3dResult::report() const {
    std::string out="3D model coverage gate (custom footprints reference a stock KiCad 3D model that EXISTS on disk)\n"+std::string(72,'=')+"\nSTATUS: SOFT — gaps are reported, never fail the board (some bespoke parts have no faithful stock body)\n"+std::to_string(covered)+"/"+std::to_string(total)+" custom footprints have a resolving 3D model";
    auto section=[&](const auto& m,const std::string& name,const std::string& suffix) {
        if (m.empty()) return;
        out+="\n\n"+name+" ("+std::to_string(m.size())+")"+suffix;
        for (const auto& [k,v]:m) out+="\n  "+k+": "+v;
    };
    section(unmatched,"UNMATCHED"," — no model (a wrong body is worse than none):");
    if (unmatched.empty()) out+="\nunmatched: none — every custom footprint has a model";
    section(misfit,"MISFIT"," — model resolves but does NOT match the footprint body (LAW):");
    section(misplaced,"MISPLACED"," — HARD: model body planted off its pads (offset bug, LAW 5/6):");
    section(unseated,"UNSEATED"," — HARD: model pins do not pass through the footprint's drilled pads:");
    if (!tilted.empty()) { out+="\n\nPINS NOT CHECKED, model tilted about X or Y ("+std::to_string(tilted.size())+"):"; for (const auto& m:tilted) out+="\n  "+m; }
    section(broken,"BROKEN"," — (model ...) path does not resolve to a file on disk:");
    if (!missing.empty()) { out+="\n\nMISSING (model ...) clause ("+std::to_string(missing.size())+"):"; auto v=missing; std::sort(v.begin(),v.end()); for (const auto& m:v) out+="\n  "+m; }
    section(invalid,"INVALID"," — HARD: model geometry cannot be measured:");
    return out;
}
fs::path default_model3d_directory() {
    for (const char* name:{"KICAD10_3DMODEL_DIR","KISYS3DMOD"}) if (const auto v=std::getenv(name);v&&*v) return v;
    return "/Applications/KiCad/KiCad.app/Contents/SharedSupport/3dmodels";
}
std::optional<fs::path> resolve_model3d_path(const std::string& raw,const fs::path& md,const fs::path& root) {
    using namespace render_models_detail;
    auto s=trim(raw);
    const std::string legacy_parts="${KIPRJMOD}/../parts/";
    if (s.rfind(legacy_parts,0)==0) {
        const auto rel=s.substr(legacy_parts.size());
        for (const auto& base : {root/"../parts",root/"../../library/parts",root/"../../../library/parts",root/"../library/parts",fs::current_path()/"library/parts"}) {
            std::error_code ec;
            const auto candidate=(base/rel).lexically_normal();
            if (fs::is_regular_file(candidate,ec)) return candidate;
        }
    }
    replace(s,"${KICAD10_3DMODEL_DIR}",md.string()); replace(s,"${KISYS3DMOD}",md.string()); replace(s,"${KIPRJMOD}",root.string());
    if (s.find('$')!=s.npos || !fs::path(s).is_absolute()) return std::nullopt;
    return fs::path(s);
}
Model3dResult check_model3d(const fs::path& parts,const fs::path& root,const fs::path& md) {
    if (!fs::is_directory(parts)) throw std::runtime_error("model3d parts directory not found: "+parts.string());
    std::vector<fs::path> mods;
    for (const auto& dir:fs::directory_iterator(parts)) if (dir.is_directory())
        for (const auto& file:fs::directory_iterator(dir.path())) if (file.path().extension()==".kicad_mod"&&file.is_regular_file()) mods.push_back(file.path());
    if (mods.empty()) throw std::runtime_error("model3d footprint inventory is empty: "+parts.string());
    std::sort(mods.begin(),mods.end());
    std::vector<FootprintCheck> slots(mods.size());
    const std::size_t workers=std::min<std::size_t>(8,default_native_audit_workers());
    audit_detail::for_each_input(mods.size(),workers,[&](std::size_t i) {
        slots[i]=check_one_footprint(mods[i],root,md);
    });
    return merge_model3d_results(slots);
}
Model3dResult run_model3d(const fs::path& parts,const fs::path& root,const fs::path& reports,const fs::path& md) {
    auto r=check_model3d(parts,root,md); render_models_detail::write(reports/"model3d.txt",r.report()+"\n"); return r;
}
}
