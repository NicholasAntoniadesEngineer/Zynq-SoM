#pragma once

#include "schgen/route_search.hpp"

#include "schgen/route_ampacity.hpp"
#include "schgen/route_check.hpp"
#include "schgen/route_power.hpp"
#include "schgen/route_run.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace schgen::route::search_detail {

inline constexpr NamedConstant ep_vip_min_span{"ep_vip_min_span", 2.0e6, "nm", "policy",
    "minimum square exposed-pad span on a reference plane net to place a 2x2 thermal and ground via-in-pad array"};
inline constexpr NamedConstant pair_via_reversal_penalty{"pair_via_reversal_penalty", 25000000, "nm", "policy",
    "equivalent track-length penalty added when a coupled differential pair enters a transition via heading in direction d on one layer and exits in direction -d on another layer, encouraging smooth forward or 90 degree continuation out of pair vias"};
inline constexpr NamedConstant single_via_reversal_penalty{"single_via_reversal_penalty", 2.0e6, "nm", "policy",
    "equivalent track-length penalty added when a single-ended track exits a transition via in the exact 180 degree opposite direction to its entry heading, avoiding broadside cross-layer via hairpins"};
inline constexpr NamedConstant pair_via_flip_extra_turns{"pair_via_flip_extra_turns", 2, "count", "policy",
    "additional octilinear turn units charged when a coupled pair flips lane chirality across a 90 degree transition via"};
inline constexpr NamedConstant bulk_loaded_min_track{"bulk_loaded_min_track", 300000, "nm", "policy",
    "minimum non-neck trunk width for a bulk power rail carrying at least feed_anchor_amps even under narrowest retry"};
inline constexpr NamedConstant pair_pierce_cache_cap{"pair_pierce_cache_cap", 131072, "entries", "policy",
    "maximum differential-pair via-group pierce verdicts retained in the thread-local spine arena"};
inline constexpr NamedConstant pierce_cache_cap{"pierce_cache_cap", 65536, "entries", "policy",
    "maximum single and gang via pierce verdicts retained in the thread-local flat arena"};
inline constexpr NamedConstant linear_gang_max{"linear_gang_max", 3, "vias", "policy",
    "largest via-gang count laid as a 1xN line with orthogonal Nx1 alternate so it aligns with power-pour flow"};
inline constexpr NamedConstant pour_blocker_site_cap{"pour_blocker_site_cap", 12, "sites", "policy",
    "maximum copper-clear PourGuard-rejected sites sampled for foreign piercing-via blockers during find_plane_drop"};
inline constexpr NamedConstant pour_blocker_site_spacing{"pour_blocker_site_spacing", 800000, "nm", "policy",
    "minimum distance between sampled PourGuard-rejected sites in find_plane_drop"};
inline constexpr NamedConstant deferred_pour_site_cap{"deferred_pour_site_cap", 8, "sites", "policy",
    "maximum PourGuard-rejected via sites retained for deferred blocker attribution on failed soft searches"};
inline constexpr NamedConstant gang_anchor_tol{"gang_anchor_tol", 1000, "nm", "geometry",
    "distance tolerance within which minimum-distance non-zero gang offsets are treated as tied when selecting a single anchor spoke"};
inline constexpr NamedConstant fixed_hash_sample_cap{"fixed_hash_sample_cap", 64, "items", "policy",
    "maximum fixed-item count hashed exhaustively before strided content sampling validates the cached fixed-obstacle bitgrid"};
inline constexpr NamedConstant bitgrid_cache_cap{"bitgrid_cache_cap", 4, "entries", "policy",
    "LRU cache capacity for pre-rasterized pair-width, envelope, and via fixed-obstacle bitgrids"};
inline constexpr NamedConstant hv_min_inner_signal_layers{"hv_min_inner_signal_layers", 2, "layers", "policy",
    "minimum inner signal layer count required before alternating horizontal and vertical preferred-direction routing costs activate"};
inline constexpr NamedConstant hv_pref_diag_ratio{"hv_pref_diag_ratio", 2.05, "ratio", "policy",
    "step-cost multiplier applied to diagonal moves on inner signal layers with an alternating preferred routing axis"};
inline constexpr NamedConstant hv_wrong_way_ratio{"hv_wrong_way_ratio", 1.45, "ratio", "policy",
    "step-cost multiplier applied to orthogonal wrong-way moves on inner signal layers with an alternating preferred routing axis"};
inline constexpr NamedConstant hv_outer_min_inner_signal_layers{"hv_outer_min_inner_signal_layers", 4, "layers", "policy",
    "minimum inner signal layer count required to apply outer-layer transit penalty in detailed search"};
inline constexpr NamedConstant hv_outer_transit_ratio{"hv_outer_transit_ratio", 3.60, "ratio", "policy",
    "step-cost multiplier applied to component-bearing outer layers when at least four inner signal layers carry long transit routes"};
inline constexpr NamedConstant plane_drop_outer_reach_nm{"plane_drop_outer_reach_nm", 3000000, "nm", "policy",
    "maximum outer-layer surface reach for direct plane-drop vias on low-current non-reference rails when at least four inner signal layers exist so off-pour pins route via inner layers instead of surface walls"};
inline constexpr NamedConstant inner_nonbound_via_nm{"inner_nonbound_via_nm", 5000000, "nm", "policy",
    "equivalent track-length via cost for transitions between two inner signal layers on non-bound nets when alternating directional routing is active"};
inline constexpr NamedConstant fine_flat_limit{"fine_flat_limit", 12000000, "slots", "policy",
    "maximum flat-arena slot count allowed for sub-lattice fine-pitch retries before falling back to sparse search"};
inline constexpr NamedConstant soft_blocker_slot_cap{"soft_blocker_slot_cap", 4096, "slots", "policy",
    "maximum soft-blocked and soft-touched flat-arena slots retained for deferred blocker replay on failed soft searches"};
inline constexpr NamedConstant bga_escape_min_pads{"bga_escape_min_pads", 64, "pads", "policy",
    "minimum single-layer SMD pad count on a component before isotropic inner-layer BGA escape activates inside its footprint"};
inline constexpr NamedConstant bga_escape_min_axis{"bga_escape_min_axis", 6, "rows", "policy",
    "minimum distinct X and Y pad-grid coordinates required to classify a multi-pad component as a 2D area-array BGA for isotropic escape"};
inline constexpr NamedConstant bga_escape_axis_tol_nm{"bga_escape_axis_tol_nm", 150000, "nm", "policy",
    "coordinate clustering tolerance used when counting distinct X and Y rows of a candidate BGA pad array"};
inline constexpr NamedConstant bga_escape_margin_nm{"bga_escape_margin_nm", 1000000, "nm", "policy",
    "outward expansion around a detected BGA pad array where inner signal layers allow isotropic orthogonal escape before H/V transit bias applies"};
