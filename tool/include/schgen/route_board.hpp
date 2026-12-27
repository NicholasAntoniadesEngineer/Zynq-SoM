#pragma once

#include "schgen/named_constant.hpp"
#include "schgen/route_geometry.hpp"

#include <algorithm>
#include <atomic>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <vector>

#if defined(__ARM_NEON) && defined(__aarch64__)
#include <arm_neon.h>
#endif

namespace schgen::route {

namespace constants {
inline constexpr NamedConstant layer_limit{"layer_limit", 12, "layers", "policy",
    "most copper layers a board may state; user ruling 2026-11-27 (any count from 1 to 12)"};
inline constexpr NamedConstant index_cell{"index_cell", 2e6, "nm", "policy",
    "side of one cell of the copper index; a few track pitches, so a query touches few cells and a cell holds few items"};
inline constexpr NamedConstant plane_cell{"plane_cell", 250000, "nm", "policy",
    "side of one cell of the lookup that says which pour of a plane layer lies at a point; a cell that no pour outline touches has one answer for every point in it, and only the cells an outline touches are tested against the outlines themselves"};
inline constexpr NamedConstant island_cell{"island_cell", 50000, "nm", "policy",
    "side of one cell of the picture drawn of a plane layer's copper once every clearance hole is cut; a fifth of the narrowest copper a pour keeps, so a strip the fill keeps always spans whole cells"};
inline constexpr NamedConstant ring_points{"ring_points", 32, "points", "policy",
    "points asked around a new hole to see whether a pour lies on two sides of it with nothing joining them; at the widest ring a via draws they are under 0.2 mm apart, closer than the narrowest gap between two pours or the narrowest copper a pour keeps"};
inline constexpr NamedConstant current_cell{"current_cell", 100000, "nm", "policy",
    "side of a cell of the picture used to measure how wide a pour is between the pins that carry its current; a cell counts as copper only when the whole of it is copper, so a width is never overstated, and understated by at most one cell at each edge"};
inline constexpr NamedConstant xtalk_aggressor_amps{"xtalk_aggressor_amps", 0.5, "A", "policy",
    "minimum branch current on a non-plane net for its tracks to be indexed as crosstalk aggressors alongside bound high-speed and differential-pair nets"};
inline constexpr NamedConstant via_foreign_pad_dam{"via_foreign_pad_dam", 120000, "nm", "policy",
    "least solder-mask web kept between a via and a pad of another net, so the mask opening of the via never merges with the pad opening and solder cannot wick from the pad into the barrel"};
inline constexpr NamedConstant power_via_foreign_pad_dam{"power_via_foreign_pad_dam", 150000, "nm", "policy",
    "least solder-mask web kept between a via and a pad of another net when either carries a wide single-ended power class; the heavier copper and paste volume of those pads need the wider web"};
inline constexpr NamedConstant pinch_window_reach{"pinch_window_reach", 3.5e6, "nm", "policy",
    "local search radius around a plane-stitch via when testing whether surrounding foreign drilled anti-pads pinch off an escape path across the plane pour"};
inline constexpr std::array route_board_registry{layer_limit, index_cell, plane_cell, island_cell, ring_points, current_cell, xtalk_aggressor_amps,
    via_foreign_pad_dam, power_via_foreign_pad_dam, pinch_window_reach};
}

inline constexpr int no_net = -1;

class RouteError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

enum class LayerKind : std::uint8_t { signal, plane };

struct Region {
    int net = no_net;
    std::vector<Point> outline;
    int priority = 0;
    Nm clearance = 0, least = 0, relief = 0;
};

class PlaneGrid;

struct Layer {
    std::string name;
    LayerKind kind = LayerKind::signal;
    int plane_net = no_net;
    std::vector<Region> regions = {};
    std::vector<Box> voids = {};
    Nm copper = 0, below = 0;
    std::optional<std::size_t> region_at(Point at) const;
    std::optional<std::size_t> pour_at(Point at, const PlaneGrid* grid) const;
    int net_at(Point at, const PlaneGrid* grid = nullptr) const;
    bool carries(int net) const;
    bool holds(int net, Point at, Nm margin, const PlaneGrid* grid = nullptr) const;
    bool meets(int net, Point at, Nm reach, const PlaneGrid* grid = nullptr) const;
};

class PlaneGrid {
public:
    PlaneGrid() = default;
    PlaneGrid(const Layer& layer, Box outline);
    Nm columns() const { return columns_; }
    Nm rows() const { return rows_; }
    std::optional<std::size_t> region_at(const Layer& layer, Point at) const;
    std::optional<std::size_t> region_at_uniform(const Layer& layer, Point at, bool& cell_uniform_out) const;
    bool uniform(const Layer& layer, Box box, std::int32_t* region_out = nullptr) const;
    bool cell_uniform(const Layer& layer, Nm column, Nm row, std::int32_t& region_out) const;
    bool uniform_region(const Layer& layer, Box box, std::int32_t expected) const;
    const std::vector<Box>& bounds() const { return bounds_; }

private:
    struct AtomicCell {
        std::atomic<std::int32_t> v{0};
        AtomicCell() noexcept = default;
        explicit AtomicCell(std::int32_t init) noexcept : v(init) {}
        AtomicCell(const AtomicCell& other) noexcept : v(other.v.load(std::memory_order_relaxed)) {}
        AtomicCell& operator=(const AtomicCell& other) noexcept {
            v.store(other.v.load(std::memory_order_relaxed), std::memory_order_relaxed);
            return *this;
        }
        AtomicCell(AtomicCell&& other) noexcept : v(other.v.load(std::memory_order_relaxed)) {}
        AtomicCell& operator=(AtomicCell&& other) noexcept {
            v.store(other.v.load(std::memory_order_relaxed), std::memory_order_relaxed);
            return *this;
        }
    };
    static_assert(std::atomic<std::int32_t>::is_always_lock_free);

