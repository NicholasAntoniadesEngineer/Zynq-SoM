#include "pcb_scan_internal.hpp"

namespace schgen::pcb_scan_detail {

const SexprList* find_tagged_child(const SexprList& node, const char* tag) {
    for (const Sexpr& child : node) {
        if (!std::holds_alternative<SexprList>(child.v)) {
            continue;
        }
        const SexprList& lst = std::get<SexprList>(child.v);
        if (!lst.empty() && is_sym(lst[0], tag)) {
            return &lst;
        }
    }
    return nullptr;
}

SexprList* find_tagged_child_mut(SexprList& node, const char* tag) {
    for (Sexpr& child : node) {
        if (!std::holds_alternative<SexprList>(child.v)) {
            continue;
        }
        SexprList& lst = std::get<SexprList>(child.v);
        if (!lst.empty() && is_sym(lst[0], tag)) {
            return &lst;
        }
    }
    return nullptr;
}

std::string py_str(const Sexpr& node) {
    if (std::holds_alternative<std::string>(node.v)) {
        return std::get<std::string>(node.v);
    }
    if (std::holds_alternative<Sexpr::Sym>(node.v)) {
        return std::get<Sexpr::Sym>(node.v).name;
    }
    if (std::holds_alternative<double>(node.v)) {
        const double value = std::get<double>(node.v);
        const auto as_int = static_cast<std::int64_t>(value);
        if (static_cast<double>(as_int) == value) {
            return std::to_string(as_int);
        }
        return sexpr_fmt_num(value);
    }
    if (std::holds_alternative<bool>(node.v)) {
        return std::get<bool>(node.v) ? "True" : "False";
    }
    throw std::runtime_error("pcb_scan: cannot stringify");
}

bool is_gfx_geom(const Sexpr& head) {
    const std::string tag = py_str(head);
    return tag == "fp_line" || tag == "fp_rect" || tag == "fp_circle"
        || tag == "fp_arc" || tag == "fp_poly";
}

double font_size_of(const SexprList& node, double default_size) {
    const SexprList* effects = find_tagged_child(node, "effects");
    if (effects == nullptr) {
        return default_size;
    }
    const SexprList* font = find_tagged_child(*effects, "font");
    if (font == nullptr) {
        return default_size;
    }
    const SexprList* size = find_tagged_child(*font, "size");
    if (size == nullptr || size->size() < 2 || !is_number((*size)[1])) {
        return default_size;
    }
    return std::get<double>((*size)[1].v);
}

bool parse_footprint_pose(const SexprList& fp, FootprintPose& out) {
    const SexprList* fat = find_tagged_child(fp, "at");
    if (fat == nullptr || fat->size() < 3 || !is_number((*fat)[1])
        || !is_number((*fat)[2])) {
        return false;
    }
    out.x = std::get<double>((*fat)[1].v);
    out.y = std::get<double>((*fat)[2].v);
    out.rot = (fat->size() > 3 && is_number((*fat)[3]))
        ? std::get<double>((*fat)[3].v)
        : 0.0;
    const double angle = out.rot * (M_PI / 180.0);
    out.cos_a = std::cos(angle);
    out.sin_a = std::sin(angle);
    return true;
}

std::string child_layer_name(const SexprList& node) {
    const SexprList* lyr = find_tagged_child(node, "layer");
    if (lyr == nullptr || lyr->size() < 2) {
        return {};
    }
    return py_str((*lyr)[1]);
}

bool is_hidden_prop(const SexprList& prop) {
    const SexprList* hide = find_tagged_child(prop, "hide");
    return hide != nullptr
        && (hide->size() < 2 || py_str((*hide)[1]) == "yes");
}

bool parse_py_plain(const std::string& text, std::size_t start, double* value,
                    std::size_t* after) {
    const std::size_t n = text.size();
    std::size_t i = start;
    if (i < n && text[i] == '-') {
        ++i;
    }
    if (i >= n || !std::isdigit(static_cast<unsigned char>(text[i]))) {
        return false;
    }
    ++i;
    while (i < n && std::isdigit(static_cast<unsigned char>(text[i]))) {
        ++i;
    }
    if (i < n && text[i] == '.' && i + 1 < n
        && std::isdigit(static_cast<unsigned char>(text[i + 1]))) {
        i += 2;
        while (i < n && std::isdigit(static_cast<unsigned char>(text[i]))) {
            ++i;
        }
    }
    *value = std::stod(text.substr(start, i - start));
    *after = i;
    return true;
}

std::string trim_copy(const std::string& raw) {
    std::size_t a = 0;
    std::size_t b = raw.size();
    while (a < b && std::isspace(static_cast<unsigned char>(raw[a]))) {
        ++a;
    }
    while (b > a && std::isspace(static_cast<unsigned char>(raw[b - 1]))) {
        --b;
    }
    return raw.substr(a, b - a);
}

}