[[maybe_unused]] inline constexpr std::array route_search_local_registry{
    ep_vip_min_span, pair_via_reversal_penalty, single_via_reversal_penalty, pair_via_flip_extra_turns,
    bulk_loaded_min_track, pair_pierce_cache_cap, pierce_cache_cap, linear_gang_max,
    pour_blocker_site_cap, pour_blocker_site_spacing, deferred_pour_site_cap, gang_anchor_tol,
    fixed_hash_sample_cap, bitgrid_cache_cap, hv_min_inner_signal_layers, hv_pref_diag_ratio,
    hv_wrong_way_ratio, hv_outer_min_inner_signal_layers, hv_outer_transit_ratio,
    plane_drop_outer_reach_nm, inner_nonbound_via_nm, fine_flat_limit, soft_blocker_slot_cap,
    bga_escape_min_pads, bga_escape_min_axis, bga_escape_axis_tol_nm, bga_escape_margin_nm};

inline constexpr int directions = 8;
inline constexpr int undirected = 8;
inline constexpr std::array<int, directions> step_x{1, 1, 0, -1, -1, -1, 0, 1};
inline constexpr std::array<int, directions> step_y{0, 1, 1, 1, 0, -1, -1, -1};
inline constexpr std::int64_t straight = 1000;
inline constexpr std::int64_t diagonal = 1414;
inline constexpr int sharpest = 2;
inline constexpr std::int64_t greed_base = 100;
inline constexpr Nm neck_step = 1000;
inline constexpr Nm lane_cell = 1000000;

inline constexpr std::uint8_t flag_start = 1;
inline constexpr std::uint8_t flag_closed = 2;
inline constexpr std::uint8_t flag_jumped = static_cast<std::uint8_t>(std::uint8_t{1} << 2);
inline constexpr std::uint8_t flag_drilled = static_cast<std::uint8_t>(std::uint8_t{1} << (2 + 1));
inline constexpr std::uint8_t flag_flipped = static_cast<std::uint8_t>(std::uint8_t{1} << (2 + 2));
inline constexpr std::uint8_t flag_bent = static_cast<std::uint8_t>(flag_flipped << 1);

inline constexpr std::uint8_t val_free = 1;
inline constexpr std::uint8_t val_soft = 2;
inline constexpr std::uint8_t val_tight_dam = static_cast<std::uint8_t>(std::uint8_t{1} << 2);
inline constexpr std::uint8_t val_alt_tested = static_cast<std::uint8_t>(std::uint8_t{1} << (2 + 1));
inline constexpr std::uint8_t val_alt_free = static_cast<std::uint8_t>(std::uint8_t{1} << (2 + 2));
inline constexpr std::uint8_t val_alt_soft = static_cast<std::uint8_t>(std::uint8_t{1} << (2 + 2 + 1));
inline constexpr std::uint8_t val_alt_tight_dam = static_cast<std::uint8_t>(std::uint8_t{1} << (2 + 2 + 2));

inline constexpr std::uint8_t gate_goal = 1;
inline constexpr std::uint8_t gate_start = 2;
inline constexpr std::uint8_t gate_end = static_cast<std::uint8_t>(std::uint8_t{1} << 2);

struct ViaTurn {
    int delta = 0;
    bool flip = false;
};

inline constexpr std::array via_turns{
    ViaTurn{0, false}, ViaTurn{1, false}, ViaTurn{-1, false},
    ViaTurn{2, false}, ViaTurn{-2, false}, ViaTurn{2, true}, ViaTurn{-2, true}
};

struct Cell {
    std::int64_t column = 0, row = 0;
    std::size_t layer = 0;
};

struct TraceStep {
    Cell cell;
    int heading = undirected;
    bool jumped = false;
    Point hub{};
    bool flipped = false;
};

struct SoftSpan {
    std::uint32_t offset = 0;
    std::uint32_t length = 0;
};

struct SoftNetEntry {
    std::int64_t toll = 0;
    std::int32_t net = no_net;
};

struct LeftLaneKey {
    std::size_t stub = 0;
    std::size_t layer = 0;
    Nm x = 0, y = 0;
    int net = no_net;
    bool operator==(const LeftLaneKey& other) const {
        return stub == other.stub && layer == other.layer && x == other.x && y == other.y && net == other.net;
    }
};

struct LeftLaneHash {
    std::size_t operator()(const LeftLaneKey& key) const {
        const std::uint64_t mix = static_cast<std::uint64_t>(constants::spine_hash_mix.value);
        const unsigned shift = static_cast<unsigned>(constants::spine_hash_shift.value);
        std::uint64_t h = static_cast<std::uint64_t>(key.stub) * mix ^ (static_cast<std::uint64_t>(key.layer) * (mix + 1u));
        h ^= (static_cast<std::uint64_t>(key.x) * (mix + 2u)) ^ (static_cast<std::uint64_t>(key.y) * mix);
        h ^= static_cast<std::uint64_t>(key.net) * (mix + 1u);
        h ^= h >> shift;
        return static_cast<std::size_t>(h);
    }
};

struct FlatVisit {
    static constexpr std::uint32_t parent_mask = (std::uint32_t{1} << 26) - 1;
    static constexpr unsigned heading_shift = 26;
    static constexpr std::uint32_t heading_mask = 0xFu;
    static constexpr unsigned flags_shift = 30;
    std::int64_t cost = 0;
    std::uint32_t stamp = 0;
    std::uint32_t meta = static_cast<std::uint32_t>(undirected) << heading_shift;

    static std::uint32_t pack_meta(std::uint32_t parent, std::uint8_t heading, std::uint8_t flags) {
        return (parent & parent_mask) |
               ((static_cast<std::uint32_t>(heading) & heading_mask) << heading_shift) |
               (static_cast<std::uint32_t>(flags) << flags_shift);
    }
    std::uint32_t parent() const { return meta & parent_mask; }
    std::uint8_t heading() const { return static_cast<std::uint8_t>((meta >> heading_shift) & heading_mask); }
    std::uint8_t flags() const { return static_cast<std::uint8_t>(meta >> flags_shift); }
    bool is_start() const { return (meta & (std::uint32_t{flag_start} << flags_shift)) != 0; }
    bool is_closed() const { return (meta & (std::uint32_t{flag_closed} << flags_shift)) != 0; }
    void mark_closed() { meta |= (std::uint32_t{flag_closed} << flags_shift); }
};

struct FlatOpen {
    static constexpr unsigned slot_bits = 25;
    static constexpr std::uint32_t max_slot = (std::uint32_t{1} << slot_bits) - 1;
    static constexpr std::uint64_t event_bit = std::uint64_t{1} << slot_bits;
    static constexpr unsigned order_shift = slot_bits + 1;
    static constexpr unsigned serial_shift = order_shift + 6;
    static constexpr std::uint32_t max_order = 63;

