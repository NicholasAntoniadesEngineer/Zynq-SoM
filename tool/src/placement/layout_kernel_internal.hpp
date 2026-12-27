#pragma once

#include "schgen/layout_kernel.hpp"
#include "schgen/rules.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <tuple>
#include <utility>

namespace schgen::layout {

namespace detail {

enum Slot : std::size_t { north_slot, south_slot, west_slot, east_slot };

struct ViolationSink {
    const void* context = nullptr;
    bool (*invoke)(const void*, const Violation&) = nullptr;
    bool operator()(const Violation& violation) const { return invoke(context, violation); }
};

template <typename Sink>
ViolationSink make_violation_sink(Sink& sink) {
    return {&sink, [](const void* ctx, const Violation& violation) -> bool {
        return (*const_cast<Sink*>(static_cast<const Sink*>(ctx)))(violation);
    }};
}

inline Nm cell_of(Nm coordinate) {
    const Nm cell = static_cast<Nm>(constants::hash_cell.value);
    const Nm quotient = coordinate / cell;
    return coordinate % cell < 0 ? quotient - 1 : quotient;
}

inline std::uint64_t key_of(Nm column, Nm row) {
    const auto shift = static_cast<unsigned>(constants::key_shift.value);
    return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(column)) << shift) |
           static_cast<std::uint64_t>(static_cast<std::uint32_t>(row));
}

inline bool same_disc(const Disc& a, const Disc& b) {
    return a.centre == b.centre && a.radius == b.radius;
}

inline Box seat_box(const Disc& seat) {
    return grown(Box{seat.centre.x, seat.centre.y, seat.centre.x, seat.centre.y}, seat.radius);
}

inline double area_of(Box box) {
    return static_cast<double>(box.width()) * static_cast<double>(box.height());
}

inline std::pair<double, double> box_middle(const Box& box) {
    return {(static_cast<double>(box.x0) + static_cast<double>(box.x1)) / 2,
            (static_cast<double>(box.y0) + static_cast<double>(box.y1)) / 2};
}

inline bool aabb_apart(const Box& a, const Box& b, Nm need) {
    return need >= 0 && (a.x0 - b.x1 >= need || b.x0 - a.x1 >= need ||
                         a.y0 - b.y1 >= need || b.y0 - a.y1 >= need);
}

inline bool aabb_apart_point(Point point, const Box& box, Nm need) {
    return need >= 0 && (point.x - box.x1 >= need || box.x0 - point.x >= need ||
                         point.y - box.y1 >= need || box.y0 - point.y >= need);
}

inline bool land_gap_at_least(const Box& box, const Disc& disc, const Box& other_box, const Disc& other_disc, Nm need) {
    if (disc.radius > 0 && other_disc.radius > 0) return gap_at_least(disc, other_disc, need);
    if (disc.radius > 0) return gap_at_least(other_box, disc, need);
    if (other_disc.radius > 0) return gap_at_least(box, other_disc, need);
    return gap_at_least(box, other_box, need);
}

inline bool beside_escape(const std::array<bool, edge_count>& escape, Box subject, Box crowder, Nm guard) {
    const bool beside = std::min(subject.x1, crowder.x1) - std::max(subject.x0, crowder.x0) <= guard;
    const bool above = std::min(subject.y1, crowder.y1) - std::max(subject.y0, crowder.y0) <= guard;
    if (!beside && !above) return true;
    return (beside && escape[crowder.x0 + crowder.x1 >= subject.x0 + subject.x1 ? east_slot : west_slot]) ||
           (above && escape[crowder.y0 + crowder.y1 >= subject.y0 + subject.y1 ? south_slot : north_slot]);
}

inline bool mating_flex_source(const Part& part) {
    return part.part_class == PartClass::connector || part.part_class == PartClass::header ||
           part.part_class == PartClass::control_switch;
}

inline bool flex_sensitive_mlcc(const Part& part, const Box& body) {
    if (part.part_class != PartClass::capacitor || part.fanout_pins != 2) return false;
    const Nm wide = body.width(), tall = body.height();
    return std::max(wide, tall) >= static_cast<Nm>(constants::mlcc_flex_min_span.value) &&
           std::min(wide, tall) >= static_cast<Nm>(constants::mlcc_flex_min_width.value);
}

inline bool test_point_opposite_forbidden(const Part& other) {
    return (other.part_class == PartClass::capacitor && other.fanout_pins == 2) ||
           other.thermal_hot || other.field_source;
}

inline bool is_mounting_hole(const Part& part) { return part.part_class == PartClass::mounting_hole; }

inline bool emi_sensitive_connector(const Part& part) { return part.module || (part.connector && part.fanout_subject); }

inline bool ep_candidate(const Part& part) {
    return !part.fixed && part.part_class == PartClass::integrated_circuit && part.fanout_pins > 2;
}

inline bool is_smd_mlcc(const Part& item, bool has_holes) {
    return !item.fixed && !item.edge && item.part_class == PartClass::capacitor && !has_holes;
}

