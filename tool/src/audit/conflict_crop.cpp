#include "schgen/conflict_suite.hpp"

#include "schgen/named_constant.hpp"
#include "schgen/route_bridge.hpp"
#include "schgen/route_power.hpp"
#include "schgen/sexpr.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace schgen {
namespace {

constexpr NamedConstant half_turn_deg{"crop_half_turn_deg", 180.0, "deg", "definition",
    "degrees in a half turn for converting KiCad footprint rotation angles to radians"};
constexpr NamedConstant edge_stroke_width_mm{"crop_edge_stroke_width_mm", 0.1, "mm", "policy",
    "line width emitted for cropped Edge.Cuts board outline segments"};
constexpr NamedConstant min_zone_area_mm2{"crop_min_zone_area_mm2", 1e-6, "mm2", "policy",
    "minimum polygon area retained after clipping a KiCad copper pour or keepout zone to the crop box"};
constexpr NamedConstant vertex_dedup_eps_mm{"crop_vertex_dedup_eps_mm", 1e-6, "mm", "policy",
    "vertex coincidence tolerance when deduplicating clipped zone polygon corners"};
constexpr NamedConstant min_segment_len_mm{"crop_min_segment_len_mm", 1e-4, "mm", "policy",
    "minimum copper segment length retained after clipping a trace against the crop boundary"};
constexpr NamedConstant half_scale{"crop_half_scale", 0.5, "ratio", "definition",
    "factor of one half used to derive pad and segment half-widths from full dimensions"};
constexpr NamedConstant min_polygon_vertices{"crop_min_polygon_vertices", 3, "vertices", "definition",
    "minimum distinct vertices required for a valid closed KiCad zone polygon"};
constexpr NamedConstant two_area_scale{"crop_two_area_scale", 0.5, "ratio", "definition",
    "shoelace formula factor converting twice signed area to unsigned polygon area"};
[[maybe_unused]] constexpr std::array conflict_crop_registry{
    half_turn_deg, edge_stroke_width_mm, min_zone_area_mm2, vertex_dedup_eps_mm,
    min_segment_len_mm, half_scale, min_polygon_vertices, two_area_scale};

struct Pt2 {
    double x = 0.0;
    double y = 0.0;
};

struct Rect2 {
    double x0 = 0.0;
    double y0 = 0.0;
    double x1 = 0.0;
    double y1 = 0.0;
};

const SexprList* list_of(const Sexpr& node) {
    return std::get_if<SexprList>(&node.v);
}

SexprList* list_of_mut(Sexpr& node) {
    return std::get_if<SexprList>(&node.v);
}

std::string head(const Sexpr& node) {
    const SexprList* items = list_of(node);
    if (!items || items->empty()) return {};
    const auto* sym = std::get_if<Sexpr::Sym>(&items->front().v);
    return sym ? sym->name : std::string();
}

std::string text_at(const Sexpr& node, std::size_t index) {
    const SexprList* items = list_of(node);
    if (!items || index >= items->size()) return {};
    if (const auto* s = std::get_if<std::string>(&(*items)[index].v)) return *s;
    if (const auto* sym = std::get_if<Sexpr::Sym>(&(*items)[index].v)) return sym->name;
    return {};
}

std::optional<double> number_at(const Sexpr& node, std::size_t index) {
    const SexprList* items = list_of(node);
    if (!items || index >= items->size()) return std::nullopt;
    if (const auto* val = std::get_if<double>(&(*items)[index].v)) return *val;
    return std::nullopt;
}

const Sexpr* child(const Sexpr& node, const std::string& name) {
    const SexprList* items = list_of(node);
    if (!items) return nullptr;
    for (const Sexpr& entry : *items) {
        if (head(entry) == name) return &entry;
    }
    return nullptr;
}

Sexpr* child_mut(Sexpr& node, const std::string& name) {
    SexprList* items = list_of_mut(node);
    if (!items) return nullptr;
    for (Sexpr& entry : *items) {
        if (head(entry) == name) return &entry;
    }
    return nullptr;
}

std::vector<const Sexpr*> children(const Sexpr& node, const std::string& name) {
    std::vector<const Sexpr*> out;
    if (const SexprList* items = list_of(node)) {
        for (const Sexpr& entry : *items) {
            if (head(entry) == name) out.push_back(&entry);
        }
    }
    return out;
}

Sexpr make_sym(std::string name) {
    return Sexpr{Sexpr::Sym{std::move(name)}};
}

Sexpr make_xy_node(const char* tag, double x, double y) {
    return Sexpr{SexprList{make_sym(tag), Sexpr{x}, Sexpr{y}}};
}

void widen_pt(std::optional<Rect2>& dst, double x, double y) {
    if (!dst) {
        dst = Rect2{x, y, x, y};
        return;
    }
    dst->x0 = std::min(dst->x0, x);
    dst->y0 = std::min(dst->y0, y);
    dst->x1 = std::max(dst->x1, x);
    dst->y1 = std::max(dst->y1, y);
}

void widen_rect(std::optional<Rect2>& dst, const Rect2& box) {
    widen_pt(dst, box.x0, box.y0);
    widen_pt(dst, box.x1, box.y1);
}

bool rects_overlap(const Rect2& a, const Rect2& b) {
    return a.x0 <= b.x1 && a.x1 >= b.x0 && a.y0 <= b.y1 && a.y1 >= b.y0;
}

bool pt_in_rect(double x, double y, const Rect2& r) {
    return x >= r.x0 && x <= r.x1 && y >= r.y0 && y <= r.y1;
}

Pt2 turn_local(double lx, double ly, double deg, double fx, double fy) {
    const double rad = deg * std::acos(-1.0) / half_turn_deg.value;
    const double c = std::cos(rad);
    const double s = std::sin(rad);
    return {fx + lx * c + ly * s, fy - lx * s + ly * c};
}

Rect2 pad_world_box(const Sexpr& pad, double fx, double fy, double frot) {
    const Sexpr* at = child(pad, "at");
    const Sexpr* sz = child(pad, "size");
    const double lx = at ? number_at(*at, 1).value_or(0.0) : 0.0;
    const double ly = at ? number_at(*at, 2).value_or(0.0) : 0.0;
    const double prot = at ? number_at(*at, 3).value_or(frot) : frot;
    const double w = sz ? number_at(*sz, 1).value_or(0.0) : 0.0;
    const double h = sz ? number_at(*sz, 2).value_or(0.0) : 0.0;
    const Pt2 ctr = turn_local(lx, ly, frot, fx, fy);
    const double rad = prot * std::acos(-1.0) / half_turn_deg.value;
    const double ac = std::abs(std::cos(rad));
    const double as = std::abs(std::sin(rad));
    const double hx = half_scale.value * (w * ac + h * as);
    const double hy = half_scale.value * (w * as + h * ac);
    return {ctr.x - hx, ctr.y - hy, ctr.x + hx, ctr.y + hy};
}

std::string footprint_reference(const Sexpr& fp) {
    for (const Sexpr* prop : children(fp, "property")) {
        if (text_at(*prop, 1) == "Reference") return text_at(*prop, 2);
    }
    for (const Sexpr* txt : children(fp, "fp_text")) {
        if (text_at(*txt, 1) == "reference") return text_at(*txt, 2);
    }
    return {};
}

std::optional<int> node_net_number(const Sexpr& node) {
    const Sexpr* net = child(node, "net");
    if (!net) return std::nullopt;
    const auto num = number_at(*net, 1);
    if (!num) return std::nullopt;
    return static_cast<int>(std::llround(*num));
}

std::string node_net_name(const Sexpr& node, const std::map<int, std::string>& num_to_name) {
    const Sexpr* net = child(node, "net");
    if (!net) return {};
    const std::string inline_name = text_at(*net, 2);
    if (!inline_name.empty()) return inline_name;
    const auto num = number_at(*net, 1);
    if (!num) return {};
    const auto it = num_to_name.find(static_cast<int>(std::llround(*num)));
    return it == num_to_name.end() ? std::string() : it->second;
}

void read_net_maps(const Sexpr& pcb, std::map<int, std::string>& num_to_name,
                   std::map<std::string, int>& name_to_num) {
    for (const Sexpr* entry : children(pcb, "net")) {
        const auto num = number_at(*entry, 1);
        if (!num) continue;
        const int id = static_cast<int>(std::llround(*num));
        const std::string name = text_at(*entry, 2);
        num_to_name[id] = name;
        if (id != 0 && !name.empty()) name_to_num[name] = id;
    }
}

Rect2 read_edge_outline(const Sexpr& pcb) {
    std::optional<Rect2> outline;
    for (const char* kind : {"gr_rect", "gr_line", "gr_poly", "gr_arc"}) {
        for (const Sexpr* entry : children(pcb, kind)) {
            const Sexpr* layer = child(*entry, "layer");
            if (!layer || text_at(*layer, 1) != "Edge.Cuts") continue;
            for (const char* key : {"start", "end", "mid"}) {
                if (const Sexpr* pt = child(*entry, key)) {
                    const auto x = number_at(*pt, 1);
                    const auto y = number_at(*pt, 2);
                    if (x && y) widen_pt(outline, *x, *y);
                }
            }
            if (const Sexpr* pts = child(*entry, "pts")) {
                for (const Sexpr* xy : children(*pts, "xy")) {
                    const auto x = number_at(*xy, 1);
                    const auto y = number_at(*xy, 2);
                    if (x && y) widen_pt(outline, *x, *y);
                }
            }
        }
    }
    if (!outline || outline->x1 <= outline->x0 || outline->y1 <= outline->y0)
        throw std::runtime_error("conflict-crop: board file has no valid Edge.Cuts outline");
    return *outline;
}

void absorb_target_footprints(const Sexpr& pcb, const std::map<int, std::string>& num_to_name,
                              const std::set<std::string>& wanted_nets,
                              const std::set<std::string>& wanted_pins,
                              std::optional<Rect2>& target) {
    for (const Sexpr* fp : children(pcb, "footprint")) {
        const Sexpr* at = child(*fp, "at");
        if (!at) continue;
        const double fx = number_at(*at, 1).value_or(0.0);
        const double fy = number_at(*at, 2).value_or(0.0);
        const double frot = number_at(*at, 3).value_or(0.0);
        const std::string ref = footprint_reference(*fp);
        for (const Sexpr* pad : children(*fp, "pad")) {
            const std::string pin_id = ref + "." + text_at(*pad, 1);
            const std::string net_name = node_net_name(*pad, num_to_name);
            if ((!net_name.empty() && wanted_nets.count(net_name) != 0) || wanted_pins.count(pin_id) != 0) {
                widen_rect(target, pad_world_box(*pad, fx, fy, frot));
            }
        }
    }
}

void absorb_target_copper(const Sexpr& pcb, const std::map<int, std::string>& num_to_name,
                          const std::set<std::string>& wanted_nets,
                          std::optional<Rect2>& target) {
    for (const Sexpr* seg : children(pcb, "segment")) {
        const std::string net_name = node_net_name(*seg, num_to_name);
        if (net_name.empty() || wanted_nets.count(net_name) == 0) continue;
        const Sexpr* s = child(*seg, "start");
        const Sexpr* e = child(*seg, "end");
        const Sexpr* w = child(*seg, "width");
        if (!s || !e) continue;
        const double hw = half_scale.value * (w ? number_at(*w, 1).value_or(0.0) : 0.0);
        const double sx = number_at(*s, 1).value_or(0.0);
        const double sy = number_at(*s, 2).value_or(0.0);
        const double ex = number_at(*e, 1).value_or(0.0);
        const double ey = number_at(*e, 2).value_or(0.0);
        widen_rect(target, {std::min(sx, ex) - hw, std::min(sy, ey) - hw,
                            std::max(sx, ex) + hw, std::max(sy, ey) + hw});
    }
    for (const Sexpr* via : children(pcb, "via")) {
        const std::string net_name = node_net_name(*via, num_to_name);
        if (net_name.empty() || wanted_nets.count(net_name) == 0) continue;
        const Sexpr* at = child(*via, "at");
        const Sexpr* sz = child(*via, "size");
        if (!at) continue;
        const double x = number_at(*at, 1).value_or(0.0);
        const double y = number_at(*at, 2).value_or(0.0);
        const double r = half_scale.value * (sz ? number_at(*sz, 1).value_or(0.0) : 0.0);
        widen_rect(target, {x - r, y - r, x + r, y + r});
    }
}

bool clip_segment_to_rect(Pt2& a, Pt2& b, const Rect2& r) {
    const double dx = b.x - a.x;
    const double dy = b.y - a.y;
    double t0 = 0.0;
    double t1 = 1.0;
    const std::array<std::pair<double, double>, 4> edges{{
        {-dx, a.x - r.x0},
        {dx, r.x1 - a.x},
        {-dy, a.y - r.y0},
        {dy, r.y1 - a.y},
    }};
    for (const auto& [p, q] : edges) {
        if (p == 0.0) {
            if (q < 0.0) return false;
            continue;
        }
        const double ratio = q / p;
        if (p < 0.0) {
            if (ratio > t1) return false;
            if (ratio > t0) t0 = ratio;
        } else {
            if (ratio < t0) return false;
            if (ratio < t1) t1 = ratio;
        }
    }
    const Pt2 na{a.x + t0 * dx, a.y + t0 * dy};
    const Pt2 nb{a.x + t1 * dx, a.y + t1 * dy};
    a = na;
    b = nb;
    return true;
}

template <typename InsideFn, typename IntersectFn>
std::vector<Pt2> clip_polygon_halfplane(const std::vector<Pt2>& poly, InsideFn&& inside,
                                        IntersectFn&& intersect) {
    std::vector<Pt2> out;
    if (poly.empty()) return out;
    Pt2 prev = poly.back();
    bool prev_in = inside(prev);
    for (const Pt2& curr : poly) {
        const bool curr_in = inside(curr);
        if (curr_in) {
            if (!prev_in) out.push_back(intersect(prev, curr));
            out.push_back(curr);
        } else if (prev_in) {
            out.push_back(intersect(prev, curr));
        }
        prev = curr;
        prev_in = curr_in;
    }
    return out;
}

double polygon_area_mm2(const std::vector<Pt2>& poly) {
    if (poly.size() < static_cast<std::size_t>(min_polygon_vertices.value)) return 0.0;
    double sum = 0.0;
    for (std::size_t i = 0, j = poly.size() - 1; i < poly.size(); j = i++) {
        sum += poly[j].x * poly[i].y - poly[i].x * poly[j].y;
    }
    return std::abs(sum) * two_area_scale.value;
}

std::vector<Pt2> clip_polygon_to_rect(const std::vector<Pt2>& input, const Rect2& r) {
    const auto lerp_x = [](const Pt2& a, const Pt2& b, double x) -> Pt2 {
        const double denom = b.x - a.x;
        const double t = denom == 0.0 ? 0.0 : (x - a.x) / denom;
        return {x, a.y + t * (b.y - a.y)};
    };
    const auto lerp_y = [](const Pt2& a, const Pt2& b, double y) -> Pt2 {
        const double denom = b.y - a.y;
        const double t = denom == 0.0 ? 0.0 : (y - a.y) / denom;
        return {a.x + t * (b.x - a.x), y};
    };
    std::vector<Pt2> poly = clip_polygon_halfplane(
        input, [&](const Pt2& p) { return p.x >= r.x0; },
        [&](const Pt2& a, const Pt2& b) { return lerp_x(a, b, r.x0); });
    poly = clip_polygon_halfplane(
        poly, [&](const Pt2& p) { return p.x <= r.x1; },
        [&](const Pt2& a, const Pt2& b) { return lerp_x(a, b, r.x1); });
    poly = clip_polygon_halfplane(
        poly, [&](const Pt2& p) { return p.y >= r.y0; },
        [&](const Pt2& a, const Pt2& b) { return lerp_y(a, b, r.y0); });
    poly = clip_polygon_halfplane(
        poly, [&](const Pt2& p) { return p.y <= r.y1; },
        [&](const Pt2& a, const Pt2& b) { return lerp_y(a, b, r.y1); });
    std::vector<Pt2> clean;
    for (const Pt2& pt : poly) {
        if (!clean.empty() && std::hypot(pt.x - clean.back().x, pt.y - clean.back().y) <= vertex_dedup_eps_mm.value)
            continue;
        clean.push_back(pt);
    }
    if (clean.size() > 1 && std::hypot(clean.front().x - clean.back().x, clean.front().y - clean.back().y) <= vertex_dedup_eps_mm.value)
        clean.pop_back();
    if (clean.size() < static_cast<std::size_t>(min_polygon_vertices.value) ||
        polygon_area_mm2(clean) <= min_zone_area_mm2.value)
        return {};
    return clean;
}

std::optional<Sexpr> crop_zone_node(const Sexpr& zone, const Rect2& crop) {
    const Sexpr* polygon = child(zone, "polygon");
    const Sexpr* pts = polygon ? child(*polygon, "pts") : nullptr;
    if (!pts) return std::nullopt;
    std::vector<Pt2> raw;
    for (const Sexpr* xy : children(*pts, "xy")) {
        const auto x = number_at(*xy, 1);
        const auto y = number_at(*xy, 2);
        if (x && y) raw.push_back({*x, *y});
    }
    const std::vector<Pt2> clipped = clip_polygon_to_rect(raw, crop);
    if (clipped.empty()) return std::nullopt;
    Sexpr copy = zone;
    SexprList* items = list_of_mut(copy);
    if (!items) return std::nullopt;
    items->erase(std::remove_if(items->begin(), items->end(),
                                [](const Sexpr& sub) { return head(sub) == "filled_polygon"; }),
                 items->end());
    Sexpr* poly_mut = child_mut(copy, "polygon");
    Sexpr* pts_mut = poly_mut ? child_mut(*poly_mut, "pts") : nullptr;
    if (!pts_mut) return std::nullopt;
    SexprList new_pts;
    new_pts.push_back(make_sym("pts"));
    for (const Pt2& pt : clipped) new_pts.push_back(make_xy_node("xy", pt.x, pt.y));
    pts_mut->v = std::move(new_pts);
    return copy;
}

void demote_sensed_uuid(Sexpr& node) {
    Sexpr* uid = child_mut(node, "uuid");
    if (!uid) return;
    SexprList* items = list_of_mut(*uid);
    if (!items || items->size() < 2) return;
    const auto* str = std::get_if<std::string>(&(*items)[1].v);
    if (!str) return;
    const std::string needle = std::string(route::copper_identity) + route::sensed_family + "-";
    const std::size_t pos = str->find(needle);
    if (pos == std::string::npos) return;
    std::string updated = *str;
    updated.replace(pos, needle.size(), std::string(route::copper_identity) + "crop-");
    (*items)[1].v = std::move(updated);
}

std::optional<Sexpr> crop_segment_node(const Sexpr& seg, const Rect2& crop) {
    const Sexpr* s = child(seg, "start");
    const Sexpr* e = child(seg, "end");
    if (!s || !e) return std::nullopt;
    const auto sx = number_at(*s, 1);
    const auto sy = number_at(*s, 2);
    const auto ex = number_at(*e, 1);
    const auto ey = number_at(*e, 2);
    if (!sx || !sy || !ex || !ey) return std::nullopt;
    Pt2 a{*sx, *sy};
    Pt2 b{*ex, *ey};
    if (pt_in_rect(a.x, a.y, crop) && pt_in_rect(b.x, b.y, crop)) {
        Sexpr copy = seg;
        demote_sensed_uuid(copy);
        return copy;
    }
    if (!clip_segment_to_rect(a, b, crop)) return std::nullopt;
    if (std::hypot(b.x - a.x, b.y - a.y) <= min_segment_len_mm.value) return std::nullopt;
    Sexpr copy = seg;
    if (Sexpr* sm = child_mut(copy, "start")) *sm = make_xy_node("start", a.x, a.y);
    if (Sexpr* em = child_mut(copy, "end")) *em = make_xy_node("end", b.x, b.y);
    demote_sensed_uuid(copy);
    return copy;
}

bool via_overlaps_rect(const Sexpr& via, const Rect2& crop) {
    const Sexpr* at = child(via, "at");
    if (!at) return false;
    const auto x = number_at(*at, 1);
    const auto y = number_at(*at, 2);
    if (!x || !y) return false;
    const Sexpr* sz = child(via, "size");
    const double r = half_scale.value * (sz ? number_at(*sz, 1).value_or(0.0) : 0.0);
    return rects_overlap({*x - r, *y - r, *x + r, *y + r}, crop);
}

std::optional<Sexpr> crop_footprint_node(const Sexpr& fp, const Rect2& crop, std::set<int>& kept_net_nums) {
    const Sexpr* at = child(fp, "at");
    if (!at) return std::nullopt;
    const double fx = number_at(*at, 1).value_or(0.0);
    const double fy = number_at(*at, 2).value_or(0.0);
    const double frot = number_at(*at, 3).value_or(0.0);
    const std::vector<const Sexpr*> pads = children(fp, "pad");
    if (pads.empty()) {
        if (!pt_in_rect(fx, fy, crop)) return std::nullopt;
        return fp;
    }
    std::size_t kept_pads = 0;
    for (const Sexpr* pad : pads) {
        if (rects_overlap(pad_world_box(*pad, fx, fy, frot), crop)) ++kept_pads;
    }
    if (kept_pads == 0) return std::nullopt;
    Sexpr copy = fp;
    if (kept_pads < pads.size()) {
        if (SexprList* items = list_of_mut(copy)) {
            items->erase(std::remove_if(items->begin(), items->end(), [&](const Sexpr& sub) {
                return head(sub) == "pad" && !rects_overlap(pad_world_box(sub, fx, fy, frot), crop);
            }), items->end());
        }
    }
    for (const Sexpr* pad : children(copy, "pad")) {
        if (const auto num = node_net_number(*pad)) {
            if (*num != 0) kept_net_nums.insert(*num);
        }
    }
    return copy;
}

bool graphic_overlaps_rect(const Sexpr& node, const Rect2& crop) {
    std::optional<Rect2> box;
    for (const char* key : {"start", "end", "mid", "center", "at"}) {
        if (const Sexpr* pt = child(node, key)) {
            const auto x = number_at(*pt, 1);
            const auto y = number_at(*pt, 2);
            if (x && y) widen_pt(box, *x, *y);
        }
    }
    if (const Sexpr* pts = child(node, "pts")) {
        for (const Sexpr* xy : children(*pts, "xy")) {
            const auto x = number_at(*xy, 1);
            const auto y = number_at(*xy, 2);
            if (x && y) widen_pt(box, *x, *y);
        }
    }
    return box.has_value() && rects_overlap(*box, crop);
}

Sexpr make_edge_line(double x0, double y0, double x1, double y1) {
    SexprList stroke{
        make_sym("stroke"),
        Sexpr{SexprList{make_sym("width"), Sexpr{edge_stroke_width_mm.value}}},
        Sexpr{SexprList{make_sym("type"), make_sym("default")}},
    };
    return Sexpr{SexprList{
        make_sym("gr_line"),
        make_xy_node("start", x0, y0),
        make_xy_node("end", x1, y1),
        Sexpr{std::move(stroke)},
        Sexpr{SexprList{make_sym("layer"), Sexpr{std::string("Edge.Cuts")}}},
    }};
}

bool is_graphic_tag(const std::string& tag) {
    return tag == "gr_line" || tag == "gr_rect" || tag == "gr_poly" ||
           tag == "gr_arc" || tag == "gr_circle" || tag == "gr_text";
}

bool is_header_tag(const std::string& tag) {
    return tag == "version" || tag == "generator" || tag == "generator_version" ||
           tag == "general" || tag == "paper" || tag == "title_block" ||
           tag == "layers" || tag == "setup" || tag == "embedded_fonts" || tag == "property";
}

void filter_pairs_and_buses(const route::RunSetup& raw, const route::Board& board,
                            const std::map<std::string, int>& net_idx, route::RunSetup& out) {
    std::set<std::string> orig_paired;
    std::set<std::string> kept_paired;
    std::set<std::pair<std::string, std::string>> kept_pair_set;
    std::set<int> used_in_pair;
    for (const auto& [a, b] : raw.pairs) {
        orig_paired.insert(a);
        orig_paired.insert(b);
        const auto ita = net_idx.find(a);
        const auto itb = net_idx.find(b);
        if (ita == net_idx.end() || itb == net_idx.end() || ita->second == itb->second) continue;
        if (used_in_pair.count(ita->second) != 0 || used_in_pair.count(itb->second) != 0) continue;
        const std::size_t ca = board.nets[static_cast<std::size_t>(ita->second)].net_class;
        const std::size_t cb = board.nets[static_cast<std::size_t>(itb->second)].net_class;
        if (ca != cb) continue;
        const route::NetClass& cls = board.rules.classes[ca];
        if (cls.pair_width <= 0 || cls.pair_gap <= 0) continue;
        used_in_pair.insert(ita->second);
        used_in_pair.insert(itb->second);
        out.pairs.emplace_back(a, b);
        kept_paired.insert(a);
        kept_paired.insert(b);
        kept_pair_set.insert({std::min(a, b), std::max(a, b)});
    }
    for (const auto& [name, skew] : raw.pair_skew) {
        const auto it = net_idx.find(name);
        if (it == net_idx.end()) continue;
        const std::size_t cls = board.nets[static_cast<std::size_t>(it->second)].net_class;
        if (board.rules.classes[cls].pair_width <= 0) continue;
        if (orig_paired.count(name) != 0 && kept_paired.count(name) == 0) continue;
        out.pair_skew[name] = skew;
    }
    for (const route::BusMatchRule& rule : raw.bus_match) {
        if (rule.tolerance <= 0) continue;
        route::BusMatchRule kept{rule.name, rule.tolerance, {}};
        std::set<std::string> seen;
        for (const std::vector<std::string>& member : rule.members) {
            if (member.size() != 1 && member.size() != 2) continue;
            bool ok = true;
            for (const std::string& net : member) {
                if (net_idx.count(net) == 0 || seen.count(net) != 0) ok = false;
            }
            if (ok && member.size() == 2) {
                if (kept_pair_set.count({std::min(member[0], member[1]), std::max(member[0], member[1])}) == 0)
                    ok = false;
            }
            if (!ok) continue;
            for (const std::string& net : member) seen.insert(net);
            kept.members.push_back(member);
        }
        if (kept.members.size() >= 2) out.bus_match.push_back(std::move(kept));
    }
}

void filter_layer_restrictions(const std::map<std::string, std::vector<std::string>>& src,
                               const std::set<std::string>& allowed_keys,
                               const std::set<std::string>& sig_layers,
                               std::map<std::string, std::vector<std::string>>& dst) {
    for (const auto& [key, layers] : src) {
        if (allowed_keys.count(key) == 0) continue;
        std::vector<std::string> kept;
        for (const std::string& l : layers) {
            if (sig_layers.count(l) != 0) kept.push_back(l);
        }
        if (!kept.empty()) dst[key] = std::move(kept);
    }
}

void filter_pin_currents(const route::RunSetup& raw, const route::Board& board,
                         const std::map<std::string, int>& pad_net,
                         const std::set<std::string>& wanted_nets,
                         bool drop_non_target_plane_currents,
                         route::RunSetup& out) {
    std::set<int> plane_nets;
    for (const route::Layer& layer : board.rules.layers) {
        if (layer.kind != route::LayerKind::plane) continue;
        for (std::size_t n = 0; n < board.nets.size(); ++n) {
            if (layer.carries(static_cast<int>(n))) plane_nets.insert(static_cast<int>(n));
        }
    }
    std::map<int, std::pair<bool, bool>> signs;
    for (const auto& [pin, amps] : raw.pin_current) {
        const auto it = pad_net.find(pin);
        if (it == pad_net.end() || it->second == route::no_net) continue;
        if (amps > 0.0) signs[it->second].first = true;
        else if (amps < 0.0) signs[it->second].second = true;
    }
    for (const auto& [pin, amps] : raw.pin_current) {
        const auto it = pad_net.find(pin);
        if (it == pad_net.end() || it->second == route::no_net) continue;
        const int net = it->second;
        const std::string& net_name = board.nets[static_cast<std::size_t>(net)].name;
        if (drop_non_target_plane_currents && plane_nets.count(net) != 0 && wanted_nets.count(net_name) == 0)
            continue;
        const auto sit = signs.find(net);
        if (sit == signs.end() || !sit->second.first || !sit->second.second) continue;
        out.pin_current[pin] = amps;
    }
}

route::RunSetup filter_setup_for_board(const route::RunSetup& raw, const route::Board& board,
                                       const std::set<std::string>& wanted_nets,
                                       bool drop_non_target_plane_currents) {
    route::RunSetup out;
    out.search = raw.search;
    out.passes = raw.passes;
    out.orders = raw.orders;
    out.order = raw.order;
    out.pairs_only = raw.pairs_only;
    out.pad_vias = raw.pad_vias;
    std::map<std::string, int> net_idx;
    std::set<std::string> net_names;
    for (std::size_t i = 0; i < board.nets.size(); ++i) {
        net_idx[board.nets[i].name] = static_cast<int>(i);
        net_names.insert(board.nets[i].name);
    }
    std::map<std::string, int> pad_net;
    for (const route::Item& item : board.fixed) {
        if (item.kind == route::ItemKind::pad) pad_net.emplace(item.owner, item.net);
    }
    std::set<std::string> sig_layers, class_names;
    for (const route::Layer& layer : board.rules.layers) {
        if (layer.kind == route::LayerKind::signal) sig_layers.insert(layer.name);
    }
    for (const route::NetClass& cls : board.rules.classes) class_names.insert(cls.name);
    for (const std::string& ref : raw.references) {
        if (net_idx.count(ref) != 0) out.references.push_back(ref);
    }
    filter_pin_currents(raw, board, pad_net, wanted_nets, drop_non_target_plane_currents, out);
    for (const auto& [from, onto] : raw.taps) {
        const auto it_from = pad_net.find(from), it_onto = pad_net.find(onto);
        if (it_from != pad_net.end() && it_onto != pad_net.end() &&
            it_from->second != route::no_net && it_from->second == it_onto->second)
            out.taps[from] = onto;
    }
    for (const std::string& net : raw.bound) {
        if (net_idx.count(net) != 0) out.bound.push_back(net);
    }
    filter_layer_restrictions(raw.class_layers, class_names, sig_layers, out.class_layers);
    filter_layer_restrictions(raw.net_layers, net_names, sig_layers, out.net_layers);
    for (const auto& [net, width] : raw.net_min_track) {
        if (net_idx.count(net) != 0 && width > 0) out.net_min_track[net] = width;
    }
    for (const std::string& net : raw.bulk_rails) {
        if (net_idx.count(net) != 0) out.bulk_rails.insert(net);
    }
    filter_pairs_and_buses(raw, board, net_idx, out);
    return out;
}

struct CroppedCollections {
    SexprList headers;
    SexprList zones;
    SexprList graphics;
    SexprList footprints;
    SexprList segments;
    SexprList vias;
    std::set<int> kept_net_nums;
};

CroppedCollections partition_pcb_nodes(const SexprList& root_items, const Rect2& crop) {
    CroppedCollections col;
    col.kept_net_nums.insert(0);
    for (std::size_t idx = 1; idx < root_items.size(); ++idx) {
        const Sexpr& node = root_items[idx];
        const std::string tag = head(node);
        if (is_header_tag(tag)) {
            col.headers.push_back(node);
        } else if (tag == "footprint") {
            if (auto kept = crop_footprint_node(node, crop, col.kept_net_nums))
                col.footprints.push_back(std::move(*kept));
        } else if (tag == "segment") {
            if (auto kept = crop_segment_node(node, crop)) {
                if (const auto num = node_net_number(*kept)) col.kept_net_nums.insert(*num);
                col.segments.push_back(std::move(*kept));
            }
        } else if (tag == "via") {
            if (via_overlaps_rect(node, crop)) {
                if (const auto num = node_net_number(node)) col.kept_net_nums.insert(*num);
                Sexpr copy = node;
                demote_sensed_uuid(copy);
                col.vias.push_back(std::move(copy));
            }
        } else if (tag == "zone") {
            if (auto kept = crop_zone_node(node, crop)) {
                if (const auto num = node_net_number(*kept)) col.kept_net_nums.insert(*num);
                col.zones.push_back(std::move(*kept));
            }
        } else if (is_graphic_tag(tag)) {
            const Sexpr* layer = child(node, "layer");
            if (layer && text_at(*layer, 1) == "Edge.Cuts") continue;
            if (graphic_overlaps_rect(node, crop)) col.graphics.push_back(node);
        }
    }
    return col;
}

Sexpr assemble_cropped_pcb(const Sexpr& orig_pcb, const Rect2& crop, CroppedCollections& col) {
    SexprList out;
    out.push_back(make_sym("kicad_pcb"));
    for (Sexpr& h : col.headers) out.push_back(std::move(h));
    for (const Sexpr* net : children(orig_pcb, "net")) {
        const auto num = number_at(*net, 1);
        if (!num) continue;
        const int id = static_cast<int>(std::llround(*num));
        if (col.kept_net_nums.count(id) != 0) out.push_back(*net);
    }
    out.push_back(make_edge_line(crop.x0, crop.y0, crop.x1, crop.y0));
    out.push_back(make_edge_line(crop.x1, crop.y0, crop.x1, crop.y1));
    out.push_back(make_edge_line(crop.x1, crop.y1, crop.x0, crop.y1));
    out.push_back(make_edge_line(crop.x0, crop.y1, crop.x0, crop.y0));
    for (Sexpr& z : col.zones) out.push_back(std::move(z));
    for (Sexpr& g : col.graphics) out.push_back(std::move(g));
    for (Sexpr& fp : col.footprints) out.push_back(std::move(fp));
    for (Sexpr& seg : col.segments) out.push_back(std::move(seg));
    for (Sexpr& v : col.vias) out.push_back(std::move(v));
    return Sexpr{std::move(out)};
}

Rect2 compute_crop_rect(const Sexpr& pcb, const std::map<int, std::string>& num_to_name,
                        const CropRequest& req) {
    const Rect2 orig_outline = read_edge_outline(pcb);
    const std::set<std::string> wanted_nets(req.target_nets.begin(), req.target_nets.end());
    const std::set<std::string> wanted_pins(req.target_pins.begin(), req.target_pins.end());
    std::optional<Rect2> target_box;
    absorb_target_footprints(pcb, num_to_name, wanted_nets, wanted_pins, target_box);
    absorb_target_copper(pcb, num_to_name, wanted_nets, target_box);
    if (!target_box)
        throw std::runtime_error("conflict-crop: no pads, segments, or vias matched the requested target nets or pins");
    const Rect2 crop{
        std::max(orig_outline.x0, target_box->x0 - req.margin_mm),
        std::max(orig_outline.y0, target_box->y0 - req.margin_mm),
        std::min(orig_outline.x1, target_box->x1 + req.margin_mm),
        std::min(orig_outline.y1, target_box->y1 + req.margin_mm),
    };
    if (crop.x1 <= crop.x0 || crop.y1 <= crop.y0)
        throw std::runtime_error("conflict-crop: cropped outline is empty");
    return crop;
}

std::set<std::string> collect_wanted_nets(const Sexpr& pcb, const std::map<int, std::string>& num_to_name,
                                          const CropRequest& req) {
    std::set<std::string> wanted(req.target_nets.begin(), req.target_nets.end());
    if (req.target_pins.empty()) return wanted;
    const std::set<std::string> wanted_pins(req.target_pins.begin(), req.target_pins.end());
    for (const Sexpr* fp : children(pcb, "footprint")) {
        const std::string ref = footprint_reference(*fp);
        for (const Sexpr* pad : children(*fp, "pad")) {
            if (wanted_pins.count(ref + "." + text_at(*pad, 1)) == 0) continue;
            const std::string net_name = node_net_name(*pad, num_to_name);
            if (!net_name.empty()) wanted.insert(net_name);
        }
    }
    return wanted;
}

}