    std::int64_t estimate = 0;
    std::uint64_t meta = 0;

    static FlatOpen make_slot(std::int64_t est, std::uint32_t ser, std::uint32_t slot, std::uint32_t order = 0) {
        return {est, (static_cast<std::uint64_t>(ser) << serial_shift) |
                     (static_cast<std::uint64_t>(order) << order_shift) |
                     static_cast<std::uint64_t>(slot)};
    }
    static FlatOpen make_event(std::int64_t est, std::uint32_t ser, std::uint32_t event) {
        return {est, (static_cast<std::uint64_t>(ser) << serial_shift) | event_bit | static_cast<std::uint64_t>(event)};
    }
    bool is_event() const { return (meta & event_bit) != 0; }
    std::uint32_t slot() const { return static_cast<std::uint32_t>(meta & max_slot); }
    std::uint32_t event() const { return static_cast<std::uint32_t>(meta & max_slot); }
    bool operator>(const FlatOpen& other) const {
        if (estimate != other.estimate) return estimate > other.estimate;
        return (meta >> order_shift) > (other.meta >> order_shift);
    }
};

struct FlatPending {
    static constexpr std::uint32_t done_bit = std::uint32_t{1} << 31;
    std::int64_t cost = 0;
    std::uint32_t slot_done = 0;
    std::uint32_t serial = 0;

    bool done() const { return (slot_done & done_bit) != 0; }
    std::uint32_t slot() const { return slot_done & ~done_bit; }
    void mark_done() { slot_done |= done_bit; }
};

static_assert(sizeof(FlatVisit) == 16);
static_assert(sizeof(FlatOpen) == 16);
static_assert(sizeof(FlatPending) == 16);
static_assert(sizeof(SoftSpan) == 8);
static_assert(sizeof(SoftNetEntry) == 16);

struct PierceKey {
    std::size_t first = 0, last = 0, count = 1;
    Nm radius = 0, drill = 0, x = 0, y = 0;
    int plane_net = no_net;
    std::uint8_t orient = 0;
    bool operator==(const PierceKey& other) const {
        return first == other.first && last == other.last && count == other.count && radius == other.radius &&
               drill == other.drill && x == other.x && y == other.y && plane_net == other.plane_net && orient == other.orient;
    }
};

struct PierceHash {
    std::size_t operator()(const PierceKey& key) const {
        const std::uint64_t mix = static_cast<std::uint64_t>(constants::spine_hash_mix.value);
        const unsigned shift = static_cast<unsigned>(constants::spine_hash_shift.value);
        std::uint64_t h = static_cast<std::uint64_t>(key.x) * mix ^ (static_cast<std::uint64_t>(key.y) * (mix + 2u));
        h ^= (static_cast<std::uint64_t>(key.first) * mix) ^ (static_cast<std::uint64_t>(key.last) << (shift / 2u));
        h ^= static_cast<std::uint64_t>(key.count) * (mix + 1u);
        h ^= static_cast<std::uint64_t>(key.radius) ^ (static_cast<std::uint64_t>(key.drill) * mix);
        h ^= static_cast<std::uint64_t>(key.plane_net) * mix;
        h ^= static_cast<std::uint64_t>(key.orient) * (mix + 2u);
        h ^= h >> shift;
        return static_cast<std::size_t>(h);
    }
};

struct FixedNetRect {
    std::size_t first = 0, last = 0;
    std::int64_t c0 = 0, c1 = 0, r0 = 0, r1 = 0;
};

struct FixedBitgrid {
    const World* world = nullptr;
    std::uint64_t world_uid = 0;
    const Board* board = nullptr;
    const PlaneGrid* plane0 = nullptr;
    const Item* fixed_data = nullptr;
    const Net* nets_data = nullptr;
    const Layer* layers_data = nullptr;
    std::size_t fixed_count = 0, net_count = 0, layer_count = 0, iso_count = 0;
    Box outline{};
    Nm pitch = 0, edge_clearance = 0, hole_clearance = 0, hole_spacing = 0, min_half = 0, min_clearance = 0, probe_drill = 0;
    std::size_t via_low = 0, via_high = 0;
    bool is_via = false;
    bool include_all_keepouts = false;
    std::uint64_t content_hash = 0;
    bool valid = false;
    std::size_t cols = 0, rows = 0, xy_size = 0;
    std::vector<std::int32_t> layer_to_plane;
    std::vector<std::uint64_t> bits;
    std::vector<std::vector<FixedNetRect>> net_rects;
};

struct TargetCellBox {
    std::int64_t c_lo = 0, c_hi = 0, r_lo = 0, r_hi = 0;
};

struct FlatArena {
    std::uint32_t visit_stamp = 0, legal_stamp = 0, drill_stamp = 0, goal_stamp = 0, est_stamp = 0, under_stamp = 0, xtalk_stamp = 0, settle_stamp = 0;
    std::vector<FlatVisit> visits;
    std::vector<std::uint32_t> visit_written;
    std::vector<std::uint32_t> legal_gen, drill_gen, goal_gen, est_gen, under_gen, xtalk_gen, settle_gen;
    std::vector<std::uint8_t> legal_val, drill_val;
    std::vector<std::int64_t> est_val;
    std::vector<std::int32_t> under_val;
    std::vector<XtalkMask> xtalk_val;
    std::vector<SoftSpan> soft_slot_span, soft_drill_span, soft_drill_alt_span;
    std::vector<std::size_t> soft_pool;
    std::vector<SoftNetEntry> soft_net_pool;
    std::vector<FlatOpen> heap;
    std::vector<FlatPending> pending;
    std::vector<std::size_t> scratch, scratch2, found_scratch;
    std::vector<int> entered_scratch;
    std::vector<std::pair<Cell, std::uint32_t>> dest_cells;
    std::vector<Cell> goal_scratch, start_scratch;
    std::vector<std::uint32_t> chain_scratch;
    std::vector<TraceStep> steps_scratch;
    std::vector<char> way_mask, corridor_mask, layer_scratch;
    FixedBitgrid fixed_grid;
    std::vector<std::uint64_t> exempt_bits;
    std::vector<std::size_t> exempt_dirty;
    std::vector<std::uint32_t> fixed_hit_slots;
    std::vector<std::uint32_t> soft_blocked_slots, soft_touched_slots;
    std::vector<std::size_t> deferred_hard_blockers;
    std::vector<std::int32_t> guide_col, guide_row;
    std::vector<std::int32_t> plane_col, plane_row;
    std::vector<std::uint32_t> hist_col, hist_row;
    std::uint32_t via_blocker_stamp = 0;
    std::vector<std::uint32_t> via_blocker_gen;
    std::vector<TargetCellBox> target_boxes;
    std::uint64_t left_world_uid = 0;
    std::size_t left_state_epoch = 0;
    std::unordered_map<LeftLaneKey, bool, LeftLaneHash> left_map;
    const World* pierce_world = nullptr;
    const Board* pierce_board = nullptr;
    const PlaneGrid* pierce_plane = nullptr;
    std::size_t pierce_hole_changes = 0;
    int pierce_net = no_net;
    std::unordered_map<PierceKey, bool, PierceHash> pierce_cache;
};

