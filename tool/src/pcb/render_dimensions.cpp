#include "render_dimensions_internal.hpp"
#include "render_models_internal.hpp"
#include "schgen/native_render.hpp"
#include "schgen/sexpr.hpp"
#include <png.h>
#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <stdexcept>
#include <string_view>

namespace schgen::render_dimensions_detail {
namespace {

struct RgbaImage {
    int width = 0;
    int height = 0;
    std::vector<unsigned char> rgba;
};

struct Rgb {
    double r = 0;
    double g = 0;
    double b = 0;
};

struct Color {
    unsigned char r = 0;
    unsigned char g = 0;
    unsigned char b = 0;
    unsigned char a = 255;
};

struct ExtentAcc {
    double min_x = 0;
    double min_y = 0;
    double max_x = 0;
    double max_y = 0;
    bool any = false;
    void add(double x, double y) {
        if (!any) {
            min_x = max_x = x;
            min_y = max_y = y;
            any = true;
            return;
        }
        min_x = std::min(min_x, x);
        min_y = std::min(min_y, y);
        max_x = std::max(max_x, x);
        max_y = std::max(max_y, y);
    }
};

std::string node_text(const Sexpr& node) {
    if (const auto* s = std::get_if<std::string>(&node.v)) return *s;
    if (const auto* sym = std::get_if<Sexpr::Sym>(&node.v)) return sym->name;
    return {};
}

const SexprList* find_child(const SexprList& items, std::string_view tag) {
    for (const auto& node : items) {
        const auto* sub = std::get_if<SexprList>(&node.v);
        if (sub && !sub->empty() && node_text(sub->front()) == tag) return sub;
    }
    return nullptr;
}

bool read_xy(const SexprList& item, double& x, double& y) {
    if (item.size() < 3) return false;
    const auto* xv = std::get_if<double>(&item[1].v);
    const auto* yv = std::get_if<double>(&item[2].v);
    if (!xv || !yv || !std::isfinite(*xv) || !std::isfinite(*yv)) return false;
    x = *xv;
    y = *yv;
    return true;
}

void add_arc_points(const SexprList& item, ExtentAcc& acc) {
    const auto* s = find_child(item, "start");
    const auto* m = find_child(item, "mid");
    const auto* e = find_child(item, "end");
    double x1 = 0, y1 = 0, x2 = 0, y2 = 0, x3 = 0, y3 = 0;
    if (!s || !e || !read_xy(*s, x1, y1) || !read_xy(*e, x3, y3)) return;
    acc.add(x1, y1);
    acc.add(x3, y3);
    if (!m || !read_xy(*m, x2, y2)) return;
    acc.add(x2, y2);
    const double d = 2.0 * (x1 * (y2 - y3) + x2 * (y3 - y1) + x3 * (y1 - y2));
    if (std::abs(d) < 1e-9) return;
    const double n1 = x1 * x1 + y1 * y1;
    const double n2 = x2 * x2 + y2 * y2;
    const double n3 = x3 * x3 + y3 * y3;
    const double cx = (n1 * (y2 - y3) + n2 * (y3 - y1) + n3 * (y1 - y2)) / d;
    const double cy = (n1 * (x3 - x2) + n2 * (x1 - x3) + n3 * (x2 - x1)) / d;
    const double r = std::hypot(x1 - cx, y1 - cy);
    double a1 = std::atan2(y1 - cy, x1 - cx);
    double a2 = std::atan2(y2 - cy, x2 - cx);
    double a3 = std::atan2(y3 - cy, x3 - cx);
    const double pi2 = 2.0 * std::acos(-1.0);
    auto norm = [pi2](double a) {
        while (a < 0) a += pi2;
        while (a >= pi2) a -= pi2;
        return a;
    };
    double da2 = norm(a2 - a1);
    double da3 = norm(a3 - a1);
    if (da2 > da3) da3 -= pi2;
    for (int i = 1; i < 32; ++i) {
        const double a = a1 + da3 * (static_cast<double>(i) / 32.0);
        acc.add(cx + r * std::cos(a), cy + r * std::sin(a));
    }
}

void collect_edge_cuts(const SexprList& item, ExtentAcc& acc) {
    const std::string kind = node_text(item.front());
    if (kind == "gr_rect" || kind == "gr_line") {
        double x = 0, y = 0;
        if (const auto* s = find_child(item, "start")) if (read_xy(*s, x, y)) acc.add(x, y);
        if (const auto* e = find_child(item, "end")) if (read_xy(*e, x, y)) acc.add(x, y);
    } else if (kind == "gr_poly") {
        const auto* pts = find_child(item, "pts");
        if (!pts) return;
        for (const auto& p : *pts) {
            const auto* xy = std::get_if<SexprList>(&p.v);
            double x = 0, y = 0;
            if (xy && !xy->empty() && node_text(xy->front()) == "xy" && read_xy(*xy, x, y)) acc.add(x, y);
        }
    } else if (kind == "gr_arc") {
        add_arc_points(item, acc);
    }
}

RgbaImage read_rgba_png(const std::filesystem::path& path) {
    png_image im{};
    im.version = PNG_IMAGE_VERSION;
    if (!png_image_begin_read_from_file(&im, path.c_str())) {
        const std::string err = im.message;
        png_image_free(&im);
        throw RenderError("cannot read PNG: " + err);
    }
    struct Guard {
        png_image& img;
        ~Guard() { png_image_free(&img); }
    } guard{im};
    im.format = PNG_FORMAT_RGBA;
    RgbaImage out;
    out.width = static_cast<int>(im.width);
    out.height = static_cast<int>(im.height);
    out.rgba.resize(PNG_IMAGE_SIZE(im));
    if (!png_image_finish_read(&im, nullptr, out.rgba.data(), 0, nullptr)) {
        throw RenderError("cannot decode PNG: " + std::string(im.message));
    }
    return out;
}

void write_rgba_png(const std::filesystem::path& path, const RgbaImage& img) {
    png_image out{};
    out.version = PNG_IMAGE_VERSION;
    out.width = static_cast<png_uint_32>(img.width);
    out.height = static_cast<png_uint_32>(img.height);
    out.format = PNG_FORMAT_RGBA;
    struct Guard {
        png_image& img;
        ~Guard() { png_image_free(&img); }
    } guard{out};
    if (!png_image_write_to_file(&out, path.c_str(), 0, img.rgba.data(), 0, nullptr)) {
        throw RenderError("cannot write annotated PNG: " + std::string(out.message));
    }
}

Rgb sample_rgb(const std::vector<unsigned char>& rgba, int w, int x, int y) {
    const std::size_t idx = (static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)) * 4;
    return {static_cast<double>(rgba[idx]), static_cast<double>(rgba[idx + 1]), static_cast<double>(rgba[idx + 2])};
}

Rgb lerp_rgb(const Rgb& a, const Rgb& b, double t) {
    return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t};
}

