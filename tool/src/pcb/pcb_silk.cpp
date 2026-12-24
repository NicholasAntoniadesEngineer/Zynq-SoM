#include "pcb_emit_internal.hpp"
#include "schgen/label_seats.hpp"
#include "schgen/named_constant.hpp"
#include "schgen/output_precision.hpp"
#include "schgen/schematic.hpp"
#include <set>

namespace schgen::pcb_emission {
namespace {
constexpr NamedConstant multiline_line_pitch{"multiline_line_pitch", 1.35, "ratio", "policy",
    "baseline-to-baseline line pitch multiplier for wrapped multi-line silkscreen text"};
constexpr NamedConstant text_box_stroke_ratio{"text_box_stroke_ratio", 0.15, "ratio", "policy",
    "default stroke-thickness-to-height ratio matching single-line text_box geometry"};
constexpr NamedConstant via_dedup_tol_mm{"via_dedup_tol_mm", 0.001, "mm", "policy",
    "coordinate tolerance for deduplicating routed vias against base-model vias during silkscreen refresh"};
constexpr NamedConstant title_nudge_step_mm{"title_nudge_step_mm", 0.25, "mm", "policy",
    "grid step when nudging board title silkscreen clear of routed vias"};
constexpr NamedConstant title_nudge_reach_mm{"title_nudge_reach_mm", 6.0, "mm", "policy",
    "maximum axis offset when nudging board title silkscreen clear of routed vias"};
constexpr NamedConstant silk_sanitize_cell_mm{"silk_sanitize_cell_mm", 4.0, "mm", "policy",
    "spatial hash cell size indexing pad obstacles and committed silkscreen primitives during sanitization"};
constexpr NamedConstant gr_text_wide_step_mm{"gr_text_wide_step_mm", 0.5, "mm", "policy",
    "grid step when scanning the full allowed region to seat a gr_text silkscreen label clear of obstacles"};
constexpr NamedConstant gr_text_coarse_step_mm{"gr_text_coarse_step_mm", 1.0, "mm", "policy",
    "coarse grid step for large regions when scanning for gr_text silkscreen clearance"};
constexpr NamedConstant gr_text_wide_scan_span_mm{"gr_text_wide_scan_span_mm", 80.0, "mm", "policy",
    "region span above which full-region gr_text scan switches from wide step to coarse step"};
[[maybe_unused]] constexpr std::array pcb_silk_local_registry{
    multiline_line_pitch, text_box_stroke_ratio, via_dedup_tol_mm,
    title_nudge_step_mm, title_nudge_reach_mm, silk_sanitize_cell_mm,
    gr_text_wide_step_mm, gr_text_coarse_step_mm, gr_text_wide_scan_span_mm};
double default_text_stroke(double size) {
    return std::max(labels::constants::silk_default_stroke.value, size * text_box_stroke_ratio.value);
}
Box4 multiline_text_box(const std::string &text, double size, double thick, double margin) {
    std::size_t lines = 1;
    std::size_t cur_chars = 0;
    std::size_t max_chars = 0;
    for (char ch : text) {
        if (ch == '\n') {
            max_chars = std::max(max_chars, cur_chars);
            cur_chars = 0;
            ++lines;
        } else {
            ++cur_chars;
        }
    }
    max_chars = std::max(max_chars, cur_chars);
    if (max_chars == 0)
        max_chars = 1;
    const double stroke = thick > 0.0 ? thick : default_text_stroke(size);
    const double pitch = multiline_line_pitch.value;
    const double w = static_cast<double>(max_chars) * size + stroke + 2.0 * margin;
    const double h = (static_cast<double>(lines) * pitch - (pitch - 1.0)) * size + stroke + 2.0 * margin;
    return {-w / 2.0, -h / 2.0, w / 2.0, h / 2.0};
}
Sexpr silk_text(const std::string &s, double x, double y, double size, const std::string &id,
                QuantizationCounts* counts, double min_stroke = 0, double rotation = 0) {
    const double stroke = std::max(min_stroke, std::max(labels::constants::silk_default_stroke.value,
                                                        size * labels::constants::silk_stroke_ratio.value));
    return emit_gr_text(s, pcb_silk_position_precision3dp(x, counts),
                        pcb_silk_position_precision3dp(y, counts), rotation, "F.SilkS", id, size,
                        pcb_silk_stroke_precision3dp(stroke, counts), "");
}
double label_size(const std::string &s) {
    std::size_t n = 0;
    for (unsigned char c : s)
        if ((c & 0xc0) != 0x80)
            ++n;
    return n <= 8 ? 1.1 : n <= 16 ? .95 : n <= 24 ? .85 : .78;
}
std::string trim(std::string s) {
    // Python str.strip uses Unicode whitespace, including the four ASCII
    // information separators. Match UTF-8 tokens without changing label bytes.
    static constexpr std::string_view spaces[] = {" ",
                                                  "\t",
                                                  "\n",
                                                  "\r",
                                                  "\f",
                                                  "\v",
                                                  "\x1c",
                                                  "\x1d",
                                                  "\x1e",
                                                  "\x1f",
                                                  "\xc2\x85",
                                                  "\xc2\xa0",
                                                  "\xe1\x9a\x80",
                                                  "\xe2\x80\x80",
                                                  "\xe2\x80\x81",
                                                  "\xe2\x80\x82",
                                                  "\xe2\x80\x83",
                                                  "\xe2\x80\x84",
                                                  "\xe2\x80\x85",
                                                  "\xe2\x80\x86",
                                                  "\xe2\x80\x87",
                                                  "\xe2\x80\x88",
                                                  "\xe2\x80\x89",
                                                  "\xe2\x80\x8a",
                                                  "\xe2\x80\xa8",
                                                  "\xe2\x80\xa9",
                                                  "\xe2\x80\xaf",
                                                  "\xe2\x81\x9f",
                                                  "\xe3\x80\x80"};
    std::string_view text(s);
    auto remove_space = [&](bool front) {
        for (auto space : spaces) {
            if (text.size() < space.size())
                continue;
            if (text.substr(front ? 0 : text.size() - space.size(), space.size()) == space) {
                if (front)
                    text.remove_prefix(space.size());
                else
                    text.remove_suffix(space.size());
                return true;
            }
        }
        return false;
    };
    while (remove_space(true)) {
    }
    while (remove_space(false)) {
    }
    return std::string(text);
}
std::optional<std::string> wrap_two_lines(const std::string &text) {
    if (text.find('\n') != std::string::npos)
        return std::nullopt;
    const std::size_t mid = text.size() / 2;
    std::optional<std::size_t> best_pos;
    std::size_t best_dist = text.size();
    for (std::size_t k = 1; k + 1 < text.size(); ++k) {
        if (text[k] != ' ')
            continue;
        const std::size_t dist = k >= mid ? k - mid : mid - k;
        if (!best_pos || dist < best_dist) {
            best_pos = k;
            best_dist = dist;
        }
    }
    if (!best_pos)
        return std::nullopt;
    const std::string left = trim(text.substr(0, *best_pos));
    const std::string right = trim(text.substr(*best_pos + 1));
    if (left.empty() || right.empty())
        return std::nullopt;
    return left + "\n" + right;
}
std::optional<std::string> wrap_three_lines(const std::string &text) {
    if (text.find('\n') != std::string::npos)
        return std::nullopt;
    std::vector<std::size_t> spaces;
    for (std::size_t k = 1; k + 1 < text.size(); ++k)
        if (text[k] == ' ')
            spaces.push_back(k);
    if (spaces.size() < 2)
        return std::nullopt;
    std::optional<std::string> best;
    std::size_t best_max = text.size() + 1;
    std::size_t best_spread = text.size() + 1;
    std::size_t best_first = 0;
    for (std::size_t i = 0; i < spaces.size(); ++i) {
        for (std::size_t j = i + 1; j < spaces.size(); ++j) {
            const std::string l1 = trim(text.substr(0, spaces[i]));
            const std::string l2 = trim(text.substr(spaces[i] + 1, spaces[j] - spaces[i] - 1));
            const std::string l3 = trim(text.substr(spaces[j] + 1));
            if (l1.empty() || l2.empty() || l3.empty())
                continue;
            const std::size_t max_len = std::max({l1.size(), l2.size(), l3.size()});
            const std::size_t min_len = std::min({l1.size(), l2.size(), l3.size()});
            const std::size_t spread = max_len - min_len;
            const bool better = !best || max_len < best_max ||
                                (max_len == best_max && spread < best_spread) ||
                                (max_len == best_max && spread == best_spread && l1.size() > best_first);
            if (better) {
                best = l1 + "\n" + l2 + "\n" + l3;
                best_max = max_len;
                best_spread = spread;
                best_first = l1.size();
            }
        }
    }
    return best;
}
enum class SilkSide { front, back };
struct Point2 {
    double x = 0;
    double y = 0;
};
struct Interval {
    double t0 = 0;
    double t1 = 0;
};
struct CommittedSeg {
    double ax = 0;
    double ay = 0;
    double bx = 0;
    double by = 0;
    double half_w = 0;
    std::size_t owner = 0;
};
struct CommittedBox {
    Box4 box;
    double half_w = 0;
    std::size_t owner = 0;
    bool is_text = false;
};
std::size_t side_index(SilkSide side) {
    return side == SilkSide::front ? std::size_t{0} : std::size_t{1};
}
std::string sexpr_text(const Sexpr &n) {
    if (const auto *s = std::get_if<std::string>(&n.v))
        return *s;
    if (const auto *sym_val = std::get_if<Sexpr::Sym>(&n.v))
        return sym_val->name;
    return {};
}
bool sexpr_num(const Sexpr &n, double &out) {
    if (const auto *d = std::get_if<double>(&n.v)) {
        out = *d;
        return true;
    }
    return false;
}
const Sexpr *child_const(const Sexpr &n, const std::string &s) {
    if (const auto *a = std::get_if<SexprList>(&n.v))
        for (const auto &c : *a)
            if (tag(c, s))
                return &c;
    return nullptr;
}
std::string uuid_of(const Sexpr &n) {
    const Sexpr *u = child_const(n, "uuid");
    if (!u)
        return {};
    const auto *a = std::get_if<SexprList>(&u->v);
    if (!a || a->size() <= 1)
        return {};
    return sexpr_text((*a)[1]);
}
bool is_hidden_node(const Sexpr &n) {
    const auto *fields = std::get_if<SexprList>(&n.v);
    if (!fields)
        return false;
    for (const auto &field : *fields) {
        if (!tag(field, "hide"))
            continue;
        const auto *items = std::get_if<SexprList>(&field.v);
        if (!items || items->size() <= 1)
            return true;
        return sexpr_text((*items)[1]) == "yes";
    }
    return false;
}
bool point_of(const Sexpr &n, const std::string &key, double &x, double &y) {
    const Sexpr *p = child_const(n, key);
    if (!p)
        return false;
    const auto *a = std::get_if<SexprList>(&p->v);
    return a && a->size() > 2 && sexpr_num((*a)[1], x) && sexpr_num((*a)[2], y);
}
bool at_of(const Sexpr &n, double &x, double &y, double &rot) {
    const Sexpr *p = child_const(n, "at");
    if (!p)
        return false;
    const auto *a = std::get_if<SexprList>(&p->v);
    if (!a || a->size() <= 2 || !sexpr_num((*a)[1], x) || !sexpr_num((*a)[2], y))
        return false;
    rot = 0;
    auto it = a->begin() + 2;
    ++it;
    if (it != a->end())
        sexpr_num(*it, rot);
    return true;
}
std::optional<SilkSide> silk_side_of(const Sexpr &n) {
    const Sexpr *layer = child_const(n, "layer");
    if (!layer)
        return std::nullopt;
    const auto *a = std::get_if<SexprList>(&layer->v);
    if (!a || a->size() <= 1)
        return std::nullopt;
    const std::string name = sexpr_text((*a)[1]);
    if (name == "F.SilkS")
        return SilkSide::front;
    if (name == "B.SilkS")
        return SilkSide::back;
    return std::nullopt;
}
void demote_silk_layer(Sexpr &n, SilkSide side) {
    Sexpr *layer = child(n, "layer");
    if (!layer)
        return;
    auto *a = std::get_if<SexprList>(&layer->v);
    if (!a || a->size() <= 1)
        return;
    (*a)[1] = str(side == SilkSide::front ? "F.Fab" : "B.Fab");
}
double stroke_width_of(const Sexpr &n, double floor_w) {
    double w = 0;
    if (const Sexpr *stroke = child_const(n, "stroke")) {
        if (const Sexpr *wn = child_const(*stroke, "width")) {
            const auto *a = std::get_if<SexprList>(&wn->v);
            if (a && a->size() > 1)
                sexpr_num((*a)[1], w);
        }
    } else if (const Sexpr *wn = child_const(n, "width")) {
        const auto *a = std::get_if<SexprList>(&wn->v);
        if (a && a->size() > 1)
            sexpr_num((*a)[1], w);
    }
    if (w <= 0)
        w = labels::constants::silk_default_stroke.value;
    return std::max(w, floor_w);
}
void font_dims_of(const Sexpr &n, double &size, double &thick) {
    size = labels::constants::label_height.value;
    thick = labels::constants::silk_default_stroke.value;
    const Sexpr *effects = child_const(n, "effects");
    const Sexpr *font = effects ? child_const(*effects, "font") : nullptr;
    if (font) {
        if (const Sexpr *sz = child_const(*font, "size")) {
            const auto *a = std::get_if<SexprList>(&sz->v);
            if (a && a->size() > 2) {
                double sx = 0, sy = 0;
                if (sexpr_num((*a)[1], sx) && sexpr_num((*a)[2], sy))
                    size = std::max(sx, sy);
            }
        }
        if (const Sexpr *th = child_const(*font, "thickness")) {
            const auto *a = std::get_if<SexprList>(&th->v);
            if (a && a->size() > 1)
                sexpr_num((*a)[1], thick);
        }
    }
    thick = std::max(thick, size * text_box_stroke_ratio.value);
}
bool is_filled_prim(const Sexpr &n) {
    const Sexpr *fill = child_const(n, "fill");
    if (!fill)
        return false;
    const auto *a = std::get_if<SexprList>(&fill->v);
    if (!a || a->size() <= 1)
        return false;
    const std::string mode = sexpr_text((*a)[1]);
    return !mode.empty() && mode != "none" && mode != "no";
}
double raw_prim_half_width(const Sexpr &n) {
    double w = 0;
    if (const Sexpr *stroke = child_const(n, "stroke")) {
        if (const Sexpr *wn = child_const(*stroke, "width")) {
            const auto *a = std::get_if<SexprList>(&wn->v);
            if (a && a->size() > 1)
                sexpr_num((*a)[1], w);
        }
    } else if (const Sexpr *wn = child_const(n, "width")) {
        const auto *a = std::get_if<SexprList>(&wn->v);
        if (a && a->size() > 1)
            sexpr_num((*a)[1], w);
    }
    return w > 0 ? w / 2 : 0.0;
}
Point2 to_world(double lx, double ly, double fx, double fy, double fp_rot) {
    auto [dx, dy] = turn_point(lx, ly, fp_rot);
    return {fx + dx, fy + dy};
}
Point2 to_local(double wx, double wy, double fx, double fy, double fp_rot) {
    auto [lx, ly] = turn_point(wx - fx, wy - fy, -fp_rot);
    return {lx, ly};
}
void expand_box(Box4 &box, bool &have, double x, double y) {
    if (!have) {
        box = {x, y, x, y};
        have = true;
    } else {
        box.x0 = std::min(box.x0, x);
        box.y0 = std::min(box.y0, y);
        box.x1 = std::max(box.x1, x);
        box.y1 = std::max(box.y1, y);
    }
}
std::optional<Box4> prim_world_box(const Sexpr &item, double fx, double fy, double fp_rot, double eps) {
    Box4 box;
    bool have = false;
    if (tag(item, "fp_circle") || tag(item, "gr_circle")) {
        double cx = 0, cy = 0, ex = 0, ey = 0;
        if (!point_of(item, "center", cx, cy) || !point_of(item, "end", ex, ey))
            return std::nullopt;
        Point2 wc = to_world(cx, cy, fx, fy, fp_rot);
        double rad = std::hypot(ex - cx, ey - cy);
        return Box4{wc.x - rad, wc.y - rad, wc.x + rad, wc.y + rad};
    }
    if (tag(item, "fp_arc") || tag(item, "gr_arc")) {
        double sx = 0, sy = 0, mx = 0, my = 0, ex = 0, ey = 0;
        if (!point_of(item, "start", sx, sy) || !point_of(item, "end", ex, ey))
            return std::nullopt;
        Point2 ws = to_world(sx, sy, fx, fy, fp_rot);
        Point2 we = to_world(ex, ey, fx, fy, fp_rot);
        expand_box(box, have, ws.x, ws.y);
        expand_box(box, have, we.x, we.y);
        if (point_of(item, "mid", mx, my)) {
            Point2 wm = to_world(mx, my, fx, fy, fp_rot);
            expand_box(box, have, wm.x, wm.y);
            double ax = wm.x - ws.x, ay = wm.y - ws.y;
            double bx = we.x - ws.x, by = we.y - ws.y;
            double cross = ax * by - ay * bx;
            if (std::fabs(cross) > eps) {
                double aa = ax * ax + ay * ay;
                double bb = bx * bx + by * by;
                double cx = ws.x + (aa * by - bb * ay) / (2 * cross);
                double cy = ws.y + (ax * bb - bx * aa) / (2 * cross);
                double rad = std::hypot(cx - ws.x, cy - ws.y);
                double chord_x = we.x - ws.x, chord_y = we.y - ws.y;
                double mid_side = chord_x * (wm.y - ws.y) - chord_y * (wm.x - ws.x);
                std::array<Point2, layout::edge_count> cardinals{{{cx + rad, cy}, {cx - rad, cy},
                                                                  {cx, cy + rad}, {cx, cy - rad}}};
                for (const Point2 &pt : cardinals) {
                    double side = chord_x * (pt.y - ws.y) - chord_y * (pt.x - ws.x);
                    if (side * mid_side >= 0)
                        expand_box(box, have, pt.x, pt.y);
                }
            }
        }
        return box;
    }
    if (tag(item, "fp_rect") || tag(item, "gr_rect")) {
        double sx = 0, sy = 0, ex = 0, ey = 0;
        if (!point_of(item, "start", sx, sy) || !point_of(item, "end", ex, ey))
            return std::nullopt;
        std::array<Point2, layout::edge_count> corners{{{sx, sy}, {ex, sy}, {ex, ey}, {sx, ey}}};
        for (const Point2 &c : corners) {
            Point2 w = to_world(c.x, c.y, fx, fy, fp_rot);
            expand_box(box, have, w.x, w.y);
        }
        return box;
    }
    if (tag(item, "fp_line") || tag(item, "gr_line")) {
        double sx = 0, sy = 0, ex = 0, ey = 0;
        if (!point_of(item, "start", sx, sy) || !point_of(item, "end", ex, ey))
            return std::nullopt;
        Point2 ws = to_world(sx, sy, fx, fy, fp_rot);
        Point2 we = to_world(ex, ey, fx, fy, fp_rot);
        expand_box(box, have, ws.x, ws.y);
        expand_box(box, have, we.x, we.y);
        return box;
    }
    if (const Sexpr *pts = child_const(item, "pts")) {
        if (const auto *pa = std::get_if<SexprList>(&pts->v)) {
            for (const Sexpr &pt : *pa) {
                if (!tag(pt, "xy"))
                    continue;
                const auto *xy = std::get_if<SexprList>(&pt.v);
                double x = 0, y = 0;
                if (xy && xy->size() > 2 && sexpr_num((*xy)[1], x) && sexpr_num((*xy)[2], y)) {
                    Point2 w = to_world(x, y, fx, fy, fp_rot);
                    expand_box(box, have, w.x, w.y);
                }
            }
        }
    }
    return have ? std::optional<Box4>(box) : std::nullopt;
}
struct PadObstacle {
    Box4 box;
    bool is_npth = false;
};
std::array<std::vector<PadObstacle>, labels::face_count> collect_pad_obstacles(const Sexpr &doc) {
    std::array<std::vector<PadObstacle>, labels::face_count> obstacles;
    const auto *root = std::get_if<SexprList>(&doc.v);
    if (!root)
        return obstacles;
    const double eps = labels::constants::silk_clip_epsilon.value;
    for (const Sexpr &item : *root) {
        if (tag(item, "via")) {
            double vx = 0, vy = 0, vrot = 0, dia = 0, drill = 0;
            if (!at_of(item, vx, vy, vrot))
                continue;
            if (const Sexpr *sz = child_const(item, "size")) {
                const auto *a = std::get_if<SexprList>(&sz->v);
                if (a && a->size() > 1)
                    sexpr_num((*a)[1], dia);
            }
            if (const Sexpr *dr = child_const(item, "drill")) {
                const auto *a = std::get_if<SexprList>(&dr->v);
                if (a && a->size() > 1)
                    sexpr_num((*a)[1], drill);
            }
            double rad = std::max(dia, drill) / 2;
            if (rad > 0) {
                Box4 box{vx - rad, vy - rad, vx + rad, vy + rad};
                obstacles[0].push_back({box, false});
                obstacles[1].push_back({box, false});
            }
            continue;
        }
        if (!tag(item, "footprint") && !tag(item, "module"))
            continue;
        double fx = 0, fy = 0, fp_rot = 0;
        if (!at_of(item, fx, fy, fp_rot))
            continue;
        const auto *fp_items = std::get_if<SexprList>(&item.v);
        if (!fp_items)
            continue;
        for (const Sexpr &child_node : *fp_items) {
            if (!tag(child_node, "pad"))
                continue;
            const auto *pad_list = std::get_if<SexprList>(&child_node.v);
            if (!pad_list || pad_list->size() <= 2)
                continue;
            const std::string pad_type = sexpr_text((*pad_list)[2]);
            double px = 0, py = 0, pad_rot = 0, sw = 0, sh = 0;
            if (!at_of(child_node, px, py, pad_rot) || !point_of(child_node, "size", sw, sh))
                continue;
            if (const Sexpr *dr = child_const(child_node, "drill")) {
                if (const auto *da = std::get_if<SexprList>(&dr->v)) {
                    double dw = 0, dh = 0;
                    bool got_w = false, got_h = false;
                    for (std::size_t k = 1; k < da->size(); ++k) {
                        double val = 0;
                        if (!sexpr_num((*da)[k], val))
                            continue;
                        if (!got_w) {
                            dw = val;
                            got_w = true;
                        } else if (!got_h) {
                            dh = val;
                            got_h = true;
                        }
                    }
                    if (got_w) {
                        sw = std::max(sw, dw);
                        sh = std::max(sh, got_h ? dh : dw);
                    }
                }
            }
            auto [dx, dy] = turn_point(px, py, fp_rot);
            double wx = fx + dx, wy = fy + dy;
            auto [hx, hy] = pad_half_extent(sw, sh, pad_rot);
            Box4 box{wx - hx, wy - hy, wx + hx, wy + hy};
            if (const Sexpr *prims = child_const(child_node, "primitives")) {
                if (const auto *pl = std::get_if<SexprList>(&prims->v)) {
                    for (const Sexpr &prim : *pl) {
                        const auto pbox = prim_world_box(prim, wx, wy, pad_rot, eps);
                        if (!pbox)
                            continue;
                        const Box4 grown_prim = grow_rect(*pbox, raw_prim_half_width(prim));
                        box.x0 = std::min(box.x0, grown_prim.x0);
                        box.y0 = std::min(box.y0, grown_prim.y0);
                        box.x1 = std::max(box.x1, grown_prim.x1);
                        box.y1 = std::max(box.y1, grown_prim.y1);
                    }
                }
            }
            if (const Sexpr *sm = child_const(child_node, "solder_mask_margin")) {
                const auto *sa = std::get_if<SexprList>(&sm->v);
                double margin = 0;
                if (sa && sa->size() > 1 && sexpr_num((*sa)[1], margin) && margin > 0)
                    box = grow_rect(box, margin);
            }
            bool on_front = pad_type == "thru_hole" || pad_type == "np_thru_hole";
            bool on_back = on_front;
            if (const Sexpr *layers = child_const(child_node, "layers")) {
                if (const auto *la = std::get_if<SexprList>(&layers->v)) {
                    for (std::size_t k = 1; k < la->size(); ++k) {
                        const std::string lyr = sexpr_text((*la)[k]);
                        if (lyr == "F.Cu" || lyr == "F.Mask" || lyr == "*.Cu" || lyr == "*.Mask")
                            on_front = true;
                        if (lyr == "B.Cu" || lyr == "B.Mask" || lyr == "*.Cu" || lyr == "*.Mask")
                            on_back = true;
                    }
                }
            }
            const bool is_npth = pad_type == "np_thru_hole";
            if (on_front)
                obstacles[0].push_back({box, is_npth});
            if (on_back)
                obstacles[1].push_back({box, is_npth});
        }
    }
    return obstacles;
}
Box4 world_text_box(const Sexpr &node, const std::string &txt, double wx, double wy, double rot,
                    double size, double thick, bool check_justify) {
    const double eff_thick = std::max(thick, default_text_stroke(size));
    Box4 base = multiline_text_box(txt, size, eff_thick, 0.0);
    double hw = base.x1, hh = base.y1;
    double ox = 0, oy = 0;
    if (check_justify) {
        if (const Sexpr *effects = child_const(node, "effects")) {
            if (const Sexpr *just = child_const(*effects, "justify")) {
                if (const auto *ja = std::get_if<SexprList>(&just->v)) {
                    for (std::size_t k = 1; k < ja->size(); ++k) {
                        const std::string tok = sexpr_text((*ja)[k]);
                        if (tok == "left")
                            ox = hw;
                        else if (tok == "right")
                            ox = -hw;
                        else if (tok == "top")
                            oy = hh;
                        else if (tok == "bottom")
                            oy = -hh;
                    }
                }
            }
        }
    }
    Box4 local{ox - hw, oy - hh, ox + hw, oy + hh};
    Box4 turned = turn_box(local, rot);
    return {wx + turned.x0, wy + turned.y0, wx + turned.x1, wy + turned.y1};
}
bool clip_against_box(double ax, double ay, double dx, double dy, const Box4 &box, double eps,
                      double &t0, double &t1) {
    std::array<std::pair<double, double>, layout::edge_count> planes{{{-dx, ax - box.x0},
                                                                      {dx, box.x1 - ax},
                                                                      {-dy, ay - box.y0},
                                                                      {dy, box.y1 - ay}}};
    for (const auto &[p_val, q_val] : planes) {
        if (std::fabs(p_val) <= eps) {
            if (q_val < 0)
                return false;
            continue;
        }
        double r = q_val / p_val;
        if (p_val < 0) {
            if (r > t1)
                return false;
            if (r > t0)
                t0 = r;
        } else {
            if (r < t0)
                return false;
            if (r < t1)
                t1 = r;
        }
    }
    return t0 < t1;
}
void subtract_interval(std::vector<Interval> &intervals, double c0, double c1, double eps) {
    if (c1 <= c0 + eps)
        return;
    std::vector<Interval> next;
    next.reserve(intervals.size() + 1);
    for (const Interval &iv : intervals) {
        if (c1 <= iv.t0 + eps || c0 >= iv.t1 - eps) {
            next.push_back(iv);
            continue;
        }
        if (iv.t0 + eps < c0)
            next.push_back({iv.t0, c0});
        if (c1 + eps < iv.t1)
            next.push_back({c1, iv.t1});
    }
    intervals.swap(next);
}
void subtract_box(std::vector<Interval> &intervals, double ax, double ay, double dx, double dy,
                  const Box4 &box, double eps) {
    if (intervals.empty())
        return;
    double c0 = 0, c1 = 1;
    if (clip_against_box(ax, ay, dx, dy, box, eps, c0, c1))
        subtract_interval(intervals, c0, c1, eps);
}
void subtract_committed_seg(std::vector<Interval> &intervals, double ax, double ay, double dx, double dy,
                            const Box4 &seg_aabb, const CommittedSeg &other, double margin, double eps) {
    if (intervals.empty())
        return;
    Box4 other_box{std::min(other.ax, other.bx) - margin, std::min(other.ay, other.by) - margin,
                   std::max(other.ax, other.bx) + margin, std::max(other.ay, other.by) + margin};
    if (seg_aabb.x1 < other_box.x0 || seg_aabb.x0 > other_box.x1 ||
        seg_aabb.y1 < other_box.y0 || seg_aabb.y0 > other_box.y1)
        return;
    double vx = other.bx - other.ax, vy = other.by - other.ay;
    double len = std::hypot(vx, vy);
    if (len <= eps) {
        subtract_box(intervals, ax, ay, dx, dy,
                     {other.ax - margin, other.ay - margin, other.ax + margin, other.ay + margin}, eps);
        return;
    }
    double ux = vx / len, uy = vy / len;
    double nx = -uy, ny = ux;
    double rx = ax - other.ax, ry = ay - other.ay;
    double au = rx * ux + ry * uy, av = rx * nx + ry * ny;
    double du = dx * ux + dy * uy, dv = dx * nx + dy * ny;
    subtract_box(intervals, au, av, du, dv, {-margin, -margin, len + margin, margin}, eps);
}
struct SanitizeCellHash {
    std::size_t operator()(const std::pair<layout::Nm, layout::Nm> &k) const noexcept {
        const std::size_t h1 = std::hash<layout::Nm>{}(k.first);
        const std::size_t h2 = std::hash<layout::Nm>{}(k.second);
        return h1 ^ (h2 + (h1 << 1) + (h1 >> 2));
    }
};
struct SanitizeGrid {
    layout::Nm cell_nm = 0;
    std::unordered_map<std::pair<layout::Nm, layout::Nm>, std::vector<std::size_t>, SanitizeCellHash> buckets;
    std::vector<std::uint32_t> stamp;
    std::uint32_t gen = 0;