struct SpineNode {
    std::uint64_t key = 0;
    std::int64_t cost = 0;
    std::int64_t straight_steps = 0;
    std::int64_t since_via = 0;
    std::uint64_t written = 0;
    std::uint32_t parent = 0;
    std::uint32_t slot = 0;
    std::uint32_t hub_slot = 0;
    Point first_drill{};
    Point second_drill{};
    std::int8_t side = 0;
    std::uint8_t heading = static_cast<std::uint8_t>(undirected);
    std::uint8_t flags = 0;
};

struct SpineBucket {
    std::uint64_t key = 0;
    std::uint32_t stamp = 0;
    std::uint32_t node = 0;
};

struct SpineOpen {
    std::int64_t estimate = 0;
    std::uint64_t serial = 0;
    std::uint32_t node = 0;
    std::uint32_t order = 0;
    std::size_t event = 0;
    bool operator>(const SpineOpen& other) const {
        if (estimate != other.estimate) return estimate > other.estimate;
        return serial != other.serial ? serial > other.serial : order > other.order;
    }
};

struct SpinePending {
    std::uint32_t node = 0;
    std::uint32_t hub_xy = 0;
    std::uint32_t hub_slot = 0;
    std::uint64_t serial = 0;
};

struct SpineViaPointKey {
    Nm x = 0, y = 0;
    std::int64_t which = 0;
    bool operator==(const SpineViaPointKey& other) const {
        return x == other.x && y == other.y && which == other.which;
    }
};

struct SpineViaPointHash {
    std::size_t operator()(const SpineViaPointKey& key) const {
        return std::hash<std::string_view>{}(std::string_view(reinterpret_cast<const char*>(&key), sizeof(key)));
    }
};

struct ViaSig {
    Nm x = 0, y = 0, radius = 0, drill = 0;
    std::size_t first = 0, last = 0;
    int plane_net = no_net;
    bool operator<(const ViaSig& other) const {
        return std::tie(x, y, radius, drill, first, last, plane_net) <
               std::tie(other.x, other.y, other.radius, other.drill, other.first, other.last, other.plane_net);
    }
    bool operator==(const ViaSig& other) const {
        return x == other.x && y == other.y && radius == other.radius && drill == other.drill &&
               first == other.first && last == other.last && plane_net == other.plane_net;
    }
};

struct PairPierceKey {
    ViaSig a;
    ViaSig b;
    bool operator==(const PairPierceKey& other) const { return a == other.a && b == other.b; }
};

struct PairPierceHash {
    std::size_t operator()(const PairPierceKey& key) const {
        const std::uint64_t mix = static_cast<std::uint64_t>(constants::spine_hash_mix.value);
        const unsigned shift = static_cast<unsigned>(constants::spine_hash_shift.value);
        const auto hash_sig = [&](const ViaSig& sig) -> std::uint64_t {
            std::uint64_t h = static_cast<std::uint64_t>(sig.x) * mix ^ (static_cast<std::uint64_t>(sig.y) * (mix + 2u));
            h ^= static_cast<std::uint64_t>(sig.radius) ^ (static_cast<std::uint64_t>(sig.drill) * (mix + 1u));
            h ^= (static_cast<std::uint64_t>(sig.first) * mix) ^ (static_cast<std::uint64_t>(sig.last) << (shift / 2u));
            h ^= static_cast<std::uint64_t>(sig.plane_net) * mix;
            return h ^ (h >> shift);
        };
        const std::uint64_t h = hash_sig(key.a) ^ (hash_sig(key.b) * mix + 1u);
        return static_cast<std::size_t>(h ^ (h >> shift));
    }
};

struct FlatSpineArena {
    std::uint32_t table_stamp = 0, legal_stamp = 0, paired_stamp = 0, corner_stamp = 0, drill_stamp = 0, pdrill_stamp = 0, pending_stamp = 0, gate_stamp = 0, under_stamp = 0, xtalk_stamp = 0;
    std::vector<SpineBucket> buckets;
    std::vector<SpineNode> nodes;
    std::vector<SpineOpen> heap;
    std::vector<SpinePending> pending;
    std::unordered_map<SpineViaPointKey, std::uint8_t, SpineViaPointHash> via_point_cache;
    const World* pair_pierce_world = nullptr;
    const Board* pair_pierce_board = nullptr;
    const PlaneGrid* pair_pierce_plane = nullptr;
    std::size_t pair_pierce_hole_changes = 0;
    int pair_pierce_net = no_net;
    int pair_pierce_partner = no_net;
    std::unordered_map<PairPierceKey, bool, PairPierceHash> pair_pierce_cache;
    std::vector<std::uint32_t> legal_gen, paired_gen, corner_gen, drill_gen, pdrill_gen, pending_gen, gate_gen, under_gen, xtalk_gen;
    std::vector<std::uint8_t> legal_val, drill_val, gate_val;
    std::vector<std::uint16_t> paired_known, paired_ok, pdrill_known, pdrill_ok, pending_mask;
    std::vector<std::uint64_t> corner_known, corner_ok;
    std::vector<std::int32_t> under_val;
    std::vector<XtalkMask> xtalk_val;
    std::vector<std::size_t> scratch;
    std::vector<char> way_mask;
    std::vector<std::uint8_t> dest_hub_open;
    std::vector<std::int64_t> dest_ref_toll;
    static constexpr std::size_t bitgrid_slots = static_cast<std::size_t>(bitgrid_cache_cap.value);
    std::array<FixedBitgrid, bitgrid_slots> pair_fixed_cache;
    std::array<FixedBitgrid, bitgrid_slots> env_fixed_cache;
    std::array<FixedBitgrid, bitgrid_slots> via_fixed_cache;
    std::array<std::uint64_t, bitgrid_slots> pair_fixed_lru{};
    std::array<std::uint64_t, bitgrid_slots> env_fixed_lru{};
    std::array<std::uint64_t, bitgrid_slots> via_fixed_lru{};
    std::uint64_t pair_fixed_tick = 0;
    std::uint64_t env_fixed_tick = 0;
    std::uint64_t via_fixed_tick = 0;
};

extern thread_local FlatArena flat_arena;
extern thread_local FlatSpineArena spine_arena;

struct SiteKey {
    Nm x = 0, y = 0;
    bool operator==(const SiteKey& other) const { return x == other.x && y == other.y; }
};