inline bool gap_within_sense(Sense sense, Nm limit, Nm gap, Nm guard) {
    if (sense == Sense::at_least) return gap >= squared(limit + guard);
    return limit >= guard && gap <= squared(limit - guard);
}

bool courts_overlap(const std::vector<Box>& boxes, const std::vector<Disc>& discs,
                    const std::vector<Box>& other_boxes, const std::vector<Disc>& other_discs);
bool courts_apart(const std::vector<Box>& boxes, const std::vector<Disc>& discs,
                  const std::vector<Box>& other_boxes, const std::vector<Disc>& other_discs, Nm need);

Nm mlcc_edge_clearance(const Problem& problem, const Part& item, bool has_holes);
bool module_body_clearance_met(const Problem& problem, const Board& board, const Part& item, Face face,
                               const Box& bound);
Nm named_gap_boxes(const std::vector<Box>& a_boxes, Point a_shift, const std::vector<std::size_t>& a_names,
                   const std::vector<Box>& b_boxes, Point b_shift, const std::vector<std::size_t>& b_names);
bool face_pair_met(const Problem& problem, const Board& board, const FacePair& rule, bool first,
                   const Box& part_gate, Face part_face, const Box& peer_gate, Face peer_face, Nm under_margin);
bool via_site_clears_seat(const Point& site, const Disc& seat, Nm pad_clear, Nm hole_clear);
void append_via_sites(const Part& item, std::optional<bool> mirror, const Pose& pose, std::vector<Point>& out);

bool owns_reserve(const FieldState& state, std::size_t reserve, std::size_t part);
bool owns_pour_reserve(const Problem& problem, const FieldState& state, std::size_t part);
bool part_taps_member(const Problem& problem, const std::vector<std::size_t>& tap_rules, std::size_t part,
                      const Reserve& field);
bool reserve_blocks_part(const Problem& problem, const FieldState& state, const std::vector<char>& reserve_guest,
                         std::size_t reserve, std::size_t part, Face face, bool has_holes);

}

struct KernelDetail {
    using Shape = Kernel::Shape;
    using ProtoShape = Kernel::ProtoShape;
    using Land = Kernel::Land;
    using Exit = Kernel::Exit;
    using ExitPad = Kernel::ExitPad;
    using StaticIndex = Kernel::StaticIndex;
    using GroupSummary = Kernel::GroupSummary;
    using GroupGapIds = Kernel::GroupGapIds;
    using IsoBridge = Kernel::IsoBridge;
    using Key = Kernel::Key;

    static void build_obstacle_grid(const Problem& problem, StaticIndex& table);
    static std::vector<std::size_t>* flat_or_map_bucket(
        std::vector<std::vector<std::size_t>>& flat, std::unordered_map<Key, std::vector<std::size_t>>& map,
        Nm col, Nm row, Nm col0, Nm row0, Nm cols, Nm rows);
    static const std::vector<std::size_t>* find_flat_or_map_bucket(
        const std::vector<std::vector<std::size_t>>& flat, const std::unordered_map<Key, std::vector<std::size_t>>& map,
        Nm col, Nm row, Nm col0, Nm row0, Nm cols, Nm rows);

    static void fill_shape_geometry(const Part& item, const Variant& variant, const Pose& pose, Shape& shape);
    static void fill_shape_lands(const Problem& problem, std::size_t part, const Variant& variant, const Pose& pose,
                                 Shape& shape);
    static void fill_shape_exits(const Kernel& kernel, std::size_t part, const Pose& pose, Shape& shape);
    static void fill_shape_tail(const Problem& problem, std::size_t part, const Variant& variant, const Pose& pose,
                                Shape& shape);

    static void commit_single_placed(Kernel& kernel, std::size_t part, const Pose& pose, bool was_absent);
    static bool check_single_reserve_follow(const Kernel& kernel, std::size_t reserve, const std::vector<Move>& moves,
                                            std::vector<Box>& boxes);

