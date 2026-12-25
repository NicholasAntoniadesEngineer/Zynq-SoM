#include "pcb_scan_internal.hpp"

namespace schgen::pcb_scan_detail {

std::optional<Box4> try_gr_text_box(const SexprList& lst, double default_size) {
    if (lst.size() < 2 || py_str(lst[0]) != "gr_text"
        || !std::holds_alternative<std::string>(lst[1].v)) {
        return std::nullopt;
    }
    const SexprList* at = find_tagged_child(lst, "at");
    if (at == nullptr || at->size() < 3 || !is_number((*at)[1])
        || !is_number((*at)[2])) {
        return std::nullopt;
    }
    return text_box(std::get<std::string>(lst[1].v),
                    std::get<double>((*at)[1].v),
                    std::get<double>((*at)[2].v),
                    font_size_of(lst, default_size), 0.15);
}

}

namespace schgen {
namespace {

using namespace pcb_scan_detail;

void collect_fp_refdes_props(const SexprList& fp, int fi, double default_size,
                             std::vector<RefdesProp>& top,
                             std::vector<RefdesProp>& bot) {
    FootprintPose pose;
    if (!parse_footprint_pose(fp, pose)) {
        return;
    }
    const bool bottom = child_layer_name(fp) == "B.Cu";
    const std::string want = bottom ? "B.SilkS" : "F.SilkS";
    for (int pi = 0; pi < static_cast<int>(fp.size()); ++pi) {
        const Sexpr& child = fp[static_cast<std::size_t>(pi)];
        if (!std::holds_alternative<SexprList>(child.v)) {
            continue;
        }
        const SexprList& prop = std::get<SexprList>(child.v);
        if (prop.size() <= 2) {
            continue;
        }
        try {
            if (py_str(prop[0]) != "property" || py_str(prop[1]) != "Reference") {
                continue;
            }
        } catch (const std::runtime_error&) {
            continue;
        }
        if (child_layer_name(prop) != want || is_hidden_prop(prop)) {
            continue;
        }
        const SexprList* lat = find_tagged_child(prop, "at");
        if (lat == nullptr || lat->size() < 3 || !is_number((*lat)[1])
            || !is_number((*lat)[2])) {
            continue;
        }
        RefdesProp hit;
        hit.footprint_index = fi;
        hit.property_index = pi;
        hit.ref = py_str(prop[2]);
        hit.fp_x = pose.x;
        hit.fp_y = pose.y;
        hit.cos_a = pose.cos_a;
        hit.sin_a = pose.sin_a;
        hit.local_x = std::get<double>((*lat)[1].v);
        hit.local_y = std::get<double>((*lat)[2].v);
        hit.size = font_size_of(prop, default_size);
        hit.bottom = bottom;
        const double bx = pose.x + hit.local_x * pose.cos_a + hit.local_y * pose.sin_a;
        const double by = pose.y - hit.local_x * pose.sin_a + hit.local_y * pose.cos_a;
        hit.text_box = text_box(hit.ref, bx, by, hit.size, 0.15);
        (bottom ? bot : top).push_back(std::move(hit));
    }
}

bool hide_fp_ref_prop(SexprList& fp) {
    for (Sexpr& child : fp) {
        if (!std::holds_alternative<SexprList>(child.v)) {
            continue;
        }
        SexprList& prop = std::get<SexprList>(child.v);
        if (prop.size() <= 2) {
            continue;
        }
        try {
            if (py_str(prop[0]) != "property" || py_str(prop[1]) != "Reference") {
                continue;
            }
        } catch (const std::runtime_error&) {
            continue;
        }
        SexprList* hide = find_tagged_child_mut(prop, "hide");
        if (hide != nullptr && hide->size() >= 2) {
            (*hide)[1] = Sexpr{Sexpr::Sym{"yes"}};
        } else {
            SexprList hide_node{Sexpr{Sexpr::Sym{"hide"}},
                                Sexpr{Sexpr::Sym{"yes"}}};
            const auto at = std::min(static_cast<std::size_t>(3), prop.size());
            prop.insert(prop.begin() + static_cast<std::ptrdiff_t>(at),
                        Sexpr{std::move(hide_node)});
        }
        return true;
    }
    return false;
}

void extract_fp_text_box(const SexprList& c, const FootprintPose& pose,
                         double default_size, std::vector<Box4>& boxes) {
    std::string tag;
    try {
        tag = py_str(c[0]);
    } catch (const std::runtime_error&) {
        return;
    }
    std::string txt;
    bool have_txt = false;
    if (tag == "fp_text" && c.size() > 2) {
        std::string kind;
        if (std::holds_alternative<Sexpr::Sym>(c[1].v)) {
            kind = std::get<Sexpr::Sym>(c[1].v).name;
        }
        if (kind != "reference" && kind != "value") {
            return;
        }
        if (std::holds_alternative<std::string>(c[2].v)) {
            txt = std::get<std::string>(c[2].v);
            have_txt = true;
        }
    } else if (tag == "property" && c.size() > 2) {
        std::string name;
        if (std::holds_alternative<std::string>(c[1].v)) {
            name = std::get<std::string>(c[1].v);
        }
        if (name != "Reference" && name != "Value") {
            return;
        }
        if (child_layer_name(c) != "F.SilkS") {
            return;
        }
        if (std::holds_alternative<std::string>(c[2].v)) {
            txt = std::get<std::string>(c[2].v);
            have_txt = true;
        }
    } else {
        return;
    }
    if (!have_txt || is_hidden_prop(c)) {
        return;
    }
    const SexprList* lat = find_tagged_child(c, "at");
    if (lat == nullptr || lat->size() < 3 || !is_number((*lat)[1])
        || !is_number((*lat)[2])) {
        return;
    }
    const double lx = std::get<double>((*lat)[1].v);
    const double ly = std::get<double>((*lat)[2].v);
    boxes.push_back(text_box(txt, pose.x + lx * pose.cos_a + ly * pose.sin_a,
                             pose.y - lx * pose.sin_a + ly * pose.cos_a,
                             font_size_of(c, default_size), 0.15));
}

void collect_fp_emitted_boxes(const SexprList& lst, bool include_silk_gfx,
                              double default_size, std::vector<Box4>& boxes) {
    FootprintPose pose;
    if (!parse_footprint_pose(lst, pose)) {
        return;
    }
    if (include_silk_gfx) {
        append_fp_silk_gfx_boxes(lst, pose, boxes, nullptr);
    }
    for (const Sexpr& child : lst) {
        if (!std::holds_alternative<SexprList>(child.v)) {
            continue;
        }
        const SexprList& c = std::get<SexprList>(child.v);
        if (!c.empty()) {
            extract_fp_text_box(c, pose, default_size, boxes);
        }
    }
}

}

std::vector<Box4> collect_gr_text_boxes(const Sexpr& doc, double default_size) {
    std::vector<Box4> out;
    if (!std::holds_alternative<SexprList>(doc.v)) {
        return out;
    }
    for (const Sexpr& node : std::get<SexprList>(doc.v)) {
        if (!std::holds_alternative<SexprList>(node.v)) {
            continue;
        }
        if (const auto box = try_gr_text_box(std::get<SexprList>(node.v),
                                             default_size)) {
            out.push_back(*box);
        }
    }
    return out;
}

std::vector<RefdesProp> collect_refdes_props(const Sexpr& doc,
                                             double default_size) {
    std::vector<RefdesProp> top;
    std::vector<RefdesProp> bot;
    if (!std::holds_alternative<SexprList>(doc.v)) {
        return {};
    }
    const SexprList& nodes = std::get<SexprList>(doc.v);
    for (int fi = 0; fi < static_cast<int>(nodes.size()); ++fi) {
        const Sexpr& node = nodes[static_cast<std::size_t>(fi)];
        if (!std::holds_alternative<SexprList>(node.v)) {
            continue;
        }
        const SexprList& fp = std::get<SexprList>(node.v);
        if (fp.empty()) {
            continue;
        }
        try {
            if (py_str(fp[0]) != "footprint") {
                continue;
            }
        } catch (const std::runtime_error&) {
            continue;
        }
        collect_fp_refdes_props(fp, fi, default_size, top, bot);
    }
    const auto by_ref = [](const RefdesProp& a, const RefdesProp& b) {
        return a.ref < b.ref;
    };
    std::sort(top.begin(), top.end(), by_ref);
    std::sort(bot.begin(), bot.end(), by_ref);
    top.insert(top.end(), bot.begin(), bot.end());
    return top;
}

std::vector<RefdesRow> collect_refdes_rows(
    const Sexpr& doc,
    const std::unordered_map<std::string, Box4>& court_by_ref,
    double default_size) {
    auto hits = collect_refdes_props(doc, default_size);
    std::vector<RefdesRow> rows;
    rows.reserve(hits.size());
    for (const auto& hit : hits) {
        const double bx =
            hit.fp_x + hit.local_x * hit.cos_a + hit.local_y * hit.sin_a;
        const double by =
            hit.fp_y - hit.local_x * hit.sin_a + hit.local_y * hit.cos_a;
        RefdesRow row;
        row.footprint_index = hit.footprint_index;
        row.property_index = hit.property_index;
        row.ref = hit.ref;
        row.fp_x = hit.fp_x;
        row.fp_y = hit.fp_y;
        row.cos_a = hit.cos_a;
        row.sin_a = hit.sin_a;
        const auto found = court_by_ref.find(hit.ref);
        row.court = (found != court_by_ref.end())
            ? found->second
            : Box4{bx - 1.0, by - 1.0, bx + 1.0, by + 1.0};
        row.size = hit.size;
        row.text_box = hit.text_box;
        row.bottom = hit.bottom;
        rows.push_back(std::move(row));
    }
    return rows;
}

std::pair<Sexpr, int> hide_undersom_bottom_refs(
    Sexpr doc, double x0, double y0, double x1, double y1) {
    if (!std::holds_alternative<SexprList>(doc.v)) {
        throw std::runtime_error("hide_undersom_bottom_refs: list required");
    }
    SexprList& nodes = std::get<SexprList>(doc.v);
    int hidden = 0;
    for (Sexpr& node : nodes) {
        if (!std::holds_alternative<SexprList>(node.v)) {
            continue;
        }
        SexprList& fp = std::get<SexprList>(node.v);
        if (fp.empty()) {
            continue;
        }
        try {
            if (py_str(fp[0]) != "footprint") {
                continue;
            }
        } catch (const std::runtime_error&) {
            continue;
        }
        if (child_layer_name(fp) != "B.Cu") {
            continue;
        }
        FootprintPose pose;
        if (!parse_footprint_pose(fp, pose)) {
            continue;
        }
        if (!(x0 <= pose.x && pose.x <= x1 && y0 <= pose.y && pose.y <= y1)) {
            continue;
        }
        if (hide_fp_ref_prop(fp)) {
            hidden += 1;
        }
    }
    return {std::move(doc), hidden};
}

std::vector<Box4> collect_emitted_text_boxes(const Sexpr& doc,
                                             bool include_silk_gfx,
                                             double default_size) {
    std::vector<Box4> boxes;
    if (!std::holds_alternative<SexprList>(doc.v)) {
        return boxes;
    }
    for (const Sexpr& node : std::get<SexprList>(doc.v)) {
        if (!std::holds_alternative<SexprList>(node.v)) {
            continue;
        }
        const SexprList& lst = std::get<SexprList>(node.v);
        if (lst.empty()) {
            continue;
        }
        std::string head;
        try {
            head = py_str(lst[0]);
        } catch (const std::runtime_error&) {
            continue;
        }
        if (head == "gr_text") {
            if (const auto box = try_gr_text_box(lst, default_size)) {
                boxes.push_back(*box);
            }
            continue;
        }
        if (head == "footprint") {
            collect_fp_emitted_boxes(lst, include_silk_gfx, default_size, boxes);
        }
    }
    return boxes;
}

}
