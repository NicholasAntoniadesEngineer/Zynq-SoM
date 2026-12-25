#include "pcb_scan_internal.hpp"

namespace schgen {
namespace {

using namespace pcb_scan_detail;

struct PadNodeRecord {
    std::string name;
    std::string ptype;
    double x = 0.0;
    double y = 0.0;
    double rot = 0.0;
    double w = 0.0;
    double h = 0.0;
    double drill = 0.0;
};

bool parse_pad_node(const Sexpr& child, bool require_size, PadNodeRecord& out) {
    if (!is_tagged_list(child, "pad")) {
        return false;
    }
    const SexprList& lst = std::get<SexprList>(child.v);
    out = PadNodeRecord{};
    if (lst.size() > 1) {
        try {
            out.name = py_str(lst[1]);
        } catch (const std::runtime_error&) {
            out.name.clear();
        }
    }
    if (lst.size() > 2) {
        try {
            out.ptype = py_str(lst[2]);
        } catch (const std::runtime_error&) {
            out.ptype.clear();
        }
    }
    const SexprList* at = find_tagged_child(lst, "at");
    if (at == nullptr || at->size() < 3 || !is_number((*at)[1])
        || !is_number((*at)[2])) {
        return false;
    }
    out.x = std::get<double>((*at)[1].v);
    out.y = std::get<double>((*at)[2].v);
    if (at->size() > 3 && is_number((*at)[3])) {
        out.rot = std::get<double>((*at)[3].v);
    }
    const SexprList* size = find_tagged_child(lst, "size");
    const bool has_size = size != nullptr && size->size() >= 3
        && is_number((*size)[1]) && is_number((*size)[2]);
    if (require_size && !has_size) {
        return false;
    }
    if (has_size) {
        out.w = std::get<double>((*size)[1].v);
        out.h = std::get<double>((*size)[2].v);
    }
    const SexprList* dr = find_tagged_child(lst, "drill");
    if (dr != nullptr && dr->size() > 1 && is_number((*dr)[1])) {
        out.drill = std::get<double>((*dr)[1].v);
    }
    return true;
}

bool next_pad_name_token(const std::string& text, std::size_t& pos,
                         std::string& name, std::size_t& after_quote) {
    while (pos < text.size()) {
        const auto pad = text.find("(pad", pos);
        if (pad == std::string::npos) {
            return false;
        }
        std::size_t j = pad + 4;
        if (j >= text.size()
            || !std::isspace(static_cast<unsigned char>(text[j]))) {
            pos = pad + 4;
            continue;
        }
        while (j < text.size()
               && std::isspace(static_cast<unsigned char>(text[j]))) {
            ++j;
        }
        if (j >= text.size() || text[j] != '"') {
            pos = j;
            continue;
        }
        const auto end = text.find('"', j + 1);
        if (end == std::string::npos) {
            return false;
        }
        name = text.substr(j + 1, end - j - 1);
        after_quote = end + 1;
        return true;
    }
    return false;
}

bool matches_word_at(const std::string& text, std::size_t pos,
                     const char* word, std::size_t len) {
    return pos + len <= text.size() && text.compare(pos, len, word) == 0
        && (pos + len == text.size()
            || !word_char(static_cast<unsigned char>(text[pos + len])));
}

std::vector<const Sexpr*> collect_fp_pad_ptrs(const Sexpr& footprint) {
    std::vector<const Sexpr*> pads;
    if (!std::holds_alternative<SexprList>(footprint.v)) {
        return pads;
    }
    for (const Sexpr& node : std::get<SexprList>(footprint.v)) {
        if (is_tagged_list(node, "pad")) {
            pads.push_back(&node);
        }
    }
    return pads;
}

std::vector<std::tuple<double, double, double, double, int, std::string>>
collect_netted_pads(
    const std::vector<const Sexpr*>& pads,
    const std::unordered_map<std::string, std::pair<int, std::string>>& pad_nets) {
    std::vector<std::tuple<double, double, double, double, int, std::string>>
        netted;
    for (const Sexpr* node : pads) {
        const SexprList& lst = std::get<SexprList>(node->v);
        const std::string name = lst.size() > 1 ? py_str(lst[1]) : "";
        const auto found = pad_nets.find(name);
        if (found == pad_nets.end() || found->second.first <= 0) {
            continue;
        }
        const auto geom = pad_geom(*node);
        if (!geom.has_value()) {
            continue;
        }
        netted.emplace_back(geom->at_x, geom->at_y, geom->half_w, geom->half_h,
                            found->second.first, found->second.second);
    }
    return netted;
}

}

std::vector<std::tuple<int, int, std::string>> thermal_via_scan(
    const Sexpr& footprint,
    const std::unordered_map<std::string, std::pair<int, std::string>>&
        pad_nets) {
    const auto pads = collect_fp_pad_ptrs(footprint);
    const auto netted = collect_netted_pads(pads, pad_nets);
    std::vector<std::tuple<int, int, std::string>> out_map;
    if (netted.empty()) {
        return out_map;
    }
    for (int seq = 0; seq < static_cast<int>(pads.size()); ++seq) {
        const SexprList& lst =
            std::get<SexprList>(pads[static_cast<std::size_t>(seq)]->v);
        const std::string name = lst.size() > 1 ? py_str(lst[1]) : "";
        const auto found = pad_nets.find(name);
        const int net_num = found == pad_nets.end() ? 0 : found->second.first;
        if (net_num > 0 || (name != "" && name != " ")) {
            continue;
        }
        const auto geom = pad_geom(*pads[static_cast<std::size_t>(seq)]);
        if (!geom.has_value()) {
            continue;
        }
        const auto hit = thermal_via_inherit(geom->at_x, geom->at_y, netted);
        if (hit.has_value()) {
            out_map.emplace_back(seq, hit->first, hit->second);
        }
    }
    return out_map;
}

std::vector<std::tuple<std::string, double, double, double, double>>
pad_boxes_local(
    const std::vector<std::tuple<std::string, double, double, double, double,
                                 double>>& rows,
    double rotation) {
    std::vector<std::tuple<std::string, double, double, double, double>> out;
    out.reserve(rows.size());
    for (const auto& row : rows) {
        const auto turned =
            turn_point(std::get<1>(row), std::get<2>(row), rotation);
        const auto half = pad_half_extent(std::get<4>(row), std::get<5>(row),
                                          rotation + std::get<3>(row));
        out.emplace_back(std::get<0>(row), turned.first - half.first,
                         turned.second - half.second,
                         turned.first + half.first,
                         turned.second + half.second);
    }
    return out;
}

std::vector<std::tuple<std::string, double, double, double, double>>
pad_boxes_named(
    const std::vector<std::tuple<std::string, double, double, double, double,
                                 double>>& rows,
    double rotation) {
    const double turn = rotation * (M_PI / 180.0);
    const double cs = std::cos(turn);
    const double sn = std::sin(turn);
    std::vector<std::tuple<std::string, double, double, double, double>> out;
    std::unordered_map<std::string, std::size_t> index;
    for (const auto& row : rows) {
        const std::string& name = std::get<0>(row);
        const double px = std::get<1>(row);
        const double py = std::get<2>(row);
        const double tot = turn + std::get<3>(row) * (M_PI / 180.0);
        const double ct = std::fabs(std::cos(tot));
        const double st = std::fabs(std::sin(tot));
        const double hx = ct * std::get<4>(row) / 2.0 + st * std::get<5>(row) / 2.0;
        const double hy = st * std::get<4>(row) / 2.0 + ct * std::get<5>(row) / 2.0;
        const double cx = px * cs + py * sn;
        const double cy = -px * sn + py * cs;
        const Box4 box{cx - hx, cy - hy, cx + hx, cy + hy};
        const auto it = index.find(name);
        if (it == index.end()) {
            index[name] = out.size();
            out.emplace_back(name, box.x0, box.y0, box.x1, box.y1);
        } else {
            auto& hit = out[it->second];
            std::get<1>(hit) = std::min(std::get<1>(hit), box.x0);
            std::get<2>(hit) = std::min(std::get<2>(hit), box.y0);
            std::get<3>(hit) = std::max(std::get<3>(hit), box.x1);
            std::get<4>(hit) = std::max(std::get<4>(hit), box.y1);
        }
    }
    return out;
}

std::vector<std::string> pad_names_from_text(const std::string& text) {
    std::vector<std::string> out;
    std::size_t i = 0;
    std::string name;
    std::size_t after_quote = 0;
    while (next_pad_name_token(text, i, name, after_quote)) {
        if (!name.empty()) {
            out.push_back(std::move(name));
        }
        i = after_quote;
    }
    return out;
}

bool has_thru_pads_from_text(const std::string& text) {
    std::size_t i = 0;
    std::string name;
    std::size_t after_quote = 0;
    while (next_pad_name_token(text, i, name, after_quote)) {
        std::size_t j = after_quote;
        if (j >= text.size()
            || !std::isspace(static_cast<unsigned char>(text[j]))) {
            i = after_quote;
            continue;
        }
        while (j < text.size()
               && std::isspace(static_cast<unsigned char>(text[j]))) {
            ++j;
        }
        if (matches_word_at(text, j, "thru_hole", 9)
            || matches_word_at(text, j, "np_thru_hole", 12)) {
            return true;
        }
        i = after_quote;
    }
    return false;
}

std::vector<std::tuple<std::string, std::string, double, double, double, double,
                       double>>
scan_pad_nodes(const Sexpr& doc) {
    std::vector<std::tuple<std::string, std::string, double, double, double,
                           double, double>>
        out;
    if (!std::holds_alternative<SexprList>(doc.v)) {
        return out;
    }
    PadNodeRecord rec;
    for (const Sexpr& child : std::get<SexprList>(doc.v)) {
        if (parse_pad_node(child, false, rec)) {
            out.emplace_back(rec.name, rec.ptype, rec.x, rec.y, rec.rot,
                             rec.w, rec.h);
        }
    }
    return out;
}

std::vector<std::tuple<std::string, double, double, double, double, double,
                       double>>
scan_mod_pads(const Sexpr& doc) {
    std::vector<std::tuple<std::string, double, double, double, double, double,
                           double>>
        out;
    if (!std::holds_alternative<SexprList>(doc.v)) {
        return out;
    }
    PadNodeRecord rec;
    for (const Sexpr& child : std::get<SexprList>(doc.v)) {
        if (parse_pad_node(child, true, rec)) {
            out.emplace_back(rec.name, rec.x, rec.y, rec.rot,
                             rec.w, rec.h, rec.drill);
        }
    }
    return out;
}

std::vector<std::string> thru_pad_names(const Sexpr& doc) {
    std::vector<std::string> out;
    for (const auto& row : scan_pad_nodes(doc)) {
        const std::string& ptype = std::get<1>(row);
        if (ptype == "thru_hole" || ptype == "np_thru_hole") {
            out.push_back(std::get<0>(row));
        }
    }
    return out;
}

}
