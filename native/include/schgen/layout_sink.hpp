#pragma once

#include "schgen/layout_kernel.hpp"

#include <optional>

namespace schgen::layout {

namespace constants {
inline constexpr NamedConstant sink_reach{"sink_reach", 3e6, "nm", "policy",
    "largest distance from its target at which a part is seated when it changes face or joins its owner"};
inline constexpr NamedConstant ring_limit{"ring_limit", 8e6, "nm", "policy",
    "largest radius searched for a seat at a pin; seats farther out are no better and cost time"};
inline constexpr NamedConstant aside_reach{"aside_reach", 4e6, "nm", "policy",
    "farthest a blocking small part is moved aside to free a seat at a pin"};
inline constexpr NamedConstant evict_tries{"evict_tries", 6, "seats", "policy",
    "number of best seats within reach at which blockers are moved aside for one part"};
inline constexpr NamedConstant small_pins{"small_pins", 2, "pins", "policy",
    "a part with at most this many connected pins may be moved aside for a part that serves a pin"};
inline constexpr NamedConstant far_pitch{"far_pitch", 1e6, "nm", "policy",
    "lattice pitch of the widening search for a part with no seat near the pin it serves; it only has to find the nearest room"};
inline constexpr NamedConstant obstacle_rows{"obstacle_rows", 8, "rows", "report",
    "number of most frequent obstacles named for a part that is not within reach of the pin it serves"};
inline constexpr NamedConstant order_tries{"order_tries", 24, "seats", "policy",
    "seats at a connector pin tried for a protection part when the parts nearer than it are moved back together"};
inline constexpr NamedConstant balance_samples{"balance_samples", 48, "seats", "report",
    "refused rear seats examined to name what keeps a cluster on top; the report needs the commonest causes, not every seat"};
inline constexpr NamedConstant balance_reach{"balance_reach", 12e6, "nm", "policy",
    "farthest from its mirrored place that a cluster is seated on the rear when that place is taken; the squeeze closes the board over it afterwards"};
inline constexpr NamedConstant exchange_rounds{"exchange_rounds", 4, "rounds", "policy",
    "times a cluster with no rear seat takes the parts found in its way along, so that they change faces together"};
inline constexpr NamedConstant low_profile_height{"low_profile_height", 2.5, "mm", "policy",
    "maximum component height for which double-sided reflow prefers bottom-face placement under its owner"};
inline constexpr NamedConstant loop_gap_tolerance{"loop_gap_tolerance", 0.5e6, "nm", "policy",
    "primary pad-gap tolerance within which bypass seats prefer a shorter ground return path"};
inline constexpr NamedConstant escape_lane_penalty{"escape_lane_penalty", 1.0e6, "nm", "policy",
    "effective distance penalty per neighboring signal escape lane blocked by a same-face owned part"};
inline constexpr NamedConstant diff_corridor_depth{"diff_corridor_depth", 3.5e6, "nm", "policy",
    "diff-pair exit corridor projection depth"};
inline constexpr NamedConstant diff_corridor_margin{"diff_corridor_margin", 0.75e6, "nm", "policy",
    "lateral clearance margin around diff-pair exit corridor"};
inline constexpr NamedConstant diff_corridor_penalty{"diff_corridor_penalty", 4.0e6, "nm", "policy",
    "soft penalty for seating a non-pair passive inside an owner diff-pair corridor"};
inline constexpr NamedConstant clear_crowd_cap{"clear_crowd_cap", 12, "parts", "policy",
    "maximum movable blocking parts stepped aside when clearing a connector protection-order corridor"};
inline constexpr NamedConstant sw_node_max_parts{"sw_node_max_parts", 4, "parts", "policy",
    "maximum non-test-point parts on a switching node eligible for direct SW-corridor protection"};
inline constexpr NamedConstant sw_corridor_margin{"sw_corridor_margin", 0.65e6, "nm", "policy",
    "half-width lateral clearance margin around a regulator IC.SW-to-L.SW highway"};
inline constexpr NamedConstant sw_corridor_depth{"sw_corridor_depth", 3.5e6, "nm", "policy",
    "outward SW-pad exit corridor depth projected while the switching inductor is parked"};
inline constexpr NamedConstant sw_corridor_penalty{"sw_corridor_penalty", 4.0e6, "nm", "policy",
    "soft distance penalty for seating a non-SW passive inside a switching corridor"};
inline constexpr NamedConstant inductor_same_face_emi_reach{"inductor_same_face_emi_reach", 2.0e6, "nm", "policy",
    "same-face courtyard distance around a switching inductor softly penalized for field-sensitive parts"};
inline constexpr NamedConstant inductor_same_face_emi_penalty{"inductor_same_face_emi_penalty", 3.0e6, "nm", "policy",
    "soft distance penalty for seating a field-sensitive part within inductor_same_face_emi_reach of a same-face switching inductor"};
inline constexpr NamedConstant evict_probe_scans{"evict_probe_scans", 64, "seats", "policy",
    "most seats probed for movable blockers while one part looks for room; past this the blockers met are not ones that can be moved aside, and probing further only repeats the refusal"};
inline constexpr NamedConstant opposite_active_penalty{"opposite_active_penalty", 2.0e6, "nm", "policy",
    "soft distance penalty for seating a passive under the courtyard of an active, indicator, switch, header or hot part on the other face, which stacking makes hard to inspect, rework and cool"};
inline constexpr NamedConstant connector_shield_sightline_margin{"connector_shield_sightline_margin", 0.25e6, "nm", "policy",
    "expansion margin around connector through-hole shield and mounting posts when testing signal sightlines"};
inline constexpr NamedConstant connector_shield_penalty{"connector_shield_penalty", 4.0e6, "nm", "policy",
    "soft distance penalty per signal sightline crossing a connector shield or mounting post"};
inline constexpr std::array sink_registry{sink_reach, ring_limit, aside_reach, evict_tries, small_pins, far_pitch, obstacle_rows,
                                          order_tries, balance_samples, balance_reach, exchange_rounds, low_profile_height,
                                          loop_gap_tolerance, escape_lane_penalty, diff_corridor_depth, diff_corridor_margin,
                                          diff_corridor_penalty, clear_crowd_cap, sw_node_max_parts, sw_corridor_margin,
                                          sw_corridor_depth, sw_corridor_penalty, inductor_same_face_emi_reach,
                                          inductor_same_face_emi_penalty, evict_probe_scans, opposite_active_penalty,
                                          connector_shield_sightline_margin, connector_shield_penalty};
}

struct AttractReport {
    std::size_t wanted = 0, seated = 0, to_rear = 0, met_before = 0, met_after = 0, moved_aside = 0, far_seated = 0, together = 0;
    Nm routed_before = 0, routed_after = 0;
};

struct OrderReport {
    std::size_t wanted = 0, met_before = 0, reseated = 0, moved_back = 0, met_after = 0;
};

struct SwCorridor {
    Point from;
    Point to;
    Nm half_width = 0;
};

std::vector<SwCorridor> diff_pair_corridors(const Kernel& kernel, std::size_t owner, Pose anchor, std::size_t part);
std::vector<SwCorridor> diff_pair_corridors(const Kernel& kernel, std::size_t owner, Pose anchor, std::size_t part,
                                            const std::vector<std::pair<std::size_t, std::size_t>>& pairs);
std::vector<SwCorridor> sw_node_corridors(const Kernel& kernel, std::size_t owner, Pose anchor, std::size_t part);
std::size_t blocked_sw_corridors(const Problem& problem, std::size_t part, const Pose& pose, Face owner_face,
                                 const std::vector<SwCorridor>& corridors);
std::size_t under_field_sources(const Kernel& kernel, std::size_t part, const Pose& pose);
std::size_t same_face_emi_hits(const Kernel& kernel, std::size_t part, const Pose& pose);
bool opposite_active_guest(const Part& part);
bool opposite_active_host(const Part& part);
std::array<std::vector<Box>, 2> opposite_active_boxes(const Kernel& kernel, std::size_t guest);
std::size_t count_opposite_active(const std::array<std::vector<Box>, 2>& boxes, const Box& gate, Face face);
std::size_t opposite_active_hits(const Kernel& kernel, std::size_t part, const Pose& pose);
std::size_t local_loop_crosses(const Kernel& kernel, std::size_t part, const Pose& pose);
struct DiffPassiveCrossRef {
    struct Side {
        std::size_t self_pad = 0;
        Point partner_pt{};
        std::vector<std::pair<Point, Point>> host_pairs;
    };
    std::vector<Side> sides;
    bool active() const { return !sides.empty(); }
};
DiffPassiveCrossRef diff_passive_cross_ref(const Kernel& kernel, std::size_t part,
                                           const std::vector<DiffPassiveCouple>& couples);
std::size_t diff_passive_crosses(const Problem& problem, const DiffPassiveCrossRef& ref, std::size_t part,
                                 const Pose& pose);
struct ConnectorShieldRef {
    struct Link {
        std::vector<std::size_t> member_pads;
        std::vector<Point> anchor_pts;
    };
    std::vector<Box> shield_boxes;
    std::vector<Link> links;
    bool active() const { return !shield_boxes.empty() && !links.empty(); }
};
ConnectorShieldRef connector_shield_ref(const Problem& problem, std::size_t anchor, const Pose& anchor_pose,
                                        std::size_t member);
std::size_t connector_shield_hits(const Problem& problem, const ConnectorShieldRef& ref, std::size_t member,
                                  const Pose& member_pose);
std::size_t connector_shield_sightline_hits(const Kernel& kernel, std::size_t member, const Pose& member_pose);
bool pair_faced_under(const Problem& problem, const Board& board, std::size_t owner, const Pose& owner_pose,
                      std::size_t member, const Pose& member_pose, bool or_under);
std::vector<Point> seat_ring(Nm pitch, Nm reach, Point preferred);
bool steps_aside(Kernel& kernel, std::size_t part, const std::vector<Point>& offsets);
bool takes_seat(Kernel& kernel, std::size_t guest, const Pose& seat, const std::vector<Point>& aside);
bool may_sink(const Problem& problem, const Placement& placement, std::size_t part);
bool crowds_escape(const Problem& problem, const Placement& placement, std::size_t part, const Pose& pose);
bool sink_part(Kernel& kernel, std::size_t part, const std::vector<Point>& offsets);
struct BalanceReport {
    std::size_t sets = 0, flipped = 0, parts = 0, shifted = 0, exchanged = 0, risen = 0, released = 0;
    double top_before = 0, rear_before = 0, top_after = 0, rear_after = 0;
    std::vector<std::pair<double, std::string>> kept_on_top;
};

enum class BalanceScope : std::uint8_t { mirrored, anywhere };

BalanceReport balance_faces(Kernel& kernel, Nm pitch, Nm reach, BalanceScope scope);
AttractReport attract(Kernel& kernel, Nm pitch, Nm reach);
OrderReport lead_first(Kernel& kernel, Nm pitch);
std::string seat_obstacles(const Kernel& kernel, const PadGap& rule, Nm pitch);
bool seat_first(Kernel& kernel, const NetOrder& rule, Nm pitch);
std::string order_obstacles(const Kernel& kernel, const NetOrder& rule, Nm pitch);
bool clear_first(Kernel& kernel, const NetOrder& rule, Nm pitch);
bool seat_faced(Kernel& kernel, const PadGap& rule, Nm pitch, Nm radius, bool evict, std::size_t& moved_aside);
bool seat_faced_chain(Kernel& kernel, const PadGap& rule, Nm pitch, Nm radius, std::size_t& moved_aside);
bool seat_faced_together(Kernel& kernel, const PadGap& rule, Nm pitch, Nm radius);

}