    static bool proto_reserve_blocks(const Kernel& kernel, std::size_t part, const ProtoShape& proto,
                                     const Pose& pose);
    static bool accept_blocker(const Kernel& kernel, std::size_t part, std::size_t other,
                               const std::vector<char>& moved, std::vector<std::size_t>* blockers,
                               const BlockerPolicy* policy);
    static bool fast_face_rules_reject(const Kernel& kernel, std::size_t part, const Box& gate, Face face,
                                       const std::vector<char>* moved);
    static bool fast_pad_rules_reject(const Kernel& kernel, std::size_t part, const ProtoShape& proto, const Pose& pose,
                                      const std::vector<char>* moved);
    static bool shape_courts_clash_in_cells(const Kernel& kernel, const Shape& cand, Box query_box, Point shift,
                                            Face face, std::size_t skip_part, const std::vector<char>* moved,
                                            bool skip_non_fixed, const BlockerPolicy* policy = nullptr);
    static bool validate_attempt_moves(const Kernel& kernel, const std::vector<Move>& moves, std::vector<char>& moved,
                                       std::size_t& moved_count, bool& has_reserve);
    static bool attempt_single_move(Kernel& kernel, const Move& move, const std::vector<Move>& waiting,
                                    const std::vector<char>& moved, std::vector<std::size_t>* blockers, bool keep,
                                    const BlockerPolicy* policy);
    static bool prefill_multi_moves(Kernel& kernel, const std::vector<Move>& moves, const std::vector<char>& moved,
                                    std::vector<std::size_t>* blockers, const BlockerPolicy* policy);
    static void apply_multi_moves(Kernel& kernel, const std::vector<Move>& moves, bool prefilled, bool has_reserve,
                                  std::vector<Pose>& before, std::vector<Box>& boxes);
    static bool check_multi_moves(const Kernel& kernel, const std::vector<Move>& moves, const std::vector<char>& moved,
                                  std::vector<std::size_t>* blockers, const BlockerPolicy* policy);
    static bool check_carried_reserves(const Kernel& kernel, const std::vector<std::size_t>& carried,
                                       const std::vector<char>& moved, std::vector<std::size_t>* blockers,
                                       const BlockerPolicy* policy);
    static void rollback_multi_moves(Kernel& kernel, const std::vector<Move>& moves, const std::vector<Pose>& before,
                                     bool has_reserve, std::vector<Box>& boxes);

    static const Shape& shape_at(const Kernel& kernel, std::size_t part) { return kernel.shapes_[part]; }
    static Box land_aabb(const Land& land) {
        return land.disc.radius > 0 ? detail::seat_box(land.disc) : land.box;
    }
    static bool courts_apart_bounded(const Shape& a, const Shape& b, Nm need);
    static bool courts_overlap_bounded(const Shape& a, const Shape& b);
    static bool tht_solder_clear(const Part& tht_part, const Shape& tht_shape, const Shape& smd_shape);
    static std::optional<Breach> emi_and_standoff_breach(const Kernel& kernel, std::size_t first,
                                                         const Shape& first_shape, std::size_t second,
                                                         const Shape& second_shape, bool same_face);
    static std::optional<Breach> opposite_face_court_pair(const Kernel& kernel, std::size_t first,
                                                          const Shape& first_shape, std::size_t second,
                                                          const Shape& second_shape);
    static std::optional<Breach> opposite_face_breach(const Kernel& kernel, std::size_t first,
                                                      const Shape& first_shape, Face first_face, std::size_t second,
                                                      const Shape& second_shape, Face second_face);
    static std::optional<Breach> same_face_breach(const Kernel& kernel, std::size_t first, const Shape& first_shape,
                                                  Face first_face, std::size_t second, const Shape& second_shape,
                                                  Face second_face, Nm guard);
    static void append_fanout_and_hole_peers(const Kernel& kernel, std::size_t part, const Shape& shape,
                                             std::vector<std::size_t>& peers, bool sorted);
    static bool scan_geometry_breaches(const Kernel& kernel, std::size_t part, const Shape& shape, const Pose& pose,
                                       Nm guard, bool owned, detail::ViolationSink sink, bool sorted);
    static bool scan_via_and_cohesion_breaches(const Kernel& kernel, std::size_t part, const Shape& shape,
                                               const Pose& pose, bool owned, detail::ViolationSink sink, bool sorted);
    static bool scan_plug_and_connector_breaches(const Kernel& kernel, std::size_t part, const Shape& shape,
                                                 const Pose& pose, Nm guard, bool owned, detail::ViolationSink sink,
                                                 bool sorted);
    static bool scan_pad_nearest_tap_breaches(const Kernel& kernel, std::size_t part, const Shape& shape,
                                              const Pose& pose, Nm guard, const std::vector<char>* moved, bool owned,
                                              detail::ViolationSink sink);
    static bool scan_face_order_group_breaches(const Kernel& kernel, std::size_t part, const Shape& shape,
                                               const Pose& pose, Nm guard, bool owned, detail::ViolationSink sink);
    static bool scan_iso_bridge_breaches(const Kernel& kernel, std::size_t part, const Shape& shape, bool owned,
                                         detail::ViolationSink sink, bool sorted);
    static bool scan_rule_breaches(const Kernel& kernel, std::size_t part, const Shape& shape, const Pose& pose,
                                   Nm guard, const std::vector<char>* moved, bool owned, detail::ViolationSink sink,
                                   bool sorted);
};

template <typename Sink>
bool Kernel::geometry_breaches(std::size_t part, const Shape& shape, const Pose& pose, Nm guard, bool owned,
                               Sink&& sink, bool sorted) const {
    auto& target = sink;
    return KernelDetail::scan_geometry_breaches(*this, part, shape, pose, guard, owned,
                                                detail::make_violation_sink(target), sorted);
}

template <typename Sink>
bool Kernel::rule_breaches(std::size_t part, const Shape& shape, const Pose& pose, Nm guard,
                           const std::vector<char>* moved, bool owned, Sink&& sink, bool sorted) const {
    auto& target = sink;
    return KernelDetail::scan_rule_breaches(*this, part, shape, pose, guard, moved, owned,
                                            detail::make_violation_sink(target), sorted);
}

}
