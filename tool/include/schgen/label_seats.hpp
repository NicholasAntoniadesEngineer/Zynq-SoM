#pragma once

#include "schgen/layout_geometry.hpp"
#include "schgen/pcb_emit.hpp"

#include <array>
#include <string>
#include <vector>

namespace schgen::labels {

class LabelError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

namespace constants {
inline constexpr NamedConstant label_height{"label_height", 1.0, "mm", "policy",
    "preferred character height, the project's default silk text size; the fabricator's minimum text height raises it when larger"};
inline constexpr NamedConstant label_margin{"label_margin", 0.15, "mm", "policy",
    "clear band kept around a label, the band the silk overlap gate measures"};
inline constexpr NamedConstant label_guard{"label_guard", 1e3, "nm", "policy",
    "slack added to each label half-extent so the gate's floating-point boxes cannot touch at the limit"};
inline constexpr NamedConstant label_inset{"label_inset", 0.25e6, "nm", "policy",
    "distance kept between a label's clear band and the board edge"};
inline constexpr NamedConstant label_step{"label_step", 0.5e6, "nm", "policy",
    "pitch of the outward and sideways search for a seat"};
inline constexpr NamedConstant label_reach{"label_reach", 1.5e6, "nm", "policy",
    "farthest a label may sit from its part's courtyard and still read as that part's"};
inline constexpr NamedConstant label_centre_reach{"label_centre_reach", 2.5e6, "nm", "policy",
    "maximum Euclidean distance from label centre to own courtyard"};
inline constexpr NamedConstant label_centre_reach_fallback{"label_centre_reach_fallback", 3.5e6, "nm", "policy",
    "fallback maximum Euclidean distance from label centre to own courtyard in tiered seating so 5 to 7 character refdes can seat tightly beside their part"};
inline constexpr NamedConstant label_max_body_reach{"label_max_body_reach", 3500000, "nm", "policy",
    "maximum Euclidean distance from label centre to its part's actual body so oversized mating courtyards cannot push a label onto a neighbouring component"};
inline constexpr NamedConstant title_indent{"title_indent", 4.0, "mm", "policy",
    "distance of the module title's left end from the module's left edge, inside the outline and past its corner mark"};
inline constexpr NamedConstant title_rise{"title_rise", 1.2, "mm", "policy",
    "distance of the module title's top below the module's top edge; the title sits inside the outline, where no top-face part may be placed"};
inline constexpr NamedConstant recorded_indent{"recorded_indent", 1.0, "mm", "policy",
    "left end of the module title on boards recorded before the title moved inside the outline"};
inline constexpr NamedConstant recorded_rise{"recorded_rise", 1.2, "mm", "policy",
    "baseline of the module title above the outline on those recorded boards"};
inline constexpr NamedConstant title_height{"title_height", 1.4, "mm", "policy",
    "character height of the module title"};
inline constexpr NamedConstant min_silk_segment{"min_silk_segment", 0.30e6, "nm", "policy",
    "shortest silkscreen line fragment retained after clipping against pads, board edges, and sibling silk"};
inline constexpr NamedConstant silk_clip_guard{"silk_clip_guard", 0.02e6, "nm", "policy",
    "guard slack added around pads, holes, vias, and sibling silk during silkscreen clipping"};
inline constexpr NamedConstant silk_stroke_ratio{"silk_stroke_ratio", 0.16, "ratio", "policy",
    "ratio of silkscreen text stroke thickness to character height"};
inline constexpr NamedConstant silk_default_stroke{"silk_default_stroke", 0.12, "mm", "policy",
    "fallback silkscreen stroke width when a graphic primitive specifies none"};
inline constexpr NamedConstant silk_clip_epsilon{"silk_clip_epsilon", 1e-9, "ratio", "policy",
    "parametric tolerance for parallel segments and interval endpoints during silkscreen clipping"};
inline constexpr NamedConstant descriptor_height{"descriptor_height", 1.1, "mm", "policy",
    "preferred character height for board-edge connector silkscreen descriptors"};
inline constexpr NamedConstant descriptor_max_reach{"descriptor_max_reach", 8.0, "mm", "policy",
    "maximum outward search distance from a connector or switch courtyard for its functional silkscreen descriptor"};
inline constexpr NamedConstant descriptor_step{"descriptor_step", 0.5, "mm", "policy",
    "radial and lateral search pitch when seating a functional silkscreen descriptor beside its part"};
inline constexpr NamedConstant descriptor_gap{"descriptor_gap", 0.5, "mm", "policy",
    "minimum clearance gap between a connector or switch courtyard and its functional silkscreen descriptor"};
inline constexpr NamedConstant part_body_guard{"part_body_guard", 0.50e6, "nm", "policy",
    "minimum clearance kept between a silkscreen label and any neighboring part body"};
inline constexpr NamedConstant part_body_guard_tight{"part_body_guard_tight", 0.20e6, "nm", "policy",
    "relaxed fallback clearance to neighboring part bodies used only after strict part_body_guard fails, preserving zero body and silk overlap"};
inline constexpr NamedConstant descriptor_short_reach{"descriptor_short_reach", 4.5, "mm", "policy",
    "distance beyond which a colon-qualified silkscreen descriptor attempts its shortened prefix"};
inline constexpr NamedConstant descriptor_tight_reach{"descriptor_tight_reach", 5.0, "mm", "policy",
    "maximum distance from a connector or switch courtyard for a tightly anchored silkscreen descriptor"};
inline constexpr std::array label_registry{label_height, label_margin, label_guard, label_inset,
                                           label_step, label_reach, label_centre_reach,
                                           label_centre_reach_fallback, label_max_body_reach, title_indent,
                                           title_rise, recorded_indent,
                                           recorded_rise, title_height, min_silk_segment, silk_clip_guard,
                                           silk_stroke_ratio, silk_default_stroke, silk_clip_epsilon,
                                           descriptor_height, descriptor_max_reach, descriptor_step, descriptor_gap,
                                           part_body_guard, part_body_guard_tight, descriptor_short_reach,
                                           descriptor_tight_reach};
}

inline double constant_mm(const NamedConstant& constant) {
    return constant.unit == "nm" ? constant.value / layout::constants::nano_scale.value : constant.value;
}

inline constexpr const char* module_title = "Zynq SoM";
inline constexpr std::size_t face_count = 2;

enum class Seat : std::uint8_t { beside, apart, hidden };

struct LabelSeat {
    std::string reference;
    layout::Face face = layout::Face::top;
    Seat seat = Seat::hidden;
    layout::Point centre, local;
    layout::Box box;
    bool upright = false;
    double height = 0;
    std::string reason;
};

struct FaceCount {
    std::size_t beside = 0, apart = 0, hidden = 0;
};

struct LabelSeating {
    std::vector<LabelSeat> seats;
    std::array<FaceCount, face_count> faces;
    std::string report;
    const FaceCount& on(layout::Face face) const { return faces[static_cast<std::size_t>(face)]; }
};

layout::Box label_extent(const std::string& reference, double height, bool upright);
LabelSeating seat_labels(const PcbModel& model, const PcbEmitPolicy& policy);
layout::Box title_box(const PcbModel& model);

}
