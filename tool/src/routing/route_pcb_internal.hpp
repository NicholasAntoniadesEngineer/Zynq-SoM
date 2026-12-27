#pragma once

#include "schgen/route_bridge.hpp"
#include "schgen/route_power.hpp"

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace schgen::route::pcb_detail {

inline constexpr const char* copper_suffix = ".Cu";
inline constexpr const char* default_class = "Default";
inline constexpr double half_turn = 180.0;
inline constexpr double nano = 1e6;

inline constexpr NamedConstant inductor_keepout_min_span{"inductor_keepout_min_span", 3.0e6, "nm", "policy",
    "minimum total pad-to-pad body span of a two-pad SMD power inductor to emit a same-face ferrite-core keepout"};
inline constexpr NamedConstant inductor_keepout_min_gap{"inductor_keepout_min_gap", 0.5e6, "nm", "policy",
    "minimum inner gap between the two SMD pads of a power inductor to emit a same-face core keepout"};
inline constexpr NamedConstant diode_ko_min_span{"diode_ko_min_span", 3.0e6, "nm", "policy",
    "minimum total pad-to-pad body span of a two-pad SMD diode to emit a same-face under-body keepout"};
inline constexpr NamedConstant diode_ko_min_gap{"diode_ko_min_gap", 0.5e6, "nm", "policy",
    "minimum inner gap between the two SMD pads of a diode to emit a same-face under-body keepout"};
inline constexpr NamedConstant fiducial_min_margin{"fiducial_min_margin", 0.5e6, "nm", "policy",
    "minimum optical vision mask-opening margin enforced around unnetted circular fiducial pads"};
inline constexpr NamedConstant mounting_hole_min_drill{"mounting_hole_min_drill", 2.5e6, "nm", "policy",
    "minimum drilled hole diameter on a single-pad NPTH or PTH mounting footprint to emit an outer-layer screw-head and washer copper keepout"};
inline constexpr NamedConstant mounting_washer_margin{"mounting_washer_margin", 2.0e6, "nm", "policy",
    "radial copper keepout margin added outside half the mounting drill diameter for screw-head and washer clearance"};
inline constexpr NamedConstant custom_pad_sliver_tol{"custom_pad_sliver_tol", 5000, "nm", "policy",
    "minimum residual width or height outside an inscribed custom gr_poly pad rectangle before emitting a foreign-net clearance keepout"};
inline constexpr NamedConstant iso_bridge_max_span{"iso_bridge_max_span", 15000000, "nm", "policy",
    "maximum facing corridor gap between two isolated components to synthesize an Ethernet isolation bridge keepout moat"};
inline constexpr NamedConstant iso_bridge_pad_reach{"iso_bridge_pad_reach", 1000000, "nm", "policy",
    "corridor expansion margin when discovering small termination components inside the Ethernet isolation bridge"};
inline constexpr NamedConstant iso_bridge_face_depth{"iso_bridge_face_depth", 4000000, "nm", "policy",
    "inward depth from the corridor-facing edge of an isolated component body within which attached line-side nets are permitted inside the bridge moat"};
inline constexpr NamedConstant iso_bridge_non_iso_clear{"iso_bridge_non_iso_clear", 500000, "nm", "policy",
    "minimum clearance margin kept when trimming an isolation bridge corridor box away from nearby non-isolated fixed pads"};
inline constexpr NamedConstant iso_bridge_small_part_pins{"iso_bridge_small_part_pins", 2, "pins", "policy",
    "maximum pad count of a discrete termination component whose corridor-contained pads propagate allowed nets across the isolation bridge"};
inline constexpr NamedConstant iso_bridge_passes{"iso_bridge_passes", 3, "passes", "policy",
    "fixed-point propagation passes over small corridor components for isolation bridge net collection"};
inline constexpr NamedConstant iso_bridge_max_net_pins{"iso_bridge_max_net_pins", 12, "pins", "policy",
    "maximum pin degree of a private secondary-side termination net eligible for Ethernet isolation bridge propagation"};
inline constexpr NamedConstant crystal_body_min_pins{"crystal_body_min_pins", 2, "pins", "policy",
    "minimum pad count of an SMD crystal or resonator footprint for synthesizing a quiet-zone body keepout"};
inline constexpr NamedConstant crystal_body_max_pins{"crystal_body_max_pins", 4, "pins", "policy",
    "maximum pad count of an SMD crystal or resonator footprint for synthesizing a quiet-zone body keepout"};
[[maybe_unused]] inline constexpr std::array route_pcb_registry{
    inductor_keepout_min_span, inductor_keepout_min_gap, diode_ko_min_span, diode_ko_min_gap,
    fiducial_min_margin, mounting_hole_min_drill, mounting_washer_margin, custom_pad_sliver_tol,
    iso_bridge_max_span, iso_bridge_pad_reach, iso_bridge_face_depth, iso_bridge_non_iso_clear,
    iso_bridge_small_part_pins, iso_bridge_passes, iso_bridge_max_net_pins, crystal_body_min_pins, crystal_body_max_pins};

struct SlabInterval {
    Nm x0 = 0;
    Nm x1 = 0;
};

struct Slab {
    Nm y0 = 0;
    Nm y1 = 0;
    std::vector<SlabInterval> inner;
};

struct PolyFit {
    std::vector<Slab> slabs;
    std::vector<Box> outer_slabs;
};

struct Frame {
    double x = 0;
    double y = 0;
    double turn = 0;
};

enum class BodyKoKind : std::uint8_t { inductor, diode, crystal };

struct PendingBodyKo {
    std::string ref;
    std::size_t face = 0;
    Box body{};
    std::vector<int> own_nets;
    BodyKoKind kind = BodyKoKind::inductor;
};

struct PadSpan {
    Box bound;
    int net = no_net;
    std::size_t face = 0;
    bool same_face = true;
};

struct PendingMountHole {
    Point centre{};
    Nm pad_r = 0;
    Nm drill = 0;
    int net = no_net;
};

struct FootprintState {
    std::string reference;
    Frame frame{};
    Nm part_clearance = 0;
    bool crystal_meta = false;
    bool inductor_ref = false;
    bool diode_ref = false;
    bool fiducial_ref = false;
    bool single_pad = false;
    std::map<std::string, PadSpan> smd_pads;
    std::optional<std::size_t> crystal_face;
    bool crystal_single_face = true;
    std::optional<Box> crystal_pad_bound;
    std::vector<int> crystal_own_nets;
    bool any_drilled = false;
    std::size_t pad_count = 0;
    std::optional<PendingMountHole> mount_hole;
};

struct CustomPadPrimitives {
    double x0 = 0;
    double y0 = 0;
    double x1 = 0;
    double y1 = 0;
    std::size_t corners = 0;
    bool has_non_poly = false;
    std::vector<std::vector<Point>> polys;
    std::vector<Box> extra_boxes;
};

struct IsoBoxInfo {
    std::string ref;
    Box hull{};
    std::set<int> sig_nets;
};

struct IsoCorridor {
    bool is_horiz = false;
    bool horiz_ab = false;
    bool vert_ab = false;
    Box box{};
};

Nm nm(double millimetres);
const SexprList* list_of(const Sexpr& node);
std::string head(const Sexpr& node);
std::string text_at(const Sexpr& node, std::size_t index);
std::optional<double> number_at(const Sexpr& node, std::size_t index);
const Sexpr* child(const Sexpr& node, const std::string& name);
std::vector<const Sexpr*> children(const Sexpr& node, const std::string& name);
double need(const Sexpr& node, std::size_t index, const std::string& what);
std::string copper_owner(const Sexpr& entry, const std::string& kind);

Point turned(double x, double y, double degrees, const Frame& frame);
Shape oriented(Point centre, double half_x, double half_y, double degrees, Nm radius);
Shape turned_box(const Box& box, double angle, const Frame& home);
int net_index(const Sexpr& node, const std::map<int, int>& net_of);
const JsonNode& member(const JsonNode& node, const std::string& key, const std::string& where);
Nm length(const JsonNode& node, const std::string& key, const std::string& where);

void widen_box(std::optional<Box>& dst, Box box);
void widen_box_point(std::optional<Box>& dst, Point pt);
Box clamp_box(const Box& raw, const Box& bounds);
void sort_unique_ints(std::vector<int>& vec);
bool boxes_overlap(const Box& a, const Box& b);
bool box_center_inside(const Box& inner, const Box& outer);
bool pad_center_inside_box(const Item& item, const Box& body);
bool is_plane_net(const Board& board, int net);

void resolve_custom_pad_shape(const Sexpr& pad, Point centre, double wide, double tall, double angle,
                              Item& item, Board& board, ReadNotes& read,
                              std::vector<Shape>& custom_part_shapes);

std::vector<PendingBodyKo> parse_footprints(const Sexpr& pcb, const std::map<int, int>& net_of,
                                            const std::vector<std::size_t>& outer_sides,
                                            Board& board, ReadNotes& read);
void emit_body_keepouts(const std::vector<PendingBodyKo>& pending_body_kos, Board& board);

std::map<std::string, Box> collect_and_emit_iso_outer_keepouts(const std::map<std::string, Box>& iso_void_boxes,
                                                               const std::vector<std::size_t>& outer_sides,
                                                               Board& board);
void emit_iso_bridge_keepouts(const std::map<std::string, Box>& iso_boxes, Board& board);

std::map<std::string, std::size_t> parse_layers_and_stackup(const Sexpr& pcb, Board& board);
std::map<int, int> parse_nets_and_rules(const Sexpr& pcb, const JsonNode& project, Board& board);
void parse_board_outline(const Sexpr& pcb, Board& board);
void parse_fixed_tracks(const Sexpr& pcb, const std::map<std::string, std::size_t>& layer_of,
                        const std::map<int, int>& net_of, Board& board, ReadNotes& read);
void parse_fixed_vias(const Sexpr& pcb, const std::map<std::string, std::size_t>& layer_of,
                      const std::map<int, int>& net_of, Board& board, ReadNotes& read);
std::map<std::string, Box> parse_zones(const Sexpr& pcb, const std::map<std::string, std::size_t>& layer_of,
                                       const std::map<int, int>& net_of, Board& board, ReadNotes& read);

}