    std::optional<std::size_t> exact(const Layer& layer, Point at) const;

    Box box_{};
    Nm columns_ = 0, rows_ = 0;
    mutable std::vector<AtomicCell> cells_;
    std::vector<Box> bounds_;
    std::vector<std::vector<std::vector<std::uint32_t>>> bands_;
    std::vector<__int128> areas_;
};

struct ViaKind {
    std::string name;
    Nm pad = 0, drill = 0;
    std::size_t first = 0, last = 0;
};

struct NetClass {
    std::string name;
    Nm track = 0, clearance = 0;
    std::size_t via = 0;
    Nm pair_width = 0, pair_gap = 0;
    std::vector<char> layers = {};
};

struct Net {
    std::string name;
    std::size_t net_class = 0;
    bool bound = false;
    std::vector<char> layers = {};
    Nm min_track = 0;
    bool bulk = false;
};

struct Item;

struct Rules {
    std::vector<Layer> layers;
    std::vector<NetClass> classes;
    std::vector<ViaKind> vias;
    Nm edge_clearance = 0, hole_clearance = 0, hole_spacing = 0, least_track = 0;
    bool pad_vias = true;
    Nm clearance(std::size_t first, std::size_t second) const;
    Nm between(const Item& first, const Item& second, const std::vector<Net>& nets) const;
    void validate() const;
};

enum class ItemKind : std::uint8_t { pad, track, via, keepout };

struct Item {
    ItemKind kind = ItemKind::track;
    int net = no_net;
    std::size_t first = 0, last = 0;
    Shape shape;
    Nm drill = 0;
    std::string owner;
    Nm clearance = 0;
    bool sense = false;
    Nm guard = 0;
};

struct BusMatchGroup {
    std::string name;
    Nm tolerance = 0;
    std::vector<std::vector<int>> members;
};

struct CustomPadPart {
    int net = no_net;
    std::size_t layer = 0;
    std::size_t pad_id = 0;
    Shape shape;
};

struct Board {
    Box outline;
    Rules rules;
    std::vector<Net> nets;
    std::vector<Item> fixed;
    std::map<std::string, double> pin_current = {};
    std::map<std::string, Nm> pair_skew = {};
    std::map<std::string, std::string> taps = {};
    std::set<int> references = {};
    std::set<std::pair<int, int>> pairs = {};
    std::vector<BusMatchGroup> bus_matches = {};
    std::map<std::string, std::vector<int>> iso_allowed = {};
    std::vector<CustomPadPart> custom_pad_parts = {};
    bool iso_allows(const std::string& owner, int net) const;
    Nm skew_of(int first, int second) const;
    std::optional<std::size_t> reference_of(std::size_t layer) const;
    int ground_under(std::size_t layer, Point at) const;
    bool plane_box_uniform(std::size_t layer, Box box, int region_id) const;
    bool gap_holds(std::size_t layer, Point at, int net) const;
    void validate() const;
    bool routable(int net, std::size_t layer) const;

private:
    struct VoidCache {
        std::size_t fixed_count = 0;
        std::vector<std::vector<std::vector<int>>> nets;
    };
    struct VoidCacheBox {
        mutable std::mutex mu;
        mutable std::shared_ptr<const VoidCache> data;
        mutable std::vector<std::shared_ptr<const VoidCache>> retired;
        mutable std::atomic<const VoidCache*> fast{nullptr};
        VoidCacheBox() = default;
        VoidCacheBox(const VoidCacheBox& other) {
            std::lock_guard<std::mutex> lock(other.mu);
            data = other.data;
            fast.store(data.get(), std::memory_order_relaxed);
        }
        VoidCacheBox& operator=(const VoidCacheBox& other) {
            if (this == &other) return *this;
            std::shared_ptr<const VoidCache> copy;
            {
                std::lock_guard<std::mutex> lock(other.mu);
                copy = other.data;
            }
            std::lock_guard<std::mutex> lock(mu);
            if (data) retired.push_back(std::move(data));
            data = std::move(copy);
            fast.store(data.get(), std::memory_order_release);
            return *this;
        }
        VoidCacheBox(VoidCacheBox&& other) noexcept {
            std::lock_guard<std::mutex> lock(other.mu);
            data = std::move(other.data);
            other.fast.store(nullptr, std::memory_order_relaxed);
            fast.store(data.get(), std::memory_order_relaxed);
        }
        VoidCacheBox& operator=(VoidCacheBox&& other) noexcept {
            if (this == &other) return *this;
            std::shared_ptr<const VoidCache> moved;
            {
                std::lock_guard<std::mutex> lock(other.mu);
                moved = std::move(other.data);
                other.fast.store(nullptr, std::memory_order_relaxed);
            }
            std::lock_guard<std::mutex> lock(mu);
            if (data) retired.push_back(std::move(data));
            data = std::move(moved);
            fast.store(data.get(), std::memory_order_release);
            return *this;
        }
    };
    bool void_cache_valid(const VoidCache* cache) const;
    const VoidCache* ensure_void_cache() const;
    VoidCacheBox void_cache_;
};

Item track(const Board& board, int net, std::size_t layer, Point from, Point to);
inline Point drill_center(const Item& item) {
    if (item.shape.count == 1) return item.shape.core[0];
    const Box bound = item.shape.bound();
    return {(bound.x0 + bound.x1) / 2, (bound.y0 + bound.y1) / 2};
}
bool in_own_pad(const Item& drilled, const Item& pad);
bool straddles_own_pad(const Item& drilled, const Item& pad);
Item via(const Board& board, int net, Point at);
const char* kind_name(ItemKind kind);

class PourGuard;
struct SaturatedPourPin;
struct MainIslands;

struct Conflict {
    std::size_t item = 0;
    bool edge = false;
};

struct XtalkMask {
    std::uint8_t coplanar = 0;
    std::uint8_t broadside = 0;
};

class World {
public:
    explicit World(const Board& board);
    World(const World&) = delete;
    World& operator=(const World&) = delete;
    World(World&&) = delete;
    World& operator=(World&&) = delete;
    const Board& board() const { return board_; }
    std::uint64_t uid() const { return uid_; }
    std::size_t fixed_count() const { return fixed_; }
    std::size_t size() const { return items_.size(); }
    const Item& item(std::size_t id) const { return items_[id]; }
    bool present(std::size_t id) const { return live_[id] != 0; }
    std::optional<Conflict> conflict(const Item& candidate) const;
    bool has_conflict(const Item& candidate) const;
    std::vector<std::size_t> conflicts(const Item& candidate) const;
    void conflicts_into(const Item& candidate, std::vector<std::size_t>& out, int ignore_net = no_net) const;
    template <typename Pred>
    bool soft_conflicts_into(const Item& candidate, std::vector<std::size_t>& out, int ignore_net,
                             std::size_t soft_from, const Pred& is_firm) const;
    template <typename Pred>
    bool has_conflict_matching(const Item& candidate, const Pred& pred, std::size_t* first_blocker = nullptr) const;
    bool first_conflict_ignoring(const Item& candidate, int ignore_net = no_net, std::size_t* first_blocker = nullptr) const;
    bool first_conflict_ignoring(const Item& candidate, const std::vector<std::size_t>& ignored, std::size_t* first_blocker = nullptr) const;
    bool clear_of(const Item& candidate) const;
    bool has_pad_mask_dam(const Item& drilled, Nm dam, Nm vip_inset = 0) const;
    template <typename Fn> void each_meeting(const Item& candidate, Fn&& fn, int only_net = no_net) const;
    std::vector<std::size_t> meeting(const Item& candidate) const;
    std::optional<std::size_t> ref_layer(std::size_t layer) const;
    int ground_under(std::size_t layer, Point at) const;
    int ground_under_uniform(std::size_t layer, Point at, bool& uniform_void_free) const;
    bool plane_box_uniform(std::size_t layer, Box box, int region_id) const;
    bool gap_holds(std::size_t layer, Point at, int net) const;
    int ref_net_at(std::size_t layer, Point at) const;
    bool pierces_safely(const Item& drilled) const;
    bool guard_quiet(const Item& drilled) const;
    bool pours_admit(const Item& drilled) const;
    bool pours_admit_group(const std::vector<Item>& holes) const;
    bool pours_hold_added(const std::vector<Item>& added_vias) const;
    bool pour_holds(int net) const;
    std::vector<std::size_t> pour_pierce_blockers(const Item& drilled, std::size_t soft_from, const std::vector<std::size_t>& firm) const;
    std::vector<SaturatedPourPin> saturated_pour_pins(const Item& drilled) const;
    bool lands_on_main_plane(std::size_t layer, const Item& drilled) const;
    bool via_connects_plane(const Item& drilled) const;
    std::uint8_t xtalk_flags(int net) const;
    XtalkMask xtalk_axes(std::size_t layer, Point at, int net, int partner, Nm coplanar_reach, Nm broadside_reach) const;
    void verify_guard() const;
    void ensure_main_islands() const;
    void prepare_readonly() const;
    std::size_t changes() const { return changes_; }
    std::size_t state_epoch() const { return state_epoch_; }
    std::size_t hole_changes() const { return hole_changes_; }
    std::size_t add(const Item& item);
    void remove(std::size_t id);
    const PlaneGrid* plane(std::size_t layer) const { return &planes_[layer]; }
    std::size_t mark() const { return journal_.size(); }
    void rollback(std::size_t mark);
    std::vector<Item> routed() const;

private:
    static constexpr std::size_t chunk_width = 4;
    struct alignas(64) BucketChunk {
        std::array<Nm, chunk_width> x0{};
        std::array<Nm, chunk_width> y0{};
        std::array<Nm, chunk_width> x1{};
        std::array<Nm, chunk_width> y1{};
        std::array<std::uint32_t, chunk_width> id{};
        std::array<std::int32_t, chunk_width> net{};
        std::array<std::uint16_t, chunk_width> col{};
        std::array<std::uint16_t, chunk_width> row{};
        std::array<std::uint8_t, chunk_width> layer{};
        std::array<std::uint8_t, chunk_width> kind{};
        std::array<std::uint8_t, chunk_width> flags{};
        std::uint8_t count = 0;
    };
    static std::uint32_t chunk_overlap_mask(const BucketChunk& chunk, const Box& box) {
#if defined(__ARM_NEON) && defined(__aarch64__)
        static constexpr std::array<std::uint32_t, chunk_width> lane_bits{
            std::uint32_t{1}, std::uint32_t{1} << 1, std::uint32_t{1} << 2, std::uint32_t{1} << (2u + 1u)};
        const int64x2_t vx0 = vdupq_n_s64(box.x0);
        const int64x2_t vy0 = vdupq_n_s64(box.y0);
        const int64x2_t vx1 = vdupq_n_s64(box.x1);
        const int64x2_t vy1 = vdupq_n_s64(box.y1);
        const uint64x2_t m0 = vandq_u64(
            vandq_u64(vcleq_s64(vld1q_s64(chunk.x0.data()), vx1), vcgeq_s64(vld1q_s64(chunk.x1.data()), vx0)),
            vandq_u64(vcleq_s64(vld1q_s64(chunk.y0.data()), vy1), vcgeq_s64(vld1q_s64(chunk.y1.data()), vy0)));
        const uint64x2_t m1 = vandq_u64(
            vandq_u64(vcleq_s64(vld1q_s64(chunk.x0.data() + 2), vx1), vcgeq_s64(vld1q_s64(chunk.x1.data() + 2), vx0)),
            vandq_u64(vcleq_s64(vld1q_s64(chunk.y0.data() + 2), vy1), vcgeq_s64(vld1q_s64(chunk.y1.data() + 2), vy0)));
        const uint32x4_t m32 = vuzp1q_u32(vreinterpretq_u32_u64(m0), vreinterpretq_u32_u64(m1));
        if (vmaxvq_u32(m32) == 0) return 0;
        const std::uint32_t raw = vaddvq_u32(vandq_u32(m32, vld1q_u32(lane_bits.data())));
        return raw & ((std::uint32_t{1} << chunk.count) - 1u);
#else
        std::uint32_t mask = 0;
        for (std::uint32_t i = 0; i < chunk.count; ++i) {
            if (box.x0 <= chunk.x1[i] && chunk.x0[i] <= box.x1 && box.y0 <= chunk.y1[i] && chunk.y0[i] <= box.y1)
                mask |= (std::uint32_t{1} << i);
        }
        return mask;
#endif
    }
    static std::uint32_t chunk_overlap_mask_net(const BucketChunk& chunk, const Box& box, int only_net) {
        if (only_net == no_net) return chunk_overlap_mask(chunk, box);
#if defined(__ARM_NEON) && defined(__aarch64__)
        static constexpr std::array<std::uint32_t, chunk_width> lane_bits{
            std::uint32_t{1}, std::uint32_t{1} << 1, std::uint32_t{1} << 2, std::uint32_t{1} << (2u + 1u)};
        const uint32x4_t net_mask = vceqq_s32(vld1q_s32(chunk.net.data()), vdupq_n_s32(only_net));
        if (vmaxvq_u32(net_mask) == 0) return 0;
        const int64x2_t vx0 = vdupq_n_s64(box.x0);
        const int64x2_t vy0 = vdupq_n_s64(box.y0);
        const int64x2_t vx1 = vdupq_n_s64(box.x1);
        const int64x2_t vy1 = vdupq_n_s64(box.y1);
        const uint64x2_t m0 = vandq_u64(
            vandq_u64(vcleq_s64(vld1q_s64(chunk.x0.data()), vx1), vcgeq_s64(vld1q_s64(chunk.x1.data()), vx0)),
            vandq_u64(vcleq_s64(vld1q_s64(chunk.y0.data()), vy1), vcgeq_s64(vld1q_s64(chunk.y1.data()), vy0)));
        const uint64x2_t m1 = vandq_u64(
            vandq_u64(vcleq_s64(vld1q_s64(chunk.x0.data() + 2), vx1), vcgeq_s64(vld1q_s64(chunk.x1.data() + 2), vx0)),
            vandq_u64(vcleq_s64(vld1q_s64(chunk.y0.data() + 2), vy1), vcgeq_s64(vld1q_s64(chunk.y1.data() + 2), vy0)));
        const uint32x4_t m32 = vandq_u32(net_mask, vuzp1q_u32(vreinterpretq_u32_u64(m0), vreinterpretq_u32_u64(m1)));
        if (vmaxvq_u32(m32) == 0) return 0;
        const std::uint32_t raw = vaddvq_u32(vandq_u32(m32, vld1q_u32(lane_bits.data())));
        return raw & ((std::uint32_t{1} << chunk.count) - 1u);
#else
        std::uint32_t mask = 0;
        for (std::uint32_t i = 0; i < chunk.count; ++i) {
            if (chunk.net[i] == only_net && box.x0 <= chunk.x1[i] && chunk.x0[i] <= box.x1 && box.y0 <= chunk.y1[i] &&
                chunk.y0[i] <= box.y1)
                mask |= (std::uint32_t{1} << i);
        }
        return mask;
#endif
    }
    static Nm floor_step(Nm value, Nm step) { return value >= 0 ? value / step : -((-value + step - 1) / step); }
    static Box core_box_of(const Item& item, const Box& bound) {
        if (item.drill <= 0) return bound;
        const Point centre = item.shape.count == 1 ? item.shape.core[0]
                                                   : Point{(bound.x0 + bound.x1) / 2, (bound.y0 + bound.y1) / 2};
        const Nm half = item.drill / 2;
        return layout::united(bound, Box{centre.x - half, centre.y - half, centre.x + half, centre.y + half});
    }
    template <typename Visit> void each_bucket(std::size_t first, std::size_t last, Box box, const Visit& visit) const;
    template <typename Visit> void each_wide_bucket(std::size_t first, std::size_t last, Box box, const Visit& visit) const;
    template <typename Visit>
    bool each_near_in(const std::vector<std::vector<BucketChunk>>& soa, Nm low_col, Nm high_col, Nm low_row, Nm high_row,
                      Nm cols, Nm rows, const Item& candidate, const Box& near, int ignore_net, bool skip_own_non_via,
                      bool skip_own_via_track, const Visit& visit) const;
    template <typename Visit> void each_near_filtered(const Item& candidate, int ignore_net, const Visit& visit) const;
    template <typename Visit> void each_near(const Item& candidate, const Visit& visit) const;
    template <typename Fn>
    bool each_meeting_in(const std::vector<std::vector<BucketChunk>>& soa, Nm col_origin, Nm row_origin, Nm cols, Nm rows,
                         Nm step, const Item& candidate, const Box& bound, int only_net, Fn&& fn) const;
    Nm own_reach(const Item& item) const;
    bool clash(const Item& candidate, const Item& other) const;
    bool clash_with_bound(const Item& candidate, const Box& cand_bound, const Item& other, const Box& other_bound) const;
    bool split_pours_admit(const Item& drilled) const;
    void ensure_split_guard_cache(const PourGuard& pg) const;
    bool kept_apart(const Item& candidate, const Item& other) const;
    void index(std::size_t id, bool insert);
    static void clear_soa_lane(BucketChunk& chunk, std::size_t lane);
    static void copy_soa_lane(BucketChunk& dst, std::size_t dl, const BucketChunk& src, std::size_t sl);
    static void erase_soa_entry(std::vector<BucketChunk>& chunks, std::uint32_t target_id);
    void index_soa_entry(std::vector<std::vector<BucketChunk>>& soa, std::size_t slot, std::size_t id, const Box& box,
                         bool insert);
    PourGuard& guard() const;
    void note_guard_refresh() const;