bool rgb_close(const Rgb& a, const Rgb& b, double tol) {
    return std::abs(a.r - b.r) <= tol && std::abs(a.g - b.g) <= tol && std::abs(a.b - b.b) <= tol;
}

bool is_bg_or_floor_shadow(const Rgb& px, const Rgb& bg) {
    if (rgb_close(px, bg, 12.0)) return true;
    const double dr = std::abs(px.r - bg.r);
    const double dg = std::abs(px.g - bg.g);
    const double db = std::abs(px.b - bg.b);
    if (std::max({dr, dg, db}) > 35.0) return false;
    if (bg.r <= 0.0 || bg.g <= 0.0 || bg.b <= 0.0) return false;
    const double rr = px.r / bg.r;
    const double rg = px.g / bg.g;
    const double rb = px.b / bg.b;
    const double lo = std::min({rr, rg, rb});
    const double hi = std::max({rr, rg, rb});
    return lo >= 0.78 && hi <= 0.99 && (hi - lo) < 0.04;
}

void blend_pixel(RgbaImage& img, int x, int y, Color c) {
    if (x < 0 || y < 0 || x >= img.width || y >= img.height) return;
    const std::size_t idx = (static_cast<std::size_t>(y) * static_cast<std::size_t>(img.width) + static_cast<std::size_t>(x)) * 4;
    const double a = static_cast<double>(c.a) / 255.0;
    const double inv = 1.0 - a;
    img.rgba[idx] = static_cast<unsigned char>(std::round(c.r * a + img.rgba[idx] * inv));
    img.rgba[idx + 1] = static_cast<unsigned char>(std::round(c.g * a + img.rgba[idx + 1] * inv));
    img.rgba[idx + 2] = static_cast<unsigned char>(std::round(c.b * a + img.rgba[idx + 2] * inv));
    img.rgba[idx + 3] = 255;
}