    void init() {
        cell_nm = layout::nearest_nm(silk_sanitize_cell_mm.value);
        if (cell_nm <= 0)
            cell_nm = 1;
    }
    layout::Nm cell_of(double v) const {
        const layout::Nm nm = layout::nearest_nm(v);
        return nm >= 0 ? nm / cell_nm : -((-nm + cell_nm - 1) / cell_nm);
    }
    void insert(std::size_t idx, const Box4 &b) {
        const layout::Nm gx0 = cell_of(b.x0);
        const layout::Nm gx1 = cell_of(b.x1);
        const layout::Nm gy0 = cell_of(b.y0);
        const layout::Nm gy1 = cell_of(b.y1);
        for (layout::Nm gx = gx0; gx <= gx1; ++gx)
            for (layout::Nm gy = gy0; gy <= gy1; ++gy)
                buckets[{gx, gy}].push_back(idx);
        if (stamp.size() <= idx)
            stamp.resize(idx + 1, 0);
    }
    void query(const Box4 &b, std::vector<std::size_t> &out) {
        out.clear();
        ++gen;
        if (gen == 0) {
            std::fill(stamp.begin(), stamp.end(), 0);
            gen = 1;
        }
        const layout::Nm gx0 = cell_of(b.x0);
        const layout::Nm gx1 = cell_of(b.x1);
        const layout::Nm gy0 = cell_of(b.y0);
        const layout::Nm gy1 = cell_of(b.y1);
        for (layout::Nm gx = gx0; gx <= gx1; ++gx) {
            for (layout::Nm gy = gy0; gy <= gy1; ++gy) {
                const auto it = buckets.find({gx, gy});
                if (it == buckets.end())
                    continue;
                for (const std::size_t idx : it->second) {
                    if (stamp[idx] != gen) {
                        stamp[idx] = gen;
                        out.push_back(idx);
                    }
                }
            }
        }
    }
};
struct SanitizeIndex {
    std::array<SanitizeGrid, labels::face_count> obs;
    std::array<SanitizeGrid, labels::face_count> boxes;
    std::array<SanitizeGrid, labels::face_count> segs;
    std::vector<std::size_t> scratch;

