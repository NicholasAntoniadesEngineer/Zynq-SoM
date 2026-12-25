#include "pack_split_internal.hpp"

namespace schgen {
namespace {

bool parse_plain_number(const std::string& text, std::size_t start,
                        std::size_t* end, double* value) {
    if (start >= text.size()
        || !std::isdigit(static_cast<unsigned char>(text[start]))) {
        return false;
    }
    std::size_t i = start + 1;
    while (i < text.size()
           && std::isdigit(static_cast<unsigned char>(text[i]))) {
        ++i;
    }
    if (i < text.size() && text[i] == '.' && i + 1 < text.size()
        && std::isdigit(static_cast<unsigned char>(text[i + 1]))) {
        i += 2;
        while (i < text.size()
               && std::isdigit(static_cast<unsigned char>(text[i]))) {
            ++i;
        }
    }
    *end = i;
    *value = std::stod(text.substr(start, i - start));
    return true;
}

std::optional<std::pair<double, double>> parse_mm_dims(const std::string& name) {
    for (std::size_t i = 0; i + 3 < name.size(); ++i) {
        if (name[i] != '_') {
            continue;
        }
        std::size_t after_w = 0;
        double width = 0.0;
        if (!parse_plain_number(name, i + 1, &after_w, &width)) {
            continue;
        }
        if (after_w >= name.size() || name[after_w] != 'x') {
            continue;
        }
        std::size_t after_h = 0;
        double height = 0.0;
        if (!parse_plain_number(name, after_w + 1, &after_h, &height)) {
            continue;
        }
        if (after_h + 1 < name.size() && name.compare(after_h, 2, "mm") == 0) {
            return std::make_pair(width, height);
        }
    }
    return std::nullopt;
}

std::optional<std::pair<double, double>> parse_metric_dims(const std::string& name) {
    for (std::size_t i = 0; i + 11 <= name.size(); ++i) {
        if (name[i] != '_') {
            continue;
        }
        bool digits = true;
        for (std::size_t k = 1; k <= 4; ++k) {
            if (!std::isdigit(static_cast<unsigned char>(name[i + k]))) {
                digits = false;
                break;
            }
        }
        if (!digits || name.compare(i + 5, 6, "Metric") != 0) {
            continue;
        }
        const int a = (name[i + 1] - '0') * 10 + (name[i + 2] - '0');
        const int b = (name[i + 3] - '0') * 10 + (name[i + 4] - '0');
        return std::make_pair(static_cast<double>(a) / 10.0,
                              static_cast<double>(b) / 10.0);
    }
    return std::nullopt;
}

}

std::pair<double, double> part_dims_from_name(
    const std::string& name,
    const std::vector<std::tuple<std::string, double, double>>& fixed_dims,
    double default_w, double default_h) {
    for (const auto& row : fixed_dims) {
        if (name.find(std::get<0>(row)) != std::string::npos) {
            return {std::get<1>(row), std::get<2>(row)};
        }
    }
    if (const auto dims = parse_mm_dims(name)) {
        return *dims;
    }
    if (const auto dims = parse_metric_dims(name)) {
        return *dims;
    }
    return {default_w, default_h};
}

std::string ref_prefix(const std::string& ref) {
    std::size_t i = 0;
    while (i < ref.size()) {
        const unsigned char ch = static_cast<unsigned char>(ref[i]);
        if (!((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z'))) {
            break;
        }
        ++i;
    }
    if (i == 0) {
        return ref;
    }
    return ref.substr(0, i);
}

bool is_testpoint_ref(const std::string& ref) {
    return ref_prefix(ref) == "TP";
}

bool is_cluster_passive(
    const std::string& ref, int pins,
    const std::vector<std::string>& not_plain,
    const std::vector<std::string>& prefixes) {
    if (pins > 2) {
        return false;
    }
    for (const auto& token : not_plain) {
        if (ref.size() >= token.size()
            && ref.compare(0, token.size(), token) == 0) {
            return false;
        }
    }
    const std::string prefix = ref_prefix(ref);
    for (const auto& token : prefixes) {
        if (prefix == token) {
            return true;
        }
    }
    return false;
}

bool is_passive_ref(const std::string& ref) {
    if (ref.empty()) {
        return false;
    }
    const char head = ref[0];
    if (head != 'R' && head != 'C' && head != 'L') {
        return false;
    }
    if (ref.size() >= 2 && ref[0] == 'R' && ref[1] == 'J') {
        return false;
    }
    if (ref.size() >= 3 && ref.compare(0, 3, "LED") == 0) {
        return false;
    }
    return true;
}

std::string classify_side(const std::string& ref, const std::string& lib,
                          const Box4& bbox, bool in_decoupling, bool two_side,
                          double top_area,
                          const std::vector<std::string>& top_always) {
    if (!two_side) {
        return "top";
    }
    for (const auto& tok : top_always) {
        if (lib.find(tok) != std::string::npos) {
            return "top";
        }
    }
    const double area = (bbox.x1 - bbox.x0) * (bbox.y1 - bbox.y0);
    if (area >= top_area) {
        return "top";
    }
    if (in_decoupling || is_passive_ref(ref)) {
        return "bottom";
    }
    return "top";
}

std::vector<std::string> decoupling_caps(
    const std::vector<std::tuple<std::string, std::vector<std::string>>>&
        net_refs) {
    std::map<std::string, std::set<std::string>> cap_nets;
    for (const auto& row : net_refs) {
        const std::string& name = std::get<0>(row);
        if (name.size() >= 13 && name.compare(0, 13, "unconnected-") == 0) {
            continue;
        }
        for (const auto& ref : std::get<1>(row)) {
            if (!ref.empty() && ref[0] == 'C' && ref[0] != '#') {
                cap_nets[ref].insert(name);
            }
        }
    }
    std::vector<std::string> out;
    for (const auto& kv : cap_nets) {
        const bool has_gnd = kv.second.count("GND") != 0;
        int rails = 0;
        for (const auto& n : kv.second) {
            if (n != "GND") {
                rails += 1;
            }
        }
        if (has_gnd && rails == 1 && static_cast<int>(kv.second.size()) == 2) {
            out.push_back(kv.first);
        }
    }
    return out;
}

std::pair<double, std::string> intelligent_need(
    int pins,
    const std::vector<std::tuple<int, double, std::string>>& tiers,
    double top_need, const std::string& top_basis) {
    if (const auto* row = pack_split_detail::find_pin_tier(pins, tiers)) {
        return {std::get<1>(*row), std::get<2>(*row)};
    }
    return {top_need, top_basis};
}

std::string pair_convergence(bool same_row, int delta_lane) {
    if (same_row && delta_lane == 1) {
        return "immediate";
    }
    if (same_row && delta_lane == 2) {
        return "quad";
    }
    if (same_row) {
        return "split";
    }
    return "row_wrap";
}

double signed_mag(double magnitude, double sign) {
    return std::copysign(magnitude, sign);
}

int pad_row_sign(double v, double deadband) {
    if (std::fabs(v) < deadband) {
        return 0;
    }
    return v > 0.0 ? 1 : -1;
}

bool bus_lane_adjacent(const std::string& a_net, const std::string& b_net,
                       int a_lane, int b_lane) {
    return a_net == b_net && b_lane - a_lane == 1;
}

bool genuine_pair_ok(bool same_row, int delta_lane) {
    return same_row && delta_lane <= 2;
}

}