struct SiteKeyHash {
    std::size_t operator()(const SiteKey& key) const {
        return std::hash<std::string_view>{}(std::string_view(reinterpret_cast<const char*>(&key), sizeof(key)));
    }
};

using Key = std::uint64_t;

struct Visit {
    std::int64_t cost = 0;
    Key parent = 0;
    Cell cell;
    int heading = undirected;
    bool start = false, closed = false;
    int side = 0;
    Cell hub;
    bool jumped = false;
    std::int64_t straight_steps = 0;
    bool drilled = false;
    Point first_drill, second_drill;
    std::uint64_t written = 0;
    std::int64_t since_via = 0;
    bool flipped = false;
};

struct Open {
    std::int64_t estimate = 0;
    std::uint64_t serial = 0;
    Key key = 0;
    std::uint32_t order = 0;
    std::size_t event = 0;
    bool operator>(const Open& other) const {
        if (estimate != other.estimate) return estimate > other.estimate;
        return serial != other.serial ? serial > other.serial : order > other.order;
    }
};

struct Pending {
    Visit here;
    Key key = 0;
    std::uint64_t serial = 0;
    bool done = false;
};

struct FlatGrid {
    std::int64_t min_col = 0, max_col = 0, min_row = 0, max_row = 0;
    std::size_t cols = 0, rows = 0, xy_size = 0, total_slots = 0;
    std::vector<std::int32_t> layer_to_slot;
    std::vector<std::size_t> slot_to_layer;

    bool in_bounds(std::int64_t column, std::int64_t row) const {
        return column >= min_col && column <= max_col && row >= min_row && row <= max_row;
    }
    std::uint32_t xy_of(std::int64_t column, std::int64_t row) const {
        return static_cast<std::uint32_t>(static_cast<std::size_t>(row - min_row) * cols + static_cast<std::size_t>(column - min_col));
    }
    std::uint32_t slot_of(std::size_t layer, std::uint32_t xy) const {
        return static_cast<std::uint32_t>(static_cast<std::size_t>(layer_to_slot[layer]) * xy_size + static_cast<std::size_t>(xy));
    }
    Cell decode_with_xy(std::uint32_t slot, std::uint32_t& xy_out) const {
        const std::uint32_t xy32 = static_cast<std::uint32_t>(xy_size);
        const std::uint32_t cols32 = static_cast<std::uint32_t>(cols);
        const std::uint32_t ls = slot / xy32;
        const std::uint32_t xy = slot - ls * xy32;
        xy_out = xy;
        const std::uint32_t r = xy / cols32;
        const std::uint32_t c = xy - r * cols32;
        return Cell{min_col + static_cast<std::int64_t>(c), min_row + static_cast<std::int64_t>(r), slot_to_layer[ls]};
    }
    Cell decode(std::uint32_t slot) const {
        std::uint32_t xy = 0;
        return decode_with_xy(slot, xy);
    }
    bool finalize_bounds(const Board& board, const Box& window, Nm pitch, const std::vector<Cell>& a, const std::vector<Cell>& b, std::uint64_t limit);
};

template <typename T> void heap4_push(std::vector<T>& heap, const T& item) {
    constexpr std::size_t arity = static_cast<std::size_t>(constants::heap_arity.value);
    std::size_t i = heap.size();
    heap.emplace_back();
    T* const data = heap.data();
    while (i > 0) {
        const std::size_t p = (i - 1) / arity;
        if (!(data[p] > item)) break;
        data[i] = data[p];
        i = p;
    }
    data[i] = item;
}

template <typename T> T heap4_pop(std::vector<T>& heap) {
    constexpr std::size_t arity = static_cast<std::size_t>(constants::heap_arity.value);
    T* const data = heap.data();
    const T top = data[0];
    const T last = data[heap.size() - 1];
    heap.pop_back();
    const std::size_t n = heap.size();
    if (n > 0) {
        std::size_t i = 0;
        for (;;) {
            const std::size_t first = i * arity + 1;
            if (first >= n) break;
            std::size_t best = first;
            if constexpr (arity == 4) {
                if (first + 3 < n) {
                    const std::size_t c0 = data[first] > data[first + 1] ? first + 1 : first;
                    const std::size_t c1 = data[first + 2] > data[first + 3] ? first + 3 : first + 2;
                    best = data[c0] > data[c1] ? c1 : c0;
                } else {
                    for (std::size_t c = first + 1; c < n; ++c)
                        if (data[best] > data[c]) best = c;
                }
            } else {
                const std::size_t end = std::min(n, first + arity);
                for (std::size_t c = first + 1; c < end; ++c)
                    if (data[best] > data[c]) best = c;
            }
            data[i] = data[best];
            i = best;
        }
        while (i > 0) {
            const std::size_t p = (i - 1) / arity;
            if (!(data[p] > last)) break;
            data[i] = data[p];
            i = p;
        }
        data[i] = last;
    }
    return top;
}

std::uint32_t bump_buckets(std::uint32_t& stamp, std::vector<SpineBucket>& buckets, std::size_t needed);
std::uint32_t bump_gen(std::uint32_t& stamp, std::vector<std::uint32_t>& gen, std::size_t needed);
std::uint32_t bump_visits(std::uint32_t& stamp, std::vector<FlatVisit>& visits, std::size_t needed);
std::int64_t floor_div(Nm num, Nm den);
const std::vector<std::pair<Nm, Nm>>& ring_offsets(Nm ring);
Key cell_key(const Cell& cell);
Key posed_key(const Cell& cell, int heading, int side);
Point beside(Point at, int heading, double by);
Key state_key(const Cell& cell, int side, int turned);
int heading_of(Point from, Point to);
Box grown_within(Box box, Nm by, const Box& limit);
bool covers(const Box& a, const Box& b);

bool large_pad_vip_clear(const World& world, const Item& drilled);
Nm fab_track_floor(const Board& board, const NetClass& entry);
bool is_wide_power_net(const Board& board, const SearchSetup& setup, int net);
Nm neck_floor_for(const Board& board, const SearchSetup& setup, int net, Nm pad_least);
bool net_carries_plane(const Board& board, int net);
std::unordered_map<PierceKey, bool, PierceHash>& ensure_flat_pierce_cache(const World& world, int effective_net);
bool world_pierces_safely_cached(const World& world, const Item& probe, int effective_net, int probe_plane_net);
const FixedBitgrid& ensure_fixed_bitgrid(const World& world, Nm pitch);
const FixedBitgrid& ensure_pair_fixed_bitgrid(const World& world, Nm pitch, Nm spine_r, Nm pair_cl);
const FixedBitgrid& ensure_env_fixed_bitgrid(const World& world, Nm pitch, Nm env_r, Nm eff_env_cl);
const FixedBitgrid& ensure_via_fixed_bitgrid(const World& world, Nm pitch, Nm via_r, Nm via_drill, Nm pair_cl,
                                             std::size_t low, std::size_t high);
