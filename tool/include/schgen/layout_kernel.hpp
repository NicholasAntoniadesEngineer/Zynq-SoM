#pragma once

#include "schgen/layout_problem.hpp"

#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

namespace schgen::layout {

namespace constants {
inline constexpr NamedConstant hash_cell{"hash_cell", 4e6, "nm", "policy",
    "edge length of one spatial-hash cell"};
inline constexpr NamedConstant key_shift{"key_shift", 32.0, "bits", "standard",
    "bits given to each axis in a spatial-hash key"};
inline constexpr NamedConstant inductor_emi_fringe{"inductor_emi_fringe", 1.5e6, "nm", "policy",
    "opposite-face courtyard clearance kept around a switching inductor for field-sensitive parts"};
inline constexpr NamedConstant mlcc_flex_min_span{"mlcc_flex_min_span", 2.65e6, "nm", "physical",
    "minimum capacitor body-and-land length identifying 0805 and larger brittle MLCC packages sensitive to board-flex cracking opposite mating connectors"};
inline constexpr NamedConstant mlcc_flex_min_width{"mlcc_flex_min_width", 1.15e6, "nm", "physical",
    "minimum capacitor body-and-land width paired with mlcc_flex_min_span so 0603 packages remain exempt while 0805 and larger packages are guarded"};
inline constexpr NamedConstant diff_opposite_face_gap{"diff_opposite_face_gap", 2.5e6, "nm", "policy",
    "minimum opposite-face courtyard clearance between two multi-pin parts sharing a differential pair so coupled breakout and two-via layer transitions have horizontal room"};
inline constexpr NamedConstant inductor_connector_emi_fringe{"inductor_connector_emi_fringe", 2.0e6, "nm", "policy",
    "courtyard clearance kept on both faces between a switching inductor and a module or fanout-subject connector whose high-speed or mating contacts couple to its stray field"};
inline constexpr NamedConstant mounting_hole_standoff{"mounting_hole_standoff", 1.0e6, "nm", "physical",
    "fastener head, washer and standoff clearance kept on both faces beyond the pad rim of a mounting hole"};
inline constexpr NamedConstant mlcc_edge_clearance{"mlcc_edge_clearance", 1.0e6, "nm", "physical",
    "minimum board-edge clearance for the pads and body of a surface-mount capacitor so depanelization and routing stress do not crack the ceramic"};
inline constexpr NamedConstant tht_solder_clearance{"tht_solder_clearance", 0.8e6, "nm", "physical",
    "minimum copper clearance between a plated through-hole land and an opposite-face surface-mount pad so the wave or selective solder fillet cannot bridge onto it"};
inline constexpr NamedConstant ep_vip_min_span{"ep_vip_min_span", 2.0e6, "nm", "physical",
    "minimum span on both axes of a plane-net exposed pad of a multi-pin IC that carries a two-by-two via-in-pad array, so no opposite-face part may stack under it"};
inline constexpr NamedConstant hot_power_pad_min_span{"hot_power_pad_min_span", 4.0e6, "nm", "physical",
    "minimum span on both axes of a surface-mount pad on a thermal_hot part that blocks opposite-face decoupling capacitors so local ground vias can still land"};
inline constexpr std::array kernel_registry{hash_cell, key_shift, inductor_emi_fringe, mlcc_flex_min_span, mlcc_flex_min_width, diff_opposite_face_gap,
                                            inductor_connector_emi_fringe, mounting_hole_standoff, mlcc_edge_clearance, tht_solder_clearance, ep_vip_min_span,
                                            hot_power_pad_min_span};
}

enum class Breach : std::uint8_t {
    overlap, off_board, fanout, module_core, bottom_face, dispersion, copper, contract, group_bound,
    edge_mount, connector_gap, reserved, locked, corner, under_inductor, via_field, spacing, plug_path, stub, exit
};

struct Violation {
    Breach kind = Breach::overlap;
    std::size_t part = 0, other = 0;
};

struct Margin {
    std::string kind, source;
    double value = 0;
};

struct Move {
    std::size_t part = 0;
    Pose pose;
};

struct FieldState {
    std::vector<std::vector<std::size_t>> fields, freed;
};

struct Snapshot {
    Placement placement;
    Board board;
    std::vector<Box> reserves;
    std::shared_ptr<const FieldState> field_state;
    std::vector<char> absent = {};
    std::uint64_t field_epoch = 0;
    std::shared_ptr<const std::vector<Nm>> pad_limits = {};
    std::uint64_t pad_limit_epoch = 0;
};

struct TapFigure {
    bool met = true;
    std::optional<double> stub, detour;
    Nm allowance = 0;
    std::size_t nearest = 0;
};

struct Probe {
    bool placeable = false;
    std::vector<std::size_t> blockers;
};

struct BlockerPolicy {
    const void* context = nullptr;
    bool (*allow_blocker)(const void*, std::size_t) = nullptr;
    const std::size_t* group_of = nullptr;
    std::size_t max_groups = 0;
};

struct Wirelength {
    Nm plane = 0, power = 0, signal = 0;
};

const char* breach_name(Breach breach);

class Kernel {
public:
    Kernel(const Problem& problem, Placement placement);
    Kernel(const Kernel& other);
    Kernel& operator=(const Kernel&) = delete;
    const Problem& problem() const { return problem_; }
    const Placement& placement() const { return placement_; }
    const Board& board() const { return board_; }
    void set_board(const Board& board);
    Snapshot snapshot() const {
        return {placement_, board_, reserve_boxes_, field_state_, absent_, field_version_, pad_limits_, pad_limit_version_};
    }
    Nm pad_gap_limit(std::size_t index) const {
        return pad_limits_ ? (*pad_limits_)[index] : problem_.constraints.pad_gaps[index].limit;
    }
    bool set_derived_hold(std::size_t index, Nm limit);
    void park(std::size_t part);
    bool parked(std::size_t part) const { return absent_[part] != 0; }
    bool movable_alone(std::size_t part) const { return !problem_.parts[part].fixed && field_state_->fields[part].empty(); }
    bool releasable(std::size_t part) const;
    std::size_t parked_count() const;
    std::optional<Violation> seat_rejection(std::size_t part, const Pose& pose) const;
    bool seat(std::size_t part, const Pose& pose);
    bool seat_together(const std::vector<Move>& moves);
    bool covers_via_sites(std::size_t part) const;
    bool release(std::size_t part);
    bool free_field(std::size_t owner);
    void restore(const Snapshot& snapshot);
    const std::vector<Box>& reserves() const { return reserve_boxes_; }
    bool outline_holds() const;
    bool force(const std::vector<Move>& moves);
    bool move_many(const std::vector<Move>& moves) {
        return moves.size() == 1 ? move(moves.front().part, moves.front().pose) : attempt(moves, nullptr, true);
    }
    bool crowds_escape(std::size_t part, const Pose& pose, const std::vector<char>* ignored = nullptr) const;
    Probe probe(const std::vector<Move>& moves, const BlockerPolicy* policy = nullptr);
    bool move_or_probe(const std::vector<Move>& moves, std::vector<std::size_t>& blockers,
                       const BlockerPolicy* policy = nullptr);
    std::optional<Violation> breach(std::size_t part) const { return breach_at(part, 0, nullptr); }
    std::vector<Violation> breaches(std::size_t part) const;
    TapFigure tap_figure(const Tap& rule) const;
    Nm tap_room(const Tap& rule) const;
    std::vector<Violation> violations() const;
    std::optional<Violation> rejection(std::size_t part, const Pose& pose) const;
    bool move(std::size_t part, const Pose& pose);
    Nm routed_length() const {
        flush_nets();
        return routed_;
    }
    Nm pulled_length() const {
        flush_nets();
        return pulled_;
    }
    Wirelength measured_wirelength() const;
    void verify() const;
    void set_checking(bool checking) { checking_ = checking; }
    std::vector<Margin> margins() const;

private:
    friend struct KernelDetail;
    struct Land {
        Box box;
        int net = no_net;
        bool through = false;
        Disc disc;
        Nm drill = 0;
    };
    struct Exit {
        Box box;
        Box hull;
        int net = no_net;
        Disc seat;
        bool inward = false;
    };
    struct ExitPad {
        std::size_t pad = 0;
        Point out;
        std::vector<std::size_t> crowders;
        bool shut = false;
        Nm pitch = 0;
        bool flanked = false;
    };
    struct Shape {
        Box gate, body, bound, court_bound;
        std::vector<Exit> exits;
        Box lane;
        std::array<bool, edge_count> escape{};
        std::vector<Land> lands;
        std::vector<Box> named;
        std::vector<Box> courts, holes, ep_pads, hot_power_pads;
        std::vector<Disc> discs;
        std::optional<Box> pads, plug;
        std::vector<Point> via_sites;
        Box via_field{};
    };
    struct ProtoShape {
        bool has_odd_exit = false;
        bool has_odd_plug = false;
        Box via_sites_bound{};
        Box exits_bound{};
        Shape shape;
    };
    struct ProtoSlot {
        std::atomic<bool> ready{false};
        ProtoShape proto;
    };
    struct ProtoCache {
        std::mutex mu;
        std::unique_ptr<ProtoSlot[]> slots;
        explicit ProtoCache(std::size_t count) : slots(new ProtoSlot[count]) {}
    };
    struct GroupSummary {
        std::optional<Box> hull;
        double x = 0, y = 0, count = 0;
    };
    struct GroupGapIds {
        std::size_t first = 0, second = 0;
        bool has_second = false;
    };
    using Key = std::uint64_t;
    struct IsoBridge {
        std::size_t a = 0, b = 0;
        std::vector<char> allowed;
    };
    struct StaticIndex {
        std::vector<std::array<std::vector<ExitPad>, 2>> exit_pads;
        std::unordered_map<Key, Nm> spacing_limits;
        std::vector<std::size_t> part_group;
        std::vector<std::vector<std::size_t>> group_cohesion, group_members, group_rules;
        std::vector<GroupGapIds> group_gap_ids;
        std::vector<std::optional<bool>> footprint_mirrors;
        std::vector<std::vector<std::size_t>> pad_rules, nearest_rules, face_rules, order_rules, tap_rules;
        std::vector<std::size_t> connectors, via_owners, plug_owners, fanout_subjects, mounting_holes;
        std::vector<char> has_diff_peer;
        std::vector<std::vector<std::size_t>> diff_peers;
        std::vector<std::vector<std::size_t>> part_routed_nets;
        std::vector<Nm> part_reach;
        std::vector<IsoBridge> iso_bridges;
        std::vector<char> reserve_guest;
        bool has_spacing = false;
        Nm max_court_overhang = 0;
        bool has_obstacles = false;
        bool obstacle_csr_ready = false;
        Box obstacles_bound{};
        Nm obstacle_col0 = 0, obstacle_row0 = 0, obstacle_cols = 0, obstacle_rows = 0;
        std::vector<std::uint32_t> obstacle_offsets, obstacle_indices;
        Nm base_reach = 0;
    };