    const Board& board_;
    std::uint64_t uid_ = 0;
    std::vector<Item> items_;
    std::vector<char> live_;
    std::vector<Box> bounds_;
    std::vector<std::uint8_t> is_wide_;
    struct Reach {
        Box box;
        Nm column = 0, row = 0;
        std::size_t layer = 0;
    };
    std::vector<Reach> reaches_;
    std::size_t fixed_ = 0;
    Nm grid_column_ = 0, grid_row_ = 0, grid_columns_ = 0, grid_rows_ = 0;
    Nm wide_cell_ = 0, wide_column_ = 0, wide_row_ = 0, wide_columns_ = 0, wide_rows_ = 0;
    std::vector<std::vector<std::size_t>> grid_;
    std::vector<std::vector<std::size_t>> wide_grid_;
    std::vector<std::vector<BucketChunk>> grid_soa_;
    std::vector<std::vector<BucketChunk>> wide_grid_soa_;
    std::size_t wide_count_ = 0;
    struct SmdPadEntry {
        std::size_t id = 0;
        Shape dam_shape{};
        Box pad_box{};
        Box dam_bound{};
        bool wide_power = false;
    };
    std::vector<std::size_t> smd_layers_;
    std::vector<SmdPadEntry> smd_pads_;
    std::vector<std::vector<std::size_t>> smd_pad_grid_;
    std::vector<std::vector<std::size_t>> custom_pad_part_grid_;
    std::vector<std::vector<std::size_t>> xtalk_grid_;
    std::vector<std::uint8_t> xtalk_flags_;
    std::vector<std::vector<std::size_t>> adj_signal_;
    std::vector<std::optional<std::size_t>> ref_layer_;
    std::vector<std::vector<std::vector<int>>> void_allows_net_;
    std::unordered_map<std::string, std::vector<std::size_t>> tap_pads_;
    std::vector<std::pair<std::size_t, bool>> journal_;
    std::vector<std::size_t> journal_epoch_;
    std::vector<std::size_t> journal_hole_epoch_;
    std::size_t changes_ = 0;
    std::size_t state_epoch_ = 0;
    std::size_t next_state_epoch_ = 1;
    std::size_t hole_changes_ = 0;
    std::size_t next_hole_epoch_ = 1;
    mutable std::atomic<std::size_t> quiet_all_changes_{std::numeric_limits<std::size_t>::max()};
    mutable std::atomic<std::size_t> quiet_dirty_changes_{std::numeric_limits<std::size_t>::max()};
    mutable std::atomic<std::size_t> quiet_dirty_probe_gen_{0};
    mutable std::atomic<std::size_t> guard_refresh_gen_{0};
    std::vector<PlaneGrid> planes_;
    std::vector<std::vector<std::uint64_t>> plane_cell_void_bits_;
    Nm reach_ = 0, base_reach_ = 0;
    struct UnguardedBox {
        std::size_t region = 0;
        Box box{};
    };
    mutable bool split_guard_ready_ = false;
    mutable std::vector<std::vector<std::uint8_t>> unguarded_region_flags_;
    mutable std::vector<std::vector<UnguardedBox>> unguarded_boxes_;
    mutable std::shared_ptr<PourGuard> guard_;
    mutable std::shared_ptr<MainIslands> main_islands_;
};

template <typename Visit>
inline bool World::each_near_in(const std::vector<std::vector<BucketChunk>>& soa, Nm low_col, Nm high_col, Nm low_row,
                                Nm high_row, Nm cols, Nm rows, const Item& candidate, const Box& near, int ignore_net,
                                bool skip_own_non_via, bool skip_own_via_track, const Visit& visit) const {
    for (std::size_t layer = candidate.first; layer <= candidate.last; ++layer) {
        const Nm layer_base = static_cast<Nm>(layer) * cols;
        for (Nm col = low_col; col <= high_col; ++col) {
            const Nm col_base = (layer_base + col) * rows;
            for (Nm row = low_row; row <= high_row; ++row) {
                const bool check_dedup = (layer != candidate.first || col != low_col || row != low_row);
                for (const BucketChunk& chunk : soa[static_cast<std::size_t>(col_base + row)]) {
                    const std::uint32_t mask = chunk_overlap_mask(chunk, near);
                    if (mask == 0) continue;
                    for (std::uint32_t m = mask; m != 0; m &= m - 1u) {
                        const std::uint32_t i = static_cast<std::uint32_t>(__builtin_ctz(m));
                        if (check_dedup &&
                            (std::max(candidate.first, static_cast<std::size_t>(chunk.layer[i])) != layer ||
                             std::max(low_col, static_cast<Nm>(chunk.col[i])) != col ||
                             std::max(low_row, static_cast<Nm>(chunk.row[i])) != row))
                            continue;
                        const int other_net = chunk.net[i];
                        if (ignore_net != no_net && other_net == ignore_net) continue;
                        if (other_net == candidate.net && (chunk.flags[i] & std::uint8_t{1}) == 0) {
                            const std::uint8_t k = chunk.kind[i];
                            if (skip_own_non_via && k != static_cast<std::uint8_t>(ItemKind::keepout) &&
                                k != static_cast<std::uint8_t>(ItemKind::via))
                                continue;
                            if (skip_own_via_track && k == static_cast<std::uint8_t>(ItemKind::track) &&
                                (chunk.flags[i] & std::uint8_t{2}) == 0)
                                continue;
                        }
                        if (!visit(static_cast<std::size_t>(chunk.id[i]))) return false;
                    }
                }
            }
        }
    }
    return true;
}

template <typename Visit>
inline void World::each_near_filtered(const Item& candidate, int ignore_net, const Visit& visit) const {
    const Box bound = candidate.shape.bound();
    const Nm span = std::max(base_reach_, own_reach(candidate));
    const Box near = layout::grown(core_box_of(candidate, bound), span + 1);
    const bool skip_own_non_via = candidate.net != no_net && !candidate.sense && candidate.drill == 0 &&
                                  candidate.kind != ItemKind::keepout && candidate.kind != ItemKind::via;
    const bool skip_own_via_track = candidate.net != no_net && !candidate.sense && candidate.kind == ItemKind::via;
    const Nm cell = static_cast<Nm>(constants::index_cell.value);
    const Nm low_column = std::clamp<Nm>(floor_step(bound.x0 - span, cell) - grid_column_, 0, grid_columns_ - 1);
    const Nm high_column = std::clamp<Nm>(floor_step(bound.x1 + span, cell) - grid_column_, 0, grid_columns_ - 1);
    const Nm low_row = std::clamp<Nm>(floor_step(bound.y0 - span, cell) - grid_row_, 0, grid_rows_ - 1);
    const Nm high_row = std::clamp<Nm>(floor_step(bound.y1 + span, cell) - grid_row_, 0, grid_rows_ - 1);
    if (!each_near_in(grid_soa_, low_column, high_column, low_row, high_row, grid_columns_, grid_rows_, candidate, near,
                      ignore_net, skip_own_non_via, skip_own_via_track, visit))
        return;
    if (wide_count_ > 0) {
        const Nm w_low_col = std::clamp<Nm>(floor_step(near.x0, wide_cell_) - wide_column_, 0, wide_columns_ - 1);
        const Nm w_high_col = std::clamp<Nm>(floor_step(near.x1, wide_cell_) - wide_column_, 0, wide_columns_ - 1);
        const Nm w_low_row = std::clamp<Nm>(floor_step(near.y0, wide_cell_) - wide_row_, 0, wide_rows_ - 1);
        const Nm w_high_row = std::clamp<Nm>(floor_step(near.y1, wide_cell_) - wide_row_, 0, wide_rows_ - 1);
        each_near_in(wide_grid_soa_, w_low_col, w_high_col, w_low_row, w_high_row, wide_columns_, wide_rows_, candidate, near,
                     ignore_net, skip_own_non_via, skip_own_via_track, visit);
    }
}

template <typename Visit> inline void World::each_near(const Item& candidate, const Visit& visit) const {
    each_near_filtered(candidate, no_net, visit);
}

template <typename Pred>
bool World::soft_conflicts_into(const Item& candidate, std::vector<std::size_t>& out, int ignore_net,
                                std::size_t soft_from, const Pred& is_firm) const {
    out.clear();
    bool hard = false;
    const Box cand_bound = candidate.shape.bound();
    each_near_filtered(candidate, ignore_net, [&](std::size_t id) {
        if (!clash_with_bound(candidate, cand_bound, items_[id], bounds_[id])) return true;
        if (id < soft_from || is_firm(id)) {
            hard = true;
            return false;
        }
        out.push_back(id);
        return true;
    });
    if (hard) return false;
    if (out.size() > 1) std::sort(out.begin(), out.end());
    return true;
}

template <typename Pred>
bool World::has_conflict_matching(const Item& candidate, const Pred& pred, std::size_t* first_blocker) const {
    bool hit = false;
    const Box cand_bound = candidate.shape.bound();
    each_near(candidate, [&](std::size_t id) {
        if (!pred(id)) return true;
        if (clash_with_bound(candidate, cand_bound, items_[id], bounds_[id])) {
            if (first_blocker != nullptr) *first_blocker = id;
            hit = true;
            return false;
        }
        return true;
    });
    return hit;
}

template <typename Fn>
bool World::each_meeting_in(const std::vector<std::vector<BucketChunk>>& soa, Nm col_origin, Nm row_origin, Nm cols,
                            Nm rows, Nm step, const Item& candidate, const Box& bound, int only_net, Fn&& fn) const {
    const Nm low_col = std::clamp<Nm>(floor_step(bound.x0 - 1, step) - col_origin, 0, cols - 1);
    const Nm high_col = std::clamp<Nm>(floor_step(bound.x1 + 1, step) - col_origin, 0, cols - 1);
    const Nm low_row = std::clamp<Nm>(floor_step(bound.y0 - 1, step) - row_origin, 0, rows - 1);
    const Nm high_row = std::clamp<Nm>(floor_step(bound.y1 + 1, step) - row_origin, 0, rows - 1);
    for (std::size_t layer = candidate.first; layer <= candidate.last; ++layer) {
        const Nm layer_base = static_cast<Nm>(layer) * cols;
        for (Nm col = low_col; col <= high_col; ++col) {
            const Nm col_base = (layer_base + col) * rows;
            for (Nm row = low_row; row <= high_row; ++row) {
                for (const BucketChunk& chunk : soa[static_cast<std::size_t>(col_base + row)]) {
                    std::uint32_t mask = chunk_overlap_mask_net(chunk, bound, only_net);
                    while (mask != 0) {
                        const std::uint32_t i = static_cast<std::uint32_t>(__builtin_ctz(mask));
                        mask &= mask - 1u;
                        if (chunk.kind[i] == static_cast<std::uint8_t>(ItemKind::keepout)) continue;
                        if (std::max(candidate.first, static_cast<std::size_t>(chunk.layer[i])) != layer ||
                            std::max(low_col, static_cast<Nm>(chunk.col[i])) != col ||
                            std::max(low_row, static_cast<Nm>(chunk.row[i])) != row)
                            continue;
                        const std::size_t id = static_cast<std::size_t>(chunk.id[i]);
                        if (touching(candidate.shape, items_[id].shape)) {
                            if constexpr (std::is_convertible_v<std::invoke_result_t<Fn&, std::size_t>, bool>) {
                                if (!fn(id)) return false;
                            } else {
                                fn(id);
                            }
                        }
                    }
                }
            }
        }
    }
    return true;
}

template <typename Fn> void World::each_meeting(const Item& candidate, Fn&& fn, int only_net) const {
    const Box bound = candidate.shape.bound();
    const Nm cell = static_cast<Nm>(constants::index_cell.value);
    if (!each_meeting_in(grid_soa_, grid_column_, grid_row_, grid_columns_, grid_rows_, cell, candidate, bound, only_net, fn))
        return;
    if (wide_count_ > 0)
        each_meeting_in(wide_grid_soa_, wide_column_, wide_row_, wide_columns_, wide_rows_, wide_cell_, candidate, bound, only_net, fn);
}

}