void rasterize_item_into_bitgrid(FixedBitgrid& fg, const Board& board, const Item& item, bool record_rects);
void append_unique_id(std::vector<std::size_t>& dst, std::size_t id);
void append_unique_probe(std::vector<Item>& dst, const Item& probe, std::size_t cap = std::numeric_limits<std::size_t>::max());
void carry_pour_blockers(const SearchSetup& setup, const SearchResult& from, SearchResult& to);

class Search {
public:
    Search(const World& world, const SearchSetup& setup, int net, bool guarded);

    void neck_at(const Item& pad);
    Nm loaded_trunk_floor(std::size_t layer) const;
    Nm floor_at(std::size_t layer, Nm least) const;
    bool shunned(const Item& probe) const;
    void index_lanes();
    Item own(Item item) const;
    bool left(const Lane& lane) const;
    void stay_flat() { flat_ = true; }
    void allow_outer_transit();
    void index_stubs(const std::vector<std::size_t>& sources);
    bool stub_blocks_heading(const Cell& cell, int heading) const;
    bool in_sight(int net, Point from, Point to, std::size_t layer) const;
    bool in_lane(const Item& drilled) const;
    void toll_ends(Point from, Point to);
    void swing_within(Nm reach) { swing_ = reach; }
    void gate_headings(int start, int end, std::unordered_set<Key> starts, std::unordered_set<Key> ends);
    int turned_at(const Cell& cell, int heading) const;
    std::int64_t end_toll(const Cell& cell, Point anchor) const;
    void orient(Point near_axis, Point far_axis);
    static int facing(int heading, Point axis);
    void as_spine(const PairShape& shape);
    Nm half_at(const Cell& cell) const;
    bool barred(const Cell& cell) const;
    bool barred_at(Point at, std::size_t layer, Nm extra = 0) const;
    Point point(const Cell& cell) const { return {board_.outline.x0 + cell.column * setup_.pitch, board_.outline.y0 + cell.row * setup_.pitch}; }
    std::vector<Cell> cells_on(const Item& item) const;

    int under(const Cell& cell);
    bool parts_core(const Cell& from, const Cell& to, int before, int after, bool check_box) const;
    bool parts(const Cell& from, const Cell& to);
    std::uint8_t evaluate_open_probe(const Cell& cell, std::vector<std::size_t>& scratch, std::vector<std::size_t>* soft_out) const;
    bool open_cell(const Cell& cell);
    bool guarded_step_clear(const Cell& from, const Cell& to) const;
    bool pair_clear_probes(const Cell& cell, int heading, int side) const;
    bool pair_clear(const Cell& cell, int heading, int side);
    bool corner_clear_probes(const Cell& cell, int from, int to, int side) const;
    bool corner_clear(const Cell& cell, int from, int to, int side);
    bool clear_of_drills_at(const Cell& cell, int heading, int side, Point first_drill, Point second_drill) const;
    bool clear_of_drills(const Cell& cell, int heading, int side, const Visit& from) const;
    bool bound_segment_clear(Point from, Point to, std::size_t layer) const;
    bool via_point_fits(Point pt, int which) const;
    bool pair_drills(const Cell& hub, int heading, int side);

    bool is_firm(std::size_t id) const {
        if (id < firm_base_) return false;
        const std::size_t off = id - firm_base_;
        constexpr std::size_t word_bits = std::numeric_limits<std::uint64_t>::digits;
        return off < firm_bit_len_ && ((firm_bits_[off / word_bits] >> (off % word_bits)) & 1u) != 0;
    }
    bool soft(const std::vector<std::size_t>& found) const;
    std::int64_t toll(const std::vector<std::size_t>& ids, const std::vector<std::size_t>* held) const;
    std::int64_t crossing(const Cell& from, const Cell& cell, std::int64_t step_len = straight) const;
    std::int64_t drilling(const Cell& cell, bool alt = false) const;
    std::int64_t stray(const Cell& cell, std::int64_t length) const;
    std::int64_t hist_step(const Cell& cell, std::int64_t length) const;
    std::int64_t hist_via(const Cell& cell) const;
    std::int64_t ref_mismatch_toll(std::size_t from_layer, std::size_t to_layer, Point at) const;
    static std::int64_t xtalk_cost(XtalkMask mask, int heading, std::int64_t length);
    std::int64_t xtalk_step(const Cell& cell, int heading, std::int64_t length);
    bool arriving_ok(const Cell& cell, int heading, bool gated_end) const;
    bool start_heading_allowed(const Cell& cell, int heading, bool gated_start) const;

    Item drill_probe(const Cell& cell) const;
    bool gang_shape_clear(std::size_t layer, const Shape& shape) const;
    bool gang_side_clear(const Cell& side, bool alt = false) const;
    bool use_alt_gang(const Cell& from_cell, const Cell& to_cell);
    void emit_gang(Path& path, const Cell& from_cell, const Cell& to_cell, std::optional<Point> prev_pt = std::nullopt, std::optional<Point> next_pt = std::nullopt);
    bool exact_gang() const { return spine_via_ == 0 && !gang_.empty(); }
    const std::vector<Item>& gang_vias_at(Point hub, bool alt = false) const;
    bool spurned_hub(Point hub, Nm radius) const;
    bool off_plane_at(const Item& probe, Point center) const;
    bool drill_room(const Item& probe) const;
    bool gang_room(Point hub, const std::vector<Item>& vias) const;
    std::optional<Point> vip_hub_for(std::size_t layer, Point at) const;
    std::optional<Point> vip_hub_at(const Cell& cell) const;
    Point via_hub_for(const Cell& cell) const;
    bool in_same_vip_pad(std::size_t layer, Point pt, Point hub) const;
    bool is_inner_signal(std::size_t layer) const;
    std::int64_t via_cost_between(std::size_t from_layer, std::size_t to_layer) const;
    std::int64_t min_via_cost_from(std::size_t from_layer) const;
    bool can_defer_via(const Cell& cell) const;
    bool gang_has_mask_dam(const std::vector<Item>& vias, Nm dam) const;
    bool gang_large_pad_vip_ok(const std::vector<Item>& vias) const;
    void drill_conflicts_into(const Item& probe, std::vector<std::size_t>& found) const;
    bool collect_gang_conflicts(const std::vector<Item>& vias, std::vector<std::size_t>& found) const;
    void record_deferred_via_blocker(Point hub, const Item& probe, bool gang, bool alt, const std::vector<std::size_t>& found) const;
    std::uint8_t evaluate_gang_orient(Point hub, bool alt, std::vector<std::size_t>& found);
    std::uint8_t evaluate_via_cell(const Cell& cell, std::vector<std::size_t>& found);
    bool note_via_probe(const Cell& cell, std::vector<std::size_t>& found, bool& clashes, const std::vector<Item>*& vias, Item& probe, bool& alt) const;
    bool via_fits(const Cell& cell, bool alt = false);
    std::int64_t dam_toll(const Cell& cell, bool alt = false) const;
    std::optional<std::pair<std::size_t, std::size_t>> span() const;