void fill_rect(RgbaImage& img, int x0, int y0, int x1, int y1, Color c) {
    const int lx = std::max(0, x0);
    const int ly = std::max(0, y0);
    const int rx = std::min(img.width - 1, x1);
    const int ry = std::min(img.height - 1, y1);
    for (int y = ly; y <= ry; ++y) {
        for (int x = lx; x <= rx; ++x) blend_pixel(img, x, y, c);
    }
}

void draw_border(RgbaImage& img, int x0, int y0, int x1, int y1, Color c) {
    fill_rect(img, x0, y0, x1, y0, c);
    fill_rect(img, x0, y1, x1, y1, c);
    fill_rect(img, x0, y0, x0, y1, c);
    fill_rect(img, x1, y0, x1, y1, c);
}

void draw_line(RgbaImage& img, int x0, int y0, int x1, int y1, int thickness, Color c) {
    const int steps = std::max({1, std::abs(x1 - x0), std::abs(y1 - y0)});
    const int r0 = -((thickness - 1) / 2);
    const int r1 = thickness / 2;
    for (int i = 0; i <= steps; ++i) {
        const double t = static_cast<double>(i) / static_cast<double>(steps);
        const int cx = static_cast<int>(std::round(x0 + (x1 - x0) * t));
        const int cy = static_cast<int>(std::round(y0 + (y1 - y0) * t));
        fill_rect(img, cx + r0, cy + r0, cx + r1, cy + r1, c);
    }
}

void draw_arrow(RgbaImage& img, int tip_x, int tip_y, int dir_x, int dir_y, int len, int half_w, Color c) {
    const int perp_x = -dir_y;
    const int perp_y = dir_x;
    for (int step = 0; step <= len; ++step) {
        const int span = (step * half_w) / std::max(1, len);
        const int bx = tip_x - dir_x * step;
        const int by = tip_y - dir_y * step;
        for (int k = -span; k <= span; ++k) {
            blend_pixel(img, bx + perp_x * k, by + perp_y * k, c);
        }
    }
}

std::array<unsigned char, 5> glyph_5x7(char ch) {
    struct Entry { char ch; std::array<unsigned char, 5> cols; };
    static constexpr std::array<Entry, 44> table{{
        {'0', {0x3E, 0x51, 0x49, 0x45, 0x3E}}, {'1', {0x00, 0x42, 0x7F, 0x40, 0x00}},
        {'2', {0x42, 0x61, 0x51, 0x49, 0x46}}, {'3', {0x21, 0x41, 0x45, 0x4B, 0x31}},
        {'4', {0x18, 0x14, 0x12, 0x7F, 0x10}}, {'5', {0x27, 0x45, 0x45, 0x45, 0x39}},
        {'6', {0x3C, 0x4A, 0x49, 0x49, 0x30}}, {'7', {0x01, 0x71, 0x09, 0x05, 0x03}},
        {'8', {0x36, 0x49, 0x49, 0x49, 0x36}}, {'9', {0x06, 0x49, 0x49, 0x29, 0x1E}},
        {'A', {0x7E, 0x11, 0x11, 0x11, 0x7E}}, {'B', {0x7F, 0x49, 0x49, 0x49, 0x36}},
        {'C', {0x3E, 0x41, 0x41, 0x41, 0x22}}, {'D', {0x7F, 0x41, 0x41, 0x22, 0x1C}},
        {'E', {0x7F, 0x49, 0x49, 0x49, 0x41}}, {'F', {0x7F, 0x09, 0x09, 0x09, 0x01}},
        {'G', {0x3E, 0x41, 0x49, 0x49, 0x7A}}, {'H', {0x7F, 0x08, 0x08, 0x08, 0x7F}},
        {'I', {0x00, 0x41, 0x7F, 0x41, 0x00}}, {'J', {0x20, 0x40, 0x41, 0x3F, 0x01}},
        {'K', {0x7F, 0x08, 0x14, 0x22, 0x41}}, {'L', {0x7F, 0x40, 0x40, 0x40, 0x40}},
        {'M', {0x7F, 0x02, 0x0C, 0x02, 0x7F}}, {'N', {0x7F, 0x04, 0x08, 0x10, 0x7F}},
        {'O', {0x3E, 0x41, 0x41, 0x41, 0x3E}}, {'P', {0x7F, 0x09, 0x09, 0x09, 0x06}},
        {'Q', {0x3E, 0x41, 0x51, 0x21, 0x5E}}, {'R', {0x7F, 0x09, 0x19, 0x29, 0x46}},
        {'S', {0x46, 0x49, 0x49, 0x49, 0x31}}, {'T', {0x01, 0x01, 0x7F, 0x01, 0x01}},
        {'U', {0x3F, 0x40, 0x40, 0x40, 0x3F}}, {'V', {0x1F, 0x20, 0x40, 0x20, 0x1F}},
        {'W', {0x3F, 0x40, 0x38, 0x40, 0x3F}}, {'X', {0x63, 0x14, 0x08, 0x14, 0x63}},
        {'Y', {0x07, 0x08, 0x70, 0x08, 0x07}}, {'Z', {0x61, 0x51, 0x49, 0x45, 0x43}},
        {'m', {0x7C, 0x04, 0x18, 0x04, 0x78}}, {'x', {0x44, 0x28, 0x10, 0x28, 0x44}},
        {':', {0x00, 0x36, 0x36, 0x00, 0x00}}, {'.', {0x00, 0x60, 0x60, 0x00, 0x00}},
        {'|', {0x00, 0x00, 0x7F, 0x00, 0x00}}, {'_', {0x40, 0x40, 0x40, 0x40, 0x40}},
        {'-', {0x08, 0x08, 0x08, 0x08, 0x08}}, {' ', {0x00, 0x00, 0x00, 0x00, 0x00}},
    }};
    for (const auto& entry : table) {
        if (entry.ch == ch) return entry.cols;
    }
    const char up = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    for (const auto& entry : table) {
        if (entry.ch == up) return entry.cols;
    }
    return {0x00, 0x00, 0x00, 0x00, 0x00};
}