CropResult crop_pcb_conflict(const CropRequest& req) {
    if (req.target_nets.empty() && req.target_pins.empty())
        throw std::runtime_error("conflict-crop: at least one target net or target pin is required");
    if (!std::isfinite(req.margin_mm) || req.margin_mm < 0.0)
        throw std::runtime_error("conflict-crop: margin_mm must be a finite non-negative number");
    const Sexpr pcb = sexpr_loads(req.pcb_text);
    const SexprList* root_items = list_of(pcb);
    if (!root_items || head(pcb) != "kicad_pcb")
        throw std::runtime_error("conflict-crop: input PCB must be a kicad_pcb S-expression");
    std::map<int, std::string> num_to_name;
    std::map<std::string, int> name_to_num;
    read_net_maps(pcb, num_to_name, name_to_num);
    const Rect2 crop = compute_crop_rect(pcb, num_to_name, req);
    std::optional<route::RunSetup> raw_setup;
    if (!req.setup_json.empty())
        raw_setup = route::read_setup(parse_json_text(req.setup_json, "crop_setup"));
    const std::set<std::string> wanted_nets = collect_wanted_nets(pcb, num_to_name, req);
    CroppedCollections col = partition_pcb_nodes(*root_items, crop);
    const auto keep_named_net = [&](const std::string& net_name) {
        if (const auto it = name_to_num.find(net_name); it != name_to_num.end())
            col.kept_net_nums.insert(it->second);
    };
    keep_named_net("GND");
    for (const std::string& net_name : wanted_nets) keep_named_net(net_name);
    if (raw_setup) {
        for (const std::string& ref_net : raw_setup->references) keep_named_net(ref_net);
    }
    const std::size_t footprints_kept = col.footprints.size();
    CropResult result;
    result.pcb_text = sexpr_dumps(assemble_cropped_pcb(pcb, crop, col)) + "\n";
    result.width_mm = crop.x1 - crop.x0;
    result.height_mm = crop.y1 - crop.y0;
    result.footprints_kept = footprints_kept;
    route::Board validated = route::board_from_pcb(sexpr_loads(result.pcb_text), req.project);
    result.nets_kept = validated.nets.size();
    if (raw_setup) {
        auto validate_with = [&](bool drop_bg_planes) {
            route::Board check_board = route::board_from_pcb(sexpr_loads(result.pcb_text), req.project);
            const std::string setup_str =
                route::setup_text(filter_setup_for_board(*raw_setup, check_board, wanted_nets, drop_bg_planes));
            const route::RunSetup reloaded = route::read_setup(parse_json_text(setup_str, "cropped_setup"));
            route::keep_to_layers(check_board, reloaded);
            route::state_currents(check_board, reloaded.pin_current);
            route::state_references(check_board, reloaded.references);
            check_board.validate();
            route::World check_world(check_board);
            (void)check_world.size();
            return setup_str;
        };
        try {
            result.setup_json = validate_with(false);
        } catch (const std::exception&) {
            result.setup_json = validate_with(true);
        }
    }
    return result;
}

}
