#include "pcb_silk_internal.hpp"

namespace schgen::pcb_emission::silk_detail {
namespace {

double raw_stroke_width(const Sexpr &n) {
    double w = 0.0;
    if (const Sexpr *stroke = child_const(n, "stroke")) {
        child_num(*stroke, "width", w);
    } else {
        child_num(n, "width", w);
    }
    return w;
}

std::optional<Box4> arc_world_box(const Sexpr &item, double fx, double fy, double fp_rot, double eps) {
    double sx = 0, sy = 0, mx = 0, my = 0, ex = 0, ey = 0;
    if (!point_of(item, "start", sx, sy) || !point_of(item, "end", ex, ey))
        return std::nullopt;
    Box4 box;
    bool have = false;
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
            std::array<Point2, layout::edge_count> cardinals{
                {{cx + rad, cy}, {cx - rad, cy}, {cx, cy + rad}, {cx, cy - rad}}};
            for (const Point2 &pt : cardinals) {
                double side = chord_x * (pt.y - ws.y) - chord_y * (pt.x - ws.x);
                if (side * mid_side >= 0)
                    expand_box(box, have, pt.x, pt.y);
            }
        }
    }
    return box;
}

std::optional<Box4> pts_world_box(const Sexpr &item, double fx, double fy, double fp_rot) {
    Box4 box;
    bool have = false;
    const Sexpr *pts = child_const(item, "pts");
    const auto *pa = pts ? std::get_if<SexprList>(&pts->v) : nullptr;
    if (!pa)
        return std::nullopt;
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
    return have ? std::optional<Box4>(box) : std::nullopt;
}

}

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
                QuantizationCounts *counts, double min_stroke, double rotation) {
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
    static constexpr std::string_view spaces[] = {
        " ", "\t", "\n", "\r", "\f", "\v", "\x1c", "\x1d", "\x1e", "\x1f",
        "\xc2\x85", "\xc2\xa0", "\xe1\x9a\x80", "\xe2\x80\x80", "\xe2\x80\x81",
        "\xe2\x80\x82", "\xe2\x80\x83", "\xe2\x80\x84", "\xe2\x80\x85", "\xe2\x80\x86",
        "\xe2\x80\x87", "\xe2\x80\x88", "\xe2\x80\x89", "\xe2\x80\x8a", "\xe2\x80\xa8",
        "\xe2\x80\xa9", "\xe2\x80\xaf", "\xe2\x81\x9f", "\xe3\x80\x80"};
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

bool child_num(const Sexpr &n, const std::string &key, double &out) {
    const Sexpr *c = child_const(n, key);
    const auto *a = c ? std::get_if<SexprList>(&c->v) : nullptr;
    return a && a->size() > 1 && sexpr_num((*a)[1], out);
}

std::string uuid_of(const Sexpr &n) {
    const Sexpr *u = child_const(n, "uuid");
    const auto *a = u ? std::get_if<SexprList>(&u->v) : nullptr;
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
    const auto *a = p ? std::get_if<SexprList>(&p->v) : nullptr;
    return a && a->size() > 2 && sexpr_num((*a)[1], x) && sexpr_num((*a)[2], y);
}

bool at_of(const Sexpr &n, double &x, double &y, double &rot) {
    const Sexpr *p = child_const(n, "at");
    const auto *a = p ? std::get_if<SexprList>(&p->v) : nullptr;
    if (!a || a->size() <= 2 || !sexpr_num((*a)[1], x) || !sexpr_num((*a)[2], y))
        return false;
    rot = 0;
    if (a->size() > 3)
        sexpr_num((*a)[3], rot);
    return true;
}

std::optional<SilkSide> silk_side_of(const Sexpr &n) {
    const Sexpr *layer = child_const(n, "layer");
    const auto *a = layer ? std::get_if<SexprList>(&layer->v) : nullptr;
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
    auto *a = layer ? std::get_if<SexprList>(&layer->v) : nullptr;
    if (!a || a->size() <= 1)
        return;
    (*a)[1] = str(side == SilkSide::front ? "F.Fab" : "B.Fab");
}

double stroke_width_of(const Sexpr &n, double floor_w) {
    double w = raw_stroke_width(n);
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
        double sx = 0, sy = 0;
        if (point_of(*font, "size", sx, sy))
            size = std::max(sx, sy);
        child_num(*font, "thickness", thick);
    }
    thick = std::max(thick, size * text_box_stroke_ratio.value);
}

bool is_filled_prim(const Sexpr &n) {
    const Sexpr *fill = child_const(n, "fill");
    const auto *a = fill ? std::get_if<SexprList>(&fill->v) : nullptr;
    if (!a || a->size() <= 1)
        return false;
    const std::string mode = sexpr_text((*a)[1]);
    return !mode.empty() && mode != "none" && mode != "no";
}

double raw_prim_half_width(const Sexpr &n) {
    const double w = raw_stroke_width(n);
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
    if (tag(item, "fp_circle") || tag(item, "gr_circle")) {
        double cx = 0, cy = 0, ex = 0, ey = 0;
        if (!point_of(item, "center", cx, cy) || !point_of(item, "end", ex, ey))
            return std::nullopt;
        Point2 wc = to_world(cx, cy, fx, fy, fp_rot);
        double rad = std::hypot(ex - cx, ey - cy);
        return Box4{wc.x - rad, wc.y - rad, wc.x + rad, wc.y + rad};
    }
    if (tag(item, "fp_arc") || tag(item, "gr_arc"))
        return arc_world_box(item, fx, fy, fp_rot, eps);
    if (tag(item, "fp_rect") || tag(item, "gr_rect")) {
        double sx = 0, sy = 0, ex = 0, ey = 0;
        if (!point_of(item, "start", sx, sy) || !point_of(item, "end", ex, ey))
            return std::nullopt;
        Box4 box;
        bool have = false;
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
        Box4 box;
        bool have = false;
        Point2 ws = to_world(sx, sy, fx, fy, fp_rot);
        Point2 we = to_world(ex, ey, fx, fy, fp_rot);
        expand_box(box, have, ws.x, ws.y);
        expand_box(box, have, we.x, we.y);
        return box;
    }
    return pts_world_box(item, fx, fy, fp_rot);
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

}
