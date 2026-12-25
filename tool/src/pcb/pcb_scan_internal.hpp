#pragma once
#include "schgen/pcb_scan.hpp"

#include "schgen/embed_fp.hpp"
#include "schgen/emit.hpp"
#include "schgen/occupancy.hpp"
#include "schgen/pack.hpp"
#include "schgen/quantize.hpp"
#include "schgen/schematic_grid.hpp"
#include "schgen/sexpr.hpp"
#include "schgen/turn.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

namespace schgen::pcb_scan_detail {

inline bool is_sym(const Sexpr& node, const char* name) {
    return std::holds_alternative<Sexpr::Sym>(node.v)
        && std::get<Sexpr::Sym>(node.v).name == name;
}

inline bool is_tagged_list(const Sexpr& node, const char* name) {
    if (!std::holds_alternative<SexprList>(node.v)) {
        return false;
    }
    const SexprList& lst = std::get<SexprList>(node.v);
    return !lst.empty() && is_sym(lst[0], name);
}

inline bool is_number(const Sexpr& node) {
    return std::holds_alternative<double>(node.v);
}

inline bool word_char(unsigned char ch) {
    return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z')
        || (ch >= '0' && ch <= '9') || ch == '_';
}

struct FootprintPose {
    double x = 0.0;
    double y = 0.0;
    double rot = 0.0;
    double cos_a = 1.0;
    double sin_a = 0.0;
};

const SexprList* find_tagged_child(const SexprList& node, const char* tag);
SexprList* find_tagged_child_mut(SexprList& node, const char* tag);
std::string py_str(const Sexpr& node);
bool is_gfx_geom(const Sexpr& head);
double font_size_of(const SexprList& node, double default_size);
bool parse_footprint_pose(const SexprList& fp, FootprintPose& out);
std::string child_layer_name(const SexprList& node);
bool is_hidden_prop(const SexprList& prop);
bool parse_py_plain(const std::string& text, std::size_t start, double* value,
                    std::size_t* after);
std::string trim_copy(const std::string& raw);
std::optional<Box4> try_gr_text_box(const SexprList& lst, double default_size);
void append_fp_silk_gfx_boxes(const SexprList& fp, const FootprintPose& pose,
                              std::vector<Box4>& top, std::vector<Box4>* bot);

}
