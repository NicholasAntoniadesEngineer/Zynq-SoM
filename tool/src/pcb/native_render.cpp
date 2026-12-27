#include "schgen/native_render.hpp"
#include "schgen/model3d.hpp"
#include "schgen/process.hpp"
#include "schgen/sexpr.hpp"
#include "render_models_internal.hpp"
#include "render_dimensions_internal.hpp"
#include <poppler/cpp/poppler-document.h>
#include <poppler/cpp/poppler-page.h>
#include <poppler/cpp/poppler-page-renderer.h>
#include <png.h>
#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <regex>
#include <set>
#include <string_view>
#include <unistd.h>

namespace schgen {
namespace fs=std::filesystem;
namespace {
using namespace render_models_detail;
struct Temp {
    fs::path path;
    Temp() {
        std::string pattern=(fs::temp_directory_path()/"schgen-native-render-XXXXXX").string();
        std::vector<char> b(pattern.begin(),pattern.end()); b.push_back('\0');
        const auto p=::mkdtemp(b.data()); if (!p) throw RenderError("cannot create render staging: "+std::string(std::strerror(errno))); path=p;
    }
    Temp(const Temp&)=delete; Temp& operator=(const Temp&)=delete;
    ~Temp() { std::error_code ec; fs::remove_all(path,ec); }
};
void dimensions(int w,int h) {
    if (w<=0||h<=0||w>32768||h>32768||static_cast<std::uint64_t>(w)*static_cast<std::uint64_t>(h)>100000000)
        throw RenderError("render dimensions exceed safe pixel limit");
}
void verify_png_signature(const fs::path& path) {
    const std::string_view expected("\x89PNG\r\n\x1a\n");
    std::error_code ec;
    const auto size = fs::file_size(path, ec);
    if (ec || size <= expected.size()) throw RenderError("invalid rendered PNG: empty or truncated");
    std::ifstream in(path, std::ios::binary);
    std::string header(expected.size(), '\0');
    if (!in || !in.read(header.data(), static_cast<std::streamsize>(header.size())) || header != expected) {
        throw RenderError("invalid rendered PNG: bad PNG signature");
    }
}
struct StagedPngFile {
    fs::path path;
    bool committed = false;
    explicit StagedPngFile(const fs::path& target) {
        if (!target.parent_path().empty()) fs::create_directories(target.parent_path());
        std::string pattern = target.string() + ".tmp.XXXXXX";
        const int fd = ::mkstemp(pattern.data());
        if (fd < 0) throw RenderError("cannot create PNG staging file: " + std::string(std::strerror(errno)));
        ::close(fd);
        path = pattern;
    }
    StagedPngFile(const StagedPngFile&) = delete;
    StagedPngFile& operator=(const StagedPngFile&) = delete;
    ~StagedPngFile() {
        if (!committed && !path.empty()) ::unlink(path.c_str());
    }
};
std::pair<int,int> validate_png(const fs::path& path,int width,int height,bool exact=true) {
    png_image im{}; im.version=PNG_IMAGE_VERSION;
    if (!png_image_begin_read_from_file(&im,path.c_str())) { const std::string error=im.message; png_image_free(&im); throw RenderError("invalid rendered PNG: "+error); }
    struct Free { png_image& im; ~Free(){png_image_free(&im);} } guard{im};
    if (im.width==0||im.height==0||im.width>static_cast<unsigned>(width)||im.height>static_cast<unsigned>(height)||
        (exact&&(im.width!=static_cast<unsigned>(width)||im.height!=static_cast<unsigned>(height)))) throw RenderError("rendered PNG dimensions exceed request");
    im.format=PNG_FORMAT_RGBA; std::vector<png_byte> pixels(PNG_IMAGE_SIZE(im));
    if (!png_image_finish_read(&im,nullptr,pixels.data(),0,nullptr)) throw RenderError("invalid rendered PNG pixels: "+std::string(im.message));
    return {static_cast<int>(im.width),static_cast<int>(im.height)};
}
std::string cli(const NativeRenderOptions& o) {
    if (o.timeout.count()<=0) throw RenderError("render timeout must be positive");
    const auto exe=find_executable(o.kicad_cli); if (!exe) throw RenderError("kicad-cli not found; native KiCad 9+ is required"); return exe->string();
}
int major(const std::string& exe,const NativeRenderOptions& o) {
    const auto r=run_process({exe,"version"},std::min(o.timeout,std::chrono::milliseconds(20000))); std::smatch m;
    if (r.exit_code!=0||!std::regex_search(r.stdout_text,m,std::regex(R"((\d+)\.)"))) throw RenderError("cannot determine native KiCad version: "+r.stderr_text);
    const int v=std::stoi(m[1]); if (v<9) throw RenderError("native KiCad 9+ is required"); return v;
}
std::string diagnostic(const ProcessResult& r) {
    const auto& s=r.stderr_text.empty()?r.stdout_text:r.stderr_text;
    return "exit="+std::to_string(r.exit_code)+": "+s.substr(s.size()>200?s.size()-200:0);
}
fs::path source_project(const fs::path& pcb,const Render3dOptions& o) {
    if (!fs::is_regular_file(pcb)) throw RenderError("PCB not found: "+pcb.string());
    if (!o.source_project_directory) return fs::canonical(pcb).parent_path();
    if (!fs::is_directory(*o.source_project_directory))
        throw RenderError("source project directory not found: "+o.source_project_directory->string());
    return fs::canonical(*o.source_project_directory);
}
std::optional<fs::path> resolve_parts_model_dir(const fs::path& project) {
    const std::array<fs::path, 7> candidates{
        project / "../parts",
        project / "../../library/parts",
        project / "../../../library/parts",
        project / "../library/parts",
        project / "library/parts",
        fs::current_path() / "library/parts",
        fs::current_path() / "parts",
    };
    for (const auto& candidate : candidates) {
        std::error_code ec;
        if (fs::is_directory(candidate, ec)) return fs::weakly_canonical(candidate, ec);
    }
    return std::nullopt;
}
std::string rewrite_parts_model_ref(const std::string& raw, const std::optional<fs::path>& parts_dir) {
    if (!parts_dir) return raw;
    for (const std::string& prefix : {std::string("${KIPRJMOD}/../parts/"), std::string("${KIPRJMOD}/../../library/parts/")}) {
        if (raw.rfind(prefix, 0) == 0) return (*parts_dir / raw.substr(prefix.size())).lexically_normal().string();
    }
    return raw;
}
fs::path stage_board(const fs::path& input,const fs::path& dir,const fs::path& project) {
    if (!fs::is_regular_file(input)) throw RenderError("PCB not found: "+input.string());
    const auto source=fs::absolute(input); const auto copy=dir/source.filename();
    const auto parts_dir=resolve_parts_model_dir(project);
    auto text=read(source);
    static const std::regex model(R"rx(\(model\s+"([^"]*)")rx");
    std::string rewritten; std::size_t last=0;
    for (std::sregex_iterator it(text.begin(),text.end(),model),end;it!=end;++it) {
        const auto& m=*it; const auto raw=m[1].str(); const auto pos=static_cast<std::size_t>(m.position(1));
        rewritten+=text.substr(last,pos-last);
        const std::string mapped=rewrite_parts_model_ref(raw,parts_dir);
        if (mapped!=raw) {
            auto absolute=mapped; replace(absolute,"\\","\\\\"); replace(absolute,"\"","\\\""); rewritten+=absolute;
        } else if (!raw.empty()&&raw.find('$')==raw.npos&&!fs::path(raw).is_absolute()) {
            auto absolute=(project/raw).lexically_normal().string(); replace(absolute,"\\","\\\\"); replace(absolute,"\"","\\\""); rewritten+=absolute;
        } else rewritten+=raw;
        last=pos+raw.size();
    }
    rewritten+=text.substr(last); write(copy,rewritten);
    auto pro=source; pro.replace_extension(".kicad_pro");
    if (fs::is_regular_file(pro)) write(dir/pro.filename(),read(pro));
    return copy;
}
fs::path model_directory(const Render3dOptions& o) {
    const auto md=o.model_directory?o.model_directory:find_render_model_directory();
    if (!md || !fs::is_directory(*md)) throw RenderError("KiCad 3D-model library not found; supply an installed model_directory");
    return fs::absolute(*md);
}
void required_models(const fs::path& pcb,const fs::path& project,const fs::path& md,int version,bool step) {
    const auto text=read(pcb); static const std::regex model(R"rx(\(model\s+"([^"]*)")rx");
    const auto parts_dir=resolve_parts_model_dir(project);
    std::vector<std::string> problems; std::set<fs::path> checked;
    for (std::sregex_iterator it(text.begin(),text.end(),model),end;it!=end;++it) {
        auto raw=rewrite_parts_model_ref((*it)[1].str(),parts_dir); replace(raw,"${KIPRJMOD}",project.string());
        replace(raw,"${KICAD"+std::to_string(version)+"_3DMODEL_DIR}",md.string()); replace(raw,"${KISYS3DMOD}",md.string());
        if (raw.find('$')!=raw.npos) { problems.push_back("unresolved required 3D asset variable: "+raw); continue; }
        auto p=fs::path(raw); if (!p.is_absolute()) p=project/p;
        if (!checked.insert(p.lexically_normal()).second) continue;
        if (!fs::is_regular_file(p)||fs::file_size(p)==0) { problems.push_back("required 3D asset missing or empty: "+p.string()); continue; }
        auto ext=p.extension().string(); std::transform(ext.begin(),ext.end(),ext.begin(),[](unsigned char c){return static_cast<char>(std::tolower(c));});
        if (ext==".wrl"||ext==".step"||ext==".stp") {
            try {
                const auto contents=read(p);
                if (!measure_model3d("","",contents,ext).model_xy) problems.push_back("required 3D asset has no measurable coordinates: "+p.string());
            } catch (const std::exception& e) { problems.push_back("required 3D asset cannot be measured: "+p.string()+": "+e.what()); }
        }
        if (step&&ext==".wrl") {
            auto substitute=p; substitute.replace_extension(".step");
            if (!fs::is_regular_file(substitute)) { substitute=p; substitute.replace_extension(".stp"); }
            if (!fs::is_regular_file(substitute)||fs::file_size(substitute)==0) problems.push_back("required STEP substitute missing: "+p.string());
        }
    }
    std::sort(problems.begin(),problems.end()); problems.erase(std::unique(problems.begin(),problems.end()),problems.end());
    if (!problems.empty()) throw RenderError(join(problems,"\n"));
}
std::vector<std::string> variables(const fs::path& project,const fs::path& md,int version) {
    return {"-D","KICAD"+std::to_string(version)+"_3DMODEL_DIR="+md.string(),"-D","KIPRJMOD="+project.string()};
}
struct RasterizedPage {
    poppler::image image;
    int width = 0, height = 0;
    double w_pt = 0, h_pt = 0;
};
RasterizedPage rasterize_pdf_page(const fs::path& pdf, int dpi) {
    if (dpi<1||dpi>2400) throw RenderError("render DPI must be in [1,2400]");
    if (!fs::is_regular_file(pdf)) throw RenderError("PDF not found: "+pdf.string());
    if (!poppler::page_renderer::can_render()) throw RenderError("installed Poppler has no native raster backend");
    const std::unique_ptr<poppler::document> doc(poppler::document::load_from_file(pdf.string()));
    if (!doc||doc->is_locked()||doc->pages()<1) throw RenderError("cannot open first PDF page: "+pdf.string());
    const std::unique_ptr<poppler::page> page(doc->create_page(0)); if (!page) throw RenderError("cannot load first PDF page");
    const auto rect=page->page_rect(); double w=rect.width(),h=rect.height();
    if (page->orientation()==poppler::page::landscape||page->orientation()==poppler::page::seascape) std::swap(w,h);
    if (!std::isfinite(w)||!std::isfinite(h)||w<=0||h<=0||w*dpi/72>32768||h*dpi/72>32768) throw RenderError("invalid PDF page dimensions");
    const int width=static_cast<int>(std::ceil(w*dpi/72)),height=static_cast<int>(std::ceil(h*dpi/72)); dimensions(width,height);
    poppler::page_renderer renderer; renderer.set_image_format(poppler::image::format_rgb24); renderer.set_paper_color(0xffffffff);
    renderer.set_render_hints(poppler::page_renderer::antialiasing|poppler::page_renderer::text_antialiasing);
    const auto im=renderer.render_page(page.get(),dpi,dpi,0,0,width,height);
    if (!im.is_valid()||im.width()!=width||im.height()!=height) throw RenderError("Poppler native page rendering failed");
    return {im, width, height, w, h};
}
std::string sexpr_text(const Sexpr& node) {
    if (const auto* s = std::get_if<std::string>(&node.v)) return *s;
    if (const auto* sym = std::get_if<Sexpr::Sym>(&node.v)) return sym->name;
    return {};
}
bool is_copper_layer_name(const std::string& layer) {
    return layer.size() > 3 && layer.compare(layer.size() - 3, 3, ".Cu") == 0;
}
struct CopperLayerInfo {
    int id = 0;
    std::size_t seq = 0;
    std::string layer;
    std::string kind;
};
std::vector<CopperLayerInfo> parse_copper_layers(const fs::path& pcb) {
    const auto root = sexpr_loads(read(pcb));
    const auto* root_list = std::get_if<SexprList>(&root.v);
    if (!root_list || root_list->empty() || sexpr_text(root_list->front()) != "kicad_pcb") {
        throw RenderError("invalid KiCad PCB file: " + pcb.string());
    }
    const SexprList* layers_list = nullptr;
    for (std::size_t i = 1; i < root_list->size(); ++i) {
        const auto* child = std::get_if<SexprList>(&(*root_list)[i].v);
        if (child && !child->empty() && sexpr_text(child->front()) == "layers") {
            layers_list = child;
            break;
        }
    }
    if (!layers_list) throw RenderError("PCB missing (layers ...) section: " + pcb.string());
    std::vector<CopperLayerInfo> copper;
    for (std::size_t i = 1; i < layers_list->size(); ++i) {
        const auto* entry = std::get_if<SexprList>(&(*layers_list)[i].v);
        if (!entry || entry->size() < 3) continue;
        const auto* id_num = std::get_if<double>(&(*entry)[0].v);
        if (!id_num || !std::isfinite(*id_num)) continue;
        const std::string layer = sexpr_text((*entry)[1]);
        const std::string kind = sexpr_text((*entry)[2]);
        if (!is_copper_layer_name(layer)) continue;
        copper.push_back({static_cast<int>(*id_num), copper.size(), layer, kind});
    }
    if (copper.empty()) throw RenderError("no copper layers found in PCB: " + pcb.string());
    std::sort(copper.begin(), copper.end(), [](const CopperLayerInfo& a, const CopperLayerInfo& b) {
        return a.id != b.id ? a.id < b.id : a.seq < b.seq;
    });
    return copper;
}
std::string sanitize_layer_filename(std::string layer) {
    for (char& ch : layer) {
        if (ch == '.') ch = '_';
    }
    return layer;
}
std::string two_digit_index(std::size_t index) {
    return index < 10 ? "0" + std::to_string(index) : std::to_string(index);
}
struct LayerRenderJob {
    std::string name;
    std::vector<std::string> layers;
};
std::vector<LayerRenderJob> build_layer_jobs(const std::vector<CopperLayerInfo>& copper) {
    std::vector<LayerRenderJob> jobs;
    std::vector<std::string> all_cu, signal_cu, power_cu;
    for (std::size_t i = 0; i < copper.size(); ++i) {
        const auto& info = copper[i];
        const std::string filename = "layer_" + two_digit_index(i + 1) + "_" + sanitize_layer_filename(info.layer) + ".png";
        jobs.push_back({filename, {info.layer, "Edge.Cuts"}});
        all_cu.push_back(info.layer);
        if (info.kind == "signal") signal_cu.push_back(info.layer);
        else if (info.kind == "power") power_cu.push_back(info.layer);
    }
    all_cu.push_back("Edge.Cuts");
    jobs.push_back({"all_layers_combined.png", std::move(all_cu)});
    if (signal_cu.size() >= 2) {
        signal_cu.push_back("Edge.Cuts");
        jobs.push_back({"all_signal_layers.png", std::move(signal_cu)});
    }
    if (!power_cu.empty()) {
        power_cu.push_back("Edge.Cuts");
        jobs.push_back({"all_power_layers.png", std::move(power_cu)});
    }
    return jobs;
}
struct PixelBounds {
    int x0 = 0, y0 = 0, width = 0, height = 0;
};
PixelBounds content_bounds(const poppler::image& im, bool crop_margins, int margin_px) {
    const int w = im.width(), h = im.height();
    if (!crop_margins) return {0, 0, w, h};
    if (im.format() != poppler::image::format_rgb24 || !im.const_data() || im.bytes_per_row() < w * 3) {
        throw RenderError("unexpected Poppler image format");
    }
    int min_x = w, min_y = h, max_x = -1, max_y = -1;
    const auto* base = reinterpret_cast<const unsigned char*>(im.const_data());
    const std::size_t stride = static_cast<std::size_t>(im.bytes_per_row());
    for (int y = 0; y < h; ++y) {
        const unsigned char* row = base + static_cast<std::size_t>(y) * stride;
        for (int x = 0; x < w; ++x) {
            const unsigned char r = row[x * 3];
            const unsigned char g = row[x * 3 + 1];
            const unsigned char b = row[x * 3 + 2];
            if (r < 252 || g < 252 || b < 252) {
                min_x = std::min(min_x, x);
                min_y = std::min(min_y, y);
                max_x = std::max(max_x, x);
                max_y = std::max(max_y, y);
            }
        }
    }
    if (max_x < min_x || max_y < min_y) return {0, 0, w, h};
    const int pad = std::max(0, margin_px);
    const int x0 = std::max(0, min_x - pad);
    const int y0 = std::max(0, min_y - pad);
    const int x1 = std::min(w, max_x + 1 + pad);
    const int y1 = std::min(h, max_y + 1 + pad);
    return {x0, y0, x1 - x0, y1 - y0};
}
void write_cropped_rgb_png(const poppler::image& im, const PixelBounds& bounds, const fs::path& png_path) {
    if (im.format() != poppler::image::format_rgb24 || !im.const_data() || im.bytes_per_row() < im.width() * 3) {
        throw RenderError("unexpected Poppler image format");
    }
    dimensions(bounds.width, bounds.height);
    png_image out{};
    out.version = PNG_IMAGE_VERSION;
    out.width = static_cast<png_uint_32>(bounds.width);
    out.height = static_cast<png_uint_32>(bounds.height);
    out.format = PNG_FORMAT_RGB;
    struct Free { png_image& image; ~Free() { png_image_free(&image); } } guard{out};
    const unsigned char* base = reinterpret_cast<const unsigned char*>(im.const_data())
                              + static_cast<std::size_t>(bounds.y0) * static_cast<std::size_t>(im.bytes_per_row())
                              + static_cast<std::size_t>(bounds.x0) * 3;
    if (!png_image_write_to_file(&out, png_path.c_str(), 0, base, static_cast<png_int_32>(im.bytes_per_row()), nullptr)) {
        throw RenderError("libpng PNG write failed: " + std::string(out.message));
    }
    validate_png(png_path, bounds.width, bounds.height, true);
}
LayerRenderImage render_single_layer_job(const std::string& exe, const fs::path& abs_pcb,
                                         const fs::path& tmp_dir, const fs::path& out_directory,
                                         const LayerRenderJob& job, const LayerRenderOptions& options) {
    const std::string csv = render_models_detail::join(job.layers, ",");
    const fs::path tmp_pdf = tmp_dir / (job.name + ".pdf");
    const fs::path tmp_png = tmp_dir / job.name;
    const std::vector<std::string> command{
        exe, "pcb", "export", "pdf", "--layers", csv, "--mode-single", "--check-zones", "-o", tmp_pdf.string(), abs_pcb.string()
    };
    const auto r = run_process(command, options.timeout);
    if (r.exit_code != 0 || !fs::is_regular_file(tmp_pdf)) {
        throw RenderError("kicad-cli pcb export pdf failed: " + diagnostic(r));
    }
    const auto raster = rasterize_pdf_page(tmp_pdf, options.dpi);
    const auto bounds = content_bounds(raster.image, options.crop_margins, options.margin_px);
    write_cropped_rgb_png(raster.image, bounds, tmp_png);
    const fs::path dest = out_directory / job.name;
    write(dest, read(tmp_png));
    return {job.name, job.layers, dest, bounds.width, bounds.height};
}
struct StagedView {
    std::string name;
    fs::path png;
};
double resolve_height_mm(const std::vector<StagedView>& staged, const render_dimensions_detail::BoardEnvelope& env) {
    if (env.width_mm <= 0.0 || env.depth_mm <= 0.0) return 0.0;
    double best = 0.0;
    for (const auto& sv : staged) {
        double span = 0.0;
        if (sv.name == "front" || sv.name == "back") span = env.width_mm;
        else if (sv.name == "left" || sv.name == "right") span = env.depth_mm;
        if (span <= 0.0) continue;
        best = std::max(best, render_dimensions_detail::estimate_view_height_mm(sv.png, span));
    }
    return best > 0.0 ? std::max(env.thickness_mm, best) : 0.0;
}
}
std::pair<double,double> PageRaster::mm_to_px(double x,double y) const {
    if (!(page_w_mm>0&&page_h_mm>0)) throw RenderError("page physical dimensions must be positive");
    return {x*(width_px/page_w_mm),y*(height_px/page_h_mm)};
}
PageRaster render_pdf_to_png(const fs::path& pdf,const fs::path& png,int dpi) {
    const auto raster = rasterize_pdf_page(pdf, dpi);
    StagedPngFile staged(png);
    if (!raster.image.save(staged.path.string(),"png",dpi)) throw RenderError("Poppler PNG encoding failed");
    verify_png_signature(staged.path);
    if (::rename(staged.path.c_str(), png.c_str()) != 0) {
        throw RenderError("cannot publish rendered PNG: " + std::string(std::strerror(errno)));
    }
    staged.committed = true;
    return {png,raster.width,raster.height,raster.w_pt/72*25.4,raster.h_pt/72*25.4,static_cast<double>(dpi)};
}
PageRaster render_sheet_to_png(const fs::path& schematic,const fs::path& png,int dpi,const NativeRenderOptions& o) {
    if (dpi<1||dpi>2400) throw RenderError("render DPI must be in [1,2400]");
    if (!fs::is_regular_file(schematic)) throw RenderError("schematic not found: "+schematic.string());
    const auto exe=cli(o); Temp temp; const auto pdf=temp.path/(schematic.stem().string()+".pdf");
    const auto r=run_process({exe,"sch","export","pdf","--output",pdf.string(),fs::absolute(schematic).string()},o.timeout);
    if (r.exit_code!=0||!fs::is_regular_file(pdf)) throw RenderError("kicad-cli sch export pdf failed: "+diagnostic(r));
    return render_pdf_to_png(pdf,png,dpi);
}
std::optional<fs::path> find_render_model_directory() {
    for (const auto* p:{"/Applications/KiCad/KiCad.app/Contents/SharedSupport/3dmodels","/usr/share/kicad/3dmodels","/usr/local/share/kicad/3dmodels"}) if (fs::is_directory(p)) return fs::path(p);
    return std::nullopt;
}
std::string Render3dResult::summary() const {
    std::vector<std::string> paths; for (const auto& p:written) paths.push_back(p.string());
    return written.empty()?std::string{}:"3D RENDERS: "+std::to_string(written.size())+" view(s) -> "+render_models_detail::join(paths,", ")+" (VISUAL-verify: LAW 1)";
}
Render3dResult render_board_3d(const fs::path& pcb,const fs::path& output,const Render3dOptions& o) {
    dimensions(o.width,o.height);
    if (o.quality!="high"&&o.quality!="basic"&&o.quality!="user"&&o.quality!="job_settings") throw RenderError("invalid KiCad render quality");
    const auto project=source_project(pcb,o);
    const auto exe=cli(o); const auto md=model_directory(o); const int version=major(exe,o); required_models(pcb,project,md,version,false);
    auto env=render_dimensions_detail::parse_board_envelope(pcb);
    Temp temp; const auto input=stage_board(pcb,temp.path,project); const auto vars=variables(project,md,version);
    Render3dResult result;
    std::vector<StagedView> staged;
    const std::vector<std::pair<std::string,std::vector<std::string>>> views{
        {"top",{"--side","top"}},{"bottom",{"--side","bottom"}},{"left",{"--side","left"}},{"right",{"--side","right"}},
        {"front",{"--side","front"}},{"back",{"--side","back"}},{"persp",{"--perspective"}},{"persp_rear",{"--perspective","--rotate","0,0,180"}}};
    for (const auto& [name,args]:views) {
        const auto png=temp.path/("3d_"+name+".png"); std::vector<std::string> command{exe,"pcb","render"}; command.insert(command.end(),vars.begin(),vars.end());
        const std::vector<std::string> common{"--quality",o.quality,"--background","opaque","-w",std::to_string(o.width),"-h",std::to_string(o.height)};
        command.insert(command.end(),common.begin(),common.end()); command.insert(command.end(),args.begin(),args.end()); command.insert(command.end(),{"-o",png.string(),input.string()});
        try {
            const auto r=run_process(command,o.timeout);
            if (r.exit_code!=0||!fs::is_regular_file(png)) throw RenderError(diagnostic(r));
            validate_png(png,o.width,o.height,false);
            staged.push_back({name,png});
        } catch (const std::exception& e) { result.failures.push_back({name,e.what()}); }
    }
    env.height_mm=resolve_height_mm(staged,env);
    for (const auto& sv:staged) {
        try {
            if (o.annotate_dimensions&&env.width_mm>0.0&&env.depth_mm>0.0) render_dimensions_detail::annotate_3d_png(sv.png,sv.name,env);
            const auto size=validate_png(sv.png,o.width,o.height,false); const auto dest=output/sv.png.filename(); write(dest,read(sv.png)); result.written.push_back(dest); result.views.push_back({sv.name,dest,size.first,size.second});
        } catch (const std::exception& e) { result.failures.push_back({sv.name,e.what()}); }
    }
    return result;
}
void export_board_step(const fs::path& pcb,const fs::path& output,const Render3dOptions& o) {
    const auto project=source_project(pcb,o);
    const auto exe=cli(o); const auto md=model_directory(o); const int version=major(exe,o); required_models(pcb,project,md,version,true); Temp temp;
    const auto input=stage_board(pcb,temp.path,project),step=temp.path/"board.step"; const auto vars=variables(project,md,version);
    std::vector<std::string> command{exe,"pcb","export","step"}; command.insert(command.end(),vars.begin(),vars.end());
    // KiCad's macOS writer attempts to retain output attributes. Provide the
    // private destination first so a new export does not emit an OS error.
    write(step,"");
    command.insert(command.end(),{"--force","--subst-models","-o",step.string(),input.string()}); const auto r=run_process(command,o.timeout);
    if (r.exit_code!=0||!fs::is_regular_file(step)) throw RenderError("KiCad STEP export failed: "+diagnostic(r));
    const auto text=read(step);
    if (text.find("ISO-10303-21;")==text.npos||text.find("END-ISO-10303-21;")==text.npos||text.find("CARTESIAN_POINT")==text.npos) throw RenderError("KiCad STEP output is incomplete");
    // KiCad can produce a board while reporting missing component models.
    std::string log=r.stdout_text+r.stderr_text; std::transform(log.begin(),log.end(),log.begin(),[](unsigned char c){return static_cast<char>(std::tolower(c));});
    if (log.find("error")!=log.npos||log.find("could not")!=log.npos||log.find("unable to")!=log.npos||log.find("not found")!=log.npos) throw RenderError("KiCad STEP model diagnostic: "+log);
    write(output,text);
}
std::string LayerRenderResult::summary() const {
    std::vector<std::string> paths;
    for (const auto& p : written) paths.push_back(p.string());
    if (failures.empty()) {
        return written.empty() ? std::string{} : "LAYER RENDERS: " + std::to_string(written.size()) + " image(s) -> " + render_models_detail::join(paths, ", ");
    }
    std::vector<std::string> errors;
    for (const auto& f : failures) errors.push_back(f.name + ": " + f.diagnostic);
    return "LAYER RENDERS: " + std::to_string(written.size()) + " image(s), " + std::to_string(failures.size()) + " failure(s) (" + render_models_detail::join(errors, "; ") + ")";
}
LayerRenderResult render_board_layers(const fs::path& pcb, const fs::path& out_directory, const LayerRenderOptions& options) {
    if (options.dpi < 1 || options.dpi > 2400) throw RenderError("render DPI must be in [1,2400]");
    if (options.margin_px < 0 || options.margin_px > 4096) throw RenderError("render margin_px must be in [0,4096]");
    if (!fs::is_regular_file(pcb)) throw RenderError("PCB not found: " + pcb.string());
    if (!poppler::page_renderer::can_render()) throw RenderError("installed Poppler has no native raster backend");
    const auto exe = cli(options);
    const auto copper = parse_copper_layers(pcb);
    const auto jobs = build_layer_jobs(copper);
    fs::create_directories(out_directory);
    Temp temp;
    const fs::path abs_pcb = fs::absolute(pcb);
    LayerRenderResult result;
    for (const auto& job : jobs) {
        try {
            auto image = render_single_layer_job(exe, abs_pcb, temp.path, out_directory, job, options);
            result.written.push_back(image.path);
            result.images.push_back(std::move(image));
        } catch (const std::exception& e) {
            result.failures.push_back({job.name, e.what()});
        }
    }
    return result;
}
}