    Shape shape_of(std::size_t part, const Pose& pose) const;
    const ProtoShape& proto_of(std::size_t part, Face face, Turn turn) const;
    void fill_shape_exact(std::size_t part, const Pose& pose, Shape& shape) const;
    void fill_shape(std::size_t part, const Pose& pose, Shape& shape) const;
    bool fast_self_reject(std::size_t part, const ProtoShape& proto, const Pose& pose) const;
    bool fast_rule_reject(std::size_t part, const ProtoShape& proto, const Pose& pose,
                          const std::vector<char>* moved) const;
    static bool same_shape(const Shape& a, const Shape& b);
    static bool court_bounds_overlap(const Shape& a, const Shape& b);
    std::vector<ExitPad> exit_pads_of(const Variant& variant) const;
    Nm fan_depth(Nm pitch) const;
    bool exits_clear(const Shape& subject, const Shape& other, bool same_face, bool tracks) const;
    bool held_together(std::size_t first, std::size_t second) const;
    bool fixed_together(std::size_t first, std::size_t second) const;
    bool shares_diff_pair(std::size_t first, std::size_t second) const;
    Nm net_length(std::size_t net, std::size_t moved, const Pose* pose) const;
    const std::vector<std::size_t>& routed_nets(std::size_t part) const;
    std::vector<Key> keys_of(Box box) const;
    std::vector<std::size_t> neighbours(Box box, std::size_t self, Nm extra = 0) const;
    void neighbours_into(Box box, std::size_t self, std::vector<std::size_t>& found, Nm reach, bool sorted = true) const;
    bool same_face_courts_clash(std::size_t part, const ProtoShape& proto, const Pose& pose) const;
    std::vector<std::size_t>* cell_bucket(Nm column, Nm row);
    const std::vector<std::size_t>* find_bucket(Nm column, Nm row) const;
    std::optional<Breach> self_breach(std::size_t part, const Shape& shape, const Pose& pose) const;
    std::optional<Breach> pair_breach(std::size_t first, const Shape& first_shape, Face first_face,
                                      std::size_t second, const Shape& second_shape, Face second_face,
                                      Nm guard) const;
    bool crowds(const Part& crowder, const Part& subject) const;
    bool copper_clear(const Shape& shape, Face face) const;
    Nm land_clearance(int net) const;
    Nm spacing_needed(std::size_t first, std::size_t second) const;
    bool lands_clear(const Shape& first, Face first_face, const Shape& second, Face second_face) const;
    bool group_dispersed(std::size_t group_id, std::size_t moved, const Shape* shape) const;
    Nm named_gap(const Shape& anchor, const std::vector<std::size_t>& names, const Shape& member,
                 const std::vector<std::size_t>& member_names) const;
    bool pad_gap_met(const PadGap& rule, Nm limit, const Shape& anchor, const Shape& member, Nm guard) const;
    bool nearest_met(const NearestGap& rule, std::size_t moved, const Shape* shape, const Pose* pose, Nm guard) const;
    bool tap_met(const Tap& rule, std::size_t moved, const Shape* shape, const Pose* pose) const;
    Nm tap_allowance(std::size_t mate, const Box& land, const Shape& tap, Face face) const;
    bool taps_member(std::size_t part, const Reserve& field) const;
    bool group_gap_met(std::size_t rule_index, std::size_t moved, const Shape* shape, const Pose* pose, Nm guard) const;
    GroupSummary summarise(std::size_t rule_index, bool second, std::size_t moved, const Shape* shape,
                           const Pose* pose) const;
    std::optional<double> group_distance(std::size_t rule_index, std::size_t moved, const Shape* shape,
                                         const Pose* pose) const;
    bool edge_met_gate(const Part& item, const Box& gate, const Pose& pose) const;
    bool edge_met(const Part& item, const Shape& shape, const Pose& pose) const;
    bool connectors_met(std::size_t part, const Shape& shape, const Pose& pose, std::size_t other, const Shape& other_shape,
                        Nm guard) const;
    bool plug_blocked(std::size_t owner, const Box& path, Face face, std::size_t other, const Shape& other_shape,
                      Face other_face, Nm guard) const;
    template <typename Sink>
    bool geometry_breaches(std::size_t part, const Shape& shape, const Pose& pose, Nm guard, bool owned,
                           Sink&& sink, bool sorted = true) const;
    template <typename Sink>
    bool rule_breaches(std::size_t part, const Shape& shape, const Pose& pose, Nm guard, const std::vector<char>* moved,
                       bool owned, Sink&& sink, bool sorted = true) const;
    std::optional<Violation> first_breach(std::size_t part, const Shape& shape, const Pose& pose, Nm guard,
                                          const std::vector<char>* moved) const;
    std::optional<Violation> breach_at(std::size_t part, Nm guard, const std::vector<char>* moved) const;
    bool reserves_follow(const std::vector<Move>& moves, const std::vector<char>& moved, std::vector<Box>& boxes,
                         std::vector<std::size_t>& carried) const;
    bool attempt(const std::vector<Move>& moves, std::vector<std::size_t>* blockers, bool keep,
                 const BlockerPolicy* policy = nullptr);
    void note_taps(const std::vector<Move>& moves);
    void note_taps_part(std::size_t part);
    bool owns(std::size_t reserve, std::size_t part) const;
    Nm rules_reach() const;
    bool via_blocked(const Shape& owner_shape, const Shape& guest) const;
    bool via_closes_exit(const std::vector<Point>& sites, const Shape& guest) const;
    std::vector<Move> waiting_moves(const std::vector<Move>& moves, std::vector<Move>& on_board) const;
    void carry_waiting(const std::vector<Move>& waiting);
    std::vector<Point> via_sites_at(std::size_t owner, const Pose& pose) const;
    void place(std::size_t part, const Pose& pose);
    void mark_nets_dirty(const std::vector<Move>& moves);
    void mark_nets_dirty_part(std::size_t part);
    void flush_nets() const;
    void rebind_where();
    void rebuild();
    void insert(std::size_t part);
    void remove(std::size_t part);