    template <typename Goal, typename Estimate>
    std::optional<Path> run(const std::vector<Cell>& starts, const Goal& goal, const Estimate& estimate);

    std::vector<std::size_t> track_conflicts(const Cell& cell) const;
    Path build_path_from_steps(const std::vector<TraceStep>& steps);
    Path trace(Key end);

    bool can_run_flat(const std::vector<Cell>& starts, const std::vector<Cell>& goal_cells, FlatGrid& grid) const;
    std::optional<Path> run_flat_grid(FlatGrid grid, const std::vector<Cell>& starts, const std::vector<Cell>& goal_cells, const std::vector<Box>& targets,
                                      const std::vector<double>& field, bool strict_corridor, std::size_t budget_limit);
    std::optional<Path> run_flat(const std::vector<Cell>& starts, const std::vector<Cell>& goal_cells, const std::vector<Box>& targets,
                                 const std::vector<double>& field, bool strict_corridor, std::size_t budget_limit);

    bool can_run_spine_flat(const std::vector<Cell>& starts, const std::vector<Cell>& ends, FlatGrid& grid) const;
    std::optional<Path> run_spine_flat(const std::vector<Cell>& starts, const std::vector<Cell>& ends);

    void set_window(const Box& window);
    SearchResult result(std::optional<Path> path) const;
    bool exhausted() const { return exhausted_; }
    Nm width() const { return 2 * half_; }
    const Box& outline() const { return board_.outline; }

    bool plane_carried(int net) const;
    std::unordered_map<PierceKey, bool, PierceHash>& ensure_pierce_cache() const;
    bool pierces_safely_cached(const Item& probe) const;
    bool gang_pierces_safely_cached(Point hub, const std::vector<Item>& vias, bool alt = false) const;
    bool pair_pierces_safely_cached(const Item& first_via, const Item& second_via) const;

    struct OwnVipPad {
        Point centre{};
        Shape shape{};
        Box bound{};
        std::size_t layer = 0;
    };
    struct StubDir {
        Nm dx = 0, dy = 0;
        bool interior = false;
        bool ambiguous = false;
    };
    struct Neck {
        Box bound;
        Nm half = 0, least = 0;
        std::size_t first = 0, last = 0;
    };
    struct DeferredViaBlocker {
        Point hub{};
        Item probe{};
        bool gang = false;
        bool alt = false;
        std::vector<std::size_t> ids;
    };

    std::optional<Path> run_sparse_loop(const std::vector<Cell>& starts, const std::function<bool(const Cell&)>& goal,
                                        const std::function<std::int64_t(const Cell&)>& estimate);

private:
    void init_gang(const Net& net_entry, const NetClass& entry);
    void init_vip_pads(const NetClass& entry);
    void init_dir_costs();
    void init_splits_and_costs(const NetClass& entry, bool guarded);
    void record_stub_endpoints(std::size_t sid, const Item& stub, const std::vector<Cell>& cells, const std::unordered_set<Key>& non_tip_cells, std::unordered_set<Key>& tip_keys);
    void record_stub_interior(std::size_t sid, const Item& stub, const std::vector<Cell>& cells, const std::unordered_set<Key>& non_tip_cells, const std::unordered_set<Key>& tip_keys);
    void emit_gang_side(Path& path, Point hub, const std::vector<Point>& offsets, const Cell& side, std::optional<Point> adj_pt);
    void push_gang_spoke(Path& path, Point hub, std::size_t layer, Point target, Nm r);

    const World& world_;
    const SearchSetup& setup_;
    int net_;
    const Board& board_;
    const std::vector<std::uint32_t>* way_ = nullptr;
    Nm half_ = 0, sag_ = 0, raw_sag_ = 0, spine_half_ = 0, spine_via_ = 0, spine_drill_ = 0, spine_run_ = 0, gang_reach_ = 0, gang_drill_ = 0, gang_via_half_ = 0, narrow_reach_ = 0;
    std::vector<Point> gang_, gang_alt_;
    mutable std::vector<Item> gang_vias_scratch_, gang_vias_scratch_alt_;
    std::int64_t least_run_ = 0;
    Nm pair_offset_ = 0, pair_half_ = 0, pair_apart_ = 0, pair_sag_ = 0, pair_keep_ = 0, swing_ = 0;
    std::unordered_map<Key, bool> paired_, drilled_, cornered_;
    int partner_ = no_net;
    bool oriented_ = false, tolled_ends_ = false, flat_ = false;
    int start_heading_ = undirected, end_heading_ = undirected;
    std::unordered_set<Key> gated_starts_, gated_ends_;
    std::unordered_map<Key, StubDir> stub_heading_at_;
    Point end_from_{}, end_to_{};
    Point near_axis_{}, far_axis_{};
    std::vector<Neck> necks_;
    std::vector<char> neck_has_layer_;
    std::vector<Box> neck_layer_bounds_;
    Nm fab_half_ = 0;
    std::vector<Nm> needs_, halves_, layer_halves_, layer_loaded_floors_;
    std::vector<std::size_t> shunned_;
    Nm clearance_ = 0;
    std::int64_t turn_ = 0, via_ = 0, via_reversal_ = 0, single_via_rev_ = 0, greed_ = 0, cross_ = 0, ride_ = 0, pad_dam_toll_ = 0, min_hop_cost_ = 0, soft_split_cost_ = 0;
    bool net_on_plane_ = false, partner_on_plane_ = false;
    Box window_{};
    std::unordered_map<Key, bool> legal_;
    std::unordered_map<Key, std::uint8_t> drill_;
    std::unordered_set<Key> noted_;
    std::unordered_map<Key, std::vector<std::size_t>> lanes_, soft_, soft_drill_;
    std::vector<char> lane_has_layer_;
    std::vector<Box> lane_bounds_;
    std::unordered_map<Key, int> under_;
    std::unordered_map<Key, XtalkMask> xtalk_;
    std::vector<char> layer_has_split_;
    bool bound_ = false, soft_split_active_ = false, xtalk_active_ = false;
    Nm xtalk_coplanar_ = 0, xtalk_broadside_ = 0;
    std::vector<std::size_t> crossed_;
    std::unordered_map<Key, Visit> visits_;
    mutable std::unordered_set<std::size_t> blockers_;
    mutable std::vector<DeferredViaBlocker> deferred_via_blockers_;
    mutable std::vector<std::size_t> deferred_via_soft_blockers_;
    mutable std::vector<Item> deferred_pour_sites_;
    std::vector<std::uint64_t> firm_bits_;
    std::size_t firm_base_ = 0;
    std::size_t firm_bit_len_ = 0;
    std::vector<OwnVipPad> own_vip_pads_;
    std::vector<std::array<std::int64_t, directions>> dir_step_cost_;
    std::array<std::int64_t, directions> bga_iso_step_cost_{};
    std::vector<Box> bga_boxes_;
    std::int64_t inner_via_ = 0;
    bool hv_active_ = false;
    bool guarded_ = false;
    std::size_t opened_ = 0;
    bool exhausted_ = false;