int measure_text_w(const std::string& text, int scale) {
    if (text.empty()) return 0;
    return static_cast<int>(text.size()) * 6 * scale - scale;
}

void draw_text(RgbaImage& img, int x, int y, const std::string& text, int scale, Color c) {
    int cx = x;
    for (char ch : text) {
        const auto cols = glyph_5x7(ch);
        for (int col = 0; col < 5; ++col) {
            for (int row = 0; row < 7; ++row) {
                if ((cols[static_cast<std::size_t>(col)] & (1u << row)) != 0) {
                    const int px = cx + col * scale;
                    const int py = y + row * scale;
                    fill_rect(img, px, py, px + scale - 1, py + scale - 1, c);
                }
            }
        }
        cx += 6 * scale;
    }
}

void draw_pill(RgbaImage& img, int cx, int cy, const std::string& text, int scale, Color bg, Color border, Color fg) {
    const int pad_x = 4 * scale;
    const int pad_y = 2 * scale;
    const int tw = measure_text_w(text, scale);
    const int th = 7 * scale;
    const int pw = tw + 2 * pad_x;
    const int ph = th + 2 * pad_y;
    const int x0 = std::clamp(cx - pw / 2, 6, std::max(6, img.width - pw - 6));
    const int y0 = std::clamp(cy - ph / 2, 6, std::max(6, img.height - ph - 6));
    fill_rect(img, x0, y0, x0 + pw - 1, y0 + ph - 1, bg);
    draw_border(img, x0, y0, x0 + pw - 1, y0 + ph - 1, border);
    draw_text(img, x0 + pad_x, y0 + pad_y, text, scale, fg);
}

std::string fmt_mm(double v) {
    char buf[64];
    const auto r = std::to_chars(buf, buf + sizeof(buf), v, std::chars_format::fixed, 1);
    if (r.ec != std::errc{}) return "0.0";
    return std::string(buf, r.ptr);
}

std::string upper_copy(std::string s) {
    for (char& ch : s) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    return s;
}

void draw_hud_bar(RgbaImage& img, const std::string& view_name, const BoardEnvelope& env, int scale) {
    std::string text = "ENCLOSURE: " + fmt_mm(env.width_mm) + " x " + fmt_mm(env.depth_mm);
    if (env.height_mm > 0.0) text += " x " + fmt_mm(env.height_mm);
    text += " mm  |  PCB " + fmt_mm(env.thickness_mm) + " mm  |  " + upper_copy(view_name);
    const int pad_x = 5 * scale;
    const int pad_y = 3 * scale;
    const int pw = measure_text_w(text, scale) + 2 * pad_x;
    const int ph = 7 * scale + 2 * pad_y;
    const int x0 = std::min(14, std::max(4, img.width - pw - 4));
    const int y0 = 14;
    const Color bg{18, 24, 36, 222};
    const Color border{175, 200, 228, 235};
    const Color fg{255, 255, 255, 255};
    fill_rect(img, x0, y0, x0 + pw - 1, y0 + ph - 1, bg);
    draw_border(img, x0, y0, x0 + pw - 1, y0 + ph - 1, border);
    draw_text(img, x0 + pad_x, y0 + pad_y, text, scale, fg);
}