namespace schgen {

double farm_row_right_bound(double extent_x0, double extent_x1_flow,
                            double a3_center_x, double titleblock_left,
                            double titleblock_margin, double cap_pitch) {
    const double flow_centre = (extent_x0 + extent_x1_flow) / 2.0;
    const double dx = a3_center_x - flow_centre;
    const double local_limit = (titleblock_left - titleblock_margin) - dx;
    return local_limit - cap_pitch / 2.0;
}

std::vector<std::string> conn_port_columns(const std::vector<double>& ys,
                                           double row_pitch, double eps) {
    std::vector<std::string> cols;
    cols.reserve(ys.size());
    bool have_prev = false;
    double prev_y = 0.0;
    std::string prev_col;
    for (double y : ys) {
        const std::string col =
            (have_prev && std::fabs(y - prev_y - row_pitch) < eps
             && prev_col == "inner")
                ? "outer"
                : "inner";
        cols.push_back(col);
        prev_y = y;
        prev_col = col;
        have_prev = true;
    }
    return cols;
}

std::vector<std::vector<int>> conn_cluster_groups(
    const std::vector<double>& ys, double row_pitch, double eps) {
    std::vector<std::vector<int>> groups;
    for (int i = 0; i < static_cast<int>(ys.size()); ++i) {
        if (!groups.empty()
            && std::fabs(ys[static_cast<std::size_t>(i)]
                         - ys[static_cast<std::size_t>(groups.back().back())]
                         - row_pitch)
                < eps) {
            groups.back().push_back(i);
        } else {
            groups.push_back({i});
        }
    }
    return groups;
}

Box4 inst_placed_box(const Box4& local_bbox, double inst_x, double inst_y,
                     double rotation, int decimals) {
    const Box4 rotated = turn_box(local_bbox, rotation);
    return Box4{py_round(inst_x + rotated.x0, decimals),
                py_round(inst_y + rotated.y0, decimals),
                py_round(inst_x + rotated.x1, decimals),
                py_round(inst_y + rotated.y1, decimals)};
}

std::string footprint_alias(
    const std::string& footprint,
    const std::vector<std::pair<std::string, std::string>>& aliases) {
    for (const auto& kv : aliases) {
        if (kv.first == footprint) {
            return kv.second;
        }
    }
    return footprint;
}

bool mirror_assert_ok(bool mirror, const std::string& side,
                      bool mirrored_path) {
    if (!mirror) {
        return true;
    }
    return side == "bottom" && mirrored_path;
}

bool needs_flag(const std::vector<std::string>& pin_etypes,
                const std::vector<std::string>& driver_etypes) {
    bool has_power_in = false;
    for (const auto& et : pin_etypes) {
        if (et == "power_in") {
            has_power_in = true;
            break;
        }
    }
    if (!has_power_in) {
        return false;
    }
    for (const auto& et : pin_etypes) {
        for (const auto& driver : driver_etypes) {
            if (et == driver) {
                return false;
            }
        }
    }
    return true;
}

std::tuple<double, double, double, double> farm_cluster_origin(
    double extent_x0, double extent_y1, double unit, int n_box_bucks,
    QuantizationCounts* counts) {
    const double col_x = schematic_grid::gsnap(extent_x0 + 4.0 * unit, unit, counts);
    const double row_step = schematic_grid::gceil(8.0 * unit, unit, counts);
    const double rise = (n_box_bucks >= 2 ? 12.0 : 8.0) * unit;
    const double cy = schematic_grid::gceil(extent_y1 + rise, unit, counts);
    return {col_x, col_x, row_step, cy};
}

double next_rail_col(double col_x, double cap_pitch, double prev_rail_w,
                     double rail_w, double unit, double extra,
                     QuantizationCounts* counts) {
    const double need = std::max(cap_pitch, prev_rail_w / 2.0 + rail_w / 2.0
                                              + extra);
    return schematic_grid::gceil(col_x - cap_pitch + need, unit, counts);
}

Sexpr set_font_size(Sexpr prop, double size) {
    if (!std::holds_alternative<SexprList>(prop.v)) {
        throw std::runtime_error("set_font_size: property list required");
    }
    SexprList& node = std::get<SexprList>(prop.v);
    SexprList* effects = pcb_scan_detail::find_tagged_child_mut(node, "effects");
    if (effects == nullptr) {
        return prop;
    }
    SexprList* font = pcb_scan_detail::find_tagged_child_mut(*effects, "font");
    if (font == nullptr) {
        return prop;
    }
    const double sz = py_round(size, 3);
    SexprList* szn = pcb_scan_detail::find_tagged_child_mut(*font, "size");
    if (szn != nullptr && szn->size() >= 3) {
        (*szn)[1] = Sexpr{sz};
        (*szn)[2] = Sexpr{sz};
    }
    SexprList* thk = pcb_scan_detail::find_tagged_child_mut(*font, "thickness");
    if (thk != nullptr && thk->size() >= 2) {
        (*thk)[1] = Sexpr{py_round(std::max(0.1, size * 0.15), 3)};
    }
    return prop;
}

std::vector<double> scan_floats(const std::string& text) {
    std::vector<double> out;
    const std::size_t n = text.size();
    std::size_t i = 0;
    while (i < n) {
        double value = 0.0;
        std::size_t after = i;
        if (pcb_scan_detail::parse_py_plain(text, i, &value, &after)) {
            out.push_back(value);
            i = after;
        } else {
            ++i;
        }
    }
    return out;
}

double font_size(const Sexpr& node, double default_size) {
    if (!std::holds_alternative<SexprList>(node.v)) {
        return default_size;
    }
    return pcb_scan_detail::font_size_of(std::get<SexprList>(node.v), default_size);
}

std::vector<std::tuple<std::string, double, double>> inst_pad_xy(
    const std::vector<std::tuple<std::string, double, double>>& pads,
    double inst_x, double inst_y, double rotation, int decimals) {
    std::vector<std::tuple<std::string, double, double>> out;
    out.reserve(pads.size());
    for (const auto& pad : pads) {
        const auto turned =
            turn_point(std::get<1>(pad), std::get<2>(pad), rotation);
        out.emplace_back(std::get<0>(pad),
                         py_round(inst_x + turned.first, decimals),
                         py_round(inst_y + turned.second, decimals));
    }
    return out;
}

}