    void init(const std::array<std::vector<PadObstacle>, labels::face_count> &obstacles) {
        for (std::size_t s = 0; s < labels::face_count; ++s) {
            obs[s].init();
            boxes[s].init();
            segs[s].init();
            for (std::size_t i = 0; i < obstacles[s].size(); ++i)
                obs[s].insert(i, obstacles[s][i].box);
        }
    }
    void add_box(std::size_t sidx, std::size_t idx, const CommittedBox &cb) {
        boxes[sidx].insert(idx, grow_rect(cb.box, cb.half_w));
    }
    void add_seg(std::size_t sidx, std::size_t idx, const CommittedSeg &cs) {
        const Box4 b{std::min(cs.ax, cs.bx) - cs.half_w, std::min(cs.ay, cs.by) - cs.half_w,
                     std::max(cs.ax, cs.bx) + cs.half_w, std::max(cs.ay, cs.by) + cs.half_w};
        segs[sidx].insert(idx, b);
    }
};
std::vector<Interval> clip_world_segment(double ax, double ay, double bx, double by, double half_stroke,
                                         SilkSide side, std::size_t owner, const Box4 &board,
                                         double silk_pad_gap, double silk_edge_gap, double silk_line_gap,
                                         double guard, double min_seg_len, double eps,
                                         const std::array<std::vector<PadObstacle>, labels::face_count> &obstacles,
                                         const std::array<std::vector<CommittedBox>, labels::face_count> &committed_boxes,
                                         const std::array<std::vector<CommittedSeg>, labels::face_count> &committed_segs,
                                         SanitizeIndex &spatial) {
    double dx = bx - ax, dy = by - ay;
    double seg_len = std::hypot(dx, dy);
    if (seg_len <= eps)
        return {};
    double edge_margin = silk_edge_gap + half_stroke + guard;
    Box4 inset{board.x0 + edge_margin, board.y0 + edge_margin,
               board.x1 - edge_margin, board.y1 - edge_margin};
    if (inset.x0 >= inset.x1 || inset.y0 >= inset.y1)
        return {};
    double t0 = 0, t1 = 1;
    if (!clip_against_box(ax, ay, dx, dy, inset, eps, t0, t1))
        return {};
    std::vector<Interval> intervals{{t0, t1}};
    Box4 seg_aabb{std::min(ax, bx), std::min(ay, by), std::max(ax, bx), std::max(ay, by)};
    std::size_t sidx = side_index(side);
    double pad_margin = silk_pad_gap + half_stroke + guard;
    spatial.obs[sidx].query(grow_rect(seg_aabb, pad_margin), spatial.scratch);
    for (const std::size_t oi : spatial.scratch) {
        const Box4 &obs = obstacles[sidx][oi].box;
        Box4 grown = grow_rect(obs, pad_margin);
        if (seg_aabb.x1 < grown.x0 || seg_aabb.x0 > grown.x1 ||
            seg_aabb.y1 < grown.y0 || seg_aabb.y0 > grown.y1)
            continue;
        subtract_box(intervals, ax, ay, dx, dy, grown, eps);
        if (intervals.empty())
            return {};
    }
    const double line_base = silk_line_gap + half_stroke + guard;
    const Box4 line_query = grow_rect(seg_aabb, line_base);
    spatial.boxes[sidx].query(line_query, spatial.scratch);
    for (const std::size_t bi : spatial.scratch) {
        const CommittedBox &cb = committed_boxes[sidx][bi];
        if (!cb.is_text && cb.owner == owner)
            continue;
        double box_margin = line_base + cb.half_w;
        Box4 grown = grow_rect(cb.box, box_margin);
        if (seg_aabb.x1 < grown.x0 || seg_aabb.x0 > grown.x1 ||
            seg_aabb.y1 < grown.y0 || seg_aabb.y0 > grown.y1)
            continue;
        subtract_box(intervals, ax, ay, dx, dy, grown, eps);
        if (intervals.empty())
            return {};
    }
    spatial.segs[sidx].query(line_query, spatial.scratch);
    for (const std::size_t si : spatial.scratch) {
        const CommittedSeg &cs = committed_segs[sidx][si];
        if (cs.owner == owner)
            continue;
        double line_margin = line_base + cs.half_w;
        subtract_committed_seg(intervals, ax, ay, dx, dy, seg_aabb, cs, line_margin, eps);
        if (intervals.empty())
            return {};
    }
    std::vector<Interval> kept;
    kept.reserve(intervals.size());
    for (const Interval &iv : intervals) {
        if ((iv.t1 - iv.t0) * seg_len >= min_seg_len)
            kept.push_back(iv);
    }
    return kept;
}
bool circle_ring_hits_box(double wcx, double wcy, double rad, const Box4 &b, double margin) {
    double cx_clamped = std::max(b.x0, std::min(wcx, b.x1));
    double cy_clamped = std::max(b.y0, std::min(wcy, b.y1));
    if (std::hypot(wcx - cx_clamped, wcy - cy_clamped) >= rad + margin)
        return false;
    if (rad <= margin)
        return true;
    double fx_far = std::max(std::fabs(wcx - b.x0), std::fabs(wcx - b.x1));
    double fy_far = std::max(std::fabs(wcy - b.y0), std::fabs(wcy - b.y1));
    return std::hypot(fx_far, fy_far) > rad - margin;
}
bool non_clippable_violates(const Box4 &prim_box, double half_stroke, SilkSide side, std::size_t owner,
                            bool check_committed, const Box4 &board, double silk_pad_gap,
                            double silk_edge_gap, double silk_line_gap, double guard, double eps,
                            const std::array<std::vector<PadObstacle>, labels::face_count> &obstacles,
                            const std::array<std::vector<CommittedBox>, labels::face_count> &committed_boxes,
                            const std::array<std::vector<CommittedSeg>, labels::face_count> &committed_segs,
                            SanitizeIndex &spatial, bool ring_circle = false) {
    double edge_margin = silk_edge_gap + half_stroke + guard;
    Box4 inset{board.x0 + edge_margin, board.y0 + edge_margin,
               board.x1 - edge_margin, board.y1 - edge_margin};
    if (inset.x0 >= inset.x1 || inset.y0 >= inset.y1 || !rect_covers(inset, prim_box))
        return true;
    std::size_t sidx = side_index(side);
    double pad_margin = silk_pad_gap + half_stroke + guard;
    double ring_cx = (prim_box.x0 + prim_box.x1) / 2;
    double ring_cy = (prim_box.y0 + prim_box.y1) / 2;
    double ring_rad = (prim_box.x1 - prim_box.x0) / 2;
    spatial.obs[sidx].query(grow_rect(prim_box, pad_margin), spatial.scratch);
    for (const std::size_t oi : spatial.scratch) {
        const PadObstacle &obs = obstacles[sidx][oi];
        if ((ring_circle && obs.is_npth)
                ? circle_ring_hits_box(ring_cx, ring_cy, ring_rad, obs.box, pad_margin)
                : rects_intersect_open(prim_box, grow_rect(obs.box, pad_margin)))
            return true;
    }
    if (!check_committed)
        return false;
    const double line_base = silk_line_gap + half_stroke + guard;
    const Box4 line_query = grow_rect(prim_box, line_base);
    spatial.boxes[sidx].query(line_query, spatial.scratch);
    for (const std::size_t bi : spatial.scratch) {
        const CommittedBox &cb = committed_boxes[sidx][bi];
        if (!cb.is_text && cb.owner == owner)
            continue;
        double box_margin = line_base + cb.half_w;
        if (rects_intersect_open(prim_box, grow_rect(cb.box, box_margin)))
            return true;
    }
    spatial.segs[sidx].query(line_query, spatial.scratch);
    for (const std::size_t si : spatial.scratch) {
        const CommittedSeg &cs = committed_segs[sidx][si];
        if (cs.owner == owner)
            continue;
        double seg_margin = line_base + cs.half_w;
        Box4 expanded = grow_rect(prim_box, seg_margin);
        double t0 = 0, t1 = 1;
        if (clip_against_box(cs.ax, cs.ay, cs.bx - cs.ax, cs.by - cs.ay, expanded, eps, t0, t1))
            return true;
    }
    return false;
}
void set_line_endpoints(Sexpr &line, double ax, double ay, double bx, double by) {
    if (Sexpr *start = child(line, "start"))
        *start = node("start", {num(ax), num(ay)});
    if (Sexpr *end = child(line, "end"))
        *end = node("end", {num(bx), num(by)});
}
Sexpr make_line_from_rect(const std::string &line_tag, const Sexpr &rect, double lax, double lay,
                          double lbx, double lby, const std::string &id) {
    SexprList out{sym(line_tag), node("start", {num(lax), num(lay)}), node("end", {num(lbx), num(lby)})};
    if (const Sexpr *stroke = child_const(rect, "stroke"))
        out.push_back(*stroke);
    else if (const Sexpr *width = child_const(rect, "width"))
        out.push_back(*width);
    if (const Sexpr *layer = child_const(rect, "layer"))
        out.push_back(*layer);
    out.push_back(node("uuid", {str(id)}));
    return Sexpr{std::move(out)};
}
bool is_unchanged_intervals(const std::vector<Interval> &ivs, double eps) {
    return ivs.size() == 1 && ivs.front().t0 <= eps && ivs.front().t1 >= 1 - eps;
}
void add_module_mating_obstacles(const PcbModel &m, SilkBoxIndex &occupied, QuantizationCounts *counts) {
    if (m.som_keepout)
        occupied.add(*m.som_keepout, counts);
    if (m.som_core)
        occupied.add(*m.som_core, counts);
    if (!m.daughter_mode && !m.som_keepout && !m.som_core && m.module_connectors.size() >= 2) {
        Box4 hull{};
        bool have = false;
        for (const auto &i : m.insts) {
            if (m.module_connectors.count(i.ref) == 0)
                continue;
            const Box4 b = courtyard(i);
            if (!have) {
                hull = b;
                have = true;
            } else {
                hull.x0 = std::min(hull.x0, b.x0);
                hull.y0 = std::min(hull.y0, b.y0);
                hull.x1 = std::max(hull.x1, b.x1);
                hull.y1 = std::max(hull.y1, b.y1);
            }
        }
        if (have)
            occupied.add(hull, counts);
    }
}
struct PartBody {
    std::string ref;
    Box4 box;
    bool major = false;
};
struct DescriptorSeat {
    double x = 0;
    double y = 0;
    double rot = 0;
    double size = 0;
    double true_dist = 0;
    Box4 box;
};
double box_gap_mm(const Box4 &a, const Box4 &b) {
    const double dx = std::max({a.x0 - b.x1, b.x0 - a.x1, double{0}});
    const double dy = std::max({a.y0 - b.y1, b.y0 - a.y1, double{0}});
    return std::hypot(dx, dy);
}
std::optional<DescriptorSeat> seat_descriptor_near(
    const Box4 &b, const std::string &text, double preferred_size, double min_text_height,
    int preferred_dir, const SilkBoxIndex &occupied, const Box4 &bounds,
    const std::vector<PartBody> &part_bodies, const std::string &self_ref,
    QuantizationCounts *counts,
    double body_guard = labels::constant_mm(labels::constants::part_body_guard)) {
    const double margin = labels::constants::label_margin.value;
    const double step = labels::constants::descriptor_step.value;
    const double start_gap = labels::constants::descriptor_gap.value;
    const double tight_reach = labels::constants::descriptor_tight_reach.value;
    const double eps = labels::constants::silk_clip_epsilon.value;
    const double mx = (b.x0 + b.x1) / 2, my = (b.y0 + b.y1) / 2;
    const double half_w = (b.x1 - b.x0) / 2, half_h = (b.y1 - b.y0) / 2;
    std::array<int, layout::edge_count> dirs{0, 1, 2, 2 + 1};
    if (preferred_dir == 1)
        dirs = {1, 0, 2, 2 + 1};
    else if (preferred_dir == 2)
        dirs = {2, 2 + 1, 0, 1};
    else if (preferred_dir == 2 + 1)
        dirs = {2 + 1, 2, 0, 1};
    const std::array<double, 2> rotations{0, layout::constants::quarter_degrees.value};
    const auto search_for_size = [&](double size) -> std::optional<std::pair<DescriptorSeat, double>> {
        const Box4 base = multiline_text_box(text, size, default_text_stroke(size), margin);
        std::optional<DescriptorSeat> best;
        double best_centre_dist = 0;
        for (double ring = start_gap; ring <= tight_reach + eps; ring += step) {
            for (const double rot : rotations) {
                const double half_x = rot == 0 ? base.x1 : base.y1;
                const double half_y = rot == 0 ? base.y1 : base.x1;
                for (const int dir : dirs) {
                    const bool vertical = dir == 0 || dir == 1;
                    const double slide_max = vertical ? std::max(half_w, half_x) : std::max(half_h, half_y);
                    for (double slide = 0; slide <= slide_max + eps; slide += step) {
                        const std::size_t sign_count = slide == 0 ? std::size_t{1} : std::size_t{2};
                        for (std::size_t s = 0; s < sign_count; ++s) {
                            const double shift = s == 0 ? slide : -slide;
                            double x = mx, y = my;
                            if (dir == 0) {
                                x = mx + shift;
                                y = b.y1 + ring + half_y;
                            } else if (dir == 1) {
                                x = mx + shift;
                                y = b.y0 - ring - half_y;
                            } else if (dir == 2) {
                                x = b.x1 + ring + half_x;
                                y = my + shift;
                            } else {
                                x = b.x0 - ring - half_x;
                                y = my + shift;
                            }
                            const Box4 candidate{x - half_x, y - half_y, x + half_x, y + half_y};
                            const double true_dist = box_gap_mm(candidate, b);
                            const double centre_dist = box_gap_mm(Box4{x, y, x, y}, b);
                            if (true_dist > tight_reach + eps || centre_dist > tight_reach + eps)
                                continue;
                            if (!rect_covers(bounds, candidate) || occupied.hits(candidate, counts))
                                continue;
                            bool conflict = false;
                            for (const PartBody &nb : part_bodies) {
                                if (nb.ref == self_ref)
                                    continue;
                                if (rects_intersect_open(candidate, grow_rect(nb.box, body_guard))) {
                                    conflict = true;
                                    break;
                                }
                                if (nb.major && box_gap_mm(candidate, nb.box) + eps < true_dist) {
                                    conflict = true;
                                    break;
                                }
                            }
                            if (conflict)
                                continue;
                            const bool closer = !best || centre_dist + eps < best_centre_dist;
                            const bool better_rot = best && std::fabs(centre_dist - best_centre_dist) <= eps &&
                                                    rot == 0 && best->rot != 0;
                            if (closer || better_rot) {
                                best = DescriptorSeat{x, y, rot, size, true_dist, candidate};
                                best_centre_dist = centre_dist;
                            }
                        }
                    }
                }
            }
        }
        if (!best)
            return std::nullopt;
        return std::make_pair(*best, best_centre_dist);
    };
    const auto pref = search_for_size(preferred_size);
    if (min_text_height > 0 && min_text_height + eps < preferred_size) {
        const auto small = search_for_size(min_text_height);
        if (!pref)
            return small ? std::optional<DescriptorSeat>(small->first) : std::nullopt;
        if (small && (small->first.true_dist + eps < pref->first.true_dist ||
                      small->second + (preferred_size - min_text_height) + eps < pref->second))
            return small->first;
    }
    return pref ? std::optional<DescriptorSeat>(pref->first) : std::nullopt;
}
std::optional<DescriptorSeat> seat_descriptor_with_fallbacks(
    const Box4 &b, std::string &text, bool size_by_length, double min_text_height,
    int preferred_dir, const SilkBoxIndex &occupied, const Box4 &bounds,
    const std::vector<PartBody> &part_bodies, const std::string &self_ref,
    QuantizationCounts *counts, bool compact = false) {
    const double strict_guard = labels::constant_mm(labels::constants::part_body_guard);
    const double tight_guard = labels::constant_mm(labels::constants::part_body_guard_tight);
    const double short_reach = labels::constants::descriptor_short_reach.value;
    const auto pref_size_for = [&](const std::string &s) {
        if (compact && min_text_height > 0)
            return min_text_height;
        return std::max(size_by_length ? label_size(s) : labels::constants::descriptor_height.value,
                        min_text_height);
    };
    const std::string orig_text = text;
    const double orig_size = pref_size_for(orig_text);
    auto seated = seat_descriptor_near(b, orig_text, orig_size, min_text_height, preferred_dir,
                                       occupied, bounds, part_bodies, self_ref, counts, strict_guard);
    if (!seated)
        seated = seat_descriptor_near(b, orig_text, orig_size, min_text_height, preferred_dir,
                                      occupied, bounds, part_bodies, self_ref, counts, tight_guard);
    if (!seated || seated->true_dist > short_reach) {
        if (const auto wrapped = wrap_two_lines(orig_text)) {
            const double wrap_size = pref_size_for(*wrapped);
            auto wrapped_seated = seat_descriptor_near(b, *wrapped, wrap_size, min_text_height,
                                                       preferred_dir, occupied, bounds, part_bodies,
                                                       self_ref, counts, strict_guard);
            if (!wrapped_seated)
                wrapped_seated = seat_descriptor_near(b, *wrapped, wrap_size, min_text_height,
                                                      preferred_dir, occupied, bounds, part_bodies,
                                                      self_ref, counts, tight_guard);
            if (wrapped_seated &&
                (!seated || wrapped_seated->true_dist <= short_reach ||
                 wrapped_seated->true_dist < seated->true_dist)) {
                text = *wrapped;
                seated = wrapped_seated;
            }
        }
    }
    if (!seated || seated->true_dist > short_reach) {
        if (const auto wrapped3 = wrap_three_lines(orig_text)) {
            const double wrap3_size = pref_size_for(*wrapped3);
            auto wrapped3_seated = seat_descriptor_near(b, *wrapped3, wrap3_size, min_text_height,
                                                        preferred_dir, occupied, bounds, part_bodies,
                                                        self_ref, counts, strict_guard);
            if (!wrapped3_seated)
                wrapped3_seated = seat_descriptor_near(b, *wrapped3, wrap3_size, min_text_height,
                                                       preferred_dir, occupied, bounds, part_bodies,
                                                       self_ref, counts, tight_guard);
            if (wrapped3_seated &&
                (!seated || wrapped3_seated->true_dist <= short_reach ||
                 wrapped3_seated->true_dist < seated->true_dist)) {
                text = *wrapped3;
                seated = wrapped3_seated;
            }
        }
    }
    if (orig_text.find(':') != orig_text.npos && (!seated || seated->true_dist > short_reach)) {
        const auto short_text = trim(orig_text.substr(0, orig_text.find(':')));
        if (!short_text.empty()) {
            const double ss = pref_size_for(short_text);
            const auto short_seated = seat_descriptor_near(b, short_text, ss, min_text_height,
                                                           preferred_dir, occupied, bounds, part_bodies,
                                                           self_ref, counts, strict_guard);
            if (short_seated && (!seated || short_seated->true_dist < seated->true_dist)) {
                text = short_text;
                seated = short_seated;
            }
        }
    }
    return seated;
}
void collect_fp_property_boxes(
    const SexprList &root,
    std::array<std::vector<CommittedBox>, labels::face_count> &committed_boxes,
    SanitizeIndex &spatial) {
    for (std::size_t idx = 0; idx < root.size(); ++idx) {
        const Sexpr &node_item = root[idx];
        if (!tag(node_item, "footprint") && !tag(node_item, "module"))
            continue;
        double fx = 0, fy = 0, fp_rot = 0;
        if (!at_of(node_item, fx, fy, fp_rot))
            continue;
        const auto *fp_list = std::get_if<SexprList>(&node_item.v);
        if (!fp_list)
            continue;
        for (const Sexpr &item : *fp_list) {
            if (!tag(item, "property") || is_hidden_node(item))
                continue;
            const auto side = silk_side_of(item);
            const auto *tl = std::get_if<SexprList>(&item.v);
            double lx = 0, ly = 0, lrot = 0;
            if (!side || !tl || tl->size() <= 2 || !at_of(item, lx, ly, lrot))
                continue;
            double sz = 0, th = 0;
            font_dims_of(item, sz, th);
            Point2 wp = to_world(lx, ly, fx, fy, fp_rot);
            Box4 box = world_text_box(item, sexpr_text((*tl)[2]), wp.x, wp.y, lrot, sz, th, true);
            const std::size_t sidx = side_index(*side);
            const std::size_t bi = committed_boxes[sidx].size();
            committed_boxes[sidx].push_back({box, th / 2.0, idx, true});
            spatial.add_box(sidx, bi, committed_boxes[sidx].back());
        }
    }
}
struct GrTextSeat {
    std::string text;
    double x = 0.0;
    double y = 0.0;
    double rot = 0.0;
    double size = 0.0;
    double thick = 0.0;
    Box4 box;
};
void apply_gr_text_seat(Sexpr &node_item, const GrTextSeat &seat) {
    if (auto *gl = std::get_if<SexprList>(&node_item.v)) {
        if (gl->size() > 1)
            (*gl)[1] = str(seat.text);
    }
    if (Sexpr *at = child(node_item, "at")) {
        *at = node("at", {num(seat.x), num(seat.y), num(seat.rot)});
    }
    if (Sexpr *effects = child(node_item, "effects")) {
        if (Sexpr *font = child(*effects, "font")) {
            if (Sexpr *sz_node = child(*font, "size")) {
                auto *sa = std::get_if<SexprList>(&sz_node->v);
                if (sa && sa->size() > 2) {
                    (*sa)[1] = num(seat.size);
                    (*sa)[2] = num(seat.size);
                }
            }
            if (Sexpr *th_node = child(*font, "thickness")) {
                auto *ta = std::get_if<SexprList>(&th_node->v);
                if (ta && ta->size() > 1)
                    (*ta)[1] = num(seat.thick);
            }
        }
    }
}
void seat_gr_texts_clear_of_obstacles(
    const PcbModel &m, const PcbEmitPolicy &p, Sexpr &doc, const std::string &title_uuid_in,
    const std::array<std::vector<PadObstacle>, labels::face_count> &obstacles,
    std::array<std::vector<CommittedBox>, labels::face_count> &committed_boxes,
    SanitizeIndex &spatial, std::size_t board_owner) {
    auto *root_ptr = std::get_if<SexprList>(&doc.v);
    if (!root_ptr || m.board_w <= 0.0 || m.board_h <= 0.0)
        return;
    const double silk_pad_gap = p.drc_floors ? p.drc_floors->silk_clearance : 0.0;
    const double silk_edge_gap =
        std::max(silk_pad_gap, labels::constant_mm(labels::constants::label_inset));
    const double silk_line_gap = silk_pad_gap;
    const double clip_guard = labels::constant_mm(labels::constants::silk_clip_guard);
    const double eps = labels::constants::silk_clip_epsilon.value;
    const double fine_step = title_nudge_step_mm.value;
    const double local_reach = title_nudge_reach_mm.value;
    const double min_h = (p.drc_floors && p.drc_floors->text_height > 0.0)
                             ? p.drc_floors->text_height
                             : labels::constants::label_height.value;
    const double floor_th = (p.drc_floors && p.drc_floors->text_thickness > 0.0)
                                ? p.drc_floors->text_thickness
                                : labels::constants::silk_default_stroke.value;
    std::string title_uuid = title_uuid_in;
    if (title_uuid.empty() && !p.board_stem.empty()) {
        const std::string board_uid = schematic_stable_uuid({p.board_stem, "pcb"});
        title_uuid = schematic_stable_uuid({board_uid, "pcb-id", "som-silk:label", "0"});
    }
    const Box4 board{m.origin_x, m.origin_y, m.origin_x + m.board_w, m.origin_y + m.board_h};
    std::array<std::vector<Box4>, labels::face_count> part_blockers;
    std::array<SanitizeGrid, labels::face_count> part_grid;
    for (std::size_t s = 0; s < labels::face_count; ++s)
        part_grid[s].init();
    for (const auto &inst : m.insts) {
        const std::size_t ps = inst.side == "bottom" ? std::size_t{1} : std::size_t{0};
        const Box4 cbox = courtyard(inst);
        part_grid[ps].insert(part_blockers[ps].size(), cbox);
        part_blockers[ps].push_back(cbox);
        if (inst.mod && inst.mod->body) {
            const Box4 bbox = body_box(inst);
            part_grid[ps].insert(part_blockers[ps].size(), bbox);
            part_blockers[ps].push_back(bbox);
        }
    }
    std::vector<std::size_t> part_scratch;
    for (Sexpr &node_item : *root_ptr) {
        if (!tag(node_item, "gr_text") || is_hidden_node(node_item))
            continue;
        const auto side = silk_side_of(node_item);
        const auto *gl = std::get_if<SexprList>(&node_item.v);
        double tx = 0.0, ty = 0.0, trot = 0.0;
        if (!side || !gl || gl->size() <= 1 || !at_of(node_item, tx, ty, trot))
            continue;
        const std::string txt = sexpr_text((*gl)[1]);
        const std::string id = uuid_of(node_item);
        const bool is_title = (!title_uuid.empty() && id == title_uuid) || txt == labels::module_title;
        double orig_sz = 0.0, orig_th = 0.0;
        font_dims_of(node_item, orig_sz, orig_th);
        const std::size_t sidx = side_index(*side);
        auto board_inset_for = [&](double half_th) {
            const double edge_margin = silk_edge_gap + half_th + clip_guard;
            return Box4{board.x0 + edge_margin, board.y0 + edge_margin,
                        board.x1 - edge_margin, board.y1 - edge_margin};
        };
        auto hits_obs = [&](const Box4 &cand, double half_th) {
            const double pad_margin = silk_pad_gap + half_th + clip_guard;
            spatial.obs[sidx].query(grow_rect(cand, pad_margin), spatial.scratch);
            for (const std::size_t oi : spatial.scratch) {
                if (rects_intersect_open(cand, grow_rect(obstacles[sidx][oi].box, pad_margin)))
                    return true;
            }
            return false;
        };
        auto hits_committed = [&](const Box4 &cand, double half_th, bool use_silk_gap) {
            const double base = (use_silk_gap ? silk_line_gap : 0.0) + half_th + clip_guard;
            spatial.boxes[sidx].query(grow_rect(cand, base), spatial.scratch);
            for (const std::size_t bi : spatial.scratch) {
                const CommittedBox &cb = committed_boxes[sidx][bi];
                if (rects_intersect_open(cand, grow_rect(cb.box, base + cb.half_w)))
                    return true;
            }
            return false;
        };
        auto hits_parts = [&](const Box4 &cand, double half_th) {
            const double pm = half_th + clip_guard + labels::constants::label_margin.value;
            part_grid[sidx].query(grow_rect(cand, pm), part_scratch);
            for (const std::size_t pi : part_scratch) {
                if (rects_intersect_open(cand, grow_rect(part_blockers[sidx][pi], pm)))
                    return true;
            }
            return false;
        };
        auto hits_chamfer = [&](const Box4 &cand, double half_th) {
            if (!m.som_core)
                return false;
            const double ch_span = labels::constants::title_indent.value;
            const Box4 ch_box{m.som_core->x0, m.som_core->y0,
                              m.som_core->x0 + ch_span, m.som_core->y0 + ch_span};
            return rects_intersect_open(cand, grow_rect(ch_box, half_th + clip_guard));
        };
        const double orig_half_th = orig_th / 2.0;
        const Box4 cur_box = world_text_box(node_item, txt, tx, ty, trot, orig_sz, orig_th, true);
        const Box4 cur_board_inset = board_inset_for(orig_half_th);
        const bool cur_bad =
            cur_board_inset.x0 >= cur_board_inset.x1 || cur_board_inset.y0 >= cur_board_inset.y1 ||
            !rect_covers(cur_board_inset, cur_box) ||
            hits_obs(cur_box, orig_half_th) ||
            hits_committed(cur_box, orig_half_th, false);
        if (!cur_bad) {
            const std::size_t bi = committed_boxes[sidx].size();
            committed_boxes[sidx].push_back({cur_box, orig_half_th, board_owner, true});
            spatial.add_box(sidx, bi, committed_boxes[sidx].back());
            continue;
        }
        auto stroke_for = [&](double s) {
            double raw = orig_th;
            if (s < orig_sz - eps && orig_sz > eps)
                raw = orig_th * (s / orig_sz);
            raw = std::max(floor_th, std::max(raw, default_text_stroke(s)));
            return pcb_silk_stroke_precision3dp(raw, nullptr);
        };
        auto allowed_for = [&](double half_th, bool keep_core, bool keep_indent) {
            Box4 allowed = board_inset_for(half_th);
            if (keep_core && m.som_core) {
                const double core_margin =
                    silk_pad_gap + half_th + clip_guard + labels::constants::label_margin.value;
                const double left_min =
                    keep_indent
                        ? m.som_core->x0 + std::max(core_margin, labels::constants::title_indent.value -
                                                                     labels::constants::label_margin.value)
                        : m.som_core->x0 + core_margin;
                allowed = {std::max(allowed.x0, left_min),
                           std::max(allowed.y0, m.som_core->y0 + core_margin),
                           std::min(allowed.x1, m.som_core->x1 - core_margin),
                           std::min(allowed.y1, m.som_core->y1 - core_margin)};
            }
            return allowed;
        };
        auto search_variant = [&](const std::string &cand_txt, double cand_sz, double cand_rot,
                                  bool keep_core, bool keep_indent, double step_mm, double max_reach,
                                  bool strict_parts, bool strict_silk_gap,
                                  bool avoid_chamfer) -> std::optional<GrTextSeat> {
            const double qsz = pcb_silk_position_precision3dp(cand_sz, nullptr);
            const double qth = stroke_for(qsz);
            const double half_th = qth / 2.0;
            const Box4 allowed = allowed_for(half_th, keep_core, keep_indent);
            if (allowed.x0 >= allowed.x1 || allowed.y0 >= allowed.y1)
                return std::nullopt;
            const Box4 local = world_text_box(node_item, cand_txt, 0.0, 0.0, cand_rot, qsz, qth, true);
            const double ax_min = allowed.x0 - local.x0;
            const double ax_max = allowed.x1 - local.x1;
            const double ay_min = allowed.y0 - local.y0;
            const double ay_max = allowed.y1 - local.y1;
            if (ax_min > ax_max + eps || ay_min > ay_max + eps)
                return std::nullopt;
            const double base_x = std::clamp(tx, ax_min, ax_max);
            const double base_y = std::clamp(ty, ay_min, ay_max);
            const double base_shift = std::hypot(base_x - tx, base_y - ty);
            if (max_reach > 0.0 && base_shift > max_reach + eps)
                return std::nullopt;
            const layout::Nm step_nm = std::max(layout::Nm{1}, layout::nearest_nm(step_mm));
            const layout::Nm reach_steps =
                max_reach > 0.0 ? layout::nearest_nm(max_reach) / step_nm + 1 : layout::Nm{0};
            layout::Nm ix_lo = -(layout::nearest_nm(std::max(0.0, base_x - ax_min)) / step_nm + 1);
            layout::Nm ix_hi = layout::nearest_nm(std::max(0.0, ax_max - base_x)) / step_nm + 1;
            layout::Nm iy_lo = -(layout::nearest_nm(std::max(0.0, base_y - ay_min)) / step_nm + 1);
            layout::Nm iy_hi = layout::nearest_nm(std::max(0.0, ay_max - base_y)) / step_nm + 1;
            if (max_reach > 0.0) {
                ix_lo = std::max(ix_lo, -reach_steps);
                ix_hi = std::min(ix_hi, reach_steps);
                iy_lo = std::max(iy_lo, -reach_steps);
                iy_hi = std::min(iy_hi, reach_steps);
            }
            const layout::Nm max_k = std::max({-ix_lo, ix_hi, -iy_lo, iy_hi});
            bool have_best = false;
            double best_dist = 0.0;
            GrTextSeat best{};
            auto test_cell = [&](layout::Nm ix, layout::Nm iy) {
                const double ax = base_x + layout::to_mm(ix * step_nm);
                const double ay = base_y + layout::to_mm(iy * step_nm);
                const double qx = pcb_silk_position_precision3dp(ax, nullptr);
                const double qy = pcb_silk_position_precision3dp(ay, nullptr);
                const double dist = std::hypot(qx - tx, qy - ty);
                if (max_reach > 0.0 && dist > max_reach + eps)
                    return;
                if (have_best && dist > best_dist + eps)
                    return;
                const Box4 cand{qx + local.x0, qy + local.y0, qx + local.x1, qy + local.y1};
                if (!rect_covers(allowed, cand))
                    return;
                if (hits_obs(cand, half_th) || hits_committed(cand, half_th, strict_silk_gap))
                    return;
                if (avoid_chamfer && hits_chamfer(cand, half_th))
                    return;
                if (strict_parts && hits_parts(cand, half_th))
                    return;
                if (!have_best || dist + eps < best_dist) {
                    have_best = true;
                    best_dist = dist;
                    best = GrTextSeat{cand_txt, qx, qy, cand_rot, qsz, qth, cand};
                }
            };
            for (layout::Nm k = 0; k <= max_k; ++k) {
                if (have_best && layout::to_mm(k * step_nm) - base_shift > best_dist + eps)
                    break;
                if (k == 0) {
                    test_cell(0, 0);
                    continue;
                }
                const layout::Nm x0 = std::max(-k, ix_lo);
                const layout::Nm x1 = std::min(k, ix_hi);
                if (-k >= iy_lo && -k <= iy_hi) {
                    for (layout::Nm ix = x0; ix <= x1; ++ix)
                        test_cell(ix, -k);
                }
                if (k >= iy_lo && k <= iy_hi) {
                    for (layout::Nm ix = x0; ix <= x1; ++ix)
                        test_cell(ix, k);
                }
                const layout::Nm y0 = std::max(-k + 1, iy_lo);
                const layout::Nm y1 = std::min(k - 1, iy_hi);
                if (-k >= ix_lo && -k <= ix_hi) {
                    for (layout::Nm iy = y0; iy <= y1; ++iy)
                        test_cell(-k, iy);
                }
                if (k >= ix_lo && k <= ix_hi) {
                    for (layout::Nm iy = y0; iy <= y1; ++iy)
                        test_cell(k, iy);
                }
            }
            if (!have_best)
                return std::nullopt;
            return best;
        };
        std::vector<double> sizes{orig_sz};
        if (orig_sz > min_h + eps) {
            const double mid_sz = pcb_silk_position_precision3dp((orig_sz + min_h) / 2.0, nullptr);
            if (mid_sz > min_h + eps && mid_sz < orig_sz - eps)
                sizes.push_back(mid_sz);
            sizes.push_back(min_h);
        }
        std::vector<std::string> texts{txt};
        if (const auto w2 = wrap_two_lines(txt))
            texts.push_back(*w2);
        if (const auto w3 = wrap_three_lines(txt))
            texts.push_back(*w3);
        const double alt_rot =
            std::fabs(trot) <= eps ? layout::constants::quarter_degrees.value : 0.0;
        const std::array<double, 2> rots{trot, alt_rot};
        auto wide_step_for = [&](bool keep_core) {
            const double span =
                (keep_core && m.som_core)
                    ? std::max(m.som_core->x1 - m.som_core->x0, m.som_core->y1 - m.som_core->y0)
                    : std::max(m.board_w, m.board_h);
            return span > gr_text_wide_scan_span_mm.value ? gr_text_coarse_step_mm.value
                                                          : gr_text_wide_step_mm.value;
        };
        auto try_all_variants = [&](bool keep_core, bool keep_indent, double step_mm,
                                    double max_reach, bool strict_parts, bool strict_silk_gap,
                                    bool avoid_chamfer) -> std::optional<GrTextSeat> {
            for (const double r : rots) {
                for (const std::string &cand_txt : texts) {
                    for (const double cand_sz : sizes) {
                        if (auto seat = search_variant(cand_txt, cand_sz, r, keep_core, keep_indent,
                                                       step_mm, max_reach, strict_parts,
                                                       strict_silk_gap, avoid_chamfer))
                            return seat;
                    }
                }
            }
            return std::nullopt;
        };
        std::optional<GrTextSeat> chosen;
        const bool keep_in_core = is_title && p.title_inside && m.som_core.has_value();
        if (keep_in_core) {
            const double core_step = wide_step_for(true);
            chosen = search_variant(txt, orig_sz, trot, true, true, fine_step, local_reach,
                                    true, true, false);
            if (!chosen)
                chosen = search_variant(txt, orig_sz, trot, true, true, core_step, 0.0,
                                        true, true, false);
            if (!chosen)
                chosen = try_all_variants(true, true, fine_step, local_reach, true, true, false);
            if (!chosen)
                chosen = try_all_variants(true, true, core_step, 0.0, true, true, false);
            if (!chosen)
                chosen = try_all_variants(true, false, fine_step, local_reach, true, true, true);
            if (!chosen)
                chosen = try_all_variants(true, false, core_step, 0.0, true, true, true);
            if (!chosen)
                chosen = try_all_variants(true, false, core_step, 0.0, false, false, true);
        }
        if (!chosen) {
            const double board_step = wide_step_for(false);
            chosen = search_variant(txt, orig_sz, trot, false, false, fine_step, local_reach,
                                    true, true, false);
            if (!chosen)
                chosen = try_all_variants(false, false, fine_step, local_reach, true, true, false);
            if (!chosen)
                chosen = try_all_variants(false, false, board_step, 0.0, true, true, false);
            if (!chosen)
                chosen = try_all_variants(false, false, fine_step, local_reach, false, false, false);
            if (!chosen)
                chosen = try_all_variants(false, false, board_step, 0.0, false, false, false);
        }
        if (chosen) {
            apply_gr_text_seat(node_item, *chosen);
            const std::size_t bi = committed_boxes[sidx].size();
            committed_boxes[sidx].push_back({chosen->box, chosen->thick / 2.0, board_owner, true});
            spatial.add_box(sidx, bi, committed_boxes[sidx].back());
        } else {
            demote_silk_layer(node_item, *side);
        }
    }
}
}
std::vector<Sexpr> descriptors(const PcbModel &m, const PcbEmitPolicy &p, const Uid &uid,
                               const Sexpr &doc, QuantizationCounts* counts,
                               const labels::LabelSeating* seats) {
    std::vector<Sexpr> out;
    Box4 raw_bounds{m.origin_x, m.origin_y, m.origin_x + m.board_w, m.origin_y + m.board_h};
    Box4 bounds = raw_bounds;
    double min_text_height = 0;
    double min_text_stroke = 0;
    SilkBoxIndex occupied(8);
    if (p.silk_to_floor && p.drc_floors) {
        const DrcFloors &floors = *p.drc_floors;
        const double silk_pad_gap = floors.silk_clearance;
        const double silk_edge_gap = std::max(floors.silk_clearance,
                                              labels::constant_mm(labels::constants::label_inset));
        const double clip_guard = labels::constant_mm(labels::constants::silk_clip_guard);
        bounds = {raw_bounds.x0 + silk_edge_gap, raw_bounds.y0 + silk_edge_gap,
                  raw_bounds.x1 - silk_edge_gap, raw_bounds.y1 - silk_edge_gap};
        min_text_height = floors.text_height;
        min_text_stroke = floors.text_thickness;
        auto pad_obstacles = collect_pad_obstacles(doc);
        for (const PadObstacle &obs : pad_obstacles[0])
            occupied.add(grow_rect(obs.box, silk_pad_gap + clip_guard), counts);
        for (const PcbCheckCopper &c : m.copper) {
            if (c.kind != "via")
                continue;
            double rad = std::max(c.size, c.drill) / 2 + silk_pad_gap + clip_guard;
            occupied.add({c.x - rad, c.y - rad, c.x + rad, c.y + rad}, counts);
        }
    }
    if (p.silk_to_floor)
        add_module_mating_obstacles(m, occupied, counts);
    std::vector<PartBody> part_bodies;
    for (const auto &i : m.insts)
        if (!p.silk_to_floor || i.side == "top") {
            const Box4 c = courtyard(i);
            occupied.add(c, counts);
            if (p.silk_to_floor) {
                Box4 body = c;
                if (i.mod && i.mod->body) {
                    const Box4 b = body_box(i);
                    occupied.add(b, counts);
                    body = {std::min(body.x0, b.x0), std::min(body.y0, b.y0),
                            std::max(body.x1, b.x1), std::max(body.y1, b.y1)};
                }
                const bool class_major = i.part_class.has_value() &&
                                         (*i.part_class == PartClass::connector || *i.part_class == PartClass::header ||
                                          *i.part_class == PartClass::module_connector || *i.part_class == PartClass::control_switch ||
                                          *i.part_class == PartClass::integrated_circuit);
                const bool is_major = class_major ||
                                      connector_fact(p.connectors, i.value) != nullptr ||
                                      lookup(p.header_descriptions, i.ref) != nullptr ||
                                      lookup(p.switch_descriptions, i.ref) != nullptr;
                part_bodies.push_back({i.ref, body, is_major});
            }
        }
    for (auto b : collect_emitted_text_boxes(doc, true, 1))
        occupied.add(b, counts);
    if (seats)
        for (const auto &seat : seats->seats)
            if (seat.seat != labels::Seat::hidden && seat.face == layout::Face::top)
                occupied.add({layout::to_mm(seat.box.x0), layout::to_mm(seat.box.y0), layout::to_mm(seat.box.x1),
                              layout::to_mm(seat.box.y1)},
                             counts);
    std::map<std::string, std::vector<std::string>> numbered;
    for (const auto &i : m.insts)
        if (const auto *fact = connector_fact(p.connectors, i.value); fact && fact->numbered_label)
            numbered[*fact->numbered_label].push_back(i.ref);
    std::map<std::string, std::string> ordinal;
    for (auto &[label, refs] : numbered) {
        std::sort(refs.begin(), refs.end());
        for (std::size_t n = 0; n < refs.size(); ++n)
            ordinal[refs[n]] = label + std::to_string(n);
    }
    if (p.labels)
    for (const auto &i : m.insts) {
        if (!connector_fact(p.connectors, i.value))
            continue;
        if (!i.silk_label)
            continue;
        std::string desc = *i.silk_label;
        if (ordinal.count(i.ref))
            desc = ordinal.at(i.ref);
        auto b = courtyard(i);
        std::array<double, layout::edge_count> distances{b.y0 - raw_bounds.y0, raw_bounds.y1 - b.y1,
                                                         b.x0 - raw_bounds.x0, raw_bounds.x1 - b.x1};
        auto edge = std::min_element(distances.begin(), distances.end());
        if (*edge > 12)
            continue;
        int direction = static_cast<int>(edge - distances.begin());
        double mx = (b.x0 + b.x1) / 2, my = (b.y0 + b.y1) / 2, x = mx, y = my,
               size = std::max(labels::constants::descriptor_height.value, min_text_height);
        bool clear = false;
        if (p.silk_to_floor) {
            auto seated = seat_descriptor_with_fallbacks(b, desc, false, min_text_height, direction,
                                                         occupied, bounds, part_bodies, i.ref, counts);
            if (!seated)
                continue;
            out.push_back(silk_text(desc, seated->x, seated->y, seated->size, uid("conn-desc:" + i.ref),
                                    counts, min_text_stroke, seated->rot));
            occupied.add(seated->box, counts);
            continue;
        } else {
            for (double gap : {1.8, 3.2, 4.6, 6., 7.6, 9.4}) {
                if (direction == 0) {
                    x = mx;
                    y = b.y1 + gap;
                } else if (direction == 1) {
                    x = mx;
                    y = b.y0 - gap;
                } else if (direction == 2) {
                    x = b.x1 + gap;
                    y = my;
                } else {
                    x = b.x0 - gap;
                    y = my;
                }
                Box4 candidate = text_box(desc, x, y, size, labels::constants::label_margin.value);
                if (!occupied.hits(candidate, counts)) {
                    clear = true;
                    break;
                }
            }
        }
        if (!clear) {
            auto seat =
                place_clear_label(b.x0, b.y0, b.x1, b.y1, desc, size, occupied, nullptr, bounds, counts);
            x = seat.x;
            y = seat.y;
        }
        out.push_back(silk_text(desc, x, y, size, uid("conn-desc:" + i.ref), counts, min_text_stroke));
        occupied.add(text_box(desc, x, y, size, labels::constants::label_margin.value), counts);
    }
    for (const auto &i : m.insts) {
        auto label = lookup(p.header_descriptions, i.ref);
        std::string prefix = "conn-desc";
        if (!label) {
            label = lookup(p.switch_descriptions, i.ref);
            prefix = "sw-desc";
        }
        if (!label)
            continue;
        auto b = courtyard(i);
        std::string text = *label;
        double size = (m.daughter_mode && min_text_height > 0) ? min_text_height : std::max(label_size(text), min_text_height);
        ClearLabel seat{};
        if (p.silk_to_floor) {
            auto seated = seat_descriptor_with_fallbacks(b, text, true, min_text_height, 0,
                                                         occupied, bounds, part_bodies, i.ref, counts,
                                                         m.daughter_mode);
            if (!seated)
                continue;
            occupied.add(seated->box, counts);
            out.push_back(silk_text(text, seated->x, seated->y, seated->size, uid(prefix + ":" + i.ref),
                                    counts, min_text_stroke, seated->rot));
            continue;
        } else {
            seat = place_clear_label(b.x0, b.y0, b.x1, b.y1, text, size, occupied, nullptr, bounds, counts);
            if (seat.extra > 8 && text.find(':') != text.npos) {
                auto short_text = trim(text.substr(0, text.find(':')));
                double ss = std::max(label_size(short_text), min_text_height);
                auto short_seat = place_clear_label(b.x0, b.y0, b.x1, b.y1, short_text, ss, occupied,
                                                    nullptr, bounds, counts);
                if (short_seat.extra < seat.extra) {
                    text = short_text;
                    size = ss;
                    seat = short_seat;
                }
            }
        }
        occupied.add(seat.box, counts);
        out.push_back(silk_text(text, seat.x, seat.y, size, uid(prefix + ":" + i.ref), counts, min_text_stroke));
    }
    return out;
}
void seat_references(const PcbModel &m, const PcbEmitPolicy &p, Sexpr &doc,
                     const labels::LabelSeating &seating) {
    if (seating.seats.size() != m.insts.size())
        throw PcbEmissionError("label seats do not match the placed parts");
    std::unordered_map<std::string, const labels::LabelSeat *> seats;
    std::size_t shown = 0, applied = 0;
    for (const auto &seat : seating.seats) {
        if (!seats.emplace(seat.reference, &seat).second)
            throw PcbEmissionError(seat.reference + ": two label seats share one reference");
        if (seat.seat != labels::Seat::hidden)
            ++shown;
    }
    for (auto &footprint : std::get<SexprList>(doc.v)) {
        if (!tag(footprint, "footprint"))
            continue;
        for (auto &prop : std::get<SexprList>(footprint.v)) {
            auto *fields = std::get_if<SexprList>(&prop.v);
            if (!fields || fields->size() <= 2)
                continue;
            const bool is_ref_prop =
                (tag(prop, "property") && sexpr_text((*fields)[1]) == "Reference") ||
                (tag(prop, "fp_text") && sexpr_text((*fields)[1]) == "reference");
            if (!is_ref_prop)
                continue;
            const auto *ref = std::get_if<std::string>(&(*fields)[2].v);
            const auto found = ref ? seats.find(*ref) : seats.end();
            if (found == seats.end())
                throw PcbEmissionError("a placed reference has no label seat");
            const auto &seat = *found->second;
            const bool already_hidden = is_hidden_node(prop);
            if (seat.seat == labels::Seat::hidden) {
                if (!already_hidden) {
                    fields->erase(std::remove_if(fields->begin(), fields->end(),
                                                 [](const Sexpr &field) { return tag(field, "hide"); }),
                                  fields->end());
                    const auto layer = std::find_if(fields->begin(), fields->end(),
                                                    [](const Sexpr &field) { return tag(field, "layer"); });
                    if (layer == fields->end())
                        throw PcbEmissionError(seat.reference + ": reference has no layer to hide on");
                    fields->insert(layer + 1, node("hide", {sym("yes")}));
                }
                break;
            }
            if (already_hidden) {
                ++applied;
                break;
            }
            auto *at = child(prop, "at");
            if (!at)
                throw PcbEmissionError(seat.reference + ": reference lost its placement");
            *at = node("at", {num(layout::to_mm(seat.local.x)), num(layout::to_mm(seat.local.y)),
                              num(seat.upright ? layout::constants::quarter_degrees.value : 0)});
            prop = set_font_size(std::move(prop), seat.height);
            if (p.drc_floors) {
                if (Sexpr *effects = child(prop, "effects")) {
                    if (Sexpr *font = child(*effects, "font")) {
                        if (Sexpr *thick = child(*font, "thickness")) {
                            auto *ta = std::get_if<SexprList>(&thick->v);
                            double cur = 0;
                            if (ta && ta->size() > 1 && sexpr_num((*ta)[1], cur) &&
                                cur < p.drc_floors->text_thickness)
                                (*ta)[1] = num(p.drc_floors->text_thickness);
                        }
                    }
                }
            }
            if (font_size(prop, 0) != seat.height)
                throw PcbEmissionError(seat.reference + ": reference has no font to size");
            ++applied;
            break;
        }
    }
    if (applied != shown)
        throw PcbEmissionError("a seated label has no reference to carry it");
}
void sanitize_silk_graphics(const PcbModel &m, const PcbEmitPolicy &p, Sexpr &doc) {
    if (!p.drc_floors)
        return;
    auto *root_ptr = std::get_if<SexprList>(&doc.v);
    if (!root_ptr)
        return;
    SexprList &root = *root_ptr;
    const DrcFloors &floors = *p.drc_floors;
    const double silk_pad_gap = floors.silk_clearance;
    const double silk_edge_gap = std::max(floors.silk_clearance,
                                          labels::constant_mm(labels::constants::label_inset));
    const double silk_line_gap = floors.silk_clearance;
    const double guard = labels::constant_mm(labels::constants::silk_clip_guard);
    const double min_seg_len = labels::constant_mm(labels::constants::min_silk_segment);
    const double eps = labels::constants::silk_clip_epsilon.value;
    const Box4 board{m.origin_x, m.origin_y, m.origin_x + m.board_w, m.origin_y + m.board_h};
    const auto obstacles = collect_pad_obstacles(doc);
    std::array<std::vector<CommittedBox>, labels::face_count> committed_boxes;
    std::array<std::vector<CommittedSeg>, labels::face_count> committed_segs;
    SanitizeIndex spatial;
    spatial.init(obstacles);
    auto push_box = [&](SilkSide s, const CommittedBox &cb) {
        const std::size_t si = side_index(s);
        const std::size_t bi = committed_boxes[si].size();
        committed_boxes[si].push_back(cb);
        spatial.add_box(si, bi, cb);
    };
    auto push_seg = [&](SilkSide s, const CommittedSeg &cs) {
        const std::size_t si = side_index(s);
        const std::size_t li = committed_segs[si].size();
        committed_segs[si].push_back(cs);
        spatial.add_seg(si, li, cs);
    };
    const std::size_t board_owner = root.size();
    collect_fp_property_boxes(root, committed_boxes, spatial);
    seat_gr_texts_clear_of_obstacles(m, p, doc, "", obstacles, committed_boxes, spatial, board_owner);
    for (std::size_t idx = 0; idx < root.size(); ++idx) {
        Sexpr &node_item = root[idx];
        if (!tag(node_item, "footprint") && !tag(node_item, "module"))
            continue;
        double fx = 0, fy = 0, fp_rot = 0;
        if (!at_of(node_item, fx, fy, fp_rot))
            continue;
        auto *fp_list = std::get_if<SexprList>(&node_item.v);
        if (!fp_list)
            continue;
        for (Sexpr &item : *fp_list) {
            if (!tag(item, "fp_text") || is_hidden_node(item))
                continue;
            const auto side = silk_side_of(item);
            const auto *tl = std::get_if<SexprList>(&item.v);
            double lx = 0, ly = 0, lrot = 0;
            if (!side || !tl || tl->size() <= 2 || !at_of(item, lx, ly, lrot))
                continue;
            double sz = 0, th = 0;
            font_dims_of(item, sz, th);
            Point2 wp = to_world(lx, ly, fx, fy, fp_rot);
            Box4 box = world_text_box(item, sexpr_text((*tl)[2]), wp.x, wp.y, lrot, sz, th, true);
            if (non_clippable_violates(box, th / 2, *side, idx, true, board,
                                       silk_pad_gap, silk_edge_gap, silk_line_gap,
                                       guard, eps, obstacles, committed_boxes,
                                       committed_segs, spatial)) {
                demote_silk_layer(item, *side);
                continue;
            }
            push_box(*side, {box, th / 2, idx, true});
        }
    }
    std::set<std::string> used_uuids;
    for (const Sexpr &n : root) {
        const std::string u = uuid_of(n);
        if (!u.empty())
            used_uuids.insert(u);
        if (tag(n, "footprint") || tag(n, "module")) {
            if (const auto *fl = std::get_if<SexprList>(&n.v)) {
                for (const Sexpr &c : *fl) {
                    const std::string cu = uuid_of(c);
                    if (!cu.empty())
                        used_uuids.insert(cu);
                }
            }
        }
    }
    std::size_t clip_seq = 0;
    auto next_clip_uuid = [&]() {
        for (;;) {
            std::string candidate =
                schematic_stable_uuid({p.board_stem, "pcb-id", "silk-clip", std::to_string(clip_seq++)});
            if (used_uuids.insert(candidate).second)
                return candidate;
        }
    };
    auto sanitize_line_prim = [&](Sexpr &item, SilkSide side, std::size_t owner, double fx, double fy,
                                  double fp_rot, bool local_coords, SexprList &dst) {
        double sx = 0, sy = 0, ex = 0, ey = 0;
        if (!point_of(item, "start", sx, sy) || !point_of(item, "end", ex, ey)) {
            dst.push_back(std::move(item));
            return;
        }
        Point2 wa = local_coords ? to_world(sx, sy, fx, fy, fp_rot) : Point2{sx, sy};
        Point2 wb = local_coords ? to_world(ex, ey, fx, fy, fp_rot) : Point2{ex, ey};
        double half_w = stroke_width_of(item, floors.text_thickness) / 2;
        auto ivs = clip_world_segment(wa.x, wa.y, wb.x, wb.y, half_w, side, owner, board,
                                      silk_pad_gap, silk_edge_gap, silk_line_gap, guard,
                                      min_seg_len, eps, obstacles, committed_boxes, committed_segs,
                                      spatial);
        if (is_unchanged_intervals(ivs, eps)) {
            push_seg(side, {wa.x, wa.y, wb.x, wb.y, half_w, owner});
            dst.push_back(std::move(item));
            return;
        }
        for (std::size_t k = 0; k < ivs.size(); ++k) {
            double wax = wa.x + ivs[k].t0 * (wb.x - wa.x);
            double way = wa.y + ivs[k].t0 * (wb.y - wa.y);
            double wbx = wa.x + ivs[k].t1 * (wb.x - wa.x);
            double wby = wa.y + ivs[k].t1 * (wb.y - wa.y);
            Point2 la = local_coords ? to_local(wax, way, fx, fy, fp_rot) : Point2{wax, way};
            Point2 lb = local_coords ? to_local(wbx, wby, fx, fy, fp_rot) : Point2{wbx, wby};
            Sexpr frag = item;
            set_line_endpoints(frag, la.x, la.y, lb.x, lb.y);
            if (k > 0)
                restamp_uuid(frag, next_clip_uuid());
            push_seg(side, {wax, way, wbx, wby, half_w, owner});
            dst.push_back(std::move(frag));
        }
    };
    auto sanitize_nonclip_prim = [&](Sexpr &item, SilkSide side, std::size_t owner, double fx,
                                     double fy, double fp_rot, SexprList &dst) {
        double half_w = stroke_width_of(item, floors.text_thickness) / 2;
        const bool ring_circle = (tag(item, "fp_circle") || tag(item, "gr_circle")) && !is_filled_prim(item);
        auto box = prim_world_box(item, fx, fy, fp_rot, eps);
        if (box && non_clippable_violates(*box, half_w, side, owner, true, board,
                                          silk_pad_gap, silk_edge_gap, silk_line_gap,
                                          guard, eps, obstacles, committed_boxes,
                                          committed_segs, spatial, ring_circle)) {
            demote_silk_layer(item, side);
        } else if (box) {
            push_box(side, {*box, half_w, owner, false});
        }
        dst.push_back(std::move(item));
    };
    auto sanitize_rect_prim = [&](Sexpr &item, SilkSide side, std::size_t owner, double fx, double fy,
                                  double fp_rot, bool local_coords, const char *line_tag, SexprList &dst) {
        double sx = 0, sy = 0, ex = 0, ey = 0;
        if (!point_of(item, "start", sx, sy) || !point_of(item, "end", ex, ey)) {
            dst.push_back(std::move(item));
            return;
        }
        if (is_filled_prim(item)) {
            sanitize_nonclip_prim(item, side, owner, fx, fy, fp_rot, dst);
            return;
        }
        double half_w = stroke_width_of(item, floors.text_thickness) / 2;
        std::array<Point2, layout::edge_count> wc =
            local_coords
                ? std::array<Point2, layout::edge_count>{{to_world(sx, sy, fx, fy, fp_rot),
                                                          to_world(ex, sy, fx, fy, fp_rot),
                                                          to_world(ex, ey, fx, fy, fp_rot),
                                                          to_world(sx, ey, fx, fy, fp_rot)}}
                : std::array<Point2, layout::edge_count>{{{sx, sy}, {ex, sy}, {ex, ey}, {sx, ey}}};
        std::array<std::vector<Interval>, layout::edge_count> edge_ivs;
        bool all_unchanged = true;
        for (std::size_t e = 0; e < layout::edge_count; ++e) {
            const Point2 &a = wc[e];
            const Point2 &b = wc[(e + 1) % layout::edge_count];
            edge_ivs[e] = clip_world_segment(a.x, a.y, b.x, b.y, half_w, side, owner, board,
                                             silk_pad_gap, silk_edge_gap, silk_line_gap, guard,
                                             min_seg_len, eps, obstacles, committed_boxes,
                                             committed_segs, spatial);
            if (!is_unchanged_intervals(edge_ivs[e], eps))
                all_unchanged = false;
        }
        if (all_unchanged) {
            for (std::size_t e = 0; e < layout::edge_count; ++e) {
                const Point2 &a = wc[e];
                const Point2 &b = wc[(e + 1) % layout::edge_count];
                push_seg(side, {a.x, a.y, b.x, b.y, half_w, owner});
            }
            dst.push_back(std::move(item));
            return;
        }
        for (std::size_t e = 0; e < layout::edge_count; ++e) {
            const Point2 &a = wc[e];
            const Point2 &b = wc[(e + 1) % layout::edge_count];
            for (const Interval &iv : edge_ivs[e]) {
                double wax = a.x + iv.t0 * (b.x - a.x);
                double way = a.y + iv.t0 * (b.y - a.y);
                double wbx = a.x + iv.t1 * (b.x - a.x);
                double wby = a.y + iv.t1 * (b.y - a.y);
                Point2 la = local_coords ? to_local(wax, way, fx, fy, fp_rot) : Point2{wax, way};
                Point2 lb = local_coords ? to_local(wbx, wby, fx, fy, fp_rot) : Point2{wbx, wby};
                push_seg(side, {wax, way, wbx, wby, half_w, owner});
                dst.push_back(make_line_from_rect(line_tag, item, la.x, la.y, lb.x, lb.y,
                                                  next_clip_uuid()));
            }
        }
    };
    SexprList rebuilt_root;
    rebuilt_root.reserve(root.size());
    for (std::size_t idx = 0; idx < root.size(); ++idx) {
        Sexpr &node_item = root[idx];
        if (tag(node_item, "gr_line")) {
            const auto side = silk_side_of(node_item);
            if (!side) {
                rebuilt_root.push_back(std::move(node_item));
                continue;
            }
            sanitize_line_prim(node_item, *side, board_owner, 0.0, 0.0, 0.0, false, rebuilt_root);
            continue;
        }
        if (tag(node_item, "gr_rect")) {
            const auto side = silk_side_of(node_item);
            if (!side) {
                rebuilt_root.push_back(std::move(node_item));
                continue;
            }
            sanitize_rect_prim(node_item, *side, board_owner, 0.0, 0.0, 0.0, false, "gr_line",
                               rebuilt_root);
            continue;
        }
        if (tag(node_item, "gr_arc") || tag(node_item, "gr_circle") || tag(node_item, "gr_poly") ||
            tag(node_item, "gr_curve")) {
            const auto side = silk_side_of(node_item);
            if (!side) {
                rebuilt_root.push_back(std::move(node_item));
                continue;
            }
            sanitize_nonclip_prim(node_item, *side, board_owner, 0.0, 0.0, 0.0, rebuilt_root);
            continue;
        }
        if (!tag(node_item, "footprint") && !tag(node_item, "module")) {
            rebuilt_root.push_back(std::move(node_item));
            continue;
        }
        double fx = 0, fy = 0, fp_rot = 0;
        auto *fp_list = std::get_if<SexprList>(&node_item.v);
        if (!fp_list || !at_of(node_item, fx, fy, fp_rot)) {
            rebuilt_root.push_back(std::move(node_item));
            continue;
        }
        SexprList rebuilt_fp;
        rebuilt_fp.reserve(fp_list->size());
        for (Sexpr &item : *fp_list) {
            const auto side = silk_side_of(item);
            if (!side) {
                rebuilt_fp.push_back(std::move(item));
                continue;
            }
            if (tag(item, "fp_line")) {
                sanitize_line_prim(item, *side, idx, fx, fy, fp_rot, true, rebuilt_fp);
                continue;
            }
            if (tag(item, "fp_rect")) {
                sanitize_rect_prim(item, *side, idx, fx, fy, fp_rot, true, "fp_line", rebuilt_fp);
                continue;
            }
            if (tag(item, "fp_arc") || tag(item, "fp_circle") || tag(item, "fp_poly") ||
                tag(item, "fp_curve")) {
                sanitize_nonclip_prim(item, *side, idx, fx, fy, fp_rot, rebuilt_fp);
                continue;
            }
            rebuilt_fp.push_back(std::move(item));
        }
        *fp_list = std::move(rebuilt_fp);
        rebuilt_root.push_back(std::move(node_item));
    }
    root = std::move(rebuilt_root);
}
std::string refresh_routed_silkscreen(const PcbModel &base_model, const PcbEmitPolicy &policy,
                                      const std::string &routed_board_text) {
    const bool want_descriptors = policy.labels || !policy.switch_descriptions.empty() || !policy.header_descriptions.empty();
    if (!policy.silk_to_floor || !want_descriptors || routed_board_text.empty())
        return routed_board_text;
    Sexpr doc = sexpr_loads(routed_board_text);
    auto *root_ptr = std::get_if<SexprList>(&doc.v);
    if (!root_ptr)
        return routed_board_text;
    PcbModel routed_model = base_model;
    const double dedup_tol = via_dedup_tol_mm.value;
    for (const Sexpr &item : *root_ptr) {
        if (!tag(item, "via"))
            continue;
        double vx = 0.0, vy = 0.0, vrot = 0.0, dia = 0.0, drill = 0.0;
        if (!at_of(item, vx, vy, vrot))
            continue;
        if (const Sexpr *sz = child_const(item, "size")) {
            const auto *a = std::get_if<SexprList>(&sz->v);
            if (a && a->size() > 1)
                sexpr_num((*a)[1], dia);
        }
        if (const Sexpr *dr = child_const(item, "drill")) {
            const auto *a = std::get_if<SexprList>(&dr->v);
            if (a && a->size() > 1)
                sexpr_num((*a)[1], drill);
        }
        if (dia <= 0.0 && drill <= 0.0)
            continue;
        bool duplicate = false;
        for (const PcbCheckCopper &existing : routed_model.copper) {
            if (existing.kind == "via" && std::fabs(existing.x - vx) <= dedup_tol &&
                std::fabs(existing.y - vy) <= dedup_tol) {
                duplicate = true;
                break;
            }
        }
        if (duplicate)
            continue;
        PcbCheckCopper via;
        via.kind = "via";
        via.x = vx;
        via.y = vy;
        via.size = std::max(dia, drill);
        via.drill = drill;
        if (const Sexpr *nt = child_const(item, "net")) {
            const auto *a = std::get_if<SexprList>(&nt->v);
            double net_val = 0.0;
            if (a && a->size() > 1 && sexpr_num((*a)[1], net_val)) {
                for (const auto &[name, net_id] : routed_model.net_numbers) {
                    if (static_cast<double>(net_id) == net_val) {
                        via.net = net_id;
                        via.net_name = name;
                        break;
                    }
                }
            }
        }
        routed_model.copper.push_back(std::move(via));
    }
    std::optional<labels::LabelSeating> new_seats;
    if (policy.labels) {
        new_seats = labels::seat_labels(routed_model, policy);
        seat_references(routed_model, policy, doc, *new_seats);
    }
    const bool have_stem = !policy.board_stem.empty();
    const std::string board_uid =
        have_stem ? schematic_stable_uuid({policy.board_stem, "pcb"}) : std::string();
    std::string title_uuid;
    std::set<std::string> old_desc_uuids;
    if (have_stem) {
        title_uuid = schematic_stable_uuid({board_uid, "pcb-id", "som-silk:label", "0"});
        for (const auto &inst : routed_model.insts) {
            for (const char *seq : {"0", "1"}) {
                old_desc_uuids.insert(
                    schematic_stable_uuid({board_uid, "pcb-id", "conn-desc:" + inst.ref, seq}));
                old_desc_uuids.insert(
                    schematic_stable_uuid({board_uid, "pcb-id", "sw-desc:" + inst.ref, seq}));
            }
        }
    }
    root_ptr->erase(
        std::remove_if(root_ptr->begin(), root_ptr->end(), [&](const Sexpr &item) {
            if (!tag(item, "gr_text"))
                return false;
            const std::string id = uuid_of(item);
            if (starts(id, "conn-desc:") || starts(id, "sw-desc:"))
                return true;
            return !id.empty() && old_desc_uuids.count(id) != 0;
        }),
        root_ptr->end());
    {
        const auto pre_obstacles = collect_pad_obstacles(doc);
        std::array<std::vector<CommittedBox>, labels::face_count> pre_boxes;
        SanitizeIndex pre_spatial;
        pre_spatial.init(pre_obstacles);
        collect_fp_property_boxes(*root_ptr, pre_boxes, pre_spatial);
        seat_gr_texts_clear_of_obstacles(routed_model, policy, doc, title_uuid, pre_obstacles,
                                         pre_boxes, pre_spatial, root_ptr->size());
    }
    std::map<std::string, std::size_t> seqs;
    Uid uid = [&](const std::string &key) {
        return have_stem
                   ? schematic_stable_uuid({board_uid, "pcb-id", key, std::to_string(seqs[key]++)})
                   : key + ":" + std::to_string(seqs[key]++);
    };
    auto fresh_descriptors = descriptors(routed_model, policy, uid, doc, nullptr, new_seats ? &*new_seats : nullptr);
    root_ptr->insert(root_ptr->end(), fresh_descriptors.begin(), fresh_descriptors.end());
    sanitize_silk_graphics(routed_model, policy, doc);
    return sexpr_dumps(doc) + "\n";
}
int declutter(const PcbModel &m, Sexpr &doc, QuantizationCounts* counts) {
    Box4 bounds{m.origin_x, m.origin_y, m.origin_x + m.board_w, m.origin_y + m.board_h};
    SilkBoxIndex top(8), bottom(8), placed_top(8), placed_bottom(8);
    std::unordered_map<std::string, Box4> courts;
    for (const auto &i : m.insts) {
        auto b = courtyard(i);
        top.add(b, counts);
        if (i.side == "bottom")
            bottom.add(b, counts);
        courts[i.ref] = b;
    }
    for (auto b : collect_gr_text_boxes(doc, 1))
        top.add(b, counts);
    auto &root = std::get<SexprList>(doc.v);
    for (const auto &n : root)
        if (tag(n, "footprint") || tag(n, "module")) {
            auto [a, b] = collect_fp_silk_gfx(n);
            for (auto r : a)
                top.add(r, counts);
            for (auto r : b)
                bottom.add(r, counts);
        }
    int moved = 0;
    for (const auto &row : collect_refdes_rows(doc, courts, 1)) {
        auto &occ = row.bottom ? bottom : top;
        auto &placed = row.bottom ? placed_bottom : placed_top;
        auto move =
            place_refdes(row.court, row.ref, row.size, row.text_box, occ, placed, bounds, row.fp_x,
                         row.fp_y, row.cos_a, row.sin_a, .8, .02, 8, 1e-9, .5, {.78, .62}, counts);
        placed.add(move.add_box, counts);
        if (move.moved) {
            auto &prop = std::get<SexprList>(root.at(row.footprint_index).v).at(row.property_index);
            auto at = child(prop, "at");
            if (!at)
                throw PcbEmissionError("reference lost its placement");
            auto &xy = std::get<SexprList>(at->v);
            xy.at(1) = num(move.local_x);
            xy.at(2) = num(move.local_y);
            if (move.size != row.size)
                prop = set_font_size(std::move(prop), move.size);
            ++moved;
        }
    }
    return moved;
}
} // namespace schgen::pcb_emission