    bool in_bga_escape(Point at) const {
        for (const Box& b : bga_boxes_)
            if (at.x >= b.x0 && at.x <= b.x1 && at.y >= b.y0 && at.y <= b.y1) return true;
        return false;
    }

    friend struct SparseState;
    friend struct FlatState;
    friend struct SpineState;
};

template <typename Goal, typename Estimate>
std::optional<Path> Search::run(const std::vector<Cell>& starts, const Goal& goal, const Estimate& estimate) {
    return run_sparse_loop(starts, goal, estimate);
}

struct SpineState {
    Search& engine;
    FlatSpineArena& arena;
    FlatGrid grid;
    std::uint32_t table_s = 0, legal_s = 0, paired_s = 0, corner_s = 0, drill_s = 0, pdrill_s = 0, pending_s = 0, gate_s = 0, under_s = 0, xtalk_s = 0;
    std::size_t active_cap = 0, guide_cells = 0, low = 0, high = 0, pending_opened = 0;
    bool has_way = false, has_lanes = false;
    std::uint64_t serial = 0;
    std::unordered_map<std::uint32_t, std::vector<std::size_t>> soft_flat, soft_drill_flat;
    std::vector<std::uint8_t> goal_has_layer;
    std::vector<std::int64_t> off_layer_rank;
    std::int64_t flip_turn_cost = 0;
    std::optional<Path> best;
    std::int64_t best_cost = 0;

    static constexpr std::uint32_t none_node = std::numeric_limits<std::uint32_t>::max();
    static std::size_t hash_key(std::uint64_t key);
    static std::uint64_t pack_key(std::uint32_t slot, int side, int turned);
    static std::uint16_t pending_bit(int heading, int side);
    std::uint32_t lookup(std::uint64_t key) const;
    std::uint32_t insert_node(std::uint64_t key, const SpineNode& node);
    void init_arena_buffers(const std::vector<Cell>& starts);
    void init_arena_and_tables(const std::vector<Cell>& starts, const std::vector<Cell>& ends);
    void seed_starts(const std::vector<Cell>& starts);
    std::int64_t stray_spine(const Cell& cell, std::int64_t length) const;
    std::int64_t xtalk_spine(std::uint32_t slot, const Cell& cell, int heading, std::int64_t length) const;
    int under_spine(std::uint32_t slot, const Cell& cell) const;
    bool parts_spine(std::uint32_t from_slot, const Cell& from, std::uint32_t to_slot, const Cell& to) const;
    bool open_spine(std::uint32_t slot, const Cell& cell);
    std::int64_t crossing_spine(std::uint32_t from_slot, std::uint32_t to_slot) const;
    bool pair_clear_spine(std::uint32_t slot, const Cell& cell, int heading, int side) const;
    bool corner_clear_spine(std::uint32_t slot, const Cell& cell, int from, int to, int side) const;
    bool via_fits_spine(std::uint32_t xy, const Cell& cell);
    std::int64_t dam_toll_spine(std::uint32_t xy) const;
    bool via_point_ok(Point pt, int which);
    bool pair_drills_spine(std::uint32_t xy, const Cell& hub, int heading, int side);
    std::int64_t estimate_planar(std::int64_t col, std::int64_t row) const;
    bool wrong_polarity(Point gp, int side) const;
    std::int64_t spine_extra_lb(std::size_t layer, Point gp, int side) const;
    std::int64_t spine_f(std::int64_t cost, const Cell& cell, int side) const;
    Path trace_spine(std::uint32_t end_node);

    bool goal_reached(const SpineNode& here, const Cell& here_cell, std::uint8_t here_gate) const;
    void expand_neighbors(std::uint32_t node_id, const SpineNode& here, const Cell& here_cell, std::uint8_t here_gate);
    void queue_pending_via(std::uint32_t node_id, const SpineNode& here, const Cell& here_cell);
    bool check_hub_approach(const SpineNode& here, const Cell& here_cell, const Cell& hub, std::int64_t run_steps);
    bool check_hub_dest_open(const Cell& here_cell, const Cell& hub, std::uint32_t hub_xy);
    bool expand_pending_via(const SpinePending& pvia);
    void try_via_turn_layer(const SpinePending& pvia, const SpineNode& here, const Cell& hub, std::int64_t run_steps,
                            std::size_t layer, int out, int side, std::int64_t lc, std::int64_t lr, std::uint32_t land_xy,
                            std::int64_t leg_out, std::int64_t cost, std::int64_t planar_est, Point first_via, Point second_via,
                            int delta, bool flip, std::uint32_t& order);
    bool try_via_turn(const SpinePending& pvia, const SpineNode& here, const Cell& hub, std::int64_t run_steps,
                      std::int64_t hop_penalty, std::int64_t leg_in, std::int64_t hub_dam, ViaTurn vt,
                      std::array<std::int8_t, directions>& pdrill_local, std::uint32_t& order, bool& layer_blocked);
};

SearchResult search_path(const World& world, const SearchSetup& setup, int net, const std::vector<std::size_t>& sources,
                         const std::vector<std::size_t>& goals, bool guarded, const std::pair<Point, std::size_t>* spot = nullptr);
SearchResult checked_search(const World& world, const SearchSetup& setup, int net, const std::vector<std::size_t>& sources,
                            const std::vector<std::size_t>& goals);
bool sound_path(const World& world, const SearchSetup& setup, const Path& path);
Nm effective_track_width(const World& world, const SearchSetup& setup, int net);
std::uint64_t board_flat_slots(const World& world, int net, Nm pitch, bool single_layer = false);
SearchSetup pitched_setup(const World& world, const SearchSetup& setup, int net,
                          const std::vector<std::size_t>* sources = nullptr,
                          const std::vector<std::size_t>* goals = nullptr);
bool track_crosses_split(const World& world, const Item& item);
bool snap_allowed(const World& world, const SearchSetup& setup, const Item& item);
void snap_end_to_point(const World& world, const SearchSetup& setup, Path& path, bool at_start, Point target);
std::optional<Point> pick_snap_center(const World& world, const SearchSetup& setup, int net, const Item& seg, bool at_start,
                                      const std::vector<std::size_t>& set);
void snap_path_end(const World& world, const SearchSetup& setup, int net, Path& path, bool at_start, const std::vector<std::size_t>& set);
void widen_necked_path(const World& world, const SearchSetup& setup, int net, Path& path);

}