    const Problem& problem_;
    Board board_;
    std::vector<Box> reserve_boxes_;
    std::shared_ptr<const FieldState> field_state_;
    std::shared_ptr<const std::vector<Nm>> pad_limits_;
    std::vector<char> absent_, taps_met_before_;
    Placement placement_;
    std::shared_ptr<const StaticIndex> index_;
    std::shared_ptr<ProtoCache> proto_cache_;
    std::vector<Shape> shapes_;
    std::unordered_map<Key, std::vector<std::size_t>> cells_;
    std::vector<std::vector<std::size_t>> flat_cells_;
    Nm flat_col0_ = 0, flat_row0_ = 0, flat_cols_ = 0, flat_rows_ = 0;
    mutable std::vector<std::uint32_t> seen_obstacle_;
    mutable std::uint32_t obstacle_epoch_ = 0;
    mutable std::vector<Nm> net_lengths_;
    mutable std::vector<char> net_dirty_;
    mutable std::vector<std::size_t> dirty_net_list_;
    mutable Nm routed_ = 0, pulled_ = 0;
    Nm reach_ = 0;
    std::vector<std::uint64_t> tap_epochs_;
    std::vector<std::vector<std::vector<std::size_t>*>> where_;
    std::vector<std::array<Nm, 4>> where_range_;
    std::vector<Shape> spares_;
    std::vector<Move> scratch_moves_, scratch_waiting_;
    std::vector<Pose> scratch_before_;
    std::vector<Box> scratch_boxes_;
    std::vector<std::size_t> scratch_carried_;
    mutable std::vector<Point> scratch_points_;
    mutable std::vector<Nm> scratch_best_;
    mutable std::vector<char> scratch_used_, scratch_moved_;
    mutable std::vector<std::pair<double, double>> scratch_middles_;
    mutable std::vector<double> scratch_reach_;
    mutable std::vector<std::size_t> scratch_peers_, scratch_aux_peers_, scratch_blocker_groups_;
    mutable std::vector<std::uint32_t> seen_neighbour_;
    mutable std::uint32_t neighbour_epoch_ = 0;
    mutable Shape scratch_shape_;
    std::uint64_t epoch_ = 1, field_version_ = 1, next_field_version_ = 2;
    std::uint64_t pad_limit_version_ = 1, next_pad_limit_version_ = 2;
    bool checking_ = false;
};

bool protected_heavy_link(const Problem& problem, const PadGap& rule);

}