void draw_h_dimension(RgbaImage& img, const PixelBounds& b, double mm, int scale) {
    if (b.x1 - b.x0 < 24) return;
    const int y_bar = std::clamp(b.y1 + 30, 24, img.height - 22);
    const int tick_y0 = (y_bar > b.y1 + 4) ? (b.y1 + 4) : (y_bar - 10);
    const int tick_y1 = (y_bar > b.y1 + 4) ? (y_bar + 8) : (y_bar + 10);
    const Color shadow{12, 18, 28, 190};
    const Color cyan{0, 235, 255, 255};
    draw_line(img, b.x0, tick_y0, b.x0, tick_y1, 4, shadow);
    draw_line(img, b.x1, tick_y0, b.x1, tick_y1, 4, shadow);
    draw_line(img, b.x0 + 6, y_bar, b.x1 - 6, y_bar, 4, shadow);
    draw_line(img, b.x0, tick_y0, b.x0, tick_y1, 2, cyan);
    draw_line(img, b.x1, tick_y0, b.x1, tick_y1, 2, cyan);
    draw_line(img, b.x0 + 6, y_bar, b.x1 - 6, y_bar, 2, cyan);
    draw_arrow(img, b.x0, y_bar, -1, 0, 10, 5, cyan);
    draw_arrow(img, b.x1, y_bar, 1, 0, 10, 5, cyan);
    const std::string label = fmt_mm(mm) + " mm";
    draw_pill(img, (b.x0 + b.x1) / 2, y_bar, label, scale, Color{16, 22, 34, 235}, cyan, Color{240, 252, 255, 255});
}

void draw_v_dimension(RgbaImage& img, const PixelBounds& b, double mm, int scale) {
    if (b.y1 - b.y0 < 24) return;
    const int x_bar = std::clamp(b.x1 + 30, 24, img.width - 22);
    const int tick_x0 = (x_bar > b.x1 + 4) ? (b.x1 + 4) : (x_bar - 10);
    const int tick_x1 = (x_bar > b.x1 + 4) ? (x_bar + 8) : (x_bar + 10);
    const Color shadow{12, 18, 28, 190};
    const Color cyan{0, 235, 255, 255};
    draw_line(img, tick_x0, b.y0, tick_x1, b.y0, 4, shadow);
    draw_line(img, tick_x0, b.y1, tick_x1, b.y1, 4, shadow);
    draw_line(img, x_bar, b.y0 + 6, x_bar, b.y1 - 6, 4, shadow);
    draw_line(img, tick_x0, b.y0, tick_x1, b.y0, 2, cyan);
    draw_line(img, tick_x0, b.y1, tick_x1, b.y1, 2, cyan);
    draw_line(img, x_bar, b.y0 + 6, x_bar, b.y1 - 6, 2, cyan);
    draw_arrow(img, x_bar, b.y0, 0, -1, 10, 5, cyan);
    draw_arrow(img, x_bar, b.y1, 0, 1, 10, 5, cyan);
    const std::string label = fmt_mm(mm) + " mm";
    draw_pill(img, x_bar, (b.y0 + b.y1) / 2, label, scale, Color{16, 22, 34, 235}, cyan, Color{240, 252, 255, 255});
}

}

BoardEnvelope parse_board_envelope(const std::filesystem::path& pcb) {
    BoardEnvelope env;
    Sexpr parsed;
    try {
        parsed = sexpr_loads(render_models_detail::read(pcb));
    } catch (const std::exception&) {
        return env;
    }
    const auto* root = std::get_if<SexprList>(&parsed.v);
    if (!root || root->empty() || node_text(root->front()) != "kicad_pcb") return env;
    if (const auto* gen = find_child(*root, "general")) {
        if (const auto* th = find_child(*gen, "thickness")) {
            if (th->size() >= 2) {
                if (const auto* v = std::get_if<double>(&(*th)[1].v)) {
                    if (std::isfinite(*v) && *v > 0.0) env.thickness_mm = *v;
                }
            }
        }
    }
    ExtentAcc acc;
    for (std::size_t i = 1; i < root->size(); ++i) {
        const auto* item = std::get_if<SexprList>(&(*root)[i].v);
        if (!item || item->empty()) continue;
        const auto* layer = find_child(*item, "layer");
        if (!layer || layer->size() < 2 || node_text((*layer)[1]) != "Edge.Cuts") continue;
        collect_edge_cuts(*item, acc);
    }
    if (acc.any && acc.max_x > acc.min_x && acc.max_y > acc.min_y) {
        env.width_mm = acc.max_x - acc.min_x;
        env.depth_mm = acc.max_y - acc.min_y;
    }
    return env;
}

PixelBounds detect_render_bounds(const std::vector<unsigned char>& rgba, int w, int h) {
    PixelBounds out;
    if (w <= 1 || h <= 1 || rgba.size() < static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4) return out;
    const Rgb tl = sample_rgb(rgba, w, 0, 0);
    const Rgb tr = sample_rgb(rgba, w, w - 1, 0);
    const Rgb bl = sample_rgb(rgba, w, 0, h - 1);
    const Rgb br = sample_rgb(rgba, w, w - 1, h - 1);
    out.x0 = w;
    out.y0 = h;
    out.x1 = -1;
    out.y1 = -1;
    for (int y = 0; y < h; ++y) {
        const double ty = static_cast<double>(y) / static_cast<double>(h - 1);
        const Rgb left_guess = lerp_rgb(tl, bl, ty);
        const Rgb right_guess = lerp_rgb(tr, br, ty);
        const Rgb left_px = sample_rgb(rgba, w, 0, y);
        const Rgb right_px = sample_rgb(rgba, w, w - 1, y);
        const Rgb left_bg = rgb_close(left_px, left_guess, 25.0) ? left_px : left_guess;
        const Rgb right_bg = rgb_close(right_px, right_guess, 25.0) ? right_px : right_guess;
        for (int x = 0; x < w; ++x) {
            const Rgb bg = lerp_rgb(left_bg, right_bg, static_cast<double>(x) / static_cast<double>(w - 1));
            const Rgb px = sample_rgb(rgba, w, x, y);
            if (!is_bg_or_floor_shadow(px, bg)) {
                out.x0 = std::min(out.x0, x);
                out.y0 = std::min(out.y0, y);
                out.x1 = std::max(out.x1, x);
                out.y1 = std::max(out.y1, y);
            }
        }
    }
    out.valid = (out.x1 >= out.x0 && out.y1 >= out.y0);
    return out;
}

double estimate_view_height_mm(const std::filesystem::path& png_path, double span_mm) {
    if (span_mm <= 0.0) return 0.0;
    const auto img = read_rgba_png(png_path);
    const auto b = detect_render_bounds(img.rgba, img.width, img.height);
    if (!b.valid) return 0.0;
    const double bw_px = static_cast<double>(b.x1 - b.x0 + 1);
    const double bh_px = static_cast<double>(b.y1 - b.y0 + 1);
    if (bw_px <= 0.0) return 0.0;
    return bh_px * (span_mm / bw_px);
}

void annotate_3d_png(const std::filesystem::path& png_path, const std::string& view_name, const BoardEnvelope& env) {
    auto img = read_rgba_png(png_path);
    const int hud_scale = img.width >= 1050 ? 3 : (img.width >= 600 ? 2 : 1);
    const int dim_scale = img.width >= 1050 ? 3 : 2;
    const bool ortho = (view_name != "persp" && view_name != "persp_rear");
    const PixelBounds bounds = ortho ? detect_render_bounds(img.rgba, img.width, img.height) : PixelBounds{};
    if (ortho && bounds.valid) {
        if (view_name == "top" || view_name == "bottom") {
            if (env.width_mm > 0.0) draw_h_dimension(img, bounds, env.width_mm, dim_scale);
            if (env.depth_mm > 0.0) draw_v_dimension(img, bounds, env.depth_mm, dim_scale);
        } else if (view_name == "front" || view_name == "back") {
            if (env.width_mm > 0.0) draw_h_dimension(img, bounds, env.width_mm, dim_scale);
            if (env.height_mm > 0.0) draw_v_dimension(img, bounds, env.height_mm, dim_scale);
        } else if (view_name == "left" || view_name == "right") {
            if (env.depth_mm > 0.0) draw_h_dimension(img, bounds, env.depth_mm, dim_scale);
            if (env.height_mm > 0.0) draw_v_dimension(img, bounds, env.height_mm, dim_scale);
        }
    }
    draw_hud_bar(img, view_name, env, hud_scale);
    write_rgba_png(png_path, img);
}

}
